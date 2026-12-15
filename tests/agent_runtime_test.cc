// Deliberately uses only the public runtime/game API, without ModelClient or ModelReply.
#include "coctrpg/game.h"
#include "config.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace coctrpg;
using Json = nlohmann::json;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class F> void rejected(F action, const char* message) {
    bool failed = false;
    try { action(); } catch (const std::exception&) { failed = true; }
    require(failed, message);
}

class StubAgent final : public ai::Agent {
public:
    StubAgent(ai::AgentHost host, std::string name) : Agent(std::move(host)), name_(std::move(name)) {}
    std::string runtime() const override { return name_; }
    std::optional<AgentReply> step(GroupId group, const std::string& prompt) const override {
        host().require_access(ChatOperation::write, group);
        const auto history = host().messages(group);
        require(!history.empty(), "stub receives group history");
        ++calls_;
        AgentReply reply;
        reply.text = name_ + ": " + prompt;
        host().send_message(group, reply.text);
        reply.wait = WaitCondition{{"player"}, 0, 1};
        return reply;
    }
    void cancel(GroupId) const override {}
    bool interrupt(GroupId group) const override {
        host().require_access(ChatOperation::write, group);
        return false;
    }
protected:
    Json export_state() const override { return {{"calls", calls_}}; }
    void import_state(const Json& value) override {
        require(value.at("calls").is_number_integer() && value.at("calls") >= 0,
                "invalid stub state");
        calls_ = value.at("calls").get<int>();
    }
private:
    std::string name_;
    mutable int calls_ = 0;
};

class StubProvider final : public ai::AgentProvider {
public:
    explicit StubProvider(std::string name) : name_(std::move(name)) {}
    std::string name() const override { return name_; }
    std::unique_ptr<ai::Agent> create(ai::AgentHost host, AgentConfig config) const override {
        require(config.runtime_options.value("marker", "") == "passed-through",
                "runtime options must reach the provider");
        return std::make_unique<StubAgent>(std::move(host), name_);
    }
    std::unique_ptr<ai::Agent> from_state(
        ai::AgentHost host, const Json&, const std::vector<const ai::Agent*>&) const override {
        return std::make_unique<StubAgent>(std::move(host), name_);
    }
private:
    std::string name_;
};

struct Tools : FunctionTools {
    int executions = 0;
    ToolContext seen;
    std::vector<ToolDefinition> definitions() const override { return {{"effect", "effect", "{}"}}; }
    std::optional<std::string> execute(const ToolContext& context, const ToolCall&) override {
        ++executions;
        seen = context;
        return R"({"ok":true})";
    }
};

void alternate_runtime() {
    auto factory = std::make_shared<ai::AgentFactory>();
    factory->register_provider(std::make_shared<StubProvider>("stub"));
    factory->register_provider(std::make_shared<StubProvider>("other"));
    rejected([&] { factory->register_provider(std::make_shared<StubProvider>("stub")); },
             "duplicate providers must be rejected");
    AgentConfig agent;
    agent.runtime = "stub";
    agent.runtime_options = {{"marker", "passed-through"}};
    // The alternate runtime needs neither a valid model nor a system prompt.
    agent.model.base_url.clear();
    agent.model.name.clear();
    GameConfig config;
    config.kp.type = ParticipantType::ai;
    config.kp_agent = agent;
    config.agent_factory = factory;
    Game game(std::move(config));
    const auto group = game.main_group_id();
    game.chat.send_message("player", group, "hello");
    game.responses.request("player", "kp", group, "opening");
    const auto events = game.responses.poll();
    require(events.size() == 1 && events[0].error.empty() && events[0].reply.text == "stub: opening",
            "scheduler must dispatch the alternate backend");
    auto& current = game.participants.agent("kp");
    require(!current.capabilities().thinking_budget && !current.request_limit_reached(group),
            "optional controls must default to unsupported");
    rejected([&] { current.set_thinking_budget(10); }, "unsupported budget must fail explicitly");
    rejected([&] { current.set_reasoning_effort("high"); }, "unsupported effort must fail explicitly");
    rejected([&] { current.resolve_request_limit(group, RequestLimitAction::finish_response); },
             "unsupported limits must fail explicitly");
    const auto saved = game.participants.save_state();
    require(saved["kp"]["agent"]["runtime"] == "stub" &&
            saved["kp"]["agent"]["runtime_version"] == 1 &&
            saved["kp"]["agent"]["actor"] == "kp", "state envelope must identify backend and actor");
    agent.runtime = "other";
    game.participants.bind_agent("kp", agent);
    game.participants.restore_state(saved);
    require(game.participants.agent("kp").runtime() == "stub" &&
            game.participants.agent("kp").save_state()["calls"] == 1,
            "restore routes by saved backend even after rebinding");
    // kp sorts before player: a failure after reconstructing kp must leave all existing entries intact.
    auto* original = &game.participants.agent("kp");
    auto invalid = saved;
    invalid["player"]["role"] = 99;
    rejected([&] { game.participants.restore_state(invalid); }, "bad state must fail");
    require(&game.participants.agent("kp") == original && game.participants.save_state() == saved,
            "failed participant restore must preserve existing agents and state");
    for (const auto& field : {"runtime", "actor", "runtime_version", "calls"}) {
        auto broken = saved["kp"]["agent"];
        if (std::string(field) == "runtime") broken[field] = "missing";
        else if (std::string(field) == "actor") broken[field] = "player";
        else broken[field] = -1;
        rejected([&] { factory->restore(ai::AgentHost(game.chat, "kp"), broken); },
                 "wrong backend, actor, version or state must be rejected");
    }
}

