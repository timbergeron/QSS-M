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
//r_sprite.c -- sprite model rendering

#include "quakedef.h"

/*
================
R_GetSpriteFrame
================
*/
mspriteframe_t *R_GetSpriteFrame (entity_t *currentent)
{
	msprite_t		*psprite;
	mspritegroup_t	*pspritegroup;
	mspriteframe_t	*pspriteframe;
	int				i, numframes, frame;
	float			*pintervals, fullinterval, targettime, time;

	psprite = (msprite_t *) currentent->model->cache.data;
	frame = currentent->frame;

	if ((frame >= psprite->numframes) || (frame < 0))
	{
		Con_DPrintf ("R_DrawSprite: no such frame %d for '%s'\n", frame, currentent->model->name);
		frame = 0;
	}

	if (psprite->frames[frame].type == SPR_SINGLE)
	{
		pspriteframe = psprite->frames[frame].frameptr;
	}
	else if (psprite->frames[frame].type == SPR_ANGLED)
	{
		// erysdren - angled sprites code backported from FTEQW
		vec3_t axis[3];
		AngleVectors(currentent->angles, axis[0], axis[1], axis[2]);
		{
			float f = DotProduct(vpn, axis[0]);
			float r = DotProduct(vright, axis[0]);
			float ang = atan2(r, f);
			float slice;
			int dir;

			pspritegroup = (mspritegroup_t *)psprite->frames[frame].frameptr;
			numframes = pspritegroup->numframes;

			// map the yaw difference onto 0..numframes, biased by half a slice so
			// each frame is centred on its own direction. any positive count works.
			slice = isfinite(ang) ? ((ang + M_PI) / (2 * M_PI)) * numframes + 0.5f : 0;
			dir = (int)slice % numframes;	// slice is in [0, numframes], so this stays in range

			pspriteframe = pspritegroup->frames[dir];
		}
	}
	else
	{
		pspritegroup = (mspritegroup_t *)psprite->frames[frame].frameptr;
		pintervals = pspritegroup->intervals;
		numframes = pspritegroup->numframes;
		fullinterval = pintervals[numframes-1];

		time = cl.time + currentent->syncbase;

	// the loader guarantees the intervals are positive and finite, but a legally
	// tiny one makes time/fullinterval exceed int range, and that conversion is
	// undefined. fmodf has no such trap.
		targettime = fmodf (time, fullinterval);
		if (targettime < 0)	// fmodf takes the sign of the dividend
			targettime += fullinterval;

		for (i = 0; i < (numframes-1); i++)
		{
			if (pintervals[i] > targettime)
				break;
		}

		pspriteframe = pspritegroup->frames[i];
	}

	return pspriteframe;
}

typedef struct spritevert_s
{
	float	xyz[3];
	float	st[2];
	GLubyte	rgba[4];
} spritevert_t;

#define SPRITE_BATCH_MAX 512

static spritevert_t		sprite_batch_verts[SPRITE_BATCH_MAX * 4];
static qboolean			sprite_batch_active;
static int				sprite_batch_count;
static gltexture_t		*sprite_batch_tex;
static qboolean			sprite_batch_blend;
static qboolean			sprite_batch_additive;
static qboolean			sprite_batch_oriented;
static float			sprite_batch_alpharef;

void R_BeginSpriteBatch (void)
{
	sprite_batch_active = true;
	sprite_batch_count = 0;
	sprite_batch_tex = NULL;
}

