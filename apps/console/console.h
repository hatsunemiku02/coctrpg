#pragma once

#include "coctrpg/game.h"

#include <filesystem>
#include <optional>
#include <string>
#include <set>
#include <vector>

namespace coctrpg::console {

class Input;

// 控制台入口：把终端指令转换为模块调用，并显示执行结果。
// 游戏状态由 Game 及其装配的模块持有。
class Console {
public:
    Console(bool local, const std::filesystem::path& config_path, bool debug = false);

    static void print_help();
    void run(const std::vector<std::string>& startup_commands = {});

private:
    void start();
    void save(const std::filesystem::path& directory);
    void load(const std::filesystem::path& directory);
    void reply(const std::string& id, const std::string& extra_prompt = {});
    std::vector<ResponseEvent> poll_responses(Input* terminal = nullptr);
    std::vector<ResponseEvent> wait_responses();
    void send(const std::string& text);
    std::optional<RobotReply> send_tool_command(const std::string& text);
    void tool_command(const std::string& text);
    void combat_command(const std::vector<std::string>& args);
    void rules_command(const std::vector<std::string>& args);
    void progress_command(const std::vector<std::string>& args);
    bool command(const std::vector<std::string>& args);
    void set_debug(bool enabled);

    Records records_;
    std::unique_ptr<Game> game_;
    bool local_;
    std::filesystem::path config_path_;
    std::string actor_;
    GroupId group_;
    std::set<std::uint64_t> shown_approvals_;
    bool debug_ = false;
};

}  // namespace coctrpg::console
