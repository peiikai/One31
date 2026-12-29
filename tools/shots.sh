#!/bin/bash
# shots.sh : runs build/t.txt style script $1 and turns its pictures into one sheet
rm -f build/a?.ppm build/a?.png; SCRIPT=$1 ./build/one31 drive_c ${2:-600} > build/run.log 2>&1; echo "exit $?"
l=(); for f in build/a?.ppm; do python3 tools/ppm2png.py $f ${f%.ppm}.png; l+=(-i ${f%.ppm}.png); done; n=$((${#l[@]}/2)); [ $n = 0 ] && exit
if [ $n = 1 ]; then cp build/a?.png build/m.png; else c=2; r=$(((n+1)/2)); s=""; for ((i=0;i<n;i++)); do s="$s[$i]"; done
[ $((n%2)) = 1 ] && { l+=(-f lavfi -i color=black:s=640x480:d=1); s="$s[$n]"; n=$((n+1)); }
L=""; for ((i=0;i<n;i++)); do L="$L$((i%2*640))_$((i/2*480))|"; done; ffmpeg -v error -y "${l[@]}" -filter_complex "${s}xstack=inputs=$n:layout=${L%|}" -frames:v 1 build/m.png; fi
