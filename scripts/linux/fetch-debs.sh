#!/usr/bin/env bash
# Downloads, on this Mac, the Ubuntu 24.04 (arm64) packages the Linux build needs, into a cache
# directory that scripts/linux-test.sh mounts into a plain ubuntu:24.04 container and installs
# from. Works when the containers have no network of their own (vmnet NAT broken), since only
# the host downloads; image pulls go through the host too.
#
#   scripts/linux/fetch-debs.sh <cache dir>
#
# Trust: the container checks the InRelease signatures with Ubuntu's archive keyring and the
# Packages indices against the InRelease hashes; the host checks every .deb against the hash
# apt prints from those indices.
set -euo pipefail

DIR=$1
PACKAGES="build-essential clang cmake ninja-build pkg-config git ca-certificates \
	libsodium-dev libzstd-dev libcurl4-openssl-dev python3"
MIRROR=http://ports.ubuntu.com/ubuntu-ports
SUITES="noble noble-updates noble-security"
mkdir -p "$DIR/lists" "$DIR/debs"

for s in $SUITES; do
	curl -sfS -m 120 -o "$DIR/lists/ports.ubuntu.com_ubuntu-ports_dists_${s}_InRelease" "$MIRROR/dists/$s/InRelease"
	for c in main universe; do
		curl -sfS -m 300 "$MIRROR/dists/$s/$c/binary-arm64/Packages.xz" |
			xz -d >"$DIR/lists/ports.ubuntu.com_ubuntu-ports_dists_${s}_${c}_binary-arm64_Packages"
	done
done

# verify the indices and resolve the package set with the container's own apt
rm -f "$DIR/uris.txt"
container run --rm -v "$DIR":/w ubuntu:24.04 bash -c "
	set -e
	cd /w/lists
	for s in $SUITES; do
		gpgv --keyring /usr/share/keyrings/ubuntu-archive-keyring.gpg ports.ubuntu.com_ubuntu-ports_dists_\${s}_InRelease 2>/dev/null
		for c in main universe; do
			h=\$(sha256sum ports.ubuntu.com_ubuntu-ports_dists_\${s}_\${c}_binary-arm64_Packages | cut -d' ' -f1)
			grep -q \"\$h\" ports.ubuntu.com_ubuntu-ports_dists_\${s}_InRelease || { echo \"bad index \$s \$c\" >&2; exit 1; }
		done
	done
	cp /w/lists/* /var/lib/apt/lists/
	apt-get install -y --no-install-recommends --print-uris -qq $PACKAGES >/w/uris.txt
" | { grep -v '^\[' || true; }
[ -s "$DIR/uris.txt" ] || { echo "fetch-debs.sh: resolving the packages failed" >&2; exit 1; }

# download what is missing and check everything
while read -r url name size sum; do
	url=${url//\'/}
	if [ ! -f "$DIR/debs/$name" ]; then
		curl -sfS -m 600 -o "$DIR/debs/$name.part" "$url"
		mv "$DIR/debs/$name.part" "$DIR/debs/$name"
	fi
	want=${sum#*:}
	case ${sum%%:*} in
	MD5Sum) got=$(md5 -q "$DIR/debs/$name") ;;
	SHA256) got=$(shasum -a 256 "$DIR/debs/$name" | cut -d' ' -f1) ;;
	*) echo "fetch-debs.sh: unknown hash in $sum" >&2; exit 1 ;;
	esac
	[ "$got" = "$want" ] || { echo "fetch-debs.sh: bad $name" >&2; rm -f "$DIR/debs/$name"; exit 1; }
done <"$DIR/uris.txt"
# drop packages the resolution no longer wants
for f in "$DIR"/debs/*.deb; do
	grep -qF " $(basename "$f") " "$DIR/uris.txt" || rm -f "$f"
done
echo "fetch-debs.sh: $(wc -l <"$DIR/uris.txt" | tr -d ' ') packages in $DIR/debs" >&2
