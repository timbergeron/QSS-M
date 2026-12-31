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
// world.c -- world query functions

#include "quakedef.h"

// QSS's finer area-node split (depth 9, stops under 500 units) is faster on huge maps,
// but it links large pushers higher in the tree, which changes the order SV_ClipToLinks
// visits them. When a startsolid trace is involved that changes the result: the rune in
// mge2m2 and the gold key in pun4 drop through their lifts and softlock the map.
// 0 = vanilla depth (like vkQuake and ironwail), 1 = QSS split. Applies from the next map load.
cvar_t sv_fte_createareanode = {"sv_fte_createareanode", "0", CVAR_NONE};

/*

entities never clip against themselves, or their owner

line of sight checks trace->crosscontent, but bullets don't

*/


typedef struct
{
	vec3_t		boxmins, boxmaxs;// enclose the test object along entire move
	float		*mins, *maxs;	// size of the moving object
	vec3_t		mins2, maxs2;	// size when clipping against mosnters
	float		*start, *end;
	trace_t		trace;
	int			type;
	unsigned int	hitcontents;	//content types to impact upon... (1<<-CONTENTS_FOO) bitmask
	unsigned int	ftehitcontents;	// explicit QuakeC contents mask, zero selects native defaults
	qboolean	wantsurface;
	edict_t		*passedict;
	edict_t		*lagowner;
	client_t	*laggedclient;
	laggedentinfo_t *laggedents;
	size_t		numlaggedents;
	float		laggedfrac;
	float		laggedmaxrewind;
} moveclip_t;


int SV_HullPointContents (hull_t *hull, int num, vec3_t p);

/*
===============================================================================

HULL BOXES

===============================================================================
*/


static	hull_t		box_hull;
static	mclipnode_t	box_clipnodes[6]; //johnfitz -- was dclipnode_t
static	mplane_t	box_planes[6];

/*
===================
SV_InitBoxHull

Set up the planes and clipnodes so that the six floats of a bounding box
can just be stored out and get a proper hull_t structure.
===================
*/
void SV_InitBoxHull (void)
{
	int		i;
	int		side;

	box_hull.clipnodes = box_clipnodes;
	box_hull.planes = box_planes;
	box_hull.firstclipnode = 0;
	box_hull.lastclipnode = 5;

	for (i=0 ; i<6 ; i++)
	{
		box_clipnodes[i].planenum = i;

		side = i&1;

		box_clipnodes[i].children[side] = CONTENTS_EMPTY;
		if (i != 5)
			box_clipnodes[i].children[side^1] = i + 1;
		else
			box_clipnodes[i].children[side^1] = CONTENTS_SOLID;

		box_planes[i].type = i>>1;
		box_planes[i].normal[i>>1] = 1;
	}

}


/*
===================
SV_HullForBox

To keep everything totally uniform, bounding boxes are turned into small
BSP trees instead of being compared directly.
===================
*/
hull_t	*SV_HullForBox (vec3_t mins, vec3_t maxs)
{
	box_planes[0].dist = maxs[0];
	box_planes[1].dist = mins[0];
	box_planes[2].dist = maxs[1];
	box_planes[3].dist = mins[1];
	box_planes[4].dist = maxs[2];
	box_planes[5].dist = mins[2];

	return &box_hull;
}



/*
================
SV_HullForEntity

Returns a hull that can be used for testing or clipping an object of mins/maxs
size.
Offset is filled in to contain the adjustment that must be added to the
testing object's origin to get a point to use with the returned hull.
================
*/
static hull_t *SV_HullForEntityAtOrigin (edict_t *ent, vec3_t mins, vec3_t maxs,
	vec3_t entorigin, vec3_t entmins, vec3_t entmaxs, vec3_t offset, qmodel_t **brushmodel)
{
	qmodel_t	*model;
	vec3_t		size;
	vec3_t		hullmins, hullmaxs;
	hull_t		*hull;

// decide which clipping hull to use, based on the size
	if (ent->v.solid == SOLID_BSP || ent->v.solid == SOLID_EXT_BSPTRIGGER)
	{	// explicit hulls in the BSP model
		if (ent->v.movetype != MOVETYPE_PUSH && !pr_checkextension.value)
			Con_Warning ("SOLID_BSP without MOVETYPE_PUSH (%s at %f %f %f)\n",
				    PR_GetString(ent->v.classname), entorigin[0], entorigin[1], entorigin[2]);

		model = qcvm->GetModel(ent->v.modelindex);

		if (!model || model->type != mod_brush)
		{
			Con_Warning ("SOLID_BSP%s with a non bsp model (%s at %f %f %f)\n",
					(ent->v.solid == SOLID_EXT_BSPTRIGGER)?"TRIGGER":"",
				    PR_GetString(ent->v.classname), entorigin[0], entorigin[1], entorigin[2]);
			goto nohitmeshsupport;
		}

		VectorSubtract (maxs, mins, size);
		if (size[0] < 3)
			hull = &model->hulls[0];
		else if (size[0] <= 32)
			hull = &model->hulls[1];
		else
			hull = &model->hulls[2];
		*brushmodel = model;

// calculate an offset value to center the origin
		VectorSubtract (hull->clip_mins, mins, offset);
		VectorAdd (offset, entorigin, offset);
	}
	else
	{	// create a temp hull from bounding box sizes
nohitmeshsupport:
		VectorSubtract (entmins, maxs, hullmins);
		VectorSubtract (entmaxs, mins, hullmaxs);
		hull = SV_HullForBox (hullmins, hullmaxs);

		VectorCopy (entorigin, offset);
	}


	return hull;
}

/*
===============================================================================

ENTITY AREA CHECKING

===============================================================================
*/

/*
===============
SV_CreateAreaNode

===============
*/
areanode_t *SV_CreateAreaNode (int depth, vec3_t mins, vec3_t maxs)
{
	areanode_t	*anode;
	vec3_t		size;
	vec3_t		mins1, maxs1, mins2, maxs2;

	anode = &qcvm->areanodes[qcvm->numareanodes];
	qcvm->numareanodes++;

	ClearLink (&anode->trigger_edicts);
	ClearLink (&anode->solid_edicts);

	VectorSubtract (maxs, mins, size);
	if (size[0] > size[1])
		anode->axis = 0;
	else
		anode->axis = 1;

	if (sv_fte_createareanode.value > 0.0f ?
		(depth == MAX_AREA_DEPTH || size[anode->axis] < 500) : depth == VANILLA_AREA_DEPTH)
	{
		anode->axis = -1;
		anode->children[0] = anode->children[1] = NULL;
		return anode;
	}

	anode->dist = 0.5 * (maxs[anode->axis] + mins[anode->axis]);
	VectorCopy (mins, mins1);
	VectorCopy (mins, mins2);
	VectorCopy (maxs, maxs1);
	VectorCopy (maxs, maxs2);

	maxs1[anode->axis] = mins2[anode->axis] = anode->dist;

	anode->children[0] = SV_CreateAreaNode (depth+1, mins2, maxs2);
	anode->children[1] = SV_CreateAreaNode (depth+1, mins1, maxs1);

	return anode;
}

/*
===============
SV_ClearWorld

===============
*/
static void SV_ClearBoxPVSCache (void);

void SV_ClearWorld (void)
{
	SV_InitBoxHull ();
	SV_ClearBoxPVSCache ();

	memset (qcvm->areanodes, 0, sizeof(qcvm->areanodes));
	qcvm->numareanodes = 0;
	SV_CreateAreaNode (0, qcvm->worldmodel->mins, qcvm->worldmodel->maxs);
}


/*
===============
SV_UnlinkEdict

===============
*/
void SV_UnlinkEdict (edict_t *ent)
{
	if (!ent->area.prev)
		return;		// not linked in anywhere
	RemoveLink (&ent->area);
	ent->area.prev = ent->area.next = NULL;
}

/*
===============
World_NetworkedEntityNumber

The cl.entities index a CSQC edict stands in for (its entnum field), or 0.
Neither its traces nor its movement may collide with that networked copy
(FTEQW 5474a5a5).
===============
*/
static int World_NetworkedEntityNumber (edict_t *ent)
{
	eval_t *entnum;

	// Restricted CSQC is not told which entity blocked a trace, so it must not
	// find out by trying numbers. ED_Free leaves entnum set.
	if (qcvm->nogameaccess || !ent || ent == qcvm->edicts || ent->free)
		return 0;
	entnum = GetEdictFieldValue (ent, qcvm->extfields.entnum);
	if (entnum && entnum->_float >= 1 && entnum->_float < cl.num_entities)
		return (int)entnum->_float;
	return 0;
}

