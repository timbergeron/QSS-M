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
// sbar.c -- status bar code

#include "quakedef.h"

extern	qboolean premul_hud;
extern qpic_t *Draw_ExternalPicFromWadBase (const char *base_name, const char *replacement_name);
int		sb_updates;		// if >= vid.numpages, no update needed

extern Uint64 maptime; // woods connected map time #maptime
extern Uint64 mpservertime;	// woods #servertime
extern char mute[2];			// woods for mute to memory #usermute
extern qboolean muted;			// woods #usermute
int	fragsort[MAX_SCOREBOARD]; // woods #scrping
int	scoreboardlines; // woods #scrping
extern char	lastmphost[NET_NAMELEN]; // woods
qboolean WordFilter_Check(const char* text, char* dest_buffer, size_t buffer_size); // woods #contentfilter

#define STAT_MINUS		10	// num frame for '-' stats digit

qpic_t		*sb_nums[2][11];
qpic_t		*sb_colon, *sb_slash;
qpic_t		*sb_ibar;
static qpic_t	*sb_ibar2_pic;
static qboolean	sb_ibar2_checked;
qpic_t		*sb_sbar;
qpic_t		*sb_scorebar;

qpic_t		*sb_weapons[7][8];   // 0 is active, 1 is owned, 2-5 are flashes
qpic_t		*sb_ammo[4];
qpic_t		*sb_sigil[4];
qpic_t		*sb_armor[3];
qpic_t		*sb_items[32];

qpic_t		*sb_faces[7][2];		// 0 is gibbed, 1 is dead, 2-6 are alive
							// 0 is static, 1 is temporary animation
qpic_t		*sb_face_invis;
qpic_t		*sb_face_quad;
qpic_t		*sb_face_invuln;
qpic_t		*sb_face_quad_invuln;
qpic_t		*sb_face_invis_invuln;
qpic_t		*sb_face_invis_quad;
qpic_t		*sb_face_invis_quad_invuln;

qboolean	sb_showscores;

#define SCOREBOARD_ROW_HEIGHT       10
#define SCOREBOARD_HEADER_HEIGHT    12
#define SCOREBOARD_FOOTER_HEIGHT    11
#define SCOREBOARD_CANVAS_MARGIN     4
#define SCOREBOARD_WHEEL_ROWS        3
#define SCOREBOARD_STANDARD_ROWS    16

static int scoreboard_scroll_offset;
static int scoreboard_page_rows;
static int scoreboard_max_scroll;
static int scoreboard_last_draw_frame = -2;
static qboolean scoreboard_intermission_active;
static qboolean scoreboard_scrollable;
static qboolean scoreboard_consumed_keys[MAX_KEYS];

int		sb_lines;			// scan lines to draw

static qboolean Sbar_ShouldDrawMultiplayerScoreboard (void)
{
	return cl.gametype == GAME_DEATHMATCH || cl.maxclients > 1;
}

static void Sbar_ResetScoreboardScroll (void)
{
	scoreboard_scroll_offset = 0;
}


static qboolean Sbar_NativeScoreboardAcceptsInput (void)
{
	if (cl.intermission)
		return cl.intermission == 1;
	if (sb_showscores)
		return true;

	// A CSQC HUD without its own scores falls back to the native scoreboard
	// while dead.
	return cl.qcvm.extfuncs.CSQC_DrawHud &&
		!cl.qcvm.extfuncs.CSQC_DrawScores && cl.stats[STAT_HEALTH] <= 0;
}

void Sbar_ScoreboardFrame (void)
{
	qboolean intermission_active = cl.intermission == 1;

	if (intermission_active && !scoreboard_intermission_active)
		Sbar_ResetScoreboardScroll();
	scoreboard_intermission_active = intermission_active;

	// Sbar_DeathmatchOverlay sets this again only if the native scoreboard is
	// actually rendered during this screen update.
	scoreboard_scrollable = false;
}

qboolean Sbar_HandleScoreboardKey (int key, qboolean down)
{
	int amount;

	if (key < 0 || key >= MAX_KEYS)
		return false;

	if (!down && scoreboard_consumed_keys[key])
	{
		scoreboard_consumed_keys[key] = false;
		return true;
	}

	if (!down || key_dest != key_game || !Sbar_NativeScoreboardAcceptsInput() ||
		!scoreboard_scrollable ||
		!Sbar_ShouldDrawMultiplayerScoreboard() ||
		host_framecount - scoreboard_last_draw_frame > 1)
		return false;

	switch (key)
	{
	case K_MWHEELUP:
		amount = -SCOREBOARD_WHEEL_ROWS;
		break;
	case K_MWHEELDOWN:
		amount = SCOREBOARD_WHEEL_ROWS;
		break;
	case K_PGUP:
	case K_KP_PGUP:
		amount = -q_max(1, scoreboard_page_rows - 1);
		break;
	case K_PGDN:
	case K_KP_PGDN:
		amount = q_max(1, scoreboard_page_rows - 1);
		break;
	case K_HOME:
	case K_KP_HOME:
		scoreboard_scroll_offset = 0;
		amount = 0;
		break;
	case K_END:
	case K_KP_END:
		scoreboard_scroll_offset = scoreboard_max_scroll;
		amount = 0;
		break;
	default:
		return false;
	}

	scoreboard_scroll_offset = CLAMP(0,
		scoreboard_scroll_offset + amount, scoreboard_max_scroll);
	scoreboard_consumed_keys[key] = true;
	Sbar_Changed();
	return true;
}

static qboolean Sbar_ShouldRequestPingPL(void)
{
	if (cl.pings_unsupported)
		return false;

	return cl.protocol == PROTOCOL_VERSION_DP7 || cl.server == 1 || cl.modtype == 5;
}

static void Sbar_RequestScoreboardPings(void)
{
	const char *command = "ping";

	if (Sbar_ShouldRequestPingPL())
	{
		if (!cl.pingplreport_received && cl.pings_requested >= 2)
		{
			cl.pings_unsupported = true;
			CL_ClearScoreboardPacketLoss();
		}

		if (!cl.pings_unsupported)
		{
			command = "pings";
			cl.pingplreport_received = false;
			cl.pings_requested++;
		}
	}

	if (!strcmp(command, "ping"))
		CL_ClearScoreboardPacketLoss();

	MSG_WriteByte (&cls.message, clc_stringcmd);
	MSG_WriteString(&cls.message, command);
}

/* Refreshes cl.scores ping/pl every few seconds. Shared by the engine
   scoreboard, scr_ping and CSQC HUDs so polling never depends on which of
   them is drawing. */
void Sbar_PollScoreboardPings(void)
{
	if (cls.message.cursize || cl.expectingpingtimes >= realtime || cls.signon < SIGNONS)
		return;
	cl.expectingpingtimes = realtime + 5;
	Sbar_RequestScoreboardPings();
}

qpic_t		*rsb_invbar[2];
qpic_t		*rsb_weapons[5];
qpic_t		*rsb_items[2];
qpic_t		*rsb_ammo[3];
qpic_t		*rsb_teambord;		// PGM 01/19/97 - team color border

//MED 01/04/97 added two more weapons + 3 alternates for grenade launcher
qpic_t		*hsb_weapons[7][5];   // 0 is active, 1 is owned, 2-5 are flashes
//MED 01/04/97 added array to simplify weapon parsing
int		hipweapons[4] = {HIT_LASER_CANNON_BIT,HIT_MJOLNIR_BIT,4,HIT_PROXIMITY_GUN_BIT};
//MED 01/04/97 added hipnotic items array
qpic_t		*hsb_items[2];

//spike -- fix -game hipnotic by autodetecting hud types. the fte protocols will deal with the networking issue, other than demos, anyway
static int hudtype;
#define hipnotic (hudtype==1)
#define rogue (hudtype==2)

void Sbar_MiniDeathmatchOverlay (void);
void Sbar_DeathmatchOverlay (void);
void M_DrawPic (int x, int y, qpic_t *pic);
extern cvar_t scr_showspeed; // woods
extern cvar_t scr_sbarfacecolor; // #teamface

qboolean Sbar_CSQCCommand(void)
{
	qboolean ret = false;
	if (cl.qcvm.extfuncs.CSQC_ConsoleCommand)
	{
		PR_SwitchQCVM(&cl.qcvm);
		PR_CSQC_SyncGlobals();
		G_INT(OFS_PARM0) = PR_MakeTempString(Cmd_Argv(0));
		PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_ConsoleCommand);
		ret = G_FLOAT(OFS_RETURN);
		PR_SwitchQCVM(NULL);
	}
	return ret;
}

/*
===============
Sbar_ShowScores

Tab key down
===============
*/
void Sbar_ShowScores (void)
{
	Sbar_CSQCCommand();
	if (sb_showscores)
		return;
	Sbar_ResetScoreboardScroll();
	sb_showscores = true;
	sb_updates = 0;
}

/*
===============
Sbar_DontShowScores

Tab key up
===============
*/
void Sbar_DontShowScores (void)
{
	Sbar_CSQCCommand();
	sb_showscores = false;
	sb_updates = 0;
}

/*
===============
Sbar_Changed
===============
*/
void Sbar_Changed (void)
{
	sb_updates = 0;	// update next frame
}


qpic_t *Sbar_CheckPicFromWad (const char *name)
{
	qpic_t *r;
	lumpinfo_t *info;
	if (!hudtype)
		return pic_nul;	//one already failed, don't waste cpu
	if (!W_GetLumpName(name, &info))
		r = pic_nul;
	else
		r = Draw_PicFromWad(name);
	if (r == pic_nul)
		hudtype = 0;
	return r;
}

static qpic_t *Sbar_OptionalPicFromWad (const char *name, const char *base_name)
{
	lumpinfo_t *info;
	qpic_t *pic;

	if (W_GetLumpName(name, &info))
	{
		pic = Draw_PicFromWad(name);
		if (pic != pic_nul)
			return pic;
	}

	return Draw_ExternalPicFromWadBase(base_name, name);
}

