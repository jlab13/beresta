# Beresta: як UI користується API

Цей документ — для того, хто пише UI: SwiftUI/AppKit/UIKit на Apple і GTK на Linux. Він
пояснює, як складати виклики `include/beresta/beresta.h` у живий застосунок: перший запуск,
другий пристрій, списки, редактор (набір, IME, undo, чеклісти, вкладення), синхронізація на
Apple і в GTK, потоки й помилки. Точні контракти функцій — у коментарях заголовка; тут — як їх
поєднувати. Архітектура — у [design.md](design.md), протокол relay — у [relay.md](relay.md).

## 1. Підключення

- **Swift.** Заголовки — модуль `Beresta` (`include/beresta/module.modulemap`). У Xcode:
  *Import Paths* і *Header Search Paths* — `include` та `include/beresta`; лінкуються статичні
  бібліотеки `libbrs_*.a` (`api`, `store`, `sync`, `transport`, `blob`, `md`, `search`, `crdt`,
  `crypto`, `util`, `sqlite`, `tsmd`, `treesitter`, `utf8proc`), libsodium, libzstd, а на macOS
  ще системний libcurl. Для iOS потрібен xcframework з libsodium і zstd (design.md §12).
  `tests/api/swift/main.swift` — робочий приклад, ctest компілює й запускає його
  (`test_api_swift`).
- **Swift бачить API так:** вказівники без `BRS_NULLABLE` — не опціонали; переліки
  (`brs_change_t`, `brs_style_t`, `brs_unit_t`, `brs_err_t`, `brs_req_kind_t`) — вичерпні Swift
  enum (`switch` без `default`); `brs_sync_flags_t` — `OptionSet`. Функції повертають `Int32`:
  `brs_err_t(rawValue: rc)` дає `.BRS_OK`, `.BRS_WAIT`, `.BRS_ERR_RANGE`... (опціонал: код новішої
  версії ядра дасть `nil`). `brs_lib_t`, `brs_editor_t`, `brs_storage_t` — `OpaquePointer`.
- **GTK (C).** `#include <beresta/beresta.h>`, ті самі бібліотеки плюс libcurl і pthreads;
  найпростіше — `add_subdirectory` цього репозиторію в CMake застосунку й `target_link_libraries(app
  brs_api)`.

## 2. Загальні правила

- **Коди повернення.** `int`: `BRS_OK` (0), додатний статус успіху (`BRS_DONE` — більше нічого
  немає; `BRS_WAIT` — ще не все, виклич знову після події) або від'ємна помилка (§12).
- **Рядки** — UTF-8 із NUL. **Id** нотаток, папок і вкладень — 32 hex-символи, буфер
  `BRS_ID_LEN + 1`. Тека за замовчуванням («Нотатки») має id `""`.
- **Час життя.** Рядки й масиви, які дає колбек, живуть лише під час колбеку: Swift одразу
  робить з них `String`. Те, що повертають out-параметри (`brs_editor_text`, `brs_editor_spans`),
  живе до наступного виклику на бібліотеці **чи будь-якому її handle**: крок синхронізації
  змінює текст відкритих редакторів.
- **Колбеки** викликаються на потоці бібліотеки, всередині виклику, який їх спричинив
  (`brs_lib_sync_complete`, `brs_editor_undo`, ...). Колбек не закриває ні бібліотеку, ні
  редактор. У колбеках змін (`brs_lib_on_change`) і правок (`remoteEdit`) виклики редактора й
  синхронізації дають `BRS_ERR_STATE`: таку роботу UI відкладає (`DispatchQueue.main.async`,
  `g_idle_add`).
- **Контекст колбеку** у Swift — `Unmanaged.passUnretained(obj).toOpaque()`, а в колбеку
  `Unmanaged<T>.fromOpaque(arg!).takeUnretainedValue()`; об'єкт має жити, поки колбек
  зареєстровано.
- **Порядок закриття не важливий.** Якщо бібліотеку закрито раніше за редактор (Swift `deinit`
  іде в будь-якому порядку), редактор від'єднується: його виклики дають `BRS_ERR_STATE`,
  `brs_editor_close` просто звільняє його.

## 3. Потоки

