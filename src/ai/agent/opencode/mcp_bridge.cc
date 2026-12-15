#include "ai/agent/opencode/mcp_bridge.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace coctrpg::ai::opencode {
namespace {
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket invalid = INVALID_SOCKET;
void close_socket(Socket fd) { closesocket(fd); }
#else
using Socket = int;
constexpr Socket invalid = -1;
void close_socket(Socket fd) { close(fd); }
#endif
struct Connection { Socket fd; ~Connection() { close_socket(fd); } };
void reply(Socket fd, int status, const Json& value) {
    const auto body = value.is_null() ? std::string{} : value.dump();
    const auto text = "HTTP/1.1 " + std::to_string(status) + " Response\r\nContent-Type: application/json\r\n"
        "Connection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    std::size_t sent = 0;
    while (sent < text.size()) {
        const auto n = send(fd, text.data() + sent, int(text.size() - sent), 0);
        if (n <= 0) return;
        sent += std::size_t(n);
    }
}
Json tool_result(const std::string& text) {
    const auto parsed = Json::parse(text, nullptr, false);
    return {{"content", Json::array({{{"type", "text"}, {"text", text}}})},
            {"isError", parsed.is_object() && parsed.value("ok", Json{}) == false}};
}
}
void Mailbox::cancel() {
    std::lock_guard<std::mutex> guard(mutex);
    active = false;
    for (auto& item : ledger)
        if (!item.second->result) item.second->result = Json{{"ok", false}, {"interrupted", true},
            {"skipped", true}, {"error", "本轮已打断，工具未完成。"}}.dump();
    pending.clear();
    changed.notify_all();
}
struct McpBridge::State {
    Socket socket = invalid;
    int port = 0;
    std::atomic<bool> stop{false};
    std::string token = identifier("");
    std::vector<ToolDefinition> definitions;
    std::mutex mutex;
    std::map<std::string, std::shared_ptr<Mailbox>> sessions;

