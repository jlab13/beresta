#!/usr/bin/env bash
# End-to-end: two or three libraries of one key sync through the CLI, over a dir storage and,
# when rclone is installed, over S3 and WebDAV servers of rclone on localhost.
#
#   test_cli.sh <path to beresta>
set -eu

B=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
TMP=$(mktemp -d "${TMPDIR:-/tmp}/brs-cli-XXXXXX")
PIDS=""
cleanup() {
	for p in $PIDS; do kill "$p" 2>/dev/null || true; done
	rm -rf "$TMP"
}
trap cleanup EXIT
cd "$TMP"
FAILED=0

fail() {
	echo "FAIL: $*" >&2
	FAILED=1
}

same() { # <what> <a> <b>
	if [ "$2" != "$3" ]; then
		fail "$1 differs"
		printf '%s\n---\n%s\n' "$2" "$3" >&2
	fi
}

# scenario <name> <uri>: a and b edit, sync, converge; c with another key is refused
scenario() {
	name=$1
	uri=$2
	echo "== $name"
	mkdir "$name" && cd "$name"
	key=$("$B" -l a.db init 2>/dev/null)
	export BERESTA_KEY="$key"
	sync() { "$B" -l "$1.db" sync "$uri" ${2:-} >/dev/null || fail "$name: sync of $1"; }

	f=$("$B" -l a.db folder-add "Робота")
	n=$("$B" -l a.db new -f "$f" "# Покупки
- [ ] молоко
- [x] хліб #дім")
	sync a
	sync b
	same "$name: notes" "$("$B" -l a.db ls)" "$("$B" -l b.db ls)"
	same "$name: folders" "$("$B" -l a.db folders)" "$("$B" -l b.db folders)"
	same "$name: tags" "$("$B" -l a.db tags)" "$("$B" -l b.db tags)"

	# both edit the same note before seeing the other's edit
	"$B" -l a.db append "$n" "- [ ] кава"
	"$B" -l b.db replace "$n" 0 0 "Субота: "
	"$B" -l b.db pin "$n"
	sync a
	sync b
	sync a
	same "$name: text after concurrent edits" "$("$B" -l a.db cat "$n")" "$("$B" -l b.db cat "$n")"
	case $("$B" -l a.db cat "$n") in
	"Субота: # Покупки"*"кава") ;;
	*) fail "$name: merged text: $("$B" -l a.db cat "$n")" ;;
	esac
	same "$name: notes after concurrent edits" "$("$B" -l a.db ls)" "$("$B" -l b.db ls)"

	# an attachment goes with its note
	head -c 300000 /dev/urandom >photo.bin
	"$B" -l a.db attach "$n" photo.bin image/jpeg
	sync a
	sync b
	id=$("$B" -l b.db cat "$n" | sed -n 's/.*blob:\([0-9a-f]\{32\}\).*/\1/p')
	path=$("$B" -l b.db attachment "$id" | cut -f5)
	if [ -f "$path" ] && cmp -s "$path" photo.bin; then :; else fail "$name: attachment on b: $path"; fi

	# trash and a new device that comes late
	"$B" -l b.db trash "$n"
	sync b
	sync a all
	sync c
	same "$name: the trash on a third device" "$("$B" -l a.db ls -T)" "$("$B" -l c.db ls -T)"
	same "$name: the third device's text" "$("$B" -l a.db cat "$n")" "$("$B" -l c.db cat "$n")"

	# another key on the same storage is refused
	BERESTA_KEY=$("$B" -l other.db init 2>/dev/null) "$B" -l other.db sync "$uri" >/dev/null 2>err.txt &&
		fail "$name: a library of another key synced"
	grep -q "crypto\|key" err.txt || fail "$name: the wrong key error: $(cat err.txt)"
	unset BERESTA_KEY
	cd "$TMP"
}

scenario dir "dir:$TMP/dir-storage"

