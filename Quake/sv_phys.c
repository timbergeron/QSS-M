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
// sv_phys.c

#include "quakedef.h"

/*


pushmove objects do not obey gravity, and do not interact with each other or trigger fields, but block normal movement and push normal objects when they move.

onground is set for toss objects when they come to a complete rest.  it is set for steping or walking objects

doors, plats, etc are SOLID_BSP, and MOVETYPE_PUSH
bonus items are SOLID_TRIGGER touch, and MOVETYPE_TOSS
corpses are SOLID_NOT and MOVETYPE_TOSS
crates are SOLID_BBOX and MOVETYPE_TOSS
walking monsters are SOLID_SLIDEBOX and MOVETYPE_STEP
flying/floating monsters are SOLID_SLIDEBOX and MOVETYPE_FLY

solid_edge items only clip against bsp models.

*/

cvar_t	sv_friction = {"sv_friction","4",CVAR_NOTIFY|CVAR_SERVERINFO};
cvar_t	sv_stopspeed = {"sv_stopspeed","100",CVAR_NONE};
cvar_t	sv_gravity = {"sv_gravity","800",CVAR_NOTIFY|CVAR_SERVERINFO};
cvar_t	sv_maxvelocity = {"sv_maxvelocity","2000",CVAR_NONE};
cvar_t	sv_nostep = {"sv_nostep","0",CVAR_NONE};
cvar_t	sv_freezenonclients = {"sv_freezenonclients","0",CVAR_NONE};
cvar_t	sv_gameplayfix_spawnbeforethinks = {"sv_gameplayfix_spawnbeforethinks","0",CVAR_NONE};
cvar_t	sv_gameplayfix_sameframeedicts = {"sv_gameplayfix_sameframeedicts","0",CVAR_NONE};
cvar_t	sv_gameplayfix_bouncedownslopes = {"sv_gameplayfix_bouncedownslopes","0",CVAR_NONE};	//fixes grenades making horrible noises on slopes.
cvar_t	sv_gameplayfix_elevators = {"sv_gameplayfix_elevators","2",CVAR_ARCHIVE};	//0=off; 1=clients only; 2=all entities.
cvar_t	sv_gameplayfix_fishcount = {"sv_gameplayfix_fishcount","1",CVAR_NONE};

cvar_t	sv_sound_watersplash	= {"sv_sound_watersplash",	"misc/h2ohit1.wav", CVAR_NONE};
cvar_t	sv_sound_land			= {"sv_sound_land",			"demon/dland2.wav", CVAR_NONE};

cvar_t	sv_pushcache = {"sv_pushcache","1",CVAR_NONE};	//0=off, 1=on, 2=on+verify against the plain scan, 3=+force the fallback path


void SV_Physics_Toss (edict_t *ent);

static void World_StartSound (edict_t *entity, float *origin, int channel, const char *sample, int volume, float attenuation)
{	//small helper function
	if (qcvm == &sv.qcvm)
		SV_StartSound(entity, origin, channel, sample, volume, attenuation);
	else
	{
		vec3_t mid;
		int i;
		if (!origin)
		{
			for (i = 0; i < 3; i++)
				mid[i] = entity->v.origin[i]+0.5*(entity->v.mins[i]+entity->v.maxs[i]);
			origin = mid;
		}
		S_StartSound(-NUM_FOR_EDICT(entity), channel, S_PrecacheSound(sample), origin, volume, attenuation);
	}
}

/* ------------------------------------------------------------------ *
 *  SV_CheckPowerupWarn -- woods - #resurrect #give+
 * ------------------------------------------------------------------ */
static void SV_CheckPowerupWarn (edict_t *ent)
{
	float t;
	eval_t *val;
	static int ofs_super_damage_finished = -1;
	static int ofs_invincible_finished = -1;
	static int ofs_invisible_finished = -1;
	static qboolean offsets_init = false;
	static float last_quad_warn = 0.0f;
	static float last_pent_warn = 0.0f;
	static float last_ring_warn = 0.0f;

	/* Initialize field offsets on first call */
	if (!offsets_init)
	{
		ofs_super_damage_finished = ED_FindFieldOffset("super_damage_finished");
		ofs_invincible_finished = ED_FindFieldOffset("invincible_finished");
		ofs_invisible_finished = ED_FindFieldOffset("invisible_finished");
		offsets_init = true;
	}

	/* Quad Damage --------------------------------------------------- */
	if (((unsigned)ent->v.items & IT_QUAD) &&
	    ofs_super_damage_finished >= 0 &&
	    (val = GetEdictFieldValue(ent, ofs_super_damage_finished)) &&
	    (t = val->_float - qcvm->time) > 0.0f && t <= 3.0f)
	{
		if (t > 2.9f && qcvm->time > last_quad_warn + 0.1f)        /* prevent duplicate sounds */
		{
			SV_StartSound (ent, NULL, 0, "items/damage2.wav",
			               255, 1.0f);
			last_quad_warn = qcvm->time;
		}
	}

	/* Pent (Invulnerability) --------------------------------------- */
	if (((unsigned)ent->v.items & IT_INVULNERABILITY) &&
	    ofs_invincible_finished >= 0 &&
	    (val = GetEdictFieldValue(ent, ofs_invincible_finished)) &&
	    (t = val->_float - qcvm->time) > 0.0f && t <= 3.0f)
	{
		if (t > 2.9f && qcvm->time > last_pent_warn + 0.1f)
		{
			SV_StartSound (ent, NULL, 0, "items/protect2.wav",
			               255, 1.0f);
			last_pent_warn = qcvm->time;
		}
	}

	/* Ring (Invisibility) ------------------------------------------ */
	if (((unsigned)ent->v.items & IT_INVISIBILITY) &&
	    ofs_invisible_finished >= 0 &&
	    (val = GetEdictFieldValue(ent, ofs_invisible_finished)) &&
	    (t = val->_float - qcvm->time) > 0.0f && t <= 3.0f)
	{
		if (t > 2.9f && qcvm->time > last_ring_warn + 0.1f)
		{
			SV_StartSound (ent, NULL, 0, "items/inv2.wav",
			               255, 1.0f);
			last_ring_warn = qcvm->time;
		}
	}
}

static void SV_CheckResurrectInvuln (client_t *client, edict_t *ent)
{
	eval_t *val;
	int ofs;
	qboolean expired;

	if (!(client->powerup_warn_flags & PWARN_RESURRECT_INVULN))
		return;

	/* items/effects can exceed INT_MAX once high-bit item/effect flags are
	   set. Use unsigned casts so clearing one bit cannot poison the rest. */
	expired = (((unsigned)ent->v.items & IT_INVULNERABILITY) == 0);
	ofs = ED_FindFieldOffset("invincible_finished");
	if (ofs >= 0 && (val = GetEdictFieldValue(ent, ofs)) &&
		val->_float <= qcvm->time)
		expired = true;

	if (!expired)
		return;

	ent->v.items = (unsigned)ent->v.items & ~(unsigned)IT_INVULNERABILITY;
	if (qcvm->brokeneffects)
		ent->v.effects = (unsigned)ent->v.effects & ~(unsigned)EFQE_PENTLIGHT;
	else
		ent->v.effects = (unsigned)ent->v.effects & ~(unsigned)EF_DIMLIGHT;

	ofs = ED_FindFieldOffset("invincible_time");
	if (ofs >= 0 && (val = GetEdictFieldValue(ent, ofs)))
		val->_float = 0.0f;

	client->powerup_warn_flags &= ~PWARN_RESURRECT_INVULN;
}

/*
================
SV_CheckVelocity
================
*/
void SV_CheckVelocity (edict_t *ent)
{
	int		i;

//
// bound velocity
//
	for (i=0 ; i<3 ; i++)
	{
		if (IS_NAN(ent->v.velocity[i]))
		{
			Con_DPrintf ("Got a NaN velocity on entity %i (%s)\n",
				NUM_FOR_EDICT(ent), PR_GetString(ent->v.classname));
			ent->v.velocity[i] = 0;
		}
		if (IS_NAN(ent->v.origin[i]))
		{
			Con_Printf ("Got a NaN origin on entity %i (%s)\n",
				NUM_FOR_EDICT(ent), PR_GetString(ent->v.classname));
			ent->v.origin[i] = 0;
		}
		if (ent->v.velocity[i] > sv_maxvelocity.value)
			ent->v.velocity[i] = sv_maxvelocity.value;
		else if (ent->v.velocity[i] < -sv_maxvelocity.value)
			ent->v.velocity[i] = -sv_maxvelocity.value;
	}
}

/*
=============
SV_RunThink

Runs thinking code if time.  There is some play in the exact time the think
function will be called, because it is called before any movement is done
in a frame.  Not used for pushmove objects, because they must be exact.
Returns false if the entity removed itself.
=============
*/
/*
=============
SV_PredictPlatformThinkPos

A 10 Hz monster standing on a moving pusher is carried every server frame,
but clients interpolate its origin over the whole think interval and so
lag behind the platform. Record where the pusher will have carried it by
its next think, so the network code can send that as the lerp target.
(sv_smoothplatformlerps, from vkQuake)
=============
*/
static void SV_PredictPlatformThinkPos (edict_t *ent, float thinktime)
{
	edict_t	*pusher;
	double	remaining, frametime, untilthink, time;
	int		i;

	ent->lastthink = 0;
	if (qcvm != &sv.qcvm || ent->free || ent->v.movetype != MOVETYPE_STEP || !((int)ent->v.flags & FL_ONGROUND))
		return;
	if (!ent->v.groundentity || ent->v.nextthink <= 0 || ent->v.nextthink - thinktime >= 0.105f)
		return;

	// only a linear pusher carries its riders along its velocity
	pusher = ED_LiveEdictFromOffset (ent->v.groundentity);
	if (!pusher || pusher == ent || pusher->v.movetype != MOVETYPE_PUSH ||
		pusher->v.avelocity[0] || pusher->v.avelocity[1] || pusher->v.avelocity[2] ||
		(!pusher->v.velocity[0] && !pusher->v.velocity[1] && !pusher->v.velocity[2]))
		return;

	remaining = pusher->v.nextthink - pusher->v.ltime;
	frametime = qcvm->frametime;
	untilthink = ent->v.nextthink - qcvm->time;
	if (remaining <= 0 || frametime <= 0 || untilthink < frametime)
		return;

	// whole server frames until the next think, capped by the pusher's remaining move
	time = q_min (floor (untilthink / frametime) * frametime, remaining);
	if (time <= 0)
		return;
	for (i = 0; i < 3; i++)
		ent->predthinkpos[i] = ent->v.origin[i] + pusher->v.velocity[i] * time;
	VectorCopy (pusher->v.velocity, ent->predvelocity);
	VectorSubtract (ent->v.origin, pusher->v.origin, ent->predoffset);
	ent->predpusher = ent->v.groundentity;
	ent->lastthink = thinktime;
}

