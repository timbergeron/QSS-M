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
// gl_vidsdl.c -- SDL GL vid component

#include "quakedef.h"
#include "q_ctype.h"
#include "cfgfile.h"
#include "bgmusic.h"
#include "resource.h"
#include <SDL3/SDL.h>

//ericw -- for putting the driver into multithreaded mode
#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/graphics/IOGraphicsTypes.h>
#include <OpenGL/OpenGL.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <shellscalingapi.h>
#endif

#if defined(__linux__) && !defined(__ANDROID__)
#include "sysinfo_linux.h"
#endif

#define MAX_MODE_LIST	600 //johnfitz -- was 30
#define MAX_BPPS_LIST	5
#define MAX_RATES_LIST	MAX_MODE_LIST // retain every refresh rate in modelist
#define WARP_WIDTH		320
#define WARP_HEIGHT		200

#define DEFAULT_REFRESHRATE	60

typedef struct {
	int			width;
	int			height;
	int			refreshrate;
	int			bpp;
} vmode_t;

typedef enum {
	DISPLAYMODE_WINDOWED,
	DISPLAYMODE_FULLSCREEN,
	DISPLAYMODE_EXCLUSIVE,
	DISPLAYMODE_BORDERLESS,
	DISPLAYMODE_COUNT
} windowmode_t;

typedef struct {
	vmode_t mode;
	windowmode_t display;
} vid_mode_settings_t;

static const char *gl_vendor;
static const char *gl_renderer;
static const char *gl_version;
static int gl_version_major;
static int gl_version_minor;
static const char *gl_extensions;

qboolean gl_texture_s3tc, gl_texture_rgtc, gl_texture_bptc, gl_texture_etc2, gl_texture_astc, gl_texture_e5bgr9;

static vmode_t	modelist[MAX_MODE_LIST];
static int		nummodes;

typedef struct {
	int			native_width;
	int			native_height;
	int			desktop_width;
	int			desktop_height;
	int			max_refreshrate;
} vid_display_info_t;

static vid_display_info_t vid_display_info;

static qboolean	vid_initialized = false;

static SDL_Cursor	*vid_cursor;
static SDL_Cursor	*custom_cursor; // woods #customcursor
static SDL_Cursor	*menu_text_cursor;
static qboolean		menu_text_cursor_custom = false;
static SDL_Window	*draw_context;
static SDL_GLContext	gl_context;

static qboolean	vid_locked = false; //johnfitz
static qboolean	vid_changed = false;
static qboolean vid_vsync_pending;
static qboolean vid_vsync_applied;
static qboolean	game_shaders_pending;

static void VID_Menu_Init (void); //johnfitz
static void VID_EnsureModelist (void);
static void VID_Menu_f (void); //johnfitz
static void VID_Menu_Apply_f (void);
static void VID_MenuDraw (void);
static void VID_MenuKey (int key);
static void VID_MenuMouse(int cx, int cy); // woods #mousemenu

static void ClearAllStates (void);
static void GL_Init (void);
static void GL_CheckSwapControl (void);
static void GL_SetupState (void); //johnfitz

void FXAA_Shutdown(void); // woods #fxaa

#if defined(_WIN32)
static void EnableDarkModeForSDLWindow(SDL_Window *window); // woods #darkmode
#endif

viddef_t	vid;				// global video state
modestate_t	modestate = MS_UNINIT;
qboolean	scr_skipupdate;

qboolean gl_mtexable = false;
qboolean gl_packed_pixels = false;
qboolean gl_texture_env_combine = false; //johnfitz
qboolean gl_texture_env_add = false; //johnfitz
qboolean gl_swap_control = false; //johnfitz
qboolean gl_anisotropy_able = false; //johnfitz
float gl_max_anisotropy; //johnfitz
qboolean gl_texture_NPOT = false; //ericw
qboolean gl_vbo_able = false; //ericw
qboolean gl_pbo_able = false;
qboolean gl_glsl_able = false; //ericw
GLint gl_max_texture_units = 0; //ericw
GLint gl_max_texture_image_units = 0;
qboolean gl_glsl_gamma_able = false; //ericw
qboolean gl_glsl_alias_able = false; //ericw
qboolean gl_glsl_water_able = false; //Spoike
qboolean gl_bmodel_instancing_able = false;
qboolean gl_occlusion_able = false; // teleporter views skip hidden planes
GLenum gl_occlusion_target = GL_SAMPLES_PASSED;
qboolean gl_fbo_arb = false; // core/ARB framebuffer attachment queries
qboolean gl_fbo_able = false; // woods #fxaa FXAA framebuffer support
qboolean gl_msaa_able = false;
int gl_stencilbits;
GLint gl_hardware_maxsize;

PFNGLMULTITEXCOORD2FARBPROC GL_MTexCoord2fFunc = NULL; //johnfitz
PFNGLACTIVETEXTUREARBPROC GL_SelectTextureFunc = NULL; //johnfitz
PFNGLCLIENTACTIVETEXTUREARBPROC GL_ClientActiveTextureFunc = NULL; //ericw
PFNGLBINDBUFFERARBPROC GL_BindBufferFunc = NULL; //ericw
PFNGLBUFFERDATAARBPROC GL_BufferDataFunc = NULL; //ericw
PFNGLBUFFERSUBDATAARBPROC GL_BufferSubDataFunc = NULL; //ericw
PFNGLDELETEBUFFERSARBPROC GL_DeleteBuffersFunc = NULL; //ericw
PFNGLFENCESYNCPROC GL_FenceSyncFunc;
PFNGLCLIENTWAITSYNCPROC GL_ClientWaitSyncFunc;
PFNGLDELETESYNCPROC GL_DeleteSyncFunc;
PFNGLGENBUFFERSARBPROC GL_GenBuffersFunc = NULL; //ericw
PFNGLMAPBUFFERARBPROC	GL_MapBufferFunc		= NULL; //spike
PFNGLUNMAPBUFFERARBPROC	GL_UnmapBufferFunc		= NULL; //spike
PFNGLMAPBUFFERRANGEPROC	GL_MapBufferRangeFunc	= NULL;	//spike
PFNGLBUFFERSTORAGEPROC	GL_BufferStorageFunc	= NULL;	//spike

QS_PFNGLCREATESHADERPROC GL_CreateShaderFunc = NULL; //ericw
QS_PFNGLDELETESHADERPROC GL_DeleteShaderFunc = NULL; //ericw
QS_PFNGLDELETEPROGRAMPROC GL_DeleteProgramFunc = NULL; //ericw
QS_PFNGLSHADERSOURCEPROC GL_ShaderSourceFunc = NULL; //ericw
QS_PFNGLCOMPILESHADERPROC GL_CompileShaderFunc = NULL; //ericw
QS_PFNGLGETSHADERIVPROC GL_GetShaderivFunc = NULL; //ericw
QS_PFNGLGETSHADERINFOLOGPROC GL_GetShaderInfoLogFunc = NULL; //ericw
QS_PFNGLGETPROGRAMIVPROC GL_GetProgramivFunc = NULL; //ericw
QS_PFNGLGETPROGRAMINFOLOGPROC GL_GetProgramInfoLogFunc = NULL; //ericw
QS_PFNGLCREATEPROGRAMPROC GL_CreateProgramFunc = NULL; //ericw
QS_PFNGLATTACHSHADERPROC GL_AttachShaderFunc = NULL; //ericw
QS_PFNGLLINKPROGRAMPROC GL_LinkProgramFunc = NULL; //ericw
QS_PFNGLBINDATTRIBLOCATIONFUNC GL_BindAttribLocationFunc = NULL; //ericw
QS_PFNGLUSEPROGRAMPROC GL_UseProgramFunc = NULL; //ericw
QS_PFNGLGETATTRIBLOCATIONPROC GL_GetAttribLocationFunc = NULL; //ericw
QS_PFNGLVERTEXATTRIBPOINTERPROC GL_VertexAttribPointerFunc = NULL; //ericw
QS_PFNGLENABLEVERTEXATTRIBARRAYPROC GL_EnableVertexAttribArrayFunc = NULL; //ericw
QS_PFNGLDISABLEVERTEXATTRIBARRAYPROC GL_DisableVertexAttribArrayFunc = NULL; //ericw
QS_PFNGLVERTEXATTRIBDIVISORPROC GL_VertexAttribDivisorFunc = NULL; // brush instancing
QS_PFNGLGETUNIFORMLOCATIONPROC GL_GetUniformLocationFunc = NULL; //ericw
QS_PFNGLUNIFORM1IPROC GL_Uniform1iFunc = NULL; //ericw
QS_PFNGLUNIFORM1FPROC GL_Uniform1fFunc = NULL; //ericw
QS_PFNGLUNIFORM2FPROC GL_Uniform2fFunc = NULL; // woods #fxaa
QS_PFNGLUNIFORM3FPROC GL_Uniform3fFunc = NULL; //ericw
QS_PFNGLUNIFORM4FPROC GL_Uniform4fFunc = NULL; //ericw
QS_PFNGLUNIFORM4FVPROC GL_Uniform4fvFunc = NULL; //spike (for iqms)
QS_PFNGLUNIFORM1IVPROC GL_Uniform1ivFunc = NULL; // woods #caustics
QS_PFNGLDRAWELEMENTSINSTANCEDPROC GL_DrawElementsInstancedFunc = NULL; // brush instancing
QS_PFNGLMULTIDRAWELEMENTSPROC GL_MultiDrawElementsFunc = NULL;
QS_PFNGLDRAWELEMENTSINSTANCEDBASEINSTANCEPROC GL_DrawElementsInstancedBaseInstanceFunc = NULL;
QS_PFNGLGENQUERIESPROC GL_GenQueriesFunc = NULL; // occlusion queries
QS_PFNGLDELETEQUERIESPROC GL_DeleteQueriesFunc = NULL;
QS_PFNGLBEGINQUERYPROC GL_BeginQueryFunc = NULL;
QS_PFNGLENDQUERYPROC GL_EndQueryFunc = NULL;
QS_PFNGLGETQUERYOBJECTUIVPROC GL_GetQueryObjectuivFunc = NULL;

// woods #fxaa Framebuffer functions for FXAA
PFNGLGENFRAMEBUFFERSPROC GL_GenFramebuffersFunc = NULL;
PFNGLBINDFRAMEBUFFERPROC GL_BindFramebufferFunc = NULL;
PFNGLFRAMEBUFFERTEXTURE2DPROC GL_FramebufferTexture2DFunc = NULL;
PFNGLCHECKFRAMEBUFFERSTATUSPROC GL_CheckFramebufferStatusFunc = NULL;
PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC GL_GetFramebufferAttachmentParameterivFunc = NULL;
PFNGLDELETEFRAMEBUFFERSPROC GL_DeleteFramebuffersFunc = NULL;
PFNGLGENRENDERBUFFERSPROC GL_GenRenderbuffersFunc = NULL;
PFNGLBINDRENDERBUFFERPROC GL_BindRenderbufferFunc = NULL;
PFNGLRENDERBUFFERSTORAGEPROC GL_RenderbufferStorageFunc = NULL;
PFNGLFRAMEBUFFERRENDERBUFFERPROC GL_FramebufferRenderbufferFunc = NULL;
PFNGLDELETERENDERBUFFERSPROC GL_DeleteRenderbuffersFunc = NULL;
PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC GL_RenderbufferStorageMultisampleFunc = NULL;
PFNGLGETRENDERBUFFERPARAMETERIVPROC GL_GetRenderbufferParameterivFunc = NULL;
PFNGLBLITFRAMEBUFFERPROC GL_BlitFramebufferFunc = NULL;

// All engine FBO binds use these entry points. GL also unbinds deleted
// objects, so track deletion as well as explicit changes.
GLuint gl_read_framebuffer, gl_draw_framebuffer, gl_renderbuffer;
unsigned int gl_fbo_delete_gen;
static PFNGLBINDFRAMEBUFFERPROC gl_bind_framebuffer;
static PFNGLDELETEFRAMEBUFFERSPROC gl_delete_framebuffers;
static PFNGLBINDRENDERBUFFERPROC gl_bind_renderbuffer;
static PFNGLDELETERENDERBUFFERSPROC gl_delete_renderbuffers;

static void GLAPIENTRY GL_TrackBindFramebuffer (GLenum target, GLuint name)
{
	gl_bind_framebuffer (target, name);
	if (target != GL_DRAW_FRAMEBUFFER)
		gl_read_framebuffer = name;
	if (target != GL_READ_FRAMEBUFFER)
		gl_draw_framebuffer = name;
}

static void GLAPIENTRY GL_TrackDeleteFramebuffers (GLsizei count, const GLuint *names)
{
	GLsizei i;

	gl_delete_framebuffers (count, names);
	if (count > 0)
		gl_fbo_delete_gen++;
	for (i = 0; i < count; i++)
	{
		if (gl_read_framebuffer == names[i])
			gl_read_framebuffer = 0;
		if (gl_draw_framebuffer == names[i])
			gl_draw_framebuffer = 0;
	}
}

static void GLAPIENTRY GL_TrackBindRenderbuffer (GLenum target, GLuint name)
{
	gl_bind_renderbuffer (target, name);
	gl_renderbuffer = name;
}

static void GLAPIENTRY GL_TrackDeleteRenderbuffers (GLsizei count, const GLuint *names)
{
	GLsizei i;

	gl_delete_renderbuffers (count, names);
	for (i = 0; i < count; i++)
		if (gl_renderbuffer == names[i])
			gl_renderbuffer = 0;
}


PFNGLBLENDFUNCSEPARATEPROC GL_BlendFuncSeparateFunc = NULL; // woods #fxaa Blend function pointer for FXAA transparency fix  

// // woods #fxaa quality presets
typedef struct {
    float subpix;
    float edge;
} fxaa_quality_t;

QS_PFNGLCOMPRESSEDTEXIMAGE2DPROC GL_CompressedTexImage2D = NULL;	//spike

QS_PFNGENERATEMIPMAP GL_GenerateMipmap = NULL;

//====================================

//johnfitz -- new cvars
static cvar_t	vid_fullscreen = {"vid_fullscreen", "0", CVAR_ARCHIVE};	// QuakeSpasm, was "1"
static cvar_t	vid_width = {"vid_width", "800", CVAR_ARCHIVE};		// QuakeSpasm, was 640
static cvar_t	vid_height = {"vid_height", "600", CVAR_ARCHIVE};	// QuakeSpasm, was 480
static cvar_t	vid_bpp = {"vid_bpp", "16", CVAR_ARCHIVE};
static cvar_t	vid_refreshrate = {"vid_refreshrate", "60", CVAR_ARCHIVE};
static cvar_t	vid_vsync = {"vid_vsync", "0", CVAR_ARCHIVE};
cvar_t	vid_fsaa = {"vid_fsaa", "0", CVAR_ARCHIVE}; // QuakeSpasm -- woods remove static
cvar_t	vid_fxaa = {"vid_fxaa", "0", CVAR_ARCHIVE}; // // woods #fxaa anti-aliasing (0=off, 1=low, 2=medium, 3=high)
static cvar_t	vid_desktopfullscreen = {"vid_desktopfullscreen", "1", CVAR_ARCHIVE}; // QuakeSpasm
static cvar_t	vid_borderless = {"vid_borderless", "0", CVAR_ARCHIVE}; // QuakeSpasm
cvar_t		vid_saveresize = {"vid_saveresize", "1", CVAR_ARCHIVE}; // github.com/andrei-drexler/ironwail (Enable resizing)
extern cvar_t	scr_customcursor; // woods #customcursor (defined in gl_screen.c)
//johnfitz

cvar_t		vid_gamma = {"gamma", "1", CVAR_ARCHIVE}; //johnfitz -- moved here from view.c
cvar_t		vid_contrast = {"contrast", "1", CVAR_ARCHIVE}; //QuakeSpasm, MarkV

//==========================================================================
//
//  HARDWARE GAMMA -- johnfitz
//
//==========================================================================

#if defined(__APPLE__)
#define	USE_GAMMA_RAMPS			1
#define	VID_PREFER_HARDWARE_GAMMA	1
#else
#define	USE_GAMMA_RAMPS			0
#define	VID_PREFER_HARDWARE_GAMMA	0
#endif

#if USE_GAMMA_RAMPS
static unsigned short vid_gamma_red[256];
static unsigned short vid_gamma_green[256];
static unsigned short vid_gamma_blue[256];

static qboolean VID_Gamma_ProbeNative (void);
static qboolean VID_Gamma_SetNative (void);
static void VID_Gamma_RestoreNative (void);
#endif

static qboolean	gammaworks = false;	// whether hw-gamma works
static int fsaa_obtained; // samples applied by the scene renderer
static int vid_depthbits;
static int vid_startup_fsaa = -1;

static qboolean VID_GLSLGammaAllowed (void)
{
	return gl_glsl_able && !COM_CheckParm("-noglslgamma");
}

static qboolean VID_PreferHardwareGamma (void)
{
#if VID_PREFER_HARDWARE_GAMMA
	// Without an FBO the GLSL gamma pass must copy the default framebuffer,
	// which stalls Apple's GL and costs a large chunk of the frame.  With one
	// the pass is effectively free, so only fall back to hardware ramps when
	// the scene FBO is unavailable. MSAA resolves into that FBO as well.
	if (COM_CheckParm("-glslgamma"))
		return false;
	if (COM_CheckParm("-hwgamma"))
		return true;
	return !gl_fbo_able || !gl_texture_NPOT;
#else
	return false;
#endif
}

static void VID_Gamma_Apply (void);

/*
================
VID_Gamma_SetGamma -- apply gamma correction
================
*/
static void VID_Gamma_SetGamma (void)
{
	if (gl_glsl_gamma_able)
		return;

	if (draw_context && gammaworks)
	{
# if USE_GAMMA_RAMPS
		// As SDL2 did, only the focused window owns the display's ramp;
		// VID_Gamma_Reapply sets it again when focus returns.
		if (!(SDL_GetWindowFlags (draw_context) & SDL_WINDOW_INPUT_FOCUS))
			return;
		if (!VID_Gamma_SetNative ())
			Con_Printf ("VID_Gamma_SetGamma: could not set the display transfer table\n");
# endif
	}
}

/*
================
VID_Gamma_Restore -- restore system gamma
================
*/
static void VID_Gamma_Restore (void)
{
# if USE_GAMMA_RAMPS
	// needs no window: the saved table belongs to a display
	VID_Gamma_RestoreNative ();
# endif
}

/*
================
VID_Gamma_Shutdown -- called on exit
================
*/
static void VID_Gamma_Shutdown (void)
{
	VID_Gamma_Restore ();
}

/*
================
VID_Gamma_f -- callback when the cvar changes
================
*/
static void VID_Gamma_f (cvar_t *var)
{
	if (gl_glsl_gamma_able)
		return;

#if USE_GAMMA_RAMPS
	int i;

	for (i = 0; i < 256; i++)
	{
		vid_gamma_red[i] =
			CLAMP(0, (int) ((255 * pow((i + 0.5)/255.5, vid_gamma.value) + 0.5) * vid_contrast.value), 255) << 8;
		vid_gamma_green[i] = vid_gamma_red[i];
		vid_gamma_blue[i] = vid_gamma_red[i];
	}
#endif
	VID_Gamma_SetGamma ();
}

static double vid_gamma_burst_deadline;	// monitor rapidly until this time
static double vid_gamma_burst_next;

#ifdef __APPLE__
static CGDirectDisplayID vid_cg_display = kCGNullDirectDisplay;
static SDL_DisplayID vid_cg_display_id = 0;

/* SDL's Cocoa backend exposes these same CoreGraphics bounds publicly. */
static qboolean VID_CocoaDisplayBoundsMatch (CGDirectDisplayID display, const SDL_Rect *bounds)
{
	CGRect display_bounds = CGDisplayBounds (display);

	return (int)display_bounds.origin.x == bounds->x &&
		(int)display_bounds.origin.y == bounds->y &&
		(int)display_bounds.size.width == bounds->w &&
		(int)display_bounds.size.height == bounds->h;
}

/*
================
VID_GetCocoaDisplay

Resolve SDL's display by its CoreGraphics bounds so the lookup does not
depend on the ordering or filtering of either display list. Revalidate
the cached ID to handle window moves and hot-plugging.
================
*/
static qboolean VID_GetCocoaDisplay (CGDirectDisplayID *display)
{
	CGDirectDisplayID *displays;
	CGDisplayCount count, i;
	CGError error;
	SDL_Rect bounds;
	const char *driver;
	SDL_DisplayID display_id;

	if (!display || !draw_context)
		return false;

	driver = SDL_GetCurrentVideoDriver ();
	if (!driver || strcmp (driver, "cocoa"))
		return false;

	display_id = SDL_GetDisplayForWindow (draw_context);
	if (!display_id || !SDL_GetDisplayBounds (display_id, &bounds))
		return false;

	if (display_id == vid_cg_display_id &&
		vid_cg_display != kCGNullDirectDisplay &&
		CGDisplayIsOnline (vid_cg_display) &&
		VID_CocoaDisplayBoundsMatch (vid_cg_display, &bounds))
	{
		*display = vid_cg_display;
		return true;
	}

	vid_cg_display = kCGNullDirectDisplay;
	vid_cg_display_id = 0;

	error = CGGetOnlineDisplayList (0, NULL, &count);
	if (error != kCGErrorSuccess || !count)
		return false;

	displays = (CGDirectDisplayID *)SDL_malloc ((size_t)count * sizeof(*displays));
	if (!displays)
		return false;

	error = CGGetOnlineDisplayList (count, displays, &count);
	if (error == kCGErrorSuccess)
	{
		for (i = 0; i < count; i++)
		{
			// SDL omits the secondary members of a mirrored display set.
			if (CGDisplayMirrorsDisplay (displays[i]) != kCGNullDirectDisplay)
				continue;
			if (VID_CocoaDisplayBoundsMatch (displays[i], &bounds))
			{
				vid_cg_display = displays[i];
				vid_cg_display_id = display_id;
				*display = displays[i];
				break;
			}
		}
	}
	SDL_free (displays);

	return vid_cg_display != kCGNullDirectDisplay;
}

#endif

#if defined(__APPLE__) && USE_GAMMA_RAMPS
#define VID_GAMMA_BURST_INTERVAL	0.05
#define VID_GAMMA_IDLE_INTERVAL		0.25

static int vid_gamma_mismatch_streak;
static double vid_gamma_last_mismatch;

static CGGammaValue VID_Gamma_ExpectedSample (const unsigned short *ramp,
	uint32_t sample, uint32_t sample_count)
{
	CGGammaValue position, fraction;
	uint32_t lower, upper;

	position = sample * 255.0f / (sample_count - 1);
	lower = (uint32_t)position;
	upper = lower < 255 ? lower + 1 : lower;
	fraction = position - lower;

	return ((1.0f - fraction) * ramp[lower] + fraction * ramp[upper]) / 65535.0f;
}

/*
================
VID_Gamma_RampMatches
================
*/
static qboolean VID_Gamma_RampMatches (void)
{
	CGGammaValue red[256], green[256], blue[256];
	CGGammaValue expected_red, expected_green, expected_blue;
	CGDirectDisplayID display;
	uint32_t count, i;
	const CGGammaValue tolerance = 1.5f / 65535.0f;

	if (!VID_GetCocoaDisplay (&display) ||
		CGGetDisplayTransferByTable (display, (uint32_t)countof(red),
		red, green, blue, &count) != kCGErrorSuccess || count < 2)
		return true; // do not hammer the setter when the state cannot be queried

	for (i = 0; i < count; i++)
	{
		expected_red = VID_Gamma_ExpectedSample (vid_gamma_red, i, count);
		expected_green = VID_Gamma_ExpectedSample (vid_gamma_green, i, count);
		expected_blue = VID_Gamma_ExpectedSample (vid_gamma_blue, i, count);
		if (fabsf (red[i] - expected_red) > tolerance ||
			fabsf (green[i] - expected_green) > tolerance ||
			fabsf (blue[i] - expected_blue) > tolerance)
			return false;
	}
	return true;
}

/*
================
VID_Gamma_SetNative / VID_Gamma_RestoreNative

The table found on a display before our first ramp is kept so focus loss, a
move to another display, vid_restart and shutdown hand back exactly what was
there.  Only one display carries our ramp at a time: moving restores the old
one first.  Quartz also restores every display when the process exits.
================
*/
#define VID_GAMMA_TABLE_SIZE	1024

static struct
{
	CGDirectDisplayID	display;
	uint32_t			count;
	CGGammaValue		red[VID_GAMMA_TABLE_SIZE];
	CGGammaValue		green[VID_GAMMA_TABLE_SIZE];
	CGGammaValue		blue[VID_GAMMA_TABLE_SIZE];
} vid_gamma_original = { kCGNullDirectDisplay };

