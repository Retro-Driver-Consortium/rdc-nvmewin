#!/bin/sh
# mkbench.sh [outdir]: rdbench.exe (whole-disk throughput with N requests in flight) with MinGW-w64, x86 and x64
set -e
cd "$(dirname "$0")"; O=${1:-bench}; mkdir -p $O/i386 $O/amd64
i686-w64-mingw32-gcc -O2 -Wall -s -o $O/i386/rdbench.exe rdbench.c
x86_64-w64-mingw32-gcc -O2 -Wall -s -o $O/amd64/rdbench.exe rdbench.c
ls -l $O/i386/rdbench.exe $O/amd64/rdbench.exe
