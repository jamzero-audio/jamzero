#!/usr/bin/env bash
# Draws the app icons from assets/jamzero-logo.svg: apps/desktop/macos/JamZero.icns and apps/desktop/windows/JamZero.ico.
# Run it on a Mac when the logo changes, and commit the result (needs: brew install librsvg imagemagick).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# icon <svg> <margin> <whole|bars>: the cream shapes of the logo on a red rounded square, in a 1024 x 1024 drawing
icon() {
    python3 - "$root/assets/jamzero-logo.svg" "$@" <<'PY'
import re, sys
logo, out, margin, kind = sys.argv[1], sys.argv[2], float(sys.argv[3]), sys.argv[4]
paths = re.findall(r'<path d="[^"]+" fill="#[0-9a-f]+" />', open(logo).read())
if kind == "bars":  # the three bars under the name: the only part that reads at 16 pixels
    paths, box = paths[-3:], (650.7, 765.8, 885.7, 948.9)
    share = 0.56
else:
    paths, box = paths[1:], (256.8, 117.2, 1276.7, 948.9)  # without the red outline
    share = 0.80
side = 1024 - 2 * margin
scale = side * share / max(box[2] - box[0], box[3] - box[1])
x = 512 - scale * (box[0] + box[2]) / 2
y = 512 - scale * (box[1] + box[3]) / 2
open(out, "w").write(f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1024 1024" width="1024" height="1024">
<rect x="{margin}" y="{margin}" width="{side}" height="{side}" rx="{side * 0.225}" fill="#c60505"/>
<g transform="translate({x} {y}) scale({scale})">{"".join(paths)}</g></svg>''')
PY
}
draw() { rsvg-convert -w "$2" -h "$2" "$1" -o "$3"; }

# macOS: Apple's grid leaves a margin of 100 around the square
icon "$work/mac.svg" 100 whole
icon "$work/mac-small.svg" 60 bars
set="$work/JamZero.iconset"
mkdir "$set"
for size in 16 32 128 256 512; do
    for factor in 1 2; do
        pixels=$((size * factor))
        name="icon_${size}x${size}"
        if [ $factor = 2 ]; then name="$name@2x"; fi
        source="$work/mac.svg"
        if [ $size -le 32 ]; then source="$work/mac-small.svg"; fi
        draw "$source" $pixels "$set/$name.png"
    done
done
iconutil -c icns "$set" -o "$root/apps/desktop/macos/JamZero.icns"

# Windows: the square fills the icon
icon "$work/win.svg" 16 whole
icon "$work/win-small.svg" 0 bars
pngs=()
for size in 16 20 24 32 40 48 64 128 256; do
    source="$work/win.svg"
    if [ $size -le 40 ]; then source="$work/win-small.svg"; fi
    draw "$source" $size "$work/win-$size.png"
    pngs+=("$work/win-$size.png")
done
magick "${pngs[@]}" "$root/apps/desktop/windows/JamZero.ico"
