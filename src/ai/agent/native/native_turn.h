#pragma once

#include "ai/agent/native/input_budget.h"
#include "ai/agent/native/native_context.h"
#include "ai/agent/native/native_publication.h"

namespace coctrpg::ai::native {

struct Turn {
    Turn();
    const std::uint64_t activity_id;
    std::uint64_t anchor = 0;
    std::string extra_prompt;
    std::optional<std::string> context_snapshot;
    // 未执行完的工具组不能压缩；已完成的组可以和历史一起交给模型压缩。
    std::vector<Message> protocol;
    std::vector<ToolCall> calls;
    std::size_t next_call = 0;
    int requests = 0;
    int output_tokens = 0;
    int truncated_retries = 0;
    int tool_count = 0;
    bool has_usage = false;
    bool finished = false;
    bool waiting_for_tool = false;
    // 新恢复的会话尚未持有外部待处理工具；失败读档不能撤销原实例的审批。
    bool tools_active = false;
    bool request_limit_reached = false;
    bool final_response = false;
    std::future<ModelReply> pending;
    std::shared_ptr<RequestControl> control;
    Publication publication;
    Compaction compaction;
    ~Turn();
    ModelReply result;
    // 新回合取一次设置；工具续接、失败重试与 /continue 均沿用。
    std::string reasoning_effort = "high";
    std::optional<int> thinking_budget;
    std::uint64_t thinking_used = 0;
    bool thinking_estimated = false;
    std::optional<int> pending_thinking;

    void capture_thinking(const ModelConfig&);
    bool thinking_enabled() const;
    std::optional<int> thinking_remaining() const;
    nlohmann::json thinking_state() const;
    void reserve_thinking();
    nlohmann::json settle_thinking(const ModelReply*);
    void account(const ModelReply&);
    void erase_protocol_prefix(std::size_t count);
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json&, const std::vector<Message>& history);
};

struct Session {
    std::uint64_t history_version = 0;
    std::vector<Message> history;
    std::uint64_t cursor = 0;
    InputBudget budget;
    std::unique_ptr<Turn> turn;

    void sync(const AgentHost&, const std::string& self, GroupId,
              const std::set<std::uint64_t>& skip = {});
};

}  // namespace coctrpg::ai::native
