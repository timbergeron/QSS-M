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
// r_main.c

#include "quakedef.h"
#include "glquake.h"
#include <math.h> // woods #beamspoly

vec3_t		modelorg;

static entity_t r_worldentity;	//so we can make sure currententity is valid
entity_t	*currententity;

int			r_visframecount;	// bumped when going to a new PVS
int			r_framecount;		// used for dlight push checking

mplane_t	frustum[5]; // four sides, plus the oblique near plane in teleporter views
int r_frustumplanes = 4;

//johnfitz -- rendering statistics
int rs_brushpolys, rs_aliaspolys, rs_skypolys;
int rs_dynamiclightmaps, rs_brushpasses, rs_aliaspasses, rs_skypasses;

//
// view origin
//
vec3_t	vup;
vec3_t	vpn;
vec3_t	vright;
vec3_t	r_origin;
mat4_t	r_world_matrix;
mat4_t	r_projection_matrix;
int		r_viewport[4];
qboolean	r_view_matrices_valid;

float r_fovx, r_fovy; //johnfitz -- rendering fov may be different becuase of r_waterwarp and r_stereo
static qboolean water_warp;

extern byte* SV_FatPVS (vec3_t org, qmodel_t* worldmodel); // woods #iwshowbboxes
extern qboolean SV_EdictInPVS (edict_t* test, byte* pvs); // woods #iwshowbboxes
extern qboolean SV_BoxInPVS (vec3_t mins, vec3_t maxs, byte* pvs, mnode_t* node); // woods #iwshowbboxes
extern char	skybox_name[1024]; // woods -- #fastsky2
extern qboolean externalskyloaded; // woods #fastsky2

//
// screen size info
//
refdef_t	r_refdef;

mleaf_t		*r_viewleaf, *r_oldviewleaf;

int		d_lightstylevalue[MAX_LIGHTSTYLES];	// 8.8 fraction of base light value

cvar_t	cl_damagehue = {"cl_damagehue", "1",CVAR_ARCHIVE};  // woods #damage
cvar_t	cl_damagehuecolor = {"cl_damagehuecolor", "0xeb580e",CVAR_ARCHIVE};  // woods #damage
cvar_t	cl_autodemo = {"cl_autodemo","0",CVAR_ARCHIVE};	//R00k   // woods #autodemo

cvar_t	r_norefresh = {"r_norefresh","0",CVAR_NONE};
cvar_t	r_drawentities = {"r_drawentities","1",CVAR_NONE};
cvar_t	r_drawviewmodel = {"r_drawviewmodel","1",CVAR_ARCHIVE};
cvar_t	r_speeds = {"r_speeds","0",CVAR_NONE};
cvar_t	r_pos = {"r_pos","0",CVAR_NONE};
cvar_t	r_fullbright = {"r_fullbright","0",CVAR_NONE};
cvar_t	r_lightmap = {"r_lightmap","0",CVAR_ARCHIVE};
cvar_t	r_shadows = {"r_shadows","0",CVAR_ARCHIVE};
cvar_t	r_shadows_groundcheck = {"r_shadows_groundcheck","1",CVAR_ARCHIVE}; // woods #shadow
cvar_t	r_shadows_bmodels = {"r_shadows_bmodels","0",CVAR_ARCHIVE}; // woods #shadow
cvar_t	r_wateralpha = {"r_wateralpha","1",CVAR_ARCHIVE};
cvar_t	r_dynamic = {"r_dynamic","1",CVAR_ARCHIVE};
cvar_t	r_novis = {"r_novis","0",CVAR_ARCHIVE};

cvar_t	gl_finish = {"gl_finish","0",CVAR_ARCHIVE};
cvar_t	gl_clear = {"gl_clear","1",CVAR_NONE};
cvar_t	gl_cull = {"gl_cull","1",CVAR_NONE};
cvar_t	gl_smoothmodels = {"gl_smoothmodels","1",CVAR_NONE};
cvar_t	gl_affinemodels = {"gl_affinemodels","0",CVAR_NONE};
cvar_t	gl_polyblend = {"gl_polyblend","1",CVAR_ARCHIVE};
cvar_t	gl_flashblend = {"gl_flashblend","0",CVAR_ARCHIVE};
cvar_t	gl_playermip = {"gl_playermip","0",CVAR_NONE};
cvar_t	gl_nocolors = {"gl_nocolors","0",CVAR_NONE};
cvar_t	gl_enemycolor = {"gl_enemycolor","",CVAR_ARCHIVE}; // woods #enemycolors
cvar_t	gl_teamcolor = { "gl_teamcolor","",CVAR_ARCHIVE}; // woods #enemycolors
cvar_t	gl_laserpoint = {"gl_laserpoint","0", CVAR_ARCHIVE }; // woods #laser
cvar_t	gl_laserpoint_alpha = { "gl_laserpoint_alpha",".3", CVAR_ARCHIVE }; // woods #laser
cvar_t	gl_powerupshells = {"gl_powerupshells","1",CVAR_ARCHIVE}; // woods #powershell
cvar_t  gl_powerupshells_alpha = {"gl_powerupshells_alpha", "0.3"}; // woods #powershell
cvar_t	gl_powerupshells_glow = {"gl_powerupshells_glow", "0.5", CVAR_ARCHIVE}; // woods #powershell
cvar_t	gl_powerupshells_width = {"gl_powerupshells_width", "1", CVAR_ARCHIVE}; // woods #powershell
cvar_t	gl_motion_blur = {"gl_motion_blur", "0", CVAR_ARCHIVE}; // woods #motionblur

//johnfitz -- new cvars
cvar_t	r_stereo = {"r_stereo","0",CVAR_NONE};
cvar_t	r_stereodepth = {"r_stereodepth","128",CVAR_NONE};
cvar_t	r_clearcolor = {"r_clearcolor","2",CVAR_ARCHIVE};
cvar_t	r_drawflat = {"r_drawflat","0",CVAR_NONE};
cvar_t	r_flatlightstyles = {"r_flatlightstyles", "0", CVAR_NONE};
cvar_t	gl_fullbrights = {"gl_fullbrights", "1", CVAR_ARCHIVE};
cvar_t	gl_farclip = {"gl_farclip", "65536", CVAR_ARCHIVE};
cvar_t	gl_overbright = {"gl_overbright", "1", CVAR_ARCHIVE};
cvar_t	gl_caustics = {"gl_caustics", ".5", CVAR_ARCHIVE}; // woods #caustics
cvar_t	r_grass = {"r_grass", "0", CVAR_ARCHIVE}; // woods #grass
cvar_t	r_grass_tex = {"r_grass_tex", "ground1_1,ground1_6,wgrnd1_6,wgrass1_1", CVAR_ARCHIVE}; // woods #grass
cvar_t	gl_overbright_models = {"gl_overbright_models", "1", CVAR_ARCHIVE};
cvar_t	r_lightmap_extra4 = {"r_lightmap_extra4", "0", CVAR_ARCHIVE}; // approximate ericw light -extra4 sampling clientside; 1 = auto (skip decoupled or fine-scale lightmaps), 2 = always
cvar_t	r_textureless_dither = {"r_textureless_dither", "0", CVAR_ARCHIVE}; // dither textureless world lighting to hide 8-bit bands
cvar_t    r_aliaslightcache = {"r_aliaslightcache", "1", CVAR_ARCHIVE}; // tb -- cache unmoving alias model lightpoint samples
cvar_t	r_model_light_desat = {"r_model_light_desat", "-2", CVAR_ARCHIVE}; // woods #dedat
cvar_t	r_model_light_desat_list = {"r_models_light_desat_list", "progs/armor.mdl,progs/backpack.mdl,progs/bolt.mdl,progs/bolt2.mdl,progs/bolt3.mdl,progs/end1.mdl,progs/end2.mdl,progs/end3.mdl,progs/end4.mdl,progs/eyes.mdl,progs/g_light.mdl,progs/g_nail.mdl,progs/g_nail2.mdl,progs/g_rock.mdl,progs/g_rock2.mdl,progs/g_shot.mdl,progs/grenade.mdl,progs/invisibl.mdl,progs/invulner.mdl,progs/missile.mdl,progs/player.mdl,progs/quaddama.mdl,progs/s_spike.mdl,progs/spike.mdl,progs/w_spike.mdl,progs/bit.mdl,progs/flag.mdl,progs/flag2.mdl,progs/flag3.mdl,progs/ctfmodel.mdl,progs/star.mdl", CVAR_ARCHIVE}; // woods #dedat
cvar_t	r_oldskyleaf = {"r_oldskyleaf", "0", CVAR_NONE};
cvar_t	r_drawworld = {"r_drawworld", "1", CVAR_NONE};
cvar_t	r_showtris = {"r_showtris", "0", CVAR_NONE};
cvar_t	r_showbboxes = {"r_showbboxes", "0", CVAR_NONE};
cvar_t	r_showfields = {"r_showfields", "0", CVAR_NONE}; // 0=off; 1=bottom-right; 2=track focused entity
cvar_t	r_showlocs = {"r_showlocs", "0", CVAR_ARCHIVE}; // woods #locext
cvar_t	r_showlocs_y = {"r_showlocs_y", "30", CVAR_ARCHIVE }; // woods #locext
cvar_t	r_lerpmodels = {"r_lerpmodels", "1", CVAR_ARCHIVE};
cvar_t	r_lerpmove = {"r_lerpmove", "1", CVAR_ARCHIVE};
cvar_t	r_nolerp_list = {"r_nolerp_list", "progs/flame.mdl,progs/flame2.mdl,progs/braztall.mdl,progs/brazshrt.mdl,progs/longtrch.mdl,progs/flame_pyre.mdl,progs/v_saw.mdl,progs/v_xfist.mdl,progs/h2stuff/newfire.mdl", CVAR_ARCHIVE};
cvar_t	r_noshadow_list = {"r_noshadow_list", "progs/flame2.mdl,progs/flame.mdl,progs/bolt1.mdl,progs/bolt2.mdl,progs/bolt3.mdl,progs/laser.mdl,progs/candle.mdl,progs/candle1.mdl,progs/candle2.mdl,progs/candle3.mdl,progs/misc_candle1.mdl,progs/misc_candle2.mdl,progs/misc_candle3.mdl", CVAR_ARCHIVE};
cvar_t	r_nooutline_list = {"r_nooutline_list", "progs/bolt1.mdl,progs/bolt2.mdl,progs/bolt3.mdl,progs/bit.mdl, progs/star.mdl,progs/candle.mdl,progs/candle1.mdl,progs/candle2.mdl,progs/candle3.mdl,progs/misc_candle1.mdl,progs/misc_candle2.mdl,progs/misc_candle3.mdl", CVAR_ARCHIVE}; // woods #routline
cvar_t	r_outline = {"r_outline", "0", CVAR_ARCHIVE}; // woods #routline
cvar_t	r_outline_minpixels = {"r_outline_minpixels", "1", CVAR_ARCHIVE}; // woods #routline -- fade from four times this projected width, then skip the per-entity outline pass below it; 0 disables fade/cull
cvar_t	r_player_xray = {"r_player_xray", "0xFF0000 1.0 0", CVAR_ARCHIVE}; // woods #routline

//johnfitz

cvar_t	gl_zfix = {"gl_zfix", "0", CVAR_ARCHIVE}; // QuakeSpasm z-fighting fix

cvar_t	r_lavaalpha = {"r_lavaalpha","0",CVAR_ARCHIVE};
cvar_t	r_telealpha = {"r_telealpha","0",CVAR_ARCHIVE};
cvar_t	r_slimealpha = {"r_slimealpha","0",CVAR_ARCHIVE};

cvar_t	trace_any = {"trace_any","0",CVAR_NONE}; // woods #tracers
cvar_t	trace_any_contains = {"trace_any_contains","item_artifact_super_damage",CVAR_NONE}; // woods #tracers
cvar_t	r_drawflame = {"r_drawflame","1",CVAR_ARCHIVE}; // woods #drawflame (0 hides flames, -1 also mutes torch sounds)
cvar_t	r_drawcandle = {"r_drawcandle","1",CVAR_ARCHIVE};
cvar_t	r_alphasort = {"r_alphasort", "1", CVAR_ARCHIVE}; // woods #alphasort
cvar_t	r_aliasalphapixels = {"r_aliasalphapixels", "1", CVAR_ARCHIVE};

float	map_wateralpha, map_lavaalpha, map_telealpha, map_slimealpha;
float	map_fallbackalpha;

int	map_ctf_flag_style; // woods #alternateflags
extern int ogflagprecache, swapflagprecache, swapflagprecache2, swapflagprecache3; // woods #alternateflags

qboolean r_drawflat_cheatsafe, r_fullbright_cheatsafe, r_lightmap_cheatsafe, r_drawworld_cheatsafe; //johnfitz

cvar_t	r_scale = {"r_scale", "1", CVAR_ARCHIVE};
cvar_t	r_softemu = {"r_softemu", "0", CVAR_ARCHIVE};
cvar_t	r_softemu_lightmap_banding = {"r_softemu_lightmap_banding", "-1", CVAR_ARCHIVE}; // ironwail: -1 auto (r_softemu 3), 0 off, 1 on
cvar_t	r_ambient = {"r_ambient", "0", CVAR_ARCHIVE}; // woods #rambient

edict_t *bbox_focus = NULL;

void LaserSight(void);
static qboolean R_WarpScaleView_EnsureShader (void);
static float R_WaterWarpTime (void);


//==============================================================================
//
// GLSL GAMMA CORRECTION
//
//==============================================================================

static gltexture_t *r_lightningbeam_texture = NULL; // woods #beamspoly
static float r_lightningbeam_scroll = 0.0f; // woods #beamspoly

static GLuint r_gamma_texture;
static GLuint r_gamma_program;
static int r_gamma_texture_width, r_gamma_texture_height;
static GLuint r_gamma_fbo;
static GLuint r_gamma_depth_renderbuffer;
static qboolean r_gamma_fbo_active;	// scene FBO bound for the current frame
static qboolean r_scene_fbo_cleared;	// active scene FBO was already cleared for the first 3D pass
static qboolean r_gamma_fbo_failed; // retry after resize, AA change, or video restart
static qboolean r_gamma_texture_failed;
static qboolean r_gamma_texture_warned, r_gamma_fbo_warned;
typedef struct {
	GLuint fbo, color, depth;
	int samples;
} scene_msaa_t;
static scene_msaa_t r_scene_msaa;
static qboolean r_scene_msaa_changed = true;
static qboolean r_scene_msaa_failed, r_scene_msaa_memory_warned;
static int r_scene_request = -1, r_scene_width, r_scene_height;
static int r_scene_window_stencilbits;

static void GLSLGamma_DeleteMSAA (scene_msaa_t *target)
{
	if (target->fbo)
		GL_DeleteFramebuffersFunc (1, &target->fbo);
	if (target->color)
		GL_DeleteRenderbuffersFunc (1, &target->color);
	if (target->depth)
		GL_DeleteRenderbuffersFunc (1, &target->depth);
	memset (target, 0, sizeof(*target));
}

static void GLSLGamma_DeleteFBO (void)
{
	if (r_gamma_fbo)
	{
		GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
		GL_DeleteFramebuffersFunc (1, &r_gamma_fbo);
		r_gamma_fbo = 0;
	}
	if (r_gamma_depth_renderbuffer)
	{
		GL_DeleteRenderbuffersFunc (1, &r_gamma_depth_renderbuffer);
		r_gamma_depth_renderbuffer = 0;
	}
}

void GLSLGamma_MSAAChanged (void)
{
	r_scene_msaa_changed = true;
}

int GLSLGamma_MSAASamples (void)
{
	return r_scene_msaa.samples;
}

int GLSLGamma_MaxMSAA (void)
{
	GLint max_samples = 0;

	if (gl_msaa_able)
		glGetIntegerv (GL_MAX_SAMPLES, &max_samples);
	return q_min (max_samples, 16);
}

/* GL_MAX_SAMPLES is an upper bound, not a list of exact supported counts.
 * Keep conventional requests in the menu; its label also shows driver rounding. */
int GLSLGamma_NextMSAA (int dir)
{
	const int max_samples = GLSLGamma_MaxMSAA ();
	int samples, next = 0;
	int current = (int)vid_fsaa.value;

	for (samples = 2; samples <= max_samples; samples *= 2)
	{
		if (dir > 0 && samples > current)
			return samples;
		if (dir < 0 && (current == 0 || samples < current))
			next = samples;
	}
	return next;
}

static qboolean GLSLGamma_CreateMSAA (scene_msaa_t *target, int samples, int width, int height)
{
	GLenum status, error;
	GLint color_samples = 0, depth_samples = 0;

	while (glGetError () != GL_NO_ERROR) {}
	GL_GenRenderbuffersFunc (1, &target->color);
	GL_BindRenderbufferFunc (GL_RENDERBUFFER, target->color);
	GL_RenderbufferStorageMultisampleFunc (GL_RENDERBUFFER, samples, GL_RGBA8, width, height);
	GL_GetRenderbufferParameterivFunc (GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &color_samples);
	GL_GenRenderbuffersFunc (1, &target->depth);
	GL_BindRenderbufferFunc (GL_RENDERBUFFER, target->depth);
	GL_RenderbufferStorageMultisampleFunc (GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, width, height);
	GL_GetRenderbufferParameterivFunc (GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &depth_samples);
	GL_GenFramebuffersFunc (1, &target->fbo);
	GL_BindFramebufferFunc (GL_FRAMEBUFFER, target->fbo);
	GL_FramebufferRenderbufferFunc (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, target->color);
	GL_FramebufferRenderbufferFunc (GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, target->depth);
	GL_FramebufferRenderbufferFunc (GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, target->depth);
	status = GL_CheckFramebufferStatusFunc (GL_FRAMEBUFFER);
	error = glGetError ();
	GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
	GL_BindRenderbufferFunc (GL_RENDERBUFFER, 0);
	if (error != GL_NO_ERROR || status != GL_FRAMEBUFFER_COMPLETE || color_samples < 2 || color_samples != depth_samples)
	{
		GLSLGamma_DeleteMSAA (target);
		return false;
	}
	target->samples = color_samples;
	return true;
}

/* Resolve color only. Mid-frame reads must restore the scene's bindings and
 * scissor, while the final resolve can leave the back buffer bound. */
static void GLSLGamma_ResolveMSAA (qboolean finishing)
{
	const GLuint read_fbo = gl_read_framebuffer, draw_fbo = gl_draw_framebuffer;

	if (!r_scene_msaa.fbo || !r_gamma_fbo_active)
		return;
	if (!finishing)
		glPushAttrib (GL_SCISSOR_BIT);
	glDisable (GL_SCISSOR_TEST);
	GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, r_scene_msaa.fbo);
	GL_BindFramebufferFunc (GL_DRAW_FRAMEBUFFER, r_gamma_fbo);
	GL_BlitFramebufferFunc (0, 0, glwidth, glheight, 0, 0, glwidth, glheight, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	if (finishing)
		GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
	else
	{
		GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, read_fbo);
		GL_BindFramebufferFunc (GL_DRAW_FRAMEBUFFER, draw_fbo);
		glPopAttrib ();
	}
}

static qboolean GLSLGamma_BeginSceneRead (GLuint *read_fbo)
{
	if (!r_scene_msaa.fbo || !r_gamma_fbo_active || gl_read_framebuffer != r_scene_msaa.fbo)
		return false;

	*read_fbo = gl_read_framebuffer;
	GLSLGamma_ResolveMSAA (false);
	GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, r_gamma_fbo);
	return true;
}

// A chase player's self-occlusion depth is temporary: later alpha entities and
// particles must still test against world depth. Keep its existing alpha order.
static struct {
	GLuint fbo, depth, read_fbo, draw_fbo;
	GLint width, height, samples, format, viewport[4];
	unsigned int copy_gen;
	qboolean copy_checked, copy_ok;
} r_alias_fade_depth;

static struct {
	qboolean queried;
	GLint samples, format;
} r_window_depth;

static void R_DeleteAliasFadeDepth (void)
{
	if (r_alias_fade_depth.fbo)
		GL_DeleteFramebuffersFunc(1, &r_alias_fade_depth.fbo);
	if (r_alias_fade_depth.depth)
		GL_DeleteRenderbuffersFunc(1, &r_alias_fade_depth.depth);
	memset(&r_alias_fade_depth, 0, sizeof(r_alias_fade_depth));
}

static void R_CopyAliasFadeDepth (qboolean restore)
{
	GLint *v = r_alias_fade_depth.viewport;
	glPushAttrib(GL_SCISSOR_BIT);
	glDisable(GL_SCISSOR_TEST);
	GL_BindFramebufferFunc(GL_READ_FRAMEBUFFER, restore ? r_alias_fade_depth.fbo : r_alias_fade_depth.draw_fbo);
	GL_BindFramebufferFunc(GL_DRAW_FRAMEBUFFER, restore ? r_alias_fade_depth.draw_fbo : r_alias_fade_depth.fbo);
	if (restore)
		GL_BlitFramebufferFunc(0, 0, v[2], v[3], v[0], v[1], v[0]+v[2], v[1]+v[3], GL_DEPTH_BUFFER_BIT, GL_NEAREST);
	else
		GL_BlitFramebufferFunc(v[0], v[1], v[0]+v[2], v[1]+v[3], 0, 0, v[2], v[3], GL_DEPTH_BUFFER_BIT, GL_NEAREST);
	GL_BindFramebufferFunc(GL_READ_FRAMEBUFFER, r_alias_fade_depth.read_fbo);
	GL_BindFramebufferFunc(GL_DRAW_FRAMEBUFFER, r_alias_fade_depth.draw_fbo);
	glPopAttrib();
}

static qboolean R_AliasFadeDepthFormat (GLuint draw_fbo, GLint *samples, GLint *format)
{
	GLint type, name, bits, stencilbits;
	const GLuint renderbuffer = gl_renderbuffer;

	if (draw_fbo && (draw_fbo == r_scene_msaa.fbo || draw_fbo == r_gamma_fbo ||
		draw_fbo == FXAA_SceneFramebuffer()))
	{
		*samples = draw_fbo == r_scene_msaa.fbo ? r_scene_msaa.samples : 0;
		*format = GL_DEPTH24_STENCIL8;
		return true;
	}
	if (draw_fbo)
	{
		glGetIntegerv(GL_SAMPLES, samples);
		GL_GetFramebufferAttachmentParameterivFunc(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
		if (type != GL_RENDERBUFFER)
			return false;
		GL_GetFramebufferAttachmentParameterivFunc(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &name);
		GL_BindRenderbufferFunc(GL_RENDERBUFFER, name);
		GL_GetRenderbufferParameterivFunc(GL_RENDERBUFFER, GL_RENDERBUFFER_INTERNAL_FORMAT, format);
		GL_BindRenderbufferFunc(GL_RENDERBUFFER, renderbuffer);
		return glGetError() == GL_NO_ERROR;
	}

	if (!r_window_depth.queried)
	{
		glGetIntegerv(GL_SAMPLES, &r_window_depth.samples);
		glGetIntegerv(GL_DEPTH_BITS, &bits);
		glGetIntegerv(GL_STENCIL_BITS, &stencilbits);
		if (bits == 16)
			r_window_depth.format = GL_DEPTH_COMPONENT16;
		else if (bits == 24)
			r_window_depth.format = stencilbits ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT24;
		else if (bits == 32)
		{
			type = GL_UNSIGNED_NORMALIZED;
			if (gl_fbo_arb)
				GL_GetFramebufferAttachmentParameterivFunc(GL_DRAW_FRAMEBUFFER, GL_DEPTH, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &type);
			r_window_depth.format = type == GL_FLOAT ? (stencilbits ? GL_DEPTH32F_STENCIL8 : GL_DEPTH_COMPONENT32F) : GL_DEPTH_COMPONENT32;
		}
		r_window_depth.queried = true;
	}
	*samples = r_window_depth.samples;
	*format = r_window_depth.format;
	return *format != 0;
}

qboolean R_SaveAliasFadeDepth (void)
{
	const GLuint read_fbo = gl_read_framebuffer, draw_fbo = gl_draw_framebuffer;
	const GLuint renderbuffer = gl_renderbuffer;
	GLint samples, format, fallback_viewport[4];
	GLenum status;
	const GLint *viewport = r_viewport;

	if (!gl_fbo_able || !GL_BlitFramebufferFunc || !GL_GetRenderbufferParameterivFunc ||
		!GL_GetFramebufferAttachmentParameterivFunc)
		return false;
	if (draw_fbo && draw_fbo != r_scene_msaa.fbo && draw_fbo != r_gamma_fbo && draw_fbo != FXAA_SceneFramebuffer())
	{
		glGetIntegerv(GL_VIEWPORT, fallback_viewport);
		viewport = fallback_viewport;
	}
	if (viewport[2] <= 0 || viewport[3] <= 0 || !R_AliasFadeDepthFormat(draw_fbo, &samples, &format) ||
		(samples && !GL_RenderbufferStorageMultisampleFunc))
		return false;

	if (!r_alias_fade_depth.fbo || r_alias_fade_depth.width != viewport[2] ||
		r_alias_fade_depth.height != viewport[3] || r_alias_fade_depth.samples != samples ||
		r_alias_fade_depth.format != format)
	{
		R_DeleteAliasFadeDepth();
		while (glGetError () != GL_NO_ERROR) {}
		GL_GenFramebuffersFunc(1, &r_alias_fade_depth.fbo);
		GL_GenRenderbuffersFunc(1, &r_alias_fade_depth.depth);
		GL_BindRenderbufferFunc(GL_RENDERBUFFER, r_alias_fade_depth.depth);
		if (samples)
			GL_RenderbufferStorageMultisampleFunc(GL_RENDERBUFFER, samples, format, viewport[2], viewport[3]);
		else
			GL_RenderbufferStorageFunc(GL_RENDERBUFFER, format, viewport[2], viewport[3]);
		GL_BindFramebufferFunc(GL_FRAMEBUFFER, r_alias_fade_depth.fbo);
		GL_FramebufferRenderbufferFunc(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, r_alias_fade_depth.depth);
		glDrawBuffer(GL_NONE);
		glReadBuffer(GL_NONE);
		status = GL_CheckFramebufferStatusFunc(GL_FRAMEBUFFER);
		GL_BindRenderbufferFunc(GL_RENDERBUFFER, renderbuffer);
		GL_BindFramebufferFunc(GL_READ_FRAMEBUFFER, read_fbo);
		GL_BindFramebufferFunc(GL_DRAW_FRAMEBUFFER, draw_fbo);
		if (glGetError() != GL_NO_ERROR || status != GL_FRAMEBUFFER_COMPLETE)
		{
			R_DeleteAliasFadeDepth();
			return false;
		}
		r_alias_fade_depth.width = viewport[2];
		r_alias_fade_depth.height = viewport[3];
		r_alias_fade_depth.samples = samples;
		r_alias_fade_depth.format = format;
	}
	if (r_alias_fade_depth.draw_fbo != draw_fbo || r_alias_fade_depth.copy_gen != gl_fbo_delete_gen)
		r_alias_fade_depth.copy_checked = false;
	r_alias_fade_depth.read_fbo = read_fbo;
	r_alias_fade_depth.draw_fbo = draw_fbo;
	r_alias_fade_depth.copy_gen = gl_fbo_delete_gen;
	memcpy(r_alias_fade_depth.viewport, viewport, sizeof(r_alias_fade_depth.viewport));
	if (r_alias_fade_depth.copy_checked && !r_alias_fade_depth.copy_ok)
		return false;
	if (!r_alias_fade_depth.copy_checked)
		while (glGetError () != GL_NO_ERROR) {}
	R_CopyAliasFadeDepth(false);
	// Depth formats must match exactly. Check on target changes, when a
	// driver may reject the copy, and keep successful frames query-free.
	if (!r_alias_fade_depth.copy_checked)
	{
		r_alias_fade_depth.copy_ok = glGetError() == GL_NO_ERROR;
		r_alias_fade_depth.copy_checked = true;
	}
	return r_alias_fade_depth.copy_ok;
}

void R_RestoreAliasFadeDepth (void)
{
	R_CopyAliasFadeDepth(true);
}

/* User-created multisample FBOs cannot be read by CopyTexSubImage or ReadPixels. */
void GL_CopySceneToTexture (int x, int y, int width, int height)
{
	GLuint read_fbo;
	qboolean resolved = GLSLGamma_BeginSceneRead (&read_fbo);
	glCopyTexSubImage2D (GL_TEXTURE_2D, 0, 0, 0, x, y, width, height);
	if (resolved)
		GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, read_fbo);
}

