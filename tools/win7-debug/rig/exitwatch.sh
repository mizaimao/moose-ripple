#!/bin/sh
# Run on the VM host, as root, next to busylog.sh and exittime.sh, while busylog.sh NAME runs.
# exitwatch.sh NAME [SECONDS [PAUSE]]: exittime.sh for SECONDS (8) on the guest's processors,
# again and again with PAUSE (22) seconds between, until the guest is off; each sample is
# labelled with the host's time, so that it can be laid beside NAME-busy.log and the driver's
# timing report. Results in results/NAME-exits.txt. MIT licence (LICENSE at the repository root).
cd "$(dirname "$0")" || exit 1
name=$1; secs=${2:-8}; pause=${3:-22}
p=$(cat "$name.pid") || exit 1
mkdir -p results
n=0
while [ ! -s "$name-vcpus.txt" ] && [ $n -lt 30 ]; do sleep 1; n=$((n+1)); done
tids=$(grep -o '"thread-id": [0-9]*' "$name-vcpus.txt" | awk '$2 > 0 {printf "%s ", $2}')
while kill -0 "$p" 2>/dev/null; do
    sh exittime.sh "$secs" "$(date +%T)" "$tids" >>"results/$name-exits.txt" 2>&1
    sleep "$pause"
done
