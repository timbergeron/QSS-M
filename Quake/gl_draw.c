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

// draw.c -- 2d drawing

#include "quakedef.h"

//extern unsigned char d_15to8table[65536]; //johnfitz -- never used

qboolean	draw_load24bit;
qboolean	premul_hud = false;//true;
cvar_t		scr_conalpha = {"scr_conalpha", "0.5", CVAR_ARCHIVE}; //johnfitz

// Set by M_Draw during ui_live_preview to fade the whole menu.
// All draw primitives that reset glColor at the end honor this so the
// menu's bracketed BLEND+MODULATE+alpha state survives across them.
float gl_menu_alpha = 1.0f;

qpic_t		*draw_disc;
qpic_t		*draw_backtile;
qboolean	custom_conchars; // woods (iw) #democontrols

qboolean	char_hexen2;	//wider, iso8859-1 with padding.
gltexture_t *char_texture; //johnfitz
qpic_t		*pic_ovr, *pic_ins; //johnfitz -- new cursor handling
qpic_t		*pic_nul; //johnfitz -- for missing gfx, don't crash

extern cvar_t gl_load24bit_hud; // woods #24bithud
extern cvar_t scr_conback; // woods #conback
extern cvar_t con_cursorcolor; // woods #cursorcolor

#define CHAR_GOLD_ZERO  18
#define CHAR_WHITE_ZERO 48
#define CHAR_RED_ZERO   176

extern gltexture_t* char_texture; // woods #goldtext

//johnfitz -- new pics
byte pic_ovr_data[8][8] =
{
	{255,255,255,255,255,255,255,255},
	{255, 15, 15, 15, 15, 15, 15,255},
	{255, 15, 15, 15, 15, 15, 15,  2},
	{255, 15, 15, 15, 15, 15, 15,  2},
	{255, 15, 15, 15, 15, 15, 15,  2},
	{255, 15, 15, 15, 15, 15, 15,  2},
	{255, 15, 15, 15, 15, 15, 15,  2},
	{255,255,  2,  2,  2,  2,  2,  2},
};

byte pic_ins_data[9][8] =
{
	{ 15, 15,255,255,255,255,255,255},
	{ 15, 15,  2,255,255,255,255,255},
	{ 15, 15,  2,255,255,255,255,255},
	{ 15, 15,  2,255,255,255,255,255},
	{ 15, 15,  2,255,255,255,255,255},
	{ 15, 15,  2,255,255,255,255,255},
	{ 15, 15,  2,255,255,255,255,255},
	{ 15, 15,  2,255,255,255,255,255},
	{255,  2,  2,255,255,255,255,255},
};

byte pic_nul_data[8][8] =
{
	{252,252,252,252,  0,  0,  0,  0},
	{252,252,252,252,  0,  0,  0,  0},
	{252,252,252,252,  0,  0,  0,  0},
	{252,252,252,252,  0,  0,  0,  0},
	{  0,  0,  0,  0,252,252,252,252},
	{  0,  0,  0,  0,252,252,252,252},
	{  0,  0,  0,  0,252,252,252,252},
	{  0,  0,  0,  0,252,252,252,252},
};
//johnfitz

/* qpic_t::data may only be four-byte aligned. Copy this metadata into a
 * local object before reading it; its texture pointer needs eight on 64-bit. */
typedef struct
{
	gltexture_t *gltexture;
	float		sl, tl, sh, th;
} glpic_t;

canvastype currentcanvas = CANVAS_NONE; //johnfitz -- for GL_SetCanvas

// woods -- lowest menu-canvas text row drawn since M_Draw reset it, so the
// menu footer tooltip can sit under whatever the current menu actually drew
int draw_menu_text_bottom;
#define DRAW_TRACK_MENU_TEXT(y) \
	do { if (currentcanvas == CANVAS_MENU && (y) + 8 > draw_menu_text_bottom) draw_menu_text_bottom = (y) + 8; } while (0)

//==============================================================================
//
//  PIC CACHING
//
//==============================================================================

typedef struct cachepic_s
{
	char		name[MAX_QPATH];
	qpic_t		pic;
	byte		padding[32];	// for appended glpic
} cachepic_t;

#define	MAX_CACHED_PICS		512	//Spike -- increased to avoid csqc issues.
cachepic_t	menu_cachepics[MAX_CACHED_PICS];
int			menu_numcachepics;

byte		menuplyr_pixels[4096];

//  scrap allocation
//  Allocate all the little status bar obejcts into a single texture
//  to crutch up stupid hardware / drivers

#define	MAX_SCRAPS		2
#define	BLOCK_WIDTH		256
#define	BLOCK_HEIGHT	256
#define	SCRAP_PADDING	1 // woods iw

int			scrap_allocated[MAX_SCRAPS][BLOCK_WIDTH];
byte		scrap_texels[MAX_SCRAPS][BLOCK_WIDTH*BLOCK_HEIGHT]; //johnfitz -- removed *4 after BLOCK_HEIGHT
qboolean	scrap_dirty;
gltexture_t	*scrap_textures[MAX_SCRAPS]; //johnfitz


/*
================
Scrap_AllocBlock

returns an index into scrap_texnums[] and the position inside it
================
*/
int Scrap_AllocBlock (int w, int h, int *x, int *y)
{
	int		i, j;
	int		best, best2;
	int		texnum;

	for (texnum=0 ; texnum<MAX_SCRAPS ; texnum++)
	{
		best = BLOCK_HEIGHT;

		for (i=0 ; i<BLOCK_WIDTH-w ; i++)
		{
			best2 = 0;

			for (j=0 ; j<w ; j++)
			{
				if (scrap_allocated[texnum][i+j] >= best)
					break;
				if (scrap_allocated[texnum][i+j] > best2)
					best2 = scrap_allocated[texnum][i+j];
			}
			if (j == w)
			{	// this is a valid spot
				*x = i;
				*y = best = best2;
			}
		}

		if (best + h > BLOCK_HEIGHT)
			continue;

		for (i=0 ; i<w ; i++)
			scrap_allocated[texnum][*x + i] = best + h;

		return texnum;
	}

	Sys_Error ("Scrap_AllocBlock: full"); //johnfitz -- correct function name
	return 0; //johnfitz -- shut up compiler
}

/*
================
Scrap_Upload -- johnfitz -- now uses TexMgr
================
*/
void Scrap_Upload (void)
{
	char name[8];
	int	i;

	for (i=0; i<MAX_SCRAPS; i++)
	{
		sprintf (name, "scrap%i", i);
		scrap_textures[i] = TexMgr_LoadImage (NULL, name, BLOCK_WIDTH, BLOCK_HEIGHT, SRC_INDEXED, scrap_texels[i],
			"", (src_offset_t)scrap_texels[i], TEXPREF_UI | (premul_hud?TEXPREF_PREMULTIPLY:0)|TEXPREF_ALPHA | TEXPREF_OVERWRITE | TEXPREF_NOPICMIP);
	}

	scrap_dirty = false;
}

/*
================
Draw_PicFromWad
================
*/
qpic_t *Draw_PicFromWad2 (const char *name, unsigned int texflags)
{
	int i;
	cachepic_t *pic;
	qpic_t	*p;
	glpic_t	gl;
	src_offset_t offset; //johnfitz
	lumpinfo_t *info;

	texflags |= TEXPREF_UI | (premul_hud?TEXPREF_PREMULTIPLY:0);

	char cachename[MAX_QPATH];
	qboolean wrapmip = !(texflags & TEXPREF_PAD) && (texflags & TEXPREF_MIPMAP);

	if (wrapmip)
		q_snprintf (cachename, sizeof(cachename), "%s#wrap", name);
	else
		q_strlcpy (cachename, name, sizeof(cachename));

	//Spike -- added cachepic stuff here, to avoid glitches if the function is called multiple times with the same image.
	for (pic=menu_cachepics, i=0 ; i<menu_numcachepics ; pic++, i++)
	{
		if (!strcmp (cachename, pic->name))
			return &pic->pic;
	}
	if (menu_numcachepics == MAX_CACHED_PICS)
		Sys_Error ("menu_numcachepics == MAX_CACHED_PICS");

	p = (qpic_t *) W_GetLumpName (name, &info);
	if (!p)
	{
		Con_SafePrintf ("W_GetLumpName: %s not found\n", name);
		return pic_nul; //johnfitz
	}
	if (info->type != TYP_QPIC) {Con_SafePrintf ("Draw_PicFromWad: lump \"%s\" is not a qpic\n", name); return pic_nul;}
	if (info->size < sizeof(int)*2) {Con_SafePrintf ("Draw_PicFromWad: pic \"%s\" is too small for its qpic header (%u bytes)\n", name, info->size); return pic_nul;}
	// A zero dimension has no pixels to be missing, but the texture code would still pad it and read before the image.
	if (!p->width || !p->height || p->width > info->size || p->height > info->size) {Con_SafePrintf ("Draw_PicFromWad: pic \"%s\" has bad size (%ux%u)\n", name, p->width, p->height); return pic_nul;}
	if (info->size-sizeof(int)*2 < (uint64_t)p->width*p->height) {Con_SafePrintf ("Draw_PicFromWad: pic \"%s\" truncated (%u*%u requires at least %llu bytes)\n", name, p->width,p->height, 8+(unsigned long long)p->width*p->height); return pic_nul;}
	if (info->size > sizeof(int)*2+p->width*p->height) Con_DPrintf ("Draw_PicFromWad: pic \"%s\" over-sized (%u*%u requires only %u bytes)\n", name, p->width,p->height, 8+p->width*p->height);

	//Spike -- if we're loading external images, and one exists, then use that instead.
	if (draw_load24bit && (gl.gltexture=TexMgr_LoadImage (NULL, cachename, 0, 0, SRC_EXTERNAL, NULL, va("gfx/%s", name), 0, texflags|TEXPREF_MIPMAP|TEXPREF_ALLOWMISSING)))
	{
		gl.sl = 0;
		gl.sh = (texflags&TEXPREF_PAD)?(float)gl.gltexture->source_width/(float)TexMgr_PadConditional(gl.gltexture->source_width):1;
		gl.tl = 0;
		gl.th = (texflags&TEXPREF_PAD)?(float)gl.gltexture->source_height/(float)TexMgr_PadConditional(gl.gltexture->source_height):1;
	}
	// load little ones into the scrap
	else if (p->width < 64 && p->height < 64 && (texflags & ~TEXPREF_UI)==((premul_hud?TEXPREF_PREMULTIPLY:0)|TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP))
	{
		int		x, y;
		int		i, j, k;
		int		texnum;

		texnum = Scrap_AllocBlock (p->width + SCRAP_PADDING, p->height + SCRAP_PADDING, &x, &y); // woods iw
		scrap_dirty = true;
		k = 0;
		for (i=0 ; i<(int)p->height ; i++)
		{
			for (j=0 ; j<(int)p->width ; j++, k++)
				scrap_texels[texnum][(y+i)*BLOCK_WIDTH + x + j] = p->data[k];
		}
		gl.gltexture = scrap_textures[texnum]; //johnfitz -- changed to an array
		//johnfitz -- no longer go from 0.01 to 0.99
		gl.sl = x/(float)BLOCK_WIDTH;
		gl.sh = (x+p->width)/(float)BLOCK_WIDTH;
		gl.tl = y/(float)BLOCK_WIDTH;
		gl.th = (y+p->height)/(float)BLOCK_WIDTH;
	}
	else
	{
		char texturename[MAX_QPATH]; //johnfitz
		q_snprintf (texturename, sizeof(texturename), "%s:%s", WADFILENAME, cachename); //johnfitz

		offset = (src_offset_t)p - (src_offset_t)wad_base + sizeof(int)*2; //johnfitz

		gl.gltexture = TexMgr_LoadImage (NULL, texturename, p->width, p->height, SRC_INDEXED, p->data, WADFILENAME,
										  offset, texflags); //johnfitz -- TexMgr
		gl.sl = 0;
		gl.sh = (texflags&TEXPREF_PAD)?(float)p->width/(float)TexMgr_PadConditional(p->width):1; //johnfitz
		gl.tl = 0;
		gl.th = (texflags&TEXPREF_PAD)?(float)p->height/(float)TexMgr_PadConditional(p->height):1; //johnfitz
	}

	menu_numcachepics++;
	q_strlcpy (pic->name, cachename, sizeof(pic->name));
	pic->pic = *p;
	memcpy (pic->pic.data, &gl, sizeof(glpic_t));

	return &pic->pic;
}

qpic_t *Draw_PicFromWad (const char *name)
{
	return Draw_PicFromWad2(name, TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);
}

/*
================
Draw_CacheLevelshot -- woods #mapshots

Levelshots are unbounded in a way menu pics are not: a player scrolling the
levels list can name hundreds of maps in one session, and menu_cachepics never
releases a slot before Draw_NewGame.  So these get their own small LRU with
real eviction instead.

`name` is the cache key (the map name); `filename` is the extensionless path
handed to the texture manager, which picks the on-disk format.  Returns NULL
when no image exists, without leaving a poisoned slot behind.
================
*/
#define MAX_LEVELSHOT_PICS	8

typedef struct
{
	char		name[MAX_QPATH];
	qpic_t		pic;
	byte		padding[32];	// for appended glpic
	double		lastused;
	qboolean	valid;
} levelshotpic_t;

static levelshotpic_t	levelshot_pics[MAX_LEVELSHOT_PICS];

static void Draw_ReleaseLevelshot (levelshotpic_t *slot)
{
	glpic_t gl;

	if (!slot->valid)
		return;
	memcpy (&gl, slot->pic.data, sizeof(glpic_t));
	if (gl.gltexture)
		TexMgr_FreeTexture (gl.gltexture);
	memset (slot, 0, sizeof(*slot));
}

qpic_t *Draw_CacheLevelshot (const char *name, const char *filename)
{
	levelshotpic_t	*slot = NULL, *oldest = NULL;
	glpic_t			gl;
	unsigned int	texflags = TEXPREF_ALPHA | TEXPREF_NOPICMIP | TEXPREF_CLAMP;
	int				i;

	/* Deliberately not gated on draw_load24bit: that governs whether external
	   art replaces a pic that has a .lmp original.  A levelshot has no
	   original, so gl_load24bit 0 must not suppress it. */
	if (!name || !name[0])
		return NULL;

	for (i = 0; i < MAX_LEVELSHOT_PICS; i++)
	{
		levelshotpic_t *p = &levelshot_pics[i];

		if (p->valid && !strcmp(p->name, name))
		{
			p->lastused = realtime;
			return &p->pic;
		}
		if (!p->valid)
		{
			if (!slot)
				slot = p;
		}
		else if (!oldest || p->lastused < oldest->lastused)
			oldest = p;
	}

	texflags |= (premul_hud ? TEXPREF_PREMULTIPLY : 0);
	gl.gltexture = TexMgr_LoadImage (NULL, va("levelshot:%s", name), 0, 0,
		SRC_EXTERNAL, NULL, filename, 0, texflags | TEXPREF_ALLOWMISSING);
	if (!gl.gltexture)
		return NULL;

	if (!slot)
	{
		slot = oldest;
		Draw_ReleaseLevelshot (slot);
	}

	// no TEXPREF_PAD, so the image occupies the whole texture
	gl.sl = 0;
	gl.sh = 1;
	gl.tl = 0;
	gl.th = 1;

	slot->valid = true;
	slot->lastused = realtime;
	q_strlcpy (slot->name, name, sizeof(slot->name));
	slot->pic.width = gl.gltexture->width;
	slot->pic.height = gl.gltexture->height;
	memcpy (slot->pic.data, &gl, sizeof(glpic_t));

	return &slot->pic;
}

