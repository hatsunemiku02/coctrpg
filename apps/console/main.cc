#include "coctrpg/game.h"

#include "config.h"

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

void print_help() {
    std::cout
        << "用法：coctrpg_cli [--local | --config 配置文件] [--help]\n"
        << "--local：无需密钥，模拟多个真人；默认模式使用 AI KP。\n"
        << "默认配置：config/local.json，不存在时使用 config/example.json。\n"
        << "带空格的名称或物品用双引号包住。\n\n"
        << "/people                         查看参与者\n"
        << "/add ID 名称                    添加真人 PL\n"
        << "/as ID                          切换当前真人\n"
        << "/groups                         查看有权读取的群\n"
        << "/group 名称 [成员ID ...]        建群，创建者自动加入\n"
        << "/use 群ID                       切换当前群\n"
        << "/invite ID | /remove ID         当前群成员管理（创建者）\n"
        << "/history                        读取当前群历史\n"
        << "/reply [AI的ID]                 请求指定 AI 回应，默认 kp\n"
        << "/reset                          清空当前群历史\n"
        << "/roll 数量 面数 [修正项]        真实掷骰\n"
        << "/card create ID 名称 [字段=值 ...]  创建角色卡\n"
        << "/card show ID                   查看角色卡\n"
        << "/card change ID 字段 差量       修改已有数值\n"
        << "/card items ID [物品 ...]       设置物品列表\n"
        << "/card tags ID [标签 ...]        设置状态标签\n"
        << "/card save ID 文件 | /card load 文件  JSON 保存/载入\n"
        << "/combat start 角色卡ID ...      按给定顺序开始战斗\n"
        << "/combat show | next | stop      查看/推进/结束战斗\n"
        << "/help | /quit                   帮助/退出\n\n"
        << "普通文字发送到当前群；群内有 AI KP 时，默认请求它回应。\n"
        << "聊天和战斗仅保存在内存中；角色卡可单独保存为 JSON。\n";
}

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

