#!/usr/bin/env python3
"""Exercise map-light slots, scene-cache matching, and luxel culling."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

QUAKE = Path(__file__).resolve().parents[2] / 'Quake'


def section(file, first, last):
    source = (QUAKE / file).read_text()
    start = source.index(first)
    return source[start:source.index(last, start)]


source = r'''
#include "quakedef.h"
#include <assert.h>
#undef main

client_state_t cl;
dlight_t cl_dlights[MAX_DLIGHTS];
cvar_t r_dynamic, gl_flashblend;
refdef_t r_refdef;
int d_lightstylevalue[MAX_LIGHTSTYLES];
int lightmap_rebuilds;
static int traces;

void Sys_Error(const char *format, ...) { abort(); }

qboolean SV_HullLineClear(const hull_t *hull, const vec3_t start, const vec3_t end)
{
    ++traces;
    return end[0] <= 108;
}
'''
source += section('gl_rlight.c', 'float R_DlightStyleScale (', 'static const char *R_ReadMapDlightEntity (')
source += section('gl_rlight.c', 'static void R_SetMapDlightSlot (', 'void R_RenderDlight (')
source += section('r_world.c', '#define RSCENECACHE_DLIGHT_EPSILON', 'static void RSceneCache_ResetDlightTracking (')
source += section('r_brush.c', 'static void R_MapLightTransform (', 'static void R_AddDynamicLights (')
source += r'''

static void check_slots(qmodel_t *world)
{
    const int first = MAX_DLIGHTS - 1;
    const int second = MAX_DLIGHTS - 2;
    const int third = MAX_DLIGHTS - 3;
    cl.worldmodel = world;
    r_refdef.drawworld = true;
    r_dynamic.value = 1;
    cl.time = 4;
    num_map_dlights = 3;
    for (int i = 0; i < num_map_dlights; i++)
    {
        map_dlights[i].light.radius = 30 + i;
        map_dlights[i].light.style = i;
        map_dlights[i].light.map_intensity = 10;
        d_lightstylevalue[i] = 256;
    }
    R_UpdateMapDlights();
    assert(cl_dlights[first].radius == 30);
    assert(cl_dlights[second].radius == 31 && cl_dlights[third].radius == 32);

    // Style and distance changes leave the other map lights in their slots.
    d_lightstylevalue[0] = 0;
    map_dlights[1].fade_end = 10;
    r_refdef.vieworg[0] = 16;
    R_UpdateMapDlights();
    assert(!cl_dlights[first].radius && !cl_dlights[second].radius);
    assert(cl_dlights[third].radius == 32);

    // Gameplay takes priority over a map light's preferred slot.
    cl_dlights[second].radius = 20;
    cl_dlights[second].die = 5;
    r_refdef.vieworg[0] = 0;
    R_UpdateMapDlights();
    assert(cl_dlights[first].radius == 31 && cl_dlights[third].radius == 32);
    assert(cl_dlights[second].radius == 20);
    R_ClearMapDlights();
    assert(!num_map_dlights && !cl_dlights[first].radius && !cl_dlights[third].radius);
    assert(cl_dlights[second].radius == 20);
}

static void check_cache(qmodel_t *world)
{
    dlight_t *light = &rscenecache_dlightsnapshot[0];
    light->radius = 10;
    light->die = 4;
    light->map_intensity = 2;
    rscenecache_lastdlights.valid = true;
    rscenecache_lastdlights.worldmodel = world;
    rscenecache_lastdlights.time = 4;
    rscenecache_lastdlights.dlights[0] = *light;
    light->map_intensity = 2.005f;
    assert(RSceneCache_DlightsMatchLastJob(NULL, rscenecache_dlightsnapshot, 4));
    light->map_intensity = 2.02f;
    assert(!RSceneCache_DlightsMatchLastJob(NULL, rscenecache_dlightsnapshot, 4));
    light->die = 3;
    assert(!RSceneCache_DlightsMatchLastJob(NULL, rscenecache_dlightsnapshot, 4));
}

static void check_luxels(qmodel_t *world)
{
    enum { WIDTH = 64, HEIGHT = 64 };
    static unsigned luxels[HEIGHT][WIDTH][3];
    mplane_t plane = {{0, 0, 1}, 0};
    msurface_t surf = {.plane = &plane, .extents = {WIDTH - 1, HEIGHT - 1}};
    entity_t ent = {.origin = {100, 100, 0}, .csqc_renderflags = CSQC_RENDER_AXIS,
                    .csqc_axis = {{0, 1, 0}, {2, 0, 0}, {0, 0, 1}}};
    dlight_t light = {.origin = {107, 110, 4}, .radius = 10, .map_intensity = 1,
                      .cone_dir = {0, 0, -1}, .cone_cos = .6f, .color = {1, .5f, 0}};
    int expected_traces = 0;

    // The skewed texel basis maps local (x, y) to (s, t) = (x+y, y).
    // After the entity transform, (s, t) becomes (100+2*t, 100+s-t).
    surf.lmvecs[0][0] = surf.lmvecs[0][1] = surf.lmvecs[1][1] = 1;
    R_AddMapDlight(NULL, &surf, &luxels[0][0][0], &ent, &light, 1);
    assert(!traces);
    R_AddMapDlight(world, &surf, &luxels[0][0][0], &ent, &light, 1);
    for (int t = 0; t < HEIGHT; t++)
        for (int s = 0; s < WIDTH; s++)
        {
            vec3_t delta = {100 + 2*t - light.origin[0], 100 + s - t - light.origin[1], -4};
            float distance = sqrtf(DotProduct(delta, delta));
            float brightness = R_MapDlightFalloff(&light, delta, distance);
            if (brightness > 0)
                expected_traces++;
            brightness *= (100 + 2*t <= 108) ? 32768.f * (4.f / distance) : 0;
            assert(luxels[t][s][0] == (unsigned)brightness);
            assert(luxels[t][s][1] == (unsigned)(brightness * .5f));
            assert(!luxels[t][s][2]);
        }
    assert(expected_traces > 0 && traces == expected_traces);
}

static void check_cone(void)
{
    mplane_t plane = {{0, 0, 1}, 0};
    msurface_t surf = {.plane = &plane, .mins = {6, -1, 0}, .maxs = {8, 1, 0}};
    dlight_t light = {.origin = {0, 0, 2}, .radius = 24, .map_intensity = 1,
                      .cone_dir = {0, 0, -1}, .cone_cos = .95f};
    assert(!R_DlightTouchesSurface(&light, light.origin, light.cone_dir, &surf));
    assert(R_DlightTouchesSurface(&light, light.origin, NULL, &surf));
    surf.mins[0] = -1;
    assert(R_DlightTouchesSurface(&light, light.origin, light.cone_dir, &surf));
}

int main(void)
{
    static qmodel_t world;
    check_slots(&world);
    check_cache(&world);
    check_cone();
    check_luxels(&world);
    puts("PASS: stable map-light slots, fade tolerance, cone culling, and skewed luxel bounds");
}
'''

with tempfile.TemporaryDirectory(prefix='qssm-map-dlights-') as temp:
    directory = Path(temp)
    (directory / 'test.c').write_text(source)
    sdl_flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'sdl3'], text=True))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, '-std=gnu11', '-fsanitize=undefined', '-I', str(QUAKE), *sdl_flags,
                    'test.c', str(QUAKE / 'mathlib.c'), '-lm', '-o', 'test'], cwd=directory, check=True)
    subprocess.run([str(directory / 'test')], check=True)
