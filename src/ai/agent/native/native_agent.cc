#include "ai/agent/native/native_agent.h"
#include "ai/agent/native/native_context.h"
#include "ai/agent/native/native_state.h"
#include "ai/agent/native/native_turn.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace coctrpg::ai {
namespace {
using Json = nlohmann::json;

ToolDefinition finish_definition() {
    return {"finish_response",
            "结束本轮并决定下一次等待条件。可以单独调用；若只剩收尾性的进度写入，"
            "请把正文、允许收尾的进度工具和 finish_response 一起提交，并把 finish_response 放在最后。"
            "程序确认同批写入成功后发布剩余正文并结束。不能与检定、掷骰、检索或其他需要解读结果的工具同批。"
            "公开回复写在 assistant 正文中，完整短句逐句即时发布，无需重复。"
            "已发布正文不可撤回，只能依据已确认的事实；尚未执行工具的结果须先调用工具再叙述。"
            "工具参数只控制等待，不承载回复。本轮没有正文表示不公开发言；"
            "wait_for 是当前群真人参与者 ID。"
            "收齐这些人的新发言并安静后再次回应；有新消息时等待上限也会触发。",
            R"({"type":"object","properties":{"wait_for":{"type":"array","items":{"type":"string"}},"quiet_ms":{"type":"integer","minimum":0,"maximum":60000},"max_wait_ms":{"type":"integer","minimum":1,"maximum":600000}},"required":["wait_for","quiet_ms","max_wait_ms"],"additionalProperties":false})"};
}

WaitCondition finish_result(
    const ToolCall& call, const AgentHost& chat, const ChatGroup& group) {
    const auto data = Json::parse(call.arguments, nullptr, false);
    if (!data.is_object() || data.size() != 3 ||
        !data.contains("wait_for") || !data["wait_for"].is_array() ||
        !data.contains("quiet_ms") || !data["quiet_ms"].is_number_integer() ||
        !data.contains("max_wait_ms") || !data["max_wait_ms"].is_number_integer() ||
        data["quiet_ms"] < 0 || data["quiet_ms"] > 60000 ||
        data["max_wait_ms"] < 1 || data["max_wait_ms"] > 600000 ||
        data["max_wait_ms"] < data["quiet_ms"]) {
        throw std::runtime_error("finish_response 参数无效：须提供真人等待名单和合法等待时间。");
    }
    WaitCondition wait;
    wait.quiet_ms = data["quiet_ms"].get<int>();
    wait.max_wait_ms = data["max_wait_ms"].get<int>();
    std::set<std::string> ids;
    for (const auto& id : data["wait_for"]) {
        if (!id.is_string()) {
            throw std::runtime_error("finish_response 等待名单必须是参与者 ID 字符串。");
        }
        const auto value = id.get<std::string>();
        if (std::find(group.members.begin(), group.members.end(), value) ==
                group.members.end() ||
            chat.participant(value).type != ParticipantType::human ||
            !ids.insert(value).second) {
            throw std::runtime_error("finish_response 只能等待当前群真人，且 ID 不能重复。");
        }
        wait.participants.push_back(value);
    }
    return wait;
}

bool is_finish_call(const ToolCall& call) { return call.name == "finish_response"; }

bool successful_tool_message(const Message& message) {
    const auto result = Json::parse(message.content, nullptr, false);
    return message.role == "tool" && result.is_object() && result.value("ok", Json{}) == true;
}

void record_finish(const Records& records, const ToolCall& call, const Json& result) {
    record(records, "tool_requested",
           {{"id", call.id}, {"name", call.name}, {"arguments", call.arguments}});
    record(records, "tool_result",
           {{"id", call.id}, {"name", call.name}, {"arguments", call.arguments},
            {"ok", result.at("ok")}, {"deduplicated", false}, {"result", result}});
}

// packaged_task 的 future 可以立即销毁；取消不等待网络线程。
std::future<ModelReply> send(std::shared_ptr<ModelClient> client,
                            std::vector<Message> messages,
                            std::vector<ToolDefinition> definitions, int output, Json context,
                            std::shared_ptr<RequestControl> control, bool allow_tools) {
    auto ticket = std::make_shared<AgentActivity>();
    std::packaged_task<ModelReply()> task(
        [ticket = std::move(ticket), client = std::move(client), messages = std::move(messages),
         definitions = std::move(definitions), output, context = std::move(context),
         control = std::move(control), allow_tools] {
            return client->complete(messages, definitions, output, context, control, allow_tools);
        });
    auto result = task.get_future();
    std::thread(std::move(task)).detach();
    return result;
}

bool terminal_pending(const native::Turn& turn) {
    return turn.next_call < turn.calls.size() &&
        std::any_of(turn.calls.begin(), turn.calls.end(), is_finish_call);
}

}  // namespace