static void VID_Gamma_RestoreNative (void)
{
	CGDirectDisplayID display = vid_gamma_original.display;

	if (display == kCGNullDirectDisplay)
		return;
	vid_gamma_original.display = kCGNullDirectDisplay;
	// an unplugged display has nothing left to restore
	if (CGDisplayIsOnline (display) &&
		CGSetDisplayTransferByTable (display, vid_gamma_original.count, vid_gamma_original.red,
			vid_gamma_original.green, vid_gamma_original.blue) != kCGErrorSuccess)
		Con_Printf ("VID_Gamma_Restore: failed on CGSetDisplayTransferByTable\n");
}

static qboolean VID_Gamma_SaveOriginal (CGDirectDisplayID display)
{
	uint32_t capacity = CGDisplayGammaTableCapacity (display);

	if (capacity > VID_GAMMA_TABLE_SIZE)
		capacity = VID_GAMMA_TABLE_SIZE;
	if (!capacity ||
		CGGetDisplayTransferByTable (display, capacity, vid_gamma_original.red, vid_gamma_original.green,
			vid_gamma_original.blue, &vid_gamma_original.count) != kCGErrorSuccess ||
		!vid_gamma_original.count)
		return false;
	vid_gamma_original.display = display;
	return true;
}

static qboolean VID_Gamma_ProbeNative (void)
{
	CGDirectDisplayID display;

	return VID_GetCocoaDisplay (&display) && CGDisplayGammaTableCapacity (display) > 0;
}

static qboolean VID_Gamma_SetNative (void)
{
	CGGammaValue red[256], green[256], blue[256];
	CGDirectDisplayID display;
	int i;

	if (!VID_GetCocoaDisplay (&display))
	{
		VID_Gamma_RestoreNative ();
		return false;
	}
	if (vid_gamma_original.display != display)
	{
		VID_Gamma_RestoreNative ();
		if (!VID_Gamma_SaveOriginal (display))
			return false;
	}

	// the same 256-entry conversion SDL2's Cocoa backend used
	for (i = 0; i < 256; i++)
	{
		red[i] = vid_gamma_red[i] / 65535.0f;
		green[i] = vid_gamma_green[i] / 65535.0f;
		blue[i] = vid_gamma_blue[i] / 65535.0f;
	}
	return CGSetDisplayTransferByTable (display, 256, red, green, blue) == kCGErrorSuccess;
}
#endif

void VID_Gamma_Reapply (void)
{
	// macOS can restore the window ramp during focus/display transitions.
	if (!vid_initialized)
		return;
	VID_Gamma_f (NULL);
	// macOS restores the transfer table asynchronously (the unminimize/focus
	// animation finishes after the SDL event), which can clobber the ramp we
	// just set -- monitor it closely for a short time via VID_Gamma_Frame.
	vid_gamma_burst_deadline = realtime + 3.0;
#if defined(__APPLE__) && USE_GAMMA_RAMPS
	vid_gamma_mismatch_streak = 0;	// a real transition deserves a fresh burst
	vid_gamma_burst_next = realtime + VID_GAMMA_BURST_INTERVAL;
#else
	vid_gamma_burst_next = realtime + 0.25;
#endif
}

void VID_Gamma_FocusLost (void)
{
#if USE_GAMMA_RAMPS
	// SDL2 handed its own ramp back on focus loss; the native table is ours
	VID_Gamma_RestoreNative ();
#endif
}

void VID_Gamma_Frame (void)
{
	if (!vid_initialized)
		return;

#if defined(__APPLE__) && USE_GAMMA_RAMPS
	if (!draw_context || !gammaworks || gl_glsl_gamma_able ||
		!(SDL_GetWindowFlags (draw_context) & SDL_WINDOW_INPUT_FOCUS))
		return;

	// Poll quickly while Cocoa transitions settle, then retain a cheap periodic
	// check so a late or unannounced reset cannot leave the game dark.
	if (realtime < vid_gamma_burst_next)
		return;
	vid_gamma_burst_next = realtime +
		(realtime < vid_gamma_burst_deadline ? VID_GAMMA_BURST_INTERVAL : VID_GAMMA_IDLE_INTERVAL);

	if (!VID_Gamma_RampMatches ())
	{
		VID_Gamma_SetGamma ();
		// Repeated mismatches mean another gamma owner (f.lux, calibration
		// loaders) keeps rewriting the table, or the OS resamples it beyond
		// our tolerance -- back off instead of fighting at burst rate.
		vid_gamma_last_mismatch = realtime;
		if (++vid_gamma_mismatch_streak <= 8)
		{
			vid_gamma_burst_deadline = realtime + 3.0;
			vid_gamma_burst_next = realtime + VID_GAMMA_BURST_INTERVAL;
		}
		else
			vid_gamma_burst_next = realtime + 2.0;
	}
	// an alternating conflict (we set, they set) produces matching polls in
	// between -- only forgive the streak after a sustained quiet period
	else if (vid_gamma_mismatch_streak && realtime - vid_gamma_last_mismatch > 10.0)
		vid_gamma_mismatch_streak = 0;
	return;
#else
	if (vid_gamma_burst_deadline <= 0.0)
		return;
	if (realtime >= vid_gamma_burst_deadline)
	{
		vid_gamma_burst_deadline = 0.0;
		return;
	}
	if (realtime >= vid_gamma_burst_next)
	{
		vid_gamma_burst_next = realtime + 0.25;
		VID_Gamma_f (NULL);
	}
#endif
}

qboolean VID_Gamma_GetCaptureTable (byte table[3][256])
{
#if USE_GAMMA_RAMPS
	int i;

	if (!draw_context || !gammaworks || gl_glsl_gamma_able)
		return false;
	if (vid_gamma.value == 1.0f && vid_contrast.value == 1.0f)
		return false;

	for (i = 0; i < 256; i++)
	{
		table[0][i] = (byte)(vid_gamma_red[i] >> 8);
		table[1][i] = (byte)(vid_gamma_green[i] >> 8);
		table[2][i] = (byte)(vid_gamma_blue[i] >> 8);
	}
	return true;
#else
	(void)table;
	return false;
#endif
}

/*
================
VID_Gamma_Apply -- probe and apply gamma correction
================
*/
static void VID_Gamma_Apply (void)
{
	if (gl_glsl_gamma_able)
		return;

# if USE_GAMMA_RAMPS
	gammaworks	= VID_Gamma_ProbeNative ();
# else
	// SDL3 has no window gamma API; elsewhere gamma is adjusted with GLSL
	gammaworks	= false;
# endif

	if (!gammaworks)
	{
		if (VID_GLSLGammaAllowed ())
		{
			gl_glsl_gamma_able = true;
			if (cls.state == ca_disconnected) // woods #supressvidmsgs
				Con_SafePrintf("hardware gamma not available, using GLSL gamma\n");
		}
		else
			Con_SafePrintf("gamma adjustment not available\n");
	}
	else
		VID_Gamma_f (NULL);
}

/*
================
VID_Gamma_Init -- call on init
================
*/
static void VID_Gamma_Init (void)
{
	Cvar_RegisterVariable (&vid_gamma);
	Cvar_RegisterVariable (&vid_contrast);
	Cvar_SetCallback (&vid_gamma, VID_Gamma_f);
	Cvar_SetCallback (&vid_contrast, VID_Gamma_f);

	VID_Gamma_Apply ();
}

/*
======================
VID_GetCurrentWidth
======================
*/
int VID_GetCurrentWidth (void)
{
	int w = 0, h = 0;
	SDL_GetWindowSize(draw_context, &w, &h);
	return w;
}

/*
=======================
VID_GetCurrentHeight
=======================
*/
int VID_GetCurrentHeight (void)
{
	int w = 0, h = 0;
	SDL_GetWindowSize(draw_context, &w, &h);
	return h;
}

/* SDL3 reports fractional refresh rates; the vid_refreshrate cvar holds whole Hz. */
static int VID_RefreshRateHz (const SDL_DisplayMode *mode)
{
	return (int)(mode->refresh_rate + 0.5f);
}

/* Use the window's monitor once it exists, including for fullscreen validation. */
static SDL_DisplayID VID_GetDisplay (void)
{
	SDL_DisplayID display = draw_context ? SDL_GetDisplayForWindow(draw_context) : 0;

	return display ? display : SDL_GetPrimaryDisplay();
}

/*
====================
VID_GetCurrentRefreshRate
====================
*/
int VID_GetCurrentRefreshRate (void)
{
	const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(VID_GetDisplay());

	if (!mode || mode->refresh_rate <= 0)
		return DEFAULT_REFRESHRATE;

	return VID_RefreshRateHz(mode);
}


/*
====================
VID_GetCurrentBPP
====================
*/
static int VID_GetCurrentBPP (void)
{
	const Uint32 pixelFormat = SDL_GetWindowPixelFormat(draw_context);
	return SDL_BITSPERPIXEL(pixelFormat);
}

const char *VID_GetRendererName (void)
{
	return gl_renderer;
}

/*
====================
VID_GetCurrentDisplayScale -- woods #q_sysinfo

The content scale of the window's display (2 on a Retina panel), not its
physical pixel density.
====================
*/
float VID_GetCurrentDisplayScale (void)
{
	float scale = draw_context ? SDL_GetWindowDisplayScale(draw_context) : 0.0f;

	return scale > 0.0f ? scale : 1.0f;
}

#ifdef __APPLE__
static qboolean VID_GetCocoaNativePixelSize (int *width, int *height)
{
	CGDirectDisplayID display;
	CFArrayRef modes;
	CFIndex i, count;
	size_t best_w = 0, best_h = 0;
	unsigned long long best_area = 0;

	if (!VID_GetCocoaDisplay (&display))
		return false;

	modes = CGDisplayCopyAllDisplayModes (display, NULL);
	if (!modes)
		return false;

	count = CFArrayGetCount (modes);
	for (i = 0; i < count; i++)
	{
		CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex (modes, i);
		size_t pw, ph;
		unsigned long long area;

		if (!(CGDisplayModeGetIOFlags (mode) & kDisplayModeNativeFlag))
			continue;
		pw = CGDisplayModeGetPixelWidth (mode);
		ph = CGDisplayModeGetPixelHeight (mode);
		area = (unsigned long long)pw * (unsigned long long)ph;
		if (area > best_area)
		{
			best_area = area;
			best_w = pw;
			best_h = ph;
		}
	}
	CFRelease (modes);

	if (!best_w || !best_h)
		return false;

	if (width)
		*width = (int)best_w;
	if (height)
		*height = (int)best_h;
	return true;
}
#endif

