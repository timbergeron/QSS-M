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

#ifndef _QUAKE_RENDER_H
#define _QUAKE_RENDER_H

// refresh.h -- public interface to refresh functions

#define	MAXCLIPPLANES	11

#define	TOP_RANGE		16			// soldier uniform colors
#define	BOTTOM_RANGE	96

//=============================================================================

typedef struct efrag_s
{
	struct efrag_s		*leafnext;
	struct entity_s		*entity;
} efrag_t;

//johnfitz -- for lerping
#define LERP_MOVESTEP	(1<<0) //this is a MOVETYPE_STEP entity, enable movement lerp
#define LERP_RESETANIM	(1<<1) //disable anim lerping until next anim frame
#define LERP_RESETANIM2	(1<<2) //set this and previous flag to disable anim lerping for two anim frames
#define LERP_RESETMOVE	(1<<3) //disable movement lerping until next origin/angles change
#define LERP_FINISH		(1<<4) //use lerpfinish time from server update instead of assuming interval of 0.1
#define LERP_EXPLICIT	(1<<5) //for csqc, using explicit frame1/2+frac+times
#define LERP_WRESET		(1<<6) //woods weapon change complete reset #wplerp
#define LERP_ROGUE_MD5		(1<<7) // the previous draw used the shared MD5 skin

//johnfitz

typedef struct entity_s entity_t; // woods #clmrotate
typedef float vec_t; // woods #clmrotate
typedef vec_t vec3_t[3]; // woods #clmrotate

#define MAX_ATTACHMENT_DEPTH 10

qboolean R_GetAliasTag (entity_t *ent, int tag, float out[3][4]);

qboolean CL_ApplyModelRotation(entity_t* ent, vec3_t angles, float time); // woods #clmrotate

typedef struct aliaslight_sample_s
{
    qboolean                valid;
    int                        surfindex;
    int                        ds, dt;
    double                    dsfrac, dtfrac;
    vec3_t                    lightspot;
    qboolean                spotset;    // the trace wrote lightspot (a miss may not)
} aliaslight_sample_t;

typedef struct aliaslight_cache_s
{
    qboolean                valid;
    struct qmodel_s            *worldmodel;
    struct msurface_s        *worldsurfaces;
    unsigned int            lighting_generation;
    struct qmodel_s            *model;
    vec3_t                    origin;
    aliaslight_sample_t        base;
    aliaslight_sample_t        raised;
    qboolean                raised_valid;
    qboolean                eval_valid;
    qboolean                eval_spotset;
    unsigned int            eval_lightstyle_gen;
    float                   eval_ambient;
    float                   eval_raise;
    int                     eval_result;
    vec3_t                  eval_lightcolor;
    vec3_t                  eval_lightspot;
} aliaslight_cache_t;

// Scene-only flags set by CSQC addentity.
#define CSQC_RENDER_DEPTHHACK   (1u << 0)
#define CSQC_RENDER_AXIS        (1u << 1)
#define CSQC_RENDER_FIRSTPERSON (1u << 2)
#define CSQC_RENDER_MIRRORED    (1u << 3)

typedef struct entity_s
{
	qboolean				forcelink;		// model changed
	qboolean				snapped;		// placed with no lerp from its previous spot (new, reappeared, rewound); cleared by CL_RelinkEntities

	int						update_type;
	int						csqc_scene_key; // addentity identity for removeentity
	byte                    csqc_renderflags;
	vec3_t                  csqc_axis[3]; // forward, left, up

	entity_state_t			baseline;		// to fill in defaults in updates
	entity_state_t			netstate;		// the latest network state

	double					msgtime;		// time of last update
	double					spawntime;		// woods (iw) #democontrols
	vec3_t					msg_origins[2];	// last two updates (0 is newest)
	vec3_t					origin;
	vec3_t					msg_angles[2];	// last two updates (0 is newest)
	vec3_t					angles;
	struct qmodel_s			*model;			// NULL = no model
    aliaslight_cache_t        aliaslightcache;    // cached static alias model lightpoint
	struct efrag_s			*efrag;			// linked list of efrags
	int						frame;
	float					syncbase;		// for client-side animations
	int						effects;		// light, particles, etc
	int						skinnum;		// for Alias models
	int						visframe;		// last frame this entity was
											//  found in an active leaf
	int						alias_outline_order; // visible-list order for deferred outline blending
	qboolean				alias_outline_instfill; // queued from the instanced fill, so its replay may be instanced too

	int						dlightframe;	// dynamic lighting
	unsigned int			teleportvisframe; // independent stamp for each teleporter subview
	int						dlightbits;
	qboolean				is_static;		// true for static entities stored in cl.static_entities
	qboolean				is_client_candle;	// client-side light_candle decoration

// FIXME: could turn these into a union
	struct mnode_s			*topnode;		// for bmodels, first world node
											//  that splits bmodel, or NULL if
											//  not split

	byte					eflags;			//spike -- mostly a mirror of netstate, but handles tag inheritance (eww!)
	byte					alpha;			//johnfitz -- alpha
	byte					lerpflags;		//johnfitz -- lerping

	// woods #clmrotate
	
	qboolean				obsend;				
	struct qmodel_s			*rot_prev_model;	// last model we processed
	qboolean				rot_started;		// has spun at least once
	qboolean				rot_nonzero_seen;	// has seen net angles
	qboolean				rot_frozen;			// rotation is locked
	vec3_t					rot_base;			// QuakeC angles at spawn
	vec3_t					rot_last;			// pose used last frame (for freeze)
	vec3_t					rot_final;			// pose to reuse after freeze
	int						rot_last_host_framecount; // host frame we last advanced on

	union
	{
		struct
		{	//read-only lerp data for csqc...
			int frame2;
			float lerpfrac;
			float time[2];
		} snap;
		struct
		{	//updated by the model rendering code.
			float					lerpstart;		//johnfitz -- animation lerping
			float					lerptime;		//johnfitz -- animation lerping
			short					previouspose;	//johnfitz -- animation lerping
			short					currentpose;	//johnfitz -- animation lerping
		} state;
	} lerp;
	float					lerpfinish;		//johnfitz -- lerping -- server sent us a more accurate interval, use it instead of 0.1
//	short					futurepose;		//johnfitz -- animation lerping
	float					movelerpstart;	//johnfitz -- transform lerping
	vec3_t					previousorigin;	//johnfitz -- transform lerping
	vec3_t					currentorigin;	//johnfitz -- transform lerping
	vec3_t					previousangles;	//johnfitz -- transform lerping
	vec3_t					currentangles;	//johnfitz -- transform lerping

	float					traildelay;		// woods time left until next particle trail update (ironwail) #pemission
	vec3_t					trailorg;		// woods previous particle trail point (ironwail) #pemission

	struct trailstate_s		*trailstate;	//spike -- managed by the particle system, so we don't loose our position and spawn the wrong number of particles, and we can track beams etc
	struct trailstate_s		*emitstate;		//spike -- for effects which are not so static.
	int						shadow_state;    // woods -- #shadow -- flag to indicate if the shadow is valid

	// R_SetupView's view-contents test: the leaf of this entity's model last
	// found for contentspos, which stays right within contentsradius
	struct qmodel_s			*contentsmodel;
	int						contentsgeneration;
	vec3_t					contentspos;
	float					contentsradius;
	struct mleaf_s			*contentsleaf;
} entity_t;

