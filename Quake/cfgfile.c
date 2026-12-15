/*
 * cfgfile.c -- misc reads from the config file
 *
 * Copyright (C) 2008-2012  O.Sezer <sezero@users.sourceforge.net>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at
 * your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include <errno.h>

#include "quakedef.h"
#include "q_ctype.h"
#include "cfgfile.h"


static fshandle_t		*cfg_file;

/*
===================
CFG_DiscardRestOfLine -- woods #cfgcomments

if a line exceeded buff, consume the rest up to '\n' so its tail
cannot be read as a separate line on the next FS_fgets call
===================
*/
static void CFG_DiscardRestOfLine (const char *buff, fshandle_t *fh)
{
	int c;

	if (strchr (buff, '\n'))
		return;
	while ((c = FS_fgetc (fh)) != EOF && c != '\n')
		;
}

/*
===================
CFG_StripComment -- woods #cfgcomments

cuts a line at a "//" comment that is not inside quotes,
so lines with a trailing comment are still read correctly
===================
*/
static void CFG_StripComment (char *buff)
{
	qboolean quoted = false;

	for ( ; *buff; buff++)
	{
		if (*buff == '\"')
			quoted = !quoted;
		else if (!quoted && buff[0] == '/' && buff[1] == '/')
		{
			*buff = '\0';
			return;
		}
	}
}

/*
===================
CFG_ReadCvars

used for doing early reads from config.cfg searching the list
of given cvar names for the user-set values. a temporary
solution until we merge a better cvar system.
the num_vars argument must be the exact number of strings in the
array, otherwise I have nothing against going out of bounds.
===================
*/
void CFG_ReadCvars (const char **vars, int num_vars)
{
	char	buff[1024], *tmp;
	int			i, j;

	if (!cfg_file || num_vars < 1)
		return;

	j = 0;

	do {
		i = 0;
		memset (buff, 0, sizeof(buff));
		// we expect a line in the format that Cvar_WriteVariables
		// writes to the config file. although I'm trying to be as
		// much cautious as possible, if the user screws it up by
		// editing it, it's his fault.
		if (FS_fgets(buff, sizeof(buff), cfg_file))
		{
			CFG_DiscardRestOfLine (buff, cfg_file); // woods #cfgcomments
			CFG_StripComment (buff); // woods #cfgcomments
			// remove end-of-line characters
			while (buff[i])
			{
				if (buff[i] == '\r' || buff[i] == '\n')
					buff[i] = '\0';
				// while we're here, replace tabs with spaces
				if (buff[i] == '\t')
					buff[i] = ' ';
				i++;
			}
			// go to the last character
			while (buff[i] == 0 && i > 0)
				i--;
			// remove trailing spaces
			while (i > 0)
			{
				if (buff[i] == ' ')
				{
					buff[i] = '\0';
					i--;
				}
				else
					break;
			}

			// the line must end with a quotation mark
			if (buff[i] != '\"')
				continue;
			buff[i] = '\0';

			for (i = 0; i < num_vars && vars[i]; i++)
			{
				// look for the cvar name + one space
				tmp = strstr(buff, va("%s ",vars[i]));
				if (tmp != buff)
					continue;
				// locate the first quotation mark
				tmp = strchr(buff, '\"');
				if (tmp)
				{
					Cvar_Set (vars[i], tmp + 1);
					j++;
					break;
				}
			}
		}

		if (j == num_vars)
			break;

	} while (!FS_feof(cfg_file) && !FS_ferror(cfg_file));

	FS_rewind (cfg_file);
}

char* CFG_ReadCvarValue (const char* var_name) // woods -- same as CFG_ReadCvars, but lets get a single cvar value #webdl
{
	char buff[1024];
	char* line;
	char* tmp;
	size_t name_len;

	if (!cfg_file || !var_name)
		return NULL;

	name_len = strlen(var_name);

	while (FS_fgets(buff, sizeof(buff), cfg_file)) {
		CFG_DiscardRestOfLine(buff, cfg_file); // woods #cfgcomments
		CFG_StripComment(buff); // woods #cfgcomments

		// Remove end-of-line characters and replace tabs with spaces
		for (int i = 0; buff[i]; i++) {
			if (buff[i] == '\r' || buff[i] == '\n' || buff[i] == '\t')
				buff[i] = ' ';
		}

		// Trim trailing spaces
		int len = strlen(buff);
		while (len > 0 && buff[len - 1] == ' ') {
			buff[len - 1] = '\0';
			len--;
		}

		// Check if the line ends with a quotation mark
		if (len > 0 && buff[len - 1] == '\"') {
			// Remove the ending quotation mark
			buff[len - 1] = '\0';

			// Cvar_WriteVariables prefixes user-defined/seta cvars with "seta ".
			line = buff;
			if (!strncmp(line, "seta ", 5))
				line += 5;

			// More accurate check for the variable name
			if (strncmp(line, var_name, name_len) == 0 && line[name_len] == ' ') {
				// Find the start of the value
				tmp = strchr(line, '\"');
				if (tmp) {
					// Allocate memory for the value
					char* value = (char*)malloc(strlen(tmp + 1) + 1);
					if (value) {
						strcpy(value, tmp + 1);
						FS_rewind(cfg_file);
						return value; // Return the dynamically allocated value
					}
				}
			}
		}
	}

	FS_rewind(cfg_file);
	return NULL; // Variable not found or error in allocation
}

/*
===================
CFG_ReadCvarOverrides

convenience function, reading the "+" command line override
values of cvars in the given list. doesn't do anything with
the config file.
===================
*/
void CFG_ReadCvarOverrides (const char **vars, int num_vars)
{
	char	buff[64];
	int		i, j;

	if (num_vars < 1)
		return;

	buff[0] = '+';

	for (i = 0; i < num_vars; i++)
	{
		q_strlcpy (&buff[1], vars[i], sizeof(buff) - 1);
		j = COM_CheckParm(buff);
		if (j != 0 && j < com_argc - 1)
		{
			if (com_argv[j + 1][0] != '-' && com_argv[j + 1][0] != '+')
				Cvar_Set(vars[i], com_argv[j + 1]);
		}
	}
}

void CFG_CloseConfig (void)
{
	if (cfg_file)
	{
		FS_fclose(cfg_file);
		Z_Free(cfg_file);
		cfg_file = NULL;
	}
}

int CFG_OpenConfig (const char *cfg_name)
{
	fshandle_t file;
	char		effective_name[MAX_QPATH];

	CFG_CloseConfig ();

	COM_ConfigFileEffectivePath(cfg_name, effective_name, sizeof(effective_name));
	if (COM_FOpenFile(effective_name, &file, NULL) < 0)
		return -1;

	cfg_file = (fshandle_t *) Z_Malloc(sizeof(fshandle_t));
	*cfg_file = file;

	return 0;
}

/*
=============================================================================

FOREIGN CONFIG CONVERSION -- woods #cfgconvert

cfg_convert <file> [ezquake|qrack|fte|dp]

Reads an ezQuake, Qrack, FTE or DarkPlaces config and writes configs/<name>_<client>.cfg
(in the game directory root on shareware)
with the settings QSS-M shares: cvars that exist under the same name,
renamed cvars (with value conversion where the scales differ), binds and
aliases whose commands exist here. Lines that do not carry over are listed
in two commented blocks at the end of the file: ones to review (a lost
binding, a value that did not convert) and the other client's own settings.
Passwords are left out of both.

=============================================================================
*/

#define CFGCONV_SRC_EZQUAKE	1
#define CFGCONV_SRC_QRACK	2
#define CFGCONV_SRC_FTE		4
#define CFGCONV_SRC_DP		8
#define CFGCONV_SRC_QW		(CFGCONV_SRC_EZQUAKE | CFGCONV_SRC_FTE)
#define CFGCONV_SRC_ANY		(CFGCONV_SRC_QW | CFGCONV_SRC_QRACK | CFGCONV_SRC_DP)
#define CFGCONV_AMBIGUOUS	"differs between clients: give ezquake, qrack, fte or dp"

#define CFGCONV_MAX_ARGS	4	// command, optional set prefix, key or name, value
#define CFGCONV_MAX_TOKEN	1024
#define CFGCONV_MAX_LINE	4096
#define CFGCONV_MAX_ALIASES	1024
#define CFGCONV_MAX_INPUT	(1 << 21)	// FTE saves help text after each cvar; output has its own limit

typedef enum
{
	CFGXF_NONE,		// copy the value
	CFGXF_PERCENT,	// 0..1 fraction -> 0..100 percent
	CFGXF_COLOR,	// "r g b" (bytes), "#rrggbb" or a palette index -> 0xRRGGBB
	CFGXF_CROSSHAIR,	// translate the clients' shared shape numbering
	CFGXF_PACKED_COLOR,	// both player colors in one cvar
	CFGXF_CROSSHAIR_FTE,	// FTE shares only off and the charset plus
	CFGXF_CROSSHAIR_DP,	// DarkPlaces built-in image numbers
	CFGXF_DP_CHANNEL,	// one of three normalized crosshair color components
	CFGXF_DP_CLOCK,	// local time on/off
	CFGXF_DP_SAMPLES,	// one sample means no MSAA
	CFGXF_PIXELS8,	// FTE crosshair size in pixels -> scale (8 pixels = 1)
	CFGXF_TEXMODE,	// FTE n/l letter codes -> GL_ filter name
	CFGXF_SKYCOLOR,	// FTE r_fastskycolour: a constant colour, so 0 is black (empty here means the sky's average)
	CFGXF_KHZ,		// 11/22/44/48 kHz (or Hz above 1000) -> sample rate
	CFGXF_SKY,		// skybox cvar -> sky command
	CFGXF_MLOOK,	// freelook 0/1 -> -mlook/+mlook
	CFGXF_GAMMA,	// per client gamma curve -> QSS-M pow (x, gamma) * contrast
	CFGXF_CONTRAST,	// per client contrast, which can depend on the file's gamma
	CFGXF_BOOL,		// any nonzero level -> 1
	CFGXF_BIT1,		// bit 1 of a client bitmask -> 0/1
	CFGXF_ONOFF,	// a client switch for a QSS-M strength: 0 stays 0, on keeps the QSS-M default
	CFGXF_INVERT,	// a "no" switch -> the QSS-M "yes" switch
	CFGXF_NONZERO,	// 0 means "automatic" or "desktop size" there, so it is not copied
	CFGXF_EZCLOCK,	// ezQuake clock mode -> scr_clock mode
	CFGXF_RENDERSCALE,	// fractional render scale -> r_scale divisor
	CFGXF_BACKSPEED,	// FTE: an empty backward speed follows the forward speed
	CFGXF_DIFFERENT	// same name, different meaning: not copied
} cfgconv_xform_t;

typedef struct
{
	const char		*from;
	const char		*to;
	int				sources;
	cfgconv_xform_t	xform;
} cfgconv_rename_t;

#define CFGCONV_SRC_NQ	(CFGCONV_SRC_EZQUAKE | CFGCONV_SRC_QRACK)	// Quake-style gamma and crosshair numbering
#define CFGCONV_SRC_FTEDP	(CFGCONV_SRC_FTE | CFGCONV_SRC_DP)
#define CFGCONV_SRC_QRFTE	(CFGCONV_SRC_QRACK | CFGCONV_SRC_FTE)

/* checked against each client's own source: ezQuake (src/), Qrack, DarkPlaces
 * and FTE (engine/, including its alias names). source-specific entries come before
 * shared ones of the same name */
