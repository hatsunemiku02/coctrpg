#include "coctrpg/agent_factory.h"

#include "ai/agent/native/native_agent.h"
#include "ai/agent/opencode/opencode_agent.h"
#include "state.h"

#include <stdexcept>
#include <utility>

namespace coctrpg::ai {
namespace {

class NativeProvider final : public AgentProvider {
public:
    std::string name() const override { return "native"; }
    std::unique_ptr<Agent> create(AgentHost host, AgentConfig config) const override {
        return std::make_unique<NativeAgent>(std::move(host), std::move(config));
    }
    std::unique_ptr<Agent> from_state(
        AgentHost host, const nlohmann::json& value,
        const std::vector<const Agent*>& configured) const override {
        return NativeAgent::from_state(std::move(host), value, configured);
    }
};

class OpenCodeProvider final : public AgentProvider {
public:
    std::string name() const override { return "opencode"; }
    std::unique_ptr<Agent> create(AgentHost host, AgentConfig config) const override {
        return std::make_unique<OpenCodeAgent>(std::move(host), std::move(config));
    }
    std::unique_ptr<Agent> from_state(AgentHost host, const nlohmann::json& value,
                                    const std::vector<const Agent*>& configured) const override {
        return OpenCodeAgent::from_state(std::move(host), value, configured);
    }
};

}  // namespace

AgentFactory::AgentFactory() {
    register_provider(std::make_shared<NativeProvider>());
    register_provider(std::make_shared<OpenCodeProvider>());
}

void AgentFactory::register_provider(std::shared_ptr<const AgentProvider> value) {
    if (!value || value->name().empty())
        throw std::invalid_argument("Agent 后端名称不能为空。");
    const auto name = value->name();
    if (!providers_.emplace(name, std::move(value)).second)
        throw std::invalid_argument("Agent 后端已注册：" + name);
}

const AgentProvider& AgentFactory::provider(const std::string& runtime) const {
    const auto found = providers_.find(runtime);
    if (found == providers_.end()) throw std::invalid_argument("未注册 Agent 后端：" + runtime);
    return *found->second;
}

std::unique_ptr<Agent> AgentFactory::create(AgentHost host, AgentConfig config) const {
    if (!config.runtime_options.is_object())
        throw std::invalid_argument("Agent runtime_options 必须是对象。");
    const auto runtime = config.runtime;
    const auto actor = host.actor();
    auto result = provider(runtime).create(std::move(host), std::move(config));
    state::require(result && result->runtime() == runtime && result->actor() == actor,
                   "Agent 工厂返回的后端或身份不匹配。");
    return result;
}

std::unique_ptr<Agent> AgentFactory::restore(
    AgentHost host, const nlohmann::json& value,
    const std::vector<const Agent*>& configured) const {
    state::require(value.is_object());
    const auto runtime = value.value("runtime", std::string{"native"});
    state::require(value.value("runtime_version", 1) == 1, "Agent 存档版本不支持。");
    const auto actor = host.actor();
    state::require(!value.contains("actor") || value.at("actor") == actor,
                   "存档 AI 上下文的参与者身份不匹配。");
    auto result = provider(runtime).from_state(std::move(host), value, configured);
    state::require(result && result->runtime() == runtime && result->actor() == actor,
                   "Agent 工厂返回的后端或身份不匹配。");
    result->restore_state(value);
    return result;
}

}  // namespace coctrpg::ai