int VID_GetCurrentDisplayPPI (void)
{
#ifdef __APPLE__
	CGDirectDisplayID display;
	int native_width = 0, native_height = 0;
	if (!VID_GetCocoaDisplay (&display))
		return 0;

	CGSize mm = CGDisplayScreenSize (display);
	if (mm.width <= 0 || mm.height <= 0)
		return 0;

	// Without physical dimensions, Core Graphics estimates them at 72 DPI.
	CGSize bounds = CGDisplayBounds (display).size;
	const double fallback_pixels_per_mm = 2.835;
	if (fabs (mm.width - bounds.width / fallback_pixels_per_mm) < 1.0 &&
		fabs (mm.height - bounds.height / fallback_pixels_per_mm) < 1.0)
		return 0;

	if (!VID_GetCocoaNativePixelSize (&native_width, &native_height))
		return 0;

	return (int)(hypot (native_width, native_height) * 25.4 / hypot (mm.width, mm.height) + 0.5);
#elif defined(_WIN32)
	if (!draw_context)
		return 0;

	HWND window = SDL_GetPointerProperty (SDL_GetWindowProperties (draw_context),
		SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
	HMONITOR monitor = window ? MonitorFromWindow (window, MONITOR_DEFAULTTONEAREST) : NULL;
	if (!monitor)
		return 0;

	HMODULE shcore = LoadLibraryExW (L"shcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!shcore)
		return 0;

	typedef HRESULT (WINAPI *GetDpiForMonitorFunc)(HMONITOR, MONITOR_DPI_TYPE, UINT *, UINT *);
	typedef HRESULT (WINAPI *GetProcessDpiAwarenessFunc)(HANDLE, PROCESS_DPI_AWARENESS *);
	GetDpiForMonitorFunc get_dpi = (GetDpiForMonitorFunc)GetProcAddress (shcore, "GetDpiForMonitor");
	GetProcessDpiAwarenessFunc get_awareness = (GetProcessDpiAwarenessFunc)GetProcAddress (shcore, "GetProcessDpiAwareness");
	PROCESS_DPI_AWARENESS awareness;
	UINT x = 0, y = 0;
	// A compatibility override can prevent our process from becoming per-monitor aware.
	if (get_dpi && get_awareness && SUCCEEDED (get_awareness (NULL, &awareness)) &&
		awareness == PROCESS_PER_MONITOR_DPI_AWARE)
	{
		if (FAILED (get_dpi (monitor, MDT_RAW_DPI, &x, &y)))
			x = y = 0;
	}
	FreeLibrary (shcore);
	if (x && y)
		return (int)(((double)x + y) / 2.0 + 0.5);
#elif defined(__linux__) && !defined(__ANDROID__)
	// X11 and Wayland do not expose physical sizes through SDL; read the
	// monitor's EDID from DRM sysfs and match it by native resolution.
	const SDL_DisplayID display = VID_GetDisplay ();
	const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode (display);
	if (!desktop)
		return 0;
	const float density = desktop->pixel_density > 0.0f ? desktop->pixel_density : 1.0f;
	const int width = (int)(desktop->w * density + 0.5f);
	const int height = (int)(desktop->h * density + 0.5f);

	// A scaled desktop can run below native; the largest mode is the panel's own.
	int native_width = 0, native_height = 0, mode_count = 0, display_count = 0;
	SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes (display, &mode_count);
	if (modes && mode_count > 0)
	{
		const float mode_density = modes[0]->pixel_density > 0.0f ? modes[0]->pixel_density : 1.0f;
		native_width = (int)(modes[0]->w * mode_density + 0.5f);
		native_height = (int)(modes[0]->h * mode_density + 0.5f);
	}
	SDL_free (modes);
	SDL_free (SDL_GetDisplays (&display_count));

	return SysInfoLinux_DisplayPPI (width, height, native_width, native_height,
		SDL_GetDisplayName (display), display_count);
#endif
	return 0;
}

/*
====================
VID_GetFullscreen
 
returns true if we are in regular fullscreen or "desktop fullscren"
====================
*/
static qboolean VID_GetFullscreen (void)
{
	return (SDL_GetWindowFlags(draw_context) & SDL_WINDOW_FULLSCREEN) != 0;
}

/*
====================
VID_GetDesktopFullscreen
 
returns true if we are specifically in "desktop fullscreen" mode
====================
*/
static qboolean VID_GetDesktopFullscreen (void)
{
	// SDL3 fullscreen without an exclusive display mode is desktop fullscreen
	return VID_GetFullscreen() && !SDL_GetWindowFullscreenMode(draw_context);
}

static vid_mode_settings_t VID_GetModeSettings (void)
{
	vid_mode_settings_t settings;
	SDL_WindowFlags flags = SDL_GetWindowFlags(draw_context);
	const SDL_DisplayMode *mode = NULL;

	if (flags & SDL_WINDOW_FULLSCREEN)
	{
		mode = SDL_GetWindowFullscreenMode(draw_context);
		settings.display = mode ? DISPLAYMODE_EXCLUSIVE : DISPLAYMODE_FULLSCREEN;
	}
	else
		settings.display = (flags & SDL_WINDOW_BORDERLESS) ? DISPLAYMODE_BORDERLESS : DISPLAYMODE_WINDOWED;

	if (mode)
	{
		settings.mode.width = mode->w;
		settings.mode.height = mode->h;
	}
	else
	{
		// While in desktop fullscreen the cvars retain the windowed size.
		settings.mode.width = settings.display == DISPLAYMODE_FULLSCREEN ? (int)vid_width.value : VID_GetCurrentWidth();
		settings.mode.height = settings.display == DISPLAYMODE_FULLSCREEN ? (int)vid_height.value : VID_GetCurrentHeight();
		mode = SDL_GetDesktopDisplayMode(VID_GetDisplay());
	}

	settings.mode.refreshrate = mode ? VID_RefreshRateHz(mode) : VID_GetCurrentRefreshRate();
	settings.mode.bpp = mode ? SDL_BITSPERPIXEL(mode->format) : VID_GetCurrentBPP();
	return settings;
}

static qboolean VID_IsFullscreenMode (windowmode_t display)
{
	return display == DISPLAYMODE_FULLSCREEN || display == DISPLAYMODE_EXCLUSIVE;
}

static qboolean VID_ModeSettingsEqual (const vid_mode_settings_t *a, const vid_mode_settings_t *b)
{
	if (a->display != b->display)
		return false;
	if (a->display == DISPLAYMODE_FULLSCREEN)
		return true;
	return a->mode.width == b->mode.width && a->mode.height == b->mode.height &&
		(a->display != DISPLAYMODE_EXCLUSIVE ||
			(a->mode.bpp == b->mode.bpp && a->mode.refreshrate == b->mode.refreshrate));
}

static void VID_SetModeCvars (const vid_mode_settings_t *settings, qboolean desktop_preference)
{
	Cvar_SetValueQuick(&vid_width, settings->mode.width);
	Cvar_SetValueQuick(&vid_height, settings->mode.height);
	Cvar_SetValueQuick(&vid_refreshrate, settings->mode.refreshrate);
	Cvar_SetValueQuick(&vid_bpp, settings->mode.bpp);
	Cvar_SetValueQuick(&vid_borderless, settings->display == DISPLAYMODE_BORDERLESS);
	Cvar_SetValueQuick(&vid_fullscreen, VID_IsFullscreenMode(settings->display));
	Cvar_SetValueQuick(&vid_desktopfullscreen, VID_IsFullscreenMode(settings->display)
		? settings->display == DISPLAYMODE_FULLSCREEN : desktop_preference);
}

/*
====================
VID_GetVSync
====================
*/
static qboolean VID_GetVSync (void)
{
	int interval = 0;

	if (SDL_GL_GetSwapInterval (&interval))
		vid_vsync_applied = interval != 0;
	return vid_vsync_applied;
}

/*
====================
VID_GetWindow

used by pl_win.c
====================
*/
void *VID_GetWindow (void)
{
	return draw_context;
}

/*
====================
VID_SetWindowTitle - github.com/andrei-drexler/ironwail (Show game summary in window title)
====================
*/
void VID_SetWindowTitle(const char* title)
{
	SDL_SetWindowTitle(draw_context, title);
}

/*
====================
VID_HasMouseOrInputFocus
====================
*/
qboolean VID_HasMouseOrInputFocus (void)
{
	return (SDL_GetWindowFlags(draw_context) & (SDL_WINDOW_MOUSE_FOCUS | SDL_WINDOW_INPUT_FOCUS)) != 0;
}

/*
====================
VID_HasInputFocus

Keyboard/input focus only - true only for the active foreground window. Unlike
VID_HasMouseOrInputFocus this ignores mouse focus, so a backgrounded window with
the cursor still hovering over it correctly reads as unfocused.
====================
*/
qboolean VID_HasInputFocus (void)
{
	return (SDL_GetWindowFlags(draw_context) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

/*
====================
VID_IsMinimized
====================
*/
qboolean VID_IsMinimized (void)
{
	return (SDL_GetWindowFlags(draw_context) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN)) != 0;
}

/*
====================
VID_IsOccluded -- #idlefps

True when the window is fully covered by other windows or sits on another
Space, so nothing drawn would be seen.
====================
*/
qboolean VID_IsOccluded (void)
{
	return (SDL_GetWindowFlags(draw_context) & SDL_WINDOW_OCCLUDED) != 0;
}

/*
================
VID_GetDisplayModeForDisplay

Returns a pointer to a statically allocated SDL_DisplayMode structure
if there is one with the requested params on the selected display.
Otherwise returns NULL.

This is passed to SDL_SetWindowFullscreenMode to specify a pixel format
with the requested bpp. If we didn't care about bpp we could just pass NULL.
================
*/
static SDL_DisplayMode *VID_GetDisplayModeForDisplay(SDL_DisplayID display, int width, int height, int refreshrate, int bpp)
{
	static SDL_DisplayMode mode;
	SDL_DisplayMode **modes;
	qboolean found = false;
	int i, count = 0;

	modes = SDL_GetFullscreenDisplayModes(display, &count);
	for (i = 0; modes && i < count; i++)
	{
		if (modes[i]->w == width && modes[i]->h == height
			&& SDL_BITSPERPIXEL(modes[i]->format) == bpp
			&& VID_RefreshRateHz(modes[i]) == refreshrate)
		{
			mode = *modes[i];	// copied: SDL frees the list below
			found = true;
			break;
		}
	}
	SDL_free(modes);
	return found ? &mode : NULL;
}

static SDL_DisplayMode *VID_GetDisplayMode(int width, int height, int refreshrate, int bpp)
{
	return VID_GetDisplayModeForDisplay(VID_GetDisplay(), width, height, refreshrate, bpp);
}

/*
================
VID_ValidMode
================
*/
static qboolean VID_ValidMode (int width, int height, int refreshrate, int bpp, qboolean fullscreen)
{
// ignore width / height / bpp if vid_desktopfullscreen is enabled
	if (fullscreen && vid_desktopfullscreen.value)
		return true;

	if (width < 320)
		return false;

	if (height < 200)
		return false;

	if (fullscreen && VID_GetDisplayMode(width, height, refreshrate, bpp) == NULL)
		bpp = 0;

	switch (bpp)
	{
	case 16:
	case 24:
	case 32:
		break;
	default:
		return false;
	}

	return true;
}

static int VID_ModeAbsDiff (int a, int b)
{
	return (a > b) ? (a - b) : (b - a);
}

static qboolean VID_FindClosestFullscreenMode (int width, int height, int refreshrate, int bpp, vmode_t *bestmode)
{
	int i, best = -1;
	unsigned long long best_dimscore = 0;
	unsigned int best_bppdelta = 0;
	unsigned int best_ratedelta = 0;

	VID_EnsureModelist ();
	for (i = 0; i < nummodes; i++)
	{
		long long dw, dh;
		unsigned long long dimscore;
		unsigned int bppdelta, ratedelta;

		if (modelist[i].width < 320 || modelist[i].height < 200)
			continue;

		dw = (long long)modelist[i].width - width;
		dh = (long long)modelist[i].height - height;
		dimscore = (unsigned long long)(dw * dw + dh * dh);
		bppdelta = bpp > 0 ? (unsigned int)VID_ModeAbsDiff(modelist[i].bpp, bpp) : 0;
		ratedelta = refreshrate > 0 ? (unsigned int)VID_ModeAbsDiff(modelist[i].refreshrate, refreshrate) : 0;

		if (best < 0 ||
			dimscore < best_dimscore ||
			(dimscore == best_dimscore && bppdelta < best_bppdelta) ||
			(dimscore == best_dimscore && bppdelta == best_bppdelta && ratedelta < best_ratedelta))
		{
			best = i;
			best_dimscore = dimscore;
			best_bppdelta = bppdelta;
			best_ratedelta = ratedelta;
		}
	}

	if (best < 0)
		return false;

	*bestmode = modelist[best];
	return true;
}

// Rewrites vid_width/height/refreshrate/bpp to an enumerated mode when the
// requested exclusive-fullscreen mode isn't available (e.g. macOS Retina
// logical window sizes that don't match any real display mode).
static qboolean VID_UseClosestFullscreenMode (int *width, int *height, int *refreshrate, int *bpp)
{
	vmode_t mode;

	if (!VID_FindClosestFullscreenMode(*width, *height, *refreshrate, *bpp, &mode))
		return false;

	Con_Printf ("%dx%dx%d %dHz fullscreen is not available, using closest mode %dx%dx%d %dHz\n",
		*width, *height, *bpp, *refreshrate,
		mode.width, mode.height, mode.bpp, mode.refreshrate);

	*width = mode.width;
	*height = mode.height;
	*refreshrate = mode.refreshrate;
	*bpp = mode.bpp;

	Cvar_SetValueQuick (&vid_width, (float)*width);
	Cvar_SetValueQuick (&vid_height, (float)*height);
	Cvar_SetValueQuick (&vid_refreshrate, (float)*refreshrate);
	Cvar_SetValueQuick (&vid_bpp, (float)*bpp);

	return true;
}

/*
================
VID_TryFullscreenMode

Try one fullscreen style and confirm SDL's resulting window state. Desktop
fullscreen passes no display mode; exclusive fullscreen needs one.
================
*/
static qboolean VID_TryFullscreenMode (qboolean desktop, const char *name, const SDL_DisplayMode *mode)
{
	char error[256];

	if (!SDL_SetWindowFullscreenMode (draw_context, desktop ? NULL : mode))
	{
		q_strlcpy (error, SDL_GetError(), sizeof(error));
		Con_Warning ("Couldn't prepare %s fullscreen: %s\n", name, error);
		return false;
	}

	if (!SDL_SetWindowFullscreen (draw_context, true))
	{
		q_strlcpy (error, SDL_GetError(), sizeof(error));
		Con_Warning ("Couldn't enter %s fullscreen: %s\n", name, error);

		/* Some backends can report an error after changing the window state. */
		SDL_SyncWindow (draw_context);
		if (VID_GetFullscreen())
		{
			Con_Warning ("SDL reported failure, but the window is fullscreen; keeping it\n");
			return true;
		}
		return false;
	}

	/* SDL3 applies window state asynchronously; let this change settle. */
	SDL_SyncWindow (draw_context);

	if (!VID_GetFullscreen())
	{
		Con_Warning ("SDL reported success entering %s fullscreen, but the window remained windowed\n", name);
		return false;
	}
	if (desktop != VID_GetDesktopFullscreen())
		Con_Warning ("SDL entered a different fullscreen style than requested; keeping it\n");

	return true;
}

/*
================
VID_TryEnterFullscreen

Failure to take over the display should not make an otherwise usable window
fatal. Try the requested fullscreen style, then the other style, and finally
leave the window in windowed mode. Without an exact exclusive mode, use the
closest one SDL offers for the requested size.
================
*/
static qboolean VID_TryEnterFullscreen (int width, int height, int refreshrate, int bpp)
{
	const qboolean desktop = vid_desktopfullscreen.value != 0;
	const char *requested_name = desktop ? "desktop" : "exclusive";
	const char *alternate_name = desktop ? "exclusive" : "desktop";
	SDL_DisplayMode closest;
	SDL_DisplayMode *exclusive_mode;
	SDL_DisplayID display = VID_GetDisplay();
	exclusive_mode = VID_GetDisplayModeForDisplay(display, width, height, refreshrate, bpp);
	if (!exclusive_mode &&
		SDL_GetClosestFullscreenDisplayMode(display, width, height, (float)refreshrate, false, &closest))
		exclusive_mode = &closest;
	if (!exclusive_mode && !desktop)
		Con_Warning ("No exclusive fullscreen mode is available near %dx%d\n", width, height);

	if ((desktop || exclusive_mode) &&
		VID_TryFullscreenMode(desktop, requested_name, exclusive_mode))
		return true;

	if ((!desktop || exclusive_mode) &&
		VID_TryFullscreenMode(!desktop, alternate_name, exclusive_mode))
	{
		Con_Printf ("Falling back to %s fullscreen\n", alternate_name);
		return true;
	}

	return false;
}

/*
================
VID_RestoreWindowedFallback

Recover from rejected fullscreen transitions with a usable, visible window.
Desktop fullscreen deliberately bypasses normal mode validation, so clamp the
emergency window to the target display's usable work area.
================
*/
static void VID_RestoreWindowedFallback (int width, int height)
{
	SDL_Rect usable = {0, 0, 0, 0};
	SDL_DisplayID display;
	int actual_width, actual_height;
	qboolean maximized;

	/* Drop any fullscreen request SDL still holds from the rejected transition. */
	SDL_SetWindowFullscreen (draw_context, false);
	SDL_SyncWindow (draw_context);
	maximized = (SDL_GetWindowFlags(draw_context) & SDL_WINDOW_MAXIMIZED) != 0;

	display = VID_GetDisplay();

	/* Resizing or repositioning an already maximized window triggered SDL2
	 * backend bugs. Preserve its geometry and only restore its chrome. */
	if (!maximized)
	{
		width = q_max(width, 320);
		height = q_max(height, 200);
		if (!SDL_GetDisplayUsableBounds(display, &usable))
			SDL_GetDisplayBounds(display, &usable);
		if (usable.w > 0 && usable.h > 0)
		{
			width = q_min(width, usable.w);
			height = q_min(height, usable.h);
		}

		SDL_SetWindowSize (draw_context, width, height);
		SDL_SetWindowPosition (draw_context,
			SDL_WINDOWPOS_CENTERED_DISPLAY(display),
			SDL_WINDOWPOS_CENTERED_DISPLAY(display));
	}

	SDL_SetWindowBordered (draw_context, vid_borderless.value ? false : true);
	SDL_SetWindowResizable (draw_context, vid_borderless.value ? false : true);

	SDL_GetWindowSize (draw_context, &actual_width, &actual_height);
	Con_Printf ("Falling back to %dx%d windowed mode\n", actual_width, actual_height);
}

/*
================
VID_ReassertExclusiveMode

SDL 3.4 on Windows: a WM_DISPLAYCHANGE that arrives after the exclusive mode
change has returned makes SDL re-read the display and reset its current mode
to the desktop mode, while the screen stays at the exclusive one. Leaving
fullscreen then sees nothing to restore, so the desktop keeps the game's
resolution and the window is centered on it, title bar off-screen. Setting
the window's exclusive mode again lets SDL record it before we leave.
================
*/
static void VID_ReassertExclusiveMode (void)
{
#if defined(_WIN32)
	const SDL_DisplayMode *exclusive = SDL_GetWindowFullscreenMode (draw_context);
	const SDL_DisplayMode *current = SDL_GetCurrentDisplayMode (SDL_GetDisplayForWindow (draw_context));
	SDL_DisplayMode mode;

	if (!exclusive || !current || (current->w == exclusive->w && current->h == exclusive->h &&
		current->refresh_rate == exclusive->refresh_rate))
		return;

	mode = *exclusive;
	Con_DPrintf ("SDL lost the exclusive mode (reports %dx%d, window is %dx%d); setting it again\n",
		current->w, current->h, mode.w, mode.h);
	if (SDL_SetWindowFullscreenMode (draw_context, &mode))
		SDL_SyncWindow (draw_context);
#endif
}

#if defined(__APPLE__)
/*
================
VID_UpdateFullscreenFocus -- woods #macfocus

An exclusive mode other than the desktop's own has to be given up while another
app is in front, or that app is stuck in it. SDL would minimize the window for
that, but on macOS it then waits 2.5 seconds for a return to fullscreen that
can't happen yet, and Cmd+Tab doesn't bring a minimized window back. So SDL's
minimizing is turned off, and the app is hidden instead: macOS shows it again
however the player returns. lost_focus is whether the window lost focus since
the last call.
================
*/
static qboolean			vid_fullscreen_suspended;
static SDL_DisplayMode	vid_suspended_mode;

void VID_UpdateFullscreenFocus (qboolean lost_focus)
{
	const SDL_DisplayMode *mode, *desktop;

	if (vid_fullscreen_suspended)
	{
		if (!VID_HasInputFocus () || VID_IsMinimized ())
			return;
		vid_fullscreen_suspended = false;
		if (!VID_TryFullscreenMode (false, "exclusive", &vid_suspended_mode) &&
			!VID_TryEnterFullscreen (vid_suspended_mode.w, vid_suspended_mode.h,
				VID_RefreshRateHz (&vid_suspended_mode), SDL_BITSPERPIXEL (vid_suspended_mode.format)))
			VID_SyncCvars ();	// the display may be gone
		return;
	}

	if (!lost_focus || VID_HasInputFocus () || !VID_GetFullscreen ())
		return;
	mode = SDL_GetWindowFullscreenMode (draw_context);
	desktop = SDL_GetDesktopDisplayMode (SDL_GetDisplayForWindow (draw_context));
	if (!mode || !desktop || (mode->w == desktop->w && mode->h == desktop->h &&
		mode->pixel_density == desktop->pixel_density && mode->refresh_rate == desktop->refresh_rate))
		return;

	vid_suspended_mode = *mode;
	if (!SDL_SetWindowFullscreen (draw_context, false))
	{
		Con_DPrintf ("Couldn't leave fullscreen on focus loss: %s\n", SDL_GetError ());
		return;
	}
	vid_fullscreen_suspended = true;
	Sys_HideInactiveApp ();
}
#endif

/*
================
VID_SetMode
================
*/
static qboolean VID_SetMode (int width, int height, int refreshrate, int bpp, qboolean fullscreen)
{
	int		temp;
	SDL_WindowFlags	flags;
	char		caption[50];
	int		depthbits, stencilbits;
	SDL_DisplayID	previous_display;

#if defined(__APPLE__)
	vid_fullscreen_suspended = false;	// this mode replaces the one given up
#endif

	// so Con_Printfs don't mess us up by forcing vid and snd updates
	temp = scr_disabled_for_loading;
	scr_disabled_for_loading = true;

	CDAudio_Pause ();
	BGM_Pause ();

	/* z-buffer depth */
	if (bpp == 16)
	{
		depthbits = 16;
		stencilbits = 0;
	}
	else
	{
		depthbits = 24;
		stencilbits = 8;
	}
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, depthbits);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, stencilbits);

	/* Scene MSAA belongs to the renderer, so its sample count can change live. */
	SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
	SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 0);

	q_snprintf(caption, sizeof(caption), ENGINE_NAME_AND_VER);

	/* Create the window if needed, hidden */
	if (!draw_context)
	{
		flags = SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN;

		if (vid_borderless.value)
			flags |= SDL_WINDOW_BORDERLESS;
		else if (!fullscreen)
			flags |= SDL_WINDOW_RESIZABLE;

		draw_context = SDL_CreateWindow (caption, width, height, flags);
		if (!draw_context) { // scale back SDL_GL_DEPTH_SIZE
			SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 16);
			draw_context = SDL_CreateWindow (caption, width, height, flags);
		}
		if (!draw_context) { // scale back SDL_GL_STENCIL_SIZE
			SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
			draw_context = SDL_CreateWindow (caption, width, height, flags);
		}
		if (!draw_context)
			Sys_Error ("Couldn't create window: %s", SDL_GetError());

		previous_display = 0;
	}
	else
	{
		previous_display = SDL_GetDisplayForWindow(draw_context);
	}

	/* Ensure the window is not fullscreen */
	if (VID_GetFullscreen ())
	{
		char error[256] = "";
		qboolean left;

		VID_ReassertExclusiveMode ();
		left = SDL_SetWindowFullscreen (draw_context, false);

		if (!left)
			q_strlcpy (error, SDL_GetError(), sizeof(error));
		/* SDL3 leaves fullscreen asynchronously and reports the old state until it settles. */
		SDL_SyncWindow (draw_context);

		if (!left)
		{
			if (!VID_GetFullscreen())
			{
				Con_Warning ("SDL reported failure leaving fullscreen: %s; the window is windowed, continuing\n", error);
			}
			else
			{
				Con_Warning ("Couldn't leave fullscreen: %s; keeping the current video mode\n", error);
				/* VID_Restart has already deleted the GL objects. Preserve the usable
				 * window state and continue to the renderer rebuild. */
				goto fullscreen_result;
			}
		}
		else if (VID_GetFullscreen())
		{
			Con_Warning ("SDL reported success leaving fullscreen, but the window is still fullscreen; keeping the current video mode\n");
			/* VID_Restart has already deleted the GL objects. Preserve the usable
			 * window state and continue to the renderer rebuild. */
			goto fullscreen_result;
		}
	}

	if (SDL_GetWindowFlags(draw_context) & SDL_WINDOW_MAXIMIZED)
		;	//don't resize/move it when already maximised. this avoids sdl2 bugs.
	else
	{
		/* Set window size and display mode */
		SDL_SetWindowSize (draw_context, width, height);
		if (previous_display)
			SDL_SetWindowPosition (draw_context, SDL_WINDOWPOS_CENTERED_DISPLAY(previous_display), SDL_WINDOWPOS_CENTERED_DISPLAY(previous_display));
		else
			SDL_SetWindowPosition(draw_context, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
	}
	SDL_SetWindowBordered (draw_context, vid_borderless.value ? false : true);
	SDL_SetWindowResizable (draw_context,
		(!fullscreen && !vid_borderless.value) ? true : false);

	/* Make window fullscreen if needed, and show the window. SDL accepts a hidden
	 * window's fullscreen request and reports the window as fullscreen, but only
	 * applies it when the window is shown. Show a hidden fullscreen window first so
	 * the guarded transition below receives the real backend result. */

	if (fullscreen)
	{
		if (SDL_GetWindowFlags(draw_context) & SDL_WINDOW_HIDDEN)
			SDL_ShowWindow (draw_context);
		if (!VID_TryEnterFullscreen (width, height, refreshrate, bpp))
			VID_RestoreWindowedFallback (width, height);
	}

fullscreen_result:
	SDL_ShowWindow (draw_context);
	SDL_RaiseWindow (draw_context);
	/* Let size, position and visibility changes settle before reading the drawable size. */
	SDL_SyncWindow (draw_context);

#if defined(_WIN32)
EnableDarkModeForSDLWindow(draw_context); // woods #darkmode - apply dark mode to window titlebar on Windows 10/11
#endif

	/* Create GL context if needed */
	if (!gl_context) {
		gl_context = SDL_GL_CreateContext(draw_context);
		if (!gl_context)
			Sys_Error("Couldn't create GL context: %s", SDL_GetError());
	}

	gl_swap_control = true;
	if (!SDL_GL_SetSwapInterval ((vid_vsync.value) ? 1 : 0))
		gl_swap_control = false;
	{
		int interval;
		if (SDL_GL_GetSwapInterval (&interval))
			vid_vsync_applied = interval != 0;
		else if (gl_swap_control)
			vid_vsync_applied = vid_vsync.value != 0;
	}
	vid_vsync_pending = false;

	SDL_GetWindowSizeInPixels(draw_context, &vid.width, &vid.height);

	vid.refreshrate = VID_GetCurrentRefreshRate();
	vid.conwidth = vid.width & 0xFFFFFFF8;
	vid.conheight = vid.conwidth * vid.height / vid.width;
	vid.numpages = 2;

// read the obtained z-buffer depth
	if (!SDL_GL_GetAttribute(SDL_GL_DEPTH_SIZE, &depthbits))
		depthbits = 0;

	vid_depthbits = depthbits;
	fsaa_obtained = 0; // applied at the next scene frame

// read stencil bits
	if (!SDL_GL_GetAttribute(SDL_GL_STENCIL_SIZE, &gl_stencilbits))
		gl_stencilbits = 0;

	modestate = VID_GetFullscreen() ? MS_FULLSCREEN : MS_WINDOWED;

	CDAudio_Resume ();
	BGM_Resume ();
	scr_disabled_for_loading = temp;

// fix the leftover Alt from any Alt-Tab or the like that switched us away
	ClearAllStates ();

	if (cls.state == ca_disconnected) // woods #supressvidmsgs
		Con_SafePrintf ("Video mode %dx%dx%d %dHz %gx scale (%d-bit z-buffer, %dx FSAA) initialized\n",
				VID_GetCurrentWidth(),
				VID_GetCurrentHeight(),
				VID_GetCurrentBPP(),
				VID_GetCurrentRefreshRate(),
				VID_GetCurrentDisplayScale(), // woods add display scale
				depthbits,
				fsaa_obtained);

	vid.recalc_refdef = 1;

// no pending changes
	vid_changed = false;

	return true;
}

/*
===================
VID_Changed_f -- kristian -- notify us that a value has changed that requires a vid_restart
===================
*/
static void VID_Changed_f (cvar_t *var)
{
	vid_changed = true;
}

static void VID_VSyncChanged (cvar_t *var)
{
	vid_vsync_pending = true;
}

static void VID_ApplyVSync (void)
{
	int interval, actual;
	if (!vid_vsync_pending || !gl_context)
		return;
	vid_vsync_pending = false;
	interval = vid_vsync.value ? 1 : 0;
	if (SDL_GL_GetSwapInterval (&actual))
		vid_vsync_applied = actual != 0;
	if (!SDL_GL_SetSwapInterval (interval))
	{
		Con_SafePrintf ("Unable to apply vid_vsync: %s\n", SDL_GetError ());
		Cvar_SetQuick (&vid_vsync, vid_vsync_applied ? "1" : "0");
	}
	else if (SDL_GL_GetSwapInterval (&actual))
	{
		vid_vsync_applied = actual != 0;
		if (actual != interval)
		{
			Con_SafePrintf ("Driver did not apply vid_vsync; keeping %s\n", vid_vsync_applied ? "on" : "off");
			Cvar_SetQuick (&vid_vsync, vid_vsync_applied ? "1" : "0");
		}
	}
	else
		vid_vsync_applied = interval != 0;
	vid_vsync_pending = false;
}

/*
===================
VID_OnResize -- github.com/andrei-drexler/ironwail (Enable resizing)

Called from the SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED handler. Keep this path light:
update the current drawable size and mark the resize for deferred handling in
GL_BeginRendering, where we can safely persist cvars and refresh console size
without fighting Cocoa live-resize.
===================
*/
void VID_OnResize (int width, int height)
{
	vid.width = width;
	vid.height = height;
	vid.recalc_refdef = 1;
	vid.resized = true;
}

/*
===================
VID_RestartMode -- johnfitz -- change video modes on the fly

The window and GL context outlive every mode change (VID_SetMode creates them
only once), so textures, shaders and buffers stay valid. A fast restart keeps
them and only refreshes what depends on the window: size, gamma, grabs,
cursors. Size-dependent render targets already follow vid.width/vid.height
lazily, as they do during a live window resize. The full rebuild stays
available as the plain vid_restart command. With nothing pending, only a
forced restart (vid_restart full) does anything: it rebuilds every GL object
and leaves the window alone, for recovering from driver trouble.
===================
*/
static void VID_RestartMode (qboolean rebuild_gl, qboolean force)
{
	int width, height, refreshrate, bpp;
	qboolean fullscreen, validmode, set_mode;
	qboolean blocked_sound, scr_was_disabled;
	double start = Sys_DoubleTime ();

	if (vid_locked)
		return;
	set_mode = vid_changed;
	if (!set_mode && !(force && gl_context))
		return;
	if (!set_mode)
		rebuild_gl = true;

	width = (int)vid_width.value;
	height = (int)vid_height.value;
	refreshrate = (int)vid_refreshrate.value;
	bpp = (int)vid_bpp.value;
	fullscreen = vid_fullscreen.value ? true : false;

//
// validate new mode
//
	// Refresh before using the closest-mode list, even if a display event is pending.
	VID_OnDisplayChange ();
	validmode = !set_mode || VID_ValidMode (width, height, refreshrate, bpp, fullscreen);
	if (!validmode && fullscreen && !vid_desktopfullscreen.value)
		validmode = VID_UseClosestFullscreenMode(&width, &height, &refreshrate, &bpp) &&
			VID_ValidMode(width, height, refreshrate, bpp, fullscreen);

	if (!validmode)
	{
		Con_Printf ("%dx%dx%d %dHz %s is not a valid mode\n",
				width, height, bpp, refreshrate, fullscreen? "fullscreen" : "windowed");
		return;
	}

	// Console prints during GL_Init can otherwise call SCR_UpdateScreen while
	// shaders, textures and framebuffer objects are only partially rebuilt.
	scr_was_disabled = scr_disabled_for_loading;
	scr_disabled_for_loading = true;

	M_MenuSearch_CloseForVideoRestart();

	// Mute DMA output while SDL/GL mode changes block regular sound updates.
	blocked_sound = S_BlockSound ();
	SCR_ScreenshotShutdownGL ();
	VID_Gamma_Restore ();

	if (!gl_context)
		rebuild_gl = true;
	if (!rebuild_gl)
	{
		VID_SetMode (width, height, refreshrate, bpp, fullscreen);
		GL_CheckSwapControl ();
		VID_Gamma_Apply ();
		goto window_state;
	}

// ericw -- OS X, SDL1: textures, VBO's invalid after mode change
//          OS X, SDL2: still valid after mode change
// To handle both cases, delete all GL objects (textures, VBO, GLSL) now.
// We must not interleave deleting the old objects with creating new ones, because
// one of the new objects could be given the same ID as an invalid handle
// which is later deleted.

	RSceneCache_Shutdown();
	R_GrassShutdownGL();
	PScript_ShutdownGL();
	R_ShutdownParticlesGL ();
	Sky_ResetGL();
	TexMgr_DeleteTextureObjects ();
	GLSLGamma_DeleteTexture ();
	R_WarpScaleView_DeleteTexture ();
	R_TeleportShutdownGL ();
	R_LightningBeam_DeleteTexture (); // woods #beamspoly
	R_MotionBlur_DeleteTexture (); // woods #motionblur
	Draw_ShutdownGL (); // rounded-fill program handle becomes invalid on context loss
	Wheel_ShutdownGL (); // weapon wheel program handle becomes invalid on context loss
	R_DeleteShaders ();
	GL_DeleteBModelVertexBuffer ();
	R_DeleteBrushModelInstancingBuffers ();
	R_DeleteAliasModelInstancingBuffers ();
	GLMesh_DeleteVertexBuffers ();
	FXAA_Shutdown (); // woods #fxaa

//
// set new mode
//
	if (set_mode)
		VID_SetMode (width, height, refreshrate, bpp, fullscreen);

	gl_alias_shaders_compiling_disconnected_restart = (cls.state == ca_disconnected);
	GL_Init ();
	gl_alias_shaders_compiling_disconnected_restart = false;
	VID_Gamma_Apply ();
	TexMgr_ReloadImages ();
	GL_BuildBModelVertexBuffer ();
	GLMesh_LoadVertexBuffers ();
	GL_SetupState ();
	Fog_SetupState ();
	R_TeleportCreateShaders (); // connected restart: R_NewMap is not called here

window_state:
	//conwidth and conheight need to be recalculated
	vid.conwidth = (scr_conwidth.value > 0) ? (int)scr_conwidth.value : (scr_conscale.value > 0) ? (int)(vid.width/scr_conscale.value) : vid.width;
	vid.conwidth = CLAMP (320, vid.conwidth, vid.width);
	vid.conwidth &= 0xFFFFFFF8;
	vid.conheight = vid.conwidth * vid.height / vid.width;
//
// keep cvars in line with actual mode
//
	VID_SyncCvars();
//
// update mouse grab
//
	IN_UpdateGrabs();
	LoadCustomCursorImage (); // woods #customcursor
	Con_ReloadIBeamCursor (); // woods #customcursor - reload console cursors for correct scaling

	if (blocked_sound)
		S_UnblockSound ();

	scr_disabled_for_loading = scr_was_disabled;

	if (rebuild_gl)
		PR_CSQC_RendererRestarted (false); // textures were purged and reloaded; let csqc re-create any it generated

	Con_DPrintf ("vid_restart: %s%s, %.1f ms\n", rebuild_gl ? "full" : "fast",
		set_mode ? "" : " (no mode change)",
		(Sys_DoubleTime () - start) * 1000.0);
}

/* Mode changes from the menu, vid_test and Alt-Enter keep the GL objects. */
static void VID_Restart (void)
{
	VID_RestartMode (false, false);
}

/* "vid_restart" applies pending vid_* changes and rebuilds every GL object;
   "vid_restart fast" applies them and keeps the GL objects; "vid_restart full"
   rebuilds every GL object even with nothing pending. config.cfg ends with a
   plain vid_restart, so the plain form must stay a no-op when nothing changed. */
static void VID_Restart_f (void)
{
	const char *arg = Cmd_Argc () > 1 ? Cmd_Argv (1) : "";

	if (!q_strcasecmp (arg, "fast"))
		VID_RestartMode (false, false);
	else if (!q_strcasecmp (arg, "full"))
		VID_RestartMode (true, true);
	else if (!*arg)
		VID_RestartMode (true, false);
	else
		Con_Printf ("usage: vid_restart [fast | full]\n");
}

/*
================
VID_Test -- johnfitz -- like vid_restart, but asks for confirmation after switching modes
================
*/
static qboolean VID_RestartWithConfirmation (const vid_mode_settings_t *previous,
	qboolean desktop_preference, const char *prompt, float timeout)
{
	int x = 0, y = 0;
	qboolean restore_position = !VID_IsFullscreenMode(previous->display) && SDL_GetWindowPosition(draw_context, &x, &y);
	qboolean restarted;

	VID_Restart();
	restarted = !vid_changed;
	if (restarted)
	{
		vid_mode_settings_t current = VID_GetModeSettings();

		if (VID_ModeSettingsEqual(previous, &current))
			restarted = false;
		else if (SCR_ModalMessageStyled(prompt, timeout, SCR_MODAL_BOXED))
			return true;
	}

	VID_SetModeCvars(previous, desktop_preference);
	if (restarted)
	{
		vid_changed = true;
		VID_Restart();
	}
	if (restore_position && !VID_GetFullscreen())
		SDL_SetWindowPosition(draw_context, x, y);
	VID_SyncCvars();
	return false;
}

