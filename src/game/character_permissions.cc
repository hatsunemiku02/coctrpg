#include "coctrpg/game/character_permissions.h"
#include "state.h"

namespace coctrpg {

CharacterPermissions::CharacterPermissions(const std::string& admin_id)
    : admin_id_(admin_id) {}

nlohmann::json CharacterPermissions::save_state() const {
    return {{"actions", actions_}, {"characters", characters_}};
}
void CharacterPermissions::restore_state(const nlohmann::json& value) {
    actions_ = value.at("actions").get<decltype(actions_)>();
    characters_ = value.at("characters").get<decltype(characters_)>();
}

void CharacterPermissions::set_actions(const std::string& actor,
                                       CharacterActions actions) {
    actions_[actor] = actions;
}

void CharacterPermissions::grant_character(const std::string& actor,
                                           const std::string& id,
                                           CharacterAccess access) {
    characters_[actor][id] = access;
}

void CharacterPermissions::revoke_participant(const std::string& actor) {
    actions_.erase(actor);
    characters_.erase(actor);
}

bool CharacterPermissions::allows(const std::string& actor, CharacterOperation operation,
                                  const std::string& character) const {
    if (!admin_id_.empty() && actor == admin_id_) {
        return true;
    }
    const auto actions = actions_.find(actor);
    if (operation == CharacterOperation::create) {
        return actions != actions_.end() && actions->second.create_characters;
    }
    if (actions != actions_.end() &&
        (operation == CharacterOperation::read ? actions->second.read_all_characters
                                               : actions->second.write_all_characters)) {
        return true;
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
    if (!admin_id_.empty() && actor == admin_id_) {
        return true;
    }
    const auto found = actions_.find(actor);
    return found != actions_.end() && found->second.manage_combat;
}

void CharacterPermissions::character_created(const std::string& actor,
                                             const std::string& id) {
    grant_character(actor, id, {true, true});
}

}  // namespace coctrpg
