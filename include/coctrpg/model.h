#pragma once

#include "coctrpg/agent_config.h"
#include "coctrpg/agent_types.h"

namespace coctrpg {

struct ModelReply : AgentReply {
    std::vector<ToolCall> tool_calls;
    // 原生后端内部协议，不作为公开聊天投递。
    std::string reasoning{};
    bool truncated = false;
    // Responses 完整输出（加密思考、phase 等），由原生后端原样保留。
    nlohmann::json response_items = nlohmann::json::array();
};

}  // namespace coctrpg
