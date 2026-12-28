#!/usr/bin/env python3
"""Makes po/uk.po for the Linux app out of the macOS app's tables (docs/ui.md §8.1).

The strings of the app are found by xgettext in src/: C_("Table", "English") for one string,
NPC_("Table", "one", "other", n) for a plural. The table is the msgctxt, the English text the
msgid: they are the table and the key of apps/macos/Beresta/Resources/uk.lproj/<Table>.strings,
or of apps/apple/Resources/uk.lproj (Core, which iOS shares), whose translation is taken as is
(%@ becomes %s). Plurals come from <Table>.stringsdict: the English one/other forms (en.lproj)
are msgid and msgid_plural, the Ukrainian one/few/many forms msgstr[0..2].

Strings only Linux has, or that must read differently there ("this Mac" -> "this computer",
docs/ui.md §8.3), live in po/uk/<Table>.strings in the same format; they win over the macOS
ones. A plural there is one entry: "one|other" = "one|few|many".

--check fails (exit 1) when a string has no translation.
"""

import argparse
import os
import plistlib
import re
import subprocess
import sys
import tempfile

PLURAL_FORMS = (
    "nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);"
)


def to_c(s):
    """%@ and %1$@ of Foundation are %s and %1$s in C."""
    return re.sub(r"%(\d+\$)?@", lambda m: "%" + (m.group(1) or "") + "s", s)


def unescape_strings(s):
    out, i = [], 0
    while i < len(s):
        c = s[i]
        if c == "\\" and i + 1 < len(s):
            n = s[i + 1]
            out.append({"n": "\n", "t": "\t", '"': '"', "\\": "\\", "r": "\r"}.get(n, n))
            i += 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


STRINGS_RE = re.compile(r'"((?:[^"\\]|\\.)*)"\s*=\s*"((?:[^"\\]|\\.)*)"\s*;', re.S)


def read_strings(path):
    with open(path, encoding="utf-8") as f:
        text = f.read()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"^\s*//.*$", "", text, flags=re.M)
    return {unescape_strings(k): unescape_strings(v) for k, v in STRINGS_RE.findall(text)}


def read_stringsdict(path):
    """{key: {form: text}} of the first plural variable of each entry."""
    with open(path, "rb") as f:
        plist = plistlib.load(f)
    out = {}
    for key, entry in plist.items():
        for name, var in entry.items():
            if isinstance(var, dict) and var.get("NSStringFormatSpecTypeKey") == "NSStringPluralRuleType":
                out[key] = {form: var[form] for form in ("zero", "one", "two", "few", "many", "other") if form in var}
                break
    return out


def load_apple_tables(resources, single, plural):
    uk, en = os.path.join(resources, "uk.lproj"), os.path.join(resources, "en.lproj")
    for name in sorted(os.listdir(uk)):
        table, ext = os.path.splitext(name)
        if ext == ".strings":
            for k, v in read_strings(os.path.join(uk, name)).items():
                single[(table, to_c(k))] = to_c(v)
        elif ext == ".stringsdict":
            uk_forms = read_stringsdict(os.path.join(uk, name))
            en_path = os.path.join(en, name)
            en_forms = read_stringsdict(en_path) if os.path.exists(en_path) else {}
            for key, forms in uk_forms.items():
                e = en_forms.get(key, {})
                one, other = to_c(e.get("one", key)), to_c(e.get("other", key))
                plural[(table, one, other)] = [to_c(forms.get(f, forms.get("other", ""))) for f in ("one", "few", "many")]


def load_tables(apple, linux):
    single, plural = {}, {}
    for resources in apple:
        load_apple_tables(resources, single, plural)
    if linux and os.path.isdir(linux):
        for name in sorted(os.listdir(linux)):
            table, ext = os.path.splitext(name)
            if ext != ".strings":
                continue
            for k, v in read_strings(os.path.join(linux, name)).items():
                if "|" in k:
                    one, other = k.split("|", 1)
                    plural[(table, one, other)] = v.split("|")
                else:
                    single[(table, k)] = v
    return single, plural


