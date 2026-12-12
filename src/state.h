#pragma once

#include "coctrpg/record.h"

#include <stdexcept>

namespace coctrpg {
namespace state {
inline void require(bool value, const char* message = "存档字段或关联无效。") {
    if (!value) throw std::invalid_argument(message);
}
inline std::uint64_t integer(const nlohmann::json& value) {
    require(value.is_number_integer() && value >= 0);
    return value.get<std::uint64_t>();
}
inline bool text(const std::string& value) {
    return value.find_first_not_of(" \t\r\n") != std::string::npos;
}
}
}
