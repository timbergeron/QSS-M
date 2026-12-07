#!/usr/bin/env bash
# Smoke test an AppImage on the current distro, without FUSE, a display or game data.
#
# Usage: Misc/appimage/test.sh <QSS-M.AppImage>
set -euo pipefail

appimage=$(realpath "${1:?usage: $0 <QSS-M.AppImage>}")
work=$(realpath "$(mktemp -d)")
trap 'rm -rf "$work"' EXIT
export APPIMAGE_EXTRACT_AND_RUN=1

fail()
{
	echo "FAIL: $*" >&2
	exit 1
}

# Every library is either bundled or one the distro provides.
mkdir "$work/extract"
(cd "$work/extract" && env -u APPIMAGE_EXTRACT_AND_RUN "$appimage" --appimage-extract >/dev/null)
appdir="$work/extract/squashfs-root"
ldd "$appdir/usr/bin/QSS-M-l64" | tee "$work/ldd.txt"
if grep -q "not found" "$work/ldd.txt"; then
	fail "missing libraries"
fi
for lib in libSDL3.so.0 libcurl.so.4 libmad.so.0; do
	grep -E "$lib => $appdir/" "$work/ldd.txt" >/dev/null || fail "$lib is not bundled"
done

# Game data belongs beside the .AppImage, whatever the working directory is. A
# dedicated server only checks that gfx.wad exists.
mkdir -p "$work/game dir/id1" "$work/elsewhere"
cp "$appimage" "$work/game dir/QSS-M.AppImage"
chmod +x "$work/game dir/QSS-M.AppImage"
printf 'WAD2\0\0\0\0\14\0\0\0' > "$work/game dir/id1/gfx.wad"
cd "$work/elsewhere"
# "ip" starts an HTTPS lookup that only succeeds with this distro's certificates;
# the second one prints the answer.
{ sleep 2; echo ip; sleep 12; echo "echo second lookup"; echo ip; sleep 1; echo quit; } |
	timeout 90 "$work/game dir/QSS-M.AppImage" -dedicated 1 > "$work/run.txt" 2>&1 ||
	{ cat "$work/run.txt"; fail "dedicated server did not start and quit"; }
cat "$work/run.txt"
grep -F "Quake Initialized" "$work/run.txt" >/dev/null ||
	fail "game data was not found beside the AppImage"
sed -n '/second lookup/,$p' "$work/run.txt" > "$work/ip.txt"
grep -i "external" "$work/ip.txt" | grep -E "[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+" >/dev/null ||
	fail "HTTPS request failed"
echo "AppImage OK"
