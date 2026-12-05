#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")/../.."
output=packaging/file-types
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$output/windows"

for type in wind windbind; do
    case "$type" in
        wind) color='#14657c'; label=WND ;;
        windbind) color='#51367e'; label=BIND ;;
    esac
    magick -size 256x256 xc:none \
        -fill '#f9fafb' -stroke "$color" -strokewidth 5 \
        -draw 'polygon 30,7 167,7 226,66 226,247 30,247' \
        -fill '#e2e8f0' -draw 'polygon 167,7 167,66 226,66' \
        \( logos/wind_1024x1024.png -resize 122x122 \) -geometry +65+48 -composite \
        -fill "$color" -stroke none -draw 'roundrectangle 37,178 219,239 8,8' \
        -font DejaVu-Sans-Bold -pointsize 42 -fill white -gravity center \
        -annotate +0+81 "$label" -strip "$work/$type.png"

    for size in 32 48 64 128 256; do
        dir="$output/linux/hicolor/${size}x${size}/mimetypes"
        mkdir -p "$dir"
        magick "$work/$type.png" -resize "${size}x${size}" -strip \
            "PNG32:$dir/text-x-$type.png"
    done
    magick "$work/$type.png" -define icon:auto-resize=256,128,64,48,32,16 \
        "$output/windows/$type.ico"
done
