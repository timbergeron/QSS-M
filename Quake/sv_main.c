/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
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
// sv_main.c -- server main program

#include "quakedef.h"
#include "pmove.h"

server_t	sv;
server_static_t	svs;

static qboolean SV_ClassnameMatches(const edict_t *ent, const char *classname) // woods #spawn
{
	if (!ent || ent->free || !ent->v.classname)
		return false;

	return !strcmp(PR_GetString(ent->v.classname), classname);
}

static edict_t *SV_FindEdictByClassname(const char *classname) // woods #spawn
{
	int	entnum;

	for (entnum = 0; entnum < qcvm->num_edicts; ++entnum)
	{
		edict_t *ent = EDICT_NUM(entnum);

		if (SV_ClassnameMatches(ent, classname))
			return ent;
	}

	return NULL;
}

static void SV_EnsureSinglePlayerStart(void) // woods #spawn
{
	edict_t		*existing;
	edict_t		*source = NULL;
	edict_t		*start;
	dfunction_t	*func;
	vec3_t		origin = {0.f, 0.f, 0.f};
	vec3_t		angles = {0.f, 0.f, 0.f};
	const char	*source_name = "map origin";
	int		old_self;

	if (deathmatch.value > 0.f)
		return;

	existing = SV_FindEdictByClassname("info_player_start");
	if (existing)
		return;

	source = SV_FindEdictByClassname("info_player_coop");
	if (!source)
		source = SV_FindEdictByClassname("info_player_deathmatch");

	if (source)
	{
		VectorCopy(source->v.origin, origin);
		VectorCopy(source->v.angles, angles);
		source_name = PR_GetString(source->v.classname);
	}

	start = ED_Alloc();
	start->v.classname = PR_SetEngineString("info_player_start");
	PR_InvalidateFindCache (qcvm);
	VectorCopy(origin, start->v.origin);
	VectorCopy(angles, start->v.angles);

	func = ED_FindFunction("spawnfunc_info_player_start");
	if (!func)
		func = ED_FindFunction("info_player_start");

	if (func)
	{
		old_self = pr_global_struct->self;
		pr_global_struct->self = EDICT_TO_PROG(start);
		PR_ExecuteProgram(func - qcvm->functions);
		pr_global_struct->self = old_self;
	}

	if (source)
		Con_Warning("Map \"%s\" is missing info_player_start; using %s as fallback spawn point.\n", sv.name, source_name);
	else
		Con_Warning("Map \"%s\" is missing info_player_start; created fallback spawn point at origin.\n", sv.name);
}

static char	localmodels[MAX_MODELS][8];	// inline model names for precache
static qboolean sv_reclaiming_names;	// woods #dupnames - recursion guard

cvar_t	sv_defaultmap = {"sv_defaultmap","start", CVAR_ARCHIVE}; // woods #mapchangeprotect (R00k) 
cvar_t	sv_mapcrc = {"sv_mapcrc", "0", CVAR_ARCHIVE|CVAR_SERVERINFO}; // woods #mapcrc
cvar_t	sv_nopunchangle = {"sv_nopunchangle", "0"};
cvar_t	sv_smoothplatformlerps = {"sv_smoothplatformlerps", "1", CVAR_NONE};	// send monsters riding pushers at their next-think position (vkQuake)
// woods #observervis -- who gets what visibility (see SV_ClientFatPVS)
cvar_t	sv_observer_vis = {"sv_observer_vis", "1"};	// honour QC .viewpvsflags (0 = every client gets player visibility)
cvar_t	sv_external_vis_players = {"sv_external_vis_players", "2"};	// players use an external .vis: 0 never, 1 always, 2 except in deathmatch

int				sv_protocol = PROTOCOL_RMQ;//spike -- enough maps need this now that we can probably afford incompatibility with engines that still don't support 999 (vanilla was already broken) -- PROTOCOL_FITZQUAKE; //johnfitz
unsigned int	sv_protocol_pext1 = PEXT1_SUPPORTED_SERVER; //spike
unsigned int	sv_protocol_pext2 = PEXT2_SUPPORTED_SERVER; //spike

extern cvar_t nomonsters; // woods #nomonsters (ironwail)
extern cvar_t showflags; // woods #showflags

//============================================================================

void SV_CalcStats(client_t *client, int *statsi, float *statsf, const char **statss)
{
	size_t i;
	edict_t *ent = client->edict;
	const qboolean send_punchangle = !sv_nopunchangle.value;
	//FIXME: string stats!
	unsigned int items;
	eval_t *val = GetEdictFieldValue(ent, qcvm->extfields.items2);
	if (val)
		items = (unsigned)ent->v.items | ((unsigned)val->_float << 23);
	else
		items = (unsigned)ent->v.items | ((unsigned)pr_global_struct->serverflags << 28);

	memset(statsi, 0, sizeof(*statsi)*MAX_CL_STATS);
	memset(statsf, 0, sizeof(*statsf)*MAX_CL_STATS);
	memset(statss, 0, sizeof(*statss)*MAX_CL_STATS);
	statsf[STAT_HEALTH] = ent->v.health;
//	statsf[STAT_FRAGS] = ent->v.frags;	//obsolete
	statsi[STAT_WEAPON] = SV_ModelIndex(PR_GetString(ent->v.weaponmodel));
	if ((unsigned int)statsi[STAT_WEAPON] >= client->limit_models)
		statsi[STAT_WEAPON] = 0;
	statsf[STAT_AMMO] = ent->v.currentammo;
	statsf[STAT_ARMOR] = ent->v.armorvalue;
	statsf[STAT_WEAPONFRAME] = ent->v.weaponframe;
	statsf[STAT_SHELLS] = ent->v.ammo_shells;
	statsf[STAT_NAILS] = ent->v.ammo_nails;
	statsf[STAT_ROCKETS] = ent->v.ammo_rockets;
	statsf[STAT_CELLS] = ent->v.ammo_cells;
	statsf[STAT_ACTIVEWEAPON] = ent->v.weapon;	//sent in a way that does NOT depend upon the current mod...
//	statsf[STAT_TOTALSECRETS] = pr_global_struct->total_secrets;	//don't bother with these, the qc sends extra updates and we don't want to end up with a race condition.
//	statsf[STAT_TOTALMONSTERS] = pr_global_struct->total_monsters;
//	statsf[STAT_SECRETS] = pr_global_struct->found_secrets;
//	statsf[STAT_MONSTERS] = pr_global_struct->killed_monsters;
//	statsi[STAT_TIME] = sv.time*1000;					//in ms, this was a hack to work around vanilla QW clients not having any concept of serverside time.
//	statsi[STAT_MATCHSTARTTIME] = 0*1000;				//in ms, set by the mod to when the current match actually starts (so pregame stuff doesn't interfere with game clocks).
//	stats[STAT_VIEW2] = NUM_FOR_EDICT(PROG_TO_EDICT(ent->v.view2));
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.viewzoom)) && val->_float)
	{
		statsf[STAT_VIEWZOOM] = val->_float*255;
		if (statsf[STAT_VIEWZOOM] < 1)
			statsf[STAT_VIEWZOOM] = 1;
	}

	//FIXME: add support for clientstat/globalstat qc builtins.

	if (client->protocol_pext2 & PEXT2_PREDINFO)
	{	//predinfo also kills clc_clientdata
		statsi[STAT_ITEMS] = (int)items;
		statsf[STAT_VIEWHEIGHT] = ent->v.view_ofs[2];
		statsf[STAT_IDEALPITCH] = ent->v.idealpitch;
		if (send_punchangle)
		{
			statsf[STAT_PUNCHANGLE_X] = ent->v.punchangle[0];
			statsf[STAT_PUNCHANGLE_Y] = ent->v.punchangle[1];
			statsf[STAT_PUNCHANGLE_Z] = ent->v.punchangle[2];
		}
	}

	if (client->protocol_pext2 & PEXT2_PREDINFO)
	{	//prediction needs some info on the server's rules
		PMSV_SetMoveStats(ent, statsf, statsi);
	}


	for (i = 0; i < sv.numcustomstats; i++)
	{
		eval_t *eval = sv.customstats[i].ptr;
		if (!eval)
			eval = GetEdictFieldValue(ent, sv.customstats[i].fld);

		switch(sv.customstats[i].type)
		{
		case ev_ext_integer:
			statsi[sv.customstats[i].idx] = eval->_int;
			break;
		case ev_ext_uint32:
			statsi[sv.customstats[i].idx] = eval->_uint32;
			break;
		case ev_ext_sint64:
			statsi[sv.customstats[i].idx+0] = eval->_sint64;
			statsi[sv.customstats[i].idx+1] = eval->_sint64>>32;
			break;
		case ev_ext_uint64:
			statsi[sv.customstats[i].idx+0] = eval->_uint64;
			statsi[sv.customstats[i].idx+1] = eval->_uint64>>32;
			break;
		case ev_ext_double:
			statsf[sv.customstats[i].idx] = eval->_double;	//FIXME: precision loss
			break;
		case ev_entity:
			statsi[sv.customstats[i].idx] = NUM_FOR_EDICT(PROG_TO_EDICT(eval->edict));
			break;
		case ev_float:
			statsf[sv.customstats[i].idx] = eval->_float;
			break;
		case ev_vector:
			statsf[sv.customstats[i].idx+0] = eval->vector[0];
			statsf[sv.customstats[i].idx+1] = eval->vector[1];
			statsf[sv.customstats[i].idx+2] = eval->vector[2];
			break;
		case ev_string:		//not supported in this build... send with svcfte_updatestatstring on change, which is annoying.
			statss[sv.customstats[i].idx] = PR_GetString(eval->string);
			break;
		case ev_void:		//nothing...
		case ev_field:		//panic! everyone panic!
		case ev_function:	//doesn't make much sense
		case ev_pointer:	//doesn't make sense
		default:
			break;
		}
	}
}


/*server-side-only flags that re-use encoding bits*/
#define UF_REMOVE		UF_16BIT	/*says we removed the entity in this frame*/
#define UF_MOVETYPE		UF_EFFECTS2	/*this flag isn't present in the header itself*/
#define UF_RESET2		UF_EXTEND1	/*so new ents are reset multiple times to avoid weird baselines*/
//#define UF_UNUSED		UF_EXTEND2	/**/
#define UF_WEAPONFRAME_OLD	UF_EXTEND2
#define UF_VIEWANGLES	UF_EXTEND3	/**/



static unsigned int SVFTE_DeltaPredCalcBits(entity_state_t *from, entity_state_t *to)
{
	unsigned int bits = 0;
	if (from && from->pmovetype != to->pmovetype)
		bits |= UFP_MOVETYPE;

//	if (to->movement[0])
//		bits |= UFP_FORWARD;
//	if (to->movement[1])
//		bits |= UFP_SIDE;
//	if (to->movement[2])
//		bits |= UFP_UP;
	if (to->velocity[0])
		bits |= UFP_VELOCITYXY;
	if (to->velocity[1])
		bits |= UFP_VELOCITYXY;
	if (to->velocity[2])
		bits |= UFP_VELOCITYZ;
//	if (to->msec)
//		bits |= UFP_MSEC;

	return bits;
}

static unsigned int MSGFTE_DeltaCalcBits(entity_state_t *from, entity_state_t *to)
{
	unsigned int bits = 0;

	if (from->pmovetype != to->pmovetype)
		bits |= UF_PREDINFO|UF_MOVETYPE;
/*	if (from->weaponframe != to->weaponframe)
		bits |= UF_PREDINFO|UF_WEAPONFRAME_OLD;
*///	if (to->pmovetype)	//we don't support prediction, but we still need to network the player's velocity for bob etc.
	{
		if (SVFTE_DeltaPredCalcBits(from, to))
			bits |= UF_PREDINFO;

		//moving players get extra data forced upon them which is not deltatracked
		if ((bits & UF_PREDINFO) && (from->velocity[0] || from->velocity[1] || from->velocity[2]))
		{
			//if we've got player movement then write the origin anyway, to cover packetloss
			bits |= UF_ORIGINXY | UF_ORIGINZ;
			//and force angles too, if its not us
//			if (host_client != svs.clients + to->number-1)
//				bits |= UF_ANGLESXZ | UF_ANGLESY;
		}
	}




	if (to->origin[0] != from->origin[0])
		bits |= UF_ORIGINXY;
	if (to->origin[1] != from->origin[1])
		bits |= UF_ORIGINXY;
	if (to->origin[2] != from->origin[2])
		bits |= UF_ORIGINZ;

	if (to->angles[0] != from->angles[0])
		bits |= UF_ANGLESXZ;
	if (to->angles[1] != from->angles[1])
		bits |= UF_ANGLESY;
	if (to->angles[2] != from->angles[2])
		bits |= UF_ANGLESXZ;


	if (to->modelindex != from->modelindex)
		bits |= UF_MODEL;
	if (to->frame != from->frame)
		bits |= UF_FRAME;
	if (to->skin != from->skin)
		bits |= UF_SKIN;
	if (to->colormap != from->colormap)
		bits |= UF_COLORMAP;
	if (to->effects != from->effects)
		bits |= UF_EFFECTS;
	if (to->eflags != from->eflags)
		bits |= UF_FLAGS;
	if (to->solidsize != from->solidsize)
		bits |= UF_SOLID;

	if (to->scale != from->scale)
		bits |= UF_SCALE;
	if (to->alpha != from->alpha)
		bits |= UF_ALPHA;
	if (to->fatness != from->fatness)
		bits |= UF_FATNESS;

	if (to->drawflags != from->drawflags || to->abslight != from->abslight)
		bits |= UF_DRAWFLAGS;

//	if (to->bonecount != from->bonecount || (to->bonecount && memcmp(frombonedata+from->boneoffset, tobonedata+to->boneoffset, to->bonecount*sizeof(short)*7)))
//		bits |= UF_BONEDATA;
//	if (!to->bonecount && (to->basebone != from->basebone || to->baseframe != from->baseframe))
//		bits |= UF_BONEDATA;

	if (to->colormod[0]!=from->colormod[0]||to->colormod[1]!=from->colormod[1]||to->colormod[2]!=from->colormod[2])
		bits |= UF_COLORMOD;

	if (to->glowsize != from->glowsize || to->glowcolour != from->glowcolour ||
		memcmp(to->glowmod, from->glowmod, sizeof(to->glowmod)))
		bits |= UF_GLOW;

	if (to->tagentity != from->tagentity || to->tagindex != from->tagindex)
		bits |= UF_TAGINFO;

	if (memcmp(to->light, from->light, sizeof(to->light)) ||
		to->lightstyle != from->lightstyle || to->lightpflags != from->lightpflags)
		bits |= UF_LIGHT;

	if (to->traileffectnum != from->traileffectnum || to->emiteffectnum != from->emiteffectnum)
		bits |= UF_TRAILEFFECT;

	if (to->modelindex2 != from->modelindex2)
		bits |= UF_MODELINDEX2;

	if (to->gravitydir[0] != from->gravitydir[0] || to->gravitydir[1] != from->gravitydir[1])
		bits |= UF_GRAVITYDIR;

	return bits;
}

static void MSG_WriteSize16 (sizebuf_t *sb, int sz)
{
	if (sz == ES_SOLID_BSP)
		MSG_WriteShort(sb, ES_SOLID_BSP);
	else if (sz)
	{
		//decode the 32bit version and recode it.
		int x = sz & 255;
		int zd = (sz >> 8) & 255;
		int zu = ((sz >> 16) & 65535) - 32768;
		MSG_WriteShort(sb,
			((x>>3)<<0) |
			((zd>>3)<<5) |
			(((zu+32)>>3)<<10));
	}
	else
		MSG_WriteShort(sb, 0);
}
static void MSGFTE_WriteEntityUpdate(unsigned int bits, entity_state_t *state, sizebuf_t *msg, unsigned int pext2, unsigned int protocolflags)
{
	unsigned int predbits = 0;
	if (bits & UF_MOVETYPE)
	{
		bits &= ~UF_MOVETYPE;
		predbits |= UFP_MOVETYPE;
	}
	if (pext2 & PEXT2_PREDINFO)
	{
		if (bits & UF_VIEWANGLES)
		{
			bits &= ~UF_VIEWANGLES;
			bits |= UF_PREDINFO;
			predbits |= UFP_VIEWANGLE;
		}
	}
	else
	{
		if (bits & UF_VIEWANGLES)
		{
			bits &= ~UF_VIEWANGLES;
			bits |= UF_PREDINFO;
		}
		if (bits & UF_WEAPONFRAME_OLD)
		{
			bits &= ~UF_WEAPONFRAME_OLD;
			predbits |= UFP_WEAPONFRAME_OLD;
		}
	}

	if (!(pext2 & PEXT2_NEWSIZEENCODING))	//was added at the same time
		bits &= ~UF_BONEDATA;

	/*check if we need more precision for some things*/
	if ((bits & UF_MODEL) && state->modelindex > 255)
		bits |= UF_16BIT;
//	if ((bits & UF_SKIN) && state->skin > 255)
//		bits |= UF_16BIT;
	if (((bits & UF_FRAME) && state->frame > 255) ||
		((bits & UF_MODELINDEX2) && state->modelindex2 > 255))
		bits |= UF_16BIT;

	/*convert effects bits to higher lengths if needed*/
	if (bits & UF_EFFECTS)
	{
		if (state->effects & 0xffff0000) /*both*/
			bits |= UF_EFFECTS | UF_EFFECTS2;
		else if (state->effects & 0x0000ff00) /*2 only*/
			bits = (bits & ~UF_EFFECTS) | UF_EFFECTS2;
	}
	if (bits & 0xff000000)
		bits |= UF_EXTEND3;
	if (bits & 0x00ff0000)
		bits |= UF_EXTEND2;
	if (bits & 0x0000ff00)
		bits |= UF_EXTEND1;

	MSG_WriteByte(msg, (bits>>0) & 0xff);
	if (bits & UF_EXTEND1)
		MSG_WriteByte(msg, (bits>>8) & 0xff);
	if (bits & UF_EXTEND2)
		MSG_WriteByte(msg, (bits>>16) & 0xff);
	if (bits & UF_EXTEND3)
		MSG_WriteByte(msg, (bits>>24) & 0xff);

	if (bits & UF_FRAME)
	{
		if (bits & UF_16BIT)
			MSG_WriteShort(msg, state->frame);
		else
			MSG_WriteByte(msg, state->frame);
	}
	if (bits & UF_ORIGINXY)
	{
		MSG_WriteCoord(msg, state->origin[0], protocolflags);
		MSG_WriteCoord(msg, state->origin[1], protocolflags);
	}
	if (bits & UF_ORIGINZ)
		MSG_WriteCoord(msg, state->origin[2], protocolflags);

	if ((bits & UF_PREDINFO) && !(pext2 & PEXT2_PREDINFO))
	{	/*if we have pred info, (always) use more precise angles*/
		if (bits & UF_ANGLESXZ)
		{
			MSG_WriteAngle16(msg, state->angles[0], protocolflags);
			MSG_WriteAngle16(msg, state->angles[2], protocolflags);
		}
		if (bits & UF_ANGLESY)
			MSG_WriteAngle16(msg, state->angles[1], protocolflags);
	}
	else
	{
		if (bits & UF_ANGLESXZ)
		{
			MSG_WriteAngle(msg, state->angles[0], protocolflags);
			MSG_WriteAngle(msg, state->angles[2], protocolflags);
		}
		if (bits & UF_ANGLESY)
			MSG_WriteAngle(msg, state->angles[1], protocolflags);
	}

	if ((bits & (UF_EFFECTS|UF_EFFECTS2)) == (UF_EFFECTS|UF_EFFECTS2))
		MSG_WriteLong(msg, state->effects);
	else if (bits & UF_EFFECTS2)
		MSG_WriteShort(msg, state->effects);
	else if (bits & UF_EFFECTS)
		MSG_WriteByte(msg, state->effects);

	if (bits & UF_PREDINFO)
	{
		/*movetype is set above somewhere*/
		predbits |= SVFTE_DeltaPredCalcBits(NULL, state);

		MSG_WriteByte(msg, predbits);
/*
		if (predbits & UFP_FORWARD)
			MSG_WriteShort(msg, state->movement[0]);
		if (predbits & UFP_SIDE)
			MSG_WriteShort(msg, state->movement[1]);
		if (predbits & UFP_UP)
			MSG_WriteShort(msg, state->movement[2]);
*/		if (predbits & UFP_MOVETYPE)
			MSG_WriteByte(msg, state->pmovetype);
		if (predbits & UFP_VELOCITYXY)
		{
			MSG_WriteShort(msg, state->velocity[0]);
			MSG_WriteShort(msg, state->velocity[1]);
		}
		if (predbits & UFP_VELOCITYZ)
			MSG_WriteShort(msg, state->velocity[2]);
/*		if (predbits & UFP_MSEC)
			MSG_WriteByte(msg, state->msec);
		if (pext2 & PEXT2_PREDINFO)
		{
			if (predbits & UFP_VIEWANGLE)
			{	//if we have pred info, use more precise angles
				if (bits & UF_ANGLESXZ)
				{
					MSG_WriteShort(msg, state->vangle[0]);
					MSG_WriteShort(msg, state->vangle[2]);
				}
				if (bits & UF_ANGLESY)
					MSG_WriteShort(msg, state->vangle[1]);
			}
		}
		else
		{
			if (predbits & UFP_WEAPONFRAME_OLD)
			{
				if (state->weaponframe > 127)
				{
					MSG_WriteByte(msg, 128 | (state->weaponframe & 127));
					MSG_WriteByte(msg, state->weaponframe>>7);
				}
				else
					MSG_WriteByte(msg, state->weaponframe);
			}
		}
*/
	}

	if (bits & UF_MODEL)
	{
		if (bits & UF_16BIT)
			MSG_WriteShort(msg, state->modelindex);
		else
			MSG_WriteByte(msg, state->modelindex);
	}
	if (bits & UF_SKIN)
	{
		if (bits & UF_16BIT)
			MSG_WriteShort(msg, state->skin);
		else
			MSG_WriteByte(msg, state->skin);
	}
	if (bits & UF_COLORMAP)
		MSG_WriteByte(msg, state->colormap & 0xff);

	if (bits & UF_SOLID)
	{
		if (pext2 & PEXT2_NEWSIZEENCODING)
		{
			if (!state->solidsize)
				MSG_WriteByte(msg, 0);
			else if (state->solidsize == ES_SOLID_BSP)
				MSG_WriteByte(msg, 1);
			else if (state->solidsize == ES_SOLID_HULL1)
				MSG_WriteByte(msg, 2);
			else if (state->solidsize == ES_SOLID_HULL2)
				MSG_WriteByte(msg, 3);
			else if (!ES_SOLID_HAS_EXTRA_BITS(state->solidsize))
			{
				MSG_WriteByte(msg, 16);
				MSG_WriteSize16(msg, state->solidsize);
			}
			else
			{
				MSG_WriteByte(msg, 32);
				MSG_WriteLong(msg, state->solidsize);
			}
		}
		else
			MSG_WriteSize16(msg, state->solidsize);
	}

	if (bits & UF_FLAGS)
		MSG_WriteByte(msg, state->eflags);

	if (bits & UF_ALPHA)
		MSG_WriteByte(msg, (state->alpha-1)&0xff);
	if (bits & UF_SCALE)
		MSG_WriteByte(msg, state->scale);
/*	if (bits & UF_BONEDATA)
	{
		short *bonedata;
		int i;
		byte bfl = 0;
		if (state->bonecount && boneptr)
			bfl |= 0x80;
		if (state->basebone || state->baseframe)
			bfl |= 0x40;
		MSG_WriteByte(msg, bfl);
		if (bfl & 0x80)
		{
			//this is NOT finalized
			MSG_WriteByte(msg, state->bonecount);
			bonedata = (short*)(boneptr + state->boneoffset);
			for (i = 0; i < state->bonecount*7; i++)
				MSG_WriteShort(msg, bonedata[i]);
		}
		if (bfl & 0x40)
		{
			MSG_WriteByte(msg, state->basebone);
			MSG_WriteShort(msg, state->baseframe);
		}
	}
*/	if (bits & UF_DRAWFLAGS)
	{
		MSG_WriteByte(msg, state->drawflags);
		if ((state->drawflags & MLS_MASK) >= MLS_ADDLIGHT)
			MSG_WriteByte(msg, state->abslight);
	}
	if (bits & UF_TAGINFO)
	{
		MSG_WriteEntity(msg, state->tagentity, pext2);
		MSG_WriteByte(msg, state->tagindex);
	}
	if (bits & UF_LIGHT)
	{
		MSG_WriteShort (msg, state->light[0]);
		MSG_WriteShort (msg, state->light[1]);
		MSG_WriteShort (msg, state->light[2]);
		MSG_WriteShort (msg, state->light[3]);
		MSG_WriteByte (msg, state->lightstyle);
		MSG_WriteByte (msg, state->lightpflags);
	}
	if (bits & UF_TRAILEFFECT)
	{
		if (state->emiteffectnum)
		{	//3 spare bits. so that's nice (this is guarenteed to be 14 bits max due to precaches using the upper two bits).
			MSG_WriteShort(msg, (state->traileffectnum&0x3fff)|0x8000);
			MSG_WriteShort(msg, state->emiteffectnum&0x3fff);
		}
		else
			MSG_WriteShort(msg, state->traileffectnum&0x3fff);
	}

	if (bits & UF_COLORMOD)
	{
		MSG_WriteByte(msg, state->colormod[0]);
		MSG_WriteByte(msg, state->colormod[1]);
		MSG_WriteByte(msg, state->colormod[2]);
	}
	if (bits & UF_GLOW)
	{
		MSG_WriteByte(msg, state->glowsize);
		MSG_WriteByte(msg, state->glowcolour);
		MSG_WriteByte(msg, state->glowmod[0]);
		MSG_WriteByte(msg, state->glowmod[1]);
		MSG_WriteByte(msg, state->glowmod[2]);
	}
	if (bits & UF_FATNESS)
		MSG_WriteChar(msg, state->fatness);
	if (bits & UF_MODELINDEX2)
	{
		if (bits & UF_16BIT)
			MSG_WriteShort(msg, state->modelindex2);
		else
			MSG_WriteByte(msg, state->modelindex2);
	}

	if (bits & UF_GRAVITYDIR)
	{
		MSG_WriteByte(msg, state->gravitydir[0]);
		MSG_WriteByte(msg, state->gravitydir[1]);
	}
}

static struct entity_num_state_s *snapshot_entstate;
static size_t snapshot_numents;
static size_t snapshot_maxents;

