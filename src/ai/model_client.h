#pragma once

#include "coctrpg/model.h"

#include <string>
#include <vector>

namespace coctrpg::ai {

struct Message {
    std::string role;
    std::string content;
    std::vector<ToolCall> tool_calls{};
    std::string tool_call_id{};
};

class ModelClient {
public:
    explicit ModelClient(ModelConfig config);
    ModelReply complete(const std::vector<Message>& messages,
                        const std::vector<ToolDefinition>& tools = {}) const;

private:
    ModelConfig config_;
};

}  // namespace coctrpg::ai
