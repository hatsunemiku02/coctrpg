#include "ai/agent/native/input_budget.h"

#include <algorithm>
#include <cmath>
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
    if (!message.response_items.empty()) entry["response_items"] = message.response_items;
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
    if (!prompt_tokens_ || *prompt_tokens_ == 0) return full;

    auto remaining = known_;
    std::size_t known_cost = 0, retained_cost = 0, new_cost = 0;
    for (const auto& entry : known_)
        known_cost = add(known_cost, add(entry.size(), kEntryOverhead));
    for (const auto& entry : current) {
        const auto found = remaining.find(entry);
        if (found != remaining.end()) {
            remaining.erase(found);  // 相同消息出现多次时，不能重复复用同一份用量。
            retained_cost = add(retained_cost, add(entry.size(), kEntryOverhead));
        } else {
            new_cost = add(new_cost, add(entry.size(), kEntryOverhead));
        }
    }
    // 同一会话用实际 token/字节比例校准新增内容，额外预留 20%。
    // 否则中文原文及工具 JSON 每个 UTF-8 字节都占一个 token，容易误触发压缩。
    const auto retained_tokens = known_cost == 0 ? 0.0L :
        std::ceil(static_cast<long double>(*prompt_tokens_) * retained_cost / known_cost);
    const auto new_tokens = known_cost == 0 ? static_cast<long double>(new_cost) :
        std::ceil(static_cast<long double>(*prompt_tokens_) * new_cost / known_cost * 1.2L);
    const auto maximum = std::numeric_limits<std::size_t>::max();
    auto measured = add(kRequestOverhead, retained_tokens >= static_cast<long double>(maximum)
                                             ? maximum : static_cast<std::size_t>(retained_tokens));
    measured = add(measured, new_tokens >= static_cast<long double>(maximum)
                                   ? maximum : static_cast<std::size_t>(new_tokens));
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
