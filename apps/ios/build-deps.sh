#!/bin/sh
# Builds the static libsodium and zstd for iOS from their release sources: iOS has no Homebrew,
# so the core's two system libraries come from here. build-deps.sh <iphoneos|iphonesimulator>
# prints the prefix (include/, lib/, lib/pkgconfig/) for that SDK. Sources and products are
# cached in ~/.cache/beresta (they survive `rm -rf build`); the versions and SHA-256 are those
# Homebrew builds the macOS app with.
set -eu

sdk=${1:?usage: build-deps.sh <iphoneos|iphonesimulator>}
min_ios=26.0

sodium_ver=1.0.22
sodium_url=https://download.libsodium.org/libsodium/releases/libsodium-$sodium_ver.tar.gz
sodium_sha=adbdd8f16149e81ac6078a03aca6fc03b592b89ef7b5ed83841c086191be3349
zstd_ver=1.6.0
zstd_url=https://github.com/meta/zstd/archive/refs/tags/v$zstd_ver.tar.gz
zstd_sha=289bb207935e5b4f241239f9832e665fa6b9636c3f87f479e125371e13842b8e

cache=${XDG_CACHE_HOME:-$HOME/.cache}/beresta
prefix="$cache/ios-deps/sodium-$sodium_ver-zstd-$zstd_ver-ios$min_ios/$sdk"
if [ -f "$prefix/.done" ]; then
	echo "$prefix"
	exit 0
fi

case "$sdk" in
iphoneos) target=arm64-apple-ios$min_ios ;;
iphonesimulator) target=arm64-apple-ios$min_ios-simulator ;;
*)
	echo "build-deps.sh: unknown SDK $sdk" >&2
	exit 2
	;;
esac

# Xcode runs scripts with its own target's environment: keep it away from configure and make
unset SDKROOT CC CXX LD LDPLUSPLUS CPATH LIBRARY_PATH MACOSX_DEPLOYMENT_TARGET IPHONEOS_DEPLOYMENT_TARGET CFLAGS LDFLAGS

# fetch a tarball once and check it against its pinned SHA-256
fetch() {
	url=$1 sha=$2 file="$cache/src/$3"
	mkdir -p "$cache/src"
	if [ ! -f "$file" ]; then
		curl -fsSL -o "$file.part" "$url"
		mv "$file.part" "$file"
	fi
	if [ "$(shasum -a 256 "$file" | cut -d ' ' -f 1)" != "$sha" ]; then
		echo "build-deps.sh: $file does not match its SHA-256" >&2
		rm -f "$file"
		exit 1
	fi
	echo "$file"
}

sysroot=$(xcrun --sdk "$sdk" --show-sdk-path)
cc=$(xcrun --sdk "$sdk" --find clang)
flags="-target $target -isysroot $sysroot -O2"
jobs=$(sysctl -n hw.ncpu)
work=$(mktemp -d "${TMPDIR:-/tmp}/beresta-deps.XXXXXX")
log="$work/build.log"
# the output of configure and make goes to a log, shown only when the build fails
trap 'rc=$?; [ $rc -eq 0 ] || tail -n 40 "$log" >&2; rm -rf "$work"' EXIT
mkdir -p "$prefix"

# libsodium: autotools, cross-compiled for the SDK (as its dist-build/apple-xcframework.sh does)
tar -xzf "$(fetch "$sodium_url" "$sodium_sha" "libsodium-$sodium_ver.tar.gz")" -C "$work"
(
	cd "$work/libsodium-$sodium_ver"
	./configure --host=aarch64-apple-darwin --prefix="$prefix" --disable-shared --enable-static --disable-dependency-tracking \
		CC="$cc" CFLAGS="$flags" LDFLAGS="-target $target -isysroot $sysroot" >>"$log" 2>&1
	make -j"$jobs" install >>"$log" 2>&1
)

# zstd: its plain Makefile, the static library, headers and libzstd.pc only
tar -xzf "$(fetch "$zstd_url" "$zstd_sha" "zstd-$zstd_ver.tar.gz")" -C "$work"
(
	cd "$work/zstd-$zstd_ver/lib"
	make -j"$jobs" libzstd.a CC="$cc" CFLAGS="$flags" >>"$log" 2>&1
	make install-static install-includes install-pc PREFIX="$prefix" CC="$cc" >>"$log" 2>&1
)

touch "$prefix/.done"
echo "$prefix"
