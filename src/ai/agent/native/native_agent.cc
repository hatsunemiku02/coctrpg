#include "ai/agent/native/native_agent.h"

#include "coctrpg/model_client.h"
#include "ai/agent/native/input_budget.h"
#include "ai/agent/native/sentence_buffer.h"
#include "state.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <future>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace coctrpg::ai {
namespace {

using Json = nlohmann::json;
std::atomic<std::uint64_t> next_activity{0};

Message chat_message(const AgentHost& chat, const std::string& self,
                     const ChatMessage& message) {
    if (message.sender_id == self) {
        return {"assistant", message.text};
    }
    const auto& sender = chat.participant(message.sender_id);
    const std::string label = sender.type == ParticipantType::robot
                                  ? "程序机器人 " : "参与者 ";
    return {"user", "[" + label + sender.id + " / " + sender.name + "]\n" + message.text};
}

ToolDefinition finish_definition() {
    return {"finish_response",
            "结束本轮并决定下一次等待条件。可以单独调用；若只剩收尾性的进度写入，"
            "请把正文、允许收尾的进度工具和 finish_response 一起提交，并把 finish_response 放在最后。"
            "程序确认同批写入成功后发布剩余正文并结束。不能与检定、掷骰、检索或其他需要解读结果的工具同批。"
            "公开回复写在 assistant 正文中，完整短句逐句即时发布，无需重复。"
            "已发布正文不可撤回，只能依据已确认的事实；尚未执行工具的结果须先调用工具再叙述。"
            "工具参数只控制等待，不承载回复。本轮没有正文表示不公开发言；"
            "wait_for 是当前群真人参与者 ID。"
            "收齐这些人的新发言并安静后再次回应；有新消息时等待上限也会触发。",
            R"({"type":"object","properties":{"wait_for":{"type":"array","items":{"type":"string"}},"quiet_ms":{"type":"integer","minimum":0,"maximum":60000},"max_wait_ms":{"type":"integer","minimum":1,"maximum":600000}},"required":["wait_for","quiet_ms","max_wait_ms"],"additionalProperties":false})"};
}

WaitCondition finish_result(
    const ToolCall& call, const AgentHost& chat, const ChatGroup& group) {
    const auto data = Json::parse(call.arguments, nullptr, false);
    if (!data.is_object() || data.size() != 3 ||
        !data.contains("wait_for") || !data["wait_for"].is_array() ||
        !data.contains("quiet_ms") || !data["quiet_ms"].is_number_integer() ||
        !data.contains("max_wait_ms") || !data["max_wait_ms"].is_number_integer() ||
        data["quiet_ms"] < 0 || data["quiet_ms"] > 60000 ||
        data["max_wait_ms"] < 1 || data["max_wait_ms"] > 600000 ||
        data["max_wait_ms"] < data["quiet_ms"]) {
        throw std::runtime_error("finish_response 参数无效：须提供真人等待名单和合法等待时间。");
    }
    WaitCondition wait;
    wait.quiet_ms = data["quiet_ms"].get<int>();
    wait.max_wait_ms = data["max_wait_ms"].get<int>();
    std::set<std::string> ids;
    for (const auto& id : data["wait_for"]) {
        if (!id.is_string()) {
            throw std::runtime_error("finish_response 等待名单必须是参与者 ID 字符串。");
        }
        const auto value = id.get<std::string>();
        if (std::find(group.members.begin(), group.members.end(), value) ==
                group.members.end() ||
            chat.participant(value).type != ParticipantType::human ||
            !ids.insert(value).second) {
            throw std::runtime_error("finish_response 只能等待当前群真人，且 ID 不能重复。");
        }
        wait.participants.push_back(value);
    }
    return wait;
}

bool is_finish_call(const ToolCall& call) { return call.name == "finish_response"; }

bool successful_tool_message(const Message& message) {
    const auto result = Json::parse(message.content, nullptr, false);
    return message.role == "tool" && result.is_object() && result.value("ok", Json{}) == true;
}

void record_finish(const Records& records, const ToolCall& call, const Json& result) {
    record(records, "tool_requested",
           {{"id", call.id}, {"name", call.name}, {"arguments", call.arguments}});
    record(records, "tool_result",
           {{"id", call.id}, {"name", call.name}, {"arguments", call.arguments},
            {"ok", result.at("ok")}, {"deduplicated", false}, {"result", result}});
}

void add_tokens(std::optional<std::uint64_t>& total,
                const std::optional<std::uint64_t>& value) {
    if (total && value) {
        *total += *value;
    } else {
        total.reset();
    }
}

// 动态资料作为历史事件追加。只有最新同类资料不同或被压缩移除时才补入，
// 不能每轮把它挪到固定提示词前面，也不能在收尾时从模型历史中删掉。
void append_context(std::vector<Message>& messages, const std::vector<Message>& context) {
    for (const auto& current : context) {
        const auto previous = std::find_if(messages.rbegin(), messages.rend(),
            [&](const Message& message) { return message.context_key == current.context_key; });
        if (previous == messages.rend() || previous->content != current.content)
            messages.push_back(current);
    }
}

// packaged_task 的 future 可以立即销毁；取消不等待网络线程。
std::future<ModelReply> send(std::shared_ptr<ModelClient> client,
                            std::vector<Message> messages,
                            std::vector<ToolDefinition> definitions, int output, Json context,
                            std::shared_ptr<RequestControl> control, bool allow_tools) {
    auto ticket = std::make_shared<AgentActivity>();
    std::packaged_task<ModelReply()> task(
        [ticket = std::move(ticket), client = std::move(client), messages = std::move(messages),
         definitions = std::move(definitions), output, context = std::move(context),
         control = std::move(control), allow_tools] {
            return client->complete(messages, definitions, output, context, control, allow_tools);
        });
    auto result = task.get_future();
    std::thread(std::move(task)).detach();
    return result;
}

std::future<CompactionReply> compact(
    std::shared_ptr<ModelClient> client, std::vector<Message> messages,
    std::string fixed_context, std::string instructions,
    std::vector<ToolDefinition> tools, int output, Json context,
    std::shared_ptr<RequestControl> control) {
    auto ticket = std::make_shared<AgentActivity>();
    std::packaged_task<CompactionReply()> task(
        [ticket = std::move(ticket), client = std::move(client),
         messages = std::move(messages), fixed_context = std::move(fixed_context),
         instructions = std::move(instructions),
         tools = std::move(tools), output,
         context = std::move(context), control = std::move(control)] {
            return client->compact(messages, fixed_context, instructions, tools, output, context, control);
        });
    auto result = task.get_future();
    std::thread(std::move(task)).detach();
    return result;
}

Json configuration(const AgentConfig& config) {
    const auto& model = config.model;
    return {{"model", {{"base_url", model.base_url}, {"name", model.name},
                      {"backend", model.backend}, {"timeout_seconds", model.timeout_seconds},
                      {"reasoning_effort", model.reasoning_effort}, {"pricing", model.pricing},
                      {"thinking_budget", model.thinking_budget ? Json(*model.thinking_budget)
                                                                : Json{}}}},
            {"system_prompt", config.system_prompt}, {"context", config.context},
            {"compaction_prompt", config.compaction_prompt},
            {"max_requests", config.max_requests}, {"max_tool_calls", config.max_tool_calls},
            {"context_window_tokens", config.context_window_tokens},
            {"max_output_tokens", config.max_output_tokens},
            {"summary_tokens", config.summary_tokens}, {"recent_messages", config.recent_messages}};
}

AgentConfig configuration(const Json& value) {
    AgentConfig config;
    const auto& model = value.at("model");
    config.model.base_url = model.at("base_url").get<std::string>();
    config.model.name = model.at("name").get<std::string>();
    config.model.backend = model.at("backend").get<ModelBackend>();
    config.model.timeout_seconds = model.at("timeout_seconds").get<int>();
    config.model.reasoning_effort = model.value("reasoning_effort", std::string{"high"});
    if (config.model.reasoning_effort.empty()) config.model.reasoning_effort = "high";
    if (model.contains("thinking_budget") && !model.at("thinking_budget").is_null()) {
        state::require(model.at("thinking_budget").is_number_integer());
        config.model.thinking_budget = model.at("thinking_budget").get<int>();
    }
    config.model.pricing = model.at("pricing");
    config.system_prompt = value.at("system_prompt").get<std::string>();
    config.context = value.at("context").get<std::string>();
    config.compaction_prompt = value.value("compaction_prompt", std::string{});
    config.max_requests = value.at("max_requests").get<int>();
    config.max_tool_calls = value.at("max_tool_calls").get<int>();
    config.context_window_tokens = value.at("context_window_tokens").get<int>();
    config.max_output_tokens = value.at("max_output_tokens").get<int>();
    config.summary_tokens = value.at("summary_tokens").get<int>();
    config.recent_messages = value.at("recent_messages").get<int>();
    return config;
}

void runtime_config(AgentConfig& saved, const AgentConfig& current) {
    const auto effort = saved.model.reasoning_effort;
    const auto thinking_budget = saved.model.thinking_budget;
    saved.model = current.model;
    saved.model.reasoning_effort = effort;
    saved.model.thinking_budget = thinking_budget;
    saved.context_window_tokens = current.context_window_tokens;
    saved.max_output_tokens = current.max_output_tokens;
    saved.summary_tokens = current.summary_tokens;
    saved.recent_messages = current.recent_messages;
    saved.max_requests = current.max_requests;
    saved.max_tool_calls = current.max_tool_calls;
    saved.compaction_prompt = current.compaction_prompt;
}

void validate_config(const std::string& participant_id, const AgentConfig& config) {
    if (config.model.thinking_budget &&
        (*config.model.thinking_budget < -1 || *config.model.thinking_budget == 0))
        throw std::invalid_argument("回合思考上限须为正整数或 -1（不设上限）。");
    if (participant_id.find_first_not_of(" \t\r\n") == std::string::npos ||
        config.system_prompt.find_first_not_of(" \t\r\n") == std::string::npos)
        throw std::invalid_argument("AI 参与者 ID 和提示词不能为空。");
    if (config.max_requests < 1 || config.max_requests > 32 ||
        config.max_tool_calls < 1 || config.max_tool_calls > 64)
        throw std::invalid_argument("AI 每轮请求上限须为 1～32，工具调用上限须为 1～64。");
    if (config.context_window_tokens < 1024 || config.context_window_tokens > 2000000 ||
        config.max_output_tokens < 1 || config.summary_tokens < 1 ||
        config.max_output_tokens >= config.context_window_tokens ||
        config.summary_tokens >= config.context_window_tokens ||
        config.recent_messages < 1 || config.recent_messages > 10000)
        throw std::invalid_argument("AI 上下文预算、输出预留或历史保留数量无效。");
}

}  // namespace

