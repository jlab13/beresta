#!/bin/sh
# Generates the Xcode project and builds the iOS app for the simulator, tests it or runs it:
# build.sh [build|test|uitest|run] [Debug|Release]
#   build    the app and its tests (build-for-testing)
#   test     the unit tests on an iPhone and an iPad simulator
#   uitest   the UI tests (XCUIAutomation) on both
#   run      the app on the iPhone simulator, on a test library of its own (never the real one)
# The simulators: $BRS_IPHONE and $BRS_IPAD (names from `xcrun simctl list devices`).
set -eu
# a failed build or test fails the script, though its output goes through the filter
set -o pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
action=${1:-build}
config=${2:-Debug}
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
*)
	echo "usage: build.sh [build|test|uitest|run] [Debug|Release]" >&2
	exit 2
	;;
esac
