#pragma once

#include "coctrpg/chat.h"

#include <map>

namespace coctrpg {

enum class ProgressKind { location, clue, npc, event, pending };
enum class ProgressVisibility { public_fact, group, keeper };
enum class ProgressOperation { read, write, save, restore };

struct ProgressFact {
    std::string id;
    ProgressKind kind = ProgressKind::event;
    std::string text;
    ProgressVisibility visibility = ProgressVisibility::group;
    GroupId group = 0;
};

class ProgressAuthorization {
public:
    virtual ~ProgressAuthorization() = default;
    virtual bool allows(const std::string& actor, ProgressOperation operation,
                        ProgressVisibility visibility, GroupId group) const = 0;
};

// 程序持有的当前事实；与聊天历史独立，不自动裁定规则或推进剧情。
class Progress {
public:
    explicit Progress(ProgressAuthorization& authorization, Records records = {});
    std::vector<ProgressFact> read(const std::string& actor, GroupId group) const;
    // 返回实际保存的记录，供调用者发送变更回执。
    nlohmann::json update(const std::string& actor, ProgressFact fact);
    void remove(const std::string& actor, const std::string& id);
    std::string context(const std::string& actor, GroupId group) const;
    std::string save(const std::string& actor) const;
    void restore(const std::string& actor, const std::string& json);

private:
    void require_access(const std::string& actor, ProgressOperation operation,
                        ProgressVisibility visibility, GroupId group) const;
    void validate(const std::map<std::string, ProgressFact>& facts) const;

    ProgressAuthorization& authorization_;
    Records records_;
    std::map<std::string, ProgressFact> facts_;
};

}  // namespace coctrpg