qboolean SV_RunThink (edict_t *ent)
{
	float	thinktime;
	float	old_total_monsters;
	qboolean fix_fishcount;

	thinktime = ent->v.nextthink;
	if (thinktime <= 0 || thinktime > qcvm->time + qcvm->frametime)
		return true;

	if (thinktime < qcvm->time)
		thinktime = qcvm->time;	// don't let things stay in the past.
								// it is possible to start that way
								// by a trigger with a local time.

	ent->oldthinktime = thinktime;
	ent->oldframe = ent->v.frame; //johnfitz
	fix_fishcount = sv_gameplayfix_fishcount.value &&
	    ent->swimmonster_start_counted &&
	    !strcmp(PR_GetFunctionName(ent->v.think), "swimmonster_start_go");
	old_total_monsters = pr_global_struct->total_monsters;

	ent->v.nextthink = 0;
	pr_global_struct->time = thinktime;
	pr_global_struct->self = EDICT_TO_PROG(ent);
	pr_global_struct->other = EDICT_TO_PROG(qcvm->edicts);
	PR_ExecuteProgram (ent->v.think);

	if (fix_fishcount)
	{
		ent->swimmonster_start_counted = false;
		if (pr_global_struct->total_monsters == old_total_monsters + 1.0f)
			pr_global_struct->total_monsters = old_total_monsters;
	}

	SV_PredictPlatformThinkPos (ent, thinktime);

	return !ent->free;
}

/*
==================
SV_Impact

Two entities have touched, so run their touch functions
==================
*/
void SV_Impact (edict_t *e1, edict_t *e2)
{
	int		old_self, old_other;

	old_self = pr_global_struct->self;
	old_other = pr_global_struct->other;

	pr_global_struct->time = qcvm->time;
	if (e1->v.touch && e1->v.solid != SOLID_NOT)
	{
		pr_global_struct->self = EDICT_TO_PROG(e1);
		pr_global_struct->other = EDICT_TO_PROG(e2);
		PR_ExecuteProgram (e1->v.touch);
	}

	if (e2->v.touch && e2->v.solid != SOLID_NOT)
	{
		pr_global_struct->self = EDICT_TO_PROG(e2);
		pr_global_struct->other = EDICT_TO_PROG(e1);
		PR_ExecuteProgram (e2->v.touch);
	}

	pr_global_struct->self = old_self;
	pr_global_struct->other = old_other;
}


/*
==================
ClipVelocity

Slide off of the impacting object
returns the blocked flags (1 = floor, 2 = step / wall)
==================
*/
#define	STOP_EPSILON	0.1

int ClipVelocity (vec3_t in, vec3_t normal, vec3_t out, float overbounce)
{
	float	backoff;
	float	change;
	int		i, blocked;

	blocked = 0;
	if (normal[2] > 0)
		blocked |= 1;		// floor
	if (!normal[2])
		blocked |= 2;		// step

	backoff = DotProduct (in, normal) * overbounce;

	for (i=0 ; i<3 ; i++)
	{
		change = normal[i]*backoff;
		out[i] = in[i] - change;
		if (out[i] > -STOP_EPSILON && out[i] < STOP_EPSILON)
			out[i] = 0;
	}

	return blocked;
}


/*
============
SV_FlyMove

The basic solid body movement clip that slides along multiple planes
Returns the clipflags if the velocity was modified (hit something solid)
1 = floor
2 = wall / step
4 = dead stop
If steptrace is not NULL, the trace of any vertical wall hit will be stored
============
*/
#define	MAX_CLIP_PLANES	5
int SV_FlyMove (edict_t *ent, float time, trace_t *steptrace)
{
	int			bumpcount, numbumps;
	vec3_t		dir;
	float		d;
	int			numplanes;
	vec3_t		planes[MAX_CLIP_PLANES];
	vec3_t		primal_velocity, original_velocity, new_velocity;
	int			i, j;
	trace_t		trace;
	vec3_t		end;
	float		time_left;
	int			blocked;

	numbumps = 4;

	blocked = 0;
	VectorCopy (ent->v.velocity, original_velocity);
	VectorCopy (ent->v.velocity, primal_velocity);
	numplanes = 0;

	time_left = time;

	for (bumpcount=0 ; bumpcount<numbumps ; bumpcount++)
	{
		if (!ent->v.velocity[0] && !ent->v.velocity[1] && !ent->v.velocity[2])
			break;

		for (i=0 ; i<3 ; i++)
			end[i] = ent->v.origin[i] + time_left * ent->v.velocity[i];

		trace = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, false, ent);

		if (trace.allsolid)
		{	// entity is trapped in another solid
			VectorCopy (vec3_origin, ent->v.velocity);
			return 3;
		}

		if (trace.fraction > 0)
		{	// actually covered some distance
			VectorCopy (trace.endpos, ent->v.origin);
			VectorCopy (ent->v.velocity, original_velocity);
			numplanes = 0;
		}

		if (trace.fraction == 1)
			 break;		// moved the entire distance

		if (!trace.ent)
			Sys_Error ("SV_FlyMove: !trace.ent");

		if (trace.plane.normal[2] > 0.7)
		{
			blocked |= 1;		// floor
			if (trace.ent->v.solid == SOLID_BSP)
			{
				ent->v.flags =	(int)ent->v.flags | FL_ONGROUND;
				ent->v.groundentity = EDICT_TO_PROG(trace.ent);
				SV_PushCache_RefreshEdict (ent);
			}
		}
		if (!trace.plane.normal[2])
		{
			blocked |= 2;		// step
			if (steptrace)
				*steptrace = trace;	// save for player extrafriction
		}

//
// run the impact function
//
		SV_Impact (ent, trace.ent);
		if (ent->free)
			break;		// removed by the impact function

		if (pr_checkextension.value && !trace.fraction && trace.ent == qcvm->edicts)
		{
			// Rounding can put the end of a slide back inside the same plane.
			// Give the next trace clearance before treating it as another constraint.
			for (i = 0; i < numplanes; i++)
				if (VectorCompare (trace.plane.normal, planes[i]))
					break;
			if (i < numplanes)
			{
				VectorMA (ent->v.velocity, STOP_EPSILON, trace.plane.normal, ent->v.velocity);
				continue;
			}
		}

		time_left -= time_left * trace.fraction;

	// cliped to another plane
		if (numplanes >= MAX_CLIP_PLANES)
		{	// this shouldn't really happen
			VectorCopy (vec3_origin, ent->v.velocity);
			return 3;
		}

		VectorCopy (trace.plane.normal, planes[numplanes]);
		numplanes++;

//
// modify original_velocity so it parallels all of the clip planes
//
		for (i=0 ; i<numplanes ; i++)
		{
			ClipVelocity (original_velocity, planes[i], new_velocity, 1);
			for (j=0 ; j<numplanes ; j++)
				if (j != i)
				{
					if (DotProduct (new_velocity, planes[j]) < 0)
						break;	// not ok
				}
			if (j == numplanes)
				break;
		}

		if (i != numplanes)
		{	// go along this plane
			VectorCopy (new_velocity, ent->v.velocity);
		}
		else
		{	// go along the crease
			if (numplanes != 2)
			{
//				Con_Printf ("clip velocity, numplanes == %i\n",numplanes);
				VectorCopy (vec3_origin, ent->v.velocity);
				return 7;
			}
			CrossProduct (planes[0], planes[1], dir);
			d = DotProduct (dir, ent->v.velocity);
			VectorScale (dir, d, ent->v.velocity);
		}

//
// if original velocity is against the original velocity, stop dead
// to avoid tiny occilations in sloping corners
//
		if (DotProduct (ent->v.velocity, primal_velocity) <= 0)
		{
			VectorCopy (vec3_origin, ent->v.velocity);
			return blocked;
		}
	}

	return blocked;
}


/*
============
SV_AddGravity

============
*/
void SV_AddGravity (edict_t *ent)
{
	float	ent_gravity;
	eval_t	*val;

	val = GetEdictFieldValue(ent, qcvm->extfields.gravity);
	if (val && val->_float)
		ent_gravity = val->_float;
	else
		ent_gravity = 1.0;

	ent->v.velocity[2] -= ent_gravity * sv_gravity.value * qcvm->frametime;
}


/*
===============================================================================

PUSHMOVE

===============================================================================
*/

/*
============
SV_PushEntity

Does not change the entities velocity at all
============
*/
trace_t SV_PushEntity (edict_t *ent, vec3_t push)
{
	trace_t	trace;
	vec3_t	end;

	VectorAdd (ent->v.origin, push, end);

	if (ent->v.movetype == MOVETYPE_FLYMISSILE)
		trace = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, MOVE_MISSILE, ent);
	else if (ent->v.solid == SOLID_TRIGGER || ent->v.solid == SOLID_EXT_BSPTRIGGER || ent->v.solid == SOLID_NOT)
	// only clip against bmodels
		trace = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, MOVE_NOMONSTERS, ent);
	else
		trace = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, MOVE_NORMAL, ent);

	VectorCopy (trace.endpos, ent->v.origin);
	SV_LinkEdict (ent, true);

	if (trace.ent)
		SV_Impact (ent, trace.ent);

	return trace;
}


/*
============================================================================

PUSHER CANDIDATE CACHE

Every moving MOVETYPE_PUSH entity has to consider every other entity in the
game.  On a map like Immortal Lock (9.5k edicts, 185 func_trains moving at
once) that is ~1.8M edict visits per server tick, and it dominates the frame.

The set of entities a pusher can move is the same for every pusher within a
tick, so it is built once and reused.  The list is deliberately a *superset*:
both pusher loops still run the original movetype/free tests on each entry, so
a list that is stale in the too-large direction cannot change behaviour.  What
must never happen is a list that is missing a live candidate, so the cache is
dropped by everything that can turn a non-candidate into one --- any call into
QC (pr_exec.c), ED_ClearEdict/ED_Free (pr_edict.c), and the top of every
SV_Physics frame, which covers console commands, savegame loads and map spawn.

If the cache is dropped part way through a pusher's loop (a blocked/touch
callback spawned or altered something) the iterator falls back to the plain
scan from the next edict number onwards, so the visited set and its order stay
identical to the uncached code.

============================================================================
*/

