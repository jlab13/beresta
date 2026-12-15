#!/usr/bin/env bash
# Builds and tests the tree on Linux (Ubuntu 24.04, arm64) in Apple's `container`, with gcc and
# ASan/UBSan. The build directory lives inside the container: nothing is written to the tree.
#
#   scripts/linux-test.sh                 build with gcc, run ctest
#   CC=clang scripts/linux-test.sh        the same with clang
#   scripts/linux-test.sh -R crdt         arguments go to ctest
#   BRS_HOST_PROXY=1 scripts/linux-test.sh
#                                         build the image through a proxy on this Mac
#                                         (scripts/linux/proxy.py), for when the containers
#                                         reach the host but not the internet
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=beresta-build:ubuntu24

if ! container image inspect "$IMAGE" >/dev/null 2>&1; then
	echo "linux-test.sh: building $IMAGE" >&2
	args=()
	if [ -n "${BRS_HOST_PROXY:-}" ]; then
		# the gateway of the container network is this Mac
		gw=$(container network inspect default | sed -n 's/.*"ipv4Gateway" : "\(.*\)".*/\1/p')
		subnet=$(container network inspect default | sed -n 's/.*"ipv4Subnet" : "\(.*\)".*/\1/p')
		python3 -I "$ROOT/scripts/linux/proxy.py" 3128 "$subnet" &
		proxy=$!
		trap 'kill $proxy 2>/dev/null' EXIT
		args=(--build-arg "http_proxy=http://$gw:3128")
	fi
	container build -t "$IMAGE" ${args[@]+"${args[@]}"} -f "$ROOT/scripts/linux/Dockerfile" "$ROOT/scripts/linux"
fi

container run --rm -v "$ROOT":/src:ro -e CC="${CC:-gcc}" "$IMAGE" bash -c "
	set -e
	cmake -S /src -B /tmp/build -G Ninja -DBRS_SANITIZE=ON -DBRS_WERROR=ON >/dev/null
	cmake --build /tmp/build
	ctest --test-dir /tmp/build --output-on-failure $(printf '%q ' "$@")
"
