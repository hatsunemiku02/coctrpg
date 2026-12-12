#pragma once

#include "coctrpg/model.h"

#include <string>
#include <vector>

namespace coctrpg::ai {

// 包括已取消但尚未结束的后台请求，供调度器约束实际并行数量。
int pending_requests();

struct Message {
    std::string role;
    std::string content;
    std::vector<ToolCall> tool_calls{};
    std::string tool_call_id{};
};

class ModelClient {
public:
    explicit ModelClient(ModelConfig config, Records records = {});
    ModelReply complete(const std::vector<Message>& messages,
                        const std::vector<ToolDefinition>& tools = {},
                        int max_output_tokens = 0,
                        nlohmann::json context = nlohmann::json::object()) const;
    nlohmann::json identity() const;

private:
    ModelConfig config_;
    Records records_;
};

}  // namespace coctrpg::ai