//indices come from our own list or the loop bound, both already < num_edicts.
#define PUSH_EDICT(e)	((edict_t *)((byte *)qcvm->edicts + (e) * qcvm->edict_size))

static FUNC_ALWAYSINLINE qboolean SV_IsPushCandidate (const edict_t *check)
{
	if (check->v.movetype == MOVETYPE_PUSH
	|| check->v.movetype == MOVETYPE_NONE
	|| check->v.movetype == MOVETYPE_NOCLIP)
		return false;
	return !check->free;
}

/*
============
SV_UpdatePushCandidates

Returns true if qcvm->pushcache is usable for this scan.
============
*/
static qboolean SV_UpdatePushCandidates (void)
{
	qcvm_t	*vm = qcvm;
	byte	*ptr;
	size_t	edict_size;
	int		e, num_edicts, count;
	pushcache_entry_t *cache;
	int		*map;

	if (!sv_pushcache.value)
		return false;

	if (vm->pushcache_valid)
		return true;

	num_edicts = vm->num_edicts;
	if (vm->pushcache_max < num_edicts)
	{
		int		newmax = vm->max_edicts;
		pushcache_entry_t *grown;

		if (newmax < num_edicts)
			newmax = num_edicts;
		grown = (pushcache_entry_t *) realloc (vm->pushcache, sizeof(*grown) * (size_t)newmax);
		if (!grown)
			return false;	//just keep using the plain scan
		vm->pushcache = grown;
		vm->pushcache_max = newmax;
	}
	if (vm->pushcache_map_max < num_edicts)
	{
		int		newmax = vm->max_edicts;
		int		*grown;

		if (newmax < num_edicts)
			newmax = num_edicts;
		grown = (int *) realloc (vm->pushcache_map, sizeof(*grown) * (size_t)newmax);
		if (!grown)
			return false;
		vm->pushcache_map = grown;
		vm->pushcache_map_max = newmax;
	}

	edict_size = (size_t)vm->edict_size;
	cache = vm->pushcache;
	map = vm->pushcache_map;
	if (num_edicts > 0)
		map[0] = -1;
	count = 0;
	ptr = (byte *)vm->edicts + edict_size;
	for (e = 1; e < num_edicts; e++, ptr += edict_size)
	{
		const edict_t *check = (const edict_t *)ptr;
		if (e + 8 < num_edicts)
		{
			const edict_t *ahead = (const edict_t *)(ptr + 8 * edict_size);
			Q_PREFETCH (&ahead->v.movetype);
			Q_PREFETCH (&ahead->free);
		}
		if (SV_IsPushCandidate (check))
		{
			pushcache_entry_t *dst = &cache[count];
			dst->e = e;
			dst->groundentity = ((int)check->v.flags & FL_ONGROUND) ? check->v.groundentity : -1;
			VectorCopy (check->v.absmin, dst->absmin);
			VectorCopy (check->v.absmax, dst->absmax);
			map[e] = count++;
		}
		else
			map[e] = -1;
	}

	vm->pushcache_count = count;
	vm->pushcache_map_edicts = num_edicts;
	vm->pushcache_valid = true;
	return true;
}

typedef struct
{
	qboolean	uselist;
	int			listpos;
	int			count;
	const pushcache_entry_t *entries;
	float		mins[3];
	float		maxs[3];
	int			pusher_prog;
	int			e;			//edict number most recently returned
	edict_t		*cur;		//plain-scan cursor, so that path stays a pointer walk
	byte		*base;		//qcvm->edicts and edict_size are fixed for the level, so
	int			size;		// hoist them out of the loop; qcvm is thread-local
	qboolean	verifying;	//sv_pushcache 2+
	int			shadow;		//position of the shadow plain scan
	qboolean	torture;	//sv_pushcache 3
	int			yields;
	int			limit;		//cached qcvm->num_edicts; see SV_PushIter_Next
} pushiter_t;

static FUNC_ALWAYSINLINE void SV_PushIter_Begin (pushiter_t *it, const vec3_t mins, const vec3_t maxs, int pusher_prog)
{
	qcvm_t *vm = qcvm;
	it->uselist = SV_UpdatePushCandidates ();
	it->listpos = 0;
	it->count = vm->pushcache_count;
	it->entries = vm->pushcache;
	VectorCopy (mins, it->mins);
	VectorCopy (maxs, it->maxs);
	it->pusher_prog = pusher_prog;
	it->e = 0;
	it->base = (byte *)vm->edicts;
	it->size = vm->edict_size;
	it->cur = (edict_t *)it->base;			//edict 0; the first step lands on 1
	it->verifying = (sv_pushcache.value >= 2);
	it->shadow = 0;
	it->torture = (sv_pushcache.value >= 3);
	it->yields = 0;
	it->limit = vm->num_edicts;
}

/*
============
SV_PushIter_Verify

sv_pushcache 2+.  The iterator's contract is that the candidates it yields are
exactly the ones a plain 1..num_edicts scan would reach: same set, same order,
and each carrying the edict number of the entity it is handed with.  Membership
alone is not enough --- SV_PushMove's elevator fix tests "e <= svs.maxclients",
so an edict number replaced by a position in the cache would change behaviour
while every entity still got visited.  This walks a shadow plain scan in step
with the iterator and reports the first divergence of any kind.

check == NULL means the iterator has finished; the shadow scan must be finished too.
Returns the new shadow position, or -1 to stop verifying this scan.
============
*/
static FUNC_NOINLINE int SV_PushIter_Verify (int shadow_pos, edict_t *check, int e)
{
	edict_t		*shadow = NULL;
	const char	*problem;
	int			next;

	for (next = shadow_pos + 1; next < qcvm->num_edicts; next++)
	{
		shadow = PUSH_EDICT(next);
		if (SV_IsPushCandidate (shadow))
			break;
	}
	if (next >= qcvm->num_edicts)
	{
		if (!check)
			return next;	//both finished together
		problem = "yielded an entity the plain scan had already passed";
	}
	else if (!check)
	{
		Con_Warning ("sv_pushcache: scan stopped, but edict %i (%s) was still pending\n",
					next, PR_GetString(shadow->v.classname));
		qcvm->pushcache_valid = false;
		return -1;
	}
	else if (shadow != check)
		problem = "wrong entity";
	else if (next != e)
		problem = "wrong edict number";
	else
		return next;		//matched

	Con_Warning ("sv_pushcache: %s: expected edict %i, got %i (%s)\n",
				problem, next, e, check ? PR_GetString(check->v.classname) : "?");
	qcvm->pushcache_valid = false;
	return -1;				//one report per scan
}

#define SV_PUSH_PREFETCH	8

//the fields SV_PushMove tests on every candidate
static FUNC_ALWAYSINLINE void SV_PushIter_Prefetch (const edict_t *check)
{
	Q_PREFETCH (&check->free);
	Q_PREFETCH (&check->v.absmin);
	Q_PREFETCH (&check->v.absmax);
	Q_PREFETCH (&check->v.groundentity);
	Q_PREFETCH (&check->v.flags);
}

static FUNC_ALWAYSINLINE qboolean SV_PushCache_EntryMayInteract (const pushcache_entry_t *c, int pusher_prog,
	float min0, float min1, float min2, float max0, float max1, float max2)
{
	return (c->groundentity == pusher_prog ||
		(c->absmin[0] < max0 && c->absmin[1] < max1 && c->absmin[2] < max2 &&
		 c->absmax[0] > min0 && c->absmax[1] > min1 && c->absmax[2] > min2));
}

/*
============
SV_PushIter_Next

Yields the same edicts, in the same order, as "for (e = 1; e < num_edicts; e++)".
Returns NULL when the scan is finished; *out_e receives the edict number.
============
*/
static FUNC_ALWAYSINLINE edict_t *SV_PushIter_Next (pushiter_t *it, int *out_e)
{
	edict_t	*check = NULL;

	if (it->uselist)
	{
		if (!qcvm->pushcache_valid)
		{	//a callback changed things: finish with a plain scan from the next edict
			it->uselist = false;
			it->cur = (edict_t *)(it->base + (size_t)it->e * it->size);
		}
		else if (!it->verifying && !it->torture)
		{
			// Fast L2-resident linear filter: skip candidates that neither ride
			// this pusher nor overlap its destination box without touching edict_t.
			const pushcache_entry_t *entries = it->entries;
			const int count = it->count;
			const int pusher_prog = it->pusher_prog;
			const float min0 = it->mins[0], min1 = it->mins[1], min2 = it->mins[2];
			const float max0 = it->maxs[0], max1 = it->maxs[1], max2 = it->maxs[2];
			int pos = it->listpos;

			while (pos < count)
			{
				const pushcache_entry_t *c = &entries[pos++];
				if (!SV_PushCache_EntryMayInteract (c, pusher_prog, min0, min1, min2, max0, max1, max2))
					continue;
				it->listpos = pos;
				it->e = c->e;
				*out_e = c->e;
				return (edict_t *)(it->base + (size_t)c->e * it->size);
			}
			it->listpos = pos;
			return NULL;
		}
		else if (it->listpos < it->count)
		{
			const pushcache_entry_t *c = &it->entries[it->listpos++];
			int want_ground;
			it->e = c->e;
			check = (edict_t *)(it->base + (size_t)c->e * it->size);
			want_ground = ((int)check->v.flags & FL_ONGROUND) ? check->v.groundentity : -1;
			if (it->verifying)
			{
				qboolean fast_keep = SV_PushCache_EntryMayInteract (c, it->pusher_prog,
					it->mins[0], it->mins[1], it->mins[2], it->maxs[0], it->maxs[1], it->maxs[2]);
				qboolean live_keep = (want_ground == it->pusher_prog ||
					(check->v.absmin[0] < it->maxs[0] && check->v.absmin[1] < it->maxs[1] && check->v.absmin[2] < it->maxs[2] &&
					 check->v.absmax[0] > it->mins[0] && check->v.absmax[1] > it->mins[1] && check->v.absmax[2] > it->mins[2]));
				if (c->groundentity != want_ground ||
					memcmp (c->absmin, check->v.absmin, sizeof(c->absmin)) ||
					memcmp (c->absmax, check->v.absmax, sizeof(c->absmax)))
				{
					Con_Warning ("sv_pushcache: stale cached geometry/ground on edict %i (%s)\n",
						c->e, PR_GetString (check->v.classname));
					qcvm->pushcache_valid = false;
				}
				else if (!fast_keep && live_keep)
				{
					Con_Warning ("sv_pushcache: fast filter falsely skipped edict %i (%s)\n",
						c->e, PR_GetString (check->v.classname));
					qcvm->pushcache_valid = false;
				}
			}
			if (it->listpos + SV_PUSH_PREFETCH < it->count)
				SV_PushIter_Prefetch ((const edict_t *)(it->base + (size_t)it->entries[it->listpos + SV_PUSH_PREFETCH].e * it->size));
		}
		//else: still valid, so num_edicts has not grown and the list covered everything
	}

	if (!check && !it->uselist)
	{
		//the vanilla loop re-reads num_edicts every iteration.  it only ever grows
		//(ED_Alloc), so refreshing the bound once the scan reaches it is exactly
		//equivalent and keeps the thread-local qcvm out of the inner loop.
		if (++it->e >= it->limit)
			it->limit = qcvm->num_edicts;
		if (it->e < it->limit)
		{
			it->cur = (edict_t *)((byte *)it->cur + it->size);
			check = it->cur;
		}
	}

	if (it->verifying && (!check || SV_IsPushCandidate (check)))
	{	//scalars only: taking &iter here would force the iterator state to memory
		//and cost the uncached path more than the whole cache saves.
		it->shadow = SV_PushIter_Verify (it->shadow, check, it->e);
		if (it->shadow < 0)
			it->verifying = false;
	}

	if (!check)
		return NULL;

	//sv_pushcache 3: drop the cache mid-scan so the fallback to the plain scan,
	//and its resume-from-the-next-edict-number arithmetic, are exercised constantly.
	if (it->torture && !(++it->yields & 7))
		qcvm->pushcache_valid = false;

	*out_e = it->e;
	return check;
}

