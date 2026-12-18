#!/bin/sh
# The iOS app's sync against real servers on this Mac, all on 127.0.0.1: rclone's S3 and WebDAV
# and the relay Worker under Node (relay-server.mjs over relay/test/mock.mjs). Starts them, runs
# BerestaTests/BRSSyncIntegrationTests on the simulator with where they listen in TEST_RUNNER_
# variables, stops them. A missing rclone or node skips its tests.
#   sync-test.sh [--ipad]        the iPhone simulator ($BRS_IPHONE), or the iPad one ($BRS_IPAD)
set -eu
set -o pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
device=${BRS_IPHONE:-iPhone 18 Pro}
[ "${1:-}" = --ipad ] && device=${BRS_IPAD:-iPad Pro 11-inch (M5)}
derived="$root/build/ios/DerivedData"
export PATH="/opt/homebrew/bin:$PATH"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/brs-ios-sync-XXXXXX")
pids=""
cleanup() {
	for p in $pids; do kill "$p" 2>/dev/null || true; done
	rm -rf "$tmp"
}
trap cleanup EXIT INT TERM

port() { python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])'; }

wait_port() {
	i=0
	while ! nc -z 127.0.0.1 "$1" 2>/dev/null; do
		i=$((i + 1))
		[ $i -lt 100 ] || return 1
		sleep 0.1
	done
}

if command -v rclone >/dev/null 2>&1; then
	# the bucket is a folder of the root
	mkdir -p "$tmp/s3/beresta" "$tmp/dav"
	p=$(port)
	rclone serve s3 --auth-key "BRSKEY,BRSSECRET" --addr "127.0.0.1:$p" "$tmp/s3" >"$tmp/s3.log" 2>&1 &
	pids="$pids $!"
	wait_port "$p" || { cat "$tmp/s3.log" >&2; exit 1; }
	export TEST_RUNNER_BRS_TEST_S3_ENDPOINT="http://127.0.0.1:$p" TEST_RUNNER_BRS_TEST_S3_BUCKET=beresta \
		TEST_RUNNER_BRS_TEST_S3_ACCESS_KEY=BRSKEY TEST_RUNNER_BRS_TEST_S3_SECRET_KEY=BRSSECRET
	echo "S3 at http://127.0.0.1:$p"
	p=$(port)
	rclone serve webdav --user u --pass "p@ss:word" --addr "127.0.0.1:$p" "$tmp/dav" >"$tmp/dav.log" 2>&1 &
	pids="$pids $!"
	wait_port "$p" || { cat "$tmp/dav.log" >&2; exit 1; }
	export TEST_RUNNER_BRS_TEST_WEBDAV_URL="http://127.0.0.1:$p" TEST_RUNNER_BRS_TEST_WEBDAV_USER=u \
		TEST_RUNNER_BRS_TEST_WEBDAV_PASSWORD="p@ss:word"
	echo "WebDAV at http://127.0.0.1:$p"
else
	echo "rclone not found: S3 and WebDAV skipped"
fi

if command -v node >/dev/null 2>&1; then
	node "$here/relay-server.mjs" >"$tmp/relay.log" 2>&1 &
	pids="$pids $!"
	i=0
	until grep -q '^PORT ' "$tmp/relay.log"; do
		i=$((i + 1))
		[ $i -lt 100 ] || { cat "$tmp/relay.log" >&2; exit 1; }
		sleep 0.1
	done
	p=$(awk '/^PORT /{print $2; exit}' "$tmp/relay.log")
	export TEST_RUNNER_BRS_TEST_RELAY_URL="http://127.0.0.1:$p"
	echo "relay at http://127.0.0.1:$p"
else
	echo "node not found: the relay skipped"
fi

# the lines worth reading of xcodebuild's output (none is no failure of its own)
filter() {
	{ grep -E "(error|warning):|Test [Cc]ase .*(passed|failed|skipped)|\*\* (BUILD|TEST)|Executed" |
		grep -v -e "^ld: warning" -e "\[Connection\]" | sort -u; } || true
}

cd "$here"
xcodegen generate --quiet
xcodebuild -project Beresta.xcodeproj -scheme Beresta -configuration Debug -derivedDataPath "$derived" \
	-destination "platform=iOS Simulator,name=$device" -only-testing:BerestaTests/BRSSyncIntegrationTests test 2>&1 | filter
