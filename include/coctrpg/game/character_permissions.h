#pragma once

#include "coctrpg/character_manager.h"
#include "coctrpg/combat_tracker.h"

#include <map>

namespace coctrpg {

struct CharacterActions {
    bool create_characters = false;
    bool manage_combat = false;
    bool read_all_characters = false;
    bool write_all_characters = false;
};

struct CharacterAccess {
    bool read = false;
    bool write = false;
};

class CharacterPermissions : public CharacterAuthorization, public CombatAuthorization {
public:
    explicit CharacterPermissions(const std::string& admin_id);
    void set_actions(const std::string& actor, CharacterActions actions);
    void grant_character(const std::string& actor, const std::string& id,
                         CharacterAccess access);
    void revoke_participant(const std::string& actor);

    bool allows(const std::string& actor, CharacterOperation operation,
                const std::string& character) const override;
    bool allows_manage(const std::string& actor) const override;
    void character_created(const std::string& actor, const std::string& id) override;

private:
    const std::string& admin_id_;
    std::map<std::string, CharacterActions> actions_;
    std::map<std::string, std::map<std::string, CharacterAccess>> characters_;
};

}  // namespace coctrpg
