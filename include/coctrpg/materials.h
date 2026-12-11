#pragma once

#include <string>
#include <vector>

namespace coctrpg {

struct RuleSource {
    std::string name;
    std::string text;
};

struct RuleExcerpt {
    std::string source;
    std::string chapter;
    std::size_t first_line = 0;
    std::size_t last_line = 0;
    std::string text;
    bool truncated = false;
};

class MaterialAuthorization {
public:
    virtual ~MaterialAuthorization() = default;
    virtual bool allows_load(const std::string& actor) const = 0;
};

// 公开规则资料的关键词检索。只返回原文，不解释规则、不生成页码。
class Materials {
public:
    explicit Materials(MaterialAuthorization& authorization);
    void load(const std::string& actor, RuleSource source);
    std::vector<std::string> sources() const;
    std::vector<RuleExcerpt> search(const std::string& query, int limit = 3) const;

private:
    MaterialAuthorization& authorization_;
    std::vector<RuleExcerpt> passages_;
};

}  // namespace coctrpg
