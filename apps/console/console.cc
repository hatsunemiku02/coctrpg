#include "console.h"

#include "config.h"
#include "input.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace coctrpg::console {
namespace {

std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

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

std::string tool_activity(const std::vector<std::string>& tools, bool reading) {
    static const std::map<std::string, std::pair<std::string, std::string>> labels{
        {"search_rules", {"检索规则书", "规则检索结果"}},
        {"search_scenario", {"检索剧本", "剧本检索结果"}},
        {"read_scenario", {"读取剧本正文", "剧本正文"}},
        {"check", {"执行角色检定", "程序检定结果"}},
        {"roll_dice", {"掷骰", "骰点结果"}},
        {"list_characters", {"查询角色列表", "角色列表"}},
        {"read_character", {"读取角色卡", "角色卡"}},
        {"create_character", {"创建角色卡", "新角色卡"}},
        {"change_character_value", {"修改角色数值", "角色数值修改结果"}},
        {"set_character_items", {"更新角色物品", "物品更新结果"}},
        {"set_character_tags", {"更新角色标签", "标签更新结果"}},
        {"read_progress", {"读取剧情进度", "剧情进度"}},
        {"update_progress", {"记录剧情进度", "进度记录结果"}},
        {"remove_progress", {"删除进度条目", "进度删除结果"}},
        {"finish_response", {"结束本轮并设置等待条件", "本轮结果"}},
    };
    std::vector<std::string> parts;
    for (const auto& tool : tools) {
        const auto found = labels.find(tool);
        const auto part = found == labels.end() ? std::string{reading ? "其他工具结果" : "执行其他工具"} :
            reading ? found->second.second : found->second.first;
        if (std::find(parts.begin(), parts.end(), part) == parts.end()) parts.push_back(part);
    }
    if (parts.empty()) return reading ? "正在等待模型处理请求" : "正在执行工具";
    std::string text = reading ? "正在读取对话历史与固定资料、" : "正在";
    for (const auto& part : parts) text += part + "、";
    text.resize(text.size() - std::string("、").size());
    return text;
}

void require_size(const std::vector<std::string>& args, std::size_t min,
                  std::size_t max) {
    if (args.size() < min || args.size() > max) {
        throw std::invalid_argument("命令参数数量错误，/help 查看用法。");
    }
}

template <typename Integer>
Integer number(const std::string& text) {
    Integer result{};
    auto* begin = text.data();
    const auto* end = begin + text.size();
    if (begin != end && *begin == '+') {
        ++begin;
    }
    const auto parsed = std::from_chars(begin, end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        throw std::invalid_argument("不是有效整数：" + text);
    }
    return result;
}

GameConfig game_config(bool local, const std::filesystem::path& config_path,
                       Records records) {
    auto config = local ? GameConfig{} : load_config(config_path);
    config.records = std::move(records);
    if (config.kp_agent) {
        const auto& model = config.kp_agent->model;
        std::cout << "模型：" << model.name << "；思考档位：" << model.reasoning_effort
                  << "；回合思考上限：";
        if (model.thinking_budget && *model.thinking_budget > 0)
            std::cout << *model.thinking_budget << " token";
        else std::cout << "不设上限";
        std::cout << "（/thinking 查看或修改）\n";
    }
    return config;
}

void print_thinking(const std::string& id, const nlohmann::json& settings) {
    const auto print = [](const nlohmann::json& value) {
        std::cout << "档位 " << value.at("reasoning_effort").get<std::string>() << "，上限 ";
        const auto& limit = value.at("thinking_budget");
        if (limit.is_number_integer() && limit > 0) std::cout << limit << " token/回合";
        else std::cout << "不设上限";
    };
    std::cout << id << " 的思考设置：";
    print(settings);
    std::cout << "\n";
    const auto& active = settings.at("active_turn");
    if (!active.is_null()) {
        std::cout << "当前回合：";
        print(active);
        std::cout << "，已扣减 " << active.at("used_tokens") << " token";
        if (active.value("reserved_tokens", 0) > 0)
            std::cout << "（含本次请求预留 " << active.at("reserved_tokens") << "）";
        if (active.at("estimated").get<bool>()) std::cout << "（保守估算）";
        if (!active.at("remaining_tokens").is_null())
            std::cout << "，剩余 " << active.at("remaining_tokens") << " token";
        std::cout << "；修改的设置从下一回合生效。\n";
    }
}

std::string read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("无法打开文件：" + path);
    }
    std::ostringstream text;
    text << file.rdbuf();
    if (file.bad()) {
        throw std::runtime_error("无法读取文件：" + path);
    }
    return text.str();
}

void write_file(const std::string& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary);
    if (!file || !(file << text << '\n')) {
        throw std::runtime_error("无法写入文件：" + path);
    }
    file.close();
    if (!file) {
        throw std::runtime_error("无法完成文件写入：" + path);
    }
}

std::string card_filename(const std::string& id) {
    const char* digits = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char value : id) {
        if ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
            (value >= '0' && value <= '9') || value == '_' || value == '-') {
            result += static_cast<char>(value);
        } else {
            result += '%';
            result += digits[value >> 4];
            result += digits[value & 15];
        }
    }
    return result + ".json";
}

void write_save(const std::filesystem::path& directory,
                const std::vector<std::pair<std::filesystem::path, std::string>>& files) {
    if (directory.empty()) {
        throw std::invalid_argument("存档目录不能为空。");
    }
    std::filesystem::create_directories(directory / "characters");
    const auto staging = directory / (
        ".pending-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(staging)) {
        throw std::runtime_error("无法创建临时存档目录。");
    }
    try {
        // 先完整写入临时文件，再逐个替换；写入失败不会截断已有文件。
        for (const auto& file : files) {
            const auto path = staging / file.first;
            std::filesystem::create_directories(path.parent_path());
            write_file(path.string(), file.second);
        }
        for (const auto& file : files) {
            std::filesystem::rename(staging / file.first, directory / file.first);
        }
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove_all(staging, ignored);
        throw;
    }
    std::error_code ignored;
    std::filesystem::remove_all(staging, ignored);
}

void print_combat(const CombatState& combat) {
    std::cout << "第 " << combat.round << " 轮，当前行动者："
              << combat.order.at(combat.turn) << "\n";
}

