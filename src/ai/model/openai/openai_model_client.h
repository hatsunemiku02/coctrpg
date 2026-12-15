#pragma once

#include "coctrpg/model_client.h"

namespace coctrpg::ai {

// 兼容 Chat Completions 的云端服务，包括原有火山方舟调用。
class OpenAIModelClient final : public ModelClient {
public:
    explicit OpenAIModelClient(ModelConfig config, Records records);

private:
    std::string request_url() const override;
    nlohmann::json make_request(const std::vector<Message>& messages,
                              const std::vector<ToolDefinition>& tools,
                              int max_output_tokens) const override;
    ModelReply parse_response(const nlohmann::json& response) const override;
};

}  // namespace coctrpg::ai
