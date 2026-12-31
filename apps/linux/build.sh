#!/bin/sh
# Builds the GTK app with the core (build.sh [build|test|run|fast]) in the repository's build/ (ASan +
# UBSan, as the core's checks). `test` runs the app's tests (ctest -R app_, each on a display of its own); `run`
# starts it on a test library of its own (build/linux/testlib, its key in a file beside it), never
# the user's library or keyring. `fast` is `run` with an optimized build without the sanitizers
# (build/release): the app as fast as it is, where `run` is several times slower.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
build=${BUILD:-$root/build}
action=${1:-build}

configure() {
	[ -f "$build/build.ninja" ] || cmake -S "$root" -B "$build" -G Ninja -DBRS_SANITIZE=ON
}

case "$action" in
build)
	configure
	cmake --build "$build"
	;;
test)
	configure
	cmake --build "$build"
	ctest --test-dir "$build" -R '^app_' --output-on-failure
	;;
run)
	configure
	cmake --build "$build" --target beresta-gtk
	lib="$root/build/linux/testlib"
	mkdir -p "$lib"
	ASAN_OPTIONS=detect_leaks=0 exec "$build/apps/linux/beresta-gtk" --library "$lib/library.db" --key-file "$lib/library.db.key"
	;;
fast)
	release=${BUILD_RELEASE:-$root/build/release}
	[ -f "$release/build.ninja" ] || cmake -S "$root" -B "$release" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBRS_TESTS=OFF
	cmake --build "$release" --target beresta-gtk
	lib="$root/build/linux/testlib"
	mkdir -p "$lib"
	exec "$release/apps/linux/beresta-gtk" --library "$lib/library.db" --key-file "$lib/library.db.key"
	;;
*)
	echo "usage: build.sh [build|test|run|fast]" >&2
	exit 2
	;;
esac
