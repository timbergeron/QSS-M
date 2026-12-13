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
// r_light.c

#include "quakedef.h"

extern cvar_t r_flatlightstyles; //johnfitz
extern cvar_t r_dynamic;
extern cvar_t r_aliaslightcache;

extern cvar_t r_coloredpowerupglow; // woods #colorblends
extern cvar_t gl_cshiftpercent; // woods #colorblends
extern cvar_t r_rocketlight; // woods #colorblends
extern cvar_t r_explosionlight; // woods #colorblends

//Spike - made this a general function
void CL_UpdateLightstyle(unsigned int idx, const char *str)
{
	int total;
	int j;
	if (idx < MAX_LIGHTSTYLES)
	{
		q_strlcpy (cl_lightstyle[idx].map, str, MAX_STYLESTRING);
		cl_lightstyle[idx].length = Q_strlen(cl_lightstyle[idx].map);
		//johnfitz -- save extra info
		if (cl_lightstyle[idx].length)
		{
			total = 0;
			cl_lightstyle[idx].peak = 'a';
			for (j=0; j<cl_lightstyle[idx].length; j++)
			{
				total += cl_lightstyle[idx].map[j] - 'a';
				cl_lightstyle[idx].peak = q_max(cl_lightstyle[idx].peak, cl_lightstyle[idx].map[j]);
			}
			cl_lightstyle[idx].average = total / cl_lightstyle[idx].length + 'a';
		}
		else
			cl_lightstyle[idx].average = cl_lightstyle[idx].peak = 'm';
		//johnfitz
	}
}

/*
==================
R_AnimateLight
==================
*/
int R_LightstyleValue (int style)
{
	const lightstyle_t *s = &cl_lightstyle[style];
	int k;
	if (!s->length)
		return 256;
	if (r_flatlightstyles.value == 2)
		k = s->peak - 'a';
	else if (r_flatlightstyles.value == 1 || !r_dynamic.value)
		k = s->average - 'a';
	else
	{
		int frame = (int)(q_max(0.0, cl.time) * 10) % s->length;
		k = s->map[frame] - 'a';
	}
	return k * 22;
}

static unsigned int r_lightstyle_gen = 1;

void R_AnimateLight (void)
{
	int j;
	qboolean changed = false;
	for (j = 0; j < MAX_LIGHTSTYLES; j++)
	{
		int val = R_LightstyleValue(j);
		if (d_lightstylevalue[j] != val)
		{
			d_lightstylevalue[j] = val;
			changed = true;
		}
	}
	if (changed)
		r_lightstyle_gen++;
}

static unsigned int sv_lightstyle_gen = 1;
static unsigned int sv_lightstyle_cached_gen;
static unsigned long long sv_lightstyle_cached_frame;
static const char *const *sv_lightstyle_cached_table;

void R_InvalidateServerLightstyles (void)
{
	sv_lightstyle_gen++;
	if (!sv_lightstyle_gen)
		sv_lightstyle_gen = 1;
}

void R_AnimateServerLight (const char *const *lightstyles, double time)
{
	int j;
	unsigned long long frame = (isfinite(time) && time > 0.0 && time < 1e15) ? (unsigned long long)(time * 10.0) : 0;
	if (sv_lightstyle_cached_gen == sv_lightstyle_gen &&
		sv_lightstyle_cached_frame == frame &&
		sv_lightstyle_cached_table == lightstyles)
		return;
	sv_lightstyle_cached_gen = sv_lightstyle_gen;
	sv_lightstyle_cached_frame = frame;
	sv_lightstyle_cached_table = lightstyles;
	for (j = 0; j < MAX_LIGHTSTYLES; j++)
	{
		const char *s = lightstyles ? lightstyles[j] : NULL;
		size_t len = s ? strlen(s) : 0;
		int val;
		if (!len)
			val = 256;
		else
		{
			int k = (unsigned char)s[frame % len] - 'a';
			if (k < 0)
				k = 0;
			val = k * 22;
		}
		d_lightstylevalue[j] = val;
	}
}

/*
=============================================================================

DYNAMIC LIGHTS BLEND RENDERING (gl_flashblend 1)

=============================================================================
*/

void AddLightBlend (float r, float g, float b, float a2)
{
	float	a;

	v_blend[3] = a = v_blend[3] + a2*(1-v_blend[3]);

	a2 = a2/a;

	v_blend[0] = v_blend[1]*(1-a2) + r*a2;
	v_blend[1] = v_blend[1]*(1-a2) + g*a2;
	v_blend[2] = v_blend[2]*(1-a2) + b*a2;
}

float R_DlightStyleScale (const dlight_t *light)
{
	if (light->style < 0 || light->style >= MAX_LIGHTSTYLES)
		return 1.0f;

	return d_lightstylevalue[light->style] * (1.0f / 256.0f);
}

// The rerelease's dynamiclight spawn function leaves rendering to the engine.
// Only that classname adds light. The _shadowlight keys on baked lights do not.
typedef struct
{
	dlight_t light;
	float fade_start, fade_end;
	float angle, cone_angle;
	qboolean dynamiclight, has_angle, has_origin, no_coop;
	char target[64], targetname[64];
} map_dlight_t;

static map_dlight_t map_dlights[MAX_DLIGHTS];
static int num_map_dlights;

static void R_ClearMapDlightSlots (void)
{
	for (int i = 0; i < MAX_DLIGHTS; i++)
		if (cl_dlights[i].map_intensity > 0)
			memset (&cl_dlights[i], 0, sizeof(cl_dlights[i]));
}

void R_ClearMapDlights (void)
{
	if (num_map_dlights)
		R_ClearMapDlightSlots ();
	num_map_dlights = 0;
}

static const char *R_ReadMapDlightEntity (const char *data, map_dlight_t *ent)
{
	char key[64];
	size_t len;

	memset (ent, 0, sizeof(*ent));
	ent->light.radius = 300;
	ent->light.map_intensity = 10;
	ent->light.style = 0;
	ent->light.cone_cos = -1;
	ent->light.color[0] = ent->light.color[1] = ent->light.color[2] = 1;

	data = COM_Parse (data);
	if (!data || strcmp(com_token, "{"))
		return NULL;
	while ((data = COM_Parse(data)) != NULL)
	{
		float value;
		if (!strcmp(com_token, "}"))
			return data;
		len = q_strlcpy (key, com_token, sizeof(key));
		if (len >= sizeof(key))
			key[0] = '\0';
		else
			while (len && key[len-1] == ' ')
				key[--len] = '\0';

		data = COM_ParseEx (data, CPE_ALLOWTRUNC);
		if (!data)
			break;

		if (!strcmp(key, "classname"))
			ent->dynamiclight = !strcmp(com_token, "dynamiclight");
		else if (!strcmp(key, "origin") || !strcmp(key, "_color"))
		{
			vec3_t v;
			if (sscanf(com_token, "%f %f %f", &v[0], &v[1], &v[2]) != 3 ||
				!isfinite(v[0]) || !isfinite(v[1]) || !isfinite(v[2]))
				continue;
			if (key[0] == 'o')
			{
				VectorCopy (v, ent->light.origin);
				ent->has_origin = true;
			}
			else
				for (int i = 0; i < 3; i++)
					ent->light.color[i] = CLAMP(0.f, v[i], 16.f);
		}
		else if (!strcmp(key, "target"))
		{
			if (q_strlcpy(ent->target, com_token, sizeof(ent->target)) >= sizeof(ent->target))
				ent->target[0] = '\0';
		}
		else if (!strcmp(key, "targetname"))
		{
			if (q_strlcpy(ent->targetname, com_token, sizeof(ent->targetname)) >= sizeof(ent->targetname))
				ent->targetname[0] = '\0';
		}
		else if (!strcmp(key, "spawnflags"))
			ent->no_coop = (strtoul(com_token, NULL, 10) & 1) != 0;
		else if (!strncmp(key, "_shadowlight", 12) || !strcmp(key, "angle"))
		{
			value = strtof (com_token, NULL);
			if (!isfinite(value))
				continue;
			if (!strcmp(key, "_shadowlightradius"))
				ent->light.radius = CLAMP(0.f, value, 32768.f);
			else if (!strcmp(key, "_shadowlightintensity"))
				ent->light.map_intensity = CLAMP(0.f, value, 64.f);
			else if (!strcmp(key, "_shadowlightstyle"))
				ent->light.style = (int)CLAMP(0.f, value, (float)(MAX_LIGHTSTYLES - 1));
			else if (!strcmp(key, "_shadowlightconeangle"))
				ent->cone_angle = CLAMP(0.f, value, 180.f);
			else if (!strcmp(key, "_shadowlightstartfadedistance"))
				ent->fade_start = q_max(0.f, value);
			else if (!strcmp(key, "_shadowlightendfadedistance"))
				ent->fade_end = q_max(0.f, value);
			else if (!strcmp(key, "angle"))
			{
				ent->angle = value;
				ent->has_angle = true;
			}
		}
	}
	return NULL;
}

