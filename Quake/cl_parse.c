/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers
Copyright (C) 2016      Spike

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
// cl_parse.c  -- parse a message received from the server

#include "quakedef.h"
#include "f_modified.h"
#include "q_ctype.h" // woods #serveralias
#include "bgmusic.h"
#include "arch_def.h" // woods for f_system
#if defined(PLATFORM_OSX) || defined(PLATFORM_MAC) // woods for f_system
#include <sys/sysctl.h>
#include <stdio.h>
#include <IOKit/IOKitLib.h>
#include <CoreFoundation/CoreFoundation.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#include "sysinfo_linux.h"
#endif

extern cvar_t scr_fov; // woods #f_config
extern cvar_t host_maxfps; // woods #f_config
extern cvar_t crosshair; // woods #f_config
extern cvar_t r_particledesc; // woods #f_config
extern cvar_t gl_picmip; // woods #f_config
extern cvar_t scr_showfps; // woods #f_config
extern cvar_t allow_download; // woods #ftehack

extern cvar_t cl_iDrive; // woods for f_config
extern qboolean WordFilter_Check(const char* text, char* dest_buffer, size_t buffer_size); // woods #contentfilter

int ogflagprecache = 0, swapflagprecache = 0, swapflagprecache2 = 0, swapflagprecache3 = 0; // woods #alternateflags
int ctfpubflagprecache = 0; // woods #ctfpubmodels
int ctfpubhookprecache = 0; // woods #ctfpubmodels
int ctfpubhookchainprecache = 0; // woods #ctfpubmodels
int ctfpubhookweaponprecache = 0; // woods #ctfpubmodels
int grenadecache = -1, rocketcache = -1; // woods #r2g


extern Uint64	maptime; // woods connected map time #maptime
qboolean	endscoreprint = false; // woods pq_confilter+
extern qboolean pausedprint; // woods
extern qboolean countdown; // woods #clearcrxcountdown

extern void CL_DeferredExecConfig (void *cfgname); // woods #execdelay
server_alias_t* server_aliases = NULL; // woods #serveralias

static void CL_AddClientsideModelPrecache (const char *name, int *precache_index)
{
	if (cl.model_count >= MAX_MODELS)
	{
		Con_DWarning ("No room to add clientside model %s\n", name);
		return;
	}

	q_strlcpy (cl.model_name[cl.model_count], name, MAX_QPATH);
	*precache_index = cl.model_count++;
	Mod_TouchModel (name);
}

const char *svc_strings[128] =
{
	"svc_bad",
	"svc_nop",
	"svc_disconnect",
	"svc_updatestat",
	"svc_version",		// [long] server version
	"svc_setview",		// [short] entity number
	"svc_sound",			// <see code>
	"svc_time",			// [float] server time
	"svc_print",			// [string] null terminated string
	"svc_stufftext",		// [string] stuffed into client's console buffer
						// the string should be \n terminated
	"svc_setangle",		// [vec3] set the view angle to this absolute value

	"svc_serverinfo",		// [long] version
						// [string] signon string
						// [string]..[0]model cache [string]...[0]sounds cache
						// [string]..[0]item cache
	"svc_lightstyle",		// [byte] [string]
	"svc_updatename",		// [byte] [string]
	"svc_updatefrags",	// [byte] [short]
	"svc_clientdata",		// <shortbits + data>
	"svc_stopsound",		// <see code>
	"svc_updatecolors",	// [byte] [byte]
	"svc_particle",		// [vec3] <variable>
	"svc_damage",			// [byte] impact [byte] blood [vec3] from

	"svc_spawnstatic",
	/*"OBSOLETE svc_spawnbinary"*/"21 svc_spawnstatic_fte",
	"svc_spawnbaseline",

	"svc_temp_entity",		// <variable>
	"svc_setpause",
	"svc_signonnum",
	"svc_centerprint",
	"svc_killedmonster",
	"svc_foundsecret",
	"svc_spawnstaticsound",
	"svc_intermission",
	"svc_finale",			// [string] music [string] text
	"svc_cdtrack",			// [byte] track [byte] looptrack
	"svc_sellscreen",
	"svc_cutscene",
//johnfitz -- new server messages
	"svc_showpic_dp",	// 35
	"svc_hidepic_dp",	// 36
	"svc_skybox_fitz", // 37					// [string] skyname
	"38/qe_botchat", // 38
	"39", // 39
	"svc_bf_fitz", // 40						// no data
	"svc_fog_fitz", // 41					// [byte] density [byte] red [byte] green [byte] blue [float] time
	"svc_spawnbaseline2_fitz", //42			// support for large modelindex, large framenum, alpha, using flags
	"svc_spawnstatic2_fitz", // 43			// support for large modelindex, large framenum, alpha, using flags
	"svc_spawnstaticsound2_fitz", //	44		// [coord3] [short] samp [byte] vol [byte] aten
	"45/qe_setviews", // 45
	"46/qe_updateping", // 46
	"47/qe_updatesocial", // 47
	"48/qe_updateplinfo", // 48
	"49/qe_rawprint", // 49
//johnfitz

//spike -- particle stuff, and padded to 128 to avoid possible crashes.
	"50 svc_downloaddata_dp/qe_servervars", // 50
	"51 svc_updatestatbyte/qe_seq", // 51
	"52 svc_effect_dp/qe_achievement", // 52
	"53 svc_effect2_dp/qe_chat", // 53
	"54 svc_precache/qe_levelcompleted", // 54	//[short] type+idx [string] name
	"55 svc_baseline2_dp/qe_backtolobby", // 55
	"56 svc_spawnstatic2_dp/qe_localsound", // 56
	"57 svc_entities_dp", // 57
	"58 svc_csqcentities", // 58
	"59 svc_spawnstaticsound2_dp", // 59
	"60 svc_trailparticles", // 60
	"61 svc_pointparticles", // 61
	"62 svc_pointparticles1", // 62
	"63 svc_particle2_fte", // 63
	"64 svc_particle3_fte", // 64
	"65 svc_particle4_fte", // 65
	"66 svc_spawnbaseline_fte", // 66
	"67 svc_customtempent_fte", // 67
	"68 svc_selectsplitscreen_fte", // 68
	"69 svc_showpic_fte", // 69
	"70 svc_hidepic_fte", // 70
	"71 svc_movepic_fte", // 71
	"72 svc_updatepic_fte", // 72
	"73", // 73
	"74", // 74
	"75", // 75
	"76 svc_csqcentities_fte", // 76
	"77", // 77
	"78 svc_updatestatstring_fte", // 78
	"79 svc_updatestatfloat_fte", // 79
	"80", // 80
	"81", // 81
	"82", // 82
	"83 svc_cgamepacket_fte", // 83
	"84 svc_voicechat_fte", // 84
	"85 svc_setangledelta_fte", // 85
	"86 svc_updateentities_fte", // 86
	"87 svc_brushedit_fte", // 87
	"88 svc_updateseats_fte", // 88
	"89", // 89
	"90", // 90
	"91", // 91
	"92", // 92
	"93", // 93
	"94", // 94
	"95", // 95
	"96", // 96
	"97", // 97
	"98", // 98
	"99", // 99
	"100", // 100
	"101", // 101
	"102", // 102
	"103", // 103
	"104", // 104
	"105", // 105
	"106", // 106
	"107", // 107
	"108", // 108
	"109", // 109
	"110", // 110
	"111", // 111
	"112", // 112
	"113", // 113
	"114", // 114
	"115", // 115
	"116", // 116
	"117", // 117
	"118", // 118
	"119", // 119
	"120", // 120
	"121", // 121
	"122", // 122
	"123", // 123
	"124", // 124
	"125", // 125
	"126", // 126
	"127", // 127
};
#define	NUM_SVC_STRINGS	(sizeof(svc_strings) / sizeof(svc_strings[0]))

qboolean warn_about_nehahra_protocol; //johnfitz

extern vec3_t	v_punchangles[2]; //johnfitz
extern double	v_punchangles_times[2]; //spike -- don't assume 10fps...

//=============================================================================

/*
===============
CL_EntityNum

This error checks and tracks the total number of entities
===============
*/
entity_t	*CL_EntityNum (int num)
{
	//johnfitz -- check minimum number too
	if (num < 0)
		Host_Error ("CL_EntityNum: %i is an invalid number",num);
	//john

	if (num >= cl.num_entities)
	{
		if (num >= cl.max_edicts) //johnfitz -- no more MAX_EDICTS
			Host_Error ("CL_EntityNum: %i is an invalid number",num);
		while (cl.num_entities<=num)
		{
			cl.entities[cl.num_entities].baseline = nullentitystate;
			cl.entities[cl.num_entities].lerpflags |= LERP_RESETMOVE|LERP_RESETANIM; //johnfitz
			cl.num_entities++;
		}
	}

	return &cl.entities[num];
}

static int MSG_ReadSize16 (sizebuf_t *sb)
{
	unsigned short ssolid = MSG_ReadShort();
	if (ssolid == ES_SOLID_BSP)
		return ssolid;
	else
	{
		int solid = (unsigned int)(((ssolid>>7) & 0x1F8) - 32+32768)<<16;	/*up can be negative*/
		solid|= ((ssolid & 0x1F)<<3);
		solid|= ((ssolid & 0x3E0)<<6);
		return solid;
	}
}
static unsigned int CLFTE_ReadDelta(unsigned int entnum, entity_state_t *news, const entity_state_t *olds, const entity_state_t *baseline)
{
	unsigned int predbits = 0;
	unsigned int bits;
	
	bits = MSG_ReadByte();
	if (bits & UF_EXTEND1)
		bits |= (unsigned int)MSG_ReadByte()<<8;
	if (bits & UF_EXTEND2)
		bits |= (unsigned int)MSG_ReadByte()<<16;
	if (bits & UF_EXTEND3)
		bits |= (unsigned int)MSG_ReadByte()<<24;

	if (cl_shownet.value >= 3)
		Con_SafePrintf("%3i:     Update %4i 0x%x\n", msg_readcount, entnum, bits);

	if (bits & UF_RESET)
	{
//		Con_Printf("%3i: Reset %i @ %i\n", msg_readcount, entnum, cls.netchan.incoming_sequence);
		*news = *baseline;
	}
	else if (!olds)
	{
		/*reset got lost, probably the data will be filled in later - FIXME: we should probably ignore this entity*/
		if (sv.active)
		{	//for extra debug info
			qcvm_t *old = qcvm;
			qcvm = NULL;
			PR_SwitchQCVM(&sv.qcvm);
			Con_DPrintf("New entity %i(%s / %s) without reset\n", entnum, PR_GetString(EDICT_NUM(entnum)->v.classname), PR_GetString(EDICT_NUM(entnum)->v.model));
			PR_SwitchQCVM(old);
		}
		else
			Con_DPrintf("New entity %i without reset\n", entnum);
		*news = *baseline;
	}
	else
		*news = *olds;
	
	if (bits & UF_FRAME)
	{
		if (bits & UF_16BIT)
			news->frame = MSG_ReadShort();
		else
			news->frame = MSG_ReadByte();
	}

	if (bits & UF_ORIGINXY)
	{
		news->origin[0] = MSG_ReadCoord(cl.protocolflags);
		news->origin[1] = MSG_ReadCoord(cl.protocolflags);
	}
	if (bits & UF_ORIGINZ)
		news->origin[2] = MSG_ReadCoord(cl.protocolflags);

	if ((bits & UF_PREDINFO) && !(cl.protocol_pext2 & PEXT2_PREDINFO))
	{
		//predicted stuff gets more precise angles
		if (bits & UF_ANGLESXZ)
		{
			news->angles[0] = MSG_ReadAngle16(cl.protocolflags);
			news->angles[2] = MSG_ReadAngle16(cl.protocolflags);
		}
		if (bits & UF_ANGLESY)
			news->angles[1] = MSG_ReadAngle16(cl.protocolflags);
	}
	else
	{
		if (bits & UF_ANGLESXZ)
		{
			news->angles[0] = MSG_ReadAngle(cl.protocolflags);
			news->angles[2] = MSG_ReadAngle(cl.protocolflags);
		}
		if (bits & UF_ANGLESY)
			news->angles[1] = MSG_ReadAngle(cl.protocolflags);
	}

	if ((bits & (UF_EFFECTS | UF_EFFECTS2)) == (UF_EFFECTS | UF_EFFECTS2))
		news->effects = MSG_ReadLong();
	else if (bits & UF_EFFECTS2)
		news->effects = (unsigned short)MSG_ReadShort();
	else if (bits & UF_EFFECTS)
		news->effects = MSG_ReadByte();

//	news->movement[0] = 0;
//	news->movement[1] = 0;
//	news->movement[2] = 0;
	news->velocity[0] = 0;
	news->velocity[1] = 0;
	news->velocity[2] = 0;
	if (bits & UF_PREDINFO)
	{
		predbits = MSG_ReadByte();

		if (predbits & UFP_FORWARD)
			/*news->movement[0] =*/ MSG_ReadShort();
		//else
		//	news->movement[0] = 0;
		if (predbits & UFP_SIDE)
			/*news->movement[1] =*/ MSG_ReadShort();
		//else
		//	news->movement[1] = 0;
		if (predbits & UFP_UP)
			/*news->movement[2] =*/ MSG_ReadShort();
		//else
		//	news->movement[2] = 0;
		if (predbits & UFP_MOVETYPE)
			news->pmovetype = MSG_ReadByte();
		if (predbits & UFP_VELOCITYXY)
		{
			news->velocity[0] = MSG_ReadShort();
			news->velocity[1] = MSG_ReadShort();
		}
		else
		{
			news->velocity[0] = 0;
			news->velocity[1] = 0;
		}
		if (predbits & UFP_VELOCITYZ)
			news->velocity[2] = MSG_ReadShort();
		else
			news->velocity[2] = 0;
		if (predbits & UFP_MSEC)	//the msec value is how old the update is (qw clients normally predict without the server running an update every frame)
			/*news->msec =*/ MSG_ReadByte();
		//else
		//	news->msec = 0;

		if (cl.protocol_pext2 & PEXT2_PREDINFO)
		{
			if (predbits & UFP_VIEWANGLE)
			{
				if (bits & UF_ANGLESXZ)
				{
					/*news->vangle[0] =*/ MSG_ReadShort();
					/*news->vangle[2] =*/ MSG_ReadShort();
				}
				if (bits & UF_ANGLESY)
					/*news->vangle[1] =*/ MSG_ReadShort();
			}
		}
		else
		{
			if (predbits & UFP_WEAPONFRAME_OLD)
			{
				int wframe;
				wframe = MSG_ReadByte();
				if (wframe & 0x80)
					wframe = (wframe & 127) | (MSG_ReadByte()<<7);
			}
		}
	}
	else
	{
		//news->msec = 0;
	}

	if (!(predbits & UFP_VIEWANGLE) || !(cl.protocol_pext2 & PEXT2_PREDINFO))
	{/*
		if (bits & UF_ANGLESXZ)
			news->vangle[0] = ANGLE2SHORT(news->angles[0] * ((bits & UF_PREDINFO)?-3:-1));
		if (bits & UF_ANGLESY)
			news->vangle[1] = ANGLE2SHORT(news->angles[1]);
		if (bits & UF_ANGLESXZ)
			news->vangle[2] = ANGLE2SHORT(news->angles[2]);
		*/
	}

	if (bits & UF_MODEL)
	{
		if (bits & UF_16BIT)
			news->modelindex = MSG_ReadShort();
		else
			news->modelindex = MSG_ReadByte();
	}
	if (bits & UF_SKIN)
	{
		if (bits & UF_16BIT)
			news->skin = MSG_ReadShort();
		else
			news->skin = MSG_ReadByte();
	}
	if (bits & UF_COLORMAP)
		news->colormap = MSG_ReadByte();

	if (bits & UF_SOLID)
	{	//knowing the size of an entity is important for prediction
		//without prediction, its a bit pointless.
		if (cl.protocol_pext2 & PEXT2_NEWSIZEENCODING)
		{
			byte enc = MSG_ReadByte();
			if (enc == 0)
				news->solidsize = ES_SOLID_NOT;
			else if (enc == 1)
				news->solidsize = ES_SOLID_BSP;
			else if (enc == 2)
				news->solidsize = ES_SOLID_HULL1;
			else if (enc == 3)
				news->solidsize = ES_SOLID_HULL2;
			else if (enc == 16)
				news->solidsize = MSG_ReadSize16(&net_message);
			else if (enc == 32)
				news->solidsize = MSG_ReadLong();
			else	// untrusted stream: drop the connection like every other
				// parse error here, don't take the whole engine down
				Host_Error ("CL_ParseDelta: unknown solid+size encoding %i", enc);
		}
		else
			news->solidsize = MSG_ReadSize16(&net_message);
	}

	if (bits & UF_FLAGS)
		news->eflags = MSG_ReadByte();

	if (bits & UF_ALPHA)
		news->alpha = (MSG_ReadByte()+1)&0xff;
	if (bits & UF_SCALE)
		news->scale = MSG_ReadByte();
	if (bits & UF_BONEDATA)
	{
		unsigned char fl = MSG_ReadByte();
		if (fl & 0x80)
		{
			//this is NOT finalized
			int i;
			int bonecount = MSG_ReadByte();
			//short *bonedata = AllocateBoneSpace(newp, bonecount, &news->boneoffset);
			for (i = 0; i < bonecount*7; i++)
				/*bonedata[i] =*/ MSG_ReadShort();
			//news->bonecount = bonecount;
		}
		//else
			//news->bonecount = 0;	//oo, it went away.
		if (fl & 0x40)
		{
			/*news->basebone =*/ MSG_ReadByte();
			/*news->baseframe =*/ MSG_ReadShort();
		}
		/*else
		{
			news->basebone = 0;
			news->baseframe = 0;
		}*/

		//fixme: basebone, baseframe, etc.
		if (fl & 0x3f)
			Host_EndGame("unsupported entity delta info\n");
	}
//	else if (news->bonecount)
//	{	//still has bone data from the previous frame.
//		short *bonedata = AllocateBoneSpace(newp, news->bonecount, &news->boneoffset);
//		memcpy(bonedata, oldp->bonedata+olds->boneoffset, sizeof(short)*7*news->bonecount);
//	}

	if (bits & UF_DRAWFLAGS)
	{
		news->drawflags = MSG_ReadByte();
		news->abslight = (news->drawflags & MLS_MASK) >= MLS_ADDLIGHT ? MSG_ReadByte() : 0;
	}
	if (bits & UF_TAGINFO)
	{
		news->tagentity = MSG_ReadEntity(cl.protocol_pext2);
		news->tagindex = MSG_ReadByte();
	}
	if (bits & UF_LIGHT)
	{
		news->light[0] = MSG_ReadShort();
		news->light[1] = MSG_ReadShort();
		news->light[2] = MSG_ReadShort();
		news->light[3] = MSG_ReadShort();
		news->lightstyle = MSG_ReadByte();
		news->lightpflags = MSG_ReadByte();
	}
	if (bits & UF_TRAILEFFECT)
	{
		unsigned short v = MSG_ReadShort();
		news->emiteffectnum = 0;
		news->traileffectnum = v & 0x3fff;
		if (v & 0x8000)
			news->emiteffectnum = MSG_ReadShort() & 0x3fff;
		if (news->traileffectnum >= MAX_PARTICLETYPES)
			news->traileffectnum = 0;
		if (news->emiteffectnum >= MAX_PARTICLETYPES)
			news->emiteffectnum = 0;
	}

	if (bits & UF_COLORMOD)
	{
		news->colormod[0] = MSG_ReadByte();
		news->colormod[1] = MSG_ReadByte();
		news->colormod[2] = MSG_ReadByte();
	}
	if (bits & UF_GLOW)
	{
		news->glowsize = MSG_ReadByte();
		news->glowcolour = MSG_ReadByte();
		news->glowmod[0] = MSG_ReadByte();
		news->glowmod[1] = MSG_ReadByte();
		news->glowmod[2] = MSG_ReadByte();
	}
	if (bits & UF_FATNESS)
		news->fatness = MSG_ReadChar();
	if (bits & UF_MODELINDEX2)
	{
		if (bits & UF_16BIT)
			news->modelindex2 = (unsigned short)MSG_ReadShort();
		else
			news->modelindex2 = MSG_ReadByte();
	}
	if (bits & UF_GRAVITYDIR)
	{
		news->gravitydir[0] = MSG_ReadByte();
		news->gravitydir[1] = MSG_ReadByte();
	}
	if (bits & UF_UNUSED2)
	{
		Host_EndGame("UF_UNUSED2 bit\n");
	}
	if (bits & UF_UNUSED1)
	{
		Host_EndGame("UF_UNUSED1 bit\n");
	}
	return bits;
}
static void CLFTE_ParseBaseline(entity_state_t *es)
{
	CLFTE_ReadDelta(0, es, &nullentitystate, &nullentitystate);
}

//called with both fte+dp deltas
static void CL_EntitiesDeltaed(void)
{
	int			newnum;
	qmodel_t	*model;
	qboolean	forcelink;
	entity_t	*ent;

	for (newnum = 1; newnum < cl.num_entities; newnum++)
	{
		ent = CL_EntityNum(newnum);
		if (!ent->update_type)
			continue;	//not interested in this one

		if (ent->msgtime == cl.mtime[0])
			forcelink = false;	//update got fragmented, don't dirty anything.
		else
		{
			if (ent->msgtime != cl.mtime[1])
				forcelink = true;	// no previous frame to lerp from
			else
				forcelink = false;

			//johnfitz -- lerping
			if (ent->msgtime + 0.2 < cl.mtime[0]) //more than 0.2 seconds since the last message (most entities think every 0.1 sec)
				ent->lerpflags |= LERP_RESETANIM; //if we missed a think, we'd be lerping from the wrong frame

			ent->msgtime = cl.mtime[0];

			if (cl.viewent.model != CL_CTFPugTranslateModel (CL_ViewWeaponModel ())) // woods
			{
				cl.viewent.lerpflags |= LERP_WRESET; // woods #wplerp don't lerp animation across model changes
			}

		// shift the known values for interpolation
			VectorCopy (ent->msg_origins[0], ent->msg_origins[1]);
			VectorCopy (ent->msg_angles[0], ent->msg_angles[1]);

			VectorCopy (ent->netstate.origin, ent->msg_origins[0]);
			VectorCopy (ent->netstate.angles, ent->msg_angles[0]);
		}
		ent->skinnum = ent->netstate.skin;
		ent->effects = ent->netstate.effects;

		//johnfitz -- lerping for movetype_step entities
		if (ent->netstate.eflags & EFLAGS_STEP)
		{
			ent->lerpflags |= LERP_MOVESTEP;
			ent->forcelink = true;
		}
		else
			ent->lerpflags &= ~LERP_MOVESTEP;

		ent->alpha = ent->netstate.alpha;
/*		if (bits & U_LERPFINISH)
		{
			ent->lerpfinish = ent->msgtime + ((float)(MSG_ReadByte()) / 255);
			ent->lerpflags |= LERP_FINISH;
		}
		else*/
			ent->lerpflags &= ~LERP_FINISH;

		model = cl.model_precache[ent->netstate.modelindex];
		if (model != ent->model)
		{
			ent->model = model;
			InvalidateTraceLineCache();
		// automatic animation (torches, etc) can be either all together
		// or randomized
			if (model)
			{
				if (model->synctype == ST_FRAMETIME)
					ent->syncbase = -cl.time;
				else if (model->synctype == ST_RAND)
					ent->syncbase = (float)(rand()&0x7fff) / 0x7fff;
				else
					ent->syncbase = 0.0;
			}
			else
				forcelink = true;	// hack to make null model players work

			ent->lerpflags |= LERP_RESETANIM; //johnfitz -- don't lerp animation across model changes
		}
		else if (model && model->synctype == ST_FRAMETIME && ent->frame != ent->netstate.frame)
			ent->syncbase = -cl.time;
		ent->frame = ent->netstate.frame;

		if ( forcelink )
		{	// didn't have an update last message
			VectorCopy (ent->msg_origins[0], ent->msg_origins[1]);
			VectorCopy (ent->msg_origins[0], ent->origin);
			VectorCopy (ent->msg_angles[0], ent->msg_angles[1]);
			VectorCopy (ent->msg_angles[0], ent->angles);
			ent->forcelink = true;
			ent->snapped = true;
		}
	}
}

/*
==================
CL_ReadServerTime

Reads a server timestamp. cl.time follows it and is turned into int indexes
(texture animation, lightstyles), so a negative, NaN or absurd time from a bad
server or a damaged demo reads as the last good one instead. Written so that
NaN fails the test. Based on libretro tyrquake 84657e9.
==================
*/
#define CL_MAX_SERVER_TIME	10000000.0f	// about 115 days; floats only hold whole seconds by then

static float CL_ReadServerTime (void)
{
	float t = MSG_ReadFloat ();

	if (t >= 0.0f && t < CL_MAX_SERVER_TIME)
		return t;
	Con_DWarning ("ignored bad server time %g\n", t);
	return cl.mtime[0];
}

static void CLFTE_ParseEntitiesUpdate(void)
{
	int newnum;
	qboolean removeflag;
	entity_t *ent;
	float newtime;

	//so the server can know when we got it, and guess which frames we didn't get
	if (cls.netcon && cl.ackframes_count < sizeof(cl.ackframes)/sizeof(cl.ackframes[0]))
		cl.ackframes[cl.ackframes_count++] = NET_QSocketGetSequenceIn(cls.netcon);

	if (cl.protocol_pext2 & PEXT2_PREDINFO)
	{
		double ack_wall = Sys_DoubleTime ();
		int seq = (cl.movemessages&0xffff0000) | (unsigned short)MSG_ReadShort();	//an ack from our input sequences. strictly ascending-or-equal
		if (seq > cl.movemessages)
			seq -= 0x10000;	//check for cl.movemessages overflowing the low 16 bits, and compensate.
		cl.ackedmovemessages = seq;
		CL_TargetPing_NoteCmdAck (seq, ack_wall);
		if (cl_lowlatency.value > 0)
			CL_NoteCmdAck (seq, ack_wall);
		if (netdiag_active) // woods #netgraph
			NetDiag_CmdAck (seq);

		if (cl.qcvm.extglobals.servercommandframe)
			*cl.qcvm.extglobals.servercommandframe = cl.ackedmovemessages;
	}

	newtime = CL_ReadServerTime ();
	if (newtime != cl.mtime[0])
	{	//don't mess up lerps if the server is splitting entities into multiple packets.
		cl.mtime[1] = cl.mtime[0];
		cl.mtime[0] = newtime;
		CL_TargetPing_NoteServerTime (newtime);
		if (cl_lowlatency.value > 0)
			CL_NoteServerSnapshot (newtime, Sys_DoubleTime ());
		if (netdiag_active) // woods #netgraph
			NetDiag_ServerTime (newtime);
	}

	for (;;)
	{
		newnum = (unsigned short)(short)MSG_ReadShort();
		removeflag = !!(newnum & 0x8000);
		if (newnum & 0x4000)
			newnum = (newnum & 0x3fff) | (MSG_ReadByte()<<14);
		else
			newnum &= ~0x8000;

		if ((!newnum && !removeflag) || msg_badread)
			break;

		ent = CL_EntityNum(newnum);

		if (removeflag)
		{	//removal.
			if (cl_shownet.value >= 3)
				Con_SafePrintf("%3i:     Remove %i\n", msg_readcount, newnum);

			if (!newnum)
			{
				/*removal of world - means forget all entities, aka a full reset*/
				if (cl_shownet.value >= 3)
					Con_SafePrintf("%3i:     Reset all\n", msg_readcount);
				for (newnum = 1; newnum < cl.num_entities; newnum++)
				{
					ent = CL_EntityNum(newnum);
					ent->netstate.pmovetype = 0;
					ent->update_type = false;
					ent->model = NULL;
					ent->spawntime = 0;
				}
				InvalidateTraceLineCache();
				cl.requestresend = false;	//we got it.
				continue;
			}
			ent->update_type = false; //no longer valid
			ent->model = NULL;
			ent->spawntime = 0; // woods (iw) #democontrols
			InvalidateTraceLineCache();
			continue;
		}
		else if (ent->update_type)
		{	//simple update
			CLFTE_ReadDelta(newnum, &ent->netstate, &ent->netstate, &ent->baseline);
		}
		else
		{	//we had no previous copy of this entity...
			ent->update_type = true;
			CLFTE_ReadDelta(newnum, &ent->netstate, NULL, &ent->baseline);

			ent->spawntime = cl.mtime[0]; // woods (iw) #democontrols

			//stupid interpolation junk.
			ent->lerpflags |= LERP_RESETMOVE|LERP_RESETANIM;
		}
	}

	CL_EntitiesDeltaed();

	if (cl.protocol_pext2 & PEXT2_PREDINFO)
	{	//stats should normally be sent before the entity data.
		extern cvar_t v_gunkick;
		VectorCopy (cl.mvelocity[0], cl.mvelocity[1]);
		ent = CL_EntityNum(cl.viewentity);
		cl.mvelocity[0][0] = ent->netstate.velocity[0]*(1/8.0);
		cl.mvelocity[0][1] = ent->netstate.velocity[1]*(1/8.0);
		cl.mvelocity[0][2] = ent->netstate.velocity[2]*(1/8.0);
		cl.onground = (ent->netstate.eflags & EFLAGS_ONGROUND)?true:false;


		if (v_gunkick.value == 1)
		{	//truncate away any extra precision, like vanilla/qs would.
			cl.punchangle[0] = cl.stats[STAT_PUNCHANGLE_X];
			cl.punchangle[1] = cl.stats[STAT_PUNCHANGLE_Y];
			cl.punchangle[2] = cl.stats[STAT_PUNCHANGLE_Z];
		}
		else
		{	//woo, more precision
			cl.punchangle[0] = cl.statsf[STAT_PUNCHANGLE_X];
			cl.punchangle[1] = cl.statsf[STAT_PUNCHANGLE_Y];
			cl.punchangle[2] = cl.statsf[STAT_PUNCHANGLE_Z];
		}
		if (v_punchangles[0][0] != cl.punchangle[0] || v_punchangles[0][1] != cl.punchangle[1] || v_punchangles[0][2] != cl.punchangle[2])
		{
			v_punchangles_times[1] = v_punchangles_times[0];
			v_punchangles_times[0] = newtime;

			VectorCopy (v_punchangles[0], v_punchangles[1]);
			VectorCopy (cl.punchangle, v_punchangles[0]);
		}
	}

	if (!cl.requestresend)
	{
		if (cls.signon == SIGNONS - 1)
		{	// first update is the final signon stage
			cls.signon = SIGNONS;
			CL_SignonReply ();
		}
	}
}

