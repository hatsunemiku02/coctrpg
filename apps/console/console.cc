#include "console.h"

#include "config.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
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

GameConfig game_config(bool local, const std::filesystem::path& config_path) {
    if (local) {
        return {};
    }
    auto config = load_config(config_path);
    std::cout << "模型：" << config.kp_agent->model.name << "\n";
    return config;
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

void print_combat(const CombatState& combat) {
    std::cout << "第 " << combat.round << " 轮，当前行动者："
              << combat.order.at(combat.turn) << "\n";
}

}  // namespace

void Console::print_help() {
    std::cout
        << "用法：coctrpg_cli [--local | --config 配置文件] [--help]\n"
        << "--local：无需密钥，模拟多个真人；默认模式使用 AI KP。\n"
        << "默认配置：config/local.json，不存在时使用 config/example.json。\n"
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
        << "/reply [AI的ID]                 请求指定 AI 回应，默认 kp\n"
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
        << "普通文字发送到当前群；群内有 AI KP 时，默认请求它回应。\n"
        << "/roll 和 /card 作为聊天消息发送，机器人以发起者权限执行并回复。\n"
        << "主群默认有工具机器人 tools；其他群可用 /invite tools 邀请。\n"
        << "工具命令不自动请求 AI，执行后可用 /reply 让 AI 读取结果。\n"
        << "真人 KP 模式由 KP 管理游戏；AI KP 模式由真人 PL 管理。\n"
        << "角色卡与进度可各自保存 JSON；进度存档不包含群、聊天、卡片或骰点记录。\n";
}

Console::Console(bool local, const std::filesystem::path& config_path)
    : game_(game_config(local, config_path)),
      actor_(game_.admin_id()),
      group_(game_.main_group_id()) {
    std::cout << "CoC TRPG · " << (local ? "本地真人模式" : "AI KP 模式") << "\n"
              << "当前真人 " << actor_ << "，管理员 " << game_.admin_id()
              << "，当前群 " << group_ << "；/help 查看命令。\n"
              << "已加载规则来源：" << game_.materials.sources(actor_).size() << "\n";
}

void Console::run() {
    std::string line;
    while (std::cout << actor_ << "@" << group_ << "> " << std::flush,
           std::getline(std::cin, line)) {
        const auto input = trim(line);
        if (input.empty()) {
            continue;
        }
        try {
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
            std::cerr << "操作失败：" << error.what() << "\n";
        }
    }
    std::cout << "\n已退出。聊天历史与战斗记录仅保存在内存中。\n";
}

void Console::reply(const std::string& id) {
    const auto history = game_.chat.messages(actor_, group_);
    const auto last = history.empty() ? 0 : history.back().id;
    const auto print_tools = [&] {
        for (const auto& message : game_.chat.messages(actor_, group_)) {
            if (message.id > last &&
                game_.chat.participant(message.sender_id).type == ParticipantType::robot) {
                std::cout << game_.chat.participant(message.sender_id).name << "：\n"
                          << message.text << "\n";
            }
        }
    };
    ModelReply result;
    try {
        result = game_.participants.agent(id).respond(game_.chat, group_);
    } catch (...) {
        print_tools();
        throw;
    }
    print_tools();
    std::cout << game_.chat.participant(id).name << "：\n" << result.text << "\n"
              << "[耗时 " << result.elapsed.count() << " ms";
    if (result.prompt_tokens) {
        std::cout << "，输入 " << *result.prompt_tokens << " token";
    }
    if (result.completion_tokens) {
        std::cout << "，输出 " << *result.completion_tokens << " token";
    }
    std::cout << "]\n";
}

void Console::send(const std::string& text) {
    game_.chat.send_message(actor_, group_, text);
    std::cout << "消息已发送。\n";
    // 控制台根据当前群选择是否调用 KP 的 AI 回应接口。
    const auto group = game_.chat.group(actor_, group_);
    for (const auto& id : group.members) {
        if (id == game_.kp_id() && game_.chat.participant(id).type == ParticipantType::ai) {
            try {
                reply(id);
            } catch (const std::exception& error) {
                std::cerr << "AI 回应失败：" << error.what()
                          << "\n已发送的消息仍保留；可用 /reply 重新请求回应。\n";
            }
            break;
        }
    }
}

