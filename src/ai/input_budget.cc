#include "ai/input_budget.h"

#include <algorithm>
#include <limits>
#include <utility>
#include "state.h"

namespace coctrpg::ai {
namespace {

using Json = nlohmann::json;
constexpr std::size_t kRequestOverhead = 128;
constexpr std::size_t kEntryOverhead = 64;

std::string serialize(const Message& message) {
    Json entry{{"role", message.role}, {"content", message.content}};
    if (!message.reasoning.empty()) entry["reasoning"] = message.reasoning;
    if (!message.tool_call_id.empty()) entry["tool_call_id"] = message.tool_call_id;
    for (const auto& call : message.tool_calls) {
        entry["tool_calls"].push_back(
            {{"id", call.id}, {"type", "function"},
             {"function", {{"name", call.name}, {"arguments", call.arguments}}}});
    }
    return entry.dump();
}

std::string serialize(const ToolDefinition& tool) {
    return Json{{"type", "function"},
                {"function", {{"name", tool.name}, {"description", tool.description},
                              {"parameters", Json::parse(tool.parameters)}}}}.dump();
}

std::multiset<std::string> entries(const std::vector<Message>& messages,
                                  const std::vector<ToolDefinition>& tools) {
    std::multiset<std::string> result;
    for (const auto& message : messages) result.insert(serialize(message));
    for (const auto& tool : tools) result.insert(serialize(tool));
    return result;
}

std::size_t add(std::size_t total, std::size_t value) {
    return value > std::numeric_limits<std::size_t>::max() - total
               ? std::numeric_limits<std::size_t>::max() : total + value;
}

}  // namespace

std::size_t input_cost(const Message& message) {
    return add(serialize(message).size(), kEntryOverhead);
}

std::size_t input_cost(const std::vector<Message>& messages,
                       const std::vector<ToolDefinition>& tools) {
    std::size_t total = kRequestOverhead;
    for (const auto& entry : entries(messages, tools))
        total = add(total, add(entry.size(), kEntryOverhead));
    return total;
}

std::size_t InputBudget::estimate(const std::vector<Message>& messages,
                                  const std::vector<ToolDefinition>& tools) const {
    const auto current = entries(messages, tools);
    std::size_t full = kRequestOverhead;
    for (const auto& entry : current)
        full = add(full, add(entry.size(), kEntryOverhead));
    if (!prompt_tokens_) return full;

    auto remaining = known_;
    auto measured = add(static_cast<std::size_t>(std::min<std::uint64_t>(
        *prompt_tokens_, std::numeric_limits<std::size_t>::max())), kRequestOverhead);
    for (const auto& entry : current) {
        const auto found = remaining.find(entry);
        if (found != remaining.end()) {
            remaining.erase(found);  // 相同消息出现多次时，不能重复复用同一份用量。
        } else {
            measured = add(measured, add(entry.size(), kEntryOverhead));
        }
    }
    // 不扣除被删除内容的未知 token 数；完整字节上界较小时仍可采用它。
    return std::min(full, measured);
}

void InputBudget::sent(const std::vector<Message>& messages,
                       const std::vector<ToolDefinition>& tools) {
    pending_ = entries(messages, tools);
}

void InputBudget::received(std::optional<std::uint64_t> prompt_tokens) {
    known_ = std::move(pending_);
    prompt_tokens_ = prompt_tokens;
}

Json InputBudget::save_state() const {
    return {{"known", known_}, {"prompt_tokens", prompt_tokens_ ? Json(*prompt_tokens_) : Json{}}};
}

void InputBudget::restore_state(const Json& value) {
    state::require(value.at("known").is_array());
    known_ = value.at("known").get<std::multiset<std::string>>();
    pending_.clear();
    prompt_tokens_.reset();
    if (!value.at("prompt_tokens").is_null())
        prompt_tokens_ = state::integer(value.at("prompt_tokens"));
}

}  // namespace coctrpg::ai