/*
============
SV_PushMove
============
*/
/*
pusher rollback scratch: SV_PushMove and SV_PushMoveAngles call the blocked QC
function while their rollback records are live. that QC may precache or load
models (Hunk_Alloc), so the records must not sit on the hunk, or freeing them
back to a low mark would also discard the new map-lifetime data.
*/
static byte		*sv_pushscratch;
static size_t	sv_pushscratch_size;
static qboolean	sv_pushscratch_busy;

static void *SV_PushScratch_Acquire (size_t size)
{
	void *p;

	if (sv_pushscratch_busy)
	{	//nested push from QC: give it its own block
		p = malloc (size ? size : 1);
		if (!p)
			Sys_Error ("SV_PushScratch_Acquire: failed on %u bytes", (unsigned)size);
		return p;
	}
	if (size > sv_pushscratch_size)
	{
		p = realloc (sv_pushscratch, size);
		if (!p)
			Sys_Error ("SV_PushScratch_Acquire: failed on %u bytes", (unsigned)size);
		sv_pushscratch = (byte *) p;
		sv_pushscratch_size = size;
	}
	sv_pushscratch_busy = true;
	return sv_pushscratch;
}

/*
a Host_Error inside a blocked callback longjmps past the Release, leaving the
shared block marked busy (every later push would fall back to malloc). no push
is ever in progress when a top-level SV_Physics starts, for the server or the
client VM (QC cannot call SV_Physics), so it clears the flag there.
*/
static void SV_PushScratch_Reset (void)
{
	sv_pushscratch_busy = false;
}

static void SV_PushScratch_Release (void *p)
{
	if (p && p == (void *) sv_pushscratch)
		sv_pushscratch_busy = false;
	else
		free (p);
}

static qboolean SV_PushMoveAngles (edict_t *pusher, vec3_t move, const vec3_t amove)
{
	int			i, e;
	edict_t		*check, *block;
	pushiter_t	iter;
	vec3_t		mins, maxs;
	//float oldsolid;
	vec3_t		org, org2, move2, forward, right, up;
	struct {
		edict_t *ent;
		vec3_t origin;
		vec3_t angles;
	} *pushed, *pushed_p, *p;
	const int	pusher_prog = EDICT_TO_PROG(pusher);

	//using johnfitz's dynamic alloc strategy, consistent with SV_PushMove
	//sized for max_edicts: touch callbacks during the scan can spawn edicts, and the
	//iterator follows num_edicts as it grows, so the starting count is not a bound
	pushed_p = pushed = SV_PushScratch_Acquire (qcvm->max_edicts*sizeof(*pushed));

	// find the bounding box
	for (i=0 ; i<3 ; i++)
	{
		mins[i] = pusher->v.absmin[i] + move[i];
		maxs[i] = pusher->v.absmax[i] + move[i];
	}

// we need this for pushing things later
	VectorSubtract(vec3_origin, amove, org);
	AngleVectors (org, forward, right, up);

// save the pusher's original position
	pushed_p->ent = pusher;
	VectorCopy (pusher->v.origin, pushed_p->origin);
	VectorCopy (pusher->v.angles, pushed_p->angles);
	pushed_p++;

// move the pusher to it's final position
	VectorAdd (pusher->v.origin, move, pusher->v.origin);
	VectorAdd (pusher->v.angles, amove, pusher->v.angles);
	SV_LinkEdict (pusher, false);

// see if any solid entities are inside the final position
	SV_PushIter_Begin (&iter, mins, maxs, pusher_prog);
	while ((check = SV_PushIter_Next (&iter, &e)) != NULL)
	{
		if (check->v.movetype == MOVETYPE_PUSH
		|| check->v.movetype == MOVETYPE_NONE
		|| check->v.movetype == MOVETYPE_NOCLIP
		|| check->v.movetype == MOVETYPE_ANGLENOCLIP)
			continue;
		if (check->free)
			continue;
/*
		oldsolid = pusher->v->solid;
		pusher->v->solid = SOLID_NOT;
		block = World_TestEntityPosition (w, check);
		pusher->v->solid = oldsolid;
		if (block)
			continue;
*/
	// if the entity is standing on the pusher, it will definitely be moved
		if ( ! ( ((int)check->v.flags & FL_ONGROUND)
			&& check->v.groundentity == pusher_prog) )
		{
			// see if the ent needs to be tested
			if ( check->v.absmin[0] >= maxs[0]
			|| check->v.absmin[1] >= maxs[1]
			|| check->v.absmin[2] >= maxs[2]
			|| check->v.absmax[0] <= mins[0]
			|| check->v.absmax[1] <= mins[1]
			|| check->v.absmax[2] <= mins[2] )
				continue;


			// see if the ent's bbox is inside the pusher's final position
			if (!SV_TestEntityPosition (check))
				continue;
		}

		if ((pusher->v.movetype == MOVETYPE_PUSH) || (check->v.groundentity == pusher_prog))
		{
			// move this entity
			pushed_p->ent = check;
			VectorCopy (check->v.origin, pushed_p->origin);
			VectorCopy (check->v.angles, pushed_p->angles);
			pushed_p++;

			// try moving the contacted entity
			VectorAdd (check->v.origin, move, check->v.origin);
			VectorAdd (check->v.angles, amove, check->v.angles);

			// figure movement due to the pusher's amove
			VectorSubtract (check->v.origin, pusher->v.origin, org);
			org2[0] = DotProduct (org, forward);
			org2[1] = -DotProduct (org, right);
			org2[2] = DotProduct (org, up);
			VectorSubtract (org2, org, move2);
			VectorAdd (check->v.origin, move2, check->v.origin);

			if (check->v.movetype != MOVETYPE_WALK)
				check->v.flags = (int)check->v.flags & ~FL_ONGROUND;

			// may have pushed them off an edge
			if (check->v.groundentity != pusher_prog)
				check->v.groundentity = 0;
			SV_PushCache_RefreshEdict (check);

			block = SV_TestEntityPosition (check);
			if (!block)
			{	// pushed ok
				SV_LinkEdict (check, false);
				// impact?
				continue;
			}



			// if it is ok to leave in the old position, do it
			// this is only relevent for riding entities, not pushed
			// FIXME: this doesn't acount for rotation
			VectorCopy (pushed_p[-1].origin, check->v.origin);
			block = SV_TestEntityPosition (check);
			if (!block)
			{
				pushed_p--;
				continue;
			}

			//okay, that didn't work, try pushing the against stuff
			SV_PushEntity(check, move);
			block = SV_TestEntityPosition (check);
			if (!block)
				continue;

			VectorCopy(check->v.origin, move);
			for (i = 0; i < 8 && block; i++)
			{
				//precision errors can strike when you least expect it. lets try and reduce them.
				check->v.origin[0] = move[0] + ((i&1)?-1:1)/8.0;
				check->v.origin[1] = move[1] + ((i&2)?-1:1)/8.0;
				check->v.origin[2] = move[2] + ((i&4)?-1:1)/8.0;
				block = SV_TestEntityPosition (check);
			}
			if (!block)
			{
				SV_LinkEdict (check, false);
				continue;
			}
		}

		// if it is sitting on top. Do not block.
		if (check->v.mins[0] == check->v.maxs[0])
		{
			SV_LinkEdict (check, false);
			continue;
		}

		//some pushers are contents brushes, and are not solid. water cannot crush. the player just enters the water.
		//but, the player will be moved along with the water if possible.
		if (pusher->v.skin < 0)
			continue;

		if (check->v.solid == SOLID_NOT || check->v.solid == SOLID_TRIGGER || check->v.solid == SOLID_EXT_BSPTRIGGER)
		{	// corpse
			check->v.mins[0] = check->v.mins[1] = 0;
			VectorCopy (check->v.mins, check->v.maxs);
			SV_LinkEdict (check, false);
			continue;
		}

//		Con_Printf("Pusher hit %s\n", PR_GetString(w->progs, check->v->classname));
		if (pusher->v.blocked)
		{
			pr_global_struct->self = EDICT_TO_PROG(pusher);
			pr_global_struct->other = EDICT_TO_PROG(check);
			PR_ExecuteProgram (pusher->v.blocked);
		}

		// move back any entities we already moved
		// go backwards, so if the same entity was pushed
		// twice, it goes back to the original position
		for (p=pushed_p-1 ; p>=pushed ; p--)
		{
			VectorCopy (p->origin, p->ent->v.origin);
			VectorCopy (p->angles, p->ent->v.angles);
			p->ent->lastthink = 0;	// sv_smoothplatformlerps: the ride didn't happen
			SV_LinkEdict (p->ent, false);
		}
		SV_PushScratch_Release (pushed);
		return false;
	}

//FIXME: is there a better way to handle this?
	// see if anything we moved has touched a trigger
	for (p=pushed_p-1 ; p>=pushed ; p--)
		SV_LinkEdict (p->ent, true);

	SV_PushScratch_Release (pushed);
	return true;
}

