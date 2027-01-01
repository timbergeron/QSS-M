/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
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
// models.c -- model loading and caching

// models are the only shared resource between a client and server running
// on the same machine.

#include "quakedef.h"
#include "f_modified.h"

qmodel_t	*loadmodel;
char	loadname[32];	// for hunk tags
char	diskname[MAX_QPATH];	// for loading related name-based files.

static void Mod_LoadSpriteModel (qmodel_t *mod, void *buffer);
static void Mod_LoadBrushModel (qmodel_t *mod, void *buffer);
static void Mod_LoadAliasModel (qmodel_t *mod, void *buffer, int pvtype);
qboolean Mod_LoadMD3Model (qmodel_t *mod, void *buffer, size_t file_size);
void Mod_LoadMD5MeshModel (qmodel_t *mod, const void *buffer);
void Mod_LoadIQMModel (qmodel_t *mod, const void *buffer);
static qmodel_t *Mod_LoadModel (qmodel_t *mod, qboolean crash);
static void Q1BSPX_Reset (void);
// woods #bsprealign -- a 4-byte-aligned copy of the bsp being loaded (freed after the load), and how far
// the texture lump moved, so embedded texture source offsets still point into the file on disk
static byte	*mod_bsp_realigned;
static ptrdiff_t mod_texturelump_shift;

static void Mod_Print (void);
static int Mod_RetainSignature (void);
extern cvar_t r_fastturb;
extern cvar_t gl_picmip, gl_max_size;
static qboolean mod_texture_reload_pending, mod_model_texture_reload_pending;
static qboolean mod_texture_policy_pending, mod_replacement_reload_pending;
static qboolean mod_lighting_reload_pending;
static unsigned int mod_lighting_generation;
static unsigned int mod_texture_changes;
enum { MOD_CHANGE_24BIT = 1, MOD_CHANGE_HUD = 2, MOD_CHANGE_FASTTURB = 4,
	MOD_CHANGE_SIZE = 8, MOD_CHANGE_REPLACEMENTS = 16,
	MOD_CHANGE_STRICT = 32 };
static void Mod_LightingChanged (cvar_t *var)
{
	if (host_initialized && !isDedicated)
		mod_lighting_reload_pending = true;
}
static void Mod_TextureModeChanged (cvar_t *var)
{
	extern cvar_t gl_load24bit, gl_load24bit_strict;
	if (host_initialized && !isDedicated)
	{
		mod_texture_reload_pending = true;
		mod_texture_changes |= var == &gl_load24bit ? MOD_CHANGE_24BIT :
			var == &gl_load24bit_strict ? MOD_CHANGE_STRICT :
			var == &r_fastturb ? MOD_CHANGE_FASTTURB : MOD_CHANGE_HUD;
		if (var == &gl_load24bit || var == &gl_load24bit_strict || var == &r_fastturb)
			mod_model_texture_reload_pending = true;
	}
}

void Mod_TexturePolicyChanged (cvar_t *var)
{
	if (host_initialized && !isDedicated)
	{
		if (var == &r_fastturb)
			Mod_TextureModeChanged (var);
		else
		{
			mod_texture_policy_pending = true;
			mod_texture_changes |= MOD_CHANGE_SIZE;
			mod_texture_reload_pending = mod_model_texture_reload_pending = true;
		}
	}
}

static void Mod_ReplacementModelsChanged (cvar_t *var)
{
	if (host_initialized && !isDedicated)
	{
		mod_replacement_reload_pending = true;
		mod_texture_changes |= MOD_CHANGE_REPLACEMENTS;
	}
}

static cvar_t	external_ents = {"external_ents", "1", CVAR_ARCHIVE};
static cvar_t	external_ents_dir = {"external_ents_dir", "", CVAR_ARCHIVE};
static cvar_t   external_lits_dir = {"external_lits_dir", "", CVAR_ARCHIVE}; // woods #litdir
cvar_t	gl_load24bit = {"gl_load24bit", "1", CVAR_ARCHIVE};
cvar_t	gl_load24bit_strict = {"gl_load24bit_strict", "0", CVAR_ARCHIVE};	// don't let id1's replacement textures into a mod's own maps and models
static cvar_t	mod_retain_textures = {"mod_retain_textures", "1", CVAR_NONE};	// tb -- keep item model textures across maps
static cvar_t	mod_ignorelmscale = {"mod_ignorelmscale", "0"};
static cvar_t	mod_lightscale_broken = {"mod_lightscale_broken", "1"};	//match vanilla's brokenness bug with dlights and scaled textures. decoupled_lm bypasses this obviously buggy setting because zomgletmefixstuffffs
cvar_t	mod_lightgrid = {"mod_lightgrid", "1"};	//mostly for debugging, I dunno. just leave it set to 1.
cvar_t	r_replacemodels = {"r_replacemodels", "", CVAR_ARCHIVE};
static cvar_t	external_vis = {"external_vis", "1", CVAR_ARCHIVE};

cvar_t	gl_loadlitfiles = {"gl_loadlitfiles", "1", CVAR_ARCHIVE}; // woods #loadlits
cvar_t gl_load24bit_skins = {"gl_load24bit_skins", "0", CVAR_ARCHIVE }; // woods #loadskins
cvar_t gl_load24bit_hud = {"gl_load24bit_hud", "1", CVAR_ARCHIVE}; // woods #24bithud
void Cache_Flush_f (cvar_t* var); // woods #loadskins

cvar_t	scr_concolor = {"scr_concolor", "", CVAR_ARCHIVE}; // woods #concolor
cvar_t	scr_conback = {"scr_conback", "", CVAR_ARCHIVE}; // woods #conback

int		mod_generation;
static byte	*mod_novis;
static int	mod_novis_capacity;

static byte	*mod_decompressed;
static int	mod_decompressed_capacity;

#define	MAX_MOD_KNOWN	8192 /*spike -- new value, was 2048 in qs, 512 in vanilla. Needs to be big for big maps with many many inline models. */
static qmodel_t	mod_known[MAX_MOD_KNOWN];
static int		mod_numknown;

texture_t	*r_notexture_mip; //johnfitz -- moved here from r_main.c
texture_t	*r_notexture_mip2; //johnfitz -- used for non-lightmapped surfs with a missing texture

/*
===============
Console_Color_Completion_f -- woods #iwtabcomplete
===============
*/
static void Console_Color_Completion_f(cvar_t* cvar, const char* partial)
{
	Con_AddToTabList("0x000000", partial, "black", NULL); // #demolistsort add arg
	Con_AddToTabList("0x1e1e1e", partial, "dark grey", NULL); // #demolistsort add arg
	Con_AddToTabList("0x2c190c", partial, "quake brown", NULL); // #demolistsort add arg

	return;
}

/*
===============
Console_Background_Completion_f -- woods #iwtabcomplete
===============
*/
static void Console_Background_Completion_f(cvar_t* cvar, const char* partial)
{
	searchpath_t *search;

	Con_AddToTabList("\"\"", partial, "default", NULL); // #demolistsort add arg

	for (search = com_searchpaths; search; search = search->next)
	{
		if (search->pack && Draw_PackageHasConback(search->purename))
			Con_AddToTabList(COM_SkipPath(search->purename), partial, "package conback.lmp", NULL); // #demolistsort add arg
	}

	return;
}

/*
===============
R_ReplaceModels_Completion_f -- woods #iwtabcomplete
===============
*/
static void R_ReplaceModels_Completion_f(cvar_t* cvar, const char* partial)
{
	Con_AddToTabList("\"\"", partial, "disabled", NULL);
	Con_AddToTabList("\"iqm md5mesh md3\"", partial, "all supported", NULL);
	Con_AddToTabList("iqm", partial, "Inter-Quake Model", NULL);
	Con_AddToTabList("md5mesh", partial, "Doom 3 MD5 mesh", NULL);
	Con_AddToTabList("md3", partial, "Quake 3 MD3", NULL);
}

/*
===============
Mod_Init
===============
*/
void Mod_Init (void)
{
	Cvar_RegisterVariable (&gl_subdivide_size);
	Cvar_RegisterVariable (&external_vis);
	Cvar_RegisterVariable (&external_ents);
	Cvar_RegisterVariable (&external_ents_dir);
	Cvar_RegisterVariable (&external_lits_dir); // woods #litdir
	Cvar_SetCallback (&external_lits_dir, Mod_LightingChanged);
	Cvar_SetCompletion (&external_ents_dir, &Con_MapsSubdir_Completion_f); // woods #iwtabcomplete
	Cvar_SetCompletion (&external_lits_dir, &Con_MapsSubdir_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&gl_load24bit);
	Cvar_SetCallback (&gl_load24bit, Mod_TextureModeChanged);
	Cvar_RegisterVariable (&gl_load24bit_strict);
	Cvar_SetCallback (&gl_load24bit_strict, Mod_TextureModeChanged);
	Cvar_RegisterVariable (&mod_retain_textures);
	Cvar_RegisterVariable (&r_replacemodels);
	Cvar_SetCallback (&r_replacemodels, Mod_ReplacementModelsChanged);
	Cvar_SetCompletion (&r_replacemodels, &R_ReplaceModels_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&mod_ignorelmscale);
	Cvar_RegisterVariable (&gl_loadlitfiles); // woods #loadlits
	Cvar_SetCallback (&gl_loadlitfiles, Mod_LightingChanged);
	Cvar_RegisterVariable (&gl_load24bit_skins); // woods #loadskins
	Cvar_SetCallback (&gl_load24bit_skins, Cache_Flush_f); // woods #loadskins
	Cvar_RegisterVariable (&gl_load24bit_hud); // woods #24bithud
	Cvar_SetCallback (&gl_load24bit_hud, Mod_TextureModeChanged);
	Cvar_RegisterVariable (&mod_lightscale_broken);
	Cvar_RegisterVariable (&mod_lightgrid);
	Cvar_RegisterVariable (&scr_concolor); // woods #concolor
	Cvar_SetCompletion (&scr_concolor, &Console_Color_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_conback); // woods #conback
	Cvar_SetCompletion (&scr_conback, &Console_Background_Completion_f); // woods #iwtabcomplete


	Cmd_AddCommand ("mcache", Mod_Print);

	//johnfitz -- create notexture miptex
	r_notexture_mip = (texture_t *) Hunk_AllocName (sizeof(texture_t), "r_notexture_mip");
	strcpy (r_notexture_mip->name, "notexture");
	r_notexture_mip->height = r_notexture_mip->width = 32;

	r_notexture_mip2 = (texture_t *) Hunk_AllocName (sizeof(texture_t), "r_notexture_mip2");
	strcpy (r_notexture_mip2->name, "notexture2");
	r_notexture_mip2->height = r_notexture_mip2->width = 32;
	//johnfitz
}

/*
===============
Mod_Extradata

Caches the data if needed
===============
*/
void *Mod_Extradata (qmodel_t *mod)
{
	void	*r;

	r = Cache_Check (&mod->cache);
	if (r)
		return r;

	Mod_LoadModel (mod, true);

	if (!mod->cache.data)
		Sys_Error ("Mod_Extradata: caching failed");
	return mod->cache.data;
}

/*
===============
Mod_PointInLeaf
===============
*/
mleaf_t *Mod_PointInLeaf (vec3_t p, qmodel_t *model)
{
	return Mod_PointInLeafMargin (p, model, NULL);
}

/*
===============
Mod_PointInLeafMargin

Mod_PointInLeaf that also reports, in *margin, the smallest distance from p to
a plane it tested. Every point nearer to p than that takes the same branches
and lands in the same leaf (before float rounding; callers leave some slack).
0 when that cannot be promised.
===============
*/
mleaf_t *Mod_PointInLeafMargin (vec3_t p, qmodel_t *model, float *margin)
{
	mnode_t		*node;
	float		d;
	mplane_t	*plane;
	int		remaining;

	if (!model || !model->nodes || model->numnodes <= 0 ||
		model->hulls[0].firstclipnode < 0 ||
		model->hulls[0].firstclipnode >= model->numnodes)
		Sys_Error ("Mod_PointInLeaf: bad model");

	if (margin)
		*margin = FLT_MAX;
	node = model->nodes + model->hulls[0].firstclipnode;
	remaining = model->numnodes + 1;
	while (node && remaining-- > 0)
	{
		if (node->contents < 0)
			return (mleaf_t *)node;
		plane = node->plane;
		if (!plane)
			break;
		if (plane->type < 3)
			d = p[plane->type] - plane->dist;
		else
			d = DotProduct (p,plane->normal) - plane->dist;
		if (margin && fabs (d) < *margin)
			*margin = fabs (d);
		if (d > 0)
			node = node->children[0];
		else
			node = node->children[1];
	}

	if (margin)
		*margin = 0;
	if (model->leafs)
		return model->leafs;	// malformed tree: use the solid leaf
	Sys_Error ("Mod_PointInLeaf: bad node tree");
	return NULL;	// never reached
}


/*
===================
Mod_DecompressVis
===================
*/
static void Mod_DecompressVis_VisError (qmodel_t *model, const char *reason)
{
	if (!developer.value || model->viswarn)
		return;

	model->viswarn = true;
	Con_DPrintf ("Mod_DecompressVis: %s on model \"%s\"\n", reason, model->name);
}

static byte *Mod_DecompressVisFrom (const byte *in, const byte *visbase, int vissize, qmodel_t *model, int numvisleafs)
{
	int			c;
	byte		*out;
	const byte	*inend;
	byte		*outend;
	int			row, padded;

	row = (numvisleafs > 0) ? ((numvisleafs + 7) >> 3) : 0;
	// pad to whole 32-bit words like Mod_NoVisPVS: SV_AddToFatPVS ORs rows a word at a time
	padded = row ? ((row + 3) & ~3) : 4;
	if (mod_decompressed == NULL || padded > mod_decompressed_capacity)
	{
		mod_decompressed_capacity = padded;
		mod_decompressed = (byte *) realloc (mod_decompressed, mod_decompressed_capacity);
		if (!mod_decompressed)
			Sys_Error ("Mod_DecompressVis: realloc() failed on %d bytes", mod_decompressed_capacity);
	}
	out = mod_decompressed;
	outend = mod_decompressed + row;
	if (padded > row)
		memset (outend, 0, padded - row);

	if (in && visbase && vissize > 0)
	{
		inend = visbase + vissize;
		if (in < visbase || in >= inend)
		{
			Mod_DecompressVis_VisError (model, "input offset out of range");
			in = NULL;
		}
	}
	else
		inend = NULL;

	if (!in)
	{	// no vis info, so make all visible
		if (row)
			memset (out, 0xff, row);
		return mod_decompressed;
	}

	while (out < outend)
	{
		if (inend && in >= inend)
		{
			Mod_DecompressVis_VisError (model, "input underrun");
			memset (out, 0xff, outend - out);
			return mod_decompressed;
		}

		if (*in)
		{
			*out++ = *in++;
			continue;
		}

		if (inend && in + 1 >= inend)
		{
			Mod_DecompressVis_VisError (model, "input underrun");
			memset (out, 0xff, outend - out);
			return mod_decompressed;
		}

		c = in[1];
		in += 2;
		if (!c)
		{
			Mod_DecompressVis_VisError (model, "zero run length");
			memset (out, 0xff, outend - out);
			return mod_decompressed;
		}
		if (c > outend - out)
		{
			c = (int)(outend - out);	//now that we're dynamically allocating pvs buffers, we have to be more careful to avoid heap overflows with buggy maps.
			Mod_DecompressVis_VisError (model, "output overrun");
		}
		memset (out, 0, c);
		out += c;
	}

	return mod_decompressed;
}

static byte *Mod_DecompressVis (const byte *in, qmodel_t *model, int numvisleafs)
{
	return Mod_DecompressVisFrom (in, model->visdata, model->visdata_size, model, numvisleafs);
}

byte *Mod_LeafPVS (mleaf_t *leaf, qmodel_t *model)
{
	if (leaf == model->leafs)
		return Mod_NoVisPVS (model);
	return Mod_DecompressVis (leaf->compressed_vis, model, model->numleafs);
}

/*
=================
Mod_LeafPVSTable

bspvis selects the BSP's own visibility when an external .vis replaced it;
without a replacement both tables are the same. Shares Mod_LeafPVS's buffer.
=================
*/
byte *Mod_LeafPVSTable (mleaf_t *leaf, qmodel_t *model, qboolean bspvis)
{
	int idx;

	if (!bspvis || !model->bspvis_leafs || leaf == model->leafs)
		return Mod_LeafPVS (leaf, model);
	// world visleafs are 1..numleafs once loading finished; the table covers them
	idx = (int)(leaf - model->leafs);
	if (idx < 1 || idx >= model->bspvis_numleafs)
		return Mod_NoVisPVS (model);
	return Mod_DecompressVisFrom (model->bspvis_leafs[idx], model->bspvisdata,
		model->bspvisdata_size, model, model->numleafs);
}

byte *Mod_NoVisPVS (qmodel_t *model)
{
	int pvsbytes;

	pvsbytes = (model->numleafs > 0) ? ((model->numleafs + 7) >> 3) : 0;
	pvsbytes = pvsbytes ? ((pvsbytes + 3) & ~3) : 4;
	if (mod_novis == NULL || pvsbytes > mod_novis_capacity)
	{
		mod_novis_capacity = pvsbytes;
		mod_novis = (byte *) realloc (mod_novis, mod_novis_capacity);
		if (!mod_novis)
			Sys_Error ("Mod_NoVisPVS: realloc() failed on %d bytes", mod_novis_capacity);

		memset(mod_novis, 0xff, mod_novis_capacity);
	}
	return mod_novis;
}

static byte *Mod_LeafVisData (int visofs)
{
	if (visofs == -1)
		return NULL;

	if (!loadmodel->visdata || loadmodel->visdata_size <= 0 ||
		visofs < 0 || visofs >= loadmodel->visdata_size)
	{
		Mod_DecompressVis_VisError (loadmodel, "leaf VIS offset out of range");
		return NULL;
	}

	return loadmodel->visdata + visofs;
}

/*
===================
Mod_TextureStrictFlag

With gl_load24bit_strict, a model's replacement images have to come from its
own game directory or a higher one, the rule .lit and .ent files follow. An
id1 texture pack then still covers id1's maps while a mod is running, but not
the mod's own. Returns TEXPREF_STRICTPATH if that applies to this model.
===================
*/
unsigned int Mod_TextureStrictFlag (const qmodel_t *mod)
{
	char base[MAX_QPATH];

	if (!gl_load24bit_strict.value)
		return 0;
	if (!q_strncasecmp (mod->name, "maps/b_", 7))
	{	// ammo and health boxes are id's in nearly every mod, so packs for them carry over
		COM_FileBase (mod->name, base, sizeof(base));
		if (isSpecialMap (base))
			return 0;
	}
	return TEXPREF_STRICTPATH;
}

static unsigned int Mod_TextureMinPathID (const qmodel_t *mod)
{
	return Mod_TextureStrictFlag (mod) ? mod->path_id : 0;
}

/*
===================
Mod_RetainTextures -- tb

The small external brush models (ammo boxes, health, ...) load the same
textures into every map, and decoding and uploading them again added up to a
good part of a level change.  This keeps their gl textures when the model is
unloaded; Mod_LoadTextures claims what the next load needs from them and frees
the rest.  Returns true if the model's textures were kept.
===================
*/
#define MOD_MAX_RETAINED_TEXTURES	32

static int Mod_RetainSignature (void)
{
	/* Compare image selection, not numeric spelling or preparation policy. */
	return (!gl_load24bit.value ? 0 : gl_load24bit.value == 2 ? 2 : 1) |
		(r_fastturb.value ? 4 : 0) |
		(gl_load24bit.value && gl_load24bit_strict.value ? 8 : 0);
}

static qboolean Mod_RetainTextures (qmodel_t *mod)
{
	int i;

	if (isDedicated || !mod_retain_textures.value || mod->type != mod_brush || q_strncasecmp (mod->name, "maps/b_", 7))
		return false;
	if (mod->textures_retained)	// kept from an earlier map and not wanted since
		return true;
	if (mod->needload)
		return false;
	if (TexMgr_RetainTexturesForOwner (mod) > MOD_MAX_RETAINED_TEXTURES)
	{	// not an item model after all
		TexMgr_FreeTexturesForOwner (mod);
		return false;
	}
	for (i = 0; i < mod->numtextures; i++)
	{	// the grass analysis reads the decoded pixels, so it has to travel with the texture
		texture_t *tx = mod->textures ? mod->textures[i] : NULL;
		gltexture_t *glt = tx ? tx->gltexture : NULL;

		if (glt && glt->owner == mod)
		{
			glt->grass_stored = true;
			glt->grass_detected = tx->grass_detected;
			glt->grass_color_valid = tx->grass_color_valid;
			VectorCopy (tx->grass_color, glt->grass_color);
		}
	}
	mod->textures_retained = true;	// retain_signature was recorded when they were made
	return true;
}

/*
===================
Mod_ClearAll
===================
*/
void Mod_ClearAll (void)
{
	int		i;
	qmodel_t	*mod;

	for (i=0 , mod=mod_known ; i<mod_numknown ; i++, mod++)
	{
		if (mod->type != mod_alias)
		{
			qboolean retained = Mod_RetainTextures (mod);
			mod->needload = true;
			if (!retained)
				TexMgr_FreeTexturesForOwner (mod); //johnfitz
			PScript_ClearSurfaceParticles(mod);
			RSceneCache_Cleanup(mod);
			R_BModelDrawCache_Cleanup(mod);
			R_GrassCache_Cleanup(mod);
			R_HullDebug_Cleanup(mod);
			if (mod->name[0] != '*')
				free (mod->lightdata_owned);
			mod->lightdata_owned = NULL;
		}
	}

	mod_generation++;
	InvalidateTraceLineCache();
}

void Mod_ResetAll (void)
{
	int		i;
	qmodel_t	*mod;

	for (i=0 , mod=mod_known ; i<mod_numknown ; i++, mod++)
	{
		// The memset below drops the only handles to these buffers. The client
		// precache list misses earlier maps' models, and is empty on a game change.
		GLMesh_DeleteVertexBuffer (mod);
		if (mod->rogue_md5)
		{
			GLMesh_DeleteVertexBuffer (mod->rogue_md5);
			if (mod->rogue_md5->cache.data)
				Cache_Free (&mod->rogue_md5->cache);
			TexMgr_FreeTexturesForOwner (mod->rogue_md5);
			Z_Free (mod->rogue_md5);
		}
		TexMgr_FreeTexturesForOwner (mod); //includes any Mod_ClearAll() kept for a later load
		if (!mod->needload) //otherwise Mod_ClearAll() did the rest already
		{
			PScript_ClearSurfaceParticles(mod);
			RSceneCache_Cleanup(mod);
			R_BModelDrawCache_Cleanup(mod);
			R_GrassCache_Cleanup(mod);
			R_HullDebug_Cleanup(mod);
		}
		if (mod->name[0] != '*')
			free (mod->lightdata_owned);
		memset(mod, 0, sizeof(qmodel_t));
	}
	mod_numknown = 0;
	GL_ClearBufferBindings ();

	mod_generation++;
	InvalidateTraceLineCache();
}

void	Mod_ForEachModel(void(*callback)(qmodel_t *mod))
{
	int i;
	qmodel_t	*mod;
	for (i=0 , mod=mod_known ; i<mod_numknown ; i++, mod++)
	{
		callback(mod);
	}
}

/*
==================
Mod_FindName

==================
*/
static qmodel_t *Mod_FindNameEx (const char *name, qboolean crash)
{
	int		i;
	qmodel_t	*mod;

	if (!name[0])
		Sys_Error ("Mod_FindName: NULL name"); //johnfitz -- was "Mod_ForName"

//
// search the currently loaded models
//
	for (i=0 , mod=mod_known ; i<mod_numknown ; i++, mod++)
	{
		if (!strcmp (mod->name, name) )
			break;
	}

	if (i == mod_numknown)
	{
		if (mod_numknown == MAX_MOD_KNOWN)
		{
			if (crash)
				Sys_Error ("mod_numknown == MAX_MOD_KNOWN");
			return NULL;
		}
		q_strlcpy (mod->name, name, MAX_QPATH);
		mod->needload = true;
		mod_numknown++;
		InvalidateTraceLineCache();
	}

	return mod;
}

static qmodel_t *Mod_FindName (const char *name)
{
	return Mod_FindNameEx(name, true);
}

/*
==================
Mod_TouchModel

==================
*/
void Mod_TouchModel (const char *name)
{
	qmodel_t	*mod;

	mod = Mod_FindName (name);

	if (!mod->needload)
	{
		if (mod->type == mod_alias)
			Cache_Check (&mod->cache);
	}
}

/*
==================
Mod_LoadModel

Loads a model into the cache
==================
*/
double mod_load_total_time, mod_load_read_time;	//tb -- load profiling
unsigned int mod_load_calls;

static qboolean mod_quiet_miss;	// set by Mod_TryForName while retrying a known miss

static qboolean Mod_IsMD5Mesh (const byte *buf, qofs_t len)
{
	return len >= 4 && !memcmp (buf, "MD5V", 4);
}

static qmodel_t *Mod_LoadModel (qmodel_t *mod, qboolean crash)
{
	byte	*buf;
	byte	*rogue_md5 = NULL;
	int	mod_type;
	qofs_t model_filelen = 0;
	size_t rogue_md5_len = 0;
	double	t_start, t_read, t_done;
	qboolean profile;

	if (!mod->needload)
	{
		if (mod->type == mod_alias)
		{
			if (Cache_Check (&mod->cache))
				return mod;
		}
		else
			return mod;		// not cached at all
	}

	mod_generation++;
	InvalidateTraceLineCache();

	profile = developer.value != 0;
	t_start = profile ? Sys_DoubleTime () : 0;

//
// load the file
//
	if (*mod->name == '*')
		buf = NULL;
	else if (mod->rogue_original)
	{
		COM_StripExtension (mod->name, diskname, sizeof(diskname));
		COM_AddExtension (diskname, ".md5mesh", sizeof(diskname));
		buf = COM_LoadMallocFile (diskname, &mod->path_id);
		if (buf && (!Mod_IsMD5Mesh (buf, com_filesize) || !com_last_searchpath->gamedir ||
			q_strcasecmp (com_last_searchpath->gamedir, GAMENAME)))
		{
			free (buf);
			buf = NULL;
		}
		model_filelen = com_filesize;
	}
	else
	{
		const char *exts = r_replacemodels.string;
		char *e;
		char newname[MAX_QPATH];
		buf = NULL;
		q_strlcpy(newname, mod->name, sizeof(newname));
		e = (char*)COM_FileGetExtension(newname);
		// dedicated servers prefer the original (QC sees vanilla frames and bounds,
		// and no replacement probing), but still fall back to a replacement when
		// the mod only ships the model under a replacement extension
		if (isDedicated)
		{
			memcpy(diskname, mod->name, sizeof(mod->name));
			buf = COM_LoadMallocFile (mod->name, & mod->path_id);
			if (buf)
				model_filelen = com_filesize;
		}
		if (!buf && *e) while ((exts = COM_Parse(exts)))
		{
			q_strlcpy(e, com_token, sizeof(newname)-(e-newname));
			buf = COM_LoadMallocFile (newname, & mod->path_id);
			if (buf)
			{
				const searchpath_t *replacement = com_last_searchpath;
				const searchpath_t *original;
				model_filelen = com_filesize;
				original = COM_FileSearchPath (mod->name);
				if (original && original->path_id > mod->path_id)
				{
					// Rogue reuses base-game models with extra skins. Keep the MDL
					// and allow the id1 MD5 when it has the requested skin.
					if (!rogue_md5 && rogue && !isDedicated && original->gamedir && replacement->gamedir &&
						!q_strcasecmp (original->gamedir, "rogue") &&
						!q_strcasecmp (replacement->gamedir, GAMENAME) &&
						!q_strcasecmp (COM_FileGetExtension (mod->name), "mdl") &&
						!q_strcasecmp (e, "md5mesh") && Mod_IsMD5Mesh (buf, model_filelen))
					{
						rogue_md5 = buf;
						rogue_md5_len = (size_t)model_filelen;
					}
					else
					{
						Con_DPrintf ("Ignoring %s from lower priority path\n", newname);
						free (buf);
					}
					buf = NULL;
					continue;
				}
				free (rogue_md5);
				rogue_md5 = NULL;
				memcpy(diskname, newname, sizeof(newname));
				break;
			}
		}
		if (!buf && !isDedicated)
		{
			memcpy(diskname, mod->name, sizeof(mod->name));
			buf = COM_LoadMallocFile (mod->name, & mod->path_id);
			if (buf)
				model_filelen = com_filesize;
		}
	}
	mod->rogue_md5_enabled = false;
	if (!buf)
	{
		free (rogue_md5);
		if (crash)
			Host_Error ("Mod_LoadModel: %s not found", mod->name); //johnfitz -- was "Mod_NumForName"
		else if (mod->name[0] == '*' && (mod->name[1] < '0' || mod->name[1] > '9'))
			;	//*foo doesn't warn, unless its *NUM. inline models. gah.
		else if (cl.suppress_precache_miss_warnings)
			cl.suppressed_model_precache_warnings++;
		else if (!mod_quiet_miss)
			Con_Warning("Mod_LoadModel: %s not found\n", mod->name);

		//avoid crashes
		mod->needload = false;
		mod->type = mod_ext_invalid;
		mod->flags = 0;

		Mod_SetExtraFlags (mod); //johnfitz. spike -- moved this to be generic, because most of the flags are anyway.
		return mod;
	}
	com_filesize = model_filelen;
	t_read = profile ? Sys_DoubleTime () : 0;
	mod_type = model_filelen >= 4 ? (buf[0] | (buf[1] << 8) | (buf[2] << 16) | (buf[3] << 24)) : 0;
	if (!mod->rogue_original)
		FMod_CheckModelPair (mod->name, buf, (size_t)model_filelen,
			mod_type == IDPOLYHEADER ? rogue_md5 : NULL, rogue_md5_len);

//
// allocate a new model
//
	COM_FileBase (mod->name, loadname, sizeof(loadname));

	loadmodel = mod;

//
// fill it in
//

// call the apropriate loader
	mod->needload = false;
	mod->hasskeletal = false;

	if (com_filesize < 4)
	{
		Con_Warning("%s is too small to be a model\n", mod->name);
		free (buf);
		free (rogue_md5);
		Q1BSPX_Reset();
		mod->type = mod_ext_invalid;
		mod->flags = 0;
		Mod_SetExtraFlags (mod);
		return mod;
	}

	switch (mod_type)
	{
	case IDPOLYHEADER:
		Mod_LoadAliasModel (mod, buf, PV_QUAKE1);
		mod->rogue_md5_enabled = rogue_md5 && mod->type == mod_alias;
		break;
	case (('M'<<0)+('D'<<8)+('1'<<16)+('6'<<24)):	//QF 16bit variation
		Mod_LoadAliasModel (mod, buf, PV_QUAKEFORGE);
		break;

	case IDSPRITEHEADER:
		Mod_LoadSpriteModel (mod, buf);
		break;

	//Spike -- md3 support
	case (('I'<<0)+('D'<<8)+('P'<<16)+('3'<<24)):	//md3
		if (!Mod_LoadMD3Model(mod, buf, (model_filelen > 0) ? (size_t)model_filelen : 0))
			mod->type = mod_ext_invalid;
		break;

	//Spike -- md5 support
	case (('M'<<0)+('D'<<8)+('5'<<16)+('V'<<24)):
		Mod_LoadMD5MeshModel(mod, buf);
		break;

	//Spike -- iqm support
	case (('I'<<0)+('N'<<8)+('T'<<16)+('E'<<24)):	//iqm
		Mod_LoadIQMModel(mod, buf);
		break;

	//Spike -- added checks for a few other model types.
	//this is useful because of the number of models with renamed extensions.
	//that and its hard to test the extension stuff when this was crashing.
	case (('R'<<0)+('A'<<8)+('P'<<16)+('O'<<24)):	//h2mp
		Con_Warning("%s is a hexen2-missionpack model (unsupported)\n", mod->name);
		mod->type = mod_ext_invalid;
		break;
	case (('I'<<0)+('D'<<8)+('P'<<16)+('2'<<24)):	//md2
		Con_Warning("%s is an md2 (unsupported)\n", mod->name);
		mod->type = mod_ext_invalid;
		break;
	case (('D'<<0)+('A'<<8)+('R'<<16)+('K'<<24)):	//dpm
		Con_Warning("%s is an dpm (unsupported)\n", mod->name);
		mod->type = mod_ext_invalid;
		break;
	case (('A'<<0)+('C'<<8)+('T'<<16)+('R'<<24)):	//psk
		Con_Warning("%s is a psk (unsupported)\n", mod->name);
		mod->type = mod_ext_invalid;
		break;
	case (('I'<<0)+('B'<<8)+('S'<<16)+('P'<<24)):	//q2/q3bsp
		Con_Warning("%s is a q2/q3bsp (unsupported)\n", mod->name);
		mod->type = mod_ext_invalid;
		break;

	default:
		Mod_LoadBrushModel (mod, buf);
		break;
	}

	/* Mod_LoadTextures must compare the mode of any retained images before
	 * recording the mode of this load. Alias and sprite loaders use it too. */
	mod->retain_signature = Mod_RetainSignature ();
	free (buf);
	free (rogue_md5);
	Q1BSPX_Reset ();
	free (mod_bsp_realigned); // woods #bsprealign
	mod_bsp_realigned = NULL;
	mod_texturelump_shift = 0;

	if (crash && mod->type == mod_ext_invalid)
	{	//any of those formats for a world map will be screwed up.
		Sys_Error ("Mod_LoadModel: couldn't load %s", mod->name); //johnfitz -- was "Mod_NumForName"
		return NULL;
	}

	Mod_SetExtraFlags (mod); //johnfitz. spike -- moved this to be generic, because most of the flags are anyway.

	if (profile)
	{
		t_done = Sys_DoubleTime ();
		mod_load_total_time += t_done - t_start;
		mod_load_read_time += t_read - t_start;
		mod_load_calls++;
		if (t_done - t_start > 0.005)
			Con_DPrintf ("Mod_LoadModel %s: read %.1fms parse %.1fms (%u bytes)\n",
				mod->name, (t_read-t_start)*1000.0, (t_done-t_read)*1000.0, (unsigned int)model_filelen);
	}

	return mod;
}

qmodel_t *Mod_RogueMD5ForSkin (qmodel_t *mod, int skin)
{
	qmodel_t *replacement;
	aliashdr_t *hdr, *surface;

	if (!mod->rogue_md5_enabled || skin < 0)
		return NULL;
	if (!mod->rogue_md5)
	{
		mod->rogue_md5 = Z_Malloc (sizeof(*replacement));
		q_strlcpy (mod->rogue_md5->name, mod->name, sizeof(mod->name));
		mod->rogue_md5->rogue_original = mod;
		mod->rogue_md5->needload = true;
	}
	replacement = mod->rogue_md5;
	if (!(hdr = Cache_Check (&replacement->cache)))
	{
		Mod_LoadModel (replacement, false);
		hdr = replacement->cache.data;
		if (!hdr)
			return NULL;
	}
	for (surface = hdr; ; surface = (aliashdr_t *)((byte *)surface + surface->nextsurface))
	{
		if (skin >= surface->numskins)
			return NULL;
		if (!surface->nextsurface)
			break;
	}
	if (!replacement->meshvbo && !replacement->meshvboptr)
		GLMesh_LoadVertexBuffer (replacement, hdr);
	return replacement;
}

// Recent Mod_TryForName failures. QC commonly re-issues setmodel/precache
// every frame, and a miss keeps no record or slot, so without this a missing
// file would be searched for (and warned about) every frame. A small ring is
// enough: it only rate-limits retries, so evicting an entry is harmless.
#define MOD_TRYMISS_COUNT		64
#define MOD_TRYMISS_INTERVAL	1.0
static struct
{
	char	name[MAX_QPATH];
	double	time;
} mod_trymiss[MOD_TRYMISS_COUNT];
static int mod_trymiss_next;

// Optional QC loads must not exhaust the global model table with misses.
// Keep records already visible to other callers, but release an unpublished
// failed load's new record. Existing invalid records are retryable too.
qmodel_t *Mod_TryForName (const char *name)
{
	int previous_count = mod_numknown;
	qmodel_t *mod;
	int i, miss = -1;

	if (!name || !*name || strlen(name) >= MAX_QPATH)
		return NULL;
	for (i = 0; i < MOD_TRYMISS_COUNT; i++)
	{
		if (!strcmp(mod_trymiss[i].name, name))
		{
			miss = i;
			break;
		}
	}
	if (miss >= 0 && realtime >= mod_trymiss[miss].time &&
		realtime - mod_trymiss[miss].time < MOD_TRYMISS_INTERVAL)
	{	// Recent miss: skip the disk unless something else has loaded it since.
		for (i = 0; i < mod_numknown; i++)
			if (!strcmp(mod_known[i].name, name))
				break;
		if (i == mod_numknown || mod_known[i].type == mod_ext_invalid)
			return NULL;
	}
	mod = Mod_FindNameEx(name, false);
	if (!mod)
		return NULL;
	if (mod->type == mod_ext_invalid)
		mod->needload = true;
	mod_quiet_miss = (miss >= 0);	// warn on the first miss, not every retry
	Mod_LoadModel(mod, false);
	mod_quiet_miss = false;
	if (mod->type != mod_ext_invalid)
	{
		if (miss >= 0)
			mod_trymiss[miss].name[0] = 0;
		return mod;
	}

	if (miss < 0)
	{
		miss = mod_trymiss_next;
		mod_trymiss_next = (mod_trymiss_next + 1) % MOD_TRYMISS_COUNT;
		q_strlcpy(mod_trymiss[miss].name, name, sizeof(mod_trymiss[miss].name));
	}
	mod_trymiss[miss].time = realtime;

	// A rejected load has not published a handle. Never reclaim a pre-existing
	// record, or one followed by inline model records created during loading.
	if (mod_numknown == previous_count + 1 && mod == &mod_known[previous_count])
	{
		TexMgr_FreeTexturesForOwner(mod);
		memset(mod, 0, sizeof(*mod));
		mod_numknown = previous_count;
		mod_generation++;
		InvalidateTraceLineCache();
	}
	return NULL;
}

/*
==================
Mod_ForName

Loads in a model for the given name
==================
*/
qmodel_t *Mod_ForName (const char *name, qboolean crash)
{
	qmodel_t	*mod;

	mod = Mod_FindName (name);

	return Mod_LoadModel (mod, crash);
}


/*
===============================================================================

					BRUSHMODEL LOADING

===============================================================================
*/

static byte	*mod_base;


typedef struct {
    char lumpname[24]; // up to 23 chars, zero-padded
    int fileofs;  // from file start
    int filelen;
} bspx_lump_t;
typedef struct {
    char id[4];  // 'BSPX'
    int numlumps;
	bspx_lump_t lumps[1];
} bspx_header_t;
static char *bspxbase;
static bspx_header_t *bspxheader;
// woods #bsprealign -- aligned copies of misaligned bspx payloads, freed by Q1BSPX_Reset
typedef struct bspx_alignedcopy_s {
	struct bspx_alignedcopy_s *next;
	int index;
	void *data;
} bspx_alignedcopy_t;
static bspx_alignedcopy_t *bspxcopies;
//supported lumps:
//RGBLIGHTING (.lit)
//LMSHIFT (.lit2)
//LMOFFSET (LMSHIFT helper)
//LMSTYLE (LMSHIFT helper)

//unsupported lumps ('documented' elsewhere):
//BRUSHLIST (because hulls suck)
//LIGHTINGDIR (.lux)
//LIGHTING_E5BGR9 (hdr lighting)
//VERTEXNORMALS (smooth shading with dlights/rtlights)
static void *Q1BSPX_FindLump(char *lumpname, int *lumpsize)
{
	int i;
	*lumpsize = 0;
	if (!bspxheader)
		return NULL;

	for (i = 0; i < bspxheader->numlumps; i++)
	{
		if (!strncmp(bspxheader->lumps[i].lumpname, lumpname, 24))
		{
			char *data = bspxbase + bspxheader->lumps[i].fileofs;
			bspx_alignedcopy_t *copy;
			*lumpsize = bspxheader->lumps[i].filelen;
			// woods #bsprealign -- callers read payloads like LMOFFSET/LMSTYLE16 through typed pointers,
			// so hand back a 4-byte-aligned copy when the lump itself sits at a misaligned offset
			if (!((uintptr_t)data & 3) || *lumpsize <= 0)
				return data;
			for (copy = bspxcopies; copy; copy = copy->next)
				if (copy->index == i)
					return copy->data;
			copy = (bspx_alignedcopy_t *) malloc (sizeof(*copy));
			if (!copy)
			{
				*lumpsize = 0;
				return NULL;
			}
			copy->data = malloc ((size_t)*lumpsize);
			if (!copy->data)
			{
				free (copy);
				*lumpsize = 0;
				return NULL;
			}
			memcpy (copy->data, data, (size_t)*lumpsize);
			copy->index = i;
			copy->next = bspxcopies;
			bspxcopies = copy;
			return copy->data;
		}
	}
	return NULL;
}
static int Mod_ReadLittleLong (const void *data)
{
	int value;
	memcpy (&value, data, sizeof(value));
	return LittleLong (value);
}

static void Q1BSPX_Setup(qmodel_t *mod, char *filebase, size_t filelen, lump_t *lumps, int numlumps)
{
	int i;
	size_t offs = 0, headersize;
	bspx_header_t *h;

	bspxbase = filebase;
	bspxheader = NULL;

	for (i = 0; i < numlumps; i++, lumps++)
	{
		if (!lumps->filelen)
			continue;
		/* The ordinary BSP lumps are validated before this function is called. */
		if (offs < (size_t)lumps->fileofs + (size_t)lumps->filelen)
			offs = (size_t)lumps->fileofs + (size_t)lumps->filelen;
	}
	if (offs > SIZE_MAX - 3)
		return;
	offs = (offs + 3) & ~(size_t)3;
	headersize = offsetof(bspx_header_t, lumps);
	if (offs > filelen || headersize > filelen - offs)
		return; /*no space for it*/
	h = (bspx_header_t*)(filebase + offs);

	i = LittleLong(h->numlumps);
	/*verify the header*/
	if (strncmp(h->id, "BSPX", 4) ||
		i < 0)
		return;
	if ((size_t)i > (filelen - offs - headersize) / sizeof(h->lumps[0]))
		return;
	h->numlumps = i;
	while(i-->0)
	{
		h->lumps[i].fileofs = LittleLong(h->lumps[i].fileofs);
		h->lumps[i].filelen = LittleLong(h->lumps[i].filelen);
		if (h->lumps[i].fileofs & 3)
			Con_DWarning("%s contains misaligned bspx lump %.24s\n", mod->name, h->lumps[i].lumpname);
		if (h->lumps[i].fileofs < 0 || h->lumps[i].filelen < 0 ||
			(size_t)h->lumps[i].fileofs > filelen ||
			(size_t)h->lumps[i].filelen > filelen - (size_t)h->lumps[i].fileofs)
			return;
	}

	bspxheader = h;
}

static void Q1BSPX_Reset (void)
{
	while (bspxcopies) // woods #bsprealign
	{
		bspx_alignedcopy_t *next = bspxcopies->next;
		free (bspxcopies->data);
		free (bspxcopies);
		bspxcopies = next;
	}
	bspxbase = NULL;
	bspxheader = NULL;
}

/*
=================
Mod_CheckFullbrights -- johnfitz
=================
*/
static qboolean Mod_CheckFullbrights (byte *pixels, int count)
{
	int i;
	for (i = 0; i < count; i++)
	{
		if (*pixels++ > 223)
			return true;
	}
	return false;
}

static texliquid_t Mod_TextureLiquidType (const char *name)
{
	const char *checkname;

	if (!name || !name[0])
		return TEXLIQUID_NONE;

	checkname = name;
	if (checkname[0] != '*' && checkname[0] != '!')
		return TEXLIQUID_NONE;
	checkname++;

	if (!q_strncasecmp(checkname, "lava", 4))
		return TEXLIQUID_LAVA;
	if (!q_strncasecmp(checkname, "slime", 5))
		return TEXLIQUID_SLIME;
	if (!q_strncasecmp(checkname, "tele", 4))
		return TEXLIQUID_NONE;

	return TEXLIQUID_WATER;
}

static qboolean Mod_IsLiquidColorPixel (byte r, byte g, byte b, byte a)
{
	int maxc = q_max((int)r, q_max((int)g, (int)b));

	return a >= 128 && maxc >= 16;
}

typedef struct
{
	unsigned int count;
	unsigned int sum_r;
	unsigned int sum_g;
	unsigned int sum_b;
} liquid_color_bucket_t;

static void Mod_AddLiquidColorBucket (liquid_color_bucket_t *bucket, const byte *rgba)
{
	bucket->count++;
	bucket->sum_r += rgba[0];
	bucket->sum_g += rgba[1];
	bucket->sum_b += rgba[2];
}

static int Mod_BestLiquidColorBucket (const liquid_color_bucket_t *buckets, size_t bucket_count)
{
	double best_score = 0.0;
	int best_bucket = -1;
	size_t i;

	for (i = 0; i < bucket_count; i++)
	{
		unsigned int count = buckets[i].count;
		int r, g, b, value;
		double score;

		if (!count)
			continue;

		r = (int)((buckets[i].sum_r + count / 2) / count);
		g = (int)((buckets[i].sum_g + count / 2) / count);
		b = (int)((buckets[i].sum_b + count / 2) / count);
		value = q_max(r, q_max(g, b));
		score = (double)count * (64.0 + (double)value);

		if (score > best_score)
		{
			best_score = score;
			best_bucket = (int)i;
		}
	}

	return best_bucket;
}

static void Mod_SetLiquidTextureColor (texture_t *tx, double rsum, double gsum, double bsum, size_t count)
{
	float peak, min_peak, scale;

	if (!count)
		return;

	tx->liquid_color[0] = (float)(rsum / count) * (1.0f / 255.0f);
	tx->liquid_color[1] = (float)(gsum / count) * (1.0f / 255.0f);
	tx->liquid_color[2] = (float)(bsum / count) * (1.0f / 255.0f);

	peak = q_max(tx->liquid_color[0], q_max(tx->liquid_color[1], tx->liquid_color[2]));
	switch (tx->liquid_type)
	{
	case TEXLIQUID_LAVA:
		min_peak = 0.78f;
		break;
	case TEXLIQUID_SLIME:
		min_peak = 0.38f;
		break;
	default:
		min_peak = 0.42f;
		break;
	}

	if (peak > 0.001f && peak < min_peak)
	{
		scale = min_peak / peak;
		tx->liquid_color[0] *= scale;
		tx->liquid_color[1] *= scale;
		tx->liquid_color[2] *= scale;
	}

	tx->liquid_color[0] = CLAMP(0.0f, tx->liquid_color[0], 1.0f);
	tx->liquid_color[1] = CLAMP(0.0f, tx->liquid_color[1], 1.0f);
	tx->liquid_color[2] = CLAMP(0.0f, tx->liquid_color[2], 1.0f);
	tx->liquid_color_valid = true;
}

/* Big images are split into square cells this wide, reading one pixel of each. */
static unsigned int Mod_LiquidSampleStride (unsigned int width, unsigned int height)
{
	unsigned int stride = 1;

	while ((size_t)((width + stride - 1) / stride) * ((height + stride - 1) / stride) > 65536)
		stride++;
	return stride;
}

/* A scattered pixel of the cell at x,y: always the same spot would only see one part of a repeating pattern. */
static size_t Mod_LiquidSamplePixel (unsigned int x, unsigned int y, unsigned int stride, unsigned int width, unsigned int height, unsigned int *seed)
{
	if (stride > 1)
	{
		*seed ^= *seed << 13;
		*seed ^= *seed >> 17;
		*seed ^= *seed << 5;
		x += (*seed & 0xffff) % q_min(stride, width - x);
		y += (*seed >> 16) % q_min(stride, height - y);
	}
	return (size_t)y * width + x;
}

static void Mod_DetectLiquidTextureIndexed (texture_t *tx, const byte *data, unsigned int width, unsigned int height)
{
	size_t tested, glowing;
	unsigned int x, y, stride, seed = 1;
	liquid_color_bucket_t buckets[256];
	int best_index;
	qboolean allow_fullbright = (tx->liquid_type == TEXLIQUID_LAVA); // lava lives in the fullbright palette range

	if (!data || !width || !height)
		return;

	stride = Mod_LiquidSampleStride(width, height);
retry:
	tested = glowing = 0;
	best_index = -1;
	memset(buckets, 0, sizeof(buckets));

	for (y = 0; y < height; y += stride)
	for (x = 0; x < width; x += stride)
	{
		byte index = data[Mod_LiquidSamplePixel(x, y, stride, width, height, &seed)];
		byte *rgba = (byte *)&d_8to24table[index];

		if (!Mod_IsLiquidColorPixel(rgba[0], rgba[1], rgba[2], rgba[3]))
			continue;
		if (index > 223 && !allow_fullbright)
		{
			glowing++;
			continue;
		}

		tested++;
		Mod_AddLiquidColorBucket(&buckets[index], rgba);
	}

	if (glowing / 8 > tested)
	{	// not sparkles on water: the liquid itself glows
		allow_fullbright = true;
		goto retry;
	}

	if (tested >= 8)
	{
		best_index = Mod_BestLiquidColorBucket(buckets, Q_COUNTOF(buckets));
		if (best_index >= 0)
			Mod_SetLiquidTextureColor(tx, buckets[best_index].sum_r, buckets[best_index].sum_g, buckets[best_index].sum_b, buckets[best_index].count);
	}
}

static void Mod_DetectLiquidTextureRGBA (texture_t *tx, const byte *data, unsigned int width, unsigned int height)
{
	enum { bucket_count = 16 * 16 * 16 };
	size_t tested, faint;
	unsigned int x, y, stride, seed = 1;
	liquid_color_bucket_t *buckets;
	int best_bucket;
	qboolean ignore_alpha = false;

	if (!data || !width || !height)
		return;

	buckets = (liquid_color_bucket_t *)calloc(bucket_count, sizeof(*buckets));
	if (!buckets)
		return;

	stride = Mod_LiquidSampleStride(width, height);
retry:
	tested = faint = 0;
	best_bucket = -1;

	for (y = 0; y < height; y += stride)
	for (x = 0; x < width; x += stride)
	{
		const byte *rgba = data + Mod_LiquidSamplePixel(x, y, stride, width, height, &seed) * 4;
		int bucket;

		if (!rgba[3] || !Mod_IsLiquidColorPixel(rgba[0], rgba[1], rgba[2], 255))
			continue;	// invisible pixels can hold any color
		if (rgba[3] < 128 && !ignore_alpha)
		{
			faint++;
			continue;
		}

		tested++;
		bucket = ((rgba[0] >> 4) << 8) | ((rgba[1] >> 4) << 4) | (rgba[2] >> 4);
		Mod_AddLiquidColorBucket(&buckets[bucket], rgba);
	}

	if (faint / 8 > tested)
	{	// not just holes: the whole picture is see-through
		ignore_alpha = true;
		memset(buckets, 0, bucket_count * sizeof(*buckets));
		goto retry;
	}

	if (tested >= 8)
	{
		best_bucket = Mod_BestLiquidColorBucket(buckets, bucket_count);
		if (best_bucket >= 0)
			Mod_SetLiquidTextureColor(tx, buckets[best_bucket].sum_r, buckets[best_bucket].sum_g, buckets[best_bucket].sum_b, buckets[best_bucket].count);
	}

	free(buckets);
}

static void Mod_DetectLiquidTexture (texture_t *tx, enum srcformat fmt, const byte *data, unsigned int width, unsigned int height)
{
	tx->liquid_type = tx->teleporter ? TEXLIQUID_NONE : Mod_TextureLiquidType(tx->name);
	tx->liquid_color_valid = false;
	tx->liquid_color[0] = 0.0f;
	tx->liquid_color[1] = 0.0f;
	tx->liquid_color[2] = 0.0f;

	if (tx->liquid_type == TEXLIQUID_NONE)
		return;

	switch (fmt)
	{
	case SRC_INDEXED:
		Mod_DetectLiquidTextureIndexed(tx, data, width, height);
		break;
	case SRC_RGBA:
		Mod_DetectLiquidTextureRGBA(tx, data, width, height);
		break;
	default:
		break;
	}
}

static qboolean Mod_IsGrassGreenPixel (byte r, byte g, byte b, byte a)
{
	if (a < 128 || g < 36)
		return false;
	if ((int)g + 10 < (int)r)
		return false;
	if ((int)g < (int)b + 8)
		return false;
	if ((int)g * 5 < ((int)r + (int)b) * 2)
		return false;
	return true;
}

static void Mod_SetGrassTextureColor (texture_t *tx, double rsum, double gsum, double bsum, size_t green)
{
	tx->grass_color_valid = true;
	tx->grass_color[0] = CLAMP(0.025f, (float)(rsum / green) * (1.0f / 255.0f), 0.42f);
	tx->grass_color[1] = CLAMP(0.08f, (float)(gsum / green) * (1.0f / 255.0f), 0.62f);
	tx->grass_color[2] = CLAMP(0.01f, (float)(bsum / green) * (1.0f / 255.0f), 0.32f);
}

static void Mod_DetectGrassTextureIndexed (texture_t *tx, const byte *data, unsigned int width, unsigned int height)
{
	size_t i, pixels, step, tested, green;
	unsigned int counts[256];
	unsigned int sum_r[256];
	unsigned int sum_g[256];
	unsigned int sum_b[256];
	unsigned int best_count;
	int best_value;
	int best_index;

	if (!data || !width || !height)
		return;

	pixels = (size_t)width * (size_t)height;
	step = pixels > 65536 ? pixels / 65536 : 1;
	tested = green = 0;
	best_count = 0;
	best_value = -1;
	best_index = -1;
	memset(counts, 0, sizeof(counts));
	memset(sum_r, 0, sizeof(sum_r));
	memset(sum_g, 0, sizeof(sum_g));
	memset(sum_b, 0, sizeof(sum_b));

	for (i = 0; i < pixels; i += step)
	{
		byte index = data[i];
		byte *rgba = (byte *)&d_8to24table[index];

		if (rgba[3] < 128)
			continue;
		tested++;
		if (!Mod_IsGrassGreenPixel(rgba[0], rgba[1], rgba[2], rgba[3]))
			continue;

		green++;
		counts[index]++;
		sum_r[index] += rgba[0];
		sum_g[index] += rgba[1];
		sum_b[index] += rgba[2];
	}

	if (green >= 8)
	{
		for (i = 0; i < 256; i++)
		{
			unsigned int count = counts[i];
			int r, g, b, value;

			if (!count)
				continue;

			r = (int)((sum_r[i] + count / 2) / count);
			g = (int)((sum_g[i] + count / 2) / count);
			b = (int)((sum_b[i] + count / 2) / count);
			value = q_max(r, q_max(g, b));

			if (count > best_count || (count == best_count && value > best_value))
			{
				best_count = count;
				best_value = value;
				best_index = (int)i;
			}
		}

		if (best_index >= 0)
			Mod_SetGrassTextureColor(tx, sum_r[best_index], sum_g[best_index], sum_b[best_index], best_count);
		if (tested > 0 && (float)green / (float)tested >= 0.035f)
			tx->grass_detected = true;
	}
}

static void Mod_DetectGrassTextureRGBA (texture_t *tx, const byte *data, unsigned int width, unsigned int height)
{
	enum { bucket_count = 16 * 16 * 16 };
	size_t i, pixels, step, tested, green;
	unsigned int counts[bucket_count];
	unsigned int sum_r[bucket_count];
	unsigned int sum_g[bucket_count];
	unsigned int sum_b[bucket_count];
	unsigned int best_count;
	int best_value;
	int best_bucket;

	if (!data || !width || !height)
		return;

	pixels = (size_t)width * (size_t)height;
	step = pixels > 65536 ? pixels / 65536 : 1;
	tested = green = 0;
	best_count = 0;
	best_value = -1;
	best_bucket = -1;
	memset(counts, 0, sizeof(counts));
	memset(sum_r, 0, sizeof(sum_r));
	memset(sum_g, 0, sizeof(sum_g));
	memset(sum_b, 0, sizeof(sum_b));

	for (i = 0; i < pixels; i += step)
	{
		const byte *rgba = data + i * 4;
		int bucket;

		if (rgba[3] < 128)
			continue;
		tested++;
		if (!Mod_IsGrassGreenPixel(rgba[0], rgba[1], rgba[2], rgba[3]))
			continue;

		bucket = ((rgba[0] >> 4) << 8) | ((rgba[1] >> 4) << 4) | (rgba[2] >> 4);
		green++;
		counts[bucket]++;
		sum_r[bucket] += rgba[0];
		sum_g[bucket] += rgba[1];
		sum_b[bucket] += rgba[2];
	}

	if (green >= 8)
	{
		for (i = 0; i < bucket_count; i++)
		{
			unsigned int count = counts[i];
			int r, g, b, value;

			if (!count)
				continue;

			r = (int)((sum_r[i] + count / 2) / count);
			g = (int)((sum_g[i] + count / 2) / count);
			b = (int)((sum_b[i] + count / 2) / count);
			value = q_max(r, q_max(g, b));

			if (count > best_count || (count == best_count && value > best_value))
			{
				best_count = count;
				best_value = value;
				best_bucket = (int)i;
			}
		}

		if (best_bucket >= 0)
			Mod_SetGrassTextureColor(tx, sum_r[best_bucket], sum_g[best_bucket], sum_b[best_bucket], best_count);
		if (tested > 0 && (float)green / (float)tested >= 0.035f)
			tx->grass_detected = true;
	}
}

static qboolean Mod_TextureNameCanHaveGrass (const char *name)
{
	const char *checkname;

	if (!name || !name[0])
		return false;

	checkname = name;
	if (checkname[0] == '+' && checkname[1] && checkname[2])
		checkname += 2;

	if (checkname[0] == '*' || checkname[0] == '!' || checkname[0] == '{')
		return false;
	if (!q_strncasecmp(checkname, "sky", 3))
		return false;
	return true;
}

static void Mod_DetectGrassTexture (texture_t *tx, enum srcformat fmt, const byte *data, unsigned int width, unsigned int height)
{
	tx->grass_detected = false;
	tx->grass_color_valid = false;
	tx->grass_color[0] = 0.11f;
	tx->grass_color[1] = 0.34f;
	tx->grass_color[2] = 0.045f;

	if (!Mod_TextureNameCanHaveGrass(tx->name))
		return;

	switch (fmt)
	{
	case SRC_INDEXED:
		Mod_DetectGrassTextureIndexed(tx, data, width, height);
		break;
	case SRC_RGBA:
		Mod_DetectGrassTextureRGBA(tx, data, width, height);
		break;
	default:
		break;
	}
}

static texture_t *Mod_LoadMipTex(const byte *mipstart, size_t entrylen, enum srcformat *fmt, unsigned int *width, unsigned int *height, unsigned int *pixelbytes)
{
	//if offsets[0] is 0, then we've no legacy data (offsets[3] signifies the end of the extension data.
	const byte *extdata;
	union { miptex_t q1; miptex64_t q64; } header;
	miptex_t *mt = &header.q1;
	texture_t *tx;
	const byte *srcdata = NULL;
	size_t headersize, extofs, srcofs, sz;
	int j, shift = 0;
	unsigned int allocpixelbytes;
	uint64_t mip1, mip2, mip3, mip4, pixelarea, standardend;

	/* Decode an aligned local copy: entries can be unaligned or share offsets. */
	headersize = loadmodel->bspversion == BSPVERSION_QUAKE64 ? sizeof(header.q64) : sizeof(header.q1);
	if (entrylen < headersize)
		return NULL;
	memcpy (&header, mipstart, headersize);
	mt->width = LittleLong (mt->width);
	mt->height = LittleLong (mt->height);
	if (loadmodel->bspversion == BSPVERSION_QUAKE64)
		shift = LittleLong (header.q64.shift);
	else
	{
		for (j = 0; j < MIPLEVELS; j++)
		{
			mt->offsets[j] = LittleLong (mt->offsets[j]);
			if (mt->offsets[j] && (mt->offsets[j] < headersize || mt->offsets[j] > entrylen))
			{
				Con_DWarning ("Invalid mip offset for texture %.16s in %s; using missing texture\n", mt->name, loadmodel->name);
				return NULL;
			}
		}
	}
	if (!mt->width || !mt->height || mt->width > (unsigned int)INT_MAX || mt->height > (unsigned int)INT_MAX)
	{
		Con_DWarning ("Invalid texture %.16s dimensions in %s; using missing texture\n", mt->name, loadmodel->name);
		return NULL;
	}
	if (((mt->width & 15) || (mt->height & 15)) && loadmodel->bspversion != BSPVERSION_QUAKE64)
		Con_DWarning ("Texture %.16s (%u x %u) is not 16 aligned\n", mt->name, mt->width, mt->height);

	if (isDedicated)
	{
		*fmt = SRC_INDEXED;
		*width = mt->width;
		*height = mt->height;
		*pixelbytes = 0;

		tx = (texture_t *) Hunk_AllocName (sizeof(texture_t), loadname);
		memcpy (tx->name, mt->name, sizeof(tx->name));
		tx->name[sizeof(tx->name)-1] = 0;
		tx->width = mt->width;
		tx->height = mt->height;
		tx->shift = shift;
		tx->source_format = *fmt;
		tx->source_width = *width;
		tx->source_height = *height;
		tx->source_offset = 0;
		return tx;
	}

	if (loadmodel->bspversion == BSPVERSION_QUAKE64)
		extofs = entrylen;	// Quake64 does not carry texture extensions here.
	else if (!mt->offsets[0])	//the legacy data was omitted. we may still have block-compression though.
		extofs = sizeof(miptex_t);
	else
	{	//miptex makes sense and matches the standard 4-mip-levels.
		mip1 = (uint64_t)(mt->width >> 0) * (uint64_t)(mt->height >> 0);
		mip2 = (uint64_t)(mt->width >> 1) * (uint64_t)(mt->height >> 1);
		mip3 = (uint64_t)(mt->width >> 2) * (uint64_t)(mt->height >> 2);
		mip4 = (uint64_t)(mt->width >> 3) * (uint64_t)(mt->height >> 3);
		standardend = (uint64_t)mt->offsets[3] + mip4;
		if (mt->offsets[0] == sizeof(miptex_t) &&
			(uint64_t)mt->offsets[1] == (uint64_t)mt->offsets[0] + mip1 &&
			(uint64_t)mt->offsets[2] == (uint64_t)mt->offsets[1] + mip2 &&
			(uint64_t)mt->offsets[3] == (uint64_t)mt->offsets[2] + mip3 &&
			standardend <= entrylen)
			extofs = (size_t)standardend;
		else	//the numbers don't match what we expect... don't misinterpret them.
			extofs = entrylen;
	}
	if (extofs > entrylen)
		extofs = entrylen;
	extdata = mipstart + extofs;

	if (entrylen - extofs >= 4 && extdata[0] == 0 && extdata[1]==0xfb && extdata[2]==0x2b && extdata[3]==0xaf)
	for (extofs += 4; entrylen - extofs > 8; extofs += sz)
	{
		extdata = mipstart + extofs;
		sz = ((size_t)extdata[0]<<0)|((size_t)extdata[1]<<8)|((size_t)extdata[2]<<16)|((size_t)extdata[3]<<24);
		if (sz < 8 || sz > entrylen - extofs)	break;	//bad! bad! bad!
		else if (sz <= 16)	continue;	//nope, no idea

		*fmt = TexMgr_FormatForCode((char*)extdata+4);
		if (*fmt == SRC_EXTERNAL)
			continue;	//nope, no idea

		*width = ((unsigned int)extdata[8]<<0)|((unsigned int)extdata[9]<<8)|((unsigned int)extdata[10]<<16)|((unsigned int)extdata[11]<<24);
		*height = ((unsigned int)extdata[12]<<0)|((unsigned int)extdata[13]<<8)|((unsigned int)extdata[14]<<16)|((unsigned int)extdata[15]<<24);

		if (!*width || !*height || *width > (unsigned int)INT_MAX || *height > (unsigned int)INT_MAX)
			continue;	//nope, can't use that.
		// Reject oversized inputs before SafeTextureSize can round them up on older hardware.
		if (*width > (unsigned int)gl_hardware_maxsize || *height > (unsigned int)gl_hardware_maxsize)
			continue;
		if ((int)*width != TexMgr_SafeTextureSize((int)*width) || (int)*height != TexMgr_SafeTextureSize((int)*height))
			continue;	//nope, can't use that. drivers are too lame (or gl_max_size is too low).
		pixelarea = (uint64_t)*width * (uint64_t)*height;
		if (pixelarea > (uint64_t)SIZE_MAX / 8)
			continue;	// Keep TexMgr_ImageSize arithmetic representable on 32-bit builds.

		size_t pixelcount = TexMgr_ImageSize((int)*width, (int)*height, *fmt);
		if (pixelcount > (size_t)UINT_MAX ||
			pixelcount > (size_t)INT_MAX - sizeof(texture_t) ||
			pixelcount > SIZE_MAX - 16)
			continue;
		*pixelbytes = (unsigned int)pixelcount;
		if (16 + (size_t)*pixelbytes == sz)
			srcdata = extdata+16;
		break;
	}

	if (!srcdata)
	{	//no replacements, load the 8bit data.
		*fmt = SRC_INDEXED;
		*width = mt->width;
		*height = mt->height;
		pixelarea = (uint64_t)*width * (uint64_t)*height;
		if (pixelarea > (uint64_t)((size_t)INT_MAX - sizeof(texture_t)))
			goto toobig;
		*pixelbytes = (unsigned int)pixelarea;

		if (loadmodel->bspversion == BSPVERSION_QUAKE64)
			srcofs = sizeof(header.q64);
		else
		{
			srcofs = mt->offsets[0];
		}
		if (srcofs && srcofs <= entrylen)
			srcdata = mipstart + srcofs;
	}

	allocpixelbytes = *pixelbytes;
	if ((size_t)allocpixelbytes > (size_t)INT_MAX - sizeof(texture_t))
		goto toobig;
	tx = (texture_t *) Hunk_AllocNameNoFill ((int)(sizeof(texture_t) + (size_t)allocpixelbytes), loadname );
	// only clear the texture struct, not the pixel buffer following it
	memset (tx, 0, sizeof (*tx));
	memcpy (tx->name, mt->name, sizeof(tx->name));
	tx->name[sizeof(tx->name)-1] = 0;	//just in case...
	tx->width = mt->width;
	tx->height = mt->height;
	tx->shift = shift;
	tx->source_format = *fmt;
	tx->source_width = *width;
	tx->source_height = *height;
	tx->source_offset = srcdata ? (uintptr_t)(srcdata - mipstart) : 0;

	if (srcdata)
	{
		// ericw -- check for pixels extending past the end of the lump.
		// appears in the wild; e.g. jam2_tronyn.bsp (func_mapjam2),
		// kellbase1.bsp (quoth), and can lead to a segfault if we read past
		// the end of the .bsp file buffer
		srcofs = (size_t)(srcdata - mipstart);
		if ((size_t)*pixelbytes > entrylen - srcofs)
		{
			Con_DPrintf("Texture %.16s extends past end of lump\n", mt->name);
			*pixelbytes = (unsigned int)(entrylen - srcofs);
		}

		memcpy ( tx+1, srcdata, *pixelbytes);
		if (*pixelbytes < allocpixelbytes)
		{
			memset ((byte *)(tx+1) + *pixelbytes, 0, allocpixelbytes - *pixelbytes);
			/* A file reload must not read geometry or another miptex in place
			 * of the missing pixels. Keep the padded in-memory source. */
			tx->source_offset = 0;
		}
	}
	else
	{
		size_t x,y;
		for(y=0;y<tx->height;y++)
			for(x=0;x<tx->width;x++)
				((byte*)(tx+1))[y*tx->width+x] = (((x>>2)^(y>>2))&1)?6:2;
	}
	return tx;

toobig:
	Con_DWarning ("Texture %.16s in %s is too large; using missing texture\n", mt->name, loadmodel->name);
	return NULL;
}
/*
=================
Mod_CheckAnimTextureArrayQ64

Quake64 bsp
Check if we have any missing textures in the array
=================
*/
static qboolean Mod_CheckAnimTextureArrayQ64(texture_t *anims[], int numTex)
{
	int i;

	for (i = 0; i < numTex; i++)
	{
		if (!anims[i])
			return false;
	}
	return true;
}

#define MOD_TEXTURE_BATCH_MAX_JOBS 32
#define MOD_TEXTURE_BATCH_BUDGET (64u * 1024u * 1024u)

typedef struct mod_texture_batch_s
{
	texmgr_loadjob_t jobs[MOD_TEXTURE_BATCH_MAX_JOBS];
	size_t count;
	size_t estimated_bytes;
	int protected_hunk_mark;
} mod_texture_batch_t;

static size_t Mod_TextureBatchSourceSize (unsigned int width, unsigned int height, enum srcformat format)
{
	size_t pixels;
	size_t bytes_per_pixel;

	if (format == SRC_RGBA)
		bytes_per_pixel = 4u;
	else if (format == SRC_INDEXED)
		bytes_per_pixel = 1u;
	else
		return SIZE_MAX;

	if (!width || !height || (size_t)width > SIZE_MAX / (size_t)height)
		return SIZE_MAX;
	pixels = (size_t)width * (size_t)height;
	if (pixels > SIZE_MAX / bytes_per_pixel)
		return SIZE_MAX;
	return pixels * bytes_per_pixel;
}

static size_t Mod_TextureBatchEstimate (unsigned int width, unsigned int height, enum srcformat format)
{
	size_t pixels, padded_width, padded_height, padded_pixels;
	size_t bytes_per_pixel = format == SRC_RGBA ? 16u : 12u;
	size_t source_size, indexed_copy, prepared_peak;

	if (!width || !height || (size_t)width > SIZE_MAX / (size_t)height)
		return SIZE_MAX;
	pixels = (size_t)width * (size_t)height;
	if (format != SRC_RGBA && format != SRC_INDEXED)
		return SIZE_MAX;

	/*
	 * With NPOT support, 16/12 bytes per source pixel bound the retained
	 * source, conversion copy, working image, and complete mip chain.  Without
	 * it, power-of-two padding can nearly quadruple the working dimensions, so
	 * account for the padded work image plus a conservatively rounded mip chain.
	 */
	if (!gl_texture_NPOT)
	{
		for (padded_width = 1; padded_width < width; padded_width <<= 1)
			if (padded_width > SIZE_MAX / 2)
				return SIZE_MAX;
		for (padded_height = 1; padded_height < height; padded_height <<= 1)
			if (padded_height > SIZE_MAX / 2)
				return SIZE_MAX;
		if (padded_width > SIZE_MAX / padded_height)
			return SIZE_MAX;
		padded_pixels = padded_width * padded_height;
		source_size = Mod_TextureBatchSourceSize (width, height, format);
		indexed_copy = format == SRC_INDEXED ? pixels : 0;
		if (padded_pixels > SIZE_MAX / 10u)
			return SIZE_MAX;
		prepared_peak = padded_pixels * 10u;
		if (source_size > SIZE_MAX - indexed_copy ||
			source_size + indexed_copy > SIZE_MAX - prepared_peak)
			return SIZE_MAX;
		return source_size + indexed_copy + prepared_peak;
	}

	if (pixels > SIZE_MAX / bytes_per_pixel)
		return SIZE_MAX;
	return pixels * bytes_per_pixel;
}

static void Mod_FlushTextureBatch (mod_texture_batch_t *batch)
{
	size_t i;
	int current_mark;

	if (!batch->count)
		return;

	current_mark = Hunk_LowMark ();
	if (current_mark < batch->protected_hunk_mark)
		Sys_Error ("Mod_FlushTextureBatch: embedded texture storage was freed before dispatch");
	for (i = 0; i < batch->count; i++)
	{
		texmgr_loadjob_t *job = &batch->jobs[i];
		size_t source_size;

		if (job->data_owned)
			continue;
		source_size = Mod_TextureBatchSourceSize (job->width, job->height, job->format);
		if (source_size == SIZE_MAX || !Hunk_IsRangeBeforeMark(job->data, source_size, current_mark))
			Sys_Error ("Mod_FlushTextureBatch: stale embedded texture source %s", job->name);
	}
	TexMgr_LoadImageBatch (batch->jobs, batch->count);
	batch->count = 0;
	batch->estimated_bytes = 0;
	batch->protected_hunk_mark = 0;
}

/* A pending embedded job may never survive a temporary Hunk rewind past its source allocation. */
static void Mod_FreeTextureBatchHunkToMark (mod_texture_batch_t *batch, int mark)
{
	if (batch->count && mark < batch->protected_hunk_mark)
		Sys_Error ("Mod_LoadTextures: Hunk rewind would invalidate a queued texture");
	Hunk_FreeToLowMark (mark);
}

static void Mod_ReserveTextureBatch (mod_texture_batch_t *batch, size_t jobs, size_t estimated_bytes)
{
	qboolean count_full = batch->count + jobs > MOD_TEXTURE_BATCH_MAX_JOBS;
	qboolean memory_full = estimated_bytes == SIZE_MAX || batch->estimated_bytes > MOD_TEXTURE_BATCH_BUDGET ||
		batch->estimated_bytes > MOD_TEXTURE_BATCH_BUDGET - q_min(estimated_bytes, (size_t)MOD_TEXTURE_BATCH_BUDGET);

	if (batch->count && (count_full || memory_full))
		Mod_FlushTextureBatch (batch);
}

static void Mod_AddTextureBatchJob (mod_texture_batch_t *batch, qmodel_t *owner,
	const char *name, unsigned int width, unsigned int height, enum srcformat format,
	const byte *data, const char *source_file, src_offset_t source_offset,
	unsigned int flags, gltexture_t **destination, qboolean data_owned, int source_hunk_mark)
{
	texmgr_loadjob_t *job;
	size_t estimate = Mod_TextureBatchEstimate (width, height, format);
	size_t source_size;

	if (batch->count == MOD_TEXTURE_BATCH_MAX_JOBS)
		Mod_FlushTextureBatch (batch);
	if (!data_owned)
	{
		source_size = Mod_TextureBatchSourceSize (width, height, format);
		if (source_size == SIZE_MAX ||
			!Hunk_IsRangeBeforeMark(data, source_size, source_hunk_mark))
			Sys_Error ("Mod_AddTextureBatchJob: embedded texture %s is not protected by its Hunk mark", name);
		batch->protected_hunk_mark = q_max (batch->protected_hunk_mark, source_hunk_mark);
	}
	job = &batch->jobs[batch->count++];
	memset (job, 0, sizeof(*job));
	job->owner = owner;
	q_strlcpy (job->name, name, sizeof(job->name));
	job->width = width;
	job->height = height;
	job->format = format;
	job->data = data;
	q_strlcpy (job->source_file, source_file, sizeof(job->source_file));
	job->source_offset = source_offset;
	job->flags = flags;
	job->destination = destination;
	job->data_owned = data_owned;
	if (estimate == SIZE_MAX || batch->estimated_bytes > SIZE_MAX - estimate)
		batch->estimated_bytes = SIZE_MAX;
	else
		batch->estimated_bytes += estimate;
}

static byte *Mod_OwnTextureBatchData (byte *data, unsigned int width, unsigned int height,
	enum srcformat format, qboolean *malloced)
{
	byte *owned;
	size_t bytes;

	if (*malloced)
	{
		*malloced = false;
		return data;
	}

	bytes = Mod_TextureBatchSourceSize (width, height, format);
	if (bytes == SIZE_MAX)
		Sys_Error ("Mod_OwnTextureBatchData: bad image size");
	owned = (byte *)malloc (bytes);
	if (!owned)
		Sys_Error ("Mod_OwnTextureBatchData: out of memory on %u x %u texture", width, height);
	memcpy (owned, data, bytes);
	return owned;
}

/*
=================
Mod_LoadTextures
=================
*/
typedef struct
{
	int index;
	unsigned int offset;
} miptexbound_t;

static int Mod_CompareMiptexBounds (const void *a, const void *b)
{
	const miptexbound_t *ma = (const miptexbound_t *)a;
	const miptexbound_t *mb = (const miptexbound_t *)b;

	return (ma->offset > mb->offset) - (ma->offset < mb->offset);
}

static size_t *Mod_LoadMiptexBounds (const byte *data, size_t length, int *count)
{
	const dmiptexlump_t *m;
	size_t tablesize, entryheadersize;
	size_t *mipends = NULL;
	miptexbound_t *bounds = NULL;
	int i, j, nummiptex, dataofs, numbounds = 0;

	//johnfitz -- don't return early if no textures; still need to create dummy texture
	if (!length)
	{
		Con_Printf ("Mod_LoadTextures: no textures in bsp file\n");
		nummiptex = 0;
		m = NULL; // no table
	}
	else if ((size_t)length < sizeof(m->nummiptex))
	{
		Con_Warning ("Invalid texture table in %s; using missing textures\n", loadmodel->name);
		nummiptex = 0;
		m = NULL;
	}
	else
	{
		m = (const dmiptexlump_t *)data;
		nummiptex = Mod_ReadLittleLong (m);
		if (nummiptex < 0 || (size_t)nummiptex > ((size_t)length - sizeof(m->nummiptex)) / sizeof(m->dataofs[0]) ||
			(size_t)nummiptex > ((size_t)INT_MAX / sizeof(*loadmodel->textures)) - 2 ||
			(size_t)nummiptex > SIZE_MAX / sizeof(*mipends) || (size_t)nummiptex > SIZE_MAX / sizeof(*bounds))
		{
			Con_Warning ("Invalid texture table in %s; using missing textures\n", loadmodel->name);
			nummiptex = 0;
			m = NULL;
		}
	}
	//johnfitz

	if (nummiptex)
	{
		tablesize = sizeof(m->nummiptex) + (size_t)nummiptex * sizeof(m->dataofs[0]);
		entryheadersize = (loadmodel->bspversion == BSPVERSION_QUAKE64) ? sizeof(miptex64_t) : sizeof(miptex_t);
		mipends = (size_t *)malloc((size_t)nummiptex * sizeof(*mipends));
		bounds = (miptexbound_t *)malloc((size_t)nummiptex * sizeof(*bounds));
		if (!mipends || !bounds)
		{
			Con_Warning ("Not enough memory for texture table in %s; using missing textures\n", loadmodel->name);
			free(mipends);
			free(bounds);
			mipends = NULL;
			bounds = NULL;
			nummiptex = 0;
		}
		else
		{
			memset(mipends, 0, (size_t)nummiptex * sizeof(*mipends));
			for (i = 0; i < nummiptex; i++)
			{
				dataofs = Mod_ReadLittleLong ((const byte *)m + sizeof(m->nummiptex) + (size_t)i * sizeof(m->dataofs[0]));
				if (dataofs == -1)
					continue;
				if (dataofs < 0 || (size_t)dataofs < tablesize ||
					(size_t)dataofs > (size_t)length ||
					entryheadersize > (size_t)length - (size_t)dataofs)
				{
					Con_DWarning ("Invalid texture %d offset in %s; using missing texture\n", i, loadmodel->name);
					continue;
				}
				bounds[numbounds].index = i;
				bounds[numbounds].offset = (unsigned int)dataofs;
				numbounds++;
			}

			qsort(bounds, (size_t)numbounds, sizeof(*bounds), Mod_CompareMiptexBounds);
			for (i = 0; i < numbounds; )
			{
				int first = i;
				unsigned int offset = bounds[i].offset;
				while (i < numbounds && bounds[i].offset == offset)
					i++;
				for (j = first; j < i; j++)
					mipends[bounds[j].index] = (i < numbounds) ? bounds[i].offset : (size_t)length;
			}
		}
	}

	free (bounds);
	*count = nummiptex;
	return mipends;
}

/*
=================
Mod_PrefetchTextureImages -- tb

Queues the external images Mod_LoadTextures is about to look for so they can
be decoded in parallel, and returns whether it began a prefetch for the caller
to end.  This must follow the lookups below: primary name, fallback if it's
missing.  Only gl_load24bit 1 is mirrored; other modes load serially as before.
=================
*/
static qboolean Mod_PrefetchTextureImages (const dmiptexlump_t *m, const size_t *mipends, int nummiptex, size_t entryheadersize)
{
	char mapname[MAX_OSPATH], primary[MAX_OSPATH], fallback[MAX_OSPATH];
	char name[17];
	int i;

	if (isDedicated || gl_load24bit.value != 1 || TexMgr_ParallelWorkers () <= 1 || !Image_PrefetchBegin (Mod_TextureMinPathID (loadmodel)))
		return false;

	COM_StripExtension (loadmodel->name + 5, mapname, sizeof(mapname));
	for (i = nummiptex; i --> 0; )
	{
		int dataofs;
		size_t entrylen, k;

		if (!mipends[i])
			continue;
		dataofs = Mod_ReadLittleLong ((const byte *)m + sizeof(m->nummiptex) + (size_t)i * sizeof(m->dataofs[0]));
		entrylen = mipends[i] - (size_t)dataofs;
		if (entryheadersize > entrylen)
			continue;
		memcpy (name, (const byte *)m + dataofs, 16);
		name[16] = 0;
		if (!name[0])
			q_snprintf (name, sizeof(name), "unnamed%d", i);
		if (name[0] == '*' || !q_strncasecmp (name, "sky", 3))
			continue;	// warp and sky textures look elsewhere
		for (k = 1; name[k]; k++)
			if (name[k] == '*')
				name[k] = '#';
		q_snprintf (primary, sizeof(primary), "textures/%s/%s", mapname, name);
		q_snprintf (fallback, sizeof(fallback), "textures/#%s", name + 1);
		Image_PrefetchTexture (primary, fallback);
	}
	return true;
}

/*
=================
Mod_ClaimRetainedTextures -- tb

Reuses the textures this model kept from its last load in place of finding and
decoding the same files again.  Mirrors the lookups of the regular texture path
below (gl_load24bit 1), and restores the grass analysis made from the pixels.
=================
*/
static qboolean Mod_ClaimRetainedTextures (texture_t *tx)
{
	char mapname[MAX_OSPATH], name[MAX_OSPATH], extra[MAX_OSPATH];
	gltexture_t *base;

	COM_StripExtension (loadmodel->name + 5, mapname, sizeof(mapname));
	q_snprintf (name, sizeof(name), "textures/%s/%s", mapname, tx->name);
	base = TexMgr_ClaimRetainedTexture (loadmodel, name);
	if (!base)
	{
		q_snprintf (name, sizeof(name), "textures/#%s", tx->name + 1);
		base = TexMgr_ClaimRetainedTexture (loadmodel, name);
	}
	if (!base)
		return false;
	if (!base->grass_stored)
	{	// can't reproduce the analysis, so load it the ordinary way
		base->retained = true;
		return false;
	}
	tx->gltexture = base;
	tx->grass_detected = base->grass_detected;
	tx->grass_color_valid = base->grass_color_valid;
	VectorCopy (base->grass_color, tx->grass_color);

	q_snprintf (extra, sizeof(extra), "%s_glow", name);
	tx->fullbright = TexMgr_ClaimRetainedTexture (loadmodel, extra);
	if (!tx->fullbright)
	{
		q_snprintf (extra, sizeof(extra), "%s_luma", name);
		tx->fullbright = TexMgr_ClaimRetainedTexture (loadmodel, extra);
	}
	return true;
}

/* Re-select images without replacing textures referenced by BSP surfaces. */
static void Mod_UploadBrushTexture (texture_t *tx, mod_texture_batch_t *batch, qboolean retain_active)
{
	char texturename[64], filename[MAX_OSPATH], mapname[MAX_OSPATH];
	src_offset_t offset = tx->source_offset ? tx->source_offset : (src_offset_t)(tx + 1);
	const char *source_file = tx->source_offset ? loadmodel->name : "";
	int mark, fwidth, fheight;
	byte *data;
	qboolean malloced;
	enum srcformat fmt = tx->source_format;
	unsigned int imgwidth = tx->source_width, imgheight = tx->source_height;
	unsigned int imgpixels = imgwidth * imgheight;
	const unsigned int strict = Mod_TextureStrictFlag (loadmodel);
	const unsigned int min_path_id = Mod_TextureMinPathID (loadmodel);

	if (!q_strncasecmp(tx->name,"sky",3)) //sky texture //also note -- was Q_strncmp, changed to match qbsp
	{
		Mod_FlushTextureBatch (batch);
		if (!gl_load24bit.value || !Sky_LoadExternalTextures(loadmodel, tx)) // woods #extsky
		{
			if (loadmodel->bspversion == BSPVERSION_QUAKE64)
				Sky_LoadTextureQ64 (loadmodel, tx);
			else
				Sky_LoadTexture (loadmodel, tx, fmt, imgwidth, imgheight);
		}
	}
	else if (tx->name[0] == '*') //warping texture
	{
		Mod_FlushTextureBatch (batch);
		enum srcformat rfmt = SRC_RGBA;
		fwidth = fheight = 0;
		malloced = false;
		//external textures -- first look in "textures/mapname/" then look in "textures/"
		mark = Hunk_LowMark();
		COM_StripExtension (loadmodel->name + 5, mapname, sizeof(mapname));
		q_snprintf (filename, sizeof(filename), "textures/%s/#%s", mapname, tx->name+1); //this also replaces the '*' with a '#'

		if (gl_load24bit.value == 2) // woods #load24bit2
		{
			data = /*!gl_load24bit.value ? NULL : */Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced); // woods load water
			if (!data)
			{
				q_snprintf (filename, sizeof(filename), "textures/#%s", tx->name+1);
				data = /*!gl_load24bit.value ? NULL : */Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced); // woods load water
			}
		}
		else
		{
			data = !gl_load24bit.value ? NULL : Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			if (!data)
			{
				q_snprintf (filename, sizeof(filename), "textures/#%s", tx->name + 1);
				data = !gl_load24bit.value ? NULL : Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			}
		}

		/* Generate from the original pixels before a diffuse upload can rescale them. */
		if (tx->teleporter)
		{
			R_TeleportLoadNormal(loadmodel, tx, fmt, (const byte *)(tx + 1), imgwidth, imgheight);
			if (tx->tele_normal)
				loadmodel->hasteletextures = true;
		}

		//now load whatever we found
		if (data && !r_fastturb.value) //load external image // woods #fastturb
		{
			q_strlcpy (texturename, filename, sizeof(texturename));
			Mod_DetectLiquidTexture(tx, rfmt, data, fwidth, fheight); // woods #autocshift
			if (!tx->liquid_color_valid) // compressed replacement, so go by the map's own pixels
				Mod_DetectLiquidTexture(tx, fmt, (byte *)(tx+1), imgwidth, imgheight);
			tx->gltexture = TexMgr_LoadImage (loadmodel, texturename, fwidth, fheight,
				rfmt, data, filename, 0, TEXPREF_MIPMAP | strict); // woods #watermip
		}
		else //use the texture from the bsp file
		{
			q_snprintf (texturename, sizeof(texturename), "%s:%s", loadmodel->name, tx->name);
			Mod_DetectLiquidTexture(tx, fmt, (byte *)(tx+1), imgwidth, imgheight); // woods #autocshift
			byte *pixels = (byte *)(tx + 1);
			if (fmt == SRC_RGBA)
			{
				size_t bytes = TexMgr_ImageSize (imgwidth, imgheight, fmt);
				pixels = Hunk_AllocNoFill ((int)bytes);
				memcpy (pixels, tx + 1, bytes);
			}
			tx->gltexture = TexMgr_LoadImage (loadmodel, texturename, imgwidth, imgheight,
				fmt, pixels, source_file, offset, TEXPREF_MIPMAP); // woods #watermip
		}

		Hunk_FreeToLowMark (mark);
		if (malloced)
			free(data);
	}
	else //regular texture
	{
		// ericw -- fence textures
		int	extraflags;
		enum srcformat rfmt = SRC_RGBA;
		fwidth = fheight = 0;
		malloced = false;

		extraflags = 0;
		if (tx->name[0] == '{')
			extraflags |= TEXPREF_ALPHA;
		// ericw

		if (retain_active && Mod_ClaimRetainedTextures (tx))
			return;

		//external textures -- first look in "textures/mapname/" then look in "textures/"
		mark = Hunk_LowMark ();
		COM_StripExtension (loadmodel->name + 5, mapname, sizeof(mapname));
		q_snprintf (filename, sizeof(filename), "textures/%s/%s", mapname, tx->name);

		if (gl_load24bit.value == 2) // woods #load24bit2
		{
			qboolean brushbsp = isSpecialMap(mapname);

			if (brushbsp)
				data = Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			else
				data = (!gl_load24bit.value || gl_load24bit.value == 2) ? NULL : Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			if (!data)
			{
				q_snprintf(filename, sizeof(filename), "textures/%s", tx->name);
				if (brushbsp)
					data = Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
				else
					data = (!gl_load24bit.value || gl_load24bit.value == 2) ? NULL : Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			}
		}
		else
		{
			data = (!gl_load24bit.value || gl_load24bit.value == 2) ? NULL : Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			if (!data)
			{
				q_snprintf (filename, sizeof(filename), "textures/#%s", tx->name + 1);
				data = (!gl_load24bit.value || gl_load24bit.value == 2) ? NULL : Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			}
		}

		//now load whatever we found
		if (data) //load external image
		{
			char filename2[MAX_OSPATH];
			byte *owned_data;
			size_t estimate;
			qboolean batchable;

			Mod_DetectGrassTexture(tx, rfmt, data, fwidth, fheight); // woods #grass
			batchable = fwidth > 0 && fheight > 0 && (rfmt == SRC_RGBA || rfmt == SRC_INDEXED);
			if (batchable)
			{
				estimate = Mod_TextureBatchEstimate ((unsigned int)fwidth, (unsigned int)fheight, rfmt);
				Mod_ReserveTextureBatch (batch, 1, estimate);
				owned_data = Mod_OwnTextureBatchData (data, (unsigned int)fwidth,
					(unsigned int)fheight, rfmt, &malloced);
				Mod_AddTextureBatchJob (batch, loadmodel, filename,
					(unsigned int)fwidth, (unsigned int)fheight, rfmt, owned_data,
					filename, 0, TEXPREF_MIPMAP | extraflags | strict, &tx->gltexture, true, 0);
				data = NULL;
			}
			else
			{
				Mod_FlushTextureBatch (batch);
				tx->gltexture = TexMgr_LoadImage (loadmodel, filename, fwidth, fheight,
					rfmt, data, filename, 0, TEXPREF_MIPMAP | extraflags | strict );
			}

			//now try to load glow/luma image from the same place
			if (malloced)
				free(data);
			data = NULL;
			malloced = false;
			Mod_FreeTextureBatchHunkToMark (batch, mark);
			q_snprintf (filename2, sizeof(filename2), "%s_glow", filename);
			data = (!gl_load24bit.value || gl_load24bit.value == 2)?NULL:Image_LoadImageFrom (filename2, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			if (!data)
			{
				q_snprintf (filename2, sizeof(filename2), "%s_luma", filename);
				data = (!gl_load24bit.value || gl_load24bit.value == 2)?NULL:Image_LoadImageFrom (filename2, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
			}

			if (data)
			{
				batchable = fwidth > 0 && fheight > 0 && (rfmt == SRC_RGBA || rfmt == SRC_INDEXED);
				if (batchable)
				{
					estimate = Mod_TextureBatchEstimate ((unsigned int)fwidth, (unsigned int)fheight, rfmt);
					Mod_ReserveTextureBatch (batch, 1, estimate);
					owned_data = Mod_OwnTextureBatchData (data, (unsigned int)fwidth,
						(unsigned int)fheight, rfmt, &malloced);
					Mod_AddTextureBatchJob (batch, loadmodel, filename2,
						(unsigned int)fwidth, (unsigned int)fheight, rfmt, owned_data,
						filename2, 0, TEXPREF_MIPMAP | extraflags | strict, &tx->fullbright, true, 0);
					data = NULL;
				}
				else
				{
					Mod_FlushTextureBatch (batch);
					tx->fullbright = TexMgr_LoadImage (loadmodel, filename2, fwidth, fheight,
						rfmt, data, filename2, 0, TEXPREF_MIPMAP | extraflags | strict );
				}
			}
		}
		else //use the texture from the bsp file
		{
			qboolean hasfullbright;
			size_t estimate, needed_estimate;
			size_t needed_jobs;

			q_snprintf (texturename, sizeof(texturename), "%s:%s", loadmodel->name, tx->name);
			Mod_DetectGrassTexture(tx, fmt, (byte *)(tx+1), imgwidth, imgheight); // woods #grass
			hasfullbright = fmt == SRC_INDEXED && Mod_CheckFullbrights ((byte *)(tx+1), imgpixels);

			if (fmt == SRC_INDEXED)
			{
				estimate = Mod_TextureBatchEstimate (imgwidth, imgheight, fmt);
				needed_jobs = hasfullbright ? 2u : 1u;
				needed_estimate = estimate;
				if (hasfullbright)
				{
					if (needed_estimate == SIZE_MAX || needed_estimate > SIZE_MAX - estimate)
						needed_estimate = SIZE_MAX;
					else
						needed_estimate += estimate;
				}
				Mod_ReserveTextureBatch (batch, needed_jobs, needed_estimate);
				Mod_AddTextureBatchJob (batch, loadmodel, texturename,
					imgwidth, imgheight, fmt, (byte *)(tx+1), source_file,
					offset, TEXPREF_MIPMAP | (hasfullbright ? TEXPREF_NOBRIGHT : 0) | extraflags,
					&tx->gltexture, false, mark);
				if (hasfullbright)
				{
					q_snprintf (texturename, sizeof(texturename), "%s:%s_glow", loadmodel->name, tx->name);
					Mod_AddTextureBatchJob (batch, loadmodel, texturename,
						imgwidth, imgheight, fmt, (byte *)(tx+1), source_file,
						offset, TEXPREF_MIPMAP | TEXPREF_FULLBRIGHT | extraflags,
						&tx->fullbright, false, mark);
				}
			}
			else
			{
				Mod_FlushTextureBatch (batch);
				byte *pixels = (byte *)(tx + 1);
				if (fmt == SRC_RGBA)
				{
					size_t bytes = TexMgr_ImageSize (imgwidth, imgheight, fmt);
					pixels = Hunk_AllocNoFill ((int)bytes);
					memcpy (pixels, tx + 1, bytes);
				}
				tx->gltexture = TexMgr_LoadImage (loadmodel, texturename, imgwidth, imgheight,
					fmt, pixels, source_file, offset, TEXPREF_MIPMAP | extraflags);
			}
		}
		if (malloced)
			free(data);
		Mod_FreeTextureBatchHunkToMark (batch, mark);
	}
}

static void Mod_LoadTextures (lump_t *l)
{
	int		i, j, k, num, maxanim, altmax;
	miptex_t	*mt;
	texture_t	*tx, *tx2;
	texture_t	*anims[10];
	texture_t	*altanims[10];
	dmiptexlump_t	*m;
//johnfitz -- more variables
	int			nummiptex;
//johnfitz
	enum srcformat fmt;	//spike
	unsigned int imgwidth, imgheight, imgpixels;
	size_t entryheadersize, entrylen;
	size_t *mipends;
	int dataofs;
	mod_texture_batch_t texture_batch;
	qboolean retain_active = false, prefetching = false;

	memset (&texture_batch, 0, sizeof(texture_batch));

	if (loadmodel->textures_retained)
	{
		if (loadmodel->retain_signature == Mod_RetainSignature () && gl_load24bit.value == 1)
			retain_active = true;
		else
		{
			TexMgr_FreeTexturesForOwner (loadmodel);
			loadmodel->textures_retained = false;
		}
	}

	loadmodel->retain_signature = Mod_RetainSignature ();	// what the textures made below depend on

	m = (dmiptexlump_t *)(mod_base + l->fileofs);
	mipends = Mod_LoadMiptexBounds ((const byte *)m, (size_t)l->filelen, &nummiptex);
	entryheadersize = loadmodel->bspversion == BSPVERSION_QUAKE64 ? sizeof(miptex64_t) : sizeof(miptex_t);

	if (!retain_active)	// a model reusing its kept textures finds few images to decode
		prefetching = Mod_PrefetchTextureImages (m, mipends, nummiptex, entryheadersize);

	loadmodel->numtextures = nummiptex + 2; //johnfitz -- need 2 dummy texture chains for missing textures
	loadmodel->textures = (texture_t **) Hunk_AllocName (loadmodel->numtextures * sizeof(*loadmodel->textures) , loadname);

	//spike -- run backwards to retain the historical allocation order.
	for (i = nummiptex; i --> 0; )
	{
		if (!mipends[i])
			continue;
		dataofs = Mod_ReadLittleLong ((byte *)m + sizeof(m->nummiptex) + (size_t)i * sizeof(m->dataofs[0]));
		entrylen = mipends[i] - (size_t)dataofs;
		if (entryheadersize > entrylen)
		{
			Con_DWarning ("Overlapping texture %d header in %s; using missing texture\n", i, loadmodel->name);
			continue;
		}
		mt = (miptex_t *)((byte *)m + dataofs);
		tx = Mod_LoadMipTex((const byte *)mt, entrylen, &fmt, &imgwidth, &imgheight, &imgpixels);
		if (!tx)
			continue;
		loadmodel->textures[i] = tx;
		if (tx->source_offset)
			tx->source_offset += (uintptr_t)((byte *)mt - mod_base) + mod_texturelump_shift; // woods #bsprealign

		if (!tx->name[0]) // woods (aerowalk.bsp)
		{
			q_snprintf(tx->name, sizeof(tx->name), "unnamed%d", i);
			Con_DPrintf ("unnamed texture in %s, renaming to %s\n", loadmodel->name, tx->name);
		}

		if (tx->name[0] && strchr(tx->name + 1, '*')) // woods (oldcrat.bsp)
		{
			char safename[sizeof(tx->name)];

			q_strlcpy(safename, tx->name, sizeof(safename));

			for (size_t k = 1; safename[k]; ++k)
				if (safename[k] == '*')
					safename[k] = '#';

			Con_DPrintf("texture \"%s\" in %s renamed to \"%s\" to avoid wildcard\n",
				tx->name, loadmodel->name, safename);

			q_strlcpy(tx->name, safename, sizeof(tx->name));
		}

		tx->teleporter = !q_strncasecmp (tx->name, "*tele", 5);
		if (!isDedicated)
			Mod_UploadBrushTexture (tx, &texture_batch, retain_active);
		//johnfitz
	}
	Mod_FlushTextureBatch (&texture_batch);
	if (prefetching)
		Image_PrefetchEnd ();
	if (loadmodel->textures_retained)
	{	// whatever this load didn't claim isn't coming back
		TexMgr_FreeRetainedTexturesForOwner (loadmodel);
		loadmodel->textures_retained = false;
	}
	free(mipends);

	//johnfitz -- last 2 slots in array should be filled with dummy textures
	loadmodel->textures[loadmodel->numtextures-2] = r_notexture_mip; //for lightmapped surfs
	loadmodel->textures[loadmodel->numtextures-1] = r_notexture_mip2; //for SURF_DRAWTILED surfs

//
// sequence the animations
//
	if (isDedicated)
		return;

	for (i=0 ; i<nummiptex ; i++)
	{
		tx = loadmodel->textures[i];
		if (!tx || tx->name[0] != '+')
			continue;
		if (tx->anim_next)
			continue;	// already sequenced

	// find the number of frames in the animation
		memset (anims, 0, sizeof(anims));
		memset (altanims, 0, sizeof(altanims));

		maxanim = tx->name[1];
		altmax = 0;
		if (maxanim >= 'a' && maxanim <= 'z')
			maxanim -= 'a' - 'A';
		if (maxanim >= '0' && maxanim <= '9')
		{
			maxanim -= '0';
			altmax = 0;
			anims[maxanim] = tx;
			maxanim++;
		}
		else if (maxanim >= 'A' && maxanim <= 'J')
		{
			altmax = maxanim - 'A';
			maxanim = 0;
			altanims[altmax] = tx;
			altmax++;
		}
		else
		{	// a map file naming a texture "+<junk>": leave it static rather than killing the process
			Con_DWarning ("Bad animating texture %s in %s\n", tx->name, loadmodel->name);
			continue;
		}

		for (j=i+1 ; j<nummiptex ; j++)
		{
			tx2 = loadmodel->textures[j];
			if (!tx2 || tx2->name[0] != '+')
				continue;
			if (strcmp (tx2->name+2, tx->name+2))
				continue;

			num = tx2->name[1];
			if (num >= 'a' && num <= 'z')
				num -= 'a' - 'A';
			if (num >= '0' && num <= '9')
			{
				num -= '0';
				anims[num] = tx2;
				if (num+1 > maxanim)
					maxanim = num + 1;
			}
			else if (num >= 'A' && num <= 'J')
			{
				num = num - 'A';
				altanims[num] = tx2;
				if (num+1 > altmax)
					altmax = num+1;
			}
			else
			{
				Con_DWarning ("Bad animating texture %s in %s\n", tx2->name, loadmodel->name);
				continue;
			}
		}

		if (loadmodel->bspversion == BSPVERSION_QUAKE64 && !Mod_CheckAnimTextureArrayQ64(anims, maxanim))
			continue; // Just pretend this is a normal texture

#define	ANIM_CYCLE	2
	// every frame has to be present before anything is linked: the map file decides which of these
	// exist, and half-linking a chain (or a NULL anim_next) is worse than leaving it static.
		for (j=0 ; j<maxanim && anims[j] ; j++)
			;
		for (k=0 ; k<altmax && altanims[k] ; k++)
			;
		if (j < maxanim || k < altmax)
		{
			Con_DWarning ("Missing frame %i of %s in %s\n", j < maxanim ? j : k, tx->name, loadmodel->name);
			continue;	// treat as normal textures
		}

	// link them all together
		for (j=0 ; j<maxanim ; j++)
		{
			tx2 = anims[j];
			tx2->anim_total = maxanim * ANIM_CYCLE;
			tx2->anim_min = j * ANIM_CYCLE;
			tx2->anim_max = (j+1) * ANIM_CYCLE;
			tx2->anim_next = anims[ (j+1)%maxanim ];
			if (altmax)
				tx2->alternate_anims = altanims[0];
		}
		for (j=0 ; j<altmax ; j++)
		{
			tx2 = altanims[j];
			tx2->anim_total = altmax * ANIM_CYCLE;
			tx2->anim_min = j * ANIM_CYCLE;
			tx2->anim_max = (j+1) * ANIM_CYCLE;
			tx2->anim_next = altanims[ (j+1)%altmax ];
			if (maxanim)
				tx2->alternate_anims = anims[0];
		}
	}
}

/*
=================
Mod_LoadLighting -- johnfitz -- replaced with lit support code via lordhavoc
=================
*/
typedef struct mod_lightingsource_s
{
	int rawsize, hdrsize, rgbsize;
	byte *raw, *hdr, *rgb;
} mod_lightingsource_t;

static void Mod_InitLightingSourceView (mod_lightingsource_t *source, const lump_t *l)
{
	byte *data;
	int size;

	memset (source, 0, sizeof(*source));
	source->rawsize = l->filelen;
	if (l->filelen)
		source->raw = mod_base + l->fileofs;
	data = Q1BSPX_FindLump ("LIGHTING_E5BGR9", &size);
	if (data && size > 0 && !(size % 4) && (!l->filelen || (size_t)size == (size_t)l->filelen * 4))
	{
		source->hdrsize = size;
		source->hdr = data;
	}
	data = Q1BSPX_FindLump ("RGBLIGHTING", &size);
	if (data && size > 0 && !(size % 3) && (!l->filelen || (size_t)size == (size_t)l->filelen * 3))
	{
		source->rgbsize = size;
		source->rgb = data;
	}
}

static void Mod_CaptureLightingSource (lump_t *l)
{
	mod_lightingsource_t view;
	mod_lightingsource_t *source = Hunk_AllocName (sizeof(*source), loadname);

	Mod_InitLightingSourceView (&view, l);
	loadmodel->lighting_source = source;
	source->rawsize = view.rawsize;
	if (view.rawsize)
	{
		source->raw = Hunk_AllocNameNoFill (view.rawsize, loadname);
		memcpy (source->raw, view.raw, view.rawsize);
	}
	/* Retain only lighting lumps from this validated BSP. Live toggles then
	 * use the same inputs as its geometry, without rereading/checksumming it. */
	if (view.hdrsize)
	{
		source->hdrsize = view.hdrsize;
		source->hdr = Hunk_AllocNameNoFill (view.hdrsize, loadname);
		memcpy (source->hdr, view.hdr, view.hdrsize);
	}
	if (view.rgbsize)
	{
		source->rgbsize = view.rgbsize;
		source->rgb = Hunk_AllocNameNoFill (view.rgbsize, loadname);
		memcpy (source->rgb, view.rgb, view.rgbsize);
	}
}

static void Mod_LoadLighting (const mod_lightingsource_t *source)
{
	int i, mark;
	byte *in, *out, *data;
	byte d, q64_b0, q64_b1;
	char litfilename[MAX_OSPATH];
	unsigned int path_id;
	unsigned int rawsize = source->rawsize;

	loadmodel->flags &= ~MOD_HDRLIGHTING; //just in case.
	loadmodel->lightdata = NULL;
	loadmodel->lightdatasamples = 0;
	loadmodel->lighting_generation = ++mod_lighting_generation;
	loadmodel->lighting_mode = gl_loadlitfiles.value;
	q_strlcpy (loadmodel->lighting_dir, external_lits_dir.string, sizeof(loadmodel->lighting_dir));
	// LordHavoc: check for a .lit file
	q_strlcpy(litfilename, loadmodel->name, sizeof(litfilename));
	COM_StripExtension(litfilename, litfilename, sizeof(litfilename));
	q_strlcat(litfilename, ".lit", sizeof(litfilename));
	mark = Hunk_LowMark();
	data = NULL;

	if (gl_loadlitfiles.value >= 1) // woods #loadlits #litdir
	{
		char altlitfilename[MAX_OSPATH];
		qboolean try_external = false;

		// Check if we should try external lits first
		if (gl_loadlitfiles.value >= 2 && external_lits_dir.string[0])
		{
			q_snprintf(altlitfilename, sizeof(altlitfilename), "maps/%s/%s",
				external_lits_dir.string, COM_SkipPath(litfilename));

			if (gl_loadlitfiles.value == 2 ||
				(gl_loadlitfiles.value == 3 && (rand() & 1)))
			{
				try_external = true;
			}

			if (try_external && COM_FileExists(altlitfilename, NULL))
			{
				Con_DPrintf2("trying to load %s\n", altlitfilename);
				data = (byte*)COM_LoadHunkFile(altlitfilename, &path_id);
			}
		}

		// Load standard .lit file if no external data loaded
		if (!data)
			data = (byte*)COM_LoadHunkFile(litfilename, &path_id);
	}
	if (data)
	{
		// use lit file only from the same gamedir as the map
		// itself or from a searchpath with higher priority.
		if (path_id < loadmodel->path_id)
		{
			Hunk_FreeToLowMark(mark);
			Con_DPrintf("ignored %s from a gamedir with lower priority\n", litfilename);
		}
		else
		if (com_filesize >= 8 && data[0] == 'Q' && data[1] == 'L' && data[2] == 'I' && data[3] == 'T')
		{
			i = LittleLong(((int *)data)[1]);
			if (i == 1)
			{
				if (8+(size_t)rawsize*3 == (size_t)com_filesize)
				{
					Con_DPrintf2("%s loaded (ldr)\n", litfilename);
					loadmodel->lightdata = data + 8;
					loadmodel->lightdatasamples = rawsize;
					return;
				}
				Hunk_FreeToLowMark(mark);
				Con_Printf("Outdated .lit file (%s should be %u bytes, not %u)\n", litfilename, 8+(unsigned)rawsize*3, (unsigned)com_filesize);
			}
			else if (i == 0x10001)
			{
				if (8+(size_t)rawsize*4 == (size_t)com_filesize)
				{
					Con_DPrintf2("%s loaded (hdr)\n", litfilename);
					loadmodel->lightdata = data + 8;
					loadmodel->lightdatasamples = rawsize;
					loadmodel->flags |= MOD_HDRLIGHTING;
					for (size_t sample = 0; sample < loadmodel->lightdatasamples; sample++)
						((int*)loadmodel->lightdata)[sample] = LittleLong(((int*)loadmodel->lightdata)[sample]);
					return;
				}
				Hunk_FreeToLowMark(mark);
				Con_Printf("Outdated .lit file (%s should be %u bytes, not %u)\n", litfilename, 8+(unsigned)rawsize*4, (unsigned)com_filesize);
			}
			else
			{
				Hunk_FreeToLowMark(mark);
				Con_Printf("Unknown .lit file version (%d)\n", i);
			}
		}
		else
		{
			Hunk_FreeToLowMark(mark);
			Con_Printf("Corrupt .lit file (old version?), ignoring\n");
		}
	}
	// LordHavoc: no .lit found, expand the white lighting data to color

	// Quake64 bsp lighmap data
	if (loadmodel->bspversion == BSPVERSION_QUAKE64 && rawsize)
	{
		// RGB lightmap samples are packed in 16bits.
		// RRRRR GGGGG BBBBBB

		loadmodel->lightdata = (byte *) Hunk_AllocNameNoFill ( (rawsize / 2)*3, litfilename);
		loadmodel->lightdatasamples = (rawsize / 2);
		in = source->raw;
		out = loadmodel->lightdata;

		for (unsigned int i = 0;i < (rawsize / 2) ;i++)
		{
			q64_b0 = *in++;
			q64_b1 = *in++;

			*out++ = q64_b0 & 0xf8;/* 0b11111000 */
			*out++ = ((q64_b0 & 0x07) << 5) + ((q64_b1 & 0xc0) >> 5);/* 0b00000111, 0b11000000 */
			*out++ = (q64_b1 & 0x3f) << 2;/* 0b00111111 */
		}
		return;
	}

	if (gl_loadlitfiles.value > 0) // woods #loadlits
	{
		in = source->hdr;
		if (in)
		{
			loadmodel->lightdata = (byte*)Hunk_AllocName(source->hdrsize, litfilename);
			loadmodel->lightdatasamples = source->hdrsize / 4;
			memcpy(loadmodel->lightdata, in, source->hdrsize);
			loadmodel->flags |= MOD_HDRLIGHTING;
			Con_DPrintf("bspx hdr lighting loaded\n");
			for (size_t sample = 0; sample < loadmodel->lightdatasamples; sample++)    // native endian...
				((int*)loadmodel->lightdata)[sample] = LittleLong(((int*)loadmodel->lightdata)[sample]);
			return;
		}
		in = source->rgb;
		if (in)
		{
			loadmodel->lightdata = (byte*)Hunk_AllocName(source->rgbsize, litfilename);
			loadmodel->lightdatasamples = source->rgbsize / 3;
			memcpy(loadmodel->lightdata, in, source->rgbsize);
			Con_DPrintf("bspx ldr lighting loaded\n");
			return;
		}
	}
	else {
		Con_DPrintf2("gl_loadlitfiles 0: ignoring BSPX colored lighting lumps\n");
	}

	if (rawsize)
	{
		loadmodel->lightdata = (byte *) Hunk_AllocNameNoFill ( rawsize*3, litfilename);
		loadmodel->lightdatasamples = rawsize;
		in = source->raw;
		out = loadmodel->lightdata;
		for (unsigned int i = 0;i < rawsize;i++)
		{
			d = *in++;
			*out++ = d;
			*out++ = d;
			*out++ = d;
		}
		return;
	}
}


/*
=================
Mod_LoadVisibility
=================
*/
static void Mod_LoadVisibility (lump_t *l)
{
	loadmodel->viswarn = false;
	if (!l->filelen)
	{
		loadmodel->visdata = NULL;
		loadmodel->visdata_size = 0;
		return;
	}
	loadmodel->visdata_size = l->filelen;
	loadmodel->visdata = (byte *) Hunk_AllocNameNoFill (loadmodel->visdata_size, loadname);
	memcpy (loadmodel->visdata, mod_base + l->fileofs, l->filelen);
}


/*
=================
Mod_FindExternalEntFile

Picks the external .ent file that replaces a map's embedded entity lump, if
any. Shared so that every caller agrees on which file wins -- the client-side
sky prefetch scan (Sky_PeekSkyKeyFromBSP) used to disagree with this and then
downloaded and warned about the sky the .ent had overridden.
entcrc is the CRC of the embedded lump, used by the "@crc" variants.
=================
*/
qboolean Mod_FindExternalEntFile (const char *bspname, unsigned int entcrc, char *out, size_t outsize, unsigned int *path_id)
{
	char	basemapname[MAX_QPATH];
	char	entfilename[MAX_QPATH];
	const char	*dir;
	int		i;

	if (! external_ents.value)
		return false;

	q_strlcpy(basemapname, bspname, sizeof(basemapname));
	COM_StripExtension(basemapname, basemapname, sizeof(basemapname));
	dir = external_ents_dir.string ? external_ents_dir.string : "";

	for (i = 0; i < 4; i++)
	{
		switch (i)
		{
		case 0:
			if (!*dir)
				continue;
			q_snprintf(entfilename, sizeof(entfilename), "maps/%s/%s@%04x.ent", dir, COM_SkipPath(basemapname), entcrc);
			break;
		case 1:
			q_snprintf(entfilename, sizeof(entfilename), "%s@%04x.ent", basemapname, entcrc);
			break;
		case 2:
			if (!*dir)
				continue;
			q_snprintf(entfilename, sizeof(entfilename), "maps/%s/%s.ent", dir, COM_SkipPath(basemapname));
			break;
		default:
			q_snprintf(entfilename, sizeof(entfilename), "%s.ent", basemapname);
			break;
		}

		Con_DPrintf2("trying to load %s\n", entfilename);
		if (COM_FileExists(entfilename, path_id))
		{
			q_strlcpy(out, entfilename, outsize);
			return true;
		}
	}

	return false;
}

/*
=================
Mod_FileSource
=================
*/
static char *Mod_FileSource (const char *name, char **display)
{
	char out[MAX_OSPATH];
	char relative[MAX_OSPATH];
	qofs_t saved_filesize = com_filesize;
	int saved_from_pak = file_from_pak;
	const searchpath_t *source = COM_FileSearchPath (name);

	out[0] = '\0';
	*display = NULL;
	if (source)
	{
		if (source->pack)
		{
			q_strlcpy (out, source->pack->filename, sizeof(out));
			q_strlcpy (relative, source->purename, sizeof(relative));
		}
		else
		{
			q_snprintf (out, sizeof(out), "%s/%s", source->filename, name);
			q_snprintf (relative, sizeof(relative), "%s/%s", source->purename, name);
		}
		*display = Hunk_Strdup (relative, loadname);
	}
	com_filesize = saved_filesize;
	file_from_pak = saved_from_pak;
	return out[0] ? Hunk_Strdup (out, loadname) : NULL;
}

static void Mod_LoadEntities (lump_t *l)
{
	char	entfilename[MAX_QPATH];
	char		*ents = NULL;
	int		mark;
	unsigned int	path_id;
	unsigned int	crc = 0;

	loadmodel->entities_file = NULL;
	loadmodel->entities_source = NULL;
	loadmodel->entities_source_display = NULL;

	if (! external_ents.value)
		goto _load_embedded;

	mark = Hunk_LowMark();
	if (l->filelen > 0) {
		crc = CRC_Block(mod_base + l->fileofs, l->filelen - 1);
	}

	if (Mod_FindExternalEntFile (loadmodel->name, crc, entfilename, sizeof(entfilename), NULL))
		ents = (char *) COM_LoadHunkFile (entfilename, &path_id);

	if (ents)
	{
		// use ent file only from the same gamedir as the map
		// itself or from a searchpath with higher priority.
		if (path_id < loadmodel->path_id)
		{
			Hunk_FreeToLowMark(mark);
			Con_DPrintf("ignored %s from a gamedir with lower priority\n", entfilename);
		}
		else
		{
			loadmodel->entities = ents;
			loadmodel->entities_file = Hunk_Strdup (entfilename, loadname);
			loadmodel->entities_source = Mod_FileSource (entfilename, &loadmodel->entities_source_display);
			Con_DPrintf("Loaded external entity file %s\n", entfilename);
			return;
		}
	}

_load_embedded:
	if (!l->filelen)
	{
		loadmodel->entities = NULL;
		return;
	}
	// Note: some BSPs don't contain a NUL terminator, e.g.
	// https://www.quakeone.com/qrack/maps/Mcmdm04.bsp
	// https://www.quakeone.com/qrack/maps/Jvoxdm3.bsp
	loadmodel->entities = (char *) Hunk_AllocNameNoFill (l->filelen + 1, loadname);
	memcpy (loadmodel->entities, mod_base + l->fileofs, l->filelen);
	loadmodel->entities[l->filelen] = '\0';
}


/*
=================
Mod_ParseWorldspawnKey
=================
(Blame Spike)
This just quickly scans the worldspawn entity for a single key. Returning both _prefixed and non prefixed keys.
(wantkey argument should not have a _prefix.)
*/
const char *Mod_ParseWorldspawnKey(qmodel_t *mod, const char *wantkey, char *buffer, size_t sizeofbuffer)
{
	char foundkey[128];
	const char *data = COM_Parse(mod->entities);

	if (data && com_token[0] == '{')
	{
		while (1)
		{
			data = COM_Parse(data);
			if (!data)
				break; // error
			if (com_token[0] == '}')
				break; // end of worldspawn
			if (com_token[0] == '_')
				q_strlcpy(foundkey, com_token + 1, sizeof(foundkey));
			else
				q_strlcpy(foundkey, com_token, sizeof(foundkey));
			data = COM_ParseEx(data, CPE_ALLOWTRUNC);
			if (!data)
				break; // error
			if (!strcmp(wantkey, foundkey))
			{
				q_strlcpy(buffer, com_token, sizeofbuffer);
				return buffer;
			}
		}
	}
	return NULL;
}


/*
=================
Mod_LoadVertexes
=================
*/
static void Mod_LoadVertexes (lump_t *l)
{
	dvertex_t	*in;
	mvertex_t	*out;
	int			i, count;

	in = (dvertex_t *)(mod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
	count = l->filelen / sizeof(*in);
	out = (mvertex_t *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

	loadmodel->vertexes = out;
	loadmodel->numvertexes = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		out->position[0] = LittleFloat (in->point[0]);
		out->position[1] = LittleFloat (in->point[1]);
		out->position[2] = LittleFloat (in->point[2]);
	}
}

/*
=================
Mod_LoadEdges
=================
*/
static void Mod_LoadEdges (lump_t *l, int bsp2)
{
	medge_t *out;
	int 	i, count;

	if (bsp2)
	{
		dledge_t *in = (dledge_t *)(mod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);

		count = l->filelen / sizeof(*in);
		out = (medge_t *) Hunk_AllocNameNoFill ( (count + 1) * sizeof(*out), loadname);

		loadmodel->edges = out;
		loadmodel->numedges = count;

		for (i=0 ; i<count ; i++, in++, out++)
		{
			out->v[0] = LittleLong(in->v[0]);
			out->v[1] = LittleLong(in->v[1]);
		}
		out->v[0] = out->v[1] = 0;
	}
	else
	{
		dsedge_t *in = (dsedge_t *)(mod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);

		count = l->filelen / sizeof(*in);
		out = (medge_t *) Hunk_AllocNameNoFill ( (count + 1) * sizeof(*out), loadname);

		loadmodel->edges = out;
		loadmodel->numedges = count;

		for (i=0 ; i<count ; i++, in++, out++)
		{
			out->v[0] = (unsigned short)LittleShort(in->v[0]);
			out->v[1] = (unsigned short)LittleShort(in->v[1]);
		}
		out->v[0] = out->v[1] = 0;
	}
}

/*
=================
Mod_LoadTexinfo
=================
*/
static void Mod_LoadTexinfo (lump_t *l)
{
	texinfo_t *in;
	mtexinfo_t *out;
	int	i, j, count, miptex;
	int missing = 0; //johnfitz

	in = (texinfo_t *)(mod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
	count = l->filelen / sizeof(*in);
	out = (mtexinfo_t *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

	loadmodel->texinfo = out;
	loadmodel->numtexinfo = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<4 ; j++)
		{
			out->vecs[0][j] = LittleFloat (in->vecs[0][j]);
			out->vecs[1][j] = LittleFloat (in->vecs[1][j]);
		}

		miptex = LittleLong (in->miptex);
		out->flags = LittleLong (in->flags);

		//johnfitz -- rewrote this section
		if (miptex >= loadmodel->numtextures-1 || !loadmodel->textures[miptex])
		{
			if (out->flags & TEX_SPECIAL)
				miptex = loadmodel->numtextures-1;
			else
				miptex = loadmodel->numtextures-2;
			out->flags |= TEX_MISSING;
			missing++;
		}
		out->texture = loadmodel->textures[miptex];
		out->materialidx = miptex;
		//johnfitz
	}

	//johnfitz: report missing textures
	if (missing && loadmodel->numtextures > 1)
		Con_Printf ("Mod_LoadTexinfo: %d texture(s) missing from BSP file\n", missing);
	//johnfitz
}

static void Mod_LightmapMaxDims (int *max_w, int *max_h)
{
	*max_w = (gl_hardware_maxsize > 0) ? q_min(gl_hardware_maxsize, LMBLOCK_DEFAULT_WIDTH) : LMBLOCK_DEFAULT_WIDTH;
	*max_h = (gl_hardware_maxsize > 0) ? q_min(gl_hardware_maxsize, LMBLOCK_DEFAULT_HEIGHT) : LMBLOCK_DEFAULT_HEIGHT;
}

static int Mod_ClampLMShift (int shift, int fallback)
{
	if (shift < 0 || shift > 16)
		return fallback;
	return shift;
}

static size_t Mod_BSPXStylesPerFace (int lumpsize, size_t elemsize, int numfaces)
{
	size_t rowbytes, perface;
	if (lumpsize <= 0 || numfaces <= 0 || !elemsize)
		return 0;
	if ((size_t)numfaces > SIZE_MAX / elemsize)
		return 0;
	rowbytes = elemsize * (size_t)numfaces;
	perface = (size_t)lumpsize / rowbytes;
	if (perface == 0 || perface * rowbytes != (size_t)lumpsize)
		return 0;
	return perface;
}

static unsigned short Mod_DecodeLMStyle16 (unsigned short raw)
{
	unsigned short style = (unsigned short)LittleShort((short)raw);
	return (style < MAX_LIGHTSTYLES) ? style : INVALID_LIGHTSTYLE;
}

static void Mod_ApplyDecoupledLM (msurface_t *out, const struct decoupled_lm_info_s *in, const char *modelname, int *out_lofs)
{
	unsigned short lmw = (unsigned short)LittleShort((short)in->lmsize[0]);
	unsigned short lmh = (unsigned short)LittleShort((short)in->lmsize[1]);
	int lofs = LittleLong((int)in->lmoffset);
	int max_lm_width, max_lm_height;
	int ext0, ext1, i, j;
	float len0, len1, inv0, inv1;

	for (i = 0; i < 2; i++)
	{
		for (j = 0; j < 4; j++)
		{
			out->lmvecs[i][j] = LittleFloat(in->lmvecs[i][j]);
			if (!isfinite(out->lmvecs[i][j]))
			{
				Con_Warning("%s: Non-finite decoupled lightmap transform.\n", modelname);
				memset(out->lmvecs, 0, sizeof(out->lmvecs));
				out->lmvecscale[0] = out->lmvecscale[1] = 0.0f;
				out->extents[0] = out->extents[1] = 0;
				*out_lofs = -1;
				return;
			}
		}
	}

	len0 = VectorLength(out->lmvecs[0]);
	len1 = VectorLength(out->lmvecs[1]);
	inv0 = (len0 > 0.0f && isfinite(len0)) ? (1.0f / len0) : 0.0f;
	inv1 = (len1 > 0.0f && isfinite(len1)) ? (1.0f / len1) : 0.0f;
	out->lmvecscale[0] = isfinite(inv0) ? inv0 : 0.0f;	//luxels->qu
	out->lmvecscale[1] = isfinite(inv1) ? inv1 : 0.0f;

	// ericw-tools writes 0x0 lmsize (with lmoffset -1) for unlit/sky/special faces.
	if (lmw == 0 || lmh == 0)
	{
		memset(out->lmvecs, 0, sizeof(out->lmvecs));
		out->lmvecscale[0] = out->lmvecscale[1] = 0.0f;
		out->extents[0] = 0;
		out->extents[1] = 0;
		*out_lofs = -1;
		return;
	}

	ext0 = (int)lmw - 1;
	ext1 = (int)lmh - 1;

	// Validate before narrowing to short (msurface_t::extents) so values > 32767 cannot wrap negative.
	Mod_LightmapMaxDims(&max_lm_width, &max_lm_height);
	if (ext0 >= max_lm_width || ext1 >= max_lm_height || ext0 > SHRT_MAX || ext1 > SHRT_MAX)
	{
		Con_Warning("%s: Bad surface extents (%i*%i, max %i*%u).\n", modelname, ext0, ext1, max_lm_width, (unsigned int)max_lm_height);
		out->extents[0] = out->extents[1] = 1;
		lofs = -1;
	}
	else
	{
		out->extents[0] = (short)ext0;
		out->extents[1] = (short)ext1;
	}
	*out_lofs = lofs;
}

static byte *Mod_SurfaceLightSamples (byte *lightdata, size_t lightdatasamples, int lofs, int facestyles, int ext0, int ext1, qboolean hdr)
{
	size_t w, h, pixels, samples_needed;

	if (lofs < 0 || !lightdata || facestyles < 0 || ext0 < 0 || ext1 < 0)
		return NULL;
	if ((size_t)lofs > lightdatasamples)
		return NULL;
	w = (size_t)ext0 + 1u;
	h = (size_t)ext1 + 1u;
	if (w > SIZE_MAX / h)
		return NULL;
	pixels = w * h;
	if (facestyles && pixels > SIZE_MAX / (size_t)facestyles)
		return NULL;
	samples_needed = (size_t)facestyles * pixels;
	if (samples_needed > lightdatasamples - (size_t)lofs)
		return NULL;
	return lightdata + ((size_t)lofs * (hdr ? 4u : 3u));
}

/*
================
CalcSurfaceExtents

Fills in s->texturemins[] and s->extents[]
================
*/
static void CalcSurfaceExtents (msurface_t *s, int lmshift)
{
	float	mins[2], maxs[2], val;
	int		i,j, e;
	mvertex_t	*v;
	mtexinfo_t	*tex;
	int		bmins[2], bmaxs[2];
	int lmscale;
	int max_lm_width, max_lm_height;

	mins[0] = mins[1] = FLT_MAX;
	maxs[0] = maxs[1] = -FLT_MAX;

	tex = s->texinfo;

	for (i=0 ; i<s->numedges ; i++)
	{
		e = loadmodel->surfedges[s->firstedge+i];
		if (e >= 0)
			v = &loadmodel->vertexes[loadmodel->edges[e].v[0]];
		else
			v = &loadmodel->vertexes[loadmodel->edges[-e].v[1]];

		for (j=0 ; j<2 ; j++)
		{
			/* The following calculation is sensitive to floating-point
			 * precision.  It needs to produce the same result that the
			 * light compiler does, because R_BuildLightMap uses surf->
			 * extents to know the width/height of a surface's lightmap,
			 * and incorrect rounding here manifests itself as patches
			 * of "corrupted" looking lightmaps.
			 * Most light compilers are win32 executables, so they use
			 * x87 floating point.  This means the multiplies and adds
			 * are done at 80-bit precision, and the result is rounded
			 * down to 32-bits and stored in val.
			 * Adding the casts to double seems to be good enough to fix
			 * lighting glitches when Quakespasm is compiled as x86_64
			 * and using SSE2 floating-point.  A potential trouble spot
			 * is the hallway at the beginning of mfxsp17.  -- ericw
			 */
			val =	((double)v->position[0] * (double)tex->vecs[j][0]) +
				((double)v->position[1] * (double)tex->vecs[j][1]) +
				((double)v->position[2] * (double)tex->vecs[j][2]) +
				(double)tex->vecs[j][3];

			if (val < mins[j])
				mins[j] = val;
			if (val > maxs[j])
				maxs[j] = val;
		}
	}

	lmshift = Mod_ClampLMShift(lmshift, 4);
	lmscale = 1 << lmshift;

	Mod_LightmapMaxDims(&max_lm_width, &max_lm_height);

	for (i=0 ; i<2 ; i++)
	{
		double fmin, fmax;
		float len;
		if (s->numedges <= 0 || !isfinite(mins[i]) || !isfinite(maxs[i]) || mins[i] > maxs[i])
		{
			bmins[i] = 0;
			bmaxs[i] = 1;
		}
		else
		{
			fmin = floor((double)mins[i] / (double)lmscale);
			fmax = ceil((double)maxs[i] / (double)lmscale);
			if (!isfinite(fmin) || !isfinite(fmax) ||
				fmin < (double)INT_MIN || fmin > (double)INT_MAX ||
				fmax < (double)INT_MIN || fmax > (double)INT_MAX)
			{
				bmins[i] = 0;
				bmaxs[i] = 1;
			}
			else
			{
				bmins[i] = (int)fmin;
				bmaxs[i] = (int)fmax;
			}
		}

		s->lmvecs[i][0] = s->texinfo->vecs[i][0] / lmscale;
		s->lmvecs[i][1] = s->texinfo->vecs[i][1] / lmscale;
		s->lmvecs[i][2] = s->texinfo->vecs[i][2] / lmscale;
		s->lmvecs[i][3] = s->texinfo->vecs[i][3] / lmscale - bmins[i];
		if (!isfinite(s->lmvecs[i][0]) || !isfinite(s->lmvecs[i][1]) ||
			!isfinite(s->lmvecs[i][2]) || !isfinite(s->lmvecs[i][3]))
		{
			s->lmvecs[i][0] = s->lmvecs[i][1] = s->lmvecs[i][2] = s->lmvecs[i][3] = 0.0f;
			s->lmvecscale[i] = 0.0f;
			s->extents[i] = 0;
			continue;
		}
		if (mod_lightscale_broken.value)
			s->lmvecscale[i] = 16;	//luxels->qu... except buggy so dlights have the wrong spread on large surfaces (blame shib7)
		else
		{
			float inv;
			len = VectorLength(s->lmvecs[i]);
			inv = (len > 0.0f && isfinite(len)) ? (1.0f / len) : 0.0f;
			s->lmvecscale[i] = isfinite(inv) ? inv : 0.0f;	//luxels->qu
		}
		{
			int64_t ext = (int64_t)bmaxs[i] - (int64_t)bmins[i];
			int max_dim = i ? max_lm_height : max_lm_width;
			if (!(tex->flags & TEX_SPECIAL))
			{
				if (ext < 0 || ext >= max_dim || ext > SHRT_MAX)
					ext = 1;
			}
			else if (ext < 0)
				ext = 1;
			else if (ext > SHRT_MAX)
				ext = SHRT_MAX;
			s->extents[i] = (short)ext;
		}
	}
}

#define MIN_FLOOR_NORMAL	0.7f	// matches MIN_STEP_NORMAL in pmove.c:37

static void Mod_ResetMapSurfaceAreas (qmodel_t *mod)
{
	if (!mod)
		return;

	mod->total_surface_area = 0.0f;
	mod->floor_surface_area = 0.0f;
	mod->wall_surface_area = 0.0f;
	mod->ceiling_surface_area = 0.0f;
	mod->counted_faces = 0;
}

static qboolean Mod_IsToolTexture (const char *name)
{
	static const char *toolnames[] = {
		"trigger", "clip", "skip", "hint", "null", "nodraw", "playerclip", "monsterclip"
	};
	size_t i;

	if (!name || !*name)
		return false;

	for (i = 0; i < Q_COUNTOF(toolnames); ++i)
	{
		const size_t len = strlen(toolnames[i]);

		if (!q_strncasecmp(name, toolnames[i], len))
			return true;
	}

	return false;
}

// Map area counting rules, shared by the live-model and the .bsp-file paths:
// world faces only, no sky, no liquids, no tool textures. Liquid surfaces are
// double-sided, so counting them would add a pool's top as floor on top of the
// pool bottom beneath it, and its underside as ceiling. Bump
// MAP_SURFACE_AREA_RULES in gl_model.h whenever these change so cached mapsize
// results are recomputed.
static qboolean Mod_SurfaceAreaCountsTexture (const char *name)
{
	if (!name)
		return false;
	if (!q_strncasecmp(name, "sky", 3))
		return false;
	if (name[0] == '*')
		return false;
	return !Mod_IsToolTexture(name);
}

/*
=================
Mod_CalcSurfaceBoundsAndArea -- johnfitz -- calculate bounding box for per-surface frustum culling
=================
*/
static float Mod_CalcSurfaceBoundsAndArea (msurface_t *s, qboolean calcarea)
{
	double		sum[3] = {0.0, 0.0, 0.0};
	double		v0[3] = {0.0, 0.0, 0.0};
	int			i, e;
	mvertex_t	*v, *prev = NULL;

	s->mins[0] = s->mins[1] = s->mins[2] = FLT_MAX;
	s->maxs[0] = s->maxs[1] = s->maxs[2] = -FLT_MAX;

	for (i=0 ; i<s->numedges ; i++)
	{
		e = loadmodel->surfedges[s->firstedge+i];
		if (e >= 0)
			v = &loadmodel->vertexes[loadmodel->edges[e].v[0]];
		else
			v = &loadmodel->vertexes[loadmodel->edges[-e].v[1]];

		if (s->mins[0] > v->position[0])
			s->mins[0] = v->position[0];
		if (s->mins[1] > v->position[1])
			s->mins[1] = v->position[1];
		if (s->mins[2] > v->position[2])
			s->mins[2] = v->position[2];

		if (s->maxs[0] < v->position[0])
			s->maxs[0] = v->position[0];
		if (s->maxs[1] < v->position[1])
			s->maxs[1] = v->position[1];
		if (s->maxs[2] < v->position[2])
			s->maxs[2] = v->position[2];

		if (calcarea)
		{
			if (i == 0)
			{
				v0[0] = v->position[0];
				v0[1] = v->position[1];
				v0[2] = v->position[2];
			}
			else if (i == 1)
				prev = v;
			else
			{
				double a[3], b[3];

				a[0] = (double)prev->position[0] - v0[0];
				a[1] = (double)prev->position[1] - v0[1];
				a[2] = (double)prev->position[2] - v0[2];
				b[0] = (double)v->position[0] - v0[0];
				b[1] = (double)v->position[1] - v0[1];
				b[2] = (double)v->position[2] - v0[2];

				sum[0] += a[1] * b[2] - a[2] * b[1];
				sum[1] += a[2] * b[0] - a[0] * b[2];
				sum[2] += a[0] * b[1] - a[1] * b[0];
				prev = v;
			}
		}
	}

	if (!calcarea || s->numedges < 3)
		return 0.0f;

	return (float)(0.5 * sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]));
}

static void Mod_AddMapSurfaceArea (msurface_t *surf, float area, double *total_area, double *floor_area, double *wall_area, double *ceiling_area, int *counted_faces)
{
	float nz;

	if (area <= 0.0f)
		return;
	if (!surf->plane)
		return;

	nz = surf->plane->normal[2];
	if (surf->flags & SURF_PLANEBACK)
		nz = -nz;

	*total_area += area;
	(*counted_faces)++;

	if (nz > MIN_FLOOR_NORMAL)
		*floor_area += area;
	else if (nz < -MIN_FLOOR_NORMAL)
		*ceiling_area += area;
	else
		*wall_area += area;
}

/*
=================
Mod_LoadFaces
=================
*/
static void Mod_LoadFaces (lump_t *l, qboolean bsp2)
{
	dsface_t	*ins;
	dlface_t	*inl;
	msurface_t 	*out;
	int			i, count, surfnum, lofs, shift;
	int			planenum, side, texinfon;
	int			world_first = 0, world_count = 0, world_end = 0;
	double		total_area = 0.0, floor_area = 0.0, wall_area = 0.0, ceiling_area = 0.0;
	int			counted_faces = 0;
	qboolean	is_world_surface;
	qboolean	calc_surface_area;
	float		surface_area;

	unsigned char *lmshift = NULL, defaultshift = 4;
	unsigned int *lmoffset = NULL;
	unsigned char *lmstyle8 = NULL;
	unsigned short *lmstyle16 = NULL;
	size_t stylesperface = 4;
	int lumpsize;
	char scalebuf[16];
	int facestyles;
	struct decoupled_lm_info_s *decoupledlm = NULL;

	if (bsp2)
	{
		ins = NULL;
		inl = (dlface_t *)(mod_base + l->fileofs);
		if (l->filelen % sizeof(*inl))
			Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
		count = l->filelen / sizeof(*inl);
	}
	else
	{
		ins = (dsface_t *)(mod_base + l->fileofs);
		inl = NULL;
		if (l->filelen % sizeof(*ins))
			Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
		count = l->filelen / sizeof(*ins);
	}
	out = (msurface_t *)Hunk_AllocName ( count*sizeof(*out), loadname);

	//johnfitz -- warn mappers about exceeding old limits
	if (count > 32767 && !bsp2)
		Con_DWarning ("%i faces exceeds standard limit of 32767.\n", count);
	//johnfitz

	loadmodel->lightmap_modern = false;

	if (!mod_ignorelmscale.value && count > 0)
	{
		decoupledlm = Q1BSPX_FindLump("DECOUPLED_LM", &lumpsize); //RGB packed data
		if (decoupledlm && lumpsize > 0 && (size_t)count <= SIZE_MAX / sizeof(*decoupledlm) &&
			(size_t)lumpsize == (size_t)count * sizeof(*decoupledlm))
		{	//basically stomps over the lmshift+lmoffset stuff above. lmstyle/lmstyle16+lit/hdr+lux info is still needed
			lmshift = NULL;
			lmoffset = NULL;
		}
		else
		{
			decoupledlm = NULL;

			lmshift = Q1BSPX_FindLump("LMSHIFT", &lumpsize);
			if (lumpsize <= 0 || (size_t)lumpsize != sizeof(*lmshift) * (size_t)count)
				lmshift = NULL;
			lmoffset = Q1BSPX_FindLump("LMOFFSET", &lumpsize);
			if (lumpsize <= 0 || (size_t)count > SIZE_MAX / sizeof(*lmoffset) ||
				(size_t)lumpsize != sizeof(*lmoffset) * (size_t)count)
				lmoffset = NULL;

			if (Mod_ParseWorldspawnKey(loadmodel, "lightmap_scale", scalebuf, sizeof(scalebuf)))
			{
				char *e;
				long val = strtol(scalebuf, &e, 10);
				if (val < 0 || *e)
					Con_Warning("Incorrect value for lightmap_scale field - %s - should be texels-per-luxel (and power-of-two), use 16 (or omit) to match vanilla quake.\n", scalebuf);
				else if (val == 0)
					;	//silently use default when its explicitly set to 0 or empty. a bogus value but oh well.
				else
				{
					for (defaultshift = 0; val > 1 && defaultshift < 16; defaultshift++)
						val >>= 1;
				}
			}
		}
		lmstyle16 = Q1BSPX_FindLump("LMSTYLE16", &lumpsize);
		stylesperface = Mod_BSPXStylesPerFace(lumpsize, sizeof(*lmstyle16), count);
		if (!lmstyle16 || !stylesperface)
			lmstyle16 = NULL;
		else if (stylesperface > MAXLIGHTMAPS)
			Con_Warning("%s: LMSTYLE16 lump provides %u styles, only the first %i will be used.\n", loadmodel->name, (unsigned int)stylesperface, MAXLIGHTMAPS);
		if (!lmstyle16)
		{
			lmstyle8 = Q1BSPX_FindLump("LMSTYLE", &lumpsize);
			stylesperface = Mod_BSPXStylesPerFace(lumpsize, sizeof(*lmstyle8), count);
			if (!lmstyle8 || !stylesperface)
				lmstyle8 = NULL;
			else if (stylesperface > MAXLIGHTMAPS)
				Con_Warning("%s: LMSTYLE lump provides %u styles, only the first %i will be used.\n", loadmodel->name, (unsigned int)stylesperface, MAXLIGHTMAPS);
		}
	}

	{
		void *lglump = Q1BSPX_FindLump("LIGHTGRID_OCTREE", &lumpsize);
		BSPX_LightGridLoad(loadmodel, lglump, lumpsize);
	}

	loadmodel->surfaces = out;
	loadmodel->numsurfaces = count;
	Mod_ResetMapSurfaceAreas(loadmodel);

	if (loadmodel->submodels && loadmodel->numsubmodels > 0)
	{
		world_first = loadmodel->submodels[0].firstface;
		world_count = loadmodel->submodels[0].numfaces;
		if (world_count <= 0 || world_first < 0 || world_first > count || world_count > count - world_first)
		{
			world_first = 0;
			world_count = 0;
		}
		world_end = world_first + world_count;
	}

	for (surfnum=0 ; surfnum<count ; surfnum++, out++)
	{
		if (bsp2)
		{	//32bit datatypes
			out->firstedge = LittleLong(inl->firstedge);
			out->numedges = LittleLong(inl->numedges);
			planenum = LittleLong(inl->planenum);
			side = LittleLong(inl->side);
			texinfon = LittleLong (inl->texinfo);
			for (i=0 ; i<4 ; i++)
				out->styles[i] = ((inl->styles[i]==INVALID_LIGHTSTYLE_OLD)?INVALID_LIGHTSTYLE:inl->styles[i]);
			lofs = LittleLong(inl->lightofs);
			inl++;
		}
		else
		{	//16bit datatypes
			out->firstedge = LittleLong(ins->firstedge);
			out->numedges = LittleShort(ins->numedges);
			planenum = LittleShort(ins->planenum);
			side = LittleShort(ins->side);
			texinfon = LittleShort (ins->texinfo);
			for (i=0 ; i<4 ; i++)
				out->styles[i] = ((ins->styles[i]==INVALID_LIGHTSTYLE_OLD)?INVALID_LIGHTSTYLE:ins->styles[i]);
			lofs = LittleLong(ins->lightofs);
			ins++;
		}
		shift = defaultshift;
		//bspx overrides (for lmscale)
		if (lmshift)
			shift = Mod_ClampLMShift(lmshift[surfnum], defaultshift);
		if (lmoffset)
			lofs = LittleLong(lmoffset[surfnum]);
		if (lmstyle16)
		{
			int used = (stylesperface < MAXLIGHTMAPS) ? (int)stylesperface : MAXLIGHTMAPS;
			for (i=0 ; i<used ; i++)
				out->styles[i] = Mod_DecodeLMStyle16(lmstyle16[(size_t)surfnum * stylesperface + (size_t)i]);
		}
		else if (lmstyle8)
		{
			int used = (stylesperface < MAXLIGHTMAPS) ? (int)stylesperface : MAXLIGHTMAPS;
			for (i=0 ; i<used ; i++)
			{
				out->styles[i] = lmstyle8[(size_t)surfnum * stylesperface + (size_t)i];
				if (out->styles[i] == INVALID_LIGHTSTYLE_OLD)
					out->styles[i] = INVALID_LIGHTSTYLE;
			}
		}
		for ( ; i<MAXLIGHTMAPS ; i++)
			out->styles[i] = INVALID_LIGHTSTYLE;

		out->flags = 0;

		if (side)
			out->flags |= SURF_PLANEBACK;

		out->plane = loadmodel->planes + planenum;
		out->texinfo = loadmodel->texinfo + texinfon;

		if (decoupledlm)
		{
			Mod_ApplyDecoupledLM(out, decoupledlm, loadmodel->name, &lofs);
			decoupledlm++;
			loadmodel->lightmap_modern = true;
		}
		else
		{
			CalcSurfaceExtents (out, shift);
			if (shift < 4 && lofs != -1)
				loadmodel->lightmap_modern = true;
		}

		is_world_surface = world_count > 0 && surfnum >= world_first && surfnum < world_end;
		calc_surface_area = is_world_surface && out->plane && out->texinfo && out->texinfo->texture;
		if (calc_surface_area && !Mod_SurfaceAreaCountsTexture(out->texinfo->texture->name))
			calc_surface_area = false;
		surface_area = Mod_CalcSurfaceBoundsAndArea (out, calc_surface_area); //johnfitz -- for per-surface frustum culling

	// lighting info
		if (loadmodel->bspversion == BSPVERSION_QUAKE64 && lofs >= 0)
			lofs /= 2; // Q64 samples are 16bits instead 8 in normal Quake 

		for (facestyles = 0 ; facestyles<MAXLIGHTMAPS && out->styles[facestyles] != INVALID_LIGHTSTYLE ; facestyles++)
			;	//count the styles so we can bound-check properly.
		out->lightofs = lofs;
		out->samples = Mod_SurfaceLightSamples(loadmodel->lightdata, loadmodel->lightdatasamples, lofs,
			facestyles, out->extents[0], out->extents[1], (loadmodel->flags & MOD_HDRLIGHTING) != 0);

		//johnfitz -- this section rewritten
		if (!q_strncasecmp(out->texinfo->texture->name,"sky",3)) // sky surface //also note -- was Q_strncmp, changed to match qbsp
		{
			out->flags |= (SURF_DRAWSKY | SURF_DRAWTILED);
		}
		else if (out->texinfo->texture->name[0] == '*') // warp surface
		{
			out->flags |= SURF_DRAWTURB;
			if (out->texinfo->flags & TEX_SPECIAL)
				out->flags |= SURF_DRAWTILED;	//unlit water
			else
				loadmodel->haslitwater = true;
			out->lightmaptexturenum = -1;

			// Quake liquid surfaces use '*'; match the texture loader's case handling.
			if (!q_strncasecmp (out->texinfo->texture->name, "*lava", 5))
				out->flags |= SURF_DRAWLAVA;
			else if (!q_strncasecmp (out->texinfo->texture->name, "*slime", 6))
				out->flags |= SURF_DRAWSLIME;
			else if (out->texinfo->texture->teleporter)
				out->flags |= SURF_DRAWTELE;
			else out->flags |= SURF_DRAWWATER;
		}
		else if (out->texinfo->texture->name[0] == '{') // ericw -- fence textures
		{
			out->flags |= SURF_DRAWFENCE;
		}
		else if (out->texinfo->flags & TEX_MISSING) // texture is missing from bsp
		{
			if (out->samples) //lightmapped
			{
				out->flags |= SURF_NOTEXTURE;
			}
			else // not lightmapped
			{
				out->flags |= (SURF_NOTEXTURE | SURF_DRAWTILED);
			}
		}
		//johnfitz

		if (calc_surface_area)
			Mod_AddMapSurfaceArea (out, surface_area, &total_area, &floor_area, &wall_area, &ceiling_area, &counted_faces);
	}

	loadmodel->total_surface_area = (float)total_area;
	loadmodel->floor_surface_area = (float)floor_area;
	loadmodel->wall_surface_area = (float)wall_area;
	loadmodel->ceiling_surface_area = (float)ceiling_area;
	loadmodel->counted_faces = counted_faces;
}

/*
=================
Mod_TeleportTriggerBounds

Collects the bounds of the map's trigger_teleport brushes, returning how many
were found. The caller frees *out.
=================
*/
static int Mod_TeleportTriggerBounds (float (**out)[6])
{
	const char *data = loadmodel->entities;
	float (*bounds)[6];
	int count = 0, i;

	*out = NULL;
	if (!data || loadmodel->numsubmodels < 2)
		return 0;
	bounds = malloc (loadmodel->numsubmodels * sizeof(*bounds));	// each trigger has its own submodel
	if (!bounds)
		return 0;

	while (count < loadmodel->numsubmodels && (data = COM_Parse (data)) != NULL && com_token[0] == '{')
	{
		qboolean teleport = false;
		int submodel = 0;
		vec3_t origin = {0, 0, 0};

		while ((data = COM_Parse (data)) != NULL && com_token[0] != '}')
		{
			char key[32];

			q_strlcpy (key, com_token, sizeof(key));
			data = COM_ParseEx (data, CPE_ALLOWTRUNC);
			if (!data)
				break;
			if (!strcmp (key, "classname"))
				teleport = !strcmp (com_token, "trigger_teleport");
			else if (!strcmp (key, "model"))
				submodel = com_token[0] == '*' ? atoi (com_token + 1) : 0;
			else if (!strcmp (key, "origin"))
				sscanf (com_token, "%f %f %f", &origin[0], &origin[1], &origin[2]);
		}
		if (!data)
			break;
		if (!teleport || submodel <= 0 || submodel >= loadmodel->numsubmodels)
			continue;	// an external .ent can name submodels this bsp doesn't have
		for (i = 0; i < 3; i++)
		{
			bounds[count][i] = loadmodel->submodels[submodel].mins[i] + origin[i];
			bounds[count][3 + i] = loadmodel->submodels[submodel].maxs[i] + origin[i];
		}
		count++;
	}

	*out = bounds;
	return count;
}

/*
=================
Mod_DetectTeleporters

Maps can name their teleporter textures anything (q1q3hektik uses "*prtldg"),
which leaves the portals looking like water. Treat a warp texture as a
teleporter if every face using it touches a trigger_teleport. The renderer
works per texture, so one that is also used elsewhere stays water, as does one
with only horizontal faces: that's usually a pool with a trigger below it.
=================
*/
static void Mod_DetectTeleporters (void)
{
	const float slop = 16;	// the trigger is often inset from, or behind, the visible face
	float (*triggers)[6] = NULL;
	int numtriggers = -1;
	int i, j, k;

	for (i = 0; i < loadmodel->numtextures; i++)
	{
		texture_t *tx = loadmodel->textures[i];
		msurface_t *surf;
		qboolean upright = false;

		if (!tx || tx->name[0] != '*' || tx->teleporter ||
			!q_strncasecmp (tx->name, "*lava", 5) || !q_strncasecmp (tx->name, "*slime", 6))
			continue;
		if (numtriggers < 0)
			numtriggers = Mod_TeleportTriggerBounds (&triggers);
		if (!numtriggers)
			break;

		for (j = 0, surf = loadmodel->surfaces; j < loadmodel->numsurfaces; j++, surf++)
		{
			if (surf->texinfo->texture != tx)
				continue;
			for (k = 0; k < numtriggers; k++)
			{
				const float *t = triggers[k];
				if (surf->mins[0] <= t[3] + slop && surf->maxs[0] >= t[0] - slop &&
					surf->mins[1] <= t[4] + slop && surf->maxs[1] >= t[1] - slop &&
					surf->mins[2] <= t[5] + slop && surf->maxs[2] >= t[2] - slop)
					break;
			}
			if (k == numtriggers)
				break;
			if (fabs (surf->plane->normal[2]) < 0.7)
				upright = true;
		}
		if (j < loadmodel->numsurfaces || !upright)
			continue;

		Con_DPrintf ("%s: treating %s as a teleporter\n", loadmodel->name, tx->name);
		tx->teleporter = true;
		tx->liquid_type = TEXLIQUID_NONE;
		tx->liquid_color_valid = false;
		for (j = 0, surf = loadmodel->surfaces; j < loadmodel->numsurfaces; j++, surf++)
			if (surf->texinfo->texture == tx)
				surf->flags = (surf->flags & ~SURF_DRAWWATER) | SURF_DRAWTELE;

		if (!isDedicated)	// textures load before the faces, so this one has no normal map yet
		{
			R_TeleportLoadNormal (loadmodel, tx, tx->source_format, (const byte *)(tx + 1), tx->source_width, tx->source_height);
			if (tx->tele_normal)
				loadmodel->hasteletextures = true;
		}
	}
	free (triggers);
}

/*
=================
Mod_LoadNodes
=================
*/
static void Mod_LoadNodes_S (lump_t *l)
{
	int			i, j, count, p;
	dsnode_t	*in;
	mnode_t		*out;

	in = (dsnode_t *)(mod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
	count = l->filelen / sizeof(*in);
	out = (mnode_t *) Hunk_AllocName ( count*sizeof(*out), loadname);

	//johnfitz -- warn mappers about exceeding old limits
	if (count > 32767)
		Con_DWarning ("%i nodes exceeds standard limit of 32767.\n", count);
	//johnfitz

	loadmodel->nodes = out;
	loadmodel->numnodes = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<3 ; j++)
		{
			out->minmaxs[j] = LittleShort (in->mins[j]);
			out->minmaxs[3+j] = LittleShort (in->maxs[j]);
		}

		p = LittleLong(in->planenum);
		out->plane = loadmodel->planes + p;

		out->firstsurface = (unsigned short)LittleShort (in->firstface); //johnfitz -- explicit cast as unsigned short
		out->numsurfaces = (unsigned short)LittleShort (in->numfaces); //johnfitz -- explicit cast as unsigned short

		for (j=0 ; j<2 ; j++)
		{
			//johnfitz -- hack to handle nodes > 32k, adapted from darkplaces
			p = (unsigned short)LittleShort(in->children[j]);
			if (p < count)
				out->children[j] = loadmodel->nodes + p;
			else
			{
				p = 65535 - p; //note this uses 65535 intentionally, -1 is leaf 0
				if (p < loadmodel->numleafs)
					out->children[j] = (mnode_t *)(loadmodel->leafs + p);
				else
				{
					Con_Printf("Mod_LoadNodes: invalid leaf index %i (file has only %i leafs)\n", p, loadmodel->numleafs);
					out->children[j] = (mnode_t *)(loadmodel->leafs); //map it to the solid leaf
				}
			}
			//johnfitz
		}
	}
}

static void Mod_LoadNodes_L1 (lump_t *l)
{
	int			i, j, count, p;
	dl1node_t	*in;
	mnode_t		*out;

	in = (dl1node_t *)(mod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Sys_Error ("Mod_LoadNodes: funny lump size in %s",loadmodel->name);

	count = l->filelen / sizeof(*in);
	out = (mnode_t *)Hunk_AllocName ( count*sizeof(*out), loadname);

	loadmodel->nodes = out;
	loadmodel->numnodes = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<3 ; j++)
		{
			out->minmaxs[j] = LittleShort (in->mins[j]);
			out->minmaxs[3+j] = LittleShort (in->maxs[j]);
		}

		p = LittleLong(in->planenum);
		out->plane = loadmodel->planes + p;

		out->firstsurface = LittleLong (in->firstface); //johnfitz -- explicit cast as unsigned short
		out->numsurfaces = LittleLong (in->numfaces); //johnfitz -- explicit cast as unsigned short

		for (j=0 ; j<2 ; j++)
		{
			//johnfitz -- hack to handle nodes > 32k, adapted from darkplaces
			p = LittleLong(in->children[j]);
			if (p >= 0 && p < count)
				out->children[j] = loadmodel->nodes + p;
			else
			{
				p = 0xffffffff - p; //note this uses 65535 intentionally, -1 is leaf 0
				if (p >= 0 && p < loadmodel->numleafs)
					out->children[j] = (mnode_t *)(loadmodel->leafs + p);
				else
				{
					Con_Printf("Mod_LoadNodes: invalid leaf index %i (file has only %i leafs)\n", p, loadmodel->numleafs);
					out->children[j] = (mnode_t *)(loadmodel->leafs); //map it to the solid leaf
				}
			}
			//johnfitz
		}
	}
}

static void Mod_LoadNodes_L2 (lump_t *l)
{
	int			i, j, count, p;
	dl2node_t	*in;
	mnode_t		*out;

	in = (dl2node_t *)(mod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Sys_Error ("Mod_LoadNodes: funny lump size in %s",loadmodel->name);

	count = l->filelen / sizeof(*in);
	out = (mnode_t *)Hunk_AllocName ( count*sizeof(*out), loadname);

	loadmodel->nodes = out;
	loadmodel->numnodes = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<3 ; j++)
		{
			out->minmaxs[j] = LittleFloat (in->mins[j]);
			out->minmaxs[3+j] = LittleFloat (in->maxs[j]);
		}

		p = LittleLong(in->planenum);
		out->plane = loadmodel->planes + p;

		out->firstsurface = LittleLong (in->firstface); //johnfitz -- explicit cast as unsigned short
		out->numsurfaces = LittleLong (in->numfaces); //johnfitz -- explicit cast as unsigned short

		for (j=0 ; j<2 ; j++)
		{
			//johnfitz -- hack to handle nodes > 32k, adapted from darkplaces
			p = LittleLong(in->children[j]);
			if (p > 0 && p < count)
				out->children[j] = loadmodel->nodes + p;
			else
			{
				p = 0xffffffff - p; //note this uses 65535 intentionally, -1 is leaf 0
				if (p >= 0 && p < loadmodel->numleafs)
					out->children[j] = (mnode_t *)(loadmodel->leafs + p);
				else
				{
					Con_Printf("Mod_LoadNodes: invalid leaf index %i (file has only %i leafs)\n", p, loadmodel->numleafs);
					out->children[j] = (mnode_t *)(loadmodel->leafs); //map it to the solid leaf
				}
			}
			//johnfitz
		}
	}
}

static void Mod_LoadNodes (lump_t *l, int bsp2)
{
	if (bsp2 == 2)
		Mod_LoadNodes_L2(l);
	else if (bsp2)
		Mod_LoadNodes_L1(l);
	else
		Mod_LoadNodes_S(l);
}

static void Mod_ProcessLeafs_S (dsleaf_t *in, int filelen)
{
	mleaf_t		*out;
	int			i, j, count, p;

	if (filelen % sizeof(*in))
		Sys_Error ("Mod_ProcessLeafs: funny lump size in %s", loadmodel->name);
	count = filelen / sizeof(*in);
	out = (mleaf_t *) Hunk_AllocName ( count*sizeof(*out), loadname);

	//johnfitz
	if (count > 32767)
		Host_Error ("Mod_LoadLeafs: %i leafs exceeds limit of 32767.", count);
	//johnfitz

	loadmodel->leafs = out;
	loadmodel->numleafs = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<3 ; j++)
		{
			out->minmaxs[j] = LittleShort (in->mins[j]);
			out->minmaxs[3+j] = LittleShort (in->maxs[j]);
		}

		p = LittleLong(in->contents);
		out->contents = p;

		out->firstmarksurface = loadmodel->marksurfaces + (unsigned short)LittleShort(in->firstmarksurface); //johnfitz -- unsigned short
		out->nummarksurfaces = (unsigned short)LittleShort(in->nummarksurfaces); //johnfitz -- unsigned short

		p = LittleLong(in->visofs);
		out->compressed_vis = Mod_LeafVisData (p);
		out->efrags = NULL;

		for (j=0 ; j<4 ; j++)
			out->ambient_sound_level[j] = in->ambient_level[j];

		if (out->contents == CONTENTS_WATER || out->contents == CONTENTS_SLIME) // woods #caustics
		{
			for (j = 0; j < out->nummarksurfaces; j++)
				out->firstmarksurface[j]->flags |= SURF_UNDERWATER;
	}
}
}

static void Mod_ProcessLeafs_L1 (dl1leaf_t *in, int filelen)
{
	mleaf_t		*out;
	int			i, j, count, p;

	if (filelen % sizeof(*in))
		Sys_Error ("Mod_ProcessLeafs: funny lump size in %s", loadmodel->name);

	count = filelen / sizeof(*in);

	out = (mleaf_t *) Hunk_AllocName (count * sizeof(*out), loadname);

	loadmodel->leafs = out;
	loadmodel->numleafs = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<3 ; j++)
		{
			out->minmaxs[j] = LittleShort (in->mins[j]);
			out->minmaxs[3+j] = LittleShort (in->maxs[j]);
		}

		p = LittleLong(in->contents);
		out->contents = p;

		out->firstmarksurface = loadmodel->marksurfaces + LittleLong(in->firstmarksurface); //johnfitz -- unsigned short
		out->nummarksurfaces = LittleLong(in->nummarksurfaces); //johnfitz -- unsigned short

		p = LittleLong(in->visofs);
		out->compressed_vis = Mod_LeafVisData (p);
		out->efrags = NULL;

		for (j=0 ; j<4 ; j++)
			out->ambient_sound_level[j] = in->ambient_level[j];

		if (out->contents == CONTENTS_WATER || out->contents == CONTENTS_SLIME) // woods #caustics
		{
			for (j = 0; j < out->nummarksurfaces; j++)
				out->firstmarksurface[j]->flags |= SURF_UNDERWATER;
		}
	}
}

static void Mod_ProcessLeafs_L2 (dl2leaf_t *in, int filelen)
{
	mleaf_t		*out;
	int			i, j, count, p;

	if (filelen % sizeof(*in))
		Sys_Error ("Mod_ProcessLeafs: funny lump size in %s", loadmodel->name);

	count = filelen / sizeof(*in);

	out = (mleaf_t *) Hunk_AllocName (count * sizeof(*out), loadname);

	loadmodel->leafs = out;
	loadmodel->numleafs = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<3 ; j++)
		{
			out->minmaxs[j] = LittleFloat (in->mins[j]);
			out->minmaxs[3+j] = LittleFloat (in->maxs[j]);
		}

		p = LittleLong(in->contents);
		out->contents = p;

		out->firstmarksurface = loadmodel->marksurfaces + LittleLong(in->firstmarksurface); //johnfitz -- unsigned short
		out->nummarksurfaces = LittleLong(in->nummarksurfaces); //johnfitz -- unsigned short

		p = LittleLong(in->visofs);
		out->compressed_vis = Mod_LeafVisData (p);
		out->efrags = NULL;

		for (j=0 ; j<4 ; j++)
			out->ambient_sound_level[j] = in->ambient_level[j];

		if (out->contents == CONTENTS_WATER || out->contents == CONTENTS_SLIME) // woods #caustics
		{
			for (j = 0; j < out->nummarksurfaces; j++)
				out->firstmarksurface[j]->flags |= SURF_UNDERWATER;
		}
	}
}

/*
=================
Mod_LoadLeafs
=================
*/
static void Mod_LoadLeafs (lump_t *l, int bsp2)
{
	void *in = (void *)(mod_base + l->fileofs);

	if (bsp2 == 2)
		Mod_ProcessLeafs_L2 ((dl2leaf_t *)in, l->filelen);
	else if (bsp2)
		Mod_ProcessLeafs_L1 ((dl1leaf_t *)in, l->filelen);
	else
		Mod_ProcessLeafs_S  ((dsleaf_t *) in, l->filelen);
}

/*
==============================================================================

LIQUID LEAFS -- woods #autocshift

The bsp doesn't say which texture belongs to a body of liquid, so work it out
once at load: leafs touching a liquid surface take that surface's texture and
pass it on to the submerged leafs connected to them. Only the texture number is
kept; its color stays in texture_t, where texture reloads refresh it.

Ported from JoeQuake by Jozsef Szalontai, with the color taken from
Mod_DetectLiquidTexture instead of a separate average:
https://github.com/j0zzz/JoeQuake/commit/e25000666d712151d0753c131ae3cbb183119173

==============================================================================
*/

#define MAX_LIQUID_WINDING		72
#define MAX_LIQUID_DEPTH		256		// nested splits, so a hostile tree can't exhaust the stack
#define MAX_LIQUID_WORK			100000000	// planes tested, so it can't stall the load either
#define LIQUID_WINDING_EPSILON	0.1f
#define LIQUID_ON_EPSILON		0.001f	// points this close to a plane are on it, not split again beside it

typedef struct
{
	int		numpoints;
	vec3_t	points[MAX_LIQUID_WINDING];
} liquidwinding_t;

typedef struct
{
	mnode_t	*node;
	float	dist;		// from the plane to the middle of the leaf
	int		side;		// of the plane the leaf is on
} liquidside_t;

typedef struct
{
	mnode_t	**nodeparent;
	mnode_t	**leafparent;
	int		*unknown;	// per node: liquid leafs below it that have no texture yet
	float	*area;		// per leaf: the biggest liquid surface touching it
	int		*queue;		// leafs whose texture still has to be passed on
	int		numqueued;
	liquidside_t *sides;	// scratch: planes around the current leaf
	int		work;		// planes tested so far
} liquidspread_t;

texliquid_t Mod_ContentsLiquidType (int contents)
{
	switch (contents)
	{
	case CONTENTS_WATER:
	case CONTENTS_CURRENT_0:
	case CONTENTS_CURRENT_90:
	case CONTENTS_CURRENT_180:
	case CONTENTS_CURRENT_270:
	case CONTENTS_CURRENT_UP:
	case CONTENTS_CURRENT_DOWN:
		return TEXLIQUID_WATER;
	case CONTENTS_SLIME:
		return TEXLIQUID_SLIME;
	case CONTENTS_LAVA:
		return TEXLIQUID_LAVA;
	default:
		return TEXLIQUID_NONE;
	}
}

/* The liquid texture around a leaf of this model, or NULL if none was found. */
const texture_t *Mod_LeafLiquidTexture (const qmodel_t *model, const mleaf_t *leaf)
{
	if (!model || !model->textures || !leaf || leaf->liquidtexture <= 0 || leaf->liquidtexture > model->numtextures)
		return NULL;
	return model->textures[leaf->liquidtexture - 1];
}

/* Keeps the part of the winding on one side of the plane; false if none is left. */
static qboolean Mod_ClipLiquidWinding (const liquidwinding_t *in, const mplane_t *plane, int side, liquidwinding_t *out)
{
	int i, j;
	qboolean inside = false;

	out->numpoints = 0;
	for (i = 0; i < in->numpoints; i++)
	{
		const float *p1 = in->points[i];
		const float *p2 = in->points[(i + 1) % in->numpoints];
		float d1 = DotProduct (p1, plane->normal) - plane->dist;
		float d2 = DotProduct (p2, plane->normal) - plane->dist;

		if (side)
		{
			d1 = -d1;
			d2 = -d2;
		}
		if (d1 > LIQUID_WINDING_EPSILON)
			inside = true;
		if (out->numpoints > MAX_LIQUID_WINDING - 2)
			return false;
		if (d1 >= -LIQUID_ON_EPSILON)
		{
			VectorCopy (p1, out->points[out->numpoints]);
			out->numpoints++;
		}
		if ((d1 > LIQUID_ON_EPSILON && d2 < -LIQUID_ON_EPSILON) || (d1 < -LIQUID_ON_EPSILON && d2 > LIQUID_ON_EPSILON))
		{
			float frac = d1 / (d1 - d2);
			for (j = 0; j < 3; j++)
				out->points[out->numpoints][j] = p1[j] + frac * (p2[j] - p1[j]);
			out->numpoints++;
		}
	}

	return inside && out->numpoints >= 3;
}

static float Mod_LiquidWindingArea (const liquidwinding_t *w)
{
	vec3_t v1, v2, cross;
	float area = 0;
	int i;

	for (i = 2; i < w->numpoints; i++)
	{
		VectorSubtract (w->points[i - 1], w->points[0], v1);
		VectorSubtract (w->points[i], w->points[0], v2);
		CrossProduct (v1, v2, cross);
		area += 0.5f * VectorLength (cross);
	}
	return area;
}

/* Counts a liquid leaf in or out of every node above it. */
static void Mod_CountUnknownLiquid (liquidspread_t *spread, int leafnum, int add)
{
	mnode_t *node;

	for (node = spread->leafparent[leafnum]; node; node = spread->nodeparent[node - loadmodel->nodes])
	{
		if (++spread->work > MAX_LIQUID_WORK)
			return;
		spread->unknown[node - loadmodel->nodes] += add;
	}
}

/* Whether a liquid leaf without a texture may touch the given bounds. */
static qboolean Mod_UnknownLiquidNear (liquidspread_t *spread, const mnode_t *node, const float *minmaxs, int depth)
{
	int i;

	for (; depth <= MAX_LIQUID_DEPTH; depth++)
	{
		if (++spread->work > MAX_LIQUID_WORK)
			return false;
		if (node->contents < 0)
		{
			if (((const mleaf_t *)node)->liquidtexture || Mod_ContentsLiquidType (node->contents) == TEXLIQUID_NONE)
				return false;
		}
		else if (!spread->unknown[node - loadmodel->nodes])
			return false;
		for (i = 0; i < 3; i++)	// bounds are rounded
			if (node->minmaxs[i] > minmaxs[3 + i] + 2 || node->minmaxs[3 + i] < minmaxs[i] - 2)
				return false;
		if (node->contents < 0)
			return true;
		if (Mod_UnknownLiquidNear (spread, node->children[0], minmaxs, depth + 1))
			return true;
		node = node->children[1];
	}
	return true;
}

/*
=================
Mod_SpreadLiquidWinding

Gives the texture to every leaf the winding touches that holds the same kind of
liquid. A liquid surface has no normal: both of its sides count, and the biggest
surface wins. A leaf side looks along its normal and only fills unknown leafs.
=================
*/
static void Mod_SpreadLiquidWinding (liquidspread_t *spread, mnode_t *node, const liquidwinding_t *w,
	const float *normal, texliquid_t type, int texnum, int depth)
{
	liquidwinding_t clipped;
	mleaf_t *leaf;
	float area;
	int i, leafnum;

	if (depth > MAX_LIQUID_DEPTH)
		return;

	while (node->contents >= 0)
	{
		const mplane_t *plane = node->plane;
		float mindist = FLT_MAX, maxdist = -FLT_MAX;

		if (++spread->work > MAX_LIQUID_WORK)
			return;
		if (normal && !spread->unknown[node - loadmodel->nodes])
			return;	// nothing left to fill down here
		for (i = 0; i < w->numpoints; i++)
		{
			float d = DotProduct (w->points[i], plane->normal) - plane->dist;
			mindist = q_min (mindist, d);
			maxdist = q_max (maxdist, d);
		}

		if (mindist >= -LIQUID_WINDING_EPSILON && maxdist <= LIQUID_WINDING_EPSILON)
		{	// lies on the plane
			if (normal)
				node = node->children[DotProduct (normal, plane->normal) > 0 ? 0 : 1];
			else
			{
				Mod_SpreadLiquidWinding (spread, node->children[0], w, normal, type, texnum, depth + 1);
				node = node->children[1];
			}
		}
		else if (mindist >= -LIQUID_WINDING_EPSILON)
			node = node->children[0];
		else if (maxdist <= LIQUID_WINDING_EPSILON)
			node = node->children[1];
		else
		{
			for (i = 0; i < 2; i++)
				if (Mod_ClipLiquidWinding (w, plane, i, &clipped))
					Mod_SpreadLiquidWinding (spread, node->children[i], &clipped, normal, type, texnum, depth + 1);
			return;
		}
	}

	if (Mod_ContentsLiquidType (node->contents) != type)
		return;

	leaf = (mleaf_t *)node;
	leafnum = (int)(leaf - loadmodel->leafs);
	if (!leaf->liquidtexture)
	{
		spread->queue[spread->numqueued++] = leafnum;
		Mod_CountUnknownLiquid (spread, leafnum, -1);
	}
	else if (normal)
		return;

	area = normal ? 0 : Mod_LiquidWindingArea (w);
	if (!leaf->liquidtexture || area > spread->area[leafnum])
	{
		leaf->liquidtexture = texnum;
		spread->area[leafnum] = area;
	}
}

/*
=================
Mod_SpreadLiquidLeaf

Passes the texture of a leaf on to its neighbors. Every side of a leaf lies on
the plane of one of the nodes above it, so cut those planes down to the leaf.
=================
*/
static void Mod_SpreadLiquidLeaf (liquidspread_t *spread, mleaf_t *leaf)
{
	liquidwinding_t windings[2];
	vec3_t center, right, up, normal;
	mnode_t *node, *child;
	float size = 16;
	int i, j, k, cur, numsides = 0;

	for (i = 0; i < 3; i++)
	{
		center[i] = (leaf->minmaxs[i] + leaf->minmaxs[3 + i]) * 0.5f;
		size += leaf->minmaxs[3 + i] - leaf->minmaxs[i];
	}

	// only planes that reach the leaf's bounds can be its sides
	for (child = (mnode_t *)leaf, node = spread->leafparent[leaf - loadmodel->leafs]; node;
		child = node, node = spread->nodeparent[node - loadmodel->nodes])
	{
		float dist = DotProduct (center, node->plane->normal) - node->plane->dist;
		float extent = 2;	// leaf bounds are rounded

		if (++spread->work > MAX_LIQUID_WORK)
			return;
		for (i = 0; i < 3; i++)
			extent += fabsf (node->plane->normal[i]) * (leaf->minmaxs[3 + i] - leaf->minmaxs[i]) * 0.5f;
		if (fabsf (dist) > extent)
			continue;
		spread->sides[numsides].node = node;
		spread->sides[numsides].dist = dist;
		spread->sides[numsides].side = (node->children[0] == child) ? 0 : 1;
		numsides++;
	}

	for (j = 0; j < numsides; j++)
	{
		const float dist = spread->sides[j].dist;
		const int side = spread->sides[j].side;

		node = spread->sides[j].node;
		if (!Mod_UnknownLiquidNear (spread, node->children[!side], leaf->minmaxs, 0))
			continue;

		// a square on the plane, bigger than the leaf
		VectorCopy (node->plane->normal, normal);
		up[0] = up[1] = up[2] = 0;
		up[fabsf (normal[2]) > 0.7f ? 0 : 2] = 1;
		CrossProduct (normal, up, right);
		VectorNormalize (right);
		CrossProduct (right, normal, up);

		cur = 0;
		windings[cur].numpoints = 4;
		for (i = 0; i < 3; i++)
		{
			float c = center[i] - dist * normal[i];

			windings[cur].points[0][i] = c - size * right[i] - size * up[i];
			windings[cur].points[1][i] = c - size * right[i] + size * up[i];
			windings[cur].points[2][i] = c + size * right[i] + size * up[i];
			windings[cur].points[3][i] = c + size * right[i] - size * up[i];
		}

		for (k = 0; k < numsides; k++)
		{
			if (k == j)
				continue;
			if (++spread->work > MAX_LIQUID_WORK)
				return;
			if (!Mod_ClipLiquidWinding (&windings[cur], spread->sides[k].node->plane, spread->sides[k].side, &windings[!cur]))
				break;
			cur = !cur;
		}
		if (k < numsides)
			continue;	// this plane isn't a side of the leaf

		if (side == 0)	// look away from the leaf
			VectorScale (normal, -1, normal);
		Mod_SpreadLiquidWinding (spread, node->children[!side], &windings[cur], normal,
			Mod_ContentsLiquidType (leaf->contents), leaf->liquidtexture, 0);
	}
}

/*
=================
Mod_FindLiquidLeafs

Runs while numleafs still counts the leafs of every submodel, so liquid brush
entities are covered too. Most maps use one texture per kind of liquid, which
needs no search at all.
=================
*/
static void Mod_FindLiquidLeafs (void)
{
	liquidspread_t spread = {0};
	liquidwinding_t w;
	int only[TEXLIQUID_LAVA + 1] = {0};	// the texture every surface of this kind uses, or -1 if they differ
	int i, j, m;

	if (loadmodel->numleafs <= 0 || loadmodel->numnodes <= 0)
		return;

	for (i = 0; i < loadmodel->numsurfaces; i++)
	{
		const msurface_t *surf = &loadmodel->surfaces[i];
		const texture_t *tx = surf->texinfo->texture;

		if (!(surf->flags & SURF_DRAWTURB) || !tx || tx->liquid_type == TEXLIQUID_NONE)
			continue;
		if (!only[tx->liquid_type])
			only[tx->liquid_type] = surf->texinfo->materialidx + 1;
		else if (only[tx->liquid_type] != surf->texinfo->materialidx + 1)
			only[tx->liquid_type] = -1;
	}

	for (i = 0; i < loadmodel->numleafs; i++)
	{
		int texnum = only[Mod_ContentsLiquidType (loadmodel->leafs[i].contents)];
		if (texnum > 0)
			loadmodel->leafs[i].liquidtexture = texnum;
	}
	for (i = 0; i < (int)Q_COUNTOF(only) && only[i] >= 0; i++)
		;
	if (i == (int)Q_COUNTOF(only))
		return;

	spread.nodeparent = (mnode_t **) calloc ((size_t)loadmodel->numnodes, sizeof(*spread.nodeparent));
	spread.leafparent = (mnode_t **) calloc ((size_t)loadmodel->numleafs, sizeof(*spread.leafparent));
	spread.unknown = (int *) calloc ((size_t)loadmodel->numnodes, sizeof(*spread.unknown));
	spread.area = (float *) calloc ((size_t)loadmodel->numleafs, sizeof(*spread.area));
	spread.queue = (int *) malloc ((size_t)loadmodel->numleafs * sizeof(*spread.queue));
	spread.sides = (liquidside_t *) malloc ((size_t)loadmodel->numnodes * sizeof(*spread.sides));
	if (!spread.nodeparent || !spread.leafparent || !spread.unknown || !spread.area || !spread.queue || !spread.sides)
		goto done;	// liquids fall back to one color per type

	for (i = 0; i < loadmodel->numnodes; i++)
		for (j = 0; j < 2; j++)
		{
			mnode_t *child = loadmodel->nodes[i].children[j];
			if (child->contents < 0)
				spread.leafparent[(mleaf_t *)child - loadmodel->leafs] = &loadmodel->nodes[i];
			else
				spread.nodeparent[child - loadmodel->nodes] = &loadmodel->nodes[i];
		}
	for (i = 0; i < loadmodel->numleafs; i++)
		if (only[Mod_ContentsLiquidType (loadmodel->leafs[i].contents)] < 0)
			Mod_CountUnknownLiquid (&spread, i, 1);

	for (m = 0; m < loadmodel->numsubmodels; m++)
	{
		const mmodel_t *bm = &loadmodel->submodels[m];

		if (bm->headnode[0] < 0 || bm->headnode[0] >= loadmodel->numnodes ||
			bm->firstface < 0 || bm->numfaces < 0 || bm->firstface > loadmodel->numsurfaces ||
			bm->numfaces > loadmodel->numsurfaces - bm->firstface)
			continue;

		for (i = 0; i < bm->numfaces; i++)
		{
			const msurface_t *surf = &loadmodel->surfaces[bm->firstface + i];
			const texture_t *tx = surf->texinfo->texture;

			if (!(surf->flags & SURF_DRAWTURB) || !tx || only[tx->liquid_type] >= 0 ||
				surf->numedges < 3 || surf->numedges > MAX_LIQUID_WINDING)
				continue;

			w.numpoints = surf->numedges;
			for (j = 0; j < surf->numedges; j++)
			{
				int e = loadmodel->surfedges[surf->firstedge + j];
				unsigned int v = (e >= 0) ? loadmodel->edges[e].v[0] : loadmodel->edges[-e].v[1];
				VectorCopy (loadmodel->vertexes[v].position, w.points[j]);
			}
			Mod_SpreadLiquidWinding (&spread, loadmodel->nodes + bm->headnode[0], &w, NULL,
				tx->liquid_type, surf->texinfo->materialidx + 1, 0);
		}
	}

	for (i = 0; i < spread.numqueued && spread.work <= MAX_LIQUID_WORK; i++)
		Mod_SpreadLiquidLeaf (&spread, &loadmodel->leafs[spread.queue[i]]);

	if (spread.work > MAX_LIQUID_WORK)
		Con_DWarning ("%s: gave up matching liquids to textures\n", loadmodel->name);

done:
	free (spread.nodeparent);
	free (spread.leafparent);
	free (spread.unknown);
	free (spread.area);
	free (spread.queue);
	free (spread.sides);
}

void Mod_CheckWaterVis(void)
{
	mleaf_t		*leaf, *other;
	int i, j, k;
	int numclusters = loadmodel->submodels[0].visleafs;
	int contentfound = 0;
	int contenttransparent = 0;
	int contenttype;
	unsigned hascontents = 0;

	if (r_novis.value)
	{	//all can be
		loadmodel->contentstransparent = (SURF_DRAWWATER|SURF_DRAWTELE|SURF_DRAWSLIME|SURF_DRAWLAVA);
		return;
	}

	//pvs is 1-based. leaf 0 sees all (the solid leaf).
	//leaf 0 has no pvs, and does not appear in other leafs either, so watch out for the biases.
	for (i=0,leaf=loadmodel->leafs+1 ; i<numclusters ; i++, leaf++)
	{
		byte *vis;
		if (leaf->contents < 0)	//err... wtf?
			hascontents |= 1u<<-leaf->contents;
		if (leaf->contents == CONTENTS_WATER)
		{
			if ((contenttransparent & (SURF_DRAWWATER|SURF_DRAWTELE))==(SURF_DRAWWATER|SURF_DRAWTELE))
				continue;
			//this check is somewhat risky, but we should be able to get away with it.
			for (contenttype = 0, j = 0; j < leaf->nummarksurfaces; j++)
				if (leaf->firstmarksurface[j]->flags & (SURF_DRAWWATER|SURF_DRAWTELE))
				{
					contenttype = leaf->firstmarksurface[j]->flags & (SURF_DRAWWATER|SURF_DRAWTELE);
					break;
				}
			//its possible that this leaf has absolutely no surfaces in it, turb or otherwise.
			if (contenttype == 0)
				continue;
		}
		else if (leaf->contents == CONTENTS_SLIME)
			contenttype = SURF_DRAWSLIME;
		else if (leaf->contents == CONTENTS_LAVA)
			contenttype = SURF_DRAWLAVA;
		//fixme: tele
		else
			continue;
		if (contenttransparent & contenttype)
		{
			nextleaf:
			continue;	//found one of this type already
		}
		contentfound |= contenttype;
		vis = Mod_DecompressVis(leaf->compressed_vis, loadmodel, numclusters);
		for (j = 0; j < (numclusters+7)/8; j++)
		{
			if (vis[j])
			{
				for (k = 0; k < 8; k++)
				{
					int otherleaf = (j<<3)+k;
					if (otherleaf >= numclusters)
						break;
					if (vis[j] & (1u<<k))
					{
						other = &loadmodel->leafs[otherleaf+1];
						if (leaf->contents != other->contents)
						{
//							Con_Printf("%p:%i sees %p:%i\n", leaf, leaf->contents, other, other->contents);
							contenttransparent |= contenttype;
							goto nextleaf;
						}
					}
				}
			}
		}
	}

	if (!contenttransparent)
	{	//no water leaf saw a non-water leaf
		//but only warn when there's actually water somewhere there...
		if (hascontents & ((1<<-CONTENTS_WATER)
						|  (1<<-CONTENTS_SLIME)
						|  (1<<-CONTENTS_LAVA)))
			Con_DPrintf("%s is not watervised\n", loadmodel->name);
	}
	else
	{
		Con_DPrintf2("%s is vised for transparent", loadmodel->name);
		if (contenttransparent & SURF_DRAWWATER)
			Con_DPrintf2(" water");
		if (contenttransparent & SURF_DRAWTELE)
			Con_DPrintf2(" tele");
		if (contenttransparent & SURF_DRAWLAVA)
			Con_DPrintf2(" lava");
		if (contenttransparent & SURF_DRAWSLIME)
			Con_DPrintf2(" slime");
		Con_DPrintf2("\n");
	}
	//any types that we didn't find are assumed to be transparent.
	//this allows submodels to work okay (eg: ad uses func_illusionary teleporters for some reason).
	loadmodel->contentstransparent = contenttransparent | (~contentfound & (SURF_DRAWWATER|SURF_DRAWTELE|SURF_DRAWSLIME|SURF_DRAWLAVA));
}

/*
=================
Mod_LoadClipnodes
=================
*/
static void Mod_LoadClipnodes (lump_t *l, qboolean bsp2)
{
	dsclipnode_t *ins;
	dlclipnode_t *inl;

	mclipnode_t *out; //johnfitz -- was dclipnode_t
	int			i, count;
	hull_t		*hull;

	if (bsp2)
	{
		ins = NULL;
		inl = (dlclipnode_t *)(mod_base + l->fileofs);
		if (l->filelen % sizeof(*inl))
			Sys_Error ("Mod_LoadClipnodes: funny lump size in %s",loadmodel->name);

		count = l->filelen / sizeof(*inl);
	}
	else
	{
		ins = (dsclipnode_t *)(mod_base + l->fileofs);
		inl = NULL;
		if (l->filelen % sizeof(*ins))
			Sys_Error ("Mod_LoadClipnodes: funny lump size in %s",loadmodel->name);

		count = l->filelen / sizeof(*ins);
	}
	if (count)
		out = (mclipnode_t *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);
	else
		out = NULL;	//will use rnodes.

	//johnfitz -- warn about exceeding old limits
	if (count > 32767 && !bsp2)
		Con_DWarning ("%i clipnodes exceeds standard limit of 32767.\n", count);
	//johnfitz

	loadmodel->clipnodes = out;
	loadmodel->numclipnodes = count;

	hull = &loadmodel->hulls[1];
	hull->clipnodes = out;
	hull->firstclipnode = 0;
	hull->lastclipnode = count-1;
	hull->planes = loadmodel->planes;
	hull->clip_mins[0] = -16;
	hull->clip_mins[1] = -16;
	hull->clip_mins[2] = -24;
	hull->clip_maxs[0] = 16;
	hull->clip_maxs[1] = 16;
	hull->clip_maxs[2] = 32;

	hull = &loadmodel->hulls[2];
	hull->clipnodes = out;
	hull->firstclipnode = 0;
	hull->lastclipnode = count-1;
	hull->planes = loadmodel->planes;
	hull->clip_mins[0] = -32;
	hull->clip_mins[1] = -32;
	hull->clip_mins[2] = -24;
	hull->clip_maxs[0] = 32;
	hull->clip_maxs[1] = 32;
	hull->clip_maxs[2] = 64;

	if (bsp2)
	{
		for (i=0 ; i<count ; i++, out++, inl++)
		{
			out->planenum = LittleLong(inl->planenum);

			//johnfitz -- bounds check
			if (out->planenum < 0 || out->planenum >= loadmodel->numplanes)
				Host_Error ("Mod_LoadClipnodes: planenum out of bounds");
			//johnfitz

			out->children[0] = LittleLong(inl->children[0]);
			out->children[1] = LittleLong(inl->children[1]);
			//Spike: FIXME: bounds check
		}
	}
	else
	{
		for (i=0 ; i<count ; i++, out++, ins++)
		{
			out->planenum = LittleLong(ins->planenum);

			//johnfitz -- bounds check
			if (out->planenum < 0 || out->planenum >= loadmodel->numplanes)
				Host_Error ("Mod_LoadClipnodes: planenum out of bounds");
			//johnfitz

			//johnfitz -- support clipnodes > 32k
			out->children[0] = (unsigned short)LittleShort(ins->children[0]);
			out->children[1] = (unsigned short)LittleShort(ins->children[1]);

			if (out->children[0] >= count)
				out->children[0] -= 65536;
			if (out->children[1] >= count)
				out->children[1] -= 65536;
			//johnfitz
		}
	}
}

/*
=================
Mod_MakeHull0

Duplicate the drawing hull structure as a clipping hull
=================
*/
static void Mod_MakeHull0 (void)
{
	mnode_t		*in, *child;
	mclipnode_t *out; //johnfitz -- was dclipnode_t
	int			i, j, count;
	hull_t		*hull;

	hull = &loadmodel->hulls[0];

	in = loadmodel->nodes;
	count = loadmodel->numnodes;
	out = (mclipnode_t *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

	hull->clipnodes = out;
	hull->firstclipnode = 0;
	hull->lastclipnode = count-1;
	hull->planes = loadmodel->planes;

	for (i=0 ; i<count ; i++, out++, in++)
	{
		out->planenum = in->plane - loadmodel->planes;
		for (j=0 ; j<2 ; j++)
		{
			child = in->children[j];
			if (child->contents < 0)
				out->children[j] = child->contents;
			else
				out->children[j] = child - loadmodel->nodes;
		}
	}

	//if qbsp was run with -noclip, make sure the extra hulls use the rnodes instead of the missing clipnodes
	//this won't 'fix' it, but it will stop it from crashing if it was just quickly built for debugging or whatever.
	if (!loadmodel->hulls[1].clipnodes)
	{	//hulls will be point-sized.
		//bias that point so that its mid,mid,bottom instead of at the absmin or origin. this will retain view offsets.
		loadmodel->hulls[1].clip_maxs[2] -= loadmodel->hulls[1].clip_mins[2];
		loadmodel->hulls[1].clip_mins[2] = 0;
		loadmodel->hulls[1].clipnodes = hull->clipnodes;
		loadmodel->hulls[1].firstclipnode = hull->firstclipnode;
		loadmodel->hulls[1].lastclipnode = hull->lastclipnode;
	}
	if (!loadmodel->hulls[2].clipnodes)
	{
		loadmodel->hulls[2].clip_maxs[2] -= loadmodel->hulls[2].clip_mins[2];
		loadmodel->hulls[2].clip_mins[2] = 0;
		loadmodel->hulls[2].clipnodes = loadmodel->hulls[1].clipnodes;
		loadmodel->hulls[2].firstclipnode = loadmodel->hulls[1].firstclipnode;
		loadmodel->hulls[2].lastclipnode = loadmodel->hulls[1].lastclipnode;
	}
}

/*
=================
Mod_LoadMarksurfaces
=================
*/
static void Mod_LoadMarksurfaces (lump_t *l, int bsp2)
{
	int		i, j, count;
	msurface_t **out;
	if (bsp2)
	{
		unsigned int *in = (unsigned int *)(mod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Host_Error ("Mod_LoadMarksurfaces: funny lump size in %s",loadmodel->name);

		count = l->filelen / sizeof(*in);
		out = (msurface_t **)Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

		loadmodel->marksurfaces = out;
		loadmodel->nummarksurfaces = count;

		for (i=0 ; i<count ; i++)
		{
			j = LittleLong(in[i]);
			if (j >= loadmodel->numsurfaces)
				Host_Error ("Mod_LoadMarksurfaces: bad surface number");
			out[i] = loadmodel->surfaces + j;
		}
	}
	else
	{
		short *in = (short *)(mod_base + l->fileofs);

		if (l->filelen % sizeof(*in))
			Host_Error ("Mod_LoadMarksurfaces: funny lump size in %s",loadmodel->name);

		count = l->filelen / sizeof(*in);
		out = (msurface_t **)Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

		loadmodel->marksurfaces = out;
		loadmodel->nummarksurfaces = count;

		//johnfitz -- warn mappers about exceeding old limits
		if (count > 32767)
			Con_DWarning ("%i marksurfaces exceeds standard limit of 32767.\n", count);
		//johnfitz

		for (i=0 ; i<count ; i++)
		{
			j = (unsigned short)LittleShort(in[i]); //johnfitz -- explicit cast as unsigned short
			if (j >= loadmodel->numsurfaces)
				Sys_Error ("Mod_LoadMarksurfaces: bad surface number");
			out[i] = loadmodel->surfaces + j;
		}
	}
}

/*
=================
Mod_LoadSurfedges
=================
*/
static void Mod_LoadSurfedges (lump_t *l)
{
	int		i, count;
	int		*in, *out;

	in = (int *)(mod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
	count = l->filelen / sizeof(*in);
	out = (int *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

	loadmodel->surfedges = out;
	loadmodel->numsurfedges = count;

	for (i=0 ; i<count ; i++)
		out[i] = LittleLong (in[i]);
}


/*
=================
Mod_LoadPlanes
=================
*/
static void Mod_LoadPlanes (lump_t *l)
{
	int			i, j;
	mplane_t	*out;
	dplane_t 	*in;
	int			count;
	int			bits;

	in = (dplane_t *)(mod_base + l->fileofs);
	if (l->filelen % sizeof(*in))
		Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
	count = l->filelen / sizeof(*in);
	out = (mplane_t *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

	loadmodel->planes = out;
	loadmodel->numplanes = count;

	for (i=0 ; i<count ; i++, in++, out++)
	{
		bits = 0;
		for (j=0 ; j<3 ; j++)
		{
			out->normal[j] = LittleFloat (in->normal[j]);
			if (out->normal[j] < 0)
				bits |= 1<<j;
		}

		out->dist = LittleFloat (in->dist);
		out->type = LittleLong (in->type);
		out->signbits = bits;
		out->pad[0] = out->pad[1] = 0;
	}
}

/*
=================
RadiusFromBounds
=================
*/
static float RadiusFromBounds (vec3_t mins, vec3_t maxs)
{
	int		i;
	vec3_t	corner;

	for (i=0 ; i<3 ; i++)
	{
		corner[i] = fabs(mins[i]) > fabs(maxs[i]) ? fabs(mins[i]) : fabs(maxs[i]);
	}

	return VectorLength (corner);
}

static qboolean Mod_BSPLumpValid (size_t filesize, const lump_t *lump, size_t itemsize, int *count)
{
	if (!lump)
		return false;

	if (lump->fileofs < 0 || lump->filelen < 0)
		return false;
	if ((size_t)lump->fileofs > filesize || (size_t)lump->filelen > filesize - (size_t)lump->fileofs)
		return false;

	if (itemsize && (lump->filelen % itemsize))
		return false;

	if (count)
		*count = itemsize ? (int)(lump->filelen / itemsize) : 0;

	return true;
}

/*
=================
Mod_RealignBSPLumps -- woods #bsprealign (fteqw concept)

Pre-phong tyrutils (and some other compilers) wrote lumps at offsets that are not a
multiple of 4. The loaders read lumps through typed pointers, which is undefined
behaviour on a misaligned address, so copy every lump of an already byte-swapped
header into a fresh malloc'd buffer at 4-byte-aligned offsets and rewrite fileofs.

Unlike fte this never packs in place: overlapping source lumps are copied out
separately, so the size is computed from the padded lengths rather than the file size.

Returns NULL with *failed false when nothing is misaligned, NULL with *failed true
when a lump is out of range or the realigned layout would overflow, and otherwise a
new buffer (caller frees) that starts with a copy of the header holding the new
offsets. The input buffer is not modified.
=================
*/
static byte *Mod_RealignBSPLumps (const byte *buffer, size_t filesize, const dheader_t *header, qboolean *failed)
{
	size_t	size, ofs;
	byte	*out;
	dheader_t *outheader;
	int		i;
	qboolean misaligned = false;

	*failed = false;
	for (i = 0; i < HEADER_LUMPS; i++)
	{
		// byte-only lumps are safe anywhere; only lumps read as shorts/ints/floats force a copy
		if (i == LUMP_ENTITIES || i == LUMP_LIGHTING || i == LUMP_VISIBILITY)
			continue;
		if (header->lumps[i].filelen && (header->lumps[i].fileofs & 3))
			misaligned = true;
	}
	if (!misaligned)
		return NULL;

	size = sizeof(dheader_t);
	for (i = 0; i < HEADER_LUMPS; i++)
	{
		size_t len;
		if (!Mod_BSPLumpValid (filesize, &header->lumps[i], 0, NULL))
		{
			*failed = true;
			return NULL;
		}
		len = ((size_t)header->lumps[i].filelen + 3) & ~(size_t)3;
		if (len > (size_t)INT_MAX - size)
		{
			*failed = true;
			return NULL;
		}
		size += len;
	}

	out = (byte *) malloc (size);
	if (!out)
	{
		*failed = true;
		return NULL;
	}

	outheader = (dheader_t *)out;
	memcpy (outheader, header, sizeof(dheader_t));
	ofs = sizeof(dheader_t);
	for (i = 0; i < HEADER_LUMPS; i++)
	{
		size_t len = (size_t)header->lumps[i].filelen;
		memcpy (out + ofs, buffer + header->lumps[i].fileofs, len);
		memset (out + ofs + len, 0, ((len + 3) & ~(size_t)3) - len);
		outheader->lumps[i].fileofs = (int)ofs;
		ofs += (len + 3) & ~(size_t)3;
	}

	return out;
}

static qboolean Mod_BSPTextureName (const byte *modbase, const lump_t *textures_lump, const texinfo_t *info, char name[17])
{
	const dmiptexlump_t *miptex_lump;
	const byte *tex;
	int nummiptex, miptex;
	int dataofs;
	size_t tablesize;
	const char *fallback;

	name[0] = '\0';
	if (!info)
		return false;

	miptex = LittleLong(info->miptex);
	fallback = (LittleLong(info->flags) & TEX_SPECIAL) ? "notexture2" : "notexture";

	if (!textures_lump->filelen || (size_t)textures_lump->filelen < sizeof(int))
	{
		q_strlcpy(name, fallback, 17);
		return true;
	}

	miptex_lump = (const dmiptexlump_t *)(modbase + textures_lump->fileofs);
	nummiptex = Mod_ReadLittleLong (miptex_lump);
	if (nummiptex <= 0 || miptex < 0 || miptex >= nummiptex)
	{
		q_strlcpy(name, fallback, 17);
		return true;
	}

	if ((size_t)nummiptex > ((size_t)textures_lump->filelen - sizeof(miptex_lump->nummiptex)) / sizeof(miptex_lump->dataofs[0]))
		return false;
	tablesize = sizeof(miptex_lump->nummiptex) + (size_t)nummiptex * sizeof(miptex_lump->dataofs[0]);
	dataofs = Mod_ReadLittleLong ((const byte *)miptex_lump + sizeof(miptex_lump->nummiptex) + (size_t)miptex * sizeof(miptex_lump->dataofs[0]));
	if (dataofs < 0 || (size_t)dataofs < tablesize || (size_t)dataofs > (size_t)textures_lump->filelen ||
		16 > (size_t)textures_lump->filelen - (size_t)dataofs)
	{
		q_strlcpy(name, fallback, 17);
		return true;
	}

	tex = (const byte *)miptex_lump + dataofs;
	memcpy(name, tex, 16);
	name[16] = '\0';

	return true;
}

static qboolean Mod_BSPGetVertexPosition (const dvertex_t *vertexes, int numvertexes,
	const dsedge_t *edges16, const dledge_t *edges32, int numedges,
	const int *surfedges, int numsurfedges, int surfedgeindex, qboolean bsp2, double out[3])
{
	int edge, edgeindex, vertslot, vertindex;

	if (surfedgeindex < 0 || surfedgeindex >= numsurfedges)
		return false;

	edge = LittleLong(surfedges[surfedgeindex]);
	if (edge >= 0)
	{
		edgeindex = edge;
		vertslot = 0;
	}
	else
	{
		edgeindex = -edge;
		vertslot = 1;
	}

	if (edgeindex < 0 || edgeindex >= numedges)
		return false;

	vertindex = bsp2 ? LittleLong(edges32[edgeindex].v[vertslot]) : (unsigned short)LittleShort(edges16[edgeindex].v[vertslot]);
	if (vertindex < 0 || vertindex >= numvertexes)
		return false;

	out[0] = LittleFloat(vertexes[vertindex].point[0]);
	out[1] = LittleFloat(vertexes[vertindex].point[1]);
	out[2] = LittleFloat(vertexes[vertindex].point[2]);

	return true;
}

static float Mod_CalcBSPSurfaceArea (const dvertex_t *vertexes, int numvertexes,
	const dsedge_t *edges16, const dledge_t *edges32, int numedges,
	const int *surfedges, int numsurfedges, int firstedge, int face_numedges, qboolean bsp2)
{
	double sum[3] = {0.0, 0.0, 0.0};
	double v0[3];
	int i;

	if (face_numedges < 3)
		return 0.0f;
	if (!Mod_BSPGetVertexPosition(vertexes, numvertexes, edges16, edges32, numedges,
		surfedges, numsurfedges, firstedge, bsp2, v0))
		return 0.0f;

	for (i = 1; i < face_numedges - 1; ++i)
	{
		double a[3], b[3], v1[3], v2[3];

		if (!Mod_BSPGetVertexPosition(vertexes, numvertexes, edges16, edges32, numedges,
			surfedges, numsurfedges, firstedge + i, bsp2, v1))
			return 0.0f;
		if (!Mod_BSPGetVertexPosition(vertexes, numvertexes, edges16, edges32, numedges,
			surfedges, numsurfedges, firstedge + i + 1, bsp2, v2))
			return 0.0f;

		a[0] = v1[0] - v0[0];
		a[1] = v1[1] - v0[1];
		a[2] = v1[2] - v0[2];
		b[0] = v2[0] - v0[0];
		b[1] = v2[1] - v0[1];
		b[2] = v2[2] - v0[2];

		sum[0] += a[1] * b[2] - a[2] * b[1];
		sum[1] += a[2] * b[0] - a[0] * b[2];
		sum[2] += a[0] * b[1] - a[1] * b[0];
	}

	return (float)(0.5 * sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]));
}

qboolean Mod_CalcBSPFileSurfaceAreas (const char *path, map_surface_areas_t *areas)
{
	byte *buffer;
	size_t filesize;
	dheader_t header;
	const dmodelq1_t *models;
	const dplane_t *planes;
	const dvertex_t *vertexes;
	const texinfo_t *texinfo;
	const dsface_t *faces16 = NULL;
	const dlface_t *faces32 = NULL;
	const dsedge_t *edges16 = NULL;
	const dledge_t *edges32 = NULL;
	const int *surfedges;
	int bsp2;
	int nummodels, numplanes, numvertexes, numtexinfo, numfaces, numedges, numsurfedges;
	int firstface, count, i;
	double total_area = 0.0;
	double floor_area = 0.0;
	double wall_area = 0.0;
	double ceiling_area = 0.0;
	int counted_faces = 0;
	qboolean ok = false;

	if (!path || !areas)
		return false;

	memset(areas, 0, sizeof(*areas));

	buffer = COM_LoadMallocFile(path, NULL);
	if (!buffer)
		return false;

	filesize = (size_t)com_filesize;
	if (filesize < sizeof(header))
		goto done;

	memcpy(&header, buffer, sizeof(header));
	header.version = LittleLong(header.version);

	switch (header.version)
	{
	case BSPVERSION:
	case BSPVERSION_QUAKE64:
		bsp2 = false;
		break;
	case BSP2VERSION_2PSB:
	case BSP2VERSION_BSP2:
		bsp2 = true;
		break;
	default:
		goto done;
	}

	for (i = 0; i < HEADER_LUMPS; ++i)
	{
		header.lumps[i].fileofs = LittleLong(header.lumps[i].fileofs);
		header.lumps[i].filelen = LittleLong(header.lumps[i].filelen);
	}

	if (!Mod_BSPLumpValid(filesize, &header.lumps[LUMP_MODELS], sizeof(*models), &nummodels) || nummodels <= 0)
		goto done;
	if (!Mod_BSPLumpValid(filesize, &header.lumps[LUMP_PLANES], sizeof(*planes), &numplanes) || numplanes <= 0)
		goto done;
	if (!Mod_BSPLumpValid(filesize, &header.lumps[LUMP_VERTEXES], sizeof(*vertexes), &numvertexes) || numvertexes <= 0)
		goto done;
	if (!Mod_BSPLumpValid(filesize, &header.lumps[LUMP_TEXINFO], sizeof(*texinfo), &numtexinfo) || numtexinfo <= 0)
		goto done;
	if (!Mod_BSPLumpValid(filesize, &header.lumps[LUMP_SURFEDGES], sizeof(*surfedges), &numsurfedges) || numsurfedges <= 0)
		goto done;
	if (!Mod_BSPLumpValid(filesize, &header.lumps[LUMP_EDGES], bsp2 ? sizeof(*edges32) : sizeof(*edges16), &numedges) || numedges <= 0)
		goto done;
	if (!Mod_BSPLumpValid(filesize, &header.lumps[LUMP_FACES], bsp2 ? sizeof(*faces32) : sizeof(*faces16), &numfaces) || numfaces < 0)
		goto done;
	if (header.lumps[LUMP_TEXTURES].filelen && !Mod_BSPLumpValid(filesize, &header.lumps[LUMP_TEXTURES], 0, NULL))
		goto done;

	// woods #bsprealign -- same aligned copy as Mod_LoadBrushModel, for the typed reads below
	{
		qboolean failed;
		byte *realigned = Mod_RealignBSPLumps(buffer, filesize, &header, &failed);
		if (failed)
			goto done;
		if (realigned)
		{
			free(buffer);
			buffer = realigned;
			memcpy(&header, buffer, sizeof(header));
		}
	}

	models = (const dmodelq1_t *)(buffer + header.lumps[LUMP_MODELS].fileofs);
	planes = (const dplane_t *)(buffer + header.lumps[LUMP_PLANES].fileofs);
	vertexes = (const dvertex_t *)(buffer + header.lumps[LUMP_VERTEXES].fileofs);
	texinfo = (const texinfo_t *)(buffer + header.lumps[LUMP_TEXINFO].fileofs);
	surfedges = (const int *)(buffer + header.lumps[LUMP_SURFEDGES].fileofs);
	if (bsp2)
		edges32 = (const dledge_t *)(buffer + header.lumps[LUMP_EDGES].fileofs);
	else
		edges16 = (const dsedge_t *)(buffer + header.lumps[LUMP_EDGES].fileofs);
	if (bsp2)
		faces32 = (const dlface_t *)(buffer + header.lumps[LUMP_FACES].fileofs);
	else
		faces16 = (const dsface_t *)(buffer + header.lumps[LUMP_FACES].fileofs);

	firstface = LittleLong(models[0].firstface);
	count = LittleLong(models[0].numfaces);
	if (firstface < 0 || count < 0 || firstface > numfaces || count > numfaces - firstface)
		goto done;

	areas->total_faces = count;

	for (i = 0; i < count; ++i)
	{
		int planenum, side, face_firstedge, face_numedges, texinfo_idx;
		float nz, area;
		char texname[17];

		if (bsp2)
		{
			const dlface_t *face = &faces32[firstface + i];
			planenum = LittleLong(face->planenum);
			side = LittleLong(face->side);
			face_firstedge = LittleLong(face->firstedge);
			face_numedges = LittleLong(face->numedges);
			texinfo_idx = LittleLong(face->texinfo);
		}
		else
		{
			const dsface_t *face = &faces16[firstface + i];
			planenum = LittleShort(face->planenum);
			side = LittleShort(face->side);
			face_firstedge = LittleLong(face->firstedge);
			face_numedges = LittleShort(face->numedges);
			texinfo_idx = LittleShort(face->texinfo);
		}

		if (planenum < 0 || planenum >= numplanes)
			continue;
		if (texinfo_idx < 0 || texinfo_idx >= numtexinfo)
			continue;
		if (face_firstedge < 0 || face_numedges < 3 || face_firstedge > numsurfedges || face_numedges > numsurfedges - face_firstedge)
			continue;
		if (!Mod_BSPTextureName(buffer, &header.lumps[LUMP_TEXTURES], &texinfo[texinfo_idx], texname))
			continue;
		if (!Mod_SurfaceAreaCountsTexture(texname))
			continue;

		area = Mod_CalcBSPSurfaceArea(vertexes, numvertexes, edges16, edges32, numedges,
			surfedges, numsurfedges, face_firstedge, face_numedges, bsp2);
		if (area <= 0.0f)
			continue;

		nz = LittleFloat(planes[planenum].normal[2]);
		if (side)
			nz = -nz;

		total_area += area;
		counted_faces++;

		if (nz > MIN_FLOOR_NORMAL)
			floor_area += area;
		else if (nz < -MIN_FLOOR_NORMAL)
			ceiling_area += area;
		else
			wall_area += area;
	}

	areas->total_surface_area = (float)total_area;
	areas->floor_surface_area = (float)floor_area;
	areas->wall_surface_area = (float)wall_area;
	areas->ceiling_surface_area = (float)ceiling_area;
	areas->counted_faces = counted_faces;
	ok = true;

done:
	free(buffer);
	return ok;
}

/*
=================
Mod_LoadSubmodels
=================
*/
static void Mod_LoadSubmodels (lump_t *l)
{
	mmodel_t	*out;
	size_t			i, j, count;

	//detect whether this is a hexen2 8-hull map or a quake 4-hull map
	dmodelq1_t	*inq1 = (dmodelq1_t *)(mod_base + l->fileofs);
	dmodelh2_t	*inh2 = (dmodelh2_t *)(mod_base + l->fileofs);
	//the numfaces is a bit of a hack. hexen2 only actually uses 6 of its 8 hulls and we depend upon this.
	//this means that the 7th and 8th are null. q1.numfaces of the world equates to h2.hull[6], so should have a value for q1, and be 0 for hexen2.
	//this should work even for maps that have enough submodels to realign the size.
	//note that even if the map loads, you're on your own regarding the palette (hurrah for retexturing projects?).
	//fixme: we don't fix up the clipnodes yet, the player is fine, shamblers/ogres/fiends/vores will have issues.
	//unfortunately c doesn't do templates, which would make all this code a bit less copypastay
	if ((size_t)l->filelen >= sizeof(*inh2) && !(l->filelen % sizeof(*inh2)) && !inq1->numfaces && inq1[1].firstface)
	{
		dmodelh2_t	*in = inh2;
		if (l->filelen % sizeof(*in))
			Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
		count = l->filelen / sizeof(*in);
		out = (mmodel_t *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

		loadmodel->submodels = out;
		loadmodel->numsubmodels = count;

		for (i=0 ; i<count ; i++, in++, out++)
		{
			for (j=0 ; j<3 ; j++)
			{	// spread the mins / maxs by a pixel
				out->mins[j] = LittleFloat (in->mins[j]) - 1;
				out->maxs[j] = LittleFloat (in->maxs[j]) + 1;
				out->origin[j] = LittleFloat (in->origin[j]);
			}
			for (j=0 ; j<MAX_MAP_HULLS && j<sizeof(in->headnode)/sizeof(in->headnode[0]) ; j++)
				out->headnode[j] = LittleLong (in->headnode[j]);
			for (; j<MAX_MAP_HULLS ; j++)
				out->headnode[j] = 0;
			out->visleafs = LittleLong (in->visleafs);
			out->firstface = LittleLong (in->firstface);
			out->numfaces = LittleLong (in->numfaces);
		}
	}
	else
	{
		dmodelq1_t	*in = inq1;
		if (l->filelen % sizeof(*in))
			Sys_Error ("MOD_LoadBmodel: funny lump size in %s",loadmodel->name);
		count = l->filelen / sizeof(*in);
		out = (mmodel_t *) Hunk_AllocNameNoFill ( count*sizeof(*out), loadname);

		loadmodel->submodels = out;
		loadmodel->numsubmodels = count;

		for (i=0 ; i<count ; i++, in++, out++)
		{
			for (j=0 ; j<3 ; j++)
			{	// spread the mins / maxs by a pixel
				out->mins[j] = LittleFloat (in->mins[j]) - 1;
				out->maxs[j] = LittleFloat (in->maxs[j]) + 1;
				out->origin[j] = LittleFloat (in->origin[j]);
			}
			for (j=0 ; j<MAX_MAP_HULLS && j<sizeof(in->headnode)/sizeof(in->headnode[0]) ; j++)
				out->headnode[j] = LittleLong (in->headnode[j]);
			for (; j<MAX_MAP_HULLS ; j++)
				out->headnode[j] = 0;
			out->visleafs = LittleLong (in->visleafs);
			out->firstface = LittleLong (in->firstface);
			out->numfaces = LittleLong (in->numfaces);
		}
	}

	// johnfitz -- check world visleafs -- adapted from bjp
	out = loadmodel->submodels;

	if (out->visleafs > 8192)
		Con_DWarning ("%i visleafs exceeds standard limit of 8192.\n", out->visleafs);
	//johnfitz
}

/*
=================
Mod_BoundsFromClipNode -- johnfitz

update the model's clipmins and clipmaxs based on each node's plane.

This works because of the way brushes are expanded in hull generation.
Each brush will include all six axial planes, which bound that brush.
Therefore, the bounding box of the hull can be constructed entirely
from axial planes found in the clipnodes for that hull.
=================
*/
#if 0 /* disabled for now -- see in Mod_SetupSubmodels()  */
static void Mod_BoundsFromClipNode (qmodel_t *mod, int hull, int nodenum)
{
	mplane_t	*plane;
	mclipnode_t	*node;

	if (nodenum < 0)
		return; //hit a leafnode

	node = &mod->clipnodes[nodenum];
	plane = mod->hulls[hull].planes + node->planenum;
	switch (plane->type)
	{

	case PLANE_X:
		if (plane->signbits == 1)
			mod->clipmins[0] = q_min(mod->clipmins[0], -plane->dist - mod->hulls[hull].clip_mins[0]);
		else
			mod->clipmaxs[0] = q_max(mod->clipmaxs[0], plane->dist - mod->hulls[hull].clip_maxs[0]);
		break;
	case PLANE_Y:
		if (plane->signbits == 2)
			mod->clipmins[1] = q_min(mod->clipmins[1], -plane->dist - mod->hulls[hull].clip_mins[1]);
		else
			mod->clipmaxs[1] = q_max(mod->clipmaxs[1], plane->dist - mod->hulls[hull].clip_maxs[1]);
		break;
	case PLANE_Z:
		if (plane->signbits == 4)
			mod->clipmins[2] = q_min(mod->clipmins[2], -plane->dist - mod->hulls[hull].clip_mins[2]);
		else
			mod->clipmaxs[2] = q_max(mod->clipmaxs[2], plane->dist - mod->hulls[hull].clip_maxs[2]);
		break;
	default:
		//skip nonaxial planes; don't need them
		break;
	}

	Mod_BoundsFromClipNode (mod, hull, node->children[0]);
	Mod_BoundsFromClipNode (mod, hull, node->children[1]);
}
#endif /* #if 0 */

/* EXTERNAL VIS FILE SUPPORT:
 */
typedef struct vispatch_s
{
	char	mapname[32];
	int	filelen;	// length of data after header (VIS+Leafs)
} vispatch_t;
#define VISPATCH_HEADER_LEN 36

static qboolean Mod_FindVisibilityExternal(fshandle_t *f, int *entrylen)
{
	vispatch_t header;
	char visfilename[MAX_QPATH];
	char mapname[sizeof(header.mapname) + 1];
	const char* shortname;
	unsigned int path_id;
	int filesize;
	size_t offset;

	*entrylen = 0;

	q_snprintf(visfilename, sizeof(visfilename), "maps/%s.vis", loadname);
	filesize = COM_FOpenFile(visfilename, f, &path_id);
	if (filesize < 0)
	{
		Con_DPrintf("%s not found, trying ", visfilename);
		q_snprintf(visfilename, sizeof(visfilename), "%s.vis", COM_SkipPath(com_gamedir));
		Con_DPrintf("%s\n", visfilename);
		filesize = COM_FOpenFile(visfilename, f, &path_id);
		if (filesize < 0)
		{
			Con_DPrintf("external vis not found\n");
			return false;
		}
	}
	if (path_id < loadmodel->path_id)
	{
		FS_fclose(f);
		Con_DPrintf("ignored %s from a gamedir with lower priority\n", visfilename);
		return false;
	}

	Con_DPrintf("Found external VIS %s\n", visfilename);

	shortname = COM_SkipPath(loadmodel->name);

	for (offset = 0; offset + VISPATCH_HEADER_LEN <= (size_t)filesize; )
	{
		if (FS_fseek(f, (long)offset, SEEK_SET) != 0 ||
			FS_fread(&header, 1, VISPATCH_HEADER_LEN, f) != VISPATCH_HEADER_LEN)
		{
			FS_fclose(f);
			Con_Warning("Ignoring external VIS %s: couldn't read an entry header.\n", visfilename);
			return false;
		}

		header.filelen = LittleLong(header.filelen);
		if (header.filelen <= 0 ||
			(size_t)header.filelen > (size_t)filesize - offset - VISPATCH_HEADER_LEN)
		{	/* bad entry -- don't trust the rest. */
			FS_fclose(f);
			Con_Warning("Ignoring external VIS %s: invalid entry length.\n", visfilename);
			return false;
		}

		memcpy(mapname, header.mapname, sizeof(header.mapname));
		mapname[sizeof(header.mapname)] = '\0';
		if (!q_strcasecmp(mapname, shortname))
		{
			*entrylen = header.filelen;
			return true;
		}

		offset += VISPATCH_HEADER_LEN + (size_t)header.filelen;
	}

	FS_fclose(f);
	Con_DPrintf("%s not found in %s\n", shortname, visfilename);
	return false;
}

static qboolean Mod_ExternalLeafsMatchBSP(const dsleaf_t *leafs, int leaflen,
	const lump_t *bspleaflump, int vislen)
{
	const dsleaf_t *bspleafs;
	int i, count;

	if (leaflen != (int)bspleaflump->filelen || leaflen <= 0 ||
		leaflen % (int)sizeof(*leafs))
	{
		Con_Warning("Ignoring external VIS for %s: leaf count does not match the BSP; using BSP visibility.\n",
			loadmodel->name);
		return false;
	}

	bspleafs = (const dsleaf_t *)(mod_base + bspleaflump->fileofs);
	count = leaflen / sizeof(*leafs);
	if (!loadmodel->submodels || loadmodel->numsubmodels <= 0 ||
		count <= loadmodel->submodels[0].visleafs)
	{
		Con_Warning("Ignoring external VIS for %s: world leaf count is inconsistent; using BSP visibility.\n",
			loadmodel->name);
		return false;
	}

	for (i = 0; i < count; i++)
	{
		int visofs = LittleLong(leafs[i].visofs);
		unsigned int firstmark = (unsigned short)LittleShort(leafs[i].firstmarksurface);
		unsigned int nummarks = (unsigned short)LittleShort(leafs[i].nummarksurfaces);

		if (leafs[i].contents != bspleafs[i].contents ||
			memcmp(leafs[i].mins, bspleafs[i].mins, sizeof(leafs[i].mins)) ||
			memcmp(leafs[i].maxs, bspleafs[i].maxs, sizeof(leafs[i].maxs)) ||
			leafs[i].firstmarksurface != bspleafs[i].firstmarksurface ||
			leafs[i].nummarksurfaces != bspleafs[i].nummarksurfaces)
		{
			Con_Warning("Ignoring external VIS for %s: leaf %d does not match the BSP; using BSP visibility.\n",
				loadmodel->name, i);
			return false;
		}
		if (visofs < -1 || visofs >= vislen)
		{
			Con_Warning("Ignoring external VIS for %s: leaf %d has an invalid VIS offset; using BSP visibility.\n",
				loadmodel->name, i);
			return false;
		}
		if (firstmark > (unsigned int)loadmodel->nummarksurfaces ||
			nummarks > (unsigned int)loadmodel->nummarksurfaces - firstmark)
		{
			Con_Warning("Ignoring external VIS for %s: leaf %d has invalid marksurfaces; using BSP visibility.\n",
				loadmodel->name, i);
			return false;
		}
	}

	return true;
}

static qboolean Mod_LoadVisibilityExternal(fshandle_t *f, int entrylen, lump_t *bspleaflump)
{
	byte *visdata, *hunkvisdata;
	dsleaf_t *leafdata;
	int vislen, leaflen;
	qboolean diagnosed, valid;

	visdata = NULL;
	leafdata = NULL;
	diagnosed = false;
	valid = false;
	if (entrylen < 2 * (int)sizeof(int) ||
		FS_fread(&vislen, 1, sizeof(vislen), f) != sizeof(vislen))
		goto done;
	vislen = LittleLong(vislen);
	if (vislen <= 0 || vislen > entrylen - 2 * (int)sizeof(int))
		goto done;

	Con_DPrintf("...%d bytes visibility data\n", vislen);
	visdata = (byte *)malloc(vislen);
	if (!visdata || FS_fread(visdata, 1, vislen, f) != (size_t)vislen)
		goto done;
	if (FS_fread(&leaflen, 1, sizeof(leaflen), f) != sizeof(leaflen))
		goto done;
	leaflen = LittleLong(leaflen);
	if (leaflen <= 0 || leaflen != entrylen - 2 * (int)sizeof(int) - vislen)
		goto done;

	Con_DPrintf("...%d bytes leaf data\n", leaflen);
	leafdata = (dsleaf_t *)malloc(leaflen);
	if (!leafdata || FS_fread(leafdata, 1, leaflen, f) != (size_t)leaflen)
		goto done;
	if (!Mod_ExternalLeafsMatchBSP(leafdata, leaflen, bspleaflump, vislen))
	{
		diagnosed = true;
		goto done;
	}

	hunkvisdata = (byte *)Hunk_AllocNameNoFill(vislen, "EXT_VIS");
	memcpy(hunkvisdata, visdata, vislen);
	loadmodel->viswarn = false;
	loadmodel->visdata = hunkvisdata;
	loadmodel->visdata_size = vislen;
	Mod_ProcessLeafs_S(leafdata, leaflen);
	valid = true;

done:
	free(leafdata);
	free(visdata);
	if (!valid && !diagnosed)
		Con_Warning("External VIS data for %s is invalid; using BSP visibility.\n",
			loadmodel->name);
	return valid;
}

/*
=================
Mod_KeepBSPVisibility

An external .vis replaced the map's visibility. Keep the BSP's own rows too,
so a server can give players the original (e.g. non-watervised) visibility
while observers get the external one. The leaf lumps were validated to match.
=================
*/
static void Mod_KeepBSPVisibility (const lump_t *vislump, const lump_t *leaflump)
{
	const dsleaf_t *in = (const dsleaf_t *)(mod_base + leaflump->fileofs);
	int i, count = leaflump->filelen / (int)sizeof(*in);

	// A BSP without vis sees everything; the external .vis is the only
	// culling there, so keep it for everyone rather than "restoring" none.
	if (vislump->filelen <= 0 || count != loadmodel->numleafs)
		return;
	loadmodel->bspvisdata_size = vislump->filelen;
	loadmodel->bspvisdata = (byte *) Hunk_AllocNameNoFill (vislump->filelen, loadname);
	memcpy (loadmodel->bspvisdata, mod_base + vislump->fileofs, vislump->filelen);
	loadmodel->bspvis_numleafs = count;
	loadmodel->bspvis_leafs = (byte **) Hunk_AllocName (count * sizeof(byte *), loadname);
	for (i = 0; i < count; i++)
	{
		int visofs = LittleLong (in[i].visofs);
		if (visofs < 0 || !loadmodel->bspvisdata || visofs >= loadmodel->bspvisdata_size)
			loadmodel->bspvis_leafs[i] = NULL;
		else
			loadmodel->bspvis_leafs[i] = loadmodel->bspvisdata + visofs;
	}
}

/*
=================
Mod_LoadBrushModel
=================
*/
/*
=================
Mod_BSPNodeChild

Decodes node child j to a node index, or to -(leaf + 1) for a leaf, matching
Mod_LoadNodes_* (an out of range leaf index becomes solid leaf 0, i.e. -1).
=================
*/
static int Mod_BSPNodeChild (const byte *in, int bsp2, int j, int numnodes, int numleafs)
{
	if (bsp2)
	{
		int p = LittleLong (((const int *)(in + 4))[j]);
		unsigned int leaf;
		if (p >= 0 && p < numnodes)
			return p;
		leaf = ~((unsigned int)p);
		return (leaf < (unsigned int)numleafs) ? -1 - (int)leaf : -1;
	}
	else
	{
		int p = (unsigned short)LittleShort (((const short *)(in + 4))[j]);
		unsigned int leaf;
		if (p < numnodes)
			return p;
		leaf = 65535u - (unsigned int)p;
		return (leaf < (unsigned int)numleafs) ? -1 - (int)leaf : -1;
	}
}

/*
=================
Mod_BSPNodesInvalid

The tree walkers (R_RecursiveWorldNode, SV_FindTouchedLeafs, Mod_SetParent...)
recurse down node children with no depth guard, so a child that points back at
itself or an ancestor is a stack overflow.  Iterative three-colour DFS; shared
subtrees are fine, only a back edge is rejected.

While walking the world tree (from node 0 and submodels[0].headnode[0]), also
reject any leaf past submodels[0].visleafs: PVS rows are sized to visleafs, so
a world tree reaching a submodel's leaf would make SV_WriteEntitiesToClient and
friends read past the end of the PVS buffer.  Inspired by ezQuake f186dc4.
=================
*/
static const char *Mod_BSPNodesInvalid (const byte *nodes, size_t nodesize, int bsp2, int numnodes, int numleafs, int world_head0, int world_visleafs)
{
	byte *color;
	int *stack;
	const char *reason = NULL;
	int pass;

	if (!numnodes)
		return NULL;
	color = (byte *) calloc ((size_t)numnodes, 1);	// 0 unseen, 1 on the stack, 2 done
	stack = (int *) malloc ((size_t)numnodes * 2 * sizeof(int));	// node, next child
	if (!color || !stack)
	{
		free (color);
		free (stack);
		return "a node tree that could not be validated (out of memory)";
	}

	// Pass 0 walks the world roots (node 0 and submodels[0].headnode[0]) enforcing visleafs;
	// pass 1 cycle-checks all remaining nodes (submodels and unreachable trees).
	for (pass = 0; pass < 2 && !reason; pass++)
	{
		int count = (pass == 0) ? (world_head0 > 0 ? 2 : (world_head0 == 0 ? 1 : 0)) : numnodes;
		int idx;
		for (idx = 0; idx < count && !reason; idx++)
		{
			int root = (pass == 0) ? (idx == 0 ? 0 : world_head0) : idx;
			int sp = 0;
			if (color[root])
				continue;
			stack[0] = root;
			stack[1] = 0;
			color[root] = 1;
			sp = 1;
			while (sp)
			{
				int node = stack[(sp - 1) * 2];
				int j = stack[(sp - 1) * 2 + 1];
				int child;
				if (j == 2)
				{
					color[node] = 2;
					sp--;
					continue;
				}
				stack[(sp - 1) * 2 + 1] = j + 1;
				child = Mod_BSPNodeChild (nodes + (size_t)node * nodesize, bsp2, j, numnodes, numleafs);
				if (child < 0)
				{
					int leaf = -1 - child;
					if (pass == 0 && leaf > world_visleafs)
					{
						reason = "a world node tree reaching past visible leafs";
						break;
					}
					continue;
				}
				if (color[child] == 2)
					continue;
				if (color[child] == 1)
				{
					reason = "a node tree that loops back on itself";
					break;
				}
				color[child] = 1;
				stack[sp * 2] = child;
				stack[sp * 2 + 1] = 0;
				sp++;
			}
		}
	}
	free (color);
	free (stack);
	return reason;
}

/* Match Mod_LoadClipnodes, including unsigned BSP29 indices above 32767. */
static int Mod_BSPClipnodeChild (const byte *in, int bsp2, int side, int numclipnodes)
{
	int child;
	if (bsp2)
		child = LittleLong (((const dlclipnode_t *)in)->children[side]);
	else
	{
		child = (unsigned short)LittleShort (((const dsclipnode_t *)in)->children[side]);
		if (child >= numclipnodes)
			child -= 65536;
	}
	return child;
}

/*
=================
Mod_BSPClipHullsInvalid

Collision walkers assume every path ends at negative contents. Walk the used
hulls of every submodel without recursion, rejecting back edges but allowing
shared clipnodes. Headnode and child indices must already be range-checked.
Inspired by ezQuake b211cc8; unused hull 3 data remains ignored as below.
=================
*/
static const char *Mod_BSPClipHullsInvalid (const dheader_t *header, int bsp2, unsigned int modelstride, unsigned int nummodels)
{
	typedef struct { int node, side; } clipwalk_t;
	const byte *base = (const byte *)header;
	const byte *clips = base + header->lumps[LUMP_CLIPNODES].fileofs;
	size_t clipsize = bsp2 ? sizeof(dlclipnode_t) : sizeof(dsclipnode_t);
	int numclipnodes = header->lumps[LUMP_CLIPNODES].filelen / clipsize;
	byte *state;
	clipwalk_t *stack;
	const char *reason = NULL;
	unsigned int i;
	int hull;

	if (!numclipnodes)
		return NULL;	// -noclip maps use the already-checked render nodes
	state = (byte *) calloc ((size_t)numclipnodes, 1);
	stack = (clipwalk_t *) malloc ((size_t)numclipnodes * sizeof(*stack));
	if (!state || !stack)
	{
		free (state);
		free (stack);
		return "clip hulls that could not be validated (out of memory)";
	}

	for (i = 0; i < nummodels && !reason; i++)
	{
		const int *heads = (const int *)(base + header->lumps[LUMP_MODELS].fileofs + (size_t)i * modelstride + 36);
		for (hull = 1; hull <= 2 && !reason; hull++)
		{
			int root = LittleLong (heads[hull]);
			int sp = 0;
			// root == numclipnodes is qbsp's empty single-leaf hull sentinel, normalized to CONTENTS_EMPTY at hull setup.
			if (root < 0 || root == numclipnodes || state[root])
				continue;
			state[root] = 1;	// 0 unseen, 1 on this path, 2 checked
			stack[sp].node = root;
			stack[sp++].side = 0;
			while (sp)
			{
				clipwalk_t *entry = &stack[sp - 1];
				int child;
				if (entry->side == 2)
				{
					state[entry->node] = 2;
					sp--;
					continue;
				}
				child = Mod_BSPClipnodeChild (clips + (size_t)entry->node * clipsize, bsp2, entry->side++, numclipnodes);
				if (child < 0 || state[child] == 2)
					continue;
				if (state[child] == 1)
				{
					reason = "a clip hull that loops back on itself";
					break;
				}
				state[child] = 1;
				stack[sp].node = child;
				stack[sp++].side = 0;
			}
		}
	}
	free (state);
	free (stack);
	return reason;
}

/*
=================
Mod_BSPTreeInvalid

The part of the preflight that covers the tree structure: leafs, marksurfaces,
node face ranges, clipnodes and submodels.  The engine tells leafs from nodes
by contents < 0 and walks child pointers and face/marksurface ranges without
re-checking them, so each of these is a segfault when a map lies about it.
=================
*/
static const char *Mod_BSPTreeInvalid (const dheader_t *header, int bsp2)
{
	const lump_t *l = header->lumps;
	const byte *base = (const byte *)header;
	const size_t leafsize = bsp2 == 2 ? sizeof(dl2leaf_t) : bsp2 ? sizeof(dl1leaf_t) : sizeof(dsleaf_t);
	const size_t nodesize = bsp2 == 2 ? sizeof(dl2node_t) : bsp2 ? sizeof(dl1node_t) : sizeof(dsnode_t);
	const size_t clipsize = bsp2 ? sizeof(dlclipnode_t) : sizeof(dsclipnode_t);
	const size_t marksize = bsp2 ? sizeof(unsigned int) : sizeof(short);
	const size_t facesize = bsp2 ? sizeof(dlface_t) : sizeof(dsface_t);
	unsigned int numleafs, numnodes, numclipnodes, nummarksurfaces, numfaces, i;
	unsigned int modelstride, nummodels;
	int world_head0 = -1, world_visleafs = 0;
	const char *reason;
	qboolean hexen2;
	const dmodelq1_t *q1models = (const dmodelq1_t *)(base + l[LUMP_MODELS].fileofs);

	if (l[LUMP_LEAFS].filelen % leafsize || l[LUMP_CLIPNODES].filelen % clipsize ||
		l[LUMP_MARKSURFACES].filelen % marksize)
		return "a funny lump size";
	numleafs = l[LUMP_LEAFS].filelen / leafsize;
	numnodes = l[LUMP_NODES].filelen / nodesize;
	numclipnodes = l[LUMP_CLIPNODES].filelen / clipsize;
	nummarksurfaces = l[LUMP_MARKSURFACES].filelen / marksize;
	numfaces = l[LUMP_FACES].filelen / facesize;

	for (i = 0; i < nummarksurfaces; i++)
	{
		unsigned int face = bsp2 ?
			(unsigned int)LittleLong (((const unsigned int *)(base + l[LUMP_MARKSURFACES].fileofs))[i]) :
			(unsigned short)LittleShort (((const short *)(base + l[LUMP_MARKSURFACES].fileofs))[i]);
		if (face >= numfaces)
			return "a marksurface with an out of range face";
	}

	for (i = 0; i < numleafs; i++)
	{
		const byte *in = base + l[LUMP_LEAFS].fileofs + (size_t)i * leafsize;
		int contents = LittleLong (*(const int *)in);	// contents leads every leaf format
		unsigned int first, num;
		if (bsp2)
		{
			// firstmarksurface/nummarksurfaces sit after the mins/maxs (3 shorts each for L1, 3 floats each for L2)
			const unsigned int *p = (const unsigned int *)(in + 8 + (bsp2 == 2 ? 24 : 12));
			first = (unsigned int)LittleLong (p[0]);
			num = (unsigned int)LittleLong (p[1]);
		}
		else
		{
			const dsleaf_t *sl = (const dsleaf_t *)in;
			first = (unsigned short)LittleShort (sl->firstmarksurface);
			num = (unsigned short)LittleShort (sl->nummarksurfaces);
		}
		// Mod_CheckWaterVis shifts by -contents, so anything outside -31..-1 is undefined as well as bogus
		if (contents >= 0 || contents < -31)
			return "a leaf with invalid contents";
		if (first > nummarksurfaces || num > nummarksurfaces - first)
			return "a leaf with out of range marksurfaces";
	}

	for (i = 0; i < numnodes; i++)
	{
		const byte *in = base + l[LUMP_NODES].fileofs + (size_t)i * nodesize;
		unsigned int first, num;
		if (bsp2)
		{
			// planenum(4) children(8) mins/maxs (3 shorts each for L1, 3 floats each for L2)
			const unsigned int *p = (const unsigned int *)(in + 12 + (bsp2 == 2 ? 24 : 12));
			first = (unsigned int)LittleLong (p[0]);
			num = (unsigned int)LittleLong (p[1]);
		}
		else
		{
			const dsnode_t *sn = (const dsnode_t *)in;
			first = (unsigned short)LittleShort (sn->firstface);
			num = (unsigned short)LittleShort (sn->numfaces);
		}
		if (first > numfaces || num > numfaces - first)
			return "a node with out of range faces";
	}

	for (i = 0; i < numclipnodes; i++)
	{
		const byte *in = base + l[LUMP_CLIPNODES].fileofs + (size_t)i * clipsize;
		int planenum = LittleLong (*(const int *)in);	// range of planenum is checked by Mod_LoadClipnodes
		int j;
		Q_UNUSED (planenum);
		for (j = 0; j < 2; j++)
		{
			int child = Mod_BSPClipnodeChild (in, bsp2, j, (int)numclipnodes);
			if (child >= (int)numclipnodes)
				return "a clipnode with an out of range child";
		}
	}

	// the same hexen2 8-hull detection as Mod_LoadSubmodels
	hexen2 = (size_t)l[LUMP_MODELS].filelen >= sizeof(dmodelh2_t) && !(l[LUMP_MODELS].filelen % sizeof(dmodelh2_t)) &&
		!q1models->numfaces && ((const dmodelq1_t *)(base + l[LUMP_MODELS].fileofs))[1].firstface;
	modelstride = hexen2 ? sizeof(dmodelh2_t) : sizeof(dmodelq1_t);
	if (l[LUMP_MODELS].filelen % modelstride)
		return "a funny lump size";
	nummodels = l[LUMP_MODELS].filelen / modelstride;
	for (i = 0; i < nummodels; i++)
	{
		const byte *in = base + l[LUMP_MODELS].fileofs + (size_t)i * modelstride;
		// mins/maxs/origin = 9 floats, then headnode[], visleafs, firstface, numfaces
		const int *hn = (const int *)(in + 36);
		const int nheads = hexen2 ? 8 : 4;
		int visleafs = LittleLong (hn[nheads]);
		int firstface = LittleLong (hn[nheads + 1]), nfaces = LittleLong (hn[nheads + 2]);
		int head0 = LittleLong (hn[0]), j;
		// Like ezQuake 86eda89: visible counts exclude solid leaf 0. Validate
		// every submodel before water-VIS walks or assigning its PVS row size.
		if (visleafs < 0 || (unsigned int)visleafs >= numleafs)
			return "a submodel with an invalid visible leaf count";
		if (head0 < 0 || head0 >= (int)numnodes)
			return "a submodel with an out of range headnode";
		if (i == 0)
		{
			world_head0 = head0;
			world_visleafs = visleafs;
		}
		// only hulls 1 and 2 are ever traced against: several compilers leave garbage in the unused hull 3
		// headnode of otherwise fine maps (swk, jrdm1, dmfdm1..3, ...), so rejecting on it would break real maps.
		// qbsp writes headnode == numclipnodes for an empty single-leaf hull when no model with clipnodes follows
		// (e.g. CLOCK.BSP hull 2); those are normalized to CONTENTS_EMPTY during submodel hull setup.
		for (j = 1; j < nheads && j <= 2; j++)
		{
			int head = LittleLong (hn[j]);
			if (head > (int)numclipnodes && numclipnodes)	// negative is a contents value, valid
				return "a submodel with an out of range clip headnode";
		}
		if (firstface < 0 || nfaces < 0 || (unsigned int)firstface > numfaces || (unsigned int)nfaces > numfaces - (unsigned int)firstface)
			return "a submodel with out of range faces";
	}

	reason = Mod_BSPNodesInvalid (base + l[LUMP_NODES].fileofs, nodesize, bsp2, (int)numnodes, (int)numleafs, world_head0, world_visleafs);
	if (reason)
		return reason;

	return Mod_BSPClipHullsInvalid (header, bsp2, modelstride, nummodels);
}

/*
=================
Mod_BSPIndicesInvalid

Lumps are already range-checked against the file and byte-swapped in the
header, but their contents are still raw. Returns a description of the first
out-of-range cross-lump index, or NULL when the map is safe to load.
=================
*/
static const char *Mod_BSPIndicesInvalid (const dheader_t *header, int bsp2)
{
	const lump_t *l = header->lumps;
	const size_t edgesize = bsp2 ? sizeof(dledge_t) : sizeof(dsedge_t);
	const size_t facesize = bsp2 ? sizeof(dlface_t) : sizeof(dsface_t);
	const size_t nodesize = bsp2 == 2 ? sizeof(dl2node_t) : bsp2 ? sizeof(dl1node_t) : sizeof(dsnode_t);
	const byte *base = (const byte *)header;
	int numvertexes, numedges, numsurfedges, numplanes, numtexinfo, i;

	if (l[LUMP_VERTEXES].filelen % sizeof(dvertex_t) || l[LUMP_EDGES].filelen % edgesize ||
		l[LUMP_SURFEDGES].filelen % sizeof(int) || l[LUMP_PLANES].filelen % sizeof(dplane_t) ||
		l[LUMP_TEXINFO].filelen % sizeof(texinfo_t) || l[LUMP_FACES].filelen % facesize ||
		l[LUMP_NODES].filelen % nodesize)
		return "a funny lump size";
	numvertexes = l[LUMP_VERTEXES].filelen / sizeof(dvertex_t);
	numedges = l[LUMP_EDGES].filelen / edgesize;
	numsurfedges = l[LUMP_SURFEDGES].filelen / sizeof(int);
	numplanes = l[LUMP_PLANES].filelen / sizeof(dplane_t);
	numtexinfo = l[LUMP_TEXINFO].filelen / sizeof(texinfo_t);

	// Only what faces reference: shipping maps (ctf3m8, several RA maps) carry
	// unreferenced edges with garbage vertex numbers and still load fine.
	for (i = 0; i < (int)(l[LUMP_FACES].filelen / facesize); i++)
	{
		int planenum, firstedge, numfaceedges, texinfo, j;
		if (bsp2)
		{
			const dlface_t *f = (const dlface_t *)(base + l[LUMP_FACES].fileofs) + i;
			planenum = LittleLong (f->planenum);
			firstedge = LittleLong (f->firstedge);
			numfaceedges = LittleLong (f->numedges);
			texinfo = LittleLong (f->texinfo);
		}
		else
		{
			const dsface_t *f = (const dsface_t *)(base + l[LUMP_FACES].fileofs) + i;
			planenum = LittleShort (f->planenum);
			firstedge = LittleLong (f->firstedge);
			numfaceedges = LittleShort (f->numedges);
			texinfo = LittleShort (f->texinfo);
		}
		if (planenum < 0 || planenum >= numplanes)
			return "a face with an out of range plane";
		if (texinfo < 0 || texinfo >= numtexinfo)
			return "a face with an out of range texinfo";
		if (firstedge < 0 || numfaceedges < 0 || firstedge > numsurfedges || numfaceedges > numsurfedges - firstedge)
			return "a face with out of range edges";
		for (j = 0; j < numfaceedges; j++)
		{
			int e = LittleLong (((const int *)(base + l[LUMP_SURFEDGES].fileofs))[firstedge + j]);
			unsigned int v0, v1;
			if (e <= -numedges || e >= numedges)
				return "a surfedge with an out of range edge";
			if (e < 0)
				e = -e;
			if (bsp2)
			{
				const dledge_t *edge = (const dledge_t *)(base + l[LUMP_EDGES].fileofs) + e;
				v0 = (unsigned int)LittleLong (edge->v[0]);
				v1 = (unsigned int)LittleLong (edge->v[1]);
			}
			else
			{
				const dsedge_t *edge = (const dsedge_t *)(base + l[LUMP_EDGES].fileofs) + e;
				v0 = (unsigned short)LittleShort (edge->v[0]);
				v1 = (unsigned short)LittleShort (edge->v[1]);
			}
			if (v0 >= (unsigned int)numvertexes || v1 >= (unsigned int)numvertexes)
				return "an edge with an out of range vertex";
		}
	}

	// planenum leads every node format
	for (i = 0; i < (int)(l[LUMP_NODES].filelen / nodesize); i++)
	{
		int planenum = LittleLong (*(const int *)(base + l[LUMP_NODES].fileofs + (size_t)i * nodesize));
		if (planenum < 0 || planenum >= numplanes)
			return "a node with an out of range plane";
	}

	return Mod_BSPTreeInvalid (header, bsp2);
}

static void Mod_LoadBrushModel (qmodel_t *mod, void *buffer)
{
	int			i, j;
	int			bsp2;
	dheader_t	*header;
	mmodel_t 	*bm;
	float		radius; //johnfitz
	size_t		filesize; // woods #bsppreflight
	qboolean	isworld;

	loadmodel->type = mod_brush;

	header = (dheader_t *)buffer;

	// woods #bsppreflight -- the generic 4-byte check in Mod_LoadModel is not enough here: the
	// header byte-swap below reads and writes the whole dheader_t, off the end of a truncated file
	if (com_filesize < (qofs_t)sizeof(dheader_t))
	{
		loadmodel->type = mod_ext_invalid;
		Con_Warning ("Mod_LoadBrushModel: %s is too small to be a bsp (%i bytes, need %i)\n", mod->name, (int)com_filesize, (int)sizeof(dheader_t));
		return;
	}
	filesize = (size_t)com_filesize;

	mod->bspversion = LittleLong (header->version);

	switch(mod->bspversion)
	{
	case BSPVERSION:
		bsp2 = false;
		break;
	case BSP2VERSION_2PSB:
		bsp2 = 1;	//first iteration
		break;
	case BSP2VERSION_BSP2:
		bsp2 = 2;	//sanitised revision
		break;
	case BSPVERSION_QUAKE64:
		bsp2 = false;
		break;
	default:
		loadmodel->type = mod_ext_invalid;
		Con_Warning ("Mod_LoadBrushModel: %s has unsupported version number (%i should be %i)\n", mod->name, mod->bspversion, BSPVERSION);
		return;
	}

	// Hash the original file before byte-swapping or loading external lump overrides.
	mod->bsp_checksum = Com_BlockChecksum (buffer, filesize);
	mod->bsp_checksum_quick = filesize <= 4096 ? mod->bsp_checksum : Com_BlockChecksum (buffer, 4096);
	mod->bsp_filesize = filesize;
	mod->bsp_source = Mod_FileSource (diskname, &mod->bsp_source_display);

// swap all the lumps
	mod_base = (byte *)header;

	for (i = 0; i < (int) sizeof(dheader_t) / 4; i++)
		((int *)header)[i] = LittleLong ( ((int *)header)[i]);

	// woods #bsppreflight -- range-check every lump once, up front, so the individual Mod_Load*
	// readers below can trust mod_base+fileofs. negative values fail via the unsigned compare.
	for (i = 0; i < HEADER_LUMPS; i++)
	{
		if (!Mod_BSPLumpValid (filesize, &header->lumps[i], 0, NULL))
		{
			loadmodel->type = mod_ext_invalid;
			Con_Warning ("Mod_LoadBrushModel: %s has out of range bsp lump %i (ofs %u len %u, file %u bytes)\n",
				mod->name, i, (unsigned)header->lumps[i].fileofs, (unsigned)header->lumps[i].filelen, (unsigned)filesize);
			return;
		}
	}

	// woods #bsprealign -- move misaligned lumps to aligned offsets before the preflight or any
	// loader reads them through typed pointers. bspx is still located against the original
	// layout, since its header sits after the last original lump.
	mod_texturelump_shift = 0;
	{
		qboolean failed;
		byte *realigned = Mod_RealignBSPLumps ((const byte *)buffer, filesize, header, &failed);
		if (failed)
		{
			loadmodel->type = mod_ext_invalid;
			Con_Warning ("Mod_LoadBrushModel: %s has misaligned lumps that could not be realigned\n", mod->name);
			return;
		}
		if (realigned)
		{
			Con_DWarning ("%s contains misaligned lumps, realigned\n", mod->name);
			free (mod_bsp_realigned);
			mod_bsp_realigned = realigned;
			header = (dheader_t *)realigned;
			mod_base = realigned;
			mod_texturelump_shift = (ptrdiff_t)((dheader_t *)buffer)->lumps[LUMP_TEXTURES].fileofs -
				(ptrdiff_t)header->lumps[LUMP_TEXTURES].fileofs;
		}
	}

	// woods #bsppreflight -- these are present in every real bsp, and a zero-length one leaves the
	// hull/bounds setup at the end of this function with nothing to fill it in
	{
		static const int reqlumps[] = {LUMP_MODELS, LUMP_PLANES, LUMP_VERTEXES, LUMP_NODES, LUMP_LEAFS};
		for (i = 0; i < (int) countof(reqlumps); i++)
		{
			if (!header->lumps[reqlumps[i]].filelen)
			{
				loadmodel->type = mod_ext_invalid;
				Con_Warning ("Mod_LoadBrushModel: %s has empty bsp lump %i\n", mod->name, reqlumps[i]);
				return;
			}
		}
	}

	// woods #bsppreflight -- the loaders index vertexes, edges, surfedges and planes straight from
	// other lumps; reject a map whose cross-lump indices run off the end before any of that happens
	{
		const char *reason = Mod_BSPIndicesInvalid (header, bsp2);
		if (reason)
		{
			loadmodel->type = mod_ext_invalid;
			Con_Warning ("Mod_LoadBrushModel: %s has %s\n", mod->name, reason);
			return;
		}
	}

	Q1BSPX_Setup(mod, buffer, filesize, ((dheader_t *)buffer)->lumps, HEADER_LUMPS); // woods #bsprealign -- original buffer + layout

// load into heap

	{
	extern double com_findfile_time, texmgr_load_time, image_load_time;
	extern unsigned int com_findfile_calls, texmgr_load_calls, image_load_calls;
	qboolean profile = developer.value != 0;
	double ff0 = 0, tm0 = 0, il0 = 0;
	unsigned int ffc0 = 0, tmc0 = 0, ilc0 = 0;
	double t0 = 0, t_geom = 0, t_tex = 0, t_light = 0, t_faces = 0;
	texmgr_prepstats_t tp0, tp1;

	memset (&tp0, 0, sizeof(tp0));
	memset (&tp1, 0, sizeof(tp1));

	if (profile)
		t0 = Sys_DoubleTime ();
	Mod_LoadVertexes (&header->lumps[LUMP_VERTEXES]);
	Mod_LoadEdges (&header->lumps[LUMP_EDGES], bsp2);
	Mod_LoadSurfedges (&header->lumps[LUMP_SURFEDGES]);
	if (profile)
	{
		t_geom = Sys_DoubleTime ();
		ff0 = com_findfile_time;
		tm0 = texmgr_load_time;
		il0 = image_load_time;
		ffc0 = com_findfile_calls;
		tmc0 = texmgr_load_calls;
		ilc0 = image_load_calls;
		TexMgr_GetPrepStats (&tp0);
	}
	mod->hasteletextures = false;
	mod->haslitwater = false;
	Mod_LoadTextures (&header->lumps[LUMP_TEXTURES]);
	if (profile)
	{
		t_tex = Sys_DoubleTime ();
		Con_DPrintf ("Mod_LoadTextures %s: findfile %.1fms (%u calls) texmgr %.1fms (%u calls) imageload %.1fms (%u calls)\n", mod->name,
			(com_findfile_time-ff0)*1000.0, com_findfile_calls-ffc0, (texmgr_load_time-tm0)*1000.0, texmgr_load_calls-tmc0,
			(image_load_time-il0)*1000.0, image_load_calls-ilc0);
		TexMgr_GetPrepStats (&tp1);
		if (tp1.jobs != tp0.jobs)
			Con_DPrintf ("TexMgr prepare %s: wall %.1fms cpu %.1fms commit %.1fms, %u jobs/%u batches (%u parallel), %.1f/%.1f MiB source/prepared\n",
				mod->name, (tp1.prepare_wall_time-tp0.prepare_wall_time)*1000.0,
				(tp1.prepare_cpu_time-tp0.prepare_cpu_time)*1000.0,
				(tp1.commit_time-tp0.commit_time)*1000.0,
				tp1.jobs-tp0.jobs, tp1.batches-tp0.batches,
				tp1.parallel_batches-tp0.parallel_batches,
				(double)(tp1.source_bytes-tp0.source_bytes)/(1024.0*1024.0),
				(double)(tp1.prepared_bytes-tp0.prepared_bytes)/(1024.0*1024.0));
	}
	// kept on dedicated servers too: server QC's getlight samples lightdata,
	// but dedicated never live-reloads lighting so it doesn't retain lighting_source
	if (isDedicated)
	{
		mod_lightingsource_t view;
		loadmodel->lighting_source = NULL;
		Mod_InitLightingSourceView (&view, &header->lumps[LUMP_LIGHTING]);
		Mod_LoadLighting (&view);
	}
	else
	{
		Mod_CaptureLightingSource (&header->lumps[LUMP_LIGHTING]);
		Mod_LoadLighting (loadmodel->lighting_source);
	}
	if (profile)
		t_light = Sys_DoubleTime ();
	Mod_LoadPlanes (&header->lumps[LUMP_PLANES]);
	Mod_LoadTexinfo (&header->lumps[LUMP_TEXINFO]);
	Mod_LoadEntities (&header->lumps[LUMP_ENTITIES]);	//Spike: moved this earlier, so that we can parse worldspawn keys earlier.
	Mod_LoadSubmodels (&header->lumps[LUMP_MODELS]);	// faces use the world face range while loading
	Mod_LoadFaces (&header->lumps[LUMP_FACES], bsp2);
	Mod_DetectTeleporters ();
	if (profile)
		t_faces = Sys_DoubleTime ();
	Mod_LoadMarksurfaces (&header->lumps[LUMP_MARKSURFACES], bsp2);
	if (profile)
		Con_DPrintf ("Mod_LoadBrushModel %s: geom %.1fms tex %.1fms light %.1fms faces %.1fms\n",
			mod->name, (t_geom-t0)*1000.0, (t_tex-t_geom)*1000.0, (t_light-t_tex)*1000.0, (t_faces-t_light)*1000.0);
	}

	loadmodel->bspvisdata = NULL;
	loadmodel->bspvisdata_size = 0;
	loadmodel->bspvis_leafs = NULL;
	loadmodel->bspvis_numleafs = 0;
	if (mod->bspversion == BSPVERSION && external_vis.value/* && sv.modelname[0] && !q_strcasecmp(loadname, sv.name)*/) // woods allow vis load online
	{
		fshandle_t fvis;
		int entrylen;
		Con_DPrintf("trying to open external vis file\n");
		if (Mod_FindVisibilityExternal(&fvis, &entrylen)) {
			qboolean valid = Mod_LoadVisibilityExternal(&fvis, entrylen,
				&header->lumps[LUMP_LEAFS]);
			FS_fclose(&fvis);
			if (valid) {
				Con_DPrintf("found valid external .vis file for map\n");
				Mod_KeepBSPVisibility (&header->lumps[LUMP_VISIBILITY], &header->lumps[LUMP_LEAFS]);
				goto visdone;
			}
		}
	}

	Mod_LoadVisibility (&header->lumps[LUMP_VISIBILITY]);
	Mod_LoadLeafs (&header->lumps[LUMP_LEAFS], bsp2);
visdone:
	{
	qboolean profile = developer.value != 0;
	double t0 = 0, t_nodes = 0, t_liquids = 0, t_wvis;

	if (profile)
		t0 = Sys_DoubleTime ();
	Mod_LoadNodes (&header->lumps[LUMP_NODES], bsp2);
	Mod_LoadClipnodes (&header->lumps[LUMP_CLIPNODES], bsp2);

	Mod_MakeHull0 ();

	mod->numframes = 2;		// regular and alternate animation

	if (profile)
		t_nodes = Sys_DoubleTime ();
	if (!isDedicated)
	{
		Mod_FindLiquidLeafs (); // woods #autocshift
		if (profile)
			t_liquids = Sys_DoubleTime ();
		Mod_CheckWaterVis();
	}
	else
		t_liquids = t_nodes;
	if (profile)
	{
		t_wvis = Sys_DoubleTime ();
		Con_DPrintf ("Mod_LoadBrushModel %s: nodes %.1fms watervis %.1fms liquids %.1fms\n",
			mod->name, (t_nodes-t0)*1000.0, (t_wvis-t_liquids)*1000.0, (t_liquids-t_nodes)*1000.0);
	}
	}

//
// set up the submodels (FIXME: this is confusing)
//

	mod->submodelof = loadmodel;

	// inline models are named "*N" with no owner, so only the world may register them.
	// any other bsp (a prefab or pickup with doors, or another map) would overwrite the
	// world's *1..*N in place, leaving its doors and lifts with the wrong hulls and faces.
	// both names are set before the world loads; Host_ClearMemory zeroes sv and cl first.
	isworld = (sv.modelname[0] && !strcmp(mod->name, sv.modelname)) ||
		(cl.model_name[1][0] && !strcmp(mod->name, cl.model_name[1]));

	// johnfitz -- okay, so that i stop getting confused every time i look at this loop, here's how it works:
	// we're looping through the submodels starting at 0.  Submodel 0 is the main model, so we don't have to
	// worry about clobbering data the first time through, since it's the same data.  At the end of the loop,
	// we create a new copy of the data to use the next time through.
	for (i=0 ; i<mod->numsubmodels ; i++)
	{
		bm = &mod->submodels[i];

		mod->hulls[0].firstclipnode = bm->headnode[0];
		for (j=1 ; j<MAX_MAP_HULLS ; j++)
		{
			if (mod->hulls[j].clipnodes == mod->hulls[0].clipnodes)
			{
				mod->hulls[j].firstclipnode = bm->headnode[j];
				mod->hulls[j].lastclipnode = mod->hulls[0].lastclipnode;
			}
			else
			{
				// qbsp writes headnode == numclipnodes for an empty single-leaf hull when no
				// model with clipnodes follows (e.g. CLOCK.BSP hull 2); inspired by ezQuake ca06ae9.
				mod->hulls[j].firstclipnode = (j <= 2 && bm->headnode[j] == mod->numclipnodes) ?
					CONTENTS_EMPTY : bm->headnode[j];
				mod->hulls[j].lastclipnode = mod->numclipnodes-1;
			}
		}

		mod->firstmodelsurface = bm->firstface;
		mod->nummodelsurfaces = bm->numfaces;
		mod->submodelof = loadmodel->submodelof;
		mod->submodelidx = i;

		// Cache the surface types used by the renderer so it doesn't have to scan
		// the submodel each frame. Mod_LoadFaces has already set the flags.
		//Mod_LoadSubmodels takes firstface/numfaces straight from the lump without
		//validating them, so check the range before forming a pointer from it.  the
		//render paths that walk it are equally unguarded, but this is the first thing
		//to touch it at *load* time, and a dedicated server never renders at all --
		//without this, a malformed submodel range turns into a load-time segfault on
		//a headless server.  a proper fix belongs in Mod_LoadSubmodels, where it would
		//cover every consumer.  written as a subtraction of values already known to be
		//non-negative so it cannot overflow.
		mod->hasskysurfaces = false;
		mod->hastelesurfaces = false;
		mod->hasfencesurfaces = false;
		if (!isDedicated && mod->firstmodelsurface >= 0 && mod->nummodelsurfaces >= 0 &&
			mod->firstmodelsurface <= mod->numsurfaces &&
			mod->nummodelsurfaces <= mod->numsurfaces - mod->firstmodelsurface)
		{
			msurface_t *surf = mod->surfaces + mod->firstmodelsurface;
			for (j = 0; j < mod->nummodelsurfaces; j++, surf++)
			{
				if (surf->flags & SURF_DRAWSKY)
					mod->hasskysurfaces = true;
				if (surf->flags & SURF_DRAWTELE)
					mod->hastelesurfaces = true;
				if (surf->flags & SURF_DRAWFENCE)
					mod->hasfencesurfaces = true;
				if (mod->hasskysurfaces && mod->hastelesurfaces && mod->hasfencesurfaces)
					break;
			}
		}

		VectorCopy (bm->maxs, mod->maxs);
		VectorCopy (bm->mins, mod->mins);

		//johnfitz -- calculate rotate bounds and yaw bounds
		radius = RadiusFromBounds (mod->mins, mod->maxs);
		mod->rmaxs[0] = mod->rmaxs[1] = mod->rmaxs[2] = mod->ymaxs[0] = mod->ymaxs[1] = mod->ymaxs[2] = radius;
		mod->rmins[0] = mod->rmins[1] = mod->rmins[2] = mod->ymins[0] = mod->ymins[1] = mod->ymins[2] = -radius;
		//johnfitz

		//johnfitz -- correct physics cullboxes so that outlying clip brushes on doors and stuff are handled right
		if (i > 0 || strcmp(mod->name, sv.modelname) != 0) //skip submodel 0 of sv.worldmodel, which is the actual world
		{
			// start with the hull0 bounds
			VectorCopy (mod->maxs, mod->clipmaxs);
			VectorCopy (mod->mins, mod->clipmins);

			// process hull1 (we don't need to process hull2 becuase there's
			// no such thing as a brush that appears in hull2 but not hull1)
			//Mod_BoundsFromClipNode (mod, 1, mod->hulls[1].firstclipnode); // (disabled for now becuase it fucks up on rotating models)
		}
		//johnfitz

		mod->numleafs = bm->visleafs;

		// the loop rewrites mod in place, so stop after submodel 0 rather than only
		// skipping the copy, or later passes would clobber it with the last submodel
		if (!isworld)
			break;

		if (i < mod->numsubmodels-1)
		{	// duplicate the basic information
			char	name[12];

			q_snprintf (name, sizeof(name), "*%i", i+1);
			loadmodel = Mod_FindName (name);
			*loadmodel = *mod;
			loadmodel->rogue_md5 = NULL;
			strcpy (loadmodel->name, name);
			mod = loadmodel;

			Mod_SetExtraFlags(mod);
		}
	}
}

/*
=================
Mod_LoadMapDescription -- woods #mapdescriptions (ironwail port)

Parses the entity lump in the given map to find its worldspawn message
Writes at most maxchars bytes to dest, including the NUL terminator
Returns true if map is playable, false otherwise
=================
*/
qboolean Mod_LoadMapDescription(char* desc, size_t maxchars, const char* map)
{
	char		buf[4 * 1024];
	char		path[MAX_QPATH];
	const char* data;
	fshandle_t f;
	lump_t* entlump;
	dheader_t	header;
	int			i, j, k, filesize;
	qboolean	ret = false;
	const int MAX_DESC_LENGTH = 70;

	if (!maxchars)
		return false;
	*desc = '\0';

	if ((size_t)q_snprintf(path, sizeof(path), "maps/%s.bsp", map) >= sizeof(path))
		return false;

	filesize = COM_FOpenFile(path, &f, NULL);
	if (filesize <= (int)sizeof(header))
	{
		if (filesize != -1)
			FS_fclose(&f);
		return false;
	}

	if (FS_fread(&header, sizeof(header), 1, &f) != 1)
	{
		FS_fclose(&f);
		return false;
	}

	header.version = LittleLong(header.version);

	switch (header.version)
	{
	case BSPVERSION:
	case BSP2VERSION_2PSB:
	case BSP2VERSION_BSP2:
	case BSPVERSION_QUAKE64:
		break;
	default:
		FS_fclose(&f);
		return false;
	}

	for (i = 1; i < (int)(sizeof(header) / sizeof(int)); i++)
		((int*)&header)[i] = LittleLong(((int*)&header)[i]);

	entlump = &header.lumps[LUMP_ENTITIES];
	if ((int)entlump->filelen < 0 || (int)entlump->filelen >= filesize ||
		(int)entlump->fileofs < 0 || (int)entlump->fileofs + (int)entlump->filelen > filesize)
	{
		FS_fclose(&f);
		return false;
	}

	// if the entity lump is large enough we assume the map is playable
	// and only try to parse the first entity (worldspawn) for the map title
	if (entlump->filelen >= sizeof(buf))
	{
		ret = true;
		entlump->filelen = sizeof(buf) - 1;
	}

	FS_fseek(&f, entlump->fileofs, SEEK_SET);
	i = FS_fread(buf, 1, entlump->filelen, &f);
	FS_fclose(&f);

	if (i <= 0)
		return false;
	buf[i] = '\0';

	for (i = 0, data = buf; data; i++)
	{
		data = COM_Parse(data);
		if (!data || com_token[0] != '{')
			return ret;

		while (1)
		{
			qboolean is_message;
			qboolean is_classname;

			// parse key
			data = COM_Parse(data);
			if (!data)
				return ret;
			if (com_token[0] == '}')
				break;

			is_message = i == 0 && !strcmp(com_token, "message");
			is_classname = i != 0 && !strcmp(com_token, "classname");

			// parse value
			data = COM_ParseEx(data, CPE_ALLOWTRUNC);
			if (!data)
				return ret;

			if (is_message)
			{
				unsigned char* ch; // woods dequake
				for (ch = (unsigned char*)com_token; *ch; ch++)
					*ch = dequake[*ch];

				// copy map title and clean it up a bit
				for (j = k = 0; com_token[j] && (size_t)k + 1 < maxchars; j++)
				{
					char c = com_token[j] & 0x7f;
					if (c == '\n' || c == '\r') // replace newlines with spaces
						c = ' ';
					else if (c == '\\' && com_token[j + 1] == 'n') // replace '\\' followed by 'n' with space
					{
						c = ' ';
						j++;
					}

					// remove leading spaces, replace consecutive spaces with single one
					if (c != ' ' || (k > 0 && desc[k - 1] != c))
						desc[k++] = c;
				}
				// remove trailing space, if any
				if (k > 0 && desc[k - 1] == ' ')
					--k;

				if (k < (int)maxchars)
					desc[k] = '\0';
				else
					desc[maxchars - 1] = '\0';

				if (strlen(desc) > (size_t)MAX_DESC_LENGTH)
				{
					size_t trunc_len = MAX_DESC_LENGTH;
					if (trunc_len + 1 > maxchars)
						trunc_len = maxchars - 1;

					if (trunc_len >= 3)
					{
						desc[trunc_len - 3] = '.';
						desc[trunc_len - 2] = '.';
						desc[trunc_len - 1] = '.';
						desc[trunc_len] = '\0';
					}
					else
					{
						desc[trunc_len] = '\0'; // not enough space even for '...'
					}
				}

				if (ret)
					return true;
			}
			else if (is_classname)
			{
#define CLASSNAME_STARTS_WITH(str)	(!strncmp (com_token, str, strlen (str)))
#define CLASSNAME_IS(str)			(!strcmp (com_token, str))

				if (CLASSNAME_STARTS_WITH("info_player_") ||
					CLASSNAME_STARTS_WITH("ammo_") ||
					CLASSNAME_STARTS_WITH("weapon_") ||
					CLASSNAME_STARTS_WITH("monster_") ||
					CLASSNAME_IS("trigger_changelevel"))
				{
					return true;
				}

#undef CLASSNAME_IS
#undef CLASSNAME_STARTS_WITH
			}
		}
	}

	return ret;
}

/*
==============================================================================

ALIAS MODELS

==============================================================================
*/

aliashdr_t	*pheader;

stvert_t	stverts[MAXALIASVERTS];
mtriangle_t	*triangles;
int	max_triangles;

// a pose is a single set of vertexes.  a frame may be
// an animating sequence of poses
trivertx_t	*poseverts_mdl[MAXALIASFRAMES];
static int			posenum;

/*
=================
Mod_AliasBadFile

Frame and skin counts come straight from the model file and are only discovered mid-load, too deep
to unwind to a plain "reject this model" return.  Host_Error longjmps out, and Mod_LoadModel has
already cleared needload, so mark the model invalid first: a later Mod_ForName must get the same
inert placeholder a missing model gets, not a half-built alias model.
=================
*/
static void Mod_AliasBadFile (const char *what)
{
	loadmodel->type = mod_ext_invalid;
	loadmodel->needload = false;
	Host_Error ("%s: %s", loadmodel->name, what);
}

/* Validate the entire MDL before allocating or uploading anything. All disk
 * records remain four-byte aligned, including QuakeForge's doubled poses. */
static const void *Mod_AliasTake (const byte **cursor, const byte *end, size_t count, size_t stride)
{
	const byte *data = *cursor;
	if (count > (size_t)(end - data) / stride)
		return NULL;
	*cursor += count * stride;
	return data;
}

static const char *Mod_ValidateAliasModel (const byte *buffer, size_t filesize, int pvtype)
{
	const byte *cursor = buffer, *end = buffer + filesize;
	const mdl_t *mdl = Mod_AliasTake (&cursor, end, 1, sizeof(*mdl));
	int skins, width, height, verts, tris, frames, poses = 0, i, j;
	size_t pixels, posesize;

	if (!mdl)
		return "truncated alias header";
	if (LittleLong(mdl->version) != ALIAS_VERSION)
		return "invalid alias version";
	skins = LittleLong(mdl->numskins);
	width = LittleLong(mdl->skinwidth);
	height = LittleLong(mdl->skinheight);
	verts = LittleLong(mdl->numverts);
	tris = LittleLong(mdl->numtris);
	frames = LittleLong(mdl->numframes);
	if (skins < 1 || skins > MAX_SKINS || verts < 1 || verts > MAXALIASVERTS ||
		tris < 1 || tris > INT_MAX / 3 || frames < 1 || frames > MAXALIASFRAMES)
		return "invalid alias counts";
	if (width <= 0 || height <= 0 || width > INT_MAX / height)
		return "invalid alias skin dimensions";
	pixels = (size_t)width * height;
	if ((pixels & 3) || pixels > filesize)
		return "invalid alias skin size";
	posesize = sizeof(daliasframe_t) + (size_t)verts * sizeof(trivertx_t) * (pvtype == PV_QUAKEFORGE ? 2 : 1);

	for (i = 0; i < skins; i++)
	{
		const daliasskintype_t *type = Mod_AliasTake (&cursor, end, 1, sizeof(*type));
		int count = 1;
		if (!type)
			return "truncated alias skin type";
		if (LittleLong(type->type) == ALIAS_SKIN_GROUP)
		{
			const daliasskingroup_t *group = Mod_AliasTake (&cursor, end, 1, sizeof(*group));
			const daliasskininterval_t *intervals;
			if (!group || (count = LittleLong(group->numskins)) < 1)
				return "invalid alias skin group";
			intervals = Mod_AliasTake (&cursor, end, count, sizeof(*intervals));
			if (!intervals)
				return "truncated alias skin intervals";
		}
		else if (LittleLong(type->type) != ALIAS_SKIN_SINGLE)
			return "invalid alias skin type";
		if (!Mod_AliasTake (&cursor, end, count, pixels))
			return "truncated alias skins";
	}
	if (!Mod_AliasTake (&cursor, end, verts, sizeof(stvert_t)))
		return "truncated alias texture coordinates";
	{
		const dtriangle_t *triangles = Mod_AliasTake (&cursor, end, tris, sizeof(*triangles));
		if (!triangles)
			return "truncated alias triangles";
		for (i = 0; i < tris; i++)
			for (j = 0; j < 3; j++)
				if ((unsigned int)LittleLong(triangles[i].vertindex[j]) >= (unsigned int)verts)
					return "invalid alias triangle vertex";
	}
	for (i = 0; i < frames; i++)
	{
		const daliasframetype_t *type = Mod_AliasTake (&cursor, end, 1, sizeof(*type));
		int count = 1;
		if (!type)
			return "truncated alias frame type";
		if (LittleLong(type->type) == ALIAS_GROUP)
		{
			const daliasgroup_t *group = Mod_AliasTake (&cursor, end, 1, sizeof(*group));
			const daliasinterval_t *intervals;
			if (!group || (count = LittleLong(group->numframes)) < 1 || count > MAXALIASFRAMES - poses)
				return "invalid alias frame group";
			intervals = Mod_AliasTake (&cursor, end, count, sizeof(*intervals));
			if (!intervals)
				return "truncated alias frame intervals";
		}
		else if (LittleLong(type->type) != ALIAS_SINGLE)
			return "invalid alias frame type";
		if (count > MAXALIASFRAMES - poses)
			return "too many alias poses";
		if (!Mod_AliasTake (&cursor, end, count, posesize))
			return "truncated alias poses";
		poses += count;
	}
	return NULL;
}

/*
=================
Mod_LoadAliasFrame
=================
*/
static void *Mod_LoadAliasFrame (void * pin, maliasframedesc_t *frame, int pvtype)
{
	trivertx_t		*pinframe;
	int				i;
	daliasframe_t	*pdaliasframe;

	if (posenum >= MAXALIASFRAMES)
		Mod_AliasBadFile ("too many frames (posenum >= MAXALIASFRAMES)");

	pdaliasframe = (daliasframe_t *)pin;

	memcpy (frame->name, pdaliasframe->name, sizeof (frame->name));
	frame->name[sizeof(frame->name) - 1] = 0;
	frame->firstpose = posenum;
	frame->numposes = 1;

	for (i=0 ; i<3 ; i++)
	{
		// these are byte values, so we don't have to worry about
		// endianness
		frame->bboxmin.v[i] = pdaliasframe->bboxmin.v[i];
		frame->bboxmax.v[i] = pdaliasframe->bboxmax.v[i];
	}

	pinframe = (trivertx_t *)(pdaliasframe + 1);

	poseverts_mdl[posenum] = pinframe;
	posenum++;

	pinframe += pheader->numverts*(pvtype==PV_QUAKEFORGE?2:1);

	return (void *)pinframe;
}


/*
=================
Mod_LoadAliasGroup
=================
*/
static void *Mod_LoadAliasGroup (void * pin,  maliasframedesc_t *frame, int pvtype)
{
	daliasgroup_t		*pingroup;
	int					i, numframes;
	daliasinterval_t	*pin_intervals;
	void				*ptemp;

	pingroup = (daliasgroup_t *)pin;

	numframes = LittleLong (pingroup->numframes);

	frame->firstpose = posenum;
	frame->numposes = numframes;

	for (i=0 ; i<3 ; i++)
	{
		// these are byte values, so we don't have to worry about endianness
		frame->bboxmin.v[i] = pingroup->bboxmin.v[i];
		frame->bboxmax.v[i] = pingroup->bboxmax.v[i];
	}

	pin_intervals = (daliasinterval_t *)(pingroup + 1);

	// Only the first interval is used; GL-era models may leave the rest
	// unset. Keep loading such models, but give lerping a usable duration.
	frame->interval = LittleFloat (pin_intervals->interval);
	if (!isfinite(frame->interval) || frame->interval <= 0)
		frame->interval = 0.1f;

	pin_intervals += numframes;

	ptemp = (void *)pin_intervals;

	for (i=0 ; i<numframes ; i++)
	{
		if (posenum >= MAXALIASFRAMES) Mod_AliasBadFile ("too many frames (posenum >= MAXALIASFRAMES)");

		// groups have no name of their own; like FTE, use the first pose's
		// so frameforname/frametoname work on grouped animations.
		if (i == 0)
		{
			memcpy (frame->name, ((daliasframe_t *)ptemp)->name, sizeof (frame->name));
			frame->name[sizeof(frame->name) - 1] = 0;
		}

		poseverts_mdl[posenum] = (trivertx_t *)((daliasframe_t *)ptemp + 1);
		posenum++;

		ptemp = (trivertx_t *)((daliasframe_t *)ptemp + 1) + pheader->numverts*(pvtype==PV_QUAKEFORGE?2:1);
	}

	return ptemp;
}

/*
===============
Mod_LoadAllSkins
===============
*/
static void *Mod_LoadAllSkins (int numskins, daliasskintype_t *pskintype)
{
	int			i, j, k, size, groupskins;
	char			name[MAX_QPATH];
	byte			*texels;
	daliasskingroup_t	*pinskingroup;
	daliasskininterval_t	*pinskinintervals;
	char			fbr_mask_name[MAX_QPATH]; //johnfitz -- added for fullbright support
	src_offset_t		offset; //johnfitz
	unsigned int		texflags = TEXPREF_PAD;
	const unsigned int	strict = Mod_TextureStrictFlag (loadmodel);
	const unsigned int	min_path_id = Mod_TextureMinPathID (loadmodel);

	if (numskins < 1 || numskins > MAX_SKINS)
		Mod_AliasBadFile (va("invalid number of skins (%d)", numskins));

	size = pheader->skinwidth * pheader->skinheight;

	if (loadmodel->flags & MF_HOLEY)
		texflags |= TEXPREF_ALPHA;

	// alias skins need to floodfill both on initial load and following a vid_restart
	texflags |= TEXPREF_FLOODFILL;

	if (isDedicated)
	{
		for (i=0 ; i<numskins ; i++)
		{
			if (LittleLong (pskintype->type) == ALIAS_SKIN_SINGLE)
			{
				pskintype = (daliasskintype_t *)((byte *)(pskintype+1) + size);
			}
			else
			{
				pskintype++;
				pinskingroup = (daliasskingroup_t *)pskintype;
				groupskins = LittleLong (pinskingroup->numskins);
				pinskinintervals = (daliasskininterval_t *)(pinskingroup + 1);
				pskintype = (daliasskintype_t *)((byte *)(pinskinintervals + groupskins) + (size_t)groupskins * size);
			}
		}
		return (void *)pskintype;
	}

	for (i=0 ; i<numskins ; i++)
	{
		if (LittleLong (pskintype->type) == ALIAS_SKIN_SINGLE)
		{
			// save 8 bit texels for the player model to remap
			texels = (byte *) Hunk_AllocName(size, loadname);
			pheader->texels[i] = texels - (byte *)pheader;
			memcpy (texels, (byte *)(pskintype + 1), size);

			//spike - external model textures with dp naming -- eg progs/foo.mdl_0.tga
			//always use the alpha channel for external images. gpus prefer aligned data anyway.
			int mark = Hunk_LowMark ();
			char filename[MAX_QPATH];
			char filename2[MAX_QPATH];
			byte *data;
			int fwidth=0, fheight=0;
			qboolean malloced=false;
			enum srcformat fmt = SRC_RGBA;
			q_snprintf (filename, sizeof(filename), "%s_%i", loadmodel->name, i);
			if (gl_load24bit.value == 2) // woods #load24bit2
				data = /*!gl_load24bit.value ? NULL : */Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &fmt, &malloced);
			else
				data = !gl_load24bit.value ? NULL : Image_LoadImageFrom (filename, min_path_id, &fwidth, &fheight, &fmt, &malloced);
			//now load whatever we found
			if (data) //load external image
			{
				pheader->textures[i][0].base = TexMgr_LoadImage (loadmodel, filename, fwidth, fheight,
					fmt, data, filename, 0, TEXPREF_ALPHA|texflags|TEXPREF_MIPMAP|strict );

				if (malloced)
					free(data);
				Hunk_FreeToLowMark (mark);

				q_snprintf (filename2, sizeof(filename2), "%s_pants", filename);
				pheader->textures[i][0].lower = TexMgr_LoadImage(loadmodel, filename2, fwidth, fheight, SRC_EXTERNAL, NULL, filename2, 0, TEXPREF_ALLOWMISSING|TEXPREF_MIPMAP|strict);

				q_snprintf (filename2, sizeof(filename2), "%s_shirt", filename);
				pheader->textures[i][0].upper = TexMgr_LoadImage(loadmodel, filename2, fwidth, fheight, SRC_EXTERNAL, NULL, filename2, 0, TEXPREF_ALLOWMISSING|TEXPREF_MIPMAP|strict);

				//now try to load glow/luma image from the same place
				q_snprintf (filename2, sizeof(filename2), "%s_glow", filename);
				data = (!gl_load24bit.value || gl_load24bit.value == 2) ?NULL:Image_LoadImageFrom (filename2, min_path_id, &fwidth, &fheight, &fmt, &malloced); // woods #load24bit2
				if (!data)
				{
					q_snprintf (filename2, sizeof(filename2), "%s_luma", filename);
					data = (!gl_load24bit.value || gl_load24bit.value == 2) ?NULL:Image_LoadImageFrom (filename2, min_path_id, &fwidth, &fheight, &fmt, &malloced); // woods #load24bit2
				}

				if (data)
					pheader->textures[i][0].luma = TexMgr_LoadImage (loadmodel, filename2, fwidth, fheight,
						fmt, data, filename2, 0, TEXPREF_ALPHA|texflags|TEXPREF_MIPMAP|strict );
				else
					pheader->textures[i][0].luma = NULL;

				if (malloced)
					free(data);
				Hunk_FreeToLowMark (mark);
			}
			else
			{
				//johnfitz -- rewritten
				q_snprintf (name, sizeof(name), "%s:frame%i", loadmodel->name, i);
				offset = (src_offset_t)(pskintype+1) - (src_offset_t)mod_base;
				if (Mod_CheckFullbrights ((byte *)(pskintype+1), size))
				{
					pheader->textures[i][0].base = TexMgr_LoadImage (loadmodel, name, pheader->skinwidth, pheader->skinheight,
						SRC_INDEXED, (byte *)(pskintype+1), loadmodel->name, offset, texflags | TEXPREF_NOBRIGHT);
					q_snprintf (fbr_mask_name, sizeof(fbr_mask_name), "%s:frame%i_glow", loadmodel->name, i);
					pheader->textures[i][0].luma = TexMgr_LoadImage (loadmodel, fbr_mask_name, pheader->skinwidth, pheader->skinheight,
						SRC_INDEXED, (byte *)(pskintype+1), loadmodel->name, offset, texflags | TEXPREF_FULLBRIGHT);
				}
				else
				{
					pheader->textures[i][0].base = TexMgr_LoadImage (loadmodel, name, pheader->skinwidth, pheader->skinheight,
						SRC_INDEXED, (byte *)(pskintype+1), loadmodel->name, offset, texflags);
					pheader->textures[i][0].luma = NULL;
				}

				pheader->textures[i][0].upper = NULL;
				pheader->textures[i][0].lower = NULL;
			}

			pheader->textures[i][3] = pheader->textures[i][2] = pheader->textures[i][1] = pheader->textures[i][0];
			//johnfitz

			pskintype = (daliasskintype_t *)((byte *)(pskintype+1) + size);
		}
		else
		{
			// animating skin group.  yuck.
			pskintype++;
			pinskingroup = (daliasskingroup_t *)pskintype;
			groupskins = LittleLong (pinskingroup->numskins);
			pinskinintervals = (daliasskininterval_t *)(pinskingroup + 1);

			pskintype = (daliasskintype_t *)(pinskinintervals + groupskins);

			// Recoloring retains skin 0 even when slot 0 is replaced later.
			texels = (byte *) Hunk_AllocName(size, loadname);
			pheader->texels[i] = texels - (byte *)pheader;
			memcpy (texels, (byte *)pskintype, size);

			// Only the final skin assigned to each j&3 slot can be drawn.
			j = groupskins > 4 ? groupskins - 4 : 0;
			pskintype = (daliasskintype_t *)((byte *)pskintype + (size_t)j * size);
			for ( ; j<groupskins ; j++)
			{
				//johnfitz -- rewritten
				q_snprintf (name, sizeof(name), "%s:frame%i_%i", loadmodel->name, i,j);
				offset = (src_offset_t)(pskintype) - (src_offset_t)mod_base; //johnfitz
				if (Mod_CheckFullbrights ((byte *)(pskintype), size))
				{
					pheader->textures[i][j&3].base = TexMgr_LoadImage (loadmodel, name, pheader->skinwidth, pheader->skinheight,
						SRC_INDEXED, (byte *)(pskintype), loadmodel->name, offset, texflags | TEXPREF_NOBRIGHT);
					q_snprintf (fbr_mask_name, sizeof(fbr_mask_name), "%s:frame%i_%i_glow", loadmodel->name, i,j);
					pheader->textures[i][j&3].luma = TexMgr_LoadImage (loadmodel, fbr_mask_name, pheader->skinwidth, pheader->skinheight,
						SRC_INDEXED, (byte *)(pskintype), loadmodel->name, offset, texflags | TEXPREF_FULLBRIGHT);
				}
				else
				{
					pheader->textures[i][j&3].base = TexMgr_LoadImage (loadmodel, name, pheader->skinwidth, pheader->skinheight,
						SRC_INDEXED, (byte *)(pskintype), loadmodel->name, offset, texflags);
					pheader->textures[i][j&3].luma = NULL;
				}
				//johnfitz
				pheader->textures[i][j&3].upper = NULL;
				pheader->textures[i][j&3].lower = NULL;

				pskintype = (daliasskintype_t *)((byte *)(pskintype) + size);
			}
			k = j;
			for (/**/; j < 4; j++)
				pheader->textures[i][j&3] = pheader->textures[i][j - k];
		}
	}

	return (void *)pskintype;
}

//=========================================================================

/*
=================
Mod_CalcAliasBounds -- johnfitz -- calculate bounds of alias model for nonrotated, yawrotated, and fullrotated cases
=================
*/
void Mod_CalcAliasBounds (aliashdr_t *a)
{
	int			i,j,k;
	float		dist, yawradius, radius;
	vec3_t		v;

	//clear out all data
	for (i=0; i<3;i++)
	{
		loadmodel->mins[i] = loadmodel->ymins[i] = loadmodel->rmins[i] = FLT_MAX;
		loadmodel->maxs[i] = loadmodel->ymaxs[i] = loadmodel->rmaxs[i] = -FLT_MAX;
	}
	radius = yawradius = 0;

	for (;;)
	{
		if (a->nummorphposes && a->numverts)
		{
			switch(a->poseverttype)
			{
			case PV_QUAKE1:
				//process verts
				for (i=0 ; i<a->nummorphposes; i++)
					for (j=0; j<a->numverts; j++)
					{
						for (k=0; k<3;k++)
							v[k] = poseverts_mdl[i][j].v[k] * pheader->scale[k] + pheader->scale_origin[k];

						for (k=0; k<3;k++)
						{
							loadmodel->mins[k] = q_min(loadmodel->mins[k], v[k]);
							loadmodel->maxs[k] = q_max(loadmodel->maxs[k], v[k]);
						}
						dist = v[0] * v[0] + v[1] * v[1];
						if (yawradius < dist)
							yawradius = dist;
						dist += v[2] * v[2];
						if (radius < dist)
							radius = dist;
					}
				break;
			case PV_QUAKEFORGE:
				//process verts
				for (i=0 ; i<a->nummorphposes; i++)
					for (j=0; j<a->numverts; j++)
					{
						for (k=0; k<3;k++)
							v[k] = (poseverts_mdl[i][j].v[k] * pheader->scale[k]) + (poseverts_mdl[i][j+a->numverts].v[k] * pheader->scale[k]/256.f) + (pheader->scale_origin[k]);

						for (k=0; k<3;k++)
						{
							loadmodel->mins[k] = q_min(loadmodel->mins[k], v[k]);
							loadmodel->maxs[k] = q_max(loadmodel->maxs[k], v[k]);
						}
						dist = v[0] * v[0] + v[1] * v[1];
						if (yawradius < dist)
							yawradius = dist;
						dist += v[2] * v[2];
						if (radius < dist)
							radius = dist;
					}
				break;
			case PV_QUAKE3:
				//process verts
				for (i=0 ; i<a->nummorphposes; i++)
				{
					md3XyzNormal_t *pv = (md3XyzNormal_t *)((byte*)a+a->vertexes) + i*a->numverts;
					for (j=0; j<a->numverts; j++)
					{
						for (k=0; k<3;k++)
							v[k] = pv[j].xyz[k] * 1/64.0;

						for (k=0; k<3;k++)
						{
							loadmodel->mins[k] = q_min(loadmodel->mins[k], v[k]);
							loadmodel->maxs[k] = q_max(loadmodel->maxs[k], v[k]);
						}
						dist = v[0] * v[0] + v[1] * v[1];
						if (yawradius < dist)
							yawradius = dist;
						dist += v[2] * v[2];
						if (radius < dist)
							radius = dist;
					}
				}
				break;
			case PV_IQM:
				//process verts
				for (i=0 ; i<a->nummorphposes; i++)
				{
					const iqmvert_t *pv = (const iqmvert_t *)((byte*)a+a->vertexes) + i*a->numverts;
					for (j=0; j<a->numverts; j++)
					{
						for (k=0; k<3;k++)
							v[k] = pv[j].xyz[k];

						for (k=0; k<3;k++)
						{
							loadmodel->mins[k] = q_min(loadmodel->mins[k], v[k]);
							loadmodel->maxs[k] = q_max(loadmodel->maxs[k], v[k]);
						}
						dist = v[0] * v[0] + v[1] * v[1];
						if (yawradius < dist)
							yawradius = dist;
						dist += v[2] * v[2];
						if (radius < dist)
							radius = dist;
					}
				}
				break;
			}
		}

		if (!a->nextsurface)
			break;
		a = (aliashdr_t*)((byte*)a + a->nextsurface);
	}

	//dodgy model that lacks any frames or verts
	for (i=0; i<3;i++)
	{
		if (loadmodel->mins[i] > loadmodel->maxs[i])
		{	//set sizes to 0 if its invalid.
			loadmodel->mins[i] = 0;
			loadmodel->maxs[i] = 0;
		}
	}

	//rbounds will be used when entity has nonzero pitch or roll
	radius = sqrt(radius);
	loadmodel->rmins[0] = loadmodel->rmins[1] = loadmodel->rmins[2] = -radius;
	loadmodel->rmaxs[0] = loadmodel->rmaxs[1] = loadmodel->rmaxs[2] = radius;

	//ybounds will be used when entity has nonzero yaw
	yawradius = sqrt(yawradius);
	loadmodel->ymins[0] = loadmodel->ymins[1] = -yawradius;
	loadmodel->ymaxs[0] = loadmodel->ymaxs[1] = yawradius;
	loadmodel->ymins[2] = loadmodel->mins[2];
	loadmodel->ymaxs[2] = loadmodel->maxs[2];
}

qboolean // woods #obmodelslist remove static
nameInList(const char *list, const char *name)
{
	const char *s;
	char tmp[MAX_QPATH];
	int i;

	s = list;

	while (*s)
	{
		// make a copy until the next comma or end of string
		i = 0;
		while (*s && *s != ',')
		{
			if (i < MAX_QPATH - 1)
				tmp[i++] = *s;
			s++;
		}
		tmp[i] = '\0';
		//compare it to the model name
		if (!strcmp(name, tmp))
		{
			return true;
		}
		//search forwards to the next comma or end of string
		while (*s && *s == ',')
			s++;
	}
	return false;
}

/*
=================
Mod_SetExtraFlags -- johnfitz -- set up extra flags that aren't in the mdl
=================
*/
void Mod_SetExtraFlags (qmodel_t *mod)
{
	extern cvar_t r_nolerp_list, r_noshadow_list;
	extern cvar_t r_model_light_desat_list, r_nooutline_list; // woods #desat #routline

	if (!mod)
		return;

	mod->flags &= (0xFF | MF_HOLEY | MOD_HDRLIGHTING | MOD_ALPHASKIN); //only preserve first byte, plus flags set by the loaders

	if (mod->type == mod_alias)
	{
		// nolerp flag
		if (nameInList(r_nolerp_list.string, mod->name))
			mod->flags |= MOD_NOLERP;

		// noshadow flag
		if (nameInList(r_noshadow_list.string, mod->name))
			mod->flags |= MOD_NOSHADOW;

		// list memberships the render loop would otherwise re-parse per frame
		if (nameInList(r_model_light_desat_list.string, mod->name)) // woods #desat
			mod->flags |= MOD_DESATLISTED;
		if (nameInList(r_nooutline_list.string, mod->name)) // woods #routline
			mod->flags |= MOD_NOOUTLINE;

		// fullbright hack (TODO: make this a cvar list)
		if (!strcmp (mod->name, "progs/flame2.mdl") ||
			!strcmp (mod->name, "progs/flame.mdl") ||
			!strcmp (mod->name, "progs/boss.mdl"))
		{
			mod->flags |= MOD_FBRIGHTHACK;
		}
	}

	if (mod->type == mod_brush) // woods #shadow
	{
		if (nameInList(r_noshadow_list.string, mod->name))
			mod->flags |= MOD_NOSHADOW;
	}

#ifdef PSET_SCRIPT
	PScript_UpdateModelEffects(mod);
#endif
}

/*
=================
Mod_LoadAliasModel
=================
*/
static void Mod_LoadAliasModel (qmodel_t *mod, void *buffer, int pvtype)
{
	int					i, j;
	mdl_t				*pinmodel;
	stvert_t			*pinstverts;
	dtriangle_t			*pintriangles;
	int					numframes;
	int					size;
	daliasframetype_t	*pframetype;
	daliasskintype_t	*pskintype;
	int					start, end, total;

	const char *invalid;

	start = Hunk_LowMark ();
	invalid = Mod_ValidateAliasModel ((const byte *)buffer, (size_t)com_filesize, pvtype);
	if (invalid)
	{
		Con_Warning ("%s: %s\n", mod->name, invalid);
		mod->type = mod_ext_invalid;
		return;
	}

	// The preflight has checked the header and every variable-length record.
	pinmodel = (mdl_t *)buffer;
	mod_base = (byte *)buffer; //johnfitz
	numframes = LittleLong (pinmodel->numframes);

//
// allocate space for a working header, plus all the data except the frames,
// skin and group info
//
	if ((size_t)(numframes - 1) > ((size_t)INT_MAX - sizeof(aliashdr_t)) / sizeof(pheader->frames[0]))
		Sys_Error ("Mod_LoadAliasModel: header too large");
	size	= sizeof(aliashdr_t) +
		 (numframes - 1) * sizeof (pheader->frames[0]);
	pheader = (aliashdr_t *) Hunk_AllocName (size, loadname);

	mod->flags = LittleLong (pinmodel->flags);

//
// endian-adjust and copy the data, starting with the alias model header
//
	pheader->boundingradius = LittleFloat (pinmodel->boundingradius);
	pheader->numskins = LittleLong (pinmodel->numskins);
	pheader->skinwidth = LittleLong (pinmodel->skinwidth);
	pheader->skinheight = LittleLong (pinmodel->skinheight);

	if (pheader->skinheight > MAX_LBM_HEIGHT)
		Con_DWarning ("model %s has a skin taller than %d\n", mod->name,
				   MAX_LBM_HEIGHT);	//Spike -- this was always a bogus error in gl renderers. its width*height that really matters.

	pheader->numverts = LittleLong (pinmodel->numverts);

	if (pheader->numverts <= 0)
	{
		Con_Warning ("model %s has no vertices\n", mod->name);
		mod->type = mod_ext_invalid;
		Hunk_FreeToLowMark (start);
		return;
	}
	if (pheader->numverts > MAXALIASVERTS)
	{	//Spike -- made this more tollerant. its still an error of course.
		Con_Warning("model %s has too many vertices (%i > %i)\n", mod->name, pheader->numverts, MAXALIASVERTS);
		mod->type = mod_ext_invalid;
		Hunk_FreeToLowMark (start);
		return;
	}
	if (pheader->numverts > VANILLA_MAXALIASVERTS)
		Con_DWarning("model %s exceeds standard vertex limit (%i > %i)\n", mod->name, pheader->numverts, VANILLA_MAXALIASVERTS);

	pheader->numtris = LittleLong (pinmodel->numtris);

	if (pheader->numtris <= 0)
	{
		Con_Warning ("model %s has no triangles\n", mod->name);
		mod->type = mod_ext_invalid;
		Hunk_FreeToLowMark (start);
		return;
	}
	if ((size_t)pheader->numtris > (size_t)INT_MAX / 3)
	{
		Con_Warning("model %s has too many triangles (%i)\n", mod->name, pheader->numtris);
		mod->type = mod_ext_invalid;
		Hunk_FreeToLowMark (start);
		return;
	}
	if (!isDedicated && pheader->numtris > max_triangles)
	{
		mtriangle_t *n = malloc(sizeof(*triangles) * pheader->numtris);
		if (n)
		{
			free(triangles);
			triangles = n;
			max_triangles = pheader->numtris;
		}
		else
		{
			max_triangles = 0;
			//Spike -- added this check, because I'm segfaulting out.
			Con_Warning("model %s has too many triangles (%i)\n", mod->name, pheader->numtris);
			mod->type = mod_ext_invalid;
			Hunk_FreeToLowMark (start);
			return;
		}
	}

	pheader->numframes = numframes;

	pheader->size = LittleFloat (pinmodel->size) * ALIAS_BASE_SIZE_RATIO;
	mod->synctype = (synctype_t) LittleLong (pinmodel->synctype);
	mod->numframes = pheader->numframes;

	for (i=0 ; i<3 ; i++)
	{
		pheader->scale[i] = LittleFloat (pinmodel->scale[i]);
		pheader->scale_origin[i] = LittleFloat (pinmodel->scale_origin[i]);
		pheader->eyeposition[i] = LittleFloat (pinmodel->eyeposition[i]);
	}

//
// load the skins
//
	pskintype = (daliasskintype_t *)&pinmodel[1];
	pskintype = (daliasskintype_t *) Mod_LoadAllSkins (pheader->numskins, pskintype);

//
// load base s and t vertices and triangle lists (render-only; validation already ran)
//
	pinstverts = (stvert_t *)pskintype;
	pintriangles = (dtriangle_t *)&pinstverts[pheader->numverts];

	if (!isDedicated)
	{
		for (i=0 ; i<pheader->numverts ; i++)
		{
			stverts[i].onseam = LittleLong (pinstverts[i].onseam);	//should only be 0 or ALIAS_ONSEAM. other values (particuarly 1) is a model bug and will be treated as ALIAS_ONSEAM in this implementation.
			stverts[i].s = LittleLong (pinstverts[i].s);
			stverts[i].t = LittleLong (pinstverts[i].t);
		}

		for (i=0 ; i<pheader->numtris ; i++)
		{
			triangles[i].facesfront = LittleLong (pintriangles[i].facesfront);

			for (j=0 ; j<3 ; j++)
			{
				triangles[i].vertindex[j] =
						LittleLong (pintriangles[i].vertindex[j]);
			}
		}
	}

//
// load the frames
//
	posenum = 0;
	pframetype = (daliasframetype_t *)&pintriangles[pheader->numtris];

	for (i=0 ; i<numframes ; i++)
	{
		aliasframetype_t	frametype;
		frametype = (aliasframetype_t) LittleLong (pframetype->type);
		if (frametype == ALIAS_SINGLE)
			pframetype = (daliasframetype_t *) Mod_LoadAliasFrame (pframetype + 1, &pheader->frames[i], pvtype);
		else
			pframetype = (daliasframetype_t *) Mod_LoadAliasGroup (pframetype + 1, &pheader->frames[i], pvtype);
	}

	pheader->nummorphposes = posenum;
	pheader->poseverttype = pvtype;	//it would be safe to always store PV_QUAKE1 here if you wanted to drop the low-order data.

	mod->type = mod_alias;

	Mod_CalcAliasBounds (pheader); //johnfitz

	//Spike: for setmodel compat with vanilla
	mod->clipmins[0] = mod->clipmins[1] = mod->clipmins[2] = -16;
	mod->clipmaxs[0] = mod->clipmaxs[1] = mod->clipmaxs[2] = 16;

	//
	// build the draw lists
	//
	if (!isDedicated)
		GL_MakeAliasModelDisplayLists (mod, pheader);

//
// move the complete, relocatable alias model to the cache
//
	end = Hunk_LowMark ();

	// hunk segments may not be contiguous in memory; alias models rely on
	// pheader + offset addressing, so refuse the load before anything walks
	// those offsets.
	if (!Hunk_IsContiguous (start, end))
		Sys_Error ("Mod_LoadAliasModel: %s spans multiple hunk segments (try a larger -heapsize)", mod->name);
	total = Hunk_PayloadSize (pheader, start, end);

	GLMesh_LoadVertexBuffer (mod, pheader);

	Cache_Alloc (&mod->cache, total, loadname, mod);
	if (!mod->cache.data)
	{
		Hunk_FreeToLowMark (start);
		return;
	}
	memcpy (mod->cache.data, pheader, total);

	Hunk_FreeToLowMark (start);
}

//=============================================================================

//sanity caps on the file-supplied header values. these keep every later
//computation (pixel run sizes, origin arithmetic, allocation sizes, legacy
//texture indices) inside an int by construction rather than by
//argument, and reject the wild values a corrupt/hostile header can hand us.
#define SPRITE_MAX_DIM		16384
#define SPRITE_MAX_ORIGIN	(1<<20)
#define SPRITE_MAX_FRAMES	8192
#define SPRITE_LEGACY_GROUP_STRIDE	100

/*
=================
Mod_ValidateSpriteFrame -- woods #spriteharden

Checks that one dspriteframe_t and its pixel payload lie entirely inside the
file. Returns the position just past the frame, or NULL if it does not.
=================
*/
static const byte *Mod_ValidateSpriteFrame (const byte *pos, const byte *end, size_t pixelbytes, const char *name)
{
	const dspriteframe_t	*pinframe;
	int						width, height, org0, org1;
	size_t					datasize;

	if ((size_t)(end - pos) < sizeof(dspriteframe_t))
	{
		Con_Warning ("%s: truncated sprite frame header\n", name);
		return NULL;
	}

	pinframe = (const dspriteframe_t *)pos;
	width = LittleLong (pinframe->width);
	height = LittleLong (pinframe->height);

	if (width <= 0 || height <= 0 || width > SPRITE_MAX_DIM || height > SPRITE_MAX_DIM)
	{
		Con_Warning ("%s: bad sprite frame size %dx%d\n", name, width, height);
		return NULL;
	}

	//the loader turns these into quad corners (origin[1]-height, width+origin[0]).
	//unbounded file values would overflow that arithmetic before it ever reaches a
	//float, so bound them here
	org0 = LittleLong (pinframe->origin[0]);
	org1 = LittleLong (pinframe->origin[1]);
	if (org0 < -SPRITE_MAX_ORIGIN || org0 > SPRITE_MAX_ORIGIN ||
		org1 < -SPRITE_MAX_ORIGIN || org1 > SPRITE_MAX_ORIGIN)
	{
		Con_Warning ("%s: bad sprite frame origin %d,%d\n", name, org0, org1);
		return NULL;
	}

	pos += sizeof(dspriteframe_t);
	datasize = (size_t)width * (size_t)height * pixelbytes;	//cannot overflow: capped well under 2^31 above
	if (datasize > (size_t)(end - pos))
	{
		Con_Warning ("%s: truncated sprite frame data\n", name);
		return NULL;
	}

	return pos + datasize;
}

/*
=================
Mod_ValidateSpriteGroup -- woods #spriteharden

As above for a group (or angled) frame: header, interval table, then the
subframes. totalframes caps the number of pixel-bearing frames across the whole
model, not merely within each group.
=================
*/
static const byte *Mod_ValidateSpriteGroup (const byte *pos, const byte *end, size_t pixelbytes,
	const char *name, int *totalframes)
{
	const dspritegroup_t	*pingroup;
	int						i, numframes;
	float					interval, prevtime;

	if ((size_t)(end - pos) < sizeof(dspritegroup_t))
	{
		Con_Warning ("%s: truncated sprite group header\n", name);
		return NULL;
	}

	pingroup = (const dspritegroup_t *)pos;
	numframes = LittleLong (pingroup->numframes);
	pos += sizeof(dspritegroup_t);

	if (numframes < 1 || numframes > SPRITE_MAX_FRAMES)
	{
		Con_Warning ("%s: invalid sprite group frame count %d\n", name, numframes);
		return NULL;
	}

	if (numframes > SPRITE_MAX_FRAMES - *totalframes)
	{
		Con_Warning ("%s: too many total sprite frames\n", name);
		return NULL;
	}
	*totalframes += numframes;

	//explicit guards on what the load pass will allocate. the frame cap above
	//already makes these unreachable, but Hunk_AllocName takes an int and we would
	//rather reject here than depend on that reasoning holding
	if ((size_t)(numframes - 1) > ((size_t)INT_MAX - sizeof(mspritegroup_t)) / sizeof(mspriteframe_t *) ||
		(size_t)numframes > (size_t)INT_MAX / sizeof(float))
	{
		Con_Warning ("%s: sprite group too large\n", name);
		return NULL;
	}

	//division, not multiplication, so a huge numframes cannot overflow the compare
	if ((size_t)numframes > (size_t)(end - pos) / sizeof(dspriteinterval_t))
	{
		Con_Warning ("%s: truncated sprite group intervals\n", name);
		return NULL;
	}

	for (i = 0, prevtime = 0 ; i < numframes ; i++)
	{
		interval = LittleFloat (((const dspriteinterval_t *)pos)->interval);
		if (!isfinite (interval) || interval <= 0.0f)
		{
			Con_Warning ("%s: bad sprite group interval\n", name);
			return NULL;
		}
		//the loader accumulates these into timestamps, so the running total has to
		//stay finite too, not just each step
		prevtime += interval;
		if (!isfinite (prevtime))
		{
			Con_Warning ("%s: sprite group animation length overflows\n", name);
			return NULL;
		}
		pos += sizeof(dspriteinterval_t);
	}

	for (i = 0 ; i < numframes ; i++)
	{
		pos = Mod_ValidateSpriteFrame (pos, end, pixelbytes, name);
		if (!pos)
			return NULL;
	}

	return pos;
}

/*
=================
Mod_ValidateSpriteModel -- woods #spriteharden

Full structural pass over the frame list before allocating or uploading the
model. Also counts the frames claiming each legacy replacement filename.
=================
*/
static qboolean Mod_ValidateSpriteModel (const byte *buffer, size_t filesize, size_t pixelbytes,
	int numframes, const char *name, byte *legacy_uses)
{
	const byte	*pos = buffer + sizeof(dsprite_t);
	const byte	*end = buffer + filesize;
	int			i, totalframes = 0;

	for (i = 0 ; i < numframes ; i++)
	{
		int frametype, firstframe = totalframes;

		if ((size_t)(end - pos) < sizeof(dspriteframetype_t))
		{
			Con_Warning ("%s: truncated sprite frame type\n", name);
			return false;
		}
		frametype = LittleLong (((const dspriteframetype_t *)pos)->type);
		pos += sizeof(dspriteframetype_t);

		switch (frametype)
		{
		case SPR_SINGLE:
			if (totalframes == SPRITE_MAX_FRAMES)
			{
				Con_Warning ("%s: too many total sprite frames\n", name);
				return false;
			}
			totalframes++;
			pos = Mod_ValidateSpriteFrame (pos, end, pixelbytes, name);
			legacy_uses[i]++;
			break;
		case SPR_GROUP:
		case SPR_ANGLED:
			pos = Mod_ValidateSpriteGroup (pos, end, pixelbytes, name, &totalframes);
			if (pos)
			{
				int j;
				// Group starts are 100 apart, so even at the frame cap a
				// legacy index can be claimed by fewer than 256 frames.
				for (j = 0; j < totalframes - firstframe; j++)
					legacy_uses[i * SPRITE_LEGACY_GROUP_STRIDE + j]++;
			}
			break;
		default:
			Con_Warning ("%s: unknown sprite frame type %d\n", name, frametype);
			return false;
		}

		if (!pos)
			return false;
	}

	return true;
}

/*
=================
Mod_LoadSpriteFrame

Structure has already been validated by Mod_ValidateSpriteModel, so this only
does the loading. maxradius accumulates the worst-case corner distance for the
model bounds.
=================
*/
static void Mod_UploadSpriteFrame (mspriteframe_t *pspriteframe, byte *pixels)
{
	int width = pspriteframe->width, height = pspriteframe->height;
	int framenum = pspriteframe->source_framenum;
	int subframe = pspriteframe->source_subframe;
	int legacy_framenum = pspriteframe->source_legacy_framenum;
	enum srcformat fmt = pspriteframe->source_format, rfmt = SRC_RGBA;
	char name[MAX_QPATH];
	src_offset_t offset;
	byte *data = NULL;
	qboolean malloced = false;
	int fwidth = 0, fheight = 0, hunkmark;
	const unsigned int strict = Mod_TextureStrictFlag (loadmodel);
	const unsigned int min_path_id = Mod_TextureMinPathID (loadmodel);
	//johnfitz -- image might be padded
	pspriteframe->smax = (float)width/(float)TexMgr_PadConditional(width);
	pspriteframe->tmax = (float)height/(float)TexMgr_PadConditional(height);
	//johnfitz

	if (isDedicated)
	{
		pspriteframe->gltexture = NULL;
		return;
	}

	if (gl_load24bit.value) // woods #extsprites
	{
		hunkmark = Hunk_LowMark();

		// FTE names grouped and angled frames by both indices. Keep
		// the old flattened name when only one frame can claim it.
		if (subframe >= 0 &&
			(size_t)q_snprintf (name, sizeof(name), "%s_%i_%i", loadmodel->name, framenum, subframe) < sizeof(name))
			data = Image_LoadImageFrom (name, min_path_id, &fwidth, &fheight, &rfmt, &malloced);
		if (!data && legacy_framenum >= 0 &&
			(size_t)q_snprintf (name, sizeof(name), "%s_%i", loadmodel->name, legacy_framenum) < sizeof(name))
			data = Image_LoadImageFrom (name, min_path_id, &fwidth, &fheight, &rfmt, &malloced);

		if (data)
		{
			pspriteframe->gltexture =
				TexMgr_LoadImage(loadmodel, name, fwidth, fheight, rfmt,
					data, name, 0, TEXPREF_PAD | TEXPREF_NOPICMIP | TEXPREF_LINEAR | TEXPREF_ALPHA | strict);

			//the replacement can be any resolution, so the padded texcoords must come
			//from what we actually uploaded, not from the 8bit original. only matters
			//where padding kicks in, but it is wrong either way. #spriteharden
			pspriteframe->smax = (float)fwidth/(float)TexMgr_PadConditional(fwidth);
			pspriteframe->tmax = (float)fheight/(float)TexMgr_PadConditional(fheight);

			if (malloced)
				free(data);
			Hunk_FreeToLowMark(hunkmark);

			return;
		}
		Hunk_FreeToLowMark(hunkmark);
	}

	if (subframe >= 0)
		q_snprintf (name, sizeof(name), "%s:frame%i_%i", loadmodel->name, framenum, subframe);
	else
		q_snprintf (name, sizeof(name), "%s:frame%i", loadmodel->name, framenum);
	offset = pspriteframe->source_offset;
	pspriteframe->gltexture =
		TexMgr_LoadImage (loadmodel, name, width, height, fmt,
				  pixels, loadmodel->name, offset,
				  TEXPREF_PAD | TEXPREF_ALPHA | TEXPREF_NOPICMIP); //johnfitz -- TexMgr

}

static void *Mod_LoadSpriteFrame (void *pin, mspriteframe_t **ppframe, int framenum, int subframe,
	int legacy_framenum, enum srcformat fmt, float *maxradius)
{
	dspriteframe_t		*pinframe;
	mspriteframe_t		*pspriteframe;
	int					width, height, size, origin[2];

	pinframe = (dspriteframe_t *)pin;

	width = LittleLong (pinframe->width);
	height = LittleLong (pinframe->height);
	size = width * height;
	if (fmt == SRC_RGBA)
		size *= 4;

	pspriteframe = (mspriteframe_t *) Hunk_AllocName (sizeof (mspriteframe_t),loadname);
	*ppframe = pspriteframe;

	pspriteframe->width = width;
	pspriteframe->height = height;
	origin[0] = LittleLong (pinframe->origin[0]);
	origin[1] = LittleLong (pinframe->origin[1]);

	//in float: these are float fields anyway, and integer origins from the file
	//must not be able to overflow the subtraction/addition on the way there
	pspriteframe->up = (float)origin[1];
	pspriteframe->down = (float)origin[1] - (float)height;
	pspriteframe->left = (float)origin[0];
	pspriteframe->right = (float)width + (float)origin[0];

	//woods -- track the farthest quad corner from the entity origin. frame origins
	//are routinely asymmetric, so this is what the model bounds have to be built
	//from rather than the header's width/height. #spriteharden
	{
		float horiz = q_max (fabs(pspriteframe->left), fabs(pspriteframe->right));
		float vert  = q_max (fabs(pspriteframe->up), fabs(pspriteframe->down));
		float radius = sqrt (horiz*horiz + vert*vert);

		if (radius > *maxradius)
			*maxradius = radius;
	}

	pspriteframe->source_offset = (uintptr_t)(pinframe+1) - (uintptr_t)mod_base;
	pspriteframe->source_format = fmt;
	pspriteframe->source_framenum = framenum;
	pspriteframe->source_subframe = subframe;
	pspriteframe->source_legacy_framenum = legacy_framenum;
	Mod_UploadSpriteFrame (pspriteframe, (byte *)(pinframe + 1));
	return (void *)((byte *)pinframe + sizeof(dspriteframe_t) + size);
}


/*
=================
Mod_LoadSpriteGroup
=================
*/
static void *Mod_LoadSpriteGroup (void *pin, mspriteframe_t **ppframe, int framenum,
	const byte *legacy_uses, enum srcformat fmt, float *maxradius)
{
	dspritegroup_t		*pingroup;
	mspritegroup_t		*pspritegroup;
	int					i, numframes;
	dspriteinterval_t	*pin_intervals;
	float				*poutintervals;
	void				*ptemp;
	float				prevtime;

	pingroup = (dspritegroup_t *)pin;

	//Mod_ValidateSpriteGroup has already vetted numframes against SPRITE_MAX_FRAMES
	//and the allocation guards, the interval table and every subframe, so nothing
	//here can run off the end of the file or overflow an allocation size
	numframes = LittleLong (pingroup->numframes);

	pspritegroup = (mspritegroup_t *) Hunk_AllocName (sizeof (mspritegroup_t) +
				(numframes - 1) * sizeof (pspritegroup->frames[0]), loadname);

	pspritegroup->numframes = numframes;

	*ppframe = (mspriteframe_t *)pspritegroup;

	pin_intervals = (dspriteinterval_t *)(pingroup + 1);

	poutintervals = (float *) Hunk_AllocName (numframes * sizeof (float), loadname);

	pspritegroup->intervals = poutintervals;

	for (i=0,prevtime=0 ; i<numframes ; i++)
	{
		*poutintervals = LittleFloat (pin_intervals->interval);
		//Spike -- we need to accumulate the previous time too, so we get actual timestamps, otherwise spritegroups won't animate (vanilla bug).
		prevtime = *poutintervals = prevtime+*poutintervals;

		poutintervals++;
		pin_intervals++;
	}

	ptemp = (void *)pin_intervals;

	for (i=0 ; i<numframes ; i++)
	{
		int legacy_framenum = framenum * SPRITE_LEGACY_GROUP_STRIDE + i;
		ptemp = Mod_LoadSpriteFrame (ptemp, &pspritegroup->frames[i], framenum, i,
			legacy_uses[legacy_framenum] == 1 ? legacy_framenum : -1, fmt, maxradius);
	}

	return ptemp;
}


/*
=================
Mod_LoadSpriteModel
=================
*/
static void Mod_LoadSpriteModel (qmodel_t *mod, void *buffer)
{
	int					i;
	int					version;
	dsprite_t			*pin;
	msprite_t			*psprite;
	int					numframes;
	int					size;
	dspriteframetype_t	*pframetype;
	byte				*legacy_uses;
	enum srcformat fmt = SRC_INDEXED;
	//grab the length now: loading replacement images below reuses com_filesize // woods #spriteharden
	size_t				filesize = (size_t)com_filesize;
	float				radius = 0;

	pin = (dsprite_t *)buffer;
	mod_base = (byte *)buffer; //johnfitz

	if (filesize < sizeof(dsprite_t))
	{
		Con_Warning ("%s is too small to be a sprite\n", mod->name);
		mod->type = mod_ext_invalid;
		return;
	}

	version = LittleLong (pin->version);
	if (version == 32)
		fmt = SRC_RGBA;	//Spike -- spr32 is identical to regular sprites, but uses rgba instead of indexed values. should probably also blend these sprites instead of alphatest, but meh.
	else if (version != SPRITE_VERSION)
	{
		//Spike -- made this more tolerant. its still an error, it just won't crash us out
		Con_Printf(	"%s has wrong version number "
					"(%i should be %i)\n", mod->name, version, SPRITE_VERSION);
					mod->type = mod_ext_invalid;
		return;
	}

	numframes = LittleLong (pin->numframes);
	if (numframes < 1 || numframes > SPRITE_MAX_FRAMES)
	{
		Con_Warning ("%s has bad sprite frame count %d\n", mod->name, numframes);
		mod->type = mod_ext_invalid;
		return;
	}
	//as in the group case: the cap makes this unreachable, but Hunk_AllocName takes
	//an int, so guard the allocation explicitly instead of arguing about it
	if ((size_t)(numframes - 1) > ((size_t)INT_MAX - sizeof(msprite_t)) / sizeof(psprite->frames[0]))
	{
		Con_Warning ("%s: sprite too large\n", mod->name);
		mod->type = mod_ext_invalid;
		return;
	}

	// Only the last group can start at the highest legacy index.
	legacy_uses = (byte *) calloc ((numframes - 1) * SPRITE_LEGACY_GROUP_STRIDE + SPRITE_MAX_FRAMES, sizeof(*legacy_uses));
	if (!legacy_uses)
	{
		Con_Warning ("%s: could not allocate sprite legacy frame counts\n", mod->name);
		mod->type = mod_ext_invalid;
		return;
	}

	//walk the whole file before we allocate or upload the model. after this every
	//frame, group, interval and pixel run is known to be in bounds // woods #spriteharden
	if (!Mod_ValidateSpriteModel ((const byte *)buffer, filesize, (fmt == SRC_RGBA) ? 4 : 1,
		numframes, mod->name, legacy_uses))
	{
		free (legacy_uses);
		mod->type = mod_ext_invalid;
		return;
	}

	size = sizeof (msprite_t) + (numframes - 1) * sizeof (psprite->frames);

	psprite = (msprite_t *) Hunk_AllocName (size, loadname);

	mod->cache.data = psprite;

	psprite->type = LittleLong (pin->type);
	switch (psprite->type)	// woods #spriteharden
	{
	case SPR_VP_PARALLEL_UPRIGHT:
	case SPR_FACING_UPRIGHT:
	case SPR_VP_PARALLEL:
	case SPR_ORIENTED:
	case SPR_VP_PARALLEL_ORIENTED:
		break;
	default:
		//R_DrawSpriteModel would silently draw nothing. a plain billboard is a
		//better answer than an invisible entity
		Con_DWarning ("%s has unsupported sprite type %d\n", mod->name, psprite->type);
		psprite->type = SPR_VP_PARALLEL;
		break;
	}

	psprite->maxwidth = q_max (0, (int)LittleLong (pin->width));
	psprite->maxheight = q_max (0, (int)LittleLong (pin->height));
	psprite->beamlength = LittleFloat (pin->beamlength);
	if (!isfinite (psprite->beamlength))
		psprite->beamlength = 0;
	mod->synctype = (synctype_t) LittleLong (pin->synctype);
	psprite->numframes = numframes;

//
	mod->numframes = numframes;

	pframetype = (dspriteframetype_t *)(pin + 1);

	for (i=0 ; i<numframes ; i++)
	{
		spriteframetype_t	frametype;

		frametype = (spriteframetype_t) LittleLong (pframetype->type);
		psprite->frames[i].type = frametype;

		//validation guarantees frametype is SPR_SINGLE, SPR_GROUP or SPR_ANGLED
		if (frametype == SPR_SINGLE)
		{
			pframetype = (dspriteframetype_t *)
					Mod_LoadSpriteFrame (pframetype + 1, &psprite->frames[i].frameptr, i, -1, i, fmt, &radius);
		}
		else
		{
			pframetype = (dspriteframetype_t *)
					Mod_LoadSpriteGroup (pframetype + 1, &psprite->frames[i].frameptr, i, legacy_uses, fmt, &radius);
		}
	}
	free (legacy_uses);

	//woods -- bounds are a sphere of the worst-case corner distance over every
	//frame. billboards rotate to face the view and frame origins are asymmetric,
	//so an oriented box would clip sprites away near the frustum edge. every
	//rotation variant gets the same box because rotation cannot change it.
	//#spriteharden
	if (radius <= 0)
		radius = 1;
	mod->mins[0] = mod->mins[1] = mod->mins[2] = -radius;
	mod->maxs[0] = mod->maxs[1] = mod->maxs[2] = radius;
	VectorCopy(mod->mins, mod->ymins);
	VectorCopy(mod->maxs, mod->ymaxs);
	VectorCopy(mod->mins, mod->rmins);
	VectorCopy(mod->maxs, mod->rmaxs);
	VectorCopy(mod->mins, mod->clipmins);
	VectorCopy(mod->maxs, mod->clipmaxs);

	mod->type = mod_sprite;
}

/* Reload only images: BSP/sprite records and all simulation state stay alive. */
static void Mod_RefreshBrushTextures (qmodel_t *mod)
{
	int i;
	mod_texture_batch_t batch = {0};

	loadmodel = mod;
	mod->hasteletextures = false;
	for (i = mod->numtextures - 2; i-- > 0; )
	{
		texture_t *tx = mod->textures[i];
		if (!tx)
			continue;
		if (tx->gltexture)
			TexMgr_FreeTexture (tx->gltexture);
		if (tx->fullbright)
			TexMgr_FreeTexture (tx->fullbright);
		if (tx->tele_normal)
			TexMgr_FreeTexture (tx->tele_normal);
		tx->gltexture = tx->fullbright = tx->tele_normal = NULL;
		Mod_UploadBrushTexture (tx, &batch, false);
	}
	Mod_FlushTextureBatch (&batch);
	mod->retain_signature = Mod_RetainSignature ();
}

static qboolean Mod_RefreshSpriteFrame (mspriteframe_t *frame, byte *file, size_t filesize)
{
	size_t bytes = TexMgr_ImageSize (frame->width, frame->height, frame->source_format);
	if (frame->source_offset > filesize || bytes > filesize - frame->source_offset)
	{
		Con_Warning ("Cannot refresh sprite texture in %s: source changed\n", loadmodel->name);
		return false;
	}
	TexMgr_FreeTexture (frame->gltexture);
	Mod_UploadSpriteFrame (frame, file + frame->source_offset);
	return true;
}

static void Mod_RefreshSpriteTextures (qmodel_t *mod)
{
	int i, j;
	qboolean refreshed = true;
	msprite_t *sprite = mod->cache.data;
	byte *file = COM_LoadMallocFile (mod->name, NULL);
	size_t filesize = file ? (size_t)com_filesize : 0;
	if (!file)
		return;
	loadmodel = mod;
	for (i = 0; i < sprite->numframes; i++)
	{
		if (sprite->frames[i].type == SPR_SINGLE)
			refreshed &= Mod_RefreshSpriteFrame (sprite->frames[i].frameptr, file, filesize);
		else
		{
			mspritegroup_t *group = (mspritegroup_t *)sprite->frames[i].frameptr;
			for (j = 0; j < group->numframes; j++)
				refreshed &= Mod_RefreshSpriteFrame (group->frames[j], file, filesize);
		}
	}
	free (file);
	if (refreshed)
		mod->retain_signature = Mod_RetainSignature ();
}

static qboolean Mod_RefreshLighting (qmodel_t *mod)
{
	qmodel_t replacement = *mod;
	byte *pixels = NULL;
	size_t bytes;
	int i, mark;
	if (!mod->lighting_source)
		return false;
	loadmodel = &replacement;
	COM_FileBase (mod->name, loadname, sizeof(loadname));
	mark = Hunk_LowMark ();
	Mod_LoadLighting (mod->lighting_source);
	bytes = replacement.lightdatasamples * ((replacement.flags & MOD_HDRLIGHTING) ? 4 : 3);
	if (bytes)
	{
		pixels = malloc (bytes);
		if (pixels)
			memcpy (pixels, replacement.lightdata, bytes);
	}
	Hunk_FreeToLowMark (mark);
	if (bytes && !pixels)
	{
		Con_Warning ("Cannot allocate live lighting for %s\n", mod->name);
		return false;
	}

	/* Workers have stopped, and no renderer can observe partially replaced
	 * sample pointers. Invalidate caches independently of allocator reuse. */
	free (mod->lightdata_owned);
	mod->lightdata_owned = mod->lightdata = pixels;
	mod->lightdatasamples = replacement.lightdatasamples;
	mod->lighting_generation = replacement.lighting_generation;
	mod->flags = (mod->flags & ~MOD_HDRLIGHTING) | (replacement.flags & MOD_HDRLIGHTING);
	mod->lighting_mode = replacement.lighting_mode;
	q_strlcpy (mod->lighting_dir, replacement.lighting_dir, sizeof(mod->lighting_dir));
	for (i = 0; i < mod->numsurfaces; i++)
	{
		msurface_t *surf = &mod->surfaces[i];
		int styles;
		for (styles = 0; styles < MAXLIGHTMAPS && surf->styles[styles] != INVALID_LIGHTSTYLE; styles++)
			;
		surf->samples = Mod_SurfaceLightSamples(pixels, mod->lightdatasamples, surf->lightofs,
			styles, surf->extents[0], surf->extents[1], (mod->flags & MOD_HDRLIGHTING) != 0);
		if (surf->flags & SURF_NOTEXTURE)
		{
			if (surf->samples)
				surf->flags &= ~SURF_DRAWTILED;
			else
				surf->flags |= SURF_DRAWTILED;
		}
	}
	/* Inline models share samples, but keep their own HDR flags. */
	for (i = 0; i < mod_numknown; i++)
	{
		qmodel_t *child = &mod_known[i];
		if (child == mod || child->needload || child->type != mod_brush || child->surfaces != mod->surfaces)
			continue;
		child->lightdata = pixels;
		child->lightdata_owned = NULL;
		child->lightdatasamples = mod->lightdatasamples;
		child->lighting_generation = mod->lighting_generation;
		child->flags = (child->flags & ~MOD_HDRLIGHTING) | (mod->flags & MOD_HDRLIGHTING);
	}
	return true;
}

void Mod_ReloadLighting (void)
{
	qmodel_t *saved_loadmodel = loadmodel;
	byte *saved_base = mod_base;
	char saved_loadname[sizeof(loadname)];
	qofs_t saved_filesize = com_filesize;
	qboolean saved_loading, changed = false, cache_stopped = false;
	int i;
	if (!mod_lighting_reload_pending || isDedicated || cls.signon != SIGNONS || !cl.worldmodel)
		return;
	mod_lighting_reload_pending = false;
	memcpy (saved_loadname, loadname, sizeof(loadname));
	saved_loading = scr_disabled_for_loading;
	scr_disabled_for_loading = true;
	for (i = 0; i < mod_numknown; i++)
	{
		qmodel_t *mod = &mod_known[i];
		if (!mod->needload && mod->type == mod_brush && mod->name[0] != '*' &&
			(mod->lighting_mode != gl_loadlitfiles.value || strcmp(mod->lighting_dir, external_lits_dir.string)))
		{
			if (!cache_stopped)
			{
				RSceneCache_Shutdown ();
				cache_stopped = true;
			}
			changed |= Mod_RefreshLighting (mod);
		}
	}
	loadmodel = saved_loadmodel;
	mod_base = saved_base;
	memcpy (loadname, saved_loadname, sizeof(loadname));
	com_filesize = saved_filesize;
	if (changed)
		R_LightmapFormatChanged (NULL);
	scr_disabled_for_loading = saved_loading;
}

static void Mod_InvalidateRogueMD5 (qmodel_t *replacement)
{
	qboolean had_vbo = replacement->meshvbo || replacement->meshindexesvbo;

	GLMesh_DeleteVertexBuffer (replacement);
	if (had_vbo)
		GL_ClearBufferBindings ();
	if (replacement->cache.data)
		Cache_Free (&replacement->cache);
	else
		TexMgr_FreeTexturesForOwner (replacement);
	replacement->needload = true;
}

static void Mod_RefreshReplacementModels (void)
{
	int i, count = 0;
	qmodel_t *reload[MAX_MOD_KNOWN];
	/* Snapshot before reloading: allocating one model can evict another.
	 * Keep unrelated cached sounds alive while changing model formats. */
	for (i = 0; i < mod_numknown; i++)
	{
		qmodel_t *mod = &mod_known[i];
		if (mod->rogue_md5)
			Mod_InvalidateRogueMD5 (mod->rogue_md5);
		if (mod->type == mod_alias && (mod->cache.data || mod->rogue_md5_enabled))
		{
			reload[count++] = mod;
			if (mod->cache.data)
				Cache_Free (&mod->cache);
		}
	}
	Wheel_ClearIcons ();
	for (i = 0; i < count; i++)
		Mod_Extradata (reload[i]);
	/* The new format can have a different pose layout, even when both old
	 * pose indices would fit. Do not blend across model replacements.
	 * Changed model bounds also invalidate the raised lighting sample. */
	for (i = 0; i < cl.num_entities; i++)
	{
		cl.entities[i].lerpflags |= LERP_RESETANIM;
		cl.entities[i].aliaslightcache.valid = false;
	}
	for (i = 0; i < cl.num_statics; i++)
	{
		cl.static_entities[i].ent->lerpflags |= LERP_RESETANIM;
		cl.static_entities[i].ent->aliaslightcache.valid = false;
	}
	cl.viewent.lerpflags |= LERP_RESETANIM;
	cl.viewent.aliaslightcache.valid = false;
}

void Mod_ReloadTextures (void)
{
	int i, mode = Mod_RetainSignature ();
	unsigned int changes = mod_texture_changes;
	qboolean refresh_brushes = false;
	qboolean policy_changed = mod_texture_policy_pending;
	qmodel_t *saved_loadmodel = loadmodel;
	qboolean saved_loading;
	if (isDedicated || (!mod_texture_reload_pending && !mod_texture_policy_pending && !mod_replacement_reload_pending))
		return;
	mod_texture_reload_pending = false;
	mod_texture_changes = 0;
	/* Console output during signon can draw a frame. Suppress that until all
	 * replacement pointers have been published, as VID_Restart does. */
	saved_loading = scr_disabled_for_loading;
	scr_disabled_for_loading = true;
	if (mod_replacement_reload_pending)
	{
		mod_replacement_reload_pending = false;
		Mod_RefreshReplacementModels ();
	}

	if (mod_model_texture_reload_pending)
	{
		mod_model_texture_reload_pending = false;
		TexturePointer_Reset ();
		/* The generated axe icon uses model skins even when HUD replacements
		 * are disabled, so it cannot depend on Draw_RefreshTextures running. */
		Wheel_ClearIcons ();
		/* A config change followed by a map load already created images in
		 * the final mode. Do not decode/upload those freshly loaded models
		 * again. Cached aliases can independently require a skin refresh. */
		for (i = 0; i < mod_numknown; i++)
		{
			qmodel_t *mod = &mod_known[i];
			if (!mod->needload && mod->type == mod_brush && mod->name[0] != '*' && (policy_changed || mod->retain_signature != mode))
				refresh_brushes = true;
		}
		/* Wait for scene-cache workers before changing texture analysis. Inline
		 * models share the parent's textures but have their own render caches. */
		for (i = 0; i < mod_numknown; i++)
		{
			qmodel_t *mod = &mod_known[i];
			if (mod->textures_retained && (policy_changed || mod->retain_signature != mode))
			{
				TexMgr_FreeTexturesForOwner (mod);
				mod->textures_retained = false;
			}
			if (refresh_brushes && !mod->needload && mod->type == mod_brush)
			{
				RSceneCache_Cleanup (mod);
				R_BModelDrawCache_Cleanup (mod);
				R_GrassCache_Cleanup (mod);
			}
		}
		if (refresh_brushes)
			Sky_RefreshTextures ();
		for (i = 0; i < mod_numknown; i++)
		{
			qmodel_t *mod = &mod_known[i];
			qmodel_t *replacement = mod->rogue_md5;
			if (replacement && (policy_changed || replacement->retain_signature != mode))
				Mod_InvalidateRogueMD5 (replacement);
			if (mod->needload)
				continue;
			if (refresh_brushes && mod->type == mod_brush && mod->name[0] != '*' && mod != cl.worldmodel)
				Mod_RefreshBrushTextures (mod);
			else if (mod->type == mod_sprite && mod->cache.data && (policy_changed || mod->retain_signature != mode))
				Mod_RefreshSpriteTextures (mod);
			else if (mod->type == mod_alias && mod->cache.data && (policy_changed || mod->retain_signature != mode))
			{
				/* Cached alias headers contain skin and colour-map pointers.
				 * Reload through the existing loader, preserving the qmodel_t. */
				Cache_Free (&mod->cache);
				Mod_Extradata (mod);
			}
		}
		/* The world supplies the global classic-sky layers. Load it last so
		 * skies on unrelated external brush models cannot override them. */
		if (refresh_brushes && cl.worldmodel && !cl.worldmodel->needload)
			Mod_RefreshBrushTextures (cl.worldmodel);
	}
	Draw_RefreshTextures (policy_changed);
	if (mod_texture_policy_pending)
	{
		mod_texture_policy_pending = false;
		TexMgr_ReloadTextureSettings ();
	}
	loadmodel = saved_loadmodel;
	scr_disabled_for_loading = saved_loading;
	if (changes & MOD_CHANGE_24BIT)
		Con_DPrintf ("Textures refreshed: gl_load24bit %g\n", gl_load24bit.value);
	if (changes & MOD_CHANGE_STRICT)
		Con_DPrintf ("Textures refreshed: gl_load24bit_strict %g\n", gl_load24bit_strict.value);
	if (changes & MOD_CHANGE_HUD)
		Con_DPrintf ("Textures refreshed: gl_load24bit_hud %g\n", gl_load24bit_hud.value);
	if (changes & MOD_CHANGE_FASTTURB)
		Con_DPrintf ("Textures refreshed: r_fastturb %g\n", r_fastturb.value);
	if (changes & MOD_CHANGE_SIZE)
		Con_DPrintf ("Textures refreshed: gl_picmip %g, gl_max_size %g\n", gl_picmip.value, gl_max_size.value);
	if (changes & MOD_CHANGE_REPLACEMENTS)
		Con_DPrintf ("Models refreshed: r_replacemodels \"%s\"\n", r_replacemodels.string);
}

//=============================================================================

/*
================
Mod_Print
================
*/
static void Mod_Print (void)
{
	int		i;
	qmodel_t	*mod;

	Con_SafePrintf ("Cached models:\n"); //johnfitz -- safeprint instead of print
	for (i=0, mod=mod_known ; i < mod_numknown ; i++, mod++)
	{
		Con_SafePrintf ("%8p : %s\n", mod->cache.data, mod->name); //johnfitz -- safeprint instead of print
	}
	Con_Printf ("%i models\n",mod_numknown); //johnfitz -- print the total too
}
