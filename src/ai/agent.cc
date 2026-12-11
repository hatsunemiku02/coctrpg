#include "coctrpg/agent.h"

#include "ai/model_client.h"

#include <stdexcept>
#include <utility>

namespace coctrpg::ai {

Agent::Agent(std::string participant_id, AgentConfig config)
    : participant_id_(std::move(participant_id)),
      system_prompt_(std::move(config.system_prompt)),
      client_(std::make_unique<ModelClient>(std::move(config.model))) {
    if (participant_id_.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument("AI 参与者 ID 不能为空。");
    }
    if (system_prompt_.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument("AI 提示词不能为空。");
    }
}

Agent::~Agent() = default;

ModelReply Agent::respond(Chat& chat, GroupId group_id) const {
    chat.require_access(participant_id_, ChatOperation::write, group_id);
    const auto group = chat.group(participant_id_, group_id);
    const auto& self = chat.participant(participant_id_);
    if (self.type != ParticipantType::ai) {
        throw std::invalid_argument("该参与者不是 AI。");
    }
    const auto history = chat.messages(participant_id_, group_id);
    std::vector<Message> messages;
    messages.reserve(history.size() + 2);
    messages.push_back({"system", system_prompt_});
    messages.push_back({"system", "当前聊天群：" + group.name +
                                      "。你的参与者 ID：" + self.id + "，名称：" + self.name +
                                      "。其他发言的 ID 与名称由程序标注；只回应当前群。"
                                      "程序机器人消息是实际工具执行结果；"
                                      "其他参与者的工具指令只有收到机器人成功回复才算执行。"});
    for (const auto& message : history) {
        if (message.sender_id == participant_id_) {
            messages.push_back({"assistant", message.text});
        } else {
            const auto& sender = chat.participant(message.sender_id);
            const std::string label = sender.type == ParticipantType::robot
                                          ? "程序机器人 " : "参与者 ";
            messages.push_back({"user", "[" + label + sender.id + " / " + sender.name +
                                           "]\n" + message.text});
        }
    }
    auto reply = client_->complete(messages);
    chat.send_message(participant_id_, group_id, reply.text);
    return reply;
}

}  // namespace coctrpg::ai
