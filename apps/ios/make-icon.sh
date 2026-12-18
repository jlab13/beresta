#!/bin/sh
# Renders the app icon of apps/macos/icon.svg for iOS (needs rsvg-convert: brew install librsvg):
# iOS wants one 1024 × 1024 opaque square, full bleed, and rounds the corners itself, so the
# Mac's rounded plate, its margin and its shadow go
set -eu
here=$(cd "$(dirname "$0")" && pwd)
set_dir="$here/Beresta/Resources/Assets.xcassets/AppIcon.appiconset"
mkdir -p "$set_dir"
sed -e 's/viewBox="0 0 1024 1024"/viewBox="100 100 824 824"/' -e 's/ rx="185"//g' -e 's/ filter="url(#shadow)"//' \
	"$here/../macos/icon.svg" | rsvg-convert -w 1024 -h 1024 -b '#FBF8F1' -o "$set_dir/icon-1024.png"
cat >"$set_dir/Contents.json" <<'JSON'
{
  "images" : [
    {
      "filename" : "icon-1024.png",
      "idiom" : "universal",
      "platform" : "ios",
      "size" : "1024x1024"
    }
  ],
  "info" : {
    "author" : "xcode",
    "version" : 1
  }
}
JSON