void GL_ReadScenePixels (int x, int y, int width, int height, GLenum format, GLenum type, void *pixels)
{
	GLuint read_fbo;
	qboolean resolved = GLSLGamma_BeginSceneRead (&read_fbo);
	glReadPixels (x, y, width, height, format, type, pixels);
	if (resolved)
		GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, read_fbo);
}
static GLuint r_softemu_lut_texture;
static GLuint r_softemu_palette_texture;
static qboolean r_softemu_lut_built;
static unsigned int r_softemu_lut_palette_hash;
static qboolean r_softemu_palette_texture_allocated;
static qboolean r_softemu_palette_valid;
static unsigned int r_softemu_palette_hash;
static float r_softemu_palette_gamma;
static float r_softemu_palette_contrast;
static vec4_t r_softemu_palette_blend;

#define SOFTEMU_LUT_BITS 6
#define SOFTEMU_LUT_SIZE (1 << SOFTEMU_LUT_BITS)
#define SOFTEMU_LUT_TEXWIDTH 512
#define SOFTEMU_LUT_TEXHEIGHT 512

// uniforms used in gamma shader
static GLint  gammaLoc;
static GLint  contrastLoc;
static GLint  textureLoc;
static GLint  softEmuModeLoc;
static GLint  softEmuLUTLoc;
static GLint  softEmuPaletteLoc;

/*
=============
GLSLGamma_DeleteTexture
=============
*/
void GLSLGamma_DeleteTexture (void)
{
	memset(&r_window_depth, 0, sizeof(r_window_depth));
	if (r_gamma_fbo_active)
		gl_stencilbits = r_scene_window_stencilbits;
	R_DeleteAliasFadeDepth();
	GLSLGamma_DeleteMSAA (&r_scene_msaa);
	r_scene_msaa_changed = true;
	r_scene_request = -1;
	r_scene_width = r_scene_height = 0;
	GLSLGamma_DeleteFBO ();
	r_gamma_fbo_active = false;
	r_gamma_fbo_failed = false;
	r_gamma_texture_failed = false;
	r_gamma_texture_warned = r_gamma_fbo_warned = false;
	r_scene_msaa_failed = r_scene_msaa_memory_warned = false;
	r_gamma_texture_width = r_gamma_texture_height = 0;
	glDeleteTextures (1, &r_gamma_texture);
	glDeleteTextures (1, &r_softemu_lut_texture);
	glDeleteTextures (1, &r_softemu_palette_texture);
	r_gamma_texture = 0;
	r_softemu_lut_texture = 0;
	r_softemu_palette_texture = 0;
	GL_ClearBindings ();
	r_softemu_lut_built = false;
	r_softemu_lut_palette_hash = 0;
	r_softemu_palette_texture_allocated = false;
	r_softemu_palette_valid = false;
	r_softemu_palette_hash = 0;
	r_gamma_program = 0; // deleted in R_DeleteShaders
}

static unsigned int GLSLGamma_SoftEmuPaletteHash (void)
{
	const byte *pal = (const byte *)d_8to24table;
	unsigned int hash = 2166136261u;
	int i;

	for (i = 0; i < 256 * 4; i++)
	{
		hash ^= pal[i];
		hash *= 16777619u;
	}

	return hash;
}

static int GLSLGamma_SoftEmuMode (void)
{
	return CLAMP(0, (int)r_softemu.value, 3);
}

static qboolean GLSLGamma_SoftEmuAvailable (void)
{
	return GLSLGamma_SoftEmuMode() > 0 && gl_glsl_gamma_able && gl_mtexable && gl_max_texture_image_units >= 3;
}

static qboolean GLSLGamma_SoftEmuApplyBlend (void)
{
	if (!gl_polyblend.value || v_blend[3] <= 0.0f)
		return false;
	if ((int)gl_polyblend.value == 2)
		return false;
	return v_blend[0] > 0.001f || v_blend[1] > 0.001f || v_blend[2] > 0.001f;
}

/* Console warnings can redraw while disconnected or signing on. Never allow
 * that redraw to replace a frame while its postprocessing is in progress. */
static void GLSLGamma_Warning (const char *format, ...) FUNC_PRINTF(1,2);
static void GLSLGamma_Warning (const char *format, ...)
{
	va_list args;
	char message[1024];
	qboolean disabled = scr_disabled_for_loading;
	va_start (args, format);
	q_vsnprintf (message, sizeof(message), format, args);
	va_end (args);
	scr_disabled_for_loading = true;
	Con_Warning ("%s", message);
	scr_disabled_for_loading = disabled;
}

static qboolean GLSLGamma_EnsureSoftEmuLUT (void)
{
	byte *lutdata;
	byte pal[256][3];
	unsigned int palette_hash;
	int r, g, b, i;

	palette_hash = GLSLGamma_SoftEmuPaletteHash();
	if (r_softemu_lut_built && r_softemu_lut_texture && r_softemu_lut_palette_hash == palette_hash)
		return true;

	lutdata = (byte *) malloc(SOFTEMU_LUT_TEXWIDTH * SOFTEMU_LUT_TEXHEIGHT);
	if (!lutdata)
	{
		GLSLGamma_Warning("softemu: couldn't allocate palette LUT\n");
		return false;
	}

	for (i = 0; i < 256; i++)
	{
		byte *src = (byte *)&d_8to24table[i];
		pal[i][0] = src[0];
		pal[i][1] = src[1];
		pal[i][2] = src[2];
	}

	for (b = 0; b < SOFTEMU_LUT_SIZE; b++)
	{
		int bb = (b * 255 + (SOFTEMU_LUT_SIZE - 1) / 2) / (SOFTEMU_LUT_SIZE - 1);
		for (g = 0; g < SOFTEMU_LUT_SIZE; g++)
		{
			int gg = (g * 255 + (SOFTEMU_LUT_SIZE - 1) / 2) / (SOFTEMU_LUT_SIZE - 1);
			for (r = 0; r < SOFTEMU_LUT_SIZE; r++)
			{
				int rr = (r * 255 + (SOFTEMU_LUT_SIZE - 1) / 2) / (SOFTEMU_LUT_SIZE - 1);
				int best = 0;
				int bestdist = INT_MAX;
				int flat = r + g * SOFTEMU_LUT_SIZE + b * SOFTEMU_LUT_SIZE * SOFTEMU_LUT_SIZE;

				for (i = 0; i < 256; i++)
				{
					int dr = rr - pal[i][0];
					int dg = gg - pal[i][1];
					int db = bb - pal[i][2];
					int dist = dr * dr + dg * dg + db * db;

					if (dist < bestdist)
					{
						bestdist = dist;
						best = i;
						if (!dist)
							break;
					}
				}

				lutdata[flat] = (byte)best;
			}
		}
	}

	if (!r_softemu_lut_texture)
		glGenTextures(1, &r_softemu_lut_texture);
	if (!r_softemu_lut_texture)
	{
		free(lutdata);
		return false;
	}

	GL_SelectTexture(GL_TEXTURE1_ARB);
	glBindTexture(GL_TEXTURE_2D, r_softemu_lut_texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE8, SOFTEMU_LUT_TEXWIDTH, SOFTEMU_LUT_TEXHEIGHT, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, lutdata);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	GL_SelectTexture(GL_TEXTURE0_ARB);
	GL_ClearBindings ();

	free(lutdata);
	r_softemu_lut_built = true;
	r_softemu_lut_palette_hash = palette_hash;
	return true;
}

static qboolean GLSLGamma_UpdateSoftEmuPalette (float gamma_value, float contrast_value);

void GLSLGamma_SoftEmuPrecache (void)
{
	float gamma_value;
	float contrast_value;

	if (!GLSLGamma_SoftEmuAvailable())
		return;
	gamma_value = q_min(GAMMA_MAX, q_max(GAMMA_MIN-.3, vid_gamma.value));
	contrast_value = q_min(2.0f, q_max(1.0f, vid_contrast.value));
	if (!GLSLGamma_EnsureSoftEmuLUT())
		return;
	GLSLGamma_UpdateSoftEmuPalette(gamma_value, contrast_value);
	GL_ClearBindings ();
}

static qboolean GLSLGamma_UpdateSoftEmuPalette (float gamma_value, float contrast_value)
{
	byte paldata[256 * 4];
	qboolean blend = GLSLGamma_SoftEmuApplyBlend();
	unsigned int palette_hash = GLSLGamma_SoftEmuPaletteHash();
	vec4_t blendvalue = {0, 0, 0, 0};
	qboolean dirty;
	int i;

	if (!r_softemu_palette_texture)
		glGenTextures(1, &r_softemu_palette_texture);
	if (!r_softemu_palette_texture)
		return false;

	if (blend)
		memcpy(blendvalue, v_blend, sizeof(blendvalue));

	dirty = !r_softemu_palette_valid ||
		r_softemu_palette_hash != palette_hash ||
		r_softemu_palette_gamma != gamma_value ||
		r_softemu_palette_contrast != contrast_value ||
		memcmp(r_softemu_palette_blend, blendvalue, sizeof(blendvalue));

	if (!r_softemu_palette_texture_allocated)
	{
		GL_SelectTexture(GL_TEXTURE2_ARB);
		glBindTexture(GL_TEXTURE_2D, r_softemu_palette_texture);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		GL_SelectTexture(GL_TEXTURE0_ARB);
		GL_ClearBindings ();
		r_softemu_palette_texture_allocated = true;
		dirty = true;
	}

	if (!dirty)
		return true;

	for (i = 0; i < 256; i++)
	{
		byte *src = (byte *)&d_8to24table[i];
		float r = src[0] / 255.0f;
		float g = src[1] / 255.0f;
		float b = src[2] / 255.0f;

		if (blend)
		{
			float a = CLAMP(0.0f, v_blend[3], 1.0f);
			r = r * (1.0f - a) + v_blend[0] * a;
			g = g * (1.0f - a) + v_blend[1] * a;
			b = b * (1.0f - a) + v_blend[2] * a;
		}

		r = powf(q_max(0.0f, r * contrast_value), gamma_value);
		g = powf(q_max(0.0f, g * contrast_value), gamma_value);
		b = powf(q_max(0.0f, b * contrast_value), gamma_value);

		paldata[i * 4 + 0] = (byte)(CLAMP(0.0f, r, 1.0f) * 255.0f + 0.5f);
		paldata[i * 4 + 1] = (byte)(CLAMP(0.0f, g, 1.0f) * 255.0f + 0.5f);
		paldata[i * 4 + 2] = (byte)(CLAMP(0.0f, b, 1.0f) * 255.0f + 0.5f);
		paldata[i * 4 + 3] = 255;
	}

	GL_SelectTexture(GL_TEXTURE2_ARB);
	glBindTexture(GL_TEXTURE_2D, r_softemu_palette_texture);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, paldata);
	GL_SelectTexture(GL_TEXTURE0_ARB);
	GL_ClearBindings ();

	r_softemu_palette_valid = true;
	r_softemu_palette_hash = palette_hash;
	r_softemu_palette_gamma = gamma_value;
	r_softemu_palette_contrast = contrast_value;
	memcpy(r_softemu_palette_blend, blendvalue, sizeof(r_softemu_palette_blend));
	return true;
}

qboolean GLSLGamma_SoftEmuCanRemapBlend (void)
{
	unsigned int palette_hash;

	if (!GLSLGamma_SoftEmuAvailable() || !r_softemu_lut_built || !r_softemu_lut_texture ||
		!r_softemu_palette_texture_allocated || !r_softemu_palette_valid)
		return false;

	palette_hash = GLSLGamma_SoftEmuPaletteHash();
	return r_softemu_lut_palette_hash == palette_hash && r_softemu_palette_hash == palette_hash;
}

/*
=============
GLSLGamma_CreateShaders
=============
*/
static void GLSLGamma_CreateShaders (void)
{
	const GLchar *vertSource = \
		"#version 110\n"
		"\n"
		"void main(void) {\n"
		"	gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0);\n"
		"	gl_TexCoord[0] = gl_MultiTexCoord0;\n"
		"}\n";

	const GLchar *fragSource = \
		"#version 110\n"
		"\n"
		"uniform sampler2D GammaTexture;\n"
		"uniform sampler2D SoftEmuLUT;\n"
		"uniform sampler2D SoftEmuPalette;\n"
		"uniform float GammaValue;\n"
		"uniform float ContrastValue;\n"
		"uniform int SoftEmuMode;\n"
		"\n"
		"float softemu_bayer8(void) {\n"
		"	  vec2 p = mod(floor(gl_FragCoord.xy), 8.0);\n"
		"	  float x = p.x;\n"
		"	  float y = p.y;\n"
		"	  float v = 0.0;\n"
		"	  if (y < 1.0) {\n"
		"	      if (x < 1.0) v = 0.0; else if (x < 2.0) v = 48.0; else if (x < 3.0) v = 12.0; else if (x < 4.0) v = 60.0; else if (x < 5.0) v = 3.0; else if (x < 6.0) v = 51.0; else if (x < 7.0) v = 15.0; else v = 63.0;\n"
		"	  } else if (y < 2.0) {\n"
		"	      if (x < 1.0) v = 32.0; else if (x < 2.0) v = 16.0; else if (x < 3.0) v = 44.0; else if (x < 4.0) v = 28.0; else if (x < 5.0) v = 35.0; else if (x < 6.0) v = 19.0; else if (x < 7.0) v = 47.0; else v = 31.0;\n"
		"	  } else if (y < 3.0) {\n"
		"	      if (x < 1.0) v = 8.0; else if (x < 2.0) v = 56.0; else if (x < 3.0) v = 4.0; else if (x < 4.0) v = 52.0; else if (x < 5.0) v = 11.0; else if (x < 6.0) v = 59.0; else if (x < 7.0) v = 7.0; else v = 55.0;\n"
		"	  } else if (y < 4.0) {\n"
		"	      if (x < 1.0) v = 40.0; else if (x < 2.0) v = 24.0; else if (x < 3.0) v = 36.0; else if (x < 4.0) v = 20.0; else if (x < 5.0) v = 43.0; else if (x < 6.0) v = 27.0; else if (x < 7.0) v = 39.0; else v = 23.0;\n"
		"	  } else if (y < 5.0) {\n"
		"	      if (x < 1.0) v = 2.0; else if (x < 2.0) v = 50.0; else if (x < 3.0) v = 14.0; else if (x < 4.0) v = 62.0; else if (x < 5.0) v = 1.0; else if (x < 6.0) v = 49.0; else if (x < 7.0) v = 13.0; else v = 61.0;\n"
		"	  } else if (y < 6.0) {\n"
		"	      if (x < 1.0) v = 34.0; else if (x < 2.0) v = 18.0; else if (x < 3.0) v = 46.0; else if (x < 4.0) v = 30.0; else if (x < 5.0) v = 33.0; else if (x < 6.0) v = 17.0; else if (x < 7.0) v = 45.0; else v = 29.0;\n"
		"	  } else if (y < 7.0) {\n"
		"	      if (x < 1.0) v = 10.0; else if (x < 2.0) v = 58.0; else if (x < 3.0) v = 6.0; else if (x < 4.0) v = 54.0; else if (x < 5.0) v = 9.0; else if (x < 6.0) v = 57.0; else if (x < 7.0) v = 5.0; else v = 53.0;\n"
		"	  } else {\n"
		"	      if (x < 1.0) v = 42.0; else if (x < 2.0) v = 26.0; else if (x < 3.0) v = 38.0; else if (x < 4.0) v = 22.0; else if (x < 5.0) v = 41.0; else if (x < 6.0) v = 25.0; else if (x < 7.0) v = 37.0; else v = 21.0;\n"
		"	  }\n"
		"	  return ((v + 0.5) / 64.0) - 0.5;\n"
		"}\n"
		"\n"
		"void main(void) {\n"
		"	  vec4 frag = texture2D(GammaTexture, gl_TexCoord[0].xy);\n"
		"	  if (SoftEmuMode != 0) {\n"
		"	      vec3 c = frag.rgb;\n"
		"	      if (SoftEmuMode != 3)\n"
		"	          c += vec3(softemu_bayer8() * (1.0 / 63.0));\n"
		"	      c = clamp(c, 0.0, 1.0);\n"
		"	      vec3 q = floor(c * 63.0 + 0.5);\n"
		"	      float lutindex = q.r + q.g * 64.0 + q.b * 4096.0;\n"
		"	      vec2 lutst = (vec2(mod(lutindex, 512.0), floor(lutindex / 512.0)) + 0.5) / vec2(512.0, 512.0);\n"
		"	      float palindex = texture2D(SoftEmuLUT, lutst).r;\n"
		"	      vec2 palst = vec2((palindex * 255.0 + 0.5) / 256.0, 0.5);\n"
		"	      gl_FragColor = vec4(texture2D(SoftEmuPalette, palst).rgb, 1.0);\n"
		"	      return;\n"
		"	  }\n"
		"	  frag.rgb = frag.rgb * ContrastValue;\n"
		"	  gl_FragColor = vec4(pow(frag.rgb, vec3(GammaValue)), 1.0);\n"
		"}\n";

	if (!gl_glsl_gamma_able)
		return;

	r_gamma_program = GL_CreateProgram (vertSource, fragSource, 0, NULL);

// get uniform locations
	gammaLoc = GL_GetUniformLocation (&r_gamma_program, "GammaValue");
	contrastLoc = GL_GetUniformLocation (&r_gamma_program, "ContrastValue");
	textureLoc = GL_GetUniformLocation (&r_gamma_program, "GammaTexture");
	softEmuModeLoc = GL_GetUniformLocation (&r_gamma_program, "SoftEmuMode");
	softEmuLUTLoc = GL_GetUniformLocation (&r_gamma_program, "SoftEmuLUT");
	softEmuPaletteLoc = GL_GetUniformLocation (&r_gamma_program, "SoftEmuPalette");
}

/*
=============
GLSLGamma_NeedsPostPass -- mirrors GLSLGamma_GammaCorrect's early-outs
=============
*/
static qboolean GLSLGamma_NeedsPostPass (void)
{
	if (!gl_glsl_gamma_able)
		return false;
	if (GLSLGamma_SoftEmuMode () && gl_mtexable && gl_max_texture_image_units >= 3)
		return true;
	return vid_gamma.value != 1 || vid_contrast.value != 1;
}

/* Publish dimensions only after storage succeeds, including the copy fallback. */
static qboolean GLSLGamma_CreateTexture (int width, int height)
{
	GLenum error;

	if (r_gamma_texture_failed)
		return false;
	GL_DisableMultitexture ();
	if (gl_mtexable)
		GL_SelectTexture (GL_TEXTURE0_ARB);
	if (r_gamma_texture && r_gamma_texture_width == width && r_gamma_texture_height == height)
	{
		glBindTexture (GL_TEXTURE_2D, r_gamma_texture);
		return true;
	}
	/* The copy fallback can resize color storage while its FBO is inactive.
	 * Its depth/stencil storage must be recreated before the FBO is reused. */
	GLSLGamma_DeleteFBO ();
	while (glGetError () != GL_NO_ERROR) {}
	if (!r_gamma_texture)
		glGenTextures (1, &r_gamma_texture);
	glBindTexture (GL_TEXTURE_2D, r_gamma_texture);
	glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	error = glGetError ();
	GL_ClearBindings ();
	if (error != GL_NO_ERROR)
	{
		while (glGetError () != GL_NO_ERROR) {}
		glDeleteTextures (1, &r_gamma_texture);
		r_gamma_texture = 0;
		r_gamma_texture_width = r_gamma_texture_height = 0;
		r_gamma_texture_failed = true;
		if (!r_gamma_texture_warned)
		{
			r_gamma_texture_warned = true;
			GLSLGamma_Warning ("Scene color texture unavailable (error 0x%x); rendering without postprocessing\n", error);
		}
		return false;
	}
	r_gamma_texture_warned = false;
	r_gamma_texture_width = width;
	r_gamma_texture_height = height;
	return true;
}

/*
=============
GLSLGamma_CreateFBO -- scene framebuffer whose color attachment is r_gamma_texture

Rendering the frame into an FBO lets GLSLGamma_GammaCorrect skip the
glCopyTexSubImage2D from the default framebuffer, which stalls Apple's GL.
=============
*/
static qboolean GLSLGamma_CreateFBO (int width, int height)
{
	GLenum status, error;

	if (r_gamma_fbo_failed)
		return false;

	if (r_gamma_fbo && (r_gamma_texture_width != width || r_gamma_texture_height != height))
		GLSLGamma_DeleteFBO ();

	if (r_gamma_fbo)
		return true;

	if (!GLSLGamma_CreateTexture (width, height))
	{
		r_gamma_fbo_failed = true;
		return false;
	}

	while (glGetError () != GL_NO_ERROR) {}
	GL_GenRenderbuffersFunc (1, &r_gamma_depth_renderbuffer);
	GL_BindRenderbufferFunc (GL_RENDERBUFFER, r_gamma_depth_renderbuffer);
	GL_RenderbufferStorageFunc (GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);

	GL_GenFramebuffersFunc (1, &r_gamma_fbo);
	GL_BindFramebufferFunc (GL_FRAMEBUFFER, r_gamma_fbo);
	GL_FramebufferTexture2DFunc (GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r_gamma_texture, 0);
	GL_FramebufferRenderbufferFunc (GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, r_gamma_depth_renderbuffer);
	GL_FramebufferRenderbufferFunc (GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, r_gamma_depth_renderbuffer);

	status = GL_CheckFramebufferStatusFunc (GL_FRAMEBUFFER);
	error = glGetError ();
	GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
	GL_BindRenderbufferFunc (GL_RENDERBUFFER, 0);
	if (status != GL_FRAMEBUFFER_COMPLETE || error != GL_NO_ERROR)
	{
		while (glGetError () != GL_NO_ERROR) {}
		GLSLGamma_DeleteFBO ();
		r_gamma_fbo_failed = true;
		if (!r_gamma_fbo_warned)
		{
			r_gamma_fbo_warned = true;
			GLSLGamma_Warning ("Scene framebuffer unavailable (status 0x%x, error 0x%x), using framebuffer copy\n", status, error);
		}
		return false;
	}

	r_gamma_fbo_warned = false;
	return true;
}