void R_FlushSpriteBatch (void)
{
	int i, nverts;

	if (!sprite_batch_count)
		return;

	if (sprite_batch_oriented)
		GL_PolygonOffset (OFFSET_DECAL);

	GL_DisableMultitexture ();
	GL_Bind (sprite_batch_tex);
	glEnable (GL_ALPHA_TEST);
	glAlphaFunc (GL_GREATER, sprite_batch_alpharef);

	if (sprite_batch_blend)
	{
		glDepthMask (GL_FALSE);
		glEnable (GL_BLEND);
		if (sprite_batch_additive)
			glBlendFunc (GL_SRC_ALPHA, GL_ONE);
		else
			glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}

	nverts = sprite_batch_count * 4;
	glBegin (GL_TRIANGLES); // preserve diagonal triangle edges for r_showtris
	for (i = 0; i < nverts; i += 4)
	{
		const spritevert_t *v = &sprite_batch_verts[i];
		glColor4ubv (v[0].rgba);
		glTexCoord2fv (v[0].st);
		glVertex3fv (v[0].xyz);
		glTexCoord2fv (v[1].st);
		glVertex3fv (v[1].xyz);
		glTexCoord2fv (v[2].st);
		glVertex3fv (v[2].xyz);
		glTexCoord2fv (v[0].st);
		glVertex3fv (v[0].xyz);
		glTexCoord2fv (v[2].st);
		glVertex3fv (v[2].xyz);
		glTexCoord2fv (v[3].st);
		glVertex3fv (v[3].xyz);
	}
	glEnd ();

	glDisable (GL_ALPHA_TEST);
	glAlphaFunc (GL_GREATER, 0.666f);

	if (sprite_batch_blend)
	{
		glDepthMask (GL_TRUE);
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDisable (GL_BLEND);
	}

	glColor4f (1, 1, 1, 1);

	if (sprite_batch_oriented)
		GL_PolygonOffset (OFFSET_NONE);

	sprite_batch_count = 0;
	sprite_batch_tex = NULL;
}

void R_EndSpriteBatch (void)
{
	R_FlushSpriteBatch ();
	sprite_batch_active = false;
}

