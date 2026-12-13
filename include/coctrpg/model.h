#pragma once

#include "coctrpg/function_tools.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace coctrpg {

enum class ModelBackend { ollama, openai, openai_responses };

struct ModelConfig {
    std::string base_url = "http://127.0.0.1:11434/v1";
    std::string name = "qwen3.6:35b";
    std::string api_key;
    int timeout_seconds = 180;
    // 当前模型适用单价；未知时留空，禁止猜测价格。
    nlohmann::json pricing = nlohmann::json::object();
    ModelBackend backend = ModelBackend::ollama;
    // 空值使用服务默认；Ollama 子类默认开启 high 思考。
    std::string reasoning_effort{};
};

struct AgentConfig {
    ModelConfig model;
    std::string system_prompt;
    int max_requests = 8;
    int max_tool_calls = 16;
    std::string context{};
    int context_window_tokens = 32768;
    int max_output_tokens = 4096;
    int summary_tokens = 4096;
    int recent_messages = 16;
};

// 下一次回应的等待条件；参与者 ID 属于当前群，不是角色卡 ID。
struct WaitCondition {
    std::vector<std::string> participants;
    int quiet_ms = 2000;
    int max_wait_ms = 15000;
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(WaitCondition, participants, quiet_ms, max_wait_ms)

struct ToolResult {
    ToolCall call;
    std::string result;
};

struct ModelReply {
    std::string text;
    std::vector<ToolCall> tool_calls;
    std::optional<std::uint64_t> prompt_tokens;
    std::optional<std::uint64_t> completion_tokens;
    std::chrono::milliseconds elapsed{0};
    std::optional<WaitCondition> wait{};
    std::vector<ToolResult> tool_results;
    // 模型内部协议内容，不作为公开聊天投递。
    std::string reasoning{};
    bool truncated = false;
    // Responses 的完整输出，包含加密思考和 phase；原样保存在对应群上下文。
    nlohmann::json response_items = nlohmann::json::array();
};

}  // namespace coctrpg
