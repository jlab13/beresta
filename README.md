# Beresta

Нотатки на кшталт Apple Notes для Linux, macOS, iOS та iPadOS: Markdown, плоскі папки й теги,
чеклісти, таблиці, вкладення. Працює локально; синхронізація між пристроями необов'язкова і
наскрізно зашифрована. Для неї досить будь-якого «тупого» сховища: S3-сумісного (Cloudflare R2,
Backblaze B2, MinIO), WebDAV (Nextcloud, Synology), теки Syncthing або Dropbox. Можна також
розгорнути власний Worker у Cloudflare і отримувати зміни в реальному часі.

Назва — від берестяних грамот: записок, списків і листів на корі берези часів Русі.

Цей репозиторій — ядро на C11 (усе, крім UI): сховище, текстовий CRDT, Markdown, пошук,
шифрування, синхронізація, транспорти, CLI та relay-Worker. Як усе влаштовано і чому —
[docs/design.md](docs/design.md); формати — [docs/format.md](docs/format.md).

## Збірка

Потрібні CMake ≥ 3.22, Ninja, компілятор C11 і через pkg-config: libsodium, zstd, libcurl.

```bash
brew install cmake ninja pkg-config libsodium zstd curl     # macOS
sudo apt install cmake ninja-build pkg-config libsodium-dev libzstd-dev libcurl4-openssl-dev  # Ubuntu

cmake -S . -B build -G Ninja -DBRS_SANITIZE=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

SQLite, tree-sitter, tree-sitter-markdown і utf8proc лежать у `third_party/` (версії в
[third_party/README.md](third_party/README.md)).

Перевірка під Linux у контейнері Apple: `scripts/linux-test.sh`.

## Стан

Розробка ядра, грудень 2026. Що вже зроблено і що лишилось — у [docs/status.md](docs/status.md).
