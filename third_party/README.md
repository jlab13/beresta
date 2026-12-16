# Сторонні джерела

Лежать у репозиторії, щоб збірка під Linux, macOS та iOS не залежала від системних пакетів.
Компілюються з вимкненими попередженнями (`third_party/CMakeLists.txt`).

| Бібліотека | Версія | Звідки | SHA-256 архіву | Що взято |
|---|---|---|---|---|
| SQLite | 3.55.0 | https://sqlite.org/2026/sqlite-amalgamation-3550000.zip | `c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782` | `sqlite3.c`, `sqlite3.h`, `sqlite3ext.h` |
| tree-sitter | 0.27.3 | https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v0.27.3.tar.gz | `4aa0c32f52ea3088a26e96caded6c663ff8f10069a0e11011f15f320c0e0e0d7` | `lib/src`, `lib/include`, `LICENSE` |
| tree-sitter-markdown | 0.5.4 | https://github.com/tree-sitter-grammars/tree-sitter-markdown/archive/refs/tags/v0.5.4.tar.gz | `481ce2c1cce7b1130bc8455c186052bd0fa461f1ff488666994c6a3da7fca2ac` | `tree-sitter-markdown/src` → `block/`, `tree-sitter-markdown-inline/src` → `inline/`, `LICENSE` |
| utf8proc | 2.12.0 | https://github.com/JuliaStrings/utf8proc/archive/refs/tags/v2.12.0.tar.gz | `f564011d38b2888d583d510b08e69ffa15aa117155db1b9b49ef1dfe1fa25111` | `utf8proc.c`, `utf8proc_data.c`, `utf8proc.h`, `LICENSE.md` |

Латка в tree-sitter-markdown (`block/scanner.c`, позначена `beresta:`): клітинка рядка
роздільників таблиці мусить мати `-`, як у GFM. Без неї рядок порожніх клітинок (`|   |   |`)
починав нову таблицю, і рядок над ним ставав її заголовком.

Із системи (pkg-config) беруться libsodium, zstd і, лише для транспортів на десктопі, libcurl.
Для iOS їх доведеться зібрати окремо (libsodium має `dist-build/apple-xcframework.sh`).
