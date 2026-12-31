#!/bin/sh
# See the GTK app without a screen (docs/ui.md §10): a virtual display with the app on a library
# of its own, keys and clicks sent to it, pictures of its window (the whole screen cropped to the
# window, so popovers and dialogs are in them). The display is one of two:
#
#   an X display (Xvfb) with a small window manager (openbox, for the focus), xdotool for the
#   keys and clicks, ImageMagick's import for the pictures; or, where there is no X server,
#   a headless Wayland compositor (sway), tests/wlinput.c for the keys and clicks (built here with
#   cc: virtual devices, as the compositor has none), grim for the pictures.
#
# The first one that is installed is taken; BERESTA_HEADLESS=xvfb|sway picks one.
#
#   snapshot.sh start [--dark] [--size WxH] [--lang uk|en] [--seed | --fresh]
#                                 start the app (on build/linux/snaplib; --seed makes notes first,
#                                 --fresh empties it: the first run)
#   snapshot.sh shot <cmd>...     run the commands in order; each "shot" prints a PNG path
#   snapshot.sh stop
#
# Commands of shot, one per argument:
#   key <keys>          keys with their modifiers: "key ctrl+n", "key Return", "key shift+Tab"
#   type <text>         type text (Unicode too)
#   click <x> <y>       a click at window coordinates; also rclick, dclick
#   move <x> <y>        move the pointer
#   drag <x1> <y1> <x2> <y2>   press at the first point, move in steps, release at the second
#   wait <seconds>      let the app settle (default between commands: 0.3)
#   shot [name]         the window as build/linux/snap/<name>.png (default shot-N)
#   crop <x> <y> <w> <h> [name]   a part of the window
#   screen [name]       the whole screen (windows of their own: dialogs, note windows)
#   log                 print what the app wrote to stderr since the start
#
# The app's own environment: BUILD (default build), the binary $BUILD/apps/linux/beresta-gtk.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
build=${BUILD:-$root/build}
state=$root/build/linux/snap
lib=$root/build/linux/snaplib
mkdir -p "$state"

die() {
	echo "snapshot.sh: $*" >&2
	exit 1
}

need() { command -v "$1" > /dev/null || die "needs $1 ($2)"; }

has() { command -v "$1" > /dev/null; }

# xvfb or sway: as it was started, or (to start) the one asked for, or the first whose tools are here
mode() {
	if [ -f "$state/mode" ]; then
		cat "$state/mode"
	elif [ -n "${BERESTA_HEADLESS:-}" ]; then
		echo "$BERESTA_HEADLESS"
	elif has Xvfb && has openbox && has xdotool && has import; then
		echo xvfb
	elif has sway; then
		echo sway
	else
		echo xvfb
	fi
}

# the commands of the session's display: X's DISPLAY, or sway's runtime directory and sockets
on_display() {
	if [ "$(mode)" = sway ]; then
		XDG_RUNTIME_DIR="$state/rt" WAYLAND_DISPLAY="$(cat "$state/display")" SWAYSOCK="$(cat "$state/swaysock")" "$@"
	else
		DISPLAY="$(cat "$state/display")" "$@"
	fi
}