/*
=================
R_DrawSpriteModel -- johnfitz -- rewritten: now supports all orientations
=================
*/
void R_DrawSpriteModel (entity_t *e)
{
	vec3_t			v_forward, v_right, v_up;
	msprite_t		*psprite;
	mspriteframe_t	*frame;
	float			*s_up, *s_right;
	float			angle, sr, cr;
	float			scale = ENTSCALE_DECODE(e->netstate.scale);
	float			entalpha = ENTALPHA_DECODE(e->alpha);
	float			alpharef;
	qboolean		blend, additive, oriented;
	GLubyte			rgba[4];
	spritevert_t	*v;
	float			down, up, left, right;

	if (entalpha <= 0.0f)
		return;

	// advance the rotation before culling, like R_SetupAliasFrame does, so an
	// offscreen sprite's spin keeps running instead of popping when it returns
	if (e->model && CL_ApplyModelRotation(e, e->angles, host_frametime)) // woods #clmrotate
	{
		e->effects &= ~EF_ROTATE; // EF_ROTATE already cleared server-side, but if mapper forgot
	}

	// the viewmodel sits on top of the camera, where the frustum planes all meet,
	// so culling it is meaningless. R_DrawAliasModel skips it for the same reason.
	psprite = (msprite_t *) e->model->cache.data;
	if (e != &cl.viewent &&
		(!(e->csqc_renderflags & CSQC_RENDER_AXIS) || psprite->type == SPR_ORIENTED) &&
		R_CullModelForEntity (e)) // woods #spriteharden
		return;

	frame = R_GetSpriteFrame (e);

	switch(psprite->type)
	{
	case SPR_VP_PARALLEL_UPRIGHT: //faces view plane, up is towards the heavens
		v_up[0] = 0;
		v_up[1] = 0;
		v_up[2] = 1;
		CrossProduct(vpn, v_up, v_right);
		VectorNormalizeFast(v_right);
		s_up = v_up;
		s_right = v_right;
		break;
	case SPR_FACING_UPRIGHT: //faces camera origin, up is towards the heavens
		VectorSubtract(e->origin, r_origin, v_forward);
		v_forward[2] = 0;
		VectorNormalizeFast(v_forward);
		v_right[0] = v_forward[1];
		v_right[1] = -v_forward[0];
		v_right[2] = 0;
		v_up[0] = 0;
		v_up[1] = 0;
		v_up[2] = 1;
		s_up = v_up;
		s_right = v_right;
		break;
	case SPR_VP_PARALLEL: //faces view plane, up is towards the top of the screen
		s_up = vup;
		s_right = vright;
		break;
	case SPR_ORIENTED: //pitch yaw roll are independent of camera
		if (e->csqc_renderflags & CSQC_RENDER_AXIS)
		{
			VectorScale(e->csqc_axis[1], -1, v_right);
			VectorCopy(e->csqc_axis[2], v_up);
		}
		else
			AngleVectors (e->angles, v_forward, v_right, v_up);
		s_up = v_up;
		s_right = v_right;
		break;
	case SPR_VP_PARALLEL_ORIENTED: //faces view plane, but obeys roll value
		if (e->csqc_renderflags & CSQC_RENDER_AXIS)
		{
			vec3_t angles;
			VectorAngles(e->csqc_axis[0], e->csqc_axis[2], angles);
			angle = angles[ROLL] * M_PI_DIV_180;
		}
		else
			angle = e->angles[ROLL] * M_PI_DIV_180;
		sr = sin(angle);
		cr = cos(angle);
		v_right[0] = vright[0] * cr + vup[0] * sr;
		v_right[1] = vright[1] * cr + vup[1] * sr;
		v_right[2] = vright[2] * cr + vup[2] * sr;
		v_up[0] = vright[0] * -sr + vup[0] * cr;
		v_up[1] = vright[1] * -sr + vup[1] * cr;
		v_up[2] = vright[2] * -sr + vup[2] * cr;
		s_up = v_up;
		s_right = v_right;
		break;
	default:
		return;
	}

	oriented = (psprite->type == SPR_ORIENTED);
	additive = (e->effects & EF_ADDITIVE) != 0;
	blend = (frame->gltexture->flags & TEXPREF_ALPHA) || entalpha < 1.0f || additive;
	alpharef = 0.1f * entalpha;

	if (sprite_batch_count > 0 &&
		(sprite_batch_count >= SPRITE_BATCH_MAX ||
		sprite_batch_tex != frame->gltexture ||
		sprite_batch_blend != blend ||
		sprite_batch_additive != additive ||
		sprite_batch_oriented != oriented ||
		sprite_batch_alpharef != alpharef))
	{
		R_FlushSpriteBatch ();
	}

	if (sprite_batch_count == 0)
	{
		sprite_batch_tex = frame->gltexture;
		sprite_batch_blend = blend;
		sprite_batch_additive = additive;
		sprite_batch_oriented = oriented;
		sprite_batch_alpharef = alpharef;
	}

	rgba[0] = (GLubyte)(CLAMP(0.0f, e->netstate.colormod[0] * (1.0f / 32.0f), 1.0f) * 255.0f + 0.5f);
	rgba[1] = (GLubyte)(CLAMP(0.0f, e->netstate.colormod[1] * (1.0f / 32.0f), 1.0f) * 255.0f + 0.5f);
	rgba[2] = (GLubyte)(CLAMP(0.0f, e->netstate.colormod[2] * (1.0f / 32.0f), 1.0f) * 255.0f + 0.5f);
	rgba[3] = (GLubyte)(CLAMP(0.0f, entalpha, 1.0f) * 255.0f + 0.5f);

	down = frame->down * scale;
	up = frame->up * scale;
	left = frame->left * scale;
	right = frame->right * scale;

	v = &sprite_batch_verts[sprite_batch_count * 4];

	v[0].xyz[0] = e->origin[0] + down * s_up[0] + left * s_right[0];
	v[0].xyz[1] = e->origin[1] + down * s_up[1] + left * s_right[1];
	v[0].xyz[2] = e->origin[2] + down * s_up[2] + left * s_right[2];
	v[0].st[0] = 0.0f;
	v[0].st[1] = frame->tmax;
	memcpy (v[0].rgba, rgba, 4);

	v[1].xyz[0] = e->origin[0] + up * s_up[0] + left * s_right[0];
	v[1].xyz[1] = e->origin[1] + up * s_up[1] + left * s_right[1];
	v[1].xyz[2] = e->origin[2] + up * s_up[2] + left * s_right[2];
	v[1].st[0] = 0.0f;
	v[1].st[1] = 0.0f;
	memcpy (v[1].rgba, rgba, 4);

	v[2].xyz[0] = e->origin[0] + up * s_up[0] + right * s_right[0];
	v[2].xyz[1] = e->origin[1] + up * s_up[1] + right * s_right[1];
	v[2].xyz[2] = e->origin[2] + up * s_up[2] + right * s_right[2];
	v[2].st[0] = frame->smax;
	v[2].st[1] = 0.0f;
	memcpy (v[2].rgba, rgba, 4);

	v[3].xyz[0] = e->origin[0] + down * s_up[0] + right * s_right[0];
	v[3].xyz[1] = e->origin[1] + down * s_up[1] + right * s_right[1];
	v[3].xyz[2] = e->origin[2] + down * s_up[2] + right * s_right[2];
	v[3].st[0] = frame->smax;
	v[3].st[1] = frame->tmax;
	memcpy (v[3].rgba, rgba, 4);

	sprite_batch_count++;

	if (!sprite_batch_active)
		R_FlushSpriteBatch ();
}

