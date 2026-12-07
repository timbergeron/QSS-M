#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$SCRIPT_DIR/ci-version.sh"

cd "$SCRIPT_DIR"

echo "Git URL:      https://github.com/timbergeron/QSS-M.git" > QSS-M-Revision.txt
echo "Git Revision: `git rev-parse HEAD`" >> QSS-M-Revision.txt
echo "Git Date:     `git log -1 --date=short --format=%cd`" >> QSS-M-Revision.txt
echo "Compile Date: `date`" >> QSS-M-Revision.txt
export SOURCE_DATE_EPOCH=$(git log -1 --date=short --format=%ct)

python3 "$SCRIPT_DIR/Windows/build-static.py" --arch x64

cd Quake/
MAKEARGS="${MAKEARGS:--j8}"

# Make win64
export QSS_CFLAGS="$(qssm_build_cflags)"
export QSS_LDFLAGS="-Wl,--allow-multiple-definition"

make -f Makefile.w64 clean

# shellcheck disable=SC2086
./build_cross_win64.sh $MAKEARGS

if [ ! -f quakespasm.exe ]; then
	echo "ERROR: quakespasm.exe was not produced."
	exit 1
fi
mv quakespasm.exe QSS-M-w64.exe
python3 "$SCRIPT_DIR/Misc/embed_pak.py" QSS-M-w64.exe qssm.pak

# Recreate the archive so removed runtimes do not survive a rebuild.
rm -f QSS-M-w64.zip
bash "$SCRIPT_DIR/Misc/qs_pak/build.sh" . # only for the 1.7.0 updater
# shellcheck disable=SC2086
zip -9j QSS-M-w64.zip ../LICENSE.txt quakespasm.pak qssm.pak gamecontrollerdb.txt ../QSS-M-Revision.txt QSS-M-w64.exe ../build/windows-static/mingw-x64/prefix/third-party-licenses.txt ../Windows/static-sources.json
rm -f quakespasm.pak
python3 "$SCRIPT_DIR/Windows/verify-static.py" QSS-M-w64.exe --archive QSS-M-w64.zip
python3 "$SCRIPT_DIR/Misc/embed_pak.py" --verify QSS-M-w64.exe qssm.pak
make -f Makefile.w64 clean
