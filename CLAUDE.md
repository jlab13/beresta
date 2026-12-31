# Beresta

Apple Notes–like notes for Linux, macOS, iOS and iPadOS. This repo is the core: a C11 library
(storage, text CRDT, Markdown, search, E2EE sync) plus the desktop transports, a CLI and the
relay Worker, the macOS app (`apps/macos`: Objective-C + Cocoa/AppKit; never SwiftUI), the iOS and
iPadOS app (`apps/ios`: Objective-C + UIKit, one universal app, iOS 26+, Apple's HIG; never
SwiftUI) and the Linux app (`apps/linux`: plain C + GTK 4 + libadwaita, GNOME HIG). Talk
to the user in Ukrainian; docs/ and README.md are in Ukrainian, code and comments in English.

- `docs/design.md`: the architecture and every decision (the user's marked **(К)**: don't
  change those unless asked). `docs/format.md`: the binary formats (ops, CRDT, storage objects,
  blobs, the local database). `docs/relay.md`: the relay protocol.
- `docs/ui.md`: the UI contract (behaviour, keys for macOS and Linux, menus, strings, sizes) that
  the macOS, Linux and iOS apps follow (iOS differences in "iOS:" notes); update it with every UI
  change.
- The user put Claude in charge of everything (2026-12-16; the UI too, in its absence). Decisions
  made on the way go into docs/design.md §11 with the reason; the apps' architecture is §13
  (macOS), §14 (Linux) and §15 (iOS).

## Layout

```
include/beresta/   public headers: beresta.h (the API, src/api), sync.h (requests Apple performs), errors.h
src/util/          buffers, varint reader, ids, HLC, UTF-8/UTF-16 offsets, version vectors
src/crypto/        libsodium: subkeys, XChaCha20-Poly1305 seal/open, keyed BLAKE2b
src/crdt/          text CRDT (YjsMod/FugueMax) of a note
src/md/            Markdown (tree-sitter-markdown) -> style spans, title, tags, tasks, blob links
src/search/        utf8proc normalization, FTS5 index and query language
src/blob/          attachment encryption (secretstream), the recovery key
src/store/         SQLite model: notes, folders, tags, blobs, the op stream, undo, sync host
src/sync/          sans-IO sync engine: segments, manifests, snapshots on a dumb storage
src/transport/     desktop storages: dir, S3 (SigV4), WebDAV, relay (libcurl)
src/api/           libberesta: the public API over store + sync
tools/cli/         `beresta`, the command line client
relay/             Cloudflare Worker + Durable Object (storage in R2, realtime pokes)
apps/macos/        the macOS app: project.yml (xcodegen), Beresta/<part>/ (ObjC), BerestaTests/
apps/ios/          the iOS/iPadOS app: project.yml, Beresta/<part>/ (ObjC, UIKit), BerestaTests/,
                   BerestaUITests/ (XCUIAutomation)
apps/apple/        ObjC shared by both Apple apps: Core/ (BRSLibrary, BRSKeychain, BRSModel), parts
                   of Sync/ (settings, relay listener, QR, the controller's interface: each
                   app has its own implementation), Editor/BRSPasteMarkdown (rich paste
                   as Markdown), Attachments/BRSAttachmentFile (types, sizes, thumbnails),
                   Resources/ (the Core table)
apps/linux/        the Linux app: src/<part>/ (C, GTK 4 + libadwaita), tests/, data/, po/
tests/<module>/    one test directory per module; tests/test.h is the harness
third_party/       vendored SQLite, tree-sitter, tree-sitter-markdown, utf8proc (README: versions)
```

Each module is a static library `brs_<module>` made with `brs_module()` in its own
`src/<module>/CMakeLists.txt`; modules include each other as `"util/buf.h"`.

## Build and test

```
cmake -S . -B build -G Ninja -DBRS_SANITIZE=ON     # ASan + UBSan; -DBRS_WERROR=ON in checks
cmake --build build
ctest --test-dir build --output-on-failure        # -R <name> for one
```

