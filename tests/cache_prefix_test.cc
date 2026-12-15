#include "coctrpg/game.h"
#include "coctrpg/model_client.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace coctrpg;
using Json = nlohmann::json;

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

struct Tools : FunctionTools {
    int changes = 0;
    int payload_size = 0;
    mutable int snapshots = 0;
    std::vector<ToolDefinition> definitions() const override {
        return {{"advance", "Change progress", "{}"}, {"pending", "Pending effect", "{}"}};
    }
    std::string context(const std::string&, GroupId) const override {
        return "Scenario directory and available sources, revision " + std::to_string(changes);
    }
    std::string turn_context(const std::string&, GroupId) const override {
        ++snapshots;
        return "Progress snapshot " + std::to_string(changes);
    }
    std::optional<std::string> execute(const ToolContext&, const ToolCall& call) override {
        require(call.name == "advance", "pending/disabled tool must never execute");
        ++changes;
        if (payload_size)
            return Json{{"ok", true}, {"data", "retained-latest-result-" + std::to_string(changes) +
                        std::string(payload_size, 'R')}}.dump();
        return R"({"ok":true,"progress":"updated"})";
    }
};

void pause(ai::Agent& agent, Chat& chat, GroupId group,
           const std::string& instruction = "Original turn instruction") {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!agent.request_limit_reached(group)) {
        require(std::chrono::steady_clock::now() < deadline, "pause timed out");
        try { agent.step(chat, group, instruction); }
        catch (const std::exception&) {
            require(agent.request_limit_reached(group), "unexpected failure before pause");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

int main(int argc, char** argv) try {
    require(argc == 4, "usage: cache_prefix_test URL BACKEND MODE");
    const std::string backend = argv[2], mode = argv[3];
    AgentConfig config;
    config.system_prompt = "Use tools and preserve confirmed history.";
    config.context = std::string(1024, 'B') + " Fixed scenario background.";
    config.model.base_url = argv[1];
    config.model.name = "cache-" + backend + "-" + mode;
    config.model.timeout_seconds = 8;
    config.model.thinking_budget = 100;
    if (backend == "openai") {
        config.model.backend = ModelBackend::openai;
        config.model.api_key = "test-only";
    } else if (backend == "responses") {
        config.model.backend = ModelBackend::openai_responses;
        config.model.api_key = "test-only";
        config.model.thinking_budget = -1;
    }
    if (mode != "sequence" && mode != "compact" && mode != "compact_active") config.max_tool_calls = 1;
    if (mode == "compact" || mode == "compact_active") {
        config.context_window_tokens = 16384;
        config.max_output_tokens = 1024;
        config.summary_tokens = 512;
        config.recent_messages = 2;
    }
    if (mode == "compact_active") config.max_tool_calls = 2;
    GameConfig game_config;
    game_config.kp.type = ParticipantType::ai;
    game_config.kp_agent = config;
    Game game(std::move(game_config));
    Tools tools;
    ai::Agent agent("kp", config, &tools);
    const auto group = game.main_group_id();
    if (mode == "compact") {
        for (int i = 0; i < 12; ++i)
            game.chat.send_message("player", group, "Old record " + std::to_string(i) +
                                   std::string(1000, 'H'));
    }
    if (mode == "compact_active") {
        tools.payload_size = 3500;
        for (int i = 0; i < 4; ++i)
            game.chat.send_message("player", group, "Old record " + std::to_string(i) +
                                   std::string(300, 'H'));
    }
    game.chat.send_message("player", group, "Begin");

    if (mode == "compact_active") {
        pause(agent, game.chat, group, "Opening turn instruction");
        agent.restore_state(agent.save_state(game.chat), game.chat);
        agent.resolve_request_limit(group, RequestLimitAction::finish_response);
        agent.respond(game.chat, group);
        require(tools.changes == 2 && tools.snapshots == 1, "compaction must preserve active turn state");
    } else if (mode == "sequence" || mode == "compact") {
        agent.respond(game.chat, group, "Opening turn instruction");
        require(tools.changes == 1 && tools.snapshots == 1,
                "tool continuation must reuse the original progress snapshot");
        game.chat.send_message("player", group, "Second turn");
        agent.respond(game.chat, group);
        agent.respond(game.chat, group, "Save turn instruction: summarize confirmed facts");
        const auto saved = agent.save_state(game.chat);
        const auto& history = saved["sessions"][0]["history"];
        require(std::any_of(history.begin(), history.end(), [](const Json& message) {
            return message.value("context_key", "") == "turn" &&
                message["content"].get<std::string>().find("Save turn instruction") != std::string::npos;
        }), "save instruction must remain in durable history");
        agent.restore_state(saved, game.chat);
        game.chat.send_message("player", group, "Continue after restore");
        agent.respond(game.chat, group);
        game.add_participant("player", {"guest", "New member"}, GameRole::pl);
        game.chat.send_message("guest", group, "Joined turn");
        agent.respond(game.chat, group);
        require(tools.snapshots == 5, "each new turn must take exactly one snapshot");
    } else {
        pause(agent, game.chat, group);
        require(tools.changes == 1 && tools.snapshots == 1, "completed effect/snapshot count");
        const auto saved = agent.save_state(game.chat);
        agent.restore_state(saved, game.chat);
        if (mode == "interrupt") {
            require(agent.interrupt(game.chat, group), "paused turn must be interruptible");
            agent.restore_state(agent.save_state(game.chat), game.chat);
            game.chat.send_message("player", group, "Continue after interrupt");
            agent.respond(game.chat, group);
        } else {
            agent.resolve_request_limit(group, RequestLimitAction::finish_response);
            if (mode == "reject") {
                bool rejected = false;
                try { agent.respond(game.chat, group); }
                catch (const std::exception& error) {
                    rejected = std::string(error.what()).find("模型仍请求工具") != std::string::npos;
                }
                require(rejected && tools.changes == 1, "disabled tool must be rejected without effects");
                require(agent.interrupt(game.chat, group), "failed final request can be interrupted");
            } else {
                agent.respond(game.chat, group);
                game.chat.send_message("player", group, "Next turn after finish");
                agent.respond(game.chat, group);
                require(tools.changes == 1 && tools.snapshots == 2, "finish must not execute pending tools");
            }
        }
    }
    std::cout << "PASS cache " << backend << " " << mode << "\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << "\n";
    return 1;
}