void configure_local_access(coctrpg::Game& game, const std::string& id) {
    game.chat_permissions.set_actions(id, {true, true});
    game.character_permissions.set_actions(id, {true, true});
    game.dice_permissions.set_allowed(id, true);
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

void print_combat(const coctrpg::CombatState& combat) {
    std::cout << "第 " << combat.round << " 轮，当前行动者："
              << combat.order.at(combat.turn) << "\n";
}

class Console {
public:
    Console(bool local, const std::filesystem::path& config_path) {
        game_.participants.add({"player", "玩家", coctrpg::ParticipantType::human},
                               coctrpg::GameRole::pl);
        game_.participants.add({"kp", "KP", local ? coctrpg::ParticipantType::human
                                                  : coctrpg::ParticipantType::ai},
                               coctrpg::GameRole::kp);
        configure_local_access(game_, "player");
        configure_local_access(game_, "kp");
        if (!local) {
            auto config = coctrpg::console::load_config(config_path);
            std::cout << "模型：" << config.model.name << "\n";
            game_.participants.bind_agent("kp", std::move(config));
        }
        group_ = game_.chat.create_group(actor_, "主群", {"kp"});
        std::cout << "CoC TRPG · " << (local ? "本地真人模式" : "AI KP 模式") << "\n"
                  << "当前真人 player，当前群 " << group_ << "；/help 查看命令。\n";
    }

    void run() {
        std::string line;
        while (std::cout << actor_ << "@" << group_ << "> " << std::flush,
               std::getline(std::cin, line)) {
            const auto input = trim(line);
            if (input.empty()) {
                continue;
            }
            try {
                if (input.front() == '/') {
                    if (!command(arguments(input))) {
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

private:
    void reply(const std::string& id) {
        const auto result = game_.participants.agent(id).respond(game_.chat, group_);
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

    void send(const std::string& text) {
        game_.chat.send_message(actor_, group_, text);
        std::cout << "消息已发送。\n";
        // 控制台选择是否请求 KP；聊天模块本身不唤醒任何 AI。
        const auto group = game_.chat.group(actor_, group_);
        for (const auto& id : group.members) {
            if (id == "kp" && game_.chat.participant(id).type == coctrpg::ParticipantType::ai) {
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

    void card_command(const std::vector<std::string>& args) {
        require_size(args, 2, args.size());
        const auto& operation = args[1];
        if (operation == "create") {
            require_size(args, 4, args.size());
            coctrpg::CharacterCard card;
            card.id = args[2];
            card.name = args[3];
            for (std::size_t index = 4; index < args.size(); ++index) {
                const auto separator = args[index].find('=');
                if (separator == std::string::npos) {
                    throw std::invalid_argument("角色字段格式须为 字段=整数。");
                }
                const auto key = args[index].substr(0, separator);
                if (!card.values.emplace(key, number<int>(args[index].substr(separator + 1)))
                         .second) {
                    throw std::invalid_argument("角色字段重复：" + key);
                }
            }
            game_.characters.create(actor_, std::move(card));
            std::cout << "角色卡已创建：" << args[2] << "\n";
        } else if (operation == "show") {
            require_size(args, 3, 3);
            std::cout << game_.characters.save(actor_, args[2]) << "\n";
        } else if (operation == "change") {
            require_size(args, 5, 5);
            const auto value = game_.characters.change_value(
                actor_, args[2], args[3], number<int>(args[4]));
            std::cout << args[3] << " = " << value << "\n";
        } else if (operation == "items" || operation == "tags") {
            require_size(args, 3, args.size());
            std::vector<std::string> values(args.begin() + 3, args.end());
            if (operation == "items") {
                game_.characters.set_items(actor_, args[2], std::move(values));
            } else {
                game_.characters.set_tags(actor_, args[2], std::move(values));
            }
            std::cout << "角色资料已更新。\n";
        } else if (operation == "save") {
            require_size(args, 4, 4);
            write_file(args[3], game_.characters.save(actor_, args[2]));
            std::cout << "角色卡已保存：" << args[3] << "\n";
        } else if (operation == "load") {
            require_size(args, 3, 3);
            const auto id = game_.characters.load(actor_, read_file(args[2]));
            std::cout << "角色卡已载入：" << id << "\n";
        } else {
            throw std::invalid_argument("未知角色卡操作，/help 查看用法。");
        }
    }

    void combat_command(const std::vector<std::string>& args) {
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

    bool command(const std::vector<std::string>& args) {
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
                          << (person.type == coctrpg::ParticipantType::ai ? "AI" : "真人")
                          << "\n";
            }
        } else if (cmd == "/add") {
            require_size(args, 3, 3);
            // 本地终端同时承担模拟器管理入口；模型不能调用身份配置操作。
            game_.participants.add({args[1], args[2], coctrpg::ParticipantType::human},
                                   coctrpg::GameRole::pl);
            configure_local_access(game_, args[1]);
            std::cout << "真人已添加：" << args[1] << "\n";
        } else if (cmd == "/as") {
            require_size(args, 2, 2);
            if (game_.chat.participant(args[1]).type != coctrpg::ParticipantType::human) {
                throw std::invalid_argument("真人入口不能切换为 AI 身份。");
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
            const auto target = number<coctrpg::GroupId>(args[1]);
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
            reply(args.size() == 2 ? args[1] : "kp");
        } else if (cmd == "/reset") {
            require_size(args, 1, 1);
            game_.chat.clear_messages(actor_, group_);
            std::cout << "当前群历史已清空，AI 提示词与初始场景保留。\n";
        } else if (cmd == "/roll") {
            require_size(args, 3, 4);
            const auto result = game_.dice.roll(
                actor_, {number<int>(args[1]), number<int>(args[2]),
                         args.size() == 4 ? number<int>(args[3]) : 0});
            std::cout << "骰点：";
            for (const auto value : result.rolls) {
                std::cout << " " << value;
            }
            std::cout << "；总值：" << result.total << "\n";
        } else if (cmd == "/card") {
            card_command(args);
        } else if (cmd == "/combat") {
            combat_command(args);
        } else {
            throw std::invalid_argument("未知命令，/help 查看用法。");
        }
        return true;
    }

    coctrpg::Game game_;
    std::string actor_ = "player";
    coctrpg::GroupId group_ = 0;
};

}  // namespace

int main(int argc, char* argv[]) {
    try {
        bool local = false;
        std::filesystem::path config_path;
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            if (argument == "--help" || argument == "-h") {
                print_help();
                return 0;
            }
            if (argument == "--local") {
                local = true;
            } else if (argument == "--config" && index + 1 < argc) {
                config_path = argv[++index];
            } else {
                throw std::runtime_error("无效参数：" + argument);
            }
        }
        if (local && !config_path.empty()) {
            throw std::invalid_argument("--local 与 --config 不能同时使用。");
        }
        if (config_path.empty()) {
            config_path = std::filesystem::exists("config/local.json")
                              ? "config/local.json" : "config/example.json";
        }
        Console console(local, config_path);
        console.run();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "启动失败：" << error.what() << "\n";
        return 1;
    }
}