System libraries via pkg-config (Homebrew here): libsodium, zstd, libcurl. Linux:
`scripts/linux-test.sh` builds and runs ctest in Apple's `container` (Ubuntu 24.04, gcc). The
containers on this Mac have no outbound network (vmnet NAT broken), so the host fetches and
verifies the .deb packages (`scripts/linux/fetch-debs.sh`, cached in ~/.cache/beresta) and the
container installs them offline. `tests/cli/test_cli.sh` is the end-to-end test (two or three
libraries through the CLI over dir, and S3/WebDAV when `rclone` is installed).

The app: `apps/macos/build.sh [build|test|run]` (xcodegen, then build-core.sh builds the core
into build/macos/<config>/lib/libberesta.a, then xcodebuild; `run` opens it on the test library
build/macos/testlib via `-BRSLibraryPath`/`-BRSKeyFile`, never the real one in the Keychain).
Beresta.xcodeproj is generated, not in git: add files on disk, never edit the project. To see the
UI from here (screen recording gives black): `apps/macos/snapshot.sh start`, then
`snapshot.sh shot "action newNote:" "type text" "crop x y w h"` prints PNG paths to Read,
`snapshot.sh stop` (its own library build/macos/snaplib; commands in Beresta/App/BRSSnapshot.h).

The iOS app: `apps/ios/build.sh [build|test|uitest|run|device]` (xcodegen; build-core.sh builds the core
for the SDK of the build into build/ios/<config>-<sdk>/lib/libberesta.a, with libsodium and zstd
that build-deps.sh compiles from pinned sources into ~/.cache/beresta; then xcodebuild on the
simulators `iPhone 18 Pro` and `iPad Pro 11-inch (M5)`, or $BRS_IPHONE / $BRS_IPAD). `test` runs
the XCTest unit tests, `uitest` the XCUIAutomation UI tests on both. To see its UI:
`apps/ios/snapshot.sh [--ipad] "launch seed" "tap <id or label>" "type text" "shot name" "dump"`
prints the paths of the PNGs and texts it took (steps in BerestaUITests/BRSSnapshotUITests.m;
`dump` is the accessibility tree, `audit` the accessibility audit). `build.sh device` signs a
Release build and installs it on the connected iPhone ($BRS_DEVICE for another), on its real
library; it needs `DEVELOPMENT_TEAM` in apps/ios/Local.xcconfig (not in git).

The Linux app builds with the core when GTK ≥ 4.16 and libadwaita ≥ 1.7 are found (Debian 13
here: `sudo apt install libgtk-4-dev libadwaita-1-dev libgtksourceview-5-dev libsecret-1-dev
libqrencode-dev libspelling-1-dev libzbar-dev`); binary `build/apps/linux/beresta-gtk`, tests
`ctest -R app_` (each on a display of its own, apps/linux/tests/headless.sh: Xvfb, or sway on the
headless backend where there is no X server). `apps/linux/build.sh [build|test|run|fast]` (`run`:
on the test library build/linux/testlib, its key in a file, never the real keyring; `fast`: the
same with an optimized build without the sanitizers, build/release). `apps/linux/bench.sh
[--library <db>]` times the start, a change of folder, opening a note, a key and a search in that
optimized build (on a library made for it, or a copy of the one given): run it before and after
a change that may cost time. To see its UI:
`apps/linux/snapshot.sh start --seed`, then `snapshot.sh shot "key ctrl+n" "type text" "shot"`
prints PNG paths to Read, `snapshot.sh stop` (Xvfb + openbox + xdotool + ImageMagick; where
there is no X server, a headless sway + grim, and apps/linux/tests/wlinput.c for the keys and the
pointer, which it builds with cc).

## Code conventions