Бібліотека (`brs_lib_t`) і все, що з неї зроблено, живе на **одному потоці**. Редактор
вимагає, щоб текстове поле й ядро мінялися синхронно (кожна правка — одразу `brs_editor_replace`,
кожна віддалена зміна — одразу в поле), тому цей потік — той, де живуть текстові поля:

- **Apple:** головний потік (`@MainActor`). Виклики ядра короткі (мілісекунди); мережа йде
  в URLSession поза головним потоком, а на головний повертаються лише відповіді.
- **GTK:** потік головного циклу.

Інші потоки:

- **Мережа.** На Apple — URLSession (§9). На десктопі — робочий потік `brs_lib_sync_start`
  (§10): він викликає лише `wake(arg)`, а той має бути потокобезпечним (`g_idle_add`).
- **Relay-слухач** (`brs_storage_listen`) блокує власний потік; `on_poke` біжить там і лише
  планує раунд на головному потоці (§11).
- **Довгі виклики** на потоці бібліотеки: `brs_editor_attach` шифрує файл (відео на сотні МБ —
  секунди: покажіть індикатор), `brs_lib_maintain`, перший раунд синхронізації нового пристрою
  (застосування знімка). Решта — мілісекунди.

## 4. Перший запуск

```swift
var key = [UInt8](repeating: 0, count: Int(BRS_KEY_LEN))
brs_key_generate(&key)
Keychain.save(key)                      // ядро ключ не зберігає
var lib: OpaquePointer?
let rc = brs_lib_open(&cfg, &lib)       // cfg: шлях до бази, ключ, назва пристрою ("MacBook")
var text = [CChar](repeating: 0, count: Int(BRS_RECOVERY_LEN) + 1)
brs_key_to_recovery(key, &text, text.count)   // показати й попросити зберегти
```

- База — один файл (на Apple — у *Application Support*); вкладення лежать поруч у
  `<база>.blobs/`. Шифрування бази на диску — справа ОС (Data Protection, FileVault, LUKS).
- `brs_lib_open` з чужим ключем — `BRS_ERR_CRYPTO`; базу новішої версії — `BRS_ERR_VERSION`.
- Ключ відновлення — `BRS_RECOVERY_LEN` (65) символів: 55 знаків Crockford base32 групами по
  5 через дефіс. При введенні регістр, пробіли, переноси й дефіси не важать, O читається як 0,
  I та L — як 1; одруківку ловить контрольна сума (`BRS_ERR_INVALID`).

## 5. Другий пристрій

**QR-код.** На пристрої, що вже має бібліотеку: `brs_pairing_encode(key, uri, out, cap)` дає
текст `beresta:1:<ключ>:<URI сховища>` — його показують як QR. `cap` = 67 + 3 × довжина URI.
Облікових даних у тексті немає ніколи: частину `user:password@` URI відкинуто, секрет relay
виводиться з ключа, а ключі S3 чи пароль WebDAV користувач вводить на новому пристрої сам.

На новому пристрої: сканер дає текст → `brs_pairing_decode(text, key, uri, cap)` → ключ у
Keychain/libsecret → `brs_lib_open` з новою базою → (S3/WebDAV: спитати облікові дані) → раунд
синхронізації з `BRS_SYNC_ALL`. Пошкоджений текст — `BRS_ERR_INVALID`, новіший формат —
`BRS_ERR_VERSION`.

**Ключ відновлення.** Користувач вводить його (`brs_key_from_recovery`) і вибирає сховище
вручну. Якщо ключ правильний, але сховище чуже, раунд закінчиться `BRS_ERR_CRYPTO` («це сховище
іншої бібліотеки»).

Перший раунд нового пристрою тягне знімок і хвіст сегментів — це може тривати; списки
оновлюються подіями змін у міру застосування.

## 6. Списки: папки, нотатки, теги

- `brs_folders` — тека за замовчуванням першою, далі в порядку користувача
  (`brs_folder_move`). `brs_folder_create` з назвою, що вже є (без огляду на регістр), —
  `BRS_ERR_CONFLICT`: UI показує «Папка з такою назвою вже існує».