#include "pmove.h"
static void
World_AreaAddEntsToPmove ( edict_t *ignore, areanode_t *node, vec3_t boxminmax[2] )
{
	link_t		*l, *next;
	edict_t		*other;

// touch linked edicts
	for (l = node->solid_edicts.next ; l != &node->solid_edicts ; l = next)
	{
		next = l->next;
		other = EDICT_FROM_AREA(l);
		if (other == ignore)
			continue;
		if (other->v.solid != SOLID_BBOX && other->v.solid != SOLID_SLIDEBOX && other->v.solid != SOLID_BSP)
			continue;
		if (boxminmax[0][0] > other->v.absmax[0]
		|| boxminmax[0][1] > other->v.absmax[1]
		|| boxminmax[0][2] > other->v.absmax[2]
		|| boxminmax[1][0] < other->v.absmin[0]
		|| boxminmax[1][1] < other->v.absmin[1]
		|| boxminmax[1][2] < other->v.absmin[2] )
			continue;

		if (ignore)
		{
			if (PROG_TO_EDICT(other->v.owner) == ignore)
				continue;	// don't clip against own missiles
			if (PROG_TO_EDICT(ignore->v.owner) == other)
				continue;	// don't clip against owner
		}

		if (pmove.numphysent == countof(pmove.physents))
			return; //too many... ooer.

		pmove.physents[pmove.numphysent].info = NUM_FOR_EDICT(other);
		pmove.physents[pmove.numphysent].model = (other->v.solid == SOLID_BSP)?qcvm->GetModel(other->v.modelindex):NULL;
		if (pmove.physents[pmove.numphysent].model && pmove.physents[pmove.numphysent].model->type != mod_brush)
			pmove.physents[pmove.numphysent].model = NULL;	// no hulls, so it's a box as in SV_HullForEntityAtOrigin
		VectorCopy(other->v.origin, pmove.physents[pmove.numphysent].origin);
		VectorCopy(other->v.mins, pmove.physents[pmove.numphysent].mins);
		VectorCopy(other->v.maxs, pmove.physents[pmove.numphysent].maxs);
		VectorCopy(other->v.angles, pmove.physents[pmove.numphysent].angles);

		pmove.physents[pmove.numphysent].forcecontentsmask = 0;
		if (other->v.skin < 0)
			switch((int)other->v.skin)
			{
			case CONTENTS_WATER:	pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_WATER; break;
			case CONTENTS_LAVA:		pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_LAVA; break;
			case CONTENTS_SLIME:	pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_SLIME; break;
			case CONTENTS_SKY:		pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_SKY; break;
			case CONTENTS_CLIP:		pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_CLIP; break;
			case CONTENTS_LADDER:	pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_LADDER; break;
			}

		pmove.numphysent++;
	}

// recurse down both sides
	if (node->axis == -1)
		return;

	if ( boxminmax[1][node->axis] > node->dist )
		World_AreaAddEntsToPmove ( ignore, node->children[0], boxminmax );
	if ( boxminmax[0][node->axis] < node->dist )
		World_AreaAddEntsToPmove ( ignore, node->children[1], boxminmax );
}
void World_AddEntsToPmove(edict_t *ignore, vec3_t boxminmax[2])
{
	if (ignore)
		pmove.skipent = NUM_FOR_EDICT(ignore);
	pmove.physents[0].model = qcvm->worldmodel;
	VectorClear(pmove.physents[0].origin);
	VectorClear(pmove.physents[0].angles);
	pmove.physents[0].forcecontentsmask = 0;
	pmove.physents[0].info = 0;
	pmove.numphysent = 1;
	World_AreaAddEntsToPmove (ignore, qcvm->areanodes, boxminmax);

	//csqc needs to be able to clip against the server's ents, too
	if (qcvm == &cl.qcvm)
	{
		entity_t	*touch;
		int i, skip = World_NetworkedEntityNumber (ignore);

		for (i=1,touch=cl.entities+1 ; i<cl.num_entities ; i++,touch++)
		{
			if (i == skip)
				continue;
			if (!touch->model)
				continue;
			if (touch->netstate.solidsize == ES_SOLID_NOT)
				continue;	//not relevant

			if (pmove.numphysent == countof(pmove.physents))
				return; //too many... ooer.

			if (touch->netstate.solidsize == ES_SOLID_BSP)
			{
				if (!touch->model || touch->model->type != mod_brush)
					continue;
				VectorCopy(touch->model->mins, pmove.physents[pmove.numphysent].mins);
				VectorCopy(touch->model->maxs, pmove.physents[pmove.numphysent].maxs);
				pmove.physents[pmove.numphysent].model = touch->model;
			}
			else
			{
				float *touch_mins = pmove.physents[pmove.numphysent].mins;
				float *touch_maxs = pmove.physents[pmove.numphysent].maxs;
				touch_maxs[0] = touch_maxs[1] = touch->netstate.solidsize & 255;
				touch_mins[0] = touch_mins[1] = -touch_maxs[0];
				touch_mins[2] = -(int)((touch->netstate.solidsize >> 8) & 255);
				touch_maxs[2] = (int)((touch->netstate.solidsize>>16) & 65535) - 32768;
				pmove.physents[pmove.numphysent].model = NULL;
			}

			pmove.physents[pmove.numphysent].info = -i;	//kinda backwards, but oh well. the csqc won't know their numbers.
			VectorCopy(touch->origin, pmove.physents[pmove.numphysent].origin);
			VectorCopy(touch->angles, pmove.physents[pmove.numphysent].angles);

			pmove.physents[pmove.numphysent].forcecontentsmask = 0;
			if (touch->skinnum < 0)
				switch(touch->skinnum)
				{
				case CONTENTS_WATER:	pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_WATER; break;
				case CONTENTS_LAVA:		pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_LAVA; break;
				case CONTENTS_SLIME:	pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_SLIME; break;
				case CONTENTS_SKY:		pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_SKY; break;
				case CONTENTS_CLIP:		pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_CLIP; break;
				case CONTENTS_LADDER:	pmove.physents[pmove.numphysent].forcecontentsmask = CONTENTBIT_LADDER; break;
				}

			pmove.numphysent++;
		}
	}
}

/*
====================
SV_AreaTriggerEdicts

Spike -- just builds a list of entities within the area, rather than walking
them and risking the list getting corrupt.
====================
*/
static void
SV_AreaTriggerEdicts ( edict_t *ent, areanode_t *node, edict_t **list, int *listcount, const int listspace )
{
	link_t		*l, *next;
	edict_t		*touch;

// touch linked edicts
	for (l = node->trigger_edicts.next ; l != &node->trigger_edicts ; l = next)
	{
		next = l->next;
		touch = EDICT_FROM_AREA(l);
		if (touch == ent)
			continue;
		if (!touch->v.touch || (touch->v.solid != SOLID_TRIGGER && touch->v.solid != SOLID_EXT_BSPTRIGGER))
			continue;
		if (ent->v.absmin[0] > touch->v.absmax[0]
		|| ent->v.absmin[1] > touch->v.absmax[1]
		|| ent->v.absmin[2] > touch->v.absmax[2]
		|| ent->v.absmax[0] < touch->v.absmin[0]
		|| ent->v.absmax[1] < touch->v.absmin[1]
		|| ent->v.absmax[2] < touch->v.absmin[2] )
			continue;

		if (*listcount == listspace)
			return; // should never happen

		list[*listcount] = touch;
		(*listcount)++;
	}

// recurse down both sides
	if (node->axis == -1)
		return;

	if ( ent->v.absmax[node->axis] > node->dist )
		SV_AreaTriggerEdicts ( ent, node->children[0], list, listcount, listspace );
	if ( ent->v.absmin[node->axis] < node->dist )
		SV_AreaTriggerEdicts ( ent, node->children[1], list, listcount, listspace );
}

/*
====================
SV_TouchLinks

ericw -- copy the touching edicts to an array so we can avoid
iteating the trigger_edicts linked list while calling PR_ExecuteProgram
which could potentially corrupt the list while it's being iterated.
Based on code from Spike.

The array must not be on the hunk: a touch function can precache a brush model,
and freeing back to our mark would free that model too.
====================
*/
void SV_TouchLinks (edict_t *ent)
{
	edict_t		*stacklist[256];
	edict_t		**list = stacklist;
	edict_t		*touch;
	int		old_self, old_other;
	int		i, listcount;

	listcount = 0;
	SV_AreaTriggerEdicts (ent, qcvm->areanodes, list, &listcount, (int)countof(stacklist));
	if (listcount == (int)countof(stacklist))
	{	// possibly truncated, so gather again with room for everything
		list = (edict_t **) malloc (qcvm->num_edicts*sizeof(edict_t *));
		if (!list)
			Sys_Error ("SV_TouchLinks: out of memory");
		listcount = 0;
		SV_AreaTriggerEdicts (ent, qcvm->areanodes, list, &listcount, qcvm->num_edicts);
	}

	for (i = 0; i < listcount; i++)
	{
		touch = list[i];
	// re-validate in case of PR_ExecuteProgram having side effects that make
	// edicts later in the list no longer touch
		if (touch == ent)
			continue;
		if (!touch->v.touch || (touch->v.solid != SOLID_TRIGGER && touch->v.solid != SOLID_EXT_BSPTRIGGER))
			continue;
		if (ent->v.absmin[0] > touch->v.absmax[0]
		|| ent->v.absmin[1] > touch->v.absmax[1]
		|| ent->v.absmin[2] > touch->v.absmax[2]
		|| ent->v.absmax[0] < touch->v.absmin[0]
		|| ent->v.absmax[1] < touch->v.absmin[1]
		|| ent->v.absmax[2] < touch->v.absmin[2] )
			continue;

		if (touch->v.solid == SOLID_EXT_BSPTRIGGER)
		{
			if (!SV_ClipMoveToEntity(touch, ent->v.origin, ent->v.mins, ent->v.maxs, ent->v.origin, CONTENTMASK_ANYSOLID).startsolid)
				continue;
		}

		old_self = pr_global_struct->self;
		old_other = pr_global_struct->other;

		pr_global_struct->self = EDICT_TO_PROG(touch);
		pr_global_struct->other = EDICT_TO_PROG(ent);
		pr_global_struct->time = qcvm->time;
		PR_ExecuteProgram (touch->v.touch);

		pr_global_struct->self = old_self;
		pr_global_struct->other = old_other;

		if (ent->free)
			break;	// removed by that touch, so it can't touch anything else
	}

	if (list != stacklist)
		free (list);
}


/*
===============
SV_FindTouchedLeafs

===============
*/
static void SV_FindTouchedLeafs_WalkMargin (edict_t *ent, const vec_t *mins, const vec_t *maxs, const mleaf_t *leafs_base, const mnode_t *node, float *min_margin)
{
	for (;;)
	{
		mplane_t	*splitplane;
		int			sides;
		float		m;

		if (node->contents == CONTENTS_SOLID)
			return;

		if (ent->num_leafs == MAX_ENT_LEAFS)
			return;

	// add an efrag if the node is a leaf
		if (node->contents < 0)
		{
			ent->leafnums[ent->num_leafs++] = (int)((const mleaf_t *)node - leafs_base) - 1;
			return;
		}

	// NODE_MIXED
		splitplane = node->plane;
		if (splitplane->type < 3)
		{
			int ax = splitplane->type;
			float d = splitplane->dist;
			if (d <= mins[ax])
			{
				sides = 1;
				m = mins[ax] - d;
			}
			else if (d >= maxs[ax])
			{
				sides = 2;
				m = d - maxs[ax];
			}
			else
			{
				float m1 = d - mins[ax];
				float m2 = maxs[ax] - d;
				sides = 3;
				m = m1 < m2 ? m1 : m2;
			}
		}
		else
		{
			float dist1, dist2;
			float d = splitplane->dist;
			switch (splitplane->signbits)
			{
			case 0:
				dist1 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*maxs[2];
				dist2 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*mins[2];
				break;
			case 1:
				dist1 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*maxs[2];
				dist2 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*mins[2];
				break;
			case 2:
				dist1 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*maxs[2];
				dist2 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*mins[2];
				break;
			case 3:
				dist1 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*maxs[2];
				dist2 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*mins[2];
				break;
			case 4:
				dist1 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*mins[2];
				dist2 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*maxs[2];
				break;
			case 5:
				dist1 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*mins[2];
				dist2 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*maxs[2];
				break;
			case 6:
				dist1 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*mins[2];
				dist2 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*maxs[2];
				break;
			case 7:
				dist1 = splitplane->normal[0]*mins[0] + splitplane->normal[1]*mins[1] + splitplane->normal[2]*mins[2];
				dist2 = splitplane->normal[0]*maxs[0] + splitplane->normal[1]*maxs[1] + splitplane->normal[2]*maxs[2];
				break;
			default:
				dist1 = dist2 = 0.0f;
				break;
			}
			sides = 0;
			if (dist1 >= d)
				sides = 1;
			if (dist2 < d)
				sides |= 2;
			if (sides == 1)
				m = dist2 - d;
			else if (sides == 2)
				m = d - dist1;
			else if (sides == 3)
			{
				float m1 = dist1 - d;
				float m2 = d - dist2;
				m = m1 < m2 ? m1 : m2;
			}
			else
				m = 0.0f;
		}
		if (m < *min_margin)
			*min_margin = m;

	// recurse down the contacted sides (tail-iterate the single/second child)
		if (sides == 1)
			node = node->children[0];
		else if (sides == 2)
			node = node->children[1];
		else
		{
			SV_FindTouchedLeafs_WalkMargin (ent, mins, maxs, leafs_base, node->children[0], min_margin);
			if (ent->num_leafs == MAX_ENT_LEAFS)
				return;
			node = node->children[1];
		}
	}
}

