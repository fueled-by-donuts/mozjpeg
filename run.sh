#!/bin/bash
# run.sh <old source> <new source> <old libvips dir> <new libvips dir> [cpu]
# Everything behind the numbers in the pull request; output goes to raw/. Linux x86-64, gcc, cmake, nasm, python3.
# The libvips dirs hold a libvips-cpp.so (or libvips.so) linked with the old and the new library; without them the last
# part is skipped. resize must have been built first (see resize.c).
set -e; cd "$(dirname "$0")"; O=$(realpath "$1") N=$(realpath "$2") C=${5:-1}; mkdir -p raw build
F="-march=nehalem -O3 -fPIC"
for v in old new; do s=$O; [ $v = new ] && s=$N; for k in static full; do [ -d build/$v-$k ] && continue
  X="-DBUILD_SHARED_LIBS=0 -DWITH_TURBOJPEG=0"; [ $k = full ] && X="-DWITH_ARITH_ENC=1"
  cmake -S $s -B build/$v-$k -DCMAKE_BUILD_TYPE=None -DCMAKE_C_FLAGS="$F" -DPNG_SUPPORTED=0 $X > build/$v-$k.log; make -j2 -C build/$v-$k >> build/$v-$k.log 2>&1; done
  gcc -O2 -I$s -Ibuild/$v-static part.c build/$v-static/libjpeg.a -Wl,--wrap=quantize_trellis -lm -o build/part-$v
  gcc -O2 -w -I$s -Ibuild/$v-static enc.c build/$v-static/libjpeg.a -lm -o build/enc-$v; done
for w in 1600 640; do build/old-static/djpeg-static img/aldrin-$w.jpg > img/aldrin-$w.ppm; done
{ grep -m1 "model name" /proc/cpuinfo; gcc --version | head -1; date -u +%F; } > raw/machine.txt
echo "== the function"; python3 part.py raw/part.tsv 8 $C build/part-old build/part-new -- "img/aldrin-1600.ppm 75 6" "img/aldrin-1600.ppm 90 6" "img/aldrin-640.ppm 75 25" | tee raw/part.txt
echo "== the function without AVX2"; JSIMD_FORCESSE2=1 python3 part.py raw/part-sse2.tsv 6 $C build/part-old build/part-new -- "img/aldrin-1600.ppm 75 4" | tee raw/part-sse2.txt
echo "== the library's tests"; for v in old new; do (cd build/$v-full; ctest -j2 2>&1 | grep -E "tests passed|Failed") | sed "s/^/$v: /"; done | tee raw/ctest.txt
echo "== old and new function on random blocks, tables and settings"
gcc $F -w -Ibuild/new-static -I$N -DBITS_IN_JSAMPLE=8 -Dquantize_trellis=quantize_trellis_base -Dquantize_trellis_arith=qta_base -Djinit_forward_dct=jfd_base -c $O/jcdctmgr.c -o build/base.o
gcc -O2 -w -I. -Ibuild/new-static -I$N difft.c build/base.o build/new-static/libjpeg.a -Wl,--wrap=jsimd_quantize_trellis -lm -o build/difft
{ build/difft 1 20 & JSIMD_FORCESSE2=1 build/difft 2 20 & wait; } | tee raw/difft.txt
echo "== whole files: cjpeg options, then random settings of the library"
{ for p in 0 1; do bash grid.sh $PWD/build/old-full $PWD/build/new-full $N/testimages $PWD/build/grid$p $p & done; wait; } | tee raw/grid.txt
I="$N/testimages/testorig.ppm $N/testimages/monkey16.ppm"; build/enc-old 1 10000 $I > build/enc-old.txt & build/enc-new 1 10000 $I > build/enc-new.txt & wait
{ echo "$(wc -l < build/enc-new.txt) encodes, $(awk '{print $4}' build/enc-new.txt | sort -u | wc -l) different hashes, $(diff build/enc-old.txt build/enc-new.txt | grep -c '^<') differ"; } | tee raw/enc.txt
[ -n "$4" ] || exit 0
echo "== a whole resize"; python3 ab.py raw/resize.tsv 8 $C old=$3 new=$4 -- "img/aldrin.jpg 1200 jpeg 6" "img/aldrin-1600.png 1200 jpeg 8" "img/aldrin-1600.jpg 400 jpeg 20" "img/kodim23.png 400 jpeg 40" | tee raw/resize.txt
