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

//gl_texmgr.c -- fitzquake's texture manager. manages opengl texture images

#include "quakedef.h"
#include "f_modified.h"
#include <time.h>

//tb -- was legacy 3/4 (GL_RGB/GL_RGBA); sized GL_RGBA8 for both lets the
//driver take the no-conversion upload path (the RGB internalformat made
//Apple's GL strip alpha on the CPU for every texture upload at load time)
static const int	gl_solid_format = GL_RGBA8;
static const int	gl_alpha_format = GL_RGBA8;

static cvar_t	gl_texturemode = {"gl_texturemode", "", CVAR_ARCHIVE};
static cvar_t	gl_texture_anisotropy = {"gl_texture_anisotropy", "1", CVAR_ARCHIVE};
/*
 * Texture preparation validation matrix:
 *   tex_parallel 0                         legacy load path
 *   tex_parallel 1; tex_workers 1          staged path, serial preparation
 *   tex_parallel 1; tex_workers 0 (or >1)  staged path, parallel preparation
 * Use developer 1 and tex_verify 1 when comparing texhash output across modes.
 */
static cvar_t	tex_parallel = {"tex_parallel", "1", CVAR_NONE};
static cvar_t	tex_workers = {"tex_workers", "0", CVAR_NONE};
static cvar_t	tex_verify = {"tex_verify", "0", CVAR_NONE};
cvar_t	gl_max_size = {"gl_max_size", "0", CVAR_NONE}; // woods remove static for menu
cvar_t	gl_picmip = {"gl_picmip", "0", CVAR_NONE}; // woods remove static for #f_config
cvar_t	r_fastturb = {"r_fastturb", "0", CVAR_ARCHIVE}; // woods #fastturb

static void TexMgr_SizeChanged (cvar_t *var)
{
	float value = var->value;
	/* Bound shifts and float-to-int conversions before an upload uses them. */
	if (!isfinite(value))
		value = 0;
	value = var == &gl_picmip ? CLAMP(0, value, 30) : CLAMP(-1048576, value, 1048576);
	value = (int)value;
	if (var->value != value)
	{
		Cvar_SetValueQuick (var, value);
		return;
	}
	Mod_TexturePolicyChanged (var);
}

static int numgltextures;
static gltexture_t	*active_gltextures, *free_gltextures;
gltexture_t		*notexture, *nulltexture;

plcolour_t plcolour_none = {0};

unsigned int d_8to24table[256];
unsigned int d_8to24table_fbright[256];
unsigned int d_8to24table_fbright_fence[256];
unsigned int d_8to24table_nobright[256];
unsigned int d_8to24table_nobright_fence[256];
unsigned int d_8to24table_conchars[256];

static void TexMgr_ColormapTexture_Free(struct gltexture_s *basetex);

#define TEXWORK_MAX_PARTICIPANTS 8

typedef void (*texwork_fn_t) (void *context, unsigned int index);

/* Prevent a coarse texture job from recursively dispatching its mip rows. */
static THREAD_LOCAL qboolean texwork_in_job;

#ifndef SDL_THREADS_DISABLED
typedef struct texwork_worker_s
{
	int index;
} texwork_worker_t;

typedef struct texwork_pool_s
{
	SDL_Mutex	*mutex;
	SDL_Condition	*work_cond;
	SDL_Condition	*done_cond;
	SDL_Thread	*threads[TEXWORK_MAX_PARTICIPANTS - 1];
	texwork_worker_t workers[TEXWORK_MAX_PARTICIPANTS - 1];
	int		num_threads;
	int		active_threads;
	int		done_threads;
	unsigned int	generation;
	qboolean	stop;
	qboolean	create_failed;
	qboolean	batch_active;
	texwork_fn_t	function;
	void		*context;
	unsigned int	count;
	SDL_AtomicInt	next_index;
} texwork_pool_t;

static texwork_pool_t texwork_pool;

static void TexWork_ExecuteClaims (void)
{
	for (;;)
	{
		int claimed = SDL_AddAtomicInt (&texwork_pool.next_index, 1);
		qboolean previous;

		if (claimed < 0 || (unsigned int)claimed >= texwork_pool.count)
			break;

		previous = texwork_in_job;
		texwork_in_job = true;
		texwork_pool.function (texwork_pool.context, (unsigned int)claimed);
		texwork_in_job = previous;
	}
}

static int TexWork_Thread (void *argument)
{
	texwork_worker_t *worker = (texwork_worker_t *)argument;
	unsigned int seen_generation = 0;

	for (;;)
	{
		SDL_LockMutex (texwork_pool.mutex);
		while (!texwork_pool.stop && texwork_pool.generation == seen_generation)
			SDL_WaitCondition (texwork_pool.work_cond, texwork_pool.mutex);
		if (texwork_pool.stop)
		{
			SDL_UnlockMutex (texwork_pool.mutex);
			break;
		}

		seen_generation = texwork_pool.generation;
		if (worker->index >= texwork_pool.active_threads)
		{
			SDL_UnlockMutex (texwork_pool.mutex);
			continue;
		}
		SDL_UnlockMutex (texwork_pool.mutex);

		TexWork_ExecuteClaims ();

		SDL_LockMutex (texwork_pool.mutex);
		texwork_pool.done_threads++;
		if (texwork_pool.done_threads == texwork_pool.active_threads)
			SDL_SignalCondition (texwork_pool.done_cond);
		SDL_UnlockMutex (texwork_pool.mutex);
	}

	return 0;
}

static qboolean TexWork_CreatePrimitives (void)
{
	if (texwork_pool.mutex)
		return true;

	texwork_pool.mutex = SDL_CreateMutex ();
	texwork_pool.work_cond = SDL_CreateCondition ();
	texwork_pool.done_cond = SDL_CreateCondition ();
	if (!texwork_pool.mutex || !texwork_pool.work_cond || !texwork_pool.done_cond)
	{
		Con_DPrintf ("TexWork: SDL synchronization creation failed: %s\n", SDL_GetError ());
		if (texwork_pool.done_cond)
			SDL_DestroyCondition (texwork_pool.done_cond);
		if (texwork_pool.work_cond)
			SDL_DestroyCondition (texwork_pool.work_cond);
		if (texwork_pool.mutex)
			SDL_DestroyMutex (texwork_pool.mutex);
		memset (&texwork_pool, 0, sizeof(texwork_pool));
		texwork_pool.create_failed = true;
		return false;
	}

	return true;
}

static int TexWork_EnsureThreads (int requested)
{
	if (requested <= 0 || texwork_pool.create_failed)
		return texwork_pool.num_threads;
	if (!TexWork_CreatePrimitives ())
		return 0;

	/*
	 * Create the bounded pool in one pass.  Growing it after generation zero
	 * would require a readiness handshake so a newly created thread could not
	 * miss the batch that caused the growth.  Seven sleeping workers are cheap
	 * and make runtime tex_workers changes deterministic.
	 */
	requested = TEXWORK_MAX_PARTICIPANTS - 1;
	while (texwork_pool.num_threads < requested)
	{
		int index = texwork_pool.num_threads;
		SDL_Thread *thread;

		texwork_pool.workers[index].index = index;
		thread = SDL_CreateThread (TexWork_Thread, "texwork", &texwork_pool.workers[index]);
		if (!thread)
		{
			Con_DPrintf ("TexWork: SDL_CreateThread failed: %s\n", SDL_GetError ());
			texwork_pool.create_failed = true;
			break;
		}
		texwork_pool.threads[index] = thread;
		texwork_pool.num_threads++;
	}

	return texwork_pool.num_threads;
}
#endif

static int TexWork_ConfiguredParticipants (void)
{
	int participants;

	if (!tex_parallel.value || COM_CheckParm ("-noparalleltextureprep"))
		return 1;

	participants = (int)tex_workers.value;
	if (participants <= 0)
		participants = SDL_GetNumLogicalCPUCores ();
	return CLAMP (1, participants, TEXWORK_MAX_PARTICIPANTS);
}

static void TexWork_Run (texwork_fn_t function, void *context, unsigned int count, int participants)
{
	unsigned int i;

	if (!count)
		return;

	participants = CLAMP (1, participants, TEXWORK_MAX_PARTICIPANTS);
	if (participants <= 1 || count <= 1 || texwork_in_job)
	{
		for (i = 0; i < count; i++)
			function (context, i);
		return;
	}

#ifndef SDL_THREADS_DISABLED
	{
		int available = TexWork_EnsureThreads (participants - 1);
		int active = q_min (participants - 1, available);

		if (active <= 0)
		{
			for (i = 0; i < count; i++)
				function (context, i);
			return;
		}

		SDL_LockMutex (texwork_pool.mutex);
		texwork_pool.function = function;
		texwork_pool.context = context;
		texwork_pool.count = count;
		texwork_pool.active_threads = active;
		texwork_pool.done_threads = 0;
		texwork_pool.batch_active = true;
		SDL_SetAtomicInt (&texwork_pool.next_index, 0);
		texwork_pool.generation++;
		SDL_BroadcastCondition (texwork_pool.work_cond);
		SDL_UnlockMutex (texwork_pool.mutex);

		TexWork_ExecuteClaims ();

		SDL_LockMutex (texwork_pool.mutex);
		while (texwork_pool.done_threads < texwork_pool.active_threads)
			SDL_WaitCondition (texwork_pool.done_cond, texwork_pool.mutex);
		texwork_pool.batch_active = false;
		texwork_pool.function = NULL;
		texwork_pool.context = NULL;
		texwork_pool.count = 0;
		SDL_UnlockMutex (texwork_pool.mutex);
	}
#else
	for (i = 0; i < count; i++)
		function (context, i);
#endif
}

void TexMgr_ParallelFor (void (*function) (void *context, unsigned int index), void *context, unsigned int count)
{
	TexWork_Run (function, context, count, TexWork_ConfiguredParticipants ());
}

int TexMgr_ParallelWorkers (void)
{
	return TexWork_ConfiguredParticipants ();
}

void TexMgr_Shutdown (void)
{
#ifndef SDL_THREADS_DISABLED
	int i;

	if (!texwork_pool.mutex)
		return;

	SDL_LockMutex (texwork_pool.mutex);
	texwork_pool.stop = true;
	SDL_BroadcastCondition (texwork_pool.work_cond);
	SDL_UnlockMutex (texwork_pool.mutex);

	for (i = 0; i < texwork_pool.num_threads; i++)
		SDL_WaitThread (texwork_pool.threads[i], NULL);

	SDL_DestroyCondition (texwork_pool.done_cond);
	SDL_DestroyCondition (texwork_pool.work_cond);
	SDL_DestroyMutex (texwork_pool.mutex);
	memset (&texwork_pool, 0, sizeof(texwork_pool));
#endif
}

static struct
{
	const char *formatname;	//full name
	const char *mipextname;	//four chars
	int internalformat;		//opengl's internal format (mostly sized formats)
	int format;				//for non-compressed formats (opengl's transcoding)
	int type;				//for non-compressed formats (opengl's transcoding)
	int blockbytes;			//bytes per block
	int blockwidth;			//width of a block (or 1 for non-block formats)
	int blockheight;		//height of a block (or 1 for non-block formats)
	qboolean *supported;	//pointer to some boolean that says whether some opengl extension is actually support or not.
} compressedformats[] =
{
	{NULL},	//SRC_INDEXED
	{NULL},	//SRC_LIGHTMAP
	{NULL},	//SRC_RGBA
	{NULL},	//SRC_EXTERNAL

	{"RGBA8",		"RGBA", GL_RGBA,GL_RGBA,GL_UNSIGNED_INT_8_8_8_8_REV,	 4, 1, 1, NULL},
	{"RGB8",		"RGB",  GL_RGB,GL_RGB,GL_UNSIGNED_BYTE,					 3, 1, 1, NULL},
#ifdef GL_RGB565	//gles3
	{"RGB565",		"565",  GL_RGB565,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,		 2, 1, 1, NULL},
#else	//gles2-compat
	{"RGB565",		"565",  GL_RGB,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,		 2, 1, 1, NULL},
#endif
	{"RGBA4444",	"4444", GL_RGBA4,GL_RGBA,GL_UNSIGNED_SHORT_4_4_4_4,		 2, 1, 1, NULL},
	{"RGBA5551",	"5551", GL_RGB5_A1,GL_RGBA,GL_UNSIGNED_SHORT_5_5_5_1,	 2, 1, 1, NULL},
	{"L8",			"LUM8", GL_LUMINANCE8,GL_LUMINANCE,GL_UNSIGNED_BYTE,	 1, 1, 1, NULL},
#ifndef GL_VERSION_3_0
	#define GL_RGB9_E5                        0x8C3D
	#define GL_UNSIGNED_INT_5_9_9_9_REV       0x8C3E
#endif
	{"E5BGR9",		"EXP5", GL_RGB9_E5,GL_RGB,GL_UNSIGNED_INT_5_9_9_9_REV,	 4, 1, 1, &gl_texture_e5bgr9},
	{"RGB10_A2",	"10_2",	GL_RGB10_A2,GL_RGBA,GL_UNSIGNED_INT_10_10_10_2,	 4, 1, 1, &gl_packed_pixels},
#if defined(GL_EXT_texture_compression_s3tc) || defined(GL_EXT_texture_compression_dxt1)
	{"BC1_RGBA",	"BC1",  GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,0,0,			 8, 4, 4, &gl_texture_s3tc},
#endif
#if defined(GL_EXT_texture_compression_s3tc)
	{"BC2_RGBA",	"BC2",  GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,0,0,			16, 4, 4, &gl_texture_s3tc},
	{"BC3_RGBA",	"BC3",  GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,0,0,			16, 4, 4, &gl_texture_s3tc},
#endif
#ifdef GL_VERSION_3_0
	{"BC4_R",		"BC4",  GL_COMPRESSED_RED_RGTC1,0,0,					 8, 4, 4, &gl_texture_rgtc},
	{"BC5_RG",		"BC5",  GL_COMPRESSED_RG_RGTC2,0,0,						16, 4, 4, &gl_texture_rgtc},
#elif defined(GL_EXT_texture_compression_rgtc)
	{"BC4_R",		"BC4",  GL_COMPRESSED_RED_RGTC1_EXT,0,0,				 8, 4, 4, &gl_texture_rgtc},
	{"BC5_RG",		"BC5",  GL_COMPRESSED_RED_GREEN_RGTC2_EXT,0,0,			16, 4, 4, &gl_texture_rgtc},
#endif
#ifdef GL_VERSION_4_2
	{"BC6_RGB_UFLOAT","BC6",GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT,0,0,		16, 4, 4, &gl_texture_bptc},
	{"BC7_RGBA",	"BC7",  GL_COMPRESSED_RGBA_BPTC_UNORM,0,0,				16, 4, 4, &gl_texture_bptc},
#elif defined(GL_EXT_texture_compression_bptc)
	{"BC6_RGB_UFLOAT","BC6",GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT_EXT,0,0,	16, 4, 4, &gl_texture_bptc},
	{"BC7_RGBA",	"BC7",  GL_COMPRESSED_RGBA_BPTC_UNORM_EXT,0,0,			16, 4, 4, &gl_texture_bptc},
#endif
#if defined(GL_ES_VERSION_3_0) || defined(GL_VERSION_4_3)
	{"ETC1_RGB8",	"ETC1", GL_COMPRESSED_RGB8_ETC2,0,0,					 8, 4, 4, &gl_texture_etc2},
	{"ETC2_RGB8",	"ETC2", GL_COMPRESSED_RGB8_ETC2,0,0,					 8, 4, 4, &gl_texture_etc2},
	{"ETC2_RGB8A1",	"ETCP", GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2,0,0, 8, 4, 4, &gl_texture_etc2},
	{"ETC2_RGB8A8",	"ETCA", GL_COMPRESSED_RGBA8_ETC2_EAC,0,0,				16, 4, 4, &gl_texture_etc2},
#endif
#ifdef GL_ES_VERSION_3_2
	{"ASTC_4X4",	"AST4", GL_COMPRESSED_RGBA_ASTC_4x4,0,0,				16, 4, 4, &gl_texture_astc},
	{"ASTC_5X4",	"AS54", GL_COMPRESSED_RGBA_ASTC_5x4,0,0,				16, 5, 4, &gl_texture_astc},
	{"ASTC_5X5",	"AST5", GL_COMPRESSED_RGBA_ASTC_5x5,0,0,				16, 5, 5, &gl_texture_astc},
	{"ASTC_6X5",	"AS65", GL_COMPRESSED_RGBA_ASTC_6x5,0,0,				16, 6, 5, &gl_texture_astc},
	{"ASTC_6X6",	"AST6", GL_COMPRESSED_RGBA_ASTC_6x6,0,0,				16, 6, 6, &gl_texture_astc},
	{"ASTC_8X5",	"AS85", GL_COMPRESSED_RGBA_ASTC_8x5,0,0,				16, 8, 5, &gl_texture_astc},
	{"ASTC_8X6",	"AS86", GL_COMPRESSED_RGBA_ASTC_8x6,0,0,				16, 8, 6, &gl_texture_astc},
	{"ASTC_8X8",	"AST8", GL_COMPRESSED_RGBA_ASTC_8x8,0,0,				16, 8, 8, &gl_texture_astc},
	{"ASTC_10X5",	"AS05", GL_COMPRESSED_RGBA_ASTC_10x5,0,0,				16, 10, 5, &gl_texture_astc},
	{"ASTC_10X6",	"AS06", GL_COMPRESSED_RGBA_ASTC_10x6,0,0,				16, 10, 6, &gl_texture_astc},
	{"ASTC_10X8",	"AS08", GL_COMPRESSED_RGBA_ASTC_10x8,0,0,				16, 10, 8, &gl_texture_astc},
	{"ASTC_10X10",	"AST0", GL_COMPRESSED_RGBA_ASTC_10x10,0,0,				16, 10, 10, &gl_texture_astc},
	{"ASTC_12X10",	"AS20", GL_COMPRESSED_RGBA_ASTC_12x10,0,0,				16, 12, 10, &gl_texture_astc},
	{"ASTC_12X12",	"AST2", GL_COMPRESSED_RGBA_ASTC_12x12,0,0,				16, 12, 12, &gl_texture_astc},
#elif defined(GL_KHR_texture_compression_astc_ldr)
	{"ASTC_4X4",	"AST4", GL_COMPRESSED_RGBA_ASTC_4x4_KHR,0,0,			16, 4, 4, &gl_texture_astc},
	{"ASTC_5X4",	"AS54", GL_COMPRESSED_RGBA_ASTC_5x4_KHR,0,0,			16, 5, 4, &gl_texture_astc},
	{"ASTC_5X5",	"AST5", GL_COMPRESSED_RGBA_ASTC_5x5_KHR,0,0,			16, 5, 5, &gl_texture_astc},
	{"ASTC_6X5",	"AS65", GL_COMPRESSED_RGBA_ASTC_6x5_KHR,0,0,			16, 6, 5, &gl_texture_astc},
	{"ASTC_6X6",	"AST6", GL_COMPRESSED_RGBA_ASTC_6x6_KHR,0,0,			16, 6, 6, &gl_texture_astc},
	{"ASTC_8X5",	"AS85", GL_COMPRESSED_RGBA_ASTC_8x5_KHR,0,0,			16, 8, 5, &gl_texture_astc},
	{"ASTC_8X6",	"AS86", GL_COMPRESSED_RGBA_ASTC_8x6_KHR,0,0,			16, 8, 6, &gl_texture_astc},
	{"ASTC_8X8",	"AST8", GL_COMPRESSED_RGBA_ASTC_8x8_KHR,0,0,			16, 8, 8, &gl_texture_astc},
	{"ASTC_10X5",	"AS05", GL_COMPRESSED_RGBA_ASTC_10x5_KHR,0,0,			16, 10, 5, &gl_texture_astc},
	{"ASTC_10X6",	"AS06", GL_COMPRESSED_RGBA_ASTC_10x6_KHR,0,0,			16, 10, 6, &gl_texture_astc},
	{"ASTC_10X8",	"AS08", GL_COMPRESSED_RGBA_ASTC_10x8_KHR,0,0,			16, 10, 8, &gl_texture_astc},
	{"ASTC_10X10",	"AST0", GL_COMPRESSED_RGBA_ASTC_10x10_KHR,0,0,			16, 10, 10, &gl_texture_astc},
	{"ASTC_12X10",	"AS20", GL_COMPRESSED_RGBA_ASTC_12x10_KHR,0,0,			16, 12, 10, &gl_texture_astc},
	{"ASTC_12X12",	"AST2", GL_COMPRESSED_RGBA_ASTC_12x12_KHR,0,0,			16, 12, 12, &gl_texture_astc},
#endif
};

