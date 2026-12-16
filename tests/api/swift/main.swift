// The public API as Swift sees it: the module Beresta (include/beresta/module.modulemap),
// nullability, closed enums, the sync loop of Apple with BRS_WAIT. Run by ctest as
// test_api_swift when swiftc is found (macOS); by hand:
//
//   B=build; I=include
//   xcrun swiftc -I $I -I $I/beresta tests/api/swift/main.swift -o /tmp/swift_api \
//     $B/src/api/libbrs_api.a ... (every brs_* library, libsodium, libzstd, -lcurl;
//     -sanitize=address,undefined if built with BRS_SANITIZE)
//   /tmp/swift_api "$(mktemp -d)"
//
// It exits with 1 at the first failed check.

import Beresta
import Foundation

var failures = 0
func check(_ ok: Bool, _ what: String, line: Int = #line) {
    if !ok {
        print("main.swift:\(line): \(what)")
        failures += 1
    }
}
func ok(_ rc: Int32, _ what: String, line: Int = #line) {
    check(rc >= 0, "\(what): \(String(cString: brs_strerror(rc)))", line: line)
}

let dir = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : NSTemporaryDirectory()

// keys: the recovery key round trip
var key = [UInt8](repeating: 0, count: Int(BRS_KEY_LEN))
brs_key_generate(&key)
var recovery = [CChar](repeating: 0, count: Int(BRS_RECOVERY_LEN) + 1)
ok(brs_key_to_recovery(key, &recovery, recovery.count), "recovery")
check(strlen(recovery) == Int(BRS_RECOVERY_LEN), "recovery length")
var back = [UInt8](repeating: 0, count: Int(BRS_KEY_LEN))
ok(brs_key_from_recovery(recovery, &back), "from recovery")
check(back == key, "the key came back")
check(brs_err_t(rawValue: brs_key_from_recovery("nonsense", &back)) == .BRS_ERR_INVALID, "a typo")

// open two libraries of the same key (two devices)
func open(_ name: String) -> OpaquePointer? {
    var lib: OpaquePointer?
    let rc = key.withUnsafeBufferPointer { k in
        "\(dir)/\(name).db".withCString { path in
            name.withCString { device in
                var cfg = brs_lib_cfg_t(path: path, key: k.baseAddress!, device_name: device, clock: nil)
                return brs_lib_open(&cfg, &lib)
            }
        }
    }
    ok(rc, "open \(name)")
    return lib
}
guard let mac = open("mac"), let phone = open("phone") else { exit(1) }

// change events: a C callback with the model as its context; the enum is exhaustive
final class Model {
    var notes = 0, folders = 0, tags = 0
}
let model = Model()
brs_lib_on_change(phone, { arg, change, id in
    let m = Unmanaged<Model>.fromOpaque(arg!).takeUnretainedValue()
    switch change {
    case .BRS_CHANGE_NOTE, .BRS_CHANGE_NOTE_GONE: m.notes += 1
    case .BRS_CHANGE_FOLDER: m.folders += 1
    case .BRS_CHANGE_TAGS: m.tags += 1
    case .BRS_CHANGE_ATTACHMENT: break
    }
}, Unmanaged.passUnretained(model).toOpaque())

var idBuf = [CChar](repeating: 0, count: Int(BRS_ID_LEN) + 1)
ok(brs_note_create(mac, nil, "# Привіт 👋\n- [ ] кава #дім", &idBuf), "create")
let noteId = String(cString: idBuf)

// lists: a zero query (all fields optional), notes collected into Swift values
struct Note { let id: String; let title: String; let tags: [String]; let image: String? }
func notes(_ lib: OpaquePointer, _ q: brs_note_query_t = brs_note_query_t()) -> [Note] {
    var out: [Note] = []
    var q = q
    _ = withUnsafeMutablePointer(to: &out) { p in
        brs_notes(lib, &q, { arg, n in
            arg!.assumingMemoryBound(to: [Note].self).pointee.append(
                Note(id: String(cString: n.pointee.id), title: String(cString: n.pointee.title),
                     tags: UnsafeBufferPointer(start: n.pointee.tags, count: Int(n.pointee.n_tags)).map { String(cString: $0) },
                     image: n.pointee.first_image.map { String(cString: $0) }))
            return 0
        }, p)
    }
    return out
}
check(notes(mac).map(\.title) == ["Привіт 👋"], "the note's title")
check(notes(mac).first?.tags == ["дім"] && notes(mac).first?.image == nil, "the note's tags")
ok(brs_note_create(mac, nil, "Абетка", &idBuf), "create")
var byTitle = brs_note_query_t()
byTitle.order = .BRS_ORDER_TITLE
var count: UInt32 = 0
ok(brs_note_count(mac, &byTitle, &count), "count")
check(notes(mac, byTitle).map(\.title) == ["Абетка", "Привіт 👋"] && count == 2, "by title")
ok(brs_note_purge(mac, String(cString: idBuf)), "purge")

