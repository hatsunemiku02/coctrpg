#pragma once

#include "coctrpg/chat.h"

#include <map>

namespace coctrpg {

struct ChatActions {
    bool create_groups = false;
    bool clear_history = false;
};

struct GroupAccess {
    bool read = false;
    bool write = false;
    bool manage_members = false;
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ChatActions, create_groups, clear_history)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(GroupAccess, read, write, manage_members)

class ChatPermissions : public ChatAuthorization {
public:
    ChatPermissions(const std::string& admin_id, const std::string& kp_id);
    void set_actions(const std::string& actor, ChatActions actions);
    void grant_group(const std::string& actor, GroupId group, GroupAccess access);
    void revoke_participant(const std::string& actor);
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state);

    bool allows(const std::string& actor, ChatOperation operation,
                GroupId group) const override;
    bool allows_outside_group(const std::string& actor, ChatOperation operation,
                              GroupId group) const override;
    bool allows_deactivation(const std::string& actor, const std::string& id) const override;
    void group_created(const std::string& creator, const ChatGroup& group) override;
    void member_added(GroupId group, const std::string& member) override;
    void member_removed(GroupId group, const std::string& member) override;

private:
    const std::string& admin_id_;
    const std::string& kp_id_;
    std::map<std::string, ChatActions> actions_;
    std::map<std::string, std::map<GroupId, GroupAccess>> groups_;
};

}  // namespace coctrpg