- Style: `.clang-format` (the user's, from orion-sw/cored: LLVM, tabs, 140 columns). Run
  `clang-format -i` on every changed `.c`/`.h` (never on third_party/) before committing.
- Names: functions `brs_<module>_<verb>` (util and crypto have short ones: `brs_buf_*`,
  `brs_seal`). Opaque handles `typedef struct brs_x_t brs_x_t;`; other structs and enums are used
  as `struct brs_x_t` / `enum brs_x_t` (as in cored); constants `BRS_*`.
- Every function that can fail returns `int`: `BRS_OK` (0), a positive status (`BRS_DONE`) or a
  negative `enum brs_err_t` (include/beresta/errors.h). `BRS_TRY(expr)` propagates. Out
  parameters come last.
- Memory: check every allocation, free on every path; the tests run under ASan/UBSan.
- Decoding: everything from disk or the network goes through `brs_reader_t` (bounds-checked,
  sticky errors) and is authenticated (decrypted) before it is parsed. A malformed input is
  `BRS_ERR_CORRUPT`, never a crash or an assert.
- No printing from the library (tests and tools only), no global state beyond libsodium's init.
- Comments say why, lower-case start, as in cored; sections separated by
  `/* ==== title ==== */` blocks and two blank lines.
- Header guards `BRS_<DIR>_<FILE>_H`; system includes first, then ours.
- The app (Objective-C, ARC): classes `BRS<Name>`, one part per directory (`Core`, `Window`,
  `Sidebar`, `NoteList`, `Editor`, `Attachments`, `Sync`), imports as `"Core/BRSLibrary.h"`.
  Everything runs on the main thread. Menu and toolbar actions are the selectors of
  `App/BRSActions.h`, sent to the first responder. User-visible strings:
  `NSLocalizedStringFromTable(@"English text", @"<Part>", nil)` (English is the development
  language), translated in `Resources/uk.lproj/<Part>.strings`, one table per part. Same
  `.clang-format`.
- The iOS app (Objective-C, ARC, UIKit): the macOS app's rules, with the parts `App`, `Window`,
  `Sidebar`, `NoteList`, `Editor`, `Attachments`, `Sync` and the same string tables
  (`Resources/uk.lproj/<Part>.strings`, the same English keys and Ukrainian). Code shared with the
  Mac goes into apps/apple (Foundation; `Core/BRSPlatform.h` for the few UI classes). Layout by
  size class, never by device; system components first (Liquid Glass, Dynamic Type, Dark Mode and
  VoiceOver come with them). Every control a UI test touches gets an `accessibilityIdentifier`.
- The Linux app (C, GObject): types `Beresta<Name>` (`beresta_<name>_*`, never `brs_`), one part
  per directory as on macOS (`core`, `app`, `window`, `sidebar`, `notelist`, `editor`,
  `attachments`, `sync`), files `snake_case.c`, imports as `"core/library.h"`. UI built in code,
  libadwaita wherever it has a widget. Every call into the core on the main loop. Actions:
  `app/actions.h` (groups registered on a part's widget, routed by focus). User-visible strings:
  `C_("<Table>", "English text")` with the macOS table names (plurals `NPC_`); Linux-only ones
  with their Ukrainian in `apps/linux/po/uk/<Table>.strings` (`app_po_complete` fails without).
  Same `.clang-format`.
- Markdown (docs/, README.md): `prettier --write <files>` (Homebrew, Prettier 3 with its
  defaults: the same as the user's Zed does on save); never on third_party/. Don't break a line
  inside an inline `code` span: Prettier then prints the next line unindented (it renders the
  same, but reads oddly).

## Tests

`tests/<module>/CMakeLists.txt` with `brs_test(<name> <source> DEPS ...)`; `tests/test.h` gives
TEST/CHECK/RUN. Randomized tests take their seed from `BRS_TEST_SEED` and print it on failure.

## Git

- Branch `main`. Parallel agents work in worktrees `beresta-wt/<name>` beside the checkout
  (`~/src/c/beresta-wt` on the Mac, `~/src/beresta-wt` on the Linux machine) on branches
  `agent/<name>`, each touching only its own module, its tests and its part of the docs; the lead
  merges them into main.
- Commit messages: an imperative English summary line, a body if needed. **Never** a
  `Co-authored-by` trailer (the user's rule). clang-format before every commit.