/*
=============
GLSLGamma_BeginFrame -- called right after GL_BeginRendering

Binds the scene FBO for the whole frame (3D + 2D) when MSAA or a gamma
post-pass needs it. MSAA resolves into the gamma texture before presentation.
=============
*/
void GLSLGamma_BeginFrame (void)
{
	int request = (int)vid_fsaa.value;
	qboolean rebuild;
	scene_msaa_t replacement = {0};

	if (r_gamma_fbo_active)	// frame aborted mid-render (Host_Error); restore default target
	{
		GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
		r_gamma_fbo_active = false;
		gl_stencilbits = r_scene_window_stencilbits;
	}

	if (glwidth <= 0 || glheight <= 0)
		return;
	rebuild = r_scene_msaa_changed || r_scene_request != request || r_scene_width != glwidth || r_scene_height != glheight;
	if (rebuild)
	{
		qboolean failed;
		double memory;
		r_scene_msaa_changed = false;
		r_scene_request = request;
		r_scene_width = glwidth;
		r_scene_height = glheight;
		r_gamma_fbo_failed = false;
		r_gamma_texture_failed = false;
		if (request > 1)
		{
			if (gl_msaa_able && GLSLGamma_CreateFBO (glwidth, glheight))
			{
				GLint max_samples = 0;
				int samples;
				glGetIntegerv (GL_MAX_SAMPLES, &max_samples);
				for (samples = q_min(request, max_samples); samples >= 2; samples = samples > 2 ? q_max(2, samples / 2) : 0)
					if (GLSLGamma_CreateMSAA (&replacement, samples, glwidth, glheight))
						break;
			}
		}
		failed = request > 1 && !replacement.samples;
		if (replacement.samples != r_scene_msaa.samples || failed != r_scene_msaa_failed)
		{
			if (failed)
				GLSLGamma_Warning ("MSAA %dx unavailable; rendering without MSAA\n", request);
			else if (replacement.samples && replacement.samples != request)
				Con_SafePrintf ("MSAA: requested %dx, using %dx\n", request, replacement.samples);
		}
		r_scene_msaa_failed = failed;
		GLSLGamma_DeleteMSAA (&r_scene_msaa);
		r_scene_msaa = replacement;
		VID_UpdateFSAA (r_scene_msaa.samples);
		/* RGBA8 plus DEPTH24_STENCIL8, excluding resolves and driver overhead. */
		memory = (double)glwidth * glheight * r_scene_msaa.samples * 8;
		if (memory >= 512.0 * 1024 * 1024 && !r_scene_msaa_memory_warned)
			GLSLGamma_Warning ("MSAA %dx at %dx%d uses about %.0f MiB for color/depth buffers; lower vid_fsaa if it stutters\n",
				r_scene_msaa.samples, glwidth, glheight, memory / (1024 * 1024));
		r_scene_msaa_memory_warned = memory >= 512.0 * 1024 * 1024;
	}

	if (!gl_fbo_able || !gl_texture_NPOT || (!r_scene_msaa.fbo && !GLSLGamma_NeedsPostPass ()))
		return;
	if (!GLSLGamma_CreateFBO (glwidth, glheight))
		return;

	GL_BindFramebufferFunc (GL_FRAMEBUFFER, r_scene_msaa.fbo ? r_scene_msaa.fbo : r_gamma_fbo);
	r_scene_window_stencilbits = gl_stencilbits;
	gl_stencilbits = 8;
	if (r_scene_msaa.fbo)
		glEnable (GL_MULTISAMPLE);
	glViewport (0, 0, glwidth, glheight);
	{
		byte *rgb = (byte *)(d_8to24table + ((int)r_clearcolor.value & 0xFF));
		r_gl_clearcolor[0] = rgb[0]/255.0f;
		r_gl_clearcolor[1] = rgb[1]/255.0f;
		r_gl_clearcolor[2] = rgb[2]/255.0f;
		r_gl_clearcolor[3] = 1.0f;
		glClearColor (r_gl_clearcolor[0], r_gl_clearcolor[1], r_gl_clearcolor[2], r_gl_clearcolor[3]);
	}
	r_csqc_scissor_active = false;
	glDisable (GL_SCISSOR_TEST);
	glColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDepthMask (GL_TRUE);
	glStencilMask (~0u);
	glClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	r_stencil_used_mask = 0;
	r_alias_stencil_dirty_mask = 0;
	r_gamma_fbo_active = true;
	r_scene_fbo_cleared = true;
}

/*
=============
GLSLGamma_SceneFBO

The active scene target (multisample, gamma, or default) that other passes
such as FXAA and menu previews must restore.
=============
*/
GLuint GLSLGamma_SceneFBO (void)
{
	return r_gamma_fbo_active ? (r_scene_msaa.fbo ? r_scene_msaa.fbo : r_gamma_fbo) : 0;
}

void R_SetSceneFBOCleared (qboolean cleared)
{
	r_scene_fbo_cleared = cleared;
}

/*
=============
GLSLGamma_GammaCorrect
=============
*/
void GLSLGamma_GammaCorrect (void)
{
	int tw=glwidth,th=glheight;
	float smax, tmax;
	float gamma_value; // woods #gammaclamp
	float contrast_value;
	int softemu_mode;
	static qboolean softemu_warned;
	qboolean fbo_active = r_gamma_fbo_active;
	qboolean shader;

	r_scene_fbo_cleared = false;

	softemu_mode = GLSLGamma_SoftEmuMode();
	if (!gl_glsl_gamma_able)
	{
		if (softemu_mode && !softemu_warned)
		{
			softemu_warned = true;
			GLSLGamma_Warning("r_softemu requires GLSL gamma support\n");
		}
		softemu_mode = 0;
	}

	if (softemu_mode && (!gl_mtexable || gl_max_texture_image_units < 3))
	{
		if (!softemu_warned)
		{
			softemu_warned = true;
			GLSLGamma_Warning("r_softemu requires at least 3 shader texture units\n");
		}
		softemu_mode = 0;
	}

	// when the scene FBO is active the frame lives in r_gamma_texture (or r_scene_msaa)
	// and must be presented to the default framebuffer regardless of the settings
	shader = gl_glsl_gamma_able && (softemu_mode || vid_gamma.value != 1 || vid_contrast.value != 1);

	// Direct MSAA resolve straight to the default framebuffer when no gamma/contrast/softemu shader is needed.
	if (fbo_active && !shader && r_scene_msaa.fbo &&
		r_scene_width == glwidth && r_scene_height == glheight)
	{
		glDisable (GL_SCISSOR_TEST);
		glColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
		GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, r_scene_msaa.fbo);
		GL_BindFramebufferFunc (GL_DRAW_FRAMEBUFFER, 0);
		GL_BlitFramebufferFunc (0, 0, glwidth, glheight, glx, gly, glx + glwidth, gly + glheight,
			GL_COLOR_BUFFER_BIT, GL_NEAREST);
		GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
		r_gamma_fbo_active = false;
		gl_stencilbits = r_scene_window_stencilbits;
		return;
	}

	GLSLGamma_ResolveMSAA (true);
	r_gamma_fbo_active = false;
	if (fbo_active)
		gl_stencilbits = r_scene_window_stencilbits;

	if (!fbo_active && !shader)
		return;

// create render-to-texture texture if needed
	if (!gl_texture_NPOT)
	{
		tw = TexMgr_Pad(tw);
		th = TexMgr_Pad(th);
	}
	if (!GLSLGamma_CreateTexture (tw, th))
	{
		if (fbo_active)
			GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
		return;
	}

// create shader if needed
	if (shader && !r_gamma_program)
	{
		GLSLGamma_CreateShaders ();
		if (!r_gamma_program)
		{
			Sys_Error("GLSLGamma_CreateShaders failed");
		}
	}

	gamma_value = q_min(GAMMA_MAX, q_max(GAMMA_MIN-.3, vid_gamma.value)); // woods #gammaclamp
	contrast_value = q_min(2.0f, q_max(1.0f, vid_contrast.value));

	if (softemu_mode)
	{
		if (!GLSLGamma_EnsureSoftEmuLUT() || !GLSLGamma_UpdateSoftEmuPalette(gamma_value, contrast_value))
			softemu_mode = 0;
	}

// get the frame into the texture
	if (gl_mtexable)
		GL_SelectTexture(GL_TEXTURE0_ARB);
	glBindTexture (GL_TEXTURE_2D, r_gamma_texture);
	if (fbo_active)	// scene was rendered into r_gamma_texture via the FBO
		GL_BindFramebufferFunc (GL_FRAMEBUFFER, 0);
	else
		glCopyTexSubImage2D (GL_TEXTURE_2D, 0, 0, 0, glx, gly, glwidth, glheight);

// draw the texture back to the framebuffer with a fragment shader
	if (softemu_mode)
	{
		GL_SelectTexture(GL_TEXTURE1_ARB);
		glBindTexture(GL_TEXTURE_2D, r_softemu_lut_texture);
		GL_SelectTexture(GL_TEXTURE2_ARB);
		glBindTexture(GL_TEXTURE_2D, r_softemu_palette_texture);
		GL_SelectTexture(GL_TEXTURE0_ARB);
		glBindTexture(GL_TEXTURE_2D, r_gamma_texture);
	}

	if (shader)
	{
		GL_UseProgramFunc (r_gamma_program);
		GL_Uniform1fFunc (gammaLoc, gamma_value);
		GL_Uniform1fFunc (contrastLoc, contrast_value);
		GL_Uniform1iFunc (textureLoc, 0);
		GL_Uniform1iFunc (softEmuModeLoc, softemu_mode);
		GL_Uniform1iFunc (softEmuLUTLoc, 1);
		GL_Uniform1iFunc (softEmuPaletteLoc, 2);
	}
	else if (GL_UseProgramFunc)
		GL_UseProgramFunc (0);

	glDisable (GL_ALPHA_TEST);
	glDisable (GL_DEPTH_TEST);
	glDisable (GL_BLEND);
	glDisable (GL_CULL_FACE);
	glDisable (GL_SCISSOR_TEST);
	glEnable (GL_TEXTURE_2D);
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glColor4f (1, 1, 1, 1);
	glMatrixMode (GL_PROJECTION);
	glPushMatrix ();
	glLoadIdentity ();
	glMatrixMode (GL_MODELVIEW);
	glPushMatrix ();
	glLoadIdentity ();

	glViewport (glx, gly, glwidth, glheight);

	smax = glwidth/(float)r_gamma_texture_width;
	tmax = glheight/(float)r_gamma_texture_height;

	glBegin (GL_QUADS);
	glTexCoord2f (0, 0);
	glVertex2f (-1, -1);
	glTexCoord2f (smax, 0);
	glVertex2f (1, -1);
	glTexCoord2f (smax, tmax);
	glVertex2f (1, 1);
	glTexCoord2f (0, tmax);
	glVertex2f (-1, 1);
	glEnd ();

	glPopMatrix ();
	glMatrixMode (GL_PROJECTION);
	glPopMatrix ();
	glMatrixMode (GL_MODELVIEW);
	if (GL_UseProgramFunc)
		GL_UseProgramFunc (0);
	if (gl_mtexable)
		GL_SelectTexture(GL_TEXTURE0_ARB);

// clear cached binding
	GL_ClearBindings ();
}

/*
=============
R_RenderSceneBlur -- woods - sourced from Qrack #motionblur

Applies motion blur effect by overlaying the previous frame
=============
*/
static GLenum sceneblur_internal_format = GL_RGB8; // or GL_RGBA8 if you add alpha
static GLuint sceneblur_texture = 0; // woods #motionblur
static int sceneblur_texture_width = 0, sceneblur_texture_height = 0; // woods #motionblur

void R_RenderSceneBlur(float alpha)
{
	if (alpha <= 0.0f) return;

	alpha = CLAMP(0.0f, alpha, 0.95f);

	int tgt_w, tgt_h;

	if (gl_texture_NPOT) {
		tgt_w = glwidth;
		tgt_h = glheight;
	}
	else {
		tgt_w = 1; while (tgt_w < glwidth)  tgt_w <<= 1;
		tgt_h = 1; while (tgt_h < glheight) tgt_h <<= 1;
	}

	if (!sceneblur_texture)
		glGenTextures(1, &sceneblur_texture);

	GL_DisableMultitexture();
	glBindTexture(GL_TEXTURE_2D, sceneblur_texture);
	GL_ClearBindings();

	if (sceneblur_texture_width != tgt_w ||
		sceneblur_texture_height != tgt_h)
	{
		// Optional shrink heuristic: if window shrank a lot, reallocate.
		sceneblur_texture_width = tgt_w;
		sceneblur_texture_height = tgt_h;
		glTexImage2D(GL_TEXTURE_2D, 0, sceneblur_internal_format,
			tgt_w, tgt_h, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}

	float s = (float)glwidth / sceneblur_texture_width;
	float t = (float)glheight / sceneblur_texture_height;

	// Save + modify minimal state
	GLboolean depthWas = glIsEnabled(GL_DEPTH_TEST);
	GLboolean cullWas = glIsEnabled(GL_CULL_FACE);
	GLboolean alphaTestWas = glIsEnabled(GL_ALPHA_TEST);

	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(1.f, 1.f, 1.f, alpha);

	glMatrixMode(GL_PROJECTION);
	glPushMatrix();
	glLoadIdentity();
	glOrtho(0, glwidth, 0, glheight, -1, 1);

	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glLoadIdentity();

	glBegin(GL_QUADS);
	glTexCoord2f(0.f, 0.f); glVertex2f(0.f, 0.f);
	glTexCoord2f(s, 0.f); glVertex2f((GLfloat)glwidth, 0.f);
	glTexCoord2f(s, t);   glVertex2f((GLfloat)glwidth, (GLfloat)glheight);
	glTexCoord2f(0.f, t);   glVertex2f(0.f, (GLfloat)glheight);
	glEnd();

	// Restore
	glPopMatrix(); // modelview
	glMatrixMode(GL_PROJECTION);
	glPopMatrix();
	glMatrixMode(GL_MODELVIEW);

	glDisable(GL_BLEND);
	if (alphaTestWas) glEnable(GL_ALPHA_TEST);
	if (cullWas)      glEnable(GL_CULL_FACE);
	if (depthWas)     glEnable(GL_DEPTH_TEST);
	glColor4f(1.f, 1.f, 1.f, 1.f);

	// Update history texture
	glBindTexture(GL_TEXTURE_2D, sceneblur_texture);
	GL_CopySceneToTexture (glx, gly, glwidth, glheight);
	GL_ClearBindings();
}


/*
=============
R_MotionBlur_DeleteTexture
=============
*/
void R_MotionBlur_DeleteTexture (void) // woods #motionblur
{
	if (sceneblur_texture)
	{
		glDeleteTextures (1, &sceneblur_texture);
		sceneblur_texture = 0;
		sceneblur_texture_width = 0;
		sceneblur_texture_height = 0;
		GL_ClearBindings ();
	}
}

/*
=================
R_CullBox -- johnfitz -- replaced with new function from lordhavoc

Returns true if the box is completely outside the frustum
=================
*/
qboolean R_CullBox (const vec3_t emins, const vec3_t emaxs)
{
	int i;
	mplane_t *p;
	byte signbits;
	float vec[3];

	for (i = 0;i < r_frustumplanes;i++)
	{
		p = frustum + i;
		signbits = p->signbits;
		vec[0] = ((signbits & 1) ? emins : emaxs)[0];
		vec[1] = ((signbits & 2) ? emins : emaxs)[1];
		vec[2] = ((signbits & 4) ? emins : emaxs)[2];
		if (p->normal[0]*vec[0] + p->normal[1]*vec[1] + p->normal[2]*vec[2] < p->dist)
			return true;
	}
	return false;
}

/*
===============
R_GetEntityBounds -- woods - factor out entity bounds from R_CullModelForEntity #alphasort
===============
*/
static void R_GetEntityBoundsForTransform (const entity_t *e, const vec3_t origin, const vec3_t angles, vec3_t mins, vec3_t maxs)
{
	vec_t scalefactor, *minbounds, *maxbounds;

	if (e->csqc_renderflags & CSQC_RENDER_AXIS)
	{
		int worldaxis, localaxis;

		VectorCopy(origin, mins);
		VectorCopy(origin, maxs);
		for (worldaxis = 0; worldaxis < 3; worldaxis++)
			for (localaxis = 0; localaxis < 3; localaxis++)
			{
				float a = e->csqc_axis[localaxis][worldaxis] * e->model->mins[localaxis];
				float b = e->csqc_axis[localaxis][worldaxis] * e->model->maxs[localaxis];
				mins[worldaxis] += q_min(a, b);
				maxs[worldaxis] += q_max(a, b);
			}
		return;
	}

	if (angles[0] || angles[2]) //pitch or roll
	{
		minbounds = e->model->rmins;
		maxbounds = e->model->rmaxs;
	}
	else if (angles[1]) //yaw
	{
		minbounds = e->model->ymins;
		maxbounds = e->model->ymaxs;
	}
	else //no rotation
	{
		minbounds = e->model->mins;
		maxbounds = e->model->maxs;
	}

	scalefactor = ENTSCALE_DECODE(e->netstate.scale);
	if (scalefactor != 1.0f)
	{
		VectorScale(minbounds, scalefactor, mins);
		VectorScale(maxbounds, scalefactor, maxs);
		VectorAdd(origin, mins, mins);
		VectorAdd(origin, maxs, maxs);
	}
	else
	{
		VectorAdd (origin, minbounds, mins);
		VectorAdd (origin, maxbounds, maxs);
	}
}

void R_GetEntityBounds (const entity_t *e, vec3_t mins, vec3_t maxs)
{
	R_GetEntityBoundsForTransform (e, e->origin, e->angles, mins, maxs);
}

/*
===============
R_CullModelForEntity -- johnfitz -- uses correct bounds based on rotation -- woods #alphasort
===============
*/
qboolean R_CullModelForEntity (entity_t *e)
{
	vec3_t mins, maxs;

	R_GetEntityBounds (e, mins, maxs);

	return R_CullBox (mins, maxs);
}

qboolean R_CullModelForEntityTransform (entity_t *e, const vec3_t origin, const vec3_t angles)
{
	vec3_t mins, maxs;

	R_GetEntityBoundsForTransform (e, origin, angles, mins, maxs);

	return R_CullBox (mins, maxs);
}

/*
===============
R_RotateForEntity -- johnfitz -- modified to take origin and angles instead of pointer to entity
===============
*/
void R_ApplyEntityRotation (const vec3_t angles, const entity_t *e)
{
	if (e->csqc_renderflags & CSQC_RENDER_AXIS)
	{
		const vec3_t *axis = e->csqc_axis;
		const GLfloat matrix[16] = {
			axis[0][0], axis[0][1], axis[0][2], 0,
			axis[1][0], axis[1][1], axis[1][2], 0,
			axis[2][0], axis[2][1], axis[2][2], 0,
			0, 0, 0, 1
		};

		glMultMatrixf(matrix);
		return;
	}
	glRotatef (angles[1],  0, 0, 1);
	glRotatef (-angles[0],  0, 1, 0);
	glRotatef (angles[2],  1, 0, 0);
}

void R_RotateForEntity (vec3_t origin, vec3_t angles, entity_t *e)
{
	glTranslatef (origin[0],  origin[1],  origin[2]);
	R_ApplyEntityRotation(angles, e);

	if (e->netstate.scale != ENTSCALE_DEFAULT)
	{
		float scalefactor = ENTSCALE_DECODE(e->netstate.scale);

		switch((e->netstate.drawflags>>5)&3)
		{
		case 0/*SCALE_ORIGIN_CENTER...ish*/:
			glTranslatef (0, 0, (e->model->mins[2] + e->model->maxs[2])/2 * (1-scalefactor));
			break;
		case 1/*SCALE_ORIGIN_BOTTOM...ish*/:
			glTranslatef (0, 0, e->model->mins[2] * (1-scalefactor));
			break;
		case 2/*SCALE_ORIGIN_TOP...ish*/:
			glTranslatef (0, 0, e->model->maxs[2] * (1-scalefactor));
			break;
		case 3: //origin no extra translate needed.
			break;
		}
		glScalef(scalefactor, scalefactor, scalefactor);
	}
}

/*
=============
GL_PolygonOffset -- johnfitz

negative offset moves polygon closer to camera
=============
*/
void GL_PolygonOffset (int offset)
{
	if (offset > 0)
	{
		glEnable (GL_POLYGON_OFFSET_FILL);
		glEnable (GL_POLYGON_OFFSET_LINE);
		glPolygonOffset(1, offset);
	}
	else if (offset < 0)
	{
		glEnable (GL_POLYGON_OFFSET_FILL);
		glEnable (GL_POLYGON_OFFSET_LINE);
		glPolygonOffset(-1, offset);
	}
	else
	{
		glDisable (GL_POLYGON_OFFSET_FILL);
		glDisable (GL_POLYGON_OFFSET_LINE);
	}
}

//==============================================================================
//
// SETUP FRAME
//
//==============================================================================

int SignbitsForPlane (mplane_t *out)
{
	int	bits, j;

	// for fast box on planeside test

	bits = 0;
	for (j=0 ; j<3 ; j++)
	{
		if (out->normal[j] < 0)
			bits |= 1<<j;
	}
	return bits;
}

/*
===============
TurnVector -- johnfitz

turn forward towards side on the plane defined by forward and side
if angle = 90, the result will be equal to side
assumes side and forward are perpendicular, and normalized
to turn away from side, use a negative angle
===============
*/
void TurnVector (vec3_t out, const vec3_t forward, const vec3_t side, float angle)
{
	float scale_forward, scale_side;

	scale_forward = cos( DEG2RAD( angle ) );
	scale_side = sin( DEG2RAD( angle ) );

	out[0] = scale_forward*forward[0] + scale_side*side[0];
	out[1] = scale_forward*forward[1] + scale_side*side[1];
	out[2] = scale_forward*forward[2] + scale_side*side[2];
}

void R_BuildViewProjection (const view_projection_t *projection, float fovx, float fovy, float skew, mat4_t matrix)
{
	float nearclip, farclip;

	farclip = projection->farclip_set ? projection->farclip : gl_farclip.value;
	if (projection->orthographic)
	{
		double depth;
		nearclip = projection->nearclip_set ? projection->nearclip : NEARCLIP;
		if (farclip == 0)
			farclip = 9999; // An orthographic depth range must be finite.
		depth = q_max(1.0, (double)farclip - nearclip);
		memset(matrix, 0, sizeof(mat4_t));
		matrix[0] = 2.0f / fovx;
		matrix[5] = 2.0f / fovy;
		matrix[10] = -2.0 / depth;
		matrix[14] = -1.0 - 2.0 * nearclip / depth;
		matrix[15] = 1;
		return;
	}

	// Reduce the default near clip at high FOVs to avoid seeing through walls.
	if (projection->nearclip_set)
		nearclip = q_max(0.001f, projection->nearclip);
	else
	{
		float w = 1.0f / tanf(fovx * (float)M_PI / 360.0f);
		float h = 1.0f / tanf(fovy * (float)M_PI / 360.0f);
		nearclip = CLAMP(0.5f, 12.0f * q_min(w, h), (float)NEARCLIP);
	}
	// A far distance of zero requests an infinite perspective projection.
	if (farclip == nearclip)
		farclip = 0;
	Matrix4_ProjectionMatrix(fovx, fovy, nearclip, farclip, false, skew, 0, matrix);
	matrix[8] += projection->offset[0];
	matrix[9] += projection->offset[1];
}

/*
===============
R_SetFrustum -- johnfitz -- rewritten
===============
*/
void R_SetFrustum (float fovx, float fovy)
{
	int		i;
	const view_projection_t *projection = &r_refdef.csqc.projection;
	float distances[4] = {0};

	r_frustumplanes = 4;
	if (projection->orthographic)
	{
		VectorCopy(vright, frustum[0].normal);
		VectorScale(vright, -1, frustum[1].normal);
		VectorCopy(vup, frustum[2].normal);
		VectorScale(vup, -1, frustum[3].normal);
		distances[0] = distances[1] = -fovx * 0.5f;
		distances[2] = distances[3] = -fovy * 0.5f;
	}
	else if (projection->offset[0] || projection->offset[1])
	{
		float w = tanf(fovx * (float)M_PI / 360.0f);
		float h = tanf(fovy * (float)M_PI / 360.0f);
		VectorMA(vright, (1 - projection->offset[0]) * w, vpn, frustum[0].normal);
		VectorScale(vright, -1, frustum[1].normal);
		VectorMA(frustum[1].normal, (1 + projection->offset[0]) * w, vpn, frustum[1].normal);
		VectorMA(vup, (1 - projection->offset[1]) * h, vpn, frustum[2].normal);
		VectorScale(vup, -1, frustum[3].normal);
		VectorMA(frustum[3].normal, (1 + projection->offset[1]) * h, vpn, frustum[3].normal);
		if (r_stereo.value)
		{
			VectorMA(frustum[0].normal, 0.125f, vpn, frustum[0].normal);
			VectorMA(frustum[1].normal, 0.125f, vpn, frustum[1].normal);
			distances[0] = distances[1] = -4; // half the largest stereo eye separation
		}
		for (i = 0; i < 4; i++)
		{
			float length = VectorNormalize(frustum[i].normal);
			distances[i] /= length;
		}
	}
	else
	{
		if (r_stereo.value)
			fovx += 10; //silly hack so that polygons don't drop out becuase of stereo skew

		TurnVector(frustum[0].normal, vpn, vright, fovx/2 - 90); //left plane
		TurnVector(frustum[1].normal, vpn, vright, 90 - fovx/2); //right plane
		TurnVector(frustum[2].normal, vpn, vup, 90 - fovy/2); //bottom plane
		TurnVector(frustum[3].normal, vpn, vup, fovy/2 - 90); //top plane
	}

	for (i=0 ; i<4 ; i++)
	{
		frustum[i].type = PLANE_ANYZ;
		frustum[i].dist = DotProduct (r_origin, frustum[i].normal) + distances[i];
		frustum[i].signbits = SignbitsForPlane (&frustum[i]);
	}
}

/*
=============
GL_SetFrustum -- johnfitz -- written to replace MYgluPerspective
=============
*/
float frustum_skew = 0.0; //used by r_stereo
/*void GL_SetFrustum(float fovx, float fovy)
{
	float xmax, ymax;
	xmax = NEARCLIP * tan( fovx * M_PI / 360.0 );
	ymax = NEARCLIP * tan( fovy * M_PI / 360.0 );
	glFrustum(-xmax + frustum_skew, xmax + frustum_skew, -ymax, ymax, NEARCLIP, gl_farclip.value);
}*/

/*
=============
R_SetupGL
=============
*/
void R_SetupGL (void)
{
	if (!r_teleport_view)
	{
		int scale;
		int viewx, viewy, vieww, viewh;

		//johnfitz -- rewrote this section
		if (!r_refdef.drawworld)
			scale = 1;	//don't rescale. we can't handle rescaling transparent parts.
		else
			scale =  CLAMP(1, (int)r_scale.value, 4); // ericw -- see R_WarpScaleView
		viewx = glx + r_refdef.vrect.x;
		viewy = gly + glheight - r_refdef.vrect.y - r_refdef.vrect.height;
		vieww = r_refdef.vrect.width / scale;
		viewh = r_refdef.vrect.height / scale;
		glViewport (viewx, viewy, vieww, viewh);
		r_viewport[0] = viewx;
		r_viewport[1] = viewy;
		r_viewport[2] = vieww;
		r_viewport[3] = viewh;
		//johnfitz

		#if 1	//Spike: these should be equivelent. gpus tend not to use doubles in favour of speed, so no loss there.
		{
			R_BuildViewProjection(&r_refdef.csqc.projection, r_fovx, r_fovy, frustum_skew, r_projection_matrix);
			glMatrixMode(GL_PROJECTION);
			glLoadMatrixf(r_projection_matrix);

			Matrix4_ViewMatrix(r_refdef.viewangles, r_refdef.vieworg, r_world_matrix);
			glMatrixMode(GL_MODELVIEW);
			glLoadMatrixf(r_world_matrix);
		}
		#else
		glMatrixMode(GL_PROJECTION);
		glLoadIdentity ();
		GL_SetFrustum (r_fovx, r_fovy); //johnfitz -- use r_fov* vars

//		glCullFace(GL_BACK); //johnfitz -- glquake used CCW with backwards culling -- let's do it right

		glMatrixMode(GL_MODELVIEW);
		glLoadIdentity ();

		glRotatef (-90,  1, 0, 0);	    // put Z going up
		glRotatef (90,  0, 0, 1);	    // put Z going up
		glRotatef (-r_refdef.viewangles[2],  1, 0, 0);
		glRotatef (-r_refdef.viewangles[0],  0, 1, 0);
		glRotatef (-r_refdef.viewangles[1],  0, 0, 1);
		glTranslatef (-r_refdef.vieworg[0],  -r_refdef.vieworg[1],  -r_refdef.vieworg[2]);
		#endif
	}
	r_view_matrices_valid = true;

	//
	// set drawing parms
	//
	if (gl_cull.value)
		glEnable(GL_CULL_FACE);
	else
		glDisable(GL_CULL_FACE);

	glDisable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_DEPTH_TEST);
	R_TeleportSetupGL ();
}

