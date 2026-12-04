#!/bin/sh
# Build on dev.lan and copy the results into this repo's build/ (git-ignored).
#   scripts/build.sh [MAKE-TARGETS]      default: all
# Sources go to dev.lan:~/Projects/moose-ripple (no .git, .secrets, .tools or .venv); the
# toolchain lives in .tools/ there (docs/decisions/0001-toolchain.md).
set -eu
. "$(dirname "$0")/lib.sh"

DEV=${DEV:-dev.lan}
cd "$ROOT"
# By content, not by time (-c, and no -t): a file that differs gets the copy time on dev.lan,
# so make rebuilds it. With -a the file kept its own time, and going from one branch or worktree
# to another with an older copy of a file left make with the newer objects of the other one: a
# build of main once came back with a branch's kext (2026-11-26).
rsync -rlpD -c --delete --exclude .git --exclude .secrets --exclude .tools --exclude .venv --exclude build --exclude 'tmp-*' \
    ./ "$DEV:Projects/moose-ripple/"
# The release version for the bundles' Info.plist (issue 341) comes from this checkout: the
# copy on dev.lan has no .git. VERSION=X.Y.Z scripts/build.sh ... for a release (Frank names the number).
VERSION=${VERSION:-$(git describe --tags --match 'v[0-9]*' --always --dirty 2>/dev/null || date +%Y%m%d)}
ssh $SSH_OPTS "$DEV" "cd ~/Projects/moose-ripple && make -j4 VERSION='$VERSION' $*"
mkdir -p build
# No --delete here: build/ keeps what other targets (and other agents) built.
rsync -a --include '*.kext/***' --include '*.bundle/***' --include '*.plugin/***' --exclude '*/' --include '*' "$DEV:Projects/moose-ripple/build/" build/
ls -d build/*
