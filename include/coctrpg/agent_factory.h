#pragma once

#include "coctrpg/agent.h"

namespace coctrpg::ai {

class AgentProvider {
public:
    virtual ~AgentProvider() = default;
    virtual std::string name() const = 0;
    virtual std::unique_ptr<Agent> create(AgentHost host, AgentConfig config) const = 0;
    // 凭证和运行设置来自当前配置，存档仅提供会话状态。
    // 构造、from_state 和 import_state 不执行工具、不发布正文或启动后台任务；
    // 候选实例析构不得撤销其他实例持有的外部操作，确保失败读档可回退。
    virtual std::unique_ptr<Agent> from_state(
        AgentHost host, const nlohmann::json& state,
        const std::vector<const Agent*>& configured) const = 0;
};

class AgentFactory {
public:
    AgentFactory();
    void register_provider(std::shared_ptr<const AgentProvider> provider);
    std::unique_ptr<Agent> create(AgentHost host, AgentConfig config) const;
    std::unique_ptr<Agent> restore(
        AgentHost host, const nlohmann::json& state,
        const std::vector<const Agent*>& configured = {}) const;

private:
    const AgentProvider& provider(const std::string& runtime) const;
    std::map<std::string, std::shared_ptr<const AgentProvider>> providers_;
};

}  // namespace coctrpg::ai