- `brs_notes(lib, &query, cb, arg)`: закріплені першими (крім кошика), далі в порядку
  `query.order`. `query` — `brs_note_query_t()` (у Swift усі поля опціональні): `folder` (`nil` —
  усі, `""` — тека за замовчуванням), `tag`, `trash` («Нещодавно видалені»), `order`, `limit`,
  `offset`.
  - **Порядок** (меню «Сортувати»): `.BRS_ORDER_UPDATED` (типовий: остання правка тексту
    першою), `.BRS_ORDER_CREATED` (найновіші), `.BRS_ORDER_TITLE` (за абеткою: українською — ґ
    після г, є після е, і та ї після и; без огляду на регістр і апострофи; без назви — в кінці).
  - **Довгі списки:** `brs_note_count(lib, &query, &n)` дає кількість (без `limit` і `offset`) —
    для `numberOfRows` / `GtkListModel`; рядки тягнуться сторінками: `limit` 100, `offset` — початок
    сторінки. Після події змін сторінки перечитуються.
  - **Поля нотатки:** `updated` — остання правка тексту (дата в списку й порядок за
    замовчуванням); `changed` — будь-яка зміна, зокрема перенесення, закріплення, кошик;
    `tags`/`n_tags` — теги, як їх уперше написано, без `#` (Swift:
    `UnsafeBufferPointer(start: n.tags, count: Int(n.n_tags)).map { String(cString: $0) }`);
    `first_image` — id першого зображення (мініатюра в рядку списку, `brs_attachment_get`) чи
    `NULL`; `tasks_done`/`tasks_total` — «2 з 5».
- `brs_tags` — теги з кількістю нотаток; натиск на тег — `brs_notes` з `query.tag`.
- **Події.** `brs_lib_on_change(lib, cb, arg)`: `BRS_CHANGE_NOTE` (id нотатки),
  `BRS_CHANGE_NOTE_GONE`, `BRS_CHANGE_FOLDER` (папку змінено або змінилася кількість нотаток у
  ній; id `""` — тека за замовчуванням), `BRS_CHANGE_TAGS`, `BRS_CHANGE_ATTACHMENT` (вкладення
  завантажилось — можна показати). Подія приходить після кожної зміни, своєї чи віддаленої, раз
  на об'єкт. UI збирає їх і перечитує видимі списки раз на кадр (`DispatchQueue.main.async` /
  `g_idle_add`), а не на кожну подію. Колбек може читати й змінювати папки та нотатки (події
  його змін приходять одразу, вкладено), але не редагувати текст (§2).
- Кошик: `brs_note_trash` → «Нещодавно видалені» (`trashed_at`); `brs_lib_maintain` раз на
  день стирає те, що лежить там `BRS_TRASH_DAYS` (30) днів — UI пише «Залишилось N днів»;
  `brs_note_restore`, `brs_note_purge` — вручну.

## 7. Пошук під час набору

`brs_search(lib, query, limit, cb, arg)` — на кожне натискання, без затримки: кожне слово
шукається як префікс, «фраза в лапках» — точно, `-слово` виключає; порожній запит — нуль
результатів без помилки. Результати — найкращі першими; `snippet` — уривок зі збігами між
U+0002 і U+0003: UI замінює їх жирним.

## 8. Редактор

### Відкриття і набір

```swift
var ed: OpaquePointer?
brs_editor_open(lib, noteId, .BRS_UNIT_UTF16, &ed)   // GTK: .BRS_UNIT_CODEPOINT
var p: UnsafePointer<CChar>?
brs_editor_text(ed!, &p, nil)                       // початковий текст поля
brs_editor_on_remote_edit(ed!, remoteEdit, ctx)
```

Позиції — в одиницях, вибраних при відкритті: UTF-16 (`NSString`, `NSRange`) на Apple, символи
(code points, `gtk_text_iter_get_offset`) у GTK.

**Правило одне:** поле змінює текст саме, потім каже ядру `brs_editor_replace(ed, pos, del,
ins, len)`; усе, чого користувач не набирав (інший пристрій, undo, чекліст, вкладення, інше
вікно), приходить у `remoteEdit(arg, pos, del, ins, len)` уже зробленим у ядрі — поле лише
застосовує це до себе, **не** викликаючи `brs_editor_replace`.