/*
=============
R_Clear -- johnfitz -- rewritten and gutted
=============
*/
GLuint r_stencil_used_mask = ~0u;
GLuint r_alias_stencil_dirty_mask = 0;
qboolean r_stencil_defer_clear = false;
GLfloat r_gl_clearcolor[4] = {0.15f, 0.15f, 0.15f, 0.0f};
GLboolean r_stereo_colormask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
qboolean r_stereo_first_eye = false;
qboolean r_csqc_scissor_active = false;
GLint r_csqc_scissor_box[4] = {0, 0, 0, 0};

void R_Clear (void)
{
	unsigned int clearbits;
	qboolean clearviewport = r_refdef.csqc.clearcolor > 0 && !skyroom_drawn && !r_teleport_view;

	if (r_scene_fbo_cleared && !r_teleport_view && !skyroom_drawn)
	{
		r_scene_fbo_cleared = false;
		if (!clearviewport)
			return;
	}

	clearbits = GL_DEPTH_BUFFER_BIT;
	// from mh -- if we get a stencil buffer, we should clear it, even though we don't use it
	if (gl_stencilbits)
	{
		// woods #powershell -- glClear honors the stencil write-mask, and other passes (the
		// powerup shell, model outline, xray) leave it partial (often 0x00). On macOS GL-on-Metal
		// that makes the per-frame stencil clear a no-op, so a freshly-reallocated (garbage)
		// stencil buffer after a fullscreen<->windowed switch never gets wiped -- the buffer
		// saturates to 0xFF and stencil-masked effects break (the viewmodel shell floods the gun).
		// Always restore a full write-mask so glClear actually clears every bit.
		glStencilMask(~0u);
		clearbits |= GL_STENCIL_BUFFER_BIT;
	}
	if (!r_refdef.csqc.clearcolor && gl_clear.value && !skyroom_drawn && r_refdef.drawworld)
		clearbits |= GL_COLOR_BUFFER_BIT;
	glClear (clearbits);
	if (clearbits & GL_STENCIL_BUFFER_BIT)
	{
		r_stencil_used_mask = 0;
		r_alias_stencil_dirty_mask = 0;
	}

	if (clearviewport)
	{
		int scale = r_refdef.drawworld ? CLAMP(1, (int)r_scale.value, 4) : 1;
		GLint rect[4] = {
			glx + r_refdef.vrect.x,
			gly + glheight - r_refdef.vrect.y - r_refdef.vrect.height,
			r_refdef.vrect.width / scale,
			r_refdef.vrect.height / scale
		};
		glPushAttrib(GL_SCISSOR_BIT);
		if (glIsEnabled(GL_SCISSOR_TEST))
		{
			GLint clip[4], right, top;
			glGetIntegerv(GL_SCISSOR_BOX, clip);
			right = q_min(rect[0] + rect[2], clip[0] + clip[2]);
			top = q_min(rect[1] + rect[3], clip[1] + clip[3]);
			rect[0] = q_max(rect[0], clip[0]);
			rect[1] = q_max(rect[1], clip[1]);
			rect[2] = q_max(0, right - rect[0]);
			rect[3] = q_max(0, top - rect[1]);
		}
		glEnable(GL_SCISSOR_TEST);
		glScissor(rect[0], rect[1], rect[2], rect[3]);
		glClear(GL_COLOR_BUFFER_BIT);
		glPopAttrib();
	}
}

/*
===============
R_SetupScene -- johnfitz -- this is the stuff that needs to be done once per eye in stereo mode
===============
*/
void R_SetupScene (void)
{
	R_SetupGL ();
}

/*
===============
R_EntityPointInLeaf

Mod_PointInLeaf in the entity's model for a point in its frame, as R_SetupView
asks every frame for every brush entity. The last answer holds while the point
stays nearer than every plane that decided it, less slack for float rounding
on big coordinates and not-quite-unit normals.
===============
*/
#define R_POINTINLEAF_SLACK	0.125f

static mleaf_t *R_EntityPointInLeaf (entity_t *ent, vec3_t p)
{
	float	margin;
	vec3_t	delta;

	if (ent->contentsmodel == ent->model && ent->contentsgeneration == mod_generation)
	{
		VectorSubtract (p, ent->contentspos, delta);
		if (DotProduct (delta, delta) < ent->contentsradius * ent->contentsradius)
			return ent->contentsleaf;
	}

	ent->contentsleaf = Mod_PointInLeafMargin (p, ent->model, &margin);
	ent->contentsmodel = ent->model;
	ent->contentsgeneration = mod_generation;
	VectorCopy (p, ent->contentspos);
	ent->contentsradius = q_max (0.0f, margin * 0.999f - R_POINTINLEAF_SLACK);
	return ent->contentsleaf;
}

/*
===============
R_SetupView -- johnfitz -- this is the stuff that needs to be done once per frame, even in stereo mode
===============
*/
void R_SetupView (void)
{
	static qboolean dynamic_was_enabled;
	int viewcontents;	//spike -- rewrote this a little
	const qmodel_t *viewmodel = NULL;	// woods #autocshift -- the bsp and leaf viewcontents came from
	const mleaf_t *viewleaf = NULL;
	int i;

	r_framecount++;

	// Need to do those early because we now update dynamic light maps during R_MarkSurfaces
	R_AnimateLight ();
	R_UpdateMapDlights ();
	if (dynamic_was_enabled && !r_dynamic.value)
		R_ClearCachedDynamicLights ();
	dynamic_was_enabled = r_dynamic.value != 0;

	Skywind_SetupFrame();

// build the transformation matrix for the given view angles
	VectorCopy (r_refdef.vieworg, r_origin);
	AngleVectors (r_refdef.viewangles, vpn, vright, vup);

	if (r_refdef.drawworld)
	{
// current viewleaf
		r_oldviewleaf = r_viewleaf;
		r_viewleaf = Mod_PointInLeaf (r_origin, cl.worldmodel);
		viewcontents = r_viewleaf->contents;
		viewmodel = cl.worldmodel;
		viewleaf = r_viewleaf;

		//spike -- FTE_ENT_SKIN_CONTENTS -- added this loop for moving water volumes, to avoid v_cshift etc hacks.
		if (viewcontents == CONTENTS_EMPTY)
		{
			const int count = cl.active_entities_valid ? cl.num_active_entities : (cl.num_entities - 1);
			int active_idx;

			for (active_idx = 0; active_idx < count && viewcontents == CONTENTS_EMPTY; active_idx++)
			{
				entity_t *ent;
				mleaf_t *subleaf;
				vec3_t relpos;

				i = cl.active_entities_valid ? cl.active_entities[active_idx] : (active_idx + 1);
				if (active_idx + 8 < count)
				{
					int ahead = cl.active_entities_valid ? cl.active_entities[active_idx + 8] : (active_idx + 9);
					Q_PREFETCH (&cl.entities[ahead].model);
				}
				ent = &cl.entities[i];
				if (ent->model && ent->model->type == mod_brush)
				{
					VectorSubtract(r_origin, ent->origin, relpos);
					if (ent->angles[0] || ent->angles[1] || ent->angles[2])
					{	//rotate the point, just in case.
						vec3_t axis[3], t;
						AngleVectors(ent->angles, axis[0], axis[1], axis[2]);
						VectorCopy(relpos, t);
						relpos[0] = DotProduct(t, axis[0]);
						relpos[1] = -DotProduct(t, axis[1]);
						relpos[2] = DotProduct(t, axis[2]);
					}
					subleaf = R_EntityPointInLeaf (ent, relpos);
					if ((char)ent->skinnum < 0)
						viewcontents = ((subleaf->contents == CONTENTS_SOLID)?(char)ent->skinnum:CONTENTS_EMPTY);
					else
						viewcontents = subleaf->contents;
					viewmodel = ent->model;
					viewleaf = subleaf;
				}
			}
		}
	}
	else
		viewcontents = CONTENTS_EMPTY;

	V_SetupLiquidColor (viewcontents, viewmodel, viewleaf); // woods #autocshift
	Fog_SetupFrame (viewcontents); //johnfitz
	V_SetContentsColor (viewcontents);
	V_CalcBlend ();

	//johnfitz -- calculate r_fovx and r_fovy here
	r_fovx = r_refdef.fov_x;
	r_fovy = r_refdef.fov_y;
	water_warp = false;
	if ((int)r_waterwarp.value > 0)
	{
		if (viewcontents == CONTENTS_WATER || viewcontents == CONTENTS_SLIME || viewcontents == CONTENTS_LAVA ||
			(r_refdef.drawworld && cl.forceunderwater))
		{
			if ((int)r_waterwarp.value == 1 && R_WarpScaleView_EnsureShader ())
			{
				water_warp = true;
			}
			else
			{
				float warp_time = R_WaterWarpTime ();

				//variance is a percentage of width, where width = 2 * tan(fov / 2) otherwise the effect is too dramatic at high FOV and too subtle at low FOV.  what a mess!
				if (r_refdef.csqc.projection.orthographic)
				{
					r_fovx *= 0.97 + sin(warp_time * 1.5) * 0.03;
					r_fovy *= 1.03 - sin(warp_time * 1.5) * 0.03;
				}
				else
				{
					r_fovx = atan(tan(DEG2RAD(r_refdef.fov_x) / 2) * (0.97 + sin(warp_time * 1.5) * 0.03)) * 2 / M_PI_DIV_180;
					r_fovy = atan(tan(DEG2RAD(r_refdef.fov_y) / 2) * (1.03 - sin(warp_time * 1.5) * 0.03)) * 2 / M_PI_DIV_180;
				}
			}
		}
	}
	//johnfitz

	R_SetFrustum (r_fovx, r_fovy); //johnfitz -- use r_fov* vars

	if (r_refdef.drawworld)
	{
		currententity = &r_worldentity;
		R_MarkSurfaces (); //johnfitz -- create texture chains from PVS
		currententity = NULL;
	}

	R_Clear ();

	//johnfitz -- cheat-protect some draw modes
	r_drawflat_cheatsafe = r_fullbright_cheatsafe = r_lightmap_cheatsafe = false;
	r_drawworld_cheatsafe = r_refdef.drawworld;
	if (cl.maxclients == 1 && r_refdef.drawworld)
	{
		if (!r_drawworld.value) r_drawworld_cheatsafe = false;

		if (r_drawflat.value) r_drawflat_cheatsafe = true;
		else if (r_fullbright.value || !cl.worldmodel->lightdata) r_fullbright_cheatsafe = true;
		else if (r_lightmap.value) r_lightmap_cheatsafe = true;
	}
	//johnfitz
}

//==============================================================================
//
// RENDER VIEW
//
//==============================================================================

// The CSQC camera's own body: the VF_VIEWENTITY target, or the local player
// added by addentities in first person.
static qboolean R_HideViewEntity (const entity_t *ent)
{
	const csqc_render_view_t *view = &r_refdef.csqc;
	if (view->viewentity_override)
	{
		int number = view->viewentity;
		return !r_teleport_reflection && number > 0 &&
			(ent->csqc_scene_key == number ||
			 (cl.entities && number < cl.num_entities && ent == &cl.entities[number]));
	}
	return view->hide_default_viewentity && cl.entities && cl.viewentity > 0 &&
		cl.viewentity < cl.num_entities && ent == &cl.entities[cl.viewentity];
}

qboolean R_HideExteriorEntity (const entity_t *ent)
{
	if (r_refdef.csqc.viewentity_override)
		return R_HideViewEntity(ent);	// FTE moves the exterior flag to the new view entity
	return R_HideViewEntity(ent) || ((ent->eflags & EFLAGS_EXTERIORMODEL) && !r_teleport_reflection);
}

qboolean R_HideFirstPersonEntity(const entity_t *ent)
{
	return (ent->csqc_renderflags & CSQC_RENDER_FIRSTPERSON) &&
		(chase_active.value || r_teleport_view || skyroom_drawing || r_powcam_drawing); // woods #powcam
}

static void R_CheckFlagSwap(entity_t *ent);

/*
=============
R_ShouldDrawEntity -- woods #alphasort
=============
*/
static qboolean R_ShouldDrawEntityEx(entity_t *ent, qboolean alphapass, qboolean *out_translucent)
{
	qboolean is_translucent;

	//spike -- this would be more efficient elsewhere, but its more correct here.
	if (R_HideExteriorEntity(ent) || R_HideFirstPersonEntity(ent))
		return false;
	if (r_teleport_view && (ent == &cl.viewent || (ent->eflags & EFLAGS_VIEWMODEL)))
		return false;
	if (!ent->model || ent->model->needload)
		return false;

	R_CheckFlagSwap(ent);
	if (!ent->model || ent->model->needload)
		return false;

	if (r_drawflame.value <= 0) // woods
	{
		qmodel_t *m = ent->model;
		int want_gen = mod_generation + 1;
		if (m->renderflags_modgen != want_gen)
		{
			m->renderflags_modgen = want_gen;
			m->renderflags = 0;
		}
		if (!(m->renderflags & MOD_RFLAG_FLAME_TESTED))
		{
			qboolean is_flame = !strcmp(m->name, "progs/flame.mdl") || !strcmp(m->name, "progs/flame2.mdl");
			m->renderflags |= MOD_RFLAG_FLAME_TESTED | (is_flame ? MOD_RFLAG_FLAME : 0u);
		}
		if (m->renderflags & MOD_RFLAG_FLAME)
			return false;
	}

	// Determine if entity should be treated as translucent for sorting purposes -- woods #alphasort
	// Original behavior: only alpha < 1 triggers alpha pass
	is_translucent = (ENTALPHA_DECODE(ent->alpha) < 1) || R_SimpleItemTexture(ent); // woods #simpleitems

	// Extended checks only when r_alphasort is enabled
	if (r_alphasort.value && !is_translucent)
	{
		// Check for additive blend mode
		if (ent->effects & EF_ADDITIVE)
			is_translucent = true;

		// Check for alpha-textured sprites (TEXPREF_ALPHA flag on sprite texture)
		if (!is_translucent && ent->model->type == mod_sprite)
		{
			mspriteframe_t *pframe = R_GetSpriteFrame(ent);
			if (pframe && pframe->gltexture && (pframe->gltexture->flags & TEXPREF_ALPHA))
				is_translucent = true;
		}
	}

	{
		qboolean needs_alpha_pass = is_translucent || R_AliasNeedsAlphaPixelPass(ent);

		if (out_translucent && needs_alpha_pass)
			*out_translucent = true;

		// alpha/nonalpha split
		if (alphapass)
		{
			// Process only translucent entities, and the see-through skin pixels of solid ones
			if (!needs_alpha_pass)
				return false;
		}
		else
		{
			// Process only opaque entities
			if (is_translucent)
				return false;
		}
	}

	return true;
}

static qboolean R_ShouldDrawEntity(entity_t *ent, qboolean alphapass)
{
	return R_ShouldDrawEntityEx(ent, alphapass, NULL);
}

/*
=============
R_CheckFlagSwap -- woods #alphasort
=============
*/
static void R_CheckFlagSwap(entity_t *ent)
{
	if (ent->model->type != mod_alias)
		return;

	if (swapflagprecache && map_ctf_flag_style == 2 && !strcmp(ent->model->name, "progs/flag.mdl")) // is there an alternate flag prechaced and worldspawn, if so lets swap it #alternateflags
	{
		if (ent->baseline.modelindex == ogflagprecache) // if the model is the flag, we're gonna swap it
		{
			ent->syncbase = 0;
			ent->effects |= EF_NOSHADOW;
			ent->lerpflags |= LERP_RESETANIM;
			ent->model = cl.model_precache[swapflagprecache]; // roque
		}
	}
	else if (swapflagprecache2 && map_ctf_flag_style == 3 && !strcmp(ent->model->name, "progs/flag.mdl")) // is there an alternate flag prechaced and worldspawn, if so lets swap it #alternateflags
	{
		if (ent->baseline.modelindex == ogflagprecache) // if the model is the flag, we're gonna swap it
		{
			ent->syncbase = 0;
			ent->effects |= EF_NOSHADOW;
			ent->lerpflags |= LERP_RESETANIM;
			ent->model = cl.model_precache[swapflagprecache2]; // alt1 (flag2.mdl)
		}
	}
	else if (swapflagprecache3 && map_ctf_flag_style == 4 && !strcmp(ent->model->name, "progs/flag.mdl")) // is there an alternate flag prechaced and worldspawn, if so lets swap it #alternateflags
	{
		if (ent->baseline.modelindex == ogflagprecache) // if the model is the flag, we're gonna swap it
		{
			ent->syncbase = 0;
			ent->effects |= EF_NOSHADOW;
			ent->lerpflags |= LERP_RESETANIM;
			ent->model = cl.model_precache[swapflagprecache3]; // alt2 (flag3.mdl)
		}
	}
}

/*
=============
R_DrawEntityModel -- woods #alphasort
Helper function to render an entity based on its model type.
Reduces code duplication between alpha and non-alpha rendering paths.
=============
*/
static void R_DrawEntityModel(entity_t *ent, qboolean alphapass)
{
	qboolean depthhack = (ent->csqc_renderflags & CSQC_RENDER_DEPTHHACK) != 0 &&
		!(ent->model->type == mod_alias && (ent->eflags & EFLAGS_VIEWMODEL));
	qboolean mirrored = (ent->csqc_renderflags & CSQC_RENDER_MIRRORED) != 0 &&
		ent->model->type != mod_sprite;
	gltexture_t *simpleitem = R_SimpleItemTexture(ent); // woods #simpleitems

	if (simpleitem)
	{
		R_FlushSpriteBatch ();
		R_FlushLiquidBrushes ();	// keep the translucent pass in order
		R_DrawSimpleItem (ent, simpleitem);
		return;
	}
	if (ent->model->type == mod_brush)
	{
		R_FlushSpriteBatch ();
		if (!(ent->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_AXIS)) && R_QueueLiquidBrush (ent))
			return;
	}
	R_FlushLiquidBrushes ();	// keep the translucent pass in order
	if (depthhack || ent->model->type != mod_sprite)
		R_FlushSpriteBatch ();
	if (depthhack)
	{
		glPushAttrib(GL_VIEWPORT_BIT);
		glDepthRange(0, 0.3);
	}
	if (mirrored)
	{
		GLint winding;

		glPushAttrib(GL_POLYGON_BIT);
		glGetIntegerv(GL_FRONT_FACE, &winding);
		glFrontFace(winding == GL_CW ? GL_CCW : GL_CW);
	}
	switch (ent->model->type)
	{
	case mod_alias:
		R_CheckFlagSwap(ent);
		if (alphapass && R_AliasNeedsAlphaPixelPass(ent))
			R_DrawAliasModelAlphaPixels(ent);
		else
			R_DrawAliasModel(ent);
		break;
	case mod_brush:
		R_DrawBrushModel(ent);
		break;
	case mod_sprite:
		R_DrawSpriteModel(ent);
		if (depthhack)
			R_FlushSpriteBatch ();
		break;
	case mod_ext_invalid:
		break;
	}
	if (mirrored)
		glPopAttrib();
	if (depthhack)
		glPopAttrib();
}

/*
=============
R_CalculateEntityDistance -- woods #alphasort
Calculate distance from viewpoint to entity for depth sorting.
Brush/alias models use nearest point on AABB for accurate large-model sorting.
Sprites use origin for simplicity.
=============
*/
static float R_CalculateEntityDistance(entity_t *ent)
{
	if (R_SimpleItemTexture(ent)) // woods #simpleitems
	{
		vec3_t center;

		R_SimpleItemCenter(ent, center);
		VectorSubtract(center, r_refdef.vieworg, center);
		return DotProduct(center, vpn);
	}
	if (ent->model->type == mod_brush || ent->model->type == mod_alias)
	{
		// Use nearest point on AABB to view origin, projected onto view direction
		// This gives accurate sorting for large models that cross the view plane
		vec3_t mins, maxs;
		float dist = 0.f;
		int j;

		R_GetEntityBounds(ent, mins, maxs);
		for (j = 0; j < 3; j++)
			dist += (CLAMP(mins[j], r_refdef.vieworg[j], maxs[j]) - r_refdef.vieworg[j]) * vpn[j];
		return dist;
	}
	else
	{
		// Simple origin-based distance for sprites and other types
		vec3_t delta;
		VectorSubtract(ent->origin, r_refdef.vieworg, delta);
		return DotProduct(delta, vpn);
	}
}

typedef struct
{
	entity_t *ent;
	float dist;
} sortable_entity_t;

// Which translucent entities the sorted alpha pass draws, relative to world
// water (after vkQuake): ones across the surface from the camera go before the
// water so it blends over them; the rest go after it. -- woods #alphasort
enum { ALPHA_WATERSIDE_ALL, ALPHA_WATERSIDE_ACROSS, ALPHA_WATERSIDE_SAME };
static int r_alpha_waterside = ALPHA_WATERSIDE_ALL;

static qboolean R_ContentsIsLiquid (int contents)
{
	return contents == CONTENTS_WATER || contents == CONTENTS_SLIME || contents == CONTENTS_LAVA;
}

/*
=============
R_EntityAcrossWater

True when the centre of the entity's bounds is on the other side of a liquid
surface from the camera. One point decides it, so a model straddling the
waterline switches side all at once as its centre crosses.
=============
*/
static qboolean R_EntityAcrossWater (entity_t *ent)
{
	vec3_t mins, maxs, center;

	if (!cl.worldmodel || !r_viewleaf)
		return false;
	if (R_SimpleItemTexture (ent)) // woods #simpleitems
		R_SimpleItemCenter (ent, center);
	else if (ent->model->type == mod_sprite)
		VectorCopy (ent->origin, center);
	else
	{
		R_GetEntityBounds (ent, mins, maxs);
		VectorAdd (mins, maxs, center);
		VectorScale (center, 0.5f, center);
	}
	return R_ContentsIsLiquid (Mod_PointInLeaf (center, cl.worldmodel)->contents) !=
		R_ContentsIsLiquid (r_viewleaf->contents);
}

/*
=============
R_SimpleItemBeforeWater -- woods #simpleitems

For the unsorted passes: icons that must be drawn before water. Solid icons
write depth, so they always can be. Faded ones don't, and water would paint over
any that are on the camera's side of it.
=============
*/
static qboolean R_SimpleItemBeforeWater (entity_t *ent)
{
	return ENTALPHA_DECODE(ent->alpha) == 1 || R_EntityAcrossWater (ent);
}