/*
================================================================================

	COMMANDS

================================================================================
*/

typedef struct
{
	int	magfilter;
	int	minfilter;
	const char  *name2, *name1;
} glmode_t;
static glmode_t glmodes[] = {
	{GL_NEAREST, GL_NEAREST,				"n.n", "GL_NEAREST"},
	{GL_NEAREST, GL_NEAREST_MIPMAP_NEAREST,	"nnn", "GL_NEAREST_MIPMAP_NEAREST"},
	{GL_NEAREST, GL_NEAREST_MIPMAP_LINEAR,	"nln", "GL_NEAREST_MIPMAP_LINEAR"},
	{GL_LINEAR,  GL_LINEAR,					"l.l", "GL_LINEAR"},
	{GL_LINEAR,  GL_LINEAR_MIPMAP_NEAREST,	"lnl", "GL_LINEAR_MIPMAP_NEAREST"},
	{GL_LINEAR,  GL_LINEAR_MIPMAP_LINEAR,	"lll", "GL_LINEAR_MIPMAP_LINEAR"},

	{GL_NEAREST, GL_LINEAR,					"n.l", NULL},
	{GL_NEAREST,  GL_LINEAR_MIPMAP_NEAREST,	"nnl", NULL},
	{GL_NEAREST,  GL_LINEAR_MIPMAP_LINEAR,	"nll", NULL},
	{GL_LINEAR,  GL_NEAREST,				"l.n", NULL},
	{GL_LINEAR,  GL_NEAREST_MIPMAP_NEAREST,	"lnn", NULL},
	{GL_LINEAR,  GL_NEAREST_MIPMAP_LINEAR,	"lln", NULL},
};
#define NUM_GLMODES (int)Q_COUNTOF(glmodes)
static int glmode_idx = 5; /* trilinear */
#define GLMODE_NEAREST_LINEAR_MIPMAP 8

static qboolean texmgr_softemu_filter_override;

static qboolean TexMgr_UsesSoftEmuFilterOverride (void)
{
	// Honor explicit nearest-minification modes (n.n, nnn, nln) and their anisotropy.
	if (glmodes[glmode_idx].magfilter == GL_NEAREST &&
		(glmodes[glmode_idx].minfilter == GL_NEAREST ||
		 glmodes[glmode_idx].minfilter == GL_NEAREST_MIPMAP_NEAREST ||
		 glmodes[glmode_idx].minfilter == GL_NEAREST_MIPMAP_LINEAR))
		return false;
	// ironwail: forced lightmap banding also gets the software-style filtering
	if (r_softemu_lightmap_banding.value > 0.0f)
		return true;
	return gl_glsl_gamma_able && gl_mtexable && gl_max_texture_image_units >= 3 &&
		(int)r_softemu.value >= 2;
}

static int TexMgr_EffectiveTextureMode (void)
{
	if (TexMgr_UsesSoftEmuFilterOverride ())
		return GLMODE_NEAREST_LINEAR_MIPMAP;
	return glmode_idx;
}

static float TexMgr_EffectiveAnisotropy (void)
{
	const float SOFTEMU_ANISOTROPY = 8.0f;

	if (TexMgr_UsesSoftEmuFilterOverride () && gl_texture_anisotropy.value < SOFTEMU_ANISOTROPY)
		return q_min(SOFTEMU_ANISOTROPY, gl_max_anisotropy);

	return gl_texture_anisotropy.value;
}

int TexMgr_GetTextureMode(void)
{
	if (glmodes[glmode_idx].magfilter == GL_NEAREST)
		return 0;
	else
		return q_max(1, gl_texture_anisotropy.value);
}

/*
===============
TexMgr_DescribeTextureModes_f -- report available texturemodes
===============
*/
static void TexMgr_DescribeTextureModes_f (void)
{
	int i;
	for (i = 0; i < NUM_GLMODES; i++)
		Con_SafePrintf ("   %2i: %s\n", i + 1, glmodes[i].name1?glmodes[i].name1:glmodes[i].name2);
	Con_Printf ("%i modes\n", i);
}

/*
===============
TexMgr_SetFilterModes
===============
*/
static void TexMgr_SetFilterModes (gltexture_t *glt)
{
	int mode = TexMgr_EffectiveTextureMode ();
	float anisotropy = TexMgr_EffectiveAnisotropy ();

	GL_Bind (glt);

	if (glt->flags & TEXPREF_NEAREST)
	{
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	}
	else if (glt->flags & TEXPREF_LINEAR)
	{
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	}
	else if (glt->flags & TEXPREF_MIPMAP)
	{
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, glmodes[mode].magfilter);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, glmodes[mode].minfilter);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, anisotropy);
	}
	else
	{
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, glmodes[mode].magfilter);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, glmodes[mode].magfilter);
	}

	if (glt->flags & TEXPREF_CLAMP) // woods iw clamp
	{
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}
}

static void TexMgr_UpdateAllFilterModes (void)
{
	gltexture_t	*glt;

	texmgr_softemu_filter_override = TexMgr_UsesSoftEmuFilterOverride ();
	for (glt = active_gltextures; glt; glt = glt->next)
		TexMgr_SetFilterModes (glt);
	Sbar_Changed (); //sbar graphics need to be redrawn with new filter mode
}

/*
===============
TexMgr_TextureMode_Completion_f -- woods #iwtabcomplete
===============
*/
static void TexMgr_TextureMode_Completion_f (cvar_t* cvar, const char* partial)
{
	int i;

	for (i = 0; i < NUM_GLMODES; i++)
	{
		if (glmodes[i].name1 == NULL)
			Con_AddToTabList(glmodes[i].name2, partial, NULL, NULL); // #demolistsort add arg
		else
			Con_AddToTabList(glmodes[i].name1, partial, NULL, NULL); // #demolistsort add arg
	}
}

/*
===============
TexMgr_TextureMode_f -- called when gl_texturemode changes
===============
*/
static void TexMgr_TextureMode_f (cvar_t *var)
{
	int i;

	(void)var;

	for (i = 0; i < NUM_GLMODES; i++)
	{
		if ((glmodes[i].name1&&!Q_strcmp (glmodes[i].name1, gl_texturemode.string)) ||
			(glmodes[i].name2&&!Q_strcmp (glmodes[i].name2, gl_texturemode.string)))
		{
			if (glmode_idx != i)
			{
				glmode_idx = i;
				TexMgr_UpdateAllFilterModes ();
				//FIXME: warpimages need to be redrawn, too.
			}
			return;
		}
	}

	for (i = 0; i < NUM_GLMODES; i++)
	{
		if ((glmodes[i].name1&&!q_strcasecmp (glmodes[i].name1, gl_texturemode.string)) ||
			(glmodes[i].name2&&!q_strcasecmp (glmodes[i].name2, gl_texturemode.string)))
		{
			Cvar_SetQuick (&gl_texturemode, glmodes[i].name1?glmodes[i].name1:glmodes[i].name2);
			return;
		}
	}

	i = atoi(gl_texturemode.string);
	if (i >= 1 && i <= NUM_GLMODES)
	{
		Cvar_SetQuick (&gl_texturemode, glmodes[i-1].name1);
		return;
	}

	Con_Printf ("\"%s\" is not a valid texturemode\n", gl_texturemode.string);
	Cvar_SetQuick (&gl_texturemode, glmodes[glmode_idx].name1?glmodes[glmode_idx].name1:glmodes[glmode_idx].name2);
}

/*
===============
TexMgr_Anisotropy_f -- called when gl_texture_anisotropy changes
===============
*/
static void TexMgr_Anisotropy_f (cvar_t *var)
{
	(void)var;

	if (gl_texture_anisotropy.value < 1)
	{
		Cvar_SetQuick (&gl_texture_anisotropy, "1");
	}
	else if (gl_texture_anisotropy.value > gl_max_anisotropy)
	{
		Cvar_SetValueQuick (&gl_texture_anisotropy, gl_max_anisotropy);
	}
	else
	{
		TexMgr_UpdateAllFilterModes ();
	}
}

/*
===============
TexMgr_SoftEmu_f -- called when r_softemu changes
===============
*/
void TexMgr_SoftEmu_f (cvar_t *var)
{
	int mode = CLAMP(0, (int)var->value, 3);
	qboolean filter_override = TexMgr_UsesSoftEmuFilterOverride ();

	if (var->value != mode)
	{
		Cvar_SetValueQuick (var, mode);
		return;
	}

	if (filter_override != texmgr_softemu_filter_override)
		TexMgr_UpdateAllFilterModes ();

	if (mode > 0)
		GLSLGamma_SoftEmuPrecache ();
}

/*
===============
TexMgr_SoftEmuBanding_f -- called when r_softemu_lightmap_banding changes
===============
*/
void TexMgr_SoftEmuBanding_f (cvar_t *var)
{
	(void)var;
	TexMgr_SoftEmu_f (&r_softemu);
}

static const char *const texmgr_imagedump_formats[] = { "jpg", "lmp", "png", "tga" };

static const char *TexMgr_ImageDump_FormatForArg (const char *arg)
{
	int i;

	for (i = 0; i < countof(texmgr_imagedump_formats); i++)
		if (!q_strcasecmp(texmgr_imagedump_formats[i], arg))
			return texmgr_imagedump_formats[i];

	return NULL;
}

static void TexMgr_AddImageDumpFormatsToTabList (const char* partial)
{
	int i;

	for (i = 0; i < countof(texmgr_imagedump_formats); i++)
		Con_AddToTabList (texmgr_imagedump_formats[i], partial, NULL, NULL);
}

static qboolean TexMgr_WriteImageDump (const char *name, byte *buffer, int width, int height, int bpp, const char *ext)
{
	if (!q_strcasecmp(ext, "png"))
		return Image_WritePNG (name, buffer, width, height, bpp, true);
	if (!q_strcasecmp(ext, "jpg"))
		return Image_WriteJPG (name, buffer, width, height, bpp, 90, true);

	return Image_WriteTGA (name, buffer, width, height, bpp, true);
}

/*
===============
TexMgr_SanitizeDumpName -- neutralize path-traversal hazards in untrusted strings
used as directory or filename components. Mutates buf in place.
- '\\' -> '_' (Windows separator that the engine doesn't normalize)
- "..": collapses both bytes to '_' so e.g. "../foo" -> "__/foo"

'/' is intentionally preserved when allow_slash is true (texture names embed
subdir structure we want to mirror), but always stripped when false (used for
single-segment values like cl.mapname).
===============
*/
static void TexMgr_SanitizeDumpName (char *buf, qboolean allow_slash)
{
	char *c;
	for (c = buf; *c; c++)
	{
		if (*c == '\\' || *c == '<' || *c == '>' || *c == '"' ||
			*c == '|' || *c == '?' || (unsigned char)*c < ' ' ||
			(!allow_slash && *c == '/'))
			*c = '_';
	}
	for (c = buf; (c = strstr (c, "..")) != NULL; c += 2)
	{
		c[0] = '_';
		c[1] = '_';
	}
}

static byte *TexMgr_CopyIndexedSourceData (const byte *data, size_t size)
{
	byte *out;

	out = (byte *) malloc (size);
	if (!out)
		return NULL;
	memcpy (out, data, size);
	return out;
}

static byte *TexMgr_CopyLoadedIndexedSource (byte *data, int width, int height, enum srcformat fmt,
	qboolean malloced, int mark, gltexture_t *glt, size_t size)
{
	byte *out = NULL;

	if (data && fmt == SRC_INDEXED &&
		width == (int)glt->source_width && height == (int)glt->source_height)
		out = TexMgr_CopyIndexedSourceData (data, size);

	if (malloced)
		free (data);
	Hunk_FreeToLowMark (mark);

	return out;
}

static byte *TexMgr_LoadIndexedLMPFile (const char *filename, gltexture_t *glt, size_t size)
{
	fshandle_t f;
	byte		*data;
	int		mark, width, height;
	enum srcformat	fmt;
	unsigned int	path_id = 0;

	COM_FOpenFile (filename, &f, &path_id);
	if (!FS_IsOpen(&f))
		return NULL;
	if (path_id < glt->source_min_path_id)
	{
		FS_fclose(&f);
		return NULL;
	}

	mark = Hunk_LowMark ();
	data = Image_LoadLMP (&f, &width, &height, &fmt);
	return TexMgr_CopyLoadedIndexedSource (data, width, height, fmt, false, mark, glt, size);
}

static byte *TexMgr_LoadIndexedFileSource (gltexture_t *glt, size_t size)
{
	byte		*data, *out;
	int		mark, width, height;
	qboolean	malloced = false;
	enum srcformat	fmt;
	const char	*ext;
	char		filename[MAX_QPATH];

	ext = COM_FileGetExtension (glt->source_file);
	if (!q_strcasecmp (ext, "lmp"))
		return TexMgr_LoadIndexedLMPFile (glt->source_file, glt, size);

	mark = Hunk_LowMark ();
	fmt = SRC_RGBA;
	width = height = 0;
	data = Image_LoadImageFrom (glt->source_file, glt->source_min_path_id, &width, &height, &fmt, &malloced);
	out = TexMgr_CopyLoadedIndexedSource (data, width, height, fmt, malloced, mark, glt, size);
	if (out || ext[0])
		return out;

	q_snprintf (filename, sizeof(filename), "%s.lmp", glt->source_file);
	return TexMgr_LoadIndexedLMPFile (filename, glt, size);
}

/*
===============
TexMgr_LoadIndexedSource -- recover the original paletted bytes for a SRC_INDEXED texture.
Returns a malloc'd buffer of source_width*source_height bytes (caller must free), or NULL.
===============
*/
static byte *TexMgr_LoadIndexedSource (gltexture_t *glt)
{
	size_t	size;
	byte	*out;

	if (glt->source_format != SRC_INDEXED)
		return NULL;
	size = (size_t)glt->source_width * (size_t)glt->source_height;
	if (!size)
		return NULL;
	if (glt->source_width > (unsigned int)INT_MAX || glt->source_height > (unsigned int)INT_MAX ||
		size > (size_t)INT_MAX)
		return NULL;

	if (glt->source_file[0] && glt->source_offset)
	{	//lump inside file (typically gfx.wad)
		fshandle_t f;
		COM_FOpenFile (glt->source_file, &f, NULL);
		if (!FS_IsOpen(&f)) return NULL;
		if (FS_fseek(&f, glt->source_offset, SEEK_CUR))
		{
			FS_fclose(&f);
			return NULL;
		}
		out = (byte *) malloc (size);
		if (!out) { FS_fclose(&f); return NULL; }
		if (FS_fread(out, 1, size, &f) != size)
		{
			free (out);
			FS_fclose(&f);
			return NULL;
		}
		FS_fclose(&f);
		return out;
	}
	if (glt->source_file[0] && !glt->source_offset)
		return TexMgr_LoadIndexedFileSource (glt, size);
	if (!glt->source_file[0] && glt->source_offset)
	{	//data was in memory at load time -- pointer assumed still valid (same as TexMgr_ReloadImage)
		return TexMgr_CopyIndexedSourceData ((byte *)glt->source_offset, size);
	}
	return NULL;
}

/*
===============
CompleteImageList -- woods -- tab completion for imagelist/imagedump -- iw 
===============
*/
qboolean CompleteImageList (const char* partial, void* unused)
{
	gltexture_t* glt;

	for (glt = active_gltextures; glt; glt = glt->next)
		if (Con_Match(glt->name, partial))
			Con_AddToTabList(glt->name, partial, NULL, NULL); // #demolistsort add arg

	return true;
}

/*
===============
CompleteImageDump -- woods -- tab completion for imagedump format/filter args
===============
*/
qboolean CompleteImageDump (const char* partial, void* unused)
{
	if (Cmd_Argc() == 2)
	{
		TexMgr_AddImageDumpFormatsToTabList (partial);
		return CompleteImageList (partial, unused);
	}

	if (Cmd_Argc() == 3 && TexMgr_ImageDump_FormatForArg(Cmd_Argv(1)))
		return CompleteImageList (partial, unused);

	return false;
}

/*
===============
TexMgr_Imagelist_f -- report loaded textures
===============
*/
static void TexMgr_Imagelist_f (void)
{
	float mb;
	float texels = 0;
	int count = 0;
	const char* filter = NULL; // woods add filter (ironwail)
	gltexture_t	*glt; // woods add filter (ironwail)

	if (Cmd_Argc() >= 2)
		filter = Cmd_Argv(1);

	for (glt = active_gltextures; glt; glt = glt->next)
	{
		char buf[MAX_QPATH]; // woods add filter (ironwail)

		if (filter) // woods add filter (ironwail)
		{
			if (!q_strcasestr(glt->name, filter))
				continue;
			COM_TintSubstring(glt->name, filter, buf, sizeof(buf));
		}
		else
		{
			q_strlcpy(buf, glt->name, sizeof(buf));
		}

		Con_SafePrintf ("   %4i x%4i %s\n", glt->width, glt->height, buf); // woods add filter (ironwail)
		if (glt->flags & TEXPREF_MIPMAP)
			texels += glt->width * glt->height * 4.0f / 3.0f;
		else
			texels += (glt->width * glt->height);
		count++;
	}

	mb = texels * (Cvar_VariableValue("vid_bpp") / 8.0f) / 0x100000;
	if (filter)
		Con_Printf("%i/%i textures containing '%s': %.1lf mpixels %1.1lf megabytes\n", // woods add filter (ironwail)
			count, numgltextures, filter, texels * 1e-6, mb);
	else
		Con_Printf("%i textures %.1lf mpixels %1.1lf megabytes\n",
			numgltextures, texels * 1e-6, mb);
}

