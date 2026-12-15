#include "coctrpg/game.h"
#include "state.h"

#include <stdexcept>
#include <utility>

namespace coctrpg {
namespace {

void validate_participant(const Participant& participant,
                          const std::optional<AgentConfig>& config) {
    if (participant.type != ParticipantType::human && participant.type != ParticipantType::ai) {
        throw std::invalid_argument("游戏参与者必须是真人或 AI。");
    }
    if (participant.type == ParticipantType::ai && !config) {
        throw std::invalid_argument("AI 参与者必须提供模型配置。");
    }
    if (participant.type == ParticipantType::human && config) {
        throw std::invalid_argument("真人参与者不能绑定模型。");
    }
}

}  // namespace

Game::Game(GameConfig config)
    : admin_id_(config.kp.type == ParticipantType::human ? config.kp.id : config.pl.id),
      kp_id_(config.kp.id),
      chat_permissions(admin_id_, kp_id_),
      character_permissions(admin_id_),
      dice_permissions(admin_id_),
      material_permissions(admin_id_),
      scenario_permissions(admin_id_, &kp_id_),
      chat(chat_permissions, config.records),
      progress_permissions(admin_id_, kp_id_, chat),
      characters(character_permissions, config.records),
      dice(dice_permissions, config.records),
      combat(character_permissions, characters, config.records),
      materials(material_permissions, std::move(config.retriever), config.records),
      scenario_materials(scenario_permissions, std::move(config.scenario_retriever),
                         config.records),
      progress(progress_permissions, config.records),
      retrieval_approvals(admin_id_, chat),
      tool_robot("tools", chat, characters, dice, &materials, &progress, &scenario_materials,
                 &retrieval_approvals),
      participants(chat, &tool_robot, std::move(config.agent_factory)),
      responses(chat, participants, config.response_schedule) {
    validate_participant(config.kp, config.kp_agent);
    if (config.pl.type != ParticipantType::human) {
        throw std::invalid_argument("首版游戏必须有一个真人 PL。");
    }
    validate_participant(config.pl, std::nullopt);
    if (config.kp.id == config.pl.id || config.kp.id == tool_robot.participant_id() ||
        config.pl.id == tool_robot.participant_id()) {
        throw std::invalid_argument("KP、PL 和机器人必须使用不同的 ID。");
    }
    const auto pl_id = config.pl.id;
    participants.add(std::move(config.kp), GameRole::kp, std::move(config.kp_agent));
    participants.add(std::move(config.pl), GameRole::pl);
    configure_defaults(kp_id_, GameRole::kp);
    configure_defaults(pl_id, GameRole::pl);
    chat.add_participant({tool_robot.participant_id(), "游戏工具机器人", ParticipantType::robot});
    main_group_id_ = chat.create_group(admin_id_, "主群",
                                      {kp_id_, pl_id, tool_robot.participant_id()});
    materials.load(admin_id_, std::move(config.rules));
    if (!config.scenario_library.empty())
        scenario_materials.load_file(admin_id_, config.scenario_library);
    else scenario_materials.load(admin_id_, config.scenario);
    if (chat.participant(kp_id_).type == ParticipantType::ai) {
        responses.watch(kp_id_);
    }
}

void Game::require_admin(const std::string& actor) const {
    if (actor != admin_id_ || !chat.participant(actor).active ||
        chat.participant(actor).type != ParticipantType::human) {
        throw std::runtime_error("只有真人管理员可以执行此操作。");
    }
}

void Game::configure_defaults(const std::string& id, GameRole role) {
    const bool kp = role == GameRole::kp;
    const bool player = kp || role == GameRole::pl;
    chat_permissions.set_actions(id, {player, false});
    character_permissions.set_actions(id, {player, kp, kp, kp});
    dice_permissions.set_allowed(id, true);
}

void Game::add_participant(const std::string& actor, Participant participant, GameRole role,
                           std::optional<AgentConfig> config) {
    require_admin(actor);
    if (role != GameRole::pl && role != GameRole::npc) {
        throw std::invalid_argument("只能添加 PL 或 NPC；当前游戏只有一个 KP。");
    }
    validate_participant(participant, config);
    const auto id = participant.id;
    participants.add(std::move(participant), role, std::move(config));
    configure_defaults(id, role);
    if (role == GameRole::pl) {
        chat.add_member(actor, main_group_id_, id);
    }
}

void Game::remove_participant(const std::string& actor, const std::string& id) {
    require_admin(actor);
    if (id == admin_id_) {
        throw std::invalid_argument("请先把管理员交接给另一位真人，再移除当前管理员。");
    }
    if (id == kp_id_) {
        throw std::invalid_argument("不能移除当前游戏的 KP。");
    }
    participants.remove(actor, id);
    chat_permissions.revoke_participant(id);
    character_permissions.revoke_participant(id);
    dice_permissions.set_allowed(id, false);
}

void Game::transfer_admin(const std::string& actor, const std::string& new_admin_id) {
    require_admin(actor);
    const auto& participant = chat.participant(new_admin_id);
    const auto role = participants.role(new_admin_id);
    if (!participant.active || participant.type != ParticipantType::human ||
        role == GameRole::npc) {
        throw std::invalid_argument("管理员必须是活动的真人 KP 或 PL。");
    }
    admin_id_ = new_admin_id;
    record(chat.records(), "admin_transferred", {{"from", actor}, {"to", new_admin_id}});
}

nlohmann::json Game::save_state(const std::string& actor) const {
    require_admin(actor);
    nlohmann::json snapshot{{"format", "coctrpg.game"}, {"version", 1},
            {"admin", admin_id_}, {"kp", kp_id_}, {"main_group", main_group_id_},
            {"chat", chat.save_state()}, {"characters", characters.save_state()},
            {"progress", nlohmann::json::parse(progress.save(actor))},
            {"combat", combat.save_state()}, {"participants", participants.save_state()},
            {"chat_permissions", chat_permissions.save_state()},
            {"character_permissions", character_permissions.save_state()},
            {"dice_permissions", dice_permissions.save_state()},
            {"responses", responses.save_state()}, {"tools", tool_robot.save_state()},
            {"log_directory", chat.records() ? chat.records()->directory().string() : ""}};
    return chat.records() ? chat.records()->sanitize(std::move(snapshot)) : snapshot;
}

void Game::restore_state(const nlohmann::json& value) {
    state::require(value.at("format") == "coctrpg.game" && value.at("version") == 1);
    state::require(value.at("chat").at("participants").at(kp_id_).at("type") ==
                   static_cast<int>(chat.participant(kp_id_).type),
                   "存档 KP 类型与当前配置不匹配。");
    Recorder::Scope scope({{"operation", "restore_candidate"}});
    chat.restore_state(value.at("chat"));
    admin_id_ = value.at("admin").get<std::string>();
    state::require(value.at("kp") == kp_id_, "存档 KP 与当前配置不匹配。");
    main_group_id_ = state::integer(value.at("main_group"));
    const auto& admin = chat.participant(admin_id_);
    state::require(admin.active && admin.type == ParticipantType::human);
    state::require(chat.participant(kp_id_).active);
    const auto& robot = chat.participant(tool_robot.participant_id());
    state::require(robot.active && robot.type == ParticipantType::robot);
    chat.group(admin_id_, main_group_id_);
    characters.restore_state(admin_id_, value.at("characters"));
    progress.restore(admin_id_, value.at("progress").dump());
    combat.restore_state(admin_id_, value.at("combat"));
    chat_permissions.restore_state(value.at("chat_permissions"));
    character_permissions.restore_state(value.at("character_permissions"));
    dice_permissions.restore_state(value.at("dice_permissions"));
    // 模块完成类型检查后，核对权限引用，避免损坏存档凭空产生访问对象。
    const auto validate_people = [&](const auto& object) {
        for (auto it = object.begin(); it != object.end(); ++it) {
            state::require(chat.participant(it.key()).active);
        }
    };
    validate_people(value.at("chat_permissions").at("actions"));
    validate_people(value.at("chat_permissions").at("groups"));
    validate_people(value.at("character_permissions").at("actions"));
    validate_people(value.at("character_permissions").at("characters"));
    for (auto it = value.at("chat_permissions").at("groups").begin();
         it != value.at("chat_permissions").at("groups").end(); ++it) {
        for (const auto& access : it.value()) {
            state::require(access.is_array() && access.size() == 2);
            chat.group(admin_id_, state::integer(access.at(0)));
        }
    }
    for (auto it = value.at("character_permissions").at("characters").begin();
         it != value.at("character_permissions").at("characters").end(); ++it) {
        for (auto card = it.value().begin(); card != it.value().end(); ++card) {
            characters.read(admin_id_, card.key());
        }
    }
    for (const auto& id : value.at("dice_permissions")) {
        state::require(chat.participant(id.get<std::string>()).active);
    }
    participants.restore_state(value.at("participants"));
    state::require(participants.role(kp_id_) == GameRole::kp &&
                   participants.role(admin_id_) != GameRole::npc);
    responses.restore_state(value.at("responses"));
    tool_robot.restore_state(value.at("tools"));
}

}  // namespace coctrpg