void print_checks(std::ostream& output, GroupId group, const AgentReply& reply) {
    for (const auto& tool : reply.tool_results) {
        if (tool.call.name != "check") continue;
        const auto result = nlohmann::json::parse(tool.result, nullptr, false);
        if (!result.is_object()) continue;
        if (result.value("ok", nlohmann::json{}) != true) {
            output << "\n[群 " << group << "，检定执行失败] "
                   << result.value("error", std::string{"结果格式错误。"}) << "\n";
            continue;
        }
        const auto& data = result.at("data");
        output << "\n[群 " << group << "，程序检定] "
               << data.value("character_name", data.at("character_id").get<std::string>())
               << "：" << data.at("field").get<std::string>()
               << " " << data.at("actual_value").get<int>()
               << "；难度：" << data.at("difficulty").get<std::string>()
               << "（目标值 ≤ " << data.at("target_value").get<int>() << "）"
               << "；骰点：" << data.at("dice_result").at("total").get<std::int64_t>()
               << "；结果：" << data.at("conclusion").get<std::string>()
               << "；" << (data.at("passed").get<bool>() ? "通过" : "未通过")
               << "本次检定\n";
    }
    for (const auto& tool : reply.tool_results) {
        if (tool.call.name != "roll_dice") continue;
        const auto result = nlohmann::json::parse(tool.result, nullptr, false);
        if (!result.is_object() || result.value("ok", nlohmann::json{}) != true) continue;
        output << "\n[群 " << group << "，掷骰说明] 总值："
               << result.at("data").at("total").get<std::int64_t>()
               << "；普通掷骰不判定检定成败。\n";
    }
}

void print_approval(std::ostream& output, const nlohmann::json& request) {
    const auto& preview = request.at("preview");
    const auto scope = preview.at("scope").get<std::string>();
    output << "\n[检索审批 #" << request.at("id") << "，群 " << request.at("group") << "] "
           << (scope == "full" ? "完整剧本" : scope == "chapter" ? "整章" : "相邻小节")
           << "，范围：";
    bool first = true;
    for (const auto& title : preview.at("range")) {
        output << (first ? "" : "、") << title.get<std::string>();
        first = false;
    }
    output << "，共 " << preview.at("total_chars") << " 字，本次发送 "
           << preview.at("sent_chars") << " 字。\n原因："
           << preview.at("reason").get<std::string>() << "\n"
           << "/approve " << request.at("id") << " 同意，/reject " << request.at("id")
           << " 拒绝；等待时不会调用模型。\n";
}

void print_debug_value(std::ostream& output, const nlohmann::json& value) {
    if (value.is_string()) {
        const auto text = value.get<std::string>();
        const auto parsed = nlohmann::json::parse(text, nullptr, false);
        output << (parsed.is_object() || parsed.is_array() ? parsed.dump(2) : text);
    } else {
        output << value.dump(2);
    }
    output << '\n';
}

void print_debug(std::ostream& output, const nlohmann::json& entry) {
    const auto type = entry.at("type").get<std::string>();
    if (type != "http_started" && type != "http_completed" &&
        type.rfind("tool_", 0) != 0 && type.rfind("response_", 0) != 0 &&
        type.rfind("context_", 0) != 0) return;
    const auto& context = entry.at("context");
    const auto& data = entry.at("data");
    output << "\n[调试 #" << entry.at("stamp").at("sequence")
           << "，" << context.value("actor", std::string{"AI"})
           << "，群 " << context.value("group", GroupId{0}) << "] " << type << '\n';
    if (type == "http_started") {
        output << "模型：" << data.at("model").get<std::string>()
               << "；请求 #" << data.at("request_id").get<std::string>() << '\n';
        return;
    }
    if (type == "http_completed") {
        output << "请求 #" << data.at("request_id").get<std::string>()
               << "；HTTP " << data.at("http_status") << '\n';
        const auto response = data.contains("assembled_response") ? data.at("assembled_response") :
            nlohmann::json::parse(data.at("raw_response").get<std::string>(), nullptr, false);
        if (response.is_object() && response.contains("choices") &&
            response.at("choices").is_array()) {
            for (const auto& choice : response.at("choices")) {
                if (!choice.is_object()) { print_debug_value(output, choice); continue; }
                for (const auto& field : choice.items()) {
                    if (field.key() != "message" || !field.value().is_object()) {
                        output << field.key() << "：\n";
                        print_debug_value(output, field.value());
                        continue;
                    }
                    for (const auto& part : field.value().items()) {
                        output << (part.key() == "content" ? "正文" :
                                   part.key() == "reasoning" || part.key() == "reasoning_content"
                                       ? "思考" : part.key() == "tool_calls"
                                       ? "function call" : part.key()) << "：\n";
                        print_debug_value(output, part.value());
                    }
                }
            }
            for (const auto& field : response.items()) {
                if (field.key() == "choices") continue;
                output << field.key() << "：\n";
                print_debug_value(output, field.value());
            }
        } else {
            // Responses 输出或错误正文也完整显示，不依赖单一模型的字段。
            print_debug_value(output, response.is_discarded()
                                          ? data.at("raw_response") : response);
        }
        if (data.contains("error")) {
            output << "错误：\n";
            print_debug_value(output, data.at("error"));
        }
        return;
    }
    for (const auto& field : data.items()) {
        output << field.key() << "：\n";
        print_debug_value(output, field.value());
    }
}

}  // namespace

