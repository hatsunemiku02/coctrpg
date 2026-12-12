#include "coctrpg/game/participant_manager.h"
#include "state.h"

#include <stdexcept>
#include <utility>

namespace coctrpg {

ParticipantManager::ParticipantManager(Chat& chat, FunctionTools* tools)
    : chat_(chat), tools_(tools) {}

void ParticipantManager::add(Participant participant, GameRole role,
                             std::optional<AgentConfig> config) {
    const auto id = participant.id;
    std::unique_ptr<ai::Agent> agent;
    if (config) {
        if (participant.type != ParticipantType::ai) {
            throw std::invalid_argument("只能给 AI 参与者绑定模型。");
        }
        agent = std::make_unique<ai::Agent>(id, std::move(*config), tools_, chat_.records());
    }
    chat_.add_participant(std::move(participant));
    participants_.emplace(id, Entry{role, std::move(agent)});
}

void ParticipantManager::remove(const std::string& actor, const std::string& id) {
    role(id);
    chat_.deactivate_participant(actor, id);
    participants_.erase(id);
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
    auto agent = std::make_unique<ai::Agent>(id, std::move(config), tools_, chat_.records());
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

nlohmann::json ParticipantManager::save_state() const {
    nlohmann::json entries = nlohmann::json::object();
    for (const auto& p : participants_) {
        entries[p.first] = {{"role", p.second.role},
                           {"agent", p.second.agent ? p.second.agent->save_state(chat_) : nlohmann::json{}}};
    }
    return entries;
}
void ParticipantManager::restore_state(const nlohmann::json& value) {
    state::require(value.is_object());
    std::map<std::string, Entry> next;
    std::vector<const ai::Agent*> configured;
    for (const auto& item : participants_)
        if (item.second.agent) configured.push_back(item.second.agent.get());
    for (auto it = value.begin(); it != value.end(); ++it) {
        const auto& person = chat_.participant(it.key());
        const auto role = it.value().at("role").get<GameRole>();
        state::require(person.active && person.type != ParticipantType::robot &&
                       role >= GameRole::kp && role <= GameRole::npc);
        std::unique_ptr<ai::Agent> agent;
        if (person.type == ParticipantType::ai) {
            const auto found = participants_.find(it.key());
            // AI 身份允许尚未绑定模型，与 add 的行为一致。
            if (!it.value().at("agent").is_null()) {
                agent = found != participants_.end() && found->second.agent
                         ? std::move(found->second.agent)
                         : ai::Agent::from_state(it.key(), it.value().at("agent"),
                                                tools_, chat_.records(), configured);
                agent->restore_state(it.value().at("agent"), chat_);
            }
        } else {
            state::require(it.value().at("agent").is_null());
        }
        next.emplace(it.key(), Entry{role, std::move(agent)});
    }
    for (const auto& person : chat_.participants()) {
        state::require(person.type == ParticipantType::robot || next.count(person.id));
    }
    participants_ = std::move(next);
}

}  // namespace coctrpg