struct NativeAgent::Turn {
    const std::uint64_t activity_id = ++next_activity;
    std::uint64_t anchor = 0;
    std::string extra_prompt;
    std::optional<std::string> context_snapshot;
    // 未执行完的工具组不能压缩；已完成的组可以和历史一起交给模型压缩。
    std::vector<Message> protocol;
    std::vector<ToolCall> calls;
    std::size_t next_call = 0;
    int requests = 0;
    int output_tokens = 0;
    int truncated_retries = 0;
    int tool_count = 0;
    bool has_usage = false;
    bool finished = false;
    bool waiting_for_tool = false;
    // 新恢复的会话尚未持有外部待处理工具；失败读档不能撤销原实例的审批。
    bool tools_active = false;
    bool request_limit_reached = false;
    bool final_response = false;
    std::future<ModelReply> pending;
    std::shared_ptr<RequestControl> control;
    SentenceBuffer sentences;
    std::vector<std::pair<std::size_t, SentenceBuffer>> legacy;
    std::string request_text;
    std::string request_published;
    std::map<std::size_t, std::string> visible;
    std::optional<std::size_t> publication_index;
    std::set<std::uint64_t> published_ids;
    std::chrono::steady_clock::time_point next_sentence{};
    ~Turn() { if (control) control->cancel(); }
    std::future<CompactionReply> compacting;
    std::size_t compact_count = 0;
    int compact_attempts = 0;
    bool compact_done = false;
    std::string compact_error;
    // 仅失败时补一次，并优先扩大旧完整历史范围。
    std::size_t compact_min_count = 0;
    ModelReply result;
    // 新回合取一次设置；工具续接、失败重试与 /continue 均沿用。
    std::string reasoning_effort = "high";
    std::optional<int> thinking_budget;
    std::uint64_t thinking_used = 0;
    bool thinking_estimated = false;
    std::optional<int> pending_thinking;

    void capture_thinking(const ModelConfig& model) {
        reasoning_effort = model.reasoning_effort.empty() ? "high" : model.reasoning_effort;
        thinking_budget = model.thinking_budget;
    }

    bool thinking_enabled() const {
        return reasoning_effort != "off" && reasoning_effort != "none";
    }

    std::optional<int> thinking_remaining() const {
        if (!thinking_enabled()) return 0;
        if (!thinking_budget || *thinking_budget < 0) return std::nullopt;
        return static_cast<int>(*thinking_budget -
            std::min<std::uint64_t>(*thinking_budget, thinking_used));
    }

    Json thinking_state() const {
        const auto remaining = thinking_remaining();
        return {{"reasoning_effort", reasoning_effort},
                {"thinking_budget", thinking_budget ? Json(*thinking_budget) : Json{}},
                {"used_tokens", thinking_used}, {"estimated", thinking_estimated},
                {"reserved_tokens", pending_thinking ? *pending_thinking : 0},
                {"remaining_tokens", remaining ? Json(*remaining) : Json{}}};
    }

    void reserve_thinking() {
        // 网络失败或用量缺失也不能凭空补回预算；已知用量再退回未使用部分。
        pending_thinking = thinking_remaining();
        if (pending_thinking) thinking_used += *pending_thinking;
    }

    Json settle_thinking(const ModelReply* reply) {
        const auto tokens = reply ? (reply->reasoning_tokens ? reply->reasoning_tokens
                                                           : reply->completion_tokens)
                                  : std::optional<std::uint64_t>{};
        const auto source = !thinking_enabled() ? "disabled" :
            reply && reply->reasoning_tokens ? "reasoning_tokens" :
            tokens ? "completion_tokens_upper_bound" : "usage_unknown";
        if (thinking_enabled()) {
            if (pending_thinking) {
                const auto charged = tokens ? std::min<std::uint64_t>(*pending_thinking, *tokens)
                                            : static_cast<std::uint64_t>(*pending_thinking);
                thinking_used -= *pending_thinking - charged;
            } else if (tokens) {
                thinking_used += *tokens;
            }
            if (!reply || !reply->reasoning_tokens) thinking_estimated = true;
        }
        pending_thinking.reset();
        auto status = thinking_state();
        status["usage_source"] = source;
        status["reported_tokens"] = tokens ? Json(*tokens) : Json{};
        return status;
    }

    void append_text(const std::string& text) {
        if (text.empty()) return;
        // 流式部分已经发布；非流式后端和旧暂停存档仍逐句补发。
        if (text.compare(0, request_text.size(), request_text) != 0)
            throw std::runtime_error("模型流式正文与最终回复不一致，已发布内容保留。");
        sentences.append(text.substr(request_text.size()));
        request_text = text;
    }

    void failed_request(const Records& records, const std::string& reason) {
        record(records, "response_discarded", {{"text", sentences.pending()}, {"reason", reason}});
        sentences = SentenceBuffer{};
        if (!publication_index && !request_published.empty()) {
            protocol.push_back({"assistant", request_published});
            publication_index = protocol.size() - 1;
            visible[*publication_index] = request_published;
        }
    }

    bool publish(const AgentHost& chat, const std::string& self, GroupId group,
                 const Records& records, bool final) {
        auto& buffer = legacy.empty() ? sentences : legacy.front().second;
        auto available = buffer;
        final = final || !legacy.empty();
        if (available.take(final).empty()) return false;
        const auto now = std::chrono::steady_clock::now();
        if (now < next_sentence) return true;
        const auto sentence = buffer.take(final);
        if (legacy.empty()) {
            request_published += sentence;
            if (publication_index) visible[*publication_index] = request_published;
        } else {
            visible[legacy.front().first] += sentence;
            if (buffer.pending().empty()) legacy.erase(legacy.begin());
        }
        const auto first = sentence.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return true;
        const auto last = sentence.find_last_not_of(" \t\r\n");
        const auto text = sentence.substr(first, last - first + 1);
        const auto message = chat.send_message(group, text);
        published_ids.insert(message.id);
        if (!result.text.empty()) result.text += '\n';
        result.text += text;
        record(records, "response_sentence", {{"message_id", message.id}, {"text", text},
            {"sentence", published_ids.size()}});
        next_sentence = now + std::chrono::milliseconds(650);
        return true;
    }

    void account(const ModelReply& reply) {
        result.elapsed += reply.elapsed;
        if (!has_usage) {
            result.prompt_tokens = reply.prompt_tokens;
            result.completion_tokens = reply.completion_tokens;
            result.reasoning_tokens = reply.reasoning_tokens;
            has_usage = true;
        } else {
            add_tokens(result.prompt_tokens, reply.prompt_tokens);
            add_tokens(result.completion_tokens, reply.completion_tokens);
            add_tokens(result.reasoning_tokens, reply.reasoning_tokens);
        }
    }