void Console::print_help() {
    std::cout
        << "用法：coctrpg_cli [--local | --config 配置文件] [--command 指令] [--debug] [--help]\n"
        << "--local：无需密钥，模拟多个真人；默认模式使用 AI KP。\n"
        << "默认配置：config/local.json，不存在时使用 config/example.json。\n"
        << "--command：启动时执行一条控制台指令，可重复指定。\n"
        << "--debug：在控制台完整显示模型正文、思考和工具调用，默认关闭。\n"
        << "带空格的名称或物品用双引号包住。\n\n"
        << "/people                         查看参与者\n"
        << "/add ID 名称 [pl|npc]           添加真人参与者（管理员）\n"
        << "/kick ID                        移出游戏（管理员），保留历史与卡片\n"
        << "/admin ID                       将管理员交接给真人 KP/PL\n"
        << "/as ID                          切换当前真人\n"
        << "/groups                         查看有权读取的群\n"
        << "/group 名称 [成员ID ...]        建群，创建者自动加入\n"
        << "/use 群ID                       切换当前群\n"
        << "/invite ID | /remove ID         当前群成员管理（创建者或管理员）\n"
        << "/history                        读取当前群历史\n"
        << "/start                          管理员请 AI KP 导入角色并开始主持\n"
        << "/reply [AI的ID] [case名称]      请求 AI 回应，指定 case 仅管理员可用\n"
        << "/interrupt [AI的ID]             打断当前群 AI，默认 KP；也可用 /stop\n"
        << "  AI 逐句输出；发送普通对话会自动打断，并依据新输入继续。\n"
        << "/continue [AI的ID]              解除请求、工具或压缩暂停，继续原轮次（管理员）\n"
        << "/finish [AI的ID]                暂停后直接输出已有结果，禁用工具（管理员）\n"
        << "/thinking [AI的ID]              查看思考档位与回合剩余预算，默认 KP\n"
        << "/thinking low|high|xhigh|off [AI的ID]  设置思考档位，默认 high（管理员）\n"
        << "/thinking budget 数量|unlimited [AI的ID]  设置整轮思考上限（管理员）\n"
        << "  修改从下一回合生效；工具返回、重试和 /continue 不重置思考预算。\n"
        << "/wait                           等待已积累和排队的 AI 回复完成\n"
        << "/debug [on|off]                 查看/切换本机调试输出（管理员）\n"
        << "/approvals                      查看剧本扩大读取申请（管理员）\n"
        << "/approve [编号] | /reject [编号]  批准/拒绝；只有一项时可省略编号\n"
        << "/save [目录]                    自动整理进度并保存完整游戏（管理员）\n"
        << "  默认目录 data/save；自动等待完成，无需另输 /reply 或 /wait。\n"
        << "/load [目录]                    恢复完整游戏，默认 data/save（管理员）\n"
        << "/stats [日志文件或目录]         查看真实用量与按付费估算费用（管理员）\n"
        << "/reset                          清空当前群历史\n"
        << "/roll 数量 面数 [修正项]        向群内工具机器人请求真实掷骰\n"
        << "/card create ID 名称 [字段=值 ...]  创建角色卡\n"
        << "/card show ID                   查看角色卡\n"
        << "/card change ID 字段 差量       修改已有数值\n"
        << "/card items ID [物品 ...]       设置物品列表\n"
        << "/card tags ID [标签 ...]        设置状态标签\n"
        << "/card import JSON               向机器人发送角色卡 JSON\n"
        << "/card save ID 文件 | /card load 文件  JSON 保存/载入\n"
        << "/rules load 文件                加载 UTF-8 Markdown/txt（管理员，公开资料）\n"
        << "/rules search \"查询文本\"        检索原文与文件行号\n"
        << "/progress show                  查看当前群可见进度\n"
        << "/progress set ID 类型 范围 正文  保存事实（KP/管理员）\n"
        << "  类型：location|clue|npc|event|pending；范围：public|group|keeper\n"
        << "/progress remove ID             删除进度记录（KP/管理员）\n"
        << "/progress save 文件 | load 文件  保存/恢复进度 JSON（管理员）\n"
        << "/combat start 角色卡ID ...      按给定顺序开始战斗\n"
        << "/combat show | next | stop      查看/推进/结束战斗\n"
        << "/help | /quit                   帮助/退出\n\n"
        << "AI KP 模式先用 /start，由 KP 根据角色与剧本安排单人或多人导入。\n"
        << "/start 按需加载开场 case；/reply kp case名称 加载其他已配置 case。\n"
        << "case 只用于本轮，失败重试沿用原提示，成功后普通聊天不再加载。\n"
        << "普通文字由调度器积累；AI 决定等谁发言，收齐并安静后再回应。\n"
        << "@AI的ID 或 /reply 强制触发；请求排队，等待模型时仍可输入。\n"
        << "请求或工具次数耗尽后暂停，等待管理员 /continue 或 /finish；聊天和已执行结果保留。\n"
        << "/wait 可用于脚本同步观察；/quit 立即退出并丢弃未完成回复。\n"
        << "/roll 和 /card 作为聊天消息发送，机器人以发起者权限执行并回复。\n"
        << "主群默认有工具机器人 tools；其他群可用 /invite tools 邀请。\n"
        << "工具命令不自动请求 AI，执行后可用 /reply 让 AI 读取结果。\n"
        << "真人 KP 模式由 KP 管理游戏；AI KP 模式由真人 PL 管理。\n"
        << "对话与行为日志自动保存到 data/logs；/save 保存全部历史与游戏状态。\n";
}

Console::Console(bool local, const std::filesystem::path& config_path, bool debug)
    : records_(std::make_shared<Recorder>("data/logs")),
      game_(std::make_unique<Game>(game_config(local, config_path, records_))),
      local_(local),
      config_path_(std::filesystem::absolute(config_path)),
      actor_(game_->admin_id()),
      group_(game_->main_group_id()) {
    records_->capture_events(true);
    std::cout << "CoC TRPG · " << (local ? "本地真人模式" : "AI KP 模式") << "\n"
              << "当前真人 " << actor_ << "，管理员 " << game_->admin_id()
              << "，当前群 " << group_ << "；/help 查看命令。\n"
              << "已加载规则来源：" << game_->materials.sources(actor_).size() << "\n"
              << "日志目录：" << records_->directory().string() << "\n";
    if (!local) {
        std::cout << "准备好角色卡后，管理员输入 /start，由 AI KP 先开场。\n";
    }
    if (debug) set_debug(true);
}

void Console::set_debug(bool enabled) {
    debug_ = enabled;
    std::cout << "调试模式" << (enabled ? "已开启：模型正文、思考、function call 和结果完整输出到本机控制台。\n"
                                      : "已关闭。\n");
}

void Console::run(const std::vector<std::string>& startup_commands) {
    Input terminal;
    std::string line;
    std::size_t startup_index = 0;
    for (;;) {
        poll_responses(&terminal);
        InputStatus status;
        if (startup_index < startup_commands.size()) {
            line = startup_commands[startup_index++];
            status = InputStatus::line;
        } else {
            status = terminal.read(line, 20, actor_ + "@" + std::to_string(group_) + "> ");
        }
        if (status == InputStatus::ended) {
            break;
        }
        if (status == InputStatus::waiting) {
            continue;
        }
        terminal.status({});
        const auto input = trim(line);
        if (input.empty()) {
            continue;
        }
        try {
            Recorder::Scope scope({{"actor", actor_}, {"group", group_}, {"source", "console"}});
            record(records_, "console_input", {{"text", input}});
            if (input.front() == '/') {
                std::istringstream stream(input);
                std::string cmd;
                stream >> cmd;
                if (cmd == "/roll" || cmd == "/card") {
                    tool_command(input);
                } else if (!command(arguments(input))) {
                    break;
                }
            } else {
                send(input);
            }
        } catch (const std::exception& error) {
            record(records_, "console_error", {{"actor", actor_}, {"group", group_}, {"error", error.what()}});
            std::cerr << "操作失败：" << error.what() << "\n";
        }
    }
    terminal.status({});
    record(records_, "console_exited");
    std::cout << "\n已退出。对话和行为日志已落盘；继续游戏请先 /save，再 /load。\n";
}