- **AppKit/UIKit:** `NSTextStorageDelegate.textStorage(_:didProcessEditing:range:changeInLength:)`
  з `.editedCharacters`: `pos = range.location`, `del = range.length - delta`, `ins = substring(range)`.
  Віддалену зміну поле застосовує через `textStorage.replaceCharacters(in:with:)` під прапорцем
  `applyingRemote`, щоб делегат не відправив її назад. `allowsUndo = false` (§8, undo).
- **GTK:** `insert-text` (підключений через `g_signal_connect_after`: позиція = зсув ітератора
  мінус кількість вставлених символів) і `delete-range` (зсуви запам'ятати до, викликати
  `brs_editor_replace` після обробника за замовчуванням). Віддалені зміни — `gtk_text_buffer_delete`
  / `gtk_text_buffer_insert` з заблокованими своїми обробниками (`g_signal_handler_block`).
  Undo самого буфера вимкнено: `gtk_text_buffer_set_enable_undo(buffer, FALSE)`.

**Якщо `brs_editor_replace` повертає помилку**, текст ядра не змінився, а `remoteEdit` уже
повернув полю текст ядра однією зміною на все поле (`pos` 0, `del` = довжина поля). UI нічого
не відкочує сам, лише показує помилку, якщо вона не тимчасова (§12). Так само, коли позиція
падає між половинками сурогатної пари (`BRS_ERR_RANGE`): ядро не тримає пів символу.
Виняток — аргументи, що не описують правку поля (`BRS_ERR_INVALID`: не UTF-8; `BRS_ERR_RANGE`:
`pos + del` за кінцем): тоді поле розійшлося з ядром раніше (помилка UI), і його треба
перезавантажити з `brs_editor_text`.

### IME (marked text, preedit)

На Apple складений, але ще не підтверджений текст (японська, китайська, корейська, діакритика
через Option) уже лежить у `NSTextStorage`, тож іде в ядро звичайними `brs_editor_replace` — і
це правильно: поле й ядро мають однаковий текст. Але віддалена зміна посеред композиції
зламала б метод введення. Тому, **поки `hasMarkedText()`**, UI відкладає `brs_lib_sync_complete`:
відповіді URLSession складаються в чергу і віддаються ядру після `unmarkText` (підтвердження чи
скасування композиції). Undo в цей час теж вимкнене. У GTK preedit не входить у буфер
(`GtkIMContext` малює його окремо), тож нічого відкладати не треба.

### Стилі

`brs_editor_spans(ed, &spans, &n)` — стилі всього тексту в одиницях редактора (`brs_span_t`:
`start`, `end`, `style`, `level`), відсортовані, зовнішні перед внутрішніми. UI перекладає
`style` у шрифт, колір, закреслення (рівень «a»: маркери видно, але бліді — `BRS_STYLE_MARKER`).
Просити стилі — **після пачки змін**: після `brs_editor_replace` (з невеликою затримкою під час
швидкого набору), після того, як повернувся `brs_lib_sync_complete` / `brs_lib_sync_pump`,
`brs_editor_undo`, `brs_editor_toggle_task`, команд (нижче), вставки вкладення; разом із ними —
`brs_editor_attachments`. Усередині `remoteEdit` стилі не просять: ядро
відповість `BRS_ERR_STATE` (дзеркало тексту на півдорозі пачки змін); `brs_editor_text` і
`brs_editor_length` там можна. Стилі застосовують атрибутами (`setAttributes` у
`beginEditing`/`endEditing`), не чіпаючи символів.

### Курсор і виділення

Поле саме зсуває виділення при `replaceCharacters`, але точніше — якорі ядра: при кожній зміні
виділення `brs_editor_cursor_save(ed, pos, &cursor)` (для обох кінців), після віддалених змін
`brs_editor_cursor_pos(ed, &cursor, &pos)`. Якір тримається символу перед кареткою: текст,
вставлений іншим пристроєм саме там, з'являється після каретки, а не під нею.

### Undo

Undo живе в ядрі й скасовує лише свої правки, не чужі. Власний undo поля вимкнений.

- Cmd-Z / Ctrl-Z → `brs_editor_undo(ed, &start, &end)`, Shift-Cmd-Z → `brs_editor_redo`.
  `[start, end)` — текст, що повернувся (UI виділяє його), або порожній діапазон там, де текст
  зник (каретка). `BRS_DONE` — нічого скасовувати.
