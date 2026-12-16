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

Перевірка під Linux (Ubuntu 24.04, gcc) у контейнері Apple: `scripts/linux-test.sh`; пакети
завантажує хост, тож контейнерам мережа не потрібна.

## Спробувати з командного рядка

`beresta` — CLI ядра, для розробки й скриптів (ключ береться з `$BERESTA_KEY` або з файлу
`<бібліотека>.key`, який робить `init`).

```bash
B=build/tools/cli/beresta
$B -l ~/notes.db init                       # нова бібліотека; друкує ключ відновлення
$B -l ~/notes.db new "# Покупки
- [ ] молоко #дім"
$B -l ~/notes.db ls
$B -l ~/notes.db search мол
$B -l ~/notes.db edit <id>                  # у $EDITOR
$B -l ~/notes.db sync dir:/Volumes/Shared/beresta     # або s3://, webdav://, relays://
```

Другий пристрій: `BERESTA_KEY="<ключ відновлення>" beresta -l other.db sync <той самий URI>`.
Усі команди — `beresta -h`.

## Синхронізація в реальному часі

Relay — Cloudflare Worker + Durable Object + R2 на безкоштовному плані:
[relay/README.md](relay/README.md). Його секрет виводиться з ключа бібліотеки
(`beresta relay-secret`), тож пристрою досить ключа відновлення й адреси.

## Для UI

Публічний API — [include/beresta/beresta.h](include/beresta/beresta.h) (Swift імпортує його
напряму): бібліотека, папки, нотатки, теги, пошук, редактор з позиціями в UTF-16 (AppKit/UIKit)
або в символах (GTK), undo, стилі Markdown, вкладення, синхронізація. На Apple запити до сховища
виконує URLSession: ядро лише видає їх (`brs_lib_sync_next`) і приймає відповіді.

## Стан

Розробка ядра, грудень 2026. Що вже зроблено і що лишилось — у [docs/status.md](docs/status.md).
