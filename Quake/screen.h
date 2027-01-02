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

#ifndef _QUAKE_SCREEN_H
#define _QUAKE_SCREEN_H

// screen.h

void SCR_Init (void);
void SCR_ResetTitle (void);
void SCR_Shutdown (void);
void SCR_ScreenshotShutdownGL (void); // drain readbacks before changing the GL context
void SCR_LoadPics (void);

void SCR_UpdateScreen (void);
qboolean SCR_GetLaserPoint (vec3_t point);
float SCR_GrenadeGlowTimeRemaining(int entnum); // scr_showgrenadecounter 3
// Takes ownership of malloc'ed pixels; copies them once the image worker has encoded them.
qboolean SCR_CopyImageToClipboard (byte *pixels, int width, int height,
	clipboard_pixels_t layout, qboolean bottom_up, const char *label);
// Check before allocating and reading back a large image.
qboolean SCR_ImageQueueHasRoom (size_t pixel_bytes);

void SCR_UpdateZoom(void); // woods #zoom (ironwail)
void SCR_AddDamageNumber (int slot, int damage); // woods #damagenumbers
void SCR_ClearDamageNumbers (void); // woods #damagenumbers
void SCR_DrawDamageNumbers (void); // woods #damagenumbers

void SCR_SizeUp (void);
void SCR_SizeDown (void);
void SCR_BringDownConsole (void);
void SCR_CenterPrint (const char *str);
void SCR_CenterPrintClear (void);

void SCR_BeginLoadingPlaque (void);
void SCR_EndLoadingPlaque (void);
void SCR_AbortLoadingPlaque (void);	// woods -- release without clearing the notify lines
void SCR_ShowSaving (void);
void SCR_QuitFade (void);

typedef enum
{
	SCR_MODAL_PLAIN = 0,
	SCR_MODAL_BOXED		// framed dialog, e.g. the update confirmation
} scr_modalstyle_t;

int SCR_ModalMessage (const char *text, float timeout); //johnfitz -- added timeout
int SCR_ModalMessageStyled (const char *text, float timeout,
	scr_modalstyle_t style);

void Pong_Init (void); // woods #pong
void Pong_Update (void);
void Pong_Draw (void);
void Pong_MouseMove (int x, int y); // woods #pong
qboolean Pong_Enabled (void);
void Pong_ToggleEnabled (void);
void Pong_ToggleFreeze (void);

extern cvar_t cl_pong;

extern	float		scr_con_current;
extern	float		scr_conlines;		// lines of console to display

extern	int			sb_lines;

extern	int			clearnotify;	// set to 0 whenever notify text is drawn
extern	qboolean	scr_initialized;
extern	qboolean	scr_disabled_for_loading;
extern	qboolean	scr_skipupdate;

extern	cvar_t		scr_viewsize;

// scr_obsitems combines the existing observer HUD with world respawn rings.
#define OBSITEMS_HUD 1
#define OBSITEMS_RINGS 2
extern cvar_t scr_obsitems;

void SCR_RenderPowcam (void); // woods #powcam -- observer powerup cam, 3D part (after V_RenderView)
void SCR_DrawPowcam (void); // woods #powcam -- its frame and caption (2D)
void SCR_PowcamNewMap (void); // woods #powcam -- R_NewMap: drop the schedule and automatic cameras
int SCR_PowcamMatchOffset (void);
const struct itemtimer_s *SCR_PowcamRingTimer (void);

extern	cvar_t		scr_sbaralpha; //johnfitz
extern	cvar_t		scr_sbaralphaqwammo; // woods #sbarstyles
extern	cvar_t		scr_sbarshowqeammo; // woods #sbarstyles
extern	cvar_t		scr_sbar; // woods #sbarstyles

void SCR_UpdateWholeScreen (void);
void SCR_DrawNetGraph (void); // woods #netgraph

