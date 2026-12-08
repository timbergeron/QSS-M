#!/bin/sh

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
. "$REPO_DIR/ci-version.sh"

cd "$REPO_DIR"

echo "Git URL:      https://github.com/timbergeron/QSS-M.git" > QSS-M-Revision.txt
echo "Git Revision: `git rev-parse HEAD`" >> QSS-M-Revision.txt
echo "Git Date:     `git log -1 --date=short --format=%cd`" >> QSS-M-Revision.txt
echo "Compile Date: `date`" >> QSS-M-Revision.txt
export SOURCE_DATE_EPOCH=$(git log -1 --date=short --format=%ct)

cd Quake/
if command -v nproc >/dev/null 2>&1; then
  MAKEARGS="-j`nproc`"
else
  MAKEARGS="-j2"
fi

# Frame pointers keep Memcheck's stack traces intact; USE_VALGRIND turns on the
# zone/hunk client requests in zone.c so Memcheck can see inside Quake's own
# allocators. Set QSS_VALGRIND_HOOKS=0 to build without them.
QSS_CFLAGS="$(qssm_build_cflags) -fno-omit-frame-pointer"
if [ "${QSS_VALGRIND_HOOKS:-1}" != 0 ]; then
  if ! printf '#include <valgrind/memcheck.h>\n' | ${CC:-cc} -E -x c - >/dev/null 2>&1; then
    echo "valgrind/memcheck.h not found; install valgrind or set QSS_VALGRIND_HOOKS=0" >&2
    exit 1
  fi
  QSS_CFLAGS="$QSS_CFLAGS -DUSE_VALGRIND"
fi
export QSS_CFLAGS
export QSS_LDFLAGS="-Wl,--allow-multiple-definition"

make clean
make DEBUG=1 $MAKEARGS
mv quakespasm quakespasm-valgrind