// sync as Apple drives it: next / perform / complete, BRS_WAIT while responses are due. The
// requests are performed here with the desktop storage, as URLSession would
let storagePath = "\(dir)/storage"
try? FileManager.default.createDirectory(atPath: storagePath, withIntermediateDirectories: true)
func sync(_ lib: OpaquePointer) {
    var st: OpaquePointer?
    ok(brs_storage_open("dir:\(storagePath)", nil, &st), "storage")
    ok(brs_lib_sync_begin(lib, brs_sync_flags_t([.BRS_SYNC_PULL, .BRS_SYNC_PUSH, .BRS_SYNC_BLOBS]).rawValue), "begin")
    var pending: [(UInt32, brs_resp_t)] = []
    loop: while true {
        var req = brs_req_t()
        let rc = brs_lib_sync_next(lib, &req)
        switch brs_err_t(rawValue: rc) {
        case .BRS_OK?:
            var resp = brs_resp_t()
            _ = brs_storage_exec(st!, &req, &resp)
            pending.append((req.id, resp))
            // answer later and out of order, as a URLSession would
            if pending.count > 1 {
                let (id, resp) = pending.removeFirst()
                var r = resp
                ok(brs_lib_sync_complete(lib, id, &r), "complete")
            }
        case .BRS_WAIT?:
            check(!pending.isEmpty, "waits with nothing in flight")
            guard !pending.isEmpty else { break loop }
            var (id, resp) = pending.removeLast()
            ok(brs_lib_sync_complete(lib, id, &resp), "complete")
        case .BRS_DONE?:
            break loop
        default:
            check(false, "next: \(String(cString: brs_strerror(rc)))")
            break loop
        }
    }
    var stats = brs_sync_stats_t()
    ok(brs_lib_sync_result(lib, &stats), "the round")
    brs_storage_free(st)
}
sync(mac)
sync(phone)
check(notes(phone).map(\.id) == [noteId], "the note reached the phone")
check(model.notes >= 1 && model.tags >= 1, "the phone heard of the note and its tag")

// the editor in UTF-16: an NSMutableString is the view, remote edits change it in place
final class View {
    let text = NSMutableString()
    var undo = (false, false)
}
let view = View()
var ed: OpaquePointer?
ok(brs_editor_open(phone, noteId, .BRS_UNIT_UTF16, &ed), "editor")
var tp: UnsafePointer<CChar>?
var tl = 0
ok(brs_editor_text(ed!, &tp, &tl), "text")
view.text.setString(String(cString: tp!))
brs_editor_on_remote_edit(ed!, { arg, pos, del, ins, len in
    let v = Unmanaged<View>.fromOpaque(arg!).takeUnretainedValue()
    let s = String(decoding: UnsafeRawBufferPointer(start: ins, count: len), as: UTF8.self)
    v.text.replaceCharacters(in: NSRange(location: pos, length: del), with: s)
}, Unmanaged.passUnretained(view).toOpaque())
brs_editor_on_undo_state(ed!, { arg, canUndo, canRedo in
    Unmanaged<View>.fromOpaque(arg!).takeUnretainedValue().undo = (canUndo, canRedo)
}, Unmanaged.passUnretained(view).toOpaque())
func same(_ ed: OpaquePointer, _ v: View) -> Bool {
    var p: UnsafePointer<CChar>?
    guard brs_editor_text(ed, &p, nil) >= 0, let p else { return false }
    return String(cString: p) == v.text as String && brs_editor_length(ed) == v.text.length
}
check(brs_editor_length(ed!) == view.text.length, "UTF-16 length")

