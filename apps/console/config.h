#pragma once

#include "coctrpg/game.h"

#include <filesystem>

namespace coctrpg::console {

GameConfig load_config(const std::filesystem::path& path);

}  // namespace coctrpg::console