/*
===============
Sbar_LoadPics -- johnfitz -- load all the sbar pics
===============
*/
void Sbar_LoadPics (void)
{
	int		i;

	lumpinfo_t *info;
	if (W_GetLumpName("tinyfont", &info))
	{
		hudtype = 3;
		return;	//hexen2's gfx.wad... don't spam. depend on csqc for any huds.
	}

	for (i = 0; i < 10; i++)
	{
		sb_nums[0][i] = Draw_PicFromWad (va("num_%i",i));
		sb_nums[1][i] = Draw_PicFromWad (va("anum_%i",i));
	}

	sb_nums[0][10] = Draw_PicFromWad ("num_minus");
	sb_nums[1][10] = Draw_PicFromWad ("anum_minus");

	sb_colon = Draw_PicFromWad ("num_colon");
	sb_slash = Draw_PicFromWad ("num_slash");

	sb_weapons[0][0] = Draw_PicFromWad2("inv_shotgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[0][1] = Draw_PicFromWad2("inv_sshotgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[0][2] = Draw_PicFromWad2("inv_nailgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[0][3] = Draw_PicFromWad2("inv_snailgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[0][4] = Draw_PicFromWad2("inv_rlaunch", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[0][5] = Draw_PicFromWad2("inv_srlaunch", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[0][6] = Draw_PicFromWad2("inv_lightng", TEXPREF_NEAREST | TEXPREF_ALPHA);

	sb_weapons[1][0] = Draw_PicFromWad2("inv2_shotgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[1][1] = Draw_PicFromWad2("inv2_sshotgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[1][2] = Draw_PicFromWad2("inv2_nailgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[1][3] = Draw_PicFromWad2("inv2_snailgun", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[1][4] = Draw_PicFromWad2("inv2_rlaunch", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[1][5] = Draw_PicFromWad2("inv2_srlaunch", TEXPREF_NEAREST | TEXPREF_ALPHA);
	sb_weapons[1][6] = Draw_PicFromWad2("inv2_lightng", TEXPREF_NEAREST| TEXPREF_ALPHA);

	for (i = 0; i < 5; i++)
	{
		sb_weapons[2+i][0] = Draw_PicFromWad (va("inva%i_shotgun",i+1));
		sb_weapons[2+i][1] = Draw_PicFromWad (va("inva%i_sshotgun",i+1));
		sb_weapons[2+i][2] = Draw_PicFromWad (va("inva%i_nailgun",i+1));
		sb_weapons[2+i][3] = Draw_PicFromWad (va("inva%i_snailgun",i+1));
		sb_weapons[2+i][4] = Draw_PicFromWad (va("inva%i_rlaunch",i+1));
		sb_weapons[2+i][5] = Draw_PicFromWad (va("inva%i_srlaunch",i+1));
		sb_weapons[2+i][6] = Draw_PicFromWad (va("inva%i_lightng",i+1));
	}

	sb_ammo[0] = Draw_PicFromWad ("sb_shells");
	sb_ammo[1] = Draw_PicFromWad ("sb_nails");
	sb_ammo[2] = Draw_PicFromWad ("sb_rocket");
	sb_ammo[3] = Draw_PicFromWad ("sb_cells");

	sb_armor[0] = Draw_PicFromWad ("sb_armor1");
	sb_armor[1] = Draw_PicFromWad ("sb_armor2");
	sb_armor[2] = Draw_PicFromWad ("sb_armor3");

	sb_items[0] = Draw_PicFromWad ("sb_key1");
	sb_items[1] = Draw_PicFromWad ("sb_key2");
	sb_items[2] = Draw_PicFromWad ("sb_invis");
	sb_items[3] = Draw_PicFromWad ("sb_invuln");
	sb_items[4] = Draw_PicFromWad ("sb_suit");
	sb_items[5] = Draw_PicFromWad ("sb_quad");

	sb_sigil[0] = Draw_PicFromWad ("sb_sigil1");
	sb_sigil[1] = Draw_PicFromWad ("sb_sigil2");
	sb_sigil[2] = Draw_PicFromWad ("sb_sigil3");
	sb_sigil[3] = Draw_PicFromWad ("sb_sigil4");

	sb_faces[4][0] = Draw_PicFromWad ("face1");
	sb_faces[4][1] = Draw_PicFromWad ("face_p1");
	sb_faces[3][0] = Draw_PicFromWad ("face2");
	sb_faces[3][1] = Draw_PicFromWad ("face_p2");
	sb_faces[2][0] = Draw_PicFromWad ("face3");
	sb_faces[2][1] = Draw_PicFromWad ("face_p3");
	sb_faces[1][0] = Draw_PicFromWad ("face4");
	sb_faces[1][1] = Draw_PicFromWad ("face_p4");
	sb_faces[0][0] = Draw_PicFromWad ("face5");
	sb_faces[0][1] = Draw_PicFromWad ("face_p5");

	sb_face_invis = Draw_PicFromWad ("face_invis");
	sb_face_invuln = Draw_PicFromWad ("face_invul2");
	sb_face_quad_invuln = Sbar_OptionalPicFromWad ("face_invul1", "face_invul2");
	sb_face_invis_invuln = Sbar_OptionalPicFromWad ("face_inv2", "face_invul2");
	sb_face_invis_quad = Sbar_OptionalPicFromWad ("face_inv3", "face_invul2");
	sb_face_invis_quad_invuln = Sbar_OptionalPicFromWad ("face_inv4", "face_invul2");
	sb_face_quad = Draw_PicFromWad ("face_quad");

	sb_sbar = Draw_PicFromWad2 ("sbar", TEXPREF_PAD|TEXPREF_NOPICMIP|TEXPREF_ALPHA); // woods, add alpha 
	sb_ibar = Draw_PicFromWad2 ("ibar", TEXPREF_PAD|TEXPREF_NOPICMIP);
	sb_scorebar = Draw_PicFromWad ("scorebar");

	hudtype = 0;

//MED 01/04/97 added new hipnotic weapons
	if (!hudtype)
	{
		hudtype = 1;
		hsb_weapons[0][0] = Sbar_CheckPicFromWad ("inv_laser");
		hsb_weapons[0][1] = Sbar_CheckPicFromWad ("inv_mjolnir");
		hsb_weapons[0][2] = Sbar_CheckPicFromWad ("inv_gren_prox");
		hsb_weapons[0][3] = Sbar_CheckPicFromWad ("inv_prox_gren");
		hsb_weapons[0][4] = Sbar_CheckPicFromWad ("inv_prox");

		hsb_weapons[1][0] = Sbar_CheckPicFromWad ("inv2_laser");
		hsb_weapons[1][1] = Sbar_CheckPicFromWad ("inv2_mjolnir");
		hsb_weapons[1][2] = Sbar_CheckPicFromWad ("inv2_gren_prox");
		hsb_weapons[1][3] = Sbar_CheckPicFromWad ("inv2_prox_gren");
		hsb_weapons[1][4] = Sbar_CheckPicFromWad ("inv2_prox");

		for (i = 0; i < 5; i++)
		{
			hsb_weapons[2+i][0] = Sbar_CheckPicFromWad (va("inva%i_laser",i+1));
			hsb_weapons[2+i][1] = Sbar_CheckPicFromWad (va("inva%i_mjolnir",i+1));
			hsb_weapons[2+i][2] = Sbar_CheckPicFromWad (va("inva%i_gren_prox",i+1));
			hsb_weapons[2+i][3] = Sbar_CheckPicFromWad (va("inva%i_prox_gren",i+1));
			hsb_weapons[2+i][4] = Sbar_CheckPicFromWad (va("inva%i_prox",i+1));
		}

		hsb_items[0] = Sbar_CheckPicFromWad ("sb_wsuit");
		hsb_items[1] = Sbar_CheckPicFromWad ("sb_eshld");
	}

	if (!hudtype)
	{
		hudtype = 2;
		rsb_invbar[0] = Sbar_CheckPicFromWad ("r_invbar1");
		rsb_invbar[1] = Sbar_CheckPicFromWad ("r_invbar2");

		rsb_weapons[0] = Sbar_CheckPicFromWad ("r_lava");
		rsb_weapons[1] = Sbar_CheckPicFromWad ("r_superlava");
		rsb_weapons[2] = Sbar_CheckPicFromWad ("r_gren");
		rsb_weapons[3] = Sbar_CheckPicFromWad ("r_multirock");
		rsb_weapons[4] = Sbar_CheckPicFromWad ("r_plasma");

		rsb_items[0] = Sbar_CheckPicFromWad ("r_shield1");
		rsb_items[1] = Sbar_CheckPicFromWad ("r_agrav1");

// PGM 01/19/97 - team color border
		rsb_teambord = Sbar_CheckPicFromWad ("r_teambord");
// PGM 01/19/97 - team color border

		rsb_ammo[0] = Sbar_CheckPicFromWad ("r_ammolava");
		rsb_ammo[1] = Sbar_CheckPicFromWad ("r_ammomulti");
		rsb_ammo[2] = Sbar_CheckPicFromWad ("r_ammoplasma");
	}
}

typedef enum
{
	SBAR_PRELOAD_TINYFONT,
	SBAR_PRELOAD_NUMS,
	SBAR_PRELOAD_MINUS,
	SBAR_PRELOAD_PUNCTUATION,
	SBAR_PRELOAD_WEAPONS,
	SBAR_PRELOAD_WEAPON_FLASHES,
	SBAR_PRELOAD_AMMO,
	SBAR_PRELOAD_ARMOR,
	SBAR_PRELOAD_ITEMS,
	SBAR_PRELOAD_SIGILS,
	SBAR_PRELOAD_FACES,
	SBAR_PRELOAD_SPECIAL_FACES,
	SBAR_PRELOAD_BARS,
	SBAR_PRELOAD_HIP_WEAPONS,
	SBAR_PRELOAD_HIP_FLASHES,
	SBAR_PRELOAD_HIP_ITEMS,
	SBAR_PRELOAD_ROGUE_INVBAR,
	SBAR_PRELOAD_ROGUE_WEAPONS,
	SBAR_PRELOAD_ROGUE_ITEMS,
	SBAR_PRELOAD_ROGUE_TEAMBORD,
	SBAR_PRELOAD_ROGUE_AMMO,
	SBAR_PRELOAD_FINISH,
	SBAR_PRELOAD_DONE
} sbar_preloadstage_t;

static const char *const sbar_preload_weapon_names[] =
{
	"shotgun", "sshotgun", "nailgun", "snailgun",
	"rlaunch", "srlaunch", "lightng"
};
static const char *const sbar_preload_ammo_names[] =
{
	"sb_shells", "sb_nails", "sb_rocket", "sb_cells"
};
static const char *const sbar_preload_item_names[] =
{
	"sb_key1", "sb_key2", "sb_invis", "sb_invuln", "sb_suit", "sb_quad"
};
static const char *const sbar_preload_hip_weapon_names[] =
{
	"laser", "mjolnir", "gren_prox", "prox_gren", "prox"
};
static const char *const sbar_preload_rogue_weapon_names[] =
{
	"r_lava", "r_superlava", "r_gren", "r_multirock", "r_plasma"
};
static const char *const sbar_preload_rogue_item_names[] =
{
	"r_shield1", "r_agrav1"
};
static const char *const sbar_preload_rogue_ammo_names[] =
{
	"r_ammolava", "r_ammomulti", "r_ammoplasma"
};

static qboolean sbar_pics_loaded; // pics load lazily on first draw; decoding 24-bit HUD replacements at startup costs launch time
static qboolean sbar_preload_started;
static sbar_preloadstage_t sbar_preloadstage;
static int sbar_preloadindex;

static qboolean Sbar_AdvancePreloadStage (int count, sbar_preloadstage_t next)
{
	if (++sbar_preloadindex == count)
	{
		sbar_preloadstage = next;
		sbar_preloadindex = 0;
	}
	return false;
}

static qboolean Sbar_PreloadPackPic (const char *name)
{
	lumpinfo_t *info;

	if (!W_GetLumpName (name, &info))
		return false;

	return Draw_PicFromWad (name) != pic_nul;
}

/*
===============
Sbar_PreloadPic

Warms at most one HUD image in the existing picture/texture caches. The normal
Sbar_LoadPics pass later assigns the global pointers from those warm caches.
===============
*/
static qboolean Sbar_PreloadPic (void)
{
	int row, column;
	lumpinfo_t *info;

	for (;;)
	{
		switch (sbar_preloadstage)
		{
		case SBAR_PRELOAD_TINYFONT:
			if (W_GetLumpName ("tinyfont", &info))
			{
				sbar_preloadstage = SBAR_PRELOAD_FINISH;
				continue;
			}
			sbar_preloadstage = SBAR_PRELOAD_NUMS;
			continue;

		case SBAR_PRELOAD_NUMS:
			row = sbar_preloadindex & 1;
			column = sbar_preloadindex >> 1;
			Draw_PicFromWad (va ("%snum_%i", row ? "a" : "", column));
			return Sbar_AdvancePreloadStage (20, SBAR_PRELOAD_MINUS);

		case SBAR_PRELOAD_MINUS:
			Draw_PicFromWad (sbar_preloadindex ? "anum_minus" : "num_minus");
			return Sbar_AdvancePreloadStage (2, SBAR_PRELOAD_PUNCTUATION);

		case SBAR_PRELOAD_PUNCTUATION:
			Draw_PicFromWad (sbar_preloadindex ? "num_slash" : "num_colon");
			return Sbar_AdvancePreloadStage (2, SBAR_PRELOAD_WEAPONS);

		case SBAR_PRELOAD_WEAPONS:
			row = sbar_preloadindex / 7;
			column = sbar_preloadindex % 7;
			Draw_PicFromWad2 (
				va ("%s%s", row ? "inv2_" : "inv_",
					sbar_preload_weapon_names[column]),
				TEXPREF_NEAREST | TEXPREF_ALPHA);
			return Sbar_AdvancePreloadStage (14, SBAR_PRELOAD_WEAPON_FLASHES);

		case SBAR_PRELOAD_WEAPON_FLASHES:
			row = sbar_preloadindex / 7;
			column = sbar_preloadindex % 7;
			Draw_PicFromWad (va ("inva%i_%s", row + 1,
				sbar_preload_weapon_names[column]));
			return Sbar_AdvancePreloadStage (35, SBAR_PRELOAD_AMMO);

		case SBAR_PRELOAD_AMMO:
			Draw_PicFromWad (sbar_preload_ammo_names[sbar_preloadindex]);
			return Sbar_AdvancePreloadStage (4, SBAR_PRELOAD_ARMOR);

		case SBAR_PRELOAD_ARMOR:
			Draw_PicFromWad (va ("sb_armor%i", sbar_preloadindex + 1));
			return Sbar_AdvancePreloadStage (3, SBAR_PRELOAD_ITEMS);

		case SBAR_PRELOAD_ITEMS:
			Draw_PicFromWad (sbar_preload_item_names[sbar_preloadindex]);
			return Sbar_AdvancePreloadStage (6, SBAR_PRELOAD_SIGILS);

		case SBAR_PRELOAD_SIGILS:
			Draw_PicFromWad (va ("sb_sigil%i", sbar_preloadindex + 1));
			return Sbar_AdvancePreloadStage (4, SBAR_PRELOAD_FACES);

		case SBAR_PRELOAD_FACES:
			column = sbar_preloadindex & 1;
			Draw_PicFromWad (va ("face%s%i", column ? "_p" : "",
				sbar_preloadindex / 2 + 1));
			return Sbar_AdvancePreloadStage (10, SBAR_PRELOAD_SPECIAL_FACES);

		case SBAR_PRELOAD_SPECIAL_FACES:
			switch (sbar_preloadindex)
			{
			case 0: Draw_PicFromWad ("face_invis"); break;
			case 1: Draw_PicFromWad ("face_invul2"); break;
			case 2: Sbar_OptionalPicFromWad ("face_invul1", "face_invul2"); break;
			case 3: Sbar_OptionalPicFromWad ("face_inv2", "face_invul2"); break;
			case 4: Sbar_OptionalPicFromWad ("face_inv3", "face_invul2"); break;
			case 5: Sbar_OptionalPicFromWad ("face_inv4", "face_invul2"); break;
			case 6: Draw_PicFromWad ("face_quad"); break;
			}
			return Sbar_AdvancePreloadStage (7, SBAR_PRELOAD_BARS);

		case SBAR_PRELOAD_BARS:
			switch (sbar_preloadindex)
			{
			case 0:
				Draw_PicFromWad2 ("sbar",
					TEXPREF_PAD | TEXPREF_NOPICMIP | TEXPREF_ALPHA);
				break;
			case 1:
				Draw_PicFromWad2 ("ibar", TEXPREF_PAD | TEXPREF_NOPICMIP);
				break;
			case 2:
				Draw_PicFromWad ("scorebar");
				break;
			}
			return Sbar_AdvancePreloadStage (3, SBAR_PRELOAD_HIP_WEAPONS);

		case SBAR_PRELOAD_HIP_WEAPONS:
			row = sbar_preloadindex / 5;
			column = sbar_preloadindex % 5;
			if (!Sbar_PreloadPackPic (va ("%s%s", row ? "inv2_" : "inv_",
				sbar_preload_hip_weapon_names[column])))
			{
				sbar_preloadstage = SBAR_PRELOAD_ROGUE_INVBAR;
				sbar_preloadindex = 0;
				continue;
			}
			return Sbar_AdvancePreloadStage (10, SBAR_PRELOAD_HIP_FLASHES);

		case SBAR_PRELOAD_HIP_FLASHES:
			row = sbar_preloadindex / 5;
			column = sbar_preloadindex % 5;
			if (!Sbar_PreloadPackPic (va ("inva%i_%s", row + 1,
				sbar_preload_hip_weapon_names[column])))
			{
				sbar_preloadstage = SBAR_PRELOAD_ROGUE_INVBAR;
				sbar_preloadindex = 0;
				continue;
			}
			return Sbar_AdvancePreloadStage (25, SBAR_PRELOAD_HIP_ITEMS);

		case SBAR_PRELOAD_HIP_ITEMS:
			if (!Sbar_PreloadPackPic (
				sbar_preloadindex ? "sb_eshld" : "sb_wsuit"))
			{
				sbar_preloadstage = SBAR_PRELOAD_ROGUE_INVBAR;
				sbar_preloadindex = 0;
				continue;
			}
			return Sbar_AdvancePreloadStage (2, SBAR_PRELOAD_FINISH);

		case SBAR_PRELOAD_ROGUE_INVBAR:
			if (!Sbar_PreloadPackPic (
				sbar_preloadindex ? "r_invbar2" : "r_invbar1"))
			{
				sbar_preloadstage = SBAR_PRELOAD_FINISH;
				continue;
			}
			return Sbar_AdvancePreloadStage (2, SBAR_PRELOAD_ROGUE_WEAPONS);

		case SBAR_PRELOAD_ROGUE_WEAPONS:
			if (!Sbar_PreloadPackPic (
				sbar_preload_rogue_weapon_names[sbar_preloadindex]))
			{
				sbar_preloadstage = SBAR_PRELOAD_FINISH;
				continue;
			}
			return Sbar_AdvancePreloadStage (5, SBAR_PRELOAD_ROGUE_ITEMS);

		case SBAR_PRELOAD_ROGUE_ITEMS:
			if (!Sbar_PreloadPackPic (
				sbar_preload_rogue_item_names[sbar_preloadindex]))
			{
				sbar_preloadstage = SBAR_PRELOAD_FINISH;
				continue;
			}
			return Sbar_AdvancePreloadStage (2, SBAR_PRELOAD_ROGUE_TEAMBORD);

		case SBAR_PRELOAD_ROGUE_TEAMBORD:
			if (!Sbar_PreloadPackPic ("r_teambord"))
			{
				sbar_preloadstage = SBAR_PRELOAD_FINISH;
				continue;
			}
			sbar_preloadstage = SBAR_PRELOAD_ROGUE_AMMO;
			sbar_preloadindex = 0;
			return false;

		case SBAR_PRELOAD_ROGUE_AMMO:
			if (!Sbar_PreloadPackPic (
				sbar_preload_rogue_ammo_names[sbar_preloadindex]))
			{
				sbar_preloadstage = SBAR_PRELOAD_FINISH;
				continue;
			}
			return Sbar_AdvancePreloadStage (3, SBAR_PRELOAD_FINISH);

		case SBAR_PRELOAD_FINISH:
			Sbar_LoadPics (); // cache hits assign all global HUD pointers
			sbar_pics_loaded = true;
			sbar_preloadstage = SBAR_PRELOAD_DONE;
			return true;

		case SBAR_PRELOAD_DONE:
			return true;
		}
	}
}

void Sbar_InvalidatePics (void)
{
	sbar_pics_loaded = false;
	sbar_preload_started = false;
	sbar_preloadstage = SBAR_PRELOAD_TINYFONT;
	sbar_preloadindex = 0;
	sb_ibar2_checked = false;
	sb_ibar2_pic = NULL;
}

qboolean Sbar_EnsurePics (void)
{
	if (sbar_pics_loaded)
		return true;

	// Once the post-launch preload is underway, keep rendering responsive and
	// let the HUD appear when its cache is ready. The attract loop is the one
	// path that can request a HUD before the first post-launch frame.
	if (sbar_preload_started || (cls.demoplayback && cls.demonum != -1))
		return false;

	Sbar_LoadPics ();
	sbar_pics_loaded = true;
	sbar_preloadstage = SBAR_PRELOAD_DONE;
	return true;
}

/*
===============
Sbar_PreloadFrame

Called after presenting a frame. The first call only arms the loader, ensuring
launch gets a visible frame before any 24-bit HUD decoding. Later menu and
connection/game frames spend a small main-thread budget on HUD textures. HUD
consumers defer drawing while that preload is active; paths with no prior
rendered frame retain the synchronous Sbar_EnsurePics fallback.
===============
*/
void Sbar_PreloadFrame (void)
{
	double start;

	if (sbar_pics_loaded || cl.qcvm.extfuncs.CSQC_DrawHud)
		return;

	if (!sbar_preload_started)
	{
		sbar_preload_started = true;
		return;
	}

	start = Sys_DoubleTime ();
	do
	{
		if (Sbar_PreloadPic ())
			return;
	} while (Sys_DoubleTime () - start < 0.002);
}

/*
===============
Sbar_Init -- johnfitz -- rewritten
===============
*/
void Sbar_Init (void)
{
	Cmd_AddCommand ("+showscores", Sbar_ShowScores);
	Cmd_AddCommand ("-showscores", Sbar_DontShowScores);

	Sbar_InvalidatePics (); // preload begins after the first presented frame
}


//=============================================================================

// drawing routines are relative to the status bar location

/*
=============
Sbar_DrawPic -- johnfitz -- rewritten now that GL_SetCanvas is doing the work
=============
*/
void Sbar_DrawPic (int x, int y, qpic_t *pic)
{
	Draw_Pic (x, y + 24, pic);
}

static void Sbar_BatchPic (drawpicbatch_t *batch, int x, int y, qpic_t *pic)
{
	Draw_BatchPic (batch, x, y + 24, pic);
}

/*
=============
Sbar_DrawSubPicsAlpha -- // woods #sbarstyles
=============
*/
static void Sbar_DrawSubPicsAlpha (qpic_t *pic, const drawsubpic_t *rects, int count, float alpha)
{
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_BLEND);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); // woods -- modulate so vertex alpha is honored (other 2D draws leave env on GL_REPLACE)
	glColor4f(1, 1, 1, alpha);
	Draw_SubPics_QW (pic, rects, count);
	glColor4f(1, 1, 1, 1); // ericw -- changed from glColor3f to work around intel 855 bug with "r_oldwater 0" and "scr_sbaralpha 0"
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glDisable(GL_BLEND);
	glEnable(GL_ALPHA_TEST);
}

void Sbar_DrawSubPicAlpha (int x, int y, qpic_t *pic, int ofsx, int ofsy, int w, int h, float alpha)
{
	const drawsubpic_t rect = {x, y + 24, ofsx, ofsy, w, h};

	Sbar_DrawSubPicsAlpha (pic, &rect, 1, alpha);
}

/*
=============
Sbar_DrawPicAlpha -- johnfitz
=============
*/
void Sbar_DrawPicAlpha (int x, int y, qpic_t *pic, float alpha)
{
	if (premul_hud)
	{
		glColor4f(alpha,alpha,alpha,alpha);
		Draw_Pic (x, y + 24, pic);
		glColor4f(1,1,1,1);
	}
	else
	{
		glDisable (GL_ALPHA_TEST);
		glEnable (GL_BLEND);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); // woods -- modulate so vertex alpha is honored (other 2D draws leave env on GL_REPLACE)
		glColor4f(1,1,1,alpha);
		Draw_Pic (x, y + 24, pic);
		glColor4f(1,1,1,1); // ericw -- changed from glColor3f to work around intel 855 bug with "r_oldwater 0" and "scr_sbaralpha 0"
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glDisable (GL_BLEND);
		glEnable (GL_ALPHA_TEST);
	}
}

/*
================
Sbar_DrawCharacter -- johnfitz -- rewritten now that GL_SetCanvas is doing the work
================
*/
void Sbar_DrawCharacter (int x, int y, int num)
{
	Draw_Character (x, y + 24, num);
}

/*
================
Sbar_DrawString -- johnfitz -- rewritten now that GL_SetCanvas is doing the work
================
*/
static void Sbar_BatchString (drawcharbatch_t *batch, int x, int y, const char *str, int mask)
{
	while (*str)
	{
		int ch = ((unsigned char)*str + mask) & 255;
		Draw_BatchCharacter (batch, x, y, ch);
		str++;
		x += 8;
	}
}

void Sbar_DrawString (int x, int y, const char *str)
{
	Draw_String (x, y + 24, str);
}

static void Sbar_DrawMaskedRedString (int x, int y, const char *str)
{
	drawcharbatch_t batch;
	Draw_BeginCharacterBatch (&batch);
	while (*str)
	{
		unsigned char ch = (unsigned char)*str;
		if (ch < 128)
			ch += 128;
		Draw_BatchCharacter (&batch, x, y + 24, ch);
		str++;
		x += 8;
	}
	Draw_EndCharacterBatch (&batch);
}

// woods -- draw a string with text inside parentheses masked (the map bsp name)
static void Sbar_DrawStringMaskedParens (int x, int y, const char *str)
{
	qboolean masked = false;
	drawcharbatch_t batch;
	Draw_BeginCharacterBatch (&batch);
	while (*str)
	{
		unsigned char ch = (unsigned char)*str;
		if (ch == ')')
			masked = false;
		if (masked && ch < 128)
			ch += 128;
		Draw_BatchCharacter (&batch, x, y + 24, ch);
		if (ch == '(')
			masked = true;
		str++;
		x += 8;
	}
	Draw_EndCharacterBatch (&batch);
}

/*
===============
Sbar_DrawScrollString -- johnfitz

scroll the string inside a glscissor region -- woods added 5 pixel margins, etc
===============
*/
static void Sbar_DrawScrollStringEx (int x, int y, int width, const char *str, void (*drawfn)(int, int, const char *))
{
	float scale;
	double ofs;
	float frac;
	int strLen, totalLen, baseofs, left;

	scale = CLAMP (1.0f, scr_sbarscale.value, (float)glwidth / 320.0f);
	left = (x + 5) * scale;
	//if (cl.gametype != GAME_DEATHMATCH) // woods sbar now middle default
		left += (((float)glwidth - 320.0 * scale) / 2);

	glEnable (GL_SCISSOR_TEST);
	glScissor (left, 0, (width - 10) * scale, glheight);

	strLen = strlen(str) * 8;
	totalLen = strLen + 2 * 8;  // text width + " - " divider width (always > 0)

	ofs = realtime * 30.0;
	ofs -= floor (ofs / (double)totalLen) * (double)totalLen;
	baseofs = (int)ofs;
	frac = (float)(ofs - (double)baseofs);

	char qfylbullet[2] = { 133, '\0' }; // woods -- quake font yellow '*'

	glPushMatrix ();
	glTranslatef (-frac, 0.0f, 0.0f);
	drawfn (x - baseofs + 5, y, str);
	drawfn (x - baseofs + 5 + strLen, y, qfylbullet);
	drawfn (x - baseofs + 5 + totalLen, y, str);
	glPopMatrix ();

	glDisable (GL_SCISSOR_TEST);
}

void Sbar_DrawScrollString (int x, int y, int width, const char *str)
{
	Sbar_DrawScrollStringEx (x, y, width, str, Sbar_DrawString);
}

static void Sbar_DrawScrollMaskedRedString (int x, int y, int width, const char *str)
{
	Sbar_DrawScrollStringEx (x, y, width, str, Sbar_DrawMaskedRedString);
}

static void Sbar_DrawScrollMaskedParensString (int x, int y, int width, const char *str)
{
	Sbar_DrawScrollStringEx (x, y, width, str, Sbar_DrawStringMaskedParens);
}

/*
=============
Sbar_itoa
=============
*/
int Sbar_itoa (int num, char *buf)
{
	char	*str;
	int	pow10;
	int	dig;

	str = buf;

	if (num < 0)
	{
		*str++ = '-';
		num = -num;
	}

	for (pow10 = 10 ; num >= pow10 ; pow10 *= 10)
		;

	do
	{
		pow10 /= 10;
		dig = num/pow10;
		*str++ = '0'+dig;
		num -= dig*pow10;
	} while (pow10 != 1);

	*str = 0;

	return str-buf;
}


/*
=============
Sbar_DrawNum
=============
*/
static void Sbar_BatchNum (drawpicbatch_t *batch, int x, int y, int num, int digits, int color)
{
	char	str[12];
	char	*ptr;
	int	l, frame;

	num = q_min(999,num); //johnfitz -- cap high values rather than truncating number

	l = Sbar_itoa (num, str);
	ptr = str;
	if (l > digits)
		ptr += (l-digits);
	if (l < digits)
		x += (digits-l)*24;

	while (*ptr)
	{
		if (*ptr == '-')
			frame = STAT_MINUS;
		else
			frame = *ptr -'0';

		Sbar_BatchPic (batch, x, y, sb_nums[color][frame]); //johnfitz -- DrawTransPic is obsolete
		x += 24;
		ptr++;
	}
}

void Sbar_DrawNum (int x, int y, int num, int digits, int color)
{
	drawpicbatch_t pics;
	Draw_BeginPicBatch (&pics);
	Sbar_BatchNum (&pics, x, y, num, digits, color);
	Draw_EndPicBatch (&pics);
}

/*
===============
Sbar_SortFrags
===============
*/
void Sbar_SortFrags (qboolean ignorespecs)
{
	int		i, j, k;
	int		w1,w2;

// sort by frags
	scoreboardlines = 0;
	for (i = 0; i < cl.maxclients; i++)
	{
		if (cl.scores[i].name[0])
		{
			if (cl.scores[i].spectator==1 && ignorespecs)
				continue;
			fragsort[scoreboardlines] = i;
			scoreboardlines++;
		}
	}

	for (i = 0; i < scoreboardlines; i++)
	{
		for (j = 0; j < scoreboardlines - 1 - i; j++)
		{	//spike: adding this so spectators end up at the bottom.
			w1 = cl.scores[fragsort[j+0]].spectator!=1, w2 = cl.scores[fragsort[j+1]].spectator!=1;	//sort by spectatorness...
			if (w1==w2)
				w1 = cl.scores[fragsort[j+0]].frags, w2 = cl.scores[fragsort[j+1]].frags;		//then by frags
			if (w1 < w2)
			{
				k = fragsort[j];
				fragsort[j] = fragsort[j+1];
				fragsort[j+1] = k;
			}
		}
	}
}

/*
===============
Team Sorted Scoreboard -- woods #teamscoreboard
===============
*/

extern cvar_t scr_scoreboard_teamsort;

#define COLOR_NONE   0        /* "no team / orphan" */
#define COLOR_FREE  -99       /* legacy lone-wolf   */

typedef struct {
	int color;
	int score;
	int members[MAX_SCOREBOARD];
	int nmembers;
} team_t;

static int cmp_team_desc(const void* a, const void* b)
{
	const team_t* ta = a, * tb = b;
	return (tb->score - ta->score);            // descending
}
static int cmp_player_desc(const void* a, const void* b)
{
	const int ia = *(const int*)a;
	const int ib = *(const int*)b;
	return cl.scores[ib].frags - cl.scores[ia].frags;
}

static int cmp_team_asc(const void* a, const void* b) {
	const team_t* ta = (const team_t*)a;
	const team_t* tb = (const team_t*)b;
	return (ta->score - tb->score);
}

static int cmp_player_asc(const void* a, const void* b) {
	const int ia = *(const int*)a;
	const int ib = *(const int*)b;
	return cl.scores[ia].frags - cl.scores[ib].frags;
}

void Sbar_SortFrags_TeamOrder(qboolean sort_ascending)
{
	team_t teams[MAX_SCOREBOARD];
	int    nteams = 0;

	/* 1.  Build per-team buckets in one pass */
	for (int i = 0; i < cl.maxclients; ++i) {
		scoreboard_t* s = &cl.scores[i];
		if (!s->name[0] || s->spectator)
			continue;

		// Skip players with -99 frags - they're observers regardless of team color
		if (s->frags == -99)
			continue;

		int col = s->pants.basic;
		if (col == COLOR_NONE || col == COLOR_FREE)
			continue;                          // lone wolf -> later

		/* find / add team slot */
		int t;
		for (t = 0; t < nteams && teams[t].color != col; ++t);
		if (t == nteams) {
			if (nteams >= MAX_SCOREBOARD)      // defensive; should never hit
				continue;
			teams[t].color = col;
			teams[t].score = 0;
			teams[t].nmembers = 0;
			++nteams;
		}
		teams[t].members[teams[t].nmembers++] = i;
		teams[t].score += s->frags;
	}

	/* 2.  Sort teams by total score */
	if (sort_ascending) {
		qsort(teams, nteams, sizeof(team_t), cmp_team_asc);
	}
	else {
		qsort(teams, nteams, sizeof(team_t), cmp_team_desc);
	}

	/* 3.  Emit players team-by-team into fragsort[] */
	int n = 0;
	for (int t = 0; t < nteams && n < MAX_SCOREBOARD; ++t) {
		/* sort this slice by individual frags */
		if (sort_ascending) {
			qsort(teams[t].members, teams[t].nmembers, sizeof(int), cmp_player_asc);
		}
		else {
			qsort(teams[t].members, teams[t].nmembers, sizeof(int), cmp_player_desc);
		}

		int copy = teams[t].nmembers;
		if (n + copy > MAX_SCOREBOARD)
			copy = MAX_SCOREBOARD - n;

		memcpy(&fragsort[n], teams[t].members, copy * sizeof(int));
		n += copy;
	}

	/* 4.  Append lone-wolves (color 0 or -99) and spectators */
	for (int i = 0; i < cl.maxclients && n < MAX_SCOREBOARD; ++i) {
		scoreboard_t* s = &cl.scores[i];
		if (!s->name[0] || s->spectator)
			continue;

		// Handle non-spectator players with -99 frags (observers)
		if (s->frags == -99) {
			// Include them regardless of team color
		}
		// Handle lone wolves (non-team players)
		else {
		int col = s->pants.basic;
		if (col != COLOR_NONE && col != COLOR_FREE)
			continue;
		}

		/* insertion sort into existing ordered list */
		int pos;
		if (sort_ascending) {
			for (pos = 0; pos < n && cl.scores[fragsort[pos]].frags <= s->frags; ++pos);
		}
		else {
			for (pos = 0; pos < n && cl.scores[fragsort[pos]].frags >= s->frags; ++pos);
		}

		if (n < MAX_SCOREBOARD) {
			memmove(&fragsort[pos + 1],
				&fragsort[pos],
				(n - pos) * sizeof(int));
			fragsort[pos] = i;
			++n;
		}
	}

	// Then, handle spectators - always at bottom for descending, top for ascending
	for (int i = 0; i < cl.maxclients && n < MAX_SCOREBOARD; ++i) {
		scoreboard_t* s = &cl.scores[i];
		if (!s->name[0] || !s->spectator)
			continue;

		// Set spectator frags to -99 and color to 0
		s->frags = -99;
		s->pants.basic = 0;  // COLOR_NONE

		if (sort_ascending) {
			// For ascending order, add spectators at the beginning
			memmove(&fragsort[1], &fragsort[0], n * sizeof(int));
			fragsort[0] = i;
		}
		else {
			// For descending order, add spectators at the end
			fragsort[n] = i;
		}
		++n;
	}

	scoreboardlines = n;
}

qboolean Sbar_ShouldSortByTeam(void)
{
	if (cl.modtype != 1 && cl.modtype != 4) {
		return false;
	}

	char mode[16];
	char playmode[16];
	const char* mode_val;
	const char* playmode_val;
	const char* info_source;

	if (cl.modtype == 4) {
		if (cl.realviewentity < 1 || cl.realviewentity > MAX_SCOREBOARD) {
			return false;
		}
		info_source = CL_GetSafeRealViewEntityUserinfo();
	}
	else {
		info_source = cl.serverinfo;
	}

	mode_val = Info_GetKey(info_source, "mode", mode, sizeof(mode));
	if (!mode_val || mode_val[0] == '\0') {
		return false;
	}

	playmode_val = Info_GetKey(info_source, "playmode", playmode, sizeof(playmode));
	if (!playmode_val || playmode_val[0] == '\0') {
		return false;
	}

	// For CTF, sort by team unless playmode is "practice"
	if (!q_strcasecmp(mode_val, "ctf")) {
		if (q_strcasecmp(playmode_val, "practice")) // true if NOT practice
			return true;
		return false;
	}

	// For DM, sort by team only if playmode is "match"
	if (!q_strcasecmp(mode_val, "dm")) {
		if (!q_strcasecmp(playmode_val, "match"))
			return true;
		return false;
	}

	return false;
}

/*
===============
Sbar_SortFrags_Obs -- woods for vertical upwards sorting #observerhud
===============
*/
void Sbar_SortFrags_Obs(void)
{
	int		i, j, k;

// sort by frags
	scoreboardlines = 0;
	for (i = 0; i < cl.maxclients; i++)
	{
		if (cl.scores[i].name[0])
		{
			fragsort[scoreboardlines] = i;
			scoreboardlines++;
		}
	}

	for (i = 0; i < scoreboardlines; i++)
	{
		for (j = 0; j < scoreboardlines - 1 - i; j++)
		{
			if (cl.scores[fragsort[j]].frags > cl.scores[fragsort[j+1]].frags) // woods '>'
			{
				k = fragsort[j];
				fragsort[j] = fragsort[j+1];
				fragsort[j+1] = k;
			}
		}
	}
}

/* JPG - added this for teamscores in default status bar // woods #pqteam
==================
Sbar_SortTeamFrags
==================
*/
void Sbar_SortTeamFrags(void)
{
	int		i, j, k;

	// sort by frags
	scoreboardlines = 0;
	for (i = 0; i < 14; i++)
	{
		if (cl.teamscores[i].colors)
		{
			fragsort[scoreboardlines] = i;
			scoreboardlines++;
		}
	}

	for (i = 0; i < scoreboardlines; i++)
		for (j = 0; j < scoreboardlines - 1 - i; j++)
			if (cl.teamscores[fragsort[j]].frags < cl.teamscores[fragsort[j + 1]].frags)
			{
				k = fragsort[j];
				fragsort[j] = fragsort[j + 1];
				fragsort[j + 1] = k;
			}
}

int	Sbar_ColorForMap (int m)
{
	return m < 128 ? m + 8 : m + 8;
}

/*
===============
Sbar_SoloScoreboard -- johnfitz -- new layout
===============
*/
void Sbar_SoloScoreboard (void)
{
	char	str[256];
	int minutes, seconds, tens, units;
	int	min, smin, cmin;
	int	left, right;
	int	len, pl;
	Uint64 ticks;
	qboolean show_level_stats, show_map_description;

	show_level_stats = Host_MapHasLevelStats (cl.mapname,
		cl.stats[STAT_TOTALMONSTERS], cl.stats[STAT_TOTALSECRETS]);
	show_map_description = cl.gametype != GAME_DEATHMATCH && !show_level_stats;

	if (cl.gametype != GAME_DEATHMATCH)  // woods only in singleplayer
	{
		if (show_level_stats)
		{
			sprintf(str, "Kills: %i/%i", cl.stats[STAT_MONSTERS], cl.stats[STAT_TOTALMONSTERS]);
			left = 8 + strlen(str) * 8;
			Sbar_DrawString(8, 12, str);

			sprintf(str, "Secrets: %i/%i", cl.stats[STAT_SECRETS], cl.stats[STAT_TOTALSECRETS]);
			right = 312 - strlen(str) * 8;
			Sbar_DrawString(right, 12, str);

			if (!fitzmode)
			{
				q_snprintf(str, sizeof(str), "skill %i", (int)(skill.value + 0.5));
				Sbar_DrawString((left + right) / 2 - strlen(str) * 4, 12, str);
			}
		}
		else
		{
			// woods -- 2nd line shows the worldspawn description; if the map has
			// none, fall back to the bsp name so the line isn't left blank
			const char *desc = (cl.levelname[0] && Q_strcmp(cl.levelname, cl.mapname) != 0) ? cl.levelname : cl.mapname;
			len = (int)strlen (desc);
			if (len > 40)
				Sbar_DrawScrollString (0, 12, 320, desc);
			else
				Sbar_DrawString (160 - len*4, 12, desc);
		}
	}

	else // woods add various times + PL
	{

		ticks = SDL_GetTicks();
		pl = cl.pltotal;
		
		min = (int)((ticks - maptime) / 60000); // map connected time
		smin = (int)((ticks - mpservertime) / 60000);
		cmin = (int)(ticks / 60000); // client open time

		sprintf(str, "Map %i  Server %i  QSSM %i  PL %i", min, smin, cmin, pl);

		len = strlen(str);
		if (len > 40)
			Sbar_DrawScrollString(0, 12, 320, str);
		else
			M_Print(160 - len * 4, 37, str); // woods lets make this colored
	}

	if (!fitzmode)
	{ /* QuakeSpasm customization: */
		qboolean maskparens = false; // woods -- mask the map bsp name in ()

		if (show_map_description)
		{
			q_snprintf(str, sizeof(str), "%s", cl.mapname);
		}
		else if (cl.maxclients > 1)
		{
			char display_address[MAX_SERVER_ADDRESS_LEN];
			char qfylwdot[2] = { 133, '\0' }; // woods  -- quake font yellow dot
			NET_HostnameCache_FormatDisplay(lastmphost, net_hostport,
				display_address, sizeof(display_address));

			if (cl.levelname[0] && Q_strcmp(cl.levelname, cl.mapname) != 0)
			{
				q_snprintf(str, sizeof(str), "%s (%s) %s %s ", cl.levelname,
					cl.mapname, qfylwdot, display_address);
				maskparens = true;
			}
			else
				q_snprintf(str, sizeof(str), "%s %s %s ", cl.mapname,
					qfylwdot, display_address);
		}
		else
		{
			if (cl.levelname[0] && Q_strcmp(cl.levelname, cl.mapname) != 0)
			{
				q_snprintf (str, sizeof(str), "%s (%s)", cl.levelname, cl.mapname);
				maskparens = true;
			}
			else
				q_snprintf (str, sizeof(str), "%s", cl.mapname);
		}
		len = strlen (str);
		if (len > 40)
		{
			if (show_map_description)
				Sbar_DrawScrollMaskedRedString (0, 4, 320, str);
			else if (maskparens)
				Sbar_DrawScrollMaskedParensString (0, 4, 320, str);
			else
				Sbar_DrawScrollString (0, 4, 320, str);
		}
		else
		{
			if (show_map_description)
				Sbar_DrawMaskedRedString (160 - len*4, 4, str);
			else if (maskparens)
				Sbar_DrawStringMaskedParens (160 - len*4, 4, str);
			else
				Sbar_DrawString (160 - len*4, 4, str);
		}
		return;
	}
	minutes = cl.time / 60;
	seconds = cl.time - 60*minutes;
	tens = seconds / 10;
	units = seconds - 10*tens;
	sprintf (str,"%i:%i%i", minutes, tens, units);
	Sbar_DrawString (160 - strlen(str)*4, 12, str);

	len = q_strlcpy (str, cl.levelname[0] ? cl.levelname : cl.mapname, sizeof(str)); // woods iw
	if (len > 40)
		Sbar_DrawScrollString (0, 4, 320, str); // woods iw
	else
		Sbar_DrawString (160 - len*4, 4, str); // woods iw
}

/*
===============
Sbar_DrawScoreboard
===============
*/
void Sbar_DrawScoreboard (void)
{
	Sbar_SoloScoreboard ();
	if (Sbar_ShouldDrawMultiplayerScoreboard()) // woods coop support (sleeper) -- joequake/qrack
		Sbar_DeathmatchOverlay ();
}

//=============================================================================

static void Sbar_BatchAmmoCount (drawcharbatch_t *batch, int x, int y, int count)
{
	count = CLAMP (0, count, 999);
	if (count >= 100)
		Draw_BatchCharacter (batch, x, y, 18 + count / 100);
	if (count >= 10)
		Draw_BatchCharacter (batch, x + 8, y, 18 + count / 10 % 10);
	Draw_BatchCharacter (batch, x + 16, y, 18 + count % 10);
}

/*
===============
Sbar_DrawInventory
===============
*/
void Sbar_DrawInventory (void)
{
	int	i;
	drawcharbatch_t ammo;
	drawpicbatch_t pics;
	float	time;
	int	flashon;

	if (rogue)
	{
		if ( cl.stats[STAT_ACTIVEWEAPON] >= RIT_LAVA_NAILGUN )
			Sbar_DrawPicAlpha (0, -24, rsb_invbar[0], scr_sbaralpha.value); //johnfitz -- scr_sbaralpha
		else
			Sbar_DrawPicAlpha (0, -24, rsb_invbar[1], scr_sbaralpha.value); //johnfitz -- scr_sbaralpha
	}
	else
	{
		Sbar_DrawPicAlpha (0, -24, sb_ibar, scr_sbaralpha.value); //johnfitz -- scr_sbaralpha
	}

// weapons
	Draw_BeginPicBatch (&pics);
	for (i = 0; i < 7; i++)
	{
		if (cl.items & (IT_SHOTGUN<<i) )
		{
			time = cl.item_gettime[i];
			flashon = (int)((cl.time - time)*10);
			if (flashon < 0)
			{	//wait what? it happened in the future? no no no!
				time = 0;
				cl.item_gettime[i] = cl.time;
			}
			if (flashon >= 10)
			{
				if ( cl.stats[STAT_ACTIVEWEAPON] == (IT_SHOTGUN<<i)  )
					flashon = 1;
				else
					flashon = 0;
			}
			else
				flashon = (flashon%5) + 2;

			Sbar_BatchPic (&pics, i*24, -16, sb_weapons[flashon][i]);

			if (flashon > 1)
				sb_updates = 0;		// force update to remove flash
		}
	}

// MED 01/04/97
// hipnotic weapons
	if (hipnotic)
	{
		int grenadeflashing = 0;
		for (i = 0; i < 4; i++)
		{
			if (cl.items & (1<<hipweapons[i]))
			{
				time = cl.item_gettime[hipweapons[i]];
				flashon = (int)((cl.time - time)*10);
				if (flashon >= 10)
				{
					if (cl.stats[STAT_ACTIVEWEAPON] == (1<<hipweapons[i]))
						flashon = 1;
					else
						flashon = 0;
				}
				else
					flashon = (flashon%5) + 2;

				// check grenade launcher
				if (i == 2)
				{
					if (cl.items & HIT_PROXIMITY_GUN)
					{
						if (flashon)
						{
							grenadeflashing = 1;
							Sbar_BatchPic (&pics, 96, -16, hsb_weapons[flashon][2]);
						}
					}
				}
				else if (i == 3)
				{
					if (cl.items & (IT_SHOTGUN<<4))
					{
						if (flashon && !grenadeflashing)
						{
							Sbar_BatchPic (&pics, 96, -16, hsb_weapons[flashon][3]);
						}
						else if (!grenadeflashing)
						{
							Sbar_BatchPic (&pics, 96, -16, hsb_weapons[0][3]);
						}
					}
					else
						Sbar_BatchPic (&pics, 96, -16, hsb_weapons[flashon][4]);
				}
				else
					Sbar_BatchPic (&pics, 176 + (i*24), -16, hsb_weapons[flashon][i]);

				if (flashon > 1)
					sb_updates = 0;	// force update to remove flash
			}
		}
	}

	if (rogue)
	{
    // check for powered up weapon.
		if ( cl.stats[STAT_ACTIVEWEAPON] >= RIT_LAVA_NAILGUN )
		{
			for (i=0;i<5;i++)
			{
				if (cl.stats[STAT_ACTIVEWEAPON] == (RIT_LAVA_NAILGUN << i))
				{
					Sbar_BatchPic (&pics, (i+2)*24, -16, rsb_weapons[i]);
				}
			}
		}
	}
	Draw_EndPicBatch (&pics);

// ammo counts
	Draw_BeginCharacterBatch (&ammo);
	for (i = 0; i < 4; i++)
		Sbar_BatchAmmoCount (&ammo, 10 + 48 * i, 0, cl.stats[STAT_SHELLS + i]);
	Draw_EndCharacterBatch (&ammo);

	flashon = 0;
	// items
	Draw_BeginPicBatch (&pics);
	for (i = 0; i < 6; i++)
	{
		if (cl.items & (1<<(17+i)))
		{
			time = cl.item_gettime[17+i];
			if (time && time > cl.time - 2 && flashon)
			{	// flash frame
				sb_updates = 0;
			}
			else
			{
				//MED 01/04/97 changed keys
				if (!hipnotic || (i > 1))
				{
					Sbar_BatchPic (&pics, 192 + i*16, -16, sb_items[i]);
				}
			}
			if (time && time > cl.time - 2)
				sb_updates = 0;
		}
	}
	//MED 01/04/97 added hipnotic items
	// hipnotic items
	if (hipnotic)
	{
		for (i = 0; i < 2; i++)
		{
			if (cl.items & (1<<(24+i)))
			{
				time = cl.item_gettime[24+i];
				if (time && time > cl.time - 2 && flashon )
				{	// flash frame
					sb_updates = 0;
				}
				else
				{
					Sbar_BatchPic (&pics, 288 + i*16, -16, hsb_items[i]);
				}
				if (time && time > cl.time - 2)
					sb_updates = 0;
			}
		}
	}

	if (rogue)
	{
	// new rogue items
		for (i = 0; i < 2; i++)
		{
			if (cl.items & (1<<(29+i)))
			{
				time = cl.item_gettime[29+i];
				if (time && time > cl.time - 2 && flashon)
				{	// flash frame
					sb_updates = 0;
				}
				else
				{
					Sbar_BatchPic (&pics, 288 + i*16, -16, rsb_items[i]);
				}
				if (time && time > cl.time - 2)
					sb_updates = 0;
			}
		}
	}
	else
	{
	// sigils
		if (!cls.demoplayback) // woods #demopercent (Baker Fitzquake Mark V) -- make room for demo %
		for (i = 0; i < 4; i++)
		{
			if (cl.items & (1u<<(28+i)))
			{
				time = q_max (cl.item_gettime[28+i], cl.spawntime);
				if (time && time > cl.time - 2 && flashon)
				{	// flash frame
					sb_updates = 0;
				}
				else
					Sbar_BatchPic (&pics, 320-32 + i*8, -16, sb_sigil[i]);
				if (time && time > cl.time - 2)
					sb_updates = 0;
			}
		}
	}
	Draw_EndPicBatch (&pics);
}

/*
===============
Sbar_DrawInventory_QW -- github.com/bangstk/Quakespasm // woods #sbarstyles
===============
*/
void Sbar_DrawInventory_QW (void)
{
	int	i, ammo_x;
	drawcharbatch_t ammo;
	drawpicbatch_t pics;
	drawsubpic_t backgrounds[4];
	float	time;
	int	flashon;
	int extraguns = 2 * hipnotic;
	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);
	qpic_t *pic, *background;
	qboolean has_ibar2;
	float background_alpha;

	if (clampedSbar == 3)
		GL_SetCanvas(CANVAS_IBAR_QWQE);
	else
		GL_SetCanvas(CANVAS_IBAR_QW);

	if (!sb_ibar2_checked)
	{
		sb_ibar2_checked = true;
		sb_ibar2_pic = COM_FileExists ("gfx/ibar2.lmp", NULL) ? Draw_CachePic ("gfx/ibar2.lmp") : NULL;
	}
	pic = sb_ibar2_pic;
	has_ibar2 = (pic != NULL);
	ammo_x = !scr_sbaralphaqwammo.value && !has_ibar2 ? 17 : 9;

	//for qw hud, ammo backgrounds
	if (rogue)
	{
		background = rsb_invbar[cl.stats[STAT_ACTIVEWEAPON] < RIT_LAVA_NAILGUN];
		background_alpha = scr_sbaralpha.value;
	}
	else
	{
		background = !scr_sbaralphaqwammo.value && pic ? pic : sb_ibar;
		background_alpha = scr_sbaralphaqwammo.value || pic ? 1.0f : 0.0f;
	}
	for (i = 0; i < 4; i++)
	{
		backgrounds[i] = (drawsubpic_t) {
			rogue ? 0 : 2, 144 + 11 * i, (rogue ? 1 : 3) + 48 * i,
			0, rogue ? 44 : 42, 11
		};
	}
	Sbar_DrawSubPicsAlpha (background, backgrounds, countof(backgrounds), background_alpha);

	// weapons
	Draw_BeginPicBatchAlpha (&pics, scr_sbaralpha.value);
	for (i = 0; i < 7; i++)
	{
		if (cl.items & (IT_SHOTGUN << i))
		{
			time = cl.item_gettime[i];
			flashon = (int)((cl.time - time) * 10);
			if (flashon >= 10)
			{
				if (cl.stats[STAT_ACTIVEWEAPON] == (IT_SHOTGUN << i))
					flashon = 1;
				else
					flashon = 0;
			}
			else
				flashon = (flashon % 5) + 2;

			Sbar_BatchPic (&pics, 20, 32 + i * 16 - (16 * extraguns) - 24, sb_weapons[flashon][i]);

			if (flashon > 1)
				sb_updates = 0;		// force update to remove flash
		}
	}

	// MED 01/04/97
	// hipnotic weapons
	if (hipnotic)
	{
		int grenadeflashing = 0;
		for (i = 0; i < 4; i++)
		{
			if (cl.items & (1 << hipweapons[i]))
			{
				time = cl.item_gettime[hipweapons[i]];
				flashon = (int)((cl.time - time) * 10);
				if (flashon >= 10)
				{
					if (cl.stats[STAT_ACTIVEWEAPON] == (1 << hipweapons[i]))
						flashon = 1;
					else
						flashon = 0;
				}
				else
					flashon = (flashon % 5) + 2;

				// check grenade launcher
				if (i == 2)
				{
					if (cl.items & HIT_PROXIMITY_GUN)
					{
						if (flashon)
						{
							grenadeflashing = 1;
							Sbar_BatchPic (&pics, 20, 40, hsb_weapons[flashon][2]);
						}
					}
				}
				else if (i == 3)
				{
					if (cl.items & (IT_SHOTGUN << 4))
					{
						if (flashon && !grenadeflashing)
						{
							Sbar_BatchPic (&pics, 20, 40, hsb_weapons[flashon][3]);
						}
						else if (!grenadeflashing)
						{
							Sbar_BatchPic (&pics, 20, 40, hsb_weapons[0][3]);
						}
					}
					else
						Sbar_BatchPic (&pics, 20, 40, hsb_weapons[flashon][4]);
				}
				else
					Sbar_BatchPic (&pics, 20, (i + 7) * 16 - 24, hsb_weapons[flashon][i]);

				if (flashon > 1)
					sb_updates = 0;	// force update to remove flash
			}
		}
	}

	if (rogue)
	{
		// check for powered up weapon.
		if (cl.stats[STAT_ACTIVEWEAPON] >= RIT_LAVA_NAILGUN)
		{
			for (i = 0;i < 5;i++)
			{
				if (cl.stats[STAT_ACTIVEWEAPON] == (RIT_LAVA_NAILGUN << i))
				{
					Sbar_BatchPic (&pics, 20, (i + 2) * 16 - 24 + 32, rsb_weapons[i]);
				}
			}
		}
	}
	Draw_EndPicBatch (&pics);
	
	// ammo counts
	Draw_BeginCharacterBatch (&ammo);
	for (i = 0; i < 4; i++)
		Sbar_BatchAmmoCount (&ammo, ammo_x, 144 + 11 * i, cl.stats[STAT_SHELLS + i]);
	Draw_EndCharacterBatch (&ammo);

	GL_SetCanvas(CANVAS_SBAR);

	if (clampedSbar == 3)
		return;

	flashon = 0;
	// items
	Draw_BeginPicBatch (&pics);
	for (i = 0; i < 6; i++)
	{
		if (cl.items & (1 << (17 + i)))
		{
			time = cl.item_gettime[17 + i];
			if (time && time > cl.time - 2 && flashon)
			{	// flash frame
				sb_updates = 0;
			}
			else
			{
				//MED 01/04/97 changed keys
				if (!hipnotic || (i > 1))
				{
					Sbar_BatchPic (&pics, 192 + i * 16, -16, sb_items[i]);
				}
			}
			if (time && time > cl.time - 2)
				sb_updates = 0;
		}
	}
	//MED 01/04/97 added hipnotic items
	// hipnotic items
	if (hipnotic)
	{
		for (i = 0; i < 2; i++)
		{
			if (cl.items & (1 << (24 + i)))
			{
				time = cl.item_gettime[24 + i];
				if (time && time > cl.time - 2 && flashon)
				{	// flash frame
					sb_updates = 0;
				}
				else
				{
					Sbar_BatchPic (&pics, 288 + i * 16, -16, hsb_items[i]);
				}
				if (time && time > cl.time - 2)
					sb_updates = 0;
			}
		}
	}

	if (rogue)
	{
		// new rogue items
		for (i = 0; i < 2; i++)
		{
			if (cl.items & (1 << (29 + i)))
			{
				time = cl.item_gettime[29 + i];
				if (time && time > cl.time - 2 && flashon)
				{	// flash frame
					sb_updates = 0;
				}
				else
				{
					Sbar_BatchPic (&pics, 288 + i * 16, -16, rsb_items[i]);
				}
				if (time && time > cl.time - 2)
					sb_updates = 0;
			}
		}
	}
	else
	{
		// sigils
		if (!cls.demoplayback) // woods #demopercent (Baker Fitzquake Mark V) -- make room for demo %
			for (i = 0; i < 4; i++)
			{
				if (cl.items & (1u << (28 + i)))
				{
					time = q_max (cl.item_gettime[28 + i], cl.spawntime);
					if (time && time > cl.time - 2 && flashon)
					{	// flash frame
						sb_updates = 0;
					}
					else
						Sbar_BatchPic (&pics, 320 - 32 + i * 8, -16, sb_sigil[i]);
					if (time && time > cl.time - 2)
						sb_updates = 0;
				}
			}
	}
	Draw_EndPicBatch (&pics);
	GL_SetCanvas(CANVAS_SBAR);
}

/*
===============
Sbar_DrawInventory_QE -- woods - keys and runes only #qehud
===============
*/
void Sbar_DrawInventory_QE (void)
{
	int	i, x, y;
	drawpicbatch_t pics;

	GL_SetCanvas(CANVAS_BOTTOMRIGHTQE);
	
	// keys

	x = 288;
	y = 120;

	if (!scr_sbarshowqeammo.value)
		y -= 24;

	Draw_BeginPicBatch (&pics);
	for (i = 0; i < 2; i++)
	{
		if (cl.items & (IT_KEY1 << i))
		{
			Sbar_BatchPic (&pics, x, y, sb_items[i]);
			x -= sb_items[i]->width;
		}
	}

	// sigils

	if (!(cl.items & IT_KEY1) && !(cl.items & IT_KEY2)) // no keys
		x = 296;
	else if ((cl.items & IT_KEY1) && (cl.items & IT_KEY2)) // both keys
		x = 256;
	else
		x = 272; // one key

	for (i = 0; i < 4; i++)
	{
		if (cl.items & (IT_SIGIL1 << i))
		{
			Sbar_BatchPic (&pics, x, y, sb_sigil[i]);
			x -= sb_sigil[i]->width;
		}
	}
	Draw_EndPicBatch (&pics);
	GL_SetCanvas(CANVAS_SBAR);
}

//=============================================================================

/*===============
IsOneVsOneMatch -- detect if match is 1v1 match #detectmatch
============== */
qboolean IsOneVsOneMatch (void)
{
	const int TEAM_RED = 4;
	const int TEAM_BLUE = 13;

	int redTeamCount = 0;
	int blueTeamCount = 0;

	for (int i = 0; i < scoreboardlines; i++)
	{
		int playerIndex = fragsort[i];
		scoreboard_t* score = &cl.scores[playerIndex];

		if (score->name[0] == '\0') // Skip entries with empty names
			continue;

		if (score->pants.basic == TEAM_RED) // Count players based on their team
		{
			redTeamCount++;
		}
		else if (score->pants.basic == TEAM_BLUE)
		{
			blueTeamCount++;
		}
	}

	int totalTeamPlayers = redTeamCount + blueTeamCount;

	return (totalTeamPlayers <= 2); // accounts for scenarios where a player might leave
}

/*===============
AreTeamsEven -- check if teams have equal player counts #smartstatus
============== */
static qboolean AreTeamsEven (void)
{
	int team_counts[14] = {0}; // colors 1-13
	int nteams = 0;
	int first_count = 0;

	for (int i = 0; i < cl.maxclients; i++)
	{
		scoreboard_t *s = &cl.scores[i];

		if (!s->name[0] || s->spectator)
			continue;
		if (s->frags == -99)
			continue;

		int col = s->pants.basic;
		if (col < 1 || col > 13)
			continue;

		team_counts[col]++;
	}

	for (int i = 1; i <= 13; i++)
	{
		if (team_counts[i] > 0)
		{
			nteams++;
			if (first_count == 0)
				first_count = team_counts[i];
			else if (team_counts[i] != first_count)
				return false; // uneven
		}
	}

	return (nteams >= 2);
}

/*===============
Sbar_IsLastUnready -- the teams are even and only the local player is not ready #smartstatus
============== */
qboolean Sbar_IsLastUnready (void)
{
	int unready = -1;

	if ((cl.modtype != 1 && cl.modtype != 4) || !cl.teamgame || cl.matchinp || !cl.notobserver)
		return false;

	for (int i = 0; cl.scores && i < cl.maxclients; i++)
	{
		const scoreboard_t *s = &cl.scores[i];

		if (s->name[0] && !s->spectator && s->frags != -99 && s->pants.basic >= 1 &&
			!CL_ScoreboardNameHasReadyStatus(s->name))
		{
			if (i != cl.realviewentity - 1)
				return false;
			unready = i;
		}
	}

	return unready >= 0 && AreTeamsEven();
}

/*===============
Sbar_GetMatchClock -- the ProQuake/CRMod match clock exactly as the classic
status bar shows it in its frag slot. Shared with CSQC (serverkey "pq_clock*")
so a custom HUD and the engine bar can never disagree.
============== */
qboolean Sbar_GetMatchClock (sbar_matchclock_t *clock)
{
	extern qboolean crxintermission; // woods #crxintermission
	int match_time;

	memset (clock, 0, sizeof(*clock));
	if (cl.minutes == 255)
		return false;

	if (cl.minutes == 254)
	{
		clock->kind = SBAR_CLOCK_SUDDENDEATH;
		clock->warn = true;
	}
	else if (cl.minutes || cl.seconds)
	{
		if (cl.seconds >= 128)
		{
			clock->kind = SBAR_CLOCK_PREMATCH;
			clock->seconds = cl.seconds - 128;
		}
		else
		{
			if (cl.match_pause_time)
				match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.match_pause_time - cl.last_match_time));
			else
				match_time = ceil(60.0 * cl.minutes + cl.seconds - (cl.time - cl.last_match_time));
			clock->kind = SBAR_CLOCK_REMAINING;
			clock->minutes = q_max(0, floor(match_time / 60));
			clock->seconds = q_max(0, match_time - 60 * floor(match_time / 60));
			clock->warn = !clock->minutes; // final minute
			if (SCR_GetCRMod7CountupTime(&match_time))
			{
				clock->kind = SBAR_CLOCK_ELAPSED;
				clock->minutes = match_time / 60;
				clock->seconds = match_time - 60 * clock->minutes;
			}
		}
	}
	else
	{
		clock->kind = SBAR_CLOCK_ELAPSED;
		clock->minutes = cl.time / 60;
		clock->seconds = cl.time - 60 * clock->minutes;
		clock->minutes = clock->minutes & 511;
		if (crxintermission) // woods #crxintermission
			clock->minutes = clock->seconds = 0;
	}
	return true;
}

