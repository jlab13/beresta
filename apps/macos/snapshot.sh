#!/bin/sh
# Pictures of the app's windows without screen recording (Beresta/App/BRSSnapshot.h).
#   snapshot.sh start [Debug|Release]  the built app on its own library build/macos/snaplib
#   snapshot.sh shot [command ...]     run the commands (one per argument), print the PNG paths
#   snapshot.sh stop
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
dir="$root/build/macos/snap"
lib="$root/build/macos/snaplib"
cmd=${1:-shot}
[ $# -gt 0 ] && shift

wait_last() {
	for _ in $(seq 1 300); do
		if [ -f "$dir/last" ]; then
			cat "$dir/last"
			return 0
		fi
		sleep 0.1
	done
	echo "no picture" >&2
	return 1
}

case "$cmd" in
start)
	config=${1:-Debug}
	app="$root/build/macos/DerivedData/Build/Products/$config/Beresta.app/Contents/MacOS/Beresta"
	mkdir -p "$dir" "$lib"
	rm -f "$dir"/*.png "$dir/last" "$dir/commands"
	"$app" -BRSLibraryPath "$lib/library.db" -BRSKeyFile "$lib/key" -BRSSnapshot "$dir" \
		-ApplePersistenceIgnoreState YES >"$dir/log" 2>&1 &
	echo $! >"$dir/pid"
	sleep 0.5
	wait_last
	;;
shot)
	: >"$dir/commands.tmp"
	for c in "$@"; do printf '%s\n' "$c" >>"$dir/commands.tmp"; done
	mv "$dir/commands.tmp" "$dir/commands"
	rm -f "$dir/last"
	kill -USR1 "$(cat "$dir/pid")"
	wait_last
	;;
stop)
	[ -f "$dir/pid" ] && kill "$(cat "$dir/pid")" 2>/dev/null || true
	rm -f "$dir/pid"
	;;
*)
	echo "usage: $0 start|shot|stop" >&2
	exit 2
	;;
esac
