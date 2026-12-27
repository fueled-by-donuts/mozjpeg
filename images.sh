#!/bin/sh
# Test images, all free to use:
#   kodim*.png   Kodak Lossless True Color Image Suite, released by Kodak for unrestricted use
#   aldrin.jpg   NASA AS11-40-5903 (public domain), from Wikimedia Commons
# usage: images.sh <dir>; needs ./resize (see resize.c) for the smaller copies
set -e
d=$1; mkdir -p "$d"; here=$(cd "$(dirname "$0")" && pwd)
for i in 05 08 19 23; do [ -s "$d/kodim$i.png" ] || curl -fsSL -A test-images -o "$d/kodim$i.png" "https://r0k.us/graphics/kodak/kodak/kodim$i.png"; done
[ -s "$d/aldrin.jpg" ] || curl -fsSL -A test-images -o "$d/aldrin.jpg" "https://upload.wikimedia.org/wikipedia/commons/9/98/Aldrin_Apollo_11_original.jpg"
for w in 1600 640; do "$here/resize" "$d/aldrin.jpg" $w jpeg 0 "$d/aldrin-$w.jpg" >/dev/null; "$here/resize" "$d/aldrin.jpg" $w png 0 "$d/aldrin-$w.png" >/dev/null; done
"$here/resize" "$d/kodim23.png" 768 gif 0 "$d/kodim23.gif" >/dev/null
ls -l "$d"
