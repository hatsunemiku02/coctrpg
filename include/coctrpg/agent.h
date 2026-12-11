#pragma once

#include "coctrpg/chat.h"
#include "coctrpg/model.h"

#include <memory>
#include <string>

namespace coctrpg::ai {

class ModelClient;

// 固定 AI 身份；聊天历史来自 Chat，仅保留未完成轮次的模型协议。
class Agent {
public:
    Agent(std::string participant_id, AgentConfig config, FunctionTools* tools = nullptr);
    ~Agent();
    ModelReply respond(Chat& chat, GroupId group) const;

private:
    struct Turn;
    std::string participant_id_;
    std::string system_prompt_;
    std::unique_ptr<ModelClient> client_;
    FunctionTools* tools_;
    int max_requests_;
    int max_tool_calls_;
    mutable std::map<GroupId, std::unique_ptr<Turn>> turns_;
};

}  // namespace coctrpg::ai