void host_permissions() {
    GameConfig config;
    config.kp.type = ParticipantType::ai;
    AgentConfig native;
    native.system_prompt = "test only";
    config.kp_agent = native;
    Game game(std::move(config));
    const auto group = game.main_group_id();
    const auto private_group = game.chat.create_group("player", "private", {"player"});
    Tools tools;
    ai::AgentHost host(game.chat, "kp", &tools);
    require(host.tool_definitions().size() == 1, "host exposes configured definitions");
    host.execute_tool(group, 42, {"id", "effect", "{}"});
    require(tools.executions == 1 && tools.seen.actor == "kp" && tools.seen.group == group &&
            tools.seen.turn == 42, "host binds tool identity and group");
    rejected([&] { host.messages(private_group); }, "host cannot read another group");
    rejected([&] { host.send_message(private_group, "leak"); }, "host cannot write another group");
    rejected([&] { host.execute_tool(private_group, 1, {"id", "effect", "{}"}); },
             "host cannot execute tools in another group");
    const auto visible = host.groups();
    require(std::none_of(visible.begin(), visible.end(), [&](const auto& g) { return g.id == private_group; }),
            "host cannot list inaccessible groups");
    game.chat_permissions.grant_group("kp", group, {true, false, false});
    host.messages(group);
    rejected([&] { host.execute_tool(group, 1, {"id", "effect", "{}"}); },
             "read access alone cannot execute tools");
    require(tools.executions == 1, "denied tool must not execute");
    game.chat_permissions.grant_group("kp", group, {true, true, false});
    game.chat.remove_member("player", group, "kp");
    rejected([&] { host.execute_tool(group, 1, {"id", "effect", "{}"}); },
             "removed agent cannot retain tool access");
}

void legacy_native() {
    AgentConfig agent;
    agent.system_prompt = "test only";
    GameConfig config;
    config.kp.type = ParticipantType::ai;
    config.kp_agent = agent;
    Game game(std::move(config));
    auto saved = game.participants.save_state();
    saved["kp"]["agent"].erase("runtime");
    saved["kp"]["agent"].erase("runtime_version");
    game.participants.restore_state(saved);
    require(game.participants.agent("kp").runtime() == "native", "legacy state defaults to native");
    auto configured_legacy = saved;
    configured_legacy["kp"]["agent"].erase("config");
    game.participants.restore_state(configured_legacy);
    require(game.participants.agent("kp").capabilities().thinking_budget, "native retains controls");
    const auto state = game.participants.agent("kp").save_state();
    require(state["config"]["model"].count("api_key") == 0, "native state never persists credentials");
    auto bad = game.participants.save_state();
    bad["kp"]["agent"]["sessions"][0]["group"] = 999;
    auto* original = &game.participants.agent("kp");
    rejected([&] { game.participants.restore_state(bad); }, "invalid native session must fail");
    require(&game.participants.agent("kp") == original, "bad native restore preserves original");
}

void config_routing() {
    const auto root = std::filesystem::temp_directory_path() /
        ("coctrpg-agent-config-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    struct Cleanup {
        std::filesystem::path root;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(root, error); }
    } cleanup{root};
    std::ofstream(root / "prompt.txt") << "KP prompt";
    std::ofstream(root / "context.txt") << "Fixed scenario";
    std::ofstream(root / "compact.txt") << "Summarize confirmed facts";
    Json document{{"agent", {{"runtime", "stub"}, {"runtime_options", {{"marker", "passed-through"}}}}},
                  {"paths", {{"resources", "."}}},
                  {"kp", {{"prompt_file", "prompt.txt"}, {"overview_file", "context.txt"},
                          {"compaction_prompt_file", "missing-for-alternate.txt"}}}};
    const auto path = root / "config.json";
    const auto write = [&] { std::ofstream(path) << document.dump(); };
    write();
    const auto alternate = console::load_config(path);
    require(alternate.kp_agent->runtime == "stub" && alternate.kp_agent->compaction_prompt.empty() &&
            alternate.kp_agent->runtime_options["marker"] == "passed-through",
            "alternate config does not require native model or compaction settings");
    document["agent"]["runtime_options"] = 1;
    write();
    rejected([&] { console::load_config(path); }, "runtime options must be an object");
    document.erase("agent");
    document["model"] = {{"backend", "ollama"}, {"base_url", "http://127.0.0.1:11434/v1"}, {"name", "fixture"}};
    document["kp"]["compaction_prompt_file"] = "compact.txt";
    write();
    const auto native = console::load_config(path);
    require(native.kp_agent->runtime == "native" && native.kp_agent->model.name == "fixture" &&
            !native.kp_agent->compaction_prompt.empty(), "legacy config retains native defaults");
}

int main() try {
    alternate_runtime();
    host_permissions();
    legacy_native();
    config_routing();
    require(ai::pending_requests() == 0, "no model requests should run during interface tests");
    { ai::AgentActivity activity; require(ai::pending_requests() == 1, "shared activity count"); }
    require(ai::pending_requests() == 0, "activity releases count");
    std::cout << "PASS alternate backend, scheduler, permissions, restore routing, legacy state and controls\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