using native::validate_config;

NativeAgent::NativeAgent(AgentHost host, AgentConfig config)
    : Agent(std::move(host)),
      participant_id_(actor()),
      config_(std::move(config)),
      client_(ModelClient::create(config_.model, this->host().records())),
      records_(this->host().records()) {
    if (config_.model.reasoning_effort.empty()) config_.model.reasoning_effort = "high";
    validate_config(participant_id_, config_);
}

void NativeAgent::set_reasoning_effort(const std::string& effort) {
    auto model = config_.model;
    model.reasoning_effort = effort.empty() ? "high" : effort;
    auto client = ModelClient::create(model, records_);
    config_.model = std::move(model);
    client_ = std::move(client);
}

void NativeAgent::set_thinking_budget(std::optional<int> budget) {
    if (budget && (*budget < -1 || *budget == 0))
        throw std::invalid_argument("回合思考上限须为正整数或 -1（不设上限）。");
    auto model = config_.model;
    model.thinking_budget = budget;
    auto client = ModelClient::create(model, records_);
    config_.model = std::move(model);
    client_ = std::move(client);
}

Json NativeAgent::thinking_state(GroupId group) const {
    Json result{{"reasoning_effort", config_.model.reasoning_effort},
                {"thinking_budget", config_.model.thinking_budget
                    ? Json(*config_.model.thinking_budget) : Json{}}};
    const auto found = sessions_.find(group);
    result["active_turn"] = found != sessions_.end() && found->second->turn
        ? found->second->turn->thinking_state() : Json{};
    return result;
}

NativeAgent::~NativeAgent() {
    if (host().has_tools()) for (const auto& item : sessions_)
        if (item.second->turn && item.second->turn->tools_active)
            host().cancel_tools(item.first, item.second->turn->anchor);
}

bool NativeAgent::waiting_for_tool(GroupId group) const {
    const auto found = sessions_.find(group);
    return found != sessions_.end() && found->second->turn &&
           found->second->turn->waiting_for_tool;
}

void NativeAgent::cancel(GroupId group) const {
    if (sessions_.count(group)) {
        if (host().has_tools() && sessions_.at(group)->turn && sessions_.at(group)->turn->tools_active)
            host().cancel_tools(group, sessions_.at(group)->turn->anchor);
        record(records_, "agent_cancelled", {{"actor", participant_id_}, {"group", group}});
    }
    sessions_.erase(group);
}

bool NativeAgent::interrupt(GroupId group) const {
    const auto& chat = host();
    chat.require_access(ChatOperation::write, group);
    const auto found = sessions_.find(group);
    if (found == sessions_.end() || !found->second->turn) return false;
    auto& session = *found->second;
    auto& turn = *session.turn;
    Recorder::Scope scope({{"actor", participant_id_}, {"group", group},
                           {"turn", turn.anchor}, {"activity_id", turn.activity_id}});
    if (turn.control) turn.control->cancel();
    if (turn.tools_active) host().cancel_tools(group, turn.anchor);
    const auto discarded = turn.publication.interrupt(turn.protocol);
    while (turn.next_call < turn.calls.size()) {
        const auto& call = turn.calls[turn.next_call++];
        const Json result{{"ok", false}, {"skipped", true}, {"interrupted", true},
                          {"error", "玩家打断本轮，此工具未执行。"}};
        turn.protocol.push_back({"tool", result.dump(), {}, call.id});
        record(records_, "tool_skipped", {{"id", call.id}, {"name", call.name},
               {"arguments", call.arguments}, {"result", result}});
    }
    validate_messages(turn.protocol);
    session.history.insert(session.history.end(), turn.protocol.begin(), turn.protocol.end());
    session.history.push_back({"system", "程序通知：玩家已打断上一轮。已发布正文和成功执行的工具"
        "仍然有效；未发布叙述和标记 interrupted/skipped 的工具均未发生。"
        "根据玩家最新输入继续，勿重复执行已有检定或修改。"});
    session.sync(chat, participant_id_, group, turn.publication.published_ids());
    record(records_, "turn_interrupted", {{"published_text", turn.result.text},
        {"discarded_text", discarded}, {"completed_tools", turn.result.tool_results.size()}});
    session.turn.reset();
    return true;
}

