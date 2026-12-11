#pragma once

#include "coctrpg/game.h"

#include <filesystem>

namespace coctrpg::console {

GameConfig load_config(const std::filesystem::path& path);
std::string load_case_prompt(const std::filesystem::path& config_path,
                             const std::string& case_name);

}  // namespace coctrpg::console
