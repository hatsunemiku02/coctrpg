#include "ai/agent/opencode/opencode_agent.h"
#include "state.h"
#include <algorithm>
#include <stdexcept>

namespace coctrpg::ai {
namespace {
using namespace opencode;
Json config_state(const AgentConfig& config) {
    return {{"runtime_options", config.runtime_options}, {"system_prompt", config.system_prompt},
            {"context", config.context}};
}
AgentConfig config_from(const Json& value) {
    AgentConfig config;
    config.runtime = "opencode";
    config.runtime_options = value.at("runtime_options");
    config.system_prompt = value.at("system_prompt").get<std::string>();
    config.context = value.at("context").get<std::string>();
    return config;
}
void snapshot_valid(const Json& value) {
    state::require(value.is_object() && value.at("info").is_object() && value.at("messages").is_array(),
                   "OpenCode 会话快照格式无效。");
    state::require(value.at("info").at("id").is_string());
    state::require(value.at("info").at("id").get<std::string>().rfind("ses_", 0) == 0);
    std::set<std::string> ids;
    for (const auto& message : value.at("messages")) {
        const auto id = message.at("id").get<std::string>();
        state::require(id.rfind("msg_", 0) == 0 && ids.insert(id).second && message.at("type").is_string(),
                       "OpenCode 快照消息身份无效。");
    }
}
Json reply_state(const AgentReply& reply) {
    Json tools = Json::array();
    for (const auto& r : reply.tool_results) tools.push_back({{"id", r.call.id}, {"name", r.call.name},
        {"arguments", r.call.arguments}, {"result", r.result}});
    Json result{{"text", reply.text}, {"elapsed_ms", reply.elapsed.count()}, {"tools", tools}};
    result["wait"] = reply.wait ? Json(*reply.wait) : Json{};
    return result;
}
AgentReply reply_from(const Json& value) {
    AgentReply reply;
    reply.text = value.at("text").get<std::string>();
    state::require(value.at("elapsed_ms").is_number_integer() && value.at("elapsed_ms") >= 0);
    reply.elapsed = std::chrono::milliseconds(value.at("elapsed_ms").get<std::int64_t>());
    if (!value.at("wait").is_null()) {
        reply.wait = value.at("wait").get<WaitCondition>();
        state::require(reply.wait->quiet_ms >= 0 && reply.wait->quiet_ms <= 60000 &&
            reply.wait->max_wait_ms >= std::max(1, reply.wait->quiet_ms) && reply.wait->max_wait_ms <= 600000);
    }
    state::require(value.at("tools").is_array());
    for (const auto& r : value.at("tools")) reply.tool_results.push_back({
        {r.at("id").get<std::string>(), r.at("name").get<std::string>(), r.at("arguments").get<std::string>()},
        r.at("result").get<std::string>()});
    return reply;
}
}
std::unique_ptr<Agent> OpenCodeAgent::from_state(AgentHost host, const Json& value,
                                               const std::vector<const Agent*>& configured) {
    auto config = config_from(value.at("config"));
    // 本地配置提供服务位置/认证环境变量；存档不携带密码。
    for (const auto* agent : configured) {
        const auto* current = dynamic_cast<const OpenCodeAgent*>(agent);
        if (current && current->actor() == host.actor()) { config.runtime_options = current->config_.runtime_options; break; }
    }
    return std::make_unique<OpenCodeAgent>(std::move(host), std::move(config));
}
Json OpenCodeAgent::export_state() const {
    Json sessions = Json::array();
    for (auto& entry : sessions_) {
        auto& s = *entry.second;
        receive(s);
        Json snapshot = s.snapshot;
        // 导出只读快照；读取失败时整个保存失败，避免悄悄写下陈旧上下文。
        if (s.initialized) snapshot = Transport(options_).request("GET",
            "/api/experimental/session/" + s.external_id + "/export");
        if (!snapshot.is_null()) snapshot_valid(snapshot);
        Json calls = Json::array();
        {
            std::lock_guard<std::mutex> guard(s.mailbox->mutex);
            for (const auto& item : s.mailbox->ledger) {
                const auto& call = *item.second;
                calls.push_back({{"id", call.call.id}, {"name", call.call.name},
                    {"arguments", call.call.arguments}, {"turn", call.turn},
                    {"result", call.result ? Json(*call.result) : Json{}}});
            }
        }
        Json saved{{"group", entry.first}, {"history_version", s.history_version}, {"last_message", s.last_message},
            {"log_seq", s.seq},
            {"next_turn", s.next_turn}, {"context", s.context}, {"notice", s.notice},
            {"published_ids", s.published_ids}, {"snapshot", snapshot}, {"ledger", calls}, {"turn", nullptr}};
        if (s.turn) {
            Json texts = Json::array();
            for (const auto& text : s.turn->texts) texts.push_back({{"key", text.key}, {"received", text.received},
                {"published", text.published}, {"ended", text.ended}});
            saved["turn"] = {{"id", s.turn->id}, {"prompt", s.turn->prompt}, {"completed", s.turn->completed},
                {"failure", s.turn->failure}, {"texts", texts}, {"reply", reply_state(s.turn->reply)}};
        }
        sessions.push_back(std::move(saved));
    }
    return {{"config", config_state(config_)}, {"sessions", sessions}};
}
void OpenCodeAgent::import_state(const Json& value) {
    state::require(value.at("sessions").is_array());
    config_from(value.at("config"));
    std::map<GroupId, std::unique_ptr<Session>> restored;
    std::set<std::string> names{"finish_response"};
    for (const auto& definition : host().tool_definitions()) names.insert(definition.name);
    for (const auto& saved : value.at("sessions")) {
        const auto group = saved.at("group").get<GroupId>();
        state::require(group != 0 && !restored.count(group));
        const auto current = host().group(group);
        host().require_access(ChatOperation::write, group);
        auto s = std::make_unique<Session>();
        for (const auto* field : {"history_version", "last_message", "next_turn", "log_seq"})
            state::require(saved.at(field).is_number_unsigned() ||
                (saved.at(field).is_number_integer() && saved.at(field) >= 0));
        s->history_version = saved.at("history_version").get<std::uint64_t>();
        state::require(s->history_version == current.history_version, "OpenCode 存档群历史版本不匹配。");
        s->last_message = saved.at("last_message").get<std::uint64_t>();
        s->next_turn = saved.at("next_turn").get<std::uint64_t>();
        s->context = saved.at("context").get<std::string>();
        s->notice = saved.at("notice").get<std::string>();
        s->published_ids = saved.at("published_ids").get<std::set<std::uint64_t>>();
        const auto history = host().messages(group);
        state::require(s->last_message == 0 || std::any_of(history.begin(), history.end(),
            [&](const auto& m) { return m.id == s->last_message; }), "OpenCode 存档聊天位置无效。");
        for (auto id : s->published_ids) state::require(std::any_of(history.begin(), history.end(),
            [&](const auto& m) { return m.id == id && m.sender_id == actor(); }), "OpenCode 已发布消息不匹配。");
        s->snapshot = saved.at("snapshot");
        if (!s->snapshot.is_null()) { snapshot_valid(s->snapshot); s->restore_snapshot = true; }
        state::require(saved.at("ledger").is_array());
        for (const auto& item : saved.at("ledger")) {
            auto call = std::make_shared<Invocation>();
            call->call = {item.at("id").get<std::string>(), item.at("name").get<std::string>(),
                          item.at("arguments").get<std::string>()};
            call->turn = item.at("turn").get<std::uint64_t>();
            state::require(!call->call.id.empty() && call->turn > 0 && call->turn <= s->next_turn &&
                names.count(call->call.name) && Json::parse(call->call.arguments).is_object() &&
                !s->mailbox->ledger.count(call->call.id));
            if (!item.at("result").is_null()) {
                call->result = item.at("result").get<std::string>();
                state::require(Json::parse(*call->result).is_object(), "OpenCode 工具结果无效。");
            }
            s->mailbox->ledger.emplace(call->call.id, call);
        }
        if (!saved.at("turn").is_null()) {
            const auto& t = saved.at("turn");
            s->turn = std::make_unique<Turn>();
            s->turn->id = t.at("id").get<std::uint64_t>();
            state::require(s->turn->id > 0 && s->turn->id == s->next_turn);
            s->turn->prompt = t.at("prompt").get<std::string>();
            s->turn->reply = reply_from(t.at("reply"));
            s->turn->completed = t.at("completed").get<bool>();
            s->turn->failure = t.value("failure", std::string{});
            state::require(s->turn->failure.empty() || s->turn->completed);
            std::set<std::string> results;
            for (const auto& result : s->turn->reply.tool_results) {
                const auto call = s->mailbox->ledger.find(result.call.id);
                state::require(results.insert(result.call.id).second && call != s->mailbox->ledger.end() &&
                    call->second->turn == s->turn->id && call->second->call.name == result.call.name &&
                    call->second->call.arguments == result.call.arguments &&
                    call->second->result && *call->second->result == result.result,
                    "OpenCode 回复与工具执行记录不一致。");
            }
            for (const auto& item : s->mailbox->ledger) state::require(
                item.second->turn != s->turn->id || !item.second->result || results.count(item.first) ||
                    Json::parse(*item.second->result).value("skipped", false),
                "OpenCode 回复缺少已完成的工具记录。");
            state::require(t.at("texts").is_array());
            std::set<std::string> keys;
            std::string published;
            for (const auto& item : t.at("texts")) {
                Text text;
                text.key = item.at("key").get<std::string>();
                text.received = item.at("received").get<std::string>();
                text.published = item.at("published").get<std::string>();
                text.ended = item.at("ended").get<bool>();
                state::require(keys.insert(text.key).second && text.received.compare(0, text.published.size(), text.published) == 0);
                SentenceBuffer public_text;
                public_text.append(text.published);
                for (;;) {
                    const auto raw = public_text.take(true);
                    if (raw.empty()) break;
                    const auto first = raw.find_first_not_of(" \t\r\n");
                    if (first == std::string::npos) continue;
                    if (!published.empty()) published += '\n';
                    published += raw.substr(first, raw.find_last_not_of(" \t\r\n") - first + 1);
                }
                text.buffer.append(text.received.substr(text.published.size()));
                s->turn->texts.push_back(std::move(text));
            }
            state::require(published == s->turn->reply.text, "OpenCode 回复与已发布正文不一致。");
            if (s->turn->reply.wait) {
                std::set<std::string> ids;
                for (const auto& id : s->turn->reply.wait->participants) state::require(ids.insert(id).second &&
                    std::find(current.members.begin(), current.members.end(), id) != current.members.end() &&
                    host().participant(id).type == ParticipantType::human);
            }
            if (!s->turn->completed) {
                // 外部未完成消息不在 transcript 快照里。续接明确列出已经发生的事实。
                s->turn->prompt += "\n程序通知：从游戏存档继续此回合。已公开内容不可重复：\n" + s->turn->reply.text;
                for (const auto& item : s->mailbox->ledger) {
                    if (item.second->result) s->turn->prompt += "\n已完成工具（勿重做）：" + item.second->call.name +
                        " " + item.second->call.arguments + " => " + *item.second->result;
                }
                // 未公开的流片段不能同时从旧缓冲与新执行再次播放。
                for (auto& text : s->turn->texts) {
                    text.received = text.published;
                    text.buffer = SentenceBuffer{};
                    text.ended = true;
                }
                s->mailbox->active = true;
                s->mailbox->turn = s->turn->id;
                for (auto& item : s->mailbox->ledger) if (!item.second->result) {
                    item.second->result = Json{{"ok", false}, {"skipped", true},
                        {"error", "存档恢复前工具尚未完成，请按当前状态重新请求审批。"}}.dump();
                }
            }
        }
        restored.emplace(group, std::move(s));
    }
    // 所有数据验证通过之后才释放原实例的回合/工具。
    for (auto& entry : sessions_) {
        if (entry.second->turn && entry.second->turn->tools_active) host().cancel_tools(entry.first, entry.second->turn->id);
        stop(*entry.second);
        if (bridge_) bridge_->unbind(entry.second->external_id);
    }
    sessions_.swap(restored);
}
}