/*
===============
TexMgr_Imagedump_f -- dump all current textures to image files
===============
*/
static void TexMgr_Imagedump_f (void)
{
	char	imagename[MAX_OSPATH], tempname[MAX_OSPATH], dirname[MAX_OSPATH], subdir[MAX_OSPATH], fullpath[MAX_OSPATH];
	char	ext[4];
	char	timestamp[24];
	char	mapname[sizeof(cl.mapname)];
	const char *requested_format;
	const char* filter = NULL; // woods add filter (ironwail)
	int count = 0; // woods add filter (ironwail)
	gltexture_t	*glt;
	byte *buffer;
	char *c;
	int bytes;
	int bpp;
	qboolean dir_created = false;
	qboolean failed = false;
	qboolean want_lmp;
	time_t systime;
	struct tm loct;

	if (Cmd_IsUntrusted ()) // woods #remotecmd -- a dump can be hundreds of MB
	{
		Con_Printf ("imagedump: blocked a command from the server\n");
		return;
	}

	q_strlcpy (ext, "tga", sizeof(ext));

	if (Cmd_Argc() >= 2)
	{
		requested_format = TexMgr_ImageDump_FormatForArg (Cmd_Argv(1));
		if (requested_format)
		{
			q_strlcpy (ext, requested_format, sizeof(ext));
			if (Cmd_Argc() >= 3)
				filter = Cmd_Argv(2);
		}
		else
		{
			filter = Cmd_Argv(1); // woods add filter (ironwail)
		}
	}
	want_lmp = !q_strcasecmp (ext, "lmp");

	//build a timestamped (and map-tagged when in-game) folder name -- mirrors screenshots/demos
	systime = time(0);
	loct = *localtime(&systime);
	strftime (timestamp, sizeof(timestamp), "%m-%d-%Y-%H%M%S", &loct);
	if (cl.mapname[0] && cls.state != ca_disconnected)
	{
		q_strlcpy (mapname, cl.mapname, sizeof(mapname));
		TexMgr_SanitizeDumpName (mapname, false); //mapname is one segment -- no '/' allowed
		q_snprintf (subdir, sizeof(subdir), "imagedump_%s_%s", mapname, timestamp);
	}
	else
		q_snprintf (subdir, sizeof(subdir), "imagedump_%s", timestamp);
	q_snprintf (dirname, sizeof(dirname), "%s/%s", com_gamedir, subdir);

	//loop through textures
	for (glt = active_gltextures; glt; glt = glt->next)
	{

		if (filter && !q_strcasestr(glt->name, filter)) // woods add filter (ironwail)
			continue; // woods add filter (ironwail)

		if (want_lmp && glt->source_format != SRC_INDEXED)
			continue;	//cheap skip before allocating anything

		//preserve '/' so we mirror the source folder structure on disk;
		//also promote ':' (the engine's "owner:name" separator -- e.g. "maps/start.bsp:trigger"
		//or "gfx.wad:conchars") to '/' so the owning container becomes its own folder
		//instead of leaving the owner name redundantly tacked onto every dumped filename
		q_strlcpy (tempname, glt->name, sizeof(tempname));
		while ( (c = strchr(tempname, ':')) ) *c = '/';
		while ( (c = strchr(tempname, '*')) ) *c = '_';
		TexMgr_SanitizeDumpName (tempname, true);
		{	//collapse runs of '/' to a single '/' (e.g. from "foo::bar" or "foo:/bar")
			char *src, *dst;
			for (src = dst = tempname; *src; )
			{
				*dst++ = *src++;
				if (dst[-1] == '/')
					while (*src == '/') src++;
			}
			*dst = 0;
		}
		{	//strip trailing '/' so e.g. "foo:" doesn't become "foo/.tga" (hidden file)
			size_t len = strlen (tempname);
			while (len > 0 && tempname[len - 1] == '/') tempname[--len] = 0;
		}
		if (tempname[0] == '/') tempname[0] = '_';	//never let a name start with '/'
		if (!tempname[0]) continue;	//degenerate (e.g. name was just ":") -- nothing to write
		q_snprintf(imagename, sizeof(imagename), "%s/%s.%s", subdir, tempname, ext);

		if (want_lmp)
		{	//paletted output: only valid for textures whose source was paletted
			buffer = TexMgr_LoadIndexedSource (glt);
			if (!buffer)
				continue;
		}
		else
		{
			size_t buffersize;

			GL_Bind (glt);
			glPixelStorei (GL_PACK_ALIGNMENT, 1);/* for widths that aren't a multiple of 4 */

			bpp = ((glt->flags & TEXPREF_ALPHA) && q_strcasecmp(ext, "jpg")) ? 32 : 24;
			bytes = bpp / 8;
			if (glt->height && (size_t)glt->width > (SIZE_MAX / (size_t)glt->height) / (size_t)bytes)
			{
				Con_Printf ("TexMgr_Imagedump_f: Texture %s is too large to dump\n", glt->name);
				continue;
			}
			buffersize = (size_t)glt->width * (size_t)glt->height * (size_t)bytes;
			buffer = (byte *) malloc(buffersize);
			if (!buffer)
			{
				Con_Printf ("TexMgr_Imagedump_f: Couldn't allocate memory for %s\n", glt->name);
				continue;
			}
			glGetTexImage(GL_TEXTURE_2D, 0, bpp == 32 ? GL_RGBA : GL_RGB, GL_UNSIGNED_BYTE, buffer);
		}

		//lazy-create the dump folder so an empty filter doesn't leave a stamped orphan
		if (!dir_created)
		{
			q_snprintf (fullpath, sizeof(fullpath), "%s/", dirname);
			COM_TryCreatePath (fullpath);
			if (!(Sys_FileType (dirname) & FS_ENT_DIRECTORY))
			{
				Con_Printf ("couldn't create %s\n", subdir);
				free (buffer);
				return;
			}
			dir_created = true;
		}

		if (want_lmp)
		{
			if (Image_WriteLMP (imagename, buffer, glt->source_width, glt->source_height))
				count++;
			else
			{
				Con_Printf ("TexMgr_Imagedump_f: Couldn't create %s\n", imagename);
				failed = true;
			}
		}
		else
		{
			if (TexMgr_WriteImageDump (imagename, buffer, glt->width, glt->height, bpp, ext))
				count++; // woods add filter (ironwail)
			else
			{
				Con_Printf ("TexMgr_Imagedump_f: Couldn't create %s\n", imagename);
				failed = true;
			}
		}
		free (buffer);
	}

	if (count == 0)
	{
		if (failed)
			Con_Printf ("couldn't dump any textures\n");
		else if (filter)
			Con_Printf ("no textures matched '%s'\n", filter);
		else
			Con_Printf ("no textures to dump\n");
		return;
	}

	if (filter)
	{
		Con_SafePrintf("dumped %i textures containing '%s' to ", count, filter);
		if (cl_contentfilter.value) // woods #contentfilter
			Con_LinkPrintf(dirname, "%s/%s", COM_SkipPath(com_gamedir), subdir);
		else
			Con_LinkPrintf(dirname, "%s", dirname);
		Con_SafePrintf(".\n");
	}
	else if (cl_contentfilter.value) // woods #contentfilter
	{
		Con_SafePrintf("dumped %i textures to ", count);
		Con_LinkPrintf(dirname, "%s/%s", COM_SkipPath(com_gamedir), subdir);
		Con_SafePrintf(".\n");
	}
	else
	{
		Con_SafePrintf("dumped %i textures to ", count);
		Con_LinkPrintf(dirname, "%s", dirname);
		Con_SafePrintf("\n");
	}
}

/*
===============
TexMgr_FrameUsage -- report texture memory usage for this frame
===============
*/
float TexMgr_FrameUsage (void)
{
	float mb;
	float texels = 0;
	gltexture_t	*glt;

	for (glt = active_gltextures; glt; glt = glt->next)
	{
		if (glt->visframe == r_framecount)
		{
			if (glt->flags & TEXPREF_MIPMAP)
				texels += glt->width * glt->height * 4.0f / 3.0f;
			else
				texels += (glt->width * glt->height);
		}
	}

	mb = texels * (Cvar_VariableValue("vid_bpp") / 8.0f) / 0x100000;
	return mb;
}

/*
================================================================================

	TEXTURE MANAGER

================================================================================
*/

/*
================
TexMgr_FindTexture
================
*/
gltexture_t *TexMgr_FindTextureWithFlags (qmodel_t *owner, const char *name, unsigned int flags, unsigned int mask)
{
	gltexture_t	*glt;

	if (name)
	{
		for (glt = active_gltextures; glt; glt = glt->next)
		{
			if (glt->owner == owner && !strcmp (glt->name, name) && (glt->flags & mask) == (flags & mask))
				return glt;
		}
	}

	return NULL;
}

gltexture_t *TexMgr_FindTexture (qmodel_t *owner, const char *name)
{
	return TexMgr_FindTextureWithFlags (owner, name, 0, 0);
}

/* Group shades of the same hue together, so a shaded colored item wins over
 * its black background and white highlights. Gray replacements remain gray.
 * The mean only selects a representative: the returned RGB is an actual
 * opaque texel, never an averaged or hardcoded item color. */
static int TexMgr_ItemColorBucket (const byte *p)
{
	int hi = q_max(p[0], q_max(p[1], p[2]));
	int lo = q_min(p[0], q_min(p[1], p[2]));
	float hue;
	if (p[3] < 128 || hi < 24)
		return -1;
	if (hi - lo < 16)
		return 24;
	if (hi == p[0])
		hue = (float)(p[1] - p[2]) / (hi - lo);
	else if (hi == p[1])
		hue = 2 + (float)(p[2] - p[0]) / (hi - lo);
	else
		hue = 4 + (float)(p[0] - p[1]) / (hi - lo);
	if (hue < 0)
		hue += 6;
	return (int)(hue * 4 + 0.5f) % 24;
}

/* A grid avoids repeatedly sampling the same few columns of a wide skin. */
static qboolean TexMgr_SampleItemColor (const byte *pixels, size_t width, size_t height, vec3_t color)
{
	double weights[25] = {0}, sums[25][3] = {{0}};
	double best_distance = DBL_MAX;
	int best = -1, bucket, c;
	size_t i, x, y, selected = 0;
	size_t columns = q_min(width, (size_t)64), rows = q_min(height, (size_t)64);
	size_t offsets[64], row_offsets[64];
	signed char buckets[64 * 64];
	/* Bound upload-time sampling even for large replacement skins. */
	for (x = 0; x < columns; x++)
		offsets[x] = (x * 2 + 1) * width / (columns * 2);
	for (y = 0; y < rows; y++)
		row_offsets[y] = ((y * 2 + 1) * height / (rows * 2)) * width;
	for (y = 0, i = 0; y < rows; y++)
	for (x = 0; x < columns; x++, i++)
	{
		size_t index = row_offsets[y] + offsets[x];
		const byte *p = pixels + index * 4;
		int hi = q_max(p[0], q_max(p[1], p[2]));
		int lo = q_min(p[0], q_min(p[1], p[2]));
		double weight;
		bucket = TexMgr_ItemColorBucket(p);
		buckets[i] = (signed char)bucket;
		if (bucket < 0)
			continue;
		weight = (hi - lo + 1) * (double)hi;
		weights[bucket] += weight;
		for (c = 0; c < 3; c++)
			sums[bucket][c] += p[c] * weight;
	}
	for (bucket = 0; bucket < 25; bucket++)
		if (weights[bucket] > 0 && (best < 0 || weights[bucket] > weights[best]))
			best = bucket;
	if (best < 0)
		return false;
	for (c = 0; c < 3; c++)
		sums[best][c] /= weights[best];
	for (y = 0, i = 0; y < rows; y++)
	for (x = 0; x < columns; x++, i++)
	{
		size_t index = row_offsets[y] + offsets[x];
		const byte *p = pixels + index * 4;
		double distance = 0;
		if (buckets[i] != best)
			continue;
		for (c = 0; c < 3; c++)
		{
			double d = p[c] - sums[best][c];
			distance += d * d;
		}
		if (distance < best_distance)
		{
			best_distance = distance;
			selected = index;
		}
	}
	for (c = 0; c < 3; c++)
		color[c] = pixels[selected * 4 + c] / 255.0f;
	return true;
}

/* Sample while RGBA pixels are on the CPU, including prepared batch uploads.
 * Native compressed sources have no CPU RGBA image; use the timer's tint. */
static void TexMgr_CacheItemColor (gltexture_t *texture, const byte *pixels)
{
	texture->itemcolor_valid = texture->owner && TexMgr_SampleItemColor(pixels,
		texture->width, texture->height, texture->itemcolor);
}

qboolean TexMgr_GetItemColor (gltexture_t *texture, vec3_t color)
{
	if (!texture || texture == notexture || texture == nulltexture || !texture->itemcolor_valid)
		return false;
	VectorCopy(texture->itemcolor, color);
	return true;
}

/*
================
TexMgr_AllocTexture -- a texture record without a GL name
================
*/
static gltexture_t *TexMgr_AllocTexture (void)
{
	gltexture_t *glt;

	if (!free_gltextures)
	{
		int i, newtexturecount = 64;
		free_gltextures = (gltexture_t *) malloc (newtexturecount * sizeof(gltexture_t));
		if (!free_gltextures)
			Sys_Error ("TexMgr_NewTexture: out of memory (%d textures)", newtexturecount);
		for (i = 0; i < newtexturecount - 1; i++)
			free_gltextures[i].next = &free_gltextures[i+1];
		free_gltextures[i].next = NULL;
	}

	glt = free_gltextures;
	free_gltextures = glt->next;
	glt->itemcolor_valid = false;
	glt->retained = false;
	glt->grass_stored = false;
	glt->next = active_gltextures;
	active_gltextures = glt;

	numgltextures++;
	return glt;
}

/* glGenTextures returns values, so a threaded driver must stop and catch up
 * with its worker. Level loads take names from a pool generated in bulk. */
static GLuint	texmgr_names[1024];
static int		texmgr_numnames;
static void		*texmgr_names_context;	// the context the pooled names belong to

static GLuint TexMgr_GenName (void)
{
	if (!texmgr_numnames)
	{
		glGenTextures (countof(texmgr_names), texmgr_names);
		texmgr_numnames = countof(texmgr_names);
		texmgr_names_context = SDL_GL_GetCurrentContext ();
	}
	return texmgr_names[--texmgr_numnames];
}

gltexture_t *TexMgr_NewTexture (void)
{
	gltexture_t *glt = TexMgr_AllocTexture ();
	glt->texnum = TexMgr_GenName ();
	return glt;
}

static void GL_DeleteTexture (gltexture_t *texture);

static void TexMgr_FreeOwnedSource (gltexture_t *glt)
{
	if (!glt->source_file[0] && glt->source_offset)
	{
		if (glt->flags & TEXPREF_MALLOCSOURCE)
			free ((void *)glt->source_offset);
		else if (glt->flags & TEXPREF_OWNSOURCE)
			Z_Free ((void *)glt->source_offset);
	}

	glt->flags &= ~(TEXPREF_OWNSOURCE | TEXPREF_MALLOCSOURCE);
	glt->source_offset = 0;
	glt->source_file[0] = 0;
}

//ericw -- workaround for preventing TexMgr_FreeTexture during TexMgr_ReloadImages
static qboolean in_reload_images;

/*
================
TexMgr_FreeTexture
================
*/
void TexMgr_FreeTexture (gltexture_t *kill)
{
	gltexture_t *glt;

	if (in_reload_images)
		return;

	if (kill == NULL)
	{
		Con_Printf ("TexMgr_FreeTexture: NULL texture\n");
		return;
	}

	if (kill->flags & TEXPREF_COLOURMAPPED)
		TexMgr_ColormapTexture_Free(kill);

	if (active_gltextures == kill)
	{
		TexMgr_FreeOwnedSource(kill);
		active_gltextures = kill->next;
		kill->next = free_gltextures;
		free_gltextures = kill;

		GL_DeleteTexture(kill);
		numgltextures--;
		return;
	}

	for (glt = active_gltextures; glt; glt = glt->next)
	{
		if (glt->next == kill)
		{
			TexMgr_FreeOwnedSource(kill);
			glt->next = kill->next;
			kill->next = free_gltextures;
			free_gltextures = kill;

			GL_DeleteTexture(kill);
			numgltextures--;
			return;
		}
	}

	Con_Printf ("TexMgr_FreeTexture: not found\n");
}

/*
================
TexMgr_FreeTextures

compares each bit in "flags" to the one in glt->flags only if that bit is active in "mask"
================
*/
void TexMgr_FreeTextures (unsigned int flags, unsigned int mask)
{
	gltexture_t *glt, *next;

	for (glt = active_gltextures; glt; glt = next)
	{
		next = glt->next;
		if ((glt->flags & mask) == (flags & mask))
			TexMgr_FreeTexture (glt);
	}
}

/*
================
TexMgr_FreeTexturesForOwner
================
*/
void TexMgr_FreeTexturesForOwner (qmodel_t *owner)
{
	gltexture_t *glt, *next;

	for (glt = active_gltextures; glt; glt = next)
	{
		next = glt->next;
		if (glt && glt->owner == owner)
			TexMgr_FreeTexture (glt);
	}
}

/*
================
TexMgr_RetainTexturesForOwner -- tb

Marks the owner's textures as kept for its next load and returns how many,
or INT_MAX (marking nothing) if any of them is made from memory rather than a
file: that memory belongs to the model and goes away with it, but a reload of a
kept texture would read it.
================
*/
int TexMgr_RetainTexturesForOwner (qmodel_t *owner)
{
	gltexture_t *glt;
	int count = 0;

	for (glt = active_gltextures; glt; glt = glt->next)
		if (glt->owner == owner && !glt->source_file[0])
			return INT_MAX;
	for (glt = active_gltextures; glt; glt = glt->next)
	{
		if (glt->owner == owner)
		{
			glt->retained = true;
			count++;
		}
	}
	return count;
}

/*
================
TexMgr_ClaimRetainedTexture -- tb

Hands back a retained texture of the owner by name, which the caller now owns as if it had loaded it.
================
*/
gltexture_t *TexMgr_ClaimRetainedTexture (qmodel_t *owner, const char *name)
{
	gltexture_t *glt;

	for (glt = active_gltextures; glt; glt = glt->next)
	{
		if (glt->retained && glt->owner == owner && !strcmp (glt->name, name))
		{
			glt->retained = false;
			return glt;
		}
	}
	return NULL;
}

void TexMgr_FreeRetainedTexturesForOwner (qmodel_t *owner)
{
	gltexture_t *glt, *next;

	for (glt = active_gltextures; glt; glt = next)
	{
		next = glt->next;
		if (glt->retained && glt->owner == owner)
			TexMgr_FreeTexture (glt);
	}
}

/*
================
TexMgr_DeleteTextureObjects
================
*/
void TexMgr_DeleteTextureObjects (void)
{
	gltexture_t *glt;

	TexMgr_ColormapTexture_Free(NULL);

	for (glt = active_gltextures; glt; glt = glt->next)
	{
		GL_DeleteTexture (glt);
	}
	GL_ClearBindings ();
}

