#pragma once

#include "coctrpg/materials.h"

#include <filesystem>

namespace coctrpg {

// 一份小节可以跨多个原文件；出处始终指向原文。
struct ScenarioPart {
    RuleExcerpt excerpt;
    bool continuation = false;
    std::size_t pdf_page = 0;
};

struct ScenarioSection {
    std::string id;
    std::string title;
    std::string chapter;
    int level = 0;
    std::vector<ScenarioPart> parts;
};

// 独立资料模块。身份权限由调用者注入，不认识 KP、PL 或审批。
class ScenarioLibrary {
public:
    ScenarioLibrary(MaterialAuthorization& authorization,
                    std::unique_ptr<MaterialRetriever> retriever, Records records = {});
    void load(const std::string& actor, const std::vector<RuleSource>& sources);
    void load_file(const std::string& actor, const std::filesystem::path& input);
    nlohmann::json save(const std::string& actor) const;
    std::vector<std::string> sources(const std::string& actor) const;
    nlohmann::json directory(const std::string& actor) const;
    std::string context(const std::string& actor) const;
    nlohmann::json search(const std::string& actor, const std::string& query, int limit = 3) const;
    // offset/next_offset 是 UTF-8 字节位置；全文与章节读取可连续分页。
    nlohmann::json read(const std::string& actor, const std::string& section_id,
                        const std::string& scope = "section", std::size_t offset = 0,
                        std::size_t max_bytes = 6000) const;

private:
    void require_read(const std::string& actor) const;
    void replace(std::vector<ScenarioSection> sections);
    std::vector<std::size_t> select(const std::string& id, const std::string& scope) const;
    nlohmann::json window(const std::vector<std::size_t>& selected,
                          std::size_t offset, std::size_t max_bytes) const;
    MaterialAuthorization& authorization_;
    std::unique_ptr<MaterialRetriever> retriever_;
    Records records_;
    std::vector<ScenarioSection> sections_;
    std::uint64_t revision_ = 0;
};

}  // namespace coctrpg
