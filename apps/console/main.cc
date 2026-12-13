#include "console.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char* argv[]) {
    try {
        bool local = false;
        bool debug = false;
        std::filesystem::path config_path;
        std::vector<std::string> startup_commands;
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            if (argument == "--help" || argument == "-h") {
                coctrpg::console::Console::print_help();
                return 0;
            }
            if (argument == "--local") {
                local = true;
            } else if (argument == "--debug") {
                debug = true;
            } else if (argument == "--config" && index + 1 < argc) {
                config_path = argv[++index];
            } else if (argument == "--command" && index + 1 < argc) {
                startup_commands.emplace_back(argv[++index]);
            } else {
                throw std::runtime_error("无效参数：" + argument);
            }
        }
        if (local && !config_path.empty()) {
            throw std::invalid_argument("--local 与 --config 不能同时使用。");
        }
        if (config_path.empty()) {
            config_path = "config/qwen4.json";
        }
        coctrpg::console::Console console(local, config_path, debug);
        console.run(startup_commands);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "启动失败：" << error.what() << "\n";
        return 1;
    }
}
