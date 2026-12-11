#pragma once

#include "coctrpg/function_tools.h"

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
    int max_requests = 8;
    int max_tool_calls = 16;
};

struct ModelReply {
    std::string text;
    std::vector<ToolCall> tool_calls;
    std::optional<std::uint64_t> prompt_tokens;
    std::optional<std::uint64_t> completion_tokens;
    std::chrono::milliseconds elapsed{0};
};

}  // namespace coctrpg
