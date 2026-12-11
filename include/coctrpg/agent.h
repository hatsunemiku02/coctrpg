#pragma once

#include "coctrpg/chat.h"
#include "coctrpg/model.h"

#include <memory>
#include <string>

namespace coctrpg::ai {

class ModelClient;

// 固定 AI 身份；经 Chat 读取授权历史并发送回复，不持有聊天历史。
class Agent {
public:
    Agent(std::string participant_id, AgentConfig config);
    ~Agent();
    ModelReply respond(Chat& chat, GroupId group) const;

private:
    std::string participant_id_;
    std::string system_prompt_;
    std::unique_ptr<ModelClient> client_;
};

}  // namespace coctrpg::ai
