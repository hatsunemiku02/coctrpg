#include "coctrpg/game/chat_permissions.h"
#include "state.h"

namespace coctrpg {

ChatPermissions::ChatPermissions(const std::string& admin_id, const std::string& kp_id)
    : admin_id_(admin_id), kp_id_(kp_id) {}

nlohmann::json ChatPermissions::save_state() const {
    return {{"actions", actions_}, {"groups", groups_}};
}
void ChatPermissions::restore_state(const nlohmann::json& value) {
    actions_ = value.at("actions").get<decltype(actions_)>();
    groups_ = value.at("groups").get<decltype(groups_)>();
}

void ChatPermissions::set_actions(const std::string& actor, ChatActions actions) {
    actions_[actor] = actions;
}

void ChatPermissions::grant_group(const std::string& actor, GroupId group,
                                  GroupAccess access) {
    groups_[actor][group] = access;
}

void ChatPermissions::revoke_participant(const std::string& actor) {
    actions_.erase(actor);
    groups_.erase(actor);
}

bool ChatPermissions::allows(const std::string& actor, ChatOperation operation,
                             GroupId group) const {
    if (!admin_id_.empty() && actor == admin_id_) {
        return true;
    }
    if (operation == ChatOperation::create_group ||
        operation == ChatOperation::clear_history) {
        const auto found = actions_.find(actor);
        return found != actions_.end() &&
               (operation == ChatOperation::create_group ? found->second.create_groups
                                                         : found->second.clear_history);
    }
    const auto member = groups_.find(actor);
    if (member == groups_.end()) {
        return false;
    }
    const auto found = member->second.find(group);
    if (found == member->second.end()) {
        return false;
    }
    switch (operation) {
        case ChatOperation::read: return found->second.read;
        case ChatOperation::write: return found->second.write;
        case ChatOperation::manage_members: return found->second.manage_members;
        default: return false;
    }
}

bool ChatPermissions::allows_outside_group(const std::string& actor, ChatOperation,
                                          GroupId) const {
    return !admin_id_.empty() && actor == admin_id_;
}

bool ChatPermissions::allows_deactivation(const std::string& actor,
                                         const std::string& id) const {
    return !admin_id_.empty() && actor == admin_id_ && id != admin_id_ && id != kp_id_;
}

void ChatPermissions::group_created(const std::string& creator, const ChatGroup& group) {
    for (const auto& member : group.members) {
        grant_group(member, group.id, {true, true, member == creator});
    }
}

void ChatPermissions::member_added(GroupId group, const std::string& member) {
    grant_group(member, group, {true, true, false});
}

void ChatPermissions::member_removed(GroupId group, const std::string& member) {
    const auto found = groups_.find(member);
    if (found != groups_.end()) {
        found->second.erase(group);
    }
}

}  // namespace coctrpg