void R_ParseMapDlights (void)
{
	const char *data = cl.worldmodel ? cl.worldmodel->entities : NULL;
	const qboolean coop = cl.gametype == GAME_COOP && cl.maxclients > 1;
	qboolean any_targets = false;
	map_dlight_t ent;

	R_ClearMapDlights ();
	if (!data || !strstr(data, "dynamiclight"))
		return;
	while (data && (data = R_ReadMapDlightEntity(data, &ent)) != NULL)
	{
		if (!ent.dynamiclight || (ent.no_coop && coop) ||
			ent.light.radius <= 0 || ent.light.map_intensity <= 0)
			continue;
		if (num_map_dlights == MAX_DLIGHTS)
		{
			Con_DWarning ("Map exceeds the limit of %d dynamiclight entities\n", MAX_DLIGHTS);
			break;
		}

		if (ent.cone_angle > 0)
		{
			any_targets |= ent.target[0] != '\0';
			if (ent.has_angle)
			{
				if (ent.angle == -1 || ent.angle == -2)
					ent.light.cone_dir[2] = ent.angle == -1 ? 1 : -1;
				else
				{
					float yaw = DEG2RAD(fmodf(ent.angle, 360.f));
					ent.light.cone_dir[0] = cosf(yaw);
					ent.light.cone_dir[1] = sinf(yaw);
				}
				ent.light.cone_cos = cosf(DEG2RAD(ent.cone_angle));
			}
		}
		map_dlights[num_map_dlights++] = ent;
	}
	data = any_targets ? cl.worldmodel->entities : NULL;
	while (data && (data = R_ReadMapDlightEntity(data, &ent)) != NULL)
	{
		if (!ent.targetname[0] || !ent.has_origin)
			continue;
		for (int i = 0; i < num_map_dlights; i++)
		{
			map_dlight_t *map = &map_dlights[i];
			vec3_t direction;
			if (map->cone_angle <= 0 || strcmp(map->target, ent.targetname))
				continue;
			VectorSubtract (ent.light.origin, map->light.origin, direction);
			float distance = VectorNormalize (direction);
			if (distance > 0 && isfinite(distance))
			{
				VectorCopy (direction, map->light.cone_dir);
				map->light.cone_cos = cosf(DEG2RAD(map->cone_angle));
				map->target[0] = '\0'; // first matching target, ahead of the angle fallback
			}
		}
	}
	if (num_map_dlights)
		Con_DPrintf ("Loaded %d rerelease dynamiclight entities\n", num_map_dlights);
}

static void R_SetMapDlightSlot (int slot, const map_dlight_t *map, float fade)
{
	cl_dlights[slot] = map->light;
	cl_dlights[slot].map_intensity *= fade;
	cl_dlights[slot].die = cl.time;
	cl_dlights[slot].spawn = cl.mtime[0];
}

static qboolean R_MapDlightSlotFree (int slot)
{
	return !cl_dlights[slot].radius || cl_dlights[slot].die < cl.time;
}

void R_UpdateMapDlights (void)
{
	struct { int index; float fade; } displaced[MAX_DLIGHTS];
	int count = 0, slot = MAX_DLIGHTS - 1;

	if (!num_map_dlights)
		return;
	R_ClearMapDlightSlots ();

	if (!cl.worldmodel || !r_refdef.drawworld || !r_dynamic.value || gl_flashblend.value)
		return;
	for (int i = 0; i < num_map_dlights; i++)
	{
		const map_dlight_t *map = &map_dlights[i];
		float fade = 1;
		if (map->fade_end > 0)
		{
			vec3_t delta;
			VectorSubtract (map->light.origin, r_refdef.vieworg, delta);
			float distance = VectorLength(delta);
			if (distance >= map->fade_end)
				continue;
			if (map->fade_start < map->fade_end && distance > map->fade_start)
				fade = (map->fade_end - distance) / (map->fade_end - map->fade_start);
		}
		if (R_DlightStyleScale(&map->light) <= 0)
			continue;
		int preferred = MAX_DLIGHTS - 1 - i;
		if (R_MapDlightSlotFree (preferred))
			R_SetMapDlightSlot (preferred, map, fade);
		else
		{
			displaced[count].index = i;
			displaced[count++].fade = fade;
		}
	}
	// Place overflow after all visible lights have claimed their preferred slots.
	for (int i = 0; i < count; i++)
	{
		while (slot >= 0 && !R_MapDlightSlotFree (slot))
			slot--;
		if (slot < 0)
			break;
		R_SetMapDlightSlot (slot--, &map_dlights[displaced[i].index], displaced[i].fade);
	}
}

static qboolean R_MapDlightTouchesSurface (const dlight_t *light, const vec3_t origin, const vec3_t cone_dir,
	const msurface_t *surf, float side)
{
	vec3_t delta;

	if ((surf->flags & SURF_PLANEBACK) ? side >= 0 : side <= 0)
		return false;
	for (int i = 0; i < 3; i++)
		delta[i] = origin[i] - CLAMP(surf->mins[i], origin[i], surf->maxs[i]);
	if (DotProduct(delta, delta) >= light->radius * light->radius)
		return false;
	if (cone_dir && light->cone_cos > -1)
	{
		vec3_t extent;
		for (int i = 0; i < 3; i++)
		{
			extent[i] = (surf->maxs[i] - surf->mins[i]) * 0.5f;
			delta[i] = surf->mins[i] + extent[i] - origin[i];
		}
		// The face fits inside its bounding sphere. Reject it only if the
		// sphere lies entirely outside the cone in the axial cross-section.
		float axial = DotProduct(delta, cone_dir);
		float radial = sqrtf(q_max(0.f, DotProduct(delta, delta) - axial * axial));
		float sine = sqrtf(q_max(0.f, 1.f - light->cone_cos * light->cone_cos));
		if (radial * light->cone_cos - axial * sine > VectorLength(extent) + DIST_EPSILON)
			return false;
	}
	return true;
}