static qboolean SV_PushMoveLinear (edict_t *pusher, vec3_t move, float movetime)
{
	int			i, e;
	edict_t		*check, *block;
	pushiter_t	iter;
	vec3_t		mins, maxs;
	vec3_t		entorig, pushorig;
	int			num_moved;
	edict_t		**moved_edict; //johnfitz -- dynamically allocate
	vec3_t		*moved_from; //johnfitz -- dynamically allocate
	float	solid_backup;
	const int	pusher_prog = EDICT_TO_PROG(pusher);

	for (i=0 ; i<3 ; i++)
	{
		mins[i] = pusher->v.absmin[i] + move[i];
		maxs[i] = pusher->v.absmax[i] + move[i];
	}

	VectorCopy (pusher->v.origin, pushorig);

// move the pusher to it's final position

	VectorAdd (pusher->v.origin, move, pusher->v.origin);
	pusher->v.ltime += movetime;
	SV_LinkEdict (pusher, false);

	//johnfitz -- dynamically allocate (off the hunk, see SV_PushScratch_Acquire)
	//max_edicts, not num_edicts: see SV_PushMoveAngles
	moved_edict = (edict_t **) SV_PushScratch_Acquire (qcvm->max_edicts*(sizeof(edict_t *) + sizeof(vec3_t)));
	moved_from = (vec3_t *) (moved_edict + qcvm->max_edicts);
	//johnfitz

// see if any solid entities are inside the final position
	num_moved = 0;
	SV_PushIter_Begin (&iter, mins, maxs, pusher_prog);
	while ((check = SV_PushIter_Next (&iter, &e)) != NULL)
	{
		qboolean riding;
		if (check->v.movetype == MOVETYPE_PUSH
		|| check->v.movetype == MOVETYPE_NONE
		|| check->v.movetype == MOVETYPE_NOCLIP)
			continue;
		if (check->free)
			continue;

	// if the entity is standing on the pusher, it will definately be moved
		if ( ! ( ((int)check->v.flags & FL_ONGROUND)
		&& check->v.groundentity == pusher_prog) )
		{
			if ( check->v.absmin[0] >= maxs[0]
			|| check->v.absmin[1] >= maxs[1]
			|| check->v.absmin[2] >= maxs[2]
			|| check->v.absmax[0] <= mins[0]
			|| check->v.absmax[1] <= mins[1]
			|| check->v.absmax[2] <= mins[2] )
				continue;

		// see if the ent's bbox is inside the pusher's final position
			if (pusher->v.skin < 0)
			{	//a more precise check...
				if (!SV_ClipMoveToEntity (pusher, check->v.origin, check->v.mins, check->v.maxs, check->v.origin, CONTENTMASK_ANYSOLID).startsolid)
					continue;
			}
			else
			{
				if (!SV_TestEntityPosition (check))
					continue;
			}

			riding = false;
		}
		else
			riding = true;

		// Let items fall when a pusher disappears (e.g. the shotgun in Gibtropolis).
		// Keep settled grenades grounded so the pusher doesn't retrigger their bounce sound.
		if (check->v.movetype != MOVETYPE_WALK &&
			!(riding && pr_checkextension.value &&
			  (check->v.movetype == MOVETYPE_BOUNCE ||
			   (check->v.movetype == MOVETYPE_EXT_BOUNCEMISSILE && qcvm->brokenbouncemissile))))
		{
			check->v.flags = (int)check->v.flags & ~FL_ONGROUND;
			SV_PushCache_RefreshEdict (check);
		}

		VectorCopy (check->v.origin, entorig);
		VectorCopy (check->v.origin, moved_from[num_moved]);
		moved_edict[num_moved] = check;
		num_moved++;

		//QIP fix for end.bsp
		solid_backup = pusher->v.solid;
		if ( solid_backup == SOLID_BSP		// everything that blocks: bsp models = map brushes = doors, plats, etc.
		  || solid_backup == SOLID_BBOX		// normally boxes
		  || solid_backup == SOLID_SLIDEBOX )	// normally monsters
		{
			// try moving the contacted entity
			pusher->v.solid = SOLID_NOT;
			SV_PushEntity (check, move);

			// if it is still inside the pusher, block
			if (pusher->v.skin < 0)
			{	//if it has forced contents then do things in a slightly different order, so water can push properly.
				block = SV_TestEntityPosition (check);
				pusher->v.solid = solid_backup;
			}
			else
			{
				pusher->v.solid = solid_backup;
				block = SV_TestEntityPosition (check);
			}
		}
		else
			block = NULL;

		if (block)
		{	// fail the move
			if (check->v.mins[0] == check->v.maxs[0])
				continue;
			if (check->v.solid == SOLID_NOT || check->v.solid == SOLID_TRIGGER || check->v.solid == SOLID_EXT_BSPTRIGGER)
			{	// corpse
				check->v.mins[0] = check->v.mins[1] = 0;
				VectorCopy (check->v.mins, check->v.maxs);
				continue;
			}

			// try moving the entity up a bit if it's blocked by the pusher while also standing on it
			if (riding && block == pusher &&
				(sv_gameplayfix_elevators.value >= 2.f ||
				(sv_gameplayfix_elevators.value && e <= svs.maxclients)))
			{
				check->v.origin[2] += DIST_EPSILON;
				if (!SV_TestEntityPosition (check))
				{
					SV_LinkEdict (check, false);
					continue;
				}
			}

			VectorCopy (entorig, check->v.origin);
			SV_LinkEdict (check, true);

			VectorCopy (pushorig, pusher->v.origin);
			SV_LinkEdict (pusher, false);
			pusher->v.ltime -= movetime;

			// if the pusher has a "blocked" function, call it
			// otherwise, just stay in place until the obstacle is gone
			if (pusher->v.blocked)
			{
				pr_global_struct->self = EDICT_TO_PROG(pusher);
				pr_global_struct->other = EDICT_TO_PROG(check);
				PR_ExecuteProgram (pusher->v.blocked);
			}

		// move back any entities we already moved
			for (i=0 ; i<num_moved ; i++)
			{
				VectorCopy (moved_from[i], moved_edict[i]->v.origin);
				moved_edict[i]->lastthink = 0;	// sv_smoothplatformlerps: the ride didn't happen
				SV_LinkEdict (moved_edict[i], false);
			}
			SV_PushScratch_Release (moved_edict); //johnfitz
			return false;
		}
	}

	SV_PushScratch_Release (moved_edict); //johnfitz
	return true;
}

qboolean SV_PushDisplacement (edict_t *pusher, vec3_t move, vec3_t amove)
{
	if (amove[0] || amove[1] || amove[2])
		return SV_PushMoveAngles(pusher, move, amove);
	return SV_PushMoveLinear(pusher, move, 0);
}

void SV_PushMove (edict_t *pusher, float movetime)
{
	vec3_t move;

	if ((pusher->v.avelocity[0] || pusher->v.avelocity[1] || pusher->v.avelocity[2]))
	{
		switch (qcvm->rotatingbmodelmode)
		{
		case ROTATINGBMODEL_ENGINE_PUSH:
			{	//spike -- added this block for proper rotations
				vec3_t amove;

				VectorScale (pusher->v.avelocity, movetime, amove);
				VectorScale (pusher->v.velocity, movetime, move);
				if (SV_PushMoveAngles (pusher, move, amove))
					pusher->v.ltime += movetime;
				return;
			}

		case ROTATINGBMODEL_EXTERNAL_ANGLES:
			//External QC or server state already supplied the angle; only refresh collision here.
			if (!pusher->v.velocity[0] && !pusher->v.velocity[1] && !pusher->v.velocity[2])
			{
				SV_LinkEdict (pusher, false);
				pusher->v.ltime += movetime;
				return;
			}
			break;

		case ROTATINGBMODEL_DISABLED:
		default:
			if (!qcvm->warned_rotatingbmodel)
			{
				Con_Warning("MOVETYPE_PUSH(\"%s\") has avelocity, but DP_SV_ROTATINGBMODEL is not enabled\n", PR_GetString(pusher->v.classname));
				qcvm->warned_rotatingbmodel = true;
			}
			break;
		}
	}

	if (!pusher->v.velocity[0] && !pusher->v.velocity[1] && !pusher->v.velocity[2])
	{
		pusher->v.ltime += movetime;
		return;
	}

	VectorScale(pusher->v.velocity, movetime, move);
	SV_PushMoveLinear(pusher, move, movetime);
}

/*
================
SV_Physics_Pusher

================
*/
void SV_Physics_Pusher (edict_t *ent)
{
	float	thinktime;
	float	oldltime;
	float	movetime;

	oldltime = ent->v.ltime;

	thinktime = ent->v.nextthink;
	if (thinktime < ent->v.ltime + qcvm->frametime)
	{
		movetime = thinktime - ent->v.ltime;
		if (movetime < 0)
			movetime = 0;
	}
	else
		movetime = qcvm->frametime;

	if (movetime)
	{
		SV_PushMove (ent, movetime);	// advances ent->v.ltime if not blocked
	}

	if (thinktime > oldltime && thinktime <= ent->v.ltime)
	{
		ent->v.nextthink = 0;
		pr_global_struct->time = qcvm->time;
		pr_global_struct->self = EDICT_TO_PROG(ent);
		pr_global_struct->other = EDICT_TO_PROG(qcvm->edicts);
		PR_ExecuteProgram (ent->v.think);
		if (ent->free)
			return;
	}

}


/*
===============================================================================

CLIENT MOVEMENT

===============================================================================
*/

/*
=============
SV_CheckStuck

This is a big hack to try and fix the rare case of getting stuck in the world
clipping hull.
=============
*/
void SV_CheckStuck (edict_t *ent)
{
	static const float	nudge[] = {DIST_EPSILON, 0.125f, 0.5f, 1.0f};
	int		i, j;
	int		z;
	vec3_t	org;

	if (!SV_TestEntityPosition(ent))
	{
		VectorCopy (ent->v.origin, ent->v.oldorigin);
		return;
	}

	VectorCopy (ent->v.origin, org);
	VectorCopy (ent->v.oldorigin, ent->v.origin);
	if (!SV_TestEntityPosition(ent))
	{
		Con_DPrintf ("Unstuck.\n");
		SV_LinkEdict (ent, true);
		return;
	}

	for (z=0 ; z< 18 ; z++)
		for (i=-1 ; i <= 1 ; i++)
			for (j=-1 ; j <= 1 ; j++)
			{
				ent->v.origin[0] = org[0] + i;
				ent->v.origin[1] = org[1] + j;
				ent->v.origin[2] = org[2] + z;
				if (!SV_TestEntityPosition(ent))
				{
					Con_DPrintf ("Unstuck.\n");
					SV_LinkEdict (ent, true);
					return;
				}
			}

	// a door ends its move where its QC puts it, a fraction of a unit past where
	// it pushed the player to. Any side may be the way out, down for a door that
	// came from above (QRustyQuake 84abb91)
	for (i=0 ; i < (int)Q_COUNTOF(nudge) * 6 ; i++)
	{
		VectorCopy (org, ent->v.origin);
		ent->v.origin[(i % 6) / 2] += (i & 1) ? -nudge[i / 6] : nudge[i / 6];
		if (!SV_TestEntityPosition(ent))
		{
			Con_DPrintf ("Unstuck.\n");
			SV_LinkEdict (ent, true);
			return;
		}
	}

	VectorCopy (org, ent->v.origin);
	Con_DPrintf ("player is stuck.\n");
}


