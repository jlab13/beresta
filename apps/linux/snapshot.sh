#!/bin/sh
# See the GTK app without a screen (docs/ui.md §10): a virtual X display (Xvfb) with a small
# window manager (openbox, for the focus), the app on a library of its own, keys and clicks from
# xdotool, pictures from ImageMagick's import (the whole screen cropped to the window, so popovers
# and dialogs are in them).
#
#   snapshot.sh start [--dark] [--size WxH] [--lang uk|en] [--seed | --fresh]
#                                 start the app (on build/linux/snaplib; --seed makes notes first,
#                                 --fresh empties it: the first run)
#   snapshot.sh shot <cmd>...     run the commands in order; each "shot" prints a PNG path
#   snapshot.sh stop
#
# Commands of shot, one per argument:
#   key <keys>          xdotool keys: "key ctrl+n", "key Return", "key shift+Tab"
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

need() { command -v "$1" > /dev/null || die "needs $1 (apt install $2)"; }

window_id() {
	# the biggest window of the app's process: the main window
	pid=$(cat "$state/app.pid")
	best=""
	bestsize=0
	for w in $(DISPLAY=$(cat "$state/display") xdotool search --onlyvisible --pid "$pid" 2> /dev/null); do
		eval "$(DISPLAY=$(cat "$state/display") xdotool getwindowgeometry --shell "$w")"
		size=$((WIDTH * HEIGHT))
		if [ "$size" -gt "$bestsize" ]; then
			best=$w
			bestsize=$size
		fi
	done
	[ -n "$best" ] || die "the app has no window (see: snapshot.sh shot log)"
	echo "$best"
}

geometry() {
	eval "$(DISPLAY=$(cat "$state/display") xdotool getwindowgeometry --shell "$(window_id)")"
	echo "$X $Y $WIDTH $HEIGHT"
}

start() {
	need Xvfb xvfb
	need openbox openbox
	need xdotool xdotool
	need import imagemagick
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

	# Xvfb picks a free display itself (several worktrees may take shots at once)
	rm -f "$state/display.n"
	Xvfb -displayfd 3 -screen 0 "${size}x24" -nolisten tcp 3> "$state/display.n" > "$state/xvfb.log" 2>&1 &
	echo $! > "$state/xvfb.pid"
	i=0
	while [ ! -s "$state/display.n" ] && [ $i -lt 50 ]; do
		sleep 0.1
		i=$((i + 1))
	done
	[ -s "$state/display.n" ] || die "Xvfb did not start (see $state/xvfb.log)"
	n=$(tr -d '[:space:]' < "$state/display.n")
	echo ":$n" > "$state/display"
	DISPLAY=":$n" openbox > "$state/openbox.log" 2>&1 &
	echo $! > "$state/openbox.pid"
	sleep 0.5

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
	# keeps it) for xdotool and stop
	rm -f "$state/app.pid"
	rm -rf "$state/home"
	mkdir -p "$state/home/cache" "$state/home/config" "$state/home/data" "$state/home/state"
	DISPLAY=":$n" WAYLAND_DISPLAY=/nonexistent GDK_BACKEND=x11 GDK_DEBUG=no-portals GTK_A11Y=none NO_AT_BRIDGE=1 GSETTINGS_BACKEND=memory ADW_DEBUG_COLOR_SCHEME=$scheme \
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
		if DISPLAY=":$n" xdotool search --onlyvisible --pid "$(cat "$state/app.pid")" > /dev/null 2>&1; then
			break
		fi
		sleep 0.2
		i=$((i + 1))
	done
	sleep 0.8
	echo "started on :$n (library $lib)"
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
	for p in openbox xvfb; do
		if [ -f "$state/$p.pid" ]; then
			kill "$(cat "$state/$p.pid")" 2> /dev/null || true
			rm -f "$state/$p.pid"
		fi
	done
	echo stopped
}

shot() {
	[ -f "$state/app.pid" ] || die "not started (snapshot.sh start)"
	export DISPLAY="$(cat "$state/display")"
	count=$(ls "$state"/shot-*.png 2> /dev/null | wc -l)
	for cmd in "$@"; do
		verb=${cmd%% *}
		args=${cmd#"$verb"}
		args=${args# }
		case "$verb" in
		key) xdotool key --clearmodifiers $args ;;
		type) xdotool type --delay 15 -- "$args" ;;
		click | rclick | dclick | move)
			set -- $args
			set -- "$@" $(geometry)
			x=$(($3 + $1))
			y=$(($4 + $2))
			xdotool mousemove "$x" "$y"
			case "$verb" in
			click) xdotool click 1 ;;
			rclick) xdotool click 3 ;;
			dclick) xdotool click --repeat 2 --delay 80 1 ;;
			esac
			;;
		drag)
			set -- $args
			x1=$1 y1=$2 x2=$3 y2=$4
			set -- $(geometry)
			xdotool mousemove $(($1 + x1)) $(($2 + y1)) mousedown 1
			sleep 0.2
			for step in 1 2 3 4 5 6 7 8; do
				xdotool mousemove $(($1 + x1 + (x2 - x1) * step / 8)) $(($2 + y1 + (y2 - y1) * step / 8))
				sleep 0.08
			done
			sleep 0.3
			xdotool mouseup 1
			;;
		wait) sleep "$args" ;;
		shot | crop | screen)
			sleep 0.3
			if [ "$verb" = crop ]; then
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
				import -window root "$out"
			else
				set -- $(geometry)
				if [ "$verb" = crop ]; then
					import -window root -crop "${cw}x${ch}+$(($1 + cx))+$(($2 + cy))" +repage "$out"
				else
					import -window root -crop "${3}x${4}+$1+$2" +repage "$out"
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
