#include "coctrpg/game.h"
#include "coctrpg/model_client.h"
#include "ai/chat_completion_stream.h"
#include "ai/sentence_buffer.h"

#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace coctrpg;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

template<class F> void until(F check) {
    const auto deadline = Clock::now() + std::chrono::seconds(8);
    while (!check()) {
        require(Clock::now() < deadline, "test timed out");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void unit() {
    ai::SentenceBuffer immediate;
    immediate.append("一句。下一句？");
    require(immediate.take() == "一句。", "first complete sentence must publish immediately");
    require(immediate.take() == "下一句？", "terminal sentence must not wait for HTTP end");
    ai::SentenceBuffer buffer;
    buffer.append("他说：“停。");
    require(buffer.take().empty(), "wait for closing quote");
    buffer.append("”数值是3.14。\n后续");
    require(buffer.take() == "他说：“停。”", "keep closing quote");
    require(buffer.take() == "数值是3.14。\n", "keep decimal");
    require(buffer.take().empty(), "incomplete sentence must wait");
    require(buffer.take(true) == "后续", "flush final tail");
    auto control = std::make_shared<ai::RequestControl>();
    auto delivery = std::async(std::launch::async, [&] { control->deliver("first"); });
    require(delivery.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout,
            "delivery must wait for consumer");
    require(control->take() == "first", "deliver original text");
    delivery.get();
    auto cancelled = std::async(std::launch::async, [&] { control->deliver("second"); });
    control->cancel();
    require(cancelled.wait_for(std::chrono::seconds(1)) == std::future_status::ready,
            "cancellation must unblock delivery");
    cancelled.get();
    std::string text;
    ai::ChatCompletionStream stream([&](const Json& event) {
        text += event.value("text_delta", std::string{});
    });
    const auto wire = std::string{"data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"一句。\"}}]}\n\n"}
        + "data: {\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
        + "data: [DONE]\n\n";
    for (const auto c : wire) stream.append(&c, 1);
    require(text == "一句。", "split UTF-8 wire must deliver exact text");
    require(stream.finish()["choices"][0]["message"]["content"] == text, "stream assembly");
    std::cout << "PASS sentence boundaries, split SSE, backpressure, cancellation\n";
}

struct Tools : FunctionTools {
    int first = 0;
    int second = 0;
    bool waiting = false;
    bool fail_once = false;
    std::vector<ToolDefinition> definitions() const override {
        return {{"first", "first effect", "{}", true}, {"second", "second effect", "{}"}};
    }
    std::optional<std::string> execute(const ToolContext&, const ToolCall& call) override {
        if (waiting) return std::nullopt;
        if (fail_once) { fail_once = false; return R"({"ok":false,"error":"retry write"})"; }
        if (call.name == "first") ++first;
        else if (call.name == "second") ++second;
        else throw std::runtime_error("unexpected tool");
        return R"({"ok":true})";
    }
};

std::vector<std::string> visible(const Game& game, GroupId group) {
    std::vector<std::string> text;
    for (const auto& message : game.chat.messages("player", group))
        if (message.sender_id == "kp") text.push_back(message.text);
    return text;
}

int main(int argc, char** argv) try {
    if (argc == 1) { unit(); return 0; }
    require(argc == 4, "usage: interrupt_test URL MODE LOG_ROOT");
    const std::string mode = argv[2];
    auto records = std::make_shared<Recorder>(argv[3]);
    GameConfig game_config;
    game_config.records = records;
    game_config.kp.type = ParticipantType::ai;
    AgentConfig config;
    config.system_prompt = "Use tools before reporting results. Write short sentences.";
    config.model.base_url = argv[1];
    config.model.name = mode;
    config.model.timeout_seconds = 8;
    if (mode == "responses") {
        config.model.backend = ModelBackend::openai_responses;
        config.model.api_key = "test-only";
    } else if (mode == "openai") {
        config.model.backend = ModelBackend::openai;
        config.model.api_key = "test-only";
    }
    if (mode == "paused" || mode == "pause_resume" || mode == "legacy_resume")
        config.max_tool_calls = 1;
    game_config.kp_agent = config;
    game_config.response_schedule.quiet_ms = 0;
    game_config.response_schedule.max_wait_ms = 100;
    Game game(std::move(game_config));
    const auto group = game.main_group_id();
    game.chat.send_message("player", group, "开始");

    if (mode == "scheduler" || mode == "explicit" || mode == "other_group") {
        until([&] { game.responses.poll(); return !visible(game, group).empty(); });
        require(visible(game, group) == std::vector<std::string>{"第一句。"}, "one live sentence");
        if (mode == "other_group") {
            const auto other = game.chat.create_group("player", "private", {"player"});
            game.chat.send_message("player", other, "别的群消息");
            game.responses.poll();
            require(game.responses.has_unfinished("kp", group), "other group must not interrupt");
            game.add_participant("player", {"outsider", "Outsider"}, GameRole::pl);
            game.chat.remove_member("player", group, "outsider");
            bool denied = false;
            try { game.responses.interrupt("outsider", "kp", group); }
            catch (const std::exception&) { denied = true; }
            require(denied, "outsider must not interrupt");
            require(game.responses.interrupt("player", "kp", group), "member can interrupt");
        } else if (mode == "explicit") {
            require(game.responses.interrupt("player", "kp", group), "explicit interruption");
            const auto state = game.save_state("player");
            game.restore_state(state);
            for (int i = 0; i < 160; ++i) {
                game.responses.poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            require(visible(game, group).size() == 1 && !game.responses.has_work(),
                    "explicit stop must wait, including after restore");
        }
        game.chat.send_message("player", group, "我打断并改变行动");
        until([&] {
            const auto events = game.responses.poll();
            for (const auto& event : events) require(event.error.empty(), event.error);
            return !game.responses.has_work() && visible(game, group).size() == 2;
        });
        require(visible(game, group) == std::vector<std::string>{"第一句。", "收到新行动。"},
                "ordinary input must replace unpublished continuation");
    } else {
        Tools tools;
        tools.waiting = mode == "waiting";
        tools.fail_once = mode == "batch_failure";
        ai::Agent agent("kp", config, &tools, records);
        if (mode == "pause_resume" || mode == "legacy_resume") {
            until([&] {
                try { agent.step(game.chat, group); }
                catch (const std::exception&) { require(agent.request_limit_reached(group), "pause type"); }
                return agent.request_limit_reached(group);
            });
            auto saved = agent.save_state(game.chat);
            if (mode == "legacy_resume") {
                auto& paused = saved["sessions"][0]["paused_turn"];
                for (const auto* field : {"visible", "published_ids", "legacy", "sentences",
                     "request_text", "request_published", "publication_index"}) paused.erase(field);
                paused["result"]["text"] = "第一句。";
                for (auto& message : paused["protocol"])
                    if (message["role"] == "assistant") {
                        message["content"] = "第一句。";
                        break;
                    }
            }
            agent.restore_state(saved, game.chat);
            agent.resolve_request_limit(group, RequestLimitAction::continue_response);
            agent.respond(game.chat, group);
            require(visible(game, group) == std::vector<std::string>{"第一句。", "第二句。"},
                    "paused continuation must not lose or repeat narration");
            require(tools.first == 1 && tools.second == 1, "resume pending tool exactly once");
        } else if (mode == "empty") {
            const auto reply = agent.respond(game.chat, group);
            require(reply.text.empty() && visible(game, group).empty() && reply.wait.has_value(),
                    "intentional empty finish must keep waiting");
        } else if (mode == "normal" || mode == "nonstream" || mode == "batch" ||
                   mode == "intermediate" || mode == "invalid_batch" ||
                   mode == "batch_failure" || mode == "truncated") {
            const auto reply = agent.respond(game.chat, group);
            require(visible(game, group) == std::vector<std::string>{"第一句。", "第二句。"},
                    "complete reply must publish each sentence exactly once");
            require(reply.text == "第一句。\n第二句。", "reply aggregate matches chat");
            if (mode == "batch" || mode == "intermediate" || mode == "batch_failure")
                require(tools.first == 1, "successful write executes once");
            if (mode == "invalid_batch")
                require(tools.first == 0 && tools.second == 0, "invalid batch cannot execute tools");
        } else {
            if (mode == "tool") {
                until([&] { agent.step(game.chat, group); return tools.first == 1; });
                require(tools.second == 0, "one tool per scheduler step");
            } else if (mode == "waiting") {
                until([&] { agent.step(game.chat, group); return agent.waiting_for_tool(group); });
            } else if (mode == "paused") {
                until([&] {
                    try { agent.step(game.chat, group); }
                    catch (const std::exception&) { require(agent.request_limit_reached(group), "pause type"); }
                    return agent.request_limit_reached(group);
                });
                require(tools.first == 1, "previous completed tool must remain");
                const auto saved = agent.save_state(game.chat);
                agent.restore_state(saved, game.chat);
            } else if (mode == "late") {
                agent.step(game.chat, group);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            } else if (mode == "failure") {
                until([&] { agent.step(game.chat, group); return !visible(game, group).empty(); });
                until([&] {
                    try { agent.step(game.chat, group); return false; }
                    catch (const std::exception&) { return true; }
                });
            } else {
                until([&] { agent.step(game.chat, group); return !visible(game, group).empty(); });
                require(visible(game, group) == std::vector<std::string>{"第一句。"}, "publish before HTTP ends");
            }
            game.chat.send_message("player", group, "我打断并改变行动");
            const auto before = Clock::now();
            require(agent.interrupt(game.chat, group), "interruption must retain active session");
            require(Clock::now() - before < std::chrono::milliseconds(100), "nonblocking interruption");
            const auto state = agent.save_state(game.chat);
            for (const auto& session : state.at("sessions")) {
                const auto history = session.at("history").get<std::vector<ai::Message>>();
                ai::validate_messages(history);
                for (const auto& message : history)
                    if (message.role == "assistant")
                        require(message.content.find("第二句") == std::string::npos,
                                "unpublished narration must be absent from context");
            }
            agent.restore_state(state, game.chat);
            tools.waiting = false;
            const auto reply = agent.respond(game.chat, group);
            require(reply.text == "收到新行动。", "resume from latest user input");
            require(tools.second == 0, "unexecuted tool must stay unexecuted");
            if (mode == "tool" || mode == "paused") require(tools.first == 1, "keep completed tool");
            if (mode == "late") require(visible(game, group).size() == 1, "late reply must not leak");
        }
    }
    until([] { return ai::pending_requests() == 0; });
    require(records->healthy(), "logs must remain writable");
    if (mode == "stream") {
        const auto statistics = record_statistics(records->directory());
        require(statistics.find("失败 0，打断 1") != std::string::npos,
                "interruption must be counted separately from network failure");
    }
    std::cout << "PASS " << mode << " " << records->directory() << "\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << "\n";
    return 1;
}