/*
=============
SV_CheckWater
=============
*/
// water, slime, lava and sky, but not ladders or other contents a submodel's skin can give
static qboolean SV_ContentsIsFluid (int cont)
{
	return cont <= CONTENTS_WATER && cont >= CONTENTS_SKY;
}

static void SV_UpdateWaterLevel (edict_t *ent)
{
	vec3_t	point;
	int		cont;

	point[0] = ent->v.origin[0];
	point[1] = ent->v.origin[1];
	point[2] = ent->v.origin[2] + ent->v.mins[2] + 1;

	ent->v.waterlevel = 0;
	ent->v.watertype = CONTENTS_EMPTY;
	//Spike -- FTE_ENT_SKIN_CONTENTS -- check submodels too, because we can.
	cont = SV_PointContentsAllBsps (point, ent);
	if (SV_ContentsIsFluid (cont))
	{
		ent->v.watertype = cont;
		ent->v.waterlevel = 1;
		point[2] = ent->v.origin[2] + (ent->v.mins[2] + ent->v.maxs[2])*0.5;
		cont = SV_PointContentsAllBsps (point, ent);
		if (SV_ContentsIsFluid (cont))
		{
			ent->v.waterlevel = 2;
			point[2] = ent->v.origin[2] + ent->v.view_ofs[2];
			cont = SV_PointContentsAllBsps (point, ent);
			if (SV_ContentsIsFluid (cont))
				ent->v.waterlevel = 3;
		}
	}
}

qboolean SV_CheckWater (edict_t *ent)
{
	trace_t tr;

	//Spike -- FTE_ENT_SKIN_CONTENTS -- check if we're on a ladder, and if so fire a trace forwards to ensure its a valid ladder instead of a random volume
	tr = SV_Move(ent->v.origin, ent->v.mins, ent->v.maxs, ent->v.origin, MOVE_HITALLCONTENTS, ent);
	if (tr.contents == CONTENTS_LADDER)
	{
		vec3_t flatforward, point;
		flatforward[0] = cos((M_PI/180)*ent->v.angles[1]);
		flatforward[1] = sin((M_PI/180)*ent->v.angles[1]);
		flatforward[2] = 0;
		VectorMA (ent->v.origin, 24, flatforward, point);

		tr = SV_Move(ent->v.origin, ent->v.mins, ent->v.maxs, point, 0, ent);
		ent->onladder = tr.fraction < 1;
	}
	else
		ent->onladder = false;

	SV_UpdateWaterLevel (ent);
	return ent->v.waterlevel > 1;
}

/*
============
SV_WallFriction

============
*/
void SV_WallFriction (edict_t *ent, trace_t *trace)
{
	vec3_t		forward, right, up;
	float		d, i;
	vec3_t		into, side;

	AngleVectors (ent->v.v_angle, forward, right, up);
	d = DotProduct (trace->plane.normal, forward);

	d += 0.5;
	if (d >= 0)
		return;

// cut the tangential velocity
	i = DotProduct (trace->plane.normal, ent->v.velocity);
	VectorScale (trace->plane.normal, i, into);
	VectorSubtract (ent->v.velocity, into, side);

	ent->v.velocity[0] = side[0] * (1 + d);
	ent->v.velocity[1] = side[1] * (1 + d);
}

/*
=====================
SV_TryUnstick

Player has come to a dead stop, possibly due to the problem with limited
float precision at some angle joins in the BSP hull.

Try fixing by pushing one pixel in each direction.

This is a hack, but in the interest of good gameplay...
======================
*/
int SV_TryUnstick (edict_t *ent, vec3_t oldvel)
{
	int		i;
	vec3_t	oldorg;
	vec3_t	dir;
	int		clip;
	trace_t	steptrace;

	VectorCopy (ent->v.origin, oldorg);
	VectorCopy (vec3_origin, dir);

	for (i=0 ; i<8 ; i++)
	{
// try pushing a little in an axial direction
		switch (i)
		{
			case 0:	dir[0] = 2; dir[1] = 0; break;
			case 1:	dir[0] = 0; dir[1] = 2; break;
			case 2:	dir[0] = -2; dir[1] = 0; break;
			case 3:	dir[0] = 0; dir[1] = -2; break;
			case 4:	dir[0] = 2; dir[1] = 2; break;
			case 5:	dir[0] = -2; dir[1] = 2; break;
			case 6:	dir[0] = 2; dir[1] = -2; break;
			case 7:	dir[0] = -2; dir[1] = -2; break;
		}

		SV_PushEntity (ent, dir);

// retry the original move
		ent->v.velocity[0] = oldvel[0];
		ent->v. velocity[1] = oldvel[1];
		ent->v. velocity[2] = 0;
		clip = SV_FlyMove (ent, 0.1, &steptrace);

		if ( fabs(oldorg[1] - ent->v.origin[1]) > 4
			|| fabs(oldorg[0] - ent->v.origin[0]) > 4 )
		{
		//	Con_DPrintf ("unstuck!\n");
			return clip;
		}

// go back to the original pos and try again
		VectorCopy (oldorg, ent->v.origin);
	}

	VectorCopy (vec3_origin, ent->v.velocity);
	return 7;		// still not moving
}

/*
=====================
SV_WalkMove

Only used by players
======================
*/
#define	STEPSIZE	18
void SV_WalkMove (edict_t *ent)
{
	vec3_t		upmove, downmove;
	vec3_t		oldorg, oldvel;
	vec3_t		nosteporg, nostepvel;
	int			clip;
	int			oldonground;
	trace_t		steptrace, downtrace;

//
// do a regular slide move unless it looks like you ran into a step
//
	oldonground = (int)ent->v.flags & FL_ONGROUND;
	ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
	SV_PushCache_RefreshEdict (ent);

	VectorCopy (ent->v.origin, oldorg);
	VectorCopy (ent->v.velocity, oldvel);

	// SV_FlyMove only fills this in when it hits a wall, but can report a block
	// without one (stuck in a solid, wedged between slopes). A zero normal means
	// no friction in SV_WallFriction. (QRustyQuake 48d392d)
	memset (&steptrace, 0, sizeof(steptrace));
	clip = SV_FlyMove (ent, qcvm->frametime, &steptrace);

	if ( !(clip & 2) )
		return;		// move didn't block on a step

	if (!oldonground && ent->v.waterlevel == 0)
		return;		// don't stair up while jumping

	if (ent->v.movetype != MOVETYPE_WALK)
		return;		// gibbed by a trigger

	if (sv_nostep.value)
		return;

	if ( (int)ent->v.flags & FL_WATERJUMP )
		return;

	VectorCopy (ent->v.origin, nosteporg);
	VectorCopy (ent->v.velocity, nostepvel);

//
// try moving up and forward to go up a step
//
	VectorCopy (oldorg, ent->v.origin);	// back to start pos

	VectorCopy (vec3_origin, upmove);
	VectorCopy (vec3_origin, downmove);
	upmove[2] = STEPSIZE;
	downmove[2] = -STEPSIZE + oldvel[2]*qcvm->frametime;

// move up
	SV_PushEntity (ent, upmove);	// FIXME: don't link?

// move forward
	ent->v.velocity[0] = oldvel[0];
	ent->v. velocity[1] = oldvel[1];
	ent->v. velocity[2] = 0;
	clip = SV_FlyMove (ent, qcvm->frametime, &steptrace);

// Keep the vanilla unstick nudge in classic mode. In extended physics it can
// push the player into a narrow gap at the E3M2 pillar.
	if (clip && !pr_checkextension.value)
	{
		if ( fabs(oldorg[1] - ent->v.origin[1]) < 0.03125
		&& fabs(oldorg[0] - ent->v.origin[0]) < 0.03125 )
		{	// stepping up didn't make any progress
			clip = SV_TryUnstick (ent, oldvel);
		}
	}

// extra friction based on view angle
	if ( clip & 2 )
		SV_WallFriction (ent, &steptrace);

// move down
	downtrace = SV_PushEntity (ent, downmove);	// FIXME: don't link?

	if (downtrace.plane.normal[2] > 0.7)
	{
		if (ent->v.solid == SOLID_BSP)
		{
			ent->v.flags =	(int)ent->v.flags | FL_ONGROUND;
			ent->v.groundentity = EDICT_TO_PROG(downtrace.ent);
			SV_PushCache_RefreshEdict (ent);
		}
	}
	else
	{
// if the push down didn't end up on good ground, use the move without
// the step up.  This happens near wall / slope combinations, and can
// cause the player to hop up higher on a slope too steep to climb
		VectorCopy (nosteporg, ent->v.origin);
		VectorCopy (nostepvel, ent->v.velocity);
	}
}


void SV_RunPlayerPostThink (client_t *client)
{
	edict_t *ent = client->edict;
	qboolean wasunderwater;

	// A dead or flying client can still have last frame's QuakeC waterlevel.
	// Sample BSP contents again so PostThink can renew or clear its override.
	// This also refreshes watertype before PlayerPostThink reads it.
	if (client->forceunderwater && ent->v.movetype != MOVETYPE_WALK && ent->v.waterlevel >= 3)
		SV_UpdateWaterLevel (ent);
	wasunderwater = ent->v.waterlevel >= 3;

	pr_global_struct->self = EDICT_TO_PROG(ent);
	PR_ExecuteProgram (pr_global_struct->PlayerPostThink);

	// Alkaline's liquid brushes can set waterlevel in PlayerPostThink.
	client->forceunderwater = !wasunderwater && ent->v.waterlevel >= 3;
}

