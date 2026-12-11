#include "coctrpg/game.h"

namespace coctrpg {

Game::Game()
    : chat(chat_permissions),
      characters(character_permissions),
      dice(dice_permissions),
      combat(character_permissions, characters),
      participants(chat),
      tool_robot("tools", chat, characters, dice) {}

}  // namespace coctrpg
