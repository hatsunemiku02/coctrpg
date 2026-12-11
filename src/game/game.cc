#include "coctrpg/game.h"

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
      chat(chat_permissions),
      progress_permissions(admin_id_, kp_id_, chat),
      characters(character_permissions),
      dice(dice_permissions),
      combat(character_permissions, characters),
      materials(material_permissions, std::move(config.retriever)),
      scenario_materials(scenario_permissions, std::move(config.scenario_retriever)),
      progress(progress_permissions),
      tool_robot("tools", chat, characters, dice, &materials, &progress, &scenario_materials),
      participants(chat, &tool_robot),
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
    scenario_materials.load(admin_id_, std::move(config.scenario));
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
}

}  // namespace coctrpg
