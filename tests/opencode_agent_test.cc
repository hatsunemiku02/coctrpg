#include "coctrpg/game.h"
#include <chrono>
#include <iostream>
#include <thread>
#include <stdexcept>

using namespace coctrpg;
using Json = nlohmann::json;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejected(F action) {
    bool failed = false;
    try { action(); } catch (const std::exception&) { failed = true; }
    require(failed, "invalid state/permission must be rejected");
}
class Tools final : public FunctionTools {
public:
    std::thread::id owner = std::this_thread::get_id();
    int effects = 0;
    int cancellations = 0;
    bool approved = false;
    std::vector<ToolContext> contexts;
    std::vector<ToolDefinition> definitions() const override {
        return {{"effect", "Record a game effect", R"({"type":"object"})"},
                {"pending", "Wait for game approval", R"({"type":"object"})"}};
    }
    std::optional<std::string> execute(const ToolContext& context, const ToolCall& call) override {
        require(owner == std::this_thread::get_id(), "tools execute on calling thread");
        contexts.push_back(context);
        if (call.name == "pending" && !approved) return std::nullopt;
        ++effects;
        return Json{{"ok", true}, {"count", effects}}.dump();
    }
    void cancel(const ToolContext&) override { ++cancellations; }
    std::string context(const std::string& actor, GroupId group) const override {
        return actor + "/" + std::to_string(group) + " visible materials";
    }
};
AgentReply drive(ai::Agent& agent, GroupId group, const std::string& prompt) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
    while (std::chrono::steady_clock::now() < deadline) {
        if (auto reply = agent.step(group, prompt)) return *reply;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("OpenCode fixture did not finish");
}
int main(int argc, char** argv) {
    try {
        require(argc == 3 || argc == 4, "expected server URL and isolated directory");
        GameConfig game_config;
        game_config.kp.type = ParticipantType::ai;
        AgentConfig native; native.system_prompt = "test";
        game_config.kp_agent = native;
        Game game(std::move(game_config));
        const auto group = game.main_group_id();
        Tools tools;
        AgentConfig config;
        config.runtime = "opencode";
        config.system_prompt = "You are the keeper. Use only game tools.";
        config.context = "Initial keeper context.";
        config.runtime_options = {{"url", argv[1]}, {"directory", argv[2]}, {"timeout_ms", 1000},
            {"turn_timeout_ms", 20000}, {"password_env", ""}, {"model", {{"providerID", "fixture"}, {"id", "test"}}}};
        if (argc == 4) {
            config.runtime_options["password_env"] = "OPENCODE_SERVER_PASSWORD";
            config.runtime_options["timeout_ms"] = 5000;
            config.runtime_options["turn_timeout_ms"] = 60000;
        }
        ai::AgentFactory factory;
        auto agent = factory.create(ai::AgentHost(game.chat, "kp", &tools), config);
        require(agent->runtime() == "opencode" && !agent->capabilities().thinking_budget &&
            ai::pending_requests() == 0, "constructor must be local and capabilities honest");
        game.chat.send_message("player", group, "first input");
        if (argc == 4) {
            auto reply = drive(*agent, group, "Use game_effect once, then finish_response with player and quiet_ms 0, max_wait_ms 100.");
            require(reply.text == "真实服务。" && tools.effects == 1 && reply.wait,
                "actual OpenCode must publish text, execute a bridged tool and finish");
            const auto saved = agent->save_state();
            auto restored = factory.restore(ai::AgentHost(game.chat, "kp", &tools), saved, {agent.get()});
            game.chat.send_message("player", group, "continue after loading");
            reply = drive(*restored, group, "Finish with player, quiet_ms 0 and max_wait_ms 100; no effects.");
            require(reply.text == "读档继续。" && tools.effects == 1 && reply.wait,
                "actual OpenCode transcript import must resume without repeating game effects");
            std::cout << "Actual OpenCode service, MCP tools and isolated restore passed\n";
            return 0;
        }
        auto reply = drive(*agent, group, "MODE:normal");
        require(reply.text == "第一句。\n第二句。" && reply.wait && reply.wait->participants == std::vector<std::string>{"player"},
            "publication and finish wait must match the game protocol");
        require(tools.effects == 2, "same call ID must execute once; equal arguments with a new ID execute again");
        for (const auto& c : tools.contexts) require(c.actor == "kp" && c.group == group && c.turn == 1,
            "model arguments cannot forge the trusted tool context");
        const auto state = agent->save_state();
        require(state.at("runtime") == "opencode" && state.at("sessions")[0].at("ledger").size() == 3,
            "checkpoint includes complete tool ledger");
        game.chat.send_message("player", group, "second input");
        reply = drive(*agent, group, "MODE:second");
        if (reply.text != "第三句。" || tools.effects != 2)
            std::cerr << "second reply=" << reply.text << " effects=" << tools.effects << '\n';
        require(reply.text == "第三句。" && tools.effects == 2, "session reuse must not repeat old tool IDs");
        const auto other = game.chat.create_group("player", "second group", {"kp", "player"});
        game.chat.send_message("player", other, "private second group input");
        reply = drive(*agent, other, "MODE:group");
        require(reply.text == "另一个群。", "each group has a separate OpenCode session");
        const auto denied = game.chat.create_group("player", "hidden", {"player"});
        rejected([&] { agent->step(denied); });
        game.chat.send_message("player", group, "pause input");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!agent->waiting_for_tool(group) && std::chrono::steady_clock::now() < deadline) {
            agent->step(group, "MODE:pause");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        require(agent->waiting_for_tool(group), "approval must suspend through public lifecycle");
        const auto paused = agent->save_state();
        const auto before_cancel = tools.cancellations;
        auto invalid = paused;
        invalid["sessions"][0]["turn"]["texts"][0]["published"] = "forged text";
        rejected([&] { factory.restore(ai::AgentHost(game.chat, "kp", &tools), invalid, {agent.get()}); });
        invalid = paused;
        invalid["sessions"][0]["turn"]["reply"]["text"] = "forged reply";
        rejected([&] { factory.restore(ai::AgentHost(game.chat, "kp", &tools), invalid, {agent.get()}); });
        invalid = paused;
        const auto& old = invalid["sessions"][0]["ledger"][0];
        invalid["sessions"][0]["turn"]["reply"]["tools"].push_back({{"id", old["id"]},
            {"name", old["name"]}, {"arguments", old["arguments"]}, {"result", "{\"ok\":true}"}});
        rejected([&] { factory.restore(ai::AgentHost(game.chat, "kp", &tools), invalid, {agent.get()}); });
        require(tools.cancellations == before_cancel && agent->waiting_for_tool(group),
            "failed restore cannot cancel tools owned by the original agent");
        auto restored = factory.restore(ai::AgentHost(game.chat, "kp", &tools), paused, {agent.get()});
        require(tools.cancellations == before_cancel, "restoring a candidate must perform no external work");
        restored.reset();
        require(tools.cancellations == before_cancel, "discarding a restored candidate cannot cancel original tools");
        restored = factory.restore(ai::AgentHost(game.chat, "kp", &tools), paused, {agent.get()});
        agent.reset();
        tools.approved = true;
        reply = drive(*restored, group, "ignored after restore");
        require(reply.text == "暂停前。\n恢复后。" && tools.effects == 3,
            "restore publishes only new text and executes the newly approved tool once");
        game.chat.send_message("player", group, "interrupt input");
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!restored->waiting_for_tool(group) && std::chrono::steady_clock::now() < end) {
            tools.approved = false;
            restored->step(group, "MODE:interrupt");
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        require(restored->interrupt(group), "active OpenCode turn can be interrupted");
        const auto effects = tools.effects;
        game.chat.send_message("player", group, "after interruption");
        reply = drive(*restored, group, "MODE:after");
        require(reply.text == "打断后继续。" && tools.effects == effects, "interruption keeps completed effects and discards pending tools");
        tools.approved = false;
        const auto cancellations = tools.cancellations;
        game.chat.send_message("player", group, "failure input");
        rejected([&] { drive(*restored, group, "MODE:failure"); });
        require(tools.effects == effects && tools.cancellations > cancellations && !restored->waiting_for_tool(group),
            "external failure must report an error and cancel pending approvals without executing effects");
        rejected([&] { restored->step(group); });
        require(tools.effects == effects, "failed execution cannot resume its pending tools");
        restored.reset();
        const auto idle = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (ai::pending_requests() && std::chrono::steady_clock::now() < idle)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(ai::pending_requests() == 0, "cancelled I/O eventually exits and idle MCP listener is not counted");
        std::cout << "OpenCode public lifecycle passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