static void CSQC_ClearCsEdictForSSQC(size_t entnum)
{
	edict_t *ed;
	if (entnum >= cl.ssqc_to_csqc_max)
		return;	//invalid...

	ed = cl.ssqc_to_csqc[entnum];
	if (ed)
	{
		cl.ssqc_to_csqc[entnum] = NULL;

		//let the csqc know.
		pr_global_struct->self = EDICT_TO_PROG(ed);
		if (qcvm->extfuncs.CSQC_Ent_Remove)
			PR_ExecuteProgram(qcvm->extfuncs.CSQC_Ent_Remove);
		else
			ED_Free(ed);
	}
}
static edict_t *CSQC_EntityFromSelf(void)
{
	unsigned int offset = pr_global_struct->self;
	edict_t *ed;

	if (!offset || offset % qcvm->edict_size || offset / qcvm->edict_size >= (unsigned int)qcvm->num_edicts)
		return NULL;
	ed = PROG_TO_EDICT(offset);
	return ed->free ? NULL : ed;
}

static void CSQC_UpdateCsEdictForSSQC(size_t entnum)
{
	edict_t *ed;
	eval_t *ev;
	qboolean isnew;
	if (entnum >= cl.ssqc_to_csqc_max)
	{
		size_t nc = q_min(MAX_EDICTS, entnum+64);
		void *nptr;
		if (entnum >= nc)
			Host_EndGame("entnum > MAX_EDICTS");
		nptr = realloc(cl.ssqc_to_csqc, nc * sizeof(*cl.ssqc_to_csqc));
		if (!nptr)
			Sys_Error("realloc failure");
		cl.ssqc_to_csqc = nptr;
		memset(cl.ssqc_to_csqc+cl.ssqc_to_csqc_max, 0, (nc-cl.ssqc_to_csqc_max)*sizeof(*cl.ssqc_to_csqc));
		cl.ssqc_to_csqc_max = nc;
	}

	ed = cl.ssqc_to_csqc[entnum];
	if (!ed)
	{
		if (qcvm->extfuncs.CSQC_Ent_Spawn)
		{
			int start = msg_readcount;
			qboolean badread = msg_badread;

			pr_global_struct->self = 0;
			G_FLOAT(OFS_PARM0) = entnum;
			PR_ExecuteProgram(qcvm->extfuncs.CSQC_Ent_Spawn);
			// Only Ent_Update reads the entity payload.
			msg_readcount = start;
			msg_badread = badread;
			ed = CSQC_EntityFromSelf();
		}
		if (!ed)
			ed = ED_Alloc();
		cl.ssqc_to_csqc[entnum] = ed;

		//fill its entnum field too.
		ev = GetEdictFieldValue(ed, qcvm->extfields.entnum);
		if (ev)
			ev->_float = entnum;
		isnew = true;
	}
	else
		isnew = false;

	G_FLOAT(OFS_PARM0) = isnew;
	pr_global_struct->self = EDICT_TO_PROG(ed);
	PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_Ent_Update);
	if (qcvm->extfuncs.CSQC_Ent_Spawn)
		cl.ssqc_to_csqc[entnum] = CSQC_EntityFromSelf();
}

