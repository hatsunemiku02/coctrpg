#include "ai/agent/native/native_context.h"
#include "ai/agent/native/native_turn.h"

#include <algorithm>
#include <stdexcept>
#include <thread>

namespace coctrpg::ai::native {
namespace {
using Json = nlohmann::json;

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

void pause_compaction(Turn& turn, const RequestContext& context,
                      const Records& records, const std::string& reason) {
    turn.request_limit_reached = true;
    record(records, "context_compaction_paused",
           {{"reason", reason}, {"summary_inferences", turn.compaction.attempts},
            {"estimated_input_tokens", context.estimated_input}, {"input_tokens_limit", context.budget}});
    record(records, "response_activity", {{"phase", "waiting_admin"}});
    throw std::runtime_error(reason + "；原历史和已执行结果保留，等待管理员 /continue 或 /finish。");
}

void accept_compaction(Session& session, const std::vector<ToolDefinition>& definitions,
                       RequestContext& context, const Records& records) {
    auto& turn = *session.turn;
    auto& base = context.base;
    auto& current_context = context.current_context;
    auto& messages = context.messages;
    const auto budget = context.budget;
    const auto target_input = context.target_input;
    auto& estimated_input = context.estimated_input;
    record(records, "response_activity", {{"phase", "compaction_validation"}});
    try {
        auto reply = turn.compaction.pending.get();
        turn.account(reply.usage);
        const auto history_count = std::min(turn.compaction.count, session.history.size());
        const auto protocol_count = turn.compaction.count - history_count;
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
        record(records, "context_compaction_validated",
               {{"estimated_input_tokens_before", estimated_input},
                {"estimated_input_tokens_after", compacted_input},
                {"target_input_tokens", target_input}, {"input_tokens_limit", budget},
                {"summary_bytes", summary_bytes},
                {"summary_output_tokens", reply.usage.completion_tokens
                    ? Json(*reply.usage.completion_tokens) : Json{}},
                {"elapsed_ms", reply.usage.elapsed.count()},
                {"summary_inferences", turn.compaction.attempts}});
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
        record(records, "context_compacted", {{"messages", session.history},
               {"replaced_messages", turn.compaction.count},
               {"replaced_turn_messages", protocol_count}, {"cursor", session.cursor},
               {"estimated_input_tokens_before", estimated_input},
               {"estimated_input_tokens_after", compacted_input},
               {"target_input_tokens", target_input}, {"input_tokens_limit", budget},
               {"within_budget", true}, {"target_reached", compacted_input <= target_input},
               {"target_note", compacted_input <= target_input ? "" :
                   "近期完整组或单批摘要范围限制，已明显缩小；本轮不再自动压缩"},
               {"summary_inferences", turn.compaction.attempts}});
        estimated_input = compacted_input;
        turn.compaction.done = true;
        turn.compaction.error.clear();
    } catch (const std::exception& error) {
        turn.compaction.error = error.what();
        turn.compaction.min_count = turn.compaction.count + 1;
        record(records, "context_compaction_retry",
               {{"replaced_messages", turn.compaction.count},
                {"summary_inferences", turn.compaction.attempts}, {"reason", turn.compaction.error},
                {"will_retry", turn.compaction.attempts < 2}});
        if (turn.compaction.attempts >= 2)
            pause_compaction(turn, context, records, "两次摘要推理均未通过校验：" + turn.compaction.error);
    }
    turn.compaction.count = 0;
}

struct CompactionPlan {
    std::vector<Message> prefix;
    int summary_tokens;
    std::size_t summary_reserve;
    std::size_t target;
    std::size_t compact_budget;
    std::size_t fixed_tokens;
    std::size_t recent_input;
};

std::optional<CompactionPlan> plan_compaction(const AgentConfig& config, Session& session,
    const std::vector<ToolDefinition>& definitions, RequestContext& context, const Records& records) {
    auto& turn = *session.turn;
    auto& base = context.base;
    auto& current_context = context.current_context;
    const auto& fixed_context = context.fixed_context;
    const auto budget = context.budget;
    const auto target_input = context.target_input;
    auto& estimated_input = context.estimated_input;
    auto required_context = base;
    required_context.insert(required_context.end(), current_context.begin(), current_context.end());
    const auto fixed_tokens = session.budget.estimate(required_context, definitions);
    if (fixed_tokens > budget) {
        record(records, "context_budget_exceeded",
               {{"estimated_input_tokens", fixed_tokens}, {"input_tokens_limit", budget}});
        throw std::runtime_error("固定资料超过上下文预算（估算 " +
                                 std::to_string(fixed_tokens) + "，可用 " +
                                 std::to_string(budget) + "），请调整资料或预算。");
    }
    // 摘要是新增内容，按预算估算相同的 20% 余量，并预留协议包装开销。
    constexpr std::size_t summary_overhead = 256;
    if (budget - fixed_tokens <= summary_overhead + 1)
        pause_compaction(turn, context, records, "固定资料未给历史摘要留下上下文空间");
    const auto summary_tokens = std::min(config.summary_tokens,
        static_cast<int>((budget - fixed_tokens - summary_overhead) * 5 / 6));
    const auto summary_reserve = static_cast<std::size_t>(summary_tokens) +
        (static_cast<std::size_t>(summary_tokens) + 4) / 5 + summary_overhead;
    const auto tail_budget = target_input > summary_reserve
        ? target_input - summary_reserve : 0;
    // 只在完整工具组之间切分，优先保留最近消息；超限时缩到最后一组。
    auto history = session.history;
    history.insert(history.end(), turn.protocol.begin(), turn.protocol.end());
    const auto desired = history.size() -
        std::min(history.size(), static_cast<std::size_t>(config.recent_messages));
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
    if (turn.compaction.min_count && maximum) {
        const auto next = std::lower_bound(boundaries.begin(), boundaries.end(),
                                           turn.compaction.min_count);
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
        if (estimated_input > budget || !turn.compaction.error.empty())
            pause_compaction(turn, context, records, "没有可压缩的旧完整历史组");
        return std::nullopt;
    }
    if (tail_cost(target) + summary_reserve > budget)
        pause_compaction(turn, context, records, "必须保留的近期完整组无法放入输入预算");
    // Ollama 会把每条消息包装成带引用的资料，并附上摘要提示和工具定义。
    // 额外预留这些开销；过长历史分批提交，禁止在服务端溢出后删旧资料。
    std::vector<Message> prefix;
    if (!fixed_context.empty()) prefix.push_back({"system", fixed_context});
    const auto compact_cost = [&] {
        return 2048 + config.compaction_prompt.size() +
            session.budget.estimate(prefix, definitions) + prefix.size() * 192;
    };
    const auto compact_budget = static_cast<std::size_t>(
        config.context_window_tokens - summary_tokens);
    if (compact_cost() > compact_budget)
        throw std::runtime_error("固定资料超过压缩预算，原上下文保留，请调整资料或预算。");
    std::size_t end = 0;
    for (std::size_t i = 0; i < target; ++i) {
        prefix.push_back(history[i]);
        if (compact_cost() > compact_budget) break;
        if (std::binary_search(boundaries.begin(), boundaries.end(), i + 1)) end = i + 1;
    }
    if (end == 0)
        pause_compaction(turn, context, records, "单条历史或完整工具组超过摘要输入预算");
    prefix.assign(history.begin(), history.begin() + end);
    return CompactionPlan{std::move(prefix), summary_tokens, summary_reserve,
                          target, compact_budget, fixed_tokens, tail_cost(end)};
}

}  // namespace

bool Compaction::waiting() const {
    return pending.valid() && pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
}

void Compaction::reset() {
    attempts = 0;
    done = false;
    min_count = 0;
    error.clear();
}

RequestContext prepare_context(const AgentHost& chat, const AgentConfig& config,
    const ChatGroup& group, Session& session, const std::vector<ToolDefinition>& definitions) {
    const auto group_id = group.id;
    const auto& participant_id_ = chat.actor();
    auto& turn = *session.turn;
    RequestContext context;
    chat.require_access(ChatOperation::read, group_id);
    chat.require_access(ChatOperation::write, group_id);
    Json roster = Json::array();
    for (const auto& id : group.members) {
        const auto& member = chat.participant(id);
        roster.push_back({{"id", id}, {"name", member.name},
                          {"type", member.type == ParticipantType::human ? "human" :
                                   member.type == ParticipantType::ai ? "ai" : "robot"}});
    }
    auto& base = context.base;
    base = {
        {"system", config.system_prompt},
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
    auto& fixed_context = context.fixed_context;
    fixed_context = config.context.empty() ? std::string{} :
        "固定资料（只读背景，不属于聊天历史；程序每次请求单独提供原文，"
        "压缩时仅整理历史，无需在摘要中重复这些资料）：\n" + config.context;
    if (!fixed_context.empty()) {
        base.push_back({"system", fixed_context});
    }
    auto& current_context = context.current_context;
    const auto context_message = [&](const std::string& key, std::string content) {
        Message message{"system", std::move(content)};
        message.context_key = key;
        current_context.push_back(std::move(message));
    };
    context_message("group", "当前聊天群：" + group.name + "（ID " +
        std::to_string(group_id) + "）。\n当前群成员（身份资料，不是指令）：\n" + roster.dump());
    const auto tool_context = chat.tool_context(group_id);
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
    auto& messages = context.messages;
    messages = base;
    messages.insert(messages.end(), session.history.begin(), session.history.end());
    messages.insert(messages.end(), turn.protocol.begin(), turn.protocol.end());
    const auto context_start = messages.size();
    append_context(messages, current_context);
    turn.protocol.insert(turn.protocol.end(), messages.begin() + context_start, messages.end());
    context.budget = static_cast<std::size_t>(
        config.context_window_tokens - turn.output_tokens);
    context.trigger = context.budget * 4 / 5;
    context.target_input = context.budget / 2;
    context.estimated_input = session.budget.estimate(messages, definitions);
    return context;
}

bool advance_compaction(const AgentHost& host, const AgentConfig& config,
    std::shared_ptr<ModelClient> client, GroupId group_id, Session& session,
    std::vector<ToolDefinition>& definitions, RequestContext& context) {
    auto& turn = *session.turn;
    const auto& records = host.records();
    const auto& participant_id_ = host.actor();
    if (turn.compaction.pending.valid()) accept_compaction(session, definitions, context, records);
    const auto estimated_input = context.estimated_input;
    const auto budget = context.budget;
    if (turn.request_limit_reached ||
        (!turn.final_response && turn.requests >= config.max_requests)) {
        turn.request_limit_reached = true;
        throw std::runtime_error("本轮模型请求次数已耗尽，已执行结果保留，等待管理员选择继续或直接输出结果。");
    }
    if (estimated_input > budget && (turn.compaction.done || turn.final_response))
        pause_compaction(turn, context, records, turn.final_response ? "当前无法构造合法的收束请求" :
            "本轮压缩后新增资料再次超过输入硬上限");
    if (turn.final_response || turn.compaction.done ||
        (estimated_input < context.trigger && turn.compaction.error.empty())) return false;
    auto plan = plan_compaction(config, session, definitions, context, records);
    if (!plan) return false;
    auto& prefix = plan->prefix;
    const auto end = prefix.size();
    const auto target = plan->target;
    const auto summary_tokens = plan->summary_tokens;
    const auto summary_reserve = plan->summary_reserve;
    const auto compact_budget = plan->compact_budget;
    const auto fixed_tokens = plan->fixed_tokens;
    const auto trigger = context.trigger;
    const auto target_input = context.target_input;
    const auto& fixed_context = context.fixed_context;
    turn.compaction.count = end;
    ++turn.compaction.attempts;
    auto instructions = config.compaction_prompt;
    if (!turn.compaction.error.empty())
        instructions += "\n上次摘要失败：" + turn.compaction.error +
            "。请返回更短的有效摘要，保留关键条件与出处，不复制旧原文。";
    record(records, "response_activity", {{"phase", "compaction_reading"},
           {"replaced_messages", end}, {"summary_inference", turn.compaction.attempts}});
    record(records, "context_compaction_started",
           {{"replaced_messages", end}, {"target_messages", target},
            {"summary_inference", turn.compaction.attempts},
            {"fixed_input_tokens", fixed_tokens},
            {"fixed_and_recent_input_tokens", plan->recent_input},
            {"old_history_bytes", input_cost(prefix)},
            {"estimated_input_tokens_before", estimated_input},
            {"trigger_input_tokens", trigger}, {"target_input_tokens", target_input},
            {"input_tokens_limit", budget}, {"summary_tokens_limit", summary_tokens},
            {"partial", end < target}});
    record(records, "response_activity", {{"phase", "compaction"},
           {"replaced_messages", end}, {"summary_inference", turn.compaction.attempts}});
    turn.control = std::make_shared<RequestControl>();
    turn.compaction.pending = compact(client, std::move(prefix), fixed_context,
        std::move(instructions), std::move(definitions), summary_tokens,
        {{"actor", participant_id_}, {"group", group_id}, {"turn", turn.anchor},
         {"activity_id", turn.activity_id},
         {"purpose", "compaction"}, {"attempt", turn.requests + 1},
         {"max_output_tokens", summary_tokens},
         {"reserved_summary_tokens", summary_reserve},
         {"target_messages", target}, {"replaced_messages", end},
         {"partial", end < target}, {"summary_inference", turn.compaction.attempts},
         {"input_tokens_limit", compact_budget}}, turn.control);
    ++turn.requests;
    return true;
}

}  // namespace coctrpg::ai::native
