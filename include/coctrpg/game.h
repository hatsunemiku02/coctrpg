#pragma once

#include "coctrpg/game/character_permissions.h"
#include "coctrpg/game/chat_permissions.h"
#include "coctrpg/game/dice_permissions.h"
#include "coctrpg/game/participant_manager.h"
#include "coctrpg/tool_robot.h"

namespace coctrpg {

// 只装配模块；业务操作直接调用对应模块，不在此转发。
class Game {
public:
    Game();
    Game(const Game&) = delete;
    Game& operator=(const Game&) = delete;

    // 声明顺序保证权限对象比依赖它们的模块更晚析构。
    ChatPermissions chat_permissions;
    CharacterPermissions character_permissions;
    DicePermissions dice_permissions;
    Chat chat;
    CharacterManager characters;
    DiceRoller dice;
    CombatTracker combat;
    ParticipantManager participants;
    ToolRobot tool_robot;
};

}  // namespace coctrpg