/*===============
Sbar_DrawFrags -- for proquake, HEAVILY modified (draws match time, and teamscores) replace this entire function // woods #pqteam
============== */
void Sbar_DrawFrags(void)
{
	int				i, k, l;
	int				top, bottom;
	int				numscores;
	int				x, f;
	char			num[20];
	scoreboard_t* s;
	int				teamscores, colors, mask; // JPG - added these
	sbar_matchclock_t	clock;

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);
	
	if (clampedSbar > 1) // woods #sbarstyles
		return;
	
	// JPG - check to see if we should sort teamscores instead
	teamscores = cl.teamgame;

	if (teamscores)
		Sbar_SortTeamFrags();
	else
		Sbar_SortFrags (false);

	// draw the text
	l = scoreboardlines <= 4 ? scoreboardlines : 4;

	x = 23;

	// display match clock
	// 
	// JPG - check to see if we need to draw the timer
	if (Sbar_GetMatchClock(&clock))
	{
		if (l > 2)
			l = 2;
		mask = clock.warn ? 128 : 0;
		if (clock.kind == SBAR_CLOCK_SUDDENDEATH)
			strcpy(num, "    SD");
		else if (clock.kind == SBAR_CLOCK_PREMATCH)
			sprintf(num, " -0:%02d", clock.seconds);
		else
			sprintf(num, "%3d:%02d", clock.minutes, clock.seconds);

		{
			drawcharbatch_t chars;
			Draw_BeginCharacterBatch (&chars);
			for (i = 0; i < 6; i++)
				Draw_BatchCharacter (&chars, ((x + 9 + i) * 8)+3, 0, num[i] + mask);
			Draw_EndCharacterBatch (&chars);
		}
	}

	// display frag/team colors

	if (teamscores)
	{
		for (i = 0; i < l; i++)
		{
			drawcharbatch_t chars;
			k = fragsort[i];
			colors = cl.teamscores[k].colors;

			top = (colors & 15) << 4;
			bottom = (colors & 15) << 4;

			Draw_Fill((((x + 1) * 8) + 2), 1, 28, 4, top + 8, 1);
			Draw_Fill((((x + 1) * 8) + 2), 5, 28, 3, bottom + 8, 1);

			f = cl.teamscores[k].frags;

			// draw number
			sprintf (num, "%3i", f);
			Draw_BeginCharacterBatch (&chars);
			Draw_BatchCharacter (&chars, ((x + 1) * 8) + 4, 0, num[0]);
			Draw_BatchCharacter (&chars, ((x + 2) * 8) + 4, 0, num[1]);
			Draw_BatchCharacter (&chars, ((x + 3) * 8) + 4, 0, num[2]);

			if ((teamscores && bottom == (cl.scores[cl.viewentity - 1].pants.basic & 15) << 4) || (!teamscores && (k == cl.viewentity - 1)))
			{
				Draw_BatchCharacter (&chars, (x) * 8 + 5, 0, 16);
				Draw_BatchCharacter (&chars, (x + 4) * 8 + 1, 0, 17);
			}
			Draw_EndCharacterBatch (&chars);

			x += 4;
		}
	}
	else
	{ 
		// draw the text
		numscores = q_min(scoreboardlines, 2); // woods only show 2 scores to make room for clock

		for (i = 0, x = 184; i < numscores; i++, x += 32)
		{
			drawcharbatch_t chars;
			s = &cl.scores[fragsort[i]];
			if (!s->name[0])
				continue;

			// top color
			Draw_FillPlayer (x + 10, 1, 28, 4, s->shirt, 1);

			// bottom color
			Draw_FillPlayer (x + 10, 5, 28, 3, s->pants, 1);

			// number
			sprintf(num, "%3i", s->frags);
			Draw_BeginCharacterBatch (&chars);
			Draw_BatchCharacter (&chars, x + 12, 0, num[0]);
			Draw_BatchCharacter (&chars, x + 20, 0, num[1]);
			Draw_BatchCharacter (&chars, x + 28, 0, num[2]);

			// brackets
			if (fragsort[i] == cl.viewentity - 1)
			{
				Draw_BatchCharacter (&chars, x + 6, 0, 16);
				Draw_BatchCharacter (&chars, x + 32, 0, 17);
			}
			Draw_EndCharacterBatch (&chars);
		}

	}
}

