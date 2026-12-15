#pragma once

#include <nlohmann/json.hpp>
#include <atomic>
#include <functional>
#include <string>

namespace coctrpg::ai::opencode {
using Json = nlohmann::json;
struct Options {
    std::string url = "http://127.0.0.1:4096";
    std::string directory;
    std::string password_env = "OPENCODE_SERVER_PASSWORD";
    Json model;
    int timeout_ms = 5000;
    int turn_timeout_ms = 600000;
    explicit Options(const Json&);
};
std::string identifier(const std::string& prefix);
std::string escape(const std::string&);
// 所有 I/O 都可取消；SSE 只解析完整帧，断开的半帧由持久日志补齐。
class Transport {
public:
    explicit Transport(Options options) : options_(std::move(options)) {}
    Json request(const std::string& method, const std::string& path,
                 const Json& body = nullptr, const std::atomic<bool>* stop = nullptr) const;
    void events(const std::string& path, const std::function<void(Json)>&,
                const std::atomic<bool>& stop, int timeout_ms,
                const std::function<void()>& opened = {}) const;
private:
    Options options_;
};
}
