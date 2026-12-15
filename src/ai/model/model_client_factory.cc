#include "coctrpg/model_client.h"

#include "ai/model/ollama/ollama_model_client.h"
#include "ai/model/openai/openai_model_client.h"
#include "ai/model/openai/openai_responses_model_client.h"

#include <stdexcept>
#include <utility>

namespace coctrpg::ai {

std::shared_ptr<ModelClient> ModelClient::create(ModelConfig config, Records records) {
    switch (config.backend) {
    case ModelBackend::ollama:
        return std::make_shared<OllamaModelClient>(std::move(config), std::move(records));
    case ModelBackend::openai:
        return std::make_shared<OpenAIModelClient>(std::move(config), std::move(records));
    case ModelBackend::openai_responses:
        return std::make_shared<OpenAIResponsesModelClient>(std::move(config), std::move(records));
    }
    throw std::invalid_argument("未知模型后端。");
}

}  // namespace coctrpg::ai
