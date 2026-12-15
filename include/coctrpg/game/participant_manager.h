#pragma once

#include "coctrpg/agent_factory.h"
#include "coctrpg/chat.h"

#include <map>
#include <memory>
#include <optional>

namespace coctrpg {

enum class GameRole { kp, pl, npc };

class ParticipantManager {
public:
    explicit ParticipantManager(Chat& chat, FunctionTools* tools = nullptr,
                                std::shared_ptr<const ai::AgentFactory> factory = {});

    // 可信登记入口；Game 负责管理权限和默认授权。
    void add(Participant participant, GameRole role,
             std::optional<AgentConfig> config = std::nullopt);
    void remove(const std::string& actor, const std::string& id);
    GameRole role(const std::string& id) const;
    void bind_agent(const std::string& id, AgentConfig config);
    ai::Agent& agent(const std::string& id) const;
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state);

private:
    struct Entry {
        GameRole role;
        std::unique_ptr<ai::Agent> agent;
    };

    Chat& chat_;
    FunctionTools* tools_;
    std::shared_ptr<const ai::AgentFactory> factory_;
    std::map<std::string, Entry> participants_;
};

}  // namespace coctrpg