- Меню «Правка»: `brs_editor_on_undo_state(ed, cb, arg)` кличе `cb(arg, can_undo, can_redo)`,
  коли щось із цього змінюється — після правок будь-якого вікна цієї нотатки, синхронізації
  (стерта нотатка втрачає історію) чи невдалої правки.
- Групи: ядро завершує групу після паузи в 1 с; `brs_editor_break_undo` — явна межа (перед
  вставкою з буфера обміну, після переміщення каретки мишею).

### Команди Markdown: Return, Tab, формати

Те, що в Apple Notes робить редактор (продовження списку, відступи, жирний), тут робить ядро —
однаково на всіх платформах. Команда сама змінює текст ядра; поле дізнається про зміну через
`remoteEdit` (як і інші вікна цієї нотатки), а потім ставить виділення, яке повернула команда.
Кожна команда — окремий крок undo.

| Клавіша | Виклик | `BRS_DONE` |
|---|---|---|
| Return | `brs_editor_newline(ed, caret, &caret)` | звичайний перенос рядка полем |
| Tab / Shift-Tab | `brs_editor_indent` / `_outdent(ed, start, end, &start, &end)` | звичайний Tab полем |
| Cmd-B, Cmd-I, ..., кнопки панелі | `brs_editor_format(ed, start, end, .BRS_FORMAT_BOLD, &start, &end)` | нічого не змінилось |

- **Return:** у пункті списку — новий пункт («2.» після «1.», новий `- [ ] `), у цитаті — `> `,
  відступ рядка зберігається; на порожньому пункті список закінчується. На звичайному рядку —
  `BRS_DONE`, і поле вставляє перенос саме (як звичайний набір, через `brs_editor_replace`).
  Якщо є виділення, поле спершу видаляє його як правку користувача, потім викликає команду.
- **Tab** у пункті списку вкладає його під попередній, Shift-Tab виносить до батьківського
  списку (номери підлаштовуються). Пункт, якому нікуди рухатись, — `BRS_OK` без змін: поле не
  вставляє й табуляції. Поза списком — `BRS_DONE`.
