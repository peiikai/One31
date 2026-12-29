#!/bin/bash
# sweep.sh : starts each bundled program on its own copy of the drive, closes it, notes trouble. Six at a time.
D=$PWD/build/sweep; mkdir -p $D
one() { D=$1; p=$2; w=$D/$p; mkdir -p $w; [ -e $w/c ] || cp -cR ${DRIVE:-drive_c} $w/c
printf 'wait 500\nkey alt+f\ntext r\nwait 200\ntext %s\nkey enter\nwait 3000\nshot %s/open.ppm\nkey alt+f4\nwait 1500\nshot %s/closed.ppm\nend\n' $p $w $w > $w/s.txt
rm -f $w/*.ppm; ( SCRIPT=$w/s.txt ./build/one31 $w/c 1500 2> $w/log ) & q=$!; ( sleep 45; kill $q 2>/dev/null ) >/dev/null 2>&1 & g=$!; wait $q; r=$?; kill $g 2>/dev/null
for i in open closed; do [ -e $w/$i.ppm ] && python3 tools/ppm2png.py $w/$i.ppm $w/$i.png; done
echo "$p exit=$r done=$(grep -c 'script: end' $w/log) faults=$(grep -c 'fault, continuing' $w/log) unsupported=$(grep -o 'unsupported ax=[0-9a-f]*' $w/log | sort -u | cut -d= -f2 | tr '\n' ' ')"; }
export -f one; export DRIVE; P="winfile control printman clipbrd pifedit write pbrush terminal notepad recorder cardfile calendar calc clock packager charmap mplayer soundrec sol winmine winhelp regedit"
printf '%s\n' $P | xargs -P 6 -I{} bash -c 'one "$0" "$1"' $D {} 2>/dev/null
cd $D; for i in open closed; do a=(); n=0; s=""; L=""; for p in $P; do [ -e $p/$i.png ] || continue; a+=(-i $p/$i.png); s="$s[$n]"; L="$L$((n%5*1024))_$((n/5*768))|"; n=$((n+1)); done
ffmpeg -v error -y "${a[@]}" -filter_complex "${s}xstack=inputs=$n:layout=${L%|}:fill=black,scale=iw*0.45:-1" -frames:v 1 ../$i.png & done; wait
