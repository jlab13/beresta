# Beresta

Нотатки на кшталт Apple Notes для Linux, macOS, iOS та iPadOS: Markdown, плоскі папки й теги,
чеклісти, таблиці, вкладення. Працює локально; синхронізація між пристроями необов'язкова і
наскрізно зашифрована. Для неї досить будь-якого «тупого» сховища: S3-сумісного (Cloudflare R2,
Backblaze B2, MinIO), WebDAV (Nextcloud, Synology), теки Syncthing або Dropbox. Можна також
розгорнути власний Worker у Cloudflare і отримувати зміни в реальному часі.

Назва — від берестяних грамот: записок, списків і листів на корі берези часів Русі.

Цей репозиторій — ядро на C11 (сховище, текстовий CRDT, Markdown, пошук, шифрування,
синхронізація, транспорти, CLI та relay-Worker), застосунок для macOS на Objective-C + Cocoa
(`apps/macos`), застосунок для iOS та iPadOS на Objective-C + UIKit (`apps/ios`) і застосунок для
Linux на C + GTK 4 + libadwaita (`apps/linux`). Як усе влаштовано і чому —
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

## Застосунок для macOS

Потрібні Xcode і `brew install xcodegen` (на додачу до залежностей ядра). macOS 14+, Apple
silicon.

```bash
apps/macos/build.sh            # збірка: build/macos/DerivedData/Build/Products/Debug/Beresta.app
apps/macos/build.sh test       # тести XCTest
apps/macos/build.sh run        # запуск на окремій тестовій бібліотеці (build/macos/testlib)
```

Проєкт Xcode генерується з `apps/macos/project.yml` і в git не лежить. Ключ справжньої бібліотеки
застосунок тримає в Keychain.

## Застосунок для iOS та iPadOS

Один універсальний застосунок для iPhone та iPad (`apps/ios`), iOS 26+. Потрібні Xcode з
симуляторами iOS і `brew install xcodegen`; libsodium і zstd для iOS `apps/ios/build-deps.sh`
сам збирає з вихідних кодів (кеш у `~/.cache/beresta`).

```bash
apps/ios/build.sh              # збірка для симулятора (з тестами)
apps/ios/build.sh test         # модульні тести XCTest на симуляторах iPhone та iPad
apps/ios/build.sh uitest       # UI-тести XCUIAutomation на обох
apps/ios/build.sh run          # запуск у симуляторі на окремій тестовій бібліотеці
apps/ios/build.sh device       # Release на справжній iPhone: підпис, встановлення, запуск
```

Для пристрою потрібні:

- своя команда розробника: `DEVELOPMENT_TEAM = <team id>` у `apps/ios/Local.xcconfig` (не в git;
  підійде й безплатна) і вхід у її акаунт в Xcode (Settings → Apple Accounts);
- iPhone з iOS 26+, під'єднаний кабелем, з довірою до цього Mac і ввімкненим режимом розробника
  (Параметри → Приватність і безпека → Режим розробника). Інший пристрій, зокрема iPad:
  `BRS_DEVICE=<назва або UDID>`.

Першого разу треба ще довіритися розробнику на самому пристрої: Параметри → Загальні → VPN і
керування пристроєм. З безплатною командою профіль діє 7 днів: далі застосунок не запускається,
доки не виконати `build.sh device` знову. Нотатки при цьому лишаються; видалення застосунку їх
стирає.

## Застосунок для Linux

C + GTK 4 + libadwaita (`apps/linux`), збирається разом з ядром, коли є GTK ≥ 4.16 і
libadwaita ≥ 1.7 (Debian 13, Fedora 42, Ubuntu 25.04):

```bash
sudo apt install libgtk-4-dev libadwaita-1-dev libgtksourceview-5-dev libsecret-1-dev \
    libqrencode-dev libspelling-1-dev libzbar-dev
apps/linux/build.sh            # збірка: build/apps/linux/beresta-gtk
apps/linux/build.sh test       # тести (кожен на власному дисплеї: Xvfb або безголовий sway)
apps/linux/build.sh run        # запуск на окремій тестовій бібліотеці (build/linux/testlib)
apps/linux/build.sh fast       # те саме оптимізованою збіркою без санітайзерів
apps/linux/bench.sh            # заміри: запуск, зміна папки, відкриття нотатки, набір, пошук
```

Правопис перевіряє libspelling словниками enchant: українською — `sudo apt install hunspell-uk`,
мова — з локалі або з контекстного меню поля.

Ключ справжньої бібліотеки застосунок тримає в keyring (libsecret). `cmake --install build`
ставить його разом із `.desktop`, іконками, схемами GSettings і перекладом.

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

Другий пристрій: `beresta pair <URI>` на першому друкує текст для QR-коду (ключ і адреса
сховища, без паролів), `beresta -l other.db join "<текст>"` на другому створює бібліотеку; далі
`sync` з тим самим URI. Замість тексту підійде й ключ відновлення. Усі команди — `beresta -h`.

WebDAV і relay по `http://` дозволені лише на localhost; для іншого хоста без TLS потрібен явний
`?insecure=1`.

## Синхронізація в реальному часі

Relay — Cloudflare Worker + Durable Object + R2 на безкоштовному плані:
[relay/README.md](relay/README.md). Його секрет виводиться з ключа бібліотеки
(`beresta relay-secret`), тож пристрою досить ключа відновлення й адреси.

## Для UI

Публічний API — [include/beresta/beresta.h](include/beresta/beresta.h); Objective-C (застосунок
`apps/macos`) і GTK викликають його напряму. Що в ньому:
бібліотека, папки, нотатки (сортування, сторінки, теги, мініатюра), пошук, редактор з позиціями в
UTF-16 (AppKit/UIKit) або в символах (GTK), undo, стилі Markdown, команди редагування (Enter у
списку, відступи, жирний, заголовки, чеклісти), вкладення, кілька вікон однієї нотатки,
сполучення пристроїв через QR, синхронізація. На macOS і десктопі синк іде на робочому потоці
(`brs_lib_sync_start` + `brs_lib_sync_pump`); на iOS запити до сховища виконуватиме URLSession:
ядро лише видає їх (`brs_lib_sync_next`) і приймає відповіді. Як цим користуватися з UI, описано в
[docs/api.md](docs/api.md): сценарії, потоки, IME, коди помилок.

## Стан

Розробка ядра й застосунків, грудень 2026. Що вже зроблено і що лишилось — у [docs/status.md](docs/status.md).
