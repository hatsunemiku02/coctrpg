#pragma once

#include "coctrpg/dice_roller.h"

#include <set>

namespace coctrpg {

class DicePermissions : public DiceAuthorization {
public:
    void set_allowed(const std::string& actor, bool allowed);
    bool allows_roll(const std::string& actor) const override;

private:
    std::set<std::string> allowed_;
};

}  // namespace coctrpg