# the app's biggest window: "x y width height" on the screen
geometry() {
	pid=$(cat "$state/app.pid")
	if [ "$(mode)" = sway ]; then
		# the windows of the app in sway's tree (a window's process is the app's: it runs under
		# dbus-run-session, which the pid file names by exec)
		out=$(on_display swaymsg -t get_tree | python3 -c '
import json, sys
pid = int(sys.argv[1])
best = None
def walk(n):
    global best
    r = n.get("rect", {})
    if n.get("pid") == pid and r.get("width", 0) * r.get("height", 0) > (best[2] * best[3] if best else 0):
        best = (r["x"], r["y"], r["width"], r["height"])
    for c in n.get("nodes", []) + n.get("floating_nodes", []):
        walk(c)
walk(json.load(sys.stdin))
if best:
    print(*best)
' "$pid")
		[ -n "$out" ] || die "the app has no window (see: snapshot.sh shot log)"
		echo "$out"
		return
	fi
	best=""
	bestsize=0
	for w in $(on_display xdotool search --onlyvisible --pid "$pid" 2> /dev/null); do
		eval "$(on_display xdotool getwindowgeometry --shell "$w")"
		size=$((WIDTH * HEIGHT))
		if [ "$size" -gt "$bestsize" ]; then
			best="$X $Y $WIDTH $HEIGHT"
			bestsize=$size
		fi
	done
	[ -n "$best" ] || die "the app has no window (see: snapshot.sh shot log)"
	echo "$best"
}

# keys and the pointer on sway: tests/wlinput.c, whose commands these are
wlinput() { on_display "$state/wlinput" "$(cat "$state/size")" "$@"; }

start_xvfb() {
	need Xvfb xvfb
	need openbox openbox
	need xdotool xdotool
	need import imagemagick
	# Xvfb picks a free display itself (several worktrees may take shots at once)
	rm -f "$state/display.n"
	Xvfb -displayfd 3 -screen 0 "${size}x24" -nolisten tcp 3> "$state/display.n" > "$state/server.log" 2>&1 &
	echo $! > "$state/server.pid"
	i=0
	while [ ! -s "$state/display.n" ] && [ $i -lt 50 ]; do
		sleep 0.1
		i=$((i + 1))
	done
	[ -s "$state/display.n" ] || die "Xvfb did not start (see $state/server.log)"
	n=$(tr -d '[:space:]' < "$state/display.n")
	echo ":$n" > "$state/display"
	DISPLAY=":$n" openbox > "$state/openbox.log" 2>&1 &
	echo $! > "$state/openbox.pid"
	sleep 0.5
	display_env="DISPLAY=:$n WAYLAND_DISPLAY=/nonexistent GDK_BACKEND=x11"
	where=":$n"
}

start_sway() {
	need sway sway
	need grim grim
	need python3 python
	need cc "a C compiler"
	pkg-config --exists wayland-client xkbcommon || die "needs the headers of wayland-client and xkbcommon (wayland, libxkbcommon)"
	if [ ! -x "$state/wlinput" ] || [ "$here/tests/wlinput.c" -nt "$state/wlinput" ]; then
		# shellcheck disable=SC2046
		cc -O1 -o "$state/wlinput" "$here/tests/wlinput.c" $(pkg-config --cflags --libs wayland-client xkbcommon) ||
			die "tests/wlinput.c did not build"
	fi
	# a runtime directory of its own: its sockets are no one else's. Windows float at the size
	# they ask for, as under openbox (tiled, the app would fill the screen)
	rm -rf "$state/rt"
	mkdir -m 700 "$state/rt"
	printf '%s\n' "output HEADLESS-1 resolution $size" 'for_window [shell="xdg_shell"] floating enable' \
		'default_floating_border none' > "$state/sway.conf"
	env -u WAYLAND_DISPLAY -u DISPLAY -u SWAYSOCK XDG_RUNTIME_DIR="$state/rt" WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
		WLR_RENDERER=pixman sway -c "$state/sway.conf" > "$state/server.log" 2>&1 &
	echo $! > "$state/server.pid"
	i=0
	until ls "$state"/rt/wayland-*.lock > /dev/null 2>&1 && ls "$state"/rt/sway-ipc.*.sock > /dev/null 2>&1; do
		i=$((i + 1))
		[ $i -lt 100 ] || die "sway did not start (see $state/server.log)"
		sleep 0.05
	done
	socket=$(basename "$(ls "$state"/rt/wayland-*.lock | head -n 1)" .lock)
	echo "$socket" > "$state/display"
	ls "$state"/rt/sway-ipc.*.sock | head -n 1 > "$state/swaysock"
	# drawn in software: the screen has no GPU, and GTK's GPU renderers warn about it
	display_env="XDG_RUNTIME_DIR=$state/rt WAYLAND_DISPLAY=$socket DISPLAY= GDK_BACKEND=wayland GSK_RENDERER=cairo"
	where="sway ($socket in $state/rt)"
}

start() {
	need dbus-run-session dbus-daemon
	need setsid util-linux
	[ ! -f "$state/app.pid" ] || die "already running (snapshot.sh stop)"
	dark=0
	size=1400x900
	lang=uk
	seed=0
	while [ $# -gt 0 ]; do
		case "$1" in
		--dark) dark=1 ;;
		--size)
			size=$2
			shift
			;;
		--lang)
			lang=$2
			shift
			;;
		--seed) seed=1 ;;
		--fresh) seed=fresh ;;
		*) die "unknown option $1" ;;
		esac
		shift
	done
	[ -x "$build/apps/linux/beresta-gtk" ] || die "no $build/apps/linux/beresta-gtk: cmake --build $build"

	rm -f "$state/mode"
	m=$(mode)
	case "$m" in
	xvfb) start_xvfb ;;
	sway) start_sway ;;
	*) die "BERESTA_HEADLESS=$m: xvfb or sway" ;;
	esac
	echo "$m" > "$state/mode"
	echo "$size" > "$state/size"

	[ "$seed" = fresh ] && rm -rf "$lib"
	if [ "$seed" = 1 ]; then
		rm -rf "$lib"
		mkdir -p "$lib"
		"$here/seed.sh" "$lib/library.db" > /dev/null
	fi
	mkdir -p "$lib"
	case "$lang" in
	uk) locale=uk_UA.UTF-8 ;;
	*) locale=C.UTF-8 ;;
	esac
	scheme=prefer-light
	[ "$dark" = 1 ] && scheme=prefer-dark
	# a session bus of its own (dbus-run-session): file choosers, launchers and previews never
	# reach the user's desktop through its portals or services; the app's own windows on this
	# display (no portals). Its own XDG homes: temporary copies, recent files and what the
	# services on that bus store stay out of the user's. A process group of its own (setsid):
	# stop ends the bus and the services it started too. The shell writes the app's pid (exec
	# keeps it) for the window's lookup and stop
	rm -f "$state/app.pid"
	rm -rf "$state/home"
	mkdir -p "$state/home/cache" "$state/home/config" "$state/home/data" "$state/home/state"
	# shellcheck disable=SC2086
	env $display_env GDK_DEBUG=no-portals GTK_A11Y=none NO_AT_BRIDGE=1 GSETTINGS_BACKEND=memory ADW_DEBUG_COLOR_SCHEME=$scheme \
		XDG_CACHE_HOME="$state/home/cache" XDG_CONFIG_HOME="$state/home/config" XDG_DATA_HOME="$state/home/data" XDG_STATE_HOME="$state/home/state" \
		LANGUAGE="$lang" LC_ALL="$locale" ASAN_OPTIONS=detect_leaks=0 \
		setsid dbus-run-session -- sh -c 'echo $$ > "$1"; shift; exec "$@"' sh "$state/app.pid" \
		"$build/apps/linux/beresta-gtk" --library "$lib/library.db" --key-file "$lib/library.db.key" > "$state/app.log" 2>&1 &
	echo $! > "$state/session.pid"
	i=0
	while [ ! -s "$state/app.pid" ] && [ $i -lt 50 ]; do
		sleep 0.1
		i=$((i + 1))
	done
	[ -s "$state/app.pid" ] || die "the app did not start (see $state/app.log)"
	i=0
	while [ $i -lt 50 ]; do
		if (geometry) > /dev/null 2>&1; then
			break
		fi
		sleep 0.2
		i=$((i + 1))
	done
	sleep 0.8
	echo "started on $where (library $lib)"
}

