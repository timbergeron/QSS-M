"""Check framecapture's stage clock, rows, percentiles and worker against a fake
clock, then that framecapture_compare.py refuses runs that don't match.

Run: python3 Misc/stress/test_framecapture.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]

source = r'''
#include "quakedef.h"
#include <assert.h>
#include <pthread.h>
#include <unistd.h>
#undef main

static uint64_t clock_ns = 1000;
static Uint64 fake_ticks(void) { return clock_ns; }
#define SDL_GetTicksNS fake_ticks

// a real thread, which can be held back to look at the state while it's saving
static pthread_t thread;
static int gate, nothreads;
static void *entry(void *f) { while (!__atomic_load_n(&gate, __ATOMIC_ACQUIRE)) usleep(100); ((SDL_ThreadFunction)f)(NULL); return NULL; }
static SDL_Thread *fake_create(SDL_ThreadFunction f) { return nothreads || pthread_create(&thread, NULL, entry, (void *)f) ? NULL : (SDL_Thread *)&thread; }
static bool fake_pathinfo(const char *path, SDL_PathInfo *info) { info->modify_time = 0; return true; }
#undef SDL_CreateThread
#define SDL_CreateThread(f, name, data) fake_create(f)
#define SDL_WaitThread(t, status) pthread_join(thread, NULL)
#define SDL_SetCurrentThreadPriority(p)
#define SDL_SetAtomicInt(a, v) __atomic_store_n(&(a)->value, v, __ATOMIC_RELEASE)
#define SDL_GetAtomicInt(a) __atomic_load_n(&(a)->value, __ATOMIC_ACQUIRE)
#define SDL_GetPathInfo fake_pathinfo
#include "framecapture.c"

client_static_t cls;
client_state_t cl;
refdef_t r_refdef;
keydest_t key_dest;
qboolean scr_disabled_for_loading, scr_skipupdate;
cvar_t r_speeds;
viddef_t vid;
qboolean isDedicated;
int rs_brushpolys, rs_aliaspolys, rs_dynamiclightmaps;
char com_gamedir[MAX_OSPATH];
static qboolean untrusted;
static const char *args[4];
static int nargs;
static char inserted[256];
static int saves;

void Con_Printf(const char *fmt, ...) { }
void Con_SafePrintf(const char *fmt, ...) { va_list v; va_start(v, fmt); saves += strstr(va_arg(v, char *), "framecapture: wrote") != NULL; va_end(v); }
const char *VID_GetRendererName(void) { return "test"; }
const char *Cvar_VariableString(const char *name) { return "0"; }
qboolean Sys_GetExecutablePath(char *out, size_t size) { *out = 0; return true; }
int q_vsnprintf(char *s, size_t n, const char *fmt, va_list v) { return vsnprintf(s, n, fmt, v); }
qboolean VID_HasInputFocus(void) { return true; }
qboolean Cmd_IsUntrusted(void) { return untrusted; }
int Cmd_Argc(void) { return nargs; }
const char *Cmd_Argv(int i) { return args[i]; }
cmd_function_t *Cmd_AddCommand2(const char *n, xcommand_t f, cmd_source_t s, qboolean q) { return NULL; }
void Cbuf_InsertText(const char *t) { strcpy(inserted, t); }
char *va(const char *fmt, ...) { static char b[256]; va_list v; va_start(v, fmt); vsnprintf(b, sizeof(b), fmt, v); va_end(v); return b; }
float Q_atof(const char *s) { return atof(s); }
int q_strcasecmp(const char *a, const char *b) { return strcmp(a, b); }
int q_snprintf(char *s, size_t n, const char *fmt, ...) { va_list v; va_start(v, fmt); int r = vsnprintf(s, n, fmt, v); va_end(v); return r; }
#undef q_strlcpy
size_t q_strlcpy(char *d, const char *s, size_t n) { snprintf(d, n, "%s", s); return strlen(s); }

static void command(const char *a, const char *b) { args[1] = a; args[2] = b; nargs = b ? 3 : a ? 2 : 1; FrameCapture_f(); }
static void ms(double t) { clock_ns += (uint64_t)(t * 1e6); }
static void saved(int n) { __atomic_store_n(&gate, 1, __ATOMIC_RELEASE); while (fc_state == FC_SAVING) { usleep(100); FrameCapture_FrameStart(); } assert(fc_state == FC_IDLE && !fc_rows && saves == n); }
static qboolean is(float a, double b) { return fabs(a - b) < 1e-4; }

int main(int argc, char **argv) {
    fc_row_t *row;
    float sorted[1000];

    strcpy(com_gamedir, argv[1]);
    cls.state = ca_connected;
    cls.signon = SIGNONS;

    for (int i = 0; i < 1000; i++) sorted[i] = i + 1;
    assert(FrameCapture_Percentile(sorted, 1000, 0.5) == 500);
    assert(FrameCapture_Percentile(sorted, 1000, 0.999) == 999);
    assert(FrameCapture_Percentile(sorted, 1, 0.5) == 1);

    untrusted = true; command("5", NULL); assert(fc_state == FC_IDLE);
    untrusted = false;
    command("0.5", NULL); assert(fc_state == FC_IDLE);
    command("nan", NULL); assert(fc_state == FC_IDLE);

    // waits for the console to close
    key_dest = key_console;
    command("5", NULL);
    FrameCapture_FrameStart(); assert(!framecapture_active);
    key_dest = key_game;
    FrameCapture_FrameStart(); assert(framecapture_active);

    // a 3D view inside of CSQC inside of the screen update
    ms(1); FRAMECAPTURE_BEGIN(FC_DRAW2D);
    ms(2); FRAMECAPTURE_BEGIN(FC_CSQC_DRAW);
    ms(4); FRAMECAPTURE_BEGIN(FC_VIEW3D); rs_brushpolys += 7;
    ms(8); FRAMECAPTURE_END();
    ms(16); FRAMECAPTURE_END();
    ms(32); FRAMECAPTURE_END();
    ms(64); FrameCapture_FrameEnd();
    ms(128); FrameCapture_FrameRejected();
    FRAMECAPTURE_BEGIN(FC_THROTTLE); ms(256); FRAMECAPTURE_END();
    FrameCapture_FrameStart();
    row = &fc_rows[0];
    assert(fc_numrows == 1 && is(row->interval, 511) && row->rejected == 1 && row->brushpolys == 7);
    assert(is(row->stages[FC_DRAW2D], 34) && is(row->stages[FC_CSQC_DRAW], 20) && is(row->stages[FC_VIEW3D], 8));
    assert(is(row->stages[FC_OTHER], 65) && is(row->stages[FC_LIMITER], 128) && is(row->stages[FC_THROTTLE], 256));

    // an error jumps out of open stages, and too many ends are harmless
    FRAMECAPTURE_BEGIN(FC_NET); FRAMECAPTURE_BEGIN(FC_SERVER); ms(3);
    FrameCapture_Unwind(); ms(5); FRAMECAPTURE_END(); ms(1);
    FrameCapture_FrameStart();
    row = &fc_rows[1];
    assert(is(row->interval, 9) && is(row->stages[FC_SERVER], 3) && is(row->stages[FC_OTHER], 6));

    // deeper than the stack
    for (int i = 0; i < 40; i++) FRAMECAPTURE_BEGIN(FC_NET);
    ms(2);
    for (int i = 0; i < 40; i++) FRAMECAPTURE_END();
    ms(1);
    command("mark", NULL);
    FrameCapture_FrameStart();
    assert(is(fc_rows[2].stages[FC_NET], 2) && is(fc_rows[2].stages[FC_OTHER], 1) && fc_rows[2].mark == 1);

    // r_speeds restarts the counters for every view, and they wrap around without it
    assert(FrameCapture_PolyDelta(5200, 5000) == 200);
    assert(FrameCapture_PolyDelta(INT_MIN + 4, INT_MAX - 5) == 10);
    r_speeds.value = 1;
    assert(FrameCapture_PolyDelta(5200, 5000) == 5200 && FrameCapture_PolyDelta(1000, 1000) == 1000);
    r_speeds.value = 0;

    // marks stop at the highest one
    for (int i = 0; i < 300; i++) command("mark", NULL);
    assert(fc_mark == 255);

    // the time is up, and frames go on while the worker is busy
    strcpy(cl.mapname, "e1m1");
    ms(5000); FrameCapture_FrameStart();
    assert(fc_state == FC_SAVING && !framecapture_active && saves == 0);
    FrameCapture_FrameStart(); FrameCapture_FrameEnd(); FrameCapture_FrameRejected();
    command("mark", NULL); command("stop", NULL); command("5", NULL);
    assert(fc_state == FC_SAVING && saves == 0);
    saved(1);

    // a timedemo that doesn't open, then one that ends
    command("timedemo", "x"); assert(!strcmp(inserted, "timedemo \"x\"\n"));
    FrameCapture_FrameStart(); assert(fc_state == FC_IDLE && saves == 1);
    command("timedemo", "x"); cls.timedemo = true;
    FrameCapture_FrameStart(); ms(1); FrameCapture_FrameStart(); ms(1);
    cls.timedemo = false;
    FrameCapture_FrameStart(); saved(2);

    // a full buffer stops early, and quitting saves
    command("1", NULL); FrameCapture_FrameStart();
    for (int i = 0; i < FC_ROWS_PER_SECOND; i++) { assert(framecapture_active); clock_ns += 1000; FrameCapture_FrameStart(); }
    saved(3);
    command("5", NULL); FrameCapture_FrameStart(); ms(1); FrameCapture_FrameStart(); FrameCapture_Shutdown();
    assert(fc_state == FC_IDLE && !fc_rows && saves == 4);

    // no threads to be had, and quitting before it ever started
    nothreads = 1;
    command("5", NULL); FrameCapture_FrameStart(); ms(1); command("stop", NULL); FrameCapture_FrameStart();
    assert(fc_state == FC_IDLE && saves == 5);
    key_dest = key_console;
    command("5", NULL); assert(fc_rows); FrameCapture_Shutdown();
    assert(fc_state == FC_IDLE && !fc_rows && saves == 5);
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-framecapture-") as temporary:
    work = Path(temporary)
    (work / "test.c").write_text(source)
    binary = work / "test"
    cc = shlex.split(os.environ.get("CC", "cc"))
    includes = [f"-I{ROOT / path}" for path in ("Quake", "Windows/SDL3/include")]
    subprocess.run([*cc, "-std=gnu11", "-O1", "-g", "-w",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", *includes,
                    str(work / "test.c"), "-lm", "-lpthread", "-o", str(binary)],
                   check=True)
    subprocess.run([str(binary), str(work)], check=True, timeout=20)
    files = sorted(work.glob("framecapture-*.csv"))
    assert len(files) == 5, files
    print("PASS: every frame's stages add up, through nesting, errors and early stops")

    def capture(name, times, kind="timedemo", demo="a", stages=("view3d", "swap"), **header):
        lines = [f"# framecapture 1 {kind}", f"# demo: {demo}"] + [f"# {k}: {v}" for k, v in header.items()]
        lines.append("frame,time_s,interval," + ",".join(stages) + ",cltime,x,y,z,flags")
        for i, t in enumerate(times):
            lines.append(f"{i},0,{t}," + ",".join([str(t / len(stages))] * len(stages)) + f",{i / 72:.4f},0,0,0,0")
        (work / name).write_text("\n".join(lines) + "\n")
        return str(work / name)

    def compare(old, new):
        run = subprocess.run([sys.executable, str(ROOT / "Misc/performance/framecapture_compare.py"),
                              "--old", *old, "--new", *new], capture_output=True, text=True, timeout=20)
        return run.returncode, run.stdout, run.stderr

    def runs(name, times, **kw):
        return [capture(f"{name}{i}.csv", [t + i / 1000 for t in times], **kw) for i in range(5)]

    full = runs("full", [1] * 500 + [3] * 500, vid_vsync=0)
    code, out, err = compare(full, runs("half", [1] * 500))
    assert code and "fps" not in out and "not the same frames" in err, (code, out, err)
    code, out, err = compare(full, runs("live", [1] * 1000, kind="live"))
    assert code and "fps" not in out
    code, out, err = compare(full, runs("same", [1] * 500 + [3] * 500, vid_vsync=0))
    assert not code and "  *" not in out and "0 of 7 scenes" in out, (out, err)
    code, out, err = compare(full, runs("fast", [1] * 500 + [2] * 500, vid_vsync=1, stages=("view3d", "swap", "gpu")))
    assert not code and "vid_vsync: 0 -> 1" in out and "  *" in out and "gpu" in out, (out, err)
    code, out, err = compare(runs("l1", [2] * 50, kind="live"), runs("l2", [1] * 90, kind="live"))
    assert not code and "  *" not in out and "no change is marked" in out
    print("PASS: only runs of the same frames are compared")
