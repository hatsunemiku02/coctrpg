#include "coctrpg/tool_robot.h"
#include "state.h"

#include <algorithm>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace coctrpg {
namespace {

std::vector<std::string> arguments(const std::string& input) {
    std::istringstream stream(input);
    std::vector<std::string> result;
    while (stream >> std::ws, !stream.eof()) {
        std::string token;
        if (!(stream >> std::quoted(token))) {
            throw std::invalid_argument("命令格式错误，请检查双引号。");
        }
        result.push_back(std::move(token));
    }
    return result;
}

void require_size(const std::vector<std::string>& args, std::size_t min,
                  std::size_t max) {
    if (args.size() < min || args.size() > max) {
        throw std::invalid_argument("命令参数数量错误，请查看 /roll 或 /card 用法。");
    }
}

int number(const std::string& text) {
    int result{};
    auto* begin = text.data();
    const auto* end = begin + text.size();
    if (begin != end && *begin == '+') {
        ++begin;
        if (begin == end || *begin == '-') {
            throw std::invalid_argument("不是有效整数：" + text);
        }
    }
    const auto parsed = std::from_chars(begin, end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        throw std::invalid_argument("不是有效整数：" + text);
    }
    return result;
}

}  // namespace

ToolRobot::ToolRobot(std::string participant_id, Chat& chat,
                     CharacterManager& characters, DiceRoller& dice,
                     Materials* materials, Progress* progress, ScenarioLibrary* scenario,
                     FunctionApprovals* approvals)
    : participant_id_(std::move(participant_id)),
      chat_(chat),
      characters_(characters),
      dice_(dice),
      materials_(materials),
      progress_(progress),
      scenario_(scenario), approvals_(approvals) {}

void ToolRobot::cancel(const ToolContext& context) {
    if (approvals_) approvals_->cancel(context);
    for (auto i = function_executions_.begin(); i != function_executions_.end();) {
        if (std::get<0>(i->first) == context.actor && std::get<1>(i->first) == context.group &&
            std::get<2>(i->first) == context.turn && i->second.result.empty())
            i = function_executions_.erase(i);
        else ++i;
    }
}

std::optional<RobotReply> ToolRobot::handle(GroupId group_id,
                                           std::uint64_t message_id) {
    if (chat_.participant(participant_id_).type != ParticipantType::robot) {
        throw std::invalid_argument("工具机器人必须绑定 robot 类型的参与者。");
    }
    const auto history = chat_.messages(participant_id_, group_id);
    const auto found = std::find_if(history.begin(), history.end(),
                                    [message_id](const ChatMessage& message) {
                                        return message.id == message_id;
                                    });
    if (found == history.end()) {
        throw std::invalid_argument("当前群没有这条消息。");
    }
    if (chat_.participant(found->sender_id).type == ParticipantType::robot) {
        return std::nullopt;
    }
    std::istringstream input(found->text);
    std::string command;
    input >> command;
    if (command != "/roll" && command != "/card") {
        return std::nullopt;
    }
    Recorder::Scope scope({{"actor", found->sender_id}, {"group", group_id},
                           {"message_id", message_id}, {"tool", command}});
    record(chat_.records(), "tool_requested", {{"id", std::to_string(message_id)},
           {"name", command}, {"arguments", found->text}, {"source", "human"}});
    bool logged = false;
    try {
    // 不能回复时先停止，避免状态已改变却无人能看到结果。
    chat_.require_access(participant_id_, ChatOperation::write, group_id);
    auto cached = executions_.find(message_id);
    const auto deduplicated = cached != executions_.end();
    if (cached == executions_.end()) {
        Execution execution;
        try {
            chat_.require_access(found->sender_id, ChatOperation::read, group_id);
            chat_.require_access(found->sender_id, ChatOperation::write, group_id);
            execution = execute(*found);
        } catch (const std::exception& error) {
            execution.text = std::string("操作失败：") + error.what();
            execution.success = false;
        }
        execution.text = "[指令 #" + std::to_string(message_id) + "，发起者 " +
                         found->sender_id + "]\n" + execution.text;
        cached = executions_.emplace(message_id, std::move(execution)).first;
    }
    auto& execution = cached->second;
    record(chat_.records(), "tool_result", {{"id", std::to_string(message_id)},
           {"name", command}, {"arguments", found->text}, {"source", "human"},
           {"ok", execution.success}, {"deduplicated", deduplicated},
           {"result", {{"text", execution.text},
                       {"character_json", execution.character_json ?
                            nlohmann::json(*execution.character_json) : nlohmann::json{}}}}});
    logged = true;
    // 先保留执行结果；聊天发送失败时下次只重发回复。
    if (!execution.reply) {
        execution.reply = chat_.send_message(participant_id_, group_id, execution.text);
    }
    return RobotReply{*execution.reply, execution.success, execution.character_json};
    } catch (const std::exception& error) {
        record(chat_.records(), logged ? "tool_delivery_failed" : "tool_result",
               {{"id", std::to_string(message_id)}, {"name", command},
                {"arguments", found->text}, {"ok", false}, {"error", error.what()}});
        throw;
    }
}