void Console::start() {
    if (actor_ != game_->admin_id()) {
        throw std::runtime_error("只有真人管理员可以开始跑团。");
    }
    const auto& kp = game_->chat.participant(game_->kp_id());
    if (kp.type != ParticipantType::ai) {
        throw std::runtime_error("当前 KP 是真人，请由 KP 直接开始对话。");
    }
    game_->chat.require_access(actor_, ChatOperation::write, group_);
    game_->chat.require_access(kp.id, ChatOperation::read, group_);
    game_->chat.require_access(kp.id, ChatOperation::write, group_);
    game_->chat.require_access(game_->tool_robot.participant_id(), ChatOperation::read, group_);
    game_->chat.require_access(game_->tool_robot.participant_id(), ChatOperation::write, group_);
    const auto history = game_->chat.messages(actor_, group_);
    if (std::any_of(history.begin(), history.end(), [&](const ChatMessage& message) {
            return message.sender_id == kp.id;
        })) {
        std::cout << "KP 已开始主持，请直接描述行动；需要继续回应可用 /reply。\n";
        return;
    }
    // 开始指令作为聊天记录提供轮次锚点；失败重试复用原指令与工具结果。
    std::string extra_prompt;
    if (std::none_of(history.begin(), history.end(), [](const ChatMessage& message) {
            return message.text == "/start";
        })) {
        extra_prompt = load_case_prompt(config_path_, "start");
        game_->chat.send_message(actor_, group_, "/start");
    }
    std::cout << "请 AI KP 读取角色与剧本，安排导入并开始主持。\n";
    try {
        reply(kp.id, extra_prompt);
    } catch (const std::exception& error) {
        std::cerr << "AI 开场失败：" << error.what()
                  << "\n开始指令与已执行结果仍保留；可用 /start 或 /reply 重试。\n";
    }
}

void Console::reply(const std::string& id, const std::string& extra_prompt) {
    game_->responses.request(actor_, id, group_, extra_prompt);
    std::cout << "AI 回复请求已排队（群 " << group_ << "，" << id << "）。\n";
}

void Console::save(const std::filesystem::path& directory) {
    if (actor_ != game_->admin_id()) {
        throw std::runtime_error("只有真人管理员可以保存存档。");
    }
    game_->chat.require_access(actor_, ChatOperation::read, group_);
    // 在调用模型前确认导出权限与目标目录。
    game_->progress.save(actor_);
    if (directory.empty()) {
        throw std::invalid_argument("存档目录不能为空。");
    }
    std::filesystem::create_directories(directory / "characters");
    const auto& kp = game_->chat.participant(game_->kp_id());
    const auto paused = kp.type == ParticipantType::ai &&
        game_->participants.agent(kp.id).request_limit_reached(group_);
    if (paused) {
        std::cout << "保存当前暂停轮次、已执行结果和待执行工具；加载后可用 /continue 续接。\n";
    } else if (kp.type == ParticipantType::ai) {
        game_->chat.require_access(actor_, ChatOperation::write, group_);
        game_->chat.require_access(kp.id, ChatOperation::read, group_);
        game_->chat.require_access(kp.id, ChatOperation::write, group_);
        const auto prompt = load_case_prompt(config_path_, "save");
        std::cout << "正在等待已有回复并整理存档，请稍候……\n";
        wait_responses();
        if (!game_->retrieval_approvals.pending(actor_).empty())
            throw std::runtime_error("AI 正在等待检索审批，请先 /approve 或 /reject，再 /save。");
        if (game_->responses.has_unfinished(kp.id, group_)) {
            // 失败轮次先沿用原 case 续接，不能用保存提示覆盖旧任务。
            reply(kp.id);
            wait_responses();
            if (game_->responses.has_unfinished(kp.id, group_)) {
                throw std::runtime_error("已有 AI 轮次未完成，未写入存档；可再次 /save 重试。");
            }
        }
        game_->chat.send_message(actor_, group_, "/save");
        reply(kp.id, prompt);
        const auto events = wait_responses();
        const auto completed = std::find_if(events.begin(), events.end(),
            [&](const ResponseEvent& event) {
                return event.participant_id == kp.id && event.group == group_;
            });
        if (completed == events.end() || !completed->error.empty()) {
            throw std::runtime_error("AI 未完成进度整理，未写入存档；可再次 /save 重试。");
        }
        bool confirmed = false;
        for (const auto& tool : completed->reply.tool_results) {
            if (tool.call.name != "read_progress" && tool.call.name != "update_progress" &&
                tool.call.name != "remove_progress") {
                continue;
            }
            const auto result = nlohmann::json::parse(tool.result, nullptr, false);
            if (!result.is_object() || result.value("ok", nlohmann::json{}) != true) {
                throw std::runtime_error("进度工具执行失败，未写入存档；可再次 /save 重试。");
            }
            confirmed = true;
        }
        if (!confirmed) {
            throw std::runtime_error("KP 没有使用进度工具，未写入存档；可再次 /save 重试。");
        }
    } else {
        std::cout << "真人 KP 模式：保存程序中已有的进度与角色卡。\n";
    }
    std::vector<std::pair<std::filesystem::path, std::string>> files;
    const auto state = game_->save_state(actor_);
    for (const auto& card : game_->characters.list(actor_)) {
        files.emplace_back(std::filesystem::path("characters") / card_filename(card.id),
                           game_->characters.save(actor_, card.id));
    }
    const auto cards = files.size();
    files.emplace_back("progress.json", game_->progress.save(actor_));
    // 最后替换完整状态文件；其他导出文件不作为恢复依据。
    files.emplace_back("game.json", state.dump(2));
    write_save(directory, files);
    record(records_, "game_saved", {{"directory", std::filesystem::absolute(directory).string()},
           {"file", "game.json"}, {"cards", cards}});
    std::cout << "保存完成：" << directory.string() << "（" << cards << " 张角色卡及完整游戏状态）。\n"
              << "可输入 /quit 退出。\n";
}

void Console::load(const std::filesystem::path& directory) {
    if (actor_ != game_->admin_id()) throw std::runtime_error("只有真人管理员可以加载存档。");
    if (game_->responses.has_work()) throw std::runtime_error("请先 /wait 完成已有 AI 回复。");
    if (!game_->retrieval_approvals.pending(actor_).empty())
        throw std::runtime_error("请先批准或拒绝已有检索申请，再加载存档。");
    auto state = nlohmann::json::parse(read_file((directory / "game.json").string()));
    std::unique_ptr<Game> candidate;
    {
        Recorder::Scope scope({{"operation", "load_candidate"}, {"directory", directory.string()}});
        auto config = game_config(local_, config_path_, records_);
        // KP 的主持规则采用当前配置，避免续局恢复旧提示词而丢失修正。
        auto& saved_agent = state.at("participants").at(config.kp.id).at("agent");
        if (config.kp_agent && saved_agent.is_object() && saved_agent.contains("config"))
            saved_agent.at("config")["system_prompt"] = config.kp_agent->system_prompt;
        candidate = std::make_unique<Game>(std::move(config));
        candidate->restore_state(state);
    }
    const auto actor = candidate->admin_id();
    const auto group = candidate->main_group_id();
    record(records_, "game_loaded", {{"directory", std::filesystem::absolute(directory).string()},
           {"source_log_directory", state.value("log_directory", "")}});
    game_.swap(candidate);
    actor_ = actor;
    group_ = group;
    shown_approvals_.clear();
    activities_.clear();
    {
        Recorder::Scope scope({{"operation", "replaced_game_teardown"}});
        candidate.reset();
    }
    std::cout << "完整存档已恢复，当前真人 " << actor_ << "，当前群 " << group_
              << "；/history 查看原始历史。\n";
    const auto restored = game_->save_state(actor_);
    for (const auto& item : restored.at("participants").items()) {
        if (!item.value().contains("agent")) continue;
        const auto& agent = item.value().at("agent");
        if (!agent.is_object() || !agent.contains("config")) continue;
        const auto& config = agent.at("config");
        std::cout << "AI " << item.key() << " 生效预算：上下文 "
                  << config.at("context_window_tokens") << "，输出 "
                  << config.at("max_output_tokens") << "，摘要 "
                  << config.at("summary_tokens") << " token。\n";
        for (const auto& session : agent.at("sessions")) {
            if (session.contains("paused_turn"))
                std::cout << "AI " << item.key() << " 的群 " << session.at("group")
                          << " 暂停轮次已恢复；请用 /continue 续接，或 /finish 收束。\n";
        }
    }
}

