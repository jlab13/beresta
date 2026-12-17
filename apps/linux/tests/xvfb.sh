#!/bin/sh
# runs a test program on a display and a session bus of its own: Xvfb picks a free display
# itself (-displayfd), so tests and snapshot sessions started at the same moment never race for a
# number as with xvfb-run -a; dbus-run-session keeps it off the user's desktop services (portals,
# keyring, previewers); GDK_BACKEND=x11 and a bogus WAYLAND_DISPLAY keep GTK off the user's
# Wayland session (libwayland connects to wayland-0 even with WAYLAND_DISPLAY unset)
set -eu
dir=$(mktemp -d)
session=
xvfb=
cleanup() {
	if [ -n "$session" ]; then
		kill -- "-$session" 2> /dev/null || true
	fi
	if [ -n "$xvfb" ]; then
		kill "$xvfb" 2> /dev/null || true
		wait "$xvfb" 2> /dev/null || true
	fi
	rm -rf "$dir"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
Xvfb -displayfd 3 -screen 0 1400x900x24 -nolisten tcp 3> "$dir/display" > "$dir/xvfb.log" 2>&1 &
xvfb=$!
i=0
while [ ! -s "$dir/display" ]; do
	i=$((i + 1))
	if [ $i -gt 100 ] || ! kill -0 "$xvfb" 2> /dev/null; then
		echo "xvfb.sh: Xvfb did not start" >&2
		cat "$dir/xvfb.log" >&2
		exit 1
	fi
	sleep 0.05
done
# its own XDG homes: temporary copies, recent files and what the services on the bus store stay
# out of the user's; a process group of its own, ended at exit with the services the bus started
mkdir -p "$dir/cache" "$dir/config" "$dir/data" "$dir/state"
# (a background job of a script is no group leader, so setsid makes the session in place: $! is
# its process group)
DISPLAY=:$(tr -d '[:space:]' < "$dir/display") WAYLAND_DISPLAY=/nonexistent GDK_BACKEND=x11 GDK_DEBUG=no-portals \
	XDG_CACHE_HOME="$dir/cache" XDG_CONFIG_HOME="$dir/config" XDG_DATA_HOME="$dir/data" XDG_STATE_HOME="$dir/state" \
	setsid dbus-run-session -- "$@" < /dev/null &
session=$!
status=0
wait "$session" || status=$?
exit $status
