#include "ai/agent/opencode/opencode_agent.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace coctrpg::ai {
namespace {
using namespace opencode;
ToolDefinition finish_definition() {
    return {"finish_response", "本轮完成时调用，正文写在 assistant 中。wait_for 仅包含当前群真人 ID。"
        "此工具决定调度器等待条件；先执行并确认其他工具的结果，再收尾。",
        R"({"type":"object","properties":{"wait_for":{"type":"array","items":{"type":"string"}},"quiet_ms":{"type":"integer","minimum":0,"maximum":60000},"max_wait_ms":{"type":"integer","minimum":1,"maximum":600000}},"required":["wait_for","quiet_ms","max_wait_ms"],"additionalProperties":false})"};
}
std::vector<ToolDefinition> definitions(const AgentHost& host) {
    auto result = host.tool_definitions();
    for (const auto& d : result) {
        if (d.name == "finish_response" || !Json::parse(d.parameters).is_object())
            throw std::invalid_argument("OpenCode 工具定义无效或与 finish_response 冲突。");
    }
    result.push_back(finish_definition());
    return result;
}
Json permissions() {
    return Json::array({{{"action", "*"}, {"resource", "*"}, {"effect", "deny"}},
        {{"action", "game_*"}, {"resource", "*"}, {"effect", "allow"}}});
}
WaitCondition finish(const ToolCall& call, const AgentHost& host, GroupId group) {
    const auto data = Json::parse(call.arguments);
    if (!data.is_object() || data.size() != 3 || !data.at("wait_for").is_array() ||
        !data.at("quiet_ms").is_number_integer() || !data.at("max_wait_ms").is_number_integer() ||
        data.at("quiet_ms") < 0 || data.at("quiet_ms") > 60000 || data.at("max_wait_ms") < 1 ||
        data.at("max_wait_ms") > 600000 || data.at("max_wait_ms") < data.at("quiet_ms"))
        throw std::runtime_error("finish_response 等待参数无效。");
    WaitCondition result;
    result.quiet_ms = data.at("quiet_ms").get<int>();
    result.max_wait_ms = data.at("max_wait_ms").get<int>();
    const auto members = host.group(group).members;
    std::set<std::string> ids;
    for (const auto& value : data.at("wait_for")) {
        const auto id = value.get<std::string>();
        if (!ids.insert(id).second || std::find(members.begin(), members.end(), id) == members.end() ||
            host.participant(id).type != ParticipantType::human)
            throw std::runtime_error("finish_response 只能等待当前群真人且不能重复。");
        result.participants.push_back(id);
    }
    return result;
}
// 导入使用全新会话/消息 ID，避免覆盖仍在运行的原会话。
Json remap(Json snapshot, const std::string& session_id) {
    std::map<std::string, std::string> ids;
    ids[snapshot.at("info").at("id").get<std::string>()] = session_id;
    for (const auto& message : snapshot.at("messages")) ids[message.at("id").get<std::string>()] = identifier("msg_");
    const std::function<void(Json&)> visit = [&](Json& value) {
        if (value.is_string()) {
            const auto it = ids.find(value.get<std::string>());
            if (it != ids.end()) value = it->second;
        } else if (value.is_array() || value.is_object()) for (auto& child : value) visit(child);
    };
    visit(snapshot);
    snapshot["info"].erase("parentID");
    snapshot["info"]["permissions"] = permissions();
    return snapshot;
}
}
OpenCodeAgent::OpenCodeAgent(AgentHost host, AgentConfig config)
    : Agent(std::move(host)), config_(std::move(config)), options_(config_.runtime_options) {
    if (config_.runtime != "opencode") throw std::invalid_argument("OpenCodeAgent runtime 不匹配。");
    definitions(this->host());
}
OpenCodeAgent::~OpenCodeAgent() {
    for (auto& entry : sessions_) {
        if (entry.second->turn && entry.second->turn->tools_active) host().cancel_tools(entry.first, entry.second->turn->id);
        stop(*entry.second);
    }
}
void OpenCodeAgent::stop(Session& session) const {
    if (session.work) session.work->stop.store(true);
    session.mailbox->cancel();
    if (!session.initialized && !session.work) return;
    // 不等待外部中断；尚未退出的 I/O 仍由 AgentActivity 计数。
    const auto options = options_;
    const auto id = session.external_id;
    const auto work = session.work;
    const auto prior = session.interruption;
    auto completion = std::make_shared<std::promise<void>>();
    session.interruption = completion->get_future().share();
    std::thread([options, id, work, prior, completion, activity = std::make_shared<AgentActivity>()] {
        if (prior.valid()) prior.wait();
        if (work) for (;;) {
            { std::lock_guard<std::mutex> guard(work->mutex); if (work->done) break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        try {
            Transport(options).request("POST", "/api/session/" + id + "/interrupt", Json::object());
            completion->set_value();
        } catch (...) { completion->set_exception(std::current_exception()); }
    }).detach();
}
void OpenCodeAgent::cancel(GroupId group) const {
    const auto it = sessions_.find(group);
    if (it == sessions_.end()) return;
    if (it->second->turn && it->second->turn->tools_active) host().cancel_tools(group, it->second->turn->id);
    stop(*it->second);
    if (bridge_) bridge_->unbind(it->second->external_id);
    sessions_.erase(it);
}
bool OpenCodeAgent::interrupt(GroupId group) const {
    host().require_access(ChatOperation::write, group);
    const auto it = sessions_.find(group);
    if (it == sessions_.end() || !it->second->turn) return false;
    auto& s = *it->second;
    receive(s);
    if (s.turn->tools_active) host().cancel_tools(group, s.turn->id);
    stop(s);
    s.notice = "程序通知：玩家打断了上一轮。只有已发布正文和已完成工具发生；未发布叙述无效。"
        "请根据最新发言继续，勿重复已完成的掷骰和修改。已发布正文：\n" + s.turn->reply.text;
    {
        std::lock_guard<std::mutex> guard(s.mailbox->mutex);
        for (const auto& entry : s.mailbox->ledger) {
            if (entry.second->turn == s.turn->id && entry.second->result)
                s.notice += "\n工具 " + entry.second->call.name + " " + entry.second->call.id + ": " + *entry.second->result;
        }
    }
    record(host().records(), "turn_interrupted", {{"actor", actor()}, {"group", group},
        {"published_text", s.turn->reply.text}, {"runtime", "opencode"}});
    s.turn.reset();
    s.work.reset();
    return true;
}
bool OpenCodeAgent::waiting_for_tool(GroupId group) const {
    const auto it = sessions_.find(group);
    return it != sessions_.end() && it->second->turn && it->second->turn->waiting_tool;
}

void OpenCodeAgent::launch(GroupId group, Session& s) const {
    if (!bridge_) bridge_ = std::make_shared<McpBridge>(definitions(host()));
    if (s.directory.empty()) s.directory = (std::filesystem::path(options_.directory) / instance_ / std::to_string(group)).string();
    std::filesystem::create_directories(s.directory);
    const Json profile{{"default_agent", "coctrpg"}, {"agents", {{"coctrpg", {
        {"mode", "primary"}, {"system", config_.system_prompt + "\n你是跑团参与者 " + actor() +
            "。只使用 game MCP 工具。正文逐句公开，思考不公开。工具结果确认前不要叙述其结果。"
            "调用 game_finish_response 后不要继续发言或调用工具，等待新输入。"},
        {"permissions", permissions()}}}}}};
    const auto file = std::filesystem::path(s.directory) / "opencode.json";
    { std::ofstream out(file); if (!out || !(out << profile.dump(2))) throw std::runtime_error("写入 OpenCode profile 失败。"); }
    bridge_->bind(s.external_id, s.mailbox);
    auto work = std::make_shared<Work>();
    s.work = work;
    const auto options = options_;
    const auto id = s.external_id;
    const auto directory = s.directory;
    const auto initialized = s.initialized;
    const auto restoring = s.restore_snapshot;
    const auto snapshot = restoring ? remap(s.snapshot, id) : Json{};
    const auto prompt_id = s.turn->prompt_id;
    const auto prompt = s.turn->prompt;
    const auto bridge = bridge_;
    const auto cursor = s.seq;
    const auto baselined = s.turn->baselined;
    const auto interruption = s.interruption;
    const auto actor_id = actor();
    const auto mailbox = s.mailbox;
    std::thread([work, options, id, directory, initialized, restoring, snapshot, prompt_id, prompt,
                 bridge, cursor, baselined, interruption, actor_id, mailbox, group, activity = std::make_shared<AgentActivity>()] {
        Transport client(options);
        std::thread live;
        const auto push = [work, id](Json event) {
            if (!event.is_object() || !event.contains("type") || !event.contains("data") ||
                !event.at("data").is_object() || event.at("data").value("sessionID", std::string{}) != id) return;
            std::lock_guard<std::mutex> guard(work->mutex);
            if (work->events.size() >= 100000) throw std::runtime_error("OpenCode 事件队列过大。");
            work->events.push_back(std::move(event));
        };
        try {
            if (interruption.valid()) {
                try { interruption.get(); }
                catch (const std::exception&) {
                    // 前一次中断失联时，不能把旧执行的新调用绑定到新游戏回合。
                    client.request("POST", "/api/session/" + id + "/interrupt", Json::object(), &work->stop);
                }
            }
            if (work->stop.load()) throw std::runtime_error("OpenCode 回合已取消。");
            auto seq = cursor;
            if (!initialized) {
                if (restoring) {
                    auto payload = snapshot;
                    payload["location"] = {{"directory", directory}};
                    // 同一个导入 ID 的失联重试先确认是否已存在。
                    bool exists = false;
                    try { exists = client.request("GET", "/api/session/" + id, nullptr, &work->stop).is_object(); }
                    catch (const std::exception&) {}
                    if (!exists) client.request("POST", "/api/experimental/session/import", payload, &work->stop);
                } else {
                    Json payload{{"id", id}, {"agent", "coctrpg"}, {"location", {{"directory", directory}}},
                        {"metadata", {{"coctrpg_actor", actor_id}, {"coctrpg_group", group}}}, {"permissions", permissions()}};
                    if (!options.model.is_null()) payload["model"] = options.model;
                    client.request("POST", "/api/session", payload, &work->stop);
                }
            }
            if (!baselined) {
                // 每个新回合先跨过旧执行的终态；失联重试保留当前回合游标。
                bool persisted = false;
                client.events("/api/experimental/session/" + id + "/log?follow=false", [&](Json e) {
                    if (e.contains("durable")) {
                        persisted = true;
                        seq = std::max(seq, e.at("durable").at("seq").get<std::uint64_t>());
                    }
                }, work->stop, options.timeout_ms);
                if (!persisted && !work->stop.load()) throw std::runtime_error(
                    "OpenCode 未保留持久事件；请设置 OPENCODE_PERSIST_EVENTS=1 后重启 fork 服务。");
            }
            client.request("PUT", "/api/experimental/mcp/game?location%5Bdirectory%5D=" + escape(directory),
                {{"config", {{"type", "remote"}, {"url", bridge->url()}, {"oauth", false},
                    {"protocol", "legacy"}, {"codemode", false}, {"pool", false},
                    {"headers", {{"Authorization", "Bearer " + bridge->token()}}},
                    {"timeout", {{"execution", options.turn_timeout_ms}}}}}}, &work->stop);
            const auto ready_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.timeout_ms);
            for (;;) {
                const auto servers = client.request("GET", "/api/mcp?location%5Bdirectory%5D=" + escape(directory), nullptr, &work->stop);
                bool ready = false;
                for (const auto& server : servers) if (server.at("name") == "game") {
                    const auto& status = server.at("status");
                    ready = status.at("status") == "connected";
                    if (status.at("status") != "connected" && status.at("status") != "pending")
                        throw std::runtime_error("OpenCode 游戏 MCP 连接失败：" + status.dump());
                }
                if (ready) break;
                if (work->stop.load() || std::chrono::steady_clock::now() >= ready_deadline)
                    throw std::runtime_error("OpenCode 游戏 MCP 未在时限内就绪。");
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            if (work->stop.load()) throw std::runtime_error("OpenCode 回合已取消。");
            {
                std::lock_guard<std::mutex> guard(work->mutex);
                work->initialized = true;
                // 基线也交给调用线程保存，下次请求从这里补读。
                if (!baselined) work->events.push_back({{"type", "coctrpg.baseline"}, {"seq", seq}});
            }
            live = std::thread([&] {
                while (!work->stop.load()) {
                    try { client.events("/api/event", [&](Json event) {
                        // 持久事实只能按日志顺序消费；实时流可能从任意 seq 开始。
                        if (event.value("type", std::string{}) == "session.text.delta") push(std::move(event));
                    }, work->stop, options.turn_timeout_ms, [&] {
                        std::lock_guard<std::mutex> guard(work->mutex);
                        work->live_ready = true;
                        work->changed.notify_all();
                    }); }
                    catch (const std::exception&) {}
                    if (work->stop.load()) break;
                    { std::lock_guard<std::mutex> guard(work->mutex);
                      work->events.push_back({{"type", "coctrpg.live_gap"}}); }
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            });
            {
                std::unique_lock<std::mutex> guard(work->mutex);
                if (!work->changed.wait_for(guard, std::chrono::milliseconds(options.timeout_ms),
                    [&] { return work->live_ready || work->stop.load(); }))
                    work->events.push_back({{"type", "coctrpg.live_gap"}});
            }
            // admission 的 ID 使网络失联后的重送保持幂等。
            for (int attempt = 0;; ++attempt) {
                try {
                    client.request("POST", "/api/session/" + id + "/prompt",
                        {{"id", prompt_id}, {"text", prompt}, {"delivery", "queue"}}, &work->stop);
                    break;
                } catch (const std::exception&) { if (attempt >= 2 || work->stop.load()) throw; }
            }
            bool ended = false;
            int failures = 0;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(options.turn_timeout_ms);
            while (!work->stop.load() && !ended) {
                if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("OpenCode 回合超时。");
                try {
                    std::uint64_t poll = 0;
                    bool synced = false;
                    { std::lock_guard<std::mutex> guard(mailbox->mutex); poll = ++mailbox->started_poll; }
                    client.events("/api/experimental/session/" + id + "/log?follow=false&after=" + std::to_string(seq), [&](Json e) {
                        if (e.value("type", std::string{}) == "log.synced") { synced = true; return; }
                        if (!e.contains("durable")) return;
                        const auto position = e.at("durable").at("seq").get<std::uint64_t>();
                        if (position <= seq) return;
                        seq = position;
                        const auto type = e.at("type").get<std::string>();
                        if (type == "session.execution.succeeded" || type == "session.execution.failed" ||
                            type == "session.execution.interrupted") ended = true;
                        push(std::move(e));
                    }, work->stop, options.timeout_ms);
                    if (!synced && !work->stop.load()) throw std::runtime_error("OpenCode 持久日志未读取完整。");
                    { std::lock_guard<std::mutex> guard(mailbox->mutex); mailbox->synced_poll = poll; }
                    failures = 0;
                } catch (const std::exception&) { if (++failures > 5) throw; }
                if (!ended) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!work->stop.load()) {
                const auto value = client.request("GET", "/api/experimental/session/" + id + "/export", nullptr, &work->stop);
                std::lock_guard<std::mutex> guard(work->mutex);
                work->snapshot = value;
            }
        } catch (const std::exception& error) {
            std::lock_guard<std::mutex> guard(work->mutex);
            work->error = error.what();
        }
        work->stop.store(true);
        if (live.joinable()) live.join();
        std::lock_guard<std::mutex> guard(work->mutex);
        work->done = true;
    }).detach();
}

void OpenCodeAgent::receive(Session& s) const {
    if (!s.work || !s.turn) return;
    std::deque<Json> events;
    {
        std::lock_guard<std::mutex> guard(s.work->mutex);
        events.swap(s.work->events);
        if (s.work->initialized) { s.initialized = true; s.restore_snapshot = false; }
        if (!s.work->snapshot.is_null()) s.snapshot = s.work->snapshot;
    }
    auto& turn = *s.turn;
    for (const auto& event : events) {
        const auto type = event.at("type").get<std::string>();
        if (type == "coctrpg.baseline") {
            s.seq = event.at("seq").get<std::uint64_t>(); turn.baselined = true; continue;
        }
        if (type == "coctrpg.live_gap") {
            turn.live_safe = false;
            for (auto& text : turn.texts) if (!text.ended) {
                text.received = text.published;
                text.buffer = SentenceBuffer{};
            }
            continue;
        }
        const bool durable = event.contains("durable");
        if (durable) {
            const auto seq = event.at("durable").at("seq").get<std::uint64_t>();
            if (seq <= s.seq) continue;
            s.seq = seq;
        } else {
            // 只采纳实时正文；实时终态必须等持久日志确认。
            if (!turn.live_safe || type != "session.text.delta" ||
                !turn.live_ids.insert(event.at("id").get<std::string>()).second) continue;
        }
        const auto& data = event.at("data");
        if (type == "session.text.started" || type == "session.text.delta" || type == "session.text.ended") {
            const auto key = data.at("assistantMessageID").get<std::string>() + ":" + std::to_string(data.at("ordinal").get<int>());
            auto it = std::find_if(turn.texts.begin(), turn.texts.end(), [&](const auto& t) { return t.key == key; });
            if (it == turn.texts.end()) { turn.texts.push_back(Text{}); it = turn.texts.end() - 1; it->key = key; }
            if (type == "session.text.delta" && !it->ended) {
                const auto delta = data.at("delta").get<std::string>();
                it->received += delta;
                it->buffer.append(delta);
            } else if (type == "session.text.ended") {
                const auto full = data.at("text").get<std::string>();
                if (full.compare(0, it->received.size(), it->received) != 0) {
                    // 实时断线后可能只收到后缀；已公开部分必须与持久正文完全相符。
                    if (full.compare(0, it->published.size(), it->published) != 0)
                        throw std::runtime_error("OpenCode 持久正文与已发布内容不一致。");
                    it->buffer = SentenceBuffer{};
                    it->buffer.append(full.substr(it->published.size()));
                } else it->buffer.append(full.substr(it->received.size()));
                it->received = full;
                it->ended = true;
            }
        } else if (type == "session.execution.succeeded") {
            turn.completed = true;
            for (auto& text : turn.texts) text.ended = true;
        }
        else if (type == "session.execution.failed" || type == "session.execution.interrupted") {
            if (turn.finishing) continue;
            turn.completed = true;
            turn.failure = "OpenCode 外部执行失败或中断：" + data.dump();
            turn.waiting_tool = false;
            s.mailbox->cancel();
            for (auto& text : turn.texts) if (!text.ended) {
                text.buffer = SentenceBuffer{}; text.received = text.published; text.ended = true;
            }
            s.notice = "程序通知：上一轮外部执行失败或中断，已完成游戏工具仍有效。";
            record(host().records(), "response_failed", {{"runtime", "opencode"}, {"event", event}});
        }
    }
}
bool OpenCodeAgent::publish(GroupId group, Session& s) const {
    auto& turn = *s.turn;
    for (auto& text : turn.texts) {
        auto probe = text.buffer;
        if (probe.take(text.ended).empty()) { if (!text.ended) return false; continue; }
        const auto now = std::chrono::steady_clock::now();
        if (now < turn.next_sentence) return true;
        const auto raw = text.buffer.take(text.ended);
        text.published += raw;
        const auto first = raw.find_first_not_of(" \t\r\n");
        if (first != std::string::npos) {
            const auto visible = raw.substr(first, raw.find_last_not_of(" \t\r\n") - first + 1);
            const auto message = host().send_message(group, visible);
            s.published_ids.insert(message.id);
            if (!turn.reply.text.empty()) turn.reply.text += '\n';
            turn.reply.text += visible;
            record(host().records(), "response_sentence", {{"runtime", "opencode"}, {"actor", actor()},
                {"group", group}, {"message_id", message.id}, {"text", visible}});
            turn.next_sentence = now + std::chrono::milliseconds(650);
        }
        return true;
    }
    return false;
}
bool OpenCodeAgent::tool(GroupId group, Session& s) const {
    std::shared_ptr<Invocation> call;
    {
        std::lock_guard<std::mutex> guard(s.mailbox->mutex);
        if (s.mailbox->pending.empty()) return false;
        call = s.mailbox->pending.front();
        // 收尾先补读一次入队之后的日志，防止实时流丢失的正文被中断抹掉。
        if (call->call.name == "finish_response" && s.mailbox->synced_poll < call->minimum_poll) return true;
    }
    if (call->call.name == "finish_response") receive(s);
    auto& turn = *s.turn;
    if (call->turn != turn.id) throw std::runtime_error("OpenCode 工具回合不匹配。");
    std::optional<std::string> result;
    try {
        if (call->call.name == "finish_response") {
            turn.reply.wait = finish(call->call, host(), group);
            result = Json{{"ok", true}}.dump();
            turn.finishing = true;
        } else {
            turn.tools_active = true;
            result = host().execute_tool(group, turn.id, call->call);
        }
    } catch (const std::exception& error) { result = Json{{"ok", false}, {"error", error.what()}}.dump(); }
    turn.waiting_tool = !result.has_value();
    if (!result) return true;
    {
        std::lock_guard<std::mutex> guard(s.mailbox->mutex);
        call->result = *result;
        s.mailbox->pending.pop_front();
        s.mailbox->changed.notify_all();
    }
    turn.reply.tool_results.push_back({call->call, *result});
    record(host().records(), "tool_result", {{"runtime", "opencode"}, {"actor", actor()}, {"group", group},
        {"turn", turn.id}, {"id", call->call.id}, {"name", call->call.name}, {"result", *result}});
    if (turn.finishing) {
        // 结束由游戏调度器控制，防止外部 Agent 在 finish 之后继续产生游戏效果。
        turn.completed = true;
        for (auto& text : turn.texts) text.ended = true;
        stop(s);
    }
    return true;
}

std::optional<AgentReply> OpenCodeAgent::step(GroupId group, const std::string& extra) const {
    host().require_access(ChatOperation::write, group);
    const auto current = host().group(group);
    auto& pointer = sessions_[group];
    if (pointer && pointer->history_version != current.history_version) { cancel(group); return step(group, extra); }
    if (!pointer) { pointer = std::make_unique<Session>(); pointer->history_version = current.history_version; }
    auto& s = *pointer;
    if (!s.turn) {
        auto turn = std::make_unique<Turn>();
        turn->id = ++s.next_turn;
        Json participants = Json::array();
        for (const auto& id : current.members) participants.push_back({{"id", id}, {"name", host().participant(id).name}});
        turn->prompt = "当前群：" + current.name + "；群 ID：" + std::to_string(group) +
            "；当前参与者：" + participants.dump() + "\n";
        if (!s.initialized && !s.restore_snapshot) turn->prompt += config_.context + "\n";
        const auto context = host().tool_context(group);
        if (context != s.context) { turn->prompt += "当前资料更新：\n" + context + "\n"; s.context = context; }
        turn->prompt += host().turn_context(group) + "\n" + s.notice + "\n";
        s.notice.clear();
        for (const auto& message : host().messages(group)) {
            if (message.id <= s.last_message) continue;
            s.last_message = message.id;
            if (s.published_ids.count(message.id)) continue;
            turn->prompt += Json{{"id", message.id}, {"sender", message.sender_id}, {"text", message.text}}.dump() + "\n";
        }
        turn->prompt += extra;
        s.turn = std::move(turn);
        { std::lock_guard<std::mutex> guard(s.mailbox->mutex); s.mailbox->active = true; s.mailbox->turn = s.turn->id; }
    }
    if (!s.work && !s.turn->completed) launch(group, s);
    try { receive(s); }
    catch (const std::exception& error) {
        s.turn->failure = error.what();
        s.turn->completed = true;
        s.turn->waiting_tool = false;
        stop(s);
        if (s.turn->tools_active) host().cancel_tools(group, s.turn->id);
        s.turn->tools_active = false;
        throw;
    }
    if (!s.turn->failure.empty()) {
        if (s.turn->tools_active) host().cancel_tools(group, s.turn->id);
        s.turn->tools_active = false;
        if (s.work && !s.work->stop.load()) stop(s);
        throw std::runtime_error(s.turn->failure);
    }
    if (s.work) {
        std::string error;
        { std::lock_guard<std::mutex> guard(s.work->mutex); if (s.work->done) error = s.work->error; }
        if (!error.empty() && !s.turn->finishing) {
            // 保留 turn、cursor、ledger；下一次 step 用相同 admission ID 补读。
            s.work.reset();
            throw std::runtime_error(error);
        }
    }
    if (publish(group, s)) return std::nullopt;
    if (tool(group, s)) return std::nullopt;
    if (!s.turn->completed) return std::nullopt;
    bool done = true;
    if (s.work) { std::lock_guard<std::mutex> guard(s.work->mutex); done = s.work->done; }
    if (!done) return std::nullopt;
    if (s.interruption.valid() && s.interruption.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        return std::nullopt;
    s.turn->reply.elapsed += std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - s.turn->started);
    s.notice = "程序通知：上一轮实际公开正文如下，未列出的叙述未公开：\n" + s.turn->reply.text;
    for (const auto& tool : s.turn->reply.tool_results)
        s.notice += "\n上一轮已完成工具（勿重复）：" + tool.call.name + " " + tool.call.id + " => " + tool.result;
    auto result = std::move(s.turn->reply);
    { std::lock_guard<std::mutex> guard(s.mailbox->mutex); s.mailbox->active = false; }
    s.turn.reset();
    s.work.reset();
    return result;
}
}