/*
==============================================================================

SIMPLE ITEMS -- woods #simpleitems

Draws pickups as flat icons instead of their 3D models. Icon names, size and
placement follow ezQuake, so the simple_*.tga files that come with nQuake work
unchanged. Pickups without an installed icon use the built-in ones (drawn in
Misc/simpleitems), and keep their model if that is missing too.

Icons have soft edges, so the entity code sends them through the translucent
pass: the opaque pass draws sprites before doors and lifts, which would then
paint over an icon standing in front of them.

==============================================================================
*/

cvar_t	gl_simpleitems = {"gl_simpleitems", "0", CVAR_ARCHIVE};
cvar_t	gl_simpleitems_size = {"gl_simpleitems_size", "16", CVAR_ARCHIVE};

#define SIMPLEITEM_MAXSKINS 3

// Only known pickups can be replaced: never players, projectiles or world brushes.
static const struct
{
	const char	*model;
	int			numskins;
} simpleitems[] =
{
	{"maps/b_batt0.bsp", 1},
	{"maps/b_batt1.bsp", 1},
	{"maps/b_bh10.bsp", 1},
	{"maps/b_bh25.bsp", 1},
	{"maps/b_bh100.bsp", 1},
	{"maps/b_nail0.bsp", 1},
	{"maps/b_nail1.bsp", 1},
	{"maps/b_rock0.bsp", 1},
	{"maps/b_rock1.bsp", 1},
	{"maps/b_shell0.bsp", 1},
	{"maps/b_shell1.bsp", 1},
	{"progs/armor.mdl", 3},
	{"progs/backpack.mdl", 1},
	{"progs/g_light.mdl", 1},
	{"progs/g_nail.mdl", 1},
	{"progs/g_nail2.mdl", 1},
	{"progs/g_rock.mdl", 1},
	{"progs/g_rock2.mdl", 1},
	{"progs/g_shot.mdl", 1},
	{"progs/invisibl.mdl", 1},
	{"progs/invulner.mdl", 1},
	{"progs/quaddama.mdl", 1},
	{"progs/suit.mdl", 1},
};

static gltexture_t	*simpleitem_textures[Q_COUNTOF(simpleitems)][SIMPLEITEM_MAXSKINS];
static qboolean		simpleitems_loaded;

/*
================
R_SimpleItemIndex -- position in simpleitems[], or -1
================
*/
static int R_SimpleItemIndex (qmodel_t *m)
{
	int want_gen = mod_generation + 1;

	if (m->renderflags_modgen != want_gen)
	{
		m->renderflags_modgen = want_gen;
		m->renderflags = 0;
	}
	if (!(m->renderflags & MOD_RFLAG_SIMPLEITEM_TESTED))
	{
		unsigned int i, item = 0;

		for (i = 0; i < Q_COUNTOF(simpleitems); i++)
			if (!strcmp (m->name, simpleitems[i].model))
			{
				item = i + 1;
				break;
			}
		m->renderflags |= MOD_RFLAG_SIMPLEITEM_TESTED | (item << MOD_RFLAG_SIMPLEITEM_SHIFT);
	}
	return (int)(m->renderflags >> MOD_RFLAG_SIMPLEITEM_SHIFT) - 1;
}

/*
================
R_InvalidateSimpleItems -- the texture manager has already freed the icons
================
*/
void R_InvalidateSimpleItems (void)
{
	memset (simpleitem_textures, 0, sizeof(simpleitem_textures));
	simpleitems_loaded = false;
}

