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

// screen.c -- master for refresh, status bar, console, chat, notify, etc

#include "time.h"
#include "quakedef.h"
#include "q_ctype.h"

/*

background clear
rendering
turtle/net/ram icons
sbar
centerprint / slow centerprint
notify lines
intermission / finale overlay
loading plaque
console
menu

required background clears
required update regions


syncronous draw mode or async
One off screen buffer, with updates either copied or xblited
Need to double buffer?


async draw will require the refresh area to be cleared, because it will be
xblited, but sync draw can just ignore it.

sync
draw

CenterPrint ()
SlowPrint ()
Screen_Update ();
Con_Printf ();

net
turn off messages option

the refresh is allways rendered, unless the console is full screen


console is:
	notify lines
	half
	full

*/


int			glx, gly, glwidth, glheight;

int ct; // woods connected map time #maptime
extern Uint64	maptime; // woods connected map time #maptime
extern qboolean	sb_showscores; // woods
extern int	fragsort[MAX_SCOREBOARD]; // woods #scrping
extern int	scoreboardlines; // woods #scrping
char mute[2]; // woods for mute to memory #usermute
qboolean pausedprint; // woods #qssmhints
qboolean timerstarted; // woods #qssmhints

double		scr_volume_display_time = 0; // woods
float		scr_con_current;
float		scr_conlines;		// lines of console to display

void Sbar_SortTeamFrags(void); // woods #matchhud
int	Sbar_ColorForMap(int m); // woods #matchhud
void Sbar_DrawCharacter(int x, int y, int num); // woods #matchhud
void Sbar_SortFrags_Obs(void); // woods #observerhud
void Sound_Toggle_Mute_On_f(void); // woods #usermute -- adapted from Fitzquake Mark V

void Print_Hints_f(void); // woods #qssmhints
extern qboolean netquakeio; // woods

void TexturePointer_Draw(void); // woods #texturepointer

extern cvar_t r_lerpmove; //johnfitz
extern cvar_t r_showfields;

extern qpic_t* sb_nums[2][11]; // woods #varmatchclock
extern qpic_t* sb_colon; // woods #varmatchclock
extern qpic_t* sb_faces[7][2]; // woods #headhunters

extern cvar_t scr_scoreboard_teamsort; // woods #teamscoreboard
void Sbar_SortFrags_TeamOrder(qboolean sort_ascending); // woods #teamscoreboard
qboolean Sbar_ShouldSortByTeam(void); // woods #teamscoreboard

//johnfitz -- new cvars
cvar_t		scr_menuscale = {"scr_menuscale", "1", CVAR_ARCHIVE};
cvar_t		scr_menubgstyle = {"scr_menubgstyle", "-1", CVAR_ARCHIVE}; // woods #menubgstyle (iw): -1 auto (follows r_softemu), 0 glquake, 1 winquake, 2 winquake scaled, 3 dosquake
cvar_t		scr_centerprintbg = {"scr_centerprintbg", "0", CVAR_ARCHIVE}; // 0 = off; 1 = text box; 2 = menu box; 3 = menu strip -- woods #centerprintbg (iw)
cvar_t		scr_sbarscale = {"scr_sbarscale", "1", CVAR_ARCHIVE};
cvar_t		scr_sbaralpha = {"scr_sbaralpha", "0.75", CVAR_ARCHIVE}; // woods #sbarstyles
cvar_t		scr_sbaralphaqwammo = {"scr_sbaralphaqwammo", "1", CVAR_ARCHIVE};
cvar_t		scr_sbarshowqeammo = {"scr_sbarshowqeammo", "1", CVAR_ARCHIVE}; // woods
cvar_t		scr_sbar = {"scr_sbar", "1", CVAR_ARCHIVE}; // woods #sbarstyles
cvar_t		scr_sbarfacecolor = {"scr_sbarfacecolor", "1", CVAR_ARCHIVE}; // woods #teamface
cvar_t		scr_conwidth = {"scr_conwidth", "0", CVAR_ARCHIVE};
cvar_t		scr_conscale = {"scr_conscale", "1", CVAR_ARCHIVE};
cvar_t		scr_consize = {"scr_consize", ".5", CVAR_ARCHIVE}; // woods #consize (joequake)
cvar_t		scr_crosshairscale = {"scr_crosshairscale", "1", CVAR_ARCHIVE};
cvar_t		scr_crosshaircolor = {"scr_crosshaircolor", "0xffffff", CVAR_ARCHIVE}; // woods #crosshair
cvar_t		scr_crosshairalpha = {"scr_crosshairalpha", "1", CVAR_ARCHIVE}; // woods #crosshair
cvar_t		scr_crosshaircshift = { "scr_crosshaircshift", "0xfc7303", CVAR_ARCHIVE}; // woods #crosshair
cvar_t		scr_crosshairoutline = { "scr_crosshairoutline", "1", CVAR_ARCHIVE }; // woods #crosshair
cvar_t		scr_crosshair_x = {"scr_crosshair_x", "0", CVAR_ARCHIVE}; // woods #crosshair
cvar_t		scr_crosshair_y = {"scr_crosshair_y", "0", CVAR_ARCHIVE}; // woods #crosshair
cvar_t		scr_showfps = {"scr_showfps", "0", CVAR_ARCHIVE};
static cvar_t scr_showtitle = {"scr_showtitle", "0"};
static qboolean scr_title_pending = true;
static double scr_title_start;
cvar_t		scr_clock = {"scr_clock", "0", CVAR_ARCHIVE};
cvar_t		scr_showgrenadecounter = {"scr_showgrenadecounter", "0", CVAR_ARCHIVE}; // woods #nadecount
cvar_t		scr_ping = {"scr_ping", "1", CVAR_ARCHIVE};  // woods #scrping
cvar_t		scr_match_hud = {"scr_match_hud", "1", CVAR_ARCHIVE};  // woods #matchhud
cvar_t		scr_showspeed = {"scr_showspeed", "0",CVAR_ARCHIVE}; // woods #speed
cvar_t		scr_showspeed_y = {"scr_showspeed_y", "176", CVAR_ARCHIVE}; // woods - #speedometer
cvar_t		scr_movekeys = {"scr_movekeys", "0", CVAR_ARCHIVE}; // woods #movementkeys
cvar_t		scr_movekeys_x = {"scr_movekeys_x", "-1", CVAR_ARCHIVE}; // woods #movementkeys (-1 = preset default, 0-100 = % across screen)
cvar_t		scr_movekeys_y = {"scr_movekeys_y", "-1", CVAR_ARCHIVE}; // woods #movementkeys (-1 = preset default, 0-100 = % down screen)
cvar_t		scr_movekeys_scale = {"scr_movekeys_scale", "1", CVAR_ARCHIVE}; // woods #movementkeys
cvar_t		scr_matchclock = {"scr_matchclock", "0",CVAR_ARCHIVE}; // woods #varmatchclock
cvar_t		scr_matchclock_countup = {"scr_matchclock_countup", "0", CVAR_ARCHIVE}; // woods #varmatchclock
cvar_t		scr_matchclock_y = {"scr_matchclock_y", "0",CVAR_ARCHIVE}; // woods #varmatchclock
cvar_t		scr_matchclock_x = {"scr_matchclock_x", "0",CVAR_ARCHIVE}; // woods #varmatchclock
cvar_t		scr_matchclockscale = {"scr_matchclockscale", "1",CVAR_ARCHIVE}; // woods #varmatchclock
cvar_t		scr_showscores = {"scr_showscores", "0",CVAR_ARCHIVE}; // woods #observerhud
cvar_t		scr_shownet = {"scr_shownet", "0",CVAR_ARCHIVE}; // woods #shownet scr_obscenterprint
cvar_t		scr_obscenterprint = {"scr_obscenterprint", "0",CVAR_ARCHIVE}; // woods
cvar_t		scr_obsitems = {"scr_obsitems", "3",CVAR_ARCHIVE}; // 0 off, 1 HUD, 2 rings, 3 both
cvar_t		scr_hints = {"scr_hints", "1",CVAR_ARCHIVE}; // woods #qssmhints
cvar_t		scr_customcursor = {"scr_customcursor", "1", CVAR_ARCHIVE}; // woods #customcursor
cvar_t		scr_fade = {"scr_fade", "0.15", CVAR_ARCHIVE}; // woods #fade -- +startup, -startup/quit; magnitude is seconds
//johnfitz
cvar_t		scr_usekfont = {"scr_usekfont", "0", CVAR_NONE}; // 2021 re-release
cvar_t		cl_predict = { "cl_predict", "0", CVAR_NONE }; // 2021 re-release

cvar_t		scr_demobar_timeout = {"scr_demobar_timeout", "1", CVAR_ARCHIVE}; // woods (iw) #democontrols
cvar_t		scr_viewsize = {"viewsize","100", CVAR_ARCHIVE};
cvar_t		scr_fov = {"fov","90",CVAR_ARCHIVE};	// 10 - 170
cvar_t		scr_fov_adapt = {"fov_adapt","1",CVAR_ARCHIVE};
cvar_t		scr_zoomfov = {"zoom_fov","30",CVAR_ARCHIVE};	// 10 - 170 // woods #zoom (ironwail)
cvar_t		scr_zoomspeed = {"zoom_speed","8",CVAR_ARCHIVE}; // woods #zoom (ironwail)
cvar_t		scr_scopealpha = {"scr_scopealpha",".55",CVAR_ARCHIVE}; // woods #scope
cvar_t		scr_scoperadius = {"scr_scoperadius",".4",CVAR_ARCHIVE}; // woods #scope
cvar_t		scr_scopefadespeed = {"scr_scopefadespeed","70",CVAR_ARCHIVE}; // woods #scope
cvar_t		scr_conspeed = {"scr_conspeed","500",CVAR_ARCHIVE};
cvar_t		scr_centertime = {"scr_centertime","2",CVAR_NONE};
cvar_t		scr_showturtle = {"showturtle","0",CVAR_NONE};
cvar_t		scr_showpause = {"showpause","1",CVAR_NONE};
cvar_t		scr_printspeed = {"scr_printspeed","8",CVAR_NONE};
cvar_t		scr_autoid = {"scr_autoid","1",CVAR_ARCHIVE}; // woods #autoid
cvar_t		scr_damagenumbers = {"scr_damagenumbers","2",CVAR_ARCHIVE | CVAR_USERINFO}; // woods #damagenumbers -- userinfo tells crmod to send //dmg instead of centerprints
cvar_t		scr_damagenumbers_scale = {"scr_damagenumbers_scale","1.5",CVAR_ARCHIVE}; // woods #damagenumbers
cvar_t		scr_scoreboard_teamsort = {"scr_scoreboard_teamsort","0",CVAR_ARCHIVE}; // woods #teamscoreboard
cvar_t		gl_triplebuffer = {"gl_triplebuffer", "1", CVAR_ARCHIVE};
extern cvar_t	r_clearcolor; // woods #fxaa

cvar_t		cl_gun_fovscale = {"cl_gun_fovscale","1",CVAR_ARCHIVE}; // Qrack
cvar_t		cl_menucrosshair = { "cl_menucrosshair","0",CVAR_ARCHIVE}; // woods #menucrosshair

static const float GRENADE_EXPLOSION_TIME = 2.5f; // woods #nadecount
static const float GRENADE_TIMER_WIDTH = 24.0f; // woods #nadecount
/*
 * Screen-space lift for the scr_showgrenadecounter 2 meters. The 12 unit world
 * offset alone collapses to nothing at range, so keep a fixed gap above the
 * model as well.
 */
static const float GRENADE_TIMER_MODEL_LIFT = 6.0f; // woods #nadecount

extern	cvar_t	crosshair;
extern	cvar_t	con_notifyfade; // woods #confade
extern	cvar_t	con_notifyfadetime; // woods #confade

qboolean	scr_initialized;		// ready to draw

qpic_t		*scr_net;
qpic_t		*scr_turtle;
static qboolean scr_obsitems_pics_loaded;

void Sbar_DrawPicAlpha(int x, int y, qpic_t* pic, float alpha); // woods for loading #flagstatus alpha

int			clearconsole;
int			clearnotify;

vrect_t		scr_vrect;

qboolean	scr_disabled_for_loading;
qboolean	scr_drawloading;
float		scr_disabled_time;
static float scr_fade_alpha = 0.0f;
static qboolean scr_startfade_checked = false;
static qboolean scr_startfade_active = false;
static double scr_startfade_start = 0.0;
static qboolean scr_quitfade_running = false;

#define SCR_FADE_MAX_SECONDS		2.0f
#define SCR_QUIT_FADE_FRAME_MSEC	8

int	scr_tileclear_updates = 0; //johnfitz

void SCR_ScreenShot_f (void);
static void SCR_ScreenshotInit (void);
static void SCR_ScreenshotConsumeCompleted (void);
static void SCR_ScreenshotCollectReadbacks (qboolean wait);
void TP_DrawClosestLocText(void); // woods #locext

/*
===============================================================================

CENTER PRINTING

===============================================================================
*/

char		scr_centerstring[1024];
float		scr_centertime_start;	// for slow victory printing
float		scr_centertime_off;
int			scr_center_lines;
int			scr_center_maxcols; // woods #centerprintbg (iw)
int			scr_erase_lines;
int			scr_erase_center;
#define CPRINT_TYPEWRITER	(1u<<0)
#define CPRINT_PERSIST		(1u<<1)
#define CPRINT_TALIGN		(1u<<2)

qboolean	countdown; // #clearcrxcountdown
qboolean	cameras; // woods #crxcamera
qboolean	qeintermission; // woods #qeintermission
qboolean draw; // woods #crxcamera #qeintermission
qboolean crxintermission; // woods #crxintermission
extern qboolean WordFilter_Check(const char* text, char* dest_buffer, size_t buffer_size); // woods #contentfilter

/*
==============
SCR_CenterPrintClear

Drop the centerprint's text along with its timer: intermission and finale drawing
ignore the timer, so leftover text could show if a new finale's message never
reaches SCR_CenterPrint (CSQC consumed it). from vkQuake 1e11785
==============
*/
void SCR_CenterPrintClear (void)
{
	scr_centertime_off = 0;
	scr_centerstring[0] = 0;
	scr_center_lines = 0;
	scr_center_maxcols = 0;
}

/*
==============
SCR_GetCenterPrintWrapLimit -- woods (ironwail) #centerprintwrap

Returns the maximum number of chars to be printed on a single line.

Centerprints use CANVAS_MOD (or CANVAS_OBSERVER), which share the same
horizontal mapping: 960 virtual units at the console scale, centered on the
classic 320-unit screen, so the visible width is glwidth/scale units.
==============
*/
static int SCR_GetCenterPrintWrapLimit (void)
{
	float scale, width;

	if (glwidth <= 0 || vid.conwidth <= 0)
		return 320 >> 3;

	scale = (float)glwidth / vid.conwidth;
	scale = CLAMP (1.0f, scr_conscale.value, scale);
	width = glwidth / scale;

	// avoid overlong lines
	width = LERP (320.0f, width, 0.25f);
	width = CLAMP (320.0f, width, 400.0f);

	return ((int)width) >> 3;
}

/*
==============
SCR_CenterPrint

Called for important messages that should stay in the center of the screen
for a few moments
==============
*/
void SCR_CenterPrint (const char *str) //update centerprint data
{
	unsigned int flags = 0;

	countdown = false; // woods #clearcrxcountdown
	cameras = false; // woods #crxcamera
	qeintermission = false; // woods #qeintermission
	pausedprint = false; // woods #qssmhints

	if (strstr(str, "eyecam") || strstr(str, "chasecam")) // woods #crxcamera
		cameras = true;

	if (cl.modtype == 1) // woods #crxintermission
	{
		const char* val1;
		char buf6[5];
		val1 = Info_GetKey(cl.serverinfo, "timelimit", buf6, sizeof(buf6));

		const char* val2;
		char buf7[10];
		val2 = Info_GetKey(cl.serverinfo, "playmode", buf7, sizeof(buf7));

		const char* val3;
		char buf8[12];
		val3 = Info_GetKey(cl.serverinfo, "intermission", buf8, sizeof(buf8));

		if ((cl.time > atoi(val1) * 60 && (!strcmp(val2, "ffa") || !strcmp(val2, "pug"))) || !strcmp(val3, "on"))
			crxintermission = true;
	}

	if (cl.modtype == 4) // woods #qeintermission
	{ 
		char qfVote[5] = { 214, 239, 244, 229, '\0' }; // quake font red 'Vote'
		char qfTDM[4] = { 212, 196, 205, '\0' }; // quake font red 'TDM'
		char qfMatch[6] = { 205, 225, 244, 227, 232, '\0' }; // quake font red 'Match'
		char qfSummary[8] = { 211, 245, 237, 237, 225, 242, 249, '\0' }; // quake font red 'Summary'

		if (strstr(str, qfVote) || strstr(str, qfTDM) || (strstr(str, qfMatch) && strstr(str, qfSummary))) // woods #qeintermission (Vote For, TDM Stats, Match Summary)  
			qeintermission = true;
		else
			qeintermission = false;
	}

	char qfcountdown[11] = { 227, 239, 245, 238, 244, 228, 239, 247, 238, 186, '\0' }; // woods -- quake font red 'countdown:'

	if (strstr(str, qfcountdown)) // woods #clearcrxcountdown (countdown)
		countdown = true;
	else
		countdown = false;

	char qfPAUSED[7] = { 208, 193, 213, 211, 197, 196, '\0' }; // woods -- quake font red 'PAUSED'

	if ((strstr(str, qfPAUSED)) || (strstr(str, "PAUSED"))) // #showpaused
	{
		if (!cl.match_pause_time) // let client connecting during pause know by setting cl.match_pause_time
			cl.match_pause_time = cl.time;
		
		pausedprint = true; // woods #qssmhints
		return;
	}

	char qfrunequake[18] = { 247, 247, 247, 174, 242, 245, 238, 229, 241, 245, 225, 235, 229, 174, 227, 239, 237, '\0' }; // woods -- quake font red 'www.runequake.com' #autoid

	if ((strstr(str, qfrunequake)))
	{
		cl.modtype = 6;
	}

// ===============================
// woods for center print filter  -> this is #flagstatus
// ===============================

 // begin woods for flagstatus parsing for legacy mods without infokeys

	const char* blueflag;
	char buf[10];
	blueflag = Info_GetKey(cl.serverinfo, "blue flag", buf, sizeof(buf));

	if (blueflag[0] == '\0' || cls.demoplayback) // we only use this if the server does NOT have a infokey for flag status
	{ 
		strncpy(cl.flagstatus, "n", sizeof(cl.flagstatus)); // null flag, reset all flag ... flags :)

		char qfleftbrnbigbrkt[2] = { 128, '\0' }; // quake font left bigger brown bracket

		char qfrbrnsep[3] = { 114, 158, '\0' }; // regular font 'r' + quake font brown spacer -- RED TAKEN
		char qfbrrtbrnbrkt[3] = { 98, 159, '\0' }; // regular font 'b' + quake font brown right smaller bracket -- BLUE TAKEN

		char qfredrbrnsep[3] = { 242, 158, '\0' }; // quake font red 'r' + quake font brown spacer -- RED ABANDONED
		char qfredbrrtbrnbrkt[3] = { 226, 159, '\0' }; // quake font red 'b' + quake font brown right smaller bracket -- BLUE ABANDONED

		if (!strpbrk(str, qfleftbrnbigbrkt)) // crmod MOD print
		{
			// RED

			if (strstr(str, qfrbrnsep) && !strstr(str, qfbrrtbrnbrkt) && !strstr(str, qfredbrrtbrnbrkt)) // red taken
				strncpy(cl.flagstatus, "r", sizeof(cl.flagstatus));

			if (strstr(str, qfredrbrnsep) && !strstr(str, qfbrrtbrnbrkt) && !strstr(str, qfredbrrtbrnbrkt)) // red abandoned
				strncpy(cl.flagstatus, "x", sizeof(cl.flagstatus));

		// BLUE

			if (strstr(str, qfbrrtbrnbrkt) && !strstr(str, qfrbrnsep) && !strstr(str, qfredrbrnsep)) // blue taken
				strncpy(cl.flagstatus, "b", sizeof(cl.flagstatus));

			if (strstr(str, qfredbrrtbrnbrkt) && !strstr(str, qfrbrnsep) && !strstr(str, qfredrbrnsep)) // blue abandoned
				strncpy(cl.flagstatus, "y", sizeof(cl.flagstatus));

		// RED & BLUE

			if ((strstr(str, qfbrrtbrnbrkt)) && (strstr(str, qfrbrnsep))) //  blue & red taken
				strncpy(cl.flagstatus, "p", sizeof(cl.flagstatus));

			if ((strstr(str, qfredbrrtbrnbrkt)) && (strstr(str, qfredrbrnsep))) // blue & red abandoned
				strncpy(cl.flagstatus, "z", sizeof(cl.flagstatus));

			if ((strstr(str, qfredbrrtbrnbrkt)) && (strstr(str, qfrbrnsep))) // blue abandoned, red taken
				strncpy(cl.flagstatus, "j", sizeof(cl.flagstatus));

			if ((strstr(str, qfbrrtbrnbrkt)) && (strstr(str, qfredrbrnsep))) // red abandoned, blue taken
				strncpy(cl.flagstatus, "k", sizeof(cl.flagstatus));
		}
	}

	// end woods for flagstatus parsing

	if (!strcmp(str, "You found a secret area!") && cl.gametype == GAME_DEATHMATCH)
		return;

	if (!strcmp(str, "Your team captured the flag!\n") ||
		!strcmp(str, "Your flag was captured!\n"))
		return;

	char qfflag[5] = { 230, 236, 225, 231, '\0' }; // woods  -- quake font red lowercase 'flag'
	char qfupFLAG[5] = { 198, 204, 193, 199, '\0' }; // woods -- quake font red uppercase 'FLAG'

	char fgmsgbuffer[42];

	q_snprintf(fgmsgbuffer, sizeof(fgmsgbuffer), "Enemy %s has been returned to base!", qfflag);
	if (!strcmp(str, fgmsgbuffer))
		return;

	q_snprintf(fgmsgbuffer, sizeof(fgmsgbuffer), "Your %s has been taken!", qfupFLAG);
	if (!strcmp(str, fgmsgbuffer))
		return;

	q_snprintf(fgmsgbuffer, sizeof(fgmsgbuffer), "Your team has the enemy %s!", qfupFLAG);
	if (!strcmp(str, fgmsgbuffer))
		return;

	q_snprintf(fgmsgbuffer, sizeof(fgmsgbuffer), "Your %s has been returned to base!", qfflag);
	if (!strcmp(str, fgmsgbuffer))
		return;

	if (*str != '/' && cl.intermission)
		flags |= CPRINT_TYPEWRITER | CPRINT_PERSIST | CPRINT_TALIGN;

	//check for centerprint prefixes/flags
	while (*str == '/')
	{
		if (str[1] == '.')
		{	//no more
			str+=2;
			break;
		}
		else if (str[1] == 'P')
			flags |= CPRINT_PERSIST;
		else if (str[1] == 'W')	//typewriter
			flags ^= CPRINT_TYPEWRITER;
		else if (str[1] == 'S')	//typewriter
			flags ^= CPRINT_PERSIST;
		else if (str[1] == 'M')	//masked background
			;
		else if (str[1] == 'O')	//obituary print (lower half)
			;
		else if (str[1] == 'B')	//bottom-align
			;
		else if (str[1] == 'B')	//top-align
			;
		else if (str[1] == 'L')	//left-align
			;
		else if (str[1] == 'R')	//right-align
			;
		else if (str[1] == 'F')	//alternative 'finale' control
		{
			str+=2;
			if (!cl.intermission)
				cl.completed_time = cl.time;
			switch(*str++)
			{
			case 0:
				str--;
				break;
			case 'R':	//remove intermission (no other method to do this)
				cl.intermission = 0;
				break;
			case 'I':	//regular intermission
			case 'S':	//show scoreboard
				cl.intermission = 1;
				break;
			case 'F':	//like svc_finale
				cl.intermission = 2;
				break;
			default:
				break;	//any other flag you want
			}
			vid.recalc_refdef = true;
			continue;
		}
		else if (str[1] == 'I')	//title image
		{
			const char *e;
			str+=2;
			e = strchr(str, ':');
			if (!e)
				e = strchr(str, ' ');	//probably an error
			if (!e)
				e = str+strlen(str)-1;	//error
			str = e+1;
			continue;
		}
		else
			break;
		str+=2;
	}

	int cols; // woods #centerprintbg (iw)
	cols = scr_usekfont.value ? SCR_GetCenterPrintWrapLimit () : 0; // woods (ironwail) #centerprintwrap
	COM_WordWrap (scr_centerstring, str, sizeof(scr_centerstring), cols);
	if (!scr_centerstring[0]) // woods #centerprintbg (iw)
	{
		scr_center_lines = 0;
		scr_center_maxcols = 0;
		return;
	}

	scr_centertime_off = (flags&CPRINT_PERSIST)?999999:scr_centertime.value;
	scr_centertime_start = cl.time;

	if (!cl.intermission)
		scr_centertime_off += q_max(0.f, con_notifyfade.value * con_notifyfadetime.value); // woods #confade

	if (*scr_centerstring && !(flags&CPRINT_PERSIST))
		Con_LogCenterPrint (scr_centerstring);

// count the number of lines for centering
	scr_center_lines = 1;
	scr_center_maxcols = 0; // woods #centerprintbg (iw)
	str = scr_centerstring;
	cols = 0; // woods #centerprintbg (iw)
	while (*str)
	{
		if (*str == '\n')
		{
			scr_center_lines++;
			scr_center_maxcols = q_max(scr_center_maxcols, cols); // woods #centerprintbg (iw)
			cols = -1; // compensate the following ++
		}
		str++;
		cols++;
	}
	scr_center_maxcols = q_max(scr_center_maxcols, cols);
}

static void SCR_DrawCenterStringBG(int y, float alpha) // woods #centerprintbg (iw)
{
	const char* str;
	int i, len, lines, x;

	if (cl.intermission || q_min(scr_center_lines, scr_center_maxcols) <= 0 || alpha <= 0.f)
		return;

	// skip leading empty lines (might be there just to reposition the text)
	str = scr_centerstring;
	while (*str == '\n')
	{
		str++;
		y += CHARSIZE;
	}

	// skip trailing empty lines
	len = (int)strlen(str);
	while (len > 0 && str[len - 1] == '\n')
		--len;

	// count remaining lines
	for (i = 0, lines = 1; i < len; i++)
		if (str[i] == '\n')
			lines++;

	// draw the background
	switch ((int)scr_centerprintbg.value)
	{
	case 1:
		len = (scr_center_maxcols + 3) & ~1;
		x = (320 - len * 8) / 2;
		M_DrawTextBox_WithAlpha(x - 8, y - 12, len, lines + 1, alpha);
		break;

	case 2:
		len = scr_center_maxcols + 2;
		x = (320 - len * 8) / 2;
		Draw_FillPlayer(x, y - 4, len * 8, lines * 8 + 8, CL_PLColours_Parse("0x000000"), alpha-0.5f);

		break;

	case 3:
		Draw_FillPlayer(-(glwidth / 2), y - 4, glwidth, lines * 8 + 8, CL_PLColours_Parse("0x000000"), alpha - 0.2f);
			break;

	default:
		return;
	}
}

void SCR_DrawCenterString (void) //actually do the drawing
{
	char	*start;
	int		l;
	int		x, y;
	int		remaining;
	float	alpha; // woods #confade

	char buf[15];
	char buf2[15];
	const char* realobs;
	const char* star_realobs;
	const char *userinfo = CL_GetSafeRealViewEntityUserinfo();
	realobs = Info_GetKey(userinfo, "observer", buf, sizeof(buf));
	star_realobs = Info_GetKey(userinfo, "*observer", buf2, sizeof(buf2));

	if (!scr_obscenterprint.value && !cameras && !countdown && !qeintermission && !crxintermission &&
		((cl.modtype == 1 || cl.modtype == 4) &&
			((!strcmp(realobs, "eyecam") || !strcmp(realobs, "chase")) ||
				(!strcmp(star_realobs, "eyecam") || !strcmp(star_realobs, "chase")))))
		return;

	if (!strcmp(cl.observer, "y") && (cl.modtype >= 2)) // woods #observer
		GL_SetCanvas(CANVAS_OBSERVER); //johnfitz //  center print moved down near weapon
	else
		GL_SetCanvas(CANVAS_MOD); //johnfitz // woods messages scale with console font size instead

	char filtered_centerstring[1024];
	if (cl_contentfilter.value == 2) // woods #contentfilter
	{
		if (WordFilter_Check(scr_centerstring, filtered_centerstring, sizeof(filtered_centerstring))) {
			// Ensure the filtered string is null-terminated
			filtered_centerstring[sizeof(filtered_centerstring) - 1] = '\0';
			start = filtered_centerstring;
		}
		else {
			start = scr_centerstring;
		}
	}
	else {
		start = scr_centerstring;
	}

// the finale prints the characters one at a time
	if (cl.intermission)
	{
		remaining = scr_printspeed.value * (cl.time - scr_centertime_start);
		alpha = 1.f; // woods #confade
	}
	else
	{
		float fade = q_max(con_notifyfade.value * con_notifyfadetime.value, 0.f); // woods #confade
		remaining = 9999;
		alpha = fade ? q_min(scr_centertime_off / fade, 1.f) : 1.f; // woods #confade
	}

	scr_erase_center = 0;

	if (scr_center_lines <= 4)
		y = 200*0.35;	//johnfitz -- 320x200 coordinate system
	else
		y = 48;
	if (crosshair.value)
		y -= 8;

	SCR_DrawCenterStringBG(y, alpha);

	const plcolour_t white = CL_PLColours_Parse("0xffffff");

	do
	{
	// scan the width of the line
		for (l=0 ; start[l] ; l++)
			if (start[l] == '\n')
				break;
		x = (320 - l*8)/2;	//johnfitz -- 320x200 coordinate system
		// The legacy loop draws before testing remaining--, including at zero.
		int count = (remaining >= 0 && remaining < l) ? remaining + 1 : l;
		Draw_CharactersRGBA (x, y, start, count, white, alpha);
		if (remaining >= 0 && remaining < l)
			return;
		remaining -= l;

		y += 8;
		start += l;

		if (!*start)
			break;
		start++;		// skip the \n
	} while (1);
}

void SCR_CheckDrawCenterString (void)
{
	draw = false; // woods #crxcamera #qeintermission
	
	if (scr_center_lines > scr_erase_lines)
		scr_erase_lines = scr_center_lines;

	scr_centertime_off -= host_frametime;

	if (scr_centertime.value <= 0) // woods #confade
		scr_centertime_off = 0;

	if (scr_centertime_off <= 0 && !cl.intermission)
		return;
	if (key_dest != key_game)
		return;
	if (cl.paused) //johnfitz -- don't show centerprint during a pause
		return;

	if (cl.paused) //johnfitz -- don't show centerprint during a pause
		return;

	if (sb_showscores == true && (cl.gametype == GAME_DEATHMATCH || cl.maxclients > 1)) // woods don't overlap centerprints with scoreboard
		return;

	draw = true; // woods #crxcamera #qeintermission

	SCR_DrawCenterString ();
}

// woods #zoom (ironwail) SCR_ToggleZoom_f, SCR_ZoomDown_f, SCR_ZoomUp_f, SCR_UpdateZoom

/*
====================
SCR_ToggleZoom_f
====================
*/
static void SCR_ToggleZoom_f(void)
{
	if (cl.zoomdir)
		cl.zoomdir = -cl.zoomdir;
	else
		cl.zoomdir = cl.zoom > 0.5f ? -1.f : 1.f;
}

/*
====================
SCR_ZoomDown_f
====================
*/
static void SCR_ZoomDown_f(void)
{
	cl.zoomdir = 1.f;
}

/*
====================
SCR_ZoomUp_f
====================
*/
static void SCR_ZoomUp_f(void)
{
	cl.zoomdir = -1.f;
}

/*
====================
SCR_UpdateZoom
====================
*/
void SCR_UpdateZoom(void)
{
	float speed = scr_zoomspeed.value > 0.f ? scr_zoomspeed.value : 1e6;
	float delta = cl.zoomdir * speed * (cl.time - cl.oldtime);
	if (!delta)
		return;
	cl.zoom += delta;
	if (cl.zoom >= 1.f)
	{
		cl.zoom = 1.f;
		cl.zoomdir = 0.f;
	}
	else if (cl.zoom <= 0.f)
	{
		cl.zoom = 0.f;
		cl.zoomdir = 0.f;
	}
	vid.recalc_refdef = 1;
}

//=============================================================================

/*
====================
AdaptFovx
Adapt a 4:3 horizontal FOV to the current screen size using the "Hor+" scaling:
2.0 * atan(width / height * 3.0 / 4.0 * tan(fov_x / 2.0))
====================
*/
float AdaptFovx (float fov_x, float width, float height)
{
	float	a, x;

	if (cl.statsf[STAT_VIEWZOOM])
		fov_x *= cl.statsf[STAT_VIEWZOOM]/255.0;
	if (fov_x < 1)
		fov_x = 1;
	if (fov_x > 179)
		fov_x = 179;

	if (!scr_fov_adapt.value)
		return fov_x;
	if ((x = height / width) == 0.75)
		return fov_x;
	a = atan(0.75 / x * tan(fov_x / 360 * M_PI));
	a = a * 360 / M_PI;
	return a;
}

/*
====================
CalcFovy
====================
*/
float CalcFovy (float fov_x, float width, float height)
{
	float	a, x;

	if (fov_x < 1 || fov_x > 179)
		Sys_Error ("Bad fov: %f", fov_x);

	x = width / tan(fov_x / 360 * M_PI);
	a = atan(height / x);
	a = a * 360 / M_PI;
	return a;
}

/*
=================
SCR_CalcRefdef

Must be called whenever vid changes
Internal use only
=================
*/
static void SCR_CalcRefdef (void)
{
	float		size, scale; //johnfitz -- scale
	float		zoom; // woods #zoom (ironwail)

// force the status bar to redraw
	Sbar_Changed ();

	scr_tileclear_updates = 0; //johnfitz

// bound viewsize
	if (scr_viewsize.value < 30)
		Cvar_SetQuick (&scr_viewsize, "30");
	if (scr_viewsize.value > 120)
		Cvar_SetQuick (&scr_viewsize, "130");

// bound fov
	if (scr_fov.value < 10)
		Cvar_SetQuick (&scr_fov, "10");
	if (scr_fov.value > 170)
		Cvar_SetQuick (&scr_fov, "170");
	if (scr_zoomfov.value < 10) // woods #zoom (ironwail)
		Cvar_SetQuick(&scr_zoomfov, "10");
	if (scr_zoomfov.value > 170)
		Cvar_SetQuick(&scr_zoomfov, "170"); // woods #zoom (ironwail)

	vid.recalc_refdef = 0;

	//johnfitz -- rewrote this section
	size = scr_viewsize.value;
	scale = CLAMP (1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);

	if (size >= 120 || cl.intermission || (scr_sbaralpha.value < 1 || cl.qcvm.extfuncs.CSQC_DrawHud || cl.qcvm.extfuncs.CSQC_UpdateView)) //johnfitz -- scr_sbaralpha.value. Spike -- simple csqc assumes fullscreen video the same way.
		sb_lines = 0;
	else if (size >= 110)
		sb_lines = 24 * scale;
	else
		sb_lines = 48 * scale;

	size = q_min(scr_viewsize.value, 100.f) / 100;
	//johnfitz

	//johnfitz -- rewrote this section
	r_refdef.vrect.width = q_max(glwidth * size, 96.0f); //no smaller than 96, for icons
	r_refdef.vrect.height = q_min((int)(glheight * size), glheight - sb_lines); //make room for sbar
	r_refdef.vrect.x = (glwidth - r_refdef.vrect.width)/2;
	r_refdef.vrect.y = (glheight - sb_lines - r_refdef.vrect.height)/2;
	//johnfitz

	zoom = cl.zoom;
	zoom *= zoom * (3.f - 2.f * zoom); // smoothstep // woods #zoom (ironwail)
	r_refdef.basefov = LERP(scr_fov.value, scr_zoomfov.value, zoom); // woods #zoom (ironwail)
	r_refdef.fov_x = AdaptFovx(r_refdef.basefov, vid.width, vid.height); // woods #zoom (ironwail)
	r_refdef.fov_y = CalcFovy (r_refdef.fov_x, r_refdef.vrect.width, r_refdef.vrect.height); // woods #zoom (ironwail)

	scr_vrect = r_refdef.vrect;
}


/*
=================
SCR_SizeUp_f

Keybinding command
=================
*/
void SCR_SizeUp_f (void)
{
	Cvar_SetValueQuick (&scr_viewsize, scr_viewsize.value+10);
}


/*
=================
SCR_SizeDown_f

Keybinding command
=================
*/
void SCR_SizeDown_f (void)
{
	Cvar_SetValueQuick (&scr_viewsize, scr_viewsize.value-10);
}

static void SCR_Callback_refdef (cvar_t *var)
{
	vid.recalc_refdef = 1;
	if (key_dest == key_game && host_initialized && scr_viewsize.value != 140 && scr_viewsize.value != 20) // woods
		Con_Printf("screen size: ^m%i\n", (int)scr_viewsize.value);
}

/*
=================
CompleteViewsize_f -- woods #scrviewsize

For tab complete
=================
*/
static void CompleteViewsize_f (cvar_t* cvar, const char* partial)
{
	if (Cmd_Argc() != 2)
		return;

	const char* viewSizes[] = { "30", "40", "50", "60", "70", "80", "90", "100", "110", "120", "130" };
	int viewSizesCount = sizeof(viewSizes) / sizeof(viewSizes[0]);

	for (int i = 0; i < viewSizesCount; ++i) {
		Con_AddToTabList (viewSizes[i], partial, NULL, NULL);
	}
}

/*
==================
SCR_Conwidth_f -- johnfitz -- called when scr_conwidth or scr_conscale changes
==================
*/
void SCR_Conwidth_f (cvar_t *var)
{
	vid.recalc_refdef = 1;
	vid.conwidth = (scr_conwidth.value > 0) ? (int)scr_conwidth.value : (scr_conscale.value > 0) ? (int)(vid.width/scr_conscale.value) : vid.width;
	vid.conwidth = CLAMP (320, vid.conwidth, vid.width);
	vid.conwidth &= 0xFFFFFFF8;
	vid.conheight = vid.conwidth * vid.height / vid.width;
}

/*
==================
SCR_AutoScale_f

Sets UI scale cvars to an automatic value based on resolution
==================
*/
void SCR_AutoScale_f (void)
{
	// default.cfg runs this before the first frame sets glwidth and glheight
	float scale = q_min (vid.width / 640.f, vid.height / 480.f);
	scale = q_max (1.f, scale);
	Cvar_SetValueQuick (&scr_conscale, scale);
	Cvar_SetValueQuick (&scr_menuscale, scale);
	Cvar_SetValueQuick (&scr_sbarscale, scale);
	Cvar_SetValueQuick (&scr_crosshairscale, scale);
}

//============================================================================

/*
==================
SCR_LoadPics -- johnfitz
==================
*/
void SCR_LoadPics (void)
{
	// Drop old WAD pointers on game/HUD changes; decode each icon on first use.
	scr_net = NULL;
	scr_turtle = NULL;
	scr_obsitems_pics_loaded = false;
}

/*
===============
Crosshair_Color_Completion_f -- woods #iwtabcomplete
===============
*/
static void Crosshair_Color_Completion_f(cvar_t* cvar, const char* partial)
{
	Con_AddToTabList("0xffffff", partial, "white", NULL); // #demolistsort add arg
	Con_AddToTabList("0x00d11c", partial, "bright green", NULL); // #demolistsort add arg
	Con_AddToTabList("0xff0000", partial, "red", NULL); // #demolistsort add arg

	return;
}

/*
===============
Clock_Completion_f
===============
*/
static void Clock_Completion_f(cvar_t* cvar, const char* partial)
{
	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "level time", NULL);
	Con_AddToTabList("2", partial, "12hr clock", NULL);
	Con_AddToTabList("3", partial, "24hr clock", NULL);
	Con_AddToTabList("4", partial, "date only", NULL);
	Con_AddToTabList("5", partial, "date + 12hr", NULL);
	Con_AddToTabList("6", partial, "date + 24hr", NULL);
	Con_AddToTabList("7", partial, "showscores date + 12hr", NULL);
	Con_AddToTabList("8", partial, "showscores date + 24hr", NULL);

	return;
}

/*
===============
CenterPrintBg_Completion_f -- woods #iwtabcomplete
===============
*/
static void CenterPrintBg_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "text box", NULL);
	Con_AddToTabList("2", partial, "menu box", NULL);
	Con_AddToTabList("3", partial, "menu strip", NULL);
}

/*
===============
MenuBgStyle_Completion_f -- woods #menubgstyle (iw)
===============
*/
static void MenuBgStyle_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("-1", partial, "auto (r_softemu)", NULL);
	Con_AddToTabList("0", partial, "glquake", NULL);
	Con_AddToTabList("1", partial, "winquake", NULL);
	Con_AddToTabList("2", partial, "winquake scaled", NULL);
	Con_AddToTabList("3", partial, "dosquake", NULL);
}

/*
===============
Sbar_Completion_f -- woods #iwtabcomplete
===============
*/
static void Sbar_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("1", partial, "classic", NULL);
	Con_AddToTabList("2", partial, "quakeworld", NULL);
	Con_AddToTabList("3", partial, "modern/remaster", NULL);
}

/*
===============
ShowSpeed_Completion_f -- woods #iwtabcomplete
===============
*/
static void ShowSpeed_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "numbers", NULL);
	Con_AddToTabList("2", partial, "visual meter", NULL);
}

/*
============================
GrenadeCounter_Completion_f
============================
*/
static void GrenadeCounter_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "center-screen bar", NULL);
	Con_AddToTabList("2", partial, "small bars above grenade models", NULL);
	Con_AddToTabList("3", partial, "pulsing orange/red grenade glow", NULL);
}

static void Powcam_Completion_f (cvar_t *cvar, const char *partial) // woods #powcam
{
	(void)cvar;

	Con_AddToTabList ("0", partial, "off", NULL);
	Con_AddToTabList ("1", partial, "quad and pent spawns", NULL);
	Con_AddToTabList ("2", partial, "quad, pent and ctf captures", NULL);
}

/*
===============
AutoID_Completion_f
===============
*/
static void AutoID_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "show IDs while observing", NULL);
	Con_AddToTabList("2", partial, "also show while playing prewar/practice", NULL);
}

/*
===============
DamageNumbers_Completion_f
===============
*/
static void DamageNumbers_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "crmod centerprint", NULL);
	Con_AddToTabList("1", partial, "floating damage numbers", NULL);
	Con_AddToTabList("2", partial, "floating, rapid hits combined", NULL);
}

/*
===============
ScoreboardTeamSort_Completion_f
===============
*/
static void ScoreboardTeamSort_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "sort players by individual frags", NULL);
	Con_AddToTabList("1", partial, "group by team total when supported", NULL);
}

/*
===============
MatchClock_Completion_f -- woods #iwtabcomplete
===============
*/
static void MatchClock_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "digits auto-red", NULL);
	Con_AddToTabList("2", partial, "red digits", NULL);
	Con_AddToTabList("3", partial, "text", NULL);
}

static void MatchClockCountup_Completion_f(cvar_t* cvar, const char* partial)
{
	Con_AddToTabList("0", partial, "CRMod7 countdown", NULL);
	Con_AddToTabList("1", partial, "CRMod7 elapsed time", NULL);
}

/*
===============
Fade_Completion_f -- woods #iwtabcomplete
===============
*/
static void Fade_Completion_f(cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("0.15", partial, "startup only (default)", NULL);
	Con_AddToTabList("0.3", partial, "startup only", NULL);
	Con_AddToTabList("0.5", partial, "startup only", NULL);
	Con_AddToTabList("1", partial, "startup only", NULL);
	Con_AddToTabList("2", partial, "startup only", NULL);
	Con_AddToTabList("-0.15", partial, "startup and quit", NULL);
	Con_AddToTabList("-0.3", partial, "startup and quit", NULL);
	Con_AddToTabList("-0.5", partial, "startup and quit", NULL);
	Con_AddToTabList("-1", partial, "startup and quit", NULL);
	Con_AddToTabList("-2", partial, "startup and quit", NULL);
}

/*
==================
SCR_CustomCursor_f -- woods #customcursor
Keep OS cursor assets in sync with scr_customcursor changes.
==================
*/
static void SCR_CustomCursor_f(cvar_t* cvar)
{
	LoadCustomCursorImage();
	Con_ReloadIBeamCursor();
	VID_UpdateCursor();
	IN_UpdateGrabs();
}

/*
==================
SCR_Init
==================
*/
extern cvar_t scr_powcam, scr_powcam_size, scr_powcam_intro, scr_powcam_outro; // woods #powcam
static void SCR_Powcam_f (void); // woods #powcam

void SCR_Init (void)
{
	//johnfitz -- new cvars
	Cvar_RegisterVariable (&scr_menuscale);
	Cvar_RegisterVariable (&scr_menubgstyle); // woods #menubgstyle (iw)
	Cvar_SetCompletion (&scr_menubgstyle, &MenuBgStyle_Completion_f);
	Cvar_RegisterVariable (&scr_centerprintbg); // woods #centerprintbg (iw)
	Cvar_SetCompletion (&scr_centerprintbg, &CenterPrintBg_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_sbarscale);
	Cvar_SetCallback (&scr_sbaralpha, SCR_Callback_refdef);
	Cvar_RegisterVariable (&scr_sbaralpha);
	Cvar_RegisterVariable (&scr_sbaralphaqwammo); // woods #sbarstyles
	Cvar_RegisterVariable (&scr_sbarshowqeammo); // woods #sbarstyles
	Cvar_RegisterVariable (&scr_sbar); // woods #sbarstyles
	Cvar_SetCompletion (&scr_sbar, &Sbar_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_sbarfacecolor); // woods #teamface
	Cvar_SetCallback (&scr_conwidth, &SCR_Conwidth_f);
	Cvar_SetCallback (&scr_conscale, &SCR_Conwidth_f);
	Cvar_RegisterVariable (&scr_conwidth);
	Cvar_RegisterVariable (&scr_conscale);
	Cvar_RegisterVariable (&scr_consize); // woods #consize (joequake)
	Cvar_RegisterVariable (&scr_crosshairscale);
	Cvar_RegisterVariable (&scr_crosshaircolor); // woods #crosshair
	Cvar_SetCompletion (&scr_crosshaircolor, &Crosshair_Color_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_crosshairalpha); // woods #crosshair
	Cvar_RegisterVariable (&scr_crosshaircshift); // woods #crosshair
	Cvar_RegisterVariable (&scr_crosshairoutline); // woods #crosshair
	Cvar_RegisterVariable (&scr_crosshair_x); // woods #crosshair
	Cvar_RegisterVariable (&scr_crosshair_y); // woods #crosshair
	Cvar_RegisterVariable (&scr_showfps);
	Cvar_RegisterVariable (&scr_showtitle);
	Cvar_SetCompletion (&scr_clock, &Clock_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_clock);
	Cvar_RegisterVariable (&scr_showgrenadecounter); // woods #nadecount
	Cvar_SetCompletion (&scr_showgrenadecounter, &GrenadeCounter_Completion_f);
	Cvar_RegisterVariable (&scr_ping); // woods #scrping
	Cvar_RegisterVariable(&scr_match_hud); // woods #matchhud
	Cvar_RegisterVariable (&scr_showspeed); // woods #speed
	Cvar_SetCompletion (&scr_showspeed, &ShowSpeed_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_showspeed_y); // woods #speedometer
	Cvar_RegisterVariable (&scr_movekeys); // woods #movementkeys
	Cvar_RegisterVariable (&scr_movekeys_x); // woods #movementkeys
	Cvar_RegisterVariable (&scr_movekeys_y); // woods #movementkeys
	Cvar_RegisterVariable (&scr_movekeys_scale); // woods #movementkeys
	Cvar_RegisterVariable (&scr_matchclock); // woods #varmatchclock
	Cvar_SetCompletion (&scr_matchclock, &MatchClock_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_matchclock_countup); // woods #varmatchclock
	Cvar_SetCompletion (&scr_matchclock_countup, &MatchClockCountup_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&scr_matchclock_y); // woods #varmatchclock
	Cvar_RegisterVariable (&scr_matchclock_x); // woods #varmatchclock
	Cvar_RegisterVariable (&scr_matchclockscale); // woods #varmatchclock
	Cvar_RegisterVariable (&scr_showscores); // woods #observerhud
	Cvar_RegisterVariable (&scr_shownet); // woods #shownet
	Cvar_RegisterVariable (&scr_obscenterprint); // woods
	Cvar_RegisterVariable (&scr_obsitems); // woods
	Cvar_RegisterVariable (&scr_powcam); // woods #powcam
	Cvar_SetCompletion (&scr_powcam, &Powcam_Completion_f); // woods #powcam
	Cvar_RegisterVariable (&scr_powcam_size); // woods #powcam
	Cvar_RegisterVariable (&scr_powcam_intro); // woods #powcam
	Cvar_RegisterVariable (&scr_powcam_outro); // woods #powcam
	Cmd_AddCommand ("powcam", SCR_Powcam_f); // woods #powcam
	Cvar_RegisterVariable (&scr_hints); // woods #qssmhints
	Cvar_RegisterVariable (&scr_customcursor); // woods #customcursor
	Cvar_SetCallback (&scr_customcursor, SCR_CustomCursor_f); // woods #customcursor
	SCR_CustomCursor_f(&scr_customcursor); // woods #customcursor - load cursors with current setting
	Cvar_RegisterVariable (&scr_fade); // woods #fade
	Cvar_SetCompletion (&scr_fade, &Fade_Completion_f); // woods #iwtabcomplete
	//johnfitz
	Cvar_RegisterVariable(&scr_demobar_timeout); // woods (iw) #democontrols
	Cvar_RegisterVariable (&scr_usekfont); // 2021 re-release
	Cvar_RegisterVariable (&cl_predict); // 2021 re-release
	Cvar_SetCallback (&scr_fov, SCR_Callback_refdef);
	Cvar_SetCallback (&scr_fov_adapt, SCR_Callback_refdef); // woods #zoom (ironwail)
	Cvar_SetCallback (&scr_zoomfov, SCR_Callback_refdef);
	Cvar_SetCallback (&scr_viewsize, SCR_Callback_refdef);
	Cvar_RegisterVariable (&scr_fov);
	Cvar_RegisterVariable (&scr_fov_adapt); // woods #zoom (ironwail)
	Cvar_RegisterVariable(&scr_zoomfov); // woods #zoom (ironwail)
	Cvar_RegisterVariable(&scr_zoomspeed);
	Cvar_RegisterVariable (&scr_scopealpha); // woods #scope
	Cvar_RegisterVariable (&scr_scoperadius); // woods #scope
	Cvar_RegisterVariable (&scr_scopefadespeed); // woods #scope
	Cvar_RegisterVariable (&scr_viewsize);
	Cvar_SetCompletion (&scr_viewsize, CompleteViewsize_f); // woods #scrviewsize
	Cvar_RegisterVariable (&scr_conspeed);
	Cvar_RegisterVariable (&scr_showturtle);
	Cvar_RegisterVariable (&scr_showpause);
	Cvar_RegisterVariable (&scr_centertime);
	Cvar_RegisterVariable (&scr_printspeed);
	Cvar_RegisterVariable (&scr_autoid); // woods #autoid
	Cvar_SetCompletion (&scr_autoid, &AutoID_Completion_f);
	Cvar_RegisterVariable (&scr_damagenumbers); // woods #damagenumbers
	Cvar_SetCompletion (&scr_damagenumbers, &DamageNumbers_Completion_f);
	Cvar_RegisterVariable (&scr_damagenumbers_scale); // woods #damagenumbers
	Cvar_RegisterVariable (&scr_scoreboard_teamsort); // woods #teamscoreboard
	Cvar_SetCompletion (&scr_scoreboard_teamsort, &ScoreboardTeamSort_Completion_f);
	Cvar_RegisterVariable (&gl_triplebuffer);
	Cvar_RegisterVariable (&cl_gun_fovscale);
	Cvar_RegisterVariable (&cl_menucrosshair); // woods #menucrosshair
	Cmd_AddCommand ("scr_autoscale",SCR_AutoScale_f);

	SCR_ScreenshotInit ();
	Cmd_AddCommand ("screenshot",SCR_ScreenShot_f);
	Cmd_AddCommand ("sizeup",SCR_SizeUp_f);
	Cmd_AddCommand ("sizedown",SCR_SizeDown_f);

	Cmd_AddCommand("togglezoom", SCR_ToggleZoom_f); // woods #zoom (ironwail)
	Cmd_AddCommand("+zoom", SCR_ZoomDown_f); // woods #zoom (ironwail)
	Cmd_AddCommand("-zoom", SCR_ZoomUp_f); // woods #zoom (ironwail)
	Cmd_AddCommand("hints", Print_Hints_f); // woods #hints

	SCR_LoadPics (); //johnfitz

	scr_initialized = true;

	LoadCustomCursorImage (); // woods #customcursor
	Pong_Init (); // woods #pong
}

//============================================================================

/*
==============
SCR_DrawFPS -- johnfitz
==============
*/
void SCR_DrawFPS (void)
{
	static double	oldtime = 0;
	static double	lastfps = 0;
	static double	lastdrawtime = 0; // woods -- detect gaps in drawing (map loads, etc)
	static int	frames = 0; // woods -- count drawn frames, not host frames
	static qmodel_t	*oldworld = NULL; // woods -- detect map changes
	double	elapsed_time;
	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3); // woods

	if (scr_viewsize.value >= 130)
		return;

	// woods -- restart sampling after a map change or a stall in drawing, so frames that
	// ticked during loading (host frames with no rendering) don't produce a bogus spike
	if (cl.worldmodel != oldworld || realtime < lastdrawtime || realtime - lastdrawtime > 0.25)
	{
		oldworld = cl.worldmodel;
		oldtime = realtime;
		frames = 0;
		lastfps = 0;
	}
	lastdrawtime = realtime;
	frames++;

	elapsed_time = realtime - oldtime;

	// update value every 3/4 second
	if (elapsed_time > 0.75)
	{
		lastfps = frames / elapsed_time;
		oldtime = realtime;
		frames = 0;
	}

	cl.fps = (int)lastfps; // woods #f_config

	if (scr_showfps.value && lastfps > 0) // woods -- hide until first valid sample
	{
		char	st[12];
		int	x, y;
		if (scr_showfps.value == 2)
			q_snprintf(st, sizeof(st), "%4.0f", lastfps);
		else
			q_snprintf(st, sizeof(st), "%4.0f fps", lastfps);

		x = 312 - (strlen(st)<<3); // woods added padding
		if (clampedSbar == 3 && scr_viewsize.value <= 110) // woods #qehud
		{
			GL_SetCanvas(CANVAS_BOTTOMRIGHTQESMALL);
			x = 301;
			y = 140;

			if (!scr_sbarshowqeammo.value)
				y += 36;

			if ((cl.items & IT_KEY1) || (cl.items & IT_KEY2) || (cl.items & IT_SIGIL1) || (cl.items & IT_SIGIL2) || (cl.items & IT_SIGIL3) || (cl.items & IT_SIGIL4))
			{
				if (scr_sbarshowqeammo.value)
					y -= 22;
				if (scr_viewsize.value >= 110 && scr_sbarshowqeammo.value)
					y += 22;
			}
		}
		else
		{
			GL_SetCanvas(CANVAS_BOTTOMRIGHT);
			x = 312;
			y = 186;
		}

		if (scr_clock.value)
			y -= 12; //make room for clock // woods added padding

		Draw_String (x - (strlen(st) << 3), y, st);

		scr_tileclear_updates = 0;
	}
}

// woods (iw) #democontrols

#define DEMOBAR_TIMEBAR_CHARS 38
#define DEMOBAR_CHAR_W 8
#define DEMOBAR_CURSOR_MARGIN 12

static float scr_demobar_prevspeed = 1.0f;
static float scr_demobar_prevbasespeed = 1.0f;
static float scr_demobar_showtime = 1.0f;
static double scr_demobar_force_until = 0.0; // woods #democontrols -- realtime deadline for forced-visible bar

#define DEMOSEEK_SHOWTIME 1.0f
static float scr_demoseek_total = 0.0f; // signed seconds covered by the current run of seeks
static float scr_demoseek_showtime = 0.0f; // counts down only on drawn frames, so long seeks can't eat it

static void SCR_DrawPositiveDiffString (int x, int y, const char *str);

static qboolean SCR_DemoBarEligible(void)
{
	return cls.demoplayback;
}

static int SCR_DemoBarStatusY(void)
{
	// Intermission uses CANVAS_MENU, whose logical height is 200.
	if (cl.intermission)
		return LERP(200, 0, 0.125f) + 8;
	return 240 - 68;
}

static qboolean SCR_DemoBarVisible(void)
{
	if (!SCR_DemoBarEligible())
		return false;

	if (scr_demobar_timeout.value < 0.f)
		return realtime < scr_demobar_force_until || CL_DemoScrubActive();

	return !scr_demobar_timeout.value ||
		cls.demospeed != scr_demobar_prevspeed ||
		cls.basedemospeed != scr_demobar_prevbasespeed ||
		fabs(cls.demospeed) > cls.basedemospeed ||
		scr_demobar_showtime > 0.f ||
		realtime < scr_demobar_force_until ||
		CL_DemoScrubActive();
}

static void SCR_UpdateDemoBarRect(scr_demobar_rect_t *rect)
{
	const int rail_x = 8;

	memset(rect, 0, sizeof(*rect));
	rect->eligible = SCR_DemoBarEligible();
	rect->visible = SCR_DemoBarVisible();
	rect->canvas = cl.intermission ? CANVAS_MENU : CANVAS_SBAR2;

	if (!rect->eligible)
		return;

	rect->rail_y = SCR_DemoBarStatusY() - DEMOBAR_CHAR_W;
	rect->seek_min_x = rail_x + DEMOBAR_CURSOR_MARGIN;
	rect->seek_max_x = rail_x + (DEMOBAR_TIMEBAR_CHARS - 1) * DEMOBAR_CHAR_W - DEMOBAR_CURSOR_MARGIN;
	rect->hit_x1 = rail_x - DEMOBAR_CHAR_W;
	rect->hit_x2 = rail_x + DEMOBAR_TIMEBAR_CHARS * DEMOBAR_CHAR_W + DEMOBAR_CHAR_W;
	rect->hit_y1 = rect->rail_y - 24;
	rect->hit_y2 = rect->rail_y + 24;
}

qboolean SCR_GetDemoBarRect(scr_demobar_rect_t *out)
{
	scr_demobar_rect_t rect;

	SCR_UpdateDemoBarRect(&rect);
	if (out)
		*out = rect;
	return rect.eligible;
}

static qboolean SCR_UpdateDemoBarVisibility(float frame_time)
{
	const qboolean force_show = (realtime < scr_demobar_force_until);

	if (!SCR_DemoBarEligible())
	{
		scr_demobar_showtime = 0.f;
		return false;
	}

	if (scr_demobar_timeout.value < 0.f)
	{
		scr_demobar_showtime = 0.f;
		return SCR_DemoBarVisible();
	}

	if (cls.demospeed != scr_demobar_prevspeed ||
		cls.basedemospeed != scr_demobar_prevbasespeed ||
		fabs(cls.demospeed) > cls.basedemospeed ||
		!scr_demobar_timeout.value ||
		force_show ||
		CL_DemoScrubActive())
	{
		scr_demobar_prevspeed = cls.demospeed;
		scr_demobar_prevbasespeed = cls.basedemospeed;
		scr_demobar_showtime = scr_demobar_timeout.value > 0.f ? scr_demobar_timeout.value : 1.f;
	}
	else
	{
		scr_demobar_showtime -= frame_time;
		if (scr_demobar_showtime < 0.f)
			scr_demobar_showtime = 0.f;
	}

	return SCR_DemoBarVisible();
}

/*
==============
SCR_ShowDemoBar
==============
*/
void SCR_ShowDemoBar (void)
{
	SCR_ShowDemoBarFor (1.0f);
}

void SCR_ShowDemoBarFor (float seconds)
{
	if (!SCR_DemoBarEligible())
		return;
	scr_demobar_force_until = realtime + q_max (0.0f, seconds);
}

/*
==============
SCR_AddDemoSeek

Seeks in the same direction add up while the number is still on screen;
changing direction starts a new count.
==============
*/
void SCR_AddDemoSeek (int direction, float seconds)
{
	if (scr_demoseek_showtime <= 0.f || scr_demoseek_total * direction < 0.f)
		scr_demoseek_total = 0.f;
	scr_demoseek_total += direction * seconds;
	scr_demoseek_showtime = DEMOSEEK_SHOWTIME;
}

void SCR_ClearDemoSeek (void)
{
	scr_demoseek_total = 0.f;
	scr_demoseek_showtime = 0.f;
}

/*
==============
SCR_DrawDemoControls
==============
*/
void SCR_DrawDemoControls(void)
{
	qboolean			have_display_time = false;
	int					i, len, x, y, min, sec, canvasleft, canvasright, match_time;
	float				frac;
	float				display_pct;
	float				display_time;
	const char* str;
	char				name[31]; // size chosen to avoid overlap with side text
	
	static float smoothedFrameTime = 0.002f;  // Initial frame time for 500 FPS
	const float smoothingFactor = 0.1f;

	smoothedFrameTime = (host_frametime * smoothingFactor) + (smoothedFrameTime * (1.0f - smoothingFactor));

	canvasleft = 0;
	canvasright = 320;

	if (scr_demoseek_showtime > 0.f)
		scr_demoseek_showtime -= smoothedFrameTime;

	if (!SCR_UpdateDemoBarVisibility(smoothedFrameTime))
		return;

	if (CL_DemoScrub_GetDisplayPercent(&display_pct))
		frac = CLAMP(0.f, display_pct / 100.f, 1.f);
	else
	{
		// Approximate the fraction of the demo that's already been played back
		// based on the current file offset and total demo size.
		frac = (FS_ftell(&cls.demo_read) - cls.demofilestart) / (double)cls.demofilesize;
		frac = CLAMP(0.f, frac, 1.f);
	}

	if (cl.intermission)
	{
		GL_SetCanvas(CANVAS_MENU);
	}
	else
	{
		GL_SetCanvas(CANVAS_SBAR2);
	}
	y = SCR_DemoBarStatusY();
	x = (canvasleft + canvasright) / 2 - DEMOBAR_TIMEBAR_CHARS / 2 * DEMOBAR_CHAR_W;

	// Draw status box background
	//GL_SetCanvasColor(1.f, 1.f, 1.f, scr_sbaralpha.value);
	M_DrawTextBox(x - DEMOBAR_CHAR_W, y - DEMOBAR_CHAR_W, DEMOBAR_TIMEBAR_CHARS, 1);
	//GL_SetCanvasColor(1.f, 1.f, 1.f, 1.f);

	// Print playback status on the left (paused/playing/fast-forward/rewind)
	// Note: character #13 works well as a forward symbol, but Alkaline 1.2 changes it to a disk.
	// If we have a custom conchars texture we switch to a safer alternative, the '>' character.
	if (!cls.demospeed)
		str = "II";
	else if (fabs(cls.demospeed) > 1.f)
		str = ">>";
	else
		str = custom_conchars ? ">" : "\xD";
	if (cls.demospeed >= 0.f)
		M_Print(x, y, str);
	else
	{
		str = "<<";
		M_Print(x, y, str);
	}

	// Print base playback speed on the right
	if (!cls.basedemospeed)
		str = "";
	else if (fabs(cls.basedemospeed) >= 1.f)
		str = va("%gx", fabs(cls.basedemospeed));
	else
		str = va("1/%gx", 1.f / fabs(cls.basedemospeed));
	M_Print(x + (DEMOBAR_TIMEBAR_CHARS - strlen(str)) * DEMOBAR_CHAR_W, y, str);

	// Print demo name in the center
	COM_StripExtension(COM_SkipPath(cls.demofilename), name, sizeof(name));
	x = (canvasleft + canvasright) / 2;
	M_Print(x - strlen(name) * DEMOBAR_CHAR_W / 2, y, name);

	// Draw seek bar rail
	{
		drawcharbatch_t rail;
		x = (canvasleft + canvasright) / 2 - DEMOBAR_TIMEBAR_CHARS / 2 * DEMOBAR_CHAR_W;
		y -= DEMOBAR_CHAR_W;
		Draw_BeginCharacterBatch (&rail);
		Draw_BatchCharacter(&rail, x - DEMOBAR_CHAR_W, y, 128);
		for (i = 0; i < DEMOBAR_TIMEBAR_CHARS; i++)
			Draw_BatchCharacter(&rail, x + i * DEMOBAR_CHAR_W, y, 129);
		Draw_BatchCharacter(&rail, x + i * DEMOBAR_CHAR_W, y, 130);

		x += ((DEMOBAR_TIMEBAR_CHARS - 1) * DEMOBAR_CHAR_W - (2 * DEMOBAR_CURSOR_MARGIN)) * frac;
		x += DEMOBAR_CURSOR_MARGIN;

		// Now draw the seek bar cursor with the adjusted 'x' position
		Draw_BatchCharacter(&rail, x, y, 131);
		Draw_EndCharacterBatch (&rail);
	}

	// Print current time above the cursor
	y -= 11;
	if (CL_DemoScrub_GetDisplayTime(&display_time))
	{
		sec = (int)display_time;
		have_display_time = true;
	}
	else
		sec = (int)cl.time;
	min = sec / 60;
	sec %= 60;

	if (!have_display_time && cl.teamgame) // pq match time
	{
		if (cl.match_pause_time)
			match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.match_pause_time - cl.last_match_time));
		else
			match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.time - cl.last_match_time));
		min = match_time / 60;
		sec = match_time - 60 * min;

		if (min < 0) 
			min = 0;
		if (sec < 0) 
			sec = 0;
	}

	str = va("%i:%02i", min, sec);
	x -= (strchr(str, ':') - str) * DEMOBAR_CHAR_W; // align ':' with cursor
	len = strlen(str);
	// M_DrawTextBox effectively rounds width up to a multiple of 2,
	// so if our length is odd we pad by half a character on each side
	//GL_SetCanvasColor(1.f, 1.f, 1.f, scr_sbaralpha.value);
	M_DrawTextBox(x - DEMOBAR_CHAR_W - (len & 1) * DEMOBAR_CHAR_W / 2, y - DEMOBAR_CHAR_W, len + (len & 1), 1);
//	GL_SetCanvasColor(1.f, 1.f, 1.f, 1.f);
	Draw_String(x, y, str);

	// Seconds skipped by the arrow or J/L keys, in gold above the current time
	if (scr_demoseek_showtime > 0.f && Q_rint(scr_demoseek_total) != 0)
	{
		x += len * DEMOBAR_CHAR_W / 2;
		y -= 14;
		str = va("%+i", Q_rint(scr_demoseek_total));
		SCR_DrawPositiveDiffString(x - (int)strlen(str) * DEMOBAR_CHAR_W / 2, y, str);
	}

	// Label the bar when demo eyecam is enabled so the viewer can tell
	// whether the current camera is being overridden or just eligible.
	if (cl_demo_eyecam.value)
	{
		// Below the status box, with a small gap of spacing.
		int eyecam_y = SCR_DemoBarStatusY() + DEMOBAR_CHAR_W * 2 + 4;

		if (cl.demo_eyecam_target > 0)
		{
			const char *eyecam_str = "demo eyecam enabled and active";
			int eyecam_x = (canvasleft + canvasright) / 2 - (int)strlen(eyecam_str) * DEMOBAR_CHAR_W / 2;
			M_Print(eyecam_x, eyecam_y, eyecam_str);
		}
		else
		{
			const char *prefix = "demo eyecam enabled but ";
			const char *emphasis = "not";
			const char *suffix = " active";
			int total_chars = (int)(strlen(prefix) + strlen(emphasis) + strlen(suffix));
			int eyecam_x = (canvasleft + canvasright) / 2 - total_chars * DEMOBAR_CHAR_W / 2;

			M_Print(eyecam_x, eyecam_y, prefix);
			eyecam_x += (int)strlen(prefix) * DEMOBAR_CHAR_W;
			M_PrintWhite(eyecam_x, eyecam_y, emphasis);
			eyecam_x += (int)strlen(emphasis) * DEMOBAR_CHAR_W;
			M_Print(eyecam_x, eyecam_y, suffix);
		}
	}
}


/*
==============
SCR_DrawClock -- johnfitz
==============
*/
void SCR_DrawClock (void)
{
	char	str[30];
	int x,y;
	int mode = (int)scr_clock.value;

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	if (mode < 1 || mode > 8 || scr_viewsize.value >= 130)
		return;

	if (mode == 1)
	{
		int minutes = (int)cl.time / 60;
		int seconds = (int)cl.time % 60;
		sprintf(str, "%02i:%02i", minutes, seconds);
	}
	else
	{
		static time_t cached_systime = (time_t)-1;
		static int cached_mode = -1;
		static qboolean cached_showscores = false;
		static char cached_str[30];
		time_t systime = time(0);

		if (systime != cached_systime || mode != cached_mode || sb_showscores != cached_showscores)
		{
			struct tm* loct = localtime(&systime);
			cached_systime = systime;
			cached_mode = mode;
			cached_showscores = sb_showscores;

			if (loct == NULL)
				strcpy(cached_str, "time error");
			else
			{
				switch (mode)
				{
				case 2:
					strftime(cached_str, sizeof(cached_str), "%I:%M %p", loct);
					if (cached_str[0] == '0')
						memmove(cached_str, cached_str + 1, strlen(cached_str));
					break;
				case 3:
					strftime(cached_str, sizeof(cached_str), "%X", loct);
					break;
				case 4:
					strftime(cached_str, sizeof(cached_str), "%m/%d/%Y", loct);
					break;
				case 5:
					strftime(cached_str, sizeof(cached_str), "%m/%d/%Y %I:%M %p", loct);
					if (cached_str[11] == '0')
						memmove(cached_str + 11, cached_str + 12, strlen(cached_str + 11));
					break;
				case 6:
					strftime(cached_str, sizeof(cached_str), "%m/%d/%Y %X", loct);
					break;
				case 7:
					if (sb_showscores)
						strftime(cached_str, sizeof(cached_str), "%m/%d/%y", loct);
					else
					{
						strftime(cached_str, sizeof(cached_str), "%I:%M %p", loct);
						if (cached_str[0] == '0')
							memmove(cached_str, cached_str + 1, strlen(cached_str));
					}
					break;
				case 8:
					if (sb_showscores)
						strftime(cached_str, sizeof(cached_str), "%m/%d/%y", loct);
					else
						strftime(cached_str, sizeof(cached_str), "%X", loct);
					break;
				}
			}
		}
		q_strlcpy(str, cached_str, sizeof(str));
	}

	//draw it

	if (clampedSbar == 3 && scr_viewsize.value <= 110) // woods #qehud
	{
		GL_SetCanvas(CANVAS_BOTTOMRIGHTQESMALL);
		x = 301;
		y = 140;

		if (!scr_sbarshowqeammo.value)
			y += 36;

		if ((cl.items & IT_KEY1) || (cl.items & IT_KEY2) || (cl.items & IT_SIGIL1) || (cl.items & IT_SIGIL2) || (cl.items & IT_SIGIL3) || (cl.items & IT_SIGIL4))
		{
			if (scr_sbarshowqeammo.value)
				y -= 22;
			if (scr_viewsize.value >= 110 && scr_sbarshowqeammo.value)
				y += 22;
		}

	}
	else
	{ 
		GL_SetCanvas(CANVAS_BOTTOMRIGHT);
		x = 312;
		y = 186;
	}

	Draw_String(x - (strlen(str) << 3), y, str); // woods added padding
	scr_tileclear_updates = 0;
}

/*
==================
SCR_PollPing

Keeps scoreboard pings fresh while scr_ping or a CSQC HUD/scoreboard may be
showing them. Runs whether or not SCR_ShowPing draws anything.
==================
*/
static void SCR_PollPing (void)
{
	qboolean csqc_hud = cl.qcvm.progs &&
		(cl.qcvm.extfuncs.CSQC_DrawHud || cl.qcvm.extfuncs.CSQC_DrawScores || cl.qcvm.extfuncs.CSQC_UpdateView);

	if (cl.gametype != GAME_DEATHMATCH || cls.state != ca_connected || cls.demoplayback)
		return;
	if (key_dest == key_console) // dont update when console down
		return;
	if (!scr_ping.value && !csqc_hud)
		return;
	Sbar_PollScoreboardPings ();
}

/*
==================
SCR_Show_Ping -- added by woods #scrping
==================
*/
void SCR_ShowPing(void)
{
	int	i, k, l;
	int	x, y;
	char	num[12];
	scoreboard_t* s;

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	if (scr_viewsize.value >= 130)
		return;

	ct = (int)((SDL_GetTicks() - maptime) / 1000); // woods connected map time #maptime

	if (cl.gametype == GAME_DEATHMATCH && cls.state == ca_connected) {

		if (scr_ping.value) {

			GL_SetCanvas (CANVAS_BOTTOMLEFT2); //johnfitz woods 9/2/2021

			Sbar_SortFrags (false);

			// draw the text
			l = scoreboardlines;

			x = 46; //johnfitz -- simplified becuase some positioning is handled elsewhere
			y = 20;

			if (clampedSbar == 3 && scr_viewsize.value <= 110) // #qehud
			{
				GL_SetCanvas(CANVAS_BOTTOMLEFTQESMALL);
				if (cl.stats[STAT_ARMOR] < 1)
					y = 140;
				else
					y = 114;
				x = 61;				
			}
			else
			{
				x = 46;
				y = 86;
			}

			for (i = 0; i < l; i++)
			{
				k = fragsort[i];
				s = &cl.scores[k];
				if (!s->name[0])
					continue;

				if (fragsort[i] == cl.realviewentity - 1) {

					q_snprintf(num, sizeof(num), "%i%s", s->ping,
						(scr_ping.value == 1 || scr_ping.value == 3) ? " ms" : "");

					if (ct > 5 && !scr_con_current) // dont update when console down or report ping 0
						M_PrintWhite (x - 8 * 5, y, num); //johnfitz -- was Draw_String, changed for stretched overlays 
				}
			}

		}
	}

}

/*
==================
SCR_ShowPL -- added by woods #scrpl
==================
*/
void SCR_ShowPL(void)
{
	static int lastPL = 0;
	static Uint64 lastPLTime = 0;
	char			num[12];

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	if (scr_viewsize.value >= 130)
		return;

	if (!scr_ping.value)
		return;

	ct = (int)((SDL_GetTicks() - maptime) / 1000); // woods connected map time #maptime

	if (cl.gametype == GAME_DEATHMATCH && cls.state == ca_connected)
	{
		int currentPL = cl.packetloss; // directly use the integer value

		// If there is a new packet loss value, store it and reset scrpacketloss
		if (currentPL > 0) {
			lastPL += currentPL;
			lastPLTime = SDL_GetTicks(); // Update the time when the new value is received
			cl.packetloss = 0; // Reset scrpacketloss to 0
		}

		// Determine if the stored value should be displayed
		Uint64 elapsedTime = SDL_GetTicks() - lastPLTime;
		if (elapsedTime < 3000) { // Show for 1 second

			int	x, y;

			if (clampedSbar == 3) // #qehud
			{
				GL_SetCanvas(CANVAS_BOTTOMLEFTQESMALL);
				x = 20;
				if (cl.stats[STAT_ARMOR] < 1)
					y = 129;
				else
					y = 103;
				if (!scr_ping.value)
					y += 10;
			}
			else
			{
				GL_SetCanvas(CANVAS_BOTTOMLEFT2);
				x = 6;
				y = 77;
				if (!scr_ping.value)
					y += 10;
			}

			if (key_dest != key_console && ((ct != (int)cl.time) && (ct > 6)))
			{
				q_snprintf(num, sizeof(num), "%i%s", lastPL, scr_ping.value == 3 ? " pl" : "");
				M_Print(x, y, num);

			}
		}
		else
		{
			lastPL = 0;
		}
	}
}

/*====================
SCR_DrawMatchClock    woods (Adapted from Sbar_DrawFrags from r00k) draw match clock upper right corner #matchhud
====================
*/

#define MATCHCLOCK_MAX_ELAPSED_SECONDS (999.0 * 60.0 + 59.0)

// Track current minute-digit count (1-3) for the numeric match clock (modes 1/2)
// Baseline alignment assumes 3 digits; other HUD elements can offset relative to this
static int scr_matchclock_minute_digits = 3;
static int scr_matchclock_narrow_digits = 0; // count of '1' digits in minutes (visually narrower in sb_nums)
static qboolean SCR_GetRoundHudString(char *num, size_t num_size);

static qboolean SCR_MatchScoresHaveLiveData(void)
{
	char buf[10];
	char buf2[10];
	const char *uiplaymode;
	const char *siplaymode;

	if (scr_viewsize.value >= 130 || cl.gametype != GAME_DEATHMATCH)
		return false;

	uiplaymode = Info_GetKey(CL_GetSafeRealViewEntityUserinfo(), "mode", buf, sizeof(buf));
	siplaymode = Info_GetKey(cl.serverinfo, "playmode", buf2, sizeof(buf2));

	if (!q_strcasecmp(uiplaymode, "ffa") || !q_strcasecmp(siplaymode, "ffa"))
		return true;

	if (cl.modetype == 3)
		return false;

	return (cl.teamgame || cl.modetype == 8);
}

static qboolean SCR_LivePreviewUseSyntheticMatchScores(void)
{
	return (M_LivePreview_UseMatchScores() &&
			scr_match_hud.value &&
			!SCR_MatchScoresHaveLiveData());
}

static qboolean SCR_IsCRMod7(void)
{
	char mod[64] = "", modname[64] = "";

	Info_GetKey(cl.serverinfo, "mod", mod, sizeof(mod));
	Info_GetKey(cl.serverinfo, "modname", modname, sizeof(modname));

	return cl.modtype == 3 || q_strcasestr(mod, "crmod") || q_strcasestr(modname, "crmod");
}

static qboolean SCR_IsCRMod7MatchMode(void)
{
	char mode[16] = "", playmode[16] = "";

	Info_GetKey(cl.serverinfo, "mode", mode, sizeof(mode));
	Info_GetKey(cl.serverinfo, "playmode", playmode, sizeof(playmode));

	// Prefer live serverinfo because CRMod7 can change modes without a new
	// signon. Fall back to the cached classifications for older servers.
	if (playmode[0])
	{
		if (q_strcasecmp(playmode, "match"))
			return false;
	}
	else if (cl.playmode != 1)
		return false;

	if (mode[0])
		return !q_strcasecmp(mode, "dm") || !q_strcasecmp(mode, "ctf");

	return cl.modetype == 1 || cl.modetype == 2;
}

static qboolean SCR_IsBarePositiveInteger(const char *value)
{
	char *end;
	long minutes;

	if (!value[0] || value[0] < '0' || value[0] > '9')
		return false;

	minutes = strtol(value, &end, 10);
	return !*end && minutes > 0 && minutes <= INT_MAX / 60;
}

qboolean SCR_GetCRMod7CountupTime(int *elapsed_time)
{
	char intermission[16] = "";
	char timelimit[64] = "";
	double sample_time, elapsed_seconds;

	if (!elapsed_time || !scr_matchclock_countup.value || !SCR_IsCRMod7() ||
		!SCR_IsCRMod7MatchMode() || !cl.match_elapsed_valid ||
		cl.minutes < 0 || cl.minutes >= 254 ||
		cl.seconds < 0 || cl.seconds > 59 || countdown)
		return false;

	// CRMod7 publishes a bare positive timelimit only while a timed match is
	// running. Pre-match, waiting, sudden-death, and final-score states use
	// prose; intermission also reuses the ProQuake timer for its vote countdown.
	Info_GetKey(cl.serverinfo, "intermission", intermission, sizeof(intermission));
	Info_GetKey(cl.serverinfo, "timelimit", timelimit, sizeof(timelimit));
	if (!q_strcasecmp(intermission, "on") || !SCR_IsBarePositiveInteger(timelimit))
		return false;

	// Rewind snapshots do not restore arbitrary client_state_t fields. Timer
	// packets reseed the accumulator, but keep the fallback visible between
	// those packets instead of briefly displaying elapsed time from the future.
	if (cls.demoplayback && (cls.demospeed < 0 ||
		cl.time + 0.25 < cl.match_elapsed_last_update_time))
		return false;

	sample_time = cl.match_pause_time ? cl.match_pause_time : cl.time;
	elapsed_seconds = CLAMP(0.0,
		cl.match_elapsed_time + q_max(0.0, sample_time - cl.last_match_time),
		MATCHCLOCK_MAX_ELAPSED_SECONDS);
	*elapsed_time = floor(elapsed_seconds);
	return true;
}

void SCR_DrawMatchClock(void)
{
	char			num[22] = "empty";
	char			round_num[22];
	qboolean		show_round_hud, final_seconds;
	int				teamscores, minutes, seconds;
	int				match_time, tl;

	if (SCR_LivePreviewUseSyntheticMatchScores())
		return;

	match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.time - cl.last_match_time));
	minutes = match_time / 60;
	seconds = match_time - 60 * minutes;
	teamscores = cl.teamgame;
	final_seconds = false;
	show_round_hud = SCR_GetRoundHudString(round_num, sizeof(round_num));
	// Wipeout uses the ProQuake match-time fields for a contextual respawn
	// countdown.  Prefer it to the round indicator while the mod supplies one.
	if (cl.modetype == 6 && (cl.minutes || cl.seconds))
		show_round_hud = false;

	if (scr_viewsize.value >= 130)
		return;

	if (!teamscores && cl.minutes == 255)
		return;

	GL_SetCanvas(CANVAS_TOPRIGHT2);

	if ((teamscores) && !(cl.minutes != 255)) // display 0.00 for pre match mode in DM
	{
		if (show_round_hud)
			q_strlcpy(num, round_num, sizeof(num));
		else
			sprintf(num, "%3d:%02d", 0, 0);
		Draw_String(((314 - (strlen(num) << 3)) + 1), 195 - 8, num);
	}

	if ((cl.minutes != 255)) // hack for crmod 6.6
	{
		if (cl.playmode == 2 || (cl.modetype != 3 && cl.playmode == 2) || netquakeio || (!teamscores && cl.modtype == 3)) // display count up to timelimit in normal/ffa mode
		{
			minutes = cl.time / 60;
			seconds = cl.time - 60 * minutes;
			minutes = minutes & 511;

			if (crxintermission) // woods #crxintermission
				sprintf(num, "%3d:%02d", 0, 0);
			else
				sprintf(num, "%3d:%02d", minutes, seconds);
		}

		if (cl.teamcolor[0] && cl.modetype != 3) // display timelimit if we can get it if there is a team
		{
			if (cl.modtype == 1) // nq crx server check, if so parse serverinfo for timelimit
			{
				char buf[10];
				const char* simt;
				simt = Info_GetKey(cl.serverinfo, "matchtime", buf, sizeof(buf));
				tl = atoi(simt);

				char buf2[10];
				const char* mode;
				mode = Info_GetKey(cl.serverinfo, "mode", buf2, sizeof(buf2));

				if (!q_strcasecmp(mode, "ca") || !q_strcasecmp(mode, "clanarena") || !q_strcasecmp(mode, "wipeout"))
					tl = 0;

			}
			else if (cl.modtype == 4) // qecrx server check, if so parse userinfo for timelimit
			{
				char buf[10];
				const char* uimt;
				uimt = Info_GetKey(CL_GetSafeRealViewEntityUserinfo(), "matchtime", buf, sizeof(buf)); // userinfo (qecrx)
				tl = atoi(uimt);
			}
			else
				tl = 0; // if no timelimit available, set clock to 0:00

			sprintf(num, "%3d:%02d", tl, 0);
		}

		if (cl.minutes || cl.seconds) // counter is rolling
		{
			if (cl.match_pause_time)
				match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.match_pause_time - cl.last_match_time));
			else
				match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.time - cl.last_match_time));
			minutes = q_max(0, floor(match_time / 60));
			seconds = q_max(0, match_time - 60 * floor(match_time / 60));
			final_seconds = teamscores && minutes == 0 && seconds > 0 && seconds < 15;

			if (!show_round_hud && SCR_GetCRMod7CountupTime(&match_time))
			{
				minutes = match_time / 60;
				seconds = match_time - 60 * minutes;
			}
			sprintf(num, "%3d:%02d", minutes, seconds);
		}

		if (cl.seconds >= 128) // DM CRMOD 6.6 countdown, second count inaccurate in countdown, fix it
		{
			sprintf(num, " 0:%02d", cl.seconds - 128);
			final_seconds = teamscores && cl.seconds - 128 > 0 && cl.seconds - 128 < 15;
		}

		if (show_round_hud)
			q_strlcpy(num, round_num, sizeof(num));

		// now lets draw the clocks

		// Always update scr_matchclock_minute_digits based on the current clock string
		// so other HUD elements (like differentials) can align even when the clock
		// itself is hidden or drawn in a different mode.
		if (!show_round_hud)
		{
			char* p_clock = num;
			int minutes_for_digits = 0;
			int narrow_count = 0;

			while (*p_clock == ' ')
				p_clock++;

			if (*p_clock >= '0' && *p_clock <= '9')
			{
				if (*p_clock == '1') narrow_count++;
				minutes_for_digits = (*p_clock++ - '0');
				if (*p_clock >= '0' && *p_clock <= '9')
				{
					if (*p_clock == '1') narrow_count++;
					minutes_for_digits = minutes_for_digits * 10 + (*p_clock++ - '0');
				}
				if (*p_clock >= '0' && *p_clock <= '9')
				{
					if (*p_clock == '1') narrow_count++;
					minutes_for_digits = minutes_for_digits * 10 + (*p_clock++ - '0');
				}
			}

			scr_matchclock_minute_digits = (minutes_for_digits >= 100) ? 3 : ((minutes_for_digits >= 10) ? 2 : 1);
			scr_matchclock_narrow_digits = narrow_count;
		}
		else
		{
			scr_matchclock_minute_digits = 3;
			scr_matchclock_narrow_digits = 0;
		}

		if (!strcmp(num, "empty"))
			return;

		if (qeintermission && !cl.teamcolor[0])
			return;

		if (scr_match_hud.value)
		{
			if (!show_round_hud && (final_seconds || cl.seconds >= 128)) // color last 15 seconds to draw attention cl.seconds >= 128 is for CRMOD
				M_Print(((314 - (strlen(num) << 3)) + 1), 195 - 8, num); // M_Print is colored text
			else
				Draw_String(((314 - (strlen(num) << 3)) + 1), 195 - 8, num);
		}

		if (crxintermission) // woods #crxintermission
			return;

		if (key_dest == key_menu) // woods #menuclear
			return;

		if (countdown && draw) // woods #clearcrxcountdown
			return;

		if (qeintermission && draw) // woods #qeintermission
			return;

		if (scr_matchclock.value) // woods #varmatchclock draw variable clock where players want based on their x, y cvar
		{
			GL_SetCanvas(CANVAS_MATCHCLOCK);

			float  s       = CLAMP(0.05f, scr_matchclockscale.value, 8.0f);

			float  view_w  = scr_vrect.width  / s;
			float  view_h  = scr_vrect.height / s;

            float user_x_percent = CLAMP(0.0f, scr_matchclock_x.value, 100.0f);
            float user_y_percent = CLAMP(0.0f, scr_matchclock_y.value, 100.0f);

            float  base_x  = (user_x_percent / 100.0f) * view_w;
            float  base_y  = (user_y_percent / 100.0f) * view_h;

			if (sb_showscores == false && (cl.gametype == GAME_DEATHMATCH && cls.state == ca_connected)) // woods don't overlap crosshair with scoreboard
			{
				int scr_matchclock_int = (int)scr_matchclock.value; // get the integer part of scr_matchclock.value

				char buf3[10];
				const char* mode;
				mode = Info_GetKey(cl.serverinfo, "mode", buf3, sizeof(buf3));

				if (!q_strcasecmp(mode, "ca") || !q_strcasecmp(mode, "clanarena") || !q_strcasecmp(mode, "wipeout"))
					return;
				
				if (scr_matchclock_int == 1 || scr_matchclock_int == 2)
				{
					if (!Sbar_EnsurePics ()) // sb_nums/sb_colon load lazily
						return;

					int color = 0; // Default to brown

					if (scr_matchclock.value == 2)
						color = 1; // red

					// calculate the border thickness based on the tenths place of scr_matchclock.value
					float border = fmod(scr_matchclock.value, 1.0f); // extract the decimal part for the border thickness
					if (border == 0.0f) border = 0.4f; // default border if no tenths place is provided

					char* p = num; // manually parse the `num` string to extract minutes and seconds

					while (*p == ' ') p++;  // skip leading spaces
					minutes = (*p++ - '0');  // get the first digit of minutes
					if (*p >= '0' && *p <= '9')
						minutes = minutes * 10 + (*p++ - '0');  // get the second digit of minutes if present
					if (*p >= '0' && *p <= '9')
						minutes = minutes * 10 + (*p++ - '0');  // get the third digit of minutes if present

					if (*p == ':') p++; // skip the colon

					seconds = (*p++ - '0') * 10;  // get the tens place of seconds
					seconds += (*p++ - '0');  // get the ones place of seconds

					if (scr_matchclock.value == 1 && final_seconds) // check if we are in the final 15 seconds
						color = 1;

					int x_offset = 0;

					if (minutes >= 100)
					{
						int hundreds = minutes / 100;
						Draw_Pic_RGBA_Outline(base_x, base_y, sb_nums[color][hundreds], CL_PLColours_Parse("0xffffff"), 1.0f, border);
						x_offset = 24; // Move the offset for the tens place
					}
					if (minutes >= 10) {
						int tens = (minutes / 10) % 10;
						Draw_Pic_RGBA_Outline(base_x + x_offset, base_y, sb_nums[color][tens], CL_PLColours_Parse("0xffffff"), 1.0f, border);
						x_offset += 24; // Move the offset for the ones place
					}

					int ones_min = minutes % 10;
					Draw_Pic_RGBA_Outline(base_x + x_offset, base_y, sb_nums[color][ones_min], CL_PLColours_Parse("0xffffff"), 1.0f, border);

					qboolean red_colon = (scr_matchclock.value == 2 || final_seconds);
					plcolour_t colon_color = CL_PLColours_Parse(red_colon ? "0xff0000" : "0xffffff");
					// Use base_x, base_y + offset
					Draw_Pic_RGBA_Outline(base_x + x_offset + 24, base_y, sb_colon, colon_color, 1.0f, border);

					int tens_sec = seconds / 10;
					int ones_sec = seconds % 10;

					Draw_Pic_RGBA_Outline(base_x + x_offset + 38, base_y, sb_nums[color][tens_sec], CL_PLColours_Parse("0xffffff"), 1.0f, border); // draw tens place of seconds
					Draw_Pic_RGBA_Outline(base_x + x_offset + 62, base_y, sb_nums[color][ones_sec], CL_PLColours_Parse("0xffffff"), 1.0f, border); // draw ones place of seconds
				}
				else if (scr_matchclock.value == 3)
				{
					if (final_seconds || cl.seconds >= 128) // color last 15 seconds or CRMOD condition
						M_Print(base_x, base_y, num);
					else
						Draw_String(base_x, base_y, num);
				}
			}
		}
	}
}

int divide_round_up(int a, int b) // woods #capturediff
{
	return (a + b - 1) / b;
}

/*====================
SCR_CalculateTeamScoresForDemo -- woods - calculate team scores for demo playback #matchhud
====================*/
void SCR_CalculateTeamScoresForDemo(int* team_colors, int* team_scores, int* num_teams, int* redteamplayers, int* blueteamplayers)
{
	int i, j, k, colors;
	scoreboard_t* s;

	// Initialize arrays
	memset(team_colors, 0, sizeof(int) * MAX_SCOREBOARD);
	memset(team_scores, 0, sizeof(int) * MAX_SCOREBOARD);
	*num_teams = 0;
	*redteamplayers = 0;
	*blueteamplayers = 0;

	Sbar_SortFrags (true);

	// First pass: identify all team colors
	for (i = 0; i < scoreboardlines; i++) {
		k = fragsort[i];
		s = &cl.scores[k];

		if (!s->name[0])
			continue;

		colors = s->pants.basic;

		// Skip white (color 0)
		if (colors == 0)
			continue;

		// Check if we've seen this team color before
		int found = 0;
		for (j = 0; j < *num_teams; j++) {
			if (team_colors[j] == colors) {
				found = 1;
				break;
			}
		}

		if (!found && *num_teams < MAX_SCOREBOARD) {
			team_colors[(*num_teams)++] = colors;
		}

		// Count players for each team color for CTF calculations
		if (colors == 4) // red team
			(*redteamplayers)++;
		else if (colors == 13) // blue team
			(*blueteamplayers)++;
	}

	// Second pass: sum up frags for each team
	for (i = 0; i < scoreboardlines; i++) {
		k = fragsort[i];
		s = &cl.scores[k];
		
		if (!s->name[0])
			continue;

		colors = s->pants.basic;

		// Skip white (color 0)
		if (colors == 0)
			continue;

		// Add this player's frags to their team's total
		for (j = 0; j < *num_teams; j++) {
			if (team_colors[j] == colors) {
				team_scores[j] += s->frags;
				break;
			}
		}
	}

	// Sort teams by score (bubble sort)
	for (i = 0; i < *num_teams - 1; i++) {
		for (j = 0; j < *num_teams - i - 1; j++) {
			if (team_scores[j] < team_scores[j + 1]) {
				// Swap scores
				int temp_score = team_scores[j];
				team_scores[j] = team_scores[j + 1];
				team_scores[j + 1] = temp_score;

				// Swap colors
				int temp_color = team_colors[j];
				team_colors[j] = team_colors[j + 1];
				team_colors[j + 1] = temp_color;
			}
		}
	}
}

/*====================
SCR_DrawTeamScores -- woods - draw the team scores in the upper right corner #matchhud
====================*/
int SCR_DrawTeamScores(int x, int y, int l, qboolean use_demo_calculation, int* team_colors, int* team_scores)
		{
	int i, k, colors, f;
	int top, bottom;
	char num[30];

	if (cl.teamcolor[0] || (use_demo_calculation && team_colors[0]))
				Draw_Fill(11, 1, 32, 18, 0, 0.3);  // rectangle for missing team

			for (i = 0; i < l; i++)
			{
		// Get team color and score based on calculation method
		if (use_demo_calculation) {
			colors = team_colors[i];
			f = team_scores[i];
		}
		else {
				k = fragsort[i];
					colors = cl.teamscores[k].colors;
					f = cl.teamscores[k].frags;
		}

		// Store for diff calculation
					cl.teamscore[i] = f;
					cl.teamcolor[i] = colors;

				// draw background
		if (use_demo_calculation) {
			top = colors << 4;
			bottom = colors << 4;
		}
		else {
					top = (colors & 15) << 4;
					bottom = (colors & 15) << 4;
				}

				top = Sbar_ColorForMap(top);
				bottom = Sbar_ColorForMap(bottom);

				GL_SetCanvas(CANVAS_TOPRIGHT3);

				Draw_Fill((((x + 1) * 8) + 3), y + 1, 32, 6, top, .6);
				Draw_Fill((((x + 1) * 8) + 3), y + 7, 32, 3.5, bottom, .6);

				// draw number
				sprintf(num, "%3i", f);
				{
					drawcharbatch_t chars;
					Draw_BeginCharacterBatch (&chars);
					Draw_BatchCharacter (&chars, ((x + 1) * 8) + 7, y + 1, num[0]);
					Draw_BatchCharacter (&chars, ((x + 2) * 8) + 7, y + 1, num[1]);
					Draw_BatchCharacter (&chars, ((x + 3) * 8) + 7, y + 1, num[2]);
					Draw_EndCharacterBatch (&chars);
				}

				y += 9;  // woods to position vertical
			}

	return y; // Return the updated y position
}

static void SCR_DrawLivePreviewTeamScoreRow(int y, int team_color, int score)
{
	char num[30];
	int mapped = Sbar_ColorForMap(team_color << 4);

	GL_SetCanvas(CANVAS_TOPRIGHT3);
	Draw_Fill(11, y + 1, 32, 6, mapped, .6);
	Draw_Fill(11, y + 7, 32, 3.5, mapped, .6);

	sprintf(num, "%3i", score);
	Sbar_DrawCharacter(15, y - 23, num[0]);
	Sbar_DrawCharacter(23, y - 23, num[1]);
	Sbar_DrawCharacter(31, y - 23, num[2]);
}

static void SCR_DrawLivePreviewMatchScores(void)
{
	const char *time = " 7:42";

	GL_SetCanvas(CANVAS_TOPRIGHT2);
	Draw_String(((314 - (strlen(time) << 3)) + 1), 195 - 8, time);

	GL_SetCanvas(CANVAS_TOPRIGHT3);
	Draw_Fill(11, 1, 32, 18, 0, 0.3);
	SCR_DrawLivePreviewTeamScoreRow(0, 13, 12); // blue
	SCR_DrawLivePreviewTeamScoreRow(9, 4, 9);   // red
}

static void SCR_DrawPositiveDiffString(int x, int y, const char* str) // woods #goldtext
{
        int cx = x;
        const char* p;
        plcolour_t accent = Draw_GetConcharsAccentColor();

        for (p = str; *p; ++p)
        {
                int ch = *p;

                if (ch >= '0' && ch <= '9')
                        M_DrawCharacter(cx, y, ch - 30);
                else if (ch == ' ')
                        M_DrawCharacter(cx, y, ch);
                else
                        M_DrawCharacterRGBA(cx, y, ch, accent, 1.0f);

                cx += 8;
        }
}

static qboolean SCR_GetMatchHudInfoKey(const char *key, char *value, size_t value_size)
{
	const char *info_val;
	const char *userinfo = CL_GetSafeRealViewEntityUserinfo();
	char key_buf[32];

	if (!value_size)
		return false;

	value[0] = '\0';

	if (userinfo[0])
	{
		info_val = Info_GetKey(userinfo, key, key_buf, sizeof(key_buf));
		if (info_val && info_val[0])
		{
			q_strlcpy(value, info_val, value_size);
			return true;
		}
	}

	info_val = Info_GetKey(cl.serverinfo, key, key_buf, sizeof(key_buf));
	if (info_val && info_val[0])
	{
		q_strlcpy(value, info_val, value_size);
		return true;
	}

	return false;
}

static qboolean SCR_ShouldDrawRoundHud(void)
{
	char mode_buf[16];
	const char *mode;

	if (cl.modetype == 4 || cl.modetype == 6)
		return true;

	mode = Info_GetKey(cl.serverinfo, "mode", mode_buf, sizeof(mode_buf));
	if (!mode || !mode[0])
		return false;

	return !q_strcasecmp(mode, "ca") ||
		!q_strcasecmp(mode, "clanarena") ||
		!q_strcasecmp(mode, "wipeout");
}

static qboolean SCR_GetRoundHudString(char *num, size_t num_size)
{
	char round_buf[16];
	char total_buf[16];
	int round;
	int roundtotal;

	if (!num_size)
		return false;

	num[0] = '\0';

	if (!SCR_ShouldDrawRoundHud())
		return false;

	if (!SCR_GetMatchHudInfoKey("round", round_buf, sizeof(round_buf)))
		return false;

	if (!SCR_GetMatchHudInfoKey("roundtotal", total_buf, sizeof(total_buf)))
		return false;

	round = atoi(round_buf);
	roundtotal = atoi(total_buf);

	if (round < 0 || roundtotal <= 0)
		return false;

	// Arena rounds are published independently of the match timer.
	q_snprintf(num, num_size, "%d / %d", round, roundtotal);
	return true;
}

static void SCR_DrawFFADifferential(void) // woods
{
	int player_index;
	scoreboard_t* player;
	int highest_score = 0;
	int second_highest = 0;
	int player_score = 0;
	qboolean found_highest = false;
	qboolean found_second = false;
	qboolean found_player = false;
	int leaders_at_highest = 0;
	char diff_str[16];

	if (cl.viewentity <= 0 || cl.viewentity > cl.maxclients)
		return;

	if (cl.intermission || qeintermission || crxintermission || scr_viewsize.value >= 120)
		return;

	player_index = cl.viewentity - 1;
	player = &cl.scores[player_index];

	if (!player->name[0] || player->spectator || player->frags == -99)
		return;

	Sbar_SortFrags (false);

	if (!scoreboardlines)
		return;

	for (int i = 0; i < scoreboardlines; ++i)
	{
		int idx = fragsort[i];
		scoreboard_t* entry = &cl.scores[idx];

		if (!entry->name[0])
			continue;

		if (entry->spectator || entry->frags == -99)
			continue;

		if (!found_highest) {
			highest_score = entry->frags;
			found_highest = true;
			leaders_at_highest = 1;
		}
		else {
			if (entry->frags == highest_score) {
				leaders_at_highest++;
			}
			else if (!found_second) {
				// first score strictly below the leader = runner-up
				second_highest = entry->frags;
				found_second = true;
			}
		}

		if (idx == player_index) {
			player_score = entry->frags;
			found_player = true;
			// don't break; we still need to count ties and find runner-up
		}
	}

	if (!found_highest)
		return;

	if (!found_player)
		player_score = player->frags;

	// If player is tied for the lead, show nothing
	if (player_score == highest_score && leaders_at_highest >= 2)
		return;

	// Sole leader: show +diff vs runner-up (if any)
	if (player_score == highest_score) {
		if (!found_second) // no runner-up exists (e.g., only one valid player)
			return;

		GL_SetCanvas(CANVAS_TOPRIGHT4);
		q_snprintf(diff_str, sizeof(diff_str), "+%d", player_score - second_highest);
		{
			int digit_adjust_px = (scr_matchclock_minute_digits - 1) * 11 - scr_matchclock_narrow_digits * 2;
			SCR_DrawPositiveDiffString(120 - (strlen(diff_str) << 3) - digit_adjust_px, 11, diff_str);
		}
		return;
}

	// Player is behind the leader: show negative diff vs the leader
	GL_SetCanvas(CANVAS_TOPRIGHT4);
	q_snprintf(diff_str, sizeof(diff_str), "%d", player_score - highest_score);
	{
		int digit_adjust_px = (scr_matchclock_minute_digits - 1) * 11 - scr_matchclock_narrow_digits * 2;
		M_Print(120 - (strlen(diff_str) << 3) - digit_adjust_px, 11, diff_str);
	}
}

/*====================
1v1 match hud #duelhud

With exactly two players and us observing (or a demo), each score row also names its player, drawn as the
scoreboard draws it and right-justified against the score box; the
differential moves to the left of your own name. CANVAS_TOPRIGHT4 coords.
====================*/
#define SCR_DUEL_NAME_RIGHT	120		// names end here, just left of the score boxes
#define SCR_DUEL_ROW_Y(i)	(32 + (i) * 18)	// a 1x text line centred on each 2x score row

static qboolean SCR_InfoKeyIsOn(const char *userinfo, const char *key)
{
	char buf[32];
	const char *value = Info_GetKey(userinfo, key, buf, sizeof(buf));

	return value[0] && q_strcasecmp(value, "off");
}

// names only help an observer or demo viewer; a player knows which row is theirs.
// reads our observer keys every frame: cl.notobserver only updates on server prints
static qboolean SCR_ShowDuelNames(void)
{
	const char *userinfo;

	if (cls.demoplayback)
		return true;

	userinfo = CL_GetSafeRealViewEntityUserinfo();
	return SCR_InfoKeyIsOn(userinfo, "observer") ||
		SCR_InfoKeyIsOn(userinfo, "*observer") ||
		SCR_InfoKeyIsOn(userinfo, "observing");
}

static qboolean SCR_IsDuelPlayer(const scoreboard_t *s)
{
	return s->name[0] && !s->spectator && s->frags != -99;
}

// exactly two players in the game (spectators/observers ignored)
static qboolean SCR_GetDuelPlayers(int *players)
{
	int i, n = 0;

	for (i = 0; i < cl.maxclients; i++)
	{
		if (!SCR_IsDuelPlayer(&cl.scores[i]))
			continue;
		if (n == 2)
			return false;
		players[n++] = i;
	}

	return n == 2;
}

// the server pads names to 15 chars and appends 'ready'/'afk' status after them;
// keep just the name part, without its padding
static const char *SCR_DuelDisplayName(const scoreboard_t *s, char *buf, size_t size)
{
	char filtered[64];
	const char *name = s->name;
	int len;

	if (cl_contentfilter.value == 2 && WordFilter_Check(s->name, filtered, sizeof(filtered))) // woods #contentfilter
	{
		filtered[sizeof(filtered) - 1] = '\0';
		name = filtered;
	}

	q_snprintf(buf, size, "%.15s", name);
	len = (int)strlen(buf);
	while (len > 0 && buf[len - 1] == ' ')
		buf[--len] = '\0';

	return buf;
}

// draws the name for score row 'row'; returns the x where the name starts
static int SCR_DrawDuelName(int row, const scoreboard_t *s)
{
	char filtered[64];
	const char *name = SCR_DuelDisplayName(s, filtered, sizeof(filtered));
	int x = SCR_DUEL_NAME_RIGHT - ((int)strlen(name) << 3);

	GL_SetCanvas(CANVAS_TOPRIGHT4);
	Draw_String(x, SCR_DUEL_ROW_Y(row), name);
	return x;
}

// team 1v1: two teams with one player each; fills the player per score row
static qboolean SCR_GetTeamDuelRows(int l, int *row_player)
{
	int players[2], i, j;

	if (l != 2 || !SCR_GetDuelPlayers(players))
		return false;

	for (i = 0; i < 2; i++)
	{
		int team = cl.teamcolor[i] & 15; // live keeps both nibbles, demo calc just pants
		row_player[i] = -1;
		for (j = 0; j < 2; j++)
		{
			if (cl.scores[players[j]].pants.basic == team)
				row_player[i] = players[j];
		}
		if (row_player[i] < 0)
			return false;
	}

	return row_player[0] != row_player[1];
}

// ffa 1v1: frag boxes in the player's own colours, names, and your differential
static void SCR_DrawFFADuel(const int *players)
{
	int rows[2], i, my_row = -1, name_x = SCR_DUEL_NAME_RIGHT;
	char num[16];

	// leader on top, like the team rows
	if (cl.scores[players[1]].frags > cl.scores[players[0]].frags)
	{
		rows[0] = players[1];
		rows[1] = players[0];
	}
	else
	{
		rows[0] = players[0];
		rows[1] = players[1];
	}

	for (i = 0; i < 2; i++)
	{
		scoreboard_t *s = &cl.scores[rows[i]];
		int y = i * 9;
		int x;

		GL_SetCanvas(CANVAS_TOPRIGHT3);
		Draw_FillPlayer(11, y + 1, 32, 6, s->shirt, .6);
		Draw_FillPlayer(11, y + 7, 32, 3, s->pants, .6);

		sprintf(num, "%3i", s->frags);
		Sbar_DrawCharacter(15, y - 23, num[0]);
		Sbar_DrawCharacter(23, y - 23, num[1]);
		Sbar_DrawCharacter(31, y - 23, num[2]);

		x = SCR_DrawDuelName(i, s);
		if (rows[i] == cl.viewentity - 1)
		{
			my_row = i;
			name_x = x;
		}
	}

	if (my_row < 0 || cl.intermission || qeintermission || crxintermission || scr_viewsize.value >= 120)
		return;

	{
		int diff = cl.scores[rows[my_row]].frags - cl.scores[rows[!my_row]].frags;
		int right = name_x - 8;

		if (!diff)
			return; // don't show ties

		GL_SetCanvas(CANVAS_TOPRIGHT4);
		if (diff > 0)
		{
			q_snprintf(num, sizeof(num), "+%d", diff);
			SCR_DrawPositiveDiffString(right - ((int)strlen(num) << 3), SCR_DUEL_ROW_Y(my_row), num);
		}
		else
		{
			q_snprintf(num, sizeof(num), "%d", diff);
			M_Print(right - ((int)strlen(num) << 3), SCR_DUEL_ROW_Y(my_row), num);
		}
	}
}

/*====================
SCR_DrawTeamDifferential -- woods - draw the team differential display #capturediff #matchhud
row_right/row_y: where the top/bottom row's differential ends, NULL for the default spot
====================*/
void SCR_DrawTeamDifferential(int y, qboolean use_demo_calculation, int redteamplayers, int blueteamplayers, int l, const int *row_right, const int *row_y)
			{
	static const int default_right[2] = { 120, 120 };
	static const int default_y[2] = { 32, 32 + 20 };
	int i, k, l2, ts1, ts2, tc1, tc2, diff;
	int totalteamplayers = 0, capturepoints = 0, capdiff = 0;
	char tcolor[12];
	char num[30];
	char buf[10];
	const char* val;
	qboolean is_ctf = false;
	scoreboard_t* s;

	if (cl.teamcolor[2]) // only for two colors
		return;

	if (!row_right)
		row_right = default_right;
	if (!row_y)
		row_y = default_y;

					ts1 = cl.teamscore[0]; // high score
					ts2 = cl.teamscore[1]; // low score
					diff = abs(ts1 - ts2); // +/= differential

					tc1 = cl.teamcolor[0]; // top score [color]
					tc2 = cl.teamcolor[1]; // bottom score [color]

	// Check if this is CTF mode
	is_ctf = (cl.modetype == 1);

	// Also check serverinfo for CTF by looking for the "red flag" key
	val = Info_GetKey(cl.serverinfo, "red flag", buf, sizeof(buf));
	if (val && *val) {  // If key exists and has any value
		is_ctf = true;
	}

	// lets get YOUR team color from scoreboard
	if (!use_demo_calculation) {
		if (cl.viewentity > 0 && cl.viewentity <= cl.maxclients) {
			s = &cl.scores[cl.viewentity - 1];
			if (s->name[0]) {
				sprintf(tcolor, "%u", s->pants.basic);
			}
		}

		Sbar_SortFrags (true);
		l2 = scoreboardlines;
		redteamplayers = 0;
		blueteamplayers = 0;

		for (i = 0; i < l2; i++)
		{
			k = fragsort[i];
			s = &cl.scores[k];
			if (!s->name[0])
				continue;

			// woods, lets see how many players are on each team #capturediff
			if (s->pants.basic == 4) // count number of red players
				redteamplayers += 1;

			if (s->pants.basic == 13) // count number of blue players
				blueteamplayers += 1;
		}
	}
	else {
		// For demo playback, get the player's team color
		s = &cl.scores[cl.viewentity - 1];
		if (s->name[0]) {
			sprintf(tcolor, "%u", s->pants.basic);
		}
		// Note: redteamplayers and blueteamplayers were already counted above
	}

						if (redteamplayers == blueteamplayers) // equal teams? 3 vs 3 not 2 vs 1
							totalteamplayers = blueteamplayers;
						else
							totalteamplayers = 0;

					// woods, lets do some ctf math! #capturediff
					capturepoints = (totalteamplayers * 10) + 5; // capture 10 and +5 for cap
					if (diff != 0 && capturepoints != 0)
						capdiff = divide_round_up(diff, capturepoints); // how many ctf captures up or down

					GL_SetCanvas(CANVAS_TOPRIGHT4); // lets do some printing

					if ((ts1 == ts2) || (l < 2)) // don't show ties, l = # of teams
		return;

					else if ((atoi(tcolor) == tc1) || atoi(tcolor) == (tc1/17))// top score [color] is the same as your color
					{
		if (totalteamplayers && ((cl.modetype == 1) || is_ctf)) // equal teams and CTF
							snprintf(num, sizeof(num), "+%-i (%i)", diff, capdiff);
						else
							snprintf(num, sizeof(num), "+%-i", diff);

					SCR_DrawPositiveDiffString(row_right[0] - (strlen(num) << 3), row_y[0], num);
					}

					else if ((atoi(tcolor) == tc2) || atoi(tcolor) == (tc2 / 17)) // bottom score [color] is the same as your color
					{
		if (totalteamplayers && ((cl.modetype == 1) || is_ctf)) // equal teams and CTF
							snprintf(num, sizeof(num), "-%-i (%i)", diff, capdiff);
						else
							snprintf(num, sizeof(num), "-%-i", diff);
						M_Print(row_right[1] - (strlen(num) << 3), row_y[1], num);
					}				
				}

/*====================
SCR_DrawMatchScores   -- woods  (Adapted from Sbar_DrawFrags from r00k) -- draw match scores upper right corner #matchhud
====================*/
void SCR_DrawMatchScores(void)
{
	int team_colors[MAX_SCOREBOARD]; // For demo calculation
	int team_scores[MAX_SCOREBOARD]; // For demo calculation
	int num_teams = 0;               // For demo calculation
	int redteamplayers = 0, blueteamplayers = 0;
	int x, y, l;
	qboolean use_demo_calculation = false;
	int teamscores;
	char buf[10];
	char buf2[10];
	const char* uiplaymode;
	const char* siplaymode;

	if (SCR_LivePreviewUseSyntheticMatchScores())
	{
		SCR_DrawLivePreviewMatchScores();
		return;
	}

	if (scr_viewsize.value >= 130)
		return;

	// Check if we need to calculate team scores manually (for demos)
	if (cls.demoplayback && cl.teamscores && (!cl.teamscores[0].colors || !cl.teamscores[1].colors)) {
		use_demo_calculation = true;
			}

	uiplaymode = Info_GetKey(CL_GetSafeRealViewEntityUserinfo(), "mode", buf, sizeof(buf)); // serverinfo
	siplaymode = Info_GetKey(cl.serverinfo, "playmode", buf2, sizeof(buf2)); // userinfo (qecrx)

	if (scr_match_hud.value && cl.gametype == GAME_DEATHMATCH)   // woods for console var off and on
	{
		if (!q_strcasecmp(uiplaymode, "ffa") || !q_strcasecmp(siplaymode, "ffa"))
		{
			int players[2];

			if (cl.modetype != 8 && SCR_ShowDuelNames() && SCR_GetDuelPlayers(players)) // #duelhud, not headhunters (head count sits there)
				SCR_DrawFFADuel(players);
			else
				SCR_DrawFFADifferential();
		}
	}

	// woods #headhunters -- draw head count below clock
	if (cl.modetype == 8 && scr_match_hud.value && cl.gametype == GAME_DEATHMATCH)
	{
		const char *userinfo = CL_GetSafeRealViewEntityUserinfo();
		char heads_buf[16], hval_buf[16];
		const char *heads_str, *hval_str;
		char num[12], hval[12];
		int heads, headvalue, nlen, hlen;

		heads_str = Info_GetKey(userinfo, "heads", heads_buf, sizeof(heads_buf));
		heads = atoi(heads_str);

		hval_str = Info_GetKey(userinfo, "headvalue", hval_buf, sizeof(hval_buf));
		headvalue = atoi(hval_str);

		sprintf(num, "%d", heads);
		nlen = strlen(num);

		sprintf(hval, "+%d", headvalue);
		hlen = strlen(hval);

		// layout: [face] count +headvalue
		// face+count on TOPRIGHT3 (2x), +headvalue on TOPRIGHT4 (1x = half size)
		// reserve space for +hval at half-equivalent width (each 1x char = 4 T3 units)
		{
			int num_w = nlen * 8;
			int hval_equiv = (heads > 0) ? hlen * 4 : 0; /* T3-equivalent width */
			int face_w = 12; /* 24 * 0.5 scale */
			int gap = 3;
			int gap2 = 1;
			int total_w = face_w + gap + num_w + ((heads > 0) ? gap2 + hval_equiv : 0);
			int base_x = 44 - total_w;
			int nx = base_x + face_w + gap;
			int count_end = nx + num_w;

			GL_SetCanvas(CANVAS_TOPRIGHT3);
			if (!Sbar_EnsurePics ()) // sb_faces load lazily
				return;
			Draw_ScaledPicAlpha(base_x, 1, sb_faces[0][1], 0.5f, 1.0f);
			Draw_String(nx, 3, num);

			// draw +headvalue at half size, only when heads > 0
			if (heads > 0)
			{
				plcolour_t accent = Draw_GetConcharsAccentColor();
				int hx = 104 + 2 * (count_end + gap2);
				int hy = 34; /* vertically centered with count text */
				int i;

				GL_SetCanvas(CANVAS_TOPRIGHT4);
				for (i = 0; hval[i]; i++)
				{
					if (hval[i] >= '0' && hval[i] <= '9')
						Draw_Character(hx + i * 8, hy, hval[i] - 30);
					else
						Draw_CharacterRGBA(hx + i * 8, hy, hval[i], accent, 1.0f);
				}
			}
		}
	}

	// Only proceed if it's a team game
	teamscores = cl.teamgame;
	if (!teamscores)
		return;

	// For regular games, sort team frags
	if (!use_demo_calculation) {
		Sbar_SortTeamFrags();
		}
	// For demos, calculate team scores manually
	else {
		SCR_CalculateTeamScoresForDemo(team_colors, team_scores, &num_teams, &redteamplayers, &blueteamplayers);
	}

	// draw the text
	l = use_demo_calculation ?
		(num_teams <= 4 ? num_teams : 4) :
		(scoreboardlines <= 4 ? scoreboardlines : 4);

	x = 0;
	y = 0; // woods to position vertical

	if (cl.gametype == GAME_DEATHMATCH)
	{
		GL_SetCanvas(CANVAS_TOPRIGHT3);


		if (!q_strcasecmp(uiplaymode, "ffa"))
		return;

		if (cl.modetype == 3) // no teamscores for crx ra
			return;

		if (scr_match_hud.value)   // woods for console var off and on
		{
			int row_player[2];

			y = SCR_DrawTeamScores(x, y, l, use_demo_calculation, team_colors, team_scores);

			if (SCR_ShowDuelNames() && SCR_GetTeamDuelRows(l, row_player)) // #duelhud
			{
				int row_right[2], row_y[2], i;

				for (i = 0; i < 2; i++)
				{
					row_right[i] = SCR_DrawDuelName(i, &cl.scores[row_player[i]]) - 8;
					row_y[i] = SCR_DUEL_ROW_Y(i);
				}
				SCR_DrawTeamDifferential(y, use_demo_calculation, redteamplayers, blueteamplayers, l, row_right, row_y);
			}
			else
				SCR_DrawTeamDifferential(y, use_demo_calculation, redteamplayers, blueteamplayers, l, NULL, NULL);
		}
	}
}

// woods #eyemouse

static int obs_frags_x;
static int obs_frags_y;
static int obs_frags_height;
static int obs_frags_first;
static int obs_frags_count;
static qboolean obs_frags_active;  // Track if the frags list is currently being displayed	
#define OBS_FRAGS_MAX_ROWS 16
void Sbar_DrawSubPicAlpha (int x, int y, qpic_t* pic, int ofsx, int ofsy, int w, int h, float alpha);

void getShortName(const char* fullName, char* shortName)
{
	// Copy up to the first 15 characters into shortName
	// Make sure to leave space for the null terminator
	size_t len = strlen(fullName);
	size_t copyLen = (len < 15) ? len : 15;

	memcpy(shortName, fullName, copyLen);
	shortName[copyLen] = '\0';  // Ensure null termination

	// Trim trailing spaces
	len = copyLen;
	while (len > 0 && isspace((unsigned char)shortName[len - 1])) {
		shortName[--len] = '\0';
	}
}

/*
=======================
SCR_ShowObsFrags -- added by woods #observerhud #eyemouse
=======================
*/

#define OBS_POWERUP_DURATION 30.5f

static void SCR_DrawLivePreviewScoreRow(int x, int y, const char *name, int frags, plcolour_t shirt, plcolour_t pants)
{
	char num[12];

	Draw_FillPlayer(x, y + 1, 40, 4, shirt, 1);
	Draw_FillPlayer(x, y + 5, 40, 3, pants, 1);

	q_snprintf(num, sizeof(num), "%3i", frags);
	Draw_Character(x + 8, y, num[0]);
	Draw_Character(x + 16, y, num[1]);
	Draw_Character(x + 24, y, num[2]);

	M_PrintWhite(x + 50, y, name);
}

static void SCR_DrawLivePreviewScores(void)
{
	const float sample_scale = 0.875f;
	static const struct {
		const char *name;
		int frags;
		int color;
	} sample_scores[] = {
		{ NULL, 32, 1 },
		{ "carmack", 28, 2 },
		{ "zoid", 24, 3 },
		{ "romero", 21, 4 },
		{ "ranger", 18, 5 },
		{ "american", 15, 6 },
		{ "rook", 12, 7 },
		{ "sarge", 10, 8 },
		{ "slash", 8, 9 },
		{ "grunt", 6, 10 },
		{ "hunter", 4, 11 },
		{ "scout", 2, 12 },
		{ "reaper", 1, 13 },
	};
	int x, y;
	size_t i;
	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);
	char local_name[16];

	if (!scr_showscores.value)
		return;

	if (clampedSbar == 3)
	{
		GL_SetCanvas(CANVAS_BOTTOMLEFTQESCORES);
		x = 24;
		y = 170;
	}
	else
	{
		GL_SetCanvas(CANVAS_SCORES);
		x = 10;
		y = 160;
	}

	getShortName(cl_name.string[0] ? cl_name.string : "player", local_name);
	if (!local_name[0])
		q_strlcpy(local_name, "player", sizeof(local_name));

	glPushMatrix();
	glTranslatef(x, y, 0.0f);
	glScalef(sample_scale, sample_scale, 1.0f);

	for (i = 0; i < Q_COUNTOF(sample_scores); i++)
	{
		const char *name = sample_scores[i].name ? sample_scores[i].name : local_name;
		plcolour_t color = CL_PLColours_FromLegacy(sample_scores[i].color);
		SCR_DrawLivePreviewScoreRow(0, (int)i * 8, name, sample_scores[i].frags, color, color);
	}

	glPopMatrix();
}

void SCR_ShowObsFrags(void)
{
	int	i, k, x, y, f;
	char	num[12];
	scoreboard_t* s;
	char	shortname[16]; // woods for dynamic scoreboard during match, don't show ready
	char buf[15];
	char buf2[15];
	const char* obs;
	const char* star_obs;
	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);
	static qpic_t* weapon_icons = NULL;
	static qpic_t* sb_quad = NULL;
	static qpic_t* sb_pent = NULL;
	static qpic_t* sb_ring = NULL;
	static qpic_t* sb_key1 = NULL;
	static qpic_t* sb_key2 = NULL;
	static qpic_t* sb_sigil[4] = { NULL, NULL, NULL, NULL };
	qboolean drew_scores = false;

	obs_frags_active = false;
	obs_frags_first = 0;
	obs_frags_count = 0;

	if (M_LivePreview_UseScores() && (cl.gametype != GAME_DEATHMATCH || cls.state != ca_connected))
	{
		SCR_DrawLivePreviewScores();
		return;
	}

	if (cl.intermission || qeintermission || crxintermission)
		return;

	if (scr_viewsize.value >= 120)
	{
		if (M_LivePreview_UseScores())
			SCR_DrawLivePreviewScores();
		return;
	}

	if ((!cl.notobserver || cls.demoplayback) && ((int)scr_obsitems.value & OBSITEMS_HUD) &&
		!scr_obsitems_pics_loaded)
	{
		// Cache missing optional icons too; SCR_LoadPics invalidates on game/HUD changes.
		weapon_icons = Draw_TryCachePic("gfx/ibar2.lmp", TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);

		sb_quad = Draw_PicFromWad("sb_quad");
		sb_pent = Draw_PicFromWad("sb_invuln");
		sb_ring = Draw_PicFromWad("sb_invis");
		sb_key1 = Draw_PicFromWad("sb_key1");
		sb_key2 = Draw_PicFromWad("sb_key2");

		sb_sigil[0] = Draw_PicFromWad("sb_sigil1");
		sb_sigil[1] = Draw_PicFromWad("sb_sigil2");
		sb_sigil[2] = Draw_PicFromWad("sb_sigil3");
		sb_sigil[3] = Draw_PicFromWad("sb_sigil4");
		scr_obsitems_pics_loaded = true;
	}

	if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected))
	{
		const char *userinfo = CL_GetSafeRealViewEntityUserinfo();

		obs = Info_GetKey(userinfo, "observer", buf, sizeof(buf));
		star_obs = Info_GetKey(userinfo, "*observer", buf2, sizeof(buf2));

		if ((!strcmp(cl.observer, "y") && (cl.modtype >= 2)) ||
			scr_showscores.value ||
			!strcmp(obs, "eyecam") || !strcmp(obs, "chase") || !strcmp(obs, "fly") || !strcmp(obs, "walk") ||
			!strcmp(star_obs, "eyecam") || !strcmp(star_obs, "chase") || !strcmp(star_obs, "fly") || !strcmp(star_obs, "walk"))
		{
			if (scr_scoreboard_teamsort.value && Sbar_ShouldSortByTeam()) // woods #teamscoreboard
			{
				Sbar_SortFrags_TeamOrder(true);
			}
			else
			{
				Sbar_SortFrags_Obs();
			}

			if (clampedSbar == 3)
			{
				GL_SetCanvas(CANVAS_BOTTOMLEFTQESCORES);
				x = 24;
				y = 170;
			}
			else
			{ 
				GL_SetCanvas(CANVAS_SCORES);
				x = 10;
				y = 160;
			}

			// Store coordinates for click detection
			obs_frags_count = q_min(scoreboardlines, OBS_FRAGS_MAX_ROWS);
			obs_frags_first = scoreboardlines - obs_frags_count;
			obs_frags_x = x;
			obs_frags_y = y;
			obs_frags_height = obs_frags_count * 8;
			drew_scores = (obs_frags_count > 0);

			char qflbracket[2] = { 144, '\0' }; // woods  -- quake font left bracket
			char qfrbracket[2] = { 145, '\0' }; // woods  -- quake font right bracket

			for (i = 0; i < obs_frags_count; i++, y += -8) //johnfitz -- change y init, test, inc woods (reverse drawing order from bottom to top)
			{
				k = fragsort[obs_frags_first + i];
				s = &cl.scores[k];
				if (!s->name[0])
					continue;

				// colors
				Draw_FillPlayer(x, y + 1, 40, 4, s->shirt, 1);
				Draw_FillPlayer(x, y + 5, 40, 3, s->pants, 1);

				if (k == cl.viewentity - 1)
				{
					Draw_StringRGBA(x - 2, y, qflbracket, CL_PLColours_Parse("0xffffff"), 1);
					Draw_StringRGBA(x + 33, y, qfrbracket, CL_PLColours_Parse("0xffffff"), 1);
				}

				// number
				f = s->frags;
				q_snprintf(num, sizeof(num), "%3i", f);
				Draw_Character(x + 8, y, num[0]);
				Draw_Character(x + 16, y, num[1]);
				Draw_Character(x + 24, y, num[2]);

				// name
				char filtered_name[32];
				qboolean was_filtered = false;

				if (cl_contentfilter.value == 2) // woods #contentfilter
				{
					was_filtered = WordFilter_Check(s->name, filtered_name, sizeof(filtered_name));
					filtered_name[sizeof(filtered_name) - 1] = '\0';
				}

				// Get the short name and respect content filter setting
				if (cl_contentfilter.value == 2 && was_filtered) // woods #contentfilter
					getShortName(filtered_name, shortname);
				else
				getShortName(s->name, shortname);

				M_PrintWhite(x + 50, y, shortname);

				if ((!cl.notobserver || cls.demoplayback) && ((int)scr_obsitems.value & OBSITEMS_HUD))
				{
					// Calculate name width for icon placement
					int nameWidth = strlen(shortname) * 8;
					int iconX = x + 50 + nameWidth + 4; // 4 pixels padding after name
					int iconSpacing = 10;

					// Check if player info is recent enough (within 5 seconds)
					if (s->tinfo.time > cl.time)
					{
						// Check for weapons in items
						qboolean hasRL = (s->tinfo.items & IT_ROCKET_LAUNCHER) != 0;
						qboolean hasLG = (s->tinfo.items & IT_LIGHTNING) != 0;

						if (weapon_icons)
						{
							if (hasRL)
							{
								// Draw rocket icon (3rd ammo type in ibar2.lmp)
								Sbar_DrawSubPicAlpha(iconX - 34, y - 24, weapon_icons, 3 + (2 * 48), 0, 42, 11, 1);
								iconX += iconSpacing; // Move to next icon position
							}

							if (hasLG)
							{
								// Draw cell icon (4th ammo type in ibar2.lmp)
								Sbar_DrawSubPicAlpha(iconX - 34, y - 24, weapon_icons, 3 + (3 * 48), 0, 42, 11, 1);
								iconX += iconSpacing; // Move to next icon position
							}
							iconX -= 2;
						}

						qboolean hasQuad = (s->tinfo.items & IT_QUAD) != 0;
						qboolean hasPent = (s->tinfo.items & IT_INVULNERABILITY) != 0;
						qboolean hasRing = (s->tinfo.items & IT_INVISIBILITY) != 0;
						qboolean hasSilverKey = (s->tinfo.items & IT_KEY1) != 0;
						qboolean hasGoldKey = (s->tinfo.items & IT_KEY2) != 0;
						qboolean hasMega = (s->tinfo.items & IT_SUPERHEALTH) != 0;

						qboolean hasSigil1 = (s->tinfo.items & (1 << 23)) != 0;
						qboolean hasSigil2 = (s->tinfo.items & (1 << 24)) != 0;
						qboolean hasSigil3 = (s->tinfo.items & (1 << 25)) != 0;
						qboolean hasSigil4 = (s->tinfo.items & (1 << 26)) != 0;

						float scale = 0.65; // Draw powerup/rune icons with scaling

						float quadAlpha = 1.0f;
						float pentAlpha = 1.0f;
						float ringAlpha = 1.0f;

						if (hasQuad && s->tinfo.quad_time > 0)
						{
							float elapsed = cl.time - s->tinfo.quad_time;
							if (elapsed <= OBS_POWERUP_DURATION)
							{
								quadAlpha = 0.3f + (1.0f - (elapsed / OBS_POWERUP_DURATION)) * 0.7f;
								if (quadAlpha > 1.0f) quadAlpha = 1.0f;
							}
							else
							{
								quadAlpha = 0.3f;
							}
						}

						if (hasPent && s->tinfo.pent_time > 0)
						{
							float elapsed = cl.time - s->tinfo.pent_time;
							if (elapsed <= OBS_POWERUP_DURATION)
							{
								pentAlpha = 0.3f + (1.0f - (elapsed / OBS_POWERUP_DURATION)) * 0.7f;
								if (pentAlpha > 1.0f) pentAlpha = 1.0f;
							}
							else
							{
								pentAlpha = 0.3f;
							}
						}

						if (hasRing && s->tinfo.ring_time > 0)
						{
							float elapsed = cl.time - s->tinfo.ring_time;
							if (elapsed <= OBS_POWERUP_DURATION)
							{
								ringAlpha = 0.3f + (1.0f - (elapsed / OBS_POWERUP_DURATION)) * 0.7f;
								if (ringAlpha > 1.0f) ringAlpha = 1.0f;
							}
							else
							{
								ringAlpha = 0.3f;
							}
						}

						if (hasQuad && sb_quad)
						{
							Draw_ScaledPicAlpha(iconX, y, sb_quad, scale, quadAlpha);
							iconX += iconSpacing;
						}

						if (hasPent && sb_pent)
						{
							Draw_ScaledPicAlpha(iconX, y, sb_pent, scale, pentAlpha);
							iconX += iconSpacing;
						}

						if (hasRing && sb_ring)
						{
							Draw_ScaledPicAlpha(iconX, y, sb_ring, scale, ringAlpha);
							iconX += iconSpacing;
						}

						if (hasMega)
						{
							float megaAlpha = 0.3f + (s->tinfo.health - 101) / 99.0f * 0.7f;
							if (megaAlpha > 1.0f) megaAlpha = 1.0f;

							Draw_CharacterRGBA(iconX + 1, y + 1, '+' + 128, CL_PLColours_Parse("0xffffff"), megaAlpha);
							iconX += iconSpacing;
						}

						if (hasSilverKey && sb_key1)
						{
							Draw_ScaledPicAlpha(iconX, y, sb_key1, scale, 1);
							iconX += iconSpacing;
						}

						if (hasGoldKey && sb_key2)
						{
							Draw_ScaledPicAlpha(iconX, y, sb_key2, scale, 1);
							iconX += iconSpacing;
						}

						if (hasSigil1 || hasSigil2 || hasSigil3 || hasSigil4)
							iconX += 1;

						// Draw runes
						if (hasSigil1 && sb_sigil[0])
						{
							Draw_ScaledPicAlpha(iconX, y, sb_sigil[0], scale, 1);
							iconX += iconSpacing;
						}

						if (hasSigil2 && sb_sigil[1])
						{
							Draw_ScaledPicAlpha(iconX, y, sb_sigil[1], scale, 1);
							iconX += iconSpacing;
						}

						if (hasSigil3 && sb_sigil[2])
						{
							Draw_ScaledPicAlpha(iconX, y, sb_sigil[2], scale, 1);
							iconX += iconSpacing;
						}

						if (hasSigil4 && sb_sigil[3])
						{
							Draw_ScaledPicAlpha(iconX, y, sb_sigil[3], scale, 1);
						}
					}
				}
			}
			obs_frags_active = drew_scores;
		}
	}

	if (M_LivePreview_UseScores() && !drew_scores)
		SCR_DrawLivePreviewScores();
}

void Draw_GetScoreboardTransform (vrect_t* bounds, vrect_t* viewport) // woods #eyemouse
{
	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	if (clampedSbar == 3)
	{
		bounds->x = 0;
		bounds->y = 0;
		bounds->width = 320;
		bounds->height = 300;

		viewport->x = glx;
		viewport->y = gly;
		viewport->width = glwidth;
		viewport->height = glheight;
	}
	else
	{
		bounds->x = 0;
		bounds->y = 0;
		bounds->width = 320;
		bounds->height = 200;

		viewport->x = glx;
		viewport->y = gly;
		viewport->width = glwidth;
		viewport->height = glheight;
		}
}

void IN_ObsFragsClick(int x, int y) // woods #eyemouse
{
	// Early return if observer frags aren't active
	if (!obs_frags_active)
		return;

	vrect_t bounds, viewport;
	Draw_GetScoreboardTransform(&bounds, &viewport);
	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	float scale;
	int row = -1;
	int itemheight = 8; // each entry is 8 units tall

	// Calculate row based on sbar mode
	if (clampedSbar == 3)
	{
		scale = CLAMP(1.0, scr_sbarscale.value / 1.2, (float)glwidth / 320.0);
		x = (int)(x / scale);
		y = (int)((viewport.height - y) / scale);
		y = 300 - y;
		row = (182 - y) / itemheight;
	}
	else
	{
		scale = (float)glwidth / vid.conwidth;
		x = (int)(x / scale);
		y = (int)((viewport.height - y) / scale);
		y += 19;
		row = (y - 151) / itemheight;
	}

	// Validate row bounds
	if (row < 0 || row >= obs_frags_count)
	{
		Con_DPrintf("ObsFragsClick: Row %d is out of bounds (valid range: 0 to %d)\n",
			row, obs_frags_count - 1);
		return;
	}

	// Get the player corresponding to the computed row
	int playernum = fragsort[obs_frags_first + row];
	scoreboard_t* s = &cl.scores[playernum];

	// Skip empty entries
	if (!s->name[0])
	{
		Con_DPrintf("ObsFragsClick: Empty player entry at row %d\n", row);
		return;
	}
	// Create a shortened name (max 15 characters) and trim trailing spaces
	char shortname[16];
	char trimmed_name[16];
	q_snprintf(shortname, sizeof(shortname), "%.15s", s->name);

	// Trim trailing spaces
	q_strlcpy(trimmed_name, shortname, sizeof(trimmed_name));
	int len = strlen(trimmed_name);
	while (len > 0 && trimmed_name[len - 1] == ' ')
	{
		trimmed_name[len - 1] = '\0';
		len--;
	}

	// Calculate click boundaries
	int startx = obs_frags_x;
	int name_offset = 50;
	int name_width = strlen(trimmed_name) * 8;
	int total_width = name_offset + name_width;

	// Validate horizontal click position
	if (x < startx || x >= startx + total_width)
	{
		Con_DPrintf("ObsFragsClick: Click outside valid region (x=%d, valid=%d-%d)\n",
			x, startx, startx + total_width);
		return;
	}

	// Issue the track command
	char cmd[64];
	q_snprintf(cmd, sizeof(cmd), "cmd eyecam %d\n", playernum + 1);
	Cbuf_AddText(cmd);
}

/*
=======================
SCR_ShowFlagStatus -- added by woods #flagstatus
Grab the impulse 70-80 CRCTF flag and print to top right screen. Abadondoned flags have reduced transparency.
=======================
*/
void SCR_ShowFlagStatus(void)
{
	float z;
	int x, y, xx, yy;

	if (scr_viewsize.value >= 130)
		return;

	// woods lets get some info from server infokeys

	static char cached_redflag[10] = "";
	static char cached_blueflag[10] = "";
	static Uint64 last_cache_time = 0;
	Uint64 current_time = SDL_GetTicks();

	// Cache the values for 100 milliseconds to prevent blinking

	if (last_cache_time == 0 || current_time - last_cache_time > 100)
	{
	char buf[10];
		const char* redflag = Info_GetKey(cl.serverinfo, "red flag", buf, sizeof(buf));
		Q_strncpy(cached_redflag, redflag, sizeof(cached_redflag) - 1);
		cached_redflag[sizeof(cached_redflag) - 1] = '\0';

	char buf2[10];
		const char* blueflag = Info_GetKey(cl.serverinfo, "blue flag", buf2, sizeof(buf2));
		Q_strncpy(cached_blueflag, blueflag, sizeof(cached_blueflag) - 1);
		cached_blueflag[sizeof(cached_blueflag) - 1] = '\0';

		last_cache_time = current_time;
	}

	if (cached_blueflag[0] != '\0' && cached_redflag[0] != '\0') // is there a key on the server (newer version of crx)
	{
		Q_strncpy(cl.flagstatus, "n", sizeof(cl.flagstatus) - 1);
		cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';

		// RED

		if (!strcmp(cached_redflag, "carried")) {
			Q_strncpy(cl.flagstatus, "r", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}

		if (!strcmp(cached_redflag, "dropped")) {
			Q_strncpy(cl.flagstatus, "x", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}

		// BLUE

		if (!strcmp(cached_blueflag, "carried")) {
			Q_strncpy(cl.flagstatus, "b", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}

		if (!strcmp(cached_blueflag, "dropped")) {
			Q_strncpy(cl.flagstatus, "y", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}

		// RED & BLUE

		if (!strcmp(cached_blueflag, "carried") && !strcmp(cached_redflag, "carried")) {
			Q_strncpy(cl.flagstatus, "p", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}

		if (!strcmp(cached_blueflag, "dropped") && !strcmp(cached_redflag, "dropped")) {
			Q_strncpy(cl.flagstatus, "z", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}

		if (!strcmp(cached_blueflag, "dropped") && !strcmp(cached_redflag, "carried")) {
			Q_strncpy(cl.flagstatus, "j", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}

		if (!strcmp(cached_blueflag, "carried") && !strcmp(cached_redflag, "dropped")) {
			Q_strncpy(cl.flagstatus, "k", sizeof(cl.flagstatus) - 1);
			cl.flagstatus[sizeof(cl.flagstatus) - 1] = '\0';
		}
	}

	if (scr_match_hud.value != 1 || cl.gametype != GAME_DEATHMATCH || cls.state != ca_connected)
		return;

	GL_SetCanvas(CANVAS_TOPRIGHT3);

	z = 0.20; // abandoned not at base flag (alpha)
	x = 0; xx = 0; 	y = 0; 	yy = 0; // initiate

	if (!cl.teamgame) // change position in ffa mode below the clock
	{  // xx and yy needed because drawalpha uses diff positioning
		x = 26;
		xx = 12;
		y = -1;
		yy = -25;
	}

	else // xx and yy needed because drawalpha uses diff positioning
	{
		x = 26;
		xx = 12;
		y = 19;
		yy = -5;
	}

	if (scr_match_hud.value == 1)

		if (cl.gametype == GAME_DEATHMATCH && cls.state == ca_connected)
		{
			if (!strcmp(cl.flagstatus, "r")) // red taken
				Draw_Pic (x, y, Draw_PicFromWad ("sb_key2"));

			if (!strcmp(cl.flagstatus, "x")) // red abandoned
			{
				glDisable (GL_ALPHA_TEST);
				glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

				Sbar_DrawPicAlpha (x, yy, Draw_PicFromWad2 ("sb_key2", TEXPREF_PAD | TEXPREF_NOPICMIP), z); // doesnt work
			}

			if (!strcmp(cl.flagstatus, "b")) // blue taken
				Draw_Pic (x, y, Draw_PicFromWad ("sb_key1"));

			if (!strcmp(cl.flagstatus, "y")) // blue abandoned
			{
				glDisable (GL_ALPHA_TEST);
				glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

				Sbar_DrawPicAlpha (x, yy, Draw_PicFromWad2 ("sb_key1", TEXPREF_PAD | TEXPREF_NOPICMIP), z);
			}

			if (!strcmp(cl.flagstatus, "p")) //  blue & red taken
			{
				Draw_Pic (x, y, Draw_PicFromWad ("sb_key1")); // blue
				Draw_Pic (xx, y, Draw_PicFromWad ("sb_key2")); // red
			}

			if (!strcmp(cl.flagstatus, "z")) // blue & red abandoned
			{
				glDisable (GL_ALPHA_TEST);
				glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

				Sbar_DrawPicAlpha (xx, yy, Draw_PicFromWad2 ("sb_key2", TEXPREF_PAD | TEXPREF_NOPICMIP), z);
				Sbar_DrawPicAlpha (x, yy, Draw_PicFromWad2 ("sb_key1", TEXPREF_PAD | TEXPREF_NOPICMIP), z);
			}

			if (!strcmp (cl.flagstatus, "j"))  // blue abandoned, red taken
			{
				Draw_Pic (xx, y, Draw_PicFromWad ("sb_key2")); // red

				glDisable (GL_ALPHA_TEST);
				glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

				Sbar_DrawPicAlpha (x, yy, Draw_PicFromWad2 ("sb_key1", TEXPREF_PAD | TEXPREF_NOPICMIP), z);
			}

			if (!strcmp(cl.flagstatus, "k")) // red abandoned, blue taken
			{
				glDisable (GL_ALPHA_TEST);
				glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

				Sbar_DrawPicAlpha (xx, yy, Draw_PicFromWad2("sb_key2", TEXPREF_PAD | TEXPREF_NOPICMIP), z); // red

				Draw_Pic (x, y, Draw_PicFromWad ("sb_key1")); // blue
			}
		}
}

// woods #speed #speedometer

#define SPEED_UPDATE_INTERVAL 0.167f
static float last_speed = 0;
static float current_speed = 0;
static float speed_update_time = 0;

static float GetLocalVelocity(void)
{
	vec3_t vel;

	vel[0] = cl.velocity[0];
	vel[1] = cl.velocity[1];
	vel[2] = 0;

	return VectorLength(vel);
}

static float SCR_LivePreviewSpeedValue(void)
{
	return 475.0f + sin(realtime * 3.0f) * 60.0f;
}

/* Speed the speedometer shows: interpolated spectator tinfo speed when
   observing, else local velocity. Also read by CSQC as playerkey "speed". */
float SCR_GetPlayerSpeed(void)
{
	if (!cl.notobserver &&
		cl.viewentity - 1 >= 0 && cl.viewentity - 1 < MAX_SCOREBOARD)
	{
		int new_speed = (int)cl.scores[cl.viewentity - 1].tinfo.speed;

		if (new_speed != 0)  // Check if speed data exists
		{
			// If we got a new speed update
			if (new_speed != current_speed)
			{
				last_speed = current_speed;
				current_speed = new_speed;
				speed_update_time = cl.time;
			}

			// Interpolate between last and current speed
			float frac = (cl.time - speed_update_time) / SPEED_UPDATE_INTERVAL;
			frac = CLAMP(0, frac, 1);
			return last_speed + (current_speed - last_speed) * frac;
		}
	}
	return GetLocalVelocity();
}

static float GetSpeedValue(void)
{
	if (M_LivePreview_UseSpeed())
		return SCR_LivePreviewSpeedValue();
	return SCR_GetPlayerSpeed();
}

/*
==============
SCR_Speedometer -- woods #speedometer (https://github.com/matthewearl/quakespasm f4411f0 from joequake)
==============
*/
void SCR_Speedometer(void)
{
	float speed;
	int bad_jump = 0;
	static float maxspeed = 0, display_speed = -1;
	static double lastrealtime = 0;

	int	x, bg_color;
	float speedunits;
	char st[8];
	float alpha = 0.5;
	int y = scr_showspeed_y.value;
	qboolean speed_preview = M_LivePreview_UseSpeed();

	GL_SetCanvas(CANVAS_SBAR2);

	if (lastrealtime > realtime)
	{
		lastrealtime = 0;
		display_speed = -1;
		maxspeed = 0;
	}

	speed = GetSpeedValue();

	if (speed > maxspeed)
		maxspeed = speed;

	if (speed_preview)
	{
		display_speed = speed;
		bad_jump = false;
	}
	else if (sv.active && speed_info.speed >= 0)
	{
		display_speed = speed_info.speed;
		bad_jump = speed_info.jump_fmove == 0 || speed_info.jump_smove == 0;
	}

	// draw

	if (display_speed >= 0)
	{
		sprintf(st, "%3d", (int)display_speed);

		x = 80;

		bg_color = (bad_jump && scr_showspeed.value > 2) ? 251 : 10;
		Draw_Fill(x, y - 1, 160, 1, bg_color, alpha);
		Draw_Fill(x, y + 9, 160, 1, bg_color, alpha);
		Draw_Fill(x, y, 160, 9, 52, 0.9);

		speedunits = display_speed;
		if (display_speed <= 500)
		{
			Draw_Fill(x, y, (int)(display_speed / 3.125), 9, 100, alpha);
		}
		else
		{
			while (speedunits > 500)
				speedunits -= 500;
			Draw_Fill(x, y, (int)(speedunits / 3.125), 9, 68, alpha);
		}
		Draw_String(x + 36 - (strlen(st) * 8), y, st);
	}

	if (realtime - lastrealtime >= 0.0)
	{
		lastrealtime = realtime;
		display_speed = maxspeed;
		maxspeed = 0;
	}
}

/*
==============
SCR_DrawSpeed -- woods #speed
==============
*/
void SCR_DrawSpeed (void)
{
	qboolean speed_preview = M_LivePreview_UseSpeed();

	if ((speed_preview && scr_showspeed.value <= 0) ||
		(!speed_preview && (cl.intermission || qeintermission || crxintermission)) ||
		scr_viewsize.value >= 120)
		return;
	
	if (scr_showspeed.value > 1)
	{
		SCR_Speedometer();
		return;
	}
	
	char			st[64];
	int				x, y;
	int				clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);
	float			speed = 0;

	if (scr_viewsize.value > 110 || scr_viewsize.value >= 130)
		return;

	if (!((speed_preview || scr_showspeed.value == 1) && (!cl.intermission || !qeintermission || !crxintermission)))
		return;

	if (clampedSbar == 3)
	{
		GL_SetCanvas(CANVAS_BOTTOMLEFTQE);
		y = 177;
		x = 134;
	}
	else
	{
		GL_SetCanvas(CANVAS_SBAR2);
		x = 0;
		y = 0;

		if (scr_viewsize.value <= 100)
			y = 208;
		else if (scr_viewsize.value == 110)
			y = 233;
		if (clampedSbar == 2)
			y = 233;
	}

	{
		speed = GetSpeedValue();

	sprintf(st, "%-3.0f", speed);
	if (scr_viewsize.value <= 110)
		{
			if (speed > 400 && !(speed > 600)) // red
				M_Print(x, y, st);
			else if (speed > 600)
					M_Print2(x, y, st); // yellow/gold
			else
					M_PrintWhite(x, y, st);  // white
		}
	}
}

/*
===============
SCR_DrawMovementKeys -- woods #movementkeys (soruced from: https://github.com/j0zzz/JoeQuake/commit/bc56fea)
===============
*/
void SCR_DrawMovementKeys(void)
{
	qboolean movekeys_preview = M_LivePreview_UseMovementKeys();
	qboolean custom_pos = (scr_movekeys_x.value >= 0.0f || scr_movekeys_y.value >= 0.0f);
	float scale = CLAMP(0.25f, scr_movekeys_scale.value, 8.0f);

	if (!scr_movekeys.value ||
		(!movekeys_preview && (cl.intermission || qeintermission || crxintermission)) ||
		(custom_pos ? (scr_viewsize.value >= 130) : (scr_viewsize.value > 110)))
		return;

	extern kbutton_t in_moveleft, in_moveright, in_forward, in_back, in_jump, in_up;

	int x, y, size = 8;
	qboolean use_matrix = false;
	float tx = 0.0f, ty = 0.0f;

	if (custom_pos)
	{
		float s = CLAMP(1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
		float view_w = glwidth / s;
		float view_h = glheight / s;
		float pct_x = CLAMP(0.0f, scr_movekeys_x.value >= 0.0f ? scr_movekeys_x.value : 50.0f, 100.0f);
		float pct_y = CLAMP(0.0f, scr_movekeys_y.value >= 0.0f ? scr_movekeys_y.value : 50.0f, 100.0f);
		float box = 24.0f * scale;

		GL_SetCanvas(CANVAS_CSQC);
		tx = (pct_x / 100.0f) * q_max(0.0f, view_w - box);
		ty = (pct_y / 100.0f) * q_max(0.0f, view_h - box);
		x = size;
		y = size;
		use_matrix = true;
	}
	else
	{
		int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

		switch (clampedSbar)
		{
		case 1:
			x = 10;
			y = (scr_showspeed.value == 1) ? 186 : 198;
			if (scr_viewsize.value == 110)
				y += 26;
			GL_SetCanvas(CANVAS_SBAR2);
			break;
		case 2:
			x = 10;
			y = (scr_showspeed.value == 1 || !strcmp(mute, "y")) ? 210 : 224;
			GL_SetCanvas(CANVAS_SBAR2);
			break;
		case 3: // #qehud
			x = (scr_showspeed.value == 1) ? 172 : 174;
			y = (scr_showspeed.value == 1) ? 148 : 166;
			GL_SetCanvas(CANVAS_BOTTOMLEFTQESMALL);
			break;
		default:
			return; // Invalid clampedSbar value
		}

		if (scale != 1.0f)
		{
			tx = (float)(x - size);
			ty = (float)(y - size);
			x = size;
			y = size;
			use_matrix = true;
		}
	}

	// Draw movement keys (combine raw key buttons with cl.pendingcmd so
	// controllers, mouse-move, +strafe and smartjump light up too)
	qboolean live_cmd = !cls.demoplayback;
	qboolean mv_fwd = (in_forward.state & 1) || (live_cmd && cl.pendingcmd.forwardmove > 1);
	qboolean mv_back = (in_back.state & 1) || (live_cmd && cl.pendingcmd.forwardmove < -1);
	qboolean mv_left = (in_moveleft.state & 1) || (live_cmd && cl.pendingcmd.sidemove < -1);
	qboolean mv_right = (in_moveright.state & 1) || (live_cmd && cl.pendingcmd.sidemove > 1);
	qboolean mv_jump = (in_jump.state & 1) || (live_cmd && (cl.pendingcmd.buttons & 2));
	qboolean mv_up = (in_up.state & 1) || (live_cmd && cl.pendingcmd.upmove > 1);

	if (use_matrix)
	{
		glPushMatrix();
		glTranslatef(tx, ty, 0.0f);
		glScalef(scale, scale, 1.0f);
	}

	if (movekeys_preview || mv_fwd)
		Draw_Character_Rotation(x, y - size, '^', 0);
	if (movekeys_preview || mv_back)
		Draw_Character_Rotation(x, y + size, '^', 180);
	if (movekeys_preview || mv_left)
		Draw_Character_Rotation(x - size, y, '^', 270);
	if (movekeys_preview || mv_right)
		Draw_Character_Rotation(x + size, y, '^', 90);
	if (movekeys_preview || mv_jump)
		M_Print(x, y - 1, "j");
	else if (mv_up)
		M_Print(x, y - 1, "s");

	if (use_matrix)
		glPopMatrix();
}

/*
===============
SCR_GrenadeGlowTimeRemaining -- woods #nadecount
===============
*/
/* Authoritative fuse for mode 3, preserving the caller's VM (including CSQC).
 * Remote servers do not send nextthink, so never guess their grenade fuses.
 */
float SCR_GrenadeGlowTimeRemaining(int entnum)
{
	qcvm_t *oldvm;
	edict_t *ent;
	float remaining = -1.0f;

	if ((int)scr_showgrenadecounter.value != 3 || cls.state != ca_connected ||
		!sv.active || cls.demoplayback || cl.intermission || qeintermission || crxintermission ||
		!cl.entities || entnum <= 0 || entnum >= sv.qcvm.num_edicts || entnum >= cl.num_entities ||
		cl.viewentity <= 0 || cl.viewentity >= sv.qcvm.num_edicts || !sv.qcvm.edicts)
		return -1.0f;

	// Fast pre-check without switching QCVM: almost all visible entities have no owner.
	ent = (edict_t *)((unsigned char *)sv.qcvm.edicts + (size_t)entnum * (size_t)sv.qcvm.edict_size);
	if (ent->free || !ent->v.classname || !ent->v.owner || !ent->v.model ||
		ent->v.modelindex != cl.entities[entnum].netstate.modelindex)
		return -1.0f;

	oldvm = qcvm;
	if (oldvm != &sv.qcvm)
	{
		if (oldvm)
			PR_SwitchQCVM(NULL);
		PR_SwitchQCVM(&sv.qcvm);
	}

	ent = EDICT_NUM(entnum);
	if (!ent->free && ent->v.classname &&
		ent->v.owner == EDICT_TO_PROG(EDICT_NUM(cl.viewentity)) &&
		ent->v.model &&
		ent->v.modelindex == cl.entities[entnum].netstate.modelindex &&
		!strcmp(PR_GetString(ent->v.classname), "grenade") &&
		*PR_GetString(ent->v.model))
	{
		remaining = !ent->v.touch ? 0.0f : ent->v.nextthink - cl.time;
		if (!(remaining >= 0.0f && remaining < GRENADE_EXPLOSION_TIME))
			remaining = -1.0f;
	}

	if (oldvm != &sv.qcvm)
	{
		PR_SwitchQCVM(NULL);
		if (oldvm)
			PR_SwitchQCVM(oldvm);
	}
	return remaining;
}

/*
===============
SCR_DrawGrenadeTimer -- woods #nadecount
===============
*/
void SCR_DrawGrenadeTimer(void)
{
	static qboolean finish_state = false;
	static float last_time_remaining = -1.0f;
	static float smooth_time_frac = -1.0f;

	if (cls.state != ca_connected || !scr_showgrenadecounter.value ||
		(int)scr_showgrenadecounter.value == 2 || (int)scr_showgrenadecounter.value == 3)
	{
		finish_state = false;
		last_time_remaining = -1.0f;
		smooth_time_frac = -1.0f;
		return;
	}

	if (!sv.active)
	{
		finish_state = false;
		last_time_remaining = -1.0f;
		smooth_time_frac = -1.0f;
		return;
	}

	float time_remaining = 0.0f;
	qboolean should_draw = false;

	qcvm_t *oldvm = qcvm;
	qboolean switched_vm = false;

	if (qcvm != &sv.qcvm)
	{
		PR_SwitchQCVM(&sv.qcvm);
		switched_vm = true;
	}

	do
	{
		if (!qcvm)
		{
			finish_state = false;
			break;
		}

		if (cl.viewentity <= 0 || cl.viewentity >= qcvm->num_edicts)
		{
			finish_state = false;
			break;
		}

		edict_t *player = EDICT_NUM(cl.viewentity);
		float best_remaining = FLT_MAX;

		for (int i = 0; i < qcvm->num_edicts; ++i)
		{
			edict_t *ent = EDICT_NUM(i);

			if (ent->free)
				continue;

			if (!ent->v.classname)
				continue;

			if (strcmp(PR_GetString(ent->v.classname), "grenade"))
				continue;

			edict_t *owner = ent->v.owner ? PROG_TO_EDICT(ent->v.owner) : NULL;

			if (owner != player)
				continue;

			float remaining = !ent->v.touch ? 0.0f : (ent->v.nextthink - cl.time);

			if (remaining < 0.0f || remaining >= GRENADE_EXPLOSION_TIME)
				continue;

			if (remaining < best_remaining)
				best_remaining = remaining;
		}

		if (best_remaining == FLT_MAX)
		{
			finish_state = false;
			break;
		}

		time_remaining = best_remaining;

		if (time_remaining >= GRENADE_EXPLOSION_TIME || time_remaining < 0.0f)
		{
			finish_state = false;
			break;
		}

		if (time_remaining > 0.2f)
			finish_state = false;
		else if (time_remaining < 0.02f)
			finish_state = true;

		if (finish_state)
			time_remaining = 0.0f;

		should_draw = true;
	} while (0);

	if (switched_vm)
	{
		PR_SwitchQCVM(NULL);
		if (oldvm)
			PR_SwitchQCVM(oldvm);
	}

	if (!should_draw)
	{
		last_time_remaining = -1.0f;
		smooth_time_frac = -1.0f;
		return;
	}

	if (last_time_remaining >= 0.0f)
	{
		const float reset_epsilon = 0.05f; // detect new grenade

		if (time_remaining > last_time_remaining + reset_epsilon)
		{
			last_time_remaining = time_remaining; // new grenade, reset
			smooth_time_frac = -1.0f;
		}
		else
			time_remaining = q_min(time_remaining, last_time_remaining); // clamp to never increase
	}

	last_time_remaining = time_remaining;

	float scale = CLAMP(1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
	int size = q_max(1, (int)(8.0f * scale + 0.5f));
	int half_size = size / 2;

	GL_SetCanvas(CANVAS_DEFAULT);

	float center_x = scr_vrect.x + (scr_vrect.width * 0.5f);
	float center_y = scr_vrect.y + (scr_vrect.height * 0.4f);

	float half_width = (GRENADE_TIMER_WIDTH * size) * 0.5f;
	float left = center_x - half_width;
	float right = center_x + half_width;
	float border_thickness = 2.0f;

	glDisable(GL_TEXTURE_2D);
	glEnable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);

	float inner_left = left + half_size;
	float inner_right = right - half_size;
	float line_thickness = q_max(1.0f, size / 2.0f);
	float line_top = center_y - line_thickness * 0.5f;
	float line_bottom = center_y + line_thickness * 0.5f;

	// 1-pixel black border around the white meter
	glColor4f(0.0f, 0.0f, 0.0f, 1.0f);
	glBegin(GL_QUADS);
	// top border
	glVertex2f(inner_left, line_top);
	glVertex2f(inner_right, line_top);
	glVertex2f(inner_right, line_top + border_thickness);
	glVertex2f(inner_left, line_top + border_thickness);
	// bottom border
	glVertex2f(inner_left, line_bottom - border_thickness);
	glVertex2f(inner_right, line_bottom - border_thickness);
	glVertex2f(inner_right, line_bottom);
	glVertex2f(inner_left, line_bottom);
	// left border
	glVertex2f(inner_left, line_top + border_thickness);
	glVertex2f(inner_left + border_thickness, line_top + border_thickness);
	glVertex2f(inner_left + border_thickness, line_bottom - border_thickness);
	glVertex2f(inner_left, line_bottom - border_thickness);
	// right border
	glVertex2f(inner_right - border_thickness, line_top + border_thickness);
	glVertex2f(inner_right, line_top + border_thickness);
	glVertex2f(inner_right, line_bottom - border_thickness);
	glVertex2f(inner_right - border_thickness, line_bottom - border_thickness);
	glEnd();

	glColor4f(1.0f, 1.0f, 1.0f, 150.0f / 255.0f);
	glBegin(GL_QUADS);
	glVertex2f(inner_left, line_top);
	glVertex2f(inner_right, line_top);
	glVertex2f(inner_right, line_bottom);
	glVertex2f(inner_left, line_bottom);
	glEnd();

	float clamped = CLAMP(0.0f, time_remaining, GRENADE_EXPLOSION_TIME);
	float target_frac = (GRENADE_EXPLOSION_TIME > 0.0f) ? (clamped / GRENADE_EXPLOSION_TIME) : 0.0f;

	// Smooth pointer movement using host_frametime
	if (smooth_time_frac < 0.0f)
		smooth_time_frac = target_frac;
	else
	{
		const float lerp_speed = 10.0f; // higher = snappier, lower = smoother
		float alpha = host_frametime * lerp_speed;
		if (alpha > 1.0f)
			alpha = 1.0f;
		smooth_time_frac += (target_frac - smooth_time_frac) * alpha;
	}
	smooth_time_frac = CLAMP(0.0f, smooth_time_frac, 1.0f);

	float travel = inner_right - inner_left;
	float pos = travel * smooth_time_frac;
	float pointer_x = inner_left + pos;
	float pointer_half_width = q_max(1.0f, (size / 2.0f) * 0.5f);
	float pointer_top = center_y - half_size / 2.0f;
	float pointer_bottom = center_y + half_size / 2.0f;

	// Color ramp: cursor color 2 (gold) -> cursor color 1 (red) as time runs out
	float frac_elapsed = 1.0f - smooth_time_frac; // 0=start, 1=explode
	plcolour_t start_color = Draw_GetConcharsCursorColorByIndex(2); // gold
	plcolour_t end_color = Draw_GetConcharsCursorColorByIndex(1);   // red
	float r = (start_color.rgb[0] + (end_color.rgb[0] - start_color.rgb[0]) * frac_elapsed) / 255.0f;
	float g = (start_color.rgb[1] + (end_color.rgb[1] - start_color.rgb[1]) * frac_elapsed) / 255.0f;
	float b = (start_color.rgb[2] + (end_color.rgb[2] - start_color.rgb[2]) * frac_elapsed) / 255.0f;

	glColor4f(r, g, b, 1.0f);
	glBegin(GL_QUADS);
	glVertex2f(pointer_x - pointer_half_width, pointer_top);
	glVertex2f(pointer_x + pointer_half_width, pointer_top);
	glVertex2f(pointer_x + pointer_half_width, pointer_bottom);
	glVertex2f(pointer_x - pointer_half_width, pointer_bottom);
	glEnd();

	glDisable(GL_BLEND);
	glEnable(GL_ALPHA_TEST);
	glEnable(GL_TEXTURE_2D);
	glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

/*
==============
SCR_DrawMute -- woods #usermute
==============
*/
void SCR_Mute(void)
{
	int				x, y;

	if (cl.intermission)
		return;

	if (scr_viewsize.value > 110)
		return;

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	if (!strcmp(mute, "y"))
	{

		if (clampedSbar == 3) // #qehud
		{
			y = 176;
			x = 184;
			GL_SetCanvas(CANVAS_BOTTOMRIGHTQESMALL);
			

			if (cl.stats[STAT_AMMO] > 9) // two digits
				x -= 20;
			if (cl.stats[STAT_AMMO] > 99) // three digits
				x -= 32;

			if (cls.demoplayback)
				x -= 34;

			if (!scr_sbarshowqeammo.value)
				x = 184;

			M_PrintWhite(x, y, "mute");
		}
		else
		{ 
			GL_SetCanvas(CANVAS_SBAR2);

			x = 288;
			y = 0;

			if (scr_viewsize.value <= 100)
				y = 208;
			else if (scr_viewsize.value == 110)
				y = 233;
			else
				return;
			if (clampedSbar == 2)
			{ 
				y = 233;

				if (!scr_showspeed.value || !cls.demoplayback)
					x = 0;
				if (scr_showspeed.value == 1)
					x = 40;
			}

			M_PrintWhite(x, y, "mute");
		}
	}
}

/*
==============
SCR_Mute_Switch -- woods
==============
*/
void SCR_Mute_Switch(void)
{
	if ((!strcmp(mute, "y")) != true)
		strncpy(mute, "y", sizeof(mute));
	else
		strncpy(mute, "n", sizeof(mute));
}

/*
==============
SCR_Observing -- woods -- detect if client is observing and print for crx. eyecam pulls keys from other persons viewentity, chase doesnt
do not use for: fly or walk
==============
*/
void SCR_Observing(void)
{
	if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected))
	{
		char printtxt[25];
		char original_observing_name[25]; // Buffer to store the original name from Info_GetKey
		char buf2[25];
		char buf3[25];
		char buf4[25];
		const char* obs;
		const char* star_obs;
		const char* observing_ptr;
		int color, y;
		const char *userinfo = CL_GetSafeRealViewEntityUserinfo();
		obs = Info_GetKey(userinfo, "observer", buf2, sizeof(buf2));
		star_obs = Info_GetKey(userinfo, "*observer", buf4, sizeof(buf4));
		observing_ptr = Info_GetKey(userinfo, "observing", buf3, sizeof(buf3));

		Q_strncpy(original_observing_name, observing_ptr, sizeof(original_observing_name) - 1);
		original_observing_name[sizeof(original_observing_name) - 1] = '\0';

		color = cl.scores[cl.viewentity - 1].pants.basic; // get color 0-13
		color = Sbar_ColorForMap((color & 15) << 4); // translate to proper drawfill color
		int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

		y = 190;

		if (scr_viewsize.value > 110 || (clampedSbar == 3 && sb_showscores))
			return;
		
		if (scr_viewsize.value >= 110 || clampedSbar > 1)
			y += 24;

		if (clampedSbar == 3)
			y += 34;

		if (cl.intermission || qeintermission || crxintermission)
			return;

		if (!strcmp(original_observing_name, "off")) // Check original name
			return;

		char name_to_display[25];
		if (cl_contentfilter.value == 2) // Assuming this is your condition to apply the filter
		{
			WordFilter_Check(original_observing_name, name_to_display, sizeof(name_to_display));
			name_to_display[sizeof(name_to_display) - 1] = '\0';
		}
		else
		{
			Q_strncpy(name_to_display, original_observing_name, sizeof(name_to_display) -1);
			name_to_display[sizeof(name_to_display) - 1] = '\0';
		}

		GL_SetCanvas(CANVAS_SBAR2);

		if (cl.modtype == 1 || cl.modtype == 4) // crx case
		{
			if (!strcmp(obs, "chase") || !strcmp(star_obs, "chase")) // chase
			{
				sprintf(printtxt, "%s", name_to_display);
				M_PrintWhite(166 - (strlen(name_to_display)*4), y, printtxt);
			}
			else if (!strcmp(obs, "eyecam") || !strcmp(star_obs, "eyecam")) // eyecam
			{
				if (r_drawviewmodel.value)
					Draw_Fill(152 - strlen(name_to_display)*4, y, (strlen(name_to_display)*8) + 15, 9, 0, .8); // show their color
				sprintf(printtxt, "%s", name_to_display); 
				M_PrintWhite(165-strlen(name_to_display)*4, y, printtxt);
				Draw_Fill(154 - (strlen(name_to_display)*4), y + 1, 7, 7, color, 1); // show their color
			}		
		}
	}
}

/*
==============
SCR_DrawDevStats
==============
*/
void SCR_DrawDevStats (void)
{
	char	str[40];
	int		y = 25-9; //9=number of lines to print
	int		x = 0; //margin

	if (!devstats.value)
		return;

	GL_SetCanvas (CANVAS_BOTTOMLEFT);

	Draw_Fill (x, y*8, 19*8, 9*8, 0, 0.5); //dark rectangle

	sprintf (str, "devstats |Curr Peak");
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "---------+---------");
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "Edicts   |%4i %4i", dev_stats.edicts, dev_peakstats.edicts);
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "Packet   |%4i %4i", dev_stats.packetsize, dev_peakstats.packetsize);
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "Visedicts|%4i %4i", dev_stats.visedicts, dev_peakstats.visedicts);
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "Efrags   |%4i %4i", dev_stats.efrags, dev_peakstats.efrags);
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "Dlights  |%4i %4i", dev_stats.dlights, dev_peakstats.dlights);
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "Beams    |%4i %4i", dev_stats.beams, dev_peakstats.beams);
	Draw_String (x, (y++)*8-x, str);

	sprintf (str, "Tempents |%4i %4i", dev_stats.tempents, dev_peakstats.tempents);
	Draw_String (x, (y++)*8-x, str);
}

/*
==============
SCR_DrawTurtle
==============
*/
void SCR_DrawTurtle (void)
{
	static int	count;

	if (!scr_showturtle.value)
		return;

	if (host_frametime < 0.1)
	{
		count = 0;
		return;
	}

	count++;
	if (count < 3)
		return;

	if (!scr_turtle)
		scr_turtle = Draw_PicFromWad2 ("turtle", TEXPREF_NEAREST | TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);

	GL_SetCanvas (CANVAS_DEFAULT); //johnfitz

	Draw_Pic (scr_vrect.x, scr_vrect.y, scr_turtle);
}

/*
==============
SCR_DrawNet
==============
*/
void SCR_DrawNet (void)
{
	float scale;

	scr_shownet.value = CLAMP(0, scr_shownet.value, 10);
	
	if (!scr_shownet.value)
		return;

	if (realtime - cl.last_received_message < scr_shownet.value)
		return;
	if (cls.demoplayback)
		return;

	if (!scr_net)
		scr_net = Draw_PicFromWad2 ("net", TEXPREF_NEAREST | TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP);

	GL_SetCanvas (CANVAS_DEFAULT2); // woods

	scale = q_max(1.0f, q_min(scr_conscale.value, (float)glwidth / vid.conwidth) * 0.5f);
	Draw_ScaledPic (scr_vrect.x+64, scr_vrect.y, scr_net, scale);
}

/*
==============
DrawPause
==============
*/
void SCR_DrawPause (void)
{
	qpic_t	*pic;

	if (!cl.paused)
		return;

	if (!scr_showpause.value)		// turn off for screenshots
		return;

	GL_SetCanvas (CANVAS_MENU); //johnfitz

	pic = Draw_CachePic ("gfx/pause.lmp");
	Draw_Pic ( (320 - pic->width)/2, (240 - 48 - pic->height)/2, pic); //johnfitz -- stretched menus

	scr_tileclear_updates = 0; //johnfitz
}

/*
==============
QSS-M Hints -- woods #qssmhints
==============
*/

char* hints[] = {
	"typing anything into the console searches for commands",
	"typing help into the console offers to open the qss-m website",
	KEY_ALT_MODIFIER_NAME_LOWER "-enter swtiches between windowed and fullscreen mode",
	"pressing tab in console will auto-complete commands",
	"pressing tab in chat completes the word you are typing",
	"dragging a demo into windowed mode plays the demo",
	"arrow keys, scroll wheel, and pgup/pgdn adjust demo speed",
	KEY_SHORTCUT_MODIFIER_NAME_LOWER "-u clears the console line",
	"cl_chatmode allows you to type chat into the console",
	"connect last or reconnect will connect to last server",
	"connect + tab will autocomplete server history",
	"send a direct message by typing tell + first letters of name",
	KEY_ALT_MODIFIER_NAME_LOWER "+shift+scrollwheel adjust game volume",
	KEY_SHORTCUT_MODIFIER_NAME_LOWER "-m or mute will mute volume",
	"clear command will clear all console history",
	"type exec + tab to exec cfgs, or restore cfg backup",
	"uparrow and downarrow in the console for history",
	"add nickname to con_notifylist to flash client attentiion",
	KEY_SHORTCUT_MODIFIER_NAME_LOWER "-enter in console will use messagemode2 (team)",
	"uparrow and downarrow in the console for history",
	KEY_SHORTCUT_MODIFIER_NAME_LOWER "-home and " KEY_SHORTCUT_MODIFIER_NAME_LOWER "-end jump to top/bottom of console",
	"type identify to identify the last person connected",
	"type lastid to see your last recorded ghost code",
	"type hints to print all hints to the console",
	"typing 'maps chamber' will search maps for chamber",
	"anything in end.cfg or configs/end.cfg will be executed at match end",
	"anything in ctf.cfg or configs/ctf.cfg will be executed if mode is ctf",
	"anything in dm.cfg or configs/dm.cfg will be executed if mode is dm",
	"type namemaker to make custom names with quake chars",
	"chat f_config, f_system, f_version, f_random for player info",
	"cl_smartspawn 1 can help train spawning with spacebar",
	"say_rand0 will randomly chat a line from say_rand0.txt",
	"typing open id1 or open screenshots etc will open folder",
	"w_switch values > 0 will disable all auto weapon switches",
	"use cl_enemycolor and cl_teamcolor to force colors"
};

char* random_hint;
int num_hints = sizeof(hints) / sizeof(hints[0]);

static int hint_defer = 0; // woods #qssmhints -- main-thread deferred-call handle (replaces SDL timer)

static void Hint_Deferred (void *param) // woods #qssmhints -- runs on the main thread, re-arms itself
{
	random_hint = hints[rand() % num_hints];
	hint_defer = Host_DeferCall(6.0, Hint_Deferred, NULL);
}

/*
==============
Print_Hints_f -- woods #qssmhints
==============
*/

void Print_Hints_f (void)
{
	Con_Printf("\n");
	for (int i = 0; i < num_hints; i++) 
	{
		Con_Printf("%s\n", hints[i]);
	}
	Con_Printf("\n");
}

/*
==============
DrawPause2 -- woods #showpaused #qssmhints
==============
*/
void SCR_DrawPause2(void)
{
	qpic_t* pic;
	char hint[80];
	qboolean hint_preview = M_LivePreview_UsePausedHints () && !cls.demoplayback;
	qboolean show_hints = ((cl.match_pause_time > 0 && !cls.demoplayback) || pausedprint || hint_preview);

	if (show_hints)
	{
		GL_SetCanvas(CANVAS_MENU2); //johnfitz
		pic = Draw_CachePic("gfx/pause.lmp");
		Draw_Pic((320 - pic->width) / 2, (240 - 48 - pic->height) / 2, pic); //johnfitz -- stretched menus
	}

	if (show_hints && scr_hints.value)
	{
		GL_SetCanvas(CANVAS_HINT);

		if (hint_preview)
		{
			q_strlcpy(hint, (num_hints > 0) ? hints[0] : "QSS-M hints are enabled", sizeof(hint));
		}
		else
		{
			if (!timerstarted) // only start once
			{
				random_hint = hints[rand() % num_hints];
				hint_defer = Host_DeferCall(6.0, Hint_Deferred, NULL);
				timerstarted = true;
			}

			q_strlcpy(hint, random_hint, sizeof(hint));
		}
		M_Print(360, 300, "QSS-M Hint");
		M_PrintWhite(400 - (strlen(hint) * 4), 320, hint);
	}
	else // remove timer when not paused, if it was started
	{ 
		if (timerstarted)
		{
			Host_CancelDeferredCall(hint_defer);
			hint_defer = 0;
		}
		timerstarted = false;
	}

	scr_tileclear_updates = 0; //johnfitz
}

/*
==============
SCR_DrawLoading
==============
*/
#define LOADING_MAPSHOT_W		200
#define LOADING_MAPSHOT_H		140
#define LOADING_MAPSHOT_IMAGE_H	127
#define LOADING_MAPSHOT_PAD		4
#define LOADING_MAPSHOT_SCREEN_W	0.32f
#define LOADING_MAPSHOT_SCREEN_H	0.34f
#define LOADING_MAPSHOT_MARGIN_X	0.05f
#define LOADING_MAPSHOT_MARGIN_Y	0.075f

static void SCR_DrawLoadingMapshot (void)
{
	const char	*map, *status;
	qpic_t		*pic;
	plcolour_t	bg;
	qboolean	pending;
	char		caption[13];
	size_t		len;
	float		scale;
	int		panel_x, panel_y, w, h, x, y, sy;

	map = Mapshot_LoadingMap();
	if (!map || (int)cl_mapshots.value < MAPSHOT_MODE_LOADING)
		return;
	/* A completed worker normally gets collected by the next host frame.  A
	   local server spawn can block that frame, so publish it here before any
	   drawing state is changed.  Do not run the vote-map portion of Frame from
	   inside the renderer. */
	Mapshot_CollectFinished();

	/* Scale from the drawable itself, independent of console/menu cvars.  The
	   smaller axis wins so ultrawide or portrait windows preserve the panel's
	   shape without consuming more than its target percentage on either axis. */
	scale = q_min(glwidth * LOADING_MAPSHOT_SCREEN_W / LOADING_MAPSHOT_W,
		glheight * LOADING_MAPSHOT_SCREEN_H / LOADING_MAPSHOT_H);
	if (scale <= 0.0f)
		return;
	panel_x = (int)((glwidth * (1.0f - LOADING_MAPSHOT_MARGIN_X)) / scale -
		LOADING_MAPSHOT_W + 0.5f);
	panel_y = (int)((glheight * (1.0f - LOADING_MAPSHOT_MARGIN_Y)) / scale -
		LOADING_MAPSHOT_H + 0.5f);
	GL_SetCanvas(CANVAS_DEFAULT);
	glPushMatrix();
	glScalef(scale, scale, 1.0f);

	pic = Mapshot_ResolvePic(map);
	pending = Mapshot_PicPending(map);

	bg = CL_PLColours_Parse("0x000000");
	Draw_Fill_Plus_Radius(panel_x - LOADING_MAPSHOT_PAD,
		panel_y - LOADING_MAPSHOT_PAD,
		LOADING_MAPSHOT_W + LOADING_MAPSHOT_PAD * 2,
		LOADING_MAPSHOT_H + LOADING_MAPSHOT_PAD * 2,
		bg, pic ? 0.1f : 0.85f, true, DRAW_CORNERS_ALL, 5.0f);

	len = strlen(map);
	if (len <= 12)
		q_strlcpy(caption, map, sizeof(caption));
	else
	{
		memcpy(caption, map, 9);
		memcpy(caption + 9, "...", 4);
		len = 12;
	}

	if (pic && pic->width > 0 && pic->height > 0)
	{
		w = LOADING_MAPSHOT_W;
		h = w * pic->height / pic->width;
		if (h > LOADING_MAPSHOT_IMAGE_H)
		{
			h = LOADING_MAPSHOT_IMAGE_H;
			w = h * pic->width / pic->height;
		}
		w = q_max(w, 1);
		h = q_max(h, 1);
		x = panel_x + (LOADING_MAPSHOT_W - w) / 2;
		y = panel_y + (LOADING_MAPSHOT_IMAGE_H - h) / 2;
		Draw_Levelshot(x, y, w, h, pic);
		M_PrintWhite(panel_x + (LOADING_MAPSHOT_W - (int)len * 8) / 2,
			panel_y + 132, caption);
		glPopMatrix();
		return;
	}

	status = pending ? "loading..." : "no levelshot";
	sy = panel_y + (LOADING_MAPSHOT_H - 24) / 2;
	x = panel_x + (LOADING_MAPSHOT_W - (int)strlen(status) * 8) / 2;
	if (pending)
		Draw_StringGradientSweep(x, sy, status, 96.0f, 48.0f, 1.0f, true);
	else
		M_Print(x, sy, status);
	M_PrintWhite(panel_x + (LOADING_MAPSHOT_W - (int)len * 8) / 2,
		sy + 16, caption);
	glPopMatrix();
}

void SCR_DrawLoading (void)
{
	qpic_t	*pic;

	if (!scr_drawloading)
		return;

	GL_SetCanvas (CANVAS_MENU2); //johnfitz

	pic = Draw_CachePic ("gfx/loading.lmp");
	Draw_Pic ( (320 - pic->width)/2, (240 - 48 - pic->height)/2, pic); //johnfitz -- stretched menus
	SCR_DrawLoadingMapshot ();

	scr_tileclear_updates = 0; //johnfitz
}

/*
==============
SCR_DrawSaving
==============
*/
static double	scr_saving_show_until;
extern cvar_t	sv_autosave_interval;

void SCR_ShowSaving (void)
{
	double	until = realtime + 0.5;

	if (scr_saving_show_until < until)
		scr_saving_show_until = until;
}

void SCR_DrawSaving (void)
{
	int x, y;
	qboolean saving;

	saving = Host_IsSaving ();
	if (sv_autosave_interval.value >= 0.f)
		return;

	if (saving)
		SCR_ShowSaving ();
	else if (realtime >= scr_saving_show_until)
		return;

	GL_SetCanvas (CANVAS_TOPRIGHT_SMALL);

	x = 320 - 16 - draw_disc->width;
	y = 8;
	Draw_Pic (x, y, draw_disc);

	scr_tileclear_updates = 0;
}

void renderCircle (float cx, float cy, float r, int num_segments, float line_width) // woods #crosshair
{
	glLineWidth(line_width);

	glBegin(GL_LINE_LOOP);
	for (int i = 0; i < num_segments; i++) {
		float theta = 2.0f * M_PI * (float)i / (float)num_segments; // get the current angle
		float x = r * cosf(theta);
		float y = r * sinf(theta);

		glVertex2f(x + cx, y + cy);
	}
	glEnd();

	glLineWidth(1.0f);
}

void renderSmoothDot (float cx, float cy, float size) // woods #crosshair
{
	glEnable(GL_POINT_SMOOTH);
	glPointSize(size);
	glBegin(GL_POINTS);
	glVertex2f(cx, cy);
	glEnd();
	glDisable(GL_POINT_SMOOTH);
}

/*
==============
SCR_DrawCrosshair -- johnfitz -- woods major change #crosshair
==============
*/
void SCR_DrawCrosshair (void)
{
	
	if (key_dest == key_menu && !cl_menucrosshair.value)
		return;

	if (scr_viewsize.value >= 130)
		return;

	if (countdown && draw) // woods #clearcrxcountdown
		return;

	if (qeintermission && draw) // woods #qeintermission
		return;

	if (crxintermission) // woods #crxintermission
		return;

	plcolour_t color;
	if (strcmp(scr_crosshaircolor.string, "") == 0)
		color = CL_PLColours_Parse("0xffffff");
	else
		color = CL_PLColours_Parse(scr_crosshaircolor.string);

	plcolour_t outline = CL_PLColours_Parse("0x000000");
	plcolour_t damage = CL_PLColours_Parse(scr_crosshaircshift.string);
	float alpha = scr_crosshairalpha.value;

	if ((cl.time <= cl.faceanimtime || M_LivePreview_UseDamageTint()) && cl_damagehue.value == 2)
	{ 
		color = damage;
		alpha = 1;
	}

	GL_SetCanvas (CANVAS_CROSSHAIR);

	float cross_x = scr_crosshair_x.value;
	float cross_y = scr_crosshair_y.value;

	if (crosshair.value < 0) // Negative values select a character index from conchars (custom crosshair glyphs) -- iw, used in QBJ3
	{
		int custom_char = ((int)-crosshair.value) & 255;
		Draw_CharacterRGBA(-4 + cross_x, -4 + cross_y, custom_char, color, alpha); // 0,0 is center of viewport
	}

	if (crosshair.value == 1)
		Draw_CharacterRGBA (-4 + cross_x, -4 + cross_y, '+', color, alpha); //0,0 is center of viewport

	if (crosshair.value == 2) 
	{
		if (scr_crosshairoutline.value)
			Draw_FillPlayer (-2 + cross_x, -2 + cross_y, 4, 4, outline, alpha); // simple dot (black bg)
		Draw_FillPlayer (-1 + cross_x, -1 + cross_y, 2, 2, color, alpha); // simple dot
	}

	if (crosshair.value == 3)
	{
		if (scr_crosshairoutline.value) 
		{
			Draw_FillPlayer (-2 + cross_x, 5 + cross_y, 4, 12, outline, alpha); // SOUTH (black bg)
			Draw_FillPlayer (-17 + cross_x, -2 + cross_y, 12, 4, outline, alpha); // WEST (black bg)
			Draw_FillPlayer (5 + cross_x, -2 + cross_y, 12, 4, outline, alpha); // EAST (black bg)
			Draw_FillPlayer (-2 + cross_x, -17 + cross_y, 4, 12, outline, alpha); // NORTH (black bg)
		}
		Draw_FillPlayer (-1 + cross_x, 6 + cross_y, 2, 10, color, alpha); // SOUTH
		Draw_FillPlayer (-16 + cross_x, -1 + cross_y, 10, 2, color, alpha); // WEST
		Draw_FillPlayer (6 + cross_x, -1 + cross_y, 10, 2, color, alpha); // EAST
		Draw_FillPlayer (-1 + cross_x, -16 + cross_y, 2, 10, color, alpha); // NORTH
	}

	if (crosshair.value == 4)
	{
		if (scr_crosshairoutline.value)
		{
			Draw_FillPlayer (-2 + cross_x, -10 + cross_y, 4, 20, outline, alpha); // vertical (black bg)
			Draw_FillPlayer (-10 + cross_x, -2 + cross_y, 20, 4, outline, alpha); // horizontal (black bg)
		}
		Draw_FillPlayer (-1 + cross_x, -9 + cross_y, 2, 18, color, alpha); // vertical
		Draw_FillPlayer (-9 + cross_x, -1 + cross_y, 18, 2, color, alpha); // horizontal
	}

	if (crosshair.value == 5)
	{
		if (scr_crosshairoutline.value) 
		{
			Draw_FillPlayer (-3 + cross_x, -10 + cross_y, 6, 20, outline, 1); // vertical (black bg)
			Draw_FillPlayer (-10 + cross_x, -3 + cross_y, 20, 6, outline, 1); // horizontal (black bg)
		}
		Draw_FillPlayer (-2 + cross_x, -9 + cross_y, 4, 18, color, alpha); // vertical (thicker)
		Draw_FillPlayer (-9 + cross_x, -2 + cross_y, 18, 4, color, alpha); // horizontal (thicker)
	}

	if (crosshair.value != 6 && crosshair.value != 7)
		return;

	glDisable(GL_DEPTH_TEST);
	glDisable(GL_TEXTURE_2D);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_LINE_SMOOTH);
	glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);
	glHint(GL_POLYGON_SMOOTH_HINT, GL_NICEST);
	glEnable(GL_POLYGON_SMOOTH);
	glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);

	float r = color.rgb[0] / 255.0f;
	float g = color.rgb[1] / 255.0f;
	float b = color.rgb[2] / 255.0f;
	float ro = outline.rgb[0] / 255.0f;
	float go = outline.rgb[1] / 255.0f;
	float bo = outline.rgb[2] / 255.0f;

	float dotSize = 3.0f * scr_crosshairscale.value;
	float outlineWidth = 4.0f;
	float outlineSize = dotSize + outlineWidth;
	float scaledLineWidth = scr_crosshairscale.value * 1.9f;

	if (crosshair.value == 6)
	{
		if (scr_crosshairoutline.value)
		{
			glColor4f(ro, go, bo, alpha); // Black color for outline
			renderSmoothDot(0.0f + cross_x, 0.0f + cross_y, outlineSize); // Slightly larger dot for outline
		}

		glColor4f(r, g, b, alpha); // Set color for actual dot
		renderSmoothDot(0.0f + cross_x, 0.0f + cross_y, dotSize); // Actual dot size
	}

	if (crosshair.value == 7)
	{
		glColor4f(r, g, b, alpha / 12); // Set color with alpha
		renderCircle(0.0f + cross_x, 0.0f + cross_y, 10.0f, 200, scaledLineWidth); // Draw circle at center with radius 10, more segments for smoothness

		if (scr_crosshairoutline.value)
		{
			glColor4f(ro, go, bo, 1.0f); // Black color for outline
			renderSmoothDot(0.0f + cross_x, 0.0f + cross_y, outlineSize); // Slightly larger dot for outline
		}

		glColor4f(r, g, b, 1.0f);
		renderSmoothDot(0.0f + cross_x, 0.0f + cross_y, dotSize); // Actual dot size
	}

	glColor4f(1, 1, 1, 1);
	glDisable(GL_LINE_SMOOTH);
	glDisable(GL_POLYGON_SMOOTH);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	GL_PolygonOffset(OFFSET_NONE);
	glDisable(GL_BLEND);
	glEnable(GL_ALPHA_TEST);
	glEnable(GL_TEXTURE_2D);
}

/*
================
SCR_AutoIDBModelCanBlock -- sight test for name, timer and x-ray overlays

Any drawn inline brush blocks the view unless it is currently translucent,
so names read through glass while opaque doors, walls and lifts hide them.
Unset alpha decodes to 1, so ordinary brushes stay opaque. Impact traces
(particles, decals, laser sight) do not use this and keep glass solid.
================
*/
static qboolean SCR_AutoIDBModelCanBlock (const entity_t *ent)
{
	if (!ent->model || ent->model->submodelof != cl.worldmodel || ent->model->nummodelsurfaces <= 0)
		return false;

	return ENTALPHA_DECODE(ent->alpha) >= 1.0f;
}

/*
================
SCR_TraceBSPSubmodels - trace against visible BSP submodels (doors, plats, etc.)
================
*/
static qboolean SCR_TraceBSPSubmodels (vec3_t start, vec3_t impact, qboolean autoid_blockers_only,
	entity_t *const *brushes, int numbrushes)
{
	int i;
	trace_t trace;
	float best_dist;
	vec3_t adjusted_start, adjusted_end, end, ray_delta;
	qboolean hit_bmodel = false;
	extern void R_GetEntityBounds (const entity_t *e, vec3_t mins, vec3_t maxs);

	if (!cl.worldmodel || cls.signon < SIGNONS)
		return false;

	VectorCopy (impact, end);
	VectorSubtract (end, start, ray_delta);
	best_dist = VecLength2 (start, impact);

	if (!brushes)
	{
		brushes = cl_visedicts;
		numbrushes = cl_numvisedicts;
	}
	for (i = 0; i < numbrushes; i++)
	{
		entity_t *ent = brushes[i];
		vec3_t f, r, u, temp, mins, maxs;
		qboolean rotated;

		if (!ent || !ent->model)
			continue;
		if (ent->model->type != mod_brush)
			continue;
		if (ent->model->surfaces != cl.worldmodel->surfaces)
			continue;
		if (autoid_blockers_only && !SCR_AutoIDBModelCanBlock(ent))
			continue;

		R_GetEntityBounds(ent, mins, maxs);
		if (!RayVsBox(start, ray_delta, mins, maxs, NULL))
			continue;

		VectorSubtract (start, ent->origin, adjusted_start);
		VectorSubtract (end, ent->origin, adjusted_end);

		rotated = (ent->angles[0] || ent->angles[1] || ent->angles[2]);
		if (rotated)
		{
			AngleVectors (ent->angles, f, r, u);

			VectorCopy (adjusted_start, temp);
			adjusted_start[0] =  DotProduct (temp, f);
			adjusted_start[1] = -DotProduct (temp, r);
			adjusted_start[2] =  DotProduct (temp, u);

			VectorCopy (adjusted_end, temp);
			adjusted_end[0] =  DotProduct (temp, f);
			adjusted_end[1] = -DotProduct (temp, r);
			adjusted_end[2] =  DotProduct (temp, u);
		}

		memset (&trace, 0, sizeof(trace));
		trace.fraction = 1;
		trace.allsolid = true;
		VectorCopy (adjusted_end, trace.endpos);
		SV_RecursiveHullCheck (&ent->model->hulls[0], adjusted_start, adjusted_end, &trace, CONTENTMASK_ANYSOLID);

		if (trace.startsolid)
			continue;

		if (trace.fraction < 1)
		{
			vec3_t hit;
			float dist;

			if (rotated)
			{
				// Inverse-rotate endpos back to world space
				VectorCopy (trace.endpos, temp);
				hit[0] = f[0]*temp[0] - r[0]*temp[1] + u[0]*temp[2];
				hit[1] = f[1]*temp[0] - r[1]*temp[1] + u[1]*temp[2];
				hit[2] = f[2]*temp[0] - r[2]*temp[1] + u[2]*temp[2];
				VectorAdd (hit, ent->origin, hit);
			}
			else
				VectorAdd (trace.endpos, ent->origin, hit);

			dist = VecLength2 (start, hit);
			if (dist <= 1.0f)
				continue;
			if (dist < best_dist)
			{
				best_dist = dist;
				VectorCopy (hit, impact);
				hit_bmodel = true;
			}
		}
	}

	return hit_bmodel;
}

/*
================
LaserSight - port from quakespasm-shalrathy / qrack --  woods #laser
================
*/
static qboolean SCR_LaserPointCanDraw (void)
{
	if (!cl.viewent.model || cl.viewent.model->name[0] == '\0' || cl.intermission || qeintermission || crxintermission || scr_viewsize.value >= 130 ||
		(countdown && draw) || (qeintermission && draw) || cl.stats[STAT_HEALTH] <= 0 || 
		!strcmp(cl.viewent.model->name, "progs/v_axe.mdl") || chase_active.value) //R00k: dont show laserpoint when observer!
	{
		return false;
	}

	return true;
}

static qboolean SCR_GetLaserPointTrace (vec3_t wall, vec3_t crosshair, vec3_t origin)
{
	vec3_t start, forward, right, up;

	if (!gl_laserpoint.value || cls.state != ca_connected || cls.signon < SIGNONS || !cl.worldmodel)
		return false;

	if (!SCR_LaserPointCanDraw ())
		return false;

	AngleVectors (r_refdef.viewangles, forward, right, up);
	VectorCopy (cl.entities[cl.viewentity].origin, start);
	VectorCopy (cl.entities[cl.viewentity].origin, origin);
	start[2] += 16;//QuakeC uses + '0 0 16' for gun aim.

	VectorMA (start, 4096, forward, crosshair);
	TraceLine (start, crosshair, 0, wall);
	SCR_TraceBSPSubmodels (start, wall, false, NULL, 0);

	return true;
}

qboolean SCR_GetLaserPoint (vec3_t point)
{
	vec3_t crosshair, origin;

	return SCR_GetLaserPointTrace (point, crosshair, origin);
}

void LaserSight (void)
{
	vec3_t	crosshair, wall, origin;
	qboolean	use_stencil = false;
	GLuint		viewmodel_stencil_bit = GL_VIEWMODEL_STENCIL_BIT();

	if (!SCR_GetLaserPointTrace (wall, crosshair, origin))
		return;

	if (viewmodel_stencil_bit)
	{
		glPushAttrib(GL_STENCIL_BUFFER_BIT | GL_ENABLE_BIT);
		glEnable(GL_STENCIL_TEST);
		glStencilMask(0x00);
		glStencilFunc(GL_NOTEQUAL, (GLint)viewmodel_stencil_bit, (GLint)viewmodel_stencil_bit);
		glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
		use_stencil = true;
	}

	glDisable(GL_DEPTH_TEST);
	glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
	GL_PolygonOffset(OFFSET_SHOWTRIS);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);

	glColor4f(0.0, 1.0, 0.0, gl_laserpoint_alpha.value); // draw green line

	if (gl_laserpoint.value) 
	{
		glLineWidth(3.0f);
		glBegin(GL_LINES);
		if (gl_laserpoint.value == 2) // straight line
			glVertex3f(crosshair[0], crosshair[1], crosshair[2]);
		else // straight line, variable crosshair
			glVertex3f(wall[0], wall[1], wall[2]);
		glVertex3f(origin[0], origin[1], origin[2]);
		glEnd();
		glLineWidth(1.0f);

		if (gl_laserpoint.value == 1)
		{
			glEnable(GL_POINT_SMOOTH);
			glPointSize(12.0f); // set the size of the point
			glBegin(GL_POINTS);
			glVertex3f(wall[0], wall[1], wall[2]);
			glEnd();
			glDisable(GL_POINT_SMOOTH);
			glPointSize(1.0f);

			PScript_RunParticleEffectTypeString(wall, NULL, 1, "EF_LASERPOINT"); // particle cfg "r_part laserpoint" for dot on wall
		}
	}

	glColor4f(1, 1, 1, 1);
	glEnable(GL_TEXTURE_2D);
	glEnable(GL_CULL_FACE);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	GL_PolygonOffset(OFFSET_NONE);
	if (use_stencil)
		glPopAttrib();
	glEnable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
}

//=============================================================================


/*
==================
SCR_SetUpToDrawConsole
==================
*/
void SCR_SetUpToDrawConsole (void)
{
	//johnfitz -- let's hack away the problem of slow console when host_timescale is <0
	extern cvar_t host_timescale;
	float timescale, conspeed;
	//johnfitz

	Con_CheckResize ();

	if (scr_drawloading)
		return;		// never a console with loading plaque

// decide on the height of the console
	con_forcedup = !cl.worldmodel || cls.signon != SIGNONS;

	if (con_forcedup)
	{
		scr_conlines = glheight; //full screen //johnfitz -- glheight instead of vid.height
		scr_con_current = scr_conlines;
	}
	else if (key_dest == key_console)
	{
		scr_conlines = glheight * scr_consize.value; //johnfitz -- glheight instead of vid.height // woods #consize (joequake)
		if (scr_conlines < 50)
			scr_conlines = 50;
		if (scr_conlines > glheight - 50)
			scr_conlines = glheight - 50;
	}
	else if (M_WantsConsole (NULL))
	{
		if (M_LivePreview_UseConsoleSpeed () && !M_LivePreview_ConsoleSpeedOpen ())
			scr_conlines = 0;
		else if (M_LivePreview_UseConsoleHeight ())
		{
			scr_conlines = glheight * scr_consize.value; // preview the configured console height
			if (scr_conlines < 50)
				scr_conlines = 50;
			if (scr_conlines > glheight - 50)
				scr_conlines = glheight - 50;
		}
		else
			scr_conlines = glheight / 2;
	}
	else
		scr_conlines = 0; //none visible

	timescale = (host_timescale.value > 0) ? host_timescale.value : 1; //johnfitz -- timescale
	conspeed = (scr_conspeed.value > 0 && !cls.timedemo) ? scr_conspeed.value : 1e6f;

	// the preview fade is brief, so make sure the console can catch up
	if (key_dest == key_menu && !M_LivePreview_UseConsoleSpeed ())
		conspeed = q_max (conspeed, 2000.f);

	if (scr_conlines < scr_con_current)
	{
		if (cls.timedemo)
			scr_con_current = scr_conlines;	// spoike -- turbocharge any console shrinkage, to make it more deterministic.
		// ericw -- (glheight/600.0) factor makes conspeed resolution independent, using 800x600 as a baseline
		scr_con_current -= conspeed*(glheight/600.0)*host_frametime/timescale; //johnfitz -- timescale
		if (scr_conlines > scr_con_current)
			scr_con_current = scr_conlines;
	}
	else if (scr_conlines > scr_con_current)
	{
		// ericw -- (glheight/600.0)
		scr_con_current += conspeed*(glheight/600.0)*host_frametime/timescale; //johnfitz -- timescale
		if (scr_conlines < scr_con_current)
			scr_con_current = scr_conlines;
	}

	if (clearconsole++ < vid.numpages)
		Sbar_Changed ();
	else
		con_notifylines_ = 0; // woods from proquake 493 #notifylines

	if (!con_forcedup && scr_con_current)
		scr_tileclear_updates = 0; //johnfitz
}

/*
==================
SCR_DrawConsole
==================
*/
void SCR_DrawConsole (void)
{
	if (scr_con_current)
	{
		Con_DrawConsole (scr_con_current, true);
		clearconsole = 0;
	}
	else
	{
		if (key_dest == key_game || key_dest == key_message)
			Con_DrawNotify ();	// only draw notify in game
	}
}

/*
=================
SCR_AutoID -- woods #autoid
Prints the name of players in your line of sight in demos, coop, and deathmatch as an observer
=================
*/

extern float canvas_scaling;

#define ISDEAD(i) (((i) >= 41) && ((i) <= 102))

typedef struct player_autoid_s
{
	float		x, y;
	scoreboard_t* player;
} autoid_player_t;

static	autoid_player_t	autoids[MAX_SCOREBOARD];
static	int		autoid_count;

typedef struct item_vis_s {
	vec3_t	vieworg;
	vec3_t	forward;
	vec3_t	right;
	vec3_t	up;
	vec3_t	entorg;
	float	radius;
	vec3_t	dir;
	float	dist;
} item_vis_t;

void TrimTrailingSpaces(char* str)
{
	if (!str) return;
	int length = strlen(str);

	while (length > 0 && isspace((unsigned char)str[length - 1]))
	{
		str[length - 1] = '\0';  // replace trailing space with null terminator
		length--;
	}
}

qboolean R_CullSphere(vec3_t org, float radius)
{
	//four frustrum planes all point inwards in an expanding 'cone'.
	int		i;
	float d;

	for (i = 0; i < 4; i++)
	{
		d = DotProduct(frustum[i].normal, org) - frustum[i].dist;
		if (d <= -radius)
			return true;
	}
	return false;
}

int qglProject(float objx, float objy, float objz, const float* model, const float* proj, const int* view, float* winx, float* winy, float* winz) {
	int i, j;
	float in[4], out[4];

	in[0] = objx;
	in[1] = objy;
	in[2] = objz;
	in[3] = 1.0f;

	// First transform by the model matrix
	for (i = 0; i < 4; i++) {
		out[i] = 0.0f;
		for (j = 0; j < 4; j++)
			out[i] += model[j * 4 + i] * in[j]; // Column-major order
	}

	// Then by the projection matrix
	for (i = 0; i < 4; i++) {
		in[i] = 0.0f;
		for (j = 0; j < 4; j++)
			in[i] += proj[j * 4 + i] * out[j]; // Column-major order
	}

	if (fabs(in[3]) < 1e-7f) // Avoid division by zero
		return 0;

	// Perspective division
	for (i = 0; i < 3; i++)
		in[i] /= in[3];

	// Map to window coordinates
	*winx = view[0] + (1 + in[0]) * view[2] / 2.0f;
	*winy = view[1] + (1 + in[1]) * view[3] / 2.0f;
	*winz = (1 + in[2]) / 2.0f;

	return 1;
}

static int SCR_CollectAutoIDBrushes (entity_t **brushes, int capacity)
{
	int i, count = 0;

	if (!cl.worldmodel || cls.signon < SIGNONS)
		return 0;
	for (i = 0; i < cl_numvisedicts; i++)
	{
		entity_t *ent = cl_visedicts[i];

		if (!ent || !ent->model || ent->model->type != mod_brush ||
			ent->model->surfaces != cl.worldmodel->surfaces || !SCR_AutoIDBModelCanBlock(ent))
			continue;
		if (count == capacity)
			return -1;
		brushes[count++] = ent;
	}
	return count;
}

static qboolean TP_IsItemVisible (item_vis_t *visitem, entity_t *const *brushes, int numbrushes)
{
	vec3_t center_impact, impact, end, raw_end, v;
	int i;
	const float radius = visitem->radius;
	const vec3_t offsets[] = {
		{ 0, 0, 0 }, // The shortened center probe still needs its own trace.
		{ -radius, 0, 0 }, { radius, 0, 0 },
		{ 0, 0, radius }, { 0, 0, -radius / 2 },
		{ 0, radius, 0 }, { 0, -radius, 0 }
	};

	TraceLine(visitem->vieworg, visitem->entorg, 0, center_impact);
	if (VecLength2(center_impact, visitem->entorg) <= radius || visitem->dist <= radius)
		return !SCR_TraceBSPSubmodels(visitem->vieworg, center_impact, true, brushes, numbrushes);

	for (i = 0; i < (int)countof(offsets); i++)
	{
		VectorAdd(visitem->entorg, offsets[i], raw_end);
		VectorSubtract(raw_end, visitem->vieworg, v);
		VectorNormalize(v);
		VectorMA(raw_end, -radius, v, end);

		TraceLine(visitem->vieworg, end, 0, impact);
		if (VecLength2(impact, end) > radius)
			continue; // The world already blocks this probe.

		if (i != 0)
		{
			vec3_t raw_impact;

			// Test the full probe too, so pulling the endpoint back cannot skip a door.
			TraceLine(visitem->vieworg, raw_end, 0, raw_impact);
			if (SCR_TraceBSPSubmodels(visitem->vieworg, raw_impact, true, brushes, numbrushes))
				continue;
		}

		if (!SCR_TraceBSPSubmodels(visitem->vieworg, impact, true, brushes, numbrushes))
			return !SCR_TraceBSPSubmodels(visitem->vieworg, center_impact, true, brushes, numbrushes);
	}
	return false;
}

static qboolean TP_IsPlayerVisible (vec3_t origin, entity_t *const *brushes, int numbrushes)
{
	item_vis_t visitem;

	VectorCopy(vpn, visitem.forward);
	VectorCopy(vright, visitem.right);
	VectorCopy(vup, visitem.up);
	VectorCopy(r_origin, visitem.vieworg);

	VectorCopy(origin, visitem.entorg);
	visitem.entorg[2] += 27;
	VectorSubtract(visitem.entorg, visitem.vieworg, visitem.dir);
	visitem.dist = DotProduct(visitem.dir, visitem.forward);
	visitem.radius = 25;

	return TP_IsItemVisible(&visitem, brushes, numbrushes);
}

static qboolean SCR_IsOutsideMapView(void)
{
	vec3_t end, impact;

	/*
	 * If a very long trace from the camera reaches the end point without
	 * hitting solid world geometry, treat it as a void/outside-map view.
	 */
	VectorMA(r_origin, 65536.0f, vpn, end);
	TraceLine(r_origin, end, 0, impact);

	return VecLength2(impact, end) <= 1.0f;
}

static void SCR_GetAutoIDOrigin(const entity_t *state, vec3_t out)
{
	if (r_lerpmove.value && state != &cl.viewent && (state->lerpflags & LERP_MOVESTEP))
	{
		float blend;
		vec3_t d;
		float s = (cls.demoplayback && cls.demospeed < 0.f) ? -1.f : 1.f;

		if (state->lerpflags & LERP_FINISH)
		{
			float denom = state->lerpfinish - state->movelerpstart;
			blend = (denom > 0.0f) ? CLAMP(0.0f, (float)(cl.time - state->movelerpstart) / denom, 1.0f) : 1.0f;
		}
		else
		{
			blend = CLAMP(0.0f, (float)(cl.time - state->movelerpstart) / 0.1f * s, 1.0f);
		}

		VectorSubtract(state->currentorigin, state->previousorigin, d);
		out[0] = state->previousorigin[0] + d[0] * blend;
		out[1] = state->previousorigin[1] + d[1] * blend;
		out[2] = state->previousorigin[2] + d[2] * blend;
	}
	else
	{
		VectorCopy(state->origin, out);
	}
}

static int SCR_FloorToInt(float x)
{
	return (int)floorf(x);
}

void SCR_SetupAutoID(void)
{
	static entity_t *brushes[MAX_EDICTS];
	int numbrushes = 0;
	qboolean collected_brushes = false;
	int		i;
	float		winz;
	vec3_t origin, base_origin;
	entity_t* state;
	autoid_player_t* id;

	autoid_count = 0;

	char buf[15];
	const char* obs;

	char buf2[15];
	const char* playmode;

	char buf3[15];
	const char* mode;

	char buf4[15];
	const char* star_obs;

	qboolean skip_vis = false; // skip LOS only for fly observers looking into map void/outside

	//if (r_refdef.viewangles[ROLL] == 80) // dead, could rotate text?

	if (!scr_autoid.value || cls.state != ca_connected || cl.intermission || qeintermission || crxintermission)
		return;
	if (!r_view_matrices_valid)
		return;

	if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected) && !cls.demoplayback)
	{
		const char *userinfo = CL_GetSafeRealViewEntityUserinfo();

		obs = Info_GetKey(userinfo, "observer", buf, sizeof(buf));
		star_obs = Info_GetKey(userinfo, "*observer", buf4, sizeof(buf4));
		playmode = Info_GetKey(cl.serverinfo, "playmode", buf2, sizeof(buf2));
		mode = Info_GetKey(cl.serverinfo, "mode", buf3, sizeof(buf3));

		if (cl.modtype == 1 || cl.modtype == 4) // mods with observer keys
		{
			if (
				(strcmp(obs, "eyecam") != 0 && strcmp(star_obs, "eyecam") != 0) && // allow in mp if an observer
				(strcmp(obs, "chase") != 0 && strcmp(star_obs, "chase") != 0) &&
				(strcmp(obs, "fly") != 0 && strcmp(star_obs, "fly") != 0) &&
				(strcmp(obs, "walk") != 0 && strcmp(star_obs, "walk") != 0) &&
				(
					(strcmp(playmode, "practice") != 0) || // allow in practice mode if value 2
					((int)scr_autoid.value != 2)
					) &&
				(
					((strcmp(playmode, "match") != 0 || (strcmp(mode, "dm") != 0 && strcmp(mode, "ctf") != 0))) || // allow in pre-match if value 2
					(cl.matchinp || (int)scr_autoid.value != 2)
					)
				) {
				return;
			}

			// Only skip LOS in fly mode when the view is in map void/outside area.
			if (!strcmp(obs, "fly") || !strcmp(star_obs, "fly"))
				skip_vis = SCR_IsOutsideMapView();
		}
		else if (!strcmp(cl.observer, "n")) // general observer flag for legacy mods/servers
			return;
	}

	for (i = 0; i < cl.maxclients; i++)
	{
		state = &cl.entities[1 + i];

		if (state->model == NULL)
			continue;

		if ((1 + i) == cl.viewentity || (1 + i) == cl.realviewentity)
			continue;  // Skip our own entity / eyecam target

		if ((!strcmp(state->model->name, "progs/player.mdl") && ISDEAD(state->frame)) || !strcmp(state->model->name, "progs/h_player.mdl"))
			continue;

		SCR_GetAutoIDOrigin(state, base_origin);
		VectorCopy(base_origin, origin);
		origin[2] += 28;
		if (R_CullSphere(origin, 0))
			continue;

		if (!skip_vis)
		{
			if (!collected_brushes)
			{
				numbrushes = SCR_CollectAutoIDBrushes(brushes, countof(brushes));
				collected_brushes = true;
			}
			if (!TP_IsPlayerVisible(base_origin, numbrushes >= 0 ? brushes : NULL, numbrushes))
				continue;
		}

		if (autoid_count >= (int)(sizeof(autoids) / sizeof(autoids[0])))
			continue;

		id = &autoids[autoid_count];
		id->player = &cl.scores[i];

		if (qglProject(origin[0], origin[1], origin[2], r_world_matrix, r_projection_matrix, r_viewport, &id->x, &id->y, &winz))
			autoid_count++;
	}
}

void SCR_DrawAutoID(void)
{
	int	i;
	int xi, yi;
	float x, y, xfrac, yfrac;
	char formatted_name[16]; // 15 chars + null terminator
	int name_length;
	int y_offset = 12;
	char filtered_name[16]; // Buffer for filtered name
	qboolean was_filtered = false; // Flag if filtering occurred

	float alpha = scr_autoid.value;
	int integer_part = (int)alpha;
	float decimal_part = alpha - integer_part;

	if (decimal_part < 0.0f || decimal_part > 1.0f)
		decimal_part = 1.0f; // Default opacity

	if (!scr_autoid.value || autoid_count <= 0)
		return;

	GL_SetCanvas(CANVAS_AUTOID);

	const char* observing = "null";
	char buf[16];
	observing = Info_GetKey(CL_GetSafeRealViewEntityUserinfo(), "observing", buf, sizeof(buf)); // userinfo

	for (i = 0; i < autoid_count; i++)
	{
		// Adjust coordinates according to the scaling factor
		x = autoids[i].x / canvas_scaling;
		y = (glheight - autoids[i].y) / canvas_scaling - y_offset;

		if (r_refdef.viewangles[ROLL] == 80) // dead, adjust text
		{
			x += 26;
			y -= y_offset;
		}

		if (cl_contentfilter.value == 2) // woods #contentfilter
		{
			was_filtered = WordFilter_Check(autoids[i].player->name, filtered_name, sizeof(filtered_name));
			filtered_name[sizeof(filtered_name) - 1] = '\0'; 
		}

		const char* name_to_use = (cl_contentfilter.value == 2 && was_filtered) ? filtered_name : autoids[i].player->name;

		q_snprintf(formatted_name, sizeof(formatted_name), "%.15s", name_to_use);

		TrimTrailingSpaces(formatted_name);

		name_length = strlen(formatted_name);

			/*
			 * Only suppress the tracked player's label while in eyecam.
			 * In fly/chase modes, "observing" can still be set and should not hide names.
			 */
			if (cl.eyecam && !strcmp(formatted_name, observing))
				continue;

		xi = SCR_FloorToInt(x);
		yi = SCR_FloorToInt(y);
		xfrac = x - (float)xi;
		yfrac = y - (float)yi;

		glPushMatrix();
		glTranslatef(xfrac, yfrac, 0.0f);

		Draw_FillPlayer(xi - 4 * name_length - 1, yi - 1, (name_length * 8) + 2, 11, CL_PLColours_Parse("0x000000"), decimal_part);
		Draw_String(xi - 4 * name_length, yi, formatted_name);

		glPopMatrix();
	}
}

#define MAX_GRENADE_MODEL_TIMERS 64

typedef struct grenade_model_timer_s
{
	int			edict_num;
	qboolean	seen;
	qboolean	finish_state;
	float		last_time_remaining;
	float		smooth_time_frac;
} grenade_model_timer_t;

typedef struct grenade_model_draw_s
{
	float	x, y;
	float	time_remaining;
	int		timer_index;
} grenade_model_draw_t;

static grenade_model_timer_t grenade_model_timers[MAX_GRENADE_MODEL_TIMERS];
static qboolean grenade_model_timers_initialized;

static void SCR_ResetGrenadeModelTimers(void)
{
	int i;

	for (i = 0; i < MAX_GRENADE_MODEL_TIMERS; ++i)
	{
		grenade_model_timers[i].edict_num = -1;
		grenade_model_timers[i].seen = false;
		grenade_model_timers[i].finish_state = false;
		grenade_model_timers[i].last_time_remaining = -1.0f;
		grenade_model_timers[i].smooth_time_frac = -1.0f;
	}

	grenade_model_timers_initialized = true;
}

static int SCR_FindGrenadeModelTimer(int edict_num)
{
	int i;

	for (i = 0; i < MAX_GRENADE_MODEL_TIMERS; ++i)
	{
		if (grenade_model_timers[i].edict_num == edict_num)
			return i;
	}

	for (i = 0; i < MAX_GRENADE_MODEL_TIMERS; ++i)
	{
		if (grenade_model_timers[i].edict_num < 0)
		{
			grenade_model_timers[i].edict_num = edict_num;
			grenade_model_timers[i].finish_state = false;
			grenade_model_timers[i].last_time_remaining = -1.0f;
			grenade_model_timers[i].smooth_time_frac = -1.0f;
			return i;
		}
	}

	return -1;
}

static qboolean SCR_IsGrenadeVisible(vec3_t origin)
{
	item_vis_t visitem;

	VectorCopy(vpn, visitem.forward);
	VectorCopy(vright, visitem.right);
	VectorCopy(vup, visitem.up);
	VectorCopy(r_origin, visitem.vieworg);
	VectorCopy(origin, visitem.entorg);
	VectorSubtract(visitem.entorg, visitem.vieworg, visitem.dir);
	visitem.dist = DotProduct(visitem.dir, visitem.forward);
	visitem.radius = 8.0f;

	return TP_IsItemVisible(&visitem, NULL, 0);
}

/*
==========================
SCR_AddGrenadeModelDraw

Culls, projects and queues one grenade timer. Shared by the local-server and
pure-client collection paths.
==========================
*/
static void SCR_AddGrenadeModelDraw(int entnum, vec3_t origin, float time_remaining,
	grenade_model_draw_t *draws, int *draw_count)
{
	grenade_model_draw_t *draw;
	vec3_t display_origin;
	float winz;
	int timer_index;

	VectorCopy(origin, display_origin);
	display_origin[2] += 12.0f;

	if (R_CullSphere(display_origin, 8.0f) || !SCR_IsGrenadeVisible(origin))
		return;

	timer_index = SCR_FindGrenadeModelTimer(entnum);
	if (timer_index < 0)
		return;

	draw = &draws[*draw_count];
	if (!qglProject(display_origin[0], display_origin[1], display_origin[2],
		r_world_matrix, r_projection_matrix, r_viewport,
		&draw->x, &draw->y, &winz) || winz < 0.0f || winz > 1.0f)
		return;

	grenade_model_timers[timer_index].seen = true;
	draw->time_remaining = time_remaining;
	draw->timer_index = timer_index;
	++(*draw_count);
}

/*
==========================
SCR_DrawGrenadeModelTimers

Compact grenade timers projected above the grenade models.
==========================
*/
void SCR_DrawGrenadeModelTimers(void)
{
	grenade_model_draw_t draws[MAX_GRENADE_MODEL_TIMERS];
	int draw_count = 0;
	int i;

	if (!grenade_model_timers_initialized)
		SCR_ResetGrenadeModelTimers();

	/*
	 * Same gating as the scr_showgrenadecounter 1 meter: the fuse comes from
	 * the QC think time, so it only works while we are hosting, and only our
	 * own grenades are timed.
	 */
	if ((int)scr_showgrenadecounter.value != 2 || cls.state != ca_connected ||
		!sv.active || cl.intermission || qeintermission || crxintermission ||
		!r_view_matrices_valid)
	{
		SCR_ResetGrenadeModelTimers();
		return;
	}

	for (i = 0; i < MAX_GRENADE_MODEL_TIMERS; ++i)
		grenade_model_timers[i].seen = false;

	{
		qcvm_t *oldvm = qcvm;
		qboolean switched_vm = (oldvm != &sv.qcvm);

		if (switched_vm)
		{
			/* CSQC calls us with cl.qcvm active, and a vm has to be
			   deactivated before another one can be switched in */
			if (oldvm)
				PR_SwitchQCVM(NULL);
			PR_SwitchQCVM(&sv.qcvm);
		}

		if (qcvm && cl.viewentity > 0 && cl.viewentity < qcvm->num_edicts)
		{
			edict_t *player = EDICT_NUM(cl.viewentity);

			for (i = 0; i < qcvm->num_edicts && draw_count < MAX_GRENADE_MODEL_TIMERS; ++i)
			{
				edict_t *ent = EDICT_NUM(i);
				edict_t *owner;
				vec3_t origin;
				float time_remaining;

				if (ent->free || !ent->v.classname ||
					strcmp(PR_GetString(ent->v.classname), "grenade"))
					continue;

				owner = ent->v.owner ? PROG_TO_EDICT(ent->v.owner) : NULL;
				if (owner != player)
					continue;

				/*
				 * BecomeExplosion keeps the "grenade" classname and pushes
				 * nextthink out by another 0.5s while the husk fades, so skip
				 * anything that has already dropped its model.
				 */
				if (!ent->v.model || !*PR_GetString(ent->v.model))
					continue;

				time_remaining = !ent->v.touch ? 0.0f : (ent->v.nextthink - cl.time);
				if (time_remaining < 0.0f || time_remaining >= GRENADE_EXPLOSION_TIME)
					continue;

				/*
				 * Project the interpolated client entity when available so the
				 * timer follows the model's rendered position, not the server's
				 * latest physics position.
				 */
				if (i < cl.num_entities && cl.entities[i].model)
					SCR_GetAutoIDOrigin(&cl.entities[i], origin);
				else
					VectorCopy(ent->v.origin, origin);

				SCR_AddGrenadeModelDraw(i, origin, time_remaining, draws, &draw_count);
			}
		}

		if (switched_vm)
		{
			PR_SwitchQCVM(NULL);
			if (oldvm)
				PR_SwitchQCVM(oldvm);
		}
	}

	for (i = 0; i < MAX_GRENADE_MODEL_TIMERS; ++i)
	{
		if (!grenade_model_timers[i].seen)
		{
			grenade_model_timers[i].edict_num = -1;
			grenade_model_timers[i].finish_state = false;
			grenade_model_timers[i].last_time_remaining = -1.0f;
			grenade_model_timers[i].smooth_time_frac = -1.0f;
		}
	}

	if (!draw_count)
		return;

	GL_SetCanvas(CANVAS_AUTOID);
	glDisable(GL_TEXTURE_2D);
	glEnable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);

	for (i = 0; i < draw_count; ++i)
	{
		grenade_model_timer_t *timer = &grenade_model_timers[draws[i].timer_index];
		plcolour_t start_color, end_color;
		float time_remaining = draws[i].time_remaining;
		float target_frac, alpha, frac_elapsed;
		float x, y, left, right, top, bottom, pointer_x;
		float r, g, b;
		const float border = 1.0f;

		if (time_remaining > 0.2f)
			timer->finish_state = false;
		else if (time_remaining < 0.02f)
			timer->finish_state = true;
		if (timer->finish_state)
			time_remaining = 0.0f;

		if (timer->last_time_remaining >= 0.0f)
		{
			if (time_remaining > timer->last_time_remaining + 0.05f)
				timer->smooth_time_frac = -1.0f;
			else
				time_remaining = q_min(time_remaining, timer->last_time_remaining);
		}
		timer->last_time_remaining = time_remaining;

		target_frac = CLAMP(0.0f, time_remaining / GRENADE_EXPLOSION_TIME, 1.0f);
		if (timer->smooth_time_frac < 0.0f)
			timer->smooth_time_frac = target_frac;
		else
		{
			alpha = q_min(1.0f, host_frametime * 10.0f);
			timer->smooth_time_frac += (target_frac - timer->smooth_time_frac) * alpha;
		}
		timer->smooth_time_frac = CLAMP(0.0f, timer->smooth_time_frac, 1.0f);

		x = draws[i].x / canvas_scaling;
		y = (glheight - draws[i].y) / canvas_scaling - GRENADE_TIMER_MODEL_LIFT;
		if (r_refdef.viewangles[ROLL] == 80)
		{
			x += 26.0f;
			y -= 12.0f;
		}

		left = x - 25.0f;
		right = x + 25.0f;
		top = y - 2.5f;
		bottom = y + 2.5f;

		/*
		 * Same composition and colors as the scr_showgrenadecounter 1 meter:
		 * a black border with the translucent white meter drawn over it, so
		 * the two styles read identically.
		 */
		glColor4f(0.0f, 0.0f, 0.0f, 1.0f);
		glBegin(GL_QUADS);
		// top border
		glVertex2f(left, top);
		glVertex2f(right, top);
		glVertex2f(right, top + border);
		glVertex2f(left, top + border);
		// bottom border
		glVertex2f(left, bottom - border);
		glVertex2f(right, bottom - border);
		glVertex2f(right, bottom);
		glVertex2f(left, bottom);
		// left border
		glVertex2f(left, top + border);
		glVertex2f(left + border, top + border);
		glVertex2f(left + border, bottom - border);
		glVertex2f(left, bottom - border);
		// right border
		glVertex2f(right - border, top + border);
		glVertex2f(right, top + border);
		glVertex2f(right, bottom - border);
		glVertex2f(right - border, bottom - border);
		glEnd();

		glColor4f(1.0f, 1.0f, 1.0f, 150.0f / 255.0f);
		glBegin(GL_QUADS);
		glVertex2f(left, top);
		glVertex2f(right, top);
		glVertex2f(right, bottom);
		glVertex2f(left, bottom);
		glEnd();

		pointer_x = left + 1.0f + 48.0f * timer->smooth_time_frac;
		frac_elapsed = 1.0f - timer->smooth_time_frac;
		start_color = Draw_GetConcharsCursorColorByIndex(2);
		end_color = Draw_GetConcharsCursorColorByIndex(1);
		r = (start_color.rgb[0] + (end_color.rgb[0] - start_color.rgb[0]) * frac_elapsed) / 255.0f;
		g = (start_color.rgb[1] + (end_color.rgb[1] - start_color.rgb[1]) * frac_elapsed) / 255.0f;
		b = (start_color.rgb[2] + (end_color.rgb[2] - start_color.rgb[2]) * frac_elapsed) / 255.0f;

		glColor4f(r, g, b, 1.0f);
		glBegin(GL_QUADS);
		glVertex2f(pointer_x - 1.0f, y - 2.5f);
		glVertex2f(pointer_x + 1.0f, y - 2.5f);
		glVertex2f(pointer_x + 1.0f, y + 2.5f);
		glVertex2f(pointer_x - 1.0f, y + 2.5f);
		glEnd();
	}

	glDisable(GL_BLEND);
	glEnable(GL_ALPHA_TEST);
	glEnable(GL_TEXTURE_2D);
	glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

void SCR_DrawStatusIndicators (void)
{
	int i;
	int xi, yi;
	float x, y, xfrac, yfrac;
	const int y_offset = 12;

	if (cls.state != ca_connected || cl.intermission || qeintermission || crxintermission)
		return;
	if (!autoid_count)
		return;

	GL_SetCanvas(CANVAS_AUTOID);

	for (i = 0; i < autoid_count; ++i)
	{
		const char* fullname = autoids[i].player->name;

		/* inline test that ignores the 0x80 red-mask bit */
		char clean[64];  int n = 0;
		for (const char* p = fullname; *p && n < (int)sizeof(clean) - 1; ++p)
			clean[n++] = (char)tolower(*p & 0x7F);   /* strip bit, lower-case */
		clean[n] = '\0';

		qboolean is_typing = q_strcasestr(clean, "typing") != NULL;

		/* Case sensitive AFK detection that only triggers after 15th character */
		qboolean is_afk = false;
		if (strlen(fullname) > 15) {
			/* Check for both regular "AFK" and Quake-encoded "AFK" (ÁÆË) */
			const char* afk_pos = strstr(fullname + 15, "AFK");
			if (!afk_pos) {
				/* Check for Quake-encoded AFK: ÁÆË (0xC1 0xC6 0xCB with possible 0x80 mask) */
				for (const char* p = fullname + 15; p[0] && p[1] && p[2]; ++p) {
					if ((p[0] & 0x7F) == 0x41 && /* A */
						(p[1] & 0x7F) == 0x46 && /* F */
						(p[2] & 0x7F) == 0x4B)   /* K */
					{
						afk_pos = p;
						break;
					}
				}
			}
			is_afk = (afk_pos != NULL);
		}

		if (!is_typing && !is_afk)
			continue;

		/* projected coords prepared by SCR_SetupAutoID() */
		x = autoids[i].x / canvas_scaling;
		y = (glheight - autoids[i].y) / canvas_scaling - y_offset;

		if (r_refdef.viewangles[ROLL] == 80) { x += 26; y -= y_offset; }
		if (scr_autoid.value > 0)             y -= y_offset;   /* above shown name */

		xi = SCR_FloorToInt(x);
		yi = SCR_FloorToInt(y);
		xfrac = x - (float)xi;
		yfrac = y - (float)yi;

		glPushMatrix();
		glTranslatef(xfrac, yfrac, 0.0f);

		if (is_afk) {
			/* Draw red "AFK" using 128 mask */
			char afk_text[4];
			afk_text[0] = 'A' | 128;  // Red A
			afk_text[1] = 'F' | 128;  // Red F
			afk_text[2] = 'K' | 128;  // Red K
			afk_text[3] = '\0';
			Draw_String(xi - 12, yi, afk_text);
		}
		else {
			/* Animated typing dots */
			Draw_StringAnimatedDots(xi - 12, yi, "...");
		}

		glPopMatrix();
	}
}

/*
==============================================================================

DAMAGE NUMBERS -- woods #damagenumbers

CRMod sends "//dmg <slot> <damage>" to the attacker in practice and prewar when
the client's scr_damagenumbers userinfo is nonzero. Each number is anchored to
where the opponent stood when hit, so it never follows them around a corner,
and it is drawn only while part of their body at that spot is in line of sight.

==============================================================================
*/

#define DMGNUM_MAX			32
#define DMGNUM_MAX_DAMAGE	9999
#define DMGNUM_LIFE			1.0		// seconds after the last merged hit
#define DMGNUM_FADE			0.35	// fade-out portion of that life
#define DMGNUM_MERGE		0.25	// scr_damagenumbers 2 combines hits this close together...
#define DMGNUM_MERGE_MAX	0.75	// ...for at most this long, then starts a fresh number
#define DMGNUM_MERGE_DIST	64.0f	// ...or once the opponent has moved this far from the anchor
#define DMGNUM_STACK_TIME	0.5		// separate numbers on one opponent this close together stack up
#define DMGNUM_STACK		36.0f	// extra sideways spread per pair of stacked numbers (rise would cancel a vertical one)
#define DMGNUM_RISE			24.0f	// world units the number drifts upward
#define DMGNUM_HEIGHT		32.0f	// above the player origin (roughly head height)
#define DMGNUM_POP			0.1		// seconds to settle after appearing or growing...
#define DMGNUM_POP_SCALE	1.2f	// ...from this much larger
#define DMGNUM_TIME_SLACK	0.25	// cl.time can step back a little when the client resyncs to the server

typedef struct damagenumber_s
{
	qboolean	active;
	int			slot;
	int			damage;
	double		start;		// first hit, drives the rise
	double		last;		// latest merged hit, drives the fade
	double		pop;		// latest change, drives the scale pop
	vec3_t		origin;		// opponent origin when first hit
	float		xoff;		// virtual pixels beside the anchor
} damagenumber_t;

static damagenumber_t damagenumbers[DMGNUM_MAX];
static int damagenumber_side;
static entity_t *damagenumber_brushes[MAX_EDICTS];

/*
 * Strict line of sight to the player's body at base, from the last rendered
 * view: one of a few points inside the player hull must be reached exactly.
 * Unlike the autoid test there is no near-miss tolerance, so a number never
 * shows past a wall corner.
 */
static qboolean SCR_DamageNumberVisible (const vec3_t base, entity_t *const *brushes, int numbrushes)
{
	static const float probes[][3] = {	// x = along view right, z = height above origin
		{ 0, 0, 4 }, { 0, 0, 26 }, { 0, 0, -18 }, { -12, 0, 4 }, { 12, 0, 4 }
	};
	vec3_t point, impact;
	int i;

	if (!r_view_matrices_valid)
		return false;

	for (i = 0; i < (int)countof(probes); i++)
	{
		VectorMA(base, probes[i][0], vright, point);
		point[2] += probes[i][2];

		TraceLine(r_origin, point, 0, impact);
		if (VecLength2(impact, point) > 1.0f)
			continue;	// world geometry in the way
		if (SCR_TraceBSPSubmodels(r_origin, impact, true, brushes, numbrushes))
			continue;	// closed door or other blocking brush entity
		return true;
	}
	return false;
}

static qboolean SCR_DamageNumberVisibleNow (const vec3_t base)
{
	int numbrushes = SCR_CollectAutoIDBrushes(damagenumber_brushes, countof(damagenumber_brushes));

	return SCR_DamageNumberVisible(base, numbrushes >= 0 ? damagenumber_brushes : NULL, numbrushes);
}

void SCR_AddDamageNumber (int slot, int damage)
{
	damagenumber_t *dn, *slotfree = NULL, *oldest = NULL;
	entity_t *ent;
	vec3_t origin;
	int i, stack = 0;

	if (scr_damagenumbers.value <= 0 || damage <= 0 || cls.state != ca_connected)
		return;
	if (slot < 0 || slot >= cl.maxclients || slot + 1 == cl.viewentity)
		return;
	damage = q_min(damage, DMGNUM_MAX_DAMAGE);

	// only hits on an opponent this client currently knows the position of
	ent = &cl.entities[slot + 1];
	if (!ent->model || ent->msgtime + 0.2 < cl.mtime[0])
		return;
	SCR_GetAutoIDOrigin(ent, origin);

	if (scr_damagenumbers.value >= 2)
	{
		for (i = 0, dn = damagenumbers; i < DMGNUM_MAX; i++, dn++)
		{
			if (!dn->active || dn->slot != slot)
				continue;
			if (cl.time - dn->last > DMGNUM_MERGE || cl.time - dn->last < -DMGNUM_TIME_SLACK)
				continue;
			if (cl.time - dn->start > DMGNUM_MERGE_MAX)
				continue;	// a long stream of hits starts a fresh number
			if (VecLength2(origin, dn->origin) > DMGNUM_MERGE_DIST)
				continue;	// opponent moved away from the anchor
			if (!SCR_DamageNumberVisibleNow(origin))
				continue;	// a hidden hit must never grow a number that is on screen

			dn->damage = q_min(dn->damage + damage, DMGNUM_MAX_DAMAGE);
			dn->last = dn->pop = cl.time;
			return;
		}
	}

	for (i = 0, dn = damagenumbers; i < DMGNUM_MAX; i++, dn++)
	{
		if (dn->active && dn->slot == slot && fabs(cl.time - dn->start) < DMGNUM_STACK_TIME)
			stack++;
	}

	for (i = 0, dn = damagenumbers; i < DMGNUM_MAX; i++, dn++)
	{
		if (!dn->active || cl.time - dn->last > DMGNUM_LIFE)
		{
			slotfree = dn;
			break;
		}
		if (!oldest || dn->last < oldest->last)
			oldest = dn;
	}
	dn = slotfree ? slotfree : oldest;

	dn->active = true;
	dn->slot = slot;
	dn->damage = damage;
	dn->start = dn->last = dn->pop = cl.time;
	VectorCopy(origin, dn->origin);
	// alternate sides, and fan further out while earlier numbers are still near the anchor
	damagenumber_side = !damagenumber_side;
	dn->xoff = (damagenumber_side ? 1.0f : -1.0f) * (10.0f + (float)(rand() % 5) + (float)((stack % 6) / 2) * DMGNUM_STACK);
}

void SCR_ClearDamageNumbers (void)
{
	memset(damagenumbers, 0, sizeof(damagenumbers));
}

// Quake font: white below 40, red (high bit) below 100, gold digits (conchars 18-27) for 100+
static void SCR_FormatDamageNumber (int damage, char *out, size_t outsize)
{
	char *p;

	q_snprintf(out, outsize, "%d", damage);
	for (p = out; *p; p++)
	{
		if (*p < '0' || *p > '9')
			continue;
		if (damage >= 100)
			*p = (char)(18 + (*p - '0'));
		else if (damage >= 40)
			*p = (char)(*p | 128);
	}
}

void SCR_DrawDamageNumbers (void)
{
	static plcolour_t white, black;
	static qboolean colours_ready;
	int numbrushes = 0;
	qboolean collected_brushes = false, canvas_set = false;
	float basescale;
	damagenumber_t *dn;
	int i;

	if (scr_damagenumbers.value <= 0 || cls.state != ca_connected || !cl.worldmodel ||
		cl.intermission || qeintermission || crxintermission || !r_view_matrices_valid)
		return;

	if (!colours_ready)
	{
		white = CL_PLColours_Parse("0xffffff");
		black = CL_PLColours_Parse("0x000000");
		colours_ready = true;
	}
	basescale = CLAMP(0.5f, scr_damagenumbers_scale.value, 4.0f);

	for (i = 0, dn = damagenumbers; i < DMGNUM_MAX; i++, dn++)
	{
		vec3_t origin;
		float age, idle, t, alpha, scale, pop, winx, winy, winz;
		int halfwidth;
		char text[16];

		if (!dn->active)
			continue;
		if (cl.time - dn->last > DMGNUM_LIFE || cl.time < dn->start - DMGNUM_TIME_SLACK)
		{
			dn->active = false;	// expired, or cl.time went well back (demo rewind)
			continue;
		}

		// a small backward step of cl.time just holds the animation at its start
		age = (float)q_max(0.0, cl.time - dn->start);
		idle = (float)q_max(0.0, cl.time - dn->last);
		t = CLAMP(0.0f, age / (float)DMGNUM_LIFE, 1.0f);
		alpha = (idle <= DMGNUM_LIFE - DMGNUM_FADE) ? 1.0f :
			CLAMP(0.0f, (float)((DMGNUM_LIFE - idle) / DMGNUM_FADE), 1.0f);
		pop = CLAMP(0.0f, (float)(q_max(0.0, cl.time - dn->pop) / DMGNUM_POP), 1.0f);
		scale = basescale * (DMGNUM_POP_SCALE + (1.0f - DMGNUM_POP_SCALE) * pop);

		VectorCopy(dn->origin, origin);
		origin[2] += DMGNUM_HEIGHT + DMGNUM_RISE * (1.0f - (1.0f - t) * (1.0f - t));	// ease out

		if (R_CullSphere(origin, 0))
			continue;

		// never reveal where an opponent was through a wall or closed door
		if (!collected_brushes)
		{
			numbrushes = SCR_CollectAutoIDBrushes(damagenumber_brushes, countof(damagenumber_brushes));
			collected_brushes = true;
		}
		if (!SCR_DamageNumberVisible(dn->origin, numbrushes >= 0 ? damagenumber_brushes : NULL, numbrushes))
			continue;

		if (!qglProject(origin[0], origin[1], origin[2], r_world_matrix, r_projection_matrix, r_viewport, &winx, &winy, &winz))
			continue;

		if (!canvas_set)
		{
			GL_SetCanvas(CANVAS_AUTOID);
			canvas_set = true;
		}

		SCR_FormatDamageNumber(dn->damage, text, sizeof(text));
		halfwidth = (int)strlen(text) * 4;

		// scale about the bottom centre of the text so it grows upward from the anchor
		glPushMatrix();
		glTranslatef(winx / canvas_scaling + dn->xoff, (glheight - winy) / canvas_scaling, 0.0f);
		glScalef(scale, scale, 1.0f);
		Draw_StringRGBA(-halfwidth + 1, -8 + 1, text, black, alpha);
		Draw_StringRGBA(-halfwidth, -8, text, white, alpha);
		glPopMatrix();
	}
}

static qboolean SCR_ObsTimerIsWordBoundaryChar(int c)
{
	return c == '\0' || !q_isalnum((unsigned char)c);
}

static qboolean SCR_ObsTimerMatchesWordAt(const char *text, const char *pos, const char *word)
{
	const size_t word_len = strlen(word);

	if (pos != text && !SCR_ObsTimerIsWordBoundaryChar(pos[-1]))
		return false;

	return q_strncasecmp(pos, word, word_len) == 0 &&
		SCR_ObsTimerIsWordBoundaryChar(pos[word_len]);
}

static const char * const scr_obs_timer_location_prefixes[] = {"red", "blue", "upper", "lower", "green", "yellow"};
static const char * const scr_obs_timer_red_yellow_prefixes[] = {"red", "yellow"};
static const char * const scr_obs_timer_green_prefixes[] = {"green"};
static const char * const scr_obs_timer_green_yellow_prefixes[] = {"green", "yellow"};
static const char * const scr_obs_timer_red_yellow_armor_names[] = {"ra", "ya"};
static const char * const scr_obs_timer_green_armor_names[] = {"ga"};
static const char * const scr_obs_timer_powerup_names[] = {"quad", "pent", "ring", "eyes"};

static qboolean SCR_ObsTimerStringInList(const char *text, const char * const *values, size_t num_values)
{
	if (!text)
		return false;

	for (size_t i = 0; i < num_values; i++)
	{
		if (!q_strcasecmp(text, values[i]))
			return true;
	}

	return false;
}

static qboolean SCR_ObsTimerMatchesLocationPrefixAt(const char *text, const char *pos, const char **prefix)
{
	for (size_t i = 0; i < Q_COUNTOF(scr_obs_timer_location_prefixes); i++)
	{
		if (SCR_ObsTimerMatchesWordAt(text, pos, scr_obs_timer_location_prefixes[i]))
		{
			if (prefix)
				*prefix = scr_obs_timer_location_prefixes[i];
			return true;
		}
	}

	return false;
}

static qboolean SCR_ObsTimerPrefixAppliesToTimerName(const char *prefix, const char *timername)
{
	if (SCR_ObsTimerStringInList(prefix, scr_obs_timer_red_yellow_prefixes, Q_COUNTOF(scr_obs_timer_red_yellow_prefixes)) &&
		SCR_ObsTimerStringInList(timername, scr_obs_timer_red_yellow_armor_names, Q_COUNTOF(scr_obs_timer_red_yellow_armor_names)))
		return false;

	if (SCR_ObsTimerStringInList(prefix, scr_obs_timer_green_prefixes, Q_COUNTOF(scr_obs_timer_green_prefixes)) &&
		SCR_ObsTimerStringInList(timername, scr_obs_timer_green_armor_names, Q_COUNTOF(scr_obs_timer_green_armor_names)))
		return false;

	if (SCR_ObsTimerStringInList(prefix, scr_obs_timer_green_yellow_prefixes, Q_COUNTOF(scr_obs_timer_green_yellow_prefixes)) &&
		SCR_ObsTimerStringInList(timername, scr_obs_timer_powerup_names, Q_COUNTOF(scr_obs_timer_powerup_names)))
		return false;

	return true;
}

static const char *SCR_ObsTimerFindLocationPrefix(const char *text, const char *timername)
{
	const char *p;
	const char *prefix;

	for (p = text; *p; p++)
	{
		if (SCR_ObsTimerMatchesLocationPrefixAt(text, p, &prefix) &&
			SCR_ObsTimerPrefixAppliesToTimerName(prefix, timername))
			return prefix;
	}

	return NULL;
}

static qboolean SCR_ObsTimerNameStartsWithLocationPrefix(const char *name)
{
	return SCR_ObsTimerMatchesLocationPrefixAt(name, name, NULL);
}

static void SCR_BuildObsTimerLabel(const struct itemtimer_s *timer, char *out, size_t outsize)
{
	const char *timername = (timer && timer->timername) ? timer->timername : "";
	const char *locname;
	const char *prefix;
	vec3_t origin;

	if (!outsize)
		return;

	if (!timer)
	{
		q_snprintf(out, outsize, "%s", timername);
		return;
	}

	if (!timername[0])
	{
		q_snprintf(out, outsize, "%s", timername);
		return;
	}

	VectorCopy(timer->origin, origin);
	locname = LOC_GetLocation(origin);
	if (!locname || !locname[0] || !strcmp(locname, "no .loc"))
	{
		q_snprintf(out, outsize, "%s", timername);
		return;
	}

	if (SCR_ObsTimerNameStartsWithLocationPrefix(timername))
	{
		q_snprintf(out, outsize, "%s", timername);
		return;
	}

	prefix = SCR_ObsTimerFindLocationPrefix(locname, timername);
	if (!prefix)
	{
		q_snprintf(out, outsize, "%s", timername);
		return;
	}

	q_snprintf(out, outsize, "%s %s", prefix, timername);
}

/*
==============
SCR_DrawObsTimers -- woods #obstimers
==============
*/
void SCR_DrawObsTimers (void)
{
	char playmode_buf[32]; // Buffer for the playmode string
	const char* playmode_val;
	qboolean is_playmode_match;

	// Get the playmode from server info
	playmode_val = Info_GetKey(cl.serverinfo, "playmode", playmode_buf, sizeof(playmode_buf));
	is_playmode_match = (strcmp(playmode_val, "match") == 0);
	
	if (!((int)scr_obsitems.value & OBSITEMS_HUD) || !cl.itemtimers ||
		cl.intermission ||
		qeintermission ||
		crxintermission ||
		scr_viewsize.value >= 130 ||
		(is_playmode_match && !cl.matchinp && cl.match_pause_time <= 0))
		return;

#define MAX_VISIBLE_TIMERS 32
#define COUNTDOWN_TIME 5
#define TIMER_SPACING 10

// Position setup
	int base_y = 0;
	int x = 0;
	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	// Set canvas and calculate positions based on HUD type
	if (clampedSbar == 3 && scr_viewsize.value <= 110) 
	{
		GL_SetCanvas(CANVAS_BOTTOMLEFTQE);
		base_y = 177;
		x = (scr_showspeed.value != 1 && !scr_movekeys.value) ? 134 : 172;

		if ((scr_sbarscale.value > 3 && (scr_showspeed.value == 1 || scr_movekeys.value))
			|| scr_sbarscale.value >= 4)
			base_y -= 12;
	}
	else 
	{
		GL_SetCanvas(CANVAS_BOTTOMLEFT);
		base_y = 186;
		x = 6;
		if (scr_ping.value || key_dest != key_console)
			base_y -= 23;
	}

	// Timer collection structure
	typedef struct {
		struct itemtimer_s* timer;
		float time_left;
	} visible_timer_t;
	visible_timer_t visible_timers[MAX_VISIBLE_TIMERS];
	int num_visible = 0;

	// Collect visible timers
	for (struct itemtimer_s* timer = cl.itemtimers; timer; timer = timer->next)
	{
		float time_left = timer->end - cl.time;

		if (time_left <= COUNTDOWN_TIME && time_left > -1.0 &&
			num_visible < MAX_VISIBLE_TIMERS) {
			visible_timers[num_visible].timer = timer;
			visible_timers[num_visible].time_left = time_left;
			num_visible++;
		}
	}

	// Sort timers (spawn first, then by remaining time)
	for (int i = 0; i < num_visible - 1; i++) 
	{
		for (int j = 0; j < num_visible - i - 1; j++) 
		{
			qboolean should_swap = false;
			float time1 = visible_timers[j].time_left;
			float time2 = visible_timers[j + 1].time_left;

			if (time1 > 0 && time2 <= 0)
				should_swap = true;
			else if (time1 > 0 && time2 > 0 && time1 > time2)
				should_swap = true;

			if (should_swap) {
				visible_timer_t temp = visible_timers[j];
				visible_timers[j] = visible_timers[j + 1];
				visible_timers[j + 1] = temp;
			}
		}
	}

	// Draw timers
	char str[32];
	for (int i = 0; i < num_visible; i++) 
	{
		struct itemtimer_s* timer = visible_timers[i].timer;
		float time_left = visible_timers[i].time_left;
		int y = base_y - (i * TIMER_SPACING);
		char display_name[128];
		int name_width;

		SCR_BuildObsTimerLabel(timer, display_name, sizeof(display_name));
		name_width = strlen(display_name) * 8;

		Draw_String(x, y, display_name);

		if (time_left <= 0)
			M_Print(x + name_width + 8, y, "spawn");
		else {
			q_snprintf(str, sizeof(str), "%d", (int)ceil(time_left));
			M_Print(x + name_width + 8, y, str);
		}
	}
}

/*
==============================================================================

POWERUP CAM -- woods #powcam

A picture-in-picture view of the next quad or pent spawn, for observers and
demo playback. Ported from Daniel Svensson's powercam CSQC addon
(https://github.com/qw-ctf/powercam), by way of the version Viktor Persson
(vikpe) reworked for QuakeWorld Hub (hub_addon/src/powcam*.qc in
https://github.com/vikpe/fteqw): the same schedule (intro before the respawn,
stay until the pickup, outro after it, pent wins a tie), layout, slide,
colours, captions and hand-placed cameras. The original's licence:

Copyright (c) 2024 Daniel Svensson <dsvensson@gmail.com>

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

The hub runs in CSQC and learns about pickups from the KTX "//ktx took"
stufftext in MVDs. Here the engine draws the second view itself, and the
pickups come from the observer item timers that CRMod sends (//it, see
#obstimers), so it works live and in recorded observer demos. Maps without a
hand-placed camera get one picked from the room around the item.

In CTF the same view also covers captures (not from the hub, see CAPTURE CAM).

Players in the cam take the same team and enemy colours as the main view.
==============================================================================
*/

cvar_t scr_powcam = {"scr_powcam", "0", CVAR_ARCHIVE | CVAR_USERINFO};	// woods #powcam -- 0 off, 1 quad and pent, 2 also flag captures; userinfo tells crmod to send entities outside our view
cvar_t scr_powcam_size = {"scr_powcam_size", "0.25", CVAR_ARCHIVE};	// woods #powcam -- cam width as a fraction of the view width
cvar_t scr_powcam_intro = {"scr_powcam_intro", "5", CVAR_ARCHIVE};	// woods #powcam -- seconds shown before the respawn
cvar_t scr_powcam_outro = {"scr_powcam_outro", "3.5", CVAR_ARCHIVE};	// woods #powcam -- seconds shown after the pickup

#define POWCAM_TRANSITION	0.8		// slide in/out seconds (hub default)
#define POWCAM_FOV			110		// the hub's cameras are framed for this fov
#define POWCAM_NONE			1e30	// unscheduled timestamp
#define POWCAM_REWIND		0.1		// a backward time step at least this big is a demo seek
#define POWCAM_SPAWN_GRACE	2.0		// allow for timer/snapshot skew before requiring the item

// Pauses shift the item timers frame by frame and the cam's copy in one step
// when it missed frames (loading, dialogs), so equal pickups may differ by rounding.
#define POWCAM_SAME_PICKUP(a, b)	(fabs ((a) - (b)) < 0.01)

typedef enum
{
	POWCAM_NOTYPE,
	POWCAM_QUAD,
	POWCAM_PENT,
	POWCAM_FLAG		// a CTF flag stand
} powcam_type_t;

typedef struct
{
	const char *map;
	powcam_type_t type;
	float item[3];		// item entity origin
	float origin[3];	// camera position
	float angles[3];	// camera pitch yaw roll, as viewpos prints them
} powcam_spot_t;

// Daniel Svensson's camera list, from vikpe/fteqw 03218ee. Positions are QuakeWorld
// item origins; CRMod's timers report the floor under the item, so matching
// allows some height difference.
static const powcam_spot_t powcam_spots[] =
{
	{"dm2",			POWCAM_QUAD, {1920, -704, 184},		{1846, -585, 355},	{71, 0, 0}},
	{"dm3",			POWCAM_QUAD, {952, 296, 56},		{986, 316, 109},	{46, 225, 0}}, // higher to fit both Quad and its floor ring
	{"dm3",			POWCAM_PENT, {1008, 800, -296},		{1239, 664, 113},	{51, 139, 0}},
	{"e1m2",		POWCAM_QUAD, {400, -1360, 432},		{332, -1243, 515},	{41, 11, 0}},
	{"e2m2",		POWCAM_QUAD, {-184, 1512, 144},		{-266, 1582, 172},	{23, 322, 0}},
	{"e2m5",		POWCAM_QUAD, {8, -416, -16},		{169, -210, 100},	{27, 227, 0}},
	{"e2m5",		POWCAM_QUAD, {-32, 2432, 88},		{54, 2432, 191},	{22, 180, 0}},
	{"e2m5",		POWCAM_PENT, {-320, 1088, -423},	{-154, 1005, -306},	{41, 135, 0}},
	{"e3m6",		POWCAM_QUAD, {32, -8, 56},			{22, -131, 93},		{33, 40, 0}},
	{"ctf5",		POWCAM_QUAD, {-672, 1188, -496},	{-850, 1188, -526},	{-22, 360, 0}},
	{"ctf8",		POWCAM_QUAD, {652, 468, 160},		{692, 493, 278},	{57, 228, 0}},
	{"ctf2m1",		POWCAM_QUAD, {160, -1584, -208},	{160, -1649, -33},	{69, 90, 0}},
	{"ctf2m1",		POWCAM_PENT, {-296, -1584, -80},	{51, -1584, -118},	{-4, 180, 0}},
	{"ctf2m3",		POWCAM_QUAD, {803, -684, 199},		{636, -684, 271},	{28, 360, 0}},
	{"ztndm3",		POWCAM_QUAD, {-168, 824, 352},		{-200, 856, 411},	{45, 253, 0}},
	{"schloss",		POWCAM_QUAD, {-216, -3344, 456},	{-280, -3354, 511},	{35, 36, 0}},
	{"schloss",		POWCAM_PENT, {352, -2152, 264},		{453, -2170, 361},	{42, 228, 0}},
	{"phantombase",	POWCAM_QUAD, {192, 256, 24},		{271, 350, 49},		{17, 229, 0}},
	{"phantombase",	POWCAM_PENT, {-640, -256, 24},		{-735, -333, 58},	{23, 39, 0}},
	{"bravado",		POWCAM_QUAD, {752, 24, 288},		{820, -9, 374},		{45, 142, 0}},
	{"shifter",		POWCAM_QUAD, {40, -24, 168},		{81, -138, 239},	{37, 108, 0}},
	{"catalyst",	POWCAM_QUAD, {836, 14, 235},		{748, -85, 282},	{26, 48, 0}},
	{"ultrav",		POWCAM_QUAD, {608, -768, 632},		{610, -772, 716},	{90, 1, 0}},
};

typedef struct
{
	qmodel_t *world;
	vec3_t item;
	vec3_t origin, angles;
	qboolean ok;
	qboolean handplaced;
} powcam_camera_t;

static struct
{
	qmodel_t *world;
	struct itemtimer_s *timer;
	int entnum;
	vec3_t item;				// identifies the timer together with entnum
	powcam_type_t type;
	powcam_camera_t camera;
	double start, start_transition, end_transition, end;
	double pickup;				// timer->start when this window was scheduled
	double last_seen;			// last snapshot with the powerup still at this spawn
	double holder_until;		// keep looking for who took it until then
	char holder[MAX_SCOREBOARDNAME];
	float intro, outro;
	double last_update;
	qboolean was_paused;

	int drawn_frame;			// host_framecount of the last drawn 3D view
	qboolean drawn_capture;		// that view was the capture cam
	vrect_t scene;				// where that view went, in window pixels
	float margin;
	int view_top, view_bottom;	// vertical bounds of the main view, which clip the cam
} powcam;

static powcam_camera_t powcam_autocams[8];
static int powcam_autocam_next;

static float SCR_PowcamEaseInExpo (float x) // hub easing.qc
{
	if (x <= 0.0f)
		return 0.0f;
	return powf (2.0f, 10.0f * x - 10.0f);
}

static powcam_type_t SCR_PowcamTimerType (const struct itemtimer_s *timer)
{
	if (!timer->timername || timer->duration <= 0 || timer->duration == FLT_MAX)
		return POWCAM_NOTYPE;
	if (!q_strcasecmp (timer->timername, "quad"))
		return POWCAM_QUAD;
	if (!q_strcasecmp (timer->timername, "pent"))
		return POWCAM_PENT;
	return POWCAM_NOTYPE;
}

static void SCR_CapcamReset (void);

static void SCR_PowcamReset (void)
{
	powcam.timer = NULL;
	powcam.entnum = 0;
	powcam.type = POWCAM_NOTYPE;
	powcam.start = powcam.start_transition = powcam.end_transition = powcam.end = POWCAM_NONE;
	powcam.pickup = 0;
	powcam.last_seen = 0;
	powcam.holder_until = 0;
	powcam.holder[0] = 0;
}

/* New map, or the same map loaded again: forget the schedule and the
 * automatic cameras, which belong to the old geometry. Called from R_NewMap. */
void SCR_PowcamNewMap (void)
{
	memset (powcam_autocams, 0, sizeof(powcam_autocams));
	powcam_autocam_next = 0;
	SCR_PowcamReset ();
	powcam.world = NULL;
	powcam.last_update = 0;
	powcam.was_paused = false;
	powcam.drawn_frame = 0;
	SCR_CapcamReset ();
}


// A cvar value in [lo, hi], or fallback for nan (atof takes "nan").
static float SCR_PowcamCvar (const cvar_t *var, float lo, float hi, float fallback)
{
	if (!isfinite (var->value))
		return fallback;
	return CLAMP(lo, var->value, hi);
}

// The player in this slot is an observer by their own userinfo (the x-ray's test).
static qboolean SCR_PowcamSlotObserving (int slot)
{
	char obs_buf[16], star_buf[16];
	const char *userinfo, *obs, *star;

	if (slot < 1 || slot > cl.maxclients)
		return false;
	userinfo = CL_GetSafeUserinfoForClientSlot (slot - 1);
	obs = Info_GetKey (userinfo, "observer", obs_buf, sizeof(obs_buf));
	star = Info_GetKey (userinfo, "*observer", star_buf, sizeof(star_buf));
	return (obs[0] && q_strcasecmp (obs, "off")) || (star[0] && q_strcasecmp (star, "off"));
}

/* The observer timer rings' gate (R_DrawItemTimers): observers and demos, no
 * intermission, no countdown before a match has started. A live client must
 * also be an observer by its own userinfo: cl.notobserver starts at 0 and is
 * only worked out from deathmatch prints, and the cam shows players far away. */
static qboolean SCR_PowcamAllowed (void)
{
	char mode[32];

	if (!(scr_powcam.value > 0) || !cl.worldmodel || cls.signon != SIGNONS)
		return false;
	if (!cls.demoplayback && (cl.notobserver || !SCR_PowcamSlotObserving (cl.realviewentity)))
		return false;
	if (cl.intermission || qeintermission || crxintermission)
		return false;
	if (!strcmp (Info_GetKey (cl.serverinfo, "playmode", mode, sizeof(mode)), "match") &&
		!cl.matchinp && cl.match_pause_time <= 0)
		return false;
	return true;
}

/* Picks a camera for maps the hub has no entry for: the most open spot looking
 * down at the item from one of 48 directions around it. */
static qboolean SCR_PowcamAutoCamera (const vec3_t item, vec3_t origin, vec3_t angles)
{
	static const float elevations[] = {30, 45, 15};
	static const float weights[] = {1.0f, 0.95f, 0.85f};
	vec3_t focus;
	float best = 0;
	int e, k;

	VectorCopy (item, focus);
	focus[2] += 28;	// the item model floats about this far above its floor
	if (Mod_PointInLeaf (focus, cl.worldmodel)->contents == CONTENTS_SOLID)
		return false;

	for (e = 0; e < (int)countof(elevations); e++)
	{
		for (k = 0; k < 16; k++)
		{
			float yaw = k * 22.5f;
			float cp = cosf ((float)DEG2RAD(elevations[e]));
			vec3_t dir, end, impact, pos;
			float dist, score;
			int contents;

			dir[0] = cp * cosf ((float)DEG2RAD(yaw));
			dir[1] = cp * sinf ((float)DEG2RAD(yaw));
			dir[2] = sinf ((float)DEG2RAD(elevations[e]));
			VectorMA (focus, 192, dir, end);
			TraceLine (focus, end, 0, impact);
			VectorSubtract (impact, focus, end);
			// Pull 8 units back from any wall along dir (pushoff in TraceLine divides
			// by the wall normal dot product and can jump behind focus on grazing hits).
			dist = q_min (DotProduct (end, dir) - 8.0f, 160.0f);
			if (dist < 24)
				continue;
			VectorMA (focus, dist, dir, pos);
			contents = Mod_PointInLeaf (pos, cl.worldmodel)->contents;
			if (contents == CONTENTS_SOLID || contents == CONTENTS_SKY)
				continue;
			score = dist * weights[e];
			if (dist < 48)
				score *= 0.25f;	// cramped: only if nothing better exists
			if (score > best)
			{
				best = score;
				VectorCopy (pos, origin);
				angles[PITCH] = elevations[e];	// looking back down at the item
				angles[YAW] = anglemod (yaw + 180);
				angles[ROLL] = 0;
			}
		}
	}
	return best > 0;
}

// Hard-coded positions assume the original map geometry and item location.
static qboolean SCR_PowcamSpotVisible (const powcam_spot_t *spot, const vec3_t item)
{
	vec3_t focus, origin, impact, delta;
	int contents;

	VectorCopy (item, focus);
	focus[2] += 28;
	VectorCopy (spot->origin, origin);
	contents = Mod_PointInLeaf (origin, cl.worldmodel)->contents;
	if (contents == CONTENTS_SOLID || contents == CONTENTS_SKY ||
		Mod_PointInLeaf (focus, cl.worldmodel)->contents == CONTENTS_SOLID)
		return false;

	TraceLine (focus, origin, 0, impact);
	VectorSubtract (impact, origin, delta);
	return DotProduct (delta, delta) < 1;
}

static qboolean SCR_PowcamFindCamera (const vec3_t item, powcam_type_t type, powcam_camera_t *camera)
{
	int i;

	memset (camera, 0, sizeof(*camera));
	camera->world = cl.worldmodel;
	VectorCopy (item, camera->item);

	for (i = 0; i < (int)countof(powcam_spots); i++)
	{
		const powcam_spot_t *spot = &powcam_spots[i];
		if (q_strcasecmp (spot->map, cl.mapname) || spot->type != type)
			continue;
		if (fabsf (spot->item[0] - item[0]) > 32 || fabsf (spot->item[1] - item[1]) > 32 ||
			fabsf (spot->item[2] - item[2]) > 96 || !SCR_PowcamSpotVisible (spot, item))
			continue;
		VectorCopy (spot->origin, camera->origin);
		VectorCopy (spot->angles, camera->angles);
		camera->ok = camera->handplaced = true;
		return true;
	}

	for (i = 0; i < (int)countof(powcam_autocams); i++)
	{
		powcam_camera_t *cached = &powcam_autocams[i];
		if (cached->world == cl.worldmodel && VectorCompare (cached->item, item))
		{
			*camera = *cached;
			return camera->ok;
		}
	}
	camera->ok = SCR_PowcamAutoCamera (item, camera->origin, camera->angles);
	powcam_autocams[powcam_autocam_next] = *camera;
	powcam_autocam_next = (powcam_autocam_next + 1) % (int)countof(powcam_autocams);
	return camera->ok;
}

static struct itemtimer_s *SCR_PowcamLiveTimer (void)
{
	struct itemtimer_s *timer;
	for (timer = cl.itemtimers; timer; timer = timer->next)
		if (timer == powcam.timer && timer->entnum == powcam.entnum && VectorCompare (timer->origin, powcam.item) &&
			SCR_PowcamTimerType (timer) == powcam.type)
			return timer;
	return NULL;
}

// An expired //it stays in the list until the next pickup. If that update
// never comes, only keep watching a spawn backed by a current item entity.
static qboolean SCR_PowcamSpawnPresent (const struct itemtimer_s *timer, powcam_type_t type)
{
	const entity_t *ent;
	vec3_t delta;

	if (!cl.entities || timer->entnum <= cl.maxclients || timer->entnum >= cl.num_entities)
		return false;
	ent = &cl.entities[timer->entnum];
	if (!ent->model || ent->msgtime != cl.mtime[0] ||
		strcmp (ent->model->name, type == POWCAM_QUAD ? "progs/quaddama.mdl" : "progs/invulner.mdl"))
		return false;
	VectorSubtract (ent->origin, timer->origin, delta);
	return DotProduct (delta, delta) < 64 * 64;
}

// hub PowcamSelectNext: the earliest respawn, pent on a tie.
static void SCR_PowcamSelectNext (void)
{
	struct itemtimer_s *timer, *best = NULL;
	powcam_type_t best_type = POWCAM_NOTYPE;
	powcam_camera_t camera;

	for (timer = cl.itemtimers; timer; timer = timer->next)
	{
		powcam_type_t type = SCR_PowcamTimerType (timer);
		if (!type || (cl.time >= timer->end + POWCAM_SPAWN_GRACE && !SCR_PowcamSpawnPresent (timer, type)))
			continue;
		if (!best || timer->end < best->end || (type == POWCAM_PENT && timer->end == best->end))
		{
			powcam_camera_t candidate;

			if (timer == powcam.timer && timer->entnum == powcam.entnum &&
				type == powcam.type && VectorCompare (timer->origin, powcam.item) && powcam.camera.ok)
				candidate = powcam.camera;
			else if (!SCR_PowcamFindCamera (timer->origin, type, &candidate))
				continue; // a bad camera must not block another powerup
			best = timer;
			best_type = type;
			camera = candidate;
		}
	}
	if (!best)
	{
		SCR_PowcamReset ();
		return;
	}

	if (best != powcam.timer || !POWCAM_SAME_PICKUP (powcam.pickup, best->start) ||
		best->entnum != powcam.entnum || best_type != powcam.type || !VectorCompare (best->origin, powcam.item))
	{
		SCR_PowcamReset ();
		powcam.timer = best;
		powcam.entnum = best->entnum;
		VectorCopy (best->origin, powcam.item);
		powcam.type = best_type;
		powcam.camera = camera;
		powcam.pickup = best->start;
		powcam.intro = SCR_PowcamCvar (&scr_powcam_intro, 0, 600, 5);
		powcam.outro = SCR_PowcamCvar (&scr_powcam_outro, 0, 600, 3.5f);
	}
	powcam.start = q_max (best->end - powcam.intro, cl.time);	// a spawn that's already up slides in now
	powcam.start_transition = powcam.start + POWCAM_TRANSITION;
	powcam.end = powcam.end_transition = POWCAM_NONE;
}

static void SCR_PowcamFindHolder (struct itemtimer_s *timer)
{
	int i, items = powcam.type == POWCAM_QUAD ? IT_QUAD : IT_INVULNERABILITY;
	int effect = powcam.type == POWCAM_QUAD ? EF_BLUE : EF_RED;
	float best = 192 * 192;
	int found = -1;

	if (powcam.holder[0] || cl.time > powcam.holder_until)
		return;

	for (i = 0; i < cl.maxclients; i++)
	{
		scoreboard_t *s = &cl.scores[i];
		const float *where = NULL;
		vec3_t delta;
		float dist;

		if (!s->name[0])
			continue;
		if (s->tinfo.time > cl.time && (s->tinfo.items & items))
			where = s->tinfo.origin;
		else if (i + 1 < cl.num_entities)
		{
			entity_t *ent = &cl.entities[i + 1];
			if (ent->model && ent->msgtime == cl.mtime[0] && (ent->effects & effect))
				where = ent->origin;
		}
		if (!where)
			continue;
		VectorSubtract (where, timer->origin, delta);
		dist = DotProduct (delta, delta);
		if (dist < best)
		{
			best = dist;
			found = i;
		}
	}
	if (found >= 0)
		SCR_DuelDisplayName (&cl.scores[found], powcam.holder, sizeof(powcam.holder));
}

// Returns the live timer when the cam should be on screen this frame.
static struct itemtimer_s *SCR_PowcamUpdate (void)
{
	struct itemtimer_s *timer;
	double delta = cl.time - powcam.last_update;

	// Pauses push the item timers back (CL_UpdateItemTimers); move the window with them.
	// cl.time also steps back a little on its own: CL_LerpPoint lets it run 1% past
	// the newest snapshot, then pulls it back, so a fast live client sees tiny
	// negative steps. Only a demo going backwards is a rewind; then reschedule.
	if (delta < 0)
	{
		if (cls.demoplayback && (delta <= -POWCAM_REWIND || cls.demospeed < 0))
			SCR_PowcamReset ();
	}
	else if (delta > 0 && powcam.was_paused && powcam.timer)
	{
		powcam.start += delta;
		powcam.start_transition += delta;
		powcam.pickup += delta;
		if (powcam.last_seen)
			powcam.last_seen += delta;
		if (powcam.end < POWCAM_NONE)
		{
			powcam.end += delta;
			powcam.end_transition += delta;
		}
		if (powcam.holder_until > 0)
			powcam.holder_until += delta;
	}
	powcam.last_update = cl.time;
	powcam.was_paused = cl.paused || cl.match_pause_time > 0;

	if (!cl.itemtimers || !SCR_PowcamAllowed ())
	{
		SCR_PowcamReset ();
		return NULL;
	}
	if (powcam.world != cl.worldmodel)
	{
		powcam.world = cl.worldmodel;
		SCR_PowcamReset ();
	}

	timer = SCR_PowcamLiveTimer ();
	if (timer && powcam.end >= POWCAM_NONE && cl.time >= timer->end)
	{
		if (SCR_PowcamSpawnPresent (timer, powcam.type))
			powcam.last_seen = cl.time;
		else if (cl.time >= timer->end + POWCAM_SPAWN_GRACE && cl.time - powcam.last_seen >= 0.25)
			timer = NULL;	// no pickup update and no item: let another spawn take over
	}
	// A corrected timer can start just before the window we opened. It
	// belongs to a new countdown, not an outro or the old open window.
	if (timer && (cl.time >= powcam.end ||
		(timer->start < powcam.start && !POWCAM_SAME_PICKUP (timer->start, powcam.pickup))))
		timer = NULL;
	if (!timer || cl.time < powcam.start)
	{
		SCR_PowcamSelectNext ();
		timer = SCR_PowcamLiveTimer ();
	}
	if (!timer || cl.time < powcam.start)
		return NULL;

	// A pickup after the window opened starts the outro.
	if (powcam.end >= POWCAM_NONE && timer->start >= powcam.start && !POWCAM_SAME_PICKUP (timer->start, powcam.pickup))
	{
		powcam.end = timer->start + powcam.outro;
		powcam.end_transition = powcam.end - POWCAM_TRANSITION;
		powcam.holder_until = timer->start + 1.0;
	}
	if (powcam.end < POWCAM_NONE)
		SCR_PowcamFindHolder (timer);
	return timer;
}

/*
==============================================================================

CAPTURE CAM -- woods #powcam

The powerup cam's view of a flag stand while an enemy flag is about to be
captured there. A steal gives no warning, but a capture does: CRMod publishes
each flag's state in the serverinfo ("red flag", "blue flag") and sends
observers every player's items (//tinfo), where a carrier holds a key bit.
The stand is wherever the flag itself sits while it is at base, so map entity
overrides need no special care, and a server that doesn't send the flag
(scr_powcam unknown to it) gets no cam instead of a view of an empty stand.

==============================================================================
*/

#define CAPCAM_NEAR		600.0f	// a carrier this close to the stand is always worth showing
#define CAPCAM_FAR		1600.0f	// ... and up to here when heading for it fast enough
#define CAPCAM_ETA		3.0f	// seconds to the stand at the current closing speed
#define CAPCAM_MINSPEED	200.0f	// closing speed that counts as heading for it
#define CAPCAM_HALFWAY	0.6f	// never beyond this share of the way between the stands
#define CAPCAM_TOUCH	200.0f	// a flag that goes home with its carrier this close was captured
#define CAPCAM_LINGER	2.0		// seconds a carrier may turn away before the cam gives up
#define CAPCAM_SETTLE	0.3		// seconds after "at base" before trusting the flag's position
#define CAPCAM_RESEND	20		// //tinfo only comes on a change, and in full this often
#define CAPCAM_SEEK		1.0		// a forward step this big is a demo seek or a long hitch

typedef enum
{
	CAPCAM_COMING,
	CAPCAM_CAPTURED,
	CAPCAM_LOST,		// the carrier died or dropped it
	CAPCAM_BLOCKED,		// the home flag was taken, so there is nothing to capture on
	CAPCAM_LEFT			// turned away, or we follow the carrier now
} capcam_state_t;

typedef struct
{
	qboolean known;
	int entnum;
	vec3_t stand;
	double home_since;	// 0 while the flag is away
	int carrier;		// scoreboard slot + 1 of whoever brings the other flag here
	float dist, closing;	// from the stand, and how fast that shrinks
	double sampled;
	float sampled_dist;
} capcam_side_t;

static struct
{
	capcam_side_t side[2];	// by home flag: 0 red, 1 blue
	double next_scan;

	qboolean active;
	int home, slot;
	capcam_state_t state;
	char name[MAX_SCOREBOARDNAME];
	powcam_camera_t camera;
	double start_transition, end_transition, end;
	double last_near, last_seen;

	double last_update;
	qboolean was_paused;
} capcam;

static void SCR_CapcamReset (void)
{
	memset (&capcam, 0, sizeof(capcam));
}

// Which team's flag this model is, or -1. Public CTF shows keys: silver is blue.
static int SCR_CapcamFlagTeam (const entity_t *ent)
{
	const char *name;

	if (!ent->model)
		return -1;
	name = ent->model->name;
	if (!strcmp (name, "progs/flag.mdl"))
		return ent->skinnum == 0 ? 0 : ent->skinnum == 1 ? 1 : -1;
	if (!strcmp (name, "progs/w_g_key.mdl") || !strcmp (name, "progs/m_g_key.mdl") || !strcmp (name, "progs/b_g_key.mdl"))
		return 0;
	if (!strcmp (name, "progs/w_s_key.mdl") || !strcmp (name, "progs/m_s_key.mdl") || !strcmp (name, "progs/b_s_key.mdl"))
		return 1;
	return -1;
}

static const char *SCR_CapcamFlagState (int team, char *buf, size_t size)
{
	return Info_GetKey (cl.serverinfo, team ? "blue flag" : "red flag", buf, size);
}

static void SCR_CapcamScanStands (void)
{
	int i, team;

	if (cl.time < capcam.next_scan && capcam.next_scan - cl.time <= 0.5)
		return;
	capcam.next_scan = cl.time + 0.5;

	for (i = cl.maxclients + 1; i < cl.num_entities; i++)
	{
		const entity_t *ent = &cl.entities[i];
		capcam_side_t *side;

		if (!ent->model || ent->msgtime != cl.mtime[0] || (team = SCR_CapcamFlagTeam (ent)) < 0)
			continue;
		side = &capcam.side[team];
		if (!side->home_since || cl.time - side->home_since < CAPCAM_SETTLE)
			continue;
		side->known = true;
		side->entnum = i;
		VectorCopy (ent->origin, side->stand);
	}
}

// The home flag really is on its stand, by the entity and not only the serverinfo.
static qboolean SCR_CapcamFlagHome (int team)
{
	const capcam_side_t *side = &capcam.side[team];
	const entity_t *ent;
	vec3_t delta;

	if (!side->known || !side->home_since || side->entnum >= cl.num_entities)
		return false;
	ent = &cl.entities[side->entnum];
	if (ent->msgtime != cl.mtime[0] || SCR_CapcamFlagTeam (ent) != team)
		return false;
	VectorSubtract (ent->origin, side->stand, delta);
	return DotProduct (delta, delta) < 64 * 64;
}

static qboolean SCR_CapcamCarries (int slot, int home)
{
	const scoreboard_t *s = &cl.scores[slot];
	// tinfo.time runs out while a carrier stands still, but nothing was lost
	return s->name[0] && s->tinfo.time > cl.time - CAPCAM_RESEND && (s->tinfo.items & (home ? IT_KEY2 : IT_KEY1));
}

// Finds who brings the other flag to this stand and how fast.
static void SCR_CapcamTrackCarrier (int home)
{
	capcam_side_t *side = &capcam.side[home];
	const float *where;
	vec3_t delta;
	double dt;
	int slot = side->carrier - 1;

	if (slot < 0 || slot >= cl.maxclients || !SCR_CapcamCarries (slot, home))
	{
		for (slot = 0; slot < cl.maxclients; slot++)
			if (SCR_CapcamCarries (slot, home))
				break;
		if (slot == cl.maxclients)
		{
			side->carrier = 0;
			return;
		}
		side->carrier = slot + 1;
		side->sampled = 0;
		side->closing = 0;
	}
	if (!side->known)
		return;

	where = cl.scores[slot].tinfo.origin;
	if (slot + 1 < cl.num_entities && cl.entities[slot + 1].model && cl.entities[slot + 1].msgtime == cl.mtime[0])
		where = cl.entities[slot + 1].origin;	// //tinfo only comes a few times a second
	VectorSubtract (where, side->stand, delta);
	side->dist = VectorLength (delta);

	dt = cl.time - side->sampled;
	if (!side->sampled || dt < 0 || dt > 1)
	{
		side->sampled = cl.time;
		side->sampled_dist = side->dist;
	}
	else if (dt >= 0.2)
	{
		float speed = (side->sampled_dist - side->dist) / (float)dt;
		speed = CLAMP(-1000.0f, speed, 1000.0f);	// a teleporter is not a speed
		side->closing += (speed - side->closing) * 0.5f;
		side->sampled = cl.time;
		side->sampled_dist = side->dist;
	}
}

static qboolean SCR_CapcamNear (int home)
{
	const capcam_side_t *side = &capcam.side[home], *other = &capcam.side[!home];
	vec3_t delta;

	if (!side->carrier || !side->known)
		return false;
	if (other->known)
	{
		VectorSubtract (side->stand, other->stand, delta);
		if (side->dist > CAPCAM_HALFWAY * VectorLength (delta))
			return false;
	}
	if (side->dist <= CAPCAM_NEAR)
		return true;
	return side->dist <= CAPCAM_FAR && side->closing >= CAPCAM_MINSPEED &&
		side->dist <= side->closing * CAPCAM_ETA;
}

// The main view already follows this player.
static qboolean SCR_CapcamFollowed (int slot)
{
	char mode[16], target[MAX_SCOREBOARDNAME], name[MAX_SCOREBOARDNAME];
	const char *userinfo;

	if (cl.viewentity == slot + 1)
		return true;
	if (cls.demoplayback && cl.demo_eyecam_target == slot + 1)
		return true;
	if (cl.realviewentity < 1 || cl.realviewentity > cl.maxclients)
		return false;
	// "observing" keeps the last target while flying free
	userinfo = CL_GetSafeUserinfoForClientSlot (cl.realviewentity - 1);
	Info_GetKey (userinfo, "observer", mode, sizeof(mode));
	if (strcmp (mode, "eyecam") && strcmp (mode, "chase"))
		return false;
	Info_GetKey (userinfo, "observing", target, sizeof(target));
	// the server pads names to 15 characters and appends a status ("Ready")
	q_strlcpy (name, cl.scores[slot].name, 16);
	TrimTrailingSpaces (name);
	target[15] = 0;
	TrimTrailingSpaces (target);
	return target[0] && !strcmp (target, name);
}

static void SCR_CapcamFinish (capcam_state_t state)
{
	float outro = state == CAPCAM_LEFT ? (float)POWCAM_TRANSITION : SCR_PowcamCvar (&scr_powcam_outro, 0, 600, 3.5f);
	capcam.state = state;
	capcam.end = cl.time + outro;
	capcam.end_transition = capcam.end - POWCAM_TRANSITION;
}

// powerup_up: the powerup cam is fully on screen underneath, so switch
// between the two views without sliding. Returns whether to draw this one.
static qboolean SCR_CapcamUpdate (qboolean powerup_up)
{
	char buf[16];
	double delta = cl.time - capcam.last_update;
	int team, home;

	if (cls.demoplayback && (delta <= -POWCAM_REWIND || cls.demospeed < 0))
		SCR_CapcamReset ();
	else if (delta > 0 && capcam.was_paused)
	{
		if (capcam.active)
		{
			capcam.start_transition += delta;
			capcam.last_near += delta;
			capcam.last_seen += delta;
			if (capcam.end < POWCAM_NONE)
			{
				capcam.end += delta;
				capcam.end_transition += delta;
			}
		}
	}
	else if (delta > CAPCAM_SEEK)
		SCR_CapcamReset ();	// whatever happened in between was not seen
	capcam.last_update = cl.time;
	capcam.was_paused = cl.paused || cl.match_pause_time > 0;

	// Played backwards, a run would look like a carrier leaving.
	if (!(scr_powcam.value >= 2) || (cls.demoplayback && cls.demospeed < 0) || !cl.entities || !cl.scores ||
		!SCR_PowcamAllowed () || !SCR_CapcamFlagState (0, buf, sizeof(buf))[0] || !SCR_CapcamFlagState (1, buf, sizeof(buf))[0])
	{
		SCR_CapcamReset ();
		return false;
	}

	for (team = 0; team < 2; team++)
	{
		capcam_side_t *side = &capcam.side[team];
		if (strcmp (SCR_CapcamFlagState (team, buf, sizeof(buf)), "at base"))
			side->home_since = 0;
		else if (!side->home_since)
			side->home_since = q_max (cl.time, 0.001);
	}
	SCR_CapcamScanStands ();
	for (home = 0; home < 2; home++)
		SCR_CapcamTrackCarrier (home);

	if (capcam.active && capcam.end >= POWCAM_NONE)
	{
		const char *state = SCR_CapcamFlagState (!capcam.home, buf, sizeof(buf));
		const capcam_side_t *side = &capcam.side[capcam.home];

		if (SCR_CapcamCarries (capcam.slot, capcam.home))
			capcam.last_seen = cl.time;
		if (SCR_CapcamNear (capcam.home))
			capcam.last_near = cl.time;

		// The serverinfo and the carrier's items arrive separately, so whichever
		// changes first decides; items alone must stay gone for a moment.
		if (!strcmp (state, "at base"))
			SCR_CapcamFinish (side->dist <= CAPCAM_TOUCH ? CAPCAM_CAPTURED : CAPCAM_LOST);
		else if (strcmp (state, "carried") || cl.time - capcam.last_seen > 0.5)
			SCR_CapcamFinish (CAPCAM_LOST);
		else if (!side->home_since)
			SCR_CapcamFinish (CAPCAM_BLOCKED);
		else if (cl.time - capcam.last_near > CAPCAM_LINGER || SCR_CapcamFollowed (capcam.slot))
			SCR_CapcamFinish (CAPCAM_LEFT);
	}

	// A new run replaces an old outro, except the one of a capture.
	if (!capcam.active || (capcam.end < POWCAM_NONE && capcam.state != CAPCAM_CAPTURED))
	{
		int best = -1;
		powcam_camera_t camera, best_camera;

		for (home = 0; home < 2; home++)
		{
			const capcam_side_t *side = &capcam.side[home];
			vec3_t floor;

			if (!SCR_CapcamNear (home) || !SCR_CapcamFlagHome (home) ||
				strcmp (SCR_CapcamFlagState (!home, buf, sizeof(buf)), "carried") ||
				SCR_CapcamFollowed (side->carrier - 1) ||
				(best >= 0 && side->dist >= capcam.side[best].dist))
				continue;
			VectorCopy (side->stand, floor);
			if (strcmp (cl.entities[side->entnum].model->name, "progs/flag.mdl"))
				floor[2] -= 24;	// keys hang above their floor, the flag stands on it
			if (!SCR_PowcamFindCamera (floor, POWCAM_FLAG, &camera))
				continue;
			best = home;
			best_camera = camera;
		}
		if (best >= 0)
		{
			qboolean cut = powerup_up || capcam.active;

			capcam.active = true;
			capcam.home = best;
			capcam.slot = capcam.side[best].carrier - 1;
			capcam.state = CAPCAM_COMING;
			SCR_DuelDisplayName (&cl.scores[capcam.slot], capcam.name, sizeof(capcam.name));
			capcam.camera = best_camera;
			capcam.start_transition = cut ? cl.time : cl.time + POWCAM_TRANSITION;
			capcam.end = capcam.end_transition = POWCAM_NONE;
			capcam.last_near = capcam.last_seen = cl.time;
		}
	}

	if (capcam.active && (cl.time >= capcam.end || (cl.time >= capcam.end_transition && powerup_up)))
		capcam.active = false;
	return capcam.active;
}

// Only the powerup being filmed keeps its completed ring after respawn.
const struct itemtimer_s *SCR_PowcamRingTimer (void)
{
	return capcam.active ? NULL : powcam.timer;
}

/*
==============
SCR_RenderPowcam -- woods #powcam

Draws the cam's 3D view on top of the finished main view. Call right after
V_RenderView; SCR_DrawPowcam adds the frame and caption in the 2D pass.
==============
*/
void SCR_RenderPowcam (void)
{
	extern qboolean scr_drawdialog;
	const powcam_camera_t *camera;
	double start_transition, end_transition, end;
	entity_t *extra[2], *player;
	vec3_t saved_angles[2];
	int numextra = 0, i;
	float size, width, height, margin, delta = 0, font, slide;
	vrect_t rect;
	qboolean drawn, powerup, capture;

	if (con_forcedup || scr_drawloading || scr_drawdialog || glwidth <= 0 || glheight <= 0)
		return;

	// Both keep their schedule; an imminent capture covers the powerup.
	powerup = SCR_PowcamUpdate () != NULL;
	capture = SCR_CapcamUpdate (powerup && cl.time >= powcam.start_transition && cl.time < powcam.end_transition);
	if (!powerup && !capture)
		return;
	camera = capture ? &capcam.camera : &powcam.camera;
	start_transition = capture ? capcam.start_transition : powcam.start_transition;
	end_transition = capture ? capcam.end_transition : powcam.end_transition;
	end = capture ? capcam.end : powcam.end;

	size = SCR_PowcamCvar (&scr_powcam_size, 0.1f, 0.5f, 0.25f);
	width = r_refdef.vrect.width * size;
	height = width * glheight / (float)glwidth;	// hub: the screen's own shape
	margin = width / 10.0f;
	font = 8.0f * CLAMP(1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);

	if (cl.time < start_transition)
		delta = SCR_PowcamEaseInExpo ((float)((start_transition - cl.time) / POWCAM_TRANSITION));
	else if (cl.time >= end_transition)
		delta = 1.0f - SCR_PowcamEaseInExpo ((float)((end - cl.time) / POWCAM_TRANSITION));
	slide = (height + margin + font) * CLAMP(0.0f, delta, 1.0f);	// up off the top of the view

	rect.x = (int)(r_refdef.vrect.x + r_refdef.vrect.width - margin - width);
	rect.y = (int)(r_refdef.vrect.y + margin - slide);
	rect.width = (int)width;
	rect.height = (int)height;
	if (rect.y + rect.height + font <= r_refdef.vrect.y)
		return;

	// The followed player is left out of the first-person entity list.
	if (cl.entities && cl.viewentity > 0 && cl.viewentity <= cl.maxclients && cl.viewentity < cl.num_entities)
		extra[numextra++] = &cl.entities[cl.viewentity];
	if (cl.entities && cls.demoplayback && cl_demo_eyecam.value && cl.demo_eyecam_target > 0 &&
		cl.demo_eyecam_target <= cl.maxclients && cl.demo_eyecam_target < cl.num_entities &&
		cl.demo_eyecam_target != cl.viewentity)
		extra[numextra++] = &cl.entities[cl.demo_eyecam_target];
	for (i = 0; i < numextra; )
	{
		player = extra[i];
		if (!player->model || player->msgtime != cl.mtime[0] || strcmp (player->model->name, "progs/player.mdl") ||
			(!cls.demoplayback && SCR_PowcamSlotObserving ((int)(player - cl.entities))))	// a free-flying observer, not a player
			extra[i] = extra[--numextra];
		else
		{
			VectorCopy (player->angles, saved_angles[i]);	// VectorCopy evaluates its target three times
			i++;
		}
	}

	drawn = R_RenderPowcamView (camera->origin, camera->angles, POWCAM_FOV, &rect, extra, numextra);

	for (i = 0; i < numextra; i++)	// the renderer flattens the view player's pitch per draw
		VectorCopy (saved_angles[i], extra[i]->angles);
	if (!drawn)	// too small, or nothing of it inside the view: no empty frame either
		return;

	powcam.drawn_frame = host_framecount;
	powcam.drawn_capture = capture;
	powcam.scene = rect;
	powcam.margin = margin;
	powcam.view_top = r_refdef.vrect.y;
	powcam.view_bottom = r_refdef.vrect.y + r_refdef.vrect.height;
}

// Move the clock, scores and flag status together, following the visible
// bottom of the sliding frame (including the caption) in window pixels.
int SCR_PowcamMatchOffset (void)
{
	float font, bottom;
	if (powcam.drawn_frame != host_framecount || !powcam.scene.height)
		return 0;
	font = 8.0f * CLAMP(1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
	bottom = powcam.scene.y + powcam.scene.height + powcam.margin / 4 + font;
	return (int)ceilf (q_min (bottom, powcam.view_bottom));
}

// One frame strip in window pixels, cut to the main view's vertical bounds like
// the 3D view itself (R_RenderPowcamView's scissor) while the cam slides in or out.
static void SCR_PowcamFill (float x, float y, float w, float h, const float rgba[4], float s, float top, float bottom)
{
	if (y < top)
	{
		h -= top - y;
		y = top;
	}
	if (y + h > bottom)
		h = bottom - y;
	if (w > 0 && h > 0)
		Draw_FillRoundedRGBA (x / s, y / s, w / s, h / s, rgba, false, 0, 0, 0);
}

static void SCR_PowcamFillRing (float x, float y, float w, float h, const vrect_t *hole, const float rgba[4], float s, float top, float bottom)
{
	float hx = (float)hole->x, hy = (float)hole->y, hw = (float)hole->width, hh = (float)hole->height;
	// four strips around the 3D view, which is already drawn
	SCR_PowcamFill (x, y, w, hy - y, rgba, s, top, bottom);
	SCR_PowcamFill (x, hy + hh, w, y + h - hy - hh, rgba, s, top, bottom);
	SCR_PowcamFill (x, hy, hx - x, hh, rgba, s, top, bottom);
	SCR_PowcamFill (hx + hw, hy, x + w - hx - hw, hh, rgba, s, top, bottom);
}

// Long names give way, so that what happened always fits.
static void SCR_CapcamCaption (char *text, size_t size, int maxchars)
{
	const char *what = capcam.state == CAPCAM_CAPTURED ? " captured!" :
		capcam.state == CAPCAM_LOST ? " lost the flag" : " capturing";
	int room;

	if (capcam.state == CAPCAM_BLOCKED)
	{
		q_snprintf (text, size, "%s flag taken", capcam.home ? "Blue" : "Red");
		return;
	}
	room = maxchars - (int)strlen (what);
	q_snprintf (text, size, "%.*s%s", CLAMP(0, room, MAX_SCOREBOARDNAME), capcam.name, what);
}

/*
==============
SCR_DrawPowcam -- woods #powcam

The cam's coloured frame and caption (hub PowcamRender's 2D part).
==============
*/
void SCR_DrawPowcam (void)
{
	static const float quad_bg[4] = {0.2f, 0.2f, 0.5f, 0.5f};
	static const float pent_bg[4] = {0.5f, 0.2f, 0.2f, 0.5f};
	static const float border[4] = {0, 0, 0, 0.4f};
	struct itemtimer_s *timer;
	const vrect_t *r = &powcam.scene;
	const char *item;
	qboolean blue;
	char text[64];
	float s, font, m, top, bottom, caption_y;
	int maxchars;
	plcolour_t grey;

	if (powcam.drawn_frame != host_framecount)
		return;
	timer = powcam.drawn_capture ? NULL : SCR_PowcamLiveTimer ();
	if (!timer && !powcam.drawn_capture)
		return;

	s = CLAMP(1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
	font = 8.0f * s;
	m = powcam.margin;
	top = (float)powcam.view_top;
	bottom = (float)powcam.view_bottom;
	item = powcam.type == POWCAM_QUAD ? "Quad" : "Pent";
	blue = powcam.drawn_capture ? capcam.home == 1 : powcam.type == POWCAM_QUAD;	// the capturing team's colour

	GL_SetCanvas (CANVAS_NETGRAPH);
	SCR_PowcamFillRing (r->x - m / 4, r->y - m / 4, r->width + m / 2, r->height + m / 2 + font, r,
		blue ? quad_bg : pent_bg, s, top, bottom);
	SCR_PowcamFillRing (r->x - m / 16, r->y - m / 16, r->width + m / 8, r->height + m / 8, r, border, s, top, bottom);

	maxchars = (int)(r->width / font);
	if (powcam.drawn_capture)
		SCR_CapcamCaption (text, sizeof(text), maxchars);
	else if (powcam.end >= POWCAM_NONE && cl.time < timer->end)
		q_snprintf (text, sizeof(text), "%s in %i sec", item, (int)q_min (ceil (timer->end - cl.time), 999.0));
	else if (powcam.end < POWCAM_NONE && powcam.holder[0])
		q_snprintf (text, sizeof(text), "%.*s's %s", q_max (0, maxchars - 7), powcam.holder, item);
	else if (powcam.end < POWCAM_NONE)
		q_snprintf (text, sizeof(text), "%s taken", item);
	else
		q_snprintf (text, sizeof(text), "%s spawned!", item);

	if (maxchars < (int)sizeof(text) && maxchars >= 0)
		text[maxchars] = 0;
	memset (&grey, 0, sizeof(grey));
	grey.type = 2;
	grey.rgb[0] = grey.rgb[1] = grey.rgb[2] = 178;	// hub caption colour 0.7
	caption_y = r->y + r->height + m / 8;
	if (caption_y >= top && caption_y + font <= bottom)	// no half caption clipped outside the view
		Draw_StringRGBA ((int)(r->x / s), (int)(caption_y / s), text, grey, 1);
}

static void SCR_Powcam_f (void)
{
	struct itemtimer_s *timer;
	qboolean enabled = scr_powcam.value > 0;

	Con_Printf ("powcam: %s", !enabled ? "off (scr_powcam 1 turns it on, 2 also shows ctf captures)" :
		scr_powcam.value >= 2 ? "on, with ctf captures" : "on");
	if (enabled && !SCR_PowcamAllowed ())
		Con_Printf (", waiting (observers and demos only, during a match)");
	else if (enabled && !cl.itemtimers)
		Con_Printf (", no item timers from the server yet");
	Con_Printf ("\n");

	if ((timer = SCR_PowcamLiveTimer ()))
	{
		Con_Printf ("  %s at %.0f %.0f %.0f, %s camera %.0f %.0f %.0f (%.0f %.0f %.0f)\n",
			powcam.type == POWCAM_QUAD ? "quad" : "pent",
			timer->origin[0], timer->origin[1], timer->origin[2],
			powcam.camera.handplaced ? "hand-placed" : "automatic",
			powcam.camera.origin[0], powcam.camera.origin[1], powcam.camera.origin[2],
			powcam.camera.angles[0], powcam.camera.angles[1], powcam.camera.angles[2]);
		if (powcam.start > cl.time)
			Con_Printf ("  shows in %.1f sec\n", powcam.start - cl.time);
	}
	for (timer = cl.itemtimers; timer; timer = timer->next)
	{
		powcam_type_t type = SCR_PowcamTimerType (timer);
		if (type)
			Con_Printf ("  timer %s #%i: %s %.1f sec\n", type == POWCAM_QUAD ? "quad" : "pent", timer->entnum,
				timer->end > cl.time ? "respawn in" : "up for", fabs (timer->end - cl.time));
	}
	if (scr_powcam.value >= 2)
	{
		int home;
		for (home = 0; home < 2; home++)
		{
			const capcam_side_t *side = &capcam.side[home];
			if (!side->known)
				continue;
			Con_Printf ("  %s stand at %.0f %.0f %.0f%s", home ? "blue" : "red",
				side->stand[0], side->stand[1], side->stand[2], side->home_since ? "" : ", flag away");
			if (side->carrier)
			{
				char name[MAX_SCOREBOARDNAME];
				SCR_DuelDisplayName (&cl.scores[side->carrier - 1], name, sizeof(name));
				Con_Printf (", %s %.0f units away closing at %.0f", name, side->dist, side->closing);
			}
			Con_Printf ("%s\n", capcam.active && capcam.home == home ? ", on screen" : "");
		}
	}
}

/*
==============================================================================

SCREEN SHOTS

==============================================================================
*/

static void SCR_ScreenShot_Usage (void)
{
	Con_Printf ("usage: screenshot <format> <quality>\n");
	Con_Printf ("   format must be \"png\" or \"tga\" or \"jpg\"\n");
	Con_Printf ("   quality must be 1-100\n");
	return;
}

#define SCR_SCREENSHOT_MAX_OUTSTANDING 2
/* queued pixel buffers, which their encoded output is then built from */
#define SCR_IMAGE_QUEUE_MAX_BYTES ((size_t)256 * 1024 * 1024)

typedef enum
{
	SCR_SCREENSHOT_PNG,
	SCR_SCREENSHOT_TGA,
	SCR_SCREENSHOT_JPG
} scr_screenshot_format_t;

/* Screenshots and clipboard-only image copies (woods #screenshotcopy) share
   one bounded worker queue.  The worker saves and encodes; publication to the
   clipboard happens back on the main thread. */
typedef struct scr_screenshot_job_s
{
	struct scr_screenshot_job_s *next;
	byte *pixels;
	int width;
	int height;
	int quality;
	scr_screenshot_format_t format;
	clipboard_pixels_t layout;
	size_t pixel_bytes;
	qboolean bottom_up;
	qboolean save;			/* false for clipboard-only jobs */
	qboolean ok;
	qboolean filtered;
	qboolean apply_gamma;
	byte gamma_table[3][256]; /* snapshot: video/gamma can change before encoding */
	uint64_t clipboard_request;	/* 0 when no clipboard copy is wanted */
	clipboard_image_t clipboard;
	char clipboard_error[128];
	char label[MAX_QPATH + 32];	/* clipboard-only success message */
	char error[128];
	char name[MAX_OSPATH];
	char path[MAX_OSPATH];
	char filtered_path[MAX_OSPATH];
} scr_screenshot_job_t;

static SDL_Thread *scr_screenshot_thread;
static SDL_Mutex *scr_screenshot_mutex;
static SDL_Condition *scr_screenshot_condition;
static scr_screenshot_job_t *scr_screenshot_pending_head;
static scr_screenshot_job_t *scr_screenshot_pending_tail;
static scr_screenshot_job_t *scr_screenshot_completed_head;
static scr_screenshot_job_t *scr_screenshot_completed_tail;
static int scr_screenshot_outstanding;
static size_t scr_screenshot_outstanding_bytes;
static qboolean scr_screenshot_shutdown;
static char scr_screenshot_last_stamp[24];
static unsigned int scr_screenshot_stamp_sequence;

/* Main-thread GL state only. Pending GPU copies share the worker's limits. */
typedef struct
{
	scr_screenshot_job_t *job;
	GLuint buffer;
	GLsync fence;
} scr_screenshot_readback_t;
static scr_screenshot_readback_t scr_screenshot_readbacks[SCR_SCREENSHOT_MAX_OUTSTANDING];
static int scr_screenshot_readback_count;
static size_t scr_screenshot_readback_bytes;

static qboolean SCR_ScreenshotWrite (scr_screenshot_job_t *job)
{
	byte	*png;
	size_t	png_size;

	switch (job->format)
	{
	case SCR_SCREENSHOT_PNG:
		if (!job->clipboard_request ||
			Clipboard_NativeImageFormat () != CLIPBOARD_IMAGE_PNG)
			return Image_WritePNG_OSPath (job->path, job->pixels, job->width,
				job->height, 24, false, job->error, sizeof(job->error));

		/* the file and the clipboard share one encoding */
		if (!Image_EncodePNGMemory (job->pixels, job->width, job->height, 24,
			false, &png, &png_size, job->error, sizeof(job->error)))
		{
			q_strlcpy (job->clipboard_error, job->error,
				sizeof(job->clipboard_error));
			return false;
		}
		job->clipboard.format = CLIPBOARD_IMAGE_PNG;
		job->clipboard.data = png;
		job->clipboard.size = png_size;
		job->clipboard.release = Image_FreePNGMemory;
		return Image_WriteEncoded_OSPath (job->path, png, png_size, job->error,
			sizeof(job->error));
	case SCR_SCREENSHOT_TGA:
		return Image_WriteTGA_OSPath (job->path, job->pixels, job->width,
			job->height, 24, false);
	case SCR_SCREENSHOT_JPG:
		return Image_WriteJPG_OSPath (job->path, job->pixels, job->width,
			job->height, 24, job->quality, false);
	default:
		return false;
	}
}

/* Worker side: save the file and prepare clipboard bytes.  The two outcomes
   are independent, and nothing here touches SDL video or the clipboard. */
static void SCR_ImageJobProcess (scr_screenshot_job_t *job)
{
	if (job->apply_gamma)
	{
		size_t i;
		for (i = 0; i < job->pixel_bytes; i += 3)
		{
			job->pixels[i] = job->gamma_table[0][job->pixels[i]];
			job->pixels[i + 1] = job->gamma_table[1][job->pixels[i + 1]];
			job->pixels[i + 2] = job->gamma_table[2][job->pixels[i + 2]];
		}
	}
	if (job->save)
		job->ok = SCR_ScreenshotWrite (job);
	if (job->clipboard_request && !job->clipboard.data && !job->clipboard_error[0])
		Clipboard_EncodeImage (job->pixels, job->width, job->height, job->layout,
			job->bottom_up, Clipboard_NativeImageFormat (), &job->clipboard,
			job->clipboard_error, sizeof(job->clipboard_error));
	free (job->pixels);
	job->pixels = NULL;
}

static int SCR_ScreenshotWorker (void *unused)
{
	(void)unused;

	for (;;)
	{
		scr_screenshot_job_t *job;

		SDL_LockMutex (scr_screenshot_mutex);
		while (!scr_screenshot_pending_head && !scr_screenshot_shutdown)
			SDL_WaitCondition (scr_screenshot_condition, scr_screenshot_mutex);
		if (!scr_screenshot_pending_head && scr_screenshot_shutdown)
		{
			SDL_UnlockMutex (scr_screenshot_mutex);
			break;
		}

		job = scr_screenshot_pending_head;
		scr_screenshot_pending_head = job->next;
		if (!scr_screenshot_pending_head)
			scr_screenshot_pending_tail = NULL;
		job->next = NULL;
		if (scr_screenshot_shutdown)
			job->clipboard_request = 0;	/* nothing is published while quitting */
		SDL_UnlockMutex (scr_screenshot_mutex);

		SCR_ImageJobProcess (job);

		SDL_LockMutex (scr_screenshot_mutex);
		if (scr_screenshot_completed_tail)
			scr_screenshot_completed_tail->next = job;
		else
			scr_screenshot_completed_head = job;
		scr_screenshot_completed_tail = job;
		SDL_UnlockMutex (scr_screenshot_mutex);
	}

	return 0;
}

static void SCR_ScreenshotInit (void)
{
	if (scr_screenshot_mutex)
		return;

	scr_screenshot_mutex = SDL_CreateMutex ();
	scr_screenshot_condition = SDL_CreateCondition ();
	if (!scr_screenshot_mutex || !scr_screenshot_condition)
		goto fail;

	scr_screenshot_shutdown = false;
	scr_screenshot_thread = SDL_CreateThread (SCR_ScreenshotWorker,
		"Screenshot", NULL);
	if (!scr_screenshot_thread)
		goto fail;
	return;

fail:
	Con_DPrintf ("Unable to start screenshot worker: %s\n", SDL_GetError ());
	if (scr_screenshot_condition)
		SDL_DestroyCondition (scr_screenshot_condition);
	if (scr_screenshot_mutex)
		SDL_DestroyMutex (scr_screenshot_mutex);
	scr_screenshot_condition = NULL;
	scr_screenshot_mutex = NULL;
	scr_screenshot_thread = NULL;
}

static void SCR_ScreenshotReport (scr_screenshot_job_t *job)
{
	if (job->ok)
	{
		Con_SafePrintf ("Wrote ");
		Con_LinkPrintf (job->path, "%s",
			job->filtered ? job->filtered_path : job->path);
		Con_SafePrintf ("\n");
	}
	else
		Con_SafePrintf ("SCR_ScreenShot_f: Couldn't create %s%s%s\n",
			job->name, job->error[0] ? ": " : "", job->error);
}

static void SCR_ScreenshotSound (void)
{
	S_NotificationSound_Copy ();
}

/* Main thread: report the file, then publish or release the clipboard copy. */
static void SCR_ImageJobFinish (scr_screenshot_job_t *job, qboolean publish)
{
	clipboard_publish_t result = CLIPBOARD_FAILED;

	if (job->save)
		SCR_ScreenshotReport (job);
	if (!job->clipboard_request)
		return;
	if (!publish)
	{
		Clipboard_ReleaseImage (&job->clipboard);
		return;
	}

	if (job->clipboard.data)
		result = Clipboard_PublishImage (job->clipboard_request, &job->clipboard,
			job->clipboard_error, sizeof(job->clipboard_error));

	if (result == CLIPBOARD_PUBLISHED)
	{
		if (job->label[0])
		{
			S_NotificationSound_Copy ();
			Con_SafePrintf ("copied %s\n", job->label);
		}
	}
	else if (result == CLIPBOARD_SUPERSEDED)
	{
		/* Con_DPrintf could force a nested SCR_UpdateScreen from here */
		if (developer.value)
			Con_SafePrintf ("Image copy skipped: the clipboard changed after it was requested\n");
	}
	else
		Con_SafePrintf ("%s clipboard copy failed%s%s\n",
			job->save ? "Screenshot" : "Image",
			job->clipboard_error[0] ? ": " : "", job->clipboard_error);
}

static void SCR_ScreenshotConsumeCompleted (void)
{
	scr_screenshot_job_t *jobs;
	scr_screenshot_job_t *job;
	int completed = 0;

	if (!scr_screenshot_mutex)
		return;

	SDL_LockMutex (scr_screenshot_mutex);
	jobs = scr_screenshot_completed_head;
	scr_screenshot_completed_head = NULL;
	scr_screenshot_completed_tail = NULL;
	for (job = jobs; job; job = job->next)
	{
		completed++;
		scr_screenshot_outstanding_bytes -= job->pixel_bytes;
	}
	scr_screenshot_outstanding -= completed;
	SDL_UnlockMutex (scr_screenshot_mutex);

	while (jobs)
	{
		job = jobs;
		jobs = jobs->next;
		SCR_ImageJobFinish (job, !scr_screenshot_shutdown);
		free (job);
	}
}

/* Room is bounded by jobs and by queued pixel bytes, but one job of any size
   may always queue on its own, so a large screenshot is never refused. */
static qboolean SCR_ScreenshotRoom (size_t pixel_bytes)
{
	size_t queued_bytes = scr_screenshot_outstanding_bytes + scr_screenshot_readback_bytes;
	return !scr_screenshot_shutdown &&
		scr_screenshot_outstanding + scr_screenshot_readback_count < SCR_SCREENSHOT_MAX_OUTSTANDING &&
		(!queued_bytes || (queued_bytes <= SCR_IMAGE_QUEUE_MAX_BYTES &&
			pixel_bytes <= SCR_IMAGE_QUEUE_MAX_BYTES - queued_bytes));
}

static qboolean SCR_ScreenshotCanQueue (size_t pixel_bytes)
{
	qboolean can_queue;

	if (!scr_screenshot_mutex || !scr_screenshot_thread)
		return true;

	SDL_LockMutex (scr_screenshot_mutex);
	can_queue = SCR_ScreenshotRoom (pixel_bytes);
	SDL_UnlockMutex (scr_screenshot_mutex);
	return can_queue;
}

qboolean SCR_ImageQueueHasRoom (size_t pixel_bytes)
{
	return pixel_bytes <= CLIPBOARD_MAX_IMAGE_BYTES &&
		SCR_ScreenshotCanQueue (pixel_bytes);
}

static qboolean SCR_ScreenshotQueue (scr_screenshot_job_t *job)
{
	if (!scr_screenshot_mutex || !scr_screenshot_thread)
		return false;

	SDL_LockMutex (scr_screenshot_mutex);
	if (!SCR_ScreenshotRoom (job->pixel_bytes))
	{
		SDL_UnlockMutex (scr_screenshot_mutex);
		return false;
	}
	scr_screenshot_outstanding_bytes += job->pixel_bytes;

	job->next = NULL;
	if (scr_screenshot_pending_tail)
		scr_screenshot_pending_tail->next = job;
	else
		scr_screenshot_pending_head = job;
	scr_screenshot_pending_tail = job;
	scr_screenshot_outstanding++;
	SDL_SignalCondition (scr_screenshot_condition);
	SDL_UnlockMutex (scr_screenshot_mutex);
	return true;
}

/* The CPU never maps a pending transfer during normal play. Only video restart
   and shutdown wait; both must preserve captures before destroying GL state. */
static void SCR_ScreenshotCollectReadbacks (qboolean wait)
{
	static qboolean collecting;
	if (collecting || !scr_screenshot_readback_count)
		return;
	collecting = true;
	if (wait)
		glFinish ();
	while (scr_screenshot_readback_count)
	{
		scr_screenshot_readback_t readback = scr_screenshot_readbacks[0];
		scr_screenshot_job_t *job = readback.job;
		GLenum status = GL_ClientWaitSyncFunc (readback.fence, 0, 0);
		GLint binding;
		void *pixels;
		qboolean ok = false;

		if (status == GL_TIMEOUT_EXPIRED && !wait)
			break;
		if (status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED)
		{
			job->pixels = (byte *)malloc (job->pixel_bytes);
			if (job->pixels)
			{
				glGetIntegerv (GL_PIXEL_PACK_BUFFER_BINDING, &binding);
				GL_BindBufferFunc (GL_PIXEL_PACK_BUFFER, readback.buffer);
				pixels = GL_MapBufferFunc (GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
				if (pixels)
				{
					memcpy (job->pixels, pixels, job->pixel_bytes);
					QMEM_DRIVER_OUTPUT (job->pixels, job->pixel_bytes);
					ok = GL_UnmapBufferFunc (GL_PIXEL_PACK_BUFFER);
				}
				GL_BindBufferFunc (GL_PIXEL_PACK_BUFFER, binding);
			}
		}
		GL_DeleteSyncFunc (readback.fence);
		GL_DeleteBuffersFunc (1, &readback.buffer);
		scr_screenshot_readback_count--;
		scr_screenshot_readback_bytes -= job->pixel_bytes;
		memmove (scr_screenshot_readbacks, scr_screenshot_readbacks + 1,
			scr_screenshot_readback_count * sizeof(scr_screenshot_readbacks[0]));
		if (!ok)
		{
			Con_SafePrintf ("Couldn't capture %s: GPU readback failed\n", job->name);
			free (job->pixels);
			free (job);
		}
		else if (!SCR_ScreenshotQueue (job))
		{
			SCR_ImageJobProcess (job);
			SCR_ImageJobFinish (job, !scr_screenshot_shutdown);
			free (job);
		}
	}
	collecting = false;
}

void SCR_ScreenshotShutdownGL (void)
{
	SCR_ScreenshotCollectReadbacks (true);
}

/* Capture this framebuffer now, but leave the transfer in GPU-owned memory
   until its fence signals. Restore GL state also on allocation/driver failure. */
static qboolean SCR_ScreenshotReadback (scr_screenshot_job_t *job)
{
	scr_screenshot_readback_t readback;
	GLint binding, alignment;
	GLenum error;

	if (!scr_screenshot_thread || !gl_pbo_able || !GL_FenceSyncFunc || !GL_ClientWaitSyncFunc ||
		!GL_DeleteSyncFunc || scr_screenshot_readback_count == SCR_SCREENSHOT_MAX_OUTSTANDING)
		return false;

	memset (&readback, 0, sizeof(readback));
	glGetIntegerv (GL_PIXEL_PACK_BUFFER_BINDING, &binding);
	glGetIntegerv (GL_PACK_ALIGNMENT, &alignment);
	while (glGetError () != GL_NO_ERROR) {}
	GL_GenBuffersFunc (1, &readback.buffer);
	GL_BindBufferFunc (GL_PIXEL_PACK_BUFFER, readback.buffer);
	GL_BufferDataFunc (GL_PIXEL_PACK_BUFFER, job->pixel_bytes, NULL, GL_STREAM_READ);
	error = glGetError ();
	if (error == GL_NO_ERROR && readback.buffer)
	{
		glPixelStorei (GL_PACK_ALIGNMENT, 1);
		GL_ReadScenePixels (glx, gly, job->width, job->height, GL_RGB,
			GL_UNSIGNED_BYTE, NULL);
		error = glGetError ();
		if (error == GL_NO_ERROR)
			readback.fence = GL_FenceSyncFunc (GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	}
	GL_BindBufferFunc (GL_PIXEL_PACK_BUFFER, binding);
	glPixelStorei (GL_PACK_ALIGNMENT, alignment);
	if (!readback.fence)
	{
		if (readback.buffer)
			GL_DeleteBuffersFunc (1, &readback.buffer);
		return false;
	}
	readback.job = job;
	scr_screenshot_readbacks[scr_screenshot_readback_count++] = readback;
	scr_screenshot_readback_bytes += job->pixel_bytes;
	glFlush (); /* make progress even while minimized or holding a loading plaque */
	return true;
}

void SCR_Shutdown (void)
{
	SCR_ScreenshotShutdownGL ();
	if (!scr_screenshot_mutex)
		return;

	SDL_LockMutex (scr_screenshot_mutex);
	scr_screenshot_shutdown = true;
	SDL_SignalCondition (scr_screenshot_condition);
	SDL_UnlockMutex (scr_screenshot_mutex);

	if (scr_screenshot_thread)
		SDL_WaitThread (scr_screenshot_thread, NULL);
	scr_screenshot_thread = NULL;
	SCR_ScreenshotConsumeCompleted ();

	SDL_DestroyCondition (scr_screenshot_condition);
	SDL_DestroyMutex (scr_screenshot_mutex);
	scr_screenshot_condition = NULL;
	scr_screenshot_mutex = NULL;
	scr_screenshot_pending_head = NULL;
	scr_screenshot_pending_tail = NULL;
	scr_screenshot_completed_head = NULL;
	scr_screenshot_completed_tail = NULL;
	scr_screenshot_outstanding = 0;
	scr_screenshot_outstanding_bytes = 0;
	scr_screenshot_last_stamp[0] = '\0';
	scr_screenshot_stamp_sequence = 0;
}

static qboolean SCR_ScreenshotBuildName (const char *stamp, const char *ext,
	char *name, size_t namesize, char *path, size_t pathsize)
{
	unsigned int sequence;

	if (strcmp (stamp, scr_screenshot_last_stamp))
	{
		q_strlcpy (scr_screenshot_last_stamp, stamp,
			sizeof(scr_screenshot_last_stamp));
		scr_screenshot_stamp_sequence = 1;
	}
	else if (scr_screenshot_stamp_sequence < 10000)
		scr_screenshot_stamp_sequence++;
	else
		return false;

	sequence = scr_screenshot_stamp_sequence;
	for (; sequence < 10000; sequence++)
	{
		int name_length;
		int path_length;

		if (cl.mapname[0] == '\0' || cls.state == ca_disconnected)
		{
			if (sequence == 1)
				name_length = q_snprintf (name, namesize,
					"screenshots/qssm_%s.%s", stamp, ext);
			else
				name_length = q_snprintf (name, namesize,
					"screenshots/qssm_%s_%u.%s", stamp, sequence, ext);
		}
		else
		{
			if (sequence == 1)
				name_length = q_snprintf (name, namesize,
					"screenshots/qssm_%s_%s.%s", cl.mapname, stamp, ext);
			else
				name_length = q_snprintf (name, namesize,
					"screenshots/qssm_%s_%s_%u.%s", cl.mapname, stamp,
					sequence, ext);
		}
		if (name_length < 0 || (size_t)name_length >= namesize)
			return false;

		path_length = q_snprintf (path, pathsize, "%s/%s", com_gamedir, name);
		if (path_length < 0 || (size_t)path_length >= pathsize)
			return false;
		if (Sys_FileType (path) == FS_ENT_NONE)
		{
			scr_screenshot_stamp_sequence = sequence;
			return true;
		}
	}

	return false;
}

/*
==================
SCR_ScreenShot_f -- johnfitz -- rewritten to use Image_WriteTGA
==================
*/
void SCR_ScreenShot_f (void)
{
	scr_screenshot_job_t *job;
	char	ext[4];
	char	checkname[MAX_OSPATH];
	int	quality;
	int	path_length;
	qboolean	blocked_sound;
	size_t	buffer_size;

	// woods added time for demo output // woods #screenshots
	char str[24];
	time_t systime = time(0);
	struct tm *local_time = localtime(&systime);

	SCR_ScreenshotCollectReadbacks (false);
	SCR_ScreenshotConsumeCompleted ();
	Q_strncpy (ext, "png", sizeof(ext));
	if (Cmd_Argc () >= 2)
	{
		const char *requested_ext = Cmd_Argv (1);

		if (!q_strcasecmp ("png", requested_ext) ||
			!q_strcasecmp ("tga", requested_ext) ||
			!q_strcasecmp ("jpg", requested_ext))
			Q_strncpy (ext, requested_ext, sizeof(ext));
		else
		{
			SCR_ScreenShot_Usage ();
			return;
		}
	}

	quality = 90;
	if (Cmd_Argc () >= 3)
		quality = Q_atoi (Cmd_Argv(2));
	if (quality < 1 || quality > 100)
	{
		SCR_ScreenShot_Usage ();
		return;
	}

	if (glwidth <= 0 || glheight <= 0 ||
		(size_t)glwidth > (size_t)PTRDIFF_MAX / (size_t)glheight / 3)
	{
		Con_Printf ("SCR_ScreenShot_f: Invalid screenshot dimensions\n");
		return;
	}
	buffer_size = (size_t)glwidth * (size_t)glheight * 3;
	if (!SCR_ScreenshotCanQueue (buffer_size))
	{
		Con_Printf ("Screenshot queue is busy; try again shortly.\n");
		return;
	}

	if (local_time)
		strftime(str, sizeof(str), "%m-%d-%Y-%H%M%S", local_time);
	else
		q_snprintf(str, sizeof(str), "unknown-%llu", (unsigned long long)SDL_GetTicks());

	path_length = q_snprintf(checkname, sizeof(checkname), "%s/screenshots",
		com_gamedir); // woods #screenshots
	if (path_length < 0 || (size_t)path_length >= sizeof(checkname))
	{
		Con_Printf ("SCR_ScreenShot_f: Screenshot path is too long\n");
		return;
	}
	Sys_mkdir(com_gamedir); //  woods create gamedir if not there #screenshots
	Sys_mkdir(checkname); //  woods create screenshots if not there #screenshots

	job = (scr_screenshot_job_t *)calloc (1, sizeof(*job));
	if (!job)
	{
		Con_Printf ("SCR_ScreenShot_f: Couldn't allocate memory\n");
		return;
	}

	if (!SCR_ScreenshotBuildName (str, ext, job->name, sizeof(job->name),
		job->path, sizeof(job->path)))
	{
		free (job);
		Con_Printf ("SCR_ScreenShot_f: Couldn't choose a screenshot filename\n");
		return;
	}
	job->width = glwidth;
	job->height = glheight;
	job->pixel_bytes = buffer_size;
	job->quality = quality;
	job->filtered = cl_contentfilter.value != 0;
	if (!q_strcasecmp (ext, "png"))
		job->format = SCR_SCREENSHOT_PNG;
	else if (!q_strcasecmp (ext, "tga"))
		job->format = SCR_SCREENSHOT_TGA;
	else
		job->format = SCR_SCREENSHOT_JPG;
	if (job->filtered)
	{
		path_length = q_snprintf (job->filtered_path,
			sizeof(job->filtered_path),
			"%s/screenshots/%s", COM_SkipPath(com_gamedir),
			COM_SkipPath(job->name));
		if (path_length < 0 ||
			(size_t)path_length >= sizeof(job->filtered_path))
			job->filtered = false;
	}

	job->layout = CLIPBOARD_PIXELS_RGB24;
	job->bottom_up = true;
	job->save = true;
	job->clipboard_request = Clipboard_BeginImageRequest ();
	job->apply_gamma = VID_Gamma_GetCaptureTable (job->gamma_table);

	if (SCR_ScreenshotReadback (job))
	{
		SCR_ScreenshotSound ();
		return;
	}

	job->pixels = (byte *)malloc (buffer_size);
	if (!job->pixels)
	{
		free (job);
		Con_Printf ("SCR_ScreenShot_f: Couldn't allocate memory\n");
		return;
	}
	blocked_sound = S_BlockSound ();
	glPixelStorei (GL_PACK_ALIGNMENT, 1);/* for widths that aren't a multiple of 4 */
	GL_ReadScenePixels (glx, gly, glwidth, glheight, GL_RGB, GL_UNSIGNED_BYTE,
		job->pixels);
	QMEM_DRIVER_OUTPUT (job->pixels, buffer_size);

	if (blocked_sound)
		S_UnblockSound ();
	SCR_ScreenshotSound ();

	if (SCR_ScreenshotQueue (job))
		return;

	/* Preserve screenshots if SDL threading is unavailable. */
	SCR_ImageJobProcess (job);
	SCR_ImageJobFinish (job, true);
	free (job);
}

/*
==================
SCR_CopyImageToClipboard

Takes ownership of malloc'ed pixels.  They are encoded on the image worker and
published once ready; label names the image in the success message.
==================
*/
qboolean SCR_CopyImageToClipboard (byte *pixels, int width, int height,
	clipboard_pixels_t layout, qboolean bottom_up, const char *label)
{
	scr_screenshot_job_t *job;

	size_t pixel_bytes = (size_t)width * (size_t)height *
		(layout == CLIPBOARD_PIXELS_BGRA32 ? 4 : 3);

	/* Reached from key handling inside the SDL event loop, so completed jobs
	   are left for SCR_UpdateScreen; publishing here would pump events. */
	if (!SCR_ImageQueueHasRoom (pixel_bytes))
	{
		free (pixels);
		Con_Printf ("Image queue is busy; try again shortly.\n");
		return false;
	}

	job = (scr_screenshot_job_t *)calloc (1, sizeof(*job));
	if (!job)
	{
		free (pixels);
		Con_Printf ("Image clipboard copy failed: out of memory\n");
		return false;
	}
	job->pixels = pixels;
	job->width = width;
	job->height = height;
	job->pixel_bytes = pixel_bytes;
	job->layout = layout;
	job->bottom_up = bottom_up;
	q_strlcpy (job->label, label ? label : "image", sizeof(job->label));
	job->clipboard_request = Clipboard_BeginImageRequest ();

	if (SCR_ScreenshotQueue (job))
		return true;

	SCR_ImageJobProcess (job);
	SCR_ImageJobFinish (job, true);
	free (job);
	return true;
}


//=============================================================================


/*
===============
SCR_BeginLoadingPlaque

================
*/
void SCR_BeginLoadingPlaque (void)
{
	S_StopAllSounds (true, false);

	if (cls.state != ca_connected)
		return;
	if (cls.signon != SIGNONS)
		return;

// redraw with no console and the loading plaque
	Con_ClearNotify ();
	scr_centertime_off = 0;
	scr_con_current = 0;

	scr_drawloading = true;
	Sbar_Changed ();
	SCR_UpdateScreen ();
	scr_drawloading = false;

	scr_disabled_for_loading = true;
	scr_disabled_time = realtime;
}

/*
===============
SCR_AbortLoadingPlaque -- woods

Releases the frozen screen for a load that failed.  Unlike SCR_EndLoadingPlaque
it leaves the notify lines alone, because these callers have already printed the
reason and would otherwise wipe it off the screen on their way out.
================
*/
void SCR_AbortLoadingPlaque (void)
{
	scr_disabled_for_loading = false;
	Mapshot_EndLoading ();
	VID_Gamma_Reapply ();
}

/*
===============
SCR_EndLoadingPlaque

================
*/
void SCR_EndLoadingPlaque (void)
{
	SCR_AbortLoadingPlaque ();
	Con_ClearNotify ();
}

//=============================================================================

const char	*scr_notifystring;
static scr_modalstyle_t scr_notifystyle = SCR_MODAL_PLAIN;
qboolean	scr_drawdialog;

static int SCR_NotifyLineVisibleLength(const char *start)
{
	int i;
	int visible_length = 0;

	for (i = 0; start[i] && start[i] != '\n' && i < 40; i++)
	{
		if (start[i] == '^' && i + 1 < 40 &&
			(start[i + 1] == 'm' || start[i + 1] == 'g' ||
			start[i + 1] == 'd'))
		{
			i++;
			continue;
		}
		if (start[i] == '^' && i + 1 < 40 &&
			start[i + 1] != 'm' && start[i + 1] != 'g' &&
			start[i + 1] != 'd')
		{
			continue;
		}
		visible_length++;
	}

	return visible_length;
}

static void SCR_DrawNotifyStringBox(int y)
{
	const char *start = scr_notifystring;
	int lines = 0;
	int max_visible = 0;
	int box_width;
	int box_x;

	while (*start)
	{
		int visible_length = SCR_NotifyLineVisibleLength(start);
		if (visible_length > max_visible)
			max_visible = visible_length;
		lines++;

		while (*start && *start != '\n')
			start++;
		if (*start == '\n')
			start++;
	}

	if (lines <= 0)
		return;

	box_width = max_visible + 4;
	if (box_width < 12)
		box_width = 12;
	if (box_width > 38)
		box_width = 38;
	if (box_width & 1)
		box_width++;
	box_x = (320 - (box_width + 2) * 8) / 2;
	if (box_x < 0)
		box_x = 0;

	/* One blank line of padding above and below the text. */
	M_DrawTextBox(box_x, y - 20, box_width, lines + 3);
}

static qboolean SCR_NotifyStringWantsBox(void)
{
	return scr_notifystring && scr_notifystyle == SCR_MODAL_BOXED;
}

void SCR_DrawNotifyString (void) // woods add ^m/^g support
{
	const char	*start;
	int		l;
	int		x, y;
	int mask = 0;
	int gold_digits = 0;

	GL_SetCanvas (CANVAS_MENU); //johnfitz

	start = scr_notifystring;

	y = 200 * 0.35; //johnfitz -- stretched overlays
	if (SCR_NotifyStringWantsBox())
		SCR_DrawNotifyStringBox(y);

	const plcolour_t white = CL_PLColours_Parse("0xffffff");

	while (*start)
	{
		// First pass: calculate visible length (excluding control sequences)
		int visible_length = 0;
		char glyphs[40];
		int glyph_count = 0;
		for (l = 0; l < 40; l++)
		{
			if (start[l] == '\n' || !start[l])
				break;

			// Skip inline style toggles when calculating length
			if (start[l] == '^' && l + 1 < 40 &&
				(start[l + 1] == 'm' || start[l + 1] == 'g' || start[l + 1] == 'd'))
			{
				l++;
				continue;
			}
			if (start[l] == '^' && l + 1 < 40 &&
				start[l + 1] != 'm' && start[l + 1] != 'g' && start[l + 1] != 'd')
			{
				continue;
			}
			visible_length++;
		}

		// Calculate starting x position based on visible length
		x = (320 - visible_length * 8) / 2;

		// Second pass: prepare the glyphs, retaining style state across lines.
		for (int j = 0; j < l;)
		{
			char c = start[j];

			if (c == '^' && j + 1 < l && start[j + 1] == 'm')
			{
				mask ^= 128;
				j += 2;
				continue;
			}
			if (c == '^' && j + 1 < l && start[j + 1] == 'd')
			{
				gold_digits = 0;
				j += 2;
				continue;
			}
			if (c == '^' && j + 1 < l && start[j + 1] == 'g')
			{
				gold_digits ^= 1;
				j += 2;
				continue;
			}
			int num = c;
			if (gold_digits && c >= '0' && c <= '9')
				num = c - 30;
			if (mask)
				num = (num & 127) | 128;
			else
				num &= 127;

			glyphs[glyph_count++] = (char)num;
			j++;
		}
		Draw_CharactersRGBA(x, y, glyphs, glyph_count, white, 1);

		y += 8;

		start += l;

		while (*start && *start != '\n')
			start++;

		if (*start == '\n')
			start++;
	}
}

/*
==================
SCR_ModalMessage

Displays a text string in the center of the screen and waits for a Y or N
keypress.
==================
*/
int SCR_ModalMessage (const char *text, float timeout) //johnfitz -- timeout
{
	return SCR_ModalMessageStyled (text, timeout, SCR_MODAL_PLAIN);
}

int SCR_ModalMessageStyled (const char *text, float timeout,
	scr_modalstyle_t style)
{
	double time1, time2; //johnfitz -- timeout
	int lastkey, lastchar;

	if (cls.state == ca_dedicated)
		return true;

	scr_notifystring = text;
	scr_notifystyle = style;

// draw a fresh screen
	scr_drawdialog = true;
	SCR_UpdateScreen ();
	scr_drawdialog = false;

	S_ClearBuffer ();		// so dma doesn't loop current sound

	time1 = Sys_DoubleTime () + timeout; //johnfitz -- timeout
	time2 = 0.0f; //johnfitz -- timeout

	Key_BeginInputGrab ();
	do
	{
		Sys_SendKeyEvents ();
		Key_GetGrabbedInput (&lastkey, &lastchar);
		Sys_Sleep (16);
		if (timeout) time2 = Sys_DoubleTime (); //johnfitz -- zero timeout means wait forever.
	} while (lastchar != 'y' && lastchar != 'Y' &&
		 lastchar != 'n' && lastchar != 'N' &&
		 lastchar != '`' &&
		 lastkey != K_ESCAPE &&
		 lastkey != K_ABUTTON &&
		 lastkey != K_BBUTTON &&
		 lastkey != K_MOUSE2 &&  // woods #mousemenu (iw)
		 lastkey != K_MOUSE4 &&
		 time2 <= time1);
	Key_EndInputGrab ();

//	SCR_UpdateScreen (); //johnfitz -- commented out

	//johnfitz -- timeout
	if (time2 > time1)
		return false;
	//johnfitz

	return (lastchar == 'y' || lastchar == 'Y' || lastkey == K_ABUTTON);
}

/*
==================
SCR_FadeDuration
==================
*/
static float SCR_FadeDuration (void)
{
	return CLAMP (0.0f, fabsf (scr_fade.value), SCR_FADE_MAX_SECONDS);
}

/*
==================
SCR_FadeSmoothStep
==================
*/
static float SCR_FadeSmoothStep (float t)
{
	t = CLAMP (0.0f, t, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

/*
==================
SCR_UpdateStartupFade

Draws a non-blocking fade-from-black from the first drawable startup frames.
The fade holds at black until host init completes so startup console flushes
do not appear before the fade begins.
The magnitude of scr_fade sets the duration in seconds; 0 disables the fade.
==================
*/
static void SCR_UpdateStartupFade (void)
{
	double now;
	float duration, t;

	if (scr_quitfade_running)
		return;
	if (cls.state == ca_dedicated || cls.timedemo || scr_skipupdate ||
		scr_disabled_for_loading || VID_IsMinimized())
		return;

	duration = SCR_FadeDuration ();

	if (!scr_startfade_checked)
	{
		scr_startfade_checked = true;
		if (duration <= 0.0f)
			return;

		scr_startfade_active = true;
		scr_startfade_start = host_initialized ? Sys_DoubleTime () : 0.0;
		scr_fade_alpha = 1.0f;
	}

	if (!scr_startfade_active)
		return;

	if (duration <= 0.0f)
	{
		scr_startfade_active = false;
		scr_fade_alpha = 0.0f;
		return;
	}

	if (!host_initialized)
	{
		scr_fade_alpha = 1.0f;
		return;
	}

	if (scr_startfade_start == 0.0)
		scr_startfade_start = Sys_DoubleTime ();

	now = Sys_DoubleTime ();
	t = (float)((now - scr_startfade_start) / duration);
	if (t >= 1.0f)
	{
		scr_startfade_active = false;
		scr_fade_alpha = 0.0f;
		return;
	}

	scr_fade_alpha = 1.0f - SCR_FadeSmoothStep (t);
}

/*
==================
SCR_QuitFade

Draws a short fade-to-black before the normal client shutdown path.
Negative scr_fade values enable this in addition to the startup fade.
==================
*/
void SCR_QuitFade (void)
{
	double	start, now;
	float	duration;

	if (scr_quitfade_running)
		return;
	if (scr_fade.value >= 0.0f)
		return;
	if (cls.state == ca_dedicated || cls.timedemo)
		return;
	if (!host_initialized || !scr_initialized || scr_skipupdate || scr_disabled_for_loading || VID_IsMinimized())
		return;

	duration = SCR_FadeDuration ();
	if (duration <= 0.0f)
		return;

	scr_quitfade_running = true;
	scr_startfade_active = false;
	start = Sys_DoubleTime ();

	for (;;)
	{
		float t;

		now = Sys_DoubleTime ();
		t = CLAMP (0.0f, (float)((now - start) / duration), 1.0f);
		scr_fade_alpha = SCR_FadeSmoothStep (t);
		S_SetMasterVolumeScale (1.0f - scr_fade_alpha);

		SCR_UpdateScreen ();
		S_ExtraUpdate ();
		Sys_SendKeyEvents ();

		if (t >= 1.0f)
			break;

		Sys_Sleep (SCR_QUIT_FADE_FRAME_MSEC);
	}

	scr_fade_alpha = 1.0f;
	// Host_Quit_f calls this immediately before Sys_Quit, so the mute is
	// intentionally not restored.
	S_SetMasterVolumeScale (0.0f);
	SCR_UpdateScreen ();
	S_ExtraUpdate ();
	scr_fade_alpha = 0.0f;
	scr_quitfade_running = false;
}

/*
=================
Scope Overlay — woods #scope
=================

A circular vignette for zoom, using the stencil buffer to darken the screen outside
the reticle. It features a smooth fade-in/out after 50% zoom, an adaptive anti-aliased ring
*/

static void DrawScopeFadeQuad (float alpha)
{
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	glColor4f(0.f, 0.f, 0.f, alpha);          // black with desired strength
	glBegin(GL_QUADS);
	glVertex2f(0.f, 0.f);
	glVertex2f(glwidth, 0.f);
	glVertex2f(glwidth, glheight);
	glVertex2f(0.f, glheight);
	glEnd();

	glColor4f(1.f, 1.f, 1.f, 1.f);            // restore white
}

static void DrawFilledCircle (float cx, float cy, float r, int segs)
{
	glBegin(GL_TRIANGLE_FAN);
	glVertex2f(cx, cy);           // centre
	for (int i = 0; i <= segs; ++i) {
		float a = (float)i / (float)segs * 2.f * (float)M_PI;
		glVertex2f(cx + cosf(a) * r, cy + sinf(a) * r);
	}
	glEnd();
}

static int Scope_SegmentsForRadius (float r)
{
	/* circumference ≈ 2πr  →  segment count ≈ circumference / 2.5  */
	int segs = (int)(2.f * M_PI * r / 2.5f);

	/* keep it sane */
	if (segs < 64)   segs = 64;     /* never less than before   */
	if (segs > 512)  segs = 512;    /* don't blow the CPU/GPU   */
	return segs;
}

static void DrawScopeRing (float cx, float cy, float r, float thick)
{
	int   segs = Scope_SegmentsForRadius(r);
	float r_in = r - thick;
	float r_out = r;

	glDisable(GL_TEXTURE_2D);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(0.f, 0.f, 0.f, 1.f);

	glBegin(GL_TRIANGLE_STRIP);
	for (int i = 0; i <= segs; ++i) {
		float a = (float)i / segs * 2.f * (float)M_PI;
		float ca = cosf(a), sa = sinf(a);

		glVertex2f(cx + ca * r_out, cy + sa * r_out);   /* outer edge */
		glVertex2f(cx + ca * r_in, cy + sa * r_in);   /* inner edge */
	}
	glEnd();
}


static void SCR_DrawScopeOverlay (void)
{
	float r_frac = CLAMP(scr_scoperadius.value, 0.05f, 0.49f);
	float radius = r_frac * q_min((float)glwidth, (float)glheight);
	float cx = 0.5f * (float)glwidth;
	float cy = 0.5f * (float)glheight;

	static float fade_alpha = 0.f;          /* carries over frame-to-frame */

	float z = CLAMP(cl.zoom, 0.f, 1.f);     /* 0 → 1, already eases in engine */

	/* progress: 0 until zoom > 0.5, then maps linearly 0 → 1 */
	float prog = (z > 0.5f) ? (z - 0.5f) * 2.0f : 0.0f;   /* multiply by 2 = (z-0.5)/(1-0.5) */

	/* final target opacity (keep your existing scr_scopealpha cap) */
	float target_alpha = scr_scopealpha.value * prog;

	/* smoothing – chases target based on scr_scopefadespeed */
	float k_unclamped = CLAMP(0.1f, scr_scopefadespeed.value, 80.f) * host_frametime; // Corrected order
	float k = CLAMP(0.0f, k_unclamped, 0.99f); // Corrected order
	fade_alpha += (target_alpha - fade_alpha) * k;

	if (fade_alpha <= 0.004f && target_alpha <= 0.004f)
		return;                             /* nothing to draw */

	if (!gl_stencilbits) { Con_Printf("No stencil buffer; scope fade disabled\n"); return; }

	GL_SetCanvas(CANVAS_DEFAULT);

	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT |
		GL_STENCIL_BUFFER_BIT | GL_DEPTH_BUFFER_BIT |
		GL_TEXTURE_BIT);

	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);

	/*── PASS 1 : write 1s inside the circle ─────────────────────────────*/
	glEnable(GL_STENCIL_TEST);
	glStencilMask(0xFF);
	glClear(GL_STENCIL_BUFFER_BIT);
	r_stencil_used_mask = ~0u;
	r_alias_stencil_dirty_mask = 0;

	glStencilFunc(GL_ALWAYS, 1, 0xFF);
	glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE);

	/* make sure every fragment makes it to the stencil buffer */
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_ALPHA_TEST);
	glDisable(GL_CULL_FACE);

	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	DrawFilledCircle(cx, cy, radius, Scope_SegmentsForRadius(radius)); // Use adaptive segments for stencil

	/*── PASS 2 : darken where stencil == 0 (outside the glass) ─────────*/
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glStencilMask(0x00);                 /* read-only */
	glStencilFunc(GL_EQUAL, 0, 0xFF);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);

	DrawScopeFadeQuad(fade_alpha); // Use fade_alpha here

	/*── PASS 3 : thin black ring (optional) ────────────────────────────*/
	glDisable(GL_STENCIL_TEST);
	// Draw the ring only when the fade effect is active and has reached its target opacity
	if (target_alpha > 0.01f && fabsf(target_alpha - fade_alpha) < 0.01f)
		DrawScopeRing(cx, cy, radius, 2.f);

	glPopAttrib();
}

//=============================================================================

//johnfitz -- deleted SCR_BringDownConsole

#define SHOWFIELDS_MAX_LABEL_CHARS 32
#define SHOWFIELDS_MAX_VALUE_CHARS 40

typedef struct
{
	float x;
	float y;
	double last_time;
	qboolean valid;
} scr_showfields_track_t;

static scr_showfields_track_t scr_showfields_tracks[MAX_EDICTS * 2];

void SCR_ClearShowFieldsTracks(void)
{
	memset(scr_showfields_tracks, 0, sizeof(scr_showfields_tracks));
}

static const char *SCR_GetEdictStringField(edict_t *ed, ddef_t *field)
{
	if (!field)
		return "";

	return PR_GetString(*(string_t *)((char *)&ed->v + field->ofs * 4));
}

static void SCR_GetEdictDebugBounds(edict_t *ed, vec3_t mins, vec3_t maxs)
{
	if ((ed->v.solid == SOLID_BSP || ed->v.solid == SOLID_EXT_BSPTRIGGER)
		&& (ed->v.angles[0] || ed->v.angles[1] || ed->v.angles[2])
		&& pr_checkextension.value)
	{
		VectorCopy(ed->v.absmin, mins);
		VectorCopy(ed->v.absmax, maxs);
		return;
	}

	if (VectorCompare(ed->v.mins, ed->v.maxs))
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

static void SCR_GetEdictDebugCenter(edict_t *ed, vec3_t center)
{
	vec3_t mins, maxs;

	SCR_GetEdictDebugBounds(ed, mins, maxs);
	VectorAverage(mins, maxs, center);
}

static void SCR_GetEdictDebugBottom(edict_t *ed, vec3_t bottom)
{
	vec3_t mins, maxs;

	SCR_GetEdictDebugBounds(ed, mins, maxs);
	bottom[0] = (mins[0] + maxs[0]) * 0.5f;
	bottom[1] = (mins[1] + maxs[1]) * 0.5f;
	bottom[2] = mins[2];
}

static qboolean SCR_ProjectDebugPoint(const vec3_t origin, float scale, float *x, float *y)
{
	vec3_t local;
	float dist;
	float cx, cy;
	float xproj, yproj;

	VectorSubtract(origin, r_refdef.vieworg, local);

	dist = DotProduct(local, vpn);
	if (dist <= 1.0f)
		return false;

	cx = r_refdef.vrect.x + r_refdef.vrect.width * 0.5f;
	cy = r_refdef.vrect.y + r_refdef.vrect.height * 0.5f;
	xproj = DotProduct(local, vright) / dist;
	yproj = DotProduct(local, vup) / dist;

	*x = (cx + (r_refdef.vrect.width * 0.5f) * xproj / tanf(DEG2RAD(r_refdef.fov_x) * 0.5f)) / scale;
	*y = (cy - (r_refdef.vrect.height * 0.5f) * yproj / tanf(DEG2RAD(r_refdef.fov_y) * 0.5f)) / scale;
	return true;
}

static void SCR_SetDebugLineColor(plcolour_t color, float alpha)
{
	byte *rgb = CL_PLColours_ToRGB(&color);
	glColor4f(rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f, alpha);
}

static void SCR_DrawDebugLine(float x1, float y1, float x2, float y2, plcolour_t color, float alpha)
{
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glLineWidth(1.5f);

	SCR_SetDebugLineColor(color, alpha);
	glBegin(GL_LINES);
	glVertex2f(x1, y1);
	glVertex2f(x2, y2);
	glEnd();

	glLineWidth(1.0f);
	glColor4f(1, 1, 1, 1);
	glDisable(GL_BLEND);
	glEnable(GL_ALPHA_TEST);
	glEnable(GL_TEXTURE_2D);
}

static void SCR_DrawRedConcharsString(int x, int y, const char *str)
{
	char tinted[1024];

	COM_TintString(str, tinted, sizeof(tinted));
	Draw_String(x, y, tinted);
}

static int SCR_CountWrappedLines(const char *text, int max_chars)
{
	int lines = 1;
	int col = 0;

	if (!text || !*text)
		return 1;

	while (*text)
	{
		if (*text == '\n')
		{
			lines++;
			col = 0;
			text++;
			continue;
		}

		if (col >= max_chars)
		{
			lines++;
			col = 0;
		}

		col++;
		text++;
	}

	return lines;
}

static int SCR_LongestWrappedLineChars(const char *text, int max_chars)
{
	int longest = 0;
	int col = 0;

	if (!text || !*text)
		return 0;

	while (*text)
	{
		if (*text == '\n')
		{
			longest = q_max(longest, col);
			col = 0;
			text++;
			continue;
		}

		if (col >= max_chars)
		{
			longest = q_max(longest, col);
			col = 0;
		}

		col++;
		text++;
	}

	return q_max(longest, col);
}

static const char *SCR_CopyWrappedLine(const char *src, char *dst, size_t dstsize, int max_chars)
{
	int len = 0;
	int col = 0;

	while (*src && *src != '\n' && col < max_chars && len + 1 < (int)dstsize)
	{
		dst[len++] = *src++;
		col++;
	}

	dst[len] = '\0';

	if (*src == '\n')
		src++;

	return src;
}

static void SCR_SmoothShowFieldsPosition(int entnum, float *x, float *y)
{
	scr_showfields_track_t *track;
	float alpha;

	if (entnum < 0 || entnum >= (int)countof(scr_showfields_tracks))
		return;

	track = &scr_showfields_tracks[entnum];
	if (!track->valid
		|| realtime - track->last_time > 0.25
		|| fabsf(*x - track->x) > 96.0f
		|| fabsf(*y - track->y) > 96.0f)
	{
		track->x = *x;
		track->y = *y;
		track->last_time = realtime;
		track->valid = true;
		return;
	}

	alpha = CLAMP(0.0f, (float)host_frametime * 10.0f, 1.0f);
	track->x += (*x - track->x) * alpha;
	track->y += (*y - track->y) * alpha;
	track->last_time = realtime;

	*x = track->x;
	*y = track->y;
}

static void SCR_DrawEdictInfo (void)
{
	extern edict_t *bbox_focus;
	extern float canvas_scaling;

	static qboolean colors_initialized = false;
	static plcolour_t focus_bg;
	static plcolour_t panel_bg;
	static plcolour_t outgoing_bg;
	static plcolour_t incoming_bg;
	static plcolour_t linked_bg;
	static plcolour_t outgoing_line;
	static plcolour_t incoming_line;
	static plcolour_t linked_line;

	qcvm_t *oldvm;
	ddef_t *classname_field;
	float scale;
	float vwidth, vheight;
	float focus_x = 0.0f, focus_y = 0.0f;
	qboolean focus_on_screen = false;
	char header[32];
	int e;
	int showfields_mode;
	plcolour_t text_fg;
	plcolour_t field_name_fg;

	showfields_mode = (int)r_showfields.value;
	if (showfields_mode < 0)
		showfields_mode = -showfields_mode;
	if (showfields_mode > 2)
		showfields_mode = 2;

	if (!showfields_mode || !sv.active)
		return;

	if (!colors_initialized)
	{
		focus_bg = CL_PLColours_Parse("0x000000");
		panel_bg = CL_PLColours_Parse("0x000000");
		outgoing_bg = CL_PLColours_Parse("0x000000");
		incoming_bg = CL_PLColours_Parse("0x000000");
		linked_bg = CL_PLColours_Parse("0x000000");
		outgoing_line = CL_PLColours_Parse("0x6db0ff");
		incoming_line = CL_PLColours_Parse("0xff7a7a");
		linked_line = CL_PLColours_Parse("0xd38cff");
		colors_initialized = true;
	}

	text_fg = Draw_GetConcharsCursorColorByIndex(0);
	field_name_fg = Draw_GetConcharsCursorColor();

	if (bbox_focus && bbox_focus->free)
		bbox_focus = NULL;
	if (!bbox_focus)
		return;

	GL_SetCanvas(CANVAS_AUTOID);
	scale = canvas_scaling;
	vwidth = glwidth / scale;
	vheight = glheight / scale;

	oldvm = qcvm;
	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(&sv.qcvm);

	if (!qcvm || !qcvm->progs)
	{
		PR_SwitchQCVM(NULL);
		PR_SwitchQCVM(oldvm);
		GL_Set2D();
		return;
	}

	classname_field = ED_FindField("classname");

	if (bbox_focus)
	{
		vec3_t center;
		SCR_GetEdictDebugCenter(bbox_focus, center);
		focus_on_screen = SCR_ProjectDebugPoint(center, scale, &focus_x, &focus_y);
		if (focus_on_screen)
			SCR_SmoothShowFieldsPosition(NUM_FOR_EDICT(bbox_focus), &focus_x, &focus_y);
	}

	for (e = 1; e < qcvm->num_edicts; e++)
	{
		edict_t *ed = EDICT_NUM(e);
		const char *ed_classname;
		vec3_t center;
		float x, y;
		int link_flags = 0;
		float sx, sy;
		int box_w, box_h;
		char label[SHOWFIELDS_MAX_LABEL_CHARS + 1];
		char link_lines[2][SHOWFIELDS_MAX_LABEL_CHARS + 1];
		char link_names[2][256];
		int num_link_lines = 0;
		int line_chars;
		int label_lines;
		int l;
		plcolour_t bg_color;

		if (ed->free)
			continue;

		if (bbox_focus && ed != bbox_focus)
			link_flags = ED_EntityLinks(bbox_focus, ed, ED_LINK_OUT | ED_LINK_IN);

		if (showfields_mode == 2 && ed == bbox_focus)
			continue;
		if (ed != bbox_focus && !link_flags)
			continue;

		SCR_GetEdictDebugCenter(ed, center);
		if (!SCR_ProjectDebugPoint(center, scale, &x, &y))
			continue;
		SCR_SmoothShowFieldsPosition(e, &x, &y);

		if (focus_on_screen && ed != bbox_focus)
		{
			if (link_flags == (ED_LINK_OUT | ED_LINK_IN))
				SCR_DrawDebugLine(focus_x, focus_y, x, y, linked_line, 0.95f);
			else if (link_flags & ED_LINK_OUT)
				SCR_DrawDebugLine(focus_x, focus_y, x, y, outgoing_line, 0.95f);
			else if (link_flags & ED_LINK_IN)
				SCR_DrawDebugLine(x, y, focus_x, focus_y, incoming_line, 0.95f);
		}

		/* Classless edicts (door trigger fields, spawned helpers) still get a box,
		   so their links are named; they just have no classname line. */
		ed_classname = SCR_GetEdictStringField(ed, classname_field);
		label_lines = *ed_classname ? 1 : 0;

		q_snprintf(label, sizeof(label), "%.*s", SHOWFIELDS_MAX_LABEL_CHARS, ed_classname);
		q_snprintf(header, sizeof(header), "EDICT %i", NUM_FOR_EDICT(ed));

		/* Name the fields behind each link, as edictlinks prints them:
		   "-> f" means the focus's f points here, "<- f" means our f points at the focus. */
		if (link_flags)
		{
			ED_EntityLinkNames(bbox_focus, ed, link_names[0], link_names[1], sizeof(link_names[0]));
			if (link_names[0][0])
				q_snprintf(link_lines[num_link_lines++], sizeof(link_lines[0]), "-> %s", link_names[0]);
			if (link_names[1][0])
				q_snprintf(link_lines[num_link_lines++], sizeof(link_lines[0]), "<- %s", link_names[1]);
		}

		line_chars = q_max((int)strlen(header), (int)strlen(label));
		for (l = 0; l < num_link_lines; l++)
			line_chars = q_max(line_chars, (int)strlen(link_lines[l]));
		box_w = line_chars * 8 + 16;
		box_h = 16 + (label_lines + num_link_lines) * 8;
		sx = x - box_w * 0.5f;
		sy = y - box_h * 0.5f;

		if (sx < 8.0f)
			sx = 8.0f;
		if (sy < 8.0f)
			sy = 8.0f;
		if (sx + box_w > vwidth - 8.0f)
			sx = vwidth - box_w - 8.0f;
		if (sy + box_h > vheight - 8.0f)
			sy = vheight - box_h - 8.0f;

		if (ed == bbox_focus)
			bg_color = focus_bg;
		else if (link_flags == (ED_LINK_OUT | ED_LINK_IN))
			bg_color = linked_bg;
		else if (link_flags & ED_LINK_OUT)
			bg_color = outgoing_bg;
		else
			bg_color = incoming_bg;

		Draw_Fill_Plus_Radius((int)sx, (int)sy, box_w, box_h, bg_color, 0.7f, true, DRAW_CORNERS_ALL, 5.0f);
		SCR_DrawRedConcharsString((int)(sx + (box_w - (int)strlen(header) * 8) * 0.5f), (int)sy + 4, header);
		if (label_lines)
			Draw_String((int)(sx + (box_w - (int)strlen(label) * 8) * 0.5f), (int)sy + 12, label);
		for (l = 0; l < num_link_lines; l++)
			Draw_StringRGBA((int)(sx + (box_w - (int)strlen(link_lines[l]) * 8) * 0.5f), (int)sy + 12 + (label_lines + l) * 8,
				link_lines[l], field_name_fg, 1.0f);
	}

	if (bbox_focus)
	{
		int i;
		int maxnamelen = 0;
		int maxvaluelen = 0;
		int total_lines = 0;
		int panel_margin = 8;
		int available_chars;
		int value_chars;
		int panel_w, panel_h;
		int panel_x, panel_y;
		int x_name, x_value;
		int max_y;
		float anchor_x, anchor_y;
		qboolean anchor_on_screen;
		qboolean truncated = false;
		char focus_label[SHOWFIELDS_MAX_LABEL_CHARS + 1];

		q_snprintf(header, sizeof(header), "EDICT %i", NUM_FOR_EDICT(bbox_focus));
		q_snprintf(focus_label, sizeof(focus_label), "%.*s", SHOWFIELDS_MAX_LABEL_CHARS, SCR_GetEdictStringField(bbox_focus, classname_field));

		for (i = 1; i < qcvm->progs->numfielddefs; i++)
		{
			ddef_t *d = &qcvm->fielddefs[i];
			const char *fname;

			if (d == classname_field)
				continue;
			if (!ED_IsRelevantField(bbox_focus, d))
				continue;

			fname = PR_GetString(d->s_name);
			maxnamelen = q_max(maxnamelen, (int)strlen(fname));
		}

		available_chars = (int)(vwidth / 8.0f) - 8;
		value_chars = CLAMP(14, available_chars - maxnamelen - 4, SHOWFIELDS_MAX_VALUE_CHARS);

		for (i = 1; i < qcvm->progs->numfielddefs; i++)
		{
			ddef_t *d = &qcvm->fielddefs[i];
			int wrapped_chars;

			if (d == classname_field)
				continue;
			if (!ED_IsRelevantField(bbox_focus, d))
				continue;

			total_lines += SCR_CountWrappedLines(ED_FieldValueString(bbox_focus, d), value_chars);
			wrapped_chars = SCR_LongestWrappedLineChars(ED_FieldValueString(bbox_focus, d), value_chars);
			maxvaluelen = q_max(maxvaluelen, wrapped_chars);
		}

		maxvaluelen = q_max(maxvaluelen, 3);
		panel_w = q_max((int)strlen(header), (int)strlen(focus_label)) * 8 + panel_margin * 2;
		panel_w = q_max(panel_w, (maxnamelen + maxvaluelen + 2) * 8 + panel_margin * 2);
		panel_w = q_min(panel_w, (int)vwidth - 16);
		panel_h = (2 + total_lines) * 8 + panel_margin * 2;
		panel_h = q_min(panel_h, (int)vheight - 16);

		if (showfields_mode == 2)
		{
			vec3_t bottom;

			SCR_GetEdictDebugBottom(bbox_focus, bottom);
			anchor_on_screen = SCR_ProjectDebugPoint(bottom, scale, &anchor_x, &anchor_y);
			if (anchor_on_screen)
				SCR_SmoothShowFieldsPosition(NUM_FOR_EDICT(bbox_focus) + MAX_EDICTS, &anchor_x, &anchor_y);
			else
			{
				anchor_x = focus_x;
				anchor_y = focus_y;
				anchor_on_screen = focus_on_screen;
			}

			if (anchor_on_screen)
			{
				panel_x = (int)(anchor_x - panel_w * 0.5f);
				panel_y = (int)(anchor_y - panel_h - 8.0f);
			}
			else
			{
				panel_x = (int)vwidth - panel_w - 8;
				panel_y = (int)vheight - panel_h - 8;
			}
		}
		else
		{
			panel_x = (int)vwidth - panel_w - 8;
			panel_y = (int)vheight - panel_h - 8;
		}

		if (panel_x < 8)
			panel_x = 8;
		if (panel_y < 8)
			panel_y = 8;
		if (panel_x + panel_w > (int)vwidth - 8)
			panel_x = (int)vwidth - panel_w - 8;
		if (panel_y + panel_h > (int)vheight - 8)
			panel_y = (int)vheight - panel_h - 8;

		x_name = panel_x + panel_margin;
		x_value = x_name + (maxnamelen + 2) * 8;
		max_y = panel_y + panel_h - panel_margin - 8;

		Draw_Fill_Plus_Radius(panel_x, panel_y, panel_w, panel_h, panel_bg, 0.7f, true, DRAW_CORNERS_ALL, 6.0f);
		SCR_DrawRedConcharsString(x_name, panel_y + panel_margin, header);
		Draw_String(x_name, panel_y + panel_margin + 8, focus_label);

		panel_y += panel_margin + 24;
		for (i = 1; i < qcvm->progs->numfielddefs; i++)
		{
			ddef_t *d = &qcvm->fielddefs[i];
			const char *fname;
			const char *src;
			char linebuf[1024];
			qboolean first_line = true;

			if (d == classname_field)
				continue;
			if (!ED_IsRelevantField(bbox_focus, d))
				continue;
			if (panel_y > max_y)
			{
				truncated = true;
				break;
			}

			fname = PR_GetString(d->s_name);
			src = ED_FieldValueString(bbox_focus, d);

			while (1)
			{
				src = SCR_CopyWrappedLine(src, linebuf, sizeof(linebuf), value_chars);
				if (first_line)
				{
					Draw_StringRGBA(x_name + (maxnamelen - (int)strlen(fname)) * 8, panel_y, fname, field_name_fg, 1.0f);
					first_line = false;
				}

				Draw_StringRGBA(x_value, panel_y, linebuf, text_fg, 1.0f);
				panel_y += 8;

				if (!*src)
					break;
				if (panel_y > max_y)
				{
					truncated = true;
					break;
				}
			}

			if (truncated)
				break;
		}

		if (truncated)
			Draw_StringRGBA(x_value, max_y, "...", text_fg, 0.8f);
	}

	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(oldvm);
	GL_Set2D();
}


/*
==================
SCR_TileClear
johnfitz -- modified to use glwidth/glheight instead of vid.width/vid.height
	    also fixed the dimentions of right and top panels
	    also added scr_tileclear_updates
==================
*/
void SCR_TileClear (void)
{
	//ericw -- added check for glsl gamma. TODO: remove this ugly optimization?
	if (scr_tileclear_updates >= vid.numpages && !gl_clear.value && !(gl_glsl_gamma_able && vid_gamma.value != 1))
		return;
	scr_tileclear_updates++;

	if (r_refdef.vrect.x > 0)
	{
		// left
		Draw_TileClear (0,
						0,
						r_refdef.vrect.x,
						glheight - sb_lines);
		// right
		Draw_TileClear (r_refdef.vrect.x + r_refdef.vrect.width,
						0,
						glwidth - r_refdef.vrect.x - r_refdef.vrect.width,
						glheight - sb_lines);
	}

	if (r_refdef.vrect.y > 0)
	{
		// top
		Draw_TileClear (r_refdef.vrect.x,
						0,
						r_refdef.vrect.width,
						r_refdef.vrect.y);
		// bottom
		Draw_TileClear (r_refdef.vrect.x,
						r_refdef.vrect.y + r_refdef.vrect.height,
						r_refdef.vrect.width,
						glheight - r_refdef.vrect.y - r_refdef.vrect.height - sb_lines);
	}
}

#define SLIDER_RANGE 10

static void SCR_DrawVolumeSlider (void)
{
	int x, y;
	int i;
	int lines;
	int min_y, max_y;
	int text_x;
	int text_chars;
	int panel_x, panel_y, panel_w, panel_h;
	float range;
	float value;
	char buffer[6];
	static qboolean panel_color_initialized = false;
	static plcolour_t panel_color;

	if (!panel_color_initialized)
	{
		panel_color = CL_PLColours_Parse("0x000000");
		panel_color_initialized = true;
	}

	GL_SetCanvas (CANVAS_CONSOLE);
	glColor4f (1.0f, 1.0f, 1.0f, 1.0f);

	/* anchor in top-left console space so it tracks scr_conscale */
	x = 20;
	y = vid.conheight + 8;
	panel_h = 16;

	/* keep the widget below the console if there is room */
	lines = vid.conheight - (int)(scr_con_current * vid.conheight / glheight);
	if (scr_con_current > 0)
	{
		min_y = vid.conheight + 4;
		max_y = vid.conheight + lines - (panel_h - 4);
		if (max_y < min_y)
		{
			GL_SetCanvas (CANVAS_DEFAULT);
			return;
		}
		y = q_min (y, max_y);
	}

	range = CLAMP(0.0f, sfxvolume.value, 1.0f);
	value = 100.0f * range;

	q_snprintf(buffer, sizeof(buffer), "%.0f%%", value);
	text_x = x + (SLIDER_RANGE + 2) * 8;
	text_chars = (int)strlen(buffer);

	panel_x = x - 14;
	panel_y = y - 4;
	panel_w = (text_x + text_chars * 8 + 6) - panel_x;

	/* rounded translucent plate behind the volume indicator */
	Draw_Fill_Plus_Radius(panel_x, panel_y, panel_w, panel_h, panel_color, 0.45f, true, DRAW_CORNERS_ALL, 5.0f);

	Draw_Character(x - 8, y, 128);
	for (i = 0; i < SLIDER_RANGE; i++)
		Draw_Character(x + i * 8, y, 129);
	Draw_Character(x + i * 8, y, 130);
	Draw_Character(x + (int)((SLIDER_RANGE - 1) * range) * 8, y, 131);

	if (range <= 0.0f)
	{
		for (i = 0; buffer[i]; i++)
			buffer[i] += 128;
	}

	Draw_String(text_x, y, buffer);

	GL_SetCanvas (CANVAS_DEFAULT);
}

void SCR_ResetTitle (void)
{
	scr_title_pending = true;
}

static void SCR_DrawMapName (void)
{
	const char *title = cl.levelname[0] ? cl.levelname : cl.mapname;
	double elapsed;
	float scale, alpha;
	int len, x, y;

	if (cls.state != ca_connected || cls.signon != SIGNONS || !cl.worldmodel || !title[0])
		return;

	// Start at the first playable frame, including same-map restarts and saves.
	// Real time avoids stale server timestamps and demo time rewinds.
	if (scr_title_pending)
	{
		scr_title_start = realtime;
		scr_title_pending = false;
	}
	elapsed = realtime - scr_title_start;
	if (!scr_showtitle.value || elapsed < 0.0 || elapsed >= 3.0)
		return;

	alpha = elapsed <= 2.0 ? 1.0f : (float)(3.0 - elapsed);
	len = strlen (title);
	scale = CLAMP (1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
	// Leave one character of margin on each side, even for very long titles.
	scale = q_min (scale, (float)scr_vrect.width / ((len + 2) * 8));
	if (scale <= 0.0f)
		return;
	x = (scr_vrect.x + scr_vrect.width * 0.5f) / scale - len * 4;
	y = (scr_vrect.y + scr_vrect.height * 0.1f) / scale;
	GL_SetCanvas (CANVAS_DEFAULT);
	glPushMatrix ();
	glScalef (scale, scale, 1.0f);
	Draw_StringRGBA (x, y, title, CL_PLColours_Parse ("0xffffff"), alpha);
	glPopMatrix ();
}

/*
==================
SCR_UpdateScreen

This is called every frame, and can also be called explicitly to flush
text to the screen.

WARNING: be very careful calling this from elsewhere, because the refresh
needs almost the entire 256k of stack space!
==================
*/
void SCR_UpdateScreen (void)
{
	qboolean csqc_updateview = false;

	SCR_ScreenshotCollectReadbacks (false);
	SCR_ScreenshotConsumeCompleted ();
	Sbar_ScoreboardFrame ();
	vid.numpages = (gl_triplebuffer.value) ? 3 : 2;

	/* A local server's client signs on within a few frames, and drawing them
	 * only waits on the GL driver; hold the last frame as the loading plaque
	 * does. Host_LocalSignon stops holding after two seconds. */
	if (Host_LocalSignon ())
		return;

	if (scr_disabled_for_loading)
	{
		extern qboolean curl_download_active;	// cl_main.c #webdl

		/* woods #dlprogress -- a level load waiting on a download used to sit on
		   the frozen plaque frame with no sign of progress.  The console carries
		   the running download log, so let it paint while any transfer is in
		   flight - web or in-protocol, they all set download.active - and hold
		   the watchdog off meanwhile so a slow mirror can't print "load failed"
		   mid-download.  The plaque does not come back afterwards: the freeze
		   resumes on the console frame, so the rest of the load stays there. */
		if (cls.state == ca_connected && cls.signon != SIGNONS &&
			(cls.download.active || curl_download_active))
			scr_disabled_time = realtime;
		else if (realtime - scr_disabled_time > 60)
		{
			scr_disabled_for_loading = false;
			Con_Printf ("load failed.\n");
		}
		else
		{
			if (netdiag_wantframe) // woods #netgraph -- mark the plaque time as loading, not as one long frame
				NetDiag_Frame ();
			return;
		}
	}

	if (!scr_initialized || !con_initialized)
		return;				// not initialized yet

	VID_Gamma_Frame (); // macOS clobbers the hw ramp asynchronously after focus/restore events

	GL_BeginRendering (&glx, &gly, &glwidth, &glheight);

	FXAA_ApplySettings (); // snapshot AA settings before allocating or drawing targets
	GLSLGamma_BeginFrame (); // scene MSAA and gamma share the resolved color texture

	if (cl.worldmodel && cl.qcvm.worldmodel && cl.qcvm.extfuncs.CSQC_UpdateView)
	{
		float s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		csqc_updateview = true;
		SCR_SetUpToDrawConsole ();
		// Full CSQC may draw its UI before (or without) renderscene. Give it
		// the same 2D state as CSQC_DrawHud, including translucent primitives.
		GL_Set2D ();
		GL_SetCanvas (CANVAS_CSQC);
		glEnable (GL_BLEND);
		glDisable (GL_ALPHA_TEST);
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

		PR_SwitchQCVM(&cl.qcvm);

		PR_CSQC_SyncGlobals();
		if (qcvm->extglobals.view_angles)
			VectorCopy(cl.viewangles, qcvm->extglobals.view_angles);
		Sbar_SortFrags (false);

		pr_global_struct->time = qcvm->time;
		pr_global_struct->frametime = qcvm->frametime;
		G_FLOAT(OFS_PARM0) = glwidth/s;
		G_FLOAT(OFS_PARM1) = glheight/s;
		G_FLOAT(OFS_PARM2) = (key_dest != key_menu);

		if (FXAA_Enabled ()) // woods #fxaa
			FXAA_BeginFrame();
		R_SetSceneFBOCleared (false); // CSQC may draw 2D before calling renderscene
		PR_CSQC_BeginRenderFrame ();

		FRAMECAPTURE_BEGIN (FC_CSQC_DRAW);
		if (cls.signon == SIGNONS||!cl.qcvm.extfuncs.CSQC_UpdateViewLoading)
			PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_UpdateView);
		else
			PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_UpdateViewLoading);
		FRAMECAPTURE_END ();

		if (FXAA_Enabled ()) // woods #fxaa
			FXAA_EndFrame();

		PR_SwitchQCVM(NULL);

		// A QC clip belongs to this callback, not the engine overlays that follow.
		r_csqc_scissor_active = false;
		glDisable (GL_SCISSOR_TEST);
		GL_Set2D ();
	}
	else
	{
		//
		// determine size of refresh window
		//
		r_refdef.drawworld = true;
		if (vid.recalc_refdef)
			SCR_CalcRefdef ();

//
// do 3D refresh drawing, and then update the screen
//
		SCR_SetUpToDrawConsole ();

		if (FXAA_Enabled ()) // woods #fxaa begin FXAA frame for 3D rendering
			FXAA_BeginFrame();

		FRAMECAPTURE_BEGIN (FC_VIEW3D);
		V_RenderView ();
		SCR_RenderPowcam (); // woods #powcam
		FRAMECAPTURE_END ();

		if (FXAA_Enabled ()) // woods #fxaa end FXAA frame for 3D rendering
			FXAA_EndFrame();

		GL_Set2D ();

		//FIXME: only call this when needed
		SCR_TileClear ();

		if (!cl.intermission)
		{
			Sbar_Draw ();
			if (!scr_drawloading && !con_forcedup)
				SCR_DrawCrosshair (); //johnfitz
		}
	}

	Wheel_Draw ();

	SCR_PollPing (); // independent of which scoreboard or overlay draws this frame, intermission included

	if (scr_drawdialog) //new game confirm
	{
		if (con_forcedup)
			Draw_ConsoleBackground ();
		/* A boxed dialog raised from a menu keeps that menu visible behind it. */
		if (scr_notifystyle == SCR_MODAL_BOXED && key_dest == key_menu &&
			!cls.menu_qcvm.extfuncs.m_draw)
			M_Draw ();
		Draw_FadeScreen ();
		SCR_DrawNotifyString ();
	}
	else if (scr_drawloading) //loading
	{
		SCR_DrawLoading ();
	}
	else if (cl.intermission == 1 && key_dest == key_game) //end of level
	{
		if (!csqc_updateview || PR_CSQC_EngineHudRequested ())
			Sbar_IntermissionOverlay ();
		SCR_DrawDemoControls(); // woods (iw) #democontrols
	}
	else if (cl.intermission == 2 && key_dest == key_game) //end of episode
	{
		if (!csqc_updateview || PR_CSQC_EngineHudRequested ())
			Sbar_FinaleOverlay ();
		SCR_CheckDrawCenterString ();
		SCR_DrawDemoControls(); // woods (iw) #democontrols
	}
	else
	{
		/* Like FTE: once CSQC_UpdateView owns the view it owns the gameplay
		   HUD too. Keep system/diagnostic overlays (centerprint, FPS,
		   netgraph, devstats, demo controls, debug tools, console, menus).
		   A mod that asks renderscene for the engine sbar (VF_DRAWENGINESBAR)
		   wants the engine HUD, so it gets the match HUD with it, the way
		   FTE's plug_sbar lets a HUD plugin draw in the sbar's place. */
		qboolean engine_hud = !csqc_updateview || PR_CSQC_EngineHudRequested ();

		if (engine_hud)
		{
			SCR_DrawNet ();
			SCR_DrawTurtle ();
			SCR_DrawPause ();
			SCR_DrawPause2 (); // woods #showpaused
		}
		Pong_Update (); // woods #pong
		Pong_Draw (); // woods #pong
		SCR_CheckDrawCenterString ();
		SCR_DrawDevStats (); //johnfitz
		SCR_DrawFPS (); //johnfitz
		if (engine_hud)
			SCR_DrawClock (); //johnfitz
		SCR_DrawDemoControls(); // woods (iw) #democontrols
		if (engine_hud)
		{
			SCR_ShowPing (); // woods #scrping
			SCR_ShowPL (); // woods #scrpl
		}
		SCR_DrawNetGraph (); // woods #netgraph
		if (engine_hud)
		{
			SCR_DrawMatchClock (); // woods #matchhud
			SCR_DrawMatchScores (); // woods #matchhud
			SCR_ShowFlagStatus (); // woods #matchhud #flagstatus
			SCR_ShowObsFrags (); // woods #observerhud
			SCR_DrawSpeed (); // woods #speed
			SCR_DrawGrenadeTimer(); // woods #nadecount
			SCR_DrawMapName ();
			TP_DrawClosestLocText (); // woods #locext
			SCR_DrawObsTimers (); // woods #obstimers
			SCR_DrawPowcam (); // woods #powcam
			SCR_Mute (); // woods #usermute
			SCR_Observing (); // woods
		}
		else
			obs_frags_active = false; // full CSQC skips the list: no stale click target for IN_ObsFragsClick
		if (engine_hud)
			SCR_DrawMovementKeys (); // woods #movementkeys
		TexturePointer_Draw (); // woods #texturepointer
		if (engine_hud)
			SCR_DrawScopeOverlay (); // woods #scope
		SCR_DrawEdictInfo (); // woods #showfields
		SCR_HullDebug_DrawInfo ();
		SCR_DrawConsole ();
		if (realtime < scr_volume_display_time)
			SCR_DrawVolumeSlider ();
		M_Draw ();
		SCR_DrawSaving ();
	}

	/* Direct `map` loads disconnect before a classic loading plaque can be
	   painted.  Their precache progress still produces live console frames, so
	   draw the active target over those frames too. */
	if (!scr_drawloading && (int)cl_mapshots.value >= MAPSHOT_MODE_LOADING &&
		cls.signon != SIGNONS && Mapshot_LoadingMap())
		SCR_DrawLoadingMapshot();

	V_UpdateBlend (); //johnfitz -- V_UpdatePalette cleaned up and renamed
	SCR_UpdateStartupFade ();
	if (scr_fade_alpha > 0.0f)
		Draw_FadeScreen_Alpha (scr_fade_alpha);

	GLSLGamma_GammaCorrect ();

	GL_EndRendering ();

	if (netdiag_wantframe) // woods #netgraph -- frame interval is measured at presentation
		NetDiag_Frame ();
}

//============================================================================
//
// FXAA IMPLEMENTATION -- woods #fxaa
//
//============================================================================

// FXAA quality presets (copied from gl_vidsdl.c)
typedef struct {
    float subpix;
    float edge;
} fxaa_quality_t;

/* 0 = off, 1-3 = presets */
static const fxaa_quality_t fxaa_presets[4] = {
    /* off   */ {0.00f, 0.00f},
    /* low   */ {0.25f, 0.333f},
    /* medium*/ {0.40f, 0.166f},   /* ← old defaults */
    /* high  */ {0.75f, 0.063f}
};

// FXAA structures and variables
typedef struct {
    GLuint framebuffer;
    GLuint color_texture;
    GLuint depth_renderbuffer;
    const char *color_format_name;
    
    /* simple 5-tap shader (low / med) */
    GLuint program_simple;
    GLint u_tex_simple;
    GLint u_rcpFrame_simple;
    GLint u_subpix;
    GLint u_edge;
    
    /* FTE directional-search shader (high) */
    GLuint program_fte;
    GLint u_tex_fte;
    GLint u_rcpFrame_fte;
    
    int width, height;
    qboolean initialized;
    qboolean init_attempted;
    fxaa_quality_t current; // Current quality preset
} fxaa_t;

static fxaa_t fxaa;

typedef struct {
    GLenum internal_format;
    GLenum format;
    GLenum type;
    const char *name;
} fxaa_color_format_t;

static const fxaa_color_format_t fxaa_color_formats[] = {
    {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, "RGBA8"}
};

// FXAA function declarations
void FXAA_Init(void);
void FXAA_Shutdown(void);
static GLuint FXAA_CreateShader_Simple(void);
static GLuint FXAA_CreateShader_FTE(void);
static void FXAA_DeleteFramebuffer(void);
static int fxaa_frame_level;
static qboolean fxaa_frame_active;
static qboolean FXAA_AttemptFramebuffer(int width, int height, const fxaa_color_format_t *color_format, GLenum *status, GLenum *error);
static qboolean FXAA_CreateFramebuffer(int width, int height);
void FXAA_VidFxaaChanged(cvar_t *v);

/*
===============
FXAA_DeleteFramebuffer
===============
*/
static void FXAA_DeleteFramebuffer(void)
{
    if (fxaa.framebuffer) {
        GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO()); // may be called mid-frame on resize
        GL_DeleteFramebuffersFunc(1, &fxaa.framebuffer);
        fxaa.framebuffer = 0;
    }

    if (fxaa.color_texture) {
        glDeleteTextures(1, &fxaa.color_texture);
        fxaa.color_texture = 0;
        GL_ClearBindings();
    }

    if (fxaa.depth_renderbuffer) {
        GL_DeleteRenderbuffersFunc(1, &fxaa.depth_renderbuffer);
        fxaa.depth_renderbuffer = 0;
    }

    fxaa.width = fxaa.height = 0;
    fxaa.color_format_name = NULL;
}

/*
===============
FXAA_VidFxaaChanged
===============
*/
void FXAA_VidFxaaChanged(cvar_t *v)
{
    /* clamp to [0‥3] so "vid_fxaa 99" doesn't explode */
    int lvl = isfinite(v->value) ? (int)CLAMP(0, v->value, 3) : 0;
    if (lvl != v->value)
        Cvar_SetValueQuick(v, (float)lvl);

    if (lvl > 0 && vid_fsaa.value > 0)
    {
        Cvar_SetQuick(&vid_fsaa, "0");
        Con_SafePrintf("FXAA enabled: disabling MSAA (vid_fsaa)\n");
    }
    /* No GL work here: QC can change settings while a target is being drawn. */
}

qboolean FXAA_Enabled (void)
{
    return fxaa_frame_level > 0;
}

void FXAA_ApplySettings (void)
{
    /* Both values from a startup config retain the historical FXAA preference. */
    if (vid_fxaa.value > 0 && vid_fsaa.value > 0)
    {
        Cvar_SetQuick(&vid_fsaa, "0");
        Con_SafePrintf("FXAA enabled: disabling MSAA (vid_fsaa)\n");
    }
    fxaa_frame_level = isfinite(vid_fxaa.value) ? (int)CLAMP(0, vid_fxaa.value, 3) : 0;
    fxaa_frame_active = false;
    if (!fxaa_frame_level && fxaa.framebuffer)
        FXAA_DeleteFramebuffer();
    fxaa.current = fxaa_presets[fxaa_frame_level];
}

/*
===============
FXAA_CreateShader_Simple
===============
*/
static GLuint FXAA_CreateShader_Simple(void)
{
    const GLchar *vertSource = 
        "#version 110\n"
        "void main()\n"
        "{\n"
        "    gl_TexCoord[0] = gl_MultiTexCoord0;\n"
        "    gl_Position = gl_Vertex;\n"
        "}\n";
        
	const GLchar* fragSource =
		"#version 110\n"
		"uniform sampler2D u_tex;\n"
		"uniform vec2 u_rcpFrame;\n"
		"uniform float u_subpix;\n"
		"uniform float u_edge;\n"
		"\n"
		"void main()\n"
		"{\n"
		"    vec2 pos = gl_TexCoord[0].xy;\n"
		"    vec4 color = texture2D(u_tex, pos);\n"
	"    float alpha = color.a;\n"
		"    \n"
		"    // Enhanced FXAA implementation with quality parameters\n"
		"    vec4 nw = texture2D(u_tex, pos + vec2(-1.0, -1.0) * u_rcpFrame);\n"
		"    vec4 ne = texture2D(u_tex, pos + vec2(1.0, 1.0) * u_rcpFrame);\n"
		"    vec4 sw = texture2D(u_tex, pos + vec2(-1.0, 1.0) * u_rcpFrame);\n"
		"    vec4 se = texture2D(u_tex, pos + vec2(1.0, 1.0) * u_rcpFrame);\n"
		"    \n"
	"    vec4 blur = (nw + ne + sw + se + color) * 0.2;\n"
		"    \n"
		"    float luma_nw = dot(nw.rgb, vec3(0.299, 0.587, 0.114));\n"
		"    float luma_ne = dot(ne.rgb, vec3(0.299, 0.587, 0.114));\n"
		"    float luma_sw = dot(sw.rgb, vec3(0.299, 0.587, 0.114));\n"
		"    float luma_se = dot(se.rgb, vec3(0.299, 0.587, 0.114));\n"
	"    float luma_m = dot(color.rgb, vec3(0.299, 0.587, 0.114));\n"
		"    \n"
		"    float luma_min = min(luma_m, min(min(luma_nw, luma_ne), min(luma_sw, luma_se)));\n"
		"    float luma_max = max(luma_m, max(max(luma_nw, luma_ne), max(luma_sw, luma_se)));\n"
		"    \n"
		"    float contrast = luma_max - luma_min;\n"
		"    float threshold = max(0.0833, contrast * u_edge);\n"
		"    \n"
		"    if (contrast < threshold)\n"
		"        gl_FragColor = color;\n"
	"    else {\n"
	"        vec3 blended = mix(color.rgb, blur.rgb, u_subpix);\n"
	"        gl_FragColor = vec4(blended, alpha);\n"
	"    }\n"
		"}\n";
    
    if (!gl_glsl_able || !GL_CreateShaderFunc)
        return 0;
        
    GLuint vertShader = GL_CreateShaderFunc(GL_VERTEX_SHADER);
    GL_ShaderSourceFunc(vertShader, 1, &vertSource, NULL);
    GL_CompileShaderFunc(vertShader);
    
    GLint compiled;
    GL_GetShaderivFunc(vertShader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        Con_Printf("FXAA vertex shader compilation failed\n");
        GL_DeleteShaderFunc(vertShader);
        return 0;
    }
    
    GLuint fragShader = GL_CreateShaderFunc(GL_FRAGMENT_SHADER);
    GL_ShaderSourceFunc(fragShader, 1, &fragSource, NULL);
    GL_CompileShaderFunc(fragShader);
    
    GL_GetShaderivFunc(fragShader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        Con_Printf("FXAA fragment shader compilation failed\n");
        GL_DeleteShaderFunc(vertShader);
        GL_DeleteShaderFunc(fragShader);
        return 0;
    }
    
    GLuint program = GL_CreateProgramFunc();
    GL_AttachShaderFunc(program, vertShader);
    GL_AttachShaderFunc(program, fragShader);
    GL_LinkProgramFunc(program);
    
    GLint linked;
    GL_GetProgramivFunc(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        Con_Printf("FXAA shader linking failed\n");
        GL_DeleteShaderFunc(vertShader);
        GL_DeleteShaderFunc(fragShader);
        GL_DeleteProgramFunc(program);
        return 0;
    }
    
    GL_DeleteShaderFunc(vertShader);
    GL_DeleteShaderFunc(fragShader);
    
    return program;
}

/*
===============
FXAA_CreateShader_FTE
===============
*/
static GLuint FXAA_CreateShader_FTE(void)
{
    const GLchar *vertSource = 
        "#version 110\n"
        "void main()\n"
        "{\n"
        "    gl_TexCoord[0] = gl_MultiTexCoord0;\n"
        "    gl_Position = gl_Vertex;\n"
        "}\n";
        
    /* NOTE: uniform name matches the old code so we can reuse C-side plumbing */
    const GLchar *fragSource =
        "#version 110\n"
        "uniform sampler2D u_tex;\n"
        "uniform vec2      u_rcpFrame;\n"
        "\n"
        "void main(){\n"
        "  vec3 luma = vec3(0.299,0.587,0.114);\n"
        "  vec3 rgbNW = texture2D(u_tex, gl_TexCoord[0].xy + vec2(-1.0,-1.0)*u_rcpFrame).rgb;\n"
        "  vec3 rgbNE = texture2D(u_tex, gl_TexCoord[0].xy + vec2( 1.0,-1.0)*u_rcpFrame).rgb;\n"
        "  vec3 rgbSW = texture2D(u_tex, gl_TexCoord[0].xy + vec2(-1.0, 1.0)*u_rcpFrame).rgb;\n"
        "  vec3 rgbSE = texture2D(u_tex, gl_TexCoord[0].xy + vec2( 1.0, 1.0)*u_rcpFrame).rgb;\n"
    "  vec4 rgbaM = texture2D(u_tex, gl_TexCoord[0].xy);\n"
    "  vec3 rgbM  = rgbaM.rgb;\n"
    "  float alpha = rgbaM.a;\n"
        "\n"
        "  float lumaNW=dot(rgbNW,luma), lumaNE=dot(rgbNE,luma);\n"
        "  float lumaSW=dot(rgbSW,luma), lumaSE=dot(rgbSE,luma);\n"
        "  float lumaM =dot(rgbM ,luma);\n"
        "\n"
        "  float lumaMin=min(lumaM,min(min(lumaNW,lumaNE),min(lumaSW,lumaSE)));\n"
        "  float lumaMax=max(lumaM,max(max(lumaNW,lumaNE),max(lumaSW,lumaSE)));\n"
        "\n"
        "  vec2 dir;\n"
        "  dir.x = -((lumaNW+lumaNE) - (lumaSW+lumaSE));\n"
        "  dir.y =  ((lumaNW+lumaSW) - (lumaNE+lumaSE));\n"
        "\n"
        "  float FXAA_REDUCE_MUL = 1.0/8.0;\n"
        "  float FXAA_REDUCE_MIN = 1.0/128.0;\n"
        "  float FXAA_SPAN_MAX   = 8.0;\n"
        "\n"
        "  float dirReduce = max((lumaNW+lumaNE+lumaSW+lumaSE)* (0.25*FXAA_REDUCE_MUL), FXAA_REDUCE_MIN);\n"
        "  float rcpDirMin = 1.0/(min(abs(dir.x),abs(dir.y))+dirReduce);\n"
        "  dir = clamp(dir*rcpDirMin, vec2(-FXAA_SPAN_MAX), vec2(FXAA_SPAN_MAX))*u_rcpFrame;\n"
        "\n"
        "  vec3 rgbA = 0.5*(texture2D(u_tex, gl_TexCoord[0].xy + dir*(1.0/3.0-0.5)).rgb +\n"
        "                   texture2D(u_tex, gl_TexCoord[0].xy + dir*(2.0/3.0-0.5)).rgb);\n"
        "  vec3 rgbB = 0.25*(texture2D(u_tex, gl_TexCoord[0].xy + dir*(-0.5)).rgb +\n"
        "                    texture2D(u_tex, gl_TexCoord[0].xy + dir*( 0.5)).rgb) + 0.5*rgbA;\n"
        "  float lumaB = dot(rgbB,luma);\n"
    "  vec3 rgbOut = ((lumaB < lumaMin)||(lumaB > lumaMax)) ? rgbA : rgbB;\n"
    "  gl_FragColor = vec4(rgbOut, alpha);\n"
        "}\n";
    
    if (!gl_glsl_able || !GL_CreateShaderFunc)
        return 0;
        
    GLuint vertShader = GL_CreateShaderFunc(GL_VERTEX_SHADER);
    GL_ShaderSourceFunc(vertShader, 1, &vertSource, NULL);
    GL_CompileShaderFunc(vertShader);
    
    GLint compiled;
    GL_GetShaderivFunc(vertShader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        Con_Printf("FXAA FTE vertex shader compilation failed\n");
        GL_DeleteShaderFunc(vertShader);
        return 0;
    }
    
    GLuint fragShader = GL_CreateShaderFunc(GL_FRAGMENT_SHADER);
    GL_ShaderSourceFunc(fragShader, 1, &fragSource, NULL);
    GL_CompileShaderFunc(fragShader);
    
    GL_GetShaderivFunc(fragShader, GL_COMPILE_STATUS, &compiled);
    if (!compiled) {
        Con_Printf("FXAA FTE fragment shader compilation failed\n");
        GL_DeleteShaderFunc(vertShader);
        GL_DeleteShaderFunc(fragShader);
        return 0;
    }
    
    GLuint program = GL_CreateProgramFunc();
    GL_AttachShaderFunc(program, vertShader);
    GL_AttachShaderFunc(program, fragShader);
    GL_LinkProgramFunc(program);
    
    GLint linked;
    GL_GetProgramivFunc(program, GL_LINK_STATUS, &linked);
    if (!linked) {
        Con_Printf("FXAA FTE shader linking failed\n");
        GL_DeleteShaderFunc(vertShader);
        GL_DeleteShaderFunc(fragShader);
        GL_DeleteProgramFunc(program);
        return 0;
    }
    
    GL_DeleteShaderFunc(vertShader);
    GL_DeleteShaderFunc(fragShader);
    
    return program;
}

/*
===============
FXAA_Init
===============
*/
void FXAA_Init(void)
{
    if (!fxaa_frame_level || !gl_fbo_able || !gl_glsl_able || fxaa.init_attempted)
        return;
        
    memset(&fxaa, 0, sizeof(fxaa));
    fxaa.init_attempted = true;
    fxaa.current = fxaa_presets[fxaa_frame_level];
    
    fxaa.program_simple = FXAA_CreateShader_Simple();
    if (!fxaa.program_simple) {
        Con_DPrintf("FXAA: Failed to create simple shader\n");
        return;
    }
    
    fxaa.program_fte = FXAA_CreateShader_FTE();
    if (!fxaa.program_fte) {
        Con_Printf("FXAA: Failed to create FTE shader\n");
        GL_DeleteProgramFunc(fxaa.program_simple);
        fxaa.program_simple = 0;
        return;
    }
    
    GL_UseProgramFunc(fxaa.program_simple);
    fxaa.u_tex_simple = GL_GetUniformLocationFunc(fxaa.program_simple, "u_tex");
    fxaa.u_rcpFrame_simple = GL_GetUniformLocationFunc(fxaa.program_simple, "u_rcpFrame");
    fxaa.u_subpix = GL_GetUniformLocationFunc(fxaa.program_simple, "u_subpix");
    fxaa.u_edge = GL_GetUniformLocationFunc(fxaa.program_simple, "u_edge");
    GL_UseProgramFunc(0);
    
    GL_UseProgramFunc(fxaa.program_fte);
    fxaa.u_tex_fte = GL_GetUniformLocationFunc(fxaa.program_fte, "u_tex");
    fxaa.u_rcpFrame_fte = GL_GetUniformLocationFunc(fxaa.program_fte, "u_rcpFrame");
    GL_UseProgramFunc(0);
    
    fxaa.initialized = true;
    Con_DPrintf("FXAA initialized\n");
    
}

/*
===============
FXAA_Shutdown
===============
*/
void FXAA_Shutdown(void)
{
    FXAA_DeleteFramebuffer();
    
    if (fxaa.program_simple) {
        GL_DeleteProgramFunc(fxaa.program_simple);
        fxaa.program_simple = 0;
    }
    
    if (fxaa.program_fte) {
        GL_DeleteProgramFunc(fxaa.program_fte);
        fxaa.program_fte = 0;
    }
    
    fxaa.initialized = false;
    fxaa.init_attempted = false;
}

/*
===============
FXAA_AttemptFramebuffer
===============
*/
static qboolean FXAA_AttemptFramebuffer(int width, int height, const fxaa_color_format_t *color_format, GLenum *status, GLenum *error)
{
    GLuint framebuffer = 0;
    GLuint color_texture = 0;
    GLuint depth_renderbuffer = 0;

    *status = 0;
    *error = GL_NO_ERROR;
    while (glGetError() != GL_NO_ERROR)
        ;

    // Create color texture
    glGenTextures(1, &color_texture);
    glBindTexture(GL_TEXTURE_2D, color_texture);
    glTexImage2D(GL_TEXTURE_2D, 0, color_format->internal_format, width, height, 0, color_format->format, color_format->type, NULL);
    *error = glGetError();
    if (*error != GL_NO_ERROR)
        goto fail;

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GL_ClearBindings();

    // Create depth-stencil renderbuffer (combined for outline/shell effects)
    GL_GenRenderbuffersFunc(1, &depth_renderbuffer);
    GL_BindRenderbufferFunc(GL_RENDERBUFFER, depth_renderbuffer);
    GL_RenderbufferStorageFunc(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
    *error = glGetError();
    if (*error != GL_NO_ERROR)
        goto fail;

    // Create framebuffer
    GL_GenFramebuffersFunc(1, &framebuffer);
    GL_BindFramebufferFunc(GL_FRAMEBUFFER, framebuffer);
    GL_FramebufferTexture2DFunc(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_texture, 0);
    GL_FramebufferRenderbufferFunc(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_renderbuffer);
    GL_FramebufferRenderbufferFunc(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth_renderbuffer);

    *status = GL_CheckFramebufferStatusFunc(GL_FRAMEBUFFER);
    if (*status != GL_FRAMEBUFFER_COMPLETE)
        goto fail;

    GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO());

    fxaa.framebuffer = framebuffer;
    fxaa.color_texture = color_texture;
    fxaa.depth_renderbuffer = depth_renderbuffer;
    fxaa.color_format_name = color_format->name;
    fxaa.width = width;
    fxaa.height = height;

    return true;

fail:
    GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO());

    if (framebuffer)
        GL_DeleteFramebuffersFunc(1, &framebuffer);

    if (depth_renderbuffer)
        GL_DeleteRenderbuffersFunc(1, &depth_renderbuffer);

    if (color_texture) {
        glDeleteTextures(1, &color_texture);
        GL_ClearBindings();
    }

    return false;
}

/*
===============
FXAA_CreateFramebuffer
===============
*/
static qboolean FXAA_CreateFramebuffer(int width, int height)
{
    unsigned int i;

    if (!fxaa.initialized)
        return false;
        
    // Clean up old framebuffer if size changed
    if (fxaa.width != width || fxaa.height != height)
        FXAA_DeleteFramebuffer();
    
    if (!fxaa.framebuffer) {
        GLenum status = 0;
        GLenum error = GL_NO_ERROR;

        for (i = 0; i < sizeof(fxaa_color_formats) / sizeof(fxaa_color_formats[0]); i++) {
            const fxaa_color_format_t *color_format = &fxaa_color_formats[i];

            if (FXAA_AttemptFramebuffer(width, height, color_format, &status, &error)) {
                Con_DPrintf2("FXAA: using %s framebuffer\n", fxaa.color_format_name);
                break;
            }

            if (error != GL_NO_ERROR)
                Con_DPrintf2("FXAA: %s framebuffer texture failed (error: 0x%x)\n", color_format->name, error);
            else
                Con_DPrintf2("FXAA: %s framebuffer incomplete (status: 0x%x)\n", color_format->name, status);
        }

        if (!fxaa.framebuffer) {
            if (error != GL_NO_ERROR)
                Con_DPrintf("FXAA: Framebuffer creation failed (error: 0x%x) - disabling\n", error);
            else
                Con_DPrintf("FXAA: Framebuffer incomplete (status: 0x%x) - disabling\n", status);
            SCR_CenterPrint("FXAA unavailable (driver bug)");
            Cvar_SetQuick(&vid_fxaa, "0");
            GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO());
            return false;
        }
    }
    
    return true;
}

/*
===============
FXAA_BeginFrame
===============
*/
void FXAA_BeginFrame(void)
{
    fxaa_frame_active = false;
    if (!fxaa.initialized && fxaa_frame_level > 0)
        FXAA_Init();
    if (!fxaa.initialized || !fxaa_frame_level || !gl_fbo_able || !gl_glsl_able)
        return;
        
    if (!FXAA_CreateFramebuffer(glwidth, glheight))
        return;
        
    GL_BindFramebufferFunc(GL_FRAMEBUFFER, fxaa.framebuffer);
    fxaa_frame_active = true;
    glViewport(0, 0, glwidth, glheight);
    
    // Clear with alpha = 0 to support transparency detection
    {
        byte *rgb;
        int s = (int)r_clearcolor.value & 0xFF;
        rgb = (byte *)(d_8to24table + s);
        r_gl_clearcolor[0] = rgb[0]/255.0f;
        r_gl_clearcolor[1] = rgb[1]/255.0f;
        r_gl_clearcolor[2] = rgb[2]/255.0f;
        r_gl_clearcolor[3] = 0.0f;
        glClearColor(r_gl_clearcolor[0], r_gl_clearcolor[1], r_gl_clearcolor[2], r_gl_clearcolor[3]);
    }
    r_csqc_scissor_active = false;
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(~0u);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    R_SetSceneFBOCleared(true);
}

GLuint FXAA_SceneFramebuffer(void)
{
	return fxaa_frame_active ? fxaa.framebuffer : 0;
}

/*
===============
FXAA_EndFrame
===============
*/
void FXAA_EndFrame(void)
{
    GLenum activeTexture;

    if (!fxaa_frame_active)
        return;
    fxaa_frame_active = false;

    activeTexture = GL_GetActiveTextureUnit();
    if (GL_SelectTextureFunc)
        GL_SelectTexture(GL_TEXTURE0);

    // Bind the frame's output target (gamma scene FBO when active, else back buffer)
    GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO());
    glViewport(0, 0, glwidth, glheight);
    
    // Opaque fullscreen quad overwrites every pixel; no color clear needed
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    
    // Choose shader based on vid_fxaa value
    GLuint prog = (fxaa_frame_level == 3) ? fxaa.program_fte : fxaa.program_simple;
    GL_UseProgramFunc(prog);
    
    // Bind texture and set uniforms
    GL_BindTextureName(fxaa.color_texture);
    
    if (prog == fxaa.program_fte) {
        GL_Uniform1iFunc(fxaa.u_tex_fte, 0);
        GL_Uniform2fFunc(fxaa.u_rcpFrame_fte, 1.0f / (float)glwidth, 1.0f / (float)glheight);
    } else {
        GL_Uniform1iFunc(fxaa.u_tex_simple, 0);
        GL_Uniform2fFunc(fxaa.u_rcpFrame_simple, 1.0f / (float)glwidth, 1.0f / (float)glheight);
        GL_Uniform1fFunc(fxaa.u_subpix, fxaa.current.subpix);
        GL_Uniform1fFunc(fxaa.u_edge, fxaa.current.edge);
    }

    // Draw fullscreen quad
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex2f(-1.0f, -1.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex2f(1.0f, -1.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex2f(1.0f, 1.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex2f(-1.0f, 1.0f);
    glEnd();
    
    GL_UseProgramFunc(0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_ALPHA_TEST);
    if (GL_SelectTextureFunc)
        GL_SelectTexture(activeTexture);
}
