#include "coctrpg/chat.h"
#include "state.h"

#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg {
namespace {

void require_text(const std::string& text, const char* field) {
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument(std::string(field) + "不能为空。");
    }
}

}  // namespace

Chat::Chat(ChatAuthorization& authorization, Records records)
    : authorization_(authorization), records_(std::move(records)) {}

void Chat::add_participant(Participant participant) {
    require_text(participant.id, "参与者 ID");
    require_text(participant.name, "参与者名称");
    if (!participant.active) {
        throw std::invalid_argument("新参与者必须处于活动状态。");
    }
    const auto id = participant.id;
    if (!participants_.emplace(id, std::move(participant)).second) {
        throw std::invalid_argument("参与者 ID 已存在：" + id);
    }
    record(records_, "participant_added", {{"participant", participants_.at(id)}});
}

void Chat::require_active_participant(const std::string& id) const {
    if (!participant(id).active) {
        throw std::runtime_error("参与者已离开游戏：" + id);
    }
}

void Chat::deactivate_participant(const std::string& actor, const std::string& id) {
    require_access(actor, ChatOperation::manage_participants, 0);
    require_active_participant(id);
    if (!authorization_.allows_deactivation(actor, id)) {
        throw std::runtime_error("没有移除此参与者的权限。");
    }
    for (auto& entry : groups_) {
        auto& members = entry.second.members;
        const auto found = std::find(members.begin(), members.end(), id);
        if (found != members.end()) {
            members.erase(found);
            authorization_.member_removed(entry.first, id);
        }
    }
    participants_.at(id).active = false;
    record(records_, "participant_removed", {{"actor", actor}, {"id", id}});
}

const Participant& Chat::participant(const std::string& id) const {
    const auto found = participants_.find(id);
    if (found == participants_.end()) {
        throw std::invalid_argument("参与者不存在：" + id);
    }
    return found->second;
}

std::vector<Participant> Chat::participants() const {
    std::vector<Participant> result;
    for (const auto& entry : participants_) {
        if (entry.second.active) {
            result.push_back(entry.second);
        }
    }
    return result;
}

GroupId Chat::create_group(const std::string& actor, std::string name,
                           std::vector<std::string> members) {
    require_access(actor, ChatOperation::create_group, 0);
    require_text(name, "群名称");
    if (std::find(members.begin(), members.end(), actor) == members.end()) {
        members.push_back(actor);
    }
    std::set<std::string> unique;
    for (const auto& member : members) {
        require_active_participant(member);
        if (!unique.insert(member).second) {
            throw std::invalid_argument("群成员重复：" + member);
        }
    }
    if (next_group_id_ == std::numeric_limits<GroupId>::max()) {
        throw std::overflow_error("群 ID 已用尽。");
    }
    const auto id = next_group_id_++;
    groups_.emplace(id, ChatGroup{id, std::move(name), std::move(members)});
    messages_.emplace(id, std::vector<ChatMessage>{});
    authorization_.group_created(actor, groups_.at(id));
    record(records_, "group_created", {{"actor", actor}, {"group", groups_.at(id)}});
    return id;
}

const ChatGroup& Chat::find_group(GroupId id) const {
    const auto found = groups_.find(id);
    if (found == groups_.end()) {
        throw std::invalid_argument("群不存在：" + std::to_string(id));
    }
    return found->second;
}

ChatGroup Chat::group(const std::string& actor, GroupId id) const {
    require_access(actor, ChatOperation::read, id);
    return find_group(id);
}

std::vector<ChatGroup> Chat::groups(const std::string& actor) const {
    require_active_participant(actor);
    std::vector<ChatGroup> result;
    for (const auto& entry : groups_) {
        if ((is_member(entry.first, actor) ||
             authorization_.allows_outside_group(actor, ChatOperation::read, entry.first)) &&
            authorization_.allows(actor, ChatOperation::read, entry.first)) {
            result.push_back(entry.second);
        }
    }
    return result;
}

bool Chat::is_member(GroupId group_id, const std::string& participant_id) const {
    const auto& members = find_group(group_id).members;
    return std::find(members.begin(), members.end(), participant_id) != members.end();
}

void Chat::add_member(const std::string& actor, GroupId group_id,
                      const std::string& participant_id) {
    require_access(actor, ChatOperation::manage_members, group_id);
    require_active_participant(participant_id);
    if (is_member(group_id, participant_id)) {
        throw std::invalid_argument("参与者已经在群中。");
    }
    groups_.at(group_id).members.push_back(participant_id);
    authorization_.member_added(group_id, participant_id);
    record(records_, "member_added", {{"actor", actor}, {"group", group_id}, {"id", participant_id}});
}

