#!/bin/sh
# Builds the core (the static libraries of src/) with CMake for the iOS app and merges them, with
# libsodium and zstd of build-deps.sh, into one libberesta.a per SDK that the Xcode target links.
# Xcode runs it as a pre-build script for the SDK it builds (PLATFORM_NAME); by hand:
# build-core.sh [Debug|Release] [iphonesimulator|iphoneos]
# There is no libcurl on iOS: the network storages go through URLSession in the app (docs/api.md §9).
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
config=${1:-${CONFIGURATION:-Debug}}
sdk=${2:-${PLATFORM_NAME:-iphonesimulator}}

# Xcode runs scripts with a minimal PATH: cmake and ninja come from Homebrew
export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"

case "$config" in
Release) build_type=Release ;;
*) build_type=Debug ;;
esac

deps=$("$here/build-deps.sh" "$sdk")
build="$root/build/ios/$config-$sdk"
out="$build/lib"
mkdir -p "$out"

# Xcode exports SDKROOT, CC, LD and friends for its own target: keep them away from CMake
unset SDKROOT CC CXX LD LDPLUSPLUS CPATH LIBRARY_PATH MACOSX_DEPLOYMENT_TARGET IPHONEOS_DEPLOYMENT_TARGET

# only the .pc files of build-deps.sh, never Homebrew's (they are for macOS)
PKG_CONFIG_LIBDIR="$deps/lib/pkgconfig" PKG_CONFIG_PATH="" \
	cmake -S "$root" -B "$build/cmake" -G Ninja -DCMAKE_BUILD_TYPE="$build_type" -DBRS_TESTS=OFF -DBRS_TRANSPORT=OFF \
	-DBRS_GTK=OFF -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$sdk" -DCMAKE_OSX_ARCHITECTURES=arm64 \
	-DCMAKE_OSX_DEPLOYMENT_TARGET=26.0 >/dev/null
cmake --build "$build/cmake" --target brs_api

# every static library of the core, and libsodium and zstd
libs=$(find "$build/cmake" -name 'libbrs_*.a' | sort)
sodium="$deps/lib/libsodium.a"
zstd="$deps/lib/libzstd.a"
merged="$out/libberesta.a"
# relink only when an input changed (Xcode runs this on every build)
newest=$(ls -t $libs "$sodium" "$zstd" | head -n 1)
if [ ! -f "$merged" ] || [ "$newest" -nt "$merged" ]; then
	libtool -static -no_warning_for_no_symbols -o "$merged.tmp" $libs "$sodium" "$zstd" 2>/dev/null
	mv "$merged.tmp" "$merged"
fi
