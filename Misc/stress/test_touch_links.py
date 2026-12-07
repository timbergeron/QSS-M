"""Exercise the production SV_TouchLinks with real engine types.

Covers trigger order, more triggers than the stack list holds, a touch that
disables a later trigger, and a touch that removes the moving entity. No hunk
functions are linked in: memory a touch function allocates on the hunk (a late
brush model precache) must survive, so SV_TouchLinks may not use hunk marks.

Run: python3 Misc/stress/test_touch_links.py (requires cc and SDL3 headers, from
pkg-config or SDL3_CFLAGS).
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
world = (ROOT / 'Quake/world.c').read_text(encoding='utf-8', errors='replace')


def function(declaration):
    start = world.index(declaration)
    return world[start:world.index('\n}', start) + 2] + '\n'


source = r"""
#include "quakedef.h"
#undef main
#undef NDEBUG
#include <assert.h>
#define TRIGGERS 600
THREAD_LOCAL qcvm_t *qcvm;
THREAD_LOCAL globalvars_t *pr_global_struct;
static qcvm_t vm;
static globalvars_t globals;
static edict_t entities[TRIGGERS + 2];
static int touched[TRIGGERS + 2], calls, remove_at, disable_at;
void Sys_Error(const char *fmt, ...) { fprintf(stderr, "%s\n", fmt); exit(1); }
trace_t SV_ClipMoveToEntity(edict_t *ent, vec3_t start, vec3_t mins,
                            vec3_t maxs, vec3_t end, unsigned int mask) {
    trace_t result = {0};
    (void)ent; (void)start; (void)mins; (void)maxs; (void)end; (void)mask;
    return result;
}
void PR_ExecuteProgram(func_t fnum) {
    (void)fnum;
    assert(globals.other == EDICT_TO_PROG(&entities[1]));
    touched[calls++] = (int)(PROG_TO_EDICT(globals.self) - entities);
    if (calls == remove_at)
        entities[1].free = true;
    if (calls == disable_at)
        entities[touched[calls - 1] + 1].v.solid = SOLID_NOT;
}
static void SV_AreaTriggerEdicts(edict_t *ent, areanode_t *node, edict_t **list,
                                 int *listcount, const int listspace);
""" + 'static void\n' + function('SV_AreaTriggerEdicts ( edict_t *ent') \
    + function('void SV_TouchLinks (edict_t *ent)') + r"""
static void run(int triggers) {
    static areanode_t root;
    link_t *head = &root.trigger_edicts;
    int i;
    memset(entities, 0, sizeof(entities));
    memset(&root, 0, sizeof(root));
    root.axis = -1;
    head->next = head->prev = head;
    vm.edicts = entities;
    vm.edict_size = sizeof(edict_t);
    vm.num_edicts = triggers + 2;
    vm.areanodes[0] = root;
    head = &vm.areanodes[0].trigger_edicts;
    head->next = head->prev = head;
    for (i = 2; i < triggers + 2; i++) {
        entities[i].v.solid = SOLID_TRIGGER;
        entities[i].v.touch = 1;
        InsertLinkBefore(&entities[i].area, head);
    }
    globals.self = 123;
    globals.other = 456;
    calls = 0;
    SV_TouchLinks(&entities[1]);
    assert(globals.self == 123 && globals.other == 456);
}
int main(void) {
    static const int counts[] = {0, 1, 255, 256, 257, TRIGGERS};
    size_t c;
    int i;
    qcvm = &vm;
    pr_global_struct = &globals;
    for (c = 0; c < countof(counts); c++) {
        run(counts[c]);
        assert(calls == counts[c]);
        for (i = 0; i < calls; i++)
            assert(touched[i] == i + 2);
    }
    remove_at = 3;
    run(10);
    assert(calls == 3);
    run(TRIGGERS);
    assert(calls == 3);
    remove_at = 0;
    disable_at = 1;
    run(3);
    assert(calls == 2 && touched[0] == 2 && touched[1] == 4);
    puts("PASS: touch links");
    return 0;
}
"""
common = (ROOT / 'Quake/common.c').read_text(encoding='utf-8', errors='replace')
start = common.index('void InsertLinkBefore (')
source += common[start:common.index('\n}', start) + 2] + '\n'

with tempfile.TemporaryDirectory(prefix='qssm-touch-links-') as directory:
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
