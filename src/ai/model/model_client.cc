#include "coctrpg/model_client.h"
#include "ai/model/protocol/chat_completion_stream.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <exception>
#include <limits>
#include <memory>
#include <stdexcept>
#include <set>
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
    ChatCompletionStream* stream = nullptr;
    std::exception_ptr error;
    RequestControl* control = nullptr;
};

std::size_t receive_body(char* data, std::size_t size, std::size_t count,
                         void* context) noexcept {
    auto& response = *static_cast<ResponseBuffer*>(context);
    if (response.control && response.control->cancelled()) return 0;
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
        if (response.stream) response.stream->append(data, bytes);
    } catch (...) {
        response.error = std::current_exception();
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

}  // namespace

void RequestControl::cancel() {
    cancelled_ = true;
    changed_.notify_all();
}

void RequestControl::deliver(const std::string& text) {
    if (text.empty()) return;
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [&] { return cancelled() || text_.empty(); });
    if (cancelled()) return;
    text_ = text;
    changed_.wait(lock, [&] { return cancelled() || text_.empty(); });
}

std::string RequestControl::take() {
    std::lock_guard<std::mutex> lock(mutex_);
    auto text = std::move(text_);
    text_.clear();
    changed_.notify_all();
    return text;
}

void to_json(Json& value, const Message& message) {
    value = {{"role", message.role}, {"content", message.content},
             {"tool_call_id", message.tool_call_id}, {"reasoning", message.reasoning},
             {"response_items", message.response_items},
             {"context_key", message.context_key},
             {"tool_calls", Json::array()}};
    for (const auto& call : message.tool_calls)
        value["tool_calls"].push_back(
            {{"id", call.id}, {"name", call.name}, {"arguments", call.arguments}});
}

void from_json(const Json& value, Message& message) {
    message = {value.at("role").get<std::string>(), value.at("content").get<std::string>()};
    message.tool_call_id = value.at("tool_call_id").get<std::string>();
    message.reasoning = value.at("reasoning").get<std::string>();
    message.response_items = value.value("response_items", Json::array());
    message.context_key = value.value("context_key", std::string{});
    if (!message.response_items.is_array())
        throw std::invalid_argument("AI 历史的 Responses 项目必须是数组。");
    if (!value.at("tool_calls").is_array())
        throw std::invalid_argument("AI 历史的工具调用必须是数组。");
    for (const auto& call : value.at("tool_calls"))
        message.tool_calls.push_back({call.at("id").get<std::string>(),
            call.at("name").get<std::string>(), call.at("arguments").get<std::string>()});
}

void validate_messages(const std::vector<Message>& messages) {
    std::set<std::string> pending;
    for (const auto& message : messages) {
        if (message.role == "tool") {
            if (!message.tool_calls.empty() || pending.erase(message.tool_call_id) != 1)
                throw std::invalid_argument("AI 历史有未配对的工具结果。");
        } else {
            if (!pending.empty() || !message.tool_call_id.empty() ||
                (message.role != "assistant" && message.role != "user" &&
                 message.role != "system") ||
                (!message.tool_calls.empty() && message.role != "assistant"))
                throw std::invalid_argument("AI 历史有不完整的工具协议或无效身份。");
            for (const auto& call : message.tool_calls) {
                if (call.id.empty() || call.name.empty() ||
                    !pending.insert(call.id).second)
                    throw std::invalid_argument("AI 历史的工具调用无效。");
            }
        }
    }
    if (!pending.empty())
        throw std::invalid_argument("AI 历史有尚未完成的工具调用。");
}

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
    if ((!config_.api_key.empty() &&
         config_.api_key.find_first_not_of(" \t\r\n") == std::string::npos) ||
        config_.api_key.find_first_of("\r\n") != std::string::npos) {
        throw std::invalid_argument("模型 API 密钥格式无效。");
    }
    if (config_.timeout_seconds < 1 || config_.timeout_seconds > 600) {
        throw std::invalid_argument("模型超时须在 1 至 600 秒之间。");
    }
    if (config_.reasoning_effort.empty()) config_.reasoning_effort = "high";
    if (config_.reasoning_effort != "none" && config_.reasoning_effort != "low" &&
        config_.reasoning_effort != "medium" && config_.reasoning_effort != "high" &&
        config_.reasoning_effort != "xhigh" && config_.reasoning_effort != "off") {
        throw std::invalid_argument("模型 reasoning_effort 须为 low、medium、high、xhigh 或 off（兼容 none）。");
    }
    if (config_.thinking_budget && *config_.thinking_budget < -1) {
        throw std::invalid_argument("模型 thinking_budget 须为非负整数或 -1（不设上限）。");
    }
}

ModelReply ModelClient::complete(const std::vector<Message>& messages,
                                const std::vector<ToolDefinition>& tools,
                                int max_output_tokens, Json context,
                                std::shared_ptr<RequestControl> control,
                                bool allow_tools) const {
    ModelReply reply;
    auto document = make_request(messages, tools, max_output_tokens);
    // 收束只禁用调用，保留同一份工具定义，避免改写模型输入的开头。
    if (!allow_tools) document["tool_choice"] = "none";
    perform(document, request_url(), std::move(context),
            [&](const Json& response, std::chrono::milliseconds elapsed) {
                reply = parse_response(response);
                reply.elapsed = elapsed;
            }, std::move(control));
    return reply;
}

