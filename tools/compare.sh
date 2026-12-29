#!/bin/bash
# compare.sh : the same tour through Windows with its own VGA.DRV and with W31DISP.DRV at 640x480, then the pictures pixel by pixel.
# COLORS=millions compares true colour. W31DISP.DRV must already be built. Result: build/compare.txt, sheet build/compare.png (left original, right ours)
cd "$(dirname "$0")/.."; D=build/compare; case "$D" in build/compare) rm -rf "$D";; esac; mkdir -p $D
tour() { cat > $D/$1.txt; }
run() { printf 'key alt+f\ntext r\nwait 200\ntext %s\nkey enter\nwait 900\n' "$1"; }
{ echo 'wait 1500'; echo 'shot 1.ppm'; run winfile; echo 'shot 2.ppm'; printf 'key alt+f\nwait 200\nshot 3.ppm\nkey esc\nkey esc\nend\n'; } | tour main
{ echo 'wait 1200'; run sol; printf 'shot 1.ppm\nkey alt+g\ntext c\nwait 400\nshot 2.ppm\nend\n'; } | tour sol
{ echo 'wait 1200'; run 'pbrush chess.bmp'; printf 'wait 800\nshot 1.ppm\nend\n'; } | tour paint
{ echo 'wait 1200'; run 'write readme.wri'; printf 'wait 800\nshot 1.ppm\nkey alt+c\nwait 200\nshot 2.ppm\nend\n'; } | tour write
{ echo 'wait 1200'; run calc; echo 'shot 1.ppm'; run clock; printf 'end\n'; } | tour calc
{ echo 'wait 1200'; run 'control color'; printf 'wait 500\nshot 1.ppm\nend\n'; } | tour color
{ echo 'wait 1200'; run 'control desktop'; printf 'wait 500\nshot 1.ppm\nend\n'; } | tour desk
{ echo 'wait 1200'; run winmine; printf 'shot 1.ppm\nend\n'; } | tour mine
one() { D=build/compare; n=$1; k=$2; o=$D/$n-$k; mkdir -p $o; cp -cR ${DRIVE:-drive_c} $o/c; drv=vga.drv; if [ $k = new ]; then drv=w31disp.drv; cp build/W31DISP.DRV $o/c/WINDOWS/SYSTEM/; fi
  sed -i '' "s/^display.drv=.*/display.drv=$drv/" $o/c/WINDOWS/SYSTEM.INI; LC_ALL=C sed -i '' "s/^[Ww]allpaper=.*/Wallpaper=(None)/" $o/c/WINDOWS/WIN.INI; perl -pi -e 's/^Window=.*?(\r?)$/Window=4 1 636 408 1$1/' $o/c/WINDOWS/PROGMAN.INI; # no wallpaper, and windows where both drivers put them alike
  sed "s#shot #shot $o/#" $D/$n.txt > $o/s
  SCREEN=640x480 SCRIPT=$o/s perl -e 'alarm 75; exec @ARGV' build/one31 $o/c 6000 > $o/log 2>&1; echo $? > $o/exit; }
export -f one; for f in $D/*.txt; do n=$(basename $f .txt); echo "$n old"; echo "$n new"; done | xargs -P 8 -L 1 bash -c 'one $0 $1'
python3 tools/compare.py $D