// the user types an emoji at the end of the view: the view has it first, then the core
let typed = "🍎"
let at = view.text.length
view.text.append(typed)
ok(brs_editor_replace(ed!, at, 0, typed, strlen(typed)), "replace")
check(same(ed!, view), "the view and the core after typing")
check(view.undo == (true, false), "the Edit menu can undo")

// half a surrogate pair is refused and the view gets the core's text back
view.text.deleteCharacters(in: NSRange(location: at + 1, length: 1))
check(brs_err_t(rawValue: brs_editor_replace(ed!, at + 1, 1, nil, 0)) == .BRS_ERR_RANGE, "half a pair")
check(same(ed!, view), "the view was put back")

// a second window on the same note, in code points: its typing reaches this view
brs_editor_break_undo(ed!)
var ed2: OpaquePointer?
ok(brs_editor_open(phone, noteId, .BRS_UNIT_CODEPOINT, &ed2), "second editor")
ok(brs_editor_replace(ed2!, 0, 0, ">", 1), "second window types")
check(same(ed!, view), "the first window sees it")
brs_editor_close(ed2)

// undo from the menu (the second window's '>'): the range that came back
brs_editor_break_undo(ed!)
var start = 0, end = 0
ok(brs_editor_undo(ed!, &start, &end), "undo")
check(same(ed!, view) && start == end, "undo of typing leaves a caret")
check(view.undo.1, "the Edit menu can redo")

// spans: ranges of NSString, kinds as an exhaustive enum
var spans: UnsafePointer<brs_span_t>?
var n = 0
ok(brs_editor_spans(ed!, &spans, &n), "spans")
var heading = false
for s in UnsafeBufferPointer(start: spans, count: n) {
    switch s.style {
    case .BRS_STYLE_HEADING: heading = view.text.substring(with: NSRange(location: s.start, length: s.end - s.start)) == "# Привіт 👋"
    default: break
    }
}
check(heading, "the heading span covers the first line")

// a cursor that follows remote edits
var cur = brs_cursor_t()
ok(brs_editor_cursor_save(ed!, 2, &cur), "cursor")
var pos = 0
ok(brs_editor_cursor_pos(ed!, &cur, &pos), "cursor back")
check(pos == 2, "cursor position")

// Markdown commands: the core makes the edit, the view hears of it as a remote edit
var caret = view.text.length
ok(brs_editor_newline(ed!, caret, &caret), "Return")
check(same(ed!, view) && view.text.hasSuffix("\n- [ ] ") && caret == view.text.length, "Return continues the task list")
let wave = view.text.range(of: "👋")
var selStart = wave.location, selEnd = wave.location + wave.length
ok(brs_editor_format(ed!, selStart, selEnd, .BRS_FORMAT_BOLD, &selStart, &selEnd), "Cmd-B")
check(same(ed!, view) && view.text.contains("**👋**")
      && view.text.substring(with: NSRange(location: selStart, length: selEnd - selStart)) == "👋", "bold keeps the emoji selected")

// attachment links as NSRanges, to draw the attachment in place of the text
let link = "![кіт](blob:00112233445566778899aabbccddeeff)"
let linkAt = view.text.length
view.text.append(link)
ok(brs_editor_replace(ed!, linkAt, 0, link, strlen(link)), "type a link")
var refs: UnsafePointer<brs_attachment_ref_t>?
var nRefs = 0
ok(brs_editor_attachments(ed!, &refs, &nRefs), "attachments")
let ref = UnsafeBufferPointer(start: refs, count: nRefs).first
check(ref.map { $0.image && String(cString: $0.id) == "00112233445566778899aabbccddeeff"
                && view.text.substring(with: NSRange(location: $0.start, length: $0.end - $0.start)) == link } ?? false,
      "the attachment link")

// Swift may free the library first: the editor is detached, its close frees it
brs_lib_close(phone)
check(brs_err_t(rawValue: brs_editor_text(ed!, &tp, nil)) == .BRS_ERR_STATE, "detached editor")
brs_editor_close(ed)
brs_lib_close(mac)

if failures > 0 {
    print("\(failures) checks failed")
    exit(1)
}
print("ok")
