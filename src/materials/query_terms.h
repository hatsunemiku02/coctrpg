#pragma once

#include <algorithm>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace coctrpg::materials {

inline std::vector<std::string> query_terms(std::string query) {
    for (auto& c : query) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    for (const auto* separator : {"、", "，", "；", ",", ";"}) {
        const auto size = std::char_traits<char>::length(separator);
        for (std::size_t start = 0; (start = query.find(separator, start)) != std::string::npos;)
            query.replace(start, size, " ");
    }
    std::istringstream input(query);
    std::vector<std::string> terms;
    for (std::string term; input >> term;)
        if (std::find(terms.begin(), terms.end(), term) == terms.end())
            terms.push_back(std::move(term));
    return terms;
}

}  // namespace coctrpg::materials