static const cfgconv_rename_t cfgconv_renames[] =
{
	// FTE: same names as ezQuake with other units, or its own spellings
	{ "crosshair",				"crosshair",				CFGCONV_SRC_FTE,		CFGXF_CROSSHAIR_FTE },
	{ "crosshairsize",			"scr_crosshairscale",		CFGCONV_SRC_FTE,		CFGXF_PIXELS8 },
	{ "gl_texturemode",			"gl_texturemode",			CFGCONV_SRC_FTE,		CFGXF_TEXMODE },
	{ "r_texturemode",			"gl_texturemode",			CFGCONV_SRC_FTE,		CFGXF_TEXMODE },
	{ "r_fastskycolour",		"r_fastskycolor",			CFGCONV_SRC_FTE,		CFGXF_SKYCOLOR },
	{ "cl_run",					"cl_alwaysrun",				CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "cl_backspeed",			"cl_backspeed",				CFGCONV_SRC_FTE,		CFGXF_BACKSPEED },
	{ "snd_mixahead",			"_snd_mixahead",			CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "musicvolume",			"bgmvolume",				CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "gl_maxdist",				"gl_farclip",				CFGCONV_SRC_FTE,		CFGXF_NONZERO },	// 0 is infinite there
	{ "r_clear",				"gl_clear",					CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "vid_triplebuffer",		"gl_triplebuffer",			CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "vid_multisample",		"vid_fsaa",					CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "r_fxaa",					"vid_fxaa",					CFGCONV_SRC_FTEDP,		CFGXF_BOOL },
	{ "r_renderscale",			"r_scale",					CFGCONV_SRC_FTE,		CFGXF_RENDERSCALE },
	{ "vid_conautoscale",		"scr_conscale",				CFGCONV_SRC_FTE,		CFGXF_NONZERO },
	{ "cl_sbaralpha",			"scr_sbaralpha",			CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "r_fb_bmodels",			"gl_fullbrights",			CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "r_nolerp",				"r_lerpmodels",				CFGCONV_SRC_FTE,		CFGXF_INVERT },
	{ "r_temporalscenecache",	"r_scenecache",				CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "gl_conback",				"scr_conback",				CFGCONV_SRC_FTE,		CFGXF_NONE },	// both an image name
	{ "s_precache",				"precache",					CFGCONV_SRC_FTE,		CFGXF_NONE },
	{ "s_show",					"snd_show",					CFGCONV_SRC_FTE,		CFGXF_NONE },

	// DarkPlaces
	{ "cl_maxidlefps",			"cl_idlefps",				CFGCONV_SRC_DP,			CFGXF_NONE },
	{ "cl_showfps",				"scr_showfps",				CFGCONV_SRC_DP,			CFGXF_BOOL },
	{ "cl_showspeed",			"scr_showspeed",			CFGCONV_SRC_DP,			CFGXF_BOOL },	// units there, display style here
	{ "cl_showtime",			"scr_clock",				CFGCONV_SRC_DP,			CFGXF_DP_CLOCK },
	{ "cl_showdate",			"scr_clock",				CFGCONV_SRC_DP,			CFGXF_DP_CLOCK },
	{ "con_notify",			"con_notifylines",			CFGCONV_SRC_DP,			CFGXF_NONE },
	{ "con_notify",				"con_notify",				CFGCONV_SRC_EZQUAKE,	CFGXF_DIFFERENT },	// a switch there
	{ "scr_conheight",			"scr_consize",				CFGCONV_SRC_DP,			CFGXF_NONE },
	{ "sbar_alpha_bg",			"scr_sbaralpha",			CFGCONV_SRC_DP,			CFGXF_NONE },
	{ "crosshair",				"crosshair",				CFGCONV_SRC_DP,			CFGXF_CROSSHAIR_DP },
	{ "crosshair_size",			"scr_crosshairscale",		CFGCONV_SRC_DP,			CFGXF_NONE },
	{ "crosshair_color_alpha",	"scr_crosshairalpha",		CFGCONV_SRC_DP,			CFGXF_NONE },
	{ "crosshair_color_red",	"scr_crosshaircolor",		CFGCONV_SRC_DP,			CFGXF_DP_CHANNEL },
	{ "crosshair_color_green",	"scr_crosshaircolor",		CFGCONV_SRC_DP,			CFGXF_DP_CHANNEL },
	{ "crosshair_color_blue",	"scr_crosshaircolor",		CFGCONV_SRC_DP,			CFGXF_DP_CHANNEL },
	{ "vid_samples",			"vid_fsaa",					CFGCONV_SRC_DP,			CFGXF_DP_SAMPLES },
	{ "vid_refreshrate",		"vid_refreshrate",			CFGCONV_SRC_DP,			CFGXF_NONZERO },
	{ "r_viewscale",			"r_scale",					CFGCONV_SRC_DP,			CFGXF_RENDERSCALE },
	{ "r_fullbrights",			"gl_fullbrights",			CFGCONV_SRC_DP,			CFGXF_NONE },
	{ "r_shadows",				"r_shadows",				CFGCONV_SRC_DP,			CFGXF_BOOL },	// 2 selects a direction there
	{ "r_shadows",				"r_shadows",				CFGCONV_SRC_NQ | CFGCONV_SRC_FTE, CFGXF_NONE },
	{ "cl_particles",			"r_particles",				CFGCONV_SRC_DP,			CFGXF_BOOL },
	{ "snd_speed",				"snd_mixspeed",				CFGCONV_SRC_DP,			CFGXF_KHZ },

	// ezQuake's own names
	{ "gl_turbalpha",			"r_wateralpha",				CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "r_lerpframes",			"r_lerpmodels",				CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "r_farclip",				"gl_farclip",				CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "vid_conscale",			"scr_conscale",				CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "cl_savehistory",			"con_savehistory",			CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "vid_framebuffer_fxaa",	"vid_fxaa",					CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "vid_framebuffer_multisample", "vid_fsaa",			CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "cl_clock",				"scr_clock",				CFGCONV_SRC_EZQUAKE,	CFGXF_EZCLOCK },
	{ "gl_outline",				"r_outline",				CFGCONV_SRC_EZQUAKE,	CFGXF_BIT1 },	// bit 1 is model outlines
	{ "scr_autoid",				"scr_autoid",				CFGCONV_SRC_EZQUAKE,	CFGXF_BOOL },	// detail levels there
	{ "gl_caustics",			"gl_caustics",				CFGCONV_SRC_EZQUAKE,	CFGXF_ONOFF },	// a switch there, a strength here
	{ "scr_conback",			"scr_conback",				CFGCONV_SRC_EZQUAKE,	CFGXF_DIFFERENT },	// a mode there, an image here
	{ "r_skywind",				"r_skywind",				CFGCONV_SRC_EZQUAKE,	CFGXF_DIFFERENT },	// a speed there, a direction spec here

	// Qrack's own names
	{ "host_maxfps",			"host_maxfps",				CFGCONV_SRC_QRACK,		CFGXF_DIFFERENT },	// cl_maxfps is the limiter there
	{ "gl_conalpha",			"scr_conalpha",				CFGCONV_SRC_QRACK,		CFGXF_NONE },
	{ "show_ping",				"scr_ping",					CFGCONV_SRC_QRACK,		CFGXF_NONE },
	{ "scr_drawautoids",		"scr_autoid",				CFGCONV_SRC_QRACK,		CFGXF_BOOL },

	// brightness: ezQuake, Qrack and the QSS-M GLSL path compute
	// pow (x * contrast, gamma); FTE and DP compute pow (x, 1 / gamma) * contrast
	{ "gl_gamma",				"gamma",					CFGCONV_SRC_NQ,			CFGXF_GAMMA },
	{ "gamma",					"gamma",					CFGCONV_SRC_ANY,		CFGXF_GAMMA },
	{ "v_gamma",				"gamma",					CFGCONV_SRC_FTEDP,		CFGXF_GAMMA },
	{ "gl_contrast",			"contrast",					CFGCONV_SRC_NQ,			CFGXF_CONTRAST },
	{ "contrast",				"contrast",					CFGCONV_SRC_ANY,		CFGXF_CONTRAST },
	{ "v_contrast",				"contrast",					CFGCONV_SRC_FTEDP,		CFGXF_CONTRAST },

	// frame rate and display
	{ "cl_maxfps",				"host_maxfps",				CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "pq_maxfps",				"host_maxfps",				CFGCONV_SRC_QRACK,		CFGXF_NONE },
	{ "vid_displayfrequency",	"vid_refreshrate",			CFGCONV_SRC_NQ,			CFGXF_NONE },
	{ "vid_win_borderless",		"vid_borderless",			CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "vid_usedesktopres",		"vid_desktopfullscreen",	CFGCONV_SRC_EZQUAKE,	CFGXF_NONE },
	{ "vid_width",				"vid_width",				CFGCONV_SRC_ANY,		CFGXF_NONZERO },
	{ "vid_height",				"vid_height",				CFGCONV_SRC_ANY,		CFGXF_NONZERO },
	{ "vid_bpp",				"vid_bpp",					CFGCONV_SRC_ANY,		CFGXF_NONZERO },
	{ "vid_conwidth",			"scr_conwidth",				CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "default_fov",			"fov",						CFGCONV_SRC_ANY,		CFGXF_NONE },

	// hud and console
	{ "show_fps",				"scr_showfps",				CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "pq_drawfps",				"scr_showfps",				CFGCONV_SRC_QRACK,		CFGXF_NONE },
	{ "show_speed",				"scr_showspeed",			CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "_con_notifylines",		"con_notifylines",			CFGCONV_SRC_ANY,		CFGXF_NONE },

	// crosshair
	{ "crosshair",				"crosshair",				CFGCONV_SRC_NQ,			CFGXF_CROSSHAIR },
	{ "crosshaircolor",			"scr_crosshaircolor",		CFGCONV_SRC_ANY,		CFGXF_COLOR },
	{ "crosshairsize",			"scr_crosshairscale",		CFGCONV_SRC_NQ,			CFGXF_NONE },
	{ "crosshairalpha",			"scr_crosshairalpha",		CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "cl_crossx",				"scr_crosshair_x",			CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "cl_crossy",				"scr_crosshair_y",			CFGCONV_SRC_ANY,		CFGXF_NONE },

	// view blends
	{ "v_contentblend",			"gl_cshiftpercent_contents",	CFGCONV_SRC_ANY,	CFGXF_PERCENT },
	{ "v_damagecshift",			"gl_cshiftpercent_damage",		CFGCONV_SRC_ANY,	CFGXF_PERCENT },
	{ "v_bonusflash",			"gl_cshiftpercent_bonus",		CFGCONV_SRC_ANY,	CFGXF_PERCENT },
	{ "cl_bonusflash",			"gl_cshiftpercent_bonus",		CFGCONV_SRC_ANY,	CFGXF_PERCENT },
	// QSS-M has one powerup blend scale, so per-powerup settings are skipped.

	// world and models
	{ "gl_anisotropy",			"gl_texture_anisotropy",	CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "gl_fb_bmodels",			"gl_fullbrights",			CFGCONV_SRC_ANY,		CFGXF_NONE },
	{ "gl_interpolate_animation", "r_lerpmodels",			CFGCONV_SRC_QRACK,		CFGXF_NONE },
	{ "gl_interpolate_transform", "r_lerpmove",				CFGCONV_SRC_QRACK,		CFGXF_NONE },
	{ "r_skycolor",				"r_fastskycolor",			CFGCONV_SRC_ANY,		CFGXF_COLOR },
	{ "r_skyname",				"sky",						CFGCONV_SRC_ANY,		CFGXF_SKY },
	{ "r_skybox",				"sky",						CFGCONV_SRC_ANY,		CFGXF_SKY },
	{ "r_teamskincolor",		"gl_teamcolor",				CFGCONV_SRC_EZQUAKE,	CFGXF_COLOR },
	{ "r_enemyskincolor",		"gl_enemycolor",			CFGCONV_SRC_EZQUAKE,	CFGXF_COLOR },
	{ "_cl_color",				"_cl_color",				CFGCONV_SRC_QRACK | CFGCONV_SRC_DP,	CFGXF_PACKED_COLOR },
	{ "cl_rocket2grenade",		"cl_r2g",					CFGCONV_SRC_ANY,		CFGXF_NONE },

	// input
	{ "freelook",				"+mlook",					CFGCONV_SRC_QW | CFGCONV_SRC_DP,	CFGXF_MLOOK },
	{ "m_look",					"+mlook",					CFGCONV_SRC_QRACK,		CFGXF_MLOOK },

	// sound
	{ "s_khz",					"snd_mixspeed",				CFGCONV_SRC_QW,			CFGXF_KHZ },
	{ "snd_khz",				"snd_mixspeed",				CFGCONV_SRC_QRFTE,		CFGXF_KHZ },
	{ "s_volume",				"volume",					CFGCONV_SRC_QW,			CFGXF_NONE },
	{ "s_ambientlevel",			"ambient_level",			CFGCONV_SRC_QW,			CFGXF_NONE },
	{ "s_ambientfade",			"ambient_fade",				CFGCONV_SRC_QW,			CFGXF_NONE },
	{ "s_mixahead",				"_snd_mixahead",			CFGCONV_SRC_QW,			CFGXF_NONE },
	{ "s_noextraupdate",		"snd_noextraupdate",		CFGCONV_SRC_QW,			CFGXF_NONE },
	{ "s_loadas8bit",			"loadas8bit",				CFGCONV_SRC_QW,			CFGXF_NONE },
};

/* values other lines need: contrast depends on the file's gamma */
static const char *const cfgconv_prescan_names[] =
{
	"gl_gamma", "gamma", "v_gamma", "v_gammainverted", "cl_forwardspeed",
};

/* same-named cvars that belong to the server or the session rather than the
 * player's setup, or that mean something else here */
