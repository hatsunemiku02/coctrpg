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
    // 仅用于不需要模型解读返回内容的收尾写入；成功后可直接结束本轮。
    bool can_finish_response = false;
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
    // 已完成时返回含布尔字段 ok 的 JSON；nullopt 表示等待外部输入。
    // 等待期间保留原调用，不能发送下一次模型请求。
    virtual std::optional<std::string> execute(const ToolContext& context, const ToolCall& call) = 0;
    virtual void cancel(const ToolContext&) {}
    virtual std::string context(const std::string&, GroupId) const { return {}; }
    // 本轮开始时读取一次，后续变化通过工具结果提供。
    virtual std::string turn_context(const std::string&, GroupId) const { return {}; }
};

}  // namespace coctrpg