extern cvar_t scr_showfps; // woods #showrecord
extern cvar_t scr_clock; // woods #showrecord

/*
===============
Sbar_DrawRecord -- woods #showrecord
===============
*/

void Sbar_DrawRecord(void)
{
	int x,y;

	y = 0;
	x = 0;

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	if (scr_viewsize.value >= 130)
		return;

	if (clampedSbar == 1)
	{
		GL_SetCanvas(CANVAS_SBAR);

		if (scr_viewsize.value <= 100)
			y = 4;
		else
			return;
		Draw_Fill(315, y, 1, 1, 249, 1);
	}

	if (clampedSbar == 2)
	{
		if (scr_viewsize.value >= 110)
			return;

		GL_SetCanvas(CANVAS_BOTTOMRIGHTQE);

		x = 316;
		y = 156;
		Draw_Fill(x, y, 1, 1, 249, 1);
	}

	if (clampedSbar == 3)
	{
		GL_SetCanvas(CANVAS_BOTTOMRIGHTQE);

		if (scr_viewsize.value >= 110)
			return;

		x = 302;
		y = 119;



		Draw_Fill(x, y, 1, 1, 249, 1);
	}
}

/*
===============
Powerup overlays on the HUD face that fade from top to bottom as time expires. woods -- #powerupbars
Each powerup has its own colored overlay (blue for quad, red for pent, white for ring)
that blend together when multiple powerups are active. Let's obsevers know how much powerup time left
===============
*/

