#include "coctrpg/material_retrievers.h"
#include "coctrpg/scenario_library.h"

#include <charconv>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
struct Authorization : coctrpg::MaterialAuthorization {
    bool allows_load(const std::string&) const override { return true; }
};

std::size_t number(const char* text) {
    std::size_t value = 0;
    const auto end = text + std::char_traits<char>::length(text);
    const auto parsed = std::from_chars(text, end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        throw std::invalid_argument("参数必须是非负整数。");
    return value;
}
}

int main(int argc, char** argv) {
    try {
        if (argc < 2 || std::string(argv[1]) == "--help") {
            std::cout << "独立剧本工具（不调用模型）\n"
                      << "coctrpg_scenario prepare 输入.md/txt/目录 输出.json\n"
                      << "coctrpg_scenario list 资料库.json\n"
                      << "coctrpg_scenario search 资料库.json \"关键词\" [1～5]\n"
                      << "coctrpg_scenario read 资料库.json 小节ID [section|neighbors|chapter] [offset]\n"
                      << "coctrpg_scenario read 资料库.json full [offset]\n"
                      << "PDF 导入：python3 scripts/scenario-tool.py prepare 输入.pdf 输出.json\n"
                      << "末尾加 --keyword 可使用关键词后端。\n";
            return 0;
        }
        bool keyword = false;
        if (std::string(argv[argc - 1]) == "--keyword") { keyword = true; --argc; }
        const std::string command = argv[1];
        Authorization authorization;
        coctrpg::ScenarioLibrary library(authorization, keyword ?
            coctrpg::make_keyword_retriever() :
            coctrpg::make_fts5_retriever(coctrpg::Fts5Tokenization::trigram));
        if (argc < 3) throw std::invalid_argument("缺少输入资料，使用 --help 查看用法。");
        library.load_file("local", argv[2]);
        nlohmann::json result;
        if (command == "prepare" && argc == 4) {
            const auto path = std::filesystem::path(argv[3]);
            if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
            // 先写临时文件，再替换；失败不会截断已有资料库。
            const auto temporary = path.string() + ".pending";
            std::ofstream output(temporary, std::ios::binary);
            if (!output || !(output << library.save("local").dump(2) << '\n'))
                throw std::runtime_error("无法写入剧本资料库。");
            output.close();
            if (!output) throw std::runtime_error("无法完成资料库写入。");
            std::filesystem::rename(temporary, path);
            std::cout << "剧本已整理：" << path.string() << "，"
                      << library.directory("local").size() << " 个小节。\n";
            return 0;
        } else if (command == "list" && argc == 3) {
            result = library.directory("local");
        } else if (command == "search" && (argc == 4 || argc == 5)) {
            const auto limit = argc == 5 ? number(argv[4]) : 3;
            if (limit < 1 || limit > 5) throw std::invalid_argument("limit 必须为 1～5。");
            result = library.search("local", argv[3], static_cast<int>(limit));
        } else if (command == "read" && argc >= 4 && argc <= 6) {
            const bool full = std::string(argv[3]) == "full";
            if (full && argc > 5) throw std::invalid_argument("全文读取参数数量错误。");
            result = library.read("local", full ? "" : argv[3],
                full ? "full" : argc >= 5 ? argv[4] : "section",
                full ? argc == 5 ? number(argv[4]) : 0 : argc == 6 ? number(argv[5]) : 0);
        } else throw std::invalid_argument("命令或参数数量错误，使用 --help 查看用法。");
        std::cout << result.dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "剧本工具失败：" << error.what() << '\n';
        return 1;
    }
}