ToolRobot::Execution ToolRobot::execute(const ChatMessage& message) {
    Execution result;
    // JSON 保留原文，不经过普通命令的双引号拆分。
    std::istringstream input(message.text);
    std::string command;
    std::string operation;
    input >> command >> operation;
    if (command == "/card" && operation == "import") {
        std::ostringstream json;
        json << input.rdbuf();
        result.text = "角色卡已载入：" + characters_.load(message.sender_id, json.str());
        return result;
    }

    const auto args = arguments(message.text);
    if (command == "/roll") {
        require_size(args, 3, 4);
        const auto roll = dice_.roll(
            message.sender_id, {number(args[1]), number(args[2]),
                                args.size() == 4 ? number(args[3]) : 0});
        std::ostringstream text;
        text << "骰点：";
        for (const auto value : roll.rolls) {
            text << " " << value;
        }
        text << "；总值：" << roll.total;
        result.text = text.str();
        return result;
    }

    require_size(args, 2, args.size());
    operation = args[1];
    if (operation == "create") {
        require_size(args, 4, args.size());
        CharacterCard card;
        card.id = args[2];
        card.name = args[3];
        for (std::size_t index = 4; index < args.size(); ++index) {
            const auto separator = args[index].find('=');
            if (separator == std::string::npos) {
                throw std::invalid_argument("角色字段格式须为 字段=整数。");
            }
            const auto key = args[index].substr(0, separator);
            if (!card.values.emplace(key, number(args[index].substr(separator + 1))).second) {
                throw std::invalid_argument("角色字段重复：" + key);
            }
        }
        characters_.create(message.sender_id, std::move(card));
        result.text = "角色卡已创建：" + args[2];
    } else if (operation == "show") {
        require_size(args, 3, 3);
        result.character_json = characters_.save(message.sender_id, args[2]);
        result.text = *result.character_json;
    } else if (operation == "change") {
        require_size(args, 5, 5);
        const auto value = characters_.change_value(
            message.sender_id, args[2], args[3], number(args[4]));
        result.text = args[2] + "：" + args[3] + " = " + std::to_string(value);
    } else if (operation == "items" || operation == "tags") {
        require_size(args, 3, args.size());
        std::vector<std::string> values(args.begin() + 3, args.end());
        if (operation == "items") {
            characters_.set_items(message.sender_id, args[2], std::move(values));
        } else {
            characters_.set_tags(message.sender_id, args[2], std::move(values));
        }
        result.text = "角色资料已更新：" + args[2];
    } else {
        throw std::invalid_argument(
            "未知角色卡操作。支持 create、import、show、change、items、tags。");
    }
    return result;
}

nlohmann::json ToolRobot::save_state() const {
    using Json = nlohmann::json;
    Json commands = Json::array(), functions = Json::array();
    for (const auto& item : executions_) {
        const auto& e = item.second;
        commands.push_back({{"id", item.first}, {"text", e.text}, {"success", e.success},
            {"character_json", e.character_json ? Json(*e.character_json) : Json{}},
            {"reply", e.reply ? Json(*e.reply) : Json{}}});
    }
    for (const auto& item : function_executions_) {
        const auto& e = item.second;
        state::require(!e.result.empty(), "有待审批的检索，请先批准或拒绝再保存。");
        functions.push_back({{"actor", std::get<0>(item.first)}, {"group", std::get<1>(item.first)},
            {"turn", std::get<2>(item.first)}, {"id", std::get<3>(item.first)},
            {"name", e.name}, {"arguments", e.arguments}, {"result", e.result},
            {"reply", e.reply ? Json(*e.reply) : Json{}}});
    }
    return {{"commands", commands}, {"functions", functions}};
}
void ToolRobot::restore_state(const nlohmann::json& value) {
    executions_.clear();
    function_executions_.clear();
    state::require(value.at("commands").is_array() && value.at("functions").is_array());
    for (const auto& item : value.at("commands")) {
        Execution e;
        e.text = item.at("text").get<std::string>();
        e.success = item.at("success").get<bool>();
        if (!item.at("character_json").is_null()) e.character_json = item.at("character_json").get<std::string>();
        if (!item.at("reply").is_null()) e.reply = item.at("reply").get<ChatMessage>();
        const auto id = state::integer(item.at("id"));
        state::require(id > 0 && executions_.emplace(id, std::move(e)).second);
    }
    for (const auto& item : value.at("functions")) {
        FunctionExecution e{item.at("name").get<std::string>(), item.at("arguments").get<std::string>(),
                            item.at("result").get<std::string>(), std::nullopt, {}};
        if (!item.at("reply").is_null()) e.reply = item.at("reply").get<ChatMessage>();
        const auto result = nlohmann::json::parse(e.result);
        state::require(result.is_object() && result.at("ok").is_boolean());
        const auto key = std::make_tuple(item.at("actor").get<std::string>(),
            state::integer(item.at("group")), state::integer(item.at("turn")),
            item.at("id").get<std::string>());
        chat_.participant(std::get<0>(key));
        state::require(std::get<1>(key) > 0 && std::get<2>(key) > 0 &&
                       state::text(std::get<3>(key)) &&
                       function_executions_.emplace(key, std::move(e)).second);
    }
}

}  // namespace coctrpg