bool NativeAgent::request_limit_reached(GroupId group) const {
    const auto found = sessions_.find(group);
    return found != sessions_.end() && found->second->turn &&
           found->second->turn->request_limit_reached;
}

void NativeAgent::resolve_request_limit(GroupId group, RequestLimitAction action) const {
    if (!request_limit_reached(group))
        throw std::runtime_error("当前 AI 没有等待管理员处理的次数限制。");
    auto& turn = *sessions_.at(group)->turn;
    if (action != RequestLimitAction::continue_response &&
        action != RequestLimitAction::finish_response)
        throw std::invalid_argument("次数限制处理方式无效。");
    const auto previous_requests = turn.requests;
    const auto previous_tool_count = turn.tool_count;
    if (action == RequestLimitAction::continue_response) {
        turn.requests = 0;
        turn.tool_count = 0;
        turn.compaction.reset();
    } else {
        // 收束时补齐尚未执行的工具结果，避免把悬空工具协议发给模型。
        // 这些是明确跳过的请求，不能算作真实执行或再次掷骰。
        while (turn.next_call < turn.calls.size()) {
            const auto& call = turn.calls[turn.next_call];
            const auto result = Json{{"ok", false}, {"skipped", true},
                {"error", "管理员选择直接输出本轮结果，此工具未执行。"}}.dump();
            turn.protocol.push_back({"tool", result, {}, call.id});
            record(records_, "tool_skipped", {{"actor", participant_id_}, {"group", group},
                {"turn", turn.anchor}, {"id", call.id}, {"name", call.name},
                {"arguments", call.arguments}, {"result", result}});
            ++turn.next_call;
        }
        turn.waiting_for_tool = false;
    }
    turn.final_response = action == RequestLimitAction::finish_response;
    turn.request_limit_reached = false;
    record(records_, "request_limit_resolved",
           {{"actor", participant_id_}, {"group", group}, {"turn", turn.anchor},
            {"action", turn.final_response ? "finish" : "continue"},
            {"previous_requests", previous_requests}, {"requests", turn.requests},
            {"previous_tool_count", previous_tool_count}, {"tool_count", turn.tool_count},
            {"completed_tools", turn.result.tool_results.size()},
            {"pending_tools", turn.calls.size() - turn.next_call}});
}

void NativeAgent::pause_tools(Turn& turn) const {
    turn.request_limit_reached = true;
    record(records_, "tool_limit_reached", {
        {"tool_count", turn.tool_count}, {"tool_limit", config_.max_tool_calls},
        {"completed_tools", turn.result.tool_results.size()},
        {"pending_tools", turn.calls.size() - turn.next_call}});
    record(records_, "response_activity", {{"phase", "waiting_limit"}});
    throw std::runtime_error(
        "本轮工具调用达到上限，待执行工具已保留；请管理员 /continue 继续，或 /finish 直接输出已有结果。");
}

