#pragma once

#include "coctrpg/agent.h"
#include "coctrpg/chat.h"

#include <map>
#include <memory>

namespace coctrpg {

enum class GameRole { kp, pl, npc };

class ParticipantManager {
public:
    explicit ParticipantManager(Chat& chat);

    void add(Participant participant, GameRole role);
    GameRole role(const std::string& id) const;
    void bind_agent(const std::string& id, AgentConfig config);
    ai::Agent& agent(const std::string& id) const;

private:
    struct Entry {
        GameRole role;
        std::unique_ptr<ai::Agent> agent;
    };

    Chat& chat_;
    std::map<std::string, Entry> participants_;
};

}  // namespace coctrpg
