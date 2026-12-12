#pragma once

#include "coctrpg/record.h"

#include <map>
#include <string>
#include <vector>

namespace coctrpg {

struct CharacterCard {
    // 角色卡的唯一标识，与聊天参与者 ID 分开。
    std::string id;
    std::string name;
    std::map<std::string, int> values;
    std::vector<std::string> items;
    std::vector<std::string> tags;
    // 玩家提供的职业、经历与人物关系；不包含剧本隐藏资料。
    std::string background{};
};

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(CharacterCard, id, name, values, items, tags, background)

enum class CharacterOperation { create, read, write };

class CharacterAuthorization {
public:
    virtual ~CharacterAuthorization() = default;
    virtual bool allows(const std::string& actor, CharacterOperation operation,
                        const std::string& character) const = 0;
    virtual void character_created(const std::string&, const std::string&) {}
};

class CharacterManager {
public:
    explicit CharacterManager(CharacterAuthorization& authorization, Records records = {});
    nlohmann::json save_state() const;
    void restore_state(const std::string& actor, const nlohmann::json& state);

    void create(const std::string& actor, CharacterCard card);
    CharacterCard read(const std::string& actor, const std::string& id) const;
    std::vector<CharacterCard> list(const std::string& actor) const;
    std::string save(const std::string& actor, const std::string& id) const;
    std::string load(const std::string& actor, const std::string& json);
    int change_value(const std::string& actor, const std::string& id,
                     const std::string& field, int delta);
    void set_items(const std::string& actor, const std::string& id,
                   std::vector<std::string> items);
    void set_tags(const std::string& actor, const std::string& id,
                  std::vector<std::string> tags);

private:
    void require_access(const std::string& actor, CharacterOperation operation,
                        const std::string& id) const;
    const CharacterCard& find(const std::string& id) const;

    CharacterAuthorization& authorization_;
    Records records_;
    std::map<std::string, CharacterCard> characters_;
};

}  // namespace coctrpg
