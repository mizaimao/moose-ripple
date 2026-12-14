#!/bin/sh
# test-check-run.sh [CHECK-RUN]: check-run.sh's skip sums on made-up logs, in a throwaway folder.
# Runs in the guest or on any host with sh and awk; the kext and Mesa counts read nothing there.
# Case "empty start" is the one a paper review found (2026-12-13): no GL log at the start, so the
# start list is empty, and the old awk (NR == FNR) took every end entry as a start value.
set -u
cr=${1:-$(dirname "$0")/check-run.sh}
t=$(mktemp -d /tmp/check-run-test.XXXXXX) || exit 2
export RIPPLE_GL_LOGS=$t/logs
fails=0
log() {   # log NAME COUNT: a GL log whose last skip line says COUNT
    printf 'RippleGLDriver: opened\nskips: %s (test)\n' "$2" >> "$RIPPLE_GL_LOGS/$1.log"
}
expect() {   # expect CASE WANTED-SKIPS WANTED-EXIT LABEL
    out=$(sh "$cr" end "$4" 2>&1); rc=$?
    got=$(printf '%s\n' "$out" | sed -n 's/.*driver skips \([0-9]*\),.*/\1/p' | head -1)
    if [ "$got" = "$2" ] && [ $rc = "$3" ]; then echo "ok   $1: skips $got, exit $rc"
    else echo "FAIL $1: skips ${got:-?} (want $2), exit $rc (want $3)"; printf '%s\n' "$out" | sed 's/^/     /'; fails=$((fails+1)); fi
}
lab=crtest$$

# 1. Empty start list, then a new process skips 3 times.
rm -rf "$RIPPLE_GL_LOGS"; mkdir -p "$RIPPLE_GL_LOGS"
sh "$cr" start $lab-1 >/dev/null 2>&1
log "Arabesque-101" 3
expect "empty start, new log with 3" 3 1 $lab-1

# 2. A log already there (2), it rises to 5, a new one adds 1, a program name with spaces adds 2.
rm -rf "$RIPPLE_GL_LOGS"; mkdir -p "$RIPPLE_GL_LOGS"
log "WindowServer-80" 2
sh "$cr" start $lab-2 >/dev/null 2>&1
log "WindowServer-80" 5; log "OpenArena-202" 1; log "Quartz Composer-303" 2
expect "rise in an old log plus new logs" 6 1 $lab-2

# 3. Logs at the start, nothing new skipped.
rm -rf "$RIPPLE_GL_LOGS"; mkdir -p "$RIPPLE_GL_LOGS"
log "WindowServer-80" 4
sh "$cr" start $lab-3 >/dev/null 2>&1
log "Flurry-404" 0
expect "old counts only" 0 0 $lab-3

# 4. No logs at all, at the start or the end.
rm -rf "$RIPPLE_GL_LOGS"; mkdir -p "$RIPPLE_GL_LOGS"
sh "$cr" start $lab-4 >/dev/null 2>&1
expect "no logs" 0 0 $lab-4

rm -rf "$t" /tmp/ripple-checks/$lab-*
echo "check-run self-test: $((4 - fails)) of 4 pass"
[ $fails = 0 ]
