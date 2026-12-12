#include "ai/ollama_model_client.h"

#include "ai/chat_completions.h"

#include <utility>

namespace coctrpg::ai {

OllamaModelClient::OllamaModelClient(ModelConfig config, Records records)
    : ModelClient(std::move(config), std::move(records)) {
    if (config_.reasoning_effort.empty()) {
        config_.reasoning_effort = "high";
    }
}

std::string OllamaModelClient::request_url() const {
    return config_.base_url + "/chat/completions";
}

nlohmann::json OllamaModelClient::make_request(
    const std::vector<Message>& messages, const std::vector<ToolDefinition>& tools,
    int max_output_tokens) const {
    return chat_completions::request(config_, messages, tools, max_output_tokens, "reasoning");
}

ModelReply OllamaModelClient::parse_response(const nlohmann::json& response) const {
    return chat_completions::reply(response, "reasoning");
}

}  // namespace coctrpg::ai