/*
=============
R_DrawEntitiesOnList -- woods #alphasort
Renders visible entities with optional depth sorting for alpha transparency.

Performance notes:
- Non-alpha pass: O(n) iteration
- Alpha pass with sorting: O(n) collection + O(n log n) sort + O(n) render
- Brush/alias use AABB distance, sprites use origin-based distance
- Renders back-to-front for correct alpha blending
=============
*/
static qboolean r_scene_has_alpha_ents;

void R_DrawEntitiesOnList (qboolean alphapass) //johnfitz -- added parameter
{
	int		i;
	static sortable_entity_t sorted_ents[MAX_EDICTS];
	static entity_t *brush_ents[MAX_EDICTS];
	static entity_t *alias_ents[MAX_ALIAS_INSTANCES];
	entity_t *viewmodel_ent = NULL;
	int num_sorted = 0;
	int num_brush = 0;
	int num_alias = 0;
	qboolean have_simpleitems = false;
	int count = cl_numvisedicts;
	entity_t *player = cl.viewentity > 0 && cl.viewentity < cl.num_entities ? &cl.entities[cl.viewentity] : NULL;
	float playerpitch = player ? player->angles[0] : 0;

	if (!alphapass)
		r_scene_has_alpha_ents = false;
	else if (!r_scene_has_alpha_ents)
		return;

	//johnfitz -- optimized zero-check
	if (count == 0)
		return;

	if (!r_drawentities.value)
		return;

	if (!alphapass)
	{
		R_BeginDeferredAliasOutlines();
	}
	else
		R_BeginLiquidBrushes ();
	R_BeginSpriteBatch ();

	//johnfitz -- sprites are not a special case
	
	// Alpha pass with depth sorting enabled
	if (alphapass && r_alphasort.value) // woods #alphasort
	{
		// Static array, no allocation needed
		if (count > MAX_EDICTS)
			count = MAX_EDICTS; // Safety clamp

		// Collect and calculate distances for all translucent entities
		for (i = 0; i < count; i++)
		{
			currententity = cl_visedicts[i];

			if (!R_ShouldDrawEntity(currententity, true))
				continue;
			if (currententity->eflags & EFLAGS_VIEWMODEL)
				continue; // Composite faded weapons after translucent world effects.
			if (r_alpha_waterside != ALPHA_WATERSIDE_ALL &&
				R_EntityAcrossWater (currententity) != (r_alpha_waterside == ALPHA_WATERSIDE_ACROSS))
				continue;

			// Store entity and distance for sorting
			sorted_ents[num_sorted].ent = currententity;
			sorted_ents[num_sorted].dist = R_CalculateEntityDistance(currententity);
			num_sorted++;
		}

		// Sort back-to-front (farthest first) for correct alpha blending
#define ALPHA_ENT_LESS(a, b) \
	((a).dist > (b).dist || ((a).dist == (b).dist && (uintptr_t)(a).ent > (uintptr_t)(b).ent))
		Q_QSORT_ARRAY (sortable_entity_t, sorted_ents, num_sorted, ALPHA_ENT_LESS);
#undef ALPHA_ENT_LESS

		// Render sorted entities
		for (i = 0; i < num_sorted; i++)
		{
			currententity = sorted_ents[i].ent;

			//johnfitz -- chasecam
			if (!r_teleport_view && currententity == &cl.entities[cl.viewentity])
				currententity->angles[0] *= 0.3;
			//johnfitz

			R_DrawEntityModel(currententity, true);
		}
	}
	else if (!r_alphasort.value)
	{
		//johnfitz -- sprites are not a special case
		for (i = 0; i < cl_numvisedicts; i++)
		{
			currententity = cl_visedicts[i];

			// Icons blend, so they wait for the opaque entities behind them, but
			// still go before any water that must tint them. -- woods #simpleitems
			if (R_SimpleItemTexture(currententity))
			{
				if (!alphapass)
				{
					have_simpleitems = true;
					r_scene_has_alpha_ents = true;
					continue;
				}
				if (R_SimpleItemBeforeWater(currententity))
					continue;
			}

			if (currententity->model && !currententity->model->needload)
				R_CheckFlagSwap(currententity);

			//johnfitz -- if alphapass is true, draw only alpha entites this time
			//if alphapass is false, draw only nonalpha entities this time
			if (ENTALPHA_DECODE(currententity->alpha) < 1 && !alphapass)
			{
				r_scene_has_alpha_ents = true;
				continue;
			}
			if (ENTALPHA_DECODE(currententity->alpha) == 1)
			{
				if (alphapass)
				{
					if (!R_AliasNeedsAlphaPixelPass(currententity))
						continue;
				}
				else if (R_AliasNeedsAlphaPixelPass(currententity))
					r_scene_has_alpha_ents = true;
			}

			//johnfitz -- chasecam
			if (!r_teleport_view && currententity == &cl.entities[cl.viewentity])
				currententity->angles[0] *= 0.3;
			//johnfitz

			//spike -- this would be more efficient elsewhere, but its more correct here.
			if (R_HideExteriorEntity(currententity) || R_HideFirstPersonEntity(currententity))
				continue;
			if (r_teleport_view && (currententity == &cl.viewent || (currententity->eflags & EFLAGS_VIEWMODEL)))
				continue;
			if (!currententity->model || currententity->model->needload)
				continue;

			if (r_drawflame.value <= 0) // woods
				if (!strcmp(currententity->model->name, "progs/flame.mdl") || !strcmp(currententity->model->name, "progs/flame2.mdl"))
					continue;
			if (alphapass && (currententity->eflags & EFLAGS_VIEWMODEL))
				continue;

			// The expanded viewmodel powerup shell writes color but not depth. Hold
			// the opaque default viewmodel until every opaque world fill and deferred
			// world-alias outline is complete so background bmodels cannot overpaint it.
			if (!alphapass && currententity == &cl.viewent)
			{
				viewmodel_ent = currententity;
				continue;
			}

			if (!alphapass && currententity->model->type == mod_brush && num_brush < MAX_EDICTS &&
				!(currententity->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_AXIS)))
			{
				brush_ents[num_brush++] = currententity;
				continue;
			}
			if (!alphapass && gl_alias_instancing.value &&
				!(currententity->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_MIRRORED)) &&
				currententity->model->type == mod_alias)
			{
				R_CheckFlagSwap(currententity);
				if (R_AliasInst_Eligible(currententity))
				{
					if (num_alias >= MAX_ALIAS_INSTANCES)
					{
						R_FlushSpriteBatch ();
						R_DrawAliasModelsInstanced(alias_ents, num_alias);
						num_alias = 0;
					}
					alias_ents[num_alias++] = currententity;
					continue;
				}
				R_FlushSpriteBatch ();
				R_DrawAliasModel(currententity);
				continue;
			}

			R_DrawEntityModel(currententity, alphapass);
		}

		R_FlushSpriteBatch ();
		if (!alphapass && num_brush > 0)
		{
			R_BeginOpaqueBModelRun ();
			R_DrawBrushModelsInstanced(brush_ents, num_brush);
			R_EndOpaqueBModelRun ();
		}
		if (!alphapass && num_alias > 0)
			R_DrawAliasModelsInstanced(alias_ents, num_alias);
		for (i = 0; have_simpleitems && i < cl_numvisedicts; i++) // woods #simpleitems
		{
			currententity = cl_visedicts[i];
			if (!R_SimpleItemTexture(currententity) || !R_SimpleItemBeforeWater(currententity) ||
				currententity->model->needload ||
				R_HideExteriorEntity(currententity) || R_HideFirstPersonEntity(currententity))
				continue;
			R_DrawEntityModel(currententity, alphapass);
		}
	}
	else
	{
		// Non-alpha pass when alphasort is enabled
		for (i = 0; i < cl_numvisedicts; i++)
		{
			currententity = cl_visedicts[i];

			if (!R_ShouldDrawEntityEx(currententity, alphapass, &r_scene_has_alpha_ents))
				continue;

			//johnfitz -- chasecam
			if (!r_teleport_view && currententity == &cl.entities[cl.viewentity])
				currententity->angles[0] *= 0.3; //johnfitz -- damp pitch
			//johnfitz

			if (!alphapass && currententity == &cl.viewent)
			{
				viewmodel_ent = currententity;
				continue;
			}

			if (!alphapass && currententity->model->type == mod_brush && num_brush < MAX_EDICTS &&
				!(currententity->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_AXIS)))
			{
				brush_ents[num_brush++] = currententity;
				continue;
			}
			if (!alphapass && gl_alias_instancing.value &&
				!(currententity->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_MIRRORED)) &&
				currententity->model->type == mod_alias)
			{
				R_CheckFlagSwap(currententity);
				if (R_AliasInst_Eligible(currententity))
				{
					if (num_alias >= MAX_ALIAS_INSTANCES)
					{
						R_FlushSpriteBatch ();
						R_DrawAliasModelsInstanced(alias_ents, num_alias);
						num_alias = 0;
					}
					alias_ents[num_alias++] = currententity;
					continue;
				}
				R_FlushSpriteBatch ();
				R_DrawAliasModel(currententity);
				continue;
			}

			R_DrawEntityModel(currententity, alphapass);
		}

		R_FlushSpriteBatch ();
		if (!alphapass && num_brush > 0)
		{
			R_BeginOpaqueBModelRun ();
			R_DrawBrushModelsInstanced(brush_ents, num_brush);
			R_EndOpaqueBModelRun ();
		}
		if (!alphapass && num_alias > 0)
			R_DrawAliasModelsInstanced(alias_ents, num_alias);
	}

	R_EndSpriteBatch ();
	if (alphapass)
		R_EndLiquidBrushes ();
	if (!alphapass)
	{
		R_DrawDeferredAliasOutlines();
		R_DrawDeferredGrenadeGlows();

		if (viewmodel_ent)
		{
			currententity = viewmodel_ent;
			R_DrawEntityModel(currententity, false);
		}
	}
	if (player)
		player->angles[0] = playerpitch; // preserve pitch across stereo eyes and later subviews
}

/*
================
R_EmitWirePoint -- johnfitz -- draws a wireframe cross shape for point entities
================
*/
void R_EmitWirePoint (vec3_t origin, uint32_t color) // woods #iwshowbboxes, add color
{
	const int size = 8;

	// woods #iwshowbboxes
	float r = ((color >> 24) & 0xFF) / 255.0f;
	float g = ((color >> 16) & 0xFF) / 255.0f;
	float b = ((color >> 8) & 0xFF) / 255.0f;
	float a = (color & 0xFF) / 255.0f;
	glColor4f(r, g, b, a);

	glBegin (GL_LINES);
	glVertex3f (origin[0]-size, origin[1], origin[2]);
	glVertex3f (origin[0]+size, origin[1], origin[2]);
	glVertex3f (origin[0], origin[1]-size, origin[2]);
	glVertex3f (origin[0], origin[1]+size, origin[2]);
	glVertex3f (origin[0], origin[1], origin[2]-size);
	glVertex3f (origin[0], origin[1], origin[2]+size);
	glEnd ();
}

/*
================
R_EmitWireBox -- johnfitz -- draws one axis aligned bounding box
================
*/
void R_EmitWireBox (vec3_t mins, vec3_t maxs, uint32_t color) // woods #iwshowbboxes, add color
{
	// woods #iwshowbboxes
	float r = ((color >> 24) & 0xFF) / 255.0f;
	float g = ((color >> 16) & 0xFF) / 255.0f;
	float b = ((color >> 8) & 0xFF) / 255.0f;
	float a = (color & 0xFF) / 255.0f;
	glColor4f(r, g, b, a);
	
	glBegin (GL_QUAD_STRIP);
	glVertex3f (mins[0], mins[1], mins[2]);
	glVertex3f (mins[0], mins[1], maxs[2]);
	glVertex3f (maxs[0], mins[1], mins[2]);
	glVertex3f (maxs[0], mins[1], maxs[2]);
	glVertex3f (maxs[0], maxs[1], mins[2]);
	glVertex3f (maxs[0], maxs[1], maxs[2]);
	glVertex3f (mins[0], maxs[1], mins[2]);
	glVertex3f (mins[0], maxs[1], maxs[2]);
	glVertex3f (mins[0], mins[1], mins[2]);
	glVertex3f (mins[0], mins[1], maxs[2]);
	glEnd ();
}

void R_EmitPin (vec3_t origin, float radius, uint32_t color, int segments) // woods #locext
{
	float r = ((color >> 24) & 0xFF) / 255.0f;
	float g = ((color >> 16) & 0xFF) / 255.0f;
	float b = ((color >> 8) & 0xFF) / 255.0f;
	float a = (color & 0xFF) / 255.0f;

	// Adjust the cone height to make it proportionate to the radius
	float coneHeight = radius * 2.0f;
	float zOffset = coneHeight / 2.0f - 0.1f;

	glPushMatrix();
	glTranslatef(origin[0], origin[1], origin[2]);
	glColor4f(r, g, b, a);

	// Draw the top hemisphere
	for (int i = 0; i <= segments / 2; i++)
	{
		float lat0 = M_PI * (float)(i) / segments;
		float z0 = sin(lat0);
		float zr0 = cos(lat0);
		float lat1 = M_PI * (float)(i + 1) / segments;
		float z1 = sin(lat1);
		float zr1 = cos(lat1);

		glBegin(GL_TRIANGLE_STRIP);
		for (int j = 0; j <= segments; j++)
		{
			float lng = 2 * M_PI * (float)(j) / segments;
			float x = cos(lng);
			float y = sin(lng);

			glVertex3f(x * zr0 * radius, y * zr0 * radius, z0 * radius - zOffset);
			glVertex3f(x * zr1 * radius, y * zr1 * radius, z1 * radius - zOffset);
		}
		glEnd();
	}

	// Draw the cone part (extending down from the bottom of the hemisphere)
	glBegin(GL_TRIANGLE_FAN);
	// Draw the tip of the cone
	glVertex3f(0.0f, 0.0f, -radius - coneHeight);  // Cone tip

	for (int j = 0; j <= segments*2; j++)
	{
		float lng = 2 * M_PI * (float)(j) / segments/2;
		float x = cos(lng);
		float y = sin(lng);

		// Base of the cone at the adjusted bottom of the hemisphere
		glVertex3f(x * radius, y * radius, -radius);
	}
	glEnd();

	glPopMatrix();
}

/*
================
R_ShowBoundingBoxesFilter -- woods #iwshowbboxes

r_showbboxes_filter artifact =trigger_secret
================
*/
char r_showbboxes_filter_strings[MAXCMDLINE];

static qboolean R_ShowBoundingBoxesFilter(edict_t* ed)
{
	if (!r_showbboxes_filter_strings[0])
		return true;

	if (ed->v.classname)
	{
		const char* classname = PR_GetString(ed->v.classname);
		const char* str = r_showbboxes_filter_strings;
		qboolean is_allowed = false;
		while (*str && !is_allowed)
		{
			if (*str == '=')
				is_allowed = !strcmp(classname, str + 1);
			else
				is_allowed = strstr(classname, str) != NULL;
			str += strlen(str) + 1;
		}
		return is_allowed;
	}
	return false;
}

static qboolean R_DebugIsPointEntity(edict_t *ed)
{
	return VectorCompare(ed->v.mins, ed->v.maxs);
}

static void R_GetEdictDebugBounds(edict_t *ed, vec3_t mins, vec3_t maxs)
{
	if ((ed->v.solid == SOLID_BSP || ed->v.solid == SOLID_EXT_BSPTRIGGER)
		&& (ed->v.angles[0] || ed->v.angles[1] || ed->v.angles[2])
		&& pr_checkextension.value)
	{
		VectorCopy(ed->v.absmin, mins);
		VectorCopy(ed->v.absmax, maxs);
		return;
	}

	if (R_DebugIsPointEntity(ed))
	{
		mins[0] = ed->v.origin[0] - 8.0f;
		mins[1] = ed->v.origin[1] - 8.0f;
		mins[2] = ed->v.origin[2] - 8.0f;
		maxs[0] = ed->v.origin[0] + 8.0f;
		maxs[1] = ed->v.origin[1] + 8.0f;
		maxs[2] = ed->v.origin[2] + 8.0f;
		return;
	}

	VectorAdd(ed->v.mins, ed->v.origin, mins);
	VectorAdd(ed->v.maxs, ed->v.origin, maxs);
}

static qboolean R_ShouldShowDebugEdict(edict_t *ed, edict_t *sv_player, byte *pvs, vec3_t mins, vec3_t maxs)
{
	if (ed == sv_player || ed->free)
		return false;

	if (!R_ShowBoundingBoxesFilter(ed))
		return false;

	R_GetEdictDebugBounds(ed, mins, maxs);
	if (R_CullBox(mins, maxs))
		return false;

	if (pvs)
	{
		qboolean inpvs =
			ed->num_leafs ?
			SV_EdictInPVS(ed, pvs) :
			SV_BoxInPVS(mins, maxs, pvs, qcvm->worldmodel->nodes);
		if (!inpvs)
			return false;
	}

	return true;
}

/*
================
R_ShowBoundingBoxes -- johnfitz

draw bounding boxes -- the server-side boxes, not the renderer cullboxes
================
*/
void R_ShowBoundingBoxes (void)
{
	extern		edict_t *sv_player;
	byte		*pvs; // woods #iwshowbboxes
	vec3_t		mins,maxs;
	vec3_t		raydelta;
	edict_t		*ed;
	int			i, mode; // woods #iwshowbboxes
	uint32_t	color; // woods #iwshowbboxes
	qcvm_t 		*oldvm;	//in case we ever draw a scene from within csqc.
	float		dist, bestdist;

	bbox_focus = NULL;

	mode = abs((int)r_showbboxes.value); // woods #iwshowbboxes
	if ((!mode && !r_showfields.value) || cl.maxclients > 1 || !r_drawentities.value || !sv.active || !sv_player)
		return;

	glDisable (GL_DEPTH_TEST);
	glPolygonMode (GL_FRONT_AND_BACK, GL_LINE);
	GL_PolygonOffset (OFFSET_SHOWTRIS);
	glDisable (GL_TEXTURE_2D);
	glDisable (GL_CULL_FACE);
	glEnable (GL_BLEND);
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	oldvm = qcvm;
	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(&sv.qcvm);

	if (mode >= 2 || mode == 0)
	{
		vec3_t org;
		VectorAdd(sv_player->v.origin, sv_player->v.view_ofs, org);
		pvs = SV_FatPVS(org, qcvm->worldmodel);
	}
	else
		pvs = NULL;

	VectorScale(vpn, gl_farclip.value, raydelta);
	bestdist = FLT_MAX;

	for (i=1, ed=NEXT_EDICT(qcvm->edicts) ; i<qcvm->num_edicts ; i++, ed=NEXT_EDICT(ed))
	{
		if (!R_ShouldShowDebugEdict(ed, sv_player, pvs, mins, maxs))
			continue;

		if (RayVsBox(r_origin, raydelta, mins, maxs, &dist) && dist > 0.0f && dist < bestdist)
		{
			bestdist = dist;
			bbox_focus = ed;
		}
	}

	for (i=1, ed=NEXT_EDICT(qcvm->edicts) ; i<qcvm->num_edicts ; i++, ed=NEXT_EDICT(ed))
	{
		if (!R_ShouldShowDebugEdict(ed, sv_player, pvs, mins, maxs))
			continue;

		if (ed == bbox_focus)
		{
			color = 0xffffffff;
		}
		else if (r_showbboxes.value > 0.f) // woods #iwshowbboxes
		{
			int modelindex = (int)ed->v.modelindex;
			color = 0x7f800080;
			if (modelindex >= 0 && modelindex < MAX_MODELS && sv.models[modelindex])
			{
				switch (sv.models[modelindex]->type)
				{
				case mod_brush:  color = 0x7fff8080; break;
				case mod_alias:  color = 0x7f408080; break;
				case mod_sprite: color = 0x7f4040ff; break;
				default:
					break;
				}
			}
			if (ed->v.health > 0)
				color = 0x7f0000ff;
		}
		else if (r_showbboxes.value < 0.f)
		{
			color = 0x7fffffff;
		}
		else
		{
			color = 0x5f7f7f7f;
		}

		if (R_DebugIsPointEntity(ed))
		{
			R_EmitWirePoint (ed->v.origin, color); // woods #iwshowbboxes
		}
		else
		{
			R_EmitWireBox (mins, maxs, color); // woods #iwshowbboxes
		}
	}
	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(oldvm);

	glDisable (GL_BLEND);
	glEnable (GL_TEXTURE_2D);
	glEnable (GL_CULL_FACE);
	glPolygonMode (GL_FRONT_AND_BACK, GL_FILL);
	GL_PolygonOffset (OFFSET_NONE);
	glEnable (GL_DEPTH_TEST);

	Sbar_Changed (); //so we don't get dots collecting on the statusbar
}

// -1 draws the full overlay; -2 suppresses an invalid entity selection.
static int r_showtris_entity = -1;

static void R_ShowTris_Changed (cvar_t *var)
{
	const char *arg = strchr(var->string, ',');
	char *end;
	long entnum;
	qboolean valid;

	r_showtris_entity = -1;
	if (!arg)
		return;

	entnum = strtol(arg + 1, &end, 10);
	valid = end != arg + 1 && entnum >= 0 && entnum < MAX_EDICTS;
	while (*end == ' ' || *end == '\t')
		end++;
	if (!valid || *end)
	{
		r_showtris_entity = -2;
		Con_Warning("r_showtris: expected <mode>,<entity number 0..%d>\n", MAX_EDICTS - 1);
		return;
	}
	r_showtris_entity = (int)entnum;
}

static void R_ShowTris_Help (cvar_t *var)
{
	(void)var;
	Con_Printf("  r_showtris 0       off\n");
	Con_Printf("  r_showtris 1       all triangles, through walls\n");
	Con_Printf("  r_showtris 2       all triangles, depth tested\n");
	Con_Printf("  r_showtris 1,12    only network entity 12 (also works with 2,12)\n");
	Con_Printf("  r_showtris 1,0     only the world\n");
	Con_Printf("Omit the entity number to clear the filter. Single-player only.\n");
}

static void R_ShowTris_Completion (cvar_t *var, const char *partial)
{
	int i;
	char value[32];
	char mode = partial[0];

	(void)var;
	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "all triangles, through walls", NULL);
	Con_AddToTabList("2", partial, "all triangles, depth tested", NULL);
	if ((mode != '1' && mode != '2') || partial[1] != ',')
		return;

	q_snprintf(value, sizeof(value), "%c,0", mode);
	Con_AddToTabList(value, partial, "world", NULL);
	if (!cl.entities)
		return;
	for (i = 1; i < cl.num_entities; i++)
	{
		if (!cl.entities[i].model)
			continue;
		q_snprintf(value, sizeof(value), "%c,%d", mode, i);
		Con_AddToTabList(value, partial, cl.entities[i].model->name, NULL);
	}
}

void R_InitShowTris (void)
{
	Cvar_RegisterVariable (&r_showtris);
	Cvar_SetCallback (&r_showtris, R_ShowTris_Changed);
	Cvar_SetHelp (&r_showtris, R_ShowTris_Help);
	Cvar_SetCompletion (&r_showtris, R_ShowTris_Completion);
	R_ShowTris_Changed (&r_showtris);
}

/*
================
R_ShowTris -- johnfitz
================
*/
void R_ShowTris (void)
{
	extern cvar_t r_particles;
	entity_t *selected = NULL;
	int i;

	if (r_showtris.value < 1 || r_showtris.value > 2 || cl.maxclients > 1 || r_showtris_entity == -2)
		return;
	if (r_showtris_entity >= 0)
	{
		if (!cl.entities || r_showtris_entity >= cl.num_entities)
			return;
		selected = &cl.entities[r_showtris_entity];
	}

	if (r_showtris.value == 1)
		glDisable (GL_DEPTH_TEST);
	glPolygonMode (GL_FRONT_AND_BACK, GL_LINE);
	GL_PolygonOffset (OFFSET_SHOWTRIS);
	glDisable (GL_TEXTURE_2D);
	glColor3f (1,1,1);
//	glEnable (GL_BLEND);
//	glBlendFunc (GL_ONE, GL_ONE);

	if (r_drawworld.value && r_showtris_entity <= 0)
	{
		R_DrawWorld_ShowTris ();
	}

	if (r_drawentities.value)
	{
		for (i=0 ; i<cl_numvisedicts ; i++)
		{
			currententity = cl_visedicts[i];
			if (selected && currententity != selected)
				continue;

			if (currententity == &cl.entities[cl.viewentity]) // chasecam
				currententity->angles[0] *= 0.3;

			if (R_SimpleItemTexture (currententity)) // woods #simpleitems
			{
				R_DrawSimpleItem (currententity, R_SimpleItemTexture (currententity));
				continue;
			}

			switch (currententity->model->type)
			{
			case mod_brush:
				R_DrawBrushModel_ShowTris (currententity);
				break;
			case mod_alias:
				R_DrawAliasModel_ShowTris (currententity);
				break;
			case mod_sprite:
				R_DrawSpriteModel (currententity);
				break;
			default:
				break;
			}
		}

		// viewmodel
		currententity = &cl.viewent;
		if (!selected && r_drawviewmodel.value
			&& !chase_active.value
			&& cl.stats[STAT_HEALTH] > 0
			&& !(cl.items & IT_INVISIBILITY)
			&& currententity->model
			&& currententity->model->type == mod_alias)
		{
			glDepthRange (0, 0.3);
			R_DrawAliasModel_ShowTris (currententity);
			glDepthRange (0, 1);
		}
	}

	if (!selected && r_particles.value)
	{
		R_DrawParticles_ShowTris ();
	}

//	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
//	glDisable (GL_BLEND);
	glColor3f (1,1,1);
	glEnable (GL_TEXTURE_2D);
	glPolygonMode (GL_FRONT_AND_BACK, GL_FILL);
	GL_PolygonOffset (OFFSET_NONE);
	if (r_showtris.value == 1)
		glEnable (GL_DEPTH_TEST);

	Sbar_Changed (); //so we don't get dots collecting on the statusbar
}

