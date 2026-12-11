#pragma once

#include "coctrpg/game.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace coctrpg::console {

// 控制台入口：把终端指令转换为模块调用，并显示执行结果。
// 游戏状态由 Game 及其装配的模块持有。
class Console {
public:
    Console(bool local, const std::filesystem::path& config_path);

    static void print_help();
    void run();

private:
    void start();
    void reply(const std::string& id, const std::string& extra_prompt = {});
    bool poll_responses();
    void wait_responses();
    void send(const std::string& text);
    std::optional<RobotReply> send_tool_command(const std::string& text);
    void tool_command(const std::string& text);
    void combat_command(const std::vector<std::string>& args);
    void rules_command(const std::vector<std::string>& args);
    void progress_command(const std::vector<std::string>& args);
    bool command(const std::vector<std::string>& args);

    Game game_;
    std::filesystem::path config_path_;
    std::string actor_;
    GroupId group_;
};

}  // namespace coctrpg::console
