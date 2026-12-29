#!/bin/bash
# leave.sh DRIVE : a change of mode asks Windows to exit while Notepad holds unsaved text. Cancel keeps Windows going, No ends it. Both modes at once.
cd "$(dirname "$0")/.." || exit 1; T=$PWD/build/leave; mkdir -p "$T"
one() { m=$1; a=$2; d=$T/$m-$a; rm -rf "${d:?}"; mkdir "$d"; cp -Rc "$3" "$d/c"; LC_ALL=C sed -i '' 's/^[Rr]un=.*/run=notepad.exe'$'\r''/' "$d/c/WINDOWS/WIN.INI"; key=esc; [ $a = no ] && key=n
  body="wait 1500\ntext Unsaved words\nwait 500\nleave\nwait 7000\nshot %s\nkey $key\nwait 1500\nshot %s\n"
  if [ $m = original ]; then printf "${body}end\n" "$d/1.ppm" "$d/2.ppm" > "$d/s"; SCREEN=1024x768 SCRIPT=$d/s perl -e 'alarm 60; exec @ARGV' build/one31 "$d/c" 90000 2> "$d/log"; r=$?; for i in 1 2; do [ -e "$d/$i.ppm" ] && python3 tools/ppm2png.py "$d/$i.ppm" "$d/$i.png"; done
  else printf "run PROGMAN.EXE\n${body}quit\n" 1.png 2.png > "$d/s"; SIZE=1024x768 LIMIT=30 SHOTS=$d SCRIPT=$d/s build/one31core "$d/c" 2> "$d/log"; r=$?; fi
  n=$(ls "$d"/*.png | wc -l); want=2; [ $a = no ] && want=1; [ $r = 0 ] && [ $n -eq $want ] && w=good || w=BAD; echo "$m, $a: $w (exit $r, $((n)) pictures)"; rm -rf "${d:?}/c"; }
for m in original one; do for a in cancel no; do one $m $a "$1" & done; done; wait
