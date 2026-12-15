#pragma once

#include "coctrpg/agent_config.h"
#include "coctrpg/agent_host.h"
#include "coctrpg/agent_types.h"

#include <memory>

namespace coctrpg::ai {

// 运行后端公共生命周期；协议、压缩、模型请求属于具体实现。
class Agent {
public:
    explicit Agent(AgentHost host);
    virtual ~Agent() = default;
    virtual std::string runtime() const = 0;
    virtual AgentCapabilities capabilities() const { return {}; }
    const std::string& actor() const { return host_.actor(); }
    // extra_prompt 只用于新回合；暂停、重试和续接沿用原回合提示。
    AgentReply respond(GroupId group, const std::string& extra_prompt = {}) const;
    // 后台只处理后端 I/O，聊天发布和工具执行仍由调用线程推进。
    virtual std::optional<AgentReply> step(
        GroupId group, const std::string& extra_prompt = {}) const = 0;
    virtual void cancel(GroupId group) const = 0;
    virtual bool interrupt(GroupId group) const = 0;
    virtual bool waiting_for_tool(GroupId) const { return false; }
    virtual bool request_limit_reached(GroupId) const { return false; }
    virtual void resolve_request_limit(GroupId, RequestLimitAction) const;
    virtual void set_reasoning_effort(const std::string&);
    virtual void set_thinking_budget(std::optional<int>);
    virtual nlohmann::json thinking_state(GroupId) const;
    // 通用封套标识后端、版本和身份；缺少后端标识的旧存档归 native。
    nlohmann::json save_state() const;
    void restore_state(const nlohmann::json& state);

protected:
    const AgentHost& host() const { return host_; }
    virtual nlohmann::json export_state() const = 0;
    virtual void import_state(const nlohmann::json& state) = 0;

private:
    AgentHost host_;
};

// 所有后端共享后台请求计数，取消尚未退出的请求仍计入并发限制。
class AgentActivity {
public:
    AgentActivity();
    ~AgentActivity();
    AgentActivity(const AgentActivity&) = delete;
    AgentActivity& operator=(const AgentActivity&) = delete;
};
int pending_requests();

}  // namespace coctrpg::ai