/*
================
 tool_texturepointer -- woods -- fitzquake markv r15 (baker) #texturepointer
================
*/

static vec3_t collision_spot;
qboolean texturepointer_on;


typedef struct
{
	char			texturename[16]; // WAD sizeof name is 16, so maxlength of a texture is 15.
	gltexture_t* glt;
	const char* explicit_name;
	const char* short_name;
	int				width;
	int				height;
	entity_t* ent;
	msurface_t* surf;
	float			distance;
} texturepointer_t;

static texturepointer_t texturepointer;

void TexturePointer_Reset (void)
{
	memset(&texturepointer, 0, sizeof(texturepointer_t));
}

static void Texture_Pointer_f (void)
{
	switch (Cmd_Argc())
	{
	case 2:
		texturepointer_on = !!Q_atoi(Cmd_Argv(1));
		break;
	case 1:
		texturepointer_on = !texturepointer_on;
		break;
	}

	TexturePointer_Reset();
	Con_Printf("texture pointer is %s\n", texturepointer_on ? "^mON" : "^mOFF");
}

void TexturePointer_Init (void)
{
	Cmd_AddCommand("tool_texturepointer", Texture_Pointer_f);
}

static qboolean TexturePointer_Active (void)
{
	return texturepointer_on && cls.signon == SIGNONS && cl.worldmodel && texturepointer.surf;
}

static void TexturePointer_CopySound (void)
{
	S_NotificationSound_Copy();
}

static void TexturePointer_CopyName (char *out, size_t outsize)
{
	const char *name = texturepointer.short_name;

	if (!name || !name[0])
		name = texturepointer.explicit_name;
	if (!name || !name[0])
		name = texturepointer.texturename;

	name = COM_SkipPath(COM_SkipColon(name));
	COM_StripExtension(name, out, outsize);
	if (!out[0])
		q_strlcpy(out, texturepointer.texturename, outsize);
}

static qboolean TexturePointer_CopyImage (const char *copyname)
{
	gltexture_t	*glt = texturepointer.glt;
	byte		*buffer;
	size_t		buffersize;
	char		label[MAX_QPATH + 32];

	if (!glt || !glt->width || !glt->height)
	{
		Con_Printf("no texture image to copy\n");
		return true;
	}

	buffersize = (size_t)glt->width * (size_t)glt->height * 4;
	if (glt->width > CLIPBOARD_MAX_IMAGE_SIDE || glt->height > CLIPBOARD_MAX_IMAGE_SIDE ||
		buffersize > CLIPBOARD_MAX_IMAGE_BYTES)
	{
		Con_Printf("texture image is too large to copy\n");
		return true;
	}

	/* check for room before allocating and reading back the texture */
	if (!SCR_ImageQueueHasRoom(buffersize))
	{
		Con_Printf("Image queue is busy; try again shortly.\n");
		return true;
	}

	buffer = (byte *) malloc(buffersize);
	if (!buffer)
	{
		Con_Printf("texture image copy failed: out of memory\n");
		return true;
	}

	GL_Bind(glt);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glGetTexImage(GL_TEXTURE_2D, 0, GL_BGRA, GL_UNSIGNED_BYTE, buffer);

	/* The worker encodes it; the sound and message follow publication.
	   Textures are uploaded top row first, so glGetTexImage rows are top-down
	   (the old native exports flipped them and pasted upside down). */
	q_snprintf(label, sizeof(label), "texture image: ^m%s^m (%ux%u)", copyname, glt->width, glt->height);
	SCR_CopyImageToClipboard(buffer, (int)glt->width, (int)glt->height,
		CLIPBOARD_PIXELS_BGRA32, false, label);
	return true;
}

qboolean TexturePointer_Copy (qboolean copy_image)
{
	char copyname[MAX_QPATH];

	if (!TexturePointer_Active())
		return false;

	TexturePointer_CopyName(copyname, sizeof(copyname));

	if (copy_image)
		return TexturePointer_CopyImage(copyname);

	if (!Clipboard_SetText(copyname))
	{
		Con_Printf("Clipboard copy failed: %s\n", SDL_GetError());
		return true;
	}

	TexturePointer_CopySound();
	Con_Printf("copied texture name: ^m%s^m\n", copyname);
	return true;
}

void TexturePointer_CheckChange (texturepointer_t* test)
{	
	// This next IF checks if there is a surface and if the name is different than before ...
 	if (test->surf && strcmp(test->surf->texinfo->texture->name, texturepointer.texturename))
	{
		// Change of texture
//		Con_Printf ("Texture changed from %s to %s\n", texturepointer.texturename, test->surf->texinfo->texture->name);
		q_strlcpy(texturepointer.texturename, test->surf->texinfo->texture->name, 16 /* WAD sizeof name */);
		texturepointer.glt = test->surf->texinfo->texture->gltexture;

		
		// Is water or lava, redirect to that glt
		//if (!texturepointer.glt && test->surf->texinfo->texture->warpimage)
		//	texturepointer.glt = test->surf->texinfo->texture->warpimage;

		/// Probably sky ...
		if (!texturepointer.glt)
		{
			texturepointer.explicit_name = texturepointer.texturename; //texturepointer.surf->texinfo->texture->name;
			texturepointer.short_name = texturepointer.texturename;
		//	texturepointer.width = texturepointer.surf->texinfo->texture->width;
		//	texturepointer.height = texturepointer.surf->texinfo->texture->height;

		}
		else
		{
			texturepointer.explicit_name = texturepointer.glt->name;
			texturepointer.short_name = COM_SkipColon(texturepointer.explicit_name);
		//	texturepointer.width = texturepointer.glt->source_width;
		//	texturepointer.height = texturepointer.glt->source_height;
		}

	}
	texturepointer.surf = test->surf;
	texturepointer.ent = test->ent;
}

msurface_t* SurfacePoint_NodeCheck_Recursive (mnode_t* node, vec3_t start, vec3_t end)
{
	float		front, back, frac;
	vec3_t		mid;
	msurface_t* surf = NULL;

	// RecursiveLightPoint wouldn't exit here, btw.  We do
	// Baker: investigate in future why this can happen ...
	if (!node)
		return NULL; // I think it is because we pass brush models to it
					  // Or maybe because we pass sky and water too?

loc0:
	// didn't hit anything (CONTENTS_EMPTY or CONTENTS_WATER, etc.)
	// Baker: special contents ... I'm not sure this should be a fail here except if contents empty
	// Like do: node->contents == CONTENTS_EMPTY or  CONTENTS_SOLID return;
	// However, seems to work perfect!
	if (node->contents < 0)
		return NULL;		// didn't hit anything

// calculate mid point
	if (node->plane->type < 3)
	{
		front = start[node->plane->type] - node->plane->dist;
		back = end[node->plane->type] - node->plane->dist;
	}
	else
	{
		front = DotProduct(start, node->plane->normal) - node->plane->dist;
		back = DotProduct(end, node->plane->normal) - node->plane->dist;
	}

	// LordHavoc: optimized recursion
	if ((back < 0) == (front < 0))
	{
		node = node->children[front < 0];
		goto loc0;
	}

	frac = front / (front - back);
	mid[0] = start[0] + (end[0] - start[0]) * frac;
	mid[1] = start[1] + (end[1] - start[1]) * frac;
	mid[2] = start[2] + (end[2] - start[2]) * frac;

	// go down front side
	surf = SurfacePoint_NodeCheck_Recursive(node->children[front < 0], start, mid);
	if (surf)
	{
		return surf; // hit something
	}
	else
	{
		// Didn't hit anything so ...

		unsigned int		i;
		surf = cl.worldmodel->surfaces + node->firstsurface;

		// check for impact on this node
		// Baker: Apparently we need this if the for loop below fails
		VectorCopy(mid, collision_spot);

		for (i = 0;i < node->numsurfaces;i++, surf++)
		{
			// light would check if SURF_DRAWTILED (no lightmaps), but we want for texture pointer
			//if (surf->flags & SURF_DRAWTILED)
			//	continue; // no lightmaps

			double dsfrac, dtfrac;

			dsfrac = DoublePrecisionDotProduct(mid, surf->lmvecs[0]) + surf->lmvecs[0][3];
			dtfrac = DoublePrecisionDotProduct(mid, surf->lmvecs[1]) + surf->lmvecs[1][3];
			if (dsfrac < 0 || dtfrac < 0)
				continue;

			if (dsfrac > surf->extents[0] || dtfrac > surf->extents[1])
				continue;

			// At this point we have a collision with this surface.
			// Set return variables
			VectorCopy(mid, collision_spot);
			return surf; // success
		}

		// go down back side
		return SurfacePoint_NodeCheck_Recursive(node->children[front >= 0], mid, end);
	}
}

static texturepointer_t SurfacePoint (vec3_t startpoint, vec3_t endpoint)
{
	float collision_distance;
	texturepointer_t best = { 0 };
	int			i;

	msurface_t* collision_surf = SurfacePoint_NodeCheck_Recursive (cl.worldmodel->nodes, startpoint, endpoint);

	if (collision_surf)
	{
		collision_distance = DistanceBetween2Points (startpoint, collision_spot);

		best.ent = NULL;
		best.surf = collision_surf;
		best.distance = collision_distance;
	}

	// Now check for hit with world submodels
	for (i = 0; i < cl_numvisedicts; i++)	// 0 is player.
	{
		// Note that this ONLY collides with visible entities!
		entity_t* pe = cl_visedicts[i];
		vec3_t		adjusted_startpoint, adjusted_endpoint, adjusted_net;

		if (!pe->model)
			continue;   // no model for ent

		if (!(pe->model->surfaces == cl.worldmodel->surfaces))
			continue;	// model isnt part of world (i.e. no health boxes or what not ...)

		// Baker: We need to adjust the point locations for entity origin

		VectorSubtract(startpoint, pe->origin, adjusted_startpoint);
		VectorSubtract(endpoint, pe->origin, adjusted_endpoint);
		VectorSubtract(startpoint, adjusted_startpoint, adjusted_net);

		// Make further adjustments if entity is rotated
		if (pe->angles[0] || pe->angles[1] || pe->angles[2])
		{
			vec3_t f, r, u, temp;
			AngleVectors(pe->angles, f, r, u);	// split entity angles to forward, right, up

			VectorCopy(adjusted_startpoint, temp);
			adjusted_startpoint[0] = DotProduct(temp, f);
			adjusted_startpoint[1] = -DotProduct(temp, r);
			adjusted_startpoint[2] = DotProduct(temp, u);

			VectorCopy(adjusted_endpoint, temp);
			adjusted_endpoint[0] = DotProduct(temp, f);
			adjusted_endpoint[1] = -DotProduct(temp, r);
			adjusted_endpoint[2] = DotProduct(temp, u);
		}

		collision_surf = SurfacePoint_NodeCheck_Recursive(pe->model->nodes + pe->model->hulls[0].firstclipnode /*pe->model->nodes*/, adjusted_startpoint, adjusted_endpoint);

		if (collision_surf)
		{
			// Baker: We have to add the origin back into the results here!
			VectorAdd(collision_spot, adjusted_net, collision_spot);

			collision_distance = DistanceBetween2Points(startpoint, collision_spot);

			if (!best.surf || collision_distance < best.distance)
			{
				// New best
				best.ent = pe;
				best.surf = collision_surf;
				best.distance = collision_distance;
			}

		}
		// On to next entity ..
	}

	return best;
}

// Determine start and end test and run function to get closest collision surface.
texturepointer_t TexturePointer_SurfacePoint (void)
{
	vec3_t startingpoint, endingpoint, forward, up, right;

	// r_refdef.vieworg/viewangles is the camera position
	VectorCopy(r_refdef.vieworg, startingpoint);

	// Obtain the forward vector
	AngleVectors(r_refdef.viewangles, forward, right, up);

	// Walk it forward by 4096 units
	VectorMA(startingpoint, 4096, forward, endingpoint);

	// There is no assurance anything will be hit (i.e. noclip outside map looking at void)
	return SurfacePoint(startingpoint, endingpoint);
}

extern qboolean	qeintermission; // woods

void TexturePointer_Draw (void)
{
	if (cl.intermission || qeintermission || scr_viewsize.value >= 130)
		return;

	if (texturepointer_on && cls.signon == SIGNONS && cl.worldmodel && texturepointer.surf)
	{
		//const char* drawstring1 = va("\bTexture:\b %s", texturepointer.short_name);
		//const char* drawstring2 = va("\b  %i x %i px", texturepointer.width, texturepointer.height);

		GL_SetCanvas(CANVAS_CROSSHAIR2);

		char texturename[MAX_OSPATH];

		if (strstr(texturepointer.short_name, "textures/"))
			q_snprintf(texturename, sizeof(texturename), "external: %s", texturepointer.short_name);
		else
			q_snprintf(texturename, sizeof(texturename), "%s", texturepointer.short_name);

		Draw_String(0 - (strlen(texturename) * 4), 20, texturename);
	}
}

Point3D R_EmitSurfaceHighlight (entity_t* enty, msurface_t* surf, vec4_t color, int style)
{
	Point3D center;
	float* verts = surf->polys->verts[0];

	vec3_t mins = { 99999,  99999,  99999 };
	vec3_t maxs = { -99999, -99999, -99999 };
	int i;

	if (enty)
	{
		glPushMatrix();
		R_RotateForEntity(enty->origin, enty->angles, enty);
	}

	if (style == OUTLINED_POLYGON)	// Set to lines
		glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);

	glDisable(GL_TEXTURE_2D);
	glEnable(GL_POLYGON_OFFSET_FILL);
	glDisable(GL_CULL_FACE);
	glColor4f(color[0], color[1], color[2], color[3]);
	glDisable(GL_DEPTH_TEST);
	glEnable(GL_BLEND);

	for (i = 0; i < surf->polys->numverts; i++, verts += VERTEXSIZE)
		VectorExtendLimits(verts, mins, maxs);

	if (style == OUTLINED_POLYGON)
	{	// the outline must stay the poly's boundary, not its triangles
		glBegin(GL_POLYGON);
		for (i = 0, verts = surf->polys->verts[0]; i < surf->polys->numverts; i++, verts += VERTEXSIZE)
			glVertex3fv(verts);
		glEnd();
	}
	else
	{
		const unsigned short *order;
		int n = GL_PolyBegin (surf->polys, GL_POLYGON, &order);	// woods #collinear
		for (i = 0; i < n; i++)
			glVertex3fv (GL_PolyVert (surf->polys, order, i));
		glEnd();
	}

	glEnable(GL_TEXTURE_2D);
	glDisable(GL_POLYGON_OFFSET_FILL);
	glEnable(GL_CULL_FACE);
	glColor4f(1, 1, 1, 1);
	glEnable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);

	if (style == OUTLINED_POLYGON)	// Set to lines
		glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

	if (enty)
		glPopMatrix();

	// Calculate the center
	VectorAverage(mins, maxs, center.vec3);

	return center;
}

void TexturePointer_Think (void)
{
	texturepointer_t test;

	if (!texturepointer_on || !cl.worldmodel || cls.signon < SIGNONS)
		return;

	if (cl.intermission || qeintermission || scr_viewsize.value >= 130)
		return;

	test = TexturePointer_SurfacePoint();

	if (test.surf)
	{
		//const vec4_t linecolor = {1,1,1,1};
		vec4_t color = { 1, 0, 0, sin(realtime * 3) * 0.125f + 0.25 };
 		TexturePointer_CheckChange(&test);

		R_EmitSurfaceHighlight (texturepointer.ent, texturepointer.surf, color, FILLED_POLYGON);
	}
}

/*
================
R_DrawShadows
================
*/
void R_DrawShadows (void)
{
	int i;
	qboolean restore_stencil_mask = false;

	if (!r_shadows.value || !r_drawentities.value || r_drawflat_cheatsafe || r_lightmap_cheatsafe)
		return;
	if (r_teleport_view && r_telestyle_detail.value < 2)
		return; /* r_telestyle_detail: no entity shadows in teleporter views */

	// Use stencil buffer to prevent self-intersecting shadows, from Baker (MarkV)
	if (gl_stencilbits)
	{
		GLuint stencil_mask = (gl_stencilbits > 0 && gl_stencilbits < 32) ? ((1u << gl_stencilbits) - 1u) : 0xFFu;
		GLuint viewmodel_stencil_bit = GL_VIEWMODEL_STENCIL_BIT();
		GLuint shadow_bit = 0;

		// Exclude viewmodel bit from shadow stencil writes when laser is active
		if (viewmodel_stencil_bit && gl_laserpoint.value)
		{
			restore_stencil_mask = true;
			stencil_mask &= ~viewmodel_stencil_bit;
		}

		// When R_Clear already wiped stencil this frame, claim a single untouched
		// bit (0x01 or 0x02 if skybox took 0x01) with GL_INVERT instead of issuing
		// a mid-frame glClear(GL_STENCIL_BUFFER_BIT) that splits the render pass.
		if (gl_stencilbits >= 5 && !r_teleport_view && !skyroom_drawing)
		{
			if (!(r_stencil_used_mask & 0x01u))
				shadow_bit = 0x01u;
			else if (!(r_stencil_used_mask & 0x02u))
				shadow_bit = 0x02u;
			if (shadow_bit & viewmodel_stencil_bit)
				shadow_bit = 0;
		}

		if (shadow_bit)
		{
			restore_stencil_mask = true;
			glStencilMask(shadow_bit);
			glStencilFunc(GL_EQUAL, 0, shadow_bit);
			glStencilOp(GL_KEEP, GL_KEEP, GL_INVERT);
			glEnable(GL_STENCIL_TEST);
			r_stencil_used_mask |= shadow_bit;
			// Shells and inline outlines test the full stencil value against 1, so the
			// sky and shadow bits left behind here must be wiped before any of them
			// reads stencil (R_EnsureCleanAliasStencil does it lazily, on demand).
			r_alias_stencil_dirty_mask |= r_stencil_used_mask;
		}
		else
		{
			// woods #powershell -- force a full write-mask so glClear actually wipes every stencil
			// bit (it honors the mask); otherwise a partial mask left by an earlier pass turns this
			// clear into a no-op and shadow volumes build on a dirty buffer. Then narrow to the
			// shadow mask for the INCR writes below.
			glStencilMask(~0u);
			glClear(GL_STENCIL_BUFFER_BIT);
			glStencilMask(stencil_mask);
			glStencilFunc(GL_EQUAL, 0, ~0);
			glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
			glEnable(GL_STENCIL_TEST);
			r_stencil_used_mask = stencil_mask;
			r_alias_stencil_dirty_mask = 0;
		}
	}

	R_BeginShadowQueue ();
	for (i=0 ; i<cl_numvisedicts ; i++)
	{
		currententity = cl_visedicts[i];

		if ((r_teleport_view && (currententity->eflags & EFLAGS_VIEWMODEL)) ||
			R_HideFirstPersonEntity(currententity) || R_HideViewEntity(currententity))
			continue;
		if (!currententity->model) // woods
			continue;
		if (R_SimpleItemTexture(currententity)) // woods #simpleitems
			continue;

		switch (currententity->model->type) // woods #shadow
		{
		case mod_alias:
			GL_DrawAliasShadow(currententity);
			break;

		case mod_brush:
			GL_DrawBrushShadow(currententity);
			break;

		default:
			continue;
		}
	}
	R_EndShadowQueue ();

	if (gl_stencilbits)
	{
		if (restore_stencil_mask)
			glStencilMask(~0u);
		glDisable(GL_STENCIL_TEST);
	}
}

/*
================
Item Tracers -- quakespasm-shalrathy #tracers
================
*/

int doShowTracer(int value, int distsquared) {
	if (value == 0) return 0;
	else if (value == 1) return 1;
	else return distsquared <= value * value;
}

void GetEdictCenter(edict_t* ed, vec3_t pos) {
	float* mins = GetEdictFieldValue(ed, ED_FindFieldOffset("mins"))->vector;
	float* size = GetEdictFieldValue(ed, ED_FindFieldOffset("size"))->vector;
	pos[0] = mins[0] + size[0] / 2;
	pos[1] = mins[1] + size[1] / 2;
	pos[2] = mins[2] + size[2] / 2;
	pos[0] += ed->v.origin[0];
	pos[1] += ed->v.origin[1];
	pos[2] += ed->v.origin[2];
}

void R_DrawTracers(void)
{
	if (!trace_any.value) {
		return;
	}

	glDisable(GL_DEPTH_TEST);
	glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
	GL_PolygonOffset(OFFSET_SHOWTRIS);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_CULL_FACE);

	vec3_t forward, right, up;
	AngleVectors(r_refdef.viewangles, forward, right, up);
	float org[3];
	org[0] = cl.entities[cl.viewentity].origin[0];
	org[1] = cl.entities[cl.viewentity].origin[1];
	org[2] = cl.entities[cl.viewentity].origin[2];

	org[0] += forward[0] * 100;
	org[1] += forward[1] * 100;
	org[2] += forward[2] * 100;

	int i;
	edict_t* ed;

	qcvm_t* oldvm;	//in case we ever draw a scene from within csqc.
	oldvm = qcvm;
	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(&sv.qcvm);
	for (i = 0, ed = NEXT_EDICT(qcvm->edicts); i < qcvm->num_edicts; i++, ed = NEXT_EDICT(ed))
	{
		if (ed->free) continue;

		float pos[3];
		GetEdictCenter(ed, pos);

		float distsquared = (org[0] - pos[0]) * (org[0] - pos[0])
			+ (org[1] - pos[1]) * (org[1] - pos[1])
			+ (org[2] - pos[2]) * (org[2] - pos[2]);

		const char* classname = PR_GetString(ed->v.classname);
		char do_trace = 0;
	
		if (q_strcasestr(classname, trace_any_contains.string)) {
			if (doShowTracer(trace_any.value > 0, distsquared)) {
				do_trace = 1;
				glEnable(GL_BLEND);
				glColor4f(1, 1, 1, trace_any.value);
			}
		}

		if (do_trace) {
			glBegin(GL_LINES);
			glVertex3f(pos[0], pos[1], pos[2]);
			glVertex3f(org[0], org[1], org[2]);
			glEnd();
		}
	}
	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(oldvm);

	glColor4f(1, 1, 1, 1);
	glEnable(GL_TEXTURE_2D);
	glEnable(GL_CULL_FACE);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	GL_PolygonOffset(OFFSET_NONE);
	glEnable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
}

enum
{
	LIGHTNING_ALPHA_SLOT_BOLT2 = 0,
	LIGHTNING_ALPHA_SLOT_BOLT1,
	LIGHTNING_ALPHA_SLOT_BOLT3,
	LIGHTNING_ALPHA_SLOT_COUNT
};

static float r_lightning_alphas[LIGHTNING_ALPHA_SLOT_COUNT] = { 1.0f, 1.0f, 1.0f };
static char r_lightning_alpha_cached_string[128] = { 0 };

static int R_LightningAlphaSlotForModel(const qmodel_t *model)
{
	if (!model || !model->name[0])
		return LIGHTNING_ALPHA_SLOT_BOLT2;

	if (!strcmp(model->name, "progs/bolt.mdl"))
		return LIGHTNING_ALPHA_SLOT_BOLT1;
	if (!strcmp(model->name, "progs/bolt3.mdl"))
		return LIGHTNING_ALPHA_SLOT_BOLT3;

	return LIGHTNING_ALPHA_SLOT_BOLT2;
}

static void R_UpdateLightningAlphas(void)
{
	const char *value = gl_lightning_alpha.string ? gl_lightning_alpha.string : "";

	if (!strcmp(value, r_lightning_alpha_cached_string))
		return;

	Q_strncpy(r_lightning_alpha_cached_string, value, sizeof(r_lightning_alpha_cached_string) - 1);
	r_lightning_alpha_cached_string[sizeof(r_lightning_alpha_cached_string) - 1] = '\0';

	float parsed[LIGHTNING_ALPHA_SLOT_COUNT] = { 1.0f, 1.0f, 1.0f };
	sscanf(r_lightning_alpha_cached_string, "%f %f %f",
		&parsed[LIGHTNING_ALPHA_SLOT_BOLT2],
		&parsed[LIGHTNING_ALPHA_SLOT_BOLT1],
		&parsed[LIGHTNING_ALPHA_SLOT_BOLT3]);

	for (int i = 0; i < LIGHTNING_ALPHA_SLOT_COUNT; ++i)
		r_lightning_alphas[i] = CLAMP(0.0f, parsed[i], 1.0f);
}

float R_LightningAlphaForModel(const qmodel_t *model)
{
	R_UpdateLightningAlphas();
	return r_lightning_alphas[R_LightningAlphaSlotForModel(model)];
}

/*
=============
R_LightningBeam_DeleteTexture // woods #beamspoly
=============
*/
void R_LightningBeam_DeleteTexture (void)
{
	r_lightningbeam_texture = NULL;
}

