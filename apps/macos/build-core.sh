#!/bin/sh
# Builds the core (the static libraries of src/) with CMake for the macOS app and merges them,
# with libsodium and zstd, into one libberesta.a that the Xcode target links. Xcode runs it as
# a pre-build script; it can also be run by hand: build-core.sh [Debug|Release]
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
config=${1:-${CONFIGURATION:-Debug}}

# Xcode runs scripts with a minimal PATH: cmake, ninja and pkg-config come from Homebrew
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

case "$config" in
Release) build_type=Release ;;
*) build_type=Debug ;;
esac

build="$root/build/macos/$config"
out="$build/lib"
mkdir -p "$out"

# Xcode exports SDKROOT, CC, LD and friends for its own target: keep them away from CMake
unset SDKROOT CC CXX LD LDPLUSPLUS CPATH LIBRARY_PATH MACOSX_DEPLOYMENT_TARGET

cmake -S "$root" -B "$build/cmake" -G Ninja -DCMAKE_BUILD_TYPE="$build_type" -DBRS_TESTS=OFF -DBRS_TRANSPORT=ON \
	-DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 >/dev/null
cmake --build "$build/cmake" --target brs_api

# every static library of the core, and the static libsodium and zstd (no Homebrew dylibs in the
# app bundle)
libs=$(find "$build/cmake" -name 'libbrs_*.a' | sort)
sodium=$(pkg-config --variable=libdir libsodium)/libsodium.a
zstd=$(pkg-config --variable=libdir libzstd)/libzstd.a
merged="$out/libberesta.a"
stamp="$out/.inputs"
# relink only when an input changed (Xcode runs this on every build)
newest=$(ls -t $libs "$sodium" "$zstd" | head -n 1)
if [ ! -f "$merged" ] || [ "$newest" -nt "$merged" ]; then
	libtool -static -no_warning_for_no_symbols -o "$merged.tmp" $libs "$sodium" "$zstd" 2>/dev/null
	mv "$merged.tmp" "$merged"
	echo "$libs $sodium $zstd" >"$stamp"
fi