# a library restored from a backup writes before it syncs: the sync moves it to a new device id
# and both of its lives stay
echo "== restore from a backup"
mkdir restore && cd restore
BERESTA_KEY=$("$B" -l a.db init 2>/dev/null) && export BERESTA_KEY
uri="dir:$TMP/restore-storage"
n=$("$B" -l a.db new "Спільна нотатка")
"$B" -l a.db sync "$uri" >/dev/null || fail "restore: the first sync"
cp a.db backup.db
if [ -f a.db-wal ]; then cp a.db-wal backup.db-wal; fi
"$B" -l a.db append "$n" "з майбутнього"
"$B" -l a.db sync "$uri" >/dev/null || fail "restore: the sync before the loss"
"$B" -l backup.db append "$n" "після відновлення"
"$B" -l backup.db new "Нова після відновлення" >/dev/null
"$B" -l backup.db sync "$uri" >/dev/null || fail "restore: the sync of the restored library"
"$B" -l b.db sync "$uri" >/dev/null || fail "restore: another device"
same "restore: text" "$("$B" -l backup.db cat "$n")" "$("$B" -l b.db cat "$n")"
case $("$B" -l b.db cat "$n") in
*"з майбутнього"*"після відновлення"* | *"після відновлення"*"з майбутнього"*) ;;
*) fail "restore: both lives in the text: $("$B" -l b.db cat "$n")" ;;
esac
same "restore: notes" "$("$B" -l backup.db ls)" "$("$B" -l b.db ls)"
unset BERESTA_KEY
cd "$TMP"

echo "== import and export"
mkdir -p md/Робота md/.hidden
printf '# Ідеї\nзробити #beresta\n' >md/ideas.md
printf '# План / звіт\n- [ ] звіт\n' >"md/Робота/план.md"
printf 'skip' >md/.hidden/x.md
touch -t 202001021530 md/ideas.md
BERESTA_KEY=$("$B" -l io.db init 2>/dev/null) && export BERESTA_KEY
"$B" -l io.db import md 2>/dev/null || fail "import"
"$B" -l io.db export out 2>/dev/null || fail "export"
cmp -s md/ideas.md "out/Ідеї.md" || fail "export of the default folder: $(ls out)"
cmp -s "md/Робота/план.md" "out/Робота/План - звіт.md" || fail "export of a folder: $(ls out/Робота)"
[ "$("$B" -l io.db tags)" = "#beresta  1" ] || fail "tags of imported notes"
case $("$B" -l io.db ls) in
*"2020-01-02 15:30  Ідеї"*) ;;
*) fail "import keeps the file's date: $("$B" -l io.db ls)" ;;
esac
unset BERESTA_KEY

# a free TCP port (python3 is everywhere we test; fall back to a fixed one)
port() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])' 2>/dev/null || echo "$1"; }

wait_port() {
	i=0
	while ! (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null; do
		i=$((i + 1))
		[ $i -lt 100 ] || return 1
		sleep 0.1
	done
}

if command -v rclone >/dev/null 2>&1; then
	mkdir -p s3root/beresta webdavroot
	p=$(port 18431)
	rclone serve s3 --auth-key "BRSKEY,BRSSECRET" --addr "127.0.0.1:$p" s3root >rclone-s3.log 2>&1 &
	PIDS="$PIDS $!"
	if wait_port "$p"; then
		export BERESTA_S3_ACCESS_KEY=BRSKEY BERESTA_S3_SECRET_KEY=BRSSECRET
		scenario s3 "s3://beresta/notes?endpoint=http://127.0.0.1:$p&region=us-east-1&style=path"
		unset BERESTA_S3_ACCESS_KEY BERESTA_S3_SECRET_KEY
	else
		fail "rclone serve s3 did not start: $(cat rclone-s3.log)"
	fi
	p=$(port 18432)
	rclone serve webdav --user u --pass p --addr "127.0.0.1:$p" webdavroot >rclone-webdav.log 2>&1 &
	PIDS="$PIDS $!"
	if wait_port "$p"; then
		export BERESTA_WEBDAV_USER=u BERESTA_WEBDAV_PASSWORD=p
		scenario webdav "webdav://127.0.0.1:$p/beresta"
		unset BERESTA_WEBDAV_USER BERESTA_WEBDAV_PASSWORD
	else
		fail "rclone serve webdav did not start: $(cat rclone-webdav.log)"
	fi
else
	echo "rclone not found: S3 and WebDAV skipped"
fi

[ $FAILED = 0 ] && echo "all scenarios passed"
exit $FAILED
