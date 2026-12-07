#!/usr/bin/env bash
# Package a finished Linux build as Quake/QSS-M-l64.AppImage.
#
# Usage: Misc/appimage/build.sh <sdl3-prefix>
#
# Run after build-linux.sh, built with QSSM_EXTRA_CFLAGS=-DQSSM_APPIMAGE. Build on
# the oldest distro to support: glibc is not bundled, so it sets the minimum.
set -euo pipefail

sdl3_prefix=${1:?usage: $0 <sdl3-prefix>}
script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$script_dir/../.." && pwd)
engine="$root/Quake/QSS-M-l64"
pak="$root/Quake/qssm.pak"
output="$root/Quake/QSS-M-l64.AppImage"
app_id=com.quakeone.qssm

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
appdir="$work/AppDir"

fetch()
{
	curl -fsSL --retry 3 -o "$work/$1" "$2"
	echo "$3  $work/$1" | sha256sum -c -
	chmod +x "$work/$1"
}
fetch linuxdeploy \
	https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage \
	c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
fetch appimagetool \
	https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
	ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
fetch runtime \
	https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
	2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

# The tools are AppImages themselves, and build containers have no FUSE.
export APPIMAGE_EXTRACT_AND_RUN=1

# linuxdeploy rewrites the executable's rpath, which would damage the appended
# qssm.pak: strip drops it here, and it is embedded again afterwards.
strip -o "$work/QSS-M-l64" "$engine"
NO_STRIP=1 LD_LIBRARY_PATH="$sdl3_prefix/lib" "$work/linuxdeploy" \
	--appdir "$appdir" \
	--executable "$work/QSS-M-l64" \
	--desktop-file "$script_dir/$app_id.desktop" \
	--icon-file "$root/Misc/QuakeSpasm_512.png" \
	--icon-filename "$app_id"
python3 "$root/Misc/embed_pak.py" "$appdir/usr/bin/QSS-M-l64" "$pak"
python3 "$root/Misc/embed_pak.py" --verify "$appdir/usr/bin/QSS-M-l64" "$pak"

cp "$root/Quake/gamecontrollerdb.txt" "$appdir/usr/bin/"
mkdir -p "$appdir/usr/share/doc/qss-m"
cp "$root/LICENSE.txt" "$root/QSS-M-Revision.txt" "$appdir/usr/share/doc/qss-m/"
test -e "$appdir/usr/lib/libSDL3.so.0"

rm -f "$output"
ARCH=x86_64 "$work/appimagetool" --no-appstream --runtime-file "$work/runtime" \
	"$appdir" "$output"
chmod 755 "$output"
