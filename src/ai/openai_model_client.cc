#include "ai/openai_model_client.h"

#include "ai/chat_completions.h"

#include <stdexcept>
#include <utility>

namespace coctrpg::ai {

OpenAIModelClient::OpenAIModelClient(ModelConfig config, Records records)
    : ModelClient(std::move(config), std::move(records)) {
    if (config_.api_key.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument("云端模型 API 密钥不能为空。");
    }
}

std::string OpenAIModelClient::request_url() const {
    return config_.base_url + "/chat/completions";
}

nlohmann::json OpenAIModelClient::make_request(
    const std::vector<Message>& messages, const std::vector<ToolDefinition>& tools,
    int max_output_tokens) const {
    return chat_completions::request(
        config_, messages, tools, max_output_tokens, "reasoning_content");
}

ModelReply OpenAIModelClient::parse_response(const nlohmann::json& response) const {
    return chat_completions::reply(response, "reasoning_content");
}

}  // namespace coctrpg::ai
