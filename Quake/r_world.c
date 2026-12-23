/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// r_world.c: world model rendering

#include "quakedef.h"
#include "view.h" // woods #fxaa

extern cvar_t gl_fullbrights, r_drawflat, gl_overbright, r_oldskyleaf, r_showtris; //johnfitz
extern cvar_t gl_zfix; // QuakeSpasm z-fighting fix
extern cvar_t r_flatlightstyles;
extern cvar_t r_drawcandle;
extern cvar_t gl_max_size;
extern cvar_t r_lightmap_extra4;
extern cvar_t r_textureless_dither;
extern cvar_t r_softemu;
extern cvar_t r_softemu_lightmap_banding;
cvar_t r_scenecache = {"r_scenecache",""};	//spike, an attempt to cope with abusive maps a bit better.

//tb -- scene cache statistics, see glquake.h. Diagnostic only, and absent
//from player builds: the renderer's hot paths must not carry profiling.

cvar_t r_bmodelcache = {"r_bmodelcache","1",CVAR_ARCHIVE};	//tb -- cache static index buffers for opaque moved bmodel entities.
cvar_t gl_bmodel_instancing = {"gl_bmodel_instancing", "1", CVAR_ARCHIVE};

typedef struct grass_presence_cache_s grass_presence_cache_t;

byte *SV_FatPVS (vec3_t org, qmodel_t *worldmodel);
#ifndef SDL_THREADS_DISABLED
static qboolean RSceneCache_Queue(byte *vis);
static void RSceneCache_Draw(qboolean water);
static qboolean RSceneCache_WillDraw(void);
static qboolean RSceneCache_HasTeleportChains(void);
static void RSceneCache_MarkTeleportSurfaces(void);
#endif
void RSceneCache_Shutdown(void);
static qboolean R_GrassBladesActive (void);
static int R_GrassBladeMode (void);
static qboolean R_SurfaceGrassActive (void);
static float R_GrassAnimTime (void);
static float R_GrassAmount (void);
static float R_GrassMovement (void);
static float R_GrassGustScale (void);
static qboolean R_TextureUsesSurfaceGrass (const texture_t *t);
static void R_TextureGrassBladeColors (const texture_t *t, vec3_t base, vec3_t tip);
static void R_SetGrassColorUniforms (const texture_t *t);
static float R_GrassWeatherNoise (float x, float y, unsigned int salt);
static qboolean R_GrassEntityAllowsGrass (const entity_t *ent);
static void R_DrawGrassBlades (qmodel_t *model, entity_t *ent, texchain_t chain);
static qboolean R_GrassSurfaceCanHaveBlades (const msurface_t *s);
static void R_GrassResetCachesIfWorldChanged (void);
static grass_presence_cache_t *R_GrassGetPresenceCache (qmodel_t *model, qboolean create);
static qboolean R_GrassPresenceCacheHasBladeSurfaces (const grass_presence_cache_t *cache);
static qboolean R_GrassSurfaceCanHaveBladesCached (const grass_presence_cache_t *cache, qmodel_t *model, const msurface_t *s);
#ifndef SDL_THREADS_DISABLED
static void R_GrassMarkSurfaceVisibleCached (grass_presence_cache_t *cache, qmodel_t *model, const msurface_t *s);
#endif
static int r_grass_scenecache_visframe;
extern qboolean lightmaps_skipupdates;
extern char	skybox_name[1024]; // woods -- #fastsky2
extern qboolean externalskyloaded; // woods -- #fastsky2

extern cvar_t r_skyspeed; // woods #skyspeed

static float Sky_GetTime (void) // woods #skyspeed
{
	float clamped_skyspeed = CLAMP(0, r_skyspeed.value, 100);
	return cl.time * clamped_skyspeed;
}

//==============================================================================
//
// SETUP CHAINS
//
//==============================================================================

// woods #caustics

typedef enum {
	ABOVE_WATER,
	IS_WATER,
	UNDER_WATER,
} surfacetype;

 GLuint causticsTexLoc;
 GLuint useCausticsTexLoc;

/*
When R_SetChainTextures names a model, the chain walks below visit only the
ascending texture indices it gives: the ones that model's surfaces use. Inline
models share the world's texture array, so a translucent func_wall would
otherwise walk hundreds of empty chains several times over. Textures outside
the list may hold stale chain_model entries meanwhile; the walks never look.
*/
static qmodel_t		*r_chaintexturemodel;
static const unsigned short	*r_chaintextures;
static int			r_numchaintextures;

void R_SetChainTextures (qmodel_t *model, const unsigned short *textures, int numtextures)
{
	r_chaintexturemodel = model;
	r_chaintextures = textures;
	r_numchaintextures = numtextures;
}

static FUNC_ALWAYSINLINE int R_ChainTextureCount (const qmodel_t *model)
{
	return model == r_chaintexturemodel ? r_numchaintextures : model->numtextures;
}

static FUNC_ALWAYSINLINE texture_t *R_ChainTexture (const qmodel_t *model, int i)
{
	return model->textures[model == r_chaintexturemodel ? r_chaintextures[i] : i];
}

/*
================
R_ClearTextureChains -- ericw 

clears texture chains for all textures used by the given model, and also
clears the lightmap chains
================
*/
void R_ClearTextureChains (qmodel_t *mod, texchain_t chain)
{
	int i;

	// set all chains to null
	for (i=0 ; i<mod->numtextures ; i++)
		if (mod->textures[i])
			mod->textures[i]->texturechains[chain] = NULL;

	// clear lightmap chains
	for (i=0 ; i<lightmap_count ; i++)
		lightmaps[i].polys = NULL;
}

/*
================
R_ChainSurface -- ericw -- adds the given surface to its texture chain
================
*/
void R_ChainSurface (msurface_t *surf, texchain_t chain)
{
	surf->texturechain = surf->texinfo->texture->texturechains[chain];
	surf->texinfo->texture->texturechains[chain] = surf;
}

/*
================
R_BackFaceCull -- johnfitz -- returns true if the surface is facing away from vieworg
================
*/
qboolean R_BackFaceCull (msurface_t *surf)
{
	double dot;

	if (r_refdef.csqc.projection.orthographic)
		dot = -DotProduct (vpn, surf->plane->normal);
	else if (surf->plane->type < 3)
		dot = r_refdef.vieworg[surf->plane->type] - surf->plane->dist;
	else
		dot = DotProduct (r_refdef.vieworg, surf->plane->normal) - surf->plane->dist;

	if ((dot < 0) ^ !!(surf->flags & SURF_PLANEBACK))
		return true;

	return false;
}

#ifndef SDL_THREADS_DISABLED
static void R_MarkGrassSurfaces (byte *vis)
{
	grass_presence_cache_t *presencecache;
	mleaf_t *leaf;
	msurface_t *surf, **mark;
	int i, j;

	if (!vis || !R_GrassBladesActive() || r_drawflat_cheatsafe || r_lightmap_cheatsafe)
		return;
	presencecache = R_GrassGetPresenceCache(cl.worldmodel, true);
	if (!R_GrassPresenceCacheHasBladeSurfaces(presencecache))
		return;

	r_grass_scenecache_visframe = r_visframecount;

	leaf = &cl.worldmodel->leafs[1];
	for (i = 0; i < cl.worldmodel->numleafs; i++, leaf++)
	{
		if (!(vis[i >> 3] & (1 << (i & 7))))
			continue;
		if (R_CullBox(leaf->minmaxs, leaf->minmaxs + 3))
			continue;

		if (leaf->contents != CONTENTS_SKY || r_oldskyleaf.value)
		{
			for (j = 0, mark = leaf->firstmarksurface; j < leaf->nummarksurfaces; j++, mark++)
			{
				surf = *mark;
				if (R_GrassSurfaceCanHaveBladesCached(presencecache, cl.worldmodel, surf))
					R_GrassMarkSurfaceVisibleCached(presencecache, cl.worldmodel, surf);
			}
		}
	}
}
#endif


/*
===============
R_MarkSurfaces -- johnfitz -- mark surfaces based on PVS and rebuild texture chains
===============
*/
void R_MarkSurfaces (void)
{
	byte		*vis;
	mleaf_t		*leaf;
	msurface_t	*surf, **mark;
	int			i, j;
	qboolean	nearwaterportal;
	static qmodel_t *dlightmodel;
	static int dlightframe;

	if (!r_teleport_view)
		dlightmodel = NULL; // also invalidates a stamp when a cached view begins a new map

	// choose vis data
	if (r_teleport_pvs)
		vis = r_teleport_pvs;
	else
	{
		// check this leaf for water portals
		// TODO: loop through all water surfs and use distance to leaf cullbox
		nearwaterportal = r_scenecache.value!=0;
		if (!nearwaterportal)
		{
			for (i=0, mark = r_viewleaf->firstmarksurface; i < r_viewleaf->nummarksurfaces; i++, mark++)
			{
				if ((*mark)->flags & SURF_DRAWTURB)
				{
					nearwaterportal = true;
					break;
				}
			}
		}

		if (r_refdef.csqc.projection.orthographic || r_novis.value || r_viewleaf->contents == CONTENTS_SOLID || r_viewleaf->contents == CONTENTS_SKY)
			vis = Mod_NoVisPVS (cl.worldmodel);
		else if (nearwaterportal)
			vis = SV_FatPVS (r_origin, cl.worldmodel);
		else
			vis = Mod_LeafPVS (r_viewleaf, cl.worldmodel);
	}

#ifndef SDL_THREADS_DISABLED
	if (r_teleport_view)
	{
		if (RSceneCache_Queue(vis))
		{
			if (r_telestyle_detail.value >= 2 && R_GrassBladesActive())
			{
				r_visframecount++;
				R_MarkGrassSurfaces(vis);
			}
			return;
		}
		lightmaps_skipupdates = false;
	}
#endif

	r_visframecount++;

	// client-side misc_emitter entities (main view only; they run once per frame)
	if (!r_teleport_view && !r_teleport_restoring && !r_powcam_drawing) // woods #powcam
		PScript_RunMapEmitters (vis);

	// clear lightmap chains
	for (i=0 ; i<lightmap_count ; i++)
		lightmaps[i].polys = NULL;

	// set all chains to null (even on scene-cache frames, because sky/teleport
	// passes still inspect world texturechains)
	for (i=0 ; i<cl.worldmodel->numtextures ; i++)
		if (cl.worldmodel->textures[i])
			cl.worldmodel->textures[i]->texturechains[chain_world] = NULL;

#ifndef SDL_THREADS_DISABLED
	if (!r_teleport_view)
	{
		if (RSceneCache_Queue(vis))
		{
			RSceneCache_MarkTeleportSurfaces();
			R_MarkGrassSurfaces(vis);
			return;
		}
		lightmaps_skipupdates = false;
	}
#endif

	/* A subview changes visibility, not world-space light influence. The first
	 * legacy walk after a cached main view still needs to mark the lights. */
	if (!r_teleport_view || dlightmodel != cl.worldmodel || dlightframe != r_framecount)
	{
		R_PushDlights ();
		dlightmodel = cl.worldmodel;
		dlightframe = r_framecount;
	}

	// iterate through leaves, marking surfaces
	leaf = &cl.worldmodel->leafs[1];
	for (i=0 ; i<cl.worldmodel->numleafs ; i++, leaf++)
	{
		if (vis[i>>3] & (1<<(i&7)))
		{
			if (R_CullBox(leaf->minmaxs, leaf->minmaxs + 3))
				continue;

			if (leaf->contents != CONTENTS_SKY || r_oldskyleaf.value)
				for (j=0, mark = leaf->firstmarksurface; j<leaf->nummarksurfaces; j++, mark++)
				{
					surf = *mark;
					if (surf->visframe != r_visframecount)
					{
						surf->visframe = r_visframecount;
						if (!R_CullBox(surf->mins, surf->maxs) && !R_BackFaceCull (surf))
						{
							rs_brushpolys++; //count wpolys here
							R_ChainSurface(surf, chain_world);
							R_RenderDynamicLightmaps(cl.worldmodel, surf);
						}
					}
				}

			// add static models
			if (leaf->efrags)
				R_StoreEfrags (&leaf->efrags);
		}
	}
}

//==============================================================================
//
// DRAW CHAINS
//
//==============================================================================

/*
=============
R_BeginTransparentDrawing -- ericw
=============
*/
static void R_BeginTransparentDrawing (float entalpha)
{
	if (entalpha < 1.0f)
	{
		glDepthMask (GL_FALSE);
		glEnable (GL_BLEND);
		
		if (FXAA_Enabled () && GL_BlendFuncSeparateFunc) // preserve transparency info for the frame's FXAA mode
		{
			// RGB: normal alpha blending, Alpha: copy source alpha
			GL_BlendFuncSeparateFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
		}
		else
		{
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); // Standard alpha blending
		}
		
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glColor4f (1,1,1,entalpha);
	}
}

/*
=============
R_EndTransparentDrawing -- ericw
=============
*/
static void R_EndTransparentDrawing (float entalpha)
{
	if (entalpha < 1.0f)
	{
		glDepthMask (GL_TRUE);
		glDisable (GL_BLEND);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glColor3f (1, 1, 1);
	}
}

/*
================
R_DrawTextureChains_ShowTris -- johnfitz
================
*/
void R_DrawTextureChains_ShowTris (qmodel_t *model, texchain_t chain)
{
	int			i;
	msurface_t	*s;
	texture_t	*t;
	glpoly_t	*p;

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);
		if (!t)
			continue;

		if (!gl_glsl_water_able && t->texturechains[chain] && (t->texturechains[chain]->flags & SURF_DRAWTURB))
		{
			for (s = t->texturechains[chain]; s; s = s->texturechain)
				for (p = s->polys->next; p; p = p->next)
				{
					DrawGLTriangleFan (p);
				}
		}
		else
		{
			for (s = t->texturechains[chain]; s; s = s->texturechain)
			{
				DrawGLTriangleFan (s->polys);
			}
		}
	}
}

/*
================
R_DrawTextureChains_Drawflat -- johnfitz
================
*/
void R_DrawTextureChains_Drawflat (qmodel_t *model, texchain_t chain)
{
	int			i;
	msurface_t	*s;
	texture_t	*t;
	glpoly_t	*p;

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);
		if (!t)
			continue;

		if (!gl_glsl_water_able  && t->texturechains[chain] && (t->texturechains[chain]->flags & SURF_DRAWTURB))
		{
			for (s = t->texturechains[chain]; s; s = s->texturechain)
				for (p = s->polys->next; p; p = p->next)
				{
					srand((unsigned int) (uintptr_t) p);
					glColor3f (rand()%256/255.0, rand()%256/255.0, rand()%256/255.0);
					DrawGLPoly (p);
					rs_brushpasses++;
				}
		}
		else
		{
			for (s = t->texturechains[chain]; s; s = s->texturechain)
			{
				srand((unsigned int) (uintptr_t) s->polys);
				glColor3f (rand()%256/255.0, rand()%256/255.0, rand()%256/255.0);
				DrawGLPoly (s->polys);
				rs_brushpasses++;
			}
		}
	}
	glColor3f (1,1,1);
	srand ((int) (cl.time * 1000));
}

/*
================
R_DrawTextureChains_Glow -- johnfitz
================
*/
void R_DrawTextureChains_Glow (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	int			i;
	msurface_t	*s;
	texture_t	*t;
	gltexture_t	*glt;
	qboolean	bound;

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || !(glt = R_TextureAnimation(t, ent != NULL ? ent->frame : 0)->fullbright))
			continue;

		bound = false;

		for (s = t->texturechains[chain]; s; s = s->texturechain)
		{
			if (!bound) //only bind once we are sure we need this texture
			{
				GL_Bind (glt);
				bound = true;
			}
			DrawGLPoly (s->polys);
			rs_brushpasses++;
		}
	}
}

//==============================================================================
//
// VBO SUPPORT
//
//==============================================================================

/*
================
R_NumSurfaceIndices / R_EmitSurfaceIndices -- woods #collinear

Every triangle-list emission for a VBO surface goes through these: a surface
whose plain fan would be degenerate carries a load-time triangulation
(tridata, see R_BuildSurfaceTriangulations) that must be used instead.
Thread-safe (the scene cache worker calls them). May return 0.
================
*/
unsigned int R_NumSurfaceIndices (const msurface_t *s)
{
	int nv;
	if (s->polys && s->polys->tridata)
		return 3 * (unsigned int)s->polys->numtris;
	nv = R_SurfaceVertCount (s);
	return nv >= 3 ? 3 * (unsigned int)(nv - 2) : 0;
}

unsigned int R_EmitSurfaceIndices (const msurface_t *s, unsigned int *dest)
{
	unsigned int base = (unsigned int)s->vbo_firstvert, i, n;
	if (s->polys && s->polys->tridata)
	{
		const unsigned short *t = s->polys->tridata;
		n = 3 * (unsigned int)s->polys->numtris;
		for (i = 0; i < n; i++)
			dest[i] = base + t[i];
		return n;
	}
	n = (unsigned int)R_SurfaceVertCount (s);
	if (n < 3)
		return 0;
	for (i = 2; i < n; i++)
	{
		*dest++ = base;
		*dest++ = base + i - 1;
		*dest++ = base + i;
	}
	return 3 * (n - 2);
}

static unsigned int R_NumTriangleIndicesForSurf (msurface_t *s)
{
	return R_NumSurfaceIndices (s);
}

/*
================
R_TriangleIndicesForSurf

Writes out the triangle indices needed to draw s as a triangle list.
The number of indices it will write is given by R_NumTriangleIndicesForSurf.
================
*/
static void R_TriangleIndicesForSurf (msurface_t *s, unsigned int *dest)
{
	R_EmitSurfaceIndices (s, dest);	// woods #collinear
}

#define MAX_BATCH_SIZE 65536

static unsigned int vbo_indices[MAX_BATCH_SIZE];
static unsigned int num_vbo_indices;

/*
================
R_ClearBatch
================
*/
static void R_ClearBatch ()
{
	num_vbo_indices = 0;
}

/*
================
R_SetCausticsProjection

Caustics are projected from world space so one continuous pattern runs across
texture seams regardless of each face's texinfo rotation, scale or shift.
The projection direction leans CAUSTICS_TILT degrees off vertical toward the
(1,1) diagonal, which gives all four axis-aligned wall orientations the same
limited stretch instead of smearing one pair into streaks. At zero tilt the
coordinates reduce to world xy / 64, the scale the texel-space version used.
The planes are uploaded in eye space (world planes times the inverse view
matrix), so brush entities pick up their transform for free. -- woods #caustics
================
*/
#define CAUSTICS_TILT 30.0f
static void R_SetCausticsProjection (GLint locs, GLint loct, GLint locup)
{
	static mat4_t cached_world_matrix;
	static qboolean cached_valid;
	static float cached_es[4], cached_et[4];
	int i, j;

	// world +z in eye space from the view matrix alone: gl_ModelViewMatrix would
	// include a rotated brush entity's own pitch/roll and misjudge floor vs wall
	if (locup != -1)
		GL_Uniform3fFunc (locup, r_world_matrix[8], r_world_matrix[9], r_world_matrix[10]);
	if (locs == -1 || loct == -1)
		return;

	if (!cached_valid || memcmp (cached_world_matrix, r_world_matrix, sizeof(cached_world_matrix)) != 0)
	{
		// cos(30 deg) and sin(30 deg) for CAUSTICS_TILT == 30.0f
		static const float ps[3] = { (0.86602540f + 1.0f) * 0.5f, (0.86602540f - 1.0f) * 0.5f, -0.5f * 0.70710678f };
		static const float pt[3] = { (0.86602540f - 1.0f) * 0.5f, (0.86602540f + 1.0f) * 0.5f, -0.5f * 0.70710678f };
		mat4_t inv;

		if (!Matrix4_Invert (r_world_matrix, inv))
			return;
		for (j = 0; j < 4; j++)
		{
			cached_es[j] = cached_et[j] = 0.0f;
			for (i = 0; i < 3; i++)
			{
				cached_es[j] += ps[i] * inv[j*4 + i] * (1.0f / 64.0f);
				cached_et[j] += pt[i] * inv[j*4 + i] * (1.0f / 64.0f);
			}
		}
		memcpy (cached_world_matrix, r_world_matrix, sizeof(cached_world_matrix));
		cached_valid = true;
	}
	GL_Uniform4fFunc (locs, cached_es[0], cached_es[1], cached_es[2], cached_es[3]);
	GL_Uniform4fFunc (loct, cached_et[0], cached_et[1], cached_et[2], cached_et[3]);
}

/*
================
R_FlushBatch

Draw the current batch if non-empty and clears it, ready for more R_BatchSurface calls.
================
*/
#define R_BATCH_EBO_RING 32
static GLuint gl_batch_ebos[R_BATCH_EBO_RING];
static unsigned int gl_batch_ebo_slot;

static void R_FlushBatch (surfacetype surftype) // woods #caustics
{
	if (num_vbo_indices > 0)
	{
		if (surftype == UNDER_WATER && gl_caustics.value && underwatertexture) // woods #caustics
		{
			GL_SelectTexture(GL_TEXTURE3);
			GL_Bind(underwatertexture);
			GL_Uniform1iFunc(useCausticsTexLoc, 1);
		}
		else if (surftype != IS_WATER) // the water programs don't have this uniform
			GL_Uniform1iFunc(useCausticsTexLoc, 0);

		if (gl_vbo_able && GL_GenBuffersFunc && GL_BufferDataFunc)
		{
			unsigned int slot = gl_batch_ebo_slot;
			gl_batch_ebo_slot = (slot + 1u) & (R_BATCH_EBO_RING - 1u);
			if (!gl_batch_ebos[slot])
				GL_GenBuffersFunc (1, &gl_batch_ebos[slot]);
			if (gl_batch_ebos[slot])
			{
				GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, gl_batch_ebos[slot]);
				GL_BufferDataFunc (GL_ELEMENT_ARRAY_BUFFER,
					(GLsizeiptr)((size_t)num_vbo_indices * sizeof(vbo_indices[0])),
					vbo_indices, GL_STREAM_DRAW);
				glDrawElements (GL_TRIANGLES, num_vbo_indices, GL_UNSIGNED_INT, (void *)0);
				GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
				num_vbo_indices = 0;
				return;
			}
		}

		glDrawElements (GL_TRIANGLES, num_vbo_indices, GL_UNSIGNED_INT, vbo_indices);
		num_vbo_indices = 0;
	}
}

/*
================
R_BatchSurface

Add the surface to the current batch, or just draw it immediately if we're not
using VBOs.
================
*/
static void R_BatchSurface (msurface_t *s, surfacetype surftype) // woods #caustics
{
	unsigned int num_surf_indices;

	num_surf_indices = R_NumTriangleIndicesForSurf (s);
	if (num_surf_indices-1u<=MAX_BATCH_SIZE)	//ericw's qbsp bugs out sometimes. don't crash.
	{
		if (num_vbo_indices + num_surf_indices > MAX_BATCH_SIZE)
			R_FlushBatch(surftype); // woods #caustics

		R_TriangleIndicesForSurf (s, &vbo_indices[num_vbo_indices]);
		num_vbo_indices += num_surf_indices;
	}
}

/*
================
R_DrawTextureChains_Multitexture -- johnfitz
================
*/
void R_DrawTextureChains_Multitexture (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	int			i, j;
	msurface_t	*s;
	texture_t	*t;
	float		*v;
	qboolean	bound;

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || t->texturechains[chain]->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE))
			continue;

		bound = false;
		for (s = t->texturechains[chain]; s; s = s->texturechain)
		{
			if (!bound) //only bind once we are sure we need this texture
			{
				GL_Bind ((R_TextureAnimation(t, ent != NULL ? ent->frame : 0))->gltexture);
					
				if (t->texturechains[chain]->flags & SURF_DRAWFENCE)
					glEnable (GL_ALPHA_TEST); // Flip alpha test back on
					
				GL_EnableMultitexture(); // selects TEXTURE1
				bound = true;
			}
			GL_Bind (lightmaps[s->lightmaptexturenum].texture);
			{
				const unsigned short *order;
				int n = GL_PolyBegin (s->polys, GL_POLYGON, &order);	// woods #collinear
				for (j=0 ; j<n ; j++)
				{
					v = GL_PolyVert (s->polys, order, j);
					GL_MTexCoord2fFunc (GL_TEXTURE0_ARB, v[3], v[4]);
					GL_MTexCoord2fFunc (GL_TEXTURE1_ARB, v[5], v[6]);
					glVertex3fv (v);
				}
			}
			glEnd ();
			rs_brushpasses++;
		}
		GL_DisableMultitexture(); // selects TEXTURE0

		if (bound && t->texturechains[chain]->flags & SURF_DRAWFENCE)
			glDisable (GL_ALPHA_TEST); // Flip alpha test back off
	}
}

/*
================
R_DrawTextureChains_NoTexture -- johnfitz

draws surfs whose textures were missing from the BSP
================
*/
void R_DrawTextureChains_NoTexture (qmodel_t *model, texchain_t chain)
{
	int			i;
	msurface_t	*s;
	texture_t	*t;
	qboolean	bound;

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || !(t->texturechains[chain]->flags & SURF_NOTEXTURE))
			continue;

		bound = false;

		for (s = t->texturechains[chain]; s; s = s->texturechain)
		{
			if (!bound) //only bind once we are sure we need this texture
			{
				GL_Bind (t->gltexture);
				bound = true;
			}
			DrawGLPoly (s->polys);
			rs_brushpasses++;
		}
	}
}

/*
================
R_DrawTextureChains_TextureOnly -- johnfitz
================
*/
void R_DrawTextureChains_TextureOnly (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	int			i;
	msurface_t	*s;
	texture_t	*t;
	qboolean	bound;

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || t->texturechains[chain]->flags & (SURF_DRAWTURB | SURF_DRAWSKY))
			continue;

		bound = false;

		for (s = t->texturechains[chain]; s; s = s->texturechain)
		{
			if (!bound) //only bind once we are sure we need this texture
			{
				GL_Bind ((R_TextureAnimation(t, ent != NULL ? ent->frame : 0))->gltexture);
					
				if (t->texturechains[chain]->flags & SURF_DRAWFENCE)
					glEnable (GL_ALPHA_TEST); // Flip alpha test back on
					
				bound = true;
			}
			DrawGLPoly (s->polys);
			rs_brushpasses++;
		}

		if (bound && t->texturechains[chain]->flags & SURF_DRAWFENCE)
			glDisable (GL_ALPHA_TEST); // Flip alpha test back off
	}
}

/*
================
GL_WaterAlphaForEntitySurface -- ericw
 
Returns the water alpha to use for the entity and surface combination.
================
*/
float GL_WaterAlphaForEntitySurface (entity_t *ent, msurface_t *s)
{
	float entalpha;
	if (ent == NULL || ent->alpha == ENTALPHA_DEFAULT)
		entalpha = GL_WaterAlphaForSurface(s);
	else
		entalpha = ENTALPHA_DECODE(ent->alpha);
	return entalpha;
}


static GLuint r_world_program;
static GLuint r_world_opaque_program;
static GLuint r_world_instanced_program;
extern GLuint gl_bmodel_vbo;
extern GLuint gl_bmodel_lmbounds_vbo;
extern GLuint gl_bmodel_instance_vbo;

// uniforms used in frag shader
static GLuint texLoc;
static GLuint LMTexLoc;
static GLuint fullbrightTexLoc;
static GLuint useFullbrightTexLoc;
static GLuint useOverbrightLoc;
static GLuint useAlphaTestLoc;
static GLuint useLightmapWideLoc;
static GLuint useLightmapOnlyLoc;
static GLuint useLightmapExtra4Loc;
static GLuint lightmapTexelSizeLoc;
static GLuint useTexturelessDitherLoc;
static GLint useLightmapBandingLoc = -1;
static GLuint alphaLoc;
GLuint clTimeLoc; // woods #caustics
static GLuint causticsOpacityLoc; // woods #caustics
static GLint causticsPlaneSLoc = -1; // woods #caustics
static GLint causticsPlaneTLoc = -1; // woods #caustics
static GLint causticsWorldUpLoc = -1; // woods #caustics
static GLint useGrassLoc; // woods #grass
static GLint grassAmountLoc; // woods #grass
static GLint grassTimeLoc; // woods #grass
static GLint grassBaseColorLoc; // woods #grass
static GLint grassTipColorLoc; // woods #grass
static GLint grassMovementLoc; // woods #grass
static GLint grassGustScaleLoc; // woods #grass
static GLint fogModeLoc;

// uniforms for r_world_opaque_program (no discard -> enables hardware Early-Z / HSR)
static GLint opaqueTexLoc = -1;
static GLint opaqueLMTexLoc = -1;
static GLint opaqueFullbrightTexLoc = -1;
static GLint opaqueCausticsTexLoc = -1;
static GLint opaqueUseFullbrightTexLoc = -1;
static GLint opaqueUseOverbrightLoc = -1;
static GLint opaqueUseCausticsTexLoc = -1;
static GLint opaqueUseGrassLoc = -1;
static GLint opaqueUseLightmapWideLoc = -1;
static GLint opaqueUseLightmapOnlyLoc = -1;
static GLint opaqueUseLightmapExtra4Loc = -1;
static GLint opaqueLightmapTexelSizeLoc = -1;
static GLint opaqueUseTexturelessDitherLoc = -1;
static GLint opaqueUseLightmapBandingLoc = -1;
static GLint opaqueAlphaLoc = -1;
static GLint opaqueClTimeLoc = -1;
static GLint opaqueCausticsOpacityLoc = -1;
static GLint opaqueCausticsPlaneSLoc = -1;
static GLint opaqueCausticsPlaneTLoc = -1;
static GLint opaqueCausticsWorldUpLoc = -1;
static GLint opaqueGrassAmountLoc = -1;
static GLint opaqueGrassTimeLoc = -1;
static GLint opaqueGrassBaseColorLoc = -1;
static GLint opaqueGrassTipColorLoc = -1;
static GLint opaqueGrassMovementLoc = -1;
static GLint opaqueGrassGustScaleLoc = -1;
static GLint opaqueFogModeLoc = -1;

static GLint instTexLoc;
static GLint instLMTexLoc;
static GLint instFullbrightTexLoc;
static GLint instCausticsTexLoc;
static GLint instUseFullbrightTexLoc;
static GLint instUseOverbrightLoc;
static GLint instUseAlphaTestLoc;
static GLint instUseCausticsTexLoc;
static GLint instUseGrassLoc;
static GLint instUseLightmapWideLoc;
static GLint instUseLightmapOnlyLoc;
static GLint instUseLightmapExtra4Loc;
static GLint instLightmapTexelSizeLoc;
static GLint instUseTexturelessDitherLoc;
static GLint instUseLightmapBandingLoc = -1;
static GLint instAlphaLoc;
static GLint instClTimeLoc;
static GLint instCausticsOpacityLoc;
static GLint instCausticsPlaneSLoc = -1;
static GLint instCausticsPlaneTLoc = -1;
static GLint instCausticsWorldUpLoc = -1;
static GLint instGrassAmountLoc;
static GLint instGrassTimeLoc;
static GLint instGrassBaseColorLoc;
static GLint instGrassTipColorLoc;
static GLint instGrassMovementLoc;
static GLint instGrassGustScaleLoc;
static GLint instFogModeLoc;
static GLuint r_brush_shadow_inst_program;
static GLint shadowInstFogModeLoc = -1;
static GLuint gl_bshadow_instance_vbo;
static GLuint r_grass_program; // woods #grass
static GLint grassGeomTimeLoc; // woods #grass
static GLint grassGeomMovementLoc; // woods #grass
static GLint grassGeomWindLoc; // woods #grass
static GLint grassGeomWindScrollLoc; // woods #grass
static GLint grassGeomBaseHeightLoc; // woods #grass
static GLint grassGeomFadeDistLoc; // woods #grass
static GLint grassGeomFogModeLoc;
static GLint grassGeomEyePosLoc;
static GLint grassGeomStaticModeLoc;
static GLint grassGeomStaticNormalLoc;
static GLint grassGeomStaticTangentLoc;
static GLint grassGeomStaticLodLoc;
static GLint grassGeomStaticCellWeightLoc;
static GLint grassGeomDLightCountLoc;
static GLint grassGeomDLightPosRadiusLoc;
static GLint grassGeomDLightColorMinLoc;

#define GRASS_SHADER_DLIGHTS 4 // woods #grass -- keep in sync with GLSL define


static struct
{
	GLuint program;

	GLuint light_scale;
	GLuint alpha_scale;
	GLuint time;
	GLuint eyepos;
	GLuint fogalpha;
	GLuint colour;
	GLint fogmode;
	GLint skyfogcolor;
	GLint use_extra4;
	GLint texel_size;
	GLint use_banding;
} r_water[4];	//

static qboolean r_grass_shader_attempted;
static qboolean r_brush_shadow_inst_attempted;
static qboolean r_water_attempted[countof(r_water)];

static struct
{
	GLuint world_vs, world_fs, world_opaque_fs, world_inst_vs;
	GLuint world_prog, world_opaque_prog, world_inst_prog;
	GLuint water_vs[countof(r_water)], water_fs[countof(r_water)], water_prog[countof(r_water)];
} r_world_pending;

static void GLWorld_EnsureShadowInstShader (void);
static void GLGrass_EnsureShaders (void);
static qboolean GLWater_EnsureShader (int mode);

static qboolean R_LightmapExtra4BoundsEnabled (void)
{
	// When the 2x prefiltered atlas is active, extra4 smoothing is already baked
	// into the lightmap texture and sampled with the regular single-tap shader path.
	if (R_LightmapExtra4Baked ())
		return false;
	// 1 = auto: skip maps whose lightmaps are already decoupled or finer than 16 texels per luxel; 2 = always
	if (r_teleport_view && r_telestyle_detail.value < 2)
		return false;
	if (r_lightmap_extra4.value == 1.0f && (!cl.worldmodel || cl.worldmodel->lightmap_modern))
		return false;
	return r_lightmap_extra4.value != 0.0f && gl_bmodel_lmbounds_vbo != 0 && !R_LightmapBandingActive ();
}

static void R_SetLightmapExtra4Uniforms (GLint use_loc, GLint texel_size_loc)
{
	if (use_loc >= 0)
		GL_Uniform1iFunc (use_loc, R_LightmapExtra4BoundsEnabled ());
	if (texel_size_loc >= 0)
		GL_Uniform2fFunc (texel_size_loc,
			1.0f / q_max(1, LMBLOCK_WIDTH), 1.0f / q_max(1, LMBLOCK_HEIGHT));
}

static void R_SetTexturelessDitherUniform (GLint loc)
{
	if (loc >= 0)
		GL_Uniform1iFunc (loc, gl_max_size.value == 1.0f && r_textureless_dither.value != 0.0f);
}

/*
=============
R_LightmapBandingActive -- ironwail r_softemu_lightmap_banding

-1 = auto (only with the undithered r_softemu 3), 0 = off, 1 = always.
Snaps lighting to texel centres and quantizes it to the 64 colormap
levels the software renderer used.
=============
*/
qboolean R_LightmapBandingActive (void)
{
	if (r_softemu_lightmap_banding.value > 0.0f)
		return true;
	return (int)r_softemu.value == 3 && r_softemu_lightmap_banding.value != 0.0f;
}

static void R_SetLightmapBandingUniform (GLint loc)
{
	if (loc >= 0)
		GL_Uniform1iFunc (loc, R_LightmapBandingActive ());
}

#ifndef vertAttrIndex
#define vertAttrIndex 0
#define texCoordsAttrIndex 1
#define LMCoordsAttrIndex 2
#define LMBoundsAttrIndex 7
#define instMat0AttrIndex 3
#define instMat1AttrIndex 4
#define instMat2AttrIndex 5
#define instMat3AttrIndex 6
#define instShadowAlphaAttrIndex 1
#endif

static void R_SetupLightmapBoundsAttrib (void)
{
	if (!R_LightmapExtra4BoundsEnabled ())
	{
		GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
		return;
	}

	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_lmbounds_vbo);
	GL_EnableVertexAttribArrayFunc (LMBoundsAttrIndex);
	GL_VertexAttribPointerFunc (LMBoundsAttrIndex, 4, GL_UNSIGNED_SHORT, GL_FALSE,
		4 * sizeof(unsigned short), (const void *)0);
}

static void R_EnableLightmapBoundsAttrib (qboolean enable)
{
	if (enable && R_LightmapExtra4BoundsEnabled ())
		GL_EnableVertexAttribArrayFunc (LMBoundsAttrIndex);
	else
		GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
}

typedef struct bmodel_drawbatch_s
{
	int				texture;
	int				lightmap;
	qboolean		underwater;
	unsigned int	flags;
	size_t			firstidx;
	size_t			numidx;
	unsigned int	*eboidx;
} bmodel_drawbatch_t;

typedef struct bmodel_drawcache_s
{
	qboolean			valid;
	qboolean			unsupported;
	qboolean			has_fence;
	qboolean			preserve_order_safe;
	unsigned int		generation;
	int					lightmap_count;
	unsigned int		brushpolys;
	size_t				totalidx;
	GLuint				ebo;
	int					numbatches;
	bmodel_drawbatch_t	*batches;
	byte				used_lightstyles[(MAX_LIGHTSTYLES + 7) >> 3];
	unsigned short		used_lightstyle_list[MAX_LIGHTSTYLES];
	int					num_used_lightstyles;
	int					lightstyle_values[MAX_LIGHTSTYLES];
	qboolean			has_cached_dlight;
	unsigned int		grass_checked_gen;
	qboolean			has_grass_blades;
	qboolean			has_surface_grass;
} bmodel_drawcache_t;

static unsigned int r_grass_settings_gen = 1;

extern unsigned int gl_bmodel_vbo_generation;

static size_t R_BModelDrawCache_DenseIndex (int texture, int lightmap, int underwater, int lmaps)
{
	return ((size_t)texture * 2u + (size_t)underwater) * (size_t)lmaps + (size_t)lightmap;
}

static void R_BModelDrawCache_MarkLightstyles (bmodel_drawcache_t *cache, const msurface_t *surf)
{
	int maps;

	for (maps = 0; maps < MAXLIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE; maps++)
	{
		unsigned short style = surf->styles[maps];
		byte mask;
		if (style >= MAX_LIGHTSTYLES)
			continue;
		mask = (byte)(1u << (style & 7));
		if (!(cache->used_lightstyles[style >> 3] & mask))
		{
			cache->used_lightstyles[style >> 3] |= mask;
			cache->used_lightstyle_list[cache->num_used_lightstyles++] = style;
		}
	}
}

static qboolean R_BModelDrawCache_SurfaceSupported (qmodel_t *model, msurface_t *surf)
{
	if (surf->numedges < 3)
		return true;
	if (surf->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_DRAWSKY | SURF_NOTEXTURE))
		return false;
	if (!surf->texinfo)
		return false;
	if ((unsigned int)surf->texinfo->materialidx >= (unsigned int)model->numtextures)
		return false;
	if (!model->textures[surf->texinfo->materialidx])
		return false;
	if ((unsigned int)surf->lightmaptexturenum >= (unsigned int)lightmap_count)
		return false;
	return true;
}

void R_BModelDrawCache_Cleanup (qmodel_t *mod)
{
	bmodel_drawcache_t *cache;

	if (!mod)
		return;
	cache = (bmodel_drawcache_t *)mod->bmodel_drawcache;
	if (!cache)
		return;

	if (cache->ebo && GL_DeleteBuffersFunc)
		GL_DeleteBuffersFunc (1, &cache->ebo);
	free (cache->batches);
	free (cache);
	mod->bmodel_drawcache = NULL;
}

void R_BModelDrawCache_CleanupAll (void)
{
	Mod_ForEachModel (R_BModelDrawCache_Cleanup);
}

static bmodel_drawcache_t *R_BModelDrawCache_Build (qmodel_t *model)
{
	bmodel_drawcache_t *cache;
	unsigned int *counts = NULL;
	unsigned int *fill = NULL;
	unsigned int *indices = NULL;
	int *batchmap = NULL;
	size_t dense_count, totalidx, lightmaps_per_texture;
	int i, j, tex, lm, uw, b;
	msurface_t *surf;

	R_BModelDrawCache_Cleanup (model);

	cache = (bmodel_drawcache_t *)calloc (1, sizeof(*cache));
	if (!cache)
		return NULL;
	model->bmodel_drawcache = cache;
	cache->generation = gl_bmodel_vbo_generation;
	cache->lightmap_count = lightmap_count;
	for (i = 0; i < MAX_LIGHTSTYLES; i++)
		cache->lightstyle_values[i] = INT_MIN;

	if (lightmap_count <= 0 || model->numtextures <= 0 || model->nummodelsurfaces <= 0)
		return cache;

	lightmaps_per_texture = (size_t)lightmap_count * 2u;
	if ((size_t)model->numtextures > ((size_t)-1) / lightmaps_per_texture)
		return cache;
	dense_count = (size_t)model->numtextures * lightmaps_per_texture;
	if (dense_count > ((size_t)-1) / sizeof(*counts))
		return cache;

	counts = (unsigned int *)calloc (dense_count, sizeof(*counts));
	if (!counts)
		return cache;

	for (i = 0, surf = model->surfaces + model->firstmodelsurface; i < model->nummodelsurfaces; i++, surf++)
	{
		size_t dense;
		unsigned int numidx;

		if (surf->numedges < 3)
			continue;
		if (!R_BModelDrawCache_SurfaceSupported (model, surf))
		{
			cache->unsupported = true;
			free (counts);
			return cache;
		}
		if (surf->numedges > INT_MAX / 3 + 2)
		{
			cache->unsupported = true;
			free (counts);
			return cache;
		}

		tex = surf->texinfo->materialidx;
		lm = surf->lightmaptexturenum;
		uw = (surf->flags & SURF_UNDERWATER) ? 1 : 0;
		dense = R_BModelDrawCache_DenseIndex (tex, lm, uw, lightmap_count);
		numidx = R_NumTriangleIndicesForSurf (surf);
		if (numidx > (unsigned int)INT_MAX || counts[dense] > (unsigned int)INT_MAX - numidx)
		{
			cache->unsupported = true;
			free (counts);
			return cache;
		}
		counts[dense] += numidx;
		cache->brushpolys++;
		R_BModelDrawCache_MarkLightstyles (cache, surf);
	}

	for (i = 0, totalidx = 0; (size_t)i < dense_count; i++)
	{
		if (!counts[i])
			continue;
		if (cache->numbatches == INT_MAX || totalidx > (size_t)-1 - counts[i])
		{
			cache->unsupported = true;
			free (counts);
			return cache;
		}
		cache->numbatches++;
		totalidx += counts[i];
	}
	cache->totalidx = totalidx;
	if (!cache->numbatches || !totalidx)
	{
		free (counts);
		return cache;
	}
	if (totalidx > ((size_t)-1) / sizeof(*indices))
	{
		cache->unsupported = true;
		free (counts);
		return cache;
	}

	cache->batches = (bmodel_drawbatch_t *)calloc ((size_t)cache->numbatches, sizeof(*cache->batches));
	batchmap = (int *)malloc (dense_count * sizeof(*batchmap));
	fill = (unsigned int *)calloc ((size_t)cache->numbatches, sizeof(*fill));
	indices = (unsigned int *)malloc (totalidx * sizeof(*indices));
	if (!cache->batches || !batchmap || !fill || !indices)
	{
		free (counts);
		free (batchmap);
		free (fill);
		free (indices);
		free (cache->batches);
		cache->batches = NULL;
		return cache;
	}

	for (i = 0; (size_t)i < dense_count; i++)
		batchmap[i] = -1;

	cache->preserve_order_safe = true;
	for (tex = 0, b = 0, totalidx = 0; tex < model->numtextures; tex++)
	{
		int tex_batches = 0;
		for (uw = 0; uw < 2; uw++)
		{
			for (lm = 0; lm < lightmap_count; lm++)
			{
				size_t dense = R_BModelDrawCache_DenseIndex (tex, lm, uw, lightmap_count);
				bmodel_drawbatch_t *batch;

				if (!counts[dense])
					continue;
				batchmap[dense] = b;
				batch = &cache->batches[b++];
				batch->texture = tex;
				batch->lightmap = lm;
				batch->underwater = uw != 0;
				batch->firstidx = totalidx;
				batch->numidx = counts[dense];
				batch->eboidx = (unsigned int *)(uintptr_t)(totalidx * sizeof(*indices));
				totalidx += counts[dense];
				tex_batches++;
			}
		}
		if (tex_batches > 1)
			cache->preserve_order_safe = false;
	}

	// Emit surfaces in reverse index order to match R_ChainSurface's LIFO texture chains,
	// preserving blend order on translucent brush models.
	for (i = model->nummodelsurfaces - 1; i >= 0; i--)
	{
		size_t dense;
		unsigned int numidx;
		bmodel_drawbatch_t *batch;

		surf = model->surfaces + model->firstmodelsurface + i;
		if (surf->numedges < 3)
			continue;

		tex = surf->texinfo->materialidx;
		lm = surf->lightmaptexturenum;
		uw = (surf->flags & SURF_UNDERWATER) ? 1 : 0;
		dense = R_BModelDrawCache_DenseIndex (tex, lm, uw, lightmap_count);
		j = batchmap[dense];
		if (j < 0)
			continue;

		batch = &cache->batches[j];
		numidx = R_NumTriangleIndicesForSurf (surf);
		R_TriangleIndicesForSurf (surf, indices + batch->firstidx + fill[j]);
		fill[j] += numidx;
		batch->flags |= surf->flags;
		if (surf->flags & SURF_DRAWFENCE)
			cache->has_fence = true;
	}

	GL_GenBuffersFunc (1, &cache->ebo);
	if (!cache->ebo)
	{
		free (counts);
		free (batchmap);
		free (fill);
		free (indices);
		free (cache->batches);
		cache->batches = NULL;
		cache->numbatches = 0;
		cache->totalidx = 0;
		return cache;
	}
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, cache->ebo);
	GL_BufferDataFunc (GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(cache->totalidx * sizeof(*indices)), indices, GL_STATIC_DRAW);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
	cache->valid = true;

	free (counts);
	free (batchmap);
	free (fill);
	free (indices);
	return cache;
}

static FUNC_ALWAYSINLINE bmodel_drawcache_t *R_BModelDrawCache_Get (qmodel_t *model)
{
	bmodel_drawcache_t *cache = (bmodel_drawcache_t *)model->bmodel_drawcache;

	if (cache && cache->generation == gl_bmodel_vbo_generation && cache->lightmap_count == lightmap_count)
		return cache->valid ? cache : NULL;
	if (cache)
		R_BModelDrawCache_Cleanup (model);
	cache = R_BModelDrawCache_Build (model);
	if (!cache || !cache->valid)
		return NULL;
	return cache;
}

static qboolean R_BModelDrawCache_LightstylesChanged (const bmodel_drawcache_t *cache)
{
	int i;

	for (i = 0; i < cache->num_used_lightstyles; i++)
	{
		unsigned short style = cache->used_lightstyle_list[i];
		if (cache->lightstyle_values[style] != d_lightstylevalue[style])
			return true;
	}
	return false;
}

static void R_BModelDrawCache_StoreLightstyles (bmodel_drawcache_t *cache)
{
	int i;

	for (i = 0; i < cache->num_used_lightstyles; i++)
	{
		unsigned short style = cache->used_lightstyle_list[i];
		cache->lightstyle_values[style] = d_lightstylevalue[style];
	}
}

static qboolean R_BModelDrawCache_HasActiveDlights (const entity_t *ent)
{
	typedef struct
	{
		vec3_t	origin;
		float	radius_sq;
	} cached_active_dlight_t;
	static int cached_frame = -1;
	static double cached_time = -1.0;
	static int num_active = 0;
	static cached_active_dlight_t active[MAX_DLIGHTS];
	int i;
	vec3_t mins, maxs;

	if (gl_flashblend.value || !r_dynamic.value || !ent)
		return false;

	if (r_framecount <= 0 || cached_frame != r_framecount || cached_time != cl.time)
	{
		num_active = 0;
		for (i = 0; i < MAX_DLIGHTS; i++)
		{
			float radius;
			if (cl_dlights[i].die < cl.time || !cl_dlights[i].radius || R_DlightStyleScale(&cl_dlights[i]) <= 0.0f)
				continue;
			radius = cl_dlights[i].radius;
			VectorCopy (cl_dlights[i].origin, active[num_active].origin);
			active[num_active].radius_sq = radius * radius;
			num_active++;
		}
		cached_frame = r_framecount;
		cached_time = cl.time;
	}

	if (!num_active)
		return false;

	R_GetEntityBounds (ent, mins, maxs);
	for (i = 0; i < num_active; i++)
	{
		const float *org = active[i].origin;
		float dist2 = 0.0f;
		int axis;

		for (axis = 0; axis < 3; axis++)
		{
			float delta = 0.0f;
			if (org[axis] < mins[axis])
				delta = mins[axis] - org[axis];
			else if (org[axis] > maxs[axis])
				delta = org[axis] - maxs[axis];
			dist2 += delta * delta;
		}
		if (dist2 <= active[i].radius_sq)
			return true;
	}
	return false;
}

static void R_BModelDrawCache_UpdateSurfaceLightmap (qmodel_t *model, msurface_t *fa)
{
	byte *base;
	int maps;
	int smax, tmax;

	if (fa->flags & SURF_DRAWTILED)
		return;

	for (maps = 0; maps < MAXLIGHTMAPS && fa->styles[maps] != INVALID_LIGHTSTYLE; maps++)
		if (d_lightstylevalue[fa->styles[maps]] != fa->cached_light[maps])
			goto dynamic;

	if (fa->dlightframe == r_framecount || fa->cached_dlight)
	{
dynamic:
		if (r_dynamic.value)
		{
			struct lightmap_s *lm = &lightmaps[fa->lightmaptexturenum];
			R_SurfaceLightmapDims (fa, &smax, &tmax);
			base = lm->pbodata;
			base += fa->light_t * LMBLOCK_WIDTH * lightmap_bytes + fa->light_s * lightmap_bytes;
			R_BuildLightMap (model, fa, base, LMBLOCK_WIDTH*lightmap_bytes, currententity, r_framecount, cl_dlights);
			R_LightmapMarkDirtyRect (lm, fa->light_s, fa->light_t, smax, tmax); // woods #lmrect -- after the bytes, see its comment
		}
	}
}

static void R_BModelDrawCache_UpdateLightmaps (qmodel_t *model, bmodel_drawcache_t *cache)
{
	int i;
	msurface_t *surf;
	qboolean has_cached_dlight = false;

	if (!r_dynamic.value)
	{
		cache->has_cached_dlight = false;
		return;
	}

	for (i = 0, surf = model->surfaces + model->firstmodelsurface; i < model->nummodelsurfaces; i++, surf++)
	{
		if (surf->numedges < 3)
			continue;
		if (surf->flags & SURF_DRAWTILED)
			continue;
		if ((unsigned int)surf->lightmaptexturenum >= (unsigned int)lightmap_count)
			continue;
		R_BModelDrawCache_UpdateSurfaceLightmap (model, surf);
		if (surf->cached_dlight)
			has_cached_dlight = true;
	}

	cache->has_cached_dlight = has_cached_dlight;
	R_BModelDrawCache_StoreLightstyles (cache);
}

static struct
{
	qboolean	active;
	qboolean	bound;
	GLuint		prog;
	GLint		locUseAlphaTest;
	GLint		locUseCaustics;
	int			last_lm;
	int			last_fb;
	int			last_grass;
	int			last_caustics;
	int			last_at;
	qboolean	grass_uniforms_set;
} r_opaque_bmodel_run;

void R_BeginOpaqueBModelRun (void)
{
	r_opaque_bmodel_run.active = true;
	r_opaque_bmodel_run.bound = false;
	r_opaque_bmodel_run.prog = 0;
}

void R_FlushOpaqueBModelRun (void)
{
	if (!r_opaque_bmodel_run.bound)
		return;
	if (r_opaque_bmodel_run.locUseAlphaTest != -1 && r_opaque_bmodel_run.last_at != 0)
		GL_Uniform1iFunc (r_opaque_bmodel_run.locUseAlphaTest, 0);
	if (r_opaque_bmodel_run.last_caustics != 0)
		GL_Uniform1iFunc (r_opaque_bmodel_run.locUseCaustics, 0);
	GL_DisableVertexAttribArrayFunc (vertAttrIndex);
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
	GL_UseProgramFunc (0);
	GL_SelectTexture (GL_TEXTURE0);
	GL_BindBuffer (GL_ARRAY_BUFFER, 0);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
	r_opaque_bmodel_run.bound = false;
	r_opaque_bmodel_run.prog = 0;
}

void R_EndOpaqueBModelRun (void)
{
	R_FlushOpaqueBModelRun ();
	r_opaque_bmodel_run.active = false;
}

qboolean R_DrawBModelDrawCache (qmodel_t *model, entity_t *ent)
{
	bmodel_drawcache_t *cache;
	const float entalpha = (ent != NULL) ? ENTALPHA_DECODE(ent->alpha) : 1.0f;
	const int overbright = !!gl_overbright.value;
	const int wide10bits = (gl_lightmap_format == GL_RGB10_A2);
	int i;
	int lasttex = -1, lastlm = -1, lastcaustics = -1, lastfullbright = -1, lastgrass = -1, lastalphatest = -1;
	texture_t *t, *animt;
	gltexture_t *fullbright = NULL;

	// External BSP models share the brush VBO and lightmap atlas too. Wait for
	// late model uploads before caching indices into those shared buffers.
	if (!r_bmodelcache.value || !ent || !model || model->type != mod_brush ||
		model->needload || lightmaps_latecached)
		return false;
	if (!gl_vbo_able || !GL_GenBuffersFunc || !GL_BufferDataFunc || !GL_DeleteBuffersFunc || !gl_bmodel_vbo)
		return false;
	if (r_world_program == 0 || r_drawflat_cheatsafe || r_fullbright_cheatsafe || r_lightmap_cheatsafe)
		return false;
	if (!gl_cull.value || entalpha < 1.0f || ent->effects)
		return false;

	cache = R_BModelDrawCache_Get (model);
	if (!cache)
		return false;

	if (R_BModelDrawCache_LightstylesChanged (cache) ||
		R_BModelDrawCache_HasActiveDlights (ent) ||
		cache->has_cached_dlight)
	{
		R_BModelDrawCache_UpdateLightmaps (model, cache);
		if (r_opaque_bmodel_run.bound)
		{
			GL_SelectTexture (GL_TEXTURE1);
			r_opaque_bmodel_run.last_lm = -1;
		}
		R_UploadLightmaps ();
	}

	{
	qboolean use_opaque;
	qboolean grass_surface_active;
	qboolean reuse_run;
	qboolean keep_bound;
	GLuint prog;
	GLint locUseFullbright, locUseOverbright, locUseCaustics, locUseGrass, locUseAlphaTest;
	GLint locUseLMWide, locUseLMOnly, locUseLMExtra4, locLMTexelSize, locUseTexDither, locUseLMBanding;
	GLint locAlpha, locClTime, locCausticsOpacity, locCausticsS, locCausticsT, locCausticsUp;
	GLint locGrassAmt, locGrassTime, locGrassBase, locGrassTip, locGrassMove, locGrassGust, locFogMode;

	use_opaque = !cache->has_fence && r_world_opaque_program != 0;
	if (use_opaque)
	{
		prog = r_world_opaque_program;
		locUseFullbright = opaqueUseFullbrightTexLoc;
		locUseOverbright = opaqueUseOverbrightLoc;
		locUseCaustics = opaqueUseCausticsTexLoc;
		locUseGrass = opaqueUseGrassLoc;
		locUseAlphaTest = -1;
		locUseLMWide = opaqueUseLightmapWideLoc;
		locUseLMOnly = opaqueUseLightmapOnlyLoc;
		locUseLMExtra4 = opaqueUseLightmapExtra4Loc;
		locLMTexelSize = opaqueLightmapTexelSizeLoc;
		locUseTexDither = opaqueUseTexturelessDitherLoc;
		locUseLMBanding = opaqueUseLightmapBandingLoc;
		locAlpha = opaqueAlphaLoc;
		locClTime = opaqueClTimeLoc;
		locCausticsOpacity = opaqueCausticsOpacityLoc;
		locCausticsS = opaqueCausticsPlaneSLoc;
		locCausticsT = opaqueCausticsPlaneTLoc;
		locCausticsUp = opaqueCausticsWorldUpLoc;
		locGrassAmt = opaqueGrassAmountLoc;
		locGrassTime = opaqueGrassTimeLoc;
		locGrassBase = opaqueGrassBaseColorLoc;
		locGrassTip = opaqueGrassTipColorLoc;
		locGrassMove = opaqueGrassMovementLoc;
		locGrassGust = opaqueGrassGustScaleLoc;
		locFogMode = opaqueFogModeLoc;
	}
	else
	{
		prog = r_world_program;
		locUseFullbright = (GLint)useFullbrightTexLoc;
		locUseOverbright = (GLint)useOverbrightLoc;
		locUseCaustics = (GLint)useCausticsTexLoc;
		locUseGrass = useGrassLoc;
		locUseAlphaTest = (GLint)useAlphaTestLoc;
		locUseLMWide = (GLint)useLightmapWideLoc;
		locUseLMOnly = (GLint)useLightmapOnlyLoc;
		locUseLMExtra4 = (GLint)useLightmapExtra4Loc;
		locLMTexelSize = (GLint)lightmapTexelSizeLoc;
		locUseTexDither = (GLint)useTexturelessDitherLoc;
		locUseLMBanding = useLightmapBandingLoc;
		locAlpha = (GLint)alphaLoc;
		locClTime = (GLint)clTimeLoc;
		locCausticsOpacity = (GLint)causticsOpacityLoc;
		locCausticsS = causticsPlaneSLoc;
		locCausticsT = causticsPlaneTLoc;
		locCausticsUp = causticsWorldUpLoc;
		locGrassAmt = grassAmountLoc;
		locGrassTime = grassTimeLoc;
		locGrassBase = grassBaseColorLoc;
		locGrassTip = grassTipColorLoc;
		locGrassMove = grassMovementLoc;
		locGrassGust = grassGustScaleLoc;
		locFogMode = fogModeLoc;
	}

	grass_surface_active = R_SurfaceGrassActive() && R_GrassEntityAllowsGrass(ent);
	reuse_run = r_opaque_bmodel_run.active && r_opaque_bmodel_run.bound && r_opaque_bmodel_run.prog == prog;

	if (!reuse_run)
	{
		if (r_opaque_bmodel_run.bound)
		{
			if (r_opaque_bmodel_run.locUseAlphaTest != -1 && r_opaque_bmodel_run.last_at != 0)
				GL_Uniform1iFunc (r_opaque_bmodel_run.locUseAlphaTest, 0);
			if (r_opaque_bmodel_run.last_caustics != 0)
				GL_Uniform1iFunc (r_opaque_bmodel_run.locUseCaustics, 0);
		}
		else
		{
			glDepthMask (GL_TRUE);
			glDisable (GL_BLEND);
			if (gl_cull.value)
				glEnable (GL_CULL_FACE);
			else
				glDisable (GL_CULL_FACE);
			GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
			GL_EnableVertexAttribArrayFunc (vertAttrIndex);
			GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
			GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);
			GL_VertexAttribPointerFunc (vertAttrIndex,      3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float *)0));
			GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(3 * sizeof(float)));
			GL_VertexAttribPointerFunc (LMCoordsAttrIndex,  2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(5 * sizeof(float)));
			R_SetupLightmapBoundsAttrib ();
		}

		GL_UseProgramFunc (prog);

		GL_Uniform1iFunc (locUseFullbright, 0);
		lastfullbright = 0;
		GL_Uniform1iFunc (locUseOverbright, overbright);
		GL_Uniform1iFunc (locUseCaustics, 0);
		lastcaustics = 0;
		GL_Uniform1iFunc (locUseGrass, 0);
		lastgrass = 0;
		if (locUseAlphaTest != -1)
		{
			GL_Uniform1iFunc (locUseAlphaTest, 0);
			lastalphatest = 0;
		}
		GL_Uniform1iFunc (locUseLMWide, wide10bits);
		GL_Uniform1iFunc (locUseLMOnly, 0);
		R_SetLightmapExtra4Uniforms (locUseLMExtra4, locLMTexelSize);
		R_SetTexturelessDitherUniform (locUseTexDither);
		R_SetLightmapBandingUniform (locUseLMBanding);
		GL_Uniform1fFunc (locAlpha, 1.0f);
		GL_Uniform1fFunc (locClTime, cl.time);
		R_SetCausticsProjection (locCausticsS, locCausticsT, locCausticsUp); // woods #caustics
		GL_Uniform1fFunc (locCausticsOpacity, gl_caustics.value);
		if (grass_surface_active)
		{
			GL_Uniform1fFunc (locGrassAmt, R_GrassAmount());
			GL_Uniform1fFunc (locGrassTime, R_GrassAnimTime());
			GL_Uniform1fFunc (locGrassMove, R_GrassMovement());
			GL_Uniform1fFunc (locGrassGust, R_GrassGustScale());
		}
		GL_Uniform1iFunc (locFogMode, Fog_GetMode());

		if (r_opaque_bmodel_run.active)
		{
			r_opaque_bmodel_run.bound = true;
			r_opaque_bmodel_run.prog = prog;
			r_opaque_bmodel_run.locUseAlphaTest = locUseAlphaTest;
			r_opaque_bmodel_run.locUseCaustics = locUseCaustics;
			r_opaque_bmodel_run.last_lm = -1;
			r_opaque_bmodel_run.grass_uniforms_set = grass_surface_active;
		}
	}
	else
	{
		lastlm = r_opaque_bmodel_run.last_lm;
		lastfullbright = r_opaque_bmodel_run.last_fb;
		lastgrass = r_opaque_bmodel_run.last_grass;
		lastcaustics = r_opaque_bmodel_run.last_caustics;
		lastalphatest = r_opaque_bmodel_run.last_at;
		if (grass_surface_active && !r_opaque_bmodel_run.grass_uniforms_set)
		{
			GL_Uniform1fFunc (locGrassAmt, R_GrassAmount());
			GL_Uniform1fFunc (locGrassTime, R_GrassAnimTime());
			GL_Uniform1fFunc (locGrassMove, R_GrassMovement());
			GL_Uniform1fFunc (locGrassGust, R_GrassGustScale());
			r_opaque_bmodel_run.grass_uniforms_set = true;
		}
	}

	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, cache->ebo);

	for (i = 0; i < cache->numbatches; i++)
	{
		bmodel_drawbatch_t *batch = &cache->batches[i];
		int usecaustics = batch->underwater && gl_caustics.value && underwatertexture;

		t = model->textures[batch->texture];
		if (!t)
			continue;
		animt = R_TextureAnimation (t, ent != NULL ? ent->frame : 0);

		if (batch->texture != lasttex)
		{
			int want_fb;
			int want_grass;

			GL_SelectTexture (GL_TEXTURE0);
			GL_Bind (animt->gltexture);

			want_fb = (gl_fullbrights.value && (fullbright = animt->fullbright)) ? 1 : 0;
			if (want_fb)
			{
				GL_SelectTexture (GL_TEXTURE2);
				GL_Bind (fullbright);
			}
			if (want_fb != lastfullbright)
			{
				GL_Uniform1iFunc (locUseFullbright, want_fb);
				lastfullbright = want_fb;
			}

			want_grass = (grass_surface_active && R_TextureUsesSurfaceGrass(t)) ? 1 : 0;
			if (want_grass)
			{
				vec3_t gbase, gtip;
				R_TextureGrassBladeColors(animt, gbase, gtip);
				if (locGrassBase != -1)
					GL_Uniform3fFunc(locGrassBase, gbase[0], gbase[1], gbase[2]);
				if (locGrassTip != -1)
					GL_Uniform3fFunc(locGrassTip, gtip[0], gtip[1], gtip[2]);
			}
			if (want_grass != lastgrass)
			{
				GL_Uniform1iFunc (locUseGrass, want_grass);
				lastgrass = want_grass;
			}

			lasttex = batch->texture;
		}

		if (locUseAlphaTest != -1)
		{
			int want_at = (batch->flags & SURF_DRAWFENCE) != 0;
			if (want_at != lastalphatest)
			{
				GL_Uniform1iFunc (locUseAlphaTest, want_at);
				lastalphatest = want_at;
			}
		}

		if (batch->lightmap != lastlm)
		{
			GL_SelectTexture (GL_TEXTURE1);
			GL_Bind (lightmaps[batch->lightmap].texture);
			lastlm = batch->lightmap;
		}

		if (usecaustics != lastcaustics)
		{
			if (usecaustics)
			{
				GL_SelectTexture (GL_TEXTURE3);
				GL_Bind (underwatertexture);
			}
			GL_Uniform1iFunc (locUseCaustics, usecaustics);
			lastcaustics = usecaustics;
		}

		glDrawElements (GL_TRIANGLES, (GLsizei)batch->numidx, GL_UNSIGNED_INT, batch->eboidx);
		rs_brushpasses++;
	}

	rs_brushpolys += cache->brushpolys;

	keep_bound = r_opaque_bmodel_run.active && !R_GrassBladesActive ();
	if (keep_bound)
	{
		r_opaque_bmodel_run.last_lm = lastlm;
		r_opaque_bmodel_run.last_fb = lastfullbright;
		r_opaque_bmodel_run.last_grass = lastgrass;
		r_opaque_bmodel_run.last_caustics = lastcaustics;
		r_opaque_bmodel_run.last_at = lastalphatest;
		return true;
	}

	if (r_opaque_bmodel_run.bound)
	{
		r_opaque_bmodel_run.last_at = lastalphatest;
		r_opaque_bmodel_run.last_caustics = lastcaustics;
		R_FlushOpaqueBModelRun ();
	}
	else
	{
		if (locUseAlphaTest != -1 && lastalphatest != 0)
			GL_Uniform1iFunc (locUseAlphaTest, 0);
		if (lastcaustics != 0)
			GL_Uniform1iFunc (locUseCaustics, 0);
		GL_DisableVertexAttribArrayFunc (vertAttrIndex);
		GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
		GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
		GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
		GL_UseProgramFunc (0);
		GL_SelectTexture (GL_TEXTURE0);
		GL_BindBuffer (GL_ARRAY_BUFFER, 0);
		GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
	}
	}

	R_DrawGrassBlades (model, ent, chain_model);
	return true;
}

typedef struct bmodel_instance_data_s
{
	float matrix[16];
} bmodel_instance_data_t;

static bmodel_instance_data_t *r_bmodel_instance_data;
static entity_t **r_bmodel_group_ents;
static int r_bmodel_instancing_capacity;

void R_DeleteBrushModelInstancingBuffers (void)
{
	if (gl_bmodel_instance_vbo && GL_DeleteBuffersFunc)
	{
		GL_DeleteBuffersFunc (1, &gl_bmodel_instance_vbo);
		gl_bmodel_instance_vbo = 0;
		GL_ClearBufferBindings ();
	}
	if (gl_bshadow_instance_vbo && GL_DeleteBuffersFunc)
	{
		GL_DeleteBuffersFunc (1, &gl_bshadow_instance_vbo);
		gl_bshadow_instance_vbo = 0;
		GL_ClearBufferBindings ();
	}
	if (GL_DeleteBuffersFunc)
	{
		int bi;
		qboolean deleted_batch = false;
		for (bi = 0; bi < R_BATCH_EBO_RING; bi++)
		{
			if (gl_batch_ebos[bi])
			{
				GL_DeleteBuffersFunc (1, &gl_batch_ebos[bi]);
				gl_batch_ebos[bi] = 0;
				deleted_batch = true;
			}
		}
		gl_batch_ebo_slot = 0;
		if (deleted_batch)
			GL_ClearBufferBindings ();
	}

	free (r_bmodel_instance_data);
	free (r_bmodel_group_ents);
	r_bmodel_instance_data = NULL;
	r_bmodel_group_ents = NULL;
	r_bmodel_instancing_capacity = 0;
}

static qboolean R_ReserveBModelInstancingBuffers (int count)
{
	bmodel_instance_data_t *new_instances;
	entity_t **new_ents;

	if (count <= r_bmodel_instancing_capacity)
		return true;

	new_instances = (bmodel_instance_data_t *)realloc (r_bmodel_instance_data, (size_t)count * sizeof(*new_instances));
	if (!new_instances)
		return false;
	r_bmodel_instance_data = new_instances;

	new_ents = (entity_t **)realloc (r_bmodel_group_ents, (size_t)count * sizeof(*new_ents));
	if (!new_ents)
		return false;

	r_bmodel_group_ents = new_ents;
	r_bmodel_instancing_capacity = count;
	return true;
}

qboolean R_BrushShadowInst_Available (void)
{
	if (!gl_bmodel_instancing.value || !gl_bmodel_instancing_able ||
		!r_shadows_buffered.value || !gl_vbo_able || !gl_bmodel_vbo ||
		!GL_DrawElementsInstancedFunc || !GL_VertexAttribDivisorFunc)
		return false;
	GLWorld_EnsureShadowInstShader ();
	return r_brush_shadow_inst_program != 0;
}

qboolean R_BrushShadowInst_Upload (const bshadow_inst_data_t *data, int count)
{
	if (count <= 0 || !data || !GL_GenBuffersFunc || !GL_BufferDataFunc)
		return false;
	if (!gl_bshadow_instance_vbo)
		GL_GenBuffersFunc (1, &gl_bshadow_instance_vbo);
	if (!gl_bshadow_instance_vbo)
		return false;
	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bshadow_instance_vbo);
	GL_BufferDataFunc (GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)count * sizeof(*data)), data, GL_STREAM_DRAW);
	GL_BindBuffer (GL_ARRAY_BUFFER, 0);
	return true;
}

void R_BrushShadowInst_Begin (void)
{
	glDepthMask (GL_FALSE);
	glEnable (GL_BLEND);
	glDisable (GL_CULL_FACE);
	glEnable (GL_POLYGON_OFFSET_FILL);
	glPolygonOffset (-1, -2);

	GL_UseProgramFunc (r_brush_shadow_inst_program);
	GL_Uniform1iFunc (shadowInstFogModeLoc, Fog_GetMode());
	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
	GL_EnableVertexAttribArrayFunc (vertAttrIndex);
	GL_VertexAttribPointerFunc (vertAttrIndex, 3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (void *)0);

	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bshadow_instance_vbo);
	GL_EnableVertexAttribArrayFunc (instMat0AttrIndex);
	GL_EnableVertexAttribArrayFunc (instMat1AttrIndex);
	GL_EnableVertexAttribArrayFunc (instMat2AttrIndex);
	GL_EnableVertexAttribArrayFunc (instMat3AttrIndex);
	GL_EnableVertexAttribArrayFunc (instShadowAlphaAttrIndex);
	GL_VertexAttribDivisorFunc (instMat0AttrIndex, 1);
	GL_VertexAttribDivisorFunc (instMat1AttrIndex, 1);
	GL_VertexAttribDivisorFunc (instMat2AttrIndex, 1);
	GL_VertexAttribDivisorFunc (instMat3AttrIndex, 1);
	GL_VertexAttribDivisorFunc (instShadowAlphaAttrIndex, 1);
	if (GL_DrawElementsInstancedBaseInstanceFunc)
	{
		const GLsizei stride = (GLsizei)sizeof(bshadow_inst_data_t);
		GL_VertexAttribPointerFunc (instMat0AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(sizeof(float) * 0));
		GL_VertexAttribPointerFunc (instMat1AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(sizeof(float) * 4));
		GL_VertexAttribPointerFunc (instMat2AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(sizeof(float) * 8));
		GL_VertexAttribPointerFunc (instMat3AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(sizeof(float) * 12));
		GL_VertexAttribPointerFunc (instShadowAlphaAttrIndex, 1, GL_FLOAT, GL_FALSE, stride, (void *)(sizeof(float) * 16));
	}
}

void R_BrushShadowInst_DrawRun (GLuint ebo, int numindexes, int first_inst, int count, GLuint *last_ebo)
{
	if (!GL_DrawElementsInstancedBaseInstanceFunc)
	{
		const size_t base = (size_t)first_inst * sizeof(bshadow_inst_data_t);
		const GLsizei stride = (GLsizei)sizeof(bshadow_inst_data_t);

		GL_VertexAttribPointerFunc (instMat0AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(base + sizeof(float) * 0));
		GL_VertexAttribPointerFunc (instMat1AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(base + sizeof(float) * 4));
		GL_VertexAttribPointerFunc (instMat2AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(base + sizeof(float) * 8));
		GL_VertexAttribPointerFunc (instMat3AttrIndex, 4, GL_FLOAT, GL_FALSE, stride, (void *)(base + sizeof(float) * 12));
		GL_VertexAttribPointerFunc (instShadowAlphaAttrIndex, 1, GL_FLOAT, GL_FALSE, stride, (void *)(base + sizeof(float) * 16));
	}

	if (*last_ebo != ebo)
	{
		GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, ebo);
		*last_ebo = ebo;
	}
	if (GL_DrawElementsInstancedBaseInstanceFunc)
		GL_DrawElementsInstancedBaseInstanceFunc (GL_TRIANGLES, numindexes, GL_UNSIGNED_INT, (void *)0, count, (GLuint)first_inst);
	else
		GL_DrawElementsInstancedFunc (GL_TRIANGLES, numindexes, GL_UNSIGNED_INT, (void *)0, count);
}

void R_BrushShadowInst_End (void)
{
	GL_VertexAttribDivisorFunc (instMat0AttrIndex, 0);
	GL_VertexAttribDivisorFunc (instMat1AttrIndex, 0);
	GL_VertexAttribDivisorFunc (instMat2AttrIndex, 0);
	GL_VertexAttribDivisorFunc (instMat3AttrIndex, 0);
	GL_VertexAttribDivisorFunc (instShadowAlphaAttrIndex, 0);
	GL_DisableVertexAttribArrayFunc (instShadowAlphaAttrIndex);
	GL_DisableVertexAttribArrayFunc (instMat3AttrIndex);
	GL_DisableVertexAttribArrayFunc (instMat2AttrIndex);
	GL_DisableVertexAttribArrayFunc (instMat1AttrIndex);
	GL_DisableVertexAttribArrayFunc (instMat0AttrIndex);
	GL_DisableVertexAttribArrayFunc (vertAttrIndex);
	GL_UseProgramFunc (0);
	GL_BindBuffer (GL_ARRAY_BUFFER, 0);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);

	glDisable (GL_BLEND);
	glDepthMask (GL_TRUE);
	if (gl_cull.value)
		glEnable (GL_CULL_FACE);
	else
		glDisable (GL_CULL_FACE);
	glDisable (GL_POLYGON_OFFSET_FILL);
}

static qboolean R_ModelHasActiveGrassBlades (qmodel_t *model)
{
	if (!R_GrassBladesActive())
		return false;
	return R_GrassPresenceCacheHasBladeSurfaces(R_GrassGetPresenceCache(model, true));
}

static qboolean R_CanInstanceBrushEntity (entity_t *ent, bmodel_drawcache_t **cache_out)
{
	qmodel_t *model;
	bmodel_drawcache_t *cache;

	if (cache_out)
		*cache_out = NULL;
	if (!gl_bmodel_instancing_able || !gl_bmodel_instancing.value || !r_world_instanced_program)
		return false;
	if (!r_bmodelcache.value || !gl_vbo_able || !gl_bmodel_vbo || lightmaps_latecached)
		return false;
	if (!gl_cull.value || r_drawflat_cheatsafe || r_fullbright_cheatsafe || r_lightmap_cheatsafe)
		return false;
	if (!ent || !(model = ent->model) || model->type != mod_brush || model->needload)
		return false;
	if (model->nummodelsurfaces <= 0)
		return false;
	// Scene-cache skip bits only describe inline models of the current world.
	if (model->submodelof == cl.worldmodel && skipsubmodels &&
		(skipsubmodels[model->submodelidx >> 3] & (1u << (model->submodelidx & 7))))
		return false;
	if (ENTALPHA_DECODE(ent->alpha) < 1.0f || ent->effects)
		return false;

	cache = R_BModelDrawCache_Get(model);
	if (!cache || cache->unsupported || cache->has_cached_dlight)
		return false;
	if (R_BModelDrawCache_HasActiveDlights(ent))
		return false;

	if (R_GrassEntityAllowsGrass(ent))
	{
		if (cache->grass_checked_gen != r_grass_settings_gen)
		{
			int i;
			cache->has_grass_blades = R_ModelHasActiveGrassBlades(model);
			cache->has_surface_grass = false;
			if (!cache->has_grass_blades)
			{
				for (i = 0; i < cache->numbatches; i++) // the instanced program doesn't implement the shader-grass tint
				{
					texture_t *t = model->textures[cache->batches[i].texture];
					if (t && R_TextureUsesSurfaceGrass(t))
					{
						cache->has_surface_grass = true;
						break;
					}
				}
			}
			cache->grass_checked_gen = r_grass_settings_gen;
		}
		if (cache->has_grass_blades || cache->has_surface_grass)
			return false;
	}

	if (cache_out)
		*cache_out = cache;
	return true;
}

static int R_CompareInstancedBrushEntities (const void *lhs, const void *rhs)
{
	const entity_t *const *a = (const entity_t *const *)lhs;
	const entity_t *const *b = (const entity_t *const *)rhs;
	uintptr_t modela = (uintptr_t)(*a)->model;
	uintptr_t modelb = (uintptr_t)(*b)->model;

	if (modela < modelb)
		return -1;
	if (modela > modelb)
		return 1;
	if ((*a)->frame < (*b)->frame)
		return -1;
	if ((*a)->frame > (*b)->frame)
		return 1;
	if ((uintptr_t)(*a) < (uintptr_t)(*b))
		return -1;
	if ((uintptr_t)(*a) > (uintptr_t)(*b))
		return 1;
	return 0;
}

static void R_BuildBrushModelMatrix (const entity_t *ent, float *matrix)
{
	vec3_t angles;
	vec3_t forward, right, up;
	vec3_t origin;
	float scale;
	float zofs;

	VectorCopy(ent->origin, origin);
	if (R_BrushModelZFix (ent))
	{
		origin[0] -= DIST_EPSILON;
		origin[1] -= DIST_EPSILON;
		origin[2] -= DIST_EPSILON;
	}

	VectorCopy(ent->angles, angles);
	AngleVectors(angles, forward, right, up);

	scale = 1.0f;
	zofs = 0.0f;
	if (ent->netstate.scale != ENTSCALE_DEFAULT)
	{
		scale = ENTSCALE_DECODE(ent->netstate.scale);

		switch ((ent->netstate.drawflags >> 5) & 3)
		{
		case 0:
			zofs = (ent->model->mins[2] + ent->model->maxs[2]) * 0.5f * (1.0f - scale);
			break;
		case 1:
			zofs = ent->model->mins[2] * (1.0f - scale);
			break;
		case 2:
			zofs = ent->model->maxs[2] * (1.0f - scale);
			break;
		default:
			break;
		}
	}

	if (zofs != 0.0f)
	{
		origin[0] += up[0] * zofs;
		origin[1] += up[1] * zofs;
		origin[2] += up[2] * zofs;
	}

	matrix[0] = forward[0] * scale;
	matrix[1] = forward[1] * scale;
	matrix[2] = forward[2] * scale;
	matrix[3] = 0.0f;

	matrix[4] = -right[0] * scale;
	matrix[5] = -right[1] * scale;
	matrix[6] = -right[2] * scale;
	matrix[7] = 0.0f;

	matrix[8] = up[0] * scale;
	matrix[9] = up[1] * scale;
	matrix[10] = up[2] * scale;
	matrix[11] = 0.0f;

	matrix[12] = origin[0];
	matrix[13] = origin[1];
	matrix[14] = origin[2];
	matrix[15] = 1.0f;
}

static void R_DrawBrushModelInstancedGroup (entity_t **ents, int count)
{
	bmodel_drawcache_t *cache;
	const int overbright = !!gl_overbright.value;
	const int wide10bits = (gl_lightmap_format == GL_RGB10_A2);
	qmodel_t *model;
	texture_t *t, *animt;
	gltexture_t *fullbright = NULL;
	int frame;
	int i;
	int lasttex = -1, lastlm = -1, lastcaustics = -1;

	if (count <= 1)
	{
		if (count == 1)
			R_DrawBrushModel(ents[0]);
		return;
	}
	if (!R_CanInstanceBrushEntity(ents[0], &cache) || !cache)
	{
		for (i = 0; i < count; i++)
			R_DrawBrushModel(ents[i]);
		return;
	}
	if (!R_ReserveBModelInstancingBuffers(count))
	{
		for (i = 0; i < count; i++)
			R_DrawBrushModel(ents[i]);
		return;
	}

	model = ents[0]->model;
	frame = ents[0]->frame;

	for (i = 0; i < count; i++)
		R_BuildBrushModelMatrix(ents[i], r_bmodel_instance_data[i].matrix);

	if (!gl_bmodel_instance_vbo)
	{
		GL_GenBuffersFunc(1, &gl_bmodel_instance_vbo);
		GL_ClearBufferBindings();
	}
	if (!gl_bmodel_instance_vbo)
	{
		for (i = 0; i < count; i++)
			R_DrawBrushModel(ents[i]);
		return;
	}

	if (R_BModelDrawCache_LightstylesChanged(cache))
	{
		currententity = ents[0];
		R_BModelDrawCache_UpdateLightmaps(model, cache);
		R_UploadLightmaps();
	}

	R_FlushOpaqueBModelRun ();

	GL_BindBuffer(GL_ARRAY_BUFFER, gl_bmodel_instance_vbo);
	GL_BufferDataFunc(GL_ARRAY_BUFFER, (GLsizeiptr)((size_t)count * sizeof(r_bmodel_instance_data[0])), r_bmodel_instance_data, GL_STREAM_DRAW);

	glDepthMask(GL_TRUE);
	glDisable(GL_BLEND);
	if (gl_cull.value)
		glEnable(GL_CULL_FACE);
	else
		glDisable(GL_CULL_FACE);
	GL_UseProgramFunc(r_world_instanced_program);

	GL_BindBuffer(GL_ARRAY_BUFFER, gl_bmodel_vbo);
	GL_BindBuffer(GL_ELEMENT_ARRAY_BUFFER, cache->ebo);

	GL_EnableVertexAttribArrayFunc(vertAttrIndex);
	GL_EnableVertexAttribArrayFunc(texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc(LMCoordsAttrIndex);
	GL_VertexAttribPointerFunc(vertAttrIndex, 3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float *)0));
	GL_VertexAttribPointerFunc(texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(3 * sizeof(float)));
	GL_VertexAttribPointerFunc(LMCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(5 * sizeof(float)));
	R_SetupLightmapBoundsAttrib ();

	GL_BindBuffer(GL_ARRAY_BUFFER, gl_bmodel_instance_vbo);
	GL_EnableVertexAttribArrayFunc(instMat0AttrIndex);
	GL_EnableVertexAttribArrayFunc(instMat1AttrIndex);
	GL_EnableVertexAttribArrayFunc(instMat2AttrIndex);
	GL_EnableVertexAttribArrayFunc(instMat3AttrIndex);
	GL_VertexAttribPointerFunc(instMat0AttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof(r_bmodel_instance_data[0]), (void *)(sizeof(float) * 0));
	GL_VertexAttribPointerFunc(instMat1AttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof(r_bmodel_instance_data[0]), (void *)(sizeof(float) * 4));
	GL_VertexAttribPointerFunc(instMat2AttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof(r_bmodel_instance_data[0]), (void *)(sizeof(float) * 8));
	GL_VertexAttribPointerFunc(instMat3AttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof(r_bmodel_instance_data[0]), (void *)(sizeof(float) * 12));
	GL_VertexAttribDivisorFunc(instMat0AttrIndex, 1);
	GL_VertexAttribDivisorFunc(instMat1AttrIndex, 1);
	GL_VertexAttribDivisorFunc(instMat2AttrIndex, 1);
	GL_VertexAttribDivisorFunc(instMat3AttrIndex, 1);

	GL_Uniform1iFunc(instTexLoc, 0);
	GL_Uniform1iFunc(instLMTexLoc, 1);
	GL_Uniform1iFunc(instFullbrightTexLoc, 2);
	GL_Uniform1iFunc(instCausticsTexLoc, 3);
	GL_Uniform1iFunc(instUseFullbrightTexLoc, 0);
	GL_Uniform1iFunc(instUseOverbrightLoc, overbright);
	GL_Uniform1iFunc(instUseCausticsTexLoc, 0);
	GL_Uniform1iFunc(instUseGrassLoc, 0);
	GL_Uniform1iFunc(instUseAlphaTestLoc, 0);
	GL_Uniform1iFunc(instUseLightmapWideLoc, wide10bits);
	GL_Uniform1iFunc(instUseLightmapOnlyLoc, 0);
	R_SetLightmapExtra4Uniforms (instUseLightmapExtra4Loc, instLightmapTexelSizeLoc);
	R_SetTexturelessDitherUniform (instUseTexturelessDitherLoc);
	R_SetLightmapBandingUniform (instUseLightmapBandingLoc);
	GL_Uniform1fFunc(instAlphaLoc, 1.0f);
	GL_Uniform1fFunc(instClTimeLoc, cl.time);
	R_SetCausticsProjection (instCausticsPlaneSLoc, instCausticsPlaneTLoc, instCausticsWorldUpLoc); // woods #caustics
	GL_Uniform1fFunc(instCausticsOpacityLoc, gl_caustics.value);
	GL_Uniform1fFunc(instGrassAmountLoc, 0.0f);
	GL_Uniform1fFunc(instGrassTimeLoc, R_GrassAnimTime());
	GL_Uniform1fFunc(instGrassMovementLoc, R_GrassMovement());
	GL_Uniform1fFunc(instGrassGustScaleLoc, R_GrassGustScale());
	GL_Uniform1iFunc(instFogModeLoc, Fog_GetMode());

	for (i = 0; i < cache->numbatches; i++)
	{
		bmodel_drawbatch_t *batch = &cache->batches[i];
		int usecaustics = batch->underwater && gl_caustics.value && underwatertexture;

		t = model->textures[batch->texture];
		if (!t)
			continue;
		animt = R_TextureAnimation(t, frame);

		if (batch->texture != lasttex)
		{
			GL_SelectTexture(GL_TEXTURE0);
			GL_Bind(animt->gltexture);

			if (gl_fullbrights.value && (fullbright = animt->fullbright))
			{
				GL_SelectTexture(GL_TEXTURE2);
				GL_Bind(fullbright);
				GL_Uniform1iFunc(instUseFullbrightTexLoc, 1);
			}
			else
				GL_Uniform1iFunc(instUseFullbrightTexLoc, 0);

			GL_Uniform1iFunc(instUseGrassLoc, 0);
			lasttex = batch->texture;
			lastlm = -1;
		}

		GL_Uniform1iFunc(instUseAlphaTestLoc, (batch->flags & SURF_DRAWFENCE) != 0);

		if (batch->lightmap != lastlm)
		{
			GL_SelectTexture(GL_TEXTURE1);
			GL_Bind(lightmaps[batch->lightmap].texture);
			lastlm = batch->lightmap;
		}

		if (usecaustics != lastcaustics)
		{
			if (usecaustics)
			{
				GL_SelectTexture(GL_TEXTURE3);
				GL_Bind(underwatertexture);
			}
			GL_Uniform1iFunc(instUseCausticsTexLoc, usecaustics);
			lastcaustics = usecaustics;
		}

		GL_DrawElementsInstancedFunc(GL_TRIANGLES, (GLsizei)batch->numidx, GL_UNSIGNED_INT, batch->eboidx, count);
		rs_brushpasses += count;
	}

	rs_brushpolys += cache->brushpolys * count;

	GL_Uniform1iFunc(instUseAlphaTestLoc, 0);
	GL_Uniform1iFunc(instUseCausticsTexLoc, 0);
	GL_VertexAttribDivisorFunc(instMat0AttrIndex, 0);
	GL_VertexAttribDivisorFunc(instMat1AttrIndex, 0);
	GL_VertexAttribDivisorFunc(instMat2AttrIndex, 0);
	GL_VertexAttribDivisorFunc(instMat3AttrIndex, 0);
	GL_DisableVertexAttribArrayFunc(instMat0AttrIndex);
	GL_DisableVertexAttribArrayFunc(instMat1AttrIndex);
	GL_DisableVertexAttribArrayFunc(instMat2AttrIndex);
	GL_DisableVertexAttribArrayFunc(instMat3AttrIndex);
	GL_DisableVertexAttribArrayFunc(vertAttrIndex);
	GL_DisableVertexAttribArrayFunc(texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc(LMCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc(LMBoundsAttrIndex);

	GL_UseProgramFunc(0);
	GL_SelectTexture(GL_TEXTURE0);
	GL_BindBuffer(GL_ARRAY_BUFFER, 0);
	GL_BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
}

void R_DrawBrushModelsInstanced (entity_t **ents, int count)
{
	int group_start, group_end, i, batchcount;

	if (!count)
		return;
	if (!R_ReserveBModelInstancingBuffers(count))
	{
		for (i = 0; i < count; i++)
			R_DrawBrushModel(ents[i]);
		return;
	}

	qsort(ents, count, sizeof(*ents), R_CompareInstancedBrushEntities);

	for (group_start = 0; group_start < count; group_start = group_end)
	{
		entity_t *ent;

		ent = ents[group_start];
		for (group_end = group_start + 1; group_end < count && ents[group_end]->model == ent->model && ents[group_end]->frame == ent->frame; group_end++)
			;

		// A singleton cannot be instanced; let its normal draw handle culling
		// and cache eligibility once.
		if (group_end == group_start + 1)
		{
			R_DrawBrushModel(ent);
			continue;
		}

		batchcount = 0;
		for (i = group_start; i < group_end; i++)
		{
			ent = ents[i];

			if (!R_CanInstanceBrushEntity(ent, NULL))
			{
				R_DrawBrushModel(ent);
				continue;
			}
			if (R_CullModelForEntity(ent))
				continue;

			r_bmodel_group_ents[batchcount++] = ent;
		}

		R_DrawBrushModelInstancedGroup(r_bmodel_group_ents, batchcount);
	}
}

static void GLWorld_DeleteShaderPrograms (void)
{
	int i;

	if (gl_glsl_able)
	{
		if (r_world_pending.world_prog) GL_DeleteProgramFunc (r_world_pending.world_prog);
		if (r_world_pending.world_opaque_prog) GL_DeleteProgramFunc (r_world_pending.world_opaque_prog);
		if (r_world_pending.world_inst_prog) GL_DeleteProgramFunc (r_world_pending.world_inst_prog);
		if (r_world_pending.world_vs) GL_DeleteShaderFunc (r_world_pending.world_vs);
		if (r_world_pending.world_fs) GL_DeleteShaderFunc (r_world_pending.world_fs);
		if (r_world_pending.world_opaque_fs) GL_DeleteShaderFunc (r_world_pending.world_opaque_fs);
		if (r_world_pending.world_inst_vs) GL_DeleteShaderFunc (r_world_pending.world_inst_vs);
		for (i = 0; i < (int)countof(r_water); i++)
		{
			if (r_world_pending.water_prog[i]) GL_DeleteProgramFunc (r_world_pending.water_prog[i]);
			if (r_world_pending.water_vs[i]) GL_DeleteShaderFunc (r_world_pending.water_vs[i]);
			if (r_world_pending.water_fs[i]) GL_DeleteShaderFunc (r_world_pending.water_fs[i]);
		}
	}
	memset (&r_world_pending, 0, sizeof(r_world_pending));
	r_grass_shader_attempted = false;
	r_brush_shadow_inst_attempted = false;
	memset (r_water_attempted, 0, sizeof(r_water_attempted));

	GL_DeleteProgramTracked(&r_world_program);
	GL_DeleteProgramTracked(&r_world_opaque_program);
	GL_DeleteProgramTracked(&r_world_instanced_program);
	GL_DeleteProgramTracked(&r_brush_shadow_inst_program);
	GL_DeleteProgramTracked(&r_grass_program);
	for (i = 0; i < countof(r_water); i++)
		GL_DeleteProgramTracked(&r_water[i].program);

	r_world_program = 0;
	r_world_opaque_program = 0;
	r_world_instanced_program = 0;
	r_brush_shadow_inst_program = 0;
	shadowInstFogModeLoc = -1;
	texLoc = 0;
	LMTexLoc = 0;
	fullbrightTexLoc = 0;
	causticsTexLoc = 0;
	useFullbrightTexLoc = 0;
	useOverbrightLoc = 0;
	useAlphaTestLoc = 0;
	useCausticsTexLoc = 0;
	useLightmapWideLoc = 0;
	useLightmapOnlyLoc = 0;
	useLightmapExtra4Loc = 0;
	lightmapTexelSizeLoc = 0;
	useTexturelessDitherLoc = 0;
	useLightmapBandingLoc = -1;
	alphaLoc = 0;
	clTimeLoc = 0;
	causticsOpacityLoc = 0;
	causticsPlaneSLoc = -1;
	causticsPlaneTLoc = -1;
	causticsWorldUpLoc = -1;
	useGrassLoc = -1;
	grassAmountLoc = -1;
	grassTimeLoc = -1;
	grassBaseColorLoc = -1;
	grassTipColorLoc = -1;
	grassMovementLoc = -1;
	grassGustScaleLoc = -1;
	fogModeLoc = -1;

	opaqueTexLoc = -1;
	opaqueLMTexLoc = -1;
	opaqueFullbrightTexLoc = -1;
	opaqueCausticsTexLoc = -1;
	opaqueUseFullbrightTexLoc = -1;
	opaqueUseOverbrightLoc = -1;
	opaqueUseCausticsTexLoc = -1;
	opaqueUseGrassLoc = -1;
	opaqueUseLightmapWideLoc = -1;
	opaqueUseLightmapOnlyLoc = -1;
	opaqueUseLightmapExtra4Loc = -1;
	opaqueLightmapTexelSizeLoc = -1;
	opaqueUseTexturelessDitherLoc = -1;
	opaqueUseLightmapBandingLoc = -1;
	opaqueAlphaLoc = -1;
	opaqueClTimeLoc = -1;
	opaqueCausticsOpacityLoc = -1;
	opaqueCausticsPlaneSLoc = -1;
	opaqueCausticsPlaneTLoc = -1;
	opaqueCausticsWorldUpLoc = -1;
	opaqueGrassAmountLoc = -1;
	opaqueGrassTimeLoc = -1;
	opaqueGrassBaseColorLoc = -1;
	opaqueGrassTipColorLoc = -1;
	opaqueGrassMovementLoc = -1;
	opaqueGrassGustScaleLoc = -1;
	opaqueFogModeLoc = -1;

	instTexLoc = -1;
	instLMTexLoc = -1;
	instFullbrightTexLoc = -1;
	instCausticsTexLoc = -1;
	instUseFullbrightTexLoc = -1;
	instUseOverbrightLoc = -1;
	instUseAlphaTestLoc = -1;
	instUseCausticsTexLoc = -1;
	instUseGrassLoc = -1;
	instUseLightmapWideLoc = -1;
	instUseLightmapOnlyLoc = -1;
	instUseLightmapExtra4Loc = -1;
	instLightmapTexelSizeLoc = -1;
	instUseTexturelessDitherLoc = -1;
	instUseLightmapBandingLoc = -1;
	instAlphaLoc = -1;
	instClTimeLoc = -1;
	instCausticsOpacityLoc = -1;
	instCausticsPlaneSLoc = -1;
	instCausticsPlaneTLoc = -1;
	instCausticsWorldUpLoc = -1;
	instGrassAmountLoc = -1;
	instGrassTimeLoc = -1;
	instGrassBaseColorLoc = -1;
	instGrassTipColorLoc = -1;
	instGrassMovementLoc = -1;
	instGrassGustScaleLoc = -1;
	instFogModeLoc = -1;

	r_grass_program = 0;
	grassGeomTimeLoc = -1;
	grassGeomMovementLoc = -1;
	grassGeomWindLoc = -1;
	grassGeomWindScrollLoc = -1;
	grassGeomBaseHeightLoc = -1;
	grassGeomFadeDistLoc = -1;
	grassGeomFogModeLoc = -1;
	grassGeomEyePosLoc = -1;
	grassGeomStaticModeLoc = -1;
	grassGeomStaticNormalLoc = -1;
	grassGeomStaticTangentLoc = -1;
	grassGeomStaticLodLoc = -1;
	grassGeomStaticCellWeightLoc = -1;
	grassGeomDLightCountLoc = -1;
	grassGeomDLightPosRadiusLoc = -1;
	grassGeomDLightColorMinLoc = -1;

	for (i = 0; i < countof(r_water); i++)
	{
		r_water[i].program = 0;
		r_water[i].light_scale = 0;
		r_water[i].alpha_scale = 0;
		r_water[i].time = 0;
		r_water[i].eyepos = 0;
		r_water[i].fogalpha = 0;
		r_water[i].colour = 0;
		r_water[i].fogmode = -1;
		r_water[i].skyfogcolor = -1;
		r_water[i].use_extra4 = -1;
		r_water[i].texel_size = -1;
		r_water[i].use_banding = -1;
	}
}

void GLWorld_DeleteShaders (void)
{
	GLWorld_DeleteShaderPrograms ();
}

#define GRASS_BLADE_MODE_CPU 1
#define GRASS_BLADE_MODE_SHADER 2
#define GRASS_DENSITY_MAX 500.0f
#define GRASS_DIST_MAX 8192.0f
#define GRASS_DEFAULT_AMOUNT 1.0f
#define GRASS_DEFAULT_BLADES 2.0f
#define GRASS_DEFAULT_DENSITY 0.35f
#define GRASS_DEFAULT_HEIGHT 18.0f
#define GRASS_DEFAULT_DIST 1024.0f
#define GRASS_DEFAULT_MOVEMENT 0.35f
#define GRASS_DEFAULT_LOD 1.0f
#define GRASS_DEFAULT_GUSTSCALE 0.5f
#define GRASS_GUSTSCALE_MAX 8.0f
#define GRASS_CUSTOM_VALUE_MAX 8
#define GRASS_VERTEX_BATCH_MAX 65532
#define GRASS_SURFACE_BLADE_MAX 262144
#define GRASS_SURFACE_CELL_SCAN_MAX 1048576.0
#define GRASS_LIGHT_CACHE_SIZE 256
#define GRASS_LIGHT_CACHE_PROBES 8
#define GRASS_LIGHT_CACHE_CELL 64.0f
#define GRASS_TIME_WRAP 4096.0
#define GRASS_SHADER_LOD_LEVELS 4

typedef struct grass_settings_s
{
	float amount;
	float blades;
	float density;
	float height;
	float dist;
	float movement;
	float lod;
	float gustscale;
} grass_settings_t;

typedef struct grass_lod_params_s
{
	float dist;
	float dist2;
	float nearclip2;
	float invfade;
	float lod;
	qboolean use_dist;
} grass_lod_params_t;

typedef struct grass_dlight_s
{
	vec3_t origin;
	vec3_t color;
	float radius;
	float minlight;
	float cull_radius2;
} grass_dlight_t;

typedef struct grass_dlight_list_s
{
	int count;
	grass_dlight_t lights[MAX_DLIGHTS];
} grass_dlight_list_t;

typedef struct grass_light_cache_entry_s
{
	unsigned int generation;
	qboolean cheap;
	int cell[3];
	vec3_t light;
} grass_light_cache_entry_t;

typedef struct grass_vertex_s
{
	float vertex[3];
	float color[4];
	float texcoord[4];
} grass_vertex_t;

typedef struct grass_shader_vertex_s
{
	float base[3];
	float color[4];
	float bladecoord[4];
	float geom[4];
} grass_shader_vertex_t;

typedef struct grass_cached_blade_s
{
	vec3_t pos;
	unsigned int seed;
	unsigned int bladebits;
	unsigned int colorbits;
	unsigned int amountbits;
	unsigned int lodbits;
	float heightscale;
	int cell_x;
	int cell_y;
} grass_cached_blade_t;

typedef struct grass_surface_cache_s
{
	const msurface_t *surface;
	grass_cached_blade_t *blades;
	int count;
	int capacity;
	qboolean built;
	qboolean failed;
	GLuint shader_vbo[GRASS_SHADER_LOD_LEVELS];
	int shader_vertex_count[GRASS_SHADER_LOD_LEVELS];
	float shader_baseheight[GRASS_SHADER_LOD_LEVELS];
	vec3_t shader_basecolor[GRASS_SHADER_LOD_LEVELS];
	vec3_t shader_tipcolor[GRASS_SHADER_LOD_LEVELS];
	unsigned int shader_lightstyle_hash[GRASS_SHADER_LOD_LEVELS];
	qboolean shader_built[GRASS_SHADER_LOD_LEVELS];
	qboolean shader_failed[GRASS_SHADER_LOD_LEVELS];
} grass_surface_cache_t;

typedef struct grass_model_cache_s
{
	qmodel_t *model;
	int firstsurface;
	int numsurfaces;
	float density;
	float cellsize;
	grass_surface_cache_t *surfaces;
	struct grass_model_cache_s *next;
} grass_model_cache_t;

struct grass_presence_cache_s
{
	qmodel_t *model;
	int firstsurface;
	int numsurfaces;
	unsigned int texhash;
	int num_blade_surfaces;
	int *blade_surfaces;
	byte *surface_blade_flags;
	int *surface_visframes;
	struct grass_presence_cache_s *next;
};

typedef struct grass_brush_blocker_s
{
	vec3_t mins;
	vec3_t maxs;
} grass_brush_blocker_t;

static grass_settings_t grass_settings;
static char grass_settings_string[256];
static qboolean grass_settings_valid;
static grass_vertex_t *r_grass_vertex_batch;
static int r_grass_vertex_count;
static GLuint r_grass_vertex_vbo;
static grass_light_cache_entry_t r_grass_light_cache[GRASS_LIGHT_CACHE_SIZE];
static unsigned int r_grass_light_cache_generation;
static grass_model_cache_t *r_grass_model_caches;
static grass_presence_cache_t *r_grass_presence_caches;
static qmodel_t *r_grass_cache_worldmodel;
static qmodel_t *r_grass_brush_blocker_worldmodel;
static byte *r_grass_brush_blocker_submodels;
static int r_grass_brush_blocker_submodel_count;
static grass_brush_blocker_t *r_grass_brush_blockers;
static int r_grass_brush_blocker_count;

static float R_GrassAnimTime (void)
{
	double t;

	t = fmod(cl.time, GRASS_TIME_WRAP);
	if (t < 0.0)
		t += GRASS_TIME_WRAP;
	return (float)t;
}

/*
Wind is one field shared by every blade: a prevailing direction that veers
slowly over minutes, an overall strength that lulls and surges, and gust
bands that drift downwind across the map at a real travel speed. The drift
is integrated per frame rather than derived from time so the direction can
veer without the gust pattern swinging around the world origin.
*/
#define GRASS_WIND_NOISE_PERIOD 256 // the wind noise tiles at this many cells

typedef struct grass_wind_s
{
	double time;
	double travel[2];	// world units the gust field has drifted
	float gustscale;
	float dir[2];		// prevailing wind direction
	float strength;		// 0..1 overall lull/surge
	float gustfreq;		// gust noise cells per world unit
	float scroll[4];	// travel in gust noise space for two octaves, wrapped to the period
} grass_wind_t;

static grass_wind_t r_grass_wind;

static const grass_wind_t *R_GrassWind (float gustscale)
{
	grass_wind_t *wind = &r_grass_wind;
	double t, dt, angle, period;
	float speed;

	t = cl.time;
	if (t == wind->time && gustscale == wind->gustscale)
		return wind;

	dt = t - wind->time;
	if (dt < 0.0)
		dt = 0.0; // map change or demo rewind: hold the field rather than jump it
	else if (dt > 0.25)
		dt = 0.25;

	angle = 0.6 + 0.55 * sin(t * 0.017) + 0.25 * sin(t * 0.043 + 1.3);
	wind->dir[0] = (float)cos(angle);
	wind->dir[1] = (float)sin(angle);
	wind->strength = (float)(0.78 + 0.14 * sin(t * 0.093) + 0.08 * sin(t * 0.231 + 2.1));
	wind->gustfreq = 0.0045f * (0.5f + gustscale);
	speed = 80.0f + 60.0f * gustscale;

	wind->travel[0] += wind->dir[0] * speed * dt;
	wind->travel[1] += wind->dir[1] * speed * dt;
	period = GRASS_WIND_NOISE_PERIOD;
	wind->scroll[0] = (float)fmod(wind->travel[0] * wind->gustfreq, period);
	wind->scroll[1] = (float)fmod(wind->travel[1] * wind->gustfreq, period);
	wind->scroll[2] = (float)fmod(wind->travel[0] * wind->gustfreq * 2.3, period);
	wind->scroll[3] = (float)fmod(wind->travel[1] * wind->gustfreq * 2.3, period);

	wind->time = t;
	wind->gustscale = gustscale;
	return wind;
}

static qboolean R_GrassUseVertexVBO (void)
{
	return r_grass_vertex_vbo != 0 && gl_vbo_able && GL_BufferDataFunc;
}

static qboolean R_GrassUseStaticShaderVBO (void)
{
	return gl_vbo_able && GL_GenBuffersFunc && GL_BufferDataFunc &&
		GL_ClientActiveTextureFunc && GL_Uniform3fFunc && gl_max_texture_units >= 2;
}

static qboolean R_GrassValueSeparator (char c)
{
	return c == ',' || c == ';' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int R_GrassParseValues (const char *s, float *values, int maxvalues)
{
	int count;

	count = 0;
	while (s && *s && count < maxvalues)
	{
		char *end;
		double parsed;
		float value;

		while (*s && R_GrassValueSeparator(*s))
			s++;
		if (!*s)
			break;

		parsed = strtod(s, &end);
		value = (float)parsed;
		if (end == s || !isfinite(parsed) || !isfinite(value))
			break;

		values[count] = value;
		count++;
		s = end;
		/* Stop on malformed tokens like "0.5x" instead of skipping ahead. */
		if (*s && !R_GrassValueSeparator(*s))
			return count;
	}

	return count;
}

static void R_GrassSettingsDefaults (grass_settings_t *settings)
{
	settings->amount = GRASS_DEFAULT_AMOUNT;
	settings->blades = GRASS_DEFAULT_BLADES;
	settings->density = GRASS_DEFAULT_DENSITY;
	settings->height = GRASS_DEFAULT_HEIGHT;
	settings->dist = GRASS_DEFAULT_DIST;
	settings->movement = GRASS_DEFAULT_MOVEMENT;
	settings->lod = GRASS_DEFAULT_LOD;
	settings->gustscale = GRASS_DEFAULT_GUSTSCALE;
}

static qboolean r_grass_callbacks_registered;

static void R_GrassSettings_OnChange (cvar_t *var)
{
	(void)var;
	grass_settings_valid = false;
	r_grass_settings_gen++;
}

static const grass_settings_t *R_GrassSettings (void)
{
	const char *s;
	float values[GRASS_CUSTOM_VALUE_MAX];
	int count;

	if (!r_grass_callbacks_registered && r_grass.name && r_grass_tex.name)
	{
		Cvar_SetCallback (&r_grass, R_GrassSettings_OnChange);
		Cvar_SetCallback (&r_grass_tex, R_GrassSettings_OnChange);
		r_grass_callbacks_registered = true;
	}
	if (grass_settings_valid)
		return &grass_settings;

	s = r_grass.string ? r_grass.string : "";
	R_GrassSettingsDefaults(&grass_settings);
	count = R_GrassParseValues(s, values, countof(values));

	if (count <= 0)
		grass_settings.amount = 0.0f;
	else if (count == 1)
		grass_settings.amount = CLAMP(0.0f, values[0], 1.0f);
	else if (count >= 7)
	{
		grass_settings.amount = CLAMP(0.0f, values[0], 1.0f);
		grass_settings.blades = values[1];
		grass_settings.density = values[2];
		grass_settings.height = values[3];
		grass_settings.dist = values[4];
		grass_settings.movement = values[5];
		grass_settings.lod = values[6];
		if (count > 7)
			grass_settings.gustscale = values[7];
	}
	else
	{
		grass_settings.amount = GRASS_DEFAULT_AMOUNT;
		grass_settings.blades = values[0];
		if (count > 1)
			grass_settings.density = values[1];
		if (count > 2)
			grass_settings.height = values[2];
		if (count > 3)
			grass_settings.dist = values[3];
		if (count > 4)
			grass_settings.movement = values[4];
		if (count > 5)
			grass_settings.lod = values[5];
	}

	q_strlcpy(grass_settings_string, s, sizeof(grass_settings_string));
	grass_settings_valid = true;
	return &grass_settings;
}

static qboolean R_GrassEnabled (void)
{
	return R_GrassSettings()->amount > 0.0f;
}

static float R_GrassAmount (void)
{
	return CLAMP(0.0f, R_GrassSettings()->amount, 1.0f);
}

static float R_GrassMovement (void)
{
	return CLAMP(0.0f, R_GrassSettings()->movement, 2.0f);
}

static float R_GrassGustScale (void)
{
	return CLAMP(0.0f, R_GrassSettings()->gustscale, GRASS_GUSTSCALE_MAX);
}

static int R_GrassBladeMode (void)
{
	static qboolean warned_shader_fallback = false;
	float blades;

	blades = R_GrassSettings()->blades;
	if (blades <= 0.0f)
	{
		warned_shader_fallback = false;
		return 0;
	}
	if (blades >= 2.0f)
	{
		GLGrass_EnsureShaders ();
		if (r_grass_program != 0)
		{
			warned_shader_fallback = false;
			return GRASS_BLADE_MODE_SHADER;
		}
		if (!warned_shader_fallback)
		{
			Con_Printf("r_grass shader blades requested, but the grass GLSL shader is unavailable; falling back to CPU blades\n");
			warned_shader_fallback = true;
		}
	}
	else
		warned_shader_fallback = false;

	return GRASS_BLADE_MODE_CPU;
}

static qboolean R_GrassTexSeparator (char c)
{
	return c == ',' || c == ';' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static const char *R_TextureGrassBaseName (const char *name)
{
	if (name[0] == '+' && name[1] && name[2])
		return name + 2;
	return name;
}

static qboolean R_TextureNameMatchesGrassTex (const char *name, const char *token, size_t token_len)
{
	const char *basename;

	basename = R_TextureGrassBaseName(name);
	if (strlen(basename) != token_len)
		return false;

	return !q_strncasecmp(basename, token, token_len);
}

static qboolean R_TextureMatchesGrassTex (const texture_t *t, qboolean *has_tokens)
{
	const char *s, *start;
	size_t token_len;

	*has_tokens = false;
	if (!r_grass_tex.string)
		return false;

	s = r_grass_tex.string;
	while (*s)
	{
		while (*s && R_GrassTexSeparator(*s))
			s++;
		if (!*s)
			break;

		start = s;
		while (*s && !R_GrassTexSeparator(*s))
			s++;

		token_len = (size_t)(s - start);
		if (token_len > 0)
		{
			*has_tokens = true;
			if (R_TextureNameMatchesGrassTex(t->name, start, token_len))
				return true;
		}
	}

	return false;
}

static qboolean R_TextureHasGrass (const texture_t *t)
{
	const char *name;
	qboolean has_tex_tokens;

	if (!R_GrassEnabled() || !t || !t->name[0])
		return false;

	name = R_TextureGrassBaseName(t->name);
	if (name[0] == '*' || name[0] == '!' || name[0] == '{')
		return false;
	if (!q_strncasecmp(name, "sky", 3))
		return false;

	if (R_TextureMatchesGrassTex(t, &has_tex_tokens))
		return true;
	if (has_tex_tokens)
		return false;

	return t->grass_detected;
}

static qboolean R_SurfaceGrassActive (void)
{
	return R_GrassBladeMode() == 0 && R_GrassEnabled() &&
		!(r_teleport_view && r_telestyle_detail.value < 2);
}

static qboolean R_TextureUsesSurfaceGrass (const texture_t *t)
{
	return R_SurfaceGrassActive() && R_TextureHasGrass(t);
}

static qboolean R_GrassBladesActive (void)
{
	const grass_settings_t *settings;

	settings = R_GrassSettings();
	return settings->amount > 0.0f && R_GrassBladeMode() != 0 &&
		settings->density > 0.0f && settings->height > 0.0f;
}

static unsigned int R_GrassHashUInt (unsigned int x)
{
	x ^= x >> 16;
	x *= 0x7feb352dU;
	x ^= x >> 15;
	x *= 0x846ca68bU;
	x ^= x >> 16;
	return x;
}

static float R_GrassHashFloat (unsigned int x)
{
	return (R_GrassHashUInt(x) & 0x00ffffffU) * (1.0f / 16777215.0f);
}

static float R_GrassBitsToFloat (unsigned int x)
{
	return (x & 0x00ffffffU) * (1.0f / 16777215.0f);
}

// woods #grass -- per-blade colour: fine per-blade jitter, a slow world-space patch
// tint so the field clumps into lusher and yellower areas, and a sprinkle of dry
// straw blades (more of them in the yellow patches). Colours stay relative to the
// texture's grass colour so tinted grass textures keep their hue.
static void R_GrassApplyBladeColorVariation (unsigned int colorbits, const vec3_t pos, const vec3_t basein, const vec3_t tipin, vec3_t baseout, vec3_t tipout)
{
	float warm, dry, bright, tipboost, patch, drychance, dryamount, lum;
	unsigned int drybits;
	int i;

	warm = (float)(colorbits & 0xffU) * (1.0f / 255.0f) - 0.5f;
	dry = (float)((colorbits >> 8) & 0xffU) * (1.0f / 255.0f) - 0.5f;
	bright = 0.88f + (float)((colorbits >> 16) & 0xffU) * (0.24f / 255.0f);
	tipboost = 0.92f + (float)((colorbits >> 24) & 0xffU) * (0.16f / 255.0f);

	// -1 = lush, +1 = sun-dried; two octaves so patch edges aren't blobby
	patch = 0.7f * R_GrassWeatherNoise(pos[0] * (1.0f / 160.0f), pos[1] * (1.0f / 160.0f), 211U);
	patch += 0.3f * R_GrassWeatherNoise(pos[0] * (1.0f / 48.0f), pos[1] * (1.0f / 48.0f), 223U);
	patch = CLAMP(-1.0f, (patch - 0.5f) * 2.6f, 1.0f);
	warm += patch * 0.45f;
	dry += patch * 0.35f;
	bright *= 1.0f - patch * 0.05f;

	baseout[0] = basein[0] * CLAMP(0.70f, bright * (1.0f + warm * 0.22f + dry * 0.14f), 1.35f);
	baseout[1] = basein[1] * CLAMP(0.78f, bright * (1.0f - dry * 0.06f), 1.22f);
	baseout[2] = basein[2] * CLAMP(0.65f, bright * (1.0f - warm * 0.18f - dry * 0.12f), 1.30f);
	tipout[0] = tipin[0] * CLAMP(0.70f, bright * tipboost * (1.0f + warm * 0.30f + dry * 0.20f), 1.45f);
	tipout[1] = tipin[1] * CLAMP(0.80f, bright * tipboost * (1.0f - dry * 0.05f), 1.25f);
	tipout[2] = tipin[2] * CLAMP(0.65f, bright * tipboost * (1.0f - warm * 0.22f - dry * 0.16f), 1.35f);

	// dead/dry blades: blend toward luminance-matched straw, mostly at the tip
	drybits = R_GrassHashUInt(colorbits ^ 0x9e3779b9U);
	drychance = 0.04f + 0.08f * q_max(patch, 0.0f);
	if (R_GrassBitsToFloat(drybits) < drychance)
	{
		dryamount = 0.45f + (float)(drybits >> 24) * (0.45f / 255.0f);

		lum = tipout[0] * 0.30f + tipout[1] * 0.59f + tipout[2] * 0.11f;
		tipout[0] += (lum * 1.50f - tipout[0]) * dryamount;
		tipout[1] += (lum * 1.22f - tipout[1]) * dryamount;
		tipout[2] += (lum * 0.48f - tipout[2]) * dryamount;

		lum = baseout[0] * 0.30f + baseout[1] * 0.59f + baseout[2] * 0.11f;
		dryamount *= 0.55f;
		baseout[0] += (lum * 1.35f - baseout[0]) * dryamount;
		baseout[1] += (lum * 1.12f - baseout[1]) * dryamount;
		baseout[2] += (lum * 0.55f - baseout[2]) * dryamount;
	}

	for (i = 0; i < 3; i++)
	{
		baseout[i] = q_max(baseout[i], 0.0f);
		tipout[i] = q_max(tipout[i], 0.0f);
	}
}

static void R_TextureGrassBladeColors (const texture_t *t, vec3_t base, vec3_t tip)
{
	vec3_t color;

	if (t && t->grass_color_valid)
		VectorCopy(t->grass_color, color);
	else
	{
		color[0] = 0.11f;
		color[1] = 0.34f;
		color[2] = 0.045f;
	}

	VectorScale(color, 0.35f, base);
	VectorCopy(color, tip);
}

static void R_SetGrassColorUniforms (const texture_t *t)
{
	vec3_t base, tip;

	R_TextureGrassBladeColors(t, base, tip);
	if (grassBaseColorLoc != -1)
		GL_Uniform3fFunc(grassBaseColorLoc, base[0], base[1], base[2]);
	if (grassTipColorLoc != -1)
		GL_Uniform3fFunc(grassTipColorLoc, tip[0], tip[1], tip[2]);
}

static void R_GrassAddAmbientLight (vec3_t blocklight)
{
	float ambient;

	if (cl.gametype == GAME_DEATHMATCH && cls.state == ca_connected && !cls.demoplayback)
		return;

	ambient = CLAMP(0.0f, r_ambient.value, 255.0f) * 256.0f;
	blocklight[0] += ambient;
	blocklight[1] += ambient;
	blocklight[2] += ambient;
}

static void R_GrassSampleHDRLight (const uint32_t *lightmap, int index, float scale, vec3_t sample)
{
	static const float rgb9e5tab[32] = {
		1.0f/(1<<24),	1.0f/(1<<23),	1.0f/(1<<22),	1.0f/(1<<21),	1.0f/(1<<20),	1.0f/(1<<19),	1.0f/(1<<18),	1.0f/(1<<17),
		1.0f/(1<<16),	1.0f/(1<<15),	1.0f/(1<<14),	1.0f/(1<<13),	1.0f/(1<<12),	1.0f/(1<<11),	1.0f/(1<<10),	1.0f/(1<<9),
		1.0f/(1<<8),	1.0f/(1<<7),	1.0f/(1<<6),	1.0f/(1<<5),	1.0f/(1<<4),	1.0f/(1<<3),	1.0f/(1<<2),	1.0f/(1<<1),
		1.0f,			1.0f*(1<<1),	1.0f*(1<<2),	1.0f*(1<<3),	1.0f*(1<<4),	1.0f*(1<<5),	1.0f*(1<<6),	1.0f*(1<<7),
	};
	uint32_t e5bgr9;
	float e;

	e5bgr9 = lightmap[index];
	e = rgb9e5tab[e5bgr9 >> 27] * (1 << 7) * scale;
	sample[0] = ((e5bgr9 >> 0) & 0x1ff) * e;
	sample[1] = ((e5bgr9 >> 9) & 0x1ff) * e;
	sample[2] = ((e5bgr9 >> 18) & 0x1ff) * e;
}

static void R_GrassSampleRGBLight (const byte *lightmap, int index, float scale, vec3_t sample)
{
	lightmap += index * 3;
	sample[0] = lightmap[0] * scale;
	sample[1] = lightmap[1] * scale;
	sample[2] = lightmap[2] * scale;
}

static void R_GrassAddWeightedLight (vec3_t blocklight, const vec3_t sample, float weight)
{
	blocklight[0] += sample[0] * weight;
	blocklight[1] += sample[1] * weight;
	blocklight[2] += sample[2] * weight;
}

static void R_GrassAddSurfaceLightmap (const qmodel_t *model, const msurface_t *s, const vec3_t point, qboolean interpolate, vec3_t blocklight)
{
	float lm_s, lm_t, frac_s, frac_t;
	int smax, tmax, size, s0, s1, t0, t1, idx00, idx10, idx01, idx11, maps;

	if (r_fullbright_cheatsafe || !model->lightdata)
	{
		blocklight[0] += 32768.0f;
		blocklight[1] += 32768.0f;
		blocklight[2] += 32768.0f;
		return;
	}

	R_GrassAddAmbientLight(blocklight);
	if (!s->samples)
		return;

	smax = s->extents[0] + 1;
	tmax = s->extents[1] + 1;
	if (smax <= 0 || tmax <= 0)
		return;
	size = smax * tmax;

	lm_s = DotProduct(point, s->lmvecs[0]) + s->lmvecs[0][3];
	lm_t = DotProduct(point, s->lmvecs[1]) + s->lmvecs[1][3];
	lm_s = CLAMP(0.0f, lm_s, (float)(smax - 1));
	lm_t = CLAMP(0.0f, lm_t, (float)(tmax - 1));

	if (interpolate)
	{
		s0 = (int)floorf(lm_s);
		t0 = (int)floorf(lm_t);
		s1 = q_min(s0 + 1, smax - 1);
		t1 = q_min(t0 + 1, tmax - 1);
		frac_s = lm_s - s0;
		frac_t = lm_t - t0;
	}
	else
	{
		s0 = (int)floorf(lm_s + 0.5f);
		t0 = (int)floorf(lm_t + 0.5f);
		s1 = s0;
		t1 = t0;
		frac_s = frac_t = 0.0f;
	}

	idx00 = t0 * smax + s0;
	idx10 = t0 * smax + s1;
	idx01 = t1 * smax + s0;
	idx11 = t1 * smax + s1;

	if (model->flags & MOD_HDRLIGHTING)
	{
		const uint32_t *lightmap = (const uint32_t *)s->samples;

		for (maps = 0; maps < MAXLIGHTMAPS && s->styles[maps] != INVALID_LIGHTSTYLE; maps++)
		{
			vec3_t sample;
			float scale = (float)d_lightstylevalue[s->styles[maps]];

			if (interpolate)
			{
				R_GrassSampleHDRLight(lightmap, idx00, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, (1.0f - frac_s) * (1.0f - frac_t));
				R_GrassSampleHDRLight(lightmap, idx10, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, frac_s * (1.0f - frac_t));
				R_GrassSampleHDRLight(lightmap, idx01, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, (1.0f - frac_s) * frac_t);
				R_GrassSampleHDRLight(lightmap, idx11, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, frac_s * frac_t);
			}
			else
			{
				R_GrassSampleHDRLight(lightmap, idx00, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, 1.0f);
			}
			lightmap += size;
		}
	}
	else
	{
		const byte *lightmap = (const byte *)s->samples;

		for (maps = 0; maps < MAXLIGHTMAPS && s->styles[maps] != INVALID_LIGHTSTYLE; maps++)
		{
			vec3_t sample;
			float scale = (float)d_lightstylevalue[s->styles[maps]];

			if (interpolate)
			{
				R_GrassSampleRGBLight(lightmap, idx00, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, (1.0f - frac_s) * (1.0f - frac_t));
				R_GrassSampleRGBLight(lightmap, idx10, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, frac_s * (1.0f - frac_t));
				R_GrassSampleRGBLight(lightmap, idx01, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, (1.0f - frac_s) * frac_t);
				R_GrassSampleRGBLight(lightmap, idx11, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, frac_s * frac_t);
			}
			else
			{
				R_GrassSampleRGBLight(lightmap, idx00, scale, sample);
				R_GrassAddWeightedLight(blocklight, sample, 1.0f);
			}
			lightmap += size * 3;
		}
	}
}

static void R_GrassPointToEntitySpace (const entity_t *ent, const vec3_t in, vec3_t out)
{
	vec3_t local;

	if (!ent)
	{
		VectorCopy(in, out);
		return;
	}

	VectorSubtract(in, ent->origin, local);
	if (ent->angles[0] || ent->angles[1] || ent->angles[2])
	{
		vec3_t angles, forward, right, up;

		VectorCopy(ent->angles, angles);
		AngleVectors(angles, forward, right, up);
		out[0] = DotProduct(local, forward);
		out[1] = -DotProduct(local, right);
		out[2] = DotProduct(local, up);
	}
	else
		VectorCopy(local, out);
}

static void R_GrassPointFromEntitySpace (const entity_t *ent, const vec3_t in, vec3_t out)
{
	if (!ent)
	{
		VectorCopy(in, out);
		return;
	}

	if (ent->angles[0] || ent->angles[1] || ent->angles[2])
	{
		vec3_t angles, forward, right, up;

		VectorCopy(ent->angles, angles);
		AngleVectors(angles, forward, right, up);
		VectorScale(forward, in[0], out);
		VectorMA(out, -in[1], right, out);
		VectorMA(out, in[2], up, out);
		VectorAdd(out, ent->origin, out);
	}
	else
		VectorAdd(in, ent->origin, out);
}

static qboolean R_GrassLightIntersectsSurfaceBounds (const msurface_t *s, const vec3_t origin, float radius)
{
	int i;
	vec3_t closest, delta;

	for (i = 0; i < 3; i++)
		closest[i] = CLAMP(s->mins[i], origin[i], s->maxs[i]);

	VectorSubtract(closest, origin, delta);
	return DotProduct(delta, delta) < radius * radius;
}

static void R_GrassBuildDlightList (const msurface_t *s, const entity_t *ent, grass_dlight_list_t *list, qboolean force_scan)
{
	int lnum;
	qboolean use_dlightbits;

	list->count = 0;
	use_dlightbits = !force_scan && (s->dlightframe == r_framecount);
	if (!use_dlightbits && !force_scan)
		return;

	for (lnum = 0; lnum < MAX_DLIGHTS; lnum++)
	{
		dlight_t *light;
		grass_dlight_t *dst;
		vec3_t lightorg;
		float cull_radius, stylescale;

		if (use_dlightbits && !(s->dlightbits[lnum >> 5] & (1U << (lnum & 31))))
			continue;

		light = &cl_dlights[lnum];
		if (light->die < cl.time || (light->spawn > cl.mtime[0] && cls.demoplayback) || !light->radius ||
			light->map_intensity > 0)
			continue;
		stylescale = R_DlightStyleScale(light);
		if (stylescale <= 0.0f)
			continue;
		cull_radius = light->radius - light->minlight;
		if (cull_radius <= 0.0f)
			continue;
		R_GrassPointToEntitySpace(ent, light->origin, lightorg);
		if (force_scan && !R_GrassLightIntersectsSurfaceBounds(s, lightorg, cull_radius))
			continue;

		if (list->count >= MAX_DLIGHTS)
			break;

		dst = &list->lights[list->count++];
		VectorCopy(lightorg, dst->origin);
		VectorScale(light->color, stylescale, dst->color);
		dst->radius = light->radius;
		dst->minlight = light->minlight;
		dst->cull_radius2 = cull_radius * cull_radius;
	}
}

static qboolean R_GrassLightstyleIsAnimated (unsigned int style)
{
	const lightstyle_t *lightstyle;
	int i;
	char first;

	if (style >= MAX_LIGHTSTYLES)
		return false;

	lightstyle = &cl_lightstyle[style];
	if (lightstyle->length <= 1)
		return false;

	first = lightstyle->map[0];
	for (i = 1; i < lightstyle->length; i++)
		if (lightstyle->map[i] != first)
			return true;

	return false;
}

static qboolean R_GrassSurfaceHasAnimatedLightstyles (const msurface_t *s)
{
	int maps;

	if (r_flatlightstyles.value || !r_dynamic.value)
		return false;

	for (maps = 0; maps < MAXLIGHTMAPS && s->styles[maps] != INVALID_LIGHTSTYLE; maps++)
	{
		if (R_GrassLightstyleIsAnimated((unsigned int)s->styles[maps]))
			return true;
	}

	return false;
}

static void R_GrassAddDynamicLights (const grass_dlight_list_t *list, const vec3_t point, vec3_t blocklight)
{
	int i;

	for (i = 0; i < list->count; i++)
	{
		const grass_dlight_t *light;
		vec3_t delta;
		float add, d2;

		light = &list->lights[i];
		VectorSubtract(point, light->origin, delta);
		d2 = DotProduct(delta, delta);
		if (d2 >= light->cull_radius2)
			continue;

		add = light->radius - sqrtf(d2);
		if (add <= light->minlight)
			continue;

		blocklight[0] += add * light->color[0] * 256.0f;
		blocklight[1] += add * light->color[1] * 256.0f;
		blocklight[2] += add * light->color[2] * 256.0f;
	}
}

static void R_GrassLightForPoint (const qmodel_t *model, const msurface_t *s, const grass_dlight_list_t *dlights, const vec3_t point, qboolean cheap, vec3_t light)
{
	int i;
	vec3_t blocklight;

	blocklight[0] = blocklight[1] = blocklight[2] = 0.0f;
	R_GrassAddSurfaceLightmap(model, s, point, !cheap, blocklight);
	if (!cheap && dlights->count)
		R_GrassAddDynamicLights(dlights, point, blocklight);

	for (i = 0; i < 3; i++)
		light[i] = CLAMP(0.05f, blocklight[i] * (1.0f / 32768.0f), 2.0f);
}

static grass_light_cache_entry_t *R_GrassBeginLightCache (void)
{
	r_grass_light_cache_generation++;
	if (!r_grass_light_cache_generation)
	{
		memset(r_grass_light_cache, 0, sizeof(r_grass_light_cache));
		r_grass_light_cache_generation = 1;
	}

	return r_grass_light_cache;
}

static void R_GrassLightForPointCached (const qmodel_t *model, const msurface_t *s, const grass_dlight_list_t *dlights, const vec3_t point, qboolean cheap, grass_light_cache_entry_t *cache, vec3_t light)
{
	int i, qx, qy, qz;
	unsigned int hash;

	if (!cache)
	{
		R_GrassLightForPoint(model, s, dlights, point, cheap, light);
		return;
	}

	qx = (int)floorf(point[0] * (1.0f / GRASS_LIGHT_CACHE_CELL));
	qy = (int)floorf(point[1] * (1.0f / GRASS_LIGHT_CACHE_CELL));
	qz = (int)floorf(point[2] * (1.0f / GRASS_LIGHT_CACHE_CELL));
	hash = R_GrassHashUInt((unsigned int)qx * 73856093U ^ (unsigned int)qy * 19349663U ^ (unsigned int)qz * 83492791U ^ (cheap ? 0x9e3779b9U : 0U));

	for (i = 0; i < GRASS_LIGHT_CACHE_PROBES; i++)
	{
		grass_light_cache_entry_t *entry;

		entry = &cache[(hash + (unsigned int)i) & (GRASS_LIGHT_CACHE_SIZE - 1)];
		if (entry->generation == r_grass_light_cache_generation)
		{
			if (entry->cheap == cheap && entry->cell[0] == qx && entry->cell[1] == qy && entry->cell[2] == qz)
			{
				VectorCopy(entry->light, light);
				return;
			}
			continue;
		}

		entry->generation = r_grass_light_cache_generation;
		entry->cheap = cheap;
		entry->cell[0] = qx;
		entry->cell[1] = qy;
		entry->cell[2] = qz;
		R_GrassLightForPoint(model, s, dlights, point, cheap, entry->light);
		VectorCopy(entry->light, light);
		return;
	}

	R_GrassLightForPoint(model, s, dlights, point, cheap, light);
}

static void R_GrassSurfaceNormal (const msurface_t *s, vec3_t normal)
{
	VectorCopy(s->plane->normal, normal);
	if (s->flags & SURF_PLANEBACK)
		VectorScale(normal, -1.0f, normal);
}

static unsigned int R_GrassTexStringHash (void)
{
	const unsigned char *s;
	unsigned int hash;

	s = (const unsigned char *)(r_grass_tex.string ? r_grass_tex.string : "");
	hash = 2166136261U;
	while (*s)
	{
		hash ^= *s++;
		hash *= 16777619U;
	}

	return hash;
}

static qboolean R_GrassSurfaceCanHaveBlades (const msurface_t *s)
{
	vec3_t normal;

	if (!s || !s->texinfo || !s->texinfo->texture || !s->polys)
		return false;
	if (s->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE | SURF_DRAWFENCE))
		return false;
	if (!R_TextureHasGrass(s->texinfo->texture))
		return false;

	R_GrassSurfaceNormal(s, normal);
	return normal[2] >= 0.35f;
}

static qboolean R_GrassScanModelForBladeSurfaces (qmodel_t *model)
{
	int i, firstsurface, numsurfaces;
	msurface_t *s;

	if (!model || model->type != mod_brush || !model->surfaces)
		return false;

	firstsurface = model->firstmodelsurface;
	numsurfaces = model->nummodelsurfaces;
	if (firstsurface < 0 || firstsurface > model->numsurfaces ||
		numsurfaces <= 0 || numsurfaces > model->numsurfaces - firstsurface)
		return false;

	for (i = 0, s = model->surfaces + firstsurface; i < numsurfaces; i++, s++)
		if (R_GrassSurfaceCanHaveBlades(s))
			return true;

	return false;
}

static qboolean R_GrassRefreshPresenceCache (qmodel_t *model, grass_presence_cache_t *cache)
{
	int i, firstsurface, numsurfaces;
	msurface_t *s;

	if (!cache)
		return R_GrassScanModelForBladeSurfaces(model);

	cache->num_blade_surfaces = 0;
	if (cache->surface_blade_flags)
		memset(cache->surface_blade_flags, 0, (size_t)cache->numsurfaces * sizeof(*cache->surface_blade_flags));

	if (!model || model->type != mod_brush || !model->surfaces)
		return false;

	firstsurface = model->firstmodelsurface;
	numsurfaces = model->nummodelsurfaces;
	if (firstsurface < 0 || firstsurface > model->numsurfaces ||
		numsurfaces <= 0 || numsurfaces > model->numsurfaces - firstsurface)
		return false;

	for (i = 0, s = model->surfaces + firstsurface; i < numsurfaces; i++, s++)
	{
		if (!R_GrassSurfaceCanHaveBlades(s))
			continue;
		if (cache->blade_surfaces)
			cache->blade_surfaces[cache->num_blade_surfaces] = i;
		cache->num_blade_surfaces++;
		if (cache->surface_blade_flags)
			cache->surface_blade_flags[i] = 1;
	}

	return cache->num_blade_surfaces > 0;
}

static void R_GrassFreePresenceCache (grass_presence_cache_t *cache)
{
	if (!cache)
		return;

	free(cache->blade_surfaces);
	free(cache->surface_blade_flags);
	free(cache->surface_visframes);
	free(cache);
}

static grass_presence_cache_t *R_GrassGetPresenceCache (qmodel_t *model, qboolean create)
{
	grass_presence_cache_t **link, *cache;
	unsigned int texhash;

	if (!model)
		return NULL;

	// A world change frees both caches, including any presence data used by the draw loop.
	R_GrassResetCachesIfWorldChanged();
	texhash = R_GrassTexStringHash();
	for (link = &r_grass_presence_caches; (cache = *link); )
	{
		if (cache->model != model)
		{
			link = &cache->next;
			continue;
		}

		if (cache->firstsurface != model->firstmodelsurface ||
			cache->numsurfaces != model->nummodelsurfaces)
		{
			*link = cache->next;
			R_GrassFreePresenceCache(cache);
			continue;
		}

		if (cache->texhash != texhash)
		{
			cache->texhash = texhash;
			R_GrassRefreshPresenceCache(model, cache);
		}
		return cache;
	}

	if (!create)
		return NULL;

	cache = (grass_presence_cache_t *)calloc(1, sizeof(*cache));
	if (!cache)
		return NULL;

	cache->model = model;
	cache->firstsurface = model->firstmodelsurface;
	cache->numsurfaces = model->nummodelsurfaces;
	cache->texhash = texhash;
	if (cache->numsurfaces > 0)
	{
		cache->blade_surfaces = (int *)calloc((size_t)cache->numsurfaces, sizeof(*cache->blade_surfaces));
		cache->surface_blade_flags = (byte *)calloc((size_t)cache->numsurfaces, sizeof(*cache->surface_blade_flags));
		cache->surface_visframes = (int *)calloc((size_t)cache->numsurfaces, sizeof(*cache->surface_visframes));
	}
	R_GrassRefreshPresenceCache(model, cache);
	cache->next = r_grass_presence_caches;
	r_grass_presence_caches = cache;
	return cache;
}

static qboolean R_GrassPresenceCacheHasBladeSurfaces (const grass_presence_cache_t *cache)
{
	return cache && cache->num_blade_surfaces > 0;
}

static int R_GrassSurfacePresenceIndex (const grass_presence_cache_t *cache, const qmodel_t *model, const msurface_t *s)
{
	int index;

	if (!cache || !model || !s)
		return -1;

	index = (int)(s - (model->surfaces + cache->firstsurface));
	if (index < 0 || index >= cache->numsurfaces)
		return -1;

	return index;
}

static qboolean R_GrassSurfaceCanHaveBladesCached (const grass_presence_cache_t *cache, qmodel_t *model, const msurface_t *s)
{
	int index;

	index = R_GrassSurfacePresenceIndex(cache, model, s);
	if (index < 0)
		return false;
	if (!cache->surface_blade_flags)
		return R_GrassSurfaceCanHaveBlades(s);

	return cache->surface_blade_flags[index] != 0;
}

#ifndef SDL_THREADS_DISABLED
static void R_GrassMarkSurfaceVisibleCached (grass_presence_cache_t *cache, qmodel_t *model, const msurface_t *s)
{
	int index;

	index = R_GrassSurfacePresenceIndex(cache, model, s);
	if (index < 0 || !cache->surface_visframes)
		return;

	cache->surface_visframes[index] = r_visframecount;
}
#endif

static qboolean R_GrassSurfaceVisibleCached (const grass_presence_cache_t *cache, qmodel_t *model, const msurface_t *s, texchain_t chain, qboolean use_presence_vis)
{
	int index;

	if (chain != chain_world)
		return true;
	if (!use_presence_vis && s->visframe == r_visframecount)
		return true;

	index = R_GrassSurfacePresenceIndex(cache, model, s);
	return index >= 0 && cache->surface_visframes &&
		cache->surface_visframes[index] == r_visframecount;
}

static unsigned int R_GrassSurfaceLightstyleHash (const msurface_t *s)
{
	unsigned int hash;
	int maps;

	hash = 2166136261U;
	for (maps = 0; maps < MAXLIGHTMAPS && s->styles[maps] != INVALID_LIGHTSTYLE; maps++)
	{
		hash ^= (unsigned int)s->styles[maps] + 0x9e3779b9U;
		hash *= 16777619U;
		hash ^= (unsigned int)d_lightstylevalue[s->styles[maps]];
		hash *= 16777619U;
	}

	return hash;
}

static qboolean R_GrassColorsMatch (const vec3_t a, const vec3_t b)
{
	return fabsf(a[0] - b[0]) < 0.0001f &&
		fabsf(a[1] - b[1]) < 0.0001f &&
		fabsf(a[2] - b[2]) < 0.0001f;
}

static void R_GrassLODParams (float dist, float lod, grass_lod_params_t *params)
{
	float nearclip;

	params->dist = dist;
	params->dist2 = dist * dist;
	params->lod = lod;
	params->use_dist = dist > 0.0f;
	if (dist <= 0.0f)
	{
		params->nearclip2 = 0.0f;
		params->invfade = 0.0f;
		return;
	}

	nearclip = dist * 0.25f;
	params->nearclip2 = nearclip * nearclip;
	params->invfade = 1.0f / (dist - nearclip);
}

static float R_GrassDensityScaleForDelta (const vec3_t delta, const grass_lod_params_t *params)
{
	float d2, d, fade;

	if (!params->use_dist)
		return 1.0f;

	d2 = DotProduct(delta, delta);
	if (d2 >= params->dist2)
		return 0.0f;

	if (params->lod <= 0.0f)
		return 1.0f;

	if (d2 <= params->nearclip2)
		return 1.0f;

	d = sqrtf(d2);
	fade = (params->dist - d) * params->invfade;
	fade = CLAMP(0.0f, fade, 1.0f);
	fade = fade * fade * (3.0f - 2.0f * fade);
	fade *= fade;
	if (params->lod > 1.0f)
		fade = powf(fade, params->lod);

	return fade;
}

static float R_GrassSurfaceDensityScale (const msurface_t *s, const vec3_t vieworg, const grass_lod_params_t *lodparams)
{
	int i;
	vec3_t closest, delta;

	for (i = 0; i < 3; i++)
		closest[i] = CLAMP(s->mins[i], vieworg[i], s->maxs[i]);

	VectorSubtract(closest, vieworg, delta);

	return R_GrassDensityScaleForDelta(delta, lodparams);
}

static float R_GrassPointDensityScale (const vec3_t point, const vec3_t vieworg, const grass_lod_params_t *lodparams)
{
	vec3_t delta;

	VectorSubtract(point, vieworg, delta);

	return R_GrassDensityScaleForDelta(delta, lodparams);
}

static qboolean R_GrassSurfaceVolumeCulled (const msurface_t *s, const entity_t *ent, const vec3_t normal, float maxheight, float movement)
{
	int i, x, y, z;
	float sidepad;
	vec3_t mins, maxs, worldmins, worldmaxs;

	sidepad = 2.0f + maxheight * (0.45f + 0.22f * movement);
	VectorCopy(s->mins, mins);
	VectorCopy(s->maxs, maxs);

	for (i = 0; i < 3; i++)
	{
		mins[i] -= sidepad;
		maxs[i] += sidepad;
		if (normal[i] > 0.0f)
			maxs[i] += maxheight * normal[i];
		else
			mins[i] += maxheight * normal[i];
	}

	if (!ent || (!ent->origin[0] && !ent->origin[1] && !ent->origin[2] &&
		!ent->angles[0] && !ent->angles[1] && !ent->angles[2]))
		return R_CullBox(mins, maxs);

	worldmins[0] = worldmins[1] = worldmins[2] = 999999.0f;
	worldmaxs[0] = worldmaxs[1] = worldmaxs[2] = -999999.0f;
	for (x = 0; x < 2; x++)
	for (y = 0; y < 2; y++)
	for (z = 0; z < 2; z++)
	{
		vec3_t corner, worldcorner;

		corner[0] = x ? maxs[0] : mins[0];
		corner[1] = y ? maxs[1] : mins[1];
		corner[2] = z ? maxs[2] : mins[2];
		R_GrassPointFromEntitySpace(ent, corner, worldcorner);
		for (i = 0; i < 3; i++)
		{
			worldmins[i] = q_min(worldmins[i], worldcorner[i]);
			worldmaxs[i] = q_max(worldmaxs[i], worldcorner[i]);
		}
	}

	return R_CullBox(worldmins, worldmaxs);
}

static void R_GrassBasisForSurface (const msurface_t *s, const vec3_t normal, vec3_t tangent, vec3_t bitangent)
{
	if (fabsf(normal[2]) < 0.98f)
	{
		tangent[0] = -normal[1];
		tangent[1] = normal[0];
		tangent[2] = 0.0f;
	}
	else
	{
		tangent[0] = 1.0f;
		tangent[1] = 0.0f;
		tangent[2] = 0.0f;
	}
	if (VectorNormalize(tangent) == 0.0f)
	{
		tangent[0] = 1.0f;
		tangent[1] = 0.0f;
		tangent[2] = 0.0f;
	}

	CrossProduct(normal, tangent, bitangent);
	VectorNormalize(bitangent);
}

static void R_GrassShaderSideForPoint (const vec3_t vieworg, const vec3_t point, const vec3_t normal, const vec3_t tangent, vec3_t side)
{
	float d;
	vec3_t viewdir;

	VectorSubtract(vieworg, point, viewdir);

	d = DotProduct(viewdir, normal);
	VectorMA(viewdir, -d, normal, viewdir);
	if (VectorNormalize(viewdir) == 0.0f)
	{
		VectorCopy(tangent, side);
		return;
	}

	CrossProduct(normal, viewdir, side);
	if (VectorNormalize(side) == 0.0f)
		VectorCopy(tangent, side);
}

static unsigned int R_GrassHashCell (int x, int y, unsigned int salt)
{
	return R_GrassHashUInt((unsigned int)x * 73856093U ^ (unsigned int)y * 19349663U ^ salt * 83492791U);
}

static int R_GrassFloorDiv (int value, int divisor)
{
	if (value >= 0)
		return value / divisor;
	return -((-value + divisor - 1) / divisor);
}

static int R_GrassHashOffset (unsigned int seed, int size)
{
	int offset;

	offset = (int)(R_GrassHashFloat(seed) * (float)size);
	if (offset >= size)
		offset = size - 1;
	return offset;
}

static int R_GrassCellStepForScale (float scale)
{
	if (scale <= 0.015625f)
		return 8;
	if (scale <= 0.0625f)
		return 4;
	if (scale <= 0.25f)
		return 2;
	return 1;
}

static float R_GrassHashBell (unsigned int seed)
{
	float h;

	h = R_GrassHashFloat(seed + 11U);
	h += R_GrassHashFloat(seed + 47U);
	h += R_GrassHashFloat(seed + 109U);
	return h * (1.0f / 3.0f);
}

static float R_GrassWeatherNoise (float x, float y, unsigned int salt)
{
	int ix, iy;
	float fx, fy, n00, n10, n01, n11;

	ix = (int)floorf(x);
	iy = (int)floorf(y);
	fx = x - ix;
	fy = y - iy;
	fx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
	fy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);

	// tile so the wrapped gust scroll in R_GrassWind stays seamless
	ix &= GRASS_WIND_NOISE_PERIOD - 1;
	iy &= GRASS_WIND_NOISE_PERIOD - 1;
	n00 = R_GrassHashFloat(R_GrassHashCell(ix, iy, salt));
	n10 = R_GrassHashFloat(R_GrassHashCell((ix + 1) & (GRASS_WIND_NOISE_PERIOD - 1), iy, salt));
	n01 = R_GrassHashFloat(R_GrassHashCell(ix, (iy + 1) & (GRASS_WIND_NOISE_PERIOD - 1), salt));
	n11 = R_GrassHashFloat(R_GrassHashCell((ix + 1) & (GRASS_WIND_NOISE_PERIOD - 1), (iy + 1) & (GRASS_WIND_NOISE_PERIOD - 1), salt));

	return (n00 + (n10 - n00) * fx) * (1.0f - fy) + (n01 + (n11 - n01) * fx) * fy;
}

static float R_GrassWindBend (const grass_wind_t *wind, const vec3_t pos, float height, float movement, unsigned int seed, vec3_t bend)
{
	float time, veer, cv, sv, dir[2], gust, rnd, stiffness, rate, lean, flutter, flutterside, scale, len2;

	if (movement <= 0.0f)
	{
		bend[0] = bend[1] = bend[2] = 0.0f;
		return 0.0f;
	}

	time = R_GrassAnimTime();

	// local veer around the prevailing direction so a field doesn't lean in lockstep
	veer = (R_GrassWeatherNoise(pos[0] * 0.0011f + time * 0.004f, pos[1] * 0.0011f - time * 0.003f, 17U) - 0.5f) * 0.8f;
	cv = cosf(veer);
	sv = sinf(veer);
	dir[0] = wind->dir[0] * cv - wind->dir[1] * sv;
	dir[1] = wind->dir[0] * sv + wind->dir[1] * cv;

	// gust bands travelling downwind, with calm patches between them
	gust = 0.7f * R_GrassWeatherNoise(pos[0] * wind->gustfreq - wind->scroll[0], pos[1] * wind->gustfreq - wind->scroll[1], 53U);
	gust += 0.3f * R_GrassWeatherNoise(pos[0] * wind->gustfreq * 2.3f - wind->scroll[2], pos[1] * wind->gustfreq * 2.3f - wind->scroll[3], 97U);
	gust = CLAMP(0.0f, (gust - 0.36f) * (1.0f / 0.46f), 1.0f);
	gust = gust * gust * (3.0f - 2.0f * gust) * wind->strength;

	// blades lean downwind and flutter around that lean, harder inside a gust
	rnd = R_GrassHashFloat(seed + 73U);
	stiffness = 0.75f + 0.5f * R_GrassHashFloat(seed + 151U);
	rate = 4.5f + 3.0f * rnd;
	lean = (0.035f + 0.14f * gust) * stiffness;
	flutter = (0.006f + 0.035f * gust) * sinf(fmodf(time * rate, 2.0f * M_PI) + rnd * 2.0f * M_PI);
	flutterside = (0.008f + 0.025f * gust) * sinf(fmodf(time * rate * 1.37f, 2.0f * M_PI) + rnd * 4.0f * M_PI);

	scale = height * movement;
	bend[0] = (dir[0] * (lean + flutter) - dir[1] * flutterside) * scale;
	bend[1] = (dir[1] * (lean + flutter) + dir[0] * flutterside) * scale;

	// swing the tip on an arc so blades keep their length instead of stretching
	len2 = bend[0] * bend[0] + bend[1] * bend[1];
	bend[2] = -(height - sqrtf(q_max(height * height - len2, height * height * 0.25f)));
	return gust;
}

/*
How much of a blade to draw: blades grow out of the turf across the LOD
thinning threshold and sink back in toward the draw distance, so neither
cutoff pops. Mirrors the static path in the grass vertex shader. The shader
modes sink over the band their old alpha fade covered; fixed-function blades
never faded, so they keep their reach and only sink over the last quarter.
*/
static float R_GrassBladeGrow (float lodchance, float lodrand, const vec3_t pos, const vec3_t vieworg, const grass_lod_params_t *lodparams, qboolean shader)
{
	float fadestart = shader ? 0.55f : 0.75f;
	float fadeend = shader ? 0.85f : 1.0f;
	float grow, d, f;
	vec3_t delta;

	grow = 1.0f;
	if (lodchance < 1.0f)
		grow = CLAMP(0.0f, (lodchance - lodrand) / (0.35f * lodchance), 1.0f); // ramp scales with the chance so far blades aren't all stunted
	if (grow > 0.0f && lodparams->use_dist)
	{
		VectorSubtract(pos, vieworg, delta);
		d = sqrtf(DotProduct(delta, delta));
		f = CLAMP(0.0f, (d - lodparams->dist * fadestart) / (lodparams->dist * (fadeend - fadestart)), 1.0f);
		grow *= 1.0f - f * f * (3.0f - 2.0f * f);
	}
	return grow;
}

static qboolean R_GrassPointInTriangle2D (float pu, float pv, float au, float av, float bu, float bv, float cu, float cv, float invdenom, float *ba, float *bb, float *bc)
{
	*ba = ((bv - cv) * (pu - cu) + (cu - bu) * (pv - cv)) * invdenom;
	*bb = ((cv - av) * (pu - cu) + (au - cu) * (pv - cv)) * invdenom;
	*bc = 1.0f - *ba - *bb;

	return *ba >= 0.0f && *bb >= 0.0f && *bc >= 0.0f;
}

static void R_GrassClearSurfaceShaderVBO (grass_surface_cache_t *cache, int index)
{
	if (cache->shader_vbo[index] && gl_vbo_able && GL_DeleteBuffersFunc)
	{
		GL_BindBuffer(GL_ARRAY_BUFFER, 0);
		GL_DeleteBuffersFunc(1, &cache->shader_vbo[index]);
	}
	cache->shader_vbo[index] = 0;
	cache->shader_vertex_count[index] = 0;
	cache->shader_baseheight[index] = 0.0f;
	cache->shader_basecolor[index][0] = cache->shader_basecolor[index][1] = cache->shader_basecolor[index][2] = 0.0f;
	cache->shader_tipcolor[index][0] = cache->shader_tipcolor[index][1] = cache->shader_tipcolor[index][2] = 0.0f;
	cache->shader_lightstyle_hash[index] = 0;
	cache->shader_built[index] = false;
	cache->shader_failed[index] = false;
}

static void R_GrassClearSurfaceShaderVBOs (grass_surface_cache_t *cache)
{
	int i;

	for (i = 0; i < GRASS_SHADER_LOD_LEVELS; i++)
		R_GrassClearSurfaceShaderVBO(cache, i);
}

static void R_GrassClearSurfaceCache (grass_surface_cache_t *cache)
{
	R_GrassClearSurfaceShaderVBOs(cache);
	free(cache->blades);
	cache->blades = NULL;
	cache->count = 0;
	cache->capacity = 0;
	cache->built = false;
	cache->failed = false;
	cache->surface = NULL;
}

static void R_GrassClearModelCache (grass_model_cache_t *cache)
{
	int i;

	if (!cache->surfaces)
		return;

	for (i = 0; i < cache->numsurfaces; i++)
		R_GrassClearSurfaceCache(&cache->surfaces[i]);
}

static void R_GrassClearBrushSubmodelBlockers (void)
{
	free(r_grass_brush_blocker_submodels);
	free(r_grass_brush_blockers);
	r_grass_brush_blocker_submodels = NULL;
	r_grass_brush_blocker_submodel_count = 0;
	r_grass_brush_blockers = NULL;
	r_grass_brush_blocker_count = 0;
	r_grass_brush_blocker_worldmodel = NULL;
}

static void R_GrassFreePresenceCaches (void)
{
	grass_presence_cache_t *cache, *next;

	for (cache = r_grass_presence_caches; cache; cache = next)
	{
		next = cache->next;
		R_GrassFreePresenceCache(cache);
	}

	r_grass_presence_caches = NULL;
}

static void R_GrassRemovePresenceCache (qmodel_t *mod)
{
	grass_presence_cache_t **link, *cache;

	for (link = &r_grass_presence_caches; (cache = *link); )
	{
		if (cache->model == mod)
		{
			*link = cache->next;
			R_GrassFreePresenceCache(cache);
		}
		else
			link = &cache->next;
	}
}

static void R_GrassFreeAllModelCaches (void)
{
	grass_model_cache_t *cache, *next;

	for (cache = r_grass_model_caches; cache; cache = next)
	{
		next = cache->next;
		R_GrassClearModelCache(cache);
		free(cache->surfaces);
		free(cache);
	}

	r_grass_model_caches = NULL;
	R_GrassFreePresenceCaches();
	r_grass_cache_worldmodel = cl.worldmodel;
	R_GrassClearBrushSubmodelBlockers();
}

void R_GrassCache_Cleanup (qmodel_t *mod)
{
	grass_model_cache_t **link, *cache;

	if (!mod)
	{
		R_GrassFreeAllModelCaches();
		return;
	}

	R_GrassRemovePresenceCache(mod);

	for (link = &r_grass_model_caches; (cache = *link); )
	{
		if (cache->model == mod)
		{
			*link = cache->next;
			R_GrassClearModelCache(cache);
			free(cache->surfaces);
			free(cache);
		}
		else
			link = &cache->next;
	}

	if (r_grass_cache_worldmodel == mod)
		r_grass_cache_worldmodel = NULL;
	if (r_grass_brush_blocker_worldmodel == mod)
		R_GrassClearBrushSubmodelBlockers();
}

static void R_GrassClearAllShaderVBOs (void)
{
	grass_model_cache_t *cache;
	int i;

	for (cache = r_grass_model_caches; cache; cache = cache->next)
	{
		if (!cache->surfaces)
			continue;
		for (i = 0; i < cache->numsurfaces; i++)
			R_GrassClearSurfaceShaderVBOs(&cache->surfaces[i]);
	}
}

void R_GrassShutdown (void)
{
	R_GrassFreeAllModelCaches();
	r_grass_cache_worldmodel = NULL;
	R_GrassClearBrushSubmodelBlockers();
	R_GrassShutdownGL();
	free(r_grass_vertex_batch);
	r_grass_vertex_batch = NULL;
	r_grass_vertex_count = 0;
}

void R_GrassShutdownGL (void)
{
	R_GrassClearAllShaderVBOs();
	if (r_grass_vertex_vbo && gl_vbo_able && GL_DeleteBuffersFunc)
	{
		GL_BindBuffer(GL_ARRAY_BUFFER, 0);
		GL_DeleteBuffersFunc(1, &r_grass_vertex_vbo);
	}
	r_grass_vertex_vbo = 0;
}

static void R_GrassResetCachesIfWorldChanged (void)
{
	if (r_grass_cache_worldmodel != cl.worldmodel)
		R_GrassFreeAllModelCaches();
}

static qboolean R_GrassAppendCachedBlade (grass_surface_cache_t *cache, const vec3_t pos, int cell_x, int cell_y, unsigned int cellseed)
{
	static qboolean warned;
	grass_cached_blade_t *blade;
	unsigned int seed;

	if (cache->count >= cache->capacity)
	{
		int newcapacity;
		void *newblades;

		newcapacity = cache->capacity ? cache->capacity * 2 : 256;
		if (newcapacity < cache->count + 1)
			newcapacity = cache->count + 1;

		newblades = realloc(cache->blades, sizeof(*cache->blades) * (size_t)newcapacity);
		if (!newblades)
		{
			if (!warned)
			{
				warned = true;
				Con_Printf("R_DrawGrassBlades: failed to allocate grass placement cache\n");
			}
			return false;
		}

		cache->blades = (grass_cached_blade_t *)newblades;
		cache->capacity = newcapacity;
	}

	seed = R_GrassHashUInt(cellseed);
	blade = &cache->blades[cache->count++];
	VectorCopy(pos, blade->pos);
	blade->seed = seed;
	blade->bladebits = R_GrassHashUInt(seed + 61U);
	blade->colorbits = R_GrassHashUInt(seed + 149U);
	blade->amountbits = R_GrassHashUInt(seed + 101U);
	blade->lodbits = R_GrassHashUInt(cellseed + 43U);
	blade->heightscale = 0.58f + R_GrassHashBell(seed) * 0.86f;
	blade->cell_x = cell_x;
	blade->cell_y = cell_y;
	return true;
}

static qboolean R_GrassBrushClassBlocksWorldGrass (const char *classname)
{
	if (!classname || !classname[0])
		return false;
	if (!q_strncasecmp(classname, "func_wall", 9) ||
		!q_strncasecmp(classname, "func_illusionary", 16) ||
		!q_strncasecmp(classname, "func_detail", 11))
		return false;

	return q_strcasestr(classname, "door") != NULL ||
		q_strcasestr(classname, "plat") != NULL ||
		q_strcasestr(classname, "train") != NULL ||
		q_strcasestr(classname, "button") != NULL ||
		q_strcasestr(classname, "lift") != NULL ||
		q_strcasestr(classname, "elev") != NULL;
}

static void R_GrassMarkBrushSubmodelBlocker (const char *modelname)
{
	int submodel;

	if (!modelname || modelname[0] != '*' || !r_grass_brush_blocker_submodels)
		return;

	submodel = Q_atoi(modelname + 1);
	if (submodel <= 0 || submodel >= r_grass_brush_blocker_submodel_count)
		return;

	r_grass_brush_blocker_submodels[submodel >> 3] |= (byte)(1u << (submodel & 7));
}

static qboolean R_GrassBrushSubmodelMarked (const qmodel_t *m)
{
	unsigned int submodel;

	if (!m || m->submodelof != cl.worldmodel || !r_grass_brush_blocker_submodels)
		return false;

	submodel = m->submodelidx;
	if (submodel >= (unsigned int)r_grass_brush_blocker_submodel_count)
		return false;
	return (r_grass_brush_blocker_submodels[submodel >> 3] & (1u << (submodel & 7))) != 0;
}

static void R_GrassBuildBrushSubmodelBlockers (void)
{
	static qboolean warned_alloc;
	const char *data;
	int bytes, i, count;
	qboolean parse_failed;

	R_GrassClearBrushSubmodelBlockers();
	r_grass_brush_blocker_worldmodel = cl.worldmodel;
	if (!cl.worldmodel || cl.worldmodel->numsubmodels <= 1 || !cl.worldmodel->entities)
		return;

	r_grass_brush_blocker_submodel_count = cl.worldmodel->numsubmodels;
	bytes = (r_grass_brush_blocker_submodel_count + 7) >> 3;
	r_grass_brush_blocker_submodels = (byte *)calloc(1, (size_t)bytes);
	if (!r_grass_brush_blocker_submodels)
	{
		if (!warned_alloc)
		{
			warned_alloc = true;
			Con_Printf("R_DrawGrassBlades: failed to allocate grass brush blocker map\n");
		}
		return;
	}

	data = cl.worldmodel->entities;
	parse_failed = false;
	while ((data = COM_Parse(data)) != NULL)
	{
		char classname[128], modelname[64];

		if (com_token[0] != '{')
			break;

		classname[0] = 0;
		modelname[0] = 0;
		while (1)
		{
			char key[128];

			data = COM_Parse(data);
			if (!data)
			{
				parse_failed = true;
				break;
			}
			if (com_token[0] == '}')
				break;

			q_strlcpy(key, com_token, sizeof(key));
			data = COM_ParseEx(data, CPE_ALLOWTRUNC);
			if (!data)
			{
				parse_failed = true;
				break;
			}

			if (!q_strcasecmp(key, "classname"))
				q_strlcpy(classname, com_token, sizeof(classname));
			else if (!q_strcasecmp(key, "model"))
				q_strlcpy(modelname, com_token, sizeof(modelname));
		}

		if (parse_failed)
			break;
		if (R_GrassBrushClassBlocksWorldGrass(classname))
			R_GrassMarkBrushSubmodelBlocker(modelname);
	}

	r_grass_brush_blockers = (grass_brush_blocker_t *)calloc((size_t)r_grass_brush_blocker_submodel_count, sizeof(*r_grass_brush_blockers));
	if (!r_grass_brush_blockers)
	{
		if (!warned_alloc)
		{
			warned_alloc = true;
			Con_Printf("R_DrawGrassBlades: failed to allocate grass brush blocker bounds\n");
		}
		return;
	}

	count = cl.model_count < MAX_MODELS ? cl.model_count : MAX_MODELS;
	for (i = 1; i < count; i++)
	{
		qmodel_t *m = cl.model_precache[i];
		grass_brush_blocker_t *blocker;

		if (!m || m->type != mod_brush || m->name[0] != '*' || !R_GrassBrushSubmodelMarked(m))
			continue;
		if (r_grass_brush_blocker_count >= r_grass_brush_blocker_submodel_count)
			break;

		blocker = &r_grass_brush_blockers[r_grass_brush_blocker_count++];
		VectorCopy(m->mins, blocker->mins);
		VectorCopy(m->maxs, blocker->maxs);
	}
}

static qboolean R_GrassBrushSubmodelBlocksWorldGrass (const qmodel_t *m)
{
	if (r_grass_brush_blocker_worldmodel != cl.worldmodel)
		R_GrassBuildBrushSubmodelBlockers();

	return R_GrassBrushSubmodelMarked(m);
}

static qboolean R_GrassBrushEntityBlocksGrass (const entity_t *ent)
{
	return ent && ent->model && ent->model->type == mod_brush &&
		ent->model->name[0] == '*' && R_GrassBrushSubmodelBlocksWorldGrass(ent->model);
}

static qboolean R_GrassEntityAllowsGrass (const entity_t *ent)
{
	if (!ent)
		return true;
	if (ENTALPHA_DECODE(ent->alpha) < 1.0f)
		return false;
	if (ent->effects & EF_ADDITIVE)
		return false;
	if (ent->netstate.scale != ENTSCALE_DEFAULT)
		return false;
	if (ent->angles[0] || ent->angles[1] || ent->angles[2])
		return false;
	return !R_GrassBrushEntityBlocksGrass(ent);
}

static qboolean R_GrassPointUnderBrushSubmodel (const vec3_t pos)
{
	int i;
	const float pad = 1.0f;

	if (r_grass_brush_blocker_worldmodel != cl.worldmodel)
		R_GrassBuildBrushSubmodelBlockers();

	for (i = 0; i < r_grass_brush_blocker_count; i++)
	{
		const grass_brush_blocker_t *blocker = &r_grass_brush_blockers[i];
		if (pos[0] < blocker->mins[0] - pad || pos[0] > blocker->maxs[0] + pad)
			continue;
		if (pos[1] < blocker->mins[1] - pad || pos[1] > blocker->maxs[1] + pad)
			continue;
		return true;
	}
	return false;
}

static qboolean R_GrassBuildSurfaceCache (grass_surface_cache_t *cache, const qmodel_t *model, const msurface_t *s, float cellsize)
{
	static qboolean warned_cell_scan;
	static qboolean warned_blade_cap;
	int tri;
	glpoly_t *p;
	vec3_t normal;

	R_GrassClearSurfaceCache(cache);
	cache->surface = s;
	cache->built = true;

	if (cellsize <= 0.0f || !s->polys)
		return true;

	R_GrassSurfaceNormal(s, normal);
	if (normal[2] < 0.35f)
		return true;

	p = s->polys;
	for (tri = 0; tri < (p->tridata ? p->numtris : p->numverts - 2); tri++)	// woods #collinear -- repaired triangles when present
	{
		float *va, *vb, *vc;
		float min_x, max_x, min_y, max_y, denom, invdenom;
		double cells;
		int cell_x, cell_y, first_x, last_x, first_y, last_y;

		va = p->tridata ? p->verts[p->tridata[3 * tri]] : p->verts[0];
		vb = p->tridata ? p->verts[p->tridata[3 * tri + 1]] : p->verts[tri + 1];
		vc = p->tridata ? p->verts[p->tridata[3 * tri + 2]] : p->verts[tri + 2];
		if (!isfinite(va[0]) || !isfinite(va[1]) || !isfinite(va[2]) ||
			!isfinite(vb[0]) || !isfinite(vb[1]) || !isfinite(vb[2]) ||
			!isfinite(vc[0]) || !isfinite(vc[1]) || !isfinite(vc[2]))
			continue;
		denom = (vb[1] - vc[1]) * (va[0] - vc[0]) + (vc[0] - vb[0]) * (va[1] - vc[1]);
		if (!isfinite(denom) || fabsf(denom) < 0.001f)
			continue;
		invdenom = 1.0f / denom;

		min_x = q_min(va[0], q_min(vb[0], vc[0]));
		max_x = q_max(va[0], q_max(vb[0], vc[0]));
		min_y = q_min(va[1], q_min(vb[1], vc[1]));
		max_y = q_max(va[1], q_max(vb[1], vc[1]));
		if (!isfinite(min_x) || !isfinite(max_x) || !isfinite(min_y) || !isfinite(max_y))
			continue;

		first_x = (int)floorf(min_x / cellsize);
		last_x = (int)floorf(max_x / cellsize);
		first_y = (int)floorf(min_y / cellsize);
		last_y = (int)floorf(max_y / cellsize);

		cells = ((double)last_x - (double)first_x + 1.0) * ((double)last_y - (double)first_y + 1.0);
		if (cells > GRASS_SURFACE_CELL_SCAN_MAX)
		{
			if (!warned_cell_scan)
			{
				warned_cell_scan = true;
				Con_Printf("R_DrawGrassBlades: skipping oversized grass surface scan\n");
			}
			continue;
		}

		for (cell_y = first_y; cell_y <= last_y; cell_y++)
		for (cell_x = first_x; cell_x <= last_x; cell_x++)
		{
			unsigned int cellseed;
			float ba, bb, bc, px, py;
			vec3_t pos;

			if (cache->count >= GRASS_SURFACE_BLADE_MAX)
			{
				if (!warned_blade_cap)
				{
					warned_blade_cap = true;
					Con_Printf("R_DrawGrassBlades: capped grass placement cache for one surface\n");
				}
				return true;
			}

			cellseed = R_GrassHashCell(cell_x, cell_y, 0U);
			px = ((float)cell_x + R_GrassHashFloat(cellseed + 17U)) * cellsize;
			py = ((float)cell_y + R_GrassHashFloat(cellseed + 31U)) * cellsize;
			if (!R_GrassPointInTriangle2D(px, py, va[0], va[1], vb[0], vb[1], vc[0], vc[1], invdenom, &ba, &bb, &bc))
				continue;

			pos[0] = va[0] * ba + vb[0] * bb + vc[0] * bc;
			pos[1] = va[1] * ba + vb[1] * bb + vc[1] * bc;
			pos[2] = va[2] * ba + vb[2] * bb + vc[2] * bc;
			if (model == cl.worldmodel && R_GrassPointUnderBrushSubmodel(pos))
				continue;
			if (!R_GrassAppendCachedBlade(cache, pos, cell_x, cell_y, cellseed))
			{
				R_GrassClearSurfaceCache(cache);
				cache->surface = s;
				cache->built = true;
				cache->failed = true;
				return false;
			}
		}
	}

	return true;
}

static grass_model_cache_t *R_GrassGetModelCache (qmodel_t *model, float density, float cellsize)
{
	grass_model_cache_t *cache;

	for (cache = r_grass_model_caches; cache; cache = cache->next)
	{
		if (cache->model == model)
			break;
	}

	if (!cache)
	{
		cache = (grass_model_cache_t *)calloc(1, sizeof(*cache));
		if (!cache)
			return NULL;

		cache->model = model;
		cache->next = r_grass_model_caches;
		r_grass_model_caches = cache;
	}

	if (!cache->surfaces || cache->firstsurface != model->firstmodelsurface || cache->numsurfaces != model->nummodelsurfaces || fabsf(cache->density - density) > 0.001f)
	{
		R_GrassClearModelCache(cache);
		free(cache->surfaces);

		cache->firstsurface = model->firstmodelsurface;
		cache->numsurfaces = model->nummodelsurfaces;
		cache->density = density;
		cache->cellsize = cellsize;
		cache->surfaces = (grass_surface_cache_t *)calloc((size_t)cache->numsurfaces, sizeof(*cache->surfaces));
		if (!cache->surfaces)
		{
			cache->numsurfaces = 0;
			return NULL;
		}
	}

	return cache;
}

static grass_surface_cache_t *R_GrassGetSurfaceCache (grass_model_cache_t *modelcache, const msurface_t *s)
{
	int index;
	grass_surface_cache_t *cache;

	index = (int)(s - (modelcache->model->surfaces + modelcache->firstsurface));
	if (index < 0 || index >= modelcache->numsurfaces)
		return NULL;

	cache = &modelcache->surfaces[index];
	if (!cache->built || cache->surface != s)
		R_GrassBuildSurfaceCache(cache, modelcache->model, s, modelcache->cellsize);

	if (cache->failed)
		return NULL;
	return cache;
}

static qboolean R_GrassCachedBladeSelectedForStep (const grass_cached_blade_t *blade, int cellstep)
{
	unsigned int blockseed;
	int block_x, block_y, cell_x, cell_y;

	if (cellstep <= 1)
		return true;

	block_x = R_GrassFloorDiv(blade->cell_x, cellstep);
	block_y = R_GrassFloorDiv(blade->cell_y, cellstep);
	blockseed = R_GrassHashCell(block_x, block_y, (unsigned int)cellstep + 211U);
	cell_x = block_x * cellstep + R_GrassHashOffset(blockseed + 3U, cellstep);
	cell_y = block_y * cellstep + R_GrassHashOffset(blockseed + 7U, cellstep);

	return blade->cell_x == cell_x && blade->cell_y == cell_y;
}

static qboolean R_GrassEnsureVertexBatch (void)
{
	static qboolean warned;

	if (!r_grass_vertex_batch)
	{
		r_grass_vertex_batch = (grass_vertex_t *)malloc(sizeof(*r_grass_vertex_batch) * GRASS_VERTEX_BATCH_MAX);
		if (!r_grass_vertex_batch)
		{
			if (!warned)
			{
				warned = true;
				Con_Printf("R_DrawGrassBlades: failed to allocate grass vertex batch\n");
			}
			return false;
		}
	}

	if (!r_grass_vertex_vbo && gl_vbo_able && GL_GenBuffersFunc)
		GL_GenBuffersFunc(1, &r_grass_vertex_vbo);

	return true;
}

static void R_GrassFlushVertexBatch (void)
{
	static qboolean warned_incomplete;
	int drawcount;
	qboolean usevbo;

	if (r_grass_vertex_count <= 0)
		return;

	usevbo = R_GrassUseVertexVBO();
	drawcount = r_grass_vertex_count - (r_grass_vertex_count % 3);
	if (drawcount > 0)
	{
		if (usevbo)
		{
			GL_BindBuffer(GL_ARRAY_BUFFER, r_grass_vertex_vbo);
			GL_BufferDataFunc(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(*r_grass_vertex_batch) * (size_t)drawcount), r_grass_vertex_batch, GL_STREAM_DRAW);
		}
		glDrawArrays(GL_TRIANGLES, 0, drawcount);
	}
	if (drawcount != r_grass_vertex_count && !warned_incomplete)
	{
		warned_incomplete = true;
		Con_DPrintf("R_DrawGrassBlades: dropped incomplete grass vertex batch\n");
	}
	r_grass_vertex_count = 0;
}

static void R_GrassBeginVertexBatch (void)
{
	qboolean usevbo;

	r_grass_vertex_count = 0;

	usevbo = R_GrassUseVertexVBO();
	GL_BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	if (GL_ClientActiveTextureFunc)
		GL_ClientActiveTextureFunc(GL_TEXTURE0);

	if (usevbo)
		GL_BindBuffer(GL_ARRAY_BUFFER, r_grass_vertex_vbo);
	else
		GL_BindBuffer(GL_ARRAY_BUFFER, 0);

	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	if (usevbo)
	{
		glVertexPointer(3, GL_FLOAT, sizeof(*r_grass_vertex_batch), (const GLvoid *)offsetof(grass_vertex_t, vertex));
		glColorPointer(4, GL_FLOAT, sizeof(*r_grass_vertex_batch), (const GLvoid *)offsetof(grass_vertex_t, color));
		glTexCoordPointer(4, GL_FLOAT, sizeof(*r_grass_vertex_batch), (const GLvoid *)offsetof(grass_vertex_t, texcoord));
	}
	else
	{
		glVertexPointer(3, GL_FLOAT, sizeof(*r_grass_vertex_batch), r_grass_vertex_batch[0].vertex);
		glColorPointer(4, GL_FLOAT, sizeof(*r_grass_vertex_batch), r_grass_vertex_batch[0].color);
		glTexCoordPointer(4, GL_FLOAT, sizeof(*r_grass_vertex_batch), r_grass_vertex_batch[0].texcoord);
	}
}

static void R_GrassEndVertexBatch (void)
{
	R_GrassFlushVertexBatch();

	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
	GL_BindBuffer(GL_ARRAY_BUFFER, 0);
}

static void R_GrassAddVertex (const vec3_t vertex, const vec3_t color, float s, float t, float seed, float curl)
{
	grass_vertex_t *out;

	if (r_grass_vertex_count >= GRASS_VERTEX_BATCH_MAX)
		R_GrassFlushVertexBatch();
	if (r_grass_vertex_count >= GRASS_VERTEX_BATCH_MAX)
		return;

	out = &r_grass_vertex_batch[r_grass_vertex_count++];
	out->vertex[0] = vertex[0];
	out->vertex[1] = vertex[1];
	out->vertex[2] = vertex[2];
	out->color[0] = color[0];
	out->color[1] = color[1];
	out->color[2] = color[2];
	out->color[3] = 1.0f;
	out->texcoord[0] = s;
	out->texcoord[1] = t;
	out->texcoord[2] = seed;
	out->texcoord[3] = curl;
}

/*
Blades are curved leaves rather than flat spikes: a few segments up a
centerline that arches over in the blade's own rest direction, broad low
down and tapering to a point. The static path in the grass vertex shader
rebuilds the same shape, so keep the two in step.
*/
#define GRASS_BLADE_SEGMENTS 3
#define GRASS_BLADE_MAX_VERTS (GRASS_BLADE_SEGMENTS * 6 - 3)

static int R_GrassBladeLevels (qboolean simple, const float **levels)
{
	static const float full[GRASS_BLADE_SEGMENTS + 1] = { 0.0f, 0.38f, 0.72f, 1.0f };
	static const float single[2] = { 0.0f, 1.0f };

	*levels = simple ? single : full;
	return simple ? 1 : GRASS_BLADE_SEGMENTS;
}

static float R_GrassBladeWidthProfile (float t)
{
	return (1.0f - t * t) * (0.85f + 0.5f * t);
}

static float R_GrassBladeColorBlend (float t)
{
	// only the lowest part stays in the dark of the turf
	return 1.0f - (1.0f - t) * (1.0f - t);
}

// rest lean, packed as angle index + fraction so the static VBO carries it in one float
static float R_GrassBladeRestLean (unsigned int seed)
{
	return floorf(R_GrassHashFloat(seed + 211U) * 255.0f) + 0.08f + 0.34f * R_GrassHashFloat(seed + 307U);
}

static void R_GrassBladeLeanDir (float packedlean, const vec3_t tangent, const vec3_t bitangent, vec3_t leandir)
{
	float angle = floorf(packedlean) * (2.0f * M_PI / 255.0f);
	float ca = cosf(angle), sa = sinf(angle);

	leandir[0] = tangent[0] * ca + bitangent[0] * sa;
	leandir[1] = tangent[1] * ca + bitangent[1] * sa;
	leandir[2] = tangent[2] * ca + bitangent[2] * sa;
}

static void R_DrawGrassBlade (const vec3_t base, const vec3_t normal, const vec3_t side, const vec3_t leandir, float packedlean, const vec3_t bend, float sheen, float height, float width, float shade, float seed, float curl, const vec3_t basecolor, const vec3_t tipcolor, qboolean simple)
{
	const float *levels;
	int segs, k;
	float lean;
	vec3_t left[GRASS_BLADE_SEGMENTS + 1], right[GRASS_BLADE_SEGMENTS + 1], color[GRASS_BLADE_SEGMENTS + 1];
	float tc[GRASS_BLADE_SEGMENTS + 1];

	if ((r_grass_vertex_count % 3) != 0 || r_grass_vertex_count + GRASS_BLADE_MAX_VERTS > GRASS_VERTEX_BATCH_MAX)
		R_GrassFlushVertexBatch();

	segs = R_GrassBladeLevels(simple, &levels);
	lean = packedlean - floorf(packedlean);
	for (k = 0; k <= segs; k++)
	{
		float t, lt, w, blend, windt;
		vec3_t center;

		t = levels[k];
		lt = lean * t;
		VectorMA(base, height * t * sqrtf(1.0f - lt * lt), normal, center);
		VectorMA(center, height * lean * t * t, leandir, center);
		if (curl > 0.0f)
		{
			VectorMA(center, height * curl * 0.16f * t * t, side, center);
			VectorMA(center, -height * curl * 0.08f * t * t, normal, center);
		}
		windt = t * (0.2f + 0.8f * t);
		VectorMA(center, windt, bend, center);

		w = width * R_GrassBladeWidthProfile(t);
		VectorMA(center, w, side, left[k]);
		VectorMA(center, -w, side, right[k]);
		blend = R_GrassBladeColorBlend(t);
		color[k][0] = (basecolor[0] + (tipcolor[0] - basecolor[0]) * blend) * shade;
		color[k][1] = (basecolor[1] + (tipcolor[1] - basecolor[1]) * blend) * shade;
		color[k][2] = (basecolor[2] + (tipcolor[2] - basecolor[2]) * blend) * shade;
		color[k][0] *= 1.0f + 0.24f * sheen * windt; // same gust sheen as the grass fragment shader
		color[k][1] *= 1.0f + 0.22f * sheen * windt;
		color[k][2] *= 1.0f + 0.12f * sheen * windt;
		tc[k] = t * 2.0f - 1.0f;
	}

	for (k = 0; k < segs; k++)
	{
		R_GrassAddVertex(left[k], color[k], -0.055f, tc[k], seed, curl);
		R_GrassAddVertex(right[k], color[k], 0.055f, tc[k], seed, curl);
		if (k + 1 == segs)
		{
			R_GrassAddVertex(left[k + 1], color[k + 1], 0.0f, tc[k + 1], seed, curl);
			break;
		}
		R_GrassAddVertex(left[k + 1], color[k + 1], -0.055f, tc[k + 1], seed, curl);
		R_GrassAddVertex(right[k], color[k], 0.055f, tc[k], seed, curl);
		R_GrassAddVertex(right[k + 1], color[k + 1], 0.055f, tc[k + 1], seed, curl);
		R_GrassAddVertex(left[k + 1], color[k + 1], -0.055f, tc[k + 1], seed, curl);
	}
}

static int R_GrassShaderLODIndexForStep (int cellstep)
{
	if (cellstep >= 8)
		return 3;
	if (cellstep >= 4)
		return 2;
	if (cellstep >= 2)
		return 1;
	return 0;
}

static void R_GrassStoreShaderVBOKey (grass_surface_cache_t *cache, int index, float baseheight, const vec3_t basecolor, const vec3_t tipcolor, unsigned int lightstyle_hash)
{
	cache->shader_baseheight[index] = baseheight;
	VectorCopy(basecolor, cache->shader_basecolor[index]);
	VectorCopy(tipcolor, cache->shader_tipcolor[index]);
	cache->shader_lightstyle_hash[index] = lightstyle_hash;
}

static qboolean R_GrassShaderVBOKeyMatches (const grass_surface_cache_t *cache, int index, float baseheight, const vec3_t basecolor, const vec3_t tipcolor, unsigned int lightstyle_hash)
{
	return fabsf(cache->shader_baseheight[index] - baseheight) < 0.001f &&
		cache->shader_lightstyle_hash[index] == lightstyle_hash &&
		R_GrassColorsMatch(cache->shader_basecolor[index], basecolor) &&
		R_GrassColorsMatch(cache->shader_tipcolor[index], tipcolor);
}

static void R_GrassEmitShaderVertex (grass_shader_vertex_t *out, const vec3_t base, const vec3_t color, float s, float t, float seed, float curl, float height, float width, float lodrand, float packedlean)
{
	VectorCopy(base, out->base);
	out->color[0] = color[0];
	out->color[1] = color[1];
	out->color[2] = color[2];
	out->color[3] = 1.0f;
	out->bladecoord[0] = s;
	out->bladecoord[1] = t;
	out->bladecoord[2] = seed;
	out->bladecoord[3] = curl;
	out->geom[0] = height;
	out->geom[1] = width;
	out->geom[2] = lodrand;
	out->geom[3] = packedlean;
}

static qboolean R_GrassEnsureSurfaceShaderVBO (qmodel_t *model, const msurface_t *s, grass_surface_cache_t *cache, int cellstep, float baseheight, const vec3_t basecolor, const vec3_t tipcolor)
{
	int i, colorindex, lodindex, vertex_count;
	size_t maxverts;
	unsigned int lightstyle_hash;
	vec3_t normal;
	grass_shader_vertex_t *vertices;
	grass_dlight_list_t nodlights;
	grass_light_cache_entry_t *lightcacheptr;

	if (!R_GrassUseStaticShaderVBO() || !cache || cache->count <= 0)
		return false;

	lodindex = R_GrassShaderLODIndexForStep(cellstep);
	lightstyle_hash = R_GrassSurfaceLightstyleHash(s);
	if (cache->shader_built[lodindex] &&
		R_GrassShaderVBOKeyMatches(cache, lodindex, baseheight, basecolor, tipcolor, lightstyle_hash))
		return true;
	if (cache->shader_failed[lodindex] &&
		R_GrassShaderVBOKeyMatches(cache, lodindex, baseheight, basecolor, tipcolor, lightstyle_hash))
		return false;

	R_GrassClearSurfaceShaderVBO(cache, lodindex);
	R_GrassStoreShaderVBOKey(cache, lodindex, baseheight, basecolor, tipcolor, lightstyle_hash);

	R_GrassSurfaceNormal(s, normal);
	if (normal[2] < 0.35f)
		return false;

	maxverts = (size_t)cache->count * GRASS_BLADE_MAX_VERTS;
	vertices = (grass_shader_vertex_t *)malloc(sizeof(*vertices) * maxverts);
	if (!vertices)
	{
		cache->shader_failed[lodindex] = true;
		return false;
	}

	nodlights.count = 0;
	lightcacheptr = R_GrassBeginLightCache();
	vertex_count = 0;

	for (i = 0; i < cache->count; i++)
	{
		const grass_cached_blade_t *blade;
		unsigned int seed, bladebits;
		float height, width, shade, widthrand, shaderand, curlrand, curl, seedcoord, lodrand, packedlean;
		vec3_t base, light, variedbasecolor, variedtipcolor, litbasecolor, littipcolor;
		const float *levels;
		int segs, k;

		blade = &cache->blades[i];
		if (!R_GrassCachedBladeSelectedForStep(blade, cellstep))
			continue;

		seed = blade->seed;
		VectorMA(blade->pos, 0.8f, normal, base);

		bladebits = blade->bladebits;
		widthrand = (float)(bladebits & 0xffU) * (1.0f / 255.0f);
		shaderand = (float)((bladebits >> 8) & 0xffU) * (1.0f / 255.0f);
		height = baseheight * blade->heightscale;
		width = CLAMP(0.25f, height * (0.018f + widthrand * 0.020f), 0.80f) * 1.05f;
		shade = 0.75f + shaderand * 0.45f;
		curlrand = (float)((blade->colorbits >> 24) & 0xffU) * (1.0f / 255.0f);
		curl = curlrand > 0.90f ? 0.45f + (curlrand - 0.90f) * (0.55f / 0.10f) : 0.0f;

		R_GrassLightForPointCached(model, s, &nodlights, blade->pos, false, lightcacheptr, light);
		R_GrassApplyBladeColorVariation(blade->colorbits, blade->pos, basecolor, tipcolor, variedbasecolor, variedtipcolor);
		for (colorindex = 0; colorindex < 3; colorindex++)
		{
			litbasecolor[colorindex] = variedbasecolor[colorindex] * light[colorindex] * shade;
			littipcolor[colorindex] = variedtipcolor[colorindex] * light[colorindex] * shade;
		}

		seedcoord = (float)(seed & 0xffffU) * (1.0f / 256.0f);
		lodrand = R_GrassBitsToFloat(blade->lodbits);
		packedlean = R_GrassBladeRestLean(seed);
		segs = R_GrassBladeLevels(lodindex >= 2, &levels); // far LODs are too small to show the curve
		for (k = 0; k < segs; k++)
		{
			float t0, t1, b0, b1;
			vec3_t c0, c1;

			t0 = levels[k];
			t1 = levels[k + 1];
			b0 = R_GrassBladeColorBlend(t0);
			b1 = R_GrassBladeColorBlend(t1);
			for (colorindex = 0; colorindex < 3; colorindex++)
			{
				c0[colorindex] = litbasecolor[colorindex] + (littipcolor[colorindex] - litbasecolor[colorindex]) * b0;
				c1[colorindex] = litbasecolor[colorindex] + (littipcolor[colorindex] - litbasecolor[colorindex]) * b1;
			}
			R_GrassEmitShaderVertex(&vertices[vertex_count++], base, c0, -0.055f, t0 * 2.0f - 1.0f, seedcoord, curl, height, width, lodrand, packedlean);
			R_GrassEmitShaderVertex(&vertices[vertex_count++], base, c0, 0.055f, t0 * 2.0f - 1.0f, seedcoord, curl, height, width, lodrand, packedlean);
			if (k + 1 == segs)
			{
				R_GrassEmitShaderVertex(&vertices[vertex_count++], base, c1, 0.0f, 1.0f, seedcoord, curl, height, width, lodrand, packedlean);
				break;
			}
			R_GrassEmitShaderVertex(&vertices[vertex_count++], base, c1, -0.055f, t1 * 2.0f - 1.0f, seedcoord, curl, height, width, lodrand, packedlean);
			R_GrassEmitShaderVertex(&vertices[vertex_count++], base, c0, 0.055f, t0 * 2.0f - 1.0f, seedcoord, curl, height, width, lodrand, packedlean);
			R_GrassEmitShaderVertex(&vertices[vertex_count++], base, c1, 0.055f, t1 * 2.0f - 1.0f, seedcoord, curl, height, width, lodrand, packedlean);
			R_GrassEmitShaderVertex(&vertices[vertex_count++], base, c1, -0.055f, t1 * 2.0f - 1.0f, seedcoord, curl, height, width, lodrand, packedlean);
		}
	}

	if (vertex_count > 0)
	{
		GL_GenBuffersFunc(1, &cache->shader_vbo[lodindex]);
		if (!cache->shader_vbo[lodindex])
		{
			free(vertices);
			cache->shader_failed[lodindex] = true;
			return false;
		}
		GL_BindBuffer(GL_ARRAY_BUFFER, cache->shader_vbo[lodindex]);
		GL_BufferDataFunc(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(*vertices) * (size_t)vertex_count), vertices, GL_STATIC_DRAW);
		GL_BindBuffer(GL_ARRAY_BUFFER, 0);
	}

	free(vertices);
	cache->shader_vertex_count[lodindex] = vertex_count;
	cache->shader_built[lodindex] = true;
	cache->shader_failed[lodindex] = false;
	return true;
}

typedef struct
{
	qboolean	bound;
	qboolean	has_basis;
	vec3_t		normal;
	vec3_t		tangent;
	int			cellstep;
	int			dlight_count;
} grass_static_batch_state_t;

typedef struct
{
	msurface_t			*surf;
	grass_surface_cache_t *surfacecache;
	float				density_scale;
	vec3_t				basecolor;
	vec3_t				tipcolor;
} grass_deferred_surf_t;

static void R_GrassUploadShaderDlights (const msurface_t *s, const entity_t *ent, qboolean force_scan_dlights, int *last_count)
{
	grass_dlight_list_t list;
	float posradius[GRASS_SHADER_DLIGHTS * 4];
	float colormin[GRASS_SHADER_DLIGHTS * 4];
	int i, count;

	if (grassGeomDLightCountLoc < 0)
		return;

	R_GrassBuildDlightList(s, ent, &list, force_scan_dlights);
	count = list.count;
	if (count > GRASS_SHADER_DLIGHTS)
		count = GRASS_SHADER_DLIGHTS;

	if (count == 0 && last_count && *last_count == 0)
		return;
	if (last_count)
		*last_count = count;

	for (i = 0; i < count; i++)
	{
		const grass_dlight_t *l = &list.lights[i];
		posradius[i * 4 + 0] = l->origin[0];
		posradius[i * 4 + 1] = l->origin[1];
		posradius[i * 4 + 2] = l->origin[2];
		posradius[i * 4 + 3] = l->radius;
		colormin[i * 4 + 0] = l->color[0];
		colormin[i * 4 + 1] = l->color[1];
		colormin[i * 4 + 2] = l->color[2];
		colormin[i * 4 + 3] = l->minlight;
	}

	GL_Uniform1iFunc(grassGeomDLightCountLoc, count);
	if (count > 0)
	{
		if (grassGeomDLightPosRadiusLoc >= 0)
			GL_Uniform4fvFunc(grassGeomDLightPosRadiusLoc, count, posradius);
		if (grassGeomDLightColorMinLoc >= 0)
			GL_Uniform4fvFunc(grassGeomDLightColorMinLoc, count, colormin);
	}
}

static qboolean R_DrawGrassSurfaceShaderVBO (qmodel_t *model, const entity_t *ent, const msurface_t *s, grass_surface_cache_t *cache, int cellstep, float baseheight, const vec3_t basecolor, const vec3_t tipcolor, qboolean force_scan_dlights, grass_static_batch_state_t *st)
{
	int lodindex, drawcount;
	vec3_t normal, tangent, bitangent;

	if (!R_GrassEnsureSurfaceShaderVBO(model, s, cache, cellstep, baseheight, basecolor, tipcolor))
		return false;

	lodindex = R_GrassShaderLODIndexForStep(cellstep);
	drawcount = cache->shader_vertex_count[lodindex];
	if (drawcount <= 0)
		return true;

	R_GrassSurfaceNormal(s, normal);
	R_GrassBasisForSurface(s, normal, tangent, bitangent);
	if (!st->has_basis || normal[0] != st->normal[0] || normal[1] != st->normal[1] || normal[2] != st->normal[2])
	{
		if (grassGeomStaticNormalLoc >= 0)
			GL_Uniform3fFunc(grassGeomStaticNormalLoc, normal[0], normal[1], normal[2]);
		VectorCopy(normal, st->normal);
	}
	if (!st->has_basis || tangent[0] != st->tangent[0] || tangent[1] != st->tangent[1] || tangent[2] != st->tangent[2])
	{
		if (grassGeomStaticTangentLoc >= 0)
			GL_Uniform3fFunc(grassGeomStaticTangentLoc, tangent[0], tangent[1], tangent[2]);
		VectorCopy(tangent, st->tangent);
	}
	st->has_basis = true;
	if (st->cellstep != cellstep)
	{
		if (grassGeomStaticCellWeightLoc >= 0)
			GL_Uniform1fFunc(grassGeomStaticCellWeightLoc, (float)(cellstep * cellstep));
		st->cellstep = cellstep;
	}
	R_GrassUploadShaderDlights(s, ent, force_scan_dlights, &st->dlight_count);

	if (!st->bound)
	{
		GL_BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		GL_ClientActiveTextureFunc(GL_TEXTURE1);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		GL_ClientActiveTextureFunc(GL_TEXTURE0);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		st->bound = true;
	}
	GL_BindBuffer(GL_ARRAY_BUFFER, cache->shader_vbo[lodindex]);
	glVertexPointer(3, GL_FLOAT, sizeof(grass_shader_vertex_t), (const GLvoid *)offsetof(grass_shader_vertex_t, base));
	glColorPointer(4, GL_FLOAT, sizeof(grass_shader_vertex_t), (const GLvoid *)offsetof(grass_shader_vertex_t, color));

	glTexCoordPointer(4, GL_FLOAT, sizeof(grass_shader_vertex_t), (const GLvoid *)offsetof(grass_shader_vertex_t, bladecoord));
	GL_ClientActiveTextureFunc(GL_TEXTURE1);
	glTexCoordPointer(4, GL_FLOAT, sizeof(grass_shader_vertex_t), (const GLvoid *)offsetof(grass_shader_vertex_t, geom));
	GL_ClientActiveTextureFunc(GL_TEXTURE0);

	glDrawArrays(GL_TRIANGLES, 0, drawcount);
	return true;
}

static void R_GrassEndStaticBatch (grass_static_batch_state_t *st)
{
	if (!st->bound)
		return;
	GL_ClientActiveTextureFunc(GL_TEXTURE1);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	GL_ClientActiveTextureFunc(GL_TEXTURE0);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
	GL_BindBuffer(GL_ARRAY_BUFFER, 0);
	st->bound = false;
}

static void R_DrawGrassSurfaceBlades (qmodel_t *model, const entity_t *ent, const msurface_t *s, const grass_surface_cache_t *cache, float grassamount, float baseheight, float movement, float gustscale, const vec3_t vieworg, const grass_lod_params_t *lodparams, float surface_density_scale, const vec3_t basecolor, const vec3_t tipcolor, int mode, qboolean force_scan_dlights)
{
	int i, cellstep, colorindex;
	float cellweight;
	vec3_t normal, tangent, bitangent, shader_side, shader_bend;
	grass_dlight_list_t dlights;
	grass_light_cache_entry_t *lightcacheptr;
	const grass_wind_t *wind;

	if (!cache || cache->count <= 0 || grassamount <= 0.0f)
		return;
	wind = R_GrassWind(gustscale);
	R_GrassSurfaceNormal(s, normal);
	if (normal[2] < 0.35f)
		return;
	R_GrassBasisForSurface(s, normal, tangent, bitangent);
	R_GrassBuildDlightList(s, ent, &dlights, force_scan_dlights);
	lightcacheptr = R_GrassBeginLightCache();
	if (mode == GRASS_BLADE_MODE_SHADER)
	{
		shader_side[0] = shader_side[1] = shader_side[2] = 0.0f;
		shader_bend[0] = shader_bend[1] = shader_bend[2] = 0.0f;
	}

	cellstep = R_GrassCellStepForScale(surface_density_scale);
	cellweight = (float)(cellstep * cellstep);

	for (i = 0; i < cache->count; i++)
	{
		const grass_cached_blade_t *blade;
		unsigned int seed, bladebits;
		float lodscale, lodchance, grow, height, width, shade, widthrand, shaderand, anglerand, curlrand, curl, packedlean;
		vec3_t base, light, variedbasecolor, variedtipcolor, litbasecolor, littipcolor, leandir;
		qboolean cheaplight;

		blade = &cache->blades[i];
		seed = blade->seed;

		if (grassamount < 1.0f && R_GrassBitsToFloat(blade->amountbits) > grassamount)
			continue;
		if (!R_GrassCachedBladeSelectedForStep(blade, cellstep))
			continue;

		lodscale = R_GrassPointDensityScale(blade->pos, vieworg, lodparams);
		lodchance = lodscale * cellweight;
		if (lodchance <= 0.0f)
			continue;
		grow = R_GrassBladeGrow(lodchance, R_GrassBitsToFloat(blade->lodbits), blade->pos, vieworg, lodparams, mode == GRASS_BLADE_MODE_SHADER);
		if (grow <= 0.0f)
			continue;
		cheaplight = (lodscale < 0.5f);

		VectorMA(blade->pos, 0.8f, normal, base);

		bladebits = blade->bladebits;
		widthrand = (float)(bladebits & 0xffU) * (1.0f / 255.0f);
		shaderand = (float)((bladebits >> 8) & 0xffU) * (1.0f / 255.0f);
		anglerand = (float)((bladebits >> 16) & 0xffffU) * (1.0f / 65535.0f);
		height = baseheight * blade->heightscale;
		width = CLAMP(0.25f, height * (0.018f + widthrand * 0.020f), 0.80f) * grow;
		height *= grow;
		shade = 0.75f + shaderand * 0.45f;
		curlrand = (float)((blade->colorbits >> 24) & 0xffU) * (1.0f / 255.0f);
		curl = curlrand > 0.90f ? 0.45f + (curlrand - 0.90f) * (0.55f / 0.10f) : 0.0f;

		R_GrassLightForPointCached(model, s, &dlights, blade->pos, cheaplight, lightcacheptr, light);
		R_GrassApplyBladeColorVariation(blade->colorbits, blade->pos, basecolor, tipcolor, variedbasecolor, variedtipcolor);
		for (colorindex = 0; colorindex < 3; colorindex++)
		{
			litbasecolor[colorindex] = variedbasecolor[colorindex] * light[colorindex];
			littipcolor[colorindex] = variedtipcolor[colorindex] * light[colorindex];
		}

		packedlean = R_GrassBladeRestLean(seed);
		R_GrassBladeLeanDir(packedlean, tangent, bitangent, leandir);
		if (mode == GRASS_BLADE_MODE_SHADER)
		{
			R_GrassShaderSideForPoint(vieworg, base, normal, tangent, shader_side);
			R_DrawGrassBlade(base, normal, shader_side, leandir, packedlean, shader_bend, 0.0f, height, width * 1.05f, shade, (float)(seed & 0xffffU) * (1.0f / 256.0f), curl, litbasecolor, littipcolor, cheaplight);
		}
		else
		{
			float angle, ca, sa;
			vec3_t side, bend;
			float gust;

			angle = anglerand * M_PI * 2.0f;
			ca = cosf(angle);
			sa = sinf(angle);
			side[0] = tangent[0] * ca + bitangent[0] * sa;
			side[1] = tangent[1] * ca + bitangent[1] * sa;
			side[2] = tangent[2] * ca + bitangent[2] * sa;
			gust = R_GrassWindBend(wind, blade->pos, height, movement, seed, bend);

			R_DrawGrassBlade(base, normal, side, leandir, packedlean, bend, gust, height, width, shade, (float)(seed & 0xffffU) * (1.0f / 256.0f), curl, litbasecolor, littipcolor, cheaplight);
			if (!cheaplight)
			{
				vec3_t side2, leandir2;
				float packedlean2;

				side2[0] = -tangent[0] * sa + bitangent[0] * ca;
				side2[1] = -tangent[1] * sa + bitangent[1] * ca;
				side2[2] = -tangent[2] * sa + bitangent[2] * ca;
				packedlean2 = R_GrassBladeRestLean(seed + 113U);
				R_GrassBladeLeanDir(packedlean2, tangent, bitangent, leandir2);
				R_DrawGrassBlade(base, normal, side2, leandir2, packedlean2, bend, gust, height * 0.92f, width * 0.72f, shade * 0.9f, (float)((seed + 113U) & 0xffffU) * (1.0f / 256.0f), curl * 0.75f, litbasecolor, littipcolor, false);
			}
		}
	}
}

static void R_DrawGrassBlades (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	int i, mode, firstsurface, numsurfaces;
	float density, grassamount, baseheight, grassdist, grasslod, movement, gustscale, cellsize;
	const grass_settings_t *settings;
	grass_lod_params_t lodparams;
	grass_presence_cache_t *presencecache;
	grass_model_cache_t *modelcache;
	msurface_t *s;
	vec3_t grass_vieworg;
	qboolean use_static_shader, use_scenecache_visibility, force_scan_dlights;
	grass_static_batch_state_t static_batch_state;
	grass_deferred_surf_t deferred_surfs[256];
	int num_deferred = 0;

	memset(&static_batch_state, 0, sizeof(static_batch_state));
	static_batch_state.cellstep = -1;
	static_batch_state.dlight_count = -1;

	if (!R_GrassBladesActive() || r_drawflat_cheatsafe || r_lightmap_cheatsafe)
		return;
	if (r_teleport_view && r_telestyle_detail.value < 2)
		return; /* r_telestyle_detail: no 3D grass blades in teleporter views */
	if (!model || !R_GrassEntityAllowsGrass(ent))
		return;
	presencecache = R_GrassGetPresenceCache(model, true);
	if (!R_GrassPresenceCacheHasBladeSurfaces(presencecache))
		return;

	settings = R_GrassSettings();
	mode = R_GrassBladeMode();
	density = CLAMP(0.0f, settings->density, GRASS_DENSITY_MAX);
	grassamount = CLAMP(0.0f, settings->amount, 1.0f);
	baseheight = CLAMP(1.0f, settings->height, 96.0f);
	grassdist = CLAMP(0.0f, settings->dist, GRASS_DIST_MAX);
	grasslod = CLAMP(0.0f, settings->lod, 2.0f);
	movement = CLAMP(0.0f, settings->movement, 2.0f);
	gustscale = CLAMP(0.0f, settings->gustscale, GRASS_GUSTSCALE_MAX);
	cellsize = sqrtf(512.0f / q_max(0.01f, density));
	use_scenecache_visibility = (chain == chain_world && r_grass_scenecache_visframe == r_visframecount);
	force_scan_dlights = use_scenecache_visibility && !gl_flashblend.value;
	R_GrassPointToEntitySpace(ent, r_refdef.vieworg, grass_vieworg);
	R_GrassLODParams(grassdist, grasslod, &lodparams);
	use_static_shader = (mode == GRASS_BLADE_MODE_SHADER && grassamount >= 0.999f &&
		grassGeomStaticModeLoc >= 0 && grassGeomEyePosLoc >= 0 &&
		grassGeomStaticNormalLoc >= 0 && grassGeomStaticTangentLoc >= 0 &&
		grassGeomStaticLodLoc >= 0 && grassGeomStaticCellWeightLoc >= 0 &&
		R_GrassUseStaticShaderVBO());
	if (!use_static_shader && !R_GrassEnsureVertexBatch())
		return;
	modelcache = R_GrassGetModelCache(model, density, cellsize);
	if (!modelcache)
		return;

	GL_DisableMultitexture();
	if (GL_SelectTextureFunc)
		GL_SelectTexture(GL_TEXTURE0);
	if (mode == GRASS_BLADE_MODE_SHADER)
	{
		GL_UseProgramFunc(r_grass_program);
		GL_Uniform1fFunc(grassGeomTimeLoc, R_GrassAnimTime());
		GL_Uniform1fFunc(grassGeomMovementLoc, movement);
		if (grassGeomWindLoc >= 0)
		{
			const grass_wind_t *wind = R_GrassWind(gustscale);

			GL_Uniform4fFunc(grassGeomWindLoc, wind->dir[0], wind->dir[1], wind->strength, wind->gustfreq);
			GL_Uniform4fFunc(grassGeomWindScrollLoc, wind->scroll[0], wind->scroll[1], wind->scroll[2], wind->scroll[3]);
		}
		GL_Uniform1fFunc(grassGeomBaseHeightLoc, baseheight);
		GL_Uniform1fFunc(grassGeomFadeDistLoc, grassdist);
		GL_Uniform1iFunc(grassGeomFogModeLoc, Fog_GetMode());
		if (grassGeomEyePosLoc >= 0)
			GL_Uniform3fFunc(grassGeomEyePosLoc, grass_vieworg[0], grass_vieworg[1], grass_vieworg[2]);
		if (grassGeomStaticModeLoc >= 0)
			GL_Uniform1iFunc(grassGeomStaticModeLoc, use_static_shader ? 1 : 0);
		if (grassGeomStaticLodLoc >= 0)
			GL_Uniform1fFunc(grassGeomStaticLodLoc, grasslod);
	}
	else if (GL_UseProgramFunc)
		GL_UseProgramFunc(0);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);
	glDepthMask(GL_TRUE);
	glEnable(GL_ALPHA_TEST);
	glAlphaFunc(GL_GREATER, 0.12f);
	glDisable(GL_CULL_FACE);
	glShadeModel(GL_SMOOTH);

	if (!use_static_shader)
		R_GrassBeginVertexBatch();
	firstsurface = model->firstmodelsurface;
	numsurfaces = presencecache->blade_surfaces ? presencecache->num_blade_surfaces : model->nummodelsurfaces;
	for (i = 0; i < numsurfaces; i++)
	{
		texture_t *t, *animt;
		float surface_density_scale;
		int surface_cellstep;
		vec3_t basecolor, tipcolor;
		grass_surface_cache_t *surfacecache;
		vec3_t surfacenormal;

		s = model->surfaces + firstsurface +
			(presencecache->blade_surfaces ? presencecache->blade_surfaces[i] : i);
		if (!R_GrassSurfaceVisibleCached(presencecache, model, s, chain, use_scenecache_visibility))
			continue;
		if (!presencecache->blade_surfaces && !R_GrassSurfaceCanHaveBladesCached(presencecache, model, s))
			continue;
		if (!s->texinfo || !s->polys || (s->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE | SURF_DRAWFENCE)))
			continue;

		t = s->texinfo->texture;
		if (!R_TextureHasGrass(t))
			continue;

		surface_density_scale = R_GrassSurfaceDensityScale(s, grass_vieworg, &lodparams);
		if (surface_density_scale <= 0.001f)
			continue;
		R_GrassSurfaceNormal(s, surfacenormal);
		if (surfacenormal[2] < 0.35f)
			continue;
		if (R_GrassSurfaceVolumeCulled(s, ent, surfacenormal, baseheight * 1.35f + 2.0f, movement))
			continue;

		animt = R_TextureAnimation(t, ent ? ent->frame : 0);
		R_TextureGrassBladeColors(animt, basecolor, tipcolor);
		surfacecache = R_GrassGetSurfaceCache(modelcache, s);
		if (use_static_shader)
		{
			surface_cellstep = R_GrassCellStepForScale(surface_density_scale);
			if (!R_GrassSurfaceHasAnimatedLightstyles(s) &&
				R_DrawGrassSurfaceShaderVBO(model, ent, s, surfacecache, surface_cellstep, baseheight, basecolor, tipcolor, force_scan_dlights, &static_batch_state))
				continue;

			// Defer animated-lightstyle / non-static grass surfaces so all static
			// VBOs draw without toggling pipeline state, then batch all dynamic
			// surfaces in one vertex batch (grass blades are opaque alpha-tested).
			if (num_deferred < (int)countof(deferred_surfs))
			{
				grass_deferred_surf_t *ds = &deferred_surfs[num_deferred++];
				ds->surf = s;
				ds->surfacecache = surfacecache;
				ds->density_scale = surface_density_scale;
				VectorCopy(basecolor, ds->basecolor);
				VectorCopy(tipcolor, ds->tipcolor);
			}
			else
			{
				int d;
				R_GrassEndStaticBatch(&static_batch_state);
				if (grassGeomStaticModeLoc >= 0)
					GL_Uniform1iFunc(grassGeomStaticModeLoc, 0);
				if (R_GrassEnsureVertexBatch())
				{
					R_GrassBeginVertexBatch();
					for (d = 0; d < num_deferred; d++)
						R_DrawGrassSurfaceBlades(model, ent, deferred_surfs[d].surf, deferred_surfs[d].surfacecache, grassamount, baseheight, movement, gustscale, grass_vieworg, &lodparams, deferred_surfs[d].density_scale, deferred_surfs[d].basecolor, deferred_surfs[d].tipcolor, mode, force_scan_dlights);
					R_DrawGrassSurfaceBlades(model, ent, s, surfacecache, grassamount, baseheight, movement, gustscale, grass_vieworg, &lodparams, surface_density_scale, basecolor, tipcolor, mode, force_scan_dlights);
					R_GrassEndVertexBatch();
				}
				num_deferred = 0;
				if (grassGeomStaticModeLoc >= 0)
					GL_Uniform1iFunc(grassGeomStaticModeLoc, 1);
			}
		}
		else
			R_DrawGrassSurfaceBlades(model, ent, s, surfacecache, grassamount, baseheight, movement, gustscale, grass_vieworg, &lodparams, surface_density_scale, basecolor, tipcolor, mode, force_scan_dlights);
	}
	if (use_static_shader)
	{
		R_GrassEndStaticBatch(&static_batch_state);
		if (num_deferred > 0)
		{
			int d;
			if (grassGeomStaticModeLoc >= 0)
				GL_Uniform1iFunc(grassGeomStaticModeLoc, 0);
			if (R_GrassEnsureVertexBatch())
			{
				R_GrassBeginVertexBatch();
				for (d = 0; d < num_deferred; d++)
					R_DrawGrassSurfaceBlades(model, ent, deferred_surfs[d].surf, deferred_surfs[d].surfacecache, grassamount, baseheight, movement, gustscale, grass_vieworg, &lodparams, deferred_surfs[d].density_scale, deferred_surfs[d].basecolor, deferred_surfs[d].tipcolor, mode, force_scan_dlights);
				R_GrassEndVertexBatch();
			}
		}
	}
	else
		R_GrassEndVertexBatch();

	glShadeModel(GL_FLAT);
	if (gl_cull.value)
		glEnable(GL_CULL_FACE);
	else
		glDisable(GL_CULL_FACE);
	glDepthMask(GL_TRUE);
	glDisable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);
	glAlphaFunc(GL_GREATER, 0.666f);
	glEnable(GL_TEXTURE_2D);
	glColor4f(1, 1, 1, 1);
	if (mode == GRASS_BLADE_MODE_SHADER)
		GL_UseProgramFunc(0);
}

/*
=============
GLGrass_CreateShaders
=============
*/
static void GLGrass_EnsureShaders (void)
{
	if (r_grass_program || r_grass_shader_attempted || !gl_glsl_able)
		return;
	r_grass_shader_attempted = true;

	const GLchar *vertSource =
		"#version 110\n"
		"\n"
		"uniform float GrassTime;\n"
		"uniform float GrassMovement;\n"
		"uniform vec4 GrassWind;\n" // prevailing dir xy, strength, gust frequency
		"uniform vec4 GrassWindScroll;\n" // gust drift for two noise octaves
		"uniform float GrassBaseHeight;\n"
		"uniform float GrassFadeDist;\n"
		"uniform vec3 GrassEyePos;\n"
		"uniform int GrassStaticMode;\n"
		"uniform vec3 GrassStaticNormal;\n"
		"uniform vec3 GrassStaticTangent;\n"
		"uniform float GrassStaticLod;\n"
		"uniform float GrassStaticCellWeight;\n"
		"#define GRASS_SHADER_DLIGHTS 4\n"
		"uniform int GrassDLightCount;\n"
		"uniform vec4 GrassDLightPosRadius[GRASS_SHADER_DLIGHTS];\n"
		"uniform vec4 GrassDLightColorMin[GRASS_SHADER_DLIGHTS];\n"
		"\n"
		"varying vec4 BladeCoord;\n"
		"varying vec4 BladeColor;\n"
		"varying vec3 BladeDynLight;\n"
		"varying float BladeSheen;\n"
		"varying float FogFragCoord;\n"
		"\n"
		"vec3 GrassSafeNormalize(vec3 v, vec3 fallback)\n"
		"{\n"
		"	float len2 = dot(v, v);\n"
		"	if (len2 > 0.000001)\n"
		"		return v * inversesqrt(len2);\n"
		"	return fallback;\n"
		"}\n"
		"\n"
		"float GrassWindHash(vec2 p, float salt)\n"
		"{\n"
		"	vec3 p3 = fract(vec3(mod(p, 256.0).xyx + salt) * 0.1031);\n" // tiles with the wrapped gust scroll
		"	p3 += dot(p3, p3.yzx + 33.33);\n"
		"	return fract((p3.x + p3.y) * p3.z);\n"
		"}\n"
		"\n"
		"float GrassWindNoise(vec2 p, float salt)\n"
		"{\n"
		"	vec2 i = floor(p);\n"
		"	vec2 f = fract(p);\n"
		"	f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);\n"
		"	float a = GrassWindHash(i, salt);\n"
		"	float b = GrassWindHash(i + vec2(1.0, 0.0), salt);\n"
		"	float c = GrassWindHash(i + vec2(0.0, 1.0), salt);\n"
		"	float d = GrassWindHash(i + vec2(1.0, 1.0), salt);\n"
		"	return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n"
		"}\n"
		"\n"
		"float GrassStaticDensityScale(vec3 base)\n"
		"{\n"
		"	if (GrassFadeDist <= 0.0)\n"
		"		return 1.0;\n"
		"	vec3 delta = base - GrassEyePos;\n"
		"	float d2 = dot(delta, delta);\n"
		"	float dist2 = GrassFadeDist * GrassFadeDist;\n"
		"	if (d2 >= dist2)\n"
		"		return 0.0;\n"
		"	if (GrassStaticLod <= 0.0)\n"
		"		return 1.0;\n"
		"	float nearclip = GrassFadeDist * 0.25;\n"
		"	float nearclip2 = nearclip * nearclip;\n"
		"	if (d2 <= nearclip2)\n"
		"		return 1.0;\n"
		"	float fade = (GrassFadeDist - sqrt(d2)) / (GrassFadeDist - nearclip);\n"
		"	fade = clamp(fade, 0.0, 1.0);\n"
		"	fade = fade * fade * (3.0 - 2.0 * fade);\n"
		"	fade *= fade;\n"
		"	if (GrassStaticLod > 1.0)\n"
		"		fade = pow(fade, GrassStaticLod);\n"
		"	return fade;\n"
		"}\n"
		"\n"
		"void main()\n"
		"{\n"
		"	vec4 bladeCoord = gl_MultiTexCoord0;\n"
		"	float tip = clamp((bladeCoord.y + 1.0) * 0.5, 0.0, 1.0);\n"
		"	float bend = tip * (0.2 + 0.8 * tip);\n"
		"	float seed = bladeCoord.z;\n"
		"	float curl = clamp(bladeCoord.w, 0.0, 1.0);\n"
		"	vec3 dynLight = vec3(0.0);\n"
		"	vec4 vertex = gl_Vertex;\n"
		"	vec3 up = vec3(0.0, 0.0, 1.0);\n"
		"	float bladeHeight = GrassBaseHeight;\n"
		"	if (GrassStaticMode != 0)\n"
		"	{\n"
		"		vec4 geom = gl_MultiTexCoord1;\n"
		// blades grow out of / sink into the turf across the thinning and
		// distance cutoffs instead of popping (R_GrassBladeGrow on the CPU)
		"		float lodchance = GrassStaticDensityScale(vertex.xyz) * GrassStaticCellWeight;\n"
		"		float grow = 1.0;\n"
		"		if (lodchance <= 0.0)\n"
		"			grow = 0.0;\n"
		"		else if (lodchance < 1.0)\n"
		"			grow = clamp((lodchance - geom.z) / (0.35 * lodchance), 0.0, 1.0);\n"
		"		if (GrassFadeDist > 0.0)\n"
		"			grow *= 1.0 - smoothstep(GrassFadeDist * 0.55, GrassFadeDist * 0.85, distance(vertex.xyz, GrassEyePos));\n"
		// Every vertex of a blade shares its base and LOD threshold.
		"		if (grow <= 0.0)\n"
		"		{\n"
		"			gl_Position = vec4(2.0, 0.0, 0.0, 1.0);\n"
		"			return;\n"
		"		}\n"
		"		geom.xy *= grow;\n"
		"		vec3 normal = GrassSafeNormalize(GrassStaticNormal, vec3(0.0, 0.0, 1.0));\n"
		"		up = normal;\n"
		"		bladeHeight = geom.x;\n"
		"		vec3 tangent = GrassSafeNormalize(GrassStaticTangent, vec3(1.0, 0.0, 0.0));\n"
		"		vec3 viewdir = GrassEyePos - vertex.xyz;\n"
		"		viewdir -= normal * dot(viewdir, normal);\n"
		"		viewdir = GrassSafeNormalize(viewdir, tangent);\n"
		"		vec3 side = GrassSafeNormalize(cross(normal, viewdir), tangent);\n"
		"		float sideSign = 0.0;\n"
		"		if (bladeCoord.x < -0.0001)\n"
		"			sideSign = 1.0;\n"
		"		else if (bladeCoord.x > 0.0001)\n"
		"			sideSign = -1.0;\n"
		// same curved leaf as R_DrawGrassBlade: arch toward the rest lean, leaf-shaped taper
		"		vec3 bitangent = cross(normal, tangent);\n"
		"		float leanAngle = floor(geom.w) * (6.28318 / 255.0);\n"
		"		float lean = fract(geom.w);\n"
		"		vec3 leanDir = tangent * cos(leanAngle) + bitangent * sin(leanAngle);\n"
		"		float lt = lean * tip;\n"
		"		float profile = (1.0 - tip * tip) * (0.85 + 0.5 * tip);\n"
		"		vertex.xyz += (side * (geom.y * sideSign * profile) + normal * (geom.x * tip * sqrt(1.0 - lt * lt)) + leanDir * (geom.x * lean * tip * tip));\n"
		"		vertex.xyz += (side * (geom.x * curl * 0.16 * tip * tip) - normal * (geom.x * curl * 0.08 * tip * tip));\n"
		"		for (int li = 0; li < GRASS_SHADER_DLIGHTS; li++)\n"
		"		{\n"
		"			if (li >= GrassDLightCount)\n"
		"				break;\n"
		"			float add = GrassDLightPosRadius[li].w - distance(gl_Vertex.xyz, GrassDLightPosRadius[li].xyz);\n"
		"			if (add > GrassDLightColorMin[li].w)\n"
		"				dynLight += (add * (1.0 / 128.0)) * GrassDLightColorMin[li].xyz;\n"
		"		}\n"
		"	}\n"
		"	float sheen = 0.0;\n"
		"	if (GrassMovement > 0.0 && bend > 0.0)\n"
		"	{\n"
		// mirrors R_GrassWindBend: local veer around the prevailing wind,
		// gust bands drifting downwind, flutter that grows inside a gust
		"		vec2 p = gl_Vertex.xy;\n"
		"		float veer = (GrassWindNoise(p * 0.0011 + vec2(GrassTime * 0.004, GrassTime * -0.003), 17.0) - 0.5) * 0.8;\n"
		"		float cv = cos(veer);\n"
		"		float sv = sin(veer);\n"
		"		vec2 dir = vec2(GrassWind.x * cv - GrassWind.y * sv, GrassWind.x * sv + GrassWind.y * cv);\n"
		"		float gust = 0.7 * GrassWindNoise(p * GrassWind.w - GrassWindScroll.xy, 53.0);\n"
		"		gust += 0.3 * GrassWindNoise(p * (GrassWind.w * 2.3) - GrassWindScroll.zw, 97.0);\n"
		"		gust = smoothstep(0.36, 0.82, gust) * GrassWind.z;\n"
		"		float rnd = fract(sin(seed * 12.9898 + 4.1) * 43758.5453);\n"
		"		float stiffness = 0.75 + 0.5 * fract(rnd * 7.31 + 0.27);\n"
		"		float rate = 4.5 + 3.0 * rnd;\n"
		"		float lean = (0.035 + 0.14 * gust) * stiffness;\n"
		"		float flutter = (0.006 + 0.035 * gust) * sin(mod(GrassTime * rate, 6.28318) + rnd * 6.28318);\n"
		"		float flutterSide = (0.008 + 0.025 * gust) * sin(mod(GrassTime * rate * 1.37, 6.28318) + rnd * 12.56637);\n"
		"		vec2 sway = (dir * (lean + flutter) + vec2(-dir.y, dir.x) * flutterSide) * (bladeHeight * GrassMovement * bend);\n"
		"		vertex.xy += sway;\n"
		"		sheen = gust * bend;\n"
		// swing on an arc so the blade keeps its length instead of stretching
		"		float h = bladeHeight * bend;\n"
		"		vertex.xyz -= up * (h - sqrt(max(h * h - dot(sway, sway), h * h * 0.25)));\n"
		"	}\n"
		"	BladeCoord = bladeCoord;\n"
		"	BladeColor = gl_Color;\n"
		"	BladeDynLight = dynLight;\n"
		"	BladeSheen = sheen;\n"
		"	gl_Position = gl_ModelViewProjectionMatrix * vertex;\n"
		"	FogFragCoord = gl_Position.w;\n"
		"}\n";
	const GLchar *fragSource =
		"#version 110\n"
		"\n"
		"uniform float GrassTime;\n"
		"uniform float GrassMovement;\n"
		"uniform float GrassFadeDist;\n"
		"uniform int FogMode;\n"
		"\n"
		"varying vec4 BladeCoord;\n"
		"varying vec4 BladeColor;\n"
		"varying vec3 BladeDynLight;\n"
		"varying float BladeSheen;\n"
		"varying float FogFragCoord;\n"
		"\n"
		"float FogFactor(float dist)\n"
		"{\n"
		"	if (FogMode == 1)\n"
		"		return (gl_Fog.end - dist) / (gl_Fog.end - gl_Fog.start);\n"
		"	if (FogMode == 2)\n"
		"		return exp(-gl_Fog.density * dist);\n"
		"	return exp(-gl_Fog.density * gl_Fog.density * dist * dist);\n"
		"}\n"
		"\n"
		"float GrassHash1(float n)\n"
		"{\n"
		"	return fract(sin(n) * 43758.5453);\n"
		"}\n"
		"\n"
		"float FogDitherHash(vec2 p)\n"
		"{\n"
		"	return fract(52.9829189 * fract(p.x * 0.06711056 + p.y * 0.00583715));\n"
		"}\n"
		"\n"
		"float FogDither()\n"
		"{\n"
		"	vec2 p = floor(gl_FragCoord.xy);\n"
		"	return (FogDitherHash(p) + FogDitherHash(p + vec2(17.0, 29.0)) - 1.0) * (1.0 / 255.0);\n"
		"}\n"
		"\n"
		"vec4 GrassBlade(vec2 p, float x, float curl)\n"
		"{\n"
		"	float hdist = GrassHash1(x * 1.71);\n"
		"	float s = mix(0.85, 1.75, hdist);\n"
		"	float tip = clamp((p.y + 1.0) * 0.5, 0.0, 1.0);\n"
		"	float curltip = curl * smoothstep(0.58, 1.0, tip);\n"
		"	float sway = (GrassHash1(x * 0.097 + 19.0) - 0.5) * 0.024;\n"
		"	p.x += tip * (0.2 + 0.8 * tip) * sway;\n"
		"	p.x -= curltip * (0.022 + 0.052 * tip);\n"
		"	p.y -= curltip * curltip * 0.055;\n"
		"	p.x *= s;\n"
		"	p.y = (1.0 + p.y) * s - 1.0;\n"
		"	return vec4(mix(vec3(0.05, 0.1, 0.0) * 0.8, vec3(0.0, 0.3, 0.0), (p.y + 1.0) * 0.5 + abs(p.x)), 1.0);\n"
		"}\n"
		"\n"
		"float GrassDither()\n"
		"{\n"
		"	return (fract(gl_FragCoord.x * 0.482635532 + gl_FragCoord.y * 0.1353412) - 0.5) * 0.006;\n"
		"}\n"
		"\n"
		"vec3 GrassBladeTexture(vec2 p, float x, float curl)\n"
		"{\n"
		"	float v = clamp((p.y + 1.0) * 0.5, 0.0, 1.0);\n"
		"	float u = clamp(p.x * 9.0 + 0.5, 0.0, 1.0);\n"
		"	float fiber = GrassHash1(x * 0.041 + floor(u * 32.0) * 3.11 + floor(v * 10.0) * 11.7);\n"
		"	float center = 1.0 - smoothstep(0.0, 0.035, abs(p.x));\n"
		"	float edge = smoothstep(0.035, 0.060, abs(p.x));\n"
		"	float top = smoothstep(0.38, 1.0, v);\n"
		"	float curltip = curl * smoothstep(0.68, 1.0, v);\n"
		"	float fibers = (fiber - 0.5) * 0.16;\n"
		"	float value = mix(0.72, 1.04, v) + fibers + center * (0.055 + top * 0.035) - edge * 0.12;\n"
		"	vec3 detail = vec3(value);\n"
		"	detail += vec3(0.060, 0.085, -0.025) * top * (0.45 + 0.55 * fiber);\n"
		"	detail += vec3(0.025, 0.035, -0.015) * center * (0.35 + 0.65 * v);\n"
		"	detail *= 1.0 - curltip * 0.10;\n"
		"	detail += vec3(0.045, 0.060, -0.025) * curltip * (1.0 - edge);\n"
		"	return clamp(detail, vec3(0.56, 0.56, 0.50), vec3(1.28, 1.34, 1.14));\n"
		"}\n"
		"\n"
		"void main()\n"
		"{\n"
		"	float curl = clamp(BladeCoord.w, 0.0, 1.0);\n"
		"	vec4 blade = GrassBlade(BladeCoord.xy, BladeCoord.z, curl);\n"
		"	vec3 bladeTexture = GrassBladeTexture(BladeCoord.xy, BladeCoord.z, curl);\n"
		"	vec3 colour = BladeColor.rgb * bladeTexture * (0.84 + blade.g * 0.45);\n"
		"\n"
		"	float side = clamp(abs(BladeCoord.x) * 18.0, 0.0, 1.0);\n"
		"	float tipBlend = clamp((BladeCoord.y + 1.0) * 0.5, 0.0, 1.0);\n"
		"	float root = 1.0 - tipBlend;\n"
		"	float ao = 1.0 - root * root * root * 0.5;\n" // occlusion only down in the turf
		"	float sideShade = 0.94 - side * 0.10 + tipBlend * 0.05;\n"
		"	float translucency = 1.0 + 0.14 * tipBlend * tipBlend * (1.0 - side);\n" // thin upper leaf passes light
		"	colour *= sideShade * ao * translucency;\n"
		"	colour *= 1.0 + BladeDynLight;\n"
		"	colour *= 1.0 + vec3(0.24, 0.22, 0.12) * BladeSheen;\n" // bent blades catch the light, so gusts show as rolling bright bands
		"\n"
		"	colour += vec3(GrassDither());\n"
		"	float fog = FogFactor(FogFragCoord);\n"
		"	fog = clamp(fog, 0.0, 1.0);\n"
		"	colour = mix(gl_Fog.color.rgb, colour, fog);\n"
		"	colour = clamp(colour + vec3(FogDither()), 0.0, 1.0);\n"
		"	gl_FragColor = vec4(colour, 1.0);\n"
		"}\n";

	if (!gl_glsl_able)
		return;

	r_grass_program = GL_CreateProgram (vertSource, fragSource, 0, NULL);
	if (r_grass_program != 0)
	{
		grassGeomTimeLoc = GL_GetUniformLocation (&r_grass_program, "GrassTime");
		grassGeomMovementLoc = GL_GetUniformLocation (&r_grass_program, "GrassMovement");
		grassGeomWindLoc = GL_GetUniformLocation (&r_grass_program, "GrassWind");
		grassGeomWindScrollLoc = GL_GetUniformLocation (&r_grass_program, "GrassWindScroll");
		grassGeomBaseHeightLoc = GL_GetUniformLocation (&r_grass_program, "GrassBaseHeight");
		grassGeomFadeDistLoc = GL_GetUniformLocation (&r_grass_program, "GrassFadeDist");
		grassGeomFogModeLoc = GL_GetUniformLocation (&r_grass_program, "FogMode");
		grassGeomEyePosLoc = GL_GetUniformLocation (&r_grass_program, "GrassEyePos");
		grassGeomStaticModeLoc = GL_GetUniformLocation (&r_grass_program, "GrassStaticMode");
		grassGeomStaticNormalLoc = GL_GetUniformLocation (&r_grass_program, "GrassStaticNormal");
		grassGeomStaticTangentLoc = GL_GetUniformLocation (&r_grass_program, "GrassStaticTangent");
		grassGeomStaticLodLoc = GL_GetUniformLocation (&r_grass_program, "GrassStaticLod");
		grassGeomStaticCellWeightLoc = GL_GetUniformLocation (&r_grass_program, "GrassStaticCellWeight");
		grassGeomDLightCountLoc = GL_GetUniformLocation (&r_grass_program, "GrassDLightCount");
		grassGeomDLightPosRadiusLoc = GL_GetUniformLocation (&r_grass_program, "GrassDLightPosRadius");
		grassGeomDLightColorMinLoc = GL_GetUniformLocation (&r_grass_program, "GrassDLightColorMin");
	}
}

/* Interpolate signed distances to the four outer luxel centres. These are
 * affine in LMCoords, so only the nearest-edge test needs to run per pixel. */
#define LIGHTMAP_VERTEX_GLSL \
		"	tc_lm = LMCoords;\n" \
		"	vec2 lm = LMCoords / LightmapTexelSize - 0.5;\n" \
		"	tc_lmedge = vec4(lm - LMBounds.xy, LMBounds.zw - lm);\n"

/* Between adjacent luxel centres the lightmap is linear along each axis.
 * If the full +/- radius fits in that interval, the two samples on that
 * axis average to the midpoint, even after the surface-edge fade. Collapse
 * that axis and fetch the other diagonal only when both axes need it.
 * Lightmaps use GL_LINEAR without mipmaps, so the conditional lookups
 * don't need implicit derivatives for level selection. */
#define LIGHTMAP_EXTRA4_GLSL \
		"vec4 SampleLightmapExtra4()\n" \
		"{\n" \
		"	const float radius = 0.28;\n" \
		"	const float cutoff = 0.5 - radius;\n" \
		"	vec2 phase = abs(fract(tc_lmedge.xy) - 0.5);\n" \
		"	vec2 edge = min(tc_lmedge.xy, tc_lmedge.zw);\n" \
		"	vec2 scale = LightmapTexelSize * smoothstep(0.0, 0.375, min(edge.x, edge.y));\n" \
		"	scale *= step(vec2(cutoff), phase);\n" \
		"	vec2 lo = tc_lm - min(tc_lmedge.xy, vec2(radius)) * scale;\n" \
		"	vec2 hi = tc_lm + min(tc_lmedge.zw, vec2(radius)) * scale;\n" \
		"	vec4 color = texture2D(LMTex, lo) + texture2D(LMTex, hi);\n" \
		"	if (min(phase.x, phase.y) < cutoff)\n" \
		"		return color * 0.5;\n" \
		"	color += texture2D(LMTex, vec2(hi.x, lo.y));\n" \
		"	color += texture2D(LMTex, vec2(lo.x, hi.y));\n" \
		"	return color * 0.25;\n" \
		"}\n"

/*
=============
GLWorld_CreateShaders
=============
*/
static void GLWater_SubmitMode (size_t i)
{
	const char *modedefines[countof(r_water)] = {
		"",
		"#define LIT\n"
	};
	const glsl_attrib_binding_t bindings[] = {
		{ "Vert", vertAttrIndex },
		{ "TexCoords", texCoordsAttrIndex },
		{ "LMCoords", LMCoordsAttrIndex },
		{ "LMBounds", LMBoundsAttrIndex }
	};

	// Driver bug workarounds:
	// - "Intel(R) UHD Graphics 600" version "4.6.0 - Build 26.20.100.7263"
	//    crashing on glUseProgram with `vec3 Vert` and
	//    `gl_ModelViewProjectionMatrix * vec4(Vert, 1.0);`. Work around with
	//    making Vert a vec4. (https://sourceforge.net/p/quakespasm/bugs/39/)
	const GLchar *vertSource = \
		"#version 110\n"
		"%s"
		"\n"
		"attribute vec4 Vert;\n"
		"attribute vec2 TexCoords;\n"
"#ifdef LIT\n"
		"attribute vec2 LMCoords;\n"
		"attribute vec4 LMBounds;\n"
		"uniform vec2 LightmapTexelSize;\n"
		"varying vec2 tc_lm;\n"
		"varying vec4 tc_lmedge;\n"
"#endif\n"
		"\n"
		"varying float FogFragCoord;\n"
		"varying vec2 tc_tex;\n"
		"\n"
		"void main()\n"
		"{\n"
		"	tc_tex = TexCoords;\n"
"#ifdef LIT\n"
		LIGHTMAP_VERTEX_GLSL
"#endif\n"
		"	gl_Position = gl_ModelViewProjectionMatrix * Vert;\n"
		"	FogFragCoord = gl_Position.w;\n"
		"}\n";

	const GLchar *fragSource = \
		"#version 110\n"
		"%s"
		"\n"
		"uniform sampler2D Tex;\n"
"#ifdef LIT\n"
		"uniform sampler2D LMTex;\n"
		"uniform float LightScale;\n"
		"uniform bool UseLightmapExtra4;\n"
		"uniform bool UseLightmapBanding;\n"
		"uniform vec2 LightmapTexelSize;\n"
		"varying vec2 tc_lm;\n"
		"varying vec4 tc_lmedge;\n"
"#endif\n"
		"uniform float Alpha;\n"
		"uniform float WarpTime;\n"
		"#ifdef LIT\n"
		LIGHTMAP_EXTRA4_GLSL
		"#endif\n"
		"uniform int FogMode;\n"
		"\n"
		"varying float FogFragCoord;\n"
		"varying vec2 tc_tex;\n"
		"\n"
		"float FogFactor(float dist)\n"
		"{\n"
		"	if (FogMode == 1)\n"
		"		return (gl_Fog.end - dist) / (gl_Fog.end - gl_Fog.start);\n"
		"	if (FogMode == 2)\n"
		"		return exp(-gl_Fog.density * dist);\n"
		"	return exp(-gl_Fog.density * gl_Fog.density * dist * dist);\n"
		"}\n"
		"\n"
		"float FogDitherHash(vec2 p)\n"
		"{\n"
		"	return fract(52.9829189 * fract(p.x * 0.06711056 + p.y * 0.00583715));\n"
		"}\n"
		"\n"
		"float FogDither()\n"
		"{\n"
		"	vec2 p = floor(gl_FragCoord.xy);\n"
		"	return (FogDitherHash(p) + FogDitherHash(p + vec2(17.0, 29.0)) - 1.0) * (1.0 / 255.0);\n"
		"}\n"
		"\n"
		"void main()\n"
		"{\n"
		"	vec2 ntc = tc_tex;\n"
		//CYCLE 128
		//AMP 8*0x10000
		//SPEED 20
		//	sintable[i] = AMP + sin(i*3.14159*2/CYCLE)*AMP;
		//
		//  r_turb_turb = sintable + ((int)(cl.time*SPEED)&(CYCLE-1));
		//
		//	sturb = ((r_turb_s + r_turb_turb[(r_turb_t>>16)&(CYCLE-1)])>>16)&63;
        //	tturb = ((r_turb_t + r_turb_turb[(r_turb_s>>16)&(CYCLE-1)])>>16)&63;
        //The following 4 lines SHOULD match the software renderer, except normalised coords rather than snapped texels
        "#define M_PI 3.14159\n"
		"#define TIMEBIAS (((WarpTime*20.0)*M_PI*2.0)/128.0)\n"
		"	ntc += 0.125 + sin(tc_tex.ts*M_PI + TIMEBIAS)*0.125;\n"
"#ifdef LIT\n"
		"	vec4 result;\n"
		"	vec4 lightmapColor;\n"
		"	if (UseLightmapBanding)\n"
		"	{\n"
		"		// software surface cache: one light value per texture texel (16 per luxel)\n"
		"		vec2 lmsize = 16.0 / LightmapTexelSize;\n"
		"		result = texture2D(Tex, ntc.st, -1.0);\n"
		"		lightmapColor = texture2D(LMTex, (floor(tc_lm * lmsize) + 0.5) / lmsize);\n"
		"	}\n"
		"	else if (UseLightmapExtra4)\n"
		"	{\n"
		"		result = texture2D(Tex, ntc.st);\n"
		"		lightmapColor = SampleLightmapExtra4();\n"
		"	}\n"
		"	else\n"
		"	{\n"
		"		result = texture2D(Tex, ntc.st);\n"
		"		lightmapColor = texture2D(LMTex, tc_lm);\n"
		"	}\n"
		"	if (UseLightmapBanding)\n"
		"		// 64 colormap levels spanning 0..2x (overbright) light\n"
		"		lightmapColor.rgb = floor(lightmapColor.rgb * (LightScale * 31.5) + 0.5) / 31.5;\n"
		"	else\n"
		"		lightmapColor.rgb *= LightScale;\n"
		"	result *= lightmapColor;\n"
"#else\n"
		"	vec4 result = texture2D(Tex, ntc.st);\n"
"#endif\n"
		"	result.a *= Alpha;\n"
		"	result = clamp(result, 0.0, 1.0);\n"
		"	float fog = FogFactor(FogFragCoord);\n"
		"	fog = clamp(fog, 0.0, 1.0);\n"
		"	result.rgb = mix(gl_Fog.color.rgb, result.rgb, fog);\n"
"#ifdef LIT\n"
		"	if (!UseLightmapBanding)\n"
"#endif\n"
		"	result.rgb = clamp(result.rgb + vec3(FogDither()), 0.0, 1.0);\n"
		"	gl_FragColor = result;\n"
		"}\n";

	const GLchar *vertSource_sky =
		"#version 110\n"
		"\n"
		"uniform vec3 EyePos;\n"
		"\n"
		"attribute vec4 Vert;\n"
		"attribute vec2 TexCoords;\n"
		"\n"
		"varying float FogFragCoord;\n"
		"varying vec3 SkyDir;\n"
		"\n"
		"void main()\n"
		"{\n"
			"SkyDir = Vert.xyz - EyePos;\n"
			"gl_Position = gl_ModelViewProjectionMatrix * Vert;\n"
			"FogFragCoord = gl_Position.w;\n"
		"}\n";
	const GLchar *fragSource_sky =
		"#version 110\n"
		"\n"
		"uniform sampler2D Tex;\n"
		"uniform sampler2D CloudTex;\n"
		"uniform float WarpTime;\n"
		"uniform float Alpha, FogAlpha;\n"
		"uniform vec3 FogColour;\n"
		"varying float FogFragCoord;\n"
		"varying vec3 SkyDir;\n"
		"void main ()\n"
		"{\n"
			"vec2 tccoord;\n"
			"vec3 dir = SkyDir;\n"
			"dir.z *= 3.0;\n"
			"dir.xy *= 2.953125/length(dir);\n"
			"tccoord = (dir.xy + WarpTime*0.0625);\n"
			"vec3 sky = vec3(texture2D(Tex, tccoord));\n"
			"tccoord = (dir.xy + WarpTime*0.125);\n"
			"vec4 clouds = texture2D(CloudTex, tccoord);\n"
			"clouds.a *= Alpha;\n"
			"sky = (sky.rgb*(1.0-clouds.a)) + (clouds.a*clouds.rgb);\n"

#if 1	//sky is logically an infinite distance away, so fog is just an alpha blend with the colour, no distance calcs needed.
			"if (FogAlpha > 0.0)\n"
				"sky.rgb = mix(sky.rgb, FogColour.rgb, FogAlpha);\n"
#else	//do fog as normal. we actually have distance values.
			"float fog = exp(-gl_Fog.density * gl_Fog.density * FogFragCoord * FogFragCoord);\n"
			"fog = clamp(fog, 0.0, 1.0) * FogAlpha + (1.0-FogAlpha);\n"
			"sky.rgb = mix(gl_Fog.color.rgb, sky.rgb, fog);\n"
#endif

			"gl_FragColor = vec4(sky, 1.0);\n"
		"}\n";

	const GLchar *vertSource_fastsky =
		"#version 110\n"
		"attribute vec4 Vert;\n"
		"varying float FogFragCoord;\n"
		"void main()\n"
		"{\n"
			"gl_Position = gl_ModelViewProjectionMatrix * Vert;\n"
			"FogFragCoord = gl_Position.w;\n"
		"}\n";
	const GLchar *fragSource_fastsky =
		"#version 110\n"
		"\n"
		"uniform float Alpha, FogAlpha;\n"
		"uniform vec3 SkyColour;\n"
		"uniform vec3 FogColour;\n"
		"varying float FogFragCoord;\n"
		"void main ()\n"
		"{\n"
			"vec3 sky = SkyColour.rgb;\n"

#if 1	//sky is logically an infinite distance away, so fog is just an alpha blend with the colour, no distance calcs needed.
			"if (FogAlpha > 0.0)\n"
				"sky.rgb = mix(sky.rgb, FogColour.rgb, FogAlpha);\n"
#else	//do fog as normal. we actually have distance values.
			"float fog = exp(-gl_Fog.density * gl_Fog.density * FogFragCoord * FogFragCoord);\n"
			"fog = clamp(fog, 0.0, 1.0) * FogAlpha + (1.0-FogAlpha);\n"
			"sky.rgb = mix(gl_Fog.color.rgb, sky.rgb, fog);\n"
#endif
			"gl_FragColor = vec4(sky, 1.0);\n"
		"}\n";

	char vtext[1024];
	char ftext[4096];

	if (!gl_glsl_able || i >= countof(r_water))
		return;

	r_water_attempted[i] = true;
	if (i == 3)
	{
		r_world_pending.water_vs[i] = GL_CompileShaderNoCheck (GL_VERTEX_SHADER, vertSource_fastsky);
		r_world_pending.water_fs[i] = GL_CompileShaderNoCheck (GL_FRAGMENT_SHADER, fragSource_fastsky);
	}
	else if (i == 2)
	{
		r_world_pending.water_vs[i] = GL_CompileShaderNoCheck (GL_VERTEX_SHADER, vertSource_sky);
		r_world_pending.water_fs[i] = GL_CompileShaderNoCheck (GL_FRAGMENT_SHADER, fragSource_sky);
	}
	else
	{
		snprintf(vtext, sizeof(vtext), vertSource, modedefines[i]);
		snprintf(ftext, sizeof(ftext), fragSource, modedefines[i]);
		r_world_pending.water_vs[i] = GL_CompileShaderNoCheck (GL_VERTEX_SHADER, vtext);
		r_world_pending.water_fs[i] = GL_CompileShaderNoCheck (GL_FRAGMENT_SHADER, ftext);
	}
	r_world_pending.water_prog[i] = GL_LinkProgramNoCheck (r_world_pending.water_vs[i],
		r_world_pending.water_fs[i], sizeof(bindings)/sizeof(bindings[0]), bindings);
}

static qboolean GLWater_FinishMode (size_t i)
{
	if (!r_world_pending.water_prog[i])
		return r_water[i].program != 0;

	r_water[i].program = GL_FinishProgram (r_world_pending.water_prog[i],
		r_world_pending.water_vs[i], r_world_pending.water_fs[i]);
	GL_DeleteShaderFunc (r_world_pending.water_vs[i]);
	GL_DeleteShaderFunc (r_world_pending.water_fs[i]);
	r_world_pending.water_prog[i] = r_world_pending.water_vs[i] = r_world_pending.water_fs[i] = 0;

	if (r_water[i].program != 0)
	{
		// get uniform locations
		GLuint texLoc				= ((i!=3)?GL_GetUniformLocation (&r_water[i].program, "Tex"):-1);
		GLuint LMTexLoc				= ((i==1)?GL_GetUniformLocation (&r_water[i].program, "LMTex"):-1);
		GLuint CloudTexLoc			= ((i==2)?GL_GetUniformLocation (&r_water[i].program, "CloudTex"):-1);
		r_water[i].light_scale		= ((i==1)?GL_GetUniformLocation (&r_water[i].program, "LightScale"):-1);
		r_water[i].use_extra4		= ((i==1)?GL_GetUniformLocation (&r_water[i].program, "UseLightmapExtra4"):-1);
		r_water[i].texel_size		= ((i==1)?GL_GetUniformLocation (&r_water[i].program, "LightmapTexelSize"):-1);
		r_water[i].use_banding		= ((i==1)?GL_GetUniformLocation (&r_water[i].program, "UseLightmapBanding"):-1);
		r_water[i].alpha_scale		= ((i!=3)?GL_GetUniformLocation (&r_water[i].program, "Alpha"):-1);
		r_water[i].time				= ((i!=3)?GL_GetUniformLocation (&r_water[i].program, "WarpTime"):-1);
		r_water[i].eyepos			= ((i==2)?GL_GetUniformLocation (&r_water[i].program, "EyePos"):-1);
		r_water[i].fogalpha			= ((i>=2)?GL_GetUniformLocation (&r_water[i].program, "FogAlpha"):-1);
		r_water[i].colour			= ((i==3)?GL_GetUniformLocation (&r_water[i].program, "SkyColour"):-1);
		r_water[i].fogmode			= ((i<2)?GL_GetUniformLocation (&r_water[i].program, "FogMode"):-1);
		r_water[i].skyfogcolor		= ((i>=2)?GL_GetUniformLocation (&r_water[i].program, "FogColour"):-1);

		if (!r_water[i].program)
			return false;

		//bake constants here.
		GL_UseProgramFunc (r_water[i].program);
		if (texLoc != (GLuint)-1)
			GL_Uniform1iFunc (texLoc, 0);
		if (LMTexLoc != (GLuint)-1)
			GL_Uniform1iFunc (LMTexLoc, 1);
		if (CloudTexLoc != (GLuint)-1)
			GL_Uniform1iFunc (CloudTexLoc, 2);
		GL_UseProgramFunc (0);
		return true;
	}
	return false;
}

static qboolean GLWater_EnsureShader (int mode)
{
	if (mode < 0 || mode >= (int)countof(r_water))
		return false;
	if (r_water[mode].program)
		return true;
	if (!r_water_attempted[mode] && gl_glsl_able)
	{
		GLWater_SubmitMode ((size_t)mode);
		GLWater_FinishMode ((size_t)mode);
	}
	return r_water[mode].program != 0;
}

static void GLWater_BeginCreateShaders (void)
{
	gl_glsl_water_able = false;
	if (!gl_glsl_able)
		return;
	/* Standard water (0) and sky (2) are used on nearly every map;
	 * lightmapped water (1) and fastsky (3) compile lazily on first draw. */
	GLWater_SubmitMode (0);
	GLWater_SubmitMode (2);
}

static void GLWater_FinishCreateShaders (void)
{
	if (!gl_glsl_able)
		return;
	if (GLWater_FinishMode (0) && GLWater_FinishMode (2))
		gl_glsl_water_able = true;
}

/*
================
R_DrawTextureChains_Water -- johnfitz
================
*/
void R_DrawTextureChains_Water (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	int			i;
	msurface_t	*s;
	texture_t	*t;
	glpoly_t	*p;
	qboolean	bound;
	float entalpha;

	if (r_drawflat_cheatsafe || r_lightmap_cheatsafe) // ericw -- !r_drawworld_cheatsafe check moved to R_DrawWorld_Water ()
		return;

	if (gl_glsl_water_able)
	{
		int lastlightmap = -2;
		int mode = -1;
		const int overbright = !!gl_overbright.value;
		const int wide10bits = (gl_lightmap_format == GL_RGB10_A2);
		float lightmapscale = (overbright?2:1) * (wide10bits?4:1);
		for (i=0 ; i<R_ChainTextureCount (model) ; i++)
		{
			t = R_ChainTexture (model, i);
			if (!t || !t->texturechains[chain] || !(t->texturechains[chain]->flags & SURF_DRAWTURB))
				continue;
			s = t->texturechains[chain];

			if ((s->flags & SURF_DRAWTELE) && R_TeleportDrawChain(s, ent))
				continue;

			entalpha = GL_WaterAlphaForEntitySurface (ent, s);
			if (entalpha < 1.0f)
			{
				glDepthMask (GL_FALSE);
				glEnable (GL_BLEND);
			}

// Bind the buffers
			GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
			GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0); // indices come from client memory!
			GL_VertexAttribPointerFunc (vertAttrIndex,      3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float *)0));
			GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(3 * sizeof(float)));
			GL_VertexAttribPointerFunc (LMCoordsAttrIndex,  2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(5 * sizeof(float)));
			R_SetupLightmapBoundsAttrib ();

			//actually use the buffers...
			GL_EnableVertexAttribArrayFunc (vertAttrIndex);
			GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);

			GL_SelectTexture (GL_TEXTURE0);
			GL_Bind (t->gltexture);
			GL_SelectTexture (GL_TEXTURE1);
			for (; s; s = s->texturechain)
			{
				if (s->lightmaptexturenum != lastlightmap)
				{
					R_FlushBatch(IS_WATER); // woods #caustics

					mode = s->lightmaptexturenum>=0 && !r_fullbright_cheatsafe;
					if (!GLWater_EnsureShader (mode))
					{
						if (mode == 1 && r_water[0].program)
							mode = 0;
						else
							continue;
					}
					if (mode)
					{	//lit
						GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);
						R_EnableLightmapBoundsAttrib (true);
						GL_Bind (lightmaps[s->lightmaptexturenum].texture);
					}
					else	//unlit
					{
						GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
						R_EnableLightmapBoundsAttrib (false);
					}

					GL_UseProgramFunc (r_water[mode].program);
					GL_Uniform1fFunc (r_water[mode].time, cl.time);
					GL_Uniform1iFunc (r_water[mode].fogmode, Fog_GetMode());
					if (r_water[mode].light_scale != -1)
						GL_Uniform1fFunc (r_water[mode].light_scale, lightmapscale);
					R_SetLightmapExtra4Uniforms (r_water[mode].use_extra4, r_water[mode].texel_size);
					R_SetLightmapBandingUniform (r_water[mode].use_banding);
					GL_Uniform1fFunc (r_water[mode].alpha_scale, entalpha);
					lastlightmap = s->lightmaptexturenum;
				}
				R_BatchSurface (s, IS_WATER); // woods #caustics

				rs_brushpasses++;
			}

			R_FlushBatch (IS_WATER); // woods #caustics
			GL_UseProgramFunc (0);
			GL_DisableVertexAttribArrayFunc (vertAttrIndex);
			GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
			GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
			GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
			GL_SelectTexture (GL_TEXTURE0);
			lastlightmap = -2;

			if (entalpha < 1.0f)
			{
				glDepthMask (GL_TRUE);
				glDisable (GL_BLEND);
			}
		}
	}
	else
	{
		// legacy water for people with such old gpus that they can't even use glsl.
		for (i=0 ; i<R_ChainTextureCount (model) ; i++)
		{
			t = R_ChainTexture (model, i);
			if (!t || !t->texturechains[chain] || !(t->texturechains[chain]->flags & SURF_DRAWTURB))
				continue;
			bound = false;
			entalpha = 1.0f;
			for (s = t->texturechains[chain]; s; s = s->texturechain)
			{
				if (!bound) //only bind once we are sure we need this texture
				{
					entalpha = GL_WaterAlphaForEntitySurface (ent, s);
					R_BeginTransparentDrawing (entalpha);
					GL_Bind (t->gltexture);
					bound = true;
				}
				for (p = s->polys->next; p; p = p->next)
				{
					DrawWaterPoly (p);
					rs_brushpasses++;
				}
			}
			R_EndTransparentDrawing (entalpha);
		}
	}
}

/*
=============
Liquid runs

The GLSL branch of R_DrawTextureChains_Water split into begin / model / end,
tracking the program, uniforms, lightmap attributes and blend state it sets
per texture, so a run of translucent liquid-only brush entities drawn back to
front sets up the buffers, attributes and programs once instead of per
entity. Every surface is drawn in the same order with the same program,
textures, uniforms and blend state as R_DrawTextureChains_Water would use.
=============
*/
static struct
{
	int		mode;			// r_water program bound, -1 none
	int		lastlightmap;	// -2 none
	int		blend;			// 1 translucent (no depth writes), 0 opaque, -1 unknown
	float	alpha[2];		// alpha_scale set on each r_water program this run, -1 unset
	qboolean	constants[2];	// per-run uniforms set on each program
} r_liquidrun;

qboolean R_LiquidRunAvailable (void)
{
	return gl_glsl_water_able && r_world_program && !r_drawflat_cheatsafe &&
		!r_lightmap_cheatsafe && !r_fullbright_cheatsafe;
}

void R_LiquidRunBegin (float entalpha)
{
	// Same lasting effects as R_DrawTextureChains_LiquidOnly's transparency pair.
	R_BeginTransparentDrawing (entalpha);
	R_EndTransparentDrawing (entalpha);

	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0); // indices come from client memory!
	GL_VertexAttribPointerFunc (vertAttrIndex,      3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float *)0));
	GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(3 * sizeof(float)));
	GL_VertexAttribPointerFunc (LMCoordsAttrIndex,  2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(5 * sizeof(float)));
	R_SetupLightmapBoundsAttrib ();
	GL_EnableVertexAttribArrayFunc (vertAttrIndex);
	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);

	r_liquidrun.mode = -1;
	r_liquidrun.lastlightmap = -2;
	r_liquidrun.blend = -1;
	r_liquidrun.alpha[0] = r_liquidrun.alpha[1] = -1.0f;
	r_liquidrun.constants[0] = r_liquidrun.constants[1] = false;
}

static void R_LiquidRunBlend (qboolean translucent)
{
	if (r_liquidrun.blend == (translucent ? 1 : 0))
		return;
	if (translucent)
	{
		glDepthMask (GL_FALSE);
		glEnable (GL_BLEND);
	}
	else if (r_liquidrun.blend == 1)
	{	// what R_DrawTextureChains_Water leaves after a translucent texture
		glDepthMask (GL_TRUE);
		glDisable (GL_BLEND);
	}
	r_liquidrun.blend = translucent ? 1 : 0;
}

// textures: the ascending texture indices the model's surfaces use, or NULL for all
void R_LiquidRunDrawModel (qmodel_t *model, entity_t *ent, texchain_t chain, const unsigned short *textures, int numtextures)
{
	const int overbright = !!gl_overbright.value;
	const int wide10bits = (gl_lightmap_format == GL_RGB10_A2);
	const float lightmapscale = (overbright?2:1) * (wide10bits?4:1);
	int i, count = textures ? numtextures : model->numtextures;
	msurface_t *s;
	texture_t *t;

	for (i=0 ; i<count ; i++)
	{
		float entalpha;

		t = model->textures[textures ? textures[i] : i];
		if (!t || !t->texturechains[chain] || !(t->texturechains[chain]->flags & SURF_DRAWTURB))
			continue;
		s = t->texturechains[chain];

		R_FlushBatch (IS_WATER);
		entalpha = GL_WaterAlphaForEntitySurface (ent, s);
		R_LiquidRunBlend (entalpha < 1.0f);

		GL_SelectTexture (GL_TEXTURE0);
		GL_Bind (t->gltexture);
		GL_SelectTexture (GL_TEXTURE1);
		r_liquidrun.lastlightmap = -2;
		for (; s; s = s->texturechain)
		{
			if (s->lightmaptexturenum != r_liquidrun.lastlightmap)
			{
				int mode;

				R_FlushBatch (IS_WATER);
				mode = s->lightmaptexturenum>=0 && !r_fullbright_cheatsafe;
				if (!GLWater_EnsureShader (mode))
				{
					if (mode == 1 && r_water[0].program)
						mode = 0;
					else
						continue;
				}
				if (mode)
				{	//lit
					GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);
					R_EnableLightmapBoundsAttrib (true);
					GL_Bind (lightmaps[s->lightmaptexturenum].texture);
				}
				else	//unlit
				{
					GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
					R_EnableLightmapBoundsAttrib (false);
				}
				if (r_liquidrun.mode != mode)
				{
					GL_UseProgramFunc (r_water[mode].program);
					r_liquidrun.mode = mode;
				}
				if (!r_liquidrun.constants[mode])
				{
					GL_Uniform1fFunc (r_water[mode].time, cl.time);
					GL_Uniform1iFunc (r_water[mode].fogmode, Fog_GetMode());
					if (r_water[mode].light_scale != -1)
						GL_Uniform1fFunc (r_water[mode].light_scale, lightmapscale);
					R_SetLightmapExtra4Uniforms (r_water[mode].use_extra4, r_water[mode].texel_size);
					R_SetLightmapBandingUniform (r_water[mode].use_banding);
					r_liquidrun.constants[mode] = true;
				}
				if (r_liquidrun.alpha[mode] != entalpha)
				{
					GL_Uniform1fFunc (r_water[mode].alpha_scale, entalpha);
					r_liquidrun.alpha[mode] = entalpha;
				}
				r_liquidrun.lastlightmap = s->lightmaptexturenum;
			}
			R_BatchSurface (s, IS_WATER); // woods #caustics

			rs_brushpasses++;
		}
	}
	R_FlushBatch (IS_WATER); // before the caller changes the entity matrix
}

void R_LiquidRunEnd (void)
{
	R_FlushBatch (IS_WATER);
	GL_UseProgramFunc (0);
	GL_DisableVertexAttribArrayFunc (vertAttrIndex);
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
	GL_SelectTexture (GL_TEXTURE0);
	R_LiquidRunBlend (false);
}

/*
=============
Solid runs

R_DrawTextureChains' GLSL path split the same way, for runs of translucent
brush entities whose surfaces are all plain lightmapped textures (maps such as
Peril's start.bsp hold hundreds of see-through func_walls). The program,
buffers, attributes and per-frame uniforms are set up once per run; each
entity then uploads any pending lightmaps and draws every texture with the
same binds, uniforms and alpha R_DrawTextureChains_GLSL would, in the same
order. Its NoTexture and water passes find nothing to draw for these models,
and grass-bearing entities are left to the ordinary path.

The run carries one batch across surfaces and entities while everything that
reaches the draw is the same, and flushes it before any of that changes (a
different texture, fullbright, grass, alpha test, lightmap, water side or
alpha), before a lightmap upload, and before the entity matrix changes
(R_SolidRunFlush, called by the run's owner). Every surface still goes to the
GPU in the same order under the same state, in fewer draws. Uniforms are
tracked because the per-texture sets are skipped when nothing changed.
=============
*/
static struct
{
	qboolean	open;			// the batch holds surfaces for the state below
	gltexture_t	*tex;
	gltexture_t	*fbtex;			// NULL: fullbright off
	texture_t	*grasstex;		// NULL: grass off
	int			alphatest, lightmap, underwater;
	float		batchalpha;

	// uniforms as set on r_world_program
	float		alpha;			// -1 unset
	int			fullbright;		// useFullbrightTexLoc, -1 unset
	int			grassuniform;	// useGrassLoc
	texture_t	*grass;			// whose grass colours are set
	int			alphatestuniform;
	int			caustics;		// useCausticsTexLoc, -1 unset
	GLuint		ebo;			// bound GL_ELEMENT_ARRAY_BUFFER
} r_solidrun;

qboolean R_SolidRunModel (entity_t *ent)
{
	qmodel_t *m = ent->model;
	msurface_t *s;
	int i;
	int want_gen;

	if (!r_world_program || r_drawflat_cheatsafe || r_lightmap_cheatsafe || r_fullbright_cheatsafe)
		return false;
	if (R_GrassBladesActive () && R_GrassEntityAllowsGrass (ent))
		return false;
	if (m->nummodelsurfaces <= 0)
		return false;

	want_gen = mod_generation + 1;
	if (m->renderflags_modgen != want_gen)
	{
		m->renderflags_modgen = want_gen;
		m->renderflags = 0;
	}
	if (!(m->renderflags & MOD_RFLAG_SOLIDRUN_TESTED))
	{
		qboolean ok = true;
		for (i = 0, s = &m->surfaces[m->firstmodelsurface]; i < m->nummodelsurfaces; i++, s++)
			if (s->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE | SURF_DRAWSKY))
			{
				ok = false;
				break;
			}
		m->renderflags |= MOD_RFLAG_SOLIDRUN_TESTED | (ok ? MOD_RFLAG_SOLIDRUN_OK : 0u);
	}
	return (m->renderflags & MOD_RFLAG_SOLIDRUN_OK) != 0;
}

void R_SolidRunBegin (float entalpha)
{
	const int	overbright = !!gl_overbright.value;
	const int	wide10bits = (gl_lightmap_format == GL_RGB10_A2);

	// Same lasting effects as R_DrawTextureChains' transparency pair.
	R_BeginTransparentDrawing (entalpha);
	R_EndTransparentDrawing (entalpha);

	glDepthMask (GL_FALSE);
	glEnable (GL_BLEND);
	if (gl_cull.value)
		glEnable (GL_CULL_FACE);
	else
		glDisable (GL_CULL_FACE);
	GL_UseProgramFunc (r_world_program);

	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0); // indices come from client memory!
	GL_EnableVertexAttribArrayFunc (vertAttrIndex);
	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);
	GL_VertexAttribPointerFunc (vertAttrIndex,      3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float *)0));
	GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(3 * sizeof(float)));
	GL_VertexAttribPointerFunc (LMCoordsAttrIndex,  2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(5 * sizeof(float)));
	R_SetupLightmapBoundsAttrib ();

	GL_Uniform1iFunc (texLoc, 0);
	GL_Uniform1iFunc (LMTexLoc, 1);
	GL_Uniform1iFunc (fullbrightTexLoc, 2);
	GL_Uniform1iFunc (causticsTexLoc, 3);
	GL_Uniform1iFunc (useFullbrightTexLoc, 0);
	GL_Uniform1iFunc (useOverbrightLoc, overbright);
	GL_Uniform1iFunc (useCausticsTexLoc, 0);
	GL_Uniform1iFunc (useGrassLoc, 0);
	GL_Uniform1iFunc (useAlphaTestLoc, 0);
	GL_Uniform1iFunc (useLightmapWideLoc, wide10bits);
	GL_Uniform1iFunc (useLightmapOnlyLoc, 0);
	R_SetLightmapExtra4Uniforms (useLightmapExtra4Loc, lightmapTexelSizeLoc);
	R_SetTexturelessDitherUniform (useTexturelessDitherLoc);
	R_SetLightmapBandingUniform (useLightmapBandingLoc);
	GL_Uniform1fFunc (clTimeLoc, cl.time);
	R_SetCausticsProjection (causticsPlaneSLoc, causticsPlaneTLoc, causticsWorldUpLoc); // woods #caustics
	GL_Uniform1fFunc (causticsOpacityLoc, gl_caustics.value);
	GL_Uniform1fFunc (grassAmountLoc, R_GrassAmount());
	GL_Uniform1fFunc (grassTimeLoc, R_GrassAnimTime());
	GL_Uniform1fFunc (grassMovementLoc, R_GrassMovement());
	GL_Uniform1fFunc (grassGustScaleLoc, R_GrassGustScale());
	GL_Uniform1iFunc (fogModeLoc, Fog_GetMode());
	// what the sets above leave on the program
	r_solidrun.alpha = -1.0f;
	r_solidrun.fullbright = 0;
	r_solidrun.grass = NULL;
	r_solidrun.grassuniform = 0;
	r_solidrun.alphatestuniform = 0;
	r_solidrun.caustics = 0;
	r_solidrun.ebo = 0;
	r_solidrun.tex = NULL;
	r_solidrun.fbtex = NULL;
	r_solidrun.lightmap = -1;
	r_solidrun.open = false;
}

void R_SolidRunFlush (void)
{
	if (r_solidrun.open)
	{
		if (r_solidrun.ebo)
		{
			GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
			r_solidrun.ebo = 0;
		}
		R_FlushBatch (r_solidrun.underwater ? UNDER_WATER : ABOVE_WATER);
		r_solidrun.caustics = -1;
	}
	r_solidrun.open = false;
}

qboolean R_SolidRunDrawModelCached (qmodel_t *model, entity_t *ent)
{
	bmodel_drawcache_t *cache;
	const float entalpha = ENTALPHA_DECODE(ent->alpha);
	qboolean entity_allows_grass;
	const qboolean allow_caustics = (gl_caustics.value != 0.0f && underwatertexture != NULL);
	int b;

	if (!r_bmodelcache.value || !gl_cull.value || !ent || !model || model->type != mod_brush ||
		model->needload || lightmaps_latecached || !gl_vbo_able || !GL_GenBuffersFunc ||
		!GL_BufferDataFunc || !GL_DeleteBuffersFunc || !gl_bmodel_vbo ||
		r_world_program == 0 || r_drawflat_cheatsafe || r_fullbright_cheatsafe || r_lightmap_cheatsafe)
		return false;

	cache = R_BModelDrawCache_Get (model);
	if (!cache || !cache->ebo)
		return false;
	if (entalpha < 1.0f && !cache->preserve_order_safe)
		return false;

	if (R_BModelDrawCache_LightstylesChanged (cache) ||
		R_BModelDrawCache_HasActiveDlights (ent) ||
		cache->has_cached_dlight)
	{
		R_BModelDrawCache_UpdateLightmaps (model, cache);
	}

	if (r_solidrun.open)
		R_SolidRunFlush ();

	if (R_LightmapUploadPending ())
	{
		GL_SelectTexture (GL_TEXTURE0);
		R_UploadLightmaps ();
		r_solidrun.tex = NULL;
		r_solidrun.fbtex = NULL;
		r_solidrun.lightmap = -1;
		r_solidrun.caustics = -1;
	}

	if (r_solidrun.ebo != cache->ebo)
	{
		GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, cache->ebo);
		r_solidrun.ebo = cache->ebo;
	}

	if (r_solidrun.alpha != entalpha)
	{
		GL_Uniform1fFunc (alphaLoc, entalpha);
		r_solidrun.alpha = entalpha;
	}

	entity_allows_grass = R_GrassEntityAllowsGrass (ent);
	for (b = 0; b < cache->numbatches; b++)
	{
		const bmodel_drawbatch_t *batch = &cache->batches[b];
		texture_t *t = model->textures[batch->texture];
		texture_t *animt, *grasstex;
		gltexture_t *fbtex;
		int alphatest, want_caustics;

		if (!t || !batch->numidx)
			continue;

		animt = R_TextureAnimation (t, ent->frame);
		fbtex = gl_fullbrights.value ? animt->fullbright : NULL;
		grasstex = (R_TextureUsesSurfaceGrass (t) && entity_allows_grass) ? animt : NULL;
		alphatest = (batch->flags & SURF_DRAWFENCE) ? 1 : 0;
		want_caustics = (batch->underwater && allow_caustics) ? 1 : 0;

		if (fbtex)
		{
			if (r_solidrun.fbtex != fbtex)
			{
				GL_SelectTexture (GL_TEXTURE2);
				GL_Bind (fbtex);
				r_solidrun.fbtex = fbtex;
			}
			if (r_solidrun.fullbright != 1)
			{
				r_solidrun.fullbright = 1;
				GL_Uniform1iFunc (useFullbrightTexLoc, 1);
			}
		}
		else if (r_solidrun.fullbright != 0)
		{
			r_solidrun.fullbright = 0;
			GL_Uniform1iFunc (useFullbrightTexLoc, 0);
		}

		if (r_solidrun.tex != animt->gltexture)
		{
			GL_SelectTexture (GL_TEXTURE0);
			GL_Bind (animt->gltexture);
			r_solidrun.tex = animt->gltexture;
		}

		if (grasstex)
		{
			if (!r_solidrun.grassuniform)
				GL_Uniform1iFunc (useGrassLoc, 1);
			if (r_solidrun.grass != grasstex)
				R_SetGrassColorUniforms (grasstex);
			r_solidrun.grassuniform = 1;
			r_solidrun.grass = grasstex;
		}
		else if (r_solidrun.grassuniform)
		{
			GL_Uniform1iFunc (useGrassLoc, 0);
			r_solidrun.grassuniform = 0;
		}

		if (r_solidrun.alphatestuniform != alphatest)
		{
			GL_Uniform1iFunc (useAlphaTestLoc, alphatest);
			r_solidrun.alphatestuniform = alphatest;
		}

		if (r_solidrun.caustics != want_caustics)
		{
			if (want_caustics)
			{
				GL_SelectTexture (GL_TEXTURE3);
				GL_Bind (underwatertexture);
			}
			GL_Uniform1iFunc (useCausticsTexLoc, want_caustics);
			r_solidrun.caustics = want_caustics;
		}

		if (r_solidrun.lightmap != batch->lightmap)
		{
			GL_SelectTexture (GL_TEXTURE1);
			GL_Bind (lightmaps[batch->lightmap].texture);
			r_solidrun.lightmap = batch->lightmap;
		}

		glDrawElements (GL_TRIANGLES, (GLsizei)batch->numidx, GL_UNSIGNED_INT, batch->eboidx);
		rs_brushpasses++;
	}

	rs_brushpolys += cache->brushpolys;
	return true;
}

// draws the chains R_SolidRunModel accepted; the caller has chained them and
// named the model's textures with R_SetChainTextures
void R_SolidRunDrawModel (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	const float	entalpha = ENTALPHA_DECODE(ent->alpha);
	int			i, underwater;
	msurface_t	*s;
	texture_t	*t, *animt, *grasstex;
	gltexture_t	*fbtex;
	int			alphatest;

	if (r_solidrun.ebo)
	{
		GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
		r_solidrun.ebo = 0;
	}
	if (R_LightmapUploadPending ())
	{	// the batch must draw with the lightmaps as they were
		R_SolidRunFlush ();
		GL_SelectTexture (GL_TEXTURE0);
		R_UploadLightmaps ();
		r_solidrun.tex = NULL;
		r_solidrun.fbtex = NULL;
		r_solidrun.lightmap = -1;
		r_solidrun.caustics = -1;
	}

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || t->texturechains[chain]->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE))
			continue;

		animt = R_TextureAnimation(t, ent->frame);
		fbtex = gl_fullbrights.value ? animt->fullbright : NULL;
		grasstex = (R_TextureUsesSurfaceGrass(t) && R_GrassEntityAllowsGrass(ent)) ? animt : NULL;
		alphatest = (t->texturechains[chain]->flags & SURF_DRAWFENCE) ? 1 : 0;

		for (underwater = 0; underwater < 2; underwater++)
		{
			for (s = t->texturechains[chain]; s; s = s->texturechain)
			{
				if ((!underwater && !(s->flags & SURF_UNDERWATER)) || (underwater && (s->flags & SURF_UNDERWATER)))
				{
					if (!r_solidrun.open || r_solidrun.tex != animt->gltexture || r_solidrun.fbtex != fbtex ||
						r_solidrun.grasstex != grasstex || r_solidrun.alphatest != alphatest ||
						r_solidrun.lightmap != s->lightmaptexturenum || r_solidrun.underwater != underwater ||
						r_solidrun.batchalpha != entalpha)
					{
						R_SolidRunFlush ();

						if (fbtex)
						{
							GL_SelectTexture (GL_TEXTURE2);
							GL_Bind (fbtex);
						}
						if (r_solidrun.fullbright != (fbtex ? 1 : 0))
						{
							r_solidrun.fullbright = fbtex ? 1 : 0;
							GL_Uniform1iFunc (useFullbrightTexLoc, r_solidrun.fullbright);
						}
						GL_SelectTexture (GL_TEXTURE0);
						GL_Bind (animt->gltexture);
						if (grasstex)
						{
							if (!r_solidrun.grassuniform)
								GL_Uniform1iFunc (useGrassLoc, 1);
							if (r_solidrun.grass != grasstex)
								R_SetGrassColorUniforms(grasstex);
							r_solidrun.grassuniform = 1;
							r_solidrun.grass = grasstex;
						}
						else if (r_solidrun.grassuniform)
						{
							GL_Uniform1iFunc (useGrassLoc, 0);
							r_solidrun.grassuniform = 0;
						}
						if (r_solidrun.alphatestuniform != alphatest)
						{
							GL_Uniform1iFunc (useAlphaTestLoc, alphatest);
							r_solidrun.alphatestuniform = alphatest;
						}
						if (r_solidrun.alpha != entalpha)
						{
							GL_Uniform1fFunc (alphaLoc, entalpha);
							r_solidrun.alpha = entalpha;
						}
						GL_SelectTexture (GL_TEXTURE1);
						GL_Bind (lightmaps[s->lightmaptexturenum].texture);

						r_solidrun.open = true;
						r_solidrun.tex = animt->gltexture;
						r_solidrun.fbtex = fbtex;
						r_solidrun.grasstex = grasstex;
						r_solidrun.alphatest = alphatest;
						r_solidrun.lightmap = s->lightmaptexturenum;
						r_solidrun.underwater = underwater;
						r_solidrun.batchalpha = entalpha;
					}
					R_BatchSurface(s, underwater ? UNDER_WATER : ABOVE_WATER);

					rs_brushpasses++;
				}
			}
		}
	}
}

void R_SolidRunEnd (void)
{
	R_SolidRunFlush ();
	if (r_solidrun.ebo)
	{
		GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
		r_solidrun.ebo = 0;
	}
	if (r_solidrun.alphatestuniform)
	{
		GL_Uniform1iFunc (useAlphaTestLoc, 0);	// as R_DrawTextureChains_GLSL leaves it
		r_solidrun.alphatestuniform = 0;
	}
	GL_DisableVertexAttribArrayFunc (vertAttrIndex);
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
	GL_UseProgramFunc (0);
	GL_SelectTexture (GL_TEXTURE0);
	glDepthMask (GL_TRUE);
	glDisable (GL_BLEND);
}

/*
================
R_DrawTextureChains_White -- johnfitz -- draw sky and water as white polys when r_lightmap is 1
================
*/
void R_DrawTextureChains_White (qmodel_t *model, texchain_t chain)
{
	int			i;
	msurface_t	*s;
	texture_t	*t;

	glDisable (GL_TEXTURE_2D);
	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || !(t->texturechains[chain]->flags & SURF_DRAWTILED))
			continue;

		for (s = t->texturechains[chain]; s; s = s->texturechain)
		{
			DrawGLPoly (s->polys);
			rs_brushpasses++;
		}
	}
	glEnable (GL_TEXTURE_2D);
}

/*
================
R_DrawLightmapChains -- johnfitz -- R_BlendLightmaps stripped down to almost nothing
================
*/
void R_DrawLightmapChains (void)
{
	int			i, j;
	glpoly_t	*p;
	float		*v;

	for (i=0 ; i<lightmap_count ; i++)
	{
		if (!lightmaps[i].polys)
			continue;

		GL_Bind (lightmaps[i].texture);
		for (p = lightmaps[i].polys; p; p=p->chain)
		{
			const unsigned short *order;
			int n = GL_PolyBegin (p, GL_POLYGON, &order);	// woods #collinear
			for (j=0 ; j<n ; j++)
			{
				v = GL_PolyVert (p, order, j);
				glTexCoord2f (v[5], v[6]);
				glVertex3fv (v);
			}
			glEnd ();
			rs_brushpasses++;
		}
	}
}

static void GLWorld_EnsureShadowInstShader (void)
{
	if (r_brush_shadow_inst_program || r_brush_shadow_inst_attempted || !gl_bmodel_instancing_able)
		return;
	r_brush_shadow_inst_attempted = true;

	const glsl_attrib_binding_t shadowInstBindings[] = {
		{ "Vert", vertAttrIndex },
		{ "InstanceAlpha", instShadowAlphaAttrIndex },
		{ "InstanceMat0", instMat0AttrIndex },
		{ "InstanceMat1", instMat1AttrIndex },
		{ "InstanceMat2", instMat2AttrIndex },
		{ "InstanceMat3", instMat3AttrIndex }
	};
	const GLchar *vertSourceShadowInst =
		"#version 110\n"
		"attribute vec4 Vert;\n"
		"attribute float InstanceAlpha;\n"
		"attribute vec4 InstanceMat0;\n"
		"attribute vec4 InstanceMat1;\n"
		"attribute vec4 InstanceMat2;\n"
		"attribute vec4 InstanceMat3;\n"
		"varying float vAlpha;\n"
		"varying float FogFragCoord;\n"
		"void main()\n"
		"{\n"
		"	mat4 instMat = mat4(InstanceMat0, InstanceMat1, InstanceMat2, InstanceMat3);\n"
		"	gl_Position = gl_ModelViewProjectionMatrix * (instMat * vec4(Vert.xyz, 1.0));\n"
		"	vAlpha = InstanceAlpha;\n"
		"	FogFragCoord = gl_Position.w;\n"
		"}\n";
	const GLchar *fragSourceShadowInst =
		"#version 110\n"
		"uniform int FogMode;\n"
		"varying float vAlpha;\n"
		"varying float FogFragCoord;\n"
		"float FogFactor(float dist)\n"
		"{\n"
		"	if (FogMode == 1)\n"
		"		return (gl_Fog.end - dist) / (gl_Fog.end - gl_Fog.start);\n"
		"	if (FogMode == 2)\n"
		"		return exp(-gl_Fog.density * dist);\n"
		"	return exp(-gl_Fog.density * gl_Fog.density * dist * dist);\n"
		"}\n"
		"void main()\n"
		"{\n"
		"	vec3 rgb = vec3(0.0);\n"
		"	if (FogMode == 1 || gl_Fog.density > 0.0 || gl_Fog.color.a < 1.0)\n"
		"	{\n"
		"		float fog = clamp(FogFactor(FogFragCoord), 0.0, 1.0) * gl_Fog.color.a;\n"
		"		rgb = mix(gl_Fog.color.rgb, rgb, fog);\n"
		"	}\n"
		"	gl_FragColor = vec4(rgb, vAlpha);\n"
		"}\n";

	r_brush_shadow_inst_program = GL_CreateProgram (vertSourceShadowInst, fragSourceShadowInst,
		sizeof(shadowInstBindings) / sizeof(shadowInstBindings[0]), shadowInstBindings);
	if (r_brush_shadow_inst_program != 0)
		shadowInstFogModeLoc = GL_GetUniformLocation (&r_brush_shadow_inst_program, "FogMode");
}

/*
=============
GLWorld_CreateShaders
=============
*/
void GLWorld_BeginCreateShaders (void)
{
	const glsl_attrib_binding_t bindings[] = {
		{ "Vert", vertAttrIndex },
		{ "TexCoords", texCoordsAttrIndex },
		{ "LMCoords", LMCoordsAttrIndex },
		{ "LMBounds", LMBoundsAttrIndex }
	};
	const glsl_attrib_binding_t instancedBindings[] = {
		{ "Vert", vertAttrIndex },
		{ "TexCoords", texCoordsAttrIndex },
		{ "LMCoords", LMCoordsAttrIndex },
		{ "LMBounds", LMBoundsAttrIndex },
		{ "InstanceMat0", instMat0AttrIndex },
		{ "InstanceMat1", instMat1AttrIndex },
		{ "InstanceMat2", instMat2AttrIndex },
		{ "InstanceMat3", instMat3AttrIndex }
	};

	// Driver bug workarounds:
	// - "Intel(R) UHD Graphics 600" version "4.6.0 - Build 26.20.100.7263"
	//    crashing on glUseProgram with `vec3 Vert` and
	//    `gl_ModelViewProjectionMatrix * vec4(Vert, 1.0);`. Work around with
	//    making Vert a vec4. (https://sourceforge.net/p/quakespasm/bugs/39/)
	const GLchar *vertSource = \
		"#version 110\n"
		"\n"
		"attribute vec4 Vert;\n"
		"attribute vec2 TexCoords;\n"
		"attribute vec2 LMCoords;\n"
		"attribute vec4 LMBounds;\n"
		"uniform vec2 LightmapTexelSize;\n"
		"\n"
		"varying float FogFragCoord;\n"
		"varying vec2 tc_tex;\n"
		"varying vec2 tc_lm;\n"
		"varying vec4 tc_lmedge;\n"
		"varying vec3 EyePos;\n"
		"varying vec2 CausticsPos;\n"
		"uniform vec4 CausticsPlaneS;\n"
		"uniform vec4 CausticsPlaneT;\n"
		"\n"
		"void main()\n"
		"{\n"
		"	tc_tex = TexCoords;\n"
		LIGHTMAP_VERTEX_GLSL
		"	EyePos = (gl_ModelViewMatrix * Vert).xyz;\n"
		"	CausticsPos = vec2(dot(vec4(EyePos, 1.0), CausticsPlaneS), dot(vec4(EyePos, 1.0), CausticsPlaneT));\n"
		"	gl_Position = gl_ModelViewProjectionMatrix * Vert;\n"
		"	FogFragCoord = gl_Position.w;\n"
		"}\n";
	const GLchar *vertSourceInstanced = \
		"#version 110\n"
		"\n"
		"attribute vec4 Vert;\n"
		"attribute vec2 TexCoords;\n"
		"attribute vec2 LMCoords;\n"
		"attribute vec4 LMBounds;\n"
		"attribute vec4 InstanceMat0;\n"
		"attribute vec4 InstanceMat1;\n"
		"attribute vec4 InstanceMat2;\n"
		"attribute vec4 InstanceMat3;\n"
		"uniform vec2 LightmapTexelSize;\n"
		"\n"
		"varying float FogFragCoord;\n"
		"varying vec2 tc_tex;\n"
		"varying vec2 tc_lm;\n"
		"varying vec4 tc_lmedge;\n"
		"varying vec3 EyePos;\n"
		"varying vec2 CausticsPos;\n"
		"uniform vec4 CausticsPlaneS;\n"
		"uniform vec4 CausticsPlaneT;\n"
		"\n"
		"void main()\n"
		"{\n"
		"	mat4 instance = mat4(InstanceMat0, InstanceMat1, InstanceMat2, InstanceMat3);\n"
		"	vec4 worldVert = instance * Vert;\n"
		"	EyePos = (gl_ModelViewMatrix * worldVert).xyz;\n"
		"	CausticsPos = vec2(dot(vec4(EyePos, 1.0), CausticsPlaneS), dot(vec4(EyePos, 1.0), CausticsPlaneT));\n"
		"	tc_tex = TexCoords;\n"
		LIGHTMAP_VERTEX_GLSL
		"	gl_Position = gl_ModelViewProjectionMatrix * worldVert;\n"
		"	FogFragCoord = gl_Position.w;\n"
		"}\n";
	
#define WORLD_FRAG_COMMON_HEAD \
		"#version 110\n" \
		"\n" \
		"#define M_PI 3.14159\n" \
		"\n" \
		"uniform sampler2D Tex;\n" \
		"uniform sampler2D LMTex;\n" \
		"uniform sampler2D FullbrightTex;\n" \
		"uniform sampler2D CausticsTex;\n" \
		"uniform bool UseFullbrightTex;\n" \
		"uniform bool UseOverbright;\n" \
		"uniform bool UseAlphaTest;\n" \
		"uniform bool UseCausticsTex;\n" \
		"uniform bool UseGrass;\n" \
		"uniform bool UseLightmapWide;\n" \
		"uniform bool UseLightmapOnly;\n" \
		"uniform bool UseLightmapExtra4;\n" \
		"uniform vec2 LightmapTexelSize;\n" \
		"uniform bool UseTexturelessDither;\n" \
		"uniform bool UseLightmapBanding;\n" \
		"uniform float Alpha;\n" \
		"uniform float ClTime;\n" \
		"uniform float CausticsOpacity;\n" \
		"uniform vec3 CausticsWorldUp;\n" \
		"uniform float GrassAmount;\n" \
		"uniform float GrassTime;\n" \
		"uniform vec3 GrassBaseColor;\n" \
		"uniform vec3 GrassTipColor;\n" \
		"uniform float GrassMovement;\n" \
		"uniform float GrassGustScale;\n" \
		"uniform int FogMode;\n" \
		"\n" \
		"varying float FogFragCoord;\n" \
		"varying vec2 tc_tex;\n" \
		"varying vec2 tc_lm;\n" \
		"varying vec4 tc_lmedge;\n" \
		"varying vec3 EyePos;\n" \
		"varying vec2 CausticsPos;\n" \
		"\n" \
		"float FogFactor(float dist)\n" \
		"{\n" \
		"	if (FogMode == 1)\n" \
		"		return (gl_Fog.end - dist) / (gl_Fog.end - gl_Fog.start);\n" \
		"	if (FogMode == 2)\n" \
		"		return exp(-gl_Fog.density * dist);\n" \
		"	return exp(-gl_Fog.density * gl_Fog.density * dist * dist);\n" \
		"}\n" \
		"\n" \
		LIGHTMAP_EXTRA4_GLSL \
		"float FogDitherHash(vec2 p)\n" \
		"{\n" \
		"	return fract(52.9829189 * fract(p.x * 0.06711056 + p.y * 0.00583715));\n" \
		"}\n" \
		"\n" \
		"float FogDither()\n" \
		"{\n" \
		"	vec2 p = floor(gl_FragCoord.xy);\n" \
		"	return (FogDitherHash(p) + FogDitherHash(p + vec2(17.0, 29.0)) - 1.0) * (1.0 / 255.0);\n" \
		"}\n" \
		"\n" \
		"float TexturelessDither()\n" \
		"{\n" \
		"	vec2 p = floor(gl_FragCoord.xy);\n" \
		"	return FogDitherHash(p + vec2(13.0, 7.0)) +\n" \
		"	       FogDitherHash(p + vec2(29.0, 17.0)) - 1.0;\n" \
		"}\n" \
		"\n" \
		"float GrassHash(vec2 p)\n" \
		"{\n" \
		"	return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123);\n" \
		"}\n" \
		"\n" \
		"float GrassNoise(vec2 p)\n" \
		"{\n" \
		"	vec2 i = floor(p);\n" \
		"	vec2 f = fract(p);\n" \
		"	f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);\n" \
		"	return mix(mix(GrassHash(i), GrassHash(i + vec2(1.0, 0.0)), f.x),\n" \
		"	           mix(GrassHash(i + vec2(0.0, 1.0)), GrassHash(i + vec2(1.0, 1.0)), f.x), f.y);\n" \
		"}\n" \
		"\n" \
		"float GrassWindNoise(vec2 p)\n" \
		"{\n" \
		"	vec2 i = floor(p);\n" \
		"	vec2 f = fract(p);\n" \
		"	f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);\n" \
		"	i = mod(i, 256.0);\n" \
		"	vec2 j = mod(i + 1.0, 256.0);\n" \
		"	return mix(mix(GrassHash(i), GrassHash(vec2(j.x, i.y)), f.x),\n" \
		"	           mix(GrassHash(vec2(i.x, j.y)), GrassHash(j), f.x), f.y);\n" \
		"}\n" \
		"\n" \
		"float GrassFlow(vec2 p, float rnd, out float gustOut)\n" \
		"{\n" \
		"	float gustScale = max(GrassGustScale, 0.0);\n" \
		"	float freq = 0.6 * (0.5 + gustScale);\n" \
		"	float drift = mod(GrassTime * (0.65 + 0.65 * gustScale), 256.0);\n" \
		"	float gust = 0.7 * GrassWindNoise(p * freq - vec2(drift, drift * 0.3));\n" \
		"	gust += 0.3 * GrassWindNoise(p * (freq * 2.3) + vec2(31.0, 17.0) - vec2(mod(drift * 2.3, 256.0), mod(drift * 0.69, 256.0)));\n" \
		"	gust = smoothstep(0.36, 0.82, gust);\n" \
		"	gustOut = gust;\n" \
		"	float rate = 4.5 + 3.0 * rnd;\n" \
		"	float lean = (0.035 + 0.13 * gust) * (0.75 + 0.5 * fract(rnd * 7.31 + 0.27));\n" \
		"	float flutter = (0.008 + 0.035 * gust) * sin(mod(GrassTime * rate, 6.28318) + rnd * 6.28318);\n" \
		"	return lean + flutter;\n" \
		"}\n" \
		"\n" \
		"float GrassBlade(vec2 uv, vec2 scale, float seed, inout float sheen)\n" \
		"{\n" \
		"	vec2 q = uv * scale + seed;\n" \
		"	vec2 cell = floor(q);\n" \
		"	vec2 f = fract(q);\n" \
		"	float rnd = GrassHash(cell + seed);\n" \
		"	float hdist = (GrassHash(cell + vec2(4.7, 8.3) + seed) + GrassHash(cell + vec2(9.2, 1.6) + seed) + GrassHash(cell + vec2(2.5, 12.1) + seed) + GrassHash(cell + vec2(15.3, 5.4) + seed)) * 0.25;\n" \
		"	float height = 0.48 + 0.48 * hdist;\n" \
		"	float width = 0.018 + 0.022 * GrassHash(cell + vec2(9.1, 2.4));\n" \
		"	float root = 0.20 + 0.60 * GrassHash(cell + vec2(12.5, 6.6) + seed);\n" \
		"	float tip = f.y * f.y;\n" \
		"	float gust;\n" \
		"	float wind = GrassFlow((cell + 0.5) / scale, rnd, gust) * GrassMovement;\n" \
		"	float center = root + tip * (wind + (rnd - 0.5) * 0.18);\n" \
		"	float shape = 1.0 - smoothstep(0.0, width, abs(f.x - center));\n" \
		"	shape *= smoothstep(0.02, 0.18, f.y);\n" \
		"	shape *= 1.0 - smoothstep(height, height + 0.08, f.y);\n" \
		"	shape *= 0.65 + 0.35 * rnd;\n" \
		"	sheen = max(sheen, shape * gust * min(GrassMovement, 1.0) * tip);\n" \
		"	return shape;\n" \
		"}\n" \
		"\n" \
		"void main()\n" \
		"{\n" \
		"	vec4 result;\n" \
		"	vec4 lightmapColor;\n" \
		"	if (UseLightmapBanding)\n" \
		"	{\n" \
		"		vec2 lmsize = 16.0 / LightmapTexelSize;\n" \
		"		result = texture2D(Tex, tc_tex.xy, -1.0);\n" \
		"		lightmapColor = texture2D(LMTex, (floor(tc_lm * lmsize) + 0.5) / lmsize);\n" \
		"	}\n" \
		"	else if (UseLightmapExtra4)\n" \
		"	{\n" \
		"		result = texture2D(Tex, tc_tex.xy);\n" \
		"		lightmapColor = SampleLightmapExtra4();\n" \
		"	}\n" \
		"	else\n" \
		"	{\n" \
		"		result = texture2D(Tex, tc_tex.xy);\n" \
		"		lightmapColor = texture2D(LMTex, tc_lm);\n" \
		"	}\n" \
		"	if (UseLightmapWide)\n" \
		"	    lightmapColor.rgb *= 4.0;\n" \
		"	if (UseLightmapBanding)\n" \
		"	{\n" \
		"		float lmscale = UseOverbright ? 2.0 : 1.0;\n" \
		"		lightmapColor.rgb = floor(lightmapColor.rgb * (lmscale * 31.5) + 0.5) / (lmscale * 31.5);\n" \
		"	}\n" \
		"	if (UseLightmapOnly)\n" \
		"		result = vec4(0.5, 0.5, 0.5, 1.0);\n"

#define WORLD_FRAG_COMMON_TAIL \
		"	result *= lightmapColor;\n" \
		"	if (UseOverbright)\n" \
		"		result.rgb *= 2.0;\n" \
		"	if (UseGrass && GrassAmount > 0.0)\n" \
		"	{\n" \
		"		vec3 grassLightColor = lightmapColor.rgb;\n" \
		"		if (UseOverbright)\n" \
		"			grassLightColor *= 2.0;\n" \
		"		float grassLightBrightness = (grassLightColor.r + grassLightColor.g + grassLightColor.b) / 3.0;\n" \
		"		float grassLightFactor = clamp(grassLightBrightness * 1.5, 0.0, 1.0);\n" \
		"		float sheen = 0.0;\n" \
		"		float grass = GrassBlade(tc_tex.xy, vec2(48.0, 18.0), 0.0, sheen);\n" \
		"		grass += 0.65 * GrassBlade(tc_tex.xy + vec2(0.17, 0.41), vec2(72.0, 27.0), 19.7, sheen);\n" \
		"		grass = clamp(grass, 0.0, 1.0);\n" \
		"		float grassVar = GrassNoise(tc_tex.xy * 18.0 + GrassTime * 0.03);\n" \
		"		vec3 grassColor = mix(GrassBaseColor, GrassTipColor, grassVar);\n" \
		"		grassColor *= max(grassLightColor, vec3(0.05));\n" \
		"		grassColor *= 1.0 + vec3(0.30, 0.28, 0.15) * sheen;\n" \
		"		float grassAlpha = grass * GrassAmount * grassLightFactor;\n" \
		"		vec3 grassMix = mix(result.rgb * 0.65, grassColor, 0.75);\n" \
		"		result.rgb = mix(result.rgb, grassMix, grassAlpha);\n" \
		"	}\n" \
		"	if (UseCausticsTex)\n" \
		"	{\n" \
		"       float lightBrightness = (lightmapColor.r + lightmapColor.g + lightmapColor.b) / 3.0;\n" \
		"       float surfaceLightFactor = smoothstep(0.0, 0.35, lightBrightness);\n" \
		"       const float aberrationAmount = 0.0015;\n" \
		"       float causticsSpeed = 0.5;\n" \
		"       vec2 ctc = CausticsPos;\n" \
		"		vec2 causticsCoord = vec2(\n" \
		"			(ctc.x + sin(0.465 * (causticsSpeed * ClTime + ctc.y))) * -0.1234375,\n" \
		"			(ctc.y + sin(0.465 * (causticsSpeed * ClTime + ctc.x))) * -0.1234375\n" \
		"		);\n" \
		"       vec2 offsetR = vec2(aberrationAmount, 0.0);\n" \
		"       vec2 offsetB = vec2(-aberrationAmount, 0.0);\n" \
		"       float causticsR = texture2D(CausticsTex, causticsCoord + offsetR).r;\n" \
		"       float causticsG = texture2D(CausticsTex, causticsCoord).g;\n" \
		"       float causticsB = texture2D(CausticsTex, causticsCoord + offsetB).b;\n" \
		"       float causticsA = texture2D(CausticsTex, causticsCoord).a;\n" \
		"		vec4 caustics = vec4(causticsR, causticsG, causticsB, causticsA);\n" \
		"\n" \
		"       vec2 causticsCoord2 = vec2(\n" \
		"           (ctc.x + sin(0.395 * (causticsSpeed * ClTime - ctc.y))) * -0.093,\n" \
		"           (ctc.y + sin(0.475 * (causticsSpeed * ClTime - ctc.x))) * -0.093\n" \
		"       );\n" \
		"       vec3 c2 = texture2D(CausticsTex, causticsCoord2).rgb;\n" \
		"       vec3 causticsRGB = max(caustics.rgb, c2);\n" \
		"\n" \
		"       vec3 cn = cross(dFdx(EyePos), dFdy(EyePos));\n" \
		"       cn *= inversesqrt(max(dot(cn, cn), 1e-20));\n" \
		"       if (dot(cn, EyePos) > 0.0)\n" \
		"           cn = -cn;\n" \
		"       vec3 worldUp = CausticsWorldUp;\n" \
		"       float upness = dot(cn, worldUp);\n" \
		"       float facingFade = mix(0.35, 1.0, clamp(upness, 0.0, 1.0)) * smoothstep(-0.5, 0.0, upness);\n" \
		"       float distFade = 1.0 - smoothstep(1200.0, 2400.0, FogFragCoord);\n" \
		"       float finalCausticsOpacity = CausticsOpacity * 0.7 * surfaceLightFactor * facingFade * distFade;\n" \
		"       vec3 causticsMod = clamp((causticsRGB - 0.54) * 5.0, -1.0, 1.0) * finalCausticsOpacity;\n" \
		"       result.rgb *= (vec3(1.0) + max(causticsMod, 0.0)) / (vec3(1.0) - min(causticsMod, 0.0));\n" \
		"	}\n" \
		"\n" \
		"	if (UseFullbrightTex)\n" \
		"		result += texture2D(FullbrightTex, tc_tex.xy);\n" \
		"\n" \
		"	result = clamp(result, 0.0, 1.0);\n" \
		"	if (FogMode == 1 || gl_Fog.density > 0.0)\n" \
		"	{\n" \
		"		float fog = FogFactor(FogFragCoord);\n" \
		"		fog = clamp(fog, 0.0, 1.0);\n" \
		"		result = mix(gl_Fog.color, result, fog);\n" \
		"	}\n" \
		"	if (!UseLightmapBanding)\n" \
		"	{\n" \
		"		vec3 dither = vec3(FogDither());\n" \
		"		if (UseTexturelessDither)\n" \
		"			dither += vec3(TexturelessDither() * (0.35 / 255.0));\n" \
		"		result.rgb = clamp(result.rgb + dither, 0.0, 1.0);\n" \
		"	}\n" \
		"	result.a = Alpha;\n" \
		"	gl_FragColor = result;\n" \
		"}\n"

	const GLchar *fragSource =
		WORLD_FRAG_COMMON_HEAD
		"	if (UseAlphaTest && (result.a < 0.666))\n"
		"		discard;\n"
		WORLD_FRAG_COMMON_TAIL;

	const GLchar *fragSourceOpaque =
		WORLD_FRAG_COMMON_HEAD
		WORLD_FRAG_COMMON_TAIL;

#undef WORLD_FRAG_COMMON_HEAD
#undef WORLD_FRAG_COMMON_TAIL
#undef LIGHTMAP_VERTEX_GLSL
#undef LIGHTMAP_EXTRA4_GLSL

	GLWorld_DeleteShaderPrograms();

	if (!gl_glsl_alias_able)
		return;

	/* Compile each distinct world shader once and submit all link requests
	 * together so the GL driver can compile/link them in parallel. */
	r_world_pending.world_vs = GL_CompileShaderNoCheck (GL_VERTEX_SHADER, vertSource);
	r_world_pending.world_fs = GL_CompileShaderNoCheck (GL_FRAGMENT_SHADER, fragSource);
	r_world_pending.world_opaque_fs = GL_CompileShaderNoCheck (GL_FRAGMENT_SHADER, fragSourceOpaque);

	r_world_pending.world_prog = GL_LinkProgramNoCheck (r_world_pending.world_vs,
		r_world_pending.world_fs, sizeof(bindings)/sizeof(bindings[0]), bindings);
	r_world_pending.world_opaque_prog = GL_LinkProgramNoCheck (r_world_pending.world_vs,
		r_world_pending.world_opaque_fs, sizeof(bindings)/sizeof(bindings[0]), bindings);

	if (gl_bmodel_instancing_able)
	{
		r_world_pending.world_inst_vs = GL_CompileShaderNoCheck (GL_VERTEX_SHADER, vertSourceInstanced);
		r_world_pending.world_inst_prog = GL_LinkProgramNoCheck (r_world_pending.world_inst_vs,
			r_world_pending.world_fs, sizeof(instancedBindings)/sizeof(instancedBindings[0]), instancedBindings);
	}

	GLWater_BeginCreateShaders ();
}

void GLWorld_FinishCreateShaders (void)
{
	if (!gl_glsl_alias_able)
		return;

	if (r_world_pending.world_prog)
	{
		r_world_program = GL_FinishProgram (r_world_pending.world_prog,
			r_world_pending.world_vs, r_world_pending.world_fs);
		r_world_pending.world_prog = 0;
	}

	if (r_world_program != 0)
	{
		// get uniform locations
		texLoc = GL_GetUniformLocation (&r_world_program, "Tex");
		LMTexLoc = GL_GetUniformLocation (&r_world_program, "LMTex");
		fullbrightTexLoc = GL_GetUniformLocation (&r_world_program, "FullbrightTex");
		causticsTexLoc = GL_GetUniformLocation(&r_world_program, "CausticsTex"); // woods #caustics
		useFullbrightTexLoc = GL_GetUniformLocation (&r_world_program, "UseFullbrightTex");
		useOverbrightLoc = GL_GetUniformLocation (&r_world_program, "UseOverbright");
		useAlphaTestLoc = GL_GetUniformLocation (&r_world_program, "UseAlphaTest");
		useCausticsTexLoc = GL_GetUniformLocation(&r_world_program, "UseCausticsTex"); // woods #caustics
		useGrassLoc = GL_GetUniformLocation (&r_world_program, "UseGrass"); // woods #grass
		useLightmapWideLoc = GL_GetUniformLocation (&r_world_program, "UseLightmapWide");
		useLightmapOnlyLoc = GL_GetUniformLocation (&r_world_program, "UseLightmapOnly");
		useLightmapExtra4Loc = GL_GetUniformLocation (&r_world_program, "UseLightmapExtra4");
		lightmapTexelSizeLoc = GL_GetUniformLocation (&r_world_program, "LightmapTexelSize");
		useTexturelessDitherLoc = GL_GetUniformLocation (&r_world_program, "UseTexturelessDither");
		useLightmapBandingLoc = GL_GetUniformLocation (&r_world_program, "UseLightmapBanding");
		alphaLoc = GL_GetUniformLocation (&r_world_program, "Alpha");
		clTimeLoc = GL_GetUniformLocation(&r_world_program, "ClTime"); // woods #caustics
		causticsOpacityLoc = GL_GetUniformLocation(&r_world_program, "CausticsOpacity"); // woods #caustics
		causticsPlaneSLoc = GL_GetUniformLocation(&r_world_program, "CausticsPlaneS"); // woods #caustics
		causticsPlaneTLoc = GL_GetUniformLocation(&r_world_program, "CausticsPlaneT"); // woods #caustics
		causticsWorldUpLoc = GL_GetUniformLocation(&r_world_program, "CausticsWorldUp"); // woods #caustics
		grassAmountLoc = GL_GetUniformLocation (&r_world_program, "GrassAmount"); // woods #grass
		grassTimeLoc = GL_GetUniformLocation (&r_world_program, "GrassTime"); // woods #grass
		grassBaseColorLoc = GL_GetUniformLocation (&r_world_program, "GrassBaseColor"); // woods #grass
		grassTipColorLoc = GL_GetUniformLocation (&r_world_program, "GrassTipColor"); // woods #grass
		grassMovementLoc = GL_GetUniformLocation (&r_world_program, "GrassMovement"); // woods #grass
		grassGustScaleLoc = GL_GetUniformLocation (&r_world_program, "GrassGustScale"); // woods #grass
		fogModeLoc = GL_GetUniformLocation (&r_world_program, "FogMode");

		GL_UseProgramFunc (r_world_program);
		GL_Uniform1iFunc (texLoc, 0);
		GL_Uniform1iFunc (LMTexLoc, 1);
		GL_Uniform1iFunc (fullbrightTexLoc, 2);
		GL_Uniform1iFunc (causticsTexLoc, 3);
		GL_Uniform1iFunc (useGrassLoc, 0);
		GL_Uniform1fFunc (grassGustScaleLoc, R_GrassGustScale());
		R_SetGrassColorUniforms(NULL);
		GL_UseProgramFunc (0);
	}

	if (r_world_pending.world_opaque_prog)
	{
		r_world_opaque_program = GL_FinishProgram (r_world_pending.world_opaque_prog,
			r_world_pending.world_vs, r_world_pending.world_opaque_fs);
		r_world_pending.world_opaque_prog = 0;
	}
	if (r_world_opaque_program != 0)
	{
		vec3_t gbase, gtip;

		opaqueTexLoc = GL_GetUniformLocation (&r_world_opaque_program, "Tex");
		opaqueLMTexLoc = GL_GetUniformLocation (&r_world_opaque_program, "LMTex");
		opaqueFullbrightTexLoc = GL_GetUniformLocation (&r_world_opaque_program, "FullbrightTex");
		opaqueCausticsTexLoc = GL_GetUniformLocation (&r_world_opaque_program, "CausticsTex");
		opaqueUseFullbrightTexLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseFullbrightTex");
		opaqueUseOverbrightLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseOverbright");
		opaqueUseCausticsTexLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseCausticsTex");
		opaqueUseGrassLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseGrass");
		opaqueUseLightmapWideLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseLightmapWide");
		opaqueUseLightmapOnlyLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseLightmapOnly");
		opaqueUseLightmapExtra4Loc = GL_GetUniformLocation (&r_world_opaque_program, "UseLightmapExtra4");
		opaqueLightmapTexelSizeLoc = GL_GetUniformLocation (&r_world_opaque_program, "LightmapTexelSize");
		opaqueUseTexturelessDitherLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseTexturelessDither");
		opaqueUseLightmapBandingLoc = GL_GetUniformLocation (&r_world_opaque_program, "UseLightmapBanding");
		opaqueAlphaLoc = GL_GetUniformLocation (&r_world_opaque_program, "Alpha");
		opaqueClTimeLoc = GL_GetUniformLocation (&r_world_opaque_program, "ClTime");
		opaqueCausticsOpacityLoc = GL_GetUniformLocation (&r_world_opaque_program, "CausticsOpacity");
		opaqueCausticsPlaneSLoc = GL_GetUniformLocation (&r_world_opaque_program, "CausticsPlaneS");
		opaqueCausticsPlaneTLoc = GL_GetUniformLocation (&r_world_opaque_program, "CausticsPlaneT");
		opaqueCausticsWorldUpLoc = GL_GetUniformLocation (&r_world_opaque_program, "CausticsWorldUp");
		opaqueGrassAmountLoc = GL_GetUniformLocation (&r_world_opaque_program, "GrassAmount");
		opaqueGrassTimeLoc = GL_GetUniformLocation (&r_world_opaque_program, "GrassTime");
		opaqueGrassBaseColorLoc = GL_GetUniformLocation (&r_world_opaque_program, "GrassBaseColor");
		opaqueGrassTipColorLoc = GL_GetUniformLocation (&r_world_opaque_program, "GrassTipColor");
		opaqueGrassMovementLoc = GL_GetUniformLocation (&r_world_opaque_program, "GrassMovement");
		opaqueGrassGustScaleLoc = GL_GetUniformLocation (&r_world_opaque_program, "GrassGustScale");
		opaqueFogModeLoc = GL_GetUniformLocation (&r_world_opaque_program, "FogMode");

		GL_UseProgramFunc (r_world_opaque_program);
		GL_Uniform1iFunc (opaqueTexLoc, 0);
		GL_Uniform1iFunc (opaqueLMTexLoc, 1);
		GL_Uniform1iFunc (opaqueFullbrightTexLoc, 2);
		GL_Uniform1iFunc (opaqueCausticsTexLoc, 3);
		GL_Uniform1iFunc (opaqueUseGrassLoc, 0);
		GL_Uniform1fFunc (opaqueGrassGustScaleLoc, R_GrassGustScale());
		R_TextureGrassBladeColors (NULL, gbase, gtip);
		if (opaqueGrassBaseColorLoc != -1)
			GL_Uniform3fFunc (opaqueGrassBaseColorLoc, gbase[0], gbase[1], gbase[2]);
		if (opaqueGrassTipColorLoc != -1)
			GL_Uniform3fFunc (opaqueGrassTipColorLoc, gtip[0], gtip[1], gtip[2]);
		GL_UseProgramFunc (0);
	}

	if (r_world_pending.world_inst_prog)
	{
		r_world_instanced_program = GL_FinishProgram (r_world_pending.world_inst_prog,
			r_world_pending.world_inst_vs, r_world_pending.world_fs);
		r_world_pending.world_inst_prog = 0;
	}
	if (r_world_instanced_program != 0)
	{
		instTexLoc = GL_GetUniformLocation (&r_world_instanced_program, "Tex");
		instLMTexLoc = GL_GetUniformLocation (&r_world_instanced_program, "LMTex");
		instFullbrightTexLoc = GL_GetUniformLocation (&r_world_instanced_program, "FullbrightTex");
		instCausticsTexLoc = GL_GetUniformLocation(&r_world_instanced_program, "CausticsTex"); // woods #caustics
		instUseFullbrightTexLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseFullbrightTex");
		instUseOverbrightLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseOverbright");
		instUseAlphaTestLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseAlphaTest");
		instUseCausticsTexLoc = GL_GetUniformLocation(&r_world_instanced_program, "UseCausticsTex"); // woods #caustics
		instUseGrassLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseGrass"); // woods #grass
		instUseLightmapWideLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseLightmapWide");
		instUseLightmapOnlyLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseLightmapOnly");
		instUseLightmapExtra4Loc = GL_GetUniformLocation (&r_world_instanced_program, "UseLightmapExtra4");
		instLightmapTexelSizeLoc = GL_GetUniformLocation (&r_world_instanced_program, "LightmapTexelSize");
		instUseTexturelessDitherLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseTexturelessDither");
		instUseLightmapBandingLoc = GL_GetUniformLocation (&r_world_instanced_program, "UseLightmapBanding");
		instAlphaLoc = GL_GetUniformLocation (&r_world_instanced_program, "Alpha");
		instClTimeLoc = GL_GetUniformLocation(&r_world_instanced_program, "ClTime"); // woods #caustics
		instCausticsOpacityLoc = GL_GetUniformLocation(&r_world_instanced_program, "CausticsOpacity"); // woods #caustics
		instCausticsPlaneSLoc = GL_GetUniformLocation(&r_world_instanced_program, "CausticsPlaneS"); // woods #caustics
		instCausticsPlaneTLoc = GL_GetUniformLocation(&r_world_instanced_program, "CausticsPlaneT"); // woods #caustics
		instCausticsWorldUpLoc = GL_GetUniformLocation(&r_world_instanced_program, "CausticsWorldUp"); // woods #caustics
		instGrassAmountLoc = GL_GetUniformLocation (&r_world_instanced_program, "GrassAmount"); // woods #grass
		instGrassTimeLoc = GL_GetUniformLocation (&r_world_instanced_program, "GrassTime"); // woods #grass
		instGrassBaseColorLoc = GL_GetUniformLocation (&r_world_instanced_program, "GrassBaseColor"); // woods #grass
		instGrassTipColorLoc = GL_GetUniformLocation (&r_world_instanced_program, "GrassTipColor"); // woods #grass
		instGrassMovementLoc = GL_GetUniformLocation (&r_world_instanced_program, "GrassMovement"); // woods #grass
		instGrassGustScaleLoc = GL_GetUniformLocation (&r_world_instanced_program, "GrassGustScale"); // woods #grass
		instFogModeLoc = GL_GetUniformLocation (&r_world_instanced_program, "FogMode");

		GL_UseProgramFunc (r_world_instanced_program);
		GL_Uniform1iFunc (instTexLoc, 0);
		GL_Uniform1iFunc (instLMTexLoc, 1);
		GL_Uniform1iFunc (instFullbrightTexLoc, 2);
		GL_Uniform1iFunc (instCausticsTexLoc, 3);
		GL_Uniform1iFunc (instUseGrassLoc, 0);
		GL_Uniform1fFunc (instGrassGustScaleLoc, R_GrassGustScale());
		GL_Uniform3fFunc (instGrassBaseColorLoc, 0.18f, 0.32f, 0.09f);
		GL_Uniform3fFunc (instGrassTipColorLoc, 0.55f, 0.74f, 0.28f);
		GL_UseProgramFunc (0);
	}

	if (r_world_pending.world_vs) { GL_DeleteShaderFunc (r_world_pending.world_vs); r_world_pending.world_vs = 0; }
	if (r_world_pending.world_fs) { GL_DeleteShaderFunc (r_world_pending.world_fs); r_world_pending.world_fs = 0; }
	if (r_world_pending.world_opaque_fs) { GL_DeleteShaderFunc (r_world_pending.world_opaque_fs); r_world_pending.world_opaque_fs = 0; }
	if (r_world_pending.world_inst_vs) { GL_DeleteShaderFunc (r_world_pending.world_inst_vs); r_world_pending.world_inst_vs = 0; }

	GLWater_FinishCreateShaders ();
}

void GLWorld_CreateShaders (void)
{
	GLWorld_BeginCreateShaders ();
	GLWorld_FinishCreateShaders ();
}

void GLWorld_WarmMapShaders (void)
{
	extern cvar_t r_fastsky, r_shadows;
	qboolean need_litwater = false;
	qboolean need_fastsky = false;
	qboolean need_grass = false;
	qboolean need_shadowinst = false;
	int pass, i;

	if (!gl_glsl_able)
		return;

	if (r_fastsky.value != 0.0f && !r_water[3].program && !r_water_attempted[3])
		need_fastsky = true;

	if (!r_water[1].program && !r_water_attempted[1])
	{
		for (pass = 0; pass < 2 && !need_litwater; pass++)
		for (i = 1; i < MAX_MODELS; i++)
		{
			qmodel_t *m = pass ? cl.model_precache_csqc[i] : cl.model_precache[i];
			if (m && !m->needload && m->type == mod_brush && m->haslitwater)
			{
				need_litwater = true;
				break;
			}
		}
	}

	if (R_GrassEnabled () && R_GrassSettings ()->blades >= 2.0f &&
		!r_grass_program && !r_grass_shader_attempted)
		need_grass = true;

	if (r_shadows.value > 0.0f && gl_bmodel_instancing.value && gl_bmodel_instancing_able &&
		r_shadows_buffered.value && !r_brush_shadow_inst_program && !r_brush_shadow_inst_attempted)
		need_shadowinst = true;

	if (need_litwater)
		GLWater_SubmitMode (1);
	if (need_fastsky)
		GLWater_SubmitMode (3);
	if (need_litwater)
		GLWater_FinishMode (1);
	if (need_fastsky)
		GLWater_FinishMode (3);
	if (need_grass)
		GLGrass_EnsureShaders ();
	if (need_shadowinst)
		GLWorld_EnsureShadowInstShader ();
}

/*
================
R_DrawTextureChains_GLSL -- ericw

Draw lightmapped surfaces with fulbrights in one pass, using VBO.
Requires 3 TMUs, OpenGL 2.0
================
*/
void R_DrawTextureChains_GLSL (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	const float	entalpha = (ent != NULL) ?
			 ENTALPHA_DECODE(ent->alpha) : 1.0f;
	const int	overbright = !!gl_overbright.value;
	const int wide10bits = (gl_lightmap_format == GL_RGB10_A2);

	int			i;
	msurface_t	*s;
	texture_t	*t;
	texture_t	*animt;
	//qboolean	bound; //removed this cos it was pointless anyway
	int		lastlightmap;
	gltexture_t	*fullbright = NULL;
	const unsigned int enteffects = (ent != NULL) ? ent->effects : 0;

// enable blending / disable depth writes
	if (enteffects & EF_ADDITIVE)
	{
		glDepthMask (GL_FALSE);
		glBlendFunc (GL_SRC_ALPHA, GL_ONE);
		glEnable (GL_BLEND);
	}
	else if (entalpha < 1)
	{
		glDepthMask (GL_FALSE);
		glEnable (GL_BLEND);
	}

	GL_UseProgramFunc (r_world_program);

// Bind the buffers
	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0); // indices come from client memory!

	GL_EnableVertexAttribArrayFunc (vertAttrIndex);
	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);

	GL_VertexAttribPointerFunc (vertAttrIndex,      3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float *)0));
	GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(3 * sizeof(float)));
	GL_VertexAttribPointerFunc (LMCoordsAttrIndex,  2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(5 * sizeof(float)));
	R_SetupLightmapBoundsAttrib ();

// set uniforms
	GL_Uniform1iFunc (texLoc, 0);
	GL_Uniform1iFunc (LMTexLoc, 1);
	GL_Uniform1iFunc (fullbrightTexLoc, 2);
	GL_Uniform1iFunc(causticsTexLoc, 3); // woods #caustics
	GL_Uniform1iFunc (useFullbrightTexLoc, 0);
	GL_Uniform1iFunc (useOverbrightLoc, overbright);
	GL_Uniform1iFunc(useCausticsTexLoc, 0); // woods #caustics
	GL_Uniform1iFunc (useGrassLoc, 0); // woods #grass
	GL_Uniform1iFunc (useAlphaTestLoc, 0);
	GL_Uniform1iFunc (useLightmapWideLoc, wide10bits);
	GL_Uniform1iFunc (useLightmapOnlyLoc, 0);
	R_SetLightmapExtra4Uniforms (useLightmapExtra4Loc, lightmapTexelSizeLoc);
	R_SetTexturelessDitherUniform (useTexturelessDitherLoc);
	R_SetLightmapBandingUniform (useLightmapBandingLoc);
	GL_Uniform1fFunc (alphaLoc, entalpha);
	GL_Uniform1fFunc(clTimeLoc, cl.time); // woods #caustics
	R_SetCausticsProjection (causticsPlaneSLoc, causticsPlaneTLoc, causticsWorldUpLoc); // woods #caustics
	GL_Uniform1fFunc(causticsOpacityLoc, gl_caustics.value); // woods #caustics
	GL_Uniform1fFunc (grassAmountLoc, R_GrassAmount()); // woods #grass
	GL_Uniform1fFunc (grassTimeLoc, R_GrassAnimTime()); // woods #grass
	GL_Uniform1fFunc (grassMovementLoc, R_GrassMovement()); // woods #grass
	GL_Uniform1fFunc (grassGustScaleLoc, R_GrassGustScale()); // woods #grass
	GL_Uniform1iFunc (fogModeLoc, Fog_GetMode());

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || t->texturechains[chain]->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE))
			continue;

		animt = R_TextureAnimation(t, ent != NULL ? ent->frame : 0);

	// Enable/disable TMU 2 (fullbrights)
	// FIXME: Move below to where we bind GL_TEXTURE0
		if (gl_fullbrights.value && (fullbright = animt->fullbright))
		{
			GL_SelectTexture (GL_TEXTURE2);
			GL_Bind (fullbright);
			GL_Uniform1iFunc (useFullbrightTexLoc, 1);
		}
		else
			GL_Uniform1iFunc (useFullbrightTexLoc, 0);

		R_ClearBatch ();

		//bind the appropriate diffuse
		GL_SelectTexture (GL_TEXTURE0);
		GL_Bind (animt->gltexture);
		if (R_TextureUsesSurfaceGrass(t) && R_GrassEntityAllowsGrass(ent))
		{
			GL_Uniform1iFunc (useGrassLoc, 1); // woods #grass
			R_SetGrassColorUniforms(animt); // woods #grass
		}
		else
			GL_Uniform1iFunc (useGrassLoc, 0); // woods #grass
		if (t->texturechains[chain]->flags & SURF_DRAWFENCE)
			GL_Uniform1iFunc (useAlphaTestLoc, 1); // Flip alpha test back on

		GL_SelectTexture (GL_TEXTURE1);
		lastlightmap = -1;	//we're checking anyway, so w/e

		int underwater = 0;

		for (underwater = 0; underwater < 2; underwater++)
		{
			for (s = t->texturechains[chain]; s; s = s->texturechain)
			{
				if ((!underwater && !(s->flags & SURF_UNDERWATER)) || (underwater && (s->flags & SURF_UNDERWATER)))
				{
					if (s->lightmaptexturenum != lastlightmap)
						R_FlushBatch(underwater ? UNDER_WATER : ABOVE_WATER);

					GL_SelectTexture(GL_TEXTURE1);
					GL_Bind (lightmaps[s->lightmaptexturenum].texture);
					lastlightmap = s->lightmaptexturenum;
					R_BatchSurface(s, underwater ? UNDER_WATER : ABOVE_WATER);

					rs_brushpasses++;
				}
			}

			R_FlushBatch(underwater ? UNDER_WATER : ABOVE_WATER);
		}


		if (t->texturechains[chain]->flags & SURF_DRAWFENCE)
			GL_Uniform1iFunc (useAlphaTestLoc, 0); // Flip alpha test back off
	}

	// clean up
	GL_DisableVertexAttribArrayFunc (vertAttrIndex);
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);

	GL_UseProgramFunc (0);
	GL_SelectTexture (GL_TEXTURE0);

	if (enteffects & EF_ADDITIVE)
	{
		glDepthMask (GL_TRUE);
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);	//our normal alpha setting.
		glDisable (GL_BLEND);
	}
	else if (entalpha < 1)
	{
		glDepthMask (GL_TRUE);
		glDisable (GL_BLEND);
	}
}

/*
================
R_DrawLightmapChains_GLSL -- ericw
================
*/
void R_DrawLightmapChains_GLSL(qmodel_t* model, entity_t* ent, texchain_t chain)
{
	const int	overbright = !!gl_overbright.value;
	const int wide10bits = (gl_lightmap_format == GL_RGB10_A2);

	int			i;
	msurface_t* s;
	texture_t* t;
	int		lastlightmap;

	GL_UseProgramFunc(r_world_program);

	// Bind the buffers
	GL_BindBuffer(GL_ARRAY_BUFFER, gl_bmodel_vbo);
	GL_BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0); // indices come from client memory!

	GL_EnableVertexAttribArrayFunc(vertAttrIndex);
	GL_EnableVertexAttribArrayFunc(texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc(LMCoordsAttrIndex);

	GL_VertexAttribPointerFunc(vertAttrIndex, 3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float*)0));
	GL_VertexAttribPointerFunc(texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float*)0) + 3);
	GL_VertexAttribPointerFunc(LMCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float*)0) + 5);
	R_SetupLightmapBoundsAttrib ();

	// set uniforms
	GL_Uniform1iFunc(texLoc, 0);
	GL_Uniform1iFunc(LMTexLoc, 1);
	GL_Uniform1iFunc(fullbrightTexLoc, 2);
	GL_Uniform1iFunc(useFullbrightTexLoc, 0);
	GL_Uniform1iFunc(useOverbrightLoc, overbright);
	GL_Uniform1iFunc(useAlphaTestLoc, 0);
	GL_Uniform1iFunc(useCausticsTexLoc, 0);
	GL_Uniform1iFunc(useGrassLoc, 0); // woods #grass
	GL_Uniform1iFunc(useLightmapWideLoc, wide10bits);
	GL_Uniform1fFunc(alphaLoc, 1.0f);
	GL_Uniform1iFunc(useFullbrightTexLoc, 0);
	GL_Uniform1iFunc(useLightmapOnlyLoc, 1);
	R_SetLightmapExtra4Uniforms (useLightmapExtra4Loc, lightmapTexelSizeLoc);
	R_SetTexturelessDitherUniform (useTexturelessDitherLoc);
	R_SetLightmapBandingUniform (useLightmapBandingLoc);
	GL_Uniform1iFunc(fogModeLoc, Fog_GetMode());

	R_ClearBatch();
	lastlightmap = -1;

	for (i=0 ; i<R_ChainTextureCount (model) ; i++)
	{
		t = R_ChainTexture (model, i);

		if (!t || !t->texturechains[chain] || t->texturechains[chain]->flags & (SURF_DRAWTILED | SURF_NOTEXTURE))
			continue;

		if (t->texturechains[chain]->texinfo->flags & TEX_SPECIAL)
			continue; // unlit water

		for (s = t->texturechains[chain]; s; s = s->texturechain)
		{
			if (s->lightmaptexturenum < 0)
				continue;

			if (s->lightmaptexturenum != lastlightmap)
			{
				R_FlushBatch(ABOVE_WATER);

				GL_SelectTexture(GL_TEXTURE1);
				GL_Bind(lightmaps[s->lightmaptexturenum].texture);
				lastlightmap = s->lightmaptexturenum;
			}
			R_BatchSurface(s, ABOVE_WATER);

			rs_brushpasses++;
		}
	}

	R_FlushBatch(ABOVE_WATER);

	// clean up
	GL_DisableVertexAttribArrayFunc(vertAttrIndex);
	GL_DisableVertexAttribArrayFunc(texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc(LMCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc(LMBoundsAttrIndex);

	GL_UseProgramFunc(0);
	GL_SelectTexture(GL_TEXTURE0);
}

/*
=============
R_DrawTextureChains_LiquidOnly

A brush entity whose visible surfaces are all liquid gives R_DrawTextureChains
nothing to draw, yet in the normal GLSL path it still sets up and tears down the
world program, attributes and uniforms for every such entity (maps with
hundreds of translucent liquid brushes pay that per frame). Keep only its
lasting effects -- the lightmap upload the liquid pass relies on, and the
transparency blend function -- and return false where it may draw more.
=============
*/
qboolean R_DrawTextureChains_LiquidOnly (entity_t *ent)
{
	float entalpha = ENTALPHA_DECODE(ent->alpha);

	if (r_drawflat_cheatsafe || r_fullbright_cheatsafe || r_lightmap_cheatsafe || !r_world_program)
		return false;
	if (ent->effects & EF_ADDITIVE)
		return false;
	R_UploadLightmaps ();
	R_BeginTransparentDrawing (entalpha);
	R_EndTransparentDrawing (entalpha);
	return true;
}

/*
=============
R_DrawWorld -- johnfitz -- rewritten
=============
*/
void R_DrawTextureChains (qmodel_t *model, entity_t *ent, texchain_t chain)
{
	float entalpha;
	
	if (ent != NULL)
		entalpha = ENTALPHA_DECODE(ent->alpha);
	else
		entalpha = 1;

	R_UploadLightmaps ();

	if (r_drawflat_cheatsafe)
	{
		glDisable (GL_TEXTURE_2D);
		R_DrawTextureChains_Drawflat (model, chain);
		glEnable (GL_TEXTURE_2D);
		return;
	}

	if (r_fullbright_cheatsafe)
	{
		R_BeginTransparentDrawing (entalpha);
		R_DrawTextureChains_TextureOnly (model, ent, chain);
		R_EndTransparentDrawing (entalpha);
		goto fullbrights;
	}

	if (r_lightmap_cheatsafe)
	{
		if (r_world_program != 0)
		{
			R_DrawLightmapChains_GLSL(model, ent, chain);
			return;
		}

		if (!gl_overbright.value)
		{
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
			glColor3f(0.5, 0.5, 0.5);
		}
		R_DrawLightmapChains ();
		if (!gl_overbright.value)
		{
			glColor3f(1,1,1);
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		}
		R_DrawTextureChains_White (model, chain);
		return;
	}

	R_BeginTransparentDrawing (entalpha);

	R_DrawTextureChains_NoTexture (model, chain);

	// OpenGL 2 fast path
	if (r_world_program != 0)
	{
		R_EndTransparentDrawing (entalpha);
		
		R_DrawTextureChains_GLSL (model, ent, chain);
		if (chain != chain_world)
			R_DrawGrassBlades(model, ent, chain);
		return;
	}

	if (gl_overbright.value)
	{
		if (gl_texture_env_combine && gl_mtexable) //case 1: texture and lightmap in one pass, overbright using texture combiners
		{
			GL_EnableMultitexture ();
			glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
			glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_MODULATE);
			glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_PREVIOUS_EXT);
			glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_TEXTURE);
			glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 2.0f);
			GL_DisableMultitexture ();
			R_DrawTextureChains_Multitexture (model, ent, chain);
			GL_EnableMultitexture ();
			glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 1.0f);
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
			GL_DisableMultitexture ();
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		}
		else if (entalpha < 1) //case 2: can't do multipass if entity has alpha, so just draw the texture
		{
			R_DrawTextureChains_TextureOnly (model, ent, chain);
		}
		else //case 3: texture in one pass, lightmap in second pass using 2x modulation blend func, fog in third pass
		{
			//to make fog work with multipass lightmapping, need to do one pass
			//with no fog, one modulate pass with black fog, and one additive
			//pass with black geometry and normal fog
			Fog_DisableGFog ();
			R_DrawTextureChains_TextureOnly (model, ent, chain);
			Fog_EnableGFog ();
			glDepthMask (GL_FALSE);
			glEnable (GL_BLEND);
			glBlendFunc (GL_DST_COLOR, GL_SRC_COLOR); //2x modulate
			Fog_StartAdditive ();
			R_DrawLightmapChains ();
			Fog_StopAdditive ();
			if (Fog_GetDensity() > 0)
			{
				glBlendFunc(GL_ONE, GL_ONE); //add
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				glColor3f(0,0,0);
				R_DrawTextureChains_TextureOnly (model, ent, chain);
				glColor3f(1,1,1);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
			}
			glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			glDisable (GL_BLEND);
			glDepthMask (GL_TRUE);
		}
	}
	else
	{
		if (gl_mtexable) //case 4: texture and lightmap in one pass, regular modulation
		{
			GL_EnableMultitexture ();
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
			GL_DisableMultitexture ();
			R_DrawTextureChains_Multitexture (model, ent, chain);
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		}
		else if (entalpha < 1) //case 5: can't do multipass if entity has alpha, so just draw the texture
		{
			R_DrawTextureChains_TextureOnly (model, ent, chain);
		}
		else //case 6: texture in one pass, lightmap in a second pass, fog in third pass
		{
			//to make fog work with multipass lightmapping, need to do one pass
			//with no fog, one modulate pass with black fog, and one additive
			//pass with black geometry and normal fog
			Fog_DisableGFog ();
			R_DrawTextureChains_TextureOnly (model, ent, chain);
			Fog_EnableGFog ();
			glDepthMask (GL_FALSE);
			glEnable (GL_BLEND);
			glBlendFunc(GL_ZERO, GL_SRC_COLOR); //modulate
			Fog_StartAdditive ();
			R_DrawLightmapChains ();
			Fog_StopAdditive ();
			if (Fog_GetDensity() > 0)
			{
				glBlendFunc(GL_ONE, GL_ONE); //add
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				glColor3f(0,0,0);
				R_DrawTextureChains_TextureOnly (model, ent, chain);
				glColor3f(1,1,1);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
			}
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			glDisable (GL_BLEND);
			glDepthMask (GL_TRUE);
		}
	}

	R_EndTransparentDrawing (entalpha);

fullbrights:
	if (gl_fullbrights.value)
	{
		glDepthMask (GL_FALSE);
		glEnable (GL_BLEND);
		glBlendFunc (GL_ONE, GL_ONE);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glColor3f (entalpha, entalpha, entalpha);
		Fog_StartAdditive ();
		R_DrawTextureChains_Glow (model, ent, chain);
		Fog_StopAdditive ();
		glColor3f (1, 1, 1);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDisable (GL_BLEND);
		glDepthMask (GL_TRUE);
	}

	if (chain != chain_world)
		R_DrawGrassBlades(model, ent, chain);
}

/*
=============
R_DrawWorld -- ericw -- moved from R_DrawTextureChains, which is no longer specific to the world.
=============
*/
void R_DrawWorld (void)
{
	if (!r_drawworld_cheatsafe)
		return;

#ifndef SDL_THREADS_DISABLED
	if (gl_vbo_able && gl_bmodel_vbo && RSceneCache_WillDraw())
	{
		R_UploadLightmaps ();
		RSceneCache_Draw(false);
		R_DrawGrassBlades(cl.worldmodel, NULL, chain_world);
		return;
	}
#endif
	R_DrawTextureChains (cl.worldmodel, NULL, chain_world);
#ifndef SDL_THREADS_DISABLED
	if (gl_vbo_able && gl_bmodel_vbo)
		RSceneCache_Draw(false);
#endif
	R_DrawGrassBlades(cl.worldmodel, NULL, chain_world);
}

/*
=============
R_DrawWorld_Water -- ericw -- moved from R_DrawTextureChains_Water, which is no longer specific to the world.
=============
*/
void R_DrawWorld_Water (void)
{
	if (!r_drawworld_cheatsafe)
		return;

#ifndef SDL_THREADS_DISABLED
	if (gl_vbo_able && gl_bmodel_vbo && RSceneCache_WillDraw())
	{
		if (!r_teleport_view && RSceneCache_HasTeleportChains())
			R_DrawTextureChains_Water (cl.worldmodel, NULL, chain_world);
		RSceneCache_Draw(true);
		return;
	}
#endif
	R_DrawTextureChains_Water (cl.worldmodel, NULL, chain_world);
#ifndef SDL_THREADS_DISABLED
	if (gl_vbo_able && gl_bmodel_vbo)
		RSceneCache_Draw(true);
#endif
}

/*
=============
R_DrawWorld_ShowTris -- ericw -- moved from R_DrawTextureChains_ShowTris, which is no longer specific to the world.
=============
*/
void R_DrawWorld_ShowTris (void)
{
	if (!r_drawworld_cheatsafe)
		return;

	R_DrawTextureChains_ShowTris (cl.worldmodel, chain_world);
}



#ifndef SDL_THREADS_DISABLED
/*
================
Scenecache stuff -- spike
Uses a worker thread to build an index buffer that can be thrown at the gpu.
Ignores frustum checks - the gpu can generally cull this faster than the main thread anyway.
Forces fatpvs on, to invisible walls popin/stutter.
Doesn't walk any leafs (per-frame), so can't use efrags. We instead just do a pvs check on each individually (should at least avoid poisoning the cache).

woods -- added #caustics support

================
*/
#define RSCENECACHE_TEX_WORLD	1
#define RSCENECACHE_TEX_WATER	2
#define RSCENECACHE_TEX_SKY		4
#define RSCENECACHE_TEX_WATER_NONTELE	8
#define RSCENECACHE_TEX_WATER_CACHED	16

enum rscenecachestatus_e
{
	SCS_BUILDING,
	SCS_COMPUTED,
	SCS_FINISHED,
	SCS_DISCARDED,
};

#define RSCENECACHE_MAX_SPATIAL_CELLS 64

typedef struct rscenecache_cellrange_s
{
	unsigned int first_idx;
	unsigned int num_idx;
	unsigned int num_polys;
	byte cell;
	vec3_t mins;
	vec3_t maxs;
} rscenecache_cellrange_t;

static struct
{	//I'm tagging things as commented-volatile to mark the things that we depend upon before the sdl lock/unlock/wait calls.
	SDL_Thread *thread;
	SDL_Mutex *mutex;
	SDL_Condition *wt_cond;
	SDL_Condition *rt_cond;

	/*volatile*/ qboolean die;
	/*volatile*/ struct rscenecache_s *processing;
	SDL_AtomicInt processed;	//lightmaps need updating

	// woods #scenecachedlights -- lightweight per-frame worker job that patches
	// dlight lightmaps in place so active dlights don't force full cache rebuilds.
	struct
	{
		/*volatile*/ struct rscenecache_s *cache;	//job target; non-NULL while queued/running. worker owns the fields below while set.
		dlight_t dlights[countof(cl_dlights)];
		double time;
		int framecount;
		//tb -- also refresh lightstyle-driven lightmaps in this job. A lightstyle
		//tick used to invalidate the whole cache, so the worker regenerated every
		//index batch and the main thread re-uploaded the entire EBO, ~10x a second,
		//to produce byte-identical geometry. Geometry cannot depend on lightstyle
		//brightness, so only the lightmap texels need refreshing.
		qboolean styles;
		//Which surfaces that sweep may touch: the union of every live cache's
		//visited set, built on the main thread. Sweeping the whole world instead
		//was correct but relit ~2x the surfaces the old rebuild did, saturating
		//the worker; restricting it to the drawing cache alone would leave stale
		//light when another cache or a skyroom draws from the shared lightmaps.
		byte *surfs;
		size_t surfbytes;
	} dlightjob;
	SDL_AtomicInt haslitsurfs;	//worker-maintained: lightmaps still contain dlight contributions needing cleanup

	struct rscenecache_s *drawing;
	struct rscenecache_s *teleportmain; // retained while the teleporter renders its extra views
	byte *teleportpendingpvs;
	size_t teleportpendingpvsbytes;
	qmodel_t *teleportpendingmodel;
	qboolean teleportpending;
	qboolean doingskybox;

	struct rscenecache_s
	{
		struct rscenecache_s *next;

		vec3_t pos;
		int hostframe;	//forget them if they get too old.
		double teleporttime;	// realtime a teleporter view last drew from it
		qmodel_t *worldmodel;
		byte *pvs;
		unsigned int pvs_bits;

		byte *cachedsubmodels;	//one bit for each.
		unsigned int numcachedsubmodels;
		qboolean zfix;		// affects which static submodels can be baked
		qboolean teleportonly;	// built for a teleporter subview PVS; not a main-view fallback
		byte *visitedsurfs;	//worker-private surface visitation bitmap

		unsigned int brushpolys;
		unsigned int lightmaps;
		unsigned int numtextures;
		unsigned int drawtexturecount;
		unsigned int *drawtextures;
		byte *drawtextureflags;
		byte present_texflags;
		unsigned int *drawbatch_slots;
		unsigned int *drawtex_firstbatch;
		unsigned int *drawtex_batchcount;
		size_t max_drawbatch_slots;
		unsigned int max_drawtex_meta;
		qboolean compact_batches_ready;
		qboolean hassky;
		msurface_t **teleports; // world faces and baked submodel faces, in world coordinates
		size_t numteleports, maxteleports;
		qboolean teleportscomplete;
		qboolean teleportchains; // main thread: these faces draw through texture chains this view

		// Spatial frustum-culling grid for unvised / novis maps where PVS includes
		// the entire world. Each batch's indices are ordered by cell inside cache->ebo
		// so visible cells coalesce into minimal contiguous draws.
		qboolean want_spatial_cells; // main-thread-owned: requested mode for cache reuse
		qboolean spatial_ready;      // worker-written before SCS_COMPUTED, main-thread-read after SCS_FINISHED
		unsigned int num_spatial_cells;
		int spatial_grid[3];
		vec3_t spatial_origin;
		vec3_t spatial_invsize;
		vec3_t spatial_mins[RSCENECACHE_MAX_SPATIAL_CELLS];
		vec3_t spatial_maxs[RSCENECACHE_MAX_SPATIAL_CELLS];
		rscenecache_cellrange_t *cellranges;
		unsigned int num_cellranges, max_cellranges;

		SDL_AtomicInt status;
		GLuint ebo;
		dlight_t dlights[countof(cl_dlights)];	//added this here so the cache at least gets consistent lighting without having to fight the main thread.
		double time;	//for killing old lights...
		qboolean flashblend;
		qboolean oldskyleaf;
		qboolean dynamic;
		int dlightframecount;
		r_lightmap_buildstate_t lightmapstate;
		msurface_t **litsurfs;	// woods #scenecachedlights -- surfs this build lit with dlights (worker-owned while building, merged into the main-thread list afterwards)
		size_t numlitsurfs, maxlitsurfs;
		struct rscenecachebath_s
		{
			unsigned int *idx;
			unsigned int *eboidx;
			size_t numidx;
			size_t maxidx;
			unsigned int numpolys;
			vec3_t mins, maxs;
			uint64_t cellmask;
			unsigned int first_cellrange;
			unsigned int num_cellranges;
		} batches[1];	//one per texturelm...
	} *cache;	//remember a few, for skyrooms or multiple-csqc-renderscenes etc. we need at least two - previous and pending
} rscenecache;
static SDL_AtomicInt rscenecache_worker_warning;
static qboolean RSceneCache_TextureIsSky(const texture_t *tex);
byte *skipsubmodels;

static qboolean RSceneCache_ReserveBatchIndices(struct rscenecachebath_s *batch, size_t addidx, const char *what)
{
	size_t needed, newmax;
	void *new_idx;
	(void)what;

	if (addidx > (size_t)-1 - batch->numidx)
	{
		SDL_SetAtomicInt(&rscenecache_worker_warning, true);
		return false;
	}
	needed = batch->numidx + addidx;
	if (needed <= batch->maxidx)
		return true;

	newmax = (needed > (size_t)-1 - 4096) ? needed : needed + 4096;
	if (newmax > (size_t)-1 / sizeof(*batch->idx))
	{
		SDL_SetAtomicInt(&rscenecache_worker_warning, true);
		return false;
	}
	new_idx = realloc(batch->idx, sizeof(*batch->idx) * newmax);
	if (!new_idx)
	{
		SDL_SetAtomicInt(&rscenecache_worker_warning, true);
		return false;
	}

	batch->idx = new_idx;
	batch->maxidx = newmax;
	return true;
}

// woods #scenecachedlights -- surfaces whose lightmaps currently contain dynamic
// light contributions, so a moving/dying dlight can be cleared incrementally
// instead of forcing a full scenecache rebuild every frame. Owned by the worker
// thread (dlight jobs and full builds both run there); the main thread only
// touches it with the worker drained (RSceneCache_ResetDlightTracking).
static msurface_t **rscenecache_litsurfs;
static size_t rscenecache_numlitsurfs, rscenecache_maxlitsurfs;
static qmodel_t *rscenecache_litsurfs_model;

static qboolean RSceneCache_SurfaceListReserve (msurface_t ***surfs, size_t *max, size_t needed)
{
	msurface_t **grown;
	size_t newmax;
	if (needed <= *max)
		return true;
	newmax = *max ? ((*max > (size_t)-1 / 2) ? needed : *max * 2) : 256;
	if (newmax < needed)
		newmax = needed;
	if (newmax > (size_t)-1 / sizeof(*grown))
	{
		SDL_SetAtomicInt(&rscenecache_worker_warning, true);
		return false;
	}
	grown = realloc(*surfs, newmax * sizeof(*grown));
	if (!grown)
	{
		SDL_SetAtomicInt(&rscenecache_worker_warning, true);
		return false;
	}
	*surfs = grown;
	*max = newmax;
	return true;
}

static void RSceneCache_AddTeleportSurface(struct rscenecache_s *cache, msurface_t *surf)
{
	// Match cached-batch suppression: an unsupported normal map stays entirely
	// in the ordinary water batch, even when other teleporters use the shader.
	if (!(surf->flags & SURF_DRAWTELE) || !surf->texinfo->texture->tele_normal)
		return;
	if (RSceneCache_SurfaceListReserve(&cache->teleports, &cache->maxteleports, cache->numteleports + 1))
		cache->teleports[cache->numteleports++] = surf;
	else
		cache->teleportscomplete = false; // keep the ordinary water batches as a fallback
}

// woods #dlightskip -- the light set the last dlight job baked into the shared
// lightmaps. A persistent glow (quad/pent, glowing items) used to relight and
// re-upload every surface it touched on every rendered frame even while it sat
// still; frames whose lights all match this snapshot now leave the lightmaps
// alone. Moving a light by one unit changes a texel by at most one light level,
// so smaller drifts accumulate until they cross that and are then rebuilt.
#define RSCENECACHE_DLIGHT_EPSILON 1.0f
#define RSCENECACHE_MAP_INTENSITY_EPSILON 0.01f
static struct
{
	qboolean valid;
	struct rscenecache_s *cache;	//its baked submodels were the ones lit
	qmodel_t *worldmodel;
	double time;
	qboolean flashblend;
	int lightmaprebuilds;
	dlight_t dlights[countof(cl_dlights)];
} rscenecache_lastdlights;
static dlight_t rscenecache_dlightsnapshot[countof(cl_dlights)];	//main thread scratch

static qboolean RSceneCache_DlightLive (const dlight_t *l, double time)
{	//same test the worker applies before marking a light
	return !(l->die < time) && l->radius;
}

static qboolean RSceneCache_DlightsMatchLastJob (const struct rscenecache_s *cache, const dlight_t *lights, double time)
{
	const float eps = RSCENECACHE_DLIGHT_EPSILON;
	size_t i;

	if (!rscenecache_lastdlights.valid ||
		rscenecache_lastdlights.cache != cache ||
		rscenecache_lastdlights.worldmodel != cl.worldmodel ||
		rscenecache_lastdlights.flashblend != !!gl_flashblend.value ||
		rscenecache_lastdlights.lightmaprebuilds != lightmap_rebuilds)
		return false;

	for (i = 0; i < countof(cl_dlights); i++)
	{
		const dlight_t *cur = &lights[i], *old = &rscenecache_lastdlights.dlights[i];
		qboolean live = RSceneCache_DlightLive (cur, time);
		vec3_t delta;

		if (live != RSceneCache_DlightLive (old, rscenecache_lastdlights.time))
			return false;
		if (!live)
			continue;
		VectorSubtract (cur->origin, old->origin, delta);
		if (DotProduct (delta, delta) > eps * eps ||
			fabs (cur->radius - old->radius) > eps ||
			cur->minlight != old->minlight ||
			((cur->map_intensity > 0) != (old->map_intensity > 0)) ||
			fabsf (cur->map_intensity - old->map_intensity) > RSCENECACHE_MAP_INTENSITY_EPSILON ||
			cur->cone_cos != old->cone_cos ||
			!VectorCompare (cur->cone_dir, old->cone_dir) ||
			!VectorCompare (cur->color, old->color))
			return false;
	}
	return true;
}

static void RSceneCache_ResetDlightTracking (qmodel_t *mod)
{	//main thread. surf pointers die with their model, so drop them before the
	//model does - but only once the worker can't be touching the list.
	rscenecache_lastdlights.valid = false;	// woods #dlightskip -- its cache pointer may be freed
	if (rscenecache.thread)
	{
		SDL_LockMutex(rscenecache.mutex);
		while (rscenecache.dlightjob.cache)
			SDL_WaitCondition(rscenecache.rt_cond, rscenecache.mutex);
		if (!mod || rscenecache_litsurfs_model == mod)
		{
			rscenecache_numlitsurfs = 0;
			rscenecache_litsurfs_model = NULL;
			SDL_SetAtomicInt(&rscenecache.haslitsurfs, false);
		}
		SDL_UnlockMutex(rscenecache.mutex);
	}
	else if (!mod || rscenecache_litsurfs_model == mod)
	{
		rscenecache_numlitsurfs = 0;
		rscenecache_litsurfs_model = NULL;
		SDL_SetAtomicInt(&rscenecache.haslitsurfs, false);
	}
}

static void RSceneCache_MergeLitSurfs (struct rscenecache_s *cache)
{	//worker thread: adopt the surfs this cache's build lit into the tracking
	//list, so a later dlight job can clear them once the lights move or die.
	if (cache->numlitsurfs)
	{
		if (rscenecache_litsurfs_model != cache->worldmodel)
		{
			rscenecache_numlitsurfs = 0;
			rscenecache_litsurfs_model = cache->worldmodel;
		}
		if (RSceneCache_SurfaceListReserve(&rscenecache_litsurfs, &rscenecache_maxlitsurfs, rscenecache_numlitsurfs + cache->numlitsurfs))
		{
			memcpy(rscenecache_litsurfs + rscenecache_numlitsurfs, cache->litsurfs, cache->numlitsurfs * sizeof(*cache->litsurfs));
			rscenecache_numlitsurfs += cache->numlitsurfs;
			SDL_SetAtomicInt(&rscenecache.haslitsurfs, true);
		}
	}
	cache->numlitsurfs = 0;
}

static void RSceneCache_RenderDynamicLightmaps (struct rscenecache_s *cache, msurface_t *fa, int dlightframecount, qboolean track)
{
	static entity_t r_worldentity;	//so the dlight stuff doesn't bug out.
	byte		*base;
	int			maps;
	int smax, tmax;

	if (fa->flags & SURF_DRAWTILED) //johnfitz -- not a lightmapped surface
		return;

	// check for lightmap modification
	for (maps=0; maps < MAXLIGHTMAPS && fa->styles[maps] != INVALID_LIGHTSTYLE; maps++)
		if (cache->lightmapstate.lightstyles[fa->styles[maps]] != fa->cached_light[maps])
			goto dynamic;

	if (fa->dlightframe == dlightframecount	// dynamic this frame
		|| fa->cached_dlight)			// dynamic previously
	{
dynamic:
		if (cache->dynamic)
		{
			struct lightmap_s *lm = &lightmaps[fa->lightmaptexturenum];
			smax = cache->lightmapstate.extra4_baked ? (2 * fa->extents[0] + 1) : (fa->extents[0] + 1);
			tmax = cache->lightmapstate.extra4_baked ? (2 * fa->extents[1] + 1) : (fa->extents[1] + 1);
			base = lm->pbodata;
			base += fa->light_t * LMBLOCK_WIDTH * lightmap_bytes + fa->light_s * lightmap_bytes;
			R_BuildLightMapForState (cache->worldmodel, fa, base, LMBLOCK_WIDTH*lightmap_bytes, &r_worldentity, dlightframecount, cache->dlights, &cache->lightmapstate);
			R_LightmapMarkDirtyRect (lm, fa->light_s, fa->light_t, smax, tmax); // woods #lmrect -- after the bytes, see its comment
			// woods #scenecachedlights -- remember dlight-lit surfaces so they can be cleared later without another full rebuild
			if (track && fa->cached_dlight &&
				RSceneCache_SurfaceListReserve(&cache->litsurfs, &cache->maxlitsurfs, cache->numlitsurfs+1))
				cache->litsurfs[cache->numlitsurfs++] = fa;
		}
	}
}

static unsigned short rscenecache_used_lightstyles[MAX_LIGHTSTYLES];
static int rscenecache_num_used_lightstyles;
static qmodel_t *rscenecache_lightstyle_model;

static void RSceneCache_ResetLightstyleTracking(qmodel_t *mod)
{
	if (!mod || rscenecache_lightstyle_model == mod)
	{
		rscenecache_lightstyle_model = NULL;
		rscenecache_num_used_lightstyles = 0;
	}
}

static qboolean RSceneCache_UsedLightstylesChanged(const int *old_vals, const int *new_vals)
{
	msurface_t *surf;
	int i, j;

	// Compare only styles referenced by world surfaces, but preserve the
	// force-rebuild sentinel used by RSceneCache_Queue.
	if (old_vals[0] == INT_MIN)
		return true;

	if (rscenecache_lightstyle_model != cl.worldmodel)
	{
		byte seen[(MAX_LIGHTSTYLES + 7) / 8];

		memset(seen, 0, sizeof(seen));
		rscenecache_num_used_lightstyles = 0;
		rscenecache_lightstyle_model = cl.worldmodel;

		for (i = 0, surf = cl.worldmodel->surfaces; i < cl.worldmodel->numsurfaces; i++, surf++)
		{
			for (j = 0; j < MAXLIGHTMAPS && surf->styles[j] != INVALID_LIGHTSTYLE; j++)
			{
				unsigned short style = surf->styles[j];

				if (style >= MAX_LIGHTSTYLES)
					continue;
				if (seen[style >> 3] & (1u << (style & 7)))
					continue;

				seen[style >> 3] |= (1u << (style & 7));
				rscenecache_used_lightstyles[rscenecache_num_used_lightstyles++] = style;
			}
		}
	}

	for (i = 0; i < rscenecache_num_used_lightstyles; i++)
		if (old_vals[rscenecache_used_lightstyles[i]] != new_vals[rscenecache_used_lightstyles[i]])
			return true;

	return false;
}

static void RSceneCache_CopyDlights(dlight_t *dst, const dlight_t *src, size_t count)
{
	size_t i;

	memcpy(dst, src, sizeof(*dst) * count);
	for (i = 0; i < count; i++)
	{
		float stylescale = R_DlightStyleScale(&dst[i]);

		if (stylescale <= 0.0f)
		{
			dst[i].radius = 0;
			dst[i].style = -1;
			continue;
		}

		if (stylescale != 1.0f)
			VectorScale(dst[i].color, stylescale, dst[i].color);
		dst[i].style = -1;
	}
}

// woods #scenecachedlights -- mirrors R_MarkLights (gl_rlight.c), but also
// records each surface the first time it gets marked this frame so the
// in-place dlight path knows exactly which lightmaps to rebuild (and later
// clear). Worker thread only. Keep the traversal in sync with R_MarkLights.
static void RSceneCache_MarkDlightSurfs (qmodel_t *model, dlight_t *light, vec3_t lightorg, int framecount, int num, mnode_t *node, qboolean track)
{
	mplane_t	*splitplane;
	msurface_t	*surf;
	float		dist;
	unsigned int i;

start:

	if (node->contents < 0)
		return;

	{
		float r = light->radius;
		if (lightorg[0] + r < node->minmaxs[0] || lightorg[0] - r > node->minmaxs[3] ||
			lightorg[1] + r < node->minmaxs[1] || lightorg[1] - r > node->minmaxs[4] ||
			lightorg[2] + r < node->minmaxs[2] || lightorg[2] - r > node->minmaxs[5])
			return;
	}

	splitplane = node->plane;
	if (splitplane->type < 3)
		dist = lightorg[splitplane->type] - splitplane->dist;
	else
		dist = DotProduct (lightorg, splitplane->normal) - splitplane->dist;

	if (dist > light->radius)
	{
		node = node->children[0];
		goto start;
	}
	if (dist < -light->radius)
	{
		node = node->children[1];
		goto start;
	}

	if (node->firstsurface >= 0 &&
		node->firstsurface + node->numsurfaces <= (unsigned int)model->numsurfaces)
	{
		// mark the polygons
		surf = model->surfaces + node->firstsurface;
		for (i=0 ; i<node->numsurfaces ; i++, surf++)
		{
			if (surf->flags & SURF_DRAWTILED)
				continue;

			if (!surf->plane
				|| surf->plane < model->planes
				|| surf->plane >= model->planes + model->numplanes)
				continue;           /* skip this surface, process the rest */

			if (R_DlightTouchesSurface (light, lightorg, light->cone_dir, surf))
			{
				if (surf->dlightframe != framecount) // not dynamic until now
				{
					memset (surf->dlightbits, 0, sizeof(surf->dlightbits)); // clear every word, not just this light's - stale bits in the other word kept expired lights baked in
					surf->dlightframe = framecount;
					if (track && !(surf->flags & SURF_DRAWTILED) &&
						RSceneCache_SurfaceListReserve(&rscenecache_litsurfs, &rscenecache_maxlitsurfs, rscenecache_numlitsurfs+1))
						rscenecache_litsurfs[rscenecache_numlitsurfs++] = surf;
				}
				surf->dlightbits[num >> 5] |= 1U << (num & 31);
			}
		}
	}

	if (node->children[0]->contents >= 0)
		RSceneCache_MarkDlightSurfs (model, light, lightorg, framecount, num, node->children[0], track);
	if (node->children[1]->contents >= 0)
		RSceneCache_MarkDlightSurfs (model, light, lightorg, framecount, num, node->children[1], track);
}

/*
================
RSceneCache_RunDlightJob -- woods #scenecachedlights

The scenecache used to be invalidated (and fully rebuilt by the worker thread,
with a complete EBO re-upload) every frame that any dlight was active, which
made powerup glows, rockets and muzzle flashes disproportionately expensive.
The cache geometry doesn't change with dlights though - only the shared
lightmap texels do - so patch just those, still on the worker thread (the
per-surface R_BuildLightMap work is too heavy for the main thread), and leave
the cache alone.

Worker thread. The job fields and the litsurfs list are ours while
rscenecache.dlightjob.cache is set.
================
*/
static qboolean RSceneCache_RunDlightJob (struct rscenecache_s *cache)
{
	size_t s, prevcount, out;
	unsigned int i, j;
	dlight_t *l;
	msurface_t *surf;
	qboolean changed = false;
	int framecount = rscenecache.dlightjob.framecount;

	if (rscenecache_litsurfs_model != cache->worldmodel)
	{
		rscenecache_numlitsurfs = 0;
		rscenecache_litsurfs_model = cache->worldmodel;
	}

	//refresh the cache's dlight snapshot so the lightmap rebuilds see current positions
	memcpy (cache->dlights, rscenecache.dlightjob.dlights, sizeof(cache->dlights));
	cache->time = rscenecache.dlightjob.time;

	prevcount = rscenecache_numlitsurfs;

	if (!cache->flashblend)
	{
		for (i = 0; i < countof(cache->dlights); i++)
		{
			l = &cache->dlights[i];
			if (l->die < cache->time || !l->radius)
				continue;
			RSceneCache_MarkDlightSurfs (cache->worldmodel, l, l->origin, framecount, i, cache->worldmodel->nodes, true);
			for (j = 0; j < cache->numcachedsubmodels; j++)
			{
				if (cache->cachedsubmodels[j>>3] & (1u<<(j&7)))
				{
					mmodel_t *sub = &cache->worldmodel->submodels[j];
					float r = l->radius;
					if (l->origin[0] + r < sub->mins[0] || l->origin[0] - r > sub->maxs[0] ||
						l->origin[1] + r < sub->mins[1] || l->origin[1] - r > sub->maxs[1] ||
						l->origin[2] + r < sub->mins[2] || l->origin[2] - r > sub->maxs[2])
						continue;
					RSceneCache_MarkDlightSurfs (cache->worldmodel, l, l->origin, framecount, i, cache->worldmodel->nodes + sub->headnode[0], true);
				}
			}
		}
	}

	//clear surfaces that were lit before but weren't re-marked this frame
	for (s = 0; s < prevcount; s++)
	{
		surf = rscenecache_litsurfs[s];
		if (surf->dlightframe == framecount)
			continue;	//still lit; also present in the freshly-marked tail below.
		if (!surf->cached_dlight)
			continue;	//already clean.
		if ((unsigned int)(surf->lightmaptexturenum+1) >= cache->lightmaps)
			continue;
		RSceneCache_RenderDynamicLightmaps (cache, surf, framecount, false);
		changed = true;
	}
	//rebuild the surfaces the lights currently touch, compacting them to the list head
	for (out = 0, s = prevcount; s < rscenecache_numlitsurfs; s++)
	{
		surf = rscenecache_litsurfs[s];
		if ((unsigned int)(surf->lightmaptexturenum+1) >= cache->lightmaps)
			continue;
		RSceneCache_RenderDynamicLightmaps (cache, surf, framecount, false);
		rscenecache_litsurfs[out++] = surf;
		changed = true;
	}
	rscenecache_numlitsurfs = out;
	SDL_SetAtomicInt(&rscenecache.haslitsurfs, out != 0);

	//tb -- a lightstyle tick changed the light values in cache->lightmapstate.
	//Sweep every world surface, not just the drawing cache's visible set:
	//lightmap texels are shared, several caches (plus skyrooms) can be drawn from
	//the same texels, and a surface skipped here would keep stale light until
	//something else happened to rebuild it. RenderDynamicLightmaps already
	//early-outs on surfaces whose cached_light still matches, so the sweep only
	//pays for the surfaces that genuinely changed.
	if (rscenecache.dlightjob.styles && rscenecache.dlightjob.surfs)
	{
		msurface_t *surfaces = cache->worldmodel->surfaces;
		int numsurfaces = cache->worldmodel->numsurfaces;
		const byte *want = rscenecache.dlightjob.surfs;
		int i;

		for (i = 0; i < numsurfaces; i++)
		{
			if (!(want[i>>3] & (1u<<(i&7))))
				continue;	//not reachable from any live cache.
			surf = &surfaces[i];
			if (surf->numedges < 3)
				continue;	//degenerate; visitedsurfs is set before the builder's own check.
			if ((unsigned int)(surf->lightmaptexturenum+1) >= cache->lightmaps)
				continue;
			if (surf->dlightframe == framecount || surf->cached_dlight)
				continue;	//the dlight passes above already rebuilt this one, and
						//RenderDynamicLightmaps would redo it: once the style
						//check passes, the dlight condition still fires.
			RSceneCache_RenderDynamicLightmaps (cache, surf, framecount, false);
		}
		changed = true;
	}

	return changed;
}

// woods #scenecachedlights -- main thread: hand the worker a dlight-update job
// for the cache we're about to draw. Caller ensures no full build is queued or
// in flight, so the worker only ever touches the surf dlight fields and the
// lightmap staging memory from one place at a time.
static qboolean RSceneCache_QueueDlightUpdate (struct rscenecache_s *cache, qboolean stylechanged)
{
	qboolean queued = false;
	static int lastframe = -1;
	unsigned int i;
	dlight_t *l;
	struct rscenecache_s *c;
	qboolean active = false;

	if (!cache || cache->worldmodel != cl.worldmodel || !r_dynamic.value || !rscenecache.thread)
	{
		rscenecache_lastdlights.valid = false;	// woods #dlightskip -- nothing tracks the lights meanwhile
		return false;
	}
	if (lastframe == host_framecount)
		return false;	//skyrooms/splitscreen queue several scenes per frame; once is enough.
	lastframe = host_framecount;

	// don't spawn dlights before their time when rewinding demos (matches R_PushDlights)
	for (i = 0, l = cl_dlights; i < countof(cl_dlights); i++, l++)
		if (l->spawn > cl.mtime[0] && cls.demoplayback)
			l->die = 0.f;

	if (!gl_flashblend.value)
	{
		for (i = 0, l = cl_dlights; i < countof(cl_dlights); i++, l++)
		{
			if (l->die < cl.time || !l->radius || R_DlightStyleScale(l) <= 0.0f)
				continue;
			active = true;
			break;
		}
	}

	if (!active && !stylechanged && !SDL_GetAtomicInt(&rscenecache.haslitsurfs))
		return false;	//nothing to light, nothing to clear.

	// woods #dlightskip -- the lightmaps already hold these lights
	RSceneCache_CopyDlights (rscenecache_dlightsnapshot, cl_dlights, countof(cl_dlights));
	if (!stylechanged && RSceneCache_DlightsMatchLastJob (cache, rscenecache_dlightsnapshot, cl.time))
		return false;

	SDL_LockMutex(rscenecache.mutex);
	if (!rscenecache.processing && !rscenecache.dlightjob.cache)
	{
		if (stylechanged)
		{	//Which surfaces the worker's sweep may touch. Built here, under the
			//lock and only once we know no job is in flight: the worker reads
			//this buffer for the whole sweep, so refreshing it while a job was
			//running would rewrite data under it. The main thread owns the cache
			//list, and the caller guarantees nothing is SCS_BUILDING, so no
			//visitedsurfs is being written while we read it.
			size_t need = ((size_t)cl.worldmodel->numsurfaces + 7) >> 3;

			if (rscenecache.dlightjob.surfbytes != need)
			{
				byte *grown = realloc (rscenecache.dlightjob.surfs, need);
				if (!grown)
				{	//skip this tick; the next frame re-offers it.
					SDL_UnlockMutex(rscenecache.mutex);
					return false;
				}
				rscenecache.dlightjob.surfs = grown;
				rscenecache.dlightjob.surfbytes = need;
			}
			memset (rscenecache.dlightjob.surfs, 0, need);
			for (c = rscenecache.cache; c; c = c->next)
			{
				size_t b;
				if (c->worldmodel != cl.worldmodel || !c->visitedsurfs)
					continue;
				if (SDL_GetAtomicInt(&c->status) == SCS_DISCARDED)
					continue;
				for (b = 0; b < need; b++)
					rscenecache.dlightjob.surfs[b] |= c->visitedsurfs[b];
			}
		}

		memcpy (rscenecache.dlightjob.dlights, rscenecache_dlightsnapshot, sizeof(rscenecache.dlightjob.dlights));
		rscenecache.dlightjob.time = cl.time;
		rscenecache.dlightjob.framecount = r_framecount;
		rscenecache.dlightjob.styles = stylechanged;
		cache->flashblend = !!gl_flashblend.value;
		cache->dynamic = !!r_dynamic.value;
		cache->dlightframecount = r_framecount;
		//picks up the current d_lightstylevalue, which is what the worker's
		//sweep compares each surface's cached_light against.
		R_LightmapBuildState_Snapshot(&cache->lightmapstate);
		rscenecache.dlightjob.cache = cache;
		SDL_SignalCondition(rscenecache.wt_cond);
		queued = true;

		// woods #dlightskip -- what the worker is about to bake
		rscenecache_lastdlights.valid = true;
		rscenecache_lastdlights.cache = cache;
		rscenecache_lastdlights.worldmodel = cl.worldmodel;
		rscenecache_lastdlights.time = cl.time;
		rscenecache_lastdlights.flashblend = !!gl_flashblend.value;
		rscenecache_lastdlights.lightmaprebuilds = lightmap_rebuilds;
		memcpy (rscenecache_lastdlights.dlights, rscenecache_dlightsnapshot, sizeof(rscenecache_lastdlights.dlights));
	}
	//tb -- if the worker is busy we simply do not queue. The style comparison in
	//RSceneCache_Queue has not been advanced, so the next frame re-offers the job
	//with the newest values: latest state wins, and ticks cannot pile up.
	SDL_UnlockMutex(rscenecache.mutex);
	return queued;
}

static void RSceneCache_ResetBounds(vec3_t mins, vec3_t maxs)
{
	mins[0] = mins[1] = mins[2] = 1e30f;
	maxs[0] = maxs[1] = maxs[2] = -1e30f;
}

static void RSceneCache_ExpandBounds(vec3_t mins, vec3_t maxs, const vec3_t smin, const vec3_t smax)
{
	if (smin[0] < mins[0]) mins[0] = smin[0];
	if (smin[1] < mins[1]) mins[1] = smin[1];
	if (smin[2] < mins[2]) mins[2] = smin[2];
	if (smax[0] > maxs[0]) maxs[0] = smax[0];
	if (smax[1] > maxs[1]) maxs[1] = smax[1];
	if (smax[2] > maxs[2]) maxs[2] = smax[2];
}

static void RSceneCache_InitSpatialGrid(struct rscenecache_s *cache)
{
	size_t batchcount = (size_t)cache->numtextures * cache->lightmaps * 2;
	size_t b;
	unsigned int c;

	cache->num_cellranges = 0;
	for (b = 0; b < batchcount; b++)
	{
		struct rscenecachebath_s *batch = &cache->batches[b];
		batch->numpolys = 0;
		batch->cellmask = 0;
		batch->first_cellrange = 0;
		batch->num_cellranges = 0;
		RSceneCache_ResetBounds(batch->mins, batch->maxs);
	}

	cache->spatial_ready = cache->want_spatial_cells;
	if (!cache->want_spatial_cells)
	{
		cache->num_spatial_cells = 0;
		return;
	}

	{
		vec3_t grid_mins, grid_maxs, size;
		float max_xy;
		int k;

		VectorCopy(cache->worldmodel->mins, grid_mins);
		VectorCopy(cache->worldmodel->maxs, grid_maxs);
		if (cache->teleportonly && cache->pvs && cache->worldmodel->visdata && cache->worldmodel->numleafs > 0)
		{
			vec3_t pvs_mins, pvs_maxs;
			int leaf_idx;
			qboolean any_leaf = false;
			RSceneCache_ResetBounds(pvs_mins, pvs_maxs);
			for (leaf_idx = 0; leaf_idx < cache->worldmodel->numleafs; leaf_idx++)
			{
				if (cache->pvs[leaf_idx >> 3] & (1u << (leaf_idx & 7)))
				{
					const mleaf_t *leaf = &cache->worldmodel->leafs[leaf_idx + 1];
					RSceneCache_ExpandBounds(pvs_mins, pvs_maxs, leaf->minmaxs, leaf->minmaxs + 3);
					any_leaf = true;
				}
			}
			if (any_leaf)
			{
				VectorCopy(pvs_mins, grid_mins);
				VectorCopy(pvs_maxs, grid_maxs);
			}
		}

		for (k = 0; k < 3; k++)
		{
			size[k] = grid_maxs[k] - grid_mins[k];
			if (size[k] < 1.0f)
				size[k] = 1.0f;
		}
		max_xy = q_max(size[0], size[1]);
		if (size[2] > 0.35f * max_xy)
		{
			cache->spatial_grid[0] = 4;
			cache->spatial_grid[1] = 4;
			cache->spatial_grid[2] = 4;
		}
		else if (size[2] > 0.15f * max_xy)
		{
			if (size[0] >= size[1])
			{
				cache->spatial_grid[0] = 8;
				cache->spatial_grid[1] = 4;
			}
			else
			{
				cache->spatial_grid[0] = 4;
				cache->spatial_grid[1] = 8;
			}
			cache->spatial_grid[2] = 2;
		}
		else
		{
			cache->spatial_grid[0] = 8;
			cache->spatial_grid[1] = 8;
			cache->spatial_grid[2] = 1;
		}

		for (k = 0; k < 3; k++)
		{
			cache->spatial_origin[k] = grid_mins[k];
			cache->spatial_invsize[k] = (float)cache->spatial_grid[k] / size[k];
		}
		cache->num_spatial_cells = (unsigned int)(cache->spatial_grid[0] * cache->spatial_grid[1] * cache->spatial_grid[2]);
		for (c = 0; c < cache->num_spatial_cells; c++)
			RSceneCache_ResetBounds(cache->spatial_mins[c], cache->spatial_maxs[c]);
	}
}

static byte RSceneCache_SurfCell(const struct rscenecache_s *cache, const msurface_t *surf)
{
	int cx = (int)((0.5f * (surf->mins[0] + surf->maxs[0]) - cache->spatial_origin[0]) * cache->spatial_invsize[0]);
	int cy = (int)((0.5f * (surf->mins[1] + surf->maxs[1]) - cache->spatial_origin[1]) * cache->spatial_invsize[1]);
	int cz = (int)((0.5f * (surf->mins[2] + surf->maxs[2]) - cache->spatial_origin[2]) * cache->spatial_invsize[2]);

	cx = CLAMP(0, cx, cache->spatial_grid[0] - 1);
	cy = CLAMP(0, cy, cache->spatial_grid[1] - 1);
	cz = CLAMP(0, cz, cache->spatial_grid[2] - 1);
	return (byte)(cx + cache->spatial_grid[0] * (cy + cache->spatial_grid[1] * cz));
}

static qboolean RSceneCache_ReserveCellRanges(struct rscenecache_s *cache, unsigned int needed)
{
	unsigned int newmax;
	rscenecache_cellrange_t *grown;

	if (needed <= cache->max_cellranges)
		return true;
	newmax = cache->max_cellranges ? cache->max_cellranges * 2 : 256;
	if (newmax < needed)
		newmax = needed;
	grown = (rscenecache_cellrange_t *)realloc(cache->cellranges, (size_t)newmax * sizeof(*grown));
	if (!grown)
		return false;
	cache->cellranges = grown;
	cache->max_cellranges = newmax;
	return true;
}

typedef struct rscenecache_staged_s
{
	unsigned int batch_idx;
	unsigned int numidx;
	msurface_t *surf;
	byte cell;
} rscenecache_staged_t;

static qboolean RSceneCache_StageSurface(rscenecache_staged_t **staged, size_t *num, size_t *max,
	unsigned int batch_idx, msurface_t *surf, unsigned int numidx, byte cell)
{
	if (*num >= *max)
	{
		size_t newmax = *max ? (*max * 2) : 65536;
		rscenecache_staged_t *grown = (rscenecache_staged_t *)realloc(*staged, newmax * sizeof(*grown));
		if (!grown)
			return false;
		*staged = grown;
		*max = newmax;
	}
	(*staged)[*num].batch_idx = batch_idx;
	(*staged)[*num].numidx = numidx;
	(*staged)[*num].surf = surf;
	(*staged)[*num].cell = cell;
	(*num)++;
	return true;
}

static void RSceneCache_FlushStagedFlat(struct rscenecache_s *cache, const rscenecache_staged_t *staged, size_t num_staged)
{
	size_t i;

	cache->spatial_ready = false;
	cache->num_spatial_cells = 0;
	cache->num_cellranges = 0;
	for (i = 0; i < num_staged; i++)
	{
		msurface_t *surf = staged[i].surf;
		size_t numidx = staged[i].numidx;
		struct rscenecachebath_s *batch = &cache->batches[staged[i].batch_idx];
		if (!numidx || !RSceneCache_ReserveBatchIndices(batch, numidx, "spatial-fallback"))
			continue;
		R_EmitSurfaceIndices(surf, &batch->idx[batch->numidx]);
		batch->numidx += numidx;
		batch->numpolys++;
		RSceneCache_ExpandBounds(batch->mins, batch->maxs, surf->mins, surf->maxs);
	}
}

static void RSceneCache_EmitStagedSpatial(struct rscenecache_s *cache, rscenecache_staged_t *staged, size_t num_staged)
{
	size_t batchcount = (size_t)cache->numtextures * cache->lightmaps * 2;
	rscenecache_staged_t *tmp = NULL;
	unsigned int *batch_cnt = NULL;
	unsigned int cell_cnt[RSCENECACHE_MAX_SPATIAL_CELLS];
	unsigned int sum, c;
	size_t i;

	if (!num_staged)
		return;

	tmp = (rscenecache_staged_t *)malloc(num_staged * sizeof(*tmp));
	batch_cnt = (unsigned int *)calloc(batchcount, sizeof(*batch_cnt));
	if (!tmp || !batch_cnt)
	{
		// OOM fallback: emit unsorted into batches without per-cell ranges.
		free(tmp);
		free(batch_cnt);
		RSceneCache_FlushStagedFlat(cache, staged, num_staged);
		return;
	}

	// Pass 1: counting sort by spatial cell (0..num_spatial_cells-1).
	memset(cell_cnt, 0, sizeof(cell_cnt));
	for (i = 0; i < num_staged; i++)
		cell_cnt[staged[i].cell]++;
	sum = 0;
	for (c = 0; c < cache->num_spatial_cells; c++)
	{
		unsigned int n = cell_cnt[c];
		cell_cnt[c] = sum;
		sum += n;
	}
	for (i = 0; i < num_staged; i++)
		tmp[cell_cnt[staged[i].cell]++] = staged[i];

	// Pass 2: stable counting sort by batch_idx -> sorted by (batch_idx, cell).
	for (i = 0; i < num_staged; i++)
		batch_cnt[tmp[i].batch_idx]++;
	sum = 0;
	for (i = 0; i < batchcount; i++)
	{
		unsigned int n = batch_cnt[i];
		batch_cnt[i] = sum;
		sum += n;
	}
	for (i = 0; i < num_staged; i++)
		staged[batch_cnt[tmp[i].batch_idx]++] = tmp[i];

	free(tmp);
	free(batch_cnt);

	// Pre-count exact (batch_idx, cell) runs and reserve range metadata upfront so
	// allocation failure falls back to complete flat batches without dropping geometry.
	{
		unsigned int total_runs = 0;
		for (i = 0; i < num_staged; i++)
		{
			if (i == 0 || staged[i].batch_idx != staged[i - 1].batch_idx ||
				staged[i].cell != staged[i - 1].cell)
			{
				if (total_runs == UINT_MAX)
				{
					RSceneCache_FlushStagedFlat(cache, staged, num_staged);
					return;
				}
				total_runs++;
			}
		}
		if (!RSceneCache_ReserveCellRanges(cache, total_runs))
		{
			RSceneCache_FlushStagedFlat(cache, staged, num_staged);
			return;
		}
	}

	// Pass 3: emit indices per (batch_idx, cell) run and record tight cell ranges.
	i = 0;
	while (i < num_staged)
	{
		unsigned int bidx = staged[i].batch_idx;
		struct rscenecachebath_s *batch = &cache->batches[bidx];
		batch->first_cellrange = cache->num_cellranges;
		batch->num_cellranges = 0;

		while (i < num_staged && staged[i].batch_idx == bidx)
		{
			byte cell = staged[i].cell;
			size_t run_end = i;
			size_t run_idx = 0;
			unsigned int first_idx = (unsigned int)batch->numidx;
			unsigned int *idx;
			rscenecache_cellrange_t *cr;

			while (run_end < num_staged && staged[run_end].batch_idx == bidx && staged[run_end].cell == cell)
			{
				run_idx += staged[run_end].numidx;
				run_end++;
			}

			if (!RSceneCache_ReserveBatchIndices(batch, run_idx, "spatial"))
			{
				i = run_end;
				continue;
			}

			cr = &cache->cellranges[cache->num_cellranges++];
			cr->first_idx = first_idx;
			cr->num_idx = (unsigned int)run_idx;
			cr->num_polys = (unsigned int)(run_end - i);
			cr->cell = cell;
			RSceneCache_ResetBounds(cr->mins, cr->maxs);

			idx = &batch->idx[batch->numidx];
			batch->numidx += run_idx;
			batch->numpolys += cr->num_polys;
			batch->cellmask |= (1ULL << cell);
			batch->num_cellranges++;

			for (; i < run_end; i++)
			{
				msurface_t *surf = staged[i].surf;
				RSceneCache_ExpandBounds(cr->mins, cr->maxs, surf->mins, surf->maxs);
				idx += R_EmitSurfaceIndices(surf, idx);
			}
			RSceneCache_ExpandBounds(batch->mins, batch->maxs, cr->mins, cr->maxs);
			RSceneCache_ExpandBounds(cache->spatial_mins[cell], cache->spatial_maxs[cell], cr->mins, cr->maxs);
		}
	}
}

static int RSceneCache_Thread(void *ctx)
{
	unsigned int i, j;
	mleaf_t *leaf;
	msurface_t **mark, *surf;
	struct rscenecache_s *cache;
	byte *vis;
	unsigned int bpolys;
	unsigned int clusters;
	size_t numidx;
	struct rscenecachebath_s *batch;
	mmodel_t *sub;

	SDL_LockMutex(rscenecache.mutex);
	SDL_SignalCondition(rscenecache.rt_cond);	//wake the parent thread. its waiting for us.
	while (!rscenecache.die)
	{
		if (!rscenecache.processing && !rscenecache.dlightjob.cache)	//might have been posted+signaled to us while we were busy on the last one.
			SDL_WaitCondition(rscenecache.wt_cond, rscenecache.mutex);
		cache = rscenecache.processing;
		rscenecache.processing = NULL;	//accepted!
		if (!cache && rscenecache.dlightjob.cache)
		{	// woods #scenecachedlights -- lightweight job: patch dlight lightmaps in place, no rebuild.
			struct rscenecache_s *jobcache = rscenecache.dlightjob.cache;
			qboolean changed;
			SDL_UnlockMutex(rscenecache.mutex);
			changed = RSceneCache_RunDlightJob(jobcache);
			//tb -- counted as worker time alongside full builds, so the columns
			//stay comparable between the rebuild and lightmap-only paths.
			SDL_LockMutex(rscenecache.mutex);
			if (changed)
				SDL_SetAtomicInt(&rscenecache.processed, true);	//get RSceneCache_Finish to upload the dirty regions.
			rscenecache.dlightjob.cache = NULL;
			SDL_SignalCondition(rscenecache.rt_cond);
			continue;
		}
		SDL_UnlockMutex(rscenecache.mutex);
		if (cache)
		{
			int dlightframecount = cache->dlightframecount;
			rscenecache_staged_t *staged = NULL;
			size_t num_staged = 0, max_staged = 0;
			qboolean use_spatial = cache->want_spatial_cells;
			cache->numteleports = 0;
			cache->teleportscomplete = true;
			RSceneCache_InitSpatialGrid(cache);

			if (!cache->flashblend)
				for (j = 0; j < countof(cache->dlights); j++)
				{
					if ((cache->dlights[j].die < cache->time) ||
						(!cache->dlights[j].radius))
						continue;
					//FIXME: no model context passed
					RSceneCache_MarkDlightSurfs (cache->worldmodel, &cache->dlights[j], cache->dlights[j].origin, dlightframecount, j, cache->worldmodel->nodes, false);
				}

			bpolys = 0;
			vis = cache->pvs;
			leaf = &cache->worldmodel->leafs[1];
			clusters = cache->worldmodel->numleafs;
			for (i=0 ; i<clusters ; i++, leaf++)
			{
				if (vis[i>>3] & (1<<(i&7)))
				{
					if (leaf->contents != CONTENTS_SKY || cache->oldskyleaf)
						for (j=0, mark = leaf->firstmarksurface; j<(unsigned int)leaf->nummarksurfaces; j++, mark++)
						{
							size_t surfnum;
							surf = *mark;
							if (surf < cache->worldmodel->surfaces || surf >= cache->worldmodel->surfaces + cache->worldmodel->numsurfaces)
								continue;
							surfnum = (size_t)(surf - cache->worldmodel->surfaces);
							if (!(cache->visitedsurfs[surfnum >> 3] & (1u << (surfnum & 7))))
							{
								cache->visitedsurfs[surfnum >> 3] |= 1u << (surfnum & 7);

								bpolys++;
								if (surf->numedges < 3)
									continue;	//ignore any buggy degenerate ones.
								if ((unsigned)(surf->lightmaptexturenum+1) >= cache->lightmaps)
									continue;	//wtf
								if (!surf->texinfo) { // material sanity – guard against NULL or out-of-range
									SDL_SetAtomicInt(&rscenecache_worker_warning, true);
									continue;
								}
								if ((unsigned int)surf->texinfo->materialidx >= cache->numtextures)
									continue;	//should have been sanitised at load.
								numidx = R_NumSurfaceIndices (surf);	// woods #collinear
								if (!numidx)
									continue;
								int uw = (surf->flags & SURF_UNDERWATER) ? 1 : 0;
								unsigned int bidx = (unsigned int)(
								        surf->texinfo->materialidx * cache->lightmaps * 2   /* texture bank  */
								      + uw                    * cache->lightmaps            /* above / under */
								      + (1 + surf->lightmaptexturenum));                    /* lightmap slot */
								if (use_spatial)
								{
									if (!RSceneCache_StageSurface(&staged, &num_staged, &max_staged,
										bidx, surf, (unsigned int)numidx, RSceneCache_SurfCell(cache, surf)))
									{
										RSceneCache_FlushStagedFlat(cache, staged, num_staged);
										num_staged = 0;
										use_spatial = false;
									}
								}
								if (!use_spatial)
								{
									batch = &cache->batches[bidx];
									if (!RSceneCache_ReserveBatchIndices(batch, numidx, "world"))
										continue;
									R_EmitSurfaceIndices (surf, &batch->idx[batch->numidx]);
									batch->numidx += numidx;
									batch->numpolys++;
									RSceneCache_ExpandBounds(batch->mins, batch->maxs, surf->mins, surf->maxs);
								}

								RSceneCache_AddTeleportSurface(cache, surf);
								RSceneCache_RenderDynamicLightmaps(cache, surf, dlightframecount, true);
							}
						}
				}
			}

			for (i = 0; i < cache->numcachedsubmodels; i++)
			{
				if (!(cache->cachedsubmodels[i>>3]&(1u<<(i&7))))
					continue;	//not needed.
				sub = &cache->worldmodel->submodels[i];

				if (!cache->flashblend)
					for (j = 0; j < countof(cache->dlights); j++)
					{
						if ((cache->dlights[j].die < cache->time) ||
							(!cache->dlights[j].radius))
							continue;
						//FIXME: no model context passed
						RSceneCache_MarkDlightSurfs (cache->worldmodel, &cache->dlights[j], cache->dlights[j].origin, dlightframecount, j, cache->worldmodel->nodes + sub->headnode[0], false);
					}

				//FIXME: these should really use MultiDrawIndirect, so we can add/remove them more cheaply.
				for (j=0, surf = cache->worldmodel->surfaces+sub->firstface; j<(unsigned int)sub->numfaces; j++, surf++)
				{	//don't bother with visframe checks here. a) we shouldn't be getting dupes anyway. b) we don't want to trip up the regular rendering if its rendering a moving copy while we're generating a new cache.
					bpolys++;
					if (surf->numedges < 3)
						continue;	//ignore any buggy degenerate ones.
					if ((unsigned)(surf->lightmaptexturenum+1) >= cache->lightmaps)
						continue;	//wtf
					if (!surf->texinfo) {
						SDL_SetAtomicInt(&rscenecache_worker_warning, true);
						continue;
					}
					if ((unsigned int)surf->texinfo->materialidx >= cache->numtextures)
						continue;	//should have been sanitised at load.
					numidx = R_NumSurfaceIndices (surf);	// woods #collinear
					if (!numidx)
						continue;
					int uw = (surf->flags & SURF_UNDERWATER) ? 1 : 0;
					unsigned int bidx = (unsigned int)(
					        surf->texinfo->materialidx * cache->lightmaps * 2   /* texture bank  */
					      + uw                    * cache->lightmaps            /* above / under */
					      + (1 + surf->lightmaptexturenum));                    /* lightmap slot */
					if (use_spatial)
					{
						if (!RSceneCache_StageSurface(&staged, &num_staged, &max_staged,
							bidx, surf, (unsigned int)numidx, RSceneCache_SurfCell(cache, surf)))
						{
							RSceneCache_FlushStagedFlat(cache, staged, num_staged);
							num_staged = 0;
							use_spatial = false;
						}
					}
					if (!use_spatial)
					{
						batch = &cache->batches[bidx];
						if (!RSceneCache_ReserveBatchIndices(batch, numidx, "submodel"))
							continue;
						R_EmitSurfaceIndices (surf, &batch->idx[batch->numidx]);
						batch->numidx += numidx;
						batch->numpolys++;
						RSceneCache_ExpandBounds(batch->mins, batch->maxs, surf->mins, surf->maxs);
					}

					RSceneCache_AddTeleportSurface(cache, surf);
					RSceneCache_RenderDynamicLightmaps(cache, surf, dlightframecount, true);
				}
			}

			if (use_spatial && num_staged)
				RSceneCache_EmitStagedSpatial(cache, staged, num_staged);
			free(staged);

			cache->brushpolys = bpolys;

			// woods #scenecachedlights -- keep tracking what this build lit so a
			// later dlight job can clear it once the lights move or die.
			RSceneCache_MergeLitSurfs(cache);


			SDL_LockMutex(rscenecache.mutex);
			SDL_SetAtomicInt(&rscenecache.processed, true);
			SDL_SetAtomicInt(&cache->status, SCS_COMPUTED);
			SDL_SignalCondition(rscenecache.rt_cond);
		}
		else
			SDL_LockMutex(rscenecache.mutex);
	}
	SDL_UnlockMutex(rscenecache.mutex);
	return 0;
}

static qboolean RSceneCache_InputsHaveSky(const struct rscenecache_s *cache)
{
	const qmodel_t *model;
	const mleaf_t *leaf;
	const msurface_t *surf;
	unsigned int i, j;

	if (!cache || !(model = cache->worldmodel) || model->numleafs < 0)
		return false;

	leaf = &model->leafs[1];
	for (i = 0; i < (unsigned int)model->numleafs; i++, leaf++)
	{
		msurface_t **mark;

		if (!(cache->pvs[i >> 3] & (1u << (i & 7))))
			continue;
		if (leaf->contents == CONTENTS_SKY && !cache->oldskyleaf)
			continue;
		if (leaf->nummarksurfaces < 0)
			continue;

		for (j = 0, mark = leaf->firstmarksurface; j < (unsigned int)leaf->nummarksurfaces; j++, mark++)
		{
			surf = *mark;
			if (surf < model->surfaces || surf >= model->surfaces + model->numsurfaces ||
				surf->numedges < 3 ||
				(unsigned int)(surf->lightmaptexturenum + 1) >= cache->lightmaps ||
				!surf->texinfo ||
				(unsigned int)surf->texinfo->materialidx >= cache->numtextures)
				continue;
			if (RSceneCache_TextureIsSky(model->textures[surf->texinfo->materialidx]))
				return true;
		}
	}

	for (i = 0; i < cache->numcachedsubmodels; i++)
	{
		const mmodel_t *sub;

		if (!(cache->cachedsubmodels[i >> 3] & (1u << (i & 7))))
			continue;
		sub = &model->submodels[i];
		if (sub->firstface < 0 || sub->numfaces < 0 ||
			sub->firstface > model->numsurfaces - sub->numfaces)
			continue;
		for (j = 0, surf = model->surfaces + sub->firstface; j < (unsigned int)sub->numfaces; j++, surf++)
		{
			if (surf->numedges < 3 ||
				(unsigned int)(surf->lightmaptexturenum + 1) >= cache->lightmaps ||
				!surf->texinfo ||
				(unsigned int)surf->texinfo->materialidx >= cache->numtextures)
				continue;
			if (RSceneCache_TextureIsSky(model->textures[surf->texinfo->materialidx]))
				return true;
		}
	}

	return false;
}

/* Legacy subviews mark lights and write the same lightmap staging data as the
 * worker. Drain every pending build/update before handing it to the main thread,
 * keeping the caches and the sleeping worker available for the main view.
 */
void RSceneCache_WaitForWorker(void)
{
	struct rscenecache_s *cache;
	if (!rscenecache.thread)
		return;
	SDL_LockMutex(rscenecache.mutex);
	for (;;)
	{
		for (cache = rscenecache.cache; cache; cache = cache->next)
			if (SDL_GetAtomicInt(&cache->status) == SCS_BUILDING)
				break;
		if (!cache && !rscenecache.processing && !rscenecache.dlightjob.cache)
			break;
		SDL_WaitCondition(rscenecache.rt_cond, rscenecache.mutex);
	}
	SDL_UnlockMutex(rscenecache.mutex);
}

void RSceneCache_AbortTeleport(void)
{
	rscenecache.teleportmain = NULL;
	rscenecache.teleportpending = false;
	rscenecache.teleportpendingmodel = NULL;
	rscenecache.drawing = NULL;
	rscenecache.doingskybox = false;
	skipsubmodels = NULL;
}

void RSceneCache_RestoreMainFromTeleport(void)
{
	if (rscenecache.teleportmain)
	{
		rscenecache.drawing = rscenecache.teleportmain;
		rscenecache.teleportmain = NULL;
		rscenecache.doingskybox = false;
		skipsubmodels = rscenecache.drawing->cachedsubmodels;
	}
}

static qboolean RSceneCache_CanDraw(void)
{
	// Cached batches use shader vertex attributes for both world and water.
	// Fall back before replacing ordinary texture chains if either path failed.
	return gl_vbo_able && gl_bmodel_vbo && gl_glsl_able &&
		r_world_program && gl_glsl_water_able;
}

static qboolean RSceneCache_WillDraw(void)
{
	return rscenecache.drawing != NULL && RSceneCache_CanDraw();
}

qboolean RSceneCache_IsDrawing(void)
{
	return RSceneCache_WillDraw();
}

qboolean RSceneCache_CanSkipWorldSky(qboolean want_skybox)
{
	struct rscenecache_s *cache = rscenecache.drawing;
	if (!cache || !RSceneCache_CanDraw())
		return false;
	if (SDL_GetAtomicInt(&cache->status) != SCS_FINISHED)
		return false;
	return want_skybox ? !cache->hassky : true;
}

static qboolean RSceneCache_HasTeleportChains(void)
{
	return rscenecache.drawing != NULL && rscenecache.drawing->teleportchains;
}

static unsigned int RSceneCache_PopcountBytes(const byte *buf, unsigned int rowbytes)
{
	unsigned int k = 0, bits = 0;
	for (; k + 8 <= rowbytes; k += 8)
	{
		uint64_t v;
		memcpy(&v, buf + k, sizeof(v));
		v = v - ((v >> 1) & 0x5555555555555555ULL);
		v = (v & 0x3333333333333333ULL) + ((v >> 2) & 0x3333333333333333ULL);
		bits += (unsigned int)((((v + (v >> 4)) & 0x0F0F0F0F0F0F0F0FULL) * 0x0101010101010101ULL) >> 56);
	}
	for (; k < rowbytes; k++)
	{
		byte a = buf[k];
		while (a) { a &= (byte)(a - 1); bits++; }
	}
	return bits;
}

static qboolean RSceneCache_PVSCoversTight(const byte *superset, unsigned int sup_bits, const byte *subset, unsigned int sub_bits, unsigned int rowbytes)
{
	unsigned int k = 0;
	/* Avoid reusing a huge whole-room cache for a tiny alcove subview. */
	if (sup_bits < sub_bits || sup_bits > sub_bits * 2 + 16)
		return false;
	for (; k + 8 <= rowbytes; k += 8)
	{
		uint64_t a, b;
		memcpy(&a, superset + k, sizeof(a));
		memcpy(&b, subset + k, sizeof(b));
		if (b & ~a)
			return false;
	}
	for (; k < rowbytes; k++)
	{
		if (subset[k] & ~superset[k])
			return false;
	}
	return true;
}

typedef struct
{
	entity_t	*ent;
	vec3_t		absmin;
	vec3_t		absmax;
} static_pvs_entry_t;

#define STATIC_PVS_CACHE_SLOTS 8

typedef struct
{
	byte *vis;
	size_t vis_bytes;
	size_t vis_cap;
	uint64_t vis_hash;
	static_pvs_entry_t *list;
	int count;
	int cap;
	unsigned int last_use;
} static_pvs_slot_t;

static uint64_t RSceneCache_HashBytes(const byte *buf, size_t len)
{
	uint64_t h = 14695981039346656037ULL;
	size_t i = 0;
	for (; i + 8 <= len; i += 8)
	{
		uint64_t v;
		memcpy(&v, buf + i, sizeof(v));
		h ^= v;
		h *= 1099511628211ULL;
	}
	for (; i < len; i++)
	{
		h ^= buf[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static void RSceneCache_CollectStaticEntities(const byte *vis, qboolean emit_particles)
{
	static const qmodel_t *cached_world = NULL;
	static int cached_modgen = -1;
	static int cached_num_statics = -1;
	static unsigned int cached_static_gen = 0;
	static unsigned int cached_use_clock = 0;
	static static_pvs_slot_t slots[STATIC_PVS_CACHE_SLOTS];
	const qboolean ctf_swap = CL_CTFPugSwapMayRun ();
	const qboolean draw_candle = (r_drawcandle.value != 0.0f);
	size_t vis_bytes = (cl.worldmodel && cl.worldmodel->numleafs > 0) ? (((size_t)cl.worldmodel->numleafs + 7u) >> 3) : 0;
	int k;

	if (!cl.num_statics || !vis || !cl.worldmodel)
		return;

	if (!ctf_swap && vis_bytes > 0)
	{
		uint64_t vis_hash = RSceneCache_HashBytes (vis, vis_bytes);
		static_pvs_slot_t *slot = NULL;
		qboolean hit = false;
		int s;

		if (cached_world != cl.worldmodel ||
			cached_modgen != mod_generation ||
			cached_num_statics != cl.num_statics ||
			cached_static_gen != cl_static_entities_gen)
		{
			for (s = 0; s < STATIC_PVS_CACHE_SLOTS; s++)
			{
				slots[s].vis_bytes = 0;
				slots[s].count = 0;
				slots[s].last_use = 0;
			}
			cached_world = cl.worldmodel;
			cached_modgen = mod_generation;
			cached_num_statics = cl.num_statics;
			cached_static_gen = cl_static_entities_gen;
			cached_use_clock = 0;
		}
		else
		{
			for (s = 0; s < STATIC_PVS_CACHE_SLOTS; s++)
			{
				if (slots[s].vis_bytes == vis_bytes &&
					slots[s].vis_hash == vis_hash &&
					slots[s].vis &&
					memcmp (slots[s].vis, vis, vis_bytes) == 0)
				{
					slot = &slots[s];
					hit = true;
					break;
				}
			}
		}

		if (!hit)
		{
			int e;
			slot = &slots[0];
			for (s = 1; s < STATIC_PVS_CACHE_SLOTS; s++)
			{
				if (slots[s].vis_bytes == 0)
				{
					slot = &slots[s];
					break;
				}
				if (slots[s].last_use < slot->last_use)
					slot = &slots[s];
			}

			if (vis_bytes > slot->vis_cap)
			{
				byte *grown = (byte *)realloc (slot->vis, vis_bytes);
				if (grown)
				{
					slot->vis = grown;
					slot->vis_cap = vis_bytes;
				}
			}
			if (cl.num_statics > slot->cap)
			{
				static_pvs_entry_t *grown = (static_pvs_entry_t *)realloc (slot->list, (size_t)cl.num_statics * sizeof(*slot->list));
				if (grown)
				{
					slot->list = grown;
					slot->cap = cl.num_statics;
				}
			}
			if (slot->vis && slot->vis_cap >= vis_bytes && slot->list && slot->cap >= cl.num_statics)
			{
				memcpy (slot->vis, vis, vis_bytes);
				slot->vis_bytes = vis_bytes;
				slot->vis_hash = vis_hash;
				slot->count = 0;

				for (e = 0; e < cl.num_statics; e++)
				{
					struct cl_static_entities_s *test = &cl.static_entities[e];
					entity_t *pent = test->ent;

					if (!pent->model)
						continue;
					if (test->num_clusters <= MAX_ENT_LEAFS)
					{
						unsigned int i;
						for (i = 0; i < test->num_clusters; i++)
							if (vis[test->clusternums[i] >> 3] & (1 << (test->clusternums[i] & 7)))
								break;
						if (i == test->num_clusters)
							continue;
					}
					slot->list[slot->count].ent = pent;
					VectorCopy (test->absmin, slot->list[slot->count].absmin);
					VectorCopy (test->absmax, slot->list[slot->count].absmax);
					slot->count++;
				}
				hit = true;
			}
		}

		if (hit && slot)
		{
			slot->last_use = ++cached_use_clock;
			for (k = 0; k < slot->count; k++)
			{
				static_pvs_entry_t *entry = &slot->list[k];
				entity_t *pent;

				if (R_CullBox (entry->absmin, entry->absmax))
					continue;
				pent = entry->ent;
				if (pent->is_client_candle && !draw_candle)
					continue;
				if (!pent->model || cl_numvisedicts >= cl_maxvisedicts)
					continue;
#ifdef PSET_SCRIPT
				if (emit_particles)
				{
					if (pent->netstate.emiteffectnum > 0)
					{
						float t = cl.time - cl.oldtime;
						vec3_t axis[3];
						if (t < 0) t = 0; else if (t > 0.1) t = 0.1;
						AngleVectors (pent->angles, axis[0], axis[1], axis[2]);
						if (pent->model->type == mod_alias)
							axis[0][2] *= -1;
						PScript_RunParticleEffectState (pent->origin, axis[0], t, cl.particle_precache[pent->netstate.emiteffectnum].index, &pent->emitstate);
					}
					else if (pent->model->emiteffect >= 0)
					{
						float t = cl.time - cl.oldtime;
						vec3_t axis[3];
						if (t < 0) t = 0; else if (t > 0.1) t = 0.1;
						AngleVectors (pent->angles, axis[0], axis[1], axis[2]);
						if (pent->model->flags & MOD_EMITFORWARDS)
						{
							if (pent->model->type == mod_alias)
								axis[0][2] *= -1;
						}
						else
							VectorScale (axis[2], -1, axis[0]);
						PScript_RunParticleEffectState (pent->origin, axis[0], t, pent->model->emiteffect, &pent->emitstate);
						if (pent->model->flags & MOD_EMITREPLACE)
							continue;
					}
				}
				else if (pent->netstate.emiteffectnum <= 0 && pent->model->emiteffect >= 0 &&
					(pent->model->flags & MOD_EMITREPLACE))
					continue;
#endif
				cl_visedicts[cl_numvisedicts++] = pent;
			}
			return;
		}
	}

	{
	int e;
	for (e = 0; e < cl.num_statics; e++)
	{
		struct cl_static_entities_s *test = &cl.static_entities[e];
		entity_t *pent = test->ent;

		if (pent->is_client_candle && !draw_candle)
			continue;

		if (pent->model && cl_numvisedicts < cl_maxvisedicts)
		{
			if (ctf_swap && CL_CTFPugSwapEntityModel(pent))
				CL_LinkStaticEnt(test);

			if (test->num_clusters<=MAX_ENT_LEAFS)
			{
				unsigned int i;
				for (i=0 ; i < test->num_clusters ; i++)
					if (vis[test->clusternums[i] >> 3] & (1 << (test->clusternums[i]&7) ))
						break;
				if (i == test->num_clusters)
					continue;	//not visible.
			}//else too many clusters, we were not tracking this ent properly. assume its visible and hope frustum checks later will stop it... they ARE frustum checked, right?

			if (R_CullBox(test->absmin, test->absmax))
				continue;

#ifdef PSET_SCRIPT
			if (emit_particles)
			{
				if (pent->netstate.emiteffectnum > 0)
				{
					float t = cl.time-cl.oldtime;
					vec3_t axis[3];
					if (t < 0) t = 0; else if (t > 0.1) t= 0.1;
					AngleVectors(pent->angles, axis[0], axis[1], axis[2]);
					if (pent->model->type == mod_alias)
						axis[0][2] *= -1;	//stupid vanilla bug
					PScript_RunParticleEffectState(pent->origin, axis[0], t, cl.particle_precache[pent->netstate.emiteffectnum].index, &pent->emitstate);
				}
				else if (pent->model->emiteffect >= 0)
				{
					float t = cl.time-cl.oldtime;
					vec3_t axis[3];
					if (t < 0) t = 0; else if (t > 0.1) t= 0.1;
					AngleVectors(pent->angles, axis[0], axis[1], axis[2]);
					if (pent->model->flags & MOD_EMITFORWARDS)
					{
						if (pent->model->type == mod_alias)
							axis[0][2] *= -1;	//stupid vanilla bug
					}
					else
						VectorScale(axis[2], -1, axis[0]);
					PScript_RunParticleEffectState(pent->origin, axis[0], t, pent->model->emiteffect, &pent->emitstate);
					if (pent->model->flags & MOD_EMITREPLACE)
						continue;
				}
			}
			else if (pent->netstate.emiteffectnum <= 0 && pent->model->emiteffect >= 0 &&
				(pent->model->flags & MOD_EMITREPLACE))
				continue;
#endif
			cl_visedicts[cl_numvisedicts++] = pent;
		}
	}
	}
}

/* Frames since a cache was last used, to pick one to recycle. Teleporter images
 * are not redrawn every frame, so their caches stay current for a while. */
static unsigned int RSceneCache_Age(const struct rscenecache_s *cache)
{
	if (cache->teleportonly && fabs(realtime - cache->teleporttime) < 0.05)
		return 0;
	return host_framecount - cache->hostframe;
}

static void RSceneCache_QueueTeleportPending(const byte *vis, unsigned int rowbytes)
{
	if (rscenecache.teleportpending || rowbytes == 0)
		return;
	if (rowbytes > rscenecache.teleportpendingpvsbytes)
	{
		byte *grown = realloc(rscenecache.teleportpendingpvs, rowbytes);
		if (grown)
		{
			rscenecache.teleportpendingpvs = grown;
			rscenecache.teleportpendingpvsbytes = rowbytes;
		}
	}
	if (rowbytes <= rscenecache.teleportpendingpvsbytes)
	{
		memcpy(rscenecache.teleportpendingpvs, vis, rowbytes);
		rscenecache.teleportpendingmodel = cl.worldmodel;
		rscenecache.teleportpending = true;
	}
}

static qboolean RSceneCache_SelectTeleportCache(const byte *vis, unsigned int rowbytes, size_t submodelbytes)
{
	struct rscenecache_s *maincache, *c, *best_spatial = NULL, *best_flat = NULL, *best = NULL;
	unsigned int sub_bits;

	if (!rscenecache.teleportmain && rscenecache.drawing)
		rscenecache.teleportmain = rscenecache.drawing;
	maincache = rscenecache.teleportmain;
	if (!maincache ||
		maincache->worldmodel != cl.worldmodel ||
		maincache->zfix != !!gl_zfix.value ||
		maincache->lightmaps != (unsigned int)(lightmap_count + 1) ||
		maincache->numtextures != (unsigned int)cl.worldmodel->numtextures)
	{
		if (rscenecache.thread)
			RSceneCache_WaitForWorker();
		rscenecache.drawing = NULL;
		return false;
	}

	sub_bits = RSceneCache_PopcountBytes(vis, rowbytes);

	/* Prefer a spatially partitioned cache so narrow oblique teleporter frusta
	 * cull batches per cell; fall back to a flat cache while one builds. */
	for (c = rscenecache.cache; c; c = c->next)
	{
		int st;
		if (c->worldmodel != cl.worldmodel || c->zfix != !!gl_zfix.value ||
			c->lightmaps != (unsigned int)(lightmap_count + 1) ||
			c->numtextures != (unsigned int)cl.worldmodel->numtextures)
			continue;
		st = SDL_GetAtomicInt(&c->status);
		if (st != SCS_FINISHED && st != SCS_COMPUTED)
			continue;
		if (c != maincache && memcmp(c->cachedsubmodels, maincache->cachedsubmodels, submodelbytes))
			continue;
		if (!RSceneCache_PVSCoversTight(c->pvs, c->pvs_bits, vis, sub_bits, rowbytes))
			continue;
		if (c->want_spatial_cells)
		{
			if (!best_spatial || c->pvs_bits < best_spatial->pvs_bits)
				best_spatial = c;
			if (c->pvs_bits == sub_bits)
				break;
		}
		else if (!best_flat || c->pvs_bits < best_flat->pvs_bits)
			best_flat = c;
	}

	if (best_spatial)
		best = best_spatial;
	else if (best_flat)
	{
		best = best_flat;
		RSceneCache_QueueTeleportPending(vis, rowbytes);
	}

	if (best)
	{
		RSceneCache_CollectStaticEntities(vis, false);
		best->hostframe = host_framecount;
		best->teleporttime = realtime;
		rscenecache.drawing = best;
		rscenecache.doingskybox = false;
		skipsubmodels = best->cachedsubmodels;
		return true;
	}

	// No live cache covers this subview's PVS. Queue a background build after
	// R_TeleportPrepare restores the main view, and drain the worker before
	// legacy R_MarkSurfaces writes shared lightmap storage.
	RSceneCache_QueueTeleportPending(vis, rowbytes);
	RSceneCache_WaitForWorker();
	rscenecache.drawing = NULL;
	return false;
}

#define RSCENECACHE_TELEPORT_MAX_CACHES 12

void RSceneCache_FinishTeleport(void)
{
	struct rscenecache_s *maincache, *cache, *oldest = NULL;
	unsigned int rowbytes, oldestage = 3, count = 0;
	size_t submodelbytes, surfacebytes;
	qboolean want_spatial_cells;

	if (!rscenecache.teleportpending)
		return;
	rscenecache.teleportpending = false;
	if (!R_TeleportActive())
		return;

	maincache = rscenecache.drawing;
	if (!maincache || !rscenecache.thread || !RSceneCache_CanDraw() || !r_scenecache.value ||
		r_fullbright_cheatsafe || r_lightmap_cheatsafe || r_drawflat_cheatsafe ||
		!cl.worldmodel || cl.worldmodel != rscenecache.teleportpendingmodel ||
		maincache->worldmodel != cl.worldmodel ||
		cl.worldmodel->numleafs < 0 || cl.worldmodel->numsubmodels < 0 || cl.worldmodel->numsurfaces < 0)
		return;

	rowbytes = (unsigned int)((cl.worldmodel->numleafs + 7) >> 3);
	if (!rowbytes || rowbytes > rscenecache.teleportpendingpvsbytes)
		return;
	submodelbytes = ((size_t)cl.worldmodel->numsubmodels + 7) >> 3;
	surfacebytes = ((size_t)cl.worldmodel->numsurfaces + 7) >> 3;
	want_spatial_cells = true;

	if (maincache->lightmaps != (unsigned int)(lightmap_count + 1) ||
		maincache->numtextures != (unsigned int)cl.worldmodel->numtextures)
		return;

	// Only queue when the worker is completely idle so we never block or delay
	// a main-view cache build or dlight job.
	{
		unsigned int pending_bits = RSceneCache_PopcountBytes(rscenecache.teleportpendingpvs, rowbytes);
		for (cache = rscenecache.cache; cache; cache = cache->next)
		{
			int st = SDL_GetAtomicInt(&cache->status);
			if (st == SCS_BUILDING)
				return;
			if (cache->worldmodel == cl.worldmodel)
			{
				count++;
				if (st != SCS_DISCARDED &&
					cache->zfix == !!gl_zfix.value &&
					cache->lightmaps == (unsigned int)(lightmap_count + 1) &&
					cache->numtextures == (unsigned int)cl.worldmodel->numtextures &&
					cache->want_spatial_cells == want_spatial_cells &&
					!memcmp(cache->cachedsubmodels, maincache->cachedsubmodels, submodelbytes) &&
					RSceneCache_PVSCoversTight(cache->pvs, cache->pvs_bits, rscenecache.teleportpendingpvs, pending_bits, rowbytes))
					return; // already covered
			}
		}
	}

	SDL_LockMutex(rscenecache.mutex);
	if (rscenecache.processing || rscenecache.dlightjob.cache)
	{
		SDL_UnlockMutex(rscenecache.mutex);
		return;
	}
	SDL_UnlockMutex(rscenecache.mutex);

	for (cache = rscenecache.cache; cache; cache = cache->next)
	{
		unsigned int age;
		if (cache == maincache || cache->worldmodel != cl.worldmodel)
			continue;
		if (cache->lightmaps != (unsigned int)(lightmap_count + 1) ||
			cache->numtextures != (unsigned int)cl.worldmodel->numtextures)
			continue;
		if (SDL_GetAtomicInt(&cache->status) == SCS_DISCARDED)
		{
			oldest = cache;
			break;
		}
		age = RSceneCache_Age(cache);
		if (age >= oldestage)
		{
			oldestage = age;
			oldest = cache;
		}
	}

	if (oldest)
	{
		unsigned int e;
		cache = oldest;
		for (e = 0; e < cache->numtextures * cache->lightmaps * 2; e++)
			cache->batches[e].numidx = 0;
		cache->drawtexturecount = 0;
		cache->hassky = false;
		if (cache->drawtextureflags)
			memset(cache->drawtextureflags, 0, cache->numtextures * sizeof(*cache->drawtextureflags));
	}
	else if (count < RSCENECACHE_TELEPORT_MAX_CACHES)
	{
		size_t batchcount, cachesize, numtextures, numlightmaps;
		numtextures = (size_t)cl.worldmodel->numtextures;
		numlightmaps = (size_t)(lightmap_count + 1);
		if (numlightmaps && numtextures > ((size_t)-1) / numlightmaps / 2)
			return;
		batchcount = numtextures * numlightmaps * 2;
		cachesize = offsetof(struct rscenecache_s, batches);
		if (batchcount > ((size_t)-1 - cachesize) / sizeof(*cache->batches))
			return;
		cachesize += sizeof(*cache->batches) * batchcount;
		if (numtextures > ((size_t)-1 - cachesize) / sizeof(*cache->drawtextures))
			return;
		cachesize += sizeof(*cache->drawtextures) * numtextures;
		if (numtextures > (size_t)-1 - cachesize)
			return;
		cachesize += numtextures * sizeof(*cache->drawtextureflags);
		if ((size_t)rowbytes > (size_t)-1 - cachesize)
			return;
		cachesize += rowbytes;
		if (submodelbytes > (size_t)-1 - cachesize)
			return;
		cachesize += submodelbytes;
		if (surfacebytes > (size_t)-1 - cachesize)
			return;
		cachesize += surfacebytes;

		cache = calloc(1, cachesize);
		if (!cache)
			return;
		cache->next = rscenecache.cache;
		rscenecache.cache = cache;
		cache->lightmaps = lightmap_count + 1;
		cache->numtextures = cl.worldmodel->numtextures;
		cache->drawtextures = (unsigned int *)&cache->batches[batchcount];
		cache->drawtextureflags = (byte *)(cache->drawtextures + cache->numtextures);
		cache->pvs = cache->drawtextureflags + cache->numtextures;
		cache->worldmodel = cl.worldmodel;
		cache->cachedsubmodels = cache->pvs + rowbytes;
		cache->visitedsurfs = cache->cachedsubmodels + submodelbytes;
		cache->numcachedsubmodels = cl.worldmodel->numsubmodels;
	}
	else
		return;

	rscenecache_lastdlights.valid = false;
	SDL_SetAtomicInt(&cache->status, SCS_BUILDING);
	VectorCopy(r_origin, cache->pos);
	cache->hostframe = host_framecount;
	cache->teleporttime = realtime;
	cache->zfix = !!gl_zfix.value;
	cache->teleportonly = true;
	cache->want_spatial_cells = want_spatial_cells;
	cache->spatial_ready = false;
	memcpy(cache->pvs, rscenecache.teleportpendingpvs, rowbytes);
	cache->pvs_bits = RSceneCache_PopcountBytes(cache->pvs, rowbytes);
	memcpy(cache->cachedsubmodels, maincache->cachedsubmodels, submodelbytes);
	memset(cache->visitedsurfs, 0, surfacebytes);
	RSceneCache_CopyDlights(cache->dlights, cl_dlights, countof(cache->dlights));
	cache->time = cl.time;
	cache->flashblend = !!gl_flashblend.value;
	cache->oldskyleaf = !!r_oldskyleaf.value;
	cache->dynamic = !!r_dynamic.value;
	cache->dlightframecount = r_framecount;
	R_LightmapBuildState_Snapshot(&cache->lightmapstate);
	cache->hassky = false;

	SDL_LockMutex(rscenecache.mutex);
	if (!rscenecache.processing && !rscenecache.dlightjob.cache)
	{
		rscenecache.processing = cache;
		SDL_SignalCondition(rscenecache.wt_cond);
	}
	else
		SDL_SetAtomicInt(&cache->status, SCS_DISCARDED);
	SDL_UnlockMutex(rscenecache.mutex);
}

static qboolean RSceneCache_Queue(byte *vis)
{
//	int type = 0;
	struct rscenecache_s *cache, *best = NULL, *building, *anybuilding;
	float bdist=FLT_MAX, d;	//bdist should match fatpvs size, so we don't have invisible walls.
	vec3_t offset;
	unsigned int rowbytes = (cl.worldmodel->numleafs+7)>>3;
	size_t submodelbytes, surfacebytes;
	int e;
	qboolean grass_blades_active;
	qboolean queuedbuild = false;	// woods #scenecachedlights
	qboolean stylechanged = false;	//tb -- lightstyle tick needs a lightmap-only refresh
	static int settingconflict;

	static int old_lightstylevalue[countof(d_lightstylevalue)];
	byte *bakesubmodels;

	skipsubmodels = NULL;
	// Cached indices address the shared brush VBO and require the shader paths.
	if (!RSceneCache_CanDraw())
	{
		if (rscenecache.thread)
			RSceneCache_Shutdown();
		rscenecache.drawing = NULL;
		rscenecache.teleportmain = NULL;
		return false;
	}

	if (cl.worldmodel->numsubmodels < 0 || cl.worldmodel->numsurfaces < 0)
		return false;
	submodelbytes = ((size_t)cl.worldmodel->numsubmodels + 7) >> 3;
	surfacebytes = ((size_t)cl.worldmodel->numsurfaces + 7) >> 3;

	if (r_teleport_view)
		return RSceneCache_SelectTeleportCache(vis, rowbytes, submodelbytes);
	if (rscenecache.teleportmain)
	{
		// R_TeleportPrepare restores the main view and its entity list, then
		// rebuilds its chains. Reuse its cache without emitting particles or
		// queuing lighting/build work a second time in the same view.
		rscenecache.drawing = rscenecache.teleportmain;
		rscenecache.teleportmain = NULL;
		rscenecache.doingskybox = false;
		return true;
	}
	rscenecache.drawing = NULL;	//still need to figure out which cache to use.
	if (!*r_scenecache.string)
		r_scenecache.value = 1;	//consistency with FTE's 'auto' seting.
	if (!r_scenecache.value)
	{
		settingconflict = -1;

		if (rscenecache.thread)
			RSceneCache_Shutdown();
		return false;
	}
	else if (r_fullbright_cheatsafe || r_lightmap_cheatsafe || r_drawflat_cheatsafe)
	{	//r_drawflat cannot possibly work with this. we do not track how many tris there were per surface so you'd be colouring tris rather than surfs, but maybe that's whats actually important... anyway, debug features don't need to be fast. NOTE: QuakeWorld engines have a different interpretation of drawflat - showing block colours based on surface angles, which could be done via glsl, but its not really an nq/qs thing so just use the legacy path.
		//r_fullbright could just use a white texture, or glsl, but its ugly and doesn't deserve to be fast!..
		//r_lightmap would want to force the glsl, could be generic, but its a debug feature that we don't really care about.
		if (settingconflict!=true)
			settingconflict=true, Con_Printf("r_scenecache: Disabling due to conflicting settings\n");

		if (rscenecache.thread)
			RSceneCache_Shutdown();
		return false;
	}
	//Note: r_dynamic is meant to work, but doesn't update as fast as you'd like (eg dlights).
	else if (settingconflict!=false)
		settingconflict=false, Con_DPrintf("r_scenecache: Enabled\n");

	//we're not walking leafs here, so we need to handle static ents specially. and before the following loop...
	RSceneCache_CollectStaticEntities(vis, true);

	//okay, now figure out which bmodels we can bake into the cache
	bakesubmodels = alloca(submodelbytes);
	memset(bakesubmodels, 0, submodelbytes);
	grass_blades_active = R_GrassBladesActive();
	if (r_scenecache.value != 2 && r_drawentities.value)
	for (e = 0; e < cl_numvisedicts; e++)
	{
		entity_t *ent = cl_visedicts[e];
		size_t m;
		if ((r_refdef.csqc.viewentity_override && R_HideExteriorEntity(ent)) ||
			!ent->model || ent->model->submodelof != cl.worldmodel ||	//we only want submodels of the world here.
			ent->csqc_renderflags ||
			ent->origin[0]||ent->origin[1]||ent->origin[2] ||	//can only bake them if they're in the identity position. :(
			ent->angles[0]||ent->angles[1]||ent->angles[2] ||	//and not rotated
			(ent->eflags&EFLAGS_VIEWMODEL) ||	//viewmodel etc screws with origins.
			ent->frame ||	//don't bother tracking toggled textures here.
			ent->alpha!=0 ||	//transparent stuff would need extra batches, which gets awkward and misordered.
			ent->effects)	//weird stuff like EF_ADDITIVE/EF_FULLBRIGHT. probably not used on submodels anyway.
			continue;	//nope, can't bake it.
		if (ent->is_static && R_BrushModelZFix (ent))
			continue;	// the cache can only draw submodels at their original position
		if (grass_blades_active && R_GrassEntityAllowsGrass(ent) &&
			R_GrassPresenceCacheHasBladeSurfaces(R_GrassGetPresenceCache(ent->model, true)))
			continue;	//keep grass-bearing bmodels in the normal entity path.
		//okay, we want to bake this one.
		m = ent->model->submodelidx;
		bakesubmodels[m>>3] |= (1u<<(m&7));
	}

	const qboolean want_spatial_cells = (!cl.worldmodel->visdata || r_novis.value != 0.0f || r_refdef.csqc.projection.orthographic);

	for (building = NULL, anybuilding = NULL, cache = rscenecache.cache; cache; cache = cache->next)
	{
		int status = SDL_GetAtomicInt(&cache->status);

		// Lightstyle updates read the visited surfaces of every cache for this
		// world, including builds that cannot draw this view.
		if (status == SCS_BUILDING)
			anybuilding = cache;

		if (cache->worldmodel != cl.worldmodel || cache->zfix != !!gl_zfix.value)
		{	//this cache is completely unsuitable.
			if (status == SCS_BUILDING && !cache->teleportonly)
				building = cache;
			continue;
		}
		if (status == SCS_DISCARDED)
			continue;
		if (cache->lightmaps != (unsigned int)(lightmap_count + 1) ||
			cache->numtextures != (unsigned int)cl.worldmodel->numtextures ||
			cache->want_spatial_cells != want_spatial_cells)
			continue;

		if (!memcmp(cache->pvs, vis, rowbytes))
		{
			qboolean matching_submodels = !memcmp(cache->cachedsubmodels, bakesubmodels, submodelbytes);

			// Portal-only caches can serve the main view with an exact key.
			if (cache->teleportonly && !matching_submodels)
				continue;
			VectorCopy(r_origin, cache->pos);
			if (status == SCS_BUILDING)
			{
				building = cache;
				if (!best)
					best = cache;
			}
			else if (matching_submodels)
			{
				best = cache;
				break;
			}
			else if (bdist > 100)
			{
				best = cache;
				bdist = 100;
			}
			continue;
		}

		if (cache->teleportonly)
			continue;
		if (status == SCS_BUILDING)
		{
			building = cache;
			continue;
		}

		VectorSubtract(r_origin, cache->pos, offset);
		d = DotProduct(offset,offset);
		if (memcmp(cache->cachedsubmodels, bakesubmodels, submodelbytes))
			d += 100;
		if (d < bdist)
			bdist = d, best = cache;
	}

	// An exact hit ends the draw search early. Check the unseen tail for
	// builds before allowing a lightstyle or dynamic light update.
	if (cache && !anybuilding)
		for (anybuilding = cache->next;
			anybuilding && SDL_GetAtomicInt(&anybuilding->status) != SCS_BUILDING;
			anybuilding = anybuilding->next)
			;

	if (!r_dynamic.value)
		old_lightstylevalue[0] = INT_MIN;	//something that'll force a regen pretty soon...
	else
	{
		if (!anybuilding)
		{	//tb -- a lightstyle tick only changes lightmap texels, never geometry
			//or indices, so it no longer invalidates the cache. The worker
			//refreshes the affected lightmaps instead; see the job below.
			if (RSceneCache_UsedLightstylesChanged(old_lightstylevalue, d_lightstylevalue))
				stylechanged = true;
			//woods #scenecachedlights -- dlights no longer invalidate the cache (which forced
			//a full rebuild + EBO upload every frame while a quad/pent glow, rocket or muzzle
			//flash was live); RSceneCache_QueueDlightUpdate below patches the lightmaps in place.
		}
	}

	if (!best || (!cache && !building))
	{	//no perfect matches. build a new one.
		struct rscenecache_s *oldest = NULL;
		unsigned int oldestage = 3, a;

		queuedbuild = true;	// woods #scenecachedlights -- worker will own surf dlight state this frame
		rscenecache_lastdlights.valid = false;	// woods #dlightskip -- the build relights from its own snapshot
		//tb -- a rebuild deliberately does NOT consume a pending lightstyle
		//tick. It relights the surfaces *it* visits; another live cache -- a
		//skyroom especially -- draws from the same shared lightmaps and would
		//keep stale light. Leaving the tick pending makes the next quiet frame
		//sweep the union of live caches; surfaces this build already relit
		//early-out there on cached_light and cost almost nothing.

		if (rscenecache.thread)
		{	//we already had one queued? don't wait for TWO frames!
			SDL_LockMutex(rscenecache.mutex);
			if (rscenecache.processing)
			{
				SDL_SetAtomicInt(&rscenecache.processing->status, SCS_DISCARDED);
				rscenecache.processing = NULL;
			}
			SDL_UnlockMutex(rscenecache.mutex);
		}

		for (cache = rscenecache.cache; cache; cache = cache->next)
		{
			if (SDL_GetAtomicInt(&cache->status) == SCS_BUILDING ||	//worker still has it.
				cache == best)						//we're falling back on it...
				continue;
			if (cache->worldmodel != cl.worldmodel)
				continue;

			if (cache->lightmaps != (unsigned int)(lightmap_count + 1) ||
				cache->numtextures != (unsigned int)cl.worldmodel->numtextures)
				continue;	//allocation sizes changed...

			if (SDL_GetAtomicInt(&cache->status) == SCS_DISCARDED)
			{	//this one is fine.
				oldest = cache;
				break;
			}

			a = RSceneCache_Age(cache);	//keep it current
			if (a >= oldestage)
				a = oldestage, oldest = cache;
		}

		if (oldest)
		{	//we found an old one, yay us.
			struct rscenecache_s **link;
			cache = oldest;
			for (link = &rscenecache.cache; *link; )
			{
				if (*link == cache)
				{
					*link = cache->next;	//unlink it...
					cache->next = rscenecache.cache;	//and relink at head so its favoured.
					rscenecache.cache = cache;
					break;
				}
				link = &(*link)->next;
			}

			unsigned int e;
			for (e = 0; e < cache->numtextures*cache->lightmaps*2; e++)
				cache->batches[e].numidx = 0;
			cache->drawtexturecount = 0;
			cache->hassky = false;
			if (cache->drawtextureflags)
				memset(cache->drawtextureflags, 0, cache->numtextures * sizeof(*cache->drawtextureflags));
		}
		else
		{	//allocate some new memory for it.
			size_t batchcount, cachesize, numtextures, numlightmaps;

			numtextures = (size_t)cl.worldmodel->numtextures;
			numlightmaps = (size_t)(lightmap_count + 1);
			if (numlightmaps && numtextures > ((size_t)-1) / numlightmaps / 2)
				return false;
			batchcount = numtextures * numlightmaps * 2;

			cachesize = offsetof(struct rscenecache_s, batches);
			if (batchcount > ((size_t)-1 - cachesize) / sizeof(*cache->batches))
				return false;
			cachesize += sizeof(*cache->batches) * batchcount;
			if (numtextures > ((size_t)-1 - cachesize) / sizeof(*cache->drawtextures))
				return false;
			cachesize += sizeof(*cache->drawtextures) * numtextures;
			if (numtextures > (size_t)-1 - cachesize)
				return false;
			cachesize += numtextures * sizeof(*cache->drawtextureflags);
			if ((size_t)rowbytes > (size_t)-1 - cachesize)
				return false;
			cachesize += rowbytes;
			if (submodelbytes > (size_t)-1 - cachesize)
				return false;
			cachesize += submodelbytes;
			if (surfacebytes > (size_t)-1 - cachesize)
				return false;
			cachesize += surfacebytes;

			cache = calloc(1, cachesize);
			if (!cache)
				return false;
					//link it, cos we might as well.
			cache->next = rscenecache.cache;
			rscenecache.cache = cache;

			cache->lightmaps = lightmap_count+1;	//FIXME use texture arrays for the lightmaps, keep this at 2.
			cache->numtextures = cl.worldmodel->numtextures;	//FIXME: merge textures into same-dimensions arrays
			cache->drawtextures = (unsigned int *)&cache->batches[batchcount];
			cache->drawtextureflags = (byte *)(cache->drawtextures + cache->numtextures);
			cache->pvs = cache->drawtextureflags + cache->numtextures;
			cache->worldmodel = cl.worldmodel;
			cache->cachedsubmodels = cache->pvs + rowbytes;
			cache->visitedsurfs = cache->cachedsubmodels + submodelbytes;
			cache->numcachedsubmodels = cl.worldmodel->numsubmodels;
		}

		SDL_SetAtomicInt(&cache->status, SCS_BUILDING);
		VectorCopy(r_origin, cache->pos);	//might as well overwrite its origin
		cache->hostframe = host_framecount;
		cache->zfix = !!gl_zfix.value;
		cache->teleportonly = false;
		cache->want_spatial_cells = want_spatial_cells;
		cache->spatial_ready = false;
		memcpy(cache->pvs, vis, rowbytes);
		cache->pvs_bits = RSceneCache_PopcountBytes(cache->pvs, rowbytes);
		memcpy(cache->cachedsubmodels, bakesubmodels, submodelbytes);
		memset(cache->visitedsurfs, 0, surfacebytes);
		RSceneCache_CopyDlights(cache->dlights, cl_dlights, countof(cache->dlights));
		cache->time = cl.time;
		cache->flashblend = !!gl_flashblend.value;
		cache->oldskyleaf = !!r_oldskyleaf.value;
		cache->dynamic = !!r_dynamic.value;
		cache->dlightframecount = r_framecount;
		R_LightmapBuildState_Snapshot(&cache->lightmapstate);
		cache->hassky = skyroom_enabled ? RSceneCache_InputsHaveSky(cache) : false;

		//create the worker if it doesn't exist...
		if (!rscenecache.thread)
		{
			rscenecache.die = false;	//just in case...
			rscenecache.mutex = SDL_CreateMutex();
			rscenecache.wt_cond = SDL_CreateCondition();
			rscenecache.rt_cond = SDL_CreateCondition();
			if (!rscenecache.mutex || !rscenecache.wt_cond || !rscenecache.rt_cond)
			{
				Con_DWarning("RSceneCache: failed to create worker synchronization: %s\n", SDL_GetError());
				r_scenecache.value = 0;
				RSceneCache_Shutdown();
				return false;
			}
			SDL_LockMutex(rscenecache.mutex);
			rscenecache.thread = SDL_CreateThread(RSceneCache_Thread, "scenecache", NULL);
			if (!rscenecache.thread)
			{
				SDL_UnlockMutex(rscenecache.mutex);
				Con_DWarning("RSceneCache: failed to create worker thread: %s\n", SDL_GetError());
				r_scenecache.value = 0;	//force it off...
				RSceneCache_Shutdown();
				return false;
			}
			SDL_WaitCondition(rscenecache.rt_cond, rscenecache.mutex);
			SDL_UnlockMutex(rscenecache.mutex);
			//the thread is now at a known position.
		}

		//get the worker to start processing it
		SDL_LockMutex(rscenecache.mutex);
		//oh noes! its processing something else and we have no other queue!
		while(rscenecache.processing)
		{
//			double t = Sys_DoubleTime();
			SDL_WaitCondition(rscenecache.rt_cond, rscenecache.mutex);
//			t = Sys_DoubleTime()-t;
//			Con_Printf("Scenecache prewait (%f)\n", t*1000);
		}
		rscenecache.processing = cache;
		SDL_SignalCondition(rscenecache.wt_cond);
		SDL_UnlockMutex(rscenecache.mutex);
	}
	if (best)
	{
//		if (best->status == SCS_BUILDING)
//			Con_Printf("Scenecache is gonna wait\n");
		cache = best;
	}
	if (!cache)
	{	//this should be unreachable...
		if (rscenecache.thread)
			RSceneCache_Shutdown();
	}
	else
		cache->hostframe = host_framecount;	//keep it current

	rscenecache.drawing = cache;
	rscenecache.doingskybox = false;

	//woods #scenecachedlights -- with no rebuild queued or in flight, have the
	//worker patch active dlights into the shared lightmaps instead of rebuilding.
	//tb -- and lightstyle ticks, for the same reason.
	if (cache && !queuedbuild && !anybuilding && SDL_GetAtomicInt(&cache->status) != SCS_BUILDING)
	{
		if (RSceneCache_QueueDlightUpdate (cache, stylechanged) && stylechanged)
		{	//only advance the reference values once the worker has actually taken
			//the job, so a tick dropped while it was busy is re-offered next frame
			//with the newest values rather than being lost.
			memcpy(old_lightstylevalue, d_lightstylevalue, sizeof(old_lightstylevalue));
		}
	}
	//tb -- deliberately no 'else': when a rebuild is in flight the tick stays
	//pending. The rebuild only covers its own visited set, so the union sweep
	//still has to run for the other live caches.

	return !!cache;
}
static void RSceneCache_Uncache(struct rscenecache_s *cache)
{
	size_t i;
	if (SDL_GetAtomicInt(&cache->status) == SCS_BUILDING && rscenecache.thread)
	{
		SDL_LockMutex(rscenecache.mutex);
		while(SDL_GetAtomicInt(&cache->status) == SCS_BUILDING)	//thread still has it...
			SDL_WaitCondition(rscenecache.rt_cond, rscenecache.mutex);
		SDL_UnlockMutex(rscenecache.mutex);
	}
	if (rscenecache.drawing == cache)
		rscenecache.drawing = NULL;
	if (rscenecache.teleportmain == cache)
		rscenecache.teleportmain = NULL;
	// woods #scenecachedlights -- a dlight job may still be reading this cache
	if (rscenecache.thread)
	{
		SDL_LockMutex(rscenecache.mutex);
		while (rscenecache.dlightjob.cache == cache)
			SDL_WaitCondition(rscenecache.rt_cond, rscenecache.mutex);
		SDL_UnlockMutex(rscenecache.mutex);
	}
	if (cache->litsurfs)
		free(cache->litsurfs);
	if (cache->teleports)
		free(cache->teleports);
	if (cache->cellranges)
		free(cache->cellranges);
	if (cache->drawbatch_slots)
		free(cache->drawbatch_slots);
	if (cache->drawtex_firstbatch)
		free(cache->drawtex_firstbatch);
	if (cache->drawtex_batchcount)
		free(cache->drawtex_batchcount);
	for (i = 0; i < cache->numtextures*cache->lightmaps*2; i++)
		if (cache->batches[i].idx)
			free(cache->batches[i].idx);
	GL_DeleteBuffersFunc(1, &cache->ebo);
	free(cache);
}

static qboolean RSceneCache_TextureIsSky(const texture_t *tex)
{
	return tex && tex->name[0] == 's' && tex->name[1] == 'k' && tex->name[2] == 'y';
}

static void RSceneCache_UpdateDrawTextureList(struct rscenecache_s *cache)
{
	unsigned int texnum, j, slots_per_tex;
	size_t total_nonempty = 0;

	if (!cache || !cache->drawtextures || !cache->drawtextureflags)
		return;

	cache->drawtexturecount = 0;
	cache->present_texflags = 0;
	cache->compact_batches_ready = false;
	cache->hassky = false;
	memset(cache->drawtextureflags, 0, cache->numtextures * sizeof(*cache->drawtextureflags));

	slots_per_tex = cache->lightmaps * 2;
	for (texnum = 0; texnum < cache->numtextures; texnum++)
	{
		texture_t *tex = cache->worldmodel->textures[texnum];
		byte flags = 0;
		unsigned int tex_nonempty = 0;
		size_t base = (size_t)texnum * slots_per_tex;
		if (!tex)
			continue;
		for (j = 0; j < slots_per_tex; j++)
			if (cache->batches[base + j].numidx)
				tex_nonempty++;
		if (!tex_nonempty)
			continue;
		if (tex->name[0] == '*')
		{
			flags = RSCENECACHE_TEX_WATER;
			if (!tex->teleporter)
				flags |= RSCENECACHE_TEX_WATER_NONTELE;
			if (!tex->tele_normal)
				flags |= RSCENECACHE_TEX_WATER_CACHED;
		}
		else
			flags = RSCENECACHE_TEX_WORLD;

		if (RSceneCache_TextureIsSky(tex))
		{
			flags |= RSCENECACHE_TEX_SKY;
			cache->hassky = true;
		}

		cache->drawtextures[cache->drawtexturecount++] = texnum;
		cache->drawtextureflags[texnum] = flags;
		cache->present_texflags |= flags;
		total_nonempty += tex_nonempty;
	}

	if (cache->drawtexturecount > cache->max_drawtex_meta)
	{
		unsigned int *fb = (unsigned int *)realloc(cache->drawtex_firstbatch, cache->drawtexturecount * sizeof(*fb));
		unsigned int *bc = (unsigned int *)realloc(cache->drawtex_batchcount, cache->drawtexturecount * sizeof(*bc));
		if (fb && bc)
		{
			cache->drawtex_firstbatch = fb;
			cache->drawtex_batchcount = bc;
			cache->max_drawtex_meta = cache->drawtexturecount;
		}
		else
		{
			if (fb) cache->drawtex_firstbatch = fb;
			if (bc) cache->drawtex_batchcount = bc;
		}
	}
	if (total_nonempty > cache->max_drawbatch_slots)
	{
		unsigned int *slots = (unsigned int *)realloc(cache->drawbatch_slots, total_nonempty * sizeof(*slots));
		if (slots)
		{
			cache->drawbatch_slots = slots;
			cache->max_drawbatch_slots = total_nonempty;
		}
	}
	if (cache->drawtex_firstbatch && cache->drawtex_batchcount && cache->drawbatch_slots &&
		cache->max_drawtex_meta >= cache->drawtexturecount && cache->max_drawbatch_slots >= total_nonempty)
	{
		unsigned int ti, cursor = 0;
		for (ti = 0; ti < cache->drawtexturecount; ti++)
		{
			size_t base = (size_t)cache->drawtextures[ti] * slots_per_tex;
			unsigned int start = cursor;
			for (j = 0; j < slots_per_tex; j++)
				if (cache->batches[base + j].numidx)
					cache->drawbatch_slots[cursor++] = j;
			cache->drawtex_firstbatch[ti] = start;
			cache->drawtex_batchcount[ti] = cursor - start;
		}
		cache->compact_batches_ready = true;
	}
}

void RSceneCache_Cleanup(qmodel_t *mod)
{
	struct rscenecache_s **link, *cache;

	if (rscenecache.teleportpendingmodel == mod)
	{
		rscenecache.teleportpending = false;
		rscenecache.teleportpendingmodel = NULL;
	}

	RSceneCache_ResetLightstyleTracking(mod);

	for (link = &rscenecache.cache; (cache=*link); )
	{
		if (cache->worldmodel == mod)
		{
			*link = cache->next;
			RSceneCache_Uncache(cache);
		}
		else
			link = &cache->next;
	}

	RSceneCache_ResetDlightTracking(mod);	// woods #scenecachedlights -- the surf pointers die with the model
}
static void RSceneCache_Finish(struct rscenecache_s *cache)
{
#define USEMAPBUFFER
	unsigned int i;
	int status;
	size_t numidx = 0;
#ifdef USEMAPBUFFER
	byte *ebomem = NULL;
#endif
	if (!gl_vbo_able || !gl_bmodel_vbo)
		return;

	if (SDL_SetAtomicInt(&rscenecache_worker_warning, false))
		Con_DWarning("RSceneCache: worker skipped invalid or oversized surface data\n");

	status = SDL_GetAtomicInt(&cache->status);
	// Acquire the worker mutex before the first consumption of published cache
	// fields. Finished and discarded caches are already owned by the main thread,
	// so avoid paying for this lock on every subsequent frame.
	if (rscenecache.thread &&
		(status == SCS_BUILDING || status == SCS_COMPUTED))
	{
		qboolean blocked = false;

		SDL_LockMutex(rscenecache.mutex);
		while(SDL_GetAtomicInt(&cache->status) == SCS_BUILDING)
		{
			blocked = true;
			SDL_WaitCondition(rscenecache.rt_cond, rscenecache.mutex);
		}
		status = SDL_GetAtomicInt(&cache->status);
		SDL_UnlockMutex(rscenecache.mutex);

		if (blocked)
		{
		}
	}

	switch(status)
	{
	case SCS_BUILDING:
		break;
	case SCS_COMPUTED:
		//worker thread finished, but GL threading issues mean it didn't build our EBO (which can be a significant boost)
		if (gl_vbo_able)
		{
			for (i = 0, numidx = 0; i < cache->numtextures*cache->lightmaps*2; i++)
				numidx += cache->batches[i].numidx;

			if (!cache->ebo)
				GL_GenBuffersFunc(1, &cache->ebo);
			GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, cache->ebo); // indices come from client memory!
			GL_BufferDataFunc(GL_ELEMENT_ARRAY_BUFFER, numidx*sizeof(unsigned int), NULL,  GL_STATIC_DRAW);
#ifdef USEMAPBUFFER
			if (GL_MapBufferFunc && GL_UnmapBufferFunc)
				ebomem = GL_MapBufferFunc(GL_ELEMENT_ARRAY_BUFFER, GL_WRITE_ONLY);
#endif
		}
		for (i = 0, numidx = 0; i < cache->numtextures*cache->lightmaps*2; i++)
		{
			if (gl_vbo_able)
			{
				cache->batches[i].eboidx = (unsigned int*)(numidx*sizeof(*cache->batches[i].idx));
				if (cache->batches[i].numidx)
				{
#ifdef USEMAPBUFFER
					if (ebomem)
						memcpy(ebomem+(uintptr_t)cache->batches[i].eboidx, cache->batches[i].idx, cache->batches[i].numidx*sizeof(*cache->batches[i].idx));
					else
						GL_BufferSubDataFunc(GL_ELEMENT_ARRAY_BUFFER, numidx*sizeof(*cache->batches[i].idx), cache->batches[i].numidx*sizeof(*cache->batches[i].idx), cache->batches[i].idx);
#else
					GL_BufferSubDataFunc(GL_ELEMENT_ARRAY_BUFFER, numidx*sizeof(*cache->batches[i].idx), cache->batches[i].numidx*sizeof(*cache->batches[i].idx), cache->batches[i].idx);
#endif
				}
				//leave the memory allocated to avoid all the reallocs if it gets reused. the cache will still need freeing later anyway.
			}
			else
				cache->batches[i].eboidx = cache->batches[i].idx;	//lame
			numidx += cache->batches[i].numidx;
		}
#ifdef USEMAPBUFFER
		if (gl_vbo_able && ebomem)
			GL_UnmapBufferFunc(GL_ELEMENT_ARRAY_BUFFER);
#endif
		RSceneCache_UpdateDrawTextureList(cache);
		SDL_SetAtomicInt(&cache->status, SCS_FINISHED);


		for (i=0, cache = rscenecache.cache; cache; cache = cache->next)
			i++;
		break;
	case SCS_FINISHED:
	case SCS_DISCARDED:	//shouldn't be here...
		break;
	}

	if (SDL_SetAtomicInt(&rscenecache.processed, false))
	{	//make sure lightmaps are updated when we can.
		// woods #scenecachedlights -- safe to run every frame, even while a
		// worker job is mid-flight: R_LightmapMarkDirtyRect only publishes a
		// rect after its staging bytes are written, and R_UploadLightmap
		// snapshots-and-clears the rect lists under the same lock, so a
		// concurrent upload takes the finished surfaces and leaves the rest
		// marked for the next frame. (An earlier fix deferred this upload until
		// the worker went idle, but with a dlight near the view a job is in
		// flight nearly every frame, so uploads starved and lighting visibly
		// trailed the glow.) Clear processed before uploading - the worker sets
		// it after marking, so a set we overlap with just means one redundant
		// upload next frame rather than a lost one.
		lightmaps_skipupdates = false;
		R_UploadLightmaps();
		lightmaps_skipupdates = true;
	}
}
static void RSceneCache_MarkTeleportSurfaces(void)
{
	struct rscenecache_s *cache = rscenecache.drawing;
	size_t i;
	if (!cache || !gl_vbo_able || !gl_bmodel_vbo)
		return;
	cache->teleportchains = false;
	if (!R_TeleportActive() || skyroom_drawing || r_powcam_drawing || r_drawflat_cheatsafe || r_lightmap_cheatsafe) // woods #powcam
		return;
	RSceneCache_Finish(cache);
	if (SDL_GetAtomicInt(&cache->status) != SCS_FINISHED || !cache->teleportscomplete)
		return;
	cache->teleportchains = true;
	// Only the portal faces need per-view culling and planes. Everything else
	// continues to use the cached index batches, including baked brush models.
	for (i = 0; i < cache->numteleports; i++)
	{
		msurface_t *surf = cache->teleports[i];
		if (surf->visframe == r_visframecount)
			continue;
		surf->visframe = r_visframecount;
		if (!R_CullBox(surf->mins, surf->maxs) && !R_BackFaceCull(surf))
			R_ChainSurface(surf, chain_world);
	}
}

static void RSceneCache_Draw(qboolean water)
{
	struct rscenecache_s *cache = rscenecache.drawing;
	unsigned int i, j, ti;
	texture_t *tex;
	int b;
	int mode;
	GLuint lastprog = (GLuint)-1;
	float alpha = 0;
	const int overbright = !!gl_overbright.value;
	const int wide10bits = (gl_lightmap_format == GL_RGB10_A2);
	const float lightmapscale = (overbright ? 2.0f : 1.0f) * (wide10bits ? 4.0f : 1.0f);
	const byte wantedtexture = water ? RSCENECACHE_TEX_WATER : RSCENECACHE_TEX_WORLD;
	const qboolean caustics_enabled = (gl_caustics.value > 0 && underwatertexture != NULL);
	const qboolean grass_surface_active = R_SurfaceGrassActive();
	const int fog_mode = Fog_GetMode();
	qboolean world_init[2] = { false, false }; // 0 = opaque, 1 = alphatest
	int cur_fb[2] = { -1, -1 };
	int cur_grass[2] = { -1, -1 };
	int cur_caustics[2] = { -1, -1 };
	int cur_alphatest = -1;
	int last_lm = -1;
	qboolean lm_attrib_enabled = true;
	float last_water_alpha[2] = { -1.0f, -1.0f };
	uint64_t vis_cells = 0;

	if (!cache || !RSceneCache_CanDraw())
	{
		skipsubmodels = NULL;
		return;
	}
	RSceneCache_Finish(cache);
	if (SDL_GetAtomicInt(&cache->status) != SCS_FINISHED)
	{
		skipsubmodels = NULL;
		return;
	}
	skipsubmodels = cache->cachedsubmodels;

	if (water)
	{
		byte need = r_teleport_view ? RSCENECACHE_TEX_WATER_NONTELE :
			(cache->teleportchains ? RSCENECACHE_TEX_WATER_CACHED : RSCENECACHE_TEX_WATER);
		if (!(cache->present_texflags & need))
			return;
	}

	if (cache->spatial_ready && cache->num_spatial_cells)
	{
		unsigned int c;
		for (c = 0; c < cache->num_spatial_cells; c++)
		{
			if (cache->spatial_mins[c][0] <= cache->spatial_maxs[c][0] &&
				!R_CullBox(cache->spatial_mins[c], cache->spatial_maxs[c]))
				vis_cells |= (1ULL << c);
		}
	}

	glDepthMask(GL_TRUE);
	glDisable (GL_BLEND);
	if (skyroom_drawn)
	{	//draw skies first, so we don't end up drawing overlapping non-skies behind
		glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE);
		RSceneCache_DrawSkySurfDepth();
		glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
	}

	GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, cache->ebo); // indices come from client memory!

	GL_EnableVertexAttribArrayFunc (vertAttrIndex);
	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);

	GL_VertexAttribPointerFunc (vertAttrIndex,      3, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), ((float *)0));
	GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(3 * sizeof(float)));
	GL_VertexAttribPointerFunc (LMCoordsAttrIndex,  2, GL_FLOAT, GL_FALSE, VERTEXSIZE * sizeof(float), (const void *)(5 * sizeof(float)));
	R_SetupLightmapBoundsAttrib ();

	if (caustics_enabled) // Bind caustics texture once if enabled
	{
		GL_SelectTexture(GL_TEXTURE3);
		GL_Bind(underwatertexture);
		GL_SelectTexture(GL_TEXTURE0); // Switch back to default texture unit 0
	}

	for (ti = 0; ti < cache->drawtexturecount; ti++)
	{
		int active_world_idx = -1;

		i = cache->drawtextures[ti];
		if (!(cache->drawtextureflags[i] & wantedtexture))
			continue;
		if (!cache->worldmodel->textures[i])
			continue;	//stupid buggy shite.
		if (cache->teleportchains && cache->worldmodel->textures[i]->tele_normal)
			continue; // already drawn by R_DrawTextureChains_Water, including any fallback faces
		if (r_teleport_view && cache->worldmodel->textures[i]->teleporter)
			continue; // match R_TeleportDrawChain's one-level portal recursion
		b = false;
		{
		qboolean use_compact = cache->compact_batches_ready;
		unsigned int bi_end = use_compact ? cache->drawtex_batchcount[ti] : (cache->lightmaps * 2);
		unsigned int bi_start = use_compact ? cache->drawtex_firstbatch[ti] : 0;
		unsigned int bi;
		for (bi = 0; bi < bi_end; bi++)
		{
			struct rscenecachebath_s *batch;
			int uw, lm_slot;
			unsigned int run_ofs[RSCENECACHE_MAX_SPATIAL_CELLS];
			unsigned int run_cnt[RSCENECACHE_MAX_SPATIAL_CELLS];
			unsigned int nruns = 0, vis_polys = 0, r;

			j = use_compact ? cache->drawbatch_slots[bi_start + bi] : bi;
			batch = &cache->batches[i*cache->lightmaps*2 + j];
			uw      = (j >= cache->lightmaps);   // 0 = above, 1 = under
			lm_slot = j % cache->lightmaps;      // 0 = unlit, 1… = lightmap N

			if (!batch->numidx)
				continue;	//don't waste time on it.
			if (cache->spatial_ready && !(batch->cellmask & vis_cells))
				continue;
			if (R_CullBox(batch->mins, batch->maxs))
				continue;

			if (!cache->spatial_ready || !batch->num_cellranges ||
				(batch->cellmask & vis_cells) == batch->cellmask)
			{
				run_ofs[0] = 0;
				run_cnt[0] = (unsigned int)batch->numidx;
				nruns = 1;
				vis_polys = batch->numpolys;
			}
			else
			{
				for (r = 0; r < batch->num_cellranges; r++)
				{
					const rscenecache_cellrange_t *cr = &cache->cellranges[batch->first_cellrange + r];
					if (!(vis_cells & (1ULL << cr->cell)))
						continue;
					if (R_CullBox(cr->mins, cr->maxs))
						continue;
					vis_polys += cr->num_polys;
					if (nruns && run_ofs[nruns - 1] + run_cnt[nruns - 1] == cr->first_idx)
						run_cnt[nruns - 1] += cr->num_idx;
					else
					{
						run_ofs[nruns] = cr->first_idx;
						run_cnt[nruns] = cr->num_idx;
						nruns++;
					}
				}
				if (!nruns)
					continue;
			}

			if (!b)
			{
				b = true;
				tex = R_TextureAnimation (cache->worldmodel->textures[i], 0);
				GL_SelectTexture (GL_TEXTURE0);
				GL_Bind(tex->gltexture);

				//its annoying how we don't know any surface flags here
				if (*tex->name == '*')
				{
					if (lm_slot>0) // changed j to lm_slot
					{	//lit
						if (!lm_attrib_enabled)
						{
							GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);
							lm_attrib_enabled = true;
						}
						R_EnableLightmapBoundsAttrib (true);
						mode = 1;
					}
					else	//unlit
					{
						if (lm_attrib_enabled)
						{
							GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
							lm_attrib_enabled = false;
						}
						R_EnableLightmapBoundsAttrib (false);
						mode = 0;
					}

					// detect special liquid types. stoopid lack of surface flag info. :(
					if (!strncmp (cache->worldmodel->textures[i]->name+1, "lava", 4))
						alpha = map_lavaalpha > 0 ? map_lavaalpha : map_fallbackalpha;
					else if (!strncmp (cache->worldmodel->textures[i]->name+1, "slime", 5))
						alpha = map_slimealpha > 0 ? map_slimealpha : map_fallbackalpha;
					else if (cache->worldmodel->textures[i]->teleporter)
						alpha = map_telealpha > 0 ? map_telealpha : map_fallbackalpha;
					else
						alpha = map_wateralpha;// > 0 ? map_wateralpha : map_fallbackalpha;

					if (alpha < 1.0f)
					{
						glDepthMask (GL_FALSE);
						glEnable (GL_BLEND);
					}
					else
					{
						glDepthMask (GL_TRUE);
						glDisable (GL_BLEND);
					}

					if (!GLWater_EnsureShader (mode))
					{
						if (mode == 1 && r_water[0].program)
							mode = 0;
						else
							continue;
					}
					if (lastprog != r_water[mode].program)
					{
						lastprog = r_water[mode].program;
						GL_UseProgramFunc (r_water[mode].program);
						GL_Uniform1fFunc (r_water[mode].time, cl.time);
						GL_Uniform1iFunc (r_water[mode].fogmode, fog_mode);
						if (r_water[mode].light_scale != -1)
							GL_Uniform1fFunc (r_water[mode].light_scale, lightmapscale);
						R_SetLightmapExtra4Uniforms (r_water[mode].use_extra4, r_water[mode].texel_size);
						R_SetLightmapBandingUniform (r_water[mode].use_banding);
					}
					if (alpha != last_water_alpha[mode])
					{
						GL_Uniform1fFunc (r_water[mode].alpha_scale, alpha);
						last_water_alpha[mode] = alpha;
					}
				}
				else if (tex->name[0]=='s'&&tex->name[1]=='k'&&tex->name[2]=='y')
				{
					//sky. because why not.
					extern cvar_t r_skyalpha, r_skyfog, r_fastsky;
					extern float skyflatcolor[3];
					float skyfog = 0.0f;
					float *fogcolor;
					if (r_fastsky.value == 1)  // woods -- #fastsky2
						mode = 3;
					else if (r_fastsky.value == 2)
						mode = (skybox_name[0] || externalskyloaded) ? 2 : 3;
					else
						mode = 2;

					if (rscenecache.doingskybox)
						break;	//we're doing skies weirdly. FIXME: replace with cubemap skies, where possible.

					if (Fog_GetGlobalDensity() > 0.0f)
						skyfog = CLAMP(0.0f, r_skyfog.value, 1.0f);
					fogcolor = Fog_GetGlobalColor();

					GL_SelectTexture (GL_TEXTURE2);
					GL_Bind(tex->fullbright);

					if (skyroom_drawn)
						continue;	//already drew them
					if (!GLWater_EnsureShader (mode))
					{
						if (mode == 3 && r_water[2].program)
							mode = 2;
						else
							continue;
					}
					if (lastprog != r_water[mode].program)
					{
						lastprog = r_water[mode].program;
						GL_UseProgramFunc (r_water[mode].program);
						GL_Uniform1fFunc (r_water[mode].time, Sky_GetTime()); // woods #skyspeed

						GL_Uniform1fFunc (r_water[mode].alpha_scale, r_skyalpha.value);
						GL_Uniform3fFunc (r_water[mode].eyepos, r_origin[0], r_origin[1], r_origin[2]);
						GL_Uniform1fFunc (r_water[mode].fogalpha, skyfog);
						if (r_water[mode].skyfogcolor != -1)
							GL_Uniform3fFunc (r_water[mode].skyfogcolor, fogcolor[0], fogcolor[1], fogcolor[2]);
						if (r_water[mode].colour != (GLuint)-1)
							GL_Uniform3fFunc (r_water[mode].colour, skyflatcolor[0], skyflatcolor[1], skyflatcolor[2]);
					}
				}
				else
				{
					const qboolean is_fence = (*tex->name == '{');
					const int widx = (!is_fence && r_world_opaque_program != 0) ? 0 : 1;
					const GLuint want_prog = (widx == 0) ? r_world_opaque_program : r_world_program;
					int want_fb, want_grass;

					active_world_idx = widx;
					if (!lm_attrib_enabled)
					{
						GL_EnableVertexAttribArrayFunc (LMCoordsAttrIndex);
						lm_attrib_enabled = true;
					}
					R_EnableLightmapBoundsAttrib (true);
					if (lastprog != want_prog)
					{
						lastprog = want_prog;
						GL_UseProgramFunc (want_prog);
						if (!world_init[widx])
						{
							world_init[widx] = true;
							if (widx == 0)
							{
								GL_Uniform1iFunc (opaqueUseOverbrightLoc, overbright);
								GL_Uniform1iFunc (opaqueUseLightmapWideLoc, wide10bits);
								GL_Uniform1iFunc (opaqueUseLightmapOnlyLoc, 0);
								R_SetLightmapExtra4Uniforms (opaqueUseLightmapExtra4Loc, opaqueLightmapTexelSizeLoc);
								R_SetTexturelessDitherUniform (opaqueUseTexturelessDitherLoc);
								R_SetLightmapBandingUniform (opaqueUseLightmapBandingLoc);
								GL_Uniform1fFunc (opaqueAlphaLoc, 1.0f);
								if (grass_surface_active)
								{
									vec3_t gbase, gtip;
									GL_Uniform1fFunc (opaqueGrassAmountLoc, R_GrassAmount());
									GL_Uniform1fFunc (opaqueGrassTimeLoc, R_GrassAnimTime());
									GL_Uniform1fFunc (opaqueGrassMovementLoc, R_GrassMovement());
									GL_Uniform1fFunc (opaqueGrassGustScaleLoc, R_GrassGustScale());
									R_TextureGrassBladeColors (NULL, gbase, gtip);
									if (opaqueGrassBaseColorLoc != -1)
										GL_Uniform3fFunc (opaqueGrassBaseColorLoc, gbase[0], gbase[1], gbase[2]);
									if (opaqueGrassTipColorLoc != -1)
										GL_Uniform3fFunc (opaqueGrassTipColorLoc, gtip[0], gtip[1], gtip[2]);
								}
								GL_Uniform1iFunc (opaqueFogModeLoc, fog_mode);
								GL_Uniform1fFunc (opaqueClTimeLoc, cl.time);
								if (caustics_enabled)
								{
									R_SetCausticsProjection (opaqueCausticsPlaneSLoc, opaqueCausticsPlaneTLoc, opaqueCausticsWorldUpLoc);
									GL_Uniform1fFunc (opaqueCausticsOpacityLoc, gl_caustics.value);
								}
							}
							else
							{
								GL_Uniform1iFunc (useOverbrightLoc, overbright);
								GL_Uniform1iFunc (useLightmapWideLoc, wide10bits);
								GL_Uniform1iFunc (useLightmapOnlyLoc, 0);
								R_SetLightmapExtra4Uniforms (useLightmapExtra4Loc, lightmapTexelSizeLoc);
								R_SetTexturelessDitherUniform (useTexturelessDitherLoc);
								R_SetLightmapBandingUniform (useLightmapBandingLoc);
								GL_Uniform1fFunc (alphaLoc, 1.0f);
								if (grass_surface_active)
								{
									GL_Uniform1fFunc (grassAmountLoc, R_GrassAmount());
									GL_Uniform1fFunc (grassTimeLoc, R_GrassAnimTime());
									GL_Uniform1fFunc (grassMovementLoc, R_GrassMovement());
									GL_Uniform1fFunc (grassGustScaleLoc, R_GrassGustScale());
									R_SetGrassColorUniforms(NULL);
								}
								GL_Uniform1iFunc (fogModeLoc, fog_mode);
								GL_Uniform1fFunc (clTimeLoc, cl.time);
								if (caustics_enabled)
								{
									R_SetCausticsProjection (causticsPlaneSLoc, causticsPlaneTLoc, causticsWorldUpLoc);
									GL_Uniform1fFunc (causticsOpacityLoc, gl_caustics.value);
								}
							}
						}
					}

					if (widx == 1)
					{
						int want_at = is_fence ? 1 : 0;
						if (want_at != cur_alphatest)
						{
							GL_Uniform1iFunc (useAlphaTestLoc, want_at);
							cur_alphatest = want_at;
						}
					}

					want_grass = (grass_surface_active && R_TextureUsesSurfaceGrass(cache->worldmodel->textures[i])) ? 1 : 0;
					if (want_grass)
					{
						if (widx == 0)
						{
							vec3_t gbase, gtip;
							R_TextureGrassBladeColors (tex, gbase, gtip);
							if (opaqueGrassBaseColorLoc != -1)
								GL_Uniform3fFunc (opaqueGrassBaseColorLoc, gbase[0], gbase[1], gbase[2]);
							if (opaqueGrassTipColorLoc != -1)
								GL_Uniform3fFunc (opaqueGrassTipColorLoc, gtip[0], gtip[1], gtip[2]);
						}
						else
							R_SetGrassColorUniforms(tex);
					}
					if (want_grass != cur_grass[widx])
					{
						GL_Uniform1iFunc (widx == 0 ? opaqueUseGrassLoc : useGrassLoc, want_grass);
						cur_grass[widx] = want_grass;
					}

					want_fb = (tex->fullbright && gl_fullbrights.value) ? 1 : 0;
					if (want_fb)
					{
						GL_SelectTexture (GL_TEXTURE2);
						GL_Bind(tex->fullbright);
					}
					if (want_fb != cur_fb[widx])
					{
						GL_Uniform1iFunc (widx == 0 ? opaqueUseFullbrightTexLoc : (GLint)useFullbrightTexLoc, want_fb);
						cur_fb[widx] = want_fb;
					}
				}
			}

			// This location belongs to the world programs, not the water/sky shaders.
			if (active_world_idx >= 0)
			{
				int want_caustics = (caustics_enabled && uw) ? 1 : 0;
				if (want_caustics != cur_caustics[active_world_idx])
				{
					GL_Uniform1iFunc(active_world_idx == 0 ? opaqueUseCausticsTexLoc : (GLint)useCausticsTexLoc, want_caustics);
					cur_caustics[active_world_idx] = want_caustics;
				}
			}

			if (lm_slot != last_lm)
			{
				GL_SelectTexture (GL_TEXTURE1);
				if (lm_slot)
					GL_Bind(lightmaps[lm_slot-1].texture);
				else
					GL_Bind(NULL);   /* unlit */
				last_lm = lm_slot;
			}

			if (nruns > 1 && GL_MultiDrawElementsFunc)
			{
				GLsizei md_counts[RSCENECACHE_MAX_SPATIAL_CELLS];
				const void *md_indices[RSCENECACHE_MAX_SPATIAL_CELLS];
				for (r = 0; r < nruns; r++)
				{
					md_counts[r] = (GLsizei)run_cnt[r];
					md_indices[r] = (const void *)((uintptr_t)batch->eboidx + (uintptr_t)run_ofs[r] * sizeof(unsigned int));
				}
				GL_MultiDrawElementsFunc(GL_TRIANGLES, md_counts, GL_UNSIGNED_INT, md_indices, (GLsizei)nruns);
				rs_brushpasses++;
			}
			else
			{
				for (r = 0; r < nruns; r++)
				{
					glDrawElements(GL_TRIANGLES, (GLsizei)run_cnt[r], GL_UNSIGNED_INT,
						(const void *)((uintptr_t)batch->eboidx + (uintptr_t)run_ofs[r] * sizeof(unsigned int)));
					rs_brushpasses++;
				}
			}
			rs_brushpolys += vis_polys;
		}
		}
	}

	if (caustics_enabled) // Unbind caustics texture once after all batches if it was bound
	{
		GL_SelectTexture(GL_TEXTURE3);
		GL_Bind(NULL);
		GL_SelectTexture(GL_TEXTURE0); // Switch back to default texture unit 0
	}

	if (alpha < 1.0f)
	{	//go back to a known state
		glDepthMask (GL_TRUE);
		glDisable (GL_BLEND);
	}

	GL_UseProgramFunc (0);

	GL_DisableVertexAttribArrayFunc (vertAttrIndex);
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (LMBoundsAttrIndex);
	GL_SelectTexture (GL_TEXTURE0);

	GL_BindBuffer (GL_ARRAY_BUFFER, 0);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
}
qboolean RSceneCache_HasSky(void)
{
	struct rscenecache_s *cache = rscenecache.drawing;
	unsigned int i, j;
	int status;
	texture_t *tex;

	if (cache)
	{
		status = SDL_GetAtomicInt(&cache->status);
		if (status == SCS_DISCARDED)
			return false;
		if (status == SCS_BUILDING)
			return cache->hassky;
		if (status == SCS_FINISHED)
			return cache->hassky;
		if (rscenecache.thread)
		{
			SDL_LockMutex(rscenecache.mutex);
			status = SDL_GetAtomicInt(&cache->status);
			SDL_UnlockMutex(rscenecache.mutex);
			if (status != SCS_COMPUTED)
				return false;
		}

		for (i = 0; i < cache->numtextures; i++)
		{
			tex = cache->worldmodel->textures[i];
			if (!RSceneCache_TextureIsSky(tex))
				continue;	//we only want sky textures.
			for (j = 0; j < cache->lightmaps * 2; j++)
				if (cache->batches[i * cache->lightmaps * 2 + j].numidx)
					return true;
		}
	}
	return false;
}

static qboolean RSceneCache_WorldSkyVisible(void)
{
	struct rscenecache_s *cache = rscenecache.drawing;
	qmodel_t *model;
	msurface_t *surf;
	int i, status;

	if (!cache || !cache->visitedsurfs || cache->worldmodel != cl.worldmodel)
		return false;

	status = SDL_GetAtomicInt(&cache->status);
	if (status != SCS_COMPUTED && status != SCS_FINISHED)
		return false;

	model = cache->worldmodel;
	for (i = 0, surf = model->surfaces; i < model->numsurfaces; i++, surf++)
	{
		if (!(cache->visitedsurfs[i >> 3] & (1u << (i & 7))))
			continue;
		if (!(surf->flags & SURF_DRAWSKY) || !surf->plane)
			continue;
		if (!R_CullBox (surf->mins, surf->maxs) && !R_BackFaceCull (surf))
			return true;
	}

	return false;
}

qboolean RSceneCache_DrawSkySurfDepth(void)
{	//legacy skyboxes are a serious pain, but oh well...
	//if we draw anything here then its JUST depth values. we don't need glsl nor even textures for this.
	struct rscenecache_s *cache = rscenecache.drawing;

	unsigned int i, j, ti;
	texture_t *tex;
	qboolean ret = false;

	if (!cache || !gl_vbo_able || !gl_bmodel_vbo)
		return false;
	rscenecache.doingskybox = true;

	RSceneCache_Finish(cache);
	if (SDL_GetAtomicInt(&cache->status) != SCS_FINISHED)
	{
		rscenecache.doingskybox = false;
		return false;
	}

	for (ti = 0; ti < cache->drawtexturecount; ti++)
	{
		i = cache->drawtextures[ti];
		if (!(cache->drawtextureflags[i] & RSCENECACHE_TEX_SKY))
			continue;
		tex = cache->worldmodel->textures[i];
		if (!RSceneCache_TextureIsSky(tex))
			continue;	//we only want sky textures.
		for (j = 0; j < cache->lightmaps * 2; j++) // Optional: Changed loop bound for robustness
		{
			struct rscenecachebath_s *batch = &cache->batches[i*cache->lightmaps*2 + j];
			if (!batch->numidx)
				continue;	//don't waste time on it.
			if (R_CullBox(batch->mins, batch->maxs))
				continue;

			if (!ret)
			{	//first batch of sky, set up the vertex array stuff.
				ret = true;
				GL_BindBuffer (GL_ARRAY_BUFFER, gl_bmodel_vbo);
				GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, cache->ebo); // indices come from client memory!

				glVertexPointer(3, GL_FLOAT, VERTEXSIZE * sizeof(float), ((float *)0));
				glEnableClientState(GL_VERTEX_ARRAY);
			}
			//then draw it
			glDrawElements(GL_TRIANGLES, batch->numidx, GL_UNSIGNED_INT, batch->eboidx);
			rs_brushpasses++;
		}
	}

	if (ret)
	{
		glDisableClientState(GL_VERTEX_ARRAY);
		GL_BindBuffer (GL_ARRAY_BUFFER, 0);
		GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
	}
	return ret;
}
void RSceneCache_Shutdown(void)
{	//clean up the scene cache stuff.
	struct rscenecache_s *cache;

	RSceneCache_ResetLightstyleTracking(NULL);

	while ((cache=rscenecache.cache))
	{
		rscenecache.cache = cache->next;
		RSceneCache_Uncache(cache);
	}

	if (rscenecache.thread)
	{
		SDL_LockMutex(rscenecache.mutex);
		rscenecache.die = true;
		SDL_SignalCondition(rscenecache.wt_cond);	//make sure it wakes up so it knows it needs to die.
		SDL_UnlockMutex(rscenecache.mutex);

		SDL_WaitThread(rscenecache.thread, NULL);
		rscenecache.thread = NULL;
	}
	if (rscenecache.wt_cond)
		SDL_DestroyCondition(rscenecache.wt_cond);
	if (rscenecache.rt_cond)
		SDL_DestroyCondition(rscenecache.rt_cond);
	if (rscenecache.mutex)
		SDL_DestroyMutex(rscenecache.mutex);
	rscenecache.wt_cond = NULL;
	rscenecache.rt_cond = NULL;
	rscenecache.mutex = NULL;
	rscenecache.processing = NULL;
	rscenecache.dlightjob.cache = NULL;	// woods #scenecachedlights -- worker may have died with a job still queued
	free(rscenecache.dlightjob.surfs);	//tb -- lightstyle sweep set
	rscenecache.dlightjob.surfs = NULL;
	rscenecache.dlightjob.surfbytes = 0;
	rscenecache.dlightjob.styles = false;
	SDL_SetAtomicInt(&rscenecache.processed, false);
	SDL_SetAtomicInt(&rscenecache.haslitsurfs, false);
	free(rscenecache_litsurfs);
	rscenecache_litsurfs = NULL;
	rscenecache_numlitsurfs = rscenecache_maxlitsurfs = 0;
	rscenecache_litsurfs_model = NULL;
	rscenecache_lastdlights.valid = false;	// woods #dlightskip
	rscenecache.drawing = NULL;
	rscenecache.teleportmain = NULL;
	free(rscenecache.teleportpendingpvs);
	rscenecache.teleportpendingpvs = NULL;
	rscenecache.teleportpendingpvsbytes = 0;
	rscenecache.teleportpendingmodel = NULL;
	rscenecache.teleportpending = false;
	skipsubmodels = NULL;
}
#endif

qboolean R_WorldSkyVisible(void)
{
	qmodel_t *model = cl.worldmodel;
	texture_t *tex;
	int i;

	if (!model)
		return false;

#ifndef SDL_THREADS_DISABLED
	if (rscenecache.drawing)
		return RSceneCache_WorldSkyVisible ();
#endif

	for (i = 0; i < model->numtextures; i++)
	{
		tex = model->textures[i];
		if (tex && tex->texturechains[chain_world] &&
			(tex->texturechains[chain_world]->flags & SURF_DRAWSKY))
			return true;
	}

	return false;
}