void Console::observe_activity(const nlohmann::json& entry) {
    const auto type = entry.at("type").get<std::string>();
    if (type == "game_loaded") {
        activities_.clear();
        return;
    }
    if (type != "response_activity" && type != "model_activity" && type != "http_started" &&
        type != "turn_started" && type != "tool_requested" &&
        type != "response_paused" && type != "response_requested" &&
        type != "response_triggered" && type != "message_accumulated" &&
        type != "turn_finished" && type != "response_failed" &&
        type != "agent_cancelled" && type != "schedule_cancelled" &&
        type != "response_interrupted" && type != "turn_interrupted") return;
    const auto& context = entry.at("context");
    const auto& data = entry.at("data");
    std::string id;
    GroupId group = 0;
    // 普通日志里的 group 可能是完整群对象；动作关联信息只接受群号。
    // 数据字段优先于外层作用域，避免把管理员指令误当成 AI 动作。
    for (const auto* fields : {&context, &data}) {
        if (fields->contains("actor") && fields->at("actor").is_string())
            id = fields->at("actor").get<std::string>();
        if (fields->contains("group") && fields->at("group").is_number_integer() &&
            fields->at("group") > 0)
            group = fields->at("group").get<GroupId>();
    }
    if (id.empty() || group == 0) return;
    const auto key = std::make_pair(id, group);
    if (type == "turn_finished" || type == "response_failed" ||
        type == "agent_cancelled" || type == "schedule_cancelled" ||
        type == "response_interrupted" || type == "turn_interrupted") {
        activities_.erase(key);
        return;
    }
    std::string text;
    std::string phase = type;
    auto found = activities_.find(key);
    std::uint64_t activity_id = 0;
    for (const auto* fields : {&context, &data})
        if (fields->contains("activity_id") && fields->at("activity_id").is_number_integer() &&
            fields->at("activity_id") > 0)
            activity_id = fields->at("activity_id").get<std::uint64_t>();
    if (type == "turn_started") {
        activities_[key] = {"正在整理对话历史", std::chrono::steady_clock::now(),
                            "preparing_context", {}, activity_id, {}};
        return;
    }
    if (type == "http_started" || type == "model_activity") {
        if (found == activities_.end() || activity_id == 0 ||
            found->second.activity_id != activity_id) return;
        // Summary requests keep their own status; cancelled background HTTP
        // cannot attach to the new turn, even when its chat anchor is reused.
        if (context.value("purpose", std::string{}) != "response") return;
        const auto request = data.value("request_id", std::string{});
        if (type == "http_started") {
            found->second.request_id = request;
            text = "正在等待模型处理请求";
            phase = "waiting_model";
        } else {
            if (found->second.request_id != request) return;
            phase = data.value("phase", std::string{});
            if (phase == "preparing_model") text = "正在准备模型（排队或加载）";
            else if (phase == "preparing_context") text = "正在整理对话历史与固定资料";
            else if (phase == "reading_context") {
                text = found->second.tools.empty() ? "正在读取对话历史与固定资料" :
                    tool_activity(found->second.tools, true);
                if (data.contains("processed") && data.at("processed").is_number_integer() &&
                    data.contains("total") && data.at("total").is_number_integer() &&
                    data.at("total") > 0 && data.at("processed") >= 0) {
                    const auto total = data.at("total").get<std::int64_t>();
                    const auto processed = std::min(total, data.at("processed").get<std::int64_t>());
                    text += "（" + std::to_string(processed) + "/" +
                            std::to_string(total) + " token）";
                }
            } else if (phase == "generating") text = "正在生成下一步行动";
            else if (phase == "thinking") text = "正在思考下一步行动";
            else if (phase == "writing") text = "正在撰写回复";
            else if (phase == "preparing_tool") text = "正在生成工具调用参数";
        }
    }
    if (type == "response_activity") {
        phase = data.at("phase").get<std::string>();
        const auto tools = data.value("tools", std::vector<std::string>{});
        if (phase == "compaction") {
            text = "正在生成历史摘要";
            if (data.contains("replaced_messages"))
                text += "（" + std::to_string(data.at("replaced_messages").get<std::size_t>()) + " 条旧历史）";
            if (data.contains("summary_inference"))
                text += "，第 " + std::to_string(data.at("summary_inference").get<int>()) + " 次";
        }
        else if (phase == "compaction_reading") text = "正在读取待压缩历史";
        else if (phase == "compaction_validation") text = "正在校验历史摘要";
        else if (phase == "waiting_admin") text = "压缩暂停，等待管理员";
        else if (phase == "waiting_limit") text = "达到本轮次数限制，等待管理员";
        else if (phase == "waiting_for_tool")
            text = std::find(tools.begin(), tools.end(), "read_scenario") != tools.end()
                ? "等待管理员审批剧本检索" : "等待管理员审批工具请求";
        else if (phase == "final_response") text = "正在准备本轮最终回复";
        else if (phase == "response") text = "正在准备模型请求";
        if (found != activities_.end()) {
            found->second.request_id.clear();
            found->second.tools = tools;
        }
    } else if (type == "tool_requested" && activities_.count(key)) {
        text = tool_activity({data.at("name").get<std::string>()}, false);
    } else if (type == "response_paused") {
        text = "等待管理员选择继续或输出结果";
    } else if (type == "response_requested" || type == "response_triggered") {
        text = "正在排队等待模型";
    } else if (type == "message_accumulated" && !activities_.count(key) &&
               !game_->responses.has_unfinished(id, group)) {
        // 新发言中断原轮次后，显示下一轮的等待状态。
        text = "正在等待发言收齐";
    }
    if (text.empty()) return;
    if (type == "tool_requested") phase += ":" + data.at("name").get<std::string>();
    if (found == activities_.end()) {
        activities_[key] = {std::move(text), std::chrono::steady_clock::now(),
                            phase, {}, activity_id, {}};
    } else {
        if (found->second.phase != phase) found->second.since = std::chrono::steady_clock::now();
        found->second.phase = std::move(phase);
        found->second.text = std::move(text);
    }
}