CompactionReply ModelClient::compact(const std::vector<Message>&,
                                    const std::string&,
                                    const std::string&,
                                    const std::vector<ToolDefinition>&, int, Json,
                                    std::shared_ptr<RequestControl>) const {
    throw std::runtime_error("当前模型后端尚未接入上下文压缩，原上下文保留。");
}

void ModelClient::perform(
    const Json& document, const std::string& url, Json context,
    const std::function<void(const Json&, std::chrono::milliseconds)>& consume,
    std::shared_ptr<RequestControl> control) const {
    Recorder::Scope scope(std::move(context));
    static const auto runtime = std::make_shared<CurlRuntime>();
    const auto request_runtime = runtime;  // 后台 HTTP 在退出时仍持有全局初始化状态。
    CurlHandle handle(curl_easy_init(), curl_easy_cleanup);
    if (!handle) {
        throw std::runtime_error("无法创建 HTTP 请求。");
    }

    const auto request = document.dump();

    CurlHeaders headers(nullptr, curl_slist_free_all);
    std::vector<std::string> request_headers{"Content-Type: application/json"};
    if (!config_.api_key.empty()) {
        request_headers.push_back("Authorization: Bearer " + config_.api_key);
    }
    for (const auto& header : request_headers) {
        auto* next = curl_slist_append(headers.get(), header.c_str());
        if (!next) {
            throw std::runtime_error("无法创建 HTTP 请求头。");
        }
        headers.release();
        headers.reset(next);
    }
    ResponseBuffer response;
    response.control = control.get();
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
    if (control) {
        check_curl(curl_easy_setopt(handle.get(), CURLOPT_NOPROGRESS, 0L));
        check_curl(curl_easy_setopt(handle.get(), CURLOPT_XFERINFODATA, control.get()));
        check_curl(curl_easy_setopt(handle.get(), CURLOPT_XFERINFOFUNCTION,
            +[](void* value, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
                return static_cast<RequestControl*>(value)->cancelled() ? 1 : 0;
            }));
    }

    static std::atomic<std::uint64_t> next_request{0};
    const auto request_id = std::to_string(++next_request);
    ChatCompletionStream stream([&](const Json& progress) {
        auto data = progress;
        if (control && progress.contains("text_delta"))
            control->deliver(progress.at("text_delta").get<std::string>());
        data.erase("text_delta");
        data["request_id"] = request_id;
        record(records_, "model_activity", std::move(data));
    }, url.size() >= 10 && url.compare(url.size() - 10, 10, "/responses") == 0);
    if (document.value("stream", false)) response.stream = &stream;
    record(records_, "http_started", {{"request_id", request_id}, {"url", url},
           {"model", config_.name}, {"request", document}, {"pricing", config_.pricing}});
    const auto start = std::chrono::steady_clock::now();
    const auto result = curl_easy_perform(handle.get());
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    long status = 0;
    const auto info_result = curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
    auto parsed = stream.seen() ? stream.snapshot() : Json::parse(response.body, nullptr, false);
    Json details{{"request_id", request_id}, {"model", config_.name}, {"http_status", status},
                 {"elapsed_us", std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - start).count()},
                 {"raw_response", response.body},
                 {"usage", parsed.is_object() ? parsed.value("usage", Json{}) : Json{}},
                 {"pricing", config_.pricing}};
    if (parsed.is_object() && parsed.contains("choices")) details["choices"] = parsed["choices"];
    if (stream.seen()) details["assembled_response"] = parsed;
    try {
    if (control && control->cancelled()) throw std::runtime_error("模型请求已打断。");
    if (response.too_large) throw std::runtime_error("模型响应超过 8 MiB，已停止接收。");
    if (response.error) std::rethrow_exception(response.error);
    check_curl(result);
    check_curl(info_result);
    if (stream.seen()) {
        parsed = stream.finish();
        details["assembled_response"] = parsed;
        details["usage"] = parsed.value("usage", Json{});
        details["choices"] = parsed.value("choices", Json::array());
    }
    const auto detail = redact_key(error_message(parsed), config_.api_key);
    if (status < 200 || status >= 300) {
        throw std::runtime_error("模型请求返回 HTTP " + std::to_string(status) +
                                 (detail.empty() ? "。" : "：" + detail));
    }
    if (parsed.is_object() && parsed.contains("error")) {
        throw std::runtime_error("模型服务返回错误" +
                                 (detail.empty() ? std::string("。") : "：" + detail));
    }
    consume(parsed, elapsed);
    details["status"] = "ok";
    record(records_, "http_completed", std::move(details));
    } catch (const std::exception& error) {
        details["status"] = control && control->cancelled() ? "interrupted" : "error";
        details["error"] = error.what();
        record(records_, "http_completed", std::move(details));
        throw;
    }
}

nlohmann::json ModelClient::identity() const {
    return {{"model", config_.name}, {"base_url", config_.base_url}};
}

}  // namespace coctrpg::ai
