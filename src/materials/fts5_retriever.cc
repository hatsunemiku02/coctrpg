#include "coctrpg/material_retrievers.h"
#include "materials/query_terms.h"

#include <sqlite3.h>

#include <algorithm>
#include <exception>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace coctrpg {
namespace {

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
using Tokenizer = std::unique_ptr<Fts5Tokenizer, void (*)(Fts5Tokenizer*)>;

struct QueryTokens {
    std::vector<std::string> terms;
    std::exception_ptr error;
};

int collect_token(void* context, int, const char* text, int size, int, int) noexcept {
    auto& tokens = *static_cast<QueryTokens*>(context);
    try {
        std::string term(text, static_cast<std::size_t>(size));
        if (std::find(tokens.terms.begin(), tokens.terms.end(), term) == tokens.terms.end()) {
            tokens.terms.push_back(std::move(term));
        }
        return SQLITE_OK;
    } catch (...) {
        // C 回调边界不能传播 C++ 异常。
        tokens.error = std::current_exception();
        return SQLITE_NOMEM;
    }
}

struct MatchPosition {
    const std::vector<std::string>& terms;
    std::optional<std::size_t> offset;
};

int locate_token(void* context, int, const char* text, int size, int start, int) noexcept {
    auto& match = *static_cast<MatchPosition*>(context);
    for (const auto& term : match.terms) {
        if (term.size() == static_cast<std::size_t>(size) &&
            term.compare(0, term.size(), text, static_cast<std::size_t>(size)) == 0) {
            const auto offset = static_cast<std::size_t>(start);
            match.offset = std::min(match.offset.value_or(offset), offset);
        }
    }
    return SQLITE_OK;
}

std::string expression(const std::vector<std::string>& terms) {
    std::string result;
    for (const auto& term : terms) {
        result += result.empty() ? "\"" : " OR \"";
        for (const char c : term) {
            if (c == '"') {
                result += '"';
            }
            result += c;
        }
        result += '"';
    }
    return result;
}

class Fts5Retriever final : public MaterialRetriever {
public:
    explicit Fts5Retriever(Fts5Tokenization tokenization)
        : database_(nullptr, sqlite3_close), tokenizer_(nullptr, nullptr),
          tokenization_(tokenization) {
        sqlite3* database = nullptr;
        const auto status = sqlite3_open(":memory:", &database);
        database_.reset(database);
        check(status);
        execute(tokenization_ == Fts5Tokenization::trigram
                    ? "CREATE VIRTUAL TABLE rules USING fts5(chapter, text, tokenize='trigram')"
                    : "CREATE VIRTUAL TABLE rules USING fts5(chapter, text, tokenize='unicode61')");

        // 使用 SQLite 自己的分词器，查询分词与索引的大小写、Unicode 处理一致。
        fts5_api* api = nullptr;
        auto statement = prepare("SELECT fts5(?1)");
        check(sqlite3_bind_pointer(statement.get(), 1, &api, "fts5_api_ptr", nullptr));
        step(statement.get());
        if (!api) {
            throw std::runtime_error("SQLite 未提供 FTS5 分词接口。");
        }
        void* context = nullptr;
        check(api->xFindTokenizer(api, tokenization_ == Fts5Tokenization::trigram
                                         ? "trigram" : "unicode61", &context, &functions_));
        Fts5Tokenizer* tokenizer = nullptr;
        const auto created = functions_.xCreate(context, nullptr, 0, &tokenizer);
        tokenizer_ = Tokenizer(tokenizer, functions_.xDelete);
        check(created);
    }