std::vector<ResponseEvent> Console::poll_responses(Input* terminal) {
    std::map<GroupId, std::uint64_t> before;
    for (const auto& group : game_->chat.groups(actor_)) {
        const auto history = game_->chat.messages(actor_, group.id);
        before[group.id] = history.empty() ? 0 : history.back().id;
    }
    auto events = game_->responses.poll();
    std::ostringstream output;
    std::ostringstream errors;
    std::ostringstream debug;
    if (debug_ && actor_ != game_->admin_id()) {
        debug_ = false;
        output << "已离开管理员身份，调试模式已关闭。\n";
    }
    for (const auto& entry : records_->take_events()) {
        observe_activity(entry);
        if (!debug_) continue;
        const auto& context = entry.at("context");
        if (context.contains("group") && context.at("group").is_number_integer() &&
            !before.count(context.at("group").get<GroupId>())) continue;
        print_debug(debug, entry);
    }
    if (actor_ == game_->admin_id()) {
        for (const auto& request : game_->retrieval_approvals.pending(actor_)) {
            const auto id = request.at("id").get<std::uint64_t>();
            if (!shown_approvals_.insert(id).second) continue;
            print_approval(output, request);
        }
    }
    for (const auto& group : before) {
        for (const auto& message : game_->chat.messages(actor_, group.first)) {
            if (message.id > group.second &&
                (game_->chat.participant(message.sender_id).type == ParticipantType::robot ||
                 game_->chat.participant(message.sender_id).type == ParticipantType::ai)) {
                output << "\n[群 " << group.first << "] "
                       << game_->chat.participant(message.sender_id).name << "：\n"
                       << message.text << "\n";
            }
        }
    }
    for (const auto& event : events) {
        // 切换身份后仍须检查读取权限，避免异步显示绕过群权限。
        if (!before.count(event.group)) {
            continue;
        }
        if (event.request_limit_reached) {
            errors << "AI 已暂停（群 " << event.group << "，" << event.participant_id
                   << "）：达到请求、工具或上下文压缩限制，聊天与已执行结果保留。\n";
            if (!event.error.empty()) errors << event.error << "\n";
            if (actor_ == game_->admin_id()) {
                if (group_ != event.group)
                    errors << "先用 /use " << event.group << " 切换到暂停的群。\n";
                errors << "请管理员选择：/continue " << event.participant_id
                       << " 重置请求、工具与压缩计数并继续；/finish " << event.participant_id
                       << " 在输入预算内直接输出已有结果，不再调用工具。\n";
            } else {
                errors << "等待管理员选择继续或直接输出结果。\n";
            }
            continue;
        }
        if (!event.error.empty()) {
            errors << "AI 回应失败（群 " << event.group << "，"
                   << event.participant_id << "）：" << event.error
                   << "\n已执行结果保留；可用 /start 或 /reply 重试。\n";
            continue;
        }
        // 检定可能涉及暗骰，仅向管理员显示摘要，不公开依据或工具原文。
        if (actor_ == game_->admin_id()) print_checks(output, event.group, event.reply);
        if (event.reply.text.empty())
            output << "\n[群 " << event.group << "] "
                   << game_->chat.participant(event.participant_id).name << "：（本轮继续等待）\n";
        output << "[耗时 " << event.reply.elapsed.count() << " ms";
        if (event.reply.prompt_tokens) {
            output << "，输入 " << *event.reply.prompt_tokens << " token";
        }
        if (event.reply.completion_tokens) {
            output << "，输出 " << *event.reply.completion_tokens << " token";
        }
        output << "]\n";
    }
    if (terminal) {
        const auto ticks = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count() / 200;
        const char* frames[] = {".  ", ".. ", "..."};
        auto activity = activities_.end();
        for (auto it = activities_.begin(); it != activities_.end(); ++it) {
            if (!before.count(it->first.second)) continue;
            if (activity == activities_.end() || it->first.second == group_) activity = it;
            if (it->first.second == group_) break;
        }
        std::string status;
        std::string label;
        if (activity != activities_.end()) {
            const auto& key = activity->first;
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - activity->second.since).count();
            const auto group = key.second == group_ ? std::string{} :
                "群 " + std::to_string(key.second) + " · ";
            const auto text = group + game_->chat.participant(key.first).name + "：" +
                activity->second.text;
            label = "[" + text + "]";
            status = "[" + text + " · 已等待 " + std::to_string(seconds) + " 秒 " +
                frames[ticks % 3] + "] ";
        }
        terminal->status(status, label);
        terminal->print(debug.str());
        terminal->print(output.str());
        terminal->print(errors.str(), true);
    } else {
        std::cout << debug.str();
        std::cout << output.str();
        std::cerr << errors.str();
    }
    return events;
}