/*
================
Draw_Levelshot -- woods #mapshots

Draws a levelshot scaled into x/y/w/h, compensating for the gamma pass.

The whole frame goes through `pow(frag.rgb * ContrastValue, GammaValue)` after
the menu draws (see GLSLGamma in gl_rmain.c), and a typical gamma below 1 is
chosen to lift Quake's deliberately dark art.  A levelshot is an ordinary
correctly-exposed photo, so that same lift just washes it out.

A vertex-colour modulate k scales the shader's output by k^gamma, so solving
for a neutral midtone gives k = 0.5^(1/gamma - 1) / contrast.  That is exactly
1.0 when gamma is 1, so this costs nothing for players who never touch gamma,
and it inverts correctly for gamma above 1 as well.
================
*/
void Draw_Levelshot (int x, int y, int w, int h, qpic_t *pic)
{
	extern cvar_t vid_gamma, vid_contrast;
	glpic_t storage, *gl = &storage;
	float	gamma, contrast, k;

	if (!pic)
		return;
	if (scrap_dirty)
		Scrap_Upload ();
	if ((uintptr_t)pic->data < 0x1000)
		return;
	memcpy (gl, pic->data, sizeof(*gl));

	gamma = vid_gamma.value;
	contrast = vid_contrast.value;
	if (!isfinite(gamma) || gamma <= 0.f)
		gamma = 1.f;
	if (!isfinite(contrast) || contrast <= 0.f)
		contrast = 1.f;

	k = powf (0.5f, 1.f / gamma - 1.f) / contrast;
	k = CLAMP(0.25f, k * cl_mapshots_brightness.value, 2.f);

	glEnable (GL_BLEND);
	glColor4f (k, k, k, gl_menu_alpha);
	glDisable (GL_ALPHA_TEST);
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	GL_Bind (gl->gltexture);
	glBegin (GL_QUADS);
	glTexCoord2f (gl->sl, gl->tl);
	glVertex2f (x, y);
	glTexCoord2f (gl->sh, gl->tl);
	glVertex2f (x + w, y);
	glTexCoord2f (gl->sh, gl->th);
	glVertex2f (x + w, y + h);
	glTexCoord2f (gl->sl, gl->th);
	glVertex2f (x, y + h);
	glEnd ();

	// leave the fixed-function state the way the other menu pic draws do
	if (gl_menu_alpha < 1.0f)
	{
		glColor4f (1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glColor4f (1, 1, 1, 1);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable (GL_ALPHA_TEST);
		glDisable (GL_BLEND);
	}
}

/*
================
Draw_InvalidateLevelshots

For the Draw_NewGame path, where TexMgr_NewGame has already deleted every
non-persistent texture: drop the slots without touching the dead handles.
================
*/
void Draw_InvalidateLevelshots (void)
{
	memset (levelshot_pics, 0, sizeof(levelshot_pics));
}

/*
================
Draw_ExternalPicFromWadBase

Sbar-only optional HUD face helper. It lives here because cachepic_t and
glpic_t are private to the draw cache, so keep it out of draw.h.
================
*/
qpic_t *Draw_ExternalPicFromWadBase (const char *base_name, const char *replacement_name)
{
	cachepic_t	*pic;
	qpic_t		*base;
	glpic_t		gl;
	char		cachename[MAX_QPATH];
	unsigned int texflags = TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP;
	int			i;

	if (!draw_load24bit)
		return NULL;

	q_snprintf(cachename, sizeof(cachename), "%s:%s", base_name, replacement_name);

	for (pic = menu_cachepics, i = 0; i < menu_numcachepics; pic++, i++)
	{
		if (!strcmp(cachename, pic->name))
			return &pic->pic;
	}

	base = Draw_PicFromWad(base_name);
	if (base == pic_nul)
		return NULL;

	texflags |= TEXPREF_UI | (premul_hud ? TEXPREF_PREMULTIPLY : 0);
	gl.gltexture = TexMgr_LoadImage(NULL, cachename, 0, 0, SRC_EXTERNAL, NULL,
		va("gfx/%s", replacement_name), 0, texflags | TEXPREF_MIPMAP | TEXPREF_ALLOWMISSING);
	if (!gl.gltexture)
	{
		/* Some HUD replacement packs keep these optional faces at the pak root
		   instead of under gfx/. Keep this fallback scoped to optional faces. */
		gl.gltexture = TexMgr_LoadImage(NULL, cachename, 0, 0, SRC_EXTERNAL, NULL,
			replacement_name, 0, texflags | TEXPREF_MIPMAP | TEXPREF_ALLOWMISSING);
	}
	if (!gl.gltexture)
		return NULL;

	if (menu_numcachepics == MAX_CACHED_PICS)
		Sys_Error ("menu_numcachepics == MAX_CACHED_PICS");

	gl.sl = 0;
	gl.sh = (float)gl.gltexture->source_width / (float)TexMgr_PadConditional(gl.gltexture->source_width);
	gl.tl = 0;
	gl.th = (float)gl.gltexture->source_height / (float)TexMgr_PadConditional(gl.gltexture->source_height);

	pic = &menu_cachepics[menu_numcachepics++];
	q_strlcpy(pic->name, cachename, sizeof(pic->name));
	pic->pic = *base;
	memcpy(pic->pic.data, &gl, sizeof(glpic_t));

	return &pic->pic;
}

qpic_t	*Draw_GetCachedPic (const char *path)
{
	cachepic_t	*pic;
	int			i;

	for (pic=menu_cachepics, i=0 ; i<menu_numcachepics ; pic++, i++)
	{
		if (!strcmp (path, pic->name))
			return &pic->pic;
	}
	return NULL;
}

/*
================
Draw_CachePic
================
*/
typedef struct
{
	searchpath_t	*search;
	packfile_t	*file;
} draw_packfile_ref_t;

static qboolean Draw_FindPackFileByPakName (const char *pakname, const char *path, draw_packfile_ref_t *ref)
{
	searchpath_t	*search;
	const char	*pakbase;
	int		i;

	pakbase = COM_SkipPath(pakname);

	for (search = com_searchpaths; search; search = search->next)
	{
		pack_t *pak = search->pack;

		if (!pak || q_strcasecmp(COM_SkipPath(search->purename), pakbase))
			continue;

		for (i = 0; i < pak->numfiles; i++)
		{
			if (strcmp(pak->files[i].name, path))
				continue;

			ref->search = search;
			ref->file = &pak->files[i];
			return true;
		}
	}

	return false;
}

static byte *Draw_LoadMallocPackFile (const char *path, const draw_packfile_ref_t *ref, size_t *size)
{
	byte	*buf;
	int	len, nread;

	if (size)
		*size = 0;
	if (!ref || !ref->search || !ref->search->pack || !ref->file)
		return NULL;
	if (ref->file->filelen < 0 || ref->file->filelen >= INT_MAX)
		Sys_Error ("Draw_LoadMallocPackFile: invalid size for %s", path);

	len = (int)ref->file->filelen;
	buf = (byte *)malloc(len + 1);
	if (!buf)
		Sys_Error ("Draw_LoadMallocPackFile: not enough space for %s", path);

	buf[len] = 0;

	if (ref->file->deflatedsize)
	{
		fshandle_t stream;

		if (!COM_OpenPackEntry(ref->search->pack, ref->file, &stream))
		{
			free(buf);
			return NULL;
		}
		nread = (int)FS_fread(buf, 1, len, &stream);
		FS_fclose(&stream);
	}
	else
	{
		Sys_FileSeek(ref->search->pack->handle, ref->file->filepos);
		nread = Sys_FileRead(ref->search->pack->handle, buf, len);
	}

	if (nread != len)
	{
		free(buf);
		Sys_Error ("Draw_LoadMallocPackFile: Error reading %s from %s",
			path, COM_SkipPath(ref->search->purename));
	}

	if (size)
		*size = (size_t)len;
	return buf;
}

static qpic_t	*Draw_TryCachePicEx (const char *cachename, const char *path, unsigned int texflags, qboolean allow_external, const draw_packfile_ref_t *packfile)
{
	cachepic_t	*pic;
	int			i;
	qpic_t		*dat;
	glpic_t		gl;
	byte		*indexed_source;
	size_t		file_size = 0;
	char newname[MAX_QPATH];

	unsigned int clampflag = (texflags & TEXPREF_PAD) ? TEXPREF_CLAMP : 0;

	texflags |= TEXPREF_UI | (premul_hud?TEXPREF_PREMULTIPLY:0);

	for (pic=menu_cachepics, i=0 ; i<menu_numcachepics ; pic++, i++)
	{
		if (!strcmp (cachename, pic->name))
			return &pic->pic;
	}
	if (menu_numcachepics == MAX_CACHED_PICS)
		Sys_Error ("menu_numcachepics == MAX_CACHED_PICS");
	menu_numcachepics++;
	q_strlcpy (pic->name, cachename, sizeof(pic->name));

	if (strcmp("lmp", COM_FileGetExtension(path)))
	{
		char npath[MAX_QPATH];
		COM_StripExtension(path, npath, sizeof(npath));
		gl.gltexture = TexMgr_LoadImage (NULL, strcmp(cachename, path) ? cachename : npath, 0, 0, SRC_EXTERNAL, NULL, npath, 0, texflags|TEXPREF_ALLOWMISSING);
		if (!gl.gltexture)
		{	//Spike's texmgr builds a real 0x0 texture for a missing external image unless we ask it not to.
			//caching that would make every later lookup of this name 'succeed' until Draw_NewGame, so drop the slot.
			pic->name[0] = 0;
			menu_numcachepics--;
			return NULL;
		}

		pic->pic.width = gl.gltexture->width;
		pic->pic.height = gl.gltexture->height;

		gl.sl = 0;
		gl.sh = (texflags&TEXPREF_PAD)?(float)pic->pic.width/(float)TexMgr_PadConditional(pic->pic.width):1; //johnfitz
		gl.tl = 0;
		gl.th = (texflags&TEXPREF_PAD)?(float)pic->pic.height/(float)TexMgr_PadConditional(pic->pic.height):1; //johnfitz
		memcpy (pic->pic.data, &gl, sizeof(glpic_t));

		return &pic->pic;
	}

//
// load the pic from disk
//
	// Fast path: when 24-bit external replacements are enabled and we don't need
	// the indexed pixels (everything except menuplyr), read only the 8-byte LMP
	// header first so large LMPs (e.g. 2 MB conback.lmp) aren't loaded just to be
	// discarded when an external PNG/TGA replaces them. Keep the handle open so
	// fallback reuses the same stream (avoiding double open/inflate for PK3).
	dat = NULL;
	if (allow_external && draw_load24bit && !packfile && strcmp (path, "gfx/menuplyr.lmp") != 0)
	{
		fshandle_t f;
		int hdr[2];
		long lmp_size = COM_FOpenFile (path, &f, NULL);
		if (lmp_size == -1)
		{
			pic->name[0] = 0;
			menu_numcachepics--;
			return NULL;
		}
		if (FS_fread (hdr, 1, sizeof(hdr), &f) == sizeof(hdr))
		{
			pic->pic.width = LittleLong (hdr[0]);
			pic->pic.height = LittleLong (hdr[1]);
			COM_StripExtension (path, newname, sizeof(newname));
			gl.gltexture = TexMgr_LoadImage (NULL, cachename, 0, 0, SRC_EXTERNAL, NULL, newname, 0,
				texflags | TEXPREF_MIPMAP | TEXPREF_ALLOWMISSING | clampflag);
			if (gl.gltexture)
			{
				FS_fclose (&f);
				gl.sl = 0;
				gl.sh = (texflags & TEXPREF_PAD) ? (float)gl.gltexture->source_width / (float)TexMgr_PadConditional (gl.gltexture->source_width) : 1;
				gl.tl = 0;
				gl.th = (texflags & TEXPREF_PAD) ? (float)gl.gltexture->source_height / (float)TexMgr_PadConditional (gl.gltexture->source_height) : 1;
				memcpy (pic->pic.data, &gl, sizeof(glpic_t));
				return &pic->pic;
			}
			if (lmp_size >= (long)sizeof(hdr))
			{
				size_t remaining = (size_t)lmp_size - sizeof(hdr);
				byte *buf = (byte *)malloc ((size_t)lmp_size + 1);
				if (buf)
				{
					memcpy (buf, hdr, sizeof(hdr));
					if (remaining == 0 || FS_fread (buf + sizeof(hdr), 1, remaining, &f) == remaining)
					{
						buf[lmp_size] = 0;
						dat = (qpic_t *)buf;
					}
					else
					{
						free (buf);
					}
				}
			}
		}
		FS_fclose (&f);
		if (!dat)
		{
			pic->name[0] = 0;
			menu_numcachepics--;
			return NULL;
		}
		allow_external = false; // already checked external above; use the buffered LMP
	}

	if (!dat)
		dat = (qpic_t *)(packfile ? Draw_LoadMallocPackFile(path, packfile, &file_size) : COM_LoadMallocFile(path, NULL));
	if (!dat)
	{
		pic->name[0] = 0;
		menu_numcachepics--;
		return NULL;
	}
	if (packfile && file_size < sizeof(int) * 2)
		Sys_Error ("Draw_TryCachePicEx: %s from %s is too small for a qpic header",
			path, COM_SkipPath(packfile->search->purename));
	SwapPic (dat);

	// HACK HACK HACK --- we need to keep the bytes for
	// the translatable player picture just for the menu
	// configuration dialog
	if (!strcmp (path, "gfx/menuplyr.lmp"))
		memcpy (menuplyr_pixels, dat->data, dat->width*dat->height);

	pic->pic.width = dat->width;
	pic->pic.height = dat->height;
	indexed_source = dat->data;

	//Spike -- if we're loading external images, and one exists, then use that instead (but with the sizes of the lmp).
	COM_StripExtension(path, newname, sizeof(newname));
	if (allow_external && draw_load24bit && (gl.gltexture=TexMgr_LoadImage (NULL, cachename, 0, 0, SRC_EXTERNAL, NULL, newname, 0, texflags|TEXPREF_MIPMAP|TEXPREF_ALLOWMISSING|clampflag))) // woods iw add clamp
	{
		gl.sl = 0;
		gl.sh = (texflags&TEXPREF_PAD)?(float)gl.gltexture->source_width/(float)TexMgr_PadConditional(gl.gltexture->source_width):1;
		gl.tl = 0;
		gl.th = (texflags&TEXPREF_PAD)?(float)gl.gltexture->source_height/(float)TexMgr_PadConditional(gl.gltexture->source_height):1;
	}
	else
	{
		const char *source_file = path;
		src_offset_t source_offset = sizeof(int) * 2;

		if (packfile)
		{
			size_t pixel_count;
			size_t required_size;

			if (!dat->width || !dat->height ||
				dat->width > (unsigned int)INT_MAX ||
				dat->height > (unsigned int)INT_MAX ||
				dat->width > (unsigned int)INT_MAX / dat->height)
				Sys_Error ("Draw_TryCachePicEx: invalid size for %s", path);

			pixel_count = (size_t)dat->width * (size_t)dat->height;
			required_size = sizeof(int) * 2 + pixel_count;
			if (file_size < required_size)
				Sys_Error ("Draw_TryCachePicEx: %s from %s is truncated",
					path, COM_SkipPath(packfile->search->purename));

			indexed_source = (byte *)Z_Malloc ((int)pixel_count);
			memcpy(indexed_source, dat->data, pixel_count);
			source_file = "";
			source_offset = (src_offset_t)indexed_source;
		}

		gl.gltexture = TexMgr_LoadImage (NULL, cachename, dat->width, dat->height, SRC_INDEXED, indexed_source, source_file,
										  source_offset, texflags | TEXPREF_NOPICMIP | clampflag | (packfile ? TEXPREF_OWNSOURCE : 0)); //johnfitz -- TexMgr -- woods iw add clamp
		gl.sl = 0;
		gl.sh = (texflags&TEXPREF_PAD)?(float)dat->width/(float)TexMgr_PadConditional(dat->width):1; //johnfitz
		gl.tl = 0;
		gl.th = (texflags&TEXPREF_PAD)?(float)dat->height/(float)TexMgr_PadConditional(dat->height):1; //johnfitz
	}
	free (dat);
	memcpy (pic->pic.data, &gl, sizeof(glpic_t));

	return &pic->pic;
}

qpic_t	*Draw_TryCachePic (const char *path, unsigned int texflags)
{
	if (!(texflags & TEXPREF_PAD) && (texflags & TEXPREF_MIPMAP))
	{
		char wrapname[MAX_QPATH];
		q_snprintf (wrapname, sizeof(wrapname), "%s#wrap", path);
		return Draw_TryCachePicEx(wrapname, path, texflags, true, NULL);
	}
	return Draw_TryCachePicEx(path, path, texflags, true, NULL);
}

/*
================
Draw_BindPicTexture

Bind a cached picture and expose its usable texture rectangle. CSQC bitmap
fonts use this so padded atlas textures do not sample outside their image.
================
*/
qboolean Draw_BindPicTexture (qpic_t *pic, float *sl, float *tl, float *sh, float *th)
{
	glpic_t gl;

	if (!pic || pic == pic_nul)
		return false;

	// qpic_t::data has byte alignment, so copy instead of type-punning it.
	memcpy (&gl, pic->data, sizeof(gl));
	if (!gl.gltexture)
		return false;

	if (scrap_dirty)
		Scrap_Upload ();

	GL_Bind (gl.gltexture);
	*sl = gl.sl;
	*tl = gl.tl;
	*sh = gl.sh;
	*th = gl.th;
	return true;
}

static qpic_t	*Draw_TryCachePicPackageLmp (const char *path, const char *pakname, unsigned int texflags)
{
	char cachename[MAX_QPATH];
	draw_packfile_ref_t pak_ref;
	qpic_t *cached;

	q_snprintf(cachename, sizeof(cachename), "%s#%s", path, COM_SkipPath(pakname));
	cached = Draw_GetCachedPic(cachename);
	if (cached)
		return cached;

	if (!Draw_FindPackFileByPakName(pakname, path, &pak_ref))
		return NULL;

	return Draw_TryCachePicEx(cachename, path, texflags, false, &pak_ref);
}

qpic_t	*Draw_CachePic (const char *path)
{
	qpic_t *pic = Draw_TryCachePic(path, TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);
	if (!pic)
		Sys_Error ("Draw_CachePic: failed to load %s", path);
	return pic;
}

static qpic_t	*Draw_TryCacheConbackPackage (const char *pakname)
{
	return Draw_TryCachePicPackageLmp(char_hexen2 ? "gfx/menu/conback.lmp" : "gfx/conback.lmp",
		pakname, TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);
}

/* True when a loaded package of this name carries its own console background. */
qboolean Draw_PackageHasConback (const char *pakname)
{
	draw_packfile_ref_t pak_ref;

	return Draw_FindPackFileByPakName(pakname,
		char_hexen2 ? "gfx/menu/conback.lmp" : "gfx/conback.lmp", &pak_ref);
}

static qboolean Draw_IsConbackPackageName (const char *name)
{
	const char *ext = COM_FileGetExtension(name);

	return !q_strcasecmp(ext, "pak") || !q_strcasecmp(ext, "pk3");
}

/*
================
Draw_MakePic -- johnfitz -- generate pics from internal data
================
*/
qpic_t *Draw_MakePic (const char *name, int width, int height, byte *data)
{
	int flags = TEXPREF_NEAREST | TEXPREF_ALPHA | TEXPREF_PERSIST | TEXPREF_NOPICMIP | TEXPREF_PAD;
	qpic_t		*pic;
	glpic_t		gl;

	pic = (qpic_t *) Hunk_Alloc (sizeof(qpic_t) - 4 + sizeof (glpic_t));
	pic->width = width;
	pic->height = height;

	gl.gltexture = TexMgr_LoadImage (NULL, name, width, height, SRC_INDEXED, data, "", (src_offset_t)data, flags);
	gl.sl = 0;
	gl.sh = (float)width/(float)TexMgr_PadConditional(width);
	gl.tl = 0;
	gl.th = (float)height/(float)TexMgr_PadConditional(height);
	memcpy (pic->data, &gl, sizeof(glpic_t));

	return pic;
}

//==============================================================================
//
//  INIT
//
//==============================================================================

/*
===============
Draw_PreloadStartupPics -- tb

Starts decoding the replacement images the first frame draws (console font
and background, main menu) while VID_Init creates the window.
===============
*/
void Draw_PreloadStartupPics (void)
{
	static const char *menu_pics[] = {
		"gfx/conchars", "gfx/backtile", "gfx/disc", "gfx/qssmcursor",
		"gfx/mainmenu", "gfx/qplaque", "gfx/ttl_main", "gfx/menumods", "gfx/menudemos",
		"gfx/menudot1", "gfx/menudot2", "gfx/menudot3", "gfx/menudot4", "gfx/menudot5", "gfx/menudot6",
	};
	const char *names[Q_COUNTOF(menu_pics) + 1];
	int count = 0;
	size_t i;
	extern cvar_t gl_load24bit;

	if (!(gl_load24bit.value > 0 && gl_load24bit_hud.value))
		return;
	if (!scr_conback.string[0])
		names[count++] = "gfx/conback";
	for (i = 0; i < Q_COUNTOF(menu_pics); i++)
		names[count++] = menu_pics[i];
	Image_PreloadStart (names, count);
}

/*
===============
Draw_LoadPics -- johnfitz
===============
*/
void Draw_LoadPics (void)
{
	byte		*data;
	src_offset_t	offset;
	lumpinfo_t *info;
	extern cvar_t gl_load24bit;

	const unsigned int conchar_texflags = TEXPREF_UI | (premul_hud?TEXPREF_PREMULTIPLY:0)|TEXPREF_ALPHA | TEXPREF_NOPICMIP | TEXPREF_CONCHARS;	//Spike - we use nearest with 8bit, but not replacements. replacements also use mipmaps because they're just noise otherwise.

	if (gl_load24bit.value > 0 && gl_load24bit_hud.value) // woods #24bithud
		draw_load24bit = true;
	else
		draw_load24bit = false;

	char_hexen2 = false;
	custom_conchars = false;
	char_texture = NULL;
	//logical path
	if (!char_texture)
		char_texture = draw_load24bit?TexMgr_LoadImage (NULL, WADFILENAME":conchars", 0, 0, SRC_EXTERNAL, NULL, "gfx/conchars", 0, conchar_texflags | TEXPREF_MIPMAP | TEXPREF_ALLOWMISSING):NULL; // woods enable TEXPREF_MIPMAP
	//stupid quakeworldism
	if (!char_texture)
		char_texture = draw_load24bit?TexMgr_LoadImage (NULL, WADFILENAME":conchars", 0, 0, SRC_EXTERNAL, NULL, "charsets/conchars", 0, conchar_texflags | TEXPREF_MIPMAP | TEXPREF_ALLOWMISSING):NULL; // woods enable TEXPREF_MIPMAP

	custom_conchars = (char_texture != NULL); // woods (iw) #democontrols

	if (!char_texture)
	{
		data = COM_LoadMallocFile ("gfx/menu/conchars.lmp", NULL);
		if (data)
		{
			char_texture = draw_load24bit?TexMgr_LoadImage (NULL, WADFILENAME":conchars", 256, 128, SRC_INDEXED, data, "gfx/menu/conchars", 0, conchar_texflags | TEXPREF_ALLOWMISSING):NULL;
			free (data);
		}
		char_hexen2 = !!char_texture;
	}

	custom_conchars = (char_texture != NULL); // includes Hexen2 fallback for UI glyph selection
	//vanilla.
	if (!char_texture)
	{
		data = (byte *) W_GetLumpName ("conchars", &info);
		if (!data || info->size < 128*128)	Sys_Error ("Draw_LoadPics: couldn't load conchars");
		if (info->size != 128*128)			Con_Warning("Invalid size for gfx.wad conchars lump (%u, expected %u) - attempting to ignore for compat.\n", info->size, 128*128);
		else if (info->type != TYP_MIPTEX)	Con_DWarning("Invalid type for gfx.wad conchars lump - attempting to ignore for compat.\n"); //not really a miptex, but certainly NOT a qpic.
		offset = (src_offset_t)data - (src_offset_t)wad_base;
		char_texture = TexMgr_LoadImage (NULL, WADFILENAME":conchars", 128, 128, SRC_INDEXED, data,
			WADFILENAME, offset, conchar_texflags | TEXPREF_NEAREST);
	}

	draw_disc = Draw_PicFromWad ("disc");
	draw_backtile = Draw_PicFromWad2 ("backtile", TEXPREF_NOPICMIP);	//do NOT use PAD because that breaks wrapping. do NOT use alpha, because that could result in glitches.
}

/*
===============
Draw_NewGame -- johnfitz
===============
*/
static unsigned int draw_conback_cache_gen = 1;

static void Draw_ResetPics (qboolean newgame)
{
	cachepic_t	*pic;
	int			i;

	Image_PreloadRelease (); /* a new search path can contain same-sized images */

	// empty scrap and reallocate gltextures
	memset(scrap_allocated, 0, sizeof(scrap_allocated));
	memset(scrap_texels, 255, sizeof(scrap_texels));

	Scrap_Upload (); //creates 2 empty gltextures

	// empty lmp cache
	for (pic = menu_cachepics, i = 0; i < menu_numcachepics; pic++, i++)
		pic->name[0] = 0;
	menu_numcachepics = 0;
	draw_conback_cache_gen++;
	Wheel_ClearIcons ();
	if (newgame)
	{
		Draw_InvalidateLevelshots ();
		Mapshot_NewGame ();
	}

	// reload wad pics
	W_LoadWadFile (); //johnfitz -- filename is now hard-coded for honesty
	Draw_LoadPics ();
	SCR_LoadPics ();
	Sbar_InvalidatePics (); // old pic pointers dangle after the wad reload; next draw reloads them
	PR_ReloadPics(false);
}

void Draw_NewGame (void)
{
	Draw_ResetPics (true);
}

void Draw_RefreshTextures (qboolean force)
{
	extern cvar_t gl_load24bit;
	if (!force && draw_load24bit == (gl_load24bit.value > 0 && gl_load24bit_hud.value != 0))
		return;
	TexMgr_FreeTextures (TEXPREF_UI, TEXPREF_UI);
	Draw_ResetPics (false);
}

qboolean Draw_ReloadTextures(qboolean force)
{
	extern cvar_t gl_load24bit;
	// compare against the same effective state Draw_LoadPics computes; comparing the
	// cvars individually forced a full texture purge on every call when they differed
	// (e.g. gl_load24bit 0 + gl_load24bit_hud 1) // woods #24bithud
	if (draw_load24bit != (gl_load24bit.value > 0 && gl_load24bit_hud.value != 0))
		force = true;

	if (force)
	{
		// The skybox faces are kept across maps (Sky_NewMapClear) but aren't
		// TEXPREF_PERSIST, so TexMgr_NewGame frees them. Drop the sky's pointers
		// first, or it draws (and later frees) whatever reuses those records.
		Sky_ClearAll ();
		TexMgr_NewGame ();
		R_InvalidateOtherTextures ();
		if (cl.worldmodel)
			R_EnsureOtherTextures ();
		Draw_NewGame ();
#ifdef PSET_SCRIPT
		PScript_InvalidateTextures ();	//particle types' texture pointers dangle after TexMgr_NewGame
#endif

		Cache_Flush ();
		Mod_ResetAll();
		return true;
	}
	return false;
}

/*
===============
Draw_CreateWinQuakeMenuBgTex -- woods #menubgstyle (iw)

4x2 tile reproducing WinQuake's menu fade: one in four pixels kept (white,
transparent), the rest black.
===============
*/
static gltexture_t *winquakemenubg;

static void Draw_CreateWinQuakeMenuBgTex (void)
{
	static unsigned winquakemenubg_pixels[4*2] =
	{
		0x00ffffffu, 0xff000000u, 0xff000000u, 0xff000000u,
		0xff000000u, 0xff000000u, 0x00ffffffu, 0xff000000u,
	};

	winquakemenubg = TexMgr_LoadImage (NULL, "winquakemenubg", 4, 2, SRC_RGBA,
		(byte *)winquakemenubg_pixels, "", (src_offset_t)winquakemenubg_pixels,
		TEXPREF_ALPHA | TEXPREF_NEAREST | TEXPREF_PERSIST | TEXPREF_NOPICMIP);
}

/*
===============
Draw_Init -- johnfitz -- rewritten
===============
*/
void Draw_Init (void)
{
	Cvar_RegisterVariable (&scr_conalpha);

	// clear scrap and allocate gltextures
	memset(scrap_allocated, 0, sizeof(scrap_allocated));
	memset(scrap_texels, 255, sizeof(scrap_texels));

	Scrap_Upload (); //creates 2 empty textures

	// create internal pics
	pic_ins = Draw_MakePic ("ins", 8, 9, &pic_ins_data[0][0]);
	pic_ovr = Draw_MakePic ("ovr", 8, 8, &pic_ovr_data[0][0]);
	pic_nul = Draw_MakePic ("nul", 8, 8, &pic_nul_data[0][0]);
	Draw_CreateWinQuakeMenuBgTex (); // woods #menubgstyle (iw)

	// load game pics
	Draw_LoadPics ();
}

//==============================================================================
//
//  2D DRAWING
//
//==============================================================================

/*
================
Draw_CharacterQuad -- johnfitz -- seperate function to spit out verts
================
*/
void Draw_CharacterQuad (int x, int y, char num)
{
	int				row, col;
	float			frow, fcol, xsize, ysize;

	DRAW_TRACK_MENU_TEXT (y);

	if (char_hexen2)
	{
		row = (byte)num>>5;
		col = (byte)num&31;
		if (row >= 4)	//urgh... haxx...
			row += 8-4;

		xsize = 1.0/32;
		ysize = 1.0/16;
	}
	else
	{
		row = num>>4;
		col = num&15;

		xsize = ysize = 0.0625;
	}
	frow = row*ysize;
	fcol = col*xsize;

	glTexCoord2f (fcol, frow);
	glVertex2f (x, y);
	glTexCoord2f (fcol + xsize, frow);
	glVertex2f (x+8, y);
	glTexCoord2f (fcol + xsize, frow + ysize);
	glVertex2f (x+8, y+8);
	glTexCoord2f (fcol, frow + ysize);
	glVertex2f (x, y+8);
}

/*
================
Draw_Character -- johnfitz -- modified to call Draw_CharacterQuad
================
*/
void Draw_Character (int x, int y, int num)
{
	/*if (y <= -8)
		return;			// totally off screen*/ // woods alllow for negative drawing for #observerhud

	num &= 255;

	if (num == 32)
		return; //don't waste verts on spaces

	GL_Bind (char_texture);
	glBegin (GL_QUADS);

	Draw_CharacterQuad (x, y, (char) num);

	glEnd ();
}

/*
================
Draw_CharactersRGBA -- a counted run with Draw_CharacterRGBA's glyph layout
================
*/
void Draw_CharactersRGBA (int x, int y, const char *chars, int count, plcolour_t c, float alpha)
{
	int				row, col;
	float			frow, fcol, size;
	float			a = alpha * gl_menu_alpha;

	while (count > 0 && *chars == 32)
	{
		chars++;
		count--;
		x += 8;
	}
	if (count <= 0)
		return;
	DRAW_TRACK_MENU_TEXT (y);

	glEnable (GL_BLEND);

	if (c.type == 2)
		glColor4f(c.rgb[0] / 255.0, c.rgb[1] / 255.0, c.rgb[2] / 255.0, a);
	else
	{
		byte* pal = (byte*)&d_8to24table[(c.basic << 4) + 8];
		glColor4f(pal[0] / 255.0, pal[1] / 255.0, pal[2] / 255.0, a);
	}

	glDisable (GL_ALPHA_TEST);
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	GL_Bind (char_texture);
	glBegin (GL_QUADS);

	for (; count > 0; count--, chars++, x += 8)
	{
		int num = (byte)*chars;
		if (num == 32)
			continue;

		row = num >> 4;
		col = num & 15;

		frow = row * 0.0625;
		fcol = col * 0.0625;
		size = 0.0625;

		glTexCoord2f (fcol, frow);
		glVertex2f (x, y);
		glTexCoord2f (fcol + size, frow);
		glVertex2f (x + 8, y);
		glTexCoord2f (fcol + size, frow + size);
		glVertex2f (x + 8, y + 8);
		glTexCoord2f (fcol, frow + size);
		glVertex2f (x, y + 8);
	}

	glEnd();

	if (gl_menu_alpha < 1.0f)
	{
		// Leave the menu's bracketed fade state in place for subsequent draws.
		glColor4f (1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable (GL_ALPHA_TEST);
		glDisable (GL_BLEND);
		glColor4f (1, 1, 1, 1);
	}
}

void Draw_CharacterRGBA (int x, int y, int num, plcolour_t c, float alpha)
{
	char glyph = (char)(num & 255);
	Draw_CharactersRGBA (x, y, &glyph, 1, c, alpha);
}

void Draw_BeginCharacterBatch (drawcharbatch_t *batch)
{
	batch->active = false;
	batch->rgba = false;
}

void Draw_BeginCharacterBatchRGBA (drawcharbatch_t *batch, plcolour_t colour, float alpha)
{
	Draw_BeginCharacterBatch (batch);
	batch->rgba = true;
	batch->colour = colour;
	batch->alpha = alpha;
}

void Draw_BatchCharacter (drawcharbatch_t *batch, int x, int y, int num)
{
	num &= 255;
	if (num == 32)
		return;
	DRAW_TRACK_MENU_TEXT (y);

	if (!batch->active)
	{
		if (batch->rgba)
		{
			const plcolour_t *c = &batch->colour;
			float alpha = batch->alpha * gl_menu_alpha;
			glEnable (GL_BLEND);
			if (c->type == 2)
				glColor4f (c->rgb[0] / 255.0f, c->rgb[1] / 255.0f, c->rgb[2] / 255.0f, alpha);
			else
			{
				const byte *pal = (const byte *)&d_8to24table[(c->basic << 4) + 8];
				glColor4f (pal[0] / 255.0f, pal[1] / 255.0f, pal[2] / 255.0f, alpha);
			}
			glDisable (GL_ALPHA_TEST);
			glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		}
		GL_Bind (char_texture);
		glBegin (GL_QUADS);
		batch->active = true;
	}

	if (batch->rgba)
	{
		// Match Draw_CharacterRGBA's 16x16 layout, including with Hexen II fonts.
		float s = (num & 15) * 0.0625f, t = (num >> 4) * 0.0625f;
		glTexCoord2f (s, t);
		glVertex2f (x, y);
		glTexCoord2f (s + 0.0625f, t);
		glVertex2f (x + 8, y);
		glTexCoord2f (s + 0.0625f, t + 0.0625f);
		glVertex2f (x + 8, y + 8);
		glTexCoord2f (s, t + 0.0625f);
		glVertex2f (x, y + 8);
	}
	else
		Draw_CharacterQuad (x, y, (char)num);
}

void Draw_EndCharacterBatch (drawcharbatch_t *batch)
{
	if (!batch->active)
		return;
	glEnd ();
	batch->active = false;
	if (!batch->rgba)
		return;

	if (gl_menu_alpha < 1.0f)
		glColor4f (1, 1, 1, gl_menu_alpha);
	else
	{
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable (GL_ALPHA_TEST);
		glDisable (GL_BLEND);
		glColor4f (1, 1, 1, 1);
	}
}

void Draw_Character_Rotation (int x, int y, int num, int rotation) // woods #movementkeys
{
	num &= 255;

	if (num == 32)
		return; // don't waste verts on spaces

	GL_Bind(char_texture);
	glPushMatrix(); // Save the current transformation state

	glTranslatef(x + 4, y + 4, 0); // Move the center of rotation to the character's center

	glRotatef(rotation, 0, 0, 1); // Rotate clockwise by using a positive angle

	if (rotation == 360 || rotation == -360) 
		glScalef(-1, 1, 1); // Flip horizontally

	glTranslatef(-4, -4, 0); // Move back by the offset

	glBegin(GL_QUADS);

	int row, col;
	float frow, fcol, size;

	row = num >> 4;
	col = num & 15;

	frow = row * 0.0625;
	fcol = col * 0.0625;
	size = 0.0625;

	// Normal rendering
	glTexCoord2f(fcol, frow);
	glVertex2f(0, 0);
	glTexCoord2f(fcol + size, frow);
	glVertex2f(8, 0);
	glTexCoord2f(fcol + size, frow + size);
	glVertex2f(8, 8);
	glTexCoord2f(fcol, frow + size);
	glVertex2f(0, 8);

	glEnd();

	glPopMatrix(); // Restore the previous transformation state
}

/*
================
Draw_String -- johnfitz -- modified to call Draw_CharacterQuad
================
*/
void Draw_String (int x, int y, const char *str)
{
	//if (y <= -8) // woods enabled for more printing options #varmatchclock
	//	return;			// totally off screen

	GL_Bind (char_texture);
	glBegin (GL_QUADS);

	while (*str)
	{
		if (*str != 32) //don't waste verts on spaces
			Draw_CharacterQuad (x, y, *str);
		str++;
		x += 8;
	}

	glEnd ();
}

/*
================
Draw_StringMasked -- M_Print's alternate glyph bank, batched as one string
================
*/
void Draw_StringMasked (int x, int y, const char *str)
{
	GL_Bind (char_texture);
	glBegin (GL_QUADS);
	for (; *str; str++, x += 8)
	{
		int num = (*str + 128) & 255;
		if (num != 32)
			Draw_CharacterQuad (x, y, (char)num);
	}
	glEnd ();
}

/*
================
Draw_StringRGBA -- woods
================
*/
void Draw_StringRGBA (int x, int y, const char* str, plcolour_t c, float alpha)
{
	//if (y <= -8) // woods enabled for more printing options #varmatchclock
	//	return;			// totally off screen

	alpha *= gl_menu_alpha;
	glEnable(GL_BLEND);

	if (c.type == 2)
		glColor4f(c.rgb[0] / 255.0, c.rgb[1] / 255.0, c.rgb[2] / 255.0, alpha);
	else
	{
		byte* pal = (byte*)&d_8to24table[(c.basic << 4) + 8];
		glColor4f(pal[0] / 255.0, pal[1] / 255.0, pal[2] / 255.0, alpha);
	}

	glDisable(GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	GL_Bind(char_texture);
	glBegin(GL_QUADS);

	while (*str)
	{
		if (*str != 32) //don't waste verts on spaces
			Draw_CharacterQuad(x, y, *str);
		str++;
		x += 8;
	}

	glEnd();

	if (gl_menu_alpha < 1.0f)
	{
		glColor4f(1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable(GL_ALPHA_TEST);
		glDisable(GL_BLEND);
		glColor4f(1, 1, 1, 1);
	}
}

static void Draw_BoostAccentRGB(int* r, int* g, int* b) // woods #goldtext
{
	int maxc = q_max(*r, q_max(*g, *b));
	if (maxc <= 0) return;

	// Tunables: tiny lift so darks don't stay muddy, and a gentle gain.
	const float gain = 1.5f; // ~+12% brightness
	const int   lift = 8;     // add a small floor

	// Compute target brightness and derive a uniform scale factor.
	int target = (int)(maxc * gain + 0.5f) + lift;
	if (target > 255) target = 255;
	if (target < maxc) target = maxc; // never dim

	float f = (float)target / (float)maxc;
	*r = q_min(255, (int)(*r * f + 0.5f));
	*g = q_min(255, (int)(*g * f + 0.5f));
	*b = q_min(255, (int)(*b * f + 0.5f));
}

static qboolean Draw_ComputeConcharsCharColor(plcolour_t* result, int char_index, qboolean boost) // woods #goldtext #cursorcolor
{
	gltexture_t* texture = char_texture;
	byte* data = NULL;
	byte* pixel_data = NULL;
	size_t pixel_capacity = 0;
	qboolean free_data = false;
	qboolean release_hunk = false;
	int hunk_mark = 0;
	enum srcformat format;
	int width, height;

	if (!texture)
		return false;

	width = texture->source_width;
	height = texture->source_height;
	if (width <= 0 || height <= 0)
		return false;

	format = texture->source_format;

	if (format == SRC_INDEXED)
	{
		if (char_hexen2)
			return false;

		size_t expected_size = (size_t)width * height;
		size_t bytes_read = 0;

		if (!expected_size)
			return false;

		if (texture->source_file[0] && texture->source_offset)
		{
			fshandle_t f;

			if (COM_FOpenFile(texture->source_file, &f, NULL) == -1)
				return false;

			data = (byte*)Q_malloc(expected_size + 8);
			if (FS_fseek(&f, (long)texture->source_offset, SEEK_CUR) != 0)
			{
				FS_fclose(&f);
				free(data);
				return false;
			}

			bytes_read = FS_fread(data, 1, expected_size + 8, &f);

			FS_fclose(&f);

			if (bytes_read < expected_size)
			{
				free(data);
				return false;
			}
			free_data = true;
		}
		else if (!texture->source_file[0] && texture->source_offset)
		{
			data = (byte*)texture->source_offset;
			bytes_read = expected_size;
		}
		else
		{
			return false;
		}

		pixel_data = data;
		pixel_capacity = bytes_read ? bytes_read : expected_size;

		if (pixel_capacity >= expected_size + 8)
		{
			unsigned int stored_w = 0, stored_h = 0;
			memcpy(&stored_w, pixel_data, sizeof(stored_w));
			memcpy(&stored_h, pixel_data + sizeof(stored_w), sizeof(stored_h));
			stored_w = LittleLong(stored_w);
			stored_h = LittleLong(stored_h);

			if (stored_w == (unsigned int)width && stored_h == (unsigned int)height)
			{
				pixel_data += sizeof(stored_w) + sizeof(stored_h);
				pixel_capacity -= sizeof(stored_w) + sizeof(stored_h);
			}
		}

		if (pixel_capacity < expected_size)
			goto cleanup;
	}
	else
	{
		int load_width = width;
		int load_height = height;
		enum srcformat loaded_format = format;
		qboolean malloced = false;

		hunk_mark = Hunk_LowMark();
		release_hunk = true;
		data = Image_LoadImage(texture->source_file, &load_width, &load_height, &loaded_format, &malloced);
		if (!data)
		{
			Hunk_FreeToLowMark(hunk_mark);
			return false;
		}

		width = load_width;
		height = load_height;
		format = loaded_format;

		if (malloced)
			free_data = true;

		pixel_data = data;
		pixel_capacity = (format == SRC_RGBA) ? ((size_t)width * height * 4u) : ((size_t)width * height);
	}

	if (!pixel_data)
	{
		if (release_hunk)
			Hunk_FreeToLowMark(hunk_mark);
		return false;
	}

	{
		int cell_width = width / 16;
		int cell_height = height / 16;
		int x0, y0;

		if (cell_width <= 0 || cell_height <= 0)
			goto cleanup;

		if (char_index < 0 || char_index >= 256)
			goto cleanup;

		x0 = (char_index & 15) * cell_width;
		y0 = (char_index >> 4) * cell_height;

		if (format == SRC_INDEXED)
		{
			unsigned int counts[256];
			unsigned int sum_r[256];
			unsigned int sum_g[256];
			unsigned int sum_b[256];
			unsigned int best_count = 0;
			int best_value = -1;
			int best_sat = -1;
			int best_r = 0, best_g = 0, best_b = 0;
			int brightest_value = 0;

			memset(counts, 0, sizeof(counts));
			memset(sum_r, 0, sizeof(sum_r));
			memset(sum_g, 0, sizeof(sum_g));
			memset(sum_b, 0, sizeof(sum_b));

			for (int py = 0; py < cell_height; ++py)
			{
				int y = y0 + py;
				if (y >= height)
					continue;

				byte* row_ptr = pixel_data + y * width;

				for (int px = 0; px < cell_width; ++px)
				{
					int x = x0 + px;
					byte index;
					byte* rgba;
					int r, g, b;

					if (x >= width)
						continue;

					index = row_ptr[x];
					if (!index)
						continue;

					rgba = (byte*)&d_8to24table_conchars[index];
					if (!rgba[3])
						continue;

					r = rgba[0];
					g = rgba[1];
					b = rgba[2];

					if (r <= 16 && g <= 16 && b <= 16)
						continue;

					{
						int value = q_max(r, q_max(g, b));

						if (value > brightest_value)
							brightest_value = value;
					}

					counts[index]++;
					sum_r[index] += (unsigned int)r;
					sum_g[index] += (unsigned int)g;
					sum_b[index] += (unsigned int)b;
				}
			}

			for (int i = 0; i < 256; ++i)
			{
				unsigned int count = counts[i];

				if (!count)
					continue;

				int r = (int)((sum_r[i] + count / 2) / count);
				int g = (int)((sum_g[i] + count / 2) / count);
				int b = (int)((sum_b[i] + count / 2) / count);
				int maxc = q_max(r, q_max(g, b));
				int minc = q_min(r, q_min(g, b));
				int sat = maxc - minc;

				if (maxc > best_value ||
					(maxc == best_value && count > best_count) ||
					(maxc == best_value && count == best_count && sat > best_sat))
				{
					best_count = count;
					best_value = maxc;
					best_sat = sat;
					best_r = r;
					best_g = g;
					best_b = b;
				}
			}

			if (best_count > 0)
			{
				if (best_sat < 8)
					goto cleanup;

				int best_max = q_max(best_r, q_max(best_g, best_b));

				if (brightest_value > best_max && best_max > 0)
				{
					int scale = brightest_value;
					int r = (best_r * scale + best_max / 2) / best_max;
					int g = (best_g * scale + best_max / 2) / best_max;
					int b = (best_b * scale + best_max / 2) / best_max;

					if (r > 255)
						r = 255;
					if (g > 255)
						g = 255;
					if (b > 255)
						b = 255;

					best_r = r;
					best_g = g;
					best_b = b;
				}

				// Final gentle brightness boost (only for accent text, not cursor)
				if (boost)
					Draw_BoostAccentRGB(&best_r, &best_g, &best_b);

				result->type = 2;
				result->rgb[0] = (byte)best_r;
				result->rgb[1] = (byte)best_g;
				result->rgb[2] = (byte)best_b;
				result->basic = 0;

				if (free_data)
					free(data);
				if (release_hunk)
					Hunk_FreeToLowMark(hunk_mark);
				return true;
			}
		}
		else if (format == SRC_RGBA)
		{
			enum { bucket_count = 16 * 16 * 16 };
			unsigned int counts[bucket_count];
			unsigned int sum_r[bucket_count];
			unsigned int sum_g[bucket_count];
			unsigned int sum_b[bucket_count];
			unsigned int best_count = 0;
			int best_sat = -1;
			int best_r = 0, best_g = 0, best_b = 0;
			int brightest_value = 0;

			memset(counts, 0, sizeof(counts));
			memset(sum_r, 0, sizeof(sum_r));
			memset(sum_g, 0, sizeof(sum_g));
			memset(sum_b, 0, sizeof(sum_b));

				for (int py = 0; py < cell_height; ++py)
				{
					int y = y0 + py;
					if (y >= height)
						continue;

					for (int px = 0; px < cell_width; ++px)
					{
						int x = x0 + px;
						byte* rgba;
						byte a;
						int r, g, b;
						int bucket;

						if (x >= width)
							continue;

					rgba = pixel_data + ((y * width + x) << 2);
						a = rgba[3];
						if (!a)
							continue;

						r = rgba[0];
						g = rgba[1];
						b = rgba[2];

						if (r <= 16 && g <= 16 && b <= 16)
							continue;

						{
							int value = q_max(r, q_max(g, b));

							if (value > brightest_value)
								brightest_value = value;
						}

						bucket = ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
						counts[bucket]++;
						sum_r[bucket] += (unsigned int)r;
						sum_g[bucket] += (unsigned int)g;
						sum_b[bucket] += (unsigned int)b;
					}
				}

			for (int i = 0; i < bucket_count; ++i)
			{
				unsigned int count = counts[i];

				if (!count)
					continue;

				int r = (int)((sum_r[i] + count / 2) / count);
				int g = (int)((sum_g[i] + count / 2) / count);
				int b = (int)((sum_b[i] + count / 2) / count);
				int maxc = q_max(r, q_max(g, b));
				int minc = q_min(r, q_min(g, b));
				int sat = maxc - minc;

				if (count > best_count || (count == best_count && sat > best_sat))
				{
					best_count = count;
					best_sat = sat;
					best_r = r;
					best_g = g;
					best_b = b;
				}
			}

			if (best_count > 0)
			{
				if (best_sat < 8)
					goto cleanup;

				int best_max = q_max(best_r, q_max(best_g, best_b));

				if (brightest_value > best_max && best_max > 0)
				{
					int scale = brightest_value;
					int r = (best_r * scale + best_max / 2) / best_max;
					int g = (best_g * scale + best_max / 2) / best_max;
					int b = (best_b * scale + best_max / 2) / best_max;

					if (r > 255)
						r = 255;
					if (g > 255)
						g = 255;
					if (b > 255)
						b = 255;

					best_r = r;
					best_g = g;
					best_b = b;
				}

				// Final gentle brightness boost (only for accent text, not cursor)
				if (boost)
					Draw_BoostAccentRGB(&best_r, &best_g, &best_b);

				result->type = 2;
				result->rgb[0] = (byte)best_r;
				result->rgb[1] = (byte)best_g;
				result->rgb[2] = (byte)best_b;
				result->basic = 0;

				if (free_data)
					free(data);
				if (release_hunk)
					Hunk_FreeToLowMark(hunk_mark);
				return true;
			}
		}
	}

cleanup:
	if (free_data && data)
		free(data);
	if (release_hunk)
		Hunk_FreeToLowMark(hunk_mark);

	return false;
}

/*
================
Draw_GetConcharsColorByIndex_Internal -- woods #cursorcolor #goldtext #nadecount
Core function for sampling conchars colors with unified caching.
  index: 0=white, 1=red, 2=gold
  boost: true for HUD accent colors (brighter), false for cursor/timer
================
*/
static plcolour_t Draw_GetConcharsColorByIndex_Internal(int index, qboolean boost)
{
	// Cache slots: 0-2 = non-boosted, 3-5 = boosted
	static plcolour_t cached_colors[6];
	static qboolean cached_valid[6] = { false, false, false, false, false, false };
	static unsigned int cached_texnum = 0;
	static unsigned short cached_crc = 0;
	static unsigned int cached_width = 0;
	static unsigned int cached_height = 0;
	static char cached_source[MAX_QPATH];
	static qboolean cache_initialized = false;

	static const int char_indices[3] = { CHAR_WHITE_ZERO, CHAR_RED_ZERO, CHAR_GOLD_ZERO };
	static const plcolour_t default_colors[3] = {
		{ .type = 2, .rgb = { 0xFC, 0xFC, 0xFC }, .basic = 0 }, // white
		{ .type = 2, .rgb = { 0xFC, 0x00, 0x00 }, .basic = 0 }, // red
		{ .type = 2, .rgb = { 0xF6, 0xC2, 0x2C }, .basic = 0 }  // gold
	};

	if (index < 0 || index > 2)
		index = 0;

	int cache_index = boost ? (index + 3) : index;

	gltexture_t* texture = char_texture;

	if (!texture)
	{
		if (!cached_valid[cache_index])
			cached_colors[cache_index] = default_colors[index];
		return cached_colors[cache_index];
	}
	// Check if texture changed - invalidate all caches
	if (!cache_initialized || cached_texnum != texture->texnum ||
		cached_crc != texture->source_crc ||
		cached_width != texture->source_width ||
		cached_height != texture->source_height ||
		strcmp(cached_source, texture->source_file))
	{
		for (int i = 0; i < 6; i++)
			cached_valid[i] = false;
		cached_texnum = texture->texnum;
		cached_crc = texture->source_crc;
		cached_width = texture->source_width;
		cached_height = texture->source_height;
		q_strlcpy(cached_source, texture->source_file, sizeof(cached_source));
		cache_initialized = true;
	}

	// Compute color if not cached
	if (!cached_valid[cache_index])
	{
		plcolour_t color;

		if (!Draw_ComputeConcharsCharColor(&color, char_indices[index], boost))
			color = default_colors[index];

		cached_colors[cache_index] = color;
		cached_valid[cache_index] = true;
	}

	return cached_colors[cache_index];
}

/*
================
Draw_GetConcharsAccentColor -- woods #goldtext
Returns gold accent color with brightness boost for HUD elements
================
*/
plcolour_t Draw_GetConcharsAccentColor(void)
{
	return Draw_GetConcharsColorByIndex_Internal(2, true); // gold with boost
}

/*
================
Draw_GetConcharsCursorColor -- woods #cursorcolor
Returns cursor color based on con_cursorcolor cvar (0=white, 1=red, 2=gold)
================
*/
plcolour_t Draw_GetConcharsCursorColor(void)
{
	int index = (int)con_cursorcolor.value;
	if (index < 0 || index > 2)
		index = 0;
	return Draw_GetConcharsColorByIndex_Internal(index, false);
}

/*
================
Draw_GetConcharsCursorColorByIndex -- woods #nadecount
Returns cursor color for a specific index (0=white, 1=red, 2=gold)
================
*/
plcolour_t Draw_GetConcharsCursorColorByIndex(int index)
{
	return Draw_GetConcharsColorByIndex_Internal(index, false);
}

/*
================
Draw_StringAnimatedDots -- woods
Draws "..." with animated opacity cycling through each dot -- woods
================
*/
void Draw_StringAnimatedDots(int x, int y, const char* str)
{
	if (!str || strlen(str) != 3) return; // Only works for 3-character strings like "..."

	static double last_time = 0;
	static int current_dot = 0;
	static double dot_timer = 0;

	const double DOT_CYCLE_TIME = 0.7; // Time for each dot to be fully bright
	const float MIN_ALPHA = 0.1f;
	const float MAX_ALPHA = 1.0f;

	// Update timing
	if (realtime - last_time > DOT_CYCLE_TIME) {
		current_dot = (current_dot + 1) % 3;
		last_time = realtime;
		dot_timer = 0;
	}
	dot_timer = realtime - last_time;

	glEnable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	GL_Bind(char_texture);
	glBegin(GL_QUADS);

	// Draw each dot with appropriate alpha
	for (int i = 0; i < 3; i++) {
		float alpha;

		if (i == current_dot) {
			// Current dot: fade in to full brightness
			float progress = dot_timer / DOT_CYCLE_TIME;
			alpha = MIN_ALPHA + (MAX_ALPHA - MIN_ALPHA) * progress;
		}
		else if (i == (current_dot + 2) % 3) {
			// Previous dot: fade out from full brightness
			float progress = dot_timer / DOT_CYCLE_TIME;
			alpha = MAX_ALPHA - (MAX_ALPHA - MIN_ALPHA) * progress;
		}
		else {
			// Other dots: dim
			alpha = MIN_ALPHA;
		}

		glColor4f(1.0f, 1.0f, 1.0f, alpha * gl_menu_alpha);

		if (str[i] != 32) // don't waste verts on spaces
			Draw_CharacterQuad(x + i * 8, y, str[i]);
	}

	glEnd();

	if (gl_menu_alpha < 1.0f)
	{
		glColor4f(1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable(GL_ALPHA_TEST);
		glDisable(GL_BLEND);
		glColor4f(1, 1, 1, 1);
	}
}

/*
================
Draw_RestoreStringState -- woods
Shared tail for the tinted/animated string drawers.
================
*/
static void Draw_RestoreStringState (void)
{
	if (gl_menu_alpha < 1.0f)
	{
		glColor4f (1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable (GL_ALPHA_TEST);
		glDisable (GL_BLEND);
		glColor4f (1, 1, 1, 1);
	}
}

/*
================
Draw_SweepBand -- woods
Per-glyph math for Draw_StringGradientSweep: where the sweep head sits relative
to a glyph centre, as a 0..1 in-band mix, a bell shaped highlight, and a tail.
================
*/
static void Draw_SweepBand (float cx, float t, float cycle_w, float sweep_span, float tail_span,
							float* out_mix, float* out_highlight, float* out_tail)
{
	float	mix = 0.0f, highlight = 0.0f, tail = 0.0f;
	float	d = cx - t;

	if (d < 0.0f)
		d += cycle_w;

	// inside-band mix (0..1), using smoothstep for soft edges
	if (d >= 0.0f && d <= sweep_span)
	{
		float u = CLAMP(0.0f, d / sweep_span, 1.0f);
		float centered;

		mix = u * u * (3.0f - 2.0f * u);

		centered = 1.0f - fabsf(u - 0.5f) * 2.0f; // 0 at edges, 1 at center
		if (centered > 0.0f)
			highlight = centered * centered; // 0..1, bell-like
	}

	// trailing tail (0..1), behind the sweep head
	if (tail_span > 0.0f)
	{
		float wrap = cycle_w - d;
		if (wrap > 0.0f && wrap <= tail_span)
		{
			float u = CLAMP(0.0f, 1.0f - (wrap / tail_span), 1.0f);
			tail = u * u * (3.0f - 2.0f * u);
		}
	}

	*out_mix = mix;
	*out_highlight = highlight;
	*out_tail = tail;
}

/*
================
Draw_StringGradientSweep -- woods
Unmasked: white → palette(128) red with a bright core + warm tail.
Masked  : baseline EXACT red; sweep LIGHTENS toward white (no base alpha boost).
================
*/
void Draw_StringGradientSweep(int x, int y, const char* str, float speed, float span_px, float alpha, qboolean masked)
{
	static qboolean start_time_set = false;
	static double start_time = 0.0;
	double sweep_time;

	if (!str || !*str) return;

	const int   char_w = 8;
	const int   len = (int)strlen(str);
	if (!len) return;

	const float total_px = (float)(len * char_w);
	if (total_px <= 0.0f) return;

	const float sweep_span = (span_px <= 0.0f) ? 1.0f : span_px;
	const float cycle_w = total_px + sweep_span;
	if (cycle_w <= 0.0f) return;

	sweep_time = Sys_DoubleTime();
	if (!start_time_set)
	{
		start_time = sweep_time;
		start_time_set = true;
	}
	sweep_time -= start_time;
	if (sweep_time < 0.0)
		sweep_time = 0.0;

	const float px_speed = q_max(0.0f, speed);
	const float t = (px_speed > 0.0f) ? fmodf((float)(sweep_time * px_speed), cycle_w) : 0.0f;

	// palette[128] sample for Quake red
	byte* red = (byte*)&d_8to24table[128];
	const float red_r = red[0] / 255.0f;
	const float red_g = red[1] / 255.0f;
	const float red_b = red[2] / 255.0f;

	const float draw_alpha = CLAMP(0.0f, alpha, 1.0f) * gl_menu_alpha;

	// Tunables (in-function “knobs”)
	const float glow_strength_unmasked = 0.20f;   // extra pop at the center of the band (unmasked only)
	const float alpha_boost_unmasked = 0.25f;   // alpha lift in the bright core (unmasked only)
	const float tail_span_factor = 0.35f;   // tail length as fraction of sweep_span

	const float masked_add_gain = 0.40f;   // how much additive lift the masked sweep gives
	const float masked_tail_gain = 0.10f;   // subtle trailing lift for masked
	const float tail_span = q_max(4.0f, sweep_span * tail_span_factor);

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	GL_Bind(char_texture);
	glBegin(GL_QUADS);

	for (int i = 0; i < len; ++i)
	{
		unsigned char ch = (unsigned char)str[i];
		float mix, highlight, tail;
		int glyph;

		if (ch == 32)
			continue;

		Draw_SweepBand ((float)(i * char_w + char_w * 0.5f), t, cycle_w, sweep_span, tail_span,
						&mix, &highlight, &tail);

		glyph = masked ? ((int)ch + 128) & 255 : (int)ch;

		if (!masked)
		{
			// UNMASKED (white font): white -> red, plus bright core + warm tail.
			float r = (1.0f - mix) + mix * red_r;
			float g = (1.0f - mix) + mix * red_g;
			float b = (1.0f - mix) + mix * red_b;
			float final_alpha = draw_alpha;

			if (highlight > 0.0f)
			{
				float glow = highlight * glow_strength_unmasked;
				r = CLAMP(0.0f, r + glow, 1.0f);
				g = CLAMP(0.0f, g + glow * 0.5f, 1.0f);
				b = CLAMP(0.0f, b + glow * 0.5f, 1.0f);
				final_alpha = CLAMP(0.0f, draw_alpha * (1.0f + highlight * alpha_boost_unmasked), 1.0f);
			}

			if (tail > 0.0f)
			{
				float fade = tail * 0.15f;
				r = CLAMP(0.0f, r + fade, 1.0f);
				g = CLAMP(0.0f, g + fade * 0.35f, 1.0f);
				b = CLAMP(0.0f, b + fade * 0.35f, 1.0f);
			}

			glColor4f(r, g, b, final_alpha);
		}
		else
		{
			// MASKED (red font): baseline EXACT red (color=white under MODULATE).
			glColor4f(1.0f, 1.0f, 1.0f, draw_alpha);
		}

		Draw_CharacterQuad(x + i * char_w, y, (char)glyph);
	}

	glEnd();

	if (masked)
	{
		// MASKED: one batched additive pass lifts brightness where the sweep/tail falls.
		qboolean batching = false;

		for (int i = 0; i < len; ++i)
		{
			unsigned char ch = (unsigned char)str[i];
			float mix, highlight, tail, add_amt;

			if (ch == 32)
				continue;

			Draw_SweepBand ((float)(i * char_w + char_w * 0.5f), t, cycle_w, sweep_span, tail_span,
							&mix, &highlight, &tail);

			add_amt = highlight * masked_add_gain + tail * masked_tail_gain;
			if (add_amt <= 0.0f)
				continue;

			if (!batching)
			{
				glBlendFunc(GL_SRC_ALPHA, GL_ONE); // additive
				glBegin(GL_QUADS);
				batching = true;
			}

			glColor4f(1.0f, 1.0f, 1.0f, CLAMP(0.0f, add_amt * draw_alpha, 1.0f));
			Draw_CharacterQuad(x + i * char_w, y, (char)(((int)ch + 128) & 255));
		}

		if (batching)
		{
			glEnd();
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		}
	}

	Draw_RestoreStringState ();
}


/*
=============
Draw_ScaledPicAlpha -- woods #observerhud #eyemouse
=============
*/
void Draw_ScaledPicAlpha (int x, int y, qpic_t* pic, float scale, float alpha)
{
	if (!pic)
		return;

	glpic_t storage, *gl = &storage;

	if (scrap_dirty)
		Scrap_Upload();
	if ((uintptr_t)pic->data < 0x1000)
		return;
	memcpy (gl, pic->data, sizeof(*gl));

	float width = pic->width * scale;
	float height = pic->height * scale;

	glEnable(GL_BLEND);

	glColor4f(1, 1, 1, alpha * gl_menu_alpha);

	glDisable(GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	GL_Bind(gl->gltexture);
	glBegin(GL_QUADS);
	glTexCoord2f(gl->sl, gl->tl);
	glVertex2f(x, y);
	glTexCoord2f(gl->sh, gl->tl);
	glVertex2f(x + width, y);
	glTexCoord2f(gl->sh, gl->th);
	glVertex2f(x + width, y + height);
	glTexCoord2f(gl->sl, gl->th);
	glVertex2f(x, y + height);
	glEnd();

	if (gl_menu_alpha < 1.0f)
	{
		glColor4f(1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable(GL_ALPHA_TEST);
		glDisable(GL_BLEND);
	}
}

/*
=============
Draw_ScaledPic -- woods #shownet
=============
*/
void Draw_ScaledPic (int x, int y, qpic_t *pic, float scale)
{
	if (!pic || scale <= 0.0f)
		return;

	glpic_t storage, *gl = &storage;

	if (scrap_dirty)
		Scrap_Upload ();
	if ((uintptr_t)pic->data < 0x1000)
		return;
	memcpy (gl, pic->data, sizeof(*gl));

	GL_Bind (gl->gltexture);
	glBegin (GL_QUADS);
	glTexCoord2f (gl->sl, gl->tl);
	glVertex2f (x, y);
	glTexCoord2f (gl->sh, gl->tl);
	glVertex2f (x + (int)pic->width * scale, y);
	glTexCoord2f (gl->sh, gl->th);
	glVertex2f (x + (int)pic->width * scale, y + (int)pic->height * scale);
	glTexCoord2f (gl->sl, gl->th);
	glVertex2f (x, y + (int)pic->height * scale);
	glEnd ();
}

/*
=============
Draw_Pic -- johnfitz -- modified
=============
*/
void Draw_Pic (int x, int y, qpic_t *pic)
{
	if (!pic) return; // woods (iw) #democontrols

	glpic_t storage, *gl = &storage;

	if (scrap_dirty)
		Scrap_Upload ();
	if ((uintptr_t)pic->data < 0x1000) // woods (iw) #democontrols
		return;
	memcpy (gl, pic->data, sizeof(*gl));

	GL_Bind (gl->gltexture);
	glBegin (GL_QUADS);
	glTexCoord2f (gl->sl, gl->tl);
	glVertex2f (x, y);
	glTexCoord2f (gl->sh, gl->tl);
	glVertex2f (x+(int)pic->width, y);
	glTexCoord2f (gl->sh, gl->th);
	glVertex2f (x+(int)pic->width, y+(int)pic->height);
	glTexCoord2f (gl->sl, gl->th);
	glVertex2f (x, y+(int)pic->height);
	glEnd ();
}

void Draw_BeginPicBatch (drawpicbatch_t *batch)
{
	batch->active = false;
	batch->started = false;
	batch->blend = false;
	batch->alpha = 1.0f;
	batch->texture = NULL;
}

void Draw_BeginPicBatchAlpha (drawpicbatch_t *batch, float alpha)
{
	Draw_BeginPicBatch (batch);
	batch->blend = true;
	batch->alpha = alpha;
}

void Draw_BatchPic (drawpicbatch_t *batch, int x, int y, qpic_t *pic)
{
	glpic_t gl;

	if (!pic || (uintptr_t)pic->data < 0x1000)
		return;

	if (scrap_dirty)
	{
		if (batch->active)
		{
			glEnd ();
			batch->active = false;
			batch->texture = NULL;
		}
		Scrap_Upload ();
	}

	memcpy (&gl, pic->data, sizeof(gl));

	if (!batch->started)
	{
		if (batch->blend)
		{
			if (premul_hud)
				glColor4f (batch->alpha, batch->alpha, batch->alpha, batch->alpha);
			else
			{
				glDisable (GL_ALPHA_TEST);
				glEnable (GL_BLEND);
				glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				glColor4f (1.0f, 1.0f, 1.0f, batch->alpha);
			}
		}
		batch->started = true;
	}

	if (!batch->active || batch->texture != (void *)gl.gltexture)
	{
		if (batch->active)
			glEnd ();
		GL_Bind (gl.gltexture);
		glBegin (GL_QUADS);
		batch->active = true;
		batch->texture = (void *)gl.gltexture;
	}

	glTexCoord2f (gl.sl, gl.tl);
	glVertex2f (x, y);
	glTexCoord2f (gl.sh, gl.tl);
	glVertex2f (x + (int)pic->width, y);
	glTexCoord2f (gl.sh, gl.th);
	glVertex2f (x + (int)pic->width, y + (int)pic->height);
	glTexCoord2f (gl.sl, gl.th);
	glVertex2f (x, y + (int)pic->height);
}

void Draw_EndPicBatch (drawpicbatch_t *batch)
{
	if (batch->active)
	{
		glEnd ();
		batch->active = false;
		batch->texture = NULL;
	}
	if (batch->started && batch->blend)
	{
		if (premul_hud)
			glColor4f (1.0f, 1.0f, 1.0f, 1.0f);
		else
		{
			glColor4f (1.0f, 1.0f, 1.0f, 1.0f);
			glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
			glDisable (GL_BLEND);
			glEnable (GL_ALPHA_TEST);
		}
	}
	batch->started = false;
}

/*
=============
Draw_PicRGBA -- woods #cursorcolor
Draws a qpic with color modulation
=============
*/
void Draw_PicRGBA (int x, int y, qpic_t *pic, plcolour_t c, float alpha)
{
	if (!pic) return;

	glpic_t storage, *gl = &storage;

	if (scrap_dirty)
		Scrap_Upload ();
	if ((uintptr_t)pic->data < 0x1000)
		return;
	memcpy (gl, pic->data, sizeof(*gl));

	glEnable (GL_BLEND);

	float red, green, blue;
	if (c.type == 2) {
		red = c.rgb[0] / 255.0f;
		green = c.rgb[1] / 255.0f;
		blue = c.rgb[2] / 255.0f;
	}
	else {
		byte* pal = (byte*)&d_8to24table[(c.basic << 4) + 8];
		red = pal[0] / 255.0f;
		green = pal[1] / 255.0f;
		blue = pal[2] / 255.0f;
	}

	glDisable (GL_ALPHA_TEST);
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glColor4f (red, green, blue, alpha * gl_menu_alpha);

	GL_Bind (gl->gltexture);
	glBegin (GL_QUADS);
	glTexCoord2f (gl->sl, gl->tl);
	glVertex2f (x, y);
	glTexCoord2f (gl->sh, gl->tl);
	glVertex2f (x+(int)pic->width, y);
	glTexCoord2f (gl->sh, gl->th);
	glVertex2f (x+(int)pic->width, y+(int)pic->height);
	glTexCoord2f (gl->sl, gl->th);
	glVertex2f (x, y+(int)pic->height);
	glEnd ();

	if (gl_menu_alpha < 1.0f)
	{
		glColor4f (1.0f, 1.0f, 1.0f, gl_menu_alpha);
	}
	else
	{
		glColor4f (1.0f, 1.0f, 1.0f, 1.0f);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable (GL_ALPHA_TEST);
		glDisable (GL_BLEND);
	}
}

/*
=============
Draw_Pic_RGBA_Outline -- woods #varmatchclock
=============
*/
void Draw_Pic_RGBA_Outline (int x, int y, qpic_t* pic, plcolour_t c, float alpha, float outlineThickness)
{
	if (!pic) return;

	glpic_t storage, *gl = &storage;

	if (scrap_dirty)
		Scrap_Upload();
	if ((uintptr_t)pic->data < 0x1000)
		return;
	memcpy (gl, pic->data, sizeof(*gl));

	glEnable(GL_BLEND);

	float red, green, blue;
	if (c.type == 2) {
		red = c.rgb[0] / 255.0;
		green = c.rgb[1] / 255.0;
		blue = c.rgb[2] / 255.0;
	}
	else {
		byte* pal = (byte*)&d_8to24table[(c.basic << 4) + 8];
		red = pal[0] / 255.0;
		green = pal[1] / 255.0;
		blue = pal[2] / 255.0;
	}

	glDisable(GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	{
		float a = alpha * gl_menu_alpha;

		// Draw the outline by drawing a slightly larger quad behind the original
		glColor4f(0.0f, 0.0f, 0.0f, a);
		GL_Bind(gl->gltexture);
		glBegin(GL_QUADS);
		glTexCoord2f(gl->sl, gl->tl); glVertex2f(x - outlineThickness, y - outlineThickness);
		glTexCoord2f(gl->sh, gl->tl); glVertex2f(x + (int)pic->width + outlineThickness, y - outlineThickness);
		glTexCoord2f(gl->sh, gl->th); glVertex2f(x + (int)pic->width + outlineThickness, y + (int)pic->height + outlineThickness);
		glTexCoord2f(gl->sl, gl->th); glVertex2f(x - outlineThickness, y + (int)pic->height + outlineThickness);
		glEnd();

		// Draw the filled quad
		glColor4f(red, green, blue, a);
		glBegin(GL_QUADS);
		glTexCoord2f(gl->sl, gl->tl); glVertex2f(x, y);
		glTexCoord2f(gl->sh, gl->tl); glVertex2f(x + (int)pic->width, y);
		glTexCoord2f(gl->sh, gl->th); glVertex2f(x + (int)pic->width, y + (int)pic->height);
		glTexCoord2f(gl->sl, gl->th); glVertex2f(x, y + (int)pic->height);
		glEnd();
	}

	if (gl_menu_alpha < 1.0f)
	{
		glColor4f(1.0f, 1.0f, 1.0f, gl_menu_alpha);
	}
	else
	{
		glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnable(GL_ALPHA_TEST);
		glDisable(GL_BLEND);
	}
}

// woods #sbarstyles for qw hud

void Draw_SubPics_QW (qpic_t *pic, const drawsubpic_t *rects, int count)
{
	glpic_t gl;
	float oldw, oldh;
	int i;

	if (!pic || count <= 0)
		return;
	if (scrap_dirty)
		Scrap_Upload ();
	if ((uintptr_t)pic->data < 0x1000)
		return;
	memcpy (&gl, pic->data, sizeof(gl));
	GL_Bind (gl.gltexture);
	oldw = gl.sh - gl.sl;
	oldh = gl.th - gl.tl;

	glBegin (GL_QUADS);
	for (i = 0; i < count; ++i)
	{
		const drawsubpic_t *rect = &rects[i];
		float sl = gl.sl + (rect->ofsx * oldw) / pic->width;
		float sh = sl + (rect->w * oldw) / pic->width;
		float tl = gl.tl + (rect->ofsy * oldh) / pic->height;
		float th = tl + (rect->h * oldh) / pic->height;

		glTexCoord2f (sl, tl);
		glVertex2f (rect->x, rect->y);
		glTexCoord2f (sh, tl);
		glVertex2f (rect->x + rect->w, rect->y);
		glTexCoord2f (sh, th);
		glVertex2f (rect->x + rect->w, rect->y + rect->h);
		glTexCoord2f (sl, th);
		glVertex2f (rect->x, rect->y + rect->h);
	}
	glEnd ();
}

void Draw_SubPic (float x, float y, float w, float h, qpic_t *pic, float s1, float t1, float s2, float t2)
{
	float sl, tl, sh, th;

	s2 += s1;
	t2 += t1;

	if (!Draw_BindPicTexture(pic, &sl, &tl, &sh, &th))
		return;
	glBegin (GL_QUADS);
	glTexCoord2f (sl*(1-s1) + s1*sh, tl*(1-t1) + t1*th);
	glVertex2f (x, y);
	glTexCoord2f (sl*(1-s2) + s2*sh, tl*(1-t1) + t1*th);
	glVertex2f (x+w, y);
	glTexCoord2f (sl*(1-s2) + s2*sh, tl*(1-t2) + t2*th);
	glVertex2f (x+w, y+h);
	glTexCoord2f (sl*(1-s1) + s1*sh, tl*(1-t2) + t2*th);
	glVertex2f (x, y+h);
	glEnd ();
}

/*
================
Draw_SubPicAlpha
================
*/
void Draw_SubPicAlpha (float x, float y, float w, float h, qpic_t *pic, float s1, float t1, float s2, float t2, float alpha)
{
	glEnable (GL_BLEND);
	glDisable (GL_ALPHA_TEST);
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glColor4f (1, 1, 1, alpha * gl_menu_alpha);
	Draw_SubPic (x, y, w, h, pic, s1, t1, s2, t2);
	Draw_RestoreStringState ();
}

//Spike -- this is for CSQC to do fancy drawing.
void Draw_PicPolygon(qpic_t *pic, unsigned int numverts, polygonvert_t *verts)
{
	float sl, tl, sh, th;

	if (!Draw_BindPicTexture(pic, &sl, &tl, &sh, &th))
		return;
	glBegin (GL_TRIANGLE_FAN);
	while (numverts --> 0)
	{
		glColor4fv(verts->rgba);
		glTexCoord2f (sl*(1-verts->st[0]) + verts->st[0]*sh, tl*(1-verts->st[1]) + verts->st[1]*th);
		glVertex2f(verts->xy[0], verts->xy[1]);
		verts++;
	}
	glEnd ();
}

extern cvar_t scr_concolor; // woods #concolor

/*
================
Draw_ConsoleBackground -- johnfitz -- rewritten -- woods #concolor #conback
================
*/
void Draw_ConsoleBackground (void)
{
	static char      last_conback[MAX_QPATH] = "";
	static qboolean  reported_missing = false;
	static qboolean  reported_blocked = false; /* scr_conback ignored due to gl_load24bit 0 */
	static qpic_t   *cached_conback_pic = NULL;
	static unsigned int cached_conback_gen = 0;
	static qboolean  cached_conback_load24bit = false;
	static qboolean  cached_conback_hexen2 = false;
	float alpha;
	plcolour_t conback_color;
	const char* conback_str = scr_concolor.string;
	float r, g, b;
	byte* rgb_temp;
	byte  rgb[3];
	int use_default;

	/* Parse the scr_concolor cvar. */
	conback_color = CL_PLColours_Parse(conback_str);

	/* Track scr_conback changes so we only warn once per new value. */
	if (strcmp(last_conback, scr_conback.string) != 0) {
		q_strlcpy(last_conback, scr_conback.string, sizeof(last_conback));
		reported_missing = false;
		reported_blocked = false;
		cached_conback_gen = 0;
	}

	use_default =
		(conback_color.type == 0) ||
		(conback_color.type == 2 &&
			conback_color.rgb[0] == 0xFF &&
			conback_color.rgb[1] == 0xFF &&
			conback_color.rgb[2] == 0xFF);

	GL_SetCanvas (CANVAS_CONSOLE); // Ensure we're drawing on the console canvas

	{
		float preview_frac;
		if (M_WantsConsole (&preview_frac))
			alpha = scr_conalpha.value * preview_frac;
		else
			alpha = (con_forcedup) ? 1.0f : scr_conalpha.value;
	}
	if (alpha <= 0.0f)
		return;

	if (use_default)
	{
		qpic_t *pic = NULL;
		qboolean force_package = Draw_IsConbackPackageName(scr_conback.string);

		if (cached_conback_gen == draw_conback_cache_gen &&
			cached_conback_load24bit == draw_load24bit &&
			cached_conback_hexen2 == char_hexen2 &&
			cached_conback_pic != NULL)
		{
			pic = cached_conback_pic;
		}
		else if (force_package)
		{
			pic = Draw_TryCacheConbackPackage(scr_conback.string);
			if (!pic && !reported_missing)
			{
				Con_Printf("Console background package not found: %s:%s\n",
					scr_conback.string, char_hexen2 ? "gfx/menu/conback.lmp" : "gfx/conback.lmp");
				reported_missing = true;
			}
		}
		else
		{
			/* Decide whether the user override is allowed. */
			qboolean allow_user_img = false;
			if (scr_conback.string[0])
			{
				const char *ext = COM_FileGetExtension(scr_conback.string);
				if (ext && !q_strcasecmp(ext, "lmp"))
				{
					allow_user_img = true; /* always allow .lmp */
				}
				else if (draw_load24bit)
				{
					allow_user_img = true; /* global hi-res allowed? */
				}
				else if (!reported_blocked)
				{
					Con_Printf("Console background ignored: gl_load24bit is 0 (only .lmp allowed).\n");
					reported_blocked = true;
				}
			}

			/* Try user-specified override first (if allowed & non-empty). */
			if (allow_user_img)
			{
				char path[MAX_QPATH];
				char temp_path[MAX_QPATH];
				char base_path[MAX_QPATH];   /* original user string */
				char base_nopfx[MAX_QPATH];  /* ext stripped copy    */
				static const char *ext_full[] = { ".png", ".tga", ".jpg", ".jpeg", ".dds", ".pcx", ".lmp" };
				static const char *ext_lmp[] = { ".lmp" };
				const char **extensions = draw_load24bit ? ext_full : ext_lmp;
				int num_extensions = draw_load24bit ? (int)Q_COUNTOF(ext_full) : 1;
				int i;
				qboolean found_file = false;

				q_strlcpy(temp_path, scr_conback.string, sizeof(temp_path));
				q_strlcpy(base_path, scr_conback.string, sizeof(base_path));
				q_strlcpy(base_nopfx, scr_conback.string, sizeof(base_nopfx));

				/* If user gave extension, try exactly that. */
				if (COM_FileGetExtension(temp_path))
				{
					if (!Q_strncmp(temp_path, "gfx/", 4))
						q_strlcpy(path, temp_path, sizeof(path));
					else
						q_snprintf(path, sizeof(path), "gfx/%s", temp_path);

					if (COM_FileExists(path, NULL))
					{
						pic = Draw_TryCachePic(path, TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);
						found_file = true;
					}
				}

				/* No ext (or missing file)? Try allowed extensions. */
				if (!pic)
				{
					COM_StripExtension(base_nopfx, base_nopfx, sizeof(base_nopfx));
					for (i = 0; i < num_extensions && !pic; i++)
					{
						if (!Q_strncmp(base_nopfx, "gfx/", 4))
							q_snprintf(path, sizeof(path), "%s%s", base_nopfx, extensions[i]);
						else
							q_snprintf(path, sizeof(path), "gfx/%s%s", base_nopfx, extensions[i]);

						if (COM_FileExists(path, NULL))
						{
							pic = Draw_TryCachePic(path, TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);
							found_file = true;
							break;
						}
					}
				}

				/* Inform user once (only when we actually searched). */
				if (!found_file && !reported_missing)
				{
					char msg[1024];
					size_t ofs = 0;

					reported_missing = true; /* guard early */

					ofs += q_snprintf(msg + ofs, sizeof(msg) - ofs,
						"Console background file not found: %s (tried: ",
						scr_conback.string);

					if (COM_FileGetExtension(base_path))
					{
						if (!Q_strncmp(base_path, "gfx/", 4))
							ofs += q_snprintf(msg + ofs, sizeof(msg) - ofs, "%s", base_path);
						else
							ofs += q_snprintf(msg + ofs, sizeof(msg) - ofs, "gfx/%s", base_path);
					}
					else
					{
						for (i = 0; i < num_extensions; i++)
						{
							if (i > 0)
								ofs += q_snprintf(msg + ofs, sizeof(msg) - ofs, ", ");
							if (!Q_strncmp(base_nopfx, "gfx/", 4))
								ofs += q_snprintf(msg + ofs, sizeof(msg) - ofs, "%s%s", base_nopfx, extensions[i]);
							else
								ofs += q_snprintf(msg + ofs, sizeof(msg) - ofs, "gfx/%s%s", base_nopfx, extensions[i]);
						}
					}
					q_snprintf(msg + ofs, sizeof(msg) - ofs, ")\n");
					Con_Printf("%s", msg);
				}
			}

		}

		/* Fallback to the engine default console background. */
		if (!pic)
			pic = Draw_CachePic(char_hexen2 ? "gfx/menu/conback.lmp" : "gfx/conback.lmp");

		cached_conback_pic = pic;
		cached_conback_gen = draw_conback_cache_gen;
		cached_conback_load24bit = draw_load24bit;
		cached_conback_hexen2 = char_hexen2;

		pic->width = vid.conwidth;
		pic->height = vid.conheight;

		if (alpha < 1.0f)
		{
			if (premul_hud)
				glColor4f (alpha,alpha,alpha,alpha);
			else
			{
				glEnable (GL_BLEND);
				glDisable (GL_ALPHA_TEST);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

				glColor4f (1,1,1,alpha);
			}
		}

		Draw_Pic (0, 0, pic);

		if (alpha < 1.0f)
		{
			if (!premul_hud)
			{
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
				glEnable (GL_ALPHA_TEST);
				glDisable (GL_BLEND);
			}
			glColor4f (1,1,1,1);
		}

		return;
	}

	rgb_temp = CL_PLColours_ToRGB(&conback_color);

	if (rgb_temp) // copy the RGB values to a local array to ensure safe usage
	{
		rgb[0] = rgb_temp[0];
		rgb[1] = rgb_temp[1];
		rgb[2] = rgb_temp[2];

		r = rgb[0] / 255.0f;
		g = rgb[1] / 255.0f;
		b = rgb[2] / 255.0f;
	}
	else
	{
		r = g = b = 0.0f; // fallback to black if RGB conversion fails
	}

	// Set the color with alpha
	glColor4f(r, g, b, alpha);

	// Enable blending for transparency
	glEnable (GL_BLEND);
	glDisable(GL_TEXTURE_2D); // Disable texture rendering

	// Draw a filled quad covering the console area
	glBegin(GL_QUADS);
	glVertex2f(0, 0);
	glVertex2f(vid.conwidth, 0);
	glVertex2f(vid.conwidth, vid.conheight);
	glVertex2f(0, vid.conheight);
	glEnd();

	// Reset OpenGL states
	glEnable(GL_TEXTURE_2D); // Re-enable textures
	glDisable(GL_BLEND);
	glColor4f(1, 1, 1, 1); // Reset color
}

/*
=============
Draw_TileClear

This repeats a 64*64 tile graphic to fill the screen around a sized down
refresh window.
=============
*/
void Draw_TileClear (int x, int y, int w, int h)
{
	glpic_t storage, *gl = &storage;

	memcpy (gl, draw_backtile->data, sizeof(*gl));

	glColor4f (1,1,1, gl_menu_alpha);
	GL_Bind (gl->gltexture);
	glBegin (GL_QUADS);
	glTexCoord2f (x/64.0, y/64.0);
	glVertex2f (x, y);
	glTexCoord2f ( (x+w)/64.0, y/64.0);
	glVertex2f (x+w, y);
	glTexCoord2f ( (x+w)/64.0, (y+h)/64.0);
	glVertex2f (x+w, y+h);
	glTexCoord2f ( x/64.0, (y+h)/64.0 );
	glVertex2f (x, y+h);
	glEnd ();
}

/*
=============
Draw_Fill

Fills a box of pixels with a single color
=============
*/
void Draw_Fill (int x, int y, int w, int h, int c, float alpha) //johnfitz -- added alpha
{
	byte *pal = (byte *)d_8to24table; //johnfitz -- use d_8to24table instead of host_basepal

	glDisable (GL_TEXTURE_2D);
	glEnable (GL_BLEND); //johnfitz -- for alpha
	glDisable (GL_ALPHA_TEST); //johnfitz -- for alpha
	glColor4f (pal[c*4]/255.0, pal[c*4+1]/255.0, pal[c*4+2]/255.0, alpha * gl_menu_alpha); //johnfitz -- added alpha

	glBegin (GL_QUADS);
	glVertex2f (x,y);
	glVertex2f (x+w, y);
	glVertex2f (x+w, y+h);
	glVertex2f (x, y+h);
	glEnd ();

	glEnable (GL_TEXTURE_2D);
	if (gl_menu_alpha < 1.0f)
	{
		glColor4f (1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glColor3f (1,1,1);
		glDisable (GL_BLEND); //johnfitz -- for alpha
		glEnable (GL_ALPHA_TEST); //johnfitz -- for alpha
	}
}
static GLuint draw_round_program;
static GLint draw_round_color_loc;
static GLint draw_round_min_loc;
static GLint draw_round_max_loc;
static GLint draw_round_feather_loc;
static GLint draw_round_corners_loc;
static qboolean draw_round_init_attempted;

static void Draw_AddRoundedCornerVerts (float cx, float cy, float radius, float startangle, float endangle, int segments)
{
	int i;

	if (segments < 1)
		segments = 1;

	for (i = 1; i <= segments; ++i)
	{
		float t = startangle + (endangle - startangle) * ((float)i / (float)segments);
		glVertex2f (cx + cosf(t) * radius, cy + sinf(t) * radius);
	}
}

static qboolean Draw_InitRoundedShader (void)
{
	static const GLchar *vertSource =
		"varying vec2 vPos;\n"
		"void main(void) {\n"
		"	gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n"
		"	vPos = gl_Vertex.xy;\n"
		"}\n";
	static const GLchar *fragSource =
		"uniform vec4 uColor;\n"
		"uniform vec2 uMin;\n"
		"uniform vec2 uMax;\n"
		"uniform float uFeather;\n"
		"uniform vec4 uCornerRadius;\n"
		"varying vec2 vPos;\n"
		"void main(void) {\n"
		"	vec2 halfSize = 0.5 * (uMax - uMin);\n"
		"	vec2 center = 0.5 * (uMax + uMin);\n"
		"	vec2 offset = vPos - center;\n"
		"	float cornerRadius = (offset.x >= 0.0) ? ((offset.y >= 0.0) ? uCornerRadius.z : uCornerRadius.y) : ((offset.y >= 0.0) ? uCornerRadius.w : uCornerRadius.x);\n"
		"	vec2 local = abs(offset) - (halfSize - vec2(cornerRadius));\n"
		"	float dist = length(max(local, vec2(0.0))) - cornerRadius;\n"
		"	float alpha = uColor.a;\n"
		"	if (cornerRadius > 0.0) {\n"
		"		float feather = max(uFeather, 0.0001);\n"
		"		alpha *= clamp(1.0 - dist / feather, 0.0, 1.0);\n"
		"	}\n"
		"	if (alpha <= 0.0)\n"
		"		discard;\n"
		"	gl_FragColor = vec4(uColor.rgb, alpha);\n"
		"}\n";
	GLuint program;

	if (draw_round_program)
		return true;

	// Prevent recursive init attempts if GL_CreateProgram logs errors.
	if (draw_round_init_attempted)
		return false;
	draw_round_init_attempted = true;

	if (!gl_glsl_able || !GL_UseProgramFunc || !GL_Uniform4fFunc || !GL_Uniform2fFunc || !GL_Uniform1fFunc)
		return false;

	program = GL_CreateProgram (vertSource, fragSource, 0, NULL);
	if (!program)
		return false;

	draw_round_color_loc = GL_GetUniformLocation (&program, "uColor");
	draw_round_min_loc = GL_GetUniformLocation (&program, "uMin");
	draw_round_max_loc = GL_GetUniformLocation (&program, "uMax");
	draw_round_feather_loc = GL_GetUniformLocation (&program, "uFeather");
	draw_round_corners_loc = GL_GetUniformLocation (&program, "uCornerRadius");

	if (!program)
		return false;

	draw_round_program = program;

	return true;
}

void Draw_ShutdownGL (void)
{
	/* Called during context loss/restart; object names are already invalid. */
	draw_round_program = 0;
	draw_round_color_loc = draw_round_min_loc = draw_round_max_loc = -1;
	draw_round_feather_loc = draw_round_corners_loc = -1;
	draw_round_init_attempted = false;
}

static void Draw_ResolvePlayerColour (const plcolour_t *c, float alpha, float rgba[4])
{
	if (c->type == 2)
	{
		rgba[0] = c->rgb[0] / 255.0f;
		rgba[1] = c->rgb[1] / 255.0f;
		rgba[2] = c->rgb[2] / 255.0f;
	}
	else
	{
		byte *pal = (byte *)&d_8to24table[(c->basic<<4) + 8];
		rgba[0] = pal[0] / 255.0f;
		rgba[1] = pal[1] / 255.0f;
		rgba[2] = pal[2] / 255.0f;
	}
	rgba[3] = alpha;
}

void Draw_FillPlayer (int x, int y, int w, int h, plcolour_t c, float alpha)
{
	glDisable (GL_TEXTURE_2D);
	glEnable (GL_BLEND); //johnfitz -- for alpha
	glDisable (GL_ALPHA_TEST); //johnfitz -- for alpha
	if (c.type == 2)
		glColor4f (c.rgb[0]/255.0f, c.rgb[1]/255.0f, c.rgb[2]/255.0f, alpha * gl_menu_alpha); //johnfitz -- added alpha
	else
	{
		byte *pal = (byte *)&d_8to24table[(c.basic<<4) + 8]; //johnfitz -- use d_8to24table instead of host_basepal
		glColor4f (pal[0]/255.0f, pal[1]/255.0f, pal[2]/255.0f, alpha * gl_menu_alpha); //johnfitz -- added alpha
	}

	glBegin (GL_QUADS);
	glVertex2f (x,y);
	glVertex2f (x+w, y);
	glVertex2f (x+w, y+h);
	glVertex2f (x, y+h);
	glEnd ();

	glEnable (GL_TEXTURE_2D);
	if (gl_menu_alpha < 1.0f)
	{
		glColor4f (1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glColor3f (1,1,1);
		glDisable (GL_BLEND); //johnfitz -- for alpha
		glEnable (GL_ALPHA_TEST); //johnfitz -- for alpha
	}
}

void Draw_Fill_Plus_Radius (int x, int y, int w, int h, plcolour_t c, float alpha, qboolean roundcorners, unsigned char roundmask, float radius)
{
	Draw_Fill_Ex (x, y, w, h, c, alpha, roundcorners, roundmask, radius, 1.0f);
}

void Draw_Fill_Ex (int x, int y, int w, int h, plcolour_t c, float alpha, qboolean roundcorners, unsigned char roundmask, float radius, float feather)
{
	float colour[4];
	Draw_ResolvePlayerColour (&c, alpha, colour);
	Draw_FillRoundedRGBA (x, y, w, h, colour, roundcorners, roundmask, radius, feather);
}

// Float coordinates and colours preserve CSQC's subpixel layout and fades.
void Draw_FillRoundedRGBA (float x, float y, float w, float h, const float rgba[4], qboolean roundcorners, unsigned char roundmask, float radius, float feather)
{
	qboolean use_rounding;
	float left, right, top, bottom;
	float colour[4];
	float radius_tl = 0.0f, radius_tr = 0.0f, radius_br = 0.0f, radius_bl = 0.0f;
	qboolean shader_ready = false;

	if (roundcorners && !roundmask)
		roundmask = DRAW_CORNERS_ALL;

	use_rounding = roundcorners && roundmask;

	if (w <= 0 || h <= 0)
		return;

	if (use_rounding)
	{
		float smallest = q_min((float)w, (float)h);

		// Auto-calculate radius if negative.
		if (radius < 0.0f)
			radius = 0.25f * smallest;

		// Clamp to half the smallest dimension.
		if (radius > 0.5f * smallest)
			radius = 0.5f * smallest;

		if (radius < 0.5f)
			use_rounding = false;
		else
			shader_ready = Draw_InitRoundedShader ();
	}

	glDisable (GL_TEXTURE_2D);
	glEnable (GL_BLEND);
	glDisable (GL_ALPHA_TEST);

	memcpy (colour, rgba, sizeof(colour));
	colour[3] *= gl_menu_alpha;

	left = (float)x;
	top = (float)y;
	right = (float)(x + w);
	bottom = (float)(y + h);

	if (use_rounding)
	{
		radius_tl = (roundmask & DRAW_CORNER_TL) ? radius : 0.0f;
		radius_tr = (roundmask & DRAW_CORNER_TR) ? radius : 0.0f;
		radius_br = (roundmask & DRAW_CORNER_BR) ? radius : 0.0f;
		radius_bl = (roundmask & DRAW_CORNER_BL) ? radius : 0.0f;

		if (!radius_tl && !radius_tr && !radius_br && !radius_bl)
			use_rounding = false;
	}

	if (!use_rounding)
	{
		glColor4fv (colour);

		glBegin (GL_QUADS);
		glVertex2f (left, top);
		glVertex2f (right, top);
		glVertex2f (right, bottom);
		glVertex2f (left, bottom);
		glEnd ();
	}
	else if (shader_ready)
	{
		GL_UseProgramFunc (draw_round_program);
		GL_Uniform4fFunc (draw_round_color_loc, colour[0], colour[1], colour[2], colour[3]);
		GL_Uniform2fFunc (draw_round_min_loc, left, top);
		GL_Uniform2fFunc (draw_round_max_loc, right, bottom);
		GL_Uniform1fFunc (draw_round_feather_loc, feather);
		GL_Uniform4fFunc (draw_round_corners_loc, radius_tl, radius_tr, radius_br, radius_bl);

		glBegin (GL_QUADS);
		glVertex2f (left, top);
		glVertex2f (right, top);
		glVertex2f (right, bottom);
		glVertex2f (left, bottom);
		glEnd ();

		GL_UseProgramFunc (0);
	}
	else
	{
		// Fallback: triangle fan approximation.
		int segments = (int)ceilf(q_min(radius * 1.5f, 16.0f));
		float top_left_x = left + radius_tl;
		float top_right_x = right - radius_tr;
		float right_bottom_y = bottom - radius_br;
		float bottom_left_x = left + radius_bl;
		float left_top_y = top + radius_tl;
		float cx, cy;

		segments = bound(2, segments, 16);

		glColor4fv (colour);

		glBegin (GL_TRIANGLE_FAN);
		cx = (left + right) * 0.5f;
		cy = (top + bottom) * 0.5f;
		glVertex2f (cx, cy);

		glVertex2f (top_left_x, top);
		glVertex2f (top_right_x, top);
		if (radius_tr > 0.0f)
			Draw_AddRoundedCornerVerts (right - radius_tr, top + radius_tr, radius_tr, -0.5f * (float)M_PI, 0.0f, segments);
		else
			glVertex2f (right, top);

		glVertex2f (right, right_bottom_y);
		if (radius_br > 0.0f)
			Draw_AddRoundedCornerVerts (right - radius_br, bottom - radius_br, radius_br, 0.0f, 0.5f * (float)M_PI, segments);
		else
			glVertex2f (right, bottom);

		glVertex2f (bottom_left_x, bottom);
		if (radius_bl > 0.0f)
			Draw_AddRoundedCornerVerts (left + radius_bl, bottom - radius_bl, radius_bl, 0.5f * (float)M_PI, (float)M_PI, segments);
		else
			glVertex2f (left, bottom);

		glVertex2f (left, left_top_y);
		if (radius_tl > 0.0f)
			Draw_AddRoundedCornerVerts (left + radius_tl, top + radius_tl, radius_tl, (float)M_PI, 1.5f * (float)M_PI, segments);
		else
			glVertex2f (left, top);

		glVertex2f (top_left_x, top);
		glEnd ();
	}

	glEnable (GL_TEXTURE_2D);
	if (gl_menu_alpha < 1.0f)
	{
		glColor4f (1, 1, 1, gl_menu_alpha);
	}
	else
	{
		glColor3f (1,1,1);
		glDisable (GL_BLEND);
		glEnable (GL_ALPHA_TEST);
	}
}

/*
================
Draw_FadeScreen -- johnfitz -- revised
================
*/
void Draw_FadeScreen (void)
{
	Draw_FadeScreen_Rect_Alpha (0.f, 0.f, (float)glwidth, (float)glheight, 0.5f);
}

void Draw_FadeScreen_Alpha (float alpha)
{
	if (alpha <= 0.f)
		return;

	GL_SetCanvas (CANVAS_DEFAULT);

	glEnable (GL_BLEND);
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable (GL_ALPHA_TEST);
	glDisable (GL_TEXTURE_2D);
	glColor4f (0, 0, 0, alpha);
	glBegin (GL_QUADS);

	glVertex2f (0,0);
	glVertex2f (glwidth, 0);
	glVertex2f (glwidth, glheight);
	glVertex2f (0, glheight);

	glEnd ();
	glColor4f (1,1,1,1);
	glEnable (GL_TEXTURE_2D);
	glEnable (GL_ALPHA_TEST);
	glDisable (GL_BLEND);

	Sbar_Changed();
}

/*
================
Draw_GetMenuBgStyle -- woods #menubgstyle (iw)
================
*/
static int Draw_GetMenuBgStyle (void)
{
	int softemu;

	if (scr_menubgstyle.value >= 0.f)
		return CLAMP (0, (int)scr_menubgstyle.value, MENUBG_NUMTYPES - 1);

	softemu = CLAMP (0, (int)r_softemu.value, 3);
	if (softemu >= 3)
		return MENUBG_DOSQUAKE;
	if (softemu == 2)
		return MENUBG_WINQUAKE_SCALED;
	if (softemu == 1)
		return MENUBG_WINQUAKE;
	return MENUBG_GLQUAKE;
}

static void Draw_FadeQuad (float x0, float y0, float x1, float y1, float smax, float tmax)
{
	glBegin (GL_QUADS);
	glTexCoord2f (x0 * smax, y0 * tmax);
	glVertex2f (x0, y0);
	glTexCoord2f (x1 * smax, y0 * tmax);
	glVertex2f (x1, y0);
	glTexCoord2f (x1 * smax, y1 * tmax);
	glVertex2f (x1, y1);
	glTexCoord2f (x0 * smax, y1 * tmax);
	glVertex2f (x0, y1);
	glEnd ();
}

/*
================
Draw_FadeScreen_Rect_Alpha -- woods #menubgstyle (iw): menu fade honouring scr_menubgstyle

Coordinates are default-canvas pixels.
================
*/
void Draw_FadeScreen_Rect_Alpha (float x0, float y0, float x1, float y1, float alpha)
{
	int type;
	float s;

	if (alpha <= 0.f)
		return;

	type = Draw_GetMenuBgStyle ();
	if ((type == MENUBG_WINQUAKE || type == MENUBG_WINQUAKE_SCALED) && !winquakemenubg)
		type = MENUBG_GLQUAKE;

	GL_SetCanvas (CANVAS_DEFAULT);

	glEnable (GL_BLEND);
	glDisable (GL_ALPHA_TEST);

	if (type == MENUBG_DOSQUAKE)
	{
		glDisable (GL_TEXTURE_2D);

		// first pass: palette-style warm tint (multiply)
		glBlendFunc (GL_ZERO, GL_SRC_COLOR);
		s = 1.f - CLAMP (0.f, alpha, 0.5f) * 2.f;
		glColor4f (LERP (0.56f, 1.f, s), LERP (0.43f, 1.f, s), LERP (0.13f, 1.f, s), 1.f);
		Draw_FadeQuad (x0, y0, x1, y1, 0.f, 0.f);

		// second pass: dark brown overlay
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		s = CLAMP (0.f, alpha, 1.f);
		s = (sqrtf (s) + s) * 0.5f; // ~0.6 at the default 0.5 menu fade
		glColor4f (0.095f, 0.08f, 0.045f, s);
		Draw_FadeQuad (x0, y0, x1, y1, 0.f, 0.f);

		glEnable (GL_TEXTURE_2D);
	}
	else if (type == MENUBG_WINQUAKE || type == MENUBG_WINQUAKE_SCALED)
	{
		float scale = 1.f;

		if (type == MENUBG_WINQUAKE_SCALED)
		{
			scale = q_min ((float)glwidth / 320.0f, (float)glheight / 200.0f);
			scale = CLAMP (1.0f, scr_menuscale.value, scale);
			scale = floorf (scale);
		}

		GL_Bind (winquakemenubg);
		if (alpha >= 0.5f)
		{
			glBlendFunc (GL_ZERO, GL_SRC_COLOR);
			s = 2.f - q_min (1.f, alpha) * 2.f;
			glColor4f (s, s, s, 1.f);
		}
		else
		{
			glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			glColor4f (0.f, 0.f, 0.f, alpha * 2.f);
		}
		// one texel per (scaled) screen pixel, anchored to the screen origin
		Draw_FadeQuad (x0, y0, x1, y1,
			1.f / (winquakemenubg->width * scale), 1.f / (winquakemenubg->height * scale));
	}
	else // MENUBG_GLQUAKE
	{
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDisable (GL_TEXTURE_2D);
		glColor4f (0.f, 0.f, 0.f, alpha);
		Draw_FadeQuad (x0, y0, x1, y1, 0.f, 0.f);
		glEnable (GL_TEXTURE_2D);
	}

	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f (1,1,1,1);
	glEnable (GL_ALPHA_TEST);
	glDisable (GL_BLEND);

	Sbar_Changed();
}

/*
================
Draw_GetMenuCanvas -- woods

Geometry of CANVAS_MENU. The classic menu was a 640x200-unit viewport placed
so its first 320 units sat centered on screen, with pixel sizes truncated the
way glViewport truncates floats; those truncations are reproduced here so the
full-window canvas maps menu units to the same pixels as before.
================
*/
void Draw_GetMenuCanvas (menucanvas_t *mc)
{
	float s, sx, sy;
	int oy_top;

	if (glwidth <= 0 || glheight <= 0)
	{
		// minimized or not yet sized: report the classic slot at scale 1
		// rather than feeding zero divisors to glOrtho and the menu bounds
		mc->scale = 1.0f;
		mc->ox = mc->oy_bottom = 0;
		mc->slot_w = 640;
		mc->slot_h = 200;
		mc->left = 0.0f;
		mc->right = 320.0f;
		mc->top = 0.0f;
		mc->bottom = 200.0f;
		return;
	}

	s = q_min ((float)glwidth / 320.0f, (float)glheight / 200.0f);
	s = CLAMP (1.0f, scr_menuscale.value, s);

	mc->scale = s;
	mc->ox = (int)((glwidth - 320 * s) / 2);
	mc->oy_bottom = (int)((glheight - 200 * s) / 2);
	mc->slot_w = (int)(640 * s);
	mc->slot_h = (int)(200 * s);

	sx = mc->slot_w / 640.0f;
	sy = mc->slot_h / 200.0f;
	oy_top = glheight - mc->oy_bottom - mc->slot_h;

	mc->left = -mc->ox / sx;
	mc->right = (glwidth - mc->ox) / sx;
	mc->top = -oy_top / sy;
	mc->bottom = (glheight - oy_top) / sy;
}

/*
================
Draw_GetCanvasTransform -- woods #mousemenu (iw)
================
*/
qboolean Draw_GetCanvasTransform(canvastype canvas, vrect_t *bounds, vrect_t *viewport)
{
	float s;

	if (!bounds || !viewport)
		return false;

	memset(bounds, 0, sizeof(*bounds));
	memset(viewport, 0, sizeof(*viewport));

	switch (canvas)
	{
	case CANVAS_MENU:
	{
		// The canvas now covers the whole window, but this reference rect
		// still describes its classic 640x200 slot: the mapping is linear,
		// so callers converting menu coords to pixels (and back) stay exact
		// for points outside the slot too.
		menucanvas_t mc;
		Draw_GetMenuCanvas (&mc);
		bounds->x = 0;
		bounds->y = 0;
		bounds->width = 640;
		bounds->height = 200;
		viewport->x = glx + mc.ox;
		viewport->y = gly + mc.oy_bottom;
		viewport->width = mc.slot_w;
		viewport->height = mc.slot_h;
		return true;
	}

	case CANVAS_NETGRAPH: // woods #netgraph
		s = CLAMP(1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
		bounds->width = glwidth / s;
		bounds->height = glheight / s;
		viewport->x = glx;
		viewport->y = gly;
		viewport->width = glwidth;
		viewport->height = glheight;
		return true;

	case CANVAS_SBAR2:
		s = CLAMP(1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
		bounds->x = 0;
		bounds->y = 0;
		bounds->width = 320;
		bounds->height = 270;
		viewport->x = glx + (glwidth - 320 * s) / 2;
		viewport->y = gly;
		viewport->width = 320 * s;
		viewport->height = 270 * s;
		return true;

	default:
		return false;
	}
}

/*
================
Draw_WindowToCanvasExact

Keeps the fraction, for controls finer than one canvas unit
================
*/
qboolean Draw_WindowToCanvasExact(canvastype canvas, int win_x, int win_y, float *canvas_x, float *canvas_y)
{
	vrect_t bounds, viewport;
	float drawable_x = (float)win_x;
	float drawable_y = (float)win_y;
	int drawable_h = glheight;
	int viewport_top_y;

	if (!canvas_x || !canvas_y)
		return false;
	if (!Draw_GetCanvasTransform(canvas, &bounds, &viewport))
		return false;
	if (viewport.width <= 0 || viewport.height <= 0)
		return false;

	{
		SDL_Window *window = (SDL_Window *)VID_GetWindow();
		int window_w = 0, window_h = 0;
		int sdl_drawable_w = 0, sdl_drawable_h = 0;

		if (window)
		{
			SDL_GetWindowSize(window, &window_w, &window_h);
			SDL_GetWindowSizeInPixels(window, &sdl_drawable_w, &sdl_drawable_h);
		}

		// High-DPI backends can report mouse events in window pixels while
		// the canvas viewport is in GL drawable pixels.
		if (sdl_drawable_w > 0 && sdl_drawable_h > 0)
			drawable_h = sdl_drawable_h;

		if (window_w > 0 && window_h > 0 && sdl_drawable_w > 0 && sdl_drawable_h > 0 &&
			(window_w != sdl_drawable_w || window_h != sdl_drawable_h))
		{
			drawable_x = (float)win_x * (float)sdl_drawable_w / (float)window_w;
			drawable_y = (float)win_y * (float)sdl_drawable_h / (float)window_h;
		}
	}

	viewport_top_y = drawable_h - (viewport.y + viewport.height);
	*canvas_x = bounds.x + (drawable_x - viewport.x) * bounds.width / (float)viewport.width;
	*canvas_y = bounds.y + (drawable_y - viewport_top_y) * bounds.height / (float)viewport.height;
	return true;
}

/*
================
Draw_WindowToCanvas -- woods #democontrols
================
*/
qboolean Draw_WindowToCanvas(canvastype canvas, int win_x, int win_y, int *canvas_x, int *canvas_y)
{
	float x, y;

	if (!canvas_x || !canvas_y || !Draw_WindowToCanvasExact(canvas, win_x, win_y, &x, &y))
		return false;

	// floor, not truncate: canvases such as CANVAS_MENU extend past their
	// reference rect, so points left of or above it map to negative units
	*canvas_x = (int)floorf(x + 0.5f);
	*canvas_y = (int)floorf(y + 0.5f);
	return true;
}

/*
================
Draw_GetMenuTransform -- woods #mousemenu (iw)
================
*/
void Draw_GetMenuTransform(vrect_t* bounds, vrect_t* viewport)
{
	Draw_GetCanvasTransform(CANVAS_MENU, bounds, viewport);
}

float canvas_scaling; // woods #autoid

/*
================
GL_SetCanvas -- johnfitz -- support various canvas types
================
*/
void GL_SetCanvas (canvastype newcanvas)
{
	extern vrect_t scr_vrect;
	float s;
	int lines;

	if (newcanvas == currentcanvas)
		return;

	currentcanvas = newcanvas;

	glMatrixMode(GL_PROJECTION);
	glLoadIdentity ();

	switch(newcanvas)
	{
	case CANVAS_DEFAULT:
		glOrtho (0, glwidth, glheight, 0, -99999, 99999);
		glViewport (glx, gly, glwidth, glheight);
		break;
	case CANVAS_AUTOID: // woods #autoid
		canvas_scaling = CLAMP(1.0f, scr_conscale.value - 1, (float)glwidth / vid.conwidth);
		glOrtho(0, glwidth / canvas_scaling, glheight / canvas_scaling, 0, -99999, 99999);
		glViewport(glx, gly, glwidth, glheight);
		break;
	case CANVAS_DEFAULT2: // woods
		glOrtho(0, glwidth / 2, glheight / 2, 0, -99999, 99999);
		glViewport(glx, gly, glwidth, glheight);
		break;
	case CANVAS_NETGRAPH: // woods #netgraph -- the whole view at HUD scale, so any corner fits
		s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		glOrtho (0, glwidth / s, glheight / s, 0, -99999, 99999);
		glViewport (glx, gly, glwidth, glheight);
		break;
	case CANVAS_SCOREBOARD: // woods for +showscores #scoreboard
		s = (float)glwidth / vid.conwidth; //use console scale
		glOrtho (0, glwidth / s, glheight / s, 0, -99999, 99999);
		glViewport(glx, gly, glwidth, glheight);
		break;
	case CANVAS_CONSOLE:
		lines = vid.conheight - (scr_con_current * vid.conheight / glheight);
		glOrtho (0, vid.conwidth, vid.conheight + lines, lines, -99999, 99999);
		glViewport (glx, gly, glwidth, glheight);
		break;
	case CANVAS_MENU:
	{
		// woods -- full-window menu canvas (iw): (0,0)-(320,200) lands on
		// exactly the pixels it always did, but drawing is no longer clipped
		// to that slot, so menus can grow into the rest of the screen.
		menucanvas_t mc;
		Draw_GetMenuCanvas (&mc);
		glOrtho (mc.left, mc.right, mc.bottom, mc.top, -99999, 99999);
		glViewport (glx, gly, glwidth, glheight);
		break;
	}
	case CANVAS_MENU2:
		s = q_min((float)glwidth / 320.0, (float)glheight / 200.0);
		s = CLAMP(1.0, scr_menuscale.value-1, s);
		// ericw -- doubled width to 640 to accommodate long keybindings
		glOrtho(0, 640, 200, 0, -99999, 99999);
		glViewport(glx + (glwidth - 320 * s) / 2, gly + (glheight - 200 * s) / 2, 640 * s, 200 * s);
		break;
	case CANVAS_MENUQC:
		s = q_min((float)glwidth / 320.0, (float)glheight / 200.0);
		s = CLAMP (1.0, scr_menuscale.value, s);
		glOrtho (0, glwidth/s, glheight/s, 0, -99999, 99999);
		glViewport (glx, gly, glwidth, glheight);
		break;
	case CANVAS_CSQC:
		s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		glOrtho (0, glwidth/s, glheight/s, 0, -99999, 99999);
		glViewport (glx, gly, glwidth, glheight);
		break;
	case CANVAS_MOD:       //  woods added for server join messages, flag status, etc #modprint #centerprintbg
		s = (float)glwidth / vid.conwidth; //use console scale
		s = CLAMP (1, scr_conscale.value, s);
		glOrtho (-320, 640, 400, 0, -99999, 99999);
		glViewport (glx + (glwidth - 960*s) / 2, gly + (glheight - 525*s) / 1.25, 960*s, 400*s);
		break;
	case CANVAS_HINT: // woods #qssmhints
		s = CLAMP(1.0f, scr_conscale.value, (float)glwidth / vid.conwidth);
		glOrtho(0.0f, 800.0f, 500.0f, 0.0f, -99999.0f, 99999.0f);
		glViewport(glx + (glwidth - 800.0f * s) / 2.0f, gly + (glheight - 500.0f * s) / 2.0f, 800.0f * s, 500.0f * s);
		break;
	case CANVAS_OBSERVER:    //  woods for #observer mode #centerprintbg
		s = (float)glwidth / vid.conwidth; //use console scale
		s = CLAMP(1, scr_conscale.value, s);
		glOrtho (-320, 640, 400, 0, -99999, 99999);
		glViewport (glx + (glwidth - 960*s) / 2, gly + (glheight - 750*s) / (scr_conscale.value - 1) / 1.25, 960*s, 400*s);
		break;
	case CANVAS_SBAR:
		s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		/*if (cl.gametype == GAME_DEATHMATCH) // woods #sbarmiddle
		{
			glOrtho (0, glwidth / s, 48, 0, -99999, 99999);
			glViewport (glx, gly, glwidth, 48*s);
		}
		else*/
		{
			glOrtho (0, 320, 48, 0, -99999, 99999);
			glViewport (glx + (glwidth - 320*s) / 2, gly, 320*s, 48*s);
		}
		break;
	case CANVAS_SBAR2: // woods #speed #speedometer
		s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		glOrtho (0, 320, 270, 0, -99999, 99999);
		glViewport (glx + (glwidth - 320*s) / 2, gly, 320*s, 270*s);
		break;
	case CANVAS_IBAR_QW: //split for cleaner QW hud support // woods #sbarstyles
        s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
        glOrtho (0, 44, 188, 0, -99999, 99999);
        glViewport (glwidth - 44*s, 48*s, 44*s, 188*s);
        break;
	case CANVAS_CROSSHAIR: //0,0 is center of viewport
		s = CLAMP (1.0f, scr_crosshairscale.value, 10.0f);
		glOrtho (scr_vrect.width/-2/s, scr_vrect.width/2/s, scr_vrect.height/2/s, scr_vrect.height/-2/s, -99999, 99999);
		glViewport (scr_vrect.x, glheight - scr_vrect.y - scr_vrect.height, scr_vrect.width & ~1, scr_vrect.height & ~1);
		break;
	case CANVAS_CROSSHAIR2: //0,0 is center of viewport -- woods #texturepointer
		s = CLAMP(1.0f, scr_conscale.value, 10.0f);
		glOrtho(scr_vrect.width / -2 / s, scr_vrect.width / 2 / s, scr_vrect.height / 2 / s, scr_vrect.height / -2 / s, -99999, 99999);
		glViewport(scr_vrect.x, glheight - scr_vrect.y - scr_vrect.height, scr_vrect.width & ~1, scr_vrect.height & ~1);
		break;
	case CANVAS_MATCHCLOCK: // 0,0 is now the top left of the viewport // woods #varmatchclock
		s = CLAMP (1.0, scr_matchclockscale.value, 10.0);
		glOrtho(0, scr_vrect.width / s, scr_vrect.height / s, 0, -99999, 99999);
		glViewport(scr_vrect.x, glheight - scr_vrect.y - scr_vrect.height, scr_vrect.width & ~1, scr_vrect.height & ~1);
		break;
	case CANVAS_BOTTOMLEFT: //used by devstats
		s = (float)glwidth/vid.conwidth; //use console scale
		glOrtho (0, 320, 200, 0, -99999, 99999);
		glViewport (glx, gly, 320*s, 200*s);
		break;
	case CANVAS_SCORES: // woods #observerhud
		s = (float)glwidth / vid.conwidth; //use console scale
		glOrtho(0, 320, 300, 0, -99999, 99999);
		glViewport(glx, gly, 320 * s, 300 * s);
		break;
	case CANVAS_BOTTOMLEFT2: //used by devstats    // woods #scrping
		s = (float)glwidth/vid.conwidth; //use console scale
		glOrtho (0, 320, 200, 0, -99999, 99999);
		glViewport (glx, gly - 100*s, 320*s, 200*s);
		break;
	case CANVAS_IBAR_QWQE: // woods for QE hud, scr_sbar 3
		s = CLAMP(1.0, scr_sbarscale.value / 1.4, (float)glwidth / 320.0);
		glOrtho(0, 44, 188, 0, -99999, 99999);
		glViewport(glwidth - 65 * s, 117 * s, 44 * s, 188 * s);
		break;
	case CANVAS_SBARQE: // woods for QE hud, scr_sbar 3
		s = CLAMP(1.0, scr_conscale.value, (float)glwidth / 320.0);
		glOrtho(0, 320, 48, 0, -99999, 99999);
		glViewport(glx + (glwidth - 320 * s) / 2, gly, 320 * s, 48 * s);
		break;
	case CANVAS_BOTTOMLEFTQE: // woods for QE hud, scr_sbar 3
		s = CLAMP(1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		glOrtho(0, 320, 200, 0, -99999, 99999);
		glViewport(glx, gly, 320 * s, 200 * s);
		break;
	case CANVAS_BOTTOMLEFTQESCORES: // woods for QE hud, scr_sbar 3
		s = CLAMP(1.0, scr_sbarscale.value / 1.2, (float)glwidth / 320.0);
		glOrtho(0, 320, 300, 0, -99999, 99999);
		glViewport(glx, gly, 320 * s, 300 * s);
		break;
	case CANVAS_BOTTOMLEFTQESMALL: // woods for QE hud, scr_sbar 3
		s = CLAMP(1.0, scr_sbarscale.value/1.2, (float)glwidth / 320.0);
		glOrtho(0, 320, 200, 0, -99999, 99999);
		glViewport(glx, gly, 320 * s, 200 * s);
		break;
	case CANVAS_BOTTOMRIGHTQE: // woods for QE hud, scr_sbar 3
		s = CLAMP(1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		glOrtho(0, 320, 200, 0, -99999, 99999);
		glViewport(glx + glwidth - 320 * s, gly, 320 * s, 200 * s);
		break;
	case CANVAS_BOTTOMRIGHTQESMALL: // woods for QE hud, scr_sbar 3
		s = CLAMP(1.0, scr_sbarscale.value / 1.2, (float)glwidth / 320.0);
		glOrtho(0, 320, 200, 0, -99999, 99999);
		glViewport(glx + glwidth - 320 * s, gly, 320 * s, 200 * s);
		break;
	case CANVAS_BOTTOMRIGHT: //used by fps/clock
		s = (float)glwidth/vid.conwidth; //use console scale
		glOrtho (0, 320, 200, 0, -99999, 99999);
		glViewport (glx+glwidth-320*s, gly, 320*s, 200*s);
		break;
	case CANVAS_TOPRIGHT: //used by disc
		s = 1;
		glOrtho (0, 320, 200, 0, -99999, 99999);
		glViewport (glx+glwidth-320*s, gly+glheight-200*s, 320*s, 200*s);
		break;
	case CANVAS_TOPRIGHT_SMALL:
		s = CLAMP (1.0, scr_sbarscale.value - 1.0, q_min ((float)glwidth / 320.0, (float)glheight / 200.0));
		glOrtho (0, 320, 200, 0, -99999, 99999);
		glViewport (glx+glwidth-320*s, gly+glheight-200*s, 320*s, 200*s);
		break;
	case CANVAS_TOPRIGHT2: // woods for upper right match clock placement #matchhud
		s = ((float)glwidth / vid.conwidth) * 2; //use console scale
		glOrtho(0, 320, 200, 0, -99999, 99999);
		glViewport(glx + glwidth - 320 * s, gly + glheight - 16 * s - SCR_PowcamMatchOffset(), 320 * s, 200 * s);
		break;
	case CANVAS_TOPRIGHT3: // woods for upper right match scores and colors placement #matchhud #flagstatus
		s = ((float)glwidth / vid.conwidth) * 2; //use console scale
		glOrtho(0, 320, 200, 0, -99999, 99999);
		glViewport(glx + glwidth - 48 * s, gly + glheight - 212 * s - SCR_PowcamMatchOffset(), 320 * s, 200 * s);
		break;
	case CANVAS_TOPRIGHT4: // woods #hud_diff
		s = ((float)glwidth / vid.conwidth); //use console scale
		glOrtho(0, 320, 200, 0, -99999, 99999);
		glViewport(glx + glwidth - 200 * s, gly + glheight - 200 * s - SCR_PowcamMatchOffset(), 320 * s, 200 * s);
		break;
	default:
		Sys_Error ("GL_SetCanvas: bad canvas type");
	}

	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity ();
}

/*
================
GL_Set2D -- johnfitz -- rewritten
================
*/
void GL_Set2D (void)
{
	currentcanvas = CANVAS_INVALID;
	GL_SetCanvas (CANVAS_DEFAULT);

	glDisable (GL_DEPTH_TEST);
	glDisable (GL_CULL_FACE);

	if (premul_hud)
	{
		glEnable (GL_BLEND);
		glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	}
	else
	{
		glDisable (GL_BLEND);
		glEnable (GL_ALPHA_TEST);
	}
	glColor4f (1,1,1,1);
}
