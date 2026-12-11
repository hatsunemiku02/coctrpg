#pragma once

#include "coctrpg/character_manager.h"
#include "coctrpg/combat_tracker.h"

#include <map>

namespace coctrpg {

struct CharacterActions {
    bool create_characters = false;
    bool manage_combat = false;
};

struct CharacterAccess {
    bool read = false;
    bool write = false;
};

class CharacterPermissions : public CharacterAuthorization, public CombatAuthorization {
public:
    void set_actions(const std::string& actor, CharacterActions actions);
    void grant_character(const std::string& actor, const std::string& id,
                         CharacterAccess access);

    bool allows(const std::string& actor, CharacterOperation operation,
                const std::string& character) const override;
    bool allows_manage(const std::string& actor) const override;
    void character_created(const std::string& actor, const std::string& id) override;

private:
    std::map<std::string, CharacterActions> actions_;
    std::map<std::string, std::map<std::string, CharacterAccess>> characters_;
};

}  // namespace coctrpg