static const char *const cfgconv_skip_cvars[] =
{
	"deathmatch", "teamplay", "coop", "skill", "fraglimit", "timelimit",
	"hostname", "pausable", "noexit", "samelevel", "password", "rcon_password",
	"rcon_address", "registered", "cmdline", "developer", "host_framerate",
	"host_timescale", "host_speeds", "r_norefresh", "max_edicts", "gamecfg",
	"savedgamecfg", "campaign", "horde", "nomonsters",
	// QuakeC scratch state
	"temp1", "saved1", "saved2", "saved3", "saved4", "scratch1", "scratch2", "scratch3", "scratch4",
	// how this engine identifies itself and finds servers (FTE saves its own)
	"com_protocolname",
	// curated model lists, which other clients leave empty or use differently
	"r_nolerp_list", "r_noshadow_list", "r_nooutline_list", "r_models_light_desat_list",
};

/* prefixes of server physics and network setup, skipped like sv_ */
static const char *const cfgconv_skip_prefixes[] =
{
	"sv_", "pm_", "net_master", "net_ice_",
	// how each client saves its own config: FTE's and ezQuake's
	// cfg_save_aliases 0 would stop QSS-M saving aliases
	"cfg_",
};

/* commands kept at the top level of a converted file (anything a bind or an
 * alias runs only needs to exist) */
static const char *const cfgconv_top_commands[] =
{
	"unalias", "color", "sky", "echo", "+mlook", "-mlook",
};

/* commands whose first argument is a setting name */
static const char *const cfgconv_cvar_commands[] =
{
	"toggle", "cycle", "inc", "reset",
};

/* left/right modifier keys collapse onto the single key QSS-M has */
static const char *const cfgconv_keymap[][2] =
{
	{ "LCTRL", "CTRL" },	{ "RCTRL", "CTRL" },
	{ "LALT", "ALT" },		{ "RALT", "ALT" },
	{ "LSHIFT", "SHIFT" },	{ "RSHIFT", "SHIFT" },
};

/* FTE (engine/client/keys.c) and DarkPlaces (keys.c) key aliases.
 * Start, Back and Guide stay fixed here, and thumbstick directions have no key. */
static const char *const cfgconv_key_aliases[][2] =
{
	{ "GP_A", "ABUTTON" },				{ "GP_B", "BBUTTON" },
	{ "GP_X", "XBUTTON" },				{ "GP_Y", "YBUTTON" },
	{ "GP_CROSS", "ABUTTON" },			{ "GP_CIRCLE", "BBUTTON" },
	{ "GP_SQUARE", "XBUTTON" },			{ "GP_TRIANGLE", "YBUTTON" },
	{ "GP_LSHOULDER", "LSHOULDER" },	{ "GP_RSHOULDER", "RSHOULDER" },
	{ "GP_LTRIGGER", "LTRIGGER" },		{ "GP_RTRIGGER", "RTRIGGER" },
	{ "GP_LTHUMB", "LTHUMB" },			{ "GP_RTHUMB", "RTHUMB" },
	{ "GP_DPAD_UP", "DPAD_UP" },		{ "GP_DPAD_DOWN", "DPAD_DOWN" },
	{ "GP_DPAD_LEFT", "DPAD_LEFT" },	{ "GP_DPAD_RIGHT", "DPAD_RIGHT" },
	{ "GP_SHARE", "MISC1" },			{ "GP_MIC", "MISC1" },
	{ "GP_PADDLE1", "PADDLE1" },		{ "GP_PADDLE2", "PADDLE2" },
	{ "GP_PADDLE3", "PADDLE3" },		{ "GP_PADDLE4", "PADDLE4" },
	{ "GP_TOUCHPAD", "TOUCHPAD" },

	{ "KP_MULTIPLY", "KP_STAR" },		{ "KP_DIVIDE", "KP_SLASH" },
	{ "APOSTROPHE", "'" },				{ "BACKSLASH", "\\" },
	{ "X360_A", "ABUTTON" },			{ "X360_B", "BBUTTON" },
	{ "X360_X", "XBUTTON" },			{ "X360_Y", "YBUTTON" },
	{ "X360_LEFT_SHOULDER", "LSHOULDER" }, { "X360_RIGHT_SHOULDER", "RSHOULDER" },
	{ "X360_LEFT_TRIGGER", "LTRIGGER" }, { "X360_RIGHT_TRIGGER", "RTRIGGER" },
	{ "X360_LEFT_THUMB", "LTHUMB" },	{ "X360_RIGHT_THUMB", "RTHUMB" },
	{ "X360_DPAD_UP", "DPAD_UP" },		{ "X360_DPAD_DOWN", "DPAD_DOWN" },
	{ "X360_DPAD_LEFT", "DPAD_LEFT" },	{ "X360_DPAD_RIGHT", "DPAD_RIGHT" },
};

typedef struct
{
	int			source;
	char		aliases[CFGCONV_MAX_ALIASES][MAX_ALIAS_NAME];
	int			numaliases;
	qboolean	probing_aliases;
	signed char	key_owner[MAX_BINDMAPS][MAX_KEYS];	// 0 free, -1 bound by name, else 1 + cfgconv_keymap index

	char		defined[CFGCONV_MAX_ALIASES][MAX_ALIAS_NAME];	// every alias the file defines
	int			numdefined;
	char		blocked[CFGCONV_MAX_ALIASES][MAX_ALIAS_NAME];	// +/- halves whose other half fails
	int			numblocked;

	char		converted[CMD_BUFFER_SIZE / 2];
	char		review_log[CMD_BUFFER_SIZE / 8];	// what the player may miss
	char		unused_log[CMD_BUFFER_SIZE / 8];	// what QSS-M has no use for
	size_t		converted_len, review_len, unused_len;
	qboolean	output_full;
	int			kept, renamed, partial;
	int			review, unused, redacted, omitted[2];
	int			ez_hits, qr_hits, fte_hits, dp_hits;
	qboolean	saw_command, starts_unbindall, dp_saved;

	// final values of settings that change how others convert
	int			dp_rgb[3], dp_channels;
	int			dp_clock[2], dp_clock_lines;	// cl_showtime, cl_showdate
	qboolean	dp_clock_12h;		// cl_showtime_format uses a 12-hour clock
	qboolean	dp_seen_sbaralpha, dp_seen_conalpha;
	double		dp_crosshair;
	double		gamma;			// < 0 when the file has none
	qboolean	gamma_inverted;	// FTE v_gammainverted
	char		forwardspeed[32];
} cfgconv_t;

typedef struct
{
	int		argc;
	char	argv[CFGCONV_MAX_ARGS][CFGCONV_MAX_TOKEN];
	char	rest1[CFGCONV_MAX_LINE];	// text after argv[0], as written
	char	rest2[CFGCONV_MAX_LINE];	// text after argv[1], as written
} cfgconv_args_t;

static void CFGConv_Tokenize (const char *text, cfgconv_args_t *args)
{
	args->argc = 0;
	while (args->argc < CFGCONV_MAX_ARGS)
	{
		text = COM_Parse (text);
		if (!text)
			break;
		q_strlcpy (args->argv[args->argc++], com_token, CFGCONV_MAX_TOKEN);
	}
}

static qboolean CFGConv_InList (const char *name, const char *const *list, int count)
{
	int i;

	for (i = 0; i < count; i++)
		if (!q_strcasecmp (name, list[i]))
			return true;
	return false;
}

static qboolean CFGConv_IsAlias (const cfgconv_t *ctx, const char *name)
{
	int i;

	for (i = 0; i < ctx->numaliases; i++)
		if (!q_strcasecmp (ctx->aliases[i], name))
			return true;
	return Cmd_AliasExists (name);
}

static qboolean CFGConv_NameIn (const char (*list)[MAX_ALIAS_NAME], int count, const char *name)
{
	int i;

	for (i = 0; i < count; i++)
		if (!q_strcasecmp (list[i], name))
			return true;
	return false;
}

/* a setting that holds a password. QuakeWorld clients keep join, spectator
 * and QTV passwords in cvars QSS-M lacks, so go by name as well as by flag */
static qboolean CFGConv_Credential (const char *name, const cvar_t *var)
{
	return (var && (var->flags & CVAR_SECRET)) || q_strcasestr (name, "password") ||
		(!var && (!q_strcasecmp (name, "spectator") || q_strcasestr (name, "passwd")));
}

/* any word of a line, a bind or alias body included, that names a password:
 * setinfo password, a password command in a bind, an if that tests one */