/*
================================================================================

	INIT

================================================================================
*/

/*
=================
TexMgr_LoadPalette -- johnfitz -- was VID_SetPalette, moved here, renamed, rewritten
=================
*/
void TexMgr_LoadPalette (void)
{
	byte *pal, *palfile, *src, *dst;
	int i, mark;
	qofs_t pal_len;

	int fullbrights = 32;
	int firstfullbright;
	{
		qofs_t colormap_len;
		byte *colormap = COM_LoadMallocFile("gfx/colormap.lmp", NULL);
		colormap_len = colormap ? com_filesize : 0;
		if (colormap)
			FMod_CheckModel ("gfx/colormap.lmp", colormap, (colormap_len > 0) ? (size_t)colormap_len : 0);
		if (colormap && colormap_len == VID_GRADES*256+1)
		{
			byte *darks = colormap + (VID_GRADES-1)*256;
			fullbrights = 0;
			for (i = 255; i >= 0; i--)
			{
				if (colormap[i] == darks[i])	//no degredation...
					fullbrights++;
				else
					break;
			}
		}
		free (colormap);
	}
	firstfullbright = 256-fullbrights;


	palfile = COM_LoadMallocFile ("gfx/palette.lmp", NULL);
	pal_len = palfile ? com_filesize : 0;
	if (!palfile)
		Sys_Error ("Couldn't load gfx/palette.lmp");
	FMod_CheckModel ("gfx/palette.lmp", palfile, (pal_len > 0) ? (size_t)pal_len : 0);
	if (pal_len < 768)
	{
		free(palfile);
		Sys_Error("Couldn't read gfx/palette.lmp");
	}

	mark = Hunk_LowMark ();
	pal = (byte *) Hunk_AllocNoFill (768);
	memcpy (pal, palfile, 768);
	free (palfile);

	//standard palette, 255 is transparent
	dst = (byte *)d_8to24table;
	src = pal;
	for (i = 0; i < 256; i++)
	{
		*dst++ = *src++;
		*dst++ = *src++;
		*dst++ = *src++;
		*dst++ = 255;
	}
	((byte *) &d_8to24table[255]) [3] = 0;

	//fullbright palette, 0-223 are black (for additive blending)
	src = pal + firstfullbright*3;
	dst = (byte *) &d_8to24table_fbright[firstfullbright];
	for (i = firstfullbright; i < 256; i++)
	{
		*dst++ = *src++;
		*dst++ = *src++;
		*dst++ = *src++;
		*dst++ = 255;
	}
	for (i = 0; i < firstfullbright; i++)
	{
		dst = (byte *) &d_8to24table_fbright[i];
		dst[3] = 255;
		dst[2] = dst[1] = dst[0] = 0;
	}

	//nobright palette, 224-255 are black (for additive blending)
	dst = (byte *)d_8to24table_nobright;
	src = pal;
	for (i = 0; i < 256; i++)
	{
		*dst++ = *src++;
		*dst++ = *src++;
		*dst++ = *src++;
		*dst++ = 255;
	}
	for (i = firstfullbright; i < 256; i++)
	{
		dst = (byte *) &d_8to24table_nobright[i];
		dst[3] = 255;
		dst[2] = dst[1] = dst[0] = 0;
	}

	//fullbright palette, for fence textures
	memcpy(d_8to24table_fbright_fence, d_8to24table_fbright, 256*4);
	d_8to24table_fbright_fence[255] = 0; // Alpha of zero.

	//nobright palette, for fence textures
	memcpy(d_8to24table_nobright_fence, d_8to24table_nobright, 256*4);
	d_8to24table_nobright_fence[255] = 0; // Alpha of zero.

	//conchars palette, 0 and 255 are transparent
	memcpy(d_8to24table_conchars, d_8to24table, 256*4);
	((byte *) &d_8to24table_conchars[0]) [3] = 0;

	Hunk_FreeToLowMark (mark);
}

/*
================
TexMgr_NewGame
================
*/
void TexMgr_NewGame (void)
{
	TexMgr_ColormapTexture_Free(NULL);

	TexMgr_FreeTextures (0, TEXPREF_PERSIST); //deletes all textures where TEXPREF_PERSIST is unset
	TexMgr_LoadPalette ();
}

/*
===============
TexMgr_Anisotropy_Completion_f -- woods #iwtabcomplete
===============
*/
static void TexMgr_Anisotropy_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("1", partial, "no filtering - bilinear", NULL);
	if (gl_max_anisotropy >= 2)
		Con_AddToTabList("2", partial, "2x - basic clarity", NULL);
	if (gl_max_anisotropy >= 4)
		Con_AddToTabList("4", partial, "4x - moderate clarity", NULL);
	if (gl_max_anisotropy >= 8)
		Con_AddToTabList("8", partial, "8x - good balance", NULL);
	if (gl_max_anisotropy >= 16)
		Con_AddToTabList("16", partial, "16x - highest quality", NULL);
}

/*
================
TexMgr_Init

must be called before any texture loading
================
*/
void TexMgr_Init (void)
{
	int i, parm;
	static byte notexture_data[16] = {159,91,83,255,0,0,0,255,0,0,0,255,159,91,83,255}; //black and pink checker
	static byte nulltexture_data[16] = {127,191,255,255,0,0,0,255,0,0,0,255,127,191,255,255}; //black and blue checker

	// init texture list
	int initialtexturecount = 256;
	free_gltextures = (gltexture_t *) Hunk_AllocName (initialtexturecount * sizeof(gltexture_t), "gltextures");
	active_gltextures = NULL;
	for (i = 0; i < initialtexturecount - 1; i++)
		free_gltextures[i].next = &free_gltextures[i+1];
	free_gltextures[i].next = NULL;
	numgltextures = 0;

	// palette
	TexMgr_LoadPalette ();

	Cvar_RegisterVariable (&gl_max_size);
	Cvar_SetCallback (&gl_max_size, TexMgr_SizeChanged);
	Cvar_RegisterVariable (&gl_picmip);
	Cvar_SetCallback (&gl_picmip, TexMgr_SizeChanged);
	Cvar_RegisterVariable (&r_fastturb); // woods #fastturb
	Cvar_SetCallback (&r_fastturb, Mod_TexturePolicyChanged);
	Cvar_RegisterVariable (&tex_parallel);
	Cvar_RegisterVariable (&tex_workers);
	Cvar_RegisterVariable (&tex_verify);
	parm = COM_CheckParm ("-textureworkers");
	if (parm && parm < com_argc - 1)
		Cvar_SetValueQuick (&tex_workers, (float)CLAMP (1, atoi(com_argv[parm + 1]), TEXWORK_MAX_PARTICIPANTS));
	if (COM_CheckParm ("-noparalleltextureprep"))
	{
		Cvar_SetValueQuick (&tex_parallel, 0);
		Cvar_SetValueQuick (&tex_workers, 1);
	}
	Cvar_RegisterVariable (&gl_texture_anisotropy);
	Cvar_SetCallback (&gl_texture_anisotropy, &TexMgr_Anisotropy_f);
	Cvar_SetCompletion (&gl_texture_anisotropy, &TexMgr_Anisotropy_Completion_f); // woods #iwtabcomplete
	gl_texturemode.string = glmodes[glmode_idx].name1?glmodes[glmode_idx].name1:glmodes[glmode_idx].name2;
	Cvar_RegisterVariable (&gl_texturemode);
	Cvar_SetCallback (&gl_texturemode, &TexMgr_TextureMode_f);
	Cvar_SetCompletion (&gl_texturemode, &TexMgr_TextureMode_Completion_f); // woods #iwtabcomplete
	Cmd_AddCommand ("gl_describetexturemodes", &TexMgr_DescribeTextureModes_f);
	Cmd_AddCommand ("imagelist", &TexMgr_Imagelist_f);
	Cmd_AddCommand ("imagedump", &TexMgr_Imagedump_f);

	// load notexture images
	notexture = TexMgr_LoadImage (NULL, "notexture", 2, 2, SRC_RGBA, notexture_data, "", (src_offset_t)notexture_data, TEXPREF_NEAREST | TEXPREF_PERSIST | TEXPREF_NOPICMIP);
	nulltexture = TexMgr_LoadImage (NULL, "nulltexture", 2, 2, SRC_RGBA, nulltexture_data, "", (src_offset_t)nulltexture_data, TEXPREF_NEAREST | TEXPREF_PERSIST | TEXPREF_NOPICMIP);

	//have to assign these here becuase Mod_Init is called before TexMgr_Init
	r_notexture_mip->gltexture = r_notexture_mip2->gltexture = notexture;
}

/*
================================================================================

	IMAGE LOADING

================================================================================
*/

/*
================
TexMgr_Pad -- return smallest power of two greater than or equal to s
================
*/
int TexMgr_Pad (int s)
{
	int i;
	for (i = 1; i < s; i<<=1)
		;
	return i;
}

/*
===============
TexMgr_SafeTextureSize -- return a size with hardware and user prefs in mind
===============
*/
int TexMgr_SafeTextureSize (int s)
{
	int p = abs((int)gl_max_size.value); // woods add abs
	if (!gl_texture_NPOT)
		s = TexMgr_Pad(s);
	if (p > 0) {
		p = TexMgr_Pad(p);
		if (p < s) s = p;
	}
	s = CLAMP(1, s, gl_hardware_maxsize);
	return s;
}

/*
===============
TexMgr_SafeTextureSize2 -- // woods #gl_max_size
===============
*/
int TexMgr_SafeTextureSize2 (int s)
{
	int p = 0;
	if (!gl_texture_NPOT)
		s = TexMgr_Pad(s);
	if (p > 0) {
		p = TexMgr_Pad(p);
		if (p < s) s = p;
	}
	s = CLAMP(1, s, gl_hardware_maxsize);
	return s;
}

/*
===============
TexMgr_SafeTextureSize3 -- // woods #fastturb
===============
*/
int TexMgr_SafeTextureSize3 (int s)
{
	int p = 1;
	if (!gl_texture_NPOT)
		s = TexMgr_Pad(s);
	if (p > 0) {
		p = TexMgr_Pad(p);
		if (p < s) s = p;
	}
	s = CLAMP(1, s, gl_hardware_maxsize);
	return s;
}

/*
================
TexMgr_PadConditional -- only pad if a texture of that size would be padded. (used for tex coords)
================
*/
int TexMgr_PadConditional (int s)
{
	if (s < TexMgr_SafeTextureSize(s))
		return TexMgr_Pad(s);
	return s;
}

/*
================
TexMgr_MipMapW
================
*/
static unsigned *TexMgr_MipMapW (unsigned *data, int width, int height)
{
	int	i, size;
	byte	*out, *in;

	out = in = (byte *)data;
	size = (width*height)>>1;

	for (i = 0; i < size; i++, out += 4, in += 8)
	{
		out[0] = (in[0] + in[4])>>1;
		out[1] = (in[1] + in[5])>>1;
		out[2] = (in[2] + in[6])>>1;
		out[3] = (in[3] + in[7])>>1;
	}

	return data;
}

/*
================
TexMgr_MipMapH
================
*/
static unsigned *TexMgr_MipMapH (unsigned *data, int width, int height)
{
	int	i, j;
	byte	*out, *in;

	out = in = (byte *)data;
	height>>=1;
	width<<=2;

	for (i = 0; i < height; i++, in += width)
	{
		for (j = 0; j < width; j += 4, out += 4, in += 4)
		{
			out[0] = (in[0] + in[width+0])>>1;
			out[1] = (in[1] + in[width+1])>>1;
			out[2] = (in[2] + in[width+2])>>1;
			out[3] = (in[3] + in[width+3])>>1;
		}
	}

	return data;
}

/*
================
TexMgr_ResampleTexture -- bilinear resample
================
*/
static int TexMgr_CheckedHunkImageBytes (size_t width, size_t height, size_t bytes, const char *caller)
{
	if (!width || !height || !bytes || width > ((size_t)INT_MAX / height) / bytes)
		Sys_Error ("%s: image too large", caller);
	return (int)(width * height * bytes);
}

static void TexMgr_ResampleTextureInto (const unsigned *in, int inwidth, int inheight, qboolean alpha, unsigned *out)
{
	const byte *nwpx, *nepx, *swpx, *sepx;
	byte *dest;
	unsigned xfrac, yfrac, x, y, modx, mody, imodx, imody, injump, outjump, srcx, srcy;
	int i, j, outwidth, outheight;

	outwidth = TexMgr_Pad(inwidth);
	outheight = TexMgr_Pad(inheight);

	xfrac = outwidth > 1 ? ((unsigned)(inwidth-1) << 16) / (unsigned)(outwidth-1) : 0;
	yfrac = outheight > 1 ? ((unsigned)(inheight-1) << 16) / (unsigned)(outheight-1) : 0;
	y = outjump = 0;

	for (i = 0; i < outheight; i++)
	{
		mody = (y>>8) & 0xFF;
		imody = 256 - mody;
		srcy = y >> 16;
		injump = srcy * (unsigned)inwidth;
		x = 0;

		for (j = 0; j < outwidth; j++)
		{
			modx = (x>>8) & 0xFF;
			imodx = 256 - modx;

			srcx = x >> 16;
			nwpx = (const byte *)(in + srcx + injump);
			nepx = nwpx + (srcx + 1 < (unsigned)inwidth ? 4 : 0);
			swpx = nwpx + (srcy + 1 < (unsigned)inheight ? inwidth * 4 : 0);
			sepx = swpx + (srcx + 1 < (unsigned)inwidth ? 4 : 0);

			dest = (byte *)(out + outjump + j);

			dest[0] = (nwpx[0]*imodx*imody + nepx[0]*modx*imody + swpx[0]*imodx*mody + sepx[0]*modx*mody)>>16;
			dest[1] = (nwpx[1]*imodx*imody + nepx[1]*modx*imody + swpx[1]*imodx*mody + sepx[1]*modx*mody)>>16;
			dest[2] = (nwpx[2]*imodx*imody + nepx[2]*modx*imody + swpx[2]*imodx*mody + sepx[2]*modx*mody)>>16;
			if (alpha)
				dest[3] = (nwpx[3]*imodx*imody + nepx[3]*modx*imody + swpx[3]*imodx*mody + sepx[3]*modx*mody)>>16;
			else
				dest[3] = 255;

			x += xfrac;
		}
		outjump += outwidth;
		y += yfrac;
	}
}

static unsigned *TexMgr_ResampleTexture (unsigned *in, int inwidth, int inheight, qboolean alpha)
{
	unsigned *out;
	int outwidth, outheight;

	if (inwidth == TexMgr_Pad(inwidth) && inheight == TexMgr_Pad(inheight))
		return in;

	outwidth = TexMgr_Pad(inwidth);
	outheight = TexMgr_Pad(inheight);
	out = (unsigned *) Hunk_AllocNoFill (TexMgr_CheckedHunkImageBytes (outwidth, outheight, 4, "TexMgr_ResampleTexture"));
	TexMgr_ResampleTextureInto (in, inwidth, inheight, alpha, out);

	return out;
}

/*
=================
TexMgr_FloodFillSkin

Fill background pixels so mipmapping doesn't have haloes - Ed
=================
*/

typedef struct
{
	int			x, y; // skin dimensions can exceed the signed-short range
} floodfill_t;

// must be a power of 2
#define	FLOODFILL_FIFO_SIZE		0x1000
#define	FLOODFILL_FIFO_MASK		(FLOODFILL_FIFO_SIZE - 1)

#define FLOODFILL_STEP( off, dx, dy )				\
do {								\
	if (pos[off] == fillcolor)				\
	{							\
		pos[off] = 255;					\
		fifo[inpt].x = x + (dx), fifo[inpt].y = y + (dy); \
		inpt = (inpt + 1) & FLOODFILL_FIFO_MASK;	\
	}							\
	else if (pos[off] != 255) fdc = pos[off];		\
} while (0)

static void TexMgr_FloodFillSkin (byte *skin, int skinwidth, int skinheight)
{
	byte		fillcolor = *skin; // assume this is the pixel to fill
	floodfill_t	fifo[FLOODFILL_FIFO_SIZE];
	int			inpt = 0, outpt = 0;
	int			filledcolor = -1;
	int			i;

	if (filledcolor == -1)
	{
		filledcolor = 0;
		// attempt to find opaque black
		for (i = 0; i < 256; ++i)
		{
			if (d_8to24table[i] == (unsigned int)LittleLong(255ul << 24)) // alpha 1.0
			{
				filledcolor = i;
				break;
			}
		}
	}

	// can't fill to filled color or to transparent color (used as visited marker)
	if ((fillcolor == filledcolor) || (fillcolor == 255))
	{
		//printf( "not filling skin from %d to %d\n", fillcolor, filledcolor );
		return;
	}

	fifo[inpt].x = 0, fifo[inpt].y = 0;
	inpt = (inpt + 1) & FLOODFILL_FIFO_MASK;

	while (outpt != inpt)
	{
		int			x = fifo[outpt].x, y = fifo[outpt].y;
		int			fdc = filledcolor;
		byte		*pos = &skin[x + skinwidth * y];

		outpt = (outpt + 1) & FLOODFILL_FIFO_MASK;

		if (x > 0)				FLOODFILL_STEP( -1, -1, 0 );
		if (x < skinwidth - 1)	FLOODFILL_STEP( 1, 1, 0 );
		if (y > 0)				FLOODFILL_STEP( -skinwidth, 0, -1 );
		if (y < skinheight - 1)	FLOODFILL_STEP( skinwidth, 0, 1 );
		skin[x + skinwidth * y] = fdc;
	}
}

/*
===============
TexMgr_AlphaEdgeFix

eliminate pink edges on sprites, etc.
operates in place on 32bit data

spike -- small note that would be better to use premultiplied alpha to completely eliminate these skirts without the possibility of misbehaving.
===============
*/
static void TexMgr_AlphaEdgeFix (byte *data, int width, int height)
{
	int	i, j, n = 0, b, c[3] = {0,0,0},
		lastrow, thisrow, nextrow,
		lastpix, thispix, nextpix;
	byte	*dest = data;

	for (i = 0; i < height; i++)
	{
		lastrow = width * 4 * ((i == 0) ? height-1 : i-1);
		thisrow = width * 4 * i;
		nextrow = width * 4 * ((i == height-1) ? 0 : i+1);

		for (j = 0; j < width; j++, dest += 4)
		{
			if (dest[3]) //not transparent
				continue;

			lastpix = 4 * ((j == 0) ? width-1 : j-1);
			thispix = 4 * j;
			nextpix = 4 * ((j == width-1) ? 0 : j+1);

			b = lastrow + lastpix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}
			b = thisrow + lastpix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}
			b = nextrow + lastpix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}
			b = lastrow + thispix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}
			b = nextrow + thispix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}
			b = lastrow + nextpix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}
			b = thisrow + nextpix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}
			b = nextrow + nextpix; if (data[b+3]) {c[0] += data[b]; c[1] += data[b+1]; c[2] += data[b+2]; n++;}

			//average all non-transparent neighbors
			if (n)
			{
				dest[0] = (byte)(c[0]/n);
				dest[1] = (byte)(c[1]/n);
				dest[2] = (byte)(c[2]/n);

				n = c[0] = c[1] = c[2] = 0;
			}
		}
	}
}

