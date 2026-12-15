#pragma once

#include "coctrpg/model_client.h"

namespace coctrpg::ai::chat_completions {

// 两个服务共用的兼容协议；思考字段名由具体客户端选择。
nlohmann::json request(const ModelConfig& config, const std::vector<Message>& messages,
                       const std::vector<ToolDefinition>& tools, int max_output_tokens,
                       const char* reasoning_field);
ModelReply reply(const nlohmann::json& response, const char* reasoning_field);

}  // namespace coctrpg::ai::chat_completions