def po_unescape(s):
    return unescape_strings(s)


def parse_pot(text):
    entries, cur, field = [], {}, None
    for line in text.splitlines() + [""]:
        line = line.strip()
        if not line:
            if cur.get("msgid"):
                entries.append(cur)
            cur, field = {}, None
            continue
        if line.startswith("#"):
            continue
        m = re.match(r'^(msgctxt|msgid_plural|msgid|msgstr(?:\[\d+\])?)\s+"(.*)"$', line)
        if m:
            field = m.group(1)
            cur[field] = po_unescape(m.group(2))
        elif line.startswith('"') and field:
            cur[field] += po_unescape(line[1:-1])
    return entries


def po_escape(s):
    return s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t")


def po_string(keyword, s):
    if "\n" in s[:-1]:
        parts = [p + "\n" for p in s.split("\n")[:-1]] + ([s.split("\n")[-1]] if not s.endswith("\n") else [])
        return keyword + ' ""\n' + "\n".join('"%s"' % po_escape(p) for p in parts if p) + "\n"
    return '%s "%s"\n' % (keyword, po_escape(s))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--xgettext", default="xgettext")
    ap.add_argument("--sources", required=True)
    ap.add_argument("--apple", action="append", required=True,
                    help="a directory of .lproj tables: apps/macos/Beresta/Resources, apps/apple/Resources")
    ap.add_argument("--linux", help="apps/linux/po/uk")
    ap.add_argument("--out", required=True)
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()

    files = sorted(
        os.path.join(d, f) for d, _, fs in os.walk(a.sources) for f in fs if f.endswith((".c", ".h"))
    )
    with tempfile.TemporaryDirectory() as tmp:
        pot = os.path.join(tmp, "beresta.pot")
        subprocess.run(
            [a.xgettext, "--language=C", "--from-code=UTF-8", "--no-wrap", "--keyword=C_:1c,2", "--keyword=NC_:1c,2",
             "--keyword=NPC_:1c,2,3", "--force-po", "-o", pot] + files,
            check=True,
        )
        with open(pot, encoding="utf-8") as f:
            entries = parse_pot(f.read())

    single, plural = load_tables(a.apple, a.linux)
    missing, out = [], []
    out.append('msgid ""\nmsgstr ""\n"Project-Id-Version: beresta\\n"\n"Language: uk\\n"\n'
               '"MIME-Version: 1.0\\n"\n"Content-Type: text/plain; charset=UTF-8\\n"\n'
               '"Content-Transfer-Encoding: 8bit\\n"\n"Plural-Forms: %s\\n"\n' % PLURAL_FORMS)
    for e in entries:
        ctx, msgid = e.get("msgctxt"), e["msgid"]
        if ctx is None:
            missing.append("(no table) " + repr(msgid))
            continue
        block = po_string("msgctxt", ctx) + po_string("msgid", msgid)
        if "msgid_plural" in e:
            forms = plural.get((ctx, msgid, e["msgid_plural"]))
            if not forms:
                missing.append("%s: %r | %r" % (ctx, msgid, e["msgid_plural"]))
                continue
            block += po_string("msgid_plural", e["msgid_plural"])
            for i, form in enumerate(forms):
                block += po_string("msgstr[%d]" % i, form)
        else:
            tr = single.get((ctx, msgid))
            if tr is None:
                missing.append("%s: %r" % (ctx, msgid))
                continue
            block += po_string("msgstr", tr)
        out.append(block)

    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w", encoding="utf-8") as f:
        f.write("\n".join(out))
    if missing:
        print("strings2po: %d strings have no Ukrainian translation (add them to apps/linux/po/uk/<Table>.strings):"
              % len(missing), file=sys.stderr)
        for m in missing:
            print("  " + m, file=sys.stderr)
        if a.check:
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