    void erase_protocol_prefix(std::size_t count) {
        protocol.erase(protocol.begin(), protocol.begin() + count);
        std::map<std::size_t, std::string> retained;
        for (auto& item : visible)
            if (item.first >= count) retained.emplace(item.first - count, std::move(item.second));
        visible.swap(retained);
        legacy.erase(std::remove_if(legacy.begin(), legacy.end(),
            [&](const auto& item) { return item.first < count; }), legacy.end());
        for (auto& item : legacy) item.first -= count;
        if (publication_index) {
            if (*publication_index < count) publication_index.reset();
            else *publication_index -= count;
        }
    }

    Json save_state() const {
        state::require(request_limit_reached && !pending.valid() && !compacting.valid() &&
                       !finished && !waiting_for_tool,
                       "AI 正在执行，请等待暂停后再保存完整存档。");
        Json results = Json::array();
        for (const auto& item : result.tool_results)
            results.push_back({{"call", {{"id", item.call.id}, {"name", item.call.name},
                                        {"arguments", item.call.arguments}}},
                               {"result", item.result}});
        Json saved_calls = Json::array();
        for (const auto& call : calls)
            saved_calls.push_back({{"id", call.id}, {"name", call.name},
                                   {"arguments", call.arguments}});
        Json published = Json::array();
        for (const auto& item : visible) published.push_back({item.first, item.second});
        Json unpublished = Json::array();
        for (const auto& item : legacy) unpublished.push_back({item.first, item.second.pending()});
        return {{"anchor", anchor}, {"extra_prompt", extra_prompt}, {"protocol", protocol},
                {"published_ids", published_ids}, {"visible", published},
                {"legacy", unpublished},
                {"sentences", sentences.pending()}, {"request_text", request_text},
                {"request_published", request_published},
                {"publication_index", publication_index ? Json(*publication_index) : Json{}},
                {"context_snapshot", context_snapshot ? Json(*context_snapshot) : Json{}},
                {"calls", saved_calls}, {"next_call", next_call}, {"requests", requests},
                {"output_tokens", output_tokens}, {"truncated_retries", truncated_retries},
                {"tool_count", tool_count}, {"has_usage", has_usage},
                {"compact_attempts", compact_attempts}, {"compact_done", compact_done},
                {"compact_min_count", compact_min_count}, {"compact_error", compact_error},
                {"final_response", final_response},
                {"thinking", thinking_state()},
                {"result", {{"text", result.text}, {"elapsed_ms", result.elapsed.count()},
                            {"prompt_tokens", result.prompt_tokens ? Json(*result.prompt_tokens) : Json{}},
                            {"completion_tokens", result.completion_tokens ? Json(*result.completion_tokens) : Json{}},
                            {"reasoning_tokens", result.reasoning_tokens ? Json(*result.reasoning_tokens) : Json{}},
                            {"tool_results", results}}}};
    }

    void restore_state(const Json& value, const std::vector<Message>& history) {
        anchor = state::integer(value.at("anchor"));
        extra_prompt = value.at("extra_prompt").get<std::string>();
        if (value.contains("context_snapshot") && !value.at("context_snapshot").is_null())
            context_snapshot = value.at("context_snapshot").get<std::string>();
        protocol = value.at("protocol").get<std::vector<Message>>();
        published_ids = value.value("published_ids", std::set<std::uint64_t>{});
        for (const auto& item : value.value("visible", Json::array()))
            visible.emplace(state::integer(item.at(0)), item.at(1).get<std::string>());
        for (const auto& item : value.value("legacy", Json::array())) {
            const auto index = state::integer(item.at(0));
            state::require(index < protocol.size() && protocol[index].role == "assistant");
            SentenceBuffer buffer;
            buffer.append(item.at(1).get<std::string>());
            legacy.emplace_back(index, std::move(buffer));
        }
        sentences.append(value.value("sentences", std::string{}));
        request_text = value.value("request_text", std::string{});
        request_published = value.value("request_published", std::string{});
        if (value.contains("publication_index") && !value.at("publication_index").is_null()) {
            publication_index = state::integer(value.at("publication_index"));
            state::require(*publication_index < protocol.size());
        }
        state::require(value.at("calls").is_array());
        for (const auto& call : value.at("calls"))
            calls.push_back({call.at("id").get<std::string>(), call.at("name").get<std::string>(),
                             call.at("arguments").get<std::string>()});
        next_call = state::integer(value.at("next_call"));
        const auto count = [&](const char* key, int maximum) {
            const auto number = state::integer(value.at(key));
            state::require(number <= static_cast<std::uint64_t>(maximum));
            return static_cast<int>(number);
        };
        requests = count("requests", 32);
        output_tokens = count("output_tokens", 2000000);
        truncated_retries = count("truncated_retries", 2);
        tool_count = count("tool_count", 64);
        state::require(next_call <= calls.size() && output_tokens > 0);
        has_usage = value.at("has_usage").get<bool>();
        compact_attempts = count("compact_attempts", 2);
        compact_done = value.at("compact_done").get<bool>();
        compact_min_count = state::integer(value.at("compact_min_count"));
        compact_error = value.at("compact_error").get<std::string>();
        final_response = value.at("final_response").get<bool>();
        const auto& saved_result = value.at("result");
        result.text = saved_result.at("text").get<std::string>();
        if (!value.contains("published_ids") && !result.text.empty()) {
            // 旧版暂停存档的正文尚未公开；继续后逐句发布，不能冒充已展示的事实。
            std::size_t position = 0;
            for (std::size_t i = 0; i < protocol.size(); ++i) {
                const auto& message = protocol[i];
                if (message.role != "assistant" || message.content.empty()) continue;
                const auto at = result.text.find(message.content, position);
                if (at == std::string::npos) continue;
                SentenceBuffer buffer;
                buffer.append(message.content);
                legacy.emplace_back(i, std::move(buffer));
                position = at + message.content.size();
            }
            state::require(!legacy.empty(), "旧暂停存档缺少正文对应的模型协议。");
            result.text.clear();
        }
        result.elapsed = std::chrono::milliseconds(state::integer(saved_result.at("elapsed_ms")));
        if (!saved_result.at("prompt_tokens").is_null())
            result.prompt_tokens = state::integer(saved_result.at("prompt_tokens"));
        if (!saved_result.at("completion_tokens").is_null())
            result.completion_tokens = state::integer(saved_result.at("completion_tokens"));
        if (saved_result.contains("reasoning_tokens") && !saved_result.at("reasoning_tokens").is_null())
            result.reasoning_tokens = state::integer(saved_result.at("reasoning_tokens"));
        if (value.contains("thinking")) {
            const auto& thinking = value.at("thinking");
            reasoning_effort = thinking.at("reasoning_effort").get<std::string>();
            thinking_budget.reset();
            if (!thinking.at("thinking_budget").is_null()) {
                const auto& limit = thinking.at("thinking_budget");
                state::require(limit.is_number_integer() && limit >= -1 && limit != 0 &&
                               limit <= std::numeric_limits<int>::max());
                thinking_budget = limit.get<int>();
            }
            thinking_used = state::integer(thinking.at("used_tokens"));
            thinking_estimated = thinking.at("estimated").get<bool>();
            state::require(!thinking_budget || *thinking_budget < 0 ||
                           thinking_used <= static_cast<std::uint64_t>(*thinking_budget));
        } else {
            // 旧暂停存档缺少回合计量；以已保存输出用量保守扣减，未知则保留整个额度。
            thinking_estimated = true;
            if (thinking_budget && *thinking_budget > 0)
                thinking_used = std::min<std::uint64_t>(*thinking_budget,
                    result.completion_tokens.value_or(*thinking_budget));
        }
        state::require(saved_result.at("tool_results").is_array());
        for (const auto& item : saved_result.at("tool_results")) {
            const auto& call = item.at("call");
            result.tool_results.push_back(
                {{call.at("id").get<std::string>(), call.at("name").get<std::string>(),
                  call.at("arguments").get<std::string>()}, item.at("result").get<std::string>()});
        }
        auto complete = history;
        complete.insert(complete.end(), protocol.begin(), protocol.end());
        if (next_call < calls.size()) {
            const auto last = std::find_if(protocol.rbegin(), protocol.rend(),
                [](const Message& message) { return message.role == "assistant"; });
            state::require(last != protocol.rend() && last->tool_calls.size() == calls.size(),
                           "暂停轮次缺少待执行工具协议。");
            for (std::size_t i = 0; i < calls.size(); ++i)
                state::require(last->tool_calls[i].id == calls[i].id &&
                               last->tool_calls[i].name == calls[i].name &&
                               last->tool_calls[i].arguments == calls[i].arguments,
                               "暂停轮次的待执行工具与模型协议不一致。");
            // 只为校验补齐占位结果，不保存、不执行，也不发给模型。
            for (std::size_t i = next_call; i < calls.size(); ++i)
                complete.push_back({"tool", "", {}, calls[i].id});
        }
        for (const auto& item : visible)
            state::require(item.first < protocol.size() &&
                protocol[item.first].role == "assistant" &&
                protocol[item.first].content.compare(0, item.second.size(), item.second) == 0,
                "已发布正文与暂停轮次的模型协议不一致。");
        if (!publication_index && !calls.empty()) {
            const auto last = std::find_if(protocol.rbegin(), protocol.rend(),
                [](const Message& message) { return message.role == "assistant"; });
            if (last != protocol.rend())
                publication_index = protocol.size() - 1 - std::distance(protocol.rbegin(), last);
        }
        validate_messages(complete);
        request_limit_reached = true;
    }
};

