#pragma once

#include "coctrpg/model_client.h"

namespace coctrpg::ai {

class OpenAIResponsesModelClient final : public ModelClient {
public:
    explicit OpenAIResponsesModelClient(ModelConfig config, Records records);
    CompactionReply compact(const std::vector<Message>& messages,
                            const std::string& fixed_context,
                            const std::string& instructions,
                            const std::vector<ToolDefinition>& tools,
                            int max_output_tokens,
                            nlohmann::json context,
                            std::shared_ptr<RequestControl> control = {}) const override;

private:
    std::string request_url() const override;
    nlohmann::json make_request(const std::vector<Message>& messages,
                               const std::vector<ToolDefinition>& tools,
                               int max_output_tokens) const override;
    ModelReply parse_response(const nlohmann::json& response) const override;
};

}  // namespace coctrpg::ai
