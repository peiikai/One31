#!/bin/bash
# keytest.sh : opens and closes Minesweeper 50 times in each of 4 copies, at shifting moments against the timer.
# Every one must close.
D=$PWD/build/sweep
one() { w=$D/key$1; mkdir -p $w; [ -e $w/c ] || cp -cR ${DRIVE:-drive_c} $w/c
{ echo "wait 500"; for ((i=0;i<50;i++)); do printf 'key alt+f\ntext r\nwait 200\ntext winmine\nkey enter\nwait %d\n' $((700+$1*13+i*7)); [ $1 = 5 ] && printf 'key alt\nkey f4\n' || echo 'key alt+f4'; printf 'wait 400\n'; [ $1 = 5 ] && printf 'key esc\nkey esc\nkey alt+f4\nwait 400\n'; done; echo end; } > $w/s.txt
( SCRIPT=$w/s.txt exec ./build/one31 $w/c 3000 2> $w/log ) & p=$!; ( sleep 50; kill $p 2>/dev/null ) >/dev/null 2>&1 & g=$!; wait $p; kill $g
echo "copy $1: finished $(grep -c 'script: end' $w/log), opened $(grep -c 'script: text winmine' $w/log), closed by the shortcut $(awk '/script: key (alt\+)?f4/{k=1} /script: key esc/{k=0} /unsupported ax=0000/&&k{n++;k=0} END{print n+0}' $w/log)"; }
for n in 1 2 3 4; do one $n & done 2>/dev/null; wait 2>/dev/null
