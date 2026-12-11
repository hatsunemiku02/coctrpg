#include "coctrpg/game/dice_permissions.h"

namespace coctrpg {

void DicePermissions::set_allowed(const std::string& actor, bool allowed) {
    if (allowed) {
        allowed_.insert(actor);
    } else {
        allowed_.erase(actor);
    }
}

bool DicePermissions::allows_roll(const std::string& actor) const {
    return allowed_.find(actor) != allowed_.end();
}

}  // namespace coctrpg
