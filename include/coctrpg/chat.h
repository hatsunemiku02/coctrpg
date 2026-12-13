#pragma once

#include "coctrpg/record.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace coctrpg {

using GroupId = std::uint64_t;

enum class ParticipantType { human, ai, robot };

struct Participant {
    std::string id;
    std::string name;
    ParticipantType type = ParticipantType::human;
    bool active = true;
};

struct ChatGroup {
    GroupId id = 0;
    std::string name;
    std::vector<std::string> members;
    std::uint64_t history_version = 0;
};

struct ChatMessage {
    std::uint64_t id = 0;
    GroupId group_id = 0;
    std::string sender_id;
    std::string text;
    RecordStamp stamp{};
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Participant, id, name, type, active)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ChatGroup, id, name, members, history_version)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ChatMessage, id, group_id, sender_id, text, stamp)

enum class ChatOperation {
    create_group, read, write, manage_members, clear_history, manage_participants,
    manage_responses
};

// 通用授权接口，不包含游戏身份或模型逻辑。
class ChatAuthorization {
public:
    virtual ~ChatAuthorization() = default;
    virtual bool allows(const std::string& actor, ChatOperation operation,
                        GroupId group) const = 0;
    // 非成员访问是独立授权，默认拒绝；底层不理解管理员或游戏身份。
    virtual bool allows_outside_group(const std::string&, ChatOperation, GroupId) const {
        return false;
    }
    virtual bool allows_deactivation(const std::string& actor, const std::string&) const {
        return allows(actor, ChatOperation::manage_participants, 0);
    }
    virtual void group_created(const std::string&, const ChatGroup&) {}
    virtual void member_added(GroupId, const std::string&) {}
    virtual void member_removed(GroupId, const std::string&) {}
};

// 通用本地聊天；权限实现由调用方注入，不理解 KP/PL。
class Chat {
public:
    explicit Chat(ChatAuthorization& authorization, Records records = {});
    const Records& records() const { return records_; }
    // 可信生命周期入口；恢复不发送消息、不触发权限回调。
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state);

    // 参与者登记属于可信应用管理入口。
    void add_participant(Participant participant);
    // 撤销活动身份并退出所有群；保留身份资料供历史消息使用。
    void deactivate_participant(const std::string& actor, const std::string& id);
    const Participant& participant(const std::string& id) const;
    std::vector<Participant> participants() const;

    GroupId create_group(const std::string& actor, std::string name,
                         std::vector<std::string> members);
    ChatGroup group(const std::string& actor, GroupId id) const;
    std::vector<ChatGroup> groups(const std::string& actor) const;
    void add_member(const std::string& actor, GroupId group_id,
                    const std::string& participant_id);
    void remove_member(const std::string& actor, GroupId group_id,
                       const std::string& participant_id);

    ChatMessage send_message(const std::string& sender_id, GroupId group_id,
                             std::string text);
    std::vector<ChatMessage> messages(const std::string& actor, GroupId group_id) const;
    void clear_messages(const std::string& actor, GroupId group_id);

    // AI/机器人可在执行前确认能否发送回复；实际操作仍再次检查。
    void require_access(const std::string& actor, ChatOperation operation,
                        GroupId group_id) const;

private:
    const ChatGroup& find_group(GroupId id) const;
    bool is_member(GroupId group_id, const std::string& participant_id) const;
    void require_active_participant(const std::string& id) const;

    ChatAuthorization& authorization_;
    Records records_;
    std::map<std::string, Participant> participants_;
    std::map<GroupId, ChatGroup> groups_;
    std::map<GroupId, std::vector<ChatMessage>> messages_;
    GroupId next_group_id_ = 1;
    std::uint64_t next_message_id_ = 1;
};

}  // namespace coctrpg
