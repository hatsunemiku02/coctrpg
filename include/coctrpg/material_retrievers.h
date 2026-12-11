#pragma once

#include "coctrpg/materials.h"

namespace coctrpg {

std::unique_ptr<MaterialRetriever> make_keyword_retriever();
enum class Fts5Tokenization { words, trigram };
// 构建未启用 FTS5 或初始化失败时抛出异常。
std::unique_ptr<MaterialRetriever> make_fts5_retriever(
    Fts5Tokenization tokenization = Fts5Tokenization::words);

}  // namespace coctrpg