/*
================
R_EnsureSimpleItems -- loads the icons, once per game directory
================
*/
void R_EnsureSimpleItems (void)
{
	char	base[MAX_QPATH], path[MAX_QPATH];
	int		i, skin;

	if (simpleitems_loaded || !gl_simpleitems.value)
		return;
	simpleitems_loaded = true;

	for (i = 0; i < (int)Q_COUNTOF(simpleitems); i++)
	{
		const char *dir = !strncmp (simpleitems[i].model, "maps/", 5) ? "bmodels" : "models";

		COM_StripExtension (COM_SkipPath (simpleitems[i].model), base, sizeof(base));
		for (skin = 0; skin < simpleitems[i].numskins; skin++)
		{
			const unsigned flags = TEXPREF_ALLOWMISSING | TEXPREF_ALPHA | TEXPREF_MIPMAP | TEXPREF_CLAMP | TEXPREF_NOPICMIP;
			gltexture_t *tex;

			q_snprintf (path, sizeof(path), "textures/%s/simple_%s_%d", dir, base, skin);
			tex = TexMgr_LoadImage (NULL, path, 0, 0, SRC_EXTERNAL, NULL, path, 0, flags);
			if (!tex)
			{
				q_snprintf (path, sizeof(path), "textures/simple_%s_%d", base, skin);
				tex = TexMgr_LoadImage (NULL, path, 0, 0, SRC_EXTERNAL, NULL, path, 0, flags);
			}
			if (!tex) // built-in icon from qssm.pak; a separate path, so installed ones always win
			{
				q_snprintf (path, sizeof(path), "textures/simpleitems/simple_%s_%d", base, skin);
				tex = TexMgr_LoadImage (NULL, path, 0, 0, SRC_EXTERNAL, NULL, path, 0, flags);
			}
			simpleitem_textures[i][skin] = tex;
		}
	}
}

/*
================
R_SimpleItems_f -- toggling rescans, so newly installed icons are picked up
================
*/
static void R_SimpleItems_f (cvar_t *var)
{
	int i, skin, count = 0;

	for (i = 0; i < (int)Q_COUNTOF(simpleitems); i++)
		for (skin = 0; skin < SIMPLEITEM_MAXSKINS; skin++)
			if (simpleitem_textures[i][skin])
				TexMgr_FreeTexture (simpleitem_textures[i][skin]);
	R_InvalidateSimpleItems ();

	if (!var->value || !cl.worldmodel)
		return; // R_NewMap loads them
	R_EnsureSimpleItems ();
	for (i = 0; i < (int)Q_COUNTOF(simpleitems); i++)
		for (skin = 0; skin < SIMPLEITEM_MAXSKINS; skin++)
			count += simpleitem_textures[i][skin] != NULL;
	if (!count)
		Con_Printf ("no simple item icons found (textures/models/simple_*, textures/bmodels/simple_*)\n");
}

void R_InitSimpleItems (void)
{
	Cvar_RegisterVariable (&gl_simpleitems);
	Cvar_SetCallback (&gl_simpleitems, R_SimpleItems_f);
	Cvar_RegisterVariable (&gl_simpleitems_size);
}

/*
================
R_SimpleItemTexture

The icon that replaces this entity's model, or NULL to draw the model. Every
pass that draws or shadows entity models must agree on this.
================
*/
gltexture_t *R_SimpleItemTexture (entity_t *e)
{
	int item, skin = 0;

	if (!gl_simpleitems.value || !simpleitems_loaded || !r_refdef.drawworld)
		return NULL;
	if (!e->model || (e->model->type != mod_alias && e->model->type != mod_brush))
		return NULL;
	// held, attached or posed by a mod: not a pickup lying in the world
	if (e == &cl.viewent || (e->eflags & EFLAGS_VIEWMODEL) || e->netstate.tagentity ||
		(e->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_AXIS)))
		return NULL;
	if ((item = R_SimpleItemIndex (e->model)) < 0)
		return NULL;
	if (e->model->type == mod_alias)
	{
		skin = e->skinnum;
		if (skin < 0 || skin >= simpleitems[item].numskins)
			return NULL; // a mod's own variant: don't show it as a different item
	}
	return simpleitem_textures[item][skin];
}

