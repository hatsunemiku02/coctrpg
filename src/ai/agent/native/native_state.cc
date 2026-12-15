#include "ai/agent/native/native_agent.h"
#include "ai/agent/native/native_state.h"
#include "ai/agent/native/native_turn.h"
#include "state.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace coctrpg::ai::native {
using Json = nlohmann::json;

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

Json Turn::save_state() const {
    state::require(request_limit_reached && !pending.valid() && !compaction.pending.valid() &&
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
    Json saved{{"anchor", anchor}, {"extra_prompt", extra_prompt}, {"protocol", protocol},
            {"context_snapshot", context_snapshot ? Json(*context_snapshot) : Json{}},
            {"calls", saved_calls}, {"next_call", next_call}, {"requests", requests},
            {"output_tokens", output_tokens}, {"truncated_retries", truncated_retries},
            {"tool_count", tool_count}, {"has_usage", has_usage},
            {"compact_attempts", compaction.attempts}, {"compact_done", compaction.done},
            {"compact_min_count", compaction.min_count}, {"compact_error", compaction.error},
            {"final_response", final_response},
            {"thinking", thinking_state()},
            {"result", {{"text", result.text}, {"elapsed_ms", result.elapsed.count()},
                        {"prompt_tokens", result.prompt_tokens ? Json(*result.prompt_tokens) : Json{}},
                        {"completion_tokens", result.completion_tokens ? Json(*result.completion_tokens) : Json{}},
                        {"reasoning_tokens", result.reasoning_tokens ? Json(*result.reasoning_tokens) : Json{}},
                        {"tool_results", results}}}};
    saved.update(publication.save_state());
    return saved;
}

void Turn::restore_state(const Json& value, const std::vector<Message>& history) {
    anchor = state::integer(value.at("anchor"));
    extra_prompt = value.at("extra_prompt").get<std::string>();
    if (value.contains("context_snapshot") && !value.at("context_snapshot").is_null())
        context_snapshot = value.at("context_snapshot").get<std::string>();
    protocol = value.at("protocol").get<std::vector<Message>>();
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
    compaction.attempts = count("compact_attempts", 2);
    compaction.done = value.at("compact_done").get<bool>();
    compaction.min_count = state::integer(value.at("compact_min_count"));
    compaction.error = value.at("compact_error").get<std::string>();
    final_response = value.at("final_response").get<bool>();
    const auto& saved_result = value.at("result");
    result.text = saved_result.at("text").get<std::string>();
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
    publication.restore_state(value, protocol, result.text, !calls.empty());
    validate_messages(complete);
    request_limit_reached = true;
}

Json Publication::save_state() const {
    Json published = Json::array();
    for (const auto& item : visible) published.push_back({item.first, item.second});
    Json unpublished = Json::array();
    for (const auto& item : legacy) unpublished.push_back({item.first, item.second.pending()});
    return {{"published_ids", ids}, {"visible", published}, {"legacy", unpublished},
            {"sentences", sentences.pending()}, {"request_text", request_text},
            {"request_published", request_published},
            {"publication_index", publication_index ? Json(*publication_index) : Json{}}};
}

void Publication::restore_state(const Json& value, const std::vector<Message>& protocol,
                                std::string& result_text, bool has_calls) {
    ids = value.value("published_ids", std::set<std::uint64_t>{});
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
    if (!value.contains("published_ids") && !result_text.empty()) {
        // 旧版暂停存档的正文尚未公开；继续后逐句发布，不能冒充已展示的事实。
        std::size_t position = 0;
        for (std::size_t i = 0; i < protocol.size(); ++i) {
            const auto& message = protocol[i];
            if (message.role != "assistant" || message.content.empty()) continue;
            const auto at = result_text.find(message.content, position);
            if (at == std::string::npos) continue;
            SentenceBuffer buffer;
            buffer.append(message.content);
            legacy.emplace_back(i, std::move(buffer));
            position = at + message.content.size();
        }
        state::require(!legacy.empty(), "旧暂停存档缺少正文对应的模型协议。");
        result_text.clear();
    }
    for (const auto& item : visible)
        state::require(item.first < protocol.size() &&
            protocol[item.first].role == "assistant" &&
            protocol[item.first].content.compare(0, item.second.size(), item.second) == 0,
            "已发布正文与暂停轮次的模型协议不一致。");
    if (!publication_index && has_calls) {
        const auto last = std::find_if(protocol.rbegin(), protocol.rend(),
            [](const Message& message) { return message.role == "assistant"; });
        if (last != protocol.rend())
            publication_index = protocol.size() - 1 - std::distance(protocol.rbegin(), last);
    }
}

}  // namespace coctrpg::ai::native

namespace coctrpg::ai {
using Json = nlohmann::json;
using native::configuration;
using native::runtime_config;
using native::validate_config;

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
            for (const auto id : session->turn->publication.published_ids())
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
