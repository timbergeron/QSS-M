"""Compare the QuakeC field/function name indexes with a linear first-match scan.

Covers duplicate, empty, high-bit and missing names, lookups made before the
index exists, engine-added names (negative string offsets), and empty tables.

Run: python3 Misc/stress/test_progs_name_index.py (requires cc and SDL3 headers,
from pkg-config or SDL3_CFLAGS).
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def read(name):
    return (ROOT / 'Quake' / name).read_text(encoding='utf-8', errors='replace')


def function(text, declaration):
    start = text.index(declaration)
    return text[start:text.index('\n}', start) + 2] + '\n'


edict = read('pr_edict.c')
source = r"""
#include "quakedef.h"
#undef main
#undef NDEBUG
#include <assert.h>
THREAD_LOCAL qcvm_t *qcvm;
static qcvm_t vm;
static dprograms_t progs;
void Sys_Error(const char *fmt, ...) { fprintf(stderr, "%s", fmt); exit(1); }
static const char *engine_strings[] = {"scale", "alpha", "added_only"};
const char *PR_GetString(int num) {
    return num < 0 ? engine_strings[-1 - num] : vm.strings + num;
}
""" + function(read('common.c'), 'unsigned COM_HashString (const char *str)') \
    + ''.join(function(edict, d) for d in (
        'static void PR_AllocNameIndex (', 'static void PR_AddNameIndex (',
        'static void PR_BuildNameIndexes (void)',
        'ddef_t *ED_FindField (const char *name)',
        'dfunction_t *ED_FindFunction (const char *fn_name)')) + r"""
#define MAXN 5000
static char strings[MAXN * 16];
static ddef_t fields[MAXN];
static dfunction_t functions[MAXN];
static int hits, misses;
static void check(const char *name) {
    ddef_t *def = NULL;
    dfunction_t *func = NULL;
    int i;
    for (i = 0; i < progs.numfielddefs && !def; i++)
        if (!strcmp(PR_GetString(fields[i].s_name), name))
            def = &fields[i];
    for (i = 0; i < progs.numfunctions && !func; i++)
        if (!strcmp(PR_GetString(functions[i].s_name), name))
            func = &functions[i];
    assert(ED_FindField(name) == def);
    if (vm.functionindex.buckets)
        assert(ED_FindFunction(name) == func);
    if (func) hits++; else misses++;
}
static void run(int count) {
    int i, used = 1;
    char name[32];
    memset(&vm, 0, sizeof(vm));
    vm.progs = &progs;
    vm.strings = strings;
    vm.fielddefs = fields;
    vm.functions = functions;
    progs.numfielddefs = progs.numfunctions = count;
    for (i = 0; i < count; i++) {
        int id = rand() % (count * 2 / 3 + 1); /* plenty of duplicates */
        int len = sprintf(strings + used, i % 7 ? "name_%d" : "\xe9%d", id);
        fields[i].s_name = i % 11 ? used : 0;
        functions[i].s_name = i % 13 ? used : 0;
        if (i % 97 == 5)
            fields[i].s_name = -1 - i % 3;
        used += len + 1;
    }
    check("name_1");            /* before the index exists */
    assert(!ED_FindFunction("name_1"));
    PR_BuildNameIndexes();
    for (i = 0; i < count; i++) {
        check(PR_GetString(fields[i].s_name));
        check(PR_GetString(functions[i].s_name));
        sprintf(name, "name_%d", i);
        check(name);
        sprintf(name, "spawnfunc_name_%d", i);
        check(name);
    }
    check("");
    check("added_only");
    check("NAME_1");
    free(vm.fieldindex.buckets);
    free(vm.functionindex.buckets);
}
int main(void) {
    static const int counts[] = {0, 1, 2, 63, 64, 65, 824, 4096, MAXN};
    size_t c;
    qcvm = &vm;
    for (c = 0; c < countof(counts); c++)
        run(counts[c]);
    assert(hits && misses);
    printf("PASS: progs name index (%d hits, %d misses)\n", hits, misses);
    return 0;
}
"""

with tempfile.TemporaryDirectory(prefix='qssm-name-index-') as directory:
    work = Path(directory)
    (work / 'test.c').write_text(source, encoding='utf-8')
    exe = work / ('test.exe' if os.name == 'nt' else 'test')
    flags = os.environ.get('SDL3_CFLAGS') or subprocess.check_output(
        ['pkg-config', '--cflags', 'sdl3'], text=True)
    cc = shlex.split(os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    sanitize = [] if os.name == 'nt' else ['-fsanitize=address,undefined',
                                           '-fno-sanitize-recover=all']
    subprocess.run([*cc, '-std=gnu11', '-O1', '-g', '-Wall', *sanitize,
                    '-I', str(ROOT / 'Quake'), str(work / 'test.c'),
                    '-o', str(exe), *shlex.split(flags), '-lm'], check=True)
    subprocess.run([str(exe)], check=True)