std::vector<ResponseEvent> Console::wait_responses() {
    Input terminal;
    std::vector<ResponseEvent> events;
    do {
        auto batch = poll_responses(&terminal);
        for (auto& event : batch) {
            events.push_back(std::move(event));
        }
        if (!game_->responses.has_work()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (true);
    terminal.status({});
    return events;
}

void Console::send(const std::string& text) {
    game_->chat.send_message(actor_, group_, text);
    std::cout << "消息已发送。\n";
}

std::optional<RobotReply> Console::send_tool_command(const std::string& text) {
    const auto message = game_->chat.send_message(actor_, group_, text);
    const auto group = game_->chat.group(actor_, group_);
    for (const auto& id : group.members) {
        if (id == game_->tool_robot.participant_id()) {
            auto result = game_->tool_robot.handle(group_, message.id);
            if (result) {
                std::cout << game_->chat.participant(id).name << "：\n"
                          << result->message.text << "\n";
            }
            return result;
        }
    }
    std::cout << "命令已发送；当前群没有工具机器人，可用 /invite tools 邀请。\n";
    return std::nullopt;
}

void Console::tool_command(const std::string& text) {
    std::istringstream stream(text);
    std::string command;
    std::string operation;
    stream >> command >> operation;
    if (command == "/card" && (operation == "load" || operation == "save")) {
        // 文件路径由控制台适配；群内收到的是 JSON 或查看命令。
        const auto args = arguments(text);
        if (operation == "load") {
            require_size(args, 3, 3);
            send_tool_command("/card import " + read_file(args[2]));
        } else {
            require_size(args, 4, 4);
            std::ostringstream request;
            request << "/card show " << std::quoted(args[2]);
            const auto result = send_tool_command(request.str());
            if (result && result->success && result->character_json) {
                write_file(args[3], *result->character_json);
                std::cout << "角色卡已保存：" << args[3] << "\n";
            }
        }
    } else {
        send_tool_command(text);
    }
}

void Console::combat_command(const std::vector<std::string>& args) {
    require_size(args, 2, args.size());
    if (args[1] == "start") {
        require_size(args, 3, args.size());
        print_combat(game_->combat.start(
            actor_, std::vector<std::string>(args.begin() + 2, args.end())));
    } else if (args[1] == "next") {
        require_size(args, 2, 2);
        print_combat(game_->combat.next(actor_));
    } else if (args[1] == "stop") {
        require_size(args, 2, 2);
        game_->combat.stop(actor_);
        std::cout << "战斗已结束。\n";
    } else if (args[1] == "show") {
        require_size(args, 2, 2);
        const auto combat = game_->combat.read(actor_);
        if (combat) {
            print_combat(*combat);
        } else {
            std::cout << "没有正在进行的战斗。\n";
        }
    } else {
        throw std::invalid_argument("未知战斗操作，/help 查看用法。");
    }
}

bool Console::command(const std::vector<std::string>& args) {
    const auto& cmd = args.at(0);
    if (cmd == "/quit") {
        require_size(args, 1, 1);
        return false;
    }
    if (cmd == "/help") {
        require_size(args, 1, 1);
        print_help();
    } else if (cmd == "/debug") {
        require_size(args, 1, 2);
        if (actor_ != game_->admin_id()) throw std::runtime_error("只有管理员可以查看模型调试信息。");
        if (args.size() == 1) {
            std::cout << "调试模式：" << (debug_ ? "开启" : "关闭") << "；/debug on 或 /debug off 切换。\n";
        } else if (args[1] == "on" || args[1] == "off") {
            set_debug(args[1] == "on");
        } else {
            throw std::invalid_argument("用法：/debug [on|off]");
        }
    } else if (cmd == "/people") {
        require_size(args, 1, 1);
        for (const auto& person : game_->chat.participants()) {
            std::cout << person.id << " / " << person.name << " / "
                      << (person.type == ParticipantType::ai ? "AI" :
                          person.type == ParticipantType::robot ? "机器人" : "真人");
            if (person.id == game_->admin_id()) {
                std::cout << " / 管理员";
            }
            std::cout << "\n";
        }
    } else if (cmd == "/add") {
        require_size(args, 3, 4);
        const auto role = args.size() == 3 || args[3] == "pl" ? GameRole::pl :
                          args[3] == "npc" ? GameRole::npc :
                          throw std::invalid_argument("角色必须是 pl 或 npc。");
        game_->add_participant(actor_, {args[1], args[2], ParticipantType::human}, role);
        std::cout << "真人已添加：" << args[1] << "\n";
    } else if (cmd == "/kick") {
        require_size(args, 2, 2);
        game_->remove_participant(actor_, args[1]);
        std::cout << "参与者已移出游戏：" << args[1] << "\n";
    } else if (cmd == "/admin") {
        require_size(args, 2, 2);
        game_->transfer_admin(actor_, args[1]);
        std::cout << "当前管理员：" << game_->admin_id() << "\n";
    } else if (cmd == "/as") {
        require_size(args, 2, 2);
        const auto& participant = game_->chat.participant(args[1]);
        if (!participant.active || participant.type != ParticipantType::human) {
            throw std::invalid_argument("真人入口只能切换为活动的真人身份。");
        }
        actor_ = args[1];
        std::cout << "当前真人：" << actor_ << "；/groups 查看可读群，/use 切换。\n";
    } else if (cmd == "/groups") {
        require_size(args, 1, 1);
        for (const auto& group : game_->chat.groups(actor_)) {
            std::cout << group.id << " / " << group.name << " /";
            for (const auto& member : group.members) {
                std::cout << " " << member;
            }
            std::cout << "\n";
        }
    } else if (cmd == "/group") {
        require_size(args, 2, args.size());
        group_ = game_->chat.create_group(
            actor_, args[1], std::vector<std::string>(args.begin() + 2, args.end()));
        std::cout << "群已创建，当前群：" << group_ << "\n";
    } else if (cmd == "/use") {
        require_size(args, 2, 2);
        const auto target = number<GroupId>(args[1]);
        const auto group = game_->chat.group(actor_, target);
        group_ = target;
        std::cout << "当前群：" << group_ << " / " << group.name << "\n";
    } else if (cmd == "/invite" || cmd == "/remove") {
        require_size(args, 2, 2);
        if (cmd == "/invite") {
            game_->chat.add_member(actor_, group_, args[1]);
        } else {
            game_->chat.remove_member(actor_, group_, args[1]);
        }
        std::cout << "群成员已更新。\n";
    } else if (cmd == "/history") {
        require_size(args, 1, 1);
        for (const auto& message : game_->chat.messages(actor_, group_)) {
            std::cout << "#" << message.id << " "
                      << game_->chat.participant(message.sender_id).name << "："
                      << message.text << "\n";
        }
    } else if (cmd == "/start") {
        require_size(args, 1, 1);
        start();
    } else if (cmd == "/reply") {
        require_size(args, 1, 3);
        // 发起者也必须能读目标群，避免通过显示 AI 回复绕过读取权限。
        game_->chat.group(actor_, group_);
        std::string extra_prompt;
        if (args.size() == 3) {
            if (actor_ != game_->admin_id()) {
                throw std::runtime_error("只有真人管理员可以指定 case 提示词。");
            }
            extra_prompt = load_case_prompt(config_path_, args[2]);
        }
        reply(args.size() >= 2 ? args[1] : game_->kp_id(), extra_prompt);
    } else if (cmd == "/continue" || cmd == "/finish") {
        require_size(args, 1, 2);
        if (actor_ != game_->admin_id())
            throw std::runtime_error("只有真人管理员可以决定次数耗尽后的处理方式。");
        const auto id = args.size() == 2 ? args[1] : game_->kp_id();
        game_->responses.request(actor_, id, group_, {},
            cmd == "/continue" ? RequestLimitAction::continue_response
                               : RequestLimitAction::finish_response);
        std::cout << (cmd == "/continue" ? "请求、工具与压缩计数已归零，继续原轮次；思考预算保留。\n"
                                        : "正在依据已有结果直接输出本轮回复。\n");
    } else if (cmd == "/interrupt" || cmd == "/stop") {
        require_size(args, 1, 2);
        const auto id = args.size() == 2 ? args[1] : game_->kp_id();
        const auto stopped = game_->responses.interrupt(actor_, id, group_);
        std::cout << (stopped ? "已打断，已发布内容和执行结果保留；等待你的下一条消息。\n"
                             : "当前没有正在回应或排队的 AI 轮次。\n");
    } else if (cmd == "/thinking") {
        require_size(args, 1, 4);
        const bool budget = args.size() >= 2 && args[1] == "budget";
        const bool effort = args.size() >= 2 &&
            (args[1] == "low" || args[1] == "medium" || args[1] == "high" ||
             args[1] == "xhigh" || args[1] == "off" || args[1] == "none");
        require_size(args, budget ? 3 : 1, budget ? 4 : effort ? 3 : 2);
        if ((budget || effort) && actor_ != game_->admin_id())
            throw std::runtime_error("只有真人管理员可以修改 AI 思考设置。");
        const auto id = budget ? (args.size() == 4 ? args[3] : game_->kp_id()) :
            effort ? (args.size() == 3 ? args[2] : game_->kp_id()) :
                     (args.size() == 2 ? args[1] : game_->kp_id());
        const auto group = game_->chat.group(actor_, group_);
        if (std::find(group.members.begin(), group.members.end(), id) == group.members.end() ||
            game_->chat.participant(id).type != ParticipantType::ai)
            throw std::runtime_error("思考设置只能查看或修改当前群的 AI 成员。");
        auto& agent = game_->participants.agent(id);
        const auto capabilities = agent.capabilities();
        if ((effort && !capabilities.reasoning_effort) ||
            (budget && !capabilities.thinking_budget) ||
            (!effort && !budget && !capabilities.reasoning_effort && !capabilities.thinking_budget))
            throw std::runtime_error("当前 Agent 后端不支持所请求的思考控制。");
        if (effort) agent.set_reasoning_effort(args[1]);
        if (budget) agent.set_thinking_budget(args[2] == "unlimited"
            ? std::optional<int>{} : std::optional<int>{number<int>(args[2])});
        print_thinking(id, agent.thinking_state(group_));
    } else if (cmd == "/reset") {
        require_size(args, 1, 1);
        game_->chat.clear_messages(actor_, group_);
        std::cout << "当前群历史已清空，AI 提示词、场景资料与已保存进度保留。\n";
    } else if (cmd == "/wait") {
        require_size(args, 1, 1);
        wait_responses();
    } else if (cmd == "/approvals" || cmd == "/approve" || cmd == "/reject") {
        require_size(args, 1, cmd == "/approvals" ? 1 : 2);
        const auto pending = game_->retrieval_approvals.pending(actor_);
        if (cmd == "/approvals") {
            if (pending.empty()) std::cout << "没有待处理的剧本检索审批。\n";
            for (const auto& item : pending) print_approval(std::cout, item);
        } else {
            if (pending.empty()) throw std::runtime_error("没有待处理的检索审批。");
            if (args.size() == 1 && pending.size() != 1)
                throw std::runtime_error("有多项申请，请用 /approvals 查看并指定编号。");
            const auto id = args.size() == 2 ? number<std::uint64_t>(args[1]) :
                            pending.front().at("id").get<std::uint64_t>();
            game_->retrieval_approvals.decide(actor_, id, cmd == "/approve");
            std::cout << (cmd == "/approve" ? "已批准，AI 将从原工具调用继续。\n" :
                                           "已拒绝，AI 将收到拒绝结果。\n");
        }
    } else if (cmd == "/save") {
        require_size(args, 1, 2);
        save(args.size() == 2 ? std::filesystem::path(args[1]) :
                               std::filesystem::path("data/save"));
    } else if (cmd == "/rules") {
        rules_command(args);
    } else if (cmd == "/load") {
        require_size(args, 1, 2);
        load(args.size() == 2 ? std::filesystem::path(args[1]) : std::filesystem::path("data/save"));
    } else if (cmd == "/stats") {
        require_size(args, 1, 2);
        if (actor_ != game_->admin_id()) throw std::runtime_error("只有管理员可以读取本机日志。");
        std::cout << record_statistics(args.size() == 2 ? std::filesystem::path(args[1]) :
                                      records_->directory()) << "\n";
    } else if (cmd == "/progress") {
        progress_command(args);
    } else if (cmd == "/combat") {
        combat_command(args);
    } else {
        throw std::invalid_argument("未知命令，/help 查看用法。");
    }
    return true;
}

void Console::rules_command(const std::vector<std::string>& args) {
    require_size(args, 3, 3);
    if (args[1] == "load") {
        game_->materials.load(actor_, {{std::filesystem::path(args[2]).filename().string(),
                                       read_file(args[2])}});
        std::cout << "规则资料已加载；该资料可供全团检索。\n";
    } else if (args[1] == "search") {
        game_->chat.require_access(actor_, ChatOperation::read, group_);
        const auto found = game_->materials.search(actor_, args[2]);
        for (const auto& passage : found) {
            std::cout << passage.source << " / " << passage.chapter << " / 行 "
                      << passage.first_line << "–" << passage.last_line
                      << (passage.truncated ? "（节选）" : "") << "\n" << passage.text << "\n";
        }
        if (found.empty()) {
            std::cout << "未找到规则原文；已加载来源："
                      << game_->materials.sources(actor_).size() << "\n";
        }
    } else {
        throw std::invalid_argument("未知规则操作，/help 查看用法。");
    }
}

void Console::progress_command(const std::vector<std::string>& args) {
    require_size(args, 2, 6);
    if (args[1] == "show") {
        require_size(args, 2, 2);
        std::cout << game_->progress.context(actor_, group_) << "\n";
    } else if (args[1] == "set") {
        require_size(args, 6, 6);
        const std::vector<std::string> kinds{"location", "clue", "npc", "event", "pending"};
        const auto found = std::find(kinds.begin(), kinds.end(), args[3]);
        if (found == kinds.end() ||
            (args[4] != "public" && args[4] != "group" && args[4] != "keeper")) {
            throw std::invalid_argument("未知进度类型或范围，/help 查看用法。");
        }
        const auto visibility = args[4] == "public" ? ProgressVisibility::public_fact :
                                args[4] == "group" ? ProgressVisibility::group :
                                                     ProgressVisibility::keeper;
        game_->progress.update(actor_, {args[2], static_cast<ProgressKind>(found - kinds.begin()),
                                       args[5], visibility,
                                       visibility == ProgressVisibility::group ? group_ : 0});
        std::cout << "进度已保存。\n";
    } else if (args[1] == "remove") {
        require_size(args, 3, 3);
        game_->progress.remove(actor_, args[2]);
        std::cout << "进度记录已删除。\n";
    } else if (args[1] == "save") {
        require_size(args, 3, 3);
        write_file(args[2], game_->progress.save(actor_));
        std::cout << "进度存档已保存：" << args[2] << "\n";
    } else if (args[1] == "load") {
        require_size(args, 3, 3);
        game_->progress.restore(actor_, read_file(args[2]));
        std::cout << "进度已恢复；仅恢复进度，相关群需已创建，角色卡需单独载入。\n";
    } else {
        throw std::invalid_argument("未知进度操作，/help 查看用法。");
    }
}

}  // namespace coctrpg::console
