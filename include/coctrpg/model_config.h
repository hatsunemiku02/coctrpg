#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace coctrpg {

enum class ModelBackend { ollama, openai, openai_responses };

struct ModelConfig {
    std::string base_url = "http://127.0.0.1:11434/v1";
    std::string name = "qwen4:35b-a3b";
    std::string api_key;
    int timeout_seconds = 180;
    nlohmann::json pricing = nlohmann::json::object();
    ModelBackend backend = ModelBackend::ollama;
    std::string reasoning_effort = "high";
    // 整个回合共享；未设置或 -1 为不限，请求内部允许 0 表示耗尽。
    std::optional<int> thinking_budget{};
};

}  // namespace coctrpg
