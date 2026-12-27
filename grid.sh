# usage: grid.sh dir-of-base-cjpeg dir-of-new-cjpeg testimages work-dir part(0|1) ; compares output file, stderr and exit status
B=$1; N=$2; T=$3; W=$4; P=$5; mkdir -p $W; I="$T/testorig.ppm $T/monkey16.ppm $T/vgl_6548_0026a.bmp"
list() {
 for i in $I; do for q in $(seq 1 100); do echo "-quality $q $i"; echo "-quality $q -baseline $i"; done; done
 for i in $T/testorig.ppm $T/shira_bird8.bmp; do for q in 1 10 50 75 90 100; do for t in 0 1 2 3 4 5 6 7 8; do for u in "" -tune-psnr -tune-hvs-psnr -tune-ssim -tune-ms-ssim; do for m in "" -baseline; do echo "-quality $q -quant-table $t $u $m $i"; done; done; done; done; done
 for i in $T/testorig.ppm; do for q in 5 60 95; do for s in 1x1 2x1 1x2 2x2 4x1 1x4 4x2 3x2 "2x2,1x1,2x1" "1x1,2x2" "1x1,1x2,2x1"; do for t in "" -notrellis -notrellis-dc "-trellis-dc-ver-weight 0.5" "-trellis-dc-ver-weight 1"; do
  for m in "" -baseline "-baseline -optimize" -arithmetic "-arithmetic -progressive" -fastcrush -grayscale -rgb "-precision 12" "-precision 12 -baseline" "-restart 1" "-restart 3B" "-dc-scan-opt 0" "-dc-scan-opt 2" "-smooth 10" "-dct fast" "-dct float" -revert "-revert -progressive" -noovershoot -quant-baseline "-scans $T/test.scan"; do echo "-quality $q -sample $s $t $m $i"; done; done; done; done; done
 for i in $T/*.ppm $T/*.bmp; do for q in "1,100" "90,20" 100; do for l in "" "-lossless 1"; do echo "-quality $q -qslots 0,1 $l $i"; done; done; done
}
n=0; d=0; e=0
while read -r a; do n=$((n+1)); [ $((n%2)) = $P ] || continue
 (cd $B; ./cjpeg $a) > $W/b.jpg 2> $W/b.err; rb=$?; (cd $N; ./cjpeg $a) > $W/n.jpg 2> $W/n.err; rn=$?
 [ $rb = 0 ] || e=$((e+1)); [ -s $W/b.jpg ] || z=$((z+1))
 [ $rb = $rn ] && cmp -s $W/b.jpg $W/n.jpg && cmp -s $W/b.err $W/n.err || { d=$((d+1)); echo "DIFF $rb $rn: $a"; }
done < <(list)
echo "part $P: $((n/2)) of $n option sets, $d different, $e refused by both"
