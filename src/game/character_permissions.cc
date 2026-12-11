#include "coctrpg/game/character_permissions.h"

namespace coctrpg {

void CharacterPermissions::set_actions(const std::string& actor,
                                       CharacterActions actions) {
    actions_[actor] = actions;
}

void CharacterPermissions::grant_character(const std::string& actor,
                                           const std::string& id,
                                           CharacterAccess access) {
    characters_[actor][id] = access;
}

bool CharacterPermissions::allows(const std::string& actor, CharacterOperation operation,
                                  const std::string& character) const {
    if (operation == CharacterOperation::create) {
        const auto found = actions_.find(actor);
        return found != actions_.end() && found->second.create_characters;
    }
    const auto member = characters_.find(actor);
    if (member == characters_.end()) {
        return false;
    }
    const auto found = member->second.find(character);
    if (found == member->second.end()) {
        return false;
    }
    return operation == CharacterOperation::read ? found->second.read
                                                 : found->second.write;
}

bool CharacterPermissions::allows_manage(const std::string& actor) const {
    const auto found = actions_.find(actor);
    return found != actions_.end() && found->second.manage_combat;
}

void CharacterPermissions::character_created(const std::string& actor,
                                             const std::string& id) {
    grant_character(actor, id, {true, true});
}

}  // namespace coctrpg