typedef struct
{
	qboolean orthographic;
	qboolean nearclip_set, farclip_set;
	float nearclip, farclip;
	float offset[2];
} view_projection_t;

typedef struct
{
	view_projection_t projection;
	qboolean hide_default_viewentity, viewentity_override;
	int viewentity;
	qboolean skyroom_override;
	vec3_t skyroom_origin;
	vec4_t skyroom_spin;
	int clearcolor; // 0: engine default, -1: preserve color, 1: clear viewport color
	qboolean skip_motionblur;
	qboolean draw_polygons;
} csqc_render_view_t;

// !!! if this is changed, it must be changed in asm_draw.h too !!!
typedef struct
{
	vrect_t		vrect;				// subwindow in video for refresh
									// FIXME: not need vrect next field here?
	vrect_t		aliasvrect;			// scaled Alias version
	int			vrectright, vrectbottom;	// right & bottom screen coords
	int			aliasvrectright, aliasvrectbottom;	// scaled Alias versions
	float		vrectrightedge;			// rightmost right edge we care about,
										//  for use in edge list
	float		fvrectx, fvrecty;		// for floating-point compares
	float		fvrectx_adj, fvrecty_adj; // left and top edges, for clamping
	int			vrect_x_adj_shift20;	// (vrect.x + 0.5 - epsilon) << 20
	int			vrectright_adj_shift20;	// (vrectright + 0.5 - epsilon) << 20
	float		fvrectright_adj, fvrectbottom_adj;
										// right and bottom edges, for clamping
	float		fvrectright;			// rightmost edge, for Alias clamping
	float		fvrectbottom;			// bottommost edge, for Alias clamping
	float		horizontalFieldOfView;	// at Z = 1.0, this many X is visible
										// 2.0 = 90 degrees
	float		xOrigin;			// should probably allways be 0.5
	float		yOrigin;			// between be around 0.3 to 0.5

	vec3_t		vieworg;
	vec3_t		viewangles;

	float		basefov;  // woods #zoom (ironwail)

	float		fov_x, fov_y;

	int			ambientlight;
	qboolean	drawworld;
	csqc_render_view_t csqc;
} refdef_t;


//
// refresh
//
extern	int		reinit_surfcache;


extern	refdef_t	r_refdef;
extern vec3_t	r_origin, vpn, vright, vup;


void R_Init (void);
void R_InitTextures (void);
void R_InitEfrags (void);
void R_RenderView (void);		// must set r_refdef first
void R_ViewChanged (vrect_t *pvrect, int lineadj, float aspect);
								// called whenever r_refdef or vid change
//void R_InitSky (struct texture_s *mt);	// called at level load

void R_CheckEfrags (void); //johnfitz
//void R_AddEfrags (entity_t *ent);
struct cl_static_entities_s;
extern unsigned int cl_static_entities_gen;
void CL_LinkStaticEnt(struct cl_static_entities_s *ent);

void R_NewMap (void);


void R_ParseParticleEffect (void);
void R_RunParticleEffect (vec3_t org, vec3_t dir, int color, int count);
void R_RocketTrail (vec3_t start, vec3_t end, int type);
void R_EntityParticles (entity_t *ent);
void R_BlobExplosion (vec3_t org);
void R_ParticleExplosion (vec3_t org);
void R_ParticleExplosion2 (vec3_t org, int colorStart, int colorLength);
void R_LavaSplash (vec3_t org);
void R_TeleportSplash (vec3_t org);

void R_PushDlights (void);


//
// surface cache related
//
extern	int		reinit_surfcache;	// if 1, surface cache is currently empty and

int	D_SurfaceCacheForRes (int width, int height);
void D_FlushCaches (void);
void D_DeleteSurfaceCache (void);
void D_InitCaches (void *buffer, int size);
void R_SetVrect (vrect_t *pvrect, vrect_t *pvrectin, int lineadj);

#endif	/* _QUAKE_RENDER_H */
