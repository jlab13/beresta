#!/bin/sh
# Times what the user waits for in the GTK app (its start, a change of folder, opening a note, a
# key typed, a search): tests/bench.c in an optimized build without the sanitizers (build/release,
# as build.sh fast), on a display of its own (tests/headless.sh), never on the user's library.
#
#   bench.sh                                  on a library made for it: the same each time, for
#                                             comparing one state of the code with another
#   bench.sh --library <db> [--key-file <key>] [--search <word>]
#                                             on a copy of a library (its key: <db>.key unless
#                                             given), e.g. build/linux/testlib/library.db
#
# The display draws in software: the drawing is slower than on a GPU. Compare runs with each
# other (before and after a change), not with a stopwatch.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
build=${BUILD_RELEASE:-$root/build/release}

library=
key=
search=
while [ $# -gt 0 ]; do
	case "$1" in
	--library)
		library=$2
		shift
		;;
	--key-file)
		key=$2
		shift
		;;
	--search)
		search=$2
		shift
		;;
	*)
		echo "usage: bench.sh [--library <db> [--key-file <key>]] [--search <word>]" >&2
		exit 2
		;;
	esac
	shift
done

[ -f "$build/build.ninja" ] || cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBRS_TESTS=OFF > /dev/null
cmake --build "$build" --target beresta-bench > /dev/null

copy=
trap '[ -z "$copy" ] || rm -rf "$copy"' EXIT
set --
if [ -n "$library" ]; then
	[ -n "$key" ] || key=$library.key
	[ -f "$library" ] && [ -f "$key" ] || {
		echo "bench.sh: no $library or its key $key" >&2
		exit 1
	}
	# typing changes the library: a copy (the blobs share their blocks where the file system can)
	copy=$(mktemp -d)
	for f in "$library" "$library-wal" "$library-shm" "$library.blobs"; do
		[ ! -e "$f" ] || cp -r --reflink=auto "$f" "$copy/"
	done
	cp "$key" "$copy/key"
	set -- --library "$copy/$(basename "$library")" --key-file "$copy/key"
fi
[ -z "$search" ] || set -- "$@" --search "$search"

GSETTINGS_BACKEND=memory GSETTINGS_SCHEMA_DIR="$build/apps/linux/data" GTK_A11Y=none NO_AT_BRIDGE=1 LANGUAGE=en LC_ALL=C.UTF-8 \
	"$here/tests/headless.sh" "$build/apps/linux/beresta-bench" "$@" 2> /dev/null