void SVFTE_DestroyFrames(client_t *client)
{
	int i;
	for (i = 0; i < MAX_CL_STATS; i++)
	{
		if (!client->oldstats_s[i])
			continue;
		free(client->oldstats_s[i]);
		client->oldstats_s[i] = 0;
	}
	if (client->previousentities)
		free(client->previousentities);
	client->previousentities = NULL;
	client->numpreviousentities = 0;
	client->maxpreviousentities = 0;


	if (client->pendingentities_bits)
		free(client->pendingentities_bits);
	client->pendingentities_bits = NULL;
	client->numpendingentities = 0;

	if (client->pendingcsqcentities_bits)
		free(client->pendingcsqcentities_bits);
	client->pendingcsqcentities_bits = NULL;
	client->numpendingcsqcentities = 0;

	while(client->numframes > 0)
	{
		client->numframes--;
		free(client->frames[client->numframes].ents);
		free(client->frames[client->numframes].laggedplayers);
	}
	if (client->frames)
		free(client->frames);
	client->frames = NULL;
	free(client->laggedents);
	client->laggedents = NULL;
	client->numlaggedents = 0;
	client->maxlaggedents = 0;

	client->lastacksequence = 0;
}
static void SVFTE_SetupFrames(client_t *client)
{
	size_t fr;
	SVFTE_DestroyFrames(client);

	//the client will clear out their stats on receipt of the svc_serverinfo packet.
	//we won't send any reliables until they receive it
	//so it should be enough to just clear these here, and they'll get their new stats with the first entity update once they're spawned
	memset(client->oldstats_i, 0, sizeof(client->oldstats_i));
	memset(client->oldstats_f, 0, sizeof(client->oldstats_f));
	client->lastmovemessage = 0;	//it'll clear this too

	if (!client->protocol_pext2)
		return;

	client->numframes = 64;	//must be power-of-two
	client->frames = malloc(sizeof(*client->frames) * client->numframes);
	if (!client->frames)
		Sys_Error ("SVFTE_SetupFrames: out of memory (%u frames)", (unsigned int)client->numframes);
	client->lastacksequence = (int)0x80000000;
	memset(client->frames, 0, sizeof(*client->frames) * client->numframes);
	for (fr = 0; fr < client->numframes; fr++)
		client->frames[fr].sequence = client->lastacksequence;

	client->numpendingentities = qcvm->num_edicts;
	client->pendingentities_bits = calloc(client->numpendingentities, sizeof(*client->pendingentities_bits));
	if (!client->pendingentities_bits)
		Sys_Error ("SVFTE_SetupFrames: out of memory (%u pending entities)", (unsigned int)client->numpendingentities);

	client->pendingentities_bits[0] = UF_REMOVE;


	client->numpendingcsqcentities = qcvm->num_edicts;
	client->pendingcsqcentities_bits = calloc(client->numpendingcsqcentities, sizeof(*client->pendingcsqcentities_bits));
	if (!client->pendingcsqcentities_bits)
		Sys_Error ("SVFTE_SetupFrames: out of memory (%u pending CSQC entities)", (unsigned int)client->numpendingcsqcentities);
}
static void SVFTE_DroppedFrame(client_t *client, int sequence)
{
	int i;
	struct deltaframe_s *frame = &client->frames[sequence&(client->numframes-1)];
	if (frame->sequence != sequence)
		return;	//this frame was stale... client is running too far behind. we'll probably be spamming resends as a result.
	frame->sequence = -1;
	//flag their stats for resend
	for (i = 0; i < MAX_CL_STATS/32; i++)
	{
		client->resendstatsnum[i] |= frame->resendstatsnum[i];
		client->resendstatsstr[i] |= frame->resendstatsstr[i];
	}
	//flag their various entities as needing a resend too.
	for (i = 0; i < frame->numents; i++)
	{
		if (frame->ents[i].ebits)
			client->pendingentities_bits[frame->ents[i].num] |= frame->ents[i].ebits;
		if (frame->ents[i].csqcbits)
			client->pendingcsqcentities_bits[frame->ents[i].num] |= frame->ents[i].csqcbits;
	}
}
float SV_AntilagMaxRewind(void)
{	// Fail closed and keep the operator ceiling inside the hard storage limit.
	if (!isfinite(sv_antilag_maxrewind.value))
		return 0.0f;
	return CLAMP(0.0f, sv_antilag_maxrewind.value, (float)SV_ANTILAG_MAX_HISTORY);
}

float SV_AntilagFrac(void)
{
	if (!isfinite(sv_antilag_frac.value))
		return 0.0f;
	return CLAMP(0.0f, sv_antilag_frac.value, 1.0f);
}

void SV_AntilagInvalidatePlayer(edict_t *ent)
{
	client_t *client;
	int entnum;

	if (qcvm != &sv.qcvm || !ent)
		return;
	entnum = NUM_FOR_EDICT(ent);
	if (entnum <= 0 || entnum > svs.maxclients)
		return;
	client = &svs.clients[entnum - 1];
	if (client->edict != ent)
		return;
	if (++client->antilag_epoch == 0)
		client->antilag_epoch = 1;
}

void SV_AntilagTrackPlayerLifetimes(void)
{
	client_t *client;
	qboolean alive;
	int i;

	for (i = 0, client = svs.clients; i < svs.maxclients; i++, client++)
	{
		alive = client->active && client->spawned && client->edict &&
			!client->edict->free && client->edict->v.health > 0.0f &&
			(int)client->edict->v.deadflag == DEAD_NO;
		if (alive == client->antilag_alive)
			continue;
		client->antilag_alive = alive;
		if (++client->antilag_epoch == 0)
			client->antilag_epoch = 1;
	}
}

static void SVFTE_ClearLaggedEnts(client_t *client)
{
	if (client->laggedents && client->numlaggedents)
		memset(client->laggedents, 0,
			client->numlaggedents * sizeof(*client->laggedents));
}

static void SVFTE_EnsureLaggedEnts(client_t *client)
{
	size_t count = (size_t)svs.maxclients;

	if (client->maxlaggedents < count)
	{
		laggedentinfo_t *newlaggedents = realloc(client->laggedents,
			count * sizeof(*client->laggedents));
		if (!newlaggedents)
			Sys_Error("SVFTE_EnsureLaggedEnts: out of memory (%u players)",
				(unsigned int)count);
		memset(newlaggedents + client->maxlaggedents, 0,
			(count - client->maxlaggedents) * sizeof(*newlaggedents));
		client->laggedents = newlaggedents;
		client->maxlaggedents = count;
	}
	client->numlaggedents = count;
}

static void SVFTE_PruneLaggedEnts(client_t *client, double now)
{
	size_t i;

	for (i = 0; i < client->numlaggedents; i++)
	{
		laggedentinfo_t *info = &client->laggedents[i];
		double age;

		if (!info->present)
			continue;
		age = now - info->sampletime;
		if (!isfinite(info->sampletime) || !isfinite(age) || age < 0.0 ||
			age > SV_ANTILAG_MAX_HISTORY)
			memset(info, 0, sizeof(*info));
	}
}

void SVFTE_Ack(client_t *client, int sequence)
{	//any gaps in the sequence need to considered dropped
	struct deltaframe_s *frame;
	qboolean advanced;
	int dropseq = client->lastacksequence+1;
	if (!client->numframes)
		return;	//client shouldn't be using this.
	if (sequence == -1)
		client->pendingentities_bits[0] |= UF_REMOVE;	//client wants a full resend. which might happen from it just starting to record a demo, saving it from writing all the deltas out.
	if (sequence < client->lastacksequence)
	{
//		else Con_SafePrintf("dupe or stale ack (%s, %i->%i)\n", client->name, client->lastacksequence, sequence);
		return;	//panic
	}
	advanced = sequence > client->lastacksequence;
	
	if ((unsigned)(dropseq-sequence) >= client->numframes)
		dropseq = sequence - client->numframes;
	while(dropseq < sequence)
		SVFTE_DroppedFrame(client, dropseq++);
	client->lastacksequence = sequence;

	frame = &client->frames[sequence&(client->numframes-1)];
	if (frame->sequence == sequence)
	{
		size_t i;
		float maxrewind = SV_AntilagMaxRewind();
		double historyage = qcvm->time - frame->laggedtime;

		client->ping_times[client->num_pings%NUM_PING_TIMES] = qcvm->time - frame->timestamp;
		client->num_pings++;
		SV_MinPing_Update (client, qcvm->time - frame->timestamp);

		if (sv_antilag.value > 0 && maxrewind > 0.0f)
		{
			SVFTE_EnsureLaggedEnts(client);
			SVFTE_PruneLaggedEnts(client, qcvm->time);

			for (i = 0; i < frame->numlaggedplayers; i++)
			{
				laggedentinfo_t *src = &frame->laggedplayers[i];
				laggedentinfo_t *dst;

				if (!src->entnum || src->entnum > (unsigned int)svs.maxclients)
					continue;
				dst = &client->laggedents[src->entnum - 1];
				memset(dst, 0, sizeof(*dst));
				if (!src->present || !isfinite(historyage) || historyage < 0.0 ||
					historyage > SV_ANTILAG_MAX_HISTORY)
					continue;
				*dst = *src;
				dst->sampletime = frame->laggedtime;
			}
		}
		else
			SVFTE_ClearLaggedEnts(client);

		frame->sequence = -1;
	}
	else if (advanced || sv_antilag.value <= 0)
		SVFTE_ClearLaggedEnts(client);
}
static void SVFTE_WriteStats(client_t *client, sizebuf_t *msg)
{
	int statsi[MAX_CL_STATS];
	float statsf[MAX_CL_STATS];
	const char *statss[MAX_CL_STATS];
	int i;
	struct deltaframe_s *frame;
	int sequence = NET_QSocketGetSequenceOut(client->netconnection);
	int maxstats;

	if (client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
		maxstats = MAX_CL_STATS;
	else
		maxstats = 32;

	frame = &client->frames[sequence&(client->numframes-1)];

	if (frame->sequence == sequence-(int)client->numframes)	//client is getting behind... this may get really spammy, lets hope it clears up at some point
		SVFTE_DroppedFrame(client, frame->sequence);

	//figure out the current values in a nice easy way (yay for copying to make arrays easier!)
	SV_CalcStats(client, statsi, statsf, statss);

	for (i = 0; i < maxstats; i++)
	{
		//small cleanup
		if (!statsi[i])
			statsi[i] =	statsf[i];
		else
			statsf[i] =	0;//statsi[i];

		//if it changed flag for sending
		if (statsi[i] != client->oldstats_i[i] || statsf[i] != client->oldstats_f[i])
		{
			client->oldstats_i[i] = statsi[i];
			client->oldstats_f[i] = statsf[i];
			client->resendstatsnum[i/32] |= 1u<<(i&31);
		}

		if (statss[i] || client->oldstats_s[i])
		{
			const char *os = client->oldstats_s[i];
			const char *ns = statss[i];
			if (!ns)	ns="";
			if (!os)	os="";
			if (strcmp(os,ns))
			{
				client->resendstatsstr[i/32] |= 1u<<(i&31);
				free(client->oldstats_s[i]);
				client->oldstats_s[i] = strdup(ns);
			}
		}

		//if its flagged then unflag it, log it, and send it
		if (client->resendstatsnum[i/32] & (1u<<(i&31)))
		{
			client->resendstatsnum[i/32] &= ~(1u<<(i&31));
			frame->resendstatsnum[i/32] |= 1u<<(i&31);

			if ((double)statsi[i] != statsf[i] && statsf[i])
			{	//didn't round nicely, so send as a float
				MSG_WriteByte(msg, svcfte_updatestatfloat);
				MSG_WriteByte(msg, i);
				MSG_WriteFloat(msg, statsf[i]);
			}
			else
			{
				if (statsi[i] < 0 || statsi[i] > 255)
				{	//needs to be big
					MSG_WriteByte(msg, svc_updatestat);
					MSG_WriteByte(msg, i);
					MSG_WriteLong(msg, statsi[i]);
				}
				else
				{	//can be fairly small
					MSG_WriteByte(msg, svcdp_updatestatbyte);
					MSG_WriteByte(msg, i);
					MSG_WriteByte(msg, statsi[i]);
				}
			}
		}
		//if its flagged then unflag it, log it, and send it
		if (client->resendstatsstr[i/32] & (1u<<(i&31)))
		{
			client->resendstatsstr[i/32] &= ~(1u<<(i&31));
			frame->resendstatsstr[i/32] |= 1u<<(i&31);

			MSG_WriteByte(msg, svcfte_updatestatstring);
			MSG_WriteByte(msg, i);
			if (statss[i])
				MSG_WriteString(msg, statss[i]);
			else
				MSG_WriteString(msg, NULL);
		}
	}
}
static void SVFTE_CalcEntityDeltas(client_t *client)
{
	struct entity_num_state_s *olds, *news, *oldstop, *newstop;

	if ((int)client->numpendingentities < qcvm->num_edicts)
	{
		int newmax = qcvm->num_edicts+64;
		unsigned int *newbits = realloc(client->pendingentities_bits, sizeof(*client->pendingentities_bits) * newmax);
		if (!newbits)
			Sys_Error ("SVFTE_CalcEntityDeltas: out of memory (%d pending entities)", newmax);
		client->pendingentities_bits = newbits;
		memset(client->pendingentities_bits+client->numpendingentities, 0, sizeof(*client->pendingentities_bits)*(newmax-client->numpendingentities));
		client->numpendingentities = newmax;
	}

	//if we're clearing the list and starting from scratch, just wipe all lingering state
	if (client->pendingentities_bits[0] & UF_REMOVE)
	{
		client->numpreviousentities = 0;
		client->pendingentities_bits[0] = UF_REMOVE;
	}

	news = snapshot_entstate;
	newstop = news + snapshot_numents;
	olds = client->previousentities;
	oldstop = olds+client->numpreviousentities;

	//we have two sets of entity state, pvs culled etc already.
	//figure out which flags changed,
	for (;;)
	{
		if (olds==oldstop && news==newstop)
			break;
		if (news==newstop || (olds!=oldstop && olds->num < news->num))
		{
			//old ent is no longer visible, so flag for removal.
			client->pendingentities_bits[olds->num] = UF_REMOVE;
			olds++;
		}
		else if (olds==oldstop || (news!=newstop && news->num < olds->num))
		{
			//new ent is new this frame, so reset everything.
			client->pendingentities_bits[news->num] = UF_RESET;
			//don't need to calc the other bits here, resets are enough
			news++;
		}
		else
		{	//simple entity delta
			//its flagged for removing, that's weird... must be some killer packetloss. turn that back into a reset or something
			if (client->pendingentities_bits[news->num] & UF_REMOVE)
				client->pendingentities_bits[news->num] = (client->pendingentities_bits[news->num] & ~UF_REMOVE) | UF_RESET2;
			client->pendingentities_bits[news->num] |= MSGFTE_DeltaCalcBits(&olds->state, &news->state);
			news++;
			olds++;
		}
	}

	//now we know what flags to apply, the client needs a copy of that state for the next frame too.
	//outgoing data can just read off these states too, instead of needing to hit the edicts memory (which may be spread over multiple allocations, yay cache).
	//to avoid a potentially large memcopy, I'm just going to swap these buffers. 
	olds = client->previousentities;
	oldstop = olds + client->maxpreviousentities;

	client->previousentities = snapshot_entstate;
	client->numpreviousentities = snapshot_numents;
	client->maxpreviousentities = snapshot_maxents;

	snapshot_entstate = olds;
	snapshot_numents = 0;
	snapshot_maxents = oldstop-olds;
}

static void SVFTE_BeginLaggedPlayers(struct deltaframe_s *frame)
{
	frame->numlaggedplayers = 0;
	frame->laggedtime = qcvm->time;
}

static void SVFTE_RecordLaggedPlayer(struct deltaframe_s *frame, unsigned int entnum,
	const struct entity_num_state_s *state)
{
	laggedentinfo_t *info;
	client_t *player;
	edict_t *ent;
	size_t newmax;

	if (sv_antilag.value <= 0 || !entnum || entnum > (unsigned int)svs.maxclients)
		return;
	if (frame->numlaggedplayers == frame->maxlaggedplayers)
	{
		newmax = frame->maxlaggedplayers ? frame->maxlaggedplayers * 2 : 4;
		info = realloc(frame->laggedplayers, newmax * sizeof(*frame->laggedplayers));
		if (!info)
			Sys_Error("SVFTE_RecordLaggedPlayer: out of memory (%u updates)",
				(unsigned int)newmax);
		frame->laggedplayers = info;
		frame->maxlaggedplayers = newmax;
	}

	info = &frame->laggedplayers[frame->numlaggedplayers++];
	memset(info, 0, sizeof(*info));
	info->entnum = entnum;
	info->sampletime = frame->laggedtime;
	if (!state)
		return;	// An acknowledged remove clears this target's retained state.

	player = &svs.clients[entnum - 1];
	ent = EDICT_NUM((int)entnum);
	/* Corpse traces deliberately use current collision, never rewind history. */
	if (!player->active || !player->spawned || player->edict != ent || ent->free ||
		(ent->v.solid != SOLID_BBOX && ent->v.solid != SOLID_SLIDEBOX) ||
		ent->v.health <= 0.0f ||
		(int)ent->v.deadflag != DEAD_NO)
		return;

	info->present = true;
	info->epoch = player->antilag_epoch;
	info->solid = (int)ent->v.solid;
	// Store the wire origin exactly; extrapolation would diverge from the acknowledged view.
	VectorCopy(state->state.origin, info->origin);
	VectorCopy(state->state.angles, info->angles);
	VectorCopy(ent->v.mins, info->mins);
	VectorCopy(ent->v.maxs, info->maxs);
}

static void SVFTE_WriteEntitiesToClient(client_t *client, sizebuf_t *msg, size_t overflowsize)
{
	struct entity_num_state_s *state, *stateend;
	struct entity_num_state_s *laggedstate;
	unsigned int entbits, logbits, netbits;
	size_t entnum;
	int sequence = NET_QSocketGetSequenceOut(client->netconnection);
	size_t origmaxsize = msg->maxsize;
	size_t rollbacksize;	//I'm too lazy to figure out sizes (especially if someone updates this for bone states or whatever)
	qboolean laggedremove;
	struct deltaframe_s *frame = &client->frames[sequence&(client->numframes-1)];
	frame->sequence = sequence;	//so we know that it wasn't stale later.
	frame->timestamp = qcvm->time;
	SVFTE_BeginLaggedPlayers(frame);

	msg->maxsize = overflowsize;

	state = client->previousentities;
	stateend = state + client->numpreviousentities;

	MSG_WriteByte(msg, svcfte_updateentities);

	frame->numents = 0;
	if (client->protocol_pext2 & PEXT2_PREDINFO)
		MSG_WriteShort(msg, (client->lastmovemessage&0xffff));
	MSG_WriteFloat(msg, frame->timestamp);	//should be the time the last physics frame was run.
	for (entnum = client->snapshotresume; entnum < client->numpendingentities; entnum++)
	{
		entbits = client->pendingentities_bits[entnum];
		if (!(entbits & ~UF_RESET2))
			continue;	//nothing to send (if reset2 is still set, then leave it pending until there's more data

		laggedstate = NULL;
		laggedremove = false;
		rollbacksize = msg->cursize;
		client->pendingentities_bits[entnum] = 0;
		logbits = 0;
		if (entbits & UF_REMOVE)
		{
			laggedremove = true;
			if (entnum > 0x3fff)
			{
				MSG_WriteShort(msg, 0xc000|(entnum&0x3fff));
				MSG_WriteByte(msg, entnum>>14);
			}
			else
				MSG_WriteShort(msg, 0x8000|entnum);
			logbits = UF_REMOVE;
		}
		else
		{
			while (state<stateend && state->num < entnum)
				state++;
			if (state<stateend && state->num == entnum)
			{
				laggedstate = state;
				if (entbits & UF_RESET2)
				{
					/*if reset2, then this is the second packet sent to the client and should have a forced reset (but which isn't tracked)*/
					logbits = entbits & ~(UF_RESET|UF_RESET2);
					netbits = UF_RESET | MSGFTE_DeltaCalcBits(&EDICT_NUM(entnum)->baseline, &state->state);
//					Con_Printf("RESET2 %u @ %i\n", (int)entnum, sequence);
				}
				else if (entbits & UF_RESET)
				{
					/*flag the entity for the next packet, so we always get two resets when it appears, to reduce the effects of packetloss on seeing rockets etc*/
					client->pendingentities_bits[entnum] = UF_RESET2;
					netbits = UF_RESET | MSGFTE_DeltaCalcBits(&EDICT_NUM(entnum)->baseline, &state->state);
					logbits = UF_RESET;
//					Con_Printf("RESET %u @ %i\n", (int)entnum, sequence);
				}
				else
					logbits = netbits = entbits;

				if (entnum >= 0x4000)
				{
					MSG_WriteShort(msg, 0x4000|(entnum&0x3fff));
					MSG_WriteByte(msg, entnum>>14);
				}
				else
					MSG_WriteShort(msg, entnum);
//				SV_EmitDeltaEntIndex(msg, j, false, true);
				MSGFTE_WriteEntityUpdate(netbits, &state->state, msg, client->protocol_pext2, sv.protocolflags);
			}
		}

		if ((size_t)msg->cursize + 2 > origmaxsize)
		{
			msg->cursize = rollbacksize;	//roll back
			client->pendingentities_bits[entnum] = entbits;	//make sure those bits get re-applied later.
			break;
		}
		if (laggedremove)
			SVFTE_RecordLaggedPlayer(frame, (unsigned int)entnum, NULL);
		else if (laggedstate)
			SVFTE_RecordLaggedPlayer(frame, (unsigned int)entnum, laggedstate);
		if (frame->numents == frame->maxents)
		{
			void *newents;
			frame->maxents += 64;
			newents = realloc(frame->ents, sizeof(*frame->ents)*frame->maxents);
			if (!newents)
				Sys_Error ("SVFTE_EmitEntitiesUpdate: out of memory (%d frame entities)", frame->maxents);
			frame->ents = newents;
		}
		frame->ents[frame->numents].num = entnum;
		frame->ents[frame->numents].ebits = logbits;
		frame->ents[frame->numents].csqcbits = 0;
		frame->numents++;
	}
	msg->maxsize = origmaxsize;
	MSG_WriteShort(msg, 0);	//eom

	//remember how far we got, so we can keep things flushed, instead of only updating the first N entities.
	client->snapshotresume = entnum;


	if (msg->cursize > 1024 && dev_peakstats.packetsize <= 1024)
		Con_DWarning ("%i byte packet exceeds standard limit of 1024.\n", msg->cursize);
	dev_stats.packetsize = msg->cursize;
	dev_peakstats.packetsize = q_max(msg->cursize, dev_peakstats.packetsize);
}

static void SVFTE_WriteCSQCEntitiesToClient(client_t *client, sizebuf_t *msg)
{
	edict_t *ed;
	unsigned int bits, logbits;
	size_t entnum;
	int sequence = NET_QSocketGetSequenceOut(client->netconnection);
	struct deltaframe_s *frame = &client->frames[sequence&(client->numframes-1)];

	qboolean wroteheader = false;

	if (!GetEdictFieldValid(SendEntity) || !GetEdictFieldValid(SendFlags))
		return;	//mod does not participate in csqc entity networking.

	for (entnum = 1; entnum < client->numpendingcsqcentities; entnum++)
	{
		int payload_room;

		bits = client->pendingcsqcentities_bits[entnum];
		if (!(bits & ~SENDFLAG_PRESENT))
			continue;	//nothing to send (if reset2 is still set, then leave it pending until there's more data

		/* Reserve the section header, entity index and terminator. */
		payload_room = msg->maxsize - msg->cursize - !wroteheader - (entnum >= 0x4000 ? 3 : 2) - 2;
		if (payload_room < 0)
			break;
		logbits = 0;
		if (bits & SENDFLAG_REMOVE)
		{
sendremove:
//			if (GetEdictFieldValid(pvsflags) && (int)GetEdictFieldEval(EDICT_NUM(entnum), pvsflags)->_float & 0x80)
//				continue;
			if (!wroteheader)
			{
				MSG_WriteByte(msg, svcdp_csqcentities);
				wroteheader = true;
			}
			if (entnum > 0x3fff)
			{
				MSG_WriteShort(msg, 0xc000|(entnum&0x3fff));
				MSG_WriteByte(msg, entnum>>14);
			}
			else
				MSG_WriteShort(msg, 0x8000|entnum);
			logbits = SENDFLAG_REMOVE;
			bits = 0;
		}
		else
		{
			ed = EDICT_NUM(entnum);
			if (ed->free)
			{
				if (bits & SENDFLAG_PRESENT)
					goto sendremove;
			}
			else
			{
				sv.multicast.cursize = 0;	//just in case

				pr_global_struct->self = EDICT_TO_PROG(ed);
				G_INT(OFS_PARM0) = EDICT_TO_PROG(client->edict);
				G_FLOAT(OFS_PARM1+0) = (bits>>0) & 0xffffff;
				G_FLOAT(OFS_PARM1+1) = (bits>>24) & 0xffffff;
				G_FLOAT(OFS_PARM1+2) = 0;//(bits>>48) & SENDFLAG_USABLE;
				PR_ExecuteProgram(GetEdictFieldEval(ed, SendEntity)->function);
				if (G_FLOAT(OFS_RETURN))
				{
					if (sv.multicast.cursize > payload_room)
					{
						client->pendingcsqcentities_bits[entnum] = bits;
						break;
					}
					if (!wroteheader)
					{
						MSG_WriteByte(msg, svcdp_csqcentities);
						wroteheader = true;
					}
					if (entnum >= 0x4000)
					{
						MSG_WriteShort(msg, 0x4000|(entnum&0x3fff));
						MSG_WriteByte(msg, entnum>>14);
					}
					else
						MSG_WriteShort(msg, entnum);

					//we're just borrowing the multicast buffer...
					SZ_Write(msg, sv.multicast.data, sv.multicast.cursize);

					logbits = bits;
					bits = SENDFLAG_PRESENT;
				}
				else if (bits & SENDFLAG_PRESENT)
					goto sendremove;
				else
					logbits = bits = 0;
			}
		}
		client->pendingcsqcentities_bits[entnum] = bits;

		if (logbits)
		{
			if (frame->numents == frame->maxents)
			{
				void *newents;
				frame->maxents += 64;
				newents = realloc(frame->ents, sizeof(*frame->ents)*frame->maxents);
				if (!newents)
					Sys_Error ("SVFTE_EmitCSQCEntitiesUpdate: out of memory (%d frame entities)", frame->maxents);
				frame->ents = newents;
			}
			frame->ents[frame->numents].num = entnum;
			frame->ents[frame->numents].ebits = 0;
			frame->ents[frame->numents].csqcbits = logbits;
			frame->numents++;
		}
	}
	if (wroteheader)
		MSG_WriteShort(msg, 0);	//eom
	sv.multicast.cursize = 0;

	if (msg->cursize > 1024 && dev_peakstats.packetsize <= 1024)
		Con_DWarning ("%i byte packet exceeds standard limit of 1024.\n", msg->cursize);
	dev_stats.packetsize = msg->cursize;
	dev_peakstats.packetsize = q_max(msg->cursize, dev_peakstats.packetsize);
}

/*
SV_TranslateQEXEffects

QEX reuses three bits of the original effects byte for its powerup and candle
lights. Translate them before either entity protocol serializes the state.
The candle uses a widened internal bit so legacy clients safely omit it instead
of mistaking bit 16 for QEX quad light or DP EF_NODRAW.
*/
static unsigned int SV_TranslateQEXEffects (unsigned int effects)
{
	unsigned int qexeffects;

	if (!qcvm->brokeneffects ||
		!(effects & (EFQE_QUADLIGHT | EFQE_PENTLIGHT | EFQE_CANDLELIGHT)))
		return effects;

	qexeffects = effects;
	effects &= ~(EFQE_QUADLIGHT | EFQE_PENTLIGHT | EFQE_CANDLELIGHT);
	if (qexeffects & EFQE_QUADLIGHT)
		effects |= EF_BLUE;
	if (qexeffects & EFQE_PENTLIGHT)
		effects |= EF_RED;
	if (qexeffects & EFQE_CANDLELIGHT)
		effects |= EF_CANDLELIGHT;
	return effects;
}

/*
=============
SV_NetOrigin

The origin sent to clients: monsters riding a moving pusher go out at the
position SV_RunThink predicted for their next think, so the client's step
interpolation follows the platform instead of trailing it.
=============
*/
static const float *SV_NetOrigin (client_t *client, edict_t *ent)
{
	extern cvar_t r_lerpmove;
	edict_t *pusher;
	vec3_t offset;
	double elapsed;
	int i;

	if (!sv_smoothplatformlerps.value || qcvm != &sv.qcvm || !ent->lastthink ||
		ent->v.movetype != MOVETYPE_STEP || ent->v.nextthink <= 0)
		return ent->v.origin;
	elapsed = qcvm->time - ent->lastthink;
	if (elapsed < 0 || elapsed > 0.105)	// same window SV_PredictPlatformThinkPos accepts
		return ent->v.origin;

	// FL_ONGROUND can't be trusted here: a pusher that runs after the monster clears it
	// every frame. Instead the monster must still stand on the same pusher, moving the
	// same way it was when the prediction was made.
	if (ent->v.groundentity != ent->predpusher || !(pusher = ED_LiveEdictFromOffset (ent->predpusher)) ||
		pusher->v.movetype != MOVETYPE_PUSH || !VectorCompare (pusher->v.velocity, ent->predvelocity) ||
		pusher->v.avelocity[0] || pusher->v.avelocity[1] || pusher->v.avelocity[2])
		return ent->v.origin;

	// the pusher carries a rider rigidly, so its offset only changes if something else moved
	// it (setorigin, a walk or fall): the prediction no longer describes where it is going
	VectorSubtract (ent->v.origin, pusher->v.origin, offset);
	for (i = 0; i < 3; i++)
		if (fabsf (offset[i] - ent->predoffset[i]) > 1.f)
			return ent->v.origin;

	// a client without movestep lerping would draw the monster ahead of the lift; only
	// the local client's setting is known
	if (!r_lerpmove.value && !isDedicated && SV_IsLocalClient (client))
		return ent->v.origin;
	return ent->predthinkpos;
}

// colormod and glowmod are sent as bytes, with 32 for 1.0
static void SV_EncodeColormod (const vec3_t color, byte out[3])
{
	int i;
	for (i = 0; i < 3; i++)
	{
		float value = color[i] * 32.0f;
		out[i] = isfinite(value) ? (byte)CLAMP(0.0f, value, 255.0f) : 0;
	}
}

/*
SV_BuildEntityState
copies edict state into a more compact entity_state_t with all the extension fields etc sorted out and neatened up for network precision.
note: ignores viewmodelforclient and other client-specific stuff.
*/
void SV_BuildEntityState(client_t *client, edict_t *ent, entity_state_t *state)
{
	eval_t			*val;
	*state = nullentitystate;
	VectorCopy(client ? SV_NetOrigin(client, ent) : ent->v.origin, state->origin);
	VectorCopy(ent->v.angles, state->angles);
	state->modelindex = ent->v.modelindex;
	// through int: a QC frame or skin of -1 is undefined as unsigned
	state->frame = (int)ent->v.frame;
	state->colormap = ent->v.colormap;
	state->skin = (int)ent->v.skin;
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.scale)))
		state->scale = ENTSCALE_ENCODE(val->_float);
	else
		state->scale = ENTSCALE_DEFAULT;
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.alpha)))
		state->alpha = ENTALPHA_ENCODE(val->_float);
	else
		state->alpha = ent->alpha;
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.colormod)) && (val->vector[0]||val->vector[1]||val->vector[2]))
		SV_EncodeColormod (val->vector, state->colormod);
	else
		state->colormod[0] = state->colormod[1] = state->colormod[2] = 32;
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.glowmod)) &&
		(val->vector[0] || val->vector[1] || val->vector[2]))
		SV_EncodeColormod (val->vector, state->glowmod);
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.drawflags)) && isfinite(val->_float))
		state->drawflags = (byte)CLAMP(0.0f, val->_float, 255.0f);
	if ((state->drawflags & MLS_MASK) >= MLS_ADDLIGHT &&
		(val = GetEdictFieldValue(ent, qcvm->extfields.abslight)) && isfinite(val->_float))
		state->abslight = (byte)(CLAMP(0.0f, val->_float, 1.0f) * 255.0f);
	state->traileffectnum = qcvm->extfields.traileffectnum>=0?GetEdictFieldValue(ent, qcvm->extfields.traileffectnum)->_float:0;
	state->emiteffectnum = qcvm->extfields.emiteffectnum>=0?GetEdictFieldValue(ent, qcvm->extfields.emiteffectnum)->_float:0;
	val = GetEdictFieldValue(ent, qcvm->extfields.tag_entity);
	state->tagentity = val && val->edict && ED_LiveEdictFromOffset(val->edict) ?
		NUM_FOR_EDICT(PROG_TO_EDICT(val->edict)) : 0;
	val = GetEdictFieldValue(ent, qcvm->extfields.tag_index);
	state->tagindex = state->tagentity && val && val->_float > 0 && val->_float < 256 ?
		(byte)val->_float : 0;
	state->effects = SV_TranslateQEXEffects ((unsigned int)ent->v.effects);
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.modelflags)))
		state->effects |= ((unsigned int)val->_float)<<24;
	if (ent->v.movetype == MOVETYPE_STEP)
		state->eflags |= EFLAGS_STEP;

	state->pmovetype = 0;
	state->velocity[0] = state->velocity[1] = state->velocity[2] = 0;

	if (client && client->edict && (ent->v.owner == EDICT_TO_PROG(client->edict)))
		state->solidsize = 0;
	else if (ent->v.solid == SOLID_BSP || (ent->v.skin < 0 && ent->v.modelindex))
		state->solidsize = ES_SOLID_BSP;
	else if (ent->v.solid == SOLID_BBOX || ent->v.solid == SOLID_SLIDEBOX || ent->v.skin < 0)
	{
		state->solidsize = CLAMP(0, (int)-ent->v.mins[0], 255);
		state->solidsize |= CLAMP(0, (int)-ent->v.mins[2], 255)<<8;
		state->solidsize |= (unsigned int)CLAMP(0, (int)((ent->v.maxs[2]+32768)), 65535)<<16;	/*up can be negative*/
		if (state->solidsize == 0x80000000)
			state->solidsize = ES_SOLID_NOT;	//point sized stuff should just be non-solid. you'll thank me for splitscreens.
	}
	else
		state->solidsize = 0;
}

