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

//r_alias.c -- alias model rendering

#include "quakedef.h"

extern cvar_t r_drawflat, gl_overbright_models, gl_fullbrights, r_lerpmodels, r_lerpmove; //johnfitz
extern cvar_t scr_fov, cl_gun_fovscale; // woods #zoom (ironwail)
extern cvar_t r_coloredpowerupglow; // woods
extern cvar_t r_model_light_desat; // woods - #desat
extern cvar_t r_model_light_desat_list; // woods - #desat
extern cvar_t r_outline; // woods #obmodelslist #routline
extern cvar_t r_outline_minpixels; // woods #routline
extern cvar_t r_nooutline_list; // woods #routline

extern qboolean nameInList(const char* list, const char* name); // woods #desat #routline
extern qboolean IsOneVsOneMatch(void); // woods #routline
extern void R_GetEntityBounds(const entity_t *e, vec3_t mins, vec3_t maxs); // woods #routline
void Matrix3x4_RM_Transform4(const float* matrix, const float* vector, float* product); // woods #routline

typedef enum alias_outline_phase_e
{
	ALIAS_OUTLINE_PHASE_NORMAL,
	ALIAS_OUTLINE_PHASE_MASK,
	ALIAS_OUTLINE_PHASE_RING,
	ALIAS_OUTLINE_PHASE_SCRUB,
	ALIAS_OUTLINE_PHASE_SINGLE_SURFACE,
	ALIAS_OUTLINE_PHASE_GRENADE_GLOW
} alias_outline_phase_t;

static alias_outline_phase_t r_alias_outline_phase = ALIAS_OUTLINE_PHASE_NORMAL;
static qboolean r_alias_outline_collecting;
static entity_t *r_deferred_alias_outlines[MAX_EDICTS];
static int r_num_deferred_alias_outlines;
static qboolean r_alias_outline_order_changed;
// Stencil value/bits the replay's mask and ring passes use. The legacy replay
// masks with 1 in bit 0x01 and scrubs it back to 0 after every model; with
// enough stencil bits each model gets its own value instead, so the ring pass
// ("not my value") needs no scrub draw and one clear ends the replay.
static GLuint r_alias_outline_ref = 1, r_alias_outline_refmask = 0x01;
static qboolean r_alias_outline_unique;
static qboolean r_alias_stencil_bit1_dirty; // true when a normal alias fill wrote bit 0x01

static qboolean R_QueueDeferredAliasOutline(entity_t *e, qboolean instfill)
{
	int i;

	for (i = 0; i < r_num_deferred_alias_outlines; ++i)
		if (r_deferred_alias_outlines[i] == e)
			return true;

	if (r_num_deferred_alias_outlines < countof(r_deferred_alias_outlines))
	{
		e->alias_outline_instfill = instfill;
		if (r_num_deferred_alias_outlines &&
			r_deferred_alias_outlines[r_num_deferred_alias_outlines - 1]->alias_outline_order > e->alias_outline_order)
			r_alias_outline_order_changed = true;
		r_deferred_alias_outlines[r_num_deferred_alias_outlines++] = e;
		return true;
	}

	return false;
}

#define GRENADE_GLOW_SHELLS 8

typedef struct
{
	float surface[4];	// rgb the skin is pulled toward (may exceed 1), alpha is how far
	float halo[4];		// rgb and strength of the rim around the model
	float halo_width;	// world units
} grenade_glow_t;

static entity_t *r_grenade_glows[MAX_EDICTS];
static int r_num_grenade_glows;

static void R_QueueGrenadeGlow(entity_t *e)
{
	int i;

	for (i = 0; i < r_num_grenade_glows; ++i)	// multi-surface models arrive per surface
		if (r_grenade_glows[i] == e)
			return;
	if (r_alias_outline_collecting && r_num_grenade_glows < countof(r_grenade_glows))
		r_grenade_glows[r_num_grenade_glows++] = e;
}

cvar_t	gl_lightning_alpha = {"gl_lightning_alpha","1"}; // woods #lightalpha

const float	r_avertexnormals[NUMVERTEXNORMALS][3] = {
#include "anorms.h"
};

extern vec3_t	lightcolor; //johnfitz -- replaces "float shadelight" for lit support

// precalculated dot products for quantized angles
#define SHADEDOT_QUANT 16
static const float	r_avertexnormal_dots[SHADEDOT_QUANT][256] = {
#include "anorm_dots.h"
};

extern	vec3_t			lightspot;

static const float	*shadedots = r_avertexnormal_dots[0];
static vec3_t	shadevector;

float	entalpha; //johnfitz

qboolean	overbright; //johnfitz

qboolean shading = true; //johnfitz -- if false, disable vertex shading for various reasons (fullbright, r_lightmap, showtris, etc)

//johnfitz -- struct for passing lerp information to drawing functions
typedef struct {
	short pose1;
	short pose2;
	float blend;
	vec3_t origin;
	vec3_t angles;
	bonepose_t *bonestate;
} lerpdata_t;
//johnfitz

enum
{
	ALIAS_GLSL_BASIC,
	ALIAS_GLSL_SKELETAL,
	ALIAS_GLSL_MODES
};
typedef struct
{
	int maxbones;

	GLuint program;

	// uniforms used in vert shader
	GLint bonesLoc;
	GLint md5NormalsLoc; // woods #routline #powershell
	GLint blendLoc;
	GLint shadevectorLoc;
	GLint lightColorLoc;

	// uniforms used in frag shader
	GLint texLoc;
	GLint lowerTexLoc;
	GLint upperTexLoc;
	GLint fullbrightTexLoc;
	GLint useFullbrightTexLoc;
	GLint useOverbrightLoc;
	GLint useAlphaTestLoc;
	GLint alphaRangeLoc;
	GLint colorTintLoc;
	GLint outlineWidthLoc; // woods #routline
	GLint isOutlinePassLoc; // woods #routline
	GLint xrayPullLoc; // woods #routline -- non-instanced programs only
	GLint outlineColorLoc; // woods #routline
	GLint shellTexLoc; // woods #powershell
	GLint useShellTexLoc; // woods #powershell
	GLint clTimeLoc; // woods #powershell
	GLint shellColorLoc; // woods #powershell
	GLint shellAlphaLoc; // woods #powershell
	GLint shellModeLoc; // woods #powershell
	GLint shellTimeLoc; // woods #powershell
	GLint shellWaveParamsLoc; // woods #powershell
	GLint fogModeLoc;
	GLint grenadeGlowLoc;
} aliasglsl_t;
static aliasglsl_t r_alias_glsl[ALIAS_GLSL_MODES];
static aliasglsl_t r_alias_inst_glsl;

cvar_t gl_alias_instancing = {"gl_alias_instancing", "1", CVAR_ARCHIVE};

// tb -- Alias programs created during a vid_restart performed while disconnected
// can render models black or with garbage skinning after the next map loads.
// We record whether the current programs were compiled in that suspect state so
// R_NewMap can recompile them once.
qboolean gl_alias_shaders_compiled_disconnected = false;
qboolean gl_alias_shaders_compiling_disconnected_restart = false;

#define pose1VertexAttrIndex 0
#define pose1NormalAttrIndex 1
#define pose2VertexAttrIndex 2
#define pose2NormalAttrIndex 3
#define texCoordsAttrIndex 4
#define vertColoursAttrIndex 5

#define aliasInstMat0AttrIndex 5
#define aliasInstMat1AttrIndex 6
#define aliasInstMat2AttrIndex 7
#define aliasInstMat3AttrIndex 8
#define aliasInstLightAttrIndex 9
#define aliasInstShadeBlendAttrIndex 10

#define boneWeightAttrIndex pose2VertexAttrIndex
#define boneIndexAttrIndex pose2NormalAttrIndex

#define ALIAS_UPPER_TEXTURE_UNIT_INDEX 3
#define ALIAS_EXTRA_SHELL_TEXTURE_UNIT_INDEX 4

// OpenGL takes a byte offset for bound VBOs and a real pointer for client arrays.
static inline const void *GL_AliasVertexOffset (const qmodel_t *model, size_t offset)
{
	return model->meshvboptr ? model->meshvboptr + offset : (const void *)(uintptr_t)offset;
}

/*
=============
GLARB_GetXYZOffset

Returns the offset of the first vertex's meshxyz_t.xyz in the vbo for the given
model and pose.
=============
*/
static const void *GLARB_GetXYZOffset_MDL (const qmodel_t *model, aliashdr_t *hdr, int pose)
{
	const size_t xyzoffs = offsetof (meshxyz_mdl_t, xyz);
	return GL_AliasVertexOffset (model, hdr->vbovertofs + ((size_t)hdr->numverts_vbo * pose * sizeof (meshxyz_mdl_t)) + xyzoffs);
}
static const void *GLARB_GetXYZOffset_MDLQF (const qmodel_t *model, aliashdr_t *hdr, int pose)
{
	const size_t xyzoffs = offsetof (meshxyz_mdl16_t, xyz);
	return GL_AliasVertexOffset (model, hdr->vbovertofs + ((size_t)hdr->numverts_vbo * pose * sizeof (meshxyz_mdl16_t)) + xyzoffs);
}
static const void *GLARB_GetXYZOffset_MD3 (const qmodel_t *model, aliashdr_t *hdr, int pose)
{
	const size_t xyzoffs = offsetof (meshxyz_md3_t, xyz);
	return GL_AliasVertexOffset (model, hdr->vbovertofs + ((size_t)hdr->numverts_vbo * pose * sizeof (meshxyz_md3_t)) + xyzoffs);
}

/*
=============
GLARB_GetNormalOffset

Returns the offset of the first vertex's meshxyz_t.normal in the vbo for the
given model and pose.
=============
*/
static const void *GLARB_GetNormalOffset_MDL (const qmodel_t *model, aliashdr_t *hdr, int pose)
{
	const size_t normaloffs = offsetof (meshxyz_mdl_t, normal);
	return GL_AliasVertexOffset (model, hdr->vbovertofs + ((size_t)hdr->numverts_vbo * pose * sizeof (meshxyz_mdl_t)) + normaloffs);
}
static const void *GLARB_GetNormalOffset_MDLQF (const qmodel_t *model, aliashdr_t *hdr, int pose)
{
	const size_t normaloffs = offsetof (meshxyz_mdl16_t, normal);
	return GL_AliasVertexOffset (model, hdr->vbovertofs + ((size_t)hdr->numverts_vbo * pose * sizeof (meshxyz_mdl16_t)) + normaloffs);
}
static const void *GLARB_GetNormalOffset_MD3 (const qmodel_t *model, aliashdr_t *hdr, int pose)
{
	const size_t normaloffs = offsetof (meshxyz_md3_t, normal);
	return GL_AliasVertexOffset (model, hdr->vbovertofs + ((size_t)hdr->numverts_vbo * pose * sizeof (meshxyz_md3_t)) + normaloffs);
}

/*
=============
GLAlias_CreateShaders
=============
*/
static qboolean r_alias_skeletal_attempted;

static struct
{
	GLuint basic_vs, basic_fs, basic_prog;
	GLuint inst_vs, inst_fs, inst_prog;
} r_alias_pending;

static const glsl_attrib_binding_t r_alias_bindings[] = {
	{ "TexCoords", texCoordsAttrIndex },
	{ "Pose1Vert", pose1VertexAttrIndex },
	{ "Pose1Normal", pose1NormalAttrIndex },
	{ "Pose2Vert", pose2VertexAttrIndex },
	{ "Pose2Normal", pose2NormalAttrIndex },
	{ "VertColours", vertColoursAttrIndex }
};

static const glsl_attrib_binding_t r_alias_instanced_bindings[] = {
	{ "TexCoords", texCoordsAttrIndex },
	{ "Pose1Vert", pose1VertexAttrIndex },
	{ "Pose1Normal", pose1NormalAttrIndex },
	{ "Pose2Vert", pose2VertexAttrIndex },
	{ "Pose2Normal", pose2NormalAttrIndex },
	{ "InstMat0", aliasInstMat0AttrIndex },
	{ "InstMat1", aliasInstMat1AttrIndex },
	{ "InstMat2", aliasInstMat2AttrIndex },
	{ "InstMat3", aliasInstMat3AttrIndex },
	{ "InstLight", aliasInstLightAttrIndex },
	{ "InstShadeBlend", aliasInstShadeBlendAttrIndex }
};

static const GLchar r_alias_vert_source[] =
		"#version 110\n"
		"%s"
		"\n"
		"#ifndef INSTANCED\n"
		"uniform float ClTime;\n" // woods #powershell
		"varying vec2 ShellCoord;\n" // woods #powershell
		"varying vec2 ShellCoord2;\n" // woods #powershell
		"\n"
		"uniform int shellMode;\n"      // 0=normal, 1=outline, 2=shell
		"uniform float shellTime;\n"    // Time for animation
		"uniform vec4 shellWaveParams;\n" // x=amplitude, y=frequency, z=phase, w=unused
		"uniform float outlineWidth; // Amount to expand vertices\n" // woods #routline
		"uniform float xrayPull; // world units to slide each vertex toward the eye\n" // woods #routline
		"#endif\n"
		"uniform int isOutlinePass; // Indicates if this is the outline pass\n" // woods #routline
		"\n"
		"#ifdef INSTANCED\n"
		"attribute vec4 InstMat0;\n"
		"attribute vec4 InstMat1;\n"
		"attribute vec4 InstMat2;\n"
		"attribute vec4 InstMat3;\n"
		"attribute vec4 InstLight;\n"
		"attribute vec4 InstShadeBlend;\n"
		"#define AliasShadeVector InstShadeBlend.xyz\n"
		"#define AliasLightColor InstLight\n"
		"#define AliasBlend InstShadeBlend.w\n"
		"#else\n"
		"uniform vec3 ShadeVector;\n"
		"uniform vec4 LightColor;\n"
		"#define AliasShadeVector ShadeVector\n"
		"#define AliasLightColor LightColor\n"
		"#define AliasBlend Blend\n"
		"#endif\n"
		"attribute vec4 TexCoords; // only xy are used \n"
		"attribute vec4 Pose1Vert;\n"
		"attribute vec3 Pose1Normal;\n"
		"#ifdef SKELETAL\n"
		"#define BoneWeight Pose2Vert\n"
		"#define BoneIndex Pose2Normal\n"
		"attribute vec4 BoneWeight;\n"
		"attribute vec4 BoneIndex;\n"
		"attribute vec4 VertColours;\n"
		"uniform vec4 BoneTable[MAXBONES*3];\n" //fixme: should probably try to use a UBO or SSBO.
		"uniform int md5Normals;\n" // woods #routline #powershell
		"#else\n"
		"#ifndef INSTANCED\n"
		"uniform float Blend;\n"
		"#endif\n"
		"attribute vec4 Pose2Vert;\n"
		"attribute vec3 Pose2Normal;\n"
		"#endif\n"
		"\n"
		"varying float FogFragCoord;\n"
		"\n"
		"float r_avertexnormal_dot(vec3 vertexnormal) // from MH \n"
		"{\n"
		"        float dot = dot(vertexnormal, AliasShadeVector);\n"
		"        // wtf - this reproduces anorm_dots within as reasonable a degree of tolerance as the >= 0 case\n"
		"        if (dot < 0.0)\n"
		"            return 1.0 + dot * (13.0 / 44.0);\n"
		"        else\n"
		"            return 1.0 + dot;\n"
		"}\n"
		"void main()\n"
		"{\n"
		"	gl_TexCoord[0] = TexCoords;\n"
		"\n"
		"	vec4 lerpedVert;\n" // woods #routline
		"#ifndef INSTANCED\n"
		"	vec3 lerpedNormal = vec3(0.0);\n" // woods #routline
		"\n" // woods #powershell
		"	float s = TexCoords.x + sin(0.4 * (ClTime + TexCoords.y));\n"
		"	s *= -140.0 * (0.5 / 64.0);\n"
		"	float t = TexCoords.y + sin(0.4 * (ClTime + TexCoords.x));\n"
		"	t *= -140.0 * (0.5 / 64.0);\n"
		"	ShellCoord = vec2(s, t);\n"
		"\n"
		"	float s2 = TexCoords.x + sin(0.4 * (-ClTime + TexCoords.y));\n"
		"	s2 *= -140.0 * (0.5 / 64.0);\n"
		"	float t2 = TexCoords.y + sin(0.4 * (-ClTime + TexCoords.x));\n"
		"	t2 *= -140.0 * (0.5 / 64.0);\n"
		"	ShellCoord2 = vec2(s2, t2);\n"
		"#endif\n"
		"\n"
		"#ifdef SKELETAL\n"
		"	mat4 wmat;"
		"	wmat[0]  = BoneTable[0+3*int(BoneIndex.x)] * BoneWeight.x;"
		"	wmat[0] += BoneTable[0+3*int(BoneIndex.y)] * BoneWeight.y;"
		"	wmat[0] += BoneTable[0+3*int(BoneIndex.z)] * BoneWeight.z;"
		"	wmat[0] += BoneTable[0+3*int(BoneIndex.w)] * BoneWeight.w;"
		"	wmat[1]  = BoneTable[1+3*int(BoneIndex.x)] * BoneWeight.x;"
		"	wmat[1] += BoneTable[1+3*int(BoneIndex.y)] * BoneWeight.y;"
		"	wmat[1] += BoneTable[1+3*int(BoneIndex.z)] * BoneWeight.z;"
		"	wmat[1] += BoneTable[1+3*int(BoneIndex.w)] * BoneWeight.w;"
		"	wmat[2]  = BoneTable[2+3*int(BoneIndex.x)] * BoneWeight.x;"
		"	wmat[2] += BoneTable[2+3*int(BoneIndex.y)] * BoneWeight.y;"
		"	wmat[2] += BoneTable[2+3*int(BoneIndex.z)] * BoneWeight.z;"
		"	wmat[2] += BoneTable[2+3*int(BoneIndex.w)] * BoneWeight.w;"
		"	wmat[3] = vec4(0.0,0.0,0.0,1.0);\n"
		"	vec3 transformedNormal = normalize((vec4(Pose1Normal.xyz, 0.0) * wmat).xyz);\n"
		"	float dot1 = r_avertexnormal_dot(transformedNormal);\n"
		"\n"
		"	// Transform the vertex position\n" // woods #routline
		"	vec4 basePos = (vec4(Pose1Vert.xyz, 1.0) * wmat);\n"
		"	// MD5 normals point inward, so flip them for the outline and powerup shell expansion\n" // woods #routline #powershell
		"	lerpedNormal = md5Normals != 0 ? -transformedNormal : transformedNormal;\n"
		"\n"
		"	float outlineScale = 1.0;\n"
		"	if (isOutlinePass == 1 && outlineWidth > 0.0)\n"
		"	{\n"
		"		// Add the scaled normal for outline\n"
		"		lerpedVert = basePos + vec4(lerpedNormal * outlineWidth * outlineScale, 0.0);\n"
		"	}\n"
		"	else\n"
		"	{\n"
		"		lerpedVert = basePos;\n"
		"	}\n"
		"\n"
		"#else\n"
		"	// Vertex position interpolation\n" // woods #routline
		"	lerpedVert = mix(vec4(Pose1Vert.xyz, 1.0), vec4(Pose2Vert.xyz, 1.0), AliasBlend);\n"
		"	float dot1 = mix(r_avertexnormal_dot(Pose1Normal), r_avertexnormal_dot(Pose2Normal), AliasBlend);\n"
		"\n"
		"#ifndef INSTANCED\n"
		"	if ((isOutlinePass == 1 && outlineWidth > 0.0) || shellMode == 2)\n"
		"	{\n"
		"		lerpedNormal = normalize(mix(Pose1Normal, Pose2Normal, AliasBlend));\n"
		"		if (isOutlinePass == 1 && outlineWidth > 0.0)\n"
		"			lerpedVert.xyz += lerpedNormal * outlineWidth;\n"
		"	}\n"
		"#else\n"
		"	if (isOutlinePass == 1 && InstShadeBlend.x > 0.0)\n"
		"	{\n"
		"		vec3 lerpedNormal = normalize(mix(Pose1Normal, Pose2Normal, AliasBlend));\n"
		"		lerpedVert.xyz += lerpedNormal * InstShadeBlend.x;\n"
		"	}\n"
		"#endif\n"
		"\n"
		"#endif\n"
		"#ifndef INSTANCED\n"
		"	if (shellMode == 2)\n" // woods #powershell
		"	{\n"
		"		vec3 finalPos = lerpedVert.xyz;\n"
		"		vec3 normalDir = normalize(lerpedNormal);\n"
		"		finalPos += normalDir * outlineWidth;\n"
		"		float wave = sin(shellTime * shellWaveParams.y + dot(lerpedVert.xyz, vec3(0.1, 0.1, 0.1)));\n"
		"		finalPos += normalDir * wave * shellWaveParams.x;\n"
		"		lerpedVert = vec4(finalPos, 1.0);\n"
		"	}\n"
		"#endif\n"
		"#ifdef INSTANCED\n"
		"	mat4 InstanceMatrix = mat4(InstMat0, InstMat1, InstMat2, InstMat3);\n"
		"	gl_Position = gl_ModelViewProjectionMatrix * InstanceMatrix * lerpedVert;\n"
		"#else\n"
		"	if (xrayPull > 0.0)\n" // woods #routline
		"	{\n"
		"		// Slide along the view ray: same screen position, nearer depth, so\n"
		"		// a pixel only counts as hidden behind clearly nearer geometry.\n"
		"		// The outline extrusion is in mesh units; measure it in eye space\n"
		"		// so the margin always covers it, whatever the model's scale.\n"
		"		vec4 eyePos = gl_ModelViewMatrix * lerpedVert;\n"
		"		float pull = xrayPull;\n"
		"		if (isOutlinePass == 1 && outlineWidth > 0.0)\n"
		"			pull += length((gl_ModelViewMatrix * vec4(lerpedNormal * outlineWidth, 0.0)).xyz);\n"
		"		float eyeDist = length(eyePos.xyz);\n"
		"		if (eyeDist > 0.0)\n"
		"			eyePos.xyz -= eyePos.xyz * (min(pull, 0.5 * eyeDist) / eyeDist);\n"
		"		gl_Position = gl_ProjectionMatrix * eyePos;\n"
		"	}\n"
		"	else\n"
		"		gl_Position = gl_ModelViewProjectionMatrix * lerpedVert;\n"
		"#endif\n"
		"	FogFragCoord = gl_Position.w;\n"
		"#ifdef INSTANCED\n"
		"	if (isOutlinePass != 0)\n"
		"		gl_FrontColor = AliasLightColor;\n"
		"	else\n"
		"		gl_FrontColor = AliasLightColor * vec4(vec3(dot1), 1.0);\n"
		"#else\n"
		"	gl_FrontColor = AliasLightColor * vec4(vec3(dot1), 1.0);\n"
		"#endif\n"
		"#ifdef SKELETAL\n"
		"	gl_FrontColor *= VertColours;\n"	//this is basically only useful for vertex alphas.
		"#endif\n"
		"}\n";

	static const GLchar r_alias_frag_source[] =
			"#version 110\n"
			"%s"
			"\n"
			"uniform sampler2D Tex;\n"
			"#ifndef INSTANCED\n"
			"uniform sampler2D LowerTex;\n"	//team colour
			"uniform sampler2D UpperTex;\n"	//personal colour
			"uniform sampler2D ShellTex;\n" // woods #powershell
			"uniform bool UseShellTex;\n" // woods #powershell
			"uniform vec3 ShellColor;\n" // woods #powershell
			"uniform float ShellAlpha;\n" // woods #powershell
			"uniform float shellTime;\n" // woods #powershell
			"uniform vec4 outlineColor;\n" // woods #routline
			"uniform vec4 GrenadeGlow;\n"
			"varying vec2 ShellCoord;\n" // woods #powershell
			"varying vec2 ShellCoord2;\n" // woods #powershell
			"#endif\n"
			"uniform int isOutlinePass;\n" // woods #routline
			"uniform sampler2D FullbrightTex;\n"
			"uniform bool UseFullbrightTex;\n"
			"uniform bool UseOverbright;\n"
			"uniform bool UseAlphaTest;\n"
			"#ifndef INSTANCED\n"
			"uniform vec2 AlphaRange;\n"	//skin alpha kept by UseAlphaTest: at least x, below y
			"#else\n"
			"const vec2 AlphaRange = vec2(0.666, 2.0);\n"
			"#endif\n"
			"uniform vec4 ColourTint[3];\n"	//base+bot+top+fb
			"uniform int FogMode;\n"
			"\n"
			"varying float FogFragCoord;\n"
			"\n"
			"float FogFactor(float dist)\n"
			"{\n"
			"	if (FogMode == 1)\n"
			"		return (gl_Fog.end - dist) / (gl_Fog.end - gl_Fog.start);\n"
			"	if (FogMode == 2)\n"
			"		return exp(-gl_Fog.density * dist);\n"
			"	return exp(-gl_Fog.density * gl_Fog.density * dist * dist);\n"
			"}\n"
			"\n"
			"float FogDitherHash(vec2 p)\n"
			"{\n"
			"	return fract(52.9829189 * fract(p.x * 0.06711056 + p.y * 0.00583715));\n"
			"}\n"
			"\n"
			"float FogDither()\n"
			"{\n"
			"	vec2 p = floor(gl_FragCoord.xy);\n"
			"	return (FogDitherHash(p) + FogDitherHash(p + vec2(17.0, 29.0)) - 1.0) * (1.0 / 255.0);\n"
			"}\n"
			"\n"
			"void main()\n"
			"{\n"
			"#ifndef INSTANCED\n"
			"    if (isOutlinePass == 4)\n"
			"    {\n"
			"        if (UseAlphaTest && texture2D(Tex, gl_TexCoord[0].xy).a < 0.666) discard;\n"
			"        float fog = clamp(FogFactor(FogFragCoord), 0.0, 1.0) * gl_Fog.color.a;\n"
			"        gl_FragColor = vec4(outlineColor.rgb, outlineColor.a * fog);\n"
			"        return;\n"
			"    }\n"
			"    if (isOutlinePass == 1 || isOutlinePass == 3)\n" // woods #powershell -- flat outline or glow
			"    {\n"
			"        gl_FragColor = outlineColor;\n"
			"        return;\n"
			"    }\n"
			"    else if (isOutlinePass == 2)\n" // woods #powershell
			"    {\n"
			"        float pattern = sin(gl_TexCoord[0].x * 10.0 + shellTime) * \n"
			"                       sin(gl_TexCoord[0].y * 10.0 + shellTime) * 0.25 + 0.75;\n"
			"        gl_FragColor = vec4(outlineColor.rgb * pattern, outlineColor.a);\n"
			"        return;\n"
			"    }\n"
			"#else\n"
			"    if (isOutlinePass != 0)\n"
			"    {\n"
			"        gl_FragColor = gl_Color;\n"
			"        return;\n"
			"    }\n"
			"#endif\n"
			"\n"
			"	vec4 result = texture2D(Tex, gl_TexCoord[0].xy);\n"	//base
			"	float diffuse_a = result.a;\n"	// the skin's own alpha; shells and fullbrights only change colour
			"\n"
			"#ifndef INSTANCED\n"
			"	if (UseShellTex)\n" // woods #powershell
			"	{\n"
			"		vec4 shell1 = texture2D(ShellTex, ShellCoord);\n"
			"		float brightness1 = shell1.r;\n"
			"		vec3 coloredShell1 = mix(vec3(1.0), ShellColor, brightness1);\n"
			"		shell1.rgb *= coloredShell1;\n"
			"		shell1.a = brightness1 * ShellAlpha;\n"
			"\n"
			"		vec4 shell2 = texture2D(ShellTex, ShellCoord2);\n"
			"		float brightness2 = shell2.r;\n"
			"		vec3 coloredShell2 = mix(vec3(1.0), ShellColor, brightness2);\n"
			"		shell2.rgb *= coloredShell2;\n"
			"		shell2.a = brightness2 * ShellAlpha;\n"
			"\n"
			"		vec4 combinedShell = mix(shell1, shell2, 0.5);\n"
			"		result = mix(result, combinedShell * result + result * combinedShell, combinedShell.a);\n"
			"	}\n"
			"\n"
			"	if (ColourTint[0].a != 0.0) result.rgb += texture2D(LowerTex, gl_TexCoord[0].xy).rgb * ColourTint[0].rgb;\n"	//team/lower/trousers
			"	if (ColourTint[1].a != 0.0) result.rgb += texture2D(UpperTex, gl_TexCoord[0].xy).rgb * ColourTint[1].rgb;\n"	//personal/upper/torso
			"#endif\n"
			"	if (UseAlphaTest && (diffuse_a < AlphaRange.x || diffuse_a >= AlphaRange.y))\n"
			"		discard;\n"
			"#ifndef INSTANCED\n"
			"	vec3 grenadeBase = result.rgb;\n"
			"#endif\n"
			"	result *= gl_Color;\n"	//vertex lighting results (and colormod).
			"	if (UseOverbright)\n"
			"		result.rgb *= 2.0;\n"
			"	if (UseFullbrightTex)\n"
			"	{\n"
			"		vec4 glow = texture2D(FullbrightTex, gl_TexCoord[0].xy);\n"
			"		result.rgb += glow.rgb * ColourTint[2].rgb * mix(1.0, glow.a, ColourTint[2].a);\n" //fullbrights (with glowmod). tint alpha is 1 if the glow's own alpha counts
			"	}\n"
			"	result = clamp(result, 0.0, 1.0);\n"
			"#ifndef INSTANCED\n"
			"	if (GrenadeGlow.a > 0.0)\n"
			"	{\n"
			"		float detail = dot(grenadeBase, vec3(0.299, 0.587, 0.114));\n"
			"		result.rgb = mix(result.rgb, GrenadeGlow.rgb * (0.55 + 0.45 * detail), GrenadeGlow.a);\n"
			"	}\n"
			"#endif\n"
			"	if (FogMode == 1 || gl_Fog.density > 0.0 || gl_Fog.color.a < 1.0)\n"
			"	{\n"
			"		float fog = FogFactor(FogFragCoord);\n"
			"		fog = clamp(fog, 0.0, 1.0) * gl_Fog.color.a;\n"
			"		result.rgb = mix(gl_Fog.color.rgb, result.rgb, fog);\n"
			"	}\n"
			"	result.rgb = clamp(result.rgb + vec3(FogDither()), 0.0, 1.0);\n"
			"	result.a = diffuse_a * gl_Color.a;\n"	// entity/vertex alpha, applied once
			"	gl_FragColor = result;\n"
			"}\n";

static void GLAlias_InitStandardUniforms (aliasglsl_t *glsl, int mode)
{
	if (glsl->program == 0)
		return;

	if (mode == ALIAS_GLSL_SKELETAL)
	{
		glsl->bonesLoc = GL_GetUniformLocation (&glsl->program, "BoneTable");
		glsl->md5NormalsLoc = GL_GetUniformLocation (&glsl->program, "md5Normals");
		glsl->blendLoc = -1;
	}
	else
	{
		glsl->bonesLoc = -1;
		glsl->md5NormalsLoc = -1;
		glsl->blendLoc = GL_GetUniformLocation (&glsl->program, "Blend");
	}
	glsl->shadevectorLoc = GL_GetUniformLocation (&glsl->program, "ShadeVector");
	glsl->lightColorLoc = GL_GetUniformLocation (&glsl->program, "LightColor");
	glsl->texLoc = GL_GetUniformLocation (&glsl->program, "Tex");
	glsl->lowerTexLoc = GL_GetUniformLocation (&glsl->program, "LowerTex");
	glsl->upperTexLoc = GL_GetUniformLocation (&glsl->program, "UpperTex");
	glsl->fullbrightTexLoc = GL_GetUniformLocation (&glsl->program, "FullbrightTex");
	glsl->useFullbrightTexLoc = GL_GetUniformLocation (&glsl->program, "UseFullbrightTex");
	glsl->useOverbrightLoc = GL_GetUniformLocation (&glsl->program, "UseOverbright");
	glsl->useAlphaTestLoc = GL_GetUniformLocation (&glsl->program, "UseAlphaTest");
	glsl->alphaRangeLoc = GL_GetUniformLocation (&glsl->program, "AlphaRange");
	glsl->colorTintLoc = GL_GetUniformLocation (&glsl->program, "ColourTint");

	glsl->outlineWidthLoc = GL_GetUniformLocation (&glsl->program, "outlineWidth"); // woods #routline
	glsl->isOutlinePassLoc = GL_GetUniformLocation (&glsl->program, "isOutlinePass"); // woods #routline
	glsl->xrayPullLoc = GL_GetUniformLocation (&glsl->program, "xrayPull"); // woods #routline
	glsl->outlineColorLoc = GL_GetUniformLocation (&glsl->program, "outlineColor"); // woods #routline

	// woods #powershell
	glsl->clTimeLoc = GL_GetUniformLocation (&glsl->program, "ClTime");
	glsl->shellTexLoc = GL_GetUniformLocation (&glsl->program, "ShellTex");
	glsl->useShellTexLoc = GL_GetUniformLocation (&glsl->program, "UseShellTex");
	glsl->shellColorLoc = GL_GetUniformLocation (&glsl->program, "ShellColor");
	glsl->shellAlphaLoc = GL_GetUniformLocation (&glsl->program, "ShellAlpha");
	glsl->shellModeLoc = GL_GetUniformLocation(&glsl->program, "shellMode");
	glsl->shellTimeLoc = GL_GetUniformLocation(&glsl->program, "shellTime");
	glsl->shellWaveParamsLoc = GL_GetUniformLocation(&glsl->program, "shellWaveParams");
	glsl->fogModeLoc = GL_GetUniformLocation(&glsl->program, "FogMode");
	glsl->grenadeGlowLoc = GL_GetUniformLocation (&glsl->program, "GrenadeGlow");

	//we can do this here, its not going to change.
	GL_UseProgramFunc (glsl->program);
	GL_Uniform1iFunc (glsl->texLoc, 0);
	GL_Uniform1iFunc (glsl->fullbrightTexLoc, 1);
	GL_Uniform1iFunc (glsl->lowerTexLoc, 2);
	GL_Uniform1iFunc (glsl->upperTexLoc, ALIAS_UPPER_TEXTURE_UNIT_INDEX);
	GL_Uniform2fFunc (glsl->alphaRangeLoc, 0.666f, 2.0f);
	GL_Uniform1fFunc (glsl->outlineWidthLoc, 0.0f); // woods #routline
	GL_Uniform1iFunc (glsl->isOutlinePassLoc, 0); // woods #routline
	GL_Uniform1fFunc (glsl->xrayPullLoc, 0.0f); // woods #routline
	GL_Uniform1iFunc (glsl->shellTexLoc, ALIAS_UPPER_TEXTURE_UNIT_INDEX);  // woods #powershell
	GL_Uniform1iFunc(glsl->shellModeLoc, 0);  // woods #powershell
	GL_Uniform1fFunc(glsl->shellTimeLoc, 0.0f);  // woods #powershell
	GL_Uniform4fFunc(glsl->shellWaveParamsLoc, 0.1f, 4.0f, 0.0f, 0.0f);  // woods #powershell
	GL_UseProgramFunc (0);
}

static void GLAlias_EnsureSkeletalShader (void)
{
	aliasglsl_t *glsl = &r_alias_glsl[ALIAS_GLSL_SKELETAL];
	char processedVertSource[8192], processedFragSource[8192];

	if (glsl->program || r_alias_skeletal_attempted || !gl_glsl_alias_able)
		return;
	r_alias_skeletal_attempted = true;

	glsl->maxbones = 64;
	q_snprintf (processedVertSource, sizeof(processedVertSource), r_alias_vert_source,
		"#define SKELETAL\n#define MAXBONES 64\n");
	q_snprintf (processedFragSource, sizeof(processedFragSource), r_alias_frag_source, "");
	glsl->program = GL_CreateProgram (processedVertSource, processedFragSource,
		countof(r_alias_bindings), r_alias_bindings);
	GLAlias_InitStandardUniforms (glsl, ALIAS_GLSL_SKELETAL);
}

static aliasglsl_t *GLAlias_SelectShader (qboolean skeletal)
{
	if (skeletal)
	{
		if (!r_alias_glsl[ALIAS_GLSL_SKELETAL].program && !r_alias_skeletal_attempted)
			GLAlias_EnsureSkeletalShader ();
		return &r_alias_glsl[ALIAS_GLSL_SKELETAL];
	}
	return &r_alias_glsl[ALIAS_GLSL_BASIC];
}

void GLAlias_DeleteShaders (void)
{
	int i;

	if (gl_glsl_able)
	{
		if (r_alias_pending.basic_prog) GL_DeleteProgramFunc (r_alias_pending.basic_prog);
		if (r_alias_pending.basic_vs) GL_DeleteShaderFunc (r_alias_pending.basic_vs);
		if (r_alias_pending.basic_fs) GL_DeleteShaderFunc (r_alias_pending.basic_fs);
		if (r_alias_pending.inst_prog) GL_DeleteProgramFunc (r_alias_pending.inst_prog);
		if (r_alias_pending.inst_vs) GL_DeleteShaderFunc (r_alias_pending.inst_vs);
		if (r_alias_pending.inst_fs) GL_DeleteShaderFunc (r_alias_pending.inst_fs);
	}
	memset (&r_alias_pending, 0, sizeof(r_alias_pending));

	for (i = 0; i < ALIAS_GLSL_MODES; i++)
	{
		GL_DeleteProgramTracked (&r_alias_glsl[i].program);
		memset (&r_alias_glsl[i], 0, sizeof(r_alias_glsl[i]));
	}
	GL_DeleteProgramTracked (&r_alias_inst_glsl.program);
	memset (&r_alias_inst_glsl, 0, sizeof(r_alias_inst_glsl));
	r_alias_skeletal_attempted = false;
}

void GLAlias_BeginCreateShaders (void)
{
	char processedVertSource[8192], processedFragSource[8192];

	GLAlias_DeleteShaders ();

	if (!gl_glsl_alias_able)
		return;

	r_alias_glsl[ALIAS_GLSL_BASIC].maxbones = 0;
	q_snprintf (processedVertSource, sizeof(processedVertSource), r_alias_vert_source, "");
	q_snprintf (processedFragSource, sizeof(processedFragSource), r_alias_frag_source, "");
	r_alias_pending.basic_vs = GL_CompileShaderNoCheck (GL_VERTEX_SHADER, processedVertSource);
	r_alias_pending.basic_fs = GL_CompileShaderNoCheck (GL_FRAGMENT_SHADER, processedFragSource);
	r_alias_pending.basic_prog = GL_LinkProgramNoCheck (r_alias_pending.basic_vs, r_alias_pending.basic_fs,
		countof(r_alias_bindings), r_alias_bindings);

	if (gl_bmodel_instancing_able)
	{
		q_snprintf (processedVertSource, sizeof(processedVertSource), r_alias_vert_source,
			"#define INSTANCED\n");
		q_snprintf (processedFragSource, sizeof(processedFragSource), r_alias_frag_source,
			"#define INSTANCED\n");
		r_alias_pending.inst_vs = GL_CompileShaderNoCheck (GL_VERTEX_SHADER, processedVertSource);
		r_alias_pending.inst_fs = GL_CompileShaderNoCheck (GL_FRAGMENT_SHADER, processedFragSource);
		r_alias_pending.inst_prog = GL_LinkProgramNoCheck (r_alias_pending.inst_vs, r_alias_pending.inst_fs,
			countof(r_alias_instanced_bindings), r_alias_instanced_bindings);
	}
}

void GLAlias_FinishCreateShaders (void)
{
	aliasglsl_t *glsl;

	if (!gl_glsl_alias_able)
		return;

	if (r_alias_pending.basic_prog)
	{
		glsl = &r_alias_glsl[ALIAS_GLSL_BASIC];
		glsl->program = GL_FinishProgram (r_alias_pending.basic_prog,
			r_alias_pending.basic_vs, r_alias_pending.basic_fs);
		GL_DeleteShaderFunc (r_alias_pending.basic_vs);
		GL_DeleteShaderFunc (r_alias_pending.basic_fs);
		r_alias_pending.basic_prog = r_alias_pending.basic_vs = r_alias_pending.basic_fs = 0;
		GLAlias_InitStandardUniforms (glsl, ALIAS_GLSL_BASIC);
	}

	if (r_alias_pending.inst_prog)
	{
		glsl = &r_alias_inst_glsl;
		glsl->program = GL_FinishProgram (r_alias_pending.inst_prog,
			r_alias_pending.inst_vs, r_alias_pending.inst_fs);
		GL_DeleteShaderFunc (r_alias_pending.inst_vs);
		GL_DeleteShaderFunc (r_alias_pending.inst_fs);
		r_alias_pending.inst_prog = r_alias_pending.inst_vs = r_alias_pending.inst_fs = 0;
		if (glsl->program != 0)
		{
			glsl->bonesLoc = -1;
			glsl->md5NormalsLoc = -1;
			glsl->blendLoc = -1;
			glsl->shadevectorLoc = -1;
			glsl->lightColorLoc = -1;
			glsl->texLoc = GL_GetUniformLocation (&glsl->program, "Tex");
			glsl->lowerTexLoc = -1;
			glsl->upperTexLoc = -1;
			glsl->fullbrightTexLoc = GL_GetUniformLocation (&glsl->program, "FullbrightTex");
			glsl->useFullbrightTexLoc = GL_GetUniformLocation (&glsl->program, "UseFullbrightTex");
			glsl->useOverbrightLoc = GL_GetUniformLocation (&glsl->program, "UseOverbright");
			glsl->useAlphaTestLoc = GL_GetUniformLocation (&glsl->program, "UseAlphaTest");
			glsl->alphaRangeLoc = -1;
			glsl->colorTintLoc = GL_GetUniformLocation (&glsl->program, "ColourTint");
			glsl->outlineWidthLoc = -1;
			glsl->isOutlinePassLoc = GL_GetUniformLocation (&glsl->program, "isOutlinePass");
			glsl->xrayPullLoc = -1;
			glsl->outlineColorLoc = -1;
			glsl->clTimeLoc = -1;
			glsl->shellTexLoc = -1;
			glsl->useShellTexLoc = -1;
			glsl->shellColorLoc = -1;
			glsl->shellAlphaLoc = -1;
			glsl->shellModeLoc = -1;
			glsl->shellTimeLoc = -1;
			glsl->shellWaveParamsLoc = -1;
			glsl->fogModeLoc = GL_GetUniformLocation (&glsl->program, "FogMode");
			glsl->grenadeGlowLoc = -1;

			GL_UseProgramFunc (glsl->program);
			GL_Uniform1iFunc (glsl->texLoc, 0);
			GL_Uniform1iFunc (glsl->fullbrightTexLoc, 1);
			if (glsl->isOutlinePassLoc != -1)
				GL_Uniform1iFunc (glsl->isOutlinePassLoc, 0);
			GL_UseProgramFunc (0);
		}
	}

	if (gl_alias_shaders_compiling_disconnected_restart)
		gl_alias_shaders_compiled_disconnected = true;
	else if (cls.state == ca_connected)
		gl_alias_shaders_compiled_disconnected = false;
}

void GLAlias_CreateShaders (void)
{
	GLAlias_BeginCreateShaders ();
	GLAlias_FinishCreateShaders ();
}

void GLAlias_WarmMapShaders (void)
{
	int pass, i;

	if (r_alias_glsl[ALIAS_GLSL_SKELETAL].program || r_alias_skeletal_attempted || !gl_glsl_alias_able)
		return;

	for (pass = 0; pass < 2; pass++)
	for (i = 1; i < MAX_MODELS; i++)
	{
		qmodel_t *m = pass ? cl.model_precache_csqc[i] : cl.model_precache[i];

		if (m && !m->needload && m->type == mod_alias && (m->hasskeletal || m->rogue_md5_enabled))
		{
			GLAlias_EnsureSkeletalShader ();
			return;
		}
	}
}

/*
=============
R_ParseOutlineXrayParams -- woods #routline

r_player_xray format:
	"<hexcolor> <alpha> <distance> [targets] [outline] [pcolor] [gametype=1..5] [enemycolor=0xRRGGBB] [teamcolor=0xRRGGBB]"
	"outline" draws only an xray outline around the hidden player instead
	of filling the whole hidden body.
	enemycolor/teamcolor defaults to gl_enemycolor/gl_teamcolor when omitted.
	"pcolor" uses each target player's own shirt/pants colors and overrides
	enemycolor/teamcolor + gl_enemycolor/gl_teamcolor.
	"gametype" gates xray to balanced team match sizes:
	1=1v1 only, 2=up to 2v2, ... 4=up to 4v4, 5=5v5+ (no upper cap).

Examples:
	"0xFF0000 0.8 2048"
	"2048"
	"0x00FF00 0.5"
	"0x00FF00 0.5 2048 enemy"
	"0x00FF00 0.5 2048 team"
	"0x00FF00 0.5 2048 both"
	"0xFF0000 0.8 4096 both gametype=1"
	"0xFF0000 0.8 4096 both gametype=5"
	"0xFF0000 0.8 4096 both outline"
	"pcolor 3072 both"
	"0xFF0000 0.6 3072 both enemycolor=0xFF0000 teamcolor=0x00B7FF"
	"0"
=============
*/
enum
{
	XRAY_TARGET_BOTH = 0,
	XRAY_TARGET_ENEMY,
	XRAY_TARGET_TEAM
};

enum
{
	XRAY_COLOR_SPLIT = 0,
	XRAY_COLOR_MATCH
};

enum
{
	XRAY_RENDER_FILL = 0,
	XRAY_RENDER_OUTLINE
};

static int R_ParseOutlineXrayTargetToken(const char *token)
{
	const char *value = token;
	const char *eq = strchr(token, '=');
	size_t keylen;
	if (eq && eq[1])
	{
		keylen = (size_t)(eq - token);
		if (!((keylen == 6 && !q_strncasecmp(token, "target", keylen)) ||
			(keylen == 7 && !q_strncasecmp(token, "targets", keylen))))
			return -1;
		value = eq + 1;
	}

	if (!q_strcasecmp(value, "both") ||
		!q_strcasecmp(value, "all") ||
		!q_strcasecmp(value, "players"))
		return XRAY_TARGET_BOTH;

	if (!q_strcasecmp(value, "enemy") ||
		!q_strcasecmp(value, "enemies"))
		return XRAY_TARGET_ENEMY;

	if (!q_strcasecmp(value, "team") ||
		!q_strcasecmp(value, "teammates") ||
		!q_strcasecmp(value, "ally") ||
		!q_strcasecmp(value, "allies"))
		return XRAY_TARGET_TEAM;

	return -1;
}

static int R_ParseOutlineXrayColorModeToken(const char *token)
{
	const char *value = token;
	const char *eq = strchr(token, '=');
	size_t keylen;

	if (eq && eq[1])
	{
		keylen = (size_t)(eq - token);
		if (!((keylen == 5 && !q_strncasecmp(token, "color", keylen)) ||
			(keylen == 6 && !q_strncasecmp(token, "colors", keylen)) ||
			(keylen == 9 && !q_strncasecmp(token, "colormode", keylen))))
			return -1;
		value = eq + 1;
	}

	if (!q_strcasecmp(value, "pcolor") ||
		!q_strcasecmp(value, "pcolors") ||
		!q_strcasecmp(value, "player") ||
		!q_strcasecmp(value, "playercolor") ||
		!q_strcasecmp(value, "playercolors"))
		return XRAY_COLOR_MATCH;

	return -1;
}

static int R_ParseOutlineXrayRenderModeToken(const char *token)
{
	const char *value = token;
	const char *eq = strchr(token, '=');
	size_t keylen;

	if (eq && eq[1])
	{
		keylen = (size_t)(eq - token);
		if (!((keylen == 4 && !q_strncasecmp(token, "mode", keylen)) ||
			(keylen == 5 && !q_strncasecmp(token, "style", keylen)) ||
			(keylen == 6 && !q_strncasecmp(token, "render", keylen))))
			return -1;
		value = eq + 1;
	}

	if (!q_strcasecmp(value, "outline") ||
		!q_strcasecmp(value, "outlines") ||
		!q_strcasecmp(value, "ring"))
		return XRAY_RENDER_OUTLINE;

	if (!q_strcasecmp(value, "fill") ||
		!q_strcasecmp(value, "filled") ||
		!q_strcasecmp(value, "body") ||
		!q_strcasecmp(value, "solid"))
		return XRAY_RENDER_FILL;

	return -1;
}

static int R_ParseOutlineXrayMatchSizeToken(const char *token)
{
	const char *value = token;
	const char *eq = strchr(token, '=');
	size_t keylen;
	qboolean keyed = false;
	char *endptr;
	long parsed;

	if (eq && eq[1])
	{
		keylen = (size_t)(eq - token);
		if (!(keylen == 8 && !q_strncasecmp(token, "gametype", keylen)))
			return -1;
		value = eq + 1;
		keyed = true;
	}

	if (!q_strcasecmp(value, "1v1") || !q_strcasecmp(value, "1on1"))
		return 1;
	if (!q_strcasecmp(value, "2v2") || !q_strcasecmp(value, "2on2"))
		return 2;
	if (!q_strcasecmp(value, "3v3") || !q_strcasecmp(value, "3on3"))
		return 3;
	if (!q_strcasecmp(value, "4v4") || !q_strcasecmp(value, "4on4"))
		return 4;
	if (!q_strcasecmp(value, "5v5") || !q_strcasecmp(value, "5on5"))
		return 5;

	if (!keyed)
		return -1;

	parsed = strtol(value, &endptr, 10);
	if (endptr == value || *endptr != '\0' || parsed < 1 || parsed > 5)
		return -1;

	return (int)parsed;
}

static qboolean R_ParseOutlineXrayHexColorToken(const char *token, vec3_t out_color)
{
	unsigned int rgb;

	if (q_strncasecmp(token, "0x", 2))
		return false;
	if (sscanf(token + 2, "%x", &rgb) != 1)
		return false;

	out_color[0] = ((rgb >> 16) & 0xFF) / 255.0f;
	out_color[1] = ((rgb >> 8) & 0xFF) / 255.0f;
	out_color[2] = (rgb & 0xFF) / 255.0f;
	return true;
}

static qboolean R_ParseOutlineXrayNamedColorToken(const char *token, const char *key, vec3_t out_color)
{
	const char *eq = strchr(token, '=');
	size_t keylen;

	if (!eq || !eq[1])
		return false;

	keylen = (size_t)(eq - token);
	if (strlen(key) != keylen || q_strncasecmp(token, key, keylen))
		return false;

	return R_ParseOutlineXrayHexColorToken(eq + 1, out_color);
}

static qboolean R_ParseOutlineXrayPlayerColorFallback(const char *text, vec3_t out_color)
{
	byte *rgb;
	plcolour_t parsed;

	if (!text || !text[0])
		return false;

	parsed = CL_PLColours_Parse(text);
	rgb = CL_PLColours_ToRGB(&parsed);
	if (!rgb)
		return false;

	out_color[0] = rgb[0] / 255.0f;
	out_color[1] = rgb[1] / 255.0f;
	out_color[2] = rgb[2] / 255.0f;
	return true;
}

static void R_GetPlayerMatchColor(const scoreboard_t *sb, vec3_t out_color)
{
	byte *pants_rgb;
	plcolour_t pants;

	pants = sb->pants;
	pants_rgb = CL_PLColours_ToRGB(&pants);

	/* pcolor follows player pants color directly. */
	out_color[0] = pants_rgb[0] / 255.0f;
	out_color[1] = pants_rgb[1] / 255.0f;
	out_color[2] = pants_rgb[2] / 255.0f;
}

static int R_DetectBalancedTeamMatchSize(void)
{
	int team_counts[14];
	int color;
	int active_teams = 0;
	int team_size = 0;
	int i;

	if (!cl.scores || cl.maxclients <= 0)
		return 0;

	memset(team_counts, 0, sizeof(team_counts));

	for (i = 0; i < cl.maxclients; ++i)
	{
		scoreboard_t *s = &cl.scores[i];

		if (!s->name[0] || s->spectator || s->frags == -99)
			continue;

		color = s->pants.basic;
		if (color < 1 || color > 13)
			continue;

		team_counts[color]++;
	}

	for (color = 1; color <= 13; ++color)
	{
		if (team_counts[color] <= 0)
			continue;

		++active_teams;
		if (team_size == 0)
			team_size = team_counts[color];
		else if (team_counts[color] != team_size)
			return 0;
	}

	if (active_teams != 2)
		return 0;

	return team_size;
}

static struct
{
	vec3_t enemy_color, team_color;
	float alpha, dist;
	int target_mode, color_mode, max_match_size, render_mode;
	qboolean explicit_enemy_color, explicit_team_color;
} r_xray;

void R_OutlineXrayChanged(cvar_t *var)
{
	const char *text = var->string;
	vec3_t color;
	qboolean saw_color = false;
	qboolean saw_alpha = false;
	qboolean saw_dist = false;
	char token[64];
	int consumed = 0;

	color[0] = 1.0f;
	color[1] = 0.0f;
	color[2] = 0.0f;
	memset(&r_xray, 0, sizeof(r_xray));
	VectorCopy(color, r_xray.enemy_color);
	VectorCopy(color, r_xray.team_color);
	r_xray.alpha = 1.0f;

	if (!text || !*text)
		return;

	while (sscanf(text, " %63s%n", token, &consumed) == 1)
	{
		int parsed_target_mode;
		int parsed_color_mode;
		int parsed_match_size;
		int parsed_render_mode;
		char *endptr;
		float value;

		text += consumed;

		if (R_ParseOutlineXrayNamedColorToken(token, "enemycolor", r_xray.enemy_color))
		{
			r_xray.explicit_enemy_color = true;
			continue;
		}
		if (R_ParseOutlineXrayNamedColorToken(token, "teamcolor", r_xray.team_color))
		{
			r_xray.explicit_team_color = true;
			continue;
		}

		parsed_target_mode = R_ParseOutlineXrayTargetToken(token);
		if (parsed_target_mode >= 0)
		{
			r_xray.target_mode = parsed_target_mode;
			continue;
		}

		parsed_color_mode = R_ParseOutlineXrayColorModeToken(token);
		if (parsed_color_mode >= 0)
		{
			r_xray.color_mode = parsed_color_mode;
			continue;
		}

		parsed_render_mode = R_ParseOutlineXrayRenderModeToken(token);
		if (parsed_render_mode >= 0)
		{
			r_xray.render_mode = parsed_render_mode;
			continue;
		}

		parsed_match_size = R_ParseOutlineXrayMatchSizeToken(token);
		if (parsed_match_size >= 0)
		{
			r_xray.max_match_size = parsed_match_size;
			continue;
		}

		if (R_ParseOutlineXrayHexColorToken(token, color))
		{
			saw_color = true;
			if (!r_xray.explicit_enemy_color)
				VectorCopy(color, r_xray.enemy_color);
			if (!r_xray.explicit_team_color)
				VectorCopy(color, r_xray.team_color);
			continue;
		}

		value = (float)strtod(token, &endptr);
		if (endptr == token || *endptr != '\0')
			continue;

		if (!saw_alpha && value >= 0.0f && value <= 1.0f)
		{
			r_xray.alpha = value;
			saw_alpha = true;
		}
		else
		{
			r_xray.dist = q_max(0.0f, value);
			saw_dist = true;
		}
	}

	r_xray.alpha = CLAMP(0.0f, r_xray.alpha, 1.0f);

	if (!saw_dist && (saw_color || (saw_alpha && r_xray.alpha > 0.0f) || var->value > 1.0f))
		r_xray.dist = 4096.0f;
}

/*
=============
R_XrayTemporalFade -- woods #routline

Ease a player's xray in when it first becomes eligible: after the player was
absent from xray for a moment (left the PVS, stepped out of range, map
change) or after a teleport/respawn jump. Advanced once per rendered frame.
=============
*/
#define XRAY_FADE_IN_TIME	0.15	/* seconds from 0 to full alpha */
#define XRAY_FADE_GAP		0.25	/* absence that restarts the fade */
#define XRAY_FADE_JUMP		192.0f	/* per-frame move treated as a teleport */
#define XRAY_DEPTH_PULL		8.0f	/* occluder must be this much nearer (world units) */

typedef struct
{
	double	lastseen;
	int		framecount;
	float	fade;
	vec3_t	origin;
} xray_fade_t;

static xray_fade_t r_xray_fade[MAX_SCOREBOARD];

static float R_XrayTemporalFade(int playernum, const vec3_t origin)
{
	xray_fade_t *st;
	double dt;

	if (playernum < 0 || playernum >= MAX_SCOREBOARD)
		return 1.0f;
	st = &r_xray_fade[playernum];
	if (st->framecount == r_framecount)
		return st->fade;

	dt = realtime - st->lastseen;
	if (st->lastseen <= 0.0 || dt < 0.0 || dt > XRAY_FADE_GAP ||
		VecLength2((float *)origin, st->origin) > XRAY_FADE_JUMP)
	{
		st->fade = 0.0f;
		dt = 0.0;
	}
	st->fade = q_min(1.0f, st->fade + (float)(dt / XRAY_FADE_IN_TIME));
	st->lastseen = realtime;
	st->framecount = r_framecount;
	VectorCopy(origin, st->origin);
	return st->fade;
}

/*
=============
R_IsAliasOutlineXray -- woods #routline

Decides whether a player gets the xray silhouette at all. Which pixels are
hidden is left to the depth test: the xray prepass runs before the player's
own fill, so GL_GREATER only selects fragments behind the world and other
already-drawn entities. A partly visible player shows the hidden part only.
=============
*/
static qboolean R_IsAliasOutlineXray(entity_t *e, vec3_t color, float *alpha, float *alpha_fade, int *render_mode)
{
	char obs_buf[16], star_obs_buf[16];
	const char *obs, *star_obs;
	int local_playernum;
	int observer_viewent;
	int playernum;
	const int target_mode = r_xray.target_mode;
	const int max_match_size = r_xray.max_match_size;
	const float dist = r_xray.dist;
	vec3_t delta;
	float distance_to_view;
	int detected_match_size;
	qboolean can_classify_team = false;
	qboolean is_observer_slot;
	qboolean is_same_team;

	if (dist <= 0.0f || !e->model || strcmp(e->model->name, "progs/player.mdl") || e == &cl.viewent)
		return false;

	/* Only real client player slots should get xray outlines. This excludes
	 * temp/player-model marker entities (spawn markers, dummies, etc). */
	if (!cl.entities || e <= cl.entities || e > (cl.entities + cl.maxclients))
		return false;

	playernum = (int)(e - cl.entities) - 1;
	if (playernum < 0 || playernum >= cl.maxclients)
		return false;
	if (!cl.scores || !cl.scores[playernum].name[0])
		return false;

	if (cls.demoplayback)
	{
		/* Demo userinfo observer keys are not reliable; allow xray gating
		 * without requiring observer-key checks. */
		is_observer_slot = true;
	}
	else
	{
		observer_viewent = cl.realviewentity;
		if (observer_viewent < 1 || observer_viewent > cl.maxclients)
			return false;

		obs = Info_GetKey(CL_GetSafeUserinfoForClientSlot(observer_viewent - 1), "observer", obs_buf, sizeof(obs_buf));
		star_obs = Info_GetKey(CL_GetSafeUserinfoForClientSlot(observer_viewent - 1), "*observer", star_obs_buf, sizeof(star_obs_buf));
		is_observer_slot = ((obs[0] && q_strcasecmp(obs, "off")) ||
			(star_obs[0] && q_strcasecmp(star_obs, "off")));
	}

	if (max_match_size > 0 && max_match_size < 5)
	{
		detected_match_size = R_DetectBalancedTeamMatchSize();
		if (detected_match_size <= 0 || detected_match_size > max_match_size)
			return false;
	}

	if (!is_observer_slot)
		return false;

	local_playernum = -1;
	if (cl.viewentity >= 1 && cl.viewentity <= cl.maxclients)
		local_playernum = cl.viewentity - 1;

	if (local_playernum >= 0 && cl.scores[local_playernum].name[0])
	{
		can_classify_team = true;
		/* FFA (no team scores): everyone is an enemy, matching the
		 * gl_enemycolor model tint, even if their pants match ours. */
		if (!cls.demoplayback && !cl.teamcolor[0])
			is_same_team = false;
		else
			is_same_team = (cl.scores[playernum].pants.basic == cl.scores[local_playernum].pants.basic);
	}

	if (target_mode == XRAY_TARGET_ENEMY || target_mode == XRAY_TARGET_TEAM)
	{
		if (!can_classify_team)
			return false;

		if (target_mode == XRAY_TARGET_ENEMY && is_same_team)
			return false;
		if (target_mode == XRAY_TARGET_TEAM && !is_same_team)
			return false;
	}

	VectorSubtract(e->origin, r_origin, delta);
	distance_to_view = VectorLength(delta);
	if (distance_to_view > dist)
		return false;

	if (color)
	{
		if (r_xray.color_mode == XRAY_COLOR_MATCH)
			R_GetPlayerMatchColor(&cl.scores[playernum], color);
		else
		{
			qboolean use_team = target_mode == XRAY_TARGET_TEAM ||
				(target_mode == XRAY_TARGET_BOTH && can_classify_team && is_same_team);
			qboolean explicit_color = use_team ? r_xray.explicit_team_color : r_xray.explicit_enemy_color;

			VectorCopy(use_team ? r_xray.team_color : r_xray.enemy_color, color);
			if (!explicit_color)
				R_ParseOutlineXrayPlayerColorFallback(use_team ? gl_teamcolor.string : gl_enemycolor.string, color);
		}
	}
	if (alpha)
		*alpha = r_xray.alpha;
	if (render_mode)
		*render_mode = r_xray.render_mode;
	if (alpha_fade)
	{
		float t = CLAMP(0.0f, distance_to_view / dist, 1.0f);
		/* Smoothstep falloff: near=1.0, max range=0.0 */
		*alpha_fade = 1.0f - (t * t * (3.0f - 2.0f * t));
		*alpha_fade *= R_XrayTemporalFade(playernum, e->origin);
	}

	return true;
}

/*
=============
R_CalculateAliasModelRadius
=============
*/
static float R_CalculateAliasModelRadius(aliashdr_t *paliashdr, entity_t *e, lerpdata_t *lerpdata, qboolean *isMD5Model)
{
	float radius = 0.0f;
	int framenum = e->frame;
	maliasframedesc_t *frame;
	qboolean skeletal = paliashdr->poseverttype == PV_IQM && lerpdata && lerpdata->bonestate;
	qboolean cacheable = !skeletal && (paliashdr->poseverttype == PV_QUAKE1 ||
					   paliashdr->poseverttype == PV_QUAKE3 ||
					   paliashdr->poseverttype == PV_IQM);

	// Decided before the cache hit below returns, so a hit still reports it.
	if (isMD5Model)
		*isMD5Model = paliashdr->md5;

	// Match R_SetupAliasFrame's fallback without indexing an invalid network frame.
	if (framenum < 0 || framenum >= paliashdr->numframes)
		framenum = 0;
	frame = &paliashdr->frames[framenum];

	// Frame descriptors are zeroed with the model's hunk allocation and travel
	// with its cache block. Each surface owns its radius, so reloads and cache
	// relocation need no pointer-keyed invalidation. Skeletal radii depend on
	// the live blended bone pose and must always be recalculated; with no bone
	// state those same vertices are static, so they cache like an mdl's.
	if (cacheable && frame->outline_radius > 0.0f)
		return frame->outline_radius;

	switch (paliashdr->poseverttype)
	{
	case PV_QUAKE3:  // MD3 format
	{
		int frameOffset = frame->firstpose * paliashdr->numverts;
		meshxyz_md3_t *verts = (meshxyz_md3_t *)((byte *)paliashdr + paliashdr->vertexes + (frameOffset * sizeof(meshxyz_md3_t)));
		float maxDistSq = 0.0f;
		const float sx = (1.0f / 64.0f) * paliashdr->scale[0];
		const float sy = (1.0f / 64.0f) * paliashdr->scale[1];
		const float sz = (1.0f / 64.0f) * paliashdr->scale[2];

		for (int i = 0; i < paliashdr->numverts; i++)
		{
			float x = (float)verts[i].xyz[0] * sx;
			float y = (float)verts[i].xyz[1] * sy;
			float z = (float)verts[i].xyz[2] * sz;
			float distSq = x * x + y * y + z * z;

			if (distSq > maxDistSq)
				maxDistSq = distSq;
		}

		radius = (float)sqrt(maxDistSq);
		break;
	}

	case PV_IQM:
	{
		const iqmvert_t *verts = (const iqmvert_t *)((byte *)paliashdr + paliashdr->vertexes);
		float maxDistSq = 0.0f;
		const float sx = paliashdr->scale[0];
		const float sy = paliashdr->scale[1];
		const float sz = paliashdr->scale[2];

		if (skeletal)
		{
			for (int i = 0; i < paliashdr->numverts; i++)
			{
				vec3_t transformedVert = {0, 0, 0};

				for (int j = 0; j < 4; j++)
				{
					float w = verts[i].weight[j];
					if (w > 0.0f)
					{
						vec3_t pos;
						Matrix3x4_RM_Transform4(lerpdata->bonestate[verts[i].idx[j]].mat, verts[i].xyz, pos);
						VectorMA(transformedVert, w, pos, transformedVert);
					}
				}

				float x = transformedVert[0] * sx;
				float y = transformedVert[1] * sy;
				float z = transformedVert[2] * sz;
				float distSq = x * x + y * y + z * z;
				if (distSq > maxDistSq)
					maxDistSq = distSq;
			}
		}
		else
		{
			for (int i = 0; i < paliashdr->numverts; i++)
			{
				float x = verts[i].xyz[0] * sx;
				float y = verts[i].xyz[1] * sy;
				float z = verts[i].xyz[2] * sz;
				float distSq = x * x + y * y + z * z;
				if (distSq > maxDistSq)
					maxDistSq = distSq;
			}
		}

		radius = (float)sqrt(maxDistSq);
		break;
	}

	case PV_QUAKE1:  // Standard MDL format
	default:
	{
		if (paliashdr->boundingradius > 0)
		{
			radius = paliashdr->boundingradius;
		}
		else
		{
			trivertx_t *verts = (trivertx_t *)((byte *)paliashdr + paliashdr->vertexes);
			float maxDistSq = 0.0f;

			verts += frame->firstpose * paliashdr->numverts;

			for (int i = 0; i < paliashdr->numverts; i++)
			{
				float dx = verts[i].v[0] * paliashdr->scale[0] + paliashdr->scale_origin[0];
				float dy = verts[i].v[1] * paliashdr->scale[1] + paliashdr->scale_origin[1];
				float dz = verts[i].v[2] * paliashdr->scale[2] + paliashdr->scale_origin[2];
				float distSq = dx * dx + dy * dy + dz * dz;
				if (distSq > maxDistSq)
					maxDistSq = distSq;
			}

			radius = (float)sqrt(maxDistSq);
		}
		break;
	}
	}

	radius = q_max(radius, 1.0f);
	if (cacheable)
		frame->outline_radius = radius;
	return radius;
}

/*
=============
R_CalculateAliasModelOutlineWidth -- woods #routline
=============
*/
float R_CalculateAliasModelOutlineWidth(aliashdr_t* paliashdr, entity_t* e, lerpdata_t* lerpdata, qboolean is_xray, qboolean is_xray_outline)
{
	float outlineWidth;

	if (!is_xray && (r_outline.value <= 0 ||
		cl.viewent.model == e->model ||
		(e->model->flags & MOD_NOOUTLINE)))
		return 0.0f;

	qboolean isMD5Model = false;
	float radius;
	if (paliashdr->poseverttype == PV_IQM && lerpdata && lerpdata->bonestate)
	{
		typedef struct
		{
			const aliashdr_t *hdr;
			int modgen;
			int pose1;
			int pose2;
			float blend;
			float radius;
		} skel_radius_cache_t;
		static skel_radius_cache_t skel_cache[64];
		int p1 = lerpdata->pose1;
		int p2 = lerpdata->pose2;
		float bl = lerpdata->blend;
		unsigned int slot;
		skel_radius_cache_t *entry;

		if (bl <= 0.0f) { p2 = p1; bl = 1.0f; }
		else if (bl >= 1.0f || p1 == p2) { p1 = p2; bl = 1.0f; }
		slot = (unsigned int)((((uintptr_t)paliashdr >> 6) ^ ((unsigned int)p1 * 2654435761u) ^ ((unsigned int)p2 * 40503u)) & 63u);
		entry = &skel_cache[slot];
		if (entry->hdr == paliashdr && entry->modgen == mod_generation + 1 &&
			entry->pose1 == p1 && entry->pose2 == p2 && entry->blend == bl)
		{
			isMD5Model = paliashdr->md5;
			radius = entry->radius;
		}
		else
		{
			radius = R_CalculateAliasModelRadius(paliashdr, e, lerpdata, &isMD5Model);
			entry->hdr = paliashdr;
			entry->modgen = mod_generation + 1;
			entry->pose1 = p1;
			entry->pose2 = p2;
			entry->blend = bl;
			entry->radius = radius;
		}
	}
	else
		radius = R_CalculateAliasModelRadius(paliashdr, e, lerpdata, &isMD5Model);
	float modelScale = 50.0f / radius;
	float finalScale = modelScale / 1.5;
	const float md5OutlineScale = 0.25f;
	if (isMD5Model)
		finalScale *= md5OutlineScale; // MD5 models render larger in shell/outline space, so keep them in line with classic models
	if (is_xray && modelScale < 1.0f && (!is_xray_outline || isMD5Model))
		return 1.0f;

	// Xray has its own fixed width: r_outline only sizes the ordinary outline.
	float cvarValue;
	if (is_xray)
		cvarValue = 1.0f;
	else
		cvarValue = CLAMP(1.0f, r_outline.value, 5.0f);

	outlineWidth = cvarValue * finalScale;

	// Filled xray and MD5 outline keep the old fixed minimum above. Classic
	// outline-only xray scales from the MD5 fallback using the same proportion
	// as the normal outline path, so its ring stays visible at range.
	if (is_xray_outline && !isMD5Model)
		outlineWidth = q_max(outlineWidth, 1.0f / md5OutlineScale);

	// The width above is in MDL mesh units (about extent/255 world units each), but
	// the shader expands along the normal before the surface's scale is applied. IQM
	// meshes are stored in world units (scale 1), so they drew roughly ten times
	// thicker than an MDL of the same size. Give them the world width an MDL with the
	// same bounds would get, like R_PowerupShellWidth does. MD5 keeps its tuned scale.
	if (paliashdr->poseverttype == PV_IQM && !isMD5Model)
	{
		float mdlstep = ((e->model->maxs[0] - e->model->mins[0]) +
			(e->model->maxs[1] - e->model->mins[1]) +
			(e->model->maxs[2] - e->model->mins[2])) / (3.0f * 255.0f);
		float meshunit = (paliashdr->scale[0] + paliashdr->scale[1] + paliashdr->scale[2]) / 3.0f;
		if (mdlstep > 0.0f && meshunit > 0.0f)
			outlineWidth *= mdlstep / meshunit;
	}

	return outlineWidth;
}

/*
=============
R_BeginAliasOutlineRendering -- woods #routline
=============
*/
static void R_EnsureCleanAliasStencil(void);

void R_BeginAliasOutlineRendering(aliasglsl_t* glsl)
{
	GLuint stencil_ref = 1;
	GLuint stencil_mask = 1;
	GLuint viewmodel_stencil_bit = GL_VIEWMODEL_STENCIL_BIT();

	R_EnsureCleanAliasStencil();
	r_alias_stencil_bit1_dirty = true;
	r_stencil_used_mask |= 0x01u;

	// Save the current OpenGL state that we are going to modify
	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);

	glEnable(GL_STENCIL_TEST);

	// For viewmodels, also write the viewmodel bit so LaserSight can mask it
	if (viewmodel_stencil_bit && gl_laserpoint.value && currententity && currententity == &cl.viewent)
	{
		stencil_ref |= viewmodel_stencil_bit;
		stencil_mask |= viewmodel_stencil_bit;
	}

	// Configure stencil to write on the stencil buffer where the model is drawn
	glStencilFunc(GL_ALWAYS, (GLint)stencil_ref, 0xFF);
	glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	glStencilMask(stencil_mask);

	// Enable depth testing and write to depth buffer
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);

	// Set uniforms for the main model pass (no outline)
	GL_Uniform1fFunc(glsl->outlineWidthLoc, 0.0f); // No outline expansion
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 0);
}

/*
=============
R_IsOutlineBoundsFadeEnabled -- woods #routline

Enable outline bounds fade only when in noclip-like modes.
Includes CRMod7 observer fly (userinfo "observer" = "fly").
=============
*/
static qboolean R_IsOutlineBoundsFadeEnabled(void)
{
	if (noclip_anglehack)
		return true;

	if (sv.active && sv_player &&
		(sv_player->v.movetype == MOVETYPE_NOCLIP || sv_player->v.movetype == MOVETYPE_FLY))
		return true;

	if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected) &&
		cl.realviewentity >= 1 && cl.realviewentity <= cl.maxclients)
	{
		const char *userinfo = CL_GetSafeRealViewEntityUserinfo();
		char buf[16], buf2[16];
		const char* obs = Info_GetKey(userinfo, "observer", buf, sizeof(buf));
		const char* star_obs = Info_GetKey(userinfo, "*observer", buf2, sizeof(buf2));
		if (!strcmp(obs, "fly") || !strcmp(star_obs, "fly"))
			return true;
	}

	return false;
}

/*
=============
R_GetEntityBoundsFadeFactor -- woods #routline

Returns a fade factor (0.0 to 1.0) based on view proximity to entity bounds.
- Outside expanded bounds: 1.0 (full opacity)
- Entering expanded bounds: fades from 1.0 to 0.0
- Reaches 0.0 at 50% of the way from expanded boundary to center
=============
*/
static float R_GetEntityBoundsFadeFactor(const entity_t *e)
{
	vec3_t mins, maxs;
	int i, nearest_axis;
	float min_dist, dist_to_min, dist_to_max, nearest;
	float half_size, fade_distance;
	float expand = 24.0f; // Expand bounds outward so fade starts earlier

	R_GetEntityBounds(e, mins, maxs);

	// Expand bounds outward
	for (i = 0; i < 3; i++)
	{
		mins[i] -= expand;
		maxs[i] += expand;
	}

	// Check if view is outside expanded bounds on any axis
	for (i = 0; i < 3; i++)
	{
		if (r_refdef.vieworg[i] < mins[i] || r_refdef.vieworg[i] > maxs[i])
			return 1.0f; // Outside bounds, full opacity
	}

	// View is inside expanded bounds - find nearest face and its axis
	min_dist = 999999.0f;
	nearest_axis = 0;
	for (i = 0; i < 3; i++)
	{
		dist_to_min = r_refdef.vieworg[i] - mins[i];
		dist_to_max = maxs[i] - r_refdef.vieworg[i];
		nearest = q_min(dist_to_min, dist_to_max);
		if (nearest < min_dist)
		{
			min_dist = nearest;
			nearest_axis = i;
		}
	}

	// Calculate fade distance as 50% of the way to center on that axis
	half_size = (maxs[nearest_axis] - mins[nearest_axis]) * 0.5f;
	fade_distance = half_size * 0.5f; // Fade completes at 50% to center

	if (fade_distance <= 0.0f)
		return 0.0f;

	// min_dist is how far inside we are from the nearest face
	// At boundary (min_dist ~= 0): alpha = 1.0
	// At fade_distance inside (50% to center): alpha = 0.0
	return CLAMP(0.0f, 1.0f - (min_dist / fade_distance), 1.0f);
}

/*
=============
R_DrawAliasModelOutline -- woods #routline
=============
*/
void R_DrawAliasModelOutline(aliasglsl_t* glsl, aliashdr_t* paliashdr, lerpdata_t* lerpdata, entity_t* e)
{
	float distanceFade = 1.0f;
	GLuint outline_stencil_mask = r_alias_outline_phase == ALIAS_OUTLINE_PHASE_RING
		? r_alias_outline_refmask
		: ((gl_laserpoint.value && GL_VIEWMODEL_STENCIL_BIT()) ? 0x01u : 0xFFu);
	GLint outline_stencil_ref = r_alias_outline_phase == ALIAS_OUTLINE_PHASE_RING
		? (GLint)r_alias_outline_ref : 1;

	if (r_teleport_view && r_telestyle_detail.value < 2)
		return; /* r_telestyle_detail: no outlines in teleporter views */
	// Xray is drawn separately (R_DrawAliasXray); this is only the ordinary
	// outline around the visible body.
	if (!(r_outline.value > 0 &&
		!(cl.viewent.model == e->model) &&
		!(e->model->flags & MOD_NOOUTLINE)))
		return;

	if (!strcmp(e->model->name, "progs/eyes.mdl"))
	{
		qboolean allow_outline = false;

		if (cls.demoplayback) 
			allow_outline = true;
		else if ((cl.gametype == GAME_DEATHMATCH) && (cls.state == ca_connected))
		{
			const char *userinfo = CL_GetSafeRealViewEntityUserinfo();
			char buf[16], buf2[16];
			const char* obs, * star_obs;

			obs = Info_GetKey(userinfo, "observer", buf, sizeof(buf));
			star_obs = Info_GetKey(userinfo, "*observer", buf2, sizeof(buf2));

			if (cl.modtype == 1 || cl.modtype == 4) // mods with observer keys
			{
				if ((strcmp(obs, "eyecam") == 0 || strcmp(star_obs, "eyecam") == 0) ||
					(strcmp(obs, "chase") == 0 || strcmp(star_obs, "chase") == 0) ||
					(strcmp(obs, "fly") == 0 || strcmp(star_obs, "fly") == 0) ||
					(strcmp(obs, "walk") == 0 || strcmp(star_obs, "walk") == 0))
				{
					allow_outline = true;
				}
			}
			else if (strcmp(cl.observer, "n") != 0) // general observer flag for legacy mods/servers
				allow_outline = true;
		}

		if (!allow_outline)
			return;
	}

	float outlineWidth = R_CalculateAliasModelOutlineWidth(paliashdr, e, lerpdata, false, false);

	if (outlineWidth <= 0.0f)
		return;

	// woods #routline -- fade the outline as its projected width drops from four times
	// r_outline_minpixels to the cutoff, then skip the extra draw below it. The
	// outline expands the silhouette by
	// outlineWidth world units; a world length L at view-space depth d covers
	// L*vrect.height/(2*d*tan(fovy/2)) pixels. Sub-pixel outlines are invisible but
	// still cost a full second pass per entity -- a big deal in detail-dense maps
	// at open vistas. Use the lerped render origin and the forward-axis depth (vpn)
	// rather than Euclidean distance so peripheral entities aren't over-culled.
	if (r_outline_minpixels.value > 0.0f)
	{
		vec3_t delta;
		float depth, tanHalfFov;
		VectorSubtract (lerpdata->origin, r_refdef.vieworg, delta);
		depth = DotProduct (delta, vpn);
		tanHalfFov = tan (DEG2RAD (r_refdef.fov_y) * 0.5f);
		if (depth > 1.0f && tanHalfFov > 0.0f)
		{
			float px = outlineWidth * (float)r_refdef.vrect.height / (2.0f * depth * tanHalfFov);
			if (px <= r_outline_minpixels.value)
				return;

			// Fade across a broad range, with zero slope at both ends, so distant
			// outlines ease in without a perceptible first visible step.
			distanceFade = CLAMP(0.0f,
				(px - r_outline_minpixels.value) / (3.0f * r_outline_minpixels.value), 1.0f);
			distanceFade = distanceFade * distanceFade * distanceFade *
				(distanceFade * (distanceFade * 6.0f - 15.0f) + 10.0f);
		}
	}

	// Fade out outline as view enters entity bounds (noclip/fly only)
	float boundsFade = 1.0f;
	if (R_IsOutlineBoundsFadeEnabled())
	{
		boundsFade = R_GetEntityBoundsFadeFactor(e);
		if (boundsFade <= 0.0f)
			return;
	}

	// Opaque normal outlines are replayed after every opaque entity fill. Queue
	// once per entity here, after all the ordinary outline eligibility checks,
	// while leaving translucent outlines in their original draw order.
	// CSQC viewmodels stay inline: the replay has no view-relative transform
	// or viewmodel depth range, so it would cull or misplace them.
	if (r_alias_outline_collecting && entalpha >= 1.0f &&
		!(e->eflags & EFLAGS_VIEWMODEL) &&
		!(e->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_MIRRORED)) &&
		r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL && gl_stencilbits &&
		R_QueueDeferredAliasOutline(e, false))
	{
		return;
	}

	// Configure stencil to only draw where stencil is not set by the model
	glStencilFunc(GL_NOTEQUAL, outline_stencil_ref, (GLint)outline_stencil_mask); // Pass test where stencil is not set by the model
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP); // Keep the stencil buffer unchanged
	glStencilMask(0x00); // Disable writing to the stencil buffer

	// Disable depth writing to prevent depth buffer modifications
	glDepthMask(GL_FALSE);
	glDepthFunc(GL_LEQUAL);

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	// Expand the vertices along normals for the outline
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 1);
	GL_Uniform1fFunc(glsl->outlineWidthLoc, outlineWidth);
	float outlineColor[4] = { 0.0f, 0.0f, 0.0f, entalpha }; // Outline color

	if (!strcmp(e->model->name, "progs/flag.mdl") && e->skinnum == 0)
	{
		outlineColor[0] = 1.0f; // Change red component
		outlineColor[3] = 0.2f; // Change alpha component
	}
	else if (!strcmp(e->model->name, "progs/flag.mdl") && e->skinnum == 1)
	{
		outlineColor[2] = 1.0f; // Change blue component
		outlineColor[3] = 0.2f; // Change alpha component
	}
	else if (!strcmp(e->model->name, "progs/quaddama.mdl"))
	{
		outlineColor[2] = 1.0f; // Change blue component
		outlineColor[3] = 0.2f; // Change alpha component
	}
	else if (!strcmp(e->model->name, "progs/invulner.mdl"))
	{
		outlineColor[0] = 1.0f; // Change red component
		outlineColor[3] = 0.2f; // Change alpha component
	}
	else if (!strcmp(e->model->name, "progs/invisibl.mdl"))
	{
		outlineColor[0] = 191.0f / 255.0f; // Change red component
		outlineColor[1] = 160.0f / 255.0f; // Change green component
		outlineColor[2] = 2.0f / 255.0f; // Change blue component
		outlineColor[3] = 0.2f; // Change alpha component
	}

	// Apply distance and bounds proximity fades
	outlineColor[3] *= distanceFade * boundsFade;

	GL_Uniform4fvFunc(glsl->outlineColorLoc, 1, outlineColor);

	// Cull front faces to render back-facing triangles
	glEnable(GL_CULL_FACE);
	glCullFace(GL_FRONT);
	glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
		e->model->meshindexesvboptr + paliashdr->eboofs);

	// Reset face culling
	glCullFace(GL_BACK);
	glDisable(GL_CULL_FACE);

	// Reset depth mask and stencil mask
	glDepthMask(GL_TRUE);
	glStencilMask(0xFF);
	if (!(e->csqc_renderflags & CSQC_RENDER_DEPTHHACK))
		glDepthRange(0, 1);

	glDisable(GL_BLEND);
}

/*
=============
R_PowerupShellWidth -- woods #powershell

The shader expands the shell in mesh units, which hdr->scale turns into world
units: an MDL's 0..255 quantization steps, 1/64 for MD3, 1 for MD5/IQM. The
look was tuned on MDLs, so other formats get the world width an MDL with the
same bounds would get, converted back into their own mesh units. MDLs get a
small boost on top: their anisotropic scale squashes the sideways expansion
that dominates a viewmodel's silhouette.
=============
*/
static float R_PowerupShellWidth(aliashdr_t* paliashdr, entity_t* e, lerpdata_t* lerpdata)
{
	static const float mdl_width_boost = 1.3f;
	float radius, width, mdlstep, meshunit;

	if (paliashdr->poseverttype != PV_QUAKE3 && paliashdr->poseverttype != PV_IQM)
		radius = R_CalculateAliasModelRadius(paliashdr, e, lerpdata, NULL);
	else
		radius = q_max(e->model->rmaxs[0], 1.0f); // whole-model radius, like an MDL's boundingradius

	width = CLAMP(0.08f, 14.0f * pow(15.0f / radius, 1.6f), 8.0f);

	if (paliashdr->poseverttype == PV_QUAKE3 || paliashdr->poseverttype == PV_IQM)
	{
		mdlstep = ((e->model->maxs[0] - e->model->mins[0]) +
			(e->model->maxs[1] - e->model->mins[1]) +
			(e->model->maxs[2] - e->model->mins[2])) / (3.0f * 255.0f);
		meshunit = (paliashdr->scale[0] + paliashdr->scale[1] + paliashdr->scale[2]) / 3.0f;
		if (mdlstep > 0.0f && meshunit > 0.0f)
			width *= mdlstep / meshunit;
	}
	else
		width *= mdl_width_boost;

	// User multiplier last, so every format scales together.
	return width * CLAMP(0.25f, gl_powerupshells_width.value, 3.0f);
}

static void R_DrawPowerupShellGlow(aliasglsl_t* glsl, aliashdr_t* paliashdr, entity_t* e, float shellScale, const float* color, float baseAlpha) // woods #powershell
{
	enum { POWERUP_SHELL_GLOW_LAYERS = 12 };
	static const float glow_outer_scale = 4.0f;
	static const float glow_min_alpha = 0.0001f;
	float glow = CLAMP(0.0f, gl_powerupshells_glow.value, 1.0f);
	float inner, outer, alpha;
	int i;

	if (glow <= 0.0f || baseAlpha * glow <= glow_min_alpha)
		return;

	// Use flat color for the halo; the core shell keeps its animated pattern.
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 3);

	// Inherit the rim's blend, depth and stencil state, including the laser mask. // woods #powershell
	for (i = 0; i < POWERUP_SHELL_GLOW_LAYERS; i++)
	{
		inner = 1.0f - (float)i / POWERUP_SHELL_GLOW_LAYERS;
		outer = 1.0f - (float)(i + 1) / POWERUP_SHELL_GLOW_LAYERS;
		// Overlapping layers sum to a quadratic fade with distance outside the
		// core rim. A normal/view-angle fade instead erases grazing silhouettes.
		alpha = baseAlpha * glow * (inner * inner - outer * outer);
		if (alpha <= glow_min_alpha)
			continue;

		GL_Uniform1fFunc(glsl->outlineWidthLoc,
			shellScale * (1.0f + (glow_outer_scale - 1.0f) * (1.0f - outer)));
		GL_Uniform4fFunc(glsl->outlineColorLoc, color[0], color[1], color[2], alpha);
		glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
			e->model->meshindexesvboptr + paliashdr->eboofs);
	}

	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 2);
	GL_Uniform1fFunc(glsl->outlineWidthLoc, shellScale);
	GL_Uniform4fFunc(glsl->outlineColorLoc, color[0], color[1], color[2], baseAlpha);
}

/*
=============
R_DrawViewmodelShell -- woods #powershell
=============
*/
void R_DrawViewmodelShell(aliasglsl_t* glsl, aliashdr_t* paliashdr, lerpdata_t* lerpdata, entity_t* e)
{
	GLuint viewmodel_stencil_bit = GL_VIEWMODEL_STENCIL_BIT();
	int powerup_items = cl.items | (M_LivePreview_UsePowerupShells() ? IT_QUAD : 0);
	qboolean damage_hue_active = cl_damagehue.value != 0.0f && (cl.time <= cl.faceanimtime || M_LivePreview_UseDamageTint()); // woods #damagehue
	qboolean has_powerup_shell = (powerup_items & (IT_QUAD | IT_INVULNERABILITY)) != 0;

	if (!r_coloredpowerupglow.value
		|| gl_powerupshells.value <= 0.0f
		|| !gl_stencilbits // woods #powershell -- no stencil buffer means no rim mask; skip rather than flood the whole model
		|| e != &cl.viewent
		|| (!damage_hue_active && !has_powerup_shell)
		|| chase_active.value)
	{
		return;
	}

	float shellScale = R_PowerupShellWidth(paliashdr, e, lerpdata);

	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

	glEnable(GL_STENCIL_TEST);
	if (viewmodel_stencil_bit && gl_laserpoint.value)
	{
		// Keep the existing outline bit intact while stamping the viewmodel bit
		// onto the expanded shell so LaserSight stays behind the full shell.
		glStencilFunc(GL_NOTEQUAL, (GLint)(1u | viewmodel_stencil_bit), 0x01);
		glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
		glStencilMask(viewmodel_stencil_bit);
	}
	else
	{
		glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
		glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
		glStencilMask(0x00);
	}

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);

	// Disable depth writing but enable depth test
	glDepthMask(GL_FALSE);
	glDepthFunc(GL_LEQUAL);

	float waveAmp = 0.0f;      // Set to 0 to disable wave animation
	float waveFreq = 0.0f;     // Not used when waveAmp is 0

	const float kmax = 5.0f;
	float alpha_knob = CLAMP(0.0f, gl_powerupshells_alpha.value, 1.0f);
	float k = alpha_knob * kmax;
	float shellAlpha = CLAMP(0.0f, 0.1f * k, 1.0f);

	float shellColor[4] = { 0.0f, 0.0f, 0.0f, shellAlpha };

	if (damage_hue_active)
	{
		plcolour_t dhvalue = CL_PLColours_Parse(cl_damagehuecolor.string);
		byte* dhuecolor = CL_PLColours_ToRGB(&dhvalue);
		
		shellColor[0] = dhuecolor[0] / 255.0f;
		shellColor[1] = dhuecolor[1] / 255.0f;
		shellColor[2] = dhuecolor[2] / 255.0f;
	}
	else
	{
	if ((powerup_items & IT_QUAD) && (powerup_items & IT_INVULNERABILITY))
	{
		shellColor[0] = 1.0f;  // Red
		shellColor[2] = 1.0f;  // Blue
	}
	else if (powerup_items & IT_QUAD)
		shellColor[2] = 1.0f;  // Blue
	else if (powerup_items & IT_INVULNERABILITY)
		shellColor[0] = 1.0f;  // Red
	}

	GL_Uniform1iFunc(glsl->shellModeLoc, 2);
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 2);
	GL_Uniform1fFunc(glsl->outlineWidthLoc, shellScale);
	GL_Uniform4fFunc(glsl->outlineColorLoc, shellColor[0], shellColor[1], shellColor[2], shellAlpha);
	GL_Uniform1fFunc(glsl->shellTimeLoc, 0); // Set to 0 to disable time-based effects
	GL_Uniform4fFunc(glsl->shellWaveParamsLoc, waveAmp, waveFreq, 0.0f, 0.0f);

	// Draw the shell
	glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
		e->model->meshindexesvboptr + paliashdr->eboofs);
	// Damage keeps its original thin rim; the outer halo is for powerups.
	if (!damage_hue_active)
		R_DrawPowerupShellGlow(glsl, paliashdr, e, shellScale, shellColor, shellAlpha); // woods #powershell

	glPopAttrib();

	// Reset shader uniforms
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 0);
	GL_Uniform1iFunc(glsl->shellModeLoc, 0);
}

static qboolean R_AliasShellTextureUnit(struct skintextures_s tex, int *unit)
{
	if (tex.upper)
	{
		if (gl_max_texture_image_units <= ALIAS_EXTRA_SHELL_TEXTURE_UNIT_INDEX)
			return false;
		*unit = ALIAS_EXTRA_SHELL_TEXTURE_UNIT_INDEX;
		return true;
	}

	if (gl_max_texture_image_units <= ALIAS_UPPER_TEXTURE_UNIT_INDEX)
		return false;
	*unit = ALIAS_UPPER_TEXTURE_UNIT_INDEX;
	return true;
}

static void ApplyShellEffect(aliasglsl_t* glsl, float red, float green, float blue, float time, float alpha, int shell_unit) // -- woods #powershell
{
	GL_Uniform1iFunc(glsl->useShellTexLoc, 1);
	GL_Uniform1iFunc(glsl->shellTexLoc, shell_unit);
	GL_SelectTexture(GL_TEXTURE0_ARB + shell_unit);
	GL_ClearBindings();
	GL_Bind(shelltexture);
	GL_Uniform1fFunc(glsl->clTimeLoc, time);
	GL_Uniform3fFunc(glsl->shellColorLoc, red, green, blue);
	GL_Uniform1fFunc(glsl->shellAlphaLoc, alpha);
	GL_SelectTexture(GL_TEXTURE0);
}

static qboolean R_GetPowerupPickupShellColor(entity_t* e, vec3_t color) // -- woods #powershell
{
	if (gl_powerupshells.value < 2.0f || !e || !e->model)
		return false;

	if (!strcmp(e->model->name, "progs/quaddama.mdl"))
	{
		color[0] = 0.0f;
		color[1] = 0.0f;
		color[2] = 1.0f;
		return true;
	}

	if (!strcmp(e->model->name, "progs/invulner.mdl"))
	{
		color[0] = 1.0f;
		color[1] = 0.0f;
		color[2] = 0.0f;
		return true;
	}

	return false;
}

static float R_PowerupShellTextureAlpha(void) // -- woods #powershell
{
	float base = CLAMP(0.0f, gl_powerupshells.value, 1.0f);
	const float kmax = 5.0f;
	float alpha_knob = CLAMP(0.0f, gl_powerupshells_alpha.value, 1.0f);
	float k = alpha_knob * kmax;

	return 1.0f - powf(1.0f - base, k);
}

static void R_DrawPowerupPickupShell(aliasglsl_t* glsl, aliashdr_t* paliashdr, lerpdata_t* lerpdata, entity_t* e) // -- woods #powershell
{
	vec3_t shellColor;
	float shellScale, shellAlpha;
	const float kmax = 5.0f;
	float alpha_knob, k;

	if (!r_coloredpowerupglow.value || !gl_stencilbits || !R_GetPowerupPickupShellColor(e, shellColor))
		return; // woods #powershell -- no stencil buffer means no rim mask; skip rather than flood the whole model

	shellScale = R_PowerupShellWidth(paliashdr, e, lerpdata);

	alpha_knob = CLAMP(0.0f, gl_powerupshells_alpha.value, 1.0f);
	k = alpha_knob * kmax;
	shellAlpha = CLAMP(0.0f, 0.1f * k, 1.0f);
	if (shellAlpha <= 0.0001f)
		return;

	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

	glEnable(GL_STENCIL_TEST);
	glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	glStencilMask(0x00);

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	glDepthMask(GL_FALSE);
	glDepthFunc(GL_LEQUAL);

	GL_Uniform1iFunc(glsl->shellModeLoc, 2);
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 2);
	GL_Uniform1fFunc(glsl->outlineWidthLoc, shellScale);
	GL_Uniform4fFunc(glsl->outlineColorLoc, shellColor[0], shellColor[1], shellColor[2], shellAlpha);
	GL_Uniform1fFunc(glsl->shellTimeLoc, 0);
	GL_Uniform4fFunc(glsl->shellWaveParamsLoc, 0.0f, 0.0f, 0.0f, 0.0f);

	glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
		e->model->meshindexesvboptr + paliashdr->eboofs);
	R_DrawPowerupShellGlow(glsl, paliashdr, e, shellScale, shellColor, shellAlpha); // woods #powershell

	glPopAttrib();

	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 0);
	GL_Uniform1iFunc(glsl->shellModeLoc, 0);
}

static qboolean R_ApplyPowerupShellEffect(aliasglsl_t* glsl, entity_t* e, struct skintextures_s tex, int *shell_unit) // -- woods #powershell
{
	int powerup_items = cl.items | (M_LivePreview_UsePowerupShells() ? IT_QUAD : 0);
	vec3_t pickup_shell_color;

	*shell_unit = -1;
	GL_Uniform1iFunc(glsl->useShellTexLoc, 0);

	if (!r_coloredpowerupglow.value || gl_powerupshells.value <= 0.0f)
		return false;
	if (!shelltexture)
		return false;
	if (!R_AliasShellTextureUnit(tex, shell_unit))
		return false;

	if (R_GetPowerupPickupShellColor(e, pickup_shell_color))
	{
		float shellAlpha;

		shellAlpha = R_PowerupShellTextureAlpha();
		if (shellAlpha <= 0.0001f)
			return false;

		ApplyShellEffect(glsl, pickup_shell_color[0], pickup_shell_color[1], pickup_shell_color[2], cl.time, shellAlpha, *shell_unit);
		return true;
	}

	if (e != &cl.viewent || chase_active.value)
		return false;

	if ((cl.time <= cl.faceanimtime || M_LivePreview_UseDamageTint()) && cl_damagehue.value)
	{
		if (e == &cl.viewent && !chase_active.value)
		{
			if (r_coloredpowerupglow.value)
			{
				float shellAlpha = R_PowerupShellTextureAlpha();
				if (shellAlpha <= 0.0001f)
					return false;
				plcolour_t dhvalue = CL_PLColours_Parse(cl_damagehuecolor.string);
				byte* dhuecolor = CL_PLColours_ToRGB(&dhvalue);
				
				// apply darker damage hue color to the shell
				float red = dhuecolor[0] / 255.0f * 0.7f;
				float green = dhuecolor[1] / 255.0f * 0.7f;
				float blue = dhuecolor[2] / 255.0f * 0.7f;
				
				ApplyShellEffect(glsl, red, green, blue, cl.time, shellAlpha, *shell_unit);
				return true;
			}
		}
	}
	else
	{
		if (e == &cl.viewent && !chase_active.value)
		{
			if (r_coloredpowerupglow.value)
			{
				float shellAlpha = R_PowerupShellTextureAlpha();
				if (shellAlpha <= 0.0001f)
					return false;

				if ((powerup_items & IT_QUAD) && (powerup_items & IT_INVULNERABILITY))
					ApplyShellEffect(glsl, 1.0f, 0.0f, 1.0f, cl.time, shellAlpha, *shell_unit);
				else if (powerup_items & IT_QUAD)
					ApplyShellEffect(glsl, 0.0f, 0.0f, 1.0f, cl.time, shellAlpha, *shell_unit);
				else if (powerup_items & IT_INVULNERABILITY)
					ApplyShellEffect(glsl, 1.0f, 0.0f, 0.0f, cl.time, shellAlpha, *shell_unit);
				else
					return false;
				return true;
			}
		}
	}

	return false;
}

static void R_RestoreAliasShellTextureState(aliasglsl_t* glsl, int shell_unit) // -- woods #powershell
{
	GL_Uniform1iFunc(glsl->useShellTexLoc, 0);
	if (shell_unit >= 0)
	{
		GL_SelectTexture(GL_TEXTURE0_ARB + shell_unit);
		GL_Bind(NULL);
	}
	GL_SelectTexture(GL_TEXTURE0);
}

/*
=============
R_EndAliasOutlineRendering -- woods #routline
=============
*/
void R_EndAliasOutlineRendering(void)
{
	// Restore the previous OpenGL state
	glDisable(GL_STENCIL_TEST);
	glPopAttrib();
}

/*
=============
GL_BindAliasPose

Bind currententity's mesh buffers and point the pose attributes at one
surface's vertices for this lerp. The caller enables the attribute arrays.
=============
*/
static void GL_BindAliasPose (aliashdr_t *paliashdr, const lerpdata_t *lerpdata)
{
	GL_BindBuffer (GL_ARRAY_BUFFER, currententity->model->meshvbo);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, currententity->model->meshindexesvbo);

	switch(paliashdr->poseverttype)
	{
	case PV_QUAKE1:
		GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, 0, GL_AliasVertexOffset (currententity->model, paliashdr->vbostofs));

		GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof (meshxyz_mdl_t), GLARB_GetXYZOffset_MDL (currententity->model, paliashdr, lerpdata->pose1));
		GL_VertexAttribPointerFunc (pose2VertexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof (meshxyz_mdl_t), GLARB_GetXYZOffset_MDL (currententity->model, paliashdr, lerpdata->pose2));
		// GL_TRUE to normalize the signed bytes to [-1 .. 1]
		GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl_t), GLARB_GetNormalOffset_MDL (currententity->model, paliashdr, lerpdata->pose1));
		GL_VertexAttribPointerFunc (pose2NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl_t), GLARB_GetNormalOffset_MDL (currententity->model, paliashdr, lerpdata->pose2));
		break;
	case PV_QUAKEFORGE:
		GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, 0, GL_AliasVertexOffset (currententity->model, paliashdr->vbostofs));

		GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 4, GL_UNSIGNED_SHORT, GL_FALSE, sizeof (meshxyz_mdl16_t), GLARB_GetXYZOffset_MDLQF (currententity->model, paliashdr, lerpdata->pose1));
		GL_VertexAttribPointerFunc (pose2VertexAttrIndex, 4, GL_UNSIGNED_SHORT, GL_FALSE, sizeof (meshxyz_mdl16_t), GLARB_GetXYZOffset_MDLQF (currententity->model, paliashdr, lerpdata->pose2));
		// GL_TRUE to normalize the signed bytes to [-1 .. 1]
		GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl16_t), GLARB_GetNormalOffset_MDLQF (currententity->model, paliashdr, lerpdata->pose1));
		GL_VertexAttribPointerFunc (pose2NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl16_t), GLARB_GetNormalOffset_MDLQF (currententity->model, paliashdr, lerpdata->pose2));
		break;
	case PV_QUAKE3:
		GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, 0, GL_AliasVertexOffset (currententity->model, paliashdr->vbostofs));

		GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 4, GL_SHORT, GL_FALSE, sizeof (meshxyz_md3_t), GLARB_GetXYZOffset_MD3 (currententity->model, paliashdr, lerpdata->pose1));
		GL_VertexAttribPointerFunc (pose2VertexAttrIndex, 4, GL_SHORT, GL_FALSE, sizeof (meshxyz_md3_t), GLARB_GetXYZOffset_MD3 (currententity->model, paliashdr, lerpdata->pose2));
		// GL_TRUE to normalize the signed bytes to [-1 .. 1]
		GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_md3_t), GLARB_GetNormalOffset_MD3 (currententity->model, paliashdr, lerpdata->pose1));
		GL_VertexAttribPointerFunc (pose2NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_md3_t), GLARB_GetNormalOffset_MD3 (currententity->model, paliashdr, lerpdata->pose2));
		break;
	case PV_IQM:
		{
			size_t offset = paliashdr->vbovertofs;

			GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 3, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (currententity->model, offset + offsetof(iqmvert_t, xyz)));
			GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 3, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (currententity->model, offset + offsetof(iqmvert_t, norm)));
			GL_VertexAttribPointerFunc (boneWeightAttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (currententity->model, offset + offsetof(iqmvert_t, weight)));
			GL_VertexAttribPointerFunc (boneIndexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (currententity->model, offset + offsetof(iqmvert_t, idx)));
			GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (currententity->model, offset + offsetof(iqmvert_t, st)));

			GL_EnableVertexAttribArrayFunc (vertColoursAttrIndex);
			GL_VertexAttribPointerFunc (vertColoursAttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (currententity->model, offset + offsetof(iqmvert_t, rgba)));
		}
		break;
	}
}

/* Only network entities can be paired with local server edicts. Use integer
 * addresses so temporary, static and CSQC entities never incur pointer UB.
 */
static float R_GrenadeGlowTimeRemaining(const entity_t *e)
{
	extern cvar_t scr_showgrenadecounter;
	uintptr_t offset;

	if ((int)scr_showgrenadecounter.value != 3 || !sv.active || !e || !cl.entities ||
		(uintptr_t)e < (uintptr_t)cl.entities)
		return -1.0f;
	offset = (uintptr_t)e - (uintptr_t)cl.entities;
	if (offset % sizeof(*e) || offset / sizeof(*e) >= (uintptr_t)cl.num_entities)
		return -1.0f;
	return SCR_GrenadeGlowTimeRemaining((int)(offset / sizeof(*e)));
}

static void R_GrenadeGlowColor(float remaining, grenade_glow_t *glow)
{
	float elapsed = CLAMP(0.0f, 1.0f - remaining / 2.5f, 1.0f);
	/* Integral of a 1.1 -> 10 Hz acceleration: continuous phase, no frame
	 * accumulation, and a separate clock for each grenade's remaining fuse.
	 */
	float cycles = 2.5f * (1.1f * elapsed + (8.9f / 3.0f) * elapsed * elapsed * elapsed);
	float pulse = 0.5f - 0.5f * cosf(2.0f * M_PI * cycles);
	/* The last crest merges into a held flare. SV_RunThink fires up to a frame
	 * early, so no pulse phase can be timed to land on the detonation itself.
	 */
	float flare = CLAMP(0.0f, (0.12f - remaining) / 0.06f, 1.0f);
	float heat, strength;

	flare = flare * flare * (3.0f - 2.0f * flare);
	pulse = q_max(pulse, flare);
	heat = elapsed * pulse * pulse;
	strength = 0.10f + 0.12f * elapsed + (0.12f + 0.36f * elapsed) * pulse;

	/* Red alone loses luminance as the fuse runs down, so each crest heats the
	 * surface toward yellow-white while the halo stays a red rim around it.
	 * The shader dims this by the skin's detail, which would leave a dark skin
	 * tan rather than hot, so the hot color overdrives past 1 to make up for it.
	 */
	glow->surface[0] = 1.0f + heat;
	glow->surface[1] = (0.42f - 0.35f * elapsed + (0.78f - 0.42f + 0.35f * elapsed) * heat) * (1.0f + heat);
	glow->surface[2] = (0.025f - 0.017f * elapsed + (0.36f - 0.025f + 0.017f * elapsed) * heat) * (1.0f + heat);
	glow->surface[3] = strength + 0.15f * heat;
	glow->halo[0] = 1.0f;
	glow->halo[1] = 0.42f - 0.30f * elapsed;
	glow->halo[2] = 0.025f - 0.017f * elapsed;
	glow->halo[3] = strength;
	glow->halo_width = 1.4f + (0.8f + 1.6f * elapsed) * pulse;
}

/* Hold a few pixels of halo at range, without ever ballooning a distant one. */
static float R_GrenadeGlowHaloWidth(float width, float distance, float fov_x, float view_width)
{
	float pixel = 2.0f * distance * tanf(fov_x * (float)M_PI / 360.0f) / q_max(view_width, 1.0f);

	return q_max(width, q_min(3.0f * pixel, 8.0f));
}

/* Nested expanded silhouettes form a soft halo. They are drawn inside out, so
 * the grenade's own depth hides everything but the rim, and after all opaque
 * fills, so no other model can cover it or clip it. Pass 4 fades it in fog.
 */
static void R_DrawGrenadeGlow(aliasglsl_t *glsl, aliashdr_t *hdr, entity_t *e, const grenade_glow_t *glow)
{
	float meshunit = (fabsf(hdr->scale[0]) + fabsf(hdr->scale[1]) + fabsf(hdr->scale[2])) / 3.0f;
	float width;
	vec3_t offset;
	int i;

	if (meshunit <= 0.0f || entalpha < 1.0f)
		return;
	VectorSubtract(e->origin, r_origin, offset);
	width = R_GrenadeGlowHaloWidth(glow->halo_width, VectorLength(offset),
		r_refdef.fov_x, r_refdef.vrect.width);
	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);
	glDisable(GL_STENCIL_TEST);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_FALSE);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_FRONT);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 4);
	GL_Uniform1iFunc(glsl->shellModeLoc, 2);
	GL_Uniform1fFunc(glsl->shellTimeLoc, 0.0f);
	GL_Uniform4fFunc(glsl->shellWaveParamsLoc, 0, 0, 0, 0);
	for (i = 0; i < GRENADE_GLOW_SHELLS; ++i)
	{
		float falloff = (float)(GRENADE_GLOW_SHELLS - i) / GRENADE_GLOW_SHELLS;

		GL_Uniform1fFunc(glsl->outlineWidthLoc, width * (i + 1) / GRENADE_GLOW_SHELLS / meshunit);
		GL_Uniform4fFunc(glsl->outlineColorLoc, glow->halo[0], glow->halo[1], glow->halo[2],
			glow->halo[3] * 0.33f * falloff * falloff);
		glDrawElements(GL_TRIANGLES, hdr->numindexes, GL_UNSIGNED_SHORT,
			e->model->meshindexesvboptr + hdr->eboofs);
		rs_aliaspasses += hdr->numtris;
	}
	glPopAttrib();
	GL_Uniform1iFunc(glsl->isOutlinePassLoc, 0);
	GL_Uniform1iFunc(glsl->shellModeLoc, 0);
	GL_Uniform1fFunc(glsl->outlineWidthLoc, 0.0f);
}

/*
=============
See-through skin pixels -- r_aliasalphapixels

A solid entity whose skin has see-through pixels is drawn twice. The opaque
pass keeps only the solid pixels and writes depth as usual. The alpha pass
blends the rest, sorted with the other translucent entities. MF_HOLEY models
asked for hard-edged cutouts, so they keep those.
=============
*/
typedef enum
{
	ALPHAPIXELS_ALL,	// no split: draw every pixel
	ALPHAPIXELS_SOLID,
	ALPHAPIXELS_BLEND
} alphapixels_t;

#define ALPHAPIXELS_CUTOFF	0.99f	// alpha of 253 and up is solid, so lossy texture formats still write depth

static qboolean R_AliasModelHasAlphaPixels (const qmodel_t *model)
{
	return r_aliasalphapixels.value && (model->flags & (MOD_ALPHASKIN | MF_HOLEY)) == MOD_ALPHASKIN;
}

static qboolean R_AliasUseAlphaPixels (const entity_t *e)
{
	return R_AliasModelHasAlphaPixels (e->model) && !r_drawflat_cheatsafe && !r_lightmap_cheatsafe &&
		r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL;
}

static qboolean R_AliasTextureHasAlphaPixels (const gltexture_t *tex)
{
	return tex && (tex->flags & TEXPREF_ALPHAPIXELS);
}

// MD3 glow textures can carry an alpha mask regardless of whether any base skin
// on the model has see-through pixels. Other formats may have unused alpha.
static qboolean R_AliasUseGlowAlpha (const aliashdr_t *hdr, const gltexture_t *luma)
{
	return r_aliasalphapixels.value && hdr && hdr->poseverttype == PV_QUAKE3 &&
		!r_drawflat_cheatsafe && !r_lightmap_cheatsafe &&
		R_AliasTextureHasAlphaPixels (luma);
}

// True for entities the opaque pass leaves unfinished. Faded and additive ones
// already blend their whole skin in a single pass.
qboolean R_AliasNeedsAlphaPixelPass (const entity_t *e)
{
	return e->model && !e->model->needload && e->model->type == mod_alias && R_AliasUseAlphaPixels (e) &&
		ENTALPHA_DECODE(e->alpha) == 1 && !(e->effects & EF_ADDITIVE);
}

/*
=============
GL_DrawAliasFrame_GLSL -- ericw

Optimized alias model drawing codepath.
Compared to the original GL_DrawAliasFrame, this makes 1 draw call,
no vertex data is uploaded (it's already in the r_meshvbo and r_meshindexesvbo
static VBOs), and lerping and lighting is done in the vertex shader.

Supports optional overbright, optional fullbright pixels.

Based on code by MH from RMQEngine
=============
*/
static void GL_DrawAliasFrame_GLSL (aliasglsl_t *glsl, aliashdr_t *paliashdr, lerpdata_t lerpdata, struct skintextures_s tex, entity_t *e, qboolean depthonly, qboolean surfacefade, alphapixels_t alphapixels)
{
	GLfloat	tints[3][4];
	grenade_glow_t grenade_glow = {{0}};
	float grenade_remaining;
	float	blend;
	qboolean applied_shell;
	int shell_unit;

	if (!currententity->model) // woods -- flush guard
		return;

	if (lerpdata.pose1 != lerpdata.pose2)
	{
		blend = lerpdata.blend;
	}
	else // poses the same means either 1. the entity has paused its animation, or 2. r_lerpmodels is disabled
	{
		blend = 0;
	}

	GL_UseProgramFunc (glsl->program);

	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2NormalAttrIndex);

	GL_BindAliasPose (paliashdr, &lerpdata);

#define MyVectorScale(a,s,b) do{(b)[0]=(s)*(a)[0];(b)[1]=(s)*(a)[1];(b)[2]=(s)*(a)[2];}while(0)
	if (cl.scores && e->netstate.colormap > 0 && e->netstate.colormap <= cl.maxclients)
	{
		scoreboard_t* sb = &cl.scores[e->netstate.colormap - 1];
		qboolean have_view_score = cl.viewentity > 0 && cl.viewentity <= cl.maxclients;
		qboolean isSamePants = false;
		qboolean isSelf = false;
		byte* pal;

		const char* enemycolor = gl_enemycolor.string;
		const char* teamcolor = gl_teamcolor.string;

		plcolour_t enemy = CL_PLColours_Parse(enemycolor);
		plcolour_t team = CL_PLColours_Parse(teamcolor);

		qboolean isTeamColorSet = strcmp(gl_teamcolor.string, "") != 0;
		qboolean isEnemyColorSet = strcmp(gl_enemycolor.string, "") != 0;
		if (have_view_score)
		{
			isSamePants = sb->pants.basic == cl.scores[cl.viewentity - 1].pants.basic;
			isSelf = sb->userinfo == CL_GetSafeViewEntityUserinfo();
		}

		if ((isTeamColorSet || isEnemyColorSet) && !cls.demoplayback && !isSelf && have_view_score && key_dest != key_menu) // woods #enemycolors, do we run it?
		{
			if (isTeamColorSet && !isEnemyColorSet && cl.teamcolor[0]) // team color active, enemy blank
			{
				if (isSamePants) // player has SAME color than me, set TEAM COLOR
				{
					pal = CL_PLColours_ToRGB(&team);
					MyVectorScale(pal, 1.0 / 255, tints[0]);
					MyVectorScale(pal, 1.0 / 255, tints[1]);
				}
				else
				{
					pal = CL_PLColours_ToRGB(&sb->pants);
					MyVectorScale(pal, 1.0 / 255, tints[0]);
					pal = CL_PLColours_ToRGB(&sb->shirt);
					MyVectorScale(pal, 1.0 / 255, tints[1]);
				}
			}

			if (isEnemyColorSet && !isTeamColorSet && cl.teamcolor[0]) // enemy color active, team blank
			{
				if (!isSamePants) // player has diff color than me, set ENEMY COLOR
				{
					pal = CL_PLColours_ToRGB(&enemy);
					MyVectorScale(pal, 1.0 / 255, tints[0]);
					MyVectorScale(pal, 1.0 / 255, tints[1]);
				}
				else
				{
					pal = CL_PLColours_ToRGB(&sb->pants);
					MyVectorScale(pal, 1.0 / 255, tints[0]);
					pal = CL_PLColours_ToRGB(&sb->shirt);
					MyVectorScale(pal, 1.0 / 255, tints[1]);
				}
			}

			if (isEnemyColorSet && isTeamColorSet && cl.teamcolor[0]) // both enemy and team active
			{
				if (!isSamePants) // player has diff color than me, set ENEMY COLOR
				{
					pal = CL_PLColours_ToRGB(&enemy);
					MyVectorScale(pal, 1.0 / 255, tints[0]);
					MyVectorScale(pal, 1.0 / 255, tints[1]);
				}
				if (isSamePants) // player has SAME color than me, set TEAM COLOR
				{
					pal = CL_PLColours_ToRGB(&team);
					MyVectorScale(pal, 1.0 / 255, tints[0]);
					MyVectorScale(pal, 1.0 / 255, tints[1]);
				}
			}

			if (isEnemyColorSet && !cl.teamcolor[0])// ffa all enemies green
			{
				pal = CL_PLColours_ToRGB(&enemy);
				MyVectorScale(pal, 1.0 / 255, tints[0]);
				MyVectorScale(pal, 1.0 / 255, tints[1]);
			}
			else if (!isEnemyColorSet && !cl.teamcolor[0])
			{
				pal = CL_PLColours_ToRGB(&sb->pants);
				MyVectorScale(pal, 1.0 / 255, tints[0]);
				pal = CL_PLColours_ToRGB(&sb->shirt);
				MyVectorScale(pal, 1.0 / 255, tints[1]);
			}

		}
		else // default case, no enemy or team colors on
		{
			pal = CL_PLColours_ToRGB(&sb->pants);
			MyVectorScale(pal, 1.0 / 255, tints[0]);
			pal = CL_PLColours_ToRGB(&sb->shirt);
			MyVectorScale(pal, 1.0 / 255, tints[1]);
		}
	}
	else
	{
		MyVectorScale((byte*)&d_8to24table[BOTTOM_RANGE+15], 1.0/255, tints[0]);
		MyVectorScale((byte*)&d_8to24table[TOP_RANGE+15], 1.0/255, tints[1]);
	}
	tints[0][3] = 1;
	tints[1][3] = 1;
	MyVectorScale(e->netstate.glowmod, 1.0/32, tints[2]);
	tints[2][3] = R_AliasUseGlowAlpha (paliashdr, tex.luma) ? 1 : 0;

	// set textures
	GL_SelectTexture (GL_TEXTURE0);
	GL_Bind (tex.base);

	if (tex.luma)
	{
		GL_SelectTexture (GL_TEXTURE1);
		GL_Bind (tex.luma);
	}
	else
		tints[2][0] = tints[2][1] = tints[2][2] = tints[2][3] = 0;

	if (tex.lower)
	{
		GL_SelectTexture (GL_TEXTURE2);
		GL_Bind (tex.lower);
	}
	else
		tints[0][0] = tints[0][1] = tints[0][2] = tints[0][3] = 0;	//ask the glsl to not read it

	if (tex.upper)
	{
		GL_SelectTexture (GL_TEXTURE3);
		GL_Bind (tex.upper);
	}
	else
		tints[1][0] = tints[1][1] = tints[1][2] = tints[1][3] = 0;

// set uniforms
	if (glsl->blendLoc != -1)
		GL_Uniform1fFunc (glsl->blendLoc, blend);
	if (glsl->bonesLoc != -1)
		GL_Uniform4fvFunc (glsl->bonesLoc, paliashdr->numbones*3, lerpdata.bonestate->mat);
	if (glsl->md5NormalsLoc != -1)
		GL_Uniform1iFunc (glsl->md5NormalsLoc, paliashdr->md5);
	GL_Uniform3fFunc (glsl->shadevectorLoc, shadevector[0], shadevector[1], shadevector[2]);
	GL_Uniform4fFunc (glsl->lightColorLoc, lightcolor[0], lightcolor[1], lightcolor[2], entalpha);	//this includes colormod
	GL_Uniform1iFunc (glsl->useFullbrightTexLoc, (tex.luma != NULL) ? 1 : 0);
	GL_Uniform1fFunc (glsl->useOverbrightLoc, overbright ? 1 : 0);
	GL_Uniform1iFunc (glsl->useAlphaTestLoc, alphapixels != ALPHAPIXELS_ALL || (currententity->model->flags & MF_HOLEY) ? 1 : 0);
	if (alphapixels == ALPHAPIXELS_SOLID)
		GL_Uniform2fFunc (glsl->alphaRangeLoc, ALPHAPIXELS_CUTOFF, 2.0f);
	else if (alphapixels == ALPHAPIXELS_BLEND)
		GL_Uniform2fFunc (glsl->alphaRangeLoc, 1.0f / 512.0f, ALPHAPIXELS_CUTOFF);
	GL_Uniform4fvFunc(glsl->colorTintLoc, countof(tints), tints[0]);	//colourmapping and glowmod.
	GL_Uniform1iFunc (glsl->fogModeLoc, Fog_GetMode());
	if (!depthonly && (r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL ||
		r_alias_outline_phase == ALIAS_OUTLINE_PHASE_GRENADE_GLOW) &&
		(grenade_remaining = R_GrenadeGlowTimeRemaining(e)) >= 0.0f)
	{
		R_GrenadeGlowColor(grenade_remaining, &grenade_glow);
		if (r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL)
			GL_Uniform4fvFunc(glsl->grenadeGlowLoc, 1, grenade_glow.surface);
	}

	if (depthonly)
	{
		// Use the same pose, skin cutouts and projection, without shell/outline effects.
		GL_Uniform1fFunc(glsl->outlineWidthLoc, 0.0f);
		GL_Uniform1iFunc(glsl->isOutlinePassLoc, 0);
		GL_Uniform1iFunc(glsl->shellModeLoc, 0);
		GL_Uniform1iFunc(glsl->useShellTexLoc, 0);
		glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
			currententity->model->meshindexesvboptr + paliashdr->eboofs);
	}
	else if (r_alias_outline_phase == ALIAS_OUTLINE_PHASE_GRENADE_GLOW)
	{
		if (grenade_glow.halo[3] > 0.0f)
			R_DrawGrenadeGlow(glsl, paliashdr, e, &grenade_glow);
	}

	else if (r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL)
	{
		qboolean need_stencil = false;
		qboolean need_pickup_shell = false;
		qboolean need_viewmodel_shell = false;

		// Shells and outlines were drawn with the solid pixels.
		if (alphapixels == ALPHAPIXELS_BLEND)
			;
		else if (e == &cl.viewent)
		{
			if (GL_VIEWMODEL_STENCIL_BIT() && gl_laserpoint.value)
				need_stencil = true;
			if (r_coloredpowerupglow.value && gl_powerupshells.value > 0.0f && gl_stencilbits && !chase_active.value)
			{
				int powerup_items = cl.items | (M_LivePreview_UsePowerupShells() ? IT_QUAD : 0);
				qboolean damage_hue_active = cl_damagehue.value != 0.0f && (cl.time <= cl.faceanimtime || M_LivePreview_UseDamageTint());
				if (damage_hue_active || (powerup_items & (IT_QUAD | IT_INVULNERABILITY)) != 0)
				{
					need_viewmodel_shell = true;
					need_stencil = true;
				}
			}
		}
		else
		{
			if (r_coloredpowerupglow.value && gl_stencilbits && gl_powerupshells.value >= 2.0f)
			{
				vec3_t shellColor;
				if (R_GetPowerupPickupShellColor(e, shellColor))
				{
					need_pickup_shell = true;
					need_stencil = true;
				}
			}
			// Inline outlines read stencil bit 0x01; deferred opaque outlines re-mask later.
			// CSQC viewmodels also stay inline in R_DrawAliasModelOutline.
			if (r_outline.value > 0.0f && gl_stencilbits &&
				(!r_alias_outline_collecting || entalpha < 1.0f ||
				(e->eflags & EFLAGS_VIEWMODEL) ||
				(e->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_MIRRORED)) ||
				r_num_deferred_alias_outlines >= (int)countof(r_deferred_alias_outlines)))
			{
				need_stencil = true;
			}
		}

		if (need_stencil)
		{
			R_BeginAliasOutlineRendering(glsl); // woods #routline
			if (surfacefade)
				glDepthFunc(R_AliasUseAlphaPixels(e) ? GL_LEQUAL : GL_EQUAL); // Only shade the surface selected by the depth prepass.
			if (alphapixels == ALPHAPIXELS_SOLID)
			{
				qboolean need_outline_mask = need_viewmodel_shell || need_pickup_shell ||
					(e != &cl.viewent && r_outline.value > 0.0f);
				GLuint laser_bit = (e == &cl.viewent && gl_laserpoint.value) ? GL_VIEWMODEL_STENCIL_BIT() : 0;

				if (need_outline_mask || laser_bit)
				{
					GLboolean colormask[4];
					// Preserve the caller's colour mask so r_stereo eyes keep their own channels.
					glGetBooleanv(GL_COLOR_WRITEMASK, colormask);
					glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
					glDepthMask(GL_FALSE);

					if (need_outline_mask)
					{
						// Mask the whole surface in bit 0x01 so shells and outlines don't
						// flood see-through pixels, without touching the laser bit.
						if (laser_bit)
							glStencilMask(0x01);
						GL_Uniform1iFunc(glsl->useAlphaTestLoc, 0);
						glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
							currententity->model->meshindexesvboptr + paliashdr->eboofs);
						GL_Uniform1iFunc(glsl->useAlphaTestLoc, 1);
					}
					if (laser_bit)
					{
						// Mask only visible (alpha > 0) pixels in the laser bit so the
						// laser sight still shows through completely transparent cutouts.
						glStencilMask(laser_bit);
						GL_Uniform2fFunc(glsl->alphaRangeLoc, 1.0f / 512.0f, 2.0f);
						glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
							currententity->model->meshindexesvboptr + paliashdr->eboofs);
						GL_Uniform2fFunc(glsl->alphaRangeLoc, ALPHAPIXELS_CUTOFF, 2.0f);
						glStencilMask(0x01u | laser_bit);
					}

					glDepthMask(GL_TRUE);
					glColorMask(colormask[0], colormask[1], colormask[2], colormask[3]);
				}
			}
		}
		else
		{
			GL_Uniform1fFunc(glsl->outlineWidthLoc, 0.0f);
			GL_Uniform1iFunc(glsl->isOutlinePassLoc, 0);
		}

		applied_shell = R_ApplyPowerupShellEffect(glsl, e, tex, &shell_unit); // woods #powershell

		// draw
		glDrawElements (GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT, currententity->model->meshindexesvboptr+paliashdr->eboofs);
		if (applied_shell)
			R_RestoreAliasShellTextureState(glsl, shell_unit); // woods #powershell

		if (alphapixels == ALPHAPIXELS_BLEND)
			;
		else if (e != &cl.viewent)
		{
			if (grenade_glow.halo[3] > 0.0f)
				R_QueueGrenadeGlow(e);
			if (need_pickup_shell)
				R_DrawPowerupPickupShell(glsl, paliashdr, &lerpdata, e); // woods #powershell
			if (r_outline.value > 0.0f)
			{
				// The outline leaves depth writes on and blending off. With a
				// stencil buffer the Begin/End bracket restores this surface's
				// state; without one, save it here so a translucent or additive
				// model's later surfaces keep blending and skip depth writes.
				qboolean save_blend = !need_stencil && (entalpha < 1.0f || (e->effects & EF_ADDITIVE));
				if (save_blend)
					glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT);
				R_DrawAliasModelOutline(glsl, paliashdr, &lerpdata, e); // woods #routline
				if (save_blend)
					glPopAttrib();
			}
		}
		else if (need_viewmodel_shell)
			R_DrawViewmodelShell(glsl, paliashdr, &lerpdata, e); // woods #powershell -- self-gating: powerup shells and damage hue

		if (need_stencil)
			R_EndAliasOutlineRendering(); // woods #routline
	}
	else
	{
		alias_outline_phase_t saved_phase = r_alias_outline_phase;
		alias_outline_phase_t first_phase = saved_phase, last_phase = saved_phase;

		// A single surface has no cross-surface stencil dependencies. Keep its
		// textures, uniforms, pose attributes and entity transform bound across
		// all passes instead of preparing the entire model once per pass.
		if (saved_phase == ALIAS_OUTLINE_PHASE_SINGLE_SURFACE)
		{
			first_phase = ALIAS_OUTLINE_PHASE_MASK;
			last_phase = r_alias_outline_unique ? ALIAS_OUTLINE_PHASE_RING : ALIAS_OUTLINE_PHASE_SCRUB;
			rs_aliaspolys += (last_phase - first_phase) * paliashdr->numtris;
			rs_aliaspasses += (last_phase - first_phase) * paliashdr->numtris;
		}

		for (r_alias_outline_phase = first_phase;
			r_alias_outline_phase <= last_phase; ++r_alias_outline_phase)
		{
			glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT |
				GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);
			glEnable(GL_DEPTH_TEST);
			glEnable(GL_STENCIL_TEST);
			glDepthFunc(GL_LEQUAL);
			glDepthMask(GL_FALSE);

			if (r_alias_outline_phase == ALIAS_OUTLINE_PHASE_RING)
			{
				R_DrawAliasModelOutline(glsl, paliashdr, &lerpdata, e);
			}
			else
			{
				GL_Uniform1fFunc(glsl->outlineWidthLoc, 0.0f);
				GL_Uniform1iFunc(glsl->isOutlinePassLoc, 0);
				GL_Uniform1iFunc(glsl->shellModeLoc, 0);
				GL_Uniform1iFunc(glsl->useShellTexLoc, 0);
				glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
				glStencilFunc(GL_ALWAYS,
					r_alias_outline_phase == ALIAS_OUTLINE_PHASE_MASK ? (GLint)r_alias_outline_ref : 0,
					(GLint)r_alias_outline_refmask);
				glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
				glStencilMask(r_alias_outline_refmask);
				glDrawElements(GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
					currententity->model->meshindexesvboptr + paliashdr->eboofs);
			}

			glPopAttrib();
		}
		r_alias_outline_phase = saved_phase;
	}

// clean up
	if (alphapixels != ALPHAPIXELS_ALL)
		GL_Uniform2fFunc (glsl->alphaRangeLoc, 0.666f, 2.0f);
	if (grenade_glow.surface[3] > 0.0f)
		GL_Uniform4fFunc(glsl->grenadeGlowLoc, 0, 0, 0, 0);
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (vertColoursAttrIndex);

	GL_UseProgramFunc (0);
	GL_SelectTexture (GL_TEXTURE0);

	rs_aliaspasses += paliashdr->numtris;
}

/*
=============
GL_DrawAliasFrame
-- johnfitz -- rewritten to support colored light, lerping, entalpha, multitexture, and r_drawflat
-- spike -- rewritten to use vertex arrays, which should be slightly faster thanks to less branches+gl calls (note that this requires gl1.1, which we depend on anyway for texture objects, and is pretty much universal.
=============
*/
void GL_DrawAliasFrame (aliashdr_t *paliashdr, lerpdata_t lerpdata)
{
	if (!currententity->model) // woods -- flush guard
		return;

	static	vec3_t vpos[65536];
	static	vec4_t vc[65536];
	int i;
	float	blend, iblend;
	const float *texcoords = (const float *)GL_AliasVertexOffset (currententity->model, paliashdr->vbostofs);
	int texcoordstride = 0;
	qboolean use_viewmodel_stencil = false;
	GLuint viewmodel_stencil_bit = GL_VIEWMODEL_STENCIL_BIT();

	if (viewmodel_stencil_bit && gl_laserpoint.value && currententity == &cl.viewent)
	{
		glPushAttrib(GL_STENCIL_BUFFER_BIT | GL_ENABLE_BIT);
		glEnable(GL_STENCIL_TEST);
		glStencilMask(viewmodel_stencil_bit);
		glStencilFunc(GL_ALWAYS, (GLint)viewmodel_stencil_bit, (GLint)viewmodel_stencil_bit);
		glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
		use_viewmodel_stencil = true;
	}

	if (lerpdata.pose1 != lerpdata.pose2)
	{
		blend = lerpdata.blend;
		iblend = 1.0-blend;
	}
	else // poses the same means either 1. the entity has paused its animation, or 2. r_lerpmodels is disabled
	{
		blend = 1;
		iblend = 0;
	}

	//pose1*iblend + pose2*blend

	if (shading && r_drawflat_cheatsafe)
	{
		shading = false;
		glColor4f (rand()%256/255.0, rand()%256/255.0, rand()%256/255.0, entalpha);
	}

	glEnableClientState(GL_VERTEX_ARRAY);
	switch(paliashdr->poseverttype)
	{
	case PV_QUAKE1:
	case PV_QUAKEFORGE:	//just going to ignore the extra data here.
		{
			trivertx_t *verts1 = (trivertx_t*)((byte *)paliashdr + paliashdr->vertexes) + lerpdata.pose1 * paliashdr->numverts_vbo*(paliashdr->poseverttype==PV_QUAKEFORGE?2:1);
			trivertx_t *verts2 = (trivertx_t*)((byte *)paliashdr + paliashdr->vertexes) + lerpdata.pose2 * paliashdr->numverts_vbo*(paliashdr->poseverttype==PV_QUAKEFORGE?2:1);

			if (iblend)
			{
				for (i = 0; i < paliashdr->numverts_vbo; i++)
				{
					vpos[i][0] = verts1[i].v[0] * iblend + blend * verts2[i].v[0];
					vpos[i][1] = verts1[i].v[1] * iblend + blend * verts2[i].v[1];
					vpos[i][2] = verts1[i].v[2] * iblend + blend * verts2[i].v[2];
				}
				GL_BindBuffer (GL_ARRAY_BUFFER, 0);
				glVertexPointer(3, GL_FLOAT, sizeof (vpos[0]), vpos);

				if (shading)
				{
					for (i = 0; i < paliashdr->numverts_vbo; i++)
					{
						vc[i][0] = (shadedots[verts1->lightnormalindex]*iblend + shadedots[verts2->lightnormalindex]*blend) * lightcolor[0];
						vc[i][1] = (shadedots[verts1->lightnormalindex]*iblend + shadedots[verts2->lightnormalindex]*blend) * lightcolor[1];
						vc[i][2] = (shadedots[verts1->lightnormalindex]*iblend + shadedots[verts2->lightnormalindex]*blend) * lightcolor[2];
						vc[i][3] = entalpha;
					}
					glEnableClientState(GL_COLOR_ARRAY);
					glColorPointer(4, GL_FLOAT, sizeof(*vc), vc);
				}
			}
			else
			{
				if (shading)
				{
					for (i = 0; i < paliashdr->numverts_vbo; i++)
					{
						vc[i][0] = shadedots[verts2->lightnormalindex] * lightcolor[0];
						vc[i][1] = shadedots[verts2->lightnormalindex] * lightcolor[1];
						vc[i][2] = shadedots[verts2->lightnormalindex] * lightcolor[2];
						vc[i][3] = entalpha;
					}
					glEnableClientState(GL_COLOR_ARRAY);
					GL_BindBuffer (GL_ARRAY_BUFFER, 0);
					glColorPointer(4, GL_FLOAT, 0, vc);
				}

				//glVertexPointer may not take GL_UNSIGNED_BYTE, which means we can't use our vbos. attribute 0 MAY be vertex coords, but I don't want to depend on that.
				for (i = 0; i < paliashdr->numverts_vbo; i++)
				{
					vpos[i][0] = verts2[i].v[0];
					vpos[i][1] = verts2[i].v[1];
					vpos[i][2] = verts2[i].v[2];
				}
				GL_BindBuffer (GL_ARRAY_BUFFER, 0);
				glVertexPointer(3, GL_FLOAT, sizeof (vpos[0]), vpos);
			}
		}
		break;
	case PV_QUAKE3:
		{
			md3XyzNormal_t *verts1 = (md3XyzNormal_t*)((byte *)paliashdr + paliashdr->vertexes) + lerpdata.pose1 * paliashdr->numverts_vbo;
			md3XyzNormal_t *verts2 = (md3XyzNormal_t*)((byte *)paliashdr + paliashdr->vertexes) + lerpdata.pose2 * paliashdr->numverts_vbo;

			if (iblend)
			{
				for (i = 0; i < paliashdr->numverts_vbo; i++)
				{
					vpos[i][0] = verts1[i].xyz[0] * iblend + blend * verts2[i].xyz[0];
					vpos[i][1] = verts1[i].xyz[1] * iblend + blend * verts2[i].xyz[1];
					vpos[i][2] = verts1[i].xyz[2] * iblend + blend * verts2[i].xyz[2];
				}
				GL_BindBuffer (GL_ARRAY_BUFFER, 0);
				glVertexPointer(3, GL_FLOAT, sizeof (vpos[0]), vpos);

				if (shading)
				{
					for (i = 0; i < paliashdr->numverts_vbo; i++)
					{
						vec3_t n;
						float dot;
						// map the normal coordinates in [-1..1] to [-127..127] and store in an unsigned char.
						// this introduces some error (less than 0.004), but the normals were very coarse
						// to begin with
						//this should be a table.
						float lat = (float)verts2[i].latlong[0] * (2 * M_PI)*(1.0 / 255.0);
						float lng = (float)verts2[i].latlong[1] * (2 * M_PI)*(1.0 / 255.0);
						n[0] = blend * cos ( lng ) * sin ( lat );
						n[1] = blend * sin ( lng ) * sin ( lat );
						n[2] = blend * cos ( lat );
						lat = (float)verts1[i].latlong[0] * (2 * M_PI)*(1.0 / 255.0);
						lng = (float)verts1[i].latlong[1] * (2 * M_PI)*(1.0 / 255.0);
						n[0] += iblend * cos ( lng ) * sin ( lat );
						n[1] += iblend * sin ( lng ) * sin ( lat );
						n[2] += iblend * cos ( lat );
						dot = DotProduct(n, shadevector);
						if (dot < 0.0)	//bizzare maths guessed by mh
							dot = 1.0 + dot * (13.0 / 44.0);
						else
							dot = 1.0 + dot;
						vc[i][0] = dot * lightcolor[0];
						vc[i][1] = dot * lightcolor[1];
						vc[i][2] = dot * lightcolor[2];
						vc[i][3] = entalpha;
					}
					glEnableClientState(GL_COLOR_ARRAY);
					glColorPointer(4, GL_FLOAT, 0, vc);
				}
			}
			else
			{
				if (shading)
				{
					for (i = 0; i < paliashdr->numverts_vbo; i++)
					{
						vec3_t n;
						float dot;
						// map the normal coordinates in [-1..1] to [-127..127] and store in an unsigned char.
						// this introduces some error (less than 0.004), but the normals were very coarse
						// to begin with
						//this should be a table.
						float lat = (float)verts2[i].latlong[0] * (2 * M_PI)*(1.0 / 255.0);
						float lng = (float)verts2[i].latlong[1] * (2 * M_PI)*(1.0 / 255.0);
						n[0] = cos ( lng ) * sin ( lat );
						n[1] = sin ( lng ) * sin ( lat );
						n[2] = cos ( lat );
						dot = DotProduct(n, shadevector);
						if (dot < 0.0)	//bizzare maths guessed by mh
							dot = 1.0 + dot * (13.0 / 44.0);
						else
							dot = 1.0 + dot;
						vc[i][0] = dot * lightcolor[0];
						vc[i][1] = dot * lightcolor[1];
						vc[i][2] = dot * lightcolor[2];
						vc[i][3] = entalpha;
					}
					glEnableClientState(GL_COLOR_ARRAY);
					GL_BindBuffer (GL_ARRAY_BUFFER, 0);
					glColorPointer(4, GL_FLOAT, 0, vc);
				}
				GL_BindBuffer (GL_ARRAY_BUFFER, currententity->model->meshvbo);
				glVertexPointer(3, GL_SHORT, sizeof (meshxyz_md3_t), GLARB_GetXYZOffset_MD3 (currententity->model, paliashdr, lerpdata.pose2));
			}
		}
		break;

	case PV_IQM:
		{	//iqm does its blending using bones instead of verts, so we only have to care about one pose here
			int morphpose = 0;
			const iqmvert_t *verts2 = (const iqmvert_t*)((byte *)paliashdr + paliashdr->vertexes) + morphpose * paliashdr->numverts_vbo;
			const iqmvert_t *vboverts2 = (const iqmvert_t*)(currententity->model->meshvboptr+paliashdr->vbovertofs) + (paliashdr->numverts_vbo * morphpose);

			if (lerpdata.bonestate)
			{	//oh dear. its animated. and we don't have any glsl to animate it for us.
				bonepose_t pose;
				const bonepose_t *in;
				const float *xyz;
				float w;
				int j, k;
				for (i = 0; i < paliashdr->numverts_vbo; i++)
				{
					// Match the skeletal GLSL path: blend all four weights, then transform position and normal.
					in = lerpdata.bonestate + verts2[i].idx[0];
					w = verts2[i].weight[0];
					for (j = 0; j < 12; j++)
						pose.mat[j] = in->mat[j] * w;
					for (k = 1; k < 4; k++)
					{
						w = verts2[i].weight[k];
						if (!w)
							continue;
						in = lerpdata.bonestate + verts2[i].idx[k];
						for (j = 0; j < 12; j++)
							pose.mat[j] += in->mat[j] * w;
					}

					xyz = verts2[i].xyz;
					vpos[i][0] = xyz[0]*pose.mat[0] + xyz[1]*pose.mat[1] + xyz[2]*pose.mat[2] + pose.mat[3];
					vpos[i][1] = xyz[0]*pose.mat[4] + xyz[1]*pose.mat[5] + xyz[2]*pose.mat[6] + pose.mat[7];
					vpos[i][2] = xyz[0]*pose.mat[8] + xyz[1]*pose.mat[9] + xyz[2]*pose.mat[10] + pose.mat[11];

					if (shading)
					{
						vec3_t n;
						float dot;

						xyz = verts2[i].norm;
						n[0] = xyz[0]*pose.mat[0] + xyz[1]*pose.mat[1] + xyz[2]*pose.mat[2];
						n[1] = xyz[0]*pose.mat[4] + xyz[1]*pose.mat[5] + xyz[2]*pose.mat[6];
						n[2] = xyz[0]*pose.mat[8] + xyz[1]*pose.mat[9] + xyz[2]*pose.mat[10];
						VectorNormalize(n);

						dot = DotProduct(n, shadevector);
						if (dot < 0.0)	//bizzare maths guessed by mh
							dot = 1.0 + dot * (13.0 / 44.0);
						else
							dot = 1.0 + dot;
						vc[i][0] = dot * lightcolor[0] * verts2[i].rgba[0];
						vc[i][1] = dot * lightcolor[1] * verts2[i].rgba[1];
						vc[i][2] = dot * lightcolor[2] * verts2[i].rgba[2];
						vc[i][3] = entalpha * verts2[i].rgba[3];
					}
				}

				if (shading)
				{
					glEnableClientState(GL_COLOR_ARRAY);
					GL_BindBuffer (GL_ARRAY_BUFFER, 0);
					glColorPointer(4, GL_FLOAT, 0, vc);
				}

				GL_BindBuffer (GL_ARRAY_BUFFER, 0);
				glVertexPointer(3, GL_FLOAT, 0, vpos);
			}
			else
			{
				if (shading)
				{
					for (i = 0; i < paliashdr->numverts_vbo; i++)
					{
						float dot;
						dot = DotProduct(verts2[i].norm, shadevector);
						if (dot < 0.0)	//bizzare maths guessed by mh
							dot = 1.0 + dot * (13.0 / 44.0);
						else
							dot = 1.0 + dot;
						vc[i][0] = dot * lightcolor[0] * verts2[i].rgba[0];
						vc[i][1] = dot * lightcolor[1] * verts2[i].rgba[1];
						vc[i][2] = dot * lightcolor[2] * verts2[i].rgba[2];
						vc[i][3] = entalpha * verts2[i].rgba[3];
					}
					glEnableClientState(GL_COLOR_ARRAY);
					GL_BindBuffer (GL_ARRAY_BUFFER, 0);
					glColorPointer(4, GL_FLOAT, 0, vc);
				}

				GL_BindBuffer (GL_ARRAY_BUFFER, currententity->model->meshvbo);
				glVertexPointer(3, GL_FLOAT, sizeof (iqmvert_t), vboverts2->xyz);
			}
			texcoordstride = sizeof(iqmvert_t);
			texcoords = vboverts2->st;
		}
		break;
	}

// set textures
	GL_BindBuffer (GL_ARRAY_BUFFER, currententity->model->meshvbo);
	if (mtexenabled)
	{
		GL_ClientActiveTextureFunc (GL_TEXTURE0);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_FLOAT, texcoordstride, texcoords);

		GL_ClientActiveTextureFunc (GL_TEXTURE1);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_FLOAT, texcoordstride, texcoords);
	}
	else
	{
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glTexCoordPointer(2, GL_FLOAT, texcoordstride, texcoords);
	}

// draw
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, currententity->model->meshindexesvbo);
	glDrawElements (GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT, currententity->model->meshindexesvboptr + paliashdr->eboofs);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);

	GL_BindBuffer (GL_ARRAY_BUFFER, 0);

// clean up
	if (mtexenabled)
	{
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		GL_ClientActiveTextureFunc (GL_TEXTURE0);
	}
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);

	if (use_viewmodel_stencil)
		glPopAttrib();

	rs_aliaspasses += paliashdr->numtris;
}

/* Reduce before converting to an integer: even finite, positive file
 * intervals can make time/interval exceed the integer range. */
static double R_AliasPoseCycle (double time, float interval, int poses)
{
	if (!isfinite(time) || time <= 0 || !isfinite(interval) || interval <= 0 || poses <= 1)
		return 0;
	return fmod (time / (double)interval, (double)poses);
}

/*
=================
R_SetupAliasFrame -- johnfitz -- rewritten to support lerping
=================
*/
void R_SetupAliasFrame (aliashdr_t *paliashdr, entity_t *e, lerpdata_t *lerpdata)
{
	int frame = e->frame;
	int				posenum, numposes;
	int totalposes = paliashdr->numboneposes ? paliashdr->numboneposes : paliashdr->nummorphposes;

	if ((frame >= paliashdr->numframes) || (frame < 0))
	{
		Con_DPrintf ("R_AliasSetupFrame: no such frame %d for '%s'\n", frame, e->model->name);
		frame = 0;
	}

	if (e == &cl.viewent && r_lerpmodels.value == 3 &&
		!(e->lerpflags & LERP_EXPLICIT) && paliashdr->numframes == 9 &&
		!strcmp(e->model->name, "progs/v_nail2.mdl"))
	{
		// Start the eight-pose firing cycle on the top barrel, aligned with
		// idle. A tap then recoils without spinning; held fire still rotates.
		if (frame > 0)
			frame = (frame + 2) % 8 + 1;

		// Idle and the top shot look aligned, but their vertex/bone identities
		// are half a turn apart. Blending them would twist the barrel cluster.
		if ((frame == 4 && ((e->lerpflags & LERP_WRESET) ||
			e->lerp.state.currentpose == paliashdr->frames[0].firstpose)) ||
			(frame == 0 && e->lerp.state.currentpose == paliashdr->frames[4].firstpose))
			e->lerpflags |= LERP_RESETANIM;
	}

	if (e->lerpflags & LERP_EXPLICIT)
	{
		int frame2 = e->lerp.snap.frame2;
		float frac = e->lerp.snap.lerpfrac;
		float time = cl.time;

		if ((frame2 >= paliashdr->numframes) || (frame2 < 0))
			frame2 = 0;

		if (paliashdr->frames[(frac > 0.5)?frame2:frame].numposes > 1)
		{	//our stronger sequence is a framegroup, but we can only do two-way blends.
			if (frac > 0.5)
			{
				frame = frame2;
				time = e->lerp.snap.time[1];
			}
			else
				time = e->lerp.snap.time[0];

			if (time < 0)
				time = 0;	//just in case...
			frac = R_AliasPoseCycle (time, paliashdr->frames[frame].interval, paliashdr->frames[frame].numposes);
			if (frac >= paliashdr->frames[frame].numposes)
				frac = 0; // float rounding at the end of a cycle
			posenum = (int)frac;
			lerpdata->blend = (frac - posenum);

			numposes = paliashdr->frames[frame].numposes;

			lerpdata->pose1 = paliashdr->frames[frame].firstpose + posenum % numposes;
			lerpdata->pose2 = paliashdr->frames[frame].firstpose + (posenum + 1) % numposes;
		}
		else
		{
			lerpdata->blend = frac;

			lerpdata->pose1 = paliashdr->frames[frame].firstpose;
			lerpdata->pose1 += (int)R_AliasPoseCycle (e->lerp.snap.time[0], paliashdr->frames[frame].interval, paliashdr->frames[frame].numposes);

			lerpdata->pose2 = paliashdr->frames[frame2].firstpose;
			lerpdata->pose2 += (int)R_AliasPoseCycle (e->lerp.snap.time[1], paliashdr->frames[frame2].interval, paliashdr->frames[frame2].numposes);
		}
	}
	else
	{
		/* A cache flush or replacement can retain entity state from a model
		 * with more poses. Reset before the old pose reaches the renderer. */
		if ((unsigned int)e->lerp.state.previouspose >= (unsigned int)totalposes ||
			(unsigned int)e->lerp.state.currentpose >= (unsigned int)totalposes)
			e->lerpflags |= LERP_RESETANIM;
		posenum = paliashdr->frames[frame].firstpose;
		numposes = paliashdr->frames[frame].numposes;

		if (numposes > 1)
		{
			float time = cl.time + e->syncbase;	//Spike: Readded syncbase
			if (time < 0)
				time = 0;	//just in case...
			e->lerp.state.lerptime = paliashdr->frames[frame].interval;	//FIXME: no per-frame intervals
			posenum += (int)R_AliasPoseCycle (time, e->lerp.state.lerptime, numposes);
		}
		else
			e->lerp.state.lerptime = 0.1;

		if (e->lerpflags & LERP_WRESET) // woods #wplerp weapon change reset
		{
			e->lerp.state.lerpstart = 0;
			e->lerp.state.previouspose = 0;
			e->lerp.state.currentpose = 0;
			e->lerpflags -= LERP_WRESET;
		}

		if (e->lerpflags & LERP_RESETANIM) //kill any lerp in progress
		{
			e->lerp.state.lerpstart = 0;
			e->lerp.state.previouspose = posenum;
			e->lerp.state.currentpose = posenum;
			e->lerpflags -= LERP_RESETANIM;
		}
		else if (e->lerp.state.currentpose != posenum) // pose changed, start new lerp
		{
			if (e->lerpflags & LERP_RESETANIM2) //defer lerping one more time
			{
				e->lerp.state.lerpstart = 0;
				e->lerp.state.previouspose = posenum;
				e->lerp.state.currentpose = posenum;
				e->lerpflags -= LERP_RESETANIM2;
			}
			else
			{
				e->lerp.state.lerpstart = cl.time;
				e->lerp.state.previouspose = e->lerp.state.currentpose;
				e->lerp.state.currentpose = posenum;
			}
		}

		//set up values
		if (r_lerpmodels.value && !(e->model->flags & MOD_NOLERP && r_lerpmodels.value < 2)) // woods lerp 3 for smooth sng etc, change != to < 2 #lerp3
		{
			float s = (cls.demoplayback && cls.demospeed < 0.f) ? -1.f : 1.f; // woods (iw) #democontrols
			if (e->lerpflags & LERP_FINISH && numposes == 1)
				lerpdata->blend = CLAMP (0.0f, (float)(cl.time - e->lerp.state.lerpstart) / (e->lerpfinish - e->lerp.state.lerpstart), 1.0f);
			else
				lerpdata->blend = CLAMP (0.0f, (float)(cl.time - e->lerp.state.lerpstart) / e->lerp.state.lerptime * s, 1.0f); // woods (iw) #democontrols
			if (lerpdata->blend == 1.0f)
				e->lerp.state.previouspose = e->lerp.state.currentpose;
			lerpdata->pose1 = e->lerp.state.previouspose;
			lerpdata->pose2 = e->lerp.state.currentpose;
		}
		else //don't lerp
		{
			lerpdata->blend = 1;
			lerpdata->pose1 = posenum;
			lerpdata->pose2 = posenum;
		}
	}

	if (paliashdr->numboneposes)
	{
		static bonepose_t inverted[256];
		bonepose_t lerpbones[256], l;
		int b, j;
		const boneinfo_t *bi = (const boneinfo_t *)((byte*)paliashdr + paliashdr->boneinfo);
		const bonepose_t *p1 = (const bonepose_t *)((byte*)paliashdr + paliashdr->boneposedata) + lerpdata->pose1*paliashdr->numbones;
		const bonepose_t *p2 = (const bonepose_t *)((byte*)paliashdr + paliashdr->boneposedata) + lerpdata->pose2*paliashdr->numbones;
		float w2 = lerpdata->blend;
		float w1 = 1-w2;

		if ((size_t)paliashdr->numbones > countof(lerpbones))
			Sys_Error ("%s has too many bones", e->model->name);

		for (b = 0; b < paliashdr->numbones; b++, p1++, p2++)
		{
			//interpolate it
			for (j = 0; j < 12; j++)
				l.mat[j] = p1->mat[j]*w1 + p2->mat[j]*w2;
			//concat it onto the parent (relative->abs)
			if (bi[b].parent < 0)
				memcpy(lerpbones[b].mat, l.mat, sizeof(l.mat));
			else
				R_ConcatTransforms((void*)lerpbones[bi[b].parent].mat, (void*)l.mat, (void*)lerpbones[b].mat);
			//and finally invert it
			R_ConcatTransforms((void*)lerpbones[b].mat, (void*)bi[b].inverse.mat, (void*)inverted[b].mat);
		}
		lerpdata->bonestate = inverted;	//and now we can use it.
	}
	else
		lerpdata->bonestate = NULL;
}

qboolean R_GetAliasTag (entity_t *ent, int tag, float out[3][4])
{
	aliashdr_t *hdr;
	lerpdata_t pose;

	if (tag <= 0 || !ent->model || ent->model->type != mod_alias)
		return false;
	hdr = Mod_Extradata (ent->model);
	if (tag > hdr->nummd3tags)
		return false;

	R_SetupAliasFrame (hdr, ent, &pose);
	return Mod_MD3TagTransform (hdr, tag, pose.pose1, pose.pose2, pose.blend, out);
}

/*
=================
R_SetupEntityTransform -- johnfitz -- set up transform part of lerpdata
=================
*/
void R_SetupEntityTransform (entity_t *e, lerpdata_t *lerpdata)
{
	float blend;
	vec3_t d;
	int i;

	// if LERP_RESETMOVE, kill any lerps in progress
	if (e->lerpflags & LERP_RESETMOVE)
	{
		e->movelerpstart = 0;
		VectorCopy (e->origin, e->previousorigin);
		VectorCopy (e->origin, e->currentorigin);
		VectorCopy (e->angles, e->previousangles);
		VectorCopy (e->angles, e->currentangles);
		e->lerpflags -= LERP_RESETMOVE;
	}
	else if (!VectorCompare (e->origin, e->currentorigin) || !VectorCompare (e->angles, e->currentangles)) // origin/angles changed, start new lerp
	{
		e->movelerpstart = cl.time;
		VectorCopy (e->currentorigin, e->previousorigin);
		VectorCopy (e->origin,  e->currentorigin);
		VectorCopy (e->currentangles, e->previousangles);
		VectorCopy (e->angles,  e->currentangles);
	}

	//set up values
	if (r_lerpmove.value && e != &cl.viewent && e->lerpflags & LERP_MOVESTEP)
	{
		float s = (cls.demoplayback && cls.demospeed < 0.f) ? -1.f : 1.f; // woods (iw) #democontrols
		if (e->lerpflags & LERP_FINISH)
			blend = CLAMP (0.0f, (float)(cl.time - e->movelerpstart) / (e->lerpfinish - e->movelerpstart), 1.0f);
		else
			blend = CLAMP (0.0f, (float)(cl.time - e->movelerpstart) / 0.1f * s, 1.0f); // woods (iw) #democontrols

		//translation
		VectorSubtract (e->currentorigin, e->previousorigin, d);
		lerpdata->origin[0] = e->previousorigin[0] + d[0] * blend;
		lerpdata->origin[1] = e->previousorigin[1] + d[1] * blend;
		lerpdata->origin[2] = e->previousorigin[2] + d[2] * blend;

		//rotation
		VectorSubtract (e->currentangles, e->previousangles, d);
		for (i = 0; i < 3; i++)
		{
			if (d[i] > 180)  d[i] -= 360;
			if (d[i] < -180) d[i] += 360;
		}
		lerpdata->angles[0] = e->previousangles[0] + d[0] * blend;
		lerpdata->angles[1] = e->previousangles[1] + d[1] * blend;
		lerpdata->angles[2] = e->previousangles[2] + d[2] * blend;
	}
	else //don't lerp
	{
		VectorCopy (e->origin, lerpdata->origin);
		VectorCopy (e->angles, lerpdata->angles);
	}

	if (e->model && CL_ApplyModelRotation(e, lerpdata->angles, host_frametime)) // woods #clmrotate
	{
		e->effects &= ~EF_ROTATE; // EF_ROTATE already cleared server-side, but if mapper forgot
	}

	{
		vec3_t off;
		if (Chase_GetPlayerModelAngleOffset (e, off))
		{
			lerpdata->angles[PITCH] = anglemod (lerpdata->angles[PITCH] + off[PITCH]);
			lerpdata->angles[YAW]   = anglemod (lerpdata->angles[YAW]   + off[YAW]);
			lerpdata->angles[ROLL]  = anglemod (lerpdata->angles[ROLL]  + off[ROLL]);
		}
	}
}

static void R_AddEntityDlights (const vec3_t origin, vec3_t color)
{
	int i;

	for (i = 0; i < MAX_DLIGHTS; i++)
	{
		const dlight_t *light = &cl_dlights[i];
		float scale, add;
		vec3_t delta;

		if (light->die < cl.time && !(light->spawn > cl.mtime[0] && cls.demoplayback))
			continue;
		scale = R_DlightStyleScale(light);
		if (scale <= 0.0f)
			continue;
		VectorSubtract(origin, light->origin, delta);
		if (light->map_intensity > 0)
		{
			add = R_MapDlightFalloff(light, delta, VectorLength(delta)) * (256.f * 0.5f) * scale;
			if (add > 0 && (!cl.worldmodel || !SV_HullLineClear(&cl.worldmodel->hulls[0], light->origin, origin)))
				continue;
		}
		else
			add = (light->radius - VectorLength(delta)) * scale;
		if (add > 0.0f)
			VectorMA(color, add, light->color, color);
	}
}

static qboolean R_EntityLightOverride (const entity_t *e, vec3_t color)
{
	int mode = e->netstate.drawflags & MLS_MASK;

	if (mode == MLS_ABSLIGHT)
		color[0] = color[1] = color[2] = e->netstate.abslight;
	else if (mode > 0 && mode < MLS_ADDLIGHT)
		color[0] = color[1] = color[2] = R_LightstyleValue(24 + mode) * (255.0f / 256);
	else
		return false;
	return true;
}

void R_GetEntityLightColor (entity_t *e, vec3_t color)
{
	vec3_t savedcolor, savedspot;

	if (e->effects & EF_FULLBRIGHT)
	{
		color[0] = color[1] = color[2] = 1;
		return;
	}
	if (!R_EntityLightOverride(e, color))
	{
		VectorCopy(lightcolor, savedcolor);
		VectorCopy(lightspot, savedspot);
		if (e->model->type == mod_alias)
			R_LightPointCachedAlias(e, e->origin, e->model->maxs[2] * 0.5f);
		else
			R_LightPoint(e->origin);
		VectorCopy(lightcolor, color);
		VectorCopy(savedcolor, lightcolor);
		VectorCopy(savedspot, lightspot);
		R_AddEntityDlights(e->origin, color);
		if ((e->netstate.drawflags & MLS_MASK) == MLS_ADDLIGHT)
		{
			color[0] += e->netstate.abslight;
			color[1] += e->netstate.abslight;
			color[2] += e->netstate.abslight;
		}
	}
	VectorScale(color, 1.0f / 255, color);
}

/*
=================
R_AliasRestoreBlend

The fixed-function fallbacks add fullbright and overbright passes with their own
blending. Put back the entity's blend state afterwards so later surfaces of a
translucent or additive model still blend.
=================
*/
static void R_AliasRestoreBlend (qboolean blended, const entity_t *e)
{
	glBlendFunc (GL_SRC_ALPHA, (e->effects & EF_ADDITIVE) ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
	if (blended)
		glEnable (GL_BLEND);
	else
		glDisable (GL_BLEND);
}

/*
=================
R_SetupAliasLighting -- johnfitz -- broken out from R_DrawAliasModel and rewritten
=================
*/
void R_SetupAliasLighting (entity_t	*e)
{
	float		add;
	int		quantizedangle;
	float		radiansangle;
	float		*origin;
	qboolean	use_world_light;

	// woods #damage -- tb: parsed where it is used, not here. This runs for every
	// visible entity every frame, but the result only ever reaches the view
	// model, so on a busy ad_tears view it was ~330 string parses a frame thrown
	// away.

	if (e->effects & EF_FULLBRIGHT)
	{
		lightcolor[0] = lightcolor[1] = lightcolor[2] = 200.0f;
		shadevector[0] = shadevector[1] = shadevector[2] = 0.0f;
		shadedots = r_avertexnormal_dots[0];
		VectorScale (lightcolor, 1.0f / 200.0f, lightcolor);

		lightcolor[0] *= e->netstate.colormod[0] / 32.0;
		lightcolor[1] *= e->netstate.colormod[1] / 32.0;
		lightcolor[2] *= e->netstate.colormod[2] / 32.0;
		return;
	}

	use_world_light = !R_EntityLightOverride(e, lightcolor);
	if (use_world_light && !r_refdef.drawworld)
		lightcolor[0] = lightcolor[1] = lightcolor[2] = 255;
	else if (use_world_light)
	{
		if (e->eflags & EFLAGS_VIEWMODEL)
		{
			origin = r_refdef.vieworg;
			R_LightPoint (origin);
		}
		else
		{
			origin = e->origin;
            R_LightPointCachedAlias (e, origin, e->model ? e->model->maxs[2] * 0.5f : 0.0f);
		}

		R_AddEntityDlights(origin, lightcolor);
		if ((e->netstate.drawflags & MLS_MASK) == MLS_ADDLIGHT)
		{
			lightcolor[0] += e->netstate.abslight;
			lightcolor[1] += e->netstate.abslight;
			lightcolor[2] += e->netstate.abslight;
		}

		// woods #dedat -- for models on _list:  1 = greyscale: keep brightness, no hue, 2 = white-full: force` neutral shading
		// viewmodel handling: -1 = greyscale for all models except viewmodels, -2 = greyscale for viewmodels, white-full for all other models

		if (r_model_light_desat.value && e->model)
		{
			int desat_val = (int)r_model_light_desat.value;
			qboolean listed = !!(e->model->flags & MOD_DESATLISTED);

			/*  +1 / +2 → only models in list
			 *  -1 / -2 → list OR the view-model                              */
			if ((desat_val > 0 && listed)
				|| (desat_val < 0 && (listed || e == &cl.viewent)))
			{
				int effect_type = 0;

				if (desat_val > 0)                       /* +1 | +2 */
					effect_type = desat_val;
				else if (desat_val == -1 && e != &cl.viewent)
					effect_type = 1;                       /* world greyscale */
				else if (desat_val == -2)
					effect_type = (e == &cl.viewent) ? 1   /* view-model grey */
					: 2;   /* others white   */

				if (effect_type)
		{
					switch (effect_type)
			{
					case 1: {   /* greyscale: drop hue, keep intensity */
						float intensity = (lightcolor[0] + lightcolor[1] + lightcolor[2]) * (1.0f / 3.0f);
						lightcolor[0] = lightcolor[1] = lightcolor[2] = intensity;
						break;
			}
					case 2:      /* white full-bright */
						lightcolor[0] = lightcolor[1] = lightcolor[2] = 255.0f;
						break;
		}
				}
			}
		}

		// minimum light value on gun (24)
		if (e->eflags & EFLAGS_VIEWMODEL)
		{
			add = 72.0f - (lightcolor[0] + lightcolor[1] + lightcolor[2]);
				if (add > 0.0f)
				{
					lightcolor[0] += add / 3.0f;
					lightcolor[1] += add / 3.0f;
					lightcolor[2] += add / 3.0f;
				}
			}

		// minimum light value on players (8)
		if (e > cl.entities && e <= cl.entities + cl.maxclients)
			{
			add = 24.0f - (lightcolor[0] + lightcolor[1] + lightcolor[2]);
				if (add > 0.0f)
				{
					lightcolor[0] += add / 3.0f;
					lightcolor[1] += add / 3.0f;
					lightcolor[2] += add / 3.0f;
				}
			}
		}
	
	// begin woods for hue damage taken #damage

	if ((cl.time <= cl.faceanimtime || M_LivePreview_UseDamageTint()) && cl_damagehue.value)
		if (e == &cl.viewent)
		{
			plcolour_t dhvalue = CL_PLColours_Parse(cl_damagehuecolor.string);
			byte *dhuecolor = CL_PLColours_ToRGB(&dhvalue);
			lightcolor[0] = dhuecolor[0];
			lightcolor[1] = dhuecolor[1];
			lightcolor[2] = dhuecolor[2];
		}

	// end woods for damage taken

	// begin woods add hue to gun model with powerups, simple #powershell value of 1 to 2

	if (!((cl.time <= cl.faceanimtime || M_LivePreview_UseDamageTint()) && cl_damagehue.value))
	{
		if (r_coloredpowerupglow.value && gl_powerupshells.value)
		{
			int powerup_items = cl.items | (M_LivePreview_UsePowerupShells() ? IT_QUAD : 0);

			if (e == &cl.viewent && (powerup_items & (IT_QUAD | IT_INVULNERABILITY)))
			{
			float alpha;
				float t;

			if (gl_powerupshells.value <= 1.0f)
			{
				if (shelltexture)
				{
					// Original behavior for shell effect
						alpha = 0.95f;
				}
				else
				{
						// Treat 0..1 similarly to 1..2 for non-shell
						t = CLAMP(gl_powerupshells.value, 0.0f, 1.0f);
					alpha = t * t * (3.0f - 2.0f * t);
				}
			}
				else
			{
					// Map 1..2 -> 0..1 then ease
					t = CLAMP((gl_powerupshells.value - 1.0f) / (2.0f - 1.0f), 0.0f, 1.0f);
					alpha = t * t * (3.0f - 2.0f * t);
				}

				{
					const float kmax = 5.0f;
					float alpha_knob = CLAMP(0.0f, gl_powerupshells_alpha.value, 1.0f);
					float k = alpha_knob * kmax;
					float a = CLAMP(alpha, 0.0f, 1.0f);
					alpha = 1.0f - powf(1.0f - a, k);
				}

				// Pick a single tint to apply (no triple-blend)
				vec3_t tint = { 0, 0, 0 };
				if ((powerup_items & (IT_QUAD | IT_INVULNERABILITY)) == (IT_QUAD | IT_INVULNERABILITY))
				{
					// both
					tint[0] = 211.0f; tint[1] = 113.0f; tint[2] = 194.0f;
				}
				else if (powerup_items & IT_QUAD)
				{
					// quad
					tint[0] = 50.0f; tint[1] = 50.0f; tint[2] = 121.0f;
				}
				else
				{
					// invulnerability
					tint[0] = 131.0f; tint[1] = 73.0f; tint[2] = 73.0f;
				}

				// Blend toward tint in RGB
				lightcolor[0] = lightcolor[0] * (1.0f - alpha) + tint[0] * alpha;
				lightcolor[1] = lightcolor[1] * (1.0f - alpha) + tint[1] * alpha;
				lightcolor[2] = lightcolor[2] * (1.0f - alpha) + tint[2] * alpha;

				// Saturation push around luma. Reuse k derived from alpha knob (k=alpha*5).
				{
					const float kmax = 5.0f;
					float alpha_knob = CLAMP(0.0f, gl_powerupshells_alpha.value, 1.0f);
					float k = alpha_knob * kmax;
					float Y = 0.299f * lightcolor[0] + 0.587f * lightcolor[1] + 0.114f * lightcolor[2];
					float satmul = 1.0f + (k - 1.0f);

					lightcolor[0] = Y + (lightcolor[0] - Y) * satmul;
					lightcolor[1] = Y + (lightcolor[1] - Y) * satmul;
					lightcolor[2] = Y + (lightcolor[2] - Y) * satmul;

					lightcolor[0] = CLAMP(0.0f, lightcolor[0], 255.0f);
					lightcolor[1] = CLAMP(0.0f, lightcolor[1], 255.0f);
					lightcolor[2] = CLAMP(0.0f, lightcolor[2], 255.0f);
				}
				}
		}
	}

	// end woods add hue to gun model with powerups

	// clamp lighting so it doesn't overbright as much (96)
	if (overbright)
	{
		add = 288.0f / (lightcolor[0] + lightcolor[1] + lightcolor[2]);
		if (add < 1.0f)
			VectorScale(lightcolor, add, lightcolor);
	}

	//hack up the brightness when fullbrights but no overbrights (256)
	if (gl_fullbrights.value && !gl_overbright_models.value)
		if (e->model->flags & MOD_FBRIGHTHACK)
		{
			lightcolor[0] = 256.0f;
			lightcolor[1] = 256.0f;
			lightcolor[2] = 256.0f;
		}

	quantizedangle = ((int)(e->angles[1] * (SHADEDOT_QUANT / 360.0))) & (SHADEDOT_QUANT - 1);

//ericw -- shadevector is passed to the shader to compute shadedots inside the
//shader, see GLAlias_CreateShaders()
	radiansangle = (quantizedangle / 16.0) * 2.0 * 3.14159;
	shadevector[0] = cos(-radiansangle);
	shadevector[1] = sin(-radiansangle);
	shadevector[2] = 1;
	VectorNormalize(shadevector);
//ericw --

	shadedots = r_avertexnormal_dots[quantizedangle];
	VectorScale (lightcolor, 1.0f / 200.0f, lightcolor);

	lightcolor[0] *= e->netstate.colormod[0] / 32.0;
	lightcolor[1] *= e->netstate.colormod[1] / 32.0;
	lightcolor[2] *= e->netstate.colormod[2] / 32.0;
}

//============================================================================
// Portable alias model instancing
//============================================================================

typedef struct
{
	float matrix[16];
	float light[4];
	float shade_blend[4];
} alias_inst_data_t;

typedef struct
{
	entity_t *ent;
	qmodel_t *model;
	lerpdata_t lerp;
	vec3_t scale;
	vec3_t scale_origin;
	struct skintextures_s tex;
	int skin;
} alias_inst_rec_t;

typedef struct
{
	int first;
	int count;
	int recindex;
} alias_inst_run_t;

static alias_inst_rec_t r_alias_inst_recs[MAX_ALIAS_INSTANCES];
static alias_inst_data_t r_alias_inst_data[MAX_ALIAS_INSTANCES];
static int r_alias_inst_order[MAX_ALIAS_INSTANCES];
static int r_alias_inst_draw_order[MAX_ALIAS_INSTANCES];
static alias_inst_run_t r_alias_inst_runs[MAX_ALIAS_INSTANCES];
static GLuint r_alias_inst_vbos[8];
static unsigned int r_alias_inst_ring;
static void R_DrawAliasModelPrepared (entity_t *e, const lerpdata_t *prepared, qboolean depthonly, alphapixels_t requested_pixels);
static void R_DrawAliasXray (entity_t *e, qboolean clear_bit, const GLboolean *batch_mask);
static GLuint R_AliasXrayStencilBit (void);
static entity_t *r_deferred_xrays[MAX_SCOREBOARD];
static int r_num_deferred_xrays;

static qboolean R_AliasInst_SpecialModel (const char *name)
{
	const char *s;

	if (strncmp (name, "progs/", 6))
		return false;
	s = name + 6;
	switch (s[0])
	{
	case 'b':
		return !strcmp (s, "bolt.mdl") || !strcmp (s, "bolt1.mdl") ||
			!strcmp (s, "bolt2.mdl") || !strcmp (s, "bolt3.mdl");
	case 'c':
		return !strcmp (s, "ctfmodel.mdl");
	case 'e':
		return !strcmp (s, "eyes.mdl");
	case 'f':
		return !strcmp (s, "flag.mdl") || !strcmp (s, "flag2.mdl") ||
			!strcmp (s, "flag3.mdl");
	case 'i':
		return !strcmp (s, "invulner.mdl") || !strcmp (s, "invisibl.mdl");
	case 'p':
		return !strcmp (s, "player.mdl");
	case 'q':
		return !strcmp (s, "quaddama.mdl");
	default:
		return false;
	}
}

qboolean R_AliasInst_Eligible (entity_t *e)
{
	qboolean eligible = true;

	if (!gl_alias_instancing.value || !r_alias_inst_glsl.program ||
		!gl_bmodel_instancing_able || r_drawflat_cheatsafe ||
		r_fullbright_cheatsafe || r_lightmap_cheatsafe)
	{
		eligible = false;
	}
	else if (!e || !e->model || e->model->type != mod_alias || e->model->needload)
	{
		eligible = false;
	}
	else if (!e->model->meshvbo || !e->model->meshindexesvbo)
	{
		eligible = false;
	}
	else if (e == &cl.viewent || (e->eflags & EFLAGS_VIEWMODEL))
	{
		eligible = false;
	}
	else if (ENTALPHA_DECODE(e->alpha) != 1.0f || R_AliasModelHasAlphaPixels(e->model))
	{
		eligible = false;
	}
	else if (e->effects & ~(EF_NOSHADOW | EF_FULLBRIGHT | EF_BRIGHTFIELD |
		EF_MUZZLEFLASH | EF_BRIGHTLIGHT | EF_DIMLIGHT | EF_BLUE | EF_RED |
		EF_GREEN | EF_CANDLELIGHT | EF_NOMODELFLAGS))
	{
		eligible = false;
	}
	else if (e->eflags & EFLAGS_COLOURMAPPED)
	{
		eligible = false;
	}
	else if (e->netstate.colormap != 0 || e->netstate.tagentity)
	{
		eligible = false;
	}
	else if (e->netstate.glowmod[0] != 32 || e->netstate.glowmod[1] != 32 ||
		e->netstate.glowmod[2] != 32)
	{
		eligible = false;
	}
	else if (r_outline.value > 0.0f &&
		(!r_alias_outline_collecting || !gl_stencilbits ||
		 r_alias_outline_phase != ALIAS_OUTLINE_PHASE_NORMAL))
	{
		eligible = false;
	}
	else if (R_AliasInst_SpecialModel(e->model->name))
	{
		eligible = false;
	}
	else if (R_GrenadeGlowTimeRemaining(e) >= 0.0f)
	{
		eligible = false; // A fuse tint and halo need this grenade's own draw.
	}

	return eligible;
}

static int R_CompareAliasInstances (const void *lhs, const void *rhs)
{
	const alias_inst_rec_t *a = &r_alias_inst_recs[*(const int *)lhs];
	const alias_inst_rec_t *b = &r_alias_inst_recs[*(const int *)rhs];
#define CMPPTR(field) do { uintptr_t av = (uintptr_t)(a->field); uintptr_t bv = (uintptr_t)(b->field); if (av != bv) return av < bv ? -1 : 1; } while (0)
	CMPPTR(model);
	CMPPTR(tex.base);
	CMPPTR(tex.luma);
#undef CMPPTR
	if (a->skin != b->skin)
		return a->skin < b->skin ? -1 : 1;
	if (a->lerp.pose1 != b->lerp.pose1)
		return a->lerp.pose1 < b->lerp.pose1 ? -1 : 1;
	if (a->lerp.pose2 != b->lerp.pose2)
		return a->lerp.pose2 < b->lerp.pose2 ? -1 : 1;
	return (uintptr_t)a->ent < (uintptr_t)b->ent ? -1 :
		((uintptr_t)a->ent > (uintptr_t)b->ent ? 1 : 0);
}

static qboolean R_AliasInst_SameBatch (const alias_inst_rec_t *a,
	const alias_inst_rec_t *b)
{
	return a->model == b->model && a->tex.base == b->tex.base &&
		a->tex.luma == b->tex.luma && a->skin == b->skin &&
		a->lerp.pose1 == b->lerp.pose1 && a->lerp.pose2 == b->lerp.pose2;
}

static void R_AliasInst_BuildMatrix (const alias_inst_rec_t *rec, float *m)
{
	vec3_t forward, right, up, angle;
	float sx = rec->scale[0], sy = rec->scale[1], sz = rec->scale[2];
	float ox = rec->scale_origin[0], oy = rec->scale_origin[1], oz = rec->scale_origin[2];

	if (rec->ent && rec->ent->netstate.scale != ENTSCALE_DEFAULT && rec->ent->model)
	{
		float sf = ENTSCALE_DECODE(rec->ent->netstate.scale);
		float zofs = 0.0f;

		switch ((rec->ent->netstate.drawflags >> 5) & 3)
		{
		case 0:
			zofs = (rec->ent->model->mins[2] + rec->ent->model->maxs[2]) * 0.5f * (1.0f - sf);
			break;
		case 1:
			zofs = rec->ent->model->mins[2] * (1.0f - sf);
			break;
		case 2:
			zofs = rec->ent->model->maxs[2] * (1.0f - sf);
			break;
		default:
			break;
		}
		sx *= sf; sy *= sf; sz *= sf;
		ox *= sf; oy *= sf; oz = oz * sf + zofs;
	}

	if (rec->ent && (rec->ent->csqc_renderflags & CSQC_RENDER_AXIS))
	{
		VectorCopy (rec->ent->csqc_axis[0], forward);
		right[0] = -rec->ent->csqc_axis[1][0];
		right[1] = -rec->ent->csqc_axis[1][1];
		right[2] = -rec->ent->csqc_axis[1][2];
		VectorCopy (rec->ent->csqc_axis[2], up);
	}
	else
	{
		VectorCopy (rec->lerp.angles, angle);
		angle[PITCH] = -angle[PITCH];
		AngleVectors (angle, forward, right, up);
	}

	m[0] = forward[0] * sx;
	m[1] = forward[1] * sx;
	m[2] = forward[2] * sx;
	m[3] = 0.0f;
	m[4] = -right[0] * sy;
	m[5] = -right[1] * sy;
	m[6] = -right[2] * sy;
	m[7] = 0.0f;
	m[8] = up[0] * sz;
	m[9] = up[1] * sz;
	m[10] = up[2] * sz;
	m[11] = 0.0f;
	m[12] = rec->lerp.origin[0] + ox * forward[0] -
		oy * right[0] + oz * up[0];
	m[13] = rec->lerp.origin[1] + ox * forward[1] -
		oy * right[1] + oz * up[1];
	m[14] = rec->lerp.origin[2] + ox * forward[2] -
		oy * right[2] + oz * up[2];
	m[15] = 1.0f;
}

enum
{
	ALIAS_INST_PREP_FALLBACK,
	ALIAS_INST_PREP_CULLED,
	ALIAS_INST_PREP_OK
};

static int R_AliasInst_Prepare (entity_t *e, alias_inst_rec_t *rec)
{
	aliashdr_t *hdr = (aliashdr_t *)Mod_Extradata (e->model);
	int anim = (int)(cl.time * 10) & 3;
	int skin;

	// The outline helper must only collect here: a full queue would otherwise
	// make it draw immediately without this instance's model matrix bound.
	if (r_outline.value > 0.0f &&
		r_num_deferred_alias_outlines >= countof(r_deferred_alias_outlines))
		return ALIAS_INST_PREP_FALLBACK;

	if (!hdr || hdr->poseverttype != PV_QUAKE1 || hdr->nextsurface ||
		hdr->numbones || hdr->numindexes <= 0 || hdr->numverts_vbo <= 0)
	{
		return ALIAS_INST_PREP_FALLBACK;
	}

	memset (rec, 0, sizeof(*rec));
	rec->ent = e;
	rec->model = e->model;
	VectorCopy (hdr->scale, rec->scale);
	VectorCopy (hdr->scale_origin, rec->scale_origin);
	R_SetupAliasFrame (hdr, e, &rec->lerp);
	R_SetupEntityTransform (e, &rec->lerp);
	if (R_CullModelForEntityTransform(e, rec->lerp.origin, rec->lerp.angles))
		return ALIAS_INST_PREP_CULLED;
	if (rec->lerp.pose1 < 0 || rec->lerp.pose2 < 0 ||
		rec->lerp.pose1 >= hdr->nummorphposes || rec->lerp.pose2 >= hdr->nummorphposes)
		return ALIAS_INST_PREP_FALLBACK;

	skin = e->skinnum;
	if (skin < 0 || skin >= hdr->numskins)
		skin = 0;
	rec->skin = skin;
	if (hdr->numskins <= 0)
		rec->tex.base = rec->tex.luma = rec->tex.lower = rec->tex.upper = NULL;
	else
		rec->tex = hdr->textures[skin][anim];
	if (!gl_fullbrights.value)
		rec->tex.luma = NULL;
	if (rec->tex.lower || rec->tex.upper)
	{
		return ALIAS_INST_PREP_FALLBACK;
	}

	if (r_outline.value > 0.0f)
	{
		// Queue directly for deferred replay (which handles width/minpixels/bounds-fade)
		// when collecting normal-phase stencil outlines; otherwise fall back to the
		// full outline path (which also checks gl_stencilbits / phase / width).
		if (r_alias_outline_collecting && gl_stencilbits &&
			r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL &&
			!(e->model->flags & MOD_NOOUTLINE) &&
			!(r_teleport_view && r_telestyle_detail.value < 2) &&
			!(e->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_MIRRORED)) &&
			(size_t)r_num_deferred_alias_outlines + 64u < countof(r_deferred_alias_outlines))
		{
			R_QueueDeferredAliasOutline (e, true);
		}
		else
		{
			entalpha = 1.0f;
			R_DrawAliasModelOutline(&r_alias_glsl[ALIAS_GLSL_BASIC], hdr, &rec->lerp, e);
		}
	}

	return ALIAS_INST_PREP_OK;
}

typedef struct
{
	const qmodel_t	*model;
	const aliashdr_t *hdr;
	int				pose1;
	int				pose2;
	qboolean		use_base_instance;
} alias_inst_bind_state_t;

static alias_inst_bind_state_t r_alias_inst_bind;

// Enable all vertex attribute arrays and constant instance divisors once per pass.
static void R_AliasInst_BeginAttribs (void)
{
	int attrib;

	memset (&r_alias_inst_bind, 0, sizeof(r_alias_inst_bind));
	r_alias_inst_bind.pose1 = -1;
	r_alias_inst_bind.pose2 = -1;
	r_alias_inst_bind.use_base_instance = (GL_DrawElementsInstancedBaseInstanceFunc != NULL);

	GL_DisableMultitexture ();
	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2NormalAttrIndex);
	if (r_alias_inst_bind.use_base_instance)
	{
		GL_BindBuffer (GL_ARRAY_BUFFER, r_alias_inst_vbos[(r_alias_inst_ring - 1) % countof(r_alias_inst_vbos)]);
		for (attrib = aliasInstMat0AttrIndex; attrib <= aliasInstMat3AttrIndex; ++attrib)
		{
			GL_EnableVertexAttribArrayFunc (attrib);
			GL_VertexAttribDivisorFunc (attrib, 1);
			GL_VertexAttribPointerFunc (attrib, 4, GL_FLOAT, GL_FALSE,
				sizeof(alias_inst_data_t),
				(void *)((size_t)(attrib - aliasInstMat0AttrIndex) * 4 * sizeof(float)));
		}
		GL_EnableVertexAttribArrayFunc (aliasInstLightAttrIndex);
		GL_VertexAttribDivisorFunc (aliasInstLightAttrIndex, 1);
		GL_VertexAttribPointerFunc (aliasInstLightAttrIndex, 4, GL_FLOAT, GL_FALSE,
			sizeof(alias_inst_data_t), (void *)offsetof(alias_inst_data_t, light));
		GL_EnableVertexAttribArrayFunc (aliasInstShadeBlendAttrIndex);
		GL_VertexAttribDivisorFunc (aliasInstShadeBlendAttrIndex, 1);
		GL_VertexAttribPointerFunc (aliasInstShadeBlendAttrIndex, 4, GL_FLOAT, GL_FALSE,
			sizeof(alias_inst_data_t), (void *)offsetof(alias_inst_data_t, shade_blend));
	}
	else
	{
		for (attrib = aliasInstMat0AttrIndex; attrib <= aliasInstShadeBlendAttrIndex; ++attrib)
		{
			GL_EnableVertexAttribArrayFunc (attrib);
			GL_VertexAttribDivisorFunc (attrib, 1);
		}
	}
}

// Bind one run's mesh poses plus its slice of the most recently uploaded
// instance buffer. Shared by the instanced fill and the instanced shadow pass.
static void R_AliasInst_BindAttribs (qmodel_t *model, aliashdr_t *hdr,
	const lerpdata_t *lerp, int first, GLuint *last_ebo)
{
	if (r_alias_inst_bind.model != model || r_alias_inst_bind.hdr != hdr ||
		r_alias_inst_bind.pose1 != lerp->pose1 || r_alias_inst_bind.pose2 != lerp->pose2)
	{
		qboolean same_mesh = (r_alias_inst_bind.model == model && r_alias_inst_bind.hdr == hdr);

		GL_BindBuffer (GL_ARRAY_BUFFER, model->meshvbo);
		if (!last_ebo || *last_ebo != model->meshindexesvbo)
		{
			GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, model->meshindexesvbo);
			if (last_ebo)
				*last_ebo = model->meshindexesvbo;
		}
		if (!same_mesh)
		{
			GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, 0,
				GL_AliasVertexOffset (model, hdr->vbostofs));
		}
		if (!same_mesh || r_alias_inst_bind.pose1 != lerp->pose1)
		{
			GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE,
				sizeof(meshxyz_mdl_t), GLARB_GetXYZOffset_MDL(model, hdr, lerp->pose1));
			GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 4, GL_BYTE, GL_TRUE,
				sizeof(meshxyz_mdl_t), GLARB_GetNormalOffset_MDL(model, hdr, lerp->pose1));
		}
		if (!same_mesh || r_alias_inst_bind.pose2 != lerp->pose2)
		{
			GL_VertexAttribPointerFunc (pose2VertexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE,
				sizeof(meshxyz_mdl_t), GLARB_GetXYZOffset_MDL(model, hdr, lerp->pose2));
			GL_VertexAttribPointerFunc (pose2NormalAttrIndex, 4, GL_BYTE, GL_TRUE,
				sizeof(meshxyz_mdl_t), GLARB_GetNormalOffset_MDL(model, hdr, lerp->pose2));
		}
		r_alias_inst_bind.model = model;
		r_alias_inst_bind.hdr = hdr;
		r_alias_inst_bind.pose1 = lerp->pose1;
		r_alias_inst_bind.pose2 = lerp->pose2;
	}

	if (!r_alias_inst_bind.use_base_instance)
	{
		size_t base = (size_t)first * sizeof(alias_inst_data_t);
		int attrib;

		GL_BindBuffer (GL_ARRAY_BUFFER, r_alias_inst_vbos[(r_alias_inst_ring - 1) % countof(r_alias_inst_vbos)]);
		for (attrib = aliasInstMat0AttrIndex; attrib <= aliasInstMat3AttrIndex; ++attrib)
		{
			GL_VertexAttribPointerFunc (attrib, 4, GL_FLOAT, GL_FALSE,
				sizeof(alias_inst_data_t), (void *)(base +
				(size_t)(attrib - aliasInstMat0AttrIndex) * 4 * sizeof(float)));
		}
		GL_VertexAttribPointerFunc (aliasInstLightAttrIndex, 4, GL_FLOAT, GL_FALSE,
			sizeof(alias_inst_data_t), (void *)(base + offsetof(alias_inst_data_t, light)));
		GL_VertexAttribPointerFunc (aliasInstShadeBlendAttrIndex, 4, GL_FLOAT, GL_FALSE,
			sizeof(alias_inst_data_t), (void *)(base + offsetof(alias_inst_data_t, shade_blend)));
	}
}

static FUNC_ALWAYSINLINE void R_AliasInst_DrawElements (GLsizei numindexes, const void *ofs, GLsizei count, int first)
{
	if (r_alias_inst_bind.use_base_instance)
		GL_DrawElementsInstancedBaseInstanceFunc (GL_TRIANGLES, numindexes, GL_UNSIGNED_SHORT, ofs, count, (GLuint)first);
	else
		GL_DrawElementsInstancedFunc (GL_TRIANGLES, numindexes, GL_UNSIGNED_SHORT, ofs, count);
}

// Upload ndata instance records into the next ring buffer; 0 if unavailable.
static GLuint R_AliasInst_Upload (int ndata)
{
	GLuint uploadvbo;
	GLsizeiptr bytes;

	if (!r_alias_inst_vbos[0])
		GL_GenBuffersFunc (countof(r_alias_inst_vbos), r_alias_inst_vbos);
	uploadvbo = r_alias_inst_vbos[r_alias_inst_ring % countof(r_alias_inst_vbos)];
	r_alias_inst_ring++;
	if (!uploadvbo)
		return 0;

	bytes = (GLsizeiptr)((size_t)ndata * sizeof(alias_inst_data_t));
	GL_BindBuffer (GL_ARRAY_BUFFER, uploadvbo);
	// Single-shot glBufferData orphans the ring slot without hitting macOS
	// OpenGLMT's synchronous large-command stall on glBufferSubData.
	GL_BufferDataFunc (GL_ARRAY_BUFFER, bytes, r_alias_inst_data, GL_STREAM_DRAW);
	return uploadvbo;
}

// Undo the instance divisors/arrays and program the instanced passes leave bound.
static void R_AliasInst_Unbind (void)
{
	int i;

	for (i = aliasInstMat0AttrIndex; i <= aliasInstShadeBlendAttrIndex; ++i)
		GL_VertexAttribDivisorFunc (i, 0);
	for (i = pose1VertexAttrIndex; i <= aliasInstShadeBlendAttrIndex; ++i)
		GL_DisableVertexAttribArrayFunc (i);
	GL_UseProgramFunc (0);
	GL_SelectTexture (GL_TEXTURE0);
	GL_BindBuffer (GL_ARRAY_BUFFER, 0);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, 0);
}

static void R_AliasInst_DrawRun (const alias_inst_rec_t *rec, int first,
	int count, GLuint *last_ebo, int *last_use_fb, int *last_use_at, int *last_glow_alpha)
{
	const aliasglsl_t *glsl = &r_alias_inst_glsl;
	aliashdr_t *hdr = (aliashdr_t *)Mod_Extradata (rec->model);
	int use_fb, use_at, glow_alpha;

	if (!hdr)
		return;

	currententity = rec->ent;
	R_AliasInst_BindAttribs (rec->model, hdr, &rec->lerp, first, last_ebo);

	GL_SelectTexture (GL_TEXTURE0);
	GL_Bind (rec->tex.base);
	use_fb = rec->tex.luma ? 1 : 0;
	if (use_fb)
	{
		GL_SelectTexture (GL_TEXTURE1);
		GL_Bind (rec->tex.luma);
		GL_SelectTexture (GL_TEXTURE0);
	}

	if (*last_use_fb != use_fb)
	{
		GL_Uniform1iFunc (glsl->useFullbrightTexLoc, use_fb);
		*last_use_fb = use_fb;
	}
	glow_alpha = (use_fb && R_AliasUseGlowAlpha (hdr, rec->tex.luma)) ? 1 : 0;
	if (*last_glow_alpha != glow_alpha)
	{
		GLfloat tints[3][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}, {1, 1, 1, (GLfloat)glow_alpha}};
		GL_Uniform4fvFunc (glsl->colorTintLoc, 3, tints[0]);
		*last_glow_alpha = glow_alpha;
	}
	use_at = (rec->model->flags & MF_HOLEY) ? 1 : 0;
	if (*last_use_at != use_at)
	{
		GL_Uniform1iFunc (glsl->useAlphaTestLoc, use_at);
		*last_use_at = use_at;
	}

	R_AliasInst_DrawElements (hdr->numindexes,
		rec->model->meshindexesvboptr + hdr->eboofs, count, first);
	rs_aliaspolys += hdr->numtris * count;
	rs_aliaspasses += hdr->numtris * count;
}

void R_DrawAliasModelsInstanced (entity_t **ents, int count)
{
	static const GLfloat fulltints[3][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}, {1, 1, 1, 0}};
	entity_t *saved = currententity;
	int i, nrec = 0, ndata = 0, nruns = 0;
	GLuint uploadvbo, last_ebo = 0;
	int last_use_fb = -1, last_use_at = -1, last_glow_alpha = 0;

	if (!ents || count <= 0)
		return;
	if (count > MAX_ALIAS_INSTANCES)
		count = MAX_ALIAS_INSTANCES;

	for (i = 0; i < count; ++i)
	{
		int result;

		currententity = ents[i];
		result = R_AliasInst_Prepare(ents[i], &r_alias_inst_recs[nrec]);
		if (result == ALIAS_INST_PREP_CULLED)
		{
			continue;
		}
		if (result == ALIAS_INST_PREP_FALLBACK)
		{
			R_DrawAliasModel(ents[i]);
			continue;
		}
		r_alias_inst_order[nrec] = nrec;
		nrec++;
	}

#define R_ALIAS_INST_LT(a, b) (R_CompareAliasInstances (&(a), &(b)) < 0)
	Q_QSORT_ARRAY (int, r_alias_inst_order, nrec, R_ALIAS_INST_LT);
#undef R_ALIAS_INST_LT
	for (i = 0; i < nrec; )
	{
		int j, k;
		alias_inst_rec_t *first = &r_alias_inst_recs[r_alias_inst_order[i]];
		alias_inst_run_t *run;

		for (j = i + 1; j < nrec; ++j)
			if (!R_AliasInst_SameBatch(first,
				&r_alias_inst_recs[r_alias_inst_order[j]]))
				break;

		// Runs of one stay instanced too: inside the shared upload and
		// program bind they cost a few attrib pointers and one draw, far
		// less than the per-entity GLSL path's matrix/uniform/attrib churn.
		{
			run = &r_alias_inst_runs[nruns++];
			run->first = ndata;
			run->count = j - i;
			run->recindex = r_alias_inst_order[i];
			for (k = i; k < j; ++k)
			{
				int recindex = r_alias_inst_order[k];
				alias_inst_rec_t *rec = &r_alias_inst_recs[recindex];
				alias_inst_data_t *data = &r_alias_inst_data[ndata];

				currententity = rec->ent;
				if (rec->ent->effects & EF_FULLBRIGHT)
				{
					float scale = gl_overbright_models.value ? 0.5f : 1.0f;
					overbright = false;
					R_SetupAliasLighting (rec->ent);
					R_AliasInst_BuildMatrix (rec, data->matrix);
					data->light[0] = lightcolor[0] * scale;
					data->light[1] = lightcolor[1] * scale;
					data->light[2] = lightcolor[2] * scale;
					data->light[3] = 1.0f;
					data->shade_blend[0] = 0.0f;
					data->shade_blend[1] = 0.0f;
					data->shade_blend[2] = 0.0f;
				}
				else
				{
					overbright = gl_overbright_models.value;
					R_SetupAliasLighting (rec->ent);
					R_AliasInst_BuildMatrix (rec, data->matrix);
					data->light[0] = lightcolor[0];
					data->light[1] = lightcolor[1];
					data->light[2] = lightcolor[2];
					data->light[3] = 1.0f;
					data->shade_blend[0] = shadevector[0];
					data->shade_blend[1] = shadevector[1];
					data->shade_blend[2] = shadevector[2];
				}
				data->shade_blend[3] = rec->lerp.pose1 == rec->lerp.pose2 ?
					0.0f : rec->lerp.blend;
				r_alias_inst_draw_order[ndata++] = recindex;
			}
		}
		i = j;
	}

	if (!ndata)
	{
		currententity = saved;
		return;
	}
	uploadvbo = R_AliasInst_Upload (ndata);
	if (!uploadvbo)
	{
		for (i = 0; i < ndata; ++i)
		{
			alias_inst_rec_t *rec = &r_alias_inst_recs[r_alias_inst_draw_order[i]];
			R_DrawAliasModelPrepared(rec->ent, &rec->lerp, false, ALPHAPIXELS_ALL);
		}
		currententity = saved;
		return;
	}

	GL_UseProgramFunc (r_alias_inst_glsl.program);
	R_AliasInst_BeginAttribs ();
	GL_Uniform1fFunc (r_alias_inst_glsl.useOverbrightLoc, gl_overbright_models.value ? 1.0f : 0.0f);
	GL_Uniform4fvFunc (r_alias_inst_glsl.colorTintLoc, countof(fulltints), fulltints[0]);
	GL_Uniform1iFunc (r_alias_inst_glsl.fogModeLoc, Fog_GetMode());

	glDepthMask (GL_TRUE);
	glDisable (GL_BLEND);
	glDisable (GL_ALPHA_TEST);
	if (gl_smoothmodels.value && !r_drawflat_cheatsafe)
		glShadeModel (GL_SMOOTH);
	for (i = 0; i < nruns; ++i)
		R_AliasInst_DrawRun (&r_alias_inst_recs[r_alias_inst_runs[i].recindex],
			r_alias_inst_runs[i].first, r_alias_inst_runs[i].count,
			&last_ebo, &last_use_fb, &last_use_at, &last_glow_alpha);
	glShadeModel (GL_FLAT);

	R_AliasInst_Unbind ();
	glColor3f (1, 1, 1);
	currententity = saved;
}

void R_DeleteAliasModelInstancingBuffers (void)
{
	if (r_alias_inst_vbos[0] && GL_DeleteBuffersFunc)
		GL_DeleteBuffersFunc (countof(r_alias_inst_vbos), r_alias_inst_vbos);
	memset (r_alias_inst_vbos, 0, sizeof(r_alias_inst_vbos));
	r_alias_inst_ring = 0;
	GL_ClearBufferBindings ();
}

/*
=================
R_ApplyAliasModelScale

Map a model's mesh space into entity space, after R_RotateForEntity.
=================
*/
static void R_ApplyAliasModelScale (const qmodel_t *clmodel, const aliashdr_t *paliashdr, float fovscale)
{
	// woods added doubleeyes (MH)

	if (!strcmp(clmodel->name, "progs/eyes.mdl") /*&& gl_doubleeyes.value*/)
	{	// gl_doubleeyes fix by mh Tue Sep 25, 2012 5:00 pm 
	// scaling factor - gl_doubleeyes 0 = unscaled, gl_doubleeyes 1 = 2x
		float sc = 1 + 1.0f;

		// offsets for eyes.mdl derived by taking the scaled midpoint of all verts in the mdl
		// you may wish to calculate these at load time rather than hard-code them in the engine
		float ofs[3] = { -0.13172054 * 1, -0.078105450 * 1, 25.347622 * 1 };

		// matrix for scaling and positioning the eyes
		float eyematrix[16] = { sc, 0, 0, 0, 0, sc, 0, 0, 0, 0, sc, 0, -ofs[0], -ofs[1], -ofs[2], 1 };

		// and fix things up
		glMultMatrixf(eyematrix);

		glTranslatef(paliashdr->scale_origin[0] * fovscale, paliashdr->scale_origin[1], paliashdr->scale_origin[2]); // woods
		glScalef(paliashdr->scale[0] * fovscale, paliashdr->scale[1], paliashdr->scale[2]);
	}
	else
	{
		glTranslatef(paliashdr->scale_origin[0] * fovscale, paliashdr->scale_origin[1], paliashdr->scale_origin[2]); // woods
		glScalef(paliashdr->scale[0] * fovscale, paliashdr->scale[1], paliashdr->scale[2]);
	}

	// end double eyes / woods
}

/*
=================
R_DrawAliasAlphaLuma

Fixed-function glow for models whose skin or glow texture carries alpha.
Scales glow by entalpha, optional glow alpha, and (for non-solid passes) the
base skin's alpha via texture combiners, matching the GLSL shader.
=================
*/
static void R_DrawAliasAlphaLuma (aliashdr_t *paliashdr, lerpdata_t lerpdata, gltexture_t *base,
	gltexture_t *luma, alphapixels_t alphapixels, qboolean use_base_alpha, qboolean use_glow_alpha,
	float alpha, GLenum restore_depth_func)
{
	qboolean scale_by_base = (alphapixels == ALPHAPIXELS_BLEND) ||
		(alphapixels == ALPHAPIXELS_ALL && use_base_alpha);

	if (scale_by_base && !(gl_mtexable && gl_texture_env_combine))
	{
		if (alphapixels == ALPHAPIXELS_BLEND)
			return;
		scale_by_base = false;
	}

	shading = false;
	glColor4f (alpha, alpha, alpha, 1.0f);
	glDisable (GL_ALPHA_TEST);
	glEnable (GL_BLEND);
	glBlendFunc (scale_by_base || use_glow_alpha ? GL_SRC_ALPHA : GL_ONE, GL_ONE);
	glDepthMask (GL_FALSE);
	if (alphapixels == ALPHAPIXELS_SOLID)
		glDepthFunc (GL_EQUAL);
	else if (alphapixels == ALPHAPIXELS_BLEND)
		glDepthFunc (GL_LESS);

	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	if (scale_by_base)
	{
		GL_Bind (base);
		GL_EnableMultitexture (); // selects TEXTURE1
		GL_Bind (luma);
		glTexEnvi (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
		glTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_MODULATE);
		glTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_TEXTURE);
		glTexEnvi (GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_PRIMARY_COLOR_EXT);
		glTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_ALPHA_EXT, use_glow_alpha ? GL_MODULATE : GL_REPLACE);
		glTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_EXT, use_glow_alpha ? GL_TEXTURE : GL_PREVIOUS_EXT);
		glTexEnvi (GL_TEXTURE_ENV, GL_SOURCE1_ALPHA_EXT, GL_PREVIOUS_EXT);
	}
	else
		GL_Bind (luma);

	Fog_StartAdditive ();
	GL_DrawAliasFrame (paliashdr, lerpdata);
	Fog_StopAdditive ();

	if (scale_by_base)
	{
		glTexEnvi (GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_PREVIOUS_EXT);
		glTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_MODULATE);
		glTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_ALPHA_EXT, GL_MODULATE);
		glTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_ALPHA_EXT, GL_TEXTURE);
		glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		GL_DisableMultitexture (); // selects TEXTURE0
	}
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glDepthFunc (restore_depth_func);
}

/*
=================
R_DrawAliasModel -- johnfitz -- almost completely rewritten
=================
*/
static void R_DrawAliasModelPrepared (entity_t *e, const lerpdata_t *prepared, qboolean depthonly, alphapixels_t requested_pixels)
{
	aliasglsl_t *glsl;
	aliashdr_t	*paliashdr;
	int		anim, skinnum;
	struct skintextures_s tex;
	lerpdata_t	lerpdata;
	qboolean	alphatest = !!(e->model->flags & MF_HOLEY);
	qboolean	surfacefade = false, saved_depth = false;
	qboolean	usealphapixels = R_AliasUseAlphaPixels (e);
	qboolean	alphapixelpass = (requested_pixels == ALPHAPIXELS_BLEND);
	alphapixels_t	modelpixels = ALPHAPIXELS_ALL;
	GLboolean	depthwrite = GL_TRUE;	// depth mask the multipass fallbacks restore
	qboolean	blended = false;		// blend state they restore after extra passes
	int surf;
	float		fovscale = 1.0f;
	qmodel_t* clmodel = e->model;   // woods lightning alpha #lightalpha & doubleeyes

	currententity = e;

	//
	// setup pose/lerp data -- do it first so we don't miss updates due to culling
	//
	paliashdr = (aliashdr_t *)Mod_Extradata (e->model);
	if (prepared)
		lerpdata = *prepared;
	else
	{
		R_SetupAliasFrame (paliashdr, e, &lerpdata);
		R_SetupEntityTransform (e, &lerpdata);
	}

	// Cull before saving world depth: a culled chase model must not leave a
	// depth snapshot pending or draw an unnecessary prepass.
	if (!(e->eflags & EFLAGS_VIEWMODEL) && !prepared &&
		R_CullModelForEntityTransform(e, lerpdata.origin, lerpdata.angles))
		return;

	glsl = GLAlias_SelectShader (paliashdr->poseverttype == PV_IQM && lerpdata.bonestate);

	// woods #routline -- xray. During the opaque pass, wait until every
	// opaque occluder is in the depth buffer (brush entities such as doors are
	// batched after alias models). Outside it (translucent players), or with
	// no stencil bit for the coverage mask, draw now, before this model's own
	// fill. A fully transparent player is hidden on purpose: no xray either.
	if (!depthonly && !alphapixelpass && r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL &&
		!(e->eflags & EFLAGS_VIEWMODEL) && !r_drawflat_cheatsafe &&
		!r_lightmap_cheatsafe && !r_fullbright_cheatsafe &&
		ENTALPHA_DECODE(e->alpha) > 0 &&
		R_IsAliasOutlineXray(e, NULL, NULL, NULL, NULL))
	{
		if (r_alias_outline_collecting && R_AliasXrayStencilBit() &&
			!(e->csqc_renderflags & (CSQC_RENDER_DEPTHHACK | CSQC_RENDER_MIRRORED)))
		{
			if (r_num_deferred_xrays < countof(r_deferred_xrays))
				r_deferred_xrays[r_num_deferred_xrays++] = e;
		}
		else
			R_DrawAliasXray(e, true, NULL);
	}

	// Fade the visible model surface as a whole. Without this prepass, hidden
	// triangles blend through it. Finish every mesh before any color is drawn,
	// so separate MD3/MD5 surfaces occlude one another too. Reuse the prepared
	// animation/transform so both passes have exactly the same depth values.
	if (!depthonly && ((e->eflags & EFLAGS_VIEWMODEL) ||
		(chase_active.value && cl.entities && cl.viewentity > 0 && cl.viewentity < cl.num_entities &&
		 e == &cl.entities[cl.viewentity])) &&
		!(e->effects & EF_ADDITIVE) && !r_drawflat_cheatsafe && !r_lightmap_cheatsafe &&
		r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL &&
		ENTALPHA_DECODE(e->alpha) > 0 && ENTALPHA_DECODE(e->alpha) < 1)
	{
		if (!(e->eflags & EFLAGS_VIEWMODEL))
			saved_depth = R_SaveAliasFadeDepth();
		surfacefade = (e->eflags & EFLAGS_VIEWMODEL) || saved_depth;
		if (surfacefade)
		{
			glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
			glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
			glEnable(GL_DEPTH_TEST);
			glDepthFunc(GL_LESS);
			glDepthMask(GL_TRUE);
			glDisable(GL_BLEND);
			R_DrawAliasModelPrepared(e, &lerpdata, true, ALPHAPIXELS_ALL);
			glPopAttrib();
		}
	}

	if (e->eflags & EFLAGS_VIEWMODEL)
	{
		if (skyroom_drawing || r_powcam_drawing) // woods #powcam
			return;	//no viewmodels inside skyrooms!

		//transform it relative to the view, by rebuilding the modelview matrix without the view position.
		glPushMatrix ();
		glLoadIdentity();
		glRotatef (-90,  1, 0, 0);	    // put Z going up
		glRotatef (90,  0, 0, 1);	    // put Z going up

		glDepthRange (0, 0.3);

		//FIXME: this needs to go. combine with depthrange and explicit viewmodel-only fov into a different projection matrix..
		if (r_refdef.basefov > 90.f && cl_gun_fovscale.value)
			fovscale = 1.0f / tan(DEG2RAD(r_refdef.basefov / 2.0)) / cl_gun_fovscale.value; // woods
	}
	else
	{
		//
		// transform it
		//
		glPushMatrix ();
	}

	R_RotateForEntity (lerpdata.origin, lerpdata.angles, e);

	R_ApplyAliasModelScale (clmodel, paliashdr, fovscale);

	if (!strcmp(clmodel->name, "progs/bolt.mdl") ||
		!strcmp(clmodel->name, "progs/bolt2.mdl") ||
		!strcmp(clmodel->name, "progs/bolt3.mdl"))   // woods for lighting alpha #lightalpha
	{
		float lightning_alpha = R_LightningAlphaForModel(clmodel);
		currententity->alpha = (lightning_alpha <= 0.0f) ? ENTALPHA_ZERO : ENTALPHA_ENCODE(lightning_alpha);
	}
	
	//
	// random stuff
	//
	if (gl_smoothmodels.value && !r_drawflat_cheatsafe)
		glShadeModel (GL_SMOOTH);
	if (gl_affinemodels.value)
		glHint (GL_PERSPECTIVE_CORRECTION_HINT, GL_FASTEST);
	overbright = gl_overbright_models.value;
	shading = true;
	if (e->effects & EF_FULLBRIGHT)
		overbright = false;

	//
	// set up for alpha blending
	//
	if (depthonly || r_drawflat_cheatsafe || r_lightmap_cheatsafe) //no alpha in depth, drawflat or lightmap mode
		entalpha = 1;
	else
		entalpha = ENTALPHA_DECODE(e->alpha);
	if (entalpha == 0)
		goto cleanup;
	if (usealphapixels)
	{
		if (alphapixelpass)
			modelpixels = ALPHAPIXELS_BLEND;
		else if (depthonly || (entalpha == 1 && !(e->effects & EF_ADDITIVE)))
			modelpixels = ALPHAPIXELS_SOLID;
	}
	if (entalpha < 1 || modelpixels == ALPHAPIXELS_BLEND)
	{
		if (!gl_texture_env_combine) overbright = false; //overbright can't be done in a single pass without combiners
		depthwrite = GL_FALSE;
		blended = true;
		glEnable(GL_BLEND);
	}
	else if (alphatest)
		glEnable (GL_ALPHA_TEST);
	if (surfacefade)
		glDepthFunc(usealphapixels ? GL_LEQUAL : GL_EQUAL); // see-through pixels are not in the prepass, so let them pass in front of it
	if (e->effects & EF_ADDITIVE)
	{
		// Additive output is see-through at any alpha: writing depth would
		// hide translucent things drawn after it that sit behind the glow.
		depthwrite = GL_FALSE;
		blended = true;
		glBlendFunc (GL_SRC_ALPHA, GL_ONE);
		glEnable(GL_BLEND);
	}
	if (!depthwrite)
		glDepthMask(GL_FALSE);

	//
	// set up lighting
	//
	{
		vec3_t off;
		float saved_yaw = e->angles[YAW];
		qboolean chase_offset = Chase_GetPlayerModelAngleOffset (e, off);
		if (chase_offset)
			e->angles[YAW] = anglemod (e->angles[YAW] + off[YAW]);
		R_SetupAliasLighting (e);
		if (chase_offset)
			e->angles[YAW] = saved_yaw;
	}

	for(surf=0;;surf++)
	{
		alphapixels_t alphapixels = ALPHAPIXELS_ALL;
		gltexture_t *splitluma = NULL;
		qboolean useglsl = !r_fullbright_cheatsafe && glsl->program != 0 &&
			(paliashdr->numbones <= glsl->maxbones || !lerpdata.bonestate);

		// a previous surface's luma pass turns shading off and leaves an opaque
		// glColor behind; reset so this surface is lit and blended on its own
		// (drawflat keeps its one random colour per model)
		if (!r_drawflat_cheatsafe)
			shading = true;

		//
		// set up textures
		//
		GL_DisableMultitexture();
		anim = (int)(cl.time*10) & 3;
		skinnum = e->skinnum;
		if ((skinnum >= paliashdr->numskins) || (skinnum < 0))
		{
			Con_DPrintf ("R_DrawAliasModel: no such skin # %d for '%s'\n", skinnum, e->model->name);
			// ericw -- display skin 0 for winquake compatibility
			skinnum = 0;
		}
		if (paliashdr->numskins <= 0)
		{
			tex.base = tex.luma = tex.lower = tex.upper = NULL; // NULL will give the checkerboard texture
		}
		else
			tex = paliashdr->textures[skinnum][anim];
		if (!gl_nocolors.value)
		{
			if (e->eflags & EFLAGS_COLOURMAPPED)
			{	//support for dp's self.colormap = 4096 | top*16 | bottom; thing (solves corpses changing colours, can't handle rich colours though)
				if (tex.base && tex.base->source_format == SRC_INDEXED && !tex.upper && !tex.lower)
				{
					struct gltexture_s *t = TexMgr_ColormapTexture(tex.base, CL_PLColours_FromLegacy(e->netstate.colormap&15), CL_PLColours_FromLegacy(e->netstate.colormap>>4));
					if (t)
						tex.base = t;
				}
			}
			else if (cl.scores && e->netstate.colormap>=1&&e->netstate.colormap<=cl.maxclients)
			{	//despite being able to handle _shirt+_pants textures in our glsl, we still prefer to generate per-player textures.
				//1) works with non-glsl.
				//2) preserves the weird non-linear ranges.
				//3) ... and without breaking those ranges on models that are NOT colourmapped (the lower's remapped range is the worst of the non-linear ranges, so would make too many models ugly).
				//so we only use the shirt+pans stuff when using external textures
				//on the plus side, we do use a lookup so we don't break quakerally. csqc also benefits from not needing to worry about edict numbers.
				if (tex.base && tex.base->source_format == SRC_INDEXED && !tex.upper && !tex.lower)
				{
					scoreboard_t* sb = &cl.scores[e->netstate.colormap - 1];
					qboolean have_view_score = cl.viewentity > 0 && cl.viewentity <= cl.maxclients;
					qboolean isSamePants = false;
					qboolean isSelf = false;
					struct gltexture_s* t = NULL; // woods

					// woods force colors #enemycolors

					plcolour_t enemy = CL_PLColours_Parse(gl_enemycolor.string);
					plcolour_t team = CL_PLColours_Parse(gl_teamcolor.string);

					qboolean isTeamColorSet = strcmp(gl_teamcolor.string, "") != 0;
					qboolean isEnemyColorSet = strcmp(gl_enemycolor.string, "") != 0;
					if (have_view_score)
					{
						isSamePants = sb->pants.basic == cl.scores[cl.viewentity - 1].pants.basic;
						isSelf = sb->userinfo == CL_GetSafeViewEntityUserinfo();
					}

					if ((isTeamColorSet || isEnemyColorSet) && !cls.demoplayback && !isSelf && have_view_score && key_dest != key_menu) // woods #enemycolors, do we run it?
					{
						if (isTeamColorSet && !isEnemyColorSet) // team color active, enemy blank
							t = isSamePants ? TexMgr_ColormapTexture(tex.base, team, team) : TexMgr_ColormapTexture(tex.base, sb->pants, sb->shirt);
						else if (!isTeamColorSet && isEnemyColorSet) // enemy color active, team blank
							t = !isSamePants ? TexMgr_ColormapTexture(tex.base, enemy, enemy) : TexMgr_ColormapTexture(tex.base, sb->pants, sb->shirt);
						else if (isTeamColorSet && isEnemyColorSet) // both enemy and team active
							t = !isSamePants ? TexMgr_ColormapTexture(tex.base, enemy, enemy) : TexMgr_ColormapTexture(tex.base, team, team);

						if (isEnemyColorSet && !cl.teamcolor[0]) // ffa, all players are enemies! 
							t = TexMgr_ColormapTexture(tex.base, enemy, enemy);
						else if (!isEnemyColorSet && !cl.teamcolor[0])
							t = TexMgr_ColormapTexture(tex.base, sb->pants, sb->shirt);
					}
					else // default case, no enemy or team colors on
						t = TexMgr_ColormapTexture(tex.base, sb->pants, sb->shirt);

					if (t)
						tex.base = t;
				}
			}
		}
		if (!gl_fullbrights.value)
			tex.luma = NULL;

		qboolean use_base_alpha = usealphapixels && R_AliasTextureHasAlphaPixels (tex.base);
		qboolean use_glow_alpha = R_AliasUseGlowAlpha (paliashdr, tex.luma);

		if (R_AliasTextureHasAlphaPixels (tex.base))
			alphapixels = modelpixels;
		else if (modelpixels == ALPHAPIXELS_BLEND)
			goto nextsurface;	// finished in the opaque pass
		if (alphapixels != ALPHAPIXELS_BLEND)
			rs_aliaspolys += paliashdr->numtris;
		if (modelpixels != ALPHAPIXELS_ALL && !useglsl)
		{
			// Fixed function can only test for a minimum. The solid pixels are
			// already in the depth buffer, so GL_LESS keeps them from blending too.
			if (alphapixels == ALPHAPIXELS_ALL)
				glDisable (GL_ALPHA_TEST);
			else
			{
				glEnable (GL_ALPHA_TEST);
				glAlphaFunc (GL_GREATER, alphapixels == ALPHAPIXELS_SOLID ? ALPHAPIXELS_CUTOFF : 0.0f);
				if (alphapixels == ALPHAPIXELS_BLEND)
					glDepthFunc (GL_LESS);
			}
		}
		// Route fixed-function luma through R_DrawAliasAlphaLuma whenever
		// base/glow alpha or split-pass depth testing must apply.
		if (!useglsl && !depthonly && tex.luma && !r_drawflat_cheatsafe && !r_lightmap_cheatsafe &&
			r_alias_outline_phase == ALIAS_OUTLINE_PHASE_NORMAL &&
			(modelpixels != ALPHAPIXELS_ALL || use_base_alpha || use_glow_alpha))
		{
			splitluma = tex.luma;
			tex.luma = NULL;
		}

		//
		// draw it
		//
		if (depthonly)
		{
			// Match the color path: fullbright debug rendering uses CPU vertices.
			if (useglsl)
				GL_DrawAliasFrame_GLSL(glsl, paliashdr, lerpdata, tex, e, true, false, alphapixels);
			else
			{
				GL_Bind(tex.base);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
				shading = false;
				glColor4f(1, 1, 1, 1);
				GL_DrawAliasFrame(paliashdr, lerpdata);
			}
		}
		else if (r_alias_outline_phase != ALIAS_OUTLINE_PHASE_NORMAL)
		{
			if (glsl->program != 0 && (paliashdr->numbones <= glsl->maxbones || !lerpdata.bonestate))
				GL_DrawAliasFrame_GLSL(glsl, paliashdr, lerpdata, tex, e, false, surfacefade, ALPHAPIXELS_ALL);
		}
		else if (r_drawflat_cheatsafe)
		{
			glDisable (GL_TEXTURE_2D);
			GL_DrawAliasFrame (paliashdr, lerpdata);
			glEnable (GL_TEXTURE_2D);
			srand((int) (cl.time * 1000)); //restore randomness
		}
		else if (r_fullbright_cheatsafe)
		{
			GL_Bind (tex.base);
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
			shading = false;
			glColor4f(1,1,1,entalpha);
			GL_DrawAliasFrame (paliashdr, lerpdata);
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
			if (tex.luma)
			{
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				GL_Bind(tex.luma);
				glEnable(GL_BLEND);
				glBlendFunc (GL_ONE, GL_ONE);
				glDepthMask(GL_FALSE);
				glColor3f(entalpha,entalpha,entalpha);
				Fog_StartAdditive ();
				GL_DrawAliasFrame (paliashdr, lerpdata);
				Fog_StopAdditive ();
				glDepthMask(depthwrite);
				R_AliasRestoreBlend (blended, e);
			}
		}
		else if (r_lightmap_cheatsafe)
		{
			glDisable (GL_TEXTURE_2D);
			shading = false;
			glColor3f(1,1,1);
			GL_DrawAliasFrame (paliashdr, lerpdata);
			glEnable (GL_TEXTURE_2D);
		}
	// call fast path if possible. if the shader compliation failed for some reason,
	// r_alias_program will be 0.
		else if (glsl->program != 0 && (paliashdr->numbones <= glsl->maxbones||!lerpdata.bonestate))
		{
			GL_DrawAliasFrame_GLSL (glsl, paliashdr, lerpdata, tex, e, false, surfacefade, alphapixels);
		}
		else if (e->effects & EF_FULLBRIGHT)
		{
			GL_Bind (tex.base);
			glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
			shading = false;
			glColor4f(lightcolor[0], lightcolor[1], lightcolor[2], entalpha);
			GL_DrawAliasFrame (paliashdr, lerpdata);
			if (tex.luma)
			{
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				GL_Bind(tex.luma);
				glEnable(GL_BLEND);
				glBlendFunc (GL_ONE, GL_ONE);
				glDepthMask(GL_FALSE);
				glColor3f(entalpha,entalpha,entalpha);
				Fog_StartAdditive ();
				GL_DrawAliasFrame (paliashdr, lerpdata);
				Fog_StopAdditive ();
				glDepthMask(depthwrite);
				R_AliasRestoreBlend (blended, e);
			}
		}
		else if (overbright)
		{
			if  (gl_texture_env_combine && gl_mtexable && gl_texture_env_add && tex.luma) //case 1: everything in one pass
			{
				GL_Bind (tex.base);
				glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
				glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_MODULATE);
				glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_TEXTURE);
				glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_PRIMARY_COLOR_EXT);
				glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 2.0f);
				GL_EnableMultitexture(); // selects TEXTURE1
				GL_Bind (tex.luma);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
//				glEnable(GL_BLEND);
				GL_DrawAliasFrame (paliashdr, lerpdata);
//				glDisable(GL_BLEND);
				GL_DisableMultitexture();
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
			}
			else if (gl_texture_env_combine) //case 2: overbright in one pass, then fullbright pass
			{
			// first pass
				GL_Bind(tex.base);
				glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_EXT);
				glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_EXT, GL_MODULATE);
				glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_EXT, GL_TEXTURE);
				glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_EXT, GL_PRIMARY_COLOR_EXT);
				glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 2.0f);
				GL_DrawAliasFrame (paliashdr, lerpdata);
				glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE_EXT, 1.0f);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
			// second pass
				if (tex.luma)
				{
					glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
					GL_Bind(tex.luma);
					glEnable(GL_BLEND);
					glBlendFunc (GL_ONE, GL_ONE);
					glDepthMask(GL_FALSE);
					shading = false;
					glColor3f(entalpha,entalpha,entalpha);
					Fog_StartAdditive ();
					GL_DrawAliasFrame (paliashdr, lerpdata);
					Fog_StopAdditive ();
					glDepthMask(depthwrite);
					R_AliasRestoreBlend (blended, e);
					glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
				}
			}
			else //case 3: overbright in two passes, then fullbright pass
			{
			// first pass
				GL_Bind(tex.base);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				GL_DrawAliasFrame (paliashdr, lerpdata);
			// second pass -- additive with black fog, to double the object colors but not the fog color
				glEnable(GL_BLEND);
				glBlendFunc (GL_ONE, GL_ONE);
				glDepthMask(GL_FALSE);
				Fog_StartAdditive ();
				GL_DrawAliasFrame (paliashdr, lerpdata);
				Fog_StopAdditive ();
				glDepthMask(depthwrite);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
				R_AliasRestoreBlend (blended, e);
			// third pass
				if (tex.luma)
				{
					glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
					GL_Bind(tex.luma);
					glEnable(GL_BLEND);
					glBlendFunc (GL_ONE, GL_ONE);
					glDepthMask(GL_FALSE);
					shading = false;
					glColor3f(entalpha,entalpha,entalpha);
					Fog_StartAdditive ();
					GL_DrawAliasFrame (paliashdr, lerpdata);
					Fog_StopAdditive ();
					glDepthMask(depthwrite);
					R_AliasRestoreBlend (blended, e);
					glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
				}
			}
		}
		else
		{
			if (gl_mtexable && gl_texture_env_add && tex.luma) //case 4: fullbright mask using multitexture
			{
				GL_DisableMultitexture(); // selects TEXTURE0
				GL_Bind (tex.base);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				GL_EnableMultitexture(); // selects TEXTURE1
				GL_Bind (tex.luma);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
				glEnable(GL_BLEND);
				GL_DrawAliasFrame (paliashdr, lerpdata);
				R_AliasRestoreBlend (blended, e);
				GL_DisableMultitexture();
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
			}
			else //case 5: fullbright mask without multitexture
			{
			// first pass
				GL_Bind(tex.base);
				glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
				GL_DrawAliasFrame (paliashdr, lerpdata);
			// second pass
				if (tex.luma)
				{
					GL_Bind(tex.luma);
					glEnable(GL_BLEND);
					glBlendFunc (GL_ONE, GL_ONE);
					glDepthMask(GL_FALSE);
					shading = false;
					glColor3f(entalpha,entalpha,entalpha);
					Fog_StartAdditive ();
					GL_DrawAliasFrame (paliashdr, lerpdata);
					Fog_StopAdditive ();
					glDepthMask(depthwrite);
					R_AliasRestoreBlend (blended, e);
				}
			}
		}
		if (splitluma)
		{
			GLenum restore_depth = surfacefade ? (usealphapixels ? GL_LEQUAL : GL_EQUAL) : GL_LEQUAL;
			R_DrawAliasAlphaLuma (paliashdr, lerpdata, tex.base, splitluma, alphapixels,
				use_base_alpha, use_glow_alpha, entalpha, restore_depth);
			glDepthMask(depthwrite);
			R_AliasRestoreBlend (blended, e);
		}
nextsurface:
		if (!paliashdr->nextsurface)
			break;
		{
			intptr_t ns = paliashdr->nextsurface;
			if (ns < 256 || ns > 64*1024*1024)	// woods #md5crash -- guard against corrupted surface chains
			{
				static qboolean warned = false;
				if (!warned)
				{
					warned = true;
					Con_Warning("R_DrawAliasModel: '%s' bad nextsurface %lld at surf %d (pvt %d, numbones %d, numtris %d) - stopping walk\n",
						e->model->name, (long long)ns, surf, (int)paliashdr->poseverttype, paliashdr->numbones, paliashdr->numtris);
				}
				break;
			}
			paliashdr = (aliashdr_t*)((byte*)paliashdr + ns);
		}
	}

cleanup:
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glHint (GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
	glShadeModel (GL_FLAT);
	glDepthMask(GL_TRUE);
	glDisable(GL_BLEND);
	if (alphatest)
		glDisable (GL_ALPHA_TEST);
	if (modelpixels != ALPHAPIXELS_ALL)
	{
		glDisable (GL_ALPHA_TEST);
		glAlphaFunc (GL_GREATER, 0.666f);
		if (!depthonly)
			glDepthFunc (GL_LEQUAL);
	}
	glColor3f(1,1,1);
	if (e->eflags & EFLAGS_VIEWMODEL)
		glDepthRange (0, 1);
	if (surfacefade || (e->eflags & EFLAGS_VIEWMODEL))
		glDepthFunc(GL_LEQUAL);
	if (saved_depth)
		R_RestoreAliasFadeDepth();
	if (e->effects & EF_ADDITIVE)
		glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glPopMatrix ();
}

void R_DrawAliasModel (entity_t *e)
{
	R_DrawAliasModelPrepared (e, NULL, false, ALPHAPIXELS_ALL);
}

// Second half of an entity for which R_AliasNeedsAlphaPixelPass is true.
void R_DrawAliasModelAlphaPixels (entity_t *e)
{
	R_DrawAliasModelPrepared (e, NULL, false, ALPHAPIXELS_BLEND);
}

/*
=============
R_BeginDeferredAliasOutlines

Collect opaque normal alias outlines during the entity fill pass. Xray and
translucent outlines are intentionally never queued.
=============
*/
static int R_CompareDeferredAliasOutlines(const void *lhs, const void *rhs)
{
	const entity_t *a = *(entity_t *const *)lhs;
	const entity_t *b = *(entity_t *const *)rhs;

	return (a->alias_outline_order > b->alias_outline_order) -
		(a->alias_outline_order < b->alias_outline_order);
}

void R_BeginDeferredAliasOutlines(void)
{
	int i;

	r_alias_outline_phase = ALIAS_OUTLINE_PHASE_NORMAL;
	r_num_deferred_alias_outlines = 0;
	r_num_deferred_xrays = 0;
	r_num_grenade_glows = 0;
	r_alias_stencil_bit1_dirty = false;
	r_alias_outline_collecting = true;
	r_alias_outline_order_changed = false;
	// Reverse traversal preserves the first occurrence if the list repeats an entity.
	for (i = cl_numvisedicts - 1; i >= 0; --i)
		cl_visedicts[i]->alias_outline_order = i;
}

/*
=============
R_DrawDeferredAliasOutlines

Replay each opaque alias as one multi-surface stencil unit after all opaque
fills: mask every surface, draw every surface's ring, then scrub every surface.
=============
*/
static void R_ClearAliasOutlineStencil(GLuint mask)
{
	glPushAttrib(GL_ENABLE_BIT | GL_STENCIL_BUFFER_BIT);
	glDisable(GL_SCISSOR_TEST);
	glClearStencil(0);
	glStencilMask(mask);
	glClear(GL_STENCIL_BUFFER_BIT);
	glPopAttrib();
}

static void R_EnsureCleanAliasStencil(void)
{
	if (r_alias_stencil_dirty_mask && gl_stencilbits)
	{
		R_ClearAliasOutlineStencil(r_alias_stencil_dirty_mask);
		r_stencil_used_mask &= ~r_alias_stencil_dirty_mask;
		r_alias_stencil_dirty_mask = 0;
	}
}

/*
=============
R_DrawAliasXray -- woods #routline

Tint the parts of a player hidden behind anything already drawn, once per
pixel, using one dedicated stencil bit as a coverage mask:

  MARK    back faces of the (expanded) model that lie behind the depth buffer,
          pulled toward the eye so feet sunk into the floor don't count
  VISIBLE clear pixels where the model's own surface is the nearest one, so
          its own back faces behind its front never count as hidden
  BODY    outline mode only: clear the hidden body, leaving the ring
  FILL    blend the colour where the bit survived, clearing it as it goes

Every step runs over all surfaces before the next, so separate MD3/MD5
surfaces can't mark each other. FILL repeats MARK's geometry and depth state,
so it clears every bit MARK set. Draws the same way whether the model's own
depth is already in the buffer (deferred) or not (inline, before its fill).
=============
*/
enum
{
	XRAY_STEP_MARK,
	XRAY_STEP_VISIBLE,
	XRAY_STEP_BODY,
	XRAY_STEP_FILL
};

static GLuint R_AliasXrayStencilBit (void)
{
	GLuint vm_bit = GL_VIEWMODEL_STENCIL_BIT();
	int bitnum;

	// Neither the shared alias mask bit (0x01) nor the viewmodel/laser bit.
	for (bitnum = 1; bitnum < gl_stencilbits && bitnum < 8; ++bitnum)
	{
		GLuint b = 1u << bitnum;
		if (b != vm_bit)
			return b;
	}
	return 0;
}

static void R_DrawAliasXray (entity_t *e, qboolean clear_bit, const GLboolean *batch_mask)
{
	aliashdr_t *first, *paliashdr;
	aliasglsl_t *glsl;
	lerpdata_t lerpdata;
	vec3_t xray_color;
	float xray_alpha, xray_fade, blend;
	float color[4];
	int render_mode, step;
	GLuint bit;
	GLboolean colormask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
	const GLboolean *write_mask = batch_mask ? batch_mask : colormask;

	if (r_teleport_view && r_telestyle_detail.value < 2)
		return; /* r_telestyle_detail: no outlines in teleporter views */
	if (ENTALPHA_DECODE(e->alpha) <= 0)
		return;
	if (!R_IsAliasOutlineXray(e, xray_color, &xray_alpha, &xray_fade, &render_mode))
		return;
	// Without a free bit there is no coverage mask: fall back to one unmasked
	// FILL pass. The caller then draws before the model's own fill, so its own
	// back faces can't count as hidden; overlaps darken, and occluders drawn
	// later (brush entities) don't hide it.
	bit = R_AliasXrayStencilBit();
	color[0] = xray_color[0];
	color[1] = xray_color[1];
	color[2] = xray_color[2];
	color[3] = xray_alpha * xray_fade;
	if (color[3] <= 0.0f)
		return;

	currententity = e;
	first = (aliashdr_t *)Mod_Extradata (e->model);
	R_SetupAliasFrame (first, e, &lerpdata);
	R_SetupEntityTransform (e, &lerpdata);
	if (R_CullModelForEntityTransform (e, lerpdata.origin, lerpdata.angles))
		return;
	glsl = GLAlias_SelectShader (first->poseverttype == PV_IQM && lerpdata.bonestate);
	if (!glsl->program)
		return;
	blend = (lerpdata.pose1 != lerpdata.pose2) ? lerpdata.blend : 0;

	if (!batch_mask)
	{
		extern cvar_t r_stereo;

		R_EnsureCleanAliasStencil();
		// A stereo eye keeps only its own channels.
		if (r_stereo.value && !r_teleport_view && !r_powcam_drawing) // woods #powcam
			glGetBooleanv (GL_COLOR_WRITEMASK, colormask);
		glPushAttrib (GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT |
			GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);
	}
	if (clear_bit && bit)
		R_ClearAliasOutlineStencil (bit);

	GL_UseProgramFunc (glsl->program);
	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2NormalAttrIndex);
	GL_Uniform1iFunc (glsl->shellModeLoc, 0);
	GL_Uniform1iFunc (glsl->useShellTexLoc, 0);
	GL_Uniform1iFunc (glsl->useAlphaTestLoc, 0);
	GL_Uniform1iFunc (glsl->isOutlinePassLoc, 1);
	GL_Uniform4fvFunc (glsl->outlineColorLoc, 1, color);

	glPushMatrix ();
	R_RotateForEntity (lerpdata.origin, lerpdata.angles, e);
	R_ApplyAliasModelScale (e->model, first, 1.0f);

	glEnable (GL_DEPTH_TEST);
	glDepthMask (GL_FALSE);
	if (bit)
	{
		glEnable (GL_STENCIL_TEST);
		glStencilMask (bit);
	}
	else
		glDisable (GL_STENCIL_TEST);
	glEnable (GL_BLEND);
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	for (step = XRAY_STEP_MARK; step <= XRAY_STEP_FILL; ++step)
	{
		qboolean shell = (step == XRAY_STEP_MARK || step == XRAY_STEP_FILL);

		if (step == XRAY_STEP_BODY && render_mode != XRAY_RENDER_OUTLINE)
			continue;
		if (!bit && step != XRAY_STEP_FILL)
			continue;

		if (step == XRAY_STEP_FILL)
			glColorMask (write_mask[0], write_mask[1], write_mask[2], write_mask[3]);
		else
			glColorMask (GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);

		if (shell)
		{
			glEnable (GL_CULL_FACE);
			glCullFace (GL_FRONT);
		}
		else
			glDisable (GL_CULL_FACE);

		// Only the visible-pixel step compares the model's true depth.
		glDepthFunc (step == XRAY_STEP_VISIBLE ? GL_LEQUAL : GL_GREATER);
		GL_Uniform1fFunc (glsl->xrayPullLoc, step == XRAY_STEP_VISIBLE ? 0.0f : XRAY_DEPTH_PULL);

		if (bit && step == XRAY_STEP_MARK)
		{
			glStencilFunc (GL_ALWAYS, (GLint)bit, (GLint)bit);
			glStencilOp (GL_KEEP, GL_KEEP, GL_REPLACE);
		}
		else if (bit)
		{
			glStencilFunc (GL_EQUAL, (GLint)bit, (GLint)bit);
			glStencilOp (GL_KEEP, GL_KEEP, GL_ZERO);
		}

		for (paliashdr = first;;)
		{
			intptr_t ns;

			if (paliashdr->numbones <= glsl->maxbones || !lerpdata.bonestate)
			{
				float width = shell ? R_CalculateAliasModelOutlineWidth (paliashdr, e, &lerpdata,
					true, render_mode == XRAY_RENDER_OUTLINE) : 0.0f;

				GL_BindAliasPose (paliashdr, &lerpdata);
				if (glsl->blendLoc != -1)
					GL_Uniform1fFunc (glsl->blendLoc, blend);
				if (glsl->bonesLoc != -1)
					GL_Uniform4fvFunc (glsl->bonesLoc, paliashdr->numbones*3, lerpdata.bonestate->mat);
				if (glsl->md5NormalsLoc != -1)
					GL_Uniform1iFunc (glsl->md5NormalsLoc, paliashdr->md5);
				GL_Uniform1fFunc (glsl->outlineWidthLoc, width);
				glDrawElements (GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
					e->model->meshindexesvboptr + paliashdr->eboofs);
				rs_aliaspolys += paliashdr->numtris;
				rs_aliaspasses += paliashdr->numtris;
			}

			ns = paliashdr->nextsurface;
			if (ns < 256 || ns > 64*1024*1024)	// last surface, or R_DrawAliasModel's corrupt-chain guard
				break;
			paliashdr = (aliashdr_t *)((byte *)paliashdr + ns);
		}
	}

	glPopMatrix ();
	GL_Uniform1fFunc (glsl->xrayPullLoc, 0.0f);
	GL_Uniform1fFunc (glsl->outlineWidthLoc, 0.0f);
	GL_Uniform1iFunc (glsl->isOutlinePassLoc, 0);
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (vertColoursAttrIndex);
	GL_UseProgramFunc (0);
	if (!batch_mask)
		glPopAttrib ();
}

/*
=============
R_DrawDeferredAliasOutlineLean

Replay one queued outline -- mask every surface, then ring every surface --
without going back through R_DrawAliasModel. Neither pass samples a skin or
reads lighting, so all a replay needs is the pose, the transform and the
draws. The caller saves GL state and enables the pose attributes once for
the whole queue, and the program is only rebound when it changes. Going
through R_DrawAliasModel again, with its push/pop per pass and program and
attribute churn per entity, was most of what r_outline cost. MF_HOLEY skins
and the scrubbed (narrow stencil) replay keep the full path.
=============
*/
static void R_DrawDeferredAliasOutlineLean (entity_t *e, GLuint *program, GLboolean cull, const GLboolean *colormask)
{
	aliashdr_t *first, *paliashdr;
	aliasglsl_t *glsl;
	lerpdata_t lerpdata;
	float blend;

	currententity = e;
	first = (aliashdr_t *)Mod_Extradata (e->model);
	R_SetupAliasFrame (first, e, &lerpdata);
	R_SetupEntityTransform (e, &lerpdata);
	if (R_CullModelForEntityTransform (e, lerpdata.origin, lerpdata.angles))
		return;

	glsl = GLAlias_SelectShader (first->poseverttype == PV_IQM && lerpdata.bonestate);
	if (!glsl->program)
		return;
	if (*program != glsl->program)
	{
		*program = glsl->program;
		GL_UseProgramFunc (glsl->program);
	}

	entalpha = (r_drawflat_cheatsafe || r_lightmap_cheatsafe) ? 1 : ENTALPHA_DECODE(e->alpha);
	blend = (lerpdata.pose1 != lerpdata.pose2) ? lerpdata.blend : 0;

	glPushMatrix ();
	R_RotateForEntity (lerpdata.origin, lerpdata.angles, e);
	R_ApplyAliasModelScale (e->model, first, 1.0f);

	for (r_alias_outline_phase = ALIAS_OUTLINE_PHASE_MASK;
		r_alias_outline_phase <= ALIAS_OUTLINE_PHASE_RING; ++r_alias_outline_phase)
	{
		if (r_alias_outline_phase == ALIAS_OUTLINE_PHASE_MASK)
		{
			// Mask with the fill's own culling; the previous ring left its own.
			if (cull)
				glEnable (GL_CULL_FACE);
			else
				glDisable (GL_CULL_FACE);
			glDepthMask (GL_FALSE);
			glColorMask (GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
			glStencilFunc (GL_ALWAYS, (GLint)r_alias_outline_ref, (GLint)r_alias_outline_refmask);
			glStencilOp (GL_KEEP, GL_KEEP, GL_REPLACE);
			glStencilMask (r_alias_outline_refmask);
			GL_Uniform1fFunc (glsl->outlineWidthLoc, 0.0f);
			GL_Uniform1iFunc (glsl->isOutlinePassLoc, 0);
			GL_Uniform1iFunc (glsl->shellModeLoc, 0);
			GL_Uniform1iFunc (glsl->useShellTexLoc, 0);
			GL_Uniform1iFunc (glsl->useAlphaTestLoc, 0);
		}
		else	// the caller's mask, so a stereo eye keeps only its own channels
			glColorMask (colormask[0], colormask[1], colormask[2], colormask[3]);

		for (paliashdr = first;;)
		{
			intptr_t ns;

			if (paliashdr->numbones <= glsl->maxbones || !lerpdata.bonestate)
			{
				GL_BindAliasPose (paliashdr, &lerpdata);
				if (glsl->blendLoc != -1)
					GL_Uniform1fFunc (glsl->blendLoc, blend);
				if (glsl->bonesLoc != -1)
					GL_Uniform4fvFunc (glsl->bonesLoc, paliashdr->numbones*3, lerpdata.bonestate->mat);
				if (glsl->md5NormalsLoc != -1)
					GL_Uniform1iFunc (glsl->md5NormalsLoc, paliashdr->md5);
				if (r_alias_outline_phase == ALIAS_OUTLINE_PHASE_MASK)
					glDrawElements (GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT,
						e->model->meshindexesvboptr + paliashdr->eboofs);
				else
					R_DrawAliasModelOutline (glsl, paliashdr, &lerpdata, e);
				rs_aliaspolys += paliashdr->numtris;
				rs_aliaspasses += paliashdr->numtris;
			}

			ns = paliashdr->nextsurface;
			if (ns < 256 || ns > 64*1024*1024)	// last surface, or R_DrawAliasModel's corrupt-chain guard
				break;
			paliashdr = (aliashdr_t *)((byte *)paliashdr + ns);
		}
	}

	if (first->poseverttype == PV_IQM)
		GL_DisableVertexAttribArrayFunc (vertColoursAttrIndex);
	glPopMatrix ();
}

static void R_EndDeferredAliasOutlineLean (void)
{
	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (vertColoursAttrIndex);
	GL_UseProgramFunc (0);
	GL_SelectTexture (GL_TEXTURE0);
	glPopAttrib ();

	// Leave what the full path's per-model cleanup leaves for later passes.
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glHint (GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
	glShadeModel (GL_FLAT);
	glDepthMask (GL_TRUE);
	glDisable (GL_BLEND);
	glColor3f (1, 1, 1);
}

static int R_DrawDeferredAliasOutlinesInstancedRun(int start, int count, GLboolean cull, const GLboolean *colormask, qboolean *lean_bound, GLuint *program);

void R_DrawDeferredAliasOutlines(void)
{
	extern cvar_t r_stereo;
	int i;
	GLuint uniquemask = 0;
	GLuint start_ref = 1;
	GLuint program = 0;
	qboolean lean_bound = false;
	qboolean had_xrays = false;
	qboolean defer_post_clear = false;
	GLboolean cull = gl_cull.value ? GL_TRUE : GL_FALSE;
	GLboolean colormask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};

	r_alias_outline_collecting = false;

	// Every opaque occluder is in place now, and the xray bit is still clean:
	// the outline replay below may leave per-model values in it.
	if ((r_num_deferred_xrays || r_num_deferred_alias_outlines) && r_stereo.value && !r_teleport_view && !r_powcam_drawing) // woods #powcam
		glGetBooleanv (GL_COLOR_WRITEMASK, colormask);
	if (r_num_deferred_xrays)
	{
		had_xrays = true;
		R_EnsureCleanAliasStencil();
		glPushAttrib (GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT |
			GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);
		for (i = 0; i < r_num_deferred_xrays; ++i)
			R_DrawAliasXray(r_deferred_xrays[i], false, colormask);
		r_num_deferred_xrays = 0;
		glPopAttrib ();
	}

	// Every stencil bit below the viewmodel/laser bit can hold a per-model value.
	// Nothing else is live in them here: shadows and normal alias fills only
	// leave 0x01 behind, and xray clears its own bit.
	if (gl_stencilbits >= 5)
	{
		uniquemask = (gl_stencilbits < 32 ? (1u << gl_stencilbits) - 1u : ~0u) & 0xFFu;
		uniquemask &= ~GL_VIEWMODEL_STENCIL_BIT();
	}

	// When skybox/shadows only touched bits 0x01..0x02 since R_Clear and we have
	// unique per-model stencil values, start refs above the used bits (e.g. 4..127)
	// and defer the post-clear until a translucent pass actually reads stencil,
	// avoiding mid-frame glClear(GL_STENCIL_BUFFER_BIT) render-pass breaks.
	if (r_stencil_defer_clear && uniquemask && !r_alias_stencil_bit1_dirty &&
		!had_xrays && !(r_stencil_used_mask & ~0x03u) &&
		(r_stencil_used_mask & uniquemask) + 1u <= uniquemask)
	{
		if (!r_num_deferred_alias_outlines)
		{
			r_alias_stencil_dirty_mask |= (r_stencil_used_mask & uniquemask);
			return;
		}
		start_ref = (r_stencil_used_mask & uniquemask) + 1u;
		defer_post_clear = true;
	}
	else
	{
		// Normal alias fills only stamp 0x01 when immediate powerup/outline work
		// needs it; shadows also stamp 0x01 when r_shadows > 0. Skip the full-screen
		// stencil clear completely when bit 0x01 is clean (or nothing will read it).
		if (gl_stencilbits && (r_num_deferred_alias_outlines || r_alias_stencil_bit1_dirty ||
			(r_shadows.value > 0.0f && (r_outline.value > 0.0f || (gl_powerupshells.value > 0.0f && r_coloredpowerupglow.value)))))
			R_ClearAliasOutlineStencil(uniquemask && r_num_deferred_alias_outlines ? uniquemask : 0x01);
		r_alias_stencil_bit1_dirty = false;

		if (!r_num_deferred_alias_outlines)
			return;
	}

	r_alias_outline_unique = uniquemask != 0;
	r_alias_outline_ref = start_ref;
	r_alias_outline_refmask = r_alias_outline_unique ? uniquemask : 0x01;

	// Batched fills finish after individual fills. Keep overlapping colored
	// outlines in visible-list order without inserting into a large queue.
	if (r_alias_outline_order_changed)
		qsort(r_deferred_alias_outlines, r_num_deferred_alias_outlines,
			sizeof(r_deferred_alias_outlines[0]), R_CompareDeferredAliasOutlines);

	for (i = 0; i < r_num_deferred_alias_outlines; ++i)
	{
		aliashdr_t *paliashdr;

		if (r_alias_outline_unique)
		{
			int consumed = R_DrawDeferredAliasOutlinesInstancedRun (i,
				r_num_deferred_alias_outlines - i, cull, colormask, &lean_bound, &program);
			if (consumed > 0)
			{
				i += consumed - 1;
				continue;
			}
		}

		currententity = r_deferred_alias_outlines[i];
		paliashdr = (aliashdr_t *)Mod_Extradata(currententity->model);

		// Each model masks with a value no earlier model left behind, so a
		// later ring still passes over an earlier body exactly as after a
		// scrub. Out of values: clear and start over.
		if (r_alias_outline_unique && i)
		{
			if (++r_alias_outline_ref > r_alias_outline_refmask)
			{
				R_ClearAliasOutlineStencil(r_alias_outline_refmask);
				r_alias_outline_ref = 1;
			}
		}

		// Cutout skins keep the textured mask path. Preserve draw order by
		// closing the lean run only at those models.
		if (r_alias_outline_unique && !(currententity->model->flags & MF_HOLEY))
		{
			if (!lean_bound)
			{
				glPushAttrib (GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT |
					GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);
				glEnable (GL_DEPTH_TEST);
				glEnable (GL_STENCIL_TEST);
				glDepthFunc (GL_LEQUAL);
				GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
				GL_EnableVertexAttribArrayFunc (pose1VertexAttrIndex);
				GL_EnableVertexAttribArrayFunc (pose2VertexAttrIndex);
				GL_EnableVertexAttribArrayFunc (pose1NormalAttrIndex);
				GL_EnableVertexAttribArrayFunc (pose2NormalAttrIndex);
				lean_bound = true;
			}
			R_DrawDeferredAliasOutlineLean (currententity, &program, cull, colormask);
			continue;
		}

		if (lean_bound)
		{
			R_EndDeferredAliasOutlineLean ();
			lean_bound = false;
			program = 0;
		}

		if (!paliashdr->nextsurface)
		{
			r_alias_outline_phase = ALIAS_OUTLINE_PHASE_SINGLE_SURFACE;
			R_DrawAliasModel(currententity);
			continue;
		}

		r_alias_outline_phase = ALIAS_OUTLINE_PHASE_MASK;
		R_DrawAliasModel(currententity);

		r_alias_outline_phase = ALIAS_OUTLINE_PHASE_RING;
		R_DrawAliasModel(currententity);

		if (!r_alias_outline_unique)
		{
			r_alias_outline_phase = ALIAS_OUTLINE_PHASE_SCRUB;
			R_DrawAliasModel(currententity);
		}
	}

	if (lean_bound)
		R_EndDeferredAliasOutlineLean ();

	// Leave the stencil as zero as the scrubbed replay did, for the translucent
	// pass's own outlines — or defer until a translucent pass actually reads it.
	if (r_alias_outline_unique)
	{
		if (defer_post_clear)
		{
			r_alias_stencil_dirty_mask |= r_alias_outline_refmask;
			r_stencil_used_mask |= r_alias_outline_refmask;
		}
		else
			R_ClearAliasOutlineStencil(r_alias_outline_refmask);
	}

	r_alias_outline_phase = ALIAS_OUTLINE_PHASE_NORMAL;
	r_alias_outline_unique = false;
	r_alias_outline_ref = 1;
	r_alias_outline_refmask = 0x01;
	r_num_deferred_alias_outlines = 0;
}

/*
=============
R_DrawDeferredGrenadeGlows

Halos are additive and write no depth, so a model filled after the grenade
would paint over one. Draw them once every opaque model is in place.
=============
*/
void R_DrawDeferredGrenadeGlows(void)
{
	int i;

	r_alias_outline_phase = ALIAS_OUTLINE_PHASE_GRENADE_GLOW;
	for (i = 0; i < r_num_grenade_glows; ++i)
	{
		currententity = r_grenade_glows[i];
		R_DrawAliasModel(currententity);
	}
	r_alias_outline_phase = ALIAS_OUTLINE_PHASE_NORMAL;
	r_num_grenade_glows = 0;
}

//johnfitz -- values for shadow matrix
#define SHADOW_SKEW_X -0.7 //skew along x axis. -0.7 to mimic glquake shadows
#define SHADOW_SKEW_Y 0 //skew along y axis. 0 to mimic glquake shadows
#define SHADOW_VSCALE 0 //0=completely flat
#define SHADOW_HEIGHT 0.1 //how far above the floor to render the shadow
//johnfitz

#define SHADOW_COMPUTED (1 << 0) // woods #shadow
#define SHADOW_VALID    (1 << 1) // woods #shadow

qboolean GL_DrawAliasShadowCheck (entity_t* e) // woods check for shadows not on the ground (ultrav quad, ctf2m8 quad, etc) #shadow
{
	const float shadowRadius = 55.0f;  // Distance from the entity to cast the shadow
	const float traceDistance = 50.0f; // How far down to trace

	vec3_t start, end, impact;

	VectorCopy(e->origin, start); // Set the starting point as the entity's origin shifted based on SHADOW_SKEW_X (westward in this case)
	start[0] += SHADOW_SKEW_X * shadowRadius; // Skew along x-axis (westward)

	VectorCopy(start, end); // Set the ending point directly below the starting point
	end[2] -= traceDistance;  // Trace directly downwards

	TraceLine(start, end, 0, impact); // Perform the trace to check if there's ground below

	if (VectorCompare(impact, end)) // If the trace hits the maximum distance, there is no ground, so no shadow
	{
		e->shadow_state |= SHADOW_COMPUTED;  // Mark as computed
		e->shadow_state &= ~SHADOW_VALID;    // Shadow is not valid
		return false;  // No ground detected, skip shadow
	}

	e->shadow_state |= (SHADOW_COMPUTED | SHADOW_VALID);  // Mark as computed and valid
	return true;
}

/*
=============
R_AliasShadowSkin

Only skins with see-through pixels are needed, so the alpha test can punch
those out of the shadow. For everything else use an opaque texture: the skin's
alpha also scales the shadow's, and leftover alpha in an ordinary skin must not
fade it. notexture's colour is irrelevant because LightColor.rgb is 0.
=============
*/
static gltexture_t *R_AliasShadowSkin (const entity_t *e, const aliashdr_t *hdr)
{
	int skinnum = e->skinnum;
	gltexture_t *skin;

	if (hdr->numskins <= 0 || (!(e->model->flags & MF_HOLEY) && !R_AliasModelHasAlphaPixels (e->model)))
		return notexture;
	if (skinnum >= hdr->numskins || skinnum < 0)
		skinnum = 0;
	skin = hdr->textures[skinnum][(int)(cl.time*10) & 3].base;
	if (!(e->model->flags & MF_HOLEY) && !R_AliasTextureHasAlphaPixels (skin))
		return notexture;
	return skin;
}

/*
=============
GL_DrawAliasShadow_GLSL -- woods #shadowglsl

Shadow variant of GL_DrawAliasFrame_GLSL: one draw call from the static mesh
VBOs with pose lerping in the vertex shader, instead of the fixed-function
path's per-vertex CPU lerp into client arrays (which stalls badly on Apple's
GL-on-Metal driver). LightColor rgb is 0 so the skin multiplies out to black;
binding the real skin keeps see-through pixels out of the shadow.
=============
*/
static void GL_DrawAliasShadow_GLSL (aliasglsl_t *glsl, aliashdr_t *paliashdr, lerpdata_t lerpdata, entity_t *e, float shadowalpha)
{
	const GLfloat zerotints[3][4] = {{0,0,0,0},{0,0,0,0},{0,0,0,0}};
	float	blend;
	gltexture_t *skin = R_AliasShadowSkin (e, paliashdr);

	if (lerpdata.pose1 != lerpdata.pose2)
		blend = lerpdata.blend;
	else
		blend = 0;

	GL_UseProgramFunc (glsl->program);

	GL_BindBuffer (GL_ARRAY_BUFFER, e->model->meshvbo);
	GL_BindBuffer (GL_ELEMENT_ARRAY_BUFFER, e->model->meshindexesvbo);

	GL_EnableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_EnableVertexAttribArrayFunc (pose2NormalAttrIndex);

	switch(paliashdr->poseverttype)
	{
	case PV_QUAKE1:
		GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, 0, GL_AliasVertexOffset (e->model, paliashdr->vbostofs));

		GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof (meshxyz_mdl_t), GLARB_GetXYZOffset_MDL (e->model, paliashdr, lerpdata.pose1));
		GL_VertexAttribPointerFunc (pose2VertexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof (meshxyz_mdl_t), GLARB_GetXYZOffset_MDL (e->model, paliashdr, lerpdata.pose2));
		// GL_TRUE to normalize the signed bytes to [-1 .. 1]
		GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl_t), GLARB_GetNormalOffset_MDL (e->model, paliashdr, lerpdata.pose1));
		GL_VertexAttribPointerFunc (pose2NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl_t), GLARB_GetNormalOffset_MDL (e->model, paliashdr, lerpdata.pose2));
		break;
	case PV_QUAKEFORGE:
		GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, 0, GL_AliasVertexOffset (e->model, paliashdr->vbostofs));

		GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 4, GL_UNSIGNED_SHORT, GL_FALSE, sizeof (meshxyz_mdl16_t), GLARB_GetXYZOffset_MDLQF (e->model, paliashdr, lerpdata.pose1));
		GL_VertexAttribPointerFunc (pose2VertexAttrIndex, 4, GL_UNSIGNED_SHORT, GL_FALSE, sizeof (meshxyz_mdl16_t), GLARB_GetXYZOffset_MDLQF (e->model, paliashdr, lerpdata.pose2));
		GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl16_t), GLARB_GetNormalOffset_MDLQF (e->model, paliashdr, lerpdata.pose1));
		GL_VertexAttribPointerFunc (pose2NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_mdl16_t), GLARB_GetNormalOffset_MDLQF (e->model, paliashdr, lerpdata.pose2));
		break;
	case PV_QUAKE3:
		GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, 0, GL_AliasVertexOffset (e->model, paliashdr->vbostofs));

		GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 4, GL_SHORT, GL_FALSE, sizeof (meshxyz_md3_t), GLARB_GetXYZOffset_MD3 (e->model, paliashdr, lerpdata.pose1));
		GL_VertexAttribPointerFunc (pose2VertexAttrIndex, 4, GL_SHORT, GL_FALSE, sizeof (meshxyz_md3_t), GLARB_GetXYZOffset_MD3 (e->model, paliashdr, lerpdata.pose2));
		GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_md3_t), GLARB_GetNormalOffset_MD3 (e->model, paliashdr, lerpdata.pose1));
		GL_VertexAttribPointerFunc (pose2NormalAttrIndex, 4, GL_BYTE, GL_TRUE, sizeof (meshxyz_md3_t), GLARB_GetNormalOffset_MD3 (e->model, paliashdr, lerpdata.pose2));
		break;
	case PV_IQM:
		{
			size_t offset = paliashdr->vbovertofs;

			GL_VertexAttribPointerFunc (pose1VertexAttrIndex, 3, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (e->model, offset + offsetof(iqmvert_t, xyz)));
			GL_VertexAttribPointerFunc (pose1NormalAttrIndex, 3, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (e->model, offset + offsetof(iqmvert_t, norm)));
			GL_VertexAttribPointerFunc (boneWeightAttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (e->model, offset + offsetof(iqmvert_t, weight)));
			GL_VertexAttribPointerFunc (boneIndexAttrIndex, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (e->model, offset + offsetof(iqmvert_t, idx)));
			GL_VertexAttribPointerFunc (texCoordsAttrIndex, 2, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (e->model, offset + offsetof(iqmvert_t, st)));

			GL_EnableVertexAttribArrayFunc (vertColoursAttrIndex);
			GL_VertexAttribPointerFunc (vertColoursAttrIndex, 4, GL_FLOAT, GL_FALSE, sizeof (iqmvert_t),
				GL_AliasVertexOffset (e->model, offset + offsetof(iqmvert_t, rgba)));
		}
		break;
	}

	GL_SelectTexture (GL_TEXTURE0);
	GL_Bind (skin);

	if (glsl->blendLoc != -1)
		GL_Uniform1fFunc (glsl->blendLoc, blend);
	if (glsl->bonesLoc != -1)
		GL_Uniform4fvFunc (glsl->bonesLoc, paliashdr->numbones*3, lerpdata.bonestate->mat);
	if (glsl->md5NormalsLoc != -1)
		GL_Uniform1iFunc (glsl->md5NormalsLoc, paliashdr->md5);
	GL_Uniform3fFunc (glsl->shadevectorLoc, shadevector[0], shadevector[1], shadevector[2]);
	GL_Uniform4fFunc (glsl->lightColorLoc, 0, 0, 0, shadowalpha);
	GL_Uniform1iFunc (glsl->useFullbrightTexLoc, 0);
	GL_Uniform1fFunc (glsl->useOverbrightLoc, 0);
	GL_Uniform1iFunc (glsl->useAlphaTestLoc, skin != notexture ? 1 : 0);
	GL_Uniform4fvFunc (glsl->colorTintLoc, 3, (const GLfloat*)zerotints);
	GL_Uniform1iFunc (glsl->fogModeLoc, Fog_GetMode());
	GL_Uniform1fFunc (glsl->outlineWidthLoc, 0.0f);
	GL_Uniform1iFunc (glsl->isOutlinePassLoc, 0);
	GL_Uniform1iFunc (glsl->useShellTexLoc, 0);
	GL_Uniform1iFunc (glsl->shellModeLoc, 0);

	glDrawElements (GL_TRIANGLES, paliashdr->numindexes, GL_UNSIGNED_SHORT, e->model->meshindexesvboptr+paliashdr->eboofs);

	GL_DisableVertexAttribArrayFunc (texCoordsAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2VertexAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose1NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (pose2NormalAttrIndex);
	GL_DisableVertexAttribArrayFunc (vertColoursAttrIndex);

	GL_UseProgramFunc (0);
	GL_SelectTexture (GL_TEXTURE0);

	rs_aliaspasses += paliashdr->numtris;
}

/*
=============
GL_DrawAliasShadow -- johnfitz -- rewritten

TODO: orient shadow onto "lightplane" (a global mplane_t*)

tb: between R_BeginShadowQueue and R_EndShadowQueue every alias and brush
shadow is queued in draw order. Each shadow is otherwise a full draw with its
own program, attribute and uniform setup, and at ~80 shadows a frame (ad_tears)
that per-draw driver cost, not the GPU, is what the shadow pass spends its time
on. The stencil lets the first shadow drawn over a pixel win, so draw order
decides overlaps. Each shadow's screen footprint is bounded by a view cone and
the queue is split into waves such that any two shadows that may overlap are
drawn in queue order in successive waves; inside a wave nothing overlaps, so it
is batched freely (brush shadows under one fixed-function state, identical
plain MDL shadows instanced). The image matches drawing them one by one.
=============
*/
typedef struct
{
	entity_t	*ent;
	aliashdr_t	*hdr;
	lerpdata_t	lerp;
	gltexture_t	*skin;		// queued shadows only: see R_AliasShadowSkin
	float		lheight;
	float		alpha;
	int			order;
} alias_shadow_rec_t;

static const float r_alias_shadowmatrix[16] = {
	1,				0,				0,				0,
	0,				1,				0,				0,
	SHADOW_SKEW_X,	SHADOW_SKEW_Y,	SHADOW_VSCALE,	0,
	0,				0,				SHADOW_HEIGHT,	1};

enum { SHADOWQ_ALIAS, SHADOWQ_ALIAS_INST, SHADOWQ_BRUSH };

typedef struct
{
	int			kind;
	int			index;		// into r_alias_shadow_recs or r_brush_shadow_recs
	vec3_t		dir;		// unit view direction to the footprint's bounding sphere
	float		angle;		// its angular radius as seen from the eye (padded)
	int			level;		// draw wave; overlapping shadows land in increasing waves in queue order
} shadowq_entry_t;

#define MAX_SHADOWQ	MAX_ALIAS_INSTANCES
static alias_shadow_rec_t r_alias_shadow_recs[MAX_SHADOWQ];
static brushshadow_rec_t r_brush_shadow_recs[MAX_SHADOWQ];
static shadowq_entry_t r_shadowq[MAX_SHADOWQ];
static int r_shadowq_sorted[MAX_SHADOWQ];
static int r_num_shadowq, r_num_alias_shadows, r_num_brush_shadows;
static qboolean r_shadowq_collecting, r_shadowq_instancing;

// Everything but the draw: early-outs, frame and transform, culling, and the
// light sample that sets the shadow's height and alpha. False if nothing draws.
static qboolean GL_PrepareAliasShadow (entity_t *e, alias_shadow_rec_t *rec)
{
	float shade; // woods (R00k) : fade light based on ambientlight

	if (e == &cl.viewent || e->effects & EF_NOSHADOW || e->model->flags & MOD_NOSHADOW)
		return false;

	entalpha = ENTALPHA_DECODE(e->alpha);
	if (entalpha < 1) return false; // woods no shadows on transparent entities

	if (r_shadows_groundcheck.value && e->model->flags & EF_ROTATE) // woods #shadow
	{
		if (!(e->shadow_state & SHADOW_COMPUTED))
			GL_DrawAliasShadowCheck(e);

		if (!(e->shadow_state & SHADOW_VALID))
			return false;
	}

	rec->ent = e;
	rec->hdr = (aliashdr_t *)Mod_Extradata (e->model);
	R_SetupAliasFrame (rec->hdr, e, &rec->lerp);
	R_SetupEntityTransform (e, &rec->lerp);
	if (R_CullModelForEntityTransform(e, rec->lerp.origin, rec->lerp.angles))
		return false;

	R_LightPointCachedAlias (e, e->origin, 0); // woods #shadowglsl -- reuse the static-entity light cache instead of re-tracing
	shade = (((lightcolor[0] + lightcolor[1] + lightcolor[2]) / 3) / 128); // woods (R00k) : fade light based on ambientlight
	rec->lheight = e->origin[2] - lightspot[2];
	rec->alpha = CLAMP (0.0f, entalpha * shade * r_shadows.value, 1.0f); // woods (R00k) : fade light based on ambientlight
	return true;
}

static void GL_DrawAliasShadowPrepared (alias_shadow_rec_t *rec)
{
	aliashdr_t	*paliashdr = rec->hdr;
	aliasglsl_t	*glsl; // woods #shadowglsl

// set up matrix
	glPushMatrix ();
	glTranslatef (rec->lerp.origin[0],  rec->lerp.origin[1],  rec->lerp.origin[2]);
	glTranslatef (0,0,-rec->lheight);
	glMultMatrixf (r_alias_shadowmatrix);
	glTranslatef (0,0,rec->lheight);
	R_ApplyEntityRotation (rec->lerp.angles, rec->ent);
	glTranslatef (paliashdr->scale_origin[0], paliashdr->scale_origin[1], paliashdr->scale_origin[2]);
	glScalef (paliashdr->scale[0], paliashdr->scale[1], paliashdr->scale[2]);

// draw it
	glDepthMask(GL_FALSE);
	glEnable (GL_BLEND);
	GL_DisableMultitexture ();
	glsl = GLAlias_SelectShader (paliashdr->poseverttype == PV_IQM && rec->lerp.bonestate); // woods #shadowglsl
	if (glsl->program != 0 && (paliashdr->numbones <= glsl->maxbones || !rec->lerp.bonestate))
	{
		GL_DrawAliasShadow_GLSL (glsl, paliashdr, rec->lerp, rec->ent, rec->alpha);
	}
	else
	{
		glDisable (GL_TEXTURE_2D);
		shading = false;
		glColor4f(0,0,0,rec->alpha);
		GL_DrawAliasFrame (paliashdr, rec->lerp);
		glEnable (GL_TEXTURE_2D);
	}
	glDisable (GL_BLEND);
	glDepthMask(GL_TRUE);

//clean up
	glPopMatrix ();
}

// Same mesh restrictions as the instanced fill (R_AliasInst_Prepare).
static qboolean GL_AliasShadowInstanceable (const alias_shadow_rec_t *rec)
{
	const aliashdr_t *hdr = rec->hdr;

	if (!hdr || hdr->poseverttype != PV_QUAKE1 || hdr->nextsurface ||
		hdr->numbones || hdr->numindexes <= 0 || hdr->numverts_vbo <= 0)
		return false;
	if (rec->lerp.pose1 < 0 || rec->lerp.pose2 < 0 ||
		rec->lerp.pose1 >= hdr->nummorphposes || rec->lerp.pose2 >= hdr->nummorphposes)
		return false;
	return rec->ent->model->meshvbo != 0;
}

static qboolean GL_AliasShadowSameBatch (const alias_shadow_rec_t *a, const alias_shadow_rec_t *b)
{
	return a->ent->model == b->ent->model && a->skin == b->skin &&
		a->lerp.pose1 == b->lerp.pose1 && a->lerp.pose2 == b->lerp.pose2;
}

static int R_CompareAliasShadows (const void *lhs, const void *rhs)
{
	const alias_shadow_rec_t *a = &r_alias_shadow_recs[r_shadowq[*(const int *)lhs].index];
	const alias_shadow_rec_t *b = &r_alias_shadow_recs[r_shadowq[*(const int *)rhs].index];
#define CMPPTR(field) do { uintptr_t av = (uintptr_t)(a->field); uintptr_t bv = (uintptr_t)(b->field); if (av != bv) return av < bv ? -1 : 1; } while (0)
	CMPPTR(ent->model);
	CMPPTR(skin);
#undef CMPPTR
	if (a->lerp.pose1 != b->lerp.pose1)
		return a->lerp.pose1 < b->lerp.pose1 ? -1 : 1;
	if (a->lerp.pose2 != b->lerp.pose2)
		return a->lerp.pose2 < b->lerp.pose2 ? -1 : 1;
	return a->order - b->order;
}

// Radius of a sphere around the entity origin that holds the model in any
// orientation. rmins/rmaxs are rotation-safe for brush and most alias models;
// the unrotated bounds are folded in for formats that copy them instead.
static float R_ShadowModelRadius (const qmodel_t *m)
{
	float r2 = 0.0f;
	int i;

	for (i = 0; i < 3; ++i)
	{
		float v = q_max (fabs (m->rmins[i]), fabs (m->rmaxs[i]));
		v = q_max (v, q_max (fabs (m->mins[i]), fabs (m->maxs[i])));
		r2 += v * v;
	}
	return sqrt (r2);
}

/*
Conservative view cones around a shadow's footprint. Two sets whose view cones
from the eye are disjoint can never share a pixel, whatever the projection,
field of view or subview, because every pixel is a ray from the eye.
*/
static void R_ShadowConeFromSphere (shadowq_entry_t *q, const vec3_t c, float rs)
{
	const float pad = 0.004f;	// ~8 pixels at 4K / fov 105; covers rounding and rasterization
	vec3_t d;
	float dist;

	VectorSubtract (c, r_refdef.vieworg, d);
	dist = VectorLength (d);
	if (!(dist > rs * 1.001f) || !isfinite (dist))
	{	// eye inside or on the sphere: it can cover any pixel
		q->dir[0] = q->dir[1] = 0.0f; q->dir[2] = 1.0f;
		q->angle = M_PI;
		return;
	}
	VectorScale (d, 1.0f / dist, q->dir);
	{
		float x = rs / dist;
		if (x <= 0.5f)
		{
			float x2 = x * x;
			q->angle = x + x * x2 * (0.16666668f + 0.095f * x2) + pad;
		}
		else
			q->angle = asinf (x) + pad;
	}
}

// Shadow of every point p in [bmin,bmax] when the squash happens in world
// axes about the plane z = zref: T(0,0,zref) shadowmatrix T(0,0,-zref) maps
// p to (p.x + skx*(p.z - zref), p.y + sky*(p.z - zref), zref + height).
static void R_ShadowConeFromBox (shadowq_entry_t *q, const vec3_t bmin, const vec3_t bmax, float zref)
{
	const float skx = SHADOW_SKEW_X, sky = SHADOW_SKEW_Y;
	float zlo = bmin[2] - zref, zhi = bmax[2] - zref;
	float x0 = bmin[0] + q_min (skx * zlo, skx * zhi), x1 = bmax[0] + q_max (skx * zlo, skx * zhi);
	float y0 = bmin[1] + q_min (sky * zlo, sky * zhi), y1 = bmax[1] + q_max (sky * zlo, sky * zhi);
	vec3_t c;
	float hx = 0.5f * (x1 - x0), hy = 0.5f * (y1 - y0);

	c[0] = 0.5f * (x0 + x1);
	c[1] = 0.5f * (y0 + y1);
	c[2] = zref + SHADOW_HEIGHT;
	R_ShadowConeFromSphere (q, c, sqrt (hx * hx + hy * hy) + 1.0f);
}

// Wave per shadow: 1 + the highest wave of any earlier shadow it may overlap.
// Overlapping pairs therefore draw in queue order across waves, and nothing
// inside one wave overlaps, so a wave can be drawn and batched in any order.
static int R_ShadowAssignLevels (shadowq_entry_t *q, int n)
{
	static double cos_a[MAX_SHADOWQ], sin_a[MAX_SHADOWQ];
	static float dx[MAX_SHADOWQ], dy[MAX_SHADOWQ], dz[MAX_SHADOWQ];
	static float ang[MAX_SHADOWQ], ca_f[MAX_SHADOWQ], sa_f[MAX_SHADOWQ];
	static float bminx[MAX_SHADOWQ], bminy[MAX_SHADOWQ], bminz[MAX_SHADOWQ];
	static float bmaxx[MAX_SHADOWQ], bmaxy[MAX_SHADOWQ], bmaxz[MAX_SHADOWQ];
	static int node_ent[MAX_SHADOWQ * 16], node_next[MAX_SHADOWQ * 16];
	static int big_ents[MAX_SHADOWQ];
	int tile_head[64], tile_maxlevel[64];
	int i, j, k, maxlevel = 0, num_nodes = 0, num_big = 0, big_maxlevel = -1;
	float gmin[3], gmax[3], span[3], inv0, inv1, gmin0, gmin1;
	int ax0, ax1;

	if (n <= 0)
		return 0;
	if (n == 1)
	{
		q[0].level = 0;
		return 0;
	}

	gmin[0] = gmax[0] = q[0].dir[0];
	gmin[1] = gmax[1] = q[0].dir[1];
	gmin[2] = gmax[2] = q[0].dir[2];

	for (i = 0; i < n; ++i)
	{
		float a = q[i].angle;
		float r, x = q[i].dir[0], y = q[i].dir[1], z = q[i].dir[2];
		float len2 = x * x + y * y + z * z;
		dx[i] = x; dy[i] = y; dz[i] = z;
		if (x < gmin[0]) gmin[0] = x; else if (x > gmax[0]) gmax[0] = x;
		if (y < gmin[1]) gmin[1] = y; else if (y > gmax[1]) gmax[1] = y;
		if (z < gmin[2]) gmin[2] = z; else if (z > gmax[2]) gmax[2] = z;
		ang[i] = a;
		if (a < (float)M_PI)
		{
			double ca = cos ((double)a);
			double sa = sin ((double)a);
			cos_a[i] = ca;
			sin_a[i] = sa;
			ca_f[i] = (float)ca;
			sa_f[i] = (float)sa;
			r = (fabsf (len2 - 1.0f) <= 1e-4f) ? (2.0f * (float)sin ((double)a * 0.5) + 1e-3f) : 1e6f;
		}
		else
		{
			cos_a[i] = -1.0;
			sin_a[i] = 0.0;
			ca_f[i] = -1.0f;
			sa_f[i] = 0.0f;
			r = 1e6f;
		}
		bminx[i] = x - r; bmaxx[i] = x + r;
		bminy[i] = y - r; bmaxy[i] = y + r;
		bminz[i] = z - r; bmaxz[i] = z + r;
	}

	span[0] = gmax[0] - gmin[0];
	span[1] = gmax[1] - gmin[1];
	span[2] = gmax[2] - gmin[2];
	if (span[0] <= span[1] && span[0] <= span[2])
	{
		ax0 = 1; ax1 = 2;
	}
	else if (span[1] <= span[0] && span[1] <= span[2])
	{
		ax0 = 0; ax1 = 2;
	}
	else
	{
		ax0 = 0; ax1 = 1;
	}
	gmin0 = gmin[ax0];
	gmin1 = gmin[ax1];
	inv0 = (span[ax0] > 1e-4f) ? (8.0f / span[ax0]) : 0.0f;
	inv1 = (span[ax1] > 1e-4f) ? (8.0f / span[ax1]) : 0.0f;

	for (i = 0; i < 64; ++i)
	{
		tile_head[i] = -1;
		tile_maxlevel[i] = -1;
	}

	for (i = 0; i < n; ++i)
	{
		const float dxi = dx[i], dyi = dy[i], dzi = dz[i];
		const float ai = ang[i], cafi = ca_f[i], safi = sa_f[i];
		const float x0 = bminx[i], y0 = bminy[i], z0 = bminz[i];
		const float x1 = bmaxx[i], y1 = bmaxy[i], z1 = bmaxz[i];
		const float lo0 = (ax0 == 0) ? x0 : ((ax0 == 1) ? y0 : z0);
		const float hi0 = (ax0 == 0) ? x1 : ((ax0 == 1) ? y1 : z1);
		const float lo1 = (ax1 == 1) ? y0 : z0;
		const float hi1 = (ax1 == 1) ? y1 : z1;
		int c0 = (int)floorf ((lo0 - gmin0) * inv0);
		int c1 = (int)floorf ((hi0 - gmin0) * inv0);
		int r0 = (int)floorf ((lo1 - gmin1) * inv1);
		int r1 = (int)floorf ((hi1 - gmin1) * inv1);
		int ntiles, assigned = 0;

		if (c0 < 0) c0 = 0; else if (c0 > 7) c0 = 7;
		if (c1 < 0) c1 = 0; else if (c1 > 7) c1 = 7;
		if (r0 < 0) r0 = 0; else if (r0 > 7) r0 = 7;
		if (r1 < 0) r1 = 0; else if (r1 > 7) r1 = 7;
		ntiles = (c1 - c0 + 1) * (r1 - r0 + 1);

		if (ntiles <= 16)
		{
			int rr, cc;
			if (big_maxlevel >= 0)
			{
				for (k = num_big - 1; k >= 0; --k)
				{
					float sum;
					j = big_ents[k];
					if (q[j].level < assigned)
						continue;
					if (x1 < bminx[j] || x0 > bmaxx[j] ||
						y1 < bminy[j] || y0 > bmaxy[j] ||
						z1 < bminz[j] || z0 > bmaxz[j])
						continue;
					sum = ai + ang[j];
					if (!(sum >= (float)M_PI))
					{
						float dot = dxi * dx[j] + dyi * dy[j] + dzi * dz[j];
						float cos_sum_f = cafi * ca_f[j] - safi * sa_f[j];
						if (dot <= cos_sum_f - 1e-4f)
							continue;
						if (dot < cos_sum_f + 1e-4f)
						{
							double cos_sum = cos_a[i] * cos_a[j] - sin_a[i] * sin_a[j];
							if ((double)dot <= cos_sum - 1e-6)
								continue;
							if ((double)dot <= cos_sum + 1e-6 && !(dot > cos (sum)))
								continue;
						}
					}
					assigned = q[j].level + 1;
				}
			}
			for (rr = r0; rr <= r1; ++rr)
			{
				int row = rr << 3;
				for (cc = c0; cc <= c1; ++cc)
				{
					int t = row + cc;
					if (tile_maxlevel[t] < assigned)
						continue;
					for (k = tile_head[t]; k >= 0; k = node_next[k])
					{
						float sum;
						j = node_ent[k];
						if (q[j].level < assigned)
							continue;
						if (x1 < bminx[j] || x0 > bmaxx[j] ||
							y1 < bminy[j] || y0 > bmaxy[j] ||
							z1 < bminz[j] || z0 > bmaxz[j])
							continue;
						sum = ai + ang[j];
						if (!(sum >= (float)M_PI))
						{
							float dot = dxi * dx[j] + dyi * dy[j] + dzi * dz[j];
							float cos_sum_f = cafi * ca_f[j] - safi * sa_f[j];
							if (dot <= cos_sum_f - 1e-4f)
								continue;
							if (dot < cos_sum_f + 1e-4f)
							{
								double cos_sum = cos_a[i] * cos_a[j] - sin_a[i] * sin_a[j];
								if ((double)dot <= cos_sum - 1e-6)
									continue;
								if ((double)dot <= cos_sum + 1e-6 && !(dot > cos (sum)))
									continue;
							}
						}
						assigned = q[j].level + 1;
						if (assigned > tile_maxlevel[t])
							break;
					}
				}
			}
		}
		else
		{
			for (j = i - 1; j >= 0; --j)
			{
				float sum;
				if (q[j].level < assigned)
					continue;
				if (x1 < bminx[j] || x0 > bmaxx[j] ||
					y1 < bminy[j] || y0 > bmaxy[j] ||
					z1 < bminz[j] || z0 > bmaxz[j])
					continue;
				sum = ai + ang[j];
				if (!(sum >= (float)M_PI))
				{
					float dot = dxi * dx[j] + dyi * dy[j] + dzi * dz[j];
					float cos_sum_f = cafi * ca_f[j] - safi * sa_f[j];
					if (dot <= cos_sum_f - 1e-4f)
						continue;
					if (dot < cos_sum_f + 1e-4f)
					{
						double cos_sum = cos_a[i] * cos_a[j] - sin_a[i] * sin_a[j];
						if ((double)dot <= cos_sum - 1e-6)
							continue;
						if ((double)dot <= cos_sum + 1e-6 && !(dot > cos (sum)))
							continue;
					}
				}
				assigned = q[j].level + 1;
				if (assigned > maxlevel)
					break;
			}
		}

		q[i].level = assigned;
		if (assigned > maxlevel)
			maxlevel = assigned;

		if (ntiles <= 16 && num_nodes + ntiles <= MAX_SHADOWQ * 16)
		{
			int rr, cc;
			for (rr = r0; rr <= r1; ++rr)
			{
				int row = rr << 3;
				for (cc = c0; cc <= c1; ++cc)
				{
					int t = row + cc;
					node_ent[num_nodes] = i;
					node_next[num_nodes] = tile_head[t];
					tile_head[t] = num_nodes++;
					if (assigned > tile_maxlevel[t])
						tile_maxlevel[t] = assigned;
				}
			}
		}
		else
		{
			big_ents[num_big++] = i;
			if (assigned > big_maxlevel)
				big_maxlevel = assigned;
		}
	}
	return maxlevel;
}

typedef struct
{
	entity_t	*ent;
	aliashdr_t	*hdr;
	lerpdata_t	lerp;
	float		width;
	float		color[4];
} outline_inst_rec_t;

typedef struct
{
	int level, first, count, rec;
} outline_inst_run_t;

static outline_inst_rec_t r_outline_inst_recs[MAX_ALIAS_INSTANCES];
static outline_inst_run_t r_outline_inst_runs[MAX_ALIAS_INSTANCES];

static int R_CompareOutlineInst (const void *a, const void *b)
{
	const outline_inst_rec_t *ra = &r_outline_inst_recs[*(const int *)a];
	const outline_inst_rec_t *rb = &r_outline_inst_recs[*(const int *)b];
	if (ra->ent->model != rb->ent->model)
		return ra->ent->model < rb->ent->model ? -1 : 1;
	if (ra->lerp.pose1 != rb->lerp.pose1)
		return ra->lerp.pose1 - rb->lerp.pose1;
	if (ra->lerp.pose2 != rb->lerp.pose2)
		return ra->lerp.pose2 - rb->lerp.pose2;
	return *(const int *)a - *(const int *)b;
}

static qboolean R_CanInstanceDeferredAliasOutline (entity_t *e)
{
	aliashdr_t *hdr;

	if (!e || !e->model || e->model->type != mod_alias ||
		!e->model->meshvbo || !e->model->meshindexesvbo)
		return false;
	// The mask must land on the fill's exact depth. The instanced program
	// transforms by a CPU-built instance matrix and the regular one by the
	// matrix stack; their rounding differs, so a mask over a regular fill
	// fails GL_LEQUAL in patches and the ring leaks across the body.
	if (!e->alias_outline_instfill)
		return false;
	if (e->model == cl.viewent.model || (e->model->flags & (MF_HOLEY | MOD_NOOUTLINE)))
		return false;
	if (e->csqc_renderflags & (CSQC_RENDER_AXIS | CSQC_RENDER_DEPTHHACK | CSQC_RENDER_MIRRORED))
		return false;
	if (!strcmp (e->model->name, "progs/eyes.mdl"))
		return false;
	hdr = (aliashdr_t *)Mod_Extradata (e->model);
	if (!hdr || hdr->nextsurface || hdr->poseverttype != PV_QUAKE1 ||
		hdr->numbones > 0 || hdr->numindexes <= 0)
		return false;
	return true;
}

// Wave-batched instanced replay for contiguous runs of plain MDL deferred
// outlines. Overlapping entities land in strictly ordered waves (each with its
// own stencil ref) via conservative view-cone overlap, while disjoint entities
// in the same wave share one stencil ref, one MASK/RING state switch, and
// instance identical (model, pose1, pose2) draws together.
static int R_DrawDeferredAliasOutlinesInstancedRun (int start, int count, GLboolean cull, const GLboolean *colormask, qboolean *lean_bound, GLuint *program)
{
	const aliasglsl_t *glsl = &r_alias_inst_glsl;
	int consumed, i, j, k, m = 0, maxlevel, level, nruns = 0, ndata = 0;
	int wave_start[MAX_ALIAS_INSTANCES], wave_end[MAX_ALIAS_INSTANCES];
	float tanHalfFov = 0.0f;
	qboolean use_minpx = r_outline_minpixels.value > 0.0f;
	qboolean use_bounds_fade = R_IsOutlineBoundsFadeEnabled ();
	GLuint last_ebo = 0;

	if (!r_alias_outline_unique || !gl_alias_instancing.value || !glsl->program ||
		glsl->isOutlinePassLoc == -1 || !gl_bmodel_instancing_able ||
		r_outline.value <= 0.0f || (r_teleport_view && r_telestyle_detail.value < 2))
		return 0;

	if (count > MAX_ALIAS_INSTANCES)
		count = MAX_ALIAS_INSTANCES;
	for (consumed = 0; consumed < count; ++consumed)
	{
		if (!R_CanInstanceDeferredAliasOutline (r_deferred_alias_outlines[start + consumed]))
			break;
	}
	if (!consumed)
		return 0;

	if (use_minpx)
		tanHalfFov = tan (DEG2RAD (r_refdef.fov_y) * 0.5f);

	for (i = 0; i < consumed; ++i)
	{
		entity_t *e = r_deferred_alias_outlines[start + i];
		aliashdr_t *hdr = (aliashdr_t *)Mod_Extradata (e->model);
		lerpdata_t lerpdata;
		float width, distfade = 1.0f, boundsfade = 1.0f, alpha, maxscale, rad;
		outline_inst_rec_t *rec;

		currententity = e;
		R_SetupAliasFrame (hdr, e, &lerpdata);
		R_SetupEntityTransform (e, &lerpdata);
		if (R_CullModelForEntityTransform (e, lerpdata.origin, lerpdata.angles))
			continue;

		width = R_CalculateAliasModelOutlineWidth (hdr, e, &lerpdata, false, false);
		if (width <= 0.0f)
			continue;

		if (use_minpx)
		{
			vec3_t delta;
			float depth;
			VectorSubtract (lerpdata.origin, r_refdef.vieworg, delta);
			depth = DotProduct (delta, vpn);
			if (depth > 1.0f && tanHalfFov > 0.0f)
			{
				float px = width * (float)r_refdef.vrect.height / (2.0f * depth * tanHalfFov);
				if (px <= r_outline_minpixels.value)
					continue;
				distfade = CLAMP (0.0f,
					(px - r_outline_minpixels.value) / (3.0f * r_outline_minpixels.value), 1.0f);
				distfade = distfade * distfade * distfade *
					(distfade * (distfade * 6.0f - 15.0f) + 10.0f);
			}
		}

		if (use_bounds_fade)
		{
			boundsfade = R_GetEntityBoundsFadeFactor (e);
			if (boundsfade <= 0.0f)
				continue;
		}

		alpha = (r_drawflat_cheatsafe || r_lightmap_cheatsafe) ? 1.0f : ENTALPHA_DECODE(e->alpha);
		rec = &r_outline_inst_recs[m];
		rec->ent = e;
		rec->hdr = hdr;
		rec->lerp = lerpdata;
		rec->width = width;
		rec->color[0] = 0.0f;
		rec->color[1] = 0.0f;
		rec->color[2] = 0.0f;
		rec->color[3] = alpha;

		if (!strcmp (e->model->name, "progs/flag.mdl") && e->skinnum == 0)
		{
			rec->color[0] = 1.0f;
			rec->color[3] = 0.2f;
		}
		else if (!strcmp (e->model->name, "progs/flag.mdl") && e->skinnum == 1)
		{
			rec->color[2] = 1.0f;
			rec->color[3] = 0.2f;
		}
		else if (!strcmp (e->model->name, "progs/quaddama.mdl"))
		{
			rec->color[2] = 1.0f;
			rec->color[3] = 0.2f;
		}
		else if (!strcmp (e->model->name, "progs/invulner.mdl"))
		{
			rec->color[0] = 1.0f;
			rec->color[3] = 0.2f;
		}
		else if (!strcmp (e->model->name, "progs/invisibl.mdl"))
		{
			rec->color[0] = 191.0f / 255.0f;
			rec->color[1] = 160.0f / 255.0f;
			rec->color[2] = 2.0f / 255.0f;
			rec->color[3] = 0.2f;
		}
		rec->color[3] *= distfade * boundsfade;

		maxscale = q_max (hdr->scale[0], q_max (hdr->scale[1], hdr->scale[2]));
		rad = R_ShadowModelRadius (e->model) + width * maxscale;
		if (e->netstate.scale != ENTSCALE_DEFAULT)
		{
			float sf = (float)e->netstate.scale / (float)ENTSCALE_DEFAULT;
			float maxz = q_max (fabsf (e->model->mins[2]), fabsf (e->model->maxs[2]));
			if (sf <= 0.0f)
				sf = 1.0f;
			rad = rad * sf + maxz * fabsf (1.0f - sf);
		}
		rad += 2.0f;
		r_shadowq[m].index = m;
		R_ShadowConeFromSphere (&r_shadowq[m], lerpdata.origin, rad);
		m++;
	}

	if (!m)
		return consumed;

	maxlevel = R_ShadowAssignLevels (r_shadowq, m);

	{
		static int lvl_head[MAX_ALIAS_INSTANCES];
		static int lvl_next[MAX_ALIAS_INSTANCES];
		for (level = 0; level <= maxlevel; ++level)
			lvl_head[level] = -1;
		for (i = m - 1; i >= 0; --i)
		{
			int lv = r_shadowq[i].level;
			lvl_next[i] = lvl_head[lv];
			lvl_head[lv] = i;
		}
		for (level = 0; level <= maxlevel; ++level)
		{
			int wm = 0;

			wave_start[level] = nruns;
			for (i = lvl_head[level]; i >= 0; i = lvl_next[i])
				r_shadowq_sorted[wm++] = i;
#define R_OUTLINE_INST_LT(a, b) (R_CompareOutlineInst (&(a), &(b)) < 0)
			Q_QSORT_ARRAY (int, r_shadowq_sorted, wm, R_OUTLINE_INST_LT);
#undef R_OUTLINE_INST_LT

			for (i = 0; i < wm; i = j)
			{
				const outline_inst_rec_t *first = &r_outline_inst_recs[r_shadowq_sorted[i]];
				outline_inst_run_t *run;

				for (j = i + 1; j < wm; ++j)
				{
					const outline_inst_rec_t *cur = &r_outline_inst_recs[r_shadowq_sorted[j]];
					if (cur->ent->model != first->ent->model ||
						cur->lerp.pose1 != first->lerp.pose1 ||
						cur->lerp.pose2 != first->lerp.pose2)
						break;
				}
				run = &r_outline_inst_runs[nruns++];
				run->level = level;
				run->first = ndata;
				run->count = j - i;
				run->rec = r_shadowq_sorted[i];
				for (k = i; k < j; ++k)
				{
					const outline_inst_rec_t *rec = &r_outline_inst_recs[r_shadowq_sorted[k]];
					alias_inst_data_t *dst = &r_alias_inst_data[ndata++];
					alias_inst_rec_t fill;

					memset (&fill, 0, sizeof(fill));
					fill.ent = rec->ent;
					fill.model = rec->ent->model;
					fill.lerp = rec->lerp;
					VectorCopy (rec->hdr->scale, fill.scale);
					VectorCopy (rec->hdr->scale_origin, fill.scale_origin);
					R_AliasInst_BuildMatrix (&fill, dst->matrix);
					dst->light[0] = rec->color[0];
					dst->light[1] = rec->color[1];
					dst->light[2] = rec->color[2];
					dst->light[3] = rec->color[3];
					dst->shade_blend[0] = rec->width;
					dst->shade_blend[1] = 0.0f;
					dst->shade_blend[2] = 0.0f;
					dst->shade_blend[3] = rec->lerp.pose1 == rec->lerp.pose2 ? 0.0f : rec->lerp.blend;
				}
			}
			wave_end[level] = nruns;
		}
	}

	if (!R_AliasInst_Upload (ndata))
		return 0;

	if (*lean_bound)
	{
		R_EndDeferredAliasOutlineLean ();
		*lean_bound = false;
		*program = 0;
	}

	glPushAttrib (GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT |
		GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);
	glEnable (GL_DEPTH_TEST);
	glEnable (GL_STENCIL_TEST);
	glDepthFunc (GL_LEQUAL);
	glDepthMask (GL_FALSE);
	glBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	GL_UseProgramFunc (glsl->program);
	R_AliasInst_BeginAttribs ();

	for (level = 0; level <= maxlevel; ++level)
	{
		int rs = wave_start[level], re = wave_end[level];
		if (rs >= re)
			continue;

		if (level > 0 || start > 0)
		{
			if (++r_alias_outline_ref > r_alias_outline_refmask)
			{
				R_ClearAliasOutlineStencil (r_alias_outline_refmask);
				r_alias_outline_ref = 1;
			}
		}

		// MASK pass for the entire non-overlapping wave
		if (cull)
			glEnable (GL_CULL_FACE);
		else
			glDisable (GL_CULL_FACE);
		glCullFace (GL_BACK);
		glDisable (GL_BLEND);
		glColorMask (GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
		glStencilFunc (GL_ALWAYS, (GLint)r_alias_outline_ref, (GLint)r_alias_outline_refmask);
		glStencilOp (GL_KEEP, GL_KEEP, GL_REPLACE);
		glStencilMask (r_alias_outline_refmask);
		GL_Uniform1iFunc (glsl->isOutlinePassLoc, 2);

		for (i = rs; i < re; ++i)
		{
			const outline_inst_run_t *run = &r_outline_inst_runs[i];
			const outline_inst_rec_t *rec = &r_outline_inst_recs[run->rec];

			R_AliasInst_BindAttribs (rec->ent->model, rec->hdr, &rec->lerp, run->first, &last_ebo);
			if (GL_DrawElementsInstancedBaseInstanceFunc)
				GL_DrawElementsInstancedBaseInstanceFunc (GL_TRIANGLES, rec->hdr->numindexes, GL_UNSIGNED_SHORT,
					rec->ent->model->meshindexesvboptr + rec->hdr->eboofs, run->count, (GLuint)run->first);
			else
				GL_DrawElementsInstancedFunc (GL_TRIANGLES, rec->hdr->numindexes, GL_UNSIGNED_SHORT,
					rec->ent->model->meshindexesvboptr + rec->hdr->eboofs, run->count);
			rs_aliaspolys += rec->hdr->numtris * run->count;
			rs_aliaspasses += rec->hdr->numtris * run->count;
		}

		// RING pass for the entire non-overlapping wave
		glColorMask (colormask[0], colormask[1], colormask[2], colormask[3]);
		glStencilFunc (GL_NOTEQUAL, (GLint)r_alias_outline_ref, (GLint)r_alias_outline_refmask);
		glStencilOp (GL_KEEP, GL_KEEP, GL_KEEP);
		glStencilMask (0x00);
		glEnable (GL_BLEND);
		glEnable (GL_CULL_FACE);
		glCullFace (GL_FRONT);
		GL_Uniform1iFunc (glsl->isOutlinePassLoc, 1);

		for (i = re - 1; i >= rs; --i)
		{
			const outline_inst_run_t *run = &r_outline_inst_runs[i];
			const outline_inst_rec_t *rec = &r_outline_inst_recs[run->rec];

			if (re - rs > 1)
				R_AliasInst_BindAttribs (rec->ent->model, rec->hdr, &rec->lerp, run->first, &last_ebo);
			if (GL_DrawElementsInstancedBaseInstanceFunc)
				GL_DrawElementsInstancedBaseInstanceFunc (GL_TRIANGLES, rec->hdr->numindexes, GL_UNSIGNED_SHORT,
					rec->ent->model->meshindexesvboptr + rec->hdr->eboofs, run->count, (GLuint)run->first);
			else
				GL_DrawElementsInstancedFunc (GL_TRIANGLES, rec->hdr->numindexes, GL_UNSIGNED_SHORT,
					rec->ent->model->meshindexesvboptr + rec->hdr->eboofs, run->count);
			rs_aliaspolys += rec->hdr->numtris * run->count;
			rs_aliaspasses += rec->hdr->numtris * run->count;
		}
	}

	GL_Uniform1iFunc (glsl->isOutlinePassLoc, 0);
	R_AliasInst_Unbind ();
	glCullFace (GL_BACK);
	glPopAttrib ();

	// Match R_EndDeferredAliasOutlineLean cleanup for later passes.
	glTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glHint (GL_PERSPECTIVE_CORRECTION_HINT, GL_NICEST);
	glShadeModel (GL_FLAT);
	glDepthMask (GL_TRUE);
	glDisable (GL_BLEND);
	glColor3f (1, 1, 1);

	return consumed;
}

// Footprint cone for a queued alias shadow. T(o) T(0,0,-lh) S T(0,0,lh) R v
// squashes after rotating, in world axes, so bound the turned model box. The
// model bounds span every pose, so any frame of the animation fits.
static void R_AliasShadowCone (shadowq_entry_t *q, const alias_shadow_rec_t *rec)
{
	const qmodel_t *m = rec->ent->model;
	const float *o = rec->lerp.origin, *a = rec->lerp.angles;
	vec3_t bmin, bmax;
	int k;

	if (!a[0] && !a[2])
	{	// yaw only: glRotatef (yaw, 0, 0, 1) turns the box about z
		float yaw = DEG2RAD (a[1]), c = cos (yaw), s = sin (yaw);
		float cx = 0.5f * (m->mins[0] + m->maxs[0]), cy = 0.5f * (m->mins[1] + m->maxs[1]);
		float hx = 0.5f * (m->maxs[0] - m->mins[0]), hy = 0.5f * (m->maxs[1] - m->mins[1]);
		float wx = o[0] + c * cx - s * cy, wy = o[1] + s * cx + c * cy;
		float ex = fabs (c) * hx + fabs (s) * hy, ey = fabs (s) * hx + fabs (c) * hy;

		bmin[0] = wx - ex; bmax[0] = wx + ex;
		bmin[1] = wy - ey; bmax[1] = wy + ey;
		bmin[2] = o[2] + m->mins[2]; bmax[2] = o[2] + m->maxs[2];
	}
	else
	{
		float r = R_ShadowModelRadius (m);

		for (k = 0; k < 3; ++k)
		{
			bmin[k] = o[k] - r;
			bmax[k] = o[k] + r;
		}
	}
	R_ShadowConeFromBox (q, bmin, bmax, o[2] - rec->lheight);
}

// Footprint cone for a queued brush shadow (see R_ShadowConeFromSphere).
static void R_BrushShadowCone (shadowq_entry_t *q, const brushshadow_rec_t *rec)
{
	const entity_t *e = rec->e;

	if (e->netstate.scale != ENTSCALE_DEFAULT)
	{	// R_RotateForEntity rescales and shifts it; just keep it in order
		q->dir[0] = q->dir[1] = 0.0f; q->dir[2] = 1.0f;
		q->angle = M_PI;
	}
	else if (!e->angles[0] && !e->angles[2])
	{	// T(o) Rz(yaw) T(0,0,-lh) S T(0,0,lh): squash the model-space bounds
		// about z = -lh, then turn the flat footprint by yaw
		const float skx = BRUSH_SHADOW_SKEW_X, sky = BRUSH_SHADOW_SKEW_Y;
		const float *mn = e->model->mins, *mx = e->model->maxs;
		float zlo = mn[2] + rec->lheight, zhi = mx[2] + rec->lheight;
		float x0 = mn[0] + q_min (skx * zlo, skx * zhi), x1 = mx[0] + q_max (skx * zlo, skx * zhi);
		float y0 = mn[1] + q_min (sky * zlo, sky * zhi), y1 = mx[1] + q_max (sky * zlo, sky * zhi);
		float yaw = DEG2RAD (e->angles[1]), c = cos (yaw), s = sin (yaw);
		float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1), hx = 0.5f * (x1 - x0), hy = 0.5f * (y1 - y0);
		vec3_t wc;

		wc[0] = e->origin[0] + c * cx - s * cy;
		wc[1] = e->origin[1] + s * cx + c * cy;
		wc[2] = e->origin[2] - rec->lheight + BRUSH_SHADOW_HEIGHT;
		R_ShadowConeFromSphere (q, wc, sqrt (hx * hx + hy * hy) + 1.0f);
	}
	else
	{	// rotated: T(o) R T(0,0,-lh) S T(0,0,lh) squashes inside the rotated
		// frame, so bound the squashed model by a sphere around the origin
		float r = R_ShadowModelRadius (e->model), lh = fabs (rec->lheight);
		float hx = r * (1.0f + fabs (BRUSH_SHADOW_SKEW_X)) + fabs (BRUSH_SHADOW_SKEW_X) * lh;
		float hy = r * (1.0f + fabs (BRUSH_SHADOW_SKEW_Y)) + fabs (BRUSH_SHADOW_SKEW_Y) * lh;
		float hz = lh + BRUSH_SHADOW_HEIGHT;

		R_ShadowConeFromSphere (q, e->origin, sqrt (hx * hx + hy * hy + hz * hz) + 1.0f);
	}
}

static void R_FlushShadowQueue (void);

// A full queue draws everything queued so far first, so order is preserved.
static void R_ShadowQueueMakeRoom (void)
{
	if (r_num_shadowq >= MAX_SHADOWQ || r_num_alias_shadows >= MAX_SHADOWQ ||
		r_num_brush_shadows >= MAX_SHADOWQ)
		R_FlushShadowQueue ();
}

void GL_DrawAliasShadow (entity_t *e)
{
	alias_shadow_rec_t local, *rec = &local;
	shadowq_entry_t *q;

	if (!r_shadowq_collecting)
	{
		if (GL_PrepareAliasShadow (e, rec))
			GL_DrawAliasShadowPrepared (rec);
		return;
	}

	R_ShadowQueueMakeRoom ();
	rec = &r_alias_shadow_recs[r_num_alias_shadows];
	if (!GL_PrepareAliasShadow (e, rec))
		return;
	q = &r_shadowq[r_num_shadowq];
	q->index = r_num_alias_shadows++;
	q->kind = SHADOWQ_ALIAS;
	if (r_shadowq_instancing && GL_AliasShadowInstanceable (rec))
	{
		q->kind = SHADOWQ_ALIAS_INST;
		rec->skin = R_AliasShadowSkin (rec->ent, rec->hdr);
	}
	rec->order = r_num_shadowq++;
	R_AliasShadowCone (q, rec);
}

qboolean R_QueueBrushShadow (const brushshadow_rec_t *rec)
{
	shadowq_entry_t *q;

	if (!r_shadowq_collecting)
		return false;
	R_ShadowQueueMakeRoom ();
	r_brush_shadow_recs[r_num_brush_shadows] = *rec;
	q = &r_shadowq[r_num_shadowq++];
	q->kind = SHADOWQ_BRUSH;
	q->index = r_num_brush_shadows++;
	R_BrushShadowCone (q, rec);
	return true;
}

void R_BeginShadowQueue (void)
{
	r_num_shadowq = r_num_alias_shadows = r_num_brush_shadows = 0;
	r_shadowq_collecting = true;
	r_shadowq_instancing = (gl_alias_instancing.value && r_alias_inst_glsl.program &&
		gl_bmodel_instancing_able) || R_BrushShadowInst_Available ();
}

// Instance matrix for one shadow: the fill matrix squashed by the same
// T(origin) T(0,0,-lheight) shadowmatrix T(0,0,lheight) chain as the immediate path.
static void GL_AliasShadowInstanceMatrix (const alias_shadow_rec_t *rec, float *out)
{
	alias_inst_rec_t fill;
	float model[16], proj[16], col3[4];
	const float *s = r_alias_shadowmatrix;
	const float *o = rec->lerp.origin;
	float a[3], b[3];
	int c, r;

	memset (&fill, 0, sizeof(fill));
	fill.ent = rec->ent;
	fill.model = rec->ent->model;
	fill.lerp = rec->lerp;
	VectorCopy (rec->hdr->scale, fill.scale);
	VectorCopy (rec->hdr->scale_origin, fill.scale_origin);
	R_AliasInst_BuildMatrix (&fill, model);

	// proj = T(a) * S * T(b), a = origin - lheight*z, b = lheight*z - origin
	a[0] = o[0]; a[1] = o[1]; a[2] = o[2] - rec->lheight;
	b[0] = -o[0]; b[1] = -o[1]; b[2] = rec->lheight - o[2];
	for (r = 0; r < 4; ++r)
		col3[r] = s[0*4+r]*b[0] + s[1*4+r]*b[1] + s[2*4+r]*b[2] + s[3*4+r];
	for (c = 0; c < 4; ++c)
	{
		const float *sc = (c == 3) ? col3 : &s[c*4];
		for (r = 0; r < 3; ++r)
			proj[c*4+r] = sc[r] + a[r] * sc[3];
		proj[c*4+3] = sc[3];
	}

	for (c = 0; c < 4; ++c)
		for (r = 0; r < 4; ++r)
			out[c*4+r] = proj[0*4+r]*model[c*4+0] + proj[1*4+r]*model[c*4+1] +
				proj[2*4+r]*model[c*4+2] + proj[3*4+r]*model[c*4+3];
}

static void R_DrawShadowQueueEntry (const shadowq_entry_t *q, qboolean *brushstate)
{
	if (q->kind == SHADOWQ_BRUSH)
	{
		if (!*brushstate)
			GL_BrushShadowBeginState ();
		*brushstate = true;
		currententity = r_brush_shadow_recs[q->index].e;
		GL_DrawBrushShadowPrepared (&r_brush_shadow_recs[q->index]);
		return;
	}
	if (*brushstate)
		GL_BrushShadowEndState ();
	*brushstate = false;
	currententity = r_alias_shadow_recs[q->index].ent;
	GL_DrawAliasShadowPrepared (&r_alias_shadow_recs[q->index]);
}

typedef struct
{
	int level, first, count, entry;	// entry: shadowq index of the run's first shadow
} shadowq_run_t;

typedef struct
{
	int level, first, count, entry;	// entry: shadowq index of the run's first shadow
	GLuint ebo;
	int numindexes;
} bshadowq_run_t;

static shadowq_run_t r_shadowq_runs[MAX_SHADOWQ];
static bshadowq_run_t r_bshadowq_runs[MAX_SHADOWQ];
static bshadow_inst_data_t r_bshadow_inst_data[MAX_SHADOWQ];
static int r_num_bshadowq_runs;
static int r_bshadowq_wave_start[MAX_SHADOWQ], r_bshadowq_wave_end[MAX_SHADOWQ];
static int r_ashadowq_wave_start[MAX_SHADOWQ], r_ashadowq_wave_end[MAX_SHADOWQ];
static qboolean r_bshadowq_keep_open[MAX_SHADOWQ];
static qboolean r_ashadowq_keep_open[MAX_SHADOWQ];
static qboolean r_bshadowq_bound;
static qboolean r_ashadowq_bound;
static GLuint r_bshadowq_last_ebo;
static GLuint r_ashadowq_last_ebo;
static int r_ashadowq_last_use_at;
static qboolean r_shadowq_batched[MAX_SHADOWQ];

static int R_CompareBrushShadows (const void *a, const void *b)
{
	const brushshadow_rec_t *ra = &r_brush_shadow_recs[r_shadowq[*(const int *)a].index];
	const brushshadow_rec_t *rb = &r_brush_shadow_recs[r_shadowq[*(const int *)b].index];
	if (ra->e->model != rb->e->model)
		return ra->e->model < rb->e->model ? -1 : 1;
	return *(const int *)a - *(const int *)b;
}

// Instance matrix for one brush shadow: exact match to GL_DrawBrushShadowPrepared's
// R_RotateForEntity * T(0,0,-lheight) * r_brush_shadowmatrix * T(0,0,lheight).
static void GL_BrushShadowInstanceMatrix (const brushshadow_rec_t *rec, float *out)
{
	entity_t *e = rec->e;
	vec3_t forward, right, up, origin;
	float scale = 1.0f, zofs = 0.0f;
	float model[16], sx, sy, vs, h, L, tx, ty, tz;
	int r;

	VectorCopy (e->origin, origin);
	if (e->angles[0] || e->angles[1] || e->angles[2])
	{
		vec3_t angles;
		VectorCopy (e->angles, angles);
		angles[PITCH] = -angles[PITCH];
		AngleVectors (angles, forward, right, up);
	}
	else
	{
		forward[0] = 1; forward[1] = 0; forward[2] = 0;
		right[0]   = 0; right[1]  = -1; right[2]   = 0;
		up[0]      = 0; up[1]     =  0; up[2]      = 1;
	}

	if (e->netstate.scale != ENTSCALE_DEFAULT)
	{
		scale = ENTSCALE_DECODE(e->netstate.scale);
		switch ((e->netstate.drawflags >> 5) & 3)
		{
		case 0: zofs = (e->model->mins[2] + e->model->maxs[2]) * 0.5f * (1.0f - scale); break;
		case 1: zofs = e->model->mins[2] * (1.0f - scale); break;
		case 2: zofs = e->model->maxs[2] * (1.0f - scale); break;
		default: break;
		}
		if (zofs != 0.0f)
		{
			origin[0] += up[0] * zofs;
			origin[1] += up[1] * zofs;
			origin[2] += up[2] * zofs;
		}
	}

	model[0]  =  forward[0] * scale; model[1]  =  forward[1] * scale; model[2]  =  forward[2] * scale; model[3]  = 0.0f;
	model[4]  =   -right[0] * scale; model[5]  =   -right[1] * scale; model[6]  =   -right[2] * scale; model[7]  = 0.0f;
	model[8]  =       up[0] * scale; model[9]  =       up[1] * scale; model[10] =       up[2] * scale; model[11] = 0.0f;
	model[12] =  origin[0];          model[13] =  origin[1];          model[14] =  origin[2];          model[15] = 1.0f;

	// P = T(0,0,-L) * S * T(0,0,L): col0=(1,0,0,0), col1=(0,1,0,0),
	// col2=(sx, sy, vs, 0), col3=(sx*L, sy*L, (vs-1)*L + h, 1).
	L = rec->lheight;
	sx = BRUSH_SHADOW_SKEW_X;
	sy = BRUSH_SHADOW_SKEW_Y;
	vs = BRUSH_SHADOW_VSCALE;
	h = BRUSH_SHADOW_HEIGHT;
	tx = sx * L;
	ty = sy * L;
	tz = (vs - 1.0f) * L + h;

	for (r = 0; r < 4; ++r)
	{
		out[0*4 + r] = model[0*4 + r];
		out[1*4 + r] = model[1*4 + r];
		out[2*4 + r] = model[0*4 + r]*sx + model[1*4 + r]*sy + model[2*4 + r]*vs;
		out[3*4 + r] = model[0*4 + r]*tx + model[1*4 + r]*ty + model[2*4 + r]*tz + model[3*4 + r];
	}
}

// Group each wave's plain MDL shadows (and buffered brush shadows) into runs and
// pack their instance data in wave order. Returns the number of alias runs.
static int R_PackShadowQueueRuns (int n, int maxlevel, int *ndata_out)
{
	int level, i, j, k, m, nruns = 0, ndata = 0;
	int nbruns = 0, nbdata = 0;
	qboolean alias_inst = gl_alias_instancing.value && r_alias_inst_glsl.program &&
		gl_bmodel_instancing_able;
	qboolean brush_inst = R_BrushShadowInst_Available ();

	r_num_bshadowq_runs = 0;
	r_bshadowq_bound = false;
	r_ashadowq_bound = false;
	r_bshadowq_last_ebo = 0;
	r_ashadowq_last_ebo = 0;
	r_ashadowq_last_use_at = -1;
	{
		static int brush_head[MAX_SHADOWQ], brush_next[MAX_SHADOWQ];
		static int alias_head[MAX_SHADOWQ], alias_next[MAX_SHADOWQ];

		for (level = 0; level <= maxlevel; ++level)
		{
			r_bshadowq_keep_open[level] = false;
			r_ashadowq_keep_open[level] = false;
			r_bshadowq_wave_start[level] = r_bshadowq_wave_end[level] = 0;
			r_ashadowq_wave_start[level] = r_ashadowq_wave_end[level] = 0;
			brush_head[level] = -1;
			alias_head[level] = -1;
		}
		for (i = n - 1; i >= 0; --i)
		{
			int lv = r_shadowq[i].level;
			if (brush_inst && r_shadowq[i].kind == SHADOWQ_BRUSH)
			{
				const entity_t *e = r_brush_shadow_recs[r_shadowq[i].index].e;
				if (!(e->csqc_renderflags & CSQC_RENDER_AXIS))
				{
					brush_next[i] = brush_head[lv];
					brush_head[lv] = i;
				}
			}
			else if (alias_inst && r_shadowq[i].kind == SHADOWQ_ALIAS_INST)
			{
				alias_next[i] = alias_head[lv];
				alias_head[lv] = i;
			}
		}

		for (level = 0; level <= maxlevel; ++level)
		{
			r_bshadowq_wave_start[level] = nbruns;
			if (brush_head[level] >= 0)
			{
				for (i = brush_head[level], m = 0; i >= 0; i = brush_next[i])
					r_shadowq_sorted[m++] = i;
#define R_BSHADOW_LT(a, b) (R_CompareBrushShadows (&(a), &(b)) < 0)
				Q_QSORT_ARRAY (int, r_shadowq_sorted, m, R_BSHADOW_LT);
#undef R_BSHADOW_LT
				for (i = 0; i < m; i = j)
				{
					qmodel_t *mod = r_brush_shadow_recs[r_shadowq[r_shadowq_sorted[i]].index].e->model;
					GLuint ebo = 0;
					int numidx = 0;
					bshadowq_run_t *brun;

					for (j = i + 1; j < m && r_brush_shadow_recs[r_shadowq[r_shadowq_sorted[j]].index].e->model == mod; ++j)
						;
					if (!GL_BrushShadowCache_Info (mod, &ebo, &numidx))
						continue;
					brun = &r_bshadowq_runs[nbruns++];
					brun->level = level;
					brun->first = nbdata;
					brun->count = j - i;
					brun->entry = r_shadowq_sorted[i];
					brun->ebo = ebo;
					brun->numindexes = numidx;
					for (k = i; k < j; ++k)
					{
						int qidx = r_shadowq_sorted[k];
						const brushshadow_rec_t *rec = &r_brush_shadow_recs[r_shadowq[qidx].index];
						bshadow_inst_data_t *dst = &r_bshadow_inst_data[nbdata++];
						GL_BrushShadowInstanceMatrix (rec, dst->matrix);
						dst->alpha = rec->alpha;
						r_shadowq_batched[qidx] = true;
					}
				}
			}
			r_bshadowq_wave_end[level] = nbruns;

			r_ashadowq_wave_start[level] = nruns;
			if (alias_head[level] >= 0)
			{
				for (i = alias_head[level], m = 0; i >= 0; i = alias_next[i])
					r_shadowq_sorted[m++] = i;
#define R_ASHADOW_LT(a, b) (R_CompareAliasShadows (&(a), &(b)) < 0)
				Q_QSORT_ARRAY (int, r_shadowq_sorted, m, R_ASHADOW_LT);
#undef R_ASHADOW_LT
				for (i = 0; i < m; i = j)
				{
					alias_shadow_rec_t *first = &r_alias_shadow_recs[r_shadowq[r_shadowq_sorted[i]].index];
					shadowq_run_t *run;

					for (j = i + 1; j < m && GL_AliasShadowSameBatch (first, &r_alias_shadow_recs[r_shadowq[r_shadowq_sorted[j]].index]); ++j)
						;
					run = &r_shadowq_runs[nruns++];
					run->level = level;
					run->first = ndata;
					run->count = j - i;
					run->entry = r_shadowq_sorted[i];
					for (k = i; k < j; ++k)
					{
						alias_shadow_rec_t *rec = &r_alias_shadow_recs[r_shadowq[r_shadowq_sorted[k]].index];
						alias_inst_data_t *data = &r_alias_inst_data[ndata++];

						r_shadowq_batched[r_shadowq_sorted[k]] = true;
						GL_AliasShadowInstanceMatrix (rec, data->matrix);
						data->light[0] = data->light[1] = data->light[2] = 0.0f;
						data->light[3] = rec->alpha;
						data->shade_blend[0] = data->shade_blend[1] = data->shade_blend[2] = 0.0f;
						data->shade_blend[3] = rec->lerp.pose1 == rec->lerp.pose2 ? 0.0f : rec->lerp.blend;
					}
				}
			}
			r_ashadowq_wave_end[level] = nruns;
		}
	}
	if (nbruns)
	{
		if (R_BrushShadowInst_Upload (r_bshadow_inst_data, nbdata))
			r_num_bshadowq_runs = nbruns;
		else
		{
			for (i = 0; i < n; ++i)
				if (r_shadowq[i].kind == SHADOWQ_BRUSH)
					r_shadowq_batched[i] = false;
			for (level = 0; level <= maxlevel; ++level)
				r_bshadowq_wave_start[level] = r_bshadowq_wave_end[level] = 0;
		}
	}
	if (r_num_bshadowq_runs || nruns)
	{
		qboolean has_unbatched[MAX_SHADOWQ];

		for (level = 0; level <= maxlevel; ++level)
			has_unbatched[level] = false;
		for (i = 0; i < n; ++i)
			if (!r_shadowq_batched[i])
				has_unbatched[r_shadowq[i].level] = true;
		for (level = 0; level < maxlevel; ++level)
		{
			qboolean has_alias = (r_ashadowq_wave_end[level] > r_ashadowq_wave_start[level]);
			qboolean next_brush = (r_bshadowq_wave_end[level + 1] > r_bshadowq_wave_start[level + 1]);
			r_bshadowq_keep_open[level] = !has_alias && !has_unbatched[level + 1];
			r_ashadowq_keep_open[level] = !has_unbatched[level + 1] && !next_brush;
		}
	}
	*ndata_out = ndata;
	return nruns;
}

static void R_DrawShadowQueueRuns (int level, int nruns)
{
	static const GLfloat zerotints[3][4] = {{0,0,0,0},{0,0,0,0},{0,0,0,0}};
	const aliasglsl_t *glsl = &r_alias_inst_glsl;
	int i;

	if (r_num_bshadowq_runs)
	{
		int bs = r_bshadowq_wave_start[level], be = r_bshadowq_wave_end[level];
		for (i = bs; i < be; ++i)
		{
			const bshadowq_run_t *brun = &r_bshadowq_runs[i];
			if (!r_shadowq_batched[brun->entry])
				continue;
			if (!r_bshadowq_bound)
			{
				R_BrushShadowInst_Begin ();
				r_bshadowq_bound = true;
				r_bshadowq_last_ebo = 0;
			}
			R_BrushShadowInst_DrawRun (brun->ebo, brun->numindexes, brun->first, brun->count, &r_bshadowq_last_ebo);
		}
		if (r_bshadowq_bound && !r_bshadowq_keep_open[level])
		{
			R_BrushShadowInst_End ();
			r_bshadowq_bound = false;
			r_bshadowq_last_ebo = 0;
		}
	}

	if (nruns)
	{
		int as = r_ashadowq_wave_start[level], ae = r_ashadowq_wave_end[level];
		for (i = as; i < ae; ++i)
		{
			const shadowq_run_t *run = &r_shadowq_runs[i];
			const alias_shadow_rec_t *first;
			int use_at;

			if (!r_ashadowq_bound)
			{
				GL_UseProgramFunc (glsl->program);
				R_AliasInst_BeginAttribs ();
				glDepthMask (GL_FALSE);
				glEnable (GL_BLEND);
				GL_Uniform1iFunc (glsl->useFullbrightTexLoc, 0);
				GL_Uniform1fFunc (glsl->useOverbrightLoc, 0.0f);
				GL_Uniform4fvFunc (glsl->colorTintLoc, 3, zerotints[0]);
				GL_Uniform1iFunc (glsl->fogModeLoc, Fog_GetMode());
				r_ashadowq_bound = true;
				r_ashadowq_last_ebo = 0;
				r_ashadowq_last_use_at = -1;
			}
			first = &r_alias_shadow_recs[r_shadowq[run->entry].index];
			R_AliasInst_BindAttribs (first->ent->model, first->hdr, &first->lerp, run->first, &r_ashadowq_last_ebo);
			GL_SelectTexture (GL_TEXTURE0);
			GL_Bind (first->skin);
			use_at = first->skin != notexture ? 1 : 0;
			if (r_ashadowq_last_use_at != use_at)
			{
				GL_Uniform1iFunc (glsl->useAlphaTestLoc, use_at);
				r_ashadowq_last_use_at = use_at;
			}
			R_AliasInst_DrawElements (first->hdr->numindexes,
				first->ent->model->meshindexesvboptr + first->hdr->eboofs, run->count, run->first);
			rs_aliaspasses += first->hdr->numtris * run->count;
		}
		if (r_ashadowq_bound && !r_ashadowq_keep_open[level])
		{
			R_AliasInst_Unbind ();
			glDisable (GL_BLEND);
			glDepthMask (GL_TRUE);
			r_ashadowq_bound = false;
			r_ashadowq_last_ebo = 0;
			r_ashadowq_last_use_at = -1;
		}
	}
}

static void R_FlushShadowQueue (void)
{
	static int unbatched_brush_head[MAX_SHADOWQ], unbatched_alias_head[MAX_SHADOWQ], unbatched_next[MAX_SHADOWQ];
	entity_t *saved = currententity;
	qboolean brushstate = false;
	int i, level, maxlevel, nruns = 0, ndata = 0, n = r_num_shadowq, num_unbatched = 0;

	if (!n)
		return;
	maxlevel = R_ShadowAssignLevels (r_shadowq, n);
	for (i = 0; i < n; ++i)
		r_shadowq_batched[i] = false;
	if (r_shadowq_instancing)
	{
		nruns = R_PackShadowQueueRuns (n, maxlevel, &ndata);
		if (nruns && !R_AliasInst_Upload (ndata))
		{	// no instance buffer: every shadow takes the immediate path
			nruns = 0;
			for (i = 0; i < n; ++i)
				r_shadowq_batched[i] = false;
			for (level = 0; level <= maxlevel; ++level)
			{
				r_bshadowq_keep_open[level] = false;
				r_ashadowq_keep_open[level] = false;
			}
		}
	}

	for (level = 0; level <= maxlevel; ++level)
	{
		unbatched_brush_head[level] = -1;
		unbatched_alias_head[level] = -1;
	}
	for (i = n - 1; i >= 0; --i)
	{
		if (!r_shadowq_batched[i])
		{
			int lv = r_shadowq[i].level;
			num_unbatched++;
			if (r_shadowq[i].kind == SHADOWQ_BRUSH)
			{
				unbatched_next[i] = unbatched_brush_head[lv];
				unbatched_brush_head[lv] = i;
			}
			else
			{
				unbatched_next[i] = unbatched_alias_head[lv];
				unbatched_alias_head[lv] = i;
			}
		}
	}

	// Wave by wave; inside a wave nothing overlaps, so brush shadows share one
	// state, the rest go one by one, and identical plain MDL shadows instance.
	for (level = 0; level <= maxlevel; ++level)
	{
		if (num_unbatched)
		{
			for (i = unbatched_brush_head[level]; i >= 0; i = unbatched_next[i])
				R_DrawShadowQueueEntry (&r_shadowq[i], &brushstate);
			for (i = unbatched_alias_head[level]; i >= 0; i = unbatched_next[i])
				R_DrawShadowQueueEntry (&r_shadowq[i], &brushstate);
			if (brushstate)
				GL_BrushShadowEndState ();
			brushstate = false;
		}
		R_DrawShadowQueueRuns (level, nruns);
	}
	if (r_bshadowq_bound)
	{
		R_BrushShadowInst_End ();
		r_bshadowq_bound = false;
		r_bshadowq_last_ebo = 0;
	}
	if (r_ashadowq_bound)
	{
		R_AliasInst_Unbind ();
		glDisable (GL_BLEND);
		glDepthMask (GL_TRUE);
		r_ashadowq_bound = false;
		r_ashadowq_last_ebo = 0;
		r_ashadowq_last_use_at = -1;
	}

	r_num_shadowq = r_num_alias_shadows = r_num_brush_shadows = 0;
	currententity = saved;
}

void R_EndShadowQueue (void)
{
	R_FlushShadowQueue ();
	r_shadowq_collecting = false;
}

/*
=================
R_DrawAliasModel_ShowTris -- johnfitz
=================
*/
void R_DrawAliasModel_ShowTris (entity_t *e)
{
	aliashdr_t	*paliashdr;
	lerpdata_t	lerpdata;
	float	fovscale = 1.0f;

	paliashdr = (aliashdr_t *)Mod_Extradata (e->model);
	R_SetupAliasFrame (paliashdr, e, &lerpdata);
	R_SetupEntityTransform (e, &lerpdata);
	if (R_CullModelForEntityTransform(e, lerpdata.origin, lerpdata.angles))
		return;

	if (e == &cl.viewent && r_refdef.basefov > 90.f && cl_gun_fovscale.value)
		fovscale = 1.0f / tan(DEG2RAD(r_refdef.basefov / 2.0)) / cl_gun_fovscale.value;

	glPushMatrix ();
	R_RotateForEntity (lerpdata.origin,lerpdata.angles, e);
	glTranslatef (paliashdr->scale_origin[0] * fovscale, paliashdr->scale_origin[1], paliashdr->scale_origin[2]);
	glScalef (paliashdr->scale[0] * fovscale, paliashdr->scale[1], paliashdr->scale[2]);

	shading = false;
	glColor3f(1,1,1);
	GL_DrawAliasFrame (paliashdr, lerpdata);

	glPopMatrix ();
}