static void SV_FindTouchedLeafs_Walk (edict_t *ent, vec_t *mins, vec_t *maxs, const mleaf_t *leafs_base, const mnode_t *node)
{
	for (;;)
	{
		mplane_t	*splitplane;
		int			sides;

		if (node->contents == CONTENTS_SOLID)
			return;

		if (ent->num_leafs == MAX_ENT_LEAFS)
			return;

	// add an efrag if the node is a leaf
		if (node->contents < 0)
		{
			ent->leafnums[ent->num_leafs++] = (int)((const mleaf_t *)node - leafs_base) - 1;
			return;
		}

	// NODE_MIXED
		splitplane = node->plane;
		sides = BOX_ON_PLANE_SIDE(mins, maxs, splitplane);

	// recurse down the contacted sides (tail-iterate the single/second child)
		if (sides == 1)
			node = node->children[0];
		else if (sides == 2)
			node = node->children[1];
		else
		{
			SV_FindTouchedLeafs_Walk (ent, mins, maxs, leafs_base, node->children[0]);
			if (ent->num_leafs == MAX_ENT_LEAFS)
				return;
			node = node->children[1];
		}
	}
}

void SV_FindTouchedLeafs (edict_t *ent, mnode_t *node)
{
	SV_FindTouchedLeafs_Walk (ent, ent->v.absmin, ent->v.absmax, qcvm->worldmodel->leafs, node);
}

/*
===============
SV_BoxInPVS -- woods #iwshowbboxes

Exact subtree-pruned PVS box test. A 1-bit-per-node bitset marks every BSP
node whose subtree contains at least one non-solid leaf in the active PVS,
rebuilt lazily once per distinct PVS serial. Off-PVS subtrees prune immediately
at the first unmarked node without descending into them.
===============
*/
#define SV_PVSBOX_SLOTS 32

typedef struct sv_pvsbox_slot_s
{
	unsigned int	pvs_serial;
	unsigned int	last_used;
	byte			*node_bits;
} sv_pvsbox_slot_t;

typedef struct sv_pvsbox_cache_s
{
	const qmodel_t	*model;
	int				modgen;
	int				numnodes;
	int				numleafs;
	qboolean		topology_ok;
	int				*node_parent;
	int				*leaf_parent;
	size_t			node_bits_bytes;
	unsigned int	use_clock;
	sv_pvsbox_slot_t slots[SV_PVSBOX_SLOTS];
} sv_pvsbox_cache_t;

static sv_pvsbox_cache_t sv_pvsbox;

static void SV_ClearBoxPVSCache (void)
{
	int i;
	free (sv_pvsbox.node_parent);
	free (sv_pvsbox.leaf_parent);
	for (i = 0; i < SV_PVSBOX_SLOTS; i++)
		free (sv_pvsbox.slots[i].node_bits);
	memset (&sv_pvsbox, 0, sizeof(sv_pvsbox));
}

static FUNC_ALWAYSINLINE unsigned int SV_CTZ32 (uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
	return (unsigned int)__builtin_ctz (v);
#else
	unsigned int n = 0;
	while ((v & 1u) == 0u)
	{
		v >>= 1;
		n++;
	}
	return n;
#endif
}

static const byte *SV_PrepareBoxPVS (const qmodel_t *worldmodel, const byte *pvs, unsigned int pvs_serial)
{
	int i, numnodes, numleafs;
	sv_pvsbox_slot_t *slot = NULL;

	if (!worldmodel || !pvs || !pvs_serial || !worldmodel->nodes || !worldmodel->leafs)
		return NULL;

	numnodes = worldmodel->numnodes;
	numleafs = worldmodel->numleafs;
	if (numnodes <= 0 || numleafs <= 0)
		return NULL;

	if (sv_pvsbox.model != worldmodel || sv_pvsbox.modgen != mod_generation ||
		sv_pvsbox.numnodes != numnodes || sv_pvsbox.numleafs != numleafs)
	{
		size_t bits_bytes = ((size_t)numnodes + 7u) >> 3;
		int *np, *lp, *stack;
		int sp;
		const mnode_t *nodes = worldmodel->nodes;
		const mleaf_t *leafs = worldmodel->leafs;
		qboolean ok = true;

		SV_ClearBoxPVSCache ();
		sv_pvsbox.model = worldmodel;
		sv_pvsbox.modgen = mod_generation;
		sv_pvsbox.numnodes = numnodes;
		sv_pvsbox.numleafs = numleafs;
		sv_pvsbox.topology_ok = false;

		np = (int *) malloc ((size_t)numnodes * sizeof(*np));
		lp = (int *) malloc ((size_t)numleafs * sizeof(*lp));
		stack = (int *) malloc ((size_t)numnodes * sizeof(*stack));
		if (!np || !lp || !stack)
		{
			free (np);
			free (lp);
			free (stack);
			return NULL;
		}

		for (i = 0; i < numnodes; i++)
			np[i] = -1;
		for (i = 0; i < numleafs; i++)
			lp[i] = -1;

		// Walk only the world BSP tree rooted at nodes[0], skipping submodel trees
		// stored later in worldmodel->nodes that may share leaf references.
		sp = 0;
		if (nodes[0].contents >= 0)
			stack[sp++] = 0;
		while (sp > 0 && ok)
		{
			int ni = stack[--sp];
			const mnode_t *n = &nodes[ni];
			int c;
			for (c = 0; c < 2; c++)
			{
				const mnode_t *ch = n->children[c];
				if (!ch)
					continue;
				if (ch->contents < 0)
				{
					ptrdiff_t idx;
					if (ch->contents == CONTENTS_SOLID)
						continue;
					idx = (const mleaf_t *)ch - leafs - 1;
					if (idx < 0 || idx >= numleafs || lp[idx] != -1)
					{
						ok = false;
						break;
					}
					lp[idx] = ni;
				}
				else
				{
					ptrdiff_t idx = ch - nodes;
					if (idx <= 0 || idx >= numnodes || np[idx] != -1)
					{
						ok = false;
						break;
					}
					np[idx] = ni;
					if (sp >= numnodes)
					{
						ok = false;
						break;
					}
					stack[sp++] = (int)idx;
				}
			}
		}
		free (stack);

		if (!ok)
		{
			free (np);
			free (lp);
			return NULL;
		}

		sv_pvsbox.node_parent = np;
		sv_pvsbox.leaf_parent = lp;
		sv_pvsbox.node_bits_bytes = bits_bytes;
		sv_pvsbox.topology_ok = true;
	}

	if (!sv_pvsbox.topology_ok)
		return NULL;

	// Fast hit: check existing LRU slots for this pvs_serial (slot 0 hits immediately in SP).
	for (i = 0; i < SV_PVSBOX_SLOTS; i++)
	{
		if (sv_pvsbox.slots[i].pvs_serial == pvs_serial && sv_pvsbox.slots[i].node_bits)
		{
			sv_pvsbox.slots[i].last_used = ++sv_pvsbox.use_clock;
			return sv_pvsbox.slots[i].node_bits;
		}
		if (!slot)
		{
			if (!sv_pvsbox.slots[i].node_bits)
				slot = &sv_pvsbox.slots[i];
		}
	}

	// On miss, use first unallocated slot or evict least-recently-used slot.
	if (!slot)
	{
		slot = &sv_pvsbox.slots[0];
		for (i = 1; i < SV_PVSBOX_SLOTS; i++)
		{
			if (sv_pvsbox.slots[i].last_used < slot->last_used)
				slot = &sv_pvsbox.slots[i];
		}
	}
	if (!slot->node_bits)
	{
		slot->node_bits = (byte *) malloc (sv_pvsbox.node_bits_bytes);
		if (!slot->node_bits)
			return NULL;
	}

	{
		const mleaf_t *leafs = worldmodel->leafs;
		const int *node_parent = sv_pvsbox.node_parent;
		const int *leaf_parent = sv_pvsbox.leaf_parent;
		byte *node_bits = slot->node_bits;
		int full_words = numleafs >> 5;
		int w, leafnum, p;

		memset (node_bits, 0, sv_pvsbox.node_bits_bytes);
		for (w = 0; w < full_words; w++)
		{
			uint32_t bits;
			memcpy (&bits, pvs + (w << 2), sizeof(bits));
			while (bits)
			{
				unsigned int bit = SV_CTZ32 (bits);
				leafnum = (w << 5) + (int)bit;
				bits &= bits - 1u;
				if (leafs[leafnum + 1].contents == CONTENTS_SOLID)
					continue;
				for (p = leaf_parent[leafnum]; p >= 0; p = node_parent[p])
				{
					byte mask = (byte)(1u << (p & 7));
					if (node_bits[p >> 3] & mask)
						break;
					node_bits[p >> 3] |= mask;
				}
			}
		}
		for (leafnum = full_words << 5; leafnum < numleafs; leafnum++)
		{
			if (!(pvs[leafnum >> 3] & (1u << (leafnum & 7))))
				continue;
			if (leafs[leafnum + 1].contents == CONTENTS_SOLID)
				continue;
			for (p = leaf_parent[leafnum]; p >= 0; p = node_parent[p])
			{
				byte mask = (byte)(1u << (p & 7));
				if (node_bits[p >> 3] & mask)
					break;
				node_bits[p >> 3] |= mask;
			}
		}
		slot->pvs_serial = pvs_serial;
		slot->last_used = ++sv_pvsbox.use_clock;
		return node_bits;
	}
}

static qboolean SV_BoxInPVS_Scan (vec_t *mins, vec_t *maxs, const byte *pvs, const mnode_t *node, const mleaf_t *leafs_base)
{
	for (;;)
	{
		mplane_t	*splitplane;
		int			sides;

		if (node->contents == CONTENTS_SOLID)
			return false;

		if (node->contents < 0)
		{
			int leafnum = (int)((const mleaf_t *)node - leafs_base) - 1;
			return (pvs[leafnum >> 3] & (1 << (leafnum & 7))) != 0;
		}

		splitplane = node->plane;
		sides = BOX_ON_PLANE_SIDE(mins, maxs, splitplane);

		if (sides == 1)
			node = node->children[0];
		else if (sides == 2)
			node = node->children[1];
		else
		{
			if (SV_BoxInPVS_Scan (mins, maxs, pvs, node->children[0], leafs_base))
				return true;
			node = node->children[1];
		}
	}
}

static qboolean SV_BoxInPVS_Prepared (vec_t *mins, vec_t *maxs, const byte *pvs, const mnode_t *node,
	const mnode_t *nodes_base, const mleaf_t *leafs_base, const byte *node_bits)
{
	for (;;)
	{
		mplane_t	*splitplane;
		int			sides;
		size_t		nidx;

		if (node->contents < 0)
		{
			if (node->contents == CONTENTS_SOLID)
				return false;
			{
				int leafnum = (int)((const mleaf_t *)node - leafs_base) - 1;
				return (pvs[leafnum >> 3] & (1 << (leafnum & 7))) != 0;
			}
		}

		nidx = (size_t)(node - nodes_base);
		if (!(node_bits[nidx >> 3] & (1u << (nidx & 7))))
			return false;

		splitplane = node->plane;
		sides = BOX_ON_PLANE_SIDE(mins, maxs, splitplane);

		if (sides == 1)
			node = node->children[0];
		else if (sides == 2)
			node = node->children[1];
		else
		{
			if (SV_BoxInPVS_Prepared (mins, maxs, pvs, node->children[0], nodes_base, leafs_base, node_bits))
				return true;
			node = node->children[1];
		}
	}
}

