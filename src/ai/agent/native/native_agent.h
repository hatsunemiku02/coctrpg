#pragma once

#include "coctrpg/agent.h"

namespace coctrpg::ai {

class ModelClient;
namespace native {
struct Turn;
struct Session;
struct RequestContext;
}

// 原生会话生命周期与回合协调；工具只能经 AgentHost 执行。
class NativeAgent final : public Agent {
public:
    NativeAgent(AgentHost host, AgentConfig config);
    ~NativeAgent() override;
    std::string runtime() const override { return "native"; }
    AgentCapabilities capabilities() const override { return {true, true, true}; }
    std::optional<AgentReply> step(GroupId, const std::string& = {}) const override;
    void cancel(GroupId) const override;
    bool interrupt(GroupId) const override;
    bool waiting_for_tool(GroupId) const override;
    bool request_limit_reached(GroupId) const override;
    void resolve_request_limit(GroupId, RequestLimitAction) const override;
    void set_reasoning_effort(const std::string&) override;
    void set_thinking_budget(std::optional<int>) override;
    nlohmann::json thinking_state(GroupId) const override;
    static std::unique_ptr<Agent> from_state(
        AgentHost, const nlohmann::json&, const std::vector<const Agent*>&);

protected:
    nlohmann::json export_state() const override;
    void import_state(const nlohmann::json&) override;

private:
    using Turn = native::Turn;
    using Session = native::Session;
    void pause_tools(Turn&) const;
    bool receive_response(const ChatGroup&, Session&, const std::vector<ToolDefinition>&) const;
    bool advance_tools(const ChatGroup&, Session&) const;
    void start_request(GroupId, Session&, std::vector<ToolDefinition>, native::RequestContext) const;
    std::string participant_id_;
    AgentConfig config_;
    std::shared_ptr<ModelClient> client_;
    Records records_;
    mutable std::map<GroupId, std::unique_ptr<Session>> sessions_;
};

}  // namespace coctrpg::ai