/*
===============
TexMgr_PadEdgeFixW -- special case of AlphaEdgeFix for textures that only need it because they were padded

operates in place on 32bit data, and expects unpadded height and width values
===============
*/
static void TexMgr_PadEdgeFixW (byte *data, int width, int height)
{
	byte *src, *dst;
	int i, padw, padh;

	padw = TexMgr_PadConditional(width);
	padh = TexMgr_PadConditional(height);

	//copy last full column to first empty column, leaving alpha byte at zero
	src = data + (width - 1) * 4;
	for (i = 0; i < padh; i++)
	{
		src[4] = src[0];
		src[5] = src[1];
		src[6] = src[2];
		src += padw * 4;
	}

	//copy first full column to last empty column, leaving alpha byte at zero
	src = data;
	dst = data + (padw - 1) * 4;
	for (i = 0; i < padh; i++)
	{
		dst[0] = src[0];
		dst[1] = src[1];
		dst[2] = src[2];
		src += padw * 4;
		dst += padw * 4;
	}
}

/*
===============
TexMgr_PadEdgeFixH -- special case of AlphaEdgeFix for textures that only need it because they were padded

operates in place on 32bit data, and expects unpadded height and width values
===============
*/
static void TexMgr_PadEdgeFixH (byte *data, int width, int height)
{
	byte *src, *dst;
	int i, padw, padh;

	padw = TexMgr_PadConditional(width);
	padh = TexMgr_PadConditional(height);

	//copy last full row to first empty row, leaving alpha byte at zero
	dst = data + height * padw * 4;
	src = dst - padw * 4;
	for (i = 0; i < padw; i++)
	{
		dst[0] = src[0];
		dst[1] = src[1];
		dst[2] = src[2];
		src += 4;
		dst += 4;
	}

	//copy first full row to last empty row, leaving alpha byte at zero
	dst = data + (padh - 1) * padw * 4;
	src = data;
	for (i = 0; i < padw; i++)
	{
		dst[0] = src[0];
		dst[1] = src[1];
		dst[2] = src[2];
		src += 4;
		dst += 4;
	}
}

/*
================
TexMgr_8to32
================
*/
static unsigned *TexMgr_8to32 (byte *in, int pixels, unsigned int *usepal)
{
	int i;
	unsigned *out, *data;

	if (pixels < 0)
		Sys_Error ("TexMgr_8to32: bad pixel count");

	out = data = (unsigned *) Hunk_AllocNoFill (TexMgr_CheckedHunkImageBytes (pixels, 1, 4, "TexMgr_8to32"));

	for (i = 0; i < pixels; i++)
		*out++ = usepal[*in++];

	return data;
}

static void TexMgr_8to32Into (const byte *in, size_t pixels, const unsigned int *usepal, unsigned *out)
{
	while (pixels--)
		*out++ = usepal[*in++];
}

/*
================
TexMgr_PadImageW -- return image with width padded up to power-of-two dimentions
================
*/
static byte *TexMgr_PadImageW (byte *in, int width, int height, byte padbyte)
{
	int i, j, outwidth;
	byte *out, *data;

	if (width == TexMgr_Pad(width))
		return in;

	outwidth = TexMgr_Pad(width);

	out = data = (byte *) Hunk_AllocNoFill(TexMgr_CheckedHunkImageBytes (outwidth, height, 1, "TexMgr_PadImageW"));

	for (i = 0; i < height; i++)
	{
		for (j = 0; j < width; j++)
			*out++ = *in++;
		for (  ; j < outwidth; j++)
			*out++ = padbyte;
	}

	return data;
}

/*
================
TexMgr_PadImageH -- return image with height padded up to power-of-two dimentions
================
*/
static byte *TexMgr_PadImageH (byte *in, int width, int height, byte padbyte)
{
	int i, srcpix, dstpix, outheight;
	byte *data, *out;

	if (height == TexMgr_Pad(height))
		return in;

	outheight = TexMgr_Pad(height);
	srcpix = TexMgr_CheckedHunkImageBytes (width, height, 1, "TexMgr_PadImageH");
	dstpix = TexMgr_CheckedHunkImageBytes (width, outheight, 1, "TexMgr_PadImageH");

	out = data = (byte *) Hunk_AllocNoFill(dstpix);

	for (i = 0; i < srcpix; i++)
		*out++ = *in++;
	for (     ; i < dstpix; i++)
		*out++ = padbyte;

	return data;
}

static byte *TexMgr_PreMultiply32(byte *in, size_t width, size_t height)
{
	int size = TexMgr_CheckedHunkImageBytes (width, height, 4, "TexMgr_PreMultiply32");
	size_t pixels = width * height;
	byte *out = (byte *) Hunk_AllocNoFill (size);
	byte *result = out;
	while (pixels --> 0)
	{
		out[0] = (in[0]*in[3])>>8;
		out[1] = (in[1]*in[3])>>8;
		out[2] = (in[2]*in[3])>>8;
		out[3] = in[3];
		in += 4;
		out += 4;
	}
	return result;
}

typedef struct texmip_job_s
{
	const byte	*src;
	byte		*dst;
	int		srcwidth;
	int		srcheight;
	int		dstwidth;
	int		dstheight;
	int		firstrow;
	int		stride;
} texmip_job_t;

#define TEXMIP_MAX_THREADS	8
#define TEXMIP_MIN_PIXELS_PER_THREAD	32768

static qboolean TexMgr_IsPowerOfTwo (int v)
{
	return v > 0 && !(v & (v - 1));
}

static byte TexMgr_MipAvg2 (byte a, byte b)
{
	return (byte)(((int)a + (int)b) >> 1);
}

static byte TexMgr_MipAvg4 (byte a, byte b, byte c, byte d)
{
	int top = ((int)a + (int)b) >> 1;
	int bottom = ((int)c + (int)d) >> 1;
	return (byte)((top + bottom) >> 1);
}

static void TexMgr_GenerateMipRows (const texmip_job_t *job)
{
	int x, y;
	const int srcwidth = job->srcwidth;
	const int srcheight = job->srcheight;
	const int dstwidth = job->dstwidth;
	const qboolean mipw = srcwidth > 1;
	const qboolean miph = srcheight > 1;

	for (y = job->firstrow; y < job->dstheight; y += job->stride)
	{
		int sy = miph ? y * 2 : 0;
		byte *out = job->dst + ((size_t)y * (size_t)dstwidth * 4u);

		for (x = 0; x < dstwidth; x++, out += 4)
		{
			int sx = mipw ? x * 2 : 0;
			const byte *p00 = job->src + (((size_t)sy * (size_t)srcwidth + (size_t)sx) * 4u);

			if (mipw && miph)
			{
				const byte *p10 = p00 + 4;
				const byte *p01 = p00 + (size_t)srcwidth * 4u;
				const byte *p11 = p01 + 4;

				out[0] = TexMgr_MipAvg4 (p00[0], p10[0], p01[0], p11[0]);
				out[1] = TexMgr_MipAvg4 (p00[1], p10[1], p01[1], p11[1]);
				out[2] = TexMgr_MipAvg4 (p00[2], p10[2], p01[2], p11[2]);
				out[3] = TexMgr_MipAvg4 (p00[3], p10[3], p01[3], p11[3]);
			}
			else if (mipw)
			{
				const byte *p10 = p00 + 4;

				out[0] = TexMgr_MipAvg2 (p00[0], p10[0]);
				out[1] = TexMgr_MipAvg2 (p00[1], p10[1]);
				out[2] = TexMgr_MipAvg2 (p00[2], p10[2]);
				out[3] = TexMgr_MipAvg2 (p00[3], p10[3]);
			}
			else
			{
				const byte *p01 = p00 + (size_t)srcwidth * 4u;

				out[0] = TexMgr_MipAvg2 (p00[0], p01[0]);
				out[1] = TexMgr_MipAvg2 (p00[1], p01[1]);
				out[2] = TexMgr_MipAvg2 (p00[2], p01[2]);
				out[3] = TexMgr_MipAvg2 (p00[3], p01[3]);
			}
		}
	}
}

typedef struct texmip_batch_s
{
	texmip_job_t jobs[TEXMIP_MAX_THREADS];
} texmip_batch_t;

static void TexMgr_MipWork (void *context, unsigned int index)
{
	texmip_batch_t *batch = (texmip_batch_t *)context;
	TexMgr_GenerateMipRows (&batch->jobs[index]);
}

static void TexMgr_GenerateMipLevelWithParticipants (const unsigned *src, unsigned *dst, int srcwidth,
	int srcheight, int dstwidth, int dstheight, int participants)
{
	texmip_batch_t	batch;
	int		i, numthreads;
	size_t		pixels = (size_t)dstwidth * (size_t)dstheight;

	numthreads = q_min (participants, TEXMIP_MAX_THREADS);
	numthreads = q_min (numthreads, q_max (1, (int)(pixels / TEXMIP_MIN_PIXELS_PER_THREAD)));
#ifndef SDL_THREADS_DISABLED
	// Don't cold-spawn the 7-thread texture pool on startup just to filter a small single mip level.
	if (!texwork_pool.num_threads && pixels < 262144)
		numthreads = 1;
#endif

	for (i = 0; i < numthreads; i++)
	{
		batch.jobs[i].src = (const byte *)src;
		batch.jobs[i].dst = (byte *)dst;
		batch.jobs[i].srcwidth = srcwidth;
		batch.jobs[i].srcheight = srcheight;
		batch.jobs[i].dstwidth = dstwidth;
		batch.jobs[i].dstheight = dstheight;
		batch.jobs[i].firstrow = i;
		batch.jobs[i].stride = numthreads;
	}

	TexWork_Run (TexMgr_MipWork, &batch, (unsigned int)numthreads, numthreads);
}

static void TexMgr_GenerateMipLevel (const unsigned *src, unsigned *dst, int srcwidth, int srcheight,
	int dstwidth, int dstheight)
{
	TexMgr_GenerateMipLevelWithParticipants (src, dst, srcwidth, srcheight, dstwidth, dstheight,
		TexWork_ConfiguredParticipants ());
}

static void TexMgr_VerifyLevel (const char *name, unsigned int flags, int level, int width, int height, const void *pixels)
{
	size_t bytes;

	if (!tex_verify.value || !developer.value || width <= 0 || height <= 0 || !pixels)
		return;
	if ((size_t)width > SIZE_MAX / (size_t)height || (size_t)width * (size_t)height > SIZE_MAX / 4u)
		return;
	bytes = (size_t)width * (size_t)height * 4u;
	Con_DPrintf ("texhash %s %d %d %d %08x %08x\n", name, level, width, height,
		flags, COM_HashBlock(pixels, bytes));
}

static void TexMgr_UploadMipChain (const gltexture_t *glt, unsigned *base, int internalformat)
{
	const unsigned	*src = base;
	unsigned	*src_alloc = NULL;
	int		width = glt->width;
	int		height = glt->height;
	int		miplevel = 1;

	while (width > 1 || height > 1)
	{
		int dstwidth, dstheight, bytes;
		unsigned *dst;

		dstwidth = width > 1 ? width >> 1 : 1;
		dstheight = height > 1 ? height >> 1 : 1;
		bytes = TexMgr_CheckedHunkImageBytes (dstwidth, dstheight, 4, "TexMgr_UploadMipChain");
		dst = (unsigned *) malloc (bytes);
		if (!dst)
			Sys_Error ("TexMgr_UploadMipChain: out of memory (%d bytes)", bytes);

		TexMgr_GenerateMipLevel (src, dst, width, height, dstwidth, dstheight);
		TexMgr_VerifyLevel (glt->name, glt->flags, miplevel, dstwidth, dstheight, dst);
		glTexImage2D (GL_TEXTURE_2D, miplevel, internalformat, dstwidth, dstheight, 0, GL_RGBA, GL_UNSIGNED_BYTE, dst);

		free (src_alloc);
		src_alloc = dst;
		src = dst;
		width = dstwidth;
		height = dstheight;
		miplevel++;
	}

	free (src_alloc);
}

/*
================
TexMgr_HasAlphaPixels

True if any pixel is not solid. An alpha channel that is zero everywhere is
leftover junk rather than an invisible skin, so it counts as solid.
================
*/
static qboolean TexMgr_HasAlphaPixels (const byte *data, size_t pixels)
{
	qboolean seethrough = false, visible = false;

	for (data += 3; pixels && !(seethrough && visible); pixels--, data += 4)
	{
		seethrough |= *data != 255;
		visible |= *data != 0;
	}
	return seethrough && visible;
}

/*
================
TexMgr_CompressedHasAlphaPixels

Decodes just enough of the common formats to recognise solid images. The rest
answer true when they can store alpha, which costs the renderer an extra pass
but draws the same.
================
*/
static qboolean TexMgr_CompressedHasAlphaPixels (int internalformat, const byte *data, size_t pixels, size_t blocks)
{
	size_t i;
	int j;

	switch (internalformat)
	{
	case GL_RGBA:
		return TexMgr_HasAlphaPixels (data, pixels);
#if defined(GL_EXT_texture_compression_s3tc) || defined(GL_EXT_texture_compression_dxt1)
	case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
		for (i = 0; i < blocks; i++, data += 8)
		{
			if ((data[0] | (data[1] << 8)) > (data[2] | (data[3] << 8)))
				continue;	// four colours, no transparent index
			for (j = 4; j < 8; j++)
				if (data[j] & (data[j] >> 1) & 0x55)
					return true;
		}
		return false;
#endif
#if defined(GL_EXT_texture_compression_s3tc)
	case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
	{
		qboolean seethrough = false, visible = false;
		for (i = 0; i < blocks && !(seethrough && visible); i++, data += 16)
		{
			for (j = 0; j < 8 && !(seethrough && visible); j++)
			{
				seethrough |= data[j] != 255;
				visible |= data[j] != 0;
			}
		}
		return seethrough && visible;
	}
	case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
	{
		qboolean seethrough = false, visible = false;
		for (i = 0; i < blocks && !(seethrough && visible); i++, data += 16)
		{
			for (j = 0; j < 16 && !(seethrough && visible); j++)
			{
				int bit = j * 3;
				int index = ((data[2 + bit / 8] | (bit / 8 < 5 ? data[3 + bit / 8] << 8 : 0)) >> (bit & 7)) & 7;
				if (index == 0)
				{
					seethrough |= data[0] != 255;
					visible |= data[0] != 0;
				}
				else if (index == 1)
				{
					seethrough |= data[1] != 255;
					visible |= data[1] != 0;
				}
				else if (data[0] > data[1])
				{
					// 8-value mode: indices 2..7 are strictly between data[1] and data[0].
					return true;
				}
				else if (index == 6)
				{
					seethrough = true;
				}
				else if (index == 7)
				{
					visible = true;
				}
				else
				{
					seethrough |= data[0] != 255;
					visible |= data[1] != 0;
				}
			}
		}
		return seethrough && visible;
	}
#endif
	case GL_RGB:
#ifdef GL_RGB565
	case GL_RGB565:
#endif
	case GL_LUMINANCE8:
	case GL_RGB9_E5:
#ifdef GL_VERSION_3_0
	case GL_COMPRESSED_RED_RGTC1:
	case GL_COMPRESSED_RG_RGTC2:
#elif defined(GL_EXT_texture_compression_rgtc)
	case GL_COMPRESSED_RED_RGTC1_EXT:
	case GL_COMPRESSED_RED_GREEN_RGTC2_EXT:
#endif
#ifdef GL_VERSION_4_2
	case GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT:
#elif defined(GL_EXT_texture_compression_bptc)
	case GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT_EXT:
#endif
#if defined(GL_ES_VERSION_3_0) || defined(GL_VERSION_4_3)
	case GL_COMPRESSED_RGB8_ETC2:
#endif
		return false;
	default:
		return true;
	}
}

