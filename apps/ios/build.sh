#!/bin/sh
# Generates the Xcode project and builds the iOS app for the simulator, tests it or runs it:
# build.sh [build|test|uitest|run|device] [Debug|Release]
#   build    the app and its tests (build-for-testing)
#   test     the unit tests on an iPhone and an iPad simulator
#   uitest   the UI tests (XCUIAutomation) on both
#   run      the app on the iPhone simulator, on a test library of its own (never the real one)
#   device   the app (Release) signed, installed and started on a real iPhone, on its real library;
#            needs DEVELOPMENT_TEAM in Local.xcconfig
# The simulators: $BRS_IPHONE and $BRS_IPAD (names from `xcrun simctl list devices`). The device:
# $BRS_DEVICE (a name or UDID from `xcrun devicectl list devices`), by default the paired iPhone.
set -eu
# a failed build or test fails the script, though its output goes through the filter
set -o pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
action=${1:-build}
config=Debug
[ "$action" = device ] && config=Release
config=${2:-$config}
iphone=${BRS_IPHONE:-iPhone 18 Pro}
ipad=${BRS_IPAD:-iPad Pro 11-inch (M5)}
derived="$root/build/ios/DerivedData"
export PATH="/opt/homebrew/bin:$PATH"

cd "$here"
xcodegen generate --quiet

# the lines worth reading of xcodebuild's output (none is no failure of its own)
filter() {
	{ grep -E "(error|warning):|Test [Cc]ase .*(passed|failed|skipped)|Testing (passed|failed) on|\*\* (BUILD|TEST)|Executed|Testing failed|Failing tests|^\s+-\[" |
		grep -v -e "^ld: warning" -e "\[Connection\]" | sort -u; } || true
}

xcb() {
	xcodebuild -project Beresta.xcodeproj -scheme Beresta -configuration "$config" -derivedDataPath "$derived" "$@"
}

case "$action" in
build)
	xcb -destination "generic/platform=iOS Simulator" build-for-testing 2>&1 | filter
	;;
test | uitest)
	only=BerestaTests
	[ "$action" = uitest ] && only=BerestaUITests
	xcb -destination "platform=iOS Simulator,name=$iphone" -destination "platform=iOS Simulator,name=$ipad" \
		-only-testing:"$only" test 2>&1 | filter
	;;
run)
	xcb -destination "platform=iOS Simulator,name=$iphone" build 2>&1 | filter
	xcrun simctl boot "$iphone" 2>/dev/null || true
	open -a Simulator
	xcrun simctl install "$iphone" "$derived/Build/Products/$config-iphonesimulator/Beresta.app"
	# "~" is the app's home in its container
	xcrun simctl launch --terminate-running-process "$iphone" net.jlab13.beresta \
		-BRSLibraryPath "~/Library/testlib/library.db" -BRSKeyFile "~/Library/testlib/key" >/dev/null
	;;
device)
	if ! grep -q '^ *DEVELOPMENT_TEAM *= *[A-Z0-9]' Local.xcconfig 2>/dev/null; then
		echo "build.sh: put DEVELOPMENT_TEAM = <team id> into apps/ios/Local.xcconfig" >&2
		exit 1
	fi
	list=$(mktemp "${TMPDIR:-/tmp}/beresta-devices.XXXXXX")
	trap 'rm -f "$list"' EXIT
	xcrun devicectl list devices --json-output "$list" >/dev/null
	# the UDID: what both xcodebuild and devicectl take
	udid=$(jq -r --arg want "${BRS_DEVICE:-}" '[.result.devices[]
		| select(.hardwareProperties.reality == "physical" and .connectionProperties.tunnelState != "unavailable")
		| select(if $want == "" then .hardwareProperties.deviceType == "iPhone"
			else .deviceProperties.name == $want or .hardwareProperties.udid == $want end)
		| .hardwareProperties.udid][0] // empty' "$list")
	if [ -z "$udid" ]; then
		echo "build.sh: no ${BRS_DEVICE:-iPhone} found: connect it by cable, unlock it and trust this Mac" >&2
		exit 1
	fi
	# the first build registers the device and the app id with the team and makes the profile
	xcb -destination "platform=iOS,id=$udid" -allowProvisioningUpdates -allowProvisioningDeviceRegistration build 2>&1 | filter
	# over an installed copy: its library and settings stay
	xcrun devicectl device install app --device "$udid" "$derived/Build/Products/$config-iphoneos/Beresta.app"
	if ! xcrun devicectl device process launch --terminate-existing --device "$udid" net.jlab13.beresta; then
		echo "build.sh: installed, not started: unlock the device; the first time, trust the developer in" >&2
		echo "Settings > General > VPN & Device Management, then open Beresta" >&2
		exit 1
	fi
	;;
*)
	echo "usage: build.sh [build|test|uitest|run|device] [Debug|Release]" >&2
	exit 2
	;;
esac
