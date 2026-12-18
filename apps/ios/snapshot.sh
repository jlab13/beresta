#!/bin/sh
# Drives the iOS app on a simulator through XCUIAutomation and keeps what it saw:
#   snapshot.sh [--ipad | --device <name>] [--build] <step>...
# The steps are those of BerestaUITests/BRSSnapshotUITests.m ("launch seed", "tap newNote",
# "type Hello", "shot list", "dump", "audit", ...), run by its one test; the screenshots (PNG)
# and texts it attached are exported from the result and their paths printed, in order.
# The app is built for testing first if it never was (--build: always).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
device=${BRS_IPHONE:-iPhone 18 Pro}
build=0
while [ $# -gt 0 ]; do
	case "$1" in
	--ipad) device=${BRS_IPAD:-iPad Pro 11-inch (M5)} ;;
	--device)
		device=$2
		shift
		;;
	--build) build=1 ;;
	*) break ;;
	esac
	shift
done
[ $# -gt 0 ] || {
	echo "usage: snapshot.sh [--ipad | --device <name>] [--build] <step>..." >&2
	exit 2
}

derived="$root/build/ios/DerivedData"
if [ "$build" = 1 ] || ! ls "$derived"/Build/Products/*.xctestrun >/dev/null 2>&1; then
	"$here/build.sh" build
fi

out="$root/build/ios/snapshots/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$out"
steps=$(printf '%s\n' "$@")
TEST_RUNNER_BRS_STEPS="$steps" xcodebuild test-without-building -project "$here/Beresta.xcodeproj" -scheme Beresta \
	-derivedDataPath "$derived" -destination "platform=iOS Simulator,name=$device" \
	-only-testing:BerestaUITests/BRSSnapshotUITests/testSteps -resultBundlePath "$out/run.xcresult" >"$out/xcodebuild.log" 2>&1 || {
	grep -E "error|failed|Failure" "$out/xcodebuild.log" | head -20 >&2
	xcrun xcresulttool get test-results tests --path "$out/run.xcresult" 2>/dev/null |
		python3 -c 'import json,sys
def walk(n):
	if n.get("nodeType") == "Failure Message": print(n.get("name"))
	for c in n.get("children", []): walk(c)
for t in json.load(sys.stdin).get("testNodes", []): walk(t)' >&2 || true
}

# the attachments under the names the test gave them, in the order it made them
xcrun xcresulttool export attachments --path "$out/run.xcresult" --output-path "$out/raw" >/dev/null 2>&1 || true
[ -f "$out/raw/manifest.json" ] || exit 1
python3 - "$out" <<'PY'
import json, os, sys
out = sys.argv[1]
found = []
for test in json.load(open(os.path.join(out, "raw", "manifest.json"))):
	for a in test.get("attachments", []):
		src = os.path.join(out, "raw", a["exportedFileName"])
		name = a.get("suggestedHumanReadableName") or a["exportedFileName"]
		# "01-list_0_<uuid>.png": keep the test's own name and the extension
		base, ext = os.path.splitext(a["exportedFileName"])
		label = name.split("_")[0] if name else base
		dst = os.path.join(out, label + ext)
		os.replace(src, dst)
		found.append(dst)
for f in sorted(found):
	print(f)
PY
