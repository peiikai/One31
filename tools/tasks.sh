#!/bin/bash
# tasks.sh : real tasks at the same time, each on its own copy of the drive; pictures in build/m.png
D=$PWD/build/sweep; mkdir -p $D/{files,save,color}
P=$'wait 500\nkey alt+f\ntext r\nwait 200\n'
echo "${P}text winfile
key enter
wait 2000
shot $D/files/1.ppm
key enter
wait 800
shot $D/files/2.ppm
key alt+f4
wait 800
end" > $D/files/s.txt
echo "${P}text notepad
key enter
wait 1000
text Saved from the Mac window.
key enter
key alt+f
text a
wait 500
text c:\\temp\\hello.txt
shot $D/save/1.ppm
key enter
wait 800
key alt+f4
wait 500
key alt+f
text r
wait 200
text notepad c:\\temp\\hello.txt
key enter
wait 1000
shot $D/save/2.ppm
end" > $D/save/s.txt
echo "${P}text control color
key enter
wait 2000
key down
key down
key down
wait 300
shot $D/color/1.ppm
key enter
wait 1500
shot $D/color/2.ppm
end" > $D/color/s.txt
run() { w=$D/$1; rm -f $w/*.p*; [ -e $w/c ] || cp -cR ${DRIVE:-drive_c} $w/c; ( SCRIPT=$w/s.txt exec ./build/one31 $w/c 1000 2> $w/log ) & q=$!; ( sleep 45; kill $q 2>/dev/null ) >/dev/null 2>&1 & g=$!
wait $q; echo "$1 exit=$? done=$(grep -c 'script: end' $w/log) $(grep -o 'unsupported ax=.*' $w/log | sort -u | tr '\n' ' ')"; kill $g; for f in $w/*.ppm; do python3 tools/ppm2png.py $f ${f%.ppm}.png; done; }
for t in files save color; do run $t & done 2>/dev/null; wait 2>/dev/null
xxd $D/save/c/TEMP/HELLO.TXT
ffmpeg -v error -y -i $D/files/1.png -i $D/files/2.png -i $D/save/1.png -i $D/save/2.png -i $D/color/1.png -i $D/color/2.png -filter_complex "xstack=inputs=6:layout=0_0|1024_0|0_768|1024_768|0_1536|1024_1536" -frames:v 1 build/m.png
