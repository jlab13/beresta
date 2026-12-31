#!/bin/sh
# runs a test program on a display and a session bus of its own, never on the user's desktop:
# an X display of Xvfb where it is installed, else a headless Wayland compositor (sway on the
# headless backend of wlroots: machines without an X server). BERESTA_HEADLESS=xvfb|sway picks one.
#
# Xvfb picks a free display itself (-displayfd), so tests and snapshot sessions started at the
# same moment never race for a number as with xvfb-run -a; sway gets a runtime directory of its
# own, so its socket is no one else's. dbus-run-session keeps the program off the user's desktop
# services (portals, keyring, previewers); GDK_BACKEND and a bogus display of the other kind keep
# GTK off the user's session (libwayland connects to wayland-0 even with WAYLAND_DISPLAY unset)
set -eu
dir=$(mktemp -d)
session=
server=
cleanup() {
	if [ -n "$session" ]; then
		kill -- "-$session" 2> /dev/null || true
	fi
	if [ -n "$server" ]; then
		kill "$server" 2> /dev/null || true
		wait "$server" 2> /dev/null || true
	fi
	rm -rf "$dir"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

mode=${BERESTA_HEADLESS:-}
if [ -z "$mode" ]; then
	if command -v Xvfb > /dev/null; then
		mode=xvfb
	elif command -v sway > /dev/null; then
		mode=sway
	else
		echo "headless.sh: needs Xvfb or sway" >&2
		exit 1
	fi
fi

# waits until the file $1 is there and not empty (the server $server is starting)
wait_for() {
	i=0
	while [ ! -s "$1" ]; do
		i=$((i + 1))
		if [ $i -gt 100 ] || ! kill -0 "$server" 2> /dev/null; then
			echo "headless.sh: $mode did not start" >&2
			cat "$dir/server.log" >&2
			exit 1
		fi
		sleep 0.05
	done
}

case "$mode" in
xvfb)
	Xvfb -displayfd 3 -screen 0 1400x900x24 -nolisten tcp 3> "$dir/display" > "$dir/server.log" 2>&1 &
	server=$!
	wait_for "$dir/display"
	display="DISPLAY=:$(tr -d '[:space:]' < "$dir/display") WAYLAND_DISPLAY=/nonexistent GDK_BACKEND=x11"
	;;
sway)
	mkdir -m 700 "$dir/rt"
	# a screen as Xvfb's; windows float at the size they ask for, as on a display without a
	# window manager (tiled, each would fill the screen)
	printf '%s\n' 'output HEADLESS-1 resolution 1400x900' 'for_window [shell="xdg_shell"] floating enable' \
		'default_floating_border none' > "$dir/sway.conf"
	env -u WAYLAND_DISPLAY -u DISPLAY -u SWAYSOCK XDG_RUNTIME_DIR="$dir/rt" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
		WLR_RENDERER=pixman sway -c "$dir/sway.conf" > "$dir/server.log" 2>&1 &
	server=$!
	# the socket's lock file comes with the socket
	i=0
	until ls "$dir"/rt/wayland-*.lock > /dev/null 2>&1; do
		i=$((i + 1))
		if [ $i -gt 100 ] || ! kill -0 "$server" 2> /dev/null; then
			echo "headless.sh: sway did not start" >&2
			cat "$dir/server.log" >&2
			exit 1
		fi
		sleep 0.05
	done
	socket=$(basename "$(ls "$dir"/rt/wayland-*.lock | head -n 1)" .lock)
	# drawn in software: the screen has no GPU, and GTK's GPU renderers warn about it
	display="XDG_RUNTIME_DIR=$dir/rt WAYLAND_DISPLAY=$socket DISPLAY= GDK_BACKEND=wayland GSK_RENDERER=cairo"
	;;
*)
	echo "headless.sh: BERESTA_HEADLESS=$mode: xvfb or sway" >&2
	exit 1
	;;
esac

# its own XDG homes: temporary copies, recent files and what the services on the bus store stay
# out of the user's; a process group of its own, ended at exit with the services the bus started
mkdir -p "$dir/cache" "$dir/config" "$dir/data" "$dir/state"
# (a background job of a script is no group leader, so setsid makes the session in place: $! is
# its process group)
# shellcheck disable=SC2086
env $display GDK_DEBUG=no-portals \
	XDG_CACHE_HOME="$dir/cache" XDG_CONFIG_HOME="$dir/config" XDG_DATA_HOME="$dir/data" XDG_STATE_HOME="$dir/state" \
	setsid dbus-run-session -- "$@" < /dev/null &
session=$!
status=0
wait "$session" || status=$?
exit $status