//johnfitz -- stuff for 2d drawing control
typedef enum {
	CANVAS_NONE,
	CANVAS_DEFAULT,
	CANVAS_DEFAULT2, // woods
	CANVAS_AUTOID, // woods #autoid
	CANVAS_SCOREBOARD, // woods #scoreboard
	CANVAS_CONSOLE,
	CANVAS_MENU,
	CANVAS_MENU2,
	CANVAS_SBAR,
	CANVAS_SBAR2, // woods #speed
	CANVAS_IBAR_QW, // woods #sbarstyles
	CANVAS_CROSSHAIR,
	CANVAS_CROSSHAIR2, // woods #texturepointer
	CANVAS_MATCHCLOCK,
	CANVAS_BOTTOMLEFT,
	CANVAS_BOTTOMLEFT2, // woods #scrping
	CANVAS_SBARQE, // woods for QE hud, scr_sbar 3
	CANVAS_IBAR_QWQE, // woods for QE hud, scr_sbar 3
	CANVAS_BOTTOMLEFTQE, // woods for QE hud, scr_sbar 3
	CANVAS_BOTTOMLEFTQESMALL, // woods for QE hud, scr_sbar 3
	CANVAS_BOTTOMLEFTQESCORES, // woods for QE hud, scr_sbar 3
	CANVAS_BOTTOMRIGHTQE, // woods for QE hud, scr_sbar 3
	CANVAS_BOTTOMRIGHTQESMALL, // woods for QE hud, scr_sbar 3
	CANVAS_MOD, // woods #modprint
	CANVAS_HINT, // woods #qssmhints
	CANVAS_OBSERVER, // woods #observer
	CANVAS_SCORES, // woods #observerhud
	CANVAS_BOTTOMRIGHT,
	CANVAS_TOPRIGHT,
	CANVAS_TOPRIGHT_SMALL,
	CANVAS_TOPRIGHT2, // woods #matchhud
	CANVAS_TOPRIGHT3, // woods #matchhud
	CANVAS_TOPRIGHT4, // woods #hud_diff
	CANVAS_NETGRAPH, // woods #netgraph -- whole view at HUD scale
	CANVAS_CSQC,
	CANVAS_MENUQC,
	CANVAS_INVALID = -1
} canvastype;

typedef struct {
	qboolean eligible;      // demo playback is active
	qboolean visible;       // bar is being shown now
	canvastype canvas;      // CANVAS_SBAR2 or CANVAS_MENU
	int seek_min_x;         // x coordinate for 0%
	int seek_max_x;         // x coordinate for 100%
	int rail_y;
	int hit_x1, hit_y1;
	int hit_x2, hit_y2;
} scr_demobar_rect_t;

void SCR_ShowDemoBar (void); // woods #democontrols -- force the demo bar to appear briefly
void SCR_ShowDemoBarFor (float seconds); // woods #democontrols -- force the demo bar for a specific duration
void SCR_AddDemoSeek (int direction, float seconds); // woods #democontrols -- add to the +/- seconds shown on the demo bar
void SCR_ClearDemoSeek (void); // woods #democontrols
qboolean SCR_GetDemoBarRect(scr_demobar_rect_t *out);
qboolean SCR_GetCRMod7CountupTime(int *elapsed_time); // woods #varmatchclock

extern	cvar_t		scr_menuscale;
extern	cvar_t		scr_menubgstyle; // woods #menubgstyle (iw)

typedef enum // woods #menubgstyle (iw)
{
	MENUBG_GLQUAKE,
	MENUBG_WINQUAKE,
	MENUBG_WINQUAKE_SCALED,
	MENUBG_DOSQUAKE,

	MENUBG_NUMTYPES,
} menubgstyle_t;
extern	cvar_t		scr_sbarscale;
extern	cvar_t		scr_conwidth;
extern	cvar_t		scr_conscale;
extern	cvar_t		scr_consize; // woods #consize (joequake)
extern	cvar_t		scr_scale;
extern	cvar_t		scr_crosshairscale;
extern	cvar_t		scr_crosshaircolor; // woods #crosshair
extern	cvar_t		scr_matchclockscale; // woods #varmatchclock
extern	cvar_t		scr_centerprintbg; // woods #centerprintbg (iw)
extern	cvar_t		scr_demobar_timeout; // woods #democontrols
extern	cvar_t		scr_fade; // woods #fade
extern	cvar_t		scr_usekfont; // 2021 re-release
//johnfitz

extern int scr_tileclear_updates; //johnfitz

void FXAA_BeginFrame(void); // woods #fxaa
void FXAA_EndFrame(void); // woods #fxaa

float SCR_GetPlayerSpeed (void);	// speedometer value (CSQC playerkey "speed")

#endif	/* _QUAKE_SCREEN_H */
