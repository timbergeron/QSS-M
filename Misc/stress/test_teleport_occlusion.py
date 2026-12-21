"""Exercise production teleporter-view culling: screen bounds, queries, skipping.

r_telestyle 2/3 render a subview per teleporter plane. This compiles the real
R_TeleportScreenBounds, slot allocation, query read-back, skip decision and
per-face query allocation from Quake/gl_warp.c with stub GL functions, and
checks that:

* faces entirely behind the eye or projected off screen are dropped, faces
  crossing the eye plane keep the whole target, visible faces keep their rect;
* a plane is only skipped when its newest finished query saw no pixels, it has
  recent images for the current style, and its periodic refresh is not due;
  unknown, in-flight, overflowing, stale or unsupported cases always render;
* per-face queries reset per view, overflow conservatively, and slots are
  reused by plane with least-recently-seen eviction;
* refraction sharing pairs a slab's back face with the nearest parallel face in
  front of it (not too far, overlapping on screen, in front of the eye),
  widens that face's screen area and visibility to cover it, and a group only
  skips while every face in it is hidden;
* an earlier image is reused only while it holds what the view shows on the
  plane, and visible images take turns redrawing: evenly spread and never old
  at high frame rates, all of them in every view at low ones.

Compile with CC, or run from a Visual Studio developer shell on Windows.
"""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
warp = (ROOT / "Quake/gl_warp.c").read_text()


def function(declaration):
    start = warp.index(declaration)
    return warp[start:warp.index("\n}", start) + 2]


defines = "\n".join(re.findall(r"^#define (?:MAX_TELEPORT_PLANES|TELEPORT_\w+)\b.*$", warp, re.M))
plane_type = warp[warp.index("typedef struct\n{\n\tvec3_t normal, center;"):warp.index("} teleport_plane_t;") + len("} teleport_plane_t;")]

source = r'''
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define false 0
#define true 1
#define GL_SAMPLES_PASSED 0x8914
#define GL_QUERY_RESULT 0x8866
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#define CLAMP(lo, x, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define q_min(a,b) ((a) < (b) ? (a) : (b))
#define q_max(a,b) ((a) > (b) ? (a) : (b))
#define CHECK(cond, message) do { if (!(cond)) { printf("FAIL: %s (line %d)\n", message, __LINE__); exit(1); } } while (0)
typedef int qboolean;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef unsigned int GLenum;
typedef float vec3_t[3];
typedef float vec4_t[4];
typedef float mat4_t[16];
typedef struct { int contents; } mleaf_t;
typedef struct { int numverts; float verts[8][7]; } glpoly_t;
typedef struct { glpoly_t *polys; } msurface_t;
#define VectorCopy(a,b) ((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2])
static void Matrix4_Transform4(const float *m, const float *v, float *out) {
    int i; for (i = 0; i < 4; ++i) out[i] = m[i]*v[0] + m[4+i]*v[1] + m[8+i]*v[2] + m[12+i]*v[3];
}
/* stub GL queries */
static int next_id = 1, avail_of[256], samples_of[256], gen_fail;
static void GL_GenQueriesFunc(GLsizei n, GLuint *ids) { int i; for (i = 0; i < n; ++i) ids[i] = gen_fail ? 0 : (GLuint)next_id++; }
static void GL_GetQueryObjectuivFunc(GLuint id, GLenum pname, GLuint *out) {
    *out = pname == GL_QUERY_RESULT_AVAILABLE ? (GLuint)avail_of[id] : (GLuint)samples_of[id];
}
static qboolean gl_occlusion_able = true;
typedef unsigned char byte;
#define DotProduct(a,b) ((a)[0]*(b)[0]+(a)[1]*(b)[1]+(a)[2]*(b)[2])
static struct { vec3_t vieworg; } r_refdef;
static byte teleport_vis[64 * 2 * 4];
static int teleport_pvsbytes = 4;
static double realtime;
static struct { double time; } cl;
'''
source += defines + "\n" + plane_type + r'''
static teleport_plane_t teleport_planes[MAX_TELEPORT_PLANES];
static int teleport_numplanes;
static unsigned int teleport_frame = 1;
static mat4_t teleport_screenmatrix;
'''
for decl in ("static qboolean R_TeleportScreenBounds (",
             "static void R_TeleportResetPlane (",
             "static int R_TeleportAllocPlane (",
             "static void R_TeleportResolveQueries (",
             "static qboolean R_TeleportQueryHidden (",
             "static qboolean R_TeleportPlaneHidden (",
             "static GLuint R_TeleportFaceQuery (",
             "static qboolean R_TeleportRectsOverlap (",
             "static void R_TeleportSharePlanes (",
             "static qboolean R_TeleportGroupHidden (",
             "static qboolean R_TeleportPasses (",
             "static qboolean R_TeleportUnseen (",
             "static qboolean R_TeleportImageCovers (",
             "static double R_TeleportImageAge (",
             "static void R_TeleportScheduleImages ("):
    source += function(decl) + "\n"
