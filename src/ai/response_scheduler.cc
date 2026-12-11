#include "coctrpg/response_scheduler.h"

#include "coctrpg/game/participant_manager.h"
#include "ai/model_client.h"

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
                if (!entry.pending) {
                    entry.first = now;
                }
                entry.pending = true;
                entry.last = now;
                entry.speakers.insert(message.sender_id);
                if (mentions(message.text, item.first.first)) {
                    entry.failed = false;
                    entry.forced = true;
                }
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
                                const std::string& extra_prompt) {
    impl_->chat.require_access(actor, ChatOperation::read, group);
    const auto target = impl_->chat.group(participant_id, group);
    impl_->chat.require_access(participant_id, ChatOperation::write, group);
    if (std::find(target.members.begin(), target.members.end(), participant_id) ==
        target.members.end()) {
        throw std::runtime_error("目标 AI 必须是当前群成员。");
    }
    watch(participant_id);
    impl_->scan(Clock::now());
    auto& entry = impl_->entries.at({participant_id, group});
    if (entry.running || entry.forced) {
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
                events.push_back({key.first, key.second, std::move(*result), {}});
            }
        } catch (const std::exception& error) {
            entry.running = false;
            entry.failed = true;
            entry.forced = false;
            entry.order = 0;
            events.push_back({key.first, key.second, {}, error.what()});
        }
    };
    for (auto& item : impl_->entries) {
        if (item.second.running) {
            advance(item.first, item.second);
        }
    }
    int running = 0;
    std::vector<Impl::Key> queue;
    for (auto& item : impl_->entries) {
        auto& entry = item.second;
        running += entry.running ? 1 : 0;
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
        running += entry.running ? 1 : 0;
    }
    return events;
}

bool ResponseScheduler::has_work() const {
    return std::any_of(impl_->entries.begin(), impl_->entries.end(), [](const auto& item) {
        const auto& entry = item.second;
        return entry.running || (!entry.failed && (entry.pending || entry.forced));
    });
}

bool ResponseScheduler::has_unfinished(const std::string& participant_id,
                                       GroupId group) const {
    const auto found = impl_->entries.find({participant_id, group});
    return found != impl_->entries.end() && found->second.unfinished;
}

}  // namespace coctrpg
