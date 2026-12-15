#include "ai/agent/native/native_turn.h"

#include <atomic>
#include <algorithm>

namespace coctrpg::ai::native {
namespace {
using Json = nlohmann::json;
std::atomic<std::uint64_t> next_activity{0};

Message chat_message(const AgentHost& chat, const std::string& self,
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

Turn::Turn() : activity_id(++next_activity) {}
Turn::~Turn() { if (control) control->cancel(); }

void Turn::capture_thinking(const ModelConfig& model) {
    reasoning_effort = model.reasoning_effort.empty() ? "high" : model.reasoning_effort;
    thinking_budget = model.thinking_budget;
}

bool Turn::thinking_enabled() const {
    return reasoning_effort != "off" && reasoning_effort != "none";
}

std::optional<int> Turn::thinking_remaining() const {
    if (!thinking_enabled()) return 0;
    if (!thinking_budget || *thinking_budget < 0) return std::nullopt;
    return static_cast<int>(*thinking_budget -
        std::min<std::uint64_t>(*thinking_budget, thinking_used));
}

Json Turn::thinking_state() const {
    const auto remaining = thinking_remaining();
    return {{"reasoning_effort", reasoning_effort},
            {"thinking_budget", thinking_budget ? Json(*thinking_budget) : Json{}},
            {"used_tokens", thinking_used}, {"estimated", thinking_estimated},
            {"reserved_tokens", pending_thinking ? *pending_thinking : 0},
            {"remaining_tokens", remaining ? Json(*remaining) : Json{}}};
}

void Turn::reserve_thinking() {
    // 网络失败或用量缺失也不能凭空补回预算；已知用量再退回未使用部分。
    pending_thinking = thinking_remaining();
    if (pending_thinking) thinking_used += *pending_thinking;
}

Json Turn::settle_thinking(const ModelReply* reply) {
    const auto tokens = reply ? (reply->reasoning_tokens ? reply->reasoning_tokens
                                                       : reply->completion_tokens)
                              : std::optional<std::uint64_t>{};
    const auto source = !thinking_enabled() ? "disabled" :
        reply && reply->reasoning_tokens ? "reasoning_tokens" :
        tokens ? "completion_tokens_upper_bound" : "usage_unknown";
    if (thinking_enabled()) {
        if (pending_thinking) {
            const auto charged = tokens ? std::min<std::uint64_t>(*pending_thinking, *tokens)
                                        : static_cast<std::uint64_t>(*pending_thinking);
            thinking_used -= *pending_thinking - charged;
        } else if (tokens) {
            thinking_used += *tokens;
        }
        if (!reply || !reply->reasoning_tokens) thinking_estimated = true;
    }
    pending_thinking.reset();
    auto status = thinking_state();
    status["usage_source"] = source;
    status["reported_tokens"] = tokens ? Json(*tokens) : Json{};
    return status;
}

void Turn::account(const ModelReply& reply) {
    result.elapsed += reply.elapsed;
    if (!has_usage) {
        result.prompt_tokens = reply.prompt_tokens;
        result.completion_tokens = reply.completion_tokens;
        result.reasoning_tokens = reply.reasoning_tokens;
        has_usage = true;
    } else {
        add_tokens(result.prompt_tokens, reply.prompt_tokens);
        add_tokens(result.completion_tokens, reply.completion_tokens);
        add_tokens(result.reasoning_tokens, reply.reasoning_tokens);
    }
}

void Turn::erase_protocol_prefix(std::size_t count) {
    protocol.erase(protocol.begin(), protocol.begin() + count);
    publication.erase_prefix(count);
}

void Session::sync(const AgentHost& chat, const std::string& self, GroupId group,
          const std::set<std::uint64_t>& skip) {
    for (const auto& message : chat.messages(group)) {
        if (message.id <= cursor) continue;
        // 本轮最终回复已保存在模型协议中；仍接收请求期间到来的其他消息。
        if (!skip.count(message.id)) history.push_back(chat_message(chat, self, message));
        cursor = message.id;
    }
}

}  // namespace coctrpg::ai::native
