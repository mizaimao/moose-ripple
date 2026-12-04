#!/bin/sh
# tick.sh NAME OUT: every 5 s the host time and the processor time so far of QEMU's threads by name
# MIT licence (LICENSE at the repository root).
cd "$(dirname "$0")" || exit 1
p=$(cat "$1.pid") || exit 1
while kill -0 "$p" 2>/dev/null; do
    echo "SAMPLE $(date +%T.%N | cut -c1-12)"
    for t in /proc/$p/task/*; do awk '{n=$2; gsub(/[()]/,"",n); print "T", n, $14+$15}' "$t/stat" 2>/dev/null; done | awk '{c[$2]+=$3} END{for(n in c) if (c[n]>0) printf "TICKS %s %d\n", n, c[n]}'
    sleep 5
done >"$2"