static void VID_Test (void)
{
	if (!vid_locked && vid_changed)
	{
		vid_mode_settings_t previous = VID_GetModeSettings();
		VID_RestartWithConfirmation(&previous, vid_desktopfullscreen.value != 0,
			"Keep Changes?\n\n(y/n)", 5.0f);
	}
}

/*
================
VID_Unlock -- johnfitz
================
*/
static void VID_Unlock (void)
{
	vid_locked = false;
	VID_SyncCvars();
	// Startup scripts run after VID_Init; retain the explicit -fsaa override.
	if (vid_startup_fsaa >= 0)
	{
		if (vid_startup_fsaa > 0 && vid_fxaa.value > 0)
		{
			Cvar_SetQuick (&vid_fxaa, "0");
			Con_SafePrintf ("MSAA enabled: disabling FXAA (vid_fxaa)\n");
		}
		Cvar_SetValueQuick (&vid_fsaa, vid_startup_fsaa);
		vid_startup_fsaa = -1;
	}
}

/*
================
VID_Lock -- ericw

Subsequent changes to vid_* mode settings, and vid_restart commands, will
be ignored until the "vid_unlock" command is run.

Used when changing gamedirs so the current settings override what was saved
in the config.cfg.
================
*/
void VID_Lock (void)
{
	vid_locked = true;
}

//==============================================================================
//
//	OPENGL STUFF
//
//==============================================================================

/*
===============
GL_MakeNiceExtensionsList -- johnfitz
===============
*/
static void GL_PrintNiceExtensionsList (const char *in, const char *filter)
{
	char *copy, *token;
	int shown = 0;
	if (!in) {
		Con_SafePrintf("(none)");
		return;
	}

	copy = (char *) Z_Strdup(in);
	for (token = strtok(copy, " "); token; token = strtok(NULL, " "))
	{
		if (filter && *filter && !q_strcasestr (token, filter)) // woods #iwtabcomplete -- gl_info <filter> (ironwail)
			continue;
		Con_SafePrintf("\n   %s", token);
		shown++;
	}
	Z_Free (copy);
	if (!shown && filter && *filter)
		Con_SafePrintf ("(no extensions matching \"%s\")", filter);
}

/*
===============
GL_Info_Completion_f -- woods #iwtabcomplete (ironwail)
===============
*/
static void GL_Info_Completion_f (const char *partial)
{
	char *copy, *token;

	if (Cmd_Argc () != 2 || !gl_extensions)
		return;

	copy = (char *) Z_Strdup (gl_extensions);
	for (token = strtok (copy, " "); token; token = strtok (NULL, " "))
		Con_AddToTabList (token, partial, NULL, NULL);
	Z_Free (copy);
}

/*
===============
GL_Info_f -- johnfitz
===============
*/
static void GL_Info_f (void)
{
	Con_SafePrintf ("GL_VENDOR: %s\n", gl_vendor);
	Con_SafePrintf ("GL_RENDERER: %s\n", gl_renderer);
	Con_SafePrintf ("GL_VERSION: %s\n", gl_version);
	Con_SafePrintf ("GL_EXTENSIONS: ");
	GL_PrintNiceExtensionsList(gl_extensions, Cmd_Argc () >= 2 ? Cmd_Argv (1) : NULL);
	Con_SafePrintf ("\n");
}

/*
===============
GL_CheckExtensions
===============
*/
static qboolean GL_ParseExtensionList (const char *list, const char *name)
{
	const char	*start;
	const char	*where, *terminator;

	if (!list || !name || !*name)
		return false;
	if (strchr(name, ' ') != NULL)
		return false;	// extension names must not have spaces

	start = list;
	while (1) {
		where = strstr (start, name);
		if (!where)
			break;
		terminator = where + strlen (name);
		if (where == start || where[-1] == ' ')
			if (*terminator == ' ' || *terminator == '\0')
				return true;
		start = terminator;
	}
	return false;
}

/* Proc addresses can be non-NULL even when that entry point is not supported
 * by the current context. Choose one advertised framebuffer API family. */
static void GL_CheckFramebufferExtensions (void)
{
	qboolean core = gl_version_major >= 3 || GL_ParseExtensionList (gl_extensions, "GL_ARB_framebuffer_object");
	qboolean split_bindings;
	GLint binding;

	gl_read_framebuffer = gl_draw_framebuffer = gl_renderbuffer = 0;
	gl_fbo_delete_gen++;
	gl_fbo_able = false;
	gl_fbo_arb = false;
	gl_msaa_able = false;
	GL_GenFramebuffersFunc = NULL;
	GL_BindFramebufferFunc = NULL;
	GL_FramebufferTexture2DFunc = NULL;
	GL_CheckFramebufferStatusFunc = NULL;
	GL_GetFramebufferAttachmentParameterivFunc = NULL;
	GL_DeleteFramebuffersFunc = NULL;
	GL_GenRenderbuffersFunc = NULL;
	GL_BindRenderbufferFunc = NULL;
	GL_RenderbufferStorageFunc = NULL;
	GL_FramebufferRenderbufferFunc = NULL;
	GL_DeleteRenderbuffersFunc = NULL;
	GL_RenderbufferStorageMultisampleFunc = NULL;
	GL_GetRenderbufferParameterivFunc = NULL;
	GL_BlitFramebufferFunc = NULL;

	if (!core && !GL_ParseExtensionList (gl_extensions, "GL_EXT_framebuffer_object"))
	{
		Con_Warning ("Framebuffer Objects not supported\n");
		return;
	}

#define LOAD_FBO(name, type) GL_##name##Func = (type) SDL_GL_GetProcAddress (core ? "gl" #name : "gl" #name "EXT")
	LOAD_FBO (GenFramebuffers, PFNGLGENFRAMEBUFFERSPROC);
	LOAD_FBO (BindFramebuffer, PFNGLBINDFRAMEBUFFERPROC);
	LOAD_FBO (FramebufferTexture2D, PFNGLFRAMEBUFFERTEXTURE2DPROC);
	LOAD_FBO (CheckFramebufferStatus, PFNGLCHECKFRAMEBUFFERSTATUSPROC);
	LOAD_FBO (GetFramebufferAttachmentParameteriv, PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC);
	LOAD_FBO (DeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC);
	LOAD_FBO (GenRenderbuffers, PFNGLGENRENDERBUFFERSPROC);
	LOAD_FBO (BindRenderbuffer, PFNGLBINDRENDERBUFFERPROC);
	LOAD_FBO (RenderbufferStorage, PFNGLRENDERBUFFERSTORAGEPROC);
	LOAD_FBO (FramebufferRenderbuffer, PFNGLFRAMEBUFFERRENDERBUFFERPROC);
	LOAD_FBO (DeleteRenderbuffers, PFNGLDELETERENDERBUFFERSPROC);
	if (!GL_GenFramebuffersFunc || !GL_BindFramebufferFunc || !GL_FramebufferTexture2DFunc ||
		!GL_CheckFramebufferStatusFunc || !GL_DeleteFramebuffersFunc || !GL_GenRenderbuffersFunc ||
		!GL_BindRenderbufferFunc || !GL_RenderbufferStorageFunc || !GL_FramebufferRenderbufferFunc ||
		!GL_DeleteRenderbuffersFunc)
	{
		Con_Warning ("Framebuffer Objects not available\n");
		return;
	}
	gl_bind_framebuffer = GL_BindFramebufferFunc;
	gl_delete_framebuffers = GL_DeleteFramebuffersFunc;
	gl_bind_renderbuffer = GL_BindRenderbufferFunc;
	gl_delete_renderbuffers = GL_DeleteRenderbuffersFunc;
	GL_BindFramebufferFunc = GL_TrackBindFramebuffer;
	GL_DeleteFramebuffersFunc = GL_TrackDeleteFramebuffers;
	GL_BindRenderbufferFunc = GL_TrackBindRenderbuffer;
	GL_DeleteRenderbuffersFunc = GL_TrackDeleteRenderbuffers;
	gl_fbo_able = true;
	gl_fbo_arb = core;
	split_bindings = core || GL_ParseExtensionList (gl_extensions, "GL_EXT_framebuffer_blit");

	/* SDL can reuse the context on vid_restart with GL objects still bound. */
	glGetIntegerv (GL_FRAMEBUFFER_BINDING, &binding);
	gl_read_framebuffer = gl_draw_framebuffer = (GLuint)binding;
	if (split_bindings)
	{
		glGetIntegerv (GL_READ_FRAMEBUFFER_BINDING, &binding);
		gl_read_framebuffer = (GLuint)binding;
	}
	glGetIntegerv (GL_RENDERBUFFER_BINDING, &binding);
	gl_renderbuffer = (GLuint)binding;
	if (cls.state == ca_disconnected)
		Con_Printf ("FOUND: Framebuffer Objects\n");

	/* EXT framebuffer_object alone does not provide multisampling or resolves. */
	if (!gl_texture_NPOT || (!core &&
		(!GL_ParseExtensionList (gl_extensions, "GL_EXT_framebuffer_multisample") ||
		 !split_bindings ||
		 !GL_ParseExtensionList (gl_extensions, "GL_EXT_packed_depth_stencil"))))
		return;
	LOAD_FBO (RenderbufferStorageMultisample, PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC);
	LOAD_FBO (GetRenderbufferParameteriv, PFNGLGETRENDERBUFFERPARAMETERIVPROC);
	LOAD_FBO (BlitFramebuffer, PFNGLBLITFRAMEBUFFERPROC);
#undef LOAD_FBO
	gl_msaa_able = GL_RenderbufferStorageMultisampleFunc && GL_BlitFramebufferFunc && GL_GetRenderbufferParameterivFunc;
}

/*
===============
GL_CheckSwapControl

VID_SetMode sets gl_swap_control from SDL_GL_SetSwapInterval; a driver can
accept the interval yet report another, so read it back. Every video restart
calls VID_SetMode, so the full and fast paths must both run this.
===============
*/
static void GL_CheckSwapControl (void)
{
	int swap_control;

	if (!gl_swap_control)
	{
		Con_Warning ("vertical sync not supported (SDL_GL_SetSwapInterval failed)\n");
	}
	else if (!SDL_GL_GetSwapInterval(&swap_control))
	{
		gl_swap_control = false;
		Con_Warning ("vertical sync not supported (SDL_GL_GetSwapInterval failed)\n");
	}
	else if ((vid_vsync.value && swap_control != 1) || (!vid_vsync.value && swap_control != 0))
	{
		gl_swap_control = false;
		Con_Warning ("vertical sync not supported (swap_control doesn't match vid_vsync)\n");
	}
	else
	{
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("FOUND: SDL_GL_SetSwapInterval\n");
	}
}

static void GL_CheckExtensions (void)
{
	// ARB_vertex_buffer_object
	//
	if (COM_CheckParm("-novbo"))
		Con_Warning ("Vertex buffer objects disabled at command line\n");
	else if (gl_version_major < 1 || (gl_version_major == 1 && gl_version_minor < 5))
		Con_Warning ("OpenGL version < 1.5, skipping ARB_vertex_buffer_object check\n");
	else
	{
		GL_BindBufferFunc = (PFNGLBINDBUFFERARBPROC) SDL_GL_GetProcAddress("glBindBufferARB");
		GL_BufferDataFunc = (PFNGLBUFFERDATAARBPROC) SDL_GL_GetProcAddress("glBufferDataARB");
		GL_BufferSubDataFunc = (PFNGLBUFFERSUBDATAARBPROC) SDL_GL_GetProcAddress("glBufferSubDataARB");
		GL_DeleteBuffersFunc = (PFNGLDELETEBUFFERSARBPROC) SDL_GL_GetProcAddress("glDeleteBuffersARB");
		GL_GenBuffersFunc = (PFNGLGENBUFFERSARBPROC) SDL_GL_GetProcAddress("glGenBuffersARB");
		GL_MapBufferFunc = (PFNGLMAPBUFFERARBPROC) SDL_GL_GetProcAddress("glMapBufferARB");	//spike -- grab these too.
		GL_UnmapBufferFunc = (PFNGLUNMAPBUFFERARBPROC) SDL_GL_GetProcAddress("glUnmapBufferARB");
		if (GL_BindBufferFunc && GL_BufferDataFunc && GL_BufferSubDataFunc && GL_DeleteBuffersFunc && GL_GenBuffersFunc)
		{
			if (cls.state == ca_disconnected) // woods #supressvidmsgs
				Con_Printf("FOUND: ARB_vertex_buffer_object\n");
			gl_vbo_able = true;
		}
		else
		{
			Con_Warning ("ARB_vertex_buffer_object not available\n");
		}
	}

	/* Sync objects (GL 3.2 or GL_ARB_sync) are used by gl_finish 2 and PBO readbacks. */
	GL_FenceSyncFunc = NULL;
	GL_ClientWaitSyncFunc = NULL;
	GL_DeleteSyncFunc = NULL;
	if (gl_version_major > 3 || (gl_version_major == 3 && gl_version_minor >= 2) ||
		GL_ParseExtensionList (gl_extensions, "GL_ARB_sync"))
	{
		GL_FenceSyncFunc = (PFNGLFENCESYNCPROC) SDL_GL_GetProcAddress ("glFenceSync");
		GL_ClientWaitSyncFunc = (PFNGLCLIENTWAITSYNCPROC) SDL_GL_GetProcAddress ("glClientWaitSync");
		GL_DeleteSyncFunc = (PFNGLDELETESYNCPROC) SDL_GL_GetProcAddress ("glDeleteSync");
	}

	/* PBO readbacks additionally require VBOs, buffer mapping, and GL 2.1 / GL_ARB_pixel_buffer_object. */
	gl_pbo_able = (gl_vbo_able && GL_MapBufferFunc && GL_UnmapBufferFunc &&
		GL_FenceSyncFunc && GL_ClientWaitSyncFunc && GL_DeleteSyncFunc &&
		(gl_version_major > 2 || (gl_version_major == 2 && gl_version_minor >= 1) ||
		 GL_ParseExtensionList (gl_extensions, "GL_ARB_pixel_buffer_object")));

	if (gl_version_major > 4 || (gl_version_major == 4 && gl_version_minor >= 4) || GL_ParseExtensionList(gl_extensions, "GL_ARB_buffer_storage"))
	{
		GL_MapBufferRangeFunc = (PFNGLMAPBUFFERRANGEPROC) SDL_GL_GetProcAddress("glMapBufferRange");
		GL_BufferStorageFunc = (PFNGLBUFFERSTORAGEPROC) SDL_GL_GetProcAddress("glBufferStorage");
		if (gl_vbo_able && GL_MapBufferRangeFunc && GL_BufferStorageFunc)
		{ 
			if (cls.state == ca_disconnected)
				Con_Printf("FOUND: GL_ARB_buffer_storage\n");
		}
		else
			Con_Warning ("GL_ARB_buffer_storage not available\n");	//doesn't really warrent a warning, but when in rome...
	}
	else
	{
		GL_MapBufferRangeFunc = NULL;
		GL_BufferStorageFunc = NULL;
	}

	// multitexture
	//
	if (COM_CheckParm("-nomtex"))
		Con_Warning ("Mutitexture disabled at command line\n");
	else if (GL_ParseExtensionList(gl_extensions, "GL_ARB_multitexture"))
	{
		GL_MTexCoord2fFunc = (PFNGLMULTITEXCOORD2FARBPROC) SDL_GL_GetProcAddress("glMultiTexCoord2fARB");
		GL_SelectTextureFunc = (PFNGLACTIVETEXTUREARBPROC) SDL_GL_GetProcAddress("glActiveTextureARB");
		GL_ClientActiveTextureFunc = (PFNGLCLIENTACTIVETEXTUREARBPROC) SDL_GL_GetProcAddress("glClientActiveTextureARB");
		if (GL_MTexCoord2fFunc && GL_SelectTextureFunc && GL_ClientActiveTextureFunc)
		{
			if (cls.state == ca_disconnected) // woods #supressvidmsgs
				Con_Printf("FOUND: ARB_multitexture\n");
			gl_mtexable = true;
			
			glGetIntegerv(GL_MAX_TEXTURE_UNITS, &gl_max_texture_units);
			if (cls.state == ca_disconnected) // woods #supressvidmsgs
				Con_Printf("GL_MAX_TEXTURE_UNITS: %d\n", (int)gl_max_texture_units);
		}
		else
		{
			Con_Warning ("Couldn't link to multitexture functions\n");
		}
	}
	else
	{
		Con_Warning ("multitexture not supported (extension not found)\n");
	}

	// texture_env_combine
	//
	if (COM_CheckParm("-nocombine"))
		Con_Warning ("texture_env_combine disabled at command line\n");
	else if (GL_ParseExtensionList(gl_extensions, "GL_ARB_texture_env_combine"))
	{
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("FOUND: ARB_texture_env_combine\n");
		gl_texture_env_combine = true;
	}
	else if (GL_ParseExtensionList(gl_extensions, "GL_EXT_texture_env_combine"))
	{
		Con_Printf("FOUND: EXT_texture_env_combine\n");
		gl_texture_env_combine = true;
	}
	else
	{
		Con_Warning ("texture_env_combine not supported\n");
	}

	// texture_env_add
	//
	if (COM_CheckParm("-noadd"))
		Con_Warning ("texture_env_add disabled at command line\n");
	else if (GL_ParseExtensionList(gl_extensions, "GL_ARB_texture_env_add"))
	{
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("FOUND: ARB_texture_env_add\n");
		gl_texture_env_add = true;
	}
	else if (GL_ParseExtensionList(gl_extensions, "GL_EXT_texture_env_add"))
	{
		Con_Printf("FOUND: EXT_texture_env_add\n");
		gl_texture_env_add = true;
	}
	else
	{
		Con_Warning ("texture_env_add not supported\n");
	}

	// swap control
	//
	GL_CheckSwapControl ();

	// anisotropic filtering
	//
	if (GL_ParseExtensionList(gl_extensions, "GL_EXT_texture_filter_anisotropic"))
	{
		float test1,test2;
		GLuint tex;

		// test to make sure we really have control over it
		// 1.0 and 2.0 should always be legal values
		glGenTextures(1, &tex);
		glBindTexture (GL_TEXTURE_2D, tex);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 1.0f);
		glGetTexParameterfv (GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &test1);
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 2.0f);
		glGetTexParameterfv (GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &test2);
		glDeleteTextures(1, &tex);
		GL_ClearBindings ();

		if (test1 == 1 && test2 == 2)
		{
			if (cls.state == ca_disconnected) // woods #supressvidmsgs
				Con_Printf("FOUND: EXT_texture_filter_anisotropic\n");
			gl_anisotropy_able = true;
		}
		else
		{
			Con_Warning ("anisotropic filtering locked by driver. Current driver setting is %f\n", test1);
		}

		//get max value either way, so the menu and stuff know it
		glGetFloatv (GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &gl_max_anisotropy);
		if (gl_max_anisotropy < 2)
		{
			gl_anisotropy_able = false;
			gl_max_anisotropy = 1;
			Con_Warning ("anisotropic filtering broken: disabled\n");
		}
	}
	else
	{
		gl_max_anisotropy = 1;
		Con_Warning ("texture_filter_anisotropic not supported\n");
	}

	// texture_non_power_of_two
	//
	if (COM_CheckParm("-notexturenpot"))
		Con_Warning ("texture_non_power_of_two disabled at command line\n");
	else if (GL_ParseExtensionList(gl_extensions, "GL_ARB_texture_non_power_of_two"))
	{
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("FOUND: ARB_texture_non_power_of_two\n");
		gl_texture_NPOT = true;
	}
	else
	{
		Con_Warning ("texture_non_power_of_two not supported\n");
	}

	GL_CompressedTexImage2D = (gl_version_major>=2||(gl_version_major==1&&gl_version_minor>=3))?(QS_PFNGLCOMPRESSEDTEXIMAGE2DPROC) SDL_GL_GetProcAddress("glCompressedTexImage2D"):NULL;
	gl_texture_s3tc = GL_CompressedTexImage2D && (																			  GL_ParseExtensionList(gl_extensions, "GL_EXT_texture_compression_s3tc"));
	gl_texture_rgtc = GL_CompressedTexImage2D && (gl_version_major >= 3													   || GL_ParseExtensionList(gl_extensions, "GL_ARB_texture_compression_rgtc"));
	gl_texture_bptc = GL_CompressedTexImage2D && (gl_version_major > 4 || (gl_version_major == 4 && gl_version_minor >= 2) || GL_ParseExtensionList(gl_extensions, "GL_ARB_texture_compression_bptc"));
	gl_texture_etc2 = GL_CompressedTexImage2D && (gl_version_major > 4 || (gl_version_major == 4 && gl_version_minor >= 3) || GL_ParseExtensionList(gl_extensions, "GL_ARB_ES3_compatibility"));
	gl_texture_astc = GL_CompressedTexImage2D && (																			  GL_ParseExtensionList(gl_extensions, "GL_ARB_ES3_2_compatibility") || GL_ParseExtensionList(gl_extensions, "GL_KHR_texture_compression_astc_ldr"));
	gl_texture_e5bgr9 = gl_version_major >= 3;

	// GLSL
	//
	if (COM_CheckParm("-noglsl"))
		Con_Warning ("GLSL disabled at command line\n");
	else if (gl_version_major >= 2)
	{
		GL_CreateShaderFunc = (QS_PFNGLCREATESHADERPROC) SDL_GL_GetProcAddress("glCreateShader");
		GL_DeleteShaderFunc = (QS_PFNGLDELETESHADERPROC) SDL_GL_GetProcAddress("glDeleteShader");
		GL_DeleteProgramFunc = (QS_PFNGLDELETEPROGRAMPROC) SDL_GL_GetProcAddress("glDeleteProgram");
		GL_ShaderSourceFunc = (QS_PFNGLSHADERSOURCEPROC) SDL_GL_GetProcAddress("glShaderSource");
		GL_CompileShaderFunc = (QS_PFNGLCOMPILESHADERPROC) SDL_GL_GetProcAddress("glCompileShader");
		GL_GetShaderivFunc = (QS_PFNGLGETSHADERIVPROC) SDL_GL_GetProcAddress("glGetShaderiv");
		GL_GetShaderInfoLogFunc = (QS_PFNGLGETSHADERINFOLOGPROC) SDL_GL_GetProcAddress("glGetShaderInfoLog");
		GL_GetProgramivFunc = (QS_PFNGLGETPROGRAMIVPROC) SDL_GL_GetProcAddress("glGetProgramiv");
		GL_GetProgramInfoLogFunc = (QS_PFNGLGETPROGRAMINFOLOGPROC) SDL_GL_GetProcAddress("glGetProgramInfoLog");
		GL_CreateProgramFunc = (QS_PFNGLCREATEPROGRAMPROC) SDL_GL_GetProcAddress("glCreateProgram");
		GL_AttachShaderFunc = (QS_PFNGLATTACHSHADERPROC) SDL_GL_GetProcAddress("glAttachShader");
		GL_LinkProgramFunc = (QS_PFNGLLINKPROGRAMPROC) SDL_GL_GetProcAddress("glLinkProgram");
		GL_BindAttribLocationFunc = (QS_PFNGLBINDATTRIBLOCATIONFUNC) SDL_GL_GetProcAddress("glBindAttribLocation");
		GL_UseProgramFunc = (QS_PFNGLUSEPROGRAMPROC) SDL_GL_GetProcAddress("glUseProgram");
		GL_GetAttribLocationFunc = (QS_PFNGLGETATTRIBLOCATIONPROC) SDL_GL_GetProcAddress("glGetAttribLocation");
		GL_VertexAttribPointerFunc = (QS_PFNGLVERTEXATTRIBPOINTERPROC) SDL_GL_GetProcAddress("glVertexAttribPointer");
		GL_EnableVertexAttribArrayFunc = (QS_PFNGLENABLEVERTEXATTRIBARRAYPROC) SDL_GL_GetProcAddress("glEnableVertexAttribArray");
		GL_DisableVertexAttribArrayFunc = (QS_PFNGLDISABLEVERTEXATTRIBARRAYPROC) SDL_GL_GetProcAddress("glDisableVertexAttribArray");
		GL_GetUniformLocationFunc = (QS_PFNGLGETUNIFORMLOCATIONPROC) SDL_GL_GetProcAddress("glGetUniformLocation");
		GL_Uniform1iFunc = (QS_PFNGLUNIFORM1IPROC) SDL_GL_GetProcAddress("glUniform1i");
		GL_Uniform1fFunc = (QS_PFNGLUNIFORM1FPROC) SDL_GL_GetProcAddress("glUniform1f");
		GL_Uniform2fFunc = (QS_PFNGLUNIFORM2FPROC) SDL_GL_GetProcAddress("glUniform2f"); // woods #fxaa
		GL_Uniform3fFunc = (QS_PFNGLUNIFORM3FPROC) SDL_GL_GetProcAddress("glUniform3f");
		GL_Uniform4fFunc = (QS_PFNGLUNIFORM4FPROC) SDL_GL_GetProcAddress("glUniform4f");
		GL_Uniform4fvFunc = (QS_PFNGLUNIFORM4FVPROC) SDL_GL_GetProcAddress("glUniform4fv");
		GL_Uniform1ivFunc = (QS_PFNGLUNIFORM1IVPROC)SDL_GL_GetProcAddress("glUniform1iv"); // woods #caustics

		if (GL_CreateShaderFunc &&
			GL_DeleteShaderFunc &&
			GL_DeleteProgramFunc &&
			GL_ShaderSourceFunc &&
			GL_CompileShaderFunc &&
			GL_GetShaderivFunc &&
			GL_GetShaderInfoLogFunc &&
			GL_GetProgramivFunc &&
			GL_GetProgramInfoLogFunc &&
			GL_CreateProgramFunc &&
			GL_AttachShaderFunc &&
			GL_LinkProgramFunc &&
			GL_BindAttribLocationFunc &&
			GL_UseProgramFunc &&
			GL_GetAttribLocationFunc &&
			GL_VertexAttribPointerFunc &&
			GL_EnableVertexAttribArrayFunc &&
			GL_DisableVertexAttribArrayFunc &&
			GL_GetUniformLocationFunc &&
			GL_Uniform1iFunc &&
			GL_Uniform1fFunc &&
			GL_Uniform2fFunc && // woods #fxaa
			GL_Uniform3fFunc &&
			GL_Uniform4fFunc &&
			GL_Uniform4fvFunc &&
			GL_Uniform1ivFunc) // woods #caustic
		{
			if (cls.state == ca_disconnected) // woods #supressvidmsgs
				Con_Printf("FOUND: GLSL\n");
			glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &gl_max_texture_image_units);
			if (cls.state == ca_disconnected) // woods #supressvidmsgs
				Con_Printf("GL_MAX_TEXTURE_IMAGE_UNITS: %d\n", (int)gl_max_texture_image_units);
			gl_glsl_able = true;
		}
		else
		{
			Con_Warning ("GLSL not available\n");
		}
	}
	else
	{
		Con_Warning ("OpenGL version < 2, GLSL not available\n");
	}

	// Brush model instancing
	//
	gl_bmodel_instancing_able = false;
	GL_DrawElementsInstancedFunc = NULL;
	GL_DrawElementsInstancedBaseInstanceFunc = NULL;
	GL_VertexAttribDivisorFunc = NULL;
	if (gl_glsl_able && gl_vbo_able &&
		(gl_version_major >= 3 ||
		 (GL_ParseExtensionList(gl_extensions, "GL_ARB_draw_instanced") &&
		  GL_ParseExtensionList(gl_extensions, "GL_ARB_instanced_arrays"))))
	{
		GL_DrawElementsInstancedFunc = (QS_PFNGLDRAWELEMENTSINSTANCEDPROC) SDL_GL_GetProcAddress("glDrawElementsInstanced");
		if (!GL_DrawElementsInstancedFunc)
			GL_DrawElementsInstancedFunc = (QS_PFNGLDRAWELEMENTSINSTANCEDPROC) SDL_GL_GetProcAddress("glDrawElementsInstancedARB");

		GL_VertexAttribDivisorFunc = (QS_PFNGLVERTEXATTRIBDIVISORPROC) SDL_GL_GetProcAddress("glVertexAttribDivisor");
		if (!GL_VertexAttribDivisorFunc)
			GL_VertexAttribDivisorFunc = (QS_PFNGLVERTEXATTRIBDIVISORPROC) SDL_GL_GetProcAddress("glVertexAttribDivisorARB");

		if (GL_DrawElementsInstancedFunc && GL_VertexAttribDivisorFunc)
		{
			if ((gl_version_major > 4 || (gl_version_major == 4 && gl_version_minor >= 2)) ||
				GL_ParseExtensionList(gl_extensions, "GL_ARB_base_instance"))
			{
				GL_DrawElementsInstancedBaseInstanceFunc = (QS_PFNGLDRAWELEMENTSINSTANCEDBASEINSTANCEPROC) SDL_GL_GetProcAddress("glDrawElementsInstancedBaseInstance");
			}
			if (cls.state == ca_disconnected)
				Con_Printf("FOUND: brush model instancing\n");
			gl_bmodel_instancing_able = true;
		}
		else
		{
			Con_Warning ("brush model instancing not available\n");
		}
	}
	else
	{
		Con_Warning ("brush model instancing not supported\n");
	}
	// Occlusion queries: GL 1.5 core, or ARB_occlusion_query
	//
	gl_occlusion_able = false;
	GL_MultiDrawElementsFunc = NULL;
	if (gl_version_major > 1 || (gl_version_major == 1 && gl_version_minor >= 4))
		GL_MultiDrawElementsFunc = (QS_PFNGLMULTIDRAWELEMENTSPROC) SDL_GL_GetProcAddress("glMultiDrawElements");
	else if (GL_ParseExtensionList(gl_extensions, "GL_EXT_multi_draw_arrays"))
		GL_MultiDrawElementsFunc = (QS_PFNGLMULTIDRAWELEMENTSPROC) SDL_GL_GetProcAddress("glMultiDrawElementsEXT");
	GL_GenQueriesFunc = NULL;
	GL_DeleteQueriesFunc = NULL;
	GL_BeginQueryFunc = NULL;
	GL_EndQueryFunc = NULL;
	GL_GetQueryObjectuivFunc = NULL;
	if (gl_version_major > 1 || (gl_version_major == 1 && gl_version_minor >= 5))
	{
		GL_GenQueriesFunc = (QS_PFNGLGENQUERIESPROC) SDL_GL_GetProcAddress("glGenQueries");
		GL_DeleteQueriesFunc = (QS_PFNGLDELETEQUERIESPROC) SDL_GL_GetProcAddress("glDeleteQueries");
		GL_BeginQueryFunc = (QS_PFNGLBEGINQUERYPROC) SDL_GL_GetProcAddress("glBeginQuery");
		GL_EndQueryFunc = (QS_PFNGLENDQUERYPROC) SDL_GL_GetProcAddress("glEndQuery");
		GL_GetQueryObjectuivFunc = (QS_PFNGLGETQUERYOBJECTUIVPROC) SDL_GL_GetProcAddress("glGetQueryObjectuiv");
	}
	else if (GL_ParseExtensionList(gl_extensions, "GL_ARB_occlusion_query"))
	{
		GL_GenQueriesFunc = (QS_PFNGLGENQUERIESPROC) SDL_GL_GetProcAddress("glGenQueriesARB");
		GL_DeleteQueriesFunc = (QS_PFNGLDELETEQUERIESPROC) SDL_GL_GetProcAddress("glDeleteQueriesARB");
		GL_BeginQueryFunc = (QS_PFNGLBEGINQUERYPROC) SDL_GL_GetProcAddress("glBeginQueryARB");
		GL_EndQueryFunc = (QS_PFNGLENDQUERYPROC) SDL_GL_GetProcAddress("glEndQueryARB");
		GL_GetQueryObjectuivFunc = (QS_PFNGLGETQUERYOBJECTUIVPROC) SDL_GL_GetProcAddress("glGetQueryObjectuivARB");
	}
	if (GL_GenQueriesFunc && GL_DeleteQueriesFunc && GL_BeginQueryFunc && GL_EndQueryFunc && GL_GetQueryObjectuivFunc)
	{
		gl_occlusion_able = true;
		if (gl_version_major > 4 || (gl_version_major == 4 && gl_version_minor >= 3) ||
			GL_ParseExtensionList(gl_extensions, "GL_ARB_ES3_compatibility"))
			gl_occlusion_target = GL_ANY_SAMPLES_PASSED_CONSERVATIVE;
		else if (gl_version_major > 3 || (gl_version_major == 3 && gl_version_minor >= 3) ||
			GL_ParseExtensionList(gl_extensions, "GL_ARB_occlusion_query2"))
			gl_occlusion_target = GL_ANY_SAMPLES_PASSED;
		else
			gl_occlusion_target = GL_SAMPLES_PASSED;
	}

	// GLSL alias model rendering
	//

	GL_CheckFramebufferExtensions ();

	// GLSL gamma -- decided after FBO detection so VID_PreferHardwareGamma
	// can require scene-FBO support on macOS
	//
	if (COM_CheckParm("-noglslgamma"))
		Con_Warning ("GLSL gamma disabled at command line\n");
	else if (VID_PreferHardwareGamma ())
	{
		gl_glsl_gamma_able = false;
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("Using hardware gamma when available\n");
	}
	else if (gl_glsl_able)
	{
		gl_glsl_gamma_able = true;
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("Enabled: GLSL gamma\n");
	}
	else
	{
		Con_Warning ("GLSL gamma not available, using hardware gamma\n");
	}

    // glBlendFuncSeparate for FXAA transparency fix
    if (gl_version_major >= 2 || GL_ParseExtensionList(gl_extensions, "GL_EXT_blend_func_separate"))
    {
        GL_BlendFuncSeparateFunc = (PFNGLBLENDFUNCSEPARATEPROC) SDL_GL_GetProcAddress("glBlendFuncSeparate");
        if (!GL_BlendFuncSeparateFunc)
            GL_BlendFuncSeparateFunc = (PFNGLBLENDFUNCSEPARATEPROC) SDL_GL_GetProcAddress("glBlendFuncSeparateEXT");
            
        if (GL_BlendFuncSeparateFunc)
        {
            if (cls.state == ca_disconnected) // woods #supressvidmsgs
                Con_Printf("FOUND: glBlendFuncSeparate\n");
        }
        else
        {
            Con_Warning ("glBlendFuncSeparate not available\n");
        }
    }
    else
    {
        Con_Warning ("glBlendFuncSeparate not supported\n");
    }
    
    // GLSL alias model rendering
    //
	if (COM_CheckParm("-noglslalias"))
		Con_Warning ("GLSL alias model rendering disabled at command line\n");
	else if (gl_glsl_able && gl_vbo_able && gl_mtexable && gl_max_texture_image_units >= 4)
	{
		gl_glsl_alias_able = true;
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("Enabled: GLSL alias model rendering\n");
	}
	else
	{
		Con_Warning ("GLSL alias model rendering not available, using Fitz renderer\n");
	}

	// packed_pixels
	//
	if (COM_CheckParm("-nopackedpixels"))
		Con_Warning ("EXT_packed_pixels disabled at command line\n");
	else if (gl_glsl_alias_able)
	{
		gl_packed_pixels = true;
		if (cls.state == ca_disconnected) // woods #supressvidmsgs
			Con_Printf("Enabled: EXT_packed_pixels\n");
	}
	#if 0 /* Disabling for non-GLSL path, needs more surgery. */
	else if (GL_ParseExtensionList(gl_extensions, "GL_APPLE_packed_pixels"))
	{
		Con_Printf("FOUND: APPLE_packed_pixels\n");
		gl_packed_pixels = true;
	}
	else if (GL_ParseExtensionList(gl_extensions, "GL_EXT_packed_pixels"))
	{
		Con_Printf("FOUND: EXT_packed_pixels\n");
		gl_packed_pixels = true;
	}
	else
	{
		Con_Warning ("packed_pixels not supported\n");
	}
	#endif

	// glGenerateMipmap for warp textures
	if (COM_CheckParm("-nowarpmipmaps"))
		Con_Warning ("glGenerateMipmap disabled at command line\n");
	else
	{
		if (gl_version_major >= 3 || GL_ParseExtensionList(gl_extensions, "GL_ARB_framebuffer_object"))
		{
			GL_GenerateMipmap = (QS_PFNGENERATEMIPMAP) SDL_GL_GetProcAddress("glGenerateMipmap");
			if (GL_GenerateMipmap != NULL)
			{
				if (cls.state == ca_disconnected) // woods #supressvidmsgs
					Con_Printf("FOUND: glGenerateMipmap\n");
			}
		}
		else if (GL_ParseExtensionList(gl_extensions, "GL_EXT_framebuffer_object"))
		{
			GL_GenerateMipmap = (QS_PFNGENERATEMIPMAP) SDL_GL_GetProcAddress("glGenerateMipmapEXT");
			if (GL_GenerateMipmap != NULL)
			{
				if (cls.state == ca_disconnected) // woods #supressvidmsgs
					Con_Printf("FOUND: glGenerateMipmapEXT\n");
			}
		}
		if (GL_GenerateMipmap == NULL)
			Con_Warning ("glGenerateMipmap not available, liquids won't have mipmaps\n");
	}
}

