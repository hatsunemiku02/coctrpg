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

class ChatPermissions : public ChatAuthorization {
public:
    void set_actions(const std::string& actor, ChatActions actions);
    void grant_group(const std::string& actor, GroupId group, GroupAccess access);

    bool allows(const std::string& actor, ChatOperation operation,
                GroupId group) const override;
    void group_created(const std::string& creator, const ChatGroup& group) override;
    void member_added(GroupId group, const std::string& member) override;
    void member_removed(GroupId group, const std::string& member) override;

private:
    std::map<std::string, ChatActions> actions_;
    std::map<std::string, std::map<GroupId, GroupAccess>> groups_;
};

}  // namespace coctrpg
