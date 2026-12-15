#pragma once
#include "coctrpg/function_tools.h"
#include "ai/agent/opencode/transport.h"
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace coctrpg::ai::opencode {
struct Invocation {
    ToolCall call;
    std::uint64_t turn = 0;
    std::optional<std::string> result;
    std::uint64_t minimum_poll = 0;
};
// 只保存协议状态；MCP 请求线程没有游戏对象或执行权限。
struct Mailbox {
    std::mutex mutex;
    std::condition_variable changed;
    bool active = false;
    std::uint64_t turn = 0;
    std::uint64_t started_poll = 0;
    std::uint64_t synced_poll = 0;
    std::map<std::string, std::shared_ptr<Invocation>> ledger;
    std::deque<std::shared_ptr<Invocation>> pending;
    void cancel();
};
class McpBridge {
public:
    explicit McpBridge(std::vector<ToolDefinition> definitions);
    ~McpBridge();
    McpBridge(const McpBridge&) = delete;
    std::string url() const;
    const std::string& token() const;
    void bind(const std::string& session, std::shared_ptr<Mailbox>);
    void unbind(const std::string& session);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread listener_;
};
}