stop() {
	# the app first (dbus-run-session then ends its bus), then the session's whole process group:
	# the services the bus started outlive it otherwise
	if [ -f "$state/app.pid" ]; then
		kill "$(cat "$state/app.pid")" 2> /dev/null || true
		rm -f "$state/app.pid"
	fi
	if [ -f "$state/session.pid" ]; then
		pg=$(cat "$state/session.pid")
		i=0
		while kill -0 "$pg" 2> /dev/null && [ $i -lt 20 ]; do
			sleep 0.1
			i=$((i + 1))
		done
		kill -- "-$pg" 2> /dev/null || true
		rm -f "$state/session.pid"
	fi
	for p in openbox server; do
		if [ -f "$state/$p.pid" ]; then
			kill "$(cat "$state/$p.pid")" 2> /dev/null || true
			rm -f "$state/$p.pid"
		fi
	done
	rm -f "$state/mode"
	echo stopped
}

# the screen, or the part of it "x,y" "w" "h", as the PNG $1
picture() {
	if [ "$(mode)" = sway ]; then
		if [ $# -gt 1 ]; then
			on_display grim -g "$2 ${3}x$4" "$1"
		else
			on_display grim "$1"
		fi
	elif [ $# -gt 1 ]; then
		on_display import -window root -crop "${3}x${4}+${2%,*}+${2#*,}" +repage "$1"
	else
		on_display import -window root "$1"
	fi
}

shot() {
	[ -f "$state/app.pid" ] || die "not started (snapshot.sh start)"
	m=$(mode)
	count=$(ls "$state"/shot-*.png 2> /dev/null | wc -l)
	for cmd in "$@"; do
		verb=${cmd%% *}
		args=${cmd#"$verb"}
		args=${args# }
		case "$verb" in
		key)
			if [ "$m" = sway ]; then
				# shellcheck disable=SC2086
				for k in $args; do
					wlinput "key $k"
				done
			else
				# shellcheck disable=SC2086
				on_display xdotool key --clearmodifiers $args
			fi
			;;
		type)
			if [ "$m" = sway ]; then
				wlinput "type $args"
			else
				on_display xdotool type --delay 15 -- "$args"
			fi
			;;
		click | rclick | dclick | move)
			# shellcheck disable=SC2086
			set -- $args
			# shellcheck disable=SC2046
			set -- "$@" $(geometry)
			x=$(($3 + $1))
			y=$(($4 + $2))
			if [ "$m" = sway ]; then
				case "$verb" in
				click) wlinput "move $x $y" down up ;;
				rclick) wlinput "move $x $y" "down 3" "up 3" ;;
				dclick) wlinput "move $x $y" down up "sleep 80" down up ;;
				move) wlinput "move $x $y" ;;
				esac
			else
				on_display xdotool mousemove "$x" "$y"
				case "$verb" in
				click) on_display xdotool click 1 ;;
				rclick) on_display xdotool click 3 ;;
				dclick) on_display xdotool click --repeat 2 --delay 80 1 ;;
				esac
			fi
			;;
		drag)
			# shellcheck disable=SC2086
			set -- $args
			x1=$1 y1=$2 x2=$3 y2=$4
			# shellcheck disable=SC2046
			set -- $(geometry)
			if [ "$m" = sway ]; then
				# one connection for the whole drag: the button held is that pointer's
				gx=$1 gy=$2
				set -- "move $((gx + x1)) $((gy + y1))" down "sleep 200"
				for step in 1 2 3 4 5 6 7 8; do
					set -- "$@" "move $((gx + x1 + (x2 - x1) * step / 8)) $((gy + y1 + (y2 - y1) * step / 8))" "sleep 80"
				done
				wlinput "$@" "sleep 300" up
			else
				on_display xdotool mousemove $(($1 + x1)) $(($2 + y1)) mousedown 1
				sleep 0.2
				for step in 1 2 3 4 5 6 7 8; do
					on_display xdotool mousemove $(($1 + x1 + (x2 - x1) * step / 8)) $(($2 + y1 + (y2 - y1) * step / 8))
					sleep 0.08
				done
				sleep 0.3
				on_display xdotool mouseup 1
			fi
			;;
		wait) sleep "$args" ;;
		shot | crop | screen)
			sleep 0.3
			if [ "$verb" = crop ]; then
				# shellcheck disable=SC2086
				set -- $args
				name=${5:-}
				cx=$1
				cy=$2
				cw=$3
				ch=$4
			else
				name=$args
			fi
			if [ -z "$name" ]; then
				count=$((count + 1))
				name=shot-$count
			fi
			out="$state/$name.png"
			if [ "$verb" = screen ]; then
				picture "$out"
			else
				# shellcheck disable=SC2046
				set -- $(geometry)
				if [ "$verb" = crop ]; then
					picture "$out" "$(($1 + cx)),$(($2 + cy))" "$cw" "$ch"
				else
					picture "$out" "$1,$2" "$3" "$4"
				fi
			fi
			echo "$out"
			;;
		log) cat "$state/app.log" ;;
		*) die "unknown command: $cmd" ;;
		esac
		[ "$verb" = wait ] || sleep 0.3
	done
}

case "${1:-}" in
start)
	shift
	start "$@"
	;;
stop) stop ;;
shot)
	shift
	shot "$@"
	;;
*)
	echo "usage: snapshot.sh start [--dark] [--size WxH] [--lang uk|en] [--seed] | shot <cmd>... | stop" >&2
	exit 2
	;;
esac