/*
================
R_SimpleItemCenter

Middle of the icon, which is what sorting and water checks must use: the model
it replaces can be elsewhere. Returns half the icon's width.
================
*/
float R_SimpleItemCenter (entity_t *e, vec3_t org)
{
	float	scale = ENTSCALE_DECODE(e->netstate.scale);
	float	size = CLAMP(1.0f, gl_simpleitems_size.value, 16.0f) * scale;

	VectorCopy (e->origin, org);
	if (e->model->type == mod_brush)
	{
		// item boxes have their origin at a corner, so use the middle of the box
		vec3_t	angles, forward, side, vertical;

		angles[PITCH] = angles[ROLL] = 0;
		angles[YAW] = e->angles[YAW];
		AngleVectors (angles, forward, side, vertical);
		VectorMA (org, 0.5f * scale * (e->model->mins[0] + e->model->maxs[0]), forward, org);
		VectorMA (org, -0.5f * scale * (e->model->mins[1] + e->model->maxs[1]), side, org);
	}
	org[2] += size; // stand on the floor
	return size;
}

/*
================
R_ViewingSimpleItem -- is a pickup with an icon in view, whether or not icons are on
================
*/
qboolean R_ViewingSimpleItem (void)
{
	int i;

	if (cls.state != ca_connected || cls.signon != SIGNONS || !cl.worldmodel || !r_drawentities.value)
		return false;
	for (i = 0; i < cl_numvisedicts; i++)
	{
		entity_t *e = cl_visedicts[i];

		if (e->model && !e->model->needload && e != &cl.viewent && !(e->eflags & EFLAGS_VIEWMODEL) &&
			R_SimpleItemIndex (e->model) >= 0 && !R_CullModelForEntity (e))
			return true;
	}
	return false;
}

static void R_EmitSimpleItem (vec3_t org, vec3_t up, vec3_t right, float size)
{
	static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}; // up, right
	vec3_t	point;
	int		i;

	glBegin (GL_QUADS);
	for (i = 0; i < 4; i++)
	{
		VectorMA (org, corners[i][0] * size, up, point);
		VectorMA (point, corners[i][1] * size, right, point);
		glTexCoord2f (corners[i][1] * 0.5f + 0.5f, 0.5f - corners[i][0] * 0.5f);
		glVertex3fv (point);
	}
	glEnd ();
}

/*
================
R_DrawSimpleItem
================
*/
void R_DrawSimpleItem (entity_t *e, gltexture_t *tex)
{
	vec3_t	org, up, right, mins, maxs;
	float	size = R_SimpleItemCenter (e, org);
	float	alpha = ENTALPHA_DECODE(e->alpha);
	int		i;

	if (alpha <= 0.0f)
		return;

	for (i = 0; i < 3; i++)
	{
		mins[i] = org[i] - size * 1.5f; // covers the corners at any view angle
		maxs[i] = org[i] + size * 1.5f;
	}
	if (R_CullBox (mins, maxs))
		return;

	// face the view plane, but ignore view roll
	right[0] = vpn[1];
	right[1] = -vpn[0];
	right[2] = 0;
	if (DotProduct (right, right) < 1e-6f)
	{
		VectorCopy (vright, right);
		VectorCopy (vup, up);
	}
	else
	{
		VectorNormalize (right);
		CrossProduct (right, vpn, up);
		if (DotProduct (right, vright) < 0) // mirrored view
			VectorScale (right, -1, right);
	}

	GL_DisableMultitexture ();
	GL_Bind (tex);
	glDisable (GL_CULL_FACE);
	glEnable (GL_BLEND);
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glEnable (GL_ALPHA_TEST);
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glColor4f (e->netstate.colormod[0] / 32.0f, e->netstate.colormod[1] / 32.0f,
		e->netstate.colormod[2] / 32.0f, alpha); // clamped to 1, as for sprites

	if (alpha >= 1.0f)
	{
		// the solid part writes depth, so particles behind it stay behind it
		glAlphaFunc (GL_GREATER, 0.9f);
		R_EmitSimpleItem (org, up, right, size);
		glDepthMask (GL_FALSE);
		glAlphaFunc (GL_LEQUAL, 0.9f);
		R_EmitSimpleItem (org, up, right, size);
	}
	else
	{
		glDepthMask (GL_FALSE);
		glAlphaFunc (GL_GREATER, 0.0f);
		R_EmitSimpleItem (org, up, right, size);
	}

	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glDepthMask (GL_TRUE);
	glDisable (GL_ALPHA_TEST);
	glAlphaFunc (GL_GREATER, 0.666f);
	glDisable (GL_BLEND);
	if (gl_cull.value)
		glEnable (GL_CULL_FACE);
	glColor4f (1, 1, 1, 1);
}