bool NativeAgent::receive_response(const ChatGroup& group, Session& session,
                                  const std::vector<ToolDefinition>& definitions) const {
    const auto& chat = host();
    const auto group_id = group.id;
    auto& turn = *session.turn;
    const auto network_ready = turn.pending.valid() &&
        turn.pending.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
    // 一次 step 最多发布一句；已完成的网络先检查完整性，避免失败后继续播放缓冲。
    if (!network_ready && (!terminal_pending(turn) || turn.publication.has_legacy()) &&
        turn.publication.publish(chat, group_id, records_, turn.result, !turn.pending.valid()))
        return true;
    if (!network_ready && turn.pending.valid() && turn.control) {
        const auto delta = turn.control->take();
        if (!delta.empty()) {
            turn.publication.append_delta(delta);
            turn.publication.publish(chat, group_id, records_, turn.result, false);
            return true;
        }
    }

    if (turn.pending.valid()) {
        if (turn.pending.wait_for(std::chrono::milliseconds(0)) !=
            std::future_status::ready) {
            return true;
        }
        // get 失败只丢弃此次 HTTP；保留上下文、case 和已完成的工具。
        ModelReply reply;
        try {
            reply = turn.pending.get();
        } catch (...) {
            record(records_, "response_thinking_usage", turn.settle_thinking(nullptr));
            turn.publication.failed_request(turn.protocol, records_, "network_or_protocol_failure");
            throw;
        }
        record(records_, "response_thinking_usage", turn.settle_thinking(&reply));
        turn.account(reply);
        session.budget.received(reply.prompt_tokens);
        if (reply.truncated) {
            turn.publication.failed_request(turn.protocol, records_, "truncated");
            if (turn.publication.has_published())
                throw std::runtime_error("模型回复被截断，已发布正文保留；请发送新消息或 /interrupt 后继续。");
            const auto next_output = std::min(
                turn.output_tokens * 2,
                std::max(config_.max_output_tokens, config_.context_window_tokens / 2));
            record(records_, "response_truncated",
                   {{"output_tokens_limit", turn.output_tokens},
                    {"retry", turn.truncated_retries + 1},
                    {"next_output_tokens_limit", next_output}});
            if (turn.truncated_retries >= 2 || next_output <= turn.output_tokens)
                throw std::runtime_error("模型回复连续被截断，自动恢复已停止；已执行工具和原上下文保留。");
            ++turn.truncated_retries;
            turn.output_tokens = next_output;
            return true;
        }
        if (turn.final_response && !reply.tool_calls.empty())
            throw std::runtime_error("本轮已要求直接输出结果，模型仍请求工具；未执行，可用 /reply 重试收束。");
        if (reply.tool_calls.empty()) {
            turn.publication.append_text(reply.text);
            turn.protocol.push_back({"assistant", reply.text, {}, {}, std::move(reply.reasoning),
                                     std::move(reply.response_items)});
            turn.publication.accept(turn.protocol.size() - 1);
            turn.finished = true;
        } else {
            const auto terminal = std::find_if(
                reply.tool_calls.begin(), reply.tool_calls.end(), is_finish_call);
            const bool finishing = terminal != reply.tool_calls.end();
            std::string batch_error;
            if (finishing) {
                // 在任何写入之前校验收尾计划，避免错误批次产生副作用。
                try {
                    if (std::next(terminal) != reply.tool_calls.end() ||
                        !std::all_of(reply.tool_calls.begin(), terminal, [&](const ToolCall& call) {
                            return std::any_of(definitions.begin(), definitions.end(),
                                [&](const ToolDefinition& tool) {
                                    return tool.name == call.name && tool.can_finish_response;
                                });
                        })) {
                        throw std::runtime_error(
                            "finish_response 必须独立调用，或放在允许收尾的进度写入之后。");
                    }
                    finish_result(*terminal, chat, group);
                } catch (const std::exception& error) {
                    batch_error = std::string(error.what()) +
                        " 本批工具未执行，未发布正文不采用；已发布正文保留，如有错误请纠正。";
                }
            } else {
                turn.publication.append_text(reply.text);
            }
            turn.protocol.push_back(
                {"assistant", reply.text, reply.tool_calls, {}, std::move(reply.reasoning),
                 std::move(reply.response_items)});
            turn.publication.accept(turn.protocol.size() - 1);
            turn.calls = std::move(reply.tool_calls);
            turn.next_call = 0;
            if (!batch_error.empty()) {
                turn.publication.discard_pending();
                for (const auto& call : turn.calls) {
                    const Json result{{"ok", false}, {"skipped", true}, {"error", batch_error}};
                    turn.protocol.push_back({"tool", result.dump(), {}, call.id});
                    if (is_finish_call(call)) {
                        record_finish(records_, call, result);
                    } else {
                        record(records_, "tool_skipped",
                               {{"id", call.id}, {"name", call.name},
                                {"arguments", call.arguments}, {"result", result}});
                    }
                    ++turn.next_call;
                }
            } else if (turn.calls.size() - (finishing ? 1 : 0) >
                       static_cast<std::size_t>(config_.max_tool_calls - turn.tool_count)) {
                pause_tools(turn);
            }
        }
    }
    return false;
}

