#include "coctrpg/material_retrievers.h"

#include <stdexcept>

namespace coctrpg {

std::unique_ptr<MaterialRetriever> make_fts5_retriever(Fts5Tokenization) {
    throw std::runtime_error("未启用 SQLite FTS5；请以 -DCOCTRPG_ENABLE_FTS5=ON 构建。");
}

}  // namespace coctrpg
