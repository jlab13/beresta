#!/usr/bin/env bash
# Builds and tests the tree on Linux (Ubuntu 24.04, arm64) in Apple's `container`, with gcc and
# ASan/UBSan. The build directory lives inside the container: nothing is written to the tree.
#
#   scripts/linux-test.sh                 build with gcc, run ctest
#   CC=clang scripts/linux-test.sh        the same with clang
#   scripts/linux-test.sh -R crdt         arguments go to ctest
#
# The packages come from a cache on this Mac (scripts/linux/fetch-debs.sh, run on first use;
# BRS_DEBS=<dir> puts it elsewhere, BRS_REFETCH=1 updates it), so the containers need no
# network of their own.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEBS=${BRS_DEBS:-$HOME/.cache/beresta/debs-ubuntu24}

if [ -n "${BRS_REFETCH:-}" ] || ! ls "$DEBS"/debs/*.deb >/dev/null 2>&1; then
	"$ROOT/scripts/linux/fetch-debs.sh" "$DEBS"
fi

# ASan wants memory: with the default 1 GiB the heavy tests crawl
container run --rm --cpus "${BRS_CPUS:-8}" --memory "${BRS_MEMORY:-8g}" -v "$ROOT":/src:ro -v "$DEBS/debs":/debs:ro -e CC="${CC:-gcc}" ubuntu:24.04 bash -c "
	set -e
	DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends /debs/*.deb >/tmp/apt.log 2>&1 ||
		{ tail -20 /tmp/apt.log; exit 1; }
	cmake -S /src -B /tmp/build -G Ninja -DBRS_SANITIZE=ON -DBRS_WERROR=ON >/dev/null
	cmake --build /tmp/build -- -k 0
	ctest --test-dir /tmp/build --output-on-failure $(printf '%q ' "$@")
" | { grep -v '^\[[0-9]/6\]' || true; }