bool NativeAgent::advance_tools(const ChatGroup& group, Session& session) const {
    const auto& chat = host();
    const auto group_id = group.id;
    auto& turn = *session.turn;
    if (!terminal_pending(turn) && turn.publication.publish(chat, group_id, records_, turn.result, true))
        return true;
    while (turn.next_call < turn.calls.size()) {
        const auto& call = turn.calls[turn.next_call];
        if (is_finish_call(call)) {
            // 工具协议最后一个组包含正文和已执行的结果。用同一组验证收尾，
            // 因此暂停和读档不需要另一份正文或重复执行已经写入的工具。
            const auto first_result = turn.protocol.end() - turn.next_call;
            std::string failure;
            if (std::all_of(first_result, turn.protocol.end(), successful_tool_message)) {
                try {
                    turn.result.wait = finish_result(call, chat, group);
                } catch (const std::exception& error) {
                    failure = error.what();
                }
            } else {
                failure = "本批有写入失败。请根据各工具回执修正失败项；已成功的写入不必重做。";
            }
            const auto result = failure.empty()
                ? Json{{"ok", true}, {"wait", *turn.result.wait}}
                : Json{{"ok", false}, {"error", failure +
                    " 本批未发布正文不采用，请根据真实结果纠正；已发布正文不用重复。"}};
            if (failure.empty()) {
                turn.publication.append_text(std::prev(first_result)->content);
                turn.finished = true;
            } else {
                record(records_, "response_discarded", {{"text", turn.publication.pending_text()},
                    {"reason", "terminal_batch_failure"}});
                turn.publication.discard_pending();
            }
            turn.protocol.push_back({"tool", result.dump(), {}, call.id});
            record_finish(records_, call, result);
            ++turn.next_call;
            continue;
        }
        if (turn.tool_count >= config_.max_tool_calls) pause_tools(turn);
        if (!host().has_tools()) {
            throw std::runtime_error("当前 AI 尚未接入工具。");
        }
        chat.require_access(ChatOperation::write, group_id);
        chat.require_access(ChatOperation::read, group_id);
        turn.tools_active = true;
        const auto result = host().execute_tool(group_id, turn.anchor, call);
        if (!result) {
            if (!turn.waiting_for_tool)
                record(records_, "response_activity",
                       {{"phase", "waiting_for_tool"}, {"tools", {call.name}}});
            turn.waiting_for_tool = true;
            return true;
        }
        turn.waiting_for_tool = false;
        turn.protocol.push_back({"tool", *result, {}, call.id});
        turn.result.tool_results.push_back({call, *result});
        ++turn.tool_count;
        ++turn.next_call;
        // 给终端处理玩家输入的机会，不在同一次调度中连续执行整批工具。
        return true;
    }
    return false;
}

void NativeAgent::start_request(GroupId group_id, Session& session,
    std::vector<ToolDefinition> definitions, native::RequestContext context) const {
    auto& turn = *session.turn;
    auto& messages = context.messages;
    const auto estimated_input = context.estimated_input;
    const auto budget = context.budget;
    session.budget.sent(messages, definitions);
    std::vector<std::string> completed_tools;
    for (const auto& call : turn.calls) completed_tools.push_back(call.name);
    record(records_, "response_activity",
           {{"phase", turn.final_response ? "final_response" : "response"},
            {"tools", completed_tools}});
    auto model = config_.model;
    model.reasoning_effort = turn.reasoning_effort;
    model.thinking_budget = turn.thinking_budget;
    // Ollama 的 0 触发固定收束序列，保留原档位与提示词前缀。
    if (turn.thinking_budget && *turn.thinking_budget > 0)
        model.thinking_budget = turn.thinking_remaining();
    auto client = ModelClient::create(std::move(model), records_);
    turn.publication.begin_request();
    turn.control = std::make_shared<RequestControl>();
    turn.reserve_thinking();
    turn.pending = send(std::move(client), std::move(messages), std::move(definitions),
                        turn.output_tokens,
                        {{"actor", participant_id_}, {"group", group_id}, {"turn", turn.anchor},
                         {"activity_id", turn.activity_id},
                         {"purpose", "response"},
                         {"attempt", turn.requests + 1},
                         {"thinking", turn.thinking_state()},
                         {"estimated_input_tokens", estimated_input},
                         {"input_tokens_limit", budget}}, turn.control, !turn.final_response);
    ++turn.requests;
}

