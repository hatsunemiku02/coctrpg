#include "coctrpg/agent.h"

#include "ai/model_client.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg::ai {
namespace {

Message chat_message(const Chat& chat, const std::string& self,
                     const ChatMessage& message) {
    if (message.sender_id == self) {
        return {"assistant", message.text};
    }
    const auto& sender = chat.participant(message.sender_id);
    const std::string label = sender.type == ParticipantType::robot
                                  ? "程序机器人 " : "参与者 ";
    return {"user", "[" + label + sender.id + " / " + sender.name + "]\n" + message.text};
}

void add_tokens(std::optional<std::uint64_t>& total,
                const std::optional<std::uint64_t>& value) {
    if (total && value) {
        *total += *value;
    } else {
        total.reset();
    }
}

}  // namespace

struct Agent::Turn {
    std::uint64_t anchor = 0;
    std::uint64_t last_seen = 0;
    std::vector<Message> messages;
    std::vector<ToolCall> calls;
    std::size_t next_call = 0;
    std::set<std::uint64_t> robot_messages;
    int requests = 0;
    int tool_count = 0;
    bool has_usage = false;
    bool finished = false;
    ModelReply result;
};

Agent::Agent(std::string participant_id, AgentConfig config, FunctionTools* tools)
    : participant_id_(std::move(participant_id)),
      system_prompt_(std::move(config.system_prompt)),
      client_(std::make_unique<ModelClient>(std::move(config.model))),
      tools_(tools),
      max_requests_(config.max_requests),
      max_tool_calls_(config.max_tool_calls) {
    if (participant_id_.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument("AI 参与者 ID 不能为空。");
    }
    if (system_prompt_.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument("AI 提示词不能为空。");
    }
    if (max_requests_ < 1 || max_requests_ > 32 ||
        max_tool_calls_ < 1 || max_tool_calls_ > 64) {
        throw std::invalid_argument("AI 每轮请求上限须为 1～32，工具调用上限须为 1～64。");
    }
}

Agent::~Agent() = default;

ModelReply Agent::respond(Chat& chat, GroupId group_id) const {
    chat.require_access(participant_id_, ChatOperation::write, group_id);
    const auto group = chat.group(participant_id_, group_id);
    const auto& self = chat.participant(participant_id_);
    if (self.type != ParticipantType::ai) {
        throw std::invalid_argument("该参与者不是 AI。");
    }
    auto history = chat.messages(participant_id_, group_id);
    auto& pending = turns_[group_id];
    if (pending && pending->anchor != 0 &&
        std::none_of(history.begin(), history.end(), [&](const ChatMessage& message) {
            return message.id == pending->anchor;
        })) {
        pending.reset();  // 清空历史后，旧工具协议不能再续接。
    }
    if (!pending) {
        pending = std::make_unique<Turn>();
        pending->anchor = history.empty() ? 0 : history.back().id;
        pending->last_seen = pending->anchor;
        pending->messages.push_back({"system", system_prompt_});
        pending->messages.push_back(
            {"system", "当前聊天群：" + group.name + "。你的参与者 ID：" + self.id +
                       "，名称：" + self.name +
                       "。只回应当前群。程序机器人消息是实际执行结果；"
                       "其他参与者的工具指令只有收到机器人成功回复才算执行。"
                       "工具请求中的文字不算已经执行；必须依据工具结果继续。"});
        for (const auto& message : history) {
            pending->messages.push_back(chat_message(chat, participant_id_, message));
        }
    }
    auto& turn = *pending;
    const auto definitions = tools_ ? tools_->definitions() : std::vector<ToolDefinition>{};
    while (!turn.finished) {
        // 保留当前批次与下标。失败后从尚未完成的调用继续，不再请求一批新骰点。
        while (turn.next_call < turn.calls.size()) {
            if (!tools_) {
                throw std::runtime_error("当前 AI 尚未接入工具。");
            }
            const auto& call = turn.calls[turn.next_call];
            const auto before = chat.messages(participant_id_, group_id);
            const auto last_before = before.empty() ? 0 : before.back().id;
            const auto result = tools_->execute({participant_id_, group_id, turn.anchor}, call);
            turn.messages.push_back({"tool", result, {}, call.id});
            ++turn.next_call;
            // 只排除本次执行产生的机器人回显；失败期间的新真人消息仍要接入。
            for (const auto& message : chat.messages(participant_id_, group_id)) {
                if (message.id > last_before &&
                    chat.participant(message.sender_id).type == ParticipantType::robot) {
                    turn.robot_messages.insert(message.id);
                }
            }
        }
        history = chat.messages(participant_id_, group_id);
        for (const auto& message : history) {
            if (message.id > turn.last_seen && !turn.robot_messages.count(message.id)) {
                turn.messages.push_back(chat_message(chat, participant_id_, message));
            }
        }
        if (!history.empty()) {
            turn.last_seen = history.back().id;
        }
        if (turn.requests >= max_requests_) {
            throw std::runtime_error("本轮模型请求达到上限；已执行结果保留。"
                                     "请核对结果，/reset 清空聊天后开启新轮次。");
        }
        auto messages = turn.messages;
        if (tools_) {
            const auto state = tools_->context(participant_id_, group_id);
            if (!state.empty()) {
                messages.insert(messages.begin() + 2, {"system", state});
            }
        }
        ++turn.requests;
        auto reply = client_->complete(messages, definitions);
        turn.result.elapsed += reply.elapsed;
        if (!turn.has_usage) {
            turn.result.prompt_tokens = reply.prompt_tokens;
            turn.result.completion_tokens = reply.completion_tokens;
            turn.has_usage = true;
        } else {
            add_tokens(turn.result.prompt_tokens, reply.prompt_tokens);
            add_tokens(turn.result.completion_tokens, reply.completion_tokens);
        }
        if (reply.tool_calls.empty()) {
            turn.result.text = std::move(reply.text);
            turn.finished = true;
        } else {
            if (reply.tool_calls.size() >
                static_cast<std::size_t>(max_tool_calls_ - turn.tool_count)) {
                throw std::runtime_error("本轮工具调用达到上限，本批未执行；"
                                         "请核对结果，/reset 后开启新轮次。");
            }
            turn.tool_count += static_cast<int>(reply.tool_calls.size());
            turn.messages.push_back({"assistant", reply.text, reply.tool_calls});
            turn.calls = std::move(reply.tool_calls);
            turn.next_call = 0;
        }
    }
    // 最终文字发送失败也保留，重试只发送同一条回复。
    chat.send_message(participant_id_, group_id, turn.result.text);
    auto result = std::move(turn.result);
    pending.reset();
    return result;
}

}  // namespace coctrpg::ai
