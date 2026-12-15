#include "coctrpg/response_scheduler.h"

#include "coctrpg/game/participant_manager.h"
#include "coctrpg/model_client.h"
#include "state.h"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg {
namespace {

bool ordinary(const ChatMessage& message, const Chat& chat) {
    if (chat.participant(message.sender_id).type != ParticipantType::human) {
        return false;
    }
    const auto first = message.text.find_first_not_of(" \t\r\n");
    return first != std::string::npos && message.text[first] != '/';
}

bool mentions(const std::string& text, const std::string& id) {
    const auto mention = "@" + id;
    std::size_t position = 0;
    while ((position = text.find(mention, position)) != std::string::npos) {
        const auto end = position + mention.size();
        const auto boundary = [](unsigned char value) {
            return !((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                     (value >= '0' && value <= '9') || value == '_' || value == '-');
        };
        if ((position == 0 || boundary(static_cast<unsigned char>(text[position - 1]))) &&
            (end == text.size() || boundary(static_cast<unsigned char>(text[end])))) {
            return true;
        }
        position = end;
    }
    return false;
}

}  // namespace

struct ResponseScheduler::Impl {
    using Key = std::pair<std::string, GroupId>;
    struct Entry {
        std::uint64_t version = 0;
        std::uint64_t seen = 0;
        std::uint64_t consumed = 0;
        std::uint64_t order = 0;
        bool pending = false;
        bool forced = false;
        bool running = false;
        bool failed = false;
        bool unfinished = false;
        Clock::time_point first{};
        Clock::time_point last{};
        std::set<std::string> speakers;
        WaitCondition wait;
        std::string extra_prompt;
    };

    Chat& chat;
    ParticipantManager& participants;
    ResponseSchedule schedule;
    std::set<std::string> watched;
    std::map<Key, Entry> entries;
    std::uint64_t next_order = 1;

    Impl(Chat& value, ParticipantManager& manager, ResponseSchedule settings)
        : chat(value), participants(manager), schedule(settings) {
        if (schedule.quiet_ms < 0 || schedule.quiet_ms > 60000 ||
            schedule.max_wait_ms < 1 || schedule.max_wait_ms > 600000 ||
            schedule.max_wait_ms < schedule.quiet_ms ||
            schedule.max_concurrent < 1 || schedule.max_concurrent > 16) {
            throw std::invalid_argument("AI 调度等待时间或并发上限无效。");
        }
    }

    Entry make_entry(const ChatGroup& group) const {
        Entry entry;
        entry.version = group.history_version;
        entry.wait.quiet_ms = schedule.quiet_ms;
        entry.wait.max_wait_ms = schedule.max_wait_ms;
        return entry;
    }

    void cancel(const Key& key) {
        record(chat.records(), "schedule_cancelled", {{"actor", key.first}, {"group", key.second}});
        try {
            participants.agent(key.first).cancel(key.second);
        } catch (const std::exception&) {
            // 参与者可能已经移除；其 Agent 析构也会丢弃轮次。
        }
    }

    std::map<Key, ChatGroup> accessible() const {
        std::map<Key, ChatGroup> result;
        for (const auto& id : watched) {
            try {
                participants.agent(id);
                for (const auto& group : chat.groups(id)) {
                    if (std::find(group.members.begin(), group.members.end(), id) ==
                        group.members.end()) {
                        continue;
                    }
                    try {
                        chat.require_access(id, ChatOperation::write, group.id);
                        result.emplace(Key{id, group.id}, group);
                    } catch (const std::exception&) {
                    }
                }
            } catch (const std::exception&) {
            }
        }
        return result;
    }

    // 权限筛选在读取历史之前；从不观察 AI 不在其中的纯玩家群。
    std::map<Key, ChatGroup> scan(Clock::time_point now) {
        auto groups = accessible();
        for (auto it = entries.begin(); it != entries.end();) {
            if (!groups.count(it->first)) {
                cancel(it->first);
                it = entries.erase(it);
            } else {
                ++it;
            }
        }
        for (const auto& item : groups) {
            auto found = entries.find(item.first);
            if (found == entries.end()) {
                found = entries.emplace(item.first, make_entry(item.second)).first;
            } else if (found->second.version != item.second.history_version) {
                cancel(item.first);
                found->second = make_entry(item.second);
            }
            auto& entry = found->second;
            for (const auto& message : chat.messages(item.first.first, item.first.second)) {
                if (message.id <= entry.seen) {
                    continue;
                }
                entry.seen = message.id;
                if (!ordinary(message, chat)) {
                    continue;
                }
                if (entry.unfinished) {
                    participants.agent(item.first.first).interrupt(chat, item.first.second);
                    entry.running = false;
                    entry.unfinished = false;
                    entry.failed = false;
                    entry.forced = false;
                    entry.extra_prompt.clear();
                    entry.wait.participants.clear();
                    record(chat.records(), "response_interrupted", {
                        {"actor", item.first.first}, {"group", item.first.second},
                        {"requested_by", message.sender_id}, {"message_id", message.id}});
                }
                if (!entry.pending) {
                    entry.first = now;
                }
                entry.pending = true;
                entry.last = now;
                entry.speakers.insert(message.sender_id);
                if (mentions(message.text, item.first.first) &&
                    !participants.agent(item.first.first).request_limit_reached(item.first.second)) {
                    entry.failed = false;
                    entry.forced = true;
                }
                record(chat.records(), "message_accumulated",
                       {{"actor", item.first.first}, {"group", item.first.second},
                        {"message_id", message.id}, {"speakers", entry.speakers},
                        {"mentioned", entry.forced}});
            }
        }
        return groups;
    }