#define POWERUP_DURATION 30.5
#define SEGMENTS 24        // Number of segments (same as height)
#define SEGMENT_TIME (POWERUP_DURATION / SEGMENTS)  // Time per segment

static void UpdatePowerupTime (int current_items, int previous_items, int item_flag,
	const char* timer_name, double* time_var,
	const struct itemtimer_s* timers, float time_window)
	{
	if (current_items & item_flag)
	{
		if (!(previous_items & item_flag))
		{
			// Find the most recent timer for this powerup
			double newest_time = 0;
			for (const struct itemtimer_s* timer = timers; timer; timer = timer->next)
			{
				if (!strcmp(timer->timername, timer_name) &&
					(cl.time - timer->start) <= POWERUP_DURATION)
				{
					if (timer->start > newest_time)
						newest_time = timer->start;
				}
			}

			// Use the existing timer if found, otherwise use current time
			*time_var = newest_time > 0 ? newest_time : cl.time;
		}
		else if (*time_var > 0)
		{
			// ... existing refresh check code ...
			for (const struct itemtimer_s* timer = timers; timer; timer = timer->next)
			{
				if (!strcmp(timer->timername, timer_name) &&
					(cl.time - timer->start) <= time_window)
				{
					*time_var = timer->start;
					break;
		}
			}
		}
	}
		else
		{
		*time_var = 0;
		}
	}