qboolean SV_BoxInPVSWithSerial (vec3_t mins, vec3_t maxs, const byte *pvs, unsigned int pvs_serial, const qmodel_t *worldmodel, const mnode_t *node)
{
	if (!node || !worldmodel || !worldmodel->leafs)
		return false;

	if (node->contents < 0)
	{
		if (node->contents == CONTENTS_SOLID)
			return false;
		{
			int leafnum = (int)((const mleaf_t *)node - worldmodel->leafs) - 1;
			return (pvs[leafnum >> 3] & (1 << (leafnum & 7))) != 0;
		}
	}

	if (pvs_serial && worldmodel->nodes && node == worldmodel->nodes)
	{
		const byte *node_bits = SV_PrepareBoxPVS (worldmodel, pvs, pvs_serial);
		if (node_bits)
			return SV_BoxInPVS_Prepared (mins, maxs, pvs, node, worldmodel->nodes, worldmodel->leafs, node_bits);
	}

	return SV_BoxInPVS_Scan (mins, maxs, pvs, node, worldmodel->leafs);
}

qboolean SV_BoxInPVS (vec3_t mins, vec3_t maxs, byte* pvs, mnode_t* node)
{
	return SV_BoxInPVS_Scan (mins, maxs, pvs, node, qcvm->worldmodel->leafs);
}

// expand for rotation the lame way. hopefully there's an origin brush in there.
static void World_RotatedBounds (const vec3_t origin, const vec3_t mins, const vec3_t maxs, vec3_t absmin, vec3_t absmax)
{
	int i;
	float v1,v2;
	vec3_t max;
	//q2 method
	for (i=0 ; i<3 ; i++)
	{
		v1 = fabs(mins[i]);
		v2 = fabs(maxs[i]);
		max[i] = q_max(v1,v2);
	}
	v1 = sqrt(DotProduct(max,max));
	for (i=0 ; i<3 ; i++)
	{
		absmin[i] = origin[i] - v1;
		absmax[i] = origin[i] + v1;
	}
}

/*
===============
SV_LinkEdict

===============
*/
void SV_LinkEdict (edict_t *ent, qboolean touch_triggers)
{
	areanode_t	*node;

	if (ent->area.prev)
		SV_UnlinkEdict (ent);	// unlink from old position

	if (ent == qcvm->edicts)
		return;		// don't add the world

	if (ent->free)
		return;

// set the abs box
	VectorAdd (ent->v.origin, ent->v.mins, ent->v.absmin);
	VectorAdd (ent->v.origin, ent->v.maxs, ent->v.absmax);
	if ((ent->v.solid == SOLID_BSP||ent->v.solid == SOLID_EXT_BSPTRIGGER) && (ent->v.angles[0] || ent->v.angles[1] || ent->v.angles[2]))
	{
		if (qcvm->rotatingbmodelmode != ROTATINGBMODEL_DISABLED)
			World_RotatedBounds (ent->v.origin, ent->v.mins, ent->v.maxs, ent->v.absmin, ent->v.absmax);
		else if (!qcvm->warned_rotatingbmodel)
		{
			Con_Warning("%s(\"%s\") has angles set, but DP_SV_ROTATINGBMODEL is not enabled\n", (ent->v.solid == SOLID_EXT_BSPTRIGGER)?"SOLID_BSPTRIGGER":"SOLID_BSP", PR_GetString(ent->v.classname));
			qcvm->warned_rotatingbmodel = true;
		}
	}

//
// to make items easier to pick up and allow them to be grabbed off
// of shelves, the abs sizes are expanded
//
	if ((int)ent->v.flags & FL_ITEM)
	{
		ent->v.absmin[0] -= 15;
		ent->v.absmin[1] -= 15;
		ent->v.absmax[0] += 15;
		ent->v.absmax[1] += 15;
	}
	else
	{	// because movement is clipped an epsilon away from an actual edge,
		// we must fully check even when bounding boxes don't quite touch
		ent->v.absmin[0] -= 1;
		ent->v.absmin[1] -= 1;
		ent->v.absmin[2] -= 1;
		ent->v.absmax[0] += 1;
		ent->v.absmax[1] += 1;
		ent->v.absmax[2] += 1;
	}

	SV_PushCache_RefreshEdict (ent);

// link to PVS leafs (reuse cached leafs when absbox stays inside exact split-plane margin)
	if (ent->v.modelindex)
	{
		const qmodel_t *wm = qcvm->worldmodel;
		qboolean reuse = false;

		if (ent->leafs_model == wm && ent->leafs_modgen == mod_generation)
		{
			float dx0 = fabsf (ent->v.absmin[0] - ent->leafs_absmin[0]);
			float dx1 = fabsf (ent->v.absmax[0] - ent->leafs_absmax[0]);
			float dy0 = fabsf (ent->v.absmin[1] - ent->leafs_absmin[1]);
			float dy1 = fabsf (ent->v.absmax[1] - ent->leafs_absmax[1]);
			float dz0 = fabsf (ent->v.absmin[2] - ent->leafs_absmin[2]);
			float dz1 = fabsf (ent->v.absmax[2] - ent->leafs_absmax[2]);
			float l1 = (dx0 > dx1 ? dx0 : dx1) + (dy0 > dy1 ? dy0 : dy1) + (dz0 > dz1 ? dz0 : dz1);
			if (l1 == 0.0f || l1 < ent->leafs_margin)
				reuse = true;
		}
		if (!reuse)
		{
			float margin = 1e30f;
			ent->num_leafs = 0;
			SV_FindTouchedLeafs_WalkMargin (ent, ent->v.absmin, ent->v.absmax, wm->leafs, wm->nodes, &margin);
			ent->leafs_model = wm;
			ent->leafs_modgen = mod_generation;
			VectorCopy (ent->v.absmin, ent->leafs_absmin);
			VectorCopy (ent->v.absmax, ent->leafs_absmax);
			ent->leafs_margin = (margin > 0.0625f) ? (margin - 0.0625f) : 0.0f;
		}
	}
	else
	{
		ent->num_leafs = 0;
		ent->leafs_model = NULL;
		ent->leafs_margin = 0.0f;
	}

	if (ent->v.solid == SOLID_NOT)
		return;

// find the first node that the ent's box crosses
	node = qcvm->areanodes;
	while (1)
	{
		if (node->axis == -1)
			break;
		if (ent->v.absmin[node->axis] > node->dist)
			node = node->children[0];
		else if (ent->v.absmax[node->axis] < node->dist)
			node = node->children[1];
		else
			break;		// crosses the node
	}

// link it in

	if (ent->v.solid == SOLID_TRIGGER || ent->v.solid == SOLID_EXT_BSPTRIGGER)
		InsertLinkBefore (&ent->area, &node->trigger_edicts);
	else
		InsertLinkBefore (&ent->area, &node->solid_edicts);

// if touch_triggers, touch all entities at this node and decend for more
	if (touch_triggers)
		SV_TouchLinks ( ent );
}



/*
===============================================================================

POINT TESTING IN HULLS

===============================================================================
*/

/*
==================
SV_HullPointContents

==================
*/
int SV_HullPointContents (hull_t *hull, int num, vec3_t p)
{
	float		d;
	mclipnode_t	*node; //johnfitz -- was dclipnode_t
	mplane_t	*plane;

	while (num >= 0)
	{
		if (num < hull->firstclipnode || num > hull->lastclipnode)
			Sys_Error ("SV_HullPointContents: bad node number");

		node = hull->clipnodes + num;
		plane = hull->planes + node->planenum;

		if (plane->type < 3)
			d = p[plane->type] - plane->dist;
		else
			d = DoublePrecisionDotProduct (plane->normal, p) - plane->dist;
		if (d < 0)
			num = node->children[1];
		else
			num = node->children[0];
	}

	return num;
}


/*
==================
SV_PointContents

==================
*/
int SV_PointContents (vec3_t p)
{
	int		cont;

	cont = SV_HullPointContents (&qcvm->worldmodel->hulls[0], 0, p);
	if (cont <= CONTENTS_CURRENT_0 && cont >= CONTENTS_CURRENT_DOWN)
		cont = CONTENTS_WATER;
	return cont;
}

int SV_PointContentsAllBsps(vec3_t p, edict_t *forent)
{
	trace_t trace = SV_Move (p, vec3_origin, vec3_origin, p, MOVE_NOMONSTERS|MOVE_HITALLCONTENTS, forent);
	if (trace.contents <= CONTENTS_CURRENT_0 && trace.contents >= CONTENTS_CURRENT_DOWN)
		trace.contents = CONTENTS_WATER;
	return trace.contents;
}

//===========================================================================

/*
============
SV_TestEntityPosition

This could be a lot more efficient...
============
*/
edict_t	*SV_TestEntityPosition (edict_t *ent)
{
	trace_t	trace;

	trace = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, ent->v.origin, ((ent->v.solid == SOLID_NOT || ent->v.solid == SOLID_TRIGGER || ent->v.solid == SOLID_EXT_BSPTRIGGER)?MOVE_NOMONSTERS:0), ent);

	if (trace.startsolid)
		return trace.ent ? trace.ent : qcvm->edicts;

	return NULL;
}


/*
===============================================================================

LINE TESTING IN HULLS

===============================================================================
*/

enum
{
	rht_solid,
	rht_empty,
	rht_impact
};
struct rhtctx_s
{
	unsigned int hitcontents;
	vec3_t start, end;
	mclipnode_t	*clipnodes;
	mplane_t	*planes;
};
#define VectorNegate(a,b)		((b)[0]=-(a)[0],(b)[1]=-(a)[1],(b)[2]=-(a)[2])
#define FloatInterpolate(a, bness, b, c) ((c) = (a) + (b - a)*bness)
#define VectorInterpolate(a, bness, b, c) FloatInterpolate((a)[0], bness, (b)[0], (c)[0]),FloatInterpolate((a)[1], bness, (b)[1], (c)[1]),FloatInterpolate((a)[2], bness, (b)[2], (c)[2])