/*
===============
GL_SetupState -- johnfitz

does all the stuff from GL_Init that needs to be done every time a new GL render context is created
===============
*/
static void GL_SetupState (void)
{
	r_gl_clearcolor[0] = 0.15f;
	r_gl_clearcolor[1] = 0.15f;
	r_gl_clearcolor[2] = 0.15f;
	r_gl_clearcolor[3] = 0.0f;
	glClearColor (0.15,0.15,0.15,0); //johnfitz -- originally 1,0,0,0
	glCullFace(GL_BACK); //johnfitz -- glquake used CCW with backwards culling -- let's do it right
	glFrontFace(GL_CW); //johnfitz -- glquake used CCW with backwards culling -- let's do it right
	glEnable(GL_TEXTURE_2D);
	glEnable(GL_ALPHA_TEST);
	glAlphaFunc(GL_GREATER, 0.666);
	glPolygonMode (GL_FRONT_AND_BACK, GL_FILL);
	glShadeModel (GL_FLAT);
	glHint (GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST); //johnfitz
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	//spike -- these are invalid as there is no texture bound to receive this state.
	//glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	//glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	//glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	//glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	glDepthRange (0, 1); //johnfitz -- moved here becuase gl_ztrick is gone.
	glDepthFunc (GL_LEQUAL); //johnfitz -- moved here becuase gl_ztrick is gone.
}

/*
===============
GL_EnsureGameShaders
===============
*/
void GL_EnsureGameShaders (void)
{
	if (!game_shaders_pending)
		return;
	game_shaders_pending = false;
	GLAlias_BeginCreateShaders ();
	GLWorld_BeginCreateShaders ();
	GLAlias_FinishCreateShaders ();
	GLWorld_FinishCreateShaders ();
}

/* Initialize capabilities now; gameplay shaders wait for their first consumer. */
static void GL_Init (void)
{
	gl_vendor = (const char *) glGetString (GL_VENDOR);
	gl_renderer = (const char *) glGetString (GL_RENDERER);
	gl_version = (const char *) glGetString (GL_VERSION);
	gl_extensions = (const char *) glGetString (GL_EXTENSIONS);

	if (cls.state == ca_disconnected) // woods #supressvidmsgs
	{
		Con_SafePrintf("GL_VENDOR: %s\n", gl_vendor);
		Con_SafePrintf("GL_RENDERER: %s\n", gl_renderer);
		Con_SafePrintf("GL_VERSION: %s\n", gl_version);
	}
	
	if (gl_version == NULL || sscanf(gl_version, "%d.%d", &gl_version_major, &gl_version_minor) < 2)
	{
		gl_version_major = 0;
		gl_version_minor = 0;
	}

	GL_CheckExtensions (); //johnfitz

#ifdef __APPLE__
	// ericw -- enable multi-threaded OpenGL, gives a decent FPS boost.
	// https://developer.apple.com/library/mac/technotes/tn2085/
	if (host_parms->numcpus > 1 &&
	    kCGLNoError != CGLEnable(CGLGetCurrentContext(), kCGLCEMPEngine))
	{
		Con_Warning ("Couldn't enable multi-threaded OpenGL");
	}
#endif

	//johnfitz -- intel video workarounds from Baker
	if (!strcmp(gl_vendor, "Intel"))
	{
		Con_Printf ("Intel Display Adapter detected, enabling gl_clear\n");
		Cbuf_AddText ("gl_clear 1\n");	//Spike -- don't forget your \ns guys...
	}
	//johnfitz

	// query max size from hardware
	glGetIntegerv (GL_MAX_TEXTURE_SIZE, &gl_hardware_maxsize);
	if (lightmap_count <= 0 || LMBLOCK_WIDTH <= 0 || LMBLOCK_HEIGHT <= 0)
	{
		LMBLOCK_WIDTH = q_min(gl_hardware_maxsize, LMBLOCK_DEFAULT_WIDTH);	//keeping this small potentially allows for more efficient texsubimage calls.
		LMBLOCK_HEIGHT = q_min(gl_hardware_maxsize, LMBLOCK_DEFAULT_HEIGHT);
	}
	else if (LMBLOCK_WIDTH > gl_hardware_maxsize || LMBLOCK_HEIGHT > gl_hardware_maxsize)
	{
		// Preserve active atlas dimensions across normal vid_restart; if the new
		// context caps texture size below the live atlas, rebuild lightmaps + VBOs.
		lightmaps_latecached = true;
	}

	/* The menu uses fixed-function drawing. Compile gameplay programs during
	 * map loading, or immediately when a connected video restart needs them. */
	game_shaders_pending = true;
	if (cls.state == ca_connected)
		GL_EnsureGameShaders ();
	GL_ClearBufferBindings ();
	GL_ResetBufferNames ();
	
}

/*
=================
GL_BeginRendering -- sets values of glx, gly, glwidth, glheight
=================
*/
void GL_BeginRendering (int *x, int *y, int *width, int *height)
{
	VID_ApplyVSync ();
	if (vid.resized)
	{
		cvar_t *conscale;

		vid.resized = false;

		if (vid_saveresize.value && !VID_GetDesktopFullscreen() && !VID_GetFullscreen()
#if defined(__APPLE__)
			&& !vid_fullscreen_suspended // the window is only a stand-in
#endif
			)
		{
			qboolean was_changed = vid_changed;
			qboolean was_locked = vid_locked;
			vid_locked = true;
			Cvar_SetValueQuick (&vid_width, (float)vid.width);
			Cvar_SetValueQuick (&vid_height, (float)vid.height);
			vid_locked = was_locked;
			vid_changed = was_changed;
		}

		conscale = Cvar_FindVar ("scr_conscale");
		if (conscale && conscale->callback)
			conscale->callback (conscale);
	}

	*x = *y = 0;
	*width = vid.width;
	*height = vid.height;
}

/*
=================
GL_EndRendering
=================
*/
void GL_EndRendering (void)
{
	static qboolean gl_finish_fence_warned = false;
	static qboolean gl_finish_vsync_warned = false;

	if ((int)gl_finish.value != 2)
		gl_finish_vsync_warned = false;

	if (!scr_skipupdate)
	{
		FRAMECAPTURE_BEGIN (FC_SWAP);
		SDL_GL_SwapWindow(draw_context);
		FRAMECAPTURE_END ();
		if ((int)gl_finish.value == 2 && !cls.demoplayback && !cls.timedemo)
		{
			if (vid_vsync.value || vid_vsync_applied)
			{
				if (!gl_finish_vsync_warned)
				{
					Con_Printf ("gl_finish 2: bypassed while vid_vsync is enabled\n");
					gl_finish_vsync_warned = true;
				}
			}
			else if (GL_FenceSyncFunc && GL_ClientWaitSyncFunc && GL_DeleteSyncFunc)
			{
				GLsync sync;

				FRAMECAPTURE_BEGIN (FC_FENCE);
				sync = GL_FenceSyncFunc (GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
				if (sync)
				{
					GL_ClientWaitSyncFunc (sync, GL_SYNC_FLUSH_COMMANDS_BIT, 50000000ULL);
					GL_DeleteSyncFunc (sync);
				}
				FRAMECAPTURE_END ();
			}
			else
			{
				if (!gl_finish_fence_warned)
				{
					Con_Printf ("gl_finish 2: GL sync objects unavailable, falling back to glFinish\n");
					gl_finish_fence_warned = true;
				}
				FRAMECAPTURE_BEGIN (FC_FENCE);
				glFinish ();
				FRAMECAPTURE_END ();
			}
		}
	}
}


void VID_BeginShutdown (void)
{
	if (draw_context)
		SDL_HideWindow (draw_context);
}

void	VID_Shutdown (void)
{
	if (vid_initialized)
	{
		SCR_ScreenshotShutdownGL ();
		R_MotionBlur_DeleteTexture (); // woods #motionblur
		GLSLGamma_DeleteTexture ();
		VID_Gamma_Shutdown (); //johnfitz
		FXAA_Shutdown(); // woods #fxaa
		R_DeleteBrushModelInstancingBuffers ();
		R_DeleteAliasModelInstancingBuffers ();
		// Free custom and QC cursors before tearing down video subsystem
		if (cl.qcvm.cursorhandle)
			VID_SetCursor(&cl.qcvm, NULL, NULL, 1);
		if (cls.menu_qcvm.cursorhandle)
			VID_SetCursor(&cls.menu_qcvm, NULL, NULL, 1);
		if (custom_cursor)
		{
			VID_SetCursorHandle(NULL); // restore default before freeing
			Con_ForgetCursor(custom_cursor);
			SDL_DestroyCursor(custom_cursor);
			custom_cursor = NULL;
		}
		if (menu_text_cursor)
		{
			if (vid_cursor == menu_text_cursor)
				VID_SetCursorHandle(NULL);
			Con_ForgetCursor(menu_text_cursor);
			SDL_DestroyCursor(menu_text_cursor);
			menu_text_cursor = NULL;
		}
		menu_text_cursor_custom = false;
		SDL_GL_DestroyContext(gl_context);
		gl_context = NULL;
		SDL_DestroyWindow(draw_context);
		SDL_QuitSubSystem(SDL_INIT_VIDEO);
		draw_context = NULL;
		PL_VID_Shutdown();
	}
}

void	VID_SetWindowCaption(const char *newcaption)
{
	SDL_SetWindowTitle(draw_context, newcaption);
}

/*
===================================================================

MAIN WINDOW

===================================================================
*/

/*
================
ClearAllStates
================
*/
static void ClearAllStates (void)
{
	Key_ClearStates ();
	IN_ClearStates ();
}


//==========================================================================
//
//  COMMANDS
//
//==========================================================================

/*
=================
VID_DescribeCurrentMode_f
=================
*/
static void VID_DescribeCurrentMode_f (void)
{
	if (draw_context)
		Con_Printf("%dx%dx%d %dHz %s\n",
			VID_GetCurrentWidth(),
			VID_GetCurrentHeight(),
			VID_GetCurrentBPP(),
			VID_GetCurrentRefreshRate(),
			VID_GetFullscreen() ? "fullscreen" : "windowed");
	Con_Printf ("MSAA: requested %dx, active %dx\n", (int)vid_fsaa.value, GLSLGamma_MSAASamples ());
}

/*
=================
VID_DescribeModes_f -- johnfitz -- changed formatting, and added refresh rates after each mode.
=================
*/
static void VID_DescribeModes_f (void)
{
	int	i;
	int	lastwidth, lastheight, lastbpp, count;

	lastwidth = lastheight = lastbpp = count = 0;

	VID_EnsureModelist ();
	for (i = 0; i < nummodes; i++)
	{
		if (lastwidth != modelist[i].width || lastheight != modelist[i].height || lastbpp != modelist[i].bpp)
		{
			if (count > 0)
				Con_SafePrintf ("\n");
			Con_SafePrintf ("   %4i x %4i x %i : %i", modelist[i].width, modelist[i].height, modelist[i].bpp, modelist[i].refreshrate);
			lastwidth = modelist[i].width;
			lastheight = modelist[i].height;
			lastbpp = modelist[i].bpp;
			count++;
		}
	}
	Con_Printf ("\n%i modes\n", count);
}

/*
===================
VID_FSAA_f -- defer scene attachment changes until the next frame
===================
*/
static void VID_FSAA_f (cvar_t *var)
{
	int samples = isfinite(var->value) ? (int)CLAMP(0, var->value, 16) : 0;
	if (samples == 1)
		samples = 0;
	if (var->value != samples)
		Cvar_SetValueQuick (var, samples);
	if (vid_initialized && !vid_locked && samples > 0 && vid_fxaa.value > 0)
	{
		Cvar_SetQuick (&vid_fxaa, "0");
		Con_SafePrintf ("MSAA enabled: disabling FXAA (vid_fxaa)\n");
	}
	GLSLGamma_MSAAChanged ();
}

void VID_UpdateFSAA (int samples)
{
	fsaa_obtained = samples;
}

//==========================================================================
//
//  INIT
//
//==========================================================================

/*
================
VID_CompleteModeField -- woods #iwtabcomplete
================
*/
static void VID_CompleteModeField (cvar_t* cvar, const char* partial, size_t ofs)
{
	int i;

#define GET_FIELD_FOR_MODE(idx)		*(int*)((uintptr_t)&modelist[idx] + ofs)

	VID_EnsureModelist ();
	for (i = 0; i < nummodes; i++)
	{
		char buf[64];
		if (i > 0 && GET_FIELD_FOR_MODE(i) == GET_FIELD_FOR_MODE(i - 1))
			continue;
		q_snprintf(buf, sizeof(buf), "%d", GET_FIELD_FOR_MODE(i));
		Con_AddToTabList(buf, partial, cvar->value == GET_FIELD_FOR_MODE(i) ? "current" : NULL, NULL); // #demolistsort add arg
	}

#undef GET_FIELD_FOR_MODE
}

/*
================
VID_Width_Completion_f -- woods #iwtabcomplete
================
*/
static void VID_Width_Completion_f (cvar_t* cvar, const char* partial)
{
	VID_CompleteModeField (cvar, partial, offsetof(vmode_t, width));
}

/*
================
VID_Height_Completion_f -- woods #iwtabcomplete
================
*/
static void VID_Height_Completion_f (cvar_t* cvar, const char* partial)
{
	VID_CompleteModeField (cvar, partial, offsetof(vmode_t, height));
}

/*
================
VID_Refresh_Completion_f -- woods #iwtabcomplete
================
*/
static void VID_Refresh_Completion_f (cvar_t* cvar, const char* partial)
{
	VID_CompleteModeField (cvar, partial, offsetof(vmode_t, refreshrate));
}

/*
================
VID_FSAA_Completion_f -- woods #iwtabcomplete
================
*/
static void VID_FSAA_Completion_f (cvar_t* cvar, const char* partial)
{
	const int max_samples = GLSLGamma_MaxMSAA ();
	int samples;

	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	for (samples = 2; samples <= max_samples; samples *= 2)
	{
		char value[16], type[32];

		q_snprintf(value, sizeof(value), "%d", samples);
		q_snprintf(type, sizeof(type), "%dx MSAA", samples);
		Con_AddToTabList(value, partial, type, NULL);
	}
}

/*
================
VID_FXAA_Completion_f -- woods #iwtabcomplete
================
*/
static void VID_FXAA_Completion_f (cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "low", NULL);
	Con_AddToTabList("2", partial, "medium", NULL);
	Con_AddToTabList("3", partial, "high", NULL);
}

