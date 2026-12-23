"""Verify secondary views render scripted particles read-only without retiring die-0 effects.

Compiles the production PScript_RunTypeDecals, PScript_DrawParticleTypes, and
PScript_SceneFrameTime functions from Quake/r_part_fte.c with stub draw/trace
boundaries and verifies:

* Normal single-pass rendering draws die-0 particles/beams once, triggers
  one-shot type->emit once, and retires them.
* Teleporter subviews (r_teleport_view), multiple subviews in one frame, and
  skyroom subviews (skyroom_drawing) render die-0 particles/beams, die>0
  particles (including RAMP_NEAREST/RAMP_LERP/RAMP_DELTA/RAMP_NONE), and
  clipped decals without mutating particle/decal/beam state, advancing time,
  emitting, tracing, recycling pools, or retiring die-0 effects.
* Both stereo eyes (r_stereo_first_eye true then false, including with
  teleporter subviews) draw die-0 particles/beams and run one-shot type->emit
  exactly once on the final pass.

Compile with CC, or run from a Visual Studio developer shell on Windows.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
particles = (ROOT / "Quake/r_part_fte.c").read_text(encoding="utf-8")


def extract_function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    end = brace + 1
    depth = 1
    while depth:
        ch = source[end]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        end += 1
    return source[start:end]


run_decals = extract_function(
    particles,
    "static void PScript_RunTypeDecals (part_type_t *type, float pframetime, int filter)",
)
draw_types = extract_function(
    particles,
    "static void PScript_DrawParticleTypes (float pframetime)",
)
scene_frametime = extract_function(
    particles,
    "static float PScript_SceneFrameTime (void)",
)

source = r'''
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

typedef int qboolean;
typedef unsigned char byte;
typedef float vec_t;
typedef vec_t vec3_t[3];
typedef vec_t vec4_t[4];

#define true 1
#define false 0
#define MAX_INDICIES 65536
#define BEF_LINES 1
#define BS_DEAD 0x2
#define BS_NODRAW 0x4
#define BS_LASTSEG 0x1
#define PS_INRUNLIST 0x1
#define PT_VELOCITY 0x1
#define PT_FRICTION 0x2
#define PSDECALS_ALL 0
#define PSDECALS_EARLY 1
#define PSDECALS_LATE 2

#define VectorCopy(a,b) ((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2])
#define VectorClear(a) ((a)[0]=(a)[1]=(a)[2]=0.0f)
#define VectorScale(a,s,b) ((b)[0]=(a)[0]*(s),(b)[1]=(a)[1]*(s),(b)[2]=(a)[2]*(s))
#define VectorSubtract(a,b,c) ((c)[0]=(a)[0]-(b)[0],(c)[1]=(a)[1]-(b)[1],(c)[2]=(a)[2]-(b)[2])
#define VectorAdd(a,b,c) ((c)[0]=(a)[0]+(b)[0],(c)[1]=(a)[1]+(b)[1],(c)[2]=(a)[2]+(b)[2])
#define VectorMA(a,s,b,c) ((c)[0]=(a)[0]+(s)*(b)[0],(c)[1]=(a)[1]+(s)*(b)[1],(c)[2]=(a)[2]+(s)*(b)[2])
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
#define VectorInterpolate(v1,f,v2,out) do { \
    (out)[0] = (v1)[0] + (f) * ((v2)[0] - (v1)[0]); \
    (out)[1] = (v1)[1] + (f) * ((v2)[1] - (v1)[1]); \
    (out)[2] = (v1)[2] + (f) * ((v2)[2] - (v1)[2]); \
} while (0)
#define FloatInterpolate(a,f,b,out) ((out) = (a) + (f) * ((b) - (a)))
#define Q_PREFETCH(p) ((void)(p))

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        printf("FAIL: %s (line %d)\n", msg, __LINE__); \
        exit(1); \
    } \
} while (0)

static float VectorNormalize(vec3_t v) {
    float len = sqrtf(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    if (len > 0.0f) {
        float inv = 1.0f / len;
        v[0] *= inv; v[1] *= inv; v[2] *= inv;
    }
    return len;
}
static float VectorLength(const vec3_t v) {
    return sqrtf(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
}

typedef struct { float value; } cvar_t;
typedef struct { vec3_t normal; float dist; } mplane_t;
typedef struct { double time; double mtime[2]; } client_state_t;
typedef struct { qboolean demoplayback; float demospeed; } client_static_t;
typedef struct { int unused; } gltexture_t;
typedef struct { int firstvert; } scenetris_t;
typedef struct { float rgb[3]; float alpha; float scale; } ramp_t;
typedef struct { int unused; } trailstate_t;

typedef struct {
    enum {PT_NORMAL, PT_SPARK, PT_SPARKFAN, PT_TEXTUREDSPARK, PT_BEAM, PT_CDECAL, PT_UDECAL, PT_INVISIBLE} type;
    gltexture_t *texture;
    int blendmode;
    float scalefactor;
    float invscalefactor;
} plooks_t;

typedef struct particle_s {
    struct particle_s *next;
    vec3_t org;
    vec3_t oldorg;
    vec3_t vel;
    vec4_t rgba;
    float scale;
    float angle;
    float rotationspeed;
    double die;
    double spawn;
    union {
        trailstate_t *trailstate;
        double nextemit;
    } state;
} particle_t;

typedef struct beamseg_s {
    struct beamseg_s *next;
    particle_t *p;
    vec3_t dir;
    int flags;
} beamseg_t;

typedef struct clippeddecal_s {
    struct clippeddecal_s *next;
    vec4_t rgba;
    double die;
    double spawn;
    qboolean mapdecal;
    qboolean early;
} clippeddecal_t;

typedef struct part_type_s {
    struct part_type_s *nexttorun;
    plooks_t looks;
    plooks_t *slooks;
    enum {RAMP_NONE, RAMP_DELTA, RAMP_NEAREST, RAMP_LERP} rampmode;
    int rampindexes;
    ramp_t *ramp;
    particle_t *particles;
    beamseg_t *beams;
    clippeddecal_t *clippeddecals;
    float die;
    float gravity;
    vec3_t friction;
    float flurry;
    vec3_t rgbchange;
    float rgbchangetime;
    float alphachange;
    float scaledelta;
    int flags;
    int emit;
    float emitstart;
    float emittime;
    float emitrand;
    int cliptype;
    float clipbounce;
    float clipcount;
    float count;
    char texname[32];
    int state;
} part_type_t;

/* Engine globals read by the production functions */
static client_state_t cl;
static client_static_t cls;
static qboolean r_teleport_view, skyroom_drawing, r_powcam_drawing, r_stereo_first_eye;
static qboolean r_plooksdirty = false;
static qboolean pscript_decals_early_done = false;
static cvar_t r_stereo = {0};
static cvar_t r_part_cullbehind = {0};
static cvar_t r_particle_tracelimit = {256};
static cvar_t r_bouncysparks = {1};
static vec3_t r_origin = {0, 0, 0};
static vec3_t vpn = {1, 0, 0}, vright = {0, -1, 0}, vup = {0, 0, 1};
static vec3_t pup, pright;
static mplane_t frustum[5];
static int r_frustumplanes = 4;
static double particletime = 10.0;
static int cl_numstrisvert = 0;

static particle_t particles[16];
static int r_numparticles = 16;
static int r_particlerecycle = 0;
static particle_t *free_particles = NULL;
static clippeddecal_t *free_decals = NULL;
static beamseg_t *free_beams = NULL;
static part_type_t part_type[8];
static int numparticletypes = 8;
static part_type_t *part_run_list = NULL;
static int pe_default, pe_size2, pe_size3, pe_defaulttrail;

/* Instrumentation counters */
static int draw_udecal_count;
static int draw_normal_count;
static int draw_beam_count;
static int draw_decal_count;
static int emit_calls;
static int trace_calls;
static int mark_decal_reuse_calls;
static int flush_calls;
static vec4_t last_normal_rgba;
static float last_normal_scale;
static vec4_t last_decal_rgba;
static vec3_t last_beam_bdir[4];
static vec3_t last_beam_ndir[4];

static float frandom(void) { return 0.5f; }
static float crandom(void) { return 0.25f; }
static int PScript_FindParticleType(const char *name) { (void)name; return 0; }
static void CL_RegisterParticles(void) {}
static void PScript_RecalculateSkyTris(void) {}
static void PScript_DelinkTrailstate(trailstate_t **ts) { *ts = NULL; }
static void PScript_MarkDecalForReuse(void) { mark_decal_reuse_calls++; }
static void PScript_FlushSceneTris(void) { flush_calls++; }
static qboolean PScript_DecalDrawsEarly(const clippeddecal_t *d) { return d->early; }
static qboolean PScript_CullDecalFrustum(const clippeddecal_t *d) { (void)d; return false; }
static qboolean PScript_CullParticleDraw(const particle_t *p, const plooks_t *t, qboolean cf, float odv, int np) {
    (void)p; (void)t; (void)cf; (void)odv; (void)np; return false;
}
static qboolean PScript_IsParticleDead(const particle_t *p) {
    return p->die < particletime || (cls.demoplayback && cls.demospeed < 0.f && p->spawn > cl.mtime[0]);
}
static qboolean PScript_IsDecalDead(const clippeddecal_t *d) {
    if (d->mapdecal)
        return d->die < particletime;
    return d->die < particletime || (cls.demoplayback && cls.demospeed < 0.f && d->spawn > cl.mtime[0]);
}
static scenetris_t *PScript_EnsureSceneTri(scenetris_t *prev, gltexture_t *tex, int bm, int bf) {
    static scenetris_t st;
    (void)prev; (void)tex; (void)bm; (void)bf;
    return &st;
}
static void R_AddUnclippedDecal(scenetris_t *t, particle_t *p, plooks_t *type) {
    (void)t; (void)p; (void)type; draw_udecal_count++;
}
static void R_EmitTexturedQuad(scenetris_t *t, const particle_t *p, const plooks_t *type, float scale) {
    (void)t; (void)type; (void)scale;
    draw_normal_count++;
    memcpy(last_normal_rgba, p->rgba, sizeof(last_normal_rgba));
    last_normal_scale = p->scale;
}
static void R_AddTexturedParticle(scenetris_t *t, particle_t *p, plooks_t *type) {
    R_EmitTexturedQuad(t, p, type, p->scale * 0.25f);
}
static void R_AddLineSparkParticle(scenetris_t *t, particle_t *p, plooks_t *type) {
    (void)t; (void)p; (void)type;
}
static void R_AddFanSparkParticle(scenetris_t *t, particle_t *p, plooks_t *type) {
    (void)t; (void)p; (void)type;
}
static void R_AddTSparkParticle(scenetris_t *t, particle_t *p, plooks_t *type) {
    (void)t; (void)p; (void)type;
}
static void R_DrawParticleBeam(scenetris_t *t, beamseg_t *b, plooks_t *type) {
    (void)t; (void)type;
    if (draw_beam_count < 4) {
        VectorCopy(b->dir, last_beam_bdir[draw_beam_count]);
        VectorCopy(b->next->dir, last_beam_ndir[draw_beam_count]);
    }
    draw_beam_count++;
}
static void R_AddClippedDecal(scenetris_t *t, clippeddecal_t *d, plooks_t *type) {
    (void)t; (void)type;
    draw_decal_count++;
    memcpy(last_decal_rgba, d->rgba, sizeof(last_decal_rgba));
}
static void PScript_RunParticleEffectState(vec3_t org, vec3_t dir, float count, int typenum, trailstate_t **ts) {
    (void)org; (void)dir; (void)count; (void)typenum; (void)ts;
    emit_calls++;
}
static void PScript_ParticleTrail(vec3_t start, vec3_t end, int type, float dt, int ent, vec3_t axis[3], trailstate_t **ts) {
    (void)start; (void)end; (void)type; (void)dt; (void)ent; (void)axis; (void)ts;
    emit_calls++;
}
static float CL_TraceLine(vec3_t start, vec3_t end, vec3_t impact, vec3_t normal, int *hitent) {
    (void)start; (void)end;
    VectorCopy(end, impact);
    normal[0] = 0; normal[1] = 0; normal[2] = 1;
    if (hitent) *hitent = 0;
    trace_calls++;
    return 0.5f;
}
'''

source += "\n" + run_decals + "\n" + draw_types + "\n" + scene_frametime + "\n"

source += r'''
static void reset_counters(void) {
    draw_udecal_count = 0;
    draw_normal_count = 0;
    draw_beam_count = 0;
    draw_decal_count = 0;
    emit_calls = 0;
    trace_calls = 0;
    mark_decal_reuse_calls = 0;
    flush_calls = 0;
    memset(last_normal_rgba, 0, sizeof(last_normal_rgba));
    last_normal_scale = 0.0f;
    memset(last_decal_rgba, 0, sizeof(last_decal_rgba));
    memset(last_beam_bdir, 0, sizeof(last_beam_bdir));
    memset(last_beam_ndir, 0, sizeof(last_beam_ndir));
}

static void reset_world(void) {
    reset_counters();
    r_teleport_view = false;
    skyroom_drawing = false;
    r_stereo_first_eye = false;
    pscript_decals_early_done = false;
    particletime = 10.0;
    part_run_list = NULL;
    free_particles = NULL;
    free_decals = NULL;
    free_beams = NULL;
    memset(part_type, 0, sizeof(part_type));
    memset(particles, 0, sizeof(particles));
    r_particlerecycle = 0;
}

static void init_udecal_type(part_type_t *t, particle_t *p) {
    memset(t, 0, sizeof(*t));
    memset(p, 0, sizeof(*p));
    t->looks.type = PT_UDECAL;
    t->looks.scalefactor = 1.0f;
    t->slooks = &t->looks;
    t->die = 0.0f;
    t->emit = 1;
    t->emitstart = 0.0f;
    t->cliptype = -1;
    t->particles = p;
    t->state = PS_INRUNLIST;
    p->scale = 90.0f;
    p->rgba[0] = 0.5f; p->rgba[1] = 0.2f; p->rgba[2] = 0.9f; p->rgba[3] = 0.27f;
}

static void init_beam_type(part_type_t *t, beamseg_t segs[3], particle_t pts[3]) {
    memset(t, 0, sizeof(*t));
    memset(segs, 0, sizeof(beamseg_t) * 3);
    memset(pts, 0, sizeof(particle_t) * 3);
    t->looks.type = PT_BEAM;
    t->slooks = &t->looks;
    t->die = 0.0f;
    t->emit = -1;
    t->cliptype = -1;
    t->state = PS_INRUNLIST;
    pts[0].org[0] = 0;  pts[0].org[1] = 0; pts[0].org[2] = 0;
    pts[1].org[0] = 10; pts[1].org[1] = 0; pts[1].org[2] = 0;
    pts[2].org[0] = 10; pts[2].org[1] = 20; pts[2].org[2] = 0;
    segs[0].p = &pts[0]; segs[0].next = &segs[1]; segs[0].flags = 0;
    segs[0].dir[0] = 0; segs[0].dir[1] = 0; segs[0].dir[2] = 1; /* spawn-initialized head dir */
    segs[1].p = &pts[1]; segs[1].next = &segs[2]; segs[1].flags = 0;
    segs[2].p = &pts[2]; segs[2].next = NULL;     segs[2].flags = BS_NODRAW;
    t->beams = &segs[0];
}

static void test_normal_single_pass(void) {
    particle_t p;
    beamseg_t segs[3];
    particle_t pts[3];
    reset_world();
    init_udecal_type(&part_type[0], &p);
    init_beam_type(&part_type[1], segs, pts);
    part_type[0].nexttorun = &part_type[1];
    part_run_list = &part_type[0];

    PScript_DrawParticleTypes(0.016f);

    CHECK(draw_udecal_count == 1, "normal: die-0 udecal draws once");
    CHECK(emit_calls == 1, "normal: die-0 one-shot emit runs once");
    CHECK(part_type[0].particles == NULL, "normal: die-0 udecal retired");
    CHECK(free_particles == &p, "normal: retired particle returned to free_particles");
    CHECK(draw_beam_count == 2, "normal: die-0 beam draws both segments");
    CHECK((segs[0].flags & BS_DEAD) && (segs[1].flags & BS_DEAD) && (segs[2].flags & BS_DEAD),
          "normal: die-0 beam segments marked BS_DEAD");
}

static void test_subview_read_only_and_preservation(qboolean use_skyroom, int subviews) {
    particle_t udecal_p, live_p, dead_p, live_snap, dead_snap;
    beamseg_t segs[3], segs_snap[3];
    particle_t pts[3];
    clippeddecal_t live_d, dead_d, live_d_snap, dead_d_snap;
    static ramp_t ramps[2] = {
        { {0.2f, 0.4f, 0.6f}, 0.5f, 10.0f },
        { {0.8f, 0.9f, 1.0f}, 1.0f, 30.0f }
    };
    int s;
    particle_t pool_sentinel;
    clippeddecal_t decal_sentinel;

    reset_world();
    memset(&pool_sentinel, 0, sizeof(pool_sentinel));
    memset(&decal_sentinel, 0, sizeof(decal_sentinel));
    /* Leave free_particles/free_decals NULL to also verify subviews do not trigger emergency recycling. */
    init_udecal_type(&part_type[0], &udecal_p);
    init_beam_type(&part_type[1], segs, pts);
    memcpy(segs_snap, segs, sizeof(segs));

    /* Type 2: die > 0 particle with velocity, gravity, friction, flurry, ramp, emit, clip, plus a dead particle */
    part_type[2].looks.type = PT_NORMAL;
    part_type[2].looks.scalefactor = 1.0f;
    part_type[2].slooks = &part_type[2].looks;
    part_type[2].die = 2.0f;
    part_type[2].flags = PT_VELOCITY | PT_FRICTION;
    part_type[2].gravity = 100.0f;
    part_type[2].friction[0] = 0.5f; part_type[2].friction[1] = 0.5f; part_type[2].friction[2] = 0.5f;
    part_type[2].flurry = 5.0f;
    part_type[2].rampmode = RAMP_LERP;
    part_type[2].rampindexes = 2;
    part_type[2].ramp = ramps;
    part_type[2].emit = 0;
    part_type[2].emittime = 0.1f;
    part_type[2].cliptype = 2;
    part_type[2].clipbounce = 1.0f;
    memcpy(part_type[2].texname, "test", 5);
    part_type[2].count = 1.0f;
    part_type[2].state = PS_INRUNLIST;

    memset(&live_p, 0, sizeof(live_p));
    memset(&dead_p, 0, sizeof(dead_p));
    live_p.org[0] = 5.0f; live_p.org[1] = 6.0f; live_p.org[2] = 7.0f;
    live_p.oldorg[0] = 5.0f; live_p.oldorg[1] = 6.0f; live_p.oldorg[2] = 7.0f;
    live_p.vel[0] = 300.0f; live_p.vel[1] = -10.0f; live_p.vel[2] = 50.0f;
    live_p.rgba[0] = 0.11f; live_p.rgba[1] = 0.22f; live_p.rgba[2] = 0.33f; live_p.rgba[3] = 0.44f;
    live_p.scale = 7.5f;
    live_p.angle = 1.25f;
    live_p.rotationspeed = 3.0f;
    live_p.die = 11.0; /* age 1.0 / 2.0 -> frac = 1.0 -> ramps[1] */
    live_p.spawn = 9.0;
    live_p.state.nextemit = 9.5; /* overdue, must NOT emit during subview */
    live_p.next = &dead_p;

    dead_p.die = 9.0; /* already expired, must be skipped without unlinking during subview */
    dead_p.spawn = 7.0;
    dead_p.next = NULL;

    part_type[2].particles = &live_p;
    live_snap = live_p;
    dead_snap = dead_p;

    /* Type 3: clipped decals (one live RAMP_LERP, one expired) */
    part_type[3].looks.type = PT_CDECAL;
    part_type[3].slooks = &part_type[3].looks;
    part_type[3].die = 2.0f;
    part_type[3].rampmode = RAMP_LERP;
    part_type[3].rampindexes = 2;
    part_type[3].ramp = ramps;
    part_type[3].emit = -1;
    part_type[3].cliptype = -1;
    part_type[3].state = PS_INRUNLIST;

    memset(&live_d, 0, sizeof(live_d));
    memset(&dead_d, 0, sizeof(dead_d));
    live_d.rgba[0] = 0.15f; live_d.rgba[1] = 0.25f; live_d.rgba[2] = 0.35f; live_d.rgba[3] = 0.45f;
    live_d.die = 11.0; /* age 1.0 / 2.0 -> ramps[1] */
    live_d.spawn = 9.0;
    live_d.next = &dead_d;

    dead_d.die = 9.0;
    dead_d.spawn = 7.0;
    dead_d.next = NULL;

    part_type[3].clippeddecals = &live_d;
    live_d_snap = live_d;
    dead_d_snap = dead_d;

    part_type[0].nexttorun = &part_type[1];
    part_type[1].nexttorun = &part_type[2];
    part_type[2].nexttorun = &part_type[3];
    part_run_list = &part_type[0];

    /* Run N secondary subviews */
    for (s = 0; s < subviews; s++) {
        double pt_before = particletime;
        reset_counters();
        r_teleport_view = !use_skyroom;
        skyroom_drawing = use_skyroom;

        PScript_DrawParticleTypes(0.0f);

        CHECK(draw_udecal_count == 1, "subview: die-0 udecal must draw");
        CHECK(draw_beam_count == 2, "subview: die-0 beam must draw both segments");
        CHECK(fabsf(last_beam_bdir[0][2] - 1.0f) < 1e-5f, "subview: beam head preserves spawn dir");
        CHECK(fabsf(last_beam_ndir[0][0] - 1.0f) < 1e-5f, "subview: seg0 end dir computed locally");
        CHECK(fabsf(last_beam_bdir[1][0] - 1.0f) < 1e-5f, "subview: seg1 start dir chains from seg0 locally");
        CHECK(fabsf(last_beam_ndir[1][1] - 1.0f) < 1e-5f, "subview: seg1 end dir computed locally");
        CHECK(draw_normal_count == 1, "subview: only live die>0 particle draws");
        CHECK(fabsf(last_normal_rgba[0] - 0.8f) < 1e-5f && fabsf(last_normal_scale - 30.0f) < 1e-5f,
              "subview: ramped particle evaluates ramp locally for draw");
        CHECK(draw_decal_count == 1, "subview: only live decal draws");
        CHECK(fabsf(last_decal_rgba[0] - 0.8f) < 1e-5f && fabsf(last_decal_rgba[3] - 1.0f) < 1e-5f,
              "subview: ramped decal evaluates ramp locally for draw");

        /* Strict read-only checks */
        CHECK(emit_calls == 0, "subview: must not fire emitters");
        CHECK(trace_calls == 0, "subview: must not run clip traces");
        CHECK(mark_decal_reuse_calls == 0, "subview: must not recycle decals");
        CHECK(r_particlerecycle == 0, "subview: must not recycle particles");
        CHECK(particletime == pt_before, "subview: must not advance particletime");
        CHECK(part_type[0].particles == &udecal_p, "subview: die-0 udecal preserved");
        CHECK(part_type[1].beams == &segs[0], "subview: die-0 beam list preserved");
        CHECK(memcmp(segs, segs_snap, sizeof(segs)) == 0, "subview: beamseg structs untouched");
        CHECK(memcmp(&live_p, &live_snap, sizeof(live_p)) == 0, "subview: live particle untouched");
        CHECK(memcmp(&dead_p, &dead_snap, sizeof(dead_p)) == 0, "subview: dead particle untouched");
        CHECK(memcmp(&live_d, &live_d_snap, sizeof(live_d)) == 0, "subview: live decal untouched");
        CHECK(memcmp(&dead_d, &dead_d_snap, sizeof(dead_d)) == 0, "subview: dead decal untouched");
        CHECK(free_particles == NULL && free_decals == NULL && free_beams == NULL,
              "subview: free lists untouched");
    }

    /* Now run the primary pass of the frame */
    reset_counters();
    r_teleport_view = false;
    skyroom_drawing = false;
    free_particles = &pool_sentinel;
    free_decals = &decal_sentinel;

    PScript_DrawParticleTypes(0.05f);

    CHECK(draw_udecal_count == 1, "main after subviews: die-0 udecal still draws");
    CHECK(draw_beam_count == 2, "main after subviews: die-0 beam still draws");
    CHECK(draw_normal_count == 1, "main after subviews: live particle draws");
    CHECK(draw_decal_count == 1, "main after subviews: live decal draws");
    CHECK(emit_calls == 2, "main after subviews: die-0 emit + live particle emit each fire once");
    CHECK(trace_calls == 1, "main after subviews: clip trace runs once in main view");
    CHECK(part_type[0].particles == NULL, "main after subviews: die-0 udecal retired");
    CHECK((segs[0].flags & BS_DEAD) && (segs[1].flags & BS_DEAD), "main after subviews: die-0 beam retired");
    CHECK(part_type[2].particles == &live_p && live_p.next == NULL, "main after subviews: dead particle unlinked");
    CHECK(part_type[3].clippeddecals == &live_d && live_d.next == NULL, "main after subviews: dead decal unlinked");
    CHECK(fabs(particletime - 10.05) < 1e-6, "main after subviews: particletime advances once");
}

static void test_stereo_both_eyes_with_teleporters(void) {
    particle_t udecal_p;
    beamseg_t segs[3], segs_snap[3];
    particle_t pts[3];

    reset_world();
    init_udecal_type(&part_type[0], &udecal_p);
    init_beam_type(&part_type[1], segs, pts);
    memcpy(segs_snap, segs, sizeof(segs));
    part_type[0].nexttorun = &part_type[1];
    part_run_list = &part_type[0];

    /* Left eye teleporter subview */
    r_stereo_first_eye = true;
    r_teleport_view = true;
    PScript_DrawParticleTypes(0.0f);
    CHECK(draw_udecal_count == 1 && draw_beam_count == 2 && emit_calls == 0,
          "stereo left teleporter: draws die-0 without emitting or retiring");
    CHECK(part_type[0].particles == &udecal_p && memcmp(segs, segs_snap, sizeof(segs)) == 0,
          "stereo left teleporter: state preserved");

    /* Left eye main pass */
    r_teleport_view = false;
    PScript_DrawParticleTypes(0.016f);
    CHECK(draw_udecal_count == 2 && draw_beam_count == 4 && emit_calls == 0,
          "stereo left eye: draws die-0 without retiring or firing one-shot emit");
    CHECK(part_type[0].particles == &udecal_p && memcmp(segs, segs_snap, sizeof(segs)) == 0,
          "stereo left eye: beam and udecal preserved for right eye");

    /* Right eye teleporter subview */
    r_stereo_first_eye = false;
    r_teleport_view = true;
    PScript_DrawParticleTypes(0.0f);
    CHECK(draw_udecal_count == 3 && draw_beam_count == 6 && emit_calls == 0,
          "stereo right teleporter: draws die-0 without retiring");

    /* Right eye final pass */
    r_teleport_view = false;
    PScript_DrawParticleTypes(0.0f);
    CHECK(draw_udecal_count == 4 && draw_beam_count == 8 && emit_calls == 1,
          "stereo right eye: draws die-0 and fires one-shot emit once");
    CHECK(part_type[0].particles == NULL && (segs[0].flags & BS_DEAD),
          "stereo right eye: retires die-0 effects on final pass");
}

static void test_scene_frametime(void) {
    float dt;
    cl.time = 5.0;
    r_teleport_view = false;
    skyroom_drawing = false;
    dt = PScript_SceneFrameTime(); /* latches oldtime = 5.0 */
    CHECK(dt > 0.0f, "initial frametime advances");

    cl.time = 5.02;
    skyroom_drawing = true;
    dt = PScript_SceneFrameTime();
    CHECK(dt == 0.0f, "skyroom pass gets 0 frametime");
    skyroom_drawing = false;

    r_teleport_view = true;
    dt = PScript_SceneFrameTime();
    CHECK(dt == 0.0f, "teleporter pass gets 0 frametime");
    r_teleport_view = false;

    dt = PScript_SceneFrameTime();
    CHECK(fabsf(dt - 0.02f) < 1e-5f, "main pass still receives the full frame delta");

    dt = PScript_SceneFrameTime();
    CHECK(dt == 0.0f, "second eye in same frame receives 0 frametime");
}

int main(void) {
    test_normal_single_pass();
    test_subview_read_only_and_preservation(false, 1);
    test_subview_read_only_and_preservation(false, 3);
    test_subview_read_only_and_preservation(true, 1);
    test_stereo_both_eyes_with_teleporters();
    test_scene_frametime();
    puts("PASS: normal, teleporter subview, multiple subviews, skyroom, stereo eyes, read-only subviews, one-shot emit");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="qssm-particle-subview-") as temporary:
    work = Path(temporary)
    (work / "test.c").write_text(source, encoding="utf-8")
    compiler = shlex.split(os.environ.get("CC", "cl" if os.name == "nt" else "cc"))
    binary = work / ("test.exe" if os.name == "nt" else "test")
    command = (
        [*compiler, "/nologo", "/W3", "/O2", "test.c", f"/Fe:{binary}"]
        if Path(compiler[0]).stem.lower() == "cl"
        else [*compiler, "-std=c99", "-Wall", "-Wextra", "-O2", "-fsanitize=address,undefined", "test.c", "-lm", "-o", str(binary)]
    )
    subprocess.run(command, cwd=work, check=True)
    subprocess.run([str(binary)], cwd=work, check=True)