source += r'''
/* perspective looking down +x from the origin: clip = (y, z, -, x) */
static void setup_view(void) {
    memset(teleport_screenmatrix, 0, sizeof(teleport_screenmatrix));
    teleport_screenmatrix[4] = 1;   /* column-major: clip x = world y */
    teleport_screenmatrix[9] = 1;   /* clip y = world z */
    teleport_screenmatrix[3] = 1;   /* clip w = world x */
}
static void quad(msurface_t *s, glpoly_t *p, float x0, float x1, float y0, float y1, float z0, float z1) {
    float v[4][3] = {{x0,y0,z0},{x1,y1,z0},{x1,y1,z1},{x0,y0,z1}}; int i;
    memset(p, 0, sizeof(*p)); p->numverts = 4;
    for (i = 0; i < 4; ++i) VectorCopy(v[i], p->verts[i]);
    s->polys = p;
}
static void bounds(void) {
    msurface_t s; glpoly_t p; float mn[2], mx[2];
    setup_view();
    quad(&s, &p, 100, 100, -10, 10, -10, 10);
    CHECK(R_TeleportScreenBounds(&s, NULL, mn, mx), "centred face must be kept");
    CHECK(fabsf(mn[0] - 0.45f) < 1e-4 && fabsf(mx[0] - 0.55f) < 1e-4, "screen rect of a visible face");
    quad(&s, &p, -100, -100, -10, 10, -10, 10);
    CHECK(!R_TeleportScreenBounds(&s, NULL, mn, mx), "face entirely behind the eye must be dropped");
    quad(&s, &p, 100, 100, 300, 400, -10, 10);
    CHECK(!R_TeleportScreenBounds(&s, NULL, mn, mx), "face projected right of the screen must be dropped");
    quad(&s, &p, 100, 100, -10, 10, -400, -300);
    CHECK(!R_TeleportScreenBounds(&s, NULL, mn, mx), "face projected below the screen must be dropped");
    quad(&s, &p, 100, 100, 50, 300, -10, 10);
    CHECK(R_TeleportScreenBounds(&s, NULL, mn, mx) && mx[0] == 1.0f, "face straddling the edge is kept and clamped");
    quad(&s, &p, -50, 50, -10, 10, -10, 10);
    CHECK(R_TeleportScreenBounds(&s, NULL, mn, mx) && mn[0] == 0 && mx[0] == 1 && mn[1] == 0 && mx[1] == 1,
          "face crossing the eye plane must keep the whole target");
}
static teleport_plane_t *fresh_plane(void) {
    teleport_plane_t *p = &teleport_planes[0];
    memset(teleport_planes, 0, sizeof(teleport_planes));
    teleport_numplanes = 1;
    return p;
}
static void issue(teleport_plane_t *p, int faces, int samples, int available) {
    int i;
    for (i = 0; i < faces; ++i) {
        GLuint q = R_TeleportFaceQuery(p);
        if (q) { samples_of[q] = samples; avail_of[q] = available; }
    }
}
static void hidden_decisions(void) {
    teleport_plane_t *p;
    int style = 2;
    /* never rendered: must render */
    p = fresh_plane(); teleport_frame = 10;
    CHECK(!R_TeleportPlaneHidden(p, 0, style == 3), "a plane without images must render");
    /* rendered at 10, drawn at 10 with zero pixels, resolved at 11 -> hidden */
    p->imageframe[0] = 10;
    issue(p, 2, 0, 1);
    teleport_frame = 11; R_TeleportResolveQueries();
    CHECK(p->resolvedframe == 10 && p->visibleframe < 10, "zero-pixel query must resolve as hidden");
    CHECK(R_TeleportPlaneHidden(p, 0, style == 3), "hidden plane with fresh images must skip");
    CHECK(!R_TeleportPlaneHidden(p, 0, 1), "a missing reflection image must render");
    gl_occlusion_able = false;
    CHECK(!R_TeleportPlaneHidden(p, 0, style == 3), "no query support must always render"); gl_occlusion_able = true;
    teleport_frame = 10 + TELEPORT_HIDDEN_REFRESH;
    CHECK(!R_TeleportPlaneHidden(p, 0, style == 3), "periodic refresh must re-render hidden planes");
    /* a resolved query that saw pixels makes it visible again */
    teleport_frame = 12; issue(p, 1, 5, 1);
    teleport_frame = 13; R_TeleportResolveQueries();
    CHECK(p->visibleframe == 12 && !R_TeleportPlaneHidden(p, 0, style == 3), "visible query must render");
    /* in-flight results are not trusted */
    p = fresh_plane(); teleport_frame = 20; p->imageframe[0] = 20;
    issue(p, 1, 0, 0);
    teleport_frame = 21; R_TeleportResolveQueries();
    CHECK(!p->resolvedframe && !R_TeleportPlaneHidden(p, 0, style == 3), "unavailable query must not skip");
    /* one of several faces unavailable: wait for all */
    p = fresh_plane(); teleport_frame = 30; p->imageframe[0] = 30;
    issue(p, 1, 0, 1); issue(p, 1, 0, 0);
    teleport_frame = 31; R_TeleportResolveQueries();
    CHECK(!p->resolvedframe, "partially available frame must stay unresolved");
    /* any face with pixels: visible */
    p = fresh_plane(); teleport_frame = 40; p->imageframe[0] = 40;
    issue(p, 1, 0, 1); issue(p, 1, 7, 1);
    teleport_frame = 41; R_TeleportResolveQueries();
    CHECK(p->visibleframe == 40 && !R_TeleportPlaneHidden(p, 0, style == 3), "a visible face makes the plane visible");
    /* too many faces: the unqueried ones count as visible */
    p = fresh_plane(); teleport_frame = 50; p->imageframe[0] = 50;
    issue(p, TELEPORT_FACE_QUERIES + 1, 0, 1);
    CHECK(p->queryoverflow[50 % TELEPORT_QUERY_RING], "extra faces must mark overflow");
    teleport_frame = 51; R_TeleportResolveQueries();
    CHECK(p->visibleframe == 50 && !R_TeleportPlaneHidden(p, 0, style == 3), "overflow must count as visible");
    /* query objects that cannot be created count as visible */
    p = fresh_plane(); teleport_frame = 60; p->imageframe[0] = 60;
    gen_fail = 1; issue(p, 1, 0, 1); gen_fail = 0;
    teleport_frame = 61; R_TeleportResolveQueries();
    CHECK(!R_TeleportPlaneHidden(p, 0, style == 3), "failed query creation must not skip");
    /* old zero result is not trusted */
    p = fresh_plane(); teleport_frame = 70; p->imageframe[0] = 70;
    issue(p, 1, 0, 1); teleport_frame = 71; R_TeleportResolveQueries();
    p->imageframe[0] = 70 + TELEPORT_QUERY_RING + 1;
    teleport_frame = 70 + TELEPORT_QUERY_RING + 2;
    CHECK(!R_TeleportPlaneHidden(p, 0, style == 3), "a stale zero result must not skip");
    /* current-view queries are never read back early */
    p = fresh_plane(); teleport_frame = 80; issue(p, 1, 0, 1); R_TeleportResolveQueries();
    CHECK(!p->resolvedframe, "the current view's queries must not be read");
    /* pre-jump in-flight queries drain their slot but never mark a plane hidden */
    p = fresh_plane(); teleport_frame = 90; p->imageframe[0] = 90;
    issue(p, 1, 0, 0);
    teleport_frame = 91; p->minqueryframe = 91; p->resolvedframe = 0;
    avail_of[p->query[90 % TELEPORT_QUERY_RING][0]] = 1;
    teleport_frame = 92; R_TeleportResolveQueries();
    CHECK(p->queryresolved[90 % TELEPORT_QUERY_RING], "pre-jump query slot must drain");
    CHECK(!p->resolvedframe && !R_TeleportQueryHidden(p), "pre-jump query must not hide plane");
    issue(p, 1, 0, 1);
    teleport_frame = 93; R_TeleportResolveQueries();
    CHECK(p->resolvedframe == 92 && R_TeleportQueryHidden(p), "post-jump zero query must hide plane");
}
static void slots(void) {
    int i, idx;
    memset(teleport_planes, 0, sizeof(teleport_planes)); teleport_numplanes = 0; teleport_frame = 100;
    for (i = 0; i < MAX_TELEPORT_PLANES; ++i) {
        idx = R_TeleportAllocPlane(); CHECK(idx == i, "free slots allocate in order");
        teleport_planes[idx].seenframe = 90 + i; teleport_planes[idx].image[0] = 1000 + i;
    }
    teleport_planes[5].seenframe = 50;
    idx = R_TeleportAllocPlane();
    CHECK(idx == 5, "full table must evict the least recently seen plane");
    for (i = 0; i < MAX_TELEPORT_PLANES; ++i) teleport_planes[i].seenframe = teleport_frame;
    CHECK(R_TeleportAllocPlane() < 0, "planes collected this view must never be evicted");
    teleport_planes[3].imageframe[0] = 7; teleport_planes[3].query[1][2] = 55;
    R_TeleportResetPlane(&teleport_planes[3]);
    CHECK(teleport_planes[3].image[0] == 1003 && teleport_planes[3].query[1][2] == 55 &&
          !teleport_planes[3].imageframe[0] && !teleport_planes[3].seenframe,
          "reset must forget the plane but keep its GL objects");
}
static teleport_plane_t *face(int i, float ny, float dist, float x0, float x1) {
    teleport_plane_t *p = &teleport_planes[i];
    p->normal[0] = 0; p->normal[1] = ny; p->normal[2] = 0; p->dist = dist;
    p->screenmins[0] = x0; p->screenmaxs[0] = x1; p->screenmins[1] = 0.4f; p->screenmaxs[1] = 0.6f;
    p->seenframe = teleport_frame;
    return p;
}
static void sharing(void) {
    int k;
    memset(teleport_planes, 0, sizeof(teleport_planes)); memset(teleport_vis, 0, sizeof(teleport_vis));
    teleport_frame = 200; teleport_numplanes = 6;
    r_refdef.vieworg[0] = r_refdef.vieworg[1] = r_refdef.vieworg[2] = 0;
    /* eye at y=0 looking at faces with normal -y: in front when dist <= -y */
    face(0, -1, -384, 0.40f, 0.50f);   /* back face, 384 away */
    face(1, -1, -370, 0.42f, 0.52f);   /* front face, 370 away, overlapping */
    face(2, -1, -300, 0.70f, 0.80f);   /* parallel, nearer, but elsewhere on screen */
    face(3, -1, -330, 0.41f, 0.49f);   /* parallel, overlapping, but 54 in front: too far */
    face(4, 1, 380, 0.40f, 0.50f);     /* facing away from the eye */
    face(5, -1, -500, 0.45f, 0.46f);   /* another back face 130 behind face 1: too far */
    for (k = 0; k < teleport_pvsbytes; ++k) teleport_vis[(0 * 2 + 1) * teleport_pvsbytes + k] = (byte)(1 << k);
    R_TeleportSharePlanes();
    CHECK(teleport_planes[0].shareof == 1, "back face must share the nearest overlapping front face");
    CHECK(teleport_planes[1].shareof == -1 && teleport_planes[2].shareof == -1 && teleport_planes[3].shareof == -1,
          "front, distant or offset faces must render their own images");
    CHECK(teleport_planes[4].shareof == -1, "faces pointing away never share");
    CHECK(teleport_planes[5].shareof == -1, "faces more than TELEPORT_SHARE_DEPTH apart never share");
    CHECK(teleport_planes[1].screenmins[0] <= 0.40f && teleport_planes[1].screenmaxs[0] >= 0.52f,
          "the shared face's target must cover both faces");
    for (k = 0; k < teleport_pvsbytes; ++k)
        CHECK(teleport_vis[(1 * 2 + 1) * teleport_pvsbytes + k] & (1 << k), "the shared face must see what the back face sees");
    /* the group only skips while every member is hidden */
    teleport_planes[1].imageframe[0] = teleport_planes[0].imageframe[0] = 200;
    teleport_planes[1].resolvedframe = teleport_planes[0].resolvedframe = 199;
    teleport_planes[1].visibleframe = 0; teleport_planes[0].visibleframe = 199;
    CHECK(!R_TeleportGroupHidden(1, 2), "a visible back face keeps its shared front face rendering");
    teleport_planes[0].visibleframe = 0;
    CHECK(R_TeleportGroupHidden(1, 2), "a fully hidden group may skip");
    teleport_planes[0].imageframe[0] = 0;   /* sharers never render their own refraction */
    CHECK(R_TeleportGroupHidden(1, 2), "a hidden sharer without its own images must not block skipping");
    teleport_planes[1].imageframe[0] = 0;
    CHECK(!R_TeleportGroupHidden(1, 2), "the rendering face still needs recent images to skip");
    teleport_planes[1].imageframe[0] = 200;
    CHECK(!R_TeleportGroupHidden(1, 3), "style 3 also needs the rendering face's reflection");
    teleport_planes[1].imageframe[1] = 200;
    CHECK(R_TeleportGroupHidden(1, 3), "with both images recent a hidden style 3 group may skip");
}
/* setup_view's camera moved to (x,y) and turned by an angle in degrees */
static void camera(float *m, float x, float y, float degrees) {
    float c = cosf(degrees * 0.0174532925f), s = sinf(degrees * 0.0174532925f);
    memset(m, 0, sizeof(mat4_t));
    m[0] = -s; m[4] = c; m[12] = s * x - c * y;
    m[9] = 1;
    m[3] = c; m[7] = s; m[15] = -c * x - s * y;
}
/* a wall at x=100 facing the eye, with its rect in the current view */
static void wall(teleport_plane_t *p, float halfwidth) {
    msurface_t s; glpoly_t poly;
    p->normal[0] = -1; p->normal[1] = p->normal[2] = 0; p->dist = -100;
    quad(&s, &poly, 100, 100, -halfwidth, halfwidth, -20, 20);
    CHECK(R_TeleportScreenBounds(&s, NULL, p->screenmins, p->screenmaxs), "test wall must be on screen");
}
static void render(teleport_plane_t *p, int image) {
    p->imageframe[image] = teleport_frame; p->imagetime[image] = realtime; p->imagecltime[image] = cl.time;
    memcpy(p->imagematrix[image], teleport_screenmatrix, sizeof(mat4_t));
    memcpy(p->imagemins[image], p->screenmins, sizeof(p->screenmins));
    memcpy(p->imagemaxs[image], p->screenmaxs, sizeof(p->screenmaxs));
}
static void covers(void) {
    teleport_plane_t *p = fresh_plane();
    camera(teleport_screenmatrix, 0, 0, 0); wall(p, 20); render(p, 0);
    CHECK(R_TeleportImageCovers(p, 0), "an unmoved view must reuse its image");
    camera(teleport_screenmatrix, 0, 0, 5); wall(p, 20);
    CHECK(R_TeleportImageCovers(p, 0), "a face fully on screen stays covered while turning");
    camera(teleport_screenmatrix, 20, 6, -4); wall(p, 20);
    CHECK(R_TeleportImageCovers(p, 0), "a face fully on screen stays covered while moving");
    camera(teleport_screenmatrix, 0, 0, 0); wall(p, 40);
    CHECK(!R_TeleportImageCovers(p, 0), "more of the plane than was rendered must render again");
    camera(teleport_screenmatrix, 0, 0, 0); wall(p, 400); render(p, 0);
    CHECK(R_TeleportImageCovers(p, 0), "a face filling the screen is covered while still");
    camera(teleport_screenmatrix, 0, 0, 0.5f); wall(p, 400);
    CHECK(R_TeleportImageCovers(p, 0), "a tiny turn stays within the slack");
    camera(teleport_screenmatrix, 0, 0, 5); wall(p, 400);
    CHECK(!R_TeleportImageCovers(p, 0), "turning towards an unrendered part must render again");
    camera(teleport_screenmatrix, 0, 0, 0); wall(p, 20);
    camera(p->imagematrix[0], 0, 0, 180);
    CHECK(!R_TeleportImageCovers(p, 0), "an image from a view facing away must not be used");
}
/* Three images on screen: refraction and reflection of one face, and the
 * reflection of the face behind it. A fourth plane has nothing to render. */
static struct { double rate[3], perview, oldest; int most; } sim;
static void simulate(double fps, double jitter, int style, int reuse, int forced) {
    static const int planes[3] = {0, 0, 1}, passes[3] = {0, 1, 1};
    int v, i, views = (int)(fps * 4), warm = views / 8, total = 0, counts[3] = {0, 0, 0};
    double start = 0;
    memset(&sim, 0, sizeof(sim));
    memset(teleport_planes, 0, sizeof(teleport_planes)); teleport_numplanes = 3;
    camera(teleport_screenmatrix, 0, 0, 0);
    for (v = 0; v < views; ++v) {
        /* an uneven but repeatable spread of frame times */
        double dt = (1 + jitter * sin(v * 2.399963)) / fps;
        int count = 0;
        ++teleport_frame; realtime += dt; cl.time += dt;
        if (v == warm) start = realtime - dt;
        for (i = 0; i < 3; ++i) { teleport_planes[i].seenframe = teleport_frame; teleport_planes[i].shareof = -1; wall(&teleport_planes[i], 20); }
        teleport_planes[1].shareof = 0;
        teleport_planes[2].slab_occluded = 1;
        if (forced >= 0) teleport_planes[planes[forced]].imageframe[passes[forced]] = 0;
        R_TeleportScheduleImages(style, reuse);
        for (i = 0; i < (style == 3 ? 3 : 1); ++i) {
            teleport_plane_t *p = &teleport_planes[planes[i]];
            if (!p->imagekeep[passes[i]]) { render(p, passes[i]); ++count; if (v >= warm) ++counts[i]; }
            CHECK(p->imageframe[passes[i]], "an image that was never rendered must not be kept");
            if (v >= warm) sim.oldest = q_max(sim.oldest, R_TeleportImageAge(p, passes[i]));
        }
        if (v >= warm) { total += count; sim.most = q_max(sim.most, count); }
    }
    for (i = 0; i < 3; ++i) sim.rate[i] = counts[i] / (realtime - start);
    sim.perview = (double)total / (views - warm);
}
static int rates(void) {
    static const double fps[] = {60, 144, 200, 240, 250, 300, 360, 480, 500, 720, 1000, 2000};
    static const double jitter[] = {0, 0.02, 0.10};
    int f, j, i, style, forced, bad = 0;
    for (style = 2; style <= 3; ++style)
        for (forced = -1; forced < (style == 3 ? 3 : 0); ++forced)
            for (j = 0; j < 3; ++j)
                for (f = 0; f < (int)(sizeof(fps) / sizeof(fps[0])); ++f) {
                    double want = q_min(fps[f], 1 / TELEPORT_IMAGE_INTERVAL);
                    simulate(fps[f], jitter[j], style, true, forced);
                    for (i = 0; i < (style == 3 ? 3 : 1); ++i) {
                        double expect = i == forced ? fps[f] : want;
                        /* an uneven rate right at the limit can only lose views, not make them up */
                        double low = fabs(fps[f] - 240) < 11 && jitter[j] > 0 ? 0.95 : 0.985;
                        if (sim.rate[i] < expect * low || sim.rate[i] > expect * 1.015) {
                            printf("BAD RATE: style %d, %.0f fps, jitter %.0f%%, forced %d: image %d at %.0f Hz, wanted %.0f\n",
                                style, fps[f], jitter[j] * 100, forced, i, sim.rate[i], expect);
                            ++bad;
                        }
                    }
                }
    return bad;
}
static void schedule(void) {
    int first, last;
    teleport_plane_t *p = fresh_plane();
    p->shareof = 0;
    CHECK(!R_TeleportPasses(p, 2, &first, &last), "style 2 renders nothing for a face sharing refraction");
    CHECK(R_TeleportPasses(p, 3, &first, &last) && first == 1 && last == 1, "style 3 still renders its reflection");
    CHECK(!rates(), "every image must refresh at the intended rate");
    simulate(720, 0, 3, true, -1);
    CHECK(sim.most == 1 && sim.oldest < 1.5 * TELEPORT_IMAGE_INTERVAL, "three images at 720 fps must take turns, one per view");
    simulate(720, 0.02, 3, true, -1);
    CHECK(sim.most == 1 && sim.oldest < 1.5 * TELEPORT_IMAGE_INTERVAL, "slightly uneven 720 fps must stay at one per view");
    simulate(2000, 0.02, 3, true, -1);
    CHECK(sim.most == 1 && sim.oldest < 1.5 * TELEPORT_IMAGE_INTERVAL, "faster views must not age images further");
    simulate(144, 0, 3, true, -1);
    CHECK(sim.perview == 3 && sim.oldest == 0, "below the refresh rate every view renders every image");
    simulate(720, 0, 3, false, -1);
    CHECK(sim.perview == 3, "several views per frame must not reuse images");
    simulate(720, 0, 3, true, -1);
    realtime += 1e12; ++teleport_frame;
    for (first = 0; first < 3; ++first) teleport_planes[first].seenframe = teleport_frame;
    R_TeleportScheduleImages(3, true);
    CHECK(!teleport_planes[0].imagekeep[0] && !teleport_planes[0].imagekeep[1] && !teleport_planes[1].imagekeep[1],
          "a clock jump must render everything");
    p = fresh_plane(); teleport_frame = 5000; p->seenframe = teleport_frame; p->shareof = -1;
    camera(teleport_screenmatrix, 0, 0, 0); wall(p, 20); render(p, 0); p->imageframe[0] = 4999; p->minqueryframe = 5000;
    R_TeleportScheduleImages(2, true);
    CHECK(!p->imagekeep[0], "a camera jump must render again");
}
int main(void) {
    bounds();
    covers();
    schedule();
    sharing();
    hidden_decisions();
    slots();
    puts("PASS: teleporter screen bounds, query read-back, skip decisions, face queries, slot reuse, face sharing and image reuse");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="qssm-teleocc-") as tmp:
    work = Path(tmp)
    (work / "test.c").write_text(source)
    cc = shlex.split(os.environ.get("CC", "cl" if os.name == "nt" else "cc"))
    binary = work / ("test.exe" if os.name == "nt" else "test")
    if Path(cc[0]).stem.lower() == "cl":
        command = [*cc, "/nologo", "/W3", "/O2", "test.c", f"/Fe:{binary}"]
    else:
        command = [*cc, "-std=c99", "-Wall", "-Wextra", "-O2", "test.c", "-o", str(binary), "-lm"]
    subprocess.run(command, cwd=work, check=True)
    subprocess.run([str(binary)], check=True)