std::optional<AgentReply> NativeAgent::step(GroupId group_id,
                                          const std::string& extra_prompt) const {
    const auto& chat = host();
    ChatGroup group;
    try {
        chat.require_access(ChatOperation::write, group_id);
        group = chat.group(group_id);
        if (chat.participant(participant_id_).type != ParticipantType::ai ||
            std::find(group.members.begin(), group.members.end(), participant_id_) ==
                group.members.end()) {
            throw std::runtime_error("只有当前群 AI 成员可以回应。");
        }
    } catch (...) {
        cancel(group_id);
        throw;
    }
    auto& session_ptr = sessions_[group_id];
    if (!session_ptr || session_ptr->history_version != group.history_version) {
        if (session_ptr && session_ptr->turn && session_ptr->turn->tools_active)
            host().cancel_tools(group_id, session_ptr->turn->anchor);
        session_ptr = std::make_unique<Session>();
        session_ptr->history_version = group.history_version;
    }
    auto& session = *session_ptr;
    if (!session.turn) {
        session.sync(chat, participant_id_, group_id);
        session.turn = std::make_unique<Turn>();
        session.turn->anchor = session.cursor;
        session.turn->extra_prompt = extra_prompt;
        session.turn->output_tokens = config_.max_output_tokens;
        session.turn->capture_thinking(config_.model);
        record(records_, "turn_started", {{"actor", participant_id_}, {"group", group_id},
               {"turn", session.turn->anchor}, {"activity_id", session.turn->activity_id},
               {"extra_prompt", extra_prompt}});
    }
    auto& turn = *session.turn;
    Recorder::Scope scope({{"actor", participant_id_}, {"group", group_id}, {"turn", turn.anchor},
                           {"activity_id", turn.activity_id}});
    if (turn.request_limit_reached)
        throw std::runtime_error("AI 已暂停，等待管理员 /continue 继续或 /finish 直接输出结果。");
    if (!turn.context_snapshot) {
        // 旧暂停存档没有快照；恢复时在执行待处理工具之前补取一次。
        chat.require_access(ChatOperation::read, group_id);
        turn.context_snapshot = host().turn_context(group_id);
    }
    auto definitions = host().tool_definitions();
    definitions.push_back(finish_definition());
    if (turn.compaction.waiting()) return std::nullopt;
    if (receive_response(group, session, definitions)) return std::nullopt;
    if (advance_tools(group, session)) return std::nullopt;
    if (turn.finished) {
        if (turn.publication.publish(chat, group_id, records_, turn.result, true)) return std::nullopt;
        session.history.insert(session.history.end(), turn.protocol.begin(), turn.protocol.end());
        session.sync(chat, participant_id_, group_id, turn.publication.published_ids());
        auto result = std::move(turn.result);
        record(records_, "turn_finished", {{"text", result.text},
               {"wait", result.wait ? Json(*result.wait) : Json{}}});
        if (turn.tools_active) host().cancel_tools(group_id, turn.anchor);
        session.turn.reset();
        return result;
    }

    auto context = native::prepare_context(chat, config_, group, session, definitions);
    if (native::advance_compaction(chat, config_, client_, group_id, session, definitions, context))
        return std::nullopt;
    start_request(group_id, session, std::move(definitions), std::move(context));
    return std::nullopt;
}

}  // namespace coctrpg::ai