std::optional<RobotReply> Console::send_tool_command(const std::string& text) {
    const auto message = game_.chat.send_message(actor_, group_, text);
    const auto group = game_.chat.group(actor_, group_);
    for (const auto& id : group.members) {
        if (id == game_.tool_robot.participant_id()) {
            auto result = game_.tool_robot.handle(group_, message.id);
            if (result) {
                std::cout << game_.chat.participant(id).name << "：\n"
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
        print_combat(game_.combat.start(
            actor_, std::vector<std::string>(args.begin() + 2, args.end())));
    } else if (args[1] == "next") {
        require_size(args, 2, 2);
        print_combat(game_.combat.next(actor_));
    } else if (args[1] == "stop") {
        require_size(args, 2, 2);
        game_.combat.stop(actor_);
        std::cout << "战斗已结束。\n";
    } else if (args[1] == "show") {
        require_size(args, 2, 2);
        const auto combat = game_.combat.read(actor_);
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
    } else if (cmd == "/people") {
        require_size(args, 1, 1);
        for (const auto& person : game_.chat.participants()) {
            std::cout << person.id << " / " << person.name << " / "
                      << (person.type == ParticipantType::ai ? "AI" :
                          person.type == ParticipantType::robot ? "机器人" : "真人");
            if (person.id == game_.admin_id()) {
                std::cout << " / 管理员";
            }
            std::cout << "\n";
        }
    } else if (cmd == "/add") {
        require_size(args, 3, 4);
        const auto role = args.size() == 3 || args[3] == "pl" ? GameRole::pl :
                          args[3] == "npc" ? GameRole::npc :
                          throw std::invalid_argument("角色必须是 pl 或 npc。");
        game_.add_participant(actor_, {args[1], args[2], ParticipantType::human}, role);
        std::cout << "真人已添加：" << args[1] << "\n";
    } else if (cmd == "/kick") {
        require_size(args, 2, 2);
        game_.remove_participant(actor_, args[1]);
        std::cout << "参与者已移出游戏：" << args[1] << "\n";
    } else if (cmd == "/admin") {
        require_size(args, 2, 2);
        game_.transfer_admin(actor_, args[1]);
        std::cout << "当前管理员：" << game_.admin_id() << "\n";
    } else if (cmd == "/as") {
        require_size(args, 2, 2);
        const auto& participant = game_.chat.participant(args[1]);
        if (!participant.active || participant.type != ParticipantType::human) {
            throw std::invalid_argument("真人入口只能切换为活动的真人身份。");
        }
        actor_ = args[1];
        std::cout << "当前真人：" << actor_ << "；/groups 查看可读群，/use 切换。\n";
    } else if (cmd == "/groups") {
        require_size(args, 1, 1);
        for (const auto& group : game_.chat.groups(actor_)) {
            std::cout << group.id << " / " << group.name << " /";
            for (const auto& member : group.members) {
                std::cout << " " << member;
            }
            std::cout << "\n";
        }
    } else if (cmd == "/group") {
        require_size(args, 2, args.size());
        group_ = game_.chat.create_group(
            actor_, args[1], std::vector<std::string>(args.begin() + 2, args.end()));
        std::cout << "群已创建，当前群：" << group_ << "\n";
    } else if (cmd == "/use") {
        require_size(args, 2, 2);
        const auto target = number<GroupId>(args[1]);
        const auto group = game_.chat.group(actor_, target);
        group_ = target;
        std::cout << "当前群：" << group_ << " / " << group.name << "\n";
    } else if (cmd == "/invite" || cmd == "/remove") {
        require_size(args, 2, 2);
        if (cmd == "/invite") {
            game_.chat.add_member(actor_, group_, args[1]);
        } else {
            game_.chat.remove_member(actor_, group_, args[1]);
        }
        std::cout << "群成员已更新。\n";
    } else if (cmd == "/history") {
        require_size(args, 1, 1);
        for (const auto& message : game_.chat.messages(actor_, group_)) {
            std::cout << "#" << message.id << " "
                      << game_.chat.participant(message.sender_id).name << "："
                      << message.text << "\n";
        }
    } else if (cmd == "/reply") {
        require_size(args, 1, 2);
        // 发起者也必须能读目标群，避免通过显示 AI 回复绕过读取权限。
        game_.chat.group(actor_, group_);
        reply(args.size() == 2 ? args[1] : game_.kp_id());
    } else if (cmd == "/reset") {
        require_size(args, 1, 1);
        game_.chat.clear_messages(actor_, group_);
        std::cout << "当前群历史已清空，AI 提示词、场景资料与已保存进度保留。\n";
    } else if (cmd == "/rules") {
        rules_command(args);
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
        game_.materials.load(actor_, {{std::filesystem::path(args[2]).filename().string(),
                                       read_file(args[2])}});
        std::cout << "规则资料已加载；该资料可供全团检索。\n";
    } else if (args[1] == "search") {
        game_.chat.require_access(actor_, ChatOperation::read, group_);
        const auto found = game_.materials.search(actor_, args[2]);
        for (const auto& passage : found) {
            std::cout << passage.source << " / " << passage.chapter << " / 行 "
                      << passage.first_line << "–" << passage.last_line
                      << (passage.truncated ? "（节选）" : "") << "\n" << passage.text << "\n";
        }
        if (found.empty()) {
            std::cout << "未找到规则原文；已加载来源："
                      << game_.materials.sources(actor_).size() << "\n";
        }
    } else {
        throw std::invalid_argument("未知规则操作，/help 查看用法。");
    }
}

void Console::progress_command(const std::vector<std::string>& args) {
    require_size(args, 2, 6);
    if (args[1] == "show") {
        require_size(args, 2, 2);
        std::cout << game_.progress.context(actor_, group_) << "\n";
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
        game_.progress.update(actor_, {args[2], static_cast<ProgressKind>(found - kinds.begin()),
                                       args[5], visibility,
                                       visibility == ProgressVisibility::group ? group_ : 0});
        std::cout << "进度已保存。\n";
    } else if (args[1] == "remove") {
        require_size(args, 3, 3);
        game_.progress.remove(actor_, args[2]);
        std::cout << "进度记录已删除。\n";
    } else if (args[1] == "save") {
        require_size(args, 3, 3);
        write_file(args[2], game_.progress.save(actor_));
        std::cout << "进度存档已保存：" << args[2] << "\n";
    } else if (args[1] == "load") {
        require_size(args, 3, 3);
        game_.progress.restore(actor_, read_file(args[2]));
        std::cout << "进度已恢复；仅恢复进度，相关群需已创建，角色卡需单独载入。\n";
    } else {
        throw std::invalid_argument("未知进度操作，/help 查看用法。");
    }
}

}  // namespace coctrpg::console
