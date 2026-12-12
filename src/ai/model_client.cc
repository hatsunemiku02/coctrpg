#include "ai/model_client.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <utility>

namespace coctrpg::ai {
namespace {

using Json = nlohmann::json;
using CurlHandle = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using CurlHeaders = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;
constexpr std::size_t kMaxResponseBytes = 8 * 1024 * 1024;

class CurlRuntime {
public:
    CurlRuntime() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            throw std::runtime_error("无法初始化 HTTP 库。");
        }
    }
    ~CurlRuntime() { curl_global_cleanup(); }
};

struct ResponseBuffer {
    std::string body;
    bool too_large = false;
};

std::size_t receive_body(char* data, std::size_t size, std::size_t count,
                         void* context) noexcept {
    auto& response = *static_cast<ResponseBuffer*>(context);
    if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
        return 0;
    }
    const auto bytes = size * count;
    if (bytes > kMaxResponseBytes - response.body.size()) {
        response.too_large = true;
        return 0;
    }
    try {
        response.body.append(data, bytes);
    } catch (...) {
        return 0;
    }
    return bytes;
}

void check_curl(CURLcode code) {
    if (code != CURLE_OK) {
        throw std::runtime_error(std::string("HTTP 请求失败：") +
                                 curl_easy_strerror(code));
    }
}

std::string error_message(const Json& response) {
    if (!response.is_object() || !response.contains("error")) {
        return {};
    }
    const auto& error = response["error"];
    if (error.is_string()) {
        return error.get<std::string>();
    }
    if (error.is_object() && error.contains("message") &&
        error["message"].is_string()) {
        return error["message"].get<std::string>();
    }
    return {};
}

std::string redact_key(std::string text, const std::string& key) {
    if (key.empty()) return text;
    std::size_t position = 0;
    while ((position = text.find(key, position)) != std::string::npos) {
        text.replace(position, key.size(), "[redacted]");
        position += 10;
    }
    return text.substr(0, 500);
}

std::optional<std::uint64_t> token_count(const Json& usage, const char* field) {
    if (!usage.is_object() || !usage.contains(field)) {
        return std::nullopt;
    }
    const auto& value = usage[field];
    if (value.is_number_unsigned()) {
        return value.get<std::uint64_t>();
    }
    if (value.is_number_integer() && value.get<std::int64_t>() >= 0) {
        return static_cast<std::uint64_t>(value.get<std::int64_t>());
    }
    return std::nullopt;
}

ModelReply parse_reply(const Json& response) {
    if (response.is_discarded()) {
        throw std::runtime_error("模型响应不是有效 JSON。");
    }
    if (!response.is_object() || !response.contains("choices") ||
        !response["choices"].is_array() || response["choices"].empty()) {
        throw std::runtime_error("模型响应缺少有效的 choices。");
    }
    const auto& choice = response["choices"][0];
    if (!choice.is_object() || !choice.contains("message") ||
        !choice["message"].is_object()) {
        throw std::runtime_error("模型响应缺少有效的 message。");
    }
    const auto& message = choice["message"];
    if (choice.contains("finish_reason") && choice["finish_reason"].is_string()) {
        const auto reason = choice["finish_reason"].get<std::string>();
        if (reason == "length") {
            throw std::runtime_error("模型回复被长度上限截断，未保存 AI 回复。");
        }
        if (reason == "content_filter") {
            throw std::runtime_error("模型服务未提供本轮回复（content_filter）。");
        }
    }
    ModelReply reply;
    if (message.contains("tool_calls") && !message["tool_calls"].is_null()) {
        if (!message["tool_calls"].is_array()) {
            throw std::runtime_error("模型 tool_calls 必须是数组。");
        }
        std::set<std::string> ids;
        for (const auto& call : message["tool_calls"]) {
            if (!call.is_object() || !call.contains("id") || !call["id"].is_string() ||
                call["id"].get_ref<const std::string&>().empty() ||
                call.value("type", Json{}) != "function" ||
                !call.contains("function") || !call["function"].is_object()) {
                throw std::runtime_error("模型工具请求缺少有效的 id/type/function。");
            }
            const auto& function = call["function"];
            if (!function.contains("name") || !function["name"].is_string() ||
                function["name"].get_ref<const std::string&>().empty() ||
                !function.contains("arguments") || !function["arguments"].is_string()) {
                throw std::runtime_error("模型工具请求缺少有效的 name/arguments。");
            }
            const auto id = call["id"].get<std::string>();
            if (!ids.insert(id).second) {
                throw std::runtime_error("同批模型工具请求的 id 重复。");
            }
            reply.tool_calls.push_back({id, function["name"].get<std::string>(),
                                       function["arguments"].get<std::string>()});
        }
    }
    if (message.contains("content") && message["content"].is_string()) {
        reply.text = message["content"].get<std::string>();
    } else if (reply.tool_calls.empty() ||
               (message.contains("content") && !message["content"].is_null())) {
        throw std::runtime_error("模型响应缺少文字回复。");
    }
    if (reply.tool_calls.empty() &&
        reply.text.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::runtime_error("模型返回了空回复。");
    }
    if (response.contains("usage")) {
        reply.prompt_tokens = token_count(response["usage"], "prompt_tokens");
        reply.completion_tokens = token_count(response["usage"], "completion_tokens");
    }
    return reply;
}

}  // namespace