qboolean R_DlightTouchesSurface (const dlight_t *light, const vec3_t origin, const vec3_t cone_dir,
	const msurface_t *surf)
{
	float facedist = DotProduct(origin, surf->plane->normal) - surf->plane->dist;
	float maxdist = light->radius * light->radius;
	vec3_t impact;
	float l;
	int s, t;

	if (facedist * facedist >= maxdist)
		return false;
	if (light->map_intensity > 0)
		return R_MapDlightTouchesSurface (light, origin, cone_dir, surf, facedist);

	VectorMA (origin, -facedist, surf->plane->normal, impact);
	l = DotProduct (impact, surf->lmvecs[0]) + surf->lmvecs[0][3];
	s = l;
	s = l - CLAMP(0, s, surf->extents[0]);
	l = DotProduct (impact, surf->lmvecs[1]) + surf->lmvecs[1][3];
	t = l;
	t = l - CLAMP(0, t, surf->extents[1]);
	return s*s + t*t + facedist*facedist < maxdist;
}

// Rerelease falloff. The cone angle is measured from its axis to the edge.
float R_MapDlightFalloff (const dlight_t *light, const vec3_t delta, float distance)
{
	float cone = 1;
	if (distance >= light->radius)
		return 0;
	if (light->cone_cos > -1 && distance > 0)
	{
		float dot = DotProduct(delta, light->cone_dir) / distance;
		if (dot <= light->cone_cos)
			return 0;
		cone = q_min(1.f, (dot - light->cone_cos) / q_max(1e-6f, 1.f - light->cone_cos));
	}
	return (1.f - distance / light->radius) * cone * light->map_intensity;
}

void R_RenderDlight (dlight_t *light) // woods colored flashblend #colorblends
{
	float stylescale = R_DlightStyleScale(light);

	if (stylescale <= 0.0f)
		return;

	if (r_coloredpowerupglow.value <= 0.0f)
	{
	int		i, j;
	float	a;
	vec3_t	v;
	float	rad;

	rad = light->radius * 0.35;

	VectorSubtract (light->origin, r_origin, v);
	if (VectorLength (v) < rad)
	{	// view is inside the dlight
		if (light->color[0]==1 && light->color[1]==1 && light->color[2]==1)
			AddLightBlend (1.0, 0.5, 0.0, light->radius * 0.0003 * stylescale);
		else
			AddLightBlend (light->color[0], light->color[1], light->color[2], light->radius * 0.0003 * stylescale);
		return;
	}

	glBegin (GL_TRIANGLE_FAN);
	if (light->color[0]==1 && light->color[1]==1 && light->color[2]==1)	//if its default full-white, show it with an orange tint instead to replicate expected QS behaviour without breaking coloured dlights.
		glColor3f (0.2f * stylescale, 0.1f * stylescale, 0.0);
	else
		glColor3f (light->color[0]*.2f * stylescale, light->color[1]*.2f * stylescale, light->color[2]*.2f * stylescale);
	for (i=0 ; i<3 ; i++)
		v[i] = light->origin[i] - vpn[i]*rad;
	glVertex3fv (v);
	glColor3f (0,0,0);
	for (i=16 ; i>=0 ; i--)
	{
		a = i/16.0 * M_PI*2;
		for (j=0 ; j<3 ; j++)
			v[j] = light->origin[j] + vright[j]*cos(a)*rad
				+ vup[j]*sin(a)*rad;
		glVertex3fv (v);
	}
	glEnd ();
		return;
	}

	/* ------------------------------------------------------------------ *
	 * Enhanced coloured / fading path (r_coloredpowerupglow > 0)
	 * Option A: looping power-up lights skip screen blend entirely.
	 * ------------------------------------------------------------------ */
	{
		/* Tunable constants (local to avoid polluting headers) */
		const float RAD_SCALE = 0.35f;
		const float BASE_BLEND_SCALE = 0.0003f;
		const float ROCKET_MIN_T = 0.0f;
		const float ROCKET_MAX_T = 0.020f;
		const float EXPLOSION_MID_MIN_T = 0.30f;
		const float EXPLOSION_MID_MAX_T = 0.70f;
		const float POWERUP_FADE_T = 0.10f;   /* only for non-looping fade-outs */
		const float POWERUP_LOOP_MAX_LIFE = 0.11f;   /* heuristic: constantly refreshed */
		const float WHITE_EPS = 0.001f;

		int   i;
		float a;
		vec3_t to_view;
		float rad = light->radius * RAD_SCALE;

		VectorSubtract(light->origin, r_origin, to_view);
		float dist2 = to_view[0] * to_view[0] + to_view[1] * to_view[1] + to_view[2] * to_view[2];
		float rad2 = rad * rad;

		qboolean is_white =
			(fabsf(light->color[0] - 1.0f) < WHITE_EPS) &&
			(fabsf(light->color[1] - 1.0f) < WHITE_EPS) &&
			(fabsf(light->color[2] - 1.0f) < WHITE_EPS);

		if (dist2 < rad2)
		{
			float remaining_time = light->die - cl.time;
			if (remaining_time < 0.0f) remaining_time = 0.0f;

			/* Detect looping power-up light: short lifetime repeatedly renewed, no decay */
			qboolean is_powerup_loop = (remaining_time < POWERUP_LOOP_MAX_LIFE && light->decay == 0);

			if (!is_powerup_loop)
			{
				float blend_scale = gl_cshiftpercent.value * 0.01f;

				/* Transient classifications (heuristic; replace with flag if available) */
				if (remaining_time < ROCKET_MAX_T && remaining_time > ROCKET_MIN_T)
				{
					blend_scale *= (r_rocketlight.value * 0.01f);
				}
				else if (light->decay == 300 &&
					remaining_time > EXPLOSION_MID_MIN_T &&
					remaining_time < EXPLOSION_MID_MAX_T)
				{
					blend_scale *= (r_explosionlight.value * 0.01f);
				}
				else if (remaining_time < POWERUP_FADE_T && light->decay != 0)
				{
					/* Non-looping fade-out (scaled only by remaining fraction) */
					float life_frac = remaining_time / POWERUP_FADE_T;
					if (life_frac < 0.0f) life_frac = 0.0f;
					if (life_frac > 1.0f) life_frac = 1.0f;
					blend_scale *= life_frac;
				}

				float alpha = light->radius * BASE_BLEND_SCALE * blend_scale * stylescale;
				if (alpha > 1.0f) alpha = 1.0f;
				else if (alpha < 0.0f) alpha = 0.0f;

				if (!is_white)
					AddLightBlend(light->color[0], light->color[1], light->color[2], alpha);
				else
					AddLightBlend(1.0f, 0.5f, 0.0f, alpha);

				return; /* Only return when a screen blend was applied */
			}
			/* If looping power-up: fall through (no screen blend) to draw disc. */
		}

		/* Outside (or inside but skipping blend): draw projected disc */
		float disc_r, disc_g, disc_b;
		if (!is_white)
		{
			float r = light->color[0], g = light->color[1], b = light->color[2];
			float m = r; if (g > m) m = g; if (b > m) m = b;
			float scale = (m > 0.0f) ? (0.2f / m) : 0.2f; /* normalize brightest channel to 0.2 */
			disc_r = r * scale;
			disc_g = g * scale;
			disc_b = b * scale;
		}
		else
		{
			disc_r = 0.2f; disc_g = 0.1f; disc_b = 0.0f;
		}
		disc_r *= stylescale;
		disc_g *= stylescale;
		disc_b *= stylescale;

		glBegin(GL_TRIANGLE_FAN);
		glColor3f(disc_r, disc_g, disc_b);

		{
			vec3_t v;
			v[0] = light->origin[0] - vpn[0] * rad;
			v[1] = light->origin[1] - vpn[1] * rad;
			v[2] = light->origin[2] - vpn[2] * rad;
			glVertex3fv(v);

			glColor3f(0.f, 0.f, 0.f);
			for (i = 16; i >= 0; --i)
			{
				a = (float)i / 16.0f * (float)M_PI * 2.0f;
				float ca = cosf(a), sa = sinf(a);
				v[0] = light->origin[0] + vright[0] * ca * rad + vup[0] * sa * rad;
				v[1] = light->origin[1] + vright[1] * ca * rad + vup[1] * sa * rad;
				v[2] = light->origin[2] + vright[2] * ca * rad + vup[2] * sa * rad;
				glVertex3fv(v);
			}
		}
		glEnd();
	}
}

