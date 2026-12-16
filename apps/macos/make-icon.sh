#!/bin/sh
# Renders icon.svg into the app icon set (needs rsvg-convert: brew install librsvg)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
set_dir="$here/Beresta/Resources/Assets.xcassets/AppIcon.appiconset"
mkdir -p "$set_dir"
images=""
for size in 16 32 128 256 512; do
	for scale in 1 2; do
		px=$((size * scale))
		name="icon_${size}x${size}@${scale}x.png"
		rsvg-convert -w "$px" -h "$px" "$here/icon.svg" -o "$set_dir/$name"
		images="$images{\"idiom\":\"mac\",\"size\":\"${size}x${size}\",\"scale\":\"${scale}x\",\"filename\":\"$name\"},"
	done
done
printf '{"images":[%s],"info":{"author":"xcode","version":1}}\n' "${images%,}" | python3 -m json.tool >"$set_dir/Contents.json"
printf '{"info":{"author":"xcode","version":1}}\n' >"$here/Beresta/Resources/Assets.xcassets/Contents.json"
