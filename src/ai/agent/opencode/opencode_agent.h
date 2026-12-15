#pragma once
#include "coctrpg/agent.h"
#include "ai/agent/opencode/mcp_bridge.h"
#include "ai/agent/native/sentence_buffer.h"
#include <set>
#include <future>

namespace coctrpg::ai::opencode {
struct Text {
    std::string key;
    std::string received;
    std::string published;
    SentenceBuffer buffer;
    bool ended = false;
};
struct Work {
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Json> events;
    bool live_ready = false;
    bool initialized = false;
    bool done = false;
    std::string error;
    Json snapshot;
};
struct Turn {
    std::uint64_t id = 0;
    std::string prompt_id = identifier("msg_");
    std::string prompt;
    bool completed = false;
    bool finishing = false;
    bool baselined = false;
    bool live_safe = true;
    bool waiting_tool = false;
    bool tools_active = false;
    std::string failure;
    AgentReply reply;
    std::vector<Text> texts;
    std::set<std::string> live_ids;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point next_sentence{};
};
struct Session {
    std::string external_id = identifier("ses_");
    std::string directory;
    bool initialized = false;
    bool restore_snapshot = false;
    Json snapshot;
    std::uint64_t seq = 0;
    std::uint64_t history_version = 0;
    std::uint64_t last_message = 0;
    std::uint64_t next_turn = 0;
    std::string context;
    std::string notice;
    std::set<std::uint64_t> published_ids;
    std::unique_ptr<Turn> turn;
    std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();
    std::shared_ptr<Work> work;
    std::shared_future<void> interruption;
};
}

namespace coctrpg::ai {
class OpenCodeAgent final : public Agent {
public:
    OpenCodeAgent(AgentHost, AgentConfig);
    ~OpenCodeAgent() override;
    std::string runtime() const override { return "opencode"; }
    std::optional<AgentReply> step(GroupId, const std::string& = {}) const override;
    void cancel(GroupId) const override;
    bool interrupt(GroupId) const override;
    bool waiting_for_tool(GroupId) const override;
    static std::unique_ptr<Agent> from_state(AgentHost, const nlohmann::json&,
                                           const std::vector<const Agent*>&);
protected:
    nlohmann::json export_state() const override;
    void import_state(const nlohmann::json&) override;
private:
    void launch(GroupId, opencode::Session&) const;
    void receive(opencode::Session&) const;
    void stop(opencode::Session&) const;
    bool publish(GroupId, opencode::Session&) const;
    bool tool(GroupId, opencode::Session&) const;
    AgentConfig config_;
    opencode::Options options_;
    std::string instance_ = opencode::identifier("");
    mutable std::shared_ptr<opencode::McpBridge> bridge_;
    mutable std::map<GroupId, std::unique_ptr<opencode::Session>> sessions_;
};
}
