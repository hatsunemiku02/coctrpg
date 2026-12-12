#include "coctrpg/character_manager.h"
#include "state.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

namespace coctrpg {
namespace {

using Json = nlohmann::json;

void require_text(const std::string& text, const char* field) {
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) {
        throw std::invalid_argument(std::string(field) + "不能为空。");
    }
}

void validate_strings(const std::vector<std::string>& strings, const char* field) {
    for (const auto& text : strings) {
        require_text(text, field);
    }
}

int integer_value(const Json& value) {
    if (value.is_number_unsigned()) {
        if (value.get<std::uint64_t>() <=
            static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
            return static_cast<int>(value.get<std::uint64_t>());
        }
    } else if (value.is_number_integer()) {
        const auto number = value.get<std::int64_t>();
        if (number >= std::numeric_limits<int>::min() &&
            number <= std::numeric_limits<int>::max()) {
            return static_cast<int>(number);
        }
    }
    throw std::invalid_argument("角色数值必须是 int 范围内的整数。");
}

}  // namespace

CharacterManager::CharacterManager(CharacterAuthorization& authorization, Records records)
    : authorization_(authorization), records_(std::move(records)) {}

void CharacterManager::create(const std::string& actor, CharacterCard card) {
    require_access(actor, CharacterOperation::create, card.id);
    require_text(card.id, "角色卡 ID");
    require_text(card.name, "角色卡名称");
    for (const auto& value : card.values) {
        require_text(value.first, "数值字段名");
    }
    validate_strings(card.items, "物品");
    validate_strings(card.tags, "状态标签");
    const auto id = card.id;
    if (!characters_.emplace(id, std::move(card)).second) {
        throw std::invalid_argument("角色卡 ID 已存在：" + id);
    }
    authorization_.character_created(actor, id);
    record(records_, "character_changed",
           {{"actor", actor}, {"id", id}, {"before", nullptr}, {"after", characters_.at(id)}});
}

const CharacterCard& CharacterManager::find(const std::string& id) const {
    const auto found = characters_.find(id);
    if (found == characters_.end()) {
        throw std::invalid_argument("角色卡不存在：" + id);
    }
    return found->second;
}

CharacterCard CharacterManager::read(const std::string& actor,
                                     const std::string& id) const {
    require_access(actor, CharacterOperation::read, id);
    return find(id);
}

std::vector<CharacterCard> CharacterManager::list(const std::string& actor) const {
    std::vector<CharacterCard> result;
    for (const auto& entry : characters_) {
        if (authorization_.allows(actor, CharacterOperation::read, entry.first)) {
            result.push_back(entry.second);
        }
    }
    return result;
}

std::string CharacterManager::save(const std::string& actor, const std::string& id) const {
    require_access(actor, CharacterOperation::read, id);
    const auto& card = find(id);
    return Json{{"id", card.id}, {"name", card.name}, {"values", card.values},
                {"items", card.items}, {"tags", card.tags},
                {"background", card.background}}.dump(2);
}

std::string CharacterManager::load(const std::string& actor, const std::string& json) {
    require_access(actor, CharacterOperation::create, {});
    const auto document = Json::parse(json, nullptr, false);
    if (!document.is_object() || !document.contains("id") ||
        !document["id"].is_string() || !document.contains("name") ||
        !document["name"].is_string() || !document.contains("values") ||
        !document["values"].is_object()) {
        throw std::invalid_argument("角色卡 JSON 必须包含 id、name 和 values。");
    }
    CharacterCard card;
    card.id = document["id"].get<std::string>();
    card.name = document["name"].get<std::string>();
    if (document.contains("background")) {
        if (!document["background"].is_string()) {
            throw std::invalid_argument("角色背景 background 必须是字符串。");
        }
        card.background = document["background"].get<std::string>();
    }
    for (auto entry = document["values"].begin(); entry != document["values"].end();
         ++entry) {
        card.values.emplace(entry.key(), integer_value(entry.value()));
    }
    for (const auto* field : {"items", "tags"}) {
        if (!document.contains(field)) {
            continue;
        }
        if (!document[field].is_array()) {
            throw std::invalid_argument(std::string(field) + " 必须是字符串数组。");
        }
        auto& destination = std::string(field) == "items" ? card.items : card.tags;
        for (const auto& value : document[field]) {
            if (!value.is_string()) {
                throw std::invalid_argument(std::string(field) + " 必须是字符串数组。");
            }
            destination.push_back(value.get<std::string>());
        }
    }
    const auto id = card.id;
    create(actor, std::move(card));
    return id;
}

int CharacterManager::change_value(const std::string& actor, const std::string& id,
                                   const std::string& field, int delta) {
    require_access(actor, CharacterOperation::write, id);
    find(id);
    auto& values = characters_.at(id).values;
    const auto found = values.find(field);
    if (found == values.end()) {
        throw std::invalid_argument("角色卡没有字段：" + field);
    }
    const auto next = static_cast<std::int64_t>(found->second) + delta;
    if (next < std::numeric_limits<int>::min() ||
        next > std::numeric_limits<int>::max()) {
        throw std::overflow_error("角色数值变更超出 int 范围。");
    }
    const auto before = characters_.at(id);
    found->second = static_cast<int>(next);
    record(records_, "character_changed",
           {{"actor", actor}, {"id", id}, {"before", before}, {"after", characters_.at(id)}});
    return found->second;
}

void CharacterManager::set_items(const std::string& actor, const std::string& id,
                                 std::vector<std::string> items) {
    require_access(actor, CharacterOperation::write, id);
    find(id);
    validate_strings(items, "物品");
    const auto before = characters_.at(id);
    characters_.at(id).items = std::move(items);
    record(records_, "character_changed",
           {{"actor", actor}, {"id", id}, {"before", before}, {"after", characters_.at(id)}});
}

void CharacterManager::set_tags(const std::string& actor, const std::string& id,
                                std::vector<std::string> tags) {
    require_access(actor, CharacterOperation::write, id);
    find(id);
    validate_strings(tags, "状态标签");
    const auto before = characters_.at(id);
    characters_.at(id).tags = std::move(tags);
    record(records_, "character_changed",
           {{"actor", actor}, {"id", id}, {"before", before}, {"after", characters_.at(id)}});
}

void CharacterManager::require_access(const std::string& actor,
                                      CharacterOperation operation,
                                      const std::string& id) const {
    if (!authorization_.allows(actor, operation, id)) {
        throw std::runtime_error("没有执行此操作的权限。");
    }
}

nlohmann::json CharacterManager::save_state() const {
    return characters_;
}
void CharacterManager::restore_state(const std::string& actor, const nlohmann::json& value) {
    state::require(value.is_object());
    characters_.clear();
    for (auto it = value.begin(); it != value.end(); ++it) {
        const auto id = load(actor, it.value().dump());
        state::require(id == it.key());
    }
}

}  // namespace coctrpg
