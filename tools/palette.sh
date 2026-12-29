#!/bin/bash
# palette.sh : a 256 colour picture in Paintbrush, drawing on it, and as wallpaper; pictures in build/pal.png
D=$PWD/build/sweep/pal; mkdir -p $D; [ -e $D/c ] || cp -cR ${DRIVE:-drive_c} $D/c; rm -f $D/*.p*
cat > $D/s.txt <<X
wait 500
key alt+f
text r
wait 200
text pbrush 256color.bmp
key enter
wait 2500
shot $D/1.ppm
key alt+space
text x
wait 1500
shot $D/2.ppm
click 25 335
down 300 300
move 380 330
move 420 400
up 420 400
wait 500
shot $D/3.ppm
end
X
( SCRIPT=$D/s.txt exec ./build/one31 $D/c 2500 2> $D/log ) & q=$!; ( sleep 45; kill $q 2>/dev/null ) >/dev/null 2>&1 & g=$!; wait $q; echo "palette exit=$? done=$(grep -c 'script: end' $D/log)"; kill $g
mkdir -p $D/w; [ -e $D/w/c ] || cp -cR ${DRIVE:-drive_c} $D/w/c; LC_ALL=C sed -i '' 's/^[Ww]allpaper=.*/Wallpaper=256color.bmp/; s/^[Tt]ile[Ww]allpaper=.*/TileWallpaper=1/' $D/w/c/WINDOWS/WIN.INI
printf 'wait 1500\nshot %s/4.ppm\nend\n' $D > $D/w/s; SCRIPT=$D/w/s perl -e 'alarm 45; exec @ARGV' ./build/one31 $D/w/c 1500 2> $D/w/log
for i in 1 2 3 4; do python3 tools/ppm2png.py $D/$i.ppm $D/$i.png; done; ffmpeg -v error -y -i $D/1.png -i $D/2.png -i $D/3.png -i $D/4.png -filter_complex "xstack=inputs=4:layout=0_0|1024_0|0_768|1024_768,scale=1400:-1" -frames:v 1 build/pal.png
