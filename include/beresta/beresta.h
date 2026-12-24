#ifndef BERESTA_H
#define BERESTA_H

/* =========================================================
 * Beresta: the public C API of the core (libberesta)
 *
 * Everything a UI needs: the library of notes, folders, tags, search, the editor of one note,
 * attachments, keys and sync. Swift imports it as the module Beresta (include/beresta/
 * module.modulemap); GTK calls it from C. docs/api.md shows how a UI uses it.
 *
 * Conventions
 * - Every function that can fail returns int: BRS_OK (0) or a positive status on success (BRS_DONE,
 *   BRS_WAIT), a negative enum brs_err_t (errors.h) on failure; brs_strerror() describes it.
 * - Pointers are never NULL unless marked BRS_NULLABLE (Swift sees them as optionals).
 * - Strings are UTF-8, NUL-terminated unless a length is given. Ids of notes, folders and
 *   attachments are 32 lowercase hex characters (char[BRS_ID_LEN + 1]).
 * - Strings and arrays handed to a callback are valid during the callback only. Those returned
 *   through out-parameters (brs_editor_text, brs_editor_spans) are valid until the next call on
 *   the library or any of its handles: a sync step, for one, changes the text of open editors.
 * - A brs_lib_t and the editors made from it must be used from one thread at a time (on Apple:
 *   one actor or serial queue). Callbacks are called on that thread, from within the call that
 *   caused them. A callback must not close the library or an editor.
 * - Times are milliseconds since the Unix epoch.
 * ========================================================= */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <beresta/errors.h>
#include <beresta/sync.h>