    Json handle(const Json& input) {
        const auto method = input.at("method").get<std::string>();
        if (method == "initialize") return {{"protocolVersion", "2025-03-26"},
            {"capabilities", {{"tools", Json::object()}}},
            {"serverInfo", {{"name", "coctrpg"}, {"version", "1.0"}}}};
        if (method == "ping") return Json::object();
        if (method == "tools/list") {
            Json tools = Json::array();
            for (const auto& d : definitions) tools.push_back({{"name", d.name},
                {"description", d.description}, {"inputSchema", Json::parse(d.parameters)}});
            return {{"tools", tools}};
        }
        if (method != "tools/call") throw std::runtime_error("未知 MCP 方法。");
        const auto& p = input.at("params");
        const auto& meta = p.at("_meta");
        const auto session = meta.at("ai.opencode/sessionID").get<std::string>();
        const auto call_id = meta.at("ai.opencode/callID").get<std::string>();
        const auto name = p.at("name").get<std::string>();
        const auto args = p.value("arguments", Json::object());
        if (call_id.empty() || !args.is_object() || std::none_of(definitions.begin(), definitions.end(),
            [&](const auto& d) { return d.name == name; })) throw std::runtime_error("工具身份或参数无效。");
        std::shared_ptr<Mailbox> mailbox;
        {
            std::lock_guard<std::mutex> guard(mutex);
            const auto it = sessions.find(session);
            if (it == sessions.end()) throw std::runtime_error("此 MCP 桥不属于请求的会话。");
            mailbox = it->second;
        }
        std::unique_lock<std::mutex> lock(mailbox->mutex);
        std::shared_ptr<Invocation> call;
        const auto found = mailbox->ledger.find(call_id);
        if (found != mailbox->ledger.end()) {
            call = found->second;
            if (call->call.name != name || call->call.arguments != args.dump())
                throw std::runtime_error("工具调用 ID 被用于不同参数。");
        } else {
            if (!mailbox->active) throw std::runtime_error("会话没有可执行的游戏回合。");
            call = std::make_shared<Invocation>(Invocation{{call_id, name, args.dump()}, mailbox->turn, {}});
            call->minimum_poll = mailbox->started_poll + 1;
            mailbox->ledger.emplace(call_id, call);
            mailbox->pending.push_back(call);
        }
        // 审批等待由主线程续接。关闭/打断唤醒等待者，重试复用同一 ledger 项。
        while (!call->result && !stop.load()) mailbox->changed.wait_for(lock, std::chrono::milliseconds(100));
        if (!call->result) throw std::runtime_error("MCP 桥已关闭。");
        return tool_result(*call->result);
    }
    void serve(Socket fd) {
        Connection connection{fd};
#ifdef _WIN32
        DWORD timeout = 5000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
        timeval timeout{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        int no_sigpipe = 1;
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe));
#endif
#endif
        Json input;
        try {
            std::string request;
            char bytes[4096];
            auto end = std::string::npos;
            while ((end = request.find("\r\n\r\n")) == std::string::npos) {
                const auto n = recv(fd, bytes, sizeof(bytes), 0);
                if (n <= 0) return;
                request.append(bytes, std::size_t(n));
                if (request.size() > 65536) { reply(fd, 413, nullptr); return; }
            }
            std::istringstream lines(request.substr(0, end));
            std::string method, path, version;
            lines >> method >> path >> version;
            std::string line;
            std::getline(lines, line);
            std::string authorization;
            std::size_t length = 0;
            while (std::getline(lines, line)) {
                const auto colon = line.find(':');
                if (colon == std::string::npos) continue;
                auto key = line.substr(0, colon);
                std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                auto value = line.substr(colon + 1);
                value.erase(0, value.find_first_not_of(" \t"));
                if (!value.empty() && value.back() == '\r') value.pop_back();
                if (key == "authorization") authorization = value;
                if (key == "content-length") length = std::stoul(value);
            }
            if (authorization != "Bearer " + token) { reply(fd, 401, nullptr); return; }
            if (path != "/mcp") { reply(fd, 404, nullptr); return; }
            if (method == "GET" || method == "DELETE") { reply(fd, 405, nullptr); return; }
            if (method != "POST" || length > 1024 * 1024) { reply(fd, 400, nullptr); return; }
            auto body = request.substr(end + 4);
            while (body.size() < length) {
                const auto n = recv(fd, bytes, sizeof(bytes), 0);
                if (n <= 0) return;
                body.append(bytes, std::size_t(n));
            }
            input = Json::parse(body.substr(0, length));
            if (input.at("jsonrpc") != "2.0") throw std::runtime_error("无效 JSON-RPC 版本。");
            if (!input.contains("id")) { reply(fd, 202, nullptr); return; }
            reply(fd, 200, {{"jsonrpc", "2.0"}, {"id", input.at("id")}, {"result", handle(input)}});
        } catch (const std::exception& error) {
            reply(fd, 200, {{"jsonrpc", "2.0"}, {"id", input.is_object() ? input.value("id", Json{}) : Json{}},
                {"error", {{"code", -32602}, {"message", error.what()}}}});
        }
    }
};
McpBridge::McpBridge(std::vector<ToolDefinition> definitions) : state_(std::make_shared<State>()) {
#ifdef _WIN32
    static const auto init = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data); }();
    if (init) throw std::runtime_error("Winsock 初始化失败。");
#endif
    state_->definitions = std::move(definitions);
    state_->socket = socket(AF_INET, SOCK_STREAM, 0);
    if (state_->socket == invalid) throw std::runtime_error("MCP socket 创建失败。");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    if (::bind(state_->socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ||
        listen(state_->socket, 16)) {
        close_socket(state_->socket);
        throw std::runtime_error("MCP 回环端口绑定失败。");
    }
#ifdef _WIN32
    int size = sizeof(address);
#else
    socklen_t size = sizeof(address);
#endif
    getsockname(state_->socket, reinterpret_cast<sockaddr*>(&address), &size);
    state_->port = ntohs(address.sin_port);
    listener_ = std::thread([state = state_] {
        while (!state->stop.load()) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(state->socket, &set);
            timeval timeout{0, 100000};
            if (select(int(state->socket + 1), &set, nullptr, nullptr, &timeout) <= 0) continue;
            const auto fd = accept(state->socket, nullptr, nullptr);
            if (fd != invalid) std::thread([state, fd] { state->serve(fd); }).detach();
        }
    });
}
McpBridge::~McpBridge() {
    state_->stop.store(true);
    if (listener_.joinable()) listener_.join();
    close_socket(state_->socket);
}
std::string McpBridge::url() const { return "http://127.0.0.1:" + std::to_string(state_->port) + "/mcp"; }
const std::string& McpBridge::token() const { return state_->token; }
void McpBridge::bind(const std::string& id, std::shared_ptr<Mailbox> mailbox) {
    std::lock_guard<std::mutex> guard(state_->mutex);
    state_->sessions[id] = std::move(mailbox);
}
void McpBridge::unbind(const std::string& id) {
    std::lock_guard<std::mutex> guard(state_->mutex);
    state_->sessions.erase(id);
}
}