ModelClient::ModelClient(ModelConfig config, Records records)
    : config_(std::move(config)), records_(std::move(records)) {
    if (records_) records_->protect(config_.api_key);
    while (!config_.base_url.empty() && config_.base_url.back() == '/') {
        config_.base_url.pop_back();
    }
    if ((config_.base_url.rfind("https://", 0) != 0 &&
         config_.base_url.rfind("http://", 0) != 0) ||
        config_.base_url.find_first_of(" \t\r\n?#") != std::string::npos) {
        throw std::invalid_argument("模型 base_url 必须是 HTTP 或 HTTPS 接口根地址。");
    }
    if (config_.name.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument("请在配置中填写 model.name。");
    }
    if (config_.api_key.find_first_not_of(" \t\r\n") == std::string::npos ||
        config_.api_key.find_first_of("\r\n") != std::string::npos) {
        throw std::invalid_argument("模型 API 密钥为空或格式无效。");
    }
    if (config_.timeout_seconds < 1 || config_.timeout_seconds > 600) {
        throw std::invalid_argument("模型超时须在 1 至 600 秒之间。");
    }
}

ModelReply ModelClient::complete(const std::vector<Message>& messages,
                                const std::vector<ToolDefinition>& tools,
                                int max_output_tokens, Json context) const {
    Recorder::Scope scope(std::move(context));
    static const auto runtime = std::make_shared<CurlRuntime>();
    const auto request_runtime = runtime;  // 后台 HTTP 在退出时仍持有全局初始化状态。
    CurlHandle handle(curl_easy_init(), curl_easy_cleanup);
    if (!handle) {
        throw std::runtime_error("无法创建 HTTP 请求。");
    }

    Json request_messages = Json::array();
    for (const auto& message : messages) {
        Json entry{{"role", message.role}, {"content", message.content}};
        if (!message.tool_calls.empty()) {
            entry["tool_calls"] = Json::array();
            if (message.content.empty()) {
                entry["content"] = nullptr;
            }
            for (const auto& call : message.tool_calls) {
                entry["tool_calls"].push_back(
                    {{"id", call.id}, {"type", "function"},
                     {"function", {{"name", call.name}, {"arguments", call.arguments}}}});
            }
        }
        if (!message.tool_call_id.empty()) {
            entry["tool_call_id"] = message.tool_call_id;
        }
        request_messages.push_back(std::move(entry));
    }
    Json document{{"model", config_.name}, {"messages", std::move(request_messages)},
                  {"stream", false}};
    if (max_output_tokens > 0) {
        document["max_tokens"] = max_output_tokens;
    }
    if (!tools.empty()) {
        document["tools"] = Json::array();
        for (const auto& tool : tools) {
            document["tools"].push_back(
                {{"type", "function"},
                 {"function", {{"name", tool.name}, {"description", tool.description},
                               {"parameters", Json::parse(tool.parameters)}}}});
        }
        document["tool_choice"] = "auto";
    }
    const auto request = document.dump();
    const auto url = config_.base_url + "/chat/completions";

    CurlHeaders headers(nullptr, curl_slist_free_all);
    for (const auto& header : {std::string("Content-Type: application/json"),
                              std::string("Authorization: Bearer ") + config_.api_key}) {
        auto* next = curl_slist_append(headers.get(), header.c_str());
        if (!next) {
            throw std::runtime_error("无法创建 HTTP 请求头。");
        }
        headers.release();
        headers.reset(next);
    }
    ResponseBuffer response;
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_URL, url.c_str()));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_HTTPHEADER, headers.get()));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, request.c_str()));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE_LARGE,
                               static_cast<curl_off_t>(request.size())));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, receive_body));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_WRITEDATA, &response));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_CONNECTTIMEOUT,
                               static_cast<long>(std::min(10, config_.timeout_seconds))));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT,
                               static_cast<long>(config_.timeout_seconds)));
    check_curl(curl_easy_setopt(handle.get(), CURLOPT_NOSIGNAL, 1L));

    static std::atomic<std::uint64_t> next_request{0};
    const auto request_id = std::to_string(++next_request);
    record(records_, "http_started", {{"request_id", request_id}, {"url", url},
           {"model", config_.name}, {"request", document}, {"pricing", config_.pricing}});
    const auto start = std::chrono::steady_clock::now();
    const auto result = curl_easy_perform(handle.get());
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    long status = 0;
    const auto info_result = curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
    const auto parsed = Json::parse(response.body, nullptr, false);
    Json details{{"request_id", request_id}, {"model", config_.name}, {"http_status", status},
                 {"elapsed_us", std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - start).count()},
                 {"raw_response", response.body},
                 {"usage", parsed.is_object() ? parsed.value("usage", Json{}) : Json{}},
                 {"pricing", config_.pricing}};
    if (parsed.is_object() && parsed.contains("choices")) details["choices"] = parsed["choices"];
    try {
    if (response.too_large) throw std::runtime_error("模型响应超过 8 MiB，已停止接收。");
    check_curl(result);
    check_curl(info_result);
    const auto detail = redact_key(error_message(parsed), config_.api_key);
    if (status < 200 || status >= 300) {
        throw std::runtime_error("模型请求返回 HTTP " + std::to_string(status) +
                                 (detail.empty() ? "。" : "：" + detail));
    }
    if (parsed.is_object() && parsed.contains("error")) {
        throw std::runtime_error("模型服务返回错误" +
                                 (detail.empty() ? std::string("。") : "：" + detail));
    }
    auto reply = parse_reply(parsed);
    reply.elapsed = elapsed;
    details["status"] = "ok";
    record(records_, "http_completed", std::move(details));
    return reply;
    } catch (const std::exception& error) {
        details["status"] = "error";
        details["error"] = error.what();
        record(records_, "http_completed", std::move(details));
        throw;
    }
}

nlohmann::json ModelClient::identity() const {
    return {{"model", config_.name}, {"base_url", config_.base_url}};
}

}  // namespace coctrpg::ai
