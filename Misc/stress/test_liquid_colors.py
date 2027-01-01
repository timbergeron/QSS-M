#!/usr/bin/env python3
"""Check liquid colors: read from textures, matched to pools, shared by fog and tint.

Runs the real code from gl_model.c, view.c and gl_fog.c without SDL or game data.
Pools are random grids cut into random BSP trees, compared with a flood fill.
"""

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

QUAKE = Path(__file__).resolve().parents[2] / 'Quake'
model = (QUAKE / 'gl_model.c').read_text()
view = (QUAKE / 'view.c').read_text()
fog = (QUAKE / 'gl_fog.c').read_text()


def between(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)] + '\n'


def function(text, signature):
    begin = text.index(signature)
    return text[begin:text.index('\n}', begin) + 2] + '\n'


source = r'''
#include <assert.h>
#include <float.h>
#include <time.h>
#include "q_stdinc.h"
#define QUAKE_GAME
#define MAX_DLIGHTS 64
#define MAX_QPATH 64
typedef unsigned int GLuint;
#include "bspfile.h"
#include "mathlib.h"
#include "cvar.h"
typedef struct efrag_s efrag_t;
typedef struct cache_user_s { void *data; } cache_user_t;
#include "modelgen.h"
#include "spritegn.h"
#include "gl_model.h"
enum srcformat {SRC_INDEXED, SRC_LIGHTMAP, SRC_RGBA, SRC_EXTERNAL, SRC_FIRSTCOMPRESSED};
#define VectorSet(r,x,y,z) do { (r)[0] = x; (r)[1] = y; (r)[2] = z; } while (0)

typedef struct { int destcolor[3]; int percent; } cshift_t;
enum { CSHIFT_CONTENTS, NUM_CSHIFTS };
static struct { qmodel_t *worldmodel; double time; cshift_t cshifts[NUM_CSHIFTS]; } cl;
static cshift_t cshift_empty = { {130,80,50}, 0 }, cshift_water, cshift_slime, cshift_lava;
static cvar_t gl_cshift_contents_auto;
static qboolean r_powcam_drawing, skyroom_drawing;
static int host_framecount;
static double host_frametime = 0.05;
static qmodel_t *loadmodel;
unsigned int d_8to24table[256];

#define q_min(a, b) (((a) < (b)) ? (a) : (b))
#define q_max(a, b) (((a) > (b)) ? (a) : (b))
#define CLAMP(lo, x, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define bound(lo, x, hi) CLAMP(lo, x, hi)
#define CPE_ALLOWTRUNC 1
static char com_token[4096];
static const char *COM_Parse (const char *p)
{
    char *out = com_token;
    while (*p == ' ' || *p == '\n') p++;
    if (!*p) return NULL;
    if (*p == '"') { p++; while (*p && *p != '"') *out++ = *p++; if (*p) p++; }
    else while (*p && *p != ' ' && *p != '\n') *out++ = *p++;
    *out = 0;
    return p;
}
#define COM_ParseEx(p, mode) COM_Parse(p)
#define Con_Printf(...) ((void)0)
#define Con_DWarning(...) (gave_up = true)
static qboolean gave_up;
#define Con_AddToTabList(...) ((void)0)
static int cmd_argc; static const char *cmd_argv[8];
static int Cmd_Argc (void) { return cmd_argc; }
static const char *Cmd_Argv (int i) { return cmd_argv[i]; }
static int MSG_ReadByte (void) { return 0; }
static int MSG_ReadShort (void) { return 0; }
'''
source += function((QUAKE / 'mathlib.c').read_text(), 'vec_t VectorLength(')
source += function((QUAKE / 'mathlib.c').read_text(), 'float VectorNormalize (')
source += function((QUAKE / 'mathlib.c').read_text(), 'void VectorScale (')
source += function((QUAKE / 'mathlib.c').read_text(), 'void CrossProduct (')
source += '#define q_strlcpy(d, s, n) snprintf(d, n, "%s", s)\n#define Q_atof atof\n'
source += '#define q_strncasecmp strncasecmp\n#define q_snprintf snprintf\n'
source += between(model, 'static texliquid_t Mod_TextureLiquidType', 'static qboolean Mod_IsGrassGreenPixel')
source += between(model, '#define MAX_LIQUID_WINDING', 'void Mod_CheckWaterVis')
# a variable, so the broken map can give up sooner
source, capped = re.subn(r'#define MAX_LIQUID_WORK\s+(\d+)', r'static int max_liquid_work = \1;\n#define MAX_LIQUID_WORK max_liquid_work', source)
assert capped == 1
source += between(view, 'static qboolean CShift_GetTextureLiquidColor', '/*\n=============\nCShift_ParseWorldspawn')
source += function(view, 'void CShift_ParseWorldspawn')
source += function(view, 'void V_SetContentsColor')
source += between(fog, '#define DEFAULT_DENSITY', '/*\n=============\nFog_GetGlobalDensity')
source += r'''
/* ---- colors ---- */

static byte pixels[256 * 256 * 4];

static texture_t detect (const char *name, enum srcformat fmt, int w, int h)
{
    texture_t tx;
    memset (&tx, 0, sizeof(tx));
    snprintf (tx.name, sizeof(tx.name), "%s", name);
    Mod_DetectLiquidTexture (&tx, fmt, pixels, w, h);
    return tx;
}

static void palette (int index, int r, int g, int b)
{
    byte *p = (byte *)&d_8to24table[index];
    p[0] = r; p[1] = g; p[2] = b; p[3] = 255;
}

/* r > g > b in the same proportion as the source color, within rounding */
static void same_hue (const texture_t *tx, int r, int g, int b)
{
    float peak = q_max (r, q_max (g, b)), got = q_max (tx->liquid_color[0], q_max (tx->liquid_color[1], tx->liquid_color[2]));
    assert (tx->liquid_color_valid);
    assert (fabs (tx->liquid_color[0] / got - r / peak) < 0.08);
    assert (fabs (tx->liquid_color[1] / got - g / peak) < 0.08);
    assert (fabs (tx->liquid_color[2] / got - b / peak) < 0.08);
}

static void test_colors (void)
{
    static const struct { const char *name; int r, g, b; } liquids[] = {
        {"*water1", 87, 63, 31}, {"*water2", 39, 47, 91}, {"*slime0", 35, 63, 43},
        {"*lava1", 199, 55, 15}, {"*gray", 60, 60, 60}, {"*blood", 91, 7, 7},
    };
    unsigned int i, j;
    texture_t tx;

    for (i = 0; i < Q_COUNTOF(liquids); i++)
    {
        int r = liquids[i].r, g = liquids[i].g, b = liquids[i].b;
        // 8-bit: the main shade, a darker one and black specks
        palette (0, 0, 0, 0); palette (1, r, g, b); palette (2, r / 2, g / 2, b / 2);
        for (j = 0; j < 64 * 64; j++) pixels[j] = (j % 7 == 0) ? 0 : (j % 3 == 0) ? 2 : 1;
        tx = detect (liquids[i].name, SRC_INDEXED, 64, 64);
        same_hue (&tx, r, g, b);
        // the same picture as a replacement image, with some noise
        for (j = 0; j < 256 * 256; j++)
        {
            int n = (int)(j * 2654435761u >> 29) - 4;
            pixels[j*4+0] = CLAMP(0, r + n, 255); pixels[j*4+1] = CLAMP(0, g + n, 255); pixels[j*4+2] = CLAMP(0, b + n, 255);
            pixels[j*4+3] = 255;
        }
        tx = detect (liquids[i].name, SRC_RGBA, 256, 256);
        same_hue (&tx, r, g, b);
        // and see-through all over
        for (j = 0; j < 256 * 256; j++) pixels[j*4+3] = 90;
        tx = detect (liquids[i].name, SRC_RGBA, 256, 256);
        same_hue (&tx, r, g, b);
    }

    // water drawn only in fullbright colors
    palette (244, 40, 120, 200);
    palette (1, 87, 63, 31);
    memset (pixels, 244, 64 * 64);
    memset (pixels, 1, 10);     // a few ordinary specks don't change that
    tx = detect ("*glow", SRC_INDEXED, 64, 64);
    same_hue (&tx, 40, 120, 200);
    // but fullbright sparkles don't win over ordinary water
    for (j = 0; j < 64 * 64; j++) pixels[j] = (j % 4) ? 244 : 1;
    tx = detect ("*water1", SRC_INDEXED, 64, 64);
    same_hue (&tx, 87, 63, 31);

    // big image: a few odd columns must not decide the color
    {
        const int size = 1024;
        byte *big = malloc (size * size * 4);
        for (j = 0; j < (unsigned)(size * size); j++)
        {
            qboolean odd = (j % size) % 16 == 0;
            big[j*4+0] = odd ? 240 : 87; big[j*4+1] = odd ? 240 : 63; big[j*4+2] = odd ? 240 : 31; big[j*4+3] = 255;
        }
        memset (&tx, 0, sizeof(tx));
        strcpy (tx.name, "*water1");
        Mod_DetectLiquidTexture (&tx, SRC_RGBA, big, size, size);
        same_hue (&tx, 87, 63, 31);

        // nor a pattern that repeats in step with the sampling
        for (i = 2; i <= 16; i *= 2)
        {
            for (j = 0; j < (unsigned)(size * size); j++)
            {
                qboolean odd = (j % size) % i == 0 && (j / size) % i == 0;
                big[j*4+0] = odd ? 240 : 87; big[j*4+1] = odd ? 240 : 63; big[j*4+2] = odd ? 240 : 31;
            }
            memset (&tx, 0, sizeof(tx));
            strcpy (tx.name, "*water1");
            Mod_DetectLiquidTexture (&tx, SRC_RGBA, big, size, size);
            same_hue (&tx, 87, 63, 31);
        }
        free (big);
    }

    // invisible pixels may hold any color, even when the rest is see-through
    for (j = 0; j < 64 * 64; j++)
    {
        qboolean hidden = j % 3 != 0;
        pixels[j*4+0] = hidden ? 250 : 39; pixels[j*4+1] = hidden ? 10 : 47; pixels[j*4+2] = hidden ? 250 : 91;
        pixels[j*4+3] = hidden ? 0 : 90;
    }
    tx = detect ("*water2", SRC_RGBA, 64, 64);
    same_hue (&tx, 39, 47, 91);

    // compressed data can't be read here, black has no color, portals aren't liquids
    assert (!detect ("*water1", SRC_FIRSTCOMPRESSED, 64, 64).liquid_color_valid);
    memset (pixels, 0, sizeof(pixels));
    assert (!detect ("*void", SRC_RGBA, 64, 64).liquid_color_valid);
    assert (detect ("*teleport", SRC_INDEXED, 64, 64).liquid_type == TEXLIQUID_NONE);
}

/* ---- pools ---- */

static unsigned int seed;
static int rnd (int n) { seed = seed * 1664525u + 1013904223u; return (int)((seed >> 8) % (unsigned)n); }

#define CELL 32
static int N;
static signed char *cells;      // 0 air, 1 solid, 2.. texture's liquid type + 1
static int *pool, *pooltex;     // connected body of liquid per cell; texture bits per pool
static float rot[3][3];
static texture_t textures[4], *textureptrs[4];
static struct { mplane_t *planes; mnode_t *nodes; mleaf_t *leafs; int *leafcell; msurface_t *surfs; mtexinfo_t tex[4];
    mvertex_t *verts; medge_t *edges; int *surfedges; int numnodes, numleafs, numsurfs, max; } bsp;
#define AT(x,y,z) (((z) * N + (y)) * N + (x))

static const int cellcontents[] = {CONTENTS_EMPTY, CONTENTS_SOLID, CONTENTS_WATER, CONTENTS_SLIME, CONTENTS_LAVA};

static void turn (const float *in, float *out)
{
    int i;
    for (i = 0; i < 3; i++) out[i] = in[0] * rot[0][i] + in[1] * rot[1][i] + in[2] * rot[2][i];
}

static void set_bounds (float *minmaxs, const int *lo, const int *hi)
{
    int i, x;
    for (i = 0; i < 3; i++) { minmaxs[i] = FLT_MAX; minmaxs[3+i] = -FLT_MAX; }
    for (i = 0; i < 8; i++)
    {
        float c[3] = {CELL * ((i & 1) ? hi[0] : lo[0]), CELL * ((i & 2) ? hi[1] : lo[1]), CELL * ((i & 4) ? hi[2] : lo[2])}, r[3];
        turn (c, r);
        for (x = 0; x < 3; x++) { minmaxs[x] = q_min (minmaxs[x], floorf (r[x])); minmaxs[3+x] = q_max (minmaxs[3+x], ceilf (r[x])); }
    }
}

static mnode_t *build (const int *lo, const int *hi, int split)
{
    int x, y, z, i, axis, at, first = cells[AT(lo[0], lo[1], lo[2])];
    qboolean same = true;
    for (z = lo[2]; z < hi[2]; z++) for (y = lo[1]; y < hi[1]; y++) for (x = lo[0]; x < hi[0]; x++)
        if (cells[AT(x, y, z)] != first) same = false;
    i = (hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]);
    if (same && (i == 1 || first < 2 || rnd (100) >= split))
    {
        mleaf_t *leaf = &bsp.leafs[bsp.numleafs];
        bsp.leafcell[bsp.numleafs++] = AT(lo[0], lo[1], lo[2]);
        leaf->contents = cellcontents[first];
        set_bounds (leaf->minmaxs, lo, hi);
        return (mnode_t *)leaf;
    }
    do axis = rnd (3); while (hi[axis] - lo[axis] < 2);
    at = lo[axis] + 1 + rnd (hi[axis] - lo[axis] - 1);
    {
        mnode_t *node = &bsp.nodes[bsp.numnodes];
        mplane_t *plane = &bsp.planes[bsp.numnodes++];
        int mid[3] = {hi[0], hi[1], hi[2]}, mid2[3] = {lo[0], lo[1], lo[2]};
        int flip = rnd (2);
        float n[3] = {0, 0, 0};
        mid[axis] = mid2[axis] = at;
        n[axis] = flip ? -1 : 1;
        turn (n, plane->normal);
        plane->dist = (flip ? -at : at) * CELL;
        plane->type = PLANE_ANYX;
        node->plane = plane;
        set_bounds (node->minmaxs, lo, hi);
        node->children[flip] = build (mid2, hi, split);
        node->children[!flip] = build (lo, mid, split);
        return node;
    }
}

static void quad (const int *cell, int axis, int up, int tex)
{
    msurface_t *s = &bsp.surfs[bsp.numsurfs];
    int i, u = (axis + 1) % 3, v = (axis + 2) % 3;
    for (i = 0; i < 4; i++)
    {
        float c[3];
        int k = bsp.numsurfs * 4 + i;
        c[axis] = CELL * (cell[axis] + up);
        c[u] = CELL * (cell[u] + (i == 1 || i == 2));
        c[v] = CELL * (cell[v] + (i >= 2));
        turn (c, bsp.verts[k].position);
        // half of the edges backwards, like real maps
        bsp.edges[k + 1].v[k & 1] = k;
        bsp.edges[k + 1].v[!(k & 1)] = bsp.numsurfs * 4 + (i + 1) % 4;
        bsp.surfedges[k] = (k & 1) ? -(k + 1) : k + 1;
    }
    s->firstedge = bsp.numsurfs * 4; s->numedges = 4; s->texinfo = &bsp.tex[tex];
    s->flags = SURF_DRAWTURB;
    bsp.numsurfs++;
}

static void fill (int cell, int id)
{
    static int *stack; static int max;
    int sp = 0, d;
    if (max < N * N * N * 6) { max = N * N * N * 6; stack = realloc (stack, max * sizeof(int)); }
    stack[sp++] = cell; pool[cell] = id;
    while (sp)
    {
        int c = stack[--sp], p[3] = {c % N, c / N % N, c / N / N};
        for (d = 0; d < 6; d++)
        {
            int q[3] = {p[0], p[1], p[2]}, n;
            q[d / 2] += (d & 1) ? 1 : -1;
            if (q[d/2] < 0 || q[d/2] >= N) continue;
            n = AT(q[0], q[1], q[2]);
            if (!pool[n] && cells[n] == cells[c]) { pool[n] = id; stack[sp++] = n; }
        }
    }
}

/* one random model: the world or a liquid brush entity */
static void make_model (mmodel_t *bm, int air, int solid, int water, qboolean turned, int split, qboolean mixed)
{
    int c, i, d, id = 0, lo[3] = {0, 0, 0}, hi[3] = {N, N, N};
    mnode_t *root;

    memset (rot, 0, sizeof(rot));
    rot[0][0] = rot[1][1] = rot[2][2] = 1;
    if (turned)
    {   // a random rotation, so no plane is axial
        vec3_t a = {rnd (200) - 100.5f, rnd (200) - 100.5f, rnd (200) - 100.5f}, b = {rnd (200) - 100.5f, 77, rnd (200) - 100.5f};
        VectorNormalize (a); CrossProduct (a, b, rot[1]); VectorNormalize (rot[1]);
        VectorCopy (a, rot[0]); CrossProduct (rot[0], rot[1], rot[2]);
    }
    memset (pool, 0, N * N * N * sizeof(int));
    for (c = 0; c < N * N * N; c++)
    {
        int r = rnd (air + solid + water);
        cells[c] = r < air ? 0 : r < air + solid ? 1 : rnd (10) < 8 ? 2 : rnd (2) ? 3 : 4;
    }
    for (c = 0; c < N * N * N; c++)
        if (cells[c] >= 2 && !pool[c]) { fill (c, ++id); pooltex[id] = 0; }

    bm->firstface = bsp.numsurfs;
    for (c = 0; c < N * N * N; c++)
    {
        int p[3] = {c % N, c / N % N, c / N / N}, tex;
        if (cells[c] < 2) continue;
        tex = cells[c] == 3 ? 2 : cells[c] == 4 ? 3 : (pool[c] * 7 / 3) % 2;
        for (d = 0; d < 6; d++)
        {
            int q[3] = {p[0], p[1], p[2]}, t = tex;
            q[d/2] += (d & 1) ? 1 : -1;
            if (q[d/2] < 0 || q[d/2] >= N || cells[AT(q[0], q[1], q[2])] != 0) continue;
            if (mixed && cells[c] == 2) t = rnd (2);
            quad (p, d / 2, d & 1, t);
            pooltex[pool[c]] |= 1 << t;
        }
    }
    bm->numfaces = bsp.numsurfs - bm->firstface;
    i = bsp.numleafs;
    root = build (lo, hi, split);
    bm->headnode[0] = (int)(root - bsp.nodes);
    for (d = i; d < bsp.numleafs; d++)
        bsp.leafcell[d] = pool[bsp.leafcell[d]] ? pooltex[pool[bsp.leafcell[d]]] | 64 : 0;
}

static double run_world (int n, int air, int solid, int water, qboolean turned, int split, qboolean mixed, int *liquidleafs)
{
    static qmodel_t world;
    static mmodel_t submodels[2];
    int i, max = n * n * n * 2 + 8;
    const texture_t *only[TEXLIQUID_LAVA + 1] = {NULL};
    qboolean several[TEXLIQUID_LAVA + 1] = {false};
    struct timespec a, b;

    N = n;
    cells = malloc (n * n * n); pool = malloc (n * n * n * sizeof(int)); pooltex = malloc ((n * n * n + 1) * sizeof(int));
    memset (&bsp, 0, sizeof(bsp));
    bsp.planes = calloc (max, sizeof(mplane_t)); bsp.nodes = calloc (max, sizeof(mnode_t));
    bsp.leafs = calloc (max, sizeof(mleaf_t)); bsp.leafcell = calloc (max, sizeof(int));
    bsp.surfs = calloc (max * 6, sizeof(msurface_t)); bsp.verts = calloc (max * 24, sizeof(mvertex_t));
    bsp.edges = calloc (max * 24 + 1, sizeof(medge_t)); bsp.surfedges = calloc (max * 24, sizeof(int));
    for (i = 0; i < 4; i++)
    {
        static const char *names[] = {"*water1", "*water2", "*slime0", "*lava1"};
        strcpy (textures[i].name, names[i]);
        textures[i].liquid_type = Mod_TextureLiquidType (names[i]);
        textureptrs[i] = &textures[i];
        bsp.tex[i].texture = &textures[i];
        bsp.tex[i].materialidx = i;
    }
    bsp.leafs[0].contents = CONTENTS_SOLID; bsp.numleafs = 1;
    make_model (&submodels[0], air, solid, water, turned, split, mixed);
    make_model (&submodels[1], air, solid, water, turned, split, mixed);

    memset (&world, 0, sizeof(world));
    world.nodes = bsp.nodes; world.numnodes = bsp.numnodes; world.leafs = bsp.leafs; world.numleafs = bsp.numleafs;
    world.surfaces = bsp.surfs; world.numsurfaces = bsp.numsurfs; world.vertexes = bsp.verts; world.edges = bsp.edges;
    world.surfedges = bsp.surfedges; world.textures = textureptrs; world.numtextures = 4;
    world.submodels = submodels; world.numsubmodels = 2;
    loadmodel = &world;
    clock_gettime (CLOCK_MONOTONIC, &a);
    Mod_FindLiquidLeafs ();
    clock_gettime (CLOCK_MONOTONIC, &b);

    // a kind of liquid with one texture needs no search, so sealed pools have it too
    for (i = 0; i < bsp.numsurfs; i++)
    {
        int type = bsp.surfs[i].texinfo->texture->liquid_type;
        int tex = bsp.surfs[i].texinfo->materialidx;
        if (only[type] && only[type] != &textures[tex]) several[type] = true;
        only[type] = &textures[tex];
    }
    *liquidleafs = 0;
    for (i = 0; i < bsp.numleafs; i++)
    {
        const texture_t *tx = Mod_LeafLiquidTexture (&world, &bsp.leafs[i]);
        int want = bsp.leafcell[i] & 63;
        assert (!bsp.leafs[i].compressed_vis);  // no vis data anywhere in this test
        if (!bsp.leafcell[i]) { assert (!tx); continue; }
        (*liquidleafs)++;
        if (!want)
        {   // sealed in, no surface to learn from
            int type = Mod_ContentsLiquidType (bsp.leafs[i].contents);
            assert (tx == (several[type] ? NULL : only[type]));
            continue;
        }
        assert (tx && (want & (1 << (tx - textures))));
        assert (tx->liquid_type == Mod_ContentsLiquidType (bsp.leafs[i].contents));
    }
    free (cells); free (pool); free (pooltex); free (bsp.planes); free (bsp.nodes); free (bsp.leafs); free (bsp.leafcell);
    free (bsp.surfs); free (bsp.verts); free (bsp.edges); free (bsp.surfedges);
    return (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
}

static void test_pools (void)
{
    int i, n, total = 0;
    for (i = 0; i < 1500; i++)
    {
        seed = i;
        run_world (3 + i % 6, 1 + i % 5, 1 + i % 4, 2 + i % 7, i & 1, (i % 5) * 20, i % 3 == 0, &n);
        total += n;
    }
    assert (!gave_up);
    printf ("pools: 1500 random maps, %d liquid leafs matched a flood fill\n", total);
}

/* A point almost on a plane must not grow a twin beside it each time a winding is cut. */
static void test_clip (void)
{
    liquidwinding_t w = {4, {{0, 0, 0}, {64, 0, 0}, {64, 64, 0}, {0, 64, 0}}}, out;
    mplane_t plane = {{0, 0, 0}};
    int i;

    for (i = 0; i < 64; i++)
    {   // planes through the corner at 0 0 0, off by less than rounding
        float a = (i + 1) * (M_PI / 2) / 66;
        plane.normal[0] = cos (a); plane.normal[1] = sin (a);
        plane.dist = (i & 1) ? 1e-5f : -1e-5f;
        assert (Mod_ClipLiquidWinding (&w, &plane, 0, &out));
        w = out;
    }
    assert (w.numpoints == 4);
    plane.normal[0] = 1; plane.normal[1] = 0; plane.dist = 32;
    assert (Mod_ClipLiquidWinding (&w, &plane, 0, &out) && out.numpoints == 4 && Mod_LiquidWindingArea (&out) == 32 * 64);
    plane.dist = 64;
    assert (!Mod_ClipLiquidWinding (&w, &plane, 0, &out));
}

/* A broken map may share nodes, so every level doubles the paths: it must give up, not hang. */
static void test_shared_nodes (void)
{
    enum { LEVELS = 60 };
    static mplane_t plane = {{0, 0, 1}};
    static mnode_t nodes[LEVELS];
    static mleaf_t leafs[2];
    static msurface_t surfs[2];     // two textures, or there would be nothing to search for
    static mtexinfo_t texinfo[2];
    static mvertex_t verts[4] = {{{0, 0, 0}}, {{64, 0, 0}}, {{64, 64, 0}}, {{0, 64, 0}}};
    static medge_t edges[5] = {{{0, 0}}, {{0, 1}}, {{1, 2}}, {{2, 3}}, {{3, 0}}};
    static int surfedges[4] = {1, 2, 3, 4};
    static mmodel_t submodel;
    static qmodel_t broken;
    int i;

    leafs[0].contents = CONTENTS_SOLID;
    leafs[1].contents = CONTENTS_WATER;
    for (i = 0; i < LEVELS; i++)
    {
        nodes[i].plane = &plane;
        nodes[i].children[0] = nodes[i].children[1] = (i + 1 < LEVELS) ? &nodes[i + 1] : (mnode_t *)&leafs[1];
    }
    for (i = 0; i < 2; i++)
    {
        texinfo[i].texture = &textures[i]; texinfo[i].materialidx = i;
        surfs[i].flags = SURF_DRAWTURB; surfs[i].numedges = 4; surfs[i].texinfo = &texinfo[i];
    }
    submodel.numfaces = 2;
    broken.nodes = nodes; broken.numnodes = LEVELS; broken.leafs = leafs; broken.numleafs = 2;
    broken.surfaces = surfs; broken.numsurfaces = 2; broken.vertexes = verts; broken.edges = edges;
    broken.surfedges = surfedges; broken.textures = textureptrs; broken.numtextures = 4;
    broken.submodels = &submodel; broken.numsubmodels = 1;
    loadmodel = &broken;
    gave_up = false;
    max_liquid_work = 1000000;
    Mod_FindLiquidLeafs ();
    assert (gave_up);
}

/* ---- fog and tint ---- */

static qmodel_t map;
static mleaf_t poolleafs[4];

static void start_map (char *entities)
{
    static texture_t *list[5] = {&textures[0], &textures[1], &textures[2], &textures[3], NULL};
    static const vec3_t colors[4] = {{0.42f, 0.30f, 0.15f}, {0.2f, 0.24f, 0.42f}, {0.2f, 0.38f, 0.26f}, {0.78f, 0.22f, 0.06f}};
    int i;
    memset (&map, 0, sizeof(map));
    for (i = 0; i < 4; i++)
    {
        textures[i].width = textures[i].height = 64;
        textures[i].liquid_color_valid = true;
        VectorCopy (colors[i], textures[i].liquid_color);
        poolleafs[i].liquidtexture = i + 1;
    }
    map.textures = list; map.numtextures = 5; map.entities = entities;
    cl.worldmodel = &map;
    Fog_ParseWorldspawn (); CShift_ParseWorldspawn ();
}

static void look (int contents, const mleaf_t *leaf)
{
    host_framecount++;
    V_SetupLiquidColor (contents, &map, leaf);
    fog_viewcontents = contents;
    V_SetContentsColor (contents);
}

static qboolean is (const float *c, float r, float g, float b) { return fabs (c[0]-r) < 0.004 && fabs (c[1]-g) < 0.004 && fabs (c[2]-b) < 0.004; }
#define FOG_IS(r,g,b) assert (is (Fog_GetColor (), r, g, b))
#define TINT_IS(r,g,b) do { int *d = cl.cshifts[CSHIFT_CONTENTS].destcolor; float t[3] = {d[0]/255.f, d[1]/255.f, d[2]/255.f}; assert (is (t, r, g, b)); } while (0)

static void test_fog_and_tint (void)
{
    static mleaf_t unknown;
    int i;

    gl_waterfog.value = 1; r_fogalpha.value = 1;

    // tint off: classic tint, textured fog
    gl_cshift_contents_auto.value = 0;
    start_map ("{ \"classname\" \"worldspawn\" }");
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (0.42, 0.30, 0.15); TINT_IS (130/255., 80/255., 50/255.);
    look (CONTENTS_EMPTY, NULL);
    look (CONTENTS_SLIME, &poolleafs[2]); FOG_IS (0.2, 0.38, 0.26); TINT_IS (0, 25/255., 5/255.);

    // tint on: each pool gets its own color, and fog and tint agree
    gl_cshift_contents_auto.value = 1;
    for (i = 0; i < 4; i++)
    {
        static const int contents[] = {CONTENTS_CURRENT_90, CONTENTS_WATER, CONTENTS_SLIME, CONTENTS_LAVA};
        const float *c = textures[i].liquid_color;
        look (CONTENTS_EMPTY, NULL); assert (cl.cshifts[CSHIFT_CONTENTS].percent == 0);
        look (contents[i], &poolleafs[i]); FOG_IS (c[0], c[1], c[2]); TINT_IS (c[0], c[1], c[2]);
    }

    // a leaf without a known texture, or of another type, uses the map's blend for that liquid
    look (CONTENTS_EMPTY, NULL);
    look (CONTENTS_WATER, &unknown); FOG_IS (0.31, 0.27, 0.285); TINT_IS (0.31, 0.27, 0.285);
    look (CONTENTS_EMPTY, NULL);
    look (CONTENTS_LAVA, &poolleafs[0]); FOG_IS (0.78, 0.22, 0.06);
    // and without any usable texture, the classic color
    for (i = 0; i < 4; i++) textures[i].liquid_color_valid = false;
    look (CONTENTS_EMPTY, NULL);
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (130/255., 80/255., 50/255.); TINT_IS (130/255., 80/255., 50/255.);

    // new textures while playing show at once
    start_map ("{ \"classname\" \"worldspawn\" }");
    VectorSet (textures[0].liquid_color, 0.1f, 0.4f, 0.4f);
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (0.1, 0.4, 0.4); TINT_IS (0.1, 0.4, 0.4);

    // the map's cshift key wins, unless the tint is forced
    start_map ("{ \"_cshiftwater\" \"10 200 30\" }");
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (10/255., 200/255., 30/255.); TINT_IS (10/255., 200/255., 30/255.);
    look (CONTENTS_EMPTY, NULL);
    look (CONTENTS_SLIME, &poolleafs[2]); FOG_IS (0.2, 0.38, 0.26);
    gl_cshift_contents_auto.value = 2;
    look (CONTENTS_EMPTY, NULL);
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (0.42, 0.30, 0.15); TINT_IS (0.42, 0.30, 0.15);

    // the waterfog key and command win over all of it, and end with the map
    start_map ("{ \"waterfog\" \"0.1 0.9 0.1 0.8\" \"_cshiftwater\" \"10 200 30\" }");
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (0.9, 0.1, 0.8);
    start_map ("{ \"classname\" \"worldspawn\" }");
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (0.42, 0.30, 0.15);
    cmd_argc = 5; cmd_argv[1] = "0.1"; cmd_argv[2] = "0.5"; cmd_argv[3] = "0.6"; cmd_argv[4] = "0.7";
    Fog_WaterFogCommand_f (); FOG_IS (0.5, 0.6, 0.7);
    start_map ("{ \"classname\" \"worldspawn\" }");

    // swimming from one liquid into another fades; surfacing or a new map doesn't
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (0.42, 0.30, 0.15);
    look (CONTENTS_WATER, &poolleafs[1]);
    assert (Fog_GetColor ()[0] < 0.41 && Fog_GetColor ()[0] > 0.21);
    {   // side views neither fade nor disturb the player's fade
        float before = liquid_fade_color[0];
        r_powcam_drawing = true; V_SetupLiquidColor (CONTENTS_LAVA, &map, &poolleafs[3]); FOG_IS (0.78, 0.22, 0.06);
        r_powcam_drawing = false; skyroom_drawing = true; host_framecount++; V_SetupLiquidColor (CONTENTS_EMPTY, NULL, NULL);
        skyroom_drawing = false; host_framecount--; V_SetupLiquidColor (CONTENTS_LAVA, &map, &poolleafs[3]); FOG_IS (0.78, 0.22, 0.06);
        assert (liquid_fading && liquid_fade_color[0] == before);
    }
    // nor does a HUD model drawn before the view
    host_framecount++; V_SetupLiquidColor (CONTENTS_EMPTY, NULL, NULL);
    assert (liquid_fading);
    for (i = 0; i < 60; i++) look (CONTENTS_WATER, &poolleafs[1]);
    FOG_IS (0.2, 0.24, 0.42); TINT_IS (0.2, 0.24, 0.42);
    look (CONTENTS_EMPTY, NULL);
    look (CONTENTS_WATER, &poolleafs[0]); FOG_IS (0.42, 0.30, 0.15);
    start_map ("{ \"classname\" \"worldspawn\" }");
    look (CONTENTS_LAVA, &poolleafs[3]); FOG_IS (0.78, 0.22, 0.06);

    // fog off, or out of the liquid: the map's own fog
    gl_waterfog.value = 0; FOG_IS (0.3, 0.3, 0.3);
    gl_waterfog.value = 1; look (CONTENTS_EMPTY, NULL); FOG_IS (0.3, 0.3, 0.3);
}

int main (int argc, char **argv)
{
    if (argc > 1)
    {   // timing only: a map far bigger and wetter than real ones
        int leafs;
        seed = 1;
        double ms = run_world (atoi (argv[1]), 2, 2, 6, false, 0, false, &leafs);
        assert (!gave_up);
        printf ("%d leafs, %d with liquid: %.1f ms\n", bsp.numleafs, leafs, ms);
        return 0;
    }
    test_colors ();
    test_clip ();
    test_pools ();
    test_shared_nodes ();
    test_fog_and_tint ();
    puts ("PASS: liquid colors, pools, fog and tint");
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix='qssm-liquid-colors-') as temp:
        directory = Path(temp)
        (directory / 'test.c').write_text(source)
        cc = shlex.split(os.environ.get('CC', 'cc'))
        common = [*cc, '-std=gnu11', '-w', '-I', str(QUAKE), 'test.c', '-lm']
        subprocess.run([*common, '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        '-o', 'test'], cwd=directory, check=True)
        subprocess.run([str(directory / 'test')], check=True)
        if os.environ.get('LIQUID_TIMING'):
            subprocess.run([*common, '-O2', '-o', 'timing'], cwd=directory, check=True)
            subprocess.run([str(directory / 'timing'), os.environ['LIQUID_TIMING']], check=True)


if __name__ == '__main__':
    main()
