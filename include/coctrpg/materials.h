#pragma once

#include "coctrpg/record.h"

#include <cstddef>
#include <memory>
#include <optional>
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
    virtual bool allows_read(const std::string&) const { return true; }
};

// 下标对应最近一次成功替换的段落；位置是原始正文中的 UTF-8 字节偏移。
struct RetrievalHit {
    std::size_t passage_index;
    std::optional<std::size_t> match_offset;
};

class MaterialRetriever {
public:
    virtual ~MaterialRetriever() = default;

    // 输入只在调用期间有效；失败必须保留旧索引，空集合清空索引。
    virtual void replace(const std::vector<RuleExcerpt>& passages) = 0;
    // 返回按相关性排序、去重且不超过 limit 的命中；故障应抛异常。
    virtual std::vector<RetrievalHit> search(const std::string& query, int limit) const = 0;
};

// 持有资料与出处，通过可替换后端检索原文；读取范围由授权对象决定。
class Materials {
public:
    explicit Materials(MaterialAuthorization& authorization,
                       std::unique_ptr<MaterialRetriever> retriever,
                       Records records = {}, std::string kind = "rules");
    void load(const std::string& actor, std::vector<RuleSource> sources);
    std::vector<std::string> sources(const std::string& actor) const;
    std::vector<RuleExcerpt> search(const std::string& actor,
                                  const std::string& query, int limit = 3) const;

private:
    MaterialAuthorization& authorization_;
    std::vector<RuleExcerpt> passages_;
    std::unique_ptr<MaterialRetriever> retriever_;
    Records records_;
    std::string kind_;
};

}  // namespace coctrpg
