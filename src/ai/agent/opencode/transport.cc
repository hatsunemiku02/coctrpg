#include "ai/agent/opencode/transport.h"
#include <curl/curl.h>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <mutex>
#include <memory>
#include <random>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace coctrpg::ai::opencode {
Options::Options(const Json& value) {
    if (!value.is_object()) throw std::invalid_argument("OpenCode runtime_options 必须是对象。");
    url = value.value("url", url);
    directory = value.value("directory", std::string{});
    password_env = value.value("password_env", password_env);
    model = value.value("model", Json{});
    timeout_ms = value.value("timeout_ms", timeout_ms);
    turn_timeout_ms = value.value("turn_timeout_ms", turn_timeout_ms);
    while (!url.empty() && url.back() == '/') url.pop_back();
    // 第一版使用同机回环 MCP 桥，外部 OpenCode 服务无法访问此桥。
    if (!std::regex_match(url, std::regex(R"(http://(localhost|127\.0\.0\.1)(:[0-9]{1,5})?)")))
        throw std::invalid_argument("OpenCode url 必须是本机 http 回环地址。");
    if (directory.empty() || !std::filesystem::path(directory).is_absolute() || timeout_ms < 100 || timeout_ms > 60000 ||
        turn_timeout_ms < timeout_ms || turn_timeout_ms > 3600000)
        throw std::invalid_argument("OpenCode 须配置绝对 directory 和合法超时时间。");
    if (!model.is_null() && (!model.is_object() || !model.contains("id") ||
        !model.at("id").is_string() || model.at("id").get<std::string>().empty() ||
        !model.contains("providerID") || !model.at("providerID").is_string() ||
        model.at("providerID").get<std::string>().empty()))
        throw std::invalid_argument("OpenCode model 须包含 id 和 providerID。");
}

std::string identifier(const std::string& prefix) {
    static std::mutex lock;
    static std::random_device random;
    std::lock_guard<std::mutex> guard(lock);
    std::ostringstream out;
    out << prefix << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) out << std::setw(8) << random();
    return out.str();
}
std::string escape(const std::string& value) {
    std::ostringstream out;
    for (unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out << c;
        else out << '%' << std::uppercase << std::hex << std::setw(2) << std::setfill('0') << int(c);
    }
    return out.str();
}
namespace {
struct Transfer {
    std::string text;
    std::string frame;
    std::function<void(Json)> event;
    std::exception_ptr error;
    const std::atomic<bool>* stop;
    std::function<void()> opened;
    bool headers_ok = false;
};
size_t header(char* bytes, size_t size, size_t count, void* pointer) {
    auto& t = *static_cast<Transfer*>(pointer);
    const std::string line(bytes, size * count);
    if (line.rfind("HTTP/", 0) == 0) t.headers_ok = line.find(" 200 ") != std::string::npos;
    if ((line == "\r\n" || line == "\n") && t.headers_ok && t.opened) t.opened();
    return size * count;
}
size_t receive(char* bytes, size_t size, size_t count, void* pointer) {
    auto& t = *static_cast<Transfer*>(pointer);
    const auto n = size * count;
    try {
        if (t.stop && t.stop->load()) return 0;
        t.text.append(bytes, n);
        if (t.text.size() > 32 * 1024 * 1024) throw std::runtime_error("OpenCode 响应过大。");
        if (!t.event) return n;
        for (;;) {
            const auto end = t.text.find('\n');
            if (end == std::string::npos) break;
            auto line = t.text.substr(0, end);
            t.text.erase(0, end + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) {
                if (!t.frame.empty()) t.event(Json::parse(t.frame));
                t.frame.clear();
            } else if (line.rfind("data:", 0) == 0) {
                if (!t.frame.empty()) t.frame += '\n';
                t.frame += line.substr(line.size() > 5 && line[5] == ' ' ? 6 : 5);
            }
        }
        return n;
    } catch (...) { t.error = std::current_exception(); return 0; }
}
int progress(void* pointer, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto stop = static_cast<const std::atomic<bool>*>(pointer);
    return stop && stop->load() ? 1 : 0;
}
void perform(const Options& options, const std::string& method, const std::string& path,
             const Json& body, Transfer& transfer, int timeout) {
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init != CURLE_OK) throw std::runtime_error("curl 初始化失败。");
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) throw std::runtime_error("curl 创建失败。");
    const auto url = options.url + path;
    const auto payload = body.is_null() ? std::string{} : body.dump();
    curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, transfer.event ? "Accept: text/event-stream" : "Accept: application/json");
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> owned(headers, curl_slist_free_all);
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, method.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, long(options.timeout_ms));
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, long(timeout));
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, transfer.stop);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, header);
    curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &transfer);
    if (!body.is_null()) curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, payload.c_str());
    std::string credential;
    if (!options.password_env.empty()) {
        const auto password = std::getenv(options.password_env.c_str());
        if (password && *password) {
            credential = std::string("opencode:") + password;
            curl_easy_setopt(curl.get(), CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
            curl_easy_setopt(curl.get(), CURLOPT_USERPWD, credential.c_str());
        }
    }
    const auto result = curl_easy_perform(curl.get());
    if (transfer.error) std::rethrow_exception(transfer.error);
    if (transfer.stop && transfer.stop->load()) return;
    if (result != CURLE_OK && !(transfer.event && result == CURLE_OPERATION_TIMEDOUT))
        throw std::runtime_error(std::string("OpenCode 网络请求失败：") + curl_easy_strerror(result));
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status < 200 || status >= 300)
        throw std::runtime_error("OpenCode HTTP " + std::to_string(status) + " (" + method + " " + path + ")");
}
}
Json Transport::request(const std::string& method, const std::string& path,
                        const Json& body, const std::atomic<bool>* stop) const {
    Transfer t{{}, {}, {}, {}, stop, {}};
    perform(options_, method, path, body, t, options_.timeout_ms);
    if (t.text.empty()) return nullptr;
    auto value = Json::parse(t.text);
    return value.is_object() && value.contains("data") ? value.at("data") : value;
}
void Transport::events(const std::string& path, const std::function<void(Json)>& consume,
                       const std::atomic<bool>& stop, int timeout, const std::function<void()>& opened) const {
    Transfer t{{}, {}, consume, {}, &stop, opened};
    perform(options_, "GET", path, nullptr, t, timeout);
}
}