/*
==================
Q1BSP_RecursiveHullTrace

This does the core traceline/tracebox logic.
This version is from FTE and attempts to be more numerically stable than vanilla.
This is achieved by recursing at the actual decision points instead of vanilla's habit of vanilla's habit of using points that are outside of the child's volume.
It also uses itself to test solidity on the other side of the node, which ensures consistent precision.
The actual collision point is (still) biased by an epsilon, so the end point shouldn't be inside walls either way.
FTE's version 'should' be more compatible with vanilla than DP's (which doesn't take care with allsolid).
ezQuake also has a version of this logic, but I trust mine more.
==================
*/
static int Q1BSP_RecursiveHullTrace (struct rhtctx_s *ctx, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, trace_t *trace)
{
	mclipnode_t	*node;
	mplane_t	*plane;
	float		t1, t2;
	vec3_t		mid;
	int			side;
	float		midf;
	int rht;

reenter:

	if (num < 0)
	{
		/*hit a leaf*/
		trace->contents = num;
		if (ctx->hitcontents & CONTENTMASK_FROMQ1(num))
		{
			if (trace->allsolid)
				trace->startsolid = true;
			return rht_solid;
		}
		else
		{
			trace->allsolid = false;
			if (num == CONTENTS_EMPTY)
				trace->inopen = true;
			else if (num != CONTENTS_SOLID)
				trace->inwater = true;
			return rht_empty;
		}
	}

	/*its a node*/

	/*get the node info*/
	node = ctx->clipnodes + num;
	plane = ctx->planes + node->planenum;

	if (plane->type < 3)
	{
		t1 = p1[plane->type] - plane->dist;
		t2 = p2[plane->type] - plane->dist;
	}
	else
	{
		t1 = DoublePrecisionDotProduct (plane->normal, p1) - plane->dist;
		t2 = DoublePrecisionDotProduct (plane->normal, p2) - plane->dist;
	}

	/*if its completely on one side, resume on that side*/
	if (t1 >= 0 && t2 >= 0)
	{
		//return Q1BSP_RecursiveHullTrace (hull, node->children[0], p1f, p2f, p1, p2, trace);
		num = node->children[0];
		goto reenter;
	}
	if (t1 < 0 && t2 < 0)
	{
		//return Q1BSP_RecursiveHullTrace (hull, node->children[1], p1f, p2f, p1, p2, trace);
		num = node->children[1];
		goto reenter;
	}

	if (plane->type < 3)
	{
		t1 = ctx->start[plane->type] - plane->dist;
		t2 = ctx->end[plane->type] - plane->dist;
	}
	else
	{
		// Match the side tests above so an endpoint near the plane stays on the same side.
		t1 = DoublePrecisionDotProduct (plane->normal, ctx->start) - plane->dist;
		t2 = DoublePrecisionDotProduct (plane->normal, ctx->end) - plane->dist;
	}

	side = t1 < 0;
	if (t1 == t2)
	{
		// A rounded subsegment can straddle a plane parallel to the sweep.
		num = node->children[side];
		goto reenter;
	}

	midf = t1 / (t1 - t2);
	if (midf < p1f) midf = p1f;
	if (midf > p2f) midf = p2f;
	VectorInterpolate(ctx->start, midf, ctx->end, mid);

	rht = Q1BSP_RecursiveHullTrace(ctx, node->children[side], p1f, midf, p1, mid, trace);
	if (rht != rht_empty && !trace->allsolid)
		return rht;
	rht = Q1BSP_RecursiveHullTrace(ctx, node->children[side^1], midf, p2f, mid, p2, trace);
	if (rht != rht_solid)
		return rht;

	if (side)
	{
		/*we impacted the back of the node, so flip the plane*/
		trace->plane.dist = -plane->dist;
		VectorNegate(plane->normal, trace->plane.normal);
		midf = (t1 + DIST_EPSILON) / (t1 - t2);
	}
	else
	{
		/*we impacted the front of the node*/
		trace->plane.dist = plane->dist;
		VectorCopy(plane->normal, trace->plane.normal);
		midf = (t1 - DIST_EPSILON) / (t1 - t2);
	}

	midf = CLAMP(0, midf, 1);
	trace->fraction = midf;
	trace->impact_node = num + 1;
	VectorInterpolate(ctx->start, midf, ctx->end, trace->endpos);

	return rht_impact;
}


qboolean SV_SlowRecursiveHullCheck (hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, trace_t *trace)
{
	mclipnode_t	*node; //johnfitz -- was dclipnode_t
	mplane_t	*plane;
	float		t1, t2;
	float		frac;
	int			i;
	vec3_t		mid;
	int			side;
	float		midf;

// check for empty
	if (num < 0)
	{
		if (num != CONTENTS_SOLID)
		{
			trace->allsolid = false;
			if (num == CONTENTS_EMPTY)
				trace->inopen = true;
			else
				trace->inwater = true;
		}
		else
			trace->startsolid = true;
		return true;		// empty
	}

	if (num < hull->firstclipnode || num > hull->lastclipnode)
		Sys_Error ("SV_RecursiveHullCheck: bad node number");

//
// find the point distances
//
	node = hull->clipnodes + num;
	plane = hull->planes + node->planenum;

	if (plane->type < 3)
	{
		t1 = p1[plane->type] - plane->dist;
		t2 = p2[plane->type] - plane->dist;
	}
	else
	{
		t1 = DoublePrecisionDotProduct (plane->normal, p1) - plane->dist;
		t2 = DoublePrecisionDotProduct (plane->normal, p2) - plane->dist;
	}

#if 1
	if (t1 >= 0 && t2 >= 0)
		return SV_SlowRecursiveHullCheck (hull, node->children[0], p1f, p2f, p1, p2, trace);
	if (t1 < 0 && t2 < 0)
		return SV_SlowRecursiveHullCheck (hull, node->children[1], p1f, p2f, p1, p2, trace);
#else
	if ( (t1 >= DIST_EPSILON && t2 >= DIST_EPSILON) || (t2 > t1 && t1 >= 0) )
		return SV_SlowRecursiveHullCheck (hull, node->children[0], p1f, p2f, p1, p2, trace);
	if ( (t1 <= -DIST_EPSILON && t2 <= -DIST_EPSILON) || (t2 < t1 && t1 <= 0) )
		return SV_SlowRecursiveHullCheck (hull, node->children[1], p1f, p2f, p1, p2, trace);
#endif

// put the crosspoint DIST_EPSILON pixels on the near side
	if (t1 < 0)
		frac = (t1 + DIST_EPSILON)/(t1-t2);
	else
		frac = (t1 - DIST_EPSILON)/(t1-t2);
	if (frac < 0)
		frac = 0;
	if (frac > 1)
		frac = 1;

	midf = p1f + (p2f - p1f)*frac;
	for (i=0 ; i<3 ; i++)
		mid[i] = p1[i] + frac*(p2[i] - p1[i]);

	side = (t1 < 0);

// move up to the node
	if (!SV_SlowRecursiveHullCheck (hull, node->children[side], p1f, midf, p1, mid, trace) )
		return false;

#ifdef PARANOID
	if (SV_HullPointContents (sv_hullmodel, mid, node->children[side])
	== CONTENTS_SOLID)
	{
		Con_Printf ("mid PointInHullSolid\n");
		return false;
	}
#endif

	if (SV_HullPointContents (hull, node->children[side^1], mid)
	!= CONTENTS_SOLID)
// go past the node
		return SV_SlowRecursiveHullCheck (hull, node->children[side^1], midf, p2f, mid, p2, trace);

	if (trace->allsolid)
		return false;		// never got out of the solid area

//==================
// the other side of the node is solid, this is the impact point
//==================
	trace->impact_node = num + 1;
	if (!side)
	{
		VectorCopy (plane->normal, trace->plane.normal);
		trace->plane.dist = plane->dist;
	}
	else
	{
		VectorSubtract (vec3_origin, plane->normal, trace->plane.normal);
		trace->plane.dist = -plane->dist;
	}

	while (SV_HullPointContents (hull, hull->firstclipnode, mid)
	== CONTENTS_SOLID)
	{ // shouldn't really happen, but does occasionally
		frac -= 0.1;
		if (frac < 0)
		{
			trace->fraction = midf;
			VectorCopy (mid, trace->endpos);
			Con_DPrintf ("backup past 0\n");
			return false;
		}
		midf = p1f + (p2f - p1f)*frac;
		for (i=0 ; i<3 ; i++)
			mid[i] = p1[i] + frac*(p2[i] - p1[i]);
	}

	trace->fraction = midf;
	VectorCopy (mid, trace->endpos);

	return false;
}


static int SV_TraceHullFast (const hull_t *hull, const vec3_t start, const vec3_t end, trace_t *trace, unsigned int hitcontents)
{
	struct rhtctx_s ctx;
	VectorCopy (start, ctx.start);
	VectorCopy (end, ctx.end);
	ctx.clipnodes = hull->clipnodes;
	ctx.planes = hull->planes;
	ctx.hitcontents = hitcontents;
	return Q1BSP_RecursiveHullTrace (&ctx, hull->firstclipnode, 0, 1, ctx.start, ctx.end, trace);
}

qboolean SV_HullLineClear (const hull_t *hull, const vec3_t start, const vec3_t end)
{
	trace_t trace = {0};
	if (!hull || !hull->clipnodes || !hull->planes)
		return false;
	trace.allsolid = true;
	trace.fraction = 1;
	return SV_TraceHullFast (hull, start, end, &trace, CONTENTMASK_FROMQ1(CONTENTS_SOLID)) == rht_empty && !trace.startsolid;
}

/*
==================
SV_RecursiveHullCheck

Decides if its a simple point test, or does a slightly more expensive check.
==================
*/
qboolean SV_RecursiveHullCheck (hull_t *hull, vec3_t p1, vec3_t p2, trace_t *trace, unsigned int hitcontents)
{
	if (!pr_checkextension.value)
		return SV_SlowRecursiveHullCheck (hull, hull->firstclipnode, 0, 1, p1, p2, trace);
	else if (p1[0]==p2[0] && p1[1]==p2[1] && p1[2]==p2[2])
	{
		/*points cannot cross planes, so do it faster*/
		int c = SV_HullPointContents(hull, hull->firstclipnode, p1);
		trace->contents = c;
		if (hitcontents & CONTENTMASK_FROMQ1(c))
			trace->startsolid = true;
		else
		{
			trace->allsolid = false;
			if (c == CONTENTS_EMPTY)
				trace->inopen = true;
			else if (c != CONTENTS_SOLID)
				trace->inwater = true;
		}
		return true;
	}
	else
		return SV_TraceHullFast (hull, p1, p2, trace, hitcontents) != rht_impact;
}

static qboolean SV_PointOnTraceSurface (const qmodel_t *model, const msurface_t *surface, const vec3_t point)
{
	qboolean positive = false, negative = false;
	int i;

	for (i = 0; i < surface->numedges; i++)
	{
		int idx = model->surfedges[surface->firstedge + i];
		const medge_t *edge = &model->edges[idx < 0 ? -idx : idx];
		const mvertex_t *a = &model->vertexes[edge->v[idx < 0]];
		const mvertex_t *b = &model->vertexes[edge->v[idx >= 0]];
		vec3_t dir, delta, cross;
		float side;

		VectorSubtract(b->position, a->position, dir);
		VectorSubtract(point, a->position, delta);
		CrossProduct(dir, delta, cross);
		side = DotProduct(cross, surface->plane->normal);
		// Accept tiny roundoff near shared edges.
		if (side * side > DotProduct(dir, dir) * 0.000001f)
		{
			positive |= side > 0;
			negative |= side < 0;
			if (positive && negative)
				return false;
		}
	}
	return surface->numedges >= 3;
}