/*
=============
R_RenderDlights
=============
*/
void R_RenderDlights (void)
{
	int		i;
	dlight_t	*l;
	qboolean	started = false;

	if (!gl_flashblend.value || !r_dynamic.value)
		return;

	l = cl_dlights;
	for (i=0 ; i<MAX_DLIGHTS ; i++, l++)
	{
		if (l->die < cl.time || (l->spawn > cl.mtime[0] && cls.demoplayback) || !l->radius) // woods (iw) #democontrols
			continue;
		if (!started)
		{
			glDepthMask (0);
			glDisable (GL_TEXTURE_2D);
			glShadeModel (GL_SMOOTH);
			glEnable (GL_BLEND);
			glBlendFunc (GL_ONE, GL_ONE);
			started = true;
		}
		R_RenderDlight (l);
	}

	if (!started)
		return;

	glColor3f (1,1,1);
	glDisable (GL_BLEND);
	glEnable (GL_TEXTURE_2D);
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDepthMask (1);
}


/*
=============================================================================

DYNAMIC LIGHTS

=============================================================================
*/

/*
=============
R_MarkLights -- johnfitz -- rewritten to use LordHavoc's lighting speedup
=============
*/
void R_MarkLights (const dlight_t *light, const vec3_t lightorg, const vec3_t cone_dir, int framecount, int num, mnode_t *node)
{
	mplane_t	*splitplane;
	msurface_t	*surf;
	float		dist;
	unsigned int i;

start:

	if (node->contents < 0)
		return;

	{
		float r = light->radius;
		if (lightorg[0] + r < node->minmaxs[0] || lightorg[0] - r > node->minmaxs[3] ||
			lightorg[1] + r < node->minmaxs[1] || lightorg[1] - r > node->minmaxs[4] ||
			lightorg[2] + r < node->minmaxs[2] || lightorg[2] - r > node->minmaxs[5])
			return;
	}

	splitplane = node->plane;
	if (splitplane->type < 3)
		dist = lightorg[splitplane->type] - splitplane->dist;
	else
		dist = DotProduct (lightorg, splitplane->normal) - splitplane->dist;

	if (dist > light->radius)
	{
		node = node->children[0];
		goto start;
	}
	if (dist < -light->radius)
	{
		node = node->children[1];
		goto start;
	}

	if (!cl.worldmodel) // woods
	{
		Con_DPrintf("cl.worldmodel is null in R_MarkLights\n");
		return;
	}

	if (node->firstsurface >= 0 &&
		node->firstsurface + node->numsurfaces <= (unsigned int)cl.worldmodel->numsurfaces)
	{

		// mark the polygons
		surf = cl.worldmodel->surfaces + node->firstsurface;
		for (i=0 ; i<node->numsurfaces ; i++, surf++)
		{
			if (surf->flags & SURF_DRAWTILED)
				continue;

			if (!surf->plane
				|| surf->plane < cl.worldmodel->planes
				|| surf->plane >= cl.worldmodel->planes + cl.worldmodel->numplanes)
			{
				Con_DPrintf("R_MarkLights: NULL / out-of-range plane on surface %ld - skipping\n",
					(long)(surf - cl.worldmodel->surfaces));
				continue;           /* skip this surface, process the rest */
			}

			if (R_DlightTouchesSurface (light, lightorg, cone_dir, surf))
			{
				if (surf->dlightframe != framecount) // not dynamic until now
				{
					memset (surf->dlightbits, 0, sizeof(surf->dlightbits)); // clear every word, not just this light's - stale bits in the other word kept expired lights baked in
					surf->dlightframe = framecount;
				}
				surf->dlightbits[num >> 5] |= 1U << (num & 31);
			}
		}
	}

	if (node->children[0]->contents >= 0)
		R_MarkLights (light, lightorg, cone_dir, framecount, num, node->children[0]);
	if (node->children[1]->contents >= 0)
		R_MarkLights (light, lightorg, cone_dir, framecount, num, node->children[1]);
}

/*
=============
R_PushDlights
=============
*/
void R_PushDlights (void)
{
	int		i;
	dlight_t	*l;

	if (gl_flashblend.value)
		return;
	if (!cl.worldmodel || !r_refdef.drawworld)
		return;
	l = cl_dlights;

	for (i=0 ; i<MAX_DLIGHTS ; i++, l++)
	{
		if (l->spawn > cl.mtime[0] && cls.demoplayback) // woods (iw) #democontrols
		{
			l->die = 0.f;
			continue;
		}

		if (l->die < cl.time || !l->radius || R_DlightStyleScale(l) <= 0.0f)
			continue;
		R_MarkLights (l, l->origin, l->cone_dir, r_framecount, i, cl.worldmodel->nodes);
	}
}


