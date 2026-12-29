#!/bin/bash
# uitest.sh : four live windows at once, each on its own copy of the drive, with Mac events sent to the window.
# DRIVE must be a fresh install, SCREEN=1024x768; UISIZE=1400x1050 stretches the windows.
# Opens Games, starts Minesweeper, closes it with Option+F4. Window 4 loses the focus between Option and F4,
# so there it may stay open or close, depending on the moment (the same with VGA.DRV); it must not hang. Never takes the focus. Pictures in build/ui.png
D=${OUT:-$PWD/build/sweep}; one() { w=$D/ui$1; mkdir -p $w; [ -e $w/c ] || cp -cR ${DRIVE:-drive_c} $w/c; rm -f $w/*.p*
( [ $1 = 4 ] && export UITEST_BLUR=1; [ "$UITEST_BLUR" ] || unset UITEST_BLUR; UITEST=$w exec ./build/one31 $w/c ) & p=$!; ( sleep 30; kill $p 2>/dev/null ) >/dev/null 2>&1 & g=$!; wait $p; r=$?; kill $g
for i in 1 2 3 4; do python3 tools/ppm2png.py $w/a$i.ppm $w/a$i.png; done; cmp -s $w/a2.ppm $w/a3.ppm && o=no || o=yes; cmp -s $w/a2.ppm $w/a4.ppm; [ $(cmp -l $w/a2.ppm $w/a4.ppm | wc -l) -lt 3000 ] && x=yes || x=no
echo "window $1: exit $r, Minesweeper opened: $o, closed: $x"; }
for n in 1 2 3 4; do one $n & done 2>/dev/null; wait 2>/dev/null
ffmpeg -v error -y -i $D/ui1/a3.png -i $D/ui1/a4.png -i $D/ui2/a4.png -i $D/ui3/a4.png -i $D/ui4/a3.png -i $D/ui4/a4.png -filter_complex "xstack=inputs=6:layout=0_0|1024_0|0_768|1024_768|0_1536|1024_1536,scale=800:-1" -frames:v 1 build/ui.png
