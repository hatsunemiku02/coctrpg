#pragma once

#include "coctrpg/model_client.h"

#include <cstddef>
#include <set>

namespace coctrpg::ai {

// 每群独立使用。已发送内容复用服务返回的真实用量，新增内容仍按字节保守预留。
class InputBudget {
public:
    std::size_t estimate(const std::vector<Message>& messages,
                         const std::vector<ToolDefinition>& tools = {}) const;
    void sent(const std::vector<Message>& messages,
              const std::vector<ToolDefinition>& tools);
    void received(std::optional<std::uint64_t> prompt_tokens);
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& value);

private:
    std::multiset<std::string> known_;
    std::multiset<std::string> pending_;
    std::optional<std::uint64_t> prompt_tokens_;
};

// 未发过的摘要与单条内容仍使用完整字节上界，不依赖其他请求的用量。
std::size_t input_cost(const Message& message);
std::size_t input_cost(const std::vector<Message>& messages,
                       const std::vector<ToolDefinition>& tools = {});

}  // namespace coctrpg::ai