/*
=================
VID_UpdateDisplayInfo

Caches native, desktop, and max refresh rate info for the active display.
=================
*/
static void VID_UpdateDisplayInfo (SDL_DisplayID display, SDL_DisplayMode **modes, int count)
{
	const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode (display);
	int i;

	memset (&vid_display_info, 0, sizeof(vid_display_info));

	if (desktop)
	{
		const int desktop_rate = VID_RefreshRateHz (desktop);
		vid_display_info.desktop_width = desktop->w;
		vid_display_info.desktop_height = desktop->h;
		if (desktop_rate > vid_display_info.max_refreshrate)
			vid_display_info.max_refreshrate = desktop_rate;
	}

	for (i = 0; modes && i < count; i++)
	{
		const int rate = VID_RefreshRateHz (modes[i]);
		if (rate > vid_display_info.max_refreshrate)
			vid_display_info.max_refreshrate = rate;
	}

#ifdef __APPLE__
	VID_GetCocoaNativePixelSize (&vid_display_info.native_width, &vid_display_info.native_height);
#endif

	if (vid_display_info.native_width <= 0 || vid_display_info.native_height <= 0)
	{
		if (desktop)
		{
			const float density = desktop->pixel_density > 0.0f ? desktop->pixel_density : 1.0f;
			vid_display_info.native_width = (int)(desktop->w * density + 0.5f);
			vid_display_info.native_height = (int)(desktop->h * density + 0.5f);
		}
#if defined(__linux__) && !defined(__ANDROID__)
		// A scaled desktop can run below native; the largest physical mode is the panel's own.
		if (modes && count > 0)
		{
			unsigned long long best_area = (unsigned long long)vid_display_info.native_width *
				(unsigned long long)vid_display_info.native_height;
			for (i = 0; i < count; i++)
			{
				const float density = modes[i]->pixel_density > 0.0f ? modes[i]->pixel_density : 1.0f;
				const int pw = (int)(modes[i]->w * density + 0.5f);
				const int ph = (int)(modes[i]->h * density + 0.5f);
				const unsigned long long area = (unsigned long long)pw * (unsigned long long)ph;
				if (area > best_area)
				{
					best_area = area;
					vid_display_info.native_width = pw;
					vid_display_info.native_height = ph;
				}
			}
		}
#endif
		if ((vid_display_info.native_width <= 0 || vid_display_info.native_height <= 0) && nummodes > 0)
		{
			vid_display_info.native_width = modelist[0].width;
			vid_display_info.native_height = modelist[0].height;
		}
	}

	// Match portrait/landscape orientation with the current desktop if rotated.
	if (vid_display_info.desktop_width > 0 && vid_display_info.desktop_height > 0 &&
		vid_display_info.native_width > 0 && vid_display_info.native_height > 0 &&
		((vid_display_info.desktop_width < vid_display_info.desktop_height) !=
		 (vid_display_info.native_width < vid_display_info.native_height)))
	{
		int tmp = vid_display_info.native_width;
		vid_display_info.native_width = vid_display_info.native_height;
		vid_display_info.native_height = tmp;
	}
}

/*
=================
VID_InitModelist
=================
*/
static void VID_InitModelist (void)
{
	const SDL_DisplayID display = VID_GetDisplay();
	int i, count = 0;
	SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(display, &count);

	nummodes = 0;
	for (i = 0; modes && i < count && nummodes < MAX_MODE_LIST; i++)
	{
		const int refreshrate = VID_RefreshRateHz(modes[i]);
		const int bpp = SDL_BITSPERPIXEL(modes[i]->format);

		// SDL3 lists a size once per pixel density; keep one entry per size
		if (nummodes > 0 && modelist[nummodes - 1].width == modes[i]->w &&
			modelist[nummodes - 1].height == modes[i]->h &&
			modelist[nummodes - 1].bpp == bpp && modelist[nummodes - 1].refreshrate == refreshrate)
			continue;
		modelist[nummodes].width = modes[i]->w;
		modelist[nummodes].height = modes[i]->h;
		modelist[nummodes].bpp = bpp;
		modelist[nummodes].refreshrate = refreshrate;
		nummodes++;
	}
	VID_UpdateDisplayInfo(display, modes, count);
	SDL_free(modes);
}