- **Формати:** `BOLD`, `ITALIC`, `STRIKE`, `CODE` загортають виділення (кожен рядок окремо) в
  маркери або знімають їх, якщо вони вже є; без виділення — пара маркерів навколо каретки.
  `HEADING` перебирає рівень рядків (немає, #, ##, ###, немає), `TASK`, `BULLET`, `NUMBERED`,
  `QUOTE` роблять рядки виділення пунктами чи цитатою або знімають це, якщо всі рядки вже такі.
- **AppKit:** `textView(_:doCommandBy:)` для `insertNewline:`, `insertTab:`, `insertBacktab:`:
  викликати команду; на `BRS_DONE` повернути `false` (поле зробить своє), інакше `true` і
  `setSelectedRange`. **UIKit:** Return і Tab — через `UIKeyCommand` /
  `textView(_:shouldChangeTextIn:replacementText:)` з `"\n"`. **GTK:** `GtkEventControllerKey`
  на `Return`, `Tab`, `ISO_Left_Tab` перед обробником `GtkTextView`.
- Поки триває композиція IME (marked text), Return і Tab належать методу введення: команди не
  викликаються.

### Чеклісти

Спан `BRS_STYLE_TASK` — квадратик `[ ]` (`level` 1 — відмічено). Клік по ньому →
`brs_editor_toggle_task(ed, pos)` з будь-якою позицією всередині `[ ]`; зміна приходить у
`remoteEdit`, це окремий крок undo. `BRS_STYLE_TASK_DONE` — текст відміченого пункту (закреслити
чи пригасити).

### Вкладення

- Вставка: UI копіює чи бере файл, робить мініатюру (JPEG/PNG до ~400 px) і викликає
  `brs_editor_attach(ed, pos, file, name, mime, thumb, thumb_len, width, height)`. Ядро шифрує
  копію файлу (оригінал можна видалити) і вставляє посилання `![name](blob:<id>)` (зображення) чи
  `[name](blob:<id>)` — воно приходить у `remoteEdit`, як і в інших вікнах.
- Де: `brs_editor_attachments(ed, &refs, &n)` — посилання на вкладення в тексті (`start`, `end`
  в одиницях редактора, `id`, `image`), разом зі стилями після пачки змін. Сам текст посилання
  лишається в полі: UI ховає його символи й малює вкладення на їхньому місці, **не** вставляючи
  в текст поля нічого свого (U+FFFC атачмента був би правкою користувача). Apple: TextKit 2 —
  власний `NSTextLayoutFragment` для абзацу з посиланням, TextKit 1 —
  `layoutManager(_:shouldGenerateGlyphs:...)` ховає гліфи посилання й ставить на першому
  гліф-атачмент. GTK: тег `invisible` на посиланні, місце під зображення —
  `pixels-below-lines` рядка, а саме зображення — віджет `gtk_text_view_add_overlay` біля
  `gtk_text_view_get_iter_location`.
- Показ: для кожного `id` → `brs_attachment_get(lib, id, cb, arg)`:
  назва, тип, розмір, `width`/`height` (місце під зображення до завантаження), `thumb` —
  розшифрована мініатюра. Цей виклик ніколи не розшифровує сам файл, тож він швидкий для
  будь-якого вкладення. `local` — зашифрований файл уже тут; `false` — UI показує заглушку й
  чекає `BRS_CHANGE_ATTACHMENT` з цим id (раунд з `BRS_SYNC_BLOBS`). Вкладення іншого пристрою
  до синхронізації — `BRS_ERR_NOTFOUND`.
- Відкриття (QuickLook, «Поділитися», зображення на всю ширину): `brs_attachment_open(lib, id,
  cb, arg)` дає шлях до розшифрованого файлу в кеші. Якщо `cached` — копія вже є, і виклик
  миттєвий (`path` уже заповнено в `brs_attachment_get`); інакше файл розшифровується в цьому
  виклику — для великого (відео) UI спершу показує індикатор, а викликає на наступному оберті
  циклу. `BRS_ERR_MISSING` — ще не завантажене. Щойно завантажені вкладення вже лежать у кеші.
- Кеш: `brs_lib_cache_trim(lib, max_bytes)` при старті й переході у фон (наприклад, 1 ГБ; 0 —
  усе) стирає найдавніше відкриті копії; шляхи, видані раніше, тоді більше не дійсні.

### Кілька вікон

Одна нотатка може бути відкрита в кількох редакторах (друге вікно на Mac чи iPad): кожен
`brs_editor_open` — свій редактор зі своєю одиницею, а набір в одному вікні приходить в інші як
`remoteEdit`. Undo спільне для нотатки.

### Закриття, збереження

`brs_editor_close` зберігає й закриває. Похідні дані (заголовок і уривок у списку, теги, пошук)
великих нотаток пишуться ліниво: `brs_lib_flush(lib)` ~1 с після паузи в наборі й перед переходом
застосунку у фон.

## 9. Синхронізація на Apple (URLSession)

Ядро не ходить у мережу: рушій видає запити (`include/beresta/sync.h`), застосунок виконує їх і
повертає відповіді в будь-якому порядку.

```swift
@MainActor func round(_ flags: brs_sync_flags_t) {
    guard brs_lib_sync_begin(lib, flags.rawValue) == 0 else { return }  // BRS_ERR_STATE: уже йде
    pump()
}

@MainActor func pump() {
    while true {
        var req = brs_req_t()
        let rc = brs_lib_sync_next(lib, &req)
        switch brs_err_t(rawValue: rc) {
        case .BRS_OK?:   perform(req)    // скопіювати все потрібне з req одразу, запустити task
        case .BRS_WAIT?: return          // ще прийдуть відповіді
        default:         finished(); return   // BRS_DONE чи помилка: brs_lib_sync_result
        }
    }
}

@MainActor func completed(_ id: UInt32, _ resp: Response) {
    if editorHasMarkedText { held.append((id, resp)); return }   // §8, IME
    resp.withUnsafeResp { brs_lib_sync_complete(lib, id, $0) }  // зміни відкритих нотаток — тут
    pump()
    refreshSpans()
}
```

- **Коли:** при запуску, ~2 с після правок, кожні 30–60 с, поки застосунок на екрані, і на
  poke relay (§11). Раз на день — `BRS_SYNC_ALL` (з компактизацією), інакше
  `[.BRS_SYNC_PULL, .BRS_SYNC_PUSH, .BRS_SYNC_BLOBS]`.
- **Запит живе до своєї відповіді чи кінця раунду**: шлях, тіло, ETag копіюються в
  `URLRequest` одразу.
- **Відповідь:** `status` — HTTP-код як є (будь-який 2xx — успіх, 401/403 закінчують раунд
  `BRS_ERR_AUTH`, 5xx — `BRS_ERR_NET`); помилка з'єднання — `status` 0 і `err = BRS_ERR_NET`.
  ETag — без лапок HTTP (і назад у `If-None-Match` — з лапками). Тіло GET у пам'яті —
  `body`/`body_len`, достатньо на час `brs_lib_sync_complete`.
- **`max_len`:** GET чи LIST, чиє тіло більше за `max_len`, переривається й завершується
  `status` 0 з `BRS_ERR_RANGE` — так вороже сховище не забере пам'ять і диск.
- **Блоби:** PUT з `body_path` — `uploadTask(with:fromFile:)`; GET із `save_path` —
  `downloadTask`, файл переноситься в `save_path` лише на 200 (інакше його не має бути).
- **Фонові сесії** (`URLSessionConfiguration.background`) потрібні для великих вкладень, поки
  застосунок у фоні. У `taskDescription` — номер раунду і `req.id`. Якщо систему розбудили
  подіями сесії, а процес живий — відповіді йдуть у `brs_lib_sync_complete` як звичайно. Якщо
  процес перезапущено, старого раунду вже немає: результати його задач відкидаються (тимчасові
  файли видалити), новий раунд повторить потрібне — запити ідемпотентні. Фонова сесія вивантажує
  лише з файлу, тож тіло PUT у пам'яті спершу пишеться у тимчасовий файл.
- **Як запит стає HTTP:** для relay — [relay.md](relay.md) (`Authorization: Bearer
  <brs_lib_relay_secret>`, `GET/PUT/DELETE /v1/o/<path>`, `GET /v1/l/<dir>` сторінками,
  `POST /v1/notify`). Для S3 потрібен підпис SigV4, для WebDAV — PROPFIND (207 розбирається в
  `entries` зі статусом 200). На macOS простіше взяти десктопний шлях (§10): системний libcurl є.
  На iOS у v1 найпростіше сховище — relay.
- **Безпека:** `webdav://` і `relay://` (відкритий http) ядро приймає лише для loopback
  (`localhost`, `127.0.0.0/8`, `[::1]`), інший хост — лише з `?insecure=1` у URI (довірена локальна
  мережа): секрет relay і пароль WebDAV не мають іти відкритим текстом. На Apple той самий
  принцип: ATS і так вимагає https.

## 10. Синхронізація в GTK і на десктопі

Робочий потік виконує запити через `brs_storage_t` (libcurl), а бібліотека лишається на
головному потоці й не блокується:

```c
static void wake(void *arg) { g_idle_add(pump_cb, arg); }    /* з робочого потоку */

static gboolean pump_cb(gpointer arg) {
	struct app *app = arg;
	if (brs_lib_sync_pump(app->lib) == BRS_DONE) {          /* BRS_WAIT: ще йде */
		struct brs_sync_stats_t st;
		int rc = brs_lib_sync_result(app->lib, &st);
		show_sync_state(app, rc);
	}
	refresh_spans(app);
	return G_SOURCE_REMOVE;
}

/* раз на старт: */
brs_storage_open("s3://bucket/notes?endpoint=https://…&region=auto", secret, &app->storage);
/* на кожен раунд (g_timeout_add_seconds, після правок, на poke): */
int rc = brs_lib_sync_start(app->lib, app->storage, BRS_SYNC_PULL | BRS_SYNC_PUSH | BRS_SYNC_BLOBS, wake, app);
```

- `brs_lib_sync_start` повертає те саме, що `brs_lib_sync_pump`: `BRS_WAIT` (раунд іде, далі
  після кожного `wake`) чи `BRS_DONE` (уже скінчився); `BRS_ERR_STATE`, якщо раунд уже йде.
- Зміни відкритих нотаток приходять у `remoteEdit` з `brs_lib_sync_pump`; стилі — після нього.
- Поки раунд іде, `storage` належить робочому потоку. `brs_lib_sync_cancel` і `brs_lib_close`
  зупиняють потік і чекають запит, що виконується (його обмежують тайм-аути транспорту).
- Облікові дані S3/WebDAV — з libsecret у URI (`user:password@`, percent-encoded) чи в змінних
  середовища (`BERESTA_S3_ACCESS_KEY`, ...); для relay — `brs_lib_relay_secret`.
- `brs_lib_sync(lib, uri, flags, &stats)` — те саме блокуюче, для CLI і скриптів.

## 11. Relay: сповіщення в реальному часі

Пристрій, що записав нове, шле poke; інші одразу роблять раунд на читання.

- **Apple:** `URLSessionWebSocketTask` на `wss://<host>/v1/ws` із заголовком
  `Authorization: Bearer <brs_lib_relay_secret>`. Повідомлення `{"type":"poke","from":"<tag>"}`:
  якщо `from` — власний тег (`brs_lib_sync_tag`), ігнорувати, інакше раунд
  `[.BRS_SYNC_PULL, .BRS_SYNC_BLOBS]`. `ping` раз на 30 с, без `pong` за 10 с — перепідключення з
  наростаючою паузою; після кожного підключення — раунд (poke могли загубитись), і все одно
  раунд раз на кілька хвилин.
- **Десктоп:** `brs_storage_listen(st, on_poke, arg, &stop)` на окремому потоці з окремим
  `brs_storage_t` (свій тег ігнорувати; `from == NULL` — перепідключилось, теж раунд).
  `on_poke` біжить на потоці слухача: лише `g_idle_add` раунду. `BRS_ERR_STATE` — libcurl без
  WebSocket чи не relay: опитувати таймером.

## 12. Помилки, на які UI реагує

| Код | Де | Що робить UI |
|---|---|---|
| `BRS_WAIT` (додатний) | `brs_lib_sync_next`, `_pump`, `_start` | чекати відповіді / `wake` і викликати знову |
| `BRS_DONE` (додатний) | кінець раунду, нічого скасовувати | `brs_lib_sync_result`; вимкнути пункт меню |
| `BRS_ERR_CRYPTO` | `brs_lib_open`; результат раунду | інший ключ: «База чи сховище належить іншій бібліотеці» |
| `BRS_ERR_AUTH` | результат раунду | попросити облікові дані сховища заново |
| `BRS_ERR_NET` | результат раунду | тихо повторити пізніше (з паузою, що росте) |
| `BRS_ERR_BUSY` | будь-яка правка | базу тримає інший процес (друга копія застосунку): повторити; редактор уже повернув поле |
| `BRS_ERR_IO` | правка, вкладення | диск повний чи файл недоступний: показати; поле вже повернуто |
| `BRS_ERR_CONFLICT` | `brs_folder_create`, `_rename` | «Папка з такою назвою вже існує» |
| `BRS_ERR_NOTFOUND` | `brs_editor_open`, `brs_note_get`; `brs_attachment_get`, `_open` | нотатку стерто (закрити вікно); вкладення ще не прийшло |
| `BRS_ERR_MISSING` | `brs_attachment_open` | файл ще не завантажено: заглушка до `BRS_CHANGE_ATTACHMENT` |
| `BRS_ERR_STATE` | редактор, синхронізація | нотатку стерто чи бібліотеку закрито; або виклик із колбеку (§2) |
| `BRS_ERR_RANGE` | `brs_editor_replace` | половина сурогатної пари (поле вже повернуто) чи позиція за кінцем (помилка UI) |
| `BRS_ERR_VERSION` | `brs_lib_open`, `brs_pairing_decode`; результат раунду | потрібна новіша версія застосунку |
| `BRS_ERR_INVALID` | `brs_key_from_recovery`, `brs_pairing_decode` | «Ключ введено з помилкою» / «Це не QR-код Beresta» |

`brs_strerror(rc)` дає короткий англійський опис для журналу, не для користувача.

## 13. Обслуговування

- `brs_lib_flush` — після паузи в наборі й перед фоном (§8).
- `brs_lib_maintain` — раз на день (стирає кошик старший за `BRS_TRASH_DAYS`).
- `brs_lib_cache_trim` — при старті й переході у фон (§8, вкладення).
- `brs_lib_close` — при виході: зупиняє синхронізацію, зберігає відкриті нотатки.