static void SV_TraceBrushSurface (const qmodel_t *model, const hull_t *hull,
	const vec3_t start, const vec3_t end, trace_t *trace)
{
	const mnode_t *node;
	vec3_t point;
	double from, to;
	float fraction;
	unsigned int i, first, last;
	qboolean back;

	// The point hull is a copy of the draw BSP. The other collision hulls
	// have expanded planes and do not carry draw face references.
	if (!model || hull != &model->hulls[0] || !trace->impact_node ||
		trace->impact_node > model->numnodes)
		return;
	node = &model->nodes[trace->impact_node - 1];
	if (!node->numsurfaces)
		return;

	// Use the actual intersection before the collision epsilon backs it up.
	from = DoublePrecisionDotProduct(node->plane->normal, start) - node->plane->dist;
	to = DoublePrecisionDotProduct(node->plane->normal, end) - node->plane->dist;
	if (from == to)
		return;
	fraction = from / (from - to);
	if (!(fraction >= 0 && fraction <= 1))
		return;
	VectorInterpolate(start, fraction, end, point);
	back = DotProduct(trace->plane.normal, node->plane->normal) < 0;
	first = q_max(node->firstsurface, (unsigned int)model->firstmodelsurface);
	last = q_min(node->firstsurface + node->numsurfaces,
		(unsigned int)(model->firstmodelsurface + model->nummodelsurfaces));
	for (i = first; i < last; ++i)
	{
		const msurface_t *surface = &model->surfaces[i];
		if (surface->plane != node->plane || !!(surface->flags & SURF_PLANEBACK) != back ||
			!SV_PointOnTraceSurface(model, surface, point))
			continue;
		trace->surface_id = i - model->firstmodelsurface + 1;
		trace->surface_name = surface->texinfo->texture->name;
		return;
	}
}

static void SV_TraceHull (hull_t *hull, vec3_t start, vec3_t end, trace_t *trace,
	unsigned int hitcontents, const qmodel_t *surfacemodel)
{
	SV_RecursiveHullCheck(hull, start, end, trace, hitcontents);
	if (surfacemodel)
		SV_TraceBrushSurface(surfacemodel, hull, start, end, trace);
}

/*
==================
SV_ClipMoveToEntity

Handles selection or creation of a clipping hull, and offseting (and
eventually rotation) of the end points
==================
*/
static trace_t SV_ClipMoveToEntityAt (edict_t *ent, vec3_t entorigin,
	vec3_t entangles, vec3_t entmins, vec3_t entmaxs, vec3_t start,
	vec3_t mins, vec3_t maxs, vec3_t end, unsigned int hitcontents, qboolean wantsurface)
{
	trace_t		trace;
	vec3_t		offset;
	vec3_t		start_l, end_l;
	hull_t		*hull;
	qmodel_t	*brushmodel = NULL;

// fill in a default trace
	memset (&trace, 0, sizeof(trace_t));
	trace.fraction = 1;
	trace.allsolid = true;
	VectorCopy (end, trace.endpos);

// get the clipping hull
	hull = SV_HullForEntityAtOrigin (ent, mins, maxs, entorigin,
		entmins, entmaxs, offset, &brushmodel);
	if (!wantsurface)
		brushmodel = NULL;

	VectorSubtract (start, offset, start_l);
	VectorSubtract (end, offset, end_l);

// trace a line through the apropriate clipping hull
	if ((ent->v.solid == SOLID_BSP || ent->v.solid == SOLID_EXT_BSPTRIGGER) && (entangles[0]||entangles[1]||entangles[2]) && qcvm->edicts != ent)	//don't rotate the world entity's collisions (its not networked, and some maps are buggy, resulting in screwed collisions)
	{
		if (qcvm->rotatingbmodelmode != ROTATINGBMODEL_DISABLED)
		{
#define DotProductTranspose(v,m,a) ((v)[0]*(m)[0][a] + (v)[1]*(m)[1][a] + (v)[2]*(m)[2][a])
			vec3_t axis[3], start_r, end_r, tmp;
			AngleVectors(entangles, axis[0], axis[1], axis[2]);
			VectorInverse(axis[1]);
			start_r[0] = DotProduct(start_l, axis[0]);
			start_r[1] = DotProduct(start_l, axis[1]);
			start_r[2] = DotProduct(start_l, axis[2]);
			end_r[0] = DotProduct(end_l, axis[0]);
			end_r[1] = DotProduct(end_l, axis[1]);
			end_r[2] = DotProduct(end_l, axis[2]);
			SV_TraceHull(hull, start_r, end_r, &trace, hitcontents, brushmodel);
			VectorCopy(trace.endpos, tmp);
			trace.endpos[0] = DotProductTranspose(tmp,axis,0);
			trace.endpos[1] = DotProductTranspose(tmp,axis,1);
			trace.endpos[2] = DotProductTranspose(tmp,axis,2);
			VectorCopy(trace.plane.normal, tmp);
			trace.plane.normal[0] = DotProductTranspose(tmp,axis,0);
			trace.plane.normal[1] = DotProductTranspose(tmp,axis,1);
			trace.plane.normal[2] = DotProductTranspose(tmp,axis,2);
		}
		else
		{
			if (!qcvm->warned_rotatingbmodel)
			{
				Con_Warning("%s(\"%s\") has angles set, but DP_SV_ROTATINGBMODEL is not enabled\n", (ent->v.solid == SOLID_EXT_BSPTRIGGER)?"SOLID_BSPTRIGGER":"SOLID_BSP", PR_GetString(ent->v.classname));
				qcvm->warned_rotatingbmodel = true;
			}
			SV_TraceHull(hull, start_l, end_l, &trace, hitcontents, brushmodel);
		}
	}
	else
		SV_TraceHull(hull, start_l, end_l, &trace, hitcontents, brushmodel);

// fix trace up by the offset
	if (trace.fraction != 1)
		VectorAdd (trace.endpos, offset, trace.endpos);

// did we clip the move?
	if (trace.fraction < 1 || trace.startsolid  )
	{
		trace.ent = ent;
		trace.hitbox = hull == &box_hull;
	}

	return trace;
}

trace_t SV_ClipMoveToEntity (edict_t *ent, vec3_t start, vec3_t mins, vec3_t maxs,
	vec3_t end, unsigned int hitcontents)
{
	return SV_ClipMoveToEntityAt(ent, ent->v.origin, ent->v.angles,
		ent->v.mins, ent->v.maxs, start, mins, maxs, end, hitcontents, false);
}

//===========================================================================

static const laggedentinfo_t *SV_LaggedPlayerState(const moveclip_t *clip,
	edict_t *touch, size_t slot)
{
	const laggedentinfo_t *acked, *best = NULL;
	client_t *target;
	double age, besttime = DBL_MAX, cutoff;
	size_t framenum, updatenum;

	if (!clip->laggedclient || !clip->laggedclient->frames ||
		!clip->laggedents ||
		slot >= clip->numlaggedents ||
		slot >= (size_t)svs.maxclients)
		return NULL;
	acked = &clip->laggedents[slot];
	if (!acked->present || acked->entnum != slot + 1 ||
		clip->laggedmaxrewind <= 0.0f || !isfinite(acked->sampletime))
		return NULL;

	target = &svs.clients[slot];
	if (!target->active || !target->spawned || target->edict != touch ||
		touch->free || target->antilag_epoch != acked->epoch ||
		(acked->solid != SOLID_BBOX && acked->solid != SOLID_SLIDEBOX) ||
		(touch->v.solid != SOLID_BBOX && touch->v.solid != SOLID_SLIDEBOX) ||
		touch->v.health <= 0.0f || (int)touch->v.deadflag != DEAD_NO)
		return NULL;

	age = qcvm->time - acked->sampletime;
	if (!isfinite(age) || age < 0.0 || age > SV_ANTILAG_MAX_HISTORY)
		return NULL;
	if (age <= clip->laggedmaxrewind)
		return acked;

	/* Pick the oldest real player update at or after the configured cutoff. */
	cutoff = qcvm->time - clip->laggedmaxrewind;
	for (framenum = 0; framenum < clip->laggedclient->numframes; framenum++)
	{
		const struct deltaframe_s *frame = &clip->laggedclient->frames[framenum];

		for (updatenum = 0; updatenum < frame->numlaggedplayers; updatenum++)
		{
			const laggedentinfo_t *candidate = &frame->laggedplayers[updatenum];

			if (candidate->entnum != slot + 1 ||
				!isfinite(candidate->sampletime) ||
				candidate->sampletime < cutoff ||
				candidate->sampletime > qcvm->time ||
				candidate->sampletime >= besttime)
				continue;
			best = candidate;
			besttime = candidate->sampletime;
		}
	}

	/* A remove, gap, or discontinuity falls back to current-world collision. */
	if (!best || !best->present || best->epoch != target->antilag_epoch ||
		(best->solid != SOLID_BBOX && best->solid != SOLID_SLIDEBOX))
		return NULL;
	return best;
}

unsigned int SV_FTEContents(int contents)
{
	switch (contents)
	{
	case CONTENTS_SOLID:
	case CONTENTS_ORIGIN: return 1;
	case CONTENTS_LAVA: return 0x8;
	case CONTENTS_SLIME: return 0x10;
	case CONTENTS_WATER: return 0x20;
	case CONTENTS_LADDER: return 0x4000;
	case CONTENTS_CLIP: return FTE_CONTENTS_PLAYERCLIP;
	case CONTENTS_CURRENT_0:
	case CONTENTS_CURRENT_90:
	case CONTENTS_CURRENT_180:
	case CONTENTS_CURRENT_270:
	case CONTENTS_CURRENT_UP:
	case CONTENTS_CURRENT_DOWN:
		return 0x40000u << (CONTENTS_CURRENT_0 - contents);
	case CONTENTS_SKY: return 0x80000000u;
	default: return 0;
	}
}

static unsigned int SV_EntityHitContents(const moveclip_t *clip, qboolean brush, qboolean corpse, float skin)
{
	if (skin < 0)
	{
		if (skin < CONTENTS_LADDER || !(clip->hitcontents & CONTENTMASK_FROMQ1((int)skin)))
			return 0;
		return ~CONTENTMASK_FROMQ1(CONTENTS_EMPTY);
	}
	if (clip->ftehitcontents && !brush)
		return clip->ftehitcontents & (corpse ? FTE_CONTENTS_CORPSE : FTE_CONTENTS_BODY) ?
			CONTENTMASK_FROMQ1(CONTENTS_SOLID) : 0;
	return clip->hitcontents;
}