#ifdef __cplusplus
extern "C" {
#endif

BRS_ASSUME_NONNULL_BEGIN


#define BRS_ID_LEN 32
#define BRS_KEY_LEN 32


/* =========================================================
 * keys
 *
 * One random master key per library. The platform keeps it (Keychain, libsecret) and passes it
 * to brs_lib_open(); the core never stores it. Another device gets it as a QR code of the
 * pairing text (with the storage's URI) or as the recovery key text.
 * ========================================================= */

void brs_key_generate(uint8_t key[BRS_NONNULL BRS_KEY_LEN]);
// the recovery key text: 55 characters of Crockford base32 in groups of 5 joined by dashes
// ("XXXXX-XXXXX-...", BRS_RECOVERY_LEN characters), into out (cap at least BRS_RECOVERY_LEN + 1)
#define BRS_RECOVERY_LEN 65
int brs_key_to_recovery(const uint8_t key[BRS_NONNULL BRS_KEY_LEN], char *out, size_t cap);
// BRS_ERR_INVALID for a typo (the text has a checksum); spaces, line breaks and dashes are
// ignored, O reads as 0 and I, L as 1
int brs_key_from_recovery(const char *text, uint8_t key[BRS_NONNULL BRS_KEY_LEN]);

// pairing a second device: the key and the storage as one text for a QR code,
// "beresta:1:<the recovery key without dashes>:<the storage URI, percent-encoded>". The user part
// of the URI is left out (credentials are typed in on the new device; the relay's secret derives
// from the key); storage_uri may be NULL (the key only). cap: 67 + 3 * strlen(storage_uri) is
// always enough, else BRS_ERR_RANGE
int brs_pairing_encode(const uint8_t key[BRS_NONNULL BRS_KEY_LEN], const char *BRS_NULLABLE storage_uri, char *out, size_t cap);
// the key and the URI ("" if none) of a pairing text; uri may be NULL with cap 0. BRS_ERR_INVALID
// if it is not one or is damaged (the key's check), BRS_ERR_VERSION for a newer format,
// BRS_ERR_RANGE if the URI does not fit cap. key is written only on success
int brs_pairing_decode(const char *text, uint8_t key[BRS_NONNULL BRS_KEY_LEN], char *BRS_NULLABLE uri, size_t cap);


/* =========================================================
 * the library
 * ========================================================= */

typedef struct brs_lib_t brs_lib_t;

struct brs_lib_cfg_t {
	const char *path;					  // the database file; created if missing. Attachments live next to it
	const uint8_t *key;					  // BRS_KEY_LEN bytes
	const char *BRS_NULLABLE device_name; // "MacBook", shown to the other devices; may be NULL
	uint64_t (*BRS_NULLABLE clock)(void); // wall clock for tests; NULL = the system's
};

// BRS_ERR_CRYPTO if the database was made with another key, BRS_ERR_VERSION if by a newer version
int brs_lib_open(const struct brs_lib_cfg_t *cfg, brs_lib_t * BRS_NULLABLE * BRS_NONNULL lib);
// stops a running sync (waits for the request in flight), saves and closes; editors still open
// are detached (see the editor)
void brs_lib_close(brs_lib_t *BRS_NULLABLE lib);
// daily housekeeping: purges notes that have been in the trash for BRS_TRASH_DAYS
int brs_lib_maintain(brs_lib_t *lib);
// the derived data of open notes (title, snippet, tags, search) is written lazily while the user
// types: call this ~1 s after typing stops and before the app goes to the background
int brs_lib_flush(brs_lib_t *lib);

// what changed, for the UI to refresh its lists; id is the note or folder (NULL for TAGS)
enum BRS_CLOSED_ENUM brs_change_t {
	BRS_CHANGE_NOTE = 1,   // a note was created, changed, moved, pinned, trashed or restored
	BRS_CHANGE_NOTE_GONE,  // a note was purged
	BRS_CHANGE_FOLDER,	   // a folder was created, renamed, reordered, merged or deleted, or its count of notes
						   // changed (id "": the default folder)
	BRS_CHANGE_TAGS,	   // the set of tags or their counts changed
	BRS_CHANGE_ATTACHMENT, // an attachment arrived (downloaded) and can be shown
};

typedef void (*brs_change_cb)(void *BRS_NULLABLE arg, enum brs_change_t change, const char *BRS_NULLABLE id);
// NULL cb: no more events. The callback comes after each committed change, own or synced, once
// per object; it may read and change folders and notes (the events of its own changes come at
// once, nested), but editor and sync calls return BRS_ERR_STATE in it: post those for later
void brs_lib_on_change(brs_lib_t *lib, brs_change_cb BRS_NULLABLE cb, void *BRS_NULLABLE arg);


/* =========================================================
 * folders
 * ========================================================= */

// the default folder ("Нотатки" in the UI) has the empty id ""
struct brs_folder_t {
	const char *id;
	const char *name;
	uint32_t notes; // notes in it, not counting the trash
};

typedef int (*brs_folder_cb)(void *BRS_NULLABLE arg, const struct brs_folder_t *folder);

// the folders in their order, the default one first; a callback returning non-zero stops (and
// its value is returned)
int brs_folders(brs_lib_t *lib, brs_folder_cb cb, void *BRS_NULLABLE arg);
// BRS_ERR_CONFLICT if a folder of that name exists (compared case-insensitively),
// BRS_ERR_INVALID for an empty name
int brs_folder_create(brs_lib_t *lib, const char *name, char id[BRS_NONNULL BRS_ID_LEN + 1]);
int brs_folder_rename(brs_lib_t *lib, const char *id, const char *name);
// put the folder before the folder `before` (NULL: at the end)
int brs_folder_move(brs_lib_t *lib, const char *id, const char *BRS_NULLABLE before);
// its notes go to the trash
int brs_folder_delete(brs_lib_t *lib, const char *id);


/* =========================================================
 * notes
 * ========================================================= */

struct brs_note_t {
	const char *id;
	const char *folder;
	const char *title;	 // the first line with text, without markup
	const char *snippet; // the text after the title, without markup, ~200 characters
	// times in ms since 1970
	int64_t created;
	int64_t updated; // the last edit of its text: the date a list shows and sorts by
	int64_t changed; // the last change of any kind (moved, pinned, trashed too)
	bool pinned;
	bool trashed;
	int64_t trashed_at; // when it went to the trash (purged BRS_TRASH_DAYS later), 0 if not trashed
	uint32_t tasks_total;
	uint32_t tasks_done;
	uint32_t attachments;
	const char *BRS_NONNULL const *BRS_NULLABLE tags; // its tags as first written, without '#'
	uint32_t n_tags;
	const char *BRS_NULLABLE first_image; // the attachment id of its first image (a list thumbnail), NULL if none
};

// how long a note stays in the trash before brs_lib_maintain() purges it
#define BRS_TRASH_DAYS 30

enum BRS_CLOSED_ENUM brs_note_order_t {
	BRS_ORDER_UPDATED = 0, // the last edited first
	BRS_ORDER_CREATED,	   // the newest first
	BRS_ORDER_TITLE,	   // alphabetical (Ukrainian order, case and apostrophes ignored), untitled last
};

struct brs_note_query_t {
	const char *BRS_NULLABLE folder; // NULL: all folders; "" the default folder
	const char *BRS_NULLABLE tag;	 // NULL or a tag without '#', matched case-insensitively
	bool trash;						 // the trash ("Нещодавно видалені") instead of the live notes
	enum brs_note_order_t order;	 // pinned notes come first anyway (not in the trash)
	uint32_t limit;					 // 0: no limit
	uint32_t offset;				 // skip that many first: a long list a page at a time
};

typedef int (*brs_note_cb)(void *BRS_NULLABLE arg, const struct brs_note_t *note);

// the notes of a query in its order; query NULL: all live notes, pinned first, the last edited
// next. BRS_ERR_INVALID for an unknown order
int brs_notes(brs_lib_t *lib, const struct brs_note_query_t *BRS_NULLABLE query, brs_note_cb cb, void *BRS_NULLABLE arg);
// how many notes the query lists, limit and offset aside
int brs_note_count(brs_lib_t *lib, const struct brs_note_query_t *BRS_NULLABLE query, uint32_t *count);
// BRS_ERR_NOTFOUND if unknown or purged
int brs_note_get(brs_lib_t *lib, const char *id, brs_note_cb cb, void *BRS_NULLABLE arg);
// a new note in folder ("" or NULL: the default one) with an initial text (may be NULL)
int brs_note_create(brs_lib_t *lib, const char *BRS_NULLABLE folder, const char *BRS_NULLABLE text, char id[BRS_NONNULL BRS_ID_LEN + 1]);
// to folder ("" or NULL: the default one)
int brs_note_move(brs_lib_t *lib, const char *id, const char *BRS_NULLABLE folder);
int brs_note_pin(brs_lib_t *lib, const char *id, bool pinned);
int brs_note_trash(brs_lib_t *lib, const char *id);
int brs_note_restore(brs_lib_t *lib, const char *id);
// removes the note everywhere for good (from the trash)
int brs_note_purge(brs_lib_t *lib, const char *id);
// the dates a note shows, for an import (ms since 1970): created as given; updated as given
// until the next edit of its text, which then shows its own time as usual. Synced like any
// change. BRS_ERR_NOTFOUND if unknown, BRS_ERR_INVALID if a date is <= 0 or updated < created
int brs_note_set_dates(brs_lib_t *lib, const char *id, int64_t created, int64_t updated);
// the whole text as Markdown, appended to the caller's buffer through cb (export, share)
int brs_note_text(brs_lib_t *lib, const char *id, void (*cb)(void *BRS_NULLABLE arg, const char *text, size_t len), void *BRS_NULLABLE arg);


/* =========================================================
 * tags and search
 * ========================================================= */

struct brs_tag_t {
	const char *name; // as first written, without '#'
	uint32_t notes;
};

typedef int (*brs_tag_cb)(void *BRS_NULLABLE arg, const struct brs_tag_t *tag);
int brs_tags(brs_lib_t *lib, brs_tag_cb cb, void *BRS_NULLABLE arg);

// words are matched as prefixes, "a phrase" as a phrase, -word excluded; the note's snippet is
// the matching part, the matches wrapped in U+0002 ... U+0003
int brs_search(brs_lib_t *lib, const char *query, uint32_t limit, brs_note_cb cb, void *BRS_NULLABLE arg);


/* =========================================================
 * the editor of one note
 *
 * Positions are in the unit chosen at open: UTF-16 code units for UIKit/AppKit (NSString),
 * code points (characters) for GTK.
 *
 * The UI applies the user's edits to its text view itself and then tells the core with
 * brs_editor_replace(). Every change it did not type (another device's edit, undo, redo,
 * toggle_task, attach, another window's edit of the same note) comes through the remote-edit
 * callback, already made in the note: the UI applies it to its view as it is, without calling
 * brs_editor_replace(). So the view and the core always have the same text.
 *
 * A note may be open in several editors (two windows): they share it, an edit made through one
 * reaches the others through their remote-edit callbacks, each in its own unit, and undo is the
 * note's.
 *
 * Inside the remote-edit callback the UI only applies the change to its view (brs_editor_text
 * and brs_editor_length may be read there); the other editor calls return BRS_ERR_STATE there.
 * Ask for the spans after the call that brought the changes returned (brs_lib_sync_complete,
 * brs_editor_undo, ...).
 *
 * After brs_lib_close() an editor still open is detached: its calls return BRS_ERR_STATE
 * (brs_editor_length 0) and brs_editor_close() frees it.
 * ========================================================= */

typedef struct brs_editor_t brs_editor_t;

enum BRS_CLOSED_ENUM brs_unit_t {
	BRS_UNIT_UTF16 = 1,
	BRS_UNIT_CODEPOINT,
};

// the style of a range of the text: the UI maps kind to a font, a colour, a strike-through
enum BRS_CLOSED_ENUM brs_style_t {
	BRS_STYLE_HEADING = 1, // level 1..6
	BRS_STYLE_MARKER,	   // markup characters, shown dimmed
	BRS_STYLE_EMPHASIS,
	BRS_STYLE_STRONG,
	BRS_STYLE_STRIKE,
	BRS_STYLE_CODE,
	BRS_STYLE_CODE_BLOCK,
	BRS_STYLE_LINK,
	BRS_STYLE_URL,
	BRS_STYLE_IMAGE,
	BRS_STYLE_QUOTE,
	BRS_STYLE_LIST_MARKER,
	BRS_STYLE_TASK,		 // the checkbox; level 1 if checked
	BRS_STYLE_TASK_DONE, // the text of a checked item
	BRS_STYLE_TABLE,
	BRS_STYLE_TABLE_HEADER,
	BRS_STYLE_TABLE_DELIM,
	BRS_STYLE_TABLE_CELL, // level = column
	BRS_STYLE_RULE,
	BRS_STYLE_TAG,
	BRS_STYLE_HTML,
};

struct brs_span_t {
	size_t start;
	size_t end;
	enum brs_style_t style;
	unsigned level;
};

// a change the UI did not type itself, already made in the note: replace del units at pos with
// ins (UTF-8, ins_len bytes). The UI applies it to its text view as it is, in order, without
// calling brs_editor_replace()
typedef void (*brs_remote_edit_cb)(void *BRS_NULLABLE arg, size_t pos, size_t del, const char *ins, size_t ins_len);

// BRS_ERR_NOTFOUND if the note is unknown or purged
int brs_editor_open(brs_lib_t *lib, const char *note, enum brs_unit_t unit, brs_editor_t * BRS_NULLABLE * BRS_NONNULL ed);
// saves and closes (the note stays open while another editor has it)
void brs_editor_close(brs_editor_t *BRS_NULLABLE ed);
void brs_editor_on_remote_edit(brs_editor_t *ed, brs_remote_edit_cb BRS_NULLABLE cb, void *BRS_NULLABLE arg);
// the whole text, NUL-terminated (*len bytes, len may be NULL); valid until the next call on the
// library or any of its handles
int brs_editor_text(brs_editor_t *ed, const char *BRS_NULLABLE *BRS_NONNULL text, size_t *BRS_NULLABLE len);
// the length in the editor's unit
size_t brs_editor_length(brs_editor_t *ed);
// the user replaced del units at pos with ins (ins_len bytes of UTF-8, may be 0) in the view:
// every edit of the user, after the view has it.
// On failure the core's text stays as it was, and unless the arguments were invalid
// (BRS_ERR_INVALID: ins NULL with ins_len, not UTF-8; BRS_ERR_RANGE: pos + del past the end) the
// remote-edit callback has put the view back to the core's text with one change over the whole
// view. BRS_ERR_RANGE also when pos or pos + del falls between the two halves of a surrogate pair
// (the view was put back); BRS_ERR_STATE if the note was purged
int brs_editor_replace(brs_editor_t *ed, size_t pos, size_t del, const char *BRS_NULLABLE ins, size_t ins_len);
// the styles of the whole text, sorted by start, outer before inner; valid until the next call
// on the library or any of its handles
int brs_editor_spans(brs_editor_t *ed, const struct brs_span_t * BRS_NULLABLE * BRS_NONNULL spans, size_t *n);

// The formatted view (docs/ui.md §5.1) shows the same text without its markup: these ranges are
// not drawn as they are. HIDE: not drawn (a null glyph); BULLET, DASH: a list marker and the white
// space after it, drawn as "•" or "–" in place of the marker; BOX: a task box and the white space
// after it, drawn by the UI and laid out as text; LINE: not drawn, a whole line with a line break
// (fences, a setext underline, a table's delimiter row): the line it leaves without text takes
// no room. Sorted by start; they may nest (the UI hides the
// union). The caret never stands inside them: brs_editor_insert_point() says where it goes
enum BRS_CLOSED_ENUM brs_conceal_t {
	BRS_CONCEAL_HIDE = 1,
	BRS_CONCEAL_BULLET,
	BRS_CONCEAL_DASH,
	BRS_CONCEAL_BOX,
	BRS_CONCEAL_LINE,
};

struct brs_concealed_t {
	size_t start;
	size_t end;
	enum brs_conceal_t kind;
};

// valid until the next call on the library or any of its handles
int brs_editor_concealed(brs_editor_t *ed, const struct brs_concealed_t * BRS_NULLABLE * BRS_NONNULL ranges, size_t *n);
// where a caret at pos stands in the formatted view and what is typed there goes: pos unless it
// touches hidden text; inside bold that ends there, before bold that starts there, after a link or
// code that ends there, after the markers at the start of a line
int brs_editor_insert_point(brs_editor_t *ed, size_t pos, size_t *out);
// the formatted view types ins over [start, end) (an empty ins deletes): the core works out the
// edit (hidden markup stays unless all it formats goes; typed text keeps the formatting of the
// start; joined lines keep the first line's block markers) and makes it; the UI hears of it in
// the remote-edit callback like of any other and then puts the caret at *caret. BRS_DONE:
// nothing to change. Part of the typing's undo group
int brs_editor_type(brs_editor_t *ed, size_t start, size_t end, const char *BRS_NULLABLE ins, size_t ins_len, size_t *BRS_NULLABLE caret);
// Backspace in the formatted view: at the start of the text of a heading, list item, quote or
// code block (whose markers are hidden) the block goes, a nested item moves out first (BRS_OK,
// the caret at *out, a step of undo of its own). Otherwise BRS_DONE and *out is where the
// character to delete ends, past the hidden text before the caret: the UI deletes the grapheme
// before *out with brs_editor_type()
int brs_editor_backspace(brs_editor_t *ed, size_t caret, size_t *BRS_NULLABLE out);

// undo and redo own edits (never another device's); the UI's own undo manager stays off.
// BRS_DONE when there is nothing to undo / redo. [*start, *end) is the text that came back (empty
// where text went away): the UI selects it, or puts the caret at *end
int brs_editor_undo(brs_editor_t *ed, size_t *BRS_NULLABLE start, size_t *BRS_NULLABLE end);
int brs_editor_redo(brs_editor_t *ed, size_t *BRS_NULLABLE start, size_t *BRS_NULLABLE end);
bool brs_editor_can_undo(brs_editor_t *ed);
bool brs_editor_can_redo(brs_editor_t *ed);
// cb is called whenever can_undo or can_redo of the note changes (the Edit menu), by any of its
// editors, by sync (a purge clears the history) or by a failed edit
void brs_editor_on_undo_state(brs_editor_t *ed, void (*BRS_NULLABLE cb)(void *BRS_NULLABLE arg, bool can_undo, bool can_redo),
		void *BRS_NULLABLE arg);
// end the current undo group (the core also groups by pauses in typing)
void brs_editor_break_undo(brs_editor_t *ed);

// tick or untick the task whose checkbox is at pos (any position inside "[ ]"); BRS_ERR_NOTFOUND
// if there is none
int brs_editor_toggle_task(brs_editor_t *ed, size_t pos);

/* Markdown commands, the same on every platform. Each makes one replacement in the core (the
 * views hear of it through the remote-edit callback, like of a change from elsewhere; a step of
 * undo of its own) and gives the selection to set afterwards. BRS_DONE: nothing done, the view
 * does what it does anyway (inserts the line break or the tab); the selection is as given. An
 * item that cannot move gives BRS_OK with no change. BRS_ERR_RANGE for a position past the end,
 * inside a surrogate pair or start > end; outputs may be NULL */

// Return at the caret (a selection is first deleted by the view, as a user edit): continues a
// list item ("2." after "1.", a new "- [ ] "), a quote, the indentation; on an empty item ends
// the list
int brs_editor_newline(brs_editor_t *ed, size_t caret, size_t *BRS_NULLABLE new_caret);
// Tab and Shift-Tab on the list items of the selected lines: nest under the item before, or
// move out to the parent's list (numbers follow)
int brs_editor_indent(brs_editor_t *ed, size_t sel_start, size_t sel_end, size_t *BRS_NULLABLE new_start, size_t *BRS_NULLABLE new_end);
int brs_editor_outdent(brs_editor_t *ed, size_t sel_start, size_t sel_end, size_t *BRS_NULLABLE new_start, size_t *BRS_NULLABLE new_end);

enum BRS_CLOSED_ENUM brs_format_t {
	BRS_FORMAT_BOLD = 1, // **x**: wraps the selection (each line apart) or unwraps it; no selection: a pair around the caret
	BRS_FORMAT_ITALIC,	 // *x*
	BRS_FORMAT_STRIKE,	 // ~~x~~
	BRS_FORMAT_CODE,	 // `x`
	BRS_FORMAT_HEADING,	 // the lines' heading level cycles: none, #, ##, ###, none
	BRS_FORMAT_TASK,	 // the lines become "- [ ] " items, or stop being ones if all are
	BRS_FORMAT_BULLET,	 // "* " items: Notes' bulleted list (Shift-Cmd-7); an item of another kind changes its marker
	BRS_FORMAT_NUMBERED, // "1. " items
	BRS_FORMAT_QUOTE,	 // "> " lines
	// the paragraph styles of Notes, set (not toggled); a line loses its list and quote markers
	BRS_FORMAT_TITLE,	   // "# " (Title, Shift-Cmd-T)
	BRS_FORMAT_HEADING2,   // "## " (Heading, Shift-Cmd-H)
	BRS_FORMAT_HEADING3,   // "### " (Subheading, Shift-Cmd-J)
	BRS_FORMAT_BODY,	   // a plain paragraph (Body, Shift-Cmd-B)
	BRS_FORMAT_CODE_BLOCK, // the lines into a ``` fence, or out of the one they are in (Monostyle, Shift-Cmd-M)
	BRS_FORMAT_DASHED,	   // "- " items: Notes' dashed list (Shift-Cmd-8)
};

// the toolbar and its shortcuts (Cmd-B, ...); BRS_ERR_INVALID for an unknown format
int brs_editor_format(brs_editor_t *ed, size_t sel_start, size_t sel_end, enum brs_format_t format, size_t *BRS_NULLABLE new_start,
		size_t *BRS_NULLABLE new_end);

// Shift-Return: a line break that stays in the list item or quote ("> " again, spaces up to the
// item's text) without starting a new item; BRS_DONE outside them (the view breaks the line)
int brs_editor_line_break(brs_editor_t *ed, size_t caret, size_t *BRS_NULLABLE new_caret);
// Control-Cmd-Up/Down: the list items of the selected lines (with what is nested in them) swap
// with the item before (or after, if down) in their list; numbers stay in order. BRS_OK with no
// change at the end of the list, BRS_DONE outside lists
int brs_editor_move_item(brs_editor_t *ed, size_t sel_start, size_t sel_end, bool down, size_t *BRS_NULLABLE new_start,
		size_t *BRS_NULLABLE new_end);
// Cmd-L: "---" on a line of its own after the caret's line, the caret on a new line after it;
// BRS_DONE in code
int brs_editor_insert_rule(brs_editor_t *ed, size_t caret, size_t *BRS_NULLABLE new_caret);
// Option-Cmd-T: a table of cols columns (1 to 64), an empty header row and rows empty rows (up
// to 64), placed like the rule; the caret in its first cell. BRS_ERR_INVALID for other sizes
int brs_editor_insert_table(brs_editor_t *ed, size_t caret, unsigned cols, unsigned rows, size_t *BRS_NULLABLE new_start,
		size_t *BRS_NULLABLE new_end);
// Table commands in a GFM pipe table (the one sel_start's line is in): BRS_DONE outside one, so
// the view does its usual Tab, Return, Cmd-A. All but LINE_BREAK and SELECT also align the whole
// table ("| a   | bb |": cells padded to the display width of their column, a wide character 2;
// the delimiter row "| --- | :---: |"); the replacement leaves out what did not change. A caret
// that goes to a cell goes to the end of its content (after "| " in an empty one). The containers
// of the lines ("> ", a list item's indentation) are kept; a row with fewer cells gets empty ones,
// cells past the header's stay (GFM does not show them). The delimiter row counts as the header
enum BRS_CLOSED_ENUM brs_table_op_t {
	BRS_TABLE_NEXT_CELL = 1, // Tab: the cell after; past a row's last the next row's first; past the table's last a new row
	BRS_TABLE_PREV_CELL,  // Shift-Tab: the cell before; before a row's first the last of the row above; no change in the first header cell
	BRS_TABLE_ROW_DOWN,	  // Return: the same column a row down (past the delimiter row); past the last row a new row
	BRS_TABLE_ROW_UP,	  // Shift-Return: the same column a row up; from the header out of the table to the line before it (a new
						  // line if the table starts the text or follows a line that is not blank)
	BRS_TABLE_LINE_BREAK, // Option-Return: "<br>" for the selection in the cell (a GFM cell is one line); no change in the delimiter row
	BRS_TABLE_ADD_ROW_ABOVE,	// Option-Cmd-Up: an empty row above the caret's; in the header row below it (nothing goes above a header)
	BRS_TABLE_ADD_ROW_BELOW,	// Option-Cmd-Down: an empty row below the caret's
	BRS_TABLE_ADD_COLUMN_LEFT,	// Option-Cmd-Left: an empty column left of the caret's ("---")
	BRS_TABLE_ADD_COLUMN_RIGHT, // Option-Cmd-Right
	BRS_TABLE_DELETE_ROW,		// the caret's row, the caret to the same column of the row after (or before); no change in the header
	BRS_TABLE_DELETE_COLUMN,	// the caret's column; the only column: the whole table (its line's "> " or "- " stays, the caret there)
	BRS_TABLE_SELECT,			// Cmd-A: the content of the caret's cell; if it is selected (or empty) the table without its last line
								// break; if the table is, BRS_DONE (the view selects all)
	BRS_TABLE_ALIGN,			// only align; the selection stays where it was in its cells
};

// the selection after it in new_start and new_end (a caret if equal); BRS_ERR_INVALID for an
// unknown op
int brs_editor_table(brs_editor_t *ed, size_t sel_start, size_t sel_end, enum brs_table_op_t op, size_t *BRS_NULLABLE new_start,
		size_t *BRS_NULLABLE new_end);
// Cmd-K: the selection becomes "[text]()" (an address "[](address)"), no selection "[]()", the
// caret where the rest goes; in a link already its address gets selected, nothing changes.
// BRS_DONE for a selection across lines or in code
int brs_editor_link(brs_editor_t *ed, size_t sel_start, size_t sel_end, size_t *BRS_NULLABLE new_start, size_t *BRS_NULLABLE new_end);

// an attachment link, where the view draws the attachment in place of the text
struct brs_attachment_ref_t {
	size_t start;	// the whole link, [start, end) in the editor's unit: ![alt](blob:<id>), [name](blob:<id>),
	size_t end;		// [name][ref] whose definition is a blob, <blob:<id>>
	const char *id; // for brs_attachment_get()
	bool image;		// ![..]: shown as the image; else as a file
};

// the attachment links in text order; valid until the next call on the library or any of its
// handles (like spans: ask after a batch of changes)
int brs_editor_attachments(brs_editor_t *ed, const struct brs_attachment_ref_t * BRS_NULLABLE * BRS_NONNULL refs, size_t *n);
// insert an attachment at pos as ![name](blob:<id>) (an image) or [name](blob:<id>), and add the
// file to the library (an encrypted copy: the file may go away afterwards). The thumbnail is
// optional (JPEG or PNG bytes made by the UI, kept as "<name>.thumb.jpg" or ".png"). Encrypting a
// large file takes a while on the library's thread
int brs_editor_attach(brs_editor_t *ed, size_t pos, const char *file, const char *name, const char *mime, const void *BRS_NULLABLE thumb,
		size_t thumb_len, uint32_t width, uint32_t height);

// a cursor or selection end that follows the text through the changes of brs_remote_edit_cb:
// save it before they come (e.g. at each selection change), read it after
typedef struct brs_cursor_t {
	uint64_t opaque[3];
} brs_cursor_t;

int brs_editor_cursor_save(brs_editor_t *ed, size_t pos, brs_cursor_t *cursor);
int brs_editor_cursor_pos(brs_editor_t *ed, const brs_cursor_t *cursor, size_t *pos);


/* =========================================================
 * attachments
 * ========================================================= */

struct brs_attachment_t {
	const char *id;
	const char *name;
	const char *mime;
	uint64_t size;
	uint32_t width; // images: as given when attached, else 0
	uint32_t height;
	const char *BRS_NULLABLE thumb; // a decrypted thumbnail file, NULL if none (yet)
	const char *BRS_NULLABLE path;	// the decrypted file if cached, else NULL: brs_attachment_open() makes it
	bool local;						// the encrypted file is here (added here or downloaded); false: it comes with a
									// round with BRS_SYNC_BLOBS, then BRS_CHANGE_ATTACHMENT
	bool cached;					// a decrypted copy is ready: path is set
};

// what to show in place of an attachment: never decrypts the file itself (a video can take
// seconds), only the small thumbnail. BRS_ERR_NOTFOUND if the attachment is not known (yet:
// another device's, before sync)
int brs_attachment_get(brs_lib_t *lib, const char *id, void (*cb)(void *BRS_NULLABLE arg, const struct brs_attachment_t *a),
		void *BRS_NULLABLE arg);
// the decrypted file, to open or share: made in the cache in this call unless .cached (the
// whole file is decrypted: show progress for a large one first). BRS_ERR_MISSING if not .local
// yet, BRS_ERR_NOTFOUND if unknown. The path stays valid until brs_lib_cache_trim() drops it
int brs_attachment_open(brs_lib_t *lib, const char *id, void (*cb)(void *BRS_NULLABLE arg, const char *path), void *BRS_NULLABLE arg);
// drop the decrypted copies of attachments, the least recently opened first, until they take
// at most max_bytes (0: all). At start and when going to the background, with a limit the
// platform picks (~1 GB); files open now stay readable
int brs_lib_cache_trim(brs_lib_t *lib, uint64_t max_bytes);


/* =========================================================
 * rich text: HTML -> Markdown
 *
 * Paste (the pasteboard's HTML, or RTF the platform made HTML of) and import (the bodies of Apple
 * Notes) read the same on every platform: the core makes the Markdown. A pure function, no
 * library needed; any thread. Headings h1 "# ", h2 "## ", h3..h6 "### "; bold, italic, strike
 * and code from tags and from CSS (font-weight, font-style, line-through, a monospaced
 * font-family: what Google Docs and Word write); pre or a line all in code a fenced block; links
 * http(s) and mailto; lists nested at the parent's content column, checkboxes as tasks;
 * blockquote; hr; tables aligned as brs_editor_table() aligns them. Scripts, styles, svg, forms
 * and pictures from addresses are dropped; nothing is fetched.
 * ========================================================= */

// a picture an HTML holds as a data: URL, in place of which brs_md_from_html wrote a placeholder
struct brs_html_image_t {
	const char *mime;		 // "image/png", lower case
	const void *data;		 // decoded bytes
	size_t len;				 // > 0
	const char *placeholder; // the exact text in the Markdown that stands for it (on a line of its own)
};
// a non-zero return stops the conversion: brs_md_from_html returns it
typedef int (*brs_html_image_cb)(void *BRS_NULLABLE arg, const struct brs_html_image_t *image);

// flags of brs_md_from_html: when it shows nothing Markdown would (BRS_DONE), still hand over its
// text: the lines as they show, without Markdown or escapes (an import has nothing else to use)
#define BRS_HTML_PLAIN 1u

// the Markdown of an HTML fragment or document (UTF-8; a BOM or another charset is the caller's
// to convert; bytes that are not UTF-8 become U+FFFD), handed to cb once: no blank lines at
// either end, a line break after the last line. BRS_DONE if it shows nothing Markdown would, or
// all its text is code (paste the plain text instead): cb is not called then, unless flags has
// BRS_HTML_PLAIN. images may be NULL (pictures dropped); with images, a picture makes it
// Markdown. Malformed HTML is read as browsers would, best effort. BRS_ERR_RANGE over 64 MiB,
// BRS_ERR_INVALID for unknown flags
int brs_md_from_html(const char *html, size_t len, unsigned flags, brs_html_image_cb BRS_NULLABLE images, void *BRS_NULLABLE arg,
		void (*cb)(void *BRS_NULLABLE arg, const char *md, size_t md_len), void *BRS_NULLABLE out_arg);


/* =========================================================
 * sync
 *
 * The sync engine reads and writes encrypted objects on a storage (docs/design.md §8, §10). It
 * does no I/O itself: brs_lib_sync_next() hands out requests (include/beresta/sync.h) and the
 * platform performs them with URLSession on Apple, then hands back the responses with
 * brs_lib_sync_complete(), in any order. The requests can run on other threads; the
 * brs_lib_sync_* calls stay on the library's thread. The desktop has a brs_storage_t (libcurl)
 * for each kind of storage and lets a worker thread perform the requests (brs_lib_sync_start).
 *
 * Schedule rounds at start-up, ~2 s after edits, every 30–60 s while the app is in front, and
 * when the relay pokes (a poke from the device's own tag can be ignored).
 *
 * A library restored from a backup that wrote before it synced has used again the numbers of
 * its ops that the storage has from its lost future. The round sees that, moves the library to
 * a new device id (every local edit stays, the lost ones come in like another device's) and runs
 * again, all inside the round of any kind: brs_lib_sync_next() says BRS_WAIT until the requests
 * still out are completed, then hands out the new ones. Open notes the move touched come to
 * their views as the whole text in one change, and lose their undo. The device's tag changes:
 * read brs_lib_sync_tag() again after a round. Every request handed out must be completed.
 * ========================================================= */

// begin a round: flags of enum brs_sync_flags_t (BRS_SYNC_ALL daily, PULL | PUSH | BLOBS
// otherwise). BRS_ERR_STATE if one is running
int brs_lib_sync_begin(brs_lib_t *lib, unsigned flags);
// the next request to perform: BRS_OK and *req; BRS_WAIT while the engine waits for responses
// (call again after the next brs_lib_sync_complete); BRS_DONE when the round is over (then
// brs_lib_sync_result); a negative error ends the round. What *req points to stays valid until
// the request is completed, also after its round ended (cancel, an error): a late completion is
// taken and dropped. brs_lib_close() frees requests still out: complete or abandon them before
int brs_lib_sync_next(brs_lib_t *lib, struct brs_req_t *req);
// the response to request id; resp and what it points to only need to live during the call.
// Changes of open notes reach their editors from here. A negative error ends the round
int brs_lib_sync_complete(brs_lib_t *lib, uint32_t id, const struct brs_resp_t *resp);
// the outcome of the last round: BRS_OK, or its error (BRS_ERR_CRYPTO: the storage belongs to
// another key; BRS_ERR_AUTH: the storage refused the credentials; BRS_ERR_NET; BRS_ERR_CONFLICT:
// this device's history forked again within one round; BRS_ERR_CORRUPT: a restored note could
// not be rebuilt for the new device id, nothing changed)
int brs_lib_sync_result(brs_lib_t *lib, struct brs_sync_stats_t *BRS_NULLABLE stats);
// cancel the running round (of either kind); what was applied stays
void brs_lib_sync_cancel(brs_lib_t *lib);
// this device's tag: the "from" of its own relay pokes; it changes when a restored backup moves
// to a new device id (see above), so read it again after each round
void brs_lib_sync_tag(brs_lib_t *lib, char tag[BRS_NONNULL BRS_SYNC_TAG_LEN + 1]);

// the relay secret of this library, 64 hex characters: derived from the key, so every device
// has it and the Worker gets it once at deploy (`beresta relay-secret`)
#define BRS_RELAY_SECRET_LEN 64
void brs_lib_relay_secret(brs_lib_t *lib, char secret[BRS_NONNULL BRS_RELAY_SECRET_LEN + 1]);

// a storage of the desktop (libcurl):
//   dir:/path   s3://bucket/prefix?endpoint=https://...&region=auto   webdav(s)://host/path
//   relay(s)://host
// credentials: in the URI (user:password@) or from BERESTA_S3_ACCESS_KEY, BERESTA_S3_SECRET_KEY,
// BERESTA_WEBDAV_USER, BERESTA_WEBDAV_PASSWORD, BERESTA_RELAY_SECRET; relay_secret (may be NULL)
// is used for a relay URI that has none
typedef struct brs_storage_t brs_storage_t;
int brs_storage_open(const char *uri, const char *BRS_NULLABLE relay_secret, brs_storage_t * BRS_NULLABLE * BRS_NONNULL out);
void brs_storage_free(brs_storage_t *BRS_NULLABLE st);
// perform one request (blocking); *resp stays valid until the next call on st
int brs_storage_exec(brs_storage_t *st, const struct brs_req_t *req, struct brs_resp_t *resp);
// a relay's realtime pokes (blocking, on a thread of its own): on_poke gets the tag of the
// device that wrote (ignore your own, brs_lib_sync_tag), or NULL after every (re)connect (pokes
// may have been missed: sync); a non-zero return stops. Returns when *stop becomes non-zero.
// BRS_ERR_STATE if the storage is not a relay or libcurl was built without WebSocket support:
// poll instead. on_poke runs on the listener's thread, not the library's
int brs_storage_listen(brs_storage_t *st, int (*on_poke)(void *BRS_NULLABLE arg, const char *BRS_NULLABLE from), void *BRS_NULLABLE arg,
		volatile int *stop);

// a round whose requests a worker thread performs with st (GTK and the other desktops): the
// library stays on its own thread and is not blocked. The worker calls wake(arg) from its thread
// whenever responses are ready (e.g. wake does g_idle_add(): wake must be thread-safe); then
// call brs_lib_sync_pump() on the library's thread. st belongs to the worker until the round is
// over: use it for nothing else meanwhile, free it afterwards (or keep it for the next round).
// Returns what brs_lib_sync_pump() returns; BRS_ERR_STATE if a round is running
int brs_lib_sync_start(brs_lib_t *lib, brs_storage_t *st, unsigned flags, void (*wake)(void *BRS_NULLABLE arg), void *BRS_NULLABLE arg);
// complete the responses that are ready (changes reach open editors from here) and hand out the
// next requests: BRS_WAIT while the round runs (call again after the next wake), BRS_DONE when it
// is over (then brs_lib_sync_result) or when no round of brs_lib_sync_start() runs.
// brs_lib_sync_cancel() and brs_lib_close() stop the worker: they wait for the request in flight
int brs_lib_sync_pump(brs_lib_t *lib);

// one whole round on the calling thread against a URI (the CLI, scripts, tests): blocks for the
// network
int brs_lib_sync(brs_lib_t *lib, const char *uri, unsigned flags, struct brs_sync_stats_t *BRS_NULLABLE stats);


BRS_ASSUME_NONNULL_END

#ifdef __cplusplus
}
#endif

#endif // BERESTA_H
