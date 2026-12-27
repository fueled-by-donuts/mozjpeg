#!/bin/bash
# builds.sh <old source> <new source> [gcc 11] [gcc 4.8]
# The two versions of cjpeg have to write the same files whatever the compiler and its flags are. Run run.sh first (it
# makes the pictures). "built in" says if the build has the AVX2 function; the "hidden" ones have it but find out when they run
# that they can't use it. Needs clang; builds for a missing compiler are skipped.
cd "$(dirname "$0")"; O=$(realpath "$1") N=$(realpath "$2") G11=$3 G48=$4; mkdir -p raw build; ulimit -c 1
[ -d build/crops ] || python3 crops.py build/crops img/aldrin-1600.ppm img/aldrin-640.ppm $N/testimages/testorig.ppm
t() { local n=$1 f=$2 cc=$3 v s b k d i q o; shift 3; [ -n "$cc" ] || return; rm -rf build/b-$n-old build/b-$n-new; for v in old new; do s=$O; [ $v = new ] && s=$N; b=build/b-$n-$v
   cmake -S $s -B $b -DCMAKE_C_COMPILER=$cc -DCMAKE_BUILD_TYPE=None -DCMAKE_C_FLAGS="$f" -DBUILD_SHARED_LIBS=0 -DWITH_TURBOJPEG=0 -DPNG_SUPPORTED=0 "$@" > $b.log 2>&1
   make -j2 -C $b cjpeg-static >> $b.log 2>&1 || { echo "$n $v: build failed"; return; }; done
 k=0; d=0; for i in build/crops/*; do for q in "50" "60" "75" "90 -baseline" "97 -sample 1x1"; do k=$((k+1))
   cmp -s <(build/b-$n-old/cjpeg-static -quality $q $i 2>&1) <(build/b-$n-new/cjpeg-static -quality $q $i 2>&1) || d=$((d+1)); done; done
 o=$(find build/b-$n-new -name 'jcdctmgr.c.o' | head -1); echo "$($cc --version | head -1 | cut -c1-40) $f $*: $k files, $d differ, built in: $(nm $o | grep -q 'U jsimd_quantize_trellis' && echo yes || echo no)"; }
{ t prod "-march=nehalem -O3 -fPIC" gcc; t o2 "-O2" gcc; t o0 "-O0" gcc; t uchar "-O2 -funsigned-char" gcc; t align16 "-O2 -DALIGN_SIZE=16" gcc; t align8 "-O2 -DALIGN_SIZE=8" gcc
t nosimd "-O2" gcc -DWITH_SIMD=0; t haswell "-O3 -march=haswell" gcc; t nofma "-O3 -march=haswell -mno-fma" gcc; t ofast "-Ofast" gcc; t part "-O3 -funsafe-math-optimizations -fno-associative-math -fno-reciprocal-math" gcc
t clang "-O3" clang; t clang3 "-O3 -march=x86-64-v3" clang; t clang-unsafe "-O3 -funsafe-math-optimizations" clang; t clang-nofin "-O3 -ffast-math -fno-finite-math-only" clang; t clang-noassoc "-O3 -ffast-math -fno-associative-math" clang
t g11 "-O2 -funsigned-char" "$G11"; t g11-unsafe "-O3 -funsafe-math-optimizations" "$G11"; t g11-assoc "-O3 -fassociative-math -fno-signed-zeros -fno-trapping-math" "$G11"; t g48 "-O2" "$G48"
for f in unsafe-math-optimizations reciprocal-math; do echo "add_compile_options(\$<\$<COMPILE_LANGUAGE:C>:-f$f>)" > build/hidden-$f.cmake   # flags that CMakeLists.txt doesn't see
for c in clang "$G11"; do for o in -O1 -O2 -O3; do t hidden "$o" "$c" -DCMAKE_TOOLCHAIN_FILE=$PWD/build/hidden-$f.cmake; done; done; done
h() { echo "add_compile_options(\"\$<\$<COMPILE_LANGUAGE:C>:SHELL:$1>\")" > build/hidden-$2.cmake; for o in -O2 -O3; do t hidden "$o" $3 -DCMAKE_TOOLCHAIN_FILE=$PWD/build/hidden-$2.cmake; done; }
h "-mllvm -force-vector-width=8" width8 clang; h "-mllvm -force-vector-width=4" width4 clang; h "-Xclang -mreassociate" reassociate clang; h "-funsafe-math-optimizations -fno-associative-math -fno-reciprocal-math" part gcc
t chunk "-O2 -DMAX_ALLOC_CHUNK=65024" gcc; } | tee raw/builds.txt
