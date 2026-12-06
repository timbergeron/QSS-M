"""Verify hardening of ericw-tools BSPX lighting loaders and lightgrid sampler.

Run: python3 Misc/stress/test_bspx_lighting.py
Splices the production LIGHTGRID_OCTREE, LMSTYLE/LMSTYLE16, DECOUPLED_LM, and
LMSHIFT helpers from Quake/gl_rlight.c and Quake/gl_model.c and runs them under
ASan/UBSan without needing game data or GL.
"""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
rlight = (ROOT / "Quake/gl_rlight.c").read_text()
model = (ROOT / "Quake/gl_model.c").read_text()
rbrush = (ROOT / "Quake/r_brush.c").read_text()


def extract_function(text, name):
    match = re.search(
        r"^(?:static\s+)?[^\n;]*?\b" + re.escape(name) + r"\s*\([^;]*?\)\s*\{",
        text,
        re.M,
    )
    if not match:
        raise RuntimeError(f"function {name} not found")
    end, depth = match.end(), 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[match.start():end] + "\n"


def extract_block(text, start_marker, end_marker):
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    return text[start:end]


lightgrid_block = (
    extract_block(
        rlight,
        "static unsigned int sv_lightstyle_gen = 1;",
        "/*\n=============================================================================\n\nDYNAMIC LIGHTS BLEND RENDERING",
    )
    + extract_block(
        rlight,
        "typedef struct\n{\n\tvec3_t gridscale;",
        "/*\n=============================================================================\n\nLEGACY LIGHT SAMPLING",
    )
    + extract_block(
        rlight,
        "static void R_LightPointStoreSample",
        "static int RecursiveLightPoint (vec3_t color",
    )
)

rbrush_build_lm = extract_function(rbrush, "R_BuildLightMapImpl")

model_helpers = "".join(
    extract_function(model, name)
    for name in (
        "Mod_LightmapMaxDims",
        "Mod_ClampLMShift",
        "Mod_BSPXStylesPerFace",
        "Mod_DecodeLMStyle16",
        "Mod_ApplyDecoupledLM",
        "Mod_SurfaceLightSamples",
    )
)