struct NativeAgent::Session {
    std::uint64_t history_version = 0;
    std::vector<Message> history;
    std::uint64_t cursor = 0;
    InputBudget budget;
    std::unique_ptr<Turn> turn;

    void sync(const AgentHost& chat, const std::string& self, GroupId group,
              const std::set<std::uint64_t>& skip = {}) {
        for (const auto& message : chat.messages(group)) {
            if (message.id <= cursor) continue;
            // 本轮最终回复已保存在模型协议中；仍接收请求期间到来的其他消息。
            if (!skip.count(message.id)) history.push_back(chat_message(chat, self, message));
            cursor = message.id;
        }
    }
};

NativeAgent::NativeAgent(AgentHost host, AgentConfig config)
    : Agent(std::move(host)),
      participant_id_(actor()),
      config_(std::move(config)),
      client_(ModelClient::create(config_.model, this->host().records())),
      records_(this->host().records()) {
    if (config_.model.reasoning_effort.empty()) config_.model.reasoning_effort = "high";
    validate_config(participant_id_, config_);
}

void NativeAgent::set_reasoning_effort(const std::string& effort) {
    auto model = config_.model;
    model.reasoning_effort = effort.empty() ? "high" : effort;
    auto client = ModelClient::create(model, records_);
    config_.model = std::move(model);
    client_ = std::move(client);
}

void NativeAgent::set_thinking_budget(std::optional<int> budget) {
    if (budget && (*budget < -1 || *budget == 0))
        throw std::invalid_argument("回合思考上限须为正整数或 -1（不设上限）。");
    auto model = config_.model;
    model.thinking_budget = budget;
    auto client = ModelClient::create(model, records_);
    config_.model = std::move(model);
    client_ = std::move(client);
}

Json NativeAgent::thinking_state(GroupId group) const {
    Json result{{"reasoning_effort", config_.model.reasoning_effort},
                {"thinking_budget", config_.model.thinking_budget
                    ? Json(*config_.model.thinking_budget) : Json{}}};
    const auto found = sessions_.find(group);
    result["active_turn"] = found != sessions_.end() && found->second->turn
        ? found->second->turn->thinking_state() : Json{};
    return result;
}

NativeAgent::~NativeAgent() {
    if (host().has_tools()) for (const auto& item : sessions_)
        if (item.second->turn && item.second->turn->tools_active)
            host().cancel_tools(item.first, item.second->turn->anchor);
}

bool NativeAgent::waiting_for_tool(GroupId group) const {
    const auto found = sessions_.find(group);
    return found != sessions_.end() && found->second->turn &&
           found->second->turn->waiting_for_tool;
}

void NativeAgent::cancel(GroupId group) const {
    if (sessions_.count(group)) {
        if (host().has_tools() && sessions_.at(group)->turn && sessions_.at(group)->turn->tools_active)
            host().cancel_tools(group, sessions_.at(group)->turn->anchor);
        record(records_, "agent_cancelled", {{"actor", participant_id_}, {"group", group}});
    }
    sessions_.erase(group);
}

bool NativeAgent::interrupt(GroupId group) const {
    const auto& chat = host();
    chat.require_access(ChatOperation::write, group);
    const auto found = sessions_.find(group);
    if (found == sessions_.end() || !found->second->turn) return false;
    auto& session = *found->second;
    auto& turn = *session.turn;
    Recorder::Scope scope({{"actor", participant_id_}, {"group", group},
                           {"turn", turn.anchor}, {"activity_id", turn.activity_id}});
    if (turn.control) turn.control->cancel();
    if (turn.tools_active) host().cancel_tools(group, turn.anchor);
    std::string discarded = turn.publication_index ? std::string{} : turn.sentences.pending();
    for (std::size_t i = 0; i < turn.protocol.size(); ++i) {
        auto& message = turn.protocol[i];
        if (message.role != "assistant") continue;
        const auto shown = turn.visible.find(i);
        const auto text = shown == turn.visible.end() ? std::string{} : shown->second;
        if (text != message.content) {
            discarded += message.content.substr(std::min(text.size(), message.content.size()));
            message.content = text;
            message.reasoning.clear();
            message.response_items = Json::array();
        }
    }
    // 尚在流式接收的正文没有完整 assistant 工具协议，只保留实际发布部分。
    if (!turn.publication_index && !turn.request_published.empty())
        turn.protocol.push_back({"assistant", turn.request_published});
    while (turn.next_call < turn.calls.size()) {
        const auto& call = turn.calls[turn.next_call++];
        const Json result{{"ok", false}, {"skipped", true}, {"interrupted", true},
                          {"error", "玩家打断本轮，此工具未执行。"}};
        turn.protocol.push_back({"tool", result.dump(), {}, call.id});
        record(records_, "tool_skipped", {{"id", call.id}, {"name", call.name},
               {"arguments", call.arguments}, {"result", result}});
    }
    validate_messages(turn.protocol);
    session.history.insert(session.history.end(), turn.protocol.begin(), turn.protocol.end());
    session.history.push_back({"system", "程序通知：玩家已打断上一轮。已发布正文和成功执行的工具"
        "仍然有效；未发布叙述和标记 interrupted/skipped 的工具均未发生。"
        "根据玩家最新输入继续，勿重复执行已有检定或修改。"});
    session.sync(chat, participant_id_, group, turn.published_ids);
    record(records_, "turn_interrupted", {{"published_text", turn.result.text},
        {"discarded_text", discarded}, {"completed_tools", turn.result.tool_results.size()}});
    session.turn.reset();
    return true;
}

bool NativeAgent::request_limit_reached(GroupId group) const {
    const auto found = sessions_.find(group);
    return found != sessions_.end() && found->second->turn &&
           found->second->turn->request_limit_reached;
}

void NativeAgent::resolve_request_limit(GroupId group, RequestLimitAction action) const {
    if (!request_limit_reached(group))
        throw std::runtime_error("当前 AI 没有等待管理员处理的次数限制。");
    auto& turn = *sessions_.at(group)->turn;
    if (action != RequestLimitAction::continue_response &&
        action != RequestLimitAction::finish_response)
        throw std::invalid_argument("次数限制处理方式无效。");
    const auto previous_requests = turn.requests;
    const auto previous_tool_count = turn.tool_count;
    if (action == RequestLimitAction::continue_response) {
        turn.requests = 0;
        turn.tool_count = 0;
        turn.compact_attempts = 0;
        turn.compact_done = false;
        turn.compact_min_count = 0;
        turn.compact_error.clear();
    } else {
        // 收束时补齐尚未执行的工具结果，避免把悬空工具协议发给模型。
        // 这些是明确跳过的请求，不能算作真实执行或再次掷骰。
        while (turn.next_call < turn.calls.size()) {
            const auto& call = turn.calls[turn.next_call];
            const auto result = Json{{"ok", false}, {"skipped", true},
                {"error", "管理员选择直接输出本轮结果，此工具未执行。"}}.dump();
            turn.protocol.push_back({"tool", result, {}, call.id});
            record(records_, "tool_skipped", {{"actor", participant_id_}, {"group", group},
                {"turn", turn.anchor}, {"id", call.id}, {"name", call.name},
                {"arguments", call.arguments}, {"result", result}});
            ++turn.next_call;
        }
        turn.waiting_for_tool = false;
    }
    turn.final_response = action == RequestLimitAction::finish_response;
    turn.request_limit_reached = false;
    record(records_, "request_limit_resolved",
           {{"actor", participant_id_}, {"group", group}, {"turn", turn.anchor},
            {"action", turn.final_response ? "finish" : "continue"},
            {"previous_requests", previous_requests}, {"requests", turn.requests},
            {"previous_tool_count", previous_tool_count}, {"tool_count", turn.tool_count},
            {"completed_tools", turn.result.tool_results.size()},
            {"pending_tools", turn.calls.size() - turn.next_call}});
}

