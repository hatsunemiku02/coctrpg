#include "coctrpg/agent.h"

#include "state.h"

#include <atomic>
#include <stdexcept>
#include <thread>
#include <utility>

namespace coctrpg::ai {
namespace {
std::atomic<int> activities{0};
}

Agent::Agent(AgentHost host) : host_(std::move(host)) {}

AgentReply Agent::respond(GroupId group, const std::string& extra_prompt) const {
    for (;;) {
        auto result = step(group, extra_prompt);
        if (result) return std::move(*result);
        if (waiting_for_tool(group))
            throw std::runtime_error("工具正在等待外部审批，请通过 step 非阻塞续接。");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void Agent::resolve_request_limit(GroupId, RequestLimitAction) const {
    throw std::runtime_error("当前 Agent 后端不支持次数限制控制。");
}
void Agent::set_reasoning_effort(const std::string&) {
    throw std::runtime_error("当前 Agent 后端不支持思考档位设置。");
}
void Agent::set_thinking_budget(std::optional<int>) {
    throw std::runtime_error("当前 Agent 后端不支持思考预算设置。");
}
nlohmann::json Agent::thinking_state(GroupId) const {
    throw std::runtime_error("当前 Agent 后端不提供思考状态。");
}

nlohmann::json Agent::save_state() const {
    auto value = export_state();
    state::require(value.is_object(), "Agent 后端须保存对象状态。");
    value["runtime"] = runtime();
    value["runtime_version"] = 1;
    value["actor"] = actor();
    return value;
}

void Agent::restore_state(const nlohmann::json& value) {
    state::require(value.is_object());
    state::require(value.value("runtime", std::string{"native"}) == runtime(),
                   "存档的 Agent 运行后端不匹配。");
    state::require(value.value("runtime_version", 1) == 1, "Agent 存档版本不支持。");
    state::require(!value.contains("actor") || value.at("actor") == actor(),
                   "存档 AI 上下文的参与者身份不匹配。");
    import_state(value);
}

AgentActivity::AgentActivity() { ++activities; }
AgentActivity::~AgentActivity() { --activities; }
int pending_requests() { return activities.load(); }

}  // namespace coctrpg::ai
