# SQLite

本项目直接编译官方 SQLite **3.55.0** amalgamation 源码，未修改 `sqlite3.c` 和 `sqlite3.h`。
开启 `SQLITE_ENABLE_FTS5`，关闭运行时扩展加载；构建为进程内静态库。

- 官方源包：https://sqlite.org/2026/sqlite-amalgamation-3550000.zip
- 官方下载页：https://sqlite.org/download.html
- 源包 SHA3-256：`d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214`
- `sqlite3.c` SHA256：`d16663a4682aed21b2e595c68d94758b94c1efba655636093cf18f12b4c1df5a`
- `sqlite3.h` SHA256：`40f64c4288bb9ec835d5f8926bfcbb610e715af625d4041a4d82beaaa3945ed6`

SQLite 的交付代码与文档由作者置于公有领域，不要求购买许可证，允许复制、修改、编译、
分发和商业使用。原文件顶部保留官方声明。

官方说明：https://sqlite.org/copyright.html

FTS5 文档：https://sqlite.org/fts5.html