    void replace(const std::vector<RuleExcerpt>& passages) override {
        if (passages.size() > static_cast<std::size_t>(
                                  std::numeric_limits<sqlite3_int64>::max())) {
            throw std::invalid_argument("规则段落数量超出 SQLite 索引范围。");
        }
        execute("BEGIN");
        try {
            execute("DELETE FROM rules");
            auto insert = prepare("INSERT INTO rules(rowid, chapter, text) VALUES(?1, ?2, ?3)");
            for (std::size_t i = 0; i < passages.size(); ++i) {
                check(sqlite3_bind_int64(insert.get(), 1, static_cast<sqlite3_int64>(i + 1)));
                bind_text(insert.get(), 2, passages[i].chapter);
                bind_text(insert.get(), 3, passages[i].text);
                step(insert.get());
                check(sqlite3_reset(insert.get()));
            }
            execute("COMMIT");
        } catch (...) {
            // DELETE 和 INSERT 同属事务，异常时旧索引继续有效。
            sqlite3_exec(database_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    }

    std::vector<RetrievalHit> search(const std::string& query, int limit) const override {
        if (tokenization_ == Fts5Tokenization::trigram)
            return search_trigram(query, limit);
        QueryTokens tokens;
        const auto status = functions_.xTokenize(
            tokenizer_.get(), &tokens, FTS5_TOKENIZE_QUERY,
            query.data(), text_size(query), collect_token);
        if (tokens.error) {
            std::rethrow_exception(tokens.error);
        }
        check(status);
        if (tokens.terms.empty()) {
            return {};
        }
        // MATCH 语法仅由已转义的词构成；SQL 与查询参数分别传递。
        auto statement = prepare(
            "SELECT rowid, text FROM rules WHERE rules MATCH ?1 "
            // 继承章节的图注也会命中标题；正文相关性优先，章节用于后续排序。
            "ORDER BY bm25(rules, 0.0, 1.0), bm25(rules, 3.0, 1.0), rowid LIMIT ?2");
        bind_text(statement.get(), 1, expression(tokens.terms));
        check(sqlite3_bind_int(statement.get(), 2, limit));
        std::vector<RetrievalHit> result;
        while (step(statement.get()) == SQLITE_ROW) {
            const auto row = sqlite3_column_int64(statement.get(), 0);
            if (row <= 0) {
                throw std::runtime_error("SQLite FTS5 返回了无效的段落 ID。");
            }
            std::optional<std::size_t> offset;
            const auto size = sqlite3_column_bytes(statement.get(), 1);
            if (size > 1800) {
                const auto* text = sqlite3_column_text(statement.get(), 1);
                if (!text) {
                    throw std::runtime_error("SQLite FTS5 无法读取命中正文。");
                }
                QueryTokens position_tokens;
                check(functions_.xTokenize(tokenizer_.get(), &position_tokens,
                                          FTS5_TOKENIZE_QUERY, query.data(),
                                          text_size(query), collect_token));
                if (position_tokens.error) {
                    std::rethrow_exception(position_tokens.error);
                }
                MatchPosition match{position_tokens.terms, std::nullopt};
                check(functions_.xTokenize(tokenizer_.get(), &match, FTS5_TOKENIZE_DOCUMENT,
                                          reinterpret_cast<const char*>(text), size, locate_token));
                offset = match.offset;
            }
            result.push_back({static_cast<std::size_t>(row - 1), offset});
        }
        return result;
    }

private:
    std::vector<RetrievalHit> search_trigram(const std::string& query, int limit) const {
        const auto terms = materials::query_terms(query);
        std::vector<std::string> indexed, short_terms;
        for (const auto& term : terms) {
            const auto count = std::count_if(term.begin(), term.end(), [](unsigned char c) {
                return (c & 0xc0) != 0x80;
            });
            (count >= 3 ? indexed : short_terms).push_back(term);
        }
        if (terms.empty() || limit <= 0) return {};
        // 长词仍走 trigram 索引；双字词用参数化子串查询补齐，再统一排序。
        std::string sql;
        int parameter = 1;
        if (!indexed.empty()) {
            sql = "SELECT rowid, lower(text), lower(chapter) FROM rules WHERE rules MATCH ?1";
            ++parameter;
        }
        if (!short_terms.empty()) {
            if (!sql.empty()) sql += " UNION ";
            sql += "SELECT rowid, lower(text), lower(chapter) FROM rules WHERE ";
            for (std::size_t i = 0; i < short_terms.size(); ++i) {
                if (i) sql += " OR ";
                const auto p = "?" + std::to_string(parameter++);
                sql += "instr(lower(text), " + p + ") > 0 OR instr(lower(chapter), " + p + ") > 0";
            }
        }
        auto statement = prepare(sql.c_str());
        parameter = 1;
        if (!indexed.empty()) bind_text(statement.get(), parameter++, expression(indexed));
        for (const auto& term : short_terms) bind_text(statement.get(), parameter++, term);
        std::vector<std::pair<int, RetrievalHit>> hits;
        while (step(statement.get()) == SQLITE_ROW) {
            const auto row = sqlite3_column_int64(statement.get(), 0);
            if (row <= 0) throw std::runtime_error("SQLite FTS5 返回了无效的段落 ID。");
            const std::string text(reinterpret_cast<const char*>(
                sqlite3_column_text(statement.get(), 1)));
            const std::string chapter(reinterpret_cast<const char*>(
                sqlite3_column_text(statement.get(), 2)));
            int score = 0;
            std::optional<std::size_t> offset;
            for (const auto& term : terms) {
                const auto start = text.find(term);
                if (start != std::string::npos) {
                    ++score;
                    offset = std::min(offset.value_or(start), start);
                }
                if (chapter.find(term) != std::string::npos) score += 3;
            }
            if (score == 0) {
                // trigram 支持完整 Unicode 大小写折叠，SQLite lower 只处理 ASCII。
                // 保留索引已确认的命中，使用同一分词器定位原文。
                score = 1;
                QueryTokens tokens;
                check(functions_.xTokenize(tokenizer_.get(), &tokens, FTS5_TOKENIZE_QUERY,
                                          query.data(), text_size(query), collect_token));
                if (tokens.error) std::rethrow_exception(tokens.error);
                MatchPosition match{tokens.terms, std::nullopt};
                check(functions_.xTokenize(tokenizer_.get(), &match, FTS5_TOKENIZE_DOCUMENT,
                                          text.data(), text_size(text), locate_token));
                offset = match.offset;
            }
            hits.push_back({score, {static_cast<std::size_t>(row - 1), offset}});
        }
        std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first :
                                       a.second.passage_index < b.second.passage_index;
        });
        std::vector<RetrievalHit> result;
        for (const auto& hit : hits) {
            if (result.size() >= static_cast<std::size_t>(limit)) break;
            result.push_back(hit.second);
        }
        return result;
    }

