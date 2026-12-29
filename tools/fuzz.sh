#!/bin/bash
# tools/fuzz.sh seconds first-seed processes: random programs on both engines
cd "$(dirname "$0")/.."; mkdir -p build/fz; clang++ -std=c++20 -O2 -g -o build/fuzz tools/fuzz.cpp src/cpu.cpp src/jit.cpp || exit 1
for ((k = $2; k < $2 + $3; k++)); do (perl -e 'alarm shift; exec @ARGV' $(($1 + 20)) build/fuzz $k $1 > build/fz/$k 2>&1; echo "exit $?" >> build/fz/$k) & done; wait
for ((k = $2; k < $2 + $3; k++)); do grep -E '^seed [0-9]+:|exit' build/fz/$k | tr '\n' ' '; echo; done
