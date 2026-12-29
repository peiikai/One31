#!/bin/bash
# big.sh DRIVE FOLDER : starts large programs in both modes, each on its own copy of the drive; pictures in FOLDER
cd "$(dirname "$0")/.." || exit 1; D=$1; O=$(mktemp -d "$2.XXXX") || exit 1; echo "pictures in $O"
one() { m=$1; n=$2; p=$3; w=$4; d=$O/$m-$n; mkdir "$d"; cp -Rc "$D" "$d/c"; t0=$(date +%s)
  if [ $m = original ]; then LC_ALL=C sed -i '' "s/^[Rr]un=.*/run=${p//\\/\\\\}"$'\r'"/" "$d/c/WINDOWS/WIN.INI"; LC_ALL=C sed -i '' "/STARTUP.GRP/d;s/^Order=.*/Order= 5 3 2 4 6"$'\r'"/" "$d/c/WINDOWS/PROGMAN.INI"; printf "wait $w\nshot $d.ppm\nend\n" > "$d/s"; SCREEN=1024x768 SCRIPT=$d/s perl -e 'alarm 60; exec @ARGV' build/one31 "$d/c" 900000 2> "$d.log"; r=$?; [ -e "$d.ppm" ] && python3 tools/ppm2png.py "$d.ppm" "$d.png"
  else printf 'run %s\nwait %s\nshot %s.png\nquit\n' "$p" $w "$(basename "$d")" > "$d/s"; SIZE=1024x768 LIMIT=50 SHOTS=$O SCRIPT=$d/s build/one31core "$d/c" 2> "$d.log"; r=$?; fi
  [ -e "$d.png" ] && w=picture || w="NO PICTURE"; echo "$m $n: exit $r, $w, $(($(date +%s)-t0)) s"; }
for m in original one; do one $m word 'c:\msoffice\winword\winword.exe' 6000 & one $m excel 'c:\msoffice\excel\excel.exe' 6000 & one $m powerpoint 'c:\msoffice\powerpnt\powerpnt.exe' 6000 & one $m access 'c:\msoffice\access\msaccess.exe' 6000 & one $m simcity 'c:\sc2k4win\sc2000w.exe' 7000 & wait; done
ffmpeg -v error -y $(for m in original one; do for n in word excel powerpoint access simcity; do echo -i $O/$m-$n.png; done; done) -filter_complex "[0][1][2][3][4][5][6][7][8][9]xstack=inputs=10:layout=0_0|w0_0|w0+w0_0|w0+w0+w0_0|w0+w0+w0+w0_0|0_h0|w0_h0|w0+w0_h0|w0+w0+w0_h0|w0+w0+w0+w0_h0,scale=iw/2.5:-1" $O/all.png