/*
=============================================================================

BSPX LIGHTGRID LOADING + SAMPLING

=============================================================================
*/
extern char	loadname[];	// for hunk tags. yuck yuck yuck.
extern cvar_t	mod_lightgrid;	//for testing/debugging
typedef struct
{
	vec3_t gridscale;
	unsigned int count[3];
	vec3_t mins;
	unsigned int styles;

	unsigned int rootnode;

	unsigned int numnodes;
	struct bspxlgnode_s
	{	//this uses an octtree to trim samples.
		int mid[3];
		unsigned int child[8];
#define LGNODE_LEAF		(1u<<31)
#define LGNODE_MISSING	(1u<<30)
	} *nodes;
	unsigned int numleafs;
	struct bspxlgleaf_s
	{
		int mins[3];
		int size[3];
		struct bspxlgsamp_s
		{
			byte numstyles;	// 0..4 valid styles; 0xff = occluded (matches ericw-tools writer)
			struct
			{
				byte style;
				byte rgb[3];
			} map[4];
		} *rgbvalues;
	} *leafs;
} bspxlightgrid_t;
struct rctx_s {const byte *data; size_t ofs, size; qboolean failed;};
static byte ReadByte(struct rctx_s *ctx)
{
	if (ctx->failed || ctx->ofs >= ctx->size)
	{
		ctx->failed = true;
		return 0;
	}
	return ctx->data[ctx->ofs++];
}
static void SkipBytes(struct rctx_s *ctx, size_t count)
{
	if (ctx->failed || count > ctx->size - ctx->ofs)
	{
		ctx->failed = true;
		return;
	}
	ctx->ofs += count;
}
static unsigned int ReadUInt(struct rctx_s *ctx)
{
	unsigned int r;
	if (ctx->failed || 4 > ctx->size - ctx->ofs)
	{
		ctx->failed = true;
		return 0;
	}
	r  = (unsigned int)ctx->data[ctx->ofs + 0] << 0;
	r |= (unsigned int)ctx->data[ctx->ofs + 1] << 8;
	r |= (unsigned int)ctx->data[ctx->ofs + 2] << 16;
	r |= (unsigned int)ctx->data[ctx->ofs + 3] << 24;
	ctx->ofs += 4;
	return r;
}
static int ReadInt(struct rctx_s *ctx)
{
	return (int)ReadUInt(ctx);
}
static float ReadFloat(struct rctx_s *ctx)
{
	union {float f; unsigned int u;} u;
	u.u = ReadUInt(ctx);
	return u.f;
}
static qboolean BSPX_LightGridNodeRefValid(unsigned int ref, unsigned int numnodes, unsigned int numleafs)
{
	if (ref & LGNODE_MISSING)
		return !(ref & LGNODE_LEAF);
	if (ref & LGNODE_LEAF)
		return (ref & ~LGNODE_LEAF) < numleafs;
	return ref < numnodes;
}
static qboolean BSPX_LightGridTreeValid(const bspxlightgrid_t *grid)
{
	byte *color;
	unsigned int *stack;
	unsigned int sp;
	qboolean ok = true;

	if (!BSPX_LightGridNodeRefValid(grid->rootnode, grid->numnodes, grid->numleafs))
		return false;
	if (grid->rootnode & (LGNODE_LEAF | LGNODE_MISSING))
		return true;

	color = (byte *) calloc(grid->numnodes, 1);	// 0 unseen, 1 active, 2 done
	stack = (unsigned int *) malloc((size_t)grid->numnodes * 2 * sizeof(*stack));
	if (!color || !stack)
	{
		free(color);
		free(stack);
		return false;
	}

	color[grid->rootnode] = 1;
	stack[0] = grid->rootnode;
	stack[1] = 0;
	sp = 1;
	while (sp)
	{
		unsigned int node = stack[(sp - 1) * 2];
		unsigned int side = stack[(sp - 1) * 2 + 1];
		unsigned int child;
		if (side == 8)
		{
			color[node] = 2;
			sp--;
			continue;
		}
		stack[(sp - 1) * 2 + 1] = side + 1;
		child = grid->nodes[node].child[side];
		if (!BSPX_LightGridNodeRefValid(child, grid->numnodes, grid->numleafs))
		{
			ok = false;
			break;
		}
		if (child & (LGNODE_LEAF | LGNODE_MISSING))
			continue;
		if (color[child] == 2)
			continue;
		if (color[child] == 1)
		{
			ok = false;
			break;
		}
		color[child] = 1;
		stack[sp * 2] = child;
		stack[sp * 2 + 1] = 0;
		sp++;
	}

	free(color);
	free(stack);
	return ok;
}
void BSPX_LightGridLoad(qmodel_t *model, void *lgdata, size_t lgsize)
{
	vec3_t step, mins;
	int size[3];
	bspxlightgrid_t *grid;
	unsigned int numstyles, numnodes, numleafs, rootnode;
	unsigned int i, j, k, s;
	size_t nodestart, leafsamps = 0, totalbytes;
	struct bspxlgsamp_s *samp;
	struct rctx_s ctx = {0};
	int mark;

	ctx.data = (const byte *)lgdata;
	ctx.size = lgsize;
	model->lightgrid = NULL;
	if (!ctx.data || !ctx.size)
		return;

	for (j = 0; j < 3; j++)
		step[j] = ReadFloat(&ctx);
	for (j = 0; j < 3; j++)
		size[j] = ReadInt(&ctx);
	for (j = 0; j < 3; j++)
		mins[j] = ReadFloat(&ctx);

	numstyles = ReadByte(&ctx);	//urgh, misaligned the entire thing
	rootnode = ReadUInt(&ctx);
	numnodes = ReadUInt(&ctx);
	if (ctx.failed)
		return;
	for (j = 0; j < 3; j++)
	{
		if (!isfinite(step[j]) || step[j] <= 0.0f || !isfinite(1.0f / step[j]))
			return;
		if (!isfinite(mins[j]) || size[j] < 0)
			return;
	}
	if (numnodes > (ctx.size - ctx.ofs) / ((3u + 8u) * 4u))
		return;
	nodestart = ctx.ofs;
	SkipBytes(&ctx, (size_t)numnodes * ((3u + 8u) * 4u));
	numleafs = ReadUInt(&ctx);
	if (ctx.failed || numleafs > (ctx.size - ctx.ofs) / (6u * 4u))
		return;
	for (i = 0; i < numleafs; i++)
	{
		int lsz[3];
		size_t count;
		SkipBytes(&ctx, 3u * 4u);
		for (j = 0; j < 3; j++)
			lsz[j] = ReadInt(&ctx);
		if (ctx.failed || lsz[0] < 0 || lsz[1] < 0 || lsz[2] < 0)
			return;
		if (lsz[0] == 0 || lsz[1] == 0 || lsz[2] == 0)
			count = 0;
		else
		{
			size_t remaining = ctx.size - ctx.ofs;
			if ((size_t)lsz[0] > remaining)
				return;
			count = (size_t)lsz[0];
			if ((size_t)lsz[1] > remaining / count)
				return;
			count *= (size_t)lsz[1];
			if ((size_t)lsz[2] > remaining / count)
				return;
			count *= (size_t)lsz[2];
		}
		if (count > SIZE_MAX - leafsamps)
			return;
		leafsamps += count;
		while (count-- > 0)
		{	//this loop is annoying, memcpy dreams...
			s = ReadByte(&ctx);
			if (ctx.failed)
				return;
			if (s == 255)
				continue;
			SkipBytes(&ctx, (size_t)s * 4u);
			if (ctx.failed)
				return;
		}
	}
	if (ctx.failed || ctx.ofs != ctx.size)
		return;

	totalbytes = sizeof(*grid);
	if (numleafs > (SIZE_MAX - totalbytes) / sizeof(*grid->leafs))
		return;
	totalbytes += sizeof(*grid->leafs) * numleafs;
	if (numnodes > (SIZE_MAX - totalbytes) / sizeof(*grid->nodes))
		return;
	totalbytes += sizeof(*grid->nodes) * numnodes;
	if (leafsamps > (SIZE_MAX - totalbytes) / sizeof(struct bspxlgsamp_s))
		return;
	totalbytes += sizeof(struct bspxlgsamp_s) * leafsamps;
	if (totalbytes > (size_t)INT_MAX)
		return;

	mark = Hunk_LowMark();
	grid = Hunk_AllocName((int)totalbytes, loadname);
//	memset(grid, 0xcc, totalbytes);
	grid->leafs = (void*)(grid+1);
	grid->nodes = (void*)(grid->leafs + numleafs);
	samp = (void*)(grid->nodes+numnodes);

	for (j = 0; j < 3; j++)
		grid->gridscale[j] = 1.0f / step[j];	//prefer it as a multiply
	VectorCopy(mins, grid->mins);
	VectorCopy(size, grid->count);
	grid->numnodes = numnodes;
	grid->numleafs = numleafs;
	grid->rootnode = rootnode;
	(void)numstyles;

	//rewind to the nodes. *sigh*
	ctx.ofs = nodestart;
	for (i = 0; i < numnodes; i++)
	{
		for (j = 0; j < 3; j++)
			grid->nodes[i].mid[j] = ReadInt(&ctx);
		for (j = 0; j < 8; j++)
			grid->nodes[i].child[j] = ReadUInt(&ctx);
	}
	SkipBytes(&ctx, 4u);
	for (i = 0; i < numleafs; i++)
	{
		size_t count;
		for (j = 0; j < 3; j++)
			grid->leafs[i].mins[j] = ReadInt(&ctx);
		for (j = 0; j < 3; j++)
			grid->leafs[i].size[j] = ReadInt(&ctx);

		grid->leafs[i].rgbvalues = samp;

		count = (size_t)grid->leafs[i].size[0] * (size_t)grid->leafs[i].size[1] * (size_t)grid->leafs[i].size[2];
		while (count-- > 0)
		{
			s = ReadByte(&ctx);
			if (s == 0xff)
			{
				samp->numstyles = 0xff;
				memset(samp->map, 0, sizeof(samp->map));
			}
			else
			{
				samp->numstyles = (byte)(s < countof(samp->map) ? s : countof(samp->map));
				for (k = 0; k < s; k++)
				{
					if (k >= countof(samp->map))
						ReadUInt(&ctx);
					else
					{
						samp->map[k].style = ReadByte(&ctx);
						samp->map[k].rgb[0] = ReadByte(&ctx);
						samp->map[k].rgb[1] = ReadByte(&ctx);
						samp->map[k].rgb[2] = ReadByte(&ctx);
					}
				}
				for (; k < countof(samp->map); k++)
				{
					samp->map[k].style = (byte)~0u;
					samp->map[k].rgb[0] =
					samp->map[k].rgb[1] =
					samp->map[k].rgb[2] = 0;
				}
			}
			samp++;
		}
	}

	if (ctx.failed || ctx.ofs != ctx.size || !BSPX_LightGridTreeValid(grid))
	{
		Hunk_FreeToLowMark(mark);
		return;
	}

	model->lightgrid = (void*)grid;
}
static int BSPX_LightGridSingleValue(bspxlightgrid_t *grid, int x, int y, int z, float w, vec3_t res_diffuse)
{
	size_t i;
	unsigned int node, leafidx;
	struct bspxlgsamp_s *samp;
	float lev;

	node = grid->rootnode;
	while (!(node & LGNODE_LEAF))
	{
		struct bspxlgnode_s *n;
		if ((node & LGNODE_MISSING) || node >= grid->numnodes)
			return 0;	//failure
		n = grid->nodes + node;
		node = n->child[
				((x>=n->mid[0])<<2)|
				((y>=n->mid[1])<<1)|
				((z>=n->mid[2])<<0)];
	}
	if (node & LGNODE_MISSING)
		return 0;

	leafidx = node & ~LGNODE_LEAF;
	if (leafidx >= grid->numleafs)
		return 0;
	{
		struct bspxlgleaf_s *leaf = &grid->leafs[leafidx];
		unsigned int lx, ly, lz;
		size_t idx;
		if (x < leaf->mins[0] || y < leaf->mins[1] || z < leaf->mins[2])
			return 0;	//sample we're after is out of bounds...
		lx = (unsigned int)x - (unsigned int)leaf->mins[0];
		ly = (unsigned int)y - (unsigned int)leaf->mins[1];
		lz = (unsigned int)z - (unsigned int)leaf->mins[2];
		if (lx >= (unsigned int)leaf->size[0] ||
			ly >= (unsigned int)leaf->size[1] ||
			lz >= (unsigned int)leaf->size[2])
			return 0;	//sample we're after is out of bounds...

		idx = (size_t)lx + (size_t)leaf->size[0] * ((size_t)ly + (size_t)leaf->size[1] * (size_t)lz);
		samp = leaf->rgbvalues + idx;

		if (samp->numstyles == 0xff)
			return 0;	//occluded sample (s == 0xff)

		w *= (1/256.0);

		//no hdr support; numstyles distinguishes occluded samples, so all byte styles 0..255 are valid
		for (i = 0; i < samp->numstyles && i < countof(samp->map); i++)
		{
			lev = d_lightstylevalue[samp->map[i].style]*w;
			res_diffuse[0] += samp->map[i].rgb[0] * lev;
			res_diffuse[1] += samp->map[i].rgb[1] * lev;
			res_diffuse[2] += samp->map[i].rgb[2] * lev;
		}
	}
	return 1;
}
static qboolean BSPX_LightGridValue(bspxlightgrid_t *grid, const vec3_t point, vec3_t res_diffuse)
{
	int i, tile[3];
	float s, w, frac[3];

	res_diffuse[0] = res_diffuse[1] = res_diffuse[2] = 0; //assume worst

	for (i = 0; i < 3; i++)
	{
		double coord = ((double)point[i] - (double)grid->mins[i]) * (double)grid->gridscale[i];
		double floored;
		if (!isfinite(coord))
			return false;
		floored = floor(coord);
		if (floored < (double)INT_MIN || floored >= (double)INT_MAX)
			return false;
		tile[i] = (int)floored;
		frac[i] = (float)(coord - floored);
	}

	for (i = 0, s = 0; i < 8; i++)
	{
		w =	((i&1)?frac[0]:1-frac[0])
		  * ((i&2)?frac[1]:1-frac[1])
		  * ((i&4)?frac[2]:1-frac[2]);
		s += w*BSPX_LightGridSingleValue(grid,	tile[0]+!!(i&1),
												tile[1]+!!(i&2),
												tile[2]+!!(i&4), w, res_diffuse);
	}
	if (s > 0.0f)
	{
		VectorScale(res_diffuse, 1.0f / s, res_diffuse);	//average the successful ones
		return true;
	}
	return false;
}

