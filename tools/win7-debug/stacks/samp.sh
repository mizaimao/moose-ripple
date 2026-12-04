#!/bin/sh
# samp.sh NAME OUT: while guest NAME runs, about once a second: the host time, the processor
# time of QEMU's threads so far (ticks: user+system per thread name), and the main thread's
# stack through gdb (dynamic symbols only).
# MIT licence (LICENSE at the repository root).
cd "$(dirname "$0")" || exit 1
p=$(cat "$1.pid") || exit 1
while kill -0 "$p" 2>/dev/null; do
    echo "SAMPLE $(date +%T.%N | cut -c1-12)"
    for t in /proc/$p/task/*; do awk '{n=$2; gsub(/[()]/,"",n); print "T", n, $14+$15}' "$t/stat" 2>/dev/null; done | awk '{c[$2]+=$3} END{for(n in c) if (c[n]>0) printf "TICKS %s %d\n", n, c[n]}'
    DEBUGINFOD_URLS= gdb -q -batch -p "$p" -ex "bt 40" 2>/dev/null | grep '^#'
    sleep 0.7
done >"$2"