/*
================
TexMgr_LoadImage32 -- handles 32bit source data
================
*/
static void TexMgr_LoadImage32 (gltexture_t *glt, unsigned *data)
{
	int	internalformat,	miplevel, mipwidth, mipheight, picmip;
	char mapname[MAX_QPATH]; // woods #gl_max_size
	glt->itemcolor_valid = false;

	/* Upload processing downsizes in place. Keep retained RGBA sources intact
	 * so a later reload starts from the same full-resolution pixels. */
	if ((glt->flags & (TEXPREF_OWNSOURCE | TEXPREF_MALLOCSOURCE)) &&
		(src_offset_t)data == glt->source_offset)
	{
		size_t size = TexMgr_ImageSize(glt->width, glt->height, SRC_RGBA);
		unsigned *copy = (unsigned *)Hunk_AllocNoFill((int)size);
		memcpy(copy, data, size);
		data = copy;
	}

	// skip ownerless UI/HUD textures; only model-owned textures check TEXPREF_ALPHAPIXELS
	glt->flags &= ~TEXPREF_ALPHAPIXELS;
	if (glt->owner && (glt->flags & TEXPREF_ALPHA) &&
		TexMgr_HasAlphaPixels ((const byte *)data, (size_t)glt->width * glt->height))
		glt->flags |= TEXPREF_ALPHAPIXELS;

	//do this before any rescaling
	if (glt->flags & TEXPREF_PREMULTIPLY)
		data = (unsigned*)TexMgr_PreMultiply32((byte*)data, glt->width, glt->height);

	if (!gl_texture_NPOT)
	{
		// resample up
		data = TexMgr_ResampleTexture (data, glt->width, glt->height, glt->flags & TEXPREF_ALPHA);
		glt->width = TexMgr_Pad(glt->width);
		glt->height = TexMgr_Pad(glt->height);
	}

	// mipmap down

	picmip = (glt->flags & TEXPREF_NOPICMIP) ? 0 : q_max((int)gl_picmip.value, 0);

	if (gl_max_size.value) // woods #gl_max_size only apply to map bsp wall/floors
	{ 
		COM_FileBase (glt->name, mapname, sizeof(mapname));

		if (!strstr(glt->name, "maps") || isSpecialMap(mapname) || strstr(glt->name, "*") || strstr(glt->name, "sky"))
		{
			mipwidth = TexMgr_SafeTextureSize2 (glt->width >> picmip);
			mipheight = TexMgr_SafeTextureSize2 (glt->height >> picmip);
		}
		else
		{ 
			if (gl_max_size.value < 0) // woods - grayscale for negative values
			{ 
				for (unsigned int i = 0; i < (glt->width * glt->height); i++)
				{
					unsigned char* pixel = (unsigned char*)&data[i];
					// Calculate luminance
					float grey = 0.3f * pixel[0] + 0.6f * pixel[1] + 0.1f * pixel[2];
					// Set RGB to luminance (maintain alpha)
					pixel[0] = pixel[1] = pixel[2] = (unsigned char)grey;
				}
			}
			
			mipwidth = TexMgr_SafeTextureSize (glt->width >> picmip);
			mipheight = TexMgr_SafeTextureSize (glt->height >> picmip);
		}
	}
	else
	{
		mipwidth = TexMgr_SafeTextureSize(glt->width >> picmip);
		mipheight = TexMgr_SafeTextureSize(glt->height >> picmip);
	}

	if (strstr(glt->name, "*") && r_fastturb.value) // woods #fastturb
	{
		mipwidth = TexMgr_SafeTextureSize3 (glt->width >> picmip);
		mipheight = TexMgr_SafeTextureSize3 (glt->height >> picmip);
	}

	while ((int) glt->width > mipwidth)
	{
		TexMgr_MipMapW (data, glt->width, glt->height);
		glt->width >>= 1;
		if (glt->flags & TEXPREF_ALPHA)
			TexMgr_AlphaEdgeFix ((byte *)data, glt->width, glt->height);
	}
	while ((int) glt->height > mipheight)
	{
		TexMgr_MipMapH (data, glt->width, glt->height);
		glt->height >>= 1;
		if (glt->flags & TEXPREF_ALPHA)
			TexMgr_AlphaEdgeFix ((byte *)data, glt->width, glt->height);
	}

	// Cache the final base level before mip generation modifies it.
	TexMgr_CacheItemColor(glt, (const byte *)data);
	// upload
	GL_Bind (glt);
	internalformat = (glt->flags & TEXPREF_ALPHA) ? gl_alpha_format : gl_solid_format;
	TexMgr_VerifyLevel (glt->name, glt->flags, 0, glt->width, glt->height, data);
	glTexImage2D (GL_TEXTURE_2D, 0, internalformat, glt->width, glt->height, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);

	// upload mipmaps
	if (glt->flags & TEXPREF_MIPMAP && !(glt->flags & TEXPREF_WARPIMAGE)) // warp image mipmaps are generated later
	{
		// Use GPU mipmap generation for RGBA8 UI textures (always color-renderable),
		// avoiding slow CPU mipmap loops and per-level glTexImage2D uploads.
		if (GL_GenerateMipmap && !tex_verify.value &&
			(glt->flags & (TEXPREF_UI | TEXPREF_ALPHA)) == (TEXPREF_UI | TEXPREF_ALPHA))
		{
			TexMgr_SetFilterModes (glt);
			GL_GenerateMipmap (GL_TEXTURE_2D);
			return;
		}
		else if (TexMgr_IsPowerOfTwo (glt->width) && TexMgr_IsPowerOfTwo (glt->height))
			TexMgr_UploadMipChain (glt, data, internalformat);
		else
		{
			mipwidth = glt->width;
			mipheight = glt->height;

			for (miplevel = 1; mipwidth > 1 || mipheight > 1; miplevel++)
			{
				if (mipwidth > 1)
				{
					TexMgr_MipMapW (data, mipwidth, mipheight);
					mipwidth >>= 1;
				}
				if (mipheight > 1)
				{
					TexMgr_MipMapH (data, mipwidth, mipheight);
					mipheight >>= 1;
				}
				TexMgr_VerifyLevel (glt->name, glt->flags, miplevel, mipwidth, mipheight, data);
				glTexImage2D (GL_TEXTURE_2D, miplevel, internalformat, mipwidth, mipheight, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
			}
		}
	}

	// set filter modes
	TexMgr_SetFilterModes (glt);
}

void TexMgr_BlockSize (enum srcformat format, int *bytes, int *width, int *height)
{
	*width = 1;
	*height = 1;
	switch(format)
	{
	case SRC_RGBA:
		*bytes = 4;
		break;
	case SRC_LIGHTMAP:
		*bytes = lightmap_bytes;
		break;
	case SRC_INDEXED:
		*bytes = 1;
		break;
	case SRC_EXTERNAL:
		*bytes = 0;
		break;
	default:
		*bytes  = compressedformats[format].blockbytes;
		*width  = compressedformats[format].blockwidth;
		*height	= compressedformats[format].blockheight;
		break;
	}
}
size_t TexMgr_ImageSize (int width, int height, enum srcformat format)
{
	int	miplevel, mipwidth, mipheight;
	size_t mipbytes = 0, blockbytes;
	unsigned int blockwidth, blockheight;

	if (width <= 0 || height <= 0)
		return 0;

	switch(format)
	{
	case SRC_RGBA:
		return (size_t)width * (size_t)height * 4;
	case SRC_LIGHTMAP:
		return (size_t)width * (size_t)height * (size_t)lightmap_bytes;
	case SRC_INDEXED:
		return (size_t)width * (size_t)height;
	case SRC_EXTERNAL:	//panic
		Con_Printf("TexMgr_ImageCompressedSize called for SRC_EXTERNAL\n");
		return 0;
	default:
		//a compressed format with multiple mip levels in it
		blockbytes     = compressedformats[format].blockbytes;
		blockwidth     = compressedformats[format].blockwidth;
		blockheight    = compressedformats[format].blockheight;
		for (miplevel = 0; ; miplevel++)
		{
			mipwidth = width >> miplevel;
			mipheight = height >> miplevel;
			if (!mipwidth && !mipheight)
				break;
			mipwidth = q_max(1,mipwidth);	//include the 1*1 mip with non-square textures.
			mipheight = q_max(1,mipheight);
			mipbytes += blockbytes*((mipwidth+blockwidth-1)/blockwidth)*((mipheight+blockheight-1)/blockheight);
		}
		return mipbytes;
	}
}
enum srcformat TexMgr_FormatForName (const char *code)
{
	size_t i;
	for (i = 0; i < sizeof(compressedformats)/sizeof(compressedformats[0]); i++)
	{
		if (!compressedformats[i].formatname)
			continue;
		if (!q_strcasecmp(code, compressedformats[i].formatname))
			return (enum srcformat)i;
	}
	return SRC_EXTERNAL;
}
enum srcformat TexMgr_FormatForCode (const char *code)
{
	size_t i;
	for (i = 0; i < sizeof(compressedformats)/sizeof(compressedformats[0]); i++)
	{
		if (!compressedformats[i].mipextname)
			continue;
		if (!q_strncasecmp(code, compressedformats[i].mipextname, 4))
			return (enum srcformat)i;
	}
	return SRC_EXTERNAL;
}
//source_format is the format of data; glt->source_format may just say SRC_EXTERNAL.
static void TexMgr_LoadImageCompressed (gltexture_t *glt, enum srcformat source_format, byte *data)
{
	int	internalformat,	format, type, miplevel, mipwidth, mipheight, picmip;
	size_t mipbytes, blockbytes;
	unsigned int blockwidth, blockheight;
	glt->itemcolor_valid = false;

	internalformat = compressedformats[source_format].internalformat;
	format         = compressedformats[source_format].format;
	type           = compressedformats[source_format].type;
	blockbytes     = compressedformats[source_format].blockbytes;
	blockwidth     = compressedformats[source_format].blockwidth;
	blockheight    = compressedformats[source_format].blockheight;

	glt->flags &= ~TEXPREF_ALPHAPIXELS;
	if (glt->owner && (glt->flags & TEXPREF_ALPHA) &&
		TexMgr_CompressedHasAlphaPixels (internalformat, data, (size_t)glt->width * glt->height,
			(size_t)((glt->width + blockwidth - 1) / blockwidth) * ((glt->height + blockheight - 1) / blockheight)))
		glt->flags |= TEXPREF_ALPHAPIXELS;

	//no premultiply support.
	//no npot fallback support

	// mipmap down
	picmip = ((glt->flags & TEXPREF_NOPICMIP) || !(glt->flags & TEXPREF_MIPMAP)) ? 0 : q_max((int)gl_picmip.value, 0);

	//make sure the picmip level is not bigger than the number of mips that we have available...
	while (picmip && (!(glt->width>>picmip) || !(glt->height>>picmip)))
		picmip--;

	if (type && blockbytes < 4)
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);	//makes stuff work more reliably, if slower.

	//upload each mip level in turn.
	GL_Bind (glt);
	for (miplevel = 0; ; miplevel++)
	{
		mipwidth = glt->width >> miplevel;
		mipheight = glt->height >> miplevel;
		if (!mipwidth && !mipheight)
			break;
		mipwidth = q_max(1,mipwidth);	//include the 1*1 mip with non-square textures.
		mipheight = q_max(1,mipheight);
		mipbytes = blockbytes*((mipwidth+blockwidth-1)/blockwidth)*((mipheight+blockheight-1)/blockheight);
			if (miplevel-picmip >= 0)
			{
				if (type)
					glTexImage2D(GL_TEXTURE_2D, miplevel-picmip, internalformat, mipwidth, mipheight, 0, format, type, data);
				else
				{
					if (mipbytes > INT_MAX)
						Sys_Error ("TexMgr_LoadImageCompressed: mip level too large");
					GL_CompressedTexImage2D(GL_TEXTURE_2D, miplevel-picmip, internalformat, mipwidth, mipheight, 0, (GLsizei)mipbytes, data);
				}
			}
		data += mipbytes;

		if (!(glt->flags & TEXPREF_MIPMAP))
			break;
	}

	if (type && blockbytes < 4)
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);	//back to opengl's default.

	// set filter modes
	TexMgr_SetFilterModes (glt);
}

/*
================
TexMgr_LoadImage8 -- handles 8bit source data, then passes it to LoadImage32
================
*/
static void TexMgr_LoadImage8 (gltexture_t *glt, byte *data)
{
	extern cvar_t gl_fullbrights;
	qboolean padw = false, padh = false;
	byte padbyte;
	unsigned int *usepal, translation[256];
	int i;

	// HACK HACK HACK -- taken from tomazquake
	if (strstr(glt->name, "shot1sid") &&
	    glt->width == 32 && glt->height == 32 &&
	    CRC_Block(data, 1024) == 65393)
	{
		// This texture in b_shell1.bsp has some of the first 32 pixels painted white.
		// They are invisible in software, but look really ugly in GL. So we just copy
		// 32 pixels from the bottom to make it look nice.
		memcpy (data, data + 32*31, 32);
	}

	// perform the floodfill here so that it will run on both initial load and video restart
	if (glt->flags & TEXPREF_FLOODFILL)
		TexMgr_FloodFillSkin (data, glt->width, glt->height);

	// detect false alpha cases
	if (glt->flags & TEXPREF_ALPHA && !(glt->flags & TEXPREF_CONCHARS))
	{
		for (i = 0; i < (int) (glt->width * glt->height); i++)
			if (data[i] == 255) //transparent index
				break;
		if (i == (int) (glt->width * glt->height))
			glt->flags -= TEXPREF_ALPHA;
	}

	// choose palette and padbyte
	if (glt->flags & TEXPREF_FULLBRIGHT)
	{
		if (glt->flags & TEXPREF_ALPHA)
			usepal = d_8to24table_fbright_fence;
		else
			usepal = d_8to24table_fbright;
		padbyte = 0;
	}
	else if (glt->flags & TEXPREF_NOBRIGHT && gl_fullbrights.value)
	{
		if (glt->flags & TEXPREF_ALPHA)
			usepal = d_8to24table_nobright_fence;
		else
			usepal = d_8to24table_nobright;
		padbyte = 0;
	}
	else if (glt->flags & TEXPREF_CONCHARS)
	{
		usepal = d_8to24table_conchars;
		padbyte = 0;
	}
	else
	{
		usepal = d_8to24table;
		padbyte = 255;
	}

	if (glt->shirt.type || glt->pants.type)
	{
		int shirt, pants, m;
		//create new translation table
		for (i = 0; i < 256; i++)
			translation[i] = usepal[i];

		if (glt->shirt.type == 2)
		{
			for (i = 0; i < 16; i++)
			{
				m = i|(i<<4);
				((byte *) &translation[TOP_RANGE+i])[0] = (m * glt->shirt.rgb[0])>>8;
				((byte *) &translation[TOP_RANGE+i])[1] = (m * glt->shirt.rgb[1])>>8;
				((byte *) &translation[TOP_RANGE+i])[2] = (m * glt->shirt.rgb[2])>>8;
				((byte *) &translation[TOP_RANGE+i])[3] = 255;
			}
		}
		else if (glt->shirt.type == 1)
		{
			shirt = glt->shirt.basic * 16;
			if (shirt < 128)
			{
				for (i = 0; i < 16; i++)
					translation[TOP_RANGE+i] = usepal[shirt + i];
			}
			else
			{
				for (i = 0; i < 16; i++)
					translation[TOP_RANGE+i] = usepal[shirt+15-i];
			}
		}

		if (glt->pants.type == 2)
		{
			for (i = 0; i < 16; i++)
			{
				m = i|(i<<4);
				((byte *) &translation[BOTTOM_RANGE+i])[0] = (m * glt->pants.rgb[0])>>8;
				((byte *) &translation[BOTTOM_RANGE+i])[1] = (m * glt->pants.rgb[1])>>8;
				((byte *) &translation[BOTTOM_RANGE+i])[2] = (m * glt->pants.rgb[2])>>8;
				((byte *) &translation[BOTTOM_RANGE+i])[3] = 255;
			}
		}
		else if (glt->pants.type == 1)
		{
			pants = glt->pants.basic * 16;
			if (pants < 128)
			{
				for (i = 0; i < 16; i++)
					translation[BOTTOM_RANGE+i] = usepal[pants + i];
			}
			else
			{
				for (i = 0; i < 16; i++)
					translation[BOTTOM_RANGE+i] = usepal[pants+15-i];
			}
		}

		usepal = translation;
	}

	// pad each dimention, but only if it's not going to be downsampled later
	if (glt->flags & TEXPREF_PAD)
	{
		if ((int) glt->width < TexMgr_SafeTextureSize(glt->width))
		{
			data = TexMgr_PadImageW (data, glt->width, glt->height, padbyte);
			glt->width = TexMgr_Pad(glt->width);
			padw = true;
		}
		if ((int) glt->height < TexMgr_SafeTextureSize(glt->height))
		{
			data = TexMgr_PadImageH (data, glt->width, glt->height, padbyte);
			glt->height = TexMgr_Pad(glt->height);
			padh = true;
		}
	}

	// convert to 32bit
	data = (byte *)TexMgr_8to32(data, glt->width * glt->height, usepal);

	// fix edges
	if ((glt->flags & TEXPREF_ALPHA) && !(glt->flags & TEXPREF_PREMULTIPLY))
		TexMgr_AlphaEdgeFix (data, glt->width, glt->height);
	else
	{
		if (padw)
			TexMgr_PadEdgeFixW (data, glt->source_width, glt->source_height);
		if (padh)
			TexMgr_PadEdgeFixH (data, glt->source_width, glt->source_height);
	}

	// upload it
	TexMgr_LoadImage32 (glt, (unsigned *)data);
}

/*
=============================================================================

	BOUNDED CPU TEXTURE PREPARATION

These requests contain all name/cvar-derived decisions before dispatch.
Workers own only malloc-compatible temporary/result buffers and never touch
the Hunk, cvars, texture lists, the filesystem, console, or OpenGL.

=============================================================================
*/

#define TEXPREP_MAX_MIPS 32
#define TEXPREP_MIN_PARALLEL_JOBS 4
#define TEXPREP_MIN_PARALLEL_PIXELS 131072u

typedef enum texprep_status_e
{
	TEXPREP_OK,
	TEXPREP_BAD_INPUT,
	TEXPREP_OVERFLOW,
	TEXPREP_OUT_OF_MEMORY
} texprep_status_t;

typedef struct texprep_level_s
{
	unsigned int width;
	unsigned int height;
	size_t offset;
	size_t size;
} texprep_level_t;

typedef struct texprep_result_s
{
	texprep_status_t status;
	unsigned int effective_flags;
	unsigned int width;
	unsigned int height;
	unsigned int num_levels;
	size_t allocation_size;
	byte *pixels;
	texprep_level_t levels[TEXPREP_MAX_MIPS];
	qboolean itemcolor_valid;
	vec3_t itemcolor;
} texprep_result_t;

typedef struct texprep_jobstate_s
{
	texmgr_loadjob_t *job;
	texprep_result_t result;
	const unsigned int *palette_opaque;
	const unsigned int *palette_alpha;
	unsigned int work_width;
	unsigned int work_height;
	unsigned int target_width;
	unsigned int target_height;
	unsigned short source_crc;
	size_t source_size;
	qboolean resample_npot;
	qboolean grayscale;
	qboolean shot1sid_fix;
	qboolean profile;
	int mip_participants;
	double prepare_time;
} texprep_jobstate_t;

double texmgr_load_time;	//tb -- load profiling
unsigned int texmgr_load_calls;
static texmgr_prepstats_t texmgr_prepstats;

void TexMgr_GetPrepStats (texmgr_prepstats_t *stats)
{
	if (stats)
		*stats = texmgr_prepstats;
}

static qboolean TexPrep_CheckedBytes (size_t width, size_t height, size_t bytes_per_pixel, size_t *result)
{
	if (!width || !height || !bytes_per_pixel || width > SIZE_MAX / height || width * height > SIZE_MAX / bytes_per_pixel)
		return false;
	*result = width * height * bytes_per_pixel;
	return true;
}

static qboolean TexPrep_CheckedAdd (size_t *total, size_t value)
{
	if (*total > SIZE_MAX - value)
		return false;
	*total += value;
	return true;
}

static qboolean TexPrep_PadSize (unsigned int value, unsigned int *result)
{
	unsigned int padded = 1;

	if (!value)
		return false;
	while (padded < value)
	{
		if (padded > UINT_MAX / 2)
			return false;
		padded <<= 1;
	}
	*result = padded;
	return true;
}

static int TexPrep_ShiftSize (unsigned int value, int shift)
{
	if (shift >= 31)
		return 0;
	return (int)(value >> shift);
}

static qboolean TexPrep_IsEligible (const texmgr_loadjob_t *job)
{
	const unsigned int unsupported = TEXPREF_PAD | TEXPREF_OVERWRITE |
		TEXPREF_CONCHARS | TEXPREF_WARPIMAGE | TEXPREF_PREMULTIPLY |
		TEXPREF_ALLOWMISSING | TEXPREF_COLOURMAPPED |
		TEXPREF_FLOODFILL | TEXPREF_OWNSOURCE | TEXPREF_MALLOCSOURCE;

	if (!job || !job->data || !job->width || !job->height || !job->destination)
		return false;
	if (job->format != SRC_INDEXED && job->format != SRC_RGBA)
		return false;
	if (job->width > (unsigned int)INT_MAX || job->height > (unsigned int)INT_MAX)
		return false;
	if (job->flags & unsupported)
		return false;
	return true;
}