/*
===================
VID_Init
===================
*/
void	VID_Init (void)
{
	int		p, width, height, refreshrate, bpp;
	int		display_width, display_height, display_refreshrate, display_bpp;
	qboolean	fullscreen, validmode;
	cmd_function_t	*cmd;
	cvar_t *v;
	extern cvar_t gl_load24bit, gl_load24bit_hud;
	size_t i;
	static const char	*read_vars[] = { "vid_fullscreen",
					 "vid_width",
					 "vid_height",
					 "vid_refreshrate",
					 "vid_bpp",
					 "vid_vsync",
					 "vid_fsaa",
					 "vid_desktopfullscreen",
					 "vid_borderless",
					 "gl_load24bit",	//including this here so we don't start up to the wrong setting.
					 "gl_load24bit_hud", // woods #24bithud
					 "scr_conback", // woods #conback
					 "scr_concolor" // woods #concolor
					 };
#define num_readvars	( sizeof(read_vars)/sizeof(read_vars[0]) )

	Cvar_RegisterVariable (&vid_fullscreen); //johnfitz
	Cvar_RegisterVariable (&vid_width); //johnfitz
	Cvar_RegisterVariable (&vid_height); //johnfitz
	Cvar_RegisterVariable (&vid_refreshrate); //johnfitz
	Cvar_RegisterVariable (&vid_bpp); //johnfitz
	Cvar_RegisterVariable (&vid_vsync); //johnfitz
	Cvar_RegisterVariable (&vid_fsaa); //QuakeSpasm
	Cvar_RegisterVariable (&vid_fxaa); // woods #fxaa
	Cvar_RegisterVariable (&vid_desktopfullscreen); //QuakeSpasm
	Cvar_RegisterVariable (&vid_borderless); //QuakeSpasm
	Cvar_RegisterVariable (&vid_saveresize); // github.com/andrei-drexler/ironwail (Enable resizing)
	for (i = 0; i < num_readvars; i++)
	{
		v = Cvar_FindVar(read_vars[i]);
		/* These are read with the video settings at startup, but have their
		 * own live texture-refresh callbacks registered by Mod_Init. */
		if (v == &gl_load24bit || v == &gl_load24bit_hud)
			continue;
		if (!v || v->callback)
			Sys_Error("Cvar %s not found yet, or already has a callback", read_vars[i]);
		else // woods
		{
			if (strcmp(read_vars[i], "vid_fsaa") == 0)
				Cvar_SetCallback (v, VID_FSAA_f);
			else if (v == &vid_vsync)
				Cvar_SetCallback (v, VID_VSyncChanged);
			else
				Cvar_SetCallback (v, VID_Changed_f);
		}
	}

	Cvar_SetCompletion (&vid_width, VID_Width_Completion_f); // woods #iwtabcomplete
	Cvar_SetCompletion (&vid_height, VID_Height_Completion_f); // woods #iwtabcomplete
	Cvar_SetCompletion (&vid_refreshrate, VID_Refresh_Completion_f); // woods #iwtabcomplete
	Cvar_SetCompletion (&vid_fsaa, VID_FSAA_Completion_f); // woods #iwtabcomplete
	Cvar_SetCompletion (&vid_fxaa, VID_FXAA_Completion_f); // woods #iwtabcomplete

	Cvar_SetCallback (&vid_fxaa, FXAA_VidFxaaChanged); // woods #fxaa

	Cmd_AddCommand ("vid_unlock", VID_Unlock); //johnfitz
	Cmd_AddCommand ("vid_restart", VID_Restart_f); //johnfitz
	Cmd_AddCommand ("vid_test", VID_Test); //johnfitz
	Cmd_AddCommand ("vid_apply", VID_Menu_Apply_f);
	Cmd_AddCommand ("vid_describecurrentmode", VID_DescribeCurrentMode_f);
	Cmd_AddCommand ("vid_describemodes", VID_DescribeModes_f);

#if defined(__linux__)
	/* Keep X11 first for the SDL3 cutover, with Wayland as the fallback.
	   Default priority lets an explicit SDL_VIDEO_DRIVER still choose. */
	SDL_SetHintWithPriority (SDL_HINT_VIDEO_DRIVER, "x11,wayland", SDL_HINT_DEFAULT);
#endif
#if defined(__APPLE__)
	/* Spaces fullscreen plays the OS slide animation on every switch:
	   Alt-Enter measured 649/778 ms in and out with it, 9/20 ms without.
	   Affects only this process. -fullscreenspaces (or the
	   SDL_VIDEO_MAC_FULLSCREEN_SPACES environment variable) brings it back,
	   along with the title bar's fullscreen button. */
	SDL_SetHintWithPriority (SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES,
		COM_CheckParm ("-fullscreenspaces") ? "1" : "0", SDL_HINT_DEFAULT);
	/* VID_UpdateFullscreenFocus gives up the display instead. */
	SDL_SetHintWithPriority (SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0", SDL_HINT_DEFAULT);
#endif

	if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
		Sys_Error("Couldn't init SDL video: %s", SDL_GetError());
	Con_DPrintf ("SDL video driver: %s\n", SDL_GetCurrentVideoDriver());

	{
		const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
		if (!mode)
			Sys_Error("Could not get desktop display mode: %s\n", SDL_GetError());

		display_width = mode->w;
		display_height = mode->h;
		display_refreshrate = VID_RefreshRateHz(mode);
		display_bpp = SDL_BITSPERPIXEL(mode->format);
	}

	Cvar_SetValueQuick (&vid_width, (float)display_width);
	Cvar_SetValueQuick (&vid_height, (float)display_height);
	Cvar_SetValueQuick (&vid_refreshrate, (float)display_refreshrate);
	Cvar_SetValueQuick (&vid_bpp, (float)display_bpp);

	if (CFG_OpenConfig("config.cfg") == 0)
	{
		CFG_ReadCvars(read_vars, num_readvars);
		CFG_CloseConfig();
	}
	CFG_ReadCvarOverrides(read_vars, num_readvars);

	// The HUD cvars are known now; decode the first frame's images while the window is created.
	Draw_PreloadStartupPics ();

	// The mode list is built on first use (VID_EnsureModelist).

	width = (int)vid_width.value;
	height = (int)vid_height.value;
	refreshrate = (int)vid_refreshrate.value;
	bpp = (int)vid_bpp.value;
	fullscreen = (int)vid_fullscreen.value;

	if (COM_CheckParm("-current"))
	{
		width = display_width;
		height = display_height;
		refreshrate = display_refreshrate;
		bpp = display_bpp;
		fullscreen = true;
	}
	else
	{
		p = COM_CheckParm("-width");
		if (p && p < com_argc-1)
		{
			width = Q_atoi(com_argv[p+1]);

			if(!COM_CheckParm("-height"))
				height = width * 3 / 4;
		}

		p = COM_CheckParm("-height");
		if (p && p < com_argc-1)
		{
			height = Q_atoi(com_argv[p+1]);

			if(!COM_CheckParm("-width"))
				width = height * 4 / 3;
		}

		p = COM_CheckParm("-refreshrate");
		if (p && p < com_argc-1)
			refreshrate = Q_atoi(com_argv[p+1]);

		p = COM_CheckParm("-bpp");
		if (p && p < com_argc-1)
			bpp = Q_atoi(com_argv[p+1]);

		if (COM_CheckParm("-window") || COM_CheckParm("-w"))
			fullscreen = false;
		else if (COM_CheckParm("-fullscreen") || COM_CheckParm("-f"))
			fullscreen = true;

		// Explicit fullscreen mode overrides still request an exclusive mode.
		if (fullscreen && (COM_CheckParm("-width") || COM_CheckParm("-height") ||
			COM_CheckParm("-refreshrate") || COM_CheckParm("-bpp")))
			Cvar_SetQuick(&vid_desktopfullscreen, "0");
	}

	p = COM_CheckParm ("-fsaa");
	if (p && p < com_argc-1)
	{
		Cvar_SetQuick (&vid_fsaa, com_argv[p+1]);
		vid_startup_fsaa = (int)vid_fsaa.value;
	}

	validmode = VID_ValidMode(width, height, refreshrate, bpp, fullscreen);
	if (!validmode && fullscreen && !vid_desktopfullscreen.value)
		validmode = VID_UseClosestFullscreenMode(&width, &height, &refreshrate, &bpp) &&
			VID_ValidMode(width, height, refreshrate, bpp, fullscreen);

	if (!validmode)
	{
		width = (int)vid_width.value;
		height = (int)vid_height.value;
		refreshrate = (int)vid_refreshrate.value;
		bpp = (int)vid_bpp.value;
		fullscreen = (int)vid_fullscreen.value;
	}

	validmode = VID_ValidMode(width, height, refreshrate, bpp, fullscreen);
	if (!validmode && fullscreen && !vid_desktopfullscreen.value)
		validmode = VID_UseClosestFullscreenMode(&width, &height, &refreshrate, &bpp) &&
			VID_ValidMode(width, height, refreshrate, bpp, fullscreen);

	if (!validmode)
	{
		width = 640;
		height = 480;
		refreshrate = display_refreshrate;
		bpp = display_bpp;
		fullscreen = false;
	}

	vid_initialized = true;

	vid.maxwarpwidth = WARP_WIDTH;
	vid.maxwarpheight = WARP_HEIGHT;
	vid.colormap = host_colormap;
	vid.fullbright = 256 - LittleLong (*((int *)vid.colormap + 2048));


	VID_SetMode (width, height, refreshrate, bpp, fullscreen);

	// set window icon
	PL_SetWindowIcon();

	GL_Init ();
	GL_SetupState ();
	Cmd_AddCommand ("gl_info", GL_Info_f); //johnfitz
	cmd = Cmd_FindCommand ("gl_info"); // boot-time Cmd_AddCommand returns NULL
	if (cmd)
		cmd->completion = GL_Info_Completion_f; // woods #iwtabcomplete

	//johnfitz -- removed code creating "glquake" subdirectory

	vid_menucmdfn = VID_Menu_f; //johnfitz
	vid_menudrawfn = VID_MenuDraw;
	vid_menukeyfn = VID_MenuKey;
	vid_menumousefn = VID_MenuMouse; // woods #mousemenu

	VID_Gamma_Init(); //johnfitz
	VID_OnDisplayChange();

	//QuakeSpasm: current vid settings should override config file settings.
	//so we have to lock the vid mode from now until after all config files are read.
	vid_locked = true;
}

// new proc by S.A., called by alt-return key binding.
void	VID_Toggle (void)
{
	S_ClearBuffer ();
	Cvar_SetQuick (&vid_fullscreen, VID_GetFullscreen() ? "0" : "1");
	Cbuf_AddText ("vid_restart fast\n");
}

/*
================
VID_SyncCvars -- johnfitz -- set vid cvars to match current video mode
================
*/
void VID_SyncCvars (void)
{
	if (draw_context)
	{
		if (!VID_GetDesktopFullscreen())
		{
			Cvar_SetValueQuick (&vid_width, VID_GetCurrentWidth());
			Cvar_SetValueQuick (&vid_height, VID_GetCurrentHeight());
		}
		Cvar_SetValueQuick (&vid_refreshrate, VID_GetCurrentRefreshRate());
		Cvar_SetValueQuick (&vid_bpp, VID_GetCurrentBPP());
		Cvar_SetQuick (&vid_fullscreen, VID_GetFullscreen() ? "1" : "0");
		// don't sync vid_desktopfullscreen, it's a user preference that
		// should persist even if we are in windowed mode.
		if (!vid_vsync_pending)
			Cvar_SetQuick (&vid_vsync, VID_GetVSync() ? "1" : "0");
	}

	vid_changed = false;
}

//==========================================================================
//
//  NEW VIDEO MENU -- johnfitz -- woods (edited)
//
//==========================================================================

extern cvar_t host_maxfps;
static char fps_string[16];
#define VID_MENU_CURSOR_X 156
#define VID_MENU_VALUE_X 168
#define VID_MENU_CVAR_HINT_WIDTH (19 * 8)
#define VID_FPS_BOX_X (VID_MENU_VALUE_X - 4)
#define VID_FPS_TEXT_X (VID_MENU_VALUE_X + 4)
#define VID_FPS_OFF_X (VID_MENU_VALUE_X + 58)
#define VID_FPS_MAX_LEN 4
static menu_textfield_t fps_field;
static int vid_menu_mouse_x = 0;
static int vid_menu_mouse_y = 0;
static vid_mode_settings_t vid_menu_original, vid_menu_pending;
static vmode_t vid_menu_alternate_mode;
static qboolean vid_menu_original_vsync, vid_menu_vsync;
static float vid_menu_original_maxfps, vid_menu_maxfps;

static SDL_Cursor *VID_GetMenuTextCursor(void)
{
	qboolean want_custom = (scr_customcursor.value != 0);

	if (!menu_text_cursor || menu_text_cursor_custom != want_custom)
	{
		if (menu_text_cursor)
		{
			if (vid_cursor == menu_text_cursor)
				VID_SetCursorHandle(NULL);
			Con_ForgetCursor(menu_text_cursor);
			SDL_DestroyCursor(menu_text_cursor);
			menu_text_cursor = NULL;
		}

		menu_text_cursor = LoadCustomIBeamCursor();
		menu_text_cursor_custom = want_custom;
	}

	return menu_text_cursor;
}

static qboolean VID_Menu_CvarHintActive(qboolean selected, cvar_t *cv)
{
	return selected && Key_IsShortcutModifierDown() && cv != NULL &&
		cv->name != NULL && cv->string != NULL;
}

static qboolean VID_Menu_TextHintActive(qboolean selected, const char *text)
{
	return selected && Key_IsShortcutModifierDown() && text != NULL && text[0] != '\0';
}

static void VID_Menu_DrawHintValue(int x, int y, int maxwidth, const char *hint)
{
	if (hint == NULL || hint[0] == '\0')
		return;

	M_PrintScroll(x, y, maxwidth, hint, realtime, false);
}

static void VID_Menu_AppendCvarHintPair(char *buffer, size_t buffer_size, const cvar_t *cv)
{
	char pair[128];

	if (buffer_size <= 0 || cv == NULL || cv->name == NULL || cv->string == NULL)
		return;

	q_snprintf(pair, sizeof(pair), "%s %s", cv->name, cv->string);
	if (buffer[0])
		q_strlcat(buffer, ", ", buffer_size);
	q_strlcat(buffer, pair, buffer_size);
}

static void VID_Menu_DrawCvarHintValue(int x, int y, int maxwidth, cvar_t *cv)
{
	char hint[128];

	if (cv == NULL || cv->name == NULL || cv->string == NULL)
		return;

	q_snprintf(hint, sizeof(hint), "%s %s", cv->name, cv->string);
	VID_Menu_DrawHintValue(x, y, maxwidth, hint);
}

static void VID_FPS_UpdateValue(void)
{
	int value;
	if (fps_string[0])
	{
		value = Q_atoi(fps_string);
		if (value > 1000)
		{
			value = 1000;
			q_snprintf(fps_string, sizeof(fps_string), "%d", value);
			M_TextField_ClampCursor(&fps_field);
			M_TextField_ClearSelection(&fps_field);
		}
	}
	else
	{
		value = 0;
	}
	vid_menu_maxfps = value;
}

static void VID_FPS_SetValue(int value)
{
	value = CLAMP(0, value, 1000);
	vid_menu_maxfps = value;
	q_snprintf(fps_string, sizeof(fps_string), "%d", value);
	M_TextField_ClampCursor(&fps_field);
	M_TextField_ClearSelection(&fps_field);
}

enum {
	VID_OPT_FULLSCREEN,
	VID_OPT_MODE,
	VID_OPT_BPP,
	VID_OPT_REFRESHRATE,
	VID_OPT_VSYNC,
	VID_OPT_FPSLIMIT,
	VID_OPT_APPLY,
	VIDEO_OPTIONS_ITEMS
};
COMPILE_TIME_ASSERT(menu_search_video_count, VIDEO_OPTIONS_ITEMS == VID_MENU_SEARCH_ITEMS);

static struct
{
	struct {
		char text[32];
		int len;
	} search;
} videomenu;

static int	video_options_cursor = 0;

static qboolean VID_MenuWantsTextCursor(void)
{
	return (m_state == m_video &&
		(video_options_cursor == VID_OPT_FPSLIMIT || M_TextField_IsDraggingField(&fps_field)));
}

static int VID_Menu_GetItemY(int index, unsigned visible)
{
	int y = 48;

	for (int i = 0; i < index; ++i)
		if (visible & (1u << i))
			y += 8;

	if (index >= VID_OPT_FPSLIMIT)
		y += 8;
	if (index >= VID_OPT_APPLY)
		y += 16;

	return y;
}

static int VID_Menu_GetItemAtY(int cy, unsigned visible)
{
	int i;

	for (i = 0; i < VIDEO_OPTIONS_ITEMS; ++i)
	{
		int y;

		if (!(visible & (1u << i)))
			continue;

		y = VID_Menu_GetItemY(i, visible);
		if (cy >= (i == VID_OPT_FPSLIMIT ? y - 8 : y) && cy < y + 8)
			return i;
	}

	return -1;
}

typedef struct {
	int width,height;
} vid_menu_mode;

//TODO: replace these fixed-length arrays with hunk_allocated buffers
static vid_menu_mode vid_menu_modes[MAX_MODE_LIST];
static int vid_menu_nummodes = 0;

static int vid_menu_bpps[MAX_BPPS_LIST];
static int vid_menu_numbpps = 0;

static int vid_menu_rates[MAX_RATES_LIST];
static int vid_menu_numrates=0;

/*
================
VID_Menu_Init
================
*/
static void VID_Menu_Init (void)
{
	int i, j, h, w;

	vid_menu_nummodes = 0;
	for (i = 0; i < nummodes; i++)
	{
		w = modelist[i].width;
		h = modelist[i].height;

		for (j = 0; j < vid_menu_nummodes; j++)
		{
			if (vid_menu_modes[j].width == w &&
				vid_menu_modes[j].height == h)
				break;
		}

		if (j == vid_menu_nummodes)
		{
			vid_menu_modes[j].width = w;
			vid_menu_modes[j].height = h;
			vid_menu_nummodes++;
		}
	}
}

/*
================
VID_Menu_RebuildBppList

Regenerates bpp list based on current vid_width and vid_height. Display events
rebuild the choices without changing pending video settings.
================
*/
static void VID_Menu_RebuildBppList (vmode_t *mode, qboolean choose)
{
	int i, j, b;

	VID_EnsureModelist ();
	vid_menu_numbpps = 0;

	for (i = 0; i < nummodes; i++)
	{
		if (vid_menu_numbpps >= MAX_BPPS_LIST)
			break;

		//bpp list is limited to bpps available with current width/height
		if (modelist[i].width != mode->width ||
			modelist[i].height != mode->height)
			continue;

		b = modelist[i].bpp;
		if (b != 16 && b != 24 && b != 32)
			continue;

		for (j = 0; j < vid_menu_numbpps; j++)
		{
			if (vid_menu_bpps[j] == b)
				break;
		}

		if (j == vid_menu_numbpps)
		{
			vid_menu_bpps[j] = b;
			vid_menu_numbpps++;
		}
	}

	if (!choose || !vid_menu_numbpps)
		return;

	for (i = 0; i < vid_menu_numbpps; i++)
		if (vid_menu_bpps[i] == mode->bpp)
			return;

	mode->bpp = vid_menu_bpps[0];
}

/*
================
VID_Menu_RebuildRateList

Regenerates the rate list for the selected resolution and color depth.
================
*/
static void VID_Menu_RebuildRateList (vmode_t *mode, qboolean choose)
{
	int i, j, r;

	VID_EnsureModelist ();
	vid_menu_numrates = 0;

	for (i = 0; i < nummodes; i++)
	{
		if (vid_menu_numrates >= MAX_RATES_LIST)
			break;

		//rate list is limited to rates available with current width/height/bpp
		if (modelist[i].width != mode->width ||
		    modelist[i].height != mode->height ||
		    modelist[i].bpp != mode->bpp)
			continue;

		r = modelist[i].refreshrate;

		for (j = 0; j < vid_menu_numrates; j++)
		{
			if (vid_menu_rates[j] == r)
				break;
		}

		if (j == vid_menu_numrates)
		{
			vid_menu_rates[j] = r;
			vid_menu_numrates++;
		}
	}

	if (!choose || !vid_menu_numrates)
		return;

	// Keep the requested rate when the monitor offers it at this resolution.
	for (i = 0; i < vid_menu_numrates; i++)
		if (vid_menu_rates[i] == mode->refreshrate)
			return;

	mode->refreshrate = vid_menu_rates[0];
}

/* Enumerating fullscreen modes can take a few hundred milliseconds, and a
 * windowed startup never needs them, so the list is built on first use. */
static qboolean modelist_stale = true;

static void VID_EnsureModelist (void)
{
	if (!modelist_stale)
		return;
	modelist_stale = false;

	VID_InitModelist ();
	VID_Menu_Init ();
}

/* The resolutions of the monitor the window is on, one per size and smallest
 * first, or its desktop size for -1. False past the end or without a display.
 * QC getresolution, listed like daniel svensson's ezquake does (8cb74b72). */
qboolean VID_GetResolution (int index, int *width, int *height)
{
	VID_EnsureModelist ();

	if (index == -1)
	{
		*width = vid_display_info.desktop_width;
		*height = vid_display_info.desktop_height;
		return *width > 0 && *height > 0;
	}
	if (index < 0 || index >= vid_menu_nummodes)
		return false;

	// the menu list has the largest size first
	*width = vid_menu_modes[vid_menu_nummodes - 1 - index].width;
	*height = vid_menu_modes[vid_menu_nummodes - 1 - index].height;
	return true;
}

/* Refresh pacing and menu choices after monitor/mode changes without applying
 * or discarding the user's pending settings. Called once per SDL event batch. */
void VID_OnDisplayChange (void)
{
	if (!draw_context)
		return;

	vid.refreshrate = VID_GetCurrentRefreshRate();
	modelist_stale = true;
}

/*
================
VID_Menu_ChooseNextMode

Chooses the next resolution and updates the exclusive fullscreen choices.
================
*/
static void VID_Menu_ChooseNextMode (int dir)
{
	int i;
	vmode_t *mode = &vid_menu_pending.mode;

	VID_EnsureModelist ();
	if (vid_menu_nummodes)
	{
		for (i = 0; i < vid_menu_nummodes; i++)
		{
			if (vid_menu_modes[i].width == mode->width &&
				vid_menu_modes[i].height == mode->height)
				break;
		}

		if (i == vid_menu_nummodes) //can't find it in list, so it must be a custom windowed res
		{
			i = 0;
		}
		else
		{
			i += dir;
			if (i >= vid_menu_nummodes)
				i = 0;
			else if (i < 0)
				i = vid_menu_nummodes-1;
		}

		mode->width = vid_menu_modes[i].width;
		mode->height = vid_menu_modes[i].height;
		if (vid_menu_pending.display == DISPLAYMODE_EXCLUSIVE)
		{
			VID_Menu_RebuildBppList(mode, true);
			VID_Menu_RebuildRateList(mode, true);
		}
	}
}

/*
================
VID_Menu_ChooseNextBpp

Chooses the next color depth and updates the refresh-rate choices.
================
*/
static void VID_Menu_ChooseNextBpp (int dir)
{
	int i;
	vmode_t *mode = &vid_menu_pending.mode;

	VID_Menu_RebuildBppList(mode, false);
	if (vid_menu_numbpps)
	{
		for (i = 0; i < vid_menu_numbpps; i++)
		{
			if (vid_menu_bpps[i] == mode->bpp)
				break;
		}

		if (i == vid_menu_numbpps) //can't find it in list
		{
			i = 0;
		}
		else
		{
			i += dir;
			if (i >= vid_menu_numbpps)
				i = 0;
			else if (i < 0)
				i = vid_menu_numbpps-1;
		}

		mode->bpp = vid_menu_bpps[i];
		VID_Menu_RebuildRateList(mode, true);
	}
}

/*
================
VID_Menu_ChooseNextRate

Chooses the next refresh rate.
================
*/
static void VID_Menu_ChooseNextRate (int dir)
{
	int i;
	vmode_t *mode = &vid_menu_pending.mode;

	VID_Menu_RebuildRateList(mode, false);
	if (!vid_menu_numrates)
		return;

	for (i = 0; i < vid_menu_numrates; i++)
	{
		if (vid_menu_rates[i] == mode->refreshrate)
			break;
	}

	if (i == vid_menu_numrates) //can't find it in list
	{
		i = 0;
	}
	else
	{
		i += dir;
		if (i >= vid_menu_numrates)
			i = 0;
		else if (i < 0)
			i = vid_menu_numrates-1;
	}

	mode->refreshrate = vid_menu_rates[i];
}

static const char* VID_Menu_GetItemText(int index)
{
	switch (index)
	{
	case VID_OPT_MODE:
		return "Video Mode";
	case VID_OPT_BPP:
		return "Color Depth";
	case VID_OPT_REFRESHRATE:
		return "Refresh Rate";
	case VID_OPT_FULLSCREEN:
		return "Display Mode";
	case VID_OPT_VSYNC:
		return "Vertical Sync";
	case VID_OPT_FPSLIMIT:
		return "FPS Limit";
	case VID_OPT_APPLY:
		return "Apply Changes";
	default:
		return NULL;
	}
}

static cvar_t *VID_Menu_GetItemCvar(int index)
{
	switch (index)
	{
	case VID_OPT_BPP:			return &vid_bpp;
	case VID_OPT_REFRESHRATE:	return &vid_refreshrate;
	case VID_OPT_VSYNC:			return &vid_vsync;
	case VID_OPT_FPSLIMIT:		return &host_maxfps;
	default:					return NULL;
	}
}

static const char *VID_Menu_GetItemHintText(int index)
{
	static char buffer[96];

	switch (index)
	{
	case VID_OPT_MODE:
		buffer[0] = '\0';
		VID_Menu_AppendCvarHintPair(buffer, sizeof(buffer), &vid_width);
		VID_Menu_AppendCvarHintPair(buffer, sizeof(buffer), &vid_height);
		return buffer;
	case VID_OPT_FULLSCREEN:
		buffer[0] = '\0';
		VID_Menu_AppendCvarHintPair(buffer, sizeof(buffer), &vid_fullscreen);
		VID_Menu_AppendCvarHintPair(buffer, sizeof(buffer), &vid_desktopfullscreen);
		VID_Menu_AppendCvarHintPair(buffer, sizeof(buffer), &vid_borderless);
		return buffer;
	default:
		return NULL;
	}
}

static const char *VID_Menu_DisplayModeText(windowmode_t display)
{
	static const char *const labels[] = {"windowed", "fullscreen", "exclusive", "borderless window"};
	COMPILE_TIME_ASSERT(display_mode_labels, Q_COUNTOF(labels) == DISPLAYMODE_COUNT);
	return labels[display];
}

static void VID_Menu_CycleDisplayMode(int dir)
{
	windowmode_t previous = vid_menu_pending.display;
	vid_menu_pending.display = (previous + dir + DISPLAYMODE_COUNT) % DISPLAYMODE_COUNT;

	// Browse exclusive modes without changing the staged windowed size.
	if ((previous == DISPLAYMODE_EXCLUSIVE) != (vid_menu_pending.display == DISPLAYMODE_EXCLUSIVE))
	{
		vmode_t mode = vid_menu_pending.mode;
		vid_menu_pending.mode = vid_menu_alternate_mode;
		vid_menu_alternate_mode = mode;
	}

	if (vid_menu_pending.display == DISPLAYMODE_EXCLUSIVE)
	{
		vmode_t *mode = &vid_menu_pending.mode;
		vmode_t closest;

		VID_Menu_RebuildBppList(mode, true);
		VID_Menu_RebuildRateList(mode, true);
		if (!vid_menu_numrates && VID_FindClosestFullscreenMode(mode->width, mode->height,
			mode->refreshrate, mode->bpp, &closest))
			*mode = closest;
	}
}

static qboolean VID_Menu_HasChanges(void)
{
	return !VID_ModeSettingsEqual(&vid_menu_original, &vid_menu_pending) ||
		(gl_swap_control && vid_menu_vsync != vid_menu_original_vsync) ||
		vid_menu_maxfps != vid_menu_original_maxfps;
}

static unsigned VID_Menu_VisibleItems(void)
{
	unsigned visible = (1u << VID_OPT_FULLSCREEN) | (1u << VID_OPT_FPSLIMIT);
	qboolean in_menu = m_state == m_video;
	vid_mode_settings_t settings = in_menu ? vid_menu_pending : VID_GetModeSettings();

	if (settings.display != DISPLAYMODE_FULLSCREEN)
		visible |= 1u << VID_OPT_MODE;
	if (settings.display == DISPLAYMODE_EXCLUSIVE)
	{
		VID_Menu_RebuildBppList(&settings.mode, false);
		VID_Menu_RebuildRateList(&settings.mode, false);
		if (vid_menu_numbpps > 1)
			visible |= 1u << VID_OPT_BPP;
		if (vid_menu_numrates > 1)
			visible |= 1u << VID_OPT_REFRESHRATE;
	}
	if (gl_swap_control)
		visible |= 1u << VID_OPT_VSYNC;
	if (in_menu && VID_Menu_HasChanges())
		visible |= 1u << VID_OPT_APPLY;
	return visible;
}

static void VID_Menu_MoveCursor(int dir, unsigned visible)
{
	do
		video_options_cursor = (video_options_cursor + dir + VIDEO_OPTIONS_ITEMS) % VIDEO_OPTIONS_ITEMS;
	while (!(visible & (1u << video_options_cursor)));
}

static void VID_Menu_CheckCursor(unsigned visible)
{
	if (!(visible & (1u << video_options_cursor)))
		VID_Menu_MoveCursor(-1, visible);
}

static qboolean VID_Menu_SearchMatches(int index)
{
	const char *text = VID_Menu_GetItemText(index);
	return text && q_strcasestr(text, videomenu.search.text) != NULL;
}

static void VID_Menu_SelectSearchMatch(unsigned visible)
{
	for (int i = 0; i < VIDEO_OPTIONS_ITEMS; ++i)
	{
		if ((visible & (1u << i)) && VID_Menu_SearchMatches(i))
		{
			video_options_cursor = i;
			return;
		}
	}
}

const char *VID_MenuSearch_GetItemText(int index)
{
	return VID_Menu_GetItemText(index);
}

cvar_t *VID_MenuSearch_GetItemCvar(int index)
{
	return VID_Menu_GetItemCvar(index);
}

const char *VID_MenuSearch_GetItemHintText(int index)
{
	return VID_Menu_GetItemHintText(index);
}

// woods -- the selected row for the menu footer tooltip, or -1 while searching
static void VID_Menu_GetFooterInfo (int cursor, char *buf, size_t bufsize);

// Rows with their own live footer (mode, refresh rate...) keep just that one.
int VID_Menu_TooltipCursor(void)
{
	char footer[128];

	if (videomenu.search.len)
		return -1;
	VID_Menu_GetFooterInfo(video_options_cursor, footer, sizeof(footer));
	return footer[0] ? -1 : video_options_cursor;
}

const char *VID_MenuSearch_GetValueText(int index)
{
	static char value[32];
	qboolean in_menu = m_state == m_video;
	vid_mode_settings_t settings = in_menu ? vid_menu_pending : VID_GetModeSettings();
	float maxfps = in_menu ? vid_menu_maxfps : host_maxfps.value;

	switch (index)
	{
	case VID_OPT_MODE:
		q_snprintf(value, sizeof(value), "%dx%d", settings.mode.width, settings.mode.height);
		return value;
	case VID_OPT_BPP:
		q_snprintf(value, sizeof(value), "%d", settings.mode.bpp);
		return value;
	case VID_OPT_REFRESHRATE:
		q_snprintf(value, sizeof(value), "%d Hz", settings.mode.refreshrate);
		return value;
	case VID_OPT_FULLSCREEN:
		return VID_Menu_DisplayModeText(settings.display);
	case VID_OPT_VSYNC:
		return (in_menu ? vid_menu_vsync : vid_vsync.value != 0) ? "on" : "off";
	case VID_OPT_FPSLIMIT:
		if (maxfps <= 0)
			return "off";
		q_snprintf(value, sizeof(value), "%d", (int)maxfps);
		return value;
	default:
		return NULL;
	}
}

qboolean VID_MenuSearch_ItemAvailable(int index)
{
	return vid_menudrawfn != NULL && index >= 0 && index < VIDEO_OPTIONS_ITEMS &&
		(VID_Menu_VisibleItems() & (1u << index));
}

/*
================
VID_MenuKey
================
*/
static void VID_Menu_Adjust(int dir, qboolean activate)
{
	switch (video_options_cursor)
	{
	case VID_OPT_FULLSCREEN:
		VID_Menu_CycleDisplayMode(dir);
		break;
	case VID_OPT_MODE:
		VID_Menu_ChooseNextMode(-dir);
		break;
	case VID_OPT_BPP:
		VID_Menu_ChooseNextBpp(-dir);
		break;
	case VID_OPT_REFRESHRATE:
		VID_Menu_ChooseNextRate(-dir);
		break;
	case VID_OPT_VSYNC:
		vid_menu_vsync = !vid_menu_vsync;
		break;
	case VID_OPT_FPSLIMIT:
	{
		int value = (int)vid_menu_maxfps + dir * 10;
		VID_FPS_SetValue(activate && value > 1000 ? 0 : value);
		break;
	}
	case VID_OPT_APPLY:
		if (activate)
			Cbuf_AddText("vid_apply\n");
		break;
	}
}

static void VID_MenuKey (int key)
{
	unsigned visible = VID_Menu_VisibleItems();

	VID_Menu_CheckCursor(visible);
	if (key == K_MOUSE1 && VID_Menu_GetItemAtY(vid_menu_mouse_y, visible) != video_options_cursor)
		return;

	if (video_options_cursor == VID_OPT_FPSLIMIT && M_TextField_Key(&fps_field, key))
	{
		VID_FPS_UpdateValue();
		return;
	}

	if (video_options_cursor == VID_OPT_FPSLIMIT && key == K_MOUSE1 &&
		vid_menu_mouse_x >= VID_FPS_BOX_X && vid_menu_mouse_x <= VID_FPS_BOX_X + 7 * 8)
	{
		M_TextField_MouseClick(&fps_field, vid_menu_mouse_x, VID_FPS_TEXT_X);
		return;
	}

	if (key == K_ESCAPE && videomenu.search.len)
	{
		videomenu.search.len = 0;
		videomenu.search.text[0] = 0;
		return;
	}

	if (video_options_cursor != VID_OPT_FPSLIMIT)
	{
		int pos = videomenu.search.len;

		if (Key_IsShortcutModifierDown() && (key == 'u' || key == 'U'))
			pos = 0;
		else if (key == K_BACKSPACE && pos > 0)
		{
			if (Key_IsShortcutModifierDown())
			{
				while (pos > 0 && q_isspace(videomenu.search.text[pos - 1]))
					--pos;
				while (pos > 0 && !q_isspace(videomenu.search.text[pos - 1]))
					--pos;
			}
			else
				--pos;
		}
		else if (key >= 32 && key < 127 && pos < sizeof(videomenu.search.text) - 1)
			videomenu.search.text[pos++] = key;

		if (pos != videomenu.search.len)
		{
			videomenu.search.len = pos;
			videomenu.search.text[pos] = 0;
			if (pos)
				VID_Menu_SelectSearchMatch(visible);
			return;
		}
	}

	switch (key)
	{
	case K_ESCAPE:
	case K_BBUTTON:
	case K_MOUSE4:
	case K_MOUSE2:
		VID_MenuSearch_LeaveMenu();
		S_LocalSound("misc/menu1.wav");
		M_Menu_Options_f();
		break;

	case K_UPARROW:
	case K_DOWNARROW:
		S_LocalSound("misc/menu1.wav");
		if (video_options_cursor == VID_OPT_FPSLIMIT)
			M_TextField_ClearSelection(&fps_field);
		VID_Menu_MoveCursor(key == K_UPARROW ? -1 : 1, visible);
		break;

	case K_LEFTARROW:
	case K_MWHEELDOWN:
	case K_RIGHTARROW:
	case K_MWHEELUP:
		S_LocalSound("misc/menu3.wav");
		VID_Menu_Adjust(key == K_LEFTARROW || key == K_MWHEELDOWN ? -1 : 1, false);
		break;

	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
	case K_MOUSE1:
		m_entersound = true;
		VID_Menu_Adjust(1, true);
		break;
	}
}
qboolean VID_Menu_TextEntry(void)
{
	return (video_options_cursor == VID_OPT_FPSLIMIT);
}

void VID_Menu_Char(int key)
{
	if (video_options_cursor == VID_OPT_FPSLIMIT && M_TextField_Char(&fps_field, key))
	{
		VID_FPS_UpdateValue();
	}
}

/*
================
VID_MenuMouse -- woods #mousemenu (iw)
================
*/
static void VID_MenuMouse(int cx, int cy)
{
	vid_menu_mouse_x = cx;
	vid_menu_mouse_y = cy;

	if (M_TextField_IsDraggingField(&fps_field))
	{
		M_TextField_MouseDrag(cx);
		return;
	}

	int cursor = VID_Menu_GetItemAtY(cy, VID_Menu_VisibleItems());

	// Prevent selecting gaps
	if (cursor < 0 || cursor >= VIDEO_OPTIONS_ITEMS)
	{
		return;
	}

	if (video_options_cursor == VID_OPT_FPSLIMIT && cursor != VID_OPT_FPSLIMIT)
	{
		if (strlen(fps_string) == 0)
		{
			VID_FPS_SetValue(0);
		}
		else
			M_TextField_ClearSelection(&fps_field);
	}

	video_options_cursor = cursor;
}

static void VID_Menu_FormatAspectRatio (int width, int height, char *buf, size_t bufsize)
{
	static const struct {
		double ratio;
		const char *label;
	} known_aspects[] = {
		{ 5.0 / 4.0,   "5:4" },
		{ 4.0 / 3.0,   "4:3" },
		{ 3.0 / 2.0,   "3:2" },
		{ 16.0 / 10.0, "16:10" },
		{ 16.0 / 9.0,  "16:9" },
		{ 32.0 / 9.0,  "32:9" },
	};
	double aspect;
	size_t i;

	if (!buf || bufsize == 0)
		return;
	buf[0] = '\0';

	if (width <= 0 || height <= 0)
		return;

	aspect = (double)width / (double)height;
	if (aspect >= 2.32 && aspect <= 2.42)
	{
		q_strlcpy (buf, "21:9", bufsize);
		return;
	}

	for (i = 0; i < countof(known_aspects); i++)
	{
		if (fabs (aspect - known_aspects[i].ratio) <= 0.015)
		{
			q_strlcpy (buf, known_aspects[i].label, bufsize);
			return;
		}
	}
}

static int VID_Menu_GetModeScaleDivisor (int width, int height)
{
	int native_w = vid_display_info.native_width;
	int native_h = vid_display_info.native_height;

	if (native_w <= 0 || native_h <= 0 || width <= 0 || height <= 0)
		return 0;
	if (width >= native_w || height >= native_h)
		return 0;
	if (native_w % width != 0 || native_h % height != 0)
		return 0;

	if ((native_w / width) == (native_h / height))
		return native_w / width;

	return 0;
}

static int VID_Menu_GetMaxRefreshRate (void)
{
	int i, max_rate = 0;

	if (!vid_menu_numrates && vid_menu_pending.display != DISPLAYMODE_EXCLUSIVE)
		return vid_display_info.max_refreshrate;
	if (vid_menu_numrates == 1)
		return 0;

	for (i = 0; i < vid_menu_numrates; i++)
	{
		if (vid_menu_rates[i] > max_rate)
			max_rate = vid_menu_rates[i];
	}

	return max_rate;
}

static void VID_Menu_GetInlineTag (int index, char *buf, size_t bufsize)
{
	if (!buf || bufsize == 0)
		return;
	buf[0] = '\0';

	if (index == VID_OPT_MODE)
	{
		const int w = vid_menu_pending.mode.width;
		const int h = vid_menu_pending.mode.height;
		const qboolean is_native = (vid_display_info.native_width > 0 &&
			w == vid_display_info.native_width && h == vid_display_info.native_height);
		const int scale_div = is_native ? 0 : VID_Menu_GetModeScaleDivisor (w, h);
		const qboolean is_desktop = (vid_display_info.desktop_width > 0 &&
			w == vid_display_info.desktop_width && h == vid_display_info.desktop_height);

		if (is_native)
			q_strlcpy (buf, " (Native)", bufsize);
		else if (scale_div >= 2)
			q_snprintf (buf, bufsize, " (1/%d)", scale_div);
		else if (is_desktop)
			q_strlcpy (buf, " (Desktop)", bufsize);
	}
	else if (index == VID_OPT_REFRESHRATE)
	{
		const int rate = vid_menu_pending.mode.refreshrate;
		const int max_rate = VID_Menu_GetMaxRefreshRate ();

		if (max_rate > 0 && rate == max_rate)
			q_strlcpy (buf, " (Max)", bufsize);
	}
}

static void VID_Menu_GetFooterInfo (int cursor, char *buf, size_t bufsize)
{
	if (!buf || bufsize == 0)
		return;
	buf[0] = '\0';

	if (cursor == VID_OPT_MODE)
	{
		const int w = vid_menu_pending.mode.width;
		const int h = vid_menu_pending.mode.height;
		const int native_w = vid_display_info.native_width;
		const int native_h = vid_display_info.native_height;
		const int desktop_w = vid_display_info.desktop_width;
		const int desktop_h = vid_display_info.desktop_height;
		const windowmode_t display_mode = vid_menu_pending.display;
		const qboolean is_native = (native_w > 0 && w == native_w && h == native_h);
		const int scale_div = is_native ? 0 : VID_Menu_GetModeScaleDivisor (w, h);
		const qboolean is_desktop = (desktop_w > 0 && w == desktop_w && h == desktop_h);
		const qboolean aspect_match = (native_w > 0 && native_h > 0 && w > 0 && h > 0) &&
			fabs (((double)w / (double)h) - ((double)native_w / (double)native_h)) <= 0.02;
		char aspect[16];

		VID_Menu_FormatAspectRatio (w, h, aspect, sizeof(aspect));

		if (is_native)
		{
			if (display_mode != DISPLAYMODE_EXCLUSIVE &&
				desktop_w > 0 && desktop_h > 0 && (w > desktop_w || h > desktop_h))
				q_strlcpy (buf, "Native panel - best in fullscreen", bufsize);
			else if (aspect[0])
				q_snprintf (buf, bufsize, "Native panel resolution (%s)", aspect);
			else
				q_strlcpy (buf, "Native panel resolution", bufsize);
		}
		else if (scale_div >= 2)
		{
			if (is_desktop)
				q_snprintf (buf, bufsize, "Desktop & 1/%d native (crisp %dx scale)", scale_div, scale_div);
			else if (aspect[0])
				q_snprintf (buf, bufsize, "1/%d native (%s) - crisp %dx scaling", scale_div, aspect, scale_div);
			else
				q_snprintf (buf, bufsize, "1/%d native - crisp %dx scaling", scale_div, scale_div);
		}
		else if (is_desktop)
		{
			if (aspect[0])
				q_snprintf (buf, bufsize, "Matches desktop size (%s)", aspect);
			else
				q_strlcpy (buf, "Matches current desktop size", bufsize);
		}
		else if (aspect_match)
		{
			if (display_mode == DISPLAYMODE_EXCLUSIVE)
			{
				if (aspect[0])
					q_snprintf (buf, bufsize, "Scaled %s (matches panel aspect)", aspect);
				else
					q_strlcpy (buf, "Scaled (matches panel aspect)", bufsize);
			}
			else if (aspect[0])
				q_snprintf (buf, bufsize, "%s aspect (matches panel)", aspect);
			else
				q_strlcpy (buf, "Matches panel aspect ratio", bufsize);
		}
		else if (native_w > 0 && native_h > 0 && w > 0 && h > 0)
		{
			if (display_mode == DISPLAYMODE_EXCLUSIVE)
			{
				if (aspect[0])
					q_snprintf (buf, bufsize, "%s aspect (differs from panel)", aspect);
				else
					q_strlcpy (buf, "Aspect ratio differs from panel", bufsize);
			}
			else if (aspect[0])
				q_snprintf (buf, bufsize, "%s aspect ratio", aspect);
		}
	}
	else if (cursor == VID_OPT_REFRESHRATE)
	{
		const int rate = vid_menu_pending.mode.refreshrate;
		const int max_rate = VID_Menu_GetMaxRefreshRate ();
		const int display_max = vid_display_info.max_refreshrate;

		if (max_rate > 0)
		{
			if (rate == max_rate)
			{
				if (display_max > max_rate)
					q_snprintf (buf, bufsize, "Max for mode (panel supports %d Hz)", display_max);
				else
					q_strlcpy (buf, "Panel maximum refresh rate", bufsize);
			}
			else if (vid_menu_numrates)
				q_snprintf (buf, bufsize, "Up to %d Hz available for this mode", max_rate);
			else
				q_snprintf (buf, bufsize, "Display supports up to %d Hz", max_rate);
		}
		else if (display_max > rate && rate > 0)
			q_snprintf (buf, bufsize, "Other modes support up to %d Hz", display_max);
	}
	else if (cursor == VID_OPT_FULLSCREEN)
	{
		switch (vid_menu_pending.display)
		{
		case DISPLAYMODE_FULLSCREEN:
			q_strlcpy (buf, "Uses desktop resolution (no mode switch)", bufsize);
			break;
		case DISPLAYMODE_EXCLUSIVE:
			q_strlcpy (buf, "Exclusive fullscreen at selected mode", bufsize);
			break;
		case DISPLAYMODE_BORDERLESS:
			q_strlcpy (buf, "Borderless window at selected size", bufsize);
			break;
		case DISPLAYMODE_WINDOWED:
			q_strlcpy (buf, "Resizable window at selected size", bufsize);
			break;
		default:
			break;
		}
	}
}

/*
================
VID_MenuDraw
================
*/
static void VID_MenuDraw (void)
{
	unsigned visible = VID_Menu_VisibleItems();
	qboolean search_match = false;
	const char *title = "Video Options";
	char footer_info[64];
	qpic_t *p;

	if (visible & (1u << VID_OPT_MODE))
		VID_EnsureModelist();
	M_TextField_CheckMouseRelease();
	VID_Menu_CheckCursor(visible);

	M_DrawTransPic(16, 4, Draw_CachePic("gfx/qplaque.lmp"));
	p = Draw_CachePic("gfx/p_option.lmp");
	M_DrawPic((320 - p->width) / 2, 4, p);
	M_PrintWhite((320 - 8 * strlen(title)) / 2, 32, title);

	for (int i = 0; i < VIDEO_OPTIONS_ITEMS; ++i)
	{
		int y, x;
		const char *text, *hint;
		cvar_t *cvar;
		qboolean selected, highlight;

		if (!(visible & (1u << i)))
			continue;

		y = VID_Menu_GetItemY(i, visible);
		text = VID_Menu_GetItemText(i);
		x = i == VID_OPT_APPLY ? VID_MENU_VALUE_X : VID_MENU_CURSOR_X - 12 - 8 * (int)strlen(text);
		selected = video_options_cursor == i;
		highlight = videomenu.search.len > 0 && VID_Menu_SearchMatches(i);
		search_match |= highlight;

		if (highlight)
			M_PrintHighlight(x, y, text, videomenu.search.text, videomenu.search.len);
		else
			M_Print(x, y, text);

		cvar = VID_Menu_GetItemCvar(i);
		hint = VID_Menu_GetItemHintText(i);
		if (VID_Menu_CvarHintActive(selected, cvar))
			VID_Menu_DrawCvarHintValue(VID_MENU_VALUE_X, y, VID_MENU_CVAR_HINT_WIDTH, cvar);
		else if (VID_Menu_TextHintActive(selected, hint))
			VID_Menu_DrawHintValue(VID_MENU_VALUE_X, y, VID_MENU_CVAR_HINT_WIDTH, hint);
		else if (i == VID_OPT_FPSLIMIT)
		{
			M_DrawTextBox(VID_FPS_BOX_X, y - 8, 5, 1);
			M_TextField_DrawHighlight(&fps_field, VID_FPS_TEXT_X, y);
			M_Print(VID_FPS_TEXT_X, y, selected || fps_string[0] ? fps_string : "0");
			if (selected)
				M_TextField_DrawCursor(&fps_field, VID_FPS_TEXT_X, y);
			if (vid_menu_maxfps <= 0)
				M_Print(VID_FPS_OFF_X, y, "off");
		}
		else if (i == VID_OPT_VSYNC)
			M_DrawCheckbox(VID_MENU_VALUE_X, y, vid_menu_vsync);
		else if (i != VID_OPT_APPLY)
		{
			const char *value = VID_MenuSearch_GetValueText(i);
			char tag[24];

			M_Print(VID_MENU_VALUE_X, y, value);
			VID_Menu_GetInlineTag(i, tag, sizeof(tag));
			if (tag[0])
				M_PrintRGBA(VID_MENU_VALUE_X + (int)strlen(value) * 8, y, tag,
					CL_PLColours_Parse("0xffffff"), 0.6f, false);
		}

		if (selected)
			M_DrawCharacter(VID_MENU_CURSOR_X, y, 12 + ((int)(realtime * 4) & 1));
	}

	VID_Menu_GetFooterInfo(video_options_cursor, footer_info, sizeof(footer_info));
	if (footer_info[0])
	{
		int info_y = VID_Menu_GetItemY(VID_OPT_APPLY, visible) + 20;
		M_PrintRGBA((320 - (int)strlen(footer_info) * 8) / 2, info_y, footer_info,
			CL_PLColours_Parse("0xffffff"), 0.6f, false);
	}

	if (videomenu.search.len > 0)
	{
		int cursor_x = 24 + 8 * videomenu.search.len;
		M_DrawTextBox(16, 170, 32, 1);
		M_PrintHighlight(24, 178, videomenu.search.text, videomenu.search.text, videomenu.search.len);
		M_DrawCharacter(cursor_x, 178, search_match ? 10 + ((int)(realtime * 4) & 1) : 11 ^ 128);
	}
}

static void VID_Menu_LoadSettings(void)
{
	vid_menu_pending = vid_menu_original = VID_GetModeSettings();
	vid_menu_alternate_mode = vid_menu_original.mode;
	vid_menu_vsync = vid_menu_original_vsync = vid_vsync.value != 0;
	vid_menu_maxfps = vid_menu_original_maxfps = host_maxfps.value;
	q_snprintf(fps_string, sizeof(fps_string), "%d", (int)vid_menu_maxfps);
	M_TextField_Init(&fps_field, fps_string, VID_FPS_MAX_LEN, true);
}

static void VID_Menu_Apply_f (void)
{
	qboolean keep = true;

	if (m_state != m_video || key_dest != key_menu || !VID_Menu_HasChanges())
		return;

	if (!VID_ModeSettingsEqual(&vid_menu_original, &vid_menu_pending))
	{
		vid_mode_settings_t previous = VID_GetModeSettings();
		qboolean desktop_preference = vid_desktopfullscreen.value != 0;

		if (vid_locked)
			return;

		if (vid_menu_pending.display != DISPLAYMODE_EXCLUSIVE)
		{
			const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode(VID_GetDisplay());
			if (desktop)
			{
				vid_menu_pending.mode.refreshrate = VID_RefreshRateHz(desktop);
				vid_menu_pending.mode.bpp = SDL_BITSPERPIXEL(desktop->format);
			}
		}

		VID_SetModeCvars(&vid_menu_pending, desktop_preference);
		if (previous.display != vid_menu_pending.display || VID_IsFullscreenMode(vid_menu_pending.display))
			keep = VID_RestartWithConfirmation(&previous, desktop_preference,
				"Keep Changes?\n\n(y/n)\nReverts in 10 seconds", 10.0f);
		else
		{
			VID_Restart();
			keep = !vid_changed;
			if (!keep)
				VID_SyncCvars();
		}
	}

	if (keep)
	{
		if (gl_swap_control && vid_menu_vsync != vid_menu_original_vsync)
		{
			Cvar_SetValueQuick(&vid_vsync, vid_menu_vsync);
			VID_ApplyVSync();
		}
		if (vid_menu_maxfps != vid_menu_original_maxfps)
			Cvar_SetValue("host_maxfps", vid_menu_maxfps);
	}

	VID_Menu_LoadSettings();
	VID_Menu_CheckCursor(VID_Menu_VisibleItems());
}

static void VID_Menu_f (void)
{
	key_dest = key_menu;
	m_state = m_video;
	m_entersound = true;
	video_options_cursor = VID_OPT_FULLSCREEN;
	videomenu.search.len = 0;
	videomenu.search.text[0] = 0;
	VID_Menu_LoadSettings();
	IN_UpdateGrabs();
}

qboolean VID_MenuSearch_OpenItem(int index)
{
	if (!VID_MenuSearch_ItemAvailable(index))
		return false;
	if (m_state != m_video)
		VID_Menu_f();
	else
	{
		videomenu.search.len = 0;
		videomenu.search.text[0] = 0;
		M_TextField_ClearSelection(&fps_field);
	}
	video_options_cursor = index;
	return true;
}

void VID_MenuSearch_LeaveMenu(void)
{
	M_TextField_ClearSelection(&fps_field);
}
static SDL_Cursor *VID_GetCursorForDest(keydest_t dest)
{
	SDL_Cursor *nc;
	qcvm_t *vm;

	if (dest == key_menu)
		vm = &cls.menu_qcvm;
	else if (dest == key_game)
		vm = &cl.qcvm;
	else
		vm = NULL;
	nc = vm?vm->cursorhandle:NULL;

	// Only use custom cursor if cvar is enabled
	if (!nc && custom_cursor && scr_customcursor.value)
		nc = custom_cursor;

	if (dest == key_menu && (M_WantsIBeamCursor() || VID_MenuWantsTextCursor()))
	{
		SDL_Cursor *text_cursor = VID_GetMenuTextCursor();
		if (text_cursor)
			nc = text_cursor;
	}

	return nc;
}

SDL_Cursor *VID_GetGameCursorHandle(void)
{
	return VID_GetCursorForDest(key_game);
}

void VID_UpdateCursor(void)
{
	SDL_Cursor *nc;

	if (key_dest == key_console || key_dest == key_message || (con_forcedup && key_dest != key_menu))
		return;

	nc = VID_GetCursorForDest(key_dest);
	VID_SetCursorHandle(nc);
}

void VID_SetCursorHandle(SDL_Cursor *cursor)
{
	if (vid_cursor == cursor)
		return;

	vid_cursor = cursor;
	if (cursor)	// null is an invalid sdl cursor handle
		SDL_SetCursor(cursor);
	else
		SDL_SetCursor(SDL_GetDefaultCursor());	// doesn't need freeing or anything.
}
void VID_SetCursor(qcvm_t *vm, const char *cursorname, float hotspot[2], float cursorscale)
{
	SDL_Cursor *oldcursor;
	int mark = 0;
	qboolean malloced = false;
	char npath[MAX_QPATH];
	SDL_Surface *surf = NULL;
	byte *imagedata = NULL;
	// QC may omit the hotspot or pass garbage: use the top left corner and the
	// image's own size, as daniel svensson's ezquake does (1cc66c2c)
	const float hotspot_x = hotspot && isfinite(hotspot[0]) ? hotspot[0] : 0;
	const float hotspot_y = hotspot && isfinite(hotspot[1]) ? hotspot[1] : 0;
	if (!(cursorscale > 0) || !isfinite(cursorscale))
		cursorscale = 1;
	if (cursorname && *cursorname)
	{
		enum srcformat fmt;
		int width, height;
		mark = Hunk_LowMark();
		COM_StripExtension(cursorname, npath, sizeof(npath));
		imagedata = Image_LoadImage(npath, &width, &height, &fmt, &malloced);
		if (imagedata && fmt == SRC_RGBA && width > 0 && height > 0)
		{	//simple 32bit RGBA byte-ordered data.
			surf = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, imagedata, width*4);
			// a mod picks the scale, so don't enlarge past 256 pixels
			cursorscale = q_min(cursorscale, q_max(1.f, 256.f / q_max(width, height)));
			if (cursorscale != 1 && surf)
			{	//rescale image by cursorscale
				int nwidth = (int)q_max(1.f, width * cursorscale);
				int nheight = (int)q_max(1.f, height * cursorscale);
				SDL_Surface *scaled = SDL_CreateSurface(nwidth, nheight, SDL_PIXELFORMAT_RGBA32);
				if (scaled)
				{
					SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_NONE); // copy alpha, blending would darken soft edges
					if (!SDL_BlitSurfaceScaled(surf, NULL, scaled, NULL, SDL_SCALEMODE_NEAREST))
					{
						SDL_DestroySurface(scaled);
						scaled = NULL;
					}
				}
				SDL_DestroySurface(surf);
				surf = scaled;
			}
		}
	}

	oldcursor = vm->cursorhandle;
	if (surf)
	{
		// SDL makes no cursor if the hotspot is outside the image: use the nearest edge
		vm->cursorhandle = SDL_CreateColorCursor(surf,
			(int)CLAMP(0.f, hotspot_x, (float)(surf->w - 1)),
			(int)CLAMP(0.f, hotspot_y, (float)(surf->h - 1)));
		SDL_DestroySurface(surf);
	}
	else
		vm->cursorhandle = NULL;

	if (cursorname && *cursorname)
		Hunk_FreeToLowMark(mark);
	if (malloced)
		free(imagedata);

	VID_UpdateCursor();
	if (oldcursor)
	{
		if (vid_cursor == oldcursor)
			VID_SetCursorHandle(NULL); // not replaced while the console or chat is open; switch away before freeing
		Con_ForgetCursor(oldcursor);
		SDL_DestroyCursor(oldcursor);
	}
}

