#include "coctrpg/game/chat_permissions.h"

namespace coctrpg {

void ChatPermissions::set_actions(const std::string& actor, ChatActions actions) {
    actions_[actor] = actions;
}

void ChatPermissions::grant_group(const std::string& actor, GroupId group,
                                  GroupAccess access) {
    groups_[actor][group] = access;
}

bool ChatPermissions::allows(const std::string& actor, ChatOperation operation,
                             GroupId group) const {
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
