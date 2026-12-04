#!/bin/sh
# Copy an Info.plist with the release version stamped in (issue 341).
#   tools/stamp-version.sh IN.plist OUT.plist VERSION
# VERSION is what `git describe --tags --match 'v[0-9]*'` gives ("vX.Y.Z", "vX.Y.Z-N-gHASH",
# with "-dirty" for a changed tree) or a plain "X.Y.Z" for a release.
# - CFBundleShortVersionString gets it as people read it: "X.Y.Z", "X.Y.Z-N-gHASH".
# - CFBundleVersion gets a form kextd accepts (numbers, then an optional stage letter and number):
#   a release X.Y.Z is "X.Y.Z"; a build N commits after it is "X.Y.ZdN". That names no version
#   nobody has released (Frank names every number), at the price of sorting just below the
#   release itself, which only matters with two copies of one kext installed. Anything else (no
#   tag in reach, a date) gives "0.0.1d1", the value these files carried before.
set -eu
in=${1:?usage: stamp-version.sh IN OUT VERSION}
out=${2:?usage: stamp-version.sh IN OUT VERSION}
version=${3:?usage: stamp-version.sh IN OUT VERSION}

short=${version#v}
case $short in
    *[!A-Za-z0-9.+-]*) echo "stamp-version.sh: unexpected characters in version '$version'" >&2; exit 1 ;;
esac
base=${short%%-*}
bundle=0.0.1d1
if printf '%s\n' "$base" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$'; then
    if [ "$base" = "$short" ]; then
        bundle=$base
    else
        commits=$(printf '%s\n' "$short" | sed -n 's/^[0-9.]*-\([0-9][0-9]*\)-g.*/\1/p')
        [ -n "$commits" ] || commits=1                  # "0.6.2-dirty": changes on the tag itself
        [ "$commits" -le 255 ] || commits=255           # kextd allows up to 255 after the letter
        [ "$commits" -ge 1 ] || commits=1
        bundle=${base}d$commits
    fi
fi

grep -q '<key>CFBundleShortVersionString</key>' "$in" || { echo "stamp-version.sh: $in has no CFBundleShortVersionString" >&2; exit 1; }
grep -q '<key>CFBundleVersion</key>' "$in" || { echo "stamp-version.sh: $in has no CFBundleVersion" >&2; exit 1; }
sed -e "/<key>CFBundleShortVersionString<\/key>/{n;s|<string>[^<]*</string>|<string>$short</string>|;}" \
    -e "/<key>CFBundleVersion<\/key>/{n;s|<string>[^<]*</string>|<string>$bundle</string>|;}" \
    "$in" > "$out.tmp"
mv "$out.tmp" "$out"
