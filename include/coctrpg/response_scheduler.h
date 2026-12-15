#pragma once

#include "coctrpg/chat.h"
#include "coctrpg/agent_types.h"

#include <chrono>
#include <memory>

namespace coctrpg {
class ParticipantManager;

struct ResponseSchedule {
    int quiet_ms = 2000;
    int max_wait_ms = 15000;
    int max_concurrent = 1;
};

struct ResponseEvent {
    std::string participant_id;
    GroupId group = 0;
    AgentReply reply;
    std::string error;
    bool request_limit_reached = false;
};

// 只决定 AI 何时回应与任务顺序，不理解 KP/PL 或跑团规则。
// poll 与 Chat/工具变更在同一线程执行；每次请求只包含一个群。
class ResponseScheduler {
public:
    using Clock = std::chrono::steady_clock;
    ResponseScheduler(Chat& chat, ParticipantManager& participants,
                      ResponseSchedule schedule = {});
    ~ResponseScheduler();

    void watch(const std::string& participant_id);
    void request(const std::string& actor, const std::string& participant_id,
                 GroupId group, const std::string& extra_prompt = {},
                 std::optional<RequestLimitAction> limit_action = std::nullopt);
    bool interrupt(const std::string& actor, const std::string& participant_id, GroupId group);
    std::vector<ResponseEvent> poll(Clock::time_point now = Clock::now());
    bool has_work() const;
    bool has_unfinished(const std::string& participant_id, GroupId group) const;
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace coctrpg