/*
=============================================================================

LEGACY LIGHT SAMPLING

=============================================================================
*/

//mplane_t		*lightplane;
vec3_t			lightspot;
vec3_t			lightcolor; //johnfitz -- lit support via lordhavoc

static int R_LightPointAverage (void)
{
    return ((lightcolor[0] + lightcolor[1] + lightcolor[2]) * (1.0f / 3.0f));
}

static void R_LightPointSetAmbient (vec3_t color)
{
    color[0] = color[1] = color[2] = CLAMP(0.0f, r_ambient.value, 255.0f);
}

static void R_LightPointStoreSample (aliaslight_sample_t *sample, int surfindex, int ds, int dt, double dsfrac, double dtfrac)
{
    if (!sample)
        return;
    sample->valid = false;
    if (!cl.worldmodel || !cl.worldmodel->surfaces)
        return;
    if (surfindex < 0 || surfindex >= cl.worldmodel->numsurfaces)
        return;

    sample->valid = true;
    sample->surfindex = surfindex;
    sample->ds = ds;
    sample->dt = dt;
    sample->dsfrac = dsfrac;
    sample->dtfrac = dtfrac;
    VectorCopy (lightspot, sample->lightspot);
}

static void R_LightPointEvaluateSample (const aliaslight_sample_t *sample, vec3_t color)
{
    msurface_t    *surf;
    int            ds, dt;
    double        dsfrac, dtfrac;
    int            maps, line3, r00 = 0, g00 = 0, b00 = 0, r01 = 0, g01 = 0, b01 = 0, r10 = 0, g10 = 0, b10 = 0, r11 = 0, g11 = 0, b11 = 0;
    float        scale, e;

    if (!sample || !sample->valid || !cl.worldmodel || !cl.worldmodel->surfaces)
        return;
    if (sample->surfindex < 0 || sample->surfindex >= cl.worldmodel->numsurfaces)
        return;

    surf = cl.worldmodel->surfaces + sample->surfindex;
    if (!surf->samples)
        return;
    ds = sample->ds;
    dt = sample->dt;
    dsfrac = sample->dsfrac;
    dtfrac = sample->dtfrac;

    if (cl.worldmodel->flags & MOD_HDRLIGHTING)
    {
        static const float rgb9e5tab[32] = {    //multipliers for the 9-bit mantissa, according to the biased mantissa
            //aka: pow(2, biasedexponent - bias-bits) where bias is 15 and bits is 9
            1.0/(1<<24),    1.0/(1<<23),    1.0/(1<<22),    1.0/(1<<21),    1.0/(1<<20),    1.0/(1<<19),    1.0/(1<<18),    1.0/(1<<17),
            1.0/(1<<16),    1.0/(1<<15),    1.0/(1<<14),    1.0/(1<<13),    1.0/(1<<12),    1.0/(1<<11),    1.0/(1<<10),    1.0/(1<<9),
            1.0/(1<<8),        1.0/(1<<7),        1.0/(1<<6),        1.0/(1<<5),        1.0/(1<<4),        1.0/(1<<3),        1.0/(1<<2),        1.0/(1<<1),
            1.0,            1.0*(1<<1),        1.0*(1<<2),        1.0*(1<<3),        1.0*(1<<4),        1.0*(1<<5),        1.0*(1<<6),        1.0*(1<<7),
        };
        uint32_t *lightmap = (uint32_t*)surf->samples + (dt * (surf->extents[0]+1) + ds);
        line3 = (surf->extents[0]+1);
        for (maps = 0;maps < MAXLIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE;maps++)
        {
            scale = (1<<7) * (float) d_lightstylevalue[surf->styles[maps]] * 1.0f / 256.0f;
            e = rgb9e5tab[lightmap[      0]>>27] * scale;r00 += ((lightmap[      0]>> 0)&0x1ff) * e;g00 += ((lightmap[      0]>> 9)&0x1ff) * e;b00 += ((lightmap[      0]>>18)&0x1ff) * e;
            e = rgb9e5tab[lightmap[      1]>>27] * scale;r01 += ((lightmap[      1]>> 0)&0x1ff) * e;g01 += ((lightmap[      1]>> 9)&0x1ff) * e;b01 += ((lightmap[      1]>>18)&0x1ff) * e;
            e = rgb9e5tab[lightmap[line3+0]>>27] * scale;r10 += ((lightmap[line3+0]>> 0)&0x1ff) * e;g10 += ((lightmap[line3+0]>> 9)&0x1ff) * e;b10 += ((lightmap[line3+0]>>18)&0x1ff) * e;
            e = rgb9e5tab[lightmap[line3+1]>>27] * scale;r11 += ((lightmap[line3+1]>> 0)&0x1ff) * e;g11 += ((lightmap[line3+1]>> 9)&0x1ff) * e;b11 += ((lightmap[line3+1]>>18)&0x1ff) * e;
            lightmap += (surf->extents[0]+1) * (surf->extents[1]+1);
        }
    }
    else
    {
        byte *lightmap = (byte*)surf->samples + (dt * (surf->extents[0]+1) + ds)*3; // LordHavoc: *3 for color
        line3 = (surf->extents[0]+1)*3;
        for (maps = 0;maps < MAXLIGHTMAPS && surf->styles[maps] != INVALID_LIGHTSTYLE;maps++)
        {
            scale = (float) d_lightstylevalue[surf->styles[maps]] * 1.0f / 256.0f;
            r00 += (float) lightmap[      0] * scale;g00 += (float) lightmap[      1] * scale;b00 += (float) lightmap[2] * scale;
            r01 += (float) lightmap[      3] * scale;g01 += (float) lightmap[      4] * scale;b01 += (float) lightmap[5] * scale;
            r10 += (float) lightmap[line3+0] * scale;g10 += (float) lightmap[line3+1] * scale;b10 += (float) lightmap[line3+2] * scale;
            r11 += (float) lightmap[line3+3] * scale;g11 += (float) lightmap[line3+4] * scale;b11 += (float) lightmap[line3+5] * scale;
            lightmap += (surf->extents[0]+1) * (surf->extents[1]+1)*3; // LordHavoc: *3 for colored lighting
        }
    }

    color[0] += (float) ((int) ((((((r11-r10) * dsfrac) + r10)-(((r01-r00) * dsfrac) + r00)) * dtfrac) + (((r01-r00) * dsfrac) + r00)));
    color[1] += (float) ((int) ((((((g11-g10) * dsfrac) + g10)-(((g01-g00) * dsfrac) + g00)) * dtfrac) + (((g01-g00) * dsfrac) + g00)));
    color[2] += (float) ((int) ((((((b11-b10) * dsfrac) + b10)-(((b01-b00) * dsfrac) + b00)) * dtfrac) + (((b01-b00) * dsfrac) + b00)));
}

