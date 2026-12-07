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

cd Quake/
MAKEARGS="-j8"

# Make Linux64
export QSS_CFLAGS="$(qssm_build_cflags) ${QSSM_EXTRA_CFLAGS:-}"
# $ORIGIN lets a libSDL3.so.0 packaged beside the executable be found first;
# make turns $$ into $ and the quotes keep the shell from expanding it.
export QSS_LDFLAGS="-Wl,--allow-multiple-definition -Wl,-rpath,'\$\$ORIGIN'"
make clean
make $MAKEARGS
mv quakespasm QSS-M-l64
python3 "$SCRIPT_DIR/Misc/embed_pak.py" QSS-M-l64 qssm.pak
# Recreate the archive so removed runtimes do not survive a rebuild.
rm -f QSS-M-l64.zip
bash "$SCRIPT_DIR/Misc/qs_pak/build.sh" . # only for the 1.7.0 updater
zip -9j QSS-M-l64.zip ../LICENSE.txt quakespasm.pak qssm.pak gamecontrollerdb.txt ../QSS-M-Revision.txt QSS-M-l64
rm -f quakespasm.pak
if [ -n "${SDL3_RUNTIME:-}" ]; then
	# Package the SDL3 runtime this executable was linked against.
	zip -9j QSS-M-l64.zip "$SDL3_RUNTIME"
fi
make clean
