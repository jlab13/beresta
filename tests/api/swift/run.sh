#!/bin/sh
# Compile tests/api/swift/main.swift against the module Beresta and run it (ctest:
# test_api_swift, macOS with swiftc only).
#
#   run.sh <swiftc> <include dir> <output binary> <swiftc flags and libraries...>
set -eu
swiftc=$1
inc=$2
out=$3
shift 3
"$swiftc" -I "$inc" -I "$inc/beresta" "$(dirname "$0")/main.swift" -o "$out" "$@"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/brs-swift-XXXXXX")
trap 'rm -rf "$tmp"' EXIT
"$out" "$tmp"