/*
=============
RecursiveLightPoint -- johnfitz -- replaced entire function for lit support via lordhavoc
=============
*/
static int RecursiveLightPointSample (vec3_t color, mnode_t *node, vec3_t rayorg, vec3_t start, vec3_t end, float *maxdist, aliaslight_sample_t *sample)
{
	float		front, back, frac;
	vec3_t		mid;

loc0:
	if (node->contents < 0)
		return false;		// didn't hit anything

// calculate mid point
	if (node->plane->type < 3)
	{
		front = start[node->plane->type] - node->plane->dist;
		back = end[node->plane->type] - node->plane->dist;
	}
	else
	{
		front = DotProduct(start, node->plane->normal) - node->plane->dist;
		back = DotProduct(end, node->plane->normal) - node->plane->dist;
	}

	// LordHavoc: optimized recursion
	if ((back < 0) == (front < 0))
//        return RecursiveLightPointSample (color, node->children[front < 0], rayorg, start, end, maxdist, sample);
	{
		node = node->children[front < 0];
		goto loc0;
	}

	frac = front / (front-back);
	mid[0] = start[0] + (end[0] - start[0])*frac;
	mid[1] = start[1] + (end[1] - start[1])*frac;
	mid[2] = start[2] + (end[2] - start[2])*frac;

    // go down front side
    if (RecursiveLightPointSample (color, node->children[front < 0], rayorg, start, mid, maxdist, sample))
		return true;	// hit something
	else
	{
		unsigned int i;
		int ds, dt;
		msurface_t *surf;
	// check for impact on this node
		VectorCopy (mid, lightspot);
		//lightplane = node->plane;

		surf = cl.worldmodel->surfaces + node->firstsurface;
		for (i = 0;i < node->numsurfaces;i++, surf++)
		{
			float sfront, sback, dist;
			vec3_t raydelta;
			double dsfrac, dtfrac;

			if ((surf->flags & SURF_DRAWTILED) ||
				surf->lmvecscale[0] <= 0.0f || surf->lmvecscale[1] <= 0.0f ||
				(!surf->samples && (surf->extents[0] <= 0 || surf->extents[1] <= 0)))
				continue;	// no lightmaps or zero-sized/degenerate lightmap transform

		// ericw -- added double casts to force 64-bit precision.
		// Without them the zombie at the start of jam3_ericw.bsp was
		// incorrectly being lit up in SSE builds.
			dsfrac = DoublePrecisionDotProduct (mid, surf->lmvecs[0]) + surf->lmvecs[0][3];
			dtfrac = DoublePrecisionDotProduct (mid, surf->lmvecs[1]) + surf->lmvecs[1][3];
			if (dsfrac < 0 || dtfrac < 0)
				continue;

			if (dsfrac > surf->extents[0] || dtfrac > surf->extents[1])
				continue;
			ds = dsfrac;
			dt = dtfrac;
			dsfrac -= ds;
			dtfrac -= dt;

			if (surf->plane->type < 3)
			{
				sfront = rayorg[surf->plane->type] - surf->plane->dist;
				sback = end[surf->plane->type] - surf->plane->dist;
			}
			else
			{
				sfront = DotProduct(rayorg, surf->plane->normal) - surf->plane->dist;
				sback = DotProduct(end, surf->plane->normal) - surf->plane->dist;
			}
			VectorSubtract(end, rayorg, raydelta);
			dist = sfront / (sfront - sback) * VectorLength(raydelta);

			if (!surf->samples)
			{
				// We hit a surface that is flagged as lightmapped, but doesn't have actual lightmap info.
				// Instead of just returning black, we'll keep looking for nearby surfaces that do have valid samples.
				// This fixes occasional pitch-black models in otherwise well-lit areas in DOTM (e.g. mge1m1, mge4m1)
				// caused by overlapping surfaces with mixed lighting data.
				const float nearby = 8.f;
				dist += nearby;
				*maxdist = q_min(*maxdist, dist);
				continue;
			}

			if (dist < *maxdist)
			{
                aliaslight_sample_t stack_sample;
                aliaslight_sample_t *lightsample = sample ? sample : &stack_sample;
                R_LightPointStoreSample (lightsample, node->firstsurface + (int)i, ds, dt, dsfrac, dtfrac);
                R_LightPointEvaluateSample (lightsample, color);
			}
			return true; // success
		}

	// go down back side
        return RecursiveLightPointSample (color, node->children[front >= 0], rayorg, mid, end, maxdist, sample);
	}
}