byte *SV_FatPVS (vec3_t org, qmodel_t *worldmodel);
static byte *SV_ClientFatPVS (client_t *client, vec3_t org, qmodel_t *worldmodel);
static unsigned int SV_ClientFatPVSSerial (void);
static int SV_ClientViewPVSFlags (client_t *client);
static void SVFTE_BuildSnapshotForClient (client_t *client)
{
	unsigned int	e, i;
	byte			*pvs;
	unsigned int	pvs_serial = 0;
	vec3_t			org;
	edict_t			*ent, *parent;
	qcvm_t			*vm = qcvm;
	const size_t	edict_size = (size_t)vm->edict_size;
	const qmodel_t	*worldmodel = vm->worldmodel;
	const char		*strings = vm->strings;
	const int		stringssize = vm->stringssize;
	const int		fld_customize = vm->extfields.customizeentityforclient;
	const int		fld_emiteffect = vm->extfields.emiteffectnum;
	const int		fld_sendentity = vm->extfields.SendEntity;
	const int		fld_sendflags = vm->extfields.SendFlags;
	const int		fld_viewmodel = vm->extfields.viewmodelforclient;
	const int		fld_pvsflags = vm->extfields.pvsflags;
	const int		fld_tag_entity = vm->extfields.tag_entity;
	const int		fld_nodraw = vm->extfields.nodrawtoclient;
	const int		fld_drawonly = vm->extfields.drawonlytoclient;
	const int		fld_exterior = vm->extfields.exteriormodeltoclient;
	unsigned int	maxentities = client->limit_entities;
	edict_t			*clent = client->edict;
	eval_t			*val;
	unsigned char	eflags;
	int proged = EDICT_TO_PROG(clent);

	struct entity_num_state_s *ents = snapshot_entstate;
	size_t numents = 0;
	size_t maxents = snapshot_maxents;
	int emiteffect;
	int iscsqc;
	qboolean cancsqc = fld_sendentity >= 0 && fld_sendflags >= 0 && client->csqcactive;
	unsigned int *pendingcsqc;
	qboolean ignorepvs;

// find the client's PVS
	VectorAdd (clent->v.origin, clent->v.view_ofs, org);
	pvs = SV_ClientFatPVS (client, org, vm->worldmodel);
	pvs_serial = SV_ClientFatPVSSerial ();
	// woods #observervis -- VIEWPVS_IGNOREPVS skips the spatial test outright, so
	// entities with no leafs (model-less CSQC SendEntity ones) are sent too
	ignorepvs = (SV_ClientViewPVSFlags (client) & VIEWPVS_IGNOREPVS) != 0;

	if (maxentities > (unsigned int)vm->num_edicts)
		maxentities = (unsigned int)vm->num_edicts;

	if ((int)client->numpendingcsqcentities < maxentities)
	{	//this is the problem with dynamic memory allocations.
		int newmax = maxentities+64;
		unsigned int *newbits = realloc(client->pendingcsqcentities_bits, sizeof(*client->pendingcsqcentities_bits) * newmax);
		if (!newbits)
			Sys_Error ("SVFTE_BuildSnapshotForClient: out of memory (%d pending CSQC entities)", newmax);
		client->pendingcsqcentities_bits = newbits;
		memset(client->pendingcsqcentities_bits+client->numpendingcsqcentities, 0, sizeof(*client->pendingcsqcentities_bits)*(newmax-client->numpendingcsqcentities));
		client->numpendingcsqcentities = newmax;
	}
	pendingcsqc = client->pendingcsqcentities_bits;
	
// send over all entities (excpet the client) that touch the pvs
	ent = (edict_t *)((byte *)vm->edicts + edict_size);
	for (e=1 ; e<maxentities ; e++, ent = (edict_t *)((byte *)ent + edict_size))
	{
		if (e + 8 < maxentities)
		{
			const edict_t *ahead = (const edict_t *)((const byte *)ent + 8 * edict_size);
			Q_PREFETCH (&ahead->free);
			Q_PREFETCH (&ahead->num_leafs);
			Q_PREFETCH (&ahead->v.modelindex);
		}
		if (ent->free)
			goto invisible;
		if (fld_customize >= 0)
		{
			val = (eval_t *)((float *)&ent->v + fld_customize);
			if (val->function)
			{
				pr_global_struct->self = EDICT_TO_PROG(ent);	//ent being customised
				pr_global_struct->other = proged;				//player they're being customised for
				PR_ExecuteProgram(val->function);
				if (!G_FLOAT(OFS_RETURN))
					goto invisible;
			}
		}

		eflags = 0;
		emiteffect = fld_emiteffect >= 0 ? (int)((eval_t *)((float *)&ent->v + fld_emiteffect))->_float : 0;
		iscsqc = cancsqc && ((eval_t *)((float *)&ent->v + fld_sendentity))->function;
		if (ent != clent)	// clent is ALLWAYS sent
		{
			// ignore ents without visible models
			qboolean has_model = false;
			if (ent->v.modelindex)
			{
				int mstr = ent->v.model;
				if (mstr >= 0 && mstr < stringssize)
					has_model = strings[mstr] != '\0';
				else
					has_model = PR_GetString(mstr)[0] != '\0';
			}
			if (!has_model && !emiteffect && !iscsqc)
			{
invisible:
				if (cancsqc && pendingcsqc[e] && !(fld_pvsflags >= 0 && ((int)((eval_t *)((float *)&ent->v + fld_pvsflags))->_float & PVSF_NOREMOVE)))
					pendingcsqc[e] |= SENDFLAG_REMOVE;
				continue;
			}

			if (fld_viewmodel >= 0)
			{
				val = (eval_t *)((float *)&ent->v + fld_viewmodel);
				if (val->edict == proged)
				{
					eflags |= EFLAGS_VIEWMODEL;
					goto viewmodel_done;
				}
				else if (val->edict)
					goto invisible;
			}
			switch(ignorepvs ? PVSF_IGNOREPVS : (fld_pvsflags >= 0 ? (int)((eval_t *)((float *)&ent->v + fld_pvsflags))->_float : 0) & PVSF_MODE_MASK)
			{
			case PVSF_NOTRACECHECK:	//we don't do trace checks anyway, oh well.
			case PVSF_NORMALPVS:
				//attached entities should use the pvs of the parent rather than the child (because the child will typically be bugging out around '0 0 0', so won't be useful)
				parent = ent;
				if (fld_tag_entity >= 0)
				{
					unsigned int offset;
					int depth = 0;
					while ((offset = GetEdictFieldValue(parent, fld_tag_entity)->edict))
					{
						parent = ED_LiveEdictFromOffset(offset);
						if (!parent || depth++ == MAX_ATTACHMENT_DEPTH)
							goto invisible;
					}
				}
				{
					// ignore if not touching a PV leaf
					for (i=0 ; i < parent->num_leafs ; i++)
						if (pvs[parent->leafnums[i] >> 3] & (1 << (parent->leafnums[i]&7) ))
							break;
					// woods #pvsoverflow -- leaf list overflowed and the first MAX_ENT_LEAFS missed, so test the whole box
					if (i == parent->num_leafs && (parent->num_leafs < MAX_ENT_LEAFS || !SV_BoxInPVSWithSerial(parent->v.absmin, parent->v.absmax, pvs, pvs_serial, worldmodel, worldmodel->nodes)))
						goto invisible;		// not visible
				}
				break;
			case PVSF_USEPHS:	//we don't support PHS. expand it wider than asked
			case PVSF_IGNOREPVS:
				break;
			}
viewmodel_done:;
		}

		if (fld_nodraw >= 0 && ((eval_t *)((float *)&ent->v + fld_nodraw))->edict == proged)
			goto invisible;
		if (fld_drawonly >= 0)
		{
			int d = ((eval_t *)((float *)&ent->v + fld_drawonly))->edict;
			if (d && d != proged)
				goto invisible;
		}

		//okay, we care about this entity.

		if (iscsqc)
		{
			if (!(client->pendingcsqcentities_bits[e] & SENDFLAG_PRESENT))
				client->pendingcsqcentities_bits[e] |= SENDFLAG_USABLE;	//this ent is new. be sure to flag ALL bits.
			else
				client->pendingcsqcentities_bits[e] |= (int)GetEdictFieldEval(ent, SendFlags)->_float & SENDFLAG_USABLE;	//let the SendEntity function know which fields need to be updated.
			continue;
		}
		if (client->pendingcsqcentities_bits[e])
			client->pendingcsqcentities_bits[e] |= SENDFLAG_REMOVE;

		if (numents == maxents)
		{
			void *newents;
			maxents += 64;
			newents = realloc(ents, maxents*sizeof(*ents));
			if (!newents)
				Sys_Error ("SVFTE_BuildSnapshotForClient: out of memory (%u snapshot entities)", (unsigned int)maxents);
			ents = newents;
		}

		ents[numents].num = e;
		SV_BuildEntityState(client, ent, &ents[numents].state);
		if ((unsigned int)ents[numents].state.modelindex >= client->limit_models)
			ents[numents].state.modelindex = 0;
		if (ent == clent)	//add velocity, but we only care for the local player (should add prediction for other entities some time too).
		{
			if (client->usingpmove)
				ents[numents].state.pmovetype = ent->v.movetype;	//looks like prediction is available. assuming SV_RunClientCommand just calls runstandardplayerphysics then we can predict it with matching clientside stuff.
			else
				ents[numents].state.pmovetype = 0;	//fixme: we don't do prediction, so don't tell the client that it can try
			if (ents[numents].state.pmovetype)
			{	//add some extra pmove flags...
				eval_t *pmflags = GetEdictFieldValue(ent, qcvm->extfields.pmove_flags);
				if ((int)ent->v.flags & FL_ONGROUND)	//nq likes to know this for bob states.
					ents[numents].state.pmovetype |= 0x80;
				if ((int)pmflags->_float & 1)	//'jump_held' so no pogostick surprises.
					ents[numents].state.pmovetype |= 0x40;
			}
			ents[numents].state.velocity[0] = ent->v.velocity[0]*8;
			ents[numents].state.velocity[1] = ent->v.velocity[1]*8;
			ents[numents].state.velocity[2] = ent->v.velocity[2]*8;
		}
		/*TODO: other players *should* provide movetype+msec+v_angle+movement+velocity info so they can be extrapolated by fancy clients*/
		// Don't send invisible entities unless they have normal or scripted effects.
		else if (ents[numents].state.alpha == ENTALPHA_ZERO && !ent->v.effects &&
			!ents[numents].state.traileffectnum && !ents[numents].state.emiteffectnum)
			continue;
		if (fld_exterior >= 0 && ((eval_t *)((float *)&ent->v + fld_exterior))->edict == proged)
			eflags |= EFLAGS_EXTERIORMODEL;
		//EFLAGS_VIEWMODEL was handled above
		ents[numents].state.eflags |= eflags;

		numents++;
	}

	snapshot_entstate = ents;
	snapshot_numents = numents;
	snapshot_maxents = maxents;
}

