#pragma once

#include "coctrpg/model_config.h"

namespace coctrpg {

struct AgentConfig {
    // 运行后端与模型供应商是两个独立选择。旧配置默认使用 native。
    std::string runtime = "native";
    nlohmann::json runtime_options = nlohmann::json::object();
    std::string system_prompt;
    std::string context{};
    // 下列设置属于原生后端，保留旧配置格式；其他后端用 runtime_options。
    ModelConfig model;
    std::string compaction_prompt{};
    int max_requests = 8;
    int max_tool_calls = 16;
    int context_window_tokens = 65536;
    int max_output_tokens = 8192;
    int summary_tokens = 2048;
    int recent_messages = 16;
};

}  // namespace coctrpg