static int RecursiveLightPoint (vec3_t color, mnode_t *node, vec3_t rayorg, vec3_t start, vec3_t end, float *maxdist)
{
    return RecursiveLightPointSample (color, node, rayorg, start, end, maxdist, NULL);
}

/*
=============
R_LightPoint -- johnfitz -- replaced entire function for lit support via lordhavoc
=============
*/
int R_LightPoint (vec3_t p)
{
	vec3_t		end;
	float		maxdist = 8192.f; //johnfitz -- was 2048

	if (!cl.worldmodel || !cl.worldmodel->lightdata) // woods
	{
		lightcolor[0] = lightcolor[1] = lightcolor[2] = 255;
		return 255;
	}

	if (cl.worldmodel->lightgrid && mod_lightgrid.value &&
		BSPX_LightGridValue(cl.worldmodel->lightgrid, p, lightcolor))
		return R_LightPointAverage ();

	end[0] = p[0];
	end[1] = p[1];
	end[2] = p[2] - maxdist;

	R_LightPointSetAmbient (lightcolor);
	RecursiveLightPoint (lightcolor, cl.worldmodel->nodes, p, p, end, &maxdist);
	return R_LightPointAverage ();
}

static int R_LightPointTraceSample (vec3_t p, aliaslight_sample_t *sample)
{
    vec3_t        end;
    float        maxdist = 8192.f; //johnfitz -- was 2048

    if (sample)
        memset (sample, 0, sizeof(*sample));

    if (!cl.worldmodel || !cl.worldmodel->lightdata) // woods
        return R_LightPoint (p);

    if (cl.worldmodel->lightgrid && mod_lightgrid.value &&
        BSPX_LightGridValue(cl.worldmodel->lightgrid, p, lightcolor))
        return R_LightPointAverage ();

    end[0] = p[0];
    end[1] = p[1];
    end[2] = p[2] - maxdist;

    {
        float spot0 = lightspot[0];

        // A trace that never crosses a plane leaves lightspot as the previous
        // caller set it; flag that so such a miss is never replayed from cache.
        lightspot[0] = FLT_MAX;
        R_LightPointSetAmbient (lightcolor);
        RecursiveLightPointSample (lightcolor, cl.worldmodel->nodes, p, p, end, &maxdist, sample);
        if (lightspot[0] == FLT_MAX)
            lightspot[0] = spot0;
        else if (sample)
        {
            sample->spotset = true;
            VectorCopy (lightspot, sample->lightspot);
        }
    }
    return R_LightPointAverage ();
}

static int R_LightPointEvaluateCachedSample (const aliaslight_sample_t *sample)
{
    R_LightPointSetAmbient (lightcolor);
    if (sample)
    {
        if (sample->spotset)
            VectorCopy (sample->lightspot, lightspot);
        if (sample->valid)
            R_LightPointEvaluateSample (sample, lightcolor);
    }
    return R_LightPointAverage ();
}

static int R_LightPointWithRaise (vec3_t p, float raise)
{
    int result;

    result = R_LightPoint (p);
    if (!result && raise)
    {
        vec3_t lpos;
        VectorCopy (p, lpos);
        lpos[2] += raise;
        result = R_LightPoint (lpos);
    }
    return result;
}

static qboolean R_LightPointCacheEligible (entity_t *e, vec3_t p)
{
    if (!r_aliaslightcache.value || !e || !e->model)
        return false;
    // Keyed on world, model and exact origin below, so an entity need not sit at
    // its baseline: items and monsters that settle after the baseline was taken
    // (droptofloor, delayed monster starts) stay put and would re-trace each frame.
    if (e->model->type != mod_alias && e->model->type != mod_brush)
        return false;
    if (e->effects & (EF_BRIGHTLIGHT|EF_DIMLIGHT|EF_CANDLELIGHT|EF_RED|EF_BLUE|EF_GREEN))
        return false;
    if ((e->eflags & EFLAGS_VIEWMODEL) || e->netstate.tagentity)
        return false;
    if (!cl.worldmodel || !cl.worldmodel->lightdata)
        return false;
    if (cl.worldmodel->lightgrid && mod_lightgrid.value)
        return false;
    if (!VectorCompare (p, e->origin))
        return false;
    return true;
}

int R_LightPointCachedAlias (entity_t *e, vec3_t p, float raise)
{
    aliaslight_cache_t *cache;
    int result;
    float ambient;

    if (!R_LightPointCacheEligible (e, p))
        return R_LightPointWithRaise (p, raise);

    cache = &e->aliaslightcache;
    if (!cache->valid
        || cache->worldmodel != cl.worldmodel
        || cache->worldsurfaces != cl.worldmodel->surfaces
        || cache->lighting_generation != cl.worldmodel->lighting_generation
        || cache->model != e->model
        || !VectorCompare (cache->origin, p))
    {
        memset (cache, 0, sizeof(*cache));
        cache->valid = true;
        cache->worldmodel = cl.worldmodel;
        cache->worldsurfaces = cl.worldmodel->surfaces;
        cache->lighting_generation = cl.worldmodel->lighting_generation;
        cache->model = e->model;
        VectorCopy (p, cache->origin);
        // A miss (no lit surface below) is cached as ambient-only, like the
        // raised sample already was, instead of being traced twice per frame --
        // unless it left no lightspot of its own, which only a fresh trace
        // reproduces (the stale spot differs per caller).
        R_LightPointTraceSample (p, &cache->base);
        if (!cache->base.valid && !cache->base.spotset)
        {
            cache->valid = false;
            return R_LightPointWithRaise (p, raise);
        }
    }

    ambient = CLAMP(0.0f, r_ambient.value, 255.0f);
    if (cache->eval_valid
        && cache->eval_lightstyle_gen == r_lightstyle_gen
        && cache->eval_ambient == ambient
        && (cache->eval_raise == raise || (cache->eval_result != 0 && cache->eval_raise == 0.0f)))
    {
        VectorCopy (cache->eval_lightcolor, lightcolor);
        if (cache->eval_spotset)
            VectorCopy (cache->eval_lightspot, lightspot);
        return cache->eval_result;
    }

    result = R_LightPointEvaluateCachedSample (&cache->base);
    cache->eval_spotset = cache->base.spotset;
    if (!result && raise)
    {
        if (!cache->raised_valid)
        {
            vec3_t lpos;
            VectorCopy (p, lpos);
            lpos[2] += raise;
            R_LightPointTraceSample (lpos, &cache->raised);
            cache->raised_valid = true;
        }
        result = R_LightPointEvaluateCachedSample (&cache->raised);
        // A raised miss leaves the base trace's lightspot in place; keep caching it.
        cache->eval_spotset = cache->eval_spotset || cache->raised.spotset;
    }

    cache->eval_valid = true;
    cache->eval_lightstyle_gen = r_lightstyle_gen;
    cache->eval_ambient = ambient;
    cache->eval_raise = raise;
    cache->eval_result = result;
    VectorCopy (lightcolor, cache->eval_lightcolor);
    if (cache->eval_spotset)
        VectorCopy (lightspot, cache->eval_lightspot);
    return result;
}
