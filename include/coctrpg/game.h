#pragma once

#include "coctrpg/game/character_permissions.h"
#include "coctrpg/game/chat_permissions.h"
#include "coctrpg/game/dice_permissions.h"
#include "coctrpg/game/material_permissions.h"
#include "coctrpg/game/participant_manager.h"
#include "coctrpg/game/progress_permissions.h"
#include "coctrpg/game/retrieval_approvals.h"
#include "coctrpg/material_retrievers.h"
#include "coctrpg/response_scheduler.h"
#include "coctrpg/tool_robot.h"

#include <optional>

namespace coctrpg {

struct GameConfig {
    Records records;
    Participant kp{"kp", "KP", ParticipantType::human};
    Participant pl{"player", "玩家", ParticipantType::human};
    std::optional<AgentConfig> kp_agent;
    std::shared_ptr<const ai::AgentFactory> agent_factory;
    std::vector<RuleSource> rules;
    std::unique_ptr<MaterialRetriever> retriever = make_keyword_retriever();
    std::vector<RuleSource> scenario;
    std::unique_ptr<MaterialRetriever> scenario_retriever = make_keyword_retriever();
    std::filesystem::path scenario_library;
    ResponseSchedule response_schedule{};
};

// 装配模块，统一初始化和参与者管理；具体业务直接调用对应模块。
class Game {
private:
    // 这些数据必须比引用它们的权限对象更早构造、更晚析构。
    std::string admin_id_;
    std::string kp_id_;
    GroupId main_group_id_ = 0;

public:
    explicit Game(GameConfig config = {});
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;

    const std::string& admin_id() const { return admin_id_; }
    const std::string& kp_id() const { return kp_id_; }
    GroupId main_group_id() const { return main_group_id_; }

    void add_participant(const std::string& actor, Participant participant, GameRole role,
                         std::optional<AgentConfig> config = std::nullopt);
    void remove_participant(const std::string& actor, const std::string& id);
    void transfer_admin(const std::string& actor, const std::string& new_admin_id);
    nlohmann::json save_state(const std::string& actor) const;
    // 在候选 Game 上调用，成功后由入口替换当前实例。
    void restore_state(const nlohmann::json& state);

    // 声明顺序保证权限对象比依赖它们的模块更晚析构。
    ChatPermissions chat_permissions;
    CharacterPermissions character_permissions;
    DicePermissions dice_permissions;
    MaterialPermissions material_permissions;
    MaterialPermissions scenario_permissions;
    Chat chat;
    ProgressPermissions progress_permissions;
    CharacterManager characters;
    DiceRoller dice;
    CombatTracker combat;
    Materials materials;
    ScenarioLibrary scenario_materials;
    Progress progress;
    RetrievalApprovals retrieval_approvals;
    ToolRobot tool_robot;
    ParticipantManager participants;
    ResponseScheduler responses;

private:
    void require_admin(const std::string& actor) const;
    void configure_defaults(const std::string& id, GameRole role);
};

}  // namespace coctrpg