static gltexture_t *R_LightningBeam_BuiltinTexture(void)
{
        if (r_lightningbeam_texture)
                return r_lightningbeam_texture;

        byte data[64 * 64 * 4];
        for (int y = 0; y < 64; y++)
        {
                float vf = (float)y / 63.0f;
                float distance = (vf - 0.5f) * 2.0f;
                float falloff = expf(-distance * distance * 4.0f);

                for (int x = 0; x < 64; x++)
                {
                        float uf = (float)x / 63.0f;
                        float wave = 0.5f + 0.5f * sinf((uf * 6.2831853f) + cosf(vf * 9.4247779f));
                        float intensity = CLAMP(0.0f, falloff * (0.6f + 0.4f * wave), 1.0f);

			float brightness = CLAMP(0.0f, 0.5f + intensity * 0.5f, 1.0f);
			float r = brightness;
			float g = brightness;
			float b = brightness;
                        float a = intensity;

                        int idx = (y * 64 + x) * 4;
                        data[idx + 0] = (byte)(r * 255.0f);
                        data[idx + 1] = (byte)(g * 255.0f);
                        data[idx + 2] = (byte)(b * 255.0f);
                        data[idx + 3] = (byte)(a * 255.0f);
                }
        }

        r_lightningbeam_texture = TexMgr_LoadImage (NULL, "lightning_beam_builtin", 64, 64, SRC_RGBA, data, "", (src_offset_t)data, TEXPREF_PERSIST | TEXPREF_ALPHA | TEXPREF_LINEAR);
        return r_lightningbeam_texture;
}

static void R_Beam_DrawQuad(const vec3_t start, const vec3_t end, const vec3_t offset, float sStart, float sEnd)
{
        float base = floorf(sStart);
        float s0 = sStart - base;
        float s1 = sEnd - base;
        glBegin(GL_TRIANGLE_STRIP);
        glTexCoord2f(s0, 0.0f);
        glVertex3f(start[0] + offset[0], start[1] + offset[1], start[2] + offset[2]);
        glTexCoord2f(s0, 1.0f);
        glVertex3f(start[0] - offset[0], start[1] - offset[1], start[2] - offset[2]);
        glTexCoord2f(s1, 0.0f);
        glVertex3f(end[0] + offset[0], end[1] + offset[1], end[2] + offset[2]);
        glTexCoord2f(s1, 1.0f);
        glVertex3f(end[0] - offset[0], end[1] - offset[1], end[2] - offset[2]);
        glEnd();
}

static void R_DrawLightningBeamsPolygons(void)
{
	qboolean has_beam = false;

	if (cl_beams_polygons.value <= 0)
		return;
	if (!r_drawentities.value)
		return;

	if (!r_teleport_view && !r_powcam_drawing) // woods #powcam
		r_lightningbeam_scroll += host_frametime * 1.0f;
	if (r_lightningbeam_scroll > 1000.0f || r_lightningbeam_scroll < -1000.0f)
		r_lightningbeam_scroll = 0.0f;

	for (int i = 0; i < MAX_BEAMS; ++i)
	{
		beam_t *b = &cl_beams[i];
		if (b->model && b->endtime >= cl.time && b->lightning)
		{
			has_beam = true;
			break;
		}
	}
	if (!has_beam)
		return;

	gltexture_t *texture = R_LightningBeam_BuiltinTexture();
	if (!texture)
		return;

	float thickness = cl_beams_polygons.value * 0.5f;

	float repeat = 0.125f;

	float scroll = r_lightningbeam_scroll - floorf(r_lightningbeam_scroll);

	GL_DisableMultitexture();
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	glDepthMask(GL_FALSE);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	GL_Bind(texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	float cached_alpha = -1.0f;

	for (int i = 0; i < MAX_BEAMS; ++i)
	{
		beam_t *b = &cl_beams[i];
		if (!b->model)
			continue;
		if (b->endtime < cl.time)
			continue;
		if (!b->lightning)
			continue;

		float alpha = R_LightningAlphaForModel(b->model);
		if (alpha != cached_alpha)
		{
			glColor4f(1.0f, 1.0f, 1.0f, alpha);
			cached_alpha = alpha;
		}

		vec3_t start, end, beamdir, up, right, offset;
		CL_Beam_CalculatePositions(b, start, end);
		VectorSubtract(end, start, beamdir);
		float length = VectorNormalize(beamdir);
		if (length <= 0.01f)
			continue;

		VectorSubtract(r_refdef.vieworg, start, up);
		float proj = DotProduct(up, beamdir);
		VectorMA(up, -proj, beamdir, up);
		if (VectorNormalize(up) == 0)
		{
			if (fabsf(beamdir[2]) < 0.99f)
			{
				up[0] = 0;
				up[1] = 0;
				up[2] = 1;
			}
			else
			{
				up[0] = 1;
				up[1] = 0;
				up[2] = 0;
			}
			VectorMA(up, -DotProduct(up, beamdir), beamdir, up);
			VectorNormalize(up);
		}

		CrossProduct(beamdir, up, right);
		if (VectorNormalize(right) == 0)
			continue;

		CrossProduct(right, beamdir, up);
		VectorNormalize(up);

		float sStart = scroll;
		float sEnd = scroll + repeat * length;

		VectorScale(right, thickness, offset);
		R_Beam_DrawQuad(start, end, offset, sStart, sEnd);

		float diag = thickness * 0.70710678f;
		VectorScale(right, diag, offset);
		VectorMA(offset, diag, up, offset);
		R_Beam_DrawQuad(start, end, offset, sStart + 0.33f, sEnd + 0.33f);

		VectorScale(right, diag, offset);
		VectorMA(offset, -diag, up, offset);
		R_Beam_DrawQuad(start, end, offset, sStart + 0.66f, sEnd + 0.66f);
	}

	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_BLEND);
	glEnable(GL_CULL_FACE);
	glDepthMask(GL_TRUE);
	glColor3f(1, 1, 1);
}

/* Item respawn decals use FTE's circular fill convention. Timer data comes
 * from the server's //it messages; colors come from the loaded pickup skin. */
static GLuint itemtimer_program;
static qboolean itemtimer_shader_failed;
static GLint itemtimer_fogmode, itemtimer_opacity, itemtimer_held;

typedef struct
{
	vec3_t position;
	float texcoord[2];
} itemtimer_vertex_t;

typedef struct itemtimer_decal_s
{
	vec3_t origin, offset, mins, maxs;
	vec3_t brush_origin, brush_angles;
	qmodel_t *brush_model;
	int entnum;
	float scale;
	size_t numverts, capacity;
	itemtimer_vertex_t *verts;
} itemtimer_decal_t;

void R_ClearItemTimerDecal (struct itemtimer_s *timer)
{
	if (!timer->decal)
		return;
	free(timer->decal->verts);
	free(timer->decal);
	timer->decal = NULL;
}

void R_ItemTimersNewMap (void)
{
	struct itemtimer_s *timer;
	for (timer = cl.itemtimers; timer; timer = timer->next)
	{
		R_ClearItemTimerDecal(timer);
		timer->model_resolved = false;
	}
}

void R_ItemTimersShutdownGL (void)
{
	GL_DeleteProgramTracked(&itemtimer_program);
	itemtimer_shader_failed = false;
}

#ifdef PSET_SCRIPT
static qboolean R_ItemTimerCreateShader (void)
{
	const GLchar *vs =
		"#version 110\n"
		"varying vec2 tc; varying vec4 color; varying float depth;\n"
		"void main() {\n"
		" tc = gl_MultiTexCoord0.xy; color = gl_Color;\n"
		" gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n"
		" depth = gl_Position.w;\n"
		"}\n";
	const GLchar *fs =
		"#version 110\n"
		"uniform int FogMode; uniform float Opacity; uniform float Held;\n"
		"varying vec2 tc; varying vec4 color; varying float depth;\n"
		"void main() {\n"
		" float dist = length(tc);\n"
		" float edge = clamp(fwidth(dist), 0.005, 0.05);\n"
		" float ring = smoothstep(0.70-edge, 0.70+edge, dist) * (1.0 - smoothstep(1.0-edge, 1.0+edge, dist));\n"
		" float angle = (atan(-tc.y, tc.x) + 3.14159265) / 6.28318530;\n"
		" float arcEdge = clamp(fwidth(angle), 0.001, 0.02);\n"
		" float fill = 1.0 - smoothstep(color.a-arcEdge, color.a+arcEdge, angle);\n"
		" if (color.a <= 0.0) fill = 0.0;\n"
		" if (color.a >= 1.0) fill = 1.0;\n"
		/* Held mega: an inner pie that drains with the holder's rot. */
		" float disc = Held > 0.0 ? 1.0 - smoothstep(0.55-edge, 0.55+edge, dist) : 0.0;\n"
		" float held = 1.0 - smoothstep(Held-arcEdge, Held+arcEdge, angle);\n"
		" if (Held >= 1.0) held = 1.0;\n"
		" if (ring <= 0.0 && disc <= 0.0) discard;\n"
		" float alpha = max(ring * mix(0.225, 0.9, fill), disc * mix(0.1, 0.7, held)) * Opacity;\n"
		" float fog = 1.0;\n"
		" if (FogMode == 2) fog = (gl_Fog.end - depth) / (gl_Fog.end - gl_Fog.start);\n"
		" else if (FogMode == 3) fog = exp(-gl_Fog.density * depth);\n"
		" else if (FogMode == 1) fog = exp(-gl_Fog.density * gl_Fog.density * depth * depth);\n"
		" gl_FragColor = vec4(color.rgb, alpha * clamp(fog, 0.0, 1.0));\n"
		"}\n";
	if (itemtimer_program)
		return true;
	if (itemtimer_shader_failed || !gl_glsl_able)
		return false;
	itemtimer_program = GL_CreateProgram(vs, fs, 0, NULL);
	if (itemtimer_program)
	{
		itemtimer_fogmode = GL_GetUniformLocationFunc(itemtimer_program, "FogMode");
		itemtimer_opacity = GL_GetUniformLocationFunc(itemtimer_program, "Opacity");
		itemtimer_held = GL_GetUniformLocationFunc(itemtimer_program, "Held");
		if (itemtimer_fogmode >= 0 && itemtimer_opacity >= 0 && itemtimer_held >= 0)
			return true;
	}
	GL_DeleteProgramTracked(&itemtimer_program);
	itemtimer_shader_failed = true;
	return false;
}

static void R_ItemTimerColor (struct itemtimer_s *timer, vec3_t color)
{
	const char *name = timer->timername ? timer->timername : "";
	const char *modelname;
	qmodel_t *model = NULL;
	aliashdr_t *hdr;
	int skin = timer->skinnum, fallback_skin = 0, anim = (int)(cl.time * 10) & 3;
	int i;

	color[0] = color[1] = color[2] = 1;
	if (!q_strcasecmp(name, "ga") || !q_strcasecmp(name, "ya") || !q_strcasecmp(name, "ra"))
	{
		modelname = "progs/armor.mdl";
		fallback_skin = !q_strcasecmp(name, "ra") ? 2 : !q_strcasecmp(name, "ya") ? 1 : 0;
	}
	else if (!q_strcasecmp(name, "quad"))
		modelname = "progs/quaddama.mdl";
	else if (!q_strcasecmp(name, "pent"))
		modelname = "progs/invulner.mdl";
	else if (!q_strcasecmp(name, "ring") || !q_strcasecmp(name, "eyes"))
		modelname = "progs/invisibl.mdl";
	else
		return; // Weapons (and other pickups) always have white rings.

	/* Keep weapons white; use the supplied tint when a colored skin cannot
	 * be sampled (for example, a native compressed replacement). */
	VectorCopy(timer->rgb, color);
	if (timer->modelindex > 0 && timer->modelindex < MAX_MODELS)
		model = cl.model_precache[timer->modelindex];
	if (!timer->model_resolved && (!model || model->type != mod_alias))
	{
		/* Older servers can omit the owning entity. Use only models already
		 * precached for this map, including their external skin replacements. */
		model = NULL;
		for (i = 1; i < MAX_MODELS; i++)
			if (cl.model_precache[i] && !strcmp(cl.model_precache[i]->name, modelname))
			{
				model = cl.model_precache[i];
				timer->modelindex = i;
				break;
			}
		skin = timer->skinnum = fallback_skin;
	}
	timer->model_resolved = true;
	if (!model || model->type != mod_alias)
		return;
	if (!strcmp(model->name, "progs/armor.mdl"))
		skin = fallback_skin;
	/* Never reload an evicted model during a render pass: that may flush
	 * the alias cache while another renderer still holds pointers into it. */
	hdr = Cache_Check(&model->cache);
	if (!hdr)
		return;
	for (;;)
	{
		int skinnum = skin >= 0 && skin < hdr->numskins ? skin : 0;
		if (hdr->numskins > 0 &&
			(TexMgr_GetItemColor(hdr->textures[skinnum][anim].base, color) ||
			 TexMgr_GetItemColor(hdr->textures[skinnum][anim].luma, color)))
			return;
		if (!hdr->nextsurface)
			break;
		hdr = (aliashdr_t *)((byte *)hdr + hdr->nextsurface);
	}
}

/* Cache the clipped triangles. Moving brush supports invalidate the cache;
 * ordinary world floors require no further traces or BSP clipping. */
static void R_ItemTimerDecal (void *context, vec3_t *points, size_t numtris)
{
	itemtimer_decal_t *decal = context;
	size_t i;
	for (i = 0; i < numtris; i++, points += 3)
	{
		vec3_t a, b, normal;
		int v, c;
		VectorSubtract(points[1], points[0], a);
		VectorSubtract(points[2], points[0], b);
		CrossProduct(a, b, normal);
		if (normal[2] * normal[2] < 0.25f * DotProduct(normal, normal))
			continue;
		/* Bound memory for unusually fragmented map geometry. */
		if (decal->numverts + 3 > 4095)
			return;
		if (decal->numverts + 3 > decal->capacity)
		{
			size_t capacity = q_min((size_t)4095, q_max((size_t)96, decal->capacity * 2));
			itemtimer_vertex_t *verts = realloc(decal->verts, capacity * sizeof(*verts));
			if (!verts)
				return;
			decal->verts = verts;
			decal->capacity = capacity;
		}
		for (v = 0; v < 3; v++)
		{
			itemtimer_vertex_t *vert = &decal->verts[decal->numverts++];
			VectorAdd(points[v], decal->offset, vert->position);
			for (c = 0; c < 2; c++)
				vert->texcoord[c] = (vert->position[c] - decal->origin[c]) * decal->scale;
			for (c = 0; c < 3; c++)
			{
				decal->mins[c] = q_min(decal->mins[c], vert->position[c]);
				decal->maxs[c] = q_max(decal->maxs[c], vert->position[c]);
			}
		}
	}
}

static itemtimer_decal_t *R_ItemTimerGeometry (struct itemtimer_s *timer)
{
	itemtimer_decal_t *decal = timer->decal;
	vec3_t start, end, impact, normal, center;
	vec3_t down = {0, 0, -1}, right = {1, 0, 0}, up = {0, 1, 0};
	qmodel_t *model = cl.worldmodel;
	float diameter;

	if (decal && decal->entnum)
	{
		entity_t *ent = &cl.entities[decal->entnum];
		if (decal->entnum >= cl.num_entities || ent->model != decal->brush_model ||
			!VectorCompare(ent->origin, decal->brush_origin) || !VectorCompare(ent->angles, decal->brush_angles))
		{
			R_ClearItemTimerDecal(timer);
			decal = NULL;
		}
	}
	if (decal)
		return decal;
	decal = calloc(1, sizeof(*decal));
	if (!decal)
		return NULL;
	timer->decal = decal;
	/* FTE's wire field is named radius, but its projection and clipper
	 * both consume the full diameter. Preserve that protocol convention. */
	diameter = CLAMP(8.0f, timer->radius, 128.0f);
	VectorCopy(timer->origin, start);
	VectorCopy(timer->origin, end);
	start[2] += 8;
	end[2] -= 256;
	if (CL_TraceLine(start, end, impact, normal, &decal->entnum) >= 1 || normal[2] < 0.5f)
		return decal;
	VectorCopy(impact, decal->origin);
	VectorCopy(impact, decal->mins);
	VectorCopy(impact, decal->maxs);
	VectorCopy(impact, center);
	decal->scale = 2 / diameter;
	if (decal->entnum)
	{
		entity_t *ent = &cl.entities[decal->entnum];
		model = decal->brush_model = ent->model;
		VectorCopy(ent->origin, decal->brush_origin);
		VectorCopy(ent->angles, decal->brush_angles);
		/* CL_TraceLine does not support rotated brush collision. */
		if (!VectorCompare(ent->angles, vec3_origin))
			return decal;
		VectorCopy(ent->origin, decal->offset);
		VectorSubtract(impact, ent->origin, center);
	}
	/* Leave room for the shader's outer antialiasing feather. */
	Mod_ClipDecal(model, center, down, right, up, diameter * 1.1f,
		SURF_DRAWSKY | SURF_DRAWTURB, 0, R_ItemTimerDecal, decal);
	return decal;
}

static void R_DrawItemTimers (void)
{
	struct itemtimer_s *timer;
	const struct itemtimer_s *target = r_powcam_drawing ? SCR_PowcamRingTimer () : NULL;
	qboolean rings = ((int)scr_obsitems.value & OBSITEMS_RINGS) != 0;
	qboolean drawing = false;
	char mode[32];
	extern qboolean qeintermission, crxintermission;
	if ((!rings && !target) || !cl.itemtimers || !cl.worldmodel || skyroom_drawing ||
		(!cls.demoplayback && cl.notobserver) || cl.intermission || qeintermission || crxintermission ||
		(!strcmp(Info_GetKey(cl.serverinfo, "playmode", mode, sizeof(mode)), "match") && !cl.matchinp && cl.match_pause_time <= 0))
		return;

	for (timer = cl.itemtimers; timer; timer = timer->next)
	{
		vec3_t color;
		itemtimer_decal_t *decal;
		float percent, opacity;
		size_t v;
		// The cam marks its own spawn even with main-view rings disabled.
		if (timer->duration <= 0 || timer->duration == FLT_MAX || cl.time < timer->start ||
			(timer != target && (!rings || cl.time >= timer->end)))
			continue;
		decal = R_ItemTimerGeometry(timer);
		if (!decal || !decal->numverts || R_CullBox(decal->mins, decal->maxs))
			continue;
		if (!R_ItemTimerCreateShader())
			break;
		R_ItemTimerColor(timer, color);
		if (timer == target)
		{
			// Dark pickup skins disappear against the floor at inset size.
			float peak = q_max(color[0], q_max(color[1], color[2]));
			if (peak > 0 && peak < 0.85f)
				VectorScale(color, 0.85f / peak, color);
		}
		if (!drawing)
		{
			GL_DisableMultitexture();
			GL_UseProgramFunc(itemtimer_program);
			GL_Uniform1iFunc(itemtimer_fogmode, Fog_GetDensity() > 0 ? Fog_GetMode() + 1 : 0);
			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			glDepthMask(GL_FALSE);
			glDisable(GL_CULL_FACE);
			GL_PolygonOffset(OFFSET_DECAL);
			drawing = true;
		}
		percent = CLAMP(0.0, (cl.time - timer->start) / timer->duration, 1.0);
		opacity = CLAMP(0.0, (cl.time - timer->start) / 0.12, 1.0);
		if (timer != target)
			opacity *= CLAMP(0.0, (timer->end - cl.time) / 0.10, 1.0);
		GL_Uniform1fFunc(itemtimer_opacity, opacity);
		GL_Uniform1fFunc(itemtimer_held, timer->held_fraction);
		glColor4f(color[0], color[1], color[2], percent);
		glBegin(GL_TRIANGLES);
		for (v = 0; v < decal->numverts; v++)
		{
			glTexCoord2fv(decal->verts[v].texcoord);
			glVertex3fv(decal->verts[v].position);
		}
		glEnd();
	}
	if (drawing)
	{
		GL_PolygonOffset(OFFSET_NONE);
		GL_UseProgramFunc(0);
		if (gl_cull.value)
			glEnable(GL_CULL_FACE);
		else
			glDisable(GL_CULL_FACE);
		glDepthMask(GL_TRUE);
		glDisable(GL_BLEND);
		glColor4f(1, 1, 1, 1);
	}
}
#endif

static qboolean R_SelectRogueAliasModels (void)
{
	qboolean changed = false;
	int i;

	for (i = 0; i < cl_numvisedicts; ++i)
	{
		entity_t *ent = cl_visedicts[i];
		qmodel_t *model = ent->model;
		qmodel_t *replacement;
		if (!model || model->rogue_original || model->type != mod_alias || model->needload)
			continue;
		replacement = Mod_RogueMD5ForSkin (model, ent->skinnum);
		if (!!replacement != !!(ent->lerpflags & LERP_ROGUE_MD5))
		{
			// The previous pose and lighting sample came from a different mesh.
			ent->lerpflags ^= LERP_ROGUE_MD5;
			ent->lerpflags |= LERP_RESETANIM;
			ent->aliaslightcache.valid = false;
			ent->shadow_state = 0;
		}
		if (replacement)
		{
			ent->model = replacement;
			changed = true;
		}
	}
	return changed;
}

/*
================
R_RenderScene
================
*/
void R_RenderScene (void)
{
	qboolean rogue_models;
	currententity = &r_worldentity;
	R_SetupScene (); //johnfitz -- this does everything that should be done once per call to RenderScene
	if (!r_teleport_view && !skyroom_drawing && !r_powcam_drawing) // woods #powcam
		R_TeleportPrepare ();

	// Use one mesh for all passes of this view, including shadows and outlines.
	// Restore the precached model before returning to client or QuakeC code.
	rogue_models = rogue && R_SelectRogueAliasModels ();
	Fog_EnableGFog (); //johnfitz

	if (r_refdef.drawworld)
	{
		Sky_DrawSky (); //johnfitz
		R_DrawWorld ();
	}
	currententity = NULL;

	if (!r_teleport_view && !r_powcam_drawing) // woods #powcam
		S_ExtraUpdate (); // don't let sound get messed up if going slow

	if (r_refdef.drawworld)
		R_DrawShadows (); //johnfitz -- render entity shadows

	// Square particles are opaque: draw them with depth writes before any
	// blended surface, including liquid faces of brush entities that take the
	// nonalpha entity pass, so those surfaces blend over them.
	if (r_refdef.drawworld && !(r_teleport_view && r_telestyle_detail.value < 1))
		R_DrawParticles (true);

	r_stencil_defer_clear = !r_teleport_view && !skyroom_drawing;
	R_DrawEntitiesOnList (false); //johnfitz -- false means this is the pass for nonalpha entities
	r_stencil_defer_clear = false;

#ifdef PSET_SCRIPT
	if (r_refdef.drawworld && !(r_teleport_view && r_telestyle_detail.value < 2))
		R_DrawItemTimers ();
	// Decals on opaque surfaces go before water and translucent entities, so
	// those blend over the decals instead of the decals showing through them.
	if (r_refdef.drawworld && !(r_teleport_view && r_telestyle_detail.value < 1))
		PScript_DrawDecals ();
#endif

	// Translucent entities across the water surface from the camera go first, so
	// translucent water blends over them instead of them drawing over it. -- woods #alphasort
	if (r_alphasort.value && r_drawworld_cheatsafe)
	{
		r_alpha_waterside = ALPHA_WATERSIDE_ACROSS;
		R_DrawEntitiesOnList (true);
		r_alpha_waterside = ALPHA_WATERSIDE_SAME;
	}

	R_DrawWorld_Water (); //johnfitz -- drawn here since they might have transparency

	// r_alphasort only changes how R_DrawEntitiesOnList orders this pass -- woods #alphasort
	R_DrawEntitiesOnList (true); //johnfitz -- true means this is the pass for alpha entities
	r_alpha_waterside = ALPHA_WATERSIDE_ALL;
	R_DrawLightningBeamsPolygons();
	R_DrawCSQCPolygons();

	R_RenderDlights (); //triangle fan dlights -- johnfitz -- moved after water

	// Particles go after alpha entities -- woods #alphasort
	if (r_refdef.drawworld && !(r_teleport_view && r_telestyle_detail.value < 1))
	{
		R_DrawParticles (false);
#ifdef PSET_SCRIPT
		PScript_DrawParticles();
#endif
	}

	// Translucent weapons need a depth prepass to hide their internal surfaces.
	// Draw them after world transparency and particles, so that weapon depth
	// cannot reject background effects that should remain visible through them.
	if (r_drawentities.value && !r_teleport_view && !r_powcam_drawing) // woods #powcam
	{
		int i;
		// Scripted particles leave fixed-function fog off; the legacy alias path needs it.
		Fog_EnableGFog ();
		for (i = 0; i < cl_numvisedicts; ++i)
		{
			currententity = cl_visedicts[i];
			if ((currententity->eflags & EFLAGS_VIEWMODEL) && R_ShouldDrawEntity(currententity, true))
				R_DrawEntityModel(currententity, true);
		}
	}

	Fog_DisableGFog (); //johnfitz

	if (r_teleport_view || r_powcam_drawing) // woods #powcam -- debug and pointer overlays belong to the main view
		goto restore_models;

	if (gl_laserpoint.value)
		LaserSight (); // woods #laser

	R_ShowTris (); //johnfitz
	R_HullDebug_Draw ();

	TexturePointer_Think (); // woods #texturepointer

	R_ShowBoundingBoxes (); //johnfitz

	R_DrawTracers(); // woods #tracers

	TP_DrawLocsWithWirePoints(); // woods #locext
	LOC_ShowLocs(); // woods #locext

restore_models:
	if (rogue_models)
	{
		int i;
		for (i = 0; i < cl_numvisedicts; ++i)
		{
			entity_t *ent = cl_visedicts[i];
			if (ent->model && ent->model->rogue_original)
				ent->model = ent->model->rogue_original;
		}
	}
}

