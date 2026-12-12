#pragma once

#include "coctrpg/chat.h"
#include "coctrpg/model.h"

#include <memory>
#include <string>

namespace coctrpg::ai {

class ModelClient;

// 固定 AI 身份；每群独立维护摘要与未完成轮次。状态操作均在调用线程执行。
class Agent {
public:
    Agent(std::string participant_id, AgentConfig config, FunctionTools* tools = nullptr,
          Records records = {});
    ~Agent();
    // 额外提示仅用于新轮次；未完成轮次重试沿用原提示，成功后释放。
    ModelReply respond(Chat& chat, GroupId group,
                       const std::string& extra_prompt = {}) const;
    // 非阻塞推进一轮：只有 HTTP 使用后台线程，工具与聊天变更在调用线程执行。
    std::optional<ModelReply> step(Chat& chat, GroupId group,
                                   const std::string& extra_prompt = {}) const;
    // 清空历史、移出群或撤销任务时丢弃旧轮次及摘要，不发布过时结果。
    void cancel(GroupId group) const;
    bool waiting_for_tool(GroupId group) const;
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state, const Chat& chat);

private:
    struct Turn;
    struct Session;
    std::string participant_id_;
    std::string system_prompt_;
    std::string context_;
    std::shared_ptr<ModelClient> client_;
    Records records_;
    FunctionTools* tools_;
    int max_requests_;
    int max_tool_calls_;
    int context_window_tokens_;
    int max_output_tokens_;
    int summary_tokens_;
    int recent_messages_;
    mutable std::map<GroupId, std::unique_ptr<Session>> sessions_;
};

}  // namespace coctrpg::ai