/*
================
SV_Physics_Client

Player character actions
================
*/
void SV_Physics_Client (edict_t	*ent, int num)
{
	eval_t *val;

	if ( ! svs.clients[num-1].active )
		return;		// unconnected slot

	SV_CheckResurrectInvuln (&svs.clients[num-1], ent);

	if (svs.clients[num-1].usingpmove)
		return;	//we're doing independant player physics with this mod, so clientside prediction can do its thing.
	if (!svs.clients[num-1].knowntoqc && sv_gameplayfix_spawnbeforethinks.value)
		return;	//don't spam prethinks before we called putclientinserver.

//
// call standard client pre-think
//
	pr_global_struct->time = qcvm->time;
	pr_global_struct->self = EDICT_TO_PROG(ent);
	PR_ExecuteProgram (pr_global_struct->PlayerPreThink);

	if (svs.clients[num-1].powerup_warn_flags & PWARN_GIVE) // woods #resurrect #give+
	{
		SV_CheckPowerupWarn (ent);
		svs.clients[num-1].powerup_warn_flags &= ~PWARN_GIVE;   /* one-shot */
	}

//
// do a move
//
	SV_CheckVelocity (ent);

//
// decide which move function to call
//
	if ((val = GetEdictFieldValue(ent, qcvm->extfields.customphysics)) && val->function)
	{
		pr_global_struct->time = qcvm->time;
		pr_global_struct->self = EDICT_TO_PROG(ent);
		PR_ExecuteProgram (val->function);
	}
	else switch ((int)ent->v.movetype)
	{
	case MOVETYPE_NONE:
		if (!SV_RunThink (ent))
			return;
		break;

	case MOVETYPE_WALK:
		if (!SV_RunThink (ent))
			return;
		if (!SV_CheckWater (ent) && ! ((int)ent->v.flags & FL_WATERJUMP) )
			if (!ent->onladder)
				SV_AddGravity (ent);
		SV_CheckStuck (ent);
		SV_WalkMove (ent);
		break;

	case MOVETYPE_TOSS:
	case MOVETYPE_BOUNCE:
	case MOVETYPE_EXT_BOUNCEMISSILE:
		SV_Physics_Toss (ent);
		break;

	case MOVETYPE_FLY:
		if (!SV_RunThink (ent))
			return;
		SV_FlyMove (ent, qcvm->frametime, NULL);
		break;

	case MOVETYPE_NOCLIP:
		if (!SV_RunThink (ent))
			return;
		VectorMA (ent->v.origin, qcvm->frametime, ent->v.velocity, ent->v.origin);
		if (!SV_TestEntityPosition (ent)) // woods #noclipunstick (vk) -- remember the last free spot
			VectorCopy (ent->v.origin, ent->v.oldorigin);
		break;

	default:
		Host_EndGame ("SV_Physics_client: bad movetype %i", (int)ent->v.movetype);
	}

//
// call standard player post-think
//
	SV_LinkEdict (ent, true);

	pr_global_struct->time = qcvm->time;
	SV_RunPlayerPostThink (&svs.clients[num-1]);

	Host_GiveInfiniteAmmoRefill (&svs.clients[num-1], ent);
}

//============================================================================

/*
=============
SV_Physics_None

Non moving objects can only think
=============
*/
void SV_Physics_None (edict_t *ent)
{
// regular thinking
	SV_RunThink (ent);
}

/*
=============
SV_Physics_Noclip

A moving object that doesn't obey physics
=============
*/
void SV_Physics_Noclip (edict_t *ent)
{
// regular thinking
	if (!SV_RunThink (ent))
		return;

	VectorMA (ent->v.angles, qcvm->frametime, ent->v.avelocity, ent->v.angles);
	VectorMA (ent->v.origin, qcvm->frametime, ent->v.velocity, ent->v.origin);

	SV_LinkEdict (ent, false);
}

/*
==============================================================================

TOSS / BOUNCE

==============================================================================
*/

/*
=============
SV_CheckWaterTransition

=============
*/
void SV_CheckWaterTransition (edict_t *ent)
{
	int		cont;
	const eval_t *event;
	qcvm_t	*vm;
	const qmodel_t *wm;

	if (ent->free)
		return;
	vm = qcvm;
	wm = vm->worldmodel;
	if (ent->water_model == wm && ent->water_modgen == mod_generation &&
		ent->water_origin[0] == ent->v.origin[0] &&
		ent->water_origin[1] == ent->v.origin[1] &&
		ent->water_origin[2] == ent->v.origin[2])
	{
		cont = ent->water_cont;
	}
	else
	{
		cont = SV_PointContents (ent->v.origin);
		ent->water_model = wm;
		ent->water_modgen = mod_generation;
		ent->water_cont = cont;
		VectorCopy (ent->v.origin, ent->water_origin);
	}

	if (!ent->v.watertype)
	{	// just spawned here
		ent->v.watertype = cont;
		ent->v.waterlevel = 1;
		return;
	}

	event = (vm->extfields.contentstransition >= 0) ? GetEdictFieldValue(ent, vm->extfields.contentstransition) : NULL;
	if (event && event->function)
	{
		int newcontents = (cont == CONTENTS_WATER || cont == CONTENTS_SLIME || cont == CONTENTS_LAVA) ? cont : CONTENTS_EMPTY;
		if (ent->v.watertype != newcontents)
		{
			int savedself = pr_global_struct->self, savedother = pr_global_struct->other;
			float savedtime = pr_global_struct->time;
			pr_global_struct->self = EDICT_TO_PROG(ent);
			pr_global_struct->time = qcvm->time;
			G_FLOAT(OFS_PARM0) = ent->v.watertype;
			G_FLOAT(OFS_PARM1) = newcontents;
			PR_ExecuteProgram(event->function);
			pr_global_struct->self = savedself;
			pr_global_struct->other = savedother;
			pr_global_struct->time = savedtime;
			if (!ent->free)
			{
				ent->v.watertype = newcontents;
				ent->v.waterlevel = 1;
			}
			return;
		}
	}

	if (cont <= CONTENTS_WATER)
	{
		if (ent->v.watertype == CONTENTS_EMPTY && *sv_sound_watersplash.string)
		{	// just crossed into water
			World_StartSound (ent, NULL, 0, sv_sound_watersplash.string, 255, 1);
		}
		ent->v.watertype = cont;
		ent->v.waterlevel = 1;
	}
	else
	{
		if (ent->v.watertype != CONTENTS_EMPTY && *sv_sound_watersplash.string)
		{	// just crossed into water
			World_StartSound (ent, NULL, 0, sv_sound_watersplash.string, 255, 1);
		}
		ent->v.watertype = CONTENTS_EMPTY;
		ent->v.waterlevel = cont;
	}
}

/*
=============
SV_Physics_Toss

Toss, bounce, and fly movement.  When onground, do nothing.
=============
*/
void SV_Physics_Toss (edict_t *ent)
{
	trace_t	trace;
	vec3_t	move;
	float	backoff;
	int movetype;

	// regular thinking
	if (!SV_RunThink (ent))
		return;

// if onground, return without moving
	if ( ((int)ent->v.flags & FL_ONGROUND) )
		return;

	SV_CheckVelocity (ent);

// add gravity
	movetype = ent->v.movetype; if (movetype == MOVETYPE_EXT_BOUNCEMISSILE && qcvm->brokenbouncemissile) movetype = MOVETYPE_BOUNCE;
	if (movetype != MOVETYPE_FLY
	&& movetype != MOVETYPE_FLYMISSILE
	&& movetype != MOVETYPE_EXT_BOUNCEMISSILE)
		SV_AddGravity (ent);

// move angles
	VectorMA (ent->v.angles, qcvm->frametime, ent->v.avelocity, ent->v.angles);

// move origin
	VectorScale (ent->v.velocity, qcvm->frametime, move);
	trace = SV_PushEntity (ent, move);
	if (trace.fraction == 1)
		return;
	if (ent->free)
		return;

	movetype = ent->v.movetype; if (movetype == MOVETYPE_EXT_BOUNCEMISSILE && qcvm->brokenbouncemissile) movetype = MOVETYPE_BOUNCE;
	if (movetype == MOVETYPE_BOUNCE)
		backoff = 1.5;
	else if (movetype == MOVETYPE_EXT_BOUNCEMISSILE)
		backoff = 2;	//bouncemissile.
	else
		backoff = 1;

	ClipVelocity (ent->v.velocity, trace.plane.normal, ent->v.velocity, backoff);

// stop if on ground
	if (trace.plane.normal[2] > 0.7 && movetype != MOVETYPE_EXT_BOUNCEMISSILE)
	{
		if (movetype != MOVETYPE_BOUNCE || (sv_gameplayfix_bouncedownslopes.value?DotProduct(trace.plane.normal, ent->v.velocity):ent->v.velocity[2]) < 60)
		{
			ent->v.flags = (int)ent->v.flags | FL_ONGROUND;
			ent->v.groundentity = EDICT_TO_PROG(trace.ent);
			SV_PushCache_RefreshEdict (ent);
			VectorCopy (vec3_origin, ent->v.velocity);
			VectorCopy (vec3_origin, ent->v.avelocity);
		}
	}

// check for in water
	SV_CheckWaterTransition (ent);
}






/*
=============
SV_Physics_Follow

Entities that are "stuck" to another entity
=============
*/
static void SV_Physics_Follow (edict_t *ent)
{
	vec3_t vf, vr, vu, angles, v;
	edict_t *e;

	// regular thinking
	if (!SV_RunThink (ent))
		return;

	// LordHavoc: implemented rotation on MOVETYPE_FOLLOW objects
	e = PROG_TO_EDICT(ent->v.aiment);
	if (e->v.angles[0] == ent->v.punchangle[0] && e->v.angles[1] == ent->v.punchangle[1] && e->v.angles[2] == ent->v.punchangle[2])
	{
		// quick case for no rotation
		VectorAdd(e->v.origin, ent->v.view_ofs, ent->v.origin);
	}
	else
	{
		angles[0] = -ent->v.punchangle[0];
		angles[1] =  ent->v.punchangle[1];
		angles[2] =  ent->v.punchangle[2];
		AngleVectors (angles, vf, vr, vu);
		v[0] = ent->v.view_ofs[0] * vf[0] + ent->v.view_ofs[1] * vr[0] + ent->v.view_ofs[2] * vu[0];
		v[1] = ent->v.view_ofs[0] * vf[1] + ent->v.view_ofs[1] * vr[1] + ent->v.view_ofs[2] * vu[1];
		v[2] = ent->v.view_ofs[0] * vf[2] + ent->v.view_ofs[1] * vr[2] + ent->v.view_ofs[2] * vu[2];
		angles[0] = -e->v.angles[0];
		angles[1] =  e->v.angles[1];
		angles[2] =  e->v.angles[2];
		AngleVectors (angles, vf, vr, vu);
		ent->v.origin[0] = v[0] * vf[0] + v[1] * vf[1] + v[2] * vf[2] + e->v.origin[0];
		ent->v.origin[1] = v[0] * vr[0] + v[1] * vr[1] + v[2] * vr[2] + e->v.origin[1];
		ent->v.origin[2] = v[0] * vu[0] + v[1] * vu[1] + v[2] * vu[2] + e->v.origin[2];
	}
	VectorAdd (e->v.angles, ent->v.v_angle, ent->v.angles);
	SV_LinkEdict (ent, true);
}