    bool ready(const Entry& entry, const ChatGroup& group, Clock::time_point now) const {
        if (entry.failed || entry.running) {
            return false;
        }
        if (entry.forced) {
            return true;
        }
        if (!entry.pending) {
            return false;
        }
        if (now - entry.first >= std::chrono::milliseconds(entry.wait.max_wait_ms)) {
            return true;
        }
        for (const auto& id : entry.wait.participants) {
            if (std::find(group.members.begin(), group.members.end(), id) !=
                    group.members.end() &&
                !entry.speakers.count(id)) {
                return false;
            }
        }
        return now - entry.last >= std::chrono::milliseconds(entry.wait.quiet_ms);
    }
};

ResponseScheduler::ResponseScheduler(Chat& chat, ParticipantManager& participants,
                                     ResponseSchedule schedule)
    : impl_(std::make_unique<Impl>(chat, participants, schedule)) {}

ResponseScheduler::~ResponseScheduler() {
    for (const auto& item : impl_->entries) {
        impl_->cancel(item.first);
    }
}

void ResponseScheduler::watch(const std::string& participant_id) {
    if (impl_->chat.participant(participant_id).type != ParticipantType::ai) {
        throw std::invalid_argument("只能观察 AI 参与者。");
    }
    impl_->participants.agent(participant_id);
    if (impl_->watched.insert(participant_id).second) {
        for (const auto& item : impl_->accessible()) {
            if (item.first.first != participant_id) {
                continue;
            }
            auto entry = impl_->make_entry(item.second);
            const auto history = impl_->chat.messages(participant_id, item.first.second);
            entry.seen = history.empty() ? 0 : history.back().id;
            impl_->entries.emplace(item.first, std::move(entry));
        }
    }
}

void ResponseScheduler::request(const std::string& actor,
                                const std::string& participant_id, GroupId group,
                                const std::string& extra_prompt,
                                std::optional<RequestLimitAction> limit_action) {
    impl_->chat.require_access(actor, ChatOperation::read, group);
    if (limit_action)
        impl_->chat.require_access(actor, ChatOperation::manage_responses, group);
    const auto target = impl_->chat.group(participant_id, group);
    impl_->chat.require_access(participant_id, ChatOperation::write, group);
    if (std::find(target.members.begin(), target.members.end(), participant_id) ==
        target.members.end()) {
        throw std::runtime_error("目标 AI 必须是当前群成员。");
    }
    watch(participant_id);
    impl_->scan(Clock::now());
    auto& entry = impl_->entries.at({participant_id, group});
    auto& agent = impl_->participants.agent(participant_id);
    if (limit_action) {
        if (entry.running || entry.forced)
            throw std::runtime_error("AI 正在回应，请等待次数限制暂停后再选择处理方式。");
        agent.resolve_request_limit(group, *limit_action);
    } else if (agent.request_limit_reached(group)) {
        throw std::runtime_error("AI 正在等待管理员决定；请用 /continue 继续，或 /finish 直接输出结果。");
    }
    if (entry.running || entry.forced) {
        record(impl_->chat.records(), "request_merged", {{"actor", participant_id}, {"group", group}});
        // 合并重复请求；运行期间新消息已经由 scan 留作下一批。
        if (entry.running && entry.pending) {
            entry.forced = true;
        }
        return;
    }
    if (!entry.failed) {
        const auto history = impl_->chat.messages(actor, group);
        if (history.empty() || history.back().id <= entry.consumed) {
            // 空群或上次空回复需要新的轮次锚点；失败续接不增加控制记录。
            impl_->chat.send_message(actor, group, "/reply");
        }
        entry.extra_prompt = extra_prompt;
    }
    entry.failed = false;
    entry.forced = true;
    if (entry.order == 0) {
        entry.order = impl_->next_order++;
    }
    record(impl_->chat.records(), "response_requested", {{"actor", participant_id}, {"group", group},
           {"requested_by", actor}, {"extra_prompt", entry.extra_prompt},
           {"resuming", entry.unfinished}});
}

bool ResponseScheduler::interrupt(const std::string& actor,
                                  const std::string& participant_id, GroupId group) {
    impl_->chat.require_access(actor, ChatOperation::write, group);
    const auto target = impl_->chat.group(actor, group);
    if (impl_->chat.participant(actor).type != ParticipantType::human ||
        std::find(target.members.begin(), target.members.end(), actor) == target.members.end() ||
        std::find(target.members.begin(), target.members.end(), participant_id) == target.members.end())
        throw std::runtime_error("打断需要当前群真人成员身份，且目标 AI 在当前群。");
    auto& agent = impl_->participants.agent(participant_id);
    watch(participant_id);
    // 不先 scan：显式停止也撤销已排队的下一轮，等待玩家的新发言。
    const auto history = impl_->chat.messages(actor, group);
    const auto stopped = agent.interrupt(impl_->chat, group);
    auto& entry = impl_->entries[{participant_id, group}];
    const auto queued = entry.pending || entry.forced;
    entry = impl_->make_entry(target);
    entry.seen = history.empty() ? 0 : history.back().id;
    entry.consumed = entry.seen;
    record(impl_->chat.records(), "response_interrupted", {{"actor", participant_id},
        {"group", group}, {"requested_by", actor}, {"explicit", true}, {"stopped", stopped || queued}});
    return stopped || queued;
}

std::vector<ResponseEvent> ResponseScheduler::poll(Clock::time_point now) {
    auto groups = impl_->scan(now);
    std::vector<ResponseEvent> events;
    const auto advance = [&](const Impl::Key& key, Impl::Entry& entry) {
        try {
            auto result = impl_->participants.agent(key.first).step(
                impl_->chat, key.second, entry.extra_prompt);
            if (result) {
                entry.running = false;
                entry.unfinished = false;
                entry.extra_prompt.clear();
                entry.wait = result->wait.value_or(WaitCondition{
                    {}, impl_->schedule.quiet_ms, impl_->schedule.max_wait_ms});
                record(impl_->chat.records(), "schedule_waiting",
                       {{"actor", key.first}, {"group", key.second}, {"wait", entry.wait}});
                events.push_back({key.first, key.second, std::move(*result), {}});
            }
        } catch (const std::exception& error) {
            const auto limit = impl_->participants.agent(key.first).request_limit_reached(key.second);
            record(impl_->chat.records(), limit ? "response_paused" : "response_failed",
                   {{"actor", key.first}, {"group", key.second}, {"error", error.what()},
                    {"request_limit_reached", limit}});
            entry.running = false;
            entry.failed = true;
            entry.forced = false;
            entry.order = 0;
            events.push_back({key.first, key.second, {}, error.what(), limit});
        }
    };
    const auto active = [&] {
        return std::count_if(impl_->entries.begin(), impl_->entries.end(), [&](const auto& item) {
            return item.second.running &&
                !impl_->participants.agent(item.first.first).waiting_for_tool(item.first.second);
        });
    };
    for (auto& item : impl_->entries) {
        if (item.second.running) {
            if (impl_->participants.agent(item.first.first).waiting_for_tool(item.first.second) &&
                std::max(static_cast<int>(active()), ai::pending_requests()) >=
                    impl_->schedule.max_concurrent) continue;
            advance(item.first, item.second);
        }
    }
    int running = 0;
    std::vector<Impl::Key> queue;
    for (auto& item : impl_->entries) {
        auto& entry = item.second;
        running += entry.running &&
            !impl_->participants.agent(item.first.first).waiting_for_tool(item.first.second) ? 1 : 0;
        if (impl_->ready(entry, groups.at(item.first), now)) {
            if (entry.order == 0) {
                entry.order = impl_->next_order++;
            }
            queue.push_back(item.first);
        }
    }
    std::sort(queue.begin(), queue.end(), [&](const auto& left, const auto& right) {
        return impl_->entries.at(left).order < impl_->entries.at(right).order;
    });
    for (const auto& key : queue) {
        if (std::max(running, ai::pending_requests()) >= impl_->schedule.max_concurrent) {
            break;
        }
        auto& entry = impl_->entries.at(key);
        record(impl_->chat.records(), "response_triggered",
               {{"actor", key.first}, {"group", key.second}, {"speakers", entry.speakers},
                {"wait", entry.wait}, {"resuming", entry.unfinished},
                {"reason", entry.forced ? "forced" :
                           now - entry.first >= std::chrono::milliseconds(entry.wait.max_wait_ms) ?
                           "max_wait" : "quiet_and_participants"}});
        const auto history = impl_->chat.messages(key.first, key.second);
        if (!entry.unfinished) {
            entry.seen = history.empty() ? 0 : history.back().id;
            entry.consumed = entry.seen;
            entry.pending = false;
            entry.speakers.clear();
        }
        entry.forced = false;
        entry.order = 0;
        entry.running = true;
        entry.unfinished = true;
        advance(key, entry);
        running += entry.running &&
            !impl_->participants.agent(key.first).waiting_for_tool(key.second) ? 1 : 0;
    }
    return events;
}

bool ResponseScheduler::has_work() const {
    return std::any_of(impl_->entries.begin(), impl_->entries.end(), [this](const auto& item) {
        const auto& entry = item.second;
        if (entry.running &&
            impl_->participants.agent(item.first.first).waiting_for_tool(item.first.second))
            return false;
        return entry.running || (!entry.failed && (entry.pending || entry.forced));
    });
}

bool ResponseScheduler::has_unfinished(const std::string& participant_id,
                                       GroupId group) const {
    const auto found = impl_->entries.find({participant_id, group});
    return found != impl_->entries.end() && found->second.unfinished;
}

nlohmann::json ResponseScheduler::save_state() const {
    using Json = nlohmann::json;
    Json entries = Json::array();
    std::set<std::string> watched;
    for (const auto& id : impl_->watched) {
        try {
            impl_->participants.agent(id);
            if (impl_->chat.participant(id).active) watched.insert(id);
        } catch (const std::exception&) {
            // 已离开的 AI 不再有模型实例，不恢复其观察任务。
        }
    }
    for (const auto& item : impl_->accessible()) {
        const auto found = impl_->entries.find(item.first);
        auto entry = found == impl_->entries.end() ? impl_->make_entry(item.second) : found->second;
        const auto paused = entry.unfinished && entry.failed &&
            impl_->participants.agent(item.first.first).request_limit_reached(item.first.second);
        state::require(!entry.running && (!entry.unfinished || paused) &&
                       !entry.pending && !entry.forced,
                       "AI 有未完成或排队的轮次，不能保存完整存档。");
        const auto history = impl_->chat.messages(item.first.first, item.first.second);
        if (found != impl_->entries.end() && entry.version == item.second.history_version) {
            for (const auto& message : history) {
                state::require(message.id <= entry.seen || !ordinary(message, impl_->chat),
                               "有未处理的新消息，请先等待 AI 完成。");
            }
        }
        entry.seen = history.empty() ? 0 : history.back().id;
        entries.push_back({{"actor", item.first.first}, {"group", item.first.second},
                           {"version", item.second.history_version}, {"seen", entry.seen},
                           {"consumed", std::min(entry.consumed, entry.seen)}, {"wait", entry.wait},
                           {"unfinished", paused}});
    }
    return {{"watched", watched}, {"entries", entries}};
}
void ResponseScheduler::restore_state(const nlohmann::json& value) {
    impl_->entries.clear();
    impl_->watched = value.at("watched").get<decltype(impl_->watched)>();
    for (const auto& id : impl_->watched) impl_->participants.agent(id);
    state::require(value.at("entries").is_array());
    const auto accessible = impl_->accessible();
    for (const auto& item : value.at("entries")) {
        const Impl::Key key{item.at("actor").get<std::string>(), state::integer(item.at("group"))};
        state::require(accessible.count(key));
        auto entry = impl_->make_entry(accessible.at(key));
        entry.version = state::integer(item.at("version"));
        entry.seen = state::integer(item.at("seen"));
        entry.consumed = state::integer(item.at("consumed"));
        entry.wait = item.at("wait").get<WaitCondition>();
        entry.unfinished = item.value("unfinished", false);
        state::require(entry.unfinished ==
                       impl_->participants.agent(key.first).request_limit_reached(key.second),
                       "暂停轮次与 AI 调度状态不一致。");
        entry.failed = entry.unfinished;
        const auto history = impl_->chat.messages(key.first, key.second);
        state::require(entry.version == accessible.at(key).history_version &&
            entry.seen == (history.empty() ? 0 : history.back().id) &&
            entry.consumed <= entry.seen && entry.wait.quiet_ms >= 0 &&
            entry.wait.quiet_ms <= 60000 && entry.wait.max_wait_ms >= 1 &&
            entry.wait.max_wait_ms <= 600000 && entry.wait.max_wait_ms >= entry.wait.quiet_ms);
        std::set<std::string> ids;
        for (const auto& id : entry.wait.participants) {
            state::require(impl_->chat.participant(id).type == ParticipantType::human &&
                           ids.insert(id).second);
        }
        state::require(impl_->entries.emplace(key, std::move(entry)).second);
    }
    state::require(impl_->entries.size() == accessible.size());
}

}  // namespace coctrpg
