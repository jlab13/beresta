#!/bin/sh
# runs a test program on a display of its own: Xvfb picks a free one itself (-displayfd), so
# tests and snapshot sessions started at the same moment never race for a number as with
# xvfb-run -a
set -eu
dir=$(mktemp -d)
trap 'kill "$xvfb" 2> /dev/null || true; wait "$xvfb" 2> /dev/null || true; rm -rf "$dir"' EXIT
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
DISPLAY=:$(tr -d '[:space:]' < "$dir/display") GDK_BACKEND=x11 "$@"
