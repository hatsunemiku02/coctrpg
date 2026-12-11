#pragma once

#include "coctrpg/chat.h"

#include <string>
#include <vector>

namespace coctrpg {

struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments;
};

struct ToolDefinition {
    std::string name;
    std::string description;
    std::string parameters;
};

struct ToolContext {
    std::string actor;
    GroupId group = 0;
    std::uint64_t turn = 0;
};

// 模型协议只认识工具定义和结构化结果，不认识跑团业务。
class FunctionTools {
public:
    virtual ~FunctionTools() = default;
    virtual std::vector<ToolDefinition> definitions() const = 0;
    virtual std::string execute(const ToolContext& context, const ToolCall& call) = 0;
    virtual std::string context(const std::string&, GroupId) const { return {}; }
};

}  // namespace coctrpg
