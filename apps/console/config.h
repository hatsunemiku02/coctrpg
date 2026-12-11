#pragma once

#include "coctrpg/model.h"

#include <filesystem>

namespace coctrpg::console {

AgentConfig load_config(const std::filesystem::path& path);

}  // namespace coctrpg::console