void Sbar_PowerupChanged (void)
{
	int playernum = cl.viewentity - 1;
	if (!cl.scores || playernum < 0 || playernum >= cl.maxclients || playernum >= MAX_SCOREBOARD)
		return;

	const float TIME_WINDOW = 20.0f / 72.0f;
	scoreboard_t* player = &cl.scores[playernum];
	static int previous_items = 0;

	// Update each powerup
	UpdatePowerupTime(player->tinfo.items, previous_items, IT_QUAD, "quad",
		&player->tinfo.quad_time, cl.itemtimers, TIME_WINDOW);

	UpdatePowerupTime(player->tinfo.items, previous_items, IT_INVULNERABILITY, "pent",
		&player->tinfo.pent_time, cl.itemtimers, TIME_WINDOW);

	UpdatePowerupTime(player->tinfo.items, previous_items, IT_INVISIBILITY, "ring",
		&player->tinfo.ring_time, cl.itemtimers, TIME_WINDOW);

	previous_items = player->tinfo.items;
	}

static void Draw_PowerupSegments(int x, int y, double start_time, float alpha,
	const char* color_str)
	{
	float elapsed = cl.time - start_time;
	if (elapsed <= POWERUP_DURATION) {
		float segment_height = 24.0f / SEGMENTS;
		int current_segment = (int)(elapsed / SEGMENT_TIME);
		float segment_elapsed = fmod(elapsed, SEGMENT_TIME);

		for (int i = current_segment; i < SEGMENTS; i++) {
			float fade_alpha = (i == current_segment)
				? alpha * (1.0 - (segment_elapsed / SEGMENT_TIME))
				: alpha;

			Draw_FillPlayer(x,
				y + (i * segment_height),
				24,
				ceil(segment_height),
				CL_PLColours_Parse(color_str),
				fade_alpha);
	}
	}
}

static void Draw_PowerupOverlays(int x, int y)
	{
	
	if (!((int)scr_obsitems.value & OBSITEMS_HUD))
		return;
	
	float ring_alpha = 0.25;
	float base_alpha = 0.4;

	int playernum = cl.viewentity - 1;
	if (!cl.scores || playernum < 0 || playernum >= cl.maxclients || playernum >= MAX_SCOREBOARD)
		return;

	if (cl.modtype == 1 && cl.notobserver)
		return;

	if (cl.eyecam)
	{
	scoreboard_t* player = &cl.scores[playernum];

	// Draw powerup overlays in order: ring (white), pent (red), quad (blue)
	if (player->tinfo.ring_time > 0)
		Draw_PowerupSegments(x, y, player->tinfo.ring_time, ring_alpha, "0xFFFFFF");

	if (player->tinfo.pent_time > 0)
		Draw_PowerupSegments(x, y, player->tinfo.pent_time, base_alpha, "0xb00000");

	if (player->tinfo.quad_time > 0)
		Draw_PowerupSegments(x, y, player->tinfo.quad_time, base_alpha, "0x0202cf");
	}
}

static qpic_t *Sbar_PowerupFacePic (void)
{
	int items = cl.items;

	if (cl.stats[STAT_HEALTH] <= 0)
		return NULL;

	if ((items & (IT_INVISIBILITY | IT_INVULNERABILITY | IT_QUAD))
		== (IT_INVISIBILITY | IT_INVULNERABILITY | IT_QUAD)
		&& sb_face_invis_quad_invuln)
		return sb_face_invis_quad_invuln;

	if ((items & (IT_INVULNERABILITY | IT_QUAD)) == (IT_INVULNERABILITY | IT_QUAD)
		&& sb_face_quad_invuln)
		return sb_face_quad_invuln;

	if ((items & (IT_INVISIBILITY | IT_QUAD)) == (IT_INVISIBILITY | IT_QUAD)
		&& sb_face_invis_quad)
		return sb_face_invis_quad;

	if ((items & (IT_INVISIBILITY | IT_INVULNERABILITY))
		== (IT_INVISIBILITY | IT_INVULNERABILITY)
		&& sb_face_invis_invuln)
		return sb_face_invis_invuln;

	if (items & IT_QUAD)
		return sb_face_quad;
	if (items & IT_INVISIBILITY)
		return sb_face_invis;
	if (items & IT_INVULNERABILITY)
		return sb_face_invuln;

	return NULL;
}

/*
===============
Sbar_DrawFace
===============
*/
void Sbar_DrawFace (void)
{
	int f;
	qpic_t* face_pic;

	// Call our powerup state change function
	Sbar_PowerupChanged();

	face_pic = Sbar_PowerupFacePic();
	if (!face_pic)
	{
		// Regular face selection based on health
		f = cl.stats[STAT_HEALTH] / 20;
		f = bound(0, f, 4);

		if (cl.time <= cl.faceanimtime)
			face_pic = sb_faces[f][1];
		else
			face_pic = sb_faces[f][0];
	}

	// Draw the base face
	Sbar_DrawPic(112, 0, face_pic);

	// Handle damage hue first (highest priority)
	if (cl.time <= cl.faceanimtime && cl_damagehue.value && cl_damagehuecolor.value)
	{
		plcolour_t color = CL_PLColours_Parse(cl_damagehuecolor.string);
		Draw_FillPlayer(112, 24, 24, 24, color, 0.2);
		return;
	}

	Draw_PowerupOverlays(112, 24);
}

/*
===============
Sbar_DrawFace_Team -- woods to color face in sbar when on a match team #teamface
===============
*/

void Sbar_DrawFace_Team (void)
{
	if (!scr_sbarfacecolor.value)
		return;

	if (!cl.scores || cl.viewentity < 1 || cl.viewentity > cl.maxclients)
		return;
	
	int color;

	color = cl.scores[cl.viewentity - 1].pants.basic; // get color 0-13
	color = Sbar_ColorForMap((color & 15) << 4); // translate to proper drawfill color

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);

	if (clampedSbar == 3 && scr_viewsize.value <= 110)
		{
			GL_SetCanvas(CANVAS_BOTTOMLEFTQE);
			Draw_Fill(18, 164, 23, 1, color, .7); // top
			Draw_Fill(18, 187, 23, 1, color, .7); // bottom

			Draw_Fill(18, 164, 1, 24, color, .7); // left
			Draw_Fill(41, 164, 1, 24, color, .7);  // right
		}

	if (sb_showscores == true)
		return;

	if (scr_viewsize.value <= 110 && clampedSbar != 3)
	{
		{
			GL_SetCanvas(CANVAS_SBAR);

			Draw_Fill(111, 24, 1, 25, color, .7); // left
			Draw_Fill(136, 24, 1, 25, color, .7);  // right
		}
	}
}

static void Sbar_Voice(int y)
{
	cvar_t snd_voip_showmeter;
	int loudness;
	snd_voip_showmeter.value = 1;
	if (!snd_voip_showmeter.value)
		return;
	loudness = S_Voip_Loudness(snd_voip_showmeter.value>=2);
	if (loudness >= 0)
	{
		int cw = 8;
		int w;
		int x=160;
		int s, i;
		float range = loudness/100.0f;
		w = (5+16+1)*cw;
		x -= w/2;
		Draw_Character (x, y, 'M');		x+=cw;
		Draw_Character (x, y, 'i');		x+=cw;
		Draw_Character (x, y, 'c');		x+=cw;
										x+=cw;
		Draw_Character (x, y, 0xe080);	x+=cw;
		for (s=x,i=0 ; i<16 ; i++, x+=cw)
			Draw_Character(x, y, 0xe081);
		Draw_Character (x, y, 0xe082);
		Draw_Character (s + (x-s) * range - cw/2, y, 0xe083);
	}
}

/*
===============
Sbar_FacePic - woods for qe sbar #qehud #powerupbars #damage
===============
*/
static qpic_t* Sbar_FacePic(void)
{
	int f, anim;
	qpic_t* face_pic;

	Sbar_PowerupChanged();

	face_pic = Sbar_PowerupFacePic();
	if (!face_pic)
	{
		if (cl.stats[STAT_HEALTH] >= 100)
			f = 4;
		else
			f = cl.stats[STAT_HEALTH] / 20;
		if (f < 0)	// in case we ever decide to draw when health <= 0
			f = 0;

		if (cl.time <= cl.faceanimtime)
		{
			anim = 1;
			sb_updates = 0;		// make sure the anim gets drawn over
		}
		else
			anim = 0;

		face_pic = sb_faces[f][anim];
	}

	Sbar_DrawPic(18, 140, face_pic);

	// Handle damage hue first (highest priority)
	if (cl.time <= cl.faceanimtime && cl_damagehue.value && cl_damagehuecolor.value)
	{
		plcolour_t color = CL_PLColours_Parse(cl_damagehuecolor.string);
		Draw_FillPlayer(18, 163, 24, 25, color, 0.2);
	}
	else
	{
		Draw_PowerupOverlays(18, 163);
	}

	return face_pic;
}