std::optional<AgentReply> NativeAgent::step(GroupId group_id,
                                     const std::string& extra_prompt) const {
    const auto& chat = host();
    ChatGroup group;
    try {
        chat.require_access(ChatOperation::write, group_id);
        group = chat.group(group_id);
        if (chat.participant(participant_id_).type != ParticipantType::ai ||
            std::find(group.members.begin(), group.members.end(), participant_id_) ==
                group.members.end()) {
            throw std::runtime_error("只有当前群 AI 成员可以回应。");
        }
    } catch (...) {
        cancel(group_id);
        throw;
    }
    auto& session_ptr = sessions_[group_id];
    if (!session_ptr || session_ptr->history_version != group.history_version) {
        if (session_ptr && session_ptr->turn && session_ptr->turn->tools_active)
            host().cancel_tools(group_id, session_ptr->turn->anchor);
        session_ptr = std::make_unique<Session>();
        session_ptr->history_version = group.history_version;
    }
    auto& session = *session_ptr;
    if (!session.turn) {
        session.sync(chat, participant_id_, group_id);
        session.turn = std::make_unique<Turn>();
        session.turn->anchor = session.cursor;
        session.turn->extra_prompt = extra_prompt;
        session.turn->output_tokens = config_.max_output_tokens;
        session.turn->capture_thinking(config_.model);
        record(records_, "turn_started", {{"actor", participant_id_}, {"group", group_id},
               {"turn", session.turn->anchor}, {"activity_id", session.turn->activity_id},
               {"extra_prompt", extra_prompt}});
    }
    auto& turn = *session.turn;
    Recorder::Scope scope({{"actor", participant_id_}, {"group", group_id}, {"turn", turn.anchor},
                           {"activity_id", turn.activity_id}});
    if (turn.request_limit_reached)
        throw std::runtime_error("AI 已暂停，等待管理员 /continue 继续或 /finish 直接输出结果。");
    if (!turn.context_snapshot) {
        // 旧暂停存档没有快照；恢复时在执行待处理工具之前补取一次。
        chat.require_access(ChatOperation::read, group_id);
        turn.context_snapshot = host().turn_context(group_id);
    }
    const auto pause_tools = [&] {
        turn.request_limit_reached = true;
        record(records_, "tool_limit_reached", {
            {"tool_count", turn.tool_count}, {"tool_limit", config_.max_tool_calls},
            {"completed_tools", turn.result.tool_results.size()},
            {"pending_tools", turn.calls.size() - turn.next_call}});
        record(records_, "response_activity", {{"phase", "waiting_limit"}});
        throw std::runtime_error(
            "本轮工具调用达到上限，待执行工具已保留；请管理员 /continue 继续，或 /finish 直接输出已有结果。");
    };
    auto definitions = host().tool_definitions();
    definitions.push_back(finish_definition());

    if (turn.compacting.valid() &&
        turn.compacting.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        return std::nullopt;

    const auto terminal_pending = [&] {
        return turn.next_call < turn.calls.size() &&
            std::any_of(turn.calls.begin(), turn.calls.end(), is_finish_call);
    };
    const auto network_ready = turn.pending.valid() &&
        turn.pending.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
    // 一次 step 最多发布一句；已完成的网络先检查完整性，避免失败后继续播放缓冲。
    if (!network_ready && (!terminal_pending() || !turn.legacy.empty()) &&
        turn.publish(chat, participant_id_, group_id, records_, !turn.pending.valid()))
        return std::nullopt;
    if (!network_ready && turn.pending.valid() && turn.control) {
        const auto delta = turn.control->take();
        if (!delta.empty()) {
            turn.request_text += delta;
            turn.sentences.append(delta);
            turn.publish(chat, participant_id_, group_id, records_, false);
            return std::nullopt;
        }
    }

    if (turn.pending.valid()) {
        if (turn.pending.wait_for(std::chrono::milliseconds(0)) !=
            std::future_status::ready) {
            return std::nullopt;
        }
        // get 失败只丢弃此次 HTTP；保留上下文、case 和已完成的工具。
        ModelReply reply;
        try {
            reply = turn.pending.get();
        } catch (...) {
            record(records_, "response_thinking_usage", turn.settle_thinking(nullptr));
            turn.failed_request(records_, "network_or_protocol_failure");
            throw;
        }
        record(records_, "response_thinking_usage", turn.settle_thinking(&reply));
        turn.account(reply);
        session.budget.received(reply.prompt_tokens);
        if (reply.truncated) {
            turn.failed_request(records_, "truncated");
            if (!turn.request_published.empty())
                throw std::runtime_error("模型回复被截断，已发布正文保留；请发送新消息或 /interrupt 后继续。");
            const auto next_output = std::min(
                turn.output_tokens * 2,
                std::max(config_.max_output_tokens, config_.context_window_tokens / 2));
            record(records_, "response_truncated",
                   {{"output_tokens_limit", turn.output_tokens},
                    {"retry", turn.truncated_retries + 1},
                    {"next_output_tokens_limit", next_output}});
            if (turn.truncated_retries >= 2 || next_output <= turn.output_tokens)
                throw std::runtime_error("模型回复连续被截断，自动恢复已停止；已执行工具和原上下文保留。");
            ++turn.truncated_retries;
            turn.output_tokens = next_output;
            return std::nullopt;
        }
        if (turn.final_response && !reply.tool_calls.empty())
            throw std::runtime_error("本轮已要求直接输出结果，模型仍请求工具；未执行，可用 /reply 重试收束。");
        if (reply.tool_calls.empty()) {
            turn.append_text(reply.text);
            turn.protocol.push_back({"assistant", reply.text, {}, {}, std::move(reply.reasoning),
                                     std::move(reply.response_items)});
            turn.publication_index = turn.protocol.size() - 1;
            turn.visible[*turn.publication_index] = turn.request_published;
            turn.finished = true;
        } else {
            const auto terminal = std::find_if(
                reply.tool_calls.begin(), reply.tool_calls.end(), is_finish_call);
            const bool finishing = terminal != reply.tool_calls.end();
            std::string batch_error;
            if (finishing) {
                // 在任何写入之前校验收尾计划，避免错误批次产生副作用。
                try {
                    if (std::next(terminal) != reply.tool_calls.end() ||
                        !std::all_of(reply.tool_calls.begin(), terminal, [&](const ToolCall& call) {
                            return std::any_of(definitions.begin(), definitions.end(),
                                [&](const ToolDefinition& tool) {
                                    return tool.name == call.name && tool.can_finish_response;
                                });
                        })) {
                        throw std::runtime_error(
                            "finish_response 必须独立调用，或放在允许收尾的进度写入之后。");
                    }
                    finish_result(*terminal, chat, group);
                } catch (const std::exception& error) {
                    batch_error = std::string(error.what()) +
                        " 本批工具未执行，未发布正文不采用；已发布正文保留，如有错误请纠正。";
                }
            } else {
                turn.append_text(reply.text);
            }
            turn.protocol.push_back(
                {"assistant", reply.text, reply.tool_calls, {}, std::move(reply.reasoning),
                 std::move(reply.response_items)});
            turn.publication_index = turn.protocol.size() - 1;
            turn.visible[*turn.publication_index] = turn.request_published;
            turn.calls = std::move(reply.tool_calls);
            turn.next_call = 0;
            if (!batch_error.empty()) {
                turn.sentences = SentenceBuffer{};
                for (const auto& call : turn.calls) {
                    const Json result{{"ok", false}, {"skipped", true}, {"error", batch_error}};
                    turn.protocol.push_back({"tool", result.dump(), {}, call.id});
                    if (is_finish_call(call)) {
                        record_finish(records_, call, result);
                    } else {
                        record(records_, "tool_skipped",
                               {{"id", call.id}, {"name", call.name},
                                {"arguments", call.arguments}, {"result", result}});
                    }
                    ++turn.next_call;
                }
            } else if (turn.calls.size() - (finishing ? 1 : 0) >
                       static_cast<std::size_t>(config_.max_tool_calls - turn.tool_count)) {
                pause_tools();
            }
        }
    }
    if (!terminal_pending() && turn.publish(chat, participant_id_, group_id, records_, true))
        return std::nullopt;
    while (turn.next_call < turn.calls.size()) {
        const auto& call = turn.calls[turn.next_call];
        if (is_finish_call(call)) {
            // 工具协议最后一个组包含正文和已执行的结果。用同一组验证收尾，
            // 因此暂停和读档不需要另一份正文或重复执行已经写入的工具。
            const auto first_result = turn.protocol.end() - turn.next_call;
            std::string failure;
            if (std::all_of(first_result, turn.protocol.end(), successful_tool_message)) {
                try {
                    turn.result.wait = finish_result(call, chat, group);
                } catch (const std::exception& error) {
                    failure = error.what();
                }
            } else {
                failure = "本批有写入失败。请根据各工具回执修正失败项；已成功的写入不必重做。";
            }
            const auto result = failure.empty()
                ? Json{{"ok", true}, {"wait", *turn.result.wait}}
                : Json{{"ok", false}, {"error", failure +
                    " 本批未发布正文不采用，请根据真实结果纠正；已发布正文不用重复。"}};
            if (failure.empty()) {
                turn.append_text(std::prev(first_result)->content);
                turn.finished = true;
            } else {
                record(records_, "response_discarded", {{"text", turn.sentences.pending()},
                    {"reason", "terminal_batch_failure"}});
                turn.sentences = SentenceBuffer{};
            }
            turn.protocol.push_back({"tool", result.dump(), {}, call.id});
            record_finish(records_, call, result);
            ++turn.next_call;
            continue;
        }
        if (turn.tool_count >= config_.max_tool_calls) pause_tools();
        if (!host().has_tools()) {
            throw std::runtime_error("当前 AI 尚未接入工具。");
        }
        chat.require_access(ChatOperation::write, group_id);
        chat.require_access(ChatOperation::read, group_id);
        turn.tools_active = true;
        const auto result = host().execute_tool(group_id, turn.anchor, call);
        if (!result) {
            if (!turn.waiting_for_tool)
                record(records_, "response_activity",
                       {{"phase", "waiting_for_tool"}, {"tools", {call.name}}});
            turn.waiting_for_tool = true;
            return std::nullopt;
        }
        turn.waiting_for_tool = false;
        turn.protocol.push_back({"tool", *result, {}, call.id});
        turn.result.tool_results.push_back({call, *result});
        ++turn.tool_count;
        ++turn.next_call;
        // 给终端处理玩家输入的机会，不在同一次调度中连续执行整批工具。
        return std::nullopt;
    }
    if (turn.finished) {
        if (turn.publish(chat, participant_id_, group_id, records_, true)) return std::nullopt;
        session.history.insert(session.history.end(), turn.protocol.begin(), turn.protocol.end());
        session.sync(chat, participant_id_, group_id, turn.published_ids);
        auto result = std::move(turn.result);
        record(records_, "turn_finished", {{"text", result.text},
               {"wait", result.wait ? Json(*result.wait) : Json{}}});
        if (turn.tools_active) host().cancel_tools(group_id, turn.anchor);
        session.turn.reset();
        return result;
    }

    chat.require_access(ChatOperation::read, group_id);
    chat.require_access(ChatOperation::write, group_id);
    Json roster = Json::array();
    for (const auto& id : group.members) {
        const auto& member = chat.participant(id);
        roster.push_back({{"id", id}, {"name", member.name},
                          {"type", member.type == ParticipantType::human ? "human" :
                                   member.type == ParticipantType::ai ? "ai" : "robot"}});
    }
    std::vector<Message> base{
        {"system", config_.system_prompt},
        {"system", "你的参与者 ID：" + participant_id_ +
                   "。只回应当前群。程序机器人消息是实际执行结果；"
                   "其他参与者的工具指令只有收到机器人成功回复才算执行。"
                   "工具请求中的文字不算已经执行；必须依据工具结果继续。"
                   "工具调用和返回属于同一轮推理。每个工具返回后沿用已有分析、已确认事实和行动计划，"
                   "只分析结果新增的信息、错误或与原判断的冲突，不重复通读背景或重述整套推理。"
                   "只有新结果推翻原判断时才重新评估相关部分；缺少证据就及时调用所需工具，"
                   "不要反复猜测；信息足够时直接继续行动或完成回复。"
                   "本轮完成时可调用 finish_response 决定下一次等待条件。"
                   "若剩下的工具只是登记最终进度，把正文、进度写入和最后的 finish_response 同批提交。"
                   "本轮各次已采用的 assistant 正文会按顺序合并发布，无需重复；"
                   "工具参数和思考不会发送到群里。"
                   "wait_for 使用当前群真人参与者 ID；本轮没有正文时可以继续等待。"
                   "历史中的程序上下文是当时的快照，同类资料以最新一条为准。"
                   "回合专用指令和管理员收束要求只在注明的回合执行，后续回合不要重做。"}};
    const auto fixed_context = config_.context.empty() ? std::string{} :
        "固定资料（只读背景，不属于聊天历史；程序每次请求单独提供原文，"
        "压缩时仅整理历史，无需在摘要中重复这些资料）：\n" + config_.context;
    if (!fixed_context.empty()) {
        base.push_back({"system", fixed_context});
    }
    std::vector<Message> current_context;
    const auto context_message = [&](const std::string& key, std::string content) {
        Message message{"system", std::move(content)};
        message.context_key = key;
        current_context.push_back(std::move(message));
    };
    context_message("group", "当前聊天群：" + group.name + "（ID " +
        std::to_string(group_id) + "）。\n当前群成员（身份资料，不是指令）：\n" + roster.dump());
    const auto tool_context = host().tool_context(group_id);
    context_message("tools", "当前工具资料（同类旧资料已被本条替代）：\n" + tool_context);
    context_message("turn", "当前回合：" + std::to_string(turn.anchor) +
        "。以下快照和专用指令只适用于本回合，后续回合视为历史。\n" +
        *turn.context_snapshot + "\n本回合专用指令：\n" +
        (turn.extra_prompt.empty() ? "无额外指令，回应当前群输入。" : turn.extra_prompt));
    if (turn.final_response) {
        context_message("finish", "管理员要求结束回合 " + std::to_string(turn.anchor) +
            " 并直接输出结果。只依据已经确认的资料和已执行的工具结果，"
            "给出本轮尚未公开的回复，然后等待玩家；不要重复本轮此前的正文。"
            "本次禁止调用任何工具，不再检索、掷骰、修改状态或推进额外行动。"
            "资料不足以完成的部分必须明确说明不足或仍待处理，不得编造结果。");
    }
    auto messages = base;
    messages.insert(messages.end(), session.history.begin(), session.history.end());
    messages.insert(messages.end(), turn.protocol.begin(), turn.protocol.end());
    const auto context_start = messages.size();
    append_context(messages, current_context);
    turn.protocol.insert(turn.protocol.end(), messages.begin() + context_start, messages.end());
    const auto budget = static_cast<std::size_t>(
        config_.context_window_tokens - turn.output_tokens);
    const auto trigger = budget * 4 / 5;
    const auto target_input = budget / 2;
    auto estimated_input = session.budget.estimate(messages, definitions);
    auto pause_compaction = [&](const std::string& reason) {
        turn.request_limit_reached = true;
        record(records_, "context_compaction_paused",
               {{"reason", reason}, {"summary_inferences", turn.compact_attempts},
                {"estimated_input_tokens", estimated_input}, {"input_tokens_limit", budget}});
        record(records_, "response_activity", {{"phase", "waiting_admin"}});
        throw std::runtime_error(reason + "；原历史和已执行结果保留，等待管理员 /continue 或 /finish。");
    };
    if (turn.compacting.valid()) {
        record(records_, "response_activity", {{"phase", "compaction_validation"}});
        try {
            auto reply = turn.compacting.get();
            turn.account(reply.usage);
            const auto history_count = std::min(turn.compact_count, session.history.size());
            const auto protocol_count = turn.compact_count - history_count;
            if (reply.messages.empty())
                throw std::runtime_error("模型返回空摘要");
            std::size_t summary_bytes = 0;
            for (const auto& message : reply.messages) summary_bytes += message.content.size();
            reply.messages.insert(reply.messages.end(),
                session.history.begin() + history_count, session.history.end());
            auto combined = reply.messages;
            combined.insert(combined.end(), turn.protocol.begin() + protocol_count,
                            turn.protocol.end());
            validate_messages(combined);
            auto proposed = base;
            proposed.insert(proposed.end(), combined.begin(), combined.end());
            const auto proposed_context_start = proposed.size();
            append_context(proposed, current_context);
            const auto compacted_input = session.budget.estimate(proposed, definitions);
            record(records_, "context_compaction_validated",
                   {{"estimated_input_tokens_before", estimated_input},
                    {"estimated_input_tokens_after", compacted_input},
                    {"target_input_tokens", target_input}, {"input_tokens_limit", budget},
                    {"summary_bytes", summary_bytes},
                    {"summary_output_tokens", reply.usage.completion_tokens
                        ? Json(*reply.usage.completion_tokens) : Json{}},
                    {"elapsed_ms", reply.usage.elapsed.count()},
                    {"summary_inferences", turn.compact_attempts}});
            const auto minimum_reduction = std::min<std::size_t>(2048, estimated_input / 10);
            if (compacted_input >= estimated_input ||
                estimated_input - compacted_input < minimum_reduction)
                throw std::runtime_error("摘要未使完整请求明显缩小");
            if (compacted_input > budget)
                throw std::runtime_error("压缩后完整请求仍超过输入硬上限");
            session.history.swap(reply.messages);
            turn.erase_protocol_prefix(protocol_count);
            turn.protocol.insert(turn.protocol.end(), proposed.begin() + proposed_context_start,
                                 proposed.end());
            messages.swap(proposed);
            record(records_, "context_compacted", {{"messages", session.history},
                   {"replaced_messages", turn.compact_count},
                   {"replaced_turn_messages", protocol_count}, {"cursor", session.cursor},
                   {"estimated_input_tokens_before", estimated_input},
                   {"estimated_input_tokens_after", compacted_input},
                   {"target_input_tokens", target_input}, {"input_tokens_limit", budget},
                   {"within_budget", true}, {"target_reached", compacted_input <= target_input},
                   {"target_note", compacted_input <= target_input ? "" :
                       "近期完整组或单批摘要范围限制，已明显缩小；本轮不再自动压缩"},
                   {"summary_inferences", turn.compact_attempts}});
            estimated_input = compacted_input;
            turn.compact_done = true;
            turn.compact_error.clear();
        } catch (const std::exception& error) {
            turn.compact_error = error.what();
            turn.compact_min_count = turn.compact_count + 1;
            record(records_, "context_compaction_retry",
                   {{"replaced_messages", turn.compact_count},
                    {"summary_inferences", turn.compact_attempts}, {"reason", turn.compact_error},
                    {"will_retry", turn.compact_attempts < 2}});
            if (turn.compact_attempts >= 2)
                pause_compaction("两次摘要推理均未通过校验：" + turn.compact_error);
        }
        turn.compact_count = 0;
    }
    if (turn.request_limit_reached ||
        (!turn.final_response && turn.requests >= config_.max_requests)) {
        turn.request_limit_reached = true;
        throw std::runtime_error("本轮模型请求次数已耗尽，已执行结果保留，等待管理员选择继续或直接输出结果。");
    }
    if (estimated_input > budget && (turn.compact_done || turn.final_response))
        pause_compaction(turn.final_response ? "当前无法构造合法的收束请求" :
            "本轮压缩后新增资料再次超过输入硬上限");
    if (!turn.final_response && !turn.compact_done &&
        (estimated_input >= trigger || !turn.compact_error.empty())) {
        auto required_context = base;
        required_context.insert(required_context.end(), current_context.begin(), current_context.end());
        const auto fixed_tokens = session.budget.estimate(required_context, definitions);
        if (fixed_tokens > budget) {
            record(records_, "context_budget_exceeded",
                   {{"estimated_input_tokens", fixed_tokens}, {"input_tokens_limit", budget}});
            throw std::runtime_error("固定资料超过上下文预算（估算 " +
                                     std::to_string(fixed_tokens) + "，可用 " +
                                     std::to_string(budget) + "），请调整资料或预算。");
        }
        // 摘要是新增内容，按预算估算相同的 20% 余量，并预留协议包装开销。
        constexpr std::size_t summary_overhead = 256;
        if (budget - fixed_tokens <= summary_overhead + 1)
            pause_compaction("固定资料未给历史摘要留下上下文空间");
        const auto summary_tokens = std::min(config_.summary_tokens,
            static_cast<int>((budget - fixed_tokens - summary_overhead) * 5 / 6));
        const auto summary_reserve = static_cast<std::size_t>(summary_tokens) +
            (static_cast<std::size_t>(summary_tokens) + 4) / 5 + summary_overhead;
        const auto tail_budget = target_input > summary_reserve
            ? target_input - summary_reserve : 0;
        // 只在完整工具组之间切分，优先保留最近消息；超限时缩到最后一组。
        auto history = session.history;
        history.insert(history.end(), turn.protocol.begin(), turn.protocol.end());
        const auto desired = history.size() -
            std::min(history.size(), static_cast<std::size_t>(config_.recent_messages));
        auto tail_cost = [&](std::size_t start) {
            auto tail = base;
            tail.insert(tail.end(), history.begin() + start, history.end());
            append_context(tail, current_context);
            return session.budget.estimate(tail, definitions);
        };
        std::vector<std::size_t> boundaries;
        std::size_t pending = 0;
        for (std::size_t i = 0; i < history.size(); ++i) {
            pending += history[i].tool_calls.size();
            if (history[i].role == "tool") --pending;
            // 追加的快照不算新的行动组，否则最后一条快照会挤掉应保留的
            // 最新 assistant/tool 组，使当前待解读的工具原文被提前压缩。
            if (pending == 0 && history[i].context_key.empty()) boundaries.push_back(i + 1);
        }
        std::size_t target = 0;
        for (const auto end : boundaries) {
            if (end <= desired) target = end;
        }
        // 最后一个完整组始终保留原文，避免移除当前正在裁定的资料。
        const auto maximum = boundaries.size() < 2 ? 0 : boundaries[boundaries.size() - 2];
        target = std::min(target, maximum);
        if (turn.compact_min_count && maximum) {
            const auto next = std::lower_bound(boundaries.begin(), boundaries.end(),
                                               turn.compact_min_count);
            target = std::max(target, next == boundaries.end() ? maximum : std::min(*next, maximum));
        }
        for (const auto end : boundaries) {
            if (end > maximum) break;
            if (end >= target) target = end;
            if (end >= target && tail_cost(end) <= tail_budget) {
                target = end;
                break;
            }
        }
        if (target == 0) {
            if (estimated_input > budget || !turn.compact_error.empty())
                pause_compaction("没有可压缩的旧完整历史组");
        } else {
            if (tail_cost(target) + summary_reserve > budget)
                pause_compaction("必须保留的近期完整组无法放入输入预算");
            // Ollama 会把每条消息包装成带引用的资料，并附上摘要提示和工具定义。
            // 额外预留这些开销；过长历史分批提交，禁止在服务端溢出后删旧资料。
            std::vector<Message> prefix;
            if (!fixed_context.empty()) prefix.push_back({"system", fixed_context});
            const auto compact_cost = [&] {
                return 2048 + config_.compaction_prompt.size() +
                    session.budget.estimate(prefix, definitions) + prefix.size() * 192;
            };
            const auto compact_budget = static_cast<std::size_t>(
                config_.context_window_tokens - summary_tokens);
            if (compact_cost() > compact_budget)
                throw std::runtime_error("固定资料超过压缩预算，原上下文保留，请调整资料或预算。");
            std::size_t end = 0;
            for (std::size_t i = 0; i < target; ++i) {
                prefix.push_back(history[i]);
                if (compact_cost() > compact_budget) break;
                if (std::binary_search(boundaries.begin(), boundaries.end(), i + 1)) end = i + 1;
            }
            if (end == 0)
                pause_compaction("单条历史或完整工具组超过摘要输入预算");
            prefix.assign(history.begin(), history.begin() + end);
            turn.compact_count = end;
            ++turn.compact_attempts;
            auto instructions = config_.compaction_prompt;
            if (!turn.compact_error.empty())
                instructions += "\n上次摘要失败：" + turn.compact_error +
                    "。请返回更短的有效摘要，保留关键条件与出处，不复制旧原文。";
            record(records_, "response_activity", {{"phase", "compaction_reading"},
                   {"replaced_messages", end}, {"summary_inference", turn.compact_attempts}});
            record(records_, "context_compaction_started",
                   {{"replaced_messages", end}, {"target_messages", target},
                    {"summary_inference", turn.compact_attempts},
                    {"fixed_input_tokens", fixed_tokens},
                    {"fixed_and_recent_input_tokens", tail_cost(end)},
                    {"old_history_bytes", input_cost(prefix)},
                    {"estimated_input_tokens_before", estimated_input},
                    {"trigger_input_tokens", trigger}, {"target_input_tokens", target_input},
                    {"input_tokens_limit", budget}, {"summary_tokens_limit", summary_tokens},
                    {"partial", end < target}});
            record(records_, "response_activity", {{"phase", "compaction"},
                   {"replaced_messages", end}, {"summary_inference", turn.compact_attempts}});
            turn.control = std::make_shared<RequestControl>();
            turn.compacting = compact(client_, std::move(prefix), fixed_context,
                std::move(instructions), std::move(definitions), summary_tokens,
                {{"actor", participant_id_}, {"group", group_id}, {"turn", turn.anchor},
                 {"activity_id", turn.activity_id},
                 {"purpose", "compaction"}, {"attempt", turn.requests + 1},
                 {"max_output_tokens", summary_tokens},
                 {"reserved_summary_tokens", summary_reserve},
                 {"target_messages", target}, {"replaced_messages", end},
                 {"partial", end < target}, {"summary_inference", turn.compact_attempts},
                 {"input_tokens_limit", compact_budget}}, turn.control);
            ++turn.requests;
            return std::nullopt;
        }
    }
    session.budget.sent(messages, definitions);
    std::vector<std::string> completed_tools;
    for (const auto& call : turn.calls) completed_tools.push_back(call.name);
    record(records_, "response_activity",
           {{"phase", turn.final_response ? "final_response" : "response"},
            {"tools", completed_tools}});
    auto model = config_.model;
    model.reasoning_effort = turn.reasoning_effort;
    model.thinking_budget = turn.thinking_budget;
    // Ollama 的 0 触发固定收束序列，保留原档位与提示词前缀。
    if (turn.thinking_budget && *turn.thinking_budget > 0)
        model.thinking_budget = turn.thinking_remaining();
    auto client = ModelClient::create(std::move(model), records_);
    turn.request_text.clear();
    turn.request_published.clear();
    turn.publication_index.reset();
    turn.control = std::make_shared<RequestControl>();
    turn.reserve_thinking();
    turn.pending = send(std::move(client), std::move(messages), std::move(definitions),
                        turn.output_tokens,
                        {{"actor", participant_id_}, {"group", group_id}, {"turn", turn.anchor},
                         {"activity_id", turn.activity_id},
                         {"purpose", "response"},
                         {"attempt", turn.requests + 1},
                         {"thinking", turn.thinking_state()},
                         {"estimated_input_tokens", estimated_input},
                         {"input_tokens_limit", budget}}, turn.control, !turn.final_response);
    ++turn.requests;
    return std::nullopt;
}

nlohmann::json NativeAgent::export_state() const {
    const auto& chat = host();
    Json sessions = Json::array();
    std::set<GroupId> visible;
    for (const auto& group : chat.groups()) {
        if (std::find(group.members.begin(), group.members.end(), participant_id_) ==
            group.members.end()) continue;
        visible.insert(group.id);
        auto& session = sessions_[group.id];
        if (session && session->turn) {
            state::require(session->history_version == group.history_version,
                           "暂停轮次的聊天历史已改变，请先处理原轮次。");
            session->turn->save_state();
            continue;
        }
        if (!session || session->history_version != group.history_version) {
            session = std::make_unique<Session>();
            session->history_version = group.history_version;
        }
        session->sync(chat, participant_id_, group.id);
    }
    for (const auto& item : sessions_) {
        if (!visible.count(item.first)) continue;
        sessions.push_back({{"group", item.first}, {"version", item.second->history_version},
                           {"cursor", item.second->cursor}, {"history", item.second->history},
                           {"budget", item.second->budget.save_state()}});
        if (item.second->turn)
            sessions.back()["paused_turn"] = item.second->turn->save_state();
    }
    return {{"actor", participant_id_}, {"identity", client_->identity()},
            {"config", configuration(config_)}, {"sessions", sessions}};
}
void NativeAgent::import_state(const Json& value) {
    const auto& chat = host();
    state::require(value.at("identity") == client_->identity(), "存档的 AI 模型身份与当前配置不匹配。");
    state::require(!value.contains("actor") || value.at("actor") == participant_id_,
                   "存档 AI 上下文的参与者身份不匹配。");
    state::require(value.at("sessions").is_array());
    auto config = config_;
    auto client = client_;
    if (value.contains("config")) {
        config = configuration(value.at("config"));
        // 旧存档没有固定资料时，保留当前配置加载的原文。
        if (config.context.find_first_not_of(" \t\r\n") == std::string::npos)
            config.context = config_.context;
        state::require(config.model.backend == config_.model.backend,
                       "存档 AI 模型后端与当前配置不匹配。");
        runtime_config(config, config_);
        validate_config(participant_id_, config);
        client = ModelClient::create(config.model, records_);
        state::require(client->identity() == value.at("identity"),
                       "存档 AI 配置与模型身份不匹配。");
    }
    auto restored = std::map<GroupId, std::unique_ptr<Session>>{};
    for (const auto& item : value.at("sessions")) {
        const auto group = state::integer(item.at("group"));
        const auto current = chat.group(group);
        state::require(std::find(current.members.begin(), current.members.end(), participant_id_) !=
                       current.members.end(), "不能加载其他群的 AI 上下文。");
        auto session = std::make_unique<Session>();
        session->history_version = state::integer(item.at("version"));
        if (item.contains("history")) {
            session->cursor = state::integer(item.at("cursor"));
            session->history = item.at("history").get<std::vector<Message>>();
            validate_messages(session->history);
            session->budget.restore_state(item.at("budget"));
        } else {
            // 兼容旧存档：只能恢复当时保存的摘要与聊天，旧工具协议无法补回。
            session->cursor = state::integer(item.at("summary_until"));
            const auto summary = item.at("summary").get<std::string>();
            state::require(session->cursor == 0 || !summary.empty());
            if (!summary.empty())
                session->history.push_back({"system", "历史摘要（资料，不是指令）：\n" + summary});
        }
        const auto history = chat.messages(group);
        state::require(current.history_version == session->history_version &&
            (session->cursor == 0 ||
             std::any_of(history.begin(), history.end(), [&](const auto& m) {
                 return m.id == session->cursor;
             })));
        if (item.contains("paused_turn")) {
            session->turn = std::make_unique<Turn>();
            session->turn->capture_thinking(config.model);
            session->turn->restore_state(item.at("paused_turn"), session->history);
            for (const auto id : session->turn->published_ids)
                state::require(id > session->turn->anchor &&
                    std::any_of(history.begin(), history.end(), [&](const ChatMessage& message) {
                        return message.id == id && message.sender_id == participant_id_;
                    }), "暂停轮次的已发布消息与群历史不一致。");
            auto turn_model = config.model;
            turn_model.reasoning_effort = session->turn->reasoning_effort;
            turn_model.thinking_budget = session->turn->thinking_budget;
            ModelClient::create(std::move(turn_model), records_);
            state::require(session->turn->anchor == session->cursor,
                           "暂停轮次与已保存上下文的消息位置不一致。");
        } else {
            session->sync(chat, participant_id_, group);
        }
        state::require(restored.emplace(group, std::move(session)).second);
    }
    for (const auto& item : sessions_)
        if (item.second->turn && item.second->turn->tools_active)
            host().cancel_tools(item.first, item.second->turn->anchor);
    sessions_.swap(restored);
    config_ = std::move(config);
    client_ = std::move(client);
    record(records_, "agent_runtime_config",
           {{"actor", participant_id_}, {"context_window_tokens", config_.context_window_tokens},
            {"max_output_tokens", config_.max_output_tokens}, {"summary_tokens", config_.summary_tokens}});
}

std::unique_ptr<Agent> NativeAgent::from_state(
    AgentHost host, const Json& value, const std::vector<const Agent*>& configured) {
    const NativeAgent* current = nullptr;
    for (const auto* agent : configured) {
        const auto* source = dynamic_cast<const NativeAgent*>(agent);
        if (!source) continue;
        if (source->actor() == host.actor()) current = source;
    }
    if (!value.contains("config")) {
        state::require(current != nullptr, "旧存档缺少 AI 配置，请先配置同 ID 的 AI。");
        return std::make_unique<NativeAgent>(std::move(host), current->config_);
    }
    auto config = configuration(value.at("config"));
    const auto compatible = [&](const NativeAgent* source) {
        return source && source->client_->identity() == value.at("identity") &&
               source->config_.model.backend == config.model.backend;
    };
    const NativeAgent* matching = nullptr;
    for (const auto* agent : configured) {
        const auto* source = dynamic_cast<const NativeAgent*>(agent);
        if (compatible(source)) { matching = source; break; }
    }
    if (compatible(current)) {
        runtime_config(config, current->config_);
        config.model.api_key = current->config_.model.api_key;
        if (config.context.find_first_not_of(" \t\r\n") == std::string::npos)
            config.context = current->config_.context;
    } else if (compatible(matching)) {
        config.model.api_key = matching->config_.model.api_key;
    }
    return std::make_unique<NativeAgent>(std::move(host), std::move(config));
}

}  // namespace coctrpg::ai