void MSG_WriteStaticOrBaseLine(sizebuf_t *buf, int idx, entity_state_t *state, unsigned int protocol_pext2, unsigned int protocol, unsigned int protocolflags)
{
	int i;
	if (protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
	{
		if (idx>=0)
		{
			MSG_WriteByte(buf, svcfte_spawnbaseline2);
			MSG_WriteShort(buf, idx);
		}
		else
			MSG_WriteByte(buf, svcfte_spawnstatic2);
		MSGFTE_WriteEntityUpdate(MSGFTE_DeltaCalcBits(&nullentitystate, state), state, buf, protocol_pext2, protocolflags);
	}
	else
	{
		int bits = 0;
		if (protocol == PROTOCOL_VERSION_DP7)
		{
			if ((state->modelindex & 0xFF00) || (state->frame & 0xFF00))
				bits = B_LARGEMODEL|B_LARGEFRAME;
			//no alpha etc, no idea how that's meant to work with static ents.
			if (idx>=0)
			{
				MSG_WriteByte (buf, bits?svcdp_spawnbaseline2:svc_spawnbaseline);
				MSG_WriteEntity (buf, idx, protocol_pext2);
			}
			else
				MSG_WriteByte (buf, bits?svcdp_spawnstatic2:svc_spawnstatic);
		}
		else
		{
			if (protocol == PROTOCOL_FITZQUAKE || protocol == PROTOCOL_RMQ) //still want to send baseline in PROTOCOL_NETQUAKE, so reset these values
			{
				if (state->modelindex & 0xFF00)
					bits |= B_LARGEMODEL;
				if (state->frame & 0xFF00)
					bits |= B_LARGEFRAME;
				if (state->alpha != ENTALPHA_DEFAULT)
					bits |= B_ALPHA;
#ifndef ENTSCALE_QS_IS_BROKEN
				if (state->scale != ENTSCALE_DEFAULT && protocol == PROTOCOL_RMQ)
					bits |= B_SCALE;
#endif
			}
			if (idx>=0)
			{
				MSG_WriteByte (buf, bits?svc_spawnbaseline2:svc_spawnbaseline);
				MSG_WriteEntity (buf, idx, protocol_pext2);
			}
			else
				MSG_WriteByte (buf, bits?svc_spawnstatic2:svc_spawnstatic);

			if (bits)
				MSG_WriteByte (buf, bits);
		}

		if ((bits & B_LARGEMODEL) || protocol == PROTOCOL_VERSION_BJP3)
			MSG_WriteShort (buf, state->modelindex);
		else
			MSG_WriteByte (buf, state->modelindex);

		if (bits & B_LARGEFRAME)
			MSG_WriteShort (buf, state->frame);
		else
			MSG_WriteByte (buf, state->frame);

		MSG_WriteByte (buf, state->colormap);
		MSG_WriteByte (buf, state->skin);
		for (i=0 ; i<3 ; i++)
		{
			MSG_WriteCoord(buf, state->origin[i], protocolflags);
			MSG_WriteAngle(buf, state->angles[i], protocolflags);
		}
		if (bits & B_ALPHA)
			MSG_WriteByte (buf, state->alpha);
		if (bits & B_SCALE)
			MSG_WriteByte (buf, state->scale);
	}
}


static void SV_Pext_f(void);
static void SV_SetTimer_f(void); // woods #svtimer

/*
===============
SV_Protocol_f
===============
*/
static void SV_Protocol_f (void)
{
	int i;
	const char *s;
	int prot, pext1, pext2;

	prot = sv_protocol;
	pext1 = sv_protocol_pext1;
	pext2 = sv_protocol_pext2;

	switch (Cmd_Argc())
	{
	case 1:
		//"FTE+15" or "15", just to be explicit about it
		Con_Printf ("\"sv_protocol\" is \"%s%i\"\n", sv_protocol_pext2?"fte":"", sv_protocol);
		break;
	case 2:
		s = Cmd_Argv(1);
		if (!q_strncasecmp(s, "FTE", 3))
		{
			s += 3;
			if (*s == '+' || *s == '-')
				s++;
			pext1 = PEXT1_SUPPORTED_SERVER;
			pext2 = PEXT2_SUPPORTED_SERVER;
		}
		else if (!q_strncasecmp(s, "+", 3))
		{
			s += 1;
			pext1 = PEXT1_SUPPORTED_SERVER;
			pext2 = PEXT2_SUPPORTED_SERVER;
		}
		else if (!q_strncasecmp(s, "Base", 4))
		{
			s+= 4;
			if (*s == '+' || *s == '-')
				s++;
			pext1 = 0;
			pext2 = 0;
		}
		else if (*s == '-')
		{
			s++;
			pext1 = 0;
			pext2 = 0;
		}

		i = strtol(s, (char**)&s, 0);
		if (*s == '-')
		{
			pext1 = 0;
			pext2 = 0;
		}
		else if (*s == '+')
		{
			pext1 = PEXT1_SUPPORTED_SERVER;
			pext2 = PEXT2_SUPPORTED_SERVER;
		}

		if (i != PROTOCOL_NETQUAKE && i != PROTOCOL_FITZQUAKE && i != PROTOCOL_RMQ && i != PROTOCOL_VERSION_BJP3)
			Con_Printf ("sv_protocol must be %i or %i or %i or %i.\nProtocol may be prefixed with FTE+ or Base- to enable/disable FTE extensions.\n", PROTOCOL_NETQUAKE, PROTOCOL_FITZQUAKE, PROTOCOL_RMQ, PROTOCOL_VERSION_BJP3);
		else
		{
			sv_protocol = i;
			sv_protocol_pext1 = pext1;
			sv_protocol_pext2 = pext2;
			if (sv.active)
			{
				if (prot == sv_protocol && pext1 == sv_protocol_pext1 && pext2 == sv_protocol_pext2)
					Con_Printf ("specified protocol already active.\n");
				else
					Con_Printf ("changes will not take effect until the next level load.\n");
			}
		}
		break;
	default:
		Con_SafePrintf ("usage: sv_protocol <protocol>\n");
		break;
	}
}

/*
================
Extralevels_Completion_f --  woods #iwtabcomplete
================
*/
void Extralevels_Completion_f (cvar_t* cvar, const char* partial)
{
	filelist_item_t* current;

	ExtraMaps_Init();
	current = extralevels;

	while (current != NULL) {
		Con_AddToTabList (current->name, partial, NULL, NULL); // #demolistsort add arg
		current = current->next;
	}
}

/*
================
SV_Autoload_Completion_f -- woods #iwtabcomplete
================
*/
static void SV_Autoload_Completion_f (cvar_t* cvar, const char* partial)
{
	(void)cvar;

	Con_AddToTabList("0", partial, "off", NULL);
	Con_AddToTabList("1", partial, "prompt", NULL);
	Con_AddToTabList("2", partial, "death only", NULL);
	Con_AddToTabList("3", partial, "always", NULL);
}

/*
===============
SV_Init
===============
*/
void SV_Init (void)
{
	int		i;
	const char	*p;
	extern	cvar_t	sv_maxvelocity;
	extern	cvar_t	sv_gravity;
	extern	cvar_t	sv_nostep;
	extern	cvar_t	sv_freezenonclients;
	extern	cvar_t	sv_gameplayfix_spawnbeforethinks;
	extern	cvar_t	sv_gameplayfix_sameframeedicts;
	extern	cvar_t	sv_fte_createareanode;
	extern	cvar_t	sv_gameplayfix_bouncedownslopes;
	extern	cvar_t	sv_gameplayfix_elevators;
	extern	cvar_t	sv_gameplayfix_fishcount;
	extern	cvar_t	sv_gameplayfix_setmodelrealbox;	//spike: 1 to replicate a quakespasm bug, 0 for actual vanilla compat.
	extern	cvar_t	sv_pushcache;
	extern	cvar_t	sv_friction;
	extern	cvar_t	sv_edgefriction;
	extern	cvar_t	sv_stopspeed;
	extern	cvar_t	sv_maxspeed;
	extern	cvar_t	sv_accelerate;
	extern	cvar_t	sv_idealpitchscale;
	extern	cvar_t	sv_aim;
	extern	cvar_t	sv_altnoclip; //johnfitz
	extern	cvar_t	sv_autoload; // woods #autoload (iw)
	extern	cvar_t	sv_autosave; // woods #autosave (iw)
	extern	cvar_t	sv_autosave_interval; // woods #autosave (iw)
	extern	cvar_t	sv_nqplayerphysics; //spike
	extern	cvar_t	sv_antilag;
	extern	cvar_t	sv_antilag_frac;
	extern	cvar_t	sv_antilag_maxrewind;
	extern	cvar_t	sv_public;	//spike
	extern	cvar_t	sv_reportheartbeats;	//spike
	extern	cvar_t	com_protocolname;	//spike
	extern	cvar_t	net_masters[];	//spike
	extern	cvar_t	rcon_password, password;	//spike, proquake-compatible rcon
	extern	cvar_t	sv_sound_watersplash;	//spike - making these changable is handy...
	extern	cvar_t	sv_sound_land;			//spike - and also mutable...
	extern	cvar_t	sv_adminnick;			// woods (darkpaces) #adminnick
	extern	cvar_t	sv_map_rotation;		// woods #maprotation
	extern	cvar_t	sv_defaultmap;		// woods #mapchangeprotect
	extern	cvar_t	sv_fullpitch; // woods #pqfullpitch
	extern	cvar_t	sv_mapcrc; // woods #mapcrc
	extern	cvar_t	sv_nopunchangle;

	PM_Register();
	Cvar_RegisterVariable (&sv_maxvelocity);
	Cvar_RegisterVariable (&sv_gravity);
	Cvar_RegisterVariable (&sv_friction);
	Cvar_SetCallback (&sv_gravity, Host_Callback_Notify);
	Cvar_SetCallback (&sv_friction, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_edgefriction);
	Cvar_RegisterVariable (&sv_stopspeed);
	Cvar_RegisterVariable (&sv_maxspeed);
	Cvar_SetCallback (&sv_maxspeed, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_accelerate);
	Cvar_RegisterVariable (&sv_idealpitchscale);
	Cvar_RegisterVariable (&sv_aim);
	Cvar_RegisterVariable (&sv_nostep);
	Cvar_RegisterVariable (&sv_freezenonclients);
	Cvar_RegisterVariable (&sv_gameplayfix_spawnbeforethinks);
	Cvar_RegisterVariable (&sv_gameplayfix_sameframeedicts);
	Cvar_RegisterVariable (&sv_smoothplatformlerps);
	Cvar_RegisterVariable (&sv_fte_createareanode);
	Cvar_RegisterVariable (&sv_gameplayfix_bouncedownslopes);
	Cvar_RegisterVariable (&sv_gameplayfix_elevators);
	Cvar_RegisterVariable (&sv_gameplayfix_fishcount);
	Cvar_RegisterVariable (&sv_gameplayfix_setmodelrealbox);
	Cvar_RegisterVariable (&sv_pushcache);
	Cvar_RegisterVariable (&pr_checkextension);
	Cvar_RegisterVariable (&sv_altnoclip); //johnfitz
	Cvar_RegisterVariable (&sv_autoload); // woods #autoload (iw)
	Cvar_SetCompletion (&sv_autoload, &SV_Autoload_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&sv_autosave); // woods #autosave (iw)
	Cvar_RegisterVariable (&sv_autosave_interval); // woods #autosave (iw)
	Cvar_RegisterVariable (&sv_nqplayerphysics);	//spike
	Cvar_RegisterVariable (&sv_fullpitch); // woods
	Cvar_RegisterVariable (&sv_antilag);
	Cvar_RegisterVariable (&sv_antilag_frac);
	Cvar_RegisterVariable (&sv_antilag_maxrewind);
	SV_MinPing_Init ();

	Cvar_RegisterVariable (&sv_sound_watersplash); //spike
	Cvar_RegisterVariable (&sv_sound_land); //spike
	Cvar_SetCompletion (&sv_sound_watersplash, &Con_SoundPath_Completion_f); // woods #iwtabcomplete
	Cvar_SetCompletion (&sv_sound_land, &Con_SoundPath_Completion_f); // woods #iwtabcomplete

	Cvar_RegisterVariable (&sv_adminnick); // woods (darkpaces) #adminnick
	Cvar_RegisterVariable (&sv_map_rotation); // woods #maprotation
	Cvar_SetCompletion (&sv_map_rotation, &Con_MapName_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&sv_defaultmap); // woods #mapchangeprotect
	Cvar_SetCompletion (&sv_defaultmap, &Extralevels_Completion_f); // woods #iwtabcomplete
	Cvar_RegisterVariable (&sv_mapcrc); // Map CRC handshake feature
	Cvar_RegisterVariable (&sv_nopunchangle);
	Cvar_RegisterVariable (&sv_observer_vis);
	Cvar_RegisterVariable (&sv_external_vis_players);

	if (isDedicated)
		sv_public.string = "1";
	else
		sv_public.string = "0";
	Cvar_RegisterVariable (&sv_public);
	Cvar_RegisterVariable (&sv_reportheartbeats);
	Cvar_RegisterVariable (&com_protocolname);
	Cvar_RegisterVariable (&password);
	for (i = 0; net_masters[i].name; i++)
		Cvar_RegisterVariable (&net_masters[i]);
	Cvar_RegisterVariable (&rcon_password);

	Cmd_AddCommand_ClientCommand("pext", SV_Pext_f);
	Cmd_AddCommand ("sv_protocol", &SV_Protocol_f); //johnfitz
	Cmd_AddCommand ("sv_settimer", &SV_SetTimer_f);  // woods #svtimer

	for (i=0 ; i<MAX_MODELS ; i++)
		sprintf (localmodels[i], "*%i", i);

	i = COM_CheckParm ("-protocol");
	if (i && i < com_argc - 1)
		sv_protocol = atoi (com_argv[i + 1]);
	switch (sv_protocol)
	{
	case PROTOCOL_NETQUAKE:
		p = "NetQuake";
		break;
	case PROTOCOL_FITZQUAKE:
		p = "FitzQuake";
		break;
	case PROTOCOL_RMQ:
		p = "RMQ";
		break;
	default:
		Sys_Error ("Bad protocol version request %i. Accepted values: %i, %i, %i.",
				sv_protocol, PROTOCOL_NETQUAKE, PROTOCOL_FITZQUAKE, PROTOCOL_RMQ);
		return; /* silence compiler */
	}
	Sys_Printf ("Server using protocol %i%s (%s%s)\n", sv_protocol, sv_protocol_pext2?"+":"", sv_protocol_pext2?"FTE-":"", p);

	SV_VoiceInit();
}

/*
=============================================================================

EVENT MESSAGES

=============================================================================
*/

/*
==================
SV_StartParticle

Make sure the event gets sent to all clients
==================
*/
void SV_StartParticle (vec3_t org, vec3_t dir, int color, int count)
{
	int		i, v;

	if (sv.datagram.cursize > MAX_DATAGRAM-18)
		return;
	MSG_WriteByte (&sv.datagram, svc_particle);
	MSG_WriteCoord (&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord (&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord (&sv.datagram, org[2], sv.protocolflags);
	for (i=0 ; i<3 ; i++)
	{
		v = dir[i]*16;
		if (v > 127)
			v = 127;
		else if (v < -128)
			v = -128;
		MSG_WriteChar (&sv.datagram, v);
	}
	MSG_WriteByte (&sv.datagram, count);
	MSG_WriteByte (&sv.datagram, color);
}

/*
==================
SV_StartSound

Each entity can have eight independant sound sources, like voice,
weapon, feet, etc.

Channel 0 is an auto-allocate channel, the others override anything
already running on that entity/channel pair.

An attenuation of 0 will play full volume everywhere in the level.
Larger attenuations will drop off.  (max 4 attenuation)

==================
*/
void SV_StartSound2 (edict_t *entity, float *origin, int channel, const char *sample, int volume, float attenuation, float speed, int flags, float timeoffset)
{
	unsigned int	sound_num, ent;
	int			msgsize;
	int			i, field_mask, client_mask;
	int			p;
	client_t	*cl;
	sizebuf_t	*msg;

	if (volume < 0)
		Host_Error ("SV_StartSound: volume = %i", volume);
	else if (volume > 255)
	{
		volume = 255;
		Con_Printf ("SV_StartSound: volume = %i\n", volume);
	}

	if (attenuation < 0 || attenuation > 4)
		Host_Error ("SV_StartSound: attenuation = %f", attenuation);

	if (channel < 0 || channel > 255)
		Host_Error ("SV_StartSound: channel = %i", channel);
	else if (channel > 7)
		Con_DPrintf ("SV_StartSound: channel = %i\n", channel);

	if (sv.datagram.cursize > MAX_DATAGRAM-21)
		return;

// find precache number for sound
	for (sound_num = 1; sound_num < MAX_SOUNDS && sv.sound_precache[sound_num]; sound_num++)
	{
		if (!strcmp(sample, sv.sound_precache[sound_num]))
			break;
	}

	if (sound_num == MAX_SOUNDS || !sv.sound_precache[sound_num])
	{
		Con_Printf ("SV_StartSound: %s not precached\n", sample);
		return;
	}

	ent = NUM_FOR_EDICT(entity);

	msgsize = 2+4+2+12;
	field_mask = 0;
	if (volume != DEFAULT_SOUND_PACKET_VOLUME)
		field_mask |= SND_VOLUME, msgsize+=1;
	if (attenuation != DEFAULT_SOUND_PACKET_ATTENUATION)
		field_mask |= SND_ATTENUATION, msgsize+=1;

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (ent >= 8192 || channel >= 8)
		field_mask |= SND_LARGEENTITY;
	if (sound_num >= 256)
		field_mask |= SND_LARGESOUND;
	//johnfitz

	//spike
	if (flags & CF_FORCELOOP)		field_mask |= SND_FTE_FORCELOOP;
	if (flags & CF_NOSPACIALISE)	field_mask |= SND_FTE_NOSPACIALISE;
//	if (flags & CF_PAUSED)			field_mask |= SND_FTE_PAUSED;
//	if (flags & CF_ABSVOLUME)		field_mask |= SND_FTE_ABSVOLUME;
	if (flags & CF_NOREVERB)		field_mask |= SND_FTE_NOREVERB;
	if (flags & CF_FOLLOW)			field_mask |= SND_FTE_FOLLOW;
	if (flags & CF_NOREPLACE)		field_mask |= SND_FTE_NOREPLACE;
	if (flags & CF_SENDVELOCITY)	field_mask |= SND_FTE_VELOCITY, msgsize+=6;
	if (speed && speed != 1)		field_mask |= SND_DP_PITCH, msgsize+=2;
	if (timeoffset)					field_mask |= SND_FTE_TIMEOFS, msgsize+=2;
	if (field_mask > 0xff)			field_mask |= SND_FTE_MOREFLAGS, msgsize += 9;	//too lazy to figure out the actual size.
	//

	for (p = 0; p < svs.maxclients; p++)
	{
		cl = &svs.clients[p];
		if (!cl->active || !cl->spawned)
			continue;

		if (ent >= cl->limit_entities)
			continue;
		if (sound_num >= cl->limit_sounds)
			continue;
		//PROTOCOL_NETQUAKE do not support more than 256 sounds and/or 8192 entities.
		if ((field_mask & (SND_LARGEENTITY | SND_LARGESOUND)) && (sv.protocol == PROTOCOL_NETQUAKE))
			continue;

		if (flags & CF_UNICAST && cl->edict != PROG_TO_EDICT(pr_global_struct->msg_entity))
			continue;
		if (flags & CF_RELIABLE)
			msg = &cl->message;
		else
			msg = &cl->datagram;
		client_mask = field_mask;
		if (!(cl->protocol_pext2&PEXT2_REPLACEMENTDELTAS))
			client_mask &= (SND_VOLUME|SND_ATTENUATION|SND_LARGEENTITY|SND_LARGESOUND);

		if (msg->cursize+msgsize > msg->maxsize)
			continue;	//sacrifice it so as to not crash the client out.

		// directed messages go only to the entity the are targeted on
		MSG_WriteByte (msg, svc_sound);
		MSG_WriteByte (msg, client_mask&0xff);
		if (client_mask & SND_FTE_MOREFLAGS)
			MSG_WriteUInt64 (msg, client_mask>>8);
		if (client_mask & SND_VOLUME)
			MSG_WriteByte (msg, volume);
		if (client_mask & SND_ATTENUATION)
			MSG_WriteByte (msg, (int)CLAMP (0.f, attenuation * 64.f, 255.f));

		//spike -- stuff
		if (client_mask & SND_FTE_PITCHADJ)
			MSG_WriteByte (msg, CLAMP(1, speed*100, 255));
		if (client_mask & SND_FTE_TIMEOFS)
			MSG_WriteShort (msg, CLAMP(-32768, timeoffset*1000, 32767));
		if (client_mask & SND_FTE_VELOCITY)
		{
			MSG_WriteShort (msg, CLAMP(-32768, entity->v.velocity[0]*8, 32767));
			MSG_WriteShort (msg, CLAMP(-32768, entity->v.velocity[1]*8, 32767));
			MSG_WriteShort (msg, CLAMP(-32768, entity->v.velocity[2]*8, 32767));
		}
		if (client_mask & SND_DP_PITCH)
			MSG_WriteShort (msg, CLAMP(-32768, speed*4000, 32767));
		//end spike

		//johnfitz -- PROTOCOL_FITZQUAKE
		if (client_mask & SND_LARGEENTITY)
		{
			if ((cl->protocol_pext2 & PEXT2_REPLACEMENTDELTAS) && ent > 0x7fff)
			{
				MSG_WriteShort(msg, (ent>>8) | 0x8000);
				MSG_WriteByte(msg, ent & 0xff);
			}
			else
				MSG_WriteShort (msg, ent);
			MSG_WriteByte (msg, channel);
		}
		else
			MSG_WriteShort (msg, (ent<<3) | channel);
		if ((client_mask & SND_LARGESOUND) || sv.protocol == PROTOCOL_VERSION_BJP3)
			MSG_WriteShort (msg, sound_num);
		else
			MSG_WriteByte (msg, sound_num);
		//johnfitz

		for (i = 0; i < 3; i++)
		{
			if (origin)
				MSG_WriteCoord (msg, origin[i], sv.protocolflags);
			else
				MSG_WriteCoord (msg, entity->v.origin[i]+0.5*(entity->v.mins[i]+entity->v.maxs[i]), sv.protocolflags);
		}
	}
}
void SV_StartSound (edict_t *entity, float *origin, int channel, const char *sample, int volume, float attenuation)
{
	SV_StartSound2 (entity, origin, channel, sample, volume, attenuation, 1, 0, 0);
}

/*
==================
SV_LocalSound - for 2021 rerelease
==================
*/
void SV_LocalSound (client_t *client, const char *sample)
{
	int	sound_num, field_mask, i;
	sizebuf_t *msg = &client->message;
	edict_t *entity = client->edict;

	for (sound_num = 1; sound_num < MAX_SOUNDS && sv.sound_precache[sound_num]; sound_num++)
	{
		if (!strcmp(sample, sv.sound_precache[sound_num]))
			break;
	}
	if (sound_num == MAX_SOUNDS || !sv.sound_precache[sound_num])
	{
		Con_Printf ("SV_LocalSound: %s not precached\n", sample);
		return;
	}

	field_mask = SND_ATTENUATION;
	if (sound_num >= 256)
	{
		if (sv.protocol == PROTOCOL_NETQUAKE)
			return;
		field_mask = SND_LARGESOUND;
	}

	if (msg->cursize+19 > msg->maxsize)
		return;

	MSG_WriteByte (msg, svc_sound);
	MSG_WriteByte (msg, field_mask);
	if (field_mask & SND_ATTENUATION)
		MSG_WriteByte (msg, 0);	//attenuation
	MSG_WriteShort (msg, (0<<3) | 0);
	if ((field_mask & SND_LARGESOUND) || sv.protocol == PROTOCOL_VERSION_BJP3)
		MSG_WriteShort (msg, sound_num);
	else
		MSG_WriteByte (msg, sound_num);
	for (i = 0; i < 3; i++)
		MSG_WriteCoord (msg, entity->v.origin[i]+0.5*(entity->v.mins[i]+entity->v.maxs[i]), sv.protocolflags);
}

/*
==============================================================================

CLIENT SPAWNING

==============================================================================
*/

qboolean SV_IsLocalClient (const client_t *client)
{
	return client->netconnection &&
		Q_strcmp (NET_QSocketGetTrueAddressString (client->netconnection), "LOCAL") == 0;
}

/*
================
SV_ClearClientSignonMessages

Release the temporary reliable messages used to keep the final spawn reply in
FIFO order without exposing it to unrelated reliable writes.
================
*/
void SV_ClearClientSignonMessages (client_t *client)
{
	free (client->signon_preamble.data);
	free (client->signon_response.data);
	memset (&client->signon_preamble, 0, sizeof(client->signon_preamble));
	memset (&client->signon_response, 0, sizeof(client->signon_response));
}

/*
================
SV_ClientHasPendingReliable
================
*/
qboolean SV_ClientHasPendingReliable (client_t *client)
{
	return client->signon_preamble.cursize ||
		client->signon_response.cursize || client->message.cursize;
}

/*
================
SV_FinishClientSignonMessage

Advance client command progress only after the corresponding server milestone
has actually entered the reliable channel.  This keeps commands left over from
an earlier map from completing signon on the new one.
================
*/
static void SV_FinishClientSignonMessage (client_t *client)
{
	switch (client->signon_phase)
	{
	case CLIENT_SIGNON_SERVERINFO_PENDING:
		client->signon_phase = CLIENT_SIGNON_WAIT_PRESPAWN;
		break;
	case CLIENT_SIGNON_PRESPAWN_PENDING:
		client->signon_phase = CLIENT_SIGNON_WAIT_SPAWN;
		break;
	case CLIENT_SIGNON_SPAWN_PENDING:
		client->signon_phase = CLIENT_SIGNON_WAIT_BEGIN;
		break;
	default:
		break;
	}
}

/*
================
SV_SendClientReliable

Send the oldest queued reliable message.  The final spawn response is kept
separate from both earlier and later writes, so sustained updates cannot
reorder it or make it overflow while another reliable is in flight.
================
*/
int SV_SendClientReliable (client_t *client, qboolean *completed_signon)
{
	sizebuf_t *message;
	qboolean finishes_signon = false;
	int result;

	if (completed_signon)
		*completed_signon = false;

	if (client->signon_preamble.cursize)
		message = &client->signon_preamble;
	else if (client->signon_response.cursize)
	{
		message = &client->signon_response;
		finishes_signon = client->sendsignon == PRESPAWN_FLUSH;
	}
	else if (client->message.cursize)
	{
		message = &client->message;
		finishes_signon = client->sendsignon == PRESPAWN_FLUSH;
	}
	else
		return 0;

	result = NET_SendMessage (client->netconnection, message);
	if (result != 1)
		return result;

	if (message == &client->message)
		SZ_Clear (message);
	else
	{
		free (message->data);
		memset (message, 0, sizeof(*message));
	}

	client->last_message = realtime;
	if (completed_signon)
		*completed_signon = finishes_signon;
	return 1;
}

/*
================
SV_IsLegacyClient

True once a client has turned out to have none of the FTE/QSS extensions.
================
*/
static qboolean SV_IsLegacyClient (const client_t *client)
{
	return !client->protocol_pext1 && !client->protocol_pext2;
}

/*
================
SV_AppendSignonMessage

Add to one of the temporary reliable messages that go out ahead of
client->message.
================
*/
static void SV_AppendSignonMessage (sizebuf_t *buf, const sizebuf_t *msg)
{
	byte *data = (byte *) realloc (buf->data, buf->cursize + msg->cursize);

	if (!data)
		Sys_Error ("SV_AppendSignonMessage: out of memory (%d bytes)", buf->cursize + msg->cursize);
	memcpy (data + buf->cursize, msg->data, msg->cursize);
	buf->data = data;
	buf->cursize += msg->cursize;
	buf->maxsize = buf->cursize;
	buf->allowoverflow = false;
	buf->overflowed = false;
}

/*
================
SV_SendServerinfo

Sends the first message from the server to a connected client.
This will be sent on the initial connection and upon each server load.
================
*/
void SV_SendServerinfo (client_t *client)
{
	const char		**s, *noise;
	char			message[2048];
	unsigned int	i; //johnfitz
	qboolean cantruncate;
	qboolean truncated = false;

	SV_VoiceInitClient(client);

	SV_ClearClientSignonMessages (client);
	SV_MinPing_Reset (client);	// signon is stop-and-wait; held acks would stall it
	client->spawned = false;		// need prespawn, spawn, etc
	client->spawnprepared = false;
	client->signon_download = false;
	client->signon_phase = CLIENT_SIGNON_NONE;
	client->forceunderwater = false;
	client->sent_forceunderwater = false;

	//assume some safe defaults if we early out.
	client->limit_unreliable = 1024;
	client->limit_reliable = 8192;
	client->limit_entities = 0;
	client->limit_models = 0;
	client->limit_sounds = 0;

	if (!sv_protocol_pext1 && !sv_protocol_pext2)
	{	//server disabled pext completely, don't bother trying.
		//make sure we try reenabling it again on the next map though. mwahaha.
		client->pextknown = false;
	}
	else if (!client->pextknown)
	{
		MSG_WriteByte (&client->message, svc_stufftext);
		MSG_WriteString (&client->message, "cmd pext\n");
		client->sendsignon = PRESPAWN_FLUSH;
		if (NET_CanSendMessage (client->netconnection))
		{
			if (NET_SendMessage (client->netconnection, &client->message) == 1)
			{
				SZ_Clear (&client->message);
				client->last_message = realtime;
				client->sendsignon = PRESPAWN_DONE;
			}
		}
		return;
	}
	client->protocol_pext1 &= sv_protocol_pext1;
	client->protocol_pext2 &= sv_protocol_pext2;

	if (!(client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
		client->protocol_pext2 &= ~PEXT2_PREDINFO;	//stats can't be deltaed if there's no deltas, so just pretend its not supported on its own.

	//now we know their protocol, pick some real defaults that match the limits of the engine that most defines that protocol's limits.
	switch(client->protocol_pext2?PROTOCOL_FTE_PEXT2:sv.protocol)
	{
	default: //eep
	case PROTOCOL_NETQUAKE:
		client->limit_unreliable	= 1024;
		client->limit_reliable		= 8192;
		if (sv_protocol_pext2&&NET_QSocketGetProQuakeAngleHack(client->netconnection))
			client->limit_entities	= 2048;	//proquake supports more so assume we can use that limit if angles are also available (but only if we're not being strict about protocols)
		else
			client->limit_entities	= 600;	//vanilla sucks.
		client->limit_models		= 256;	//single byte
		client->limit_sounds		= 256;	//single byte
		break;
	case PROTOCOL_VERSION_BJP3:	//from back when people were still trying to avoid abuse
		client->limit_unreliable	= q_min(NET_MAXMESSAGE, 65535-8);
		client->limit_reliable		= q_min(NET_MAXMESSAGE, 65535-8);
		client->limit_entities		= 4096;
		client->limit_models		= 1024;
		client->limit_sounds		= 1024;
		break;
	case PROTOCOL_FITZQUAKE:	//fitzquake didn't get abused quite as much as later engines did.
		client->limit_unreliable	= 32000;
		client->limit_reliable		= 32000;
		client->limit_entities		= 32000;
		client->limit_models		= 2048;
		client->limit_sounds		= 2048;
		break;
	case PROTOCOL_RMQ:			//actually QS - a moving target, so use our server's limits.
		client->limit_unreliable	= 32000;
		client->limit_reliable		= 64000;
		client->limit_entities		= 32000;
		client->limit_models		= 2048;
		client->limit_sounds		= 2048;
		break;
	case PROTOCOL_VERSION_DP7:	//DP's limits are somewhat high too
		client->limit_unreliable	= q_min(NET_MAXMESSAGE, 65535-8);
		client->limit_reliable		= q_min(NET_MAXMESSAGE, 65535-8);
		client->limit_entities		= 32768;
		client->limit_models		= 8192;
		client->limit_sounds		= 4096;
		break;
	case PROTOCOL_FTE_PEXT2:	//not a real protocol in itself, used to indicate QSS's full limits. FTE will match or allow higher.
		client->limit_unreliable	= NET_MAXMESSAGE;	//some safe ethernet limit. these clients should accept pretty much anything, but any routers will not.
		client->limit_reliable		= NET_MAXMESSAGE;	//adhere to fitzquake's limits if we're recording a demoquite large, ip allows 16 bits
		client->limit_entities		= MAX_EDICTS;		//we don't really know, 8k is probably a save guess but could be 32k, 65k, or even more...
		client->limit_models		= MAX_MODELS;		//not really sure, client's problem until >14bits
		client->limit_sounds		= MAX_SOUNDS;		//not really sure, client's problem until >14bits
		break;
	}

	if (!Q_strcmp(NET_QSocketGetTrueAddressString(client->netconnection), "LOCAL"))
	{	//might as well super-size it. demo playback doesn't care. mostly only affects vanilla. we should trigger other warnings if this limit is exceeded so don't worry about testers.
		client->limit_unreliable = client->limit_reliable;
	}
	else
	{	//remote clients must not exceed ip MTUs.
		if (client->limit_unreliable > DATAGRAM_MTU)
			client->limit_unreliable = DATAGRAM_MTU;
	}
	if (client->limit_entities > 0x8000 && !(client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
		client->limit_entities = 0x8000;	//pext2 changes the encoding of entities to support 23 bits instead of dpp7's 15bits or vanilla's 16bits, but our writeentity is lazy.
	if (client->limit_entities > (unsigned int)qcvm->max_edicts)
		client->limit_entities = qcvm->max_edicts;


	//unfortunately we can't split this up, so if its oversized, we'll just let the client complain instead of always kicking them
	client->message.maxsize = sizeof(client->msgbuf);
	if (client->message.maxsize > (int)client->limit_reliable)
		client->message.maxsize = client->limit_reliable;
	if (client->datagram.maxsize > (int)client->limit_unreliable)
		client->datagram.maxsize = client->limit_unreliable;

	NET_QSocketSetMSS(client->netconnection, client->limit_unreliable);

	if (client->message.cursize)
	{	//try and flush the reliable NOW, in case the qc is evil
		if (NET_CanSendMessage (client->netconnection))
		{
			if (NET_SendMessage (client->netconnection, &client->message) == 1)
			{
				SZ_Clear (&client->message);
				client->last_message = realtime;
			}
		}
		// Vanilla derived clients copy the message holding the serverinfo into an
		// 8k stack buffer while they load, so keep anything else out of it.
		if (client->message.cursize && !client->message.overflowed && SV_IsLegacyClient (client))
		{
			SV_AppendSignonMessage (&client->signon_preamble, &client->message);
			SZ_Clear (&client->message);
		}
	}

	client->pextknown = true;	//if its not set yet, it'll probably never get set.
	cantruncate = client->message.cursize == 0;
retry:
	MSG_WriteByte (&client->message, svc_print);
//	sprintf (message, "%c\nFITZQUAKE %1.2f SERVER (%i CRC)\n", 2, FITZQUAKE_VERSION, pr_crc); //johnfitz -- include fitzquake version
	sprintf (message, "%c\n"ENGINE_NAME_AND_VER" Server (%i CRC)\n", 2, qcvm->progscrc); //spike -- quakespasm has moved on, and has its own server capabilities now. Advertising = good, right?
	MSG_WriteString (&client->message,message);

//	lack of serverinfo means any csqc info might as well be sent the lame dp way
/*	if (sv.csqc_progsize)
	{
		MSG_WriteByte (&client->netconnection->message, svc_stufftext);
		MSG_WriteString (&client->netconnection->message, va("csqc_progname %s\n", sv.csqc_progname));
		MSG_WriteByte (&client->netconnection->message, svc_stufftext);
		MSG_WriteString (&client->netconnection->message, va("csqc_progsize %i\n", sv.csqc_progsize));
		MSG_WriteByte (&client->netconnection->message, svc_stufftext);
		MSG_WriteString (&client->netconnection->message, va("csqc_progcrc %i\n", sv.csqc_progcrc));
	}*/
	//let clients know that we support downloads
	//if (client->protocol_pext2 || sv.protocol == PROTOCOL_VERSION_DP7)
	{
		MSG_WriteByte (&client->message, svc_stufftext);
		MSG_WriteString (&client->message, "cl_serverextension_download 1\n");
	}

	MSG_WriteByte (&client->message, svc_serverinfo);

	if (client->protocol_pext1)
	{	//pext stuff takes the form of modifiers to an underlaying protocol
		MSG_WriteLong (&client->message, PROTOCOL_FTE_PEXT1);
		MSG_WriteLong (&client->message, client->protocol_pext1);	//active extensions that the client needs to look out for
	}
	if (client->protocol_pext2)
	{	//pext stuff takes the form of modifiers to an underlaying protocol
		MSG_WriteLong (&client->message, PROTOCOL_FTE_PEXT2);
		MSG_WriteLong (&client->message, client->protocol_pext2);	//active extensions that the client needs to look out for
	}
	MSG_WriteLong (&client->message, sv.protocol); //johnfitz -- sv.protocol instead of PROTOCOL_VERSION
	if (sv.protocol == PROTOCOL_RMQ)
	{
		// mh - now send protocol flags so that the client knows the protocol features to expect
		MSG_WriteLong (&client->message, sv.protocolflags);
	}

	if (client->protocol_pext2 & PEXT2_PREDINFO)
	{
		//if multiple gamedirs were used, we should list all the active ones eg: "id1;hipnotic;rogue;quoth;mod".
		//fixme: engine-specific forced gamedirs like id1/ or qw/ or fte/ are redundant, so don't bother listing them
		//we don't really track that stuff, so I'm just going to report the last one
		MSG_WriteString(&client->message, COM_GetGameNames(false));
	}

	MSG_WriteByte (&client->message, svs.maxclients);

	if (!coop.value && deathmatch.value)
		MSG_WriteByte (&client->message, GAME_DEATHMATCH);
	else
		MSG_WriteByte (&client->message, GAME_COOP);

	MSG_WriteString (&client->message, PR_GetString(qcvm->edicts->v.message));

	//johnfitz -- only send the first 256 model and sound precaches if protocol is 15
	for (i = 1,s = sv.model_precache+1 ; i < MAX_MODELS && i < client->limit_models && *s; s++,i++)
		MSG_WriteString (&client->message, *s);
	MSG_WriteByte (&client->message, 0);
	client->signon_models = i;

	//Spike: if we have svc_precache then use it for sounds. this reduces the stress on the serverinfo message size.
	if (host_client->protocol_pext2 && truncated)
		i=1;	//we tried, it didn't fit.
	else for (i = 1, s = sv.sound_precache+1 ; i < MAX_SOUNDS && i < client->limit_sounds && *s; s++,i++)
		MSG_WriteString (&client->message, *s);
	MSG_WriteByte (&client->message, 0);
	client->signon_sounds = i;
	//johnfitz

	if (svs.serverinfo[0]) // woods
	{
		const char *pre = "//fullserverinfo \"";
		MSG_WriteByte (&client->message, svc_stufftext);
		SZ_Write (&client->message, pre, Q_strlen(pre));
		SZ_Write (&client->message, svs.serverinfo, Q_strlen(svs.serverinfo));
		MSG_WriteString(&client->message, "\"\n");
	}

// send music
	if (qcvm->edicts->v.sounds == -1 && *(noise = PR_GetString(qcvm->edicts->v.noise)) && !strchr(noise, '\"') && !strchr(noise, '\n'))
	{	//world.sounds ==-1 && world.noise!=""
		MSG_WriteByte (&client->message, svc_stufftext);
		MSG_WriteStringUnterminated (&client->message, "music \"");
		MSG_WriteStringUnterminated (&client->message, noise);
		MSG_WriteString(&client->message, "\"\n");
	}
	else
	{
		MSG_WriteByte (&client->message, svc_cdtrack);
		MSG_WriteByte (&client->message, qcvm->edicts->v.sounds);
		MSG_WriteByte (&client->message, qcvm->edicts->v.sounds);
	}

// set view
	MSG_WriteByte (&client->message, svc_setview);
	MSG_WriteShort (&client->message, NUM_FOR_EDICT(client->edict));

// Sphere -- if server is paused we also have to inform the client about that,
// but only if it was issued by a client through Host_Pause_f (i.e. both
// sv.paused and cl.paused are true)
	MSG_WriteByte (&client->message, svc_setpause);
	MSG_WriteByte (&client->message, sv.paused && cl.paused);

	MSG_WriteByte (&client->message, svc_signonnum);
	MSG_WriteByte (&client->message, 1);

	client->signon_phase = CLIENT_SIGNON_SERVERINFO_PENDING;
	client->sendsignon = PRESPAWN_FLUSH;

	SVFTE_SetupFrames(client);

	if (client->message.overflowed && client->limit_models > 64 && cantruncate)
	{
		if (!host_client->protocol_pext2 || truncated)
		{	//first time around we can just drop sounds completely, filling them in later.
			//theoretically we can do the same with models too, but we don't entirely trust clients to handle lightmaps properly when its external bmodels.
			if (client->limit_models > client->limit_sounds || host_client->protocol_pext2)
				client->limit_models /= 2;
			else
				client->limit_sounds /= 2;
		}
		SZ_Clear(&client->message);
		truncated = true;
		goto retry;
	}

	//try and flush the reliable NOW, in case the qc is evil
	if (!client->signon_preamble.cursize && NET_CanSendMessage (client->netconnection))
	{
		if (NET_SendMessage (client->netconnection, &client->message) == 1)
		{
			SZ_Clear (&client->message);
			client->last_message = realtime;
			client->sendsignon = PRESPAWN_DONE;
			SV_FinishClientSignonMessage (client);
		}
	}
	// still queued: stop later updates from being added to the same message
	if (client->sendsignon == PRESPAWN_FLUSH && !client->message.overflowed && SV_IsLegacyClient (client))
	{
		SV_AppendSignonMessage (&client->signon_response, &client->message);
		SZ_Clear (&client->message);
	}

	if (truncated)
		Con_Printf("Protocol limitation (serverinfo) for %s\n", NET_QSocketGetTrueAddressString(client->netconnection));

	//protocol 15 is too limited. let people know that they'll get a crappy experience.
	if (client->limit_entities <= (unsigned)qcvm->num_edicts)
	{
		Con_Warning("Protocol limitation (entities) for %s\n", NET_QSocketGetTrueAddressString(client->netconnection));
		MSG_WriteByte (&client->message, svc_print);
		MSG_WriteByte (&client->message, 2);
		MSG_WriteString (&client->message, "WARNING: ");
		MSG_WriteByte (&client->message, svc_print);
		MSG_WriteString (&client->message, va("The protocol in use is too limited. You will not be able to see all entities (%i / %i)\n", client->limit_entities, qcvm->num_edicts));
	}
	if (client->limit_models < MAX_MODELS && sv.model_precache[client->limit_models])
	{
		for (i = client->limit_models; i < MAX_MODELS && sv.model_precache[i]; i++);
		Con_Warning("Protocol limitation (models) for %s (%i / %i)\n", NET_QSocketGetTrueAddressString(client->netconnection), client->limit_models, i);
		MSG_WriteByte (&client->message, svc_print);
		MSG_WriteByte (&client->message, 2);
		MSG_WriteString (&client->message, "WARNING: ");
		MSG_WriteByte (&client->message, svc_print);
		MSG_WriteString (&client->message, va("The protocol in use is too limited. You will not be able to see all models (%i / %i)\n", client->limit_models, i));
	}
	if (client->limit_sounds < MAX_SOUNDS && sv.sound_precache[client->limit_sounds])
	{
		for (i = client->limit_sounds; i < MAX_SOUNDS && sv.sound_precache[i]; i++);
		Con_Warning("Protocol limitation (sounds) for %s\n", NET_QSocketGetTrueAddressString(client->netconnection));
		MSG_WriteByte (&client->message, svc_print);
		MSG_WriteByte (&client->message, 2);
		MSG_WriteString (&client->message, "WARNING: ");
		MSG_WriteByte (&client->message, svc_print);
		MSG_WriteString (&client->message, va("The protocol in use is too limited. You will not be able to hear all sounds (%i / %i)\n", client->limit_sounds, i));
	}
}

void SV_Pext_f(void)
{
	//this only makes sense on the server. the clientside part only takes the form of 'cmd pext', for compat with clients that don't support this.
	if (cmd_source != src_client)
	{
		if (!cls.state)
		{
			Con_Printf ("Not connected\n");
			return;
		}
		Con_Printf ("Current Protocols:\n");
		if (cl.protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
			Con_Printf ("  Replacement Entity Deltas\n");
		if (cl.protocol_pext2 & PEXT2_PREDINFO)
			Con_Printf ("  Replacement Stats ('predinfo')\n");
		if (cl.protocol == PROTOCOL_NETQUAKE)
			Con_Printf ("  vanilla(15)\n");
		else if (cl.protocol == PROTOCOL_FITZQUAKE)
			Con_Printf ("  fitzquake(666)\n");
		else if (cl.protocol == PROTOCOL_RMQ)
			Con_Printf ("  rmq(999)\n");		
		else
			Con_Printf ("  unknown protocol(%i)\n", cl.protocol);
		return;
	}

	if (!host_client->pextknown && !host_client->spawned)
	{
		int i;
		unsigned int key;
		unsigned int value;
		unsigned int raw_pext1 = 0;
		unsigned int raw_pext2 = 0;
		qboolean saw_pext1 = false;
		qboolean saw_pext2 = false;
		int argc = Cmd_Argc();

		for (i = 1; i + 1 < argc; i+=2)
		{
			key = (unsigned int)strtoul(Cmd_Argv(i), NULL, 0);
			value = (unsigned int)strtoul(Cmd_Argv(i+1), NULL, 0);

			if (key == PROTOCOL_FTE_PEXT1)
			{
				raw_pext1 = value;
				saw_pext1 = true;
				host_client->protocol_pext1 = value & PEXT1_SUPPORTED_SERVER;
			}
			else if (key == PROTOCOL_FTE_PEXT2)
			{
				raw_pext2 = value;
				saw_pext2 = true;
				host_client->protocol_pext2 = value & PEXT2_SUPPORTED_SERVER;
			}
			//else some other extension that we don't know
		}

		host_client->pextknown = true;
		SV_SendServerinfo(host_client);

		if (saw_pext1 || saw_pext2)
			Con_DPrintf("Client %s pext: raw 0x%08x/0x%08x accepted 0x%08x/0x%08x\n",
				NET_QSocketGetOwnerString(host_client->netconnection),
				raw_pext1, raw_pext2,
				host_client->protocol_pext1, host_client->protocol_pext2);
		else
			Con_DPrintf("Client %s pext: no known extension pairs\n",
				NET_QSocketGetOwnerString(host_client->netconnection));
	}
}

static qboolean SV_IsNameTaken(const char *name, client_t *skip) // woods #dupnames
{
	size_t i;
	client_t *cl;

	for (i = 0, cl = svs.clients; i < (size_t)svs.maxclients; i++, cl++)
	{
		if (!cl->active || cl == skip)
			continue;
		if (!q_strcasecmp(cl->name, name))
			return true;
	}
	return false;
}

void SV_CheckDuplicateNames (client_t* client) // woods #dupnames
{
	size_t i;
	unsigned int dupc = 1;
	char newname[32], tmpname[32], *p;
	client_t* cl;
	size_t namelen;
	const char *base_name;

	if (!client->name[0] && !client->desired_name[0])
		return;

	// Use preferred base name when available.
	base_name = client->desired_name[0] ? client->desired_name : client->name;
	q_strlcpy(newname, base_name, sizeof(newname));

	while (1)
	{
		for (i = 0, cl = svs.clients; i < (size_t)svs.maxclients; i++, cl++)
		{ // Check for duplicate names
			if (!cl->active || cl == client)
				continue;
			if (!q_strcasecmp(cl->name, newname))
				break;
		}

		if (i == (size_t)svs.maxclients)
			break;  // no duplicate found

		p = newname;

		if (newname[0] == '(')
		{ // Check if name already has a numeric prefix and strip it
			if (newname[2] == ')')
				p = newname + 3;
			else if (newname[3] == ')')
				p = newname + 4;
		}

		q_strlcpy(tmpname, p, sizeof(tmpname));

		// Check if we have enough space for prefix
		namelen = strlen(tmpname);
		if (namelen + 5 >= sizeof(newname))  // "(xxx)" needs 5 chars max
		{
			tmpname[sizeof(newname) - 5] = 0; // Truncate base name to make room for prefix
		}

		// Add new numeric prefix with safe snprintf
		if (dupc < 100)
		{
			q_snprintf(newname, sizeof(newname), "(%u)%s", dupc++, tmpname);
			newname[sizeof(newname) - 1] = 0;
		}
		else
			break; // Prevent excessive duplicates
	}

	// If name changed, update client name and userinfo safely
	if (strcmp(client->name, newname))
	{
		q_strlcpy(client->name, newname, sizeof(client->name));
		Info_SetKey(client->userinfo, sizeof(client->userinfo), "name", client->name);
		if (client->edict)
		{
			client->edict->v.netname = PR_SetEngineString(client->name);
			PR_InvalidateFindEntvar (qcvm, netname);
		}
	}
}

void SV_ReapplyPreferredNames(client_t *skip) // woods #dupnames
{
	client_t *client;
	client_t *saved_host;
	qcvm_t *saved_vm;
	size_t i;

	if (sv_reclaiming_names)
		return;

	sv_reclaiming_names = true;
	saved_host = host_client;
	saved_vm = qcvm;

	// This helper can run from console/network disconnect paths where no QC VM
	// is active. Reclaim under the server VM so PR_SetEngineString is valid.
	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(&sv.qcvm);

	for (i = 0, client = svs.clients; i < (size_t)svs.maxclients; i++, client++)
	{
		const char *preferred;

		if (!client->active || client == skip)
			continue;
		if (!client->desired_name[0])
			continue;

		preferred = client->desired_name;

		// Already using preferred name.
		if (!strcmp(client->name, preferred))
			continue;

		// Name still taken by someone else.
		if (SV_IsNameTaken(preferred, client))
			continue;

		// Reclaim via update path so networking stays consistent.
		host_client = client;
		SV_UpdateInfo((int)(client - svs.clients) + 1, "name", preferred);
	}

	PR_SwitchQCVM(NULL);
	PR_SwitchQCVM(saved_vm);
	host_client = saved_host;
	sv_reclaiming_names = false;
}

/*
================
SV_ConnectClient

Initializes a client_t for a new net connection.  This will only be called
once for a player each game, not once for each level change.
================
*/
void SV_ConnectClient (int clientnum)
{
	edict_t			*ent;
	client_t		*client;
	int				edictnum;
	struct qsocket_s *netconnection;
	int				i;
	unsigned int	next_antilag_epoch;
	float			spawn_parms[NUM_TOTAL_SPAWN_PARMS];

	client = svs.clients + clientnum;

	for (i = 0; i < svs.maxclients; i++)
		svs.clients[i].chat_ignore[clientnum >> 3] &= ~(1u << (clientnum & 7));

	if (client->netconnection)
		Con_DPrintf ("Client %s connected\n", NET_QSocketGetTrueAddressString(client->netconnection));
	else
		Con_DPrintf ("Bot connected\n");

	edictnum = clientnum+1;

	ent = EDICT_NUM(edictnum);

// set up the client_t
	netconnection = client->netconnection;
	next_antilag_epoch = client->antilag_epoch + 1;
	if (!next_antilag_epoch)
		next_antilag_epoch = 1;
	net_activeconnections++;

	if (sv.loadgame)
		memcpy (spawn_parms, client->spawn_parms, sizeof(spawn_parms));
	SV_ClearClientSignonMessages (client);
	memset (client, 0, sizeof(*client));
	client->netconnection = netconnection;

	strcpy (client->name, "unconnected");
	// Set when first real name is decoded from userinfo.
	client->desired_name[0] = 0;
	client->active = true;
	client->spawned = false;
	client->edict = ent;
	client->antilag_epoch = next_antilag_epoch;
	client->message.data = client->msgbuf;
	client->message.maxsize = sizeof(client->msgbuf);
	client->message.allowoverflow = true;		// we can catch it

	client->datagram.data = client->datagram_buf;
	client->datagram.maxsize = sizeof(client->datagram_buf);
	client->datagram.allowoverflow = true;		//simply ignored on overflow

	client->pextknown = false;
	client->protocol_pext1 = 0;
	client->protocol_pext2 = 0;

	if (sv.loadgame)
		memcpy (client->spawn_parms, spawn_parms, sizeof(spawn_parms));
	else
	{
	// call the progs to get default spawn parms for the new client
		PR_ExecuteProgram (pr_global_struct->SetNewParms);
		for (i=0 ; i<NUM_BASIC_SPAWN_PARMS ; i++)
			client->spawn_parms[i] = (&pr_global_struct->parm1)[i];
		for ( ; i< NUM_TOTAL_SPAWN_PARMS ; i++)
		{
			ddef_t *g = ED_FindGlobal(va("parm%i", i+1));
			client->spawn_parms[i] = g?qcvm->globals[g->ofs]:0;
		}
	}

	SV_SendServerinfo (client);
}


/*
===================
SV_CheckForNewClients

===================
*/
void SV_CheckForNewClients (void)
{
	struct qsocket_s	*ret;
	int				i;

//
// check for new connections
//
	while (1)
	{
		ret = NET_CheckNewConnections ();
		if (!ret)
			break;

	//
	// init a new client structure
	//
		for (i=0 ; i<svs.maxclients ; i++)
			if (!svs.clients[i].active)
				break;
		if (i == svs.maxclients)
			Sys_Error ("Host_CheckForNewClients: no free clients");

		svs.clients[i].netconnection = ret;
		SV_ConnectClient (i);
	}
}


/*
===============================================================================

FRAME UPDATES

===============================================================================
*/

/*
==================
SV_ClearDatagram

==================
*/
void SV_ClearDatagram (void)
{
	SZ_Clear (&sv.datagram);
}

/*
=============================================================================

The PVS must include a small area around the client to allow head bobbing
or other small motion on the client side.  Otherwise, a bob might cause an
entity that should be visible to not show up, especially when the bob
crosses a waterline.

=============================================================================
*/

void SV_SetupSkyRoom(char *value)
{
	sv.skyroom_pos_known = true;

	sv.skyroom_pos[0] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;
	sv.skyroom_pos[1] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;
	sv.skyroom_pos[2] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;
	sv.skyroom_pos[3] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;

//	sv.skyroom_orientation[3] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;
//	sv.skyroom_orientation[0] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;
//	sv.skyroom_orientation[1] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;
//	sv.skyroom_orientation[2] = strtod(value, &value); while(*value == ' ' || *value == '\t') value++;
}


/*
=============================================================================

OBSERVER VISIBILITY -- woods #observervis

Original maps (dm3...) are not watervised, so a player above water is never
sent the entities below it, even when a vised client map shows clear water.
That is part of how those maps are played. QC can widen it for observers by
setting .viewpvsflags (VIEWPVS_*) on their client edict:

- a valid external .vis that replaced the map's vis is used for them when it
  opens no liquid they did not ask for, while players keep the BSP's own vis
  (sv_external_vis_players);
- otherwise (and for asked-for liquids that table does not open) the PVS is widened across liquid surfaces: air and liquid leafs
  are linked where opposite-facing liquid faces on one plane overlap (each
  face is only in the leafs on its own side), and a leaf visible in the
  player PVS adds the PVS of the leaf on the other side. One crossing only:
  an unvised liquid leaf sees its whole connected body (tunnels included), so
  chaining crossings would flood the rest of the map.

=============================================================================
*/

typedef struct
{
	int a, b;		// world leaf indices on either side of a liquid surface, a < b
	int liquid;		// VIEWPVS_* bit
	int seen;		// 1: the map's vis table already sees across, 2: the BSP's own table does
} sv_liquidlink_t;

typedef struct
{
	msurface_t *surf;
	int leaf;
} sv_liquidface_t;

static struct
{
	qmodel_t *model;
	int generation;
	qboolean built;
	sv_liquidlink_t *links;
	int numlinks;
	int extopens;	// liquids the external .vis sees through and the BSP's own vis does not
	byte *merged;	// scratch: leafs whose PVS this widening already merged
	int merged_bytes;
} sv_liquid;

static int SV_LiquidSurfaceBit (int flags)
{
	if (!(flags & SURF_DRAWTURB))
		return 0;
	if (flags & SURF_DRAWTELE)
		return VIEWPVS_TELE;
	if (flags & SURF_DRAWLAVA)
		return VIEWPVS_LAVA;
	if (flags & SURF_DRAWSLIME)
		return VIEWPVS_SLIME;
	if (flags & SURF_DRAWWATER)
		return VIEWPVS_WATER;
	return 0;
}

static int SV_LiquidFaceCompare (const void *pa, const void *pb)
{
	const sv_liquidface_t *a = (const sv_liquidface_t *)pa;
	const sv_liquidface_t *b = (const sv_liquidface_t *)pb;
	uintptr_t x = (uintptr_t)a->surf->plane, y = (uintptr_t)b->surf->plane;
	if (x != y)
		return x < y ? -1 : 1;
	return a->leaf - b->leaf;
}

static int SV_LiquidLinkCompare (const void *pa, const void *pb)
{
	const sv_liquidlink_t *a = (const sv_liquidlink_t *)pa;
	const sv_liquidlink_t *b = (const sv_liquidlink_t *)pb;
	if (a->a != b->a)
		return a->a - b->a;
	if (a->b != b->b)
		return a->b - b->b;
	return a->liquid - b->liquid;
}

// opposite faces of one liquid boundary: same plane, other side, overlapping.
// Neighbouring tiles of a subdivided surface share only an edge, so the
// in-plane axes need real overlap; only the flat (plane) axis gets slack.
static qboolean SV_LiquidFacesMeet (const msurface_t *s1, const msurface_t *s2)
{
	int k;
	if ((s1->flags & SURF_PLANEBACK) == (s2->flags & SURF_PLANEBACK))
		return false;
	if (SV_LiquidSurfaceBit (s1->flags) != SV_LiquidSurfaceBit (s2->flags))
		return false;
	for (k = 0; k < 3; k++)
	{
		qboolean flat = s1->maxs[k] - s1->mins[k] < 0.5f && s2->maxs[k] - s2->mins[k] < 0.5f;
		if (flat)
		{
			if (s1->mins[k] > s2->maxs[k] + 0.5f || s2->mins[k] > s1->maxs[k] + 0.5f)
				return false;
		}
		else if (s1->mins[k] >= s2->maxs[k] - 0.1f || s2->mins[k] >= s1->maxs[k] - 0.1f)
			return false;
	}
	return true;
}

static qboolean SV_PVSHasLeaf (const byte *pvs, int leafnum)
{
	return (pvs[(leafnum - 1) >> 3] & (1 << ((leafnum - 1) & 7))) != 0;
}

static void SV_BuildLiquidLinks (qmodel_t *wm)
{
	sv_liquidface_t *faces = NULL;
	sv_liquidlink_t *links = NULL;
	int numfaces = 0, maxfaces = 0, numlinks = 0, maxlinks = 0;
	int i, j, k, m, out;

	free (sv_liquid.links);
	free (sv_liquid.merged);
	memset (&sv_liquid, 0, sizeof(sv_liquid));
	sv_liquid.model = wm;
	sv_liquid.generation = mod_generation;
	sv_liquid.built = true;

	for (i = 1; i <= wm->numleafs; i++)	// world visleafs are 1..numleafs
	{
		mleaf_t *leaf = &wm->leafs[i];
		if (leaf->contents == CONTENTS_SOLID || leaf->contents == CONTENTS_SKY)
			continue;
		for (j = 0; j < leaf->nummarksurfaces; j++)
		{
			msurface_t *surf = leaf->firstmarksurface[j];
			if (!surf || !surf->plane || !SV_LiquidSurfaceBit (surf->flags))
				continue;
			if (numfaces == maxfaces)
			{
				maxfaces = maxfaces ? maxfaces * 2 : 256;
				faces = (sv_liquidface_t *) realloc (faces, maxfaces * sizeof(*faces));
				if (!faces)
					Sys_Error ("SV_BuildLiquidLinks: out of memory");
			}
			faces[numfaces].surf = surf;
			faces[numfaces].leaf = i;
			numfaces++;
		}
	}

	if (numfaces > 1)
		qsort (faces, numfaces, sizeof(*faces), SV_LiquidFaceCompare);
	for (i = 0; i < numfaces; i = j)
	{
		for (j = i + 1; j < numfaces && faces[j].surf->plane == faces[i].surf->plane; j++)
			;
		for (k = i; k < j; k++)
		{
			for (m = k + 1; m < j; m++)
			{
				const sv_liquidface_t *f1 = &faces[k], *f2 = &faces[m];
				if (f1->leaf == f2->leaf ||
					wm->leafs[f1->leaf].contents == wm->leafs[f2->leaf].contents ||
					!SV_LiquidFacesMeet (f1->surf, f2->surf))
					continue;
				if (numlinks == maxlinks)
				{
					maxlinks = maxlinks ? maxlinks * 2 : 64;
					links = (sv_liquidlink_t *) realloc (links, maxlinks * sizeof(*links));
					if (!links)
						Sys_Error ("SV_BuildLiquidLinks: out of memory");
				}
				links[numlinks].a = q_min (f1->leaf, f2->leaf);
				links[numlinks].b = q_max (f1->leaf, f2->leaf);
				links[numlinks].liquid = SV_LiquidSurfaceBit (f1->surf->flags);
				numlinks++;
			}
		}
	}
	free (faces);

	if (numlinks > 1)
		qsort (links, numlinks, sizeof(*links), SV_LiquidLinkCompare);
	// drop duplicates; note which vis tables already see across each crossing
	for (i = 0, out = 0; i < numlinks; i++)
	{
		int table;
		if (out && !SV_LiquidLinkCompare (&links[i], &links[out - 1]))
			continue;
		links[i].seen = 0;
		for (table = 0; table < 2; table++)
		{
			qboolean bspvis = table == 1;
			if (SV_PVSHasLeaf (Mod_LeafPVSTable (&wm->leafs[links[i].a], wm, bspvis), links[i].b) &&
				SV_PVSHasLeaf (Mod_LeafPVSTable (&wm->leafs[links[i].b], wm, bspvis), links[i].a))
				links[i].seen |= 1 << table;
		}
		if (wm->bspvis_leafs && (links[i].seen & 1) && !(links[i].seen & 2))
			sv_liquid.extopens |= links[i].liquid;
		links[out++] = links[i];
	}
	numlinks = out;

	sv_liquid.links = links;
	sv_liquid.numlinks = numlinks;
	Con_DPrintf ("%s: %d liquid crossings for observer visibility (external .vis opens %d)\n",
		wm->name, numlinks, sv_liquid.extopens);
}

static void SV_EnsureLiquidLinks (qmodel_t *wm)
{
	if (!sv_liquid.built || sv_liquid.model != wm || sv_liquid.generation != mod_generation)
		SV_BuildLiquidLinks (wm);
}

// out starts as base | extra; neither is modified. Rows come from the bspvis
// table; crossings any merged table (seenmask, liquidlink seen bits) already
// sees across add nothing.
static void SV_WidenPVSAcrossLiquids (const byte *base, const byte *extra, byte *out, int bytes, qmodel_t *wm, int liquids, qboolean bspvis, int seenmask)
{
	int i, side, j;

	SV_EnsureLiquidLinks (wm);
	if (!sv_liquid.numlinks)
		return;

	if (sv_liquid.merged_bytes < bytes)
	{
		sv_liquid.merged = (byte *) realloc (sv_liquid.merged, bytes);
		if (!sv_liquid.merged)
			Sys_Error ("SV_WidenPVSAcrossLiquids: realloc() failed on %d bytes", bytes);
		sv_liquid.merged_bytes = bytes;
	}
	memset (sv_liquid.merged, 0, bytes);

	for (i = 0; i < sv_liquid.numlinks; i++)
	{
		const sv_liquidlink_t *l = &sv_liquid.links[i];
		if (!(l->liquid & liquids) || (l->seen & seenmask))
			continue;
		for (side = 0; side < 2; side++)
		{
			int from = side ? l->b : l->a;
			int to = side ? l->a : l->b;
			byte *row;
			if (!(SV_PVSHasLeaf (base, from) || (extra && SV_PVSHasLeaf (extra, from))) ||
				SV_PVSHasLeaf (sv_liquid.merged, to))
				continue;
			sv_liquid.merged[(to - 1) >> 3] |= 1 << ((to - 1) & 7);
			row = Mod_LeafPVSTable (&wm->leafs[to], wm, bspvis);
			for (j = 0; j < bytes - 3; j += 4)
				*(uint32_t *)&out[j] |= *(uint32_t *)&row[j];
			out[(to - 1) >> 3] |= 1 << ((to - 1) & 7);
		}
	}
}

static int SV_ClientViewPVSFlags (client_t *client)
{
	eval_t *val;
	if (!sv_observer_vis.value || !client->edict)
		return 0;
	val = GetEdictFieldValue (client->edict, sv.qcvm.extfields.viewpvsflags);
	// range check before converting: QC can store anything, NaN included
	if (!val || !(val->_float > 0.0f && val->_float < (float)(VIEWPVS_ALL + 1)))
		return 0;
	return (int)val->_float & VIEWPVS_ALL;
}

// The vis table players get (true: the BSP's own, when an external .vis
// replaced it). Every client's PVS starts from it, so observer flags only ever
// add: a separately computed external table can also close sightlines the
// BSP's own vis keeps. *extratable (-1 none, else a bspvis value) is a table
// whose PVS an observer also merges; *widen the liquids to widen across.
static qboolean SV_ClientVisTable (int viewflags, qmodel_t *worldmodel, int *widen, int *extratable)
{
	int liquids = viewflags & VIEWPVS_LIQUIDS;
	qboolean playerbsp;

	*widen = liquids;
	*extratable = -1;
	if (!worldmodel->bspvis_leafs)
		return false;	// no external .vis replaced it; one table only
	if (sv_external_vis_players.value >= 2)
		playerbsp = deathmatch.value != 0;
	else
		playerbsp = sv_external_vis_players.value == 0;
	if (playerbsp && liquids)
	{
		// the external table is exact, but only usable if it opens nothing the
		// observer did not ask for (e.g. water when only teleporters were)
		SV_EnsureLiquidLinks (worldmodel);
		if ((liquids & sv_liquid.extopens) == sv_liquid.extopens)
			*extratable = 0;
	}
	return playerbsp;
}

// Slot-owned storage survives client_t resets without leaking allocations.
// Model generation and leaf membership determine validity, including slot reuse.
#define FATPVS_MAX_KEY_LEAFS 64
typedef struct
{
	byte *pvs;
	int capacity;
	int bytes;
	mleaf_t *keyleafs[FATPVS_MAX_KEY_LEAFS];
	int numkeyleafs;
	qmodel_t *keymodel;
	int keygeneration;
	qboolean keybspvis;
	qboolean keyvalid;
	unsigned int pvs_serial;
	// woods #observervis -- base pvs widened across liquid surfaces
	byte *liq_pvs;
	int liq_capacity;
	unsigned int liq_base_serial;
	unsigned int liq_extra_serial;	// 0 when no extra table was merged
	int liq_flags;
	unsigned int liq_pvs_serial;
	qboolean liq_keyvalid;
	// woods #observervis -- everything visible (VIEWPVS_IGNOREPVS)
	byte *all_pvs;
	int all_bytes;
	unsigned int all_pvs_serial;
	byte *sky_pvs;
	int sky_capacity;
	mleaf_t *sky_keyleafs[FATPVS_MAX_KEY_LEAFS];
	int sky_numkeyleafs;
	unsigned int sky_base_serial;
	unsigned int sky_pvs_serial;
	qboolean sky_keyvalid;
} fatpvs_cache_t;

static unsigned int sv_fatpvs_next_serial = 1;
static unsigned int sv_client_fatpvs_serial;
static unsigned int SV_ClientFatPVSSerial (void)
{
	return sv_client_fatpvs_serial;
}
static unsigned int SV_NextFatPVSSerial (void)
{
	unsigned int s = sv_fatpvs_next_serial++;
	if (!s)
		s = sv_fatpvs_next_serial++;
	return s;
}

static fatpvs_cache_t fatpvs_cache; // renderer and general QC visibility queries
static fatpvs_cache_t client_fatpvs[MAX_SCOREBOARD];
static fatpvs_cache_t client_fatpvs_extra[MAX_SCOREBOARD];	// woods #observervis -- observers' second vis table

static qboolean SV_AddToFatPVS (vec3_t org, mnode_t *node, qmodel_t *worldmodel, byte *out, int bytes, qboolean bspvis)
{
	qboolean any = false;
	while (1)
	{
		mplane_t *plane;
		float d;
		if (node->contents < 0)
		{
			if (node->contents != CONTENTS_SOLID)
			{
				int i;
				byte *pvs = Mod_LeafPVSTable ((mleaf_t *)node, worldmodel, bspvis);
				for (i = 0; i < bytes - 3; i += 4)
					*(uint32_t *)&out[i] |= *(uint32_t *)&pvs[i];
				any = true;
			}
			return any;
		}
		plane = node->plane;
		d = plane->type < 3 ? org[plane->type] - plane->dist : DotProduct (org, plane->normal) - plane->dist;
		if (d > 8)
			node = node->children[0];
		else if (d < -8)
			node = node->children[1];
		else
		{
			any |= SV_AddToFatPVS (org, node->children[0], worldmodel, out, bytes, bspvis);
			node = node->children[1];
		}
	}
}

/*
=============
SV_FindFatPVSLeafs

The non-solid leafs SV_AddToFatPVS would merge, in its order. Returns -1 if
there are more than fit in the key.
=============
*/
static int SV_FindFatPVSLeafs (vec3_t org, mnode_t *node, mleaf_t **leafs, int count)
{
	mplane_t	*plane;
	float	d;

	while (1)
	{
		if (node->contents < 0)
		{
			if (node->contents != CONTENTS_SOLID)
			{
				if (count < 0 || count == FATPVS_MAX_KEY_LEAFS)
					return -1;
				leafs[count++] = (mleaf_t *)node;
			}
			return count;
		}

		plane = node->plane;
		if (plane->type < 3)
			d = org[plane->type] - plane->dist;
		else
			d = DotProduct (org, plane->normal) - plane->dist;
		if (d > 8)
			node = node->children[0];
		else if (d < -8)
			node = node->children[1];
		else
		{	// go down both
			count = SV_FindFatPVSLeafs (org, node->children[0], leafs, count);
			if (count < 0)
				return -1;
			node = node->children[1];
		}
	}
}

/*
=============
SV_FatPVS

Calculates a PVS that is the inclusive or of all leafs within 8 pixels of the
given point.
=============
*/
static byte *SV_FatPVSForCache (fatpvs_cache_t *cache, vec3_t org, qmodel_t *worldmodel, qboolean bspvis)
{
	mleaf_t *leafs[FATPVS_MAX_KEY_LEAFS];
	int i, numleafs;
	qboolean any;

	cache->bytes = (worldmodel->numleafs + 31) / 8;
	if (!cache->pvs || cache->bytes > cache->capacity)
	{
		cache->capacity = cache->bytes;
		cache->pvs = (byte *) realloc (cache->pvs, cache->capacity);
		if (!cache->pvs)
			Sys_Error ("SV_FatPVS: realloc() failed on %d bytes", cache->capacity);
		cache->keyvalid = false;
	}

	numleafs = SV_FindFatPVSLeafs (org, worldmodel->nodes, leafs, 0);
	if (cache->keyvalid && numleafs >= 0 && numleafs == cache->numkeyleafs &&
		worldmodel == cache->keymodel && mod_generation == cache->keygeneration &&
		bspvis == cache->keybspvis &&
		!memcmp (leafs, cache->keyleafs, numleafs * sizeof(leafs[0])))
		return cache->pvs;

	memset (cache->pvs, 0, cache->bytes);
	if (numleafs >= 0)
	{
		for (i = 0; i < numleafs; i++)
		{
			byte *pvs = Mod_LeafPVSTable (leafs[i], worldmodel, bspvis);
			int j;
			for (j = 0; j < cache->bytes - 3; j += 4)
				*(uint32_t *)&cache->pvs[j] |= *(uint32_t *)&pvs[j];
		}
		any = numleafs > 0;
	}
	else
		any = SV_AddToFatPVS (org, worldmodel->nodes, worldmodel, cache->pvs, cache->bytes, bspvis);
	if (!any)
		memset (cache->pvs, 0xff, cache->bytes);

	cache->pvs_serial = SV_NextFatPVSSerial ();
	cache->keyvalid = numleafs >= 0;
	if (cache->keyvalid)
	{
		memcpy (cache->keyleafs, leafs, numleafs * sizeof(leafs[0]));
		cache->numkeyleafs = numleafs;
		cache->keymodel = worldmodel;
		cache->keygeneration = mod_generation;
		cache->keybspvis = bspvis;
	}
	return cache->pvs;
}

byte *SV_FatPVS (vec3_t org, qmodel_t *worldmodel)
{
	return SV_FatPVSForCache (&fatpvs_cache, org, worldmodel, false);
}

static byte *SV_ClientFatPVSFlags (client_t *client, vec3_t org, qmodel_t *worldmodel, int viewflags)
{
	fatpvs_cache_t *cache = &client_fatpvs[client - svs.clients];
	int liquids, extratable;
	qboolean bspvis = SV_ClientVisTable (viewflags, worldmodel, &liquids, &extratable);
	byte *pvs, *extra = NULL;
	unsigned int serial, extraserial = 0;
	mleaf_t *skyleafs[FATPVS_MAX_KEY_LEAFS];
	int numskyleafs, i;
	vec3_t skyorg;

	if (viewflags & VIEWPVS_IGNOREPVS)
	{
		int bytes = (worldmodel->numleafs + 31) / 8;
		if (!cache->all_pvs || cache->all_bytes != bytes)
		{
			cache->all_pvs = (byte *) realloc (cache->all_pvs, bytes);
			if (!cache->all_pvs)
				Sys_Error ("SV_ClientFatPVS: realloc() failed on %d bytes", bytes);
			memset (cache->all_pvs, 0xff, bytes);
			cache->all_bytes = bytes;
			cache->all_pvs_serial = SV_NextFatPVSSerial ();
		}
		sv_client_fatpvs_serial = cache->all_pvs_serial;
		return cache->all_pvs;
	}

	pvs = SV_FatPVSForCache (cache, org, worldmodel, bspvis);
	serial = cache->pvs_serial;

	if (extratable >= 0)
	{
		fatpvs_cache_t *xcache = &client_fatpvs_extra[client - svs.clients];
		extra = SV_FatPVSForCache (xcache, org, worldmodel, extratable != 0);
		extraserial = xcache->pvs_serial;
	}

	// observer: player PVS | extra table, widened across the asked-for liquids
	// no merged table already sees through
	if (liquids)
	{
		if (!(cache->liq_keyvalid && cache->liq_base_serial == serial &&
			cache->liq_extra_serial == extraserial &&
			cache->liq_flags == liquids && cache->liq_capacity >= cache->bytes))
		{
			if (cache->liq_capacity < cache->bytes)
			{
				cache->liq_capacity = cache->bytes;
				cache->liq_pvs = (byte *) realloc (cache->liq_pvs, cache->liq_capacity);
				if (!cache->liq_pvs)
					Sys_Error ("SV_ClientFatPVS: realloc() failed on %d bytes", cache->liq_capacity);
			}
			int seenmask = (bspvis ? 2 : 1) | (extra ? (extratable ? 2 : 1) : 0);
			memcpy (cache->liq_pvs, pvs, cache->bytes);
			if (extra)
			{
				int j;
				for (j = 0; j < cache->bytes - 3; j += 4)
					*(uint32_t *)&cache->liq_pvs[j] |= *(uint32_t *)&extra[j];
			}
			SV_WidenPVSAcrossLiquids (pvs, extra, cache->liq_pvs, cache->bytes, worldmodel, liquids, bspvis, seenmask);
			cache->liq_base_serial = serial;
			cache->liq_extra_serial = extraserial;
			cache->liq_flags = liquids;
			cache->liq_pvs_serial = SV_NextFatPVSSerial ();
			cache->liq_keyvalid = true;
		}
		pvs = cache->liq_pvs;
		serial = cache->liq_pvs_serial;
	}

	if (!sv.skyroom_pos_known)
	{
		sv_client_fatpvs_serial = serial;
		return pvs;
	}

	// The union must not change the layer below, or a previous skyroom view
	// can leak into subsequent snapshots. Cache the merged result per client
	// keyed on (below serial, skyroom leaf set) so stationary skyroom
	// snapshots keep a stable serial without rebuilding box-PVS bitsets.
	VectorMA (sv.skyroom_pos, sv.skyroom_pos[3], org, skyorg);
	numskyleafs = SV_FindFatPVSLeafs (skyorg, worldmodel->nodes, skyleafs, 0);
	if (cache->sky_keyvalid && cache->sky_base_serial == serial &&
		cache->sky_capacity >= cache->bytes &&
		numskyleafs >= 0 && numskyleafs == cache->sky_numkeyleafs &&
		!memcmp (skyleafs, cache->sky_keyleafs, numskyleafs * sizeof(skyleafs[0])))
	{
		sv_client_fatpvs_serial = cache->sky_pvs_serial;
		return cache->sky_pvs;
	}

	if (cache->sky_capacity < cache->bytes)
	{
		cache->sky_capacity = cache->bytes;
		cache->sky_pvs = (byte *) realloc (cache->sky_pvs, cache->sky_capacity);
		if (!cache->sky_pvs)
			Sys_Error ("SV_ClientFatPVS: realloc() failed on %d bytes", cache->sky_capacity);
	}
	memcpy (cache->sky_pvs, pvs, cache->bytes);
	if (numskyleafs >= 0)
	{
		for (i = 0; i < numskyleafs; i++)
		{
			byte *spvs = Mod_LeafPVSTable (skyleafs[i], worldmodel, bspvis);
			int j;
			for (j = 0; j < cache->bytes - 3; j += 4)
				*(uint32_t *)&cache->sky_pvs[j] |= *(uint32_t *)&spvs[j];
		}
		memcpy (cache->sky_keyleafs, skyleafs, numskyleafs * sizeof(skyleafs[0]));
		cache->sky_numkeyleafs = numskyleafs;
		cache->sky_base_serial = serial;
		cache->sky_keyvalid = true;
	}
	else
	{
		SV_AddToFatPVS (skyorg, worldmodel->nodes, worldmodel, cache->sky_pvs, cache->bytes, bspvis);
		cache->sky_keyvalid = false;
	}
	cache->sky_pvs_serial = SV_NextFatPVSSerial ();
	sv_client_fatpvs_serial = cache->sky_pvs_serial;
	return cache->sky_pvs;
}

static byte *SV_ClientFatPVS (client_t *client, vec3_t org, qmodel_t *worldmodel)
{
	return SV_ClientFatPVSFlags (client, org, worldmodel, SV_ClientViewPVSFlags (client));
}

/*
=============
SV_EdictInPVS -- woods #iwshowbboxes
=============
*/
qboolean SV_EdictInPVS (edict_t* test, byte* pvs)
{
	unsigned int i;
	for (i = 0; i < test->num_leafs; i++)
		if (pvs[test->leafnums[i] >> 3] & (1 << (test->leafnums[i] & 7)))
			return true;
	return false;
}

// What this client may see from its eye, under the same player/observer
// policy as its entity updates. For MULTICAST_PVS.
byte *SV_ClientViewPVS (client_t *client, qmodel_t *worldmodel)
{
	vec3_t org;
	VectorAdd (client->edict->v.origin, client->edict->v.view_ofs, org);
	return SV_ClientFatPVS (client, org, worldmodel);
}

//=============================================================================

/*
=============
SV_WriteEntitiesToClient

=============
*/
void SV_WriteEntitiesToClient (client_t *client, sizebuf_t *msg)
{
	edict_t	*clent = client->edict;
	unsigned int		e, i, maxedict=qcvm->num_edicts;
	unsigned int		pvs_serial = 0;
	int		bits;
	byte	*pvs;
	vec3_t	org;
	float	miss;
	const float	*netorigin;
	edict_t	*ent;
	eval_t	*val;
	int maxsize = msg->maxsize;
	unsigned int effects;
	int scale = ENTSCALE_DEFAULT;
	qboolean ignorepvs;

	//try to avoid sounds getting lost. flickering entities are weird, but missing sounds+particles are just eerie.
	maxsize -= client->datagram.cursize;
	maxsize -= sv.datagram.cursize;
	if (maxsize < 0)
		maxsize = 0;

	if (maxedict > client->limit_entities)
		maxedict = client->limit_entities;

// find the client's PVS
	VectorAdd (clent->v.origin, clent->v.view_ofs, org);
	pvs = SV_ClientFatPVS (client, org, qcvm->worldmodel);
	pvs_serial = sv_client_fatpvs_serial;
	ignorepvs = (SV_ClientViewPVSFlags (client) & VIEWPVS_IGNOREPVS) != 0;	// woods #observervis

// send over all entities (excpet the client) that touch the pvs
	ent = NEXT_EDICT(qcvm->edicts);
	for (e=1 ; e<maxedict ; e++, ent = NEXT_EDICT(ent))
	{
		if (ent->free)
			continue;
		val = GetEdictFieldValue(ent, qcvm->extfields.customizeentityforclient);
		if (val && val->function)
		{
			pr_global_struct->self = EDICT_TO_PROG(ent);	//ent being customised
			pr_global_struct->other = EDICT_TO_PROG(clent);//player they're being customised for
			PR_ExecuteProgram(val->function);
			if (!G_FLOAT(OFS_RETURN))
				continue;
		}

		if (ent != clent)	// clent is ALLWAYS sent
		{
			// ignore ents without visible models
			if (!ent->v.modelindex || !PR_GetString(ent->v.model)[0])
				continue;

			//johnfitz -- don't send model>255 entities if protocol is 15
			if ((unsigned int)ent->v.modelindex >= client->limit_models)
				continue;

			// ignore if not touching a PV leaf (woods #observervis -- unless VIEWPVS_IGNOREPVS)
			if (!ignorepvs)
			{
			for (i=0 ; i < ent->num_leafs ; i++)
				if (pvs[ent->leafnums[i] >> 3] & (1 << (ent->leafnums[i]&7) ))
					break;
			
			// ericw -- added ent->num_leafs < MAX_ENT_LEAFS condition.
			//
			// if ent->num_leafs == MAX_ENT_LEAFS, the ent is visible from too many leafs
			// for us to say whether it's in the PVS, so don't try to vis cull it.
			// this commonly happens with rotators, because they often have huge bboxes
			// spanning the entire map, or really tall lifts, etc.
			// woods #pvsoverflow -- on overflow, fall back to testing the whole box against the pvs
			if (i == ent->num_leafs && (ent->num_leafs < MAX_ENT_LEAFS || !SV_BoxInPVSWithSerial(ent->v.absmin, ent->v.absmax, pvs, pvs_serial, qcvm->worldmodel, qcvm->worldmodel->nodes)))
				continue;		// not visible
			}
		}

		val = GetEdictFieldValue(ent, qcvm->extfields.nodrawtoclient);
		if (val && val->edict == EDICT_TO_PROG(clent))
			continue;
		val = GetEdictFieldValue(ent, qcvm->extfields.drawonlytoclient);
		if (val && val->edict && val->edict != EDICT_TO_PROG(clent))
			continue;
		val = GetEdictFieldValue(ent, qcvm->extfields.viewmodelforclient);
		if (val && val->edict)	//can't handle this this for this player. can't cleanly attach it to their view so don't even treat it like drawonlytoclient.
			continue;
		val = GetEdictFieldValue(ent, qcvm->extfields.exteriormodeltoclient);
		if (val && val->edict == EDICT_TO_PROG(clent))	//can't handle this for this player. pretend its nodrawtoclient.
			continue;

		// johnfitz -- max size for protocol 15 is 18 bytes, not 16 as originally
		// assumed here.  And, for protocol 85 the max size is actually 24 bytes.
		// For float coords and angles the limit is 40.
		// FIXME: Use tighter limit according to protocol flags and send bits.
		if (msg->cursize + 40 > maxsize)
		{
			//johnfitz -- less spammy overflow message
			if (!dev_overflows.packetsize || dev_overflows.packetsize + CONSOLE_RESPAM_TIME < realtime )
			{
				Con_Printf ("Packet overflow!\n");
				dev_overflows.packetsize = realtime;
			}
			goto stats;
			//johnfitz
		}

// send an update
		bits = 0;
		netorigin = SV_NetOrigin (client, ent);

		for (i=0 ; i<3 ; i++)
		{
			miss = netorigin[i] - ent->baseline.origin[i];
			if ( miss < -0.1 || miss > 0.1 )
				bits |= U_ORIGIN1<<i;
		}

		if ( ent->v.angles[0] != ent->baseline.angles[0] )
			bits |= U_ANGLE1;

		if ( ent->v.angles[1] != ent->baseline.angles[1] )
			bits |= U_ANGLE2;

		if ( ent->v.angles[2] != ent->baseline.angles[2] )
			bits |= U_ANGLE3;

		if (ent->v.movetype == MOVETYPE_STEP)
			bits |= U_STEP;	// don't mess up the step animation

		if (ent->baseline.colormap != ent->v.colormap)
			bits |= U_COLORMAP;

		if (ent->baseline.skin != ent->v.skin)
			bits |= U_SKIN;

		if (ent->baseline.frame != ent->v.frame)
			bits |= U_FRAME;

		effects = SV_TranslateQEXEffects ((unsigned int)ent->v.effects);
		if (ent->baseline.effects ^ effects)
			bits |= U_EFFECTS;

		if (ent->baseline.modelindex != ent->v.modelindex)
			bits |= U_MODEL;

		//johnfitz -- alpha
		// TODO: find a cleaner place to put this code
		val = GetEdictFieldValue(ent, qcvm->extfields.alpha);
		if (val)
			ent->alpha = ENTALPHA_ENCODE(val->_float);

		//don't send invisible entities unless they have effects
		if (ent->alpha == ENTALPHA_ZERO && !effects)
			continue;
		//johnfitz

		val = GetEdictFieldValue(ent, qcvm->extfields.scale);
		if (val)
			scale = ENTSCALE_ENCODE(val->_float);

		//spike -- PROTOCOL_VERSION_BJP3
		if (sv.protocol == PROTOCOL_VERSION_BJP3)
		{
			//alpha+fullbright can be sent, but they're too hideous...
			//baselines are sent without an alpha, so compare with the default. fullbright is only read along with U_TRANS.
			if (ent->alpha != ENTALPHA_DEFAULT || ((unsigned)ent->v.effects & EF_FULLBRIGHT)) bits |= U_TRANS;
		}
		else
		//johnfitz -- PROTOCOL_FITZQUAKE
		if (sv.protocol != PROTOCOL_NETQUAKE)
		{
			if (ent->baseline.alpha != ent->alpha) bits |= U_ALPHA;
			if (bits & U_FRAME && (int)ent->v.frame & 0xFF00) bits |= U_FRAME2;
			if (bits & U_MODEL && (int)ent->v.modelindex & 0xFF00) bits |= U_MODEL2;
			if (ent->sendinterval) bits |= U_LERPFINISH;
			if (ent->baseline.scale != scale && sv.protocol == PROTOCOL_RMQ) bits |= U_SCALE;
			if (bits >= 65536) bits |= U_EXTEND1;
			if (bits >= 16777216) bits |= U_EXTEND2;
		}
		//johnfitz

		if (e >= 256)
			bits |= U_LONGENTITY;

		if (bits >= 256)
			bits |= U_MOREBITS;

	//
	// write the message
	//
		MSG_WriteByte (msg, bits | U_SIGNAL);

		if (bits & U_MOREBITS)
			MSG_WriteByte (msg, bits>>8);

		//spike -- nehahra protocols are awkward
		if (sv.protocol == PROTOCOL_VERSION_BJP3)
			;
		else
		{
			//johnfitz -- PROTOCOL_FITZQUAKE
			if (bits & U_EXTEND1)
				MSG_WriteByte(msg, bits>>16);
			if (bits & U_EXTEND2)
				MSG_WriteByte(msg, bits>>24);
			//johnfitz
		}

		if (bits & U_LONGENTITY)
			MSG_WriteShort (msg,e);
		else
			MSG_WriteByte (msg,e);

		if (bits & U_MODEL)
		{
			if (sv.protocol == PROTOCOL_VERSION_BJP3)
				MSG_WriteShort(msg,	ent->v.modelindex);
			else
				MSG_WriteByte (msg,	ent->v.modelindex);
		}
		if (bits & U_FRAME)
			MSG_WriteByte (msg, ent->v.frame);
		if (bits & U_COLORMAP)
			MSG_WriteByte (msg, ent->v.colormap);
		if (bits & U_SKIN)
			MSG_WriteByte (msg, ent->v.skin);
		if (bits & U_EFFECTS)
			MSG_WriteByte (msg, effects);
		if (bits & U_ORIGIN1)
			MSG_WriteCoord (msg, netorigin[0], sv.protocolflags);
		if (bits & U_ANGLE1)
			MSG_WriteAngle(msg, ent->v.angles[0], sv.protocolflags);
		if (bits & U_ORIGIN2)
			MSG_WriteCoord (msg, netorigin[1], sv.protocolflags);
		if (bits & U_ANGLE2)
			MSG_WriteAngle(msg, ent->v.angles[1], sv.protocolflags);
		if (bits & U_ORIGIN3)
			MSG_WriteCoord (msg, netorigin[2], sv.protocolflags);
		if (bits & U_ANGLE3)
			MSG_WriteAngle(msg, ent->v.angles[2], sv.protocolflags);

		//spike -- nehahra protocols are awkward
		if (sv.protocol == PROTOCOL_VERSION_BJP3)
		{
			//this protocol is shite
			if (bits & U_TRANS)
			{
				qboolean fullbright = ((unsigned)ent->v.effects & EF_FULLBRIGHT) != 0;
				MSG_WriteFloat(msg, fullbright ? 2 : 1);
				//0 would be read as the default alpha, so send something that rounds to ENTALPHA_ZERO
				MSG_WriteFloat(msg, (ent->alpha == ENTALPHA_ZERO) ? 1.0f/512 : ENTALPHA_DECODE(ent->alpha));
				if (fullbright)
					MSG_WriteFloat(msg, 1);
			}
		}
		else
		{
			//johnfitz -- PROTOCOL_FITZQUAKE
			if (bits & U_ALPHA)
				MSG_WriteByte(msg, ent->alpha);
			if (bits & U_SCALE)
				MSG_WriteByte(msg, scale);
			if (bits & U_FRAME2)
				MSG_WriteByte(msg, (int)ent->v.frame >> 8);
			if (bits & U_MODEL2)
				MSG_WriteByte(msg, (int)ent->v.modelindex >> 8);
			if (bits & U_LERPFINISH)
				MSG_WriteByte(msg, (byte)(Q_rint((ent->v.nextthink-qcvm->time)*255)));
			//johnfitz
		}
	}

	//johnfitz -- devstats
stats:
	if (msg->cursize > 1024 && dev_peakstats.packetsize <= 1024)
		Con_DWarning ("%i byte packet exceeds standard limit of 1024 (max = %d).\n", msg->cursize, msg->maxsize);
	dev_stats.packetsize = msg->cursize;
	dev_peakstats.packetsize = q_max(msg->cursize, dev_peakstats.packetsize);
	//johnfitz
}

/*
=============
SV_CleanupEnts

=============
*/
void SV_CleanupEnts (void)
{
	int		e;
	edict_t	*ent;

	ent = NEXT_EDICT(qcvm->edicts);

	if (GetEdictFieldValid(SendFlags))
	{
		for (e=1 ; e<qcvm->num_edicts ; e++, ent = NEXT_EDICT(ent))
		{
			ent->v.effects = (unsigned)ent->v.effects & ~(unsigned)EF_MUZZLEFLASH;
			GetEdictFieldEval(ent, SendFlags)->_float = 0;
		}
	}
	else
	{
		for (e=1 ; e<qcvm->num_edicts ; e++, ent = NEXT_EDICT(ent))
		{
			ent->v.effects = (unsigned)ent->v.effects & ~(unsigned)EF_MUZZLEFLASH;
		}
	}
}

/*
==================
SV_WriteDamageToMessage

==================
*/
void SV_WriteDamageToMessage(edict_t *ent, sizebuf_t *msg)
{
	edict_t	*other;
	int		i;

//
// send a damage message
//
	if (ent->v.dmg_take || ent->v.dmg_save)
	{
		other = PROG_TO_EDICT(ent->v.dmg_inflictor);
		MSG_WriteByte (msg, svc_damage);
		MSG_WriteByte (msg, ent->v.dmg_save);
		MSG_WriteByte (msg, ent->v.dmg_take);
		for (i=0 ; i<3 ; i++)
			MSG_WriteCoord (msg, other->v.origin[i] + 0.5*(other->v.mins[i] + other->v.maxs[i]), sv.protocolflags );

		ent->v.dmg_take = 0;
		ent->v.dmg_save = 0;
	}

//
// send the current viewpos offset from the view entity
//
	SV_SetIdealPitch ();		// how much to look up / down ideally

// a fixangle might get lost in a dropped packet.  Oh well.
	if ( ent->v.fixangle )
	{
		MSG_WriteByte (msg, svc_setangle);
		for (i=0 ; i < 3 ; i++)
			MSG_WriteAngle (msg, ent->v.angles[i], sv.protocolflags );
		ent->v.fixangle = 0;
	}
}

/*
==================
SV_WriteClientdataToMessage

==================
*/
/*
==================
SV_ActiveWeapon

The QC .weapon as an int, validated once for every clientdata representation: a
float outside int's range (or NaN) converted to an integer type is undefined, so
such a value goes out as 0.
==================
*/
static int SV_ActiveWeapon (const edict_t *ent)
{
	float value = ent->v.weapon;

	if (!(value > -2147483648.f && value < 2147483648.f))
		return 0;
	return (int)value;
}

/*
==================
SV_WriteWholeActiveWeapon

Alkaline 1.1 stores the active weapon as bit flags past the clientdata byte (its
CSQC HUD lost the axe), so resend a value the byte truncated as a full stat. Only
standard_quake truncates: the expansion packs send a bit index that round-trips,
and PREDINFO clients get full stats from SVFTE_WriteStats instead.
==================
*/
static void SV_WriteWholeActiveWeapon (int weapon, sizebuf_t *msg)
{
	if ((weapon & ~0xff) == 0 || msg->cursize + 6 > msg->maxsize)
		return;

	MSG_WriteByte (msg, svc_updatestat);
	MSG_WriteByte (msg, STAT_ACTIVEWEAPON);
	MSG_WriteLong (msg, weapon);
}

void SV_WriteClientdataToMessage (client_t *client, sizebuf_t *msg)
{
	edict_t	*ent = client->edict;
	int		bits;
	int		i;
	int		activeweapon;
	unsigned int	items;
	eval_t	*val;
	unsigned int		weaponmodelindex = SV_ModelIndex(PR_GetString(ent->v.weaponmodel));
	const qboolean send_punchangle = !sv_nopunchangle.value;

	if (weaponmodelindex >= client->limit_models)
		weaponmodelindex = 0;

	bits = 0;

	if (ent->v.view_ofs[2] != DEFAULT_VIEWHEIGHT)
		bits |= SU_VIEWHEIGHT;

	if (ent->v.idealpitch)
		bits |= SU_IDEALPITCH;

// stuff the sigil bits into the high bits of items for sbar, or else
// mix in items2
	val = GetEdictFieldValue(ent, qcvm->extfields.items2);

	if (val)
		items = (unsigned)ent->v.items | ((unsigned)val->_float << 23);
	else
		items = (unsigned)ent->v.items | ((unsigned)pr_global_struct->serverflags << 28);

	bits |= SU_ITEMS;

	if ( (int)ent->v.flags & FL_ONGROUND)
		bits |= SU_ONGROUND;

	if ( ent->v.waterlevel >= 2)
		bits |= SU_INWATER;

	for (i=0 ; i<3 ; i++)
	{
		if (send_punchangle && ent->v.punchangle[i])
			bits |= (SU_PUNCH1<<i);
		if (ent->v.velocity[i])
			bits |= (SU_VELOCITY1<<i);
	}

	if (ent->v.weaponframe)
		bits |= SU_WEAPONFRAME;

	if (ent->v.armorvalue)
		bits |= SU_ARMOR;

//	if (ent->v.weapon)
	  bits |= SU_WEAPON;

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (sv.protocol != PROTOCOL_NETQUAKE)
	{
		if (bits & SU_WEAPON && weaponmodelindex & 0xFF00) bits |= SU_WEAPON2;
		if ((int)ent->v.armorvalue & 0xFF00) bits |= SU_ARMOR2;
		if ((int)ent->v.currentammo & 0xFF00) bits |= SU_AMMO2;
		if ((int)ent->v.ammo_shells & 0xFF00) bits |= SU_SHELLS2;
		if ((int)ent->v.ammo_nails & 0xFF00) bits |= SU_NAILS2;
		if ((int)ent->v.ammo_rockets & 0xFF00) bits |= SU_ROCKETS2;
		if ((int)ent->v.ammo_cells & 0xFF00) bits |= SU_CELLS2;
		if (bits & SU_WEAPONFRAME && (int)ent->v.weaponframe & 0xFF00) bits |= SU_WEAPONFRAME2;
		if (bits & SU_WEAPON && ent->alpha != ENTALPHA_DEFAULT) bits |= SU_WEAPONALPHA; //for now, weaponalpha = client entity alpha
		if (bits >= 65536) bits |= SU_EXTEND1;
		if (bits >= 16777216) bits |= SU_EXTEND2;
	}
	//johnfitz

// send the data

	MSG_WriteByte (msg, svc_clientdata);
	MSG_WriteShort (msg, bits);

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (bits & SU_EXTEND1) MSG_WriteByte(msg, bits>>16);
	if (bits & SU_EXTEND2) MSG_WriteByte(msg, bits>>24);
	//johnfitz

	if (bits & SU_VIEWHEIGHT)
		MSG_WriteChar (msg, ent->v.view_ofs[2]);

	if (bits & SU_IDEALPITCH)
		MSG_WriteChar (msg, ent->v.idealpitch);

	for (i=0 ; i<3 ; i++)
	{
		if (bits & (SU_PUNCH1<<i))
			MSG_WriteChar (msg, ent->v.punchangle[i]);
		if (bits & (SU_VELOCITY1<<i))
			MSG_WriteChar (msg, ent->v.velocity[i]/16);
	}

// [always sent]	if (bits & SU_ITEMS)
	MSG_WriteLong (msg, (int)items);

	if (bits & SU_WEAPONFRAME)
		MSG_WriteByte (msg, ent->v.weaponframe);
	if (bits & SU_ARMOR)
		MSG_WriteByte (msg, ent->v.armorvalue);
	if (bits & SU_WEAPON)
	{
		if (sv.protocol == PROTOCOL_VERSION_BJP3)
			MSG_WriteShort (msg, weaponmodelindex);
		else
			MSG_WriteByte (msg, weaponmodelindex);
	}

	MSG_WriteShort (msg, ent->v.health);
	MSG_WriteByte (msg, ent->v.currentammo);
	MSG_WriteByte (msg, ent->v.ammo_shells);
	MSG_WriteByte (msg, ent->v.ammo_nails);
	MSG_WriteByte (msg, ent->v.ammo_rockets);
	MSG_WriteByte (msg, ent->v.ammo_cells);

	activeweapon = SV_ActiveWeapon (ent);
	if (standard_quake)
	{
		MSG_WriteByte (msg, activeweapon);
	}
	else
	{
		int weapon = 0;
		for(i=0;i<32;i++)
		{
			if ( activeweapon & (1u<<i) )
			{
				weapon = i;
				break;
			}
		}
		MSG_WriteByte (msg, weapon);
	}

	//johnfitz -- PROTOCOL_FITZQUAKE
	if (bits & SU_WEAPON2)
		MSG_WriteByte (msg, weaponmodelindex >> 8);
	if (bits & SU_ARMOR2)
		MSG_WriteByte (msg, (int)ent->v.armorvalue >> 8);
	if (bits & SU_AMMO2)
		MSG_WriteByte (msg, (int)ent->v.currentammo >> 8);
	if (bits & SU_SHELLS2)
		MSG_WriteByte (msg, (int)ent->v.ammo_shells >> 8);
	if (bits & SU_NAILS2)
		MSG_WriteByte (msg, (int)ent->v.ammo_nails >> 8);
	if (bits & SU_ROCKETS2)
		MSG_WriteByte (msg, (int)ent->v.ammo_rockets >> 8);
	if (bits & SU_CELLS2)
		MSG_WriteByte (msg, (int)ent->v.ammo_cells >> 8);
	if (bits & SU_WEAPONFRAME2)
		MSG_WriteByte (msg, (int)ent->v.weaponframe >> 8);
	if (bits & SU_WEAPONALPHA)
		MSG_WriteByte (msg, ent->alpha); //for now, weaponalpha = client entity alpha
	//johnfitz

	if (standard_quake)
		SV_WriteWholeActiveWeapon (activeweapon, msg);
}


void SV_PresendClientDatagram (client_t *client)
{
	if (!client->netconnection)
		return;	//botclient
	if (!client->spawned)
		return;	//not ready yet.
	if (!(client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
		return; //brute force networking.
	SVFTE_BuildSnapshotForClient(client);
	SVFTE_CalcEntityDeltas(client);
	client->snapshotresume = 0;
}


/*
=======================
SV_ParticleSize

If the start of buf contains a svc_particle, returns its size. Otherwise returns 0.
=======================
*/
static int SV_ParticleSize (byte *buf)
{
	if (buf[0] == svc_particle)
	{
		int coord_size = 2;
		if (sv.protocolflags & PRFL_24BITCOORD)
			coord_size = 3;
		else if (sv.protocolflags & (PRFL_FLOATCOORD | PRFL_INT32COORD))
			coord_size = 4;
		return 6 + 3 * coord_size;
	}
	else
		return 0;
}

/*
=======================
SV_SendClientDatagram
=======================
*/
qboolean SV_SendClientDatagram (client_t *client)
{
	enum { PACKET_CAPACITY = MAX_DATAGRAM + 1000, ENTITY_DELTA_HEADROOM = 256 };
	/* The FTE entity writer encodes a whole delta before deciding whether to
	 * roll it back. Give it scratch space even at the local packet limit;
	 * one worst-case entity delta is roughly 100 bytes. */
	byte		buf[PACKET_CAPACITY + ENTITY_DELTA_HEADROOM];
	sizebuf_t	msg;

	if (!client->netconnection)
	{
		//botclient, shouldn't be sent anything.
		SZ_Clear(&client->datagram);
		return true;
	}

	msg.allowoverflow = false;
	msg.data = buf;
	msg.maxsize = q_min(PACKET_CAPACITY, (int)client->limit_unreliable);
	msg.cursize = 0;
	if (client->download.file && !client->download.chunked)
		msg.maxsize /= 2;	//make sure there's space for download data

	host_client = client;
	if (client->spawned)
	{
		sv_player = client->edict;

		if (client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
		{
			SV_WriteDamageToMessage(client->edict, &msg);
			if (!(client->protocol_pext2 & PEXT2_PREDINFO))
				SV_WriteClientdataToMessage (client, &msg);
			else
				SVFTE_WriteStats(client, &msg);
			SVFTE_WriteEntitiesToClient(client, &msg, sizeof(buf));	//must always write some data, or the stats will break
			SVFTE_WriteCSQCEntitiesToClient(client, &msg);

			//this delta protocol doesn't wipe old state just because there's a new packet.
			//the server isn't required to sync with the client frames either
			//so we can just spam multiple packets to keep our udp data under the MTU
			while (client->snapshotresume < client->numpendingentities)
			{
				NET_SendUnreliableMessage (client->netconnection, &msg);
				SZ_Clear(&msg);
				SVFTE_WriteEntitiesToClient(client, &msg, sizeof(buf));
				SVFTE_WriteCSQCEntitiesToClient(client, &msg);
			}
		}
		else
		{
			MSG_WriteByte (&msg, svc_time);
			MSG_WriteFloat (&msg, qcvm->time);
			if (client->protocol_pext2 & PEXT2_PREDINFO)
				MSG_WriteShort(&msg, (client->lastmovemessage&0xffff));

	// add the client specific data to the datagram
			SV_WriteDamageToMessage (client->edict, &msg);
			SV_WriteClientdataToMessage (client, &msg);

			SV_WriteEntitiesToClient (client, &msg);
		}

		// copy the private datagram if there is space
		if (client->datagram.cursize && !client->datagram.overflowed)
		{
			if (msg.cursize + client->datagram.cursize < msg.maxsize)
				SZ_Write (&msg, client->datagram.data, client->datagram.cursize);
			else if (client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS && client->datagram.cursize < msg.maxsize)
			{
				// delta protocol: send private datagram in another packet
				NET_SendUnreliableMessage (client->netconnection, &msg);
				SZ_Clear (&msg);
				SZ_Write (&msg, client->datagram.data, client->datagram.cursize);
			}
		}
		SZ_Clear (&client->datagram);

		// copy the server datagram if there is space
		if (msg.cursize + sv.datagram.cursize < msg.maxsize)
			SZ_Write (&msg, sv.datagram.data, sv.datagram.cursize);
		else if (sv.datagram.cursize && client->protocol_pext2 & PEXT2_REPLACEMENTDELTAS)
		{
			// if the server datagram starts with particles, split them across multiple packets
			int position = 0;
			int size;
			while (sv.datagram.cursize > position && (size = SV_ParticleSize (&sv.datagram.data[position])))
			{
				if (msg.cursize + size < msg.maxsize)
				{
					SZ_Write (&msg, &sv.datagram.data[position], size);
					position += size;
				}
				else
				{
					NET_SendUnreliableMessage (client->netconnection, &msg);
					SZ_Clear (&msg);
				}
			}
			int remaining = sv.datagram.cursize - position;
			if (msg.cursize + remaining < msg.maxsize)
				SZ_Write (&msg, &sv.datagram.data[position], remaining);
			else if (remaining < msg.maxsize)
			{
				NET_SendUnreliableMessage (client->netconnection, &msg);
				SZ_Clear (&msg);
				SZ_Write (&msg, &sv.datagram.data[position], remaining);
			}
		}
	}

	SV_VoiceSendPacket(client, &msg);

	if (!(client->download.file && client->download.chunked))
	{
		msg.maxsize = q_min(PACKET_CAPACITY, (int)client->limit_unreliable);
		(void)Host_AppendDownloadData(client, &msg);
	}


// send the datagram
	if (msg.cursize && NET_SendUnreliableMessage (client->netconnection, &msg) == -1)
	{
		SV_DropClient (false);// if the message couldn't send, kick off
		return false;
	}

	return true;
}

static void SV_SendChunkedDownloads (void)
{
	enum { PACKET_CAPACITY = MAX_DATAGRAM + 1000 };
	byte		buf[PACKET_CAPACITY];
	sizebuf_t	msg;
	int			allowances[MAX_SCOREBOARD];
	int			count = q_min(svs.maxclients, MAX_SCOREBOARD);
	unsigned int start;
	qboolean	any_remaining;

	if (count <= 0)
		return;

	start = svs.download_chunkcursor;
	if (!Host_DistributeChunkDownloadAllowance(allowances, count))
		return;

	msg.allowoverflow = false;
	msg.data = buf;

	/* Interleave packets round-robin across clients so one client's burst does
	 * not delay another client's chunks in the same tick. */
	do
	{
		int step;
		any_remaining = false;

		for (step = 0; step < count; step++)
		{
			int idx = (int)((start + (unsigned int)step) % (unsigned int)count);
			client_t *client = &svs.clients[idx];
			qboolean appended;

			if (allowances[idx] < DL_CHUNK_PACKET_SIZE)
				continue;
			if (!client->active || !client->netconnection ||
				!client->download.file || !client->download.chunked ||
				!client->download.chunkqueue_count)
			{
				allowances[idx] = 0;
				continue;
			}

			msg.maxsize = q_min(PACKET_CAPACITY, (int)client->limit_unreliable);
			msg.maxsize = q_min(msg.maxsize, allowances[idx]);
			msg.cursize = 0;
			appended = Host_AppendDownloadData(client, &msg);
			if (!appended)
			{
				allowances[idx] = 0;
				continue;
			}
			allowances[idx] -= msg.cursize;
			svs.download_chunkcredit = q_max(0.0, svs.download_chunkcredit - msg.cursize);
			if (msg.cursize &&
				NET_SendUnreliableMessage(client->netconnection, &msg) == -1)
			{
				/* SV_DropClient uses host_client; keep the coupling explicit here. */
				host_client = client;
				SV_DropClient(false);
				allowances[idx] = 0;
				continue;
			}
			if (allowances[idx] >= DL_CHUNK_PACKET_SIZE && client->download.chunkqueue_count)
				any_remaining = true;
		}
	} while (any_remaining);
}

/*
=======================
SV_UpdateToReliableMessages
=======================
*/
void SV_UpdateToReliableMessages (void)
{
	int			i, j;
	client_t *client;

// check for changes to be sent over the reliable streams
	for (i=0, host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
	{
		if (host_client->old_frags != host_client->edict->v.frags)
		{
			for (j=0, client = svs.clients ; j<svs.maxclients ; j++, client++)
			{
				if (!client->knowntoqc)
					continue;
				MSG_WriteByte (&client->message, svc_updatefrags);
				MSG_WriteByte (&client->message, i);
				MSG_WriteShort (&client->message, host_client->edict->v.frags);
			}

			host_client->old_frags = host_client->edict->v.frags;
		}
	}

	for (j=0, client = svs.clients ; j<svs.maxclients ; j++, client++)
	{
		if (!client->active || !client->pextknown) //don't let it see random reliables before it sees the svc_serverdata packet.
			continue;
		SZ_Write (&client->message, sv.reliable_datagram.data, sv.reliable_datagram.cursize);

		if (client->spawned && client->forceunderwater != client->sent_forceunderwater &&
			client->message.maxsize - client->message.cursize >= (int)(1 + sizeof("//v_water 1\n")))
		{
			MSG_WriteByte (&client->message, svc_stufftext);
			MSG_WriteString (&client->message, client->forceunderwater ? "//v_water 1\n" : "//v_water 0\n");
			client->sent_forceunderwater = client->forceunderwater;
		}
	}

	SZ_Clear (&sv.reliable_datagram);
}


/*
=======================
SV_SendNop

Send a nop message without trashing or sending the accumulated client
message buffer
=======================
*/
void SV_SendNop (client_t *client)
{
	sizebuf_t	msg;
	byte		buf[4];

	msg.data = buf;
	msg.maxsize = sizeof(buf);
	msg.cursize = 0;

	MSG_WriteChar (&msg, svc_nop);

	if (NET_SendUnreliableMessage (client->netconnection, &msg) == -1)
		SV_DropClient (false);	// if the message couldn't send, kick off
	client->last_message = realtime;
}

qboolean SV_SendPrespawnModelPrecaches(void)
{
	return false;
	size_t maxsize = host_client->message.maxsize;	//we can go quite large
	unsigned int idx = host_client->signon_models;
	if (!host_client->protocol_pext2)
		return false;	//unsupported by this client.
	for (;idx < host_client->limit_models;idx++)
	{
		if (!sv.model_precache[idx])
			continue;
		if (host_client->message.cursize + 4+strlen(sv.model_precache[idx]) > maxsize)
			break;
		MSG_WriteByte(&host_client->message, svcdp_precache);
		MSG_WriteShort(&host_client->message, 0x0000 | idx);
		MSG_WriteString(&host_client->message, sv.model_precache[idx]);
	}
	host_client->signon_models = idx;
	return idx < host_client->limit_models;
}
qboolean SV_SendPrespawnSoundPrecaches(void)
{
	unsigned int idx = host_client->signon_sounds;
	size_t maxsize = host_client->message.maxsize;	//we can go quite large
	if (!host_client->protocol_pext2)
		return false;	//unsupported by this client...
	for (;idx < host_client->limit_sounds;idx++)
	{
		if (!sv.sound_precache[idx])
			continue;
		if (host_client->message.cursize + 4+strlen(sv.sound_precache[idx]) > maxsize)
			break;
		MSG_WriteByte(&host_client->message, svcdp_precache);
		MSG_WriteShort(&host_client->message, 0x8000 | idx);
		MSG_WriteString(&host_client->message, sv.sound_precache[idx]);
	}
	host_client->signon_sounds = idx;
	return idx < host_client->limit_sounds;
}
int SV_SendPrespawnParticlePrecaches(int idx)
{
	size_t maxsize = host_client->message.maxsize;	//we can go quite large
	if (!host_client->protocol_pext2)
		return -1;	//unsupported by this client.
	for (;;idx++)
	{
		if (idx == MAX_PARTICLETYPES)
			return -1;
		if (!sv.particle_precache[idx])
			continue;
		if (host_client->message.cursize + 4+strlen(sv.particle_precache[idx]) > maxsize)
			break;
		MSG_WriteByte(&host_client->message, svcdp_precache);
		MSG_WriteShort(&host_client->message, 0x4000 | idx);
		MSG_WriteString(&host_client->message, sv.particle_precache[idx]);
	}
	return idx;
}
int SV_SendPrespawnStatics(int idx)
{
	entity_state_t *svent;
	int maxsize = host_client->message.maxsize - 128;	//we can go quite large

	while (1)
	{
		if (idx >= sv.num_statics)
			return -1;
		svent = &sv.static_entities[idx];

		if (host_client->message.cursize > maxsize)
			break;
		idx++;

		if (svent->modelindex >= host_client->limit_models)
			continue;
		if (memcmp(&nullentitystate, svent, sizeof(nullentitystate)))
			MSG_WriteStaticOrBaseLine(&host_client->message, -1, svent, host_client->protocol_pext2, sv.protocol, sv.protocolflags);
	}
	return idx;
}
int SV_SendAmbientSounds(int idx)
{
	struct	ambientsound_s *snd;
	int maxsize = host_client->message.maxsize - 128;	//we can go quite large
	qboolean large;
	size_t i;

	while (1)
	{
		if (idx >= sv.num_ambients)
			return -1;
		snd = &sv.ambientsounds[idx];

		if (host_client->message.cursize > maxsize)
			break;
		idx++;

		if (snd->soundindex >= host_client->limit_sounds)
			continue;

		large = (snd->soundindex > 255);
		if (large)
			MSG_WriteByte (&host_client->message,svc_spawnstaticsound2);	//johnfitz -- PROTOCOL_FITZQUAKE
		else
			MSG_WriteByte (&host_client->message,svc_spawnstaticsound);
		for (i = 0; i < 3; i++)
			MSG_WriteCoord(&host_client->message, snd->origin[i], sv.protocolflags);
		if (large)
			MSG_WriteShort(&host_client->message, snd->soundindex);
		else
			MSG_WriteByte (&host_client->message, snd->soundindex);
		MSG_WriteByte (&host_client->message, (int)CLAMP (0.f, snd->volume * 255.f, 255.f));
		MSG_WriteByte (&host_client->message, (int)CLAMP (0.f, snd->attenuation * 64.f, 255.f));
	}
	return idx;
}
int SV_SendPrespawnBaselines(int idx)
{
	edict_t *svent;
	int maxsize = host_client->message.maxsize - 128;	//we can go quite large

	while (1)
	{
		if (idx >= qcvm->num_edicts)
			return -1;
		svent = EDICT_NUM(idx);

		if (host_client->message.cursize > maxsize)
			break;

		if (memcmp(&nullentitystate, &svent->baseline, sizeof(nullentitystate)))
			MSG_WriteStaticOrBaseLine(&host_client->message, idx, &svent->baseline, host_client->protocol_pext2, sv.protocol, sv.protocolflags);

		idx++;
	}
	return idx;
}

/*
=======================
SV_HoldClientReliable

Vanilla derived clients (Qrack, ProQuake) Host_Error with "CL_KeepaliveMessage:
received a message" if any reliable arrives while they load the map, so updates
wait until they ask for prespawn. Clients that download mid-signon need the
replies before they can get that far.
=======================
*/
static qboolean SV_HoldClientReliable (const client_t *client)
{
	return client->signon_phase == CLIENT_SIGNON_WAIT_PRESPAWN &&
		SV_IsLegacyClient (client) &&
		!client->signon_download && !client->signon_preamble.cursize;	// a queued reconnect must always go out
}

static void SV_PumpClientSignon (client_t *client, qboolean send_keepalive)
{
	host_client = client;

	if (!host_client->spawned)
	{
	// the player isn't totally in the game yet
	// send small keepalive messages if too much time has passed
	// send a full message when the next signon stage has been requested
	// reliable updates may arrive between signon stages; send them instead
	// of leaving them queued until a later signon command clears the buffer
		if (!host_client->sendsignon)
		{
			if (!host_client->pextknown ||
				((!SV_ClientHasPendingReliable (host_client) || SV_HoldClientReliable (host_client)) &&
				 !host_client->message.overflowed && !host_client->dropasap))
			{
				if (send_keepalive && realtime - host_client->last_message > 5)
					SV_SendNop (host_client);
				return;
			}
		}
		if (host_client->sendsignon == PRESPAWN_MODELS)
		{
			if (!SV_SendPrespawnModelPrecaches())
			{
				host_client->signonidx = 0;
				host_client->sendsignon++;
			}
		}
		if (host_client->sendsignon == PRESPAWN_SOUNDS)
		{
			if (!SV_SendPrespawnSoundPrecaches())
			{
				host_client->signonidx = 0;
				host_client->sendsignon++;
			}
		}
		if (host_client->sendsignon == PRESPAWN_PARTICLES)
		{
			host_client->signonidx = SV_SendPrespawnParticlePrecaches(host_client->signonidx);
			if (host_client->signonidx < 0)
			{
				host_client->signonidx = 0;
				host_client->sendsignon++;
			}
		}
		if (host_client->sendsignon == PRESPAWN_BASELINES)
		{
			host_client->signonidx = SV_SendPrespawnBaselines(host_client->signonidx);
			if (host_client->signonidx < 0)
			{
				host_client->signonidx = 0;
				host_client->sendsignon++;
			}
		}
		if (host_client->sendsignon == PRESPAWN_STATICS)
		{
			host_client->signonidx = SV_SendPrespawnStatics(host_client->signonidx);
			if (host_client->signonidx < 0)
			{
				host_client->signonidx = 0;
				host_client->sendsignon++;
			}
		}
		if (host_client->sendsignon == PRESPAWN_AMBIENTS)
		{
			host_client->signonidx = SV_SendAmbientSounds(host_client->signonidx);
			if (host_client->signonidx < 0)
			{
				host_client->signonidx = 0;
				host_client->sendsignon++;
			}
		}
		if (host_client->sendsignon == PRESPAWN_SIGNONBUFS)
		{
			qboolean coalesce = SV_IsLocalClient (host_client) || host_client->protocol_pext2 != 0;
			while (host_client->signonidx < sv.num_signon_buffers)
			{
				sizebuf_t *signon = sv.signon_buffers[host_client->signonidx];
				if (!host_client->message.cursize && signon->cursize > host_client->message.maxsize)
				{
					// can never fit, even in an empty reliable message: without this
					// the client would sit on the loading screen forever
					const char *reason = va ("This map's signon data (%d bytes) exceeds your protocol's %d byte reliable limit. Use a client with FTE/QSS protocol extensions.\n",
						signon->cursize, host_client->message.maxsize);
					Con_Warning ("%s: signon buffer %d is %d bytes, over the %d byte reliable limit; disconnecting\n",
						NET_QSocketGetTrueAddressString (host_client->netconnection), host_client->signonidx,
						signon->cursize, host_client->message.maxsize);
					MSG_WriteByte (&host_client->message, svc_print);
					MSG_WriteString (&host_client->message, reason);
					MSG_WriteByte (&host_client->message, svc_disconnect);
					host_client->sendsignon = PRESPAWN_DONE;	// stop signon; flush notice then drop
					host_client->dropasap = true;
					break;
				}
				if (host_client->message.cursize + signon->cursize > host_client->message.maxsize)
					break;
				SZ_Write (&host_client->message, signon->data, signon->cursize);
				host_client->signonidx++;
				// Coalesce multiple signon buffers up to message.maxsize for local
				// and PEXT2 clients; send one buffer at a time for legacy remote clients
				// to stay within older 32 KB reliable buffers.
				if (!coalesce)
					break;
			}
			if (host_client->signonidx >= sv.num_signon_buffers)
			{
				host_client->signonidx = 0;
				host_client->sendsignon++;
			}
		}
		if (host_client->sendsignon == PRESPAWN_SIGNONMSG)
		{
			if (host_client->message.cursize+2 < host_client->message.maxsize)
			{
				MSG_WriteByte (&host_client->message, svc_signonnum);
				MSG_WriteByte (&host_client->message, 2);
				if (host_client->signon_phase == CLIENT_SIGNON_PRESPAWN_BUILDING)
					host_client->signon_phase = CLIENT_SIGNON_PRESPAWN_PENDING;
				host_client->sendsignon = PRESPAWN_FLUSH;
			}
		}
	}

	// check for an overflowed message.  Should only happen
	// on a very fucked up connection that backs up a lot, then
	// changes level
	if (host_client->message.overflowed)
	{
		Con_DPrintf("Client %s reliable message overflowed (%d/%d bytes), dropping\n",
			NET_QSocketGetOwnerString(host_client->netconnection),
			host_client->message.cursize, host_client->message.maxsize);
		SZ_Clear(&host_client->message);
		SV_DropClient (false);
		return;
	}

	if (SV_ClientHasPendingReliable (host_client) || host_client->dropasap)
	{
		qboolean completed_signon;
		int result;

		if (!NET_CanSendMessage (host_client->netconnection))
		{
//			I_Printf ("can't write\n");
			return;
		}

		if (SV_ClientHasPendingReliable (host_client))
		{
			result = SV_SendClientReliable (host_client, &completed_signon);
			if (result == -1)
				SV_DropClient (false);	// if the message couldn't send, kick off
			else if (result == 1 && completed_signon)
			{
				host_client->sendsignon = PRESPAWN_DONE;
				SV_FinishClientSignonMessage (host_client);
			}
		}
		else if (host_client->dropasap)
			SV_DropClient (false);	// disconnect notice flushed and ACKed; release the slot
	}
}

qboolean SV_HasSpawnedClients (void)
{
	int i;

	if (!sv.active || !svs.clients)
		return false;
	for (i = 0; i < svs.maxclients; i++)
		if (svs.clients[i].active && svs.clients[i].spawned && svs.clients[i].netconnection)
			return true;
	return false;
}

qboolean SV_HasSigningOnClients (void)
{
	int i;

	if (!sv.active || !svs.clients)
		return false;
	for (i = 0; i < svs.maxclients; i++)
		if (svs.clients[i].active && !svs.clients[i].spawned && svs.clients[i].netconnection)
			return true;
	return false;
}

static qboolean SV_HasSpawnedNonDatagramClient (void)
{
	int i;

	if (!sv.active || !svs.clients)
		return false;
	for (i = 0; i < svs.maxclients; i++)
	{
		int cansend, backlog;
		double lastmsg;
		if (!svs.clients[i].active || !svs.clients[i].spawned || !svs.clients[i].netconnection)
			continue;
		if (NET_QSocketDiag (svs.clients[i].netconnection, &cansend, &backlog, &lastmsg) == NETDIAG_KIND_OTHER)
			return true;
	}
	return false;
}

qboolean SV_NeedsDedicatedFastIO (void)
{
	if (!sv.active || !listening)
		return false;
	if (SV_HasSpawnedNonDatagramClient ())
		return false;
	return !SV_HasSpawnedClients () || SV_HasSigningOnClients () || NET_HasPendingReliable ();
}

qboolean SV_NeedsSignonPump (void)
{
	if (!sv.active || !listening)
		return false;
	if (SV_HasSpawnedNonDatagramClient ())
		return false;
	return SV_HasSigningOnClients () || NET_HasPendingReliable ();
}

/*
=======================
SV_SendSignonMessages

Flush signon state and reliable messages for connecting clients between server
ticks without sending gameplay datagrams to already-spawned clients.
=======================
*/
void SV_SendSignonMessages (void)
{
	int i;
	extern cvar_t sv_downloadrate;

	if (!sv.active || !svs.clients)
		return;

	for (i = 0, host_client = svs.clients; i < svs.maxclients; i++, host_client++)
	{
		if (!host_client->active || host_client->spawned || !host_client->netconnection)
			continue;
		SV_PumpClientSignon (host_client, false);
	}

	if (sv_downloadrate.value > 0)
		SV_SendChunkedDownloads ();
}

/*
=======================
SV_SendClientMessages
=======================
*/
void SV_SendClientMessages (void)
{
	int			i;

// update frags, names, etc
	SV_UpdateToReliableMessages ();

	for (i=0, host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
	{
		if (!host_client->active)
			continue;

		SV_PresendClientDatagram (host_client);	//generates client snapshots (and updates csqc pending flags)
	}

// build individual updates
	for (i=0, host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
	{
		if (!host_client->active)
			continue;

		if (!SV_SendClientDatagram (host_client))
			continue;
		SV_PumpClientSignon (host_client, true);
	}

	SV_SendChunkedDownloads ();

// clear muzzle flashes
	SV_CleanupEnts ();
}


/*
==============================================================================

SERVER SPAWNING

==============================================================================
*/

#define SIGNON_SIZE		31500 // QS has a MAX_DATAGRAM of 32000, try to play nice

/*
================
SV_AddSignonBuffer
================
*/
static void SV_AddSignonBuffer (void)
{
	sizebuf_t *sb;
	if (sv.num_signon_buffers >= MAX_SIGNON_BUFFERS)
		Host_Error ("SV_AddSignonBuffer overflow\n");

	sb = (sizebuf_t *) Hunk_AllocName (sizeof (sizebuf_t) + SIGNON_SIZE, "signon");
	sb->data = (byte *)(sb + 1);
	sb->maxsize = SIGNON_SIZE;
	sv.signon_buffers[sv.num_signon_buffers++] = sb;
	sv.signon = sb;
}

/*
================
SV_ReserveSignonSpace
================
*/
void SV_ReserveSignonSpace (int numbytes)
{
	if (sv.signon->cursize + numbytes > sv.signon->maxsize)
		SV_AddSignonBuffer ();
}

/*
================
SV_ModelIndex

================
*/
int SV_ModelIndex (const char *name)
{
	int		i;

	if (!name || !name[0])
		return 0;

	for (i=0 ; i<MAX_MODELS && sv.model_precache[i] ; i++)
		if (!strcmp(sv.model_precache[i], name))
			return i;
	// QC names these (weapon models, entity baselines).  A mod, or a map without a worldspawn so that
	// its QC never ran its precaches, must not take the whole process down: no model, like a missing
	// sound.  The weapon model is looked up per frame per client, so say it once per name.
	if (i==MAX_MODELS || !sv.model_precache[i])
	{
		static char warned[MAX_QPATH];
		if (strcmp (warned, name))
		{
			q_strlcpy (warned, name, sizeof(warned));
			Con_Warning ("SV_ModelIndex: model %s not precached\n", name);
		}
		return 0;
	}
	return i;
}

/*
================
SV_CreateBaseline
================
*/
void SV_CreateBaseline (void)
{
	edict_t		*svent;
	int			entnum;
	eval_t		*val;

	for (entnum = 0; entnum < qcvm->num_edicts; entnum++)
	{
	// get the current server version
		svent = EDICT_NUM(entnum);
		if (svent->free)
			continue;
		if (entnum > svs.maxclients && !svent->v.modelindex)
			continue;

	//
	// create entity baseline
	//
		svent->baseline = nullentitystate;
		VectorCopy (svent->v.origin, svent->baseline.origin);
		VectorCopy (svent->v.angles, svent->baseline.angles);
		// through int: a QC frame or skin of -1 is undefined as unsigned
		svent->baseline.frame = (int)svent->v.frame;
		svent->baseline.skin = (int)svent->v.skin;
		if (entnum > 0 && entnum <= svs.maxclients)
		{
			svent->baseline.colormap = entnum;
			svent->baseline.modelindex = SV_ModelIndex("progs/player.mdl");
		}
		else
		{
			svent->baseline.colormap = 0;
			svent->baseline.modelindex = SV_ModelIndex(PR_GetString(svent->v.model));
			val = GetEdictFieldValue(svent, qcvm->extfields.alpha);
			if (val)
				svent->baseline.alpha = ENTALPHA_ENCODE(val->_float);
			else
				svent->baseline.alpha = svent->alpha; //johnfitz -- alpha support
		}

#ifndef ENTSCALE_QS_IS_BROKEN	//Older versions of QS do NOT support B_SCALE. If we use default baseline values here then we will simply fall back to spamming U_SCALE every time instead.
		val = GetEdictFieldValue(svent, qcvm->extfields.scale);
		if (val)
			svent->baseline.scale = ENTSCALE_ENCODE(val->_float);
#endif

		//Spike -- baselines are now transmitted on a per-client basis.
		//FIXME: should merge the above with other edict->entity_state copies (updates, baselines, spawnstatics)
		//1) this allows per-client extensions.
		//2) this avoids pre-generating a single signon buffer, splitting it over multiple packets.
		//   thereby allowing more than 3k or so entities
	}
}


/*
================
SV_SendReconnect

Tell all the clients that the server is changing levels
================
*/
// mapname is optional: "reconnect \"<map>\"" lets the client show the next map's
// levelshot while it waits for serverinfo (FTE sends the same form).
static void SV_BuildReconnectMessage (sizebuf_t *msg, byte *data, int maxsize, const char *mapname)
{
	msg->data = data;
	msg->cursize = 0;
	msg->maxsize = maxsize;
	msg->allowoverflow = false;
	msg->overflowed = false;

	MSG_WriteChar (msg, svc_stufftext);
	if (mapname && *mapname && !strpbrk (mapname, "\"\n\r;$") && strlen (mapname) < MAX_QPATH)
		MSG_WriteString (msg, va ("reconnect \"%s\"\n", mapname));
	else
		MSG_WriteString (msg, "reconnect\n");
}

// Only clients that negotiated FTE protocol extensions (QSS-M, QSS, FTE) get the
// map name. DarkPlaces treats "reconnect <arg>" as an address to connect to and
// can't be told apart from vanilla here; vanilla ignores the name anyway.
static const sizebuf_t *SV_ReconnectMessageFor (const client_t *client, const sizebuf_t *plain, const sizebuf_t *named)
{
	if (named && client && (client->protocol_pext1 || client->protocol_pext2))
		return named;
	return plain;
}

static void SV_QueueReconnectPreamble (client_t *client, const sizebuf_t *msg)
{
	if (!client || !msg || !msg->cursize)
		return;
	SV_AppendSignonMessage (&client->signon_preamble, msg);	// after anything left over from the old map
}

/*
================
SV_BeginReconnect

Fire "reconnect\n" non-blockingly to every ready client so network delivery
overlaps with server-side map loading instead of stalling all clients behind
the slowest or disconnected peer.  Clients whose reliable channel is still busy
are flagged in pending[] and get "reconnect\n" sent or queued in signon_preamble
once map loading finishes.
================
*/
static void SV_BeginReconnect (qboolean *was_active_client, qboolean *pending, int maxpending, const sizebuf_t *plain, const sizebuf_t *named)
{
	int i;

	SV_MinPing_ResetAll ();	// don't hold reconnect ACKs
	NET_PumpServerAcks ();	// harvest already-arrived ACKs so ready clients send immediately; everything else waits for the new map's first tick

	for (i = 0, host_client = svs.clients; i < svs.maxclients && i < maxpending; i++, host_client++)
	{
		was_active_client[i] = false;
		pending[i] = false;
		if (!host_client->active)
			continue;
		was_active_client[i] = true;
		if (!host_client->netconnection)
			continue;

		if (NET_CanSendMessage (host_client->netconnection))
		{
			int ret = NET_SendMessage (host_client->netconnection, (sizebuf_t *)SV_ReconnectMessageFor (host_client, plain, named));
			if (ret == 0)
				pending[i] = true;
		}
		else
		{
			pending[i] = true;
		}
	}
}

void SV_SendReconnect (void)
{
	byte	data[128];
	sizebuf_t	msg;

	SV_BuildReconnectMessage (&msg, data, sizeof(data), NULL);
	SV_MinPing_ResetAll ();	// NET_SendToAll waits on acks
	NET_SendToAll (&msg, 5.0);

	if (!isDedicated)
		Cmd_ExecuteString ("reconnect\n", src_server);
}


/*
================
SV_SaveSpawnparms

Grabs the current state of each client for saving across the
transition to another level
================
*/
void SV_SaveSpawnparms (void)
{
	int		i, j;

	svs.serverflags = pr_global_struct->serverflags;

	for (i=0, host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
	{
		if (!host_client->active)
			continue;

	// call the progs to get default spawn parms for the new client
		pr_global_struct->self = EDICT_TO_PROG(host_client->edict);
		PR_ExecuteProgram (pr_global_struct->SetChangeParms);
		for (j=0 ; j<NUM_BASIC_SPAWN_PARMS ; j++)
			host_client->spawn_parms[j] = (&pr_global_struct->parm1)[j];
		for ( ; j< NUM_TOTAL_SPAWN_PARMS ; j++)
		{
			ddef_t *g = ED_FindGlobal(va("parm%i", j+1));
			host_client->spawn_parms[j] = g?qcvm->globals[g->ofs]:0;
		}
	}
}

//used for sv.qcvm.GetModel (so ssqc+csqc can share builtins)
qmodel_t *SV_ModelForIndex(int index)
{
	if (index < 0 || index >= MAX_MODELS)
		return NULL;
	return sv.models[index];
}

/*
================
SV_SpawnServer

This is called at the start of each level
================
*/
extern float		scr_centertime_off;
static void SV_ClearClientMapDropCounts(void)
{
	int i;
	client_t *client;

	if (!svs.clients)
		return;

	for (i = 0, client = svs.clients; i < svs.maxclients; i++, client++)
	{
		if (client->netconnection)
			NET_QSocketClearUnreliableReceiveMapDrops(client->netconnection);
	}
}

static void SV_ClearClientLocDownloads(void)
{
	int i;
	client_t *client;

	/* A background loc transfer belongs to the old level. */
	if (!svs.clients)
		return;

	for (i = 0, client = svs.clients; i < svs.maxclients; i++, client++)
	{
		if (q_strncasecmp(client->download.name, "locs/", 5) ||
			q_strcasecmp(COM_FileGetExtension(client->download.name), "loc"))
		{
			continue;
		}
		/* Older clients do not cancel a map-scoped download on reconnect. */
		if (client->active && client->netconnection)
		{
			MSG_WriteByte(&client->message, svc_stufftext);
			MSG_WriteString(&client->message, "\nstopdownload\n");
		}
		if (client->download.file)
			fclose(client->download.file);
		memset(&client->download, 0, sizeof(client->download));
	}
}

static void SV_SpawnServer_Load (const char *server);

void SV_SpawnServer (const char *server)
{
	COM_BeginLoadCache ();
	SV_SpawnServer_Load (server);
	COM_EndLoadCache ();
}

static void SV_SpawnServer_Load (const char *server)
{
	static char	dummy[8] = { 0,0,0,0,0,0,0,0 };
	edict_t		*ent;
	int			i, signonsize;
	qcvm_t *vm = qcvm;
	qboolean	was_active = sv.active;
	qboolean	was_active_client[MAX_SCOREBOARD];
	qboolean	reconnect_pending[MAX_SCOREBOARD];
	byte		reconnect_data[128];
	sizebuf_t	reconnect_msg;
	byte		reconnect_named_data[128];
	sizebuf_t	reconnect_named_msg;
	double		sp_t0 = Sys_DoubleTime(), sp_prev = sp_t0;
#define SPAWN_MARK(name) do { if (developer.value) { double tnow = Sys_DoubleTime(); Con_DPrintf("SV_SpawnServer %s: %.1fms\n", name, (tnow-sp_prev)*1000.0); sp_prev = tnow; } } while (0)

	memset (was_active_client, 0, sizeof(was_active_client));
	memset (reconnect_pending, 0, sizeof(reconnect_pending));
	SV_BuildReconnectMessage (&reconnect_msg, reconnect_data, sizeof(reconnect_data), NULL);
	SV_BuildReconnectMessage (&reconnect_named_msg, reconnect_named_data, sizeof(reconnect_named_data), server);

	// let's not have any servers with no name
	if (cls.state != ca_dedicated && NET_HostnameIsAuto ())
		NET_SetAutoHostname (cl_name.string);
	else if (hostname.string[0] == 0)
		Cvar_Set ("hostname", "UNNAMED");
	scr_centertime_off = 0;

	Con_DPrintf ("SpawnServer: %s\n",server);
	S_StopAllSounds (true, false);
	svs.changelevel_issued = false;		// now safe to issue another
	Host_Modvote_Reset();

//
// tell all connected clients that we are going to a new level
//
	if (was_active)
		SV_BeginReconnect (was_active_client, reconnect_pending, MAX_SCOREBOARD, &reconnect_msg, &reconnect_named_msg);
	PR_SwitchQCVM(NULL);
	// the local client's reconnect redraws the screen (loading plaque, CSQC),
	// which switches to the client VM: only safe with no server VM active
	if (was_active && !isDedicated)
		Cmd_ExecuteString ((const char *)reconnect_named_msg.data + 1, src_server);	// skip the svc_stufftext byte
	SV_ClearClientMapDropCounts();
	SV_ClearClientLocDownloads();

//
// make cvars consistant
//
	if (coop.value)
		Cvar_Set ("deathmatch", "0");
	current_skill = (int)(skill.value + 0.5);
	if (current_skill < 0)
		current_skill = 0;
	if (current_skill > 3)
		current_skill = 3;

	Cvar_SetValue ("skill", (float)current_skill);

//
// set up the new server
//
	//memset (&sv, 0, sizeof(sv));
	SPAWN_MARK("pre-clear");
	Host_ClearMemory ();
	SPAWN_MARK("clear memory");
	if(!isDedicated)
		Draw_ReloadTextures(false);
	SPAWN_MARK("draw reload");

	q_strlcpy (sv.name, server, sizeof(sv.name));

	sv.protocol = sv_protocol; // johnfitz
	
	if (sv.protocol == PROTOCOL_RMQ)
	{
		// set up the protocol flags used by this server
		// (note - these could be cvar-ised so that server admins could choose the protocol features used by their servers)
		if (sv_protocol_pext2)	//spike: I don't really want to step on anyone's toes, but floats have the exact same precision as qc does.
			sv.protocolflags = PRFL_FLOATCOORD | PRFL_SHORTANGLE;
		else	//spike: purists might want to preserve the inprecision and just extend the range though. This matches vanilla QS. should compress a bit better too.
			sv.protocolflags = PRFL_INT32COORD | PRFL_SHORTANGLE;
	}
	else sv.protocolflags = 0;

	{	//update the serverinfo so that clients can know which csprogs they're allowed to use.
		void *csprogs = (void *)COM_LoadMallocFile("csprogs.dat", NULL);
		if (csprogs)
		{
			Info_SetKey(svs.serverinfo, sizeof(svs.serverinfo), "*csprogs", va("%#x", Com_BlockChecksum(csprogs, com_filesize)));
			Info_SetKey(svs.serverinfo, sizeof(svs.serverinfo), "*csprogssize", va("%#x", (unsigned)com_filesize));
			free(csprogs);
		}
		else
		{
			Info_SetKey(svs.serverinfo, sizeof(svs.serverinfo), "*csprogs", "");
			Info_SetKey(svs.serverinfo, sizeof(svs.serverinfo), "*csprogssize", "");
		}
	}

	Info_SetKey(svs.serverinfo, sizeof(svs.serverinfo), "*version", ENGINE_NAME_AND_VER); // woods send version info
	{
		const char *gamedirs = COM_GetGameNames(false);
		const char *active_gamedir = GAMENAME;

		if (*gamedirs)
		{
			const char *last = strrchr(gamedirs, ';');
			active_gamedir = last ? last + 1 : gamedirs;
		}

		Info_SetKey(svs.serverinfo, sizeof(svs.serverinfo), "*gamedir", active_gamedir);
	}

	PR_SwitchQCVM(vm);
// load progs to get entity field count
	PR_LoadProgs ("progs.dat", true, PROGHEADER_CRC, pr_ssqcbuiltins, pr_ssqcnumbuiltins);
	SPAWN_MARK("load progs");

// allocate server memory
	/* Host_ClearMemory() called above already cleared the whole sv structure */
	qcvm->max_edicts = CLAMP (MIN_EDICTS,(int)max_edicts.value,MAX_EDICTS); //johnfitz -- max_edicts cvar
	qcvm->edicts = (edict_t *) malloc (qcvm->max_edicts*qcvm->edict_size); // ericw -- sv.edicts switched to use malloc()
	if (!qcvm->edicts)
		Sys_Error ("SV_SpawnServer: out of memory (%d edicts x %d bytes)", qcvm->max_edicts, qcvm->edict_size);

	sv.datagram.maxsize = sizeof(sv.datagram_buf);
	sv.datagram.cursize = 0;
	sv.datagram.data = sv.datagram_buf;

	sv.multicast.maxsize = sizeof(sv.multicast_buf);
	sv.multicast.cursize = 0;
	sv.multicast.data = sv.multicast_buf;

	sv.reliable_datagram.maxsize = sizeof(sv.reliable_datagram_buf);
	sv.reliable_datagram.cursize = 0;
	sv.reliable_datagram.data = sv.reliable_datagram_buf;

	SV_AddSignonBuffer ();

// leave slots at start for clients only
	qcvm->num_edicts = qcvm->reserved_edicts = svs.maxclients+1;
	memset(qcvm->edicts, 0, qcvm->num_edicts*qcvm->edict_size); // ericw -- sv.edicts switched to use malloc()
	for (i=0 ; i<svs.maxclients ; i++)
	{
		ent = EDICT_NUM(i+1);
		svs.clients[i].edict = ent;
	}

	sv.state = ss_loading;
	sv.paused = false;
	sv.nomonsters = (nomonsters.value != 0.f); // woods #nomonsters (ironwail)
	sv.showflags = (showflags.value != 0.f); // woods #showflags

	qcvm->time = 1.0;

	q_strlcpy (sv.name, server, sizeof(sv.name));
	q_snprintf (sv.modelname, sizeof(sv.modelname), "maps/%s.bsp", server);
	qcvm->worldmodel = Mod_ForName (sv.modelname, false);
	SPAWN_MARK("world model");
	if (!qcvm->worldmodel || qcvm->worldmodel->type != mod_brush) // woods -- (manquake/proquake 3.99b: R00k) #mapchangeprotect
	{
		if (sv_defaultmap.string[0] != '\0')
		{
			strcpy(sv.name, sv_defaultmap.string);
			q_snprintf(sv.modelname, sizeof(sv.modelname), "maps/%s.bsp", sv_defaultmap.string);
			qcvm->worldmodel = Mod_ForName(sv.modelname, false);
			Con_Printf("attemping sv_defaultmap ^m%s.bsp^m\n", sv_defaultmap.string);
		}
		else
		{
			strcpy(sv.name, "start"); // just use start, instead of cvar
			q_snprintf(sv.modelname, sizeof(sv.modelname), "maps/%s.bsp", sv.name);
			qcvm->worldmodel = Mod_ForName(sv.modelname, false);
			Cvar_SetQuick (&sv_defaultmap, "start");
			Con_Printf("no sv_defaultmap is set, using ^mstart.bsp^m as substitute\n");
		}
	}
		
	if (!qcvm->worldmodel || qcvm->worldmodel->type != mod_brush)
	{
		Con_Printf ("Couldn't spawn server, missing map '%s'\n", sv.modelname);
		sv.active = false;
		return;
	}
	
	sv.models[1] = qcvm->worldmodel;
	qcvm->GetModel = SV_ModelForIndex;

	if (sv_mapcrc.value) // woods #mapcrc
	{
		// Use checksums of the BSP bytes actually loaded.
		sv.map_crc_quick = qcvm->worldmodel->bsp_checksum_quick;
		sv.map_crc_full = qcvm->worldmodel->bsp_checksum;
		Con_DPrintf ("sv_mapcrc: quick %u, full %u\n", sv.map_crc_quick, sv.map_crc_full);
		Info_SetKey (svs.serverinfo, sizeof(svs.serverinfo), "*mapcrc_quick", va("%u", sv.map_crc_quick));
		Info_SetKey (svs.serverinfo, sizeof(svs.serverinfo), "*mapcrc_full", va("%u", sv.map_crc_full));
	}
	else
	{
		sv.map_crc_quick = sv.map_crc_full = 0;
		Info_SetKey (svs.serverinfo, sizeof(svs.serverinfo), "*mapcrc_quick", "");
		Info_SetKey (svs.serverinfo, sizeof(svs.serverinfo), "*mapcrc_full", "");
	}

//
// clear world interaction links
//
	SV_ClearWorld ();

	sv.sound_precache[0] = dummy;
	
	// woods #give+
	SV_Precache_Sound("items/protect.wav"); 
	SV_Precache_Sound("items/protect2.wav");
	SV_Precache_Sound("items/protect3.wav");
	SV_Precache_Sound("items/armor1.wav");
	SV_Precache_Sound("items/damage.wav");
	SV_Precache_Sound("items/damage2.wav");
	SV_Precache_Sound("items/damage3.wav");
	SV_Precache_Sound("items/inv1.wav");
	SV_Precache_Sound("items/inv2.wav");
	SV_Precache_Sound("items/inv3.wav");
	SV_Precache_Sound("items/r_item1.wav");
	SV_Precache_Sound("items/suit.wav");
	SV_Precache_Sound("items/suit2.wav");
	sv.model_precache[0] = dummy;
	sv.model_precache[1] = sv.modelname;
	// Slot 0 is reserved; the world and inline models occupy slots 1 through numsubmodels.
	if (qcvm->worldmodel->numsubmodels >= MAX_MODELS)
	{
		Con_Printf ("too many inline models %s\n", sv.modelname);
		sv.active = false;
		return;
	}
	for (i=1 ; i<qcvm->worldmodel->numsubmodels ; i++)
	{
		sv.model_precache[1+i] = localmodels[i];
		sv.models[i+1] = Mod_ForName (localmodels[i], false);
	}

//
// load the rest of the entities
//
	ent = EDICT_NUM(0);
	memset (&ent->v, 0, qcvm->progs->entityfields * 4);
	ent->free = false;
	ent->v.model = PR_SetEngineString(qcvm->worldmodel->name);
	PR_InvalidateFindEntvar (qcvm, model);
	ent->v.modelindex = 1;		// world model
	ent->v.solid = SOLID_BSP;
	ent->v.movetype = MOVETYPE_PUSH;

	if (coop.value)
		pr_global_struct->coop = coop.value;
	else
		pr_global_struct->deathmatch = deathmatch.value;

	pr_global_struct->mapname = PR_SetEngineString(sv.name);

// serverflags are for cross level information (sigils)
	pr_global_struct->serverflags = svs.serverflags;

	if (developer.value)
	{
	extern double com_findfile_time, texmgr_load_time, mod_load_total_time, mod_load_read_time;
	extern unsigned int com_findfile_calls, texmgr_load_calls, mod_load_calls;
	double ff0 = com_findfile_time, tm0 = texmgr_load_time, ml0 = mod_load_total_time, mr0 = mod_load_read_time;
	unsigned int ffc0 = com_findfile_calls, tmc0 = texmgr_load_calls, mlc0 = mod_load_calls;
	double t0 = Sys_DoubleTime ();

	ED_LoadFromFile (qcvm->worldmodel->entities);

	Con_DPrintf ("ED_LoadFromFile: %.1fms (models %.1fms/%u read %.1fms findfile %.1fms/%u texmgr %.1fms/%u)\n",
		(Sys_DoubleTime()-t0)*1000.0,
		(mod_load_total_time-ml0)*1000.0, mod_load_calls-mlc0, (mod_load_read_time-mr0)*1000.0,
		(com_findfile_time-ff0)*1000.0, com_findfile_calls-ffc0, (texmgr_load_time-tm0)*1000.0, texmgr_load_calls-tmc0);
	}
	else
		ED_LoadFromFile (qcvm->worldmodel->entities);

	SPAWN_MARK("entities");
	SV_EnsureSinglePlayerStart(); // woods #spawn

	sv.active = true;

	SV_Precache_Model("progs/player.mdl");	//Spike -- SV_CreateBaseline depends on this model.

// all setup is completed, any further precache statements are errors
	sv.state = ss_active;
	qcvm->worldlocked = true;

// run two frames to allow everything to settle
	host_frametime = 0.1;
	SV_Physics (host_frametime);
	SV_Physics (host_frametime);
	SV_ClearDatagram ();
	SPAWN_MARK("settle physics");

// create a baseline for more efficient communications
	SV_CreateBaseline ();
	SPAWN_MARK("baselines");

	//johnfitz -- warn if signon buffer larger than standard server can handle
	for (i = 0, signonsize = 0; i < sv.num_signon_buffers; i++)
		signonsize += sv.signon_buffers[i]->cursize;
	if (signonsize > 64000-2)
		Con_DWarning ("%i byte signon buffer exceeds QS limit of 63998.\n", signonsize);
	else if (signonsize > 8000-2) //max size that will fit into 8000-sized client->message buffer with 2 extra bytes on the end
		Con_DWarning ("%i byte signon buffer exceeds standard limit of 7998.\n", signonsize);
	//johnfitz

	if (was_active)
		NET_PumpServerAcks ();	// harvest reconnect ACKs that arrived during map load; other packets wait for the first tick

// send serverinfo to all connected clients
	for (i=0,host_client = svs.clients ; i<svs.maxclients ; i++, host_client++)
	{
		qboolean need_preamble = false;
		if (was_active && i < MAX_SCOREBOARD && !was_active_client[i])
			continue;	// defensive: the ACK-only harvests defer connects, but a slot that became active mid-load already started signon
		host_client->knowntoqc = false;
		if (!host_client->active)
			continue;
		if (i < MAX_SCOREBOARD && reconnect_pending[i] && host_client->netconnection)
		{
			if (NET_CanSendMessage (host_client->netconnection) &&
				NET_SendMessage (host_client->netconnection, (sizebuf_t *)SV_ReconnectMessageFor (host_client, &reconnect_msg, &reconnect_named_msg)) == 1)
				reconnect_pending[i] = false;
			else
				need_preamble = true;
		}
		SV_SendServerinfo (host_client);
		if (need_preamble && host_client->active && host_client->netconnection)
			SV_QueueReconnectPreamble (host_client, SV_ReconnectMessageFor (host_client, &reconnect_msg, &reconnect_named_msg));
	}

	Con_DPrintf ("Server spawned.\n");
	if (developer.value)
		Con_DPrintf ("SV_SpawnServer total: %.1fms\n", (Sys_DoubleTime()-sp_t0)*1000.0);
#undef SPAWN_MARK
}

//================
// sv_timer -- woods #svtimer
//================

// Main-thread timer state (driven by SV_ProcessTimerExecution)
static qboolean sv_timer_active = false;
static int sv_timer_remaining = 0;		// > 0 for finite, -1 for infinite
static Uint64 sv_timer_interval_ms = 0;
static Uint64 sv_timer_next_tick = 0;
static char sv_timer_command[1024] = "";	// Increased buffer size

/*
================
SV_SetTimer_f

Sets up a repeating server command timer driven by main-thread ticks
================
*/
static void SV_SetTimer_f(void)
{
	int count;
	float interval;
	int i;
	char combined_args[1024];	// Increased buffer size to match sv_timer_command
	double interval_double_ms;
	Uint64 interval_ms;
	size_t cmd_len;

	// "0" alone is enough to disable the timer
	if (Cmd_Argc() >= 2 && !strcmp(Cmd_Argv(1), "0"))
	{
		SV_CleanupTimer();
		Con_Printf("Timer disabled\n");
		return;
	}

	if (Cmd_Argc() < 4)
	{
		Con_Printf("Usage: %s <count> <interval> <command>\n", Cmd_Argv(0));
		Con_Printf("       %s 0 (disable the timer)\n", Cmd_Argv(0));
		Con_Printf("  count: number of executions (-1 for infinite)\n");
		Con_Printf("  interval: time between executions in seconds\n");
		Con_Printf("  command: command to execute (avoid quotes and semicolons)\n");
		return;
	}

	count = atoi(Cmd_Argv(1));
	interval = atof(Cmd_Argv(2));

	// Validate arguments (reject NaN and non-positive intervals)
	if (!(interval > 0.0f) || (count <= 0 && count != -1))
	{
		Con_Printf("Count must be positive or -1 for infinite, interval must be positive\n");
		return;
	}

	// Replace any existing timer
	SV_CleanupTimer();

	// Combine command arguments with length checking
	combined_args[0] = '\0';
	for (i = 3; i < Cmd_Argc(); i++)
	{
		if (i > 3)
		{
			if (q_strlcat(combined_args, " ", sizeof(combined_args)) >= sizeof(combined_args))
			{
				Con_Printf("Warning: Timer command truncated (too long)\n");
				break;
			}
		}
		if (q_strlcat(combined_args, Cmd_Argv(i), sizeof(combined_args)) >= sizeof(combined_args))
		{
			Con_Printf("Warning: Timer command truncated (too long)\n");
			break;
		}
	}

	// Check for problematic characters that could break command parsing
	if (strchr(combined_args, ';') || strchr(combined_args, '"') || strchr(combined_args, '\n'))
	{
		Con_Printf("Warning: Command contains special characters (quotes, semicolons, newlines)\n");
		Con_Printf("         that may cause unexpected parsing behavior.\n");
	}

	// Set up timer state
	cmd_len = q_strlcpy(sv_timer_command, combined_args, sizeof(sv_timer_command));
	if (cmd_len >= sizeof(sv_timer_command))
	{
		sv_timer_command[0] = '\0';
		Con_Printf("Error: Timer command too long (max %d characters)\n",
			(int)sizeof(sv_timer_command) - 1);
		return;
	}

	// Convert to milliseconds without out-of-range float-to-int casts
	interval_double_ms = (double)interval * 1000.0;
	if (interval_double_ms < 1.0)
		interval_ms = 1;
	else if (interval_double_ms >= (double)UINT32_MAX)
		interval_ms = UINT32_MAX;
	else
		interval_ms = (Uint64)(interval_double_ms + 0.5);

	sv_timer_remaining = count;
	sv_timer_interval_ms = interval_ms;
	sv_timer_next_tick = SDL_GetTicks() + interval_ms;
	sv_timer_active = true;

	{
		// Prettier banner with infinity symbol for unlimited timers
		const char *count_str = (count == -1) ? "∞" : va("%d", count);
		Con_Printf("Timer set: %s executions of \"%s\" every %.2f seconds\n",
			count_str, sv_timer_command, interval);
	}
}

/*
================
SV_ProcessTimerExecution

Call this from the main game loop to execute due timer commands on the main thread.
Preserves exact finite execution counts without bursting after stalls.
================
*/
void SV_ProcessTimerExecution(void)
{
	Uint64 now;

	if (!sv_timer_active || !sv_timer_command[0])
		return;

	now = SDL_GetTicks();
	if (now < sv_timer_next_tick)
		return;

	if (sv_timer_remaining > 0)
	{
		if (--sv_timer_remaining == 0)
			sv_timer_active = false;
	}
	// -1 means "infinite"; leave sv_timer_remaining untouched

	if (sv_timer_active)
	{
		sv_timer_next_tick += sv_timer_interval_ms;
		if (sv_timer_next_tick <= now)
			sv_timer_next_tick = now + sv_timer_interval_ms;
	}

	Cbuf_AddText(sv_timer_command);
	Cbuf_AddText("\n");
}

/*
================
SV_CleanupTimer

Call this during shutdown to clean up the timer
================
*/
void SV_CleanupTimer(void)
{
	sv_timer_active = false;
	sv_timer_remaining = 0;
	sv_timer_interval_ms = 0;
	sv_timer_next_tick = 0;
	sv_timer_command[0] = '\0';
}