static qboolean TexPrep_SetupJob (texprep_jobstate_t *state, texmgr_loadjob_t *job,
	qboolean profile, int mip_participants)
{
	extern cvar_t gl_fullbrights;
	unsigned int work_width = job->width;
	unsigned int work_height = job->height;
	int picmip;
	char mapname[MAX_QPATH];
	qboolean ordinary_map_size = false;

	memset (state, 0, sizeof(*state));
	state->job = job;
	state->profile = profile;
	state->mip_participants = mip_participants;
	state->result.status = TEXPREP_BAD_INPUT;

	if (!TexPrep_IsEligible (job))
		return false;
	if (!TexPrep_CheckedBytes (job->width, job->height, job->format == SRC_RGBA ? 4u : 1u, &state->source_size))
	{
		state->result.status = TEXPREP_OVERFLOW;
		return false;
	}

	state->shot1sid_fix = strstr (job->name, "shot1sid") != NULL && job->width == 32 && job->height == 32;

	if (!gl_texture_NPOT)
	{
		if (!TexPrep_PadSize (work_width, &work_width) || !TexPrep_PadSize (work_height, &work_height))
		{
			state->result.status = TEXPREP_OVERFLOW;
			return false;
		}
		if (work_width > (unsigned int)INT_MAX || work_height > (unsigned int)INT_MAX)
		{
			state->result.status = TEXPREP_OVERFLOW;
			return false;
		}
		state->resample_npot = work_width != job->width || work_height != job->height;
	}

	picmip = (job->flags & TEXPREF_NOPICMIP) ? 0 : CLAMP (0, (int)gl_picmip.value, 30);
	if (gl_max_size.value)
	{
		COM_FileBase (job->name, mapname, sizeof(mapname));
		ordinary_map_size = strstr (job->name, "maps") && !isSpecialMap(mapname) &&
			!strstr (job->name, "*") && !strstr (job->name, "sky");
		if (ordinary_map_size)
		{
			state->target_width = (unsigned int)TexMgr_SafeTextureSize (TexPrep_ShiftSize(work_width, picmip));
			state->target_height = (unsigned int)TexMgr_SafeTextureSize (TexPrep_ShiftSize(work_height, picmip));
			state->grayscale = gl_max_size.value < 0;
		}
		else
		{
			state->target_width = (unsigned int)TexMgr_SafeTextureSize2 (TexPrep_ShiftSize(work_width, picmip));
			state->target_height = (unsigned int)TexMgr_SafeTextureSize2 (TexPrep_ShiftSize(work_height, picmip));
		}
	}
	else
	{
		state->target_width = (unsigned int)TexMgr_SafeTextureSize (TexPrep_ShiftSize(work_width, picmip));
		state->target_height = (unsigned int)TexMgr_SafeTextureSize (TexPrep_ShiftSize(work_height, picmip));
	}

	if (strstr (job->name, "*") && r_fastturb.value)
	{
		state->target_width = (unsigned int)TexMgr_SafeTextureSize3 (TexPrep_ShiftSize(work_width, picmip));
		state->target_height = (unsigned int)TexMgr_SafeTextureSize3 (TexPrep_ShiftSize(work_height, picmip));
	}

	state->work_width = work_width;
	state->work_height = work_height;
	if (job->flags & TEXPREF_FULLBRIGHT)
	{
		state->palette_opaque = d_8to24table_fbright;
		state->palette_alpha = d_8to24table_fbright_fence;
	}
	else if ((job->flags & TEXPREF_NOBRIGHT) && gl_fullbrights.value)
	{
		state->palette_opaque = d_8to24table_nobright;
		state->palette_alpha = d_8to24table_nobright_fence;
	}
	else
	{
		state->palette_opaque = d_8to24table;
		state->palette_alpha = d_8to24table;
	}

	state->result.status = TEXPREP_OK;
	return true;
}

static void TexPrep_FreeResult (texprep_result_t *result)
{
	free (result->pixels);
	result->pixels = NULL;
	result->allocation_size = 0;
}

static void TexPrep_PrepareItemColor (texprep_jobstate_t *state)
{
	texprep_result_t *result = &state->result;
	result->itemcolor_valid = state->job->owner && TexMgr_SampleItemColor (
		result->pixels + result->levels[0].offset, result->width, result->height, result->itemcolor);
}

static void TexPrep_PrepareOne (texprep_jobstate_t *state)
{
	texmgr_loadjob_t *job = state->job;
	texprep_result_t *result = &state->result;
	byte *indexed = NULL;
	unsigned *work = NULL;
	unsigned *resampled = NULL;
	unsigned int flags = job->flags;
	unsigned int width = job->width;
	unsigned int height = job->height;
	unsigned int level_width, level_height, level_count;
	size_t work_bytes, resampled_bytes, total, offset;
	double started = state->profile ? Sys_DoubleTime () : 0;

	result->status = TEXPREP_OK;
	state->source_crc = 0;	// prepared jobs never carry TEXPREF_OVERWRITE/CONCHARS, see TexMgr_LoadImage_impl
	if (!TexPrep_CheckedBytes (width, height, 4, &work_bytes))
	{
		result->status = TEXPREP_OVERFLOW;
		goto done;
	}

	work = (unsigned *)malloc (work_bytes);
	if (!work)
	{
		result->status = TEXPREP_OUT_OF_MEMORY;
		goto done;
	}

	if (job->format == SRC_INDEXED)
	{
		const unsigned int *palette;
		size_t i, pixels = (size_t)width * (size_t)height;

		indexed = (byte *)malloc (state->source_size);
		if (!indexed)
		{
			result->status = TEXPREP_OUT_OF_MEMORY;
			goto done;
		}
		memcpy (indexed, job->data, state->source_size);
		if (state->shot1sid_fix && CRC_Block(indexed, 1024) == 65393)
			memcpy (indexed, indexed + 32 * 31, 32);

		if ((flags & TEXPREF_ALPHA) && !(flags & TEXPREF_CONCHARS))
		{
			for (i = 0; i < pixels; i++)
				if (indexed[i] == 255)
					break;
			if (i == pixels)
				flags &= ~TEXPREF_ALPHA;
		}

		palette = (flags & TEXPREF_ALPHA) ? state->palette_alpha : state->palette_opaque;
		TexMgr_8to32Into (indexed, pixels, palette, work);
		if (flags & TEXPREF_ALPHA)
			TexMgr_AlphaEdgeFix ((byte *)work, (int)width, (int)height);
	}
	else
		memcpy (work, job->data, work_bytes);

	if (state->resample_npot)
	{
		if (!TexPrep_CheckedBytes (state->work_width, state->work_height, 4, &resampled_bytes))
		{
			result->status = TEXPREP_OVERFLOW;
			goto done;
		}
		resampled = (unsigned *)malloc (resampled_bytes);
		if (!resampled)
		{
			result->status = TEXPREP_OUT_OF_MEMORY;
			goto done;
		}
		TexMgr_ResampleTextureInto (work, (int)width, (int)height, flags & TEXPREF_ALPHA, resampled);
		free (work);
		work = resampled;
		resampled = NULL;
		work_bytes = resampled_bytes;
		width = state->work_width;
		height = state->work_height;
	}

	if (state->grayscale)
	{
		size_t i, pixels = (size_t)width * (size_t)height;
		for (i = 0; i < pixels; i++)
		{
			byte *pixel = (byte *)&work[i];
			float grey = 0.3f * pixel[0] + 0.6f * pixel[1] + 0.1f * pixel[2];
			pixel[0] = pixel[1] = pixel[2] = (byte)grey;
		}
	}

	while (width > state->target_width)
	{
		TexMgr_MipMapW (work, (int)width, (int)height);
		width >>= 1;
		if (flags & TEXPREF_ALPHA)
			TexMgr_AlphaEdgeFix ((byte *)work, (int)width, (int)height);
	}
	while (height > state->target_height)
	{
		TexMgr_MipMapH (work, (int)width, (int)height);
		height >>= 1;
		if (flags & TEXPREF_ALPHA)
			TexMgr_AlphaEdgeFix ((byte *)work, (int)width, (int)height);
	}

	total = 0;
	level_width = width;
	level_height = height;
	level_count = 0;
	for (;;)
	{
		size_t level_bytes;
		if (level_count == TEXPREP_MAX_MIPS || !TexPrep_CheckedBytes(level_width, level_height, 4, &level_bytes) || !TexPrep_CheckedAdd(&total, level_bytes))
		{
			result->status = TEXPREP_OVERFLOW;
			goto done;
		}
		level_count++;
		if (!(flags & TEXPREF_MIPMAP) || (level_width == 1 && level_height == 1))
			break;
		level_width = level_width > 1 ? level_width >> 1 : 1;
		level_height = level_height > 1 ? level_height >> 1 : 1;
	}

	result->pixels = (byte *)malloc (total);
	if (!result->pixels)
	{
		result->status = TEXPREP_OUT_OF_MEMORY;
		goto done;
	}
	result->allocation_size = total;
	result->effective_flags = flags;
	result->width = width;
	result->height = height;
	result->num_levels = level_count;

	offset = 0;
	level_width = width;
	level_height = height;
	result->levels[0].width = level_width;
	result->levels[0].height = level_height;
	result->levels[0].offset = 0;
	TexPrep_CheckedBytes (level_width, level_height, 4, &result->levels[0].size);
	memcpy (result->pixels, work, result->levels[0].size);
	offset += result->levels[0].size;

	if (TexMgr_IsPowerOfTwo((int)width) && TexMgr_IsPowerOfTwo((int)height))
	{
		unsigned int level;
		for (level = 1; level < level_count; level++)
		{
			unsigned int next_width = level_width > 1 ? level_width >> 1 : 1;
			unsigned int next_height = level_height > 1 ? level_height >> 1 : 1;
			texprep_level_t *metadata = &result->levels[level];
			metadata->width = next_width;
			metadata->height = next_height;
			metadata->offset = offset;
			TexPrep_CheckedBytes (next_width, next_height, 4, &metadata->size);
			TexMgr_GenerateMipLevelWithParticipants (
				(const unsigned *)(result->pixels + result->levels[level - 1].offset),
				(unsigned *)(result->pixels + offset), (int)level_width, (int)level_height,
				(int)next_width, (int)next_height, state->mip_participants);
			offset += metadata->size;
			level_width = next_width;
			level_height = next_height;
		}
	}
	else
	{
		unsigned int level;
		level_width = width;
		level_height = height;
		for (level = 1; level < level_count; level++)
		{
			texprep_level_t *metadata = &result->levels[level];
			if (level_width > 1)
			{
				TexMgr_MipMapW (work, (int)level_width, (int)level_height);
				level_width >>= 1;
			}
			if (level_height > 1)
			{
				TexMgr_MipMapH (work, (int)level_width, (int)level_height);
				level_height >>= 1;
			}
			metadata->width = level_width;
			metadata->height = level_height;
			metadata->offset = offset;
			TexPrep_CheckedBytes (level_width, level_height, 4, &metadata->size);
			memcpy (result->pixels + offset, work, metadata->size);
			offset += metadata->size;
		}
	}

	TexPrep_PrepareItemColor (state);

done:
	free (resampled);
	free (work);
	free (indexed);
	if (result->status != TEXPREP_OK)
		TexPrep_FreeResult (result);
	if (state->profile)
		state->prepare_time = Sys_DoubleTime () - started;
}

static void TexPrep_Work (void *context, unsigned int index)
{
	texprep_jobstate_t *states = (texprep_jobstate_t *)context;
	TexPrep_PrepareOne (&states[index]);
}

static const char *TexPrep_StatusName (texprep_status_t status)
{
	switch (status)
	{
	case TEXPREP_BAD_INPUT: return "bad input";
	case TEXPREP_OVERFLOW: return "image too large";
	case TEXPREP_OUT_OF_MEMORY: return "out of memory";
	default: return "unknown failure";
	}
}

static unsigned int TexMgr_MinPathID (const qmodel_t *owner, unsigned int flags)
{
	return (owner && (flags & TEXPREF_STRICTPATH)) ? owner->path_id : 0;
}

static gltexture_t *TexPrep_Commit (const texprep_jobstate_t *state, gltexture_t *glt)
{
	const texmgr_loadjob_t *job = state->job;
	const texprep_result_t *result = &state->result;
	unsigned int level;
	int internalformat;

	glt->owner = job->owner;
	q_strlcpy (glt->name, job->name, sizeof(glt->name));
	glt->source_width = job->width;
	glt->source_height = job->height;
	glt->source_format = job->format;
	q_strlcpy (glt->source_file, job->source_file, sizeof(glt->source_file));
	glt->source_offset = job->source_offset;
	glt->source_min_path_id = TexMgr_MinPathID (job->owner, job->flags);
	glt->source_crc = state->source_crc;
	glt->shirt.type = 0;
	glt->pants.type = 0;
	glt->width = result->width;
	glt->height = result->height;
	glt->flags = result->effective_flags;
	glt->itemcolor_valid = result->itemcolor_valid;
	VectorCopy (result->itemcolor, glt->itemcolor);

	GL_Bind (glt);
	internalformat = (glt->flags & TEXPREF_ALPHA) ? gl_alpha_format : gl_solid_format;
	for (level = 0; level < result->num_levels; level++)
	{
		const texprep_level_t *metadata = &result->levels[level];
		TexMgr_VerifyLevel (glt->name, glt->flags, (int)level,
			(int)metadata->width, (int)metadata->height, result->pixels + metadata->offset);
		glTexImage2D (GL_TEXTURE_2D, (GLint)level, internalformat,
			(GLsizei)metadata->width, (GLsizei)metadata->height, 0,
			GL_RGBA, GL_UNSIGNED_BYTE, result->pixels + metadata->offset);
	}
	TexMgr_SetFilterModes (glt);
	return glt;
}

static void TexPrep_CommitBatch (texprep_jobstate_t *states, texmgr_loadjob_t *jobs, size_t count)
{
	size_t i;
	for (i = 0; i < count; i++)
		*jobs[i].destination = TexPrep_Commit (&states[i], TexMgr_NewTexture ());
}

void TexMgr_LoadImageBatch (texmgr_loadjob_t *jobs, size_t count)
{
	texprep_jobstate_t *states;
	size_t i;
	uint64_t pixels = 0;
	int participants;
	qboolean profile = developer.value != 0;
	double started = profile ? Sys_DoubleTime () : 0;
	double prepared, committed;

	if (!count || isDedicated)
		return;
	if (count > (size_t)UINT_MAX)
		Sys_Error ("TexMgr_LoadImageBatch: too many jobs");

	/* tex_parallel is the legacy kill switch; tex_workers 1 tests staged-serial. */
	if (!tex_parallel.value || COM_CheckParm("-noparalleltextureprep"))
		goto legacy;
	for (i = 0; i < count; i++)
		if (!TexPrep_IsEligible (&jobs[i]))
			goto legacy;

	states = (texprep_jobstate_t *)calloc (count, sizeof(*states));
	if (!states)
		Sys_Error ("TexMgr_LoadImageBatch: out of memory on %u jobs", (unsigned int)count);

	/* Snapshot worker configuration before any preparation can run off-thread. */
	participants = TexWork_ConfiguredParticipants ();
	for (i = 0; i < count; i++)
	{
		if (!TexPrep_SetupJob (&states[i], &jobs[i], profile, participants))
		{
			texprep_status_t status = states[i].result.status;
			free (states);
			Sys_Error ("TexMgr_LoadImageBatch: %s for %s", TexPrep_StatusName(status), jobs[i].name);
		}
		{
			uint64_t job_pixels = (uint64_t)jobs[i].width * (uint64_t)jobs[i].height;
			pixels = pixels > UINT64_MAX - job_pixels ? UINT64_MAX : pixels + job_pixels;
		}
	}

	if (count < TEXPREP_MIN_PARALLEL_JOBS || pixels < TEXPREP_MIN_PARALLEL_PIXELS)
		participants = 1;
	TexWork_Run (TexPrep_Work, states, (unsigned int)count, participants);
	prepared = profile ? Sys_DoubleTime () : 0;

	for (i = 0; i < count; i++)
	{
		if (jobs[i].data_owned)
		{
			free ((void *)jobs[i].data);
			jobs[i].data = NULL;
			jobs[i].data_owned = false;
		}
		if (states[i].result.status != TEXPREP_OK)
		{
			size_t j;
			texprep_status_t status = states[i].result.status;
			for (j = 0; j < count; j++)
				TexPrep_FreeResult (&states[j].result);
			free (states);
			Sys_Error ("TexMgr_LoadImageBatch: %s for %s", TexPrep_StatusName(status), jobs[i].name);
		}
	}

	TexPrep_CommitBatch (states, jobs, count);
	committed = profile ? Sys_DoubleTime () : 0;

	if (profile)
	{
		texmgr_prepstats.batches++;
		texmgr_prepstats.jobs += (unsigned int)count;
		if (participants > 1)
			texmgr_prepstats.parallel_batches++;
		texmgr_prepstats.prepare_wall_time += prepared - started;
		texmgr_prepstats.commit_time += committed - prepared;
		texmgr_load_time += committed - started;
		texmgr_load_calls += (unsigned int)count;
		for (i = 0; i < count; i++)
		{
			texmgr_prepstats.prepare_cpu_time += states[i].prepare_time;
			texmgr_prepstats.source_bytes += states[i].source_size;
			texmgr_prepstats.prepared_bytes += states[i].result.allocation_size;
		}
	}

	for (i = 0; i < count; i++)
		TexPrep_FreeResult (&states[i].result);
	free (states);
	return;

legacy:
	for (i = 0; i < count; i++)
	{
		gltexture_t *loaded = TexMgr_LoadImage (jobs[i].owner, jobs[i].name,
			(int)jobs[i].width, (int)jobs[i].height, jobs[i].format,
			(byte *)jobs[i].data, jobs[i].source_file, jobs[i].source_offset, jobs[i].flags);
		*jobs[i].destination = loaded;
		if (jobs[i].data_owned)
			free ((void *)jobs[i].data);
	}
}

/*
================
TexMgr_LoadLightmap -- handles lightmap data
================
*/
static void TexMgr_LoadLightmap (gltexture_t *glt, byte *data)
{
	// upload it
	GL_Bind (glt);
	if (gl_lightmap_format == GL_RGB9_E5)
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGB9_E5, glt->width, glt->height, 0, GL_RGB, GL_UNSIGNED_INT_5_9_9_9_REV, data);
	else if (gl_lightmap_format == GL_RGB10_A2)
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGB10_A2, glt->width, glt->height, 0, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, data);
	else
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA, glt->width, glt->height, 0, gl_lightmap_format/*rgba or bgra*/, GL_UNSIGNED_BYTE, data);

	// set filter modes
	TexMgr_SetFilterModes (glt);
}

/*
================
TexMgr_LoadImage -- the one entry point for loading all textures
================
*/
static gltexture_t *TexMgr_LoadImage_impl (qmodel_t *owner, const char *name, int width, int height, enum srcformat format,
			       byte *data, const char *source_file, src_offset_t source_offset, unsigned flags);

gltexture_t *TexMgr_LoadImage (qmodel_t *owner, const char *name, int width, int height, enum srcformat format,
			       byte *data, const char *source_file, src_offset_t source_offset, unsigned flags)
{
	double t;
	gltexture_t *ret;

	if (!developer.value)
		return TexMgr_LoadImage_impl (owner, name, width, height, format, data, source_file, source_offset, flags);

	t = Sys_DoubleTime ();
	ret = TexMgr_LoadImage_impl (owner, name, width, height, format, data, source_file, source_offset, flags);
	texmgr_load_time += Sys_DoubleTime () - t;
	texmgr_load_calls++;
	return ret;
}