/*
===============================================================================

STEPPING MOVEMENT

===============================================================================
*/

/*
=============
SV_Physics_Step

Monsters freefall when they don't have a ground entity, otherwise
all movement is done with discrete steps.

This is also used for objects that have become still on the ground, but
will fall if the floor is pulled out from under them.
=============
*/
void SV_Physics_Step (edict_t *ent)
{
	qboolean	hitsound;

// freefall if not onground
	if ( ! ((int)ent->v.flags & (FL_ONGROUND | FL_FLY | FL_SWIM) ) )
	{
		if (ent->v.velocity[2] < sv_gravity.value*-0.1)
			hitsound = true;
		else
			hitsound = false;

		SV_AddGravity (ent);
		SV_CheckVelocity (ent);
		SV_FlyMove (ent, qcvm->frametime, NULL);
		SV_LinkEdict (ent, true);

		if ( (int)ent->v.flags & FL_ONGROUND )	// just hit ground
		{
			if (hitsound && *sv_sound_land.string)
				World_StartSound (ent, NULL, 0, sv_sound_land.string, 255, 1);
		}
		else
			ent->lastthink = 0;	// really airborne, not just unflagged by a pusher: drop the platform prediction
	}

// regular thinking
	SV_RunThink (ent);

	SV_CheckWaterTransition (ent);
}


//============================================================================

static void SV_MoveChain (edict_t *parent, int link, const vec3_t oldorigin, const vec3_t oldangles)
{
	int visited[16], count, i;
	int savedself = pr_global_struct->self, savedother = pr_global_struct->other;
	float savedtime = pr_global_struct->time;
	vec3_t move, turn;
	qboolean moved;

	VectorSubtract(parent->v.origin, oldorigin, move);
	VectorSubtract(parent->v.angles, oldangles, turn);
	moved = !VectorCompare(move, vec3_origin);
	if (!moved && VectorCompare(turn, vec3_origin))
		return;

	for (count = 0; count < (int)countof(visited); count++)
	{
		edict_t *child;
		const eval_t *field;

		if (link <= 0 || link % qcvm->edict_size || link / qcvm->edict_size >= qcvm->num_edicts)
			break;
		child = PROG_TO_EDICT(link);
		if (child == parent || child->free)
			break;
		for (i = 0; i < count && visited[i] != link; i++)
			;
		if (i < count)
			break;
		visited[count] = link;

		if (((int)child->v.flags & FL_MOVECHAIN_ANGLE) && !VectorCompare(turn, vec3_origin))
		{
			VectorAdd(child->v.angles, turn, child->v.angles);
			if (!moved)
				SV_LinkEdict(child, false);
		}
		if (moved)
		{
			VectorAdd(child->v.origin, move, child->v.origin);
			SV_LinkEdict(child, false);
			field = GetEdictFieldValue(child, qcvm->extfields.chainmoved);
			if (field && field->function)
			{
				pr_global_struct->self = link;
				pr_global_struct->other = EDICT_TO_PROG(parent);
				pr_global_struct->time = qcvm->time;
				PR_ExecuteProgram(field->function);
			}
		}
		if (child->free || parent->free)
			break;
		link = GetEdictFieldValue(child, qcvm->extfields.movechain)->edict;
	}
	pr_global_struct->self = savedself;
	pr_global_struct->other = savedother;
	pr_global_struct->time = savedtime;
}

/*
================
SV_Physics

================
*/
void SV_Physics (double frametime)
{
	int	i;
	int	fixed_entity_cap;
	const int *entity_cap = &fixed_entity_cap;
	edict_t	*ent;
	eval_t *val;

	int physics_mode;

	SV_PushScratch_Reset ();
	if (qcvm->extglobals.physics_mode)
		physics_mode = *qcvm->extglobals.physics_mode;
	else
		physics_mode = (qcvm==&cl.qcvm)?0:2;	//csqc doesn't run thinks by default. it was meant to simplify implementations, but we just force fields to match ssqc so its not that large a burden.

	if (frametime < 0)
		frametime = 0;	//no, just no. stoopid float precision.
	pr_global_struct->time = qcvm->time;
	pr_global_struct->frametime = qcvm->frametime = frametime;

	//console commands, savegame loads and map spawn all run between server frames
	//and can assign movetype directly, so never trust a cache built before now.
	qcvm->pushcache_valid = false;

	// Full CSQC still gets StartFrame when its entity physics is disabled.
	if (pr_global_struct->StartFrame &&
		(qcvm == &cl.qcvm ? !qcvm->nogameaccess && cls.signon == SIGNONS
		                  : physics_mode != 0 && physics_mode != 1))
	{
		pr_global_struct->self = EDICT_TO_PROG(qcvm->edicts);
		pr_global_struct->other = EDICT_TO_PROG(qcvm->edicts);
		pr_global_struct->time = qcvm->time;
		PR_ExecuteProgram (pr_global_struct->StartFrame);
	}

	if (!physics_mode)
	{
		qcvm->time += frametime;
		return;
	}
	else if (physics_mode==1)
	{	//for dp compat. note that this violates MOVETYPE_PUSH.
		for (i=0, ent = qcvm->edicts; i<qcvm->num_edicts ; i++, ent = NEXT_EDICT(ent))
		{
			if (ent->free)
				continue;
			SV_RunThink(ent);
		}
		qcvm->time += frametime;
		return;
	}
//	else if (physics_mode==2) standard quake physics

//
// treat each object in turn
//
	ent = qcvm->edicts;
	fixed_entity_cap = qcvm->num_edicts;

	if (qcvm == &sv.qcvm)
	{
		if (sv_freezenonclients.value)
			fixed_entity_cap = svs.maxclients + 1; // Only run physics on clients and the world
		else if (sv_gameplayfix_sameframeedicts.value)
			entity_cap = &qcvm->num_edicts;
	}

	{
		qcvm_t *const vm = qcvm;
		globalvars_t *const globals = (globalvars_t *)vm->globals;
		const size_t edict_size = (size_t)vm->edict_size;
		const int fld_movechain = vm->extfields.movechain;
		const int fld_customphysics = vm->extfields.customphysics;
		const int maxclients = (vm == &sv.qcvm) ? svs.maxclients : 0;
		const double vm_time = vm->time;
		const double think_limit = vm_time + vm->frametime;

	for (i=0 ; i<*entity_cap ; i++, ent = (edict_t *)((byte *)ent + edict_size))
	{
		vec3_t oldorigin, oldangles;
		int movechain = 0;
		if (ent->free)
			continue;

		if (globals->force_retouch)
		{
			SV_LinkEdict (ent, true);	// force retouch even for stationary
		}

		if (fld_movechain >= 0)
		{
			val = GetEdictFieldValue(ent, fld_movechain);
			movechain = val ? val->edict : 0;
			if (movechain)
			{
				VectorCopy(ent->v.origin, oldorigin);
				VectorCopy(ent->v.angles, oldangles);
			}
		}

		if (i > 0 && i <= maxclients)
			SV_Physics_Client (ent, i);
		else if (fld_customphysics >= 0 && (val = GetEdictFieldValue(ent, fld_customphysics)) && val->function)
		{
			globals->time = vm_time;
			globals->self = EDICT_TO_PROG(ent);
			PR_ExecuteProgram (val->function);
		}
		else if (ent->v.movetype == MOVETYPE_NONE)
		{
			float thinktime = ent->v.nextthink;
			if (thinktime > 0 && thinktime <= think_limit)
				SV_RunThink (ent);
		}
		else if (ent->v.movetype == MOVETYPE_PUSH)
			SV_Physics_Pusher (ent);
		else if (ent->v.movetype == MOVETYPE_NOCLIP)
			SV_Physics_Noclip (ent);
		else if (ent->v.movetype == MOVETYPE_STEP)
			SV_Physics_Step (ent);
		else if (ent->v.movetype == MOVETYPE_TOSS
		|| ent->v.movetype == MOVETYPE_EXT_BOUNCEMISSILE
		|| ent->v.movetype == MOVETYPE_BOUNCE
		|| ent->v.movetype == MOVETYPE_FLY
		|| ent->v.movetype == MOVETYPE_FLYMISSILE)
			SV_Physics_Toss (ent);
		else if (ent->v.movetype == MOVETYPE_EXT_FOLLOW)
			SV_Physics_Follow (ent);
		else if (ent->v.movetype == MOVETYPE_WALK)
		{
			if (SV_RunThink (ent))
			{
				if (!SV_CheckWater (ent) && ! ((int)ent->v.flags & FL_WATERJUMP) )
					SV_AddGravity (ent);
				SV_CheckStuck (ent);
				SV_WalkMove (ent);
			}
		}
		else
			Host_EndGame ("SV_Physics: bad movetype %i", (int)ent->v.movetype);

		if (movechain && !ent->free)
			SV_MoveChain(ent, movechain, oldorigin, oldangles);

	//johnfitz -- PROTOCOL_FITZQUAKE
	//capture interval to nextthink here and send it to client for better
	//lerp timing, but only if interval is not 0.1 (which client assumes)
		ent->sendinterval = false;
		if (!ent->free && ent->v.nextthink > vm_time && (ent->v.movetype == MOVETYPE_STEP || ent->v.movetype == MOVETYPE_WALK || ent->v.frame != ent->oldframe))
		{
			int j = Q_rint((ent->v.nextthink - ent->oldthinktime) * 255);
			if (j >= 0 && j < 256 && j != 25 && j != 26) //25 and 26 are close enough to 0.1 to not send
				ent->sendinterval = true;
		}
	//johnfitz
	}
	}

	if (pr_global_struct->force_retouch)
		pr_global_struct->force_retouch--;


	if (qcvm->extfuncs.EndFrame)
	{
		pr_global_struct->self = EDICT_TO_PROG(qcvm->edicts);
		pr_global_struct->other = EDICT_TO_PROG(qcvm->edicts);
		pr_global_struct->time = qcvm->time;
		PR_ExecuteProgram (qcvm->extfuncs.EndFrame);
	}

	if (!(sv_freezenonclients.value && qcvm == &sv.qcvm))	//FIXME: this breaks input_timelength
	  qcvm->time += frametime;
}