static GLuint r_warpscale_texture, r_warpscale_fbo;
static qboolean r_warpscale_fbo_failed, r_warpscale_blit_checked, r_warpscale_blit_ok;
static GLuint r_warpscale_blit_source;
static unsigned int r_warpscale_blit_gen;
static int r_warpscale_texture_width, r_warpscale_texture_height;
static GLuint r_warpscale_program;
static GLint r_warpscale_textureLoc = -1;
static GLint r_warpscale_paramsLoc = -1;
static GLint r_warpscale_aspectLoc = -1;
static qboolean r_warpscale_shader_failed;

/*
=============
R_WarpScaleView_CanTryWarp
=============
*/
static qboolean R_WarpScaleView_CanTryWarp (void)
{
	return gl_glsl_able && GL_UseProgramFunc && !r_warpscale_shader_failed;
}

/*
=============
R_WarpScaleView_DeleteTexture
=============
*/
void R_WarpScaleView_DeleteTexture (void)
{
	if (r_warpscale_fbo && GL_DeleteFramebuffersFunc)
		GL_DeleteFramebuffersFunc (1, &r_warpscale_fbo);
	r_warpscale_fbo = 0;
	r_warpscale_fbo_failed = r_warpscale_blit_checked = false;
	glDeleteTextures (1, &r_warpscale_texture);
	r_warpscale_texture = 0;
	r_warpscale_program = 0; // deleted in R_DeleteShaders
	r_warpscale_textureLoc = -1;
	r_warpscale_paramsLoc = -1;
	r_warpscale_aspectLoc = -1;
	r_warpscale_shader_failed = false;
	GL_ClearBindings ();
}

/*
=============
R_WarpScaleView_CreateShaders
=============
*/
static qboolean R_WarpScaleView_CreateShaders (void)
{
	const GLchar *vertSource = \
		"#version 110\n"
		"\n"
		"void main(void) {\n"
		"	gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0);\n"
		"	gl_TexCoord[0] = gl_MultiTexCoord0;\n"
		"}\n";

	const GLchar *fragSource = \
		"#version 110\n"
		"\n"
		"uniform sampler2D WarpScaleTexture;\n"
		"uniform vec4 WarpScale; // xy=UV scale z=warp amplitude w=time\n"
		"uniform float WarpAspect;\n"
		"\n"
		"void main(void) {\n"
		"	vec2 uv = gl_TexCoord[0].xy;\n"
		"	if (WarpScale.z > 0.0) {\n"
		"		float aspect = max(WarpAspect, 0.0001);\n"
		"		vec2 warp_amp = vec2(WarpScale.z, WarpScale.z * aspect);\n"
		"		uv = warp_amp + uv * (1.0 - 2.0 * warp_amp);\n"
		"		uv += warp_amp * sin(vec2(uv.y / aspect, uv.x) * (3.14159265 * 8.0) + WarpScale.w);\n"
		"	}\n"
		"	gl_FragColor = texture2D(WarpScaleTexture, uv * WarpScale.xy);\n"
		"}\n";

	GLuint program, tracked;
	GLint textureLoc, paramsLoc, aspectLoc;

	if (!R_WarpScaleView_CanTryWarp ())
		return false;

	program = GL_CreateProgram (vertSource, fragSource, 0, NULL);
	if (!program)
	{
		r_warpscale_shader_failed = true;
		return false;
	}

	tracked = program;
	textureLoc = GL_GetUniformLocation (&program, "WarpScaleTexture");
	paramsLoc = GL_GetUniformLocation (&program, "WarpScale");
	aspectLoc = GL_GetUniformLocation (&program, "WarpAspect");
	if (!program)
	{
		GL_DeleteProgramTracked (&tracked);
		r_warpscale_shader_failed = true;
		return false;
	}

	r_warpscale_program = program;
	r_warpscale_textureLoc = textureLoc;
	r_warpscale_paramsLoc = paramsLoc;
	r_warpscale_aspectLoc = aspectLoc;
	return true;
}

/*
=============
R_WarpScaleView_EnsureShader
=============
*/
static qboolean R_WarpScaleView_EnsureShader (void)
{
	if (!R_WarpScaleView_CanTryWarp ())
		return false;
	if (!r_warpscale_program)
		R_WarpScaleView_CreateShaders ();
	return r_warpscale_program != 0;
}

/*
=============
R_WaterWarpTime
=============
*/
static float R_WaterWarpTime (void)
{
	return (key_dest == key_menu || cl.paused) ? (float)realtime : cl.time;
}

static qboolean R_WarpScaleView_Blit (int x, int y, int width, int height)
{
	const GLuint read_fbo = gl_read_framebuffer, draw_fbo = gl_draw_framebuffer;
	qboolean complete = true;

	if (!GL_BlitFramebufferFunc || !gl_fbo_able || r_warpscale_fbo_failed || !r_warpscale_texture)
		return false;
	if (draw_fbo != r_warpscale_blit_source || r_warpscale_blit_gen != gl_fbo_delete_gen)
	{
		r_warpscale_blit_source = draw_fbo;
		r_warpscale_blit_gen = gl_fbo_delete_gen;
		r_warpscale_blit_checked = false;
	}
	if (r_warpscale_blit_checked && !r_warpscale_blit_ok)
		return false;
	if (!r_warpscale_fbo)
	{
		GL_GenFramebuffersFunc (1, &r_warpscale_fbo);
		if (!r_warpscale_fbo)
			return false;
		GL_BindFramebufferFunc (GL_DRAW_FRAMEBUFFER, r_warpscale_fbo);
		GL_FramebufferTexture2DFunc (GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r_warpscale_texture, 0);
		complete = GL_CheckFramebufferStatusFunc (GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	}
	else
		GL_BindFramebufferFunc (GL_DRAW_FRAMEBUFFER, r_warpscale_fbo);

	if (complete)
	{
		// Resolve only the view rectangle straight into the warp texture.
		if (read_fbo != draw_fbo)
			GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, draw_fbo);
		if (!r_warpscale_blit_checked)
			while (glGetError () != GL_NO_ERROR) {}
		glPushAttrib (GL_SCISSOR_BIT);
		glDisable (GL_SCISSOR_TEST);
		GL_BlitFramebufferFunc (x, y, x + width, y + height, 0, 0, width, height,
			GL_COLOR_BUFFER_BIT, GL_NEAREST);
		glPopAttrib ();
		if (!r_warpscale_blit_checked)
		{
			r_warpscale_blit_ok = glGetError () == GL_NO_ERROR;
			r_warpscale_blit_checked = true;
		}
		if (read_fbo != draw_fbo)
			GL_BindFramebufferFunc (GL_READ_FRAMEBUFFER, read_fbo);
	}
	GL_BindFramebufferFunc (GL_DRAW_FRAMEBUFFER, draw_fbo);
	if (!complete && r_warpscale_fbo)
	{
		GL_DeleteFramebuffersFunc (1, &r_warpscale_fbo);
		r_warpscale_fbo = 0;
	}
	r_warpscale_fbo_failed = !complete;
	return complete && r_warpscale_blit_ok;
}

/*
================
R_WarpScaleView

The r_scale cvar allows rendering the 3D view at 1/2, 1/3, or 1/4 resolution.
This function scales the reduced resolution 3D view back up to fill 
r_refdef.vrect. This is for emulating a low-resolution pixellated look,
or possibly as a perforance boost on slow graphics cards.
================
*/
void R_WarpScaleView (void)
{
	float smax, tmax;
	int scale;
	int srcx, srcy, srcw, srch;
	qboolean use_warp_shader;

	// copied from R_SetupGL()
	scale = CLAMP(1, (int)r_scale.value, 4);
	srcx = glx + r_refdef.vrect.x;
	srcy = gly + glheight - r_refdef.vrect.y - r_refdef.vrect.height;
	srcw = r_refdef.vrect.width / scale;
	srch = r_refdef.vrect.height / scale;

	if (!r_refdef.drawworld || (scale == 1 && !water_warp))
		return;

	use_warp_shader = water_warp && r_warpscale_program;
	if (water_warp && !use_warp_shader && scale == 1)
		return;

	// make sure texture unit 0 is selected
	GL_DisableMultitexture ();

	// create (if needed) and bind the render-to-texture texture
	if (!r_warpscale_texture)
	{
		glGenTextures (1, &r_warpscale_texture);

		r_warpscale_texture_width = 0;
		r_warpscale_texture_height = 0;
	}
	GL_BindTextureName (r_warpscale_texture);

	// resize render-to-texture texture if needed
	if (r_warpscale_texture_width < srcw
		|| r_warpscale_texture_height < srch)
	{
		r_warpscale_texture_width = srcw;
		r_warpscale_texture_height = srch;
		r_warpscale_blit_checked = false;

		if (!gl_texture_NPOT)
		{
			r_warpscale_texture_width = TexMgr_Pad(r_warpscale_texture_width);
			r_warpscale_texture_height = TexMgr_Pad(r_warpscale_texture_height);
		}

		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, r_warpscale_texture_width, r_warpscale_texture_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}

	if (!R_WarpScaleView_Blit (srcx, srcy, srcw, srch))
		GL_CopySceneToTexture (srcx, srcy, srcw, srch);

	// draw the texture back to the framebuffer
	glDisable (GL_ALPHA_TEST);
	glDisable (GL_DEPTH_TEST);
	glDisable (GL_CULL_FACE);
	glDisable (GL_BLEND);

	glViewport (srcx, srcy, r_refdef.vrect.width, r_refdef.vrect.height);

	glMatrixMode(GL_PROJECTION);
	glLoadIdentity ();
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity ();

	// correction factor if we lack NPOT textures, normally these are 1.0f
	smax = srcw/(float)r_warpscale_texture_width;
	tmax = srch/(float)r_warpscale_texture_height;

	if (use_warp_shader)
	{
		float aspect = (r_refdef.vrect.height > 0) ? r_refdef.vrect.width/(float)r_refdef.vrect.height : 1.0f;

		GL_UseProgramFunc (r_warpscale_program);
		GL_Uniform1iFunc (r_warpscale_textureLoc, 0);
		GL_Uniform4fFunc (r_warpscale_paramsLoc, smax, tmax, 1.0f/256.0f, R_WaterWarpTime ());
		GL_Uniform1fFunc (r_warpscale_aspectLoc, aspect);
	}

	glBegin (GL_QUADS);
	glTexCoord2f (0, 0);
	glVertex2f (-1, -1);
	glTexCoord2f (use_warp_shader ? 1.0f : smax, 0);
	glVertex2f (1, -1);
	glTexCoord2f (use_warp_shader ? 1.0f : smax, use_warp_shader ? 1.0f : tmax);
	glVertex2f (1, 1);
	glTexCoord2f (0, use_warp_shader ? 1.0f : tmax);
	glVertex2f (-1, 1);
	glEnd ();

	if (use_warp_shader)
		GL_UseProgramFunc (0);

}

static qboolean R_SkyroomWasVisible(void)
{
	qmodel_t *model = cl.worldmodel;
	texture_t *t;
	size_t i;
	extern cvar_t r_fastsky;
	if ((!skyroom_enabled && !r_refdef.csqc.skyroom_override) || r_fastsky.value == 1) // woods -- #fastsky2
		return false;
	for (i=0 ; i<model->numtextures ; i++)
	{
		t = model->textures[i];
		if (t && t->texturechains[chain_world] && t->texturechains[chain_world]->flags & SURF_DRAWSKY)
			return true;
	}
	return false;
}

/*
================
R_RenderView
================
*/
void R_RenderView (void)
{
	static qboolean skyroom_visible;
	double	time1, time2;

	r_view_matrices_valid = false;

	if (r_norefresh.value)
		return;

	if (r_refdef.drawworld && !cl.worldmodel)
		Sys_Error ("R_RenderView: NULL worldmodel");

	GL_EnsureGameShaders (); /* also covers CSQC scenes without a world */

	time1 = 0; /* avoid compiler warning */
	if (r_speeds.value)
	{
		glFinish ();
		time1 = Sys_DoubleTime ();

		//johnfitz -- rendering statistics
		rs_brushpolys = rs_aliaspolys = rs_skypolys =
		rs_dynamiclightmaps = rs_aliaspasses = rs_skypasses = rs_brushpasses = 0;
	}
	else if (gl_finish.value && (int)gl_finish.value != 2)
		glFinish ();

	if (lightmaps_latecached)
	{
		GL_BuildLightmaps ();
		GL_BuildBModelVertexBuffer ();
		lightmaps_latecached=false;
	}


	//Spike -- quickly draw the world from the skyroom camera's point of view.
	skyroom_drawn = false;
	if (r_refdef.drawworld && (skyroom_enabled || r_refdef.csqc.skyroom_override) && skyroom_visible)
	{
		vec3_t vieworg;
		vec3_t viewang;
		const float *spin = r_refdef.csqc.skyroom_override ? r_refdef.csqc.skyroom_spin : skyroom_orientation;
		VectorCopy(r_refdef.vieworg, vieworg);
		VectorCopy(r_refdef.viewangles, viewang);
		if (r_refdef.csqc.skyroom_override)
			VectorCopy(r_refdef.csqc.skyroom_origin, r_refdef.vieworg);
		else
			VectorMA(skyroom_origin, skyroom_origin[3], vieworg, r_refdef.vieworg);

		if (spin[3])
		{
			vec3_t axis, forward, up, rotated_forward, rotated_up;
			float ang = spin[3] * cl.time;
			VectorCopy(spin, axis);
			if (!VectorNormalize(axis))
				axis[2] = 1;
			AngleVectors(viewang, forward, NULL, up);
			RotatePointAroundVector(rotated_forward, axis, forward, ang);
			RotatePointAroundVector(rotated_up, axis, up, ang);
			VectorAngles(rotated_forward, rotated_up, r_refdef.viewangles);
		}

		skyroom_drawing = true;
		R_SetupView ();
		//note: sky boxes are generally considered an 'infinite' distance away such that you'd not see paralax.
		//that's my excuse for not handling r_stereo here, and I'm sticking to it.
		R_RenderScene ();

		VectorCopy(vieworg, r_refdef.vieworg);
		VectorCopy(viewang, r_refdef.viewangles);
		skyroom_drawn = true;	//disable glClear(GL_COLOR_BUFFER_BIT)
	}
	skyroom_drawing = false;
	//skyroom end

	R_SetupView (); //johnfitz -- this does everything that should be done once per frame

	//johnfitz -- stereo rendering -- full of hacky goodness
	if (r_stereo.value && !r_refdef.csqc.projection.orthographic)
	{
		float eyesep = CLAMP(-8.0f, r_stereo.value, 8.0f);
		float fdepth = CLAMP(32.0f, r_stereodepth.value, 1024.0f);

		AngleVectors (r_refdef.viewangles, vpn, vright, vup);

		//render left eye (red)
		r_stereo_colormask[0] = GL_TRUE; r_stereo_colormask[1] = GL_FALSE;
		r_stereo_colormask[2] = GL_FALSE; r_stereo_colormask[3] = GL_TRUE;
		glColorMask(1, 0, 0, 1);
		VectorMA (r_refdef.vieworg, -0.5f * eyesep, vright, r_refdef.vieworg);
		frustum_skew = 0.5 * eyesep * NEARCLIP / fdepth;
		srand((int) (cl.time * 1000)); //sync random stuff between eyes

		r_stereo_first_eye = true;
		R_RenderScene ();
		r_stereo_first_eye = false;

		//render right eye (cyan)
		glClear (GL_DEPTH_BUFFER_BIT);
		r_stereo_colormask[0] = GL_FALSE; r_stereo_colormask[1] = GL_TRUE;
		r_stereo_colormask[2] = GL_TRUE; r_stereo_colormask[3] = GL_TRUE;
		glColorMask(0, 1, 1, 1);
		VectorMA (r_refdef.vieworg, 1.0f * eyesep, vright, r_refdef.vieworg);
		frustum_skew = -frustum_skew;
		srand((int) (cl.time * 1000)); //sync random stuff between eyes

		R_RenderScene ();

		//restore
		r_stereo_colormask[0] = GL_TRUE; r_stereo_colormask[1] = GL_TRUE;
		r_stereo_colormask[2] = GL_TRUE; r_stereo_colormask[3] = GL_TRUE;
		glColorMask(1, 1, 1, 1);
		VectorMA (r_refdef.vieworg, -0.5f * eyesep, vright, r_refdef.vieworg);
		frustum_skew = 0.0f;
	}
	else
	{
		R_RenderScene ();
	}
	//johnfitz

	//Spike: flag whether the skyroom was actually visible, so we don't needlessly draw it when its not (1 frame's lag, hopefully not too noticable)
	if (r_refdef.drawworld)
	{
		extern cvar_t r_fastsky;
		if (r_viewleaf->contents == CONTENTS_SOLID || r_drawflat_cheatsafe || r_lightmap_cheatsafe || r_fastsky.value == 1) // woods -- #fastsky2
			skyroom_visible = false;	//don't do skyrooms when the view is in the void, for framerate reasons while debugging.
		else
			skyroom_visible = RSceneCache_HasSky() || R_SkyroomWasVisible();
		skyroom_drawn = false;
	}
	//skyroom end

	if (gl_motion_blur.value > 0.0f && !r_refdef.csqc.skip_motionblur && r_refdef.csqc.clearcolor >= 0) // woods #motionblur
	{
		R_RenderSceneBlur(gl_motion_blur.value);
	}

	R_WarpScaleView ();

	//johnfitz -- modified r_speeds output
	time2 = Sys_DoubleTime ();
	if (r_pos.value)
		Con_Printf ("x %i y %i z %i (pitch %i yaw %i roll %i)\n",
					(int)cl.entities[cl.viewentity].origin[0],
					(int)cl.entities[cl.viewentity].origin[1],
					(int)cl.entities[cl.viewentity].origin[2],
					(int)cl.viewangles[PITCH],
					(int)cl.viewangles[YAW],
					(int)cl.viewangles[ROLL]);
	else if (r_speeds.value == 2)
		Con_Printf ("%3i ms  %4i/%4i wpoly %4i/%4i epoly %3i lmap %4i/%4i sky %1.1f mtex\n",
					(int)((time2-time1)*1000),
					rs_brushpolys,
					rs_brushpasses,
					rs_aliaspolys,
					rs_aliaspasses,
					rs_dynamiclightmaps,
					rs_skypolys,
					rs_skypasses,
					TexMgr_FrameUsage ());
	else if (r_speeds.value)
		Con_Printf ("%3i ms  %4i wpoly %4i epoly %3i lmap\n",
					(int)((time2-time1)*1000),
					rs_brushpolys,
					rs_aliaspolys,
					rs_dynamiclightmaps);
	//johnfitz
}

/*
================
R_RenderPowcamView -- woods #powcam

Draws one extra view of the world into a small rectangle on top of the
finished main view (the observer powerup cam). It runs after V_RenderView,
renders like a subview (no viewmodel, no teleporter prepass, no second
particle step) and puts back every piece of view state that the 2D pass and
the next frame read, so the main view never sees it.

extra/numextra are entities drawn in this view only, e.g. the eyecam player
that CL_RelinkEntities leaves out of the first-person list.
================
*/
qboolean r_powcam_drawing;
float CalcFovy (float fov_x, float width, float height); // gl_screen.c

qboolean R_RenderPowcamView (const vec3_t origin, const vec3_t angles, float fov_x, const vrect_t *rect,
	entity_t **extra, int numextra)
{
	refdef_t saved_refdef;
	vec3_t saved_origin, saved_vpn, saved_vright, saved_vup;
	mleaf_t *saved_viewleaf, *saved_oldviewleaf;
	mat4_t saved_world, saved_projection;
	int saved_viewport[4];
	mplane_t saved_frustum[5];
	int saved_frustumplanes;
	float saved_fovx, saved_fovy, saved_scale, saved_blend[4];
	qboolean saved_water_warp, saved_matrices_valid;
	cshift_t saved_contents;
	qboolean saved_forceunderwater, drawn = false;
	static entity_t **saved_ents;
	static int saved_ents_max;
	int saved_numvisedicts, i, n;
	GLint scissor[4];

	if (!cl.worldmodel || !rect || rect->width < 8 || rect->height < 8 || !cl_visedicts)
		return false;

	if (saved_ents_max < cl_maxvisedicts)
	{
		entity_t **grown = (entity_t **) realloc (saved_ents, cl_maxvisedicts * sizeof(*saved_ents));
		if (!grown)
			return false;
		saved_ents = grown;
		saved_ents_max = cl_maxvisedicts;
	}

	saved_refdef = r_refdef;
	VectorCopy (r_origin, saved_origin);
	VectorCopy (vpn, saved_vpn);
	VectorCopy (vright, saved_vright);
	VectorCopy (vup, saved_vup);
	saved_viewleaf = r_viewleaf;
	saved_oldviewleaf = r_oldviewleaf;
	memcpy (saved_world, r_world_matrix, sizeof(saved_world));
	memcpy (saved_projection, r_projection_matrix, sizeof(saved_projection));
	memcpy (saved_viewport, r_viewport, sizeof(saved_viewport));
	memcpy (saved_frustum, frustum, sizeof(saved_frustum));
	saved_frustumplanes = r_frustumplanes;
	saved_fovx = r_fovx;
	saved_fovy = r_fovy;
	saved_water_warp = water_warp;
	saved_matrices_valid = r_view_matrices_valid;
	saved_contents = cl.cshifts[CSHIFT_CONTENTS];
	memcpy (saved_blend, v_blend, sizeof(saved_blend));
	saved_scale = r_scale.value;
	saved_forceunderwater = cl.forceunderwater;

	// The cam keeps the main view's entities, minus the first-person weapon,
	// plus the entities that only this view should show.
	saved_numvisedicts = cl_numvisedicts;
	memcpy (saved_ents, cl_visedicts, saved_numvisedicts * sizeof(*saved_ents));
	for (i = n = 0; i < saved_numvisedicts; i++)
	{
		entity_t *e = saved_ents[i];
		if (e == &cl.viewent || (e->eflags & EFLAGS_VIEWMODEL))
			continue;
		cl_visedicts[n++] = e;
	}
	for (i = 0; i < numextra && n < cl_maxvisedicts; i++)
	{
		int j;
		for (j = 0; j < n && cl_visedicts[j] != extra[i]; j++)
			;
		if (j == n)
			cl_visedicts[n++] = extra[i];
	}
	cl_numvisedicts = n;

	r_refdef.vrect = *rect;
	VectorCopy (origin, r_refdef.vieworg);
	VectorCopy (angles, r_refdef.viewangles);
	r_refdef.fov_x = CLAMP(10.0f, fov_x, 170.0f);
	r_refdef.fov_y = CalcFovy (r_refdef.fov_x, rect->width, rect->height);
	r_refdef.drawworld = true;
	memset (&r_refdef.csqc, 0, sizeof(r_refdef.csqc));
	r_refdef.csqc.clearcolor = 1;			// clear only this rectangle
	r_refdef.csqc.skip_motionblur = true;
	r_refdef.csqc.viewentity_override = true;	// hide nobody: the player we follow belongs in the cam
	r_refdef.csqc.viewentity = 0;

	// r_scale and the warp shader post-process a view through R_WarpScaleView,
	// which a subview skips, so draw the cam at full resolution without them.
	r_scale.value = 1;
	cl.forceunderwater = false;	// the server's underwater look is for the player's own view

	// Keep every clear and draw inside the cam and the main view, including
	// glClear in R_Clear, so a cam sliding off the top never covers the border.
	{
		const vrect_t *view = &saved_refdef.vrect;
		int left = q_max (rect->x, view->x);
		int right = q_min (rect->x + rect->width, view->x + view->width);
		int top = q_max (rect->y, view->y);
		int bottom = q_min (rect->y + rect->height, view->y + view->height);
		scissor[0] = glx + left;
		scissor[1] = gly + glheight - bottom;
		scissor[2] = right - left;
		scissor[3] = bottom - top;
	}
	if (scissor[2] > 0 && scissor[3] > 0)
	{
		r_csqc_scissor_active = true;	// passes that disable the scissor put this box back
		memcpy (r_csqc_scissor_box, scissor, sizeof(r_csqc_scissor_box));
		glEnable (GL_SCISSOR_TEST);
		glScissor (scissor[0], scissor[1], scissor[2], scissor[3]);

		r_powcam_drawing = true;
		r_view_matrices_valid = false;
		R_SetupView ();
		water_warp = false;
		R_RenderScene ();
		r_powcam_drawing = false;
		drawn = true;

		glDisable (GL_SCISSOR_TEST);
		r_csqc_scissor_active = false;
	}

	r_scale.value = saved_scale;
	cl.forceunderwater = saved_forceunderwater;
	cl_numvisedicts = saved_numvisedicts;
	memcpy (cl_visedicts, saved_ents, saved_numvisedicts * sizeof(*saved_ents));

	r_refdef = saved_refdef;
	VectorCopy (saved_origin, r_origin);
	VectorCopy (saved_vpn, vpn);
	VectorCopy (saved_vright, vright);
	VectorCopy (saved_vup, vup);
	r_viewleaf = saved_viewleaf;
	r_oldviewleaf = saved_oldviewleaf;
	memcpy (r_world_matrix, saved_world, sizeof(saved_world));
	memcpy (r_projection_matrix, saved_projection, sizeof(saved_projection));
	memcpy (r_viewport, saved_viewport, sizeof(saved_viewport));
	memcpy (frustum, saved_frustum, sizeof(saved_frustum));
	r_frustumplanes = saved_frustumplanes;
	r_fovx = saved_fovx;
	r_fovy = saved_fovy;
	water_warp = saved_water_warp;
	r_view_matrices_valid = saved_matrices_valid;
	cl.cshifts[CSHIFT_CONTENTS] = saved_contents;
	memcpy (v_blend, saved_blend, sizeof(saved_blend));
	return drawn;
}