    void check(int status) const {
        if (status != SQLITE_OK) {
            throw std::runtime_error(
                std::string("SQLite FTS5 操作失败：") +
                (database_ ? sqlite3_errmsg(database_.get()) : sqlite3_errstr(status)));
        }
    }

    void execute(const char* sql) const {
        check(sqlite3_exec(database_.get(), sql, nullptr, nullptr, nullptr));
    }

    Statement prepare(const char* sql) const {
        sqlite3_stmt* raw = nullptr;
        const auto status = sqlite3_prepare_v2(database_.get(), sql, -1, &raw, nullptr);
        Statement statement(raw, sqlite3_finalize);
        check(status);
        return statement;
    }

    int step(sqlite3_stmt* statement) const {
        const auto status = sqlite3_step(statement);
        if (status != SQLITE_ROW && status != SQLITE_DONE) {
            check(status);
        }
        return status;
    }

    static int text_size(const std::string& text) {
        if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            throw std::invalid_argument("规则文本长度超出 SQLite 参数范围。");
        }
        return static_cast<int>(text.size());
    }

    void bind_text(sqlite3_stmt* statement, int index, const std::string& text) const {
        check(sqlite3_bind_text(statement, index, text.data(), text_size(text), SQLITE_TRANSIENT));
    }

    Database database_;
    fts5_tokenizer functions_{};
    Tokenizer tokenizer_;
    Fts5Tokenization tokenization_;
};

}  // namespace

std::unique_ptr<MaterialRetriever> make_fts5_retriever(Fts5Tokenization tokenization) {
    return std::make_unique<Fts5Retriever>(tokenization);
}

}  // namespace coctrpg