source = r'''
#include <assert.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char byte;
typedef int qboolean;
typedef float vec_t;
typedef vec_t vec3_t[3];
typedef vec_t vec4_t[4];
#define true 1
#define false 0
#define countof(a) (sizeof(a) / sizeof((a)[0]))
#define q_min(a, b) ((a) < (b) ? (a) : (b))
#define q_max(a, b) ((a) > (b) ? (a) : (b))
#define VectorCopy(a, b) ((b)[0] = (a)[0], (b)[1] = (a)[1], (b)[2] = (a)[2])
#define VectorSubtract(a, b, c) ((c)[0] = (a)[0] - (b)[0], (c)[1] = (a)[1] - (b)[1], (c)[2] = (a)[2] - (b)[2])
#define VectorScale(in, s, out) ((out)[0] = (in)[0] * (s), (out)[1] = (in)[1] * (s), (out)[2] = (in)[2] * (s))
#define DotProduct(a, b) ((a)[0] * (b)[0] + (a)[1] * (b)[1] + (a)[2] * (b)[2])
#define DoublePrecisionDotProduct(a, b) ((double)(a)[0] * (double)(b)[0] + (double)(a)[1] * (double)(b)[1] + (double)(a)[2] * (double)(b)[2])
static float VectorLength(const vec3_t v) {
    return sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

#define MAX_LIGHTSTYLES 1024
#define MAXLIGHTMAPS 16
#define INVALID_LIGHTSTYLE 0xffffu
#define LMBLOCK_DEFAULT_WIDTH 512
#define LMBLOCK_DEFAULT_HEIGHT 16384
#define MOD_HDRLIGHTING (1u << 24)
#define SURF_DRAWTILED (1u << 5)
#define GL_RGBA 0x1908
#define GL_BGRA 0x80E1
#define GL_RGB10_A2 0x8059
#define GL_RGB9_E5 0x8C3D

static void Sys_Error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(2);
}

static int gl_hardware_maxsize = 4096;
static char loadname[32] = "testmap";
static int d_lightstylevalue[MAX_LIGHTSTYLES];

static int warn_count;
static char last_warning[256];
static void Con_Warning(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last_warning, sizeof(last_warning), fmt, ap);
    va_end(ap);
    warn_count++;
}

static short LittleShort(short value) {
    const uint16_t endian = 1;
    if (*(const byte *)&endian) return value;
    uint16_t u = (uint16_t)value;
    return (short)((u >> 8) | (u << 8));
}
static int LittleLong(int value) {
    const uint16_t endian = 1;
    if (*(const byte *)&endian) return value;
    uint32_t u = (uint32_t)value;
    return (int)((u >> 24) | ((u >> 8) & 0xff00u) |
                 ((u << 8) & 0xff0000u) | (u << 24));
}
static float LittleFloat(float value) {
    union { float f; int i; } u;
    u.f = value;
    u.i = LittleLong(u.i);
    return u.f;
}

typedef struct {
    vec3_t normal;
    float dist;
    byte type;
} mplane_t;
typedef struct mnode_s {
    int contents;
    mplane_t *plane;
    struct mnode_s *children[2];
    unsigned int firstsurface;
    unsigned int numsurfaces;
} mnode_t;
typedef struct {
    mplane_t *plane;
    int flags;
    short extents[2];
    vec4_t lmvecs[2];
    float lmvecscale[2];
    int dlightframe;
    qboolean cached_dlight;
    unsigned short styles[MAXLIGHTMAPS];
    int cached_light[MAXLIGHTMAPS];
    void *samples;
} msurface_t;
typedef struct {
    void *lightgrid;
    byte *lightdata;
    unsigned int flags;
    msurface_t *surfaces;
    int numsurfaces;
} qmodel_t;
typedef struct {
    qboolean valid;
    int surfindex;
    int ds, dt;
    double dsfrac, dtfrac;
    vec3_t lightspot;
} aliaslight_sample_t;
typedef struct { qmodel_t *worldmodel; } client_state_t;
static client_state_t cl;
static vec3_t lightspot;
typedef struct { int unused; } entity_t;
typedef struct { int unused; } dlight_t;
static void R_AddDynamicLights(qmodel_t *m, msurface_t *s, unsigned *bl, entity_t *e, dlight_t *l, const int *ls) {
    (void)m; (void)s; (void)bl; (void)e; (void)l; (void)ls;
}
struct decoupled_lm_info_s {
    unsigned short lmsize[2];
    unsigned int lmoffset;
    vec4_t lmvecs[2];
};

/* Simple hunk stub that tracks mark/rewind to detect leaks on rejection. */
static byte hunk_mem[1024 * 1024];
static int hunk_used;
static int Hunk_LowMark(void) { return hunk_used; }
static void Hunk_FreeToLowMark(int mark) { hunk_used = mark; }
static void *Hunk_AllocName(int size, const char *name) {
    int aligned = (size + 15) & ~15;
    (void)name;
    assert(aligned >= 0 && hunk_used + aligned <= (int)sizeof(hunk_mem));
    void *ptr = hunk_mem + hunk_used;
    memset(ptr, 0, (size_t)size);
    hunk_used += aligned;
    return ptr;
}

static int alloc_calls, fail_alloc_at;
static void *test_malloc(size_t n) {
    if (++alloc_calls == fail_alloc_at) return NULL;
    return malloc(n);
}
static void *test_calloc(size_t c, size_t n) {
    if (++alloc_calls == fail_alloc_at) return NULL;
    return calloc(c, n);
}
#define malloc test_malloc
#define calloc test_calloc
''' + lightgrid_block + model_helpers + rbrush_build_lm + r'''
#undef malloc
#undef calloc

/* Builder for synthetic LIGHTGRID_OCTREE binary lumps. */
typedef struct {
    byte data[4096];
    size_t len;
} lgbuf_t;

static void lg_u8(lgbuf_t *b, byte v) { b->data[b->len++] = v; }
static void lg_u32(lgbuf_t *b, uint32_t v) {
    b->data[b->len++] = (byte)(v & 0xff);
    b->data[b->len++] = (byte)((v >> 8) & 0xff);
    b->data[b->len++] = (byte)((v >> 16) & 0xff);
    b->data[b->len++] = (byte)((v >> 24) & 0xff);
}
static void lg_i32(lgbuf_t *b, int32_t v) { lg_u32(b, (uint32_t)v); }
static void lg_f32(lgbuf_t *b, float v) {
    union { float f; uint32_t u; } u;
    u.f = v;
    lg_u32(b, u.u);
}

static lgbuf_t make_basic_lg(uint32_t rootnode, uint32_t child0, uint32_t child1) {
    lgbuf_t b = {0};
    lg_f32(&b, 16.0f); lg_f32(&b, 16.0f); lg_f32(&b, 16.0f); /* step */
    lg_i32(&b, 4); lg_i32(&b, 4); lg_i32(&b, 4);             /* size */
    lg_f32(&b, 0.0f); lg_f32(&b, 0.0f); lg_f32(&b, 0.0f);    /* mins */
    lg_u8(&b, 1);                                             /* numstyles */
    lg_u32(&b, rootnode);
    lg_u32(&b, 2);                                            /* numnodes */
    /* node 0 */
    lg_i32(&b, 2); lg_i32(&b, 2); lg_i32(&b, 2);
    for (int c = 0; c < 8; c++) lg_u32(&b, c == 0 ? child0 : LGNODE_MISSING);
    /* node 1 */
    lg_i32(&b, 1); lg_i32(&b, 1); lg_i32(&b, 1);
    for (int c = 0; c < 8; c++) lg_u32(&b, child1);
    /* 1 leaf at mins (1, 1, 1), size (1, 1, 1) */
    lg_u32(&b, 1);
    lg_i32(&b, 1); lg_i32(&b, 1); lg_i32(&b, 1);
    lg_i32(&b, 1); lg_i32(&b, 1); lg_i32(&b, 1);
    /* 1 sample with 5 styles (tests >4 style skipping) */
    lg_u8(&b, 5);
    lg_u8(&b, 0); lg_u8(&b, 100); lg_u8(&b, 150); lg_u8(&b, 200);
    lg_u8(&b, 1); lg_u8(&b, 10);  lg_u8(&b, 20);  lg_u8(&b, 30);
    lg_u8(&b, 2); lg_u8(&b, 0);   lg_u8(&b, 0);   lg_u8(&b, 0);
    lg_u8(&b, 3); lg_u8(&b, 0);   lg_u8(&b, 0);   lg_u8(&b, 0);
    lg_u8(&b, 4); lg_u8(&b, 99);  lg_u8(&b, 99);  lg_u8(&b, 99);
    return b;
}

static int checks;
#define CHECK(cond) do { checks++; if (!(cond)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); exit(1); } } while (0)

static void test_lightgrid(void) {
    qmodel_t m;
    vec3_t out;
    int mark;

    for (int i = 0; i < MAX_LIGHTSTYLES; i++) d_lightstylevalue[i] = 256;

    /* Valid 2-node octree with leaf at (1,1,1) */
    lgbuf_t ok = make_basic_lg(0, 1, LGNODE_LEAF | 0);
    hunk_used = 0;
    BSPX_LightGridLoad(&m, ok.data, ok.len);
    CHECK(m.lightgrid != NULL);
    /* Exact sample at (16, 16, 16) -> tile (1, 1, 1): style 0 + style 1 = (110, 170, 230) */
    vec3_t p_hit = {16.0f, 16.0f, 16.0f};
    CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_hit, out) == true);
    CHECK(fabsf(out[0] - 110.0f) < 0.5f && fabsf(out[1] - 170.0f) < 0.5f && fabsf(out[2] - 230.0f) < 0.5f);
    /* Point below leaf->mins (negative lx/ly/lz): used to read before leaf->rgbvalues! */
    vec3_t p_neg = {-64.0f, -64.0f, -64.0f};
    CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_neg, out) == false);
    /* Boundary point straddling leaf->mins (0, 0, 0) and (1, 1, 1) */
    vec3_t p_edge = {8.0f, 8.0f, 8.0f};
    CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_edge, out) == true);
    /* Extreme / non-finite points must not trigger float->int UB */
    vec3_t p_nan = {NAN, 0.0f, 0.0f};
    vec3_t p_inf = {INFINITY, -INFINITY, 0.0f};
    vec3_t p_huge = {1e25f, -1e25f, 0.0f};
    CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_nan, out) == false);
    CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_inf, out) == false);
    CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_huge, out) == false);

    /* Truncation & trailing junk rejected without leaking hunk */
    mark = hunk_used;
    BSPX_LightGridLoad(&m, ok.data, ok.len - 1);
    CHECK(m.lightgrid == NULL && hunk_used == mark);
    ok.data[ok.len] = 0;
    BSPX_LightGridLoad(&m, ok.data, ok.len + 1);
    CHECK(m.lightgrid == NULL && hunk_used == mark);
    BSPX_LightGridLoad(&m, ok.data, 0);
    CHECK(m.lightgrid == NULL && hunk_used == mark);

    /* Bad step (0, negative, NaN) */
    float bad_steps[] = {0.0f, -16.0f, NAN, INFINITY};
    for (size_t i = 0; i < countof(bad_steps); i++) {
        lgbuf_t b = make_basic_lg(0, 1, LGNODE_LEAF | 0);
        union { float f; uint32_t u; } u = { .f = bad_steps[i] };
        memcpy(b.data, &u.u, 4);
        mark = hunk_used;
        BSPX_LightGridLoad(&m, b.data, b.len);
        CHECK(m.lightgrid == NULL && hunk_used == mark);
    }

    /* Octree cycles & invalid node/leaf refs */
    lgbuf_t self_cycle = make_basic_lg(0, 0, LGNODE_LEAF | 0);
    mark = hunk_used;
    BSPX_LightGridLoad(&m, self_cycle.data, self_cycle.len);
    CHECK(m.lightgrid == NULL && hunk_used == mark);

    lgbuf_t two_cycle = make_basic_lg(0, 1, 0);
    mark = hunk_used;
    BSPX_LightGridLoad(&m, two_cycle.data, two_cycle.len);
    CHECK(m.lightgrid == NULL && hunk_used == mark);

    lgbuf_t bad_node = make_basic_lg(0, 99, LGNODE_LEAF | 0);
    mark = hunk_used;
    BSPX_LightGridLoad(&m, bad_node.data, bad_node.len);
    CHECK(m.lightgrid == NULL && hunk_used == mark);

    lgbuf_t bad_leaf = make_basic_lg(0, 1, LGNODE_LEAF | 1);
    mark = hunk_used;
    BSPX_LightGridLoad(&m, bad_leaf.data, bad_leaf.len);
    CHECK(m.lightgrid == NULL && hunk_used == mark);

    lgbuf_t both_bits = make_basic_lg(0, 1, LGNODE_LEAF | LGNODE_MISSING);
    mark = hunk_used;
    BSPX_LightGridLoad(&m, both_bits.data, both_bits.len);
    CHECK(m.lightgrid == NULL && hunk_used == mark);

    lgbuf_t bad_root = make_basic_lg(99, 1, LGNODE_LEAF | 0);
    mark = hunk_used;
    BSPX_LightGridLoad(&m, bad_root.data, bad_root.len);
    CHECK(m.lightgrid == NULL && hunk_used == mark);

    /* Tree validation OOM fails closed and frees hunk */
    for (int fail = 1; fail <= 2; fail++) {
        lgbuf_t b = make_basic_lg(0, 1, LGNODE_LEAF | 0);
        mark = hunk_used;
        alloc_calls = 0; fail_alloc_at = fail;
        BSPX_LightGridLoad(&m, b.data, b.len);
        fail_alloc_at = 0;
        CHECK(m.lightgrid == NULL && hunk_used == mark);
    }

    /* Occluded (s == 0xff), dark (s == 0), and style-255 sentinel samples (matching ericw-tools writer) */
    {
        lgbuf_t b = {0};
        lg_f32(&b, 16.0f); lg_f32(&b, 16.0f); lg_f32(&b, 16.0f);
        lg_i32(&b, 4); lg_i32(&b, 1); lg_i32(&b, 1);
        lg_f32(&b, 0.0f); lg_f32(&b, 0.0f); lg_f32(&b, 0.0f);
        lg_u8(&b, 1);
        lg_u32(&b, LGNODE_LEAF | 0);
        lg_u32(&b, 0); /* 0 nodes */
        lg_u32(&b, 1); /* 1 leaf at (0,0,0), size (4,1,1) */
        lg_i32(&b, 0); lg_i32(&b, 0); lg_i32(&b, 0);
        lg_i32(&b, 4); lg_i32(&b, 1); lg_i32(&b, 1);
        lg_u8(&b, 0xff); /* [0]: occluded */
        lg_u8(&b, 0);    /* [1]: valid dark */
        lg_u8(&b, 1); lg_u8(&b, 255); lg_u8(&b, 10); lg_u8(&b, 20); lg_u8(&b, 30); /* [2]: non-occluded, style 255 */
        lg_u8(&b, 2);
        lg_u8(&b, 255); lg_u8(&b, 10); lg_u8(&b, 20); lg_u8(&b, 30);
        lg_u8(&b, 0);   lg_u8(&b, 80); lg_u8(&b, 120); lg_u8(&b, 160); /* [3]: style 255 followed by style 0 */
        BSPX_LightGridLoad(&m, b.data, b.len);
        CHECK(m.lightgrid != NULL);
        vec3_t p_occ = {0.0f, 0.0f, 0.0f};
        vec3_t p_dark = {16.0f, 0.0f, 0.0f};
        vec3_t p_s255 = {32.0f, 0.0f, 0.0f};
        vec3_t p_s255_and_0 = {48.0f, 0.0f, 0.0f};
        vec3_t p_blend = {40.0f, 0.0f, 0.0f}; /* midpoint between [2]={0,0,0} and [3]={80,120,160} */
        CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_occ, out) == false);
        CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_dark, out) == true);
        CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f);
        /* Style 255 is a valid index in d_lightstylevalue[1024] and contributes its RGB! */
        CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_s255, out) == true);
        CHECK(fabsf(out[0] - 10.0f) < 0.5f && fabsf(out[1] - 20.0f) < 0.5f && fabsf(out[2] - 30.0f) < 0.5f);
        CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_s255_and_0, out) == true);
        CHECK(fabsf(out[0] - 90.0f) < 0.5f && fabsf(out[1] - 140.0f) < 0.5f && fabsf(out[2] - 190.0f) < 0.5f);
        /* Single-weighted trilinear check: 0.5*[2](10,20,30) + 0.5*[3](90,140,190) = (50, 80, 110) */
        CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_blend, out) == true);
        CHECK(fabsf(out[0] - 50.0f) < 0.5f && fabsf(out[1] - 80.0f) < 0.5f && fabsf(out[2] - 110.0f) < 0.5f);

        /* Dedicated server lightstyle evaluation caches per tick and invalidates on style change */
        const char *sv_styles[MAX_LIGHTSTYLES] = {0};
        sv_styles[0] = "az"; /* frame 0 -> 'a' (0), frame 1 -> 'z' (25*22 = 550) */
        sv_styles[255] = "a"; /* frame 0 -> 0 */
        memset(d_lightstylevalue, 0, sizeof(d_lightstylevalue));
        R_InvalidateServerLightstyles();
        R_AnimateServerLight(sv_styles, 0.0);
        CHECK(d_lightstylevalue[0] == 0 && d_lightstylevalue[1] == 256 && d_lightstylevalue[255] == 0);
        CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_s255_and_0, out) == true);
        CHECK(out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f);
        /* Same tick without invalidation uses cached table (does not overwrite our sentinel) */
        d_lightstylevalue[7] = 12345;
        R_AnimateServerLight(sv_styles, 0.05);
        CHECK(d_lightstylevalue[7] == 12345);
        /* Next animation tick recomputes */
        R_AnimateServerLight(sv_styles, 0.1);
        CHECK(d_lightstylevalue[0] == 550 && d_lightstylevalue[7] == 256);
        CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_s255_and_0, out) == true);
        CHECK(fabsf(out[0] - (80.0f * 550.0f / 256.0f)) < 1.0f);
        /* Explicit invalidation within same tick recomputes updated string */
        sv_styles[255] = "m"; /* 12*22 = 264 */
        R_InvalidateServerLightstyles();
        R_AnimateServerLight(sv_styles, 0.1);
        CHECK(d_lightstylevalue[255] == 264);
        for (int i = 0; i < MAX_LIGHTSTYLES; i++) d_lightstylevalue[i] = 256;
    }

    /* Missing rootnode is valid and reports miss (triggers fallback) */
    lgbuf_t missing_root = make_basic_lg(LGNODE_MISSING, 1, LGNODE_LEAF | 0);
    BSPX_LightGridLoad(&m, missing_root.data, missing_root.len);
    CHECK(m.lightgrid != NULL);
    CHECK(BSPX_LightGridValue((bspxlightgrid_t *)m.lightgrid, p_hit, out) == false);

    /* Overflowing numnodes / leaf dimensions */
    {
        lgbuf_t b = {0};
        lg_f32(&b, 16.0f); lg_f32(&b, 16.0f); lg_f32(&b, 16.0f);
        lg_i32(&b, 4); lg_i32(&b, 4); lg_i32(&b, 4);
        lg_f32(&b, 0.0f); lg_f32(&b, 0.0f); lg_f32(&b, 0.0f);
        lg_u8(&b, 1);
        lg_u32(&b, LGNODE_MISSING);
        lg_u32(&b, 0xffffffffu); /* huge numnodes */
        mark = hunk_used;
        BSPX_LightGridLoad(&m, b.data, b.len);
        CHECK(m.lightgrid == NULL && hunk_used == mark);
    }
    {
        lgbuf_t b = {0};
        lg_f32(&b, 16.0f); lg_f32(&b, 16.0f); lg_f32(&b, 16.0f);
        lg_i32(&b, 4); lg_i32(&b, 4); lg_i32(&b, 4);
        lg_f32(&b, 0.0f); lg_f32(&b, 0.0f); lg_f32(&b, 0.0f);
        lg_u8(&b, 1);
        lg_u32(&b, LGNODE_LEAF | 0);
        lg_u32(&b, 0); /* 0 nodes */
        lg_u32(&b, 1); /* 1 leaf */
        lg_i32(&b, 0); lg_i32(&b, 0); lg_i32(&b, 0);
        lg_i32(&b, 0x10000); lg_i32(&b, 0x10000); lg_i32(&b, 2); /* 32-bit mul wraps to 0! */
        mark = hunk_used;
        BSPX_LightGridLoad(&m, b.data, b.len);
        CHECK(m.lightgrid == NULL && hunk_used == mark);
    }
    {
        lgbuf_t b = {0};
        lg_f32(&b, 16.0f); lg_f32(&b, 16.0f); lg_f32(&b, 16.0f);
        lg_i32(&b, 4); lg_i32(&b, 4); lg_i32(&b, 4);
        lg_f32(&b, 0.0f); lg_f32(&b, 0.0f); lg_f32(&b, 0.0f);
        lg_u8(&b, 1);
        lg_u32(&b, LGNODE_LEAF | 0);
        lg_u32(&b, 0);
        lg_u32(&b, 1);
        lg_i32(&b, 0); lg_i32(&b, 0); lg_i32(&b, 0);
        lg_i32(&b, -1); lg_i32(&b, 1); lg_i32(&b, 1); /* negative leaf size */
        mark = hunk_used;
        BSPX_LightGridLoad(&m, b.data, b.len);
        CHECK(m.lightgrid == NULL && hunk_used == mark);
    }
}

static void test_lmstyle_and_lmshift(void) {
    /* LMSTYLE / LMSTYLE16 stylesperface stride validation (> MAXLIGHTMAPS allowed like FTEQW; caller caps copy) */
    CHECK(Mod_BSPXStylesPerFace(0, 1, 10) == 0);
    CHECK(Mod_BSPXStylesPerFace(-16, 1, 10) == 0);
    CHECK(Mod_BSPXStylesPerFace(10 * 4, 1, 10) == 4);
    CHECK(Mod_BSPXStylesPerFace(10 * 16, 1, 10) == 16);
    CHECK(Mod_BSPXStylesPerFace(10 * 17, 1, 10) == 17);
    CHECK(Mod_BSPXStylesPerFace(10 * 4 + 1, 1, 10) == 0);
    CHECK(Mod_BSPXStylesPerFace(10 * 16 * 2, 2, 10) == 16);
    CHECK(Mod_BSPXStylesPerFace(10 * 20 * 2, 2, 10) == 20);

    /* LMSTYLE16 bounds */
    CHECK(Mod_DecodeLMStyle16(0) == 0);
    CHECK(Mod_DecodeLMStyle16(MAX_LIGHTSTYLES - 1) == MAX_LIGHTSTYLES - 1);
    CHECK(Mod_DecodeLMStyle16(MAX_LIGHTSTYLES) == INVALID_LIGHTSTYLE);
    CHECK(Mod_DecodeLMStyle16(50000) == INVALID_LIGHTSTYLE);
    CHECK(Mod_DecodeLMStyle16(0xffffu) == INVALID_LIGHTSTYLE);

    /* LMSHIFT bounds (no 1<<shift UB) */
    CHECK(Mod_ClampLMShift(0, 4) == 0);
    CHECK(Mod_ClampLMShift(4, 4) == 4);
    CHECK(Mod_ClampLMShift(16, 4) == 16);
    CHECK(Mod_ClampLMShift(-1, 4) == 4);
    CHECK(Mod_ClampLMShift(17, 4) == 4);
    CHECK(Mod_ClampLMShift(31, 4) == 4);
    CHECK(Mod_ClampLMShift(255, 4) == 4);
}

static void test_decoupled_lm_and_samples(void) {
    msurface_t surf;
    struct decoupled_lm_info_s in;
    int lofs;
    byte fake_light[1024];

    /* Dedicated server (gl_hardware_maxsize == 0) must not clamp valid faces or warn */
    gl_hardware_maxsize = 0;
    warn_count = 0;
    memset(&surf, 0, sizeof(surf));
    memset(&in, 0, sizeof(in));
    in.lmsize[0] = 17; in.lmsize[1] = 9;
    in.lmoffset = 10;
    in.lmvecs[0][0] = 0.0625f;
    in.lmvecs[1][1] = 0.0625f;
    Mod_ApplyDecoupledLM(&surf, &in, "maps/dm3.bsp", &lofs);
    CHECK(warn_count == 0);
    CHECK(surf.extents[0] == 16 && surf.extents[1] == 8);
    CHECK(lofs == 10);
    CHECK(fabsf(surf.lmvecscale[0] - 16.0f) < 0.001f);
    CHECK(fabsf(surf.lmvecscale[1] - 16.0f) < 0.001f);

    /* Unlit ericw-tools face (0x0 lmsize, zero lmvecs): no negative extents, no +Inf, no warning */
    warn_count = 0;
    memset(&in, 0, sizeof(in));
    in.lmsize[0] = 0; in.lmsize[1] = 0;
    in.lmoffset = 0xffffffffu;
    Mod_ApplyDecoupledLM(&surf, &in, "maps/dm3.bsp", &lofs);
    CHECK(warn_count == 0);
    CHECK(surf.extents[0] == 0 && surf.extents[1] == 0);
    CHECK(lofs == -1);
    CHECK(surf.lmvecscale[0] == 0.0f && surf.lmvecscale[1] == 0.0f);

    /* Oversized extents > 32767 (would wrap negative if narrowed to short first!) */
    gl_hardware_maxsize = 4096;
    warn_count = 0;
    memset(&in, 0, sizeof(in));
    in.lmsize[0] = 40000; in.lmsize[1] = 40000;
    in.lmoffset = 0;
    Mod_ApplyDecoupledLM(&surf, &in, "maps/wrap_ext.bsp", &lofs);
    CHECK(warn_count == 1 && strstr(last_warning, "maps/wrap_ext.bsp") != NULL);
    CHECK(surf.extents[0] == 1 && surf.extents[1] == 1);
    CHECK(lofs == -1);

    /* Non-finite lmvecs (including offset [3]) and subnormal reciprocal overflow */
    warn_count = 0;
    memset(&in, 0, sizeof(in));
    in.lmsize[0] = 17; in.lmsize[1] = 9;
    in.lmoffset = 0;
    in.lmvecs[0][0] = 0.0625f;
    in.lmvecs[0][3] = NAN;
    in.lmvecs[1][1] = 0.0625f;
    Mod_ApplyDecoupledLM(&surf, &in, "maps/nan_lmvec.bsp", &lofs);
    CHECK(warn_count == 1 && strstr(last_warning, "maps/nan_lmvec.bsp") != NULL);
    CHECK(surf.extents[0] == 0 && surf.extents[1] == 0 && lofs == -1);
    CHECK(surf.lmvecs[0][3] == 0.0f && surf.lmvecscale[0] == 0.0f && surf.lmvecscale[1] == 0.0f);

    warn_count = 0;
    memset(&in, 0, sizeof(in));
    in.lmsize[0] = 17; in.lmsize[1] = 9;
    in.lmoffset = 0;
    in.lmvecs[0][0] = 1e-40f; /* subnormal whose reciprocal overflows to +Inf */
    in.lmvecs[1][1] = 0.0625f;
    Mod_ApplyDecoupledLM(&surf, &in, "maps/subnormal.bsp", &lofs);
    CHECK(warn_count == 0);
    CHECK(isfinite(surf.lmvecscale[0]) && surf.lmvecscale[0] == 0.0f);

    /* Zero-sized decoupled face above a lit floor must NOT obstruct light traces */
    {
        mplane_t planes[2] = {
            { {0.0f, 0.0f, 1.0f}, 64.0f, 2 }, /* z = 64: zero-sized decoupled face */
            { {0.0f, 0.0f, 1.0f},  0.0f, 2 }, /* z = 0: lit floor */
        };
        mnode_t leaf_empty = { -1, NULL, {NULL, NULL}, 0, 0 };
        mnode_t node_floor = { 0, &planes[1], {&leaf_empty, &leaf_empty}, 1, 1 };
        mnode_t node_top   = { 0, &planes[0], {&leaf_empty, &node_floor}, 0, 1 };
        byte floor_samples[4 * 3] = {
            100, 120, 140,  100, 120, 140,
            100, 120, 140,  100, 120, 140,
        };
        msurface_t surfs[2];
        memset(surfs, 0, sizeof(surfs));
        /* surf[0]: 0x0 decoupled face at z = 64 */
        surfs[0].plane = &planes[0];
        memset(&in, 0, sizeof(in));
        in.lmsize[0] = 0; in.lmsize[1] = 0; in.lmoffset = 0xffffffffu;
        Mod_ApplyDecoupledLM(&surfs[0], &in, "maps/dec_trace.bsp", &lofs);
        surfs[0].samples = NULL;
        /* surf[1]: lit floor at z = 0 covering [0..16, 0..16] */
        surfs[1].plane = &planes[1];
        surfs[1].extents[0] = 1; surfs[1].extents[1] = 1;
        surfs[1].lmvecs[0][0] = 0.0625f; surfs[1].lmvecs[1][1] = 0.0625f;
        surfs[1].lmvecscale[0] = 16.0f; surfs[1].lmvecscale[1] = 16.0f;
        surfs[1].samples = floor_samples;
        surfs[1].styles[0] = 0;
        for (int s = 1; s < MAXLIGHTMAPS; s++) surfs[1].styles[s] = INVALID_LIGHTSTYLE;

        qmodel_t wm = {0};
        wm.lightdata = floor_samples;
        wm.surfaces = surfs;
        wm.numsurfaces = 2;
        cl.worldmodel = &wm;

        vec3_t start = {8.0f, 8.0f, 128.0f};
        vec3_t end   = {8.0f, 8.0f, -128.0f};
        vec3_t col   = {0.0f, 0.0f, 0.0f};
        float maxdist = 8192.0f;
        int hit = RecursiveLightPointSample(col, &node_top, start, start, end, &maxdist, NULL);
        CHECK(hit == true);
        CHECK(maxdist == 8192.0f); /* zero-sized face at z=64 did NOT clamp maxdist to 72! */
        CHECK(fabsf(col[0] - 100.0f) < 1.0f && fabsf(col[1] - 120.0f) < 1.0f && fabsf(col[2] - 140.0f) < 1.0f);
        cl.worldmodel = NULL;
    }

    /* Large lightmap build (512x512 -> 3 MiB scratch) must use heap without overflowing stack */
    {
        qmodel_t bm = {0};
        msurface_t bigsurf = {0};
        const int w = 512, h = 512;
        byte *samples = (byte *)calloc((size_t)w * (size_t)h * 3, 1);
        byte *dest = (byte *)calloc((size_t)w * (size_t)h * 4, 1);
        CHECK(samples != NULL && dest != NULL);
        samples[0] = 64; samples[1] = 32; samples[2] = 16;
        bm.lightdata = samples;
        bigsurf.extents[0] = (short)(w - 1);
        bigsurf.extents[1] = (short)(h - 1);
        bigsurf.samples = samples;
        bigsurf.styles[0] = 0;
        for (int s = 1; s < MAXLIGHTMAPS; s++) bigsurf.styles[s] = INVALID_LIGHTSTYLE;
        R_BuildLightMapImpl(&bm, &bigsurf, dest, w * 4, NULL, 1, NULL, GL_RGBA, 1, false, 0, d_lightstylevalue);
        CHECK(dest[0] == 64 && dest[1] == 32 && dest[2] == 16 && dest[3] == 255);
        free(samples);
        free(dest);
    }

    /* Oversized extents: warns with model name (not uninitialized scalebuf) and disables samples */
    gl_hardware_maxsize = 4096;
    warn_count = 0;
    memset(&in, 0, sizeof(in));
    in.lmsize[0] = 600; in.lmsize[1] = 600;
    in.lmoffset = 0;
    Mod_ApplyDecoupledLM(&surf, &in, "maps/bad_ext.bsp", &lofs);
    CHECK(warn_count == 1 && strstr(last_warning, "maps/bad_ext.bsp") != NULL);
    CHECK(surf.extents[0] == 1 && surf.extents[1] == 1);
    CHECK(lofs == -1);

    /* Sample range bounds & 32-bit overflow protection */
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, 0, 1, 9, 9, false) == fake_light);
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, 1, 1, 9, 9, false) == NULL); /* 1 + 100 > 100 */
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, 10, 1, 1, 1, true) == fake_light + 40);
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, 10, 1, 1, 1, false) == fake_light + 30);
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, -1, 1, 1, 1, false) == NULL);
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, 0, 1, -1, 1, false) == NULL);
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, INT_MAX, 1, 0, 0, false) == NULL);
    CHECK(Mod_SurfaceLightSamples(fake_light, 100, 0, 16, 65535, 65535, false) == NULL); /* would overflow int */
}

int main(void) {
    test_lightgrid();
    test_lmstyle_and_lmshift();
    test_decoupled_lm_and_samples();
    printf("PASS: %d BSPX lighting/lightgrid hardening checks\n", checks);
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-bspx-light-") as temporary:
    work = Path(temporary)
    (work / "test.c").write_text(source)
    compiler = shlex.split(os.environ.get("CC", "cl" if os.name == "nt" else "cc"))
    binary = work / ("test.exe" if os.name == "nt" else "test")
    command = (
        [*compiler, "/nologo", "/std:c11", "/W3", "/O2", "test.c", f"/Fe:{binary}"]
        if Path(compiler[0]).stem.lower() == "cl"
        else [
            *compiler, "-std=c99", "-Wall", "-Wextra", "-O1", "-g",
            "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
            "test.c", "-lm", "-o", str(binary),
        ]
    )
    subprocess.run(command, cwd=work, check=True)
    subprocess.run([str(binary)], check=True, timeout=20)
