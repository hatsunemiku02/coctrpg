#pragma once

#include "coctrpg/function_tools.h"

#include <chrono>
#include <optional>

namespace coctrpg {

enum class RequestLimitAction { continue_response, finish_response };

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

// 调度器只接收公开结果，不接收供应商的思考、工具协议或会话格式。
struct AgentReply {
    std::string text;
    std::optional<std::uint64_t> prompt_tokens;
    std::optional<std::uint64_t> completion_tokens;
    std::optional<std::uint64_t> reasoning_tokens;
    std::chrono::milliseconds elapsed{0};
    std::optional<WaitCondition> wait{};
    std::vector<ToolResult> tool_results;
};

struct AgentCapabilities {
    bool reasoning_effort = false;
    bool thinking_budget = false;
    bool request_limits = false;
};

}  // namespace coctrpg