/*
===============
Sbar_Draw
===============
*/
static void Sbar_DrawInternal (qboolean standalone_scores)
{
	float w; //johnfitz
	int armor, invuln;

	qboolean mpdemo = false; // woods #obspent
	qboolean observer = false; // woods #obspent
	char buf[15]; // woods #obspent
	char buf2[15];
	const char* obs = NULL; // woods #obspent
	const char* star_obs = NULL;

	if (cls.demoplayback && cl.maxclients > 1) // woods #obspent
		mpdemo = true;

	if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected)) // woods #obspent
	{
		const char *userinfo = CL_GetSafeRealViewEntityUserinfo();

		obs = Info_GetKey(userinfo, "observer", buf, sizeof(buf));
		star_obs = Info_GetKey(userinfo, "*observer", buf2, sizeof(buf2));
	}

	if (obs || star_obs) // woods #obspent
	{
		if (cl.modtype == 1 || cl.modtype == 4) 
		{
			if (strcmp(obs, "") == 0 && strcmp(star_obs, "") == 0)
				observer = false;
			else 
				observer = (strcmp(obs, "off") != 0) || (strcmp(star_obs, "off") != 0);
		}
		else 
			observer = (strcmp(obs, "n") == 0) || (strcmp(star_obs, "n") == 0);
	}

	int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3); // woods

	if (scr_con_current == vid.height)
		return;		// console is full screen

	if (cl.qcvm.extfuncs.CSQC_DrawHud && !qcvm)
	{
		qboolean deathmatchoverlay = false;
		float s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
		sb_updates++;
		GL_SetCanvas (CANVAS_CSQC); //johnfitz
		glEnable (GL_BLEND);	//in the finest tradition of glquake, we litter gl state calls all over the place. yay state trackers.
		glDisable (GL_ALPHA_TEST);	//in the finest tradition of glquake, we litter gl state calls all over the place. yay state trackers.
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		PR_SwitchQCVM(&cl.qcvm);
		PR_CSQC_SyncGlobals(); // intermission, player_localnum, server times... same as CSQC_UpdateView
		pr_global_struct->time = qcvm->time;
		pr_global_struct->frametime = qcvm->frametime;
		Sbar_SortFrags (false);
		G_VECTORSET(OFS_PARM0, vid.width/s, vid.height/s, 0);
		G_FLOAT(OFS_PARM1) = sb_showscores;
		FRAMECAPTURE_BEGIN (FC_CSQC_DRAW);
		PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_DrawHud);
		if (cl.qcvm.extfuncs.CSQC_DrawScores)
		{
			G_VECTORSET(OFS_PARM0, vid.width/s, vid.height/s, 0);
			G_FLOAT(OFS_PARM1) = sb_showscores;
			if (key_dest != key_menu)
				PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_DrawScores);
		}
		else
			deathmatchoverlay = (sb_showscores || cl.stats[STAT_HEALTH] <= 0);
		FRAMECAPTURE_END ();
		PR_SwitchQCVM(NULL);
		glDisable (GL_BLEND);
		glEnable (GL_ALPHA_TEST);
		glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);	//back to ignoring vertex colours.
		glDisable(GL_SCISSOR_TEST);
		glColor3f (1,1,1);

		if (deathmatchoverlay && Sbar_ShouldDrawMultiplayerScoreboard())
		{
			GL_SetCanvas (CANVAS_SBAR);
			Sbar_DeathmatchOverlay ();
		}
		return;
	}

	if (cl.intermission)
		return; //johnfitz -- never draw sbar during intermission

	// Only the classic HUD needs the sbar pics; load them here so pure-CSQC HUDs
	// and the console/intermission early-outs above never pay the decode cost.
	if (!Sbar_EnsurePics ())
		return;

	if (sb_updates >= vid.numpages && !gl_clear.value && scr_sbaralpha.value >= 1 //johnfitz -- gl_clear, scr_sbaralpha
        && !(gl_glsl_gamma_able && vid_gamma.value != 1))                         //ericw -- must draw sbar every frame if doing glsl gamma
		return;

	sb_updates++;

	GL_SetCanvas (CANVAS_DEFAULT); //johnfitz

	if (sb_lines > 24)
		Sbar_Voice(-32);
	else if (sb_lines > 0)
		Sbar_Voice(-8);
	else
		Sbar_Voice(16);

	//johnfitz -- don't waste fillrate by clearing the area behind the sbar // woods edited for #sbarstyles
	w = CLAMP (320.0f, scr_sbarscale.value * 320.0f, (float)glwidth);
	if (sb_lines && glwidth > w)
		Draw_TileClear (0, glheight - sb_lines, glwidth, sb_lines);

	GL_SetCanvas (CANVAS_SBAR); //johnfitz

	if (scr_viewsize.value < 110) //johnfitz -- check viewsize instead of sb_lines
	{
		if (clampedSbar == 1)
			Sbar_DrawInventory ();
		if (clampedSbar == 2)
			Sbar_DrawInventory_QW ();
		if (clampedSbar == 3)
		{
			GL_SetCanvas(CANVAS_BOTTOMRIGHTQE); //johnfitz
			Sbar_DrawInventory_QE();
			Sbar_DrawInventory_QW();
		}
		if (cl.maxclients != 1)
			Sbar_DrawFrags ();
	}

	if (clampedSbar == 3 && scr_viewsize.value <= 110) // qe hud does not use 'traditional sbar' #qehud
	{
		drawpicbatch_t pics;

		GL_SetCanvas(CANVAS_BOTTOMLEFTQE);

		// armor

		invuln = (cl.items & IT_INVULNERABILITY) != 0;
		armor = (invuln && !observer && !mpdemo) ? 666 : cl.stats[STAT_ARMOR]; // woods #obspent

		if (armor > 0) // only draw if you have armor
		{
			Sbar_DrawSubPicAlpha(18, 116, sb_sbar, 0, 0, 24, 24, 1); // armor sbar background

			Draw_BeginPicBatch (&pics);
			if (cl.items & IT_INVULNERABILITY)
			{
				if (invuln && !observer && !mpdemo) // woods #obspent
					Sbar_BatchNum(&pics, 50, 116, 666, 3, 1);
				else
					Sbar_BatchNum(&pics, 50, 115, cl.stats[STAT_ARMOR], 3
						, cl.stats[STAT_ARMOR] <= 25);
				Sbar_BatchPic(&pics, 18, 116, draw_disc);
			}
			else
			{
				if (rogue)
				{
					Sbar_BatchNum(&pics, 50, 115, cl.stats[STAT_ARMOR], 3,
						cl.stats[STAT_ARMOR] <= 25);
					if (cl.items & RIT_ARMOR3)
						Sbar_BatchPic(&pics, 18, 115, sb_armor[2]);
					else if (cl.items & RIT_ARMOR2)
						Sbar_BatchPic(&pics, 18, 115, sb_armor[1]);
					else if (cl.items & RIT_ARMOR1)
						Sbar_BatchPic(&pics, 18, 115, sb_armor[0]);
				}
				else
				{
					Sbar_BatchNum(&pics, 50, 115, cl.stats[STAT_ARMOR], 3
						, cl.stats[STAT_ARMOR] <= 25);
					if (cl.items & IT_ARMOR3)
						Sbar_BatchPic(&pics, 18, 115, sb_armor[2]);
					else if (cl.items & IT_ARMOR2)
						Sbar_BatchPic(&pics, 18, 115, sb_armor[1]);
					else if (cl.items & IT_ARMOR1)
						Sbar_BatchPic(&pics, 18, 115, sb_armor[0]);
				}
			}
			Draw_EndPicBatch (&pics);
		}

		// face
		Sbar_FacePic();

		// health

		Sbar_DrawNum(50, 139, cl.stats[STAT_HEALTH], 3, cl.stats[STAT_HEALTH] <= 25);

		GL_SetCanvas(CANVAS_BOTTOMRIGHTQE);

	//	if (cl.stats[STAT_AMMO] > 0)
		if (scr_sbarshowqeammo.value)
			Sbar_DrawSubPicAlpha(280, 140, sb_sbar, 0, 0, 24, 24, 1); // ammo sbar background

		// ammo icon & count
		if (scr_sbarshowqeammo.value)
		{
			Draw_BeginPicBatch (&pics);
			if (rogue)
			{
				if (cl.items & RIT_SHELLS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[0]);
				else if (cl.items & RIT_NAILS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[1]);
				else if (cl.items & RIT_ROCKETS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[2]);
				else if (cl.items & RIT_CELLS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[3]);
				else if (cl.items & RIT_LAVA_NAILS)
					Sbar_BatchPic(&pics, 280, 140, rsb_ammo[0]);
				else if (cl.items & RIT_PLASMA_AMMO)
					Sbar_BatchPic(&pics, 280, 140, rsb_ammo[1]);
				else if (cl.items & RIT_MULTI_ROCKETS)
					Sbar_BatchPic(&pics, 280, 140, rsb_ammo[2]);
			}
			else
			{
				if (cl.items & IT_SHELLS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[0]);
				else if (cl.items & IT_NAILS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[1]);
				else if (cl.items & IT_ROCKETS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[2]);
				else if (cl.items & IT_CELLS)
					Sbar_BatchPic(&pics, 280, 140, sb_ammo[3]);
			}
			Sbar_BatchNum(&pics, 198, 140, cl.stats[STAT_AMMO], 3,
				cl.stats[STAT_AMMO] <= 10);
			Draw_EndPicBatch (&pics);
		}
	}
	else // end qe hud, use traditional sbar
	{
		if (scr_viewsize.value < 120) //johnfitz -- check viewsize instead of sb_lines
		{
			drawpicbatch_t pics;

			Sbar_DrawPicAlpha (0, 0, sb_sbar, scr_sbaralpha.value); //johnfitz -- scr_sbaralpha

	   // keys (hipnotic only)
			//MED 01/04/97 moved keys here so they would not be overwritten
			Draw_BeginPicBatch (&pics);
			if (hipnotic)
			{
				if (cl.items & IT_KEY1)
					Sbar_BatchPic (&pics, 209, 3, sb_items[0]);
				if (cl.items & IT_KEY2)
					Sbar_BatchPic (&pics, 209, 12, sb_items[1]);
			}
			if (sb_showscores == false)
			{
				// armor
				if (cl.items & IT_INVULNERABILITY)
				{
					if (!observer && !mpdemo) // woods #obspent
						Sbar_BatchNum (&pics, 24, 0, 666, 3, 1);
					else
						Sbar_BatchNum (&pics, 24, 0, cl.stats[STAT_ARMOR], 3
							, cl.stats[STAT_ARMOR] <= 25);
					Sbar_BatchPic (&pics, 0, 0, draw_disc);
				}
				else
				{
					if (rogue)
					{
						Sbar_BatchNum (&pics, 24, 0, cl.stats[STAT_ARMOR], 3,
							cl.stats[STAT_ARMOR] <= 25);
						if (cl.items & RIT_ARMOR3)
							Sbar_BatchPic (&pics, 0, 0, sb_armor[2]);
						else if (cl.items & RIT_ARMOR2)
							Sbar_BatchPic (&pics, 0, 0, sb_armor[1]);
						else if (cl.items & RIT_ARMOR1)
							Sbar_BatchPic (&pics, 0, 0, sb_armor[0]);
					}
					else
					{
						Sbar_BatchNum (&pics, 24, 0, cl.stats[STAT_ARMOR], 3
							, cl.stats[STAT_ARMOR] <= 25);
						if (cl.items & IT_ARMOR3)
							Sbar_BatchPic (&pics, 0, 0, sb_armor[2]);
						else if (cl.items & IT_ARMOR2)
							Sbar_BatchPic (&pics, 0, 0, sb_armor[1]);
						else if (cl.items & IT_ARMOR1)
							Sbar_BatchPic (&pics, 0, 0, sb_armor[0]);
					}
				}
				Draw_EndPicBatch (&pics);

				// face
				Sbar_DrawFace ();

				Draw_BeginPicBatch (&pics);
				// health
				Sbar_BatchNum (&pics, 136, 0, cl.stats[STAT_HEALTH], 3
					, cl.stats[STAT_HEALTH] <= 25);

				// ammo icon
				if (rogue)
				{
					if (cl.items & RIT_SHELLS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[0]);
					else if (cl.items & RIT_NAILS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[1]);
					else if (cl.items & RIT_ROCKETS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[2]);
					else if (cl.items & RIT_CELLS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[3]);
					else if (cl.items & RIT_LAVA_NAILS)
						Sbar_BatchPic (&pics, 224, 0, rsb_ammo[0]);
					else if (cl.items & RIT_PLASMA_AMMO)
						Sbar_BatchPic (&pics, 224, 0, rsb_ammo[1]);
					else if (cl.items & RIT_MULTI_ROCKETS)
						Sbar_BatchPic (&pics, 224, 0, rsb_ammo[2]);
				}
				else
				{
					if (cl.items & IT_SHELLS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[0]);
					else if (cl.items & IT_NAILS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[1]);
					else if (cl.items & IT_ROCKETS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[2]);
					else if (cl.items & IT_CELLS)
						Sbar_BatchPic (&pics, 224, 0, sb_ammo[3]);
				}

				Sbar_BatchNum (&pics, 248, 0, cl.stats[STAT_AMMO], 3,
					cl.stats[STAT_AMMO] <= 10);
				Draw_EndPicBatch (&pics);
			}
			else
			{
				Draw_EndPicBatch (&pics);
			}
		}

	}

	if (clampedSbar == 3)
		GL_SetCanvas(CANVAS_SBARQE);
	else
		GL_SetCanvas(CANVAS_SBAR); //johnfitz

	if (sb_showscores && !standalone_scores) // woods mimic qrack not showing scores on death
	{
		Sbar_DrawPicAlpha(0, 0, sb_scorebar, scr_sbaralpha.value); //johnfitz -- scr_sbaralpha
		Sbar_DrawScoreboard();
		sb_updates = 0;
	}

	//johnfitz -- removed the vid.width > 320 check here
	if (cl.gametype == GAME_DEATHMATCH)
		Sbar_MiniDeathmatchOverlay();

	if (cls.demorecording) // woods #showrecord
		Sbar_DrawRecord();

	Sbar_DrawFace_Team(); // woods #teamface

	if (cls.demoplayback && scr_viewsize.value <= 110) // woods #demopercent (Baker Fitzquake Mark V)
	{
		float completed_amount_0_to_1 = (cls.demo_offset_current - cls.demo_offset_start) / (float)cls.demo_file_length;
		int complete_pct_int = 100 - (int)(100 * completed_amount_0_to_1 + 0.5);
		char *tempstring;
		int len, i;
		int x = 0, y = 0;

		if (sb_showscores) // woods #demoframes -- show frame count when showscores is active
		{
			int current_frame = CL_GetDemoFrameCount();
			int total_frames = CL_GetDemoTotalFrameCount();
			if (total_frames > 0)
				tempstring = va("%d / %d", current_frame, total_frames);
			else
				tempstring = va("%d", current_frame);
		}
		else
			tempstring = va("%i%%", complete_pct_int);

		len = strlen(tempstring);

		if (clampedSbar == 3) // #qehud
		{
			y = 152;
			x = 216;
			GL_SetCanvas(CANVAS_BOTTOMRIGHTQESMALL);


			if (cl.stats[STAT_AMMO] > 9) // two digits
				x -= 20;
			if (cl.stats[STAT_AMMO] > 99) // three digits
				x -= 32;

			if (scr_viewsize.value > 110)
				return;

		}
		if (clampedSbar == 2)
		{
			GL_SetCanvas(CANVAS_SBAR2);

			y = 209;

			if (!scr_showspeed.value && !muted) // by itself
					x = 24;
			if (scr_showspeed.value && !muted)
				x = 60;
			if (scr_showspeed.value && muted) // both
				x = 104;
			if (!scr_showspeed.value && muted)
				x = 62;

			if (!sb_showscores)
			{
				if (complete_pct_int < 10)
					x -= 7;
				if (complete_pct_int > 99)
					x += 7;
			}
		}
		if (clampedSbar == 1)
		{
			GL_SetCanvas(CANVAS_SBAR2);

			if (muted)
				x = 280;
			else
				x = 320;

			if (scr_viewsize.value <= 100)
				y = 184;
			else if (scr_viewsize.value == 110)
				y = 209;
			else
				return;
		}
	//	if ((!strcmp(mute, "y") && (scr_sbar.value == 2)) || (scr_viewsize.value == 110 && (!strcmp(mute, "y")))) // woods #sbarstyles
		//	x = 280;

		// Bronze it
		for (i = 0; i < len; i++)
			tempstring[i] |= 128;

		Sbar_DrawString(x - len * 8, y, tempstring);
	}

}

//=============================================================================

qboolean flash () // woods #smartstatus
{
	Uint64 ticks = SDL_GetTicks();
	Uint64 half_seconds = ticks / 750;
	return half_seconds % 2 == 0;
}

/*
==================
Sbar_IntermissionPicForChar
==================
*/
qpic_t *Sbar_IntermissionPicForChar (char c, int color)
{
	if ((unsigned)(c - '0') < 10)
		return sb_nums[color][c - '0'];
	if (c == '/')
		return sb_slash;
	if (c == ':')
		return sb_colon;
	if (c == '-')
		return sb_nums[color][STAT_MINUS];
	return NULL;
}

/*
==================
Sbar_IntermissionTextWidth
==================
*/
int Sbar_IntermissionTextWidth (const char *str, int color)
{
	int len = 0;
	while (*str)
	{
		qpic_t *pic = Sbar_IntermissionPicForChar (*str++, color);
		len += pic ? pic->width : 24;
	}
	return len;
}

/*
==================
Sbar_IntermissionText
==================
*/
void Sbar_IntermissionText (int x, int y, const char *str, int color)
{
	drawpicbatch_t pics;
	Draw_BeginPicBatch (&pics);
	while (*str)
	{
		qpic_t *pic = Sbar_IntermissionPicForChar (*str++, color);
		if (!pic)
			continue;
		Draw_BatchPic (&pics, x, y, pic);
		x += pic->width;
	}
	Draw_EndPicBatch (&pics);
}

/*
==================
Sbar_DeathmatchOverlay
==================
*/
typedef struct scoreboard_layout_s
{
	int row_y;
	int first_row;
	int last_row;
	int visible_rows;
	int max_scroll;
	qboolean scrollable;
} scoreboard_layout_t;

static scoreboard_layout_t Sbar_ScoreboardLayout (int total_rows, int legacy_y)
{
	scoreboard_layout_t layout;
	int legacy_top = legacy_y - SCOREBOARD_HEADER_HEIGHT;
	int legacy_bottom = legacy_y + total_rows * SCOREBOARD_ROW_HEIGHT + 1;
	int capacity;
	int panel_height;

	memset(&layout, 0, sizeof(layout));

	if (total_rows <= SCOREBOARD_STANDARD_ROWS &&
		legacy_top >= 0 && legacy_bottom <= vid.conheight)
	{
		layout.row_y = legacy_y;
		layout.visible_rows = total_rows;
	}
	else
	{
		capacity = q_min(SCOREBOARD_STANDARD_ROWS,
			q_max(1, (vid.conheight - 2 * SCOREBOARD_CANVAS_MARGIN -
				SCOREBOARD_HEADER_HEIGHT - 1) / SCOREBOARD_ROW_HEIGHT));
		layout.scrollable = total_rows > capacity;
		if (layout.scrollable)
		{
			capacity = q_min(SCOREBOARD_STANDARD_ROWS - 1,
				q_max(1, (vid.conheight - 2 * SCOREBOARD_CANVAS_MARGIN -
					SCOREBOARD_HEADER_HEIGHT - SCOREBOARD_FOOTER_HEIGHT) /
					SCOREBOARD_ROW_HEIGHT));
		}
		layout.visible_rows = q_min(total_rows, capacity);
		panel_height = SCOREBOARD_HEADER_HEIGHT +
			layout.visible_rows * SCOREBOARD_ROW_HEIGHT +
			(layout.scrollable ? SCOREBOARD_FOOTER_HEIGHT : 1);
		{
			int min_row_y = SCOREBOARD_HEADER_HEIGHT;
			int max_row_y = vid.conheight - panel_height + SCOREBOARD_HEADER_HEIGHT;

			/* Preserve the legacy anchor whenever possible. If the legacy panel
			 * would clip, move it only far enough to fit on screen. */
			if (max_row_y < min_row_y)
				layout.row_y = min_row_y;
			else
				layout.row_y = CLAMP(min_row_y, legacy_y, max_row_y);
		}
	}

	layout.max_scroll = q_max(0, total_rows - layout.visible_rows);
	scoreboard_scroll_offset = CLAMP(0, scoreboard_scroll_offset, layout.max_scroll);
	layout.first_row = layout.scrollable ? scoreboard_scroll_offset : 0;
	layout.last_row = q_min(total_rows, layout.first_row + layout.visible_rows);
	return layout;
}