/*
===================
VID_ScaleCursorSurface

Scales a cursor image for the current window size. vid_width and vid_height
keep the windowed size in desktop fullscreen, so ask the window. Returns the
source itself if it already fits, or NULL on failure; the caller owns both.
===================
*/
static SDL_Surface *VID_ScaleCursorSurface (SDL_Surface *source)
{
	const int base_size = 40, base_width = 1920, base_height = 1080;
	const int width = SDL_clamp(base_size * VID_GetCurrentWidth() / base_width, 16, 128);
	const int height = SDL_clamp(base_size * VID_GetCurrentHeight() / base_height, 16, 128);
	SDL_Surface *scaled;

	if (source->w == width && source->h == height)
		return source;

	scaled = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
	if (!scaled || !SDL_BlitSurfaceScaled(source, NULL, scaled, NULL, SDL_SCALEMODE_NEAREST))
	{
		SDL_DestroySurface(scaled);
		return NULL;
	}
#if defined(__APPLE__)
	// cursor sizes are in points; give Retina displays a 2x image
	if (source->w >= width * 2 && source->h >= height * 2)
	{
		SDL_Surface *retina = SDL_CreateSurface(width * 2, height * 2, SDL_PIXELFORMAT_RGBA32);

		if (retina && SDL_BlitSurfaceScaled(source, NULL, retina, NULL, SDL_SCALEMODE_NEAREST))
			SDL_AddSurfaceAlternateImage(scaled, retina);	// takes its own reference
		SDL_DestroySurface(retina);
	}
#endif
	return scaled;
}

/*
===================
LoadCustomCursorImage -- woods #customcursor
===================
*/
void LoadCustomCursorImage (void)
{
	int width, height;
	enum srcformat fmt;
	qboolean malloced;

	if (custom_cursor)
	{
		VID_SetCursorHandle(NULL); // switch away before freeing
		Con_ForgetCursor(custom_cursor);
		SDL_DestroyCursor(custom_cursor);
		custom_cursor = NULL;
	}

	if (!scr_customcursor.value)
		return;

	if (!COM_FileExists("gfx/qssmcursor.png", NULL))
	{
		Con_DPrintf("No cursor image found\n");
		return;
	}

	byte* cursorData = Image_LoadImage("gfx/qssmcursor", &width, &height, &fmt, &malloced);
	if (!cursorData)
	{
		Con_DPrintf("Failed to load cursor image\n");
		return;
	}

	Con_DPrintf("Loaded cursor image: %dx%d\n", width, height);

	SDL_Surface* surface = SDL_CreateSurfaceFrom(
		width, height, SDL_PIXELFORMAT_RGBA32, cursorData, width * 4
	);

	if (!surface)
	{
		Con_DPrintf("Failed to create cursor surface\n");
		if (malloced) free(cursorData);
		return;
	}

	SDL_Surface *scaledSurface = VID_ScaleCursorSurface(surface);
	if (!scaledSurface)
	{
		Con_DPrintf("Failed to scale surface: %s\n", SDL_GetError());
		SDL_DestroySurface(surface);
		if (malloced) free(cursorData);
		return;
	}
	if (scaledSurface != surface)
	{
		SDL_DestroySurface(surface);
		surface = scaledSurface;
	}

	int hotX = (30 * surface->w) / width;
	int hotY = (2 * surface->h) / height;
	hotX = SDL_clamp(hotX, 0, surface->w - 1);
	hotY = SDL_clamp(hotY, 0, surface->h - 1);

	custom_cursor = SDL_CreateColorCursor(surface, hotX, hotY);
	if (custom_cursor)
	{
		VID_UpdateCursor();
		Con_DPrintf("Custom cursor set successfully\n");
	}
	else
	{
		Con_DPrintf("Failed to create custom cursor: %s\n", SDL_GetError());
	}

	SDL_DestroySurface(surface);
	if (malloced) free(cursorData);
}

static SDL_Cursor *LoadCustomSystemCursor (const char *asset, const char *label, SDL_SystemCursor fallback, int hotx, int hoty)
{
	int width, height;
	enum srcformat fmt;
	qboolean malloced;
	char asset_png[MAX_QPATH];
	SDL_Cursor *cursor = NULL;

	if (!scr_customcursor.value)
		return SDL_CreateSystemCursor(fallback);

	q_snprintf(asset_png, sizeof(asset_png), "%s.png", asset);
	if (!COM_FileExists(asset_png, NULL))
	{
		Con_DPrintf("No %s cursor image found, using system cursor\n", label);
		return SDL_CreateSystemCursor(fallback);
	}

	byte* cursorData = Image_LoadImage(asset, &width, &height, &fmt, &malloced);
	if (!cursorData)
	{
		Con_DPrintf("Failed to load %s cursor image\n", label);
		return SDL_CreateSystemCursor(fallback);
	}

	Con_DPrintf("Loaded %s cursor image: %dx%d\n", label, width, height);

	SDL_Surface* surface = SDL_CreateSurfaceFrom(
		width, height, SDL_PIXELFORMAT_RGBA32, cursorData, width * 4
	);

	if (!surface)
	{
		Con_DPrintf("Failed to create %s cursor surface\n", label);
		if (malloced) free(cursorData);
		return SDL_CreateSystemCursor(fallback);
	}

	SDL_Surface *scaledSurface = VID_ScaleCursorSurface(surface);
	if (!scaledSurface)
	{
		Con_DPrintf("Failed to scale %s cursor: %s\n", label, SDL_GetError());
		SDL_DestroySurface(surface);
		if (malloced) free(cursorData);
		return SDL_CreateSystemCursor(fallback);
	}
	if (scaledSurface != surface)
	{
		SDL_DestroySurface(surface);
		surface = scaledSurface;
	}

	if (hotx < 0 || hoty < 0)
	{
		hotx = surface->w / 2;
		hoty = surface->h / 2;
	}
	else
	{
		hotx = (hotx * surface->w) / width;
		hoty = (hoty * surface->h) / height;
		hotx = SDL_clamp(hotx, 0, surface->w - 1);
		hoty = SDL_clamp(hoty, 0, surface->h - 1);
	}

	cursor = SDL_CreateColorCursor(surface, hotx, hoty);
	if (cursor)
	{
		Con_DPrintf("Custom %s cursor created successfully\n", label);
	}
	else
	{
		Con_DPrintf("Failed to create custom %s cursor: %s\n", label, SDL_GetError());
		cursor = SDL_CreateSystemCursor(fallback);
	}

	SDL_DestroySurface(surface);
	if (malloced) free(cursorData);

	return cursor;
}

/*
===================
LoadCustomIBeamCursor -- woods #customcursor
Returns a custom I-beam cursor for console selection, or a system fallback.
===================
*/
SDL_Cursor *LoadCustomIBeamCursor (void)
{
	return LoadCustomSystemCursor("gfx/qssmicursor", "I-beam", SDL_SYSTEM_CURSOR_TEXT, -1, -1);
}

/*
===================
LoadCustomLinkCursor -- woods #customcursor
Returns a custom hand cursor for console links, or a system fallback.
===================
*/
SDL_Cursor *LoadCustomLinkCursor (void)
{
	return LoadCustomSystemCursor("gfx/qssmlinkcursor", "link", SDL_SYSTEM_CURSOR_POINTER, 64, 2);
}

#if defined(_WIN32)
/*
====================
EnableDarkModeForSDLWindow -- woods #darkmode
====================
*/
static void EnableDarkModeForSDLWindow(SDL_Window* window)
{
	if (!window)
		return;

	// Get the native window handle
	HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(window),
		SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
	if (!hwnd) {
		// Invalid window handle
		return;
	}

	// Set immersive dark mode - this is only supported on Windows 10 1903+
	// We'll dynamically load the function to ensure compatibility with older Windows

	BOOL useDarkMode = TRUE;
	const DWORD DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
	const DWORD DWMWA_USE_IMMERSIVE_DARK_MODE_OLD = 19;

	HMODULE dwmapi = LoadLibrary("dwmapi.dll");
	if (dwmapi) {
		typedef HRESULT(WINAPI* DwmSetWindowAttributeFunc)(HWND, DWORD, LPCVOID, DWORD);
		DwmSetWindowAttributeFunc pDwmSetWindowAttribute =
			(DwmSetWindowAttributeFunc)GetProcAddress(dwmapi, "DwmSetWindowAttribute");

		if (pDwmSetWindowAttribute) {
			// Try the newer attribute value first (20 - Windows 10 1903 and later)
			HRESULT hr = pDwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDarkMode, sizeof(useDarkMode));

			// If that failed, try the older value (19 - some interim Windows 10 builds)
			if (FAILED(hr)) {
				// Ignore the result of this call - if it fails, we just don't get dark mode
				pDwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE_OLD, &useDarkMode, sizeof(useDarkMode));
			}
		}

		FreeLibrary(dwmapi);
	}
}
#endif

/* SDL resets the title bar to the system theme when that changes. */
void VID_OnSystemThemeChanged (void)
{
#if defined(_WIN32)
	EnableDarkModeForSDLWindow (draw_context);
#endif
}