/*
====================
SV_ClipToLinks

Mins and maxs enclose the entire area swept by the move
====================
*/
static void SV_ClipToLinks ( areanode_t *node, moveclip_t *clip )
{
	link_t		*l, *next;
	edict_t		*touch;
	trace_t		trace;

// touch linked edicts
	for (l = node->solid_edicts.next ; l != &node->solid_edicts ; l = next)
	{
		float *mins, *maxs;
		unsigned int hitcontents;

		next = l->next;
		touch = EDICT_FROM_AREA(l);
		if (touch->v.solid == SOLID_NOT)
			continue;
		if (touch == clip->passedict || touch == clip->lagowner)
			continue;
		/* QuakeC can change solidity without relinking, including temporarily
		 * around a trace. Ignore triggers without changing their area links. */
		if (touch->v.solid == SOLID_TRIGGER || touch->v.solid == SOLID_EXT_BSPTRIGGER)
			continue;

		if (clip->laggedents)
		{
			int entnum = NUM_FOR_EDICT(touch) - 1;
			if (entnum >= 0 && (size_t)entnum < clip->numlaggedents &&
				SV_LaggedPlayerState(clip, touch, (size_t)entnum))
				continue;
		}

		if (clip->type == MOVE_NOMONSTERS && touch->v.solid != SOLID_BSP)
			continue;

		if (clip->boxmins[0] > touch->v.absmax[0]
		|| clip->boxmins[1] > touch->v.absmax[1]
		|| clip->boxmins[2] > touch->v.absmax[2]
		|| clip->boxmaxs[0] < touch->v.absmin[0]
		|| clip->boxmaxs[1] < touch->v.absmin[1]
		|| clip->boxmaxs[2] < touch->v.absmin[2] )
			continue;

		if (clip->passedict && clip->passedict->v.size[0] && !touch->v.size[0])
			continue;	// points never interact

		if (!clip->ftehitcontents && pr_checkextension.value && clip->passedict)
		{
			//corpses are nonsolid to slidebox
			if (clip->passedict->v.solid == SOLID_SLIDEBOX && touch->v.solid == SOLID_EXT_CORPSE)
				continue;
			//corpses ignore slidebox or corpses
			if (clip->passedict->v.solid == SOLID_EXT_CORPSE && (touch->v.solid == SOLID_SLIDEBOX || touch->v.solid == SOLID_EXT_CORPSE))
				continue;
		}

	// might intersect, so do an exact clip
		if (clip->trace.allsolid)
			return;
		if (clip->passedict)
		{
		 	if (PROG_TO_EDICT(touch->v.owner) == clip->passedict)
				continue;	// don't clip against own missiles
			if (PROG_TO_EDICT(clip->passedict->v.owner) == touch)
				continue;	// don't clip against owner
		}

		hitcontents = SV_EntityHitContents(clip, touch->v.solid == SOLID_BSP,
			touch->v.solid == SOLID_EXT_CORPSE, touch->v.skin);
		if (!hitcontents)
			continue;
		mins = ((int)touch->v.flags & FL_MONSTER) ? clip->mins2 : clip->mins;
		maxs = ((int)touch->v.flags & FL_MONSTER) ? clip->maxs2 : clip->maxs;
		trace = SV_ClipMoveToEntityAt(touch, touch->v.origin, touch->v.angles,
			touch->v.mins, touch->v.maxs, clip->start, mins, maxs, clip->end,
			hitcontents, clip->wantsurface);
		if (touch->v.skin < 0 && trace.contents != CONTENTS_EMPTY)
			trace.contents = touch->v.skin;

		if (trace.allsolid || trace.startsolid ||
		trace.fraction < clip->trace.fraction)
		{
			trace.ent = touch;
		 	if (clip->trace.startsolid)
			{
				clip->trace = trace;
				clip->trace.startsolid = true;
			}
			else
				clip->trace = trace;
		}
		else if (trace.startsolid)
			clip->trace.startsolid = true;
	}

// recurse down both sides
	if (node->axis == -1)
		return;

	if ( clip->boxmaxs[node->axis] > node->dist )
		SV_ClipToLinks ( node->children[0], clip );
	if ( clip->boxmins[node->axis] < node->dist )
		SV_ClipToLinks ( node->children[1], clip );
}

static float SV_LerpLaggedAngle(float current, float old, float frac)
{
	float delta = anglemod(old - current + 180.0f) - 180.0f;
	return current + frac * delta;
}

static void SV_ClipToLaggedPlayers(moveclip_t *clip)
{
	const laggedentinfo_t *info;
	edict_t *touch;
	trace_t trace;
	vec3_t origin, angles, entmins, entmaxs;
	float *entangles, *mins, *maxs;
	size_t i;
	int j;

	for (i = 0; i < clip->numlaggedents; i++)
	{
		unsigned int hitcontents;

		if (clip->trace.allsolid)
			return;

		touch = EDICT_NUM((int)i + 1);
		info = SV_LaggedPlayerState(clip, touch, i);
		if (!info)
			continue;
		if (touch == clip->passedict || touch == clip->lagowner)
			continue;
		if (touch->v.solid == SOLID_TRIGGER || touch->v.solid == SOLID_EXT_BSPTRIGGER)
			continue;
		if (clip->type == MOVE_NOMONSTERS && touch->v.solid != SOLID_BSP)
			continue;

		/* sv_antilag_frac remains an explicit operator-controlled interpolation. */
		VectorInterpolate(touch->v.origin, clip->laggedfrac, info->origin, origin);
		VectorInterpolate(touch->v.mins, clip->laggedfrac, info->mins, entmins);
		VectorInterpolate(touch->v.maxs, clip->laggedfrac, info->maxs, entmaxs);
		entangles = touch->v.angles;
		if (touch->v.solid == SOLID_BSP || touch->v.solid == SOLID_EXT_BSPTRIGGER)
		{
			for (j = 0; j < 3; j++)
				angles[j] = SV_LerpLaggedAngle(touch->v.angles[j],
					info->angles[j], clip->laggedfrac);
			entangles = angles;
		}

		if (clip->boxmins[0] > origin[0] + entmaxs[0]
		|| clip->boxmins[1] > origin[1] + entmaxs[1]
		|| clip->boxmins[2] > origin[2] + entmaxs[2]
		|| clip->boxmaxs[0] < origin[0] + entmins[0]
		|| clip->boxmaxs[1] < origin[1] + entmins[1]
		|| clip->boxmaxs[2] < origin[2] + entmins[2])
			continue;

		if (clip->passedict && clip->passedict->v.size[0] && !touch->v.size[0])
			continue;

		if (!clip->ftehitcontents && pr_checkextension.value && clip->passedict)
		{
			if (clip->passedict->v.solid == SOLID_SLIDEBOX && touch->v.solid == SOLID_EXT_CORPSE)
				continue;
			if (clip->passedict->v.solid == SOLID_EXT_CORPSE &&
				(touch->v.solid == SOLID_SLIDEBOX || touch->v.solid == SOLID_EXT_CORPSE))
				continue;
		}

		if (clip->passedict)
		{
			if (PROG_TO_EDICT(touch->v.owner) == clip->passedict)
				continue;
			if (PROG_TO_EDICT(clip->passedict->v.owner) == touch)
				continue;
		}

		hitcontents = SV_EntityHitContents(clip, touch->v.solid == SOLID_BSP,
			touch->v.solid == SOLID_EXT_CORPSE, touch->v.skin);
		if (!hitcontents)
			continue;
		mins = ((int)touch->v.flags & FL_MONSTER) ? clip->mins2 : clip->mins;
		maxs = ((int)touch->v.flags & FL_MONSTER) ? clip->maxs2 : clip->maxs;
		trace = SV_ClipMoveToEntityAt(touch, origin, entangles, entmins,
			entmaxs, clip->start, mins, maxs, clip->end, hitcontents, clip->wantsurface);
		if (touch->v.skin < 0 && trace.contents != CONTENTS_EMPTY)
			trace.contents = touch->v.skin;

		if (trace.allsolid || trace.startsolid || trace.fraction < clip->trace.fraction)
		{
			trace.ent = touch;
			if (clip->trace.startsolid)
			{
				clip->trace = trace;
				clip->trace.startsolid = true;
			}
			else
				clip->trace = trace;
		}
		else if (trace.startsolid)
			clip->trace.startsolid = true;
	}
}

// The box SV_LinkEdict would give a networked entity. For a rotated brush model that's
// looser than its hull in places and tighter in others, but QC physics run in CSQC has
// to hit and miss the same things as on the server.
static void World_NetworkedBounds (const entity_t *ent, vec3_t absmin, vec3_t absmax)
{
	int i;

	if (ent->netstate.solidsize == ES_SOLID_BSP)
	{
		if ((ent->angles[0]||ent->angles[1]||ent->angles[2]) && qcvm->rotatingbmodelmode != ROTATINGBMODEL_DISABLED)
			World_RotatedBounds (ent->origin, ent->model->mins, ent->model->maxs, absmin, absmax);
		else
		{
			VectorAdd (ent->origin, ent->model->mins, absmin);
			VectorAdd (ent->origin, ent->model->maxs, absmax);
		}
	}
	else
	{
		absmax[0] = absmax[1] = ent->netstate.solidsize & 255;
		absmin[0] = absmin[1] = -absmax[0];
		absmin[2] = -(int)((ent->netstate.solidsize >>8) & 255);
		absmax[2] = (int)((ent->netstate.solidsize>>16) & 65535) - 32768;
		VectorAdd (ent->origin, absmin, absmin);
		VectorAdd (ent->origin, absmax, absmax);
	}
	for (i=0 ; i<3 ; i++)
	{
		absmin[i] -= 1;
		absmax[i] += 1;
	}
}

