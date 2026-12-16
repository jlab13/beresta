#!/bin/sh
# Generates the Xcode project and builds the app (or runs its tests): build.sh [build|test|run]
# [Debug|Release]. The app lands in build/macos/DerivedData/Build/Products/<config>/Beresta.app.
# `run` starts it on a test library of its own (build/macos/testlib), never the real one.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
action=${1:-build}
config=${2:-Debug}
export PATH="/opt/homebrew/bin:$PATH"

cd "$here"
xcodegen generate --quiet
case "$action" in
build | test)
	xcodebuild -project Beresta.xcodeproj -scheme Beresta -configuration "$config" -derivedDataPath "$root/build/macos/DerivedData" \
		"$action" 2>&1 | grep -E "(error|warning):|Test Case .*(passed|failed)|\*\* (BUILD|TEST)|Executed|Testing failed" | grep -v -e "^ld: warning" -e "\[Connection\]" | sort -u
	;;
run)
	"$here/build.sh" build "$config"
	lib="$root/build/macos/testlib"
	mkdir -p "$lib"
	open -n "$root/build/macos/DerivedData/Build/Products/$config/Beresta.app" --args -BRSLibraryPath "$lib/library.db" -BRSKeyFile "$lib/key"
	;;
*)
	echo "usage: build.sh [build|test|run] [Debug|Release]" >&2
	exit 2
	;;
esac
