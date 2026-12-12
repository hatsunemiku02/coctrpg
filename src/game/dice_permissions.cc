#include "coctrpg/game/dice_permissions.h"

namespace coctrpg {

DicePermissions::DicePermissions(const std::string& admin_id) : admin_id_(admin_id) {}

nlohmann::json DicePermissions::save_state() const { return allowed_; }
void DicePermissions::restore_state(const nlohmann::json& value) {
    allowed_ = value.get<decltype(allowed_)>();
}

void DicePermissions::set_allowed(const std::string& actor, bool allowed) {
    if (allowed) {
        allowed_.insert(actor);
    } else {
        allowed_.erase(actor);
    }
}

bool DicePermissions::allows_roll(const std::string& actor) const {
    return (!admin_id_.empty() && actor == admin_id_) ||
           allowed_.find(actor) != allowed_.end();
}

}  // namespace coctrpg
