#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace coctrpg {

struct ModelConfig {
    std::string base_url;
    std::string name;
    std::string api_key;
    int timeout_seconds = 60;
};

struct AgentConfig {
    ModelConfig model;
    std::string system_prompt;
};

struct ModelReply {
    std::string text;
    std::optional<std::uint64_t> prompt_tokens;
    std::optional<std::uint64_t> completion_tokens;
    std::chrono::milliseconds elapsed{0};
};

}  // namespace coctrpg
