#include "coctrpg/game/participant_manager.h"

#include <stdexcept>
#include <utility>

namespace coctrpg {

ParticipantManager::ParticipantManager(Chat& chat) : chat_(chat) {}

void ParticipantManager::add(Participant participant, GameRole role) {
    const auto id = participant.id;
    chat_.add_participant(std::move(participant));
    participants_.emplace(id, Entry{role, nullptr});
}

GameRole ParticipantManager::role(const std::string& id) const {
    const auto found = participants_.find(id);
    if (found == participants_.end()) {
        throw std::invalid_argument("游戏参与者不存在：" + id);
    }
    return found->second.role;
}

void ParticipantManager::bind_agent(const std::string& id, AgentConfig config) {
    role(id);
    if (chat_.participant(id).type != ParticipantType::ai) {
        throw std::invalid_argument("只能给 AI 参与者绑定模型。");
    }
    auto agent = std::make_unique<ai::Agent>(id, std::move(config));
    participants_.at(id).agent = std::move(agent);
}

ai::Agent& ParticipantManager::agent(const std::string& id) const {
    role(id);
    const auto& agent = participants_.at(id).agent;
    if (!agent) {
        throw std::invalid_argument("该参与者没有绑定 AI 模型。");
    }
    return *agent;
}

}  // namespace coctrpg
