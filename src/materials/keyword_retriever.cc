#include "coctrpg/material_retrievers.h"

#include <algorithm>
#include <sstream>
#include <utility>

namespace coctrpg {
namespace {

std::string lowercase(std::string text) {
    for (auto& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

class KeywordRetriever final : public MaterialRetriever {
public:
    void replace(const std::vector<RuleExcerpt>& passages) override {
        std::vector<Passage> next;
        next.reserve(passages.size());
        for (const auto& passage : passages) {
            next.push_back({lowercase(passage.text), lowercase(passage.chapter)});
        }
        passages_.swap(next);
    }

    std::vector<RetrievalHit> search(const std::string& query, int limit) const override {
        std::istringstream words(lowercase(query));
        std::vector<std::string> terms;
        std::string word;
        while (words >> word) {
            if (std::find(terms.begin(), terms.end(), word) == terms.end()) {
                terms.push_back(word);
            }
        }
        std::vector<std::pair<int, RetrievalHit>> matches;
        for (std::size_t i = 0; i < passages_.size(); ++i) {
            const auto& passage = passages_[i];
            int score = 0;
            std::optional<std::size_t> offset;
            for (const auto& term : terms) {
                const auto hit = passage.text.find(term);
                if (hit != std::string::npos) {
                    ++score;
                    offset = std::min(offset.value_or(hit), hit);
                }
                score += passage.chapter.find(term) != std::string::npos ? 3 : 0;
            }
            if (score > 0) {
                matches.push_back({score, {i, offset}});
            }
        }
        std::stable_sort(matches.begin(), matches.end(), [](const auto& a, const auto& b) {
            return a.first > b.first;
        });
        std::vector<RetrievalHit> result;
        for (const auto& match : matches) {
            if (result.size() == static_cast<std::size_t>(limit)) {
                break;
            }
            result.push_back(match.second);
        }
        return result;
    }

private:
    struct Passage {
        std::string text;
        std::string chapter;
    };
    std::vector<Passage> passages_;
};

}  // namespace

std::unique_ptr<MaterialRetriever> make_keyword_retriever() {
    return std::make_unique<KeywordRetriever>();
}

}  // namespace coctrpg
