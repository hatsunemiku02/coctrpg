#include "ai/ollama_model_client.h"

#include "ai/chat_completions.h"

#include <utility>
#include <map>
#include <stdexcept>

namespace coctrpg::ai {

OllamaModelClient::OllamaModelClient(ModelConfig config, Records records)
    : ModelClient(std::move(config), std::move(records)) {
    if (config_.reasoning_effort.empty() && !config_.thinking_budget) {
        config_.reasoning_effort = "high";
    }
}

std::string OllamaModelClient::request_url() const {
    return config_.base_url + "/chat/completions";
}

nlohmann::json OllamaModelClient::make_request(
    const std::vector<Message>& messages, const std::vector<ToolDefinition>& tools,
    int max_output_tokens) const {
    return chat_completions::request(config_, messages, tools, max_output_tokens, "reasoning");
}

ModelReply OllamaModelClient::parse_response(const nlohmann::json& response) const {
    return chat_completions::reply(response, "reasoning");
}

CompactionReply OllamaModelClient::compact(
    const std::vector<Message>& messages, const std::string& fixed_context,
    const std::vector<ToolDefinition>& tools,
    int max_output_tokens, nlohmann::json context) const {
    using Json = nlohmann::json;
    validate_messages(messages);
    Json input = Json::array();
    std::vector<Message> sources;
    // 本地压缩接口不读取 instructions，背景须显式作为输入资料发送。
    if (!fixed_context.empty()) {
        input.push_back({{"type", "message"}, {"role", "system"},
                         {"content", fixed_context}});
        sources.push_back({"system", fixed_context});
    }
    // Responses 要求整个请求的 call_id 唯一；旧轮次可以复用模型生成的编号。
    std::map<std::string, std::string> calls;
    for (const auto& message : messages) {
        if (message.role == "tool") {
            input.push_back({{"type", "function_call_output"},
                {"call_id", calls.at(message.tool_call_id)}, {"output", message.content}});
            sources.push_back({"tool", message.content, {}, calls.at(message.tool_call_id)});
            continue;
        }
        if (!message.reasoning.empty()) {
            input.push_back({{"type", "reasoning"},
                {"summary", Json::array({{{"type", "summary_text"},
                                         {"text", message.reasoning}}})}});
            sources.push_back({"assistant", {}, {}, {}, message.reasoning});
        }
        if (!message.content.empty()) {
            input.push_back({{"type", "message"}, {"role", message.role},
                             {"content", message.content}});
            sources.push_back({message.role, message.content});
        }
        for (const auto& call : message.tool_calls) {
            const auto prefix = call.name == "ollama_compaction_summary"
                                    ? "call_ollama_compaction_" : "call_context_";
            const auto id = prefix + std::to_string(input.size());
            calls[call.id] = id;
            input.push_back({{"type", "function_call"}, {"call_id", id},
                            {"name", call.name}, {"arguments", call.arguments}});
            sources.push_back({"assistant", {},
                {{id, call.name, Json::parse(call.arguments).dump()}}});
        }
    }
    Json document{{"model", config_.name}, {"input", std::move(input)}};
    if (max_output_tokens > 0) document["max_output_tokens"] = max_output_tokens;
    for (const auto& tool : tools)
        document["tools"].push_back({{"type", "function"}, {"name", tool.name},
            {"description", tool.description}, {"parameters", Json::parse(tool.parameters)}});
    CompactionReply result;
    perform(document, config_.base_url + "/responses/compact", std::move(context),
            [&](const Json& response, std::chrono::milliseconds elapsed) {
        const auto& output = response.at("output");
        if (!output.is_array() || output.size() != 1 || output[0].at("type") != "compaction")
            throw std::runtime_error("Ollama 返回了无效的压缩结果，原上下文保留。");
        const auto payload = Json::parse(output[0].at("encrypted_content").get<std::string>());
        const auto summary = payload.at("summary").get<std::string>();
        if (payload.at("type") != "ollama_compaction" || payload.at("version") != 1 ||
            summary.find_first_not_of(" \t\r\n") == std::string::npos ||
            summary.rfind("Compaction warning:", 0) == 0 ||
            (!payload.at("retained").is_null() && !payload.at("retained").is_array()))
            throw std::runtime_error("Ollama 压缩结果无效或遗漏了原始资料，原上下文保留。");
        const auto id = "call_ollama_compaction_" +
            std::to_string(std::hash<std::string>{}(payload.dump()));
        result.messages.push_back({"assistant", {},
            {{id, "ollama_compaction_summary", R"({"version":1})"}}});
        result.messages.push_back({"tool", summary, {}, id});
        std::size_t source_index = 0;
        for (const auto& item : payload.at("retained")) {
            if ((item.contains("images") && !item["images"].empty()) ||
                !item.value("tool_name", std::string{}).empty())
                throw std::runtime_error("Ollama 返回了不属于原上下文的资料。");
            Message message{item.at("role").get<std::string>(),
                            item.at("content").get<std::string>()};
            message.reasoning = item.value("thinking", std::string{});
            message.tool_call_id = item.value("tool_call_id", std::string{});
            if (item.contains("tool_calls")) for (const auto& call : item.at("tool_calls")) {
                const auto& function = call.at("function");
                message.tool_calls.push_back({call.at("id").get<std::string>(),
                    function.at("name").get<std::string>(), function.at("arguments").dump()});
            }
            while (source_index < sources.size() &&
                   Json(sources[source_index]) != Json(message)) ++source_index;
            if (source_index == sources.size())
                throw std::runtime_error("Ollama 修改或重排了需要原样保留的资料，原上下文保留。");
            const bool background = !fixed_context.empty() && source_index == 0;
            ++source_index;
            // 固定背景始终由 Agent 注入，不能复制到压缩后的历史。
            if (background) continue;
            // Responses 将同批调用拆成多个项目；Chat Completions 需要一条 assistant。
            if (!message.tool_calls.empty() && !result.messages.back().tool_calls.empty() &&
                result.messages.back().role == "assistant") {
                auto& batch = result.messages.back().tool_calls;
                batch.insert(batch.end(), message.tool_calls.begin(), message.tool_calls.end());
            } else {
                result.messages.push_back(std::move(message));
            }
        }
        validate_messages(result.messages);
        result.usage.elapsed = elapsed;
        if (response.contains("usage") && response["usage"].is_object()) {
            const auto& usage = response["usage"];
            if (usage.contains("input_tokens") && usage["input_tokens"].is_number_integer() &&
                usage["input_tokens"] >= 0)
                result.usage.prompt_tokens = usage["input_tokens"].get<std::uint64_t>();
            if (usage.contains("output_tokens") && usage["output_tokens"].is_number_integer() &&
                usage["output_tokens"] >= 0)
                result.usage.completion_tokens = usage["output_tokens"].get<std::uint64_t>();
        }
    });
    return result;
}

}  // namespace coctrpg::ai
