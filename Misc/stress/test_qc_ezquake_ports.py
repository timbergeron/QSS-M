"""Test three QC builtin fixes ported from daniel svensson's ezquake, each on its own.

    python3 Misc/stress/test_qc_ezquake_ports.py [cursor] [description] [resolution]

  cursor       setcursormode without a hotspot, with a bad hotspot or scale, with the
               console open, and when its VM goes away
  description  cvar_description and cvar_type against the shipped descriptions.json
  resolution   getresolution with simulated monitors

Runs the real functions from Quake/ under ASan/UBSan with SDL and the rest of the
engine stubbed. Needs a C compiler; uses the bundled SDL3 headers. Set QUAKE_SRC to
test another Quake/ directory.
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SRC = Path(os.environ.get('QUAKE_SRC', ROOT / 'Quake'))


def read(name):
    return (SRC / name).read_text(encoding='latin-1').replace('\r\n', '\n')


def function(name, signature):
    text = read(name)
    start = text.find(signature + '\n{')
    return text[start:text.index('\n}', start) + 2] + '\n' if start >= 0 else ''


def between(name, first, last):
    text = read(name)
    start = text.index(first)
    return text[start:text.index(last, start)]


QC = r'''
#include <SDL3/SDL.h>
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char byte;
typedef int qboolean;
#define q_max(a, b) ((a) > (b) ? (a) : (b))
#define q_min(a, b) ((a) < (b) ? (a) : (b))
#define CLAMP(lo, x, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define countof(x) (int)(sizeof(x) / sizeof((x)[0]))
typedef struct { int argc; float globals[32]; const char *string;
    SDL_Cursor *cursorhandle; float mousedelta[2]; qboolean cursorforced; } qcvm_t;
static qcvm_t vm, *qcvm = &vm;
enum { OFS_RETURN = 1, OFS_PARM0 = 4, OFS_PARM1 = 7, OFS_PARM2 = 10, OFS_PARM3 = 13 };
#define G_FLOAT(o) (qcvm->globals[o])
#define G_INT(o) (*(int *)&qcvm->globals[o])
#define G_VECTOR(o) (&qcvm->globals[o])
#define G_VECTORSET(r,x,y,z) do{G_FLOAT((r)+0) = x; G_FLOAT((r)+1) = y;G_FLOAT((r)+2) = z;}while(0)
#define G_STRING(o) (qcvm->string)
'''


def cursor():
    signatures = ('static SDL_Cursor *VID_GetCursorForDest(keydest_t dest)',
                  'void VID_UpdateCursor(void)',
                  'void VID_SetCursorHandle(SDL_Cursor *cursor)',
                  'void VID_SetCursor(qcvm_t *vm, const char *cursorname, float hotspot[2], float cursorscale)')
    return {'test.c': QC + r'''
#define MAX_QPATH 64
enum srcformat { SRC_RGBA };
typedef enum { key_game, key_console, key_message, key_menu } keydest_t;
static keydest_t key_dest;
static qboolean con_forcedup;
static struct { qcvm_t qcvm; } cl;
static struct { qcvm_t menu_qcvm; } cls;
static struct { float value; } scr_customcursor;
static SDL_Cursor *vid_cursor, *custom_cursor;
static SDL_Cursor *con_saved, *con_current;
static void Con_ForgetCursor(void *cursor)
{ if (con_saved == cursor) con_saved = NULL; if (con_current == cursor) con_current = NULL; }
static qboolean M_WantsIBeamCursor(void) { return 0; }
static qboolean VID_MenuWantsTextCursor(void) { return 0; }
static SDL_Cursor *VID_GetMenuTextCursor(void) { return NULL; }
void VID_SetCursorHandle(SDL_Cursor *cursor);

static const byte pixel[4] = {200, 100, 50, 128};
static byte pixels[32 * 16 * 4];
static int Hunk_LowMark(void) { return 0; }
static void Hunk_FreeToLowMark(int mark) { (void)mark; }
static void COM_StripExtension(const char *in, char *out, size_t n) { snprintf(out, n, "%s", in); }
static byte *Image_LoadImage(const char *name, int *w, int *h, enum srcformat *fmt, qboolean *malloced)
{ if (!strcmp(name, "missing")) return NULL; *w = 32; *h = 16; *fmt = SRC_RGBA; *malloced = 0; return pixels; }

/* SDL 3.4's rules: surfaces with alpha blend by default, a hotspot outside the image
 * makes no cursor, only live cursors can be set, freeing the shown one shows the
 * default, and a new cursor can get the address of a freed one. */
struct SDL_Cursor { qboolean live; };
static SDL_Cursor slots[4], def;
static SDL_Cursor *shown = &def;
static struct { SDL_Surface s; SDL_BlendMode mode; byte rgba[4]; } surfaces[2];
static int hot[2], size[2], made;
static qboolean fail_scale_alloc, fail_scale_blit;
static byte color[4];
#define SURF(p) surfaces[(p) == &surfaces[1].s]
SDL_Surface *SDL_CreateSurfaceFrom(int w, int h, SDL_PixelFormat f, void *p, int pitch)
{ (void)f; (void)p; (void)pitch; surfaces[0].s.w = w; surfaces[0].s.h = h; surfaces[0].mode = SDL_BLENDMODE_BLEND;
  memcpy(surfaces[0].rgba, pixel, 4); return &surfaces[0].s; }
SDL_Surface *SDL_CreateSurface(int w, int h, SDL_PixelFormat f)
{ (void)f; if (fail_scale_alloc || w < 0 || h < 0 || (long long)w * h > 4096 * 4096) return NULL;
  surfaces[1].s.w = w; surfaces[1].s.h = h; memset(surfaces[1].rgba, 0, 4); return &surfaces[1].s; }
bool SDL_SetSurfaceBlendMode(SDL_Surface *s, SDL_BlendMode mode) { SURF(s).mode = mode; return true; }
bool SDL_BlitSurfaceScaled(SDL_Surface *a, const SDL_Rect *b, SDL_Surface *c, const SDL_Rect *d, SDL_ScaleMode m)
{
    (void)b; (void)d; (void)m;
    if (fail_scale_blit || !a || !c) return false;
    for (int i = 0; i < 4; i++)
        SURF(c).rgba[i] = SURF(a).mode == SDL_BLENDMODE_NONE || i == 3 ? SURF(a).rgba[i] : SURF(a).rgba[i] * SURF(a).rgba[3] / 255;
    return true;
}
void SDL_DestroySurface(SDL_Surface *s) { (void)s; }
SDL_Cursor *SDL_CreateColorCursor(SDL_Surface *s, int x, int y)
{
    if (x < 0 || y < 0 || x >= s->w || y >= s->h) return NULL;
    made++; hot[0] = x; hot[1] = y; size[0] = s->w; size[1] = s->h; memcpy(color, SURF(s).rgba, 4);
    for (int i = 0; i < countof(slots); i++)
        if (!slots[i].live) { slots[i].live = 1; return &slots[i]; }
    abort();
}
SDL_Cursor *SDL_GetDefaultCursor(void) { return &def; }
bool SDL_SetCursor(SDL_Cursor *c) { if (c != &def && !c->live) return false; shown = c; return true; }
void SDL_DestroyCursor(SDL_Cursor *c) { assert(c->live); if (shown == c) shown = &def; c->live = 0; }
static int live(void) { int n = 0; for (int i = 0; i < countof(slots); i++) n += slots[i].live; return n; }
''' + '\n'.join(function('gl_vidsdl.c', s) for s in signatures) + r'''
/* what else goes with a VM */
#define PR_UnzoneAll()
#define PF_frikfile_shutdown()
#define PF_search_shutdown()
#define PF_buf_shutdown()
#define tokenize_flush()
#define PR_HashClear(t)
#define PR_ReloadPics(x)
#define PR_MenuModels_Clear()
static struct { void *buckets; } csqc_tables[2];
static char *csqcmapentitystring;
static const char *csqcmapentitydata;
static int polygon_state[2], pr_ext_warned_particleeffectnum;
''' + function('pr_ext.c', 'void PR_ShutdownExtensions(void)')
        + function('pr_ext.c', 'static void PF_cl_setcursormode(void)') + r'''
static int calls, failed;
#define CHECK(x, ...) do { if (!(x)) { failed++; printf("FAIL cursor: "); printf(__VA_ARGS__); puts(""); } } while (0)
static void set(qcvm_t *vm, int argc, const char *name, float x, float y, float scale)
{
    qcvm = vm;
    memset(vm->globals, 0, sizeof(vm->globals));
    vm->argc = argc; vm->string = name;
    G_FLOAT(OFS_PARM0) = 1;
    G_FLOAT(OFS_PARM2) = x; G_FLOAT(OFS_PARM2 + 1) = y; G_FLOAT(OFS_PARM3) = scale;
    made = 0; calls++;
    PF_cl_setcursormode();
    assert(vm->cursorforced);
}
static void call(int argc, const char *name, float x, float y, float scale, int wx, int wy, int ww, int wh)
{
    set(&cl.qcvm, argc, name, x, y, scale);
    if (!ww) { CHECK(!made && shown == &def, "%s made a cursor", name); return; }
    CHECK(made == 1 && shown == cl.qcvm.cursorhandle, "hotspot '%g %g' scale %g: no cursor", x, y, scale);
    if (made)
        CHECK(hot[0] == wx && hot[1] == wy && size[0] == ww && size[1] == wh, "hotspot '%g %g' scale %g: got %d %d in %dx%d",
            x, y, scale, hot[0], hot[1], size[0], size[1]);
}
int main(void)
{
    call(4, "cur", 3, 5, 1, 3, 5, 32, 16);
    call(4, "cur", 3, 5, 2, 3, 5, 64, 32);
    CHECK(!memcmp(color, pixel, 4), "scaling turned color %d %d %d alpha %d into %d %d %d alpha %d",
        pixel[0], pixel[1], pixel[2], pixel[3], color[0], color[1], color[2], color[3]);
    call(3, "cur", 3, 5, 0, 3, 5, 32, 16);
    call(2, "cur", 9, 9, 9, 0, 0, 32, 16);          /* no hotspot: used to crash */
    call(4, "cur", NAN, 5, 1, 0, 5, 32, 16);
    call(4, "cur", 3, INFINITY, 1, 3, 0, 32, 16);
    call(4, "cur", 3, 5, 0, 3, 5, 32, 16);
    call(4, "cur", 3, 5, -2, 3, 5, 32, 16);
    call(4, "cur", 3, 5, NAN, 3, 5, 32, 16);
    call(4, "cur", 3, 5, INFINITY, 3, 5, 32, 16);
    call(2, "missing", 0, 0, 1, 0, 0, 0, 0);
    call(1, "cur", 0, 0, 1, 0, 0, 0, 0);

    /* a hotspot outside the image, also only once it is scaled down */
    call(4, "cur", 31, 15, 1, 31, 15, 32, 16);
    call(4, "cur", 32, 16, 1, 31, 15, 32, 16);
    call(4, "cur", -1, -7, 1, 0, 0, 32, 16);
    call(4, "cur", 20, 10, 0.5, 15, 7, 16, 8);
    /* sizes a mod shouldn't be able to ask for */
    call(4, "cur", 3, 5, 0.001, 0, 0, 1, 1);
    call(4, "cur", 3, 5, 8, 3, 5, 256, 128);
    call(4, "cur", 3, 5, 100, 3, 5, 256, 128);

    /* a new cursor at the address of the last one, while the console has the mouse */
    call(4, "cur", 0, 0, 1, 0, 0, 32, 16);
    con_saved = con_current = cl.qcvm.cursorhandle;
    key_dest = key_console;
    set(&cl.qcvm, 2, "cur", 0, 0, 0);
    CHECK(!con_saved && !con_current, "freed cursor handle left cached in console");
    set(&cl.qcvm, 2, "cur", 0, 0, 0);
    key_dest = key_game; VID_UpdateCursor();
    CHECK(shown == cl.qcvm.cursorhandle, "changed twice behind the console: the default is shown after it closes");
    VID_SetCursorHandle(NULL); VID_UpdateCursor();

    /* failed scale surface allocation or blit must not leave a stale cursor */
    fail_scale_alloc = 1;
    call(4, "cur", 3, 5, 2, 0, 0, 0, 0);
    fail_scale_alloc = 0;
    fail_scale_blit = 1;
    call(4, "cur", 3, 5, 2, 0, 0, 0, 0);
    fail_scale_blit = 0;
    call(4, "cur", 0, 0, 1, 0, 0, 32, 16);

    /* the menu's cursor is its own, and each goes with its VM */
    set(&cls.menu_qcvm, 2, "cur", 0, 0, 0);
    CHECK(shown == cl.qcvm.cursorhandle && live() == 2, "the menu's cursor replaced the game's");
    key_dest = key_menu; VID_UpdateCursor();
    CHECK(shown == cls.menu_qcvm.cursorhandle, "the menu shows another cursor");
    qcvm = &cl.qcvm; PR_ShutdownExtensions(); memset(qcvm, 0, sizeof(*qcvm));
    CHECK(live() == 1 && shown == cls.menu_qcvm.cursorhandle, "a map change leaked the game's cursor");
    qcvm = &cls.menu_qcvm; PR_ShutdownExtensions(); memset(qcvm, 0, sizeof(*qcvm));
    CHECK(live() == 0 && shown == &def, "%d cursors left after both VMs ended", live());
    fflush(stdout);

    if (!failed)
    {   /* beyond the range of an int */
        key_dest = key_game;
        call(4, "cur", 1e30f, -1e30f, 1, 31, 0, 32, 16);
        call(4, "cur", 3, 5, 1e30f, 3, 5, 256, 128);
        call(4, "cur", 3, 5, 1e-30f, 0, 0, 1, 1);
    }
    if (failed) return 1;
    printf("PASS cursor: %d calls\n", calls); return 0;
}
'''}


def description():
    stub = r'''
#pragma once
#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
typedef unsigned char byte;
typedef int qboolean;
#undef true
#undef false
#define true 1
#define false 0
#define q_strcasecmp strcasecmp
#define q_strlcpy(d, s, n) snprintf(d, n, "%s", s)
#define MAXCMDLINE 1024
#define STRINGTEMP_LENGTH 1024
#define CVAR_ARCHIVE 1
#define CVAR_USERDEFINED 2
#define CVAR_SECRET 4
typedef struct cvar_s { const char *name; unsigned flags; } cvar_t;
typedef struct cmd_function_s { void *completion; } cmd_function_t;
typedef struct { FILE *f; } fshandle_t;
int COM_FOpenFile(const char *name, fshandle_t *file, unsigned *path);
#define FS_fread(p, s, n, h) fread(p, s, n, (h)->f)
#define FS_fclose(h) fclose((h)->f)
static inline void Con_Printf(const char *f, ...) { (void)f; }
#define Con_DPrintf Con_Printf
#define Con_Warning Con_Printf
#define PTR_IN_RANGE(p, a, b) ((const char *)(p) >= (const char *)(a) && (const char *)(p) < (const char *)(b))
static inline size_t UTF8_WriteCodePoint(char *dst, size_t n, unsigned c) { (void)n; assert(c < 128); *dst = (char)c; return 1; }
'''
    # the part of descriptions.c before its console commands
    desc = read('descriptions.c')
    desc = desc[:desc.index('/*\n============\nDesc_Describe_f')]
    return {'quakedef.h': stub, 'desc.c': desc, 'json.c': read('json.c'), 'json.h': read('json.h'),
            'jsmn.h': read('jsmn.h'), 'descriptions.h': read('descriptions.h'),
            'test.c': '#include "quakedef.h"\n#include "descriptions.h"\n' + r'''
static union { float f; int i; } retval;
static const char *arg;
static char temp[STRINGTEMP_LENGTH];
#define OFS_RETURN 0
#define OFS_PARM0 1
#define G_STRING(o) arg
#define G_FLOAT(o) retval.f
#define G_INT(o) retval.i
static const char *result;      /* the string QC gets */
static int PR_SetEngineString(const char *s) { result = s; return s ? 1 : 0; }
static int PR_MakeTempString(const char *s) { q_strlcpy(temp, s, sizeof(temp)); return PR_SetEngineString(temp); }
static cvar_t cvars[] = {{"sensitivity", CVAR_ARCHIVE}, {"rcon_password", CVAR_SECRET},
    {"mod_thing", CVAR_USERDEFINED}, {"cl_alwaysrun", 0}};
static cvar_t *Cvar_FindVar(const char *name)
{
    for (size_t i = 0; i < sizeof(cvars) / sizeof(cvars[0]); i++)
        if (!strcasecmp(cvars[i].name, name)) return &cvars[i];
    return NULL;
}
int COM_FOpenFile(const char *name, fshandle_t *file, unsigned *path)
{
    long n; (void)path;
    assert(!strcmp(name, "misc/descriptions.json"));
    if (!(file->f = fopen(getenv("DESCRIPTIONS"), "rb"))) return -1;
    fseek(file->f, 0, SEEK_END); n = ftell(file->f); rewind(file->f);
    return (int)n;
}
''' + function('cvar.c', 'cvar_t *Cvar_FindVarForGamecode (const char *var_name)')
            + function('pr_ext.c', 'static const char *PR_CvarDescription(const char *name)')
            + function('pr_ext.c', 'static void PF_cvar_type(void)')
            + read('pr_ext.c')[read('pr_ext.c').index('static void PF_cvar_description(void)'):
                               read('pr_ext.c').index('static void PF_registercvar(void)')] + r'''
static int failed;
static void check(const char *name, int type, qboolean described)
{
    const char *want = Desc_Long(name);
    arg = name;
    PF_cvar_type(); assert((int)retval.f == type);
    PF_cvar_description(); assert(!!retval.i == described);
    if (described && strcmp(result, want))
    {
        printf("FAIL description: %s has %zu characters, QC gets %zu\n", name, strlen(want), strlen(result));
        failed++;
    }
}
int main(void)
{
    assert(Desc_Count() > 100);
    check("sensitivity", 1|2|8|16, true);
    check("SENSITIVITY", 1|2|8|16, true);
    check("cl_alwaysrun", 1|8|16, true);       /* longer than a temp string */
    assert(strlen(Desc_Long("cl_alwaysrun")) > sizeof(temp) - 1);
    check("mod_thing", 1, false);              /* a mod's own cvar */
    assert(Desc_Long("vid_describemodes"));
    check("vid_describemodes", 0, false);      /* a described command is not a cvar */
    assert(Desc_Long("rcon_password"));
    check("rcon_password", 1|8, false);        /* credentials stay hidden from gamecode */
    check("no_such_cvar", 0, false);
    check("", 0, false);
    /* every shipped description arrives whole, and the flag agrees */
    for (int i = 0; Desc_Get(i, &cvars[3].name, NULL, NULL); i++)
        if (Cvar_FindVar(cvars[3].name) == &cvars[3])   /* not one of the others */
            check(cvars[3].name, 1|8|16, true);
    if (failed) return 1;
    printf("PASS description: 8 names and %d entries\n", Desc_Count()); return 0;
}
'''}


def resolution():
    text = read('gl_vidsdl.c')
    end = text.index('static vid_display_info_t vid_display_info;')
    info = text[text.rindex('typedef struct {', 0, end):end] + 'static vid_display_info_t vid_display_info;\n'
    menu = text.index('typedef struct {\n\tint width,height;')
    signatures = ('static int VID_RefreshRateHz (const SDL_DisplayMode *mode)',
                  'static SDL_DisplayID VID_GetDisplay (void)',
                  'int VID_GetCurrentRefreshRate (void)',
                  'static void VID_UpdateDisplayInfo (SDL_DisplayID display, SDL_DisplayMode **modes, int count)',
                  'static void VID_InitModelist (void)',
                  'static void VID_Menu_Init (void)',
                  'static void VID_EnsureModelist (void)',
                  'void VID_OnDisplayChange (void)',
                  'qboolean VID_GetResolution (int index, int *width, int *height)')
    defines = '\n'.join(l for l in text.splitlines() if l.startswith((
        '#define MAX_MODE_LIST', '#define MAX_BPPS_LIST', '#define MAX_RATES_LIST', '#define DEFAULT_REFRESHRATE')))
    return {'test.c': QC + defines + '\n'
            + text[text.index('typedef struct {'):text.index('typedef enum {')]
            + info + text[menu:text.index('\n/*', menu)] + r'''
static vmode_t modelist[MAX_MODE_LIST];
static int nummodes;
static qboolean modelist_stale = 1;
static struct { int refreshrate; } vid;
static SDL_Window *draw_context;
static SDL_DisplayID window_display;
typedef struct { SDL_DisplayMode desktop, modes[8]; int count; } monitor_t;    /* 0 is no monitor */
static monitor_t monitors[3];
static int queries;
static SDL_DisplayID primary = 1;
SDL_DisplayID SDL_GetPrimaryDisplay(void) { return primary; }
SDL_DisplayID SDL_GetDisplayForWindow(SDL_Window *w) { (void)w; return window_display; }
const SDL_DisplayMode *SDL_GetDesktopDisplayMode(SDL_DisplayID d) { return monitors[d].desktop.w ? &monitors[d].desktop : NULL; }
const SDL_DisplayMode *SDL_GetCurrentDisplayMode(SDL_DisplayID d) { return SDL_GetDesktopDisplayMode(d); }
SDL_DisplayMode **SDL_GetFullscreenDisplayModes(SDL_DisplayID d, int *count)
{
    SDL_DisplayMode **list;
    queries++; *count = 0;
    if (!d) return NULL;
    list = calloc(monitors[d].count + 1, sizeof(*list));
    for (int i = 0; i < monitors[d].count; i++) list[i] = &monitors[d].modes[i];
    *count = monitors[d].count;
    return list;
}
void SDL_free(void *p) { free(p); }
#ifdef __APPLE__
static qboolean VID_GetCocoaNativePixelSize(int *w, int *h) { (void)w; (void)h; return 0; }
#endif
''' + '\n'.join(function('gl_vidsdl.c', s) for s in signatures)
            + function('pr_ext.c', 'static qboolean PR_IndexFromFloat(float v, int limit, int *out)')
            + function('pr_ext.c', 'static void PF_cl_getresolution(void)') + r'''
static SDL_DisplayMode mode(int w, int h, float rate, SDL_PixelFormat format)
{
    SDL_DisplayMode m = {0};
    m.w = w; m.h = h; m.refresh_rate = rate; m.format = format; m.pixel_density = 1;
    return m;
}
static int lookups;
static void expect(float index, int w, int h)
{
    lookups++;
    vm.argc = 1; G_FLOAT(OFS_PARM0) = index;
    G_VECTORSET(OFS_RETURN, 77, 77, 77);
    PF_cl_getresolution();
    if (G_FLOAT(OFS_RETURN) != w || G_FLOAT(OFS_RETURN + 1) != h || G_FLOAT(OFS_RETURN + 2) != !!w)
    {
        printf("FAIL mode %g: got '%g %g %g', want '%d %d %d'\n", index, G_FLOAT(OFS_RETURN),
            G_FLOAT(OFS_RETURN + 1), G_FLOAT(OFS_RETURN + 2), w, h, !!w);
        exit(1);
    }
}
int main(void)
{
    const SDL_PixelFormat x = SDL_PIXELFORMAT_XRGB8888, a = SDL_PIXELFORMAT_ARGB8888;
    /* SDL lists the largest first, a size once per rate and format */
    monitors[1] = (monitor_t){mode(2560, 1440, 144, x), {mode(2560, 1440, 144, x), mode(2560, 1440, 60, x),
        mode(1920, 1080, 144, a), mode(1920, 1080, 144, x), mode(1920, 1080, 60, x), mode(1280, 720, 60, x)}, 6};
    monitors[2] = (monitor_t){mode(1080, 1920, 60, x), {mode(1080, 1920, 60, x), mode(720, 1280, 60, x)}, 2};

    /* before there is a window: the primary monitor */
    expect(-1, 2560, 1440);
    draw_context = (SDL_Window *)&vid; window_display = 1;
    expect(0, 1280, 720); expect(1, 1920, 1080); expect(2, 2560, 1440);
    expect(3, 0, 0); expect(5000, 0, 0); expect(1.9f, 1920, 1080);
    expect(-2, 0, 0); expect(NAN, 0, 0); expect(INFINITY, 0, 0); expect(-INFINITY, 0, 0); expect(1e30f, 0, 0);
    assert(queries == 1);                       /* asking again doesn't enumerate again */

    /* the window moves to a portrait second monitor, and back */
    window_display = 2; VID_OnDisplayChange();
    expect(-1, 1080, 1920); expect(0, 720, 1280); expect(1, 1080, 1920); expect(2, 0, 0);
    window_display = 1; VID_OnDisplayChange();
    expect(-1, 2560, 1440); expect(0, 1280, 720); expect(3, 0, 0);

    /* a desktop resolution change, then a monitor that lists no modes */
    monitors[1].desktop = mode(1920, 1080, 60, x); VID_OnDisplayChange();
    expect(-1, 1920, 1080); expect(2, 2560, 1440);
    monitors[1].count = 0; VID_OnDisplayChange();
    expect(-1, 1920, 1080); expect(0, 0, 0);
    monitors[1].desktop.w = 0; VID_OnDisplayChange();
    expect(-1, 0, 0);

    /* a scaled desktop lists each size at two pixel densities: one entry, in window units */
    monitors[1] = (monitor_t){mode(1512, 982, 120, x), {mode(1512, 982, 120, x), mode(1512, 982, 120, x),
        mode(1512, 982, 59.94f, x), mode(1512, 982, 59.94f, x), mode(1280, 800, 120, x), mode(1280, 800, 120, x)}, 6};
    for (int i = 1; i < 6; i += 2) monitors[1].modes[i].pixel_density = 2;
    monitors[1].desktop.pixel_density = 2; VID_OnDisplayChange();
    expect(-1, 1512, 982); expect(0, 1280, 800); expect(1, 1512, 982); expect(2, 0, 0);

    /* unplugged while a mod walks the list: its loop still ends, then the other monitor's
     * sizes. The last monitor gone gives nothing, and it all comes back */
    expect(0, 1280, 800); window_display = 0; primary = 2; expect(1, 1512, 982); VID_OnDisplayChange();
    expect(2, 0, 0); expect(-1, 1080, 1920); expect(0, 720, 1280);
    primary = 0; VID_OnDisplayChange();
    expect(-1, 0, 0); expect(0, 0, 0);
    primary = 1; VID_OnDisplayChange();
    expect(-1, 1512, 982); expect(0, 1280, 800);
    printf("PASS resolution: %d lookups on 2 monitors\n", lookups); return 0;
}
'''}


def run(name, files):
    with tempfile.TemporaryDirectory(prefix='qssm-qc-') as tmp:
        tmp = Path(tmp)
        for path, text in files.items():
            (tmp / path).write_text(text, encoding='latin-1')
        cmd = [*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11', '-g', '-Wall', '-Wno-unused', '-Wno-misleading-indentation',
               '-fsanitize=address,undefined,float-cast-overflow', '-fno-sanitize-recover=all', '-I', str(tmp),
               '-I', str(ROOT / 'Windows/SDL3/include'), *(str(tmp / f) for f in files if f.endswith('.c')),
               '-lm', '-o', str(tmp / 'test')]
        if subprocess.run(cmd).returncode:
            print('FAIL %s: does not compile' % name)
            return False
        env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0',
                   DESCRIPTIONS=str(ROOT / 'Misc/qssm_pak/misc/descriptions.json'))
        result = subprocess.run([str(tmp / 'test')], env=env)
        if result.returncode:
            print('FAIL %s' % name)
        return not result.returncode


if __name__ == '__main__':
    tests = {'cursor': cursor, 'description': description, 'resolution': resolution}
    names = sys.argv[1:] or list(tests)
    sys.exit(not all([run(name, tests[name]()) for name in names]))
