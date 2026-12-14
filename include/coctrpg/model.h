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
    std::string name = "qwen4:35b-a3b";
    std::string api_key;
    int timeout_seconds = 180;
    // 当前模型适用单价；未知时留空，禁止猜测价格。
    nlohmann::json pricing = nlohmann::json::object();
    ModelBackend backend = ModelBackend::ollama;
    // 用户选择的思考档位；空值兼容为 high，off/none 关闭思考。
    std::string reasoning_effort = "high";
    // 整个 AI 回合共享的思考 token 上限；未设置或 -1 表示不设上限。
    // 请求内部可用 0 表示本轮预算耗尽。
    std::optional<int> thinking_budget{};
};

struct AgentConfig {
    ModelConfig model;
    std::string system_prompt;
    int max_requests = 8;
    int max_tool_calls = 16;
    // 每次请求携带的只读原文，独立于历史与摘要保存。
    std::string context{};
    std::string compaction_prompt{};
    int context_window_tokens = 65536;
    int max_output_tokens = 8192;
    int summary_tokens = 2048;
    int recent_messages = 16;
};

enum class RequestLimitAction { continue_response, finish_response };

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
    std::optional<std::uint64_t> reasoning_tokens;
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
