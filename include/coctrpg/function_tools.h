#pragma once

#include "coctrpg/chat.h"

#include <string>
#include <optional>
#include <vector>

namespace coctrpg {

struct ToolCall {
    // 模型协议中的一次工具调用编号，不是角色卡或其他业务对象的 ID。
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
    // 程序注入的聊天参与者身份，不能作为角色卡 ID 使用。
    std::string actor;
    GroupId group = 0;
    std::uint64_t turn = 0;
};

// 审批只接收可展示的请求摘要，不接收资料正文。
class FunctionApprovals {
public:
    virtual ~FunctionApprovals() = default;
    virtual std::optional<bool> request(const ToolContext& context, const ToolCall& call,
                                        const nlohmann::json& preview) = 0;
    virtual void cancel(const ToolContext& context) = 0;
};

// 模型协议只认识工具定义和结构化结果，不认识跑团业务。
class FunctionTools {
public:
    virtual ~FunctionTools() = default;
    virtual std::vector<ToolDefinition> definitions() const = 0;
    // nullopt 表示等待外部输入；原调用必须保留，不能发送下一次模型请求。
    virtual std::optional<std::string> execute(const ToolContext& context, const ToolCall& call) = 0;
    virtual void cancel(const ToolContext&) {}
    virtual std::string context(const std::string&, GroupId) const { return {}; }
};

}  // namespace coctrpg