static void Sbar_BeginScoreboardClip (int y, int height)
{
	float scale = (float)glwidth / vid.conwidth;
	int top = CLAMP(0, (int)floor(y * scale), glheight);
	int bottom = CLAMP(0, (int)ceil((y + height) * scale), glheight);

	glEnable(GL_SCISSOR_TEST);
	glScissor(glx, gly + glheight - bottom, glwidth, q_max(0, bottom - top));
}

static void Sbar_EndScoreboardClip (void)
{
	glDisable(GL_SCISSOR_TEST);
}

void Sbar_DeathmatchOverlay (void)
{
	//qpic_t	*pic; // woods disabled
	int	i, k, l;
	int	x, y, f;
	int	score_x;
	int w, w2, y2; // woods for dynamic scoreboard
	int	xofs, yofs; // woods #scoreboard
	char	num[12];
	//charshortname[16]; // woods for dynamic scoreboard during match, don't show ready
	scoreboard_t	*s;
	scoreboard_layout_t layout;
	int ct = (int)((SDL_GetTicks() - maptime) / 1000); // woods connected map time #maptime

	// JPG 1.05 - check to see if we should update IP status  // woods for #iplog
	if (cl.gametype == GAME_DEATHMATCH && iplog_size && !cls.message.cursize && (cl.time - cl.last_status_time > 5))
	{
		MSG_WriteByte(&cls.message, clc_stringcmd);
		SZ_Print(&cls.message, "status\n");
		cl.last_status_time = cl.time;
	}

	GL_SetCanvas (CANVAS_SCOREBOARD); //johnfitz  // woods #scoreboard

	/*if (cl.matchinp && cl.modtype != 4) // woods -- match running 0 for CRCTF, 255 for CDMOD
		w = -64;
	else*/
	w = 0;
		/*if (cl.matchinp && cl.modtype != 4) // woods -- match running 0 for CRCTF, 255 for CDMOD
		w2 = 32;
	else*/
	w2 = 0;

	xofs = (vid.conwidth - 320) >> 1; // woods #scoreboard
	yofs = (vid.conheight - 200) >> 1; // woods #scoreboard

	x = xofs + 64 + w2; // woods #scoreboard
	score_x = x + 32;

	//pic = Draw_CachePic ("gfx/ranking.lmp"); //woods #scoreboard (remove rankings logo)
	//M_DrawPic ((320-pic->width)/2, 8, pic); woods #scoreboard

// scores
	if (scr_scoreboard_teamsort.value && Sbar_ShouldSortByTeam()) // woods #teamscoreboard
	{
		Sbar_SortFrags_TeamOrder(false);
	}
	else {
		Sbar_SortFrags(false); // Standard sort for all other cases
	}

// draw the text
	l = scoreboardlines;
	layout = Sbar_ScoreboardLayout(l, yofs - 20);
	y2 = y = layout.row_y;
	scoreboard_page_rows = layout.visible_rows;
	scoreboard_max_scroll = layout.max_scroll;
	scoreboard_scrollable = layout.scrollable;
	scoreboard_last_draw_frame = host_framecount;

	// woods for qrack +scoresbg #scoreboard

	Draw_Fill (x - 64, y - 11, 360 + w, 10, 16, 1);		//inside
	Draw_Fill (x - 64, y - 12, 361 + w, 1, 0, 1);		//Border - Top
	Draw_Fill (x - 64, y - 12, 1, 11, 0, 1);			//Border - Left
	Draw_Fill (x + 296 + w, y - 12, 1, 11, 0, 1);		//Border - Right
	Draw_Fill (x - 64, y - 1, 361 + w, 1, 0, 1);		//Border - Bottom
	Draw_Fill (x - 64, y - 1, 361 + w, 1, 0, 1);		//Border - Top

	/*if (cl.matchinp) // woods -- match running 0 for CRCTF, 255 for CDMOD
		Draw_String(x - 64, y - 10, "  ping  frags   name"); // woods
	else*/

	if (layout.scrollable)
		Sbar_BeginScoreboardClip(y, layout.visible_rows * SCOREBOARD_ROW_HEIGHT);

	for (i = layout.first_row; i < layout.last_row; i++)
	{
		k = fragsort[i];
		s = &cl.scores[k];

		char filtered_name[32];
		qboolean was_filtered = false;

		if (cl_contentfilter.value == 2) // woods #contentfilter
		{
			was_filtered = WordFilter_Check(s->name, filtered_name, sizeof(filtered_name));
			filtered_name[sizeof(filtered_name) - 1] = '\0';
		}

		if (S_Voip_Speaking(k))	// spike -- speaking underlay, adjusted for QSS-M's centered scoreboard
		{
			Draw_Fill(x - 63, y, 360 + w, 10, ((k + 1) == cl.viewentity) ? 75 : 73, .8);
		}
		else if (k == cl.viewentity - 1) // #scoreboard
		{
			Draw_Fill(x - 63, y, 360 + w, 10, 20, .8);  // woods
		}
		else
		{
			Draw_Fill(x - 63, y, 360 + w, 10, 18, .8);  // woods
		}

		Draw_Fill(x - 64, y, 1, 10, 0, 1);	//Border - Left // woods #scoreboard
		Draw_Fill(x + 296 + w, y, 1, 10, 0, 1);	//Border - Right // woods #scoreboard

		if (s->spectator != 1)
		{
			Draw_FillPlayer ( score_x, y, 40, 4, s->shirt, 1); //johnfitz -- stretched overlays
			Draw_FillPlayer ( score_x, y+4, 40, 4, s->pants, 1); //johnfitz -- stretched overlays
		}

		{
			drawcharbatch_t rowchars;
			Draw_BeginCharacterBatch (&rowchars);

			if (s->spectator == 1)	//2 is 'spectator-with-scores' (temporarily inactive players).
			{
				Sbar_BatchString (&rowchars, score_x, y, "spect", 0);
			}
			else
			{
			// draw number
				f = s->frags;
				sprintf (num, "%3i",f);

				Draw_BatchCharacter (&rowchars, score_x+8 , y, num[0]); //johnfitz -- stretched overlays
				Draw_BatchCharacter (&rowchars, score_x+16 , y, num[1]); //johnfitz -- stretched overlays
				Draw_BatchCharacter (&rowchars, score_x+24 , y, num[2]); //johnfitz -- stretched overlays

				if (k == cl.viewentity - 1)
					Draw_BatchCharacter (&rowchars, score_x + 48, y, 12); //johnfitz -- stretched overlays
			}

			sprintf (num, "%4i", CLAMP(1, s->ping, 9999)); // a real connection never reads 0ms
			if (ct > 5) // woods don't print 0 print on connect
				Sbar_BatchString (&rowchars, (x-8*4)-22, y, num, 0); // woods centered ping #scoreboard

			if (ct > 5 && s->packetloss > 0) // blank when clean -- 0 also means 'not measured' on servers without pings support
			{
				sprintf (num, "%3i", CLAMP(0, s->packetloss, 100));
				Sbar_BatchString (&rowchars, x - 10, y, num, (s->packetloss >= 10) ? 128 : 0);
			}

			if (cl_contentfilter.value == 2 && was_filtered) // woods #contentfilter
				Sbar_BatchString (&rowchars, score_x + 64, y, filtered_name, 0);
			else
				Sbar_BatchString (&rowchars, score_x + 64, y, s->name, 0); // woods white names #scoreboard

			Draw_EndCharacterBatch (&rowchars);
		}
		
		y += 10;
	}

	if (layout.scrollable)
		Sbar_EndScoreboardClip();

	Draw_String(x - 64, y2 - 10, "  ping  pl  frags   name"); // woods #smartstatus

	if (flash() && Sbar_IsLastUnready()) // blink only if I'm the last to ready AND teams are even
		Draw_StringMasked(score_x + 192, y2 - 10, "status");
	else
		Draw_String
		(score_x + 192, y2 - 10, "status");

	if (layout.scrollable)
	{
		char range[32];
		int range_x;

		Draw_Fill(x - 64, y, 361 + w, 1, 0, 1);	// footer separator
		Draw_Fill(x - 63, y + 1, 359 + w, 9, 18, .8);
		Draw_Fill(x - 64, y + 1, 1, 9, 0, 1);
		Draw_Fill(x + 296 + w, y + 1, 1, 9, 0, 1);
		Draw_Fill(x - 64, y + 10, 361 + w, 1, 0, 1);

		q_snprintf(range, sizeof(range), "%i-%i / %i",
			layout.first_row + 1, layout.last_row, l);
		range_x = x - 64 + (361 + w - (int)strlen(range) * 8) / 2;
		Draw_String(range_x, y + 1, range);
		if (layout.first_row > 0)
			Draw_String(x - 52, y + 1, "^");
		if (layout.last_row < l)
			Draw_String(q_min(x + 280 + w, vid.conwidth - 12), y + 1, "v");
	}
	else
	{
		Draw_Fill(x - 64, y, 361 + w, 1, 0, 1);	//Border - Bottom // woods #scoreboard
	}

	GL_SetCanvas (CANVAS_SBAR); //johnfitz

	Sbar_PollScoreboardPings();
}

/*
==================
Sbar_MiniDeathmatchOverlay
==================
*/
void Sbar_MiniDeathmatchOverlay (void)
{
	int	i, k, x, y, f, numlines;
	char	num[12];
	float	scale; //johnfitz
	scoreboard_t	*s;

	scale = CLAMP (1.0f, scr_sbarscale.value, (float)glwidth / 320.0f); //johnfitz

	//MAX_SCOREBOARDNAME = 32, so total width for this overlay plus sbar is 632, but we can cut off some i guess
	if (glwidth/scale < 512 || scr_viewsize.value >= 120) //johnfitz -- test should consider scr_sbarscale
		return;

// scores
	Sbar_SortFrags (true);

// draw the text
	numlines = (scr_viewsize.value >= 110) ? 3 : 6; //johnfitz

	//find us
	for (i = 0; i < scoreboardlines; i++)
		if (fragsort[i] == cl.viewentity - 1)
			break;
	if (i == scoreboardlines) // we're not there
		i = 0;
	else // figure out start
		i = i - numlines/2;
	if (i > scoreboardlines - numlines)
		i = scoreboardlines - numlines;
	if (i < 0)
		i = 0;

	x = 324;
	y = (scr_viewsize.value >= 110) ? 24 : 0; //johnfitz -- start at the right place
	for ( ; i < scoreboardlines && y <= 48; i++, y+=8) //johnfitz -- change y init, test, inc
	{
		k = fragsort[i];
		s = &cl.scores[k];
		if (!s->name[0])
			continue;

	// colors
		Draw_FillPlayer (x, y+1, 40, 4, s->shirt, 1);
		Draw_FillPlayer (x, y+5, 40, 3, s->pants, 1);

		{
			drawcharbatch_t rowchars;
			Draw_BeginCharacterBatch (&rowchars);

		// number
			f = s->frags;
			sprintf (num, "%3i",f);
			Draw_BatchCharacter (&rowchars, x+ 8, y, num[0]);
			Draw_BatchCharacter (&rowchars, x+16, y, num[1]);
			Draw_BatchCharacter (&rowchars, x+24, y, num[2]);

		// brackets
			if (k == cl.viewentity - 1)
			{
				Draw_BatchCharacter (&rowchars, x, y, 16);
				Draw_BatchCharacter (&rowchars, x+32, y, 17);
			}

		// name
			Sbar_BatchString (&rowchars, x+48, y, s->name, 0);
			Draw_EndCharacterBatch (&rowchars);
		}
	}
}

static void Sbar_DrawCSQCScores (void)
{
	float s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
	GL_SetCanvas (CANVAS_CSQC);
	glEnable (GL_BLEND);
	glDisable (GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	PR_SwitchQCVM(&cl.qcvm);
	PR_CSQC_SyncGlobals();
	pr_global_struct->time = cl.time;
	pr_global_struct->frametime = host_frametime;
	Sbar_SortFrags (false);
	G_VECTORSET(OFS_PARM0, vid.width/s, vid.height/s, 0);
	G_FLOAT(OFS_PARM1) = sb_showscores;
	FRAMECAPTURE_BEGIN (FC_CSQC_DRAW);
	PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_DrawScores);
	FRAMECAPTURE_END ();
	PR_SwitchQCVM(NULL);
	glDisable (GL_BLEND);
	glEnable (GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glDisable(GL_SCISSOR_TEST);
	glColor3f (1,1,1);
}

// A scores-only module keeps the native HUD, including its redraw cache. // woods #csqc
void Sbar_Draw (void)
{
	qboolean standalone = !qcvm && !cl.qcvm.extfuncs.CSQC_DrawHud &&
		!cl.qcvm.extfuncs.CSQC_UpdateView && cl.qcvm.extfuncs.CSQC_DrawScores;

	Sbar_DrawInternal (standalone);
	if (standalone && !cl.intermission && key_dest == key_game && scr_con_current != vid.height)
	{
		Sbar_DrawCSQCScores ();
		if (sb_showscores)
			Sbar_Changed ();
	}
}

/*
==================
Sbar_IntermissionOverlay
==================
*/
void Sbar_IntermissionOverlay (void)
{
	qpic_t	*pic;
	char	time[32];
	char	secrets[32];
	char	monsters[32];
	int	ltime, lsecrets, lmonsters;
	int	total;

	if (cl.qcvm.extfuncs.CSQC_DrawScores && !qcvm)
	{
		Sbar_DrawCSQCScores ();
		return;
	}

	if (Sbar_ShouldDrawMultiplayerScoreboard())
	{
		Sbar_DeathmatchOverlay ();
		return;
	}

	if (!Sbar_EnsurePics ()) // only the classic single-player intermission board below uses sbar pics
		return;

	GL_SetCanvas (CANVAS_MENU); //johnfitz

	q_snprintf (time, sizeof (time), "%d:%02d", cl.completed_time / 60, cl.completed_time % 60);
	q_snprintf (secrets, sizeof (secrets), "%d/%2d", cl.stats[STAT_SECRETS], cl.stats[STAT_TOTALSECRETS]);
	q_snprintf (monsters, sizeof (monsters), "%d/%2d", cl.stats[STAT_MONSTERS], cl.stats[STAT_TOTALMONSTERS]);

	ltime = Sbar_IntermissionTextWidth (time, 0);
	lsecrets = Sbar_IntermissionTextWidth (secrets, 0);
	lmonsters = Sbar_IntermissionTextWidth (monsters, 0);

	total = q_max (ltime, lsecrets);
	total = q_max (lmonsters, total);

	pic = Draw_CachePic ("gfx/inter.lmp");
	total += pic->width + 24;
	total = q_min (320, total);
	Draw_Pic (160 - total / 2, 56, pic);

	pic = Draw_CachePic ("gfx/complete.lmp");
	Draw_Pic (160 - pic->width / 2, 24, pic);

	Sbar_IntermissionText (160 + total / 2 - ltime, 64, time, 0);
	Sbar_IntermissionText (160 + total / 2 - lsecrets, 104, secrets, 0);
	Sbar_IntermissionText (160 + total / 2 - lmonsters, 144, monsters, 0);
}


/*
==================
Sbar_FinaleOverlay
==================
*/
void Sbar_FinaleOverlay (void)
{
	qpic_t	*pic;

	GL_SetCanvas (CANVAS_MOD); //johnfitz -- woods, maintain alignment

	pic = Draw_CachePic ("gfx/finale.lmp");
	Draw_Pic ( (320 - pic->width)/2, 16, pic); //johnfitz -- stretched menus
}