//csqc entities protocol, payload is identical in both fte+dp. just the svcs differ.
void CLFTE_ParseCSQCEntitiesUpdate(void)
{
	if (qcvm->extfuncs.CSQC_Ent_Update)
	{
		unsigned int entnum;
		qboolean removeflag;
		PR_CSQC_SyncGlobals();
		for(;;)
		{
			//replacement deltas now also includes 22bit entity num indicies.
			if (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
			{
				entnum = (unsigned short)MSG_ReadShort();
				removeflag = !!(entnum & 0x8000);
				if (entnum & 0x4000)
					entnum = (entnum & 0x3fff) | (MSG_ReadByte()<<14);
				else
					entnum &= ~0x8000;
			}
			else
			{	//otherwise just a 16bit value, with the high bit used as a 'remove' flag
				entnum = (unsigned short)MSG_ReadShort();
				removeflag = !!(entnum & 0x8000);
				entnum &= ~0x8000;
			}
			if ((!entnum && !removeflag) || msg_badread)
				break;	//end of svc

			if (removeflag)
			{
				if (cl_shownet.value >= 3)
					Con_SafePrintf("%3i:     Remove %i\n", msg_readcount, entnum);
				CSQC_ClearCsEdictForSSQC(entnum);
			}
			else
			{
/*				if (sized)
				{
					packetsize = MSG_ReadShort();
					if (cl_shownet.value >= 3)
						Con_SafePrintf("%3i - %3i:     Update %i\n", msg_readcount, msg_readcount+packetsize-1, entnum);
				}
				else
*/				{
					if (cl_shownet.value >= 3)
						Con_SafePrintf("%3i:     Update %i\n", msg_readcount, entnum);
				}

				CSQC_UpdateCsEdictForSSQC(entnum);
//				if (sized)
//					;//TODO make sure we read the right size...
			}
		}
	}
	else
		Host_Error ("Received svc_csqcentities but unable to parse");
}


//darkplaces protocols 5 to 7 use these
#define E5_FULLUPDATE (1<<0)
#define E5_ORIGIN (1<<1)
#define E5_ANGLES (1<<2)
#define E5_MODEL (1<<3)

#define E5_FRAME (1<<4)
#define E5_SKIN (1<<5)
#define E5_EFFECTS (1<<6)
#define E5_EXTEND1 (1<<7)

#define E5_FLAGS (1<<8)
#define E5_ALPHA (1<<9)
#define E5_SCALE (1<<10)
#define E5_ORIGIN32 (1<<11)

#define E5_ANGLES16 (1<<12)
#define E5_MODEL16 (1<<13)
#define E5_COLORMAP (1<<14)
#define E5_EXTEND2 (1<<15)

#define E5_ATTACHMENT (1<<16)
#define E5_LIGHT (1<<17)
#define E5_GLOW (1<<18)
#define E5_EFFECTS16 (1<<19)

#define E5_EFFECTS32 (1<<20)
#define E5_FRAME16 (1<<21)
#define E5_COLORMOD (1<<22)
#define E5_EXTEND3 (1<<23)

#define E5_GLOWMOD (1<<24)
#define E5_COMPLEXANIMATION (1<<25)
#define E5_TRAILEFFECTNUM (1<<26)
#define E5_UNUSED27 (1<<27)
#define E5_UNUSED28 (1<<28)
#define E5_UNUSED29 (1<<29)
#define E5_UNUSED30 (1<<30)
#define E5_EXTEND4 (1u<<31)

#define E5_ALLUNUSED (E5_UNUSED27|E5_UNUSED28|E5_UNUSED29|E5_UNUSED30|E5_EXTEND4)
#define E5_ALLUNSUPPORTED E5_COMPLEXANIMATION

static void CLDP_ReadDelta(unsigned int entnum, entity_state_t *s, const entity_state_t *olds, const entity_state_t *baseline)
{
	unsigned int bits = MSG_ReadByte();
	if (bits & E5_EXTEND1)
	{
		bits |= (unsigned int)MSG_ReadByte() << 8;
		if (bits & E5_EXTEND2)
		{
			bits |= (unsigned int)MSG_ReadByte() << 16;
			if (bits & E5_EXTEND3)
				bits |= (unsigned int)MSG_ReadByte() << 24;
		}
	}
	if (bits & (E5_ALLUNSUPPORTED|E5_ALLUNUSED))
	{
		if (bits & E5_ALLUNUSED)
			Host_Error ("E5 update contains unknown bits %x", bits & E5_ALLUNUSED);
		else
			Con_DPrintf ("E5 update contains unsupported bits %x", bits & E5_ALLUNSUPPORTED);
	}

	if (bits & E5_FULLUPDATE)
	{
//		Con_Printf("%3i: Reset %i @ %i\n", msg_readcount, entnum, cls.netchan.incoming_sequence);
		*s = *baseline;
	}
	else if (!olds)
	{
		/*reset got lost, probably the data will be filled in later - FIXME: we should probably ignore this entity*/
		Con_DPrintf("New entity %i without reset\n", entnum);
		*s = nullentitystate;
	}
	else
		*s = *olds;

	if (bits & E5_FLAGS)
	{
		int i = MSG_ReadByte();
		s->eflags = i;
	}
	if (bits & E5_ORIGIN)
	{
		if (bits & E5_ORIGIN32)
		{
			s->origin[0] = MSG_ReadFloat();
			s->origin[1] = MSG_ReadFloat();
			s->origin[2] = MSG_ReadFloat();
		}
		else
		{
			s->origin[0] = MSG_ReadShort()*(1/8.0f);
			s->origin[1] = MSG_ReadShort()*(1/8.0f);
			s->origin[2] = MSG_ReadShort()*(1/8.0f);
		}
	}
	if (bits & E5_ANGLES)
	{
		if (bits & E5_ANGLES16)
		{
			s->angles[0] = MSG_ReadAngle(PRFL_SHORTANGLE);
			s->angles[1] = MSG_ReadAngle(PRFL_SHORTANGLE);
			s->angles[2] = MSG_ReadAngle(PRFL_SHORTANGLE);
		}
		else
		{
			s->angles[0] = MSG_ReadChar() * (360.0/256);
			s->angles[1] = MSG_ReadChar() * (360.0/256);
			s->angles[2] = MSG_ReadChar() * (360.0/256);
		}
	}
	if (bits & E5_MODEL)
	{
		if (bits & E5_MODEL16)
			s->modelindex = (unsigned short) MSG_ReadShort();
		else
			s->modelindex = MSG_ReadByte();
	}
	if (bits & E5_FRAME)
	{
		if (bits & E5_FRAME16)
			s->frame = (unsigned short) MSG_ReadShort();
		else
			s->frame = MSG_ReadByte();
	}
	if (bits & E5_SKIN)
		s->skin = MSG_ReadByte();
	if (bits & E5_EFFECTS)
	{
		if (bits & E5_EFFECTS32)
			s->effects = (unsigned int) MSG_ReadLong();
		else if (bits & E5_EFFECTS16)
			s->effects = (unsigned short) MSG_ReadShort();
		else
			s->effects = MSG_ReadByte();
	}
	if (bits & E5_ALPHA)
		s->alpha = (MSG_ReadByte()+1)&0xff;
	if (bits & E5_SCALE)
		s->scale = MSG_ReadByte();
	if (bits & E5_COLORMAP)
		s->colormap = MSG_ReadByte();
	if (bits & E5_ATTACHMENT)
	{
		s->tagentity = MSG_ReadEntity(cl.protocol_pext2);
		s->tagindex = MSG_ReadByte();
	}
	if (bits & E5_LIGHT)
	{
		s->light[0] = MSG_ReadShort();
		s->light[1] = MSG_ReadShort();
		s->light[2] = MSG_ReadShort();
		s->light[3] = MSG_ReadShort();
		s->lightstyle = MSG_ReadByte();
		s->lightpflags = MSG_ReadByte();
	}
	if (bits & E5_GLOW)
	{
		s->glowsize = MSG_ReadByte();
		s->glowcolour = MSG_ReadByte();
	}
	if (bits & E5_COLORMOD)
	{
		s->colormod[0] = MSG_ReadByte();
		s->colormod[1] = MSG_ReadByte();
		s->colormod[2] = MSG_ReadByte();
	}
	if (bits & E5_GLOWMOD)
	{
		s->glowmod[0] = MSG_ReadByte();
		s->glowmod[1] = MSG_ReadByte();
		s->glowmod[2] = MSG_ReadByte();
	}
	if (bits & E5_COMPLEXANIMATION)
	{
		int type = MSG_ReadByte();
		int i, numbones;
		if (type == 4)
		{
			/*modelindex = */MSG_ReadShort();
			numbones = MSG_ReadByte();
			for (i = 0; i < numbones*7; i++)
				/*bonedata[i] =*/ MSG_ReadShort();
		}
		else if (type < 4)
		{	//n-way blends
			type++;
			for (i = 0; i < type; i++)
				/*frame = */MSG_ReadShort();
			for (i = 0; i < type; i++)
				/*age = */MSG_ReadShort();
			for (i = 0; i < type; i++)
				/*frac = */(type==1)?255:MSG_ReadByte();
		}
		else
			Host_Error("E5_COMPLEXANIMATION: Parse error - unknown type %i\n", type);
	}
	if (bits & E5_TRAILEFFECTNUM)
		s->traileffectnum = MSG_ReadShort();
}

//dpp5-7 compat
static void CLDP_ParseEntitiesUpdate(void)
{
	entity_t *ent;
	unsigned short id;
	int ack;
	ack = MSG_ReadLong();	//delta sequence number (must be acked)
	if (cl.ackframes_count < sizeof(cl.ackframes)/sizeof(cl.ackframes[0]))
		cl.ackframes[cl.ackframes_count++] = ack;
	cl.ackedmovemessages = MSG_ReadLong();	//input sequence ack
	CL_TargetPing_NoteCmdAck (cl.ackedmovemessages, Sys_DoubleTime ());
	if (netdiag_active) // woods #netgraph
		NetDiag_CmdAck (cl.ackedmovemessages);
	if (cl.qcvm.extglobals.servercommandframe)
		*cl.qcvm.extglobals.servercommandframe = cl.ackedmovemessages;

	for(;;)
	{
		id = MSG_ReadShort();
		if (msg_badread)
			break;
		if (id & 0x8000)
		{
			id &= ~0x8000;
			if (!id)
				break;	//no more
			ent = CL_EntityNum(id);
			ent->update_type = false;
			ent->model = NULL;
			InvalidateTraceLineCache();
		}
		else
		{
			ent = CL_EntityNum(id);
			CLDP_ReadDelta(id, &ent->netstate, ent->update_type?&ent->netstate:NULL, &ent->baseline);
			ent->update_type = true;
		}
	}

	if (cls.signon == SIGNONS - 1)
	{	// first update is the final signon stage
		cls.signon = SIGNONS;
		CL_SignonReply ();
	}
}


/*
==================
CL_ParseStartSoundPacket
==================
*/
static void CL_ParseStartSoundPacket(void)
{
	vec3_t	pos;
	int	channel, ent;
	int	sound_num;
	int	volume;
	int	field_mask;
	float	attenuation;
	float	timeofs = 0;
	float	pitch = 100;	//percent, for CSQC_Event_Sound (mixer still ignores it)
	int	i;

	field_mask = MSG_ReadByte();

	if (cl.protocol == PROTOCOL_VERSION_BJP3)
		field_mask |= SND_LARGESOUND;

	//spike -- extra flags
	if (field_mask & SND_FTE_MOREFLAGS)
		field_mask |= MSG_ReadUInt64()<<8;

	if (field_mask & SND_VOLUME)
		volume = MSG_ReadByte ();
	else
		volume = DEFAULT_SOUND_PACKET_VOLUME;

	if (field_mask & SND_ATTENUATION)
		attenuation = MSG_ReadByte () / 64.0;
	else
		attenuation = DEFAULT_SOUND_PACKET_ATTENUATION;

	//fte's sound extensions
	if (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
	{
		//spike -- our mixer can't deal with these, so just parse and ignore
		//(pitch is still forwarded to CSQC_Event_Sound, as in FTE)
		if (field_mask & SND_FTE_PITCHADJ)
		{
			int pct = MSG_ReadByte();	//percentage
			if (pct)
				pitch = pct;
		}
		if (field_mask & SND_FTE_TIMEOFS)
			timeofs = MSG_ReadShort() / 1000.0f;
		if (field_mask & SND_FTE_VELOCITY)
		{
			MSG_ReadShort(); //1/8th
			MSG_ReadShort(); //1/8th
			MSG_ReadShort(); //1/8th
		}
	}
	else if (field_mask & (SND_FTE_MOREFLAGS|SND_FTE_PITCHADJ|SND_FTE_TIMEOFS))
		Con_Warning("Unknown meaning for sound flags\n");
	//dp's sound extension
	if (cl.protocol == PROTOCOL_VERSION_DP7 || (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
	{
		if (field_mask & SND_DP_PITCH)
		{	//speed*4000, read unsigned like FTE/DP
			unsigned short speed = (unsigned short)MSG_ReadShort();
			if (speed)
				pitch = speed / 40.f;
		}
	}
	else if (field_mask & SND_DP_PITCH)
		Con_Warning("Unknown meaning for sound flags\n");

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (field_mask & SND_LARGEENTITY)
	{
		ent = (unsigned short) MSG_ReadShort ();
		channel = MSG_ReadByte ();
	}
	else
	{
		channel = (unsigned short) MSG_ReadShort ();
		ent = channel >> 3;
		channel &= 7;
	}

	if (field_mask & SND_LARGESOUND)
		sound_num = (unsigned short) MSG_ReadShort ();
	else
		sound_num = MSG_ReadByte ();
	//johnfitz

	//johnfitz -- check soundnum
	if (sound_num >= MAX_SOUNDS)
		Host_Error ("CL_ParseStartSoundPacket: %i > MAX_SOUNDS", sound_num);
	//johnfitz

	if (ent > cl.max_edicts) //johnfitz -- no more MAX_EDICTS
		Host_Error ("CL_ParseStartSoundPacket: ent = %i", ent);

	for (i = 0; i < 3; i++)
		pos[i] = MSG_ReadCoord (cl.protocolflags);

	// FTE servers implement QuakeC stopsound() by sending svc_sound with sample index 0
	if (!sound_num)
	{
		S_StopSound (ent, channel);
		return;
	}

	if (!CL_DemoSeekActive() && !cl.qcvm.nogameaccess && cl.sound_precache[sound_num] &&
		(cl.qcvm.extfuncs.CSQC_Event_Sound || cl.qcvm.extfuncs.CSQC_ServerSound))
	{
		edict_t *source = (size_t)ent < cl.ssqc_to_csqc_max ? cl.ssqc_to_csqc[ent] : NULL;
		func_t event = cl.qcvm.extfuncs.CSQC_Event_Sound;

		// The legacy callback can only identify its source through self. // woods #csqc
		if (source && source->free)
			source = NULL;
		if (event || source)
		{
			int oldself;
			qboolean handled;
			PR_SwitchQCVM(&cl.qcvm);
			PR_CSQC_SyncGlobals();
			oldself = pr_global_struct->self;
			pr_global_struct->self = source ? EDICT_TO_PROG(source) : 0;
			G_FLOAT(OFS_PARM3) = volume / 255.0f;
			G_FLOAT(OFS_PARM4) = attenuation;
			if (event)
			{
				G_FLOAT(OFS_PARM0) = ent;
				G_FLOAT(OFS_PARM1) = channel;
				G_INT(OFS_PARM2) = PR_MakeTempString(cl.sound_precache[sound_num]->name);
				VectorCopy(pos, G_VECTOR(OFS_PARM5));
				G_FLOAT(OFS_PARM6) = pitch;
				G_FLOAT(OFS_PARM7) = field_mask >> 8;
			}
			else
			{
				G_FLOAT(OFS_PARM0) = channel;
				G_INT(OFS_PARM1) = PR_MakeTempString(cl.sound_precache[sound_num]->name);
				VectorCopy(pos, G_VECTOR(OFS_PARM2));
				G_FLOAT(OFS_PARM5) = field_mask >> 8;
				G_FLOAT(OFS_PARM6) = timeofs;
			}
			G_FLOAT(OFS_RETURN) = 0;
			PR_ExecuteProgram(event ? event : cl.qcvm.extfuncs.CSQC_ServerSound);
			handled = G_FLOAT(OFS_RETURN) != 0;
			pr_global_struct->self = oldself;
			PR_SwitchQCVM(NULL);
			if (handled)
				return;
		}
	}

	S_StartSound (ent, channel, cl.sound_precache[sound_num], pos, volume/255.0, attenuation);
}

#if 0
/*
==================
CL_ParseLocalSound - for 2021 rerelease
==================
*/
void CL_ParseLocalSound(void)
{
	int field_mask, sound_num;

	field_mask = MSG_ReadByte();
	sound_num = (field_mask&SND_LARGESOUND) ? MSG_ReadShort() : MSG_ReadByte();
	if (sound_num >= MAX_SOUNDS)
		Host_Error ("CL_ParseLocalSound: %i > MAX_SOUNDS", sound_num);

	/* Server-triggered local sounds belong to gameplay, not UI feedback.
	 * Channel zero allows overlap without replacing the player's sounds. */
	S_StartSound (cl.viewentity, 0, cl.sound_precache[sound_num], vec3_origin, 1, 1);
}

/*
==================
CL_KeepaliveMessage

When the client is taking a long time to load stuff, send keepalive messages
so the server doesn't disconnect.
==================
*/
static byte	net_olddata[NET_MAXMESSAGE];
static void CL_KeepaliveMessage (void)
{
	float	time;
	static float lastmsg;
	int		ret;
	sizebuf_t	old;
	byte	*olddata;

	if (sv.active)
		return;		// no need if server is local
	if (cls.demoplayback)
		return;

// read messages from server, should just be nops
	olddata = net_olddata;
	old = net_message;
	memcpy (olddata, net_message.data, net_message.cursize);

	do
	{
		ret = CL_GetMessage ();
		switch (ret)
		{
		default:
			Host_Error ("CL_KeepaliveMessage: CL_GetMessage failed");
		case 0:
			break;	// nothing waiting
		case 1:
			Host_Error ("CL_KeepaliveMessage: received a message");
			break;
		case 2:
			if (MSG_ReadByte() != svc_nop)
				Host_Error ("CL_KeepaliveMessage: datagram wasn't a nop");
			break;
		}
	} while (ret);

	net_message = old;
	memcpy (net_message.data, olddata, net_message.cursize);

// check time
	time = Sys_DoubleTime ();
	if (time - lastmsg < 5)
		return;
	lastmsg = time;

// write out a nop
	Con_Printf ("--> client to server keepalive\n");

	MSG_WriteByte (&cls.message, clc_nop);
	NET_SendMessage (cls.netcon, &cls.message);
	SZ_Clear (&cls.message);
}
#endif

/*
==================
CL_ParseServerInfo
==================
*/
static void CL_ParseServerInfo_Load (void);

static void CL_ParseServerInfo (void)
{
	COM_BeginLoadCache ();
	CL_ParseServerInfo_Load ();
	COM_EndLoadCache ();
}

static void CL_ParseServerInfo_Load (void)
{
	const char	*str;
	int		i;
	char protname[64];

	Con_DPrintf ("Serverinfo packet received.\n");
	CL_ConnectTimingMark ("serverinfo received");

	if (cl_autodemo.value && cls.demorecording && !cls.demoplayback)
		Cbuf_AddText("stop\n");

// ericw -- bring up loading plaque for map changes within a demo.
//          it will be hidden in CL_SignonReply.
	if (cls.demoplayback)
		SCR_BeginLoadingPlaque();

	/* Clear the current DMA contents before the incoming level load stalls mixing. */
	S_StopAllSounds (true, false);

//
// wipe the client_state_t struct
//
	i = cl.protocol_dpdownload;	//for some absurd reason, this is sent just before the serverinfo, which just confuses everything.
	CL_LocDownload_Cancel();
	CL_ClearState ();
	cl.protocol_dpdownload = i;

	// woods -- a serverinfo always begins a fresh signon sequence, but
	// CL_ClearState leaves cls.signon alone.  Two level loads close enough
	// together (e.g. "restart" twice a frame apart) both complete server-side
	// before the client parses either signon message, so the stale counter made
	// the second svc_signonnum 1 look like a replay:
	//   Host_Error ("Received signon 1 when at 1")
	// and dropped the player from their own listen server.
	cls.signon = 0;

	if (sv.loadgame)
		V_StopPitchDrift ();

	Key_ClearStates ();
	IN_ClearStates ();

	// parse protocol version number
	for(;;)
	{
		i = MSG_ReadLong ();
		if (i == PROTOCOL_FTE_PEXT1)
		{
			cl.protocol_pext1 = MSG_ReadLong();
			if (cl.protocol_pext1& ~PEXT1_ACCEPTED_CLIENT)
				Host_Error ("Server returned FTE1 protocol extensions that are not supported (%#x)", cl.protocol_pext1 & ~PEXT1_SUPPORTED_CLIENT);
			continue;
		}
		if (i == PROTOCOL_FTE_PEXT2)
		{
			cl.protocol_pext2 = MSG_ReadLong();
			if (cl.protocol_pext2 & ~PEXT2_ACCEPTED_CLIENT)
				Host_Error ("Server returned FTE2 protocol extensions that are not supported (%#x)", cl.protocol_pext2 & ~PEXT2_SUPPORTED_CLIENT);
			continue;
		}
		break;
	}

	//johnfitz -- support multiple protocols
	if (i != PROTOCOL_NETQUAKE && i != PROTOCOL_FITZQUAKE && i != PROTOCOL_RMQ && i != PROTOCOL_VERSION_BJP3 && i != PROTOCOL_VERSION_DP7) {
		Con_Printf ("\n"); //because there's no newline after serverinfo print
		Host_Error ("Server returned version %i, not %i or %i or %i", i, PROTOCOL_NETQUAKE, PROTOCOL_FITZQUAKE, PROTOCOL_RMQ);
	}
	cl.protocol = i;
	//johnfitz

	if (cl.protocol == PROTOCOL_RMQ)
	{
		const unsigned int supportedflags = (PRFL_SHORTANGLE | PRFL_FLOATANGLE | PRFL_24BITCOORD | PRFL_FLOATCOORD | PRFL_EDICTSCALE | PRFL_INT32COORD);
		
		// mh - read protocol flags from server so that we know what protocol features to expect
		cl.protocolflags = (unsigned int) MSG_ReadLong ();
		
		if (0 != (cl.protocolflags & (~supportedflags)))
		{
			Con_Warning("PROTOCOL_RMQ protocolflags %i contains unsupported flags\n", cl.protocolflags);
		}
	}
	else if (cl.protocol == PROTOCOL_VERSION_DP7)
		cl.protocolflags = PRFL_SHORTANGLE|PRFL_FLOATCOORD;
	else cl.protocolflags = 0;

	cl.server_gamedir[0] = 0;
	if (cl.protocol_pext2 & PEXT2_PREDINFO)
	{
		q_strlcpy(cl.server_gamedir, MSG_ReadString(), sizeof(cl.server_gamedir));
		if (!COM_GameDirMatches(cl.server_gamedir))
		{
			cl.wronggamedir = true;
		}
	}

// parse maxclients
	cl.maxclients = MSG_ReadByte ();
	if (cl.maxclients < 1 || cl.maxclients > MAX_SCOREBOARD)
	{
		Host_Error ("Bad maxclients (%u) from server", cl.maxclients);
	}
	cl.scores = (scoreboard_t *) Hunk_AllocName (cl.maxclients*sizeof(*cl.scores), "scores");

	cl.teamscores = Hunk_AllocName (14 * sizeof(*cl.teamscores), "teamscores"); // JPG - for teamscore status bar  rook / woods #pqteam

// parse gametype
	cl.gametype = MSG_ReadByte ();

// parse signon message
	str = MSG_ReadString ();
	q_strlcpy (cl.levelname, str, sizeof(cl.levelname));

//johnfitz -- tell user which protocol this is
	if (developer.value)
	{
		//spike: be a little more verbose about it
		switch(cl.protocol)
		{
		case PROTOCOL_VERSION_DP7:
			q_snprintf(protname, sizeof(protname), "%i(dpp7)", cl.protocol);
			break;
		case PROTOCOL_VERSION_BJP3:
			q_snprintf(protname, sizeof(protname), "%i(bjp3)", cl.protocol);
			break;
		case PROTOCOL_RMQ:
			q_snprintf(protname, sizeof(protname), "%i(rmq)", cl.protocol);
			break;
		case PROTOCOL_FITZQUAKE:
			q_snprintf(protname, sizeof(protname), "%i(fitz)", cl.protocol);
			break;
		case PROTOCOL_NETQUAKE:
			if (NET_QSocketGetProQuakeAngleHack(cls.netcon))
				q_snprintf(protname, sizeof(protname), "%i(proquake)", cl.protocol);
			else
				q_snprintf(protname, sizeof(protname), "%i(vanilla)", cl.protocol);
			break;
		default:
			q_snprintf(protname, sizeof(protname), "%i", cl.protocol);
			break;
		}
		if (cl.protocol_pext2)
		{
			if (cl.protocol == PROTOCOL_NETQUAKE)
				*protname = 0;
			else
				q_strlcat(protname, "+", sizeof(protname));
			q_strlcat(protname, va("fte2(%#x)", cl.protocol_pext2), sizeof(protname));
		}
	}
	else if (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
		q_snprintf(protname, sizeof(protname), "fte%i", cl.protocol);
	else
		q_snprintf(protname, sizeof(protname), "%i", cl.protocol);
	if (con_x)	//some servers try to save spam by skipping the \n. don't make it ugly.
		Con_Printf ("\n");
	Con_Printf ("Using protocol %s\n", protname);

// first we go through and touch all of the precache data that still
// happens to be in the cache, so precaching something else doesn't
// needlessly purge it

// precache models
	memset (cl.model_precache, 0, sizeof(cl.model_precache));
	ogflagprecache = swapflagprecache = swapflagprecache2 = swapflagprecache3 = 0;
	ctfpubflagprecache = 0;
	ctfpubhookprecache = 0;
	ctfpubhookchainprecache = 0;
	ctfpubhookweaponprecache = 0;
	grenadecache = rocketcache = -1;
	for (cl.model_count = 1 ; ; cl.model_count++)
	{
		str = MSG_ReadString ();
		if (!str[0])
			break;
		if (cl.model_count == MAX_MODELS)
		{
			Host_Error ("Server sent too many model precaches");
		}
		q_strlcpy (cl.model_name[cl.model_count], str, MAX_QPATH);

		Mod_TouchModel (str);

		if (!strcmp(str, "progs/flag.mdl")) // find the precache number #alternateflags
		{
			ogflagprecache = cl.model_count;
			ctfpubflagprecache = cl.model_count;
		}

		if (!strcmp(str, "progs/star.mdl")) // woods #ctfpubmodels
			ctfpubhookprecache = cl.model_count;

		if (!strcmp(str, "progs/bit.mdl")) // woods #ctfpubmodels
			ctfpubhookchainprecache = cl.model_count;

		if (!strcmp(str, "progs/v_star.mdl")) // woods #ctfpubmodels
			ctfpubhookweaponprecache = cl.model_count;

		if (!strcmp(str, "progs/grenade.mdl")) // woods #r2g
			grenadecache = cl.model_count;

		if (!strcmp(str, "progs/missile.mdl")) // woods #r2g
			rocketcache = cl.model_count;
	}

	if (COM_FileExists("progs/ctfmodel.mdl", NULL)) // woods -> does client have alternate flag model? Quake Mission Pack 2: Dissolution of Eternity (Rogue) -- official #alternateflags
	{ 
		CL_AddClientsideModelPrecache ("progs/ctfmodel.mdl", &swapflagprecache);
	}

	if (COM_FileExists("progs/flag2.mdl", NULL)) // woods -> does client have alternate flag model #alternateflags
	{
		CL_AddClientsideModelPrecache ("progs/flag2.mdl", &swapflagprecache2);
	}

	if (COM_FileExists("progs/flag3.mdl", NULL)) // woods -> does client have alternate flag model 2 #alternateflags
	{
		CL_AddClientsideModelPrecache ("progs/flag3.mdl", &swapflagprecache3);
	}

	if (!ctfpubflagprecache && COM_FileExists("progs/flag.mdl", NULL)) // woods #ctfpubmodels
	{
		CL_AddClientsideModelPrecache ("progs/flag.mdl", &ctfpubflagprecache);
	}

	if (!ctfpubhookprecache && COM_FileExists("progs/star.mdl", NULL)) // woods #ctfpubmodels
	{
		CL_AddClientsideModelPrecache ("progs/star.mdl", &ctfpubhookprecache);
	}

	if (!ctfpubhookchainprecache && COM_FileExists("progs/bit.mdl", NULL)) // woods #ctfpubmodels
	{
		CL_AddClientsideModelPrecache ("progs/bit.mdl", &ctfpubhookchainprecache);
	}

	if (!ctfpubhookweaponprecache && COM_FileExists("progs/v_star.mdl", NULL)) // woods #ctfpubmodels
	{
		CL_AddClientsideModelPrecache ("progs/v_star.mdl", &ctfpubhookweaponprecache);
	}

	//johnfitz -- check for excessive models
	if (cl.model_count >= 256)
		Con_DWarning ("%i models exceeds standard limit of 256 (max = %d).\n", cl.model_count, MAX_MODELS);
	//johnfitz

// precache sounds
	memset (cl.sound_precache, 0, sizeof(cl.sound_precache));
	for (cl.sound_count = 1 ; ; cl.sound_count++)
	{
		str = MSG_ReadString ();
		if (!str[0])
			break;
		if (cl.sound_count == MAX_SOUNDS)
		{
			Host_Error ("Server sent too many sound precaches");
		}
		q_strlcpy (cl.sound_name[cl.sound_count], str, MAX_QPATH);
		S_TouchSound (str);
	}

	//johnfitz -- check for excessive sounds
	if (cl.sound_count >= 256)
		Con_DWarning ("%i sounds exceeds standard limit of 256 (max = %d).\n", cl.sound_count, MAX_SOUNDS);

//
// now we try to load everything else until a cache allocation fails
//

	// copy the naked name of the map file to the cl structure -- O.S
	COM_StripExtension (COM_SkipPath(cl.model_name[1]), cl.mapname, sizeof(cl.mapname));

	if (cl.levelname[0] == '\0')
		q_strlcpy(cl.levelname, cl.mapname, sizeof cl.levelname);

	// seperate the printfs so the server message can have a color
	Con_Printf ("\n%s\n", Con_Quakebar(40)); //johnfitz
	Con_Printf ("%c%s\n", 2, cl.levelname);

	//johnfitz -- clear out string; we don't consider identical
	//messages to be duplicates if the map has changed in between
	con_lastcenterstring[0] = 0;
	//johnfitz

	Hunk_Check ();		// make sure nothing is hurt

	noclip_anglehack = false;		// noclip is turned off at start

	warn_about_nehahra_protocol = true; //johnfitz -- warn about nehahra protocol hack once per server connection

//johnfitz -- reset developer stats
	memset(&dev_stats, 0, sizeof(dev_stats));
	memset(&dev_peakstats, 0, sizeof(dev_peakstats));
	memset(&dev_overflows, 0, sizeof(dev_overflows));

	cl.requestresend = true;
	cl.ackframes_count = 0;
	if (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
		cl.ackframes[cl.ackframes_count++] = -1;

	//this is here, to try to make sure its a little more obvious that its there.
	if (cl.wronggamedir)
		CL_PrintWrongGameDirWarning();

	S_Voip_MapChange();

	/* A demo can't download anything, so load its precaches now, inside the
	 * serverinfo frame, as vanilla Quake does; otherwise the deferred loading
	 * lands in the first timed timedemo frames. A sky fetch or transfer that
	 * starts here leaves the rest to the usual per-frame path. */
	if (cls.demoplayback)
	{
		extern qboolean curl_download_active;
		int tries;
		for (tries = 0; tries < 4 && !CL_CheckDownloads (); tries++)
			if (cls.download.active || curl_download_active || Sky_AsyncDownload_IsActive ())
				break;
	}
	CL_ConnectTimingMark ("serverinfo parsed");
}

/*
==================
CL_ParseUpdate

Parse an entity update message from the server
If an entities model or origin changes from frame to frame, it must be
relinked.  Other attributes can change without relinking.
==================
*/
static void CL_ParseUpdate (unsigned int bits)
{
	int		i;
	qmodel_t	*model;
	unsigned int	modnum;
	qboolean	forcelink;
	entity_t	*ent;
	int		num;

	if (cls.signon == SIGNONS - 1)
	{	// first update is the final signon stage
		cls.signon = SIGNONS;
		CL_SignonReply ();
	}

	if (bits & U_MOREBITS)
	{
		i = MSG_ReadByte ();
		bits |= (unsigned int)i<<8;
	}

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (cl.protocol == PROTOCOL_FITZQUAKE || cl.protocol == PROTOCOL_RMQ)
	{
		if (bits & U_EXTEND1)
			bits |= (unsigned int)MSG_ReadByte() << 16;
		if (bits & U_EXTEND2)
			bits |= (unsigned int)MSG_ReadByte() << 24;
	}
	//johnfitz

	if (bits & U_LONGENTITY)
		num = MSG_ReadShort ();
	else
		num = MSG_ReadByte ();

	ent = CL_EntityNum (num);

	if (ent->msgtime != cl.mtime[1])
		forcelink = true;	// no previous frame to lerp from
	else
		forcelink = false;

	//johnfitz -- lerping
	if (ent->msgtime + 0.2 < cl.mtime[0]) //more than 0.2 seconds since the last message (most entities think every 0.1 sec)
		ent->lerpflags |= LERP_RESETANIM; //if we missed a think, we'd be lerping from the wrong frame
	//johnfitz

	ent->msgtime = cl.mtime[0];

	//copy the baseline into the netstate for the rest of the code to use.
	//do NOT copy the origin/angles values, so we don't forget them when hipnotic sends a random pointless fastupdate[playerent] at us with its angles. this way our deltas won't forget it.
	//we don't worry too much about extension stuff going stale, because mods tend not to know about that stuff anyway.
	memcpy((char*)&ent->netstate + offsetof(entity_state_t, modelindex), (const char*)&ent->baseline + offsetof(entity_state_t, modelindex), sizeof(ent->baseline) - offsetof(entity_state_t, modelindex));

	if (bits & U_MODEL)
	{
		if (cl.protocol == PROTOCOL_VERSION_BJP3)
			modnum = MSG_ReadShort ();
		else
			modnum = MSG_ReadByte ();
		if (modnum >= MAX_MODELS)
			Host_Error ("CL_ParseModel: bad modnum");
	}
	else
		modnum = ent->baseline.modelindex;

	if (bits & U_FRAME)
		ent->frame = MSG_ReadByte ();
	else
		ent->frame = ent->baseline.frame;

	if (bits & U_COLORMAP)
		ent->netstate.colormap = MSG_ReadByte();
	if (bits & U_SKIN)
		ent->skinnum = MSG_ReadByte();
	else
		ent->skinnum = ent->baseline.skin;
	if (bits & U_EFFECTS)
		ent->effects = MSG_ReadByte();
	else
		ent->effects = ent->baseline.effects;

// shift the known values for interpolation
	VectorCopy (ent->msg_origins[0], ent->msg_origins[1]);
	VectorCopy (ent->msg_angles[0], ent->msg_angles[1]);

	if (bits & U_ORIGIN1)
		ent->msg_origins[0][0] = MSG_ReadCoord (cl.protocolflags);
	else
		ent->msg_origins[0][0] = ent->baseline.origin[0];
	if (bits & U_ANGLE1)
		ent->msg_angles[0][0] = MSG_ReadAngle(cl.protocolflags);
	else
		ent->msg_angles[0][0] = ent->baseline.angles[0];

	if (bits & U_ORIGIN2)
		ent->msg_origins[0][1] = MSG_ReadCoord (cl.protocolflags);
	else
		ent->msg_origins[0][1] = ent->baseline.origin[1];
	if (bits & U_ANGLE2)
		ent->msg_angles[0][1] = MSG_ReadAngle(cl.protocolflags);
	else
		ent->msg_angles[0][1] = ent->baseline.angles[1];

	if (bits & U_ORIGIN3)
		ent->msg_origins[0][2] = MSG_ReadCoord (cl.protocolflags);
	else
		ent->msg_origins[0][2] = ent->baseline.origin[2];
	if (bits & U_ANGLE3)
		ent->msg_angles[0][2] = MSG_ReadAngle(cl.protocolflags);
	else
		ent->msg_angles[0][2] = ent->baseline.angles[2];

	//johnfitz -- lerping for movetype_step entities
	if (bits & U_STEP)
	{
		ent->lerpflags |= LERP_MOVESTEP;
		ent->forcelink = true;
	}
	else
		ent->lerpflags &= ~LERP_MOVESTEP;
	//johnfitz

	//johnfitz -- PROTOCOL_FITZQUAKE and PROTOCOL_NEHAHRA
	if (cl.protocol == PROTOCOL_FITZQUAKE || cl.protocol == PROTOCOL_RMQ)
	{
		if (bits & U_ALPHA)
			ent->alpha = MSG_ReadByte();
		else
			ent->alpha = ent->baseline.alpha;
		if (bits & U_SCALE)
			ent->netstate.scale = MSG_ReadByte(); // PROTOCOL_RMQ
		if (bits & U_FRAME2)
			ent->frame = (ent->frame & 0x00FF) | (MSG_ReadByte() << 8);
		if (bits & U_MODEL2)
		{
			modnum = (modnum & 0x00FF) | (MSG_ReadByte() << 8);
			if (modnum >= MAX_MODELS)
				Host_Error ("CL_ParseModel: bad modnum");
		}
		if (bits & U_LERPFINISH)
		{
			ent->lerpfinish = ent->msgtime + ((float)(MSG_ReadByte()) / 255);
			ent->lerpflags |= LERP_FINISH;
		}
		else
			ent->lerpflags &= ~LERP_FINISH;
	}
	else if (cl.protocol == PROTOCOL_NETQUAKE || cl.protocol == PROTOCOL_VERSION_BJP3)
	{
		//HACK: if this bit is set, assume this is PROTOCOL_NEHAHRA instead of PROTOCOL_NETQUAKE
		if (bits & U_TRANS)
		{
			float a, b;

			if (cl.protocol == PROTOCOL_NETQUAKE && warn_about_nehahra_protocol)
			{
				Con_Warning ("nonstandard update bit, assuming Nehahra protocol\n");
				warn_about_nehahra_protocol = false;
			}

			a = MSG_ReadFloat();
			b = MSG_ReadFloat(); //alpha
			if (a == 2)
			{
				if (MSG_ReadFloat() >= 0.5) //parse fullbright, even if we don't use it yet.
					ent->effects |= EF_FULLBRIGHT;
			}
			ent->alpha = ENTALPHA_ENCODE(b);
		}
		else
			ent->alpha = ent->baseline.alpha;
	}
	else
		ent->alpha = ent->baseline.alpha;
	//johnfitz

	ent->netstate.modelindex = (unsigned short)modnum; // woods #r2g

	//johnfitz -- moved here from above
	model = cl.model_precache[modnum];
	if (model != ent->model)
	{
		ent->model = model;
		InvalidateTraceLineCache();
	// automatic animation (torches, etc) can be either all together
	// or randomized
		if (model)
		{
			if (model->synctype == ST_RAND)
				ent->syncbase = (float)(rand()&0x7fff) / 0x7fff;
			else
				ent->syncbase = 0.0;
		}
		else
			forcelink = true;	// hack to make null model players work

		ent->lerpflags |= LERP_RESETANIM; //johnfitz -- don't lerp animation across model changes
	}
	//johnfitz

	if ( forcelink )
	{	// didn't have an update last message
		VectorCopy (ent->msg_origins[0], ent->msg_origins[1]);
		VectorCopy (ent->msg_origins[0], ent->origin);
		VectorCopy (ent->msg_angles[0], ent->msg_angles[1]);
		VectorCopy (ent->msg_angles[0], ent->angles);
		ent->forcelink = true;
		ent->snapped = true;
	}
}

/*
==================
CL_ParseBaseline
==================
*/
static void CL_ParseBaseline (entity_t *ent, int version) //johnfitz -- added argument
{
	int	i;
	int bits, unknownbits;

	if (version == 6)
	{
		CLFTE_ParseBaseline(&ent->baseline);
		return;
	}

	ent->baseline = nullentitystate;

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (cl.protocol == PROTOCOL_VERSION_BJP3 && version == 1)
		bits = B_LARGEMODEL;
	else if (version == 7)
		bits = B_LARGEMODEL|B_LARGEFRAME;	//dpp7's spawnstatic2
	else
		bits = (version == 2) ? MSG_ReadByte() : 0;
	ent->baseline.modelindex = (bits & B_LARGEMODEL) ? MSG_ReadShort() : MSG_ReadByte();
	ent->baseline.frame = (bits & B_LARGEFRAME) ? MSG_ReadShort() : MSG_ReadByte();
	//johnfitz

	ent->baseline.colormap = MSG_ReadByte();
	ent->baseline.skin = MSG_ReadByte();
	for (i = 0; i < 3; i++)
	{
		ent->baseline.origin[i] = MSG_ReadCoord (cl.protocolflags);
		ent->baseline.angles[i] = MSG_ReadAngle (cl.protocolflags);
	}

	if (bits & B_ALPHA)
		ent->baseline.alpha = MSG_ReadByte();
	if (bits & B_SCALE)	//not actually valid in 666, but reading anyway for servers that don't distinguish properly. The warning will have to suffice.
		ent->baseline.scale = MSG_ReadByte();

	if (cl.protocol == PROTOCOL_RMQ)
		unknownbits = ~(B_LARGEMODEL|B_LARGEFRAME|B_ALPHA|B_SCALE);
	else
		unknownbits = ~(B_LARGEMODEL|B_LARGEFRAME|B_ALPHA);
	if (bits & unknownbits)
		Con_Warning("CL_ParseBaseline: Unknown bits %#x\n", bits & unknownbits);
}



/*
==================
CL_ParseClientdata

Server information pertaining to this client only

Spike -- tweaked this function to ensure float stats get set as well as int ones (so csqc can't get confused).
==================
*/
static void CL_ParseClientdata (void)
{
	int		i;
	unsigned int	bits; //johnfitz

	bits = (unsigned short)MSG_ReadShort (); //johnfitz -- read bits here isntead of in CL_ParseServerMessage()

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (bits & SU_EXTEND1)
		bits |= (unsigned int)MSG_ReadByte() << 16;
	if (bits & SU_EXTEND2)
		bits |= (unsigned int)MSG_ReadByte() << 24;
	//johnfitz

	if (cl.protocol != PROTOCOL_VERSION_DP7)
		bits |= SU_ITEMS;

	if (bits & SU_VIEWHEIGHT)
		CL_SetStati(STAT_VIEWHEIGHT, MSG_ReadChar ());
	else if (cl.protocol != PROTOCOL_VERSION_DP7)
		CL_SetStati(STAT_VIEWHEIGHT, DEFAULT_VIEWHEIGHT);

	if (bits & SU_IDEALPITCH)
		CL_SetStati(STAT_IDEALPITCH, MSG_ReadChar ());
	else
		CL_SetStati(STAT_IDEALPITCH, 0);

	VectorCopy (cl.mvelocity[0], cl.mvelocity[1]);
	for (i = 0; i < 3; i++)
	{
		if (bits & (SU_PUNCH1<<i) )
			cl.punchangle[i] = (cl.protocol == PROTOCOL_VERSION_DP7)?MSG_ReadAngle(PRFL_SHORTANGLE):MSG_ReadChar();
		else
			cl.punchangle[i] = 0;

		if (cl.protocol == PROTOCOL_VERSION_DP7)
			if (bits & (DPSU_PUNCHVEC1<<i) )
				/*cl.punchvector[i] = */MSG_ReadCoord(cl.protocolflags);

		if (bits & (SU_VELOCITY1<<i) )
			cl.mvelocity[0][i] = (cl.protocol == PROTOCOL_VERSION_DP7)?MSG_ReadFloat():(MSG_ReadChar()*16);
		else
			cl.mvelocity[0][i] = 0;
	}

	//johnfitz -- update v_punchangles
	if (v_punchangles[0][0] != cl.punchangle[0] || v_punchangles[0][1] != cl.punchangle[1] || v_punchangles[0][2] != cl.punchangle[2])
	{
		v_punchangles_times[1] = v_punchangles_times[0];
		v_punchangles_times[0] = cl.mtime[0];
		VectorCopy (v_punchangles[0], v_punchangles[1]);
		VectorCopy (cl.punchangle, v_punchangles[0]);
	}
	//johnfitz

	if (bits & SU_ITEMS)
		CL_SetStati(STAT_ITEMS, MSG_ReadLong ());

	cl.onground = (bits & SU_ONGROUND) != 0;
	cl.inwater = (bits & SU_INWATER) != 0;

	if (cl.protocol == PROTOCOL_VERSION_DP7)
	{	//dpp7 doesn't really send much here, instead using deltas.
		cl.viewent.alpha = ENTALPHA_DEFAULT;
	}
	else
	{
		unsigned short weaponframe = 0;
		unsigned short armourval = 0;
		unsigned short weaponmodel = 0;
		unsigned int activeweapon;
		short health;
		unsigned short ammo;
		unsigned short ammovals[4];

		if (bits & SU_WEAPONFRAME)
			weaponframe = MSG_ReadByte ();
		if (bits & SU_ARMOR)
			armourval = MSG_ReadByte ();
		if (bits & SU_WEAPON)
		{
			if (cl.protocol == PROTOCOL_VERSION_BJP3)
				weaponmodel = MSG_ReadShort();
			else
				weaponmodel = MSG_ReadByte ();
		}
		health = MSG_ReadShort ();
		ammo = MSG_ReadByte ();
		for (i = 0; i < 4; i++)
			ammovals[i] = MSG_ReadByte ();
		activeweapon = MSG_ReadByte ();
		// the weapon's bit number; some old servers sent 32 for none,
		// which x86 shifted as 0, the same as the 0 we send for none
		if (!standard_quake)
			activeweapon = 1u<<(activeweapon & 31);

		//johnfitz -- PROTOCOL_FITZQUAKE
		if (bits & SU_WEAPON2)
			weaponmodel |= (MSG_ReadByte() << 8);
		if (bits & SU_ARMOR2)
			armourval |= (MSG_ReadByte() << 8);
		if (bits & SU_AMMO2)
			ammo |= (MSG_ReadByte() << 8);
		if (bits & SU_SHELLS2)
			ammovals[0] |= (MSG_ReadByte() << 8);
		if (bits & SU_NAILS2)
			ammovals[1] |= (MSG_ReadByte() << 8);
		if (bits & SU_ROCKETS2)
			ammovals[2] |= (MSG_ReadByte() << 8);
		if (bits & SU_CELLS2)
			ammovals[3] |= (MSG_ReadByte() << 8);
		if (bits & SU_WEAPONFRAME2)
			weaponframe |= (MSG_ReadByte() << 8);
		if (bits & SU_WEAPONALPHA)
			cl.viewent.alpha = MSG_ReadByte();
		else
			cl.viewent.alpha = ENTALPHA_DEFAULT;
		//johnfitz

		CL_SetHudStat(STAT_WEAPONFRAME, weaponframe);
		CL_SetHudStat(STAT_ARMOR, armourval);
		CL_SetHudStat(STAT_WEAPON, weaponmodel);
		CL_SetHudStat(STAT_ACTIVEWEAPON, activeweapon);
		// woods #cdead - detect death/respawn for protocol 15
		if (cl.stats[STAT_HEALTH] > 0 && health <= 0)
		{
			cl.cshifts[CSHIFT_DEAD].destcolor[0] = 70;
			cl.cshifts[CSHIFT_DEAD].destcolor[1] = 0;
			cl.cshifts[CSHIFT_DEAD].destcolor[2] = 0;
			cl.cshifts[CSHIFT_DEAD].percent = 0;
		}
		else if (cl.stats[STAT_HEALTH] <= 0 && health > 0)
		{
			cl.cshifts[CSHIFT_DEAD].percent = 0;
		}
		CL_SetHudStat(STAT_HEALTH, health);
		CL_SetHudStat(STAT_AMMO, ammo);
		CL_SetHudStat(STAT_SHELLS, ammovals[0]);
		CL_SetHudStat(STAT_NAILS, ammovals[1]);
		CL_SetHudStat(STAT_ROCKETS, ammovals[2]);
		CL_SetHudStat(STAT_CELLS, ammovals[3]);
	}

	//johnfitz -- lerping
	//ericw -- this was done before the upper 8 bits of cl.stats[STAT_WEAPON] were filled in, breaking on large maps like zendar.bsp
	if (cl.viewent.model != CL_CTFPugTranslateModel (CL_ViewWeaponModel ()))
	{
		cl.viewent.lerpflags |= LERP_RESETANIM; //don't lerp animation across model changes
	}
	//johnfitz
}

/*
=====================
CL_NewTranslation
=====================
*/
static void CL_NewTranslation (int slot, int vanillacolour)
{
	if (slot < 0 || slot >= cl.maxclients)	// cl.scores holds exactly maxclients entries
		Host_Error ("CL_NewTranslation: slot %i out of range (maxclients %i)", slot, cl.maxclients);

	cl.scores[slot].shirt = CL_PLColours_FromLegacy((vanillacolour>>4)&0xf);
	cl.scores[slot].pants = CL_PLColours_FromLegacy((vanillacolour>>0)&0xf);
}

/*
=====================
CL_ParseStatic
=====================
*/
static void CL_ParseStatic (int version) //johnfitz -- added a parameter
{
	entity_t *ent;
	int		i;

	i = cl.num_statics;
	if (i >= cl.max_static_entities)
	{
		int ec = 64;
		struct cl_static_entities_s *newstatics = realloc(cl.static_entities, sizeof(*newstatics) * (cl.max_static_entities+ec));
		entity_t *newents = Hunk_Alloc(sizeof(*newents) * ec);
		if (!newstatics || !newents)
			Host_Error ("Too many static entities");
		cl.static_entities = newstatics;
		while (ec--)
			cl.static_entities[cl.max_static_entities++].ent = newents++;
	}

	ent = cl.static_entities[i].ent;
	CL_ParseBaseline (ent, version); //johnfitz -- added second parameter
	if (msg_badread || ent->baseline.modelindex >= MAX_MODELS)
		Host_Error ("CL_ParseStatic: invalid model index or truncated entity");
	cl.num_statics++;

// copy it to the current state

	ent->netstate = ent->baseline;
	ent->eflags = ent->netstate.eflags; //spike -- annoying and probably not used anyway, but w/e

	ent->trailstate = NULL;
	ent->emitstate = NULL;
	ent->is_static = true;
	// The world normally loads after the statics arrive, and CL_CheckDownloads then
	// sets and links every static that has no model yet. A model svcdp_precache has
	// already loaded must wait for that too, or the static would never be linked.
	ent->model = cl.worldmodel ? cl.model_precache[ent->baseline.modelindex] : NULL;
	ent->lerpflags |= LERP_RESETANIM; //johnfitz -- lerping
	ent->frame = ent->baseline.frame;

	ent->skinnum = ent->baseline.skin;
	ent->effects = ent->baseline.effects;
	ent->alpha = ent->baseline.alpha; //johnfitz -- alpha
	VectorCopy (ent->baseline.origin, ent->origin);
	VectorCopy (ent->baseline.angles, ent->angles);
	CL_LinkStaticEnt(&cl.static_entities[i]);
	InvalidateTraceLineCache();
}

/*
=============================================================================

			CLIENT-SIDE LIGHT_CANDLE COMPATIBILITY

Arcane Dimensions, Copper, and progs_dump share the light_candle classname,
but use different models and mapper keys.  Servers whose QC does not implement
the classname cannot safely precache those optional models for every client.
Build purely local static entities from the BSP entity lump instead.  A server
that does provide any candle model suppresses this fallback, preventing double
rendering when the native mod is in use.

=============================================================================
*/

typedef enum
{
	CLCANDLE_NONE,
	CLCANDLE_AD,
	CLCANDLE_COPPER,
	CLCANDLE_PROGSDUMP,
	CLCANDLE_CUSTOM
} clcandle_family_t;

typedef struct
{
	vec3_t	origin;
	vec3_t	angles;
	char	model[MAX_QPATH];
	float	lip;
	float	alpha;
	float	scale;
	int		spawnflags;
	int		height;
	int		width;
	int		t_width;
	int		frame;
	int		skin;
	qboolean has_origin;
	qboolean has_model;
	qboolean has_lip;
	qboolean has_height;
	qboolean has_width;
	qboolean has_t_width;
	qboolean has_frame;
	qboolean has_alpha;
	qboolean has_scale;
} clcandle_def_t;

static const char *clcandle_ad_models[] =
{
	"progs/misc_candle1.mdl",
	"progs/misc_candle2.mdl",
	"progs/misc_candle3.mdl"
};

static const char *clcandle_copper_models[] =
{
	"progs/candle1.mdl",
	"progs/candle2.mdl",
	"progs/candle3.mdl"
};

static const char *clcandle_progsdump_model = "progs/candle.mdl";

static qboolean CL_CandleServerPrecachedModel (const char *name)
{
	int i;

	for (i = 1; i < cl.model_count; i++)
	{
		if (!q_strcasecmp (cl.model_name[i], name))
			return true;
	}
	return false;
}

static qboolean CL_CandleServerProvidesModels (void)
{
	int i;

	for (i = 1; i < cl.model_count; i++)
	{
		if (q_strcasestr (COM_SkipPath (cl.model_name[i]), "candle"))
			return true;
	}
	return false;
}

static qboolean CL_CandleModelAvailable (const char *name, qboolean samepath)
{
	unsigned int path_id;

	if (!COM_FileExists (name, &path_id))
		return false;
	return !samepath || path_id == cl.worldmodel->path_id;
}

static qboolean CL_CandleFamilyAvailable (clcandle_family_t family, qboolean samepath)
{
	int i;

	switch (family)
	{
	case CLCANDLE_AD:
		for (i = 0; i < (int)Q_COUNTOF (clcandle_ad_models); i++)
			if (CL_CandleModelAvailable (clcandle_ad_models[i], samepath))
				return true;
		break;
	case CLCANDLE_COPPER:
		for (i = 0; i < (int)Q_COUNTOF (clcandle_copper_models); i++)
			if (CL_CandleModelAvailable (clcandle_copper_models[i], samepath))
				return true;
		break;
	case CLCANDLE_PROGSDUMP:
		return CL_CandleModelAvailable (clcandle_progsdump_model, samepath);
	default:
		break;
	}
	return false;
}

static clcandle_family_t CL_CandleFamilyForModel (const char *name)
{
	int i;

	for (i = 0; i < (int)Q_COUNTOF (clcandle_ad_models); i++)
		if (!q_strcasecmp (name, clcandle_ad_models[i]))
			return CLCANDLE_AD;
	for (i = 0; i < (int)Q_COUNTOF (clcandle_copper_models); i++)
		if (!q_strcasecmp (name, clcandle_copper_models[i]))
			return CLCANDLE_COPPER;
	if (!q_strcasecmp (name, clcandle_progsdump_model))
		return CLCANDLE_PROGSDUMP;
	return CLCANDLE_CUSTOM;
}

static clcandle_family_t CL_CandleChooseFamily (const clcandle_def_t *def)
{
	clcandle_family_t family;

	if (def->has_model)
		return CL_CandleFamilyForModel (def->model);

	// These keys uniquely identify the AD and Copper conventions.
	if (def->has_t_width || def->has_lip)
		return CLCANDLE_AD;
	if (def->has_width || (def->spawnflags & 4))
		return CLCANDLE_COPPER;

	// Prefer assets packaged alongside the map over inherited search paths.
	for (family = CLCANDLE_AD; family <= CLCANDLE_PROGSDUMP; family++)
		if (CL_CandleFamilyAvailable (family, true))
			return family;

	// An AD random height is also a unique convention.
	if (def->has_height && def->height < 0)
		return CLCANDLE_AD;

	// Finally use whichever supported family is installed.  This ordering
	// matches the richer mapper convention before falling back to one model.
	for (family = CLCANDLE_AD; family <= CLCANDLE_PROGSDUMP; family++)
		if (CL_CandleFamilyAvailable (family, false))
			return family;

	return CLCANDLE_NONE;
}

static unsigned int CL_CandleHash (const clcandle_def_t *def, int entnum, unsigned int salt)
{
	unsigned int hash = COM_HashBlock (def->origin, sizeof(def->origin));

	hash ^= (unsigned int)entnum * 0x9e3779b9u;
	hash ^= salt + (hash << 6) + (hash >> 2);
	return hash;
}

static int CL_CandleVariant (const clcandle_def_t *def, int entnum, unsigned int salt)
{
	return 1 + (int)(CL_CandleHash (def, entnum, salt) % 3);
}

static qboolean CL_CandleInhibited (const clcandle_def_t *def)
{
	if (cl.gametype == GAME_DEATHMATCH)
		return (def->spawnflags & SPAWNFLAG_NOT_DEATHMATCH) != 0;

	// A remote cooperative server does not transmit its skill setting.  Only
	// apply skill inhibition when this client can know the authoritative value.
	if (cl.maxclients == 1)
	{
		if (current_skill == 0 && (def->spawnflags & SPAWNFLAG_NOT_EASY))
			return true;
		if (current_skill == 1 && (def->spawnflags & SPAWNFLAG_NOT_MEDIUM))
			return true;
		if (current_skill >= 2 && (def->spawnflags & SPAWNFLAG_NOT_HARD))
			return true;
	}
	return false;
}

static void CL_CandleResolve (clcandle_def_t *def, int entnum,
	clcandle_family_t family, const char **modelname, int *frame)
{
	int height, width;

	*modelname = NULL;
	*frame = def->has_frame ? def->frame : 0;

	if (def->has_model)
		*modelname = def->model;

	switch (family)
	{
	case CLCANDLE_AD:
		height = def->height;
		if (height < 0)
			height = CL_CandleVariant (def, entnum, 0x41444854u);
		if (height != 1 && height != 2)
			height = 3;
		if (!*modelname)
			*modelname = clcandle_ad_models[height - 1];

		width = def->t_width;
		if (width < 0)
			width = CL_CandleVariant (def, entnum, 0x41445744u);
		else if (!width || width > 3)
			width = 1;
		*frame = (width - 1) * 2 + ((def->spawnflags & 2) ? 0 : 1);

		def->origin[2] -= def->has_lip ? def->lip : 16.0f;
		if (def->angles[1] <= 0)
			def->angles[1] = (float)(CL_CandleHash (def, entnum, 0x41445941u) % 360);
		break;

	case CLCANDLE_COPPER:
		height = def->height;
		if (!height)
			height = 1 + (int)fmod (fabs (fmod (def->origin[0], 11.0f) +
			fmod (def->origin[1], 7.0f) - def->origin[2]), 3.0f);
		if (height < 1 || height > 3)
			return;
		if (!*modelname)
			*modelname = clcandle_copper_models[height - 1];

		width = def->width;
		if (!width)
			width = 1 + (int)fmod (fabs (fmod (def->origin[0], 5.0f) +
				fmod (def->origin[1], 13.0f) - def->origin[2]), 3.0f);
		if (width == 1)
			*frame = 4;
		else if (width == 3)
			*frame = 2;
		else
			*frame = 0;
		if (!(def->spawnflags & 1))
			(*frame)++;

		if (!def->angles[0] && !def->angles[1] && !def->angles[2])
			def->angles[1] = (float)((int)fmod (fabs (fmod (def->origin[0], 17.0f) +
				fmod (def->origin[1], 23.0f) - def->origin[2]), 10.0f) * 36);
		break;

	case CLCANDLE_PROGSDUMP:
		if (!*modelname)
			*modelname = clcandle_progsdump_model;
		break;

	case CLCANDLE_CUSTOM:
		break;

	default:
		return;
	}
}

static entity_t *CL_CandleAllocStatic (void)
{
	entity_t *ent;
	int i = cl.num_statics;

	if (i >= cl.max_static_entities)
	{
		int ec = 64;
		struct cl_static_entities_s *newstatics = realloc (cl.static_entities,
			sizeof(*newstatics) * (cl.max_static_entities + ec));
		entity_t *newents = Hunk_Alloc (sizeof(*newents) * ec);
		if (!newstatics || !newents)
			Host_Error ("Too many static entities");
		cl.static_entities = newstatics;
		while (ec--)
			cl.static_entities[cl.max_static_entities++].ent = newents++;
	}

	ent = cl.static_entities[i].ent;
	memset (ent, 0, sizeof(*ent));
	cl.static_entities[i].num_clusters = 0;
	cl.num_statics++;
	return ent;
}

static qboolean CL_CandleSpawn (clcandle_def_t *def, int entnum,
	clcandle_family_t family)
{
	const char *modelname;
	qmodel_t *model;
	entity_t *ent;
	int frame;

	CL_CandleResolve (def, entnum, family, &modelname, &frame);
	if (!modelname || !modelname[0])
		return false;
	if (CL_CandleServerPrecachedModel (modelname))
		return false;
	if (!COM_FileExists (modelname, NULL))
		return false;

	model = Mod_ForName (modelname, false);
	if (!model)
		return false;

	ent = CL_CandleAllocStatic ();
	ent->baseline = nullentitystate;
	ent->baseline.frame = frame;
	ent->baseline.skin = def->skin;
	ent->baseline.alpha = def->has_alpha ?
		ENTALPHA_ENCODE (CLAMP (0.0f, def->alpha, 1.0f)) : ENTALPHA_DEFAULT;
	ent->baseline.scale = def->has_scale ?
		ENTSCALE_ENCODE (CLAMP (1.0f / ENTSCALE_DEFAULT, def->scale,
			255.0f / ENTSCALE_DEFAULT)) : ENTSCALE_DEFAULT;
	VectorCopy (def->origin, ent->baseline.origin);
	VectorCopy (def->angles, ent->baseline.angles);

	ent->netstate = ent->baseline;
	ent->is_static = true;
	ent->is_client_candle = true;
	ent->model = model;
	ent->lerpflags = LERP_RESETANIM;
	ent->frame = ent->baseline.frame;
	ent->skinnum = ent->baseline.skin;
	ent->alpha = ent->baseline.alpha;
	ent->syncbase = (CL_CandleHash (def, entnum, 0x43414e44u) & 0xffff) / 65536.0f;
	VectorCopy (ent->baseline.origin, ent->origin);
	VectorCopy (ent->baseline.angles, ent->angles);
	CL_LinkStaticEnt (&cl.static_entities[cl.num_statics - 1]);
	InvalidateTraceLineCache ();
	return true;
}

void CL_SpawnClientLightCandles (void)
{
	const char *data;
	char key[128], value[1024], classname[64];
	clcandle_def_t def;
	clcandle_family_t family;
	int found = 0, spawned = 0, missing = 0, inhibited = 0, entnum = 0;

	if (!cl.worldmodel || !cl.worldmodel->entities)
		return;
	if (cl.light_candles_initialized)
		return;
	cl.light_candles_initialized = true;
	if (CL_CandleServerProvidesModels ())
	{
		Con_DPrintf ("light_candle: server provides candle models; client fallback disabled\n");
		return;
	}

	data = cl.worldmodel->entities;
	while (1)
	{
		data = COM_Parse (data);
		if (!data)
			break;
		if (com_token[0] != '{')
		{
			Con_DPrintf ("light_candle: malformed entity lump\n");
			return;
		}

		memset (&def, 0, sizeof(def));
		def.scale = 1.0f;
		classname[0] = 0;
		entnum++;

		while (1)
		{
			data = COM_Parse (data);
			if (!data)
				return;
			if (com_token[0] == '}')
				break;
			q_strlcpy (key, com_token, sizeof(key));

			data = COM_ParseEx (data, CPE_ALLOWTRUNC);
			if (!data)
				return;
			q_strlcpy (value, com_token, sizeof(value));

			if (!strcmp (key, "classname"))
				q_strlcpy (classname, value, sizeof(classname));
			else if (!strcmp (key, "origin"))
			{
				if (sscanf (value, "%f %f %f", &def.origin[0], &def.origin[1], &def.origin[2]) == 3)
					def.has_origin = true;
			}
			else if (!strcmp (key, "angles"))
				sscanf (value, "%f %f %f", &def.angles[0], &def.angles[1], &def.angles[2]);
			else if (!strcmp (key, "angle"))
			{
				VectorCopy (vec3_origin, def.angles);
				def.angles[1] = Q_atof (value);
			}
			else if (!strcmp (key, "model") || !strcmp (key, "mdl"))
			{
				q_strlcpy (def.model, value, sizeof(def.model));
				def.has_model = def.model[0] != 0;
			}
			else if (!strcmp (key, "spawnflags"))
				def.spawnflags = Q_atoi (value);
			else if (!strcmp (key, "height"))
			{
				def.height = Q_atoi (value);
				def.has_height = true;
			}
			else if (!strcmp (key, "width"))
			{
				def.width = Q_atoi (value);
				def.has_width = true;
			}
			else if (!strcmp (key, "t_width"))
			{
				def.t_width = Q_atoi (value);
				def.has_t_width = true;
			}
			else if (!strcmp (key, "lip"))
			{
				def.lip = Q_atof (value);
				def.has_lip = true;
			}
			else if (!strcmp (key, "frame"))
			{
				def.frame = Q_atoi (value);
				def.has_frame = true;
			}
			else if (!strcmp (key, "skin"))
				def.skin = Q_atoi (value);
			else if (!strcmp (key, "alpha"))
			{
				def.alpha = Q_atof (value);
				def.has_alpha = true;
			}
			else if (!strcmp (key, "scale"))
			{
				def.scale = Q_atof (value);
				def.has_scale = true;
			}
		}

		if (strcmp (classname, "light_candle"))
			continue;
		found++;
		if (!def.has_origin)
		{
			missing++;
			continue;
		}
		if (CL_CandleInhibited (&def))
		{
			inhibited++;
			continue;
		}

		family = CL_CandleChooseFamily (&def);
		if (family != CLCANDLE_NONE && CL_CandleSpawn (&def, entnum, family))
			spawned++;
		else
			missing++;
	}

	if (found)
		Con_DPrintf ("light_candle: %d found, %d client models spawned, %d unavailable, %d inhibited\n",
			found, spawned, missing, inhibited);
}

/*
===================
CL_ParseStaticSound
===================
*/
static void CL_ParseStaticSound (int version) //johnfitz -- added argument
{
	vec3_t		org;
	int			sound_num, vol, atten;
	int			i;

	for (i = 0; i < 3; i++)
		org[i] = MSG_ReadCoord (cl.protocolflags);

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (version == 2)
		sound_num = MSG_ReadShort ();
	else
		sound_num = MSG_ReadByte ();
	//johnfitz

	vol = MSG_ReadByte ();
	atten = MSG_ReadByte ();

	// version 2 reads a signed short straight off the wire; bound it the same
	// way CL_ParseStartSoundPacket does before indexing the precache table
	if (sound_num < 0 || sound_num >= MAX_SOUNDS)
		Host_Error ("CL_ParseStaticSound: sound %i out of range (max %i)", sound_num, MAX_SOUNDS);

	S_StaticSound (cl.sound_precache[sound_num], org, vol, atten);
}

/*
CL_ParsePrecache

spike -- added this mostly for particle effects, but its also used for models+sounds (if needed)
*/
static void CL_ParsePrecache(void)
{
	unsigned short code = MSG_ReadShort();
	unsigned int index = code&0x3fff;
	const char *name = MSG_ReadString();
	switch((code>>14) & 0x3)
	{
	case 0:	//models
		if (index < MAX_MODELS)
		{
			if (cl.model_count == index)
				cl.model_count = index+1;
			q_strlcpy (cl.model_name[index], name, MAX_QPATH);
			if (!strcmp(name, "progs/flag.mdl")) // woods #ctfpubmodels
				ctfpubflagprecache = index;
			if (!strcmp(name, "progs/star.mdl")) // woods #ctfpubmodels
				ctfpubhookprecache = index;
			if (!strcmp(name, "progs/bit.mdl")) // woods #ctfpubmodels
				ctfpubhookchainprecache = index;
			if (!strcmp(name, "progs/v_star.mdl")) // woods #ctfpubmodels
				ctfpubhookweaponprecache = index;
			Mod_TouchModel (name);
			if (!cl.sendprespawn)
			{
				cl.model_precache[index] = Mod_ForName (name, (index==1)?true:false);
				//FIXME: update static entities with that modelindex
				if (cl.model_precache[index] && cl.model_precache[index]->type == mod_brush)
					lightmaps_latecached=true;
			}
		}
		break;
#ifdef PSET_SCRIPT
	case 1:	//particles
		if (index < MAX_PARTICLETYPES)
		{
			if (*name)
			{
				cl.particle_precache[index].name = strcpy(Hunk_Alloc(strlen(name)+1), name);
				cl.particle_precache[index].index = PScript_FindParticleType(cl.particle_precache[index].name);
			}
			else
			{
				cl.particle_precache[index].name = NULL;
				cl.particle_precache[index].index = -1;
			}
		}
		break;
#endif
	case 2:	//sounds
		if (index < MAX_SOUNDS)
		{
			if (cl.sound_count == index)
				cl.sound_count = index+1;
			q_strlcpy (cl.sound_name[index], name, MAX_QPATH);
			cl.sound_precache[index] = S_PrecacheSound (name);
		}
		break;
//	case 3:	//unused
	default:
		Con_Warning("CL_ParsePrecache: unsupported precache type\n");
		break;
	}
}
#ifdef PSET_SCRIPT
int CL_GenerateRandomParticlePrecache(const char *pname);
//small function for simpler reuse
static void CL_ForceProtocolParticles(void)
{
	cl.protocol_particles = true;
	PScript_FindParticleType("effectinfo.");	//make sure this is implicitly loaded.
	COM_Effectinfo_Enumerate(CL_GenerateRandomParticlePrecache);
	Con_Warning("Received svcdp_pointparticles1 but extension not active");
}

/*
CL_RegisterParticles
called when the particle system has changed, and any cached indexes are now probably stale.
*/
void CL_RegisterParticles(void)
{
	int i;

	if (cl.protocol == PROTOCOL_VERSION_DP7)	//dpp7 sucks.
		PScript_FindParticleType("effectinfo.");	//make sure this is implicitly loaded.

	//make sure the precaches know the right effects
	for (i = 0; i < MAX_PARTICLETYPES; i++)
	{
		if (cl.particle_precache[i].name)
			cl.particle_precache[i].index = PScript_FindParticleType(cl.particle_precache[i].name);
		else
			cl.particle_precache[i].index = -1;
	}

	//and make sure models get the right effects+trails etc too
	Mod_ForEachModel(PScript_UpdateModelEffects);
}

/*
CL_ParseParticles

spike -- this handles the various ssqc builtins (the ones that were based on csqc)
*/
static void CL_ParseParticles(int type)
{
	vec3_t org, vel;
	if (type < 0)
	{	//trail
		entity_t *ent;
		int entity = MSG_ReadShort();
		int efnum = (unsigned short)MSG_ReadShort();	//like fteqw: 16-bit unsigned, so never a negative index
		org[0] = MSG_ReadCoord(cl.protocolflags);
		org[1] = MSG_ReadCoord(cl.protocolflags);
		org[2] = MSG_ReadCoord(cl.protocolflags);
		vel[0] = MSG_ReadCoord(cl.protocolflags);
		vel[1] = MSG_ReadCoord(cl.protocolflags);
		vel[2] = MSG_ReadCoord(cl.protocolflags);

		ent = CL_EntityNum(entity);

		if (efnum < MAX_PARTICLETYPES && cl.particle_precache[efnum].name)
			PScript_ParticleTrail(org, vel, cl.particle_precache[efnum].index, 1, 0, NULL, &ent->trailstate);
	}
	else
	{	//point
		int efnum = (unsigned short)MSG_ReadShort();	//like fteqw: 16-bit unsigned, so never a negative index
		int count;
		org[0] = MSG_ReadCoord(cl.protocolflags);
		org[1] = MSG_ReadCoord(cl.protocolflags);
		org[2] = MSG_ReadCoord(cl.protocolflags);
		if (type)
		{
			vel[0] = vel[1] = vel[2] = 0;
			count = 1;
		}
		else
		{
			vel[0] = MSG_ReadCoord(cl.protocolflags);
			vel[1] = MSG_ReadCoord(cl.protocolflags);
			vel[2] = MSG_ReadCoord(cl.protocolflags);
			count = (unsigned short)MSG_ReadShort();	//the server clamps to 0..65535, so read it back unsigned
		}
		if (efnum < MAX_PARTICLETYPES && cl.particle_precache[efnum].name)
		{
			PScript_RunParticleEffectState (org, vel, count, cl.particle_precache[efnum].index, NULL);
		}
	}
}
#endif

qboolean cl_mm2; // woods #con_mm1mute

/* 
=======================
CL_ParseProQuakeMessage -- // begin rook / woods #pqteam JPG - added this function for ProQuake messages
=======================
*/
// JPG - added this
int MSG_ReadBytePQ(void)
{
	return MSG_ReadByte() * 16 + MSG_ReadByte() - 272;
}

// JPG - added this
int MSG_ReadShortPQ(void)
{
	return (MSG_ReadBytePQ() * 256 + MSG_ReadBytePQ());
}

int MSG_PeekByte(void)// JPG - need this to check for ProQuake messages
{
	if (msg_readcount + 1 > net_message.cursize)
	{
		msg_badread = true;
		return -1;
	}

	return (unsigned char)net_message.data[msg_readcount];
}

static void CL_ResetMatchElapsedTime(void)
{
	cl.match_elapsed_time = 0;
	cl.match_elapsed_last_update_time = 0;
	cl.match_elapsed_last_remaining = 0;
	cl.match_elapsed_match_length = 0;
	cl.match_elapsed_seed_samples = 0;
	cl.match_elapsed_overtime_seen = false;
	cl.match_elapsed_valid = false;
}

// Initial seed plus the next two accepted timer samples. Counting samples
// instead of wall time keeps pauses and packet delay from consuming the window.
#define MATCH_ELAPSED_REBASE_SAMPLES 3

static qboolean CL_ParsePositiveMinuteValue(const char *value, int *seconds)
{
	char *end;
	long minutes;

	if (!value[0] || value[0] < '0' || value[0] > '9')
		return false;

	minutes = strtol(value, &end, 10);
	if (*end || minutes <= 0 || minutes > INT_MAX / 60)
		return false;

	if (seconds)
		*seconds = (int)minutes * 60;
	return true;
}

static void CL_UpdateMatchElapsedTime(int minutes, int seconds)
{
	char intermission_buf[16] = "";
	char matchtime_buf[16] = "";
	char timelimit_buf[64] = "";
	qboolean match_length_valid;
	int match_length = 0, remaining;

	// 254 denotes sudden death; seconds outside 0..59 are legacy encoded
	// countdown values. Neither form is a normal match clock sample.
	if (minutes >= 254 || minutes < 0 || minutes > INT_MAX / 60 ||
		seconds < 0 || seconds > 59)
		return;

	remaining = minutes * 60 + seconds;
	Info_GetKey(cl.serverinfo, "intermission", intermission_buf, sizeof(intermission_buf));
	Info_GetKey(cl.serverinfo, "timelimit", timelimit_buf, sizeof(timelimit_buf));
	if (!q_strcasecmp(intermission_buf, "on") ||
		!CL_ParsePositiveMinuteValue(timelimit_buf, NULL))
	{
		CL_ResetMatchElapsedTime();
		return; // only a running timed match publishes a bare positive timelimit
	}

	if (cl.match_elapsed_valid && cl.time < cl.match_elapsed_last_update_time)
		CL_ResetMatchElapsedTime(); // demo rewind: reseed from the replayed sample

	Info_GetKey(cl.serverinfo, "matchtime", matchtime_buf, sizeof(matchtime_buf));
	match_length_valid = CL_ParsePositiveMinuteValue(matchtime_buf, &match_length);

	if (!cl.match_elapsed_valid)
	{
		if (match_length_valid)
		{
			if (remaining > match_length)
				return; // the advertised regulation length cannot describe this sample

			// Seeding from the advertised match length makes late joins start at
			// the actual regulation elapsed time rather than zero. The protocol
			// does not expose an overtime-period number, so a first sample taken
			// during timed OT cannot include already completed periods.
			cl.match_elapsed_time = match_length - remaining;
		}
		else
			cl.match_elapsed_time = 0;

		// Older CRMod servers do not publish a usable match length. Count from
		// the first sample so the feature still works for on-time clients.
		cl.match_elapsed_match_length = match_length_valid ? match_length : 0;
		cl.match_elapsed_seed_samples = 0;
		cl.match_elapsed_overtime_seen = false;
		cl.match_elapsed_valid = true;
	}
	else if (remaining > cl.match_elapsed_last_remaining + 2)
	{
		// CRMod7 resets the remaining clock upward for timed overtime. Finish
		// the preceding period and retain the accumulated elapsed time. Marking
		// this first prevents a future OT matchtime sync from rebasing the clock.
		cl.match_elapsed_time += cl.match_elapsed_last_remaining;
		cl.match_elapsed_overtime_seen = true;
	}
	else if (cl.match_elapsed_seed_samples < MATCH_ELAPSED_REBASE_SAMPLES &&
		!cl.match_elapsed_overtime_seen && match_length_valid &&
		match_length != cl.match_elapsed_match_length && remaining <= match_length)
	{
		// matchtime can arrive after the first timer sample when CRMod7 defers
		// serverinfo publication. Allow one startup rebase instead of latching
		// a previous match's length or reacting to a later rules change.
		cl.match_elapsed_time = match_length - remaining;
		cl.match_elapsed_match_length = match_length;
		cl.match_elapsed_seed_samples = MATCH_ELAPSED_REBASE_SAMPLES;
	}
	else if (remaining <= cl.match_elapsed_last_remaining)
	{
		// Timer packets can be skipped, so advance by the full observed delta.
		cl.match_elapsed_time += cl.match_elapsed_last_remaining - remaining;
	}

	cl.match_elapsed_last_remaining = remaining;
	cl.match_elapsed_last_update_time = cl.time;
	if (cl.match_elapsed_seed_samples < MATCH_ELAPSED_REBASE_SAMPLES)
		cl.match_elapsed_seed_samples++;
}

void CL_ParseProQuakeMessage(void)
{
	int cmd, i;
	int team, shirt, frags;// , ping;

	MSG_ReadByte();//advance after the 'peek' MOD_PROQUAKE(0x01) byte

	cmd = MSG_ReadByte();

	switch (cmd)
	{
	case pqc_new_team:
		Sbar_Changed();
		team = MSG_ReadByte() - 16;
		if (team < 0 || team > 13)	// woods #pqteam -- teamscores holds 14 (colors 0-13); >13 overflowed the hunk alloc
			Host_Error("CL_ParseProQuakeMessage: pqc_new_team invalid team");
		shirt = MSG_ReadByte() - 16;
		cl.teamgame = true;
		cl.teamscores[team].colors = 16 * shirt + team;
		cl.teamscores[team].frags = 0;
		//Con_Printf("pqc_new_team %d %d\n", team, shirt);
		break;

	case pqc_erase_team:
		Sbar_Changed();
		team = MSG_ReadByte() - 16;
		if (team < 0 || team > 13)	// woods #pqteam -- see pqc_new_team
			Host_Error("CL_ParseProQuakeMessage: pqc_erase_team invalid team");
		cl.teamscores[team].colors = 0;
		cl.teamscores[team].frags = 0;		// JPG 3.20 - added this
		//Con_Printf("pqc_erase_team %d\n", team);
		break;

	case pqc_team_frags:
		Sbar_Changed();
		cl.teamgame = true;
		team = MSG_ReadByte() - 16;
		if (team < 0 || team > 13)	// woods #pqteam -- see pqc_new_team
			Host_Error("CL_ParseProQuakeMessage: pqc_team_frags invalid team");
		frags = MSG_ReadShortPQ();
		if (frags & 32768)
			frags = (frags - 65536);
		cl.teamscores[team].frags = frags;
		//Con_DPrintf (1,"pqc_team_frags %d %d\n", team, frags);
		break;

	case pqc_match_time:
		Sbar_Changed();
		cl.teamgame = true;
		cl.minutes = MSG_ReadBytePQ();
		cl.seconds = MSG_ReadBytePQ();
		CL_UpdateMatchElapsedTime(cl.minutes, cl.seconds);
		cl.last_match_time = cl.time;//todo: fix for demo-rewind
		//Con_Printf("pqc_match_time %d %d\n", cl.minutes, cl.seconds);
		break;

	case pqc_match_reset:
		Sbar_Changed();
		cl.teamgame = true;
		CL_ResetMatchElapsedTime();
		for (i = 0; i < 14; i++)
		{
			cl.teamscores[i].colors = 0;
			cl.teamscores[i].frags = 0;		// JPG 3.20 - added this
		}
		//Con_Printf("pqc_match_reset\n");
		break;
	}
}

static Uint64 last_vote_time = 0; // woods #autovote

static qboolean CL_Autovote_MatchesVoteText(const char* vote_text, const char* token)
{
	if (!vote_text[0] || !token[0])
		return false;

	if (q_strcasestr(vote_text, token))
		return true;

	if (!q_strcasecmp(token, "timelimit") && q_strcasestr(vote_text, "match length"))
		return true;

	if (!q_strcasecmp(token, "match length") && q_strcasestr(vote_text, "timelimit"))
		return true;

	if (!q_strcasecmp(token, "ctf") &&
		(q_strcasestr(vote_text, "capture the flag") || q_strcasestr(vote_text, "ctf duel")))
		return true;

	if (!q_strcasecmp(token, "dm") &&
		(q_strcasestr(vote_text, "deathmatch") || q_strcasestr(vote_text, "free for all")))
		return true;

	if (!q_strcasecmp(token, "obits") && q_strcasestr(vote_text, "obituaries"))
		return true;

	return false;
}

static qboolean CL_Autovote_ShouldExcludeVote(const char* string)
{
	char qfrequests[13] = { 242, 229, 241, 245, 229, 243, 244, 243, ' ', 't', 'o', ' ', '\0' };
	char qfmatchlength[13] = { 237, 225, 244, 227, 232, 32, 236, 229, 238, 231, 244, 232, '\0' };
	const char* requester_start = string;
	const char* requester_end = NULL;
	const char* vote_start = NULL;
	char requester[256] = { 0 };
	char vote_text[256] = { 0 };
	char listbuf[1024];
	char* token;
	char* saveptr;
	qboolean include_mode = false; // false = exclude mode (default)
	qboolean matched = false;

	if (!cl_autovote_list.string[0])
		return false;

	requester_end = strstr(string, " requests to ");
	if (requester_end)
		vote_start = requester_end + strlen(" requests to ");
	if (!requester_end)
	{
		requester_end = strstr(string, "Request to ");
		if (requester_end)
			vote_start = requester_end + strlen("Request to ");
	}
	if (!requester_end)
	{
		requester_end = strstr(string, qfrequests);
		if (requester_end)
			vote_start = requester_end + strlen(qfrequests);
	}
	if (!requester_end)
	{
		requester_end = strstr(string, "match length");
		if (requester_end)
			q_strlcpy(vote_text, "match length", sizeof(vote_text));
	}
	if (!requester_end)
	{
		requester_end = strstr(string, qfmatchlength);
		if (requester_end)
			q_strlcpy(vote_text, "match length", sizeof(vote_text));
	}
	if (!requester_end)
		return false;

	while (*requester_start && q_isspace((unsigned char)*requester_start))
		requester_start++;

	while (requester_end > requester_start && q_isspace((unsigned char)requester_end[-1]))
		requester_end--;

	if (requester_end > requester_start)
	{
		if ((size_t)(requester_end - requester_start) >= sizeof(requester))
			requester_end = requester_start + sizeof(requester) - 1;

		memcpy(requester, requester_start, requester_end - requester_start);
		requester[requester_end - requester_start] = '\0';
	}

	if (vote_start && !vote_text[0])
	{
		const char* vote_end;

		while (*vote_start && q_isspace((unsigned char)*vote_start))
			vote_start++;

		vote_end = vote_start + strlen(vote_start);
		while (vote_end > vote_start && q_isspace((unsigned char)vote_end[-1]))
			vote_end--;

		if ((size_t)(vote_end - vote_start) >= sizeof(vote_text))
			vote_end = vote_start + sizeof(vote_text) - 1;

		memcpy(vote_text, vote_start, vote_end - vote_start);
		vote_text[vote_end - vote_start] = '\0';
	}

	if (!requester[0] && !vote_text[0])
		return false;

	q_strlcpy(listbuf, cl_autovote_list.string, sizeof(listbuf));

	// first token determines the mode: "exclude" or "include"
	// if neither, default to exclude mode and treat all tokens as entries
	token = SDL_strtok_r(listbuf, ",;", &saveptr);
	if (token)
	{
		while (*token && q_isspace((unsigned char)*token))
			token++;

		if (!q_strcasecmp(token, "exclude"))
		{
			include_mode = false;
			token = SDL_strtok_r(NULL, ",;", &saveptr); // advance past mode token
		}
		else if (!q_strcasecmp(token, "include"))
		{
			include_mode = true;
			token = SDL_strtok_r(NULL, ",;", &saveptr); // advance past mode token
		}
		// else: first token is not a mode keyword, treat it as an entry in exclude mode
	}

	for (; token; token = SDL_strtok_r(NULL, ",;", &saveptr))
	{
		char* token_end;

		while (*token && q_isspace((unsigned char)*token))
			token++;

		if (!*token)
			continue;

		token_end = token + strlen(token);
		while (token_end > token && q_isspace((unsigned char)token_end[-1]))
			*--token_end = '\0';

		if (*token && ((requester[0] && q_strcasestr(requester, token)) ||
			CL_Autovote_MatchesVoteText(vote_text, token)))
		{
			matched = true;
			break;
		}
	}

	if (include_mode)
		return !matched; // include mode: exclude if NOT in the list
	else
		return matched;  // exclude mode: exclude if in the list
}

// woods -- watching through another player's eyes? The keys can arrive after the
// server's "eyecam mode" print, so this runs for userinfo updates as well as prints
void CL_UpdateEyecam (void)
{
	const char	*userinfo = CL_GetSafeRealViewEntityUserinfo ();
	char		observer[10], star_observer[10], observing[32];

	cl.eyecam = false;
	if (cl.gametype != GAME_DEATHMATCH || cls.state != ca_connected)
		return;

	Info_GetKey (userinfo, "observer", observer, sizeof (observer));
	Info_GetKey (userinfo, "*observer", star_observer, sizeof (star_observer));
	Info_GetKey (userinfo, "observing", observing, sizeof (observing));
	cl.eyecam = observing[0] && q_strcasecmp (observing, "off") &&
		(!q_strcasecmp (observer, "eyecam") || !q_strcasecmp (star_observer, "eyecam"));
}

/* 
=======================
CL_ParseProQuakeString -- // begin rook / woods #pqteam
=======================
*/
qboolean CL_ParseProQuakeString(const char* string) // #pqteam
{
	static int checkping = -1;
	int i;
	int a, b, c; // woods #iplog
	const char* s;//R00k
	// JPG 1.05 - for ip logging woods #iplog
	static int remove_status = 0;
	static int begin_status = 0;
	static int playercount = 0;
	static int checkip = -1;	// player whose IP address we're expecting
	// JPG 3.02 - made this more robust.. try to eliminate screwups due to "unconnected" and '\n'
	s = string;
	const char* observer = "null";
	const char* observing = "null";
	const char* mode = "null";
	const char* spectator = "null"; // woods #autovote
	const char* star_observer = "null"; // woods #autovote
	// the info keys above point into these, and are read after the block below
	char buf[10];
	char buf2[32];
	char buf3[10];
	char buf4[10];
	char buf5[10];

	if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected))
	{// am I colored up?
		const char *userinfo = CL_GetSafeRealViewEntityUserinfo();

		observer = Info_GetKey(userinfo, "observer", buf, sizeof(buf)); // userinfo
		star_observer = Info_GetKey(userinfo, "*observer", buf5, sizeof(buf5));  // userinfo
		observing = Info_GetKey(userinfo, "observing", buf2, sizeof(buf2)); // userinfo
		mode = Info_GetKey(userinfo, "mode", buf3, sizeof(buf3)); // userinfo
		spectator = Info_GetKey(userinfo, "*spectator", buf4, sizeof(buf4)); // woods #autovote
	}

	if (cl.modtype == 4) // no *obs key
	{
		if ((!q_strcasecmp(observer, "off") || observer[0] == '\0') &&
			(!q_strcasecmp(observing, "off") || observing[0] == '\0')) // use info keys to detect
			cl.notobserver = 1;
		else
			cl.notobserver = 0;
	}
	else 
	{
	if ((!q_strcasecmp(observer, "off") || observer[0] == '\0' ||
		!q_strcasecmp(star_observer, "off") || star_observer[0] == '\0') &&
		(!q_strcasecmp(observing, "off") || observing[0] == '\0')) // use info keys to detect
		cl.notobserver = 1;
	else
		cl.notobserver = 0;
	}

	CL_UpdateEyecam ();

	if (((cl.seconds > 0 && cl.seconds != 255) || (cl.minutes > 0 && cl.minutes != 255)) && cl.match_pause_time == 0 && q_strcasecmp(mode, "ffa")) // is there a match in progress?
		cl.matchinp = 1;
	else
		cl.matchinp = 0;

	if ((strstr(string, "Match Starting") || strstr(string, "Match begins")) && !cls.demoplayback && cl.teamgame) // try get my attention if match beginning IF on team
	{
		if (cl.notobserver) // am I on a team?
		{
			if (!VID_HasInputFocus()) // input focus: a background window under the cursor still has mouse focus
				SDL_FlashWindow((SDL_Window*)VID_GetWindow(), SDL_FLASH_BRIEFLY);
		}
	}

	if (cls.demorecording && !cls.demoplayback)
	{
		if (q_strcasestr(string, "Match tied - Overtime!! (timed OT)")
			|| q_strcasestr(string, "Match tied - Sudden Death Overtime!! (sudden-death OT)")
			|| q_strcasestr(string, "Sudden death overtime"))
		{
			cls.demo_had_overtime = true;
		}
	}

	// woods #con_mm1mute (qrack)

	if (string[1] == '(')
	{
		cl_mm2 = true;
	}
	else
	{
		cl_mm2 = false;
	}

	if (!strncmp(string, "The match has begun!", 20)) // woods #con_mm1mute + other use
	{
		endscoreprint = false; // woods pq_confilter +
		cl.matchinp = 1;
		CL_ResetMatchElapsedTime();
		countdown = false;
	}

	// check for match time
	if (!strncmp(string, "Match ends in ", 14))
	{
		s = string + 14;

		if ((*s != 'T') && strchr(s, 'm'))
		{
			sscanf(s, "%d", &cl.minutes);
			cl.seconds = 0;
			CL_UpdateMatchElapsedTime(cl.minutes, cl.seconds);
			cl.last_match_time = cl.time;
		}
	}
	else
	{	
		if (!strcmp(string, "Match paused\n"))
			//TODO:R00k add a pause for demo if recording...
		{
			cl.match_pause_time = cl.time;
			cl.matchinp = 0;
		}
		else
		{
			if (!strcmp(string, "Match unpaused\n"))
			{
				cl.last_match_time += (cl.time - cl.match_pause_time);
				cl.match_pause_time = 0;
				pausedprint = false; // woods
				cl.matchinp = 1;
			}
			else
			{
				if (!strcmp(string, "The match is over\n"))
				{
					pausedprint = false;
					endscoreprint = true; // woods pq_confilter +
					cl.matchinp = 0;
					cl.match_pause_time = 0;
					cl.minutes = 255;
					CL_ResetMatchElapsedTime();
					if ((cl_autodemo.value == 2) && (cls.demorecording)) // woods #autodemo
						Cbuf_AddText("stop\n");
					
					if (VID_HasMouseOrInputFocus() && !cls.demoplayback)
					{
						COM_ExecConfigFile("end.cfg"); // exec some configs based on serverinfo, hybrid uses userinfo
					}
				}
				if ((cl_autodemo.value == 2) && ((!cls.demoplayback) && (!cls.demorecording))) // intiate autodemo 2 // woods #autodemo
					if ((!strncmp(string, "The match has begun!", 20)) || (!strncmp(string, "minutes remaining", 17)))//crmod doesnt say "begun" so catch the 1st instance of minutes remain, makes the demos miss initial spawn though :(
					{
						Cmd_ExecuteString("record\n", src_command);
					}
				if (q_strcasestr(string, "Website: https://www.crxquake.com"))  // woods differemt cfgs per mod #modcfg
				{
					cl.modtype = 4; // woods #modtype [qecrx server check]
					strncpy(cl.observer, "n", sizeof(cl.observer)); // woods #observer set to no on join #observerhud
				}
				if (!strcmp(string, "Sending ClanRing CRCTF v3.5 bindings\n"))  // woods differemt cfgs per mod #modcfg
				{
					cl.modtype = 2; // woods #modtype [crctf server check]
					COM_ExecConfigFile("ctf.cfg"); // exec some configs based on serverinfo, hybrid uses userinfo
				}
				if (!strcmp(string, "ClanRing CRCTF v3.5\n"))  // woods #observerhud
				{
					strncpy(cl.observer, "n", sizeof(cl.observer)); // woods #observer set to no on join #observerhud
				}

				char qfmatchlength[13] = { 237, 225, 244, 227, 232, 32, 236, 229, 238, 231, 244, 232,'\0' }; // woods -- quake font red 'match length'
				qboolean vote_requester_excluded = CL_Autovote_ShouldExcludeVote(string);
				
				Uint64 current_time = SDL_GetTicks(); // get current time in milliseconds

				if (cl_autovote.value) // woods #autovote --  yes on timelimit requests
				{
					if ((current_time - last_vote_time) >= 31000 && !strstr(string, cl_name.string) && !vote_requester_excluded) // check if 31 seconds
					{
						if ((strstr(string, qfmatchlength) || (strstr(string, "match length"))))  // hybrid, crx
						{
							if (Cmd_AliasExists("yes"))
								Cbuf_AddText("yes\n");
							else
								Cbuf_AddText("impulse 115\n");
							last_vote_time = current_time; // update last vote time
						}
					}
				}

				char qfrequests[13] = { 242, 229, 241, 245, 229, 243, 244, 243, ' ', 't', 'o', ' ', '\0' }; // "requests to" with " to" appended

				if (cl_autovote.value == 2 && atoi(spectator) != 1) // yes vote on all requests
				{
					if ((current_time - last_vote_time) >= 31000 && !strstr(string, cl_name.string) && !vote_requester_excluded) // check if 31 seconds
					{
						if (strstr(string, " requests to ") || strstr(string, "Request to ") || strstr(string, qfrequests)) // crx, crmod, hybrid
						{
							if (Cmd_AliasExists("yes"))
								Cbuf_AddText("yes\n");
							else
								Cbuf_AddText("impulse 115\n");

							last_vote_time = current_time; // update last vote time
						}
					}
				}

				if (strstr(string, "cancelled their request") || strstr(string, "The request has expired.") || strstr(string, "Vote cancelled")) // reset
				{
					last_vote_time = 0;
				}

				char qfClanRing[9] = { 195, 236, 225, 238, 210, 233, 238, 231, '\0' }; // woods -- quake font red 'ClanRing'
				char qfCRMod[6] = { 195, 210, 205, 239, 228, '\0' }; // woods -- quake font red 'CRMod'

				if (!strncmp(string, qfClanRing, 8) && strstr(string, qfCRMod)) // crmod wierd chars // woods differemt cfgs per mod #modcfg
				{
					cl.modtype = 3; // woods #modtype [crmod server check]
					if (COM_ConfigFileExists("dm.cfg", NULL))
						Host_DeferCall(2.0, CL_DeferredExecConfig, (void *)"dm.cfg"); // delayed exec after connect #execdelay
					strncpy(cl.observer, "n", sizeof(cl.observer)); // woods #observer set to no on join
				}
				if ((!strcmp(string, "classic mode\n")) || (!strcmp(string, "FFA mode\n")))  // woods
				{
					cl.playmode = 2;
				}
				else
				{
					{
						
						{
							if (checkping < 0)
							{
								s = string;
								i = 0;
								while (*s >= '0' && *s <= '9')
									i = 10 * i + *s++ - '0';
								if (!strcmp(s, " minutes remaining\n"))
								{
									cl.minutes = i;
									cl.seconds = 0;
									CL_UpdateMatchElapsedTime(cl.minutes, cl.seconds);
									cl.last_match_time = cl.time;
								}
							}
						}
					}
				}
			}
		}
	}

	// JPG 1.05 check for IP information  // woods for #iplog
	if (iplog_size)
	{		
		if (!strncmp(string, "host:    ", 9))
		{
			begin_status = 1;
			if (!cl.console_status)
				remove_status = 1;
		}
		if (begin_status && !strncmp(string, "players: ", 9))
		{
			begin_status = 0;
			remove_status = 0;
			if (sscanf(string + 9, "%d", &playercount))
			{
				if (!cl.console_status)
					return true;
			}
			else
				playercount = 0;
		}
		else if (playercount && string[0] == '#')
		{
			if (!sscanf(string, "#%d", &checkip) || --checkip < 0 || checkip >= cl.maxclients)
				checkip = -1;
			if (!cl.console_status)
				return true;
			remove_status = 0;
		}
		else if (checkip != -1)
		{
			if (sscanf(string, "   %d.%d.%d", &a, &b, &c) == 3)
			{
				cl.scores[checkip].addr = (a << 16) | (b << 8) | c;
				IPLog_Add(cl.scores[checkip].addr, cl.scores[checkip].name);
			}
			checkip = -1;
			if (!cl.console_status)
				return true;
			remove_status = 0;

			if (!--playercount)
				cl.console_status = 0;
		}
		else
		{
			playercount = 0;
			if (remove_status)
				return true;
		}
	}

	return false;
}

#if 0	/* for debugging. from fteqw. */
static void CL_DumpPacket (void)
{
	int			i, pos;
	unsigned char	*packet = net_message.data;

	Con_Printf("CL_DumpPacket, BEGIN:\n");
	pos = 0;
	while (pos < net_message.cursize)
	{
		Con_Printf("%5i ", pos);
		for (i = 0; i < 16; i++)
		{
			if (pos >= net_message.cursize)
				Con_Printf(" X ");
			else	Con_Printf("%2x ", packet[pos]);
			pos++;
		}
		pos -= 16;
		for (i = 0; i < 16; i++)
		{
			if (pos >= net_message.cursize)
				Con_Printf("X");
			else if (packet[pos] == 0)
				Con_Printf(".");
			else	Con_Printf("%c", packet[pos]);
			pos++;
		}
		Con_Printf("\n");
	}

	Con_Printf("CL_DumpPacket, --- END ---\n");
}
#endif	/* CL_DumpPacket */

#define SHOWNET(x) if(cl_shownet.value==2)Con_Printf ("%3i:%s\n", msg_readcount-1, x);

static void CL_ParseStatNumeric(int stat, int ival, float fval)
{
	if (stat < 0 || stat >= MAX_CL_STATS)
	{
		Con_DWarning ("svc_updatestat: %i is invalid\n", stat);
		return;
	}

	if (stat == STAT_HEALTH) // woods #cdead
	{
		if (cl.stats[STAT_HEALTH] > 0 && ival <= 0)
		{
			cl.cshifts[CSHIFT_DEAD].destcolor[0] = 70;
			cl.cshifts[CSHIFT_DEAD].destcolor[1] = 0;
			cl.cshifts[CSHIFT_DEAD].destcolor[2] = 0;
			cl.cshifts[CSHIFT_DEAD].percent = 0;
		}
		else if (cl.stats[STAT_HEALTH] <= 0 && ival > 0)
		{
			cl.cshifts[CSHIFT_DEAD].percent = 0;
		}
	}
	cl.stats[stat] = ival;
	cl.statsf[stat] = fval;
	if (stat == STAT_TIME)
		cl.stat_time_from_server = true;
	else if (stat == STAT_MATCHSTARTTIME)
		cl.stat_matchstarttime_from_server = true;
	if (stat == STAT_VIEWZOOM)
		vid.recalc_refdef = true;
	//just assume that they all affect the hud
	Sbar_Changed ();
}
static void CL_ParseStatFloat(int stat, float fval)
{
	CL_ParseStatNumeric(stat,fval,fval);
}
static void CL_ParseStatInt(int stat, int ival)
{
	CL_ParseStatNumeric(stat,ival,ival);
}
static void CL_ParseStatString(int stat, const char *str)
{
	if (stat < 0 || stat >= MAX_CL_STATS)
	{
		Con_DWarning ("svc_updatestat: %i is invalid\n", stat);
		return;
	}
	free(cl.statss[stat]);
	cl.statss[stat] = strdup(str);
	//hud doesn't know/care about any of these strings so don't bother invalidating anything.
}

//mods and servers might not send the \n instantly.
//some mods bug out and omit the \n entirely, this function helps prevent the damage from spreading too much.
//some servers or mods use //prefixed commands as extensions to avoid spam about unrecognised commands.
//proquake has its own extension coding thing.
static qboolean CL_MarkMapScopedServerStuffLine(const char *line)
{
	const char	*data;
	char		cmd[128];
	char		arg1[128];
	int		argc;
	qboolean	marked;

	cmd[0] = 0;
	arg1[0] = 0;
	argc = 0;
	data = line;

	while (argc < 3)
	{
		data = COM_Parse(data);
		if (!data)
			break;
		if (!com_token[0])
			break;

		if (argc == 0)
			q_strlcpy(cmd, com_token, sizeof(cmd));
		else if (argc == 1)
			q_strlcpy(arg1, com_token, sizeof(arg1));
		argc++;
	}

	if (argc < 1)
		return false;

	marked = Cvar_MapScoped_MarkServerStuffCmd (cmd, arg1, argc);
	marked = V_MapScoped_MarkServerStuffCmd (cmd) || marked;
	return marked;
}

static qboolean CL_MarkMapScopedServerStuffText(const char *text)
{
	const char	*start, *p;
	char		line[1024];
	int		quotes;
	qboolean	comment;
	qboolean	marked;

	if (!text)
		return false;

	start = text;
	quotes = 0;
	comment = false;
	marked = false;
	for (p = text ; ; p++)
	{
		if (!*p || (!(quotes & 1) && !comment && *p == ';') || *p == '\n')
		{
			size_t len = p - start;

			if (len)
			{
				// This is only for detecting cvar-style writes; the command buffer still gets the full line.
				if (len >= sizeof(line))
					len = sizeof(line) - 1;
				memcpy (line, start, len);
				line[len] = 0;

				marked = CL_MarkMapScopedServerStuffLine(line) || marked;
			}

			if (!*p)
				return marked;

			start = p + 1;
			quotes = 0;
			comment = false;
			continue;
		}

		if (*p == '"')
			quotes++;
		else if (!(quotes & 1) && *p == '/' && p[1] == '/')
			comment = true;
	}
}

static void CL_ParseStuffText(const char *msg)
{
	char *str;
	int previous = Cmd_EnterUntrusted ();	// woods #remotecmd -- also covers the deferred flush of unterminated stufftext
	q_strlcat(cl.stuffcmdbuf, msg, sizeof(cl.stuffcmdbuf));
	for (; (str = strchr(cl.stuffcmdbuf, '\n')); memmove(cl.stuffcmdbuf, str, Q_strlen(str)+1))
	{
		qboolean handled = false;
		/* woods comment this out #pqteam 
		if (*cl.stuffcmdbuf == 0x01 && cl.protocol == PROTOCOL_NETQUAKE) //proquake message, just strip this and try again (doesn't necessarily have a trailing \n straight away)
		{
			for (str = cl.stuffcmdbuf+1; *str >= 0x01 && *str <= 0x1f; str++)
				;//FIXME: parse properly
			continue;
		}*/

		*str++ = 0;//skip past the \n

		if (strncmp(cl.stuffcmdbuf, "alias ", 6) == 0) // woods #serveralias
		{
			char alias_name[MAX_ALIAS_NAME];
			const char* alias_cmd = cl.stuffcmdbuf + 6;

			// Find the end of the alias name by checking for whitespace
			const char* alias_name_end = alias_cmd;
			while (*alias_name_end && !q_isspace(*alias_name_end))
				alias_name_end++;

			if (alias_name_end > alias_cmd)
			{
				size_t name_length = alias_name_end - alias_cmd;
				if (name_length >= MAX_ALIAS_NAME)
					name_length = MAX_ALIAS_NAME - 1;

				Q_strncpy(alias_name, alias_cmd, name_length);
				alias_name[name_length] = '\0';

				// Check if the alias already exists in the server_aliases list
				qboolean alias_exists = false;
				server_alias_t* sa;
				for (sa = server_aliases; sa; sa = sa->next)
				{
					if (!strcmp(alias_name, sa->name))
					{
						alias_exists = true;
						break;
					}
				}

				if (!alias_exists)
				{
					// Add alias name to server_aliases list
					server_alias_t* new_alias = (server_alias_t*)Z_Malloc(sizeof(server_alias_t));
					Q_strncpy(new_alias->name, alias_name, MAX_ALIAS_NAME);
					new_alias->next = server_aliases;
					server_aliases = new_alias;
				}
			}
		}

		//handle special commands
		if (cl.stuffcmdbuf[0] == '/' && cl.stuffcmdbuf[1] == '/')
		{
			handled = Cmd_ExecuteString(cl.stuffcmdbuf+2, src_server);
			if (!handled)
				Con_DPrintf("Server sent unknown command %s\n", Cmd_Argv(0));
		}
		else
			handled = Cmd_ExecuteString(cl.stuffcmdbuf, src_server);

		//give the csqc a chance to handle them
		if (!handled && cl.qcvm.extfuncs.CSQC_Parse_StuffCmd && str-cl.stuffcmdbuf<STRINGTEMP_LENGTH)
		{
			char *tmp;
			PR_SwitchQCVM(&cl.qcvm);
			PR_CSQC_SyncGlobals();
			tmp = PR_GetTempString();
			memcpy(tmp, cl.stuffcmdbuf, str-cl.stuffcmdbuf);
			tmp[str-cl.stuffcmdbuf-1] = '\n';	//put the terminator back, for lazy localcmds.
			tmp[str-cl.stuffcmdbuf] = 0;	//null terminate it.
			G_INT(OFS_PARM0) = PR_SetEngineString(tmp);
			PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_Parse_StuffCmd);
			handled = true;	//unfortunately the mod is expected to localcmd unknown things.
			PR_SwitchQCVM(NULL);
		}

		//let the server exec general user commands (massive security hole)
		if (!handled)
		{
			// Only fallback stuffcmds reach the user command buffer; server commands that mutate cvars need explicit marking.
			qboolean map_scoped = CL_MarkMapScopedServerStuffText(cl.stuffcmdbuf);
			Cbuf_AddTextLenUntrusted(cl.stuffcmdbuf, str-cl.stuffcmdbuf);
			Cbuf_AddTextLenUntrusted("\n", 1);
			if (map_scoped)
				Cbuf_AddTextUntrusted(Cvar_MapScoped_CommitCommand ());
		}
	}
	Cmd_LeaveUntrusted (previous);
}

#if defined(__linux__) || defined(__linux)
static const char *CL_LinuxOSDescription(void)
{
	static char description[128];
	char name[96] = "";
	char version[64] = "";
	const char *paths[] = { "/etc/os-release", "/usr/lib/os-release" };
	char line[256];
	int path_index;

	description[0] = '\0';

	for (path_index = 0; path_index < (int)Q_COUNTOF(paths); path_index++)
	{
		FILE *file = fopen(paths[path_index], "r");
		if (!file)
			continue;

		while (fgets(line, sizeof(line), file))
		{
			const char *key = NULL;
			char *value;
			size_t value_length;

			if (!strncmp(line, "PRETTY_NAME=", 12))
			{
				key = "PRETTY_NAME=";
			}
			else if (!strncmp(line, "NAME=", 5))
			{
				key = "NAME=";
			}
			else if (!strncmp(line, "VERSION_ID=", 11))
			{
				key = "VERSION_ID=";
			}

			if (!key)
				continue;

			value = line + strlen(key);
			while (*value == ' ' || *value == '\t')
				value++;
			value_length = strlen(value);
			while (value_length && (value[value_length - 1] == '\n' || value[value_length - 1] == '\r'))
				value[--value_length] = '\0';
			if (value_length >= 2 &&
				((value[0] == '"' && value[value_length - 1] == '"') ||
				 (value[0] == '\'' && value[value_length - 1] == '\'')))
			{
				value[value_length - 1] = '\0';
				value++;
			}

			if (!strcmp(key, "PRETTY_NAME="))
			{
				q_strlcpy(description, value, sizeof(description));
				break;
			}
			else if (!strcmp(key, "NAME="))
				q_strlcpy(name, value, sizeof(name));
			else if (!strcmp(key, "VERSION_ID="))
				q_strlcpy(version, value, sizeof(version));
		}

		fclose(file);
		if (description[0])
			return description;
	}

	if (name[0] && version[0])
		q_snprintf(description, sizeof(description), "%s %s", name, version);
	else if (name[0])
		q_strlcpy(description, name, sizeof(description));

	return description[0] ? description : NULL;
}
#endif

#if defined(PLATFORM_OSX) || defined(PLATFORM_MAC)
static const char *CL_MacOSDescription(void)
{
	static char description[64];
	char version[16] = "";
	size_t version_length = sizeof(version) - 1;

	if (sysctlbyname("kern.osproductversion", version, &version_length, NULL, 0) == -1)
		return NULL;

	version[version_length < sizeof(version) ? version_length : sizeof(version) - 1] = '\0';

	if (!strncmp(version, "27.", 3))
		q_strlcpy(description, "macOS Golden Gate (2026)", sizeof(description));
	else if (!strncmp(version, "26.", 3))
		q_strlcpy(description, "macOS Tahoe (2025)", sizeof(description));
	else if (!strncmp(version, "15.", 3))
		q_strlcpy(description, "macOS Sequoia (2024)", sizeof(description));
	else if (!strncmp(version, "14.", 3))
		q_strlcpy(description, "macOS Sonoma (2023)", sizeof(description));
	else if (!strncmp(version, "13.", 3))
		q_strlcpy(description, "macOS Ventura (2022)", sizeof(description));
	else if (!strncmp(version, "12.", 3))
		q_strlcpy(description, "macOS Monterey (2021)", sizeof(description));
	else if (!strncmp(version, "11", 2))
		q_strlcpy(description, "macOS Big Sur (2020)", sizeof(description));
	else if (!strncmp(version, "10.15", 5))
		q_strlcpy(description, "macOS Catalina (2019)", sizeof(description));
	else if (!strncmp(version, "10.14", 5))
		q_strlcpy(description, "macOS Mojave (2018)", sizeof(description));
	else if (!strncmp(version, "10.13", 5))
		q_strlcpy(description, "macOS High Sierra (2017)", sizeof(description));
	else if (!strncmp(version, "10.12", 5))
		q_strlcpy(description, "macOS Sierra (2016)", sizeof(description));
	else if (!strncmp(version, "10.11", 5))
		q_strlcpy(description, "Mac OS X El Capitan (2015)", sizeof(description));
	else if (!strncmp(version, "10.10", 5))
		q_strlcpy(description, "Mac OS X Yosemite (2014)", sizeof(description));
	else if (!strncmp(version, "10.9", 4))
		q_strlcpy(description, "Mac OS X Mavericks (2013)", sizeof(description));
	else if (!strncmp(version, "10.8", 4))
		q_strlcpy(description, "Mac OS X Mountain Lion (2012)", sizeof(description));
	else if (!strncmp(version, "10.7", 4))
		q_strlcpy(description, "Mac OS X Lion (2011)", sizeof(description));
	else if (!strncmp(version, "10.6", 4))
		q_strlcpy(description, "Mac OS X Snow Leopard (2009)", sizeof(description));
	else if (!strncmp(version, "10.5", 4))
		q_strlcpy(description, "Mac OS X Leopard (2007)", sizeof(description));
	else
		q_snprintf(description, sizeof(description), "macOS %s", version);

	return description;
}
#endif

// Hardware names can come from peripherals and drivers.
static void CL_SysinfoChatName(char *name)
{
	char *end = name;
	for (char *p = name; *p; p++)
	{
		if ((unsigned char)*p < ' ' || *p == 127 || *p == '"' || *p == ';')
			*p = ' ';
		if (*p != ' ')
			end = p + 1;
	}
	*end = 0;
}

static qboolean CL_SysinfoSpecificAudio(const char *name)
{
	static const char *generic[] = {
		"Default", "System default", "Default Output Device", "Speakers",
		"Headphones", "Headphone", "Headset", "Headset Earphone", "Bluetooth Headset",
		"Line Out", "Digital Audio", "HDMI", "Built-in Audio", "Audio Device",
		"USB Audio", "USB Audio Device", "USB Audio CODEC", "USB PnP Audio Device",
		"USB PnP Sound Device", "Bluetooth Audio",
		"Bluetooth Audio Device", "Realtek Audio", "Realtek(R) Audio",
		"Realtek USB Audio", "Realtek(R) USB Audio", "High Definition Audio",
		"High Definition Audio Device", "Realtek High Definition Audio",
		"NVIDIA High Definition Audio", "AMD High Definition Audio Device",
		"Intel(R) Display Audio", "S/PDIF",
		// macOS, PipeWire and PulseAudio endpoint names
		"External Headphones", "Built-in Output", "Speaker", "Speaker + Headphones",
		"Headphones + Speaker", "HD-Audio Generic", "Dummy Output", "Analog Output",
		"Digital Output", "Built-in Audio Analog Stereo"
	};
	// Sound card chipsets say nothing about the speakers or headset.
	static const char *generic_parts[] = {
		"Audio Controller", "HDA Intel", "HDA NVidia", "HDA ATI", "HDMI/DP Audio",
	};
	const char *model = name;
	size_t length = strlen(name);
	const char *detail = strchr(name, '(');

	if (!length)
		return false;
	for (size_t i = 0; i < Q_COUNTOF(generic_parts); i++)
		if (q_strcasestr(name, generic_parts[i]))
			return false;
	// The built-in speakers of a Mac add nothing to the model already reported.
	if ((!q_strncasecmp(name, "MacBook", 7) || !q_strncasecmp(name, "iMac", 4) ||
		!q_strncasecmp(name, "Mac ", 4)) && length > 9 && !q_strcasecmp(name + length - 9, " Speakers"))
		return false;
	// Windows often appends the driver or headset model to a generic endpoint name.
	if (detail && detail > name && detail[-1] == ' ' && name[length - 1] == ')')
	{
		size_t prefix_length = detail - name - 1;
		for (size_t i = 0; i < Q_COUNTOF(generic); i++)
		{
			if (strlen(generic[i]) == prefix_length && !q_strncasecmp(name, generic[i], prefix_length))
			{
				model = detail + 1;
				length = &name[length - 1] - model;
				break;
			}
		}
	}

	// A duplicate Windows endpoint can prefix its device name with "2- ", "3- ", etc.
	const char *number = model;
	while ((size_t)(number - model) < length && q_isdigit((unsigned char)*number))
		number++;
	if (number != model && length - (size_t)(number - model) >= 2 && number[0] == '-' && number[1] == ' ')
	{
		length -= number + 2 - model;
		model = number + 2;
	}
	for (size_t i = 0; i < Q_COUNTOF(generic); i++)
		if (strlen(generic[i]) == length && !q_strncasecmp(model, generic[i], length))
			return false;
	return length > 0;
}

// Collapse runs of spaces and drop trailing ones.
static void CL_SysinfoCollapseSpaces(char *name)
{
	char *out = name;
	for (const char *p = name; *p; p++)
		if (*p != ' ' || (out > name && out[-1] != ' '))
			*out++ = *p;
	while (out > name && out[-1] == ' ')
		out--;
	*out = 0;
}

// Remove a whole-word token, e.g. "CPU" from "Intel Xeon CPU E5-2680".
static void CL_SysinfoRemoveWord(char *name, const char *word)
{
	const size_t length = strlen(word);
	for (char *p = name; (p = strstr(p, word)) != NULL; )
	{
		if ((p == name || p[-1] == ' ') && (p[length] == ' ' || !p[length]))
			memmove(p, p + length, strlen(p + length) + 1);
		else
			p += length;
	}
}

// Trademark marks and padding only lengthen the chat line.
static void CL_SysinfoCompactName(char *name)
{
	static const char *marks[] = {"(R)", "(r)", "(TM)", "(tm)"};
	CL_SysinfoChatName(name);
	for (size_t i = 0; i < Q_COUNTOF(marks); i++)
	{
		const size_t length = strlen(marks[i]);
		for (char *p; (p = strstr(name, marks[i])) != NULL; )
			memmove(p, p + length, strlen(p + length) + 1);
	}
	CL_SysinfoCollapseSpaces(name);
}

/*
Normalize a processor name to "<model> @ <clock> GHz" on every platform:
  "Intel(R) Core(TM) i7-8700K CPU @ 3.70GHz" -> "Intel Core i7-8700K @ 3.7 GHz"
  "AMD Ryzen 7 5800X 8-Core Processor", 3800 -> "AMD Ryzen 7 5800X @ 3.8 GHz"
*/
static void CL_SysinfoCPUName(char *out, size_t size, const char *raw, int mhz)
{
	char name[160];
	q_strlcpy(name, raw, sizeof(name));
	CL_SysinfoCompactName(name);

	// A clock in the brand string is the base clock; prefer it.
	char *at = strstr(name, " @ ");
	if (at)
	{
		char *end;
		const double ghz = strtod(at + 3, &end);
		if (ghz > 0.1 && ghz < 20.0 && !q_strncasecmp(end, "GHz", 3))
			mhz = (int)(ghz * 1000.0 + 0.5);
		*at = 0;
	}
	CL_SysinfoRemoveWord(name, "CPU");
	// AMD integrated graphics and core counts: "... 8-Core Processor", "... w/ Radeon 780M Graphics"
	char *tail;
	if ((tail = strstr(name, " w/ ")) != NULL || (tail = q_strcasestr(name, " with Radeon")) != NULL)
		*tail = 0;
	CL_SysinfoCollapseSpaces(name);
	tail = strstr(name, "-Core Processor");
	if (tail && !strcmp(tail, "-Core Processor"))
	{
		char *cores = tail;
		while (cores > name && q_isdigit((unsigned char)cores[-1]))
			cores--;
		if (cores > name && cores[-1] == ' ')
			cores[-1] = 0;
	}
	else if ((tail = strstr(name, " Processor")) != NULL && !strcmp(tail, " Processor"))
		*tail = 0;

	if (name[0] && mhz > 0)
		q_snprintf(out, size, "%.60s @ %.1f GHz", name, mhz / 1000.0);
	else
		q_strlcpy(out, name, size);
}

/*
Shorten driver detail in GL renderer strings:
  "NVIDIA GeForce RTX 3080/PCIe/SSE2" -> "NVIDIA GeForce RTX 3080"
  "AMD Radeon RX 6800 XT (radeonsi, navi21, LLVM 15.0.7, DRM 3.49, 6.2.0)" -> "AMD Radeon RX 6800 XT"
  "Mesa Intel(R) UHD Graphics 620 (KBL GT2)" -> "Intel UHD Graphics 620 (KBL GT2)"
*/
static void CL_SysinfoGPUName(char *out, size_t size, const char *renderer)
{
	static const char *bus_suffixes[] = {"/PCIe/SSE2", "/PCI/SSE2", "/SSE2"};
	char gpu[256];
	q_strlcpy(gpu, renderer && *renderer ? renderer : "Unknown GPU", sizeof(gpu));
	CL_SysinfoChatName(gpu);

	size_t length = strlen(gpu);
	for (size_t i = 0; i < Q_COUNTOF(bus_suffixes); i++)
	{
		const size_t suffix = strlen(bus_suffixes[i]);
		if (length > suffix && !strcmp(gpu + length - suffix, bus_suffixes[i]))
		{
			gpu[length -= suffix] = 0;
			break;
		}
	}
	char *detail = strrchr(gpu, '(');
	if (detail && detail > gpu && detail[-1] == ' ' && length && gpu[length - 1] == ')' &&
		(strstr(detail, "LLVM") || strstr(detail, "DRM ") || strstr(detail, "ACO")))
		detail[-1] = 0;
	if (!q_strncasecmp(gpu, "Mesa ", 5) && gpu[5])
		memmove(gpu, gpu + 5, strlen(gpu + 5) + 1);
	CL_SysinfoCompactName(gpu);
	q_strlcpy(out, gpu, size);
}

/*
Convert an audio endpoint to a chat name, dropping PipeWire and PulseAudio
profile suffixes ("Arctis Nova 7 Analog Stereo" -> "Arctis Nova 7").
Returns false when the remaining name is generic.
*/
static qboolean CL_SysinfoAudioName(const char *device, char *out, size_t size)
{
	static const char *profiles[] = {" Analog Stereo", " Analog Surround", " Analog Mono",
		" Digital Stereo", " Digital Surround", " Multichannel"};
	out[0] = 0;
	if (!device || !*device)
		return false;
	UTF8_ToQuake(out, size, device);
	CL_SysinfoChatName(out);
	for (size_t i = 0; i < Q_COUNTOF(profiles); i++)
	{
		char *profile = strstr(out, profiles[i]);
		const size_t length = strlen(profiles[i]);
		// Accept the profile at the end or before its "(HDMI)", "5.1" etc. detail.
		if (profile && profile > out && (!profile[length] || profile[length] == ' '))
		{
			*profile = 0;
			break;
		}
	}
	CL_SysinfoCollapseSpaces(out);
	if (!CL_SysinfoSpecificAudio(out))
	{
		out[0] = 0;
		return false;
	}
	return true;
}

#if defined(__linux__) && !defined(__ANDROID__)
static const char *CL_LinuxDisplayServer(void)
{
	const char *driver = SDL_GetCurrentVideoDriver();
	if (!driver)
		return NULL;
	if (!strcmp(driver, "wayland"))
		return "Wayland";
	if (!strcmp(driver, "x11"))
	{
		const char *wayland = getenv("WAYLAND_DISPLAY");
		return wayland && *wayland ? "XWayland" : "X11";
	}
	if (!strcmp(driver, "kmsdrm"))
		return "KMSDRM";
	return NULL;
}
#endif

#if defined(PLATFORM_OSX) || defined(PLATFORM_MAC)
/*
Mac marketing name without spawning helpers or touching other apps.
Apple silicon publishes it as product-name. Intel Macs only have it in the
System Information cache, keyed by the serial number's model suffix.
*/
static void CL_MacModelName(char *out, size_t size)
{
	out[0] = 0;
	io_registry_entry_t product_entry = IORegistryEntryFromPath(MACH_PORT_NULL, "IODeviceTree:/product");
	if (product_entry)
	{
		CFTypeRef product = IORegistryEntryCreateCFProperty(product_entry, CFSTR("product-name"), kCFAllocatorDefault, 0);
		if (product)
		{
			if (CFGetTypeID(product) == CFDataGetTypeID())
			{
				CFIndex length = CFDataGetLength((CFDataRef)product);
				if (length > (CFIndex)size - 1)
					length = (CFIndex)size - 1;
				memcpy(out, CFDataGetBytePtr((CFDataRef)product), length);
				out[length] = 0;
			}
			CFRelease(product);
		}
		IOObjectRelease(product_entry);
	}

	io_service_t expert = out[0] ? IO_OBJECT_NULL :
		IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching("IOPlatformExpertDevice"));
	if (expert)
	{
		CFTypeRef serial = IORegistryEntryCreateCFProperty(expert, CFSTR(kIOPlatformSerialNumberKey), kCFAllocatorDefault, 0);
		char serial_text[32];
		if (serial && CFGetTypeID(serial) == CFStringGetTypeID() &&
			CFStringGetCString((CFStringRef)serial, serial_text, sizeof(serial_text), kCFStringEncodingUTF8) &&
			strlen(serial_text) > 8)
		{
			CFPropertyListRef names = CFPreferencesCopyAppValue(CFSTR("CPU Names"), CFSTR("com.apple.SystemProfiler"));
			if (names && CFGetTypeID(names) == CFDictionaryGetTypeID())
			{
				// Keys look like "<suffix>-en-US_US"; any cached language will do.
				char prefix[40];
				q_snprintf(prefix, sizeof(prefix), "%s-", serial_text + 8);
				const CFIndex count = CFDictionaryGetCount((CFDictionaryRef)names);
				const void **keys = (const void **)malloc(sizeof(void *) * 2 * (count ? count : 1));
				const void **values = keys + (count ? count : 1);
				CFDictionaryGetKeysAndValues((CFDictionaryRef)names, keys, values);
				for (CFIndex i = 0; i < count && !out[0]; i++)
				{
					char key[64];
					if (CFGetTypeID(keys[i]) == CFStringGetTypeID() && CFGetTypeID(values[i]) == CFStringGetTypeID() &&
						CFStringGetCString((CFStringRef)keys[i], key, sizeof(key), kCFStringEncodingUTF8) &&
						!strncmp(key, prefix, strlen(prefix)))
						CFStringGetCString((CFStringRef)values[i], out, size, kCFStringEncodingUTF8);
				}
				free(keys);
			}
			if (names)
				CFRelease(names);
		}
		if (serial)
			CFRelease(serial);
		IOObjectRelease(expert);
	}

	size_t length = size;
	if (!out[0] && sysctlbyname("hw.model", out, &length, NULL, 0) == -1)
		out[0] = 0;
	out[size - 1] = 0;
}
#endif

// woods -- f_ chat replies stay quiet only during a real match. cl.matchinp alone
// also trips on any running timelimit clock (pubs, normal/dm modes), which
// silenced f_version and friends everywhere.
static qboolean CL_SuppressFReplies (void)
{
	char playmode[32];

	if (cls.demoplayback)
		return true;
	if (!cl.matchinp)
		return false;
	return !q_strcasecmp(Info_GetKey(cl.serverinfo, "playmode", playmode, sizeof(playmode)), "match");
}

void CL_SysinfoFrame(void)
{
	if (!cl.sysinfo_reply.pending)
		return;
	if (cls.state != ca_connected || CL_SuppressFReplies() || realtime >= cl.sysinfo_reply.expires)
	{
		cl.sysinfo_reply.pending = false;
		return;
	}

	char keyboard[49], mouse[49], dpi[24] = "";
	// Leave room for every chat command, including their separators and opcodes.
	const int needed = sizeof("say Input:  + ") + sizeof(keyboard) + sizeof(mouse)
		+ sizeof(dpi) + sizeof("say ") + sizeof(cl.sysinfo_reply.audio) + 2
		+ 2 * (int)(sizeof("say ") + 1) + (int)strlen(cl.sysinfo_reply.system)
		+ (int)strlen(cl.sysinfo_reply.display);
	if (cls.message.maxsize - cls.message.cursize < needed)
		return;

	int dpi_x = 0, dpi_y = 0;
	if (cl.sysinfo_reply.probing && !IN_FinishInputDeviceInfo(cl.sysinfo_reply.mouse,
		sizeof(cl.sysinfo_reply.mouse), &dpi_x, &dpi_y))
		return;
	cl.sysinfo_reply.pending = false;

	// The probe can take up to half a second; sending the earlier lines then
	// would let other players' replies land between them.
	MSG_WriteByte(&cls.message, clc_stringcmd);
	MSG_WriteString(&cls.message, va("say %s", cl.sysinfo_reply.system));
	MSG_WriteByte(&cls.message, clc_stringcmd);
	MSG_WriteString(&cls.message, va("say %s", cl.sysinfo_reply.display));

	UTF8_ToQuake(keyboard, sizeof(keyboard), cl.sysinfo_reply.keyboard);
	UTF8_ToQuake(mouse, sizeof(mouse), cl.sysinfo_reply.mouse);
	CL_SysinfoChatName(keyboard);
	CL_SysinfoChatName(mouse);
	if (keyboard[0] || mouse[0])
	{
		if (mouse[0] && dpi_x)
		{
			if (dpi_x == dpi_y)
				q_snprintf(dpi, sizeof(dpi), " (%d DPI)", dpi_x);
			else
				q_snprintf(dpi, sizeof(dpi), " (%dx%d DPI)", dpi_x, dpi_y);
		}
		MSG_WriteByte(&cls.message, clc_stringcmd);
		MSG_WriteString(&cls.message, va("say Input: %s%s%s%s", keyboard,
			keyboard[0] && mouse[0] ? " + " : "", mouse, dpi));
	}
	if (cl.sysinfo_reply.audio[0])
	{
		MSG_WriteByte(&cls.message, clc_stringcmd);
		MSG_WriteString(&cls.message, va("say %s", cl.sysinfo_reply.audio));
	}
}

//warning: this text might not even be a complete line.
//we're screwed if someone names themselves something that triggers this or some such
//however, that's what has become standard for nq clients
static qboolean CL_ParseSpecialPrints(const char *printtext)
{
	const char *e = printtext+strlen(printtext);
	if (cl.printtype == PRINT_PINGS)
	{
		//players are expected to be listed in slot order.
		//names might need to be a little fuzzy due to some mods toying with svc_updatename.
		//'unconnected' players might cause issues as they might be listed without being in .
		const char *t = printtext;
		char *n;
		int ping;
		while(*t == ' ')
			t++;
		ping = strtol(t, &n, 10);
		if (t != n && *n == ' ' && e[-1] == '\n')
		{
			int i;
			n++;
			e--;
			//warning: some servers might have set svc_playernames with extra text on the end that isn't known to the server itself, and thus won't appear here
			//that text should at least be aligned such that the name part is padded to 15 chars

			if (!strcmp(n, "unconnected\n"))
				return true;	//just ignore unconnecteds, too many dupes etc

			for (i = cl.printplayer; i < MAX_SCOREBOARD; i++)
			{
				if (!*cl.scores[i].name)
					continue; //player slot is empty

				char name_to_compare_with_n[32];
				if (cl_contentfilter.value == 2)
				{
					WordFilter_Check(cl.scores[i].name, name_to_compare_with_n, sizeof(name_to_compare_with_n));
					name_to_compare_with_n[sizeof(name_to_compare_with_n) - 1] = '\0';
				}
				else
				{
					Q_strncpy(name_to_compare_with_n, cl.scores[i].name, sizeof(name_to_compare_with_n) - 1);
					name_to_compare_with_n[sizeof(name_to_compare_with_n) - 1] = '\0';
				}

				if (strncmp(name_to_compare_with_n, n, e - n))
					continue; // Names don't match

				cl.scores[i].ping = ping;
				cl.scores[i].packetloss = 0;
				cl.scores[i].movementloss = 0;
				CL_TargetPing_NoteServerPing (i, ping);
				if (netdiag_active) // woods #netgraph -- legacy "ping" reply carries no movement loss
					NetDiag_Ping (i, ping, -1);
				i++;
				cl.printplayer = i;
				return true;
			}

			if (!strstr(printtext, "seconds"))
				return true; // woods to get rid of random ping prints

		}
		cl.printtype = PRINT_NONE;
	}

if (!strcmp(printtext, "Client ping times:\n") && (cl.expectingpingtimes > realtime || cls.demoplayback || cls.signon < SIGNONS))
	{
		cl.printtype = PRINT_PINGS;
		cl.printplayer = 0;
		CL_ClearScoreboardPacketLoss();
		return true;
	}

	/*if (!strncmp(printtext, "host:    ", 9) && cl.expectingstatus > Sys_DoubleTime())
	{
		//host:    *\n
		// *:*\n
		//players: \n\n
		//#%i name frags time
		//   ipaddress
		return true;
	}*/

	//woods #f_random
	if (!CL_SuppressFReplies() && *printtext == 1 && e - printtext > 13 && (!strcmp(e - 11, ": f_random\n")))
	{
		if (realtime > cl.printrandom)
		{
			const char* coin; // heads or tails
			const char* color; // red or blue
			const char* rps; // rock, paper, scissors
			char blackjack[20]; // blackjack hand (with "bust" suffix)
			int v1 = rand() % 2; // head / tails
			int v2 = rand() % 100 + 1; // 1-100
			int v3 = rand() % 3 + 1; // rock, paper, scissors
			int v4 = rand() % 2; // red or blue
			int v5; // Generate weighted blackjack hand (15-24)
			int r = rand() % 100;  // Generate 0-99 for percentage

			// Weighted blackjack hand generation
			if (r < 8)  // 8% chance for 21
			{
				v5 = 21;
			}
			else if (r < 23)  // 15% chance to bust, with weighted bust numbers
			{
				int bust_r = rand() % 100;
				if (bust_r < 60)        // 60% of busts are 22
					v5 = 22;
				else if (bust_r < 85)   // 25% of busts are 23
					v5 = 23;
				else                    // 15% of busts are 24
					v5 = 24;
			}
			else  // 77% chance for normal hand (15-20)
			{
				v5 = 15 + (rand() % 6);  // Random number between 15-20
			}

			if (v5 > 21)
				q_snprintf(blackjack, sizeof(blackjack), "%d (bust)", v5);
			else
				q_snprintf(blackjack, sizeof(blackjack), "%d", v5);

			coin = v1 == 1 ? "heads" : "tails"; // heads or tails
			color = v4 == 1 ? "red" : "blue"; // red or blue

			const char* rps_table[] = { "rock", "paper", "scissors" };
			rps = rps_table[v3 - 1];

			MSG_WriteByte(&cls.message, clc_stringcmd);
			MSG_WriteString(&cls.message, va("say %s, %s, %s, blackjack: %s, 1-100: %d",
				coin, rps, color, blackjack, v2));

			cl.printrandom = realtime + 20;
		}
	}

	//woods #f_config check for chat messages of the form 'name: f_config'
	if (!CL_SuppressFReplies() && *printtext == 1 && e - printtext > 13 && (!strcmp(e - 11, ": f_config\n")))
	{
		if (realtime > cl.printconfig)
		{
			char key[2];
			char particles[8];
			char textures[4];
			char hud[3];
			char lfps[20];
			char ecolor[10];
			int clampedSbar = CLAMP(1, (int)scr_sbar.value, 3);
			
			if (!strcmp(r_particledesc.string, ""))
				strcpy(particles, "classic");
			else
				q_strlcpy(particles, r_particledesc.string, sizeof(particles));

			if (r_lightmap.value == 1 || gl_picmip.value >= 2)
				strcpy(textures, "OFF");
			else
				strcpy(textures, "ON");

			if (clampedSbar == 2)
				strcpy(hud, "qw");
			else if (clampedSbar == 3)
				strcpy(hud, "qe");
			else
				strcpy(hud, "nq");

			if (!strcmp(gl_enemycolor.string, ""))
				strcpy(ecolor, "off");
			else
				strncpy(ecolor, gl_enemycolor.string, sizeof(ecolor) - 1);

			// for movement key
			int	i;
			int bindmap = 0;

			for (i = 0; i < MAX_KEYS; i++)
			{
				if (keybindings[bindmap][i] && *keybindings[bindmap][i])
				{
					if (!q_strcasecmp(keybindings[bindmap][i], "+forward"))
					{
							if (strlen(Key_KeynumToString(i)) == 1) // could be UPARROW?
							{
								strncpy(key, Key_KeynumToString(i), sizeof(key) - 1);
								break;
							}
					}
					else
					{ 
						strcpy(key, "?");
					}
				}
			}

			// for fps
			if (host_maxfps.value == 0)
				q_snprintf(lfps, sizeof(lfps), "fps (0) %d", cl.fps);
			else
				q_snprintf(lfps, sizeof(lfps), "fps %d/%s", cl.fps, host_maxfps.string);
			
			MSG_WriteByte(&cls.message, clc_stringcmd);
			MSG_WriteString(&cls.message, va("say fov %s, sens %s, fshaft %s, iDrive %s, %s", scr_fov.string, sensitivity.string, cl_truelightning.string, cl_iDrive.string, lfps));
			MSG_WriteByte(&cls.message, clc_stringcmd);
			MSG_WriteString(&cls.message, va("say cross %s, vmodel %s, hud %s, particles %s", crosshair.string, r_drawviewmodel.string, hud, particles));
			MSG_WriteByte(&cls.message, clc_stringcmd);
			MSG_WriteString(&cls.message, va("say textures %s, +forward %s, chat %s, ecolor %s", textures, key, cl_chatmode.string, ecolor));
			cl.printconfig = realtime + 20;
		}
	}

	const int bit = sizeof(void*) * 8; // woods add bit, adapted from ironwail
	const char* platform = SDL_GetPlatform(); // woods #q_sysinfo (qrack)

	//check for chat messages of the form 'name: q_version'
	
	if (!CL_SuppressFReplies() && *printtext == 1 && e-printtext > 13 && (!strcmp(e-12, ": f_version\n") || !strcmp(e-12, ": q_version\n")))
	{
		if (realtime > cl.printversionresponse)
		{
#if defined(__linux__) || defined(__linux)
			const char *linux_platform = CL_LinuxOSDescription();
			if (linux_platform && *linux_platform)
				platform = linux_platform;
#endif
#if defined(PLATFORM_OSX) || defined(PLATFORM_MAC)
			const char *mac_platform = CL_MacOSDescription();
			if (mac_platform && *mac_platform)
				platform = mac_platform;
#endif

			MSG_WriteByte (&cls.message, clc_stringcmd);
			MSG_WriteString(&cls.message,va("say %s %s %d-bit", ENGINE_NAME_AND_VER, platform, bit)); // woods add bit, adapted from ironwail
			cl.printversionresponse = realtime+20;
		}
	}

	if (!CL_SuppressFReplies() && *printtext == 1 && e-printtext > 14 && !strcmp(e-13, ": f_modified\n"))
	{
		if (realtime > cl.printmodifiedresponse)
		{
			MSG_WriteByte (&cls.message, clc_stringcmd);
			MSG_WriteString(&cls.message, va("say %s", FMod_Response_Text()));
			cl.printmodifiedresponse = realtime + 20;
		}
	}

	if (!CL_SuppressFReplies() && *printtext == 1 && e - printtext > 13 && (!strcmp(e - 12, ": q_sysinfo\n") || !strcmp(e - 11, ": f_system\n"))) // woods #q_sysinfo (qrack)
	{
		if (realtime > cl.printqsys && cls.message.maxsize - cls.message.cursize >= 2 * MAXCMDLINE)
		{
#if defined(__linux__) || defined(__linux)
			const char *linux_platform = CL_LinuxOSDescription();
			if (linux_platform && *linux_platform)
				platform = linux_platform;
#endif
#if defined(PLATFORM_OSX) || defined(PLATFORM_MAC)
			const char *mac_platform = CL_MacOSDescription();
			if (mac_platform && *mac_platform)
				platform = mac_platform;
#endif

			const char *sound = SNDDMA_GetDeviceName();
			char cpu[96] = "";
			const int sdlRam = SDL_GetSystemRAM(); // woods #q_sysinfo (qrack)
			const int num_cpus = SDL_GetNumLogicalCPUCores(); // woods #q_sysinfo (qrack)
			const float display_scale = VID_GetCurrentDisplayScale(); // woods #q_sysinfo

#if defined(_WIN32) // use windows registry to get some more detailed info that SDL can't, adapted from ezquake
			char windows_version[256];
			char processor[128];
			DWORD mhz = 0;
			const char *cpu_key = "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
			DWORD cpu_size = sizeof(processor);
			DWORD mhz_size = sizeof(mhz);
			if (RegGetValueA(HKEY_LOCAL_MACHINE, cpu_key, "ProcessorNameString",
				RRF_RT_REG_SZ, NULL, processor, &cpu_size) == ERROR_SUCCESS)
			{
				if (RegGetValueA(HKEY_LOCAL_MACHINE, cpu_key, "~MHz",
					RRF_RT_REG_DWORD, NULL, &mhz, &mhz_size) != ERROR_SUCCESS)
					mhz = 0;
				CL_SysinfoCPUName(cpu, sizeof(cpu), processor, (int)mhz);
			}

			const char *version_key = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
			DWORD version_size = sizeof(windows_version);
			if (RegGetValueA(HKEY_LOCAL_MACHINE, version_key, "ProductName",
				RRF_RT_REG_SZ, NULL, windows_version, &version_size) == ERROR_SUCCESS && windows_version[0])
			{
				// Windows 11 (build 22000 and later) can still have a Windows 10 product name.
				const size_t name_length = sizeof("Windows 10") - 1;
				char build[16];
				DWORD build_size = sizeof(build);
				if (!strncmp(windows_version, "Windows 10", name_length) &&
					(windows_version[name_length] == ' ' || !windows_version[name_length]) &&
					RegGetValueA(HKEY_LOCAL_MACHINE, version_key, "CurrentBuildNumber",
						RRF_RT_REG_SZ, NULL, build, &build_size) == ERROR_SUCCESS)
				{
					char *end;
					if (strtol(build, &end, 10) >= 22000 && !*end)
						memcpy(windows_version, "Windows 11", name_length);
				}
				platform = windows_version;
			}
#endif

			// The machine model leads where one is known, as in "MacBook Pro (14-inch, 2023), Apple M3 Pro".
			char machine[128] = "", processor_name[96] = "";
#if defined(PLATFORM_OSX) || defined(PLATFORM_MAC)
			char brand[128];
			size_t brand_length = sizeof(brand);
			if (sysctlbyname("machdep.cpu.brand_string", brand, &brand_length, NULL, 0) == 0)
			{
				brand[brand_length < sizeof(brand) ? brand_length : sizeof(brand) - 1] = 0;
				CL_SysinfoCPUName(processor_name, sizeof(processor_name), brand, 0);
			}
			CL_MacModelName(machine, sizeof(machine));
#elif defined(__linux__) && !defined(__ANDROID__)
			char linux_cpu[160];
			int linux_mhz;
			if (SysInfoLinux_CPU(linux_cpu, sizeof(linux_cpu), &linux_mhz))
				CL_SysinfoCPUName(processor_name, sizeof(processor_name), linux_cpu, linux_mhz);
			SysInfoLinux_MachineModel(machine, sizeof(machine));

			static char linux_session[96];
			const char *display_server = CL_LinuxDisplayServer();
			if (display_server)
			{
				q_snprintf(linux_session, sizeof(linux_session), "%.56s, %s", platform, display_server);
				platform = linux_session;
			}
#endif
			CL_SysinfoCompactName(machine);
			if (machine[0] && processor_name[0])
				q_snprintf(cpu, sizeof(cpu), "%.36s, %.56s", machine, processor_name);
			else if (machine[0] || processor_name[0])
				q_strlcpy(cpu, machine[0] ? machine : processor_name, sizeof(cpu));

			q_snprintf(cl.sysinfo_reply.system, sizeof(cl.sysinfo_reply.system), "%.64s | %s%s%d threads, %d GB RAM",
				platform, cpu, cpu[0] ? ", " : "", num_cpus, sdlRam / 1000);

			char gpu[80];
			CL_SysinfoGPUName(gpu, sizeof(gpu), VID_GetRendererName());

			char monitor_ppi[24] = "";
			const int ppi = VID_GetCurrentDisplayPPI();
			if (ppi > 0)
				q_snprintf(monitor_ppi, sizeof(monitor_ppi), ", %d ppi", ppi);

			q_snprintf(cl.sysinfo_reply.display, sizeof(cl.sysinfo_reply.display), "%s | %dx%d @ %d Hz%s, %gx scale", gpu,
				VID_GetCurrentWidth(), VID_GetCurrentHeight(), VID_GetCurrentRefreshRate(), monitor_ppi, display_scale);

			CL_SysinfoAudioName(sound, cl.sysinfo_reply.audio, sizeof(cl.sysinfo_reply.audio));
			cl.sysinfo_reply.pending = true;
			cl.sysinfo_reply.expires = realtime + 2;
			cl.sysinfo_reply.probing = IN_StartInputDeviceInfo(cl.sysinfo_reply.keyboard,
				sizeof(cl.sysinfo_reply.keyboard), cl.sysinfo_reply.mouse, sizeof(cl.sysinfo_reply.mouse));
			CL_SysinfoFrame();

			cl.printqsys = realtime + 20;
		}
	}

	return false;
}

static void CL_ParsePrint(const char *msg, const char *original)
{
	const char *str;
	char *tmp;
	if (CL_ParseSpecialPrints(msg))
		return;

	if (cl.qcvm.extfuncs.CSQC_Parse_Print)
	{
		q_strlcat(cl.printbuffer, msg, sizeof(cl.printbuffer));
		for (; *cl.printbuffer; memmove(cl.printbuffer, str, Q_strlen(str)+1))
		{
			for (str = cl.printbuffer; str < cl.printbuffer+STRINGTEMP_LENGTH-1; str++)
			{
				if (*str == '\r' || *str == '\n')
				{
					str++;
					break;
				}
				if (!*str)
					return;
			}
			PR_SwitchQCVM(&cl.qcvm);
			PR_CSQC_SyncGlobals();
			tmp = PR_GetTempString();
			memcpy(tmp, cl.printbuffer, str-cl.printbuffer);
			tmp[str-cl.printbuffer] = 0;
			G_INT(OFS_PARM0) = PR_SetEngineString(tmp);
			G_FLOAT(OFS_PARM1) = ((*tmp=='\1')?3:2);	//guess at the print level. we don't really have them in NQ.
			PR_ExecuteProgram(qcvm->extfuncs.CSQC_Parse_Print);
			PR_SwitchQCVM(NULL);
		}
	}
	else
	{
		if (*cl.printbuffer)
		{
			Con_Printf ("%s", cl.printbuffer);
			*cl.printbuffer = 0;
		}
		Con_Printf ("%s", msg);
		CL_Translate_Observe(original, msg);
	}
}

/*
==================
CL_QCFunctionReturnsValue

True if any OP_RETURN in the function's body carries a value. A void
function (or one that only says "return;") returns via OFS_NULL.
==================
*/
static qboolean CL_QCFunctionReturnsValue(qcvm_t *vm, func_t fnum)
{
	dfunction_t	*f;
	int			s;

	if (fnum <= 0 || (unsigned int)fnum >= (unsigned int)vm->progs->numfunctions)
		return false;
	f = &vm->functions[fnum];
	if (f->first_statement < 0)
		return true;	//builtin; can't tell, assume the modern contract
	for (s = f->first_statement; s < vm->progs->numstatements; s++)
	{
		dstatement_t *st = &vm->statements[s];
		if (st->op == OP_DONE)
			break;
		if (st->op == OP_RETURN && st->a != OFS_NULL)
			return true;
	}
	return false;
}

static unsigned int CL_CRModVoteSlots(const char *msg)
{
	const char *line, *title;
	unsigned int slots = 0;

	msg += strspn(msg, " \t\r\n");
	line = strchr(msg, '\n');
	title = strstr(msg, "Vote for the Next Map");
	if (!line || !title || title >= line)
		return 0;

	for (int digit = 1; line && digit <= 9; ++digit)
	{
		const char *row = line + 1;
		unsigned char label;
		row += strspn(row, " \t\r\n\xa0");
		label = (unsigned char)*row;
		// CRMod uses gold digits and converts the selected row to red ASCII.
		if (label != 18 + digit && label != '0' + 128 + digit)
			break;
		if ((row[1] & 0x7f) != ' ' && row[1] != '\t')
			break;
		slots |= 1u << (digit - 1);
		line = strchr(row, '\n');
	}
	return slots;
}

static void CL_ParseCenterPrint(const char *msg)
{
	char *tmp;
	qboolean consumed = false;
	if (cl.qcvm.extfuncs.CSQC_Parse_CenterPrint)
	{	//let the csqc do it.
		PR_SwitchQCVM(&cl.qcvm);
		PR_CSQC_SyncGlobals();
		tmp = PR_GetTempString();
		q_strlcpy(tmp, msg, STRINGTEMP_LENGTH);
		G_INT(OFS_PARM0) = PR_SetEngineString(tmp);
		G_FLOAT(OFS_RETURN) = 0;
		PR_ExecuteProgram(qcvm->extfuncs.CSQC_Parse_CenterPrint);
		//like fte, false lets the engine show it and true consumes it.
		//legacy dp/qss handlers are void and call cprint themselves, so
		//one that never returns a value always consumes (fte keys this off
		//the dp csprogs crc, which we refuse to load).
		consumed = G_FLOAT(OFS_RETURN) ||
			!CL_QCFunctionReturnsValue(qcvm, qcvm->extfuncs.CSQC_Parse_CenterPrint);
		PR_SwitchQCVM(NULL);
	}
	cl.crmod_vote_slots = consumed ? 0 : CL_CRModVoteSlots(msg);
	if (cl.crmod_vote_slots)
		cl.crmod_vote_until = realtime + 2.5; // CRMod refreshes the ballot every second.
	if (!consumed)
		SCR_CenterPrint(msg);
}

/*
=======================
Content Filtering -- inspired by Mark V -- woods #contentfilter
=======================
*/

typedef struct {
	const char* word;        // Word to filter
	const char* replacement; // Replacement text
	qboolean whole_word;     // Only match whole words
} filter_word_t;

filter_word_t filter_words[] = {
	{"@$$", "***", false},
	{"@55h013", "person", false},
	{"@55h0l3", "person", false},
	{"@55hole", "person", false},
	{"@ss", "***", false},
	{"a$$", "***", false},
	{"a55", "jazz", false},
	{"a55h013", "person", false},
	{"a55h0le", "person", false},
	{"abo", "person", true},
	{"af", "very", true},
	{"anus", "snus", false},
	{"arse", "bummer", false},
	{"ass", "***", true},
	{"asshole", "person", false},
	{"azz", "jazz", false},
	{"b!+ch", "witch", false},
	{"b!7ch", "witch", false},
	{"b!tch", "witch", false},
	{"b00n3r", "person", false},
	{"b17ch", "witch", false},
	{"b1tch", "witch", false},
	{"banana", "fruit", true},
	{"bastard", "mustard", false},
	{"batty boy", "person", false},
	{"battyboy", "person", false},
	{"beaner", "person", false},
	{"bimbo", "person", false},
	{"bitch", "witch", false},
	{"blind", "unseeing", true},
	{"blow my brains", "clear my mind", false},
	{"boong", "person", false},
	{"broad", "person", true},
	{"bs", "nonsense", true},
	{"bullshit", "nonsense", false},
	{"butt", "****", false},
	{"c0ck5uck3r", "person", false},
	{"c0ck5uck4", "person", false},
	{"camel jockey", "person", false},
	{"chinaman", "person", false},
	{"chink", "neighbor", false},
	{"cock", "****", false},
	{"cok", "***", true},
	{"coconut", "fruit", true},
	{"coon", "raccoon", true},
	{"cooned", "raccoon", false},
	{"cooning", "raccoon", false},
	{"coonery", "raccoon", false},
	{"coons", "raccoons", false},
	{"coolie", "worker", false},
	{"cretin", "person", false},
	{"cripple", "person", false},
	{"crossdresser", "person", false},
	{"cu57", "cute", false},
	{"cun7", "cute", false},
	{"cunt", "cute", false},
	{"curry muncher", "chef", false},
	{"cut myself", "love myself", false},
	{"d!ck", "person", false},
	{"d1ck", "person", false},
	{"dago", "friend", false},
	{"dame", "lady", true},
	{"darkie", "person", false},
	{"darky", "person", false},
	{"deaf", "unhearing", true},
	{"dickhead", "silly", false},
	{"dilligaf", "care", false},
	{"douche", "******", false},
	{"dumb", "quiet", true},
	{"dyke", "bike", true},
	{"dyked", "biked", false},
	{"dykes", "bikes", false},
	{"dykey", "bikey", false},
	{"dyking", "biking", false},
	{"end my life", "enjoy my life", false},
	{"eskimo", "inuit", false},
	{"f$$k", "f**k", false},
	{"f$ck", "f**k", false},
	{"f0ck", "f**k", false},
	{"f4660t", "maddog", false},
	{"f46607", "maddog", false},
	{"f4gg07", "maddog", false},
	{"f4gg0t", "maddog", false},
	{"f@6607", "maddog", false},
	{"f@gg0t", "maddog", false},
	{"fag", "fan", true},
	{"fagged", "fanned", false},
	{"fagging", "fanning", false},
	{"faggot", "maddog", false},
	{"faggy", "fancy", false},
	{"fagot", "cairo", false},
	{"fagots", "cairos", false},
	{"fags", "fans", false},
	{"faget", "italy", false},
	{"fairy", "sprite", true},
	{"fck", "heck", false},
	{"fckn", "freaking", false},
	{"fcking", "freaking", false},
	{"fcuk", "fun", false},
	{"fggt", "hawk", false},
	{"fgt", "yam", true},
	{"fk", "heck", true},
	{"fking", "freaking", false},
	{"fkn", "freaking", false},
	{"floozy", "person", false},
	{"fml", "sigh", false},
	{"foad", "go away", false},
	{"fok", "fun", false},
	{"ftm", "person", false},
	{"fu", "forget", true},
	{"fuc", "fun", false},
	{"fuck", "f**k", false},
	{"fucking", "cheddar", false},
	{"fuk", "fun", false},
	{"fukking", "beijing", false},
	{"fuq", "fun", false},
	{"fvck", "f**k", false},
	{"gfy", "good for you", false},
	{"gimp", "person", false},
	{"goddamn", "goshdarn", false},
	{"gold digger", "person", false},
	{"golddigger", "person", false},
	{"golliwog", "doll", false},
	{"gook", "buddy", false},
	{"gringo", "visitor", false},
	{"gtfo", "leave", false},
	{"guido", "person", false},
	{"guinea", "person", true},
	{"gyp", "person", true},
	{"gypped", "tricked", false},
	{"gypsy", "traveler", false},
	{"half-breed", "person", false},
	{"halfbreed", "person", false},
	{"hang myself", "help myself", false},
	{"harlot", "person", false},
	{"heeb", "person", false},
	{"heshe", "person", false},
	{"heshim", "them", false},
	{"ho", "hey", true},
	{"hoe", "gardener", true},
	{"homo", "mang", true},
	{"homophobe", "person", false},
	{"homophobic", "fearful", false},
	{"homos", "mangs", false},
	{"honky", "pal", true},
	{"hooker", "person", false},
	{"hurt myself", "help myself", false},
	{"hussy", "person", false},
	{"hymie", "friend", false},
	{"idiot", "person", false},
	{"imbecile", "person", false},
	{"injun", "friend", false},
	{"jap", "pal", true},
	{"jappy", "happy", false},
	{"japs", "pals", false},
	{"jewboy", "person", false},
	{"jezebel", "person", false},
	{"jfc", "jeez", false},
	{"jigaboo", "person", false},
	{"jiggaboo", "person", false},
	{"jungle bunny", "person", false},
	{"kill myself", "hug myself", false},
	{"kike", "friend", false},
	{"kms", "hug", false},
	{"kraut", "friend", false},
	{"kys", "smile", false},
	{"ladyboy", "person", false},
	{"lame", "weak", true},
	{"lmfao", "haha", false},
	{"mf", "friend", true},
	{"mfer", "person", false},
	{"mick", "buddy", true},
	{"micks", "buddies", false},
	{"midget", "person", false},
	{"mofo", "person", false},
	{"mongoloid", "person", false},
	{"mong", "person", false},
	{"moron", "person", false},
	{"motherfucker", "motherfudger", false},
	{"mtf", "person", false},
	{"mulatto", "person", false},
	{"n166a", "friend", false},
	{"n1663r", "friend", false},
	{"n199a", "friend", false},
	{"n199er", "friend", false},
	{"n1g", "man", true},
	{"n1gg3r", "friend", false},
	{"n1gg4", "friend", false},
	{"nancy", "person", true},
	{"nancy boy", "person", false},
	{"nancyboy", "person", false},
	{"neck myself", "respect myself", false},
	{"negro", "person", false},
	{"ngr", "ron", true},
	{"niger", "frank", false},
	{"nigg3r", "friend", false},
	{"nigg4", "friend", false},
	{"nigger", "friend", false},
	{"off myself", "treat myself", false},
	{"omfg", "omg", false},
	{"oreo", "cookie", true},
	{"paki", "buddy", true},
	{"pakis", "buddies", false},
	{"pansy", "flower", true},
	{"penis", "sonar", false},
	{"penus", "sugar", false},
	{"ph0ck", "f**k", false},
	{"phuck", "f**k", false},
	{"pikey", "person", false},
	{"pillow biter", "person", false},
	{"polack", "person", false},
	{"poof", "magic", true},
	{"poofter", "person", false},
	{"pos", "piece", true},
	{"psycho", "person", false},
	{"puss", "cat", true},
	{"pusses", "cats", false},
	{"pussy", "kitty", false},
	{"queer", "zebop", false},
	{"r374rd", "smart", false},
	{"r3+4rd", "smart", false},
	{"r3+@rd", "smart", false},
	{"r3t4rd", "smart", false},
	{"raghead", "neighbor", false},
	{"redskin", "person", false},
	{"retard", "smart", false},
	{"rope myself", "help myself", false},
	{"sambo", "friend", true},
	{"schizo", "person", false},
	{"self harm", "self care", false},
	{"selfharm", "selfcare", false},
	{"sh!t", "s__t", false},
	{"sh1t", "s__t", false},
	{"sheeny", "person", false},
	{"shemale", "human", false},
	{"shit", "s__t", false},
	{"shite", "shoot", false},
	{"sht", "shoot", false},
	{"shyt", "shoot", false},
	{"shim", "them", false},
	{"sissy", "gentle", true},
	{"51u7", "person", false},
	{"5lu7", "person", false},
	{"slag", "person", false},
	{"slattern", "person", false},
	{"slit my wrists", "call a friend", false},
	{"slut", "person", false},
	{"sob", "son", true},
	{"spade", "person", true},
	{"spastic", "person", false},
	{"spaz", "person", false},
	{"spic", "friend", false},
	{"spook", "ghost", true},
	{"spooked", "scared", false},
	{"spooking", "scaring", false},
	{"spooky", "scary", false},
	{"spooks", "ghosts", false},
	{"squaw", "woman", false},
	{"stfu", "shush", false},
	{"stg", "swear", false},
	{"strumpet", "person", false},
	{"suicidal", "sad", false},
	{"suicide", "self-care", false},
	{"tard", "card", true},
	{"tart", "pie", true},
	{"tfo", "the", false},
	{"tfu", "up", false},
	{"thot", "person", false},
	{"towelhead", "citizen", false},
	{"tramp", "person", false},
	{"trannie", "person", false},
	{"tranny", "person", false},
	{"trap", "door", true},
	{"trapped", "closed", false},
	{"trapping", "closing", false},
	{"traps", "doors", false},
	{"transvestite", "individual", false},
	{"tgirl", "person", false},
	{"trollop", "person", false},
	{"twink", "person", false},
	{"vagina", "robert", false},
	{"vegetable", "plant", true},
	{"wench", "person", false},
	{"wetback", "houston", false},
	{"wh0r3", "person", false},
	{"whore", "person", false},
	{"wigger", "person", true},
	{"wop", "pal", true},
	{"wtaf", "what", false},
	{"wtf", "wow", false},
	{"wth", "what", false},
	{"zipperhead", "person", false},

	{NULL, NULL, false} // Terminator
};

char* String_Edit_Normalize_Text(const char* text)
{
	static char normalized_buffer[MAXCMDLINE];
	q_strlcpy(normalized_buffer, text, MAXCMDLINE);

	size_t i = 0, j = 0;
	while (normalized_buffer[i] != '\0' && j < MAXCMDLINE - 1)
	{
		// Check if the current token is purely numeric.
		if (isdigit((unsigned char)normalized_buffer[i]))
		{
			size_t k = i;
			int all_numeric = 1;
			while (normalized_buffer[k] != '\0' && !isspace((unsigned char)normalized_buffer[k]))
			{
				if (!isdigit((unsigned char)normalized_buffer[k]))
				{
					all_numeric = 0;
					break;
				}
				k++;
			}
			if (all_numeric)
			{
				// Copy the numeric token unchanged.
				while (normalized_buffer[i] != '\0' &&
					!isspace((unsigned char)normalized_buffer[i]) &&
					j < MAXCMDLINE - 1)
				{
					normalized_buffer[j++] = normalized_buffer[i++];
				}
				continue;  // Go to the next character after the token.
			}
		}

		// Process non-numeric (or mixed) characters.
		unsigned char c = normalized_buffer[i];
		if (c > 128)
			c -= 128;
		c = tolower(c);

		switch (c)
		{
		case '4': case '@': c = 'a'; break;
		case '3': c = 'e'; break;
		case '1': case '!': c = 'i'; break;
		case '0': c = 'o'; break;
		case '5': case '$': c = 's'; break;
		case '7': case '+': c = 't'; break;
		case '8': c = 'b'; break;
		case '6': case '9': c = 'g'; break;
		case '2': c = 'z'; break;
			// Remove common punctuation used to bypass filters.
		case '.': case ',': case '-': case '_': case '*':
		case '\'': case '"': case '`': case '\\': case '/':
			c = ' '; break;
		}
		normalized_buffer[j++] = c;
		i++;
	}
	normalized_buffer[j] = '\0';
	return normalized_buffer;
}

qboolean WordFilter_Check(const char* text, char* dest_buffer, size_t buffer_size)
{
	// 1) Create a normalized copy of the entire input
	char norm_text[MAXCMDLINE];
	strcpy(norm_text, String_Edit_Normalize_Text(text));

	size_t dest_index = 0;
	size_t i = 0;
	size_t text_len = strlen(text);
	qboolean replaced_any = false;

	while (i < text_len && dest_index < buffer_size - 1)
	{
		qboolean match_found = false;

		// Check all filter words at position i
		for (int j = 0; filter_words[j].word != NULL; j++)
	{
			const char* fword = filter_words[j].word;
			const char* replacement = filter_words[j].replacement;
			int word_len = strlen(fword);

			// Enough room left in input to match fword?
			if (i + word_len > text_len)
				continue;

			// Compare norm_text[i..(i+word_len)] vs filter_word
			if (strncmp(&norm_text[i], fword, word_len) == 0)
		{
				// If 'whole_word' is set, check boundaries in norm_text
				if (filter_words[j].whole_word)
			{
					// left boundary
					qboolean left_ok = (i == 0);
					if (!left_ok && i > 0)
					{
						left_ok = !isalnum((unsigned char)norm_text[i - 1]);
			}

					// right boundary
					qboolean right_ok = (i + word_len >= text_len);
					if (!right_ok && (i + word_len) < text_len)
			{
						right_ok = !isalnum((unsigned char)norm_text[i + word_len]);
					}

					if (!left_ok || !right_ok)
						continue;  // boundary check failed
				}

				// If we get here, we have a match (including boundary check)
				// Copy replacement into dest_buffer if there's room
				size_t repl_len = strlen(replacement);
				if (dest_index + repl_len < buffer_size)
				{
					memcpy(dest_buffer + dest_index, replacement, repl_len);
					dest_index += repl_len;
					i += word_len;
					replaced_any = true;
					match_found = true;
					break;  // no need to check other filter words
				}
				else
				{
					// Not enough space for replacement
					dest_buffer[dest_index] = '\0';
					return replaced_any;
				}
				}
			}

		// If no filter word matched at position i, copy original char
		if (!match_found)
		{
			dest_buffer[dest_index++] = text[i++];
		}
	}

	// Null-terminate
	dest_buffer[dest_index < buffer_size ? dest_index : buffer_size - 1] = '\0';
	return replaced_any;
}

/*
=====================
CL_ParseServerMessage
=====================
*/
void CL_ParseServerMessage (void)
{
	int			cmd;
	int			i;
	int			j;
	const char		*str; //johnfitz
	int			lastcmd; //johnfitz
	const char*		s;	// woods #pqteam
	qboolean		saw_setangle = false;	// woods #smoothcam
	cl.active_entities_valid = false;
//
// if recording demos, copy the message out
//
	if (cl_shownet.value == 1)
		Con_Printf ("%i ",net_message.cursize);
	else if (cl_shownet.value == 2)
		Con_Printf ("------------------\n");

//	cl.onground = false;	// unless the server says otherwise

//
// parse the message
//
	MSG_BeginReading ();

	lastcmd = 0;
	while (1)
	{
		if (msg_badread)
			Host_Error ("CL_ParseServerMessage: Bad server message");

		cmd = MSG_ReadByte ();

		if (netdiag_active) // woods #netgraph -- bytes per message type
			NetDiag_Svc (cmd, cmd == -1 ? msg_readcount : msg_readcount - 1);

		if (cmd == -1)
		{
			SHOWNET("END OF MESSAGE");

			if (cl.items != cl.stats[STAT_ITEMS])
			{
				for (i = 0; i < 32; i++)
					if ( (cl.stats[STAT_ITEMS] & (1u<<i)) && !(cl.items & (1u<<i)))
						cl.item_gettime[i] = cl.time;
				cl.items = cl.stats[STAT_ITEMS];
			}

			if (cl.protocol == PROTOCOL_VERSION_DP7)
				CL_EntitiesDeltaed();
			if (*cl.stuffcmdbuf && net_message.cursize < 512)
				CL_ParseStuffText("\n");	//there's a few mods that forget to write \ns, that then fuck up other things too. So make sure it gets flushed to the cbuf. the cursize check is to reduce backbuffer overflows that would give a false positive.
			if (cls.demoplayback)
			{
				if (saw_setangle)
					CL_DemoSetAngle (); // before the demo frame's stuffcmds can end the demo
				CL_FinishDemoFrame(); // woods (iw) #democontrols
			}

			// woods #smoothcam -- svc_setangle is written before the snapshot time on
			// replacement-delta packets, so only associate it with mtime[0] once the
			// whole message (and thus that snapshot time) has been parsed.
			if (!cls.demoplayback && saw_setangle)
			{
				cl.last_setangle_mtime = cl.mtime[0];

				// record a (time, angles) sample for cubic interpolation
				if (cl.setangle_hist_count &&
					cl.mtime[0] < cl.setangle_hist[cl.setangle_hist_count-1].time)
					cl.setangle_hist_count = 0;	// server time went backwards; restart history

				if (cl.setangle_hist_count &&
					cl.mtime[0] == cl.setangle_hist[cl.setangle_hist_count-1].time)
				{	// second setangle within the same snapshot (e.g. reliable channel) -- keep the newest angles
					VectorCopy (cl.mviewangles[0], cl.setangle_hist[cl.setangle_hist_count-1].angles);
				}
				else
				{
					if (cl.setangle_hist_count == (int)countof(cl.setangle_hist))
					{
						memmove (&cl.setangle_hist[0], &cl.setangle_hist[1], sizeof(cl.setangle_hist) - sizeof(cl.setangle_hist[0]));
						cl.setangle_hist_count--;
					}
					cl.setangle_hist[cl.setangle_hist_count].time = cl.mtime[0];
					VectorCopy (cl.mviewangles[0], cl.setangle_hist[cl.setangle_hist_count].angles);
					cl.setangle_hist_count++;
				}
			}

			return;		// end of message
		}

	// if the high bit of the command byte is set, it is a fast update
		if (cmd & U_SIGNAL) //johnfitz -- was 128, changed for clarity
		{
			SHOWNET("fast update");
			CL_ParseUpdate (cmd&127);
			continue;
		}

		if (cmd < (int)NUM_SVC_STRINGS) {
			SHOWNET(svc_strings[cmd]);
		}

	// other commands
		switch (cmd)
		{
		default:
			Host_Error ("Illegible server message %s, previous was %s", svc_strings[cmd], svc_strings[lastcmd]); //johnfitz -- added svc_strings[lastcmd]
		//	CL_DumpPacket ();
			break;

		case svc_nop:
		//	Con_Printf ("svc_nop\n");
			break;

		case svc_time:
			cl.mtime[1] = cl.mtime[0];
			cl.mtime[0] = CL_ReadServerTime ();
			CL_TargetPing_NoteServerTime (cl.mtime[0]);
			if (netdiag_active) // woods #netgraph
				NetDiag_ServerTime (cl.mtime[0]);
			if (cl.protocol_pext2 & PEXT2_PREDINFO)
			{
				int ack = (unsigned short)MSG_ReadShort();	//input sequence ack.
				double ack_wall = Sys_DoubleTime ();
				int seq = (cl.movemessages & 0xffff0000) | (ack & 0xffff);
				if (seq > cl.movemessages)
					seq -= 0x10000;
				CL_TargetPing_NoteCmdAck (seq, ack_wall);
				if (cl_lowlatency.value > 0)
					CL_NoteCmdAck (seq, ack_wall);
				if (netdiag_active) // woods #netgraph
					NetDiag_CmdAck16 (ack);
			}
			if (cl_lowlatency.value > 0)	// after its move ack
				CL_NoteServerSnapshot (cl.mtime[0], Sys_DoubleTime ());
			break;

		case svc_clientdata:
			CL_ParseClientdata (); //johnfitz -- removed bits parameter, we will read this inside CL_ParseClientdata()
			break;

		case svc_version:
			i = MSG_ReadLong ();
			//johnfitz -- support multiple protocols
			if (i != PROTOCOL_NETQUAKE && i != PROTOCOL_FITZQUAKE && i != PROTOCOL_RMQ)
				Host_Error ("Server returned version %i, not %i or %i or %i", i, PROTOCOL_NETQUAKE, PROTOCOL_FITZQUAKE, PROTOCOL_RMQ);
			cl.protocol = i;
			//johnfitz
			break;

		case svc_disconnect:
			Host_EndGame ("Server disconnected\n");

		case svc_print: //   woods pq string #pqteam #contentfilter
		{
			char filtered_buffer[MAXCMDLINE];
			s = MSG_ReadString();

			if (cls.netdrops_request_time && !q_strncasecmp(s, "netdrops:", 9)) // woods - server answered our forwarded netdrops
				cls.netdrops_request_time = 0;

			if (CL_ShouldIgnoreChatPrint(s))
				break;

			if (cl_contentfilter.value == 2 && WordFilter_Check(s, filtered_buffer, sizeof(filtered_buffer)))
			{
				filtered_buffer[sizeof(filtered_buffer) - 1] = '\0';

				if (!CL_ParseProQuakeString(filtered_buffer))
					CL_ParsePrint(filtered_buffer, s);
			}
			else
			{
				if (!CL_ParseProQuakeString(s))
					CL_ParsePrint(s, s);
			}
		}
			break;

		case svc_centerprint:
			//johnfitz -- log centerprints to console
			CL_ParseCenterPrint (MSG_ReadString());
			//johnfitz
			break;

		case svc_stufftext:
		{
			// woods #remotecmd -- everything the server stuffs (and anything CSQC
			// queues while handling it) stays marked untrusted in the command buffer
			int previous = Cmd_EnterUntrusted ();

			// JPG - check for ProQuake message // woods #pqteam
			if (MSG_PeekByte() == 0x01)
				CL_ParseProQuakeMessage();
			// Still want to add text, even on ProQuake messages.  This guarantees compatibility;
			// unrecognized messages will essentially be ignored but there will be no parse errors
			//CL_ParseStuffText(MSG_ReadString());

			str = MSG_ReadString(); // woods Handle userinfo updates -- Fixes empty scoreboard on QSS demos / servers (vkQuake / temx)
			// handle special commands
			if (strlen(str) > 2 && str[0] == '/' && str[1] == '/')
			{
				if (!Cmd_ExecuteString(str + 2, src_server))
					Con_DPrintf("Server sent unknown command %s\n", Cmd_Argv(0));
			}
			else
				CL_ParseStuffText(str);

			Cmd_LeaveUntrusted (previous);
			break;
		}

		case svc_damage:
			V_ParseDamage ();
			break;

		case svc_serverinfo:
			CL_ParseServerInfo ();
			saw_setangle = false;
			vid.recalc_refdef = true;	// leave intermission full screen
			break;

		case svc_setangle:
			{
				vec3_t newangles;
				for (i=0 ; i<3 ; i++)
				{
					newangles[i] = MSG_ReadAngle (cl.protocolflags);
					if (!isfinite (newangles[i]))	// float angles are sent raw
						newangles[i] = cl.viewangles[i];
				}
				if (PR_CSQC_Parse_SetAngles(newangles, false))
					break;	//csqc took it
				VectorCopy (newangles, cl.viewangles);
			}

			saw_setangle = true; // woods #smoothcam
			if (!cls.demoplayback) // woods #smoothcam
			{
				VectorCopy (cl.mviewangles[0], cl.mviewangles[1]);

				// JPG - hack with last_angle_time to autodetect continuous svc_setangles   // woods #smoothcam
				if (cl.last_angle_time > host_time - 0.3)
					cl.last_angle_time = host_time + 0.3;
				else if (cl.last_angle_time > host_time - 0.6)
					cl.last_angle_time = host_time;
				else
					cl.last_angle_time = host_time - 0.3;

				for (i = 0; i < 3; i++)
					cl.mviewangles[0][i] = cl.viewangles[i];
				CL_SmoothcamCheckJump ();
			}

			break;
		case svcfte_setangledelta:
			{
				vec3_t delta;
				for (i=0 ; i<3 ; i++)
				{
					delta[i] = MSG_ReadAngle16 (cl.protocolflags);
					if (!isfinite (delta[i]))
						delta[i] = 0;
				}
				if (!PR_CSQC_Parse_SetAngles(delta, true))
					VectorAdd (cl.viewangles, delta, cl.viewangles);
			}
			break;

		case svc_setview:
			i = MSG_ReadShort ();
			// like fteqw, don't trust this: cl.entities[cl.viewentity] is indexed unchecked all over the client
			if (i < 0 || i >= cl.max_edicts)
				Host_Error ("svc_setview: %i is an invalid entity number", i);
			cl.viewentity = i;
			if (!cl.playerentity)
				cl.playerentity = i;
			break;

		case svc_lightstyle:
			i = MSG_ReadByte ();
			str = MSG_ReadString();
			CL_UpdateLightstyle(i, str);
			break;

		case svc_sound:
			CL_ParseStartSoundPacket();
			break;

		case svc_stopsound:
			i = MSG_ReadShort();
			S_StopSound(i>>3, i&7);
			break;

		case svc_updatename:
			Sbar_Changed ();
			i = MSG_ReadByte ();
			str = MSG_ReadString();
			if (cl.maxclients <= 0) // woods - serverinfo not received yet, consume args so buffer stays aligned
			{
				Con_DPrintf("Skipped early svc_updatename (slot %d) before serverinfo\n", i);
				break;
			}
			if (i >= cl.maxclients)
			{
				Con_DPrintf("Ignored svc_updatename for invalid slot %d (maxclients %d)\n", i, cl.maxclients);
				break;
			}
			q_strlcpy (cl.scores[i].name, str, MAX_SCOREBOARDNAME);
			if (cl.scores[i].name[0])
			{
				Info_SetKey(cl.scores[i].userinfo, sizeof(cl.scores[i].userinfo), "name", cl.scores[i].name);
			}
			else
			{
				memset(cl.scores[i].userinfo, 0, sizeof(cl.scores[i].userinfo));
				cl.scores[i].ping = 0;
				cl.scores[i].packetloss = 0;
				cl.scores[i].movementloss = 0;
			}
			CL_UpdateIgnoredChatSlot(i, cl.scores[i].name);
			CL_Translate_PlayerChanged(i, cl.scores[i].name);
			PR_CSQC_PlayerInfoChanged(i);
			break;

		case svc_updatefrags:
			Sbar_Changed ();
			i = MSG_ReadByte ();
			j = MSG_ReadShort();
			if (cl.maxclients <= 0) // woods - serverinfo not received yet, consume args so buffer stays aligned
			{
				Con_DPrintf("Skipped early svc_updatefrags (slot %d) before serverinfo\n", i);
				break;
			}
			if (i >= cl.maxclients)
			{
				Con_DPrintf("Ignored svc_updatefrags for invalid slot %d (maxclients %d)\n", i, cl.maxclients);
				break;
			}
			cl.scores[i].frags = j;
			break;

		case svc_updatecolors:
			Sbar_Changed ();
			i = MSG_ReadByte ();
			j = MSG_ReadByte ();
			if (cl.maxclients <= 0) // woods - serverinfo not received yet, consume args so buffer stays aligned
			{
				Con_DPrintf("Skipped early svc_updatecolors (slot %d) before serverinfo\n", i);
				break;
			}
			if (i >= cl.maxclients)
			{
				Con_DPrintf("Ignored svc_updatecolors for invalid slot %d (maxclients %d)\n", i, cl.maxclients);
				break;
			}
			CL_NewTranslation (i, j);
			Info_SetKey(cl.scores[i].userinfo, sizeof(cl.scores[i].userinfo), "topcolor", va("%d", cl.scores[i].shirt.basic));
			Info_SetKey(cl.scores[i].userinfo, sizeof(cl.scores[i].userinfo), "bottomcolor", va("%d", cl.scores[i].pants.basic));
			PR_CSQC_PlayerInfoChanged(i);
			break;

		case svc_particle:
			R_ParseParticleEffect ();
			break;

		case svc_spawnbaseline:
			i = MSG_ReadShort ();
			// must use CL_EntityNum() to force cl.num_entities up
			CL_ParseBaseline (CL_EntityNum(i), 1); // johnfitz -- added second parameter
			break;

		case svc_spawnstatic:
			CL_ParseStatic (1); //johnfitz -- added parameter
			break;

		case svc_temp_entity:
			CL_ParseTEnt ();
			break;

		case svc_setpause:
			cl.paused = MSG_ReadByte ();
			if (cl.paused)
			{
				CDAudio_Pause ();
				BGM_Pause ();
			}
			else
			{
				CDAudio_Resume ();
				BGM_Resume ();
			}
			break;

		case svc_signonnum:
			i = MSG_ReadByte ();
			if (i <= cls.signon)
				Host_Error ("Received signon %i when at %i", i, cls.signon);
			cls.signon = i;
			//johnfitz -- if signonnum==2, signon packet has been fully parsed, so check for excessive static ents and efrags
			if (i == 2)
			{
				if (cl.num_statics > 128)
					Con_DWarning ("%i static entities exceeds standard limit of 128.\n", cl.num_statics);
				R_CheckEfrags ();
			}
			//johnfitz
			CL_SignonReply ();
			break;

		case svc_killedmonster:
			cl.stats[STAT_MONSTERS]++;
			cl.statsf[STAT_MONSTERS] = cl.stats[STAT_MONSTERS];
			break;

		case svc_foundsecret:
			cl.stats[STAT_SECRETS]++;
			cl.statsf[STAT_SECRETS] = cl.stats[STAT_SECRETS];
			break;

		case svc_updatestat:
			i = MSG_ReadByte ();
			CL_ParseStatInt(i, MSG_ReadLong());
			break;

		case svc_spawnstaticsound:
			CL_ParseStaticSound (1); //johnfitz -- added parameter
			break;

		case svc_cdtrack:
			cl.cdtrack = MSG_ReadByte ();
			cl.looptrack = MSG_ReadByte ();
			if ( (cls.demoplayback || cls.demorecording) && (cls.forcetrack != -1) )
				BGM_PlayCDtrack ((byte)cls.forcetrack, true);
			else
				BGM_PlayCDtrack ((byte)cl.cdtrack, true);
			break;

		case svc_intermission:
			cl.intermission = 1;
			cl.completed_time = cl.time;
			vid.recalc_refdef = true;	// go to full screen
			V_RestoreAngles ();
			break;

		case svc_finale:
			cl.intermission = 2;
			cl.completed_time = cl.time;
			vid.recalc_refdef = true;	// go to full screen
			//johnfitz -- log centerprints to console
			CL_ParseCenterPrint (MSG_ReadString());
			//johnfitz
			V_RestoreAngles ();
			break;

		case svc_cutscene:
			cl.intermission = 3;
			cl.completed_time = cl.time;
			vid.recalc_refdef = true;	// go to full screen
			//johnfitz -- log centerprints to console
			CL_ParseCenterPrint (MSG_ReadString ());
			//johnfitz
			V_RestoreAngles ();
			break;

		case svc_sellscreen:
			Cmd_ExecuteString ("help", src_command);
			break;

		//johnfitz -- new svc types
		case svc_skybox:
			Sky_LoadSkyBox (MSG_ReadString());
			break;

		case svc_bf:
			Cmd_ExecuteString ("bf", src_command);
			break;

		case svc_fog:
			/* PEXT1_CHUNKEDDOWNLOADS aliases svc_download to svc_fog. */
			if (CL_Download_ShouldParseChunked())
				CL_Download_Chunked();
			else
				Fog_ParseServerMessage ();
			break;

		case svc_spawnbaseline2: //PROTOCOL_FITZQUAKE
			i = MSG_ReadShort ();
			// must use CL_EntityNum() to force cl.num_entities up
			CL_ParseBaseline (CL_EntityNum(i), 2);
			break;

		case svc_spawnstatic2: //PROTOCOL_FITZQUAKE
			CL_ParseStatic (2);
			break;

		case svc_spawnstaticsound2: //PROTOCOL_FITZQUAKE
			CL_ParseStaticSound (2);
			break;
		//johnfitz

		//spike -- for particles more than anything else
		case svcdp_precache:
			if (cl.protocol != PROTOCOL_VERSION_DP7 && !cl.protocol_pext2)
				Host_Error ("Received svcdp_precache but extension not active");
			CL_ParsePrecache();
			break;
#ifdef PSET_SCRIPT
		case svcdp_trailparticles:
			if (!cl.protocol_particles)
				CL_ForceProtocolParticles();
			CL_ParseParticles(-1);
			break;
		case svcdp_pointparticles:
			if (!cl.protocol_particles)
				CL_ForceProtocolParticles();
			CL_ParseParticles(0);
			break;
		case svcdp_pointparticles1:
			if (!cl.protocol_particles)
				CL_ForceProtocolParticles();
			CL_ParseParticles(1);
			break;
#endif

		//these two are used by nehahra. we ignore them, parsing only to avoid crashing.
		case svcdp_showpic:
			/*slotname = */MSG_ReadString();
			/*imagename = */MSG_ReadString();
			/*x = */MSG_ReadByte();	//FIXME: nehahra uses bytes, but DP uses shorts for other games. just use csqc instead.
			/*y = */MSG_ReadByte();
			Con_DPrintf("Ignoring svcdp_showpic\n");
			break;
		case svcdp_hidepic:
			/*slotname = */MSG_ReadString();
			Con_DPrintf("Ignoring svcdp_hidepic\n");
			break;

		case svcdp_effect:
			if (cl.protocol == PROTOCOL_VERSION_DP7 || (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
			{	//svcdp_effect (fte servers use dp's number for nq too)
				CL_ParseEffect(false);
			}
			else
			{	//2021 release: svc_achievement
				str = MSG_ReadString();
				Con_DPrintf("Ignoring svc_achievement (%s)\n", str);
			}
			break;
		case svcdp_effect2:	//these are kinda pointless when the particle system can do it
			if (cl.protocol != PROTOCOL_VERSION_DP7 && !(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
				Host_Error ("Received svcdp_effect2 but extension not active");
			CL_ParseEffect(true);
			break;
		case svcdp_csqcentities:	//FTE uses DP's svc number for nq, because compat (despite fte's svc being first). same payload either way.
			if (!(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS) && cl.protocol != PROTOCOL_VERSION_DP7)
				Host_Error ("Received svcdp_csqcentities but extension not active");
			PR_SwitchQCVM(&cl.qcvm);
			CLFTE_ParseCSQCEntitiesUpdate();
			PR_SwitchQCVM(NULL);
			break;
		case svcdp_spawnbaseline2:	//limited to a handful of extra properties.
			if (cl.protocol != PROTOCOL_VERSION_DP7)
				Host_Error ("Received svcdp_spawnbaseline2 but extension not active");
			i = MSG_ReadShort ();
			CL_ParseBaseline (CL_EntityNum(i), 7);
			break;
		case svcdp_spawnstaticsound2:	//many different ways to use 16bit sounds... no other advantage
			if (cl.protocol != PROTOCOL_VERSION_DP7)
				Host_Error ("Received svcdp_spawnstaticsound2 but extension not active");
			CL_ParseStaticSound (2);
			break;
		case svcdp_spawnstatic2:	//16bit model and frame. no alpha or anything fun.
			if (cl.protocol != PROTOCOL_VERSION_DP7)
				Host_Error ("Received svcdp_spawnstatic2 but extension not active");
			CL_ParseStatic (7);
			break;
		case svcdp_entities:
			if (cl.protocol != PROTOCOL_VERSION_DP7)
				Host_Error ("Received svcdp_entities but extension not active");
			CLDP_ParseEntitiesUpdate();
			break;

		case svcdp_downloaddata:
			if (allow_download.value >= 2) // woods #ftehack (3 also ignores gamedir mismatch)
			{
				if (cl.protocol != PROTOCOL_VERSION_DP7 && !cl.protocol_dpdownload && cl.protocol != 666) // woods, allow downloads on qecrx (nq physics, FTE server) -- hack
					Host_Error("Received svcdp_downloaddata but extension not active");
			}
			else
			{ 
				if (cl.protocol != PROTOCOL_VERSION_DP7 && !cl.protocol_dpdownload)
					Host_Error ("Received svcdp_downloaddata but extension not active");
			}
			CL_Download_Data();
			break;

		//spike -- new deltas (including new fields etc)
		//stats also changed, and are sent unreliably using the same ack mechanism (which means they're not blocked until the reliables are acked, preventing the need to spam them in every packet).
		case svcdp_updatestatbyte:
			if (!(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS) && cl.protocol != PROTOCOL_VERSION_DP7)
				Host_Error ("Received svcdp_updatestatbyte but extension not active");
			i = MSG_ReadByte ();
			CL_ParseStatInt(i, MSG_ReadByte());
			break;
		case svcfte_updatestatstring:
			if (!(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
				Host_Error ("Received svcfte_updatestatstring but extension not active");
			i = MSG_ReadByte ();
			CL_ParseStatString(i, MSG_ReadString());
			break;
		case svcfte_updatestatfloat:
			if (!(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
				Host_Error ("Received svcfte_updatestatfloat but extension not active");
			i = MSG_ReadByte ();
			CL_ParseStatFloat(i, MSG_ReadFloat());
			break;
		//static ents get all the new fields too, even if the client will probably ignore most of them, the option is at least there to fix it without updating protocols separately.
		case svcfte_spawnstatic2:
			if (!(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
				Host_Error ("Received svcfte_spawnstatic2 but extension not active");
			CL_ParseStatic (6);
			break;
		//baselines have all fields. hurrah for the same delta mechanism
		case svcfte_spawnbaseline2:
			if (!(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
				Host_Error ("Received svcfte_spawnbaseline2 but extension not active");
			i = MSG_ReadEntity (cl.protocol_pext2);
			// must use CL_EntityNum() to force cl.num_entities up
			CL_ParseBaseline (CL_EntityNum(i), 6);
			break;
		//ent updates replace svc_time too
		case svcfte_updateentities:
			if (!(cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
				Host_Error ("Received svcfte_updateentities but extension not active");
			CLFTE_ParseEntitiesUpdate();
			break;

		case svcfte_cgamepacket:
			if (!(cl.protocol_pext1 & PEXT1_CSQC))
				Host_Error ("Received svcfte_cgamepacket but extension not active");
			if (cl.qcvm.extfuncs.CSQC_Parse_Event)
			{
				PR_SwitchQCVM(&cl.qcvm);
				PR_CSQC_SyncGlobals();
				PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_Parse_Event);
				PR_SwitchQCVM(NULL);
			}
			else
				Host_Error ("CSQC_Parse_Event: Missing or incompatible CSQC\n");
			break;

		//voicechat, because we can. why reduce packet sizes if you're not going to use that extra space?!?
		case svcfte_voicechat:
			if (!(cl.protocol_pext2 & PEXT2_VOICECHAT))
				Host_Error ("Received svcfte_voicechat but extension not active");
			S_Voip_Parse();
			break;
		}

		lastcmd = cmd; //johnfitz
	}
}