static qboolean CFGConv_Sensitive (const char *text)
{
	char word[CFGCONV_MAX_TOKEN], previous[16] = "";
	size_t len;

	while (*text)
	{
		len = strspn (text, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
		if (!len)
		{
			// a word after ; or a quote starts a command again
			if (strchr (";\"\n", *text))
				previous[0] = 0;
			text++;
			continue;
		}
		q_strlcpy (word, text, q_min (len + 1, sizeof(word)));
		text += len;
		if (q_strcasestr (word, "password") || q_strcasestr (word, "passwd"))
			return true;
		// spectator is also an everyday word, so only as the name of a setting
		if (!q_strcasecmp (word, "spectator") && (!previous[0] || !q_strcasecmp (previous, "setinfo") ||
			!q_strcasecmp (previous, "set") || !q_strcasecmp (previous, "seta") || !q_strcasecmp (previous, "setu")))
			return true;
		{
			const cvar_t *var = Cvar_FindVar (word);
			if (var && (var->flags & CVAR_SECRET))
				return true;
		}
		q_strlcpy (previous, word, sizeof(previous));
	}
	return false;
}

qboolean CFG_IsCredential (const char *name)
{
	return CFGConv_Credential (name, Cvar_FindVar (name));
}

qboolean CFG_MentionsCredential (const char *text)
{
	return CFGConv_Sensitive (text);
}

/* review: the player may miss it (a lost binding or a value that did not
 * convert); otherwise QSS-M has no use for it */
static void CFGConv_Report (cfgconv_t *ctx, const char *line, const char *why, qboolean review)
{
	char *log = review ? ctx->review_log : ctx->unused_log;
	size_t *used = review ? &ctx->review_len : &ctx->unused_len;
	size_t remaining = (review ? sizeof(ctx->review_log) : sizeof(ctx->unused_log)) - *used;
	int len;

	if (CFGConv_Sensitive (line))
		line = "[redacted]";
	len = q_snprintf (log + *used, remaining, "// %.200s (%s)\n", line, why);
	if (len < 0 || (size_t) len >= remaining)
	{
		log[*used] = 0;
		ctx->omitted[review]++;
		return;
	}
	*used += len;
}

/* the text after the first n tokens, as written: COM_Parse splits on
 * punctuation such as ' and :, which a rebuilt line would space apart.
 * A value that is one quoted string loses its quotes. DP bind and alias
 * bodies can contain decoded inner quotes, which CFGConv_Script still needs. */
static void CFGConv_RawArgs (const char *text, int n, char *out, size_t outsize, qboolean dp_body)
{
	size_t len;

	while (n-- > 0 && text)
		text = COM_Parse (text);
	if (!text)
	{
		*out = 0;
		return;
	}
	while (*text && (unsigned char) *text <= ' ')
		text++;
	q_strlcpy (out, text, outsize);
	len = strlen (out);
	while (len && (unsigned char) out[len - 1] <= ' ')
		out[--len] = 0;
	if (len >= 2 && out[0] == '"' && out[len - 1] == '"' && (dp_body || !memchr (out + 1, '"', len - 2)))
	{
		memmove (out, out + 1, len - 2);
		out[len - 2] = 0;
	}
}

static qboolean CFGConv_Number (const char *s, double *value)
{
	char *end;

	errno = 0;
	*value = strtod (s, &end);
	return !errno && end != s && end[strspn (end, " \t")] == 0 && isfinite (*value);
}

static qboolean CFGConv_Color (const char *value, char *out, size_t outsize)
{
	value += strspn (value, " \t");
	if (!*value)
	{
		*out = 0;	// empty means "use the default"
		return true;
	}
	if (value[0] == '#' || !q_strncasecmp (value, "0x", 2))
	{
		value += value[0] == '#' ? 1 : 2;
		if (strlen (value) != 6 || strspn (value, "0123456789abcdefABCDEF") != 6)
			return false;
		q_snprintf (out, outsize, "0x%s", value);
		return true;
	}
	else
	{
		int c[3], n = 0;
		while (*value && n < 3)
		{
			char *end;
			long channel = strtol (value, &end, 10);
			if (end == value || channel < 0 || channel > 255 || (*end && *end != ' ' && *end != '\t'))
				return false;
			c[n++] = (int) channel;
			value = end + strspn (end, " \t");
		}
		if (*value)
			return false;
		if (n == 1)
		{
			const byte *pal;
			if (isDedicated)
				return false;	// the palette is loaded with the renderer
			pal = (const byte *) &d_8to24table[c[0]];
			q_snprintf (out, outsize, "0x%02x%02x%02x", pal[0], pal[1], pal[2]);
		}
		else if (n == 3)
			q_snprintf (out, outsize, "0x%02x%02x%02x", c[0], c[1], c[2]);
		else
			return false;
		return true;
	}
}

/* FTE's gl_texturemode codes, read as FTE does: one letter sets the mag
 * and min filters with no mipmaps, two letters are mag/min then mip, and
 * three are mag, mip ('.' for none), min. QSS-M takes the three-letter
 * form itself, so the others are expanded to it. GL_ names pass. */
static qboolean CFGConv_TextureMode (const char *value, char *out, size_t outsize)
{
	size_t len = strlen (value), i;
	char code[4];

	if (!q_strncasecmp (value, "GL_", 3))
	{
		// the names gl_texturemode accepts; every n/l letter code below is one
		static const char *const names[] =
		{
			"GL_NEAREST", "GL_NEAREST_MIPMAP_NEAREST", "GL_NEAREST_MIPMAP_LINEAR",
			"GL_LINEAR", "GL_LINEAR_MIPMAP_NEAREST", "GL_LINEAR_MIPMAP_LINEAR",
		};
		for (i = 0; i < Q_COUNTOF(names); i++)
			if (!q_strcasecmp (value, names[i]))
			{
				q_strlcpy (out, names[i], outsize);
				return true;
			}
		return false;
	}
	if (len < 1 || len > 3)
		return false;
	for (i = 0; i < len; i++)
		if (!strchr ("nlNL", value[i]) && !(len == 3 && i == 1 && value[i] == '.'))
			return false;
	code[0] = q_tolower (value[0]);
	code[1] = len == 1 ? '.' : q_tolower (value[1]);
	code[2] = len == 3 ? q_tolower (value[2]) : code[0];
	code[3] = 0;
	q_strlcpy (out, code, outsize);
	return true;
}

/* converts one command (no ';' or newline) into out; false with *why set
 * when it does not carry over. nested commands come from a bind or alias. */
static qboolean CFGConv_Command (cfgconv_t *ctx, const char *text, qboolean nested,
								 char *out, size_t outsize, const char **why);

static qboolean CFGConv_Script (cfgconv_t *ctx, const char *script, char *out, size_t outsize,
								qboolean *partial, const char **why)
{
	char		segment[CFGCONV_MAX_LINE];
	char		converted[CMD_EXEC_LINE_SIZE];
	const char	*p = script;
	size_t		len, used = 0;

	*out = 0;
	*partial = false;
	while (*p)
	{
		qboolean quoted = false;
		const char *reason;

		// a comment hides the ';' inside it, as it does where the
		// line came from, so those commands must stay hidden
		for (len = 0; *p && (*p != ';' || quoted); p++)
		{
			if (!quoted && *p == '/' && (p[1] == '/' || p[1] == '*') &&
				(!len || (unsigned char) segment[len - 1] <= ' '))
			{
				const char *end = p[1] == '*' ? strstr (p + 2, "*/") : NULL;

				if (!end)
				{
					p += strlen (p) - 1;	// the rest of the body
					continue;
				}
				p = end + 1;
				if (len < sizeof(segment) - 1)
					segment[len++] = ' ';
				continue;
			}
			if (*p == '"')
				quoted = !quoted;
			if (len < sizeof(segment) - 1)
				segment[len++] = *p;
		}
		while (len && (unsigned char) segment[len - 1] <= ' ' && !quoted)
			len--;	// the space before a comment
		segment[len] = 0;
		if (*p == ';')
			p++;

		if (CFGConv_Command (ctx, segment, true, converted, sizeof(converted), &reason))
		{
			len = strlen (converted);
			if (used + (used ? 2 : 0) + len >= outsize)
			{
				*why = "body too long";
				return false;
			}
			if (used)
			{
				out[used++] = ';';
				out[used++] = ' ';
			}
			memcpy (out + used, converted, len + 1);
			used += len;
		}
		else if (strcmp (reason, "empty"))
		{
			if (!ctx->probing_aliases)
			{
				CFGConv_Report (ctx, segment, reason, true);
				ctx->redacted += !strcmp (reason, "credential");
			}
			*partial = true;
		}
	}
	*why = *partial ? "no compatible commands in body (see above)" : "empty body";
	return used != 0;
}

static qboolean CFGConv_Value (const char *name, const char *value, qboolean nested,
							  char *out, size_t outsize, const char **why)
{
	int len;

	// The engine does not escape quotes inside the outer bind/alias string.
	if (strchr (value, '"') || (nested && (!*value || strpbrk (value, " \t(){}';") || strstr (value, "//"))))
	{
		*why = "value needs unsupported quoting";
		return false;
	}
	len = q_snprintf (out, outsize, nested ? "%s %s" : "%s \"%s\"", name, value);
	if (len < 0 || (size_t) len >= outsize)
	{
		*why = "command too long";
		return false;
	}
	return true;
}

/* *ambiguous is set when the client is unknown and the clients give the
 * name different meanings (crosshair numbering, crosshairsize units) */
static const cfgconv_rename_t *CFGConv_FindRename (const cfgconv_t *ctx, const char *name, qboolean *ambiguous)
{
	const cfgconv_rename_t *found = NULL;
	int i;

	*ambiguous = false;
	for (i = 0; i < (int) Q_COUNTOF(cfgconv_renames); i++)
	{
		const cfgconv_rename_t *r = &cfgconv_renames[i];
		if (!(r->sources & ctx->source) || q_strcasecmp (r->from, name))
			continue;
		if (ctx->source != CFGCONV_SRC_ANY || r->sources == CFGCONV_SRC_ANY)
			return r;	// known client, or one meaning for all of them
		if (found && (found->xform != r->xform || q_strcasecmp (found->to, r->to)))
		{
			*ambiguous = true;
			return NULL;
		}
		found = r;
	}
	return found;
}

static qboolean CFGConv_Rename (cfgconv_t *ctx, const cfgconv_rename_t *r, const cfgconv_args_t *args,
								qboolean nested, char *out, size_t outsize, const char **why)
{
	const char *value = args->rest1;
	char conv[32];
	double number, gamma;
	cvar_t *var;

	if (args->argc < 2)
	{
		*why = "query";
		return false;
	}

	switch (r->xform)
	{
	case CFGXF_SKY:
		if (!Cmd_Exists ("sky"))
			break;
		if (!value[0])
		{
			*why = "no skybox forced";	// sky "" would clear the map's own
			return false;
		}
		return CFGConv_Value ("sky", value, nested, out, outsize, why);
	case CFGXF_PACKED_COLOR:
		if (!Cmd_Exists (r->to))
			break;
		if (!CFGConv_Number (value, &number) || number < 0 || number > 255 || number != floor (number))
		{
			*why = "invalid packed player colors";
			return false;
		}
		q_snprintf (conv, sizeof(conv), "%d", (int) number);
		return CFGConv_Value (r->to, conv, nested, out, outsize, why);
	case CFGXF_DIFFERENT:
		*why = "means something else in that client";
		return false;
	case CFGXF_MLOOK:
		if (!CFGConv_Number (value, &number))
		{
			*why = "invalid freelook value";
			return false;
		}
		q_strlcpy (out, number ? "+mlook" : "-mlook", outsize);
		return true;
	default:
		break;
	}

	if (!(var = Cvar_FindVar (r->to)))
	{
		*why = "no matching setting";
		return false;
	}

	switch (r->xform)
	{
	case CFGXF_PERCENT:
		if (!CFGConv_Number (value, &number))
		{
			*why = "invalid blend value";
			return false;
		}
		q_snprintf (conv, sizeof(conv), "%g", CLAMP (0.0, number, 1.0) * 100.0);
		break;
	case CFGXF_COLOR:
		if (!CFGConv_Color (value, conv, sizeof(conv)))
		{
			*why = "unrecognized color";
			return false;
		}
		break;
	case CFGXF_CROSSHAIR:
	{
		// Off, charset plus, QuakeWorld cross, small cross, dot.
		static const char *const styles[] = {"0", "1", "3", "4", "2"};
		if (!CFGConv_Number (value, &number) || number < 0 || number >= Q_COUNTOF(styles) || number != floor (number))
		{
			*why = "no equivalent crosshair style";
			return false;
		}
		return CFGConv_Value (r->to, styles[(int) number], nested, out, outsize, why);
	}
	case CFGXF_CROSSHAIR_FTE:
		// FTE's other numbers pick its own crosshair images
		if (!CFGConv_Number (value, &number) || (number != 0 && number != 1))
		{
			*why = "no equivalent crosshair style";
			return false;
		}
		return CFGConv_Value (r->to, number ? "1" : "0", nested, out, outsize, why);
	case CFGXF_CROSSHAIR_DP:
	{
		// DP image.c: 3 is a plus with a gap, 5 an 8x8 dotted plus, 6 a 2x2 dot.
		// The others are X, bracket and ring shapes QSS-M doesn't draw.
		static const char *const styles[] = {"0", NULL, NULL, "3", NULL, "1", "2", NULL};
		if (!CFGConv_Number (value, &number) || number < 0 || number >= Q_COUNTOF(styles) ||
			number != floor (number) || !styles[(int) number])
		{
			*why = "no equivalent crosshair style";
			return false;
		}
		return CFGConv_Value (r->to, styles[(int) number], nested, out, outsize, why);
	}
	case CFGXF_DP_CLOCK:
	{
		qboolean date = !q_strcasecmp (r->from, "cl_showdate");
		int time_on, date_on;

		if (!CFGConv_Number (value, &number))
		{
			*why = "invalid clock setting";
			return false;
		}
		if (nested || !ctx->dp_clock_lines)
		{
			// in a binding the other half is unknown, so it reads as off
			time_on = !date && number;
			date_on = date && number;
		}
		else
		{
			// cl_showtime and cl_showdate share scr_clock: emit it once, at the last one
			if (--ctx->dp_clock_lines > 0)
			{
				*why = "empty";
				return false;
			}
			time_on = ctx->dp_clock[0];
			date_on = ctx->dp_clock[1];
		}
		q_strlcpy (conv, !time_on ? (date_on ? "4" : "0") :
					   date_on ? (ctx->dp_clock_12h ? "5" : "6") : (ctx->dp_clock_12h ? "2" : "3"), sizeof(conv));
		break;
	}
	case CFGXF_DP_CHANNEL:
		if (nested || ctx->source != CFGCONV_SRC_DP)
		{
			*why = "needs a full DarkPlaces crosshair color";
			return false;
		}
		// Emit one combined color at the last component, never in a bind.
		if (--ctx->dp_channels > 0)
		{
			*why = "empty";
			return false;
		}
		if (ctx->dp_rgb[0] < 0 || ctx->dp_rgb[1] < 0 || ctx->dp_rgb[2] < 0)
		{
			*why = "invalid crosshair color component";
			return false;
		}
		q_snprintf (conv, sizeof(conv), "0x%02x%02x%02x", ctx->dp_rgb[0], ctx->dp_rgb[1], ctx->dp_rgb[2]);
		break;
	case CFGXF_DP_SAMPLES:
		if (!CFGConv_Number (value, &number) || number < 0 || number != floor (number))
		{
			*why = "invalid sample count";
			return false;
		}
		return CFGConv_Value (r->to, number <= 1 ? "0" : value, nested, out, outsize, why);
	case CFGXF_PIXELS8:
		if (!CFGConv_Number (value, &number) || number <= 0)
		{
			*why = "invalid crosshair size";
			return false;
		}
		q_snprintf (conv, sizeof(conv), "%g", number / 8.0);
		break;
	case CFGXF_TEXMODE:
		if (!CFGConv_TextureMode (value, conv, sizeof(conv)))
		{
			*why = "unrecognized texture mode";
			return false;
		}
		break;
	case CFGXF_SKYCOLOR:
		if (CFGConv_Number (value, &number) && number == 0)
			q_strlcpy (conv, "0x000000", sizeof(conv));
		else if (!CFGConv_Color (value, conv, sizeof(conv)))
		{
			*why = "unrecognized color";
			return false;
		}
		break;
	case CFGXF_KHZ:
		// 11, 22, 44 and 48 are kilohertz, FTE also takes hertz above 1000
		if (!CFGConv_Number (value, &number) ||
			!(number == 11 || number == 22 || number == 44 || number == 48 ||
			  (number >= 8000 && number <= 192000 && number == floor (number))))
		{
			*why = "unrecognized sample rate";
			return false;
		}
		q_snprintf (conv, sizeof(conv), "%d", number > 1000 ? (int) number :
					number == 48 ? 48000 : (int) (11025 * (number / 11)));
		break;
	case CFGXF_GAMMA:
		if (!CFGConv_Number (value, &number) || number <= 0)
		{
			*why = "invalid gamma";
			return false;
		}
		if (ctx->source == CFGCONV_SRC_ANY && number != 1)
		{
			*why = CFGCONV_AMBIGUOUS;
			return false;
		}
		if (ctx->source & CFGCONV_SRC_FTEDP)
			number = ctx->gamma_inverted ? number : 1.0 / number;
		else
			number = CLAMP (0.3, number, 3.0);
		q_snprintf (conv, sizeof(conv), "%.3g", number);
		break;
	case CFGXF_CONTRAST:
		if (!CFGConv_Number (value, &number) || number <= 0)
		{
			*why = "invalid contrast";
			return false;
		}
		if (ctx->source & CFGCONV_SRC_FTEDP)
		{
			// FTE and DP scale after the curve: pow (x, e) * c == pow (x * pow (c, 1 / e), e)
			gamma = ctx->gamma > 0 ? ctx->gamma : 1.0;
			gamma = ctx->gamma_inverted ? gamma : 1.0 / gamma;
			if (ctx->source == CFGCONV_SRC_ANY && number != 1 && gamma != 1)
			{
				*why = CFGCONV_AMBIGUOUS;
				return false;
			}
			number = pow (number, 1.0 / gamma);
		}
		// ezQuake and Qrack scale before the curve, as QSS-M does; it cannot dim
		number = CLAMP (1.0, number, 3.0);
		q_snprintf (conv, sizeof(conv), "%.3g", number);
		break;
	case CFGXF_BOOL:
	case CFGXF_BIT1:
	case CFGXF_INVERT:
	case CFGXF_ONOFF:
		if (!CFGConv_Number (value, &number))
		{
			*why = "invalid switch value";
			return false;
		}
		if (r->xform == CFGXF_BIT1)
		{
			if (number < 0 || number > INT_MAX || number != floor (number))
			{
				*why = "invalid bitmask";
				return false;
			}
			number = (int) number & 1;
		}
		if (r->xform == CFGXF_ONOFF && number)
			return CFGConv_Value (r->to, var->default_string, nested, out, outsize, why);
		q_strlcpy (conv, (r->xform == CFGXF_INVERT) == !number ? "1" : "0", sizeof(conv));
		break;
	case CFGXF_NONZERO:
		if (!CFGConv_Number (value, &number) || number <= 0)
		{
			*why = "automatic in that client";
			return false;
		}
		return CFGConv_Value (r->to, value, nested, out, outsize, why);
	case CFGXF_EZCLOCK:
		// ezQuake: 1 time connected, 2 and 3 the local clock
		if (!CFGConv_Number (value, &number) || number < 0 || number > 3 || number != floor (number))
		{
			*why = "no equivalent clock";
			return false;
		}
		q_strlcpy (conv, number >= 2 ? "3" : number ? "1" : "0", sizeof(conv));
		break;
	case CFGXF_RENDERSCALE:
		// a fraction of the screen there (negative: unfiltered), a divisor here
		if (!CFGConv_Number (value, &number))
		{
			*why = "invalid render scale";
			return false;
		}
		number = fabs (number);
		number = (number == 0 || number >= 1) ? 1 : CLAMP (1.0, floor (1.0 / number + 0.5), 4.0);
		q_snprintf (conv, sizeof(conv), "%d", (int) number);
		break;
	case CFGXF_BACKSPEED:
		if (value[0])
			return CFGConv_Value (r->to, value, nested, out, outsize, why);
		if (!ctx->forwardspeed[0])
		{
			*why = "follows the forward speed";
			return false;
		}
		return CFGConv_Value (r->to, ctx->forwardspeed, nested, out, outsize, why);
	default:
		return CFGConv_Value (r->to, value, nested, out, outsize, why);
	}
	return CFGConv_Value (r->to, conv, nested, out, outsize, why);
}

/* owner is 1 + the cfgconv_keymap index of a left/right key, else -1 */
static int CFGConv_Key (const char **name, int *owner)
{
	static char letter[2];
	int i;

	*owner = -1;
	// a key is its lowercase character here: bind W would never fire
	if ((*name)[0] >= 'A' && (*name)[0] <= 'Z' && !(*name)[1])
	{
		letter[0] = (*name)[0] - 'A' + 'a';
		*name = letter;
	}
	for (i = 0; i < (int) Q_COUNTOF(cfgconv_keymap); i++)
	{
		if (!q_strcasecmp (*name, cfgconv_keymap[i][0]))
		{
			*name = cfgconv_keymap[i][1];
			*owner = i + 1;
			return Key_StringToKeynum (*name);
		}
	}
	// one name per button, so no left/right sharing to track
	for (i = 0; i < (int) Q_COUNTOF(cfgconv_key_aliases); i++)
	{
		if (!q_strcasecmp (*name, cfgconv_key_aliases[i][0]))
		{
			*name = cfgconv_key_aliases[i][1];
			break;
		}
	}
	return Key_StringToKeynum (*name);
}

static qboolean CFGConv_IsMapBind (const char *name)
{
	return !q_strcasecmp (name, "in_bind") || !q_strcasecmp (name, "in_unbind");
}

static qboolean CFGConv_Bind (cfgconv_t *ctx, const char *text, cfgconv_args_t *args,
							 char *out, size_t outsize, const char **why)
{
	const char *name = args->argv[0];
	int keyarg = CFGConv_IsMapBind (name) ? 2 : 1;
	qboolean unbind = !q_strcasecmp (name, "unbind") || !q_strcasecmp (name, "in_unbind");
	const char *key = args->argv[keyarg];
	char body[CMD_EXEC_LINE_SIZE];
	qboolean partial;
	int len, keynum, owner, bindmap;
	signed char *current;

	if (args->argc <= keyarg || (!unbind && args->argc == keyarg + 1))
	{
		*why = "query";
		return false;
	}
	bindmap = keyarg == 2 ? Key_StringToBindmap (args->argv[1]) : 0;
	if (bindmap < 0)
	{
		*why = "invalid bindmap";
		return false;
	}
	CFGConv_RawArgs (text, keyarg + 1, args->rest2, sizeof(args->rest2), ctx->source == CFGCONV_SRC_DP);
	// An empty DP binding removes the override so the fallback map can take over.
	if (!args->rest2[0])
		unbind = true;
	keynum = CFGConv_Key (&key, &owner);
	if (keynum < 0 || keynum >= MAX_KEYS || strchr (key, '"'))
	{
		*why = unbind ? "key not in QSS-M" : "unknown key";
		return false;
	}
	// LCTRL and RCTRL share CTRL: the first side bound keeps it, and the
	// other side's bind or unbind must not change it
	current = &ctx->key_owner[bindmap][keynum];
	if (owner > 0 && *current && *current != owner)
	{
		*why = unbind ? "other left/right key still bound" : "left/right key already bound";
		return false;
	}
	if (unbind)
	{
		if (bindmap)
			q_snprintf (out, outsize, "in_unbind %d \"%s\"", bindmap, key);
		else
			q_snprintf (out, outsize, "unbind \"%s\"", key);
		*current = 0;
		return true;
	}
	if (!CFGConv_Script (ctx, args->rest2, body, sizeof(body), &partial, why))
		return false;
	if (bindmap)
		len = q_snprintf (out, outsize, "in_bind %d \"%s\" \"%s\"", bindmap, key, body);
	else
		len = q_snprintf (out, outsize, "bind \"%s\" \"%s\"", key, body);
	if (len < 0 || (size_t) len >= outsize)
	{
		*why = "binding too long";
		return false;
	}
	*current = (signed char) owner;
	if (!ctx->probing_aliases)
		ctx->partial += partial;
	return true;
}

static qboolean CFGConv_ValidAliasName (const char *name)
{
	return *name && strlen (name) < MAX_ALIAS_NAME &&
		!strpbrk (name, " \t\";{}()'") && !strstr (name, "//") && !strstr (name, "/*");
}

static qboolean CFGConv_Alias (cfgconv_t *ctx, const cfgconv_args_t *args, char *out, size_t outsize, const char **why)
{
	char body[CMD_EXEC_LINE_SIZE];
	qboolean partial;
	int len;

	if (args->argc < 3)
	{
		*why = "query";
		return false;
	}
	if (!CFGConv_ValidAliasName (args->argv[1]))
	{
		*why = "invalid alias name";
		return false;
	}
	if (Cmd_ExistsForConsole (args->argv[1]) || Cvar_FindVar (args->argv[1]))
	{
		*why = "alias would shadow a command or setting";
		return false;
	}
	if (CFGConv_NameIn (ctx->blocked, ctx->numblocked, args->argv[1]))
	{
		*why = "its other +/- half does not convert";
		return false;
	}
	if (!CFGConv_Script (ctx, args->rest2, body, sizeof(body), &partial, why))
		return false;
	len = q_snprintf (out, outsize, "alias \"%s\" \"%s\"", args->argv[1], body);
	if (len < 0 || (size_t) len >= outsize)
	{
		*why = "alias too long";
		return false;
	}
	if (!ctx->probing_aliases)
		ctx->partial += partial;
	return true;
}

/* settings that are never carried over, whatever command names them */
static qboolean CFGConv_Excluded (const char *name, const cvar_t *var, const char **why)
{
	int i;

	if (CFGConv_Credential (name, var))
	{
		*why = "credential";
		return true;
	}
	for (i = 0; i < (int) Q_COUNTOF(cfgconv_skip_prefixes); i++)
		if (!q_strncasecmp (name, cfgconv_skip_prefixes[i], strlen (cfgconv_skip_prefixes[i])))
			break;
	if ((var && (var->flags & (CVAR_ROM | CVAR_SERVERINFO | CVAR_NOTIFY))) ||
		i < (int) Q_COUNTOF(cfgconv_skip_prefixes) || CFGConv_InList (name, cfgconv_skip_cvars, Q_COUNTOF(cfgconv_skip_cvars)))
	{
		*why = "server or engine setting";
		return true;
	}
	return false;
}

/* toggle, cycle, inc and reset name a setting as their first argument, so
 * that name needs the same conversion a "set" of it gets */
static qboolean CFGConv_CvarCommand (cfgconv_t *ctx, const char *text, const cfgconv_args_t *args,
									 char *out, size_t outsize, const char **why)
{
	char rest[CFGCONV_MAX_LINE];
	const cfgconv_rename_t *r;
	const char *to;
	cvar_t *var;
	qboolean ambiguous;
	int len;

	if (args->argc < 2)
	{
		*why = "missing setting name";
		return false;
	}
	var = Cvar_FindVar (args->argv[1]);
	r = CFGConv_FindRename (ctx, args->argv[1], &ambiguous);
	if (CFGConv_Excluded (args->argv[1], var, why))
		return false;
	if (ambiguous)
	{
		*why = CFGCONV_AMBIGUOUS;
		return false;
	}
	if (r)
	{
		// a reset needs only the name; other values would need converting
		if (r->xform == CFGXF_DIFFERENT || (r->xform != CFGXF_NONE && q_strcasecmp (args->argv[0], "reset")))
		{
			*why = "its values convert differently here";
			return false;
		}
		var = Cvar_FindVar (r->to);
	}
	if (!var)
	{
		*why = "no matching setting";
		return false;
	}
	to = var->name;
	CFGConv_RawArgs (text, 2, rest, sizeof(rest), false);
	len = q_snprintf (out, outsize, "%s %s%s%s", args->argv[0], to, rest[0] ? " " : "", rest);
	if (len < 0 || (size_t) len >= outsize)
	{
		*why = "command too long";
		return false;
	}
	return true;
}

/* converts the setting an if tests; ezQuake compares text, so only its $cvar
 * macro reads a setting there, while FTE reads a bare name as one */
static const char *CFGConv_IfCvar (cfgconv_t *ctx, const char *word, const char **why)
{
	const cfgconv_rename_t *r;
	qboolean ambiguous;
	cvar_t *var;

	if (word[0] == '$')
		word++;
	else if (ctx->source != CFGCONV_SRC_FTE)
	{
		*why = "if tests text rather than a setting there";
		return NULL;
	}
	var = Cvar_FindVar (word);
	r = CFGConv_FindRename (ctx, word, &ambiguous);
	if (CFGConv_Excluded (word, var, why))
		return NULL;
	if (ambiguous || (r && r->xform != CFGXF_NONE))
	{
		*why = "the tested setting's values convert differently here";
		return NULL;
	}
	if (r)
		var = Cvar_FindVar (r->to);
	if (!var)
	{
		*why = "no matching setting";
		return NULL;
	}
	return var->name;
}

/* ezQuake and FTE write "if <a> <op> <b> [then] <command> [else <command>]",
 * which QSS-M reads too (with and/or, isin and text values). What changes is
 * the tested setting's name, and each branch, which is a command of its own. */
static qboolean CFGConv_If (cfgconv_t *ctx, const char *body, char *out, size_t outsize, const char **why)
{
	static const char *const ops[] = { "==", "=", "!=", "<>", "<", ">", "<=", ">=", "isin", "!isin" };
	enum { MAX_WORDS = 64 };
	const char *start[MAX_WORDS], *end[MAX_WORDS], *p, *name;
	char word[CFGCONV_MAX_TOKEN], branch[CMD_EXEC_LINE_SIZE], conv[2][CMD_EXEC_LINE_SIZE];
	char cond[CMD_EXEC_LINE_SIZE];
	int n = 0, pos, i, then_at = -1, else_at = -1, len;
	size_t condlen;
	qboolean fte = ctx->source == CFGCONV_SRC_FTE, has_op;

	*why = "no equivalent if expression";
	// nested bodies hold no quotes, so words are whitespace separated
	for (p = body; *p; )
	{
		while (*p && (unsigned char) *p <= ' ')
			p++;
		if (!*p)
			break;
		if (n == MAX_WORDS)
			return false;
		start[n] = p;
		while (*p && (unsigned char) *p > ' ')
			p++;
		end[n++] = p;
	}
	if (strpbrk (body, "()'"))
		return false;	// ezQuake's expression form and FTE functions

#define IF_WORD(i)	(q_strlcpy (word, start[i], q_min (sizeof(word), (size_t) (end[i] - start[i] + 1))), word)
	for (i = 1; i < n; i++)
	{
		IF_WORD (i);
		if (!q_strcasecmp (word, "elseif") || !strcmp (word, "=~") || !strcmp (word, "!~"))
			return false;
		if (then_at < 0 && !q_strcasecmp (word, "then"))
			then_at = i;
		if (else_at < 0 && !q_strcasecmp (word, "else"))
			else_at = i;
	}

	// condition: <cvar> [<op> <value>], joined by and/or (FTE only)
	q_strlcpy (cond, "if", sizeof(cond));
	for (pos = 1;;)
	{
		if (pos >= n || !(name = CFGConv_IfCvar (ctx, IF_WORD (pos), why)))
			return false;
		q_strlcat (cond, " ", sizeof(cond));
		q_strlcat (cond, name, sizeof(cond));
		pos++;
		has_op = false;
		if (pos < n)
			for (i = 0; i < (int) Q_COUNTOF(ops); i++)
				if (!q_strcasecmp (IF_WORD (pos), ops[i]))
				{
					if (pos + 1 >= n || *IF_WORD (pos + 1) == '$')
					{
						*why = "if compares with a macro, which QSS-M does not expand";
						return false;
					}
					q_strlcat (cond, " ", sizeof(cond));
					q_strlcat (cond, ops[i], sizeof(cond));
					q_strlcat (cond, " ", sizeof(cond));
					q_strlcat (cond, IF_WORD (pos + 1), sizeof(cond));
					pos += 2;
					has_op = true;
					break;
				}
		if (!has_op && !fte)
			return false;	// ezQuake's if always compares
		if (pos < n && fte && (!strcmp (IF_WORD (pos), "&&") || !strcmp (word, "||")))
		{
			q_strlcat (cond, " ", sizeof(cond));
			q_strlcat (cond, word, sizeof(cond));
			pos++;
			continue;
		}
		break;
	}
	// a then anywhere else means an expression form not understood above
	if (then_at >= 0 && then_at != pos)
		return false;
	if (!has_op && then_at != pos)
		return false;	// FTE's bare test needs then to end it
	if (pos == then_at)
		pos++;
	condlen = strlen (cond);
	if (condlen + 1 >= sizeof(cond))
	{
		*why = "command too long";
		return false;
	}

	// branches, each converted as a command of its own
	for (i = 0; i < 2; i++)
	{
		int first = i ? else_at + 1 : pos, last = i ? n : (else_at >= 0 ? else_at : n);
		if (i && else_at < 0)
			break;
		if (first >= last || (!i && else_at >= 0 && else_at < pos))
			return false;
		q_strlcpy (branch, start[first], q_min (sizeof(branch), (size_t) (end[last - 1] - start[first] + 1)));
		if (!CFGConv_Command (ctx, branch, true, conv[i], sizeof(conv[i]), why))
			return false;
	}
#undef IF_WORD

	if (else_at >= 0)
		len = q_snprintf (out, outsize, "%s then %s else %s", cond, conv[0], conv[1]);
	else
		len = q_snprintf (out, outsize, "%s then %s", cond, conv[0]);
	if (len < 0 || (size_t) len >= outsize)
	{
		*why = "command too long";
		return false;
	}
	return true;
}

static qboolean CFGConv_Command (cfgconv_t *ctx, const char *text, qboolean nested,
								 char *out, size_t outsize, const char **why)
{
	cfgconv_args_t args;
	const cfgconv_rename_t *r;
	const char *name, *body;
	cvar_t *var;
	qboolean setting = false, ambiguous;
	double number;

	*why = "unsupported";
	CFGConv_Tokenize (text, &args);
	if (!args.argc)
	{
		*why = "empty";
		return false;
	}
	// a top-level bind or alias drops only its body's password commands
	if ((nested || (q_strcasecmp (args.argv[0], "bind") && q_strcasecmp (args.argv[0], "alias"))) &&
		CFGConv_Sensitive (text))
	{
		*why = "credential";
		return false;
	}

	name = args.argv[0];
	if (!q_strcasecmp (name, "set") || !q_strcasecmp (name, "seta") || !q_strcasecmp (name, "setu"))
	{
		if (args.argc < 3)
		{
			*why = "query";
			return false;
		}
		setting = true;
		name = args.argv[1];
		args.argc--;
	}
	var = Cvar_FindVar (name);
	r = CFGConv_FindRename (ctx, name, &ambiguous);
	if (CFGConv_Excluded (name, var, why))
		return false;
	if (ambiguous)
	{
		*why = CFGCONV_AMBIGUOUS;
		return false;
	}
	if (setting && !var && !r)
	{
		*why = "no matching setting";
		return false;
	}

	if (!setting && !nested && (!q_strcasecmp (name, "bind") || !q_strcasecmp (name, "unbind") ||
		(ctx->source == CFGCONV_SRC_DP && CFGConv_IsMapBind (name))))
		return CFGConv_Bind (ctx, text, &args, out, outsize, why);
	if (!setting && !nested && !q_strcasecmp (name, "alias"))
	{
		CFGConv_RawArgs (text, 2, args.rest2, sizeof(args.rest2), ctx->source == CFGCONV_SRC_DP);
		return CFGConv_Alias (ctx, &args, out, outsize, why);
	}

	if (!nested && (!q_strcasecmp (name, "unbindall") || !q_strcasecmp (name, "unaliasall")))
	{
		*why = "partial imports preserve existing bindings and aliases";
		return false;
	}

	CFGConv_RawArgs (text, setting ? 2 : 1, args.rest1, sizeof(args.rest1), false);
	// DP doubles dollar signs in saved cvar values, but not in bindings.
	if (ctx->source == CFGCONV_SRC_DP && !nested && (var || r))
	{
		char *src = args.rest1, *dst = args.rest1;
		while (*src)
		{
			if (src[0] == '$' && src[1] == '$')
				src++;
			*dst++ = *src++;
		}
		*dst = 0;
	}
	// "name = 5": FTE stores "= 5", which reads as the number, so keep the number
	if (!setting && (var || r) && args.argc == 3 && !strcmp (args.argv[1], "=") && CFGConv_Number (args.argv[2], &number))
	{
		q_strlcpy (args.rest1, args.argv[2], sizeof(args.rest1));
		args.argc = 2;
	}
	if (r && (r->xform != CFGXF_NONE || !var || strcmp (var->name, name)))
	{
		if (!CFGConv_Rename (ctx, r, &args, nested, out, outsize, why))
			return false;
		if (!nested)
			ctx->renamed++;
		return true;
	}

	if (var)
	{
		if (args.argc < 2)
		{
			if (!nested)
			{
				*why = "query";
				return false;
			}
			q_strlcpy (out, var->name, outsize);
			return true;
		}
		return CFGConv_Value (var->name, args.rest1, nested, out, outsize, why);
	}

	if (nested ? Cmd_ExistsForConsole (name) || CFGConv_IsAlias (ctx, name)
			   : CFGConv_InList (name, cfgconv_top_commands, Q_COUNTOF(cfgconv_top_commands)) && Cmd_ExistsForConsole (name))
	{
		body = text;
		while (*body && (unsigned char) *body <= ' ')
			body++;
		if (nested && (strchr (body, '"') || strstr (body, "//") || strstr (body, "/*")))
		{
			*why = "body needs unsupported quoting";
			return false;
		}
		if (CFGConv_InList (name, cfgconv_cvar_commands, Q_COUNTOF(cfgconv_cvar_commands)))
			return CFGConv_CvarCommand (ctx, body, &args, out, outsize, why);
		if (!q_strcasecmp (name, "if"))
			return CFGConv_If (ctx, body, out, outsize, why);
		if (q_strlcpy (out, body, outsize) >= outsize)
		{
			*why = "command too long";
			return false;
		}
		return true;
	}

	*why = Cmd_ExistsForConsole (name) ? "command not carried over" : "no matching setting";
	return false;
}

/* Split top-level statements, even if the source uses CR-only line endings. */
static int CFGConv_ForEachCommand (const char *data, void (*fn) (cfgconv_t *, const char *),
								   cfgconv_t *ctx, qboolean report_invalid)
{
	char line[CFGCONV_MAX_LINE];
	size_t len = 0;
	qboolean quoted = false, too_long = false;
	int count = 0;

	for (;; data++)
	{
		char c = *data;

		if (!quoted && c == '/' && (!len || (unsigned char) line[len - 1] <= ' '))
		{
			if (data[1] == '/')
			{
				while (data[1] && data[1] != '\n' && data[1] != '\r')
					data++;
				continue;
			}
			if (data[1] == '*')
			{
				const char *end = strstr (data + 2, "*/");
				if (!end)
				{
					if (report_invalid)
					{
						CFGConv_Report (ctx, "[comment]", "unterminated block comment", true);
						ctx->review++;
					}
					return count + 1;
				}
				data = end + 1;
				continue;
			}
		}
		if (!c || c == '\n' || c == '\r' || (c == ';' && !quoted))
		{
			const char *start = line;

			while (len && (unsigned char) line[len - 1] <= ' ')
				len--;
			line[len] = 0;
			while (*start && (unsigned char) *start <= ' ')
				start++;
			// exec ends a command at the newline even inside quotes, and the
			// parser closes the string there, so do the same
			if (quoted && !too_long && len < sizeof(line) - 1)
			{
				line[len++] = '"';
				line[len] = 0;
			}
			if (too_long)
			{
				if (report_invalid)
				{
					CFGConv_Report (ctx, "[entry]", "source command too long", true);
					ctx->review++;
				}
				count++;
			}
			else if (*start)
			{
				fn (ctx, start);
				count++;
			}
			len = 0;
			quoted = too_long = false;
			if (!c)
				break;
			continue;
		}
		// DP quotes backslashes and double quotes. A semicolon within
		// escaped quotes still belongs to the binding, never the top level.
		if (ctx->source == CFGCONV_SRC_DP && quoted && c == '\\' && (data[1] == '\\' || data[1] == '"'))
			c = *++data;
		else if (c == '"')
			quoted = !quoted;
		if (len < sizeof(line) - 1)
			line[len++] = c;
		else
			too_long = true;
	}
	return count;
}

static void CFGConv_CollectAlias (cfgconv_t *ctx, const char *text)
{
	cfgconv_args_t args;
	char out[CMD_EXEC_LINE_SIZE];
	const char *why;
	const char *name;

	CFGConv_Tokenize (text, &args);
	if (args.argc < 3 || q_strcasecmp (args.argv[0], "alias") || ctx->numaliases >= CFGCONV_MAX_ALIASES)
		return;
	name = args.argv[1];
	if (strlen (name) < MAX_ALIAS_NAME && ctx->numdefined < CFGCONV_MAX_ALIASES &&
		!CFGConv_NameIn (ctx->defined, ctx->numdefined, name))
		q_strlcpy (ctx->defined[ctx->numdefined++], name, sizeof(ctx->defined[0]));
	// one already defined here still counts, for its +/- other half
	if (CFGConv_NameIn (ctx->aliases, ctx->numaliases, name))
		return;
	CFGConv_RawArgs (text, 2, args.rest2, sizeof(args.rest2), ctx->source == CFGCONV_SRC_DP);
	if (CFGConv_Alias (ctx, &args, out, sizeof(out), &why))
		q_strlcpy (ctx->aliases[ctx->numaliases++], name, sizeof(ctx->aliases[0]));
}

/* a key bound to +zoom runs -zoom on release: when the file's -zoom does
 * not convert, a converted +zoom would leave the player zoomed in, so both
 * halves go. true when it blocked a half, which other aliases may use. */
static qboolean CFGConv_BlockHalves (cfgconv_t *ctx)
{
	char other[MAX_ALIAS_NAME];
	int i, before = ctx->numblocked;

	for (i = 0; i < ctx->numaliases && ctx->numblocked < CFGCONV_MAX_ALIASES; i++)
	{
		const char *name = ctx->aliases[i];

		if ((name[0] != '+' && name[0] != '-') || !name[1])
			continue;
		q_strlcpy (other, name, sizeof(other));
		other[0] = name[0] == '+' ? '-' : '+';
		if (CFGConv_NameIn (ctx->defined, ctx->numdefined, other) &&
			!CFGConv_NameIn (ctx->aliases, ctx->numaliases, other))
			q_strlcpy (ctx->blocked[ctx->numblocked++], name, sizeof(ctx->blocked[0]));
	}
	return ctx->numblocked > before;
}

static void CFGConv_Prescan (cfgconv_t *ctx, const char *text)
{
	cfgconv_args_t args;
	const char *name, *value;
	double number;

	CFGConv_Tokenize (text, &args);
	name = args.argv[0];
	value = args.argv[1];
	if (args.argc >= 3 && (!q_strcasecmp (name, "set") || !q_strcasecmp (name, "seta") || !q_strcasecmp (name, "setu")))
	{
		name = args.argv[1];
		value = args.argv[2];
	}
	else if (args.argc < 2)
		return;
	else if (args.argc == 3 && !strcmp (args.argv[1], "="))
		value = args.argv[2];	// FTE's "name = value", as CFGConv_Command reads it
	if (ctx->source == CFGCONV_SRC_DP && !q_strncasecmp (name, "crosshair_color_", 16))
	{
		static const char *const channels[] = { "red", "green", "blue" };
		int i;

		for (i = 0; i < (int) Q_COUNTOF(channels); i++)
			if (!q_strcasecmp (name + 16, channels[i]))
			{
				// DP uses the value as is, so out of range reads as fully off or on
				ctx->dp_rgb[i] = CFGConv_Number (value, &number) ? (int) (CLAMP (0.0, number, 1.0) * 255 + 0.5) : -1;
				ctx->dp_channels++;
			}
		return;
	}
	if (ctx->source & CFGCONV_SRC_DP)
	{
		int clock = !q_strcasecmp (name, "cl_showtime") ? 0 : !q_strcasecmp (name, "cl_showdate") ? 1 : -1;

		if (clock >= 0)
		{
			// Only valid lines consume the clock counter in CFGConv_Rename.
			if (CFGConv_Number (value, &number))
			{
				ctx->dp_clock[clock] = number != 0;
				ctx->dp_clock_lines++;
			}
			return;
		}
		if (!q_strcasecmp (name, "cl_showtime_format"))
		{
			// strftime: %I and %l are 12-hour, %p and %r add AM/PM
			ctx->dp_clock_12h = strstr (value, "%I") || strstr (value, "%l") || strstr (value, "%p") || strstr (value, "%r");
			return;
		}
		if (!q_strcasecmp (name, "crosshair"))
			ctx->dp_crosshair = CFGConv_Number (value, &number) ? number : 0;
		else if (!q_strcasecmp (name, "sbar_alpha_bg"))
			ctx->dp_seen_sbaralpha = true;
		else if (!q_strcasecmp (name, "scr_conalpha"))
			ctx->dp_seen_conalpha = true;
	}
	if (!CFGConv_InList (name, cfgconv_prescan_names, Q_COUNTOF(cfgconv_prescan_names)))
		return;
	if (!q_strcasecmp (name, "cl_forwardspeed"))
		q_strlcpy (ctx->forwardspeed, CFGConv_Number (value, &number) ? value : "", sizeof(ctx->forwardspeed));
	else if (!q_strcasecmp (name, "v_gammainverted"))
		ctx->gamma_inverted = ctx->source == CFGCONV_SRC_FTE && CFGConv_Number (value, &number) && number;
	else if (CFGConv_Number (value, &number) && number > 0)
		ctx->gamma = number;
}

static void CFGConv_Score (cfgconv_t *ctx, const char *text)
{
	static const char *const ez[] =
	{
		"hud_", "scr_newhud", "tp_", "mvd_", "demo_", "r_teamskincolor", "r_enemyskincolor",
		"cl_fakeshaft", "vid_vsync_lag_fix", "teamforceskins", "r_lerpframes", "vid_framebuffer",
		"cl_savehistory", "vid_win_", "gl_turbalpha", "r_chaticons",
	};
	// each name below is checked to be absent from the other clients
	// (s_khz, in_raw, cl_sbar, sb_ and cfg_save_ are not)
	static const char *const qr[] =
	{
		"pq_", "gl_interpolate_", "cl_crosshaircentered", "m_look", "cl_sbar_style", "gl_conalpha",
		"show_ping", "scr_drawautoids", "cl_web_download",
	};
	// FTE also writes ezQuake's hud_ and tp_ settings when its ezhud plugin
	// is loaded, so these names outrank the ezQuake ones (see CFG_Convert_f)
	static const char *const fte[] =
	{
		"cfg_save_name", "r_fastskycolour", "r_particlesystem", "gl_texturemode2d",
		"in_xinput", "m_preset_chosen", "scr_sshot_compression", "scr_sshot_prefix", "con_textfont", "vid_conautoscale",
		"r_texturemode",
	};
	// r_shadow_realtime* and gl_picmip_world occur in both DP and FTE.
	static const char *const dp[] =
	{
		"crosshair_color_", "crosshair_size", "cl_maxfps_alwayssleep", "cl_showfps", "cl_showspeed",
		"cl_showtime", "cl_showdate", "cl_capturevideo_", "cl_particles_", "cl_movement_", "cl_decals_",
		"r_glsl_saturation", "r_shadow_bouncegrid", "r_viewscale", "sbar_alpha_bg", "sbar_alpha_fg",
		"vid_conwidthauto", "v_glslgamma", "snd_speed",
	};
	size_t i;
	qboolean quoted = *text == '"';

	// DP saves unbindall first, then bindings and quoted cvar names and values.
	// A later unbindall in a script is no reason to supply missing HUD defaults.
	if (!ctx->saw_command)
	{
		ctx->starts_unbindall = !q_strcasecmp (text, "unbindall");
		ctx->saw_command = true;
	}
	text = COM_Parse (text);
	if (CFGConv_IsMapBind (com_token) || !q_strcasecmp (com_token, "bind") || !q_strcasecmp (com_token, "unbind"))
	{
		if (CFGConv_IsMapBind (com_token))
			text = COM_Parse (text);	// skip the bindmap
		if (COM_Parse (text) && !q_strncasecmp (com_token, "X360_", 5))
			ctx->dp_hits++;
		return;
	}
	if (!q_strcasecmp (com_token, "seta") || !q_strcasecmp (com_token, "set") || !q_strcasecmp (com_token, "setu"))
	{
		quoted = !q_strcasecmp (com_token, "seta") && text && text[strspn (text, " \t")] == '"';
		text = COM_Parse (text);
	}
	if (ctx->starts_unbindall && quoted && text && text[strspn (text, " \t")] == '"')
		ctx->dp_saved = true;
	for (i = 0; i < Q_COUNTOF(ez); i++)
		if (!q_strncasecmp (com_token, ez[i], strlen (ez[i])))
			ctx->ez_hits++;
	for (i = 0; i < Q_COUNTOF(qr); i++)
		if (!q_strncasecmp (com_token, qr[i], strlen (qr[i])))
			ctx->qr_hits++;
	for (i = 0; i < Q_COUNTOF(fte); i++)
		if (!q_strncasecmp (com_token, fte[i], strlen (fte[i])))
			ctx->fte_hits++;
	for (i = 0; i < Q_COUNTOF(dp); i++)
		if (!q_strncasecmp (com_token, dp[i], strlen (dp[i])))
			ctx->dp_hits++;
}

static void CFGConv_ScoreHeader (cfgconv_t *ctx, const char *data)
{
	for (;;)
	{
		char line[256];
		size_t len;

		while (*data && (unsigned char) *data <= ' ')
			data++;
		if (data[0] != '/' || data[1] != '/')
			break;
		len = strcspn (data, "\r\n");
		q_strlcpy (line, data, q_min (len + 1, sizeof(line)));
		if (q_strcasestr (line, "ezquake"))
			ctx->ez_hits += 4;
		if (q_strcasestr (line, "qrack"))
			ctx->qr_hits += 4;
		if (q_strcasestr (line, "fteqw") || q_strcasestr (line, "fte quake") || q_strcasestr (line, "fte qw"))
			ctx->fte_hits += 4;
		if (q_strcasestr (line, "darkplaces"))
			ctx->dp_hits += 4;
		data += len;
	}
}

/* skips that lose the player nothing: another client's own settings and
 * commands, and values that mean "automatic" there */
static const char *const cfgconv_unused_reasons[] =
{
	"no matching setting", "server or engine setting", "command not carried over", "query",
	"partial imports preserve existing bindings and aliases", "automatic in that client",
	"follows the forward speed", "no skybox forced", "means something else in that client",
	"key not in QSS-M",
};

static void CFGConv_Line (cfgconv_t *ctx, const char *text)
{
	char out[CMD_EXEC_LINE_SIZE];
	const char *why;
	int renamed = ctx->renamed;

	if (CFGConv_Command (ctx, text, false, out, sizeof(out), &why))
	{
		size_t len = strlen (out);
		if (ctx->converted_len + len + 1 >= sizeof(ctx->converted))
		{
			ctx->output_full = true;
			return;
		}
		memcpy (ctx->converted + ctx->converted_len, out, len);
		ctx->converted_len += len;
		ctx->converted[ctx->converted_len++] = '\n';
		if (ctx->renamed == renamed)
			ctx->kept++;
	}
	else if (!strcmp (why, "credential"))
	{
		CFGConv_Report (ctx, "[redacted]", why, false);
		ctx->redacted++;
	}
	else if (strcmp (why, "empty"))
	{
		qboolean review = !CFGConv_InList (why, cfgconv_unused_reasons, Q_COUNTOF(cfgconv_unused_reasons));
		const char *arg = COM_Parse (text);

		// Body details are reported separately, with credentials removed.
		if (arg && (!q_strcasecmp (com_token, "bind") || !q_strcasecmp (com_token, "alias")))
		{
			const char *kind = !q_strcasecmp (com_token, "bind") ? "bind" : "alias";
			COM_Parse (arg);
			q_snprintf (out, sizeof(out), "%s %.64s", kind, com_token);
			text = out;
		}
		CFGConv_Report (ctx, text, why, review);
		if (review)
			ctx->review++;
		else
			ctx->unused++;
	}
}

/* DP's saveconfig writes only what differs from its own defaults. Where a
 * DP default differs from the QSS-M one, add it so the HUD looks the same. */
static void CFGConv_DPDefaults (cfgconv_t *ctx, qboolean had_channels)
{
	static const char header[] = "\n// DarkPlaces defaults, which its config leaves out\n";
	int crosshair = (int) ctx->dp_crosshair;
	size_t start = ctx->converted_len;
	int count = ctx->kept + ctx->renamed;

	if (ctx->converted_len + sizeof(header) >= sizeof(ctx->converted))
	{
		ctx->output_full = true;
		return;
	}
	memcpy (ctx->converted + ctx->converted_len, header, sizeof(header) - 1);
	ctx->converted_len += sizeof(header) - 1;
	if (!ctx->dp_seen_sbaralpha)
		CFGConv_Line (ctx, "sbar_alpha_bg 0.4");
	if (!ctx->dp_seen_conalpha)
		CFGConv_Line (ctx, "scr_conalpha 0.9");
	// the red crosshair, if the file picks one QSS-M draws
	if (!had_channels && ctx->dp_crosshair == crosshair && (crosshair == 3 || crosshair == 5 || crosshair == 6))
	{
		ctx->dp_rgb[0] = 255;
		ctx->dp_rgb[1] = ctx->dp_rgb[2] = 0;
		ctx->dp_channels = 1;
		CFGConv_Line (ctx, "crosshair_color_red 1");
	}
	if (ctx->kept + ctx->renamed == count)
		ctx->converted_len = start;	// nothing to add
}

static char *CFGConv_Load (const char *path, char *found, size_t foundsize, const char **why)
{
	char ospath[MAX_OSPATH], *data;
	fshandle_t file = {0};
	FILE *disk = NULL;
	int length = -1;
	size_t len = 0;
	qboolean read_ok = false;
	qboolean absolute = path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');

	*why = "couldn't read";
	if (!absolute)
	{
		length = COM_FOpenFile (path, &file, NULL);
		if (length < 0)
		{
			if ((size_t) q_snprintf (ospath, sizeof(ospath), "%s/%s", com_basedir, path) >= sizeof(ospath))
				return NULL;
			path = ospath;
		}
	}
	if (length < 0)
	{
		if (!(Sys_FileType (path) & FS_ENT_FILE))
			return NULL;
		disk = fopen (path, "rb");
		if (!disk)
			return NULL;
	}
	data = malloc (CFGCONV_MAX_INPUT + 1);
	if (data)
	{
		if (disk)
		{
			len = fread (data, 1, CFGCONV_MAX_INPUT + 1, disk);
			read_ok = !ferror (disk);
		}
		else
		{
			len = q_min ((size_t) length, CFGCONV_MAX_INPUT + 1);
			read_ok = FS_fread (data, 1, len, &file) == len;
		}
	}
	if (disk)
		fclose (disk);
	else
		FS_fclose (&file);

	if (!data)
		*why = "out of memory loading";
	else if (read_ok && len <= CFGCONV_MAX_INPUT && !memchr (data, 0, len))
	{
		data[len] = 0;
		q_strlcpy (found, path, foundsize);
		return data;
	}
	else if (read_ok)
		*why = len > CFGCONV_MAX_INPUT ? "input file is too large:" : "input is not a text config:";
	free (data);
	return NULL;
}

static FILE *CFGConv_OpenOutput (const char *srcname, const char *clientname, char *outname, size_t outsize)
{
	char base[MAX_OSPATH];
	const char *stem, *p, *directory, *separator, *suffix;
	char *c;
	int i, stemlen;

	stem = srcname;
	for (p = srcname; *p; p++)
		if (*p == '/' || *p == '\\')
			stem = p + 1;
	COM_StripExtension (stem, base, sizeof(base));
	for (c = base; *c; c++)
		if ((unsigned char) *c < ' ' || strchr (":*?\"<>|~.", *c))
			*c = '_';
	suffix = q_strcasestr (base, clientname) ? "" : clientname;
	separator = *suffix ? "_" : "";
	directory = registered.value ? "configs/" : "";
	stemlen = (int) (outsize - strlen (directory) - strlen (".cfg_999") - strlen (suffix) - strlen (separator) - 1);
	if (!base[0])
		q_strlcpy (base, "config", sizeof(base));
	for (i = 1; i <= 999; i++)
	{
		qboolean exists;
		FILE *file;

		if (i == 1)
			q_snprintf (outname, outsize, "%s%.*s%s%s.cfg", directory, stemlen, base, separator, suffix);
		else
			q_snprintf (outname, outsize, "%s%.*s%s%s_%d.cfg", directory, stemlen, base, separator, suffix, i);
		if (COM_FileExists (outname, NULL))
			continue;
		file = COM_OpenGameWriteNew (outname, &exists);
		if (file || !exists)
			return file;
	}
	return NULL;
}

static int CFGConv_Format (const char *name)
{
	if (!q_strcasecmp (name, "ezquake"))
		return CFGCONV_SRC_EZQUAKE;
	if (!q_strcasecmp (name, "qrack"))
		return CFGCONV_SRC_QRACK;
	if (!q_strcasecmp (name, "fte"))
		return CFGCONV_SRC_FTE;
	if (!q_strcasecmp (name, "dp") || !q_strcasecmp (name, "darkplaces"))
		return CFGCONV_SRC_DP;
	return 0;
}

void CFG_Convert_f (void)
{
	static const char *const ezquake_paths[] =
	{
		"ezquake/configs/config.cfg", "ezquake/config.cfg", "qw/config.cfg", NULL
	};
	static const char *const qrack_paths[] =
	{
		"qrack/configs/config.cfg", "qrack/config.cfg", NULL
	};
	// FTE saves fte.cfg (cfg_save_name) in the game dir it was playing
	static const char *const fte_paths[] =
	{
		"id1/fte.cfg", "fte/fte.cfg", "qw/fte.cfg", NULL
	};
	// Prefer a separate DarkPlaces install over the shared id1/config.cfg.
	static const char *const dp_paths[] =
	{
		"darkplaces/id1/config.cfg", "darkplaces/config.cfg", "dp/id1/config.cfg", "dp/config.cfg", NULL
	};
	const char *const *paths = NULL;
	char found[MAX_OSPATH], outname[MAX_QPATH], outpath[MAX_OSPATH];
	const char *srcpath, *clientname, *format = NULL, *why;
	char *data = NULL;
	const char *script;
	cfgconv_t *ctx;
	FILE *out;
	int i, forced = 0, lines, dp_channels;
	qboolean written, shared_config = false;

	if (Cmd_IsUntrusted ())
	{
		Con_Printf ("cfg_convert: blocked a command from the server\n");
		return;
	}

	srcpath = Cmd_Argv (1);
	if (Cmd_Argc () == 2 || Cmd_Argc () == 3)
	{
		format = Cmd_Argv (Cmd_Argc () - 1);
		forced = CFGConv_Format (format);
		if (Cmd_Argc () == 2 && forced)
			srcpath = "";
	}
	if (Cmd_Argc () > 3 || (Cmd_Argc () == 3 && !forced) || (!*srcpath && !forced))
	{
		Con_Printf ("usage: cfg_convert <file> [ezquake|qrack|fte|dp]\n");
		Con_Printf ("  searches the game dirs, then the Quake folder, and accepts absolute paths\n");
		Con_Printf ("  cfg_convert ezquake searches ezquake/configs/, ezquake/ and qw/\n");
		Con_Printf ("  cfg_convert qrack searches qrack/configs/ and qrack/\n");
		Con_Printf ("  cfg_convert fte searches id1/, fte/ and qw/ for fte.cfg\n");
		Con_Printf ("  cfg_convert dp searches darkplaces/, dp/ and id1/ for DarkPlaces config.cfg\n");
		return;
	}

	if (!*srcpath)
		paths = forced == CFGCONV_SRC_EZQUAKE ? ezquake_paths : forced == CFGCONV_SRC_QRACK ? qrack_paths :
				forced == CFGCONV_SRC_DP ? dp_paths : fte_paths;
	if (paths)
	{
		for (i = 0; paths[i] && !data; i++)
			data = CFGConv_Load (paths[i], found, sizeof(found), &why);
		if (!data && forced == CFGCONV_SRC_DP)
		{
			shared_config = true;
			data = CFGConv_Load ("id1/config.cfg", found, sizeof(found), &why);
		}
	}
	else if (strlen (srcpath) < sizeof(found))
		data = CFGConv_Load (srcpath, found, sizeof(found), &why);
	else
	{
		Con_Printf ("cfg_convert: path too long\n");
		return;
	}
	if (!data)
	{
		if (*srcpath)
			Con_Printf ("cfg_convert: %s %s\n", why, srcpath);
		else
		{
			Con_Printf ("cfg_convert: no readable %s config found under %s, give its path\n", format, com_basedir);
			if (forced == CFGCONV_SRC_FTE)
				Con_Printf ("  FTE installed where it can't write keeps it under Documents/My Games/\n");
		}
		return;
	}

	ctx = calloc (1, sizeof(*ctx));
	if (!ctx)
	{
		free (data);
		Con_Printf ("cfg_convert: out of memory\n");
		return;
	}

	script = data;
	if (!strncmp (script, "\xef\xbb\xbf", 3))
		script += 3;
	// Even an explicitly named DP file can be a partial, hand-written script.
	if (!forced || forced == CFGCONV_SRC_DP)
		CFGConv_ForEachCommand (script, CFGConv_Score, ctx, false);
	if (forced && !shared_config)
		ctx->source = forced;
	else
	{
		CFGConv_ScoreHeader (ctx, script);
		// Mixed names stay undetected, except FTE with its ezhud plugin, and
		// DP's saveconfig format: no other client quotes the cvar names.
		if (ctx->dp_saved)
			ctx->source = CFGCONV_SRC_DP;
		else if (ctx->dp_hits)
			ctx->source = (ctx->fte_hits || ctx->ez_hits || ctx->qr_hits) ? CFGCONV_SRC_ANY : CFGCONV_SRC_DP;
		else if (ctx->fte_hits >= 3 || (ctx->fte_hits && !ctx->ez_hits && !ctx->qr_hits))
			ctx->source = CFGCONV_SRC_FTE;
		else if (ctx->fte_hits)
			ctx->source = CFGCONV_SRC_ANY;
		else
			ctx->source = ctx->ez_hits > ctx->qr_hits ? CFGCONV_SRC_EZQUAKE :
						  ctx->qr_hits > ctx->ez_hits ? CFGCONV_SRC_QRACK : CFGCONV_SRC_ANY;
		if (shared_config && ctx->source != CFGCONV_SRC_DP)
		{
			Con_Printf ("cfg_convert: DarkPlaces not detected in id1/config.cfg. To force it, use cfg_convert id1/config.cfg dp\n");
			free (data);
			free (ctx);
			return;
		}
	}
	clientname = ctx->source == CFGCONV_SRC_EZQUAKE ? "ezquake" :
				 ctx->source == CFGCONV_SRC_QRACK ? "qrack" :
				 ctx->source == CFGCONV_SRC_DP ? "dp" :
				 ctx->source == CFGCONV_SRC_FTE ? "fte" : "imported";

	// A forward reference becomes usable once its target can be emitted.
	ctx->gamma = -1;
	ctx->dp_rgb[0] = 255;	// DP saves only changed channels. Its default is red.
	CFGConv_ForEachCommand (script, CFGConv_Prescan, ctx, false);

	ctx->probing_aliases = true;
	do
	{
		// start over: an alias may have needed a half that is now blocked
		ctx->numaliases = 0;
		do
		{
			i = ctx->numaliases;
			CFGConv_ForEachCommand (script, CFGConv_CollectAlias, ctx, false);
		} while (ctx->numaliases > i && ctx->numaliases < CFGCONV_MAX_ALIASES);
	} while (CFGConv_BlockHalves (ctx));
	ctx->probing_aliases = false;
	dp_channels = ctx->dp_channels;
	lines = CFGConv_ForEachCommand (script, CFGConv_Line, ctx, true);
	if (ctx->source == CFGCONV_SRC_DP && ctx->dp_saved)
		CFGConv_DPDefaults (ctx, dp_channels > 0);
	free (data);

	if (ctx->output_full)
	{
		Con_Printf ("cfg_convert: converted settings exceed the output size limit\n");
		free (ctx);
		return;
	}
	out = CFGConv_OpenOutput (found, clientname, outname, sizeof(outname));
	if (!out)
	{
		Con_Printf ("cfg_convert: couldn't create a new config in %s%s\n", com_gamedir, registered.value ? "/configs" : "");
		free (ctx);
		return;
	}

	fprintf (out, "// converted by cfg_convert (%s)\n", ctx->source == CFGCONV_SRC_ANY ? "client not detected" : clientname);
	fprintf (out, "// review it, then apply with: exec \"%s\"\n\n", outname);
	fwrite (ctx->converted, 1, ctx->converted_len, out);
	if (ctx->review_len || ctx->omitted[1])
	{
		fprintf (out, "\n// --- review: skipped, or commands dropped from a binding or alias ---\n");
		fputs (ctx->review_log, out);
		if (ctx->omitted[1])
			fprintf (out, "// %d more not listed\n", ctx->omitted[1]);
	}
	if (ctx->unused_len || ctx->omitted[0])
	{
		fprintf (out, "\n// --- not used by QSS-M: the other client's own settings and commands ---\n");
		fputs (ctx->unused_log, out);
		if (ctx->omitted[0])
			fprintf (out, "// %d more not listed\n", ctx->omitted[0]);
	}
	written = !ferror (out);
	if (fclose (out))
		written = false;
	if (!written)
	{
		Con_Printf ("cfg_convert: write failed for %s\n", outname);
		free (ctx);
		return;
	}
	COM_MarkLoadCacheStale ();
	ExecList_Rebuild ();

	Con_Printf ("cfg_convert: %s config, %d entries\n", ctx->source == CFGCONV_SRC_ANY ? "unknown" : clientname, lines);
	Con_Printf ("%5d converted (%d as is, %d translated)\n", ctx->kept + ctx->renamed, ctx->kept, ctx->renamed);
	if (ctx->review || ctx->partial)
		Con_Printf ("%5d to review: %d skipped, %d partly converted\n",
					ctx->review + ctx->partial, ctx->review, ctx->partial);
	if (ctx->redacted)
		Con_Printf ("%5d password%s left out\n", ctx->redacted, ctx->redacted == 1 ? "" : "s");
	if (ctx->unused)
		Con_Printf ("%5d not used by QSS-M\n", ctx->unused);
	q_snprintf (outpath, sizeof(outpath), "%s/%s", com_gamedir, outname);
	Con_SafePrintf ("Wrote ");
	Con_LinkPrintf (outpath, "%s", outname);
	Con_SafePrintf ("\nApply with: exec \"%s\"\n", outname);
	if (ctx->source == CFGCONV_SRC_ANY)
		Con_Printf ("Client not detected: settings that differ between clients were skipped.\n"
					"Name the client to convert them: cfg_convert <file> ezquake|qrack|fte|dp\n");
	free (ctx);
}
