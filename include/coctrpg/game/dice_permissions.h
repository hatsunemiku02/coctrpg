#pragma once

#include "coctrpg/dice_roller.h"

#include <set>

namespace coctrpg {

class DicePermissions : public DiceAuthorization {
public:
    explicit DicePermissions(const std::string& admin_id);
    void set_allowed(const std::string& actor, bool allowed);
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state);
    bool allows_roll(const std::string& actor) const override;

private:
    const std::string& admin_id_;
    std::set<std::string> allowed_;
};

}  // namespace coctrpg
