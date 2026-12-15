#include "ai/agent/native/native_turn.h"

#include <iostream>
#include <stdexcept>

using namespace coctrpg;
using Json = nlohmann::json;
using ai::native::Turn;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct ChatFixture {
    struct Permissions : ChatAuthorization {
        bool allows(const std::string&, ChatOperation, GroupId) const override { return true; }
    } permissions;
    Chat chat{permissions};
    ai::AgentHost host{chat, "kp"};
    GroupId group;
    ChatFixture() {
        chat.add_participant({"kp", "KP", ParticipantType::ai});
        group = chat.create_group("kp", "main", {"kp"});
    }
};

// 固定使用拆分前的暂停存档字段；不能由新编码器生成兼容性输入。
Json paused_state() {
    const std::vector<ai::Message> protocol{
        {"assistant", "先前正文。"}, {"user", "继续"},
        {"assistant", "已确认。未发布尾句", {{"call-1", "advance", "{}"}}, {},
         "private reasoning", Json::array({{{"type", "reasoning"}, {"encrypted_content", "opaque"}}})},
        {"tool", R"({"ok":true})", {}, "call-1"}};
    return {{"anchor", 1}, {"extra_prompt", ""}, {"protocol", protocol},
        {"published_ids", {2, 3}}, {"visible", {{0, "先前正文。"}, {2, "已确认。"}}},
        {"legacy", {{2, "未发布尾句"}}}, {"sentences", ""},
        {"request_text", "已确认。未发布尾句"}, {"request_published", "已确认。"},
        {"publication_index", 2}, {"context_snapshot", "原回合快照"},
        {"calls", {{{"id", "call-1"}, {"name", "advance"}, {"arguments", "{}"}}}},
        {"next_call", 1}, {"requests", 1}, {"output_tokens", 128},
        {"truncated_retries", 0}, {"tool_count", 1}, {"has_usage", true},
        {"compact_attempts", 1}, {"compact_done", true},
        {"compact_min_count", 0}, {"compact_error", ""}, {"final_response", false},
        {"thinking", {{"reasoning_effort", "high"}, {"thinking_budget", 100},
                      {"used_tokens", 10}, {"estimated", false},
                      {"reserved_tokens", 0}, {"remaining_tokens", 90}}},
        {"result", {{"text", "先前正文。\n已确认。"}, {"elapsed_ms", 12},
                    {"prompt_tokens", 100}, {"completion_tokens", 20}, {"reasoning_tokens", 10},
                    {"tool_results", {{{"call", {{"id", "call-1"}, {"name", "advance"},
                                                 {"arguments", "{}"}}},
                                       {"result", R"({"ok":true})"}}}}}}};
}

void paused_compaction() {
    const auto saved = paused_state();
    Turn turn;
    turn.restore_state(saved, {});
    require(turn.save_state() == saved, "paused state JSON shape must remain unchanged");
    require(!turn.tools_active && !turn.pending.valid() && !turn.compaction.pending.valid(),
            "restoring a candidate must not acquire tools or start requests");
    turn.erase_protocol_prefix(2);
    const auto compacted = turn.save_state();
    require(compacted.at("visible") == Json::array({Json::array({0, "已确认。"})}) &&
            compacted.at("legacy") == Json::array({Json::array({0, "未发布尾句"})}) &&
            compacted.at("publication_index") == 0,
            "compaction must rebase visible text, legacy tail and current publication together");

    Turn resumed;
    resumed.restore_state(compacted, {});
    const auto discarded = resumed.publication.interrupt(resumed.protocol);
    require(discarded == "未发布尾句" && resumed.protocol[0].content == "已确认。",
            "interrupt after compacted restore must retain only published narration");
    require(resumed.protocol[0].reasoning.empty() && resumed.protocol[0].response_items.empty(),
            "discarded narration must not retain model reasoning or response items");
    require(resumed.protocol[1].tool_call_id == "call-1" && resumed.result.tool_results.size() == 1,
            "interrupt must retain completed tool protocol and results");
    ai::validate_messages(resumed.protocol);

    ChatFixture chat;
    Turn replay;
    replay.restore_state(compacted, {});
    require(replay.publication.publish(chat.host, chat.group, {}, replay.result, true),
            "compacted legacy narration must still be publishable");
    require(!replay.publication.publish(chat.host, chat.group, {}, replay.result, true),
            "restored narration must publish exactly once");
    const auto messages = chat.host.messages(chat.group);
    require(messages.size() == 1 && messages[0].text == "未发布尾句",
            "restore must not replay already published narration");
    require(replay.publication.interrupt(replay.protocol).empty() &&
            replay.protocol[0].content == "已确认。未发布尾句",
            "published legacy tail must survive a subsequent interrupt");

    Turn removed;
    removed.restore_state(saved, {});
    removed.erase_protocol_prefix(removed.protocol.size());
    const auto empty = removed.save_state();
    require(empty.at("visible").empty() && empty.at("legacy").empty() &&
            empty.at("publication_index").is_null(),
            "removing the entire prefix must clear all protocol positions");
}

void failed_stream() {
    ChatFixture chat;
    Turn turn;
    turn.publication.begin_request();
    turn.publication.append_delta("已经公开。尚未公开");
    require(turn.publication.publish(chat.host, chat.group, {}, turn.result, false),
            "complete streamed sentence must publish");
    turn.publication.failed_request(turn.protocol, {}, "network_or_protocol_failure");
    require(turn.protocol.size() == 1 && turn.protocol[0].content == "已经公开。" &&
            turn.publication.pending_text().empty(),
            "failed stream must preserve published protocol and discard unfinished text");
    require(turn.publication.interrupt(turn.protocol).empty() && chat.host.messages(chat.group).size() == 1,
            "interrupt after network failure must not duplicate published text");
}

int main() try {
    paused_compaction();
    failed_stream();
    std::cout << "PASS paused JSON compatibility, compaction restore, publication and interrupt\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