static void World_ClipToNetwork ( moveclip_t *clip )
{
	entity_t	*touch;
	trace_t		trace;
	vec3_t		absmin, absmax;
	int i, skip = World_NetworkedEntityNumber (clip->passedict);

	for (i=1,touch=cl.entities+1 ; i<cl.num_entities ; i++,touch++)
	{
		unsigned int hitcontents = clip->hitcontents;
		if (i == skip)
			continue;
		if (!touch->model)
			continue;

		if (touch->netstate.solidsize == ES_SOLID_NOT)
			continue;

		if (clip->type == MOVE_NOMONSTERS && touch->netstate.solidsize != ES_SOLID_BSP)
			continue;
		if (clip->ftehitcontents)
		{
			hitcontents = SV_EntityHitContents(clip,
				touch->netstate.solidsize == ES_SOLID_BSP && touch->model->type == mod_brush,
				false, touch->skinnum);
			if (!hitcontents)
				continue;
		}

		if (touch->netstate.solidsize == ES_SOLID_BSP && (touch->model->type != mod_brush || touch->model->needload))
			continue;	// no hulls to clip against

		// a hull can be solid outside of its model's bounds, so skip what the server would
		World_NetworkedBounds (touch, absmin, absmax);
		if (clip->boxmins[0] > absmax[0]
		|| clip->boxmins[1] > absmax[1]
		|| clip->boxmins[2] > absmax[2]
		|| clip->boxmaxs[0] < absmin[0]
		|| clip->boxmaxs[1] < absmin[1]
		|| clip->boxmaxs[2] < absmin[2] )
			continue;

	// might intersect, so do an exact clip
		if (clip->trace.allsolid)
			return;
/*		if (clip->passedict)
		{
			if (PROG_TO_EDICT(touch->v.owner) == clip->passedict)
				continue;	// don't clip against own missiles
			if (PROG_TO_EDICT(clip->passedict->v.owner) == touch)
				continue;	// don't clip against owner
		}
*/

		//:: trace = SV_ClipMoveToEntity (touch, clip->start, clip->mins, clip->maxs, clip->end);
		{
			vec3_t		offset;
			vec3_t		start_l, end_l;
			hull_t		*hull;
			const qmodel_t *surfacemodel = NULL;

		// fill in a default trace
			memset (&trace, 0, sizeof(trace_t));
			trace.fraction = 1;
			trace.allsolid = true;
			VectorCopy (clip->end, trace.endpos);

		// get the clipping hull
			//:: hull = SV_HullForEntity (ent, clip->mins, clip->maxs, offset);
			{
				vec3_t		size;
				if (touch->netstate.solidsize == ES_SOLID_BSP && touch->model && touch->model->type == mod_brush)
				{	// explicit hulls in the BSP model
					VectorSubtract (clip->maxs, clip->mins, size);
					if (size[0] < 3)
						hull = &touch->model->hulls[0];
					else if (size[0] <= 32)
						hull = &touch->model->hulls[1];
					else
						hull = &touch->model->hulls[2];
					if (clip->wantsurface)
						surfacemodel = touch->model;

			// calculate an offset value to center the origin
					VectorSubtract (hull->clip_mins, clip->mins, offset);
					VectorAdd (offset, touch->origin, offset);
				}
				else
				{	// create a temp hull from bounding box sizes
					vec3_t		hullmins, hullmaxs;
					vec3_t		touch_mins, touch_maxs;

					touch_maxs[0] = touch_maxs[1] = touch->netstate.solidsize & 255;
					touch_mins[0] = touch_mins[1] = -touch_maxs[0];
					touch_mins[2] = -(int)((touch->netstate.solidsize >>8) & 255);
					touch_maxs[2] = (int)((touch->netstate.solidsize>>16) & 65535) - 32768;

					VectorSubtract (touch_mins, clip->maxs, hullmins);
					VectorSubtract (touch_maxs, clip->mins, hullmaxs);
					hull = SV_HullForBox (hullmins, hullmaxs);

					VectorCopy (touch->origin, offset);
				}
			}

			VectorSubtract (clip->start, offset, start_l);
			VectorSubtract (clip->end, offset, end_l);

		// trace a line through the apropriate clipping hull
			if (touch->netstate.solidsize == ES_SOLID_BSP && (touch->angles[0]||touch->angles[1]||touch->angles[2]) && qcvm->rotatingbmodelmode != ROTATINGBMODEL_DISABLED)	//don't rotate the world entity's collisions (its not networked, and some maps are buggy, resulting in screwed collisions)
			{
		#define DotProductTranspose(v,m,a) ((v)[0]*(m)[0][a] + (v)[1]*(m)[1][a] + (v)[2]*(m)[2][a])
				vec3_t axis[3], start_r, end_r, tmp;
				AngleVectors(touch->angles, axis[0], axis[1], axis[2]);
				VectorInverse(axis[1]);
				start_r[0] = DotProduct(start_l, axis[0]);
				start_r[1] = DotProduct(start_l, axis[1]);
				start_r[2] = DotProduct(start_l, axis[2]);
				end_r[0] = DotProduct(end_l, axis[0]);
				end_r[1] = DotProduct(end_l, axis[1]);
				end_r[2] = DotProduct(end_l, axis[2]);
					SV_TraceHull(hull, start_r, end_r, &trace, hitcontents, surfacemodel);
				VectorCopy(trace.endpos, tmp);
				trace.endpos[0] = DotProductTranspose(tmp,axis,0);
				trace.endpos[1] = DotProductTranspose(tmp,axis,1);
				trace.endpos[2] = DotProductTranspose(tmp,axis,2);
				VectorCopy(trace.plane.normal, tmp);
				trace.plane.normal[0] = DotProductTranspose(tmp,axis,0);
				trace.plane.normal[1] = DotProductTranspose(tmp,axis,1);
				trace.plane.normal[2] = DotProductTranspose(tmp,axis,2);
			}
			else
					SV_TraceHull(hull, start_l, end_l, &trace, hitcontents, surfacemodel);

		// fix trace up by the offset
			if (trace.fraction != 1)
				VectorAdd (trace.endpos, offset, trace.endpos);

		// did we clip the move?
			if (trace.fraction < 1 || trace.startsolid)
				trace.hitbox = hull == &box_hull;

		}

		if (trace.contents == CONTENTS_SOLID && touch->skinnum < 0)
			trace.contents = touch->skinnum;
		if (trace.contents < CONTENTS_LADDER || trace.contents > 0 ||
			(!(CONTENTMASK_FROMQ1(trace.contents) & hitcontents) && !clip->ftehitcontents))
			continue;

		if (trace.allsolid || trace.startsolid ||
		trace.fraction < clip->trace.fraction)
		{
			trace.ent = qcvm->edicts;	// engine-networked entities have no QC edict
			trace.entnum = i;
			if (clip->trace.startsolid)
			{
				clip->trace = trace;
				clip->trace.startsolid = true;
			}
			else
				clip->trace = trace;
		}
		else if (trace.startsolid)
			clip->trace.startsolid = true;
	}
}

/*
==================
SV_MoveBounds
==================
*/
void SV_MoveBounds (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, vec3_t boxmins, vec3_t boxmaxs)
{
#if 0
// debug to test against everything
boxmins[0] = boxmins[1] = boxmins[2] = -9999;
boxmaxs[0] = boxmaxs[1] = boxmaxs[2] = 9999;
#else
	int		i;

	for (i=0 ; i<3 ; i++)
	{
		if (end[i] > start[i])
		{
			boxmins[i] = start[i] + mins[i] - 1;
			boxmaxs[i] = end[i] + maxs[i] + 1;
		}
		else
		{
			boxmins[i] = end[i] + mins[i] - 1;
			boxmaxs[i] = start[i] + maxs[i] + 1;
		}
	}
#endif
}

/*
==================
SV_Move
==================
*/
trace_t SV_Move (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int type,
	edict_t *passedict)
{
	return SV_MoveWithLagOwner(start, mins, maxs, end, type, passedict, passedict, false);
}

trace_t SV_MoveWithLagOwner (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end,
	int type, edict_t *passedict, edict_t *lagowner, qboolean wantsurface)
{
	moveclip_t	clip;
	edict_t		*world = qcvm->edicts;
	const eval_t *mask = (!qcvm->nogameaccess && passedict) ?
		GetEdictFieldValue(passedict, qcvm->extfields.hitcontentsmaski) : NULL;
	int			i;

	memset ( &clip, 0, sizeof ( moveclip_t ) );

	if (type & MOVE_HITALLCONTENTS)
		clip.hitcontents = ~CONTENTMASK_FROMQ1(CONTENTS_EMPTY);
	else if (mask && mask->_int)
	{
		clip.ftehitcontents = (unsigned int)mask->_int;
		for (i = CONTENTS_LADDER; i <= CONTENTS_SOLID; i++)
			if (clip.ftehitcontents & SV_FTEContents(i))
				clip.hitcontents |= CONTENTMASK_FROMQ1(i);
		// Quake BSP uses one clip type for both players and monsters.
		if (clip.ftehitcontents & FTE_CONTENTS_MONSTERCLIP)
			clip.hitcontents |= CONTENTMASK_FROMQ1(CONTENTS_CLIP);
	}
	else
		clip.hitcontents = CONTENTMASK_ANYSOLID;

// clip to world
	clip.trace = SV_ClipMoveToEntityAt(world, world->v.origin, world->v.angles,
		world->v.mins, world->v.maxs, start, mins, maxs, end, clip.hitcontents, wantsurface);

	clip.start = start;
	clip.end = end;
	clip.mins = mins;
	clip.maxs = maxs;
	clip.type = type&3;
	clip.wantsurface = wantsurface;
	clip.passedict = passedict;
	clip.lagowner = (type & MOVE_LAGGED) ? lagowner : passedict;
	if ((type & MOVE_LAGGED) && sv_antilag.value > 0 && qcvm == &sv.qcvm && lagowner)
	{
		int entnum = NUM_FOR_EDICT(lagowner);
		if (entnum > 0 && entnum <= svs.maxclients)
		{
			client_t *client = &svs.clients[entnum - 1];
			float maxrewind = SV_AntilagMaxRewind();
			float frac = SV_AntilagFrac();
			if (client->active && client->spawned && client->edict == lagowner &&
				client->numlaggedents && maxrewind > 0.0f && frac > 0.0f)
			{
				clip.laggedclient = client;
				clip.laggedents = client->laggedents;
				clip.numlaggedents = q_min(client->numlaggedents, (size_t)svs.maxclients);
				clip.laggedfrac = frac;
				clip.laggedmaxrewind = maxrewind;
			}
		}
	}

	if ((type & ~MOVE_LAGGED) == MOVE_MISSILE)
	{
		for (i=0 ; i<3 ; i++)
		{
			clip.mins2[i] = -15;
			clip.maxs2[i] = 15;
		}
	}
	else
	{
		VectorCopy (mins, clip.mins2);
		VectorCopy (maxs, clip.maxs2);
	}

// create the bounding box of the entire move
	SV_MoveBounds ( start, clip.mins2, clip.maxs2, end, clip.boxmins, clip.boxmaxs );

// clip to entities
	SV_ClipToLinks ( qcvm->areanodes, &clip );
	if (clip.laggedents)
		SV_ClipToLaggedPlayers(&clip);

	if (qcvm == &cl.qcvm)
		World_ClipToNetwork(&clip);

	return clip.trace;
}

/*
==================
SV_DropToFloor

Moves ent down onto the floor. Returns false, leaving it in place, if there is
none within 256 units or it is stuck in solid. From vkQuake ebefe83.
==================
*/
qboolean SV_DropToFloor (edict_t *ent)
{
	vec3_t	end;
	trace_t	trace;

	VectorCopy (ent->v.origin, end);
	end[2] -= 256;

	trace = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, end, MOVE_NORMAL, ent);

	if (trace.fraction == 1 || trace.allsolid)
		return false;

	// Original maps rely on dropping out of solid, but the FTE hull walk can also
	// cross adjoining solid leaves into a different room (vkQuake #787). For
	// ambiguous spawns, keep Quake's decision about escaping the world.
	if (trace.startsolid)
	{
		edict_t		*world = qcvm->edicts;
		qmodel_t	*brushmodel = NULL;
		hull_t		*hull;
		vec3_t		offset, start_l, end_l;
		trace_t		worldtrace;

		hull = SV_HullForEntityAtOrigin (world, ent->v.mins, ent->v.maxs, world->v.origin,
			world->v.mins, world->v.maxs, offset, &brushmodel);
		VectorSubtract (ent->v.origin, offset, start_l);
		VectorSubtract (end, offset, end_l);

		memset (&worldtrace, 0, sizeof(worldtrace));
		worldtrace.fraction = 1;
		worldtrace.allsolid = true;
		SV_SlowRecursiveHullCheck (hull, hull->firstclipnode, 0, 1, start_l, end_l, &worldtrace);
		if (worldtrace.allsolid)
			return false;
	}

	VectorCopy (trace.endpos, ent->v.origin);
	SV_LinkEdict (ent, false);
	ent->v.flags = (int)ent->v.flags | FL_ONGROUND;
	if (trace.ent)
		ent->v.groundentity = EDICT_TO_PROG(trace.ent);
	SV_PushCache_RefreshEdict (ent);
	return true;
}