static gltexture_t *TexMgr_LoadImage_impl (qmodel_t *owner, const char *name, int width, int height, enum srcformat format,
			       byte *data, const char *source_file, src_offset_t source_offset, unsigned flags)
{
	unsigned short crc;
	gltexture_t *glt = NULL;
	int mark;
	qboolean malloced = false;
	enum srcformat fmt = format;

	if (isDedicated)
		return NULL;

	// cache check. source_crc is only read by TEXPREF_OVERWRITE lookups and the
	// conchars colour cache, so skip hashing large model/world textures.
	if (format == SRC_EXTERNAL || format == SRC_LIGHTMAP || !(flags & (TEXPREF_OVERWRITE | TEXPREF_CONCHARS)))
		crc = 0;
	else
		crc = CRC_Block(data, TexMgr_ImageSize(width, height, format));
	if ((flags & TEXPREF_OVERWRITE) && (glt = TexMgr_FindTexture (owner, name)))
	{
		if (glt->source_crc == crc)
			return glt;
	}

	/* Include file decoding in the temporary allocation scope. TGA and LMP
	 * decoders use the hunk; repeated HUD refreshes must release those pixels. */
	mark = Hunk_LowMark();
	if (format == SRC_EXTERNAL)
	{
		data = Image_LoadImageFrom (source_file, TexMgr_MinPathID (owner, flags), &width, &height, &fmt, &malloced); //simple file
		if (!data && (flags & TEXPREF_ALLOWMISSING))
		{
			Hunk_FreeToLowMark(mark);
			return NULL;	//don't allocate anything.
		}
	}

	if (!glt)
		glt = TexMgr_NewTexture ();
	else
		TexMgr_FreeOwnedSource(glt);

	// copy data
	glt->owner = owner;
	q_strlcpy (glt->name, name, sizeof(glt->name));
	glt->width = width;
	glt->height = height;
	glt->flags = flags;
	glt->shirt.type = 0;
	glt->pants.type = 0;
	q_strlcpy (glt->source_file, source_file, sizeof(glt->source_file));
	glt->source_offset = source_offset;
	glt->source_min_path_id = TexMgr_MinPathID (owner, flags);
	glt->source_format = format;
	glt->source_width = width;
	glt->source_height = height;
	glt->source_crc = crc;

	//upload it
	switch (glt->source_format)
	{
	case SRC_INDEXED:
		TexMgr_LoadImage8 (glt, data);
		break;
	case SRC_LIGHTMAP:
		TexMgr_LoadLightmap (glt, data);
		break;
	case SRC_EXTERNAL:
		if (!data)
		{
			glt->source_width = glt->source_height = 1;
			glt->width = glt->source_width;
			glt->height = glt->source_height;
			TexMgr_LoadImage8 (glt, (byte*)"\x07");

			glt->source_width = glt->source_height = 0;
			glt->width = glt->source_width;
			glt->height = glt->source_height;
		}
		else
		{
			glt->width = glt->source_width;
			glt->height = glt->source_height;
			if (fmt == SRC_RGBA)
				TexMgr_LoadImage32 (glt, (unsigned *)data);
			else if (fmt == SRC_INDEXED)
				TexMgr_LoadImage8 (glt, data);
			else
				TexMgr_LoadImageCompressed (glt, fmt, data);
			if (malloced)
				free(data);
		}
		break;
	case SRC_RGBA:
		TexMgr_LoadImage32 (glt, (unsigned *)data);
		break;
	default:
		TexMgr_LoadImageCompressed (glt, fmt, data);
		break;
	}

	Hunk_FreeToLowMark(mark);

	return glt;
}

/*
================================================================================

	COLORMAPPING AND TEXTURE RELOADING

================================================================================
*/

/*
================
TexMgr_ReloadImage -- reloads a texture, and colormaps it if needed
================
*/
void TexMgr_ReloadImage (gltexture_t *glt, plcolour_t shirt, plcolour_t pants)
{
	byte	*data = NULL;
	int	mark;
	size_t size;
	qboolean malloced = false;
	enum srcformat fmt = glt->source_format;
	unsigned int old_flags = glt->flags;
//
// get source data
//
	mark = Hunk_LowMark ();

	if (glt->source_file[0] && glt->source_offset)
	{	//lump inside file
		fshandle_t f;
		COM_FOpenFile(glt->source_file, &f, NULL);
		if (!FS_IsOpen(&f)) goto invalid_source;
		FS_fseek(&f, glt->source_offset, SEEK_CUR);

		size = TexMgr_ImageSize(glt->source_width, glt->source_height, glt->source_format);
		if (!size || size > INT_MAX)
		{
			FS_fclose(&f);
			goto invalid_source;
		}
		data = (byte *) Hunk_AllocNoFill ((int)size);
		if (FS_fread(data, 1, size, &f) != size) // woods
		{
			FS_fclose(&f);
			goto invalid_source;
		}
		FS_fclose(&f);
	}
	else if (glt->source_file[0] && !glt->source_offset)
	{
		int width, height;
		data = Image_LoadImageFrom (glt->source_file, glt->source_min_path_id, &width, &height, &fmt, &malloced); //simple file
		if (data)
		{
			glt->source_width = (unsigned int)width;
			glt->source_height = (unsigned int)height;
		}
	}
	else if (!glt->source_file[0] && glt->source_offset)
	{
		data = (byte *) glt->source_offset; //image in memory
	}
	if (!data) {
invalid_source:
		Con_DWarning("TexMgr_ReloadImage: invalid source for %s\n", glt->name);

		/*
		 * TexMgr_ReloadImages has already generated a new GL texture name.
		 * Leave it populated, otherwise a reload miss renders as a black
		 * incomplete texture until the model is loaded again.
		 */
		{
			unsigned int fallback[4] = {
				0xffff00ffu, 0xff000000u,
				0xff000000u, 0xffff00ffu,
			};
			const int oldwidth = glt->width;
			const int oldheight = glt->height;

			glt->width = 2;
			glt->height = 2;
			TexMgr_LoadImage32 (glt, fallback);
			glt->width = oldwidth;
			glt->height = oldheight;
			if (glt->owner && ((glt->flags ^ old_flags) & TEXPREF_ALPHAPIXELS))
				Mod_RefreshMD3AlphaSkin (glt->owner);
		}
		Hunk_FreeToLowMark(mark);
		return;
	}

	glt->width = glt->source_width;
	glt->height = glt->source_height;
//
// apply shirt and pants colors
//
// if shirt and pants are -1,-1, use existing shirt and pants colors
// if existing shirt and pants colors are -1,-1, don't bother colormapping
	if (shirt.type || pants.type)
	{
		if (fmt == SRC_INDEXED)
		{
			glt->shirt = shirt;
			glt->pants = pants;
		}/*
		else
			Con_Printf ("TexMgr_ReloadImage: can't colormap a non SRC_INDEXED texture: %s\n", glt->name);*/
	}

//
// upload it
//
	switch (fmt)
	{
	case SRC_INDEXED:
		TexMgr_LoadImage8 (glt, data);
		break;
	case SRC_LIGHTMAP:
		TexMgr_LoadLightmap (glt, data);
		break;
	case SRC_EXTERNAL:
	case SRC_RGBA:
		TexMgr_LoadImage32 (glt, (unsigned *)data);
		break;
	default:
		TexMgr_LoadImageCompressed (glt, fmt, data);
		break;
	}

	if (glt->owner && ((glt->flags ^ old_flags) & TEXPREF_ALPHAPIXELS))
		Mod_RefreshMD3AlphaSkin (glt->owner);

	if (malloced)
		free(data);
	Hunk_FreeToLowMark(mark);
}

/* Models and UI are refreshed by their owners so padded UVs stay in sync.
 * Other texture users retain their managed records and GL names. */
static qboolean TexMgr_TextureSizeChanged (const gltexture_t *glt)
{
	int width = glt->source_width, height = glt->source_height;
	int mipwidth, mipheight, picmip;
	/* Map textures also have a grayscale policy. Always refresh those, even
	 * when toggling its sign leaves their upload dimensions unchanged. */
	if (strstr (glt->name, "maps"))
		return true;
	if ((glt->flags & TEXPREF_NOPICMIP) && !(glt->flags & TEXPREF_PAD))
		return false;
	/* External/packed files need decoding to know their upload format and
	 * available mip levels. Keep the conservative path for those records. */
	if (glt->source_format != SRC_INDEXED && glt->source_format != SRC_RGBA)
		return true;
	if (glt->source_format == SRC_INDEXED && (glt->flags & TEXPREF_PAD))
	{
		width = TexMgr_PadConditional (width);
		height = TexMgr_PadConditional (height);
	}
	if (!gl_texture_NPOT)
	{
		width = TexMgr_Pad (width);
		height = TexMgr_Pad (height);
	}
	picmip = (glt->flags & TEXPREF_NOPICMIP) ? 0 : (int)gl_picmip.value;
	mipwidth = TexMgr_SafeTextureSize2 (width >> picmip);
	mipheight = TexMgr_SafeTextureSize2 (height >> picmip);
	if (strstr (glt->name, "*") && r_fastturb.value)
		mipwidth = mipheight = 1;
	while (width > mipwidth)
		width >>= 1;
	while (height > mipheight)
		height >>= 1;
	return (unsigned int)width != glt->width || (unsigned int)height != glt->height;
}

void TexMgr_ReloadTextureSettings (void)
{
	gltexture_t *glt;
	TexMgr_ColormapTexture_Free (NULL);
	/* Only ownerless records are reloaded here. Cache eviction can remove
	 * model textures from the list, but cannot free the current record.
	 * Let it release those textures instead of orphaning their GL objects. */
	for (glt = active_gltextures; glt; glt = glt->next)
		if (!glt->owner && glt->source_format != SRC_LIGHTMAP && !(glt->flags & TEXPREF_UI) &&
			TexMgr_TextureSizeChanged (glt))
			TexMgr_ReloadImage (glt, plcolour_none, plcolour_none);
}

/* Reload all images after video restart has discarded their GL objects. */
void TexMgr_ReloadImages (void)
{
	gltexture_t *glt;

// ericw -- tricky bug: if the hunk is almost full, an allocation in TexMgr_ReloadImage
// triggers cache items to be freed, which calls back into TexMgr to free the
// texture. If this frees 'glt' in the loop below, the active_gltextures
// list gets corrupted.
// A test case is jam3_tronyn.bsp with -heapsize 65536, and do several mode
// switches/fullscreen toggles
// 2015-09-04 -- Cache_Flush workaround was causing issues (http://sourceforge.net/p/quakespasm/bugs/10/)
// switching to a boolean flag.
	in_reload_images = true;

	TexMgr_ColormapTexture_Free(NULL);	//just flush colourmapped cache instead of reloading them all unecessarily.
	GL_ClearBindings ();
	if (texmgr_names_context != SDL_GL_GetCurrentContext ())
		texmgr_numnames = 0;	// pooled names belonged to the old context

	for (glt = active_gltextures; glt; glt = glt->next)
	{
		glGenTextures(1, &glt->texnum);
		TexMgr_ReloadImage (glt, plcolour_none, plcolour_none);
	}

	in_reload_images = false;
}

/*
================
TexMgr_ReloadNobrightImages -- reloads all texture that were loaded with the nobright palette.  called when gl_fullbrights changes
================
*/
void TexMgr_ReloadNobrightImages (void)
{
	gltexture_t *glt;

	for (glt = active_gltextures; glt; glt = glt->next)
		if (glt->flags & TEXPREF_NOBRIGHT)
			TexMgr_ReloadImage(glt, plcolour_none, plcolour_none);
}


static struct
{
	struct gltexture_s *basetex;
	struct gltexture_s *coloured;
	plcolour_t upper;
	plcolour_t lower;
	double usetime;
} colourmappedtexture[MAX_SCOREBOARD*2];
static size_t numcolourmappedtextures;
static void TexMgr_ColormapTexture_Free(struct gltexture_s *basetex)
{
	int i;
	if (basetex)
	{	//kill a single one.
		basetex->flags &= ~TEXPREF_COLOURMAPPED;

		for (i = 0; i < numcolourmappedtextures; i++)
		{
			if (colourmappedtexture[i].basetex == basetex)
			{
				TexMgr_FreeTexture(colourmappedtexture[i].coloured);
				colourmappedtexture[i].basetex = NULL;
				colourmappedtexture[i].usetime = FLT_MIN;
				colourmappedtexture[i].coloured = NULL;
				//may be multiple combinations of the same texture.
			}
		}
	}
	else
	{	//kill em all
		for (i = 0; i < numcolourmappedtextures; i++)
		{
			if (colourmappedtexture[i].coloured)
				TexMgr_FreeTexture(colourmappedtexture[i].coloured);
			colourmappedtexture[i].coloured = NULL;
			colourmappedtexture[i].basetex = NULL;
		}
		numcolourmappedtextures = 0;
	}
}
struct gltexture_s *TexMgr_ColormapTexture(struct gltexture_s *basetex, plcolour_t lower, plcolour_t upper)
{
	int oldest;
	float otime;
	int i;
	struct gltexture_s *glt;
	if (!basetex)
		return NULL;
	for (i = 0; i < numcolourmappedtextures; i++)
	{
		if (colourmappedtexture[i].basetex == basetex && colourmappedtexture[i].upper.key == upper.key && colourmappedtexture[i].lower.key == lower.key)
		{
			colourmappedtexture[i].usetime = realtime;
			return colourmappedtexture[i].coloured;
		}
	}
	if (numcolourmappedtextures < countof(colourmappedtexture))
		oldest = (int)numcolourmappedtextures++;	//just use a new one
	else
	{
		otime = colourmappedtexture[oldest=0].usetime;
		for (i = 1; i < countof(colourmappedtexture); i++)
		{
			if (otime > colourmappedtexture[i].usetime)
				otime = colourmappedtexture[oldest=i].usetime;
		}
	}
	if (colourmappedtexture[oldest].coloured)
		TexMgr_FreeTexture(colourmappedtexture[oldest].coloured);	//was previously used...

	colourmappedtexture[oldest].basetex = basetex;
	colourmappedtexture[oldest].upper = upper;
	colourmappedtexture[oldest].lower = lower;

	//create the new texture from the existing one
	colourmappedtexture[oldest].coloured = glt = TexMgr_NewTexture ();
	glt->owner = NULL; //don't get clobbered by mistake
	q_strlcpy (glt->name, basetex->name, sizeof(glt->name));
	glt->width = basetex->width;
	glt->height = basetex->height;
	glt->flags = (basetex->flags & ~(TEXPREF_OWNSOURCE | TEXPREF_MALLOCSOURCE))|TEXPREF_OVERWRITE;
	glt->shirt = upper;
	glt->pants = lower;
	q_strlcpy (glt->source_file, basetex->source_file, sizeof(glt->source_file));
	glt->source_offset = basetex->source_offset;
	glt->source_min_path_id = basetex->source_min_path_id;	//the copy has no owner to ask
	glt->source_format = basetex->source_format;
	glt->source_width = basetex->source_width;
	glt->source_height = basetex->source_height;
	glt->source_crc = basetex->source_crc+1;	//something wrong so we don't get found so easily...

	// Avoid freeing owner textures if reload allocations flush the cache.
	{
		qboolean saved_in_reload_images = in_reload_images;
		in_reload_images = true;
		TexMgr_ReloadImage(glt, upper, lower);
		in_reload_images = saved_in_reload_images;
	}

	basetex->flags |= TEXPREF_COLOURMAPPED;	//so we clean up other textures spawned from it too.

	colourmappedtexture[oldest].usetime = realtime;
	return colourmappedtexture[oldest].coloured;
}


/*
================================================================================

	TEXTURE BINDING / TEXTURE UNIT SWITCHING

================================================================================
*/

static GLuint	currenttexture[8] = {GL_UNUSED_TEXTURE, GL_UNUSED_TEXTURE, GL_UNUSED_TEXTURE, GL_UNUSED_TEXTURE, GL_UNUSED_TEXTURE, GL_UNUSED_TEXTURE, GL_UNUSED_TEXTURE, GL_UNUSED_TEXTURE}; // to avoid unnecessary texture sets
static GLenum	currenttarget = GL_TEXTURE0_ARB;
qboolean	mtexenabled = false;

GLenum GL_GetActiveTextureUnit (void)
{
	return currenttarget;
}

/*
================
GL_SelectTexture -- johnfitz -- rewritten
================
*/
void GL_SelectTexture (GLenum target)
{
	if (target == currenttarget)
		return;

	GL_SelectTextureFunc(target);
	currenttarget = target;
}

/*
================
GL_DisableMultitexture -- selects texture unit 0
================
*/
void GL_DisableMultitexture(void)
{
	if (mtexenabled)
	{
		glDisable(GL_TEXTURE_2D);
		GL_SelectTexture(GL_TEXTURE0_ARB);
		mtexenabled = false;
	}
}

/*
================
GL_EnableMultitexture -- selects texture unit 1
================
*/
void GL_EnableMultitexture(void)
{
	if (gl_mtexable)
	{
		GL_SelectTexture(GL_TEXTURE1_ARB);
		glEnable(GL_TEXTURE_2D);
		mtexenabled = true;
	}
}

/*
================
GL_Bind -- johnfitz -- heavy revision
================
*/
void GL_BindTextureName (GLuint name)
{
	int unit = (int)(currenttarget - GL_TEXTURE0_ARB);

	glBindTexture (GL_TEXTURE_2D, name);
	if (unit >= 0 && unit < (int)countof(currenttexture))
		currenttexture[unit] = name;
}

void GL_Bind (gltexture_t *texture)
{
	int unit = (int)(currenttarget - GL_TEXTURE0_ARB);

	if (!texture)
		texture = nulltexture;

	if (unit < 0 || unit >= (int)countof(currenttexture))
	{
		glBindTexture (GL_TEXTURE_2D, texture->texnum);
		texture->visframe = r_framecount;
		return;
	}

	if (texture->texnum != currenttexture[unit])
	{
		currenttexture[unit] = texture->texnum;
		glBindTexture (GL_TEXTURE_2D, texture->texnum);
		texture->visframe = r_framecount;
	}
}

/*
================
GL_DeleteTexture -- ericw

Wrapper around glDeleteTextures that also clears the given texture number
from our per-TMU cached texture binding table.
================
*/
static void GL_DeleteTexture (gltexture_t *texture)
{
	int i;
	glDeleteTextures (1, &texture->texnum);

	for (i = 0; i < countof(currenttexture); i++)
		if (texture->texnum == currenttexture[i]) currenttexture[i] = GL_UNUSED_TEXTURE;

	texture->texnum = 0;
}

/*
================
GL_ClearBindings -- ericw

Invalidates cached bindings, so the next GL_Bind calls for each TMU will
make real glBindTexture calls.
Call this after changing the binding outside of GL_Bind.
================
*/
void GL_ClearBindings(void)
{
	int i;
	for (i = 0; i < countof(currenttexture); i++)
	{
		currenttexture[i] = GL_UNUSED_TEXTURE;
	}
}