void Chat::remove_member(const std::string& actor, GroupId group_id,
                         const std::string& participant_id) {
    require_access(actor, ChatOperation::manage_members, group_id);
    if (!is_member(group_id, participant_id)) {
        throw std::invalid_argument("参与者不在群中。");
    }
    auto& members = groups_.at(group_id).members;
    members.erase(std::find(members.begin(), members.end(), participant_id));
    authorization_.member_removed(group_id, participant_id);
    record(records_, "member_removed", {{"actor", actor}, {"group", group_id}, {"id", participant_id}});
}

ChatMessage Chat::send_message(const std::string& sender_id, GroupId group_id,
                               std::string text) {
    require_access(sender_id, ChatOperation::write, group_id);
    require_text(text, "消息");
    if (next_message_id_ == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("消息 ID 已用尽。");
    }
    ChatMessage message{next_message_id_++, group_id, sender_id, std::move(text)};
    messages_.at(group_id).push_back(message);
    if (records_) {
        message.stamp = records_->conversation(
            {{"id", message.id}, {"group", group_id}, {"sender", sender_id}, {"text", message.text}});
        messages_.at(group_id).back().stamp = message.stamp;
    }
    return message;
}

std::vector<ChatMessage> Chat::messages(const std::string& actor,
                                      GroupId group_id) const {
    require_access(actor, ChatOperation::read, group_id);
    return messages_.at(group_id);
}

void Chat::clear_messages(const std::string& actor, GroupId group_id) {
    require_access(actor, ChatOperation::clear_history, group_id);
    require_access(actor, ChatOperation::write, group_id);
    auto& version = groups_.at(group_id).history_version;
    if (version == std::numeric_limits<std::uint64_t>::max()) {
        throw std::overflow_error("聊天历史版本已用尽。");
    }
    ++version;
    messages_.at(group_id).clear();
    record(records_, "history_cleared", {{"actor", actor}, {"group", group_id}, {"version", version}});
}

void Chat::require_access(const std::string& actor, ChatOperation operation,
                          GroupId group_id) const {
    require_active_participant(actor);
    const bool global = operation == ChatOperation::create_group ||
                        operation == ChatOperation::manage_participants;
    if (!global && !is_member(group_id, actor) &&
        !authorization_.allows_outside_group(actor, operation, group_id)) {
        throw std::runtime_error("没有执行此操作的权限。");
    }
    if (!authorization_.allows(actor, operation, group_id)) {
        throw std::runtime_error("没有执行此操作的权限。");
    }
}

nlohmann::json Chat::save_state() const {
    return {{"participants", participants_}, {"groups", groups_}, {"messages", messages_},
            {"next_group_id", next_group_id_}, {"next_message_id", next_message_id_}};
}

void Chat::restore_state(const nlohmann::json& value) {
    auto people = value.at("participants").get<decltype(participants_)>();
    auto groups = value.at("groups").get<decltype(groups_)>();
    auto messages = value.at("messages").get<decltype(messages_)>();
    const auto next_group = state::integer(value.at("next_group_id"));
    const auto next_message = state::integer(value.at("next_message_id"));
    state::require(next_group > 0 && next_message > 0 && groups.size() == messages.size() &&
                   groups.size() == value.at("groups").size() &&
                   messages.size() == value.at("messages").size());
    for (const auto& p : people) {
        state::require(p.first == p.second.id && state::text(p.first) && state::text(p.second.name) &&
                       p.second.type >= ParticipantType::human && p.second.type <= ParticipantType::robot);
    }
    std::set<std::uint64_t> ids;
    std::set<std::pair<std::string, std::uint64_t>> stamps;
    std::map<std::uint64_t, RecordStamp> chronological;
    for (const auto& g : groups) {
        state::require(g.first > 0 && g.first < next_group && g.first == g.second.id &&
                       state::text(g.second.name) && messages.count(g.first));
        std::set<std::string> members;
        for (const auto& id : g.second.members) {
            state::require(people.count(id) && people.at(id).active && members.insert(id).second);
        }
        std::uint64_t previous = 0;
        for (const auto& m : messages.at(g.first)) {
            state::require(m.id > previous && m.id < next_message && m.group_id == g.first &&
                           people.count(m.sender_id) && state::text(m.text) && ids.insert(m.id).second);
            if (!m.stamp.run_id.empty()) {
                state::require(m.stamp.sequence > 0 && m.stamp.timestamp_us > 0 &&
                    stamps.emplace(m.stamp.run_id, m.stamp.sequence).second);
                chronological.emplace(m.id, m.stamp);
            }
            previous = m.id;
        }
    }
    std::map<std::string, std::uint64_t> last_sequence;
    for (const auto& item : chronological) {
        auto& last = last_sequence[item.second.run_id];
        state::require(item.second.sequence > last, "存档消息的记录顺序无效。");
        last = item.second.sequence;
    }
    participants_ = std::move(people);
    groups_ = std::move(groups);
    messages_ = std::move(messages);
    next_group_id_ = next_group;
    next_message_id_ = next_message;
}

}  // namespace coctrpg
