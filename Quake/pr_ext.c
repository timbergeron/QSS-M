/* vim: set tabstop=4: */
/*
Copyright (C) 1996-1997 Id Software, Inc.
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

//provides a few convienience extensions, primarily builtins, but also autocvars.
//Also note the set+seta features.


#include "quakedef.h"
#include "q_ctype.h"
#include "q_hash.h"
#include "platform.h"
#include "net_curl.h" // woods #uri
#include "descriptions.h"

static float g_menu_vm_scale_override = 0.0f; // woods #spinnymodel
static float PR_GetVMScale(void)
{	//sigh, this is horrible (divides glwidth)
	float s;
	if (g_menu_vm_scale_override > 0.0f) // woods #spinnymodel
		return g_menu_vm_scale_override;
	if (qcvm == &cls.menu_qcvm)
	{
		s = q_min((float)glwidth / 320.0, (float)glheight / 200.0);
		s = CLAMP (1.0, scr_menuscale.value, s);
	}
	else
		s = CLAMP (1.0, scr_sbarscale.value, (float)glwidth / 320.0);
	return s;
}

void PR_UpdateClientUI(void)
{
	float scale = PR_GetVMScale();
	if (qcvm->extglobals.autocvar_vid_conwidth)
		*qcvm->extglobals.autocvar_vid_conwidth = glwidth > 0 ? glwidth / scale : 0;
	if (qcvm->extglobals.autocvar_vid_conheight)
		*qcvm->extglobals.autocvar_vid_conheight = glheight > 0 ? glheight / scale : 0;
}

static qmodel_t *PR_GetVMModel(int modelindex)
{	//some vms intentionally have no model resolver. hand back null so each handler
	//follows its normal invalid-model path rather than dereferencing it.
	return qcvm->GetModel ? qcvm->GetModel(modelindex) : NULL;
}

//menuqc has no server precache list to index, so it keeps its own table of
//model names. handles are 1-based; 0 is invalid. every lookup re-resolves by
//name, so a handle stays valid across Mod_ResetAll() (which resets mod_known,
//including on texture reloads) and reloads the model if its data was flushed.
typedef struct
{
	char name[MAX_QPATH];
} menuqc_model_t;
static menuqc_model_t *menuqc_models;
static size_t menuqc_nummodels;
static size_t menuqc_maxmodels;

static void PR_MenuModels_Clear(void)
{
	free(menuqc_models);
	menuqc_models = NULL;
	menuqc_nummodels = 0;
	menuqc_maxmodels = 0;
}

static int PR_MenuModelIndexForName(const char *name, qboolean queryonly)
{
	qmodel_t *model;
	size_t i;

	if (!name || !*name || strlen(name) >= MAX_QPATH)
		return 0;

	for (i = 0; i < menuqc_nummodels; i++)
		if (!strcmp(menuqc_models[i].name, name))
			return i + 1;

	if (queryonly)
		return 0;

	model = Mod_TryForName(name);
	if (!model)
		return 0;

	if (menuqc_nummodels == menuqc_maxmodels)
	{
		size_t newmax = menuqc_maxmodels?menuqc_maxmodels*2:64;
		menuqc_model_t *newmodels = realloc(menuqc_models, newmax * sizeof(*newmodels));
		if (!newmodels)
			Sys_Error("PR_MenuModelIndexForName: out of memory");
		menuqc_models = newmodels;
		menuqc_maxmodels = newmax;
	}

	q_strlcpy(menuqc_models[menuqc_nummodels].name, name, sizeof(menuqc_models[menuqc_nummodels].name));
	return ++menuqc_nummodels;
}

qmodel_t *PR_MenuModelForIndex(int modelindex)
{
	qmodel_t *model;
	if (modelindex <= 0 || (size_t)modelindex > menuqc_nummodels)
		return NULL;
	model = Mod_TryForName(menuqc_models[modelindex-1].name);
	return (model && model->type != mod_ext_invalid)?model:NULL;
}

//there's a few different aproaches to tempstrings...
//the lame way is to just have a single one (vanilla).
//the only slightly less lame way is to just cycle between 16 or so (most engines).
//one funky way is to allocate a single large buffer and just concatenate it for more tempstring space. don't forget to resize (dp).
//alternatively, just allocate them persistently and purge them only when there appear to be no more references to it (fte). makes strzone redundant.

extern cvar_t sv_gameplayfix_setmodelrealbox;
cvar_t pr_checkextension = {"pr_checkextension", "1", CVAR_NONE};	//spike - enables qc extensions. if 0 then they're ALL BLOCKED! MWAHAHAHA! *cough* *splutter*
static int pr_ext_warned_particleeffectnum;	//so these only spam once per map

static void *PR_FindExtGlobal(int type, const char *name);
void SV_CheckVelocity (edict_t *ent);
extern cvar_t gl_load24bit, gl_load24bit_skins, r_outline; // woods #spinnymodel

typedef enum multicast_e
{
	MULTICAST_ALL_U,
	MULTICAST_PHS_U,
	MULTICAST_PVS_U,
	MULTICAST_ALL_R,
	MULTICAST_PHS_R,
	MULTICAST_PVS_R,

	MULTICAST_ONE_U,
	MULTICAST_ONE_R,
	MULTICAST_INIT
} multicast_t;
static void SV_Multicast(multicast_t to, float *org, int msg_entity, unsigned int requireext2);

#define Z_StrDup(s) strcpy(Z_Malloc(strlen(s)+1), s)
#define	RETURN_EDICT(e) (((int *)qcvm->globals)[OFS_RETURN] = EDICT_TO_PROG(e))

int PR_MakeTempString (const char *val)
{
	char *tmp = PR_GetTempString();
	q_strlcpy(tmp, val, STRINGTEMP_LENGTH);
	return PR_SetEngineString(tmp);
}

#define ishex(c) ((c>='0' && c<= '9') || (c>='a' && c<='f') || (c>='A' && c<='F'))
static int dehex(char c)
{
	if (c >= '0' && c <= '9')
		return c-'0';
	if (c >= 'A' && c <= 'F')
		return c-('A'-10);
	if (c >= 'a' && c <= 'f')
		return c-('a'-10);
	return 0;
}
//returns the next char...
struct markup_s
{
	const unsigned char *txt;
	vec4_t tint;	//predefined colour that applies to the entire string
	vec4_t colour;	//colour for the specific glyph in question
	unsigned char mask;
};
void PR_Markup_Begin(struct markup_s *mu, const char *text, float *rgb, float alpha)
{
	if (*text == '\1' || *text == '\2')
	{
		mu->mask = 128;
		text++;
	}
	else
		mu->mask = 0;
	mu->txt = (const unsigned char *)text;
	VectorCopy(rgb, mu->tint);
	mu->tint[3] = alpha;
	VectorCopy(rgb, mu->colour);
	mu->colour[3] = alpha;
}
int PR_Markup_Parse(struct markup_s *mu)
{
	static const vec4_t q3rgb[10] = {
		{0.00,0.00,0.00, 1.0},
		{1.00,0.33,0.33, 1.0},
		{0.00,1.00,0.33, 1.0},
		{1.00,1.00,0.33, 1.0},
		{0.33,0.33,1.00, 1.0},
		{0.33,1.00,1.00, 1.0},
		{1.00,0.33,1.00, 1.0},
		{1.00,1.00,1.00, 1.0},
		{1.00,1.00,1.00, 0.5},
		{0.50,0.50,0.50, 1.0}
	};
	unsigned int c;
	const float *f;
	while ((c = *mu->txt))
	{
		if (c == '^' && pr_checkextension.value)
		{	//parse markup like FTE/DP might.
			switch(mu->txt[1])
			{
			case '^':	//doubled up char for escaping.
				mu->txt++;
				break;
			case '0':	//black
			case '1':	//red
			case '2':	//green
			case '3':	//yellow
			case '4':	//blue
			case '5':	//cyan
			case '6':	//magenta
			case '7':	//white
			case '8':	//white+half-alpha
			case '9':	//grey
				f = q3rgb[mu->txt[1]-'0'];
				mu->colour[0] = mu->tint[0] * f[0];
				mu->colour[1] = mu->tint[1] * f[1];
				mu->colour[2] = mu->tint[2] * f[2];
				mu->colour[3] = mu->tint[3] * f[3];
				mu->txt+=2;
				continue;
			case 'h':	//toggle half-alpha
				if (mu->colour[3] != mu->tint[3] * 0.5)
					mu->colour[3] = mu->tint[3] * 0.5;
				else
					mu->colour[3] = mu->tint[3];
				mu->txt+=2;
				continue;
			case 'd':	//reset to defaults (fixme: should reset ^m without resetting \1)
				mu->colour[0] = mu->tint[0];
				mu->colour[1] = mu->tint[1];
				mu->colour[2] = mu->tint[2];
				mu->colour[3] = mu->tint[3];
				mu->mask = 0;
				mu->txt+=2;
				break;
			case 'b':	//blink
			case 's':	//modstack push
			case 'r':	//modstack restore
				mu->txt+=2;
				continue;
			case 'x':	//RGB 12-bit colour
				if (ishex(mu->txt[2]) && ishex(mu->txt[3]) && ishex(mu->txt[4]))
				{
					mu->colour[0] = mu->tint[0] * dehex(mu->txt[2])/15.0;
					mu->colour[1] = mu->tint[1] * dehex(mu->txt[3])/15.0;
					mu->colour[2] = mu->tint[2] * dehex(mu->txt[4])/15.0;
					mu->txt+=5;
					continue;
				}
				break;	//malformed
			case '[':	//start fte's ^[text\key\value\key\value^] links
			case ']':	//end link
				break;	//fixme... skip the keys, recolour properly, etc
		//				txt+=2;
		//				continue;
			case '&':
				if ((ishex(mu->txt[2])||mu->txt[2]=='-') && (ishex(mu->txt[3])||mu->txt[3]=='-'))
				{	//ignore fte's fore/back ansi colours
					mu->txt += 4;
					continue;
				}
				break;	//malformed
			case 'a':	//alternate charset (read: masked)...
			case 'm':	//toggle masking.
				mu->txt+=2;
				mu->mask ^= 128;
				continue;
			case 'U':	//ucs-2 unicode codepoint
				if (ishex(mu->txt[2]) && ishex(mu->txt[3]) && ishex(mu->txt[4]) && ishex(mu->txt[5]))
				{
					c = (dehex(mu->txt[2])<<12) | (dehex(mu->txt[3])<<8) | (dehex(mu->txt[4])<<4) | dehex(mu->txt[5]);
					mu->txt += 6;

					if (c >= 0xe000 && c <= 0xe0ff)
						c &= 0xff;	//private-use 0xE0XX maps to quake's chars
					else if (c >= 0x20 && c <= 0x7f)
						c &= 0x7f;	//ascii is okay too.
					else
						c = '?'; //otherwise its some unicode char that we don't know how to handle.
					return c;
				}
				break; //malformed
			case '{':	//full unicode codepoint, for chars up to 0x10ffff
				mu->txt += 2;
				c = 0;	//no idea
				while(*mu->txt)
				{
					if (*mu->txt == '}')
					{
						mu->txt++;
						break;
					}
					if (!ishex(*mu->txt))
						break;
					c<<=4;
					c |= dehex(*mu->txt++);
				}

				if (c >= 0xe000 && c <= 0xe0ff)
					c &= 0xff;	//private-use 0xE0XX maps to quake's chars
				else if (c >= 0x20 && c <= 0x7f)
					c &= 0x7f;	//ascii is okay too.
				//it would be nice to include a table to de-accent latin scripts, as well as translate cyrilic somehow, but not really necessary.
				else
					c = '?'; //otherwise its some unicode char that we don't know how to handle.
				return c;
			}
		}

		//regular char
		mu->txt++;
		return c|mu->mask;
	}
	return 0;
}

#define D(typestr,desc) typestr,desc

//#define fixme

//maths stuff
static void PF_Sin(void)
{
	G_FLOAT(OFS_RETURN) = sin(G_FLOAT(OFS_PARM0));
}
static void PF_asin(void)
{
	G_FLOAT(OFS_RETURN) = asin(G_FLOAT(OFS_PARM0));
}
static void PF_Cos(void)
{
	G_FLOAT(OFS_RETURN) = cos(G_FLOAT(OFS_PARM0));
}
static void PF_acos(void)
{
	G_FLOAT(OFS_RETURN) = acos(G_FLOAT(OFS_PARM0));
}
static void PF_tan(void)
{
	G_FLOAT(OFS_RETURN) = tan(G_FLOAT(OFS_PARM0));
}
static void PF_atan(void)
{
	G_FLOAT(OFS_RETURN) = atan(G_FLOAT(OFS_PARM0));
}
static void PF_atan2(void)
{
	G_FLOAT(OFS_RETURN) = atan2(G_FLOAT(OFS_PARM0), G_FLOAT(OFS_PARM1));
}
static void PF_Sqrt(void)
{
	G_FLOAT(OFS_RETURN) = sqrt(G_FLOAT(OFS_PARM0));
}
static void PF_pow(void)
{
	G_FLOAT(OFS_RETURN) = pow(G_FLOAT(OFS_PARM0), G_FLOAT(OFS_PARM1));
}
static void PF_Logarithm(void)
{
	//log2(v) = ln(v)/ln(2)
	double r;
	r = log(G_FLOAT(OFS_PARM0));
	if (qcvm->argc > 1)
		r /= log(G_FLOAT(OFS_PARM1));
	G_FLOAT(OFS_RETURN) = r;
}
static void PF_mod(void)
{
	float a = G_FLOAT(OFS_PARM0);
	float n = G_FLOAT(OFS_PARM1);

	if (n == 0)
	{
		Con_DWarning("PF_mod: mod by zero\n");
		G_FLOAT(OFS_RETURN) = 0;
	}
	else
	{
		//because QC is inherantly floaty, lets use floats.
		G_FLOAT(OFS_RETURN) = a - (n * (int)(a/n));
	}
}
static void PF_min(void)
{
	float r = G_FLOAT(OFS_PARM0);
	int i;
	for (i = 1; i < qcvm->argc; i++)
	{
		if (r > G_FLOAT(OFS_PARM0 + i*3))
			r = G_FLOAT(OFS_PARM0 + i*3);
	}
	G_FLOAT(OFS_RETURN) = r;
}
static void PF_max(void)
{
	float r = G_FLOAT(OFS_PARM0);
	int i;
	for (i = 1; i < qcvm->argc; i++)
	{
		if (r < G_FLOAT(OFS_PARM0 + i*3))
			r = G_FLOAT(OFS_PARM0 + i*3);
	}
	G_FLOAT(OFS_RETURN) = r;
}
static void PF_bound(void)
{
	float minval = G_FLOAT(OFS_PARM0);
	float curval = G_FLOAT(OFS_PARM1);
	float maxval = G_FLOAT(OFS_PARM2);
	if (curval > maxval)
		curval = maxval;
	if (curval < minval)
		curval = minval;
	G_FLOAT(OFS_RETURN) = curval;
}
static void PF_anglemod(void)
{
	float v = G_FLOAT(OFS_PARM0);

	while (v >= 360)
		v = v - 360;
	while (v < 0)
		v = v + 360;

	G_FLOAT(OFS_RETURN) = v;
}
static void PF_bitshift(void)
{
	int bitmask = G_FLOAT(OFS_PARM0);
	int shift = G_FLOAT(OFS_PARM1);
	if (shift < 0)
		bitmask >>= -shift;
	else
		bitmask <<= shift;
	G_FLOAT(OFS_RETURN) = bitmask;
}
static void PF_crossproduct(void)
{
	CrossProduct(G_VECTOR(OFS_PARM0), G_VECTOR(OFS_PARM1), G_VECTOR(OFS_RETURN));
}
static void PF_vectorvectors(void)
{
	VectorCopy(G_VECTOR(OFS_PARM0), pr_global_struct->v_forward);
	VectorNormalize(pr_global_struct->v_forward);
	if (!pr_global_struct->v_forward[0] && !pr_global_struct->v_forward[1])
	{
		if (pr_global_struct->v_forward[2])
			pr_global_struct->v_right[1] = -1;
		else
			pr_global_struct->v_right[1] = 0;
		pr_global_struct->v_right[0] = pr_global_struct->v_right[2] = 0;
	}
	else
	{
		pr_global_struct->v_right[0] = pr_global_struct->v_forward[1];
		pr_global_struct->v_right[1] = -pr_global_struct->v_forward[0];
		pr_global_struct->v_right[2] = 0;
		VectorNormalize(pr_global_struct->v_right);
	}
	CrossProduct(pr_global_struct->v_right, pr_global_struct->v_forward, pr_global_struct->v_up);
}
static void PR_RotateBasis(vec3_t transform[3], qboolean concatenate_first)
{
	vec3_t basis[3], result[3];

	VectorCopy(pr_global_struct->v_forward, basis[0]);
	VectorScale(pr_global_struct->v_right, -1, basis[1]);
	VectorCopy(pr_global_struct->v_up, basis[2]);
	if (concatenate_first)
		R_ConcatRotations(transform, basis, result);
	else
		R_ConcatRotations(basis, transform, result);
	VectorCopy(result[0], pr_global_struct->v_forward);
	VectorScale(result[1], -1, pr_global_struct->v_right);
	VectorCopy(result[2], pr_global_struct->v_up);
}

static void PF_rotatevectorsbyangles(void)
{
	const float *input = G_VECTOR(OFS_PARM0);
	vec3_t angles = {-input[0], input[1], input[2]};
	vec3_t transform[3];

	// FTE's Quake mesh convention negates pitch and uses a left axis internally.
	AngleVectors(angles, transform[0], transform[1], transform[2]);
	VectorScale(transform[1], -1, transform[1]);
	PR_RotateBasis(transform, true);
}

static void PF_rotatevectorsbymatrix(void)
{
	vec3_t transform[3];

	VectorCopy(G_VECTOR(OFS_PARM0), transform[0]);
	VectorScale(G_VECTOR(OFS_PARM1), -1, transform[1]);
	VectorCopy(G_VECTOR(OFS_PARM2), transform[2]);
	PR_RotateBasis(transform, false);
}

static void PF_ext_vectoangles(void)
{	//alternative version of the original builtin, that can deal with roll angles too, by accepting an optional second argument for 'up'.
	float	*value1, *up;

	value1 = G_VECTOR(OFS_PARM0);
	if (qcvm->argc >= 2)
		up = G_VECTOR(OFS_PARM1);
	else
		up = NULL;

	VectorAngles(value1, up, G_VECTOR(OFS_RETURN));
	G_VECTOR(OFS_RETURN)[PITCH] *= -1;	//this builtin is for use with models. models have an inverted pitch. consistency with makevectors would never do!
	//like vanilla vectoangles and fte, report 0..360 rather than -180..180 (straight down is pitch 270, not -90)
	if (G_VECTOR(OFS_RETURN)[PITCH] < 0)
		G_VECTOR(OFS_RETURN)[PITCH] += 360;
	if (G_VECTOR(OFS_RETURN)[YAW] < 0)
		G_VECTOR(OFS_RETURN)[YAW] += 360;
	if (G_VECTOR(OFS_RETURN)[ROLL] < 0)
		G_VECTOR(OFS_RETURN)[ROLL] += 360;
}

//string stuff
static void PF_strlen(void)
{	//FIXME: doesn't try to handle utf-8
	const char *s = G_STRING(OFS_PARM0);
	G_FLOAT(OFS_RETURN) = strlen(s);
}
static void PF_strcat(void)
{
	int		i;
	char *out = PR_GetTempString();
	size_t s;

	out[0] = 0;
	s = 0;
	for (i = 0; i < qcvm->argc; i++)
	{
		s = q_strlcat(out, G_STRING((OFS_PARM0+i*3)), STRINGTEMP_LENGTH);
		if (s >= STRINGTEMP_LENGTH)
		{
			Con_Warning("PF_strcat: overflow (string truncated)\n");
			break;
		}
	}

	G_INT(OFS_RETURN) = PR_SetEngineString(out);
}
static void PF_substring(void)
{
	int start, length, slen;
	const char *s;
	char *string;

	s = G_STRING(OFS_PARM0);
	start = G_FLOAT(OFS_PARM1);
	length = G_FLOAT(OFS_PARM2);

	slen = strlen(s);	//utf-8 should use chars, not bytes.

	if (start < 0)
		start = slen+start;
	if (length < 0)
		length = slen-start+(length+1);
	if (start < 0)
	{
	//	length += start;
		start = 0;
	}

	if (start >= slen || length<=0)
	{
		G_INT(OFS_RETURN) = PR_SetEngineString("");
		return;
	}

	slen -= start;
	if (length > slen)
		length = slen;
	//utf-8 should switch to bytes now.
	s += start;

	if (length >= STRINGTEMP_LENGTH)
	{
		length = STRINGTEMP_LENGTH-1;
		Con_Warning("PF_substring: truncation\n");
	}

	string = PR_GetTempString();
	memcpy(string, s, length);
	string[length] = '\0';
	G_INT(OFS_RETURN) = PR_SetEngineString(string);
}
/*our zoned strings implementation is somewhat specific to quakespasm, so good luck porting*/
static void PF_strzone(void)
{
	char *buf;
	size_t len = 0;
	const char *s[8];
	size_t l[8];
	int i;
	size_t id;

	for (i = 0; i < qcvm->argc; i++)
	{
		s[i] = G_STRING(OFS_PARM0+i*3);
		l[i] = strlen(s[i]);
		len += l[i];
	}
	len++; /*for the null*/

	buf = Z_Malloc(len);
	G_INT(OFS_RETURN) = PR_SetEngineString(buf);
	id = -1-G_INT(OFS_RETURN);
	if (id >= qcvm->knownzonesize)
	{
		qcvm->knownzonesize = (id+32)&~7;
		qcvm->knownzone = Z_Realloc(qcvm->knownzone, (qcvm->knownzonesize+7)>>3);
	}
	qcvm->knownzone[id>>3] |= 1u<<(id&7);

	for (i = 0; i < qcvm->argc; i++)
	{
		memcpy(buf, s[i], l[i]);
		buf += l[i];
	}
	*buf = '\0';
}
static void PF_strunzone(void)
{
	size_t id;
	const char *foo = G_STRING(OFS_PARM0);

	if (!G_INT(OFS_PARM0))
		return;	//don't bug out if they gave a null string
	id = -1-G_INT(OFS_PARM0);
	if (id < qcvm->knownzonesize && (qcvm->knownzone[id>>3] & (1u<<(id&7))))
	{
		qcvm->knownzone[id>>3] &= ~(1u<<(id&7));
		PR_ClearEngineString(G_INT(OFS_PARM0));
		Z_Free((void*)foo);
	}
	else
		Con_Warning("PF_strunzone: string wasn't strzoned\n");
}
static void PR_UnzoneAll(void)
{	//called to clean up all zoned strings.
	while (qcvm->knownzonesize --> 0)
	{
		size_t id = qcvm->knownzonesize;
		if (qcvm->knownzone[id>>3] & (1u<<(id&7)))
		{
			string_t s = -1-(int)id;
			char *ptr = (char*)PR_GetString(s);
			PR_ClearEngineString(s);
			Z_Free(ptr);
		}
	}	
	if (qcvm->knownzone)
		Z_Free(qcvm->knownzone);
	qcvm->knownzonesize = 0;
	qcvm->knownzone = NULL;
}
static qboolean qc_isascii(unsigned int u)
{	
	if (u < 256)	//should be just \n and 32-127, but we don't actually support any actual unicode and we don't really want to make things worse.
		return true;
	return false;
}
static void PF_str2chr(void)
{
	const char *instr = G_STRING(OFS_PARM0);
	int ofs = (qcvm->argc>1)?G_FLOAT(OFS_PARM1):0;

	if (ofs < 0)
		ofs = strlen(instr)+ofs;

	if (ofs && (ofs < 0 || ofs > (int)strlen(instr)))
		G_FLOAT(OFS_RETURN) = '\0';
	else
		G_FLOAT(OFS_RETURN) = (unsigned char)instr[ofs];
}
static void PF_chr2str(void)
{
	char *ret = PR_GetTempString(), *out;
	int i;
	for (i = 0, out=ret; out-ret < STRINGTEMP_LENGTH-6 && i < qcvm->argc; i++)
	{
		unsigned int u = G_FLOAT(OFS_PARM0 + i*3);
		if (u >= 0xe000 && u < 0xe100)
			*out++ = (unsigned char)u;	//quake chars.
		else if (qc_isascii(u))
			*out++ = u;
		else
			*out++ = '?';	//no unicode support
	}
	*out = 0;
	G_INT(OFS_RETURN) = PR_SetEngineString(ret);
}
//part of PF_strconv
static int chrconv_number(int i, int base, int conv)
{
	i -= base;
	switch (conv)
	{
	default:
	case 5:
	case 6:
	case 0:
		break;
	case 1:
		base = '0';
		break;
	case 2:
		base = '0'+128;
		break;
	case 3:
		base = '0'-30;
		break;
	case 4:
		base = '0'+128-30;
		break;
	}
	return i + base;
}
//part of PF_strconv
static int chrconv_punct(int i, int base, int conv)
{
	i -= base;
	switch (conv)
	{
	default:
	case 0:
		break;
	case 1:
		base = 0;
		break;
	case 2:
		base = 128;
		break;
	}
	return i + base;
}
//part of PF_strconv
static int chrchar_alpha(int i, int basec, int baset, int convc, int convt, int charnum)
{
	//convert case and colour seperatly...

	i -= baset + basec;
	switch (convt)
	{
	default:
	case 0:
		break;
	case 1:
		baset = 0;
		break;
	case 2:
		baset = 128;
		break;

	case 5:
	case 6:
		baset = 128*((charnum&1) == (convt-5));
		break;
	}

	switch (convc)
	{
	default:
	case 0:
		break;
	case 1:
		basec = 'a';
		break;
	case 2:
		basec = 'A';
		break;
	}
	return i + basec + baset;
}
//FTE_STRINGS
//bulk convert a string. change case or colouring.
static void PF_strconv (void)
{
	int ccase = G_FLOAT(OFS_PARM0);		//0 same, 1 lower, 2 upper
	int redalpha = G_FLOAT(OFS_PARM1);	//0 same, 1 white, 2 red,  5 alternate, 6 alternate-alternate
	int rednum = G_FLOAT(OFS_PARM2);	//0 same, 1 white, 2 red, 3 redspecial, 4 whitespecial, 5 alternate, 6 alternate-alternate
	const unsigned char *string = (const unsigned char*)PF_VarString(3);
	int len = strlen((const char*)string);
	int i;
	unsigned char *resbuf = (unsigned char*)PR_GetTempString();
	unsigned char *result = resbuf;

	//UTF-8-FIXME: cope with utf+^U etc

	if (len >= STRINGTEMP_LENGTH)
		len = STRINGTEMP_LENGTH-1;

	for (i = 0; i < len; i++, string++, result++)	//should this be done backwards?
	{
		if (*string >= '0' && *string <= '9')	//normal numbers...
			*result = chrconv_number(*string, '0', rednum);
		else if (*string >= '0'+128 && *string <= '9'+128)
			*result = chrconv_number(*string, '0'+128, rednum);
		else if (*string >= '0'+128-30 && *string <= '9'+128-30)
			*result = chrconv_number(*string, '0'+128-30, rednum);
		else if (*string >= '0'-30 && *string <= '9'-30)
			*result = chrconv_number(*string, '0'-30, rednum);

		else if (*string >= 'a' && *string <= 'z')	//normal numbers...
			*result = chrchar_alpha(*string, 'a', 0, ccase, redalpha, i);
		else if (*string >= 'A' && *string <= 'Z')	//normal numbers...
			*result = chrchar_alpha(*string, 'A', 0, ccase, redalpha, i);
		else if (*string >= 'a'+128 && *string <= 'z'+128)	//normal numbers...
			*result = chrchar_alpha(*string, 'a', 128, ccase, redalpha, i);
		else if (*string >= 'A'+128 && *string <= 'Z'+128)	//normal numbers...
			*result = chrchar_alpha(*string, 'A', 128, ccase, redalpha, i);

		else if ((*string & 127) < 16 || !redalpha)	//special chars..
			*result = *string;
		else if (*string < 128)
			*result = chrconv_punct(*string, 0, redalpha);
		else
			*result = chrconv_punct(*string, 128, redalpha);
	}
	*result = '\0';

	G_INT(OFS_RETURN) = PR_SetEngineString((char*)resbuf);
}
static void PF_strpad(void)
{
	char *destbuf = PR_GetTempString();
	char *dest = destbuf;
	int pad = G_FLOAT(OFS_PARM0);
	const char *src = PF_VarString(1);

	//UTF-8-FIXME: pad is chars not bytes...

	if (pad < 0)
	{	//pad left
		pad = -pad - strlen(src);
		if (pad>=STRINGTEMP_LENGTH)
			pad = STRINGTEMP_LENGTH-1;
		if (pad < 0)
			pad = 0;

		q_strlcpy(dest+pad, src, STRINGTEMP_LENGTH-pad);
		while(pad)
		{
			dest[--pad] = ' ';
		}
	}
	else
	{	//pad right
		if (pad>=STRINGTEMP_LENGTH)
			pad = STRINGTEMP_LENGTH-1;
		pad -= strlen(src);
		if (pad < 0)
			pad = 0;

		q_strlcpy(dest, src, STRINGTEMP_LENGTH);
		dest+=strlen(dest);

		while(pad-->0)
			*dest++ = ' ';
		*dest = '\0';
	}

	G_INT(OFS_RETURN) = PR_SetEngineString(destbuf);
}
static void PF_infoadd(void)
{
	const char *info = G_STRING(OFS_PARM0);
	const char *key = G_STRING(OFS_PARM1);
	const char *value = PF_VarString(2);
	char *destbuf = PR_GetTempString(), *o = destbuf, *e = destbuf + STRINGTEMP_LENGTH - 1;

	size_t keylen = strlen(key);
	size_t valuelen = strlen(value);
	if (!*key)
	{	//error
		G_INT(OFS_RETURN) = G_INT(OFS_PARM0);
		return;
	}

	//copy the string to the output, stripping the named key
	while(*info)
	{
		const char *l = info;
		if (*info++ != '\\')
			break;	//error / end-of-string

		if (!strncmp(info, key, keylen) && info[keylen] == '\\')
		{
			//skip the key name
			info += keylen+1;
			//this is the old value for the key. skip over it
			while (*info && *info != '\\')
				info++;
		}
		else
		{
			//skip the key
			while (*info && *info != '\\')
				info++;

			//validate that its a value now
			if (*info++ != '\\')
				break;	//error
			//skip the value
			while (*info && *info != '\\')
				info++;

			//copy them over
			if (o + (info-l) >= e)
				break;	//exceeds maximum length
			while (l < info)
				*o++ = *l++;
		}
	}

	if (*info)
		Con_Warning("PF_infoadd: invalid source info\n");
	else if (!*value)
		; //nothing needed
	else if (!*key || strchr(key, '\\') || strchr(value, '\\'))
		Con_Warning("PF_infoadd: invalid key/value\n");
	else if (o + 2 + keylen + valuelen >= e)
		Con_Warning("PF_infoadd: length exceeds max\n");
	else
	{
		*o++ = '\\';
		memcpy(o, key, keylen);
		o += keylen;
		*o++ = '\\';
		memcpy(o, value, valuelen);
		o += valuelen;
	}

	*o = 0;
	G_INT(OFS_RETURN) = PR_SetEngineString(destbuf);
}
static void PF_infoget(void)
{
	const char *info = G_STRING(OFS_PARM0);
	const char *key = G_STRING(OFS_PARM1);
	size_t keylen = strlen(key);
	while(*info)
	{
		if (*info++ != '\\')
			break;	//error / end-of-string

		if (!strncmp(info, key, keylen) && info[keylen] == '\\')
		{
			char *destbuf = PR_GetTempString(), *o = destbuf, *e = destbuf + STRINGTEMP_LENGTH - 1;

			//skip the key name
			info += keylen+1;
			//this is the old value for the key. copy it to the result
			while (*info && *info != '\\' && o < e)
				*o++ = *info++;
			*o++ = 0;

			//success!
			G_INT(OFS_RETURN) = PR_SetEngineString(destbuf);
			return;
		}
		else
		{
			//skip the key
			while (*info && *info != '\\')
				info++;

			//validate that its a value now
			if (*info++ != '\\')
				break;	//error
			//skip the value
			while (*info && *info != '\\')
				info++;
		}
	}
	G_INT(OFS_RETURN) = 0;

}
static void PF_strncmp(void)
{
	const char *a = G_STRING(OFS_PARM0);
	const char *b = G_STRING(OFS_PARM1);

	if (qcvm->argc > 2)
	{
		int len = G_FLOAT(OFS_PARM2);
		int aofs = qcvm->argc>3?G_FLOAT(OFS_PARM3):0;
		int bofs = qcvm->argc>4?G_FLOAT(OFS_PARM4):0;
		if (aofs < 0 || (aofs && aofs > (int)strlen(a)))
			aofs = strlen(a);
		if (bofs < 0 || (bofs && bofs > (int)strlen(b)))
			bofs = strlen(b);
		G_FLOAT(OFS_RETURN) = strncmp(a + aofs, b + bofs, (size_t)len);	//negative = huge, as libc callers get
	}
	else
		G_FLOAT(OFS_RETURN) = strcmp(a, b);
}
static void PF_strncasecmp(void)
{
	const char *a = G_STRING(OFS_PARM0);
	const char *b = G_STRING(OFS_PARM1);

	if (qcvm->argc > 2)
	{
		int len = G_FLOAT(OFS_PARM2);
		int aofs = qcvm->argc>3?G_FLOAT(OFS_PARM3):0;
		int bofs = qcvm->argc>4?G_FLOAT(OFS_PARM4):0;
		if (aofs < 0 || (aofs && aofs > (int)strlen(a)))
			aofs = strlen(a);
		if (bofs < 0 || (bofs && bofs > (int)strlen(b)))
			bofs = strlen(b);
		G_FLOAT(OFS_RETURN) = q_strncasecmp(a + aofs, b + bofs, len);
	}
	else
		G_FLOAT(OFS_RETURN) = q_strcasecmp(a, b);
}
static void PF_instr(void)
{
	const char *text = G_STRING(OFS_PARM0);
	const char *match = strstr(text, PF_VarString(1));
	G_INT(OFS_RETURN) = match ? PR_MakeTempString(match) : 0;
}

static void PF_strstrofs(void)
{
	const char *instr = G_STRING(OFS_PARM0);
	const char *match = G_STRING(OFS_PARM1);
	int firstofs = (qcvm->argc>2)?G_FLOAT(OFS_PARM2):0;

	if (firstofs && (firstofs < 0 || firstofs > (int)strlen(instr)))
	{
		G_FLOAT(OFS_RETURN) = -1;
		return;
	}

	match = strstr(instr+firstofs, match);
	if (!match)
		G_FLOAT(OFS_RETURN) = -1;
	else
		G_FLOAT(OFS_RETURN) = match - instr;
}
static void PF_strtrim(void)
{
	const char *str = G_STRING(OFS_PARM0);
	const char *end;
	char *news;
	size_t len;
	
	//figure out the new start
	while (*str == ' ' || *str == '\t' || *str == '\n' || *str == '\r')
		str++;

	//figure out the new end.
	end = str + strlen(str);
	while(end > str && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r'))
		end--;

	//copy that substring into a tempstring.
	len = end - str;
	if (len >= STRINGTEMP_LENGTH)
		len = STRINGTEMP_LENGTH-1;

	news = PR_GetTempString();
	memcpy(news, str, len);
	news[len] = 0;

	G_INT(OFS_RETURN) = PR_SetEngineString(news);
}
static void PF_strreplace(void)
{
	char *resultbuf = PR_GetTempString();
	char *result = resultbuf;
	const char *search = G_STRING(OFS_PARM0);
	const char *replace = G_STRING(OFS_PARM1);
	const char *subject = G_STRING(OFS_PARM2);
	int searchlen = strlen(search);
	size_t replacelen = strlen(replace);

	if (searchlen)
	{
		while (*subject && replacelen + 2 < STRINGTEMP_LENGTH - (size_t)(result - resultbuf))
		{
			if (!strncmp(subject, search, searchlen))
			{
				subject += searchlen;
				memcpy(result, replace, replacelen);
				result += replacelen;
			}
			else
				*result++ = *subject++;
		}
		*result = 0;
		G_INT(OFS_RETURN) = PR_SetEngineString(resultbuf);
	}
	else
		G_INT(OFS_RETURN) = PR_SetEngineString(subject);
}
static void PF_strireplace(void)
{
	char *resultbuf = PR_GetTempString();
	char *result = resultbuf;
	const char *search = G_STRING(OFS_PARM0);
	const char *replace = G_STRING(OFS_PARM1);
	const char *subject = G_STRING(OFS_PARM2);
	int searchlen = strlen(search);
	size_t replacelen = strlen(replace);

	if (searchlen)
	{
		while (*subject && replacelen + 2 < STRINGTEMP_LENGTH - (size_t)(result - resultbuf))
		{
			//UTF-8-FIXME: case insensitivity is awkward...
			if (!q_strncasecmp(subject, search, searchlen))
			{
				subject += searchlen;
				memcpy(result, replace, replacelen);
				result += replacelen;
			}
			else
				*result++ = *subject++;
		}
		*result = 0;
		G_INT(OFS_RETURN) = PR_SetEngineString(resultbuf);
	}
	else
		G_INT(OFS_RETURN) = PR_SetEngineString(subject);
}


static void PF_sprintf_internal (const char *s, int firstarg, char *outbuf, int outbuflen)
{
	const char *s0;
	char *o = outbuf, *end = outbuf + outbuflen, *err;
	int width, precision, thisarg, flags;
	char formatbuf[16];
	char *f;
	int argpos = firstarg;
	int isfloat, is64bit;
	static int dummyivec[3] = {0, 0, 0};
	static float dummyvec[3] = {0, 0, 0};

#define PRINTF_ALTERNATE 1
#define PRINTF_ZEROPAD 2
#define PRINTF_LEFT 4
#define PRINTF_SPACEPOSITIVE 8
#define PRINTF_SIGNPOSITIVE 16

	formatbuf[0] = '%';

#define GETARG_FLOAT(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_FLOAT(OFS_PARM0 + 3 * (a))) : 0)
#define GETARG_DOUBLE(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_DOUBLE(OFS_PARM0 + 3 * (a))) : 0)
#define GETARG_VECTOR(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_VECTOR(OFS_PARM0 + 3 * (a))) : dummyvec)
#define GETARG_INT(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_INT(OFS_PARM0 + 3 * (a))) : 0)
#define GETARG_INT64(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_INT64(OFS_PARM0 + 3 * (a))) : 0)
#define GETARG_UINT(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_UINT(OFS_PARM0 + 3 * (a))) : 0)
#define GETARG_UINT64(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_UINT64(OFS_PARM0 + 3 * (a))) : 0)
#define GETARG_INTVECTOR(a) (((a)>=firstarg && (a)<qcvm->argc) ? ((int*) G_VECTOR(OFS_PARM0 + 3 * (a))) : dummyivec)
#define GETARG_STRING(a) (((a)>=firstarg && (a)<qcvm->argc) ? (G_STRING(OFS_PARM0 + 3 * (a))) : "")

#define GETARG_SNUMERIC(t, a) (is64bit?(isfloat ? (t) GETARG_DOUBLE(a) : (t) GETARG_INT64 (a)):(isfloat ? (t) GETARG_FLOAT(a) : (t) GETARG_INT (a)))
#define GETARG_UNUMERIC(t, a) (is64bit?(isfloat ? (t) GETARG_DOUBLE(a) : (t) GETARG_UINT64(a)):(isfloat ? (t) GETARG_FLOAT(a) : (t) GETARG_UINT(a)))

	for(;;)
	{
		s0 = s;
		switch(*s)
		{
			case 0:
				goto finished;
			case '%':
				++s;

				if(*s == '%')
					goto verbatim;

				// complete directive format:
				// %3$*1$.*2$ld
				
				width = -1;
				precision = -1;
				thisarg = -1;
				flags = 0;
				isfloat = -1;
				is64bit = 0;

				// is number following?
				if(*s >= '0' && *s <= '9')
				{
					width = strtol(s, &err, 10);
					if(!err)
					{
						Con_Warning("PF_sprintf: bad format string: %s\n", s0);
						goto finished;
					}
					if(*err == '$')
					{
						thisarg = width + (firstarg-1);
						width = -1;
						s = err + 1;
					}
					else
					{
						if(*s == '0')
						{
							flags |= PRINTF_ZEROPAD;
							if(width == 0)
								width = -1; // it was just a flag
						}
						s = err;
					}
				}

				if(width < 0)
				{
					for(;;)
					{
						switch(*s)
						{
							case '#': flags |= PRINTF_ALTERNATE; break;
							case '0': flags |= PRINTF_ZEROPAD; break;
							case '-': flags |= PRINTF_LEFT; break;
							case ' ': flags |= PRINTF_SPACEPOSITIVE; break;
							case '+': flags |= PRINTF_SIGNPOSITIVE; break;
							default:
								goto noflags;
						}
						++s;
					}
noflags:
					if(*s == '*')
					{
						++s;
						if(*s >= '0' && *s <= '9')
						{
							width = strtol(s, &err, 10);
							if(!err || *err != '$')
							{
								Con_Warning("PF_sprintf: invalid format string: %s\n", s0);
								goto finished;
							}
							s = err + 1;
						}
						else
							width = argpos++;
						width = GETARG_FLOAT(width);
						if(width < 0)
						{
							flags |= PRINTF_LEFT;
							width = -width;
						}
					}
					else if(*s >= '0' && *s <= '9')
					{
						width = strtol(s, &err, 10);
						if(!err)
						{
							Con_Warning("PF_sprintf: invalid format string: %s\n", s0);
							goto finished;
						}
						s = err;
						if(width < 0)
						{
							flags |= PRINTF_LEFT;
							width = -width;
						}
					}
					// otherwise width stays -1
				}

				if(*s == '.')
				{
					++s;
					if(*s == '*')
					{
						++s;
						if(*s >= '0' && *s <= '9')
						{
							precision = strtol(s, &err, 10);
							if(!err || *err != '$')
							{
								Con_Warning("PF_sprintf: invalid format string: %s\n", s0);
								goto finished;
							}
							s = err + 1;
						}
						else
							precision = argpos++;
						precision = GETARG_FLOAT(precision);
					}
					else if(*s >= '0' && *s <= '9')
					{
						precision = strtol(s, &err, 10);
						if(!err)
						{
							Con_Warning("PF_sprintf: invalid format string: %s\n", s0);
							goto finished;
						}
						s = err;
					}
					else
					{
						Con_Warning("PF_sprintf: invalid format string: %s\n", s0);
						goto finished;
					}
				}

				for(;;)
				{
					switch(*s)
					{
						case 'h': isfloat = 1; break;
						case 'l': isfloat = 0; break;
						case 'L': isfloat = 0; break;
						case 'q': is64bit = 1; break;
						case 'j': break;
						case 'z': break;
						case 't': break;
						default:
							goto nolength;
					}
					++s;
				}
nolength:

				// now s points to the final directive char and is no longer changed
				if (*s == 'p' || *s == 'P')
				{
					//%p is slightly different from %x.
					//always 8-bytes wide with 0 padding, always ints.
					flags |= PRINTF_ZEROPAD;
					if (width < 0) width = 8;
					if (isfloat < 0) isfloat = 0;
				}
				else if (*s == 'i')
				{
					//%i defaults to ints, not floats.
					if(isfloat < 0) isfloat = 0;
				}

				//assume floats, not ints.
				if(isfloat < 0)
					isfloat = 1;

				if(thisarg < 0)
					thisarg = argpos++;

				if(o < end - 1)
				{
					f = &formatbuf[1];
					if(*s != 's' && *s != 'c')
						if(flags & PRINTF_ALTERNATE) *f++ = '#';
					if(flags & PRINTF_ZEROPAD) *f++ = '0';
					if(flags & PRINTF_LEFT) *f++ = '-';
					if(flags & PRINTF_SPACEPOSITIVE) *f++ = ' ';
					if(flags & PRINTF_SIGNPOSITIVE) *f++ = '+';
					*f++ = '*';
					if(precision >= 0)
					{
						*f++ = '.';
						*f++ = '*';
					}
					switch(*s)
					{
						case 'd': case 'i': case 'I':
						case 'o': case 'u': case 'x': case 'X': case 'p': case 'P':
#ifdef _WIN32				//not c99
							*f++ = 'I';
							*f++ = '6';
							*f++ = '4';
#else						//c99
							*f++ = 'l';
							if (sizeof(long) == 4)
								*f++ = 'l';	//go for long long instead
#endif
							break;
					}
					if (*s == 'p')
						*f++ = 'x';
					else if (*s == 'P')
						*f++ = 'X';
					else if (*s == 'S')
						*f++ = 's';
					else
						*f++ = *s;
					*f++ = 0;

					if(width < 0) // not set
						width = 0;

					switch(*s)
					{
						case 'd': case 'i':
							if(precision < 0) // not set
								q_snprintf(o, end - o, formatbuf, width, GETARG_SNUMERIC(int64_t, thisarg));
							else
								q_snprintf(o, end - o, formatbuf, width, precision, GETARG_SNUMERIC(int64_t, thisarg));
							o += strlen(o);
							break;
						case 'o': case 'u': case 'x': case 'X': case 'p': case 'P':
							if(precision < 0) // not set
								q_snprintf(o, end - o, formatbuf, width, GETARG_UNUMERIC(uint64_t, thisarg));
							else
								q_snprintf(o, end - o, formatbuf, width, precision, GETARG_UNUMERIC(uint64_t, thisarg));
							o += strlen(o);
							break;
						case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
							if(precision < 0) // not set
								q_snprintf(o, end - o, formatbuf, width, GETARG_SNUMERIC(double, thisarg));
							else
								q_snprintf(o, end - o, formatbuf, width, precision, GETARG_SNUMERIC(double, thisarg));
							o += strlen(o);
							break;
						case 'v': case 'V':
							f[-2] += 'g' - 'v';
							if(precision < 0) // not set
								q_snprintf(o, end - o, va("%s %s %s", /* NESTED SPRINTF IS NESTED */ formatbuf, formatbuf, formatbuf),
									width, (isfloat ? (double) GETARG_VECTOR(thisarg)[0] : (double) GETARG_INTVECTOR(thisarg)[0]),
									width, (isfloat ? (double) GETARG_VECTOR(thisarg)[1] : (double) GETARG_INTVECTOR(thisarg)[1]),
									width, (isfloat ? (double) GETARG_VECTOR(thisarg)[2] : (double) GETARG_INTVECTOR(thisarg)[2])
								);
							else
								q_snprintf(o, end - o, va("%s %s %s", /* NESTED SPRINTF IS NESTED */ formatbuf, formatbuf, formatbuf),
									width, precision, (isfloat ? (double) GETARG_VECTOR(thisarg)[0] : (double) GETARG_INTVECTOR(thisarg)[0]),
									width, precision, (isfloat ? (double) GETARG_VECTOR(thisarg)[1] : (double) GETARG_INTVECTOR(thisarg)[1]),
									width, precision, (isfloat ? (double) GETARG_VECTOR(thisarg)[2] : (double) GETARG_INTVECTOR(thisarg)[2])
								);
							o += strlen(o);
							break;
						case 'c':
							//UTF-8-FIXME: figure it out yourself
//							if(flags & PRINTF_ALTERNATE)
							{
								if(precision < 0) // not set
									q_snprintf(o, end - o, formatbuf, width, (isfloat ? (unsigned int) GETARG_FLOAT(thisarg) : (unsigned int) GETARG_INT(thisarg)));
								else
									q_snprintf(o, end - o, formatbuf, width, precision, (isfloat ? (unsigned int) GETARG_FLOAT(thisarg) : (unsigned int) GETARG_INT(thisarg)));
								o += strlen(o);
							}
/*							else
							{
								unsigned int c = (isfloat ? (unsigned int) GETARG_FLOAT(thisarg) : (unsigned int) GETARG_INT(thisarg));
								char charbuf16[16];
								const char *buf = u8_encodech(c, NULL, charbuf16);
								if(!buf)
									buf = "";
								if(precision < 0) // not set
									precision = end - o - 1;
								o += u8_strpad(o, end - o, buf, (flags & PRINTF_LEFT) != 0, width, precision);
							}
*/							break;
						case 'S':
							{	//tokenizable string
								const char *quotedarg = GETARG_STRING(thisarg);

								//try and escape it... hopefully it won't get truncated by precision limits...
								char quotedbuf[65536];
								size_t l;
								qboolean warn = false;
								quotedbuf[0] = '\\';
								quotedbuf[1] = '\"';
								for (l = 2; *quotedarg && l < countof(quotedbuf)-4; )
								{	//-2 for maximum output of an encoded char, and -2 more for the trailing \"\0.
									switch(*quotedarg)
									{
									case '\n':	quotedbuf[l++] = '\\';	quotedbuf[l++] = 'n'; warn=true;break;
									case '\r':	quotedbuf[l++] = '\\';	quotedbuf[l++] = 'r'; warn=true;break;
									case '\"':	quotedbuf[l++] = '\\';	quotedbuf[l++] = '"'; warn=true;break;
									default:							quotedbuf[l++] = *quotedarg;	break;
									}
									quotedarg++;
								}
								quotedbuf[l] = '\"';
								quotedbuf[l+1] = 0;
								if (warn || *quotedarg)	//our escapes suck...
								{
									Con_Warning("PF_sprintf: unable to safely escape arg: %i\n", thisarg+1);
									quotedarg = quotedbuf;
								}
								else
									quotedarg = quotedbuf+1;	//don't need the leading cstring-indicator.

								//UTF-8-FIXME: figure it out yourself
//								if(flags & PRINTF_ALTERNATE)
								{
									if(precision < 0) // not set
										q_snprintf(o, end - o, formatbuf, width, quotedarg);
									else
										q_snprintf(o, end - o, formatbuf, width, precision, quotedarg);
									o += strlen(o);
								}
/*								else
								{
									if(precision < 0) // not set
										precision = end - o - 1;
									o += u8_strpad(o, end - o, quotedarg, (flags & PRINTF_LEFT) != 0, width, precision);
								}
*/							}
							break;
						case 's':
							//UTF-8-FIXME: figure it out yourself
//							if(flags & PRINTF_ALTERNATE)
							{
								if(precision < 0) // not set
									q_snprintf(o, end - o, formatbuf, width, GETARG_STRING(thisarg));
								else
									q_snprintf(o, end - o, formatbuf, width, precision, GETARG_STRING(thisarg));
								o += strlen(o);
							}
/*							else
							{
								if(precision < 0) // not set
									precision = end - o - 1;
								o += u8_strpad(o, end - o, GETARG_STRING(thisarg), (flags & PRINTF_LEFT) != 0, width, precision);
							}
*/							break;
						default:
							Con_Warning("PF_sprintf: invalid format string: %s\n", s0);
							goto finished;
					}
				}
				++s;
				break;
			default:
verbatim:
				if(o < end - 1)
					*o++ = *s;
				s++;
				break;
		}
	}
finished:
	*o = 0;
}

static void PF_sprintf(void)
{
	char *outbuf = PR_GetTempString();
	PF_sprintf_internal(G_STRING(OFS_PARM0), 1, outbuf, STRINGTEMP_LENGTH);
	G_INT(OFS_RETURN) = PR_SetEngineString(outbuf);
}

//string tokenizing (gah)
#define MAXQCTOKENS 64
static struct {
	char *token;
	unsigned int start;
	unsigned int end;
} qctoken[MAXQCTOKENS];
static unsigned int qctoken_count;

static void tokenize_flush(void)
{
	while(qctoken_count > 0)
	{
		qctoken_count--;
		free(qctoken[qctoken_count].token);
	}
	qctoken_count = 0;
}

static void PF_ArgC(void)
{
	G_FLOAT(OFS_RETURN) = qctoken_count;
}

static int tokenizeqc(const char *str, qboolean dpfuckage)
{
	//FIXME: if dpfuckage, then we should handle punctuation specially, as well as /*.
	const char *start = str;
	while(qctoken_count > 0)
	{
		qctoken_count--;
		free(qctoken[qctoken_count].token);
	}
	qctoken_count = 0;
	while (qctoken_count < MAXQCTOKENS)
	{
		/*skip whitespace here so the token's start is accurate*/
		while (*str && *(const unsigned char*)str <= ' ')
			str++;

		if (!*str)
			break;

		qctoken[qctoken_count].start = str - start;
//		if (dpfuckage)
//			str = COM_ParseDPFuckage(str);
//		else
			str = COM_Parse(str);
		if (!str)
			break;

		qctoken[qctoken_count].token = strdup(com_token);

		qctoken[qctoken_count].end = str - start;
		qctoken_count++;
	}
	return qctoken_count;
}

/*KRIMZON_SV_PARSECLIENTCOMMAND added these two - note that for compatibility with DP, this tokenize builtin is veeery vauge and doesn't match the console*/
static void PF_Tokenize(void)
{
	G_FLOAT(OFS_RETURN) = tokenizeqc(G_STRING(OFS_PARM0), true);
}

static void PF_tokenize_console(void)
{
	G_FLOAT(OFS_RETURN) = tokenizeqc(G_STRING(OFS_PARM0), false);
}

static void PF_tokenizebyseparator(void)
{
	const char *str = G_STRING(OFS_PARM0);
	const char *sep[7];
	int seplen[7];
	int seps = 0, s;
	const char *start = str;
	int tlen;
	int found;	//0 = not a separator, 1 = separator, -1 = end of string

	while (seps < qcvm->argc - 1 && seps < 7)
	{
		sep[seps] = G_STRING(OFS_PARM1 + seps*3);
		seplen[seps] = strlen(sep[seps]);
		seps++;
	}

	tokenize_flush();

	qctoken[qctoken_count].start = 0;
	if (*str)
	for(;;)
	{
		found = 0;
		/*see if its a separator*/
		if (!*str)
		{
			qctoken[qctoken_count].end = str - start;
			found = -1;
		}
		else
		{
			for (s = 0; s < seps; s++)
			{
				if (seplen[s] && !strncmp(str, sep[s], seplen[s]))
				{
					qctoken[qctoken_count].end = str - start;
					str += seplen[s];
					found = 1;
					break;
				}
			}
		}
		/*it was, split it out*/
		if (found)
		{
			tlen = qctoken[qctoken_count].end - qctoken[qctoken_count].start;
			qctoken[qctoken_count].token = malloc(tlen + 1);
			memcpy(qctoken[qctoken_count].token, start + qctoken[qctoken_count].start, tlen);
			qctoken[qctoken_count].token[tlen] = 0;

			qctoken_count++;

			//fte fix: don't skip the char after a separator, so ",," yields an empty token
			//between them and a trailing separator yields a trailing empty token.
			if (found == -1 || qctoken_count >= MAXQCTOKENS)
				break;
			qctoken[qctoken_count].start = str - start;
		}
		else
			str++;
	}
	G_FLOAT(OFS_RETURN) = qctoken_count;
}

static void PF_argv_start_index(void)
{
	int idx = G_FLOAT(OFS_PARM0);

	/*negative indexes are relative to the end*/
	if (idx < 0)
		idx += qctoken_count;	

	if ((unsigned int)idx >= qctoken_count)
		G_FLOAT(OFS_RETURN) = -1;
	else
		G_FLOAT(OFS_RETURN) = qctoken[idx].start;
}

static void PF_argv_end_index(void)
{
	int idx = G_FLOAT(OFS_PARM0);

	/*negative indexes are relative to the end*/
	if (idx < 0)
		idx += qctoken_count;	

	if ((unsigned int)idx >= qctoken_count)
		G_FLOAT(OFS_RETURN) = -1;
	else
		G_FLOAT(OFS_RETURN) = qctoken[idx].end;
}

static void PF_ArgV(void)
{
	int idx = G_FLOAT(OFS_PARM0);

	/*negative indexes are relative to the end*/
	if (idx < 0)
		idx += qctoken_count;

	if ((unsigned int)idx >= qctoken_count)
		G_INT(OFS_RETURN) = 0;
	else
	{
		char *ret = PR_GetTempString();
		q_strlcpy(ret, qctoken[idx].token, STRINGTEMP_LENGTH);
		G_INT(OFS_RETURN) = PR_SetEngineString(ret);
	}
}

//conversions (mostly string)
static void PF_strtoupper(void)
{
	const char *in = G_STRING(OFS_PARM0);
	char *out, *result = PR_GetTempString();
	for (out = result; *in && out < result+STRINGTEMP_LENGTH-1;)
		*out++ = q_toupper(*in++);
	*out = 0;
	G_INT(OFS_RETURN) = PR_SetEngineString(result);
}
static void PF_strtolower(void)
{
	const char *in = G_STRING(OFS_PARM0);
	char *out, *result = PR_GetTempString();
	for (out = result; *in && out < result+STRINGTEMP_LENGTH-1;)
		*out++ = q_tolower(*in++);
	*out = 0;
	G_INT(OFS_RETURN) = PR_SetEngineString(result);
}
#include <time.h>
static void PF_calltimeofday(void)
{
	dfunction_t *fn = ED_FindFunction("timeofday");
	time_t now = time(NULL);
	struct tm *tm = localtime(&now);
	char date[128];

	if (!fn || fn->first_statement <= 0 || !tm)
		return;
	if (!strftime(date, sizeof(date), "%a %b %d, %H:%M:%S %Y", tm))
		date[0] = 0;
	G_FLOAT(OFS_PARM0) = tm->tm_sec;
	G_FLOAT(OFS_PARM1) = tm->tm_min;
	G_FLOAT(OFS_PARM2) = tm->tm_hour;
	G_FLOAT(OFS_PARM3) = tm->tm_mday;
	G_FLOAT(OFS_PARM4) = tm->tm_mon;
	G_FLOAT(OFS_PARM5) = tm->tm_year + 1900;
	G_INT(OFS_PARM6) = PR_MakeTempString(date);
	qcvm->argc = 7;
	PR_ExecuteProgram(fn - qcvm->functions);
}

static void PF_cl_clipboard_set(void)
{
	int type = G_INT(OFS_PARM0);
	const char *s = G_STRING(OFS_PARM1);
	if (!type)
		Clipboard_SetText(s);
	else if (type == 1)
		SDL_SetPrimarySelectionText(s);
}

static void PF_argescape(void)
{
	const char *s = G_STRING(OFS_PARM0);
	char result[STRINGTEMP_LENGTH];

	// Quake's console has no escape syntax for literal quotes or line
	// breaks. Return null instead of producing a second argument/command.
	G_INT(OFS_RETURN) = 0;
	if (strpbrk(s, "\"\n\r") || strlen(s) > sizeof(result) - 3)
		return;
	q_snprintf(result, sizeof(result), "\"%s\"", s);
	G_INT(OFS_RETURN) = PR_MakeTempString(result);
}

static void PF_cvars_haveunsaved(void)
{
	G_FLOAT(OFS_RETURN) = Cvar_HasUnsavedArchive();
}

static void PF_cl_setpause(void)
{
	G_FLOAT(OFS_RETURN) = qcvm->implicitpause;
	qcvm->implicitpause = !!G_FLOAT(OFS_PARM0);
}

static void PF_sv_setpause(void)
{
	qboolean pause = !!G_FLOAT(OFS_PARM0);
	G_FLOAT(OFS_RETURN) = sv.paused;
	if (sv.paused != pause)
	{
		sv.paused = pause;
		MSG_WriteByte(&sv.reliable_datagram, svc_setpause);
		MSG_WriteByte(&sv.reliable_datagram, sv.paused);
	}
}

static void PF_strftime(void)
{
	const char *in = G_STRING(OFS_PARM1);
	char *result = PR_GetTempString();

	time_t ctime;
	struct tm *tm;

	ctime = time(NULL);

	if (G_FLOAT(OFS_PARM0))
		tm = localtime(&ctime);
	else
		tm = gmtime(&ctime);

#ifdef _WIN32
	//msvc sucks. this is a crappy workaround.
	if (!strcmp(in, "%R"))
		in = "%H:%M";
	else if (!strcmp(in, "%F"))
		in = "%Y-%m-%d";
#endif

	strftime(result, STRINGTEMP_LENGTH, in, tm);

	G_INT(OFS_RETURN) = PR_SetEngineString(result);
}
static void PF_stof(void)
{
	G_FLOAT(OFS_RETURN) = atof(G_STRING(OFS_PARM0));
}
static void PF_stov(void)
{	//fte's parser: skip vtos's quotes, which COM_Parse would return as a token of their own
	const char *s = G_STRING(OFS_PARM0);
	float *out = G_VECTOR(OFS_RETURN);
	int i;

	out[0] = out[1] = out[2] = 0;
	while (*s && (unsigned char)*s <= ' ')
		s++;
	if (*s == '\'')
		s++;
	for (i = 0; i < 3; i++)
	{
		while (*s && (unsigned char)*s <= ' ')	//any whitespace, as COM_Parse allowed
			s++;
		out[i] = atof(s);
		if (!out[i] && *s != '-' && *s != '+' && *s != '.' && (*s < '0' || *s > '9'))
			break;	//not a number
		while ((unsigned char)*s > ' ' && *s != '\'')
			s++;
		if (*s == '\'')
			break;
	}
}
static void PF_stoi(void)
{
	G_INT(OFS_RETURN) = atoi(G_STRING(OFS_PARM0));
}
static void PF_itos(void)
{
	char *result = PR_GetTempString();
	q_snprintf(result, STRINGTEMP_LENGTH, "%i", G_INT(OFS_PARM0));
	G_INT(OFS_RETURN) = PR_SetEngineString(result);
}
static void PF_etos(void)
{	//yes, this is lame
	char *result = PR_GetTempString();
	q_snprintf(result, STRINGTEMP_LENGTH, "entity %i", G_EDICTNUM(OFS_PARM0));
	G_INT(OFS_RETURN) = PR_SetEngineString(result);
}
static void PF_stoh(void)
{
	G_INT(OFS_RETURN) = strtoul(G_STRING(OFS_PARM0), NULL, 16);
}
static void PF_htos(void)
{
	char *result = PR_GetTempString();
	q_snprintf(result, STRINGTEMP_LENGTH, "%08x", (unsigned int)G_INT(OFS_PARM0));	//fte pads to 8 digits
	G_INT(OFS_RETURN) = PR_SetEngineString(result);
}
static void PF_ftoi(void)
{
	G_INT(OFS_RETURN) = G_FLOAT(OFS_PARM0);
}
static void PF_itof(void)
{
	G_FLOAT(OFS_RETURN) = G_INT(OFS_PARM0);
}
static void PF_ftou(void)
{
	G_UINT(OFS_RETURN) = G_FLOAT(OFS_PARM0);
}
static void PF_utof(void)
{
	G_FLOAT(OFS_RETURN) = G_UINT(OFS_PARM0);
}

//collision stuff
trace_t PR_TraceMove (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end,
	int type, edict_t *passedict, edict_t *lagowner)
{
	const struct pr_extglobals_s *g = &qcvm->extglobals;
	qboolean wantsurface = !qcvm->nogameaccess &&
		(g->trace_surface_id || g->trace_surfacename || g->trace_dphittexturename);
	trace_t trace = SV_MoveWithLagOwner(start, mins, maxs, end, type, passedict, lagowner, wantsurface);

	if (g->trace_dpstartcontents && !qcvm->nogameaccess)
		trace.startcontents = SV_PointContentsAllBsps(start, passedict);
	return trace;
}

static int PR_TraceContents (int contents, qboolean dp, qboolean hitbox, qboolean corpse)
{
	if (!dp)
	{
		if (hitbox && (contents == CONTENTS_SOLID || contents == CONTENTS_ORIGIN))
			return corpse ? FTE_CONTENTS_CORPSE : FTE_CONTENTS_BODY;
		return (int)SV_FTEContents(contents);
	}

	switch (contents)
	{
	case CONTENTS_SOLID:
	case CONTENTS_ORIGIN: return hitbox ? (corpse ? 64 : 32) : 1;
	case CONTENTS_WATER:
	case CONTENTS_CURRENT_0:
	case CONTENTS_CURRENT_90:
	case CONTENTS_CURRENT_180:
	case CONTENTS_CURRENT_270:
	case CONTENTS_CURRENT_UP:
	case CONTENTS_CURRENT_DOWN: return 2;
	case CONTENTS_SLIME: return 4;
	case CONTENTS_LAVA: return 8;
	case CONTENTS_SKY: return 16;
	case CONTENTS_CLIP: return 256;
	default: return 0;
	}
}

void PR_SetTraceGlobals (const trace_t *trace, qboolean pointtrace)
{
	const struct pr_extglobals_s *g = &qcvm->extglobals;
	qboolean visible = !qcvm->nogameaccess;
	qboolean corpse = trace->ent && trace->ent != qcvm->edicts && trace->ent->v.solid == SOLID_EXT_CORPSE;
	int contents = visible && (pointtrace || trace->fraction < 1 || trace->startsolid) ? trace->contents : 0;

	pr_global_struct->trace_allsolid = trace->allsolid;
	pr_global_struct->trace_startsolid = trace->startsolid;
	pr_global_struct->trace_fraction = trace->fraction;
	pr_global_struct->trace_inwater = trace->inwater;
	pr_global_struct->trace_inopen = trace->inopen;
	VectorCopy(trace->endpos, pr_global_struct->trace_endpos);
	VectorCopy(trace->plane.normal, pr_global_struct->trace_plane_normal);
	pr_global_struct->trace_plane_dist = trace->plane.dist;
	pr_global_struct->trace_ent = trace->ent ? EDICT_TO_PROG(trace->ent) : 0;

	if (g->trace_endcontentsi)
		*g->trace_endcontentsi = PR_TraceContents(contents, false, trace->hitbox, corpse);
	if (g->trace_endcontentsf)
		*g->trace_endcontentsf = (unsigned int)PR_TraceContents(contents, false, trace->hitbox, corpse);
	if (g->trace_dphitcontents)
		*g->trace_dphitcontents = PR_TraceContents(contents, true, trace->hitbox, corpse);
	if (g->trace_dpstartcontents)
		*g->trace_dpstartcontents = PR_TraceContents(trace->startcontents, true, false, false);
	if (g->trace_networkentity)
		*g->trace_networkentity = visible ? trace->entnum : 0;
	if (g->trace_surface_id)
		*g->trace_surface_id = trace->surface_id;
	if (g->trace_surfacename)
		*g->trace_surfacename = PR_SetEngineString(trace->surface_name);
	if (g->trace_dphittexturename)
		*g->trace_dphittexturename = PR_SetEngineString(trace->surface_name);

	// Quake BSP collision has no Q3 surface flags or brush/mesh IDs.
	if (g->trace_surfaceflagsi)
		*g->trace_surfaceflagsi = 0;
	if (g->trace_surfaceflagsf)
		*g->trace_surfaceflagsf = 0;
	if (g->trace_dphitq3surfaceflags)
		*g->trace_dphitq3surfaceflags = 0;
	if (g->trace_brush_id)
		*g->trace_brush_id = 0;
	if (g->trace_brush_faceid)
		*g->trace_brush_faceid = 0;
	if (g->trace_triangle_id)
		*g->trace_triangle_id = 0;
	if (g->trace_bone_id)
		*g->trace_bone_id = 0;
}

static void PF_tracebox(void)
{	//alternative version of traceline that just passes on two extra args. trivial really.
	float	*v1, *mins, *maxs, *v2;
	trace_t	trace;
	int	nomonsters;
	edict_t	*ent;

	v1 = G_VECTOR(OFS_PARM0);
	mins = G_VECTOR(OFS_PARM1);
	maxs = G_VECTOR(OFS_PARM2);
	v2 = G_VECTOR(OFS_PARM3);
	nomonsters = G_FLOAT(OFS_PARM4);
	ent = G_EDICT(OFS_PARM5);

	/* FIXME FIXME FIXME: Why do we hit this with certain progs.dat ?? */
	if (developer.value) {
	  if (IS_NAN(v1[0]) || IS_NAN(v1[1]) || IS_NAN(v1[2]) ||
	      IS_NAN(v2[0]) || IS_NAN(v2[1]) || IS_NAN(v2[2])) {
	    Con_Warning ("NAN in traceline:\nv1(%f %f %f) v2(%f %f %f)\nentity %d\n",
		      v1[0], v1[1], v1[2], v2[0], v2[1], v2[2], NUM_FOR_EDICT(ent));
	  }
	}

	if (IS_NAN(v1[0]) || IS_NAN(v1[1]) || IS_NAN(v1[2]))
		v1[0] = v1[1] = v1[2] = 0;
	if (IS_NAN(v2[0]) || IS_NAN(v2[1]) || IS_NAN(v2[2]))
		v2[0] = v2[1] = v2[2] = 0;

	trace = PR_TraceMove(v1, mins, maxs, v2, nomonsters, ent, ent);
	PR_SetTraceGlobals(&trace, VectorCompare(v1, v2));
}
static void PF_TraceToss(void)
{
	extern cvar_t sv_maxvelocity, sv_gravity;
	int i;
	float gravity;
	vec3_t move, end;
	trace_t trace;
	eval_t	*val;

	vec3_t origin, velocity;

	edict_t *tossent, *ignore;
	tossent = G_EDICT(OFS_PARM0);
	if (tossent == qcvm->edicts)
		Con_Warning("tracetoss: can not use world entity\n");
	ignore = G_EDICT(OFS_PARM1);

	val = GetEdictFieldValue(tossent, qcvm->extfields.gravity);
	if (val && val->_float)
		gravity = val->_float;
	else
		gravity = 1;
	gravity *= sv_gravity.value * 0.05;

	VectorCopy (tossent->v.origin, origin);
	VectorCopy (tossent->v.velocity, velocity);

	SV_CheckVelocity (tossent);

	for (i = 0;i < 200;i++) // LordHavoc: sanity check; never trace more than 10 seconds
	{
		velocity[2] -= gravity;
		VectorScale (velocity, 0.05, move);
		VectorAdd (origin, move, end);
		trace = PR_TraceMove(origin, tossent->v.mins, tossent->v.maxs, end, MOVE_NORMAL, tossent, tossent);
		VectorCopy (trace.endpos, origin);

		if (trace.fraction < 1 && trace.ent && trace.ent != ignore)
			break;

		if (VectorLength(velocity) > sv_maxvelocity.value)
		{
//			Con_DPrintf("Slowing %s\n", PR_GetString(w->progs, tossent->v->classname));
			VectorScale (velocity, sv_maxvelocity.value/VectorLength(velocity), velocity);
		}
	}

	PR_SetTraceGlobals(&trace, false);
	pr_global_struct->trace_fraction = 0; // not relevant
}

#include "pmove.h"
void PR_GetSetInputs(usercmd_t *cmd, qboolean set)
{
	if (set)
	{
		if (qcvm->extglobals.input_sequence)
			*qcvm->extglobals.input_sequence = cmd->sequence;
		if (qcvm->extglobals.input_servertime)
			*qcvm->extglobals.input_servertime = cmd->servertime;
		if (qcvm->extglobals.input_timelength)
			*qcvm->extglobals.input_timelength = cmd->seconds;
		if (qcvm->extglobals.input_angles)
			VectorCopy(cmd->viewangles, qcvm->extglobals.input_angles);
		if (qcvm->extglobals.input_movevalues)
		{
			qcvm->extglobals.input_movevalues[0] = cmd->forwardmove;
			qcvm->extglobals.input_movevalues[1] = cmd->sidemove;
			qcvm->extglobals.input_movevalues[2] = cmd->upmove;
		}
		if (qcvm->extglobals.input_buttons)
			*qcvm->extglobals.input_buttons = cmd->buttons;
		if (qcvm->extglobals.input_impulse)
			*qcvm->extglobals.input_impulse = cmd->impulse;

		if (qcvm->extglobals.input_weapon)
			*qcvm->extglobals.input_weapon = cmd->weapon;
		if (qcvm->extglobals.input_cursor_screen)
			qcvm->extglobals.input_cursor_screen[0] = cmd->cursor_screen[0], qcvm->extglobals.input_cursor_screen[1] = cmd->cursor_screen[1];
		if (qcvm->extglobals.input_cursor_trace_start)
			VectorCopy(cmd->cursor_start, qcvm->extglobals.input_cursor_trace_start);
		if (qcvm->extglobals.input_cursor_trace_endpos)
			VectorCopy(cmd->cursor_impact, qcvm->extglobals.input_cursor_trace_endpos);
		if (qcvm->extglobals.input_cursor_entitynumber)
			*qcvm->extglobals.input_cursor_entitynumber = cmd->cursor_entitynumber;
	}
	else
	{
		if (qcvm->extglobals.input_sequence)
			cmd->sequence = *qcvm->extglobals.input_sequence;
		if (qcvm->extglobals.input_servertime)
			cmd->servertime = *qcvm->extglobals.input_servertime;
		if (qcvm->extglobals.input_timelength)
			cmd->seconds = *qcvm->extglobals.input_timelength;
		if (qcvm->extglobals.input_angles)
		{
			int i;
			for (i = 0; i < 3; i++)
				if (isfinite(qcvm->extglobals.input_angles[i]))
					cmd->viewangles[i] = qcvm->extglobals.input_angles[i];
		}
		if (qcvm->extglobals.input_movevalues)
		{
			cmd->forwardmove = qcvm->extglobals.input_movevalues[0];
			cmd->sidemove = qcvm->extglobals.input_movevalues[1];
			cmd->upmove = qcvm->extglobals.input_movevalues[2];
		}
		if (qcvm->extglobals.input_buttons)
			cmd->buttons = *qcvm->extglobals.input_buttons;
		if (qcvm->extglobals.input_impulse)
			cmd->impulse = *qcvm->extglobals.input_impulse;

		if (qcvm->extglobals.input_weapon)
			cmd->weapon = *qcvm->extglobals.input_weapon;
		if (qcvm->extglobals.input_cursor_screen)
			cmd->cursor_screen[0] = qcvm->extglobals.input_cursor_screen[0], cmd->cursor_screen[1] = qcvm->extglobals.input_cursor_screen[1];
		if (qcvm->extglobals.input_cursor_trace_start)
			VectorCopy(qcvm->extglobals.input_cursor_trace_start, cmd->cursor_start);
		if (qcvm->extglobals.input_cursor_trace_endpos)
			VectorCopy(qcvm->extglobals.input_cursor_trace_endpos, cmd->cursor_impact);
		if (qcvm->extglobals.input_cursor_entitynumber)
			cmd->cursor_entitynumber = *qcvm->extglobals.input_cursor_entitynumber;
	}
}
static void PR_SetPmoveGravity(edict_t *ent)
{
	const eval_t *field = ent ? GetEdictFieldValue(ent, qcvm->extfields.gravitydir) : NULL;
	const float *dir = qcvm->extglobals.global_gravitydir;

	if (field && !VectorCompare(field->vector, vec3_origin) &&
		isfinite(field->vector[0]) && isfinite(field->vector[1]) && isfinite(field->vector[2]))
		dir = field->vector;
	if (dir && !qcvm->nogameaccess && isfinite(dir[0]) && isfinite(dir[1]) && isfinite(dir[2]))
	{
		VectorCopy(dir, pmove.gravitydir);
		VectorNormalize(pmove.gravitydir);
	}
	else
		VectorClear(pmove.gravitydir);
}

static void PF_both_pmove(edict_t *e)
{
	static vec3_t extents = {256, 256, 256};
	vec3_t bounds[2];
	eval_t *pmflags = GetEdictFieldValue(e, qcvm->extfields.pmove_flags);
	unsigned int fl = (pmflags && pmflags->_float)?pmflags->_float:0;

//	memset(&pmove, 0xff, sizeof(pmove));
#ifdef VALGRIND_MAKE_MEM_UNDEFINED
	VALGRIND_MAKE_MEM_UNDEFINED(&pmove, sizeof(pmove));
#endif
	VectorCopy(e->v.mins, pmove.player_mins);
	VectorCopy(e->v.maxs, pmove.player_maxs);
	VectorCopy(e->v.oldorigin, pmove.safeorigin);	pmove.safeorigin_known = (qcvm==&sv.qcvm); //where we revert to when stuck. only consider this valid for ssqc.
	VectorCopy(e->v.origin, pmove.origin);
	VectorCopy(e->v.velocity, pmove.velocity);
//	VectorCopy(e->v.angles, pmove.angles);
	PR_SetPmoveGravity(e);

	pmove.waterjumptime = (e->v.teleport_time>qcvm->time)?e->v.teleport_time - qcvm->time:0;
	pmove.jump_held = !!(fl&PMF_JUMP_HELD);
	pmove.onladder = false;	//PM_CategorizePosition only sets it; carrying PMF_LADDER in kept it stuck after leaving
	pmove.jump_secs = 0;	//has been 0 since Z_EXT_PM_TYPE instead of imposing a delay on rejumps.
	pmove.onground = !!((int)e->v.flags & FL_ONGROUND); //in case we're using pm_pground
	switch((int)e->v.movetype)
	{
	case MOVETYPE_WALK:		pmove.pm_type = (qcvm == &sv.qcvm && (e->v.deadflag != DEAD_NO || e->v.health <= 0)) ? PM_DEAD : PM_NORMAL;	break;
	case MOVETYPE_TOSS:		//pmove.pm_type = PM_DEAD;		break;
	case MOVETYPE_BOUNCE:	pmove.pm_type = PM_DEAD;		break;
	case MOVETYPE_FLY:		pmove.pm_type = PM_FLY;			break;
	case MOVETYPE_NOCLIP:	pmove.pm_type = PM_SPECTATOR;	break;

	case MOVETYPE_NONE:
	case MOVETYPE_STEP:
	case MOVETYPE_PUSH:
	case MOVETYPE_FLYMISSILE:
	case MOVETYPE_EXT_BOUNCEMISSILE:
	case MOVETYPE_EXT_FOLLOW:
	default:				pmove.pm_type = PM_NONE;		break;
	}

	VectorSubtract(e->v.absmin, extents, bounds[0]);
	VectorAdd(e->v.absmax, extents, bounds[1]);
	World_AddEntsToPmove(e, bounds);

	PR_GetSetInputs(&pmove.cmd, false);	//set pmove.cmd to the input_* globals.

	PM_PlayerMove(1);

	VectorCopy(pmove.safeorigin, e->v.oldorigin);
	VectorCopy(pmove.origin, e->v.origin);
	VectorCopy(pmove.velocity, e->v.velocity);
//	VectorCopy(pmove.angles, e->v.angles);
	e->v.teleport_time = (pmove.waterjumptime>0)?qcvm->time + pmove.waterjumptime:0;

	//report jumping+onground properly.
	if (pmove.jump_held && movevars.autobunny)	//make sure the qc thinks we released the button at some point, triggering a new jump sound.
		e->v.flags = (int)e->v.flags | FL_JUMPRELEASED;
	if (pmove.onground)
	{
		e->v.flags = (int)e->v.flags | FL_ONGROUND;
		e->v.groundentity = (pmove.physents[pmove.groundent].info<0)?0:EDICT_TO_PROG(EDICT_NUM(pmove.physents[pmove.groundent].info));
	}
	else
		e->v.flags = (int)e->v.flags & ~FL_ONGROUND;
	SV_PushCache_RefreshEdict (e);

	//waterlevel+type
	e->v.waterlevel = pmove.waterlevel;
	if (pmove.watertype & CONTENTBIT_SOLID)
		e->v.watertype = CONTENTS_SOLID;
	else if (pmove.watertype & CONTENTBIT_SKY)
		e->v.watertype = CONTENTS_SKY;
	else if (pmove.watertype & CONTENTBIT_LAVA)
		e->v.watertype = CONTENTS_LAVA;
	else if (pmove.watertype & CONTENTBIT_SLIME)
		e->v.watertype = CONTENTS_SLIME;
	else if (pmove.watertype & CONTENTBIT_WATER)
		e->v.watertype = CONTENTS_WATER;
	else
		e->v.watertype = CONTENTS_EMPTY;

	if (pmflags)
	{
		pmflags->_float = ((int)pmflags->_float&~(PMF_JUMP_HELD|PMF_LADDER))
						| (pmove.jump_held?PMF_JUMP_HELD:0)
						| (pmove.onladder?PMF_LADDER:0);
	}

	//now do the touch events, so we can press buttons etc.
	if (e->v.solid)
	{
		edict_t *other;
		int i, n;
		// link into place and touch triggers
		SV_LinkEdict (e, true);

		// touch other objects
		for (i=0 ; i<pmove.numtouch ; i++)
		{
			n = pmove.physents[pmove.touchindex[i]].info;
			if (n < 0)
				continue;	//don't trigger touches for engine-networked ents, if only because edict_num can't cope.
			other = EDICT_NUM(n);

			//FIXME: should probably prevent multiple touches of the same ent.

			SV_Impact(e, other);
		}
	}
}

static cvar_t pm_bunnyspeedcap = {"pm_bunnyspeedcap", "",	CVAR_SERVERINFO};		//reduces strafejumps to maxspeed instead of endlessly accelerating
static cvar_t pm_bunnyfriction = {"pm_bunnyfriction", "1",	CVAR_ARCHIVE | CVAR_SERVERINFO};	//forces nq's frame of friction
static cvar_t pm_ktjump = {"pm_ktjump", "",	CVAR_SERVERINFO};
static cvar_t pm_slidefix = {"pm_slidefix", "1",	CVAR_SERVERINFO};				//don't bump when going down slopes.
static cvar_t pm_airstep = {"pm_airstep", "",	CVAR_SERVERINFO};					//allow stepping up stairs when eg jumping
static cvar_t pm_pground = {"pm_pground", "",	CVAR_SERVERINFO};					//persistent onground state, supposed to be more precise but has gamecode interaction issues.
static cvar_t pm_stepdown = {"pm_stepdown", "",	CVAR_SERVERINFO};				//glue the player to the ground when going down steps instead of just up. kinda weird.
static cvar_t pm_walljump = {"pm_walljump", "",	CVAR_SERVERINFO};				//bouncing off the walls.
static cvar_t pm_slidyslopes = {"pm_slidyslopes", "",	CVAR_SERVERINFO};			//gradually slide down slopes like vanilla nq
static cvar_t pm_autobunny = {"pm_autobunny", "",	CVAR_SERVERINFO};				//pogostick mode, for lazy noobs
static cvar_t pm_watersinkspeed = {"pm_watersinkspeed", "",	CVAR_SERVERINFO};	//speed you sink at when idle in water
static cvar_t pm_flyfriction = {"pm_flyfriction", "",	CVAR_SERVERINFO};			//friction in fly/noclip modes.
static cvar_t pm_edgefriction = {"pm_edgefriction", "2",};		//should alias to edgefriction but be listed in the serverinfo as pm_...
static cvar_t pm_stepheight = {"pm_stepheight", ""};		//should alias to edgefriction but be listed in the serverinfo as pm_...
extern cvar_t sv_maxspeed;
extern cvar_t sv_accelerate;
extern cvar_t sv_friction;
extern cvar_t sv_gravity;
extern cvar_t sv_stopspeed;
static cvar_t sv_airaccelerate = {"sv_airaccelerate", "-1"};
static cvar_t sv_wateraccelerate = {"sv_wateraccelerate", "-1"};
static cvar_t sv_waterfriction = {"sv_waterfriction", "4"};
static cvar_t sv_spectatormaxspeed = {"sv_spectatormaxspeed", "500"};

qboolean PM_BunnyFrictionEnabled(void)
{
	return pm_bunnyfriction.value != 0;
}

void PM_Register(void)
{
	PM_Init();

	Cvar_RegisterVariable(&pm_bunnyspeedcap);
	Cvar_RegisterVariable(&pm_bunnyfriction);
	Cvar_RegisterVariable(&pm_ktjump);
	Cvar_RegisterVariable(&pm_slidefix);
	Cvar_RegisterVariable(&pm_airstep);
	Cvar_RegisterVariable(&pm_pground);
	Cvar_RegisterVariable(&pm_stepdown);
	Cvar_RegisterVariable(&pm_walljump);
	Cvar_RegisterVariable(&pm_slidyslopes);
	Cvar_RegisterVariable(&pm_autobunny);
	Cvar_RegisterVariable(&pm_watersinkspeed);
	Cvar_RegisterVariable(&pm_flyfriction);
	Cvar_RegisterVariable(&pm_edgefriction);
	Cvar_RegisterVariable(&pm_stepheight);
	Cvar_RegisterVariable(&sv_spectatormaxspeed);
	Cvar_RegisterVariable(&sv_airaccelerate);
	Cvar_RegisterVariable(&sv_wateraccelerate);
	Cvar_RegisterVariable(&sv_waterfriction);
}
static movevars_t svmovevars;
void PMSV_UpdateMovevars(void)
{
	memset(&svmovevars, 0, sizeof(svmovevars));
	svmovevars.accelerate		= sv_accelerate.value;
	svmovevars.airaccelerate	= (sv_airaccelerate.value<0)?sv_accelerate.value:sv_airaccelerate.value;
	svmovevars.friction			= sv_friction.value;
	svmovevars.gravity			= sv_gravity.value;
	svmovevars.stopspeed		= sv_stopspeed.value;
	svmovevars.wateraccelerate	= (sv_wateraccelerate.value<0)?sv_accelerate.value:sv_wateraccelerate.value;
	svmovevars.waterfriction	= sv_waterfriction.value;
	svmovevars.entgravity		= 1.0;
	svmovevars.maxspeed			= sv_maxspeed.value;
	svmovevars.spectatormaxspeed= sv_spectatormaxspeed.value;
	svmovevars.bunnyspeedcap	= pm_bunnyspeedcap.value;
	svmovevars.ktjump			= pm_ktjump.value;
	svmovevars.airstep			= (pm_airstep.value != 0);
	svmovevars.stepheight		= *pm_stepheight.string?pm_stepheight.value:18;
	svmovevars.stepdown			= (pm_stepdown.value != 0);
	svmovevars.walljump			= (pm_walljump.value);
	svmovevars.slidefix			= (pm_slidefix.value != 0);
	svmovevars.pground			= (pm_pground.value != 0);
	svmovevars.slidyslopes		= (pm_slidyslopes.value!=0);
	svmovevars.autobunny		= (pm_autobunny.value!=0);
	svmovevars.bunnyfriction	= (pm_bunnyfriction.value!=0);
	svmovevars.watersinkspeed	= *pm_watersinkspeed.string?pm_watersinkspeed.value:60;
	svmovevars.flyfriction		= *pm_flyfriction.string?pm_flyfriction.value:4;
	svmovevars.edgefriction		= *pm_edgefriction.string?pm_edgefriction.value:2;
	svmovevars.protocolflags	= sv.protocolflags;
	svmovevars.jumpspeed		= 270;
	svmovevars.maxairspeed		= 30;
	svmovevars.flags			= MOVEFLAG_VALID|MOVEFLAG_NOGRAVITYONGROUND|(*pm_edgefriction.string?0:MOVEFLAG_QWEDGEBOX);
};
void PF_sv_pmove(void)
{
	edict_t	*e			= G_EDICT(OFS_PARM0);
	movevars = svmovevars;
	PF_both_pmove(e);
}
void PMSV_SetMoveStats(edict_t *plent, float *fstat, int *istat)
{
	eval_t *entgrav = GetEdictFieldValue(plent, qcvm->extfields.gravity);
	fstat[STAT_MOVEVARS_STEPHEIGHT] = svmovevars.stepheight;
	istat[STAT_MOVEFLAGS] = svmovevars.flags;
	fstat[STAT_MOVEVARS_GRAVITY] = svmovevars.gravity;
	fstat[STAT_MOVEVARS_STOPSPEED] = svmovevars.stopspeed;
	fstat[STAT_MOVEVARS_MAXSPEED] = svmovevars.maxspeed;
	fstat[STAT_MOVEVARS_SPECTATORMAXSPEED] = svmovevars.spectatormaxspeed;
	fstat[STAT_MOVEVARS_ACCELERATE] = svmovevars.accelerate;
	fstat[STAT_MOVEVARS_AIRACCELERATE] = svmovevars.airaccelerate;
	fstat[STAT_MOVEVARS_WATERACCELERATE] = svmovevars.wateraccelerate;
	fstat[STAT_MOVEVARS_FRICTION] = svmovevars.friction;
	fstat[STAT_MOVEVARS_WATERFRICTION] = svmovevars.waterfriction;
	fstat[STAT_MOVEVARS_EDGEFRICTION] = svmovevars.edgefriction;
	fstat[STAT_MOVEVARS_ENTGRAVITY] = (entgrav && entgrav->_float)?entgrav->_float:1;
	fstat[STAT_MOVEVARS_TIMESCALE] = 1;	//gamespeed?
//	statsf[STAT_MOVEVARS_TICRATE] = host_maxfps.value;
	fstat[STAT_MOVEVARS_JUMPVELOCITY] = svmovevars.jumpspeed;
	fstat[STAT_MOVEVARS_MAXAIRSPEED] = svmovevars.maxairspeed;
}

static movevars_t clmovevars;
float PMCL_GetKeyValue(const char *key, float def)
{
	char buf[64];
	const char *v;
	v = Info_GetKey(cl.serverinfo, key, buf, sizeof(buf));
	if (*v)
		return atof(v);
	return def;
}
void PMCL_ServerinfoUpdated(void)
{
	memset(&clmovevars, 0, sizeof(clmovevars));
	clmovevars.accelerate			= PMCL_GetKeyValue("sv_accelerate", 10);
	clmovevars.airaccelerate		= PMCL_GetKeyValue("sv_airaccelerate", 10);
	clmovevars.friction				= PMCL_GetKeyValue("sv_friction", 4);
	clmovevars.gravity				= PMCL_GetKeyValue("sv_gravity", 800);
	clmovevars.stopspeed			= PMCL_GetKeyValue("sv_stopspeed", 100);
	clmovevars.wateraccelerate		= PMCL_GetKeyValue("sv_wateraccelerate", 10);
	clmovevars.waterfriction		= PMCL_GetKeyValue("sv_waterfriction", 4);
	clmovevars.entgravity			= 1.0;
	clmovevars.maxspeed				= PMCL_GetKeyValue("sv_maxspeed", 320);
	clmovevars.spectatormaxspeed	= PMCL_GetKeyValue("sv_spectatormaxspeed", 500);
	clmovevars.bunnyspeedcap		= PMCL_GetKeyValue("pm_bunnyspeedcap", 0);
	clmovevars.ktjump				= PMCL_GetKeyValue("pm_ktjump", 0);
	clmovevars.airstep				= PMCL_GetKeyValue("pm_airstep", 0);
	clmovevars.stepheight			= PMCL_GetKeyValue("pm_stepheight", 18);
	clmovevars.stepdown				= PMCL_GetKeyValue("pm_stepdown", 0);
	clmovevars.walljump				= PMCL_GetKeyValue("pm_walljump", 0);
	clmovevars.slidefix				= PMCL_GetKeyValue("pm_slidefix", 0);
	clmovevars.pground				= PMCL_GetKeyValue("pm_pground", 0);
	clmovevars.slidyslopes			= PMCL_GetKeyValue("pm_slidyslopes", 0);
	clmovevars.autobunny			= PMCL_GetKeyValue("pm_autobunny", 0);
	clmovevars.bunnyfriction		= PMCL_GetKeyValue("pm_bunnyfriction", 0);
	clmovevars.watersinkspeed		= PMCL_GetKeyValue("*pm_watersinkspeed", 60);
	clmovevars.flyfriction			= PMCL_GetKeyValue("*pm_flyfriction", 4);
	clmovevars.edgefriction			= PMCL_GetKeyValue("*pm_edgefriction", 2);
	clmovevars.protocolflags		= cl.protocolflags;
	clmovevars.flags				= MOVEFLAG_VALID|MOVEFLAG_NOGRAVITYONGROUND|((PMCL_GetKeyValue("pm_edgefriction", -1000)!=-1000)?0:MOVEFLAG_QWEDGEBOX);
	clmovevars.jumpspeed			= 270;
	clmovevars.maxairspeed			= 30;
};
void PMCL_SetMoveVars(void)
{
	movevars = clmovevars;
	if (cl.protocol_pext2 & PEXT2_PREDINFO)
	{	//protocol provides movevars as stats...
		float *fstat = (cl.protocol == PROTOCOL_VERSION_DP7)?(float*)cl.stats:cl.statsf;	//DPP5 is hideous, aim for compat though.

		movevars.stepheight = fstat[STAT_MOVEVARS_STEPHEIGHT];
		movevars.flags = cl.stats[STAT_MOVEFLAGS];
		movevars.gravity = fstat[STAT_MOVEVARS_GRAVITY];
		movevars.stopspeed = fstat[STAT_MOVEVARS_STOPSPEED];
		movevars.maxspeed = fstat[STAT_MOVEVARS_MAXSPEED];
		movevars.spectatormaxspeed = fstat[STAT_MOVEVARS_SPECTATORMAXSPEED];
		movevars.accelerate = fstat[STAT_MOVEVARS_ACCELERATE];
		movevars.airaccelerate = fstat[STAT_MOVEVARS_AIRACCELERATE];
		movevars.wateraccelerate = fstat[STAT_MOVEVARS_WATERACCELERATE];
		movevars.friction = fstat[STAT_MOVEVARS_FRICTION];
		movevars.waterfriction = fstat[STAT_MOVEVARS_WATERFRICTION];
		movevars.edgefriction = fstat[STAT_MOVEVARS_EDGEFRICTION];
		movevars.entgravity = fstat[STAT_MOVEVARS_ENTGRAVITY];
		movevars.jumpspeed = fstat[STAT_MOVEVARS_JUMPVELOCITY];
		movevars.maxairspeed = fstat[STAT_MOVEVARS_MAXAIRSPEED];
	}
}
void PMCL_PlayerBounds(unsigned int solid, vec3_t mins, vec3_t maxs)
{
	if (solid)
	{
		maxs[0] = maxs[1] = solid & 255;
		mins[0] = mins[1] = -maxs[0];
		mins[2] = -(int)((solid >> 8) & 255);
		maxs[2] = (int)((solid >> 16) & 65535) - 32768;
	}
	else
	{
		VectorClear(mins);
		VectorClear(maxs);
	}
}

static void PR_SetPmoveGlobals(const vec3_t org, const vec3_t vel, const vec3_t mins,
	const vec3_t maxs, qboolean jump_held, float waterjumptime, qboolean onground)
{
	const struct pr_extglobals_s *g = &qcvm->extglobals;

	if (g->pmove_org)
		VectorCopy(org, g->pmove_org);
	if (g->pmove_vel)
		VectorCopy(vel, g->pmove_vel);
	if (g->pmove_mins)
		VectorCopy(mins, g->pmove_mins);
	if (g->pmove_maxs)
		VectorCopy(maxs, g->pmove_maxs);
	if (g->pmove_jump_held)
		*g->pmove_jump_held = jump_held;
	if (g->pmove_waterjumptime)
		*g->pmove_waterjumptime = waterjumptime;
	if (g->pmove_onground)
		*g->pmove_onground = onground;
}

void PMCL_SetLegacyGlobals(const entity_t *ent, qboolean predicted)
{
	const struct pr_extglobals_s *g = &qcvm->extglobals;
	vec3_t mins, maxs;

	if (qcvm->nogameaccess ||
		(!g->pmove_org && !g->pmove_vel && !g->pmove_mins && !g->pmove_maxs &&
		 !g->pmove_jump_held && !g->pmove_waterjumptime && !g->pmove_onground))
		return;

	if (predicted)
		PR_SetPmoveGlobals(pmove.origin, pmove.velocity, pmove.player_mins, pmove.player_maxs,
			pmove.jump_held, pmove.waterjumptime, pmove.onground);
	else
	{
		PMCL_PlayerBounds(ent->netstate.solidsize, mins, maxs);
		PR_SetPmoveGlobals(ent->origin, cl.velocity, mins, maxs,
			(ent->netstate.pmovetype & 0x40) != 0, 0, cl.onground);
	}
}

static void PF_cs_legacy_pmove(void)
{
	const struct pr_extglobals_s *g = &qcvm->extglobals;
	vec3_t bounds[2];
	usercmd_t cmd = {0};
	float buttons, waterjumptime;
	int i;

	if (qcvm->nogameaccess || !qcvm->worldmodel ||
		!g->pmove_org || !g->pmove_vel || !g->pmove_mins || !g->pmove_maxs)
		return;

	cmd.seconds = *g->input_timelength;
	buttons = *g->input_buttons;
	waterjumptime = g->pmove_waterjumptime ? *g->pmove_waterjumptime : 0;
	if (!(cmd.seconds >= 0 && cmd.seconds <= 1) ||
		!((double)buttons >= 0 && (double)buttons <= UINT_MAX) ||
		!isfinite(waterjumptime) || waterjumptime < 0)
		return;

	for (i = 0; i < 3; i++)
	{
		if (!(fabsf(g->pmove_org[i]) <= 8388608 && fabsf(g->pmove_vel[i]) <= 8388608 &&
			  fabsf(g->pmove_mins[i]) <= 8388608 && fabsf(g->pmove_maxs[i]) <= 8388608 &&
			  g->pmove_mins[i] <= g->pmove_maxs[i] &&
			  fabsf(g->input_movevalues[i]) <= 8388608 && isfinite(g->input_angles[i])))
			return;
		bounds[0][i] = g->pmove_org[i] + g->pmove_mins[i] - 256;
		bounds[1][i] = g->pmove_org[i] + g->pmove_maxs[i] + 256;
	}

	cmd.buttons = (unsigned int)buttons;
	VectorCopy(g->input_angles, cmd.viewangles);
	cmd.forwardmove = g->input_movevalues[0];
	cmd.sidemove = g->input_movevalues[1];
	cmd.upmove = g->input_movevalues[2];
	VectorCopy(g->pmove_org, pmove.origin);
	VectorCopy(g->pmove_vel, pmove.velocity);
	VectorCopy(g->pmove_mins, pmove.player_mins);
	VectorCopy(g->pmove_maxs, pmove.player_maxs);
	pmove.jump_held = g->pmove_jump_held && *g->pmove_jump_held;
	pmove.waterjumptime = waterjumptime;
	pmove.onground = g->pmove_onground && *g->pmove_onground;
	pmove.pm_type = PM_NORMAL;
	pmove.jump_secs = 0;
	pmove.onladder = false;
	pmove.safeorigin_known = false;
	pmove.skipent = -cl.viewentity;
	PR_SetPmoveGravity(NULL);

	World_AddEntsToPmove(NULL, bounds);
	pmove.cmd = cmd;
	PM_PlayerMove(1);

	PR_SetPmoveGlobals(pmove.origin, pmove.velocity, pmove.player_mins, pmove.player_maxs,
		pmove.jump_held, pmove.waterjumptime, pmove.onground);
}

static void PF_cs_pmove(void)
{
	PMCL_SetMoveVars();
	if (qcvm->argc > 0)
		PF_both_pmove(G_EDICT(OFS_PARM0));
	else
		PF_cs_legacy_pmove();
}

//model stuff
void SetMinMaxSize (edict_t *e, float *minvec, float *maxvec, qboolean rotate);
static void PF_sv_setmodelindex(void)
{
	edict_t	*e			= G_EDICT(OFS_PARM0);
	unsigned int newidx	= G_FLOAT(OFS_PARM1);
	qmodel_t *mod = PR_GetVMModel(newidx);
	e->v.model = (newidx<MAX_MODELS)?PR_SetEngineString(sv.model_precache[newidx]):0;
	PR_InvalidateFindEntvar (qcvm, model);
	e->v.modelindex = newidx;

	if (mod)
	//johnfitz -- correct physics cullboxes for bmodels
	{
		if (mod->type == mod_brush || !sv_gameplayfix_setmodelrealbox.value)
			SetMinMaxSize (e, mod->clipmins, mod->clipmaxs, true);
		else
			SetMinMaxSize (e, mod->mins, mod->maxs, true);
	}
	//johnfitz
	else
		SetMinMaxSize (e, vec3_origin, vec3_origin, true);
}
static void PF_cl_setmodelindex(void)
{
	edict_t	*e		= G_EDICT(OFS_PARM0);
	int newidx		= G_FLOAT(OFS_PARM1);
	qmodel_t *mod = PR_GetVMModel(newidx);
	e->v.model = mod?PR_SetEngineString(mod->name):0;	//FIXME: is this going to cause issues with vid_restart?
	PR_InvalidateFindEntvar (qcvm, model);
	e->v.modelindex = newidx;

	if (mod)
	//johnfitz -- correct physics cullboxes for bmodels
	{
		if (mod->type == mod_brush || !sv_gameplayfix_setmodelrealbox.value)
			SetMinMaxSize (e, mod->clipmins, mod->clipmaxs, true);
		else
			SetMinMaxSize (e, mod->mins, mod->maxs, true);
	}
	//johnfitz
	else
		SetMinMaxSize (e, vec3_origin, vec3_origin, true);
}

static void PF_modelnameforidx(void)
{
	int idx = G_FLOAT(OFS_PARM0);
	qmodel_t *mod = PR_GetVMModel(idx);
	if (mod)
		G_INT(OFS_RETURN) = PR_MakeTempString(mod->name);
	else
		G_INT(OFS_RETURN) = 0;
}

//qc hands these in as floats. converting a negative (or huge) float straight to
//unsigned is undefined - on arm64 it saturates to 0, so a negative index quietly
//aliased to a valid one. compare as float, then narrow.
static qboolean PR_IndexFromFloat(float v, int limit, int *out)
{
	if (!(v >= 0) || v >= (float)limit)	//!(v>=0) also rejects nan
		return false;
	*out = (int)v;
	return true;
}
static void PF_cs_modelframecount(void)
{
	float idx = G_FLOAT(OFS_PARM0);
	qmodel_t *model = (idx > -MAX_MODELS && idx < MAX_MODELS) ? PR_GetVMModel((int)idx) : NULL;
	G_FLOAT(OFS_RETURN) = model ? model->numframes : 0;
}

static void PF_cs_anglesub(void)
{
	double delta = fmod((double)G_FLOAT(OFS_PARM0) - G_FLOAT(OFS_PARM1), 360.0);
	G_FLOAT(OFS_RETURN) = delta > 180 ? delta - 360 : delta < -180 ? delta + 360 : delta;
}

static void PF_cs_changepitch(void)
{
	// FTE operates on self, including when called with its documented entity argument.
	edict_t *self = PROG_TO_EDICT(pr_global_struct->self);
	eval_t *ideal = GetEdictFieldValue(self, qcvm->extfields.idealpitch);
	eval_t *speed = GetEdictFieldValue(self, qcvm->extfields.pitch_speed);
	float current, move;
	if (!ideal || !speed || self->free || self == qcvm->edicts ||
		!isfinite(self->v.angles[PITCH]) || !isfinite(ideal->_float) || !(speed->_float >= 0 && speed->_float <= 360))
		return;
	current = anglemod(fmodf(self->v.angles[PITCH], 360));
	move = fmodf(ideal->_float, 360) - current;
	if (move >= 180)
		move -= 360;
	else if (move <= -180)
		move += 360;
	self->v.angles[PITCH] = anglemod(current + bound(-speed->_float, move, speed->_float));
}

static void PF_cs_getlightstyle(void)
{
	int style;
	G_INT(OFS_RETURN) = 0;
	if (!PR_IndexFromFloat(G_FLOAT(OFS_PARM0), MAX_LIGHTSTYLES, &style))
	{
		VectorClear(G_VECTOR(OFS_PARM1));
		return;
	}
	G_VECTORSET(OFS_PARM1, 1, 1, 1); // native lightstyles modulate all three channels equally
	if (cl_lightstyle[style].length)
		G_INT(OFS_RETURN) = PR_MakeTempString(cl_lightstyle[style].map);
}

static void PF_cs_getlightstylergb(void)
{
	int style;
	float value = PR_IndexFromFloat(G_FLOAT(OFS_PARM0), MAX_LIGHTSTYLES, &style) ?
		R_LightstyleValue(style) / 256.0f : 0;
	G_VECTORSET(OFS_RETURN, value, value, value);
}

static void PF_cs_getlocationname(void)
{
	G_INT(OFS_RETURN) = PR_MakeTempString(LOC_GetLocation(G_VECTOR(OFS_PARM0)));
}

static void PF_frameforname(void)
{
	float modelindex	= G_FLOAT(OFS_PARM0);
	const char *framename	= G_STRING(OFS_PARM1);
	qmodel_t *mod = (modelindex > -65536 && modelindex < 65536)?PR_GetVMModel((int)modelindex):NULL;
	aliashdr_t *alias;

	G_FLOAT(OFS_RETURN) = -1;
	if (mod && mod->type == mod_alias && (alias = Mod_Extradata(mod)))
	{
		int i;
		for (i = 0; i < alias->numframes; i++)
		{
			if (!strcmp(alias->frames[i].name, framename))
			{
				G_FLOAT(OFS_RETURN) = i;
				break;
			}
		}
	}
}
static void PF_frametoname(void)
{
	float modelindex	= G_FLOAT(OFS_PARM0);
	float framenumf		= G_FLOAT(OFS_PARM1);
	int framenum;
	qmodel_t *mod = (modelindex > -65536 && modelindex < 65536)?PR_GetVMModel((int)modelindex):NULL;
	aliashdr_t *alias;

	if (mod && mod->type == mod_alias && (alias = Mod_Extradata(mod)) &&
		PR_IndexFromFloat(framenumf, alias->numframes, &framenum))
		G_INT(OFS_RETURN) = PR_SetEngineString(alias->frames[framenum].name);
	else
		G_INT(OFS_RETURN) = 0;
}
static void PF_frameduration(void)
{
	float modelindex	= G_FLOAT(OFS_PARM0);
	float framenumf		= G_FLOAT(OFS_PARM1);
	int framenum;
	qmodel_t *mod = (modelindex > -65536 && modelindex < 65536)?PR_GetVMModel((int)modelindex):NULL;
	aliashdr_t *alias;

	G_FLOAT(OFS_RETURN) = 0;
	if (mod && mod->type == mod_alias && (alias = Mod_Extradata(mod)) &&
		PR_IndexFromFloat(framenumf, alias->numframes, &framenum))
		G_FLOAT(OFS_RETURN) = alias->frames[framenum].numposes * alias->frames[framenum].interval;
}
static void PF_getsurfacenumpoints(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int surfidx;
	unsigned int modelindex = ed->v.modelindex;
	qmodel_t *mod = PR_GetVMModel(modelindex);

	if (mod && mod->type == mod_brush && !mod->needload &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM1), mod->nummodelsurfaces, &surfidx))
	{
		surfidx += mod->firstmodelsurface;
		G_FLOAT(OFS_RETURN) = mod->surfaces[surfidx].numedges;
	}
	else
		G_FLOAT(OFS_RETURN) = 0;
}
static mvertex_t *PF_getsurfacevertex(qmodel_t *mod, msurface_t *surf, unsigned int vert)
{
	signed int edge = mod->surfedges[vert+surf->firstedge];
	if (edge >= 0)
		return &mod->vertexes[mod->edges[edge].v[0]];
	else
		return &mod->vertexes[mod->edges[-edge].v[1]];
}
static void PF_getsurfacepoint(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int surfidx;
	int point;
	qmodel_t *mod = PR_GetVMModel(ed->v.modelindex);

	if (mod && mod->type == mod_brush && !mod->needload &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM1), mod->nummodelsurfaces, &surfidx) &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM2), mod->surfaces[surfidx+mod->firstmodelsurface].numedges, &point))
	{
		mvertex_t *v = PF_getsurfacevertex(mod, &mod->surfaces[surfidx+mod->firstmodelsurface], point);
		VectorCopy(v->position, G_VECTOR(OFS_RETURN));
	}
	else
	{
		G_FLOAT(OFS_RETURN+0) = 0;
		G_FLOAT(OFS_RETURN+1) = 0;
		G_FLOAT(OFS_RETURN+2) = 0;
	}
}
static void PF_getsurfacenumtriangles(void)
{	//for q3bsp compat (which this engine doesn't support, so its fairly simple)
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int surfidx;
	qmodel_t *mod = PR_GetVMModel(ed->v.modelindex);

	if (mod && mod->type == mod_brush && !mod->needload &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM1), mod->nummodelsurfaces, &surfidx))
		G_FLOAT(OFS_RETURN) = (mod->surfaces[surfidx+mod->firstmodelsurface].numedges-2);	//q1bsp is only triangle fans
	else
		G_FLOAT(OFS_RETURN) = 0;
}
static void PF_getsurfacetriangle(void)
{	//for q3bsp compat (which this engine doesn't support, so its fairly simple)
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int surfidx;
	int triangleidx;
	qmodel_t *mod = PR_GetVMModel(ed->v.modelindex);

	if (mod && mod->type == mod_brush && !mod->needload &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM1), mod->nummodelsurfaces, &surfidx) &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM2), mod->surfaces[surfidx+mod->firstmodelsurface].numedges-2, &triangleidx))
	{
		G_FLOAT(OFS_RETURN+0) = 0;
		G_FLOAT(OFS_RETURN+1) = triangleidx+1;
		G_FLOAT(OFS_RETURN+2) = triangleidx+2;
	}
	else
	{
		G_FLOAT(OFS_RETURN+0) = 0;
		G_FLOAT(OFS_RETURN+1) = 0;
		G_FLOAT(OFS_RETURN+2) = 0;
	}
}
static void PF_getsurfacenormal(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int surfidx;
	qmodel_t *mod = PR_GetVMModel(ed->v.modelindex);

	if (mod && mod->type == mod_brush && !mod->needload &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM1), mod->nummodelsurfaces, &surfidx))
	{
		surfidx += mod->firstmodelsurface;
		VectorCopy(mod->surfaces[surfidx].plane->normal, G_VECTOR(OFS_RETURN));
		if (mod->surfaces[surfidx].flags & SURF_PLANEBACK)
			VectorInverse(G_VECTOR(OFS_RETURN));
	}
	else
		VectorClear(G_VECTOR(OFS_RETURN));
}
static void PF_getsurfacetexture(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int surfidx;
	qmodel_t *mod = PR_GetVMModel(ed->v.modelindex);

	if (mod && mod->type == mod_brush && !mod->needload &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM1), mod->nummodelsurfaces, &surfidx))
	{
		surfidx += mod->firstmodelsurface;
		G_INT(OFS_RETURN) = PR_SetEngineString(mod->surfaces[surfidx].texinfo->texture->name);
	}
	else
		G_INT(OFS_RETURN) = 0;
}

#define NEARSURFACE_MAXDIST		16	//units. the cutoff explained in PF_getsurfacenearpoint
#define NEARSURFACE_BOUNDSPAD	1	//units of rounding slack around a face's bounds
#define NEARSURFACE_CACHEDIST	384
#define NEARSURFACE_CACHEHIT	320
#define NEARSURFACE_CACHESIZE	16384
#define NEARSURFACE_CACHES		4

//checks whether p lies within a face's bounding box expanded by pad (rejects NaNs)
static qboolean getsurface_inbounds(const vec3_t p, const msurface_t *s, float pad)
{
	return p[0] >= s->mins[0] - pad && p[0] <= s->maxs[0] + pad &&
		p[1] >= s->mins[1] - pad && p[1] <= s->maxs[1] + pad &&
		p[2] >= s->mins[2] - pad && p[2] <= s->maxs[2] + pad;
}

//squared distance from a point to a face's bounding box
static float getsurface_boxdist2(const vec3_t p, const msurface_t *s)
{
	float d, total = 0;
	int k;

	for (k = 0; k < 3; k++)
	{
		d = s->mins[k] - p[k];
		if (d < 0)
			d = p[k] - s->maxs[k];
		if (d > 0)
			total += d * d;
	}
	return total;
}

static float getsurface_clippointpoly(qmodel_t *model, msurface_t *surf, vec3_t point, vec3_t bestcpoint, float bestdist)
{
	int e, edge;
	vec3_t edgedir, rel, cross, cpoint, onplane, edgepoint, temp;
	mvertex_t *v1, *v2;
	float dist, side, t, len2, edist, bestedge;
	qboolean pos = false, neg = false;

	if (surf->numedges <= 0)
		return bestdist;

	dist = DotProduct(point, surf->plane->normal) - surf->plane->dist;

	//the plane distance never exceeds the face distance, so this rejects safely
	if (dist*dist < bestdist)
	{
		//closest point on the finite face: the plane projection when it lies
		//inside the polygon, otherwise the closest point on its boundary.
		//(clamping against each edge line in turn is not exact near corners.)
		VectorMA(point, -dist, surf->plane->normal, onplane);
		VectorCopy(onplane, edgepoint);
		bestedge = -1;
		for (e = surf->firstedge; e < surf->firstedge+surf->numedges; e++)
		{
			edge = model->surfedges[e];
			if (edge < 0)
			{
				v1 = &model->vertexes[model->edges[-edge].v[1]];
				v2 = &model->vertexes[model->edges[-edge].v[0]];
			}
			else
			{
				v1 = &model->vertexes[model->edges[edge].v[0]];
				v2 = &model->vertexes[model->edges[edge].v[1]];
			}

			//which side of this edge? winding-independent: only consistency matters
			VectorSubtract(v2->position, v1->position, edgedir);
			VectorSubtract(onplane, v1->position, rel);
			CrossProduct(edgedir, rel, cross);
			side = DotProduct(cross, surf->plane->normal);
			if (side > 0)
				pos = true;
			else if (side < 0)
				neg = true;

			//closest point on this edge segment
			len2 = DotProduct(edgedir, edgedir);
			t = len2 > 0 ? DotProduct(rel, edgedir) / len2 : 0;
			t = CLAMP(0.f, t, 1.f);
			VectorMA(v1->position, t, edgedir, temp);
			VectorSubtract(temp, onplane, rel);
			edist = DotProduct(rel, rel);
			if (bestedge < 0 || edist < bestedge)
			{
				bestedge = edist;
				VectorCopy(temp, edgepoint);
			}
		}
		//on both sides of some edges (or collinear with all of them on a zero-area face)
		//= outside the face. clamping out-of-bounds projections to the nearest edge also
		//guards against malformed faces and keeps every result within mins/maxs +/- BOUNDSPAD.
		if (pos == neg || !getsurface_inbounds(onplane, surf, NEARSURFACE_BOUNDSPAD))
			VectorCopy(edgepoint, cpoint);
		else
			VectorCopy(onplane, cpoint);

		VectorSubtract(cpoint, point, temp);
		dist = DotProduct(temp, temp);
		if (dist < bestdist)
		{
			bestdist = dist;
			VectorCopy(cpoint, bestcpoint);
		}
	}
	return bestdist;
}

//getsurfacenearpoint cache, adapted from temx's vkQuake change (6eab949, 023d6e5).
//mods like arcane dimensions query the surface under every pellet and projectile
//impact; on large maps without no_surfacecheck, scanning every world face spikes
//server frame times. each cached list records world faces whose plane and bounds
//lie within CACHEDIST of its center. since getsurface_clippointpoly always returns
//a point within mins/maxs +/- BOUNDSPAD, any face within MAXDIST of a query within
//CACHEHIT of the center has plane and box distance < CACHEHIT + MAXDIST + sqrt(3)*BOUNDSPAD
//(~337.7 < 384), so cached lookups match a full scan in order, ties included.
typedef struct
{
	qmodel_t		*model;		//null when empty. only ever the world model
	int				modgen;		//mod_generation when filled, so reloads invalidate it
	unsigned int	lastused;
	vec3_t			point;
	int				numfaces;
	int				faces[NEARSURFACE_CACHESIZE];
} nearsurfacecache_t;
static nearsurfacecache_t nearsurface_cache[NEARSURFACE_CACHES];
static unsigned int nearsurface_cachetick;

//uncomment to check every cached lookup against a full scan, warning on any mismatch
//#define NEARSURFACE_CACHE_VERIFY

// #438 float(entity e, vector p) getsurfacenearpoint (DP_QC_GETSURFACE)
static void PF_getsurfacenearpoint(void)
{
	qmodel_t *model;
	edict_t *ent;
	msurface_t *surf, *s;
	nearsurfacecache_t *cache = NULL;
	int i;
	float *point;

	vec3_t cpoint = {0,0,0}, delta;
	float bestdist, dist, planedist, hitpad, scanpad;
	int bestsurf = -1;
	qboolean cacheable;

	ent = G_EDICT(OFS_PARM0);
	point = G_VECTOR(OFS_PARM1);

	G_FLOAT(OFS_RETURN) = -1;

	model = PR_GetVMModel(ent->v.modelindex);

	if (!model || model->type != mod_brush || model->needload)
		return;

	//squared distance. the 16-unit cutoff lets the bounds and plane tests skip the
	//edge work on most faces of huge maps (eg ad_azad); faces with none strictly
	//closer return -1. an unrestricted query would want a bsp node walk instead.
	bestdist = NEARSURFACE_MAXDIST * NEARSURFACE_MAXDIST;
	hitpad = NEARSURFACE_MAXDIST + NEARSURFACE_BOUNDSPAD + 1;

	//world only: brush submodels are small and shouldn't evict the world's cached lists.
	cacheable = (model == qcvm->worldmodel);

	//all polies, we can skip parts. special case.
	surf = model->surfaces + model->firstmodelsurface;

	if (cacheable)
	{
		for (i = 0; i < NEARSURFACE_CACHES; i++)
		{
			if (nearsurface_cache[i].model != model || nearsurface_cache[i].modgen != mod_generation)
				continue;
			VectorSubtract(point, nearsurface_cache[i].point, delta);
			if (DotProduct(delta, delta) < NEARSURFACE_CACHEHIT * NEARSURFACE_CACHEHIT)
			{
				cache = &nearsurface_cache[i];
				cache->lastused = ++nearsurface_cachetick;
				break;
			}
		}
	}

	if (cache)
	{
		for (i = 0; i < cache->numfaces; i++)
		{
			s = surf + cache->faces[i];
			if (!getsurface_inbounds(point, s, hitpad))
				continue;
			planedist = DotProduct(point, s->plane->normal) - s->plane->dist;
			if (planedist*planedist < bestdist)
			{
				dist = getsurface_clippointpoly(model, s, point, cpoint, bestdist);
				if (dist < bestdist)
				{
					bestdist = dist;
					bestsurf = cache->faces[i];
				}
			}
		}
	}
	else
	{
		if (cacheable)
		{
			unsigned int bestage = 0;
			int slot = 0;

			for (i = 0; i < NEARSURFACE_CACHES; i++)
			{
				unsigned int age;
				if (nearsurface_cache[i].model != model || nearsurface_cache[i].modgen != mod_generation)
				{
					slot = i;
					break;
				}
				age = nearsurface_cachetick - nearsurface_cache[i].lastused;
				if (age >= bestage)
				{
					bestage = age;
					slot = i;
				}
			}
			cache = &nearsurface_cache[slot];
			cache->model = model;
			cache->modgen = mod_generation;
			cache->lastused = ++nearsurface_cachetick;
			VectorCopy(point, cache->point);
			cache->numfaces = 0;
		}
		scanpad = cache ? NEARSURFACE_CACHEDIST : hitpad;
		for (i = 0; i < model->nummodelsurfaces; i++, surf++)
		{
			if (!getsurface_inbounds(point, surf, scanpad))
				continue;
			//the same plane test getsurface_clippointpoly starts with, done here so most
			//faces cost no call, and so the cache can keep the faces near this point
			planedist = DotProduct(point, surf->plane->normal) - surf->plane->dist;
			planedist *= planedist;
			if (planedist < bestdist && getsurface_inbounds(point, surf, hitpad))
			{
				dist = getsurface_clippointpoly(model, surf, point, cpoint, bestdist);
				if (dist < bestdist)
				{
					bestdist = dist;
					bestsurf = i;
				}
			}
			if (cache && planedist < NEARSURFACE_CACHEDIST * NEARSURFACE_CACHEDIST &&
				getsurface_boxdist2(point, surf) < NEARSURFACE_CACHEDIST * NEARSURFACE_CACHEDIST)
			{
				if (cache->numfaces == NEARSURFACE_CACHESIZE)
				{	//too much nearby to be worth it. leave this slot empty
					cache->model = NULL;
					cache = NULL;
					scanpad = hitpad;
				}
				else
					cache->faces[cache->numfaces++] = i;
			}
		}
		cache = NULL;	//nothing for the check below to compare
	}
#ifdef NEARSURFACE_CACHE_VERIFY
	if (cache)
	{
		int cachedsurf = bestsurf;
		float cacheddist = bestdist;

		bestsurf = -1;
		bestdist = NEARSURFACE_MAXDIST * NEARSURFACE_MAXDIST;
		s = model->surfaces + model->firstmodelsurface;
		for (i = 0; i < model->nummodelsurfaces; i++, s++)
		{
			dist = getsurface_clippointpoly(model, s, point, cpoint, bestdist);
			if (dist < bestdist)
			{
				bestdist = dist;
				bestsurf = i;
			}
		}
		if (bestsurf != cachedsurf || bestdist != cacheddist)
			Con_Warning("getsurfacenearpoint cache mismatch: %d != %d, %f != %f\n", bestsurf, cachedsurf, bestdist, cacheddist);
	}
#endif
	G_FLOAT(OFS_RETURN) = bestsurf;
}

// #439 vector(entity e, float s, vector p) getsurfaceclippedpoint (DP_QC_GETSURFACE)
static void PF_getsurfaceclippedpoint(void)
{
	qmodel_t *model;
	edict_t *ent;
	msurface_t *surf;
	float *point;
	int surfnum;

	float *result = G_VECTOR(OFS_RETURN);

	ent = G_EDICT(OFS_PARM0);
	point = G_VECTOR(OFS_PARM2);

	VectorCopy(point, result);

	model = PR_GetVMModel(ent->v.modelindex);

	if (!model || model->type != mod_brush || model->needload)
		return;
	if (!PR_IndexFromFloat(G_FLOAT(OFS_PARM1), model->nummodelsurfaces, &surfnum))	//like fteqw, reject negative surface numbers too
		return;

	//all polies, we can skip parts. special case.
	surf = model->surfaces + model->firstmodelsurface + surfnum;
	getsurface_clippointpoly(model, surf, point, result, 0x7fffffff);
}

enum
{
	SPA_POSITION	= 0,
	SPA_S_AXIS		= 1,
	SPA_T_AXIS		= 2,
	SPA_R_AXIS		= 3,	//normal
	SPA_TEXCOORDS0	= 4,
	SPA_LIGHTMAP0_TEXCOORDS	= 5,
	SPA_LIGHTMAP0_COLOR		= 6,
};
static void PF_getsurfacepointattribute(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int surfidx;
	int point;
	int attribute;

	qmodel_t *mod = PR_GetVMModel(ed->v.modelindex);

	if (mod && mod->type == mod_brush && !mod->needload &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM1), mod->nummodelsurfaces, &surfidx) &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM2), mod->surfaces[mod->firstmodelsurface+surfidx].numedges, &point) &&
		PR_IndexFromFloat(G_FLOAT(OFS_PARM3), SPA_LIGHTMAP0_COLOR + 1, &attribute))
	{
		msurface_t *fa = &mod->surfaces[surfidx+mod->firstmodelsurface];
		mvertex_t *v = PF_getsurfacevertex(mod, fa, point);
		switch(attribute)
		{
		default:
			Con_Warning("PF_getsurfacepointattribute: attribute %d not supported\n", attribute);
			G_FLOAT(OFS_RETURN+0) = 0;
			G_FLOAT(OFS_RETURN+1) = 0;
			G_FLOAT(OFS_RETURN+2) = 0;
			break;
		case SPA_POSITION:
			VectorCopy(v->position, G_VECTOR(OFS_RETURN));
			break;
		case SPA_S_AXIS:
		case SPA_T_AXIS:
			{
				//figure out how similar to the normal it is, and negate any influence, so that its perpendicular
				float sc = -DotProduct(fa->plane->normal, fa->texinfo->vecs[attribute-1]);
				VectorMA(fa->texinfo->vecs[attribute-1], sc, fa->plane->normal, G_VECTOR(OFS_RETURN));
				VectorNormalize(G_VECTOR(OFS_RETURN));
			}
			break;
		case SPA_R_AXIS: //normal
			VectorCopy(fa->plane->normal, G_VECTOR(OFS_RETURN));
			if (fa->flags & SURF_PLANEBACK)
				VectorInverse(G_VECTOR(OFS_RETURN));
			break;
		case SPA_TEXCOORDS0:
			G_FLOAT(OFS_RETURN+0) = (DotProduct(v->position, fa->texinfo->vecs[0]) + fa->texinfo->vecs[0][3]) / fa->texinfo->texture->width;
			G_FLOAT(OFS_RETURN+1) = (DotProduct(v->position, fa->texinfo->vecs[1]) + fa->texinfo->vecs[1][3]) / fa->texinfo->texture->height;
			G_FLOAT(OFS_RETURN+2) = 0;
			break;
		case SPA_LIGHTMAP0_TEXCOORDS: //lmst coord, not actually very useful
			G_FLOAT(OFS_RETURN+0) = (DotProduct(v->position, fa->texinfo->vecs[0]) + fa->texinfo->vecs[0][3] + fa->light_s) / LMBLOCK_WIDTH;
			G_FLOAT(OFS_RETURN+1) = (DotProduct(v->position, fa->texinfo->vecs[1]) + fa->texinfo->vecs[1][3] + fa->light_t) / LMBLOCK_HEIGHT;
			G_FLOAT(OFS_RETURN+2) = 0;
			break;
		case SPA_LIGHTMAP0_COLOR: //colour
			G_FLOAT(OFS_RETURN+0) = 1;
			G_FLOAT(OFS_RETURN+1) = 1;
			G_FLOAT(OFS_RETURN+2) = 1;
			break;
		}
	}
	else
	{
		G_FLOAT(OFS_RETURN+0) = 0;
		G_FLOAT(OFS_RETURN+1) = 0;
		G_FLOAT(OFS_RETURN+2) = 0;
	}
}
static void PF_sv_getlight(void)
{
	qmodel_t *om = cl.worldmodel;
	float *point = G_VECTOR(OFS_PARM0);

	cl.worldmodel = qcvm->worldmodel;	//R_LightPoint is really clientside, so if its called from ssqc then try to make things work regardless
	if (isDedicated && qcvm == &sv.qcvm)
		R_AnimateServerLight(sv.lightstyles, qcvm->time);

	//FIXME: seems like quakespasm doesn't do lits for model lighting, so we won't either.
	G_FLOAT(OFS_RETURN+0) = G_FLOAT(OFS_RETURN+1) = G_FLOAT(OFS_RETURN+2) = R_LightPoint(point) / 255.0;

	cl.worldmodel = om;
}
#define PF_cl_getlight PF_sv_getlight

//server/client stuff
static void PF_checkcommand(void)
{
	const char *name = G_STRING(OFS_PARM0);
	if (Cmd_Exists(name))
		G_FLOAT(OFS_RETURN) = 1;
	else if (Cmd_AliasExists(name))
		G_FLOAT(OFS_RETURN) = 2;
	else if (Cvar_FindVar(name))
		G_FLOAT(OFS_RETURN) = 3;
	else
		G_FLOAT(OFS_RETURN) = 0;
}
static void PF_setcolors(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	int newcol				= G_FLOAT(OFS_PARM1);
	unsigned int i			= NUM_FOR_EDICT(ed)-1;
	if (i >= (unsigned int)svs.maxclients)
	{
		Con_Printf ("tried to setcolor a non-client\n");
		return;
	}

	SV_UpdateInfo(i+1, "topcolor",    va("%i", (newcol>>4)&0xf));
	SV_UpdateInfo(i+1, "bottomcolor", va("%i", (newcol>>0)&0xf));
}
static void PF_clientcommand(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	const char *str			= G_STRING(OFS_PARM1);
	unsigned int i			= NUM_FOR_EDICT(ed)-1;
	if (i < (unsigned int)svs.maxclients && svs.clients[i].active)
	{
		client_t *ohc = host_client;
		host_client = &svs.clients[i];
		Cmd_ExecuteString (str, src_client);
		host_client = ohc;
	}
	else
		Con_Printf("PF_clientcommand: not a client\n");
}
static void PF_clienttype(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	unsigned int i			= NUM_FOR_EDICT(ed)-1;
	if (i >= (unsigned int)svs.maxclients)
	{
		G_FLOAT(OFS_RETURN) = 3;	//CLIENTTYPE_NOTACLIENT
		return;
	}
	if (svs.clients[i].active)
	{
		if (svs.clients[i].netconnection)
			G_FLOAT(OFS_RETURN) = 1;//CLIENTTYPE_REAL;
		else
			G_FLOAT(OFS_RETURN) = 2;//CLIENTTYPE_BOT;
	}
	else
		G_FLOAT(OFS_RETURN) = 0;//CLIENTTYPE_DISCONNECTED;
}
static void PF_spawnclient(void)
{
	edict_t *ent;
	unsigned int i;
	if (svs.maxclients)
	for (i = svs.maxclients; i --> 0; )
	{
		if (!svs.clients[i].active)
		{
			svs.clients[i].netconnection = NULL;	//botclients have no net connection, obviously.
			SV_ConnectClient(i);
			svs.clients[i].spawned = true;
			ent = svs.clients[i].edict;
			memset (&ent->v, 0, qcvm->progs->entityfields * 4);
			ent->v.colormap = NUM_FOR_EDICT(ent);
			ent->v.team = (svs.clients[i].colors & 15) + 1;
			ent->v.netname = PR_SetEngineString(svs.clients[i].name);
			PR_InvalidateFindCache (qcvm);
			RETURN_EDICT(ent);
			return;
		}
	}
	RETURN_EDICT(qcvm->edicts);
}
static void PF_dropclient(void)
{
	edict_t	*ed				= G_EDICT(OFS_PARM0);
	unsigned int i			= NUM_FOR_EDICT(ed)-1;
	if (i < (unsigned int)svs.maxclients && svs.clients[i].active)
	{	//FIXME: should really set a flag or something, to avoid recursion issues.
		client_t *ohc = host_client;
		host_client = &svs.clients[i];
		SV_DropClient (false);
		host_client = ohc;
	}
}

//console/cvar stuff
static void PF_print(void)
{
	int i; 
	for (i = 0; i < qcvm->argc; i++)
		Con_Printf("%s", G_STRING(OFS_PARM0 + i*3));
}
static void PF_cvar_string(void)
{
	const char *name = G_STRING(OFS_PARM0);
	cvar_t *var = Cvar_FindVarForGamecode(name);	// woods #remotecmd
	if (var && var->string)
	{
		//cvars can easily change values.
		//this would result in leaks/exploits/slowdowns if the qc spams calls to cvar_string+changes.
		//so keep performance consistent, even if this is going to be slower.
		char *temp = PR_GetTempString();
		q_strlcpy(temp, var->string, STRINGTEMP_LENGTH);
		G_INT(OFS_RETURN) = PR_SetEngineString(temp);
	}
	else if (!strcmp(name, "game"))
	{	//game looks like a cvar in most other respects (and is a cvar in fte). let cvar_string work on it as a way to find out the current gamedir.
		char *temp = PR_GetTempString();
		q_strlcpy(temp, COM_GetGameNames(true), STRINGTEMP_LENGTH);
		G_INT(OFS_RETURN) = PR_SetEngineString(temp);
	}
	else
		G_INT(OFS_RETURN) = 0;
}
static void PF_cvar_defstring(void)
{
	const char *name = G_STRING(OFS_PARM0);
	cvar_t *var = Cvar_FindVarForGamecode(name);	// woods #remotecmd
	if (var && var->default_string)
		G_INT(OFS_RETURN) = PR_MakeTempString(var->default_string);
	else
		G_INT(OFS_RETURN) = 0;
}
//description of a cvar that gamecode may see, or NULL. descriptions.json also has
//commands, so the cvar must exist. after daniel svensson's ezquake (8f6b74aa)
static const char *PR_CvarDescription(const char *name)
{
	cvar_t *var = Cvar_FindVarForGamecode(name);	// woods #remotecmd
	return var ? Desc_Long(var->name) : NULL;
}
static void PF_cvar_type(void)
{
	const char	*str = G_STRING(OFS_PARM0);
	int ret = 0;
	cvar_t *v;

	v = Cvar_FindVar(str);
	if (v)
	{
		ret |= 1; // CVAR_EXISTS
		if(v->flags & CVAR_ARCHIVE)
			ret |= 2; // CVAR_TYPE_SAVED
//		if(v->flags & CVAR_NOTFROMSERVER)
//			ret |= 4; // CVAR_TYPE_PRIVATE
		if(!(v->flags & CVAR_USERDEFINED))
			ret |= 8; // CVAR_TYPE_ENGINE
		if (PR_CvarDescription(str))
			ret |= 16; // CVAR_TYPE_HASDESCRIPTION
	}
	G_FLOAT(OFS_RETURN) = ret;
}
static void PF_cvar_description(void)
{
	//descriptions stay loaded, and some are too long for a tempstring.
	G_INT(OFS_RETURN) = PR_SetEngineString(PR_CvarDescription(G_STRING(OFS_PARM0)));
}
static void PF_registercvar(void)
{
	const char *name = G_STRING(OFS_PARM0);
	const char *value = (qcvm->argc>1)?G_STRING(OFS_PARM1):"";
	unsigned int dpflags = (qcvm->argc>2)?(unsigned int)G_FLOAT(OFS_PARM2):0;
	unsigned int flags = 0;
	cvar_t *var;

	//dp's flag bits, as understood by fte. anything without a quakespasm equivalent is
	//reported rather than silently dropped, so a mod does not think it got what it asked for.
	if (dpflags & (1u<<5))	{dpflags &= ~(1u<<5); flags |= CVAR_ARCHIVE;}
	if (dpflags & (1u<<8))	{dpflags &= ~(1u<<8); flags |= CVAR_SERVERINFO;}
	if (dpflags & (1u<<9))	{dpflags &= ~(1u<<9); flags |= CVAR_USERINFO;}
	if (dpflags)
		Con_DPrintf("registercvar(\"%s\"): unsupported flags %#x ignored\n", name, dpflags);

	if (Cvar_FindVar(name))
		G_FLOAT(OFS_RETURN) = 0;	//already exists, so this is a no-op
	else if ((var = Cvar_Create(name, value)))
	{
		var->flags |= flags;
		G_FLOAT(OFS_RETURN) = 1;
	}
	else
		G_FLOAT(OFS_RETURN) = 0;
}

//temp entities + networking
static void PF_WriteString2(void)
{	//writes a string without the null. a poor-man's strcat.
	const char *string = G_STRING(OFS_PARM1);
	SZ_Write (WriteDest(), string, Q_strlen(string));
}
static void PF_WriteFloat(void)
{	//curiously, this was missing in vanilla.
	MSG_WriteFloat(WriteDest(), G_FLOAT(OFS_PARM1));
}
static void PF_WriteDouble(void)
{
	MSG_WriteDouble(WriteDest(), G_DOUBLE(OFS_PARM1));
}
static void PF_WriteInt(void)
{
	MSG_WriteLong(WriteDest(), G_INT(OFS_PARM1));
}
static void PF_WriteInt64(void)
{
	MSG_WriteInt64(WriteDest(), G_INT64(OFS_PARM1));
}
static void PF_WriteUInt64(void)
{
	MSG_WriteUInt64(WriteDest(), G_UINT64(OFS_PARM1));
}

static void PF_sv_te_blooddp(void)
{	//blood is common enough that we should emulate it for when engines do actually support it.
	float *org = G_VECTOR(OFS_PARM0);
	float *dir = G_VECTOR(OFS_PARM1);
	float color = 73;
	float count = G_FLOAT(OFS_PARM2);
	//255 is the explosion marker, so stay below it.
	SV_StartParticle (org, dir, color, CLAMP(0.f, count, 254.f));
}
static void PF_sv_te_bloodqw(void)
{	//qw tried to strip a lot.
	float *org = G_VECTOR(OFS_PARM0);
	float *dir = vec3_origin;
	float color = 73;
	float count = G_FLOAT(OFS_PARM1)*20;
	//255 is the explosion marker, so stay below it.
	SV_StartParticle (org, dir, color, CLAMP(0.f, count, 254.f));
}
static void PF_sv_te_lightningblood(void)
{	//a qw builtin, to replace particle.
	float *org = G_VECTOR(OFS_PARM0);
	vec3_t dir = {0, 0, -100};
	float color = 20;
	float count = 225;
	SV_StartParticle (org, dir, color, count);
}
static void PF_sv_te_muzzleflash(void)
{
	edict_t *ent = G_EDICT(OFS_PARM0);
	ent->v.effects = (unsigned)ent->v.effects | EF_MUZZLEFLASH;
}
static void PF_cl_te_muzzleflash(void)
{
	edict_t *ent = G_EDICT(OFS_PARM0);
	vec3_t		fv, rv, uv;

	dlight_t *dl = CL_AllocDlight (-NUM_FOR_EDICT(ent));
	VectorCopy (ent->v.origin,  dl->origin);
	dl->origin[2] += 16;
	AngleVectors (ent->v.angles, fv, rv, uv);

	VectorMA (dl->origin, 18, fv, dl->origin);
	dl->radius = 200 + (rand()&31);
	dl->minlight = 32;
	dl->die = cl.time + 0.1;
}
static void PF_sv_te_spike(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_SPIKE);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PVS_U, org, 0, 0);
}
static void PF_cl_te_spike(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_SPIKE"))
		R_RunParticleEffect (pos, vec3_origin, 0, 10);
	if ( rand() % 5 )
		S_StartSound (-1, 0, S_PrecacheSound ("weapons/tink1.wav"), pos, 1, 1);
	else
	{
		int rnd = rand() & 3;
		if (rnd == 1)
			S_StartSound (-1, 0, S_PrecacheSound ("weapons/ric1.wav"), pos, 1, 1);
		else if (rnd == 2)
			S_StartSound (-1, 0, S_PrecacheSound ("weapons/ric2.wav"), pos, 1, 1);
		else
			S_StartSound (-1, 0, S_PrecacheSound ("weapons/ric3.wav"), pos, 1, 1);
	}
}
static void PF_sv_te_superspike(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_SUPERSPIKE);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PVS_U, org, 0, 0);
}
static void PF_cl_te_superspike(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_SUPERSPIKE"))
		R_RunParticleEffect (pos, vec3_origin, 0, 20);

	if ( rand() % 5 )
		S_StartSound (-1, 0, S_PrecacheSound ("weapons/tink1.wav"), pos, 1, 1);
	else
	{
		int rnd = rand() & 3;
		if (rnd == 1)
			S_StartSound (-1, 0, S_PrecacheSound ("weapons/ric1.wav"), pos, 1, 1);
		else if (rnd == 2)
			S_StartSound (-1, 0, S_PrecacheSound ("weapons/ric2.wav"), pos, 1, 1);
		else
			S_StartSound (-1, 0, S_PrecacheSound ("weapons/ric3.wav"), pos, 1, 1);
	}
}
static void PF_sv_te_gunshot(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	//float count = G_FLOAT(OFS_PARM1)*20;
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_GUNSHOT);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PVS_U, org, 0, 0);
}
static void PF_cl_te_gunshot(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	int rnd = 20;
	if (PScript_RunParticleEffectTypeString(pos, NULL, rnd, "TE_GUNSHOT"))
		R_RunParticleEffect (pos, vec3_origin, 0, rnd);
}
static void PF_sv_te_explosion(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_EXPLOSION);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, org, 0, 0);
}
static void PF_cl_te_explosion(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	dlight_t *dl;
	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_EXPLOSION"))
		R_ParticleExplosion (pos);
	dl = CL_AllocDlight (0);
	VectorCopy (pos, dl->origin);
	dl->radius = 350;
	dl->die = cl.time + 0.5;
	dl->decay = 300;
	S_StartSound (-1, 0, S_PrecacheSound ("weapons/r_exp3.wav"), pos, 1, 1);
}
static void PF_sv_te_tarexplosion(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_TAREXPLOSION);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, org, 0, 0);
}
static void PF_cl_te_tarexplosion(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_TAREXPLOSION"))
		R_BlobExplosion (pos);
	S_StartSound (-1, 0, S_PrecacheSound ("weapons/r_exp3.wav"), pos, 1, 1);
}
static void PF_sv_te_lightning1(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_LIGHTNING1);
	MSG_WriteShort(&sv.datagram, NUM_FOR_EDICT(ed));
	MSG_WriteCoord(&sv.datagram, start[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, start[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, start[2], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, start, 0, 0);
}
static void PF_cl_te_lightning1(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);

	CL_UpdateBeam (Mod_ForName("progs/bolt.mdl", true), "TE_LIGHTNING1", "TE_LIGHTNING1_END", -NUM_FOR_EDICT(ed), start, end);
}
static void PF_sv_te_lightning2(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_LIGHTNING2);
	MSG_WriteShort(&sv.datagram, NUM_FOR_EDICT(ed));
	MSG_WriteCoord(&sv.datagram, start[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, start[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, start[2], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, start, 0, 0);
}
static void PF_cl_te_lightning2(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);

	CL_UpdateBeam (Mod_ForName("progs/bolt2.mdl", true), "TE_LIGHTNING2", "TE_LIGHTNING2_END", -NUM_FOR_EDICT(ed), start, end);
}
static void PF_sv_te_wizspike(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_WIZSPIKE);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, org, 0, 0);
}
static void PF_cl_te_wizspike(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_WIZSPIKE"))
		R_RunParticleEffect (pos, vec3_origin, 20, 30);
	S_StartSound (-1, 0, S_PrecacheSound ("wizard/hit.wav"), pos, 1, 1);
}
static void PF_sv_te_knightspike(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_KNIGHTSPIKE);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, org, 0, 0);
}
static void PF_cl_te_knightspike(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_KNIGHTSPIKE"))
		R_RunParticleEffect (pos, vec3_origin, 226, 20);
	S_StartSound (-1, 0, S_PrecacheSound ("hknight/hit.wav"), pos, 1, 1);
}
static void PF_sv_te_lightning3(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_LIGHTNING3);
	MSG_WriteShort(&sv.datagram, NUM_FOR_EDICT(ed));
	MSG_WriteCoord(&sv.datagram, start[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, start[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, start[2], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, end[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, start, 0, 0);
}
static void PF_cl_te_lightning3(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);

	CL_UpdateBeam (Mod_ForName("progs/bolt3.mdl", true), "TE_LIGHTNING3", "TE_LIGHTNING3_END", -NUM_FOR_EDICT(ed), start, end);
}
static void PF_sv_te_lavasplash(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.datagram, svc_temp_entity);
	MSG_WriteByte(&sv.datagram, TE_LAVASPLASH);
	MSG_WriteCoord(&sv.datagram, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.datagram, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, org, 0, 0);
}
static void PF_cl_te_lavasplash(void)
{
	float *pos = G_VECTOR(OFS_PARM0);

	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_LAVASPLASH"))
		R_LavaSplash (pos);
}
static void PF_sv_te_teleport(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	MSG_WriteByte(&sv.multicast, svc_temp_entity);
	MSG_WriteByte(&sv.multicast, TE_TELEPORT);
	MSG_WriteCoord(&sv.multicast, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, org[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, org, 0, 0);
}
static void PF_cl_te_teleport(void)
{
	float *pos = G_VECTOR(OFS_PARM0);
	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, "TE_TELEPORT"))
		R_TeleportSplash (pos);
}
static void PF_sv_te_explosion2(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	int palstart = G_FLOAT(OFS_PARM1);
	int palcount = G_FLOAT(OFS_PARM1);
	MSG_WriteByte(&sv.multicast, svc_temp_entity);
	MSG_WriteByte(&sv.multicast, TE_EXPLOSION2);
	MSG_WriteCoord(&sv.multicast, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, org[2], sv.protocolflags);
	MSG_WriteByte(&sv.multicast, palstart);
	MSG_WriteByte(&sv.multicast, palcount);
	SV_Multicast(MULTICAST_PHS_U, org, 0, 0);
}
static void PF_cl_te_explosion2(void)
{
	float *pos = G_VECTOR(OFS_PARM0);
	int colorStart = G_FLOAT(OFS_PARM1);
	int colorLength = G_FLOAT(OFS_PARM1);
	dlight_t *dl;

	if (PScript_RunParticleEffectTypeString(pos, NULL, 1, va("TE_EXPLOSION2_%i_%i", colorStart, colorLength)))
		R_ParticleExplosion2 (pos, colorStart, colorLength);
	dl = CL_AllocDlight (0);
	VectorCopy (pos, dl->origin);
	dl->radius = 350;
	dl->die = cl.time + 0.5;
	dl->decay = 300;
	S_StartSound (-1, 0, S_PrecacheSound ("weapons/r_exp3.wav"), pos, 1, 1);
}
static void PF_sv_te_beam(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);
	MSG_WriteByte(&sv.multicast, svc_temp_entity);
	MSG_WriteByte(&sv.multicast, TE_BEAM);
	MSG_WriteShort(&sv.multicast, NUM_FOR_EDICT(ed));
	MSG_WriteCoord(&sv.multicast, start[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, start[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, start[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, end[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, end[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, end[2], sv.protocolflags);
	SV_Multicast(MULTICAST_PHS_U, start, 0, 0);
}
static void PF_cl_te_beam(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	float *start = G_VECTOR(OFS_PARM1);
	float *end = G_VECTOR(OFS_PARM2);

	CL_UpdateBeam (Mod_ForName("progs/beam.mdl", true), "TE_BEAM", "TE_BEAM_END", -NUM_FOR_EDICT(ed), start, end);
}
#ifdef PSET_SCRIPT
static void PF_sv_te_particlerain(void)
{
	float *min = G_VECTOR(OFS_PARM0);
	float *max = G_VECTOR(OFS_PARM1);
	float *velocity = G_VECTOR(OFS_PARM2);
	float count = G_FLOAT(OFS_PARM3);
	float colour = G_FLOAT(OFS_PARM4);

	if (count < 1)
		return;
	if (count > 65535)
		count = 65535;

	MSG_WriteByte(&sv.multicast, svc_temp_entity);
	MSG_WriteByte(&sv.multicast, TEDP_PARTICLERAIN);
	MSG_WriteCoord(&sv.multicast, min[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, min[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, min[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, velocity[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, velocity[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, velocity[2], sv.protocolflags);
	MSG_WriteShort(&sv.multicast, count);
	MSG_WriteByte(&sv.multicast, colour);

	SV_Multicast (MULTICAST_ALL_U, NULL, 0, PEXT2_REPLACEMENTDELTAS);
}
static void PF_sv_te_particlesnow(void)
{
	float *min = G_VECTOR(OFS_PARM0);
	float *max = G_VECTOR(OFS_PARM1);
	float *velocity = G_VECTOR(OFS_PARM2);
	float count = G_FLOAT(OFS_PARM3);
	float colour = G_FLOAT(OFS_PARM4);

	if (count < 1)
		return;
	if (count > 65535)
		count = 65535;

	MSG_WriteByte(&sv.multicast, svc_temp_entity);
	MSG_WriteByte(&sv.multicast, TEDP_PARTICLESNOW);
	MSG_WriteCoord(&sv.multicast, min[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, min[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, min[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, velocity[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, velocity[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, velocity[2], sv.protocolflags);
	MSG_WriteShort(&sv.multicast, count);
	MSG_WriteByte(&sv.multicast, colour);

	SV_Multicast (MULTICAST_ALL_U, NULL, 0, PEXT2_REPLACEMENTDELTAS);
}
#else
#define PF_sv_te_particlerain PF_void_stub
#define PF_sv_te_particlesnow PF_void_stub
#endif
// Bound effect coordinates before particle, sound, and network code converts them to integers.
static qboolean PF_EffectVector(const vec3_t v)
{
	return fabs(v[0]) <= 8388608 && fabs(v[1]) <= 8388608 && fabs(v[2]) <= 8388608;
}

// DP temp entities only reach clients that negotiated FTE replacement deltas; vanilla clients would misparse them.
static void PF_sv_tedp_begin(int type, const float *org)
{
	MSG_WriteByte(&sv.multicast, svc_temp_entity);
	MSG_WriteByte(&sv.multicast, type);
	MSG_WriteCoord(&sv.multicast, org[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, org[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, org[2], sv.protocolflags);
}
static void PF_sv_tedp_send(const float *org)
{
	vec3_t o;
	VectorCopy(org, o);
	SV_Multicast(MULTICAST_PVS_U, o, 0, PEXT2_REPLACEMENTDELTAS);
}
static int PF_sv_tedp_byte(float v)
{
	return isfinite(v) ? (int)bound(0, v, 255) : 0;
}
static int PF_sv_tedp_char(float v)
{
	return isfinite(v) ? (int)bound(-128, v, 127) : 0;
}
static void PF_sv_te_bloodshower(void)
{
	float *min = G_VECTOR(OFS_PARM0), *max = G_VECTOR(OFS_PARM1);
	float count = G_FLOAT(OFS_PARM3);
	float speed = G_FLOAT(OFS_PARM2);
	vec3_t mid;
	if (!(count >= 1) || !PF_EffectVector(min) || !PF_EffectVector(max) || !(fabsf(speed) <= 8388608))
		return;
	PF_sv_tedp_begin(TEDP_BLOODSHOWER, min);
	MSG_WriteCoord(&sv.multicast, max[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, speed, sv.protocolflags);
	MSG_WriteShort(&sv.multicast, (int)q_min(count, 65535));
	VectorAdd(min, max, mid);
	VectorScale(mid, 0.5f, mid);
	PF_sv_tedp_send(mid);
}
static void PF_sv_te_explosionrgb(void)
{
	float *org = G_VECTOR(OFS_PARM0), *rgb = G_VECTOR(OFS_PARM1);
	if (!PF_EffectVector(org))
		return;
	PF_sv_tedp_begin(TEDP_EXPLOSIONRGB, org);
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(rgb[0] * 255));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(rgb[1] * 255));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(rgb[2] * 255));
	PF_sv_tedp_send(org);
}
static void PF_sv_te_particlecube(void)
{
	float *min = G_VECTOR(OFS_PARM0), *max = G_VECTOR(OFS_PARM1), *dir = G_VECTOR(OFS_PARM2);
	float count = G_FLOAT(OFS_PARM3);
	float jitter = qcvm->argc > 6 ? G_FLOAT(OFS_PARM6) : 0;
	vec3_t mid;
	if (!(count >= 1) || !PF_EffectVector(min) || !PF_EffectVector(max) ||
		!PF_EffectVector(dir) || !(fabsf(jitter) <= 8388608))
		return;
	PF_sv_tedp_begin(TEDP_PARTICLECUBE, min);
	MSG_WriteCoord(&sv.multicast, max[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, max[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, dir[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, dir[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, dir[2], sv.protocolflags);
	MSG_WriteShort(&sv.multicast, (int)q_min(count, 65535));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(G_FLOAT(OFS_PARM4)));
	MSG_WriteByte(&sv.multicast, G_FLOAT(OFS_PARM5) != 0);
	MSG_WriteCoord(&sv.multicast, jitter, sv.protocolflags);
	VectorAdd(min, max, mid);
	VectorScale(mid, 0.5f, mid);
	PF_sv_tedp_send(mid);
}
static void PF_sv_te_spark(void)
{
	float *org = G_VECTOR(OFS_PARM0), *vel = G_VECTOR(OFS_PARM1);
	if (!PF_EffectVector(org) || !(G_FLOAT(OFS_PARM2) >= 1))
		return;
	PF_sv_tedp_begin(TEDP_SPARK, org);
	MSG_WriteChar(&sv.multicast, PF_sv_tedp_char(vel[0]));
	MSG_WriteChar(&sv.multicast, PF_sv_tedp_char(vel[1]));
	MSG_WriteChar(&sv.multicast, PF_sv_tedp_char(vel[2]));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(G_FLOAT(OFS_PARM2)));
	PF_sv_tedp_send(org);
}
static void PF_sv_tedp_point(int type)
{
	float *org = G_VECTOR(OFS_PARM0);
	if (!PF_EffectVector(org))
		return;
	PF_sv_tedp_begin(type, org);
	PF_sv_tedp_send(org);
}
// Clients without the extension still get the vanilla effect these used to be aliased to.
static void PF_sv_tedp_point_fallback(int type, int vanillatype)
{
	float *org = G_VECTOR(OFS_PARM0);
	unsigned int i;
	if (!PF_EffectVector(org))
		return;
	PF_sv_tedp_point(type);
	PF_sv_tedp_begin(vanillatype, org);
	for (i = 0; i < (unsigned int)svs.maxclients; i++)
		if (svs.clients[i].active && !(svs.clients[i].protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
			SZ_Write(&svs.clients[i].datagram, sv.multicast.data, sv.multicast.cursize);
	SZ_Clear(&sv.multicast);
}
static void PF_sv_te_gunshotquad(void)		{PF_sv_tedp_point_fallback(TEDP_GUNSHOTQUAD, TE_GUNSHOT);}
static void PF_sv_te_spikequad(void)		{PF_sv_tedp_point_fallback(TEDP_SPIKEQUAD, TE_SPIKE);}
static void PF_sv_te_superspikequad(void)	{PF_sv_tedp_point_fallback(TEDP_SUPERSPIKEQUAD, TE_SUPERSPIKE);}
static void PF_sv_te_explosionquad(void)	{PF_sv_tedp_point_fallback(TEDP_EXPLOSIONQUAD, TE_EXPLOSION);}
static void PF_sv_te_smallflash(void)		{PF_sv_tedp_point(TEDP_SMALLFLASH);}
static void PF_sv_te_plasmaburn(void)		{PF_sv_tedp_point_fallback(TEDP_PLASMABURN, TE_TAREXPLOSION);}
static void PF_sv_te_customflash(void)
{
	float *org = G_VECTOR(OFS_PARM0), *rgb = G_VECTOR(OFS_PARM3);
	float radius = G_FLOAT(OFS_PARM1), lifetime = G_FLOAT(OFS_PARM2);
	if (!PF_EffectVector(org) || !(radius > 0) || !(lifetime >= 1.0f / 256))
		return;
	PF_sv_tedp_begin(TEDP_CUSTOMFLASH, org);
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(radius / 8 - 1));	// DP wire format: radius (byte+1)*8, life (byte+1)/256
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(lifetime * 256 - 1));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(rgb[0] * 255));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(rgb[1] * 255));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(rgb[2] * 255));
	PF_sv_tedp_send(org);
}
static void PF_sv_te_flamejet(void)
{
	float *org = G_VECTOR(OFS_PARM0), *vel = G_VECTOR(OFS_PARM1);
	if (!PF_EffectVector(org) || !PF_EffectVector(vel) || !(G_FLOAT(OFS_PARM2) >= 1))
		return;
	PF_sv_tedp_begin(TEDP_FLAMEJET, org);
	MSG_WriteCoord(&sv.multicast, vel[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, vel[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, vel[2], sv.protocolflags);
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(G_FLOAT(OFS_PARM2)));
	PF_sv_tedp_send(org);
}
// Same svc numbers FTE uses for NQ (svcnq_effect/effect2); QSS-M clients accept them once FTE extensions are negotiated.
static void PF_sv_effect(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	const char *name = G_STRING(OFS_PARM1);
	float start = G_FLOAT(OFS_PARM2), count = G_FLOAT(OFS_PARM3), rate = G_FLOAT(OFS_PARM4);
	int index;
	if (!PF_EffectVector(org) || !(start >= 0 && start <= 65535))
		return;
	for (index = 1; index < MAX_MODELS && sv.model_precache[index]; index++)
		if (!strcmp(sv.model_precache[index], name))
			break;	// lookup only: the model must already be precached, like any other modelindex sent to clients
	if (index >= MAX_MODELS || !sv.model_precache[index])
		return;
	if (index > 255 || start > 255)
	{
		MSG_WriteByte(&sv.multicast, svcdp_effect2);
		MSG_WriteCoord(&sv.multicast, org[0], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[1], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[2], sv.protocolflags);
		MSG_WriteShort(&sv.multicast, index);
		MSG_WriteShort(&sv.multicast, (int)start);
	}
	else
	{
		MSG_WriteByte(&sv.multicast, svcdp_effect);
		MSG_WriteCoord(&sv.multicast, org[0], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[1], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[2], sv.protocolflags);
		MSG_WriteByte(&sv.multicast, index);
		MSG_WriteByte(&sv.multicast, (int)start);
	}
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(count));
	MSG_WriteByte(&sv.multicast, PF_sv_tedp_byte(rate));
	PF_sv_tedp_send(org);
}

static float PF_EffectCount(float count)
{
	return isfinite(count) && count > 0 ? q_min(count, 65535) : 0;
}

static void PF_cl_effect(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	float start = G_FLOAT(OFS_PARM2), count = G_FLOAT(OFS_PARM3), rate = G_FLOAT(OFS_PARM4);
	qmodel_t *model;

	if (!PF_EffectVector(org) || !isfinite(start) || !isfinite(count) ||
		!isfinite(rate) || rate < 0 || rate > 65535)
		return;
	model = Mod_TryForName(G_STRING(OFS_PARM1));
	if (!model || model->numframes <= 0 || start >= model->numframes)
		return;
	if (start < 0)
		start = count = 0;
	if (count < 0)
		return;
	count = !count ? model->numframes - (int)start : q_min(count, model->numframes - (int)start);
	CL_SpawnSpriteEffect(org, NULL, NULL, model, (int)start, (int)count, rate,
		model->type == mod_sprite ? -1 : 1, 1, 0, 0, P_INVALID, 0, 0, 1, 1, 1);
}

static void PF_cl_blood(float *dir, float count)
{
	float *org = G_VECTOR(OFS_PARM0);
	if (count && PF_EffectVector(org) && (!dir || PF_EffectVector(dir)) &&
		PScript_RunParticleEffectTypeString(org, dir, count, "TE_BLOOD") &&
		PScript_RunParticleEffectTypeString(org, dir, count, "TE_QWBLOOD"))
		R_RunParticleEffect(org, dir ? dir : vec3_origin, 73, (int)q_min(65535, 20 * count));
}

static void PF_cl_te_blooddp(void)
{
	PF_cl_blood(G_VECTOR(OFS_PARM1), PF_EffectCount(G_FLOAT(OFS_PARM2)));
}

static void PF_cl_te_bloodqw(void)
{
	PF_cl_blood(NULL, qcvm->argc > 1 ? PF_EffectCount(G_FLOAT(OFS_PARM1)) : 1);
}

static void PF_cl_te_lightningblood(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	if (PF_EffectVector(org) && PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_LIGHTNINGBLOOD"))
		R_RunParticleEffect(org, vec3_origin, 225, 50);
}

static void PF_cl_directedimpact(const char *name, int color)
{
	float *org = G_VECTOR(OFS_PARM0), *vel = G_VECTOR(OFS_PARM1);
	float count = PF_EffectCount(G_FLOAT(OFS_PARM2));
	if (count && PF_EffectVector(org) && PF_EffectVector(vel) &&
		PScript_RunParticleEffectTypeString(org, vel, count, name))
		R_RunParticleEffect(org, vel, color, (int)count);
}

static void PF_cl_te_spark(void)
{
	PF_cl_directedimpact("TE_SPARK", 224);
}

static void PF_cl_te_flamejet(void)
{
	PF_cl_directedimpact("TE_FLAMEJET", 232);
}

static void PF_cl_te_plasmaburn(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	if (PF_EffectVector(org) && PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_PLASMABURN"))
		R_RunParticleEffect(org, vec3_origin, 15, 50);
}

static void PF_cl_te_gunshotquad(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	if (PF_EffectVector(org) && PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_GUNSHOTQUAD") &&
		PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_GUNSHOT"))
		R_RunParticleEffect(org, vec3_origin, 0, 20);
}

static void PF_cl_te_spikequad(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	if (PF_EffectVector(org) && PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_SPIKEQUAD") &&
		PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_SPIKE") &&
		PScript_RunParticleEffectTypeString(org, NULL, 10, "TE_GUNSHOT"))
		R_RunParticleEffect(org, vec3_origin, 0, 10);
}

static void PF_cl_te_superspikequad(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	if (PF_EffectVector(org) && PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_SUPERSPIKEQUAD") &&
		PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_SUPERSPIKE") &&
		PScript_RunParticleEffectTypeString(org, NULL, 2, "TE_SPIKE") &&
		PScript_RunParticleEffectTypeString(org, NULL, 20, "TE_GUNSHOT"))
		R_RunParticleEffect(org, vec3_origin, 0, 20);
}

static void PF_cl_explosion(float *rgb)
{
	float *org = G_VECTOR(OFS_PARM0);
	dlight_t *dl;
	if (!PF_EffectVector(org) || (rgb && !PF_EffectVector(rgb)))
		return;
	if ((rgb || PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_EXPLOSIONQUAD")) &&
		PScript_RunParticleEffectTypeString(org, NULL, 1, "TE_EXPLOSION"))
		R_ParticleExplosion(org);
	if (r_explosionlight.value)
	{
		dl = CL_AllocDlight(0);
		VectorCopy(org, dl->origin);
		dl->radius = 150 + 200 * bound(0, r_explosionlight.value, 1);
		dl->die = cl.time + (rgb ? 0.5 : 1);
		dl->decay = 300;
		if (rgb)
			VectorScale(rgb, 0.4f, dl->color);
		else
		{
			dl->color[0] = 0.2f;
			dl->color[1] = 0.155f;
			dl->color[2] = 0.05f;
			dl->channelfade[0] = 0.196f;
			dl->channelfade[1] = 0.23f;
			dl->channelfade[2] = 0.12f;
		}
	}
	S_StartSound(-1, 0, S_PrecacheSound("weapons/r_exp3.wav"), org, 1, 1);
}

static void PF_cl_te_explosionrgb(void)
{
	PF_cl_explosion(G_VECTOR(OFS_PARM1));
}

static void PF_cl_te_explosionquad(void)
{
	PF_cl_explosion(NULL);
}

static void PF_cl_te_customflash(void)
{
	float *org = G_VECTOR(OFS_PARM0), *rgb = G_VECTOR(OFS_PARM3);
	float radius = G_FLOAT(OFS_PARM1), lifetime = G_FLOAT(OFS_PARM2);
	dlight_t *dl;
	if (!PF_EffectVector(org) || !PF_EffectVector(rgb) || !(radius > 0 && radius <= 65535) ||
		!(lifetime > 0 && lifetime <= 86400) || !isfinite(radius / lifetime))
		return;
	dl = CL_AllocDlight(0);
	VectorCopy(org, dl->origin);
	VectorScale(rgb, 0.5f, dl->color);
	dl->radius = radius;
	dl->decay = radius / lifetime;
	dl->die = cl.time + lifetime;
}

static void PF_cl_te_smallflash(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	dlight_t *dl;
	if (!PF_EffectVector(org))
		return;
	dl = CL_AllocDlight(0);
	VectorCopy(org, dl->origin);
	dl->color[0] = dl->color[1] = dl->color[2] = 2;
	dl->radius = 200;
	dl->decay = 1000;
	dl->die = cl.time + 0.2;
}

#ifdef PSET_SCRIPT
static int PF_EffectPalette(float value)
{
	return isfinite(value) ? (int)bound(0, value, 255) : 0;
}

static void PF_cl_particle2(void)
{
	float *org = G_VECTOR(OFS_PARM0), *min = G_VECTOR(OFS_PARM1), *max = G_VECTOR(OFS_PARM2);
	if (PF_EffectVector(org) && PF_EffectVector(min) && PF_EffectVector(max))
		PScript_RunParticleBox(P_INVALID, va("pe2_%i", PF_EffectPalette(G_FLOAT(OFS_PARM4))),
			PF_EffectPalette(G_FLOAT(OFS_PARM3)), org, org, min, max, PF_EffectCount(G_FLOAT(OFS_PARM5)), 0);
}

static void PF_cl_h2spread(int kind, vec3_t max)
{
	float *org = G_VECTOR(OFS_PARM0);
	vec3_t min;
	VectorScale(max, -1, min);
	if (PF_EffectVector(org) && PF_EffectVector(max))
		PScript_RunParticleBox(P_INVALID, va("pe%i_%i", kind, PF_EffectPalette(G_FLOAT(OFS_PARM3))),
			PF_EffectPalette(G_FLOAT(OFS_PARM2)), org, org, min, max, PF_EffectCount(G_FLOAT(OFS_PARM4)), 0);
}

static void PF_cl_particle3(void)
{
	PF_cl_h2spread(3, G_VECTOR(OFS_PARM1));
}

static void PF_cl_particle4(void)
{
	float radius = G_FLOAT(OFS_PARM1);
	vec3_t max = {radius, radius, radius};
	PF_cl_h2spread(4, max);
}

static void PF_cl_te_bloodshower(void)
{
	float *min = G_VECTOR(OFS_PARM0), *max = G_VECTOR(OFS_PARM1);
	vec3_t vel = {0, 0, -G_FLOAT(OFS_PARM2)};
	if (PF_EffectVector(min) && PF_EffectVector(max) && PF_EffectVector(vel))
		PScript_RunParticleBox(PScript_FindParticleType("TE_BLOODSHOWER"), "te_cube", 0,
			min, max, vel, vel, PF_EffectCount(G_FLOAT(OFS_PARM3)), 0);
}

static void PF_cl_te_particlecube(void)
{
	float *min = G_VECTOR(OFS_PARM0), *max = G_VECTOR(OFS_PARM1), *vel = G_VECTOR(OFS_PARM2);
	float jitter = qcvm->argc > 6 ? G_FLOAT(OFS_PARM6) : 0;
	if (PF_EffectVector(min) && PF_EffectVector(max) && PF_EffectVector(vel) && fabs(jitter) <= 8388608)
		PScript_RunParticleBox(P_INVALID, G_FLOAT(OFS_PARM5) ? "te_cube_g" : "te_cube",
			PF_EffectPalette(G_FLOAT(OFS_PARM4)), min, max, vel, vel, PF_EffectCount(G_FLOAT(OFS_PARM3)), jitter);
}

static void PF_cl_weather(const char *name)
{
	float *min = G_VECTOR(OFS_PARM0), *max = G_VECTOR(OFS_PARM1), *vel = G_VECTOR(OFS_PARM2);
	if (PF_EffectVector(min) && PF_EffectVector(max) && PF_EffectVector(vel))
		PScript_RunParticleBox(P_INVALID, name, PF_EffectPalette(G_FLOAT(OFS_PARM4)),
			min, max, vel, vel, PF_EffectCount(G_FLOAT(OFS_PARM3)), 0);
}

static void PF_cl_te_particlerain(void)
{
	PF_cl_weather("te_rain");
}

static void PF_cl_te_particlesnow(void)
{
	PF_cl_weather("te_snow");
}
#endif

// Returns FTE CONTENTBIT_* flags; worldonly (the default) skips brush entities.
static void PF_pointcontentsmask(void)
{
	float *v = G_VECTOR(OFS_PARM0);
	int cont;

	G_UINT(OFS_RETURN) = 0;
	if (!qcvm->worldmodel || !PF_EffectVector(v))
		return;
	if (qcvm->argc < 2 || G_FLOAT(OFS_PARM1))
		cont = SV_HullPointContents(&qcvm->worldmodel->hulls[0], 0, v);
	else
		cont = SV_Move(v, vec3_origin, vec3_origin, v, MOVE_NOMONSTERS|MOVE_HITALLCONTENTS, qcvm->edicts).contents;
	G_UINT(OFS_RETURN) = SV_FTEContents(cont);
}

static void PF_sv_pointsound(void)
{
	float *origin = G_VECTOR(OFS_PARM0);
	const char *sample = G_STRING(OFS_PARM1);
	float volume = G_FLOAT(OFS_PARM2)*255;
	float attenuation = G_FLOAT(OFS_PARM3);

	if (volume > 255)
		volume = 255;
	else if (volume < 0)
		volume = 0;	//SV_StartSound treats negative volumes as a fatal error
	SV_StartSound (qcvm->edicts, origin, 0, sample, volume, attenuation);
}
static void PF_cl_pointsound(void)
{
	float *origin = G_VECTOR(OFS_PARM0);
	const char *sample = G_STRING(OFS_PARM1);
	float volume = G_FLOAT(OFS_PARM2);
	float attenuation = G_FLOAT(OFS_PARM3);
	S_StartSound(0, 0, S_PrecacheSound(sample), origin, volume, attenuation);
}
static qboolean PR_CSQC_SoundChannel(int *entity, int *channel)
{
	float number = G_FLOAT(OFS_PARM1);
	edict_t *ed = G_EDICT(OFS_PARM0);
	if (ed->free || !((double)number >= INT_MIN && (double)number <= INT_MAX))
		return false;
	*entity = -NUM_FOR_EDICT(ed);
	*channel = (int)number;
	return true;
}

static void PF_cs_stopsound(void)
{
	int entity, channel;
	if (PR_CSQC_SoundChannel(&entity, &channel))
		S_StopSound(entity, channel);
}

static void PF_cs_getsoundtime(void)
{
	int entity, channel;
	G_FLOAT(OFS_RETURN) = PR_CSQC_SoundChannel(&entity, &channel) ?
		S_GetEntitySoundTime(entity, channel) : -1;
}

static void PF_cs_getchannellevel(void)
{
	int entity, channel;
	G_FLOAT(OFS_RETURN) = PR_CSQC_SoundChannel(&entity, &channel) ?
		S_GetEntityChannelLevel(entity, channel) : -1;
}

static void PF_cs_soundupdate(void)
{
	float volume = G_FLOAT(OFS_PARM3), attenuation = G_FLOAT(OFS_PARM4);
	float pitch = qcvm->argc >= 6 ? G_FLOAT(OFS_PARM5) : 0;
	float flags = qcvm->argc >= 7 ? G_FLOAT(OFS_PARM6) : 0;
	float offset = qcvm->argc >= 8 ? G_FLOAT(OFS_PARM7) : 0;
	int entity, channel;
	vec3_t origin;
	edict_t *ed = G_EDICT(OFS_PARM0);

	G_FLOAT(OFS_RETURN) = false;
	if (!PR_CSQC_SoundChannel(&entity, &channel) || !isfinite(volume) ||
		!isfinite(attenuation) || !isfinite(offset) || (pitch != 0 && pitch != 100) || flags != 0)
		return;
	VectorCopy(ed->v.origin, origin);
	if (ed->v.solid == SOLID_BSP)
	{
		VectorMA(origin, 0.5, ed->v.mins, origin);
		VectorMA(origin, 0.5, ed->v.maxs, origin);
	}
	if (!PF_EffectVector(origin))
		return;
	G_FLOAT(OFS_RETURN) = S_UpdateEntitySound(entity, channel, G_STRING(OFS_PARM2), origin,
		q_min(volume, 1.0f), CLAMP(0.0f, attenuation, 4.0f), offset);
}

static void PF_cs_getsoundindex(void)
{
	const char *name = G_STRING(OFS_PARM0);
	int i;

	G_FLOAT(OFS_RETURN) = 0;
	if (!*name)
		return;
	for (i = 1; i < MAX_SOUNDS; i++)
		if (!strcmp(cl.sound_name[i], name))
		{
			G_FLOAT(OFS_RETURN) = i;
			return;
		}
	// Like FTEQW, load local samples without issuing a network precache index.
	if (qcvm->argc < 2 || !G_FLOAT(OFS_PARM1))
		S_PrecacheOptionalSound(name);
}

static void PF_cs_soundnameforindex(void)
{
	int index;
	G_INT(OFS_RETURN) = 0;
	if (PR_IndexFromFloat(G_FLOAT(OFS_PARM0), MAX_SOUNDS, &index) && cl.sound_name[index][0])
		G_INT(OFS_RETURN) = PR_MakeTempString(cl.sound_name[index]);
}

static void PF_cl_soundlength(void)
{
	const char *sample = G_STRING(OFS_PARM0);
	sfx_t *sfx = S_PrecacheSound(sample);
	sfxcache_t *sc;
	G_FLOAT(OFS_RETURN) = 0;
	if (sfx)
	{
		sc = S_LoadSound (sfx);
		if (sc)
			G_FLOAT(OFS_RETURN) = (double)sc->length / sc->speed;
	}
}
static void PF_cl_localsound(void)
{
	const char *sample = G_STRING(OFS_PARM0);
	float channel = (qcvm->argc>1)?G_FLOAT(OFS_PARM1):0;	//like fte: overlaps by default
	float volume = (qcvm->argc>2)?G_FLOAT(OFS_PARM2):1;

	if (!((double)channel >= INT_MIN && (double)channel <= INT_MAX) || !isfinite(volume))
		return;
	S_StartLocalSound(sample, (int)channel, CLAMP(0.0f, volume, 1.0f));
}

//file stuff

static struct qcfile_s
{
	qcvm_t *owningvm;
	char cache[1024];
	int cacheoffset, cachesize;
	FILE *file; // writable stream
	fshandle_t read;
	int mode;
} *qcfiles;
static size_t qcfiles_max;
#define QC_FILE_BASE 1
static void PF_fexists(void)
{
	G_FLOAT(OFS_RETURN) = COM_QCLooseFileExists(G_STRING(OFS_PARM0), qcvm == &sv.qcvm);
}

#ifndef _WIN32
static void PF_fremove(void)
{
	G_FLOAT(OFS_RETURN) = COM_QCRemoveFile(G_STRING(OFS_PARM0));
}

static void PF_frename(void)
{
	G_FLOAT(OFS_RETURN) = COM_QCRenameFile(G_STRING(OFS_PARM0), G_STRING(OFS_PARM1));
}

static void PF_fcopy(void)
{
	G_FLOAT(OFS_RETURN) = COM_QCCopyFile(G_STRING(OFS_PARM0), G_STRING(OFS_PARM1), qcvm == &sv.qcvm);
}
#endif

static float QC_RegisterFile(FILE *file, int fmode, const fshandle_t *read)
{
	size_t i;

	for (i = 0; ; i++)
	{
		if (i == qcfiles_max)
		{
			qcfiles_max++;
			qcfiles = Z_Realloc(qcfiles, sizeof(*qcfiles)*qcfiles_max);
		}
		if (!qcfiles[i].owningvm)
			break;
	}
	qcfiles[i].owningvm = qcvm;
	qcfiles[i].file = file;
	qcfiles[i].mode = fmode;
	qcfiles[i].read = read ? *read : (fshandle_t){0};
	//clear the read cache.
	qcfiles[i].cacheoffset = qcfiles[i].cachesize = 0;

	return i + QC_FILE_BASE;
}

static void PF_fopen(void)
{
	const char *name = G_STRING(OFS_PARM0);
	int mode = G_FLOAT(OFS_PARM1);
	FILE *file;
	fshandle_t read;
	size_t size;

	G_FLOAT(OFS_RETURN) = -1;
	switch (mode)
	{
	case 0: // read
		if (COM_QCOpenRead(name, qcvm == &sv.qcvm, &read, &size) <= 0)
			return;
		if (size > INT_MAX)
			FS_fclose(&read);
		else
			G_FLOAT(OFS_RETURN) = QC_RegisterFile(NULL, 0, &read);
		break;
	case 1: // append
	case 2: // write
		file = COM_QCOpenWrite(name, mode == 1);
		if (file)
			G_FLOAT(OFS_RETURN) = QC_RegisterFile(file, mode, NULL);
		break;
	default:
		Con_Warning("PF_fopen: unsupported mode: %i\n", mode);
		return;
	}
}
static void PF_fgets(void)
{
	size_t fileid = G_FLOAT(OFS_PARM0) - QC_FILE_BASE;
	G_INT(OFS_RETURN) = 0;
	if (fileid >= qcfiles_max)
		Con_Warning("PF_fgets: invalid file handle\n");
	else if (qcfiles[fileid].owningvm != qcvm)
		Con_Warning("PF_fgets: file not open\n");
	else if (qcfiles[fileid].mode != 0)
		Con_Warning("PF_fgets: file not open for reading\n");
	else
	{
		struct qcfile_s *f = &qcfiles[fileid];
		char *ret = PR_GetTempString();
		char *s = ret;
		char *end = ret+STRINGTEMP_LENGTH;
		for (;;)
		{
			if (f->cacheoffset == f->cachesize)
			{
				f->cacheoffset = 0;
				f->cachesize = (int)FS_fread(f->cache, 1, sizeof(f->cache), &f->read);
				if (!f->cachesize)
				{
					if (s == ret)
					{	//absolutely nothing to spew
						G_INT(OFS_RETURN) = 0;
						return;
					}
					//classic eof...
					break;
				}
			}
			*s = f->cache[f->cacheoffset++];
			if (*s == '\n')	//new line, yay!
				break;
			s++;
			if (s == end)
				s--;	//rewind if we're overflowing, such that we truncate the string.
		}
		if (s > ret && s[-1] == '\r')
			s--;	//terminate it on the \r of a \r\n pair.
		*s = 0;	//terminate it
		G_INT(OFS_RETURN) = PR_SetEngineString(ret);
	}
}
static void PF_fputs(void)
{
	size_t fileid = G_FLOAT(OFS_PARM0) - QC_FILE_BASE;
	const char *str = PF_VarString(1);
	if (fileid >= qcfiles_max)
		Con_Warning("PF_fputs: invalid file handle\n");
	else if (qcfiles[fileid].owningvm != qcvm)
		Con_Warning("PF_fputs: file not open\n");
	else if (qcfiles[fileid].mode == 0)
		Con_Warning("PF_fputs: file not open for writing\n");
	else
		fputs(str, qcfiles[fileid].file);
}
static void QC_CloseFile(struct qcfile_s *file)
{
	if (file->file)
		fclose(file->file);
	else
		FS_fclose(&file->read);
	file->file = NULL;
	file->owningvm = NULL;
}

static void PF_fclose(void)
{
	size_t fileid = G_FLOAT(OFS_PARM0) - QC_FILE_BASE;
	if (fileid >= qcfiles_max)
		Con_Warning("PF_fclose: invalid file handle\n");
	else if (qcfiles[fileid].owningvm != qcvm)
		Con_Warning("PF_fclose: file not open\n");
	else
		QC_CloseFile(&qcfiles[fileid]);
}

static void PF_frikfile_shutdown(void)
{
	size_t i;
	for (i = 0; i < qcfiles_max; i++)
		if (qcfiles[i].owningvm == qcvm)
			QC_CloseFile(&qcfiles[i]);
}

static void PF_fseek(void)
{
	size_t fileid = G_FLOAT(OFS_PARM0) - QC_FILE_BASE;
	struct qcfile_s *file;

	G_INT(OFS_RETURN) = 0;
	if (fileid >= qcfiles_max)
		Con_Warning("PF_fseek: invalid file handle\n");
	else if ((file = &qcfiles[fileid])->owningvm != qcvm)
		Con_Warning("PF_fseek: file not open\n");
	else if (file->mode)
	{
		G_INT(OFS_RETURN) = ftell(file->file);
		if (qcvm->argc > 1 && G_INT(OFS_PARM1) >= 0)
			fseek(file->file, G_INT(OFS_PARM1), SEEK_SET);
	}
	else
	{
		int offset = G_INT(OFS_PARM1);
		G_INT(OFS_RETURN) = FS_ftell(&file->read) - (file->cachesize - file->cacheoffset);
		if (qcvm->argc > 1 && offset >= 0 && offset <= FS_filelength(&file->read) &&
			FS_fseek(&file->read, offset, SEEK_SET) == 0)
			file->cachesize = file->cacheoffset = 0;
	}
}
static void PF_fsize(void)
{
	float handle = G_FLOAT(OFS_PARM0);
	struct qcfile_s *f;
	long end, pos;

	G_INT(OFS_RETURN) = -1;
	if (!(handle >= QC_FILE_BASE && handle - QC_FILE_BASE < qcfiles_max))
		return;
	f = &qcfiles[(size_t)(handle - QC_FILE_BASE)];
	if (f->owningvm != qcvm)
		return;
	if (!f->mode)
		G_INT(OFS_RETURN) = FS_filelength(&f->read);
	else
	{
		pos = ftell(f->file);
		if (pos < 0 || fseek(f->file, 0, SEEK_END))
			return;
		end = ftell(f->file);
		if (!fseek(f->file, pos, SEEK_SET) && end >= 0 && end <= INT_MAX)
			G_INT(OFS_RETURN) = end;
	}
	if (qcvm->argc > 1 && G_INT(OFS_PARM1) >= 0)
		Con_Warning("fsize: resizing stream handles is unsupported\n");
}
static struct qcfile_s *PF_FileForHandle(float handle, const char *func)
{
	struct qcfile_s *f;
	if (!(handle >= QC_FILE_BASE && handle - QC_FILE_BASE < qcfiles_max))
	{
		Con_Warning("%s: invalid file handle\n", func);
		return NULL;
	}
	f = &qcfiles[(size_t)(handle - QC_FILE_BASE)];
	if (f->owningvm != qcvm)
	{
		Con_Warning("%s: file not open\n", func);
		return NULL;
	}
	return f;
}
// FTE_QC_FILE_BINARY 64-bit variants: same behaviour as fseek/fsize, but with __int64 offsets and -1 on error.
static void PF_fseek64(void)
{
	struct qcfile_s *file = PF_FileForHandle(G_FLOAT(OFS_PARM0), "fseek64");
	qcsint64_t offset = qcvm->argc > 1 ? G_INT64(OFS_PARM1) : -1;
	G_INT64(OFS_RETURN) = -1;
	if (!file)
		return;
	if (file->mode)
	{
		G_INT64(OFS_RETURN) = ftell(file->file);
		if (offset >= 0 && (sizeof(qofs_t) == sizeof(offset) || offset <= LONG_MAX))
			fseek(file->file, (qofs_t)offset, SEEK_SET);
	}
	else
	{
		G_INT64(OFS_RETURN) = FS_ftell(&file->read) - (file->cachesize - file->cacheoffset);
		if (offset >= 0 && offset <= FS_filelength(&file->read) &&
			FS_fseek(&file->read, (qofs_t)offset, SEEK_SET) == 0)
			file->cachesize = file->cacheoffset = 0;
	}
}
static void PF_fsize64(void)
{
	struct qcfile_s *f = PF_FileForHandle(G_FLOAT(OFS_PARM0), "fsize64");
	qofs_t end, pos;
	G_INT64(OFS_RETURN) = -1;
	if (!f)
		return;
	if (!f->mode)
		G_INT64(OFS_RETURN) = FS_filelength(&f->read);
	else
	{
		pos = ftell(f->file);
		if (pos < 0 || fseek(f->file, 0, SEEK_END))
			return;
		end = ftell(f->file);
		if (!fseek(f->file, pos, SEEK_SET) && end >= 0)
			G_INT64(OFS_RETURN) = end;
	}
	if (qcvm->argc > 1 && G_INT64(OFS_PARM1) >= 0)
		Con_Warning("fsize64: resizing stream handles is unsupported\n");
}

static struct filesearch_s
{
	qcvm_t *owner;
	size_t numfiles;
	size_t maxfiles;
	unsigned int flags;
	struct
	{
		char name[MAX_QPATH];
		time_t mtime;
		size_t fsize;
		searchpath_t *spath;
	} *file;
} searches[16];
static qboolean PR_Search_AddFile(void *ctx, const char *fname, time_t mtime, size_t fsize, searchpath_t *spath)
{
	struct filesearch_s *c = ctx;
	if (strlen(fname) >= MAX_QPATH)
		return true;
	if (c->numfiles == c->maxfiles)
	{
		c->maxfiles = c->maxfiles*2+2;
		c->file = realloc(c->file, c->maxfiles*sizeof(*c->file));
	}
	q_strlcpy(c->file[c->numfiles].name, fname, sizeof(c->file[c->numfiles].name));
	c->file[c->numfiles].mtime = mtime;
	c->file[c->numfiles].fsize = fsize;
	c->file[c->numfiles].spath = spath;
	c->numfiles++;
	return true;
}
static void PF_search_shutdown(void)
{
	size_t i;
	for (i = 0; i < countof(searches); i++)
	{
		if (searches[i].owner == qcvm)
		{
			searches[i].owner = NULL;
			searches[i].numfiles = 0;
			searches[i].maxfiles = 0;
			free(searches[i].file);
			searches[i].file = NULL;
		}
	}
}

static void PF_search_begin(void)
{
	size_t i;
	const char *pattern = G_STRING(OFS_PARM0);
	unsigned int flags = G_FLOAT(OFS_PARM1);
//	qboolaen quiet = !!G_FLOAT(OFS_PARM2);
	const char *pkgfilter = (qcvm->argc>3)?G_STRING(OFS_PARM3):NULL;

	for (i = 0; i < countof(searches); i++)
	{
		if (!searches[i].owner)
		{
			searches[i].flags = flags;
			COM_QCListFiles(&searches[i], pattern, PR_Search_AddFile, flags, pkgfilter, qcvm == &sv.qcvm);
			if (!searches[i].numfiles)
				break;
			searches[i].owner = qcvm;
			G_FLOAT(OFS_RETURN) = i;
			return;
		}
	}
	G_FLOAT(OFS_RETURN) = -1;
}
static struct filesearch_s *PF_SearchForHandle(float value)
{
	int handle;

	if (!PR_IndexFromFloat(value, countof(searches), &handle) || searches[handle].owner != qcvm)
		return NULL;
	return &searches[handle];
}
static void PF_search_end(void)
{
	struct filesearch_s *search = PF_SearchForHandle(G_FLOAT(OFS_PARM0));
	if (!search)
		return;
	search->owner = NULL;
	search->numfiles = 0;
	search->maxfiles = 0;
	free(search->file);
	search->file = NULL;
}
static void PF_search_fopen(void)
{
	struct filesearch_s *search = PF_SearchForHandle(G_FLOAT(OFS_PARM0));
	float index = G_FLOAT(OFS_PARM1);
	size_t entry, size;
	fshandle_t file;

	G_FLOAT(OFS_RETURN) = -1;
	if (!search || !(index >= 0 && index < search->numfiles))
		return;
	entry = (size_t)index;
	if (COM_QCOpenSearchFile(search->file[entry].spath, search->file[entry].name,
		qcvm == &sv.qcvm, &file, &size) <= 0)
		return;
	if (size > INT_MAX)
		FS_fclose(&file);
	else
		G_FLOAT(OFS_RETURN) = QC_RegisterFile(NULL, 0, &file);
}
static void PF_search_getsize(void)
{
	struct filesearch_s *search = PF_SearchForHandle(G_FLOAT(OFS_PARM0));
	G_FLOAT(OFS_RETURN) = search ? search->numfiles : 0;
}
static void PF_search_getfilename(void)
{
	struct filesearch_s *search = PF_SearchForHandle(G_FLOAT(OFS_PARM0));
	float index = G_FLOAT(OFS_PARM1);
	G_INT(OFS_RETURN) = 0;
	if (!search || !(index >= 0 && index < search->numfiles))
		return;
	G_INT(OFS_RETURN) = PR_MakeTempString(search->file[(size_t)index].name);
}
static void PF_search_getfilesize(void)
{
	struct filesearch_s *search = PF_SearchForHandle(G_FLOAT(OFS_PARM0));
	float index = G_FLOAT(OFS_PARM1);
	G_FLOAT(OFS_RETURN) = 0;
	if (!search || !(index >= 0 && index < search->numfiles))
		return;
	G_FLOAT(OFS_RETURN) = search->file[(size_t)index].fsize;
}
static void PF_search_getfilemtime(void)
{
	char *ret;
	struct filesearch_s *search = PF_SearchForHandle(G_FLOAT(OFS_PARM0));
	float index = G_FLOAT(OFS_PARM1);
	G_INT(OFS_RETURN) = 0;
	if (!search || !(index >= 0 && index < search->numfiles))
		return;

	ret = PR_GetTempString();
	strftime(ret, STRINGTEMP_LENGTH, "%Y-%m-%d %H:%M:%S", localtime(&search->file[(size_t)index].mtime));
	G_INT(OFS_RETURN) = PR_SetEngineString(ret);
}
static void PF_search_getpackagename(void)
{
	searchpath_t *spath;
//	char *ret;
	struct filesearch_s *search = PF_SearchForHandle(G_FLOAT(OFS_PARM0));
	float index = G_FLOAT(OFS_PARM1);
	G_INT(OFS_RETURN) = 0;
	if (!search || !(index >= 0 && index < search->numfiles))
		return;

	for (spath = com_searchpaths; spath; spath = spath->next)
		if (spath == search->file[(size_t)index].spath)
			break;

	if (spath)
	{
		if (search->flags & 2)
		{	//gamedir/packagename. not necessarily fopenable.
			G_INT(OFS_RETURN) = PR_MakeTempString(spath->purename);
		}
		else
		{	//like whichpack thus like frik_file. which sucks.
			if (spath->pack)
				G_INT(OFS_RETURN) = PR_MakeTempString(COM_SkipPath(spath->purename));
			else
				G_INT(OFS_RETURN) = 0;
		}
	}
	else
		G_INT(OFS_RETURN) = 0;	//no idea where it came from. sorry.
}

static void PF_whichpack(void)
{
	const char *gamedir = COM_QCFileGameDir(G_STRING(OFS_PARM0), qcvm == &sv.qcvm);
	G_INT(OFS_RETURN) = gamedir ? PR_MakeTempString(gamedir) : 0;
}

// CSQC associative arrays. Table zero belongs to the connection, all other
// tables to the current client program. // woods #csqchash
#define QC_HASH_REPLACE 256
#define QC_HASH_ADD 512
#define QC_HASH_BYTES (16u * 1024u * 1024u)

typedef struct qc_hashentry_s
{
	struct qc_hashentry_s *next;
	size_t bytes;
	int type;
	vec3_t value;
	char key[]; // followed by the owned value for EV_STRING
} qc_hashentry_t;

typedef struct
{
	qc_hashentry_t **buckets;
	int count, defaulttype;
	unsigned revision;
} qc_hashtable_t;

static qc_hashtable_t csqc_tables[1025];
static size_t csqc_hash_bytes;
static qboolean csqc_hash_disconnected;

static void PR_HashFreeEntry(qc_hashentry_t *entry)
{
	csqc_hash_bytes -= entry->bytes;
	free(entry);
}

static void PR_HashClear(qc_hashtable_t *table)
{
	int i;
	for (i = 0; i < table->count; ++i)
	{
		qc_hashentry_t *entry = table->buckets[i];
		while (entry)
		{
			qc_hashentry_t *next = entry->next;
			PR_HashFreeEntry(entry);
			entry = next;
		}
	}
	csqc_hash_bytes -= table->count * sizeof(*table->buckets);
	free(table->buckets);
	table->buckets = NULL;
	table->count = 0;
	table->revision++;
}

void PR_CSQC_EndGame(void)
{
	// A late CSQC_Shutdown must not repopulate the next server's table.
	csqc_hash_disconnected = true;
	PR_HashClear(&csqc_tables[0]);
}

static qboolean PR_HashInit(qc_hashtable_t *table, int count, int type)
{
	size_t bytes = count * sizeof(*table->buckets);
	if (bytes > QC_HASH_BYTES - csqc_hash_bytes)
		return false;
	table->buckets = calloc(count, sizeof(*table->buckets));
	if (!table->buckets)
		return false;
	csqc_hash_bytes += bytes;
	table->count = count;
	table->defaulttype = type;
	return true;
}

static qc_hashtable_t *PR_HashTable(void)
{
	int id;
	float handle = G_FLOAT(OFS_PARM0);
	if (!qcvm->argc || !PR_IndexFromFloat(handle, countof(csqc_tables), &id) || handle != id)
		return NULL;
	if (!id && !csqc_hash_disconnected && !csqc_tables[0].buckets)
		PR_HashInit(&csqc_tables[0], 256, ev_string);
	return csqc_tables[id].buckets ? &csqc_tables[id] : NULL;
}

static qc_hashentry_t **PR_HashBucket(qc_hashtable_t *table, const char *key)
{
	// Match FTE's bucket order for hash_getkey.
	unsigned hash = 0;
	while (*key)
		hash += (hash << 3) + (hash >> 28) + *key++;
	return &table->buckets[hash % table->count];
}

static qc_hashentry_t **PR_HashFind(qc_hashentry_t **link, const char *key, int type, int index)
{
	for (; *link; link = &(*link)->next)
		if ((!type || type == (*link)->type) && !strcmp((*link)->key, key) && !index--)
			break;
	return link;
}

static void PR_HashValue(const qc_hashentry_t *entry, int dest)
{
	if (entry->type == ev_string)
	{
		VectorClear(G_VECTOR(dest));
		G_INT(dest) = PR_MakeTempString(entry->key + strlen(entry->key) + 1);
	}
	else
		memcpy(G_VECTOR(dest), entry->value, sizeof(entry->value));
}

static void PF_hash_createtab(void)
{
	int id, count, type = ev_vector;
	G_FLOAT(OFS_RETURN) = 0;
	if (!PR_IndexFromFloat(G_FLOAT(OFS_PARM0), 65537, &count) ||
		(qcvm->argc > 1 && !PR_IndexFromFloat(G_FLOAT(OFS_PARM1), 256, &type)))
		return;
	for (id = 1; id < (int)countof(csqc_tables); ++id)
		if (!csqc_tables[id].buckets)
		{
			if (PR_HashInit(&csqc_tables[id], count < 4 ? 64 : count, type ? type : ev_vector))
				G_FLOAT(OFS_RETURN) = id;
			return;
		}
}

static void PF_hash_destroytab(void)
{
	qc_hashtable_t *table = PR_HashTable();
	if (table && table != &csqc_tables[0])
		PR_HashClear(table);
}

static void PF_hash_add(void)
{
	qc_hashtable_t *table = PR_HashTable();
	const char *key, *str = NULL;
	size_t keylen, len = 0, bytes;
	qc_hashentry_t **head, **replace = NULL, *entry;
	int flags = 0, type;

	if (!table || qcvm->argc < 3 ||
		(qcvm->argc > 3 && !PR_IndexFromFloat(G_FLOAT(OFS_PARM3), 1024, &flags)))
		return;
	key = G_STRING(OFS_PARM1);
	keylen = strlen(key) + 1;
	if (keylen == 1 || keylen > STRINGTEMP_LENGTH)
		return;
	type = flags & 255;
	if (!type)
		type = table->defaulttype;
	if (type == ev_string)
	{
		str = G_STRING(OFS_PARM2);
		len = strlen(str) + 1;
		if (len > STRINGTEMP_LENGTH)
			return;
	}

	head = PR_HashBucket(table, key);
	if (!(flags & QC_HASH_ADD) || (flags & QC_HASH_REPLACE))
		replace = PR_HashFind(head, key, 0, 0);
	bytes = sizeof(*entry) + keylen + len;
	if (bytes > QC_HASH_BYTES - csqc_hash_bytes + (replace && *replace ? (*replace)->bytes : 0))
		return;
	entry = malloc(bytes);
	if (!entry)
		return;
	entry->type = type;
	entry->bytes = bytes;
	memcpy(entry->key, key, keylen);
	if (str)
		memcpy(entry->key + keylen, str, len);
	else
		memcpy(entry->value, G_VECTOR(OFS_PARM2), sizeof(entry->value));
	if (replace && *replace)
	{
		qc_hashentry_t *old = *replace;
		*replace = old->next;
		PR_HashFreeEntry(old);
	}
	csqc_hash_bytes += bytes;
	entry->next = *head;
	*head = entry;
	table->revision++;
}

static void PF_hash_get(void)
{
	qc_hashtable_t *table = PR_HashTable();
	int type = 0, index = 0;
	if (qcvm->argc > 2)
		memcpy(G_VECTOR(OFS_RETURN), G_VECTOR(OFS_PARM2), sizeof(vec3_t));
	else
		VectorClear(G_VECTOR(OFS_RETURN));
	if (table && qcvm->argc >= 2 &&
		(qcvm->argc < 4 || PR_IndexFromFloat(G_FLOAT(OFS_PARM3), 256, &type)) &&
		(qcvm->argc < 5 || PR_IndexFromFloat(G_FLOAT(OFS_PARM4), INT_MAX, &index)))
	{
		const char *key = G_STRING(OFS_PARM1);
		qc_hashentry_t *entry = *PR_HashFind(PR_HashBucket(table, key), key, type, index);
		if (entry)
			PR_HashValue(entry, OFS_RETURN);
	}
}

static void PF_hash_delete(void)
{
	qc_hashtable_t *table = PR_HashTable();
	VectorClear(G_VECTOR(OFS_RETURN));
	if (table && qcvm->argc >= 2)
	{
		const char *key = G_STRING(OFS_PARM1);
		qc_hashentry_t **link = PR_HashFind(PR_HashBucket(table, key), key, 0, 0);
		qc_hashentry_t *entry = *link;
		if (entry)
		{
			PR_HashValue(entry, OFS_RETURN);
			*link = entry->next;
			PR_HashFreeEntry(entry);
			table->revision++;
		}
	}
}

static void PF_hash_getkey(void)
{
	qc_hashtable_t *table = PR_HashTable();
	int i, index;
	G_INT(OFS_RETURN) = 0;
	if (!table || qcvm->argc < 2 || !PR_IndexFromFloat(G_FLOAT(OFS_PARM1), INT_MAX, &index))
		return;
	for (i = 0; i < table->count; ++i)
		for (qc_hashentry_t *entry = table->buckets[i]; entry; entry = entry->next)
			if (!index--)
			{
				G_INT(OFS_RETURN) = PR_MakeTempString(entry->key);
				return;
			}
}

static void PF_hash_getcb(void)
{
	qc_hashtable_t *table = PR_HashTable();
	func_t callback = G_FUNCTION(OFS_PARM1);
	char filter[STRINGTEMP_LENGTH];
	int argc = qcvm->argc, oldself = pr_global_struct->self;
	unsigned revision;

	if (!table || argc < 2 || !callback || callback >= (unsigned)qcvm->progs->numfunctions ||
		qcvm->functions[callback].first_statement <= 0)
		return;
	// A callback can overwrite all QC parameters and rotate the temp string pool.
	if (argc > 2 && q_strlcpy(filter, G_STRING(OFS_PARM2), sizeof(filter)) >= sizeof(filter))
		return;
	revision = table->revision;
	for (int i = 0; i < table->count; ++i)
		for (qc_hashentry_t *entry = table->buckets[i]; entry; entry = entry->next)
		{
			if (argc > 2 && strcmp(entry->key, filter))
				continue;
			G_INT(OFS_PARM0) = PR_MakeTempString(entry->key);
			PR_HashValue(entry, OFS_PARM1);
			qcvm->argc = 2;
			PR_ExecuteProgram(callback);
			qcvm->argc = argc;
			pr_global_struct->self = oldself;
			// Even destroying and recreating the same slot invalidates entry.
			if (revision != table->revision)
				return;
		}
}

//string buffers

struct strbuf {
	qcvm_t  *owningvm;
	char **strings;
	unsigned int used;
	unsigned int allocated;
};

#define BUFSTRBASE 1
#define NUMSTRINGBUFS 64u
static struct strbuf strbuflist[NUMSTRINGBUFS];

static void PF_buf_shutdown(void)
{
	unsigned int i, bufno;

	for (bufno = 0; bufno < NUMSTRINGBUFS; bufno++)
	{
		if (strbuflist[bufno].owningvm != qcvm)
			continue;

		for (i = 0; i < strbuflist[bufno].used; i++)
			Z_Free(strbuflist[bufno].strings[i]);
		Z_Free(strbuflist[bufno].strings);

		strbuflist[bufno].owningvm = NULL;
		strbuflist[bufno].strings = NULL;
		strbuflist[bufno].used = 0;
		strbuflist[bufno].allocated = 0;
	}
}

// #440 float() buf_create (DP_QC_STRINGBUFFERS)
static void PF_buf_create(void)
{
	unsigned int i;

	const char *type = ((qcvm->argc>0)?G_STRING(OFS_PARM0):"string");
//	unsigned int flags = ((pr_argc>1)?G_FLOAT(OFS_PARM1):1);

	if (!q_strcasecmp(type, "string"))
		;
	else
	{
		G_FLOAT(OFS_RETURN) = -1;
		return;
	}

	//flags&1 == saved. apparently.

	for (i = 0; i < NUMSTRINGBUFS; i++)
	{
		if (!strbuflist[i].owningvm)
		{
			strbuflist[i].owningvm = qcvm;
			strbuflist[i].used = 0;
			strbuflist[i].allocated = 0;
			strbuflist[i].strings = NULL;
			G_FLOAT(OFS_RETURN) = i+BUFSTRBASE;
			return;
		}
	}
	G_FLOAT(OFS_RETURN) = -1;
}
// #441 void(float bufhandle) buf_del (DP_QC_STRINGBUFFERS)
static void PF_buf_del(void)
{
	unsigned int i;
	unsigned int bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;

	if (bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	for (i = 0; i < strbuflist[bufno].used; i++)
	{
		if (strbuflist[bufno].strings[i])
			Z_Free(strbuflist[bufno].strings[i]);
	}
	Z_Free(strbuflist[bufno].strings);

	strbuflist[bufno].strings = NULL;
	strbuflist[bufno].used = 0;
	strbuflist[bufno].allocated = 0;

	strbuflist[bufno].owningvm = NULL;
}
// #442 float(float bufhandle) buf_getsize (DP_QC_STRINGBUFFERS)
static void PF_buf_getsize(void)
{
	int bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;

	G_FLOAT(OFS_RETURN) = 0;	//an invalid handle must not leak the previous return

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	G_FLOAT(OFS_RETURN) = strbuflist[bufno].used;
}
// #443 void(float bufhandle_from, float bufhandle_to) buf_copy (DP_QC_STRINGBUFFERS)
static void PF_buf_copy(void)
{
	unsigned int buffrom = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	unsigned int bufto = G_FLOAT(OFS_PARM1)-BUFSTRBASE;
	unsigned int i;

	if (bufto == buffrom)	//err...
		return;
	if (buffrom >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[buffrom].owningvm)
		return;
	if (bufto >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufto].owningvm)
		return;

	//obliterate any and all existing data.
	for (i = 0; i < strbuflist[bufto].used; i++)
		if (strbuflist[bufto].strings[i])
			Z_Free(strbuflist[bufto].strings[i]);
	Z_Free(strbuflist[bufto].strings);

	//copy new data over.
	strbuflist[bufto].used = strbuflist[bufto].allocated = strbuflist[buffrom].used;
	strbuflist[bufto].strings = Z_Malloc(strbuflist[buffrom].used * sizeof(char*));
	for (i = 0; i < strbuflist[buffrom].used; i++)
		strbuflist[bufto].strings[i] = strbuflist[buffrom].strings[i]?Z_StrDup(strbuflist[buffrom].strings[i]):NULL;
}
static int PF_buf_sort_sortprefixlen;
static int PF_buf_sort_ascending_prefix(const void *a, const void *b)
{
	return strncmp(*(char*const*)a, *(char*const*)b, PF_buf_sort_sortprefixlen);
}
static int PF_buf_sort_descending_prefix(const void *b, const void *a)
{
	return strncmp(*(char*const*)a, *(char*const*)b, PF_buf_sort_sortprefixlen);
}
// #444 void(float bufhandle, float sortprefixlen, float backward) buf_sort (DP_QC_STRINGBUFFERS)
static void PF_buf_sort(void)
{
	int bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	int sortprefixlen = G_FLOAT(OFS_PARM1);
	int backwards = G_FLOAT(OFS_PARM2);
	unsigned int s,d;
	char **strings;

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	if (sortprefixlen <= 0)
		sortprefixlen = 0x7fffffff;

	//take out the nulls first, to avoid weird/crashy sorting
	for (s = 0, d = 0, strings = strbuflist[bufno].strings; s < strbuflist[bufno].used; )
	{
		if (!strings[s])
		{
			s++;
			continue;
		}
		strings[d++] = strings[s++];
	}
	strbuflist[bufno].used = d;

	//no nulls now, sort it.
	PF_buf_sort_sortprefixlen = sortprefixlen;	//eww, a global. burn in hell.
	if (backwards)	//z first
		qsort(strings, strbuflist[bufno].used, sizeof(char*), PF_buf_sort_descending_prefix);
	else	//a first
		qsort(strings, strbuflist[bufno].used, sizeof(char*), PF_buf_sort_ascending_prefix);
}
// #445 string(float bufhandle, string glue) buf_implode (DP_QC_STRINGBUFFERS)
static void PF_buf_implode(void)
{
	int bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	const char *glue = G_STRING(OFS_PARM1);
	unsigned int gluelen = strlen(glue);
	unsigned int retlen, l, i;
	char **strings;
	char *ret;

	G_INT(OFS_RETURN) = 0;	//null string on an invalid handle

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	//count neededlength
	strings = strbuflist[bufno].strings;
	/*
	for (i = 0, retlen = 0; i < strbuflist[bufno].used; i++)
	{
		if (strings[i])
		{
			if (retlen)
				retlen += gluelen;
			retlen += strlen(strings[i]);
		}
	}
	ret = malloc(retlen+1);*/

	//generate the output
	ret = PR_GetTempString();
	for (i = 0, retlen = 0; i < strbuflist[bufno].used; i++)
	{
		if (strings[i])
		{
			if (retlen)
			{
				if (retlen+gluelen+1 > STRINGTEMP_LENGTH)
				{
					Con_Printf("PF_buf_implode: tempstring overflow\n");
					break;
				}
				memcpy(ret+retlen, glue, gluelen);
				retlen += gluelen;
			}
			l = strlen(strings[i]);
			if (retlen+l+1 > STRINGTEMP_LENGTH)
			{
				Con_Printf("PF_buf_implode: tempstring overflow\n");
				break;
			}
			memcpy(ret+retlen, strings[i], l);
			retlen += l;
		}
	}

	//add the null and return
	ret[retlen] = 0;
	G_INT(OFS_RETURN) = PR_SetEngineString(ret);
}
// #446 string(float bufhandle, float string_index) bufstr_get (DP_QC_STRINGBUFFERS)
static void PF_bufstr_get(void)
{
	unsigned int bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	unsigned int index = G_FLOAT(OFS_PARM1);
	char *ret;

	if (bufno >= NUMSTRINGBUFS)
	{
		G_INT(OFS_RETURN) = 0;
		return;
	}
	if (!strbuflist[bufno].owningvm)
	{
		G_INT(OFS_RETURN) = 0;
		return;
	}

	if (index >= strbuflist[bufno].used)
	{
		G_INT(OFS_RETURN) = 0;
		return;
	}

	if (strbuflist[bufno].strings[index])
	{
		ret = PR_GetTempString();
		q_strlcpy(ret, strbuflist[bufno].strings[index], STRINGTEMP_LENGTH);
		G_INT(OFS_RETURN) = PR_SetEngineString(ret);
	}
	else
		G_INT(OFS_RETURN) = 0;
}
// #447 void(float bufhandle, float string_index, string str) bufstr_set (DP_QC_STRINGBUFFERS)
static void PF_bufstr_set(void)
{
	unsigned int bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	unsigned int index = G_FLOAT(OFS_PARM1);
	const char *string = G_STRING(OFS_PARM2);
	unsigned int oldcount;

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	if (index >= strbuflist[bufno].allocated)
	{
		oldcount = strbuflist[bufno].allocated;
		strbuflist[bufno].allocated = (index + 256);
		strbuflist[bufno].strings = Z_Realloc(strbuflist[bufno].strings, strbuflist[bufno].allocated*sizeof(char*));
		memset(strbuflist[bufno].strings+oldcount, 0, (strbuflist[bufno].allocated - oldcount) * sizeof(char*));
	}
	//slots at or past used are not owned (buf_sort leaves stale pointers there),
	//so only replace a live entry, and clear any slots this write makes visible
	if (index < strbuflist[bufno].used)
	{
		if (strbuflist[bufno].strings[index])
			Z_Free(strbuflist[bufno].strings[index]);
	}
	else
	{
		for (oldcount = strbuflist[bufno].used; oldcount < index; oldcount++)
			strbuflist[bufno].strings[oldcount] = NULL;
		strbuflist[bufno].used = index+1;
	}
	strbuflist[bufno].strings[index] = Z_Malloc(strlen(string)+1);
	strcpy(strbuflist[bufno].strings[index], string);
}

static int PF_bufstr_add_internal(unsigned int bufno, const char *string, int appendonend)
{
	unsigned int index;
	if (appendonend)
	{
		//add on end
		index = strbuflist[bufno].used;
	}
	else
	{
		//find a hole
		for (index = 0; index < strbuflist[bufno].used; index++)
			if (!strbuflist[bufno].strings[index])
				break;
	}

	//expand it if needed
	if (index >= strbuflist[bufno].allocated)
	{
		unsigned int oldcount;
		oldcount = strbuflist[bufno].allocated;
		strbuflist[bufno].allocated = (index + 256);
		strbuflist[bufno].strings = Z_Realloc(strbuflist[bufno].strings, strbuflist[bufno].allocated*sizeof(char*));
		memset(strbuflist[bufno].strings+oldcount, 0, (strbuflist[bufno].allocated - oldcount) * sizeof(char*));
	}

	//add in the new string. index is a NULL hole or the end (not owned), so nothing to free
	strbuflist[bufno].strings[index] = Z_Malloc(strlen(string)+1);
	strcpy(strbuflist[bufno].strings[index], string);

	if (index >= strbuflist[bufno].used)
		strbuflist[bufno].used = index+1;

	return index;
}

// #448 float(float bufhandle, string str, float order) bufstr_add (DP_QC_STRINGBUFFERS)
static void PF_bufstr_add(void)
{
	size_t bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	const char *string = G_STRING(OFS_PARM1);
	qboolean ordered = G_FLOAT(OFS_PARM2);

	G_FLOAT(OFS_RETURN) = -1;	//0 is a valid index, so failure has to be distinct

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	G_FLOAT(OFS_RETURN) = PF_bufstr_add_internal(bufno, string, ordered);
}
// #449 void(float bufhandle, float string_index) bufstr_free (DP_QC_STRINGBUFFERS)
static void PF_bufstr_free(void)
{
	size_t bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	size_t index = G_FLOAT(OFS_PARM1);

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	if (index >= strbuflist[bufno].used)
		return;	//not valid anyway.

	if (strbuflist[bufno].strings[index])
		Z_Free(strbuflist[bufno].strings[index]);
	strbuflist[bufno].strings[index] = NULL;
}

// FTE match modes: auto/pattern use case-insensitive wildcards.
static qboolean PR_BufferStringMatches(const char *str, const char *pattern, int method)
{
	size_t slen, plen;
	switch (method)
	{
	case 1: return !strcmp(str, pattern);
	case 2: return !strncmp(str, pattern, strlen(pattern));
	case 3:
		slen = strlen(str);
		plen = strlen(pattern);
		return plen <= slen && !strcmp(str + slen - plen, pattern);
	case 4: return strstr(str, pattern) != NULL;
	default: return wildcmp(pattern, str);
	}
}

static void PF_bufstr_find(void)
{
	float handle = G_FLOAT(OFS_PARM0);
	float first = qcvm->argc > 3 ? G_FLOAT(OFS_PARM3) : 0;
	float stride = qcvm->argc > 4 ? G_FLOAT(OFS_PARM4) : 1;
	float mode = qcvm->argc > 2 ? G_FLOAT(OFS_PARM2) : 5;
	const char *pattern = G_STRING(OFS_PARM1);
	struct strbuf *buf;
	unsigned int idx, step;
	int method;

	G_FLOAT(OFS_RETURN) = -1;
	// Check as floats before narrowing, including NaN, infinity and overflow.
	if (!(handle >= BUFSTRBASE && handle < BUFSTRBASE + NUMSTRINGBUFS) ||
		!(first >= 0 && first < 2147483648.0f) ||
		!(stride >= 1 && stride < 2147483648.0f))
		return;
	buf = &strbuflist[(unsigned int)(handle - BUFSTRBASE)];
	if (buf->owningvm != qcvm)
		return;
	idx = (unsigned int)first;
	step = (unsigned int)stride;
	method = mode >= 0 && mode < 6 ? (int)mode : 5;
	while (idx < buf->used)
	{
		const char *str = buf->strings[idx];
		if (str && PR_BufferStringMatches(str, pattern, method))
		{
			G_FLOAT(OFS_RETURN) = idx;
			return;
		}
		if (step >= buf->used - idx)
			break;
		idx += step;
	}
}

static int PF_buf_sort_ascending(const void *a, const void *b)
{
	return strcmp(*(char*const*)a, *(char*const*)b);
}
static void PF_buf_cvarlist(void)
{
	size_t bufno = G_FLOAT(OFS_PARM0)-BUFSTRBASE;
	const char *pattern = G_STRING(OFS_PARM1);
	const char *antipattern = G_STRING(OFS_PARM2);
	unsigned int i;
	cvar_t	*var;
	int plen = strlen(pattern), alen = strlen(antipattern);
	qboolean pwc = strchr(pattern, '*')||strchr(pattern, '?'),
			 awc = strchr(antipattern, '*')||strchr(antipattern, '?');

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	//obliterate any and all existing data.
	for (i = 0; i < strbuflist[bufno].used; i++)
		if (strbuflist[bufno].strings[i])
			Z_Free(strbuflist[bufno].strings[i]);
	if (strbuflist[bufno].strings)
		Z_Free(strbuflist[bufno].strings);
	strbuflist[bufno].strings = NULL;
	strbuflist[bufno].used = strbuflist[bufno].allocated = 0;

	for (var=Cvar_FindVarAfter ("", CVAR_NONE) ; var ; var=var->next)
	{
		if (plen && (pwc?!wildcmp(pattern, var->name):strncmp(var->name, pattern, plen)))
			continue;
		if (alen && (awc?wildcmp(antipattern, var->name):!strncmp(var->name, antipattern, alen)))
			continue;

		PF_bufstr_add_internal(bufno, var->name, true);
	}

	qsort(strbuflist[bufno].strings, strbuflist[bufno].used, sizeof(char*), PF_buf_sort_ascending);
}

//directly reads a file into a stringbuffer
static void PF_buf_loadfile(void)
{
	const char *fname = G_STRING(OFS_PARM0);
	size_t bufno = G_FLOAT(OFS_PARM1)-BUFSTRBASE;
	char *buffer, *line, *nl;

	G_FLOAT(OFS_RETURN) = 0;

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	buffer = COM_QCLoadFile(fname, qcvm == &sv.qcvm, INT_MAX - 1);
	if (!buffer)
		return;

	line = buffer;
	while(line)
	{
		nl = strchr(line, '\n');
		if (nl)
			*nl++ = 0;
		PF_bufstr_add_internal(bufno, line, true);
		line = nl;
	}
	free (buffer);

	G_FLOAT(OFS_RETURN) = true;
}

static void PF_buf_writefile(void)
{
	size_t fnum = G_FLOAT(OFS_PARM0) - QC_FILE_BASE;
	size_t bufno = G_FLOAT(OFS_PARM1)-BUFSTRBASE;
	char **strings;
	unsigned int idx, midx;

	G_FLOAT(OFS_RETURN) = 0;

	if ((unsigned int)bufno >= NUMSTRINGBUFS)
		return;
	if (!strbuflist[bufno].owningvm)
		return;

	if (fnum >= qcfiles_max)
		return;
	if (qcfiles[fnum].owningvm != qcvm || !qcfiles[fnum].file || !qcfiles[fnum].mode)
		return;

	if (qcvm->argc >= 3)
	{
		if (G_FLOAT(OFS_PARM2) <= 0)
			idx = 0;
		else
			idx = G_FLOAT(OFS_PARM2);
	}
	else
		idx = 0;
	if (qcvm->argc >= 4)
		midx = idx + G_FLOAT(OFS_PARM3);
	else
		midx = strbuflist[bufno].used - idx;
	if (idx > strbuflist[bufno].used)
		idx = strbuflist[bufno].used;
	if (midx > strbuflist[bufno].used)
		midx = strbuflist[bufno].used;
	for(strings = strbuflist[bufno].strings; idx < midx; idx++)
	{
		if (strings[idx])
			fprintf(qcfiles[fnum].file, "%s\n", strings[idx]);
	}
	G_FLOAT(OFS_RETURN) = 1;
}

//entity stuff
static void PF_WasFreed(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	G_FLOAT(OFS_RETURN) = ed->free;
}
static void PF_copyentity(void)
{
	edict_t *src = G_EDICT(OFS_PARM0);
	edict_t *dst = (qcvm->argc<2)?ED_Alloc():G_EDICT(OFS_PARM1);
	if (src->free || dst->free)
		Con_Printf("PF_copyentity: entity is free\n");
	memcpy(&dst->v, &src->v, qcvm->progs->entityfields * 4);
	qcvm->pushcache_valid = false;
	PR_InvalidateFindCache (qcvm);
	dst->alpha = src->alpha;
	dst->sendinterval = src->sendinterval;
	SV_LinkEdict(dst, false);

	G_INT(OFS_RETURN) = EDICT_TO_PROG(dst);
}
static void PF_edict_for_num(void)
{	//like fteqw: numbers outside the spawned entities return world. a never-spawned slot
	//reads as not-free yet fails NUM_FOR_EDICT, and a negative number was a Host_Error.
	int num;
	if (PR_IndexFromFloat(G_FLOAT(OFS_PARM0), qcvm->num_edicts, &num))
		G_INT(OFS_RETURN) = EDICT_TO_PROG(EDICT_NUM(num));
	else
		G_INT(OFS_RETURN) = EDICT_TO_PROG(qcvm->edicts);
}
static void PF_num_for_edict(void)
{
	G_FLOAT(OFS_RETURN) = G_EDICTNUM(OFS_PARM0);
}
static int PF_ChainFieldOffset(void)
{	//menuqc declares no system fields, so chain cannot be assumed to sit at the entvars offset,
	//and a same-named field of some other type would link garbage rather than edict references.
	ddef_t *def = ED_FindField("chain");
	if (!def || (def->type & ~DEF_SAVEGLOBAL) != ev_entity)
		return -1;
	return def->ofs;
}
static void PF_findchain(void)
{
	edict_t	*ent, *chain;
	int	i, f;
	const char *s, *t;
	int cfld;

	chain = (edict_t *)qcvm->edicts;
	ent = NEXT_EDICT(qcvm->edicts);

	f = G_INT(OFS_PARM0);
	s = G_STRING(OFS_PARM1);
	if (qcvm->argc > 2)
		cfld = G_INT(OFS_PARM2);
	else
		cfld = PF_ChainFieldOffset();
	if (cfld < 0 || cfld >= qcvm->progs->entityfields)
	{	//nothing safe to link through - a guessed offset would write off the end of the edict.
		RETURN_EDICT((edict_t *)qcvm->edicts);
		return;
	}

	ent = NEXT_EDICT(qcvm->edicts);
	for (i = 1; i < qcvm->num_edicts; i++, ent = NEXT_EDICT(ent))
	{
		if (ent->free)
			continue;
		t = E_STRING(ent,f);
		if (strcmp(s, t))
			continue;
		((int*)&ent->v)[cfld] = EDICT_TO_PROG(chain);
		chain = ent;
	}

	RETURN_EDICT(chain);
}
static void PF_findfloat(void)
{
	int		e;
	int		f;
	float	s, t;
	edict_t	*ed;

	e = G_EDICTNUM(OFS_PARM0);
	f = G_INT(OFS_PARM1);
	s = G_FLOAT(OFS_PARM2);

	for (e++ ; e < qcvm->num_edicts ; e++)
	{
		ed = EDICT_NUM(e);
		if (ed->free)
			continue;
		t = E_FLOAT(ed,f);
		if (t == s)
		{
			RETURN_EDICT(ed);
			return;
		}
	}

	RETURN_EDICT(qcvm->edicts);
}
static void PF_findchainfloat(void)
{
	edict_t	*ent, *chain;
	int	i, f;
	float s, t;
	int cfld;

	chain = (edict_t *)qcvm->edicts;
	ent = NEXT_EDICT(qcvm->edicts);

	f = G_INT(OFS_PARM0);
	s = G_FLOAT(OFS_PARM1);
	if (qcvm->argc > 2)
		cfld = G_INT(OFS_PARM2);
	else
		cfld = PF_ChainFieldOffset();
	if (cfld < 0 || cfld >= qcvm->progs->entityfields)
	{	//nothing safe to link through - a guessed offset would write off the end of the edict.
		RETURN_EDICT((edict_t *)qcvm->edicts);
		return;
	}

	ent = NEXT_EDICT(qcvm->edicts);
	for (i = 1; i < qcvm->num_edicts; i++, ent = NEXT_EDICT(ent))
	{
		if (ent->free)
			continue;
		t = E_FLOAT(ent,f);
		if (s != t)
			continue;
		((int*)&ent->v)[cfld] = EDICT_TO_PROG(chain);
		chain = ent;
	}

	RETURN_EDICT(chain);
}
static void PF_findflags(void)
{
	int		e;
	int		f;
	int		s, t;
	edict_t	*ed;

	e = G_EDICTNUM(OFS_PARM0);
	f = G_INT(OFS_PARM1);
	s = G_FLOAT(OFS_PARM2);

	for (e++ ; e < qcvm->num_edicts ; e++)
	{
		ed = EDICT_NUM(e);
		if (ed->free)
			continue;
		t = E_FLOAT(ed,f);
		if (t & s)
		{
			RETURN_EDICT(ed);
			return;
		}
	}

	RETURN_EDICT(qcvm->edicts);
}
static void PF_findchainflags(void)
{
	edict_t	*ent, *chain;
	int	i, f;
	int s, t;
	int cfld;

	chain = (edict_t *)qcvm->edicts;
	ent = NEXT_EDICT(qcvm->edicts);

	f = G_INT(OFS_PARM0);
	s = G_FLOAT(OFS_PARM1);
	if (qcvm->argc > 2)
		cfld = G_INT(OFS_PARM2);
	else
		cfld = PF_ChainFieldOffset();
	if (cfld < 0 || cfld >= qcvm->progs->entityfields)
	{	//nothing safe to link through - a guessed offset would write off the end of the edict.
		RETURN_EDICT((edict_t *)qcvm->edicts);
		return;
	}

	ent = NEXT_EDICT(qcvm->edicts);
	for (i = 1; i < qcvm->num_edicts; i++, ent = NEXT_EDICT(ent))
	{
		if (ent->free)
			continue;
		t = E_FLOAT(ent,f);
		if (!(s & t))
			continue;
		((int*)&ent->v)[cfld] = EDICT_TO_PROG(chain);
		chain = ent;
	}

	RETURN_EDICT(chain);
}
static void PF_numentityfields(void)
{
	G_FLOAT(OFS_RETURN) = qcvm->progs->numfielddefs;
}
static void PF_findentityfield(void)
{
	ddef_t *fld = ED_FindField(G_STRING(OFS_PARM0));
	if (fld)
		G_FLOAT(OFS_RETURN) = fld - qcvm->fielddefs;
	else
		G_FLOAT(OFS_RETURN) = 0;	//the first field is meant to be some dummy placeholder. or it could be modelindex...
}
static void PF_entityfieldref(void)
{
	unsigned int fldidx = G_FLOAT(OFS_PARM0);
	if (fldidx >= (unsigned int)qcvm->progs->numfielddefs)
		G_INT(OFS_RETURN) = 0;
	else
		G_INT(OFS_RETURN) = qcvm->fielddefs[fldidx].ofs;
}
static void PF_entityfieldname(void)
{
	unsigned int fldidx = G_FLOAT(OFS_PARM0);
	if (fldidx < (unsigned int)qcvm->progs->numfielddefs)
		G_INT(OFS_RETURN) = qcvm->fielddefs[fldidx].s_name;
	else
		G_INT(OFS_RETURN) = 0;
}
static void PF_entityfieldtype(void)
{
	unsigned int fldidx = G_FLOAT(OFS_PARM0);
	if (fldidx >= (unsigned int)qcvm->progs->numfielddefs)
		G_FLOAT(OFS_RETURN) = ev_void;
	else
		G_FLOAT(OFS_RETURN) = qcvm->fielddefs[fldidx].type;
}
static void PF_getentfldstr(void)
{
	unsigned int fldidx = G_FLOAT(OFS_PARM0);
	edict_t *ent = G_EDICT(OFS_PARM1);
	if (fldidx < (unsigned int)qcvm->progs->numfielddefs)
	{
		char *ret = PR_GetTempString();
		const char *val = PR_UglyValueString (qcvm->fielddefs[fldidx].type, (eval_t*)((float*)&ent->v + qcvm->fielddefs[fldidx].ofs));
		q_strlcpy(ret, val, STRINGTEMP_LENGTH);
		G_INT(OFS_RETURN) = PR_SetEngineString(ret);
	}
	else
		G_INT(OFS_RETURN) = 0;
}
static void PF_putentfldstr(void)
{
	unsigned int fldidx = G_FLOAT(OFS_PARM0);
	edict_t *ent = G_EDICT(OFS_PARM1);
	const char *value = G_STRING(OFS_PARM2);
	if (fldidx < (unsigned int)qcvm->progs->numfielddefs)
		G_FLOAT(OFS_RETURN) = ED_ParseEpair ((void *)&ent->v, qcvm->fielddefs+fldidx, value, true);
	else
		G_FLOAT(OFS_RETURN) = false;
}
static qboolean PR_LoadClientEntities(const char *data)
{
	const char *end;
	edict_t *ent;
	int *created;
	size_t count = 0;
	qboolean ok = false;

	if (!*data || qcvm->num_edicts >= qcvm->max_edicts)
		return false;
	created = malloc((qcvm->max_edicts - qcvm->reserved_edicts) * sizeof(*created));
	if (!created)
		return false;
	while ((end = COM_Parse(data)) != NULL)
	{
		if (strcmp(com_token, "{") || qcvm->num_edicts >= qcvm->max_edicts ||
			count >= (size_t)qcvm->max_edicts - qcvm->reserved_edicts)
			goto done;
		ent = ED_Alloc();
		created[count++] = NUM_FOR_EDICT(ent);
		if (!(data = ED_ParseEdictSafe(end, ent)))
			goto done;
		// Do not call spawn functions: this is save-data restoration.
	}
	ok = true;
done:
	if (!ok)
		while (count > 0)
			ED_Free(EDICT_NUM(created[--count]));
	free(created);
	return ok;
}

static void PF_loadfromdata(void)
{
	G_FLOAT(OFS_RETURN) = PR_LoadClientEntities(G_STRING(OFS_PARM0)) ? 0 : -1;
}

static void PF_loadfromfile(void)
{
	char *data = COM_QCLoadFile(G_STRING(OFS_PARM0), qcvm == &sv.qcvm, 1024 * 1024);
	G_FLOAT(OFS_RETURN) = data && PR_LoadClientEntities(data) ? 0 : -1;
	free(data);
}

static void PF_cs_entityprotection(void)
{
	edict_t *ent = G_EDICT(OFS_PARM0);
	float state = G_FLOAT(OFS_PARM1);
	G_FLOAT(OFS_RETURN) = ent == qcvm->edicts ? qcvm->worldlocked : ent->qcreadonly;
	if (ent->free || (state != 0 && state != 1))
		return;
	if (ent == qcvm->edicts)
	{
		if (!qcvm->nogameaccess)
			qcvm->worldlocked = state != 0;
	}
	else
		ent->qcreadonly = state != 0;
}
static void PF_writetofile(void)
{
	size_t fileid = G_FLOAT(OFS_PARM0) - QC_FILE_BASE;
	edict_t *ent = G_EDICT(OFS_PARM1);

	G_INT(OFS_RETURN) = 0;
	if (fileid >= qcfiles_max)
		Con_Warning("PF_fwrite: invalid file handle\n");
	else if (qcfiles[fileid].owningvm != qcvm || !qcfiles[fileid].file)
		Con_Warning("PF_fwrite: file not open\n");
	else
		if (qcfiles[fileid].mode)
			ED_Write(qcfiles[fileid].file, ent);
}

static void PF_parseentitydata(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	const char *data = G_STRING(OFS_PARM1), *end;
	unsigned int offset = (qcvm->argc>2)?G_FLOAT(OFS_PARM2):0;
	if (offset)
	{
		unsigned int len = strlen(data);
		if (offset > len)
			offset = len;
	}
	if (!data[offset])
		G_FLOAT(OFS_RETURN) = 0;
	else
	{
		end = COM_Parse(data+offset);
		if (!strcmp(com_token, "{"))
		{
			end = ED_ParseEdict(end, ed);
			G_FLOAT(OFS_RETURN) = end - data;
		}
		else
			G_FLOAT(OFS_RETURN) = 0;	//doesn't look like an ent to me.
	}
}
static void PF_generateentitydata(void)
{
	edict_t *ent = G_EDICT(OFS_PARM0);
	char *buffer = PR_GetTempString();
	G_INT(OFS_RETURN) = ED_WriteToBuffer(buffer, STRINGTEMP_LENGTH, ent) ?
		PR_SetEngineString(buffer) : 0;
}
static void PF_callfunction(void)
{
	dfunction_t *fnc;
	const char *fname;
	if (!qcvm->argc)
		return;
	qcvm->argc--;
	fname = G_STRING(OFS_PARM0 + qcvm->argc*3);
	fnc = ED_FindFunction(fname);
	if (fnc && fnc->first_statement > 0)
	{
		PR_ExecuteProgram(fnc - qcvm->functions);
	}
}
static void PF_isfunction(void)
{
	const char *fname = G_STRING(OFS_PARM0);
	G_FLOAT(OFS_RETURN) = ED_FindFunction(fname)?true:false;
}

//other stuff
static double PR_GetTime(int timer)
{
	switch (timer)
	{
	case 0:		// legacy frame-start clock
	case 3:		// engine uptime
		return realtime;
	case 1:		// live system clock
		return Sys_DoubleTime();
	case 2:		// elapsed time within this frame
		if (host_framestart > 0)
		{
			double elapsed = Sys_DoubleTime() - host_framestart;
			return q_max(0.0, elapsed);
		}
		return 0;
	case 5:		// client simulation clock
		return qcvm == &cl.qcvm ? cl.time : realtime;
	default:
		Con_DPrintf("PF_gettime: unsupported timer %i\n", timer);
		return realtime;
	}
}

static void PF_gettimef (void)
{
	double timer = qcvm->argc > 0 ? G_FLOAT(OFS_PARM0) : 0;
	G_FLOAT(OFS_RETURN) = PR_GetTime(timer >= INT_MIN && timer <= INT_MAX ? (int)timer : -1);
}

static void PF_gettimed (void)
{
	int timer = qcvm->argc > 0 ? G_INT(OFS_PARM0) : 0;
	G_DOUBLE(OFS_RETURN) = PR_GetTime(timer);
}
#define STRINGIFY2(x) #x
#define STRINGIFY(x) STRINGIFY2(x)
static void PF_infokey_internal(qboolean returnfloat)
{
	unsigned int ent = G_EDICTNUM(OFS_PARM0);
	const char *key = G_STRING(OFS_PARM1);
	const char *r;
	char buf[1024];
	if (!ent)
	{
		if (!strcmp(key, "*version"))
		{
			q_snprintf(buf, sizeof(buf), ENGINE_NAME_AND_VER);
			r = buf;
		}
		else
		{
			r = Info_GetKey(svs.serverinfo, key, buf, sizeof(buf));
			if (!*r)
				r = NULL;
		}
	}
	else if (ent <= (unsigned int)svs.maxclients && svs.clients[ent-1].active)
	{
		client_t *cl = &svs.clients[ent-1];
		r = buf;
		if (!strcmp(key, "ip"))
			r = NET_QSocketGetTrueAddressString(cl->netconnection);
		else if (!strcmp(key, "ping"))
		{
			float total = 0;
			unsigned int j;
			for (j = 0; j < NUM_PING_TIMES; j++)
				total+=cl->ping_times[j];
			total /= NUM_PING_TIMES;
			q_snprintf(buf, sizeof(buf), "%f", total);
		}
		else if (!strcmp(key, "protocol"))
		{
			switch(sv.protocol)
			{
			case PROTOCOL_NETQUAKE:
				r = "quake";
				break;
			case PROTOCOL_FITZQUAKE:
				r = "fitz666";
				break;
			case PROTOCOL_RMQ:
				r = "rmq999";
				break;
			default:
				r = "";
				break;
			}
		}
		else if (!strcmp(key, "name"))
			r = cl->name;
		else if (!strcmp(key, "topcolor"))
			q_snprintf(buf, sizeof(buf), "%u", cl->colors>>4);
		else if (!strcmp(key, "bottomcolor"))
			q_snprintf(buf, sizeof(buf), "%u", cl->colors&15);
		else if (!strcmp(key, "team"))	//nq doesn't really do teams. qw does though. yay compat?
			q_snprintf(buf, sizeof(buf), "t%u", (cl->colors&15)+1);
		else if (!strcmp(key, "*VIP"))
			r = "";
		else if (!strcmp(key, "*spectator"))
			r = "";
		else if (!strcmp(key, "csqcactive"))
			r = (cl->csqcactive?"1":"0");
		else
		{
			r = Info_GetKey(cl->userinfo, key, buf, sizeof(buf));
			if (!*r)
				r = NULL;
		}
	}
	else r = NULL;

	if (returnfloat)
	{
		if (r)
			G_FLOAT(OFS_RETURN) = atof(r);
		else
			G_FLOAT(OFS_RETURN) = 0;
	}
	else
	{
		if (r)
		{
			char *temp = PR_GetTempString();
			q_strlcpy(temp, r, STRINGTEMP_LENGTH);
			G_INT(OFS_RETURN) = PR_SetEngineString(temp);
		}
		else
			G_INT(OFS_RETURN) = 0;
	}
}
static void PF_infokey_s(void)
{
	PF_infokey_internal(false);
}
static void PF_infokey_f(void)
{
	PF_infokey_internal(true);
}

static void PF_multicast_internal(qboolean reliable, byte *pvs, unsigned int requireext2)
{
	unsigned int i;
	int cluster;
	mleaf_t *playerleaf;
	if (!pvs)
	{
		if (!requireext2)
			SZ_Write((reliable?&sv.reliable_datagram:&sv.datagram), sv.multicast.data, sv.multicast.cursize);
		else
		{
			for (i = 0; i < (unsigned int)svs.maxclients; i++)
			{
				if (!svs.clients[i].active)
					continue;
				if (!(svs.clients[i].protocol_pext2 & requireext2))
					continue;
				SZ_Write((reliable?&svs.clients[i].message:&svs.clients[i].datagram), sv.multicast.data, sv.multicast.cursize);
			}
		}
	}
	else
	{
		for (i = 0; i < (unsigned int)svs.maxclients; i++)
		{
			if (!svs.clients[i].active)
				continue;

			if (requireext2 && !(svs.clients[i].protocol_pext2 & requireext2))
				continue;

			//figure out which cluster (read: pvs index) to use.
			playerleaf = Mod_PointInLeaf(svs.clients[i].edict->v.origin, qcvm->worldmodel);
			cluster = playerleaf - qcvm->worldmodel->leafs;
			cluster--;	//pvs is 1-based, leaf 0 is discarded.
			if (cluster < 0 || (pvs[cluster>>3] & (1<<(cluster&7))))
			{
				//they can see it. add it in to whichever buffer is appropriate.
				if (reliable)
					SZ_Write(&svs.clients[i].message, sv.multicast.data, sv.multicast.cursize);
				else
					SZ_Write(&svs.clients[i].datagram, sv.multicast.data, sv.multicast.cursize);
			}
		}
	}
}
//MULTICAST_PVS: each client by its own view PVS, so players and observers
//(and an external .vis kept from players) get events exactly as they get entities.
static void PF_multicast_pvs(qboolean reliable, const float *org, unsigned int requireext2)
{
	unsigned int i;
	mleaf_t *leaf = Mod_PointInLeaf((float *)org, qcvm->worldmodel);
	int cluster = (int)(leaf - qcvm->worldmodel->leafs) - 1;	//pvs is 1-based, leaf 0 is discarded.

	for (i = 0; i < (unsigned int)svs.maxclients; i++)
	{
		byte *pvs;
		if (!svs.clients[i].active || !svs.clients[i].edict)
			continue;
		if (requireext2 && !(svs.clients[i].protocol_pext2 & requireext2))
			continue;
		if (cluster >= 0 && cluster < qcvm->worldmodel->numleafs)	//out-of-range leafs reach everyone, like leaf 0
		{
			pvs = SV_ClientViewPVS(&svs.clients[i], qcvm->worldmodel);
			if (!(pvs[cluster>>3] & (1<<(cluster&7))))
				continue;
		}
		if (reliable)
			SZ_Write(&svs.clients[i].message, sv.multicast.data, sv.multicast.cursize);
		else
			SZ_Write(&svs.clients[i].datagram, sv.multicast.data, sv.multicast.cursize);
	}
}
//FIXME: shouldn't really be using pext2, but we don't track the earlier extensions, and it should be safe enough.
static void SV_Multicast(multicast_t to, float *org, int msg_entity, unsigned int requireext2)
{
	unsigned int i;

	if (to == MULTICAST_INIT && sv.state != ss_loading)
	{
		SV_ReserveSignonSpace (sv.multicast.cursize);
		SZ_Write (sv.signon, sv.multicast.data, sv.multicast.cursize);
		to = MULTICAST_ALL_R;	//and send to players that are already on
	}

	switch(to)
	{
	case MULTICAST_INIT:
			SV_ReserveSignonSpace (sv.multicast.cursize);
			SZ_Write (sv.signon, sv.multicast.data, sv.multicast.cursize);
		break;
	case MULTICAST_ALL_R:
	case MULTICAST_ALL_U:
		PF_multicast_internal(to==MULTICAST_ALL_R, NULL, requireext2);
		break;
	case MULTICAST_PHS_R:
	case MULTICAST_PHS_U:
		//we don't support phs, that would require lots of pvs decompression+merging stuff, and many q1bsps have a LOT of leafs.
		PF_multicast_internal(to==MULTICAST_PHS_R, NULL/*Mod_LeafPHS(Mod_PointInLeaf(org, qcvm->worldmodel), qcvm->worldmodel)*/, requireext2);
		break;
	case MULTICAST_PVS_R:
	case MULTICAST_PVS_U:
		PF_multicast_pvs(to==MULTICAST_PVS_R, org, requireext2);
		break;
	case MULTICAST_ONE_R:
	case MULTICAST_ONE_U:
		i = msg_entity-1;
		if (i >= (unsigned int)svs.maxclients)
			break;
		//a unicast, which ignores pvs.
		//(unlike vanilla this allows unicast unreliables, so woo)
		if (svs.clients[i].active)
		{
			SZ_Write(((to==MULTICAST_ONE_R)?&svs.clients[i].message:&svs.clients[i].datagram), sv.multicast.data, sv.multicast.cursize);
		}
		break;
	default:
		break;
	}
	SZ_Clear(&sv.multicast);
}
static void PF_multicast(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	multicast_t to = G_FLOAT(OFS_PARM1);
	SV_Multicast(to, org, NUM_FOR_EDICT(PROG_TO_EDICT(pr_global_struct->msg_entity)), 0);
}
static void PF_randomvector(void)
{
	vec3_t temp;
	do
	{
		temp[0] = (rand() & 32767) * (2.0 / 32767.0) - 1.0;
		temp[1] = (rand() & 32767) * (2.0 / 32767.0) - 1.0;
		temp[2] = (rand() & 32767) * (2.0 / 32767.0) - 1.0;
	} while (DotProduct(temp, temp) >= 1);
	VectorCopy (temp, G_VECTOR(OFS_RETURN));
}
static void PF_checkextension(void);
static void PF_checkbuiltin(void);
static void PF_builtinsupported(void);

static void PF_uri_escape(void)
{
	static const char *hex = "0123456789ABCDEF";

	char *result = PR_GetTempString();
	char *o = result;
	const unsigned char *s = (const unsigned char*)G_STRING(OFS_PARM0);
	*result = 0;
	while (*s && o < result+STRINGTEMP_LENGTH-4)
	{
		if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9')
				|| *s == '.' || *s == '-' || *s == '_')
			*o++ = *s++;
		else
		{
			*o++ = '%';
			*o++ = hex[*s>>4];
			*o++ = hex[*s&0xf];
			s++;
		}
	}
	*o = 0;
	G_INT(OFS_RETURN) = PR_SetEngineString(result);
}
static void PF_uri_unescape(void)
{
	const char *s = G_STRING(OFS_PARM0), *i;
	char *resultbuf = PR_GetTempString(), *o;
	unsigned char hex;
	i = s; o = resultbuf;
	while (*i && o < resultbuf+STRINGTEMP_LENGTH-2)
	{
		if (*i == '%')
		{
			hex = 0;
			if (i[1] >= 'A' && i[1] <= 'F')
				hex += i[1]-'A'+10;
			else if (i[1] >= 'a' && i[1] <= 'f')
				hex += i[1]-'a'+10;
			else if (i[1] >= '0' && i[1] <= '9')
				hex += i[1]-'0';
			else
			{
				*o++ = *i++;
				continue;
			}
			hex <<= 4;
			if (i[2] >= 'A' && i[2] <= 'F')
				hex += i[2]-'A'+10;
			else if (i[2] >= 'a' && i[2] <= 'f')
				hex += i[2]-'a'+10;
			else if (i[2] >= '0' && i[2] <= '9')
				hex += i[2]-'0';
			else
			{
				*o++ = *i++;
				continue;
			}
			*o++ = hex;
			i += 3;
		}
		else
			*o++ = *i++;
	}
	*o = 0;
	G_INT(OFS_RETURN) = PR_SetEngineString(resultbuf);
}
static void PF_crc16(void)
{
	qboolean insens = G_FLOAT(OFS_PARM0);
	const char *str = PF_VarString(1);
	size_t len = strlen(str);

	if (insens)
	{
		unsigned short	crc;

		CRC_Init (&crc);
		while (len--)
			CRC_ProcessByte(&crc, q_tolower(*str++));
		G_FLOAT(OFS_RETURN) = crc;
	}
	else
		G_FLOAT(OFS_RETURN) = CRC_Block((const byte*)str, len);
}
static void PF_digest_hex(void)
{
	const char *hashtype = G_STRING(OFS_PARM0);
	const byte *data = (const byte*)PF_VarString(1);
	size_t len = strlen((const char*)data);
	const char *hex = "0123456789abcdef";	//lowercase for every algorithm, like fte and dp
	char *resultbuf;
	byte hashdata[DIGEST_MAXSIZE];
	static const struct {
		const char *name;
		const hashfunc_t *hash;
	} algorithms[] = {
		{"MD5", &hash_md5}, {"SHA1", &hash_sha1},
		{"SHA224", &hash_sha2_224}, {"SHA2-224", &hash_sha2_224},
		{"SHA256", &hash_sha2_256}, {"SHA2-256", &hash_sha2_256},
		{"SHA384", &hash_sha2_384}, {"SHA2-384", &hash_sha2_384},
		{"SHA512", &hash_sha2_512}, {"SHA2-512", &hash_sha2_512}
	};

	if (!strcmp(hashtype, "CRC16"))
	{
		int crc = CRC_Block((const byte*)data, len);
		hashdata[0] = crc&0xff;
		hashdata[1] = (crc>>8)&0xff;
		len = 2;
	}
	else if (!strcmp(hashtype, "MD4"))
	{
		Com_BlockFullChecksum((void*)data, len, hashdata);
		len = 16;
	}
	else
	{
		size_t i;
		for (i = 0; i < countof(algorithms); ++i)
		{
			if (!strcmp(hashtype, algorithms[i].name))
				break;
		}
		if (i == countof(algorithms))
		{
			Con_Printf("PF_digest_hex: Unsupported digest %s\n", hashtype);
			G_INT(OFS_RETURN) = 0;
			return;
		}
		len = CalcHash(algorithms[i].hash, hashdata, sizeof(hashdata), data, len);
	}

	resultbuf = PR_GetTempString();
	G_INT(OFS_RETURN) = PR_SetEngineString(resultbuf);
	data = hashdata;
	while (len --> 0)
	{
		*resultbuf++ = hex[*data>>4];
		*resultbuf++ = hex[*data&0xf];
		data++;
	}
	*resultbuf = 0;
}

static void PF_strlennocol(void)
{
	int r = 0;
	struct markup_s mu;

	PR_Markup_Begin(&mu, G_STRING(OFS_PARM0), vec3_origin, 1);
	while (PR_Markup_Parse(&mu))
		r++;
	G_FLOAT(OFS_RETURN) = r;
}
static void PF_strdecolorize(void)
{
	int l, c;
	char *r = PR_GetTempString();
	struct markup_s mu;

	PR_Markup_Begin(&mu, G_STRING(OFS_PARM0), vec3_origin, 1);
	for (l = 0; l < STRINGTEMP_LENGTH-1; l++)
	{
		c = PR_Markup_Parse(&mu);
		if (!c)
			break;
		r[l] = c;
	}
	r[l] = 0;

	G_INT(OFS_RETURN) = PR_SetEngineString(r);
}
enum
{
	RF_VIEWMODEL		= 1u<<0,	//uses a different view matrix, hidden from mirrors.
	RF_EXTERNALMODEL	= 1u<<1,	//hidden except in mirrors.
	RF_DEPTHHACK		= 1u<<2,	//uses a different projection matrix (with depth squished by a third, optionally also using separate viewmodel fov)
	RF_ADDITIVE			= 1u<<3,	//additive blend mode, because .effects was meant to be handled by the csqc.
	RF_USEAXIS			= 1u<<4,	//explicit matrix defined in v_forward/v_right/v_up/.origin instead of calculating from angles (yay skew+scale)
	RF_NOSHADOW			= 1u<<5,	//disable shadows, because .effects was meant to be handled by the csqc.
	RF_WEIRDFRAMETIMES	= 1u<<6,	//change frame*time fields to need to be translated as realframeNtime='time-frameNtime' to determine which pose to use.
	RF_FIRSTPERSON		= 1u<<10,
						//CONSULT OTHER ENGINES BEFORE ADDING NEW FLAGS.
};
static qmodel_t *PR_TagModel(const edict_t *ed)
{
	float index = ed->v.modelindex;
	return index > -MAX_MODELS && index < MAX_MODELS ? PR_GetVMModel((int)index) : NULL;
}

static int PR_TagIndex(float value)
{
	return value >= 1 && (double)value <= INT_MAX ? (int)value : 0;
}

static unsigned int PR_EntityRenderFlags(edict_t *ed)
{
	eval_t *field = GetEdictFieldValue(ed, qcvm->extfields.renderflags);
	return field && field->_float > 0 && (double)field->_float <= UINT_MAX ?
		(unsigned int)field->_float : 0;
}

static qboolean PR_TagTransform(edict_t *ed, qmodel_t *model, int tag, float out[3][4])
{
	qboolean csqc = qcvm == &cl.qcvm;
	eval_t *second = csqc ? GetEdictFieldValue(ed, qcvm->extfields.frame2) : NULL;
	eval_t *blend = csqc ? GetEdictFieldValue(ed, qcvm->extfields.lerpfrac) : NULL;
	float frame = ed->v.frame;
	float frame2 = second ? second->_float : frame;

	return tag > 0 && model && model->type == mod_alias &&
		isfinite(frame) && isfinite(frame2) && fabs(frame) < INT_MAX && fabs(frame2) < INT_MAX &&
		Mod_MD3TagTransform(Mod_Extradata(model), tag, (int)frame, (int)frame2, blend ? blend->_float : 0, out);
}

static void PR_TagLocalMatrix(edict_t *ed, int tag, float out[3][4])
{
	qmodel_t *model = PR_TagModel(ed);
	float tagmatrix[3][4], combined[3][4];

	// Like FTE's bonemat_fromentity, tag transforms ignore .scale.
	R_EntityTransformMatrix (ed->v.origin, ed->v.angles, !model || model->type == mod_alias, 1, out);
	if (PR_TagTransform(ed, model, tag, tagmatrix))
	{
		R_ConcatTransforms(out, tagmatrix, combined);
		memcpy(out, combined, sizeof(combined));
	}
}

// FTE composes the tag with the caller's basis, including the scaled offset. // woods #csqc
static void PF_rotatevectorsbytag(void)
{
	edict_t *ed = ED_LiveEdictFromOffset(G_INT(OFS_PARM0));
	float matrix[3][4], scale;
	vec3_t axes[3];
	eval_t *field;
	float *out = G_VECTOR(OFS_RETURN);

	VectorClear(out);
	if (!ed)
		return;
	VectorCopy(ed->v.origin, out);
	if (!PR_TagTransform(ed, PR_TagModel(ed), PR_TagIndex(G_FLOAT(OFS_PARM1)), matrix))
		return;
	field = GetEdictFieldValue(ed, qcvm->extfields.scale);
	scale = field && isfinite(field->_float) && field->_float ? field->_float : 1;
	for (int i = 0; i < 3; ++i)
		VectorScale(matrix[i], scale, axes[i]);
	VectorMA(out, scale * matrix[0][3], pr_global_struct->v_forward, out);
	VectorMA(out, -scale * matrix[1][3], pr_global_struct->v_right, out);
	VectorMA(out, scale * matrix[2][3], pr_global_struct->v_up, out);
	PR_RotateBasis(axes, true);
}

static qboolean PR_ApplyTagParents(edict_t *ed, float out[3][4], unsigned int *inherited)
{
	unsigned int offset;
	int depth = 0;

	if (qcvm->extfields.tag_entity < 0)
		return true;
	while ((offset = GetEdictFieldValue(ed, qcvm->extfields.tag_entity)->edict))
	{
		eval_t *index = GetEdictFieldValue(ed, qcvm->extfields.tag_index);
		float parent[3][4], combined[3][4];

		ed = ED_LiveEdictFromOffset(offset);
		if (!ed || depth++ == MAX_ATTACHMENT_DEPTH)
			return false;
		PR_TagLocalMatrix(ed, index ? PR_TagIndex(index->_float) : 0, parent);
		R_ConcatTransforms(parent, out, combined);
		memcpy(out, combined, sizeof(combined));
		if (inherited)
			*inherited |= PR_EntityRenderFlags(ed) & (RF_VIEWMODEL | RF_EXTERNALMODEL | RF_DEPTHHACK | RF_FIRSTPERSON);
	}
	return true;
}

static void PF_gettagindex(void)
{
	edict_t *ed = ED_LiveEdictFromOffset(G_INT(OFS_PARM0));
	G_FLOAT(OFS_RETURN) = ed ? Mod_MD3TagIndex(PR_TagModel(ed), G_STRING(OFS_PARM1)) : 0;
}

static void PF_gettaginfo(void)
{
	edict_t *ed = ED_LiveEdictFromOffset(G_INT(OFS_PARM0));
	float transform[3][4];
	int i, tag = PR_TagIndex(G_FLOAT(OFS_PARM1));

	if (ed)
	{
		PR_TagLocalMatrix(ed, tag, transform);
		if (!PR_ApplyTagParents(ed, transform, NULL))
			PR_TagLocalMatrix(ed, tag, transform);
	}
	else
		R_EntityTransformMatrix(vec3_origin, vec3_origin, false, 1, transform);

	for (i = 0; i < 3; i++)
	{
		G_FLOAT(OFS_RETURN+i) = transform[i][3];
		pr_global_struct->v_forward[i] = transform[i][0];
		pr_global_struct->v_right[i] = -transform[i][1];
		pr_global_struct->v_up[i] = transform[i][2];
	}
	VectorNormalize(pr_global_struct->v_forward);
	VectorNormalize(pr_global_struct->v_right);
	VectorNormalize(pr_global_struct->v_up);
}

static void PF_setattachment(void)
{
	edict_t *ed = ED_LiveEdictFromOffset(G_INT(OFS_PARM0));
	edict_t *parent = ED_LiveEdictFromOffset(G_INT(OFS_PARM1));
	eval_t *field;
	int tag = 0;

	const char *tagname = G_STRING(OFS_PARM2);

	if (!ed || ed == qcvm->edicts)
		return;
	if (parent && parent != qcvm->edicts && *tagname)
	{
		qmodel_t *model = PR_TagModel(parent);
		if (!model)
			Con_DPrintf("setattachment(edict %i, edict %i, string \"%s\"): Couldn't load model\n",
				NUM_FOR_EDICT(ed), NUM_FOR_EDICT(parent), tagname);
		else if (!(tag = Mod_MD3TagIndex(model, tagname)))
			Con_DPrintf("setattachment(edict %i, edict %i, string \"%s\"): tried to find tag named \"%s\" on entity %i (model \"%s\") but could not find it\n",
				NUM_FOR_EDICT(ed), NUM_FOR_EDICT(parent), tagname, tagname, NUM_FOR_EDICT(parent), model->name);
	}
	if ((field = GetEdictFieldValue(ed, qcvm->extfields.tag_entity)))
		field->edict = parent ? EDICT_TO_PROG(parent) : 0;
	if ((field = GetEdictFieldValue(ed, qcvm->extfields.tag_index)))
		field->_float = tag;
}
static void PF_void_stub(void)
{
	G_FLOAT(OFS_RETURN) = 0;
}

static struct svcustomstat_s *PR_CustomStat(int idx, int type)
{
	size_t i;
	if (idx < 0 || idx >= MAX_CL_STATS)
		return NULL;
	switch(type)
	{
	case ev_ext_integer:
	case ev_ext_uint32:
	case ev_float:
//	case ev_ext_sint64:
//	case ev_ext_uint64:
//	case ev_ext_double:
	case ev_vector:
	case ev_entity:
		break;
	default:
		return NULL;
	}

	for (i = 0; i < sv.numcustomstats; i++)
	{
		if (sv.customstats[i].idx == idx && (sv.customstats[i].type==ev_string) == (type==ev_string))
			break;
	}
	if (i == sv.numcustomstats)
		sv.numcustomstats++;
	sv.customstats[i].idx = idx;
	sv.customstats[i].type = type;
	sv.customstats[i].fld = 0;
	sv.customstats[i].ptr = NULL;
	return &sv.customstats[i];
}
static void PF_clientstat(void)
{
	int idx = G_FLOAT(OFS_PARM0);
	int type = G_FLOAT(OFS_PARM1);
	int fldofs = G_INT(OFS_PARM2);
	struct svcustomstat_s *stat = PR_CustomStat(idx, type);
	if (!stat)
		return;
	stat->fld = fldofs;
}
static void PF_globalstat(void)
{
	int idx = G_FLOAT(OFS_PARM0);
	int type = G_FLOAT(OFS_PARM1);
	const char *globname = G_STRING(OFS_PARM2);
	eval_t *ptr = PR_FindExtGlobal(type, globname);
	struct svcustomstat_s *stat;
	if (ptr)
	{
		stat = PR_CustomStat(idx, type);
		if (!stat)
			return;
		stat->ptr = ptr;
	}
}
static void PF_pointerstat(void)
{
	int idx = G_FLOAT(OFS_PARM0);
	int type = G_FLOAT(OFS_PARM1);
	int qcptr = G_INT(OFS_PARM2);
	struct svcustomstat_s *stat;
	if (qcptr < 0 || qcptr >= qcvm->max_edicts*qcvm->edict_size || (qcptr%qcvm->edict_size)<sizeof(edict_t)-sizeof(entvars_t))
		return;	//invalid pointer. this is a more strict check than the qcvm...
	stat = PR_CustomStat(idx, type);
	if (!stat)
		return;
	stat->ptr = (eval_t *)((byte *)qcvm->edicts + qcptr);
}

static void PF_isbackbuffered(void)
{
	unsigned int plnum = G_EDICTNUM(OFS_PARM0)-1;
	G_FLOAT(OFS_RETURN) = true;	//assume the connection is clogged.
	if (plnum > (unsigned int)svs.maxclients)
		return;	//make error?
	if (!svs.clients[plnum].active)
		return; //empty slot
	if (svs.clients[plnum].message.cursize > DATAGRAM_MTU)
		return;
	G_FLOAT(OFS_RETURN) = false;	//okay to spam with more reliables.
}

#ifdef PSET_SCRIPT
int PF_SV_ForceParticlePrecache(const char *s)
{
	unsigned int i;
	for (i = 1; i < MAX_PARTICLETYPES; i++)
	{
		if (!sv.particle_precache[i])
		{
			if (sv.state != ss_loading)
			{
				MSG_WriteByte(&sv.multicast, svcdp_precache);
				MSG_WriteShort(&sv.multicast, i|0x4000);
				MSG_WriteString(&sv.multicast, s);
				SV_Multicast(MULTICAST_ALL_R, NULL, 0, PEXT2_REPLACEMENTDELTAS); //FIXME
			}

			sv.particle_precache[i] = strcpy(Hunk_Alloc(strlen(s)+1), s);	//weirdness to avoid issues with tempstrings
			return i;
		}
		if (!strcmp(sv.particle_precache[i], s))
			return i;
	}
	return 0;
}
static void PF_sv_particleeffectnum(void)
{
	const char	*s;
	unsigned int i;
	extern cvar_t r_particledesc;

	s = G_STRING(OFS_PARM0);
	G_FLOAT(OFS_RETURN) = 0;
//	PR_CheckEmptyString (s);

	if (!*s)
		return;

	if (!sv.particle_precache[1] && (!strncmp(s, "effectinfo.", 11) || strstr(r_particledesc.string, "effectinfo")))
		COM_Effectinfo_Enumerate(PF_SV_ForceParticlePrecache);

	for (i = 1; i < MAX_PARTICLETYPES; i++)
	{
		if (!sv.particle_precache[i])
		{
			if (sv.state != ss_loading)
			{
				if (pr_ext_warned_particleeffectnum++ < 3)
					Con_Warning ("PF_sv_particleeffectnum(%s): Precache should only be done in spawn functions\n", s);

				MSG_WriteByte(&sv.multicast, svcdp_precache);
				MSG_WriteShort(&sv.multicast, i|0x4000);
				MSG_WriteString(&sv.multicast, s);
				SV_Multicast(MULTICAST_ALL_R, NULL, 0, PEXT2_REPLACEMENTDELTAS);
			}

			sv.particle_precache[i] = strcpy(Hunk_Alloc(strlen(s)+1), s);	//weirdness to avoid issues with tempstrings
			G_FLOAT(OFS_RETURN) = i;
			return;
		}
		if (!strcmp(sv.particle_precache[i], s))
		{
			if (sv.state != ss_loading && !pr_checkextension.value)
			{
				if (pr_ext_warned_particleeffectnum++ < 3)
					Con_Warning ("PF_sv_particleeffectnum(%s): Precache should only be done in spawn functions\n", s);
			}
			G_FLOAT(OFS_RETURN) = i;
			return;
		}
	}
	PR_RunError ("PF_sv_particleeffectnum: overflow");
}
static void PF_sv_trailparticles(void)
{
	int efnum;
	int ednum;
	float *start = G_VECTOR(OFS_PARM2);
	float *end = G_VECTOR(OFS_PARM3);

	/*DP gets this wrong, lets try to be compatible*/
	if ((unsigned int)G_INT(OFS_PARM1) >= MAX_EDICTS*(unsigned int)qcvm->edict_size)
	{
		ednum = G_EDICTNUM(OFS_PARM0);
		efnum = G_FLOAT(OFS_PARM1);
	}
	else
	{
		efnum = G_FLOAT(OFS_PARM0);
		ednum = G_EDICTNUM(OFS_PARM1);
	}

	if (efnum <= 0)
		return;

	MSG_WriteByte(&sv.multicast, svcdp_trailparticles);
	MSG_WriteShort(&sv.multicast, ednum);
	MSG_WriteShort(&sv.multicast, efnum);
	MSG_WriteCoord(&sv.multicast, start[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, start[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, start[2], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, end[0], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, end[1], sv.protocolflags);
	MSG_WriteCoord(&sv.multicast, end[2], sv.protocolflags);

	SV_Multicast(MULTICAST_PHS_U, start, 0, PEXT2_REPLACEMENTDELTAS);
}
static void PF_sv_pointparticles(void)
{
	int efnum = G_FLOAT(OFS_PARM0);
	float *org = G_VECTOR(OFS_PARM1);
	float *vel = (qcvm->argc < 3)?vec3_origin:G_VECTOR(OFS_PARM2);
	int count = (qcvm->argc < 4)?1:G_FLOAT(OFS_PARM3);

	if (efnum <= 0)
		return;
	if (count > 65535)
		count = 65535;
	if (count < 1)
		return;

	if (count == 1 && !vel[0] && !vel[1] && !vel[2])
	{
		MSG_WriteByte(&sv.multicast, svcdp_pointparticles1);
		MSG_WriteShort(&sv.multicast, efnum);
		MSG_WriteCoord(&sv.multicast, org[0], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[1], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[2], sv.protocolflags);
	}
	else
	{
		MSG_WriteByte(&sv.multicast, svcdp_pointparticles);
		MSG_WriteShort(&sv.multicast, efnum);
		MSG_WriteCoord(&sv.multicast, org[0], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[1], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, org[2], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, vel[0], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, vel[1], sv.protocolflags);
		MSG_WriteCoord(&sv.multicast, vel[2], sv.protocolflags);
		MSG_WriteShort(&sv.multicast, count);
	}

	SV_Multicast(MULTICAST_PVS_U, org, 0, PEXT2_REPLACEMENTDELTAS);
}

int PF_CL_ForceParticlePrecache(const char *s)
{
	int i;

	//check if an ssqc one already exists with that name
	for (i = 1; i < MAX_PARTICLETYPES; i++)
	{
		if (!cl.particle_precache[i].name)
			break;	//nope, no more known
		if (!strcmp(cl.particle_precache[i].name, s))
			return i;
	}

	//nope, check for a csqc one, and allocate if needed
	for (i = 1; i < MAX_PARTICLETYPES; i++)
	{
		if (!cl.local_particle_precache[i].name)
		{
			cl.local_particle_precache[i].name = strcpy(Hunk_Alloc(strlen(s)+1), s);	//weirdness to avoid issues with tempstrings
			cl.local_particle_precache[i].index = PScript_FindParticleType(cl.local_particle_precache[i].name);
			return -i;
		}
		if (!strcmp(cl.local_particle_precache[i].name, s))
			return -i;
	}

	//err... too many. bum.
	return 0;
}
int PF_CL_GetParticle(int idx)
{	//negatives are csqc-originated particles, positives are ssqc-originated, for consistency allowing networking of particles as identifiers
	if (!idx)
		return P_INVALID;
	if (idx < 0)
	{
		if (idx <= -MAX_PARTICLETYPES)
			return P_INVALID;
		idx = -idx;
		if (!cl.local_particle_precache[idx].name)
			return P_INVALID;
		return cl.local_particle_precache[idx].index;
	}
	else
	{
		if (idx >= MAX_PARTICLETYPES || !cl.particle_precache[idx].name)
			return P_INVALID;
		return cl.particle_precache[idx].index;
	}
}

static void PF_cl_boxparticles(void)
{
	float id = G_FLOAT(OFS_PARM0), flags = qcvm->argc > 7 ? G_FLOAT(OFS_PARM7) : 0;
	float *min = G_VECTOR(OFS_PARM2), *max = G_VECTOR(OFS_PARM3);
	float *velmin = G_VECTOR(OFS_PARM4), *velmax = G_VECTOR(OFS_PARM5);
	int type;
	if (!isfinite(id) || fabs(id) >= MAX_PARTICLETYPES || !PF_EffectVector(min) || !PF_EffectVector(max) ||
		!isfinite(flags) || flags < 0 || flags > 255)
		return;
	type = PF_CL_GetParticle((int)id);
	if (type == P_INVALID)
		return;
	if ((int)flags & 128)
		PScript_ParticleTrail(min, max, type, 1, 0, NULL, NULL);
	else if (PF_EffectVector(velmin) && PF_EffectVector(velmax))
		PScript_RunParticleBox(type, NULL, 0, min, max, velmin, velmax, PF_EffectCount(G_FLOAT(OFS_PARM6)), 0);
}

static void PF_cl_particleeffectnum(void)
{
	const char	*s;

	s = G_STRING(OFS_PARM0);
	G_FLOAT(OFS_RETURN) = 0;
//	PR_CheckEmptyString (s);

	if (!*s)
		return;

	G_FLOAT(OFS_RETURN) = PF_CL_ForceParticlePrecache(s);
	if (!G_FLOAT(OFS_RETURN))
		PR_RunError ("PF_cl_particleeffectnum: overflow");
}
// Name lookup only; regenerating an effect's script body from parsed state is not supported, so body queries return null.
static void PF_cl_particleeffectquery(void)
{
	float efnum = G_FLOAT(OFS_PARM0);
	const char *name = NULL;
	int i;

	G_INT(OFS_RETURN) = 0;
	if ((qcvm->argc > 1 && G_FLOAT(OFS_PARM1)) ||
		!(efnum > -MAX_PARTICLETYPES && efnum < MAX_PARTICLETYPES))
		return;

	i = (int)efnum;
	if (i > 0)
		name = cl.particle_precache[i].name;
	else if (i < 0)
		name = cl.local_particle_precache[-i].name;
	if (name)
		G_INT(OFS_RETURN) = PR_MakeTempString(name);
}

static void PF_cl_trailparticles(void)
{
	int efnum;
	edict_t *ent;
	float *start = G_VECTOR(OFS_PARM2);
	float *end = G_VECTOR(OFS_PARM3);

	if ((unsigned int)G_INT(OFS_PARM1) >= MAX_EDICTS*(unsigned int)qcvm->edict_size)
	{	/*DP gets this wrong, lets try to be compatible*/
		ent = G_EDICT(OFS_PARM0);
		efnum = G_FLOAT(OFS_PARM1);
	}
	else
	{
		efnum = G_FLOAT(OFS_PARM0);
		ent = G_EDICT(OFS_PARM1);
	}

	if (!efnum)	//negative numbers are csqc-precached effects, so only 0 means none
		return;
	efnum = PF_CL_GetParticle(efnum);
	PScript_ParticleTrail(start, end, efnum, host_frametime, -NUM_FOR_EDICT(ent), NULL, NULL/*&ent->trailstate*/);
}
static void PF_cl_pointparticles(void)
{
	int efnum = G_FLOAT(OFS_PARM0);
	float *org = G_VECTOR(OFS_PARM1);
	float *vel = (qcvm->argc < 3)?vec3_origin:G_VECTOR(OFS_PARM2);
	float count = (qcvm->argc < 4)?1:G_FLOAT(OFS_PARM3);	//like fteqw, keep fractional counts (0.5 is half the effect, not none)

	efnum = PF_CL_GetParticle(efnum);
	if (count <= 0)
		return;
	PScript_RunParticleEffectState (org, vel, count, efnum, NULL);
}
#else
#define PF_sv_particleeffectnum PF_void_stub
#define PF_sv_trailparticles PF_void_stub
#define PF_sv_pointparticles PF_void_stub
#define PF_cl_particleeffectnum PF_void_stub
#define PF_cl_trailparticles PF_void_stub
#define PF_cl_pointparticles PF_void_stub
#endif


static void PF_cs_getplayerstat(void)
{
	int player, stat, type, i;
	VectorClear(G_VECTOR(OFS_RETURN));
	if (!PR_IndexFromFloat(G_FLOAT(OFS_PARM0), cl.maxclients, &player) ||
		player != cl.viewentity - 1 || !PR_IndexFromFloat(G_FLOAT(OFS_PARM1), MAX_CL_STATS, &stat) ||
		!PR_IndexFromFloat(G_FLOAT(OFS_PARM2), ev_ext_double + 1, &type))
		return;
	switch (type)
	{
	case ev_string:
		if (cl.statss[stat])
			G_INT(OFS_RETURN) = PR_MakeTempString(cl.statss[stat]);
		break;
	case ev_float:
		G_FLOAT(OFS_RETURN) = cl.statsf[stat];
		break;
	case ev_vector:
		for (i = 0; i < 3 && stat + i < MAX_CL_STATS; i++)
			G_FLOAT(OFS_RETURN+i) = cl.statsf[stat+i];
		break;
	case ev_entity:
		if (!qcvm->nogameaccess && (unsigned int)cl.stats[stat] < cl.ssqc_to_csqc_max)
		{
			edict_t *ed = cl.ssqc_to_csqc[cl.stats[stat]];
			if (ed && !ed->free)
				G_INT(OFS_RETURN) = EDICT_TO_PROG(ed);
		}
		break;
	case ev_field:
	case ev_function:
	case ev_pointer:
	case ev_ext_sint64:
	case ev_ext_uint64:
		G_INT(OFS_RETURN) = cl.stats[stat];
		G_INT(OFS_RETURN+1) = stat + 1 < MAX_CL_STATS ? cl.stats[stat+1] : 0;
		break;
	case ev_ext_double:
	{
		double d = cl.statsf[stat];
		memcpy(G_VECTOR(OFS_RETURN), &d, sizeof(d));
		break;
	}
	case ev_ext_integer:
	case ev_ext_uint32:
		G_INT(OFS_RETURN) = cl.stats[stat];
		break;
	}
}

/*	FTE's STAT_TIME / STAT_MATCHSTARTTIME (ms) for servers that never send
	them (NQ, ProQuake, CRMod), so standard FTE HUD clocks work on QSS-M.
	Computed on demand and never stored in cl.stats: anything there is taken
	as server data by demo recording (CL_Record_f's stat dump) and seek
	snapshots, and a recorded copy would switch synthesis off on playback. */
static qboolean PR_CSQC_SyntheticStat(int stnum, double *out)
{
	char tlbuf[64];
	char *end;
	const char *tl;
	double tlmin, ref_time, remaining, tl_secs;

	if (stnum == STAT_TIME && !cl.stat_time_from_server)
	{
		*out = cl.time * 1000.0;
		return true;
	}
	if (stnum != STAT_MATCHSTARTTIME || cl.stat_matchstarttime_from_server)
		return false;

	*out = 0.0;	// 0 = no match start known
	if (cl.minutes < 0 || cl.minutes >= 254 || cl.seconds < 0 || cl.seconds >= 128 ||
		(!cl.minutes && !cl.seconds) || cl.intermission || cl.match_elapsed_overtime_seen)
		return true;
	tl = Info_GetKey(cl.serverinfo, "timelimit", tlbuf, sizeof(tlbuf));
	if (!tl || !*tl)
		return true;
	tlmin = strtod(tl, &end);
	if (end == tl || *end || tlmin <= 0.0 || tlmin > 1440.0)
		return true;
	ref_time = cl.match_pause_time ? cl.match_pause_time : cl.time;
	remaining = 60.0 * cl.minutes + cl.seconds - (ref_time - cl.last_match_time);
	tl_secs = tlmin * 60.0;
	if (remaining < 0.0 || remaining > tl_secs)
		return true;
	// Matches usually start at map load, so this lands near 0 and jitters;
	// keep a valid start at least 1ms because 0 means "no match".
	*out = q_max((cl.time + remaining - tl_secs) * 1000.0, 1.0);
	return true;
}

//stat index from a qc float; NaN or out of range gives -1 instead of an undefined float to int conversion
static int PF_cl_StatIndex(float f, size_t count)
{
	return (f >= 0 && f < (float)count) ? (int)f : -1;
}
static void PF_cl_getstat_int(void)
{
	int stnum = PF_cl_StatIndex(G_FLOAT(OFS_PARM0), countof(cl.stats));
	double synth;
	if (stnum < 0 || stnum >= countof(cl.stats))
		G_INT(OFS_RETURN) = 0;
	else if (PR_CSQC_SyntheticStat(stnum, &synth))
		G_INT(OFS_RETURN) = (int)synth;
	else
		G_INT(OFS_RETURN) = cl.stats[stnum];
}
static void PF_cl_getstat_float(void)
{
	int stnum = PF_cl_StatIndex(G_FLOAT(OFS_PARM0), countof(cl.stats));
	double synth;
	qboolean synthetic = (stnum >= 0 && stnum < countof(cl.stats)) && PR_CSQC_SyntheticStat(stnum, &synth);
	if (stnum < 0 || stnum >= countof(cl.stats))
		G_FLOAT(OFS_RETURN) = 0;
	else if (qcvm->argc > 1)
	{
		//unsigned and range-checked so every firstbit/bitcount is defined (eg the 23,9 items2 read)
		float ffirst = G_FLOAT(OFS_PARM1);
		float fcount = (qcvm->argc > 2) ? G_FLOAT(OFS_PARM2) : 1;	//like fteqw, bitcount is optional
		if (!(ffirst >= 0 && ffirst < 32) || !(fcount >= 1))
			G_FLOAT(OFS_RETURN) = 0;
		else
		{
			unsigned int firstbit = (unsigned int)ffirst;
			unsigned int bitcount = (fcount > 32 - firstbit) ? 32 - firstbit : (unsigned int)fcount;
			unsigned int bits = (unsigned int)(synthetic ? (int)synth : cl.stats[stnum]) >> firstbit;
			if (bitcount < 32)
				bits &= (1u << bitcount) - 1u;
			G_FLOAT(OFS_RETURN) = bits;
		}
	}
	else
		G_FLOAT(OFS_RETURN) = synthetic ? (float)synth : cl.statsf[stnum];
}
static void PF_cl_getstat_string(void)
{
	int stnum = PF_cl_StatIndex(G_FLOAT(OFS_PARM0), countof(cl.statss));
	if (stnum < 0 || stnum >= countof(cl.statss) || !cl.statss[stnum])
		G_INT(OFS_RETURN) = 0;
	else
	{
		char *result = PR_GetTempString();
		q_strlcpy(result, cl.statss[stnum], STRINGTEMP_LENGTH);
		G_INT(OFS_RETURN) = PR_SetEngineString(result);
	}
}

static struct
{
	char name[MAX_QPATH];
	unsigned int flags;
	qpic_t *pic;
} *qcpics;
static size_t numqcpics;
static size_t maxqcpics;

typedef struct
{
	char name[MAX_QPATH];
	char image[MAX_QPATH];
} csqcshader_t;
// QSS-M has no material renderer. Registered CSQC shaders therefore alias a
// material name to one representative bitmap for the existing 2D draw path.
static csqcshader_t *csqcshaders;
static size_t numcsqcshaders;
static size_t maxcsqcshaders;

typedef struct
{
	char name[MAX_QPATH];
	char image[MAX_QPATH];
} csqcshaderdef_t;
static csqcshaderdef_t *csqcshaderdefs;
static size_t numcsqcshaderdefs;
static size_t maxcsqcshaderdefs;
static qboolean csqcshaderdefs_loaded;

#define MAX_CSQC_FONTS 32
typedef struct
{
	qboolean active;
	char slotname[MAX_QPATH];
	char facename[MAX_QPATH];
	qpic_t *pic;
} csqcfont_t;
static csqcfont_t csqcfonts[MAX_CSQC_FONTS];

static void PR_CSQC_ClearScenePolygons(void);
static void PR_CSQC_ResetPolygons(qboolean freebuffers);

void PR_ReloadPics(qboolean purge)
{
	size_t i;

	numqcpics = 0;

	free(qcpics);
	qcpics = NULL;
	maxqcpics = 0;

	if (purge)
	{
		memset(csqcfonts, 0, sizeof(csqcfonts));

		free(csqcshaders);
		csqcshaders = NULL;
		numcsqcshaders = 0;
		maxcsqcshaders = 0;

		free(csqcshaderdefs);
		csqcshaderdefs = NULL;
		numcsqcshaderdefs = 0;
		maxcsqcshaderdefs = 0;
		csqcshaderdefs_loaded = false;
	}
	else
		for (i = 0; i < countof(csqcfonts); i++)
			csqcfonts[i].pic = NULL;

	PR_CSQC_ResetPolygons(purge);
}
#define PICFLAG_AUTO		0	//value used when no flags known
#define PICFLAG_WAD			(1u<<0)	//name matches that of a wad lump
//#define PICFLAG_TEMP		(1u<<1)
#define PICFLAG_WRAP		(1u<<2)	//make sure npot stuff doesn't break wrapping.
#define PICFLAG_MIPMAP		(1u<<3)	//disable use of scrap...
//#define PICFLAG_DOWNLOAD	(1u<<8)	//request to download it from the gameserver if its not stored locally.
#define PICFLAG_BLOCK		(1u<<9)	//wait until the texture is fully loaded.
#define PICFLAG_NOLOAD		(1u<<31)

static const char *DrawQC_ShaderAlias(const char *name)
{
	size_t i;

	for (i = 0; i < numcsqcshaders; i++)
		if (!q_strcasecmp(name, csqcshaders[i].name))
			return csqcshaders[i].image;
	return name;
}

static void DrawQC_InvalidatePic(const char *picname)
{
	size_t i;

	for (i = 0; i < numqcpics; i++)
		if (!q_strcasecmp(picname, qcpics[i].name))
			qcpics[i].pic = NULL;
}

static qpic_t *DrawQC_CachePic(const char *picname, unsigned int flags)
{	//okay, so this is silly. we've ended up with 3 different cache levels. qcpics, pics, and images.
	size_t i;
	unsigned int texflags;
	unsigned int variant = flags & (PICFLAG_WRAP | PICFLAG_MIPMAP);
	const char *loadname;
	for (i = 0; i < numqcpics; i++)
	{	//binary search? something more sane?
		if (!strcmp(picname, qcpics[i].name) &&
			(qcpics[i].flags & (PICFLAG_WRAP | PICFLAG_MIPMAP)) == variant)
		{
			if (qcpics[i].pic)
				return qcpics[i].pic;
			break;	//known to us, but the load failed. retry it - the file may have appeared since.
		}
	}

	if (strlen(picname) >= MAX_QPATH)
		return NULL;	//too long. get lost.

	if (flags & PICFLAG_NOLOAD)
		return NULL;	//its a query, not actually needed.

	loadname = DrawQC_ShaderAlias(picname);

	if (i+1 > maxqcpics)
	{
		size_t newmax = i + 32;
		void *newpics = realloc(qcpics, newmax * sizeof(*qcpics));
		if (!newpics)
			return NULL;	//out of memory. leave the existing table intact.
		qcpics = newpics;
		maxqcpics = newmax;
	}

	strcpy(qcpics[i].name, picname);
	qcpics[i].flags = flags;
	qcpics[i].pic = NULL;

	texflags = TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP;
	if (flags & PICFLAG_WRAP)
		texflags &= ~TEXPREF_PAD;	//don't allow padding if its going to need to wrap (even if we don't enable clamp-to-edge normally). I just hope we have npot support.
	if (flags & PICFLAG_MIPMAP)
		texflags |= TEXPREF_MIPMAP;

	//try to load it from a wad if applicable.
	//the extra gfx/ crap is because DP insists on it for wad images. and its a nightmare to get things working in all engines if we don't accept that quirk too.
	if (flags & PICFLAG_WAD)
	{	//the qc explicitly asked for a wad lump, so a miss keeps returning the missing-image diagnostic, as it always has.
		//note this caches pic_nul rather than NULL, so unlike every other failure here it is not retried: a later
		//request for the same name without PICFLAG_WAD keeps getting the checkerboard until PR_ReloadPics. that is the
		//price of not changing what an explicit wad miss draws for mods that already rely on it.
		const char *lumpname = picname + (strncmp(picname, "gfx/", 4)?0:4);
		lumpinfo_t *info;
		if ((flags & PICFLAG_BLOCK) && !W_GetLumpName(lumpname, &info))
			qcpics[i].pic = pic_nul;	//a test query (PRECACHE_PIC_TEST) probing for a lump: same answer, no console warning
		else
			qcpics[i].pic = Draw_PicFromWad2(lumpname, texflags);
	}
	else if (!strncmp(picname, "gfx/", 4) && !strchr(picname+4, '.'))
	{	//extensionless gfx/ name, so a real wad lump wins and supplies the logical size. if there is no such lump we
		//must fall through to the external loader - Draw_PicFromWad2 reports a miss as the non-NULL pic_nul, which
		//would otherwise swallow the fallback below and hand the qc an 8x8 checkerboard instead of gfx/<name>.tga.
		lumpinfo_t *info;
		if (W_GetLumpName(picname+4, &info))	//quiet probe, so a standalone image doesn't log a bogus wad warning
			qcpics[i].pic = Draw_PicFromWad2(picname+4, texflags);
		if (qcpics[i].pic == pic_nul)
			qcpics[i].pic = NULL;
	}

	//okay, not a wad pic, try and load a lmp/tga/etc
	if (!qcpics[i].pic && !(flags & PICFLAG_WAD))
		qcpics[i].pic = Draw_TryCachePic(loadname, texflags);

	if (i == numqcpics)
		numqcpics++;

	return qcpics[i].pic;
}
static qboolean DrawQC_PicValid(const qpic_t *pic)
{	//drawing a missing image may legitimately show a diagnostic, but the cache-query builtins must not
	//claim that diagnostic is a resource that actually loaded.
	return pic && pic != pic_nul && pic->width > 0 && pic->height > 0;
}

enum
{
	RESTYPE_MODEL, RESTYPE_SOUND, RESTYPE_PARTICLE, RESTYPE_PIC, RESTYPE_SKIN, RESTYPE_TEXTURE
};
enum
{
	RESSTATE_UNSUPPORTED = -1, RESSTATE_NOTKNOWN, RESSTATE_NOTLOADED,
	RESSTATE_LOADING, RESSTATE_FAILED, RESSTATE_LOADED
};

static void PF_cs_resourcestatus(void)
{
	float type = G_FLOAT(OFS_PARM0);
	qboolean load = G_FLOAT(OFS_PARM1) != 0;
	const char *name = G_STRING(OFS_PARM2);

	G_FLOAT(OFS_RETURN) = RESSTATE_NOTKNOWN;
	if (!*name || strlen(name) >= MAX_QPATH)
		return;

	if (type == RESTYPE_MODEL)
	{
		int index = CL_ModelIndexForName(name, true);
		qmodel_t *mod = PR_GetVMModel(index);
		if (!index)
			return;
		if (mod && !mod->needload)
			G_FLOAT(OFS_RETURN) = RESSTATE_LOADED;
		else if (load)
			G_FLOAT(OFS_RETURN) = Mod_TryForName(name) ? RESSTATE_LOADED : RESSTATE_FAILED;
		else
			G_FLOAT(OFS_RETURN) = RESSTATE_NOTLOADED;
	}
	else if (type == RESTYPE_SOUND)
	{
		sfx_t *sfx = S_FindCachedSound(name);
		if (load && !sfx)
			sfx = S_PrecacheOptionalSound(name);
		if (sfx)
			G_FLOAT(OFS_RETURN) = (load ? S_LoadSound(sfx) != NULL : sfx->cache.data != NULL) ?
				RESSTATE_LOADED : load ? RESSTATE_FAILED : RESSTATE_NOTLOADED;
	}
	else if (type == RESTYPE_PIC)
	{
		size_t i;
		if (load)
		{
			G_FLOAT(OFS_RETURN) = DrawQC_PicValid(DrawQC_CachePic(name, PICFLAG_BLOCK)) ?
				RESSTATE_LOADED : RESSTATE_FAILED;
			return;
		}
		for (i = 0; i < numqcpics; i++)
			if (!strcmp(qcpics[i].name, name))
			{
				G_FLOAT(OFS_RETURN) = DrawQC_PicValid(qcpics[i].pic) ? RESSTATE_LOADED : RESSTATE_NOTLOADED;
				break;
			}
	}
	else if (type == RESTYPE_TEXTURE)
	{
		if (TexMgr_FindTexture(NULL, name))
			G_FLOAT(OFS_RETURN) = RESSTATE_LOADED;
	}
	else
		G_FLOAT(OFS_RETURN) = RESSTATE_UNSUPPORTED;
}

static qboolean DrawQC_ShaderImageTokenValid(const char *name)
{
	return name[0] && name[0] != '$' && strcmp(name, "-") &&
		strcmp(name, "{") && strcmp(name, "}") &&
		q_strcasecmp(name, "none") && strlen(name) < MAX_QPATH;
}

static const char *DrawQC_ParseShaderImageDirective(const char *data, int directive,
	char *image, size_t imagesize)
{
	const char *tokenstart;

	// animMap has a frequency before its first image; the other directives do not.
	if (directive == 2)
	{
		tokenstart = data;
		data = COM_Parse(data);
		if (!data)
			return NULL;
		if (!strcmp(com_token, "{") || !strcmp(com_token, "}"))
			return tokenstart;
	}
	tokenstart = data;
	data = COM_Parse(data);
	if (!data)
		return NULL;
	if (!strcmp(com_token, "{") || !strcmp(com_token, "}"))
		return tokenstart;
	if (DrawQC_ShaderImageTokenValid(com_token))
		q_strlcpy(image, com_token, imagesize);
	return data;
}

static void DrawQC_ShaderImageFromBody(const char *data, char *image, size_t imagesize)
{
	int directive;

	image[0] = '\0';
	while (!image[0] && (data = COM_Parse(data)) != NULL)
	{
		if (!q_strcasecmp(com_token, "map") || !q_strcasecmp(com_token, "clampmap") ||
			!q_strcasecmp(com_token, "diffusemap") || !q_strcasecmp(com_token, "qer_editorimage"))
			directive = 1;
		else if (!q_strcasecmp(com_token, "animmap"))
			directive = 2;
		else
			continue;

		data = DrawQC_ParseShaderImageDirective(data, directive, image, imagesize);
		if (!data)
			break;
	}
}

static qboolean DrawQC_AddShaderDef(const char *name, const char *image)
{
	csqcshaderdef_t *newdefs;
	size_t i;

	if (!name[0] || !image[0] || strlen(name) >= MAX_QPATH)
		return false;
	for (i = 0; i < numcsqcshaderdefs; i++)
		if (!q_strcasecmp(name, csqcshaderdefs[i].name))
			return true;	//higher-priority search paths were enumerated first

	if (numcsqcshaderdefs == maxcsqcshaderdefs)
	{
		size_t newmax = maxcsqcshaderdefs + 128;
		newdefs = realloc(csqcshaderdefs, newmax * sizeof(*newdefs));
		if (!newdefs)
			return false;
		csqcshaderdefs = newdefs;
		maxcsqcshaderdefs = newmax;
	}

	q_strlcpy(csqcshaderdefs[numcsqcshaderdefs].name, name,
		sizeof(csqcshaderdefs[numcsqcshaderdefs].name));
	q_strlcpy(csqcshaderdefs[numcsqcshaderdefs].image, image,
		sizeof(csqcshaderdefs[numcsqcshaderdefs].image));
	numcsqcshaderdefs++;
	return true;
}

static qboolean DrawQC_LoadShaderFile(void *ctx, const char *fname, time_t mtime,
	size_t fsize, searchpath_t *spath)
{
	char shadername[MAX_QPATH];
	char image[MAX_QPATH];
	char *file;
	const char *data;
	int depth;
	int directive;

	(void)ctx;
	(void)mtime;
	(void)fsize;
	(void)spath;

	file = (char *)COM_LoadMallocFile(fname, NULL);
	if (!file)
		return true;

	data = file;
	while ((data = COM_Parse(data)) != NULL)
	{
		if (!strcmp(com_token, "{") || !strcmp(com_token, "}"))
			continue;
		if (strlen(com_token) >= sizeof(shadername))
			shadername[0] = '\0';
		else
			q_strlcpy(shadername, com_token, sizeof(shadername));

		data = COM_Parse(data);
		if (!data)
			break;
		if (strcmp(com_token, "{"))
			continue;

		depth = 1;
		image[0] = '\0';
		while (depth && (data = COM_Parse(data)) != NULL)
		{
			if (!strcmp(com_token, "{"))
			{
				depth++;
				continue;
			}
			if (!strcmp(com_token, "}"))
			{
				depth--;
				continue;
			}
			if (image[0])
				continue;

			if (!q_strcasecmp(com_token, "map") || !q_strcasecmp(com_token, "clampmap") ||
				!q_strcasecmp(com_token, "diffusemap") || !q_strcasecmp(com_token, "qer_editorimage"))
				directive = 1;
			else if (!q_strcasecmp(com_token, "animmap"))
				directive = 2;
			else
				continue;

			data = DrawQC_ParseShaderImageDirective(data, directive, image, sizeof(image));
			if (!data)
				break;
		}

		DrawQC_AddShaderDef(shadername, image);
	}

	free(file);
	return true;
}

static void DrawQC_LoadShaderDefs(void)
{
	if (csqcshaderdefs_loaded)
		return;
	csqcshaderdefs_loaded = true;
	COM_ListAllFiles(NULL, "scripts/*.shader", DrawQC_LoadShaderFile, 0, NULL);
}

static const char *DrawQC_FindShaderImage(const char *name)
{
	size_t i;

	DrawQC_LoadShaderDefs();
	for (i = 0; i < numcsqcshaderdefs; i++)
		if (!q_strcasecmp(name, csqcshaderdefs[i].name))
			return csqcshaderdefs[i].image;
	return NULL;
}

static void PF_cl_shaderforname(void)
{
	const char *name = G_STRING(OFS_PARM0);
	const char *defaultbody = PF_VarString(1);
	const char *image;
	char defaultimage[MAX_QPATH];
	csqcshader_t *newshaders;
	size_t i;

	G_FLOAT(OFS_RETURN) = 0;
	if (!name[0] || strlen(name) >= MAX_QPATH)
		return;

	for (i = 0; i < numcsqcshaders; i++)
		if (!q_strcasecmp(name, csqcshaders[i].name))
		{
			G_FLOAT(OFS_RETURN) = i + 1;
			return;
		}

	image = DrawQC_FindShaderImage(name);
	if (!image && defaultbody[0])
	{
		DrawQC_ShaderImageFromBody(defaultbody, defaultimage, sizeof(defaultimage));
		if (defaultimage[0])
			image = defaultimage;
	}
	if (!image)
		image = name;	//FTE's skin-shader fallback: treat the name as a plain image

	if (numcsqcshaders == maxcsqcshaders)
	{
		size_t newmax = maxcsqcshaders + 64;
		newshaders = realloc(csqcshaders, newmax * sizeof(*newshaders));
		if (!newshaders)
			return;
		csqcshaders = newshaders;
		maxcsqcshaders = newmax;
	}

	q_strlcpy(csqcshaders[numcsqcshaders].name, name,
		sizeof(csqcshaders[numcsqcshaders].name));
	q_strlcpy(csqcshaders[numcsqcshaders].image, image,
		sizeof(csqcshaders[numcsqcshaders].image));
	numcsqcshaders++;

	// A plain-image lookup may have happened before the shader was registered.
	// Invalidate that request-name entry so the new alias wins immediately.
	DrawQC_InvalidatePic(name);

	// Warm the same alias that subsequent supported 2D drawing will use.
	Con_DPrintf("shaderforname: %s -> %s\n", name, image);
	DrawQC_CachePic(name, PICFLAG_BLOCK);
	G_FLOAT(OFS_RETURN) = numcsqcshaders;
}

static qpic_t *DrawQC_FontPic(csqcfont_t *font)
{
	if (!font || !font->active)
		return NULL;
	if (!font->pic)
		font->pic = DrawQC_CachePic(font->facename, PICFLAG_BLOCK);
	if (!DrawQC_PicValid(font->pic))
	{
		font->pic = NULL;
		return NULL;
	}
	return font->pic;
}

static void PF_cl_findfont(void)
{
	const char *name = G_STRING(OFS_PARM0);
	int face = -1;
	int i;

	if (*name)
	{
		for (i = 0; i < countof(csqcfonts); i++)
		{
			if (!csqcfonts[i].active)
				continue;
			if (!q_strcasecmp(csqcfonts[i].slotname, name))
			{
				G_FLOAT(OFS_RETURN) = i;
				return;
			}
			if (face < 0 && !q_strcasecmp(csqcfonts[i].facename, name))
				face = i;
		}
	}
	G_FLOAT(OFS_RETURN) = face < 0 ? 0 : face;
}

static void PF_cl_loadfont(void)
{
	const char *slotname = G_STRING(OFS_PARM0);
	const char *facename = G_STRING(OFS_PARM1);
	float slotvalue = (qcvm->argc > 3) ? G_FLOAT(OFS_PARM3) : -1;
	int slot;
	qpic_t *pic;
	int i;

	G_FLOAT(OFS_RETURN) = 0;

	// Bitmap atlases are sufficient here: CSQC draw calls specify the output
	// glyph size, so the size and fixup arguments do not need font rasterization.
	if (!*facename || strlen(facename) >= MAX_QPATH || strlen(slotname) >= MAX_QPATH || !isfinite(slotvalue))
		return;
	if (slotvalue < 0)
		slot = -1;
	else if (slotvalue >= countof(csqcfonts))
		return;
	else
		slot = (int)slotvalue;

	if (slot < 0)
	{
		for (i = 1; i < countof(csqcfonts); i++)
		{
			if (csqcfonts[i].active &&
				((*slotname && !q_strcasecmp(csqcfonts[i].slotname, slotname)) ||
				 (!*slotname && !q_strcasecmp(csqcfonts[i].facename, facename))))
			{
				slot = i;
				break;
			}
		}
		if (slot < 0)
			for (i = 1; i < countof(csqcfonts); i++)
				if (!csqcfonts[i].active)
				{
					slot = i;
					break;
				}
	}

	if (slot < 0 || slot >= countof(csqcfonts))
		return;

	pic = DrawQC_CachePic(facename, PICFLAG_BLOCK);
	if (!DrawQC_PicValid(pic))
	{
		Con_DWarning("loadfont: couldn't load bitmap font %s\n", facename);
		return;
	}

	csqcfonts[slot].active = true;
	q_strlcpy(csqcfonts[slot].slotname, slotname, sizeof(csqcfonts[slot].slotname));
	q_strlcpy(csqcfonts[slot].facename, facename, sizeof(csqcfonts[slot].facename));
	csqcfonts[slot].pic = pic;
	G_FLOAT(OFS_RETURN) = slot;
}

static void DrawQC_BindFont(float *sl, float *tl, float *sh, float *th)
{
	extern gltexture_t *char_texture;
	float fontvalue = (qcvm == &cl.qcvm && qcvm->extglobals.drawfont) ? *qcvm->extglobals.drawfont : 0;
	int fontnum = (isfinite(fontvalue) && fontvalue >= 0 && fontvalue < countof(csqcfonts)) ? (int)fontvalue : -1;
	qpic_t *pic = NULL;

	if (fontnum >= 0)
		pic = DrawQC_FontPic(&csqcfonts[fontnum]);

	if (pic && Draw_BindPicTexture(pic, sl, tl, sh, th))
		return;

	GL_Bind(char_texture);
	*sl = *tl = 0;
	*sh = *th = 1;
}

static void DrawQC_CharacterQuad (float x, float y, int num, float w, float h,
	float sl, float tl, float sh, float th)
{
	float cellwidth = (sh - sl) * 0.0625;
	float cellheight = (th - tl) * 0.0625;
	float frow = tl + (num >> 4) * cellheight;
	float fcol = sl + (num & 15) * cellwidth;
	float epsilon_u = cellwidth * 0.0016;
	float epsilon_v = cellheight * 0.0016;

	glTexCoord2f (fcol, frow);
	glVertex2f (x, y);
	glTexCoord2f (fcol + cellwidth - epsilon_u, frow);
	glVertex2f (x+w, y);
	glTexCoord2f (fcol + cellwidth - epsilon_u, frow + cellheight - epsilon_v);
	glVertex2f (x+w, y+h);
	glTexCoord2f (fcol, frow + cellheight - epsilon_v);
	glVertex2f (x, y+h);
}
static qboolean DrawQC_BeginBlend(float flags)
{
	qboolean additive = flags >= -2147483648.0f && flags < 2147483648.0f && (((int)flags & 3) == 1);
	if (additive)
		glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	return additive;
}

static void DrawQC_EndBlend(qboolean additive)
{
	if (additive)
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

static void DrawQC_FontSize(const float *size, vec3_t scaled)
{
	const float *scale = qcvm->extglobals.drawfontscale;
	if (!scale || (!scale[0] && !scale[1]))
		scale = qcvm->extglobals.rawfontscale;
	VectorCopy(size, scaled);
	if (scale && (scale[0] || scale[1]) && isfinite(scale[0]) && isfinite(scale[1]))
	{
		scaled[0] *= scale[0];
		scaled[1] *= scale[1];
	}
}

static void PF_cl_drawcharacter(void)
{
	G_FLOAT(OFS_RETURN) = 0;	//declared float; set it before any early out

	float *pos	= G_VECTOR(OFS_PARM0);
	int charcode= (int)G_FLOAT (OFS_PARM1) & 0xff;
	vec3_t size;
	float *rgb	= G_VECTOR(OFS_PARM3);
	float alpha	= G_FLOAT (OFS_PARM4);
	float sl, tl, sh, th;
	qboolean additive;

	if (charcode == 32)
		return; //don't waste time on spaces

	DrawQC_FontSize(G_VECTOR(OFS_PARM2), size);
	additive = DrawQC_BeginBlend(qcvm->argc > 5 ? G_FLOAT(OFS_PARM5) : 0);
	DrawQC_BindFont(&sl, &tl, &sh, &th);
	glColor4f (rgb[0], rgb[1], rgb[2], alpha);
	glBegin (GL_QUADS);
	DrawQC_CharacterQuad (pos[0], pos[1], charcode, size[0], size[1], sl, tl, sh, th);
	glEnd ();
	DrawQC_EndBlend(additive);
}

static void PF_cl_drawrawstring(void)
{
	G_FLOAT(OFS_RETURN) = 0;	//declared float; set it before any early out

	float *pos	= G_VECTOR(OFS_PARM0);
	const char *text = G_STRING (OFS_PARM1);
	vec3_t size;
	float *rgb	= G_VECTOR(OFS_PARM3);
	float alpha	= G_FLOAT (OFS_PARM4);
	float sl, tl, sh, th;
	qboolean additive;

	float x = pos[0];
	int c;

	if (!*text)
		return; //don't waste time on spaces

	DrawQC_FontSize(G_VECTOR(OFS_PARM2), size);
	additive = DrawQC_BeginBlend(qcvm->argc > 5 ? G_FLOAT(OFS_PARM5) : 0);
	DrawQC_BindFont(&sl, &tl, &sh, &th);
	glColor4f (rgb[0], rgb[1], rgb[2], alpha);
	glBegin (GL_QUADS);
	while ((c = *text++))
	{
		DrawQC_CharacterQuad (x, pos[1], c, size[0], size[1], sl, tl, sh, th);
		x += size[0];
	}
	glEnd ();
	DrawQC_EndBlend(additive);
}
static void PF_cl_drawstring(void)
{
	G_FLOAT(OFS_RETURN) = 0;	//declared float; set it before any early out

	float *pos	= G_VECTOR(OFS_PARM0);
	const char *text = G_STRING (OFS_PARM1);
	vec3_t size;
	float *rgb	= G_VECTOR(OFS_PARM3);
	float alpha	= G_FLOAT (OFS_PARM4);
	float sl, tl, sh, th;
	qboolean additive;

	float x = pos[0];
	struct markup_s mu;
	int c;

	if (!*text)
		return; //don't waste time on spaces

	PR_Markup_Begin(&mu, text, rgb, alpha);

	DrawQC_FontSize(G_VECTOR(OFS_PARM2), size);
	additive = DrawQC_BeginBlend(qcvm->argc > 5 ? G_FLOAT(OFS_PARM5) : 0);
	DrawQC_BindFont(&sl, &tl, &sh, &th);
	glBegin (GL_QUADS);
	while ((c = PR_Markup_Parse(&mu)))
	{
		glColor4fv (mu.colour);
		DrawQC_CharacterQuad (x, pos[1], c, size[0], size[1], sl, tl, sh, th);
		x += size[0];
	}
	glEnd ();
	DrawQC_EndBlend(additive);
}
static void PF_cl_stringwidth(void)
{
	static const float defaultfontsize[] = {8,8,0};
	const char *text = G_STRING (OFS_PARM0);
	qboolean usecolours = G_FLOAT(OFS_PARM1);
	const float *fontsize = (qcvm->argc>2)?G_VECTOR (OFS_PARM2):defaultfontsize;
	struct markup_s mu;
	int r = 0;
	vec3_t size;

	if (!usecolours)
		r = strlen(text);
	else
	{
		PR_Markup_Begin(&mu, text, vec3_origin, 1);
		while (PR_Markup_Parse(&mu))
		{
			r += 1;
		}
	}

	//primitive and lame, but hey.
	DrawQC_FontSize(fontsize, size);
	G_FLOAT(OFS_RETURN) = size[0] * r;
}

// drawtextfield, after FTE's R_DrawTextField/SCR_DrawCenterString: word-wraps
// markup text into a box, aligns it, and returns the total line count (FTE's
// menusys sizes widgets from it). Like FTE, only lines starting at or past the
// box bottom are skipped, so a zero-height box still draws unless top-aligned.
#define TEXTFIELD_LALIGN		(1u<<0)
#define TEXTFIELD_TALIGN		(1u<<1)
#define TEXTFIELD_RALIGN		(1u<<2)
#define TEXTFIELD_BALIGN		(1u<<3)
#define TEXTFIELD_BACKGROUND	(1u<<4)	//hexen2-style plaque
#define TEXTFIELD_NOWRAP		(1u<<5)
#define TEXTFIELD_OBITUARY		(1u<<16)	//65% down instead of 35%
#define TEXTFIELD_MAXCHARS		16384
#define TEXTFIELD_MAXLINES		512
static void PF_cl_drawtextfield(void)
{
	static const float defaultsize[3] = {8, 8, 0};
	static const vec3_t white = {1, 1, 1};
	enum {TF_GLYPH, TF_SPACE, TF_BREAK, TF_NEWLINE};
	static unsigned short glyph[TEXTFIELD_MAXCHARS];
	static unsigned char glyphclass[TEXTFIELD_MAXCHARS];
	static float glyphcolour[TEXTFIELD_MAXCHARS][4];
	static int linestart[TEXTFIELD_MAXLINES], lineend[TEXTFIELD_MAXLINES];

	const float *pos = G_VECTOR(OFS_PARM0);
	const float *fieldsize = G_VECTOR(OFS_PARM1);
	float flagvalue = G_FLOAT(OFS_PARM2);
	const char *text = G_STRING(OFS_PARM3);
	unsigned int flags;
	float left, top, right, bottom, cw, ch, maxw, x, y;
	float sl, tl, sh, th;
	int count = 0, numlines = 0, start, l, i, c;
	struct markup_s mu;
	vec3_t size;

	G_FLOAT(OFS_RETURN) = 0;	//declared float; set it before any early out

	if (!isfinite(pos[0]) || !isfinite(pos[1]) || !isfinite(fieldsize[0]) || !isfinite(fieldsize[1]))
		return;
	flags = (isfinite(flagvalue) && flagvalue >= 0 && flagvalue < 4294967296.0) ? (unsigned int)flagvalue : 0;

	DrawQC_FontSize(defaultsize, size);
	cw = size[0];
	ch = size[1];
	if (!(cw > 0) || !(ch > 0) || !isfinite(cw) || !isfinite(ch))
		return;

	left = pos[0];
	top = pos[1];
	right = pos[0] + fieldsize[0];
	bottom = pos[1] + fieldsize[1];

	if (flags & TEXTFIELD_BACKGROUND)
	{	//like fte: at most 320 wide, centred, with 16 units of padding each side
		if (right - left > 320)
		{
			float mid = (left + right) * 0.5f;
			left = mid - 160;
			right = mid + 160;
		}
		if (right - left < 32)
			return;
		left += 16;
		right -= 16;
	}

	PR_Markup_Begin(&mu, text, (float *)white, 1);
	while (count < TEXTFIELD_MAXCHARS && (c = PR_Markup_Parse(&mu)))
	{
		//classify from the source byte, like fte's COM_ParseFunString: masking
		//(\1, ^m) is a flag there, so masked newlines/spaces keep working, 0xa0
		//is a masked space, and quake's 0x01-0x1f glyphs are never break points.
		//PR_Markup_Parse leaves txt just past a plain char's byte.
		unsigned char raw = mu.txt[-1];
		glyph[count] = c;
		if (raw == '\n' || raw == '\v')
			glyphclass[count] = TF_NEWLINE;
		else if (raw == ' ' || raw == 0xa0 || c == ' ')
			glyphclass[count] = TF_SPACE;
		else if (raw == '\t' || raw == '\r')
			glyphclass[count] = TF_BREAK;
		else
			glyphclass[count] = TF_GLYPH;
		memcpy(glyphcolour[count], mu.colour, sizeof(glyphcolour[count]));
		count++;
	}

	//same breaking rules as fte's Font_LineBreaks, with monospace glyphs
	maxw = (flags & TEXTFIELD_NOWRAP) ? FLT_MAX : right - left;
	start = 0;
	while (start < count)
	{
		float px = 0;
		for (l = start; px <= maxw; l++)
		{
			if (l >= count || glyphclass[l] == TF_NEWLINE)
				break;
			px += cw;
		}
		if (px > maxw)
		{	//overflowed: back up to the last space, or hard-break a long word
			int bt = l;
			while (l > start && glyphclass[l-1] == TF_GLYPH)
				l--;
			if (l > start)
				l--;
			if (l == start && bt > start)
				l = bt - 1;
			if (l == start)
				l = start + 1;	//field narrower than a glyph; fte would emit empty lines until the cap
		}

		linestart[numlines] = start;
		lineend[numlines] = l;
		if (++numlines == TEXTFIELD_MAXLINES)
			break;

		while (l < count && glyphclass[l] == TF_SPACE)
			l++;
		start = l;
		if (start < count && glyphclass[start] == TF_NEWLINE)
			start++;
	}

	if (flags & TEXTFIELD_TALIGN)
		y = top;
	else if (flags & TEXTFIELD_BALIGN)
		y = bottom - ch*numlines;
	else if (flags & TEXTFIELD_OBITUARY)
		y = (bottom - top - ch*numlines) * 0.65f + top;
	else if (numlines <= 5)
		y = (bottom - top - ch*numlines) * 0.35f + top;	//short messages sit above the crosshair
	else
		y = (bottom - top - ch*numlines) * 0.5f + top;

	if ((flags & TEXTFIELD_BACKGROUND) && numlines)
	{	//approximation of fte's Draw_ApproxTextBox
		glDisable (GL_TEXTURE_2D);
		glColor4f (0, 0, 0, 0.5f);
		glBegin (GL_QUADS);
		glVertex2f (left - 8, y - 8);
		glVertex2f (right + 8, y - 8);
		glVertex2f (right + 8, y + ch*numlines + 8);
		glVertex2f (left - 8, y + ch*numlines + 8);
		glEnd ();
		glEnable (GL_TEXTURE_2D);
	}

	DrawQC_BindFont(&sl, &tl, &sh, &th);
	glBegin (GL_QUADS);
	for (i = 0; i < numlines; i++, y += ch)
	{
		float linewidth = (lineend[i] - linestart[i]) * cw;
		if (y >= bottom)
			break;
		if (flags & TEXTFIELD_RALIGN)
			x = right - linewidth;
		else if (flags & TEXTFIELD_LALIGN)
			x = left;
		else
			x = left + (right - left - linewidth) * 0.5f;
		for (l = linestart[i]; l < lineend[i]; l++, x += cw)
		{
			if (glyphclass[l] == TF_SPACE)
				continue;
			glColor4fv (glyphcolour[l]);
			DrawQC_CharacterQuad (x, y, glyph[l] & 0xff, cw, ch, sl, tl, sh, th);
		}
	}
	glEnd ();
	glColor4f (1, 1, 1, 1);

	G_FLOAT(OFS_RETURN) = numlines;
}


static void PF_cl_drawsetclip(void)
{
	float s = PR_GetVMScale();

	float x = G_FLOAT(OFS_PARM0)*s;
	float y = G_FLOAT(OFS_PARM1)*s;
	float w = G_FLOAT(OFS_PARM2)*s;
	float h = G_FLOAT(OFS_PARM3)*s;

	r_csqc_scissor_box[0] = (GLint)x;
	r_csqc_scissor_box[1] = (GLint)(glheight-(y+h));
	r_csqc_scissor_box[2] = (GLint)w;
	r_csqc_scissor_box[3] = (GLint)h;
	r_csqc_scissor_active = true;
	glScissor(r_csqc_scissor_box[0], r_csqc_scissor_box[1], r_csqc_scissor_box[2], r_csqc_scissor_box[3]);
	glEnable(GL_SCISSOR_TEST);
}
static void PF_cl_drawresetclip(void)
{
	r_csqc_scissor_active = false;
	glDisable(GL_SCISSOR_TEST);
}

static void PF_cl_precachepic(void)
{
	const char *name	= G_STRING(OFS_PARM0);
	unsigned int flags	= (qcvm->argc > 1)?(unsigned int)G_FLOAT(OFS_PARM1):PICFLAG_AUTO;

	qpic_t *pic			= DrawQC_CachePic(name, flags);

	G_INT(OFS_RETURN) = G_INT(OFS_PARM0);	//return input string, for convienience

	if ((flags & PICFLAG_BLOCK) && !DrawQC_PicValid(pic))
		G_INT(OFS_RETURN) = 0;	//caller asked us to block, so it wants a real answer
}
static void PF_cs_freepic(void)
{
	// The renderer owns the backing picture, which may also be used by a HUD or font.
	const char *name = G_STRING(OFS_PARM0);
	size_t i;
	for (i = 0; i < numqcpics; )
	{
		if (!strcmp(name, qcpics[i].name))
			qcpics[i] = qcpics[--numqcpics];
		else
			i++;
	}
}

static void PF_cl_iscachedpic(void)
{
	const char *name	= G_STRING(OFS_PARM0);
	if (DrawQC_PicValid(DrawQC_CachePic(name, PICFLAG_NOLOAD)))
		G_FLOAT(OFS_RETURN) = true;
	else
		G_FLOAT(OFS_RETURN) = false;
}

static void PF_cl_drawpic(void)
{
	float *pos	= G_VECTOR(OFS_PARM0);
	qpic_t *pic	= DrawQC_CachePic(G_STRING(OFS_PARM1), PICFLAG_AUTO);
	float *size	= G_VECTOR(OFS_PARM2);
	float *rgb	= G_VECTOR(OFS_PARM3);
	float alpha	= G_FLOAT (OFS_PARM4);
	qboolean additive;

	if (pic)
	{
		additive = DrawQC_BeginBlend(qcvm->argc > 5 ? G_FLOAT(OFS_PARM5) : 0);
		glColor4f (rgb[0], rgb[1], rgb[2], alpha);
		Draw_SubPic (pos[0], pos[1], size[0], size[1], pic, 0, 0, 1, 1);
		DrawQC_EndBlend(additive);
	}
}

static void DrawQC_RotPic(const float *pivot, const float *mins, const float *maxs,
	qpic_t *pic, const float *texmins, const float *texsize, const float *rgb,
	float alpha, float angle, float flags)
{
	float radians = angle * M_PI_DIV_180;
	float saxis[2] = {cos(radians), sin(radians)};
	float taxis[2] = {-saxis[1], saxis[0]};
	float offsets[4][2] = {
		{mins[0], mins[1]},
		{maxs[0], mins[1]},
		{maxs[0], maxs[1]},
		{mins[0], maxs[1]}
	};
	float texcoords[4][2] = {
		{texmins[0], texmins[1]},
		{texmins[0] + texsize[0], texmins[1]},
		{texmins[0] + texsize[0], texmins[1] + texsize[1]},
		{texmins[0], texmins[1] + texsize[1]}
	};
	polygonvert_t verts[4];
	unsigned int i;
	qboolean additive;

	if (!pic)
		return;

	for (i = 0; i < countof(verts); i++)
	{
		verts[i].xy[0] = pivot[0] + offsets[i][0] * saxis[0] + offsets[i][1] * taxis[0];
		verts[i].xy[1] = pivot[1] + offsets[i][0] * saxis[1] + offsets[i][1] * taxis[1];
		verts[i].st[0] = texcoords[i][0];
		verts[i].st[1] = texcoords[i][1];
		verts[i].rgba[0] = rgb[0];
		verts[i].rgba[1] = rgb[1];
		verts[i].rgba[2] = rgb[2];
		verts[i].rgba[3] = alpha;
	}

	additive = DrawQC_BeginBlend(flags);
	Draw_PicPolygon(pic, countof(verts), verts);
	DrawQC_EndBlend(additive);
}

static void PF_cl_drawrotpic(void)
{
	static const float texmins[2] = {0, 0};
	static const float texsize[2] = {1, 1};

	DrawQC_RotPic(G_VECTOR(OFS_PARM0), G_VECTOR(OFS_PARM1), G_VECTOR(OFS_PARM2),
		DrawQC_CachePic(G_STRING(OFS_PARM3), PICFLAG_AUTO), texmins, texsize,
		G_VECTOR(OFS_PARM4), G_FLOAT(OFS_PARM5), G_FLOAT(OFS_PARM6), 0);
	G_FLOAT(OFS_RETURN) = 1;
}

// DarkPlaces treats a positive angle as counterclockwise on screen.
static void PF_cl_drawrotpic_dp(void)
{
	static const float texmins[2] = {0, 0};
	static const float texsize[2] = {1, 1};
	const float *size = G_VECTOR(OFS_PARM2), *org = G_VECTOR(OFS_PARM3);
	qpic_t *pic = DrawQC_CachePic(G_STRING(OFS_PARM1), PICFLAG_AUTO);
	vec3_t mins, maxs;

	G_FLOAT(OFS_RETURN) = 0;
	if (!pic)
		return;

	VectorScale(org, -1, mins);
	VectorSet(maxs, mins[0] + (size[0] ? size[0] : pic->width),
		mins[1] + (size[1] ? size[1] : pic->height), 0);
	DrawQC_RotPic(G_VECTOR(OFS_PARM0), mins, maxs, pic, texmins, texsize,
		G_VECTOR(OFS_PARM5), G_FLOAT(OFS_PARM6), -G_FLOAT(OFS_PARM4), qcvm->argc > 7 ? G_FLOAT(OFS_PARM7) : 0);
	G_FLOAT(OFS_RETURN) = 1;
}

static void PF_cl_drawrotsubpic(void)
{
	float *alphaandangles = G_VECTOR(OFS_PARM7);

	DrawQC_RotPic(G_VECTOR(OFS_PARM0), G_VECTOR(OFS_PARM1), G_VECTOR(OFS_PARM2),
		DrawQC_CachePic(G_STRING(OFS_PARM3), PICFLAG_AUTO), G_VECTOR(OFS_PARM4),
		G_VECTOR(OFS_PARM5), G_VECTOR(OFS_PARM6), alphaandangles[0], alphaandangles[1], alphaandangles[2]);
	G_FLOAT(OFS_RETURN) = 1;
}

static void PF_cl_getimagesize(void)
{
	qpic_t *pic	= DrawQC_CachePic(G_STRING(OFS_PARM0), PICFLAG_AUTO);
	if (DrawQC_PicValid(pic))
		G_VECTORSET(OFS_RETURN, pic->width, pic->height, 0);
	else
		G_VECTORSET(OFS_RETURN, 0, 0, 0);
}

static void PF_cl_drawsubpic(void)
{
	float *pos	= G_VECTOR(OFS_PARM0);
	float *size	= G_VECTOR(OFS_PARM1);
	qpic_t *pic	= DrawQC_CachePic(G_STRING(OFS_PARM2), PICFLAG_AUTO);
	float *srcpos	= G_VECTOR(OFS_PARM3);
	float *srcsize	= G_VECTOR(OFS_PARM4);
	float *rgb	= G_VECTOR(OFS_PARM5);
	float alpha	= G_FLOAT (OFS_PARM6); 
	qboolean additive;

	if (pic)
	{
		additive = DrawQC_BeginBlend(qcvm->argc > 7 ? G_FLOAT(OFS_PARM7) : 0);
		glColor4f (rgb[0], rgb[1], rgb[2], alpha);
		Draw_SubPic (pos[0], pos[1], size[0], size[1], pic, srcpos[0], srcpos[1], srcsize[0], srcsize[1]);
		DrawQC_EndBlend(additive);
	}
}

static void PF_cl_drawline(void)
{
	const float *a = G_VECTOR(OFS_PARM1);
	const float *b = G_VECTOR(OFS_PARM2);
	const float *rgb = G_VECTOR(OFS_PARM3);
	float alpha = G_FLOAT(OFS_PARM4);
	qboolean additive;

	if (!isfinite(a[0]) || !isfinite(a[1]) || !isfinite(b[0]) || !isfinite(b[1]))
		return;
	additive = DrawQC_BeginBlend(qcvm->argc > 5 ? G_FLOAT(OFS_PARM5) : 0);
	// FTE ignores the width argument too: a line is one physical pixel wide.
	glLineWidth(1);
	glDisable(GL_TEXTURE_2D);
	glColor4f(rgb[0], rgb[1], rgb[2], alpha);
	glBegin(GL_LINES);
	glVertex2f(a[0], a[1]);
	glVertex2f(b[0], b[1]);
	glEnd();
	glEnable(GL_TEXTURE_2D);
	DrawQC_EndBlend(additive);
}

static void PF_cl_drawfill(void)
{
	float *pos	= G_VECTOR(OFS_PARM0);
	float *size	= G_VECTOR(OFS_PARM1);
	float *rgb	= G_VECTOR(OFS_PARM2);
	float alpha	= G_FLOAT (OFS_PARM3);
	qboolean additive;

	additive = DrawQC_BeginBlend(qcvm->argc > 4 ? G_FLOAT(OFS_PARM4) : 0);
	glDisable (GL_TEXTURE_2D);

	glColor4f (rgb[0], rgb[1], rgb[2], alpha);

	glBegin (GL_QUADS);
	glVertex2f (pos[0],			pos[1]);
	glVertex2f (pos[0]+size[0],	pos[1]);
	glVertex2f (pos[0]+size[0],	pos[1]+size[1]);
	glVertex2f (pos[0],			pos[1]+size[1]);
	glEnd ();

	glEnable (GL_TEXTURE_2D);
	DrawQC_EndBlend(additive);
}


// Named extension: old drawfill bytecode and its optional flags stay unchanged.
static void PF_cl_drawroundedrect(void)
{
	const float *pos = G_VECTOR(OFS_PARM0);
	const float *size = G_VECTOR(OFS_PARM1);
	const float *rgb = G_VECTOR(OFS_PARM2);
	float rgba[4];
	float radius = G_FLOAT(OFS_PARM4);
	float mask = qcvm->argc > 5 ? G_FLOAT(OFS_PARM5) : 0;
	// One physical pixel at the current CSQC or MenuQC scale.
	float feather = qcvm->argc > 6 ? G_FLOAT(OFS_PARM6) : 1.0f / PR_GetVMScale();
	int i;

	G_FLOAT(OFS_RETURN) = 0;
	if (qcvm->argc < 5 || !isfinite(radius) || !isfinite(mask) ||
		!isfinite(feather) || mask < 0 || mask > DRAW_CORNERS_ALL || feather < 0 ||
		!isfinite(pos[0]) || !isfinite(pos[1]) ||
		!isfinite(size[0]) || !isfinite(size[1]) || size[0] <= 0 || size[1] <= 0 ||
		!isfinite(pos[0] + size[0]) || !isfinite(pos[1] + size[1]) ||
		!isfinite(G_FLOAT(OFS_PARM3)))
		return;
	for (i = 0; i < 3; i++)
	{
		if (!isfinite(rgb[i]))
			return;
		rgba[i] = bound(0.0f, rgb[i], 1.0f);
	}
	rgba[3] = bound(0.0f, G_FLOAT(OFS_PARM3), 1.0f);
	if (rgba[3] <= 0)
		return;

	Draw_FillRoundedRGBA(pos[0], pos[1], size[0], size[1], rgba,
		true, (unsigned char)mask, radius, feather);
	// Engine menus restore alpha test; QC drawing expects blended textures.
	glEnable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);
	G_FLOAT(OFS_RETURN) = 1;
}

typedef struct
{
	vec3_t xyz;
	vec_t st[2];
	vec4_t rgba;
} csqc_polyvert_t;

typedef struct
{
	qpic_t *pic;
	qboolean untextured;
	int flags;
	unsigned int firstvert;
	unsigned int numverts;
} csqc_poly_t;

typedef struct
{
	qpic_t *pic;
	qboolean untextured;
	int flags;
	qboolean is2d;
	qboolean active;
	csqc_polyvert_t verts[256];
	unsigned int numverts;
} qc_polystate_t;

#define CSQC_MAX_SCENE_POLYS 16384u
#define CSQC_MAX_SCENE_POLYVERTS 65536u

static qc_polystate_t polygon_state[2];

static csqc_poly_t *csqc_polys;
static unsigned int csqc_numpolys;
static unsigned int csqc_maxpolys;
static csqc_polyvert_t *csqc_polyverts;
static unsigned int csqc_numpolyverts;
static unsigned int csqc_maxpolyverts;

static qc_polystate_t *PR_GetPolygonState(void)
{
	return &polygon_state[(qcvm == &cls.menu_qcvm) ? 1 : 0];
}

static void PR_CSQC_ClearScenePolygons(void)
{
	csqc_numpolys = 0;
	csqc_numpolyverts = 0;
	polygon_state[0].numverts = 0;
}

static void PR_CSQC_ResetPolygons(qboolean freebuffers)
{
	csqc_numpolys = 0;
	csqc_numpolyverts = 0;
	memset(polygon_state, 0, sizeof(polygon_state));
	if (freebuffers)
	{
		free(csqc_polys);
		csqc_polys = NULL;
		csqc_maxpolys = 0;
		free(csqc_polyverts);
		csqc_polyverts = NULL;
		csqc_maxpolyverts = 0;
	}
}

void R_DrawCSQCPolygons(void)
{
	unsigned int i, j;
	qboolean additive = false;
	qboolean textured = true;

	if (!csqc_numpolys || skyroom_drawing || !r_refdef.csqc.draw_polygons)
		return;

	GL_DisableMultitexture();
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDepthMask(GL_FALSE);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	for (i = 0; i < csqc_numpolys; i++)
	{
		const csqc_poly_t *poly = &csqc_polys[i];
		const csqc_polyvert_t *verts = &csqc_polyverts[poly->firstvert];
		qboolean want_additive = ((poly->flags & 3) == 1);

		if (want_additive != additive)
		{
			if (want_additive)
			{
				glBlendFunc(GL_SRC_ALPHA, GL_ONE);
				Fog_StartAdditive();
			}
			else
			{
				Fog_StopAdditive();
				glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			}
			additive = want_additive;
		}

		if (poly->untextured)
		{
			if (textured)
			{
				glDisable(GL_TEXTURE_2D);
				textured = false;
			}
			glBegin(GL_TRIANGLE_FAN);
			for (j = 0; j < poly->numverts; j++)
			{
				glColor4fv(verts[j].rgba);
				glVertex3fv(verts[j].xyz);
			}
			glEnd();
		}
		else
		{
			float sl, tl, sh, th;
			if (!textured)
			{
				glEnable(GL_TEXTURE_2D);
				textured = true;
			}
			if (!Draw_BindPicTexture(poly->pic, &sl, &tl, &sh, &th))
				continue;
			glBegin(GL_TRIANGLE_FAN);
			for (j = 0; j < poly->numverts; j++)
			{
				glColor4fv(verts[j].rgba);
				glTexCoord2f(sl * (1.0f - verts[j].st[0]) + verts[j].st[0] * sh,
					tl * (1.0f - verts[j].st[1]) + verts[j].st[1] * th);
				glVertex3fv(verts[j].xyz);
			}
			glEnd();
		}
	}

	if (additive)
		Fog_StopAdditive();
	if (!textured)
		glEnable(GL_TEXTURE_2D);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_BLEND);
	glEnable(GL_CULL_FACE);
	glDepthMask(GL_TRUE);
	glColor4f(1, 1, 1, 1);
}

static void PF_R_PolygonBegin(void)
{
	qc_polystate_t *state = PR_GetPolygonState();
	const char *texname = G_STRING(OFS_PARM0);
	float flagsval = (qcvm->argc > 1) ? G_FLOAT(OFS_PARM1) : 0;
	qboolean is2d = (qcvm->argc > 2) ? (G_FLOAT(OFS_PARM2) != 0) : false;
	unsigned int picflags = is2d ? PICFLAG_AUTO : (PICFLAG_WRAP | PICFLAG_MIPMAP);

	state->untextured = (!texname || !*texname);
	state->pic = state->untextured ? NULL : DrawQC_CachePic(texname, picflags);
	state->flags = (isfinite(flagsval) && flagsval >= -2147483648.0f && flagsval < 2147483648.0f) ? (int)flagsval : 0;
	state->is2d = is2d;
	state->active = true;
	state->numverts = 0;
}
static void PF_R_PolygonVertex(void)
{
	qc_polystate_t *state = PR_GetPolygonState();
	csqc_polyvert_t *v;
	float x, y, z, s, t, r, g, b, a;

	if (!state->active || state->numverts == countof(state->verts))
		return;

	x = G_FLOAT(OFS_PARM0 + 0);
	y = G_FLOAT(OFS_PARM0 + 1);
	z = G_FLOAT(OFS_PARM0 + 2);
	s = G_FLOAT(OFS_PARM1 + 0);
	t = G_FLOAT(OFS_PARM1 + 1);
	r = G_FLOAT(OFS_PARM2 + 0);
	g = G_FLOAT(OFS_PARM2 + 1);
	b = G_FLOAT(OFS_PARM2 + 2);
	a = G_FLOAT(OFS_PARM3);

	if (!isfinite(x) || !isfinite(y) || !isfinite(z) ||
		!isfinite(s) || !isfinite(t) ||
		!isfinite(r) || !isfinite(g) || !isfinite(b) || !isfinite(a))
		return;

	v = &state->verts[state->numverts++];
	v->xyz[0] = x;
	v->xyz[1] = y;
	v->xyz[2] = z;
	v->st[0] = s;
	v->st[1] = t;
	v->rgba[0] = r;
	v->rgba[1] = g;
	v->rgba[2] = b;
	v->rgba[3] = a;
}
static void PF_R_PolygonEnd(void)
{
	qc_polystate_t *state = PR_GetPolygonState();
	unsigned int i;

	if (!state->active || state->numverts < 3)
	{
		state->numverts = 0;
		return;
	}

	if (state->is2d)
	{
		if (state->untextured)
		{
			qboolean additive = DrawQC_BeginBlend((float)state->flags);
			glDisable(GL_TEXTURE_2D);
			glBegin(GL_TRIANGLE_FAN);
			for (i = 0; i < state->numverts; i++)
			{
				glColor4fv(state->verts[i].rgba);
				glVertex2f(state->verts[i].xyz[0], state->verts[i].xyz[1]);
			}
			glEnd();
			glEnable(GL_TEXTURE_2D);
			DrawQC_EndBlend(additive);
		}
		else if (state->pic)
		{
			polygonvert_t verts2d[countof(state->verts)];
			qboolean additive = DrawQC_BeginBlend((float)state->flags);
			for (i = 0; i < state->numverts; i++)
			{
				verts2d[i].xy[0] = state->verts[i].xyz[0];
				verts2d[i].xy[1] = state->verts[i].xyz[1];
				verts2d[i].st[0] = state->verts[i].st[0];
				verts2d[i].st[1] = state->verts[i].st[1];
				verts2d[i].rgba[0] = state->verts[i].rgba[0];
				verts2d[i].rgba[1] = state->verts[i].rgba[1];
				verts2d[i].rgba[2] = state->verts[i].rgba[2];
				verts2d[i].rgba[3] = state->verts[i].rgba[3];
			}
			Draw_PicPolygon(state->pic, state->numverts, verts2d);
			DrawQC_EndBlend(additive);
		}
	}
	else if (qcvm == &cl.qcvm && cl.qcvm.extfuncs.CSQC_UpdateView && (state->untextured || state->pic))
	{
		if (csqc_numpolys < CSQC_MAX_SCENE_POLYS &&
			csqc_numpolyverts + state->numverts <= CSQC_MAX_SCENE_POLYVERTS)
		{
			if (csqc_numpolys + 1 > csqc_maxpolys)
			{
				unsigned int newmax = csqc_maxpolys ? csqc_maxpolys * 2 : 64;
				csqc_poly_t *newpolys;
				if (newmax > CSQC_MAX_SCENE_POLYS)
					newmax = CSQC_MAX_SCENE_POLYS;
				newpolys = (csqc_poly_t *)realloc(csqc_polys, newmax * sizeof(*newpolys));
				if (!newpolys)
				{
					state->numverts = 0;
					return;
				}
				csqc_polys = newpolys;
				csqc_maxpolys = newmax;
			}
			if (csqc_numpolyverts + state->numverts > csqc_maxpolyverts)
			{
				unsigned int newmax = csqc_maxpolyverts ? csqc_maxpolyverts * 2 : 256;
				csqc_polyvert_t *newverts;
				while (newmax < csqc_numpolyverts + state->numverts)
					newmax *= 2;
				if (newmax > CSQC_MAX_SCENE_POLYVERTS)
					newmax = CSQC_MAX_SCENE_POLYVERTS;
				newverts = (csqc_polyvert_t *)realloc(csqc_polyverts, newmax * sizeof(*newverts));
				if (!newverts)
				{
					state->numverts = 0;
					return;
				}
				csqc_polyverts = newverts;
				csqc_maxpolyverts = newmax;
			}

			memcpy(&csqc_polyverts[csqc_numpolyverts], state->verts, state->numverts * sizeof(*state->verts));
			csqc_polys[csqc_numpolys].pic = state->pic;
			csqc_polys[csqc_numpolys].untextured = state->untextured;
			csqc_polys[csqc_numpolys].flags = state->flags;
			csqc_polys[csqc_numpolys].firstvert = csqc_numpolyverts;
			csqc_polys[csqc_numpolys].numverts = state->numverts;
			csqc_numpolys++;
			csqc_numpolyverts += state->numverts;
		}
	}

	state->numverts = 0;
}

static void PF_cl_cprint(void)
{
	const char *str = PF_VarString(0);
	SCR_CenterPrint (str);
}
static void PF_cl_keynumtostring(void)
{
	int keynum = Key_QCToNative(G_FLOAT(OFS_PARM0));
	char *s = PR_GetTempString();
	if (keynum < 0)
		keynum = -1;
	Q_strncpy(s, Key_KeynumToString(keynum), STRINGTEMP_LENGTH);
	G_INT(OFS_RETURN) = PR_SetEngineString(s);
}
static void PF_cl_stringtokeynum(void)
{
	const char *keyname = G_STRING(OFS_PARM0);
	G_FLOAT(OFS_RETURN) = Key_NativeToQC(Key_StringToKeynum(keyname));
}
static void PF_cl_getkeybind(void)
{
	int keynum = Key_QCToNative(G_FLOAT(OFS_PARM0));
	int bindmap = (qcvm->argc<=1)?0:G_FLOAT(OFS_PARM1);
	char *s = PR_GetTempString();
	if (bindmap < 0 || bindmap >= MAX_BINDMAPS)
		bindmap = 0;
	if (keynum >= 0 && keynum < MAX_KEYS && keybindings[bindmap][keynum])
		Q_strncpy(s, keybindings[bindmap][keynum], STRINGTEMP_LENGTH);
	else
		Q_strncpy(s, "", STRINGTEMP_LENGTH);
	G_INT(OFS_RETURN) = PR_SetEngineString(s);
}
static void PF_cl_setkeybind(void)
{
	int keynum = Key_QCToNative(G_FLOAT(OFS_PARM0));
	const char *binding = G_STRING(OFS_PARM1);
	int bindmap = (qcvm->argc<=2)?0:G_FLOAT(OFS_PARM2);
	int modifier = (qcvm->argc<=3)?0:G_FLOAT(OFS_PARM3);	//shift,alt,ctrl bitmask.
	G_FLOAT(OFS_RETURN) = 0;	//declared float; 1 only once the bind is applied
	if (modifier != 0)	//we don't support modifiers.
		return;
	if (bindmap < 0 || bindmap >= MAX_BINDMAPS)
		bindmap = 0;
	if (keynum >= 0 && keynum < MAX_KEYS)
	{
		Key_SetBinding(keynum, binding, bindmap);
		G_FLOAT(OFS_RETURN) = 1;
	}
}
static void PF_cl_getbindmaps(void)
{
	G_FLOAT(OFS_RETURN+0) = key_bindmap[0];
	G_FLOAT(OFS_RETURN+1) = key_bindmap[1];
	G_FLOAT(OFS_RETURN+2) = 0;
}
static void PF_cl_setbindmaps(void)
{
	const float *maps = G_VECTOR(OFS_PARM0);
	size_t i;

	for (i = 0; i < countof(key_bindmap); i++)
		key_bindmap[i] = maps[i] >= 0 && maps[i] < MAX_BINDMAPS ? (int)maps[i] : 0;
	G_FLOAT(OFS_RETURN) = true;
}
//matches the command alone, or followed by arguments or another command, like FTE.
static qboolean PF_BindingMatchesCommand(const char *binding, const char *command, size_t len)
{
	return !strncmp(binding, command, len) &&
		(!binding[len] || binding[len] == ' ' || binding[len] == '\t' || binding[len] == ';');
}
static void PF_cl_findkeysforcommand(void)
{
	const char *command = G_STRING(OFS_PARM0);
	int bindmap = (qcvm->argc>1)?G_FLOAT(OFS_PARM1):0;
	int keys[16];
	char gah[64];
	char *s = PR_GetTempString();
	int		count = 0;
	int		j;
	size_t	l = strlen(command);
	const char	*b;
	if (bindmap < 0 || bindmap >= MAX_BINDMAPS)
		bindmap = 0;

	for (j = 0; j < MAX_KEYS; j++)
	{
		b = keybindings[bindmap][j];
		if (!b)
			continue;
		if (PF_BindingMatchesCommand(b, command, l))
		{
			keys[count++] = Key_NativeToQC(j);
			if (count == countof(keys))
				break;
		}
	}

	while (count < 2)
		keys[count++] = -1;	//always return at least two keys. DP behaviour.

	*s = 0;
	for (j = 0; j < count; j++)
	{
		if (*s)
			q_strlcat(s, " ", STRINGTEMP_LENGTH);

		//FIXME: This should be "'%i'", but our tokenize builtin doesn't support DP's fuckage, so this tends to break everything. So I'm just going to keep things sane by being less compatible-but-cleaner here.
		q_snprintf(gah, sizeof(gah), "%i", keys[j]);
		q_strlcat(s, gah, STRINGTEMP_LENGTH);
	}

	G_INT(OFS_RETURN) = PR_SetEngineString(s);
}
//this extended version returns actual key names. which modifiers can be returned.
static void PF_cl_findkeysforcommandex(void)
{
	const char *command = G_STRING(OFS_PARM0);
	int bindmap = (qcvm->argc<=1)?0:G_FLOAT(OFS_PARM1);
	int keys[16];
	char *s = PR_GetTempString();
	int		count = 0;
	int		j;
	size_t	l = strlen(command);
	const char	*b;
	if (bindmap < 0 || bindmap >= MAX_BINDMAPS)
		bindmap = 0;

	for (j = 0; j < MAX_KEYS; j++)
	{
		b = keybindings[bindmap][j];
		if (!b)
			continue;
		if (PF_BindingMatchesCommand(b, command, l))
		{
			keys[count++] = j;
			if (count == countof(keys))
				break;
		}
	}

	*s = 0;
	for (j = 0; j < count; j++)
	{
		if (*s)
			q_strlcat(s, " ", STRINGTEMP_LENGTH);

		q_strlcat(s, Key_KeynumToString(keys[j]), STRINGTEMP_LENGTH);
	}

	G_INT(OFS_RETURN) = PR_SetEngineString(s);
}

static void PF_cl_setcursormode(void)
{
	qboolean absmode = G_FLOAT(OFS_PARM0);
	const char *cursorname = (qcvm->argc<=1)?"":G_STRING(OFS_PARM1);
	float *hotspot = (qcvm->argc<=2)?NULL:G_VECTOR(OFS_PARM2);
	float cursorscale = (qcvm->argc<=3)?1:G_FLOAT(OFS_PARM3);

	VID_SetCursor(qcvm, cursorname, hotspot, cursorscale);
	if (qcvm->cursorforced != absmode)
		qcvm->mousedelta[0] = qcvm->mousedelta[1] = 0;
	qcvm->cursorforced = absmode;
}
static void PF_cl_getcursormode(void)
{
//	qboolean effectivemode = (qcvm->argc==0)?false:G_FLOAT(OFS_PARM0);

//	if (effectivemode)
//		G_FLOAT(OFS_RETURN) = qcvm->cursorforced;
//	else
		G_FLOAT(OFS_RETURN) = qcvm->cursorforced;
}
static void PF_cl_setsensitivity(void)
{
	float sens = G_FLOAT(OFS_PARM0);

	cl.csqc_sensitivity = sens;
}
static void PF_cl_playerkey_internal(float slot, const char *key, qboolean retfloat)
{
	int player = (slot >= -MAX_SCOREBOARD && slot < MAX_SCOREBOARD) ? (int)slot : MAX_SCOREBOARD;
	char buf[1024];
	const char *ret = buf;
	if (player < 0 && player >= -scoreboardlines)
		player = fragsort[-1-player];
	if (!cl.scores || player < 0 || player >= cl.maxclients || player >= MAX_SCOREBOARD)
		ret = NULL;
	else if (!strcmp(key, "viewentity"))
		q_snprintf(buf, sizeof(buf), "%i", player+1);	//hack for DP compat. always returned even when the slot is empty (so long as its valid).
	else if (!*cl.scores[player].name)
		ret = NULL;
	else if (!strcmp(key, "name"))
		ret = cl.scores[player].name;
	else if (!strcmp(key, "frags"))
		q_snprintf(buf, sizeof(buf), "%i", cl.scores[player].frags);
	else if (!strcmp(key, "ping"))
		q_snprintf(buf, sizeof(buf), "%i", cl.scores[player].ping);
	else if (!strcmp(key, "pl"))
		q_snprintf(buf, sizeof(buf), "%i", cl.scores[player].packetloss);
	else if (!strcmp(key, "movementloss"))
		q_snprintf(buf, sizeof(buf), "%i", cl.scores[player].movementloss);
	else if (!strcmp(key, "entertime"))
		q_snprintf(buf, sizeof(buf), "%g", cl.scores[player].entertime);
	else if (!strcmp(key, "topcolor_rgb"))
	{
		byte *pal = CL_PLColours_ToRGB(&cl.scores[player].shirt);
		q_snprintf(buf, sizeof(buf), "%g %g %g", pal[0]/255.0, pal[1]/255.0, pal[2]/255.0);
	}
	else if (!strcmp(key, "bottomcolor_rgb"))
	{
		byte *pal = CL_PLColours_ToRGB(&cl.scores[player].pants);
		q_snprintf(buf, sizeof(buf), "%g %g %g", pal[0]/255.0, pal[1]/255.0, pal[2]/255.0);
	}
	else if (!strcmp(key, "topcolor"))
		ret = CL_PLColours_ToString(cl.scores[player].shirt);
	else if (!strcmp(key, "bottomcolor"))
		ret = CL_PLColours_ToString(cl.scores[player].pants);
	else if (!strcmp(key, "team"))	//quakeworld uses team infokeys to decide teams (instead of colours). but NQ never did, so that's fun. Lets allow mods to use either so that they can favour QW and let the engine hide differences .
		q_snprintf(buf, sizeof(buf), "%i", (cl.scores[player].pants.basic)+1);
	else if (!strcmp(key, "userid"))
		ret = NULL;	//unknown
//	else if (!strcmp(key, "vignored"))	//checks to see this player's voicechat is ignored.
//		q_snprintf(buf, sizeof(buf), "%i", (int)cl.scores[player].vignored);
	else if (!strcmp(key, "voipspeaking"))
		q_snprintf(buf, sizeof(buf), "%i", S_Voip_Speaking(player));
	else if (!strcmp(key, "voiploudness"))
	{
		if (player == cl.viewentity-1)
			q_snprintf(buf, sizeof(buf), "%i", S_Voip_Loudness(false));
		else
			ret = NULL;
	}
	else if (!strcmp(key, "speed"))
	{
		if (cls.state != ca_connected || cls.signon != SIGNONS)
			ret = NULL;
		else if (player == cl.viewentity - 1)
			q_snprintf(buf, sizeof(buf), "%.0f", SCR_GetPlayerSpeed());
		else if (cl.scores[player].tinfo.speed > 0)
			q_snprintf(buf, sizeof(buf), "%i", (int)cl.scores[player].tinfo.speed);
		else
			ret = NULL;
	}
	else if (!strcmp(key, "location"))
	{
		/* Only expose the viewed player's location: exposing arbitrary slots
		   under nogameaccess would let an untrusted HUD act as a radar. */
		if (cls.state != ca_connected || cls.signon != SIGNONS ||
			player != cl.viewentity - 1 ||
			!cl.entities || cl.viewentity <= 0 || cl.viewentity >= cl.num_entities)
			ret = NULL;
		else
		{
			const char *loc = LOC_GetLocation(cl.entities[cl.viewentity].origin);
			if (!loc || !*loc || !strcmp(loc, "no .loc"))
				ret = NULL;
			else
				ret = loc;
		}
	}
	else
	{
		ret = Info_GetKey(cl.scores[player].userinfo, key, buf, sizeof(buf));
		if (!*ret)
			ret = NULL;
	}

	if (retfloat)
		G_FLOAT(OFS_RETURN) = (ret && *ret) ? strtod(ret, NULL) :
			(qcvm->argc >= 3 ? G_FLOAT(OFS_PARM2) : 0);
	else
		G_INT(OFS_RETURN) = ret?PR_MakeTempString(ret):0;
}
static void PF_cl_playerkey_s(void)
{
	PF_cl_playerkey_internal(G_FLOAT(OFS_PARM0), G_STRING(OFS_PARM1), false);
}
static void PF_cl_playerkey_f(void)
{
	PF_cl_playerkey_internal(G_FLOAT(OFS_PARM0), G_STRING(OFS_PARM1), true);
}
static void PF_cl_isdemo(void)
{
	G_FLOAT(OFS_RETURN) = !!cls.demoplayback;
}
static void PF_cl_isserver(void)
{
	//this is a bit of a mess because its not well defined.
	if (sv.active && svs.maxclients > 1)
		G_FLOAT(OFS_RETURN) = 1;
	else if (sv.active)
		G_FLOAT(OFS_RETURN) = 0.5;
	else
		G_FLOAT(OFS_RETURN) = 0;
}
static void PF_cl_registercommand(void)
{
	const char *cmdname = G_STRING(OFS_PARM0);
	Cmd_AddCommand(cmdname, NULL);
}
/*	ProQuake/CRMod match state that reaches the client as binary ProQuake
	messages or prose prints, which CSQC can't see. Read through serverkey()
	as "pq_*" pseudo-keys: no new builtins, and other engines simply return
	the empty string. Absent data is "" so serverkeyfloat's default applies.
		pq_clock		seconds shown by the classic bar's match clock
		pq_clockmode	up, down, prematch, suddendeath
		pq_clockwarn	1 when the engine draws it red (final minute, sudden death)
		pq_matchpaused	1 while a match is paused
		pq_teams		space separated team colours (0-13) that have a score
		pq_teamfragsN	frags of team colour N
	*handled is false for any other pq_ name, so a real serverinfo key that
	happens to share the prefix still reaches Info_GetKey.
*/
static const char *PF_cl_serverkey_proquake(const char *key, char *buf, size_t bufsize, qboolean *handled)
{
	sbar_matchclock_t clock;
	int i;
	qboolean isclock = !strcmp(key, "clock") || !strcmp(key, "clockmode") || !strcmp(key, "clockwarn");
	qboolean isteams = !strcmp(key, "teams");
	qboolean isteamfrags = !strncmp(key, "teamfrags", 9) && key[9];

	*handled = isclock || isteams || isteamfrags || !strcmp(key, "matchpaused");
	if (!*handled || cls.state != ca_connected)
		return NULL;
	if (isclock)
	{
		if (!Sbar_GetMatchClock(&clock))
			return NULL;
		if (!strcmp(key, "clock"))
			q_snprintf(buf, bufsize, "%i", clock.minutes * 60 + clock.seconds);
		else if (!strcmp(key, "clockwarn"))
			q_snprintf(buf, bufsize, "%i", clock.warn ? 1 : 0);
		else
			q_strlcpy(buf, clock.kind == SBAR_CLOCK_ELAPSED ? "up" :
				clock.kind == SBAR_CLOCK_REMAINING ? "down" :
				clock.kind == SBAR_CLOCK_PREMATCH ? "prematch" : "suddendeath", bufsize);
		return buf;
	}
	if (!strcmp(key, "matchpaused"))
		return cl.match_pause_time ? "1" : "0";
	if (!cl.teamscores)
		return NULL;
	if (isteams)
	{
		buf[0] = 0;
		for (i = 0; i < 14; i++)
			if (cl.teamscores[i].colors)
				q_snprintf(buf + strlen(buf), bufsize - strlen(buf), "%s%i", buf[0] ? " " : "", i);
		return buf;
	}
	{	// teamfragsN
		char *end;
		long team = strtol(key + 9, &end, 10);
		if (*end || team < 0 || team > 13 || !cl.teamscores[team].colors)
			return NULL;
		q_snprintf(buf, bufsize, "%i", cl.teamscores[team].frags);
		return buf;
	}
}

void PF_cl_serverkey_internal(const char *key, qboolean retfloat)
{
	char buf[1024];
	const char *ret;
	if (!strcmp(key, "constate"))
	{
		if (cls.state != ca_connected)
			ret = "disconnected";
		else if (cls.signon == SIGNONS)
			ret = "active";
		else
			ret = "connecting";
	}
	else if (!strcmp(key, "maxplayers"))
	{
		q_snprintf(buf, sizeof(buf), "%d", cls.state == ca_connected ? cl.maxclients : 0);
		ret = buf;
	}
	else if (!strcmp(key, "pausestate"))
		ret = cls.state == ca_connected && cl.paused ? "1" : "0";
	else if (!strcmp(key, "protocol"))
	{
		switch (cls.state == ca_connected ? cl.protocol : 0)
		{
		case 0: ret = "Unknown"; break;
		case PROTOCOL_FITZQUAKE: ret = "Fitz666"; break;
		case PROTOCOL_VERSION_DP7: ret = "NetQuake DarkPlaces 7"; break;
		default: ret = "NetQuake"; break;
		}
	}
	else if (!strcmp(key, "servername"))
		ret = cls.state == ca_connected && !cls.demoplayback && cls.netcon ?
			NET_QSocketGetMaskedAddressStringForDisplay(cls.netcon) : NULL;
	else
	{
		qboolean handled = false;
		ret = NULL;
		if (!strncmp(key, "pq_", 3))
			ret = PF_cl_serverkey_proquake(key + 3, buf, sizeof(buf), &handled);
		if (!handled)
			ret = Info_GetKey(cl.serverinfo, key, buf, sizeof(buf));
	}

	if (retfloat)
	{	//an absent key falls back to the caller's assumevalue, if it passed one
		if (ret && *ret)
			G_FLOAT(OFS_RETURN) = strtod(ret, NULL);
		else
			G_FLOAT(OFS_RETURN) = (qcvm->argc > 1)?G_FLOAT(OFS_PARM1):0;
	}
	else
		G_INT(OFS_RETURN) = (ret && *ret)?PR_MakeTempString(ret):0;	//null string, not an empty tempstring. ret may point into a stack buffer, so copy it
}
static void PF_cs_infokey(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	const char *key = G_STRING(OFS_PARM1);
	if (ed == qcvm->edicts)
		PF_cl_serverkey_internal(key, false);
	else
	{
		eval_t *entnum = GetEdictFieldValue(ed, qcvm->extfields.entnum);
		if (!ed->free && entnum && entnum->_float >= 1 && entnum->_float <= cl.maxclients)
			PF_cl_playerkey_internal((int)entnum->_float - 1, key, false);
		else
			G_INT(OFS_RETURN) = 0;
	}
}

static void PF_cs_getlocaluserinfo(void)
{
	char value[sizeof(cls.userinfo)];
	if (G_FLOAT(OFS_PARM0) != 0)
		PR_RunError("getlocaluserinfo: invalid seat");
	Info_GetKey(cls.userinfo, G_STRING(OFS_PARM1), value, sizeof(value));
	G_INT(OFS_RETURN) = PR_MakeTempString(value);
}

static void PF_cs_setlocaluserinfo(void)
{
	const char *key = G_STRING(OFS_PARM1);
	const char *value = G_STRING(OFS_PARM2);
	char updated[sizeof(cls.userinfo)], check[sizeof(cls.userinfo)];
	cvar_t *var;
	if (G_FLOAT(OFS_PARM0) != 0)
		PR_RunError("setlocaluserinfo: invalid seat");
	if (!*key || *key == '*' || strpbrk(key, "\\\"\r\n") || strpbrk(value, "\\\"\r\n") ||
		strlen(key) + strlen(value) + 3 > sizeof(updated))
		return;

	// Check capacity before changing either the local copy or the server's copy.
	q_strlcpy(updated, cls.userinfo, sizeof(updated));
	Info_SetKey(updated, sizeof(updated), key, value);
	if (strcmp(Info_GetKey(updated, key, check, sizeof(check)), value))
		return;
	var = Cvar_FindVar(key);
	if (var && (var->flags & CVAR_USERINFO))
		Cvar_Set(key, value);
	else if (strcmp(updated, cls.userinfo))
	{
		q_strlcpy(cls.userinfo, updated, sizeof(cls.userinfo));
		if (cls.state == ca_connected && !cls.demoplayback)
		{
			MSG_WriteByte(&cls.message, clc_stringcmd);
			MSG_WriteString(&cls.message, va("setinfo \"%s\" \"%s\"\n", key, value));
		}
	}
}

static void PF_cl_serverkey_s(void)
{
	const char *keyname = G_STRING(OFS_PARM0);
	PF_cl_serverkey_internal(keyname, false);
}
static void PF_cl_serverkey_f(void)
{
	const char *keyname = G_STRING(OFS_PARM0);
	PF_cl_serverkey_internal(keyname, true);
}

void PF_sv_serverkey_internal(const char *key, qboolean retfloat)
{
	char buf[1024];
	const char *ret = Info_GetKey(svs.serverinfo, key, buf, sizeof(buf));

	if (retfloat)
	{	//an absent key falls back to the caller's assumevalue, if it passed one
		if (ret && *ret)
			G_FLOAT(OFS_RETURN) = strtod(ret, NULL);
		else
			G_FLOAT(OFS_RETURN) = (qcvm->argc > 1)?G_FLOAT(OFS_PARM1):0;
	}
	else
		G_INT(OFS_RETURN) = (ret && *ret)?PR_MakeTempString(ret):0;	//null string, not an empty tempstring. ret may point into a stack buffer, so copy it
}
static void PF_sv_serverkey_s(void)
{
	const char *keyname = G_STRING(OFS_PARM0);
	PF_sv_serverkey_internal(keyname, false);
}
static void PF_sv_serverkey_f(void)
{
	const char *keyname = G_STRING(OFS_PARM0);
	PF_sv_serverkey_internal(keyname, true);
}

static void PF_sv_forceinfokey(void)
{
	int edict = G_EDICTNUM(OFS_PARM0);
	const char *keyname = G_STRING(OFS_PARM1);
	const char *value = G_STRING(OFS_PARM2);
	SV_UpdateInfo(edict, keyname, value);
}

static void PF_cl_readbyte(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadByte();
}
static void PF_cl_readchar(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadChar();
}
static void PF_cl_readshort(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadShort();
}
static void PF_cl_readlong(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadLong();
}
static void PF_cl_readcoord(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadCoord(cl.protocolflags);
}
static void PF_cl_readangle(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadAngle(cl.protocolflags);
}
static void PF_cl_readstring(void)
{
	G_INT(OFS_RETURN) = PR_MakeTempString(MSG_ReadString());
}
static void PF_cl_readfloat(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadFloat();
}
static void PF_cl_readdouble(void)
{
	G_DOUBLE(OFS_RETURN) = MSG_ReadDouble();
}
static void PF_cl_readint(void)
{
	G_INT(OFS_RETURN) = MSG_ReadLong();
}
static void PF_cl_readint64(void)
{
	G_INT64(OFS_RETURN) = MSG_ReadInt64();
}
static void PF_cl_readuint64(void)
{
	G_UINT64(OFS_RETURN) = MSG_ReadUInt64();
}
static void PF_cl_readentitynum(void)
{
	G_FLOAT(OFS_RETURN) = MSG_ReadEntity(cl.protocol_pext2);
}
static void PF_cl_sendevent(void)
{
	const char *eventname = G_STRING(OFS_PARM0);
	const char *eventargs = G_STRING(OFS_PARM1);
	int a;
	eval_t *val;
	edict_t *ed;

	MSG_WriteByte(&cls.message, clcfte_qcrequest);
	for (a = 2; a < 8 && *eventargs; a++, eventargs++)
	{
		switch(*eventargs)
		{
		case 's':
			MSG_WriteByte(&cls.message, ev_string);
			MSG_WriteString(&cls.message, G_STRING(OFS_PARM0+a*3));
			break;
		case 'f':
			MSG_WriteByte(&cls.message, ev_float);
			MSG_WriteFloat(&cls.message, G_FLOAT(OFS_PARM0+a*3));
			break;
		case 'F':
			MSG_WriteByte(&cls.message, ev_ext_double);
			MSG_WriteDouble(&cls.message, G_DOUBLE(OFS_PARM0+a*3));
			break;
		case 'i':
			MSG_WriteByte(&cls.message, ev_ext_integer);
			MSG_WriteLong(&cls.message, G_INT(OFS_PARM0+a*3));
			break;
		case 'I':
			MSG_WriteByte(&cls.message, ev_ext_sint64);
			MSG_WriteInt64(&cls.message, G_INT64(OFS_PARM0+a*3));
			break;
		case 'u':
			MSG_WriteByte(&cls.message, ev_ext_uint32);
			MSG_WriteLong(&cls.message, G_INT(OFS_PARM0+a*3));
			break;
		case 'U':
			MSG_WriteByte(&cls.message, ev_ext_uint64);
			MSG_WriteUInt64(&cls.message, G_UINT64(OFS_PARM0+a*3));
			break;
		case 'v':
			MSG_WriteByte(&cls.message, ev_vector);
			MSG_WriteFloat(&cls.message, G_FLOAT(OFS_PARM0+a*3+0));
			MSG_WriteFloat(&cls.message, G_FLOAT(OFS_PARM0+a*3+1));
			MSG_WriteFloat(&cls.message, G_FLOAT(OFS_PARM0+a*3+2));
			break;
		case 'e':
			ed = G_EDICT(OFS_PARM0+a*3);
			MSG_WriteByte(&cls.message, ev_entity);
			val = GetEdictFieldValue(ed, ED_FindFieldOffset("entnum"));	//we need to transmit the SERVER's number, the client's number is meaningless to it.
			MSG_WriteEntity(&cls.message, val?val->_float:0, cl.protocol_pext2);
			break;
		}
	}
	MSG_WriteByte(&cls.message, 0);
	MSG_WriteString(&cls.message, eventname);
}

static void PF_cl_setwindowcaption(void)
{
	VID_SetWindowCaption(G_STRING(OFS_PARM0));
}

static void PF_m_setkeydest(void)
{
	int d = G_FLOAT(OFS_PARM0);
	switch(d)
	{
	case 0:
		key_dest = key_game;
		break;
	case 1:
		key_dest = key_message;
		break;
	case 2:
		key_dest = key_menu;
		break;
	default:
		break;
	}
}
static void PF_m_getkeydest(void)
{
	switch(key_dest)
	{
	case key_game:
		G_FLOAT(OFS_RETURN) = 0;
		break;
	case key_message:
		G_FLOAT(OFS_RETURN) = 1;
		break;
	case key_menu:
		G_FLOAT(OFS_RETURN) = 2;
		break;
	default:
		G_FLOAT(OFS_RETURN) = 0;
		break;
	}
}
static void PF_m_getmousepos(void)
{
	float s = PR_GetVMScale();
	G_FLOAT(OFS_RETURN+0) = vid.cursorpos[0]/s;
	G_FLOAT(OFS_RETURN+1) = vid.cursorpos[1]/s;
	G_FLOAT(OFS_RETURN+2) = 0;
}
static void PF_cs_gp_getlayout(void)
{
	// Single logical device, with FTE layout numbers rather than SDL enum values.
	G_FLOAT(OFS_RETURN) = 0;
	if (G_FLOAT(OFS_PARM0) != 0)
		return;
	switch (IN_GetGamepadType())
	{
	case GAMEPAD_NONE: break;
	case GAMEPAD_XBOX: G_FLOAT(OFS_RETURN) = 2; break;
	case GAMEPAD_PLAYSTATION: G_FLOAT(OFS_RETURN) = 3; break;
	case GAMEPAD_NINTENDO: G_FLOAT(OFS_RETURN) = 4; break;
	default: G_FLOAT(OFS_RETURN) = 1; break;
	}
}

static void PF_cs_getmousepos(void)
{
	if (qcvm->cursorforced)
		PF_m_getmousepos();
	else
		G_VECTORSET(OFS_RETURN, qcvm->mousedelta[0], qcvm->mousedelta[1], 0);
	qcvm->mousedelta[0] = qcvm->mousedelta[1] = 0;
}

static void PF_cs_setmousepos(void)
{
	float *pos = G_VECTOR(OFS_PARM0), scale = PR_GetVMScale();
	if (qcvm->cursorforced && isfinite(pos[0]) && isfinite(pos[1]))
		IN_SetCursorPosition(pos[0] * scale, pos[1] * scale);
}

static void PF_m_setmousetarget(void)
{
	int d = G_FLOAT(OFS_PARM0);
	switch(d)
	{
	case 1:
		qcvm->cursorforced = false;
		break;
	case 2:
		qcvm->cursorforced = true;
		break;
	default:
		break;
	}
}
static void PF_m_getmousetarget(void)
{
	if (qcvm->cursorforced)
		G_FLOAT(OFS_RETURN) = 2;
	else
		G_FLOAT(OFS_RETURN) = 1;
}
static void PF_cl_getresolution(void)
{
	//the windowed list is the same: every size here fits the window's monitor.
	float mode = G_FLOAT(OFS_PARM0);
	int index = -1, width, height;

	if ((mode == -1 || PR_IndexFromFloat(mode, INT_MAX, &index)) && VID_GetResolution(index, &width, &height))
		G_VECTORSET(OFS_RETURN, width, height, 1);
	else
		G_VECTORSET(OFS_RETURN, 0, 0, 0);
}

enum
{
	GGDI_GAMEDIR = 0,   /* Used with getgamedirinfo to query the mod's public gamedir. There is often other info that cannot be expressed with just a gamedir name, resulting in dupes or other weirdness. */
	GGDI_DESCRIPTION = 1,   /* The human-readable title of the mod. Empty when no data is known (ie: the gamedir just contains some maps). */
	GGDI_OVERRIDES = 2, /* A list of settings overrides. */
	GGDI_LOADCOMMAND = 3,   /* The console command needed to actually load the mod. */
	GGDI_ICON = 4,  /* The mod's Icon path, ready for drawpic. */
	GGDI_GAMEDIRLIST = 5,   /* A semi-colon delimited list of gamedirs that the mod's content can be loaded through. */
};
static void PF_getgamedirinfo(void)
{
	int diridx = G_FLOAT(OFS_PARM0);
	int prop = G_FLOAT(OFS_PARM1);

	struct filelist_item_s *mod;
	char *s;

	G_INT(OFS_RETURN) = 0;
	if (diridx < 0)
		return;

	Modlist_Init();
	mod = modlist;

	while (mod && diridx --> 0)
		mod = mod->next;
	if (!mod)
		return;

	switch(prop)
	{
	case GGDI_GAMEDIR:	//gamedir name
		G_INT(OFS_RETURN) = PR_SetEngineString(mod->name);
		break;
	case GGDI_LOADCOMMAND:	//loadcommand (localcmd it)
		s = PR_GetTempString();
		q_snprintf(s, STRINGTEMP_LENGTH, "gamedir \"%s\"\n", mod->name);
		G_INT(OFS_RETURN) = PR_SetEngineString(s);
		break;
	case GGDI_DESCRIPTION:	//gamedir description
	case GGDI_OVERRIDES:	//custom overrides
	case GGDI_ICON:	//icon name (drawpic it)
	case GGDI_GAMEDIRLIST:	//id1;hipnotic;quoth type list
	default:	//unknown
		G_INT(OFS_RETURN) = 0;
		break;
	}
}


enum hostfield_e
{
	SLKEY_INVALID=-1,
//	SLKEY_PING,
	SLKEY_NAME,
	SLKEY_ADDRESS,
	SLKEY_GAMEDIR,
	SLKEY_MAP,
	SLKEY_NUMPLAYERS,
	SLKEY_MAXPLAYERS,
};

#include "arch_def.h"
#include "net_sys.h"
#include "net_defs.h"
static size_t hostCacheSortCount;
static size_t hostCacheSort[HOSTCACHESIZE];
static size_t hostCacheSourceCount;
static qboolean hostCacheViewActive, hostCacheViewDirty;

enum hostcachetest_e
{
	SLIST_TEST_CONTAINS,
	SLIST_TEST_NOTCONTAIN,
	SLIST_TEST_LESSEQUAL,
	SLIST_TEST_LESS,
	SLIST_TEST_EQUAL,
	SLIST_TEST_GREATER,
	SLIST_TEST_GREATEREQUAL,
	SLIST_TEST_NOTEQUAL,
	SLIST_TEST_STARTSWITH,
	SLIST_TEST_NOTSTARTSWITH
};

static struct hostcachemask_s
{
	enum hostfield_e field;
	enum hostcachetest_e test;
	qboolean combine_or;
	int number;
	char text[STRINGTEMP_LENGTH];
} hostCacheMasks[32];
static size_t hostCacheMaskCount;

static enum hostfield_e serversort_field;
static int serversort_descending;
enum hostcacheprop_e {
		SLIST_HOSTCACHEVIEWCOUNT,
		SLIST_HOSTCACHETOTALCOUNT,
		SLIST_MASTERQUERYCOUNT_DP,
		SLIST_MASTERREPLYCOUNT_DP,
		SLIST_SERVERQUERYCOUNT_DP,
		SLIST_SERVERREPLYCOUNT_DP,
		SLIST_SORTFIELD,
		SLIST_SORTDESCENDING
};
static void HostCache_RebuildView(void);

static void HostCache_UpdateView(void)
{
	if (hostCacheViewActive && (hostCacheViewDirty || hostCacheSourceCount != hostCacheCount))
		HostCache_RebuildView();
}

static int HostCache_GetIndex(float index)
{
	HostCache_UpdateView();
	if (!(index >= 0 && index < (hostCacheViewActive ? hostCacheSortCount : hostCacheCount)))
		return -1;
	return hostCacheViewActive ? (int)hostCacheSort[(size_t)index] : (int)index;
}

static void PF_gethostcachevalue(void)
{
	switch((enum hostcacheprop_e)G_FLOAT(OFS_PARM0))
	{
	case SLIST_HOSTCACHEVIEWCOUNT:
		HostCache_UpdateView();
		G_FLOAT(OFS_RETURN) = hostCacheViewActive ? hostCacheSortCount : hostCacheCount;
		break;
	case SLIST_HOSTCACHETOTALCOUNT:
		G_FLOAT(OFS_RETURN) = hostCacheCount;
		break;
	case SLIST_MASTERQUERYCOUNT_DP:
	case SLIST_MASTERREPLYCOUNT_DP:
	case SLIST_SERVERQUERYCOUNT_DP:
	case SLIST_SERVERREPLYCOUNT_DP:
		G_FLOAT(OFS_RETURN) = 0;
		break;
	case SLIST_SORTFIELD:
		G_FLOAT(OFS_RETURN) = serversort_field;
		break;
	case SLIST_SORTDESCENDING:
		G_FLOAT(OFS_RETURN) = serversort_descending;
		break;
	}
}
static void PF_gethostcachestring(void)
{
	enum hostfield_e fld = G_FLOAT(OFS_PARM0);
	int idx = HostCache_GetIndex(G_FLOAT(OFS_PARM1));
	char *s;
	if (idx < 0 || idx >= hostCacheCount)
	{
		G_INT(OFS_RETURN) = 0;
		return;
	}

	switch(fld)
	{
	case SLKEY_NAME:
		G_INT(OFS_RETURN) = PR_SetEngineString(hostcache[idx].name);
		break;
	case SLKEY_ADDRESS:
		G_INT(OFS_RETURN) = PR_SetEngineString(hostcache[idx].cname);
		break;
	case SLKEY_GAMEDIR:
		G_INT(OFS_RETURN) = PR_SetEngineString(hostcache[idx].gamedir);
		break;
	case SLKEY_MAP:
		G_INT(OFS_RETURN) = PR_SetEngineString(hostcache[idx].map);
		break;
	case SLKEY_MAXPLAYERS:
		s = PR_GetTempString();
		q_snprintf(s, STRINGTEMP_LENGTH, "%d", hostcache[idx].maxusers);
		G_INT(OFS_RETURN) = PR_SetEngineString(s);
		break;
	case SLKEY_NUMPLAYERS:
		s = PR_GetTempString();
		q_snprintf(s, STRINGTEMP_LENGTH, "%d", hostcache[idx].users);
		G_INT(OFS_RETURN) = PR_SetEngineString(s);
		break;

	default:
		G_INT(OFS_RETURN) = 0;
		break;
	}
}
static void PF_gethostcachenumber(void)
{
	enum hostfield_e fld = G_FLOAT(OFS_PARM0);
	int idx = HostCache_GetIndex(G_FLOAT(OFS_PARM1));
	if (idx < 0 || idx >= hostCacheCount)
	{
		G_FLOAT(OFS_RETURN) = 0;
		return;
	}

	switch(fld)
	{
	case SLKEY_MAXPLAYERS:
		G_FLOAT(OFS_RETURN) = hostcache[idx].maxusers;
		break;
	case SLKEY_NUMPLAYERS:
		G_FLOAT(OFS_RETURN) = hostcache[idx].users;
		break;

	//these don't make sense as floats.
	case SLKEY_NAME:
	case SLKEY_ADDRESS:
	case SLKEY_GAMEDIR:
	case SLKEY_MAP:
	default:
		G_FLOAT(OFS_RETURN) = 0;
		break;
	}
}

static void PF_resethostcachemasks(void)
{
	hostCacheMaskCount = 0;
	hostCacheViewDirty = true;
}

static struct hostcachemask_s *HostCache_AddMask(void)
{
	float mask = G_FLOAT(OFS_PARM0);
	float field = G_FLOAT(OFS_PARM1);
	float test = G_FLOAT(OFS_PARM3);
	struct hostcachemask_s *rule;

	if (hostCacheMaskCount == countof(hostCacheMasks) ||
		!((double)mask >= INT_MIN && (double)mask <= INT_MAX) ||
		!(field >= SLKEY_NAME && field <= SLKEY_MAXPLAYERS) ||
		!(test >= SLIST_TEST_CONTAINS && test <= SLIST_TEST_NOTSTARTSWITH))
		return NULL;
	rule = &hostCacheMasks[hostCacheMaskCount++];
	rule->field = (enum hostfield_e)field;
	rule->test = (enum hostcachetest_e)test;
	rule->combine_or = ((int)mask & 512) != 0;
	hostCacheViewActive = true;
	hostCacheViewDirty = true;
	return rule;
}

static void PF_sethostcachemaskstring(void)
{
	struct hostcachemask_s *rule = HostCache_AddMask();
	const char *text = G_STRING(OFS_PARM2);
	double number;

	if (!rule)
		return;
	q_strlcpy(rule->text, text, sizeof(rule->text));
	number = strtod(text, NULL);
	rule->number = (number >= INT_MIN && number <= INT_MAX) ? (int)number : 0;
}

static void PF_sethostcachemasknumber(void)
{
	struct hostcachemask_s *rule;
	float number = G_FLOAT(OFS_PARM2);

	if (!((double)number >= INT_MIN && (double)number <= INT_MAX))
		return;
	rule = HostCache_AddMask();
	if (!rule)
		return;
	rule->number = (int)number;
	rule->text[0] = 0;
}

static qboolean HostCache_TestMask(const hostcache_t *host, const struct hostcachemask_s *rule)
{
	const char *text;
	int number, order;

	switch (rule->field)
	{
	case SLKEY_NUMPLAYERS:
	case SLKEY_MAXPLAYERS:
		number = rule->field == SLKEY_NUMPLAYERS ? host->users : host->maxusers;
		if (rule->test == SLIST_TEST_CONTAINS)
			return (number & rule->number) != 0;
		if (rule->test == SLIST_TEST_NOTCONTAIN)
			return (number & rule->number) == 0;
		order = (number > rule->number) - (number < rule->number);
		break;
	default:
		switch (rule->field)
		{
		case SLKEY_NAME: text = host->name; break;
		case SLKEY_ADDRESS: text = host->cname; break;
		case SLKEY_GAMEDIR: text = host->gamedir; break;
		case SLKEY_MAP: text = host->map; break;
		default: return false;
		}
		switch (rule->test)
		{
		case SLIST_TEST_CONTAINS: return !*rule->text || q_strcasestr(text, rule->text) != NULL;
		case SLIST_TEST_NOTCONTAIN: return *rule->text && q_strcasestr(text, rule->text) == NULL;
		case SLIST_TEST_STARTSWITH: return q_strncasecmp(text, rule->text, strlen(rule->text)) == 0;
		case SLIST_TEST_NOTSTARTSWITH: return q_strncasecmp(text, rule->text, strlen(rule->text)) != 0;
		default: order = q_strcasecmp(text, rule->text); break;
		}
		break;
	}

	switch (rule->test)
	{
	case SLIST_TEST_LESSEQUAL: return order <= 0;
	case SLIST_TEST_LESS: return order < 0;
	case SLIST_TEST_STARTSWITH:
	case SLIST_TEST_EQUAL: return order == 0;
	case SLIST_TEST_GREATER: return order > 0;
	case SLIST_TEST_GREATEREQUAL: return order >= 0;
	case SLIST_TEST_NOTSTARTSWITH:
	case SLIST_TEST_NOTEQUAL: return order != 0;
	default: return false;
	}
}

static int CompareSortServers (const void *va, const void *vb)
{
	size_t idx1 = *(const size_t*)va;
	size_t idx2 = *(const size_t*)vb;
	int r;
	switch(serversort_field)
	{
	case SLKEY_NUMPLAYERS:
		if (hostcache[idx1].users == hostcache[idx2].users)
			r = 0;
		else r = (hostcache[idx1].users>hostcache[idx2].users)?1:-1;
		break;
	case SLKEY_MAXPLAYERS:
		if (hostcache[idx1].maxusers == hostcache[idx2].maxusers)
			r = 0;
		else r = (hostcache[idx1].maxusers>hostcache[idx2].maxusers)?1:-1;
		break;
	case SLKEY_ADDRESS:
		r = strcmp(hostcache[idx1].cname, hostcache[idx2].cname);
		break;
	case SLKEY_GAMEDIR:
		r = strcmp(hostcache[idx1].gamedir, hostcache[idx2].gamedir);
		break;
	case SLKEY_MAP:
		r = strcmp(hostcache[idx1].map, hostcache[idx2].map);
		break;
	default:
	case SLKEY_NAME:
		r = strcmp(hostcache[idx1].name, hostcache[idx2].name);
		break;
	}
	if (serversort_descending)
		r = -r;
	return r;
}
static void HostCache_RebuildView(void)
{
	size_t i, j;
	hostCacheSortCount = 0;
	for (i = 0; i < hostCacheCount; i++)
	{
		qboolean visible = true;
		for (j = 0; j < hostCacheMaskCount; j++)
		{
			const struct hostcachemask_s *rule = &hostCacheMasks[j];
			qboolean match = HostCache_TestMask(&hostcache[i], rule);
			visible = rule->combine_or ? visible || match : visible && match;
		}
		if (visible)
			hostCacheSort[hostCacheSortCount++] = i;
	}
	qsort(hostCacheSort, hostCacheSortCount, sizeof(hostCacheSort[0]), CompareSortServers);
	hostCacheSourceCount = hostCacheCount;
	hostCacheViewDirty = false;
}

static void PF_resorthostcache(void)
{
	hostCacheViewActive = true;
	HostCache_RebuildView();
}
static void PF_sethostcachesort(void)
{
	float field = G_FLOAT(OFS_PARM0);
	if (field >= SLKEY_NAME && field <= SLKEY_MAXPLAYERS)
		serversort_field = (enum hostfield_e)field;
	serversort_descending = G_FLOAT(OFS_PARM1) != 0;
	hostCacheViewDirty = true;
}

static void PF_refreshhostcache(void)
{
	hostCacheViewDirty = true;
	slistSilent = true;
	slistScope = SLIST_INTERNET;
	NET_Slist_f();
}
static void PF_gethostcacheindexforkey(void)
{
	const char *key = G_STRING(OFS_PARM0);
	enum hostfield_e r = SLKEY_INVALID;
	     if (!strcmp(key, "cname"))		r = SLKEY_ADDRESS;
//	else if (!strcmp(key, "ping"))		r = SLKEY_PING;
//	else if (!strcmp(key, "game"))		r = SLKEY_PROTONAME;
	else if (!strcmp(key, "mod"))		r = SLKEY_GAMEDIR;
	else if (!strcmp(key, "map"))		r = SLKEY_MAP;
	else if (!strcmp(key, "name"))		r = SLKEY_NAME;
//	else if (!strcmp(key, "qcstatus"))	r = SLKEY_QCSTATUS;
//	else if (!strcmp(key, "players"))	r = SLKEY_PLAYERS;
	else if (!strcmp(key, "maxplayers"))r = SLKEY_MAXPLAYERS;
	else if (!strcmp(key, "numplayers"))r = SLKEY_NUMPLAYERS;
//	else if (!strcmp(key, "numbots"))	r = SLKEY_NUMBOTS;
//	else if (!strcmp(key, "numhumans"))	r = SLKEY_NUMHUMANS;
//	else if (!strcmp(key, "freeslots"))	r = SLKEY_FREESLOTS;
//	else if (!strcmp(key, "protocol"))	r = SLKEY_PROTOVER;
//	else if (!strcmp(key, "category"))	r = SLKEY_CATEGORY;
//	else if (!strcmp(key, "isfavorite"))r = SLKEY_ISFAVORITE;
	G_FLOAT(OFS_RETURN) = r;
}
//static void PF_addwantedhostcachekey(void){G_VECTORSET(OFS_RETURN, 0,0,0);}
static void PF_getextresponse(void)
{
	// FTEQW also returns an empty string without an extResponse queue.
	G_INT(OFS_RETURN) = 0;
}

static void PF_netaddress_resolve(void)
{
	const char *address = G_STRING(OFS_PARM0);
	float port = qcvm->argc > 1 ? G_FLOAT(OFS_PARM1) : 0;
	net_endpoint_t endpoint;
	char result[MAX_SERVER_ADDRESS_LEN];

	G_INT(OFS_RETURN) = 0;
	if (!(port >= 0 && port <= 65535) ||
		!NET_ParseEndpoint(address, port >= 1 ? (int)port : 1, &endpoint))
		return;

	if (endpoint.kind == NET_HOST_DNS)
	{
		struct addrinfo hints = {0}, *resolved;
		int error;

		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_DGRAM;
		hints.ai_protocol = IPPROTO_UDP;
		if (getaddrinfo(endpoint.host, NULL, &hints, &resolved))
			return;
		error = getnameinfo(resolved->ai_addr, resolved->ai_addrlen,
			endpoint.host, sizeof(endpoint.host), NULL, 0, NI_NUMERICHOST);
		endpoint.kind = resolved->ai_family == AF_INET6 ? NET_HOST_IPV6 : NET_HOST_IPV4;
		freeaddrinfo(resolved);
		if (error)
			return;
	}

	if (NET_FormatEndpoint(&endpoint, endpoint.port_explicit || port >= 1, result, sizeof(result)))
		G_INT(OFS_RETURN) = PR_MakeTempString(result);
}

// Async URI subsystem -- woods #uri

#define URIGET_ENABLED                 1
#define URIGET_MAX_BYTES               (1*1024*1024)
#define URIGET_CALLBACKS_PER_FRAME     6
#define URIGET_MAX_ACTIVE              32
#define URIGET_INSECURE                0

typedef struct uri_request_s {
    char url[2048];
    float id;
    char mimetype[256];
    char *postdata;
    size_t postlen;
    int use_strbuf;
    int strbuf_id;
    qcvm_t *target_qcvm;
    struct uri_request_s *next;
} uri_request_t;

typedef struct uri_response_s {
    char *data;
    size_t size;
    size_t capacity;
    long http_status;
    char content_type[256];

    float id;
    qcvm_t *target_qcvm;
    int ok;
    struct uri_response_s *next;
} uri_response_t;

static SDL_Thread *uri_worker_thread = NULL;
static SDL_Mutex     *uri_pending_mtx   = NULL;
static SDL_Condition *uri_pending_cv    = NULL;
static SDL_Mutex     *uri_completed_mtx = NULL;

static uri_request_t  *pending_head   = NULL;
static uri_request_t  *pending_tail   = NULL;
static uri_response_t *completed_head = NULL;
static uri_response_t *completed_tail = NULL;

static volatile int uri_worker_running = 0;
static int active_uri_requests = 0;

static void enqueue_request(uri_request_t *r) {
    SDL_LockMutex(uri_pending_mtx);
    if (!pending_tail) {
        pending_head = pending_tail = r;
    } else {
        pending_tail->next = r;
        pending_tail = r;
    }
    r->next = NULL;
    SDL_SignalCondition(uri_pending_cv);
    SDL_UnlockMutex(uri_pending_mtx);
}

static uri_request_t *dequeue_request_blocking(void) {
    uri_request_t *r = NULL;
    SDL_LockMutex(uri_pending_mtx);
    while (uri_worker_running && pending_head == NULL) {
        SDL_WaitCondition(uri_pending_cv, uri_pending_mtx);
    }
    if (!uri_worker_running) {
        SDL_UnlockMutex(uri_pending_mtx);
        return NULL;
    }
    r = pending_head;
    if (r) {
        pending_head = r->next;
        if (!pending_head) pending_tail = NULL;
        r->next = NULL;
    }
    SDL_UnlockMutex(uri_pending_mtx);
    return r;
}

static void enqueue_completed(uri_response_t *res) {
    SDL_LockMutex(uri_completed_mtx);
    if (!completed_tail) {
        completed_head = completed_tail = res;
    } else {
        completed_tail->next = res;
        completed_tail = res;
    }
    res->next = NULL;
    SDL_UnlockMutex(uri_completed_mtx);
}

static uri_response_t *dequeue_completed(void) {
    uri_response_t *r = NULL;
    SDL_LockMutex(uri_completed_mtx);
    r = completed_head;
    if (r) {
        completed_head = r->next;
        if (!completed_head) completed_tail = NULL;
        r->next = NULL;
    }
    SDL_UnlockMutex(uri_completed_mtx);
    return r;
}

static size_t URI_WriteCallback(void *contents, size_t size, size_t nmemb, void *userp) {
    size_t realsize = size * nmemb;
    uri_response_t *response = (uri_response_t *)userp;
    if (response->size + realsize > (size_t)URIGET_MAX_BYTES) {
        Con_Printf("URI: response exceeds URIGET_MAX_BYTES (%d bytes)\n", (int)URIGET_MAX_BYTES);
        return 0;
    }
    if (response->size + realsize + 1 > response->capacity) {
        size_t newcap = response->capacity ? response->capacity * 2 : 1024;
        if (newcap < response->size + realsize + 1)
            newcap = response->size + realsize + 1024;
        char *ndata = (char *)realloc(response->data, newcap);
        if (!ndata) {
            Con_Printf("URI_WriteCallback: Out of memory\n");
            return 0;
        }
        response->data = ndata;
        response->capacity = newcap;
    }
    memcpy(response->data + response->size, contents, realsize);
    response->size += realsize;
    response->data[response->size] = 0;
    return realsize;
}

static size_t URI_HeaderCallback(char *buffer, size_t size, size_t nitems, void *userdata) {
    size_t realsize = size * nitems;
    uri_response_t *response = (uri_response_t *)userdata;
    if (realsize > 13 && !q_strncasecmp(buffer, "content-type:", 13)) {
        const char *start = buffer + 13;
        while (*start == ' ' || *start == '\t') start++;
        size_t len = realsize - (size_t)(start - buffer);
        if (len > 0) {
            if (len >= sizeof(response->content_type))
                len = sizeof(response->content_type) - 1;
            memcpy(response->content_type, start, len);
            response->content_type[len] = 0;
            char *end = response->content_type + len - 1;
            while (end >= response->content_type && (*end == '\r' || *end == '\n')) {
                *end = 0;
                --end;
            }
        }
    }
    return realsize;
}

static void URI_PerformCurl(const uri_request_t *req, uri_response_t *out) {
    CURL *curl = curl_easy_init();
    if (!curl) {
        Con_Printf("URI_PerformCurl: Failed to initialize curl\n");
        out->ok = 0;
        out->http_status = 0;
        return;
    }
    curl_easy_setopt(curl, CURLOPT_URL, req->url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, URI_WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, URI_HeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, out);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 10L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ENGINE_NAME_AND_VER);
#if CURL_AT_LEAST_VERSION(7, 85, 0)
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
#if URIGET_INSECURE
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
#endif
    struct curl_slist *headers = NULL;
    if (req->mimetype[0] && req->postdata && req->postlen > 0) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req->postdata);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)req->postlen);
        char ctbuf[512];
        q_snprintf(ctbuf, sizeof(ctbuf), "Content-Type: %s", req->mimetype);
        headers = curl_slist_append(headers, ctbuf);
        headers = curl_slist_append(headers, "Expect:");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }
    CURLcode res = NET_CurlEasyPerform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    out->http_status = code;
    if (!out->content_type[0]) {
        q_strlcpy(out->content_type, "application/octet-stream", sizeof(out->content_type));
    }
    out->ok = (res == CURLE_OK && code >= 200 && code < 300) ? 1 : 0;
    if (headers) curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
}

static int URI_Worker(void *unused) {
    (void)unused;
    while (uri_worker_running) {
        uri_request_t *req = dequeue_request_blocking();
        if (!req) continue;
        uri_response_t *resp = (uri_response_t *)calloc(1, sizeof(uri_response_t));
        if (!resp) {
            Con_Printf("URI_Worker: out of memory\n");
            SDL_LockMutex(uri_pending_mtx);
            active_uri_requests--;
            SDL_UnlockMutex(uri_pending_mtx);
            if (req->postdata) free(req->postdata);
            free(req);
            continue;
        }
        resp->id = req->id;
        resp->target_qcvm = req->target_qcvm;
        resp->content_type[0] = 0;
        resp->data = NULL;
        resp->size = 0;
        resp->capacity = 0;
        URI_PerformCurl(req, resp);
        if (req->postdata) free(req->postdata);
        free(req);
        enqueue_completed(resp);
        SDL_LockMutex(uri_pending_mtx);
        active_uri_requests--;
        SDL_UnlockMutex(uri_pending_mtx);
    }
    return 0;
}

static void URI_DispatchToQC(uri_response_t *r) {
    qcvm_t *old = qcvm;
    if (r->target_qcvm && r->target_qcvm->extfuncs.URI_Get_Callback) {
        PR_SwitchQCVM(r->target_qcvm);
        /* fteextensions.qc: URI_Get_Callback(id, responsecode, resourcebody, resourcebytes) */
        G_FLOAT(OFS_PARM0) = r->id;
        /* Use HTTP status; map transport failure to a negative code (DP-style). */
        {
            float responsecode = (float)r->http_status;
            if (!r->ok && r->http_status == 0 && (!r->data || r->size == 0)) {
                responsecode = -1.0f; /* libcurl/transport failure */
            }
            G_FLOAT(OFS_PARM1) = responsecode;
        }
        /* resourcebody = full response body (NOT the content-type). */
        G_INT  (OFS_PARM2) = PR_MakeTempString(r->data ? r->data : "");
        /* resourcebytes = exact byte count. */
        G_INT  (OFS_PARM3) = (int)r->size;
        PR_ExecuteProgram(r->target_qcvm->extfuncs.URI_Get_Callback);
        PR_SwitchQCVM(old);
    } else {
        Con_Printf("URI_DispatchToQC: no callback available\n");
    }
}

static qboolean URI_EnsureStarted(void) {
    if (uri_worker_running)
        return true;
    if (!uri_pending_mtx)
        uri_pending_mtx = SDL_CreateMutex();
    if (!uri_completed_mtx)
        uri_completed_mtx = SDL_CreateMutex();
    if (!uri_pending_cv)
        uri_pending_cv = SDL_CreateCondition();
    if (!uri_pending_mtx || !uri_completed_mtx || !uri_pending_cv) {
        Con_Printf("URI_Init: SDL mutex/cond init failed\n");
        return false;
    }
    uri_worker_running = 1;
    uri_worker_thread = SDL_CreateThread(URI_Worker, "uri_worker", NULL);
    if (!uri_worker_thread) {
        Con_Printf("URI_Init: failed to start worker thread\n");
        uri_worker_running = 0;
        return false;
    }
    return true;
}

void URI_Init(void) {
    /* Worker thread and sync primitives are created lazily on first uri_get call. */
}

void URI_Shutdown(void) {
    if (uri_worker_running) {
        SDL_LockMutex(uri_pending_mtx);
        uri_worker_running = 0;
        SDL_BroadcastCondition(uri_pending_cv);
        SDL_UnlockMutex(uri_pending_mtx);
        if (uri_worker_thread) {
            SDL_WaitThread(uri_worker_thread, NULL);
            uri_worker_thread = NULL;
        }
    }
    if (uri_pending_mtx) {
        SDL_LockMutex(uri_pending_mtx);
        uri_request_t *rq = pending_head;
        while (rq) {
            uri_request_t *n = rq->next;
            if (rq->postdata) free(rq->postdata);
            free(rq);
            rq = n;
        }
        pending_head = pending_tail = NULL;
        SDL_UnlockMutex(uri_pending_mtx);
    }
    if (uri_completed_mtx) {
        SDL_LockMutex(uri_completed_mtx);
        uri_response_t *rs = completed_head;
        while (rs) {
            uri_response_t *n = rs->next;
            if (rs->data) free(rs->data);
            free(rs);
            rs = n;
        }
        completed_head = completed_tail = NULL;
        SDL_UnlockMutex(uri_completed_mtx);
    }
    if (uri_pending_cv)  { SDL_DestroyCondition(uri_pending_cv); uri_pending_cv = NULL; }
    if (uri_pending_mtx) { SDL_DestroyMutex(uri_pending_mtx); uri_pending_mtx = NULL; }
    if (uri_completed_mtx){ SDL_DestroyMutex(uri_completed_mtx); uri_completed_mtx = NULL; }
}

void URI_Frame(void) {
    if (!uri_completed_mtx)
        return;
    int budget = URIGET_CALLBACKS_PER_FRAME;
    if (budget < 1) budget = 1;
    for (int i = 0; i < budget; ++i) {
        uri_response_t *r = dequeue_completed();
        if (!r) break;
        URI_DispatchToQC(r);
        if (r->data) free(r->data);
        free(r);
    }
}

static void PF_uri_get(void) {
    const char *url      = G_STRING(OFS_PARM0);
    float id             = G_FLOAT(OFS_PARM1);
    const char *mimetype = (qcvm->argc >= 3) ? G_STRING(OFS_PARM2) : "";
    const char *postdata = (qcvm->argc >= 4) ? G_STRING(OFS_PARM3) : "";
    int strbufid         = (qcvm->argc >= 5) ? (int)G_FLOAT(OFS_PARM4) : 0;
    G_FLOAT(OFS_RETURN) = 0;
#if URIGET_ENABLED
    (void)0;
#else
    Con_Printf("uri_get: disabled by build-time flag\n");
    return;
#endif
    if (!url || !url[0]) {
        Con_Printf("PF_uri_get: empty URL\n");
        return;
    }
    if (!URI_EnsureStarted()) {
        return;
    }
    SDL_LockMutex(uri_pending_mtx);
    if (active_uri_requests >= URIGET_MAX_ACTIVE) {
        SDL_UnlockMutex(uri_pending_mtx);
        Con_Printf("PF_uri_get(\"%s\",%g): too many in-flight downloads (>%d)\n",
                   url, id, (int)URIGET_MAX_ACTIVE);
        return;
    }
    active_uri_requests++;
    SDL_UnlockMutex(uri_pending_mtx);
    uri_request_t *req = (uri_request_t *)calloc(1, sizeof(uri_request_t));
    if (!req) {
        SDL_LockMutex(uri_pending_mtx);
        active_uri_requests--;
        SDL_UnlockMutex(uri_pending_mtx);
        Con_Printf("PF_uri_get: out of memory\n");
        return;
    }
    q_strlcpy(req->url, url, sizeof(req->url));
    req->id = id;
    q_strlcpy(req->mimetype, mimetype ? mimetype : "", sizeof(req->mimetype));
    req->target_qcvm = qcvm;
    req->use_strbuf = (strbufid != 0);
    req->strbuf_id = strbufid;
    if (req->mimetype[0] && postdata && postdata[0]) {
        if (postdata[0] == '@') {
            /* File payload mode: read a game file beyond the QC string limit.
               Apply the QC file policy to both the requested and resolved paths. */
            const char *rel = postdata + 1;
            fshandle_t f;
            size_t flen;
            int open_rc = COM_QCOpenRead(rel, qcvm == &sv.qcvm, &f, &flen);

            if (open_rc <= 0) {
                SDL_LockMutex(uri_pending_mtx);
                active_uri_requests--;
                SDL_UnlockMutex(uri_pending_mtx);
                free(req);
                if (open_rc < 0)
                    Con_Printf("PF_uri_get: Access denied for payload file \"%s\"\n", rel);
                else
                    Con_Printf("PF_uri_get: cannot open payload file \"%s\"\n", rel);
                return;
            }
            if (flen > (size_t)URIGET_MAX_BYTES) {
                Con_Printf("PF_uri_get: file payload exceeds URIGET_MAX_BYTES, truncating\n");
                flen = URIGET_MAX_BYTES;
            }
            req->postdata = (char *)malloc(flen + 1);
            if (!req->postdata) {
                FS_fclose(&f);
                SDL_LockMutex(uri_pending_mtx);
                active_uri_requests--;
                SDL_UnlockMutex(uri_pending_mtx);
                free(req);
                Con_Printf("PF_uri_get: out of memory for file POST body\n");
                return;
            }
            size_t rd = FS_fread(req->postdata, 1, flen, &f);
            FS_fclose(&f);
            req->postlen = rd;
            req->postdata[rd] = 0;
            Con_DPrintf("PF_uri_post(file:%s,%g) bytes=%d\n",
                        rel, req->id, (int)rd);
        } else {
            /* Normal string payload from QC */
            size_t len = strlen(postdata);
            if (len > (size_t)URIGET_MAX_BYTES) {
                Con_Printf("PF_uri_get: POST body exceeds URIGET_MAX_BYTES, truncating\n");
                len = (size_t)URIGET_MAX_BYTES;
            }
            req->postdata = (char *)malloc(len + 1);
            if (!req->postdata) {
                SDL_LockMutex(uri_pending_mtx);
                active_uri_requests--;
                SDL_UnlockMutex(uri_pending_mtx);
                free(req);
                Con_Printf("PF_uri_get: out of memory for POST body\n");
                return;
            }
            memcpy(req->postdata, postdata, len);
            req->postdata[len] = 0;
            req->postlen = len;
        }
    }
    enqueue_request(req);
    if (req->mimetype[0]) {
        /* Note: file mode already logged above; keep this for normal payloads */
        Con_DPrintf("PF_uri_post(%s,%g)\n", req->url, req->id);
    }
    else
        Con_DPrintf("PF_uri_get(%s,%g)\n", req->url, req->id);
    G_FLOAT(OFS_RETURN) = 1;
}

// FTE's getentitytoken uses QC token rules, rather than the map loader's
// legacy escape conversion. Consume the whole token even when it is truncated.
static const char *PR_EntityToken(const char *data, char *out, size_t capacity)
{
	size_t length = 0;
	int c, previous = 0;

	out[0] = 0;
	if (!data)
		return NULL;
	for (;;)
	{
		while (*data && strchr(" \t\r\n\v", *data))
			data++;
		if (data[0] == '/' && data[1] == '/')
		{
			while (*data && *data != '\n')
				data++;
		}
		else if (data[0] == '/' && data[1] == '*')
		{
			data += 2;
			while (*data && !(data[0] == '*' && data[1] == '/'))
				data++;
			if (*data)
				data += 2;
		}
		else
			break;
	}
	if (!*data)
		return NULL;

	if (*data == '"')
	{
		data++;
		while ((c = (unsigned char)*data) != 0)
		{
			data++;
			if (c == '"')
				break;
			if (c == '\\')
			{
				switch (*data)
				{
				case '"': case '\\': c = *data++; break;
				case 'n': c = '\n'; data++; break;
				case 'r': c = '\r'; data++; break;
				case 't': c = '\t'; data++; break;
				default: break; // preserve unknown escape sequences
				}
			}
			else if ((c == '\n' || c == '\r') && previous == '"')
				break; // FTE compatibility with legacy wad paths ending in \"
			if (length + 1 < capacity)
				out[length++] = c;
			previous = c;
		}
	}
	else if (strchr("{}()':,", *data))
		out[length++] = *data++;
	else
	{
		while (*data && !strchr(" \t\r\n\v{}()':,\"", *data))
		{
			if (length + 1 < capacity)
				out[length++] = *data;
			data++;
		}
	}
	out[length] = 0;
	return data;
}

static const char *csqcmapentitydata;
static char *csqcmapentitystring;
static void PF_cs_getentitytoken(void)
{
	if (qcvm->argc)
	{
		const char *input = G_STRING(OFS_PARM0);
		// Copy before freeing the previous source: input can be a QC tempstring.
		char *copy = *input ? strdup(input) : NULL;
		if (*input && !copy)
			Sys_Error("getentitytoken: out of memory");
		free(csqcmapentitystring);
		csqcmapentitystring = copy;
		csqcmapentitydata = copy ? copy : (qcvm->worldmodel ? qcvm->worldmodel->entities : NULL);
		G_INT(OFS_RETURN) = 0;
		return;
	}

	{
		char *token = PR_GetTempString();
		csqcmapentitydata = PR_EntityToken(csqcmapentitydata, token, STRINGTEMP_LENGTH);
		G_INT(OFS_RETURN) = csqcmapentitydata ? PR_SetEngineString(token) : 0;
	}
}

static void PF_m_setmodel(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	const char *newmodel = G_STRING(OFS_PARM1);

	int modelindex = PR_MenuModelIndexForName(newmodel, false);
	qmodel_t *model = PR_MenuModelForIndex(modelindex);
	if (!model)
		modelindex = 0;	//don't leave a positive but unusable handle on the entity
	int model_ofs = ED_FindFieldOffset("model");
	eval_t *emodel = GetEdictFieldValue(ed, model_ofs);
	ddef_t *dmodelindex = ED_FindField("modelindex");
	eval_t *emins = GetEdictFieldValue(ed, ED_FindFieldOffset("mins"));
	eval_t *emaxs = GetEdictFieldValue(ed, ED_FindFieldOffset("maxs"));
	if (emodel)
	{
		emodel->_int = PR_SetEngineString(model?model->name:"");
		PR_InvalidateFindField (qcvm, model_ofs);
	}
	if (dmodelindex && (dmodelindex->type & ~DEF_SAVEGLOBAL) == ev_float)
	{	//so frameforname(ent.modelindex, ...) works, as it does in fte
		eval_t *emodelindex = GetEdictFieldValue(ed, dmodelindex->ofs);
		if (emodelindex)
			emodelindex->_float = modelindex;
	}
	if (emins)
	{
		if (model)
		{
			VectorCopy(model->mins, emins->vector);
		}
		else
		{
			VectorCopy(vec3_origin, emins->vector);
		}
	}
	if (emaxs)
	{
		if (model)
		{
			VectorCopy(model->maxs, emaxs->vector);
		}
		else
		{
			VectorCopy(vec3_origin, emaxs->vector);
		}
	}
}
static void PF_cs_getmodelindex(void)
{
	const char *name = G_STRING(OFS_PARM0);
	qboolean queryonly = (qcvm->argc > 1) && G_FLOAT(OFS_PARM1);
	G_FLOAT(OFS_RETURN) = CL_ModelIndexForName(name, queryonly);
}
static void PF_m_getmodelindex(void)
{
	const char *name = G_STRING(OFS_PARM0);
	qboolean queryonly = (qcvm->argc > 1) && G_FLOAT(OFS_PARM1);
	G_FLOAT(OFS_RETURN) = PR_MenuModelIndexForName(name, queryonly);
}
static void PF_m_precache_model(void)
{
	const char *modname = G_STRING(OFS_PARM0);
	G_INT(OFS_RETURN) = G_INT(OFS_PARM0);
	PR_MenuModelIndexForName(modname, false);
}
entity_t *CL_NewTempEntity (void);
extern int num_temp_entities;
static byte PR_CSQCApplyColormod(byte base, float scale)
{
	float value = base * scale;

	if (!isfinite(value))
		return 0;
	return (byte)CLAMP(0.0f, value, 255.0f);
}
static void PR_CSQC_ApplyAttachment(entity_t *e, float parent[3][4])
{
	float local[3][4], world[3][4];
	vec3_t forward, up;
	qboolean alias = e->model->type == mod_alias;
	int i, j;

	R_EntityTransformMatrix(e->origin, e->angles, alias, ENTSCALE_DECODE(e->netstate.scale), local);
	if (e->csqc_renderflags & CSQC_RENDER_AXIS)
		for (i = 0; i < 3; i++)
			for (j = 0; j < 3; j++)
				local[i][j] = e->csqc_axis[j][i];

	R_ConcatTransforms(parent, local, world);
	for (i = 0; i < 3; i++)
	{
		e->origin[i] = world[i][3];
		forward[i] = world[i][0];
		up[i] = world[i][2];
	}
	VectorAngles(forward, up, e->angles);
	if (alias)
	{
		// Keep the tag's basis (and scale) for the alias renderer.
		e->angles[PITCH] = -e->angles[PITCH];
		e->csqc_renderflags |= CSQC_RENDER_AXIS;
		for (i = 0; i < 3; i++)
			for (j = 0; j < 3; j++)
				e->csqc_axis[i][j] = world[j][i];
		e->netstate.scale = ENTSCALE_DEFAULT;
	}
}

static void PR_addentity_internal(edict_t *ed)	//adds a csqc entity into the scene.
{
	qmodel_t *model = PR_GetVMModel(ed->v.modelindex);

	if (model)
	{
		eval_t *parent = GetEdictFieldValue(ed, qcvm->extfields.tag_entity);
		qboolean attached = parent && parent->edict;
		float transform[3][4];
		unsigned int inherited = 0;
		entity_t *e;

		if (attached)
		{
			R_EntityTransformMatrix(vec3_origin, vec3_origin, false, 1, transform);
			if (!PR_ApplyTagParents(ed, transform, &inherited))
				return;
		}
		e = CL_NewTempEntity();
		if (e)
		{
			eval_t *frame2 = GetEdictFieldValue(ed, qcvm->extfields.frame2);
			eval_t *lerpfrac = GetEdictFieldValue(ed, qcvm->extfields.lerpfrac);
			eval_t *frame1time = GetEdictFieldValue(ed, qcvm->extfields.frame1time);
			eval_t *frame2time = GetEdictFieldValue(ed, qcvm->extfields.frame2time);
			eval_t *colormod = GetEdictFieldValue(ed, qcvm->extfields.colormod);
			eval_t *glowmod = GetEdictFieldValue(ed, qcvm->extfields.glowmod);
			eval_t *drawflags = GetEdictFieldValue(ed, qcvm->extfields.drawflags);
			eval_t *abslight = GetEdictFieldValue(ed, qcvm->extfields.abslight);
			eval_t *alpha = GetEdictFieldValue(ed, qcvm->extfields.alpha);
			eval_t *scale = GetEdictFieldValue(ed, qcvm->extfields.scale);
			unsigned int rf = PR_EntityRenderFlags(ed) | inherited;
			eval_t *netnum = GetEdictFieldValue(ed, qcvm->extfields.entnum);
			e->csqc_scene_key = netnum && netnum->_float >= 1 && netnum->_float < MAX_EDICTS ?
				(int)netnum->_float : -NUM_FOR_EDICT(ed);

			VectorCopy(ed->v.origin, e->origin);
			VectorCopy(ed->v.angles, e->angles);
			e->model = model;
			e->skinnum = ed->v.skin;
			if (colormod && (colormod->vector[0]||colormod->vector[1]||colormod->vector[2]))
			{
				e->netstate.colormod[0] = PR_CSQCApplyColormod(e->netstate.colormod[0], colormod->vector[0]);
				e->netstate.colormod[1] = PR_CSQCApplyColormod(e->netstate.colormod[1], colormod->vector[1]);
				e->netstate.colormod[2] = PR_CSQCApplyColormod(e->netstate.colormod[2], colormod->vector[2]);
			}
			if (glowmod && (glowmod->vector[0] || glowmod->vector[1] || glowmod->vector[2]))
			{
				int i;
				for (i = 0; i < 3; i++)
					e->netstate.glowmod[i] = PR_CSQCApplyColormod(32, glowmod->vector[i]);
			}
			if (drawflags && isfinite(drawflags->_float))
				e->netstate.drawflags = (byte)CLAMP(0.0f, drawflags->_float, 255.0f);
			if (abslight && isfinite(abslight->_float))
				e->netstate.abslight = PR_CSQCApplyColormod(255, abslight->_float);
			e->alpha = alpha?ENTALPHA_ENCODE(alpha->_float):ENTALPHA_DEFAULT;
			if (scale)
				e->netstate.scale = ENTSCALE_ENCODE(scale->_float);

			//can't exactly use currentpose/previous pose, as we don't know them.
			e->lerpflags = LERP_EXPLICIT|LERP_RESETANIM|LERP_RESETMOVE;
			e->frame = ed->v.frame;
			e->lerp.snap.frame2 = frame2?frame2->_float:0;
			e->lerp.snap.lerpfrac = lerpfrac?lerpfrac->_float:0;
			e->lerp.snap.lerpfrac = q_max(0.f, e->lerp.snap.lerpfrac);
			e->lerp.snap.lerpfrac = q_min(1.f, e->lerp.snap.lerpfrac);
			e->lerp.snap.time[0] = frame1time?frame1time->_float:0;
			e->lerp.snap.time[1] = frame2time?frame2time->_float:0;

			if (rf & RF_VIEWMODEL)
				e->eflags |= EFLAGS_VIEWMODEL;
			if (rf & RF_EXTERNALMODEL)
				e->eflags |= EFLAGS_EXTERIORMODEL;
			if (rf & RF_ADDITIVE)
				e->effects |= EF_ADDITIVE;
			if (rf & RF_NOSHADOW)
				e->effects |= EF_NOSHADOW;
			if (rf & RF_WEIRDFRAMETIMES)
			{
				e->lerp.snap.time[0] = qcvm->time - e->lerp.snap.time[0];
				e->lerp.snap.time[1] = qcvm->time - e->lerp.snap.time[1];
			}

			if (rf & RF_DEPTHHACK)
				e->csqc_renderflags |= CSQC_RENDER_DEPTHHACK;
			if (rf & RF_FIRSTPERSON)
				e->csqc_renderflags |= CSQC_RENDER_FIRSTPERSON;
			if (rf & RF_USEAXIS)
			{
				float *forward = pr_global_struct->v_forward;
				float *right = pr_global_struct->v_right;
				float *up = pr_global_struct->v_up;
				vec3_t cross;
				float determinant;

				CrossProduct(right, up, cross);
				determinant = DotProduct(forward, cross);
				if (isfinite(determinant) && determinant != 0.0f)
				{
					e->csqc_renderflags |= CSQC_RENDER_AXIS;
					if (determinant > 0.0f)
						e->csqc_renderflags |= CSQC_RENDER_MIRRORED;
					VectorCopy(forward, e->csqc_axis[0]);
					VectorNegate(right, e->csqc_axis[1]);
					VectorCopy(up, e->csqc_axis[2]);
					e->netstate.scale = ENTSCALE_DEFAULT;
				}
			}
			if (attached)
				PR_CSQC_ApplyAttachment(e, transform);
		}
	}
}
static void PF_cs_removeentity(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	eval_t *netnum = GetEdictFieldValue(ed, qcvm->extfields.entnum);
	int i, keep = 0, key;
	if (ed == qcvm->edicts || ed->free || qcvm->nogameaccess)
		return;
	key = netnum && netnum->_float >= 1 && netnum->_float < MAX_EDICTS ?
		(int)netnum->_float : -NUM_FOR_EDICT(ed);
	for (i = 0; i < cl_numvisedicts; i++)
	{
		entity_t *vis = cl_visedicts[i];
		if (vis->csqc_scene_key == key ||
			(key > 0 && key < cl.num_entities && vis == &cl.entities[key]))
			continue;
		cl_visedicts[keep++] = vis;
	}
	cl_numvisedicts = keep;
}

static void PF_cs_pushmove(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	vec3_t move, amove;
	int savedself = pr_global_struct->self, savedother = pr_global_struct->other;
	qboolean moved = false;
	// Touch and blocked callbacks may overwrite the VM parameter registers.
	VectorCopy(G_VECTOR(OFS_PARM1), move);
	VectorCopy(G_VECTOR(OFS_PARM2), amove);
	if (!qcvm->nogameaccess && qcvm->worldmodel && ed != qcvm->edicts && !ed->free &&
		isfinite(move[0]) && isfinite(move[1]) && isfinite(move[2]) &&
		isfinite(amove[0]) && isfinite(amove[1]) && isfinite(amove[2]))
		moved = SV_PushDisplacement(ed, move, amove);
	pr_global_struct->self = savedself;
	pr_global_struct->other = savedother;
	G_FLOAT(OFS_RETURN) = moved;
}

static void PF_cs_removeinstant(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	size_t i;
	if (ed->free || ed == qcvm->edicts)
		return;
	// A subsequent network update must allocate a new edict if QC reuses this slot.
	for (i = 0; i < cl.ssqc_to_csqc_max; i++)
		if (cl.ssqc_to_csqc[i] == ed)
			cl.ssqc_to_csqc[i] = NULL;
	ED_Free(ed);
	ed->freetime = 0;
}

static void PF_cs_addentity(void)
{
	PR_addentity_internal(G_EDICT(OFS_PARM0));
}
static void PF_m_addentity(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);

	eval_t *emodel = GetEdictFieldValue(ed, ED_FindFieldOffset("model"));
	const char *modelname = emodel?PR_GetString(emodel->_int):"";
	qmodel_t *model = *modelname?Mod_ForName(modelname, false):NULL;

	if (model)
	{
		entity_t *e = CL_NewTempEntity();
		if (e)
		{
			eval_t *origin = GetEdictFieldValue(ed, qcvm->extfields.origin);
			eval_t *angles = GetEdictFieldValue(ed, qcvm->extfields.angles);
			eval_t *frame = GetEdictFieldValue(ed, qcvm->extfields.frame);
			eval_t *frame2 = GetEdictFieldValue(ed, qcvm->extfields.frame2);
			eval_t *lerpfrac = GetEdictFieldValue(ed, qcvm->extfields.lerpfrac);
			eval_t *frame1time = GetEdictFieldValue(ed, qcvm->extfields.frame1time);
			eval_t *frame2time = GetEdictFieldValue(ed, qcvm->extfields.frame2time);
			eval_t *skin = GetEdictFieldValue(ed, qcvm->extfields.skin);
			eval_t *alpha = GetEdictFieldValue(ed, qcvm->extfields.alpha);

			if (origin)
				VectorCopy(origin->vector, e->origin);
			if (angles)
				VectorCopy(angles->vector, e->angles);
			e->model = model;
			e->skinnum = skin?skin->_float:0;
			e->alpha = alpha?ENTALPHA_ENCODE(alpha->_float):ENTALPHA_DEFAULT;

			//can't exactly use currentpose/previous pose, as we don't know them.
			e->lerpflags = LERP_EXPLICIT|LERP_RESETANIM|LERP_RESETMOVE;
			e->frame = frame?frame->_float:0;
			e->lerp.snap.frame2 = frame2?frame2->_float:0;
			e->lerp.snap.lerpfrac = lerpfrac?lerpfrac->_float:0;
			e->lerp.snap.time[0] = frame1time?frame1time->_float:0;
			e->lerp.snap.time[1] = frame2time?frame2time->_float:0;
		}
	}
}
enum
{
	MASK_ENGINE		= 1<<0,
	MASK_VIEWMODEL	= 1<<1,
};
static void PF_cs_addentities(void)
{
	int mask = G_FLOAT(OFS_PARM0);
	int i;
	size_t count;

	edict_t		*ed;
	entity_t	*ent;	//spike -- moved into here
	eval_t		*ev;

	if (!mask)
		return;	//o.O

	if ((mask & MASK_ENGINE) && qcvm->worldmodel)
	{
		CL_UpdateTEnts();
		{
			const qboolean use_active = cl.active_entities_valid;
			const int count = use_active ? cl.num_active_entities : (cl.num_entities - 1);
			const qboolean check_eyecam = (cls.demoplayback && cl_demo_eyecam.value && cl.demo_eyecam_target > 0);
			int ai;
			for (ai = 0; ai < count; ai++)
			{
				i = use_active ? cl.active_entities[ai] : (ai + 1);
				if (ai + 8 < count)
				{
					int ahead = use_active ? cl.active_entities[ai + 8] : (ai + 9);
					Q_PREFETCH (&cl.entities[ahead].model);
				}
				ent = &cl.entities[i];
				if (!ent->model)
					continue;
				if (check_eyecam && i == cl.demo_eyecam_target)
					continue;
				if (cl_numvisedicts < cl_maxvisedicts)
					cl_visedicts[cl_numvisedicts++] = ent;
			}
		}
	}

	if (qcvm->extfields.drawmask >= 0)
	{	//walk the csqc entities to add those to the scene (if their drawmask matches our arg)
		for (count = qcvm->num_edicts-1, ed = EDICT_NUM(1); count --> 0; ed = NEXT_EDICT(ed))
		{
			if (ed->free)
				continue;
			ev = GetEdictFieldValue(ed, qcvm->extfields.drawmask);
			if ((int)ev->_float & mask)
			{	//its a candidate!
				ev = GetEdictFieldValue(ed, qcvm->extfields.predraw);
				if (ev && ev->function)
				{
					int oldself = pr_global_struct->self;
					pr_global_struct->self = EDICT_TO_PROG(ed);
					PR_ExecuteProgram(ev->function);
					pr_global_struct->self = oldself;
					if (ed->free || G_FLOAT(OFS_RETURN))
						continue;	//bummer...
				}
				PR_addentity_internal(ed);
			}
		}
	}

	if (mask & MASK_VIEWMODEL)
	{
		//default viewmodel. add it into the scene.
		if (r_drawviewmodel.value
			&& !chase_active.value
			&& cl.stats[STAT_HEALTH] > 0
			&& cl.viewent.model
			&& scr_viewsize.value < 130
			&& cl_numvisedicts < cl_maxvisedicts)
		{	//make sure its relevant
			cl_visedicts[cl_numvisedicts] = &cl.viewent;
			cl_numvisedicts++;
		}
	}
}
static void PF_cs_addlight(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	float radius = G_FLOAT(OFS_PARM1);
	float *rgb = G_VECTOR(OFS_PARM2);
	float stylevalue = (qcvm->argc > 3) ? G_FLOAT(OFS_PARM3) : 0;
	int style = 0;
//	const char *cubename = G_STRING(OFS_PARM4);
//	float pflags = G_FLOAT(OFS_PARM5);

	int key = 0;
	dlight_t *dl;

	G_FLOAT(OFS_RETURN) = -1;
	if (!isfinite(org[0]) || !isfinite(org[1]) || !isfinite(org[2]) ||
		!isfinite(radius) ||
		!isfinite(rgb[0]) || !isfinite(rgb[1]) || !isfinite(rgb[2]))
		return;
	if (isfinite(stylevalue) && (double)stylevalue >= INT_MIN && (double)stylevalue <= INT_MAX)
		style = (int)stylevalue;

	dl = CL_AllocDlight (key);
	dl->csqc_owned = true;
	VectorCopy(rgb, dl->color);
	VectorCopy (org,  dl->origin);
	dl->radius = radius;
	dl->minlight = 32;
	dl->die = cl.time+1;
	dl->decay = -1;	//die at end of frame.
	dl->style = style;
	G_FLOAT(OFS_RETURN) = dl - cl_dlights;
}

// A light that persists until the map changes (or dynamiclight_set changes its die time). Shares the dynamic light pool.
static void PF_cs_dynamiclight_spawnstatic(void)
{
	float *org = G_VECTOR(OFS_PARM0);
	float radius = G_FLOAT(OFS_PARM1);
	float *rgb = G_VECTOR(OFS_PARM2);
	dlight_t *dl;

	G_FLOAT(OFS_RETURN) = -1;
	if (!PF_EffectVector(org) || !(radius > 0 && radius <= 65535) ||
		!isfinite(rgb[0]) || !isfinite(rgb[1]) || !isfinite(rgb[2]))
		return;
	dl = CL_AllocStaticDlight ();
	if (!dl)
		return;
	dl->csqc_owned = true;
	VectorCopy(rgb, dl->color);
	VectorCopy(org, dl->origin);
	dl->radius = radius;
	dl->minlight = 32;
	dl->die = cl.time + 1e9f;
	dl->decay = 0;
	dl->style = 0;
	G_FLOAT(OFS_RETURN) = dl - cl_dlights;
}

static void PF_cl_addwantedhostcachekey(void)
{	//every key the browser knows about is always parsed, so there is nothing to request (fte's version is empty too).
}

enum
{
	QCLFIELD_ORIGIN = 0,
	QCLFIELD_COLOUR = 1,
	QCLFIELD_RADIUS = 2,
	QCLFIELD_FLAGS = 3,
	QCLFIELD_STYLE = 4,
	QCLFIELD_ANGLES = 5,
	QCLFIELD_FOV = 6,
	QCLFIELD_CORONA = 7,
	QCLFIELD_CORONASCALE = 8,
	QCLFIELD_CUBEMAPNAME = 9,
	QCLFIELD_AMBIENTSCALE = 10,
	QCLFIELD_DIFFUSESCALE = 11,
	QCLFIELD_SPECULARSCALE = 12,
	QCLFIELD_ROTATION = 13,
	QCLFIELD_DIETIME = 14,
	QCLFIELD_RGBDECAY = 15,
	QCLFIELD_RADIUSDECAY = 16,
	QCLFIELD_STYLESTRING = 17,
	QCLFIELD_NEARCLIP = 18
};

static void PF_cs_dynamiclight_get(void)
{
	float handle = G_FLOAT(OFS_PARM0);
	float field = G_FLOAT(OFS_PARM1);
	const dlight_t *dl;

	VectorClear(G_VECTOR(OFS_RETURN));
	if (!(handle >= 0 && handle < MAX_DLIGHTS))
	{
		if (field == -1)
			G_FLOAT(OFS_RETURN) = MAX_DLIGHTS;
		return;
	}
	if (!(field >= QCLFIELD_ORIGIN && field <= QCLFIELD_NEARCLIP))
		return;
	dl = &cl_dlights[(int)handle];
	if (qcvm->nogameaccess && !dl->csqc_owned)
		return;

	switch ((int)field)
	{
	case QCLFIELD_ORIGIN:
		VectorCopy(dl->origin, G_VECTOR(OFS_RETURN));
		break;
	case QCLFIELD_COLOUR:
		VectorCopy(dl->color, G_VECTOR(OFS_RETURN));
		break;
	case QCLFIELD_RADIUS:
		G_FLOAT(OFS_RETURN) = dl->radius;
		break;
	case QCLFIELD_STYLE:
		G_FLOAT(OFS_RETURN) = dl->style;
		break;
	case QCLFIELD_DIETIME:
		G_FLOAT(OFS_RETURN) = dl->die;
		break;
	case QCLFIELD_RGBDECAY:
		VectorCopy(dl->channelfade, G_VECTOR(OFS_RETURN));
		break;
	case QCLFIELD_RADIUSDECAY:
		G_FLOAT(OFS_RETURN) = dl->decay;
		break;
	default:
		break;
	}
}

static void PF_cs_dynamiclight_set(void)
{
	float handle = G_FLOAT(OFS_PARM0);
	float fieldvalue = G_FLOAT(OFS_PARM1);
	float value;
	float *vector;
	int field;
	dlight_t *dl;

	if (!isfinite(handle) || handle < 0 || handle >= MAX_DLIGHTS ||
		!isfinite(fieldvalue) || fieldvalue < QCLFIELD_ORIGIN ||
		fieldvalue > QCLFIELD_NEARCLIP)
		return;

	dl = &cl_dlights[(int)handle];
	if (qcvm->nogameaccess && !dl->csqc_owned)
		return;
	field = (int)fieldvalue;

	switch (field)
	{
	case QCLFIELD_ORIGIN:
		vector = G_VECTOR(OFS_PARM2);
		if (isfinite(vector[0]) && isfinite(vector[1]) && isfinite(vector[2]))
			VectorCopy(vector, dl->origin);
		break;
	case QCLFIELD_COLOUR:
		vector = G_VECTOR(OFS_PARM2);
		if (isfinite(vector[0]) && isfinite(vector[1]) && isfinite(vector[2]))
			VectorCopy(vector, dl->color);
		break;
	case QCLFIELD_RADIUS:
		value = G_FLOAT(OFS_PARM2);
		if (isfinite(value))
			dl->radius = value;
		break;
	case QCLFIELD_STYLE:
		value = G_FLOAT(OFS_PARM2);
		if (isfinite(value) && (double)value >= INT_MIN && (double)value <= INT_MAX)
			dl->style = (int)value;
		break;
	case QCLFIELD_DIETIME:
		value = G_FLOAT(OFS_PARM2);
		if (isfinite(value))
			dl->die = value;
		break;
	case QCLFIELD_RGBDECAY:
		vector = G_VECTOR(OFS_PARM2);
		if (isfinite(vector[0]) && isfinite(vector[1]) && isfinite(vector[2]))
			VectorCopy(vector, dl->channelfade);
		break;
	case QCLFIELD_RADIUSDECAY:
		value = G_FLOAT(OFS_PARM2);
		if (isfinite(value))
			dl->decay = value;
		break;

	case QCLFIELD_FLAGS:
	case QCLFIELD_ANGLES:
	case QCLFIELD_FOV:
	case QCLFIELD_CORONA:
	case QCLFIELD_CORONASCALE:
	case QCLFIELD_CUBEMAPNAME:
	case QCLFIELD_AMBIENTSCALE:
	case QCLFIELD_DIFFUSESCALE:
	case QCLFIELD_SPECULARSCALE:
	case QCLFIELD_ROTATION:
	case QCLFIELD_STYLESTRING:
	case QCLFIELD_NEARCLIP:
	default:
		/* QSS-M has no projected/RT-light fields. Accept them for CSQC
		 * compatibility while retaining the ordinary dynamic light. */
		break;
	}
}
static struct
{
	float rect_pos[2];
	float rect_size[2];
	float afov;
	float fov_x;
	float fov_y;
	vec3_t origin;
	vec3_t angles;

	qboolean drawsbar;
	qboolean drawcrosshair;
	csqc_render_view_t scene;
} viewprops;

static qboolean csqc_mainview;
static qboolean csqc_enginehud; // renderscene asked for the engine sbar this frame

void PR_CSQC_BeginRenderFrame(void)
{
	csqc_mainview = true;
	csqc_enginehud = false;
	PR_CSQC_ClearScenePolygons();
}

/* True when this frame's CSQC_UpdateView drew the engine sbar (VF_DRAWENGINESBAR):
   the mod wants the engine HUD, so QSS-M's match HUD widgets draw too. */
qboolean PR_CSQC_EngineHudRequested(void)
{
	return csqc_enginehud;
}

void PR_CSQC_SyncGlobals(void)
{
	pr_global_struct->time = cl.time;
	if (qcvm->extglobals.cltime)
		*qcvm->extglobals.cltime = realtime;
	if (qcvm->extglobals.clframetime)
		*qcvm->extglobals.clframetime = host_frametime;
	if (qcvm->extglobals.player_localentnum)
		*qcvm->extglobals.player_localentnum = cl.viewentity;
	if (qcvm->extglobals.player_localnum)	//our own slot (like fte playernum), not the eyecam target that player_localentnum follows
		*qcvm->extglobals.player_localnum = (cl.realviewentity > 0 ? cl.realviewentity : cl.viewentity) - 1;
	if (qcvm->extglobals.intermission)
		*qcvm->extglobals.intermission = cl.intermission;
	if (qcvm->extglobals.intermission_time)
		*qcvm->extglobals.intermission_time = cl.completed_time;
	if (qcvm->extglobals.servertime)
		*qcvm->extglobals.servertime = cl.mtime[0];
	if (qcvm->extglobals.serverprevtime)
		*qcvm->extglobals.serverprevtime = cl.mtime[1];
	if (qcvm->extglobals.serverdeltatime)
		*qcvm->extglobals.serverdeltatime = cl.mtime[0] - cl.mtime[1];
	if (qcvm->extglobals.gamespeed)
		*qcvm->extglobals.gamespeed = cl.paused ? 0 : 1;	//like fte: 0 while paused, no timescale support
	if (qcvm->extglobals.numclientseats)
		*qcvm->extglobals.numclientseats = 1;	//no splitscreen
	if (qcvm->extglobals.clientcommandframe)
		*qcvm->extglobals.clientcommandframe = cl.movemessages;
	if (qcvm->extglobals.servercommandframe)
		*qcvm->extglobals.servercommandframe = cl.ackedmovemessages;
}

// FTE-compatible notification entrypoints. These run from network parsing / stuffcmd execution, never from inside a qc call.
static qboolean PR_CSQC_Enter(func_t *fn)
{
	if (!cl.qcvm.progs || !*fn || qcvm)
		return false;
	PR_SwitchQCVM(&cl.qcvm);
	PR_CSQC_SyncGlobals();
	return true;
}
qboolean PR_CSQC_Parse_SetAngles(const vec3_t angles, qboolean isdelta)
{
	qboolean handled;
	if (cl.qcvm.nogameaccess || !PR_CSQC_Enter(&cl.qcvm.extfuncs.CSQC_Parse_SetAngles))
		return false;
	G_VECTORSET(OFS_PARM0, angles[0], angles[1], angles[2]);
	G_FLOAT(OFS_PARM1) = isdelta;
	PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_Parse_SetAngles);
	handled = !!G_FLOAT(OFS_RETURN);
	PR_SwitchQCVM(NULL);
	return handled;
}
void PR_CSQC_PlayerInfoChanged(int player)
{
	if (!PR_CSQC_Enter(&cl.qcvm.extfuncs.CSQC_PlayerInfoChanged))
		return;
	G_FLOAT(OFS_PARM0) = player;
	PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_PlayerInfoChanged);
	PR_SwitchQCVM(NULL);
}
void PR_CSQC_ServerInfoChanged(void)
{
	if (!PR_CSQC_Enter(&cl.qcvm.extfuncs.CSQC_ServerInfoChanged))
		return;
	PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_ServerInfoChanged);
	PR_SwitchQCVM(NULL);
}
void PR_CSQC_RendererRestarted(qboolean initializing)
{
	if (initializing)
	{
		if (!qcvm->extfuncs.CSQC_RendererRestarted)
			return;
	}
	else if (cls.state != ca_connected || !cl.worldmodel ||
		!PR_CSQC_Enter(&cl.qcvm.extfuncs.CSQC_RendererRestarted))
		return;

	G_INT(OFS_PARM0) = PR_MakeTempString("OpenGL");
	PR_ExecuteProgram(cl.qcvm.extfuncs.CSQC_RendererRestarted);
	if (!initializing)
		PR_SwitchQCVM(NULL);
}

void V_CalcRefdef (void);
static void PF_cs_calcrefdef(void)
{
	edict_t *ed = G_EDICT(OFS_PARM0);
	vec3_t savedorigin, savedangles, savedvelocity;
	qboolean savedground = cl.onground;
	float savedcrouch = cl.crouch;
	entity_t *view;
	if (qcvm->nogameaccess || ed->free || !cl.entities || cl.viewentity < 1 || cl.viewentity >= cl.num_entities)
		return;

	// Native bob, roll, clipping and viewmodel placement read the current view player.
	view = &cl.entities[cl.viewentity];
	VectorCopy(view->origin, savedorigin);
	VectorCopy(view->angles, savedangles);
	VectorCopy(cl.velocity, savedvelocity);
	VectorCopy(ed->v.origin, view->origin);
	VectorCopy(ed->v.velocity, cl.velocity);
	cl.onground = !!((int)ed->v.flags & FL_ONGROUND);
	cl.crouch = CL_ViewCrouch(ed->v.origin, cl.onground, true);
	V_CalcRefdef();
	VectorCopy(savedorigin, view->origin);
	VectorCopy(savedangles, view->angles);
	VectorCopy(savedvelocity, cl.velocity);
	cl.onground = savedground;
	cl.crouch = savedcrouch;

	memset(&viewprops, 0, sizeof(viewprops));
	viewprops.rect_size[0] = glwidth / PR_GetVMScale();
	viewprops.rect_size[1] = glheight / PR_GetVMScale();
	r_refdef.drawworld = true;
	VectorCopy(r_refdef.vieworg, viewprops.origin);
	VectorCopy(r_refdef.viewangles, viewprops.angles);
}

static void PF_cl_clearscene(void)
{
	int i;
	dlight_t *dl;
	float s;

	if (cl_numvisedicts + 64 > cl_maxvisedicts)
	{
		cl_maxvisedicts = cl_maxvisedicts+64;
		cl_visedicts = realloc(cl_visedicts, sizeof(*cl_visedicts)*cl_maxvisedicts);
	}
	cl_numvisedicts = 0;

	num_temp_entities = 0;
	if (qcvm == &cl.qcvm)
		PR_CSQC_ClearScenePolygons();

	//clear any temp dlights too.
	dl = cl_dlights;
	for (i=0 ; i<MAX_DLIGHTS ; i++, dl++)
	{
		if (dl->decay == -1)
		{
			dl->radius = 0;
			dl->die = cl.time - 1; // CL_AllocDlight tests die, even for zero-radius slots.
		}

		if (dl->spawn > cl.mtime[0] && cls.demoplayback) // woods (iw) #democontrols
		{
			dl->die = 0.f;
			continue;
		}
	}

	memset(&viewprops, 0, sizeof(viewprops));
	s = PR_GetVMScale();
	viewprops.rect_size[0] = glwidth/s;
	viewprops.rect_size[1] = glheight/s;

	if (qcvm == &cl.qcvm)
	{
		r_refdef.drawworld = true;
		V_CalcRefdef();
		VectorCopy(r_refdef.vieworg, viewprops.origin);
		VectorCopy(r_refdef.viewangles, viewprops.angles);
	}
	else	//menuqc has different defaults, with the assumption that the world will never be drawn etc.
		r_refdef.drawworld = false;
}

enum
{
//the basic range.
	VF_MIN					= 1,
	VF_MIN_X				= 2,
	VF_MIN_Y				= 3,
	VF_SIZE					= 4,
	VF_SIZE_X				= 5,
	VF_SIZE_Y				= 6,
	VF_VIEWPORT				= 7,
	VF_FOV					= 8,
	VF_FOV_X				= 9,
	VF_FOV_Y				= 10,
	VF_ORIGIN				= 11,
	VF_ORIGIN_X				= 12,
	VF_ORIGIN_Y				= 13,
	VF_ORIGIN_Z				= 14,
	VF_ANGLES				= 15,
	VF_ANGLES_X				= 16,
	VF_ANGLES_Y				= 17,
	VF_ANGLES_Z				= 18,
	VF_DRAWWORLD			= 19,
	VF_DRAWENGINESBAR		= 20,
	VF_DRAWCROSSHAIR		= 21,
//	VF_						= 22,
	VF_MINDIST				= 23,
	VF_MAXDIST				= 24,
//	VF_						= 25,
//	VF_						= 26,
//	VF_						= 27,
//	VF_						= 28,
//	VF_						= 29,
//	VF_						= 30,
//	VF_						= 31,
//	VF_						= 32,

//the weird DP hacks range.
	VF_CL_VIEWANGLES		= 33,
	VF_CL_VIEWANGLES_X		= 34,
	VF_CL_VIEWANGLES_Y		= 35,
	VF_CL_VIEWANGLES_Z		= 36,

//the FTE range.
	VF_PERSPECTIVE = 200,
	VF_DP_CLEARSCREEN = 201,
	VF_ACTIVESEAT			= 202,
	VF_AFOV					= 203,
	VF_SCREENVSIZE			= 204,
	VF_SCREENPSIZE			= 205,
	VF_VIEWENTITY = 206,
	VF_STATSENTITY = 207,
	VF_SCREENVOFFSET = 208,
	//VF_RT_SOURCECOLOUR	= 209,
	//VF_RT_DEPTH			= 210,
	//VF_RT_RIPPLE			= 211,	/**/
	//VF_RT_DESTCOLOUR0		= 212,
	//VF_RT_DESTCOLOUR1		= 213,
	//VF_RT_DESTCOLOUR2		= 214,
	//VF_RT_DESTCOLOUR3		= 215,
	//VF_RT_DESTCOLOUR4		= 216,
	//VF_RT_DESTCOLOUR5		= 217,
	//VF_RT_DESTCOLOUR6		= 218,
	//VF_RT_DESTCOLOUR7		= 219,
	//VF_ENVMAP				= 220,	//cubemap image for reflectcube
	//VF_USERDATA			= 221,	//data for glsl
	VF_SKYROOM_CAMERA = 222,
	VF_PIXELPSCALE = 223,
	VF_PROJECTIONOFFSET = 224,

//DP's range
	VF_DP_MAINVIEW = 400,
	//VF_DP_MINFPS_QUALITY	= 401, //multiplier for lod and culling to try to reduce costs.
};
static void PF_cl_getproperty(void)
{
	float s;
	int prop;
	VectorClear(G_VECTOR(OFS_RETURN));
	if (!PR_IndexFromFloat(G_FLOAT(OFS_PARM0), VF_DP_MAINVIEW + 1, &prop))
		return;
	switch(prop)
	{	//NOTE: These indexes are shared between engines. whoever thought THAT would be a good idea...
	case VF_MIN:		//min
		G_FLOAT(OFS_RETURN+0) = viewprops.rect_pos[0];
		G_FLOAT(OFS_RETURN+1) = viewprops.rect_pos[1];
		break;
	case VF_MIN_X:
		G_FLOAT(OFS_RETURN+0) = viewprops.rect_pos[0];
		break;
	case VF_MIN_Y:
		G_FLOAT(OFS_RETURN+0) = viewprops.rect_pos[1];
		break;
	case VF_SIZE:		//size
		G_FLOAT(OFS_RETURN+0) = viewprops.rect_size[0];
		G_FLOAT(OFS_RETURN+1) = viewprops.rect_size[1];
		break;
	case VF_SIZE_X:
		G_FLOAT(OFS_RETURN+0) = viewprops.rect_size[0];
		break;
	case VF_SIZE_Y:
		G_FLOAT(OFS_RETURN+0) = viewprops.rect_size[1];
		break;
	//case VF_VIEWPORT:	//viewport. doesn't make sense for a single vector return.
	case VF_FOV:
		G_FLOAT(OFS_RETURN+0) = viewprops.fov_x;
		G_FLOAT(OFS_RETURN+1) = viewprops.fov_y;
		break;
	case VF_FOV_X:
		G_FLOAT(OFS_RETURN+0) = viewprops.fov_x;
		break;
	case VF_FOV_Y:
		G_FLOAT(OFS_RETURN+0) = viewprops.fov_y;
		break;
	case VF_ORIGIN:	//vieworigin
		if (qcvm->nogameaccess)
			goto accessblocked;
		VectorCopy(viewprops.origin, G_VECTOR(OFS_RETURN));
		break;
	case VF_ORIGIN_X:
	case VF_ORIGIN_Y:
	case VF_ORIGIN_Z:
		if (qcvm->nogameaccess)
			goto accessblocked;
		G_FLOAT(OFS_RETURN+0) = viewprops.origin[prop-VF_ORIGIN_X];
		break;
	case VF_ANGLES:	//viewangles
		if (qcvm->nogameaccess)
			goto accessblocked;
		VectorCopy(viewprops.angles, G_VECTOR(OFS_RETURN));
		break;
	case VF_ANGLES_X:
	case VF_ANGLES_Y:
	case VF_ANGLES_Z:
		if (qcvm->nogameaccess)
			goto accessblocked;
		G_FLOAT(OFS_RETURN+0) = viewprops.angles[prop-VF_ANGLES_X];
		break;
	case VF_DRAWWORLD: //drawworld
		G_FLOAT(OFS_RETURN+0) = r_refdef.drawworld;
		break;
	case VF_DRAWENGINESBAR: //engine sbar
		G_FLOAT(OFS_RETURN+0) = viewprops.drawsbar;
		break;
	case VF_DRAWCROSSHAIR: //crosshair
		G_FLOAT(OFS_RETURN+0) = viewprops.drawcrosshair;
		break;
	case VF_MINDIST:
		G_FLOAT(OFS_RETURN+0) = viewprops.scene.projection.nearclip_set ? viewprops.scene.projection.nearclip : NEARCLIP;
		break;
	case VF_MAXDIST: //maxdist
		G_FLOAT(OFS_RETURN+0) = viewprops.scene.projection.farclip_set ? viewprops.scene.projection.farclip : gl_farclip.value;
		break;

	case VF_CL_VIEWANGLES:	//viewangles hack
		if (qcvm->nogameaccess)
			goto accessblocked;
		VectorCopy(cl.viewangles, G_VECTOR(OFS_RETURN));
		break;
	case VF_CL_VIEWANGLES_X:
	case VF_CL_VIEWANGLES_Y:
	case VF_CL_VIEWANGLES_Z:
		if (qcvm->nogameaccess)
			goto accessblocked;
		G_FLOAT(OFS_RETURN+0) = cl.viewangles[prop-VF_CL_VIEWANGLES_X];
		break;

	//fte's range
	case VF_ACTIVESEAT:		//active seat
		G_FLOAT(OFS_RETURN+0) = 0;
		break;
	case VF_AFOV:	//aproximate fov
		G_FLOAT(OFS_RETURN+0) = viewprops.afov;
		break;
	case VF_SCREENVSIZE:	//virtual size (readonly)
		s = PR_GetVMScale();
		G_FLOAT(OFS_RETURN+0) = glwidth/s;
		G_FLOAT(OFS_RETURN+1) = glheight/s;
		break;
	case VF_SCREENPSIZE:	//physical size (readonly)
		G_FLOAT(OFS_RETURN+0) = glwidth;
		G_FLOAT(OFS_RETURN+1) = glheight;
		break;
//	case VF_RT_SOURCECOLOUR:	//sourcecolour
//	case VF_RT_DEPTH:	//depth
//	case VF_RT_RIPPLE:	//ripplemap
//	case VF_RT_DESTCOLOUR0:	//destcolour0
//	case VF_RT_DESTCOLOUR1:	//destcolour1
//	case VF_RT_DESTCOLOUR2:	//destcolour2
//	case VF_RT_DESTCOLOUR3:	//destcolour3
//	case VF_RT_DESTCOLOUR4:	//destcolour4
//	case VF_RT_DESTCOLOUR5:	//destcolour5
//	case VF_RT_DESTCOLOUR6:	//destcolour6
//	case VF_RT_DESTCOLOUR7:	//destcolour7
//	case VF_ENVMAP:	//envmap
//	case VF_USERDATA:	//userdata (glsl uniform vec4 array)

	//dp's range
//	case VF_DP_MINFPS_QUALITY: //lodquality
	case VF_PERSPECTIVE:
		G_FLOAT(OFS_RETURN+0) = !viewprops.scene.projection.orthographic;
		break;
	case VF_DP_CLEARSCREEN:
		G_FLOAT(OFS_RETURN+0) = viewprops.scene.clearcolor > 0;
		break;
	case VF_VIEWENTITY:
		if (qcvm != &cl.qcvm || qcvm->nogameaccess)
			goto accessblocked;
		G_FLOAT(OFS_RETURN+0) = viewprops.scene.viewentity_override ? viewprops.scene.viewentity : cl.viewentity;
		break;
	case VF_STATSENTITY:
		if (qcvm != &cl.qcvm || qcvm->nogameaccess)
			goto accessblocked;
		if (cl.viewentity > 0 && cl.viewentity <= cl.maxclients)
			G_FLOAT(OFS_RETURN+0) = cl.viewentity;
		break;
	case VF_SCREENVOFFSET:
		break; // The sole view starts at the virtual screen origin.
	case VF_SKYROOM_CAMERA:
		if (qcvm != &cl.qcvm || qcvm->nogameaccess)
			goto accessblocked;
		if (viewprops.scene.skyroom_override)
			VectorCopy(viewprops.scene.skyroom_origin, G_VECTOR(OFS_RETURN));
		else if (skyroom_enabled)
			VectorMA(skyroom_origin, skyroom_origin[3], viewprops.origin, G_VECTOR(OFS_RETURN));
		break;
	case VF_PIXELPSCALE:
		G_FLOAT(OFS_RETURN+0) = G_FLOAT(OFS_RETURN+1) = 96 * VID_GetCurrentDisplayScale();
		G_FLOAT(OFS_RETURN+2) = 1;
		break;
	case VF_PROJECTIONOFFSET:
		G_FLOAT(OFS_RETURN+0) = viewprops.scene.projection.offset[0];
		G_FLOAT(OFS_RETURN+1) = viewprops.scene.projection.offset[1];
		break;
	case VF_DP_MAINVIEW:
		G_FLOAT(OFS_RETURN+0) = qcvm == &cl.qcvm && csqc_mainview;
		break;
	default:
		Con_Printf("PF_getproperty(%i): unsupported property\n", prop);
		break;
	accessblocked:
		Con_Printf("PF_getproperty(%i): not allowed to access game properties\n", prop);
		break;
	}
}
static void PF_cl_setproperty(void)
{
	float value;
	int prop;

	if (qcvm->argc < 2)
	{	// With no value, read the property as in DP and FTE.
		PF_cl_getproperty();
		return;
	}

	value = G_FLOAT(OFS_PARM1);
	if (!PR_IndexFromFloat(G_FLOAT(OFS_PARM0), VF_DP_MAINVIEW + 1, &prop))
		goto rejected;
	if (prop >= VF_MIN && prop <= VF_VIEWPORT)
	{
		if (!isfinite(value) ||
			((prop == VF_MIN || prop == VF_SIZE || prop == VF_VIEWPORT) && !isfinite(G_FLOAT(OFS_PARM1+1))) ||
			(prop == VF_VIEWPORT && (qcvm->argc < 3 || !isfinite(G_FLOAT(OFS_PARM2)) || !isfinite(G_FLOAT(OFS_PARM2+1)))))
			goto rejected;
	}
	G_FLOAT(OFS_RETURN) = true;	//FTE returns whether the property was accepted
	switch(prop)
	{	//NOTE: These indexes are shared between engines. whoever thought THAT would be a good idea...
	case VF_MIN:		//min
		viewprops.rect_pos[0] = G_FLOAT(OFS_PARM1+0);
		viewprops.rect_pos[1] = G_FLOAT(OFS_PARM1+1);
		break;
	case VF_MIN_X:
		viewprops.rect_pos[0] = G_FLOAT(OFS_PARM1);
		break;
	case VF_MIN_Y:
		viewprops.rect_pos[1] = G_FLOAT(OFS_PARM1);
		break;
	case VF_SIZE:		//size
		viewprops.rect_size[0] = G_FLOAT(OFS_PARM1+0);
		viewprops.rect_size[1] = G_FLOAT(OFS_PARM1+1);
		break;
	case VF_SIZE_X:
		viewprops.rect_size[0] = G_FLOAT(OFS_PARM1);
		break;
	case VF_SIZE_Y:
		viewprops.rect_size[1] = G_FLOAT(OFS_PARM1);
		break;
	case VF_VIEWPORT:
		if (qcvm->argc < 3)
			goto rejected;
		viewprops.rect_pos[0] = G_FLOAT(OFS_PARM1+0);
		viewprops.rect_pos[1] = G_FLOAT(OFS_PARM1+1);
		viewprops.rect_size[0] = G_FLOAT(OFS_PARM2+0);
		viewprops.rect_size[1] = G_FLOAT(OFS_PARM2+1);
		break;
	case VF_FOV:
		viewprops.afov = 0;
		viewprops.fov_x = G_FLOAT(OFS_PARM1+0);
		viewprops.fov_y = G_FLOAT(OFS_PARM1+1);
		break;
	case VF_FOV_X:
		viewprops.afov = 0;
		viewprops.fov_x = G_FLOAT(OFS_PARM1);
		break;
	case VF_FOV_Y:
		viewprops.afov = 0;
		viewprops.fov_y = G_FLOAT(OFS_PARM1);
		break;
	case VF_ORIGIN:	//vieworigin
		VectorCopy(G_VECTOR(OFS_PARM1), viewprops.origin);
		break;
	case VF_ORIGIN_X:
	case VF_ORIGIN_Y:
	case VF_ORIGIN_Z:
		viewprops.origin[prop-VF_ORIGIN_X] = G_FLOAT(OFS_PARM1);
		break;
	case VF_ANGLES:	//viewangles
		VectorCopy(G_VECTOR(OFS_PARM1), viewprops.angles);
		break;
	case VF_ANGLES_X:
	case VF_ANGLES_Y:
	case VF_ANGLES_Z:
		viewprops.angles[prop-VF_ANGLES_X] = G_FLOAT(OFS_PARM1);
		break;
	case VF_DRAWWORLD: //drawworld
		r_refdef.drawworld = G_FLOAT(OFS_PARM1);
		break;
	case VF_DRAWENGINESBAR: //engine sbar
		viewprops.drawsbar = G_FLOAT(OFS_PARM1);
		break;
	case VF_DRAWCROSSHAIR: //crosshair
		viewprops.drawcrosshair = G_FLOAT(OFS_PARM1);
		break;

	case VF_CL_VIEWANGLES:	//viewangles hack
		VectorCopy(G_VECTOR(OFS_PARM1), cl.viewangles);
		break;
	case VF_CL_VIEWANGLES_X:
	case VF_CL_VIEWANGLES_Y:
	case VF_CL_VIEWANGLES_Z:
		cl.viewangles[prop-VF_CL_VIEWANGLES_X] = G_FLOAT(OFS_PARM1);
		break;

	//fte's range
	case VF_ACTIVESEAT:		//active seat
		if (G_FLOAT(OFS_PARM1))
		{
			Con_Printf("VF_ACTIVESEAT: splitscreen not supported\n");
			G_FLOAT(OFS_RETURN) = false;
		}
		break;
	case VF_AFOV:	//aproximate fov
		viewprops.afov = G_FLOAT(OFS_PARM1);
		viewprops.fov_x = 0;
		viewprops.fov_y = 0;
		break;
//	case VF_SCREENVSIZE:	//virtual size (readonly)
//	case VF_SCREENPSIZE:	//physical size (readonly)
//	case VF_RT_SOURCECOLOUR:	//sourcecolour
//	case VF_RT_DEPTH:	//depth
//	case VF_RT_RIPPLE:	//ripplemap
//	case VF_RT_DESTCOLOUR0:	//destcolour0
//	case VF_RT_DESTCOLOUR1:	//destcolour1
//	case VF_RT_DESTCOLOUR2:	//destcolour2
//	case VF_RT_DESTCOLOUR3:	//destcolour3
//	case VF_RT_DESTCOLOUR4:	//destcolour4
//	case VF_RT_DESTCOLOUR5:	//destcolour5
//	case VF_RT_DESTCOLOUR6:	//destcolour6
//	case VF_RT_DESTCOLOUR7:	//destcolour7
//	case VF_ENVMAP:	//envmap
//	case VF_USERDATA:	//userdata (glsl uniform vec4 array)

	//dp's range
//	case VF_DP_MINFPS_QUALITY: //lodquality
	case VF_MINDIST:
		if (!isfinite(value) || (!viewprops.scene.projection.orthographic && value <= 0))
			goto rejected;
		viewprops.scene.projection.nearclip_set = true;
		viewprops.scene.projection.nearclip = value;
		break;
	case VF_MAXDIST:
		if (!isfinite(value) || (!viewprops.scene.projection.orthographic && value < 0))
			goto rejected;
		viewprops.scene.projection.farclip_set = true;
		viewprops.scene.projection.farclip = value;
		break;
	case VF_PERSPECTIVE:
		if (!isfinite(value))
			goto rejected;
		viewprops.scene.projection.orthographic = !value;
		break;
	case VF_DP_CLEARSCREEN:
		if (!isfinite(value))
			goto rejected;
		viewprops.scene.clearcolor = value ? 1 : -1;
		break;
	case VF_VIEWENTITY:
	{
		int read, keep = 0;
		if (qcvm != &cl.qcvm || qcvm->nogameaccess ||
			!PR_IndexFromFloat(value, MAX_EDICTS, &viewprops.scene.viewentity))
			goto rejected;
		qboolean had_exterior = false;
		// Viewmodels belong to the previous camera. addentities can add fresh ones.
		for (read = 0; read < cl_numvisedicts; read++)
		{
			entity_t *ent = cl_visedicts[read];
			if (ent == &cl.viewent || (ent->eflags & EFLAGS_VIEWMODEL))
				continue;
			if ((ent->eflags & EFLAGS_EXTERIORMODEL) ||
				(cl.entities && cl.viewentity > 0 && cl.viewentity < cl.num_entities && ent == &cl.entities[cl.viewentity]))
				had_exterior = true;
			cl_visedicts[keep++] = ent;
		}
		cl_numvisedicts = keep;
		/* FTE (V_EditExternalModels) only re-flags what is already in the scene.
		   So 0 un-hides an own body that addentities already added (third-person
		   cameras), but set before addentities (CAX right after clearscene) it
		   changes nothing and the own player stays hidden. */
		viewprops.scene.viewentity_override = viewprops.scene.viewentity > 0 || had_exterior;
		break;
	}
	case VF_SKYROOM_CAMERA:
	{
		const float *origin = G_VECTOR(OFS_PARM1);
		const float *spin = G_VECTOR(OFS_PARM2);
		float speed = G_FLOAT(OFS_PARM3);
		if (qcvm != &cl.qcvm || qcvm->nogameaccess ||
			!isfinite(origin[0]) || !isfinite(origin[1]) || !isfinite(origin[2]) ||
			(qcvm->argc >= 4 && (!isfinite(spin[0]) || !isfinite(spin[1]) || !isfinite(spin[2]) || !isfinite(speed))))
			goto rejected;
		viewprops.scene.skyroom_override = true;
		VectorCopy(origin, viewprops.scene.skyroom_origin);
		if (qcvm->argc >= 4)
		{
			VectorCopy(spin, viewprops.scene.skyroom_spin);
			viewprops.scene.skyroom_spin[3] = speed;
		}
		else
			memset(viewprops.scene.skyroom_spin, 0, sizeof(viewprops.scene.skyroom_spin));
		break;
	}
	case VF_PROJECTIONOFFSET:
		if (!isfinite(value) || !isfinite(G_FLOAT(OFS_PARM1+1)))
			goto rejected;
		viewprops.scene.projection.offset[0] = value;
		viewprops.scene.projection.offset[1] = G_FLOAT(OFS_PARM1+1);
		break;
	case VF_DP_MAINVIEW:
		if (qcvm != &cl.qcvm || !isfinite(value))
			goto rejected;
		csqc_mainview = !!value;
		break;
	default:
		Con_Printf("PF_m_setproperty: unsupported property %i\n", prop);
	rejected:
		G_FLOAT(OFS_RETURN) = false;
		break;
	}
}

void V_PolyBlend (void);
void SCR_SetupAutoID(void);
void SCR_DrawAutoID(void);
void SCR_DrawGrenadeModelTimers(void); // woods #nadecount
void SCR_DrawStatusIndicators(void);
void SCR_DrawCrosshair (void);
float CalcFovy (float fov_x, float width, float height);
extern cvar_t scr_fov;
static qboolean PF_cl_computerefdef(refdef_t *refdef)
{
	float s = PR_GetVMScale();
	float afov;

	VectorCopy(viewprops.origin, refdef->vieworg);
	VectorCopy(viewprops.angles, refdef->viewangles);
	// Allow room for adding the viewport origin, extent and framebuffer offsets.
	for (int i = 0; i < 2; ++i)
		if (!(fabsf(viewprops.rect_pos[i] * s) < INT_MAX / 4 && fabsf(viewprops.rect_size[i] * s) < INT_MAX / 4))
			return false;
	refdef->vrect.x = viewprops.rect_pos[0]*s;
	refdef->vrect.y = viewprops.rect_pos[1]*s;
	refdef->vrect.width = viewprops.rect_size[0]*s;
	refdef->vrect.height = viewprops.rect_size[1]*s;
	if (refdef->vrect.width < 1 || refdef->vrect.height < 1)
		return false;

	if (viewprops.scene.projection.orthographic)
	{
		float fx = (isfinite(viewprops.fov_x) && viewprops.fov_x > 0) ? viewprops.fov_x : 0;
		float fy = (isfinite(viewprops.fov_y) && viewprops.fov_y > 0) ? viewprops.fov_y : 0;
		float aspect = (float)refdef->vrect.width / refdef->vrect.height;
		if (!fx && !fy)
			fx = isfinite(viewprops.afov) && viewprops.afov > 0 ? viewprops.afov : 90;
		refdef->fov_x = CLAMP(0.001f, fx ? fx : fy * aspect, 1e9f);
		refdef->fov_y = CLAMP(0.001f, fy ? fy : fx / aspect, 1e9f);
	}
	else if ((isfinite(viewprops.fov_x) && viewprops.fov_x > 0) ||
		(isfinite(viewprops.fov_y) && viewprops.fov_y > 0))
	{	//Preserve an explicit FOV and derive its missing axis from the viewport aspect.
		float fx = (isfinite(viewprops.fov_x) && viewprops.fov_x > 0) ? CLAMP(1.0f, viewprops.fov_x, 179.0f) : 0;
		float fy = (isfinite(viewprops.fov_y) && viewprops.fov_y > 0) ? CLAMP(1.0f, viewprops.fov_y, 179.0f) : 0;
		if (fx <= 0)
			fx = CLAMP(1.0f, CalcFovy(fy, refdef->vrect.height, refdef->vrect.width), 179.0f);
		else if (fy <= 0)
			fy = CLAMP(1.0f, CalcFovy(fx, refdef->vrect.width, refdef->vrect.height), 179.0f);
		refdef->fov_x = fx;
		refdef->fov_y = fy;
	}
	else
	{
		afov = viewprops.afov;
		if (!isfinite(afov) || !afov)
			afov = scr_fov.value;
		afov = CLAMP(1.0f, afov, 170.0f);
		if ((float)refdef->vrect.width / (float)refdef->vrect.height < 4.0f / 3.0f)
		{
			refdef->fov_y = afov;
			refdef->fov_x = CalcFovy(refdef->fov_y, refdef->vrect.height, refdef->vrect.width);
		}
		else
		{
			refdef->fov_y = tan(afov * M_PI / 360.0) * (3.0 / 4.0);
			refdef->fov_x = refdef->fov_y * refdef->vrect.width / refdef->vrect.height;
			refdef->fov_x = atan(refdef->fov_x) * (360.0 / M_PI);
			refdef->fov_y = atan(refdef->fov_y) * (360.0 / M_PI);
		}
	}
	return true;
}
static void PF_cl_renderscene(void)
{
	if (!PF_cl_computerefdef(&r_refdef))
		return;	//can't draw nuffin...

	r_refdef.csqc = viewprops.scene;
	if (qcvm == &cl.qcvm)
	{
		r_refdef.csqc.hide_default_viewentity = !chase_active.value;
		r_refdef.csqc.skip_motionblur = !csqc_mainview;
		r_refdef.csqc.draw_polygons = (cl.qcvm.extfuncs.CSQC_UpdateView != 0);
		csqc_mainview = false;
	}
	FRAMECAPTURE_BEGIN (FC_VIEW3D);
	R_RenderView();
	FRAMECAPTURE_END ();
	memset(&r_refdef.csqc, 0, sizeof(r_refdef.csqc));
	if (qcvm == &cl.qcvm && r_refdef.drawworld)
	{
		SCR_SetupAutoID();
		SCR_DrawAutoID();
		SCR_DrawGrenadeModelTimers(); // woods #nadecount
		SCR_DrawStatusIndicators();
		SCR_DrawDamageNumbers(); // woods #damagenumbers
	}
	if (r_refdef.drawworld)
		V_PolyBlend ();

	vid.recalc_refdef = true;
	GL_Set2D();

	if (!cl.intermission && viewprops.drawsbar)
		Sbar_Draw ();
	if (qcvm == &cl.qcvm && viewprops.drawsbar)
		csqc_enginehud = true; // latched: clearscene zeroes viewprops before SCR_UpdateScreen reads it
	if (!cl.intermission && viewprops.drawcrosshair)
		SCR_DrawCrosshair ();

	if (qcvm == &cls.menu_qcvm)
		GL_SetCanvas (CANVAS_MENUQC);
	else
		GL_SetCanvas (CANVAS_CSQC);
	glEnable (GL_BLEND);
	glDisable (GL_ALPHA_TEST);
	glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
}

// woods #spinnymodel -- QSS DevKit

static void PR_addentity_internalNew(edict_t* ed, float frame2, float lerpfrac, float frame1time, float frame2time) // woods #spinnymodel
{
	qmodel_t* model = PR_GetVMModel(ed->v.modelindex);

	if (model)
	{
		entity_t* e = CL_NewTempEntity();
		if (e)
		{
			/* Basic fields */
			VectorCopy(ed->v.origin, e->origin);
			VectorCopy(ed->v.angles, e->angles);
			e->model = model;
			e->skinnum = ed->v.skin;
			/* colormap support (scoreboard index or DP-legacy encoding) */
			if (ed->v.colormap)
			{
				int cm = (int)ed->v.colormap;
				e->netstate.colormap = cm & 0xFFFF;
				if (cm & 4096)
					e->eflags |= EFLAGS_COLOURMAPPED;
			}

			/* Defaults */
			e->alpha = ENTALPHA_DEFAULT;
			e->lerpflags = LERP_EXPLICIT | LERP_RESETANIM | LERP_RESETMOVE;
			e->frame = ed->v.frame;
			e->lerp.snap.frame2 = frame2;
			e->lerp.snap.lerpfrac = CLAMP(0.f, lerpfrac, 1.f);
			e->lerp.snap.time[0] = frame1time;
			e->lerp.snap.time[1] = frame2time;

		}
	}
}

static qboolean g_menu_preview_hascolors;
static int g_menu_preview_top, g_menu_preview_bottom;

static qboolean g_menu_preview_hasrgb;
static unsigned char g_menu_preview_toprgb[3], g_menu_preview_bottomrgb[3];

// Offscreen preview FBO (to avoid compositor/driver ghosts on some Windows setups)
typedef struct
{
	GLuint fbo;
	GLuint color_tex;
	GLuint depth_rb;
	int    w, h;
} menu_preview_fbo_t;
static menu_preview_fbo_t preview_fbo;

static qboolean MenuPreviewFBO_Ensure(int w, int h)
{
	extern qboolean gl_fbo_able;
	if (!gl_fbo_able)
		return false;

	if (preview_fbo.fbo && (preview_fbo.w != w || preview_fbo.h != h))
	{
		if (preview_fbo.depth_rb)
		{
			GL_DeleteRenderbuffersFunc(1, &preview_fbo.depth_rb);
			preview_fbo.depth_rb = 0;
		}
		if (preview_fbo.color_tex)
		{
			glDeleteTextures(1, &preview_fbo.color_tex);
			preview_fbo.color_tex = 0;
			GL_ClearBindings();
		}
		if (preview_fbo.fbo)
		{
			GL_DeleteFramebuffersFunc(1, &preview_fbo.fbo);
			preview_fbo.fbo = 0;
		}
	}

	if (!preview_fbo.fbo)
	{
		glGenTextures(1, &preview_fbo.color_tex);
		glBindTexture(GL_TEXTURE_2D, preview_fbo.color_tex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		GL_ClearBindings();

		GL_GenRenderbuffersFunc(1, &preview_fbo.depth_rb);
		GL_BindRenderbufferFunc(GL_RENDERBUFFER, preview_fbo.depth_rb);
		GL_RenderbufferStorageFunc(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);

		GL_GenFramebuffersFunc(1, &preview_fbo.fbo);
		GL_BindFramebufferFunc(GL_FRAMEBUFFER, preview_fbo.fbo);
		GL_FramebufferTexture2DFunc(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, preview_fbo.color_tex, 0);
		/* Attach depth and stencil explicitly for broader GL compatibility */
		GL_FramebufferRenderbufferFunc(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, preview_fbo.depth_rb);
		GL_FramebufferRenderbufferFunc(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, preview_fbo.depth_rb);

		if (GL_CheckFramebufferStatusFunc(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		{
			GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO()); // runs mid-frame; the gamma scene FBO may be the frame's target
			GL_DeleteFramebuffersFunc(1, &preview_fbo.fbo);
			preview_fbo.fbo = 0;
			GL_DeleteRenderbuffersFunc(1, &preview_fbo.depth_rb);
			preview_fbo.depth_rb = 0;
			glDeleteTextures(1, &preview_fbo.color_tex);
			preview_fbo.color_tex = 0;
			GL_ClearBindings();
			return false;
		}
		GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO());

		preview_fbo.w = w;
		preview_fbo.h = h;
	}
	return true;
}

static void MenuPreview_DrawQuad(GLuint tex, float px, float py, float pw, float ph)
{
	GLboolean wasBlend = glIsEnabled(GL_BLEND);
	GLboolean wasDepth = glIsEnabled(GL_DEPTH_TEST);
	GLboolean wasAlpha = glIsEnabled(GL_ALPHA_TEST);
	glColor4f(1, 1, 1, 1);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	glBindTexture(GL_TEXTURE_2D, tex);
	glEnable(GL_TEXTURE_2D);
	/* Ensure fixed pipeline when shader entry points are available. */
	if (GL_UseProgramFunc)
		GL_UseProgramFunc(0);
	glBegin(GL_QUADS);
	/* Flip vertically: FBO texture origin is lower-left, menu Y grows down */
	glTexCoord2f(0, 1); glVertex2f(px, py);
	glTexCoord2f(1, 1); glVertex2f(px + pw, py);
	glTexCoord2f(1, 0); glVertex2f(px + pw, py + ph);
	glTexCoord2f(0, 0); glVertex2f(px, py + ph);
	glEnd();
	GL_ClearBindings();
	if (!wasBlend) glDisable(GL_BLEND);
	if (wasDepth)  glEnable(GL_DEPTH_TEST);
	if (wasAlpha)  glEnable(GL_ALPHA_TEST);
}

static float MenuPreview_ModelFitDistance(qmodel_t *mdl, float afov, float rect_size_x, float rect_size_y)
{
	float fov_y, fov_x;
	float half_height, half_width, depth_radius;
	float height_dist, width_dist;
	float aspect;

	if (!mdl)
		return 128.0f;

	rect_size_x = q_max(1.0f, rect_size_x);
	rect_size_y = q_max(1.0f, rect_size_y);

	if (afov <= 0)
		afov = scr_fov.value;
	afov = CLAMP(10.0f, afov, 120.0f);

	aspect = rect_size_x / rect_size_y;
	if (aspect < 4.0f / 3.0f)
	{
		fov_y = afov;
		fov_x = CalcFovy(fov_y, rect_size_y, rect_size_x);
	}
	else
	{
		fov_y = atan(tan(afov * M_PI / 360.0) * (3.0 / 4.0)) * (360.0 / M_PI);
		fov_x = atan(tan(fov_y * M_PI / 360.0) * aspect) * (360.0 / M_PI);
	}

	if (mdl->ymaxs[2] > mdl->ymins[2])
		half_height = q_max(1.0f, (mdl->ymaxs[2] - mdl->ymins[2]) * 0.5f);
	else
		half_height = q_max(1.0f, (mdl->maxs[2] - mdl->mins[2]) * 0.5f);
	half_width = q_max(fabs(mdl->ymins[1]), fabs(mdl->ymaxs[1]));
	depth_radius = q_max(fabs(mdl->ymins[0]), fabs(mdl->ymaxs[0]));

	if (half_width < 1.0f)
		half_width = q_max(fabs(mdl->mins[1]), fabs(mdl->maxs[1]));
	if (half_width < 1.0f)
		half_width = 1.0f;
	if (depth_radius < 1.0f)
		depth_radius = q_max(fabs(mdl->mins[0]), fabs(mdl->maxs[0]));

	height_dist = half_height / tan(fov_y * M_PI / 360.0);
	width_dist = half_width / tan(fov_x * M_PI / 360.0);

	return q_max(16.0f, depth_radius + q_max(height_dist, width_dist) * 1.12f);
}

/* Render a menu model preview into a viewport (menu units or pixels via Pixels API). */
static void DrawSpinningModelToMenu(const char* modelname,
	float rect_min_x, float rect_min_y,
	float rect_size_x, float rect_size_y,
	float afov,
	float zbias,
	float firstframe, float framecount,
	float shootframe, float shootframes,
	qboolean fit_to_box,
	qboolean spin,
	float model_yaw, float model_pitch,
	float distance_scale)
{
	qcvm_t* oldvm = qcvm;
	edict_t ed; /* transient edict carrying fields for PR_addentity_internal */
	qmodel_t* mdl;
	float vm_scale;
	vec3_t vieworg = { -128, 0, 0 };
	vec3_t viewang = { 0, 0, 0 };

	/* persistent local state across calls */
	static float s_angles_y;
	static float s_lerpfrac;
	static float s_frame;
	static float s_frame2;
	static char  s_lastmodel[MAX_QPATH];

	if (!modelname || !*modelname)
		return;

	qcvm_t* menuvm = &cls.menu_qcvm;
	PR_SwitchQCVM(menuvm);
	/* Ensure GetModel callback is valid for menu path */
	extern qmodel_t* PR_CSQC_GetModel(int idx);
	qmodel_t* (*old_GetModel)(int) = menuvm->GetModel;
	menuvm->GetModel = PR_CSQC_GetModel;

	/* Reset scene + defaults (sets viewprops to sane values) */
	PF_cl_clearscene();

	/* Configure viewport and view properties */
	memset(&viewprops, 0, sizeof(viewprops));
	vm_scale = PR_GetVMScale();
	/* Do not inject extra offsets here. Callers should provide either
	   menu-virtual coords or pixel-aligned coords (via the Pixels API),
	   and we will map directly using PR_GetVMScale. */
	viewprops.rect_pos[0] = rect_min_x;
	viewprops.rect_pos[1] = rect_min_y;
	viewprops.rect_size[0] = rect_size_x ? rect_size_x : (glwidth / vm_scale);
	viewprops.rect_size[1] = rect_size_y ? rect_size_y : (glheight / vm_scale);
	if (afov > 0)
		viewprops.afov = afov;
	viewprops.drawsbar = false;
	viewprops.drawcrosshair = false;
	VectorCopy(viewang, viewprops.angles);

	memset(&ed, 0, sizeof(ed));

	/* Precache and fetch model for size info + modelindex */
	if (strcmp(s_lastmodel, modelname))
	{
		q_strlcpy(s_lastmodel, modelname, sizeof(s_lastmodel));
		s_frame = firstframe;
		s_frame2 = 0;
		s_lerpfrac = 0;
	}

	/* Load model resource and get mins/maxs for centering */
	mdl = Mod_ForName(modelname, false);

	if (!zbias && mdl)
	{
		zbias = ((mdl->mins[2] - mdl->maxs[2]) * 0.5f) - mdl->mins[2];
	}
	if (fit_to_box && mdl && (mdl->type == mod_alias || mdl->type == mod_sprite))
	{
		if (distance_scale <= 0.0f)
			distance_scale = 1.0f;
		vieworg[0] = -MenuPreview_ModelFitDistance(mdl, afov, viewprops.rect_size[0], viewprops.rect_size[1]) *
			CLAMP(0.25f, distance_scale, 4.0f);
	}
	VectorCopy(vieworg, viewprops.origin);

	if (spin)
	{
		/* Spin the model around the Y axis */
		s_angles_y += 45.0f * (float)host_frametime;
		if (s_angles_y >= 360.0f)
			s_angles_y -= 360.0f;
		model_yaw = s_angles_y;
		model_pitch = 0.0f;
	}
	else
	{
		model_pitch = CLAMP(-89.0f, model_pitch, 89.0f);
	}

	/* Optional simple frame animation */
	if (framecount > 0 || shootframes > 0)
	{
		s_lerpfrac -= 10.0f * (float)host_frametime;
		while (s_lerpfrac < 0)
		{
			s_lerpfrac += 1.0f;
			s_frame2 = s_frame;
			s_frame += 1.0f;

			if (spin && s_angles_y >= 170.0f && shootframes > 0)
			{
				if (s_frame == shootframe + shootframes)
				{
					s_frame = firstframe;
					s_angles_y -= 360.0f;
				}
				else if (s_frame < shootframe || s_frame >= shootframe + shootframes)
				{
					s_frame = shootframe;
				}
			}
			else
			{
				if (s_frame < firstframe || s_frame >= firstframe + framecount)
					s_frame = firstframe;
			}
		}
	}
	else
	{
		s_frame = 0;
		s_frame2 = 0;
		s_lerpfrac = 0;
	}

	VectorClear(ed.v.origin);
	ed.v.origin[2] = zbias;
	VectorClear(ed.v.angles);
	ed.v.angles[0] = model_pitch;
	ed.v.angles[1] = model_yaw;
	ed.v.skin = 0;
	ed.v.frame = s_frame;
	/* Colour mapping: RGB > legacy > fallback */
	scoreboard_t* saved_scores = NULL;
	int saved_maxclients = 0;
	qboolean saved_score_state = false;
	static scoreboard_t preview_sb; /* static to keep stable address during draw */

	if (g_menu_preview_hasrgb)
	{
		saved_scores = cl.scores;
		saved_maxclients = cl.maxclients;
		saved_score_state = true;
		memset(&preview_sb, 0, sizeof(preview_sb));
		preview_sb.shirt.type = 2;
		preview_sb.shirt.basic = 0;
		preview_sb.shirt.rgb[0] = g_menu_preview_toprgb[0];
		preview_sb.shirt.rgb[1] = g_menu_preview_toprgb[1];
		preview_sb.shirt.rgb[2] = g_menu_preview_toprgb[2];
		preview_sb.pants.type = 2;
		preview_sb.pants.basic = 0;
		preview_sb.pants.rgb[0] = g_menu_preview_bottomrgb[0];
		preview_sb.pants.rgb[1] = g_menu_preview_bottomrgb[1];
		preview_sb.pants.rgb[2] = g_menu_preview_bottomrgb[2];
		cl.scores = &preview_sb;
		cl.maxclients = 1;
		ed.v.colormap = 1; /* scoreboard index */
	}
	else if (g_menu_preview_hascolors)
	{
		if (gl_load24bit.value <= 0 || gl_load24bit_skins.value <= 0)
		{
			ed.v.colormap = 4096 | ((g_menu_preview_top & 15) << 4) | (g_menu_preview_bottom & 15);
		}
		else
		{
			saved_scores = cl.scores;
			saved_maxclients = cl.maxclients;
			saved_score_state = true;
			memset(&preview_sb, 0, sizeof(preview_sb));
			preview_sb.shirt.type = 1;
			preview_sb.shirt.basic = (g_menu_preview_top & 15);
			preview_sb.pants.type = 1;
			preview_sb.pants.basic = (g_menu_preview_bottom & 15);
			cl.scores = &preview_sb;
			cl.maxclients = 1;
			ed.v.colormap = 1; /* scoreboard index */
		}
	}
	else
	{
		ed.v.colormap = cl.viewentity; /* fallback to local player's scoreboard colours */
	}

	/* bind modelindex */
	{
		extern int CL_Precache_Model(const char* name);
		int mi = CL_Precache_Model(modelname);
		ed.v.modelindex = mi;
	}

	PR_addentity_internalNew(&ed, s_frame2, s_lerpfrac, cl.time, cl.time);
	PF_cl_renderscene();

	PR_SwitchQCVM(oldvm);
	if (saved_score_state)
	{
		cl.scores = saved_scores;
		cl.maxclients = saved_maxclients;
	}
	menuvm->GetModel = old_GetModel;
}

static void DrawSpinningModelToMenuPixelsInternal(const char* modelname,
	float pixel_x, float pixel_y,
	float pixel_w, float pixel_h,
	float afov,
	float zbias,
	float firstframe, float framecount,
	float shootframe, float shootframes,
	qboolean fit_to_box,
	qboolean spin,
	float model_yaw, float model_pitch,
	float distance_scale)
{
	/* Offscreen FBO: render model, then draw textured quad at pixel rect. */
	if (MenuPreviewFBO_Ensure((int)pixel_w, (int)pixel_h))
	{
		GLint oldVP[4];
		glGetIntegerv(GL_VIEWPORT, oldVP);

		GL_BindFramebufferFunc(GL_FRAMEBUFFER, preview_fbo.fbo);
		glViewport(0, 0, preview_fbo.w, preview_fbo.h);
		r_gl_clearcolor[0] = r_gl_clearcolor[1] = r_gl_clearcolor[2] = r_gl_clearcolor[3] = 0.0f;
		glClearColor(0, 0, 0, 0);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

		float prev_override = g_menu_vm_scale_override;
		extern int glx, gly, glwidth, glheight;
		int old_glx = glx, old_gly = gly, old_glw = glwidth, old_glh = glheight;
		glx = 0; gly = 0; glwidth = preview_fbo.w; glheight = preview_fbo.h;
		g_menu_vm_scale_override = 1.0f;
		/* Render with viewport at (0,0,pw,ph) */
		DrawSpinningModelToMenu(modelname,
			0.0f, 0.0f,
			(float)preview_fbo.w, (float)preview_fbo.h,
			afov, zbias,
			firstframe, framecount, shootframe, shootframes,
			fit_to_box,
			spin, model_yaw, model_pitch, distance_scale);
		g_menu_vm_scale_override = prev_override;
		glx = old_glx; gly = old_gly; glwidth = old_glw; glheight = old_glh;

		/* Back to the frame's output target and draw textured quad in pixel space */
		GL_BindFramebufferFunc(GL_FRAMEBUFFER, GLSLGamma_SceneFBO());
		glViewport(oldVP[0], oldVP[1], oldVP[2], oldVP[3]);
		/* Convert back to CANVAS_MENU virtual units for the textured quad */
		/* Exact inverse of the menu-to-pixel mapping callers used
		   (Draw_GetMenuTransform: slot origin plus truncated slot scale). */
		menucanvas_t mc;
		Draw_GetMenuCanvas(&mc);
		float sx = mc.slot_w / 640.0f;
		float sy = mc.slot_h / 200.0f;
		float mx = (pixel_x - (glx + mc.ox)) / sx;
		float my = (pixel_y - (gly + mc.oy_bottom)) / sy;
		float mw = pixel_w / sx;
		float mh = pixel_h / sy;
		GL_SetCanvas(CANVAS_MENU);
		MenuPreview_DrawQuad(preview_fbo.color_tex, mx, my, mw, mh);
		return;
	}

	/* Fallback: draw directly into backbuffer (pixel space) if FBO unsupported */
	float prev_override = g_menu_vm_scale_override;
	g_menu_vm_scale_override = 1.0f;
	DrawSpinningModelToMenu(modelname,
		pixel_x, pixel_y,
		pixel_w, pixel_h,
		afov, zbias,
		firstframe, framecount, shootframe, shootframes,
		fit_to_box,
		spin, model_yaw, model_pitch, distance_scale);
	g_menu_vm_scale_override = prev_override;
}

void DrawSpinningModelToMenuPixels(const char* modelname,
	float pixel_x, float pixel_y,
	float pixel_w, float pixel_h,
	float afov,
	float zbias,
	float firstframe, float framecount,
	float shootframe, float shootframes)
{
	DrawSpinningModelToMenuPixelsInternal(modelname,
		pixel_x, pixel_y, pixel_w, pixel_h,
		afov, zbias,
		firstframe, framecount, shootframe, shootframes,
		false,
		true, 0.0f, 0.0f, 1.0f);
}

void DrawOrbitModelToMenuPixelsFit(const char* modelname,
	float pixel_x, float pixel_y,
	float pixel_w, float pixel_h,
	float afov,
	float zbias,
	float firstframe, float framecount,
	float shootframe, float shootframes,
	float model_yaw, float model_pitch,
	float distance_scale)
{
	float saved_outline = r_outline.value;

	r_outline.value = 0.0f;
	DrawSpinningModelToMenuPixelsInternal(modelname,
		pixel_x, pixel_y, pixel_w, pixel_h,
		afov, zbias,
		firstframe, framecount, shootframe, shootframes,
		true,
		false, model_yaw, model_pitch, distance_scale);
	r_outline.value = saved_outline;
}

void PR_SetMenuPreviewLegacyColors(int top, int bottom)
{
	if (top >= 0 && top <= 13 && bottom >= 0 && bottom <= 13)
	{
		g_menu_preview_hascolors = true;
		g_menu_preview_top = top;
		g_menu_preview_bottom = bottom;
	}
	else
	{
		g_menu_preview_hascolors = false;
		g_menu_preview_top = g_menu_preview_bottom = 0;
	}
}

/* Set or clear true-RGB preview colours for menu preview.
   Pass negatives to disable. */
void PR_SetMenuPreviewRGBColors(int top_r, int top_g, int top_b,
	int bot_r, int bot_g, int bot_b)
{
	if (top_r >= 0 && top_r <= 255 && top_g >= 0 && top_g <= 255 && top_b >= 0 && top_b <= 255 &&
		bot_r >= 0 && bot_r <= 255 && bot_g >= 0 && bot_g <= 255 && bot_b >= 0 && bot_b <= 255)
	{
		g_menu_preview_hasrgb = true;
		g_menu_preview_toprgb[0] = (unsigned char)top_r;
		g_menu_preview_toprgb[1] = (unsigned char)top_g;
		g_menu_preview_toprgb[2] = (unsigned char)top_b;
		g_menu_preview_bottomrgb[0] = (unsigned char)bot_r;
		g_menu_preview_bottomrgb[1] = (unsigned char)bot_g;
		g_menu_preview_bottomrgb[2] = (unsigned char)bot_b;
	}
	else
	{
		g_menu_preview_hasrgb = false;
		g_menu_preview_toprgb[0] = g_menu_preview_toprgb[1] = g_menu_preview_toprgb[2] = 0;
		g_menu_preview_bottomrgb[0] = g_menu_preview_bottomrgb[1] = g_menu_preview_bottomrgb[2] = 0;
	}
}

static void PF_cl_genProjectMatricies(const refdef_t *refdef, mat4_t viewproj)
{
	mat4_t view;
	mat4_t proj;

	// Project against the unwarped view for input coordinates.
	R_BuildViewProjection(&viewprops.scene.projection, refdef->fov_x, refdef->fov_y, 0, proj);
	Matrix4_ViewMatrix(refdef->viewangles, refdef->vieworg, view);

	//combine
	Matrix4_Multiply(proj, view, viewproj);
}

//vector(vector v) unproject
//Transform a 2d screen-space point (with depth) into a 3d world-space point, according the various origin+angle+fov etc settings set via setproperty.
static void PF_cl_unproject(void)
{
	mat4_t viewproj, viewproj_inv;
	vec4_t pos, res;
	float s = PR_GetVMScale();
	VectorCopy(G_VECTOR(OFS_PARM0), pos);

	if (!PF_cl_computerefdef(&r_refdef))	//determine correct vrect (in pixels), and compute fovxy accordingly. this could be cached...
	{
		VectorClear(G_VECTOR(OFS_RETURN));
		return;
	}
	PF_cl_genProjectMatricies(&r_refdef, viewproj);
	Matrix4_Invert(viewproj, viewproj_inv);

	//convert virtual coords to (pixel) screenspace
	pos[0] *= s;
	pos[1] *= s;

	//convert to viewport (0-1 within vrect)...
	pos[0] = (pos[0]-r_refdef.vrect.x)/r_refdef.vrect.width;
	pos[1] = (pos[1]-r_refdef.vrect.y)/r_refdef.vrect.height;
	pos[1] = 1-pos[1];	//matricies for opengl are bottom-up.

	//convert to clipspace (+/- 1)
	pos[0] = pos[0]*2-1;
	pos[1] = pos[1]*2-1;
	pos[2] = pos[2]*2-1;	//input_z==0 means near clip plane.

	//don't allow 1 here as that causes issues with infinite far clip plane maths, and some DP mods abuse it with depth values much larger than 1.
	if (pos[2] >= 1)
		pos[2] = 0.999999;
	//w coord is 1... yay 4*4 matricies.
	pos[3] = 1;

	//transform our point...
	Matrix4_Transform4(viewproj_inv, pos, res);

	//result is then res_xyz/res_w. we don't really care for interpolating texture projection...
	VectorScale(res, 1/res[3], G_VECTOR(OFS_RETURN));
}
//vector(vector v) project
//Transform a 3d world-space point into a 2d screen-space point, according the various origin+angle+fov etc settings set via setproperty.
static void PF_cl_project(void)
{
	mat_t viewproj[16];
	vec4_t pos, res;
	float s = PR_GetVMScale();
	VectorCopy(G_VECTOR(OFS_PARM0), pos);
	pos[3] = 1;	//w is always 1.

	if (!PF_cl_computerefdef(&r_refdef))	//determine correct vrect (in pixels), and compute fovxy accordingly. this could be cached...
	{
		VectorClear(G_VECTOR(OFS_RETURN));
		return;
	}
	PF_cl_genProjectMatricies(&r_refdef, viewproj);

	Matrix4_Transform4(viewproj, pos, res);
	VectorScale(res, 1/res[3], res);
	if (res[3] < 0)
		res[2] *= -1;	//oops... keep things behind us behind... this allows it to act as an error condition.

	//clipspace to viewport
	res[0] = (1+res[0])/2;
	res[1] = (1+res[1])/2;
	res[1] = 1-res[1]; //matricies for opengl are bottom-up.

	//viewport to screenspace (0-1 within vrect)...
	res[0] = r_refdef.vrect.x + r_refdef.vrect.width *res[0];
	res[1] = r_refdef.vrect.y + r_refdef.vrect.height*res[1];

	//screenspace to virtual
	res[0] /= s;
	res[1] /= s;

	VectorCopy(res, G_VECTOR(OFS_RETURN));
}


static void PF_cs_checkfrustum(void)
{
	const float *origin = G_VECTOR(OFS_PARM0);
	float radius = G_FLOAT(OFS_PARM1);
	refdef_t refdef;
	mat4_t viewproj;
	int axis, sign;

	G_INT(OFS_RETURN) = false;
	if (!isfinite(radius) || radius < 0 || !PF_cl_computerefdef(&refdef))
		return;
	PF_cl_genProjectMatricies(&refdef, viewproj);

	// OpenGL clips each axis to [-w, w]. The planes are row 4 +/- rows 1-3
	// of the column-major matrix. Scale the radius by the normal length.
	for (axis = 0; axis < 3; ++axis)
		for (sign = -1; sign <= 1; sign += 2)
		{
			double x = viewproj[3] + sign * (double)viewproj[axis];
			double y = viewproj[7] + sign * (double)viewproj[axis + 4];
			double z = viewproj[11] + sign * (double)viewproj[axis + 8];
			double w = viewproj[15] + sign * (double)viewproj[axis + 12];
			double distance = x * origin[0] + y * origin[1] + z * origin[2] + w;

			if (!isfinite(distance) || distance < -radius * sqrt(x*x + y*y + z*z))
				return;
		}
	G_INT(OFS_RETURN) = true;
}

static void PF_cs_setlistener(void)
{
	float *origin = G_VECTOR(OFS_PARM0);
	float *forward = G_VECTOR(OFS_PARM1);
	float *right = G_VECTOR(OFS_PARM2);
	float *up = G_VECTOR(OFS_PARM3);
//	int reverbtype = (qcvm->argc <= 4)?0:G_FLOAT(OFS_PARM4);

	cl.listener_defined = true;	//lasts until the next video frame.
	VectorCopy(origin, cl.listener_origin);
	VectorCopy(forward, cl.listener_axis[0]);
	VectorCopy(right, cl.listener_axis[1]);
	VectorCopy(up, cl.listener_axis[2]);
}

static void PF_cs_rotatemoves(void)
{
	vec3_t basis[3], forward, up, rotatedforward, rotatedup;
	float *angles = G_VECTOR(OFS_PARM0);
	size_t i;
	int j;
	if (qcvm->nogameaccess || (qcvm->argc > 1 && G_FLOAT(OFS_PARM1) != 0) ||
		!isfinite(angles[0]) || !isfinite(angles[1]) || !isfinite(angles[2]))
		return;
	AngleVectors(angles, basis[0], basis[1], basis[2]);
	VectorScale(basis[1], -1, basis[1]);
	for (i = 0; i < countof(cl.movecmds); i++)
	{
		usercmd_t *cmd = &cl.movecmds[i];
		if ((int)cmd->sequence <= cl.ackedmovemessages || cmd->sequence >= (unsigned int)cl.movemessages)
			continue;
		AngleVectors(cmd->viewangles, forward, NULL, up);
		for (j = 0; j < 3; j++)
		{
			rotatedforward[j] = DotProduct(forward, basis[j]);
			rotatedup[j] = DotProduct(up, basis[j]);
		}
		VectorAngles(rotatedforward, rotatedup, cmd->viewangles);
	}
}

static void PF_cs_getinputstate(void)
{
	int seq;
	G_FLOAT(OFS_RETURN) = false;
	if (qcvm->nogameaccess || !PR_IndexFromFloat(G_FLOAT(OFS_PARM0), INT_MAX, &seq) ||
		seq > cl.movemessages || (qcvm->argc > 1 && G_FLOAT(OFS_PARM1) != 0))
		return;

	if (seq == cl.movemessages)
	{
		// CL_SendCmd can advance movemessages after the last CL_AccumulateCmd.
		usercmd_t pending = cl.pendingcmd;
		pending.sequence = seq;
		VectorCopy(cl.viewangles, pending.viewangles);
		PR_GetSetInputs(&pending, true);
	}
	else
	{
		usercmd_t *cmd = &cl.movecmds[seq & MOVECMDS_MASK];
		if (cmd->sequence != (unsigned int)seq)
			return;
		PR_GetSetInputs(cmd, true);
	}
	G_FLOAT(OFS_RETURN) = true;
}

static void PF_touchtriggers (void)
{
	edict_t	*e;
	float	*org;

	e = (qcvm->argc > 0)?G_EDICT(OFS_PARM0):G_EDICT(pr_global_struct->self);
	if (qcvm->argc > 1)
	{
		org = G_VECTOR(OFS_PARM1);
		VectorCopy (org, e->v.origin);
	}
	SV_LinkEdict (e, true);
}

static void PF_checkpvs (void)
{
	float *org = G_VECTOR(OFS_PARM0);
	edict_t *ed = G_EDICT(OFS_PARM1);

	mleaf_t *leaf = Mod_PointInLeaf (org, qcvm->worldmodel);
	byte *pvs = Mod_LeafPVS (leaf, qcvm->worldmodel); //johnfitz -- worldmodel as a parameter
	unsigned int i;

	for (i=0 ; i < ed->num_leafs ; i++)
	{
		if (pvs[ed->leafnums[i] >> 3] & (1 << (ed->leafnums[i]&7) ))
		{
			G_FLOAT(OFS_RETURN) = true;
			return;
		}
	}

	G_FLOAT(OFS_RETURN) = false;
}

enum getrenderentityfield_e
{
	//DP's range
	GE_MAXENTS			= -1,
	GE_ACTIVE			= 0,
	GE_ORIGIN			= 1,
	GE_FORWARD			= 2,
	GE_RIGHT			= 3,
	GE_UP				= 4,
	GE_SCALE			= 5,
	GE_ORIGINANDVECTORS	= 6,
	GE_ALPHA			= 7,
	GE_COLORMOD			= 8,
	GE_PANTSCOLOR		= 9,
	GE_SHIRTCOLOR		= 10,
	GE_SKIN				= 11,
	GE_MINS				= 12,
	GE_MAXS				= 13,
	GE_ABSMIN			= 14,
	GE_ABSMAX			= 15,
	GE_LIGHT			= 16,

	//FTE's range.
	GE_MODELINDEX		= 200,
	GE_MODELINDEX2		= 201,
	GE_EFFECTS			= 202,
	GE_FRAME			= 203,
	GE_ANGLES			= 204,
	GE_FATNESS			= 205,
	GE_DRAWFLAGS		= 206,
	GE_ABSLIGHT			= 207,
	GE_GLOWMOD			= 208,
	GE_GLOWSIZE			= 209,
	GE_GLOWCOLOUR		= 210,
	GE_RTSTYLE			= 211,
	GE_RTPFLAGS			= 212,
	GE_RTCOLOUR			= 213,
	GE_RTRADIUS			= 214,
	GE_TAGENTITY		= 215,
	GE_TAGINDEX			= 216,
	GE_GRAVITYDIR		= 217,
	GE_TRAILEFFECTNUM	= 218,
};
static void PF_cl_getrenderentity(void)
{
	vec3_t tmp;
	float entitynum = G_FLOAT(OFS_PARM0);
	float field = G_FLOAT(OFS_PARM1);
	enum getrenderentityfield_e fldnum;
	entity_t *ent;
	const entity_state_t *state;
	float *result = G_VECTOR(OFS_RETURN);

	VectorClear(result);
	if (!isfinite(field) || field < GE_MAXENTS || field > GE_TRAILEFFECTNUM)
		return;
	fldnum = (enum getrenderentityfield_e)field;
	if (qcvm->nogameaccess)
	{
		Con_Printf("PF_getrenderentity: not permitted\n");
		return;
	}
	if (fldnum == GE_MAXENTS)
	{
		result[0] = cl.num_entities;
		return;
	}
	if (!isfinite(entitynum) || entitynum < 0 || entitynum >= cl.num_entities)
		return;
	ent = &cl.entities[(size_t)entitynum];
	if (!ent->model)
		return;
	state = &ent->netstate;

	switch (fldnum)
	{
	case GE_ACTIVE:
		G_FLOAT(OFS_RETURN+0) = true;
		break;
	case GE_ORIGIN:
		VectorCopy(ent->origin, G_VECTOR(OFS_RETURN));
		break;
	case GE_ORIGINANDVECTORS:
		VectorCopy(ent->origin, G_VECTOR(OFS_RETURN));
		VectorCopy(ent->angles, tmp);
		if (ent->model->type == mod_alias)
			tmp[0] *= -1;
		AngleVectors(tmp, pr_global_struct->v_forward, pr_global_struct->v_right, pr_global_struct->v_up);
		break;
	case GE_FORWARD:
		VectorCopy(ent->angles, tmp);
		if (ent->model->type == mod_alias)
			tmp[0] *= -1;
		AngleVectors(tmp, G_VECTOR(OFS_RETURN), tmp, tmp);
		break;
	case GE_RIGHT:
		VectorCopy(ent->angles, tmp);
		if (ent->model->type == mod_alias)
			tmp[0] *= -1;
		AngleVectors(tmp, tmp, G_VECTOR(OFS_RETURN), tmp);
		break;
	case GE_UP:
		VectorCopy(ent->angles, tmp);
		if (ent->model->type == mod_alias)
			tmp[0] *= -1;
		AngleVectors(tmp, tmp, tmp, G_VECTOR(OFS_RETURN));
		break;
	case GE_SCALE:
		G_FLOAT(OFS_RETURN+0) = ENTSCALE_DECODE(state->scale);
		break;
	case GE_ALPHA:
		G_FLOAT(OFS_RETURN+0) = ENTALPHA_DECODE(ent->alpha);
		break;
	case GE_COLORMOD:
		G_FLOAT(OFS_RETURN+0) = state->colormod[0] / 32.0;
		G_FLOAT(OFS_RETURN+1) = state->colormod[1] / 32.0;
		G_FLOAT(OFS_RETURN+2) = state->colormod[2] / 32.0;
		break;
	case GE_PANTSCOLOR:
	case GE_SHIRTCOLOR:
		{
			int cm = state->colormap;
			qboolean shirt = fldnum == GE_SHIRTCOLOR;
			plcolour_t colour;
			byte *pal;

			// Network colormaps are one-based player slots or two packed palette ranges.
			if (!(state->eflags & EFLAGS_COLOURMAPPED) && cm >= 1 && cm <= cl.maxclients && cl.scores)
				colour = shirt ? cl.scores[cm - 1].shirt : cl.scores[cm - 1].pants;
			else
				colour = CL_PLColours_FromLegacy(shirt ? cm >> 4 : cm);
			pal = CL_PLColours_ToRGB(&colour);
			for (int i = 0; i < 3; ++i)
				result[i] = pal[i] / 255.0f;
		}
		break;
	case GE_SKIN:
		G_FLOAT(OFS_RETURN+0) = ent->skinnum;
		break;
	case GE_MINS:
	case GE_MAXS:
	case GE_ABSMIN:
	case GE_ABSMAX:
		{
			qboolean upper = fldnum == GE_MAXS || fldnum == GE_ABSMAX;
			qboolean absolute = fldnum == GE_ABSMIN || fldnum == GE_ABSMAX;
			unsigned int solid = state->solidsize;

			if (solid == ES_SOLID_NOT || solid == ES_SOLID_BSP)
			{
				vec3_t mins, maxs;

				R_GetEntityBounds(ent, mins, maxs);
				memcpy(result, upper ? maxs : mins, sizeof(vec3_t));
				if (!absolute)
					VectorSubtract(result, ent->origin, result);
			}
			else
			{
				result[0] = result[1] = (upper ? 1 : -1) * (int)(solid & 255);
				result[2] = upper ? (int)(solid >> 16) - 32768 : -(int)((solid >> 8) & 255);
				if (absolute)
					VectorAdd(ent->origin, result, result);
			}
		}
		break;
	case GE_LIGHT:
		R_GetEntityLightColor(ent, result);
		break;
	case GE_MODELINDEX:
		G_FLOAT(OFS_RETURN+0) = state->modelindex;
		break;
	case GE_MODELINDEX2:
		result[0] = state->modelindex2;
		break;
	case GE_EFFECTS:
		G_FLOAT(OFS_RETURN+0) = ent->effects;
		break;
	case GE_FRAME:
		G_FLOAT(OFS_RETURN+0) = ent->frame;
		break;
	case GE_ANGLES:
		VectorCopy(ent->angles, G_VECTOR(OFS_RETURN));
		break;
	case GE_FATNESS:
		result[0] = state->fatness;
		break;
	case GE_DRAWFLAGS:
		result[0] = state->drawflags;
		break;
	case GE_ABSLIGHT:
		result[0] = state->abslight;
		break;
	case GE_GLOWMOD:
		result[0] = state->glowmod[0] * (1.0f / 32);
		result[1] = state->glowmod[1] * (1.0f / 32);
		result[2] = state->glowmod[2] * (1.0f / 32);
		break;
	case GE_GLOWSIZE:
		result[0] = state->glowsize;
		break;
	case GE_GLOWCOLOUR:
		result[0] = state->glowcolour;
		break;
	case GE_RTSTYLE:
		result[0] = state->lightstyle;
		break;
	case GE_RTPFLAGS:
		result[0] = state->lightpflags;
		break;
	case GE_RTCOLOUR:
		result[0] = state->light[0] * (1.0f / 1024);
		result[1] = state->light[1] * (1.0f / 1024);
		result[2] = state->light[2] * (1.0f / 1024);
		break;
	case GE_RTRADIUS:
		result[0] = state->light[3];
		break;
	case GE_TAGENTITY:
		G_FLOAT(OFS_RETURN+0) = state->tagentity;
		break;
	case GE_TAGINDEX:
		G_FLOAT(OFS_RETURN+0) = state->tagindex;
		break;
	case GE_GRAVITYDIR:
		if (!state->gravitydir[0] && !state->gravitydir[1])
			result[2] = -1;
		else
		{
			tmp[0] = (192 + state->gravitydir[0]) * (360.0f / 256);
			tmp[1] = state->gravitydir[1] * (360.0f / 256);
			tmp[2] = 0;
			AngleVectors(tmp, result, NULL, NULL);
		}
		break;
	case GE_TRAILEFFECTNUM:
		G_FLOAT(OFS_RETURN+0) = state->traileffectnum;
		break;

	case GE_MAXENTS:
	default:
		Con_Printf("PF_cl_getrenderentity(,%i): not implemented\n", fldnum);
		break;
	}
}


/*
==============
Various QuakeEX-compatible builtins in order to run the rerelease's progs
==============
*/
static const char* PR_GetStringArg(int idx, void* userdata)
{
	if (userdata)
		idx += *(int*)userdata;
	if (idx < 0 || idx >= qcvm->argc)
		return "";
	return LOC_GetString(G_STRING(OFS_PARM0 + idx * 3));
}
const char *PR_VarString_qex (int	first)
{
	static char out[1024];
	const char *format;
	size_t s;
	int offset = first + 1;

	out[0] = 0;
	s = 0;

	if (first >= qcvm->argc)
		return out;

	format = LOC_GetString(G_STRING((OFS_PARM0 + first * 3)));
	first++;
	s = LOC_Format(format, PR_GetStringArg, &offset, out, sizeof(out));

	if (s > 255)
	{
		if (!dev_overflows.varstring || dev_overflows.varstring + CONSOLE_RESPAM_TIME < realtime)
		{
			Con_DWarning("PF_VarString: %i characters exceeds standard limit of 255 (max = %d).\n", (int) s, (int)(sizeof(out) - 1));
			dev_overflows.varstring = realtime;
		}
	}
	return out;
}
static void PF_ex_finaleFinished (void)
{
	G_FLOAT(OFS_RETURN) = 0;
}
static void PF_ex_bprint (void)
{
	const char		*s = PR_VarString_qex(0);
	SV_BroadcastPrintf ("%s", s);
}
static void PF_ex_sprint (void)
{
	int entnum = G_EDICTNUM(OFS_PARM0);
	const char *s = PR_VarString_qex(1);
	client_t	*client;
	if (entnum < 1 || entnum > svs.maxclients)
	{
		Con_Printf ("tried to sprint to a non-client\n");
		return;
	}
	client = &svs.clients[entnum-1];
	MSG_WriteChar (&client->message,svc_print);
	MSG_WriteString (&client->message, s );
}
static void PF_ex_centerprint (void)
{
	int entnum = G_EDICTNUM(OFS_PARM0);
	const char *s = PR_VarString_qex(1);
	client_t	*client;
	if (entnum < 1 || entnum > svs.maxclients)
	{
		Con_Printf ("tried to sprint to a non-client\n");
		return;
	}
	client = &svs.clients[entnum-1];
	MSG_WriteChar (&client->message,svc_centerprint);
	MSG_WriteString (&client->message, s);
}
static void PF_ex_CheckPlayerEXFlags (void)
{
	int		entnum = G_EDICTNUM(OFS_PARM0);
	client_t	*client;
	char		value[16];
	float		w_switch, b_switch;

	G_FLOAT(OFS_RETURN) = 0;
	if (entnum < 1 || entnum > svs.maxclients)
		return;

	client = &svs.clients[entnum-1];
	w_switch = Q_atof(Info_GetKey(client->userinfo, "w_switch", value, sizeof(value)));
	b_switch = Q_atof(Info_GetKey(client->userinfo, "b_switch", value, sizeof(value)));
	if ((w_switch != 0 && w_switch < 8) || (b_switch != 0 && b_switch < 8))
		G_FLOAT(OFS_RETURN) = 2; /* PEF_CHANGENEVER */
}
static void PF_ex_walkpathtogoal (void)
{
	G_FLOAT(OFS_RETURN) = 0; /* PATH_ERROR (pretend there's no waypoints) */
}
static void PF_ex_bot_movetopoint (void)
{
	G_FLOAT(OFS_RETURN) = 0; /* BOT_GOAL_ERROR (pretend there's no waypoints) */
}
static void PF_ex_bot_followentity (void)
{
	G_FLOAT(OFS_RETURN) = 0; /* BOT_GOAL_ERROR (pretend there's no waypoints) */
}
static void PF_ex_localsound (void)
{
	const char	*sample;
	int		entnum;

	entnum = G_EDICTNUM(OFS_PARM0);
	sample = G_STRING(OFS_PARM1);
	if (entnum < 1 || entnum > svs.maxclients) {
		Con_Printf ("tried to localsound to a non-client\n");
		return;
	}
	SV_LocalSound (&svs.clients[entnum-1], sample);
}

#ifdef PSET_SCRIPT
#define PF_SCRIPT_CLIENT(func) func
#else
#define PF_SCRIPT_CLIENT(func) NULL
#endif

//A quick note on number ranges.
//0: automatically assigned. more complicated, but no conflicts over numbers, just names...
//   NOTE: #0 is potentially ambiguous - vanilla will interpret it as instruction 0 (which is normally reserved) rather than a builtin.
//         if such functions were actually used, this would cause any 64bit engines that switched to unsigned types to crash due to an underflow.
//         we do some sneaky hacks to avoid changes to the vm... because we're evil.
//0-199: free for all.
//200-299: fte's random crap
//300-399: csqc's random crap
//400+: dp's random crap
static struct
{
	const char *name;
	builtin_t ssqcfunc;
	builtin_t csqcfunc;
	int documentednumber;
	builtin_t menufunc;
	int documentednumber_menuqc;
	const char *typestr;
	const char *desc;
	int number;
	int number_menuqc;
} extensionbuiltins[] = 
#define PF_NoSSQC NULL
#define PF_NoCSQC NULL
#define PF_FullCSQCOnly NULL
#define PF_NoMenu NULL,0
{
//QuakeEx (aka: quake rerelease). These conflict with core extensions so we don't register them by default.
	{"ex_finaleFinished",PF_ex_finaleFinished,PF_NoCSQC,		0/*79*/,PF_NoMenu,	"QSSDEP float()", "Behaviour is undocumented."},
	{"ex_localsound",	PF_ex_localsound,	PF_NoCSQC,			0/*80*/,PF_NoMenu,	"void(entity client, string sample)", "Plays a sound to the specific client at full volume without attenuation nor spacialisation."},
//Quake rerelease debug drawing; accepted for compatibility but not rendered.
	{"ex_draw_point",	PF_void_stub,		PF_NoCSQC,			0/*81*/,PF_NoMenu,	"QSSDEP void(vector point, float colormap, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_line",	PF_void_stub,		PF_NoCSQC,			0/*82*/,PF_NoMenu,	"QSSDEP void(vector start, vector end, float colormap, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_arrow",	PF_void_stub,		PF_NoCSQC,			0/*83*/,PF_NoMenu,	"QSSDEP void(vector start, vector end, float colormap, float size, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_ray",		PF_void_stub,		PF_NoCSQC,			0/*84*/,PF_NoMenu,	"QSSDEP void(vector start, vector direction, float length, float colormap, float size, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_circle",	PF_void_stub,		PF_NoCSQC,			0/*85*/,PF_NoMenu,	"QSSDEP void(vector origin, float radius, float colormap, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_bounds",	PF_void_stub,		PF_NoCSQC,			0/*86*/,PF_NoMenu,	"QSSDEP void(vector min, vector max, float colormap, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_worldtext",PF_void_stub,		PF_NoCSQC,			0/*87*/,PF_NoMenu,	"QSSDEP void(string s, vector origin, float size, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_sphere",	PF_void_stub,		PF_NoCSQC,			0/*88*/,PF_NoMenu,	"QSSDEP void(vector origin, float radius, float colormap, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_draw_cylinder",PF_void_stub,		PF_NoCSQC,			0/*89*/,PF_NoMenu,	"QSSDEP void(vector origin, float halfHeight, float radius, float colormap, float lifetime, float depthtest)", "stub. Quake rerelease debug drawing is accepted and ignored."},
	{"ex_centerprint",	PF_ex_centerprint,	PF_NoCSQC,			0/*90*/,PF_NoMenu,	"void(entity ent, string text, optional string s0, optional string s1, optional string s2, optional string s3, optional string s4, optional string s5)", "Remaster: Sends the strings to the client, which will order according to {#}. Also substitutes localised strings for $NAME strings."},
	{"ex_bprint",		PF_ex_bprint,		PF_NoCSQC,			0/*91*/,PF_NoMenu,	"void(string s, optional string s0, optional string s1, optional string s2, optional string s3, optional string s4, optional string s5, optional string s6)", "Remaster: Sends the strings to all clients, which will order them according to {#}. Also substitutes localised strings for $NAME strings."},
	{"ex_sprint",		PF_ex_sprint,		PF_NoCSQC,			0/*92*/,PF_NoMenu,	"void(entity client, string s, optional string s0, optional string s1, optional string s2, optional string s3, optional string s4, optional string s5)", "Remaster: Sends the strings to the client, which will order according to {#}. Also substitutes localised strings for $NAME strings."},
	{"ex_CheckPlayerEXFlags",PF_ex_CheckPlayerEXFlags,PF_NoCSQC,0,	PF_NoMenu,		"QSSDEP float(entity playerEnt)", "Returns PEF_CHANGENEVER for nonzero w_switch or b_switch values below QuakeWorld's always-switch threshold."},
	{"ex_walkpathtogoal",PF_ex_walkpathtogoal,PF_NoCSQC,		0,	PF_NoMenu,		"QSSDEP float(float movedist, vector goal)", "Stub, for now."},
	{"ex_bot_movetopoint",PF_ex_bot_movetopoint,PF_NoCSQC,		0,	PF_NoMenu,		"QSSDEP float(entity bot, vector point)", "Stub, for now."},
	{"ex_bot_followentity",PF_ex_bot_followentity,PF_NoCSQC,	0,	PF_NoMenu,		"QSSDEP float(entity bot, entity goal)", "Stub, for now."},


//End QuakeEx, for now. :(

	{"setmodel",		PF_NoSSQC,			PF_NoCSQC,			3,	PF_m_setmodel,		90, "void(entity ent, string modelname)", ""},
	{"precache_model",	PF_NoSSQC,			PF_NoCSQC,			20,	PF_m_precache_model,91, "string(string modelname)", ""},

	{"vectoangles2",	PF_ext_vectoangles,	PF_ext_vectoangles,	51,	PF_NoMenu, D("vector(vector fwd, optional vector up)", "Returns the angles (+x=UP) required to orient an entity to look in the given direction. The 'up' argument is required if you wish to set a roll angle, otherwise it will be limited to just monster-style turning.")},
	{"sin",				PF_Sin,				PF_Sin,				60,	PF_Sin,38, "float(float angle)"},	//60
	{"cos",				PF_Cos,				PF_Cos,				61,	PF_Cos,39, "float(float angle)"},	//61
	{"sqrt",			PF_Sqrt,			PF_Sqrt,			62,	PF_Sqrt,40, "float(float value)"},	//62
	{"anglesub", PF_NoSSQC, PF_cs_anglesub, 0, PF_NoMenu, D("float(float a, float b)", "Returns the signed angle difference in degrees, from -180 to 180.")},
	{"changepitch", PF_cs_changepitch, PF_cs_changepitch, 63, PF_NoMenu, D("void(entity ent)", "Moves self.angles_x towards self.idealpitch by up to self.pitch_speed degrees.")},
	{"getlocationname", PF_NoSSQC, PF_cs_getlocationname, 0, PF_NoMenu, D("string(vector point)", "Returns the local map location name for the point.")},
	{"getlocaluserinfo", PF_NoSSQC, PF_cs_getlocaluserinfo, 0, PF_NoMenu, D("string(float seat, string key)", "Reads the local userinfo key for seat zero.")},
	{"setlocaluserinfo", PF_NoSSQC, PF_cs_setlocaluserinfo, 0, PF_NoMenu, D("void(float seat, string key, string value)", "Sets a local userinfo key for seat zero. The engine owns reserved star keys.")},
	{"CL_RotateMoves", PF_NoSSQC, PF_cs_rotatemoves, 638, PF_NoMenu, D("void(vector angles, optional float seat)", "Rotates the recorded view angles of unacknowledged input commands for seat zero.")},
	{"setmousepos", PF_NoSSQC, PF_cs_setmousepos, 0, PF_NoMenu, D("void(vector pos)", "Positions the game cursor in virtual screen coordinates while absolute cursor mode is active.")},
	{"removeinstant", PF_NoSSQC, PF_cs_removeinstant, 0, PF_NoMenu, D("void(entity ent)", "Removes a client edict and allows immediate reuse of its slot.")},
	{"V_CalcRefdef", PF_NoSSQC, PF_cs_calcrefdef, 640, PF_NoMenu, D("void(entity viewpoint, float flags)", "Calculates the native view from the supplied entity origin, velocity and grounded state. Flags are reserved.")},
	{"getlightstyle", PF_NoSSQC, PF_cs_getlightstyle, 0, PF_NoMenu, D("string(float style, optional __out vector rgb)", "Returns the lightstyle animation and its native white modulation color.")},
	{"getlightstylergb", PF_NoSSQC, PF_cs_getlightstylergb, 0, PF_NoMenu, D("vector(float style)", "Returns the current displayed red, green and blue intensity of a lightstyle.")},
	{"tracetoss",		PF_TraceToss,		PF_TraceToss,		64,	PF_NoMenu, "void(entity ent, entity ignore)"},
	{"etos",			PF_etos,			PF_etos,			65,	PF_etos,20, "string(entity ent)"},

	{"etof",			PF_num_for_edict,	PF_num_for_edict,	0, PF_num_for_edict,79, "float(entity ent)"},
	{"ftoe",			PF_edict_for_num,	PF_edict_for_num,	0, PF_edict_for_num,80, "entity(float ent)"},
	{"infokey",			PF_infokey_s,		PF_cs_infokey,			80,	PF_NoMenu, D("string(entity e, string key)", "If e is world, returns the field 'key' from either the serverinfo or the localinfo. If e is a player, returns the value of 'key' from the player's userinfo string. There are a few special exceptions, like 'ip' which is not technically part of the userinfo.")},	//80
	{"infokeyf",		PF_infokey_f,		PF_NoCSQC,			0,	PF_NoMenu, D("float(entity e, string key)", "Identical to regular infokey, but returns it as a float instead of creating new tempstrings.")},	//80
	{"stof",			PF_stof,			PF_stof,			81,	PF_stof,21, "float(string)"},	//81
	{"multicast",		PF_multicast,		PF_NoCSQC,			82,	PF_NoMenu, D("#define unicast(pl,reli) do{msg_entity = pl; multicast('0 0 0', reli?MULITCAST_ONE_R:MULTICAST_ONE);}while(0)\n"
																				 "void(vector where, float set)", "Once the MSG_MULTICAST network message buffer has been filled with data, this builtin is used to dispatch it to the given target, filtering by pvs for reduced network bandwidth.")},	//82
	{"tracebox",		PF_tracebox,		PF_tracebox,		90,	PF_NoMenu, D("void(vector start, vector mins, vector maxs, vector end, float nomonsters, entity ent)", "Exactly like traceline, but a box instead of a uselessly thin point. Acceptable sizes are limited by bsp format, q1bsp has strict acceptable size values.")},
	{"randomvec",		PF_randomvector,	PF_randomvector,	91,	PF_randomvector,41, D("vector()", "Returns a vector with random values. Each axis is independantly a value between -1 and 1 inclusive.")},
	{"getlight",		PF_sv_getlight,		PF_cl_getlight,		92, PF_NoMenu, "vector(vector org)"},// (DP_QC_GETLIGHT),
	{"registercvar",	PF_registercvar,	PF_registercvar,	93,	PF_registercvar,42, D("float(string cvarname, string defaultvalue, optional float flags)", "Creates a new cvar on the fly. If it does not already exist, it will be given the specified value. If it does exist, this is a no-op.\nThis builtin has the limitation that it does not apply to configs or commandlines. Such configs will need to use the set or seta command causing this builtin to be a noop.\nIn engines that support it, you will generally find the autocvar feature easier and more efficient to use.")},
	{"min",				PF_min,				PF_min,				94,	PF_min,43, D("float(float a, float b, ...)", "Returns the lowest value of its arguments.")},// (DP_QC_MINMAXBOUND)
	{"max",				PF_max,				PF_max,				95,	PF_max,44, D("float(float a, float b, ...)", "Returns the highest value of its arguments.")},// (DP_QC_MINMAXBOUND)
	{"bound",			PF_bound,			PF_bound,			96,	PF_bound,45, D("float(float minimum, float val, float maximum)", "Returns val, unless minimum is higher, or maximum is less.")},// (DP_QC_MINMAXBOUND)
	{"pow",				PF_pow,				PF_pow,				97,	PF_pow,46, "float(float value, float exp)"},
	{"findfloat",		PF_findfloat,		PF_findfloat,		98, PF_findfloat,25, D("#define findentity findfloat\nentity(entity start, .__variant fld, __variant match)", "Equivelent to the find builtin, but instead of comparing strings contents, this builtin compares the raw values. This builtin requires multiple calls in order to scan all entities - set start to the previous call's return value.\nworld is returned when there are no more entities.")},	// #98 (DP_QC_FINDFLOAT)
	{"checkextension",	PF_checkextension,	PF_checkextension,	99,	PF_checkextension,1, D("float(string extname)", "Checks for an extension by its name (eg: checkextension(\"FRIK_FILE\") says that its okay to go ahead and use strcat).\nUse cvar(\"pr_checkextension\") to see if this builtin exists.")},	// #99	//darkplaces system - query a string to see if the mod supports X Y and Z.
	{"checkbuiltin",	PF_checkbuiltin,	PF_checkbuiltin,	0,	PF_checkbuiltin,0, D("float(__variant funcref)", "Checks to see if the specified builtin is supported/mapped. This is intended as a way to check for #0 functions, allowing for simple single-builtin functions.")},
	{"builtin_find",	PF_builtinsupported,PF_builtinsupported,100,PF_NoMenu, D("float(string builtinname)", "Looks to see if the named builtin is valid, and returns the builtin number it exists at.")},	// #100	//per builtin system.
	{"anglemod",		PF_anglemod,		PF_anglemod,		102,PF_NoMenu, "float(float value)"},	//telejano

	{"fopen",			PF_fopen,			PF_fopen,				110, PF_fopen,48, D("filestream(string filename, float mode, optional float mmapminsize)", "Opens a file, typically prefixed with \"data/\", for either read or write access.")},	// (FRIK_FILE)
	{"fclose",			PF_fclose,			PF_fclose,				111, PF_fclose,49, "void(filestream fhandle)"},	// (FRIK_FILE)
	{"fgets",			PF_fgets,			PF_fgets,				112, PF_fgets,50, D("string(filestream fhandle)", "Reads a single line out of the file. The new line character is not returned as part of the string. Returns the null string on EOF (use if not(string) to easily test for this, which distinguishes it from the empty string which is returned if the line being read is blank")},	// (FRIK_FILE)
	{"fputs",			PF_fputs,			PF_fputs,				113, PF_fputs,51, D("void(filestream fhandle, string s, optional string s2, optional string s3, optional string s4, optional string s5, optional string s6, optional string s7)", "Writes the given string(s) into the file. For compatibility with fgets, you should ensure that the string is terminated with a \\n - this will not otherwise be done for you. It is up to the engine whether dos or unix line endings are actually written.")},	// (FRIK_FILE)
//		{"fread",			PF_fread,			PF_fread,				0,	 PF_fread,0, D("int(filestream fhandle, void *ptr, int size)", "Reads binary data out of the file. Returns truncated lengths if the read exceeds the length of the file.")},
//		{"fwrite",			PF_fwrite,			PF_fwrite,				0,	 PF_fwrite,0, D("int(filestream fhandle, void *ptr, int size)", "Writes binary data out of the file.")},
		{"fseek",			PF_fseek,			PF_fseek,				0,	 PF_fseek,0, D("#define ftell fseek //c-compat\nint(filestream fhandle, optional int newoffset)", "Changes the current position of the file, if specified. Returns prior position, in bytes.")},
		{"fsize",			PF_fsize,			PF_fsize,				0,	 PF_fsize,0, D("int(filestream fhandle, optional int newsize)", "Returns the length of a stream in bytes. This engine does not resize streams.")},
		{"fseek64",			PF_fseek64,			PF_fseek64,				0,	 PF_fseek64,0, D("__int64(filestream fhandle, optional __int64 newoffset)", "Changes the current position of the file, if specified. Returns prior position, in bytes, or -1 for an invalid handle.")},
		{"fsize64",			PF_fsize64,			PF_fsize64,				0,	 PF_fsize64,0, D("__int64(filestream fhandle, optional __int64 newsize)", "Returns the length of a stream in bytes, or -1 for an invalid handle. This engine does not resize streams.")},
	{"strlen",			PF_strlen,			PF_strlen,			114, PF_strlen,52, "float(string s)"},	// (FRIK_FILE)
	{"strcat",			PF_strcat,			PF_strcat,			115, PF_strcat,53, "string(string s1, optional string s2, optional string s3, optional string s4, optional string s5, optional string s6, optional string s7, optional string s8)"},	// (FRIK_FILE)
	{"substring",		PF_substring,		PF_substring,		116, PF_substring,54, "string(string s, float start, float length)"},	// (FRIK_FILE)
	{"stov",			PF_stov,			PF_stov,			117, PF_stov,55, "vector(string s)"},	// (FRIK_FILE)
	{"strzone",			PF_strzone,			PF_strzone,			118, PF_strzone,56,		D("string(string s, ...)", "Create a semi-permanent copy of a string that only becomes invalid once strunzone is called on the string (instead of when the engine assumes your string has left scope).")},	// (FRIK_FILE)
	{"strunzone",		PF_strunzone,		PF_strunzone,		119, PF_strunzone,57,	D("void(string s)", "Destroys a string that was allocated by strunzone. Further references to the string MAY crash the game.")},	// (FRIK_FILE)
	{"tokenize_menuqc",	PF_Tokenize,		PF_Tokenize,		0,	PF_Tokenize,58, "float(string s)"},	//alias of tokenize's canonical #58; kept so existing source using this name still compiles
	{"localsound",		PF_NoSSQC,			PF_cl_localsound,	177,	PF_cl_localsound,65, D("void(string soundname, optional float channel, optional float volume)", "Plays a sound... locally... probably best not to call this from ssqc. Also disables reverb.\nSounds on channel 0 (the default) overlap, while a positive channel replaces the previous local sound on it. They keep playing while the game is paused.")},//	#177
	{"resourcestatus", PF_NoSSQC, PF_cs_resourcestatus, 286, PF_NoMenu, D("float(float resourcetype, float tryload, string resourcename)", "Queries model, sound, picture or texture status. Tryload can reload known models or load a picture or sound.")},
	{"getmodelindex",	PF_NoSSQC,			PF_cs_getmodelindex,			200,	PF_m_getmodelindex,200, D("float(string modelname, optional float queryonly)", "Acts as an alternative to precache_model(foo);setmodel(bar, foo); return bar.modelindex;\nIf queryonly is set and the model was not previously precached, the builtin will return 0 without needlessly precaching the model.")},
//	{"externcall",		PF_externcall,		PF_externcall,		201,	PF_NoMenu, D("__variant(float prnum, string funcname, ...)", "Directly call a function in a different/same progs by its name.\nprnum=0 is the 'default' or 'main' progs.\nprnum=-1 means current progs.\nprnum=-2 will scan through the active progs and will use the first it finds.")},
//	{"addprogs",		PF_addprogs,		PF_addprogs,		202,	PF_NoMenu, D("float(string progsname)", "Loads an additional .dat file into the current qcvm. The returned handle can be used with any of the externcall/externset/externvalue builtins.\nThere are cvars that allow progs to be loaded automatically.")},
//	{"externvalue",		PF_externvalue,		PF_externvalue,		203,	PF_NoMenu, D("__variant(float prnum, string varname)", "Reads a global in the named progs by the name of that global.\nprnum=0 is the 'default' or 'main' progs.\nprnum=-1 means current progs.\nprnum=-2 will scan through the active progs and will use the first it finds.")},
//	{"externset",		PF_externset,		PF_externset,		204,	PF_NoMenu, D("void(float prnum, __variant newval, string varname)", "Sets a global in the named progs by name.\nprnum=0 is the 'default' or 'main' progs.\nprnum=-1 means current progs.\nprnum=-2 will scan through the active progs and will use the first it finds.")},
//	{"externrefcall",	PF_externrefcall,	PF_externrefcall,	205,	PF_NoMenu, D("__variant(float prnum, void() func, ...)","Calls a function between progs by its reference. No longer needed as direct function calls now switch progs context automatically, and have done for a long time. There is no remaining merit for this function."), true},
	{"instr", PF_NoSSQC, PF_instr, 206, PF_NoMenu, D("string(string input, string token, ...)", "Returns the suffix starting at the first match, or null.")},
//	{"openportal",		PF_OpenPortal,		PF_OpenPortal,		207,	PF_NoMenu, D("void(entity portal, float state)", "Opens or closes the portals associated with a door or some such on q2 or q3 maps. On Q2BSPs, the entity should be the 'func_areaportal' entity - its style field will say which portal to open. On Q3BSPs, the entity is the door itself, the portal will be determined by the two areas found from a preceding setorigin call.")},
//	{"RegisterTempEnt", PF_RegisterTEnt,	PF_NoCSQC,			208,	PF_NoMenu, "float(float attributes, string effectname, ...)"},
//	{"CustomTempEnt",	PF_CustomTEnt,		PF_NoCSQC,			209,	PF_NoMenu, "void(float type, vector pos, ...)"},
//	{"fork",			PF_Fork,			PF_Fork,			210,	PF_NoMenu, D("float(optional float sleeptime)", "When called, this builtin simply returns. Twice.\nThe current 'thread' will return instantly with a return value of 0. The new 'thread' will return after sleeptime seconds with a return value of 1. See documentation for the 'sleep' builtin for limitations/requirements concerning the new thread. Note that QC should probably call abort in the new thread, as otherwise the function will return to the calling qc function twice also.")},
//	{"abort",			PF_Abort,			PF_Abort,			211,	PF_NoMenu, D("void(optional __variant ret)", "QC execution is aborted. Parent QC functions on the stack will be skipped, effectively this forces all QC functions to 'return ret' until execution returns to the engine. If ret is ommited, it is assumed to be 0.")},
//	{"sleep",			PF_Sleep,			PF_Sleep,			212,	PF_NoMenu, D("void(float sleeptime)", "Suspends the current QC execution thread for 'sleeptime' seconds.\nOther QC functions can and will be executed in the interim, including changing globals and field state (but not simultaneously).\nThe self and other globals will be restored when the thread wakes up (or set to world if they were removed since the thread started sleeping). Locals will be preserved, but will not be protected from remove calls.\nIf the engine is expecting the QC to return a value (even in the parent/root function), the value 0 shall be used instead of waiting for the qc to resume.")},
	{"forceinfokey",	PF_sv_forceinfokey,	PF_NoCSQC,			213,	PF_NoMenu, D("void(entity player, string key, string value)", "Directly changes a user's info without pinging off the client. Also allows explicitly setting * keys, including *spectator. Does not affect the user's config or other servers.")},
//	{"chat",			PF_chat,			PF_NoCSQC,			214,	PF_NoMenu, "void(string filename, float starttag, entity edict)"}, //(FTE_NPCCHAT)
	{"particle2",		PF_NoSSQC,	PF_SCRIPT_CLIENT(PF_cl_particle2),	215,	PF_NoMenu, "void(vector org, vector dmin, vector dmax, float colour, float effect, float count)"},
	{"particle3",		PF_NoSSQC,	PF_SCRIPT_CLIENT(PF_cl_particle3),	216,	PF_NoMenu, "void(vector org, vector box, float colour, float effect, float count)"},
	{"particle4",		PF_NoSSQC,	PF_SCRIPT_CLIENT(PF_cl_particle4),	217,	PF_NoMenu, "void(vector org, float radius, float colour, float effect, float count)"},
	{"bitshift",		PF_bitshift,		PF_bitshift,		218,	PF_bitshift,0, "float(float number, float quantity)"},
	{"te_lightningblood",PF_sv_te_lightningblood,PF_cl_te_lightningblood,			219,	PF_NoMenu, "void(vector org)"},
//	{"map_builtin",		PF_builtinsupported,PF_builtinsupported,220,	PF_NoMenu, D("float(string builtinname, float builtinnum)","Attempts to map the named builtin at a non-standard builtin number. Returns 0 on failure."), true},	//like #100 - takes 2 args. arg0 is builtinname, 1 is number to map to.
	{"strstrofs",		PF_strstrofs,		PF_strstrofs,		221,	PF_strstrofs,221, D("float(string s1, string sub, optional float startidx)", "Returns the 0-based offset of sub within the s1 string, or -1 if sub is not in s1.\nIf startidx is set, this builtin will ignore matches before that 0-based offset.")},
	{"str2chr",			PF_str2chr,			PF_str2chr,			222,	PF_str2chr,222, D("float(string str, float index)", "Retrieves the character value at offset 'index'.")},
	{"chr2str",			PF_chr2str,			PF_chr2str,			223,	PF_chr2str,223, D("string(float chr, ...)", "The input floats are considered character values, and are concatenated.")},
	{"chr2str_menuqc",	PF_NoSSQC,			PF_NoCSQC,			0,	PF_chr2str,78, D("string(float chr, ...)", "alias. fte/dp menuqc slot for chr2str; both numbers reach the same builtin")},
	{"strconv",			PF_strconv,			PF_strconv,			224,	PF_strconv,224, D("string(float ccase, float redalpha, float redchars, string str, ...)", "Converts quake chars in the input string amongst different representations.\nccase specifies the new case for letters.\n 0: not changed.\n 1: forced to lower case.\n 2: forced to upper case.\nredalpha and redchars switch between colour ranges.\n 0: no change.\n 1: Forced white.\n 2: Forced red.\n 3: Forced gold(low) (numbers only).\n 4: Forced gold (high) (numbers only).\n 5+6: Forced to white and red alternately.\nYou should not use this builtin in combination with UTF-8.")},
	{"strpad",			PF_strpad,			PF_strpad,			225,	PF_strpad,225, D("string(float pad, string str1, ...)", "Pads the string with spaces, to ensure its a specific length (so long as a fixed-width font is used, anyway). If pad is negative, the spaces are added on the left. If positive the padding is on the right.")},	//will be moved
	{"infoadd",			PF_infoadd,			PF_infoadd,			226,	PF_infoadd,226, D("string(infostring old, string key, string value)", "Returns a new tempstring infostring with the named value changed (or added if it was previously unspecified). Key and value may not contain the \\ character.")},
	{"infoget",			PF_infoget,			PF_infoget,			227,	PF_infoget,227, D("string(infostring info, string key)", "Reads a named value from an infostring. The returned value is a tempstring")},
//	{"strcmp",			PF_strncmp,			PF_strncmp,			228,	PF_strncmp,228, D("float(string s1, string s2)", "Compares the two strings exactly. s1ofs allows you to treat s2 as a substring to compare against, or should be 0.\nReturns 0 if the two strings are equal, a negative value if s1 appears numerically lower, and positive if s1 appears numerically higher.")},
	{"strncmp",			PF_strncmp,			PF_strncmp,			228,	PF_strncmp,228, D("#define strcmp strncmp\nfloat(string s1, string s2, optional float len, optional float s1ofs, optional float s2ofs)", "Compares up to 'len' chars in the two strings. s1ofs allows you to treat s2 as a substring to compare against, or should be 0.\nReturns 0 if the two strings are equal, a negative value if s1 appears numerically lower, and positive if s1 appears numerically higher.")},
	{"strcasecmp",		PF_strncasecmp,		PF_strncasecmp,		229,	PF_strncasecmp,229, D("float(string s1, string s2)",  "Compares the two strings without case sensitivity.\nReturns 0 if they are equal. The sign of the return value may be significant, but should not be depended upon.")},
	{"strncasecmp",		PF_strncasecmp,		PF_strncasecmp,		230,	PF_strncasecmp,230, D("float(string s1, string s2, float len, optional float s1ofs, optional float s2ofs)", "Compares up to 'len' chars in the two strings without case sensitivity. s1ofs allows you to treat s2 as a substring to compare against, or should be 0.\nReturns 0 if they are equal. The sign of the return value may be significant, but should not be depended upon.")},
	{"strtrim",			PF_strtrim,			PF_strtrim,			0,		PF_strtrim,0, D("string(string s)", "Trims the whitespace from the start+end of the string.")},
	{"calltimeofday",	PF_calltimeofday,	PF_calltimeofday,	231,	PF_NoMenu, D("void()", "Asks the engine to instantly call the qc's 'timeofday' function, before returning. For compatibility with mvdsv.\ntimeofday should have the prototype: void(float secs, float mins, float hour, float day, float mon, float year, string strvalue)\nThe strftime builtin is more versatile and less weird.")},
	{"clientstat",		PF_clientstat,		PF_NoCSQC,			232,	PF_NoMenu, D("void(float num, float type, .__variant fld)", "Specifies what data to use in order to send various stats, in a client-specific way.\n'num' should normally be between 32 and 127 for mod-defined stats. Named engine extension stats such as STAT_QSSM_WHEEL_WEAPONS may use their documented slots.\n'type' must be set to one of the EV_* constants, one of EV_FLOAT, EV_STRING, EV_INTEGER, EV_ENTITY.\nfld must be a reference to the field used, each player will be sent only their own copy of these fields.")},	//EXT_CSQC
	{"globalstat",		PF_globalstat,		PF_NoCSQC,			233,	PF_NoMenu, D("void(float num, float type, string name)", "Specifies what data to use in order to send various stats, in a non-client-specific way. num and type are as in clientstat, name however, is the name of the global to read in the form of a string (pass \"foo\").")},	//EXT_CSQC_1 actually
	{"pointerstat",		PF_pointerstat,		PF_NoCSQC,			0,		PF_NoMenu, D("void(float num, float type, __variant *address)", "Specifies what data to use in order to send various stats, in a non-client-specific way. num and type are as in clientstat, address however, is the address of the variable you would like to use (pass &foo).")},
	{"isbackbuffered",	PF_isbackbuffered,	PF_NoCSQC,			234,	PF_NoMenu, D("float(entity player)", "Returns if the given player's network buffer will take multiple network frames in order to clear. If this builtin returns non-zero, you should delay or reduce the amount of reliable (and also unreliable) data that you are sending to that client.")},
	{"rotatevectorsbyangle", PF_rotatevectorsbyangles, PF_rotatevectorsbyangles, 235, PF_NoMenu, D("void(vector angles)", "Rotates the current forward, right, and up vectors using Quake mesh angles.")},
	{"rotatevectorsbyvectors", PF_rotatevectorsbymatrix, PF_rotatevectorsbymatrix, 236, PF_NoMenu, D("void(vector forward, vector right, vector up)", "Composes the current forward, right, and up vectors with the supplied basis.")},
//	{"skinforname",		PF_skinforname,		PF_skinforname,		237,	"float(float mdlindex, string skinname)"},		// #237
	{"shaderforname",	PF_NoSSQC,			PF_cl_shaderforname,	238,	PF_NoMenu, D("float(string shadername, optional string defaultshader, ...)", "Registers a stable CSQC shader handle. QSS-M resolves map, clampMap, animMap, diffuseMap, and qer_editorimage directives to a representative bitmap for drawpic and its supported 2D polygon path. Material render state, multipass shaders, and 3D scene polygons are not supported. If no shader definition exists, defaultshader's first image is used, then the shader name is treated as a plain image.")},
	{"te_bloodqw",		PF_sv_te_bloodqw,	PF_cl_te_bloodqw,				239,	PF_NoMenu, "void(vector org, optional float count)"},
	{"te_muzzleflash",	PF_sv_te_muzzleflash,PF_cl_te_muzzleflash,0,	PF_NoMenu, "void(entity ent)"},
	{"checkpvs",		PF_checkpvs,		PF_checkpvs,		240,	PF_NoMenu, "float(vector viewpos, entity entity)"},
//	{"matchclientname",	PF_matchclient,		PF_NoCSQC,			241,	PF_NoMenu, "entity(string match, optional float matchnum)"},
//	{"sendpacket",		PF_SendPacket,		PF_SendPacket,		242,	PF_NoMenu, "void(string destaddress, string content)"},// (FTE_QC_SENDPACKET)
	{"rotatevectorsbytag", PF_NoSSQC, PF_rotatevectorsbytag, 244, PF_NoMenu, D("vector(entity ent, float tagnum)", "Apply an MD3 tag to the current basis and return its position. Missing tags return the entity origin.")},
	{"mod",				PF_mod,				PF_mod,				245,	PF_mod,70, "float(float a, float n)"},
	{"stoi",			PF_stoi,			PF_stoi,			259,	PF_stoi,0, D("int(string)", "Converts the given string into a true integer. Base 8, 10, or 16 is determined based upon the format of the string.")},
	{"itos",			PF_itos,			PF_itos,			260,	PF_itos,0, D("string(int)", "Converts the passed true integer into a base10 string.")},
	{"stoh",			PF_stoh,			PF_stoh,			261,	PF_stoh,0, D("int(string)", "Reads a base-16 string (with or without 0x prefix) as an integer. Bugs out if given a base 8 or base 10 string. :P")},
	{"htos",			PF_htos,			PF_htos,			262,	PF_htos,0, D("string(int)", "Formats an integer as a base16 string, with leading 0s and no prefix. Always returns 8 characters.")},
	{"ftoi",			PF_ftoi,			PF_ftoi,			0,		PF_ftoi,0, D("int(float)", "Converts the given float into a true integer without depending on extended qcvm instructions.")},
	{"itof",			PF_itof,			PF_itof,			0,		PF_itof,0, D("float(int)", "Converts the given true integer into a float without depending on extended qcvm instructions.")},
	{"ftou",			PF_ftou,			PF_ftou,			0,		PF_ftou,0, D("__uint(float)", "Converts the given float into a true integer without depending on extended qcvm instructions.")},
	{"utof",			PF_utof,			PF_utof,			0,		PF_utof,0, D("float(__uint)", "Converts the given true integer into a float without depending on extended qcvm instructions.")},
//	{"skel_create",		PF_skel_create,		PF_skel_create,		263,	PF_NoMenu, D("float(float modlindex, optional float useabstransforms)", "Allocates a new uninitiaised skeletal object, with enough bone info to animate the given model.\neg: self.skeletonobject = skel_create(self.modelindex);")}, // (FTE_CSQC_SKELETONOBJECTS)
//	{"skel_build",		PF_skel_build,		PF_skel_build,		264,	PF_NoMenu, D("float(float skel, entity ent, float modelindex, float retainfrac, float firstbone, float lastbone, optional float addfrac)", "Animation data (according to the entity's frame info) is pulled from the specified model and blended into the specified skeletal object.\nIf retainfrac is set to 0 on the first call and 1 on the others, you can blend multiple animations together according to the addfrac value. The final weight should be 1. Other values will result in scaling and/or other weirdness. You can use firstbone and lastbone to update only part of the skeletal object, to allow legs to animate separately from torso, use 0 for both arguments to specify all, as bones are 1-based.")}, // (FTE_CSQC_SKELETONOBJECTS)
//	{"skel_get_numbones",PF_skel_get_numbones,PF_skel_get_numbones,265,	PF_NoMenu, D("float(float skel)", "Retrives the number of bones in the model. The valid range is 1<=bone<=numbones.")}, // (FTE_CSQC_SKELETONOBJECTS)
//	{"skel_get_bonename",PF_skel_get_bonename,PF_skel_get_bonename,266,	PF_NoMenu, D("string(float skel, float bonenum)", "Retrieves the name of the specified bone. Mostly only for debugging.")}, // (FTE_CSQC_SKELETONOBJECTS) (returns tempstring)
//	{"skel_get_boneparent",PF_skel_get_boneparent,PF_skel_get_boneparentPF_NoMenu, ,267,D("float(float skel, float bonenum)", "Retrieves which bone this bone's position is relative to. Bone 0 refers to the entity's position rather than an actual bone")}, // (FTE_CSQC_SKELETONOBJECTS)
//	{"skel_find_bone",	PF_skel_find_bone,	PF_skel_find_bone,	268,	PF_NoMenu, D("float(float skel, string tagname)", "Finds a bone by its name, from the model that was used to create the skeletal object.")}, // (FTE_CSQC_SKELETONOBJECTS)
//	{"skel_get_bonerel",PF_skel_get_bonerel,PF_skel_get_bonerel,269,	PF_NoMenu, D("vector(float skel, float bonenum)", "Gets the bone position and orientation relative to the bone's parent. Return value is the offset, and v_forward, v_right, v_up contain the orientation.")}, // (FTE_CSQC_SKELETONOBJECTS) (sets v_forward etc)
//	{"skel_get_boneabs",PF_skel_get_boneabs,PF_skel_get_boneabs,270,	PF_NoMenu, D("vector(float skel, float bonenum)", "Gets the bone position and orientation relative to the entity. Return value is the offset, and v_forward, v_right, v_up contain the orientation.\nUse gettaginfo for world coord+orientation.")}, // (FTE_CSQC_SKELETONOBJECTS) (sets v_forward etc)
//	{"skel_set_bone",	PF_skel_set_bone,	PF_skel_set_bone,	271,	PF_NoMenu, D("void(float skel, float bonenum, vector org, optional vector fwd, optional vector right, optional vector up)", "Sets a bone position relative to its parent. If the orientation arguments are not specified, v_forward+v_right+v_up are used instead.")}, // (FTE_CSQC_SKELETONOBJECTS) (reads v_forward etc)
//	{"skel_premul_bone",PF_skel_premul_bone,PF_skel_premul_bone,272,	PF_NoMenu, D("void(float skel, float bonenum, vector org, optional vector fwd, optional vector right, optional vector up)", "Transforms a single bone by a matrix. You can use makevectors to generate a rotation matrix from an angle.")}, // (FTE_CSQC_SKELETONOBJECTS) (reads v_forward etc)
//	{"skel_premul_bones",PF_skel_premul_bones,PF_skel_premul_bones,273,	PF_NoMenu, D("void(float skel, float startbone, float endbone, vector org, optional vector fwd, optional vector right, optional vector up)", "Transforms an entire consecutive range of bones by a matrix. You can use makevectors to generate a rotation matrix from an angle, but you'll probably want to divide the angle by the number of bones.")}, // (FTE_CSQC_SKELETONOBJECTS) (reads v_forward etc)
//	{"skel_postmul_bone",PF_skel_postmul_bone,PF_skel_postmul_bone,0,	PF_NoMenu, D("void(float skel, float bonenum, vector org, optional vector fwd, optional vector right, optional vector up)", "Transforms a single bone by a matrix. You can use makevectors to generate a rotation matrix from an angle.")}, // (FTE_CSQC_SKELETONOBJECTS) (reads v_forward etc)
//	{"skel_postmul_bones",PF_skel_postmul_bones,PF_skel_postmul_bones,0,PF_NoMenu, D("void(float skel, float startbone, float endbone, vector org, optional vector fwd, optional vector right, optional vector up)", "Transforms an entire consecutive range of bones by a matrix. You can use makevectors to generate a rotation matrix from an angle, but you'll probably want to divide the angle by the number of bones.")}, // (FTE_CSQC_SKELETONOBJECTS) (reads v_forward etc)
//	{"skel_copybones",	PF_skel_copybones,	PF_skel_copybones,	274,	PF_NoMenu, D("void(float skeldst, float skelsrc, float startbone, float entbone)", "Copy bone data from one skeleton directly into another.")}, // (FTE_CSQC_SKELETONOBJECTS)
//	{"skel_delete",		PF_skel_delete,		PF_skel_delete,		275,	PF_NoMenu, D("void(float skel)", "Deletes a skeletal object. The actual delete is delayed, allowing the skeletal object to be deleted in an entity's predraw function yet still be valid by the time the addentity+renderscene builtins need it. Also uninstanciates any ragdoll currently in effect on the skeletal object.")}, // (FTE_CSQC_SKELETONOBJECTS)
	{"crossproduct",	PF_crossproduct,	PF_crossproduct,	0,		PF_crossproduct,0, D("#ifndef dotproduct\n#define dotproduct(v1,v2) ((vector)(v1)*(vector)(v2))\n#endif\nvector(vector v1, vector v2)", "Small helper function to calculate the crossproduct of two vectors.")},
	{"pushmove", PF_NoSSQC, PF_cs_pushmove, 0, PF_NoMenu, D("float(entity pusher, vector move, vector amove)", "Attempts an explicit pusher displacement and rotation, returning success.")},
	{"frameforname",	PF_frameforname,	PF_frameforname,	276,	PF_frameforname,276, D("float(float modidx, string framename)", "Looks up a framegroup from a model by name, avoiding the need for hardcoding. Returns -1 on error.")},// (FTE_CSQC_SKELETONOBJECTS)
	{"frameduration",	PF_frameduration,	PF_frameduration,	277,	PF_frameduration,277, D("float(float modidx, float framenum)", "Retrieves the duration (in seconds) of the specified framegroup.")},// (FTE_CSQC_SKELETONOBJECTS)
//	{"processmodelevents",PF_processmodelevents,PF_processmodelevents,0,PF_NoMenu, D("void(float modidx, float framenum, __inout float basetime, float targettime, void(float timestamp, int code, string data) callback)", "Calls a callback for each event that has been reached. Basetime is set to targettime.")},
//	{"getnextmodelevent",PF_getnextmodelevent,PF_getnextmodelevent,0,	PF_NoMenu, D("float(float modidx, float framenum, __inout float basetime, float targettime, __out int code, __out string data)", "Reports the next event within a model's animation. Returns a boolean if an event was found between basetime and targettime. Writes to basetime,code,data arguments (if an event was found, basetime is set to the event's time, otherwise to targettime).\nWARNING: this builtin cannot deal with multiple events with the same timestamp (only the first will be reported).")},
//	{"getmodeleventidx",PF_getmodeleventidx,PF_getmodeleventidx,0,		PF_NoMenu, D("float(float modidx, float framenum, int eventidx, __out float timestamp, __out int code, __out string data)", "Reports an indexed event within a model's animation. Writes to timestamp,code,data arguments on success. Returns false if the animation/event/model was out of range/invalid. Does not consider looping animations (retry from index 0 if it fails and you know that its a looping animation). This builtin is more annoying to use than getnextmodelevent, but can be made to deal with multiple events with the exact same timestamp.")},
	{"touchtriggers",	PF_touchtriggers,	PF_touchtriggers,	279,	PF_NoMenu, D("void(optional entity ent, optional vector neworigin)", "Triggers a touch events between self and every SOLID_TRIGGER entity that it is in contact with. This should typically just be the triggers touch functions. Also optionally updates the origin of the moved entity.")},//
	{"WriteFloat",		PF_WriteFloat,		PF_NoCSQC,			280,	PF_NoMenu, "void(float buf, float fl)"},
	{"WriteDouble",		PF_WriteDouble,		PF_NoCSQC,			0,		PF_NoMenu, "void(float buf, __double fl)"},
	{"WriteInt",		PF_WriteInt,		PF_NoCSQC,			0,		PF_NoMenu, D("void(float buf, int fl)", "Writes all 4 bytes of a 32bit integer without truncating to a float first before converting back to an int (unlike WriteLong does, but otherwise equivelent).")},//
	{"WriteUInt",		PF_WriteInt,		PF_NoCSQC,			0,		PF_NoMenu, D("void(float buf, __uint fl)", "Writes all 4 bytes of a 32bit integer without truncating to a float first before converting back to an int (unlike WriteLong does, but otherwise equivelent).")},//
	{"WriteInt64",		PF_WriteInt64,		PF_NoCSQC,			0,		PF_NoMenu, D("void(float buf, __int64 val)", "Writes all 8 bytes of a 64bit integer. This uses variable-length coding and will send only a single byte for any value between -64 and 63.")},//
	{"WriteUInt64",		PF_WriteUInt64,		PF_NoCSQC,			0,		PF_NoMenu, D("void(float buf, __uint64 val)", "Writes all 8 bytes of a 64bit unsigned integer. Values between 0-127 will be sent in a single byte.")},//
//	{"skel_ragupdate",	PF_skel_ragedit,	PF_skel_ragedit,	281,	PF_NoMenu, D("float(entity skelent, string dollcmd, float animskel)", "Updates the skeletal object attached to the entity according to its origin and other properties.\nif animskel is non-zero, the ragdoll will animate towards the bone state in the animskel skeletal object, otherwise they will pick up the model's base pose which may not give nice results.\nIf dollcmd is not set, the ragdoll will update (this should be done each frame).\nIf the doll is updated without having a valid doll, the model's default .doll will be instanciated.\ncommands:\n doll foo.doll : sets up the entity to use the named doll file\n dollstring TEXT : uses the doll file directly embedded within qc, with that extra prefix.\n cleardoll : uninstanciates the doll without destroying the skeletal object.\n animate 0.5 : specifies the strength of the ragdoll as a whole \n animatebody somebody 0.5 : specifies the strength of the ragdoll on a specific body (0 will disable ragdoll animations on that body).\n enablejoint somejoint 1 : enables (or disables) a joint. Disabling joints will allow the doll to shatter.")}, // (FTE_CSQC_RAGDOLL)
//	{"skel_mmap",		PF_skel_mmap,		PF_skel_mmap,		282,	PF_NoMenu, D("float*(float skel)", "Map the bones in VM memory. They can then be accessed via pointers. Each bone is 12 floats, the four vectors interleaved (sadly).")},// (FTE_QC_RAGDOLL)
//	{"skel_set_bone_world",PF_skel_set_bone_world,PF_skel_set_bone_world,283,PF_NoMenu, D("void(entity ent, float bonenum, vector org, optional vector angorfwd, optional vector right, optional vector up)", "Sets the world position of a bone within the given entity's attached skeletal object. The world position is dependant upon the owning entity's position. If no orientation argument is specified, v_forward+v_right+v_up are used for the orientation instead. If 1 is specified, it is understood as angles. If 3 are specified, they are the forawrd/right/up vectors to use.")},
	{"frametoname",		PF_frametoname,		PF_frametoname,		284,	PF_frametoname,0, "string(float modidx, float framenum)"},
//	{"skintoname",		PF_skintoname,		PF_skintoname,		285,	PF_NoMenu, "string(float modidx, float skin)"},
//	{"resourcestatus",	PF_NoSSQC,			PF_resourcestatus,	286,	PF_NoMenu, D("float(float resourcetype, float tryload, string resourcename)", "resourcetype must be one of the RESTYPE_ constants. Returns one of the RESSTATE_ constants. Tryload 0 is a query only. Tryload 1 will attempt to reload the content if it was flushed.")},
	{"hash_createtab", PF_NoSSQC, PF_hash_createtab, 287, PF_NoMenu, D("hashtable(float tabsize, optional float defaulttype)", "Create a table with up to 65536 buckets. Defaults to EV_VECTOR. Up to 1024 tables share 16 MiB. Check for zero on failure before writing, since zero selects gamestate.")},
	{"hash_destroytab", PF_NoSSQC, PF_hash_destroytab, 288, PF_NoMenu, D("void(hashtable table)", "Free a created table. Table zero persists across maps on this connection.")},
	{"hash_add", PF_NoSSQC, PF_hash_add, 289, PF_NoMenu, D("void(hashtable table, string name, __variant value, optional float typeandflags)", "Replace the newest match unless HASH_ADD is set. HASH_REPLACE takes precedence. EV_STRING copies the text. Empty keys, keys or strings over 1023 bytes and writes exceeding the memory budget are ignored.")},
	{"hash_get", PF_NoSSQC, PF_hash_get, 290, PF_NoMenu, D("__variant(hashtable table, string name, optional __variant deflt, optional float requiretype, optional float index)", "Return the zero-based matching value, newest first, or the default. Type zero matches all types.")},
	{"hash_delete", PF_NoSSQC, PF_hash_delete, 291, PF_NoMenu, D("__variant(hashtable table, string name)", "Remove and return the newest match, or zero.")},
	{"hash_getkey", PF_NoSSQC, PF_hash_getkey, 292, PF_NoMenu, D("string(hashtable table, float idx)", "Return a key by zero-based index. Changes may reorder keys.")},
	{"hash_getcb", PF_NoSSQC, PF_hash_getcb, 293, PF_NoMenu, D("void(hashtable table, void(string keyname, __variant val) callback, optional string name)", "Visit all entries or those with the given key. Enumeration stops if the callback modifies this table.")},
	{"checkcommand",	PF_checkcommand,	PF_checkcommand,	294,	PF_checkcommand,294, D("float(string name)", "Checks to see if the supplied name is a valid command, cvar, or alias. Returns 0 if it does not exist.")},
	{"argescape",		PF_argescape,		PF_argescape,		295,	PF_argescape,295, D("string(string s)", "Quotes one console argument. Returns null if it contains a quote or a line break, or exceeds the temp-string limit.")},
//	{"clusterevent",	PF_clusterevent,	PF_NoCSQC,			0,		PF_NoMenu, D("void(string dest, string from, string cmd, string info)", "Only functions in mapcluster mode. Sends an event to whichever server the named player is on. The destination server can then dispatch the event to the client or handle it itself via the SV_ParseClusterEvent entrypoint. If dest is empty, the event is broadcast to ALL servers. If the named player can't be found, the event will be returned to this server with the cmd prefixed with 'error:'.")},
//	{"clustertransfer",	PF_clustertransfer,	PF_NoCSQC,			0,		PF_NoMenu, D("string(entity player, optional string newnode)", "Only functions in mapcluster mode. Initiate transfer of the player to a different node. Can take some time. If dest is specified, returns null on error. Otherwise returns the current/new target node (or null if not transferring).")},
	{"modelframecount", PF_NoSSQC, PF_cs_modelframecount, 0, PF_NoMenu, D("float(float modelindex)", "Returns the number of frames in the specified model.")},

	{"clearscene",		PF_NoSSQC,			PF_cl_clearscene,	300,	PF_cl_clearscene,300, D("void()", "Forgets all rentities, polygons, and temporary dlights. Resets all view properties to their default values.")},// (EXT_CSQC)
	{"addentities",		PF_NoSSQC,			PF_cs_addentities,	301,	PF_NoMenu, D("void(float mask)", "Walks through all entities effectively doing this:\n if (ent.drawmask&mask){ if (!ent.predaw()) addentity(ent); }\nIf mask&MASK_DELTA, non-csqc entities, particles, and related effects will also be added to the rentity list.\n If mask&MASK_STDVIEWMODEL then the default view model will also be added.")},// (EXT_CSQC)
	{"addentity",		PF_NoSSQC,			PF_cs_addentity,	302,	PF_m_addentity,302, D("void(entity ent)", "Copies the entity fields into a new rentity for later rendering via addscene.")},// (EXT_CSQC)
	{"removeentity", PF_NoSSQC, PF_cs_removeentity, 0, PF_NoMenu, D("void(entity ent)", "Removes every instance of this edict from the current scene.")},
//	{"addtrisoup_simple",PF_NoSSQC,			PF_FullCSQCOnly,	0,		PF_NoMenu, D("typedef float vec2[2];\ntypedef float vec3[3];\ntypedef float vec4[4];\ntypedef struct trisoup_simple_vert_s {vec3 xyz;vec2 st;vec4 rgba;} trisoup_simple_vert_t;\nvoid(string texturename, int flags, struct trisoup_simple_vert_s *verts, int *indexes, int numindexes)", "Adds the specified trisoup into the scene as additional geometry. This permits caching geometry to reduce builtin spam. Indexes are a triangle list (so eg quads will need 6 indicies to form two triangles). NOTE: this is not going to be a speedup over polygons if you're still generating lots of new data every frame.")},
	{"setproperty",		PF_NoSSQC,			PF_cl_setproperty,	303,	PF_cl_setproperty,303, D("#define setviewprop setproperty\nfloat(float property, ...)", "Allows you to override default view properties like viewport, fov, and whether the engine hud will be drawn. With only the property argument, reads it like getproperty. Use getproperty for vector results. Setting VF_VIEWPORT requires both position and size vectors.")},// (EXT_CSQC)
	{"renderscene",		PF_NoSSQC,			PF_cl_renderscene,	304,	PF_cl_renderscene,304, D("void()", "Draws all entities, polygons, and particles on the rentity list (which were added via addentities or addentity), using the various view properties set via setproperty. There is no ordering dependancy.\nThe scene must generally be cleared again before more entities are added, as entities will persist even over to the next frame.\nYou may call this builtin multiple times per frame, but should only be called from CSQC_UpdateView.")},// (EXT_CSQC)
	{"dynamiclight_add",PF_NoSSQC,			PF_cs_addlight,		305,	PF_NoMenu, D("float(vector org, float radius, vector lightcolours, optional float style, optional string cubemapname, optional float pflags)", "Adds a temporary dynamic light and returns its handle. QSS-M supports ordinary omnidirectional lights; cubemap and projected-light arguments are accepted but not rendered.")},// (EXT_CSQC)
	{"dynamiclight_spawnstatic",PF_NoSSQC,	PF_cs_dynamiclight_spawnstatic,0,	PF_NoMenu, D("float(vector org, float radius, vector rgb)", "Creates a persistent light at the given position with the specified colour, lasting until the map changes. Returns -1 if no slots are available. Additional properties can be set via dynamiclight_set.")},
	{"R_BeginPolygon",	PF_NoSSQC,			PF_R_PolygonBegin,	306,	PF_R_PolygonBegin,	306, D("void(string texturename, optional float flags, optional float is2d)", "Begins a 2D immediate polygon (is2d nonzero) or a queued 3D scene polygon (is2d zero, drawn during renderscene and cleared by clearscene). Empty texturename draws an untextured vertex-colored polygon; flags bit 0 selects additive blending.")},// (EXT_CSQC_???)
	{"R_PolygonVertex",	PF_NoSSQC,			PF_R_PolygonVertex,	307,	PF_R_PolygonVertex,	307, D("void(vector org, vector texcoords, vector rgb, float alpha)", "Specifies a polygon vertex with its various properties.")},// (EXT_CSQC_???)
	{"R_EndPolygon",	PF_NoSSQC,			PF_R_PolygonEnd,	308,	PF_R_PolygonEnd,	308, D("void()", "Ends the current polygon. At least 3 verticies must have been specified. You do not need to call beginpolygon if you wish to draw another polygon with the same shader.")},
	{"getproperty",		PF_NoSSQC,			PF_cl_getproperty,	309,	PF_cl_getproperty,	309, D("#define getviewprop getproperty\n__variant(float property)", "Retrieve a currently-set (typically view) property, allowing you to read the current viewport or other things. Due to cheat protection, certain values may be unretrievable.")},// (EXT_CSQC_1)
	{"unproject",		PF_NoSSQC,			PF_cl_unproject,	310,	PF_NoMenu, D("vector (vector v)", "Transform a 2d screen-space point (with depth) into a 3d world-space point, according the various origin+angle+fov etc settings set via setproperty.")},// (EXT_CSQC)
	{"project",			PF_NoSSQC,			PF_cl_project,		311,	PF_NoMenu, D("vector (vector v)", "Transform a 3d world-space point into a 2d screen-space point, according the various origin+angle+fov etc settings set via setproperty.")},// (EXT_CSQC)
	{"checkfrustum",	PF_NoSSQC,		PF_cs_checkfrustum,	0,	PF_NoMenu, D("int(vector origin, float radius)", "Reports whether a sphere intersects the current CSQC view frustum.")},
	{"drawtextfield",	PF_NoSSQC,			PF_cl_drawtextfield,	0,	PF_cl_drawtextfield,0,	D("float(vector pos, vector size, float alignflags, string text)", "Draws a multi-line block of text with word wrapping, newlines, markup and alignment, using drawfont/drawfontscale. alignflags: L=1, T=2, R=4, B=8 (typically 3); 16 draws a plaque behind narrowed text, 32 disables wrapping. Unaligned text sits 35% down (50% past 5 lines). Returns the total number of lines, including any clipped by the box height. As in FTE, a zero-height box still draws unless top-aligned (T=2).")},// (EXT_CSQC)
	{"drawline",		PF_NoSSQC,			PF_cl_drawline,	315,	PF_cl_drawline,466, D("void(float width, vector pos1, vector pos2, vector rgb, float alpha, optional float drawflag)", "Draws a 2d line between the two 2d points. Width is ignored, as in FTE; lines are one physical pixel wide.")},// (EXT_CSQC)
	{"iscachedpic",		PF_NoSSQC,			PF_cl_iscachedpic,	316,	PF_cl_iscachedpic,451,		D("float(string name)", "Checks to see if the image is currently loaded. Engines might lie, or cache between maps.")},// (EXT_CSQC)
	{"precache_pic",	PF_NoSSQC,			PF_cl_precachepic,	317,	PF_cl_precachepic,452,		D("string(string name, optional float flags)", "Forces the engine to load the named image. If trywad is specified, the specified name must any lack path and extension.")},// (EXT_CSQC)
//	{"r_uploadimage",	PF_NoSSQC,			PF_FullCSQCOnly,	0,		PF_NoMenu, D("void(string imagename, int width, int height, int *pixeldata)", "Updates a texture with the specified rgba data. Will be created if needed.")},
//	{"r_readimage",		PF_NoSSQC,			PF_FullCSQCOnly,	0,		PF_NoMenu, D("int*(string filename, __out int width, __out int height)", "Reads and decodes an image from disk, providing raw pixel data. Returns __NULL__ if the image could not be read for any reason. Use memfree to free the data once you're done with it.")},
	{"drawgetimagesize",PF_NoSSQC,			PF_cl_getimagesize,	318,	PF_cl_getimagesize,460,		D("#define draw_getimagesize drawgetimagesize\nvector(string picname)", "Returns the dimensions of the named image. Images specified with .lmp should give the original .lmp's dimensions even if texture replacements use a different resolution.")},// (EXT_CSQC)
	{"freepic", PF_NoSSQC, PF_cs_freepic, 319, PF_NoMenu, D("void(string name)", "Releases a named QC picture cache entry. The renderer manages the lifetime of shared texture data.")},
	{"drawcharacter",	PF_NoSSQC,			PF_cl_drawcharacter,320,	PF_cl_drawcharacter,454,	D("float(vector position, float character, vector size, vector rgb, float alpha, optional float drawflag)", "Draw the given quake character at the given position.\nIf flag&4, the function will consider the char to be a unicode char instead (or display as a ? if outside the 32-127 range).\nsize should normally be something like '8 8 0'.\nrgb should normally be '1 1 1'\nalpha normally 1.\nSoftware engines may assume the named defaults.\nNote that ALL text may be rescaled on the X axis due to variable width fonts. The X axis may even be ignored completely.")},// (EXT_CSQC, [EXT_CSQC_???])
	{"drawrawstring",	PF_NoSSQC,			PF_cl_drawrawstring,321,	PF_cl_drawrawstring,455,	D("float(vector position, string text, vector size, vector rgb, float alpha, optional float drawflag)", "Draws the specified string without using any markup at all, even in engines that support it.\nIf UTF-8 is globally enabled in the engine, then that encoding is used (without additional markup), otherwise it is raw quake chars.\nSoftware engines may assume a size of '8 8 0', rgb='1 1 1', alpha=1, flag&3=0, but it is not an error to draw out of the screen.")},// (EXT_CSQC, [EXT_CSQC_???])
	{"drawpic",			PF_NoSSQC,			PF_cl_drawpic,		322,	PF_cl_drawpic,456,			D("float(vector position, string pic, vector size, vector rgb, float alpha, optional float drawflag)", "Draws an shader within the given 2d screen box. Software engines may omit support for rgb+alpha, but must support rescaling, and must clip to the screen without crashing.")},// (EXT_CSQC, [EXT_CSQC_???])
	{"drawfill",		PF_NoSSQC,			PF_cl_drawfill,		323,	PF_cl_drawfill,457,			D("float(vector position, vector size, vector rgb, float alpha, optional float drawflag)", "Draws a solid block over the given 2d box, with given colour, alpha, and blend mode (specified via flags).\nflags&3=0 simple blend.\nflags&3=1 additive blend")},// (EXT_CSQC, [EXT_CSQC_???])
	{"drawroundedrect", PF_NoSSQC, PF_cl_drawroundedrect, 0, PF_cl_drawroundedrect, 0,
        D("float(vector position, vector size, vector rgb, float alpha, float radius, optional float cornermask, optional float feather)", "Draws a rounded rectangle using QSS-M's antialiased fill renderer. Declare as #0 and detect with checkbuiltin. Position, size, radius and feather use virtual HUD/menu units. Negative radius selects 25% of the shortest side; oversized radii clamp to half the shortest side. Corner bits: TL=1, TR=2, BR=4, BL=8; omitted or zero rounds all corners. Feather defaults to one physical pixel. RGB/alpha clamp to 0..1. Returns 1 when drawn, 0 for empty/transparent boxes, nonfinite arguments, or invalid corner mask/feather. Preserves the QC clipping region and blended drawing state.")},
	{"drawsetcliparea",	PF_NoSSQC,			PF_cl_drawsetclip,	324,	PF_cl_drawsetclip,458,		D("void(float x, float y, float width, float height)", "Specifies a 2d clipping region (aka: scissor test). 2d draw calls will all be clipped to this 2d box, the area outside will not be modified by any 2d draw call (even 2d polygons).")},// (EXT_CSQC_???)
	{"drawresetcliparea",PF_NoSSQC,			PF_cl_drawresetclip,325,	PF_cl_drawresetclip,459,	D("void(void)", "Reverts the scissor/clip area to the whole screen.")},// (EXT_CSQC_???)
	{"drawstring",		PF_NoSSQC,			PF_cl_drawstring,	326,	PF_cl_drawstring,467,		D("float(vector position, string text, vector size, vector rgb, float alpha, optional float drawflag)", "Draws a string, interpreting markup and recolouring as appropriate.")},// #326
	{"stringwidth",		PF_NoSSQC,			PF_cl_stringwidth,	327,	PF_cl_stringwidth,468,		D("float(string text, float usecolours, vector fontsize='8 8')", "Calculates the width of the screen in virtual pixels. If usecolours is 1, markup that does not affect the string width will be ignored. Will always be decoded as UTF-8 if UTF-8 is globally enabled.\nIf the char size is not specified, '8 8 0' will be assumed.")},// EXT_CSQC_'DARKPLACES'
	{"drawsubpic",		PF_NoSSQC,			PF_cl_drawsubpic,	328,	PF_cl_drawsubpic,469,		D("void(vector pos, vector sz, string pic, vector srcpos, vector srcsz, vector rgb, float alpha, optional float drawflag)", "Draws a rescaled subsection of an image to the screen.")},// #328 EXT_CSQC_'DARKPLACES'
	{"drawsubpic_legacy",PF_NoSSQC,			PF_NoCSQC,			0,	PF_cl_drawsubpic,369, D("void(vector pos, vector sz, string pic, vector srcpos, vector srcsz, vector rgb, float alpha, optional float drawflag)", "alias. superseded qss menuqc slot, kept bound for existing bytecode")},
	{"drawrotpic",		PF_NoSSQC,			PF_cl_drawrotpic,	0,		PF_cl_drawrotpic,0,		D("void(vector pivot, vector mins, vector maxs, string pic, vector rgb, float alpha, float angle)", "Draws an image rotating at the pivot. To rotate in the center, use mins+maxs of half the size with mins negated. Angle is in degrees.")},
	{"drawrotpic_dp",	PF_NoSSQC,			PF_cl_drawrotpic_dp,	329,	PF_cl_drawrotpic_dp,470,	D("float(vector center, string pic, vector size, vector org, float angle, vector rgb, float alpha, optional float flag)", "DP-compatible rotated image. Positive angles turn counterclockwise. Zero width or height uses the picture dimension.")},
	{"drawrotsubpic",	PF_NoSSQC,			PF_cl_drawrotsubpic,	0,		PF_cl_drawrotsubpic,0,	D("void(vector pivot, vector mins, vector maxs, string pic, vector txmin, vector txsize, vector rgb, vector alphaandangles)", "Draws a rotating subsection of an image. Positions follow drawrotpic, texture coordinates follow drawsubpic, and alphaandangles contains alpha, angle, and a draw flag (0 normal, 1 additive).")},
	{"getstati",		PF_NoSSQC,			PF_cl_getstat_int,	330,	PF_NoMenu, D("#define getstati_punf(stnum) (float)(__variant)getstati(stnum)\nint(float stnum)", "Retrieves the numerical value of the given EV_INTEGER or EV_ENTITY stat. Use getstati_punf if you wish to type-pun a float stat as an int to avoid truncation issues with DP's network protocol.")},// (EXT_CSQC)
	{"getstatf",		PF_NoSSQC,			PF_cl_getstat_float,331,	PF_NoMenu, D("#define getstatbits getstatf\nfloat(float stnum, optional float firstbit, optional float bitcount)", "Retrieves the numerical value of the given EV_FLOAT stat. If firstbit and bitcount are specified, retrieves the upper bits of the STAT_ITEMS stat (converted into a float, so there are no VM dependancies).")},// (EXT_CSQC)
	{"getstats",		PF_NoSSQC,			PF_cl_getstat_string,332,	PF_NoMenu, D("string(float stnum)", "Retrieves the value of the given EV_STRING stat, as a tempstring.\nString stats use a separate pool of stats from numeric ones.\n")},
	{"getplayerstat", PF_NoSSQC, PF_cs_getplayerstat, 0, PF_NoMenu, D("__variant(float playernum, float statnum, float stattype)", "Returns typed stats for the local view player. Untracked players and unavailable types return zero.")},
	{"setmodelindex",	PF_sv_setmodelindex,PF_cl_setmodelindex,333,	PF_NoMenu, D("void(entity e, float mdlindex)", "Sets a model by precache index instead of by name. Otherwise identical to setmodel.")},//
	{"modelnameforindex",PF_modelnameforidx,PF_modelnameforidx,	334,	PF_NoMenu, D("string(float mdlindex)", "Retrieves the name of the model based upon a precache index. This can be used to reduce csqc network traffic by enabling model matching.")},//
	{"particleeffectnum",PF_sv_particleeffectnum,PF_cl_particleeffectnum,335,PF_NoMenu, D("float(string effectname)", "Precaches the named particle effect. If your effect name is of the form 'foo.bar' then particles/foo.cfg will be loaded by the client if foo.bar was not already defined.\nDifferent engines will have different particle systems, this specifies the QC API only.")},// (EXT_CSQC)
	{"trailparticles",	PF_sv_trailparticles,PF_cl_trailparticles,336,	PF_NoMenu,	D("void(float effectnum, entity ent, vector start, vector end)", "Draws the given effect between the two named points. If ent is not world, distances will be cached in the entity in order to avoid framerate dependancies. The entity is not otherwise used.")},// (EXT_CSQC),
	{"pointparticles",	PF_sv_pointparticles,PF_cl_pointparticles,337,	PF_NoMenu,	D("void(float effectnum, vector origin, optional vector dir, optional float count)", "Spawn a load of particles from the given effect at the given point traveling or aiming along the direction specified. The number of particles are scaled by the count argument.")},// (EXT_CSQC)
	{"cprint",			PF_NoSSQC,			PF_cl_cprint,		338,	PF_cl_cprint,7,	D("void(string s, ...)", "Print into the center of the screen just as ssqc's centerprint would appear.")},//(EXT_CSQC)
	{"print",			PF_print,			PF_print,			339,	PF_print,339,D("void(string s, ...)", "Unconditionally print on the local system's console, even in ssqc (doesn't care about the value of the developer cvar).")},//(EXT_CSQC)
	{"menu_print",		PF_NoSSQC,			PF_NoCSQC,			0,		PF_print,4,	D("void(string s, ...)", "Unconditionally print on the local system's console, even in ssqc (doesn't care about the value of the developer cvar).")},//(EXT_CSQC)
	{"keynumtostring",	NULL,				PF_cl_keynumtostring,340,	PF_cl_keynumtostring,609,	D("string(float keynum)", "Returns a hunam-readable name for the given keycode, as a tempstring.")},// (EXT_CSQC)
	{"stringtokeynum",	NULL,				PF_cl_stringtokeynum,341,	PF_cl_stringtokeynum,341,	D("float(string keyname)", "Looks up the key name in the same way that the bind command would, returning the keycode for that key.")},// (EXT_CSQC)
	{"stringtokeynum_menuqc",NULL,			PF_NoCSQC,			0,	PF_cl_stringtokeynum,614, D("float(string keyname)", "alias. fte menuqc slot for stringtokeynum; both numbers reach the same builtin")},
	{"getkeybind",		NULL,				PF_cl_getkeybind,	342,	PF_cl_getkeybind,342, D("string(float keynum, optional float bindmap)", "Returns the current binding for the given key (returning only the command executed when no modifiers are pressed).")},// (EXT_CSQC)
	{"setcursormode",	PF_NoSSQC,			PF_cl_setcursormode,343,	PF_cl_setcursormode,343, D("void(float usecursor, optional string cursorimage, optional vector hotspot, optional float scale)", "Pass TRUE if you want the engine to release the mouse cursor (absolute input events + touchscreen mode). Pass FALSE if you want the engine to grab the cursor (relative input events + standard looking). If the image name is specified, the engine will use that image for a cursor (use an empty string to clear it again), in a way that will not conflict with the console. Images specified this way will be hardware accelerated, if supported by the platform/port.")},
	{"getcursormode",	PF_NoSSQC,			PF_cl_getcursormode,0,		PF_cl_getcursormode,0, D("float(float effective)", "Reports the cursor mode this module previously attempted to use. If 'effective' is true, reports the cursor mode currently active (if was overriden by a different module which has precidence, for instance, or if there is only a touchscreen and no mouse).")},
	{"gp_getlayout", PF_NoSSQC, PF_cs_gp_getlayout, 0, PF_NoMenu, D("float(float devid)", "Device 0 layout. 0 absent, 1 unknown, 2 Xbox, 3 PlayStation, 4 Nintendo.")},
	{"getmousepos",		PF_NoSSQC,			PF_cs_getmousepos,	344,	PF_m_getmousepos,66, D("vector()", "Nasty convoluted DP extension. Typically returns deltas instead of positions. Use CSQC_InputEvent for such things in csqc mods.")},	// #344 This is a DP extension
	{"getinputstate",	PF_NoSSQC,			PF_cs_getinputstate,345,	PF_NoMenu, D("float(float inputsequencenum, optional float seat)", "Looks up an input frame from the log, setting the input_* globals accordingly.\nThe sequence number range used for prediction should normally be servercommandframe < sequence <= clientcommandframe.\nThe sequence equal to clientcommandframe will change between input frames.")},// (EXT_CSQC)
	{"setsensitivityscaler",PF_NoSSQC,		PF_cl_setsensitivity,346,	PF_NoMenu, D("void(float sens)", "Temporarily scales the player's mouse sensitivity based upon something like zoom, avoiding potential cvar saving and thus corruption.")},// (EXT_CSQC)
	{"runstandardplayerphysics",PF_sv_pmove,PF_cs_pmove,		347,	PF_NoMenu, D("void(entity ent)", "Runs standard player movement using the input_* globals. CSQC may omit the entity to use the legacy pmove_* globals. An entity's gravitydir overrides global_gravitydir for this movement.")},
	{"getplayerkeyvalue",NULL,				PF_cl_playerkey_s,	348,	PF_NoMenu, D("string(float playernum, string keyname)", "Look up a player's userinfo, to discover things like their name, topcolor, bottomcolor, skin, team, *ver.\nAlso includes scoreboard info like frags, ping, pl, userid, entertime, as well as voipspeaking and voiploudness.")},// (EXT_CSQC)
	{"getplayerkeyfloat",NULL,				PF_cl_playerkey_f,	0,		PF_NoMenu, D("float(float playernum, string keyname, optional float assumevalue)", "Cheaper version of getplayerkeyvalue that avoids the need for so many tempstrings.")},
	{"isdemo",			PF_NoSSQC,			PF_cl_isdemo,		349,	PF_cl_isdemo,349, D("float()", "Returns if the client is currently playing a demo or not")},// (EXT_CSQC)
	{"isserver",		PF_NoSSQC,			PF_cl_isserver,		350,	PF_cl_isserver,60, D("float()", "Returns if the client is acting as the server (aka: listen server)")},//(EXT_CSQC)
	{"SetListener",		NULL,				PF_cs_setlistener,	351,	PF_NoMenu, D("void(vector origin, vector forward, vector right, vector up, optional float reverbtype)", "Sets the position of the view, as far as the audio subsystem is concerned. This should be called once per CSQC_UpdateView as it will otherwise revert to default. For reverbtype, see setup_reverb or treat as 'underwater'.")},// (EXT_CSQC)
//	{"setup_reverb",	PF_NoSSQC,			PF_FullCSQCOnly,	0,		PF_NoMenu, D("typedef struct {\n\tfloat flDensity;\n\tfloat flDiffusion;\n\tfloat flGain;\n\tfloat flGainHF;\n\tfloat flGainLF;\n\tfloat flDecayTime;\n\tfloat flDecayHFRatio;\n\tfloat flDecayLFRatio;\n\tfloat flReflectionsGain;\n\tfloat flReflectionsDelay;\n\tvector flReflectionsPan;\n\tfloat flLateReverbGain;\n\tfloat flLateReverbDelay;\n\tvector flLateReverbPan;\n\tfloat flEchoTime;\n\tfloat flEchoDepth;\n\tfloat flModulationTime;\n\tfloat flModulationDepth;\n\tfloat flAirAbsorptionGainHF;\n\tfloat flHFReference;\n\tfloat flLFReference;\n\tfloat flRoomRolloffFactor;\n\tint   iDecayHFLimit;\n} reverbinfo_t;\nvoid(float reverbslot, reverbinfo_t *reverbinfo, int sizeofreverinfo_t)", "Reconfigures a reverb slot for weird effects. Slot 0 is reserved for no effects. Slot 1 is reserved for underwater effects. Reserved slots will be reinitialised on snd_restart, but can otherwise be changed. These reverb slots can be activated with SetListener. Note that reverb will currently only work when using OpenAL.")},
	{"registercommand",	NULL,				PF_cl_registercommand,352,	PF_cl_registercommand,352, D("void(string cmdname)", "Register the given console command, for easy console use.\nConsole commands that are later used will invoke CSQC_ConsoleCommand.")},//(EXT_CSQC)
	{"wasfreed",		PF_WasFreed,		PF_WasFreed,		353,	PF_WasFreed,353, D("float(entity ent)", "Quickly check to see if the entity is currently free. This function is only valid during the two-second non-reuse window, after that it may give bad results. Try one second to make it more robust.")},//(EXT_CSQC) (should be availabe on server too)
	{"serverkey",		PF_sv_serverkey_s,	PF_cl_serverkey_s,	354,	PF_cl_serverkey_s,354, D("string(string key)", "Look up a public serverinfo key. Clients also expose constate, maxplayers, pausestate, protocol and the display address as servername.")},//
	{"serverkeyfloat",	PF_sv_serverkey_f,	PF_cl_serverkey_f,	0,		PF_cl_serverkey_f,0, D("float(string key, optional float assumevalue)", "Version of serverkey that returns the value as a float (which avoids tempstrings).")},//
	{"getentitytoken",	PF_NoSSQC,			PF_cs_getentitytoken,355,	PF_NoMenu, D("string(optional string resetstring)", "Grab the next token in the map's entity lump.\nIf resetstring is not specified, the next token will be returned with no other sideeffects.\nIf empty, resets to the map entity lump and returns null.\nIf not empty, copies that string as the new input and returns null.\nAlways returns tempstrings.")},//;
	{"findfont", PF_NoSSQC, PF_cl_findfont, 356, PF_NoMenu, D("float(string name)", "Returns the drawfont handle for a loaded slot name or bitmap face. Returns 0 for the default font when no name matches.")},
	{"loadfont",		PF_NoSSQC,			PF_cl_loadfont,		357,	PF_NoMenu, D("float(string fontname, string fontmaps, string sizes, float slot, optional float fix_scale, optional float fix_voffset)", "Loads a 16-by-16 bitmap font atlas into one of 32 CSQC font slots and returns its drawfont handle. Automatic allocation skips reserved slot 0, but an explicit slot 0 is supported. TrueType fonts are not supported.")},
	{"sendevent",		PF_NoSSQC,			PF_cl_sendevent,	359,	PF_NoMenu, D("void(string evname, string evargs, ...)", "Invoke Cmd_evname_evargs in ssqc. evargs must be a string of initials refering to the types of the arguments to pass. v=vector, e=entity(.entnum field is sent), f=float, i=int. 6 arguments max - you can get more if you pack your floats into vectors.")},// (EXT_CSQC_1)
	{"readbyte",		PF_NoSSQC,			PF_cl_readbyte,		360,	PF_NoMenu, "float()"},// (EXT_CSQC)
	{"readchar",		PF_NoSSQC,			PF_cl_readchar,		361,	PF_NoMenu, "float()"},// (EXT_CSQC)
	{"readshort",		PF_NoSSQC,			PF_cl_readshort,	362,	PF_NoMenu, "float()"},// (EXT_CSQC)
	{"readlong",		PF_NoSSQC,			PF_cl_readlong,		363,	PF_NoMenu, "float()"},// (EXT_CSQC)
	{"readcoord",		PF_NoSSQC,			PF_cl_readcoord,	364,	PF_NoMenu, "float()"},// (EXT_CSQC)
	{"readangle",		PF_NoSSQC,			PF_cl_readangle,	365,	PF_NoMenu, "float()"},// (EXT_CSQC)
	{"readstring",		PF_NoSSQC,			PF_cl_readstring,	366,	PF_NoMenu, "string()"},// (EXT_CSQC)
	{"readfloat",		PF_NoSSQC,			PF_cl_readfloat,	367,	PF_NoMenu, "float()"},// (EXT_CSQC)
	{"readdouble",		PF_NoSSQC,			PF_cl_readdouble,	0,		PF_NoMenu, D("__double()", "Reads a double-precision float without any truncation nor conversions. Data MUST have originally been written with WriteDouble.")},
	{"readint",			PF_NoSSQC,			PF_cl_readint,		0,		PF_NoMenu, D("int()", "Reads a 32bit signed int without any conversions to float, otherwise interchangable with readlong.")},// (EXT_CSQC)
	{"readuint",		PF_NoSSQC,			PF_cl_readint,		0,		PF_NoMenu, D("__uint()", "Reads a 32bit unsigned int without any conversions to float.")},// (EXT_CSQC)
	{"readint64",		PF_NoSSQC,			PF_cl_readint64,	0,		PF_NoMenu, D("__int64()", "Reads a 64bit signed int. Paired with WriteInt64.")},
	{"readuint64",		PF_NoSSQC,			PF_cl_readuint64,	0,		PF_NoMenu, D("__uint64()", "Reads a 64bit unsigned int. Paired with WriteUInt64.")},
	{"readentitynum",	PF_NoSSQC,			PF_cl_readentitynum,368,	PF_NoMenu, "float()"},// (EXT_CSQC)
//	{"deltalisten",		NULL,				PF_FullCSQCOnly,	371,	PF_NoMenu, D("float(string modelname, float(float isnew) updatecallback, float flags)", "Specifies a per-modelindex callback to listen for engine-networking entity updates. Such entities are automatically interpolated by the engine (unless flags specifies not to).\nThe various standard entity fields will be overwritten each frame before the updatecallback function is called.")},//  (EXT_CSQC_1)
	{"dynamiclight_get", PF_NoSSQC, PF_cs_dynamiclight_get, 372, PF_NoMenu, D("__variant(float light, float field)", "Reads an ordinary dynamic light field. Use an invalid light handle and field -1 to query capacity. Unsupported fields return zero.")},
	{"dynamiclight_set",PF_NoSSQC,			PF_cs_dynamiclight_set,373,	PF_NoMenu, D("void(float lno, float fld, __variant value)", "Changes origin, colour, radius, style, die time, RGB decay, or radius decay on a dynamic light. Projected/RT-light-only fields such as angles and cubemaps are accepted but have no effect.")},
	{"particleeffectquery",PF_NoSSQC,		PF_cl_particleeffectquery,	374,	PF_NoMenu, D("string(float efnum, float body)", "Retrieves the name of the effect with the given number. Body queries return null in this engine, as effect scripts are not regenerated from internal state.")},
	{"pointcontentsmask",PF_pointcontentsmask,PF_pointcontentsmask,0,	PF_NoMenu, D("__uint(vector pos, optional float worldonly=1)", "Checks the given point to see what is there. Returns a mask of the CONTENTBIT_* constants. Pass worldonly=0 to include brush entities.")},
//	{"adddecal",		PF_NoSSQC,			PF_FullCSQCOnly,	375,	PF_NoMenu, D("void(string shadername, vector origin, vector up, vector side, vector rgb, float alpha)", "Adds a temporary clipped decal shader to the scene, centered at the given point with given orientation. Will be drawn by the next renderscene call, and freed by the next clearscene call.")},
//	{"setcustomskin",	PF_NoSSQC,			PF_FullCSQCOnly,	376,	PF_NoMenu, D("void(entity e, string skinfilename, optional string skindata)", "Sets an entity's skin overrides. These are custom per-entity surface->shader lookups. The skinfilename/data should be in .skin format:\nsurfacename,shadername - makes the named surface use the named shader\nreplace \"surfacename\" \"shadername\" - same.\nqwskin \"foo\" - use an unmodified quakeworld player skin (including crop+repalette rules)\nq1lower 0xff0000 - specify an override for the entity's lower colour, in this case to red\nq1upper 0x0000ff - specify an override for the entity's lower colour, in this case to blue\ncompose \"surfacename\" \"shader\" \"imagename@x,y:w,h$s,t,s2,t2?r,g,b,a\" - compose a skin texture from multiple images.\n  The texture is determined to be sufficient to hold the first named image, additional images can be named as extra tokens on the same line.\n  Use a + at the end of the line to continue reading image tokens from the next line also, the named shader must use 'map $diffuse' to read the composed texture (compatible with the defaultskin shader).")},
//	{"memalloc",		PF_memalloc,		PF_memalloc,		384,	PF_NoMenu, D("__variant*(int size)", "Allocate an arbitary block of memory")},
//	{"memfree",			PF_memfree,			PF_memfree,			385,	PF_NoMenu, D("void(__variant *ptr)", "Frees a block of memory that was allocated with memfree")},
//	{"memcpy",			PF_memcpy,			PF_memcpy,			386,	PF_NoMenu, D("void(__variant *dst, __variant *src, int size)", "Copys memory from one location to another")},
//	{"memfill8",		PF_memfill8,		PF_memfill8,		387,	PF_NoMenu, D("void(__variant *dst, int val, int size)", "Sets an entire block of memory to a specified value. Pretty much always 0.")},
//	{"memgetval",		PF_memgetval,		PF_memgetval,		388,	PF_NoMenu, D("__variant(__variant *dst, float ofs)", "Looks up the 32bit value stored at a pointer-with-offset.")},
//	{"memsetval",		PF_memsetval,		PF_memsetval,		389,	PF_NoMenu, D("void(__variant *dst, float ofs, __variant val)", "Changes the 32bit value stored at the specified pointer-with-offset.")},
//	{"memptradd",		PF_memptradd,		PF_memptradd,		390,	PF_NoMenu, D("__variant*(__variant *base, float ofs)", "Perform some pointer maths. Woo.")},
//	{"memstrsize",		PF_memstrsize,		PF_memstrsize,		0,		PF_NoMenu, D("float(string s)", "strlen, except ignores utf-8")},
//	{"con_getset",		PF_NoSSQC,			PF_FullCSQCOnly,	391,	PF_NoMenu, D("string(string conname, string field, optional string newvalue)", "Reads or sets a property from a console object. The old value is returned. Iterrate through consoles with the 'next' field. Valid properties: 	title, name, next, unseen, markup, forceutf8, close, clear, hidden, linecount")},
//	{"con_printf",		PF_NoSSQC,			PF_FullCSQCOnly,	392,	PF_NoMenu, D("void(string conname, string messagefmt, ...)", "Prints onto a named console.")},
//	{"con_draw",		PF_NoSSQC,			PF_FullCSQCOnly,	393,	PF_NoMenu, D("void(string conname, vector pos, vector size, float fontsize)", "Draws the named console.")},
//	{"con_input",		PF_NoSSQC,			PF_FullCSQCOnly,	394,	PF_NoMenu, D("float(string conname, float inevtype, float parama, float paramb, float paramc)", "Forwards input events to the named console. Mouse updates should be absolute only.")},
	{"setwindowcaption",PF_NoSSQC,			PF_cl_setwindowcaption,0,	PF_cl_setwindowcaption,0, D("void(string newcaption)", "Replaces the title of the game window, as seen when task switching or just running in windowed mode.")},
//	{"cvars_haveunsaved",PF_NoSSQC,			PF_FullCSQCOnly,	0,		PF_NoMenu, D("float()", "Returns true if any archived cvar has an unsaved value.")},
	{"entityprotection", PF_NoSSQC, PF_cs_entityprotection, 0, PF_NoMenu, D("float(entity ent, float readonly)", "Sets QC field assignment protection and returns the previous state. Use -1 to query.")},


	{"copyentity",		PF_copyentity,		PF_copyentity,		400,	PF_copyentity,47, D("entity(entity from, optional entity to)", "Copies all fields from one entity to another.")},// (DP_QC_COPYENTITY)
	{"setcolors",		PF_setcolors,		PF_NoCSQC,			401,	PF_NoMenu, D("void(entity ent, float colours)", "Changes a player's colours. The bits 0-3 are the lower/trouser colour, bits 4-7 are the upper/shirt colours.")},//DP_SV_SETCOLOR
	{"findchain",		PF_findchain,		PF_findchain,		402,	PF_findchain,26, "entity(.string field, string match, optional .entity chainfield)"},// (DP_QC_FINDCHAIN)
	{"findchainfloat",	PF_findchainfloat,	PF_findchainfloat,	403,	PF_findchainfloat,27, "entity(.float fld, float match, optional .entity chainfield)"},// (DP_QC_FINDCHAINFLOAT)
	{"effect",			PF_sv_effect,		PF_cl_effect,				404,	PF_NoMenu, D("void(vector org, string modelname, float startframe, float framecount, float framerate)", "Spawns a self-animating model, starting at startframe and playing framecount frames (zero plays the remaining frames).")},// (DP_SV_EFFECT)
	{"te_blood",		PF_sv_te_blooddp,	PF_cl_te_blooddp,				405,	PF_NoMenu, "void(vector org, vector dir, float count)"},// #405 te_blood
	{"te_bloodshower",	PF_sv_te_bloodshower,PF_SCRIPT_CLIENT(PF_cl_te_bloodshower),				406,	PF_NoMenu, "void(vector mincorner, vector maxcorner, float explosionspeed, float howmany)"},// (DP_TE_BLOODSHOWER)
	{"te_explosionrgb",	PF_sv_te_explosionrgb,PF_cl_te_explosionrgb,				407,	PF_NoMenu, "void(vector org, vector color)"},// (DP_TE_EXPLOSIONRGB)
	{"te_particlecube",	PF_sv_te_particlecube,PF_SCRIPT_CLIENT(PF_cl_te_particlecube),				408,	PF_NoMenu, "void(vector mincorner, vector maxcorner, vector vel, float howmany, float color, float gravityflag, float randomveljitter)"},// (DP_TE_PARTICLECUBE)
	{"te_particlerain",	PF_sv_te_particlerain,PF_SCRIPT_CLIENT(PF_cl_te_particlerain),				409,	PF_NoMenu, "void(vector mincorner, vector maxcorner, vector vel, float howmany, float color)"},// (DP_TE_PARTICLERAIN)
	{"te_particlesnow",	PF_sv_te_particlesnow,PF_SCRIPT_CLIENT(PF_cl_te_particlesnow),				410,	PF_NoMenu, "void(vector mincorner, vector maxcorner, vector vel, float howmany, float color)"},// (DP_TE_PARTICLESNOW)
	{"te_spark",		PF_sv_te_spark,		PF_cl_te_spark,				411,	PF_NoMenu, "void(vector org, vector vel, float howmany)"},// (DP_TE_SPARK)
	{"te_gunshotquad",	PF_sv_te_gunshotquad,PF_cl_te_gunshotquad,				412,	PF_NoMenu, "void(vector org)"},// (DP_TE_QUADEFFECTS1)
	{"te_spikequad",	PF_sv_te_spikequad,	PF_cl_te_spikequad,				413,	PF_NoMenu, "void(vector org)"},// (DP_TE_QUADEFFECTS1)
	{"te_superspikequad",PF_sv_te_superspikequad,PF_cl_te_superspikequad,			414,	PF_NoMenu, "void(vector org)"},// (DP_TE_QUADEFFECTS1)
	{"te_explosionquad",PF_sv_te_explosionquad,PF_cl_te_explosionquad,			415,	PF_NoMenu, "void(vector org)"},// (DP_TE_QUADEFFECTS1)
	{"te_smallflash",	PF_sv_te_smallflash,PF_cl_te_smallflash,				416,	PF_NoMenu, "void(vector org)"},// (DP_TE_SMALLFLASH)
	{"te_customflash",	PF_sv_te_customflash,PF_cl_te_customflash,				417,	PF_NoMenu, "void(vector org, float radius, float lifetime, vector color)"},// (DP_TE_CUSTOMFLASH)
	{"te_gunshot",		PF_sv_te_gunshot,	PF_cl_te_gunshot,	418,	PF_NoMenu, "void(vector org, optional float count)"},// #418 te_gunshot
	{"te_spike",		PF_sv_te_spike,		PF_cl_te_spike,		419,	PF_NoMenu, "void(vector org)"},// #419 te_spike
	{"te_superspike",	PF_sv_te_superspike,PF_cl_te_superspike,420,	PF_NoMenu, "void(vector org)"},// #420 te_superspike
	{"te_explosion",	PF_sv_te_explosion,	PF_cl_te_explosion,	421,	PF_NoMenu, "void(vector org)"},// #421 te_explosion
	{"te_tarexplosion",	PF_sv_te_tarexplosion,PF_cl_te_tarexplosion,422,PF_NoMenu, "void(vector org)"},// #422 te_tarexplosion
	{"te_wizspike",		PF_sv_te_wizspike,	PF_cl_te_wizspike,	423,	PF_NoMenu, "void(vector org)"},// #423 te_wizspike
	{"te_knightspike",	PF_sv_te_knightspike,PF_cl_te_knightspike,424,	PF_NoMenu, "void(vector org)"},// #424 te_knightspike
	{"te_lavasplash",	PF_sv_te_lavasplash,PF_cl_te_lavasplash,425,	PF_NoMenu, "void(vector org)"},// #425 te_lavasplash
	{"te_teleport",		PF_sv_te_teleport,	PF_cl_te_teleport,	426,	PF_NoMenu, "void(vector org)"},// #426 te_teleport
	{"te_explosion2",	PF_sv_te_explosion2,PF_cl_te_explosion2,427,	PF_NoMenu, "void(vector org, float color, float colorlength)"},// #427 te_explosion2
	{"te_lightning1",	PF_sv_te_lightning1,PF_cl_te_lightning1,428,	PF_NoMenu, "void(entity own, vector start, vector end)"},// #428 te_lightning1
	{"te_lightning2",	PF_sv_te_lightning2,PF_cl_te_lightning2,429,	PF_NoMenu, "void(entity own, vector start, vector end)"},// #429 te_lightning2
	{"te_lightning3",	PF_sv_te_lightning3,PF_cl_te_lightning3,430,	PF_NoMenu, "void(entity own, vector start, vector end)"},// #430 te_lightning3
	{"te_beam",			PF_sv_te_beam,		PF_cl_te_beam,		431,	PF_NoMenu, "void(entity own, vector start, vector end)"},// #431 te_beam
	{"vectorvectors",	PF_vectorvectors,	PF_vectorvectors,	432,	PF_NoMenu, "void(vector dir)"},// (DP_QC_VECTORVECTORS)
	{"te_plasmaburn",	PF_sv_te_plasmaburn,PF_cl_te_plasmaburn,				433,	PF_NoMenu, "void(vector org)"},// (DP_TE_PLASMABURN)
	{"getsurfacenumpoints",PF_getsurfacenumpoints,PF_getsurfacenumpoints,434,PF_NoMenu, "float(entity e, float s)"},// (DP_QC_GETSURFACE)
	{"getsurfacepoint",	PF_getsurfacepoint,	PF_getsurfacepoint,	435,	PF_NoMenu, "vector(entity e, float s, float n)"},// (DP_QC_GETSURFACE)
	{"getsurfacenormal",PF_getsurfacenormal,PF_getsurfacenormal,436,	PF_NoMenu, "vector(entity e, float s)"},// (DP_QC_GETSURFACE)
	{"getsurfacetexture",PF_getsurfacetexture,PF_getsurfacetexture,437,	PF_NoMenu, "string(entity e, float s)"},// (DP_QC_GETSURFACE)
	{"getsurfacenearpoint",PF_getsurfacenearpoint,PF_getsurfacenearpoint,438,PF_NoMenu, "float(entity e, vector p)"},// (DP_QC_GETSURFACE)
	{"getsurfaceclippedpoint",PF_getsurfaceclippedpoint,PF_getsurfaceclippedpoint,439,PF_NoMenu, "vector(entity e, float s, vector p)"},// (DP_QC_GETSURFACE)
	{"clientcommand",	PF_clientcommand,	PF_NoCSQC,			440,	PF_NoMenu, "void(entity e, string s)"},// (KRIMZON_SV_PARSECLIENTCOMMAND)
	{"tokenize",		PF_Tokenize,		PF_Tokenize,		441,	PF_Tokenize,58, "float(string s)"},// (KRIMZON_SV_PARSECLIENTCOMMAND)
	{"argv",			PF_ArgV,			PF_ArgV,			442,	PF_ArgV,59, "string(float n)"},// (KRIMZON_SV_PARSECLIENTCOMMAND
	{"argc",			PF_ArgC,			PF_ArgC,			0,		PF_ArgC,0, "float()"},
	{"setattachment",	PF_setattachment,	PF_setattachment,	443,	PF_NoMenu, D("void(entity e, entity tagentity, string tagname)", "Attach a rendered entity to a named MD3 tag. Empty or unknown tags use the parent's origin. Pass world as the parent to detach.")},// (DP_GFX_QUAKE3MODELTAGS)
	{"search_begin",	PF_search_begin,	PF_search_begin,	444,	PF_search_begin,74, "searchhandle(string pattern, float flags, float quiet, optional string filterpackage)", "initiate a filesystem scan based upon filenames. Be sure to call search_end on the returned handle."},
	{"search_end",		PF_search_end,		PF_search_end,		445,	PF_search_end,75, "void(searchhandle handle)", ""},
	{"search_getsize",	PF_search_getsize,	PF_search_getsize,	446,	PF_search_getsize,76, "float(searchhandle handle)", " Retrieves the number of files that were found."},
	{"search_getfilename",PF_search_getfilename,PF_search_getfilename,447,PF_search_getfilename,77, "string(searchhandle handle, float num)", "Retrieves name of one of the files that was found by the initial search."},
	{"search_fopen", PF_search_fopen, PF_search_fopen, 0, PF_search_fopen, 0, "filestream(searchhandle handle, float num)"},
	{"search_getfilesize",PF_search_getfilesize,PF_search_getfilesize,0,PF_search_getfilesize,0, "float(searchhandle handle, float num)", "Retrieves the size of one of the files that was found by the initial search."},
	{"search_getfilemtime",PF_search_getfilemtime,PF_search_getfilemtime,0,PF_search_getfilemtime,0, "string(searchhandle handle, float num)", "Retrieves modification time of one of the files in %Y-%m-%d %H:%M:%S format."},
	{"search_getpackagename",PF_search_getpackagename,PF_search_getpackagename,0,PF_search_getpackagename,0, "string(searchhandle handle, float num)", "Retrieves the name of the package the file was found inside."},
	{"cvar_string",		PF_cvar_string,		PF_cvar_string,		448,	PF_cvar_string,71, "string(string cvarname)"},//DP_QC_CVAR_STRING
	{"findflags",		PF_findflags,		PF_findflags,		449,	PF_findflags,87, "entity(entity start, .float fld, float match)"},//DP_QC_FINDFLAGS
	{"findchainflags",	PF_findchainflags,	PF_findchainflags,	450,	PF_findchainflags,88, "entity(.float fld, float match, optional .entity chainfield)"},//DP_QC_FINDCHAINFLAGS
	{"gettagindex", PF_gettagindex, PF_gettagindex, 451, PF_NoMenu, D("float(entity e, string tagname)", "Returns the one-based index of the named MD3 tag, or zero if it was not found.")},
	{"gettaginfo", PF_gettaginfo, PF_gettaginfo, 452, PF_NoMenu, D("vector(entity e, float tagindex)", "Returns the world-space position of an MD3 tag, following attachments. Sets v_forward, v_right and v_up. Index zero uses the entity's transform.")},
	{"dropclient",		PF_dropclient,		PF_NoCSQC,			453,	PF_NoMenu, "void(entity player)"},//DP_SV_BOTCLIENT
	{"spawnclient",		PF_spawnclient,		PF_NoCSQC,			454,	PF_NoMenu, "entity()", "Spawns a dummy player entity.\nNote that such dummy players will be carried from one map to the next.\nWarning: DP_SV_CLIENTCOLORS DP_SV_CLIENTNAME are not implemented in quakespasm, so use KRIMZON_SV_PARSECLIENTCOMMAND's clientcommand builtin to change the bot's name/colours/skin/team/etc, in the same way that clients would ask."},//DP_SV_BOTCLIENT
	{"clienttype",		PF_clienttype,		PF_NoCSQC,			455,	PF_NoMenu, "float(entity client)"},//botclient
	{"WriteUnterminatedString",PF_WriteString2,PF_NoCSQC,		456,	PF_NoMenu, "void(float target, string str)"},	//writestring but without the null terminator. makes things a little nicer.
	{"te_flamejet", PF_sv_te_flamejet, PF_cl_te_flamejet, 457, PF_NoMenu, "void(vector org, vector velocity, float count)"},

	{"edict_num",		PF_edict_for_num,	PF_edict_for_num,	459,	PF_NoMenu, "entity(float entnum)"},//DP_QC_EDICT_NUM
	{"buf_create",		PF_buf_create,		PF_buf_create,		460,	PF_buf_create,440, "strbuf()"},//DP_QC_STRINGBUFFERS
	{"buf_del",			PF_buf_del,			PF_buf_del,			461,	PF_buf_del,441, "void(strbuf bufhandle)"},//DP_QC_STRINGBUFFERS
	{"buf_del_legacy",	PF_NoSSQC,			PF_NoCSQC,			0,	PF_buf_del,461, D("void(strbuf bufhandle)", "alias. superseded qss menuqc slot, kept bound for existing bytecode")},
	{"buf_getsize",		PF_buf_getsize,		PF_buf_getsize,		462,	PF_buf_getsize,442, "float(strbuf bufhandle)"},//DP_QC_STRINGBUFFERS
	{"buf_copy",		PF_buf_copy,		PF_buf_copy,		463,	PF_buf_copy,443, "void(strbuf bufhandle_from, strbuf bufhandle_to)"},//DP_QC_STRINGBUFFERS
	{"buf_sort",		PF_buf_sort,		PF_buf_sort,		464,	PF_buf_sort,444, "void(strbuf bufhandle, float sortprefixlen, float backward)"},//DP_QC_STRINGBUFFERS
	{"buf_implode",		PF_buf_implode,		PF_buf_implode,		465,	PF_buf_implode,445, "string(strbuf bufhandle, string glue)"},//DP_QC_STRINGBUFFERS
	{"bufstr_get",		PF_bufstr_get,		PF_bufstr_get,		466,	PF_bufstr_get,446, "string(strbuf bufhandle, float string_index)"},//DP_QC_STRINGBUFFERS
	{"bufstr_set",		PF_bufstr_set,		PF_bufstr_set,		467,	PF_bufstr_set,447, "void(strbuf bufhandle, float string_index, string str)"},//DP_QC_STRINGBUFFERS
	{"bufstr_add",		PF_bufstr_add,		PF_bufstr_add,		468,	PF_bufstr_add,448, "float(strbuf bufhandle, string str, float order)"},//DP_QC_STRINGBUFFERS
	{"bufstr_free",		PF_bufstr_free,		PF_bufstr_free,		469,	PF_bufstr_free,449, "void(strbuf bufhandle, float string_index)"},//DP_QC_STRINGBUFFERS

	{"asin",			PF_asin,			PF_asin,			471,	PF_asin,471, "float(float s)"},//DP_QC_ASINACOSATANATAN2TAN
	{"acos",			PF_acos,			PF_acos,			472,	PF_acos,472, "float(float c)"},//DP_QC_ASINACOSATANATAN2TAN
	{"atan",			PF_atan,			PF_atan,			473,	PF_atan,473, "float(float t)"},//DP_QC_ASINACOSATANATAN2TAN
	{"atan2",			PF_atan2,			PF_atan2,			474,	PF_atan2,474, "float(float c, float s)"},//DP_QC_ASINACOSATANATAN2TAN
	{"tan",				PF_tan,				PF_tan,				475,	PF_tan,475, "float(float a)"},//DP_QC_ASINACOSATANATAN2TAN
	{"strlennocol",		PF_strlennocol,		PF_strlennocol,		476,	PF_strlennocol,476, D("float(string s)", "Returns the number of characters in the string after any colour codes or other markup has been parsed.")},//DP_QC_STRINGCOLORFUNCTIONS
	{"strdecolorize",	PF_strdecolorize,	PF_strdecolorize,	477,	PF_strdecolorize,477, D("string(string s)", "Flattens any markup/colours, removing them from the string.")},//DP_QC_STRINGCOLORFUNCTIONS
	{"strftime",		PF_strftime,		PF_strftime,		478,	PF_strftime,478, "string(float uselocaltime, string format, ...)"},	//DP_QC_STRFTIME
	{"tokenizebyseparator",PF_tokenizebyseparator,PF_tokenizebyseparator,479,PF_tokenizebyseparator,479, "float(string s, string separator1, ...)"},	//DP_QC_TOKENIZEBYSEPARATOR
	{"strtolower",		PF_strtolower,		PF_strtolower,		480,	PF_strtolower,480, "string(string s)"},	//DP_QC_STRING_CASE_FUNCTIONS
	{"strtoupper",		PF_strtoupper,		PF_strtoupper,		481,	PF_strtoupper,481, "string(string s)"},	//DP_QC_STRING_CASE_FUNCTIONS
	{"cvar_defstring",	PF_cvar_defstring,	PF_cvar_defstring,	482,	PF_cvar_defstring,89, "string(string s)"},	//DP_QC_CVAR_DEFSTRING
	{"pointsound",		PF_sv_pointsound,	PF_cl_pointsound,	483,	PF_NoMenu, "void(vector origin, string sample, float volume, float attenuation)"},//DP_SV_POINTSOUND
	{"strreplace",		PF_strreplace,		PF_strreplace,		484,	PF_strreplace,484, "string(string search, string replace, string subject)"},//DP_QC_STRREPLACE
	{"strireplace",		PF_strireplace,		PF_strireplace,		485,	PF_strireplace,485, "string(string search, string replace, string subject)"},//DP_QC_STRREPLACE
	{"getsurfacepointattribute",PF_getsurfacepointattribute,PF_getsurfacepointattribute,				486,	PF_NoMenu, "vector(entity e, float s, float n, float a)"},//DP_QC_GETSURFACEPOINTATTRIBUTE

	{"crc16",			PF_crc16,			PF_crc16,			494,	PF_crc16,494, "float(float caseinsensitive, string s, ...)"},//DP_QC_CRC16
	{"cvar_type",		PF_cvar_type,		PF_cvar_type,		495,	PF_cvar_type,495, "float(string name)"},//DP_QC_CVAR_TYPE
	{"numentityfields",	PF_numentityfields,	PF_numentityfields,	496,	PF_numentityfields,496, D("float()", "Gives the number of named entity fields. Note that this is not the size of an entity, but rather just the number of unique names (ie: vectors use 4 names rather than 3).")},//DP_QC_ENTITYDATA
	{"findentityfield",	PF_findentityfield,	PF_findentityfield,	0,		PF_findentityfield,0, D("float(string fieldname)", "Find a field index by name.")},
	{"entityfieldref",	PF_entityfieldref,	PF_entityfieldref,	0,		PF_entityfieldref,0, D("typedef .__variant field_t;\nfield_t(float fieldnum)", "Returns a field value that can be directly used to read entity fields. Be sure to validate the type with entityfieldtype before using.")},//DP_QC_ENTITYDATA
	{"entityfieldname",	PF_entityfieldname,	PF_entityfieldname,	497,	PF_entityfieldname,497, D("string(float fieldnum)", "Retrieves the name of the given entity field.")},//DP_QC_ENTITYDATA
	{"entityfieldtype",	PF_entityfieldtype,	PF_entityfieldtype,	498,	PF_entityfieldtype,498, D("float(float fieldnum)", "Provides information about the type of the field specified by the field num. Returns one of the EV_ values.")},//DP_QC_ENTITYDATA
	{"getentityfieldstring",PF_getentfldstr,PF_getentfldstr,	499,	PF_getentfldstr,499, "string(float fieldnum, entity ent)"},//DP_QC_ENTITYDATA
	{"putentityfieldstring",PF_putentfldstr,PF_putentfldstr,	500,	PF_putentfldstr,500, "float(float fieldnum, entity ent, string s)"},//DP_QC_ENTITYDATA
	{"whichpack",		PF_whichpack,		PF_whichpack,		503,	PF_whichpack,503, D("string(string filename, optional float makereferenced)", "Returns the pak file name that contains the file specified. progs/player.mdl will generally return something like 'pak0.pak'. If makereferenced is true, clients will automatically be told that the returned package should be pre-downloaded and used, even if allow_download_refpackages is not set.")},//DP_QC_WHICHPACK
	{"getentity",		PF_NoSSQC,			PF_cl_getrenderentity,504,	PF_NoMenu, D("__variant(float entnum, float fieldnum)", "Looks up fields from non-csqc-visible entities. The entity will need to be within the player's pvs. fieldnum should be one of the GE_ constants.")},//DP_CSQC_QUERYRENDERENTITY
	{"uri_escape",		PF_uri_escape,		PF_uri_escape,		510,	PF_uri_escape,510, "string(string in)"},//DP_QC_URI_ESCAPE
	{"uri_unescape",	PF_uri_unescape,	PF_uri_unescape,	511,	PF_uri_unescape,511, "string(string in)"},//DP_QC_URI_ESCAPE
	{"num_for_edict",	PF_num_for_edict,	PF_num_for_edict,	512,	PF_num_for_edict,512, "float(entity ent)"},//DP_QC_NUM_FOR_EDICT
	{"uri_get",			PF_uri_get,			PF_uri_get,			513,	PF_uri_get,513, "float(string uril, float id, optional string postmimetype, optional string postdata)", "Starts an HTTP GET (or POST when postmimetype is set; a postdata of \"@path\" uploads that file as the body). The result arrives later via URI_Get_Callback(id, responsecode, body, bytes); responsecode is the HTTP status, or negative on transport failure."},//DP_QC_URI_GET
	{"tokenize_console",PF_tokenize_console,PF_tokenize_console,514,	PF_tokenize_console,514, D("float(string str)", "Tokenize a string exactly as the console's tokenizer would do so. The regular tokenize builtin became bastardized for convienient string parsing, which resulted in a large disparity that can be exploited to bypass checks implemented in a naive SV_ParseClientCommand function, therefore you can use this builtin to make sure it exactly matches.")},
	{"argv_start_index",PF_argv_start_index,PF_argv_start_index,515,	PF_argv_start_index,515, D("float(float idx)", "Returns the character index that the tokenized arg started at.")},
	{"argv_end_index",	PF_argv_end_index,	PF_argv_end_index,	516,	PF_argv_end_index,516, D("float(float idx)", "Returns the character index that the tokenized arg stopped at.")},
	{"buf_cvarlist",	PF_buf_cvarlist,	PF_buf_cvarlist,	517,	PF_buf_cvarlist,517, D("void(strbuf strbuf, string pattern, string antipattern)", "Populates the strbuf with a list of known cvar names.")},
	{"cvar_description",PF_cvar_description,PF_cvar_description,518,	PF_cvar_description,518, D("string(string cvarname)", "Retrieves the description of a cvar, for tooltips or help files. Returns null if it has none, see CVAR_TYPE_HASDESCRIPTION in cvar_type.")},
	{"gettime",			PF_gettimef,		PF_gettimef,		519,	PF_gettimef,67, "float(optional float timetype)"},
	{"boxparticles", PF_NoSSQC, PF_SCRIPT_CLIENT(PF_cl_boxparticles), 502, PF_NoMenu, D("void(float effectnum, entity owner, vector orgmin, vector orgmax, vector velmin, vector velmax, float count, optional float flags)", "Flag 128 draws a trail. Other particle override flags have no effect.")},

	{"gettime_legacy",	PF_NoSSQC,			PF_NoCSQC,			0,	PF_gettimef,519, D("float(optional float timetype)", "alias. superseded qss menuqc slot, kept bound for existing bytecode")},
	{"gettimed",		PF_gettimed,		PF_gettimed,		0,		PF_gettimed,0, "__double(optional int timetype)"},
	{"findkeysforcommand",PF_NoSSQC,		PF_cl_findkeysforcommand,521,PF_cl_findkeysforcommand,610, D("string(string command, optional float bindmap)", "Returns up to 16 keycodes in the selected bindmap (default 0). Matches at the start of a binding, including commands followed by arguments or a semicolon. Padded to at least two entries with -1. Parse with tokenize.")},
	{"findkeysforcommandex",PF_NoSSQC,		PF_cl_findkeysforcommandex,0,PF_cl_findkeysforcommandex,0, D("string(string command, optional float bindmap)", "Matches like findkeysforcommand and returns up to 16 key names without padding. Parse with tokenize.")},
	{"loadfromdata", PF_NoSSQC, PF_loadfromdata, 529, PF_NoMenu, D("float(string data)", "Restores saved fields into newly allocated client entities and returns 0 on success.")},
	{"loadfromfile", PF_NoSSQC, PF_loadfromfile, 530, PF_NoMenu, D("float(string name)", "Restores client entities from a game file and returns 0 on success.")},
	{"log",				PF_Logarithm,		PF_Logarithm,		532,	PF_Logarithm,532, D("float(float v, optional float base)", "Determines the logarithm of the input value according to the specified base. This can be used to calculate how much something was shifted by.")},
	{"soundlength",		PF_NoSSQC,			PF_cl_soundlength,	534,	PF_cl_soundlength,534, D("float(string sample)", "Provides a way to query the duration of a sound sample, allowing you to set up a timer to chain samples.")},
	{"buf_loadfile",	PF_buf_loadfile,	PF_buf_loadfile,	535,	PF_buf_loadfile,535, D("float(string filename, strbuf bufhandle)", "Appends the named file into a string buffer (which must have been created in advance). The return value merely says whether the file was readable.")},
	{"buf_writefile",	PF_buf_writefile,	PF_buf_writefile,	536,	PF_buf_writefile,536, D("float(filestream filehandle, strbuf bufhandle, optional float startpos, optional float numstrings)", "Writes the contents of a string buffer onto the end of the supplied filehandle (you must have already used fopen). Additional optional arguments permit you to constrain the writes to a subsection of the stringbuffer.")},
	{"bufstr_find",	PF_bufstr_find,		PF_bufstr_find,		537,	PF_bufstr_find,537, D("const float MATCH_AUTO=0, MATCH_EXACT=1, MATCH_LEFT=2, MATCH_RIGHT=3, MATCH_MIDDLE=4, MATCH_PATTERN=5;\nfloat(strbuf bufhandle, string match, optional float matchtype, optional float firstidx, optional float step)", "Finds the first matching string, returning its index (or -1). Defaults: MATCH_PATTERN, firstidx 0, step 1. Holes are skipped; step must be positive.")},

	{"setkeydest",		PF_NoSSQC,			PF_NoCSQC,			601,	PF_m_setkeydest,601, D("void(float dest)", "Grab key focus")},
	{"getkeydest",		PF_NoSSQC,			PF_NoCSQC,			602,	PF_m_getkeydest,602, D("float()", "Returns key focus")},
	{"setmousetarget",	PF_NoSSQC,			PF_m_setmousetarget,603,	PF_m_setmousetarget,603, D("void(float dest)", "Grab mouse focus")},
	{"getmousetarget",	PF_NoSSQC,			PF_m_getmousetarget,604,	PF_m_getmousetarget,604, D("float()", "Returns mouse focus")},

	{"callfunction",	PF_callfunction,	PF_callfunction,			605,PF_callfunction,			605, D("void(.../*, string funcname*/)", "Invokes the named function. The function name is always passed as the last parameter and must always be present. The others are passed to the named function as-is")},
	{"writetofile",		PF_writetofile,		PF_writetofile,				606,PF_writetofile,				606, D("void(filestream fh, entity e)", "Writes an entity's fields to a frik_file file handle.")},
	{"isfunction",		PF_isfunction,		PF_isfunction,				607,PF_isfunction,				607, D("float(string s)", "Returns true if the named function exists and can be called with the callfunction builtin.")},
	{"getresolution",			PF_NoSSQC,	PF_cl_getresolution,		608,PF_cl_getresolution,		608, D("vector(float mode, optional float forfullscreen)", "Returns the sizes the window's monitor supports, smallest first, or its desktop size for -1. Returns '0 0 0' past the last one.")},
	{"gethostcachevalue",		PF_NoSSQC,	PF_gethostcachevalue,		611,PF_gethostcachevalue,		611, D("float(float type)", "Returns number of servers known")},
	{"gethostcachestring",		PF_NoSSQC,	PF_gethostcachestring,		612,PF_gethostcachestring,		612, D("string(float type, float hostnr)", "Retrieves some specific type of info about the specified server.")},
	{"parseentitydata",	PF_parseentitydata, PF_parseentitydata,			613,PF_parseentitydata,			613, D("float(entity e, string s, optional float offset)", "Reads a single entity's fields into an already-spawned entity. s should contain field pairs like in a saved game: {\"foo1\" \"bar\" \"foo2\" \"5\"}. Returns <=0 on failure, otherwise returns the offset in the string that was read to.")},
	{"generateentitydata", PF_NoSSQC, PF_generateentitydata, 0, PF_NoMenu, D("string(entity ent)", "Serializes entity fields into a temporary string. Returns null if the entity exceeds the temporary-string limit.")},
	{"resethostcachemasks",		PF_NoSSQC,	PF_resethostcachemasks,		615,PF_resethostcachemasks,		615, D("void()", "Resets server listing filters.")},
	{"sethostcachemaskstring",	PF_NoSSQC,	PF_sethostcachemaskstring,	616,PF_sethostcachemaskstring,	616, D("void(float mask, float fld, string str, float op)", "Adds a server list filter using string comparisons. Mask bit 512 combines it with OR.")},
	{"sethostcachemasknumber",	PF_NoSSQC,	PF_sethostcachemasknumber,	617,PF_sethostcachemasknumber,	617, D("void(float mask, float fld, float num, float op)", "Adds a server list filter using numeric comparisons. Mask bit 512 combines it with OR.")},
	{"resorthostcache",			PF_NoSSQC,	PF_resorthostcache,			618,PF_resorthostcache,			618, D("void()", "Rebuild the visible server list according to filters and sort terms")},
	{"sethostcachesort",		PF_NoSSQC,	PF_sethostcachesort,		619,PF_sethostcachesort,		619, D("void(float fld, float descending)", "Changes which field to sort by.")},
	{"refreshhostcache",		PF_NoSSQC,	PF_refreshhostcache,		620,PF_refreshhostcache,		620, D("void(optional float dopurge)", "Refresh all sources, requery maps, etc.")},
	{"gethostcachenumber",		PF_NoSSQC,	PF_gethostcachenumber,		621,PF_gethostcachenumber,		621, D("float(float fld, float hostnr)", "Alternative to gethostcachestring, avoiding tempstrings.")},
	{"gethostcacheindexforkey",	PF_NoSSQC,	PF_gethostcacheindexforkey,	622,PF_gethostcacheindexforkey,	622, D("float(string key)", "Retrieves a field index for the provided name")},
	{"addwantedhostcachekey",	PF_NoSSQC,	PF_cl_addwantedhostcachekey,	623,PF_cl_addwantedhostcachekey,	623, D("void(string key)", "No-op: every server browser key is always available.")},
	{"getextresponse", PF_NoSSQC, PF_getextresponse, 624, PF_getextresponse, 624, D("string()", "Returns an empty string. No extResponse queue is available.")},
	{"netaddress_resolve", PF_NoSSQC, PF_netaddress_resolve, 625, PF_netaddress_resolve, 625, D("string(string host, optional float defaultport)", "Resolves a host or numeric address and returns its numeric address. A port in the address overrides the optional default port.")},


//	{"generateentitydata",PF_generateentitydata,NULL,				0,	PF_NoMenu, D("string(entity e)", "Dumps the entities fields into a string which can later be parsed with parseentitydata."}),
	{"getgamedirinfo",	PF_NoSSQC,			PF_getgamedirinfo,			626,	PF_getgamedirinfo,626, D("string(float n, float prop)", "Provides a way to enumerate available mod directories.")},
	{"sprintf",			PF_sprintf,			PF_sprintf,					627,	PF_sprintf,627, "string(string fmt, ...)"},
	{"getsurfacenumtriangles",PF_getsurfacenumtriangles,PF_getsurfacenumtriangles,628,PF_NoMenu, "float(entity e, float s)"},
	{"getsurfacetriangle",PF_getsurfacetriangle,PF_getsurfacetriangle,	629,	PF_NoMenu, "vector(entity e, float s, float n)"},
	{"setkeybind",		PF_NoSSQC,			PF_cl_setkeybind,			630,	PF_cl_setkeybind,630, "float(float key, string bind, optional float bindmap, optional float modifier)", "Changes a key binding."},
	{"getbindmaps",		PF_NoSSQC,			PF_cl_getbindmaps,			631,	PF_cl_getbindmaps,631, "vector()", "Returns the active primary and fallback bindmaps."},
	{"setbindmaps",		PF_NoSSQC,			PF_cl_setbindmaps,			632,	PF_cl_setbindmaps,632, "float(vector bm)", "Changes the active bindmaps and returns 1. Invalid maps select map 0."},
#ifndef _WIN32
	{"fcopy", PF_fcopy, PF_fcopy, 650, PF_fcopy, 650, D("float(string source, string destination)", "Copies a game file into the writable data directory. Returns 0 on success.")},
	{"frename", PF_frename, PF_frename, 651, PF_frename, 651, D("float(string source, string destination)", "Renames a file in the writable data directory. Returns 0 on success.")},
	{"fremove", PF_fremove, PF_fremove, 652, PF_fremove, 652, D("float(string name)", "Removes a regular file from the writable data directory. Returns 0 on success.")},
#endif
	{"fexists", PF_fexists, PF_fexists, 653, PF_fexists, 653, D("float(string name)", "Checks for a loose file in the current writable game directory.")},
	{"clipboard_set", PF_NoSSQC, PF_cl_clipboard_set, 0, PF_cl_clipboard_set, 0, "void(int cliptype, string text)"},
	{"cvars_haveunsaved", PF_NoSSQC, PF_cvars_haveunsaved, 0, PF_cvars_haveunsaved, 0, "float()"},
	{"setpause", PF_sv_setpause, PF_cl_setpause, 531, PF_NoMenu, D("float(float pause)", "SSQC: sets whether the server is paused and returns the previous state. CSQC: pauses local single-player simulation while CSQC requests it.")},
	{"stopsound", PF_NoSSQC, PF_cs_stopsound, 0, PF_NoMenu, "void(entity ent, float channel)"},
	{"soundupdate", PF_NoSSQC, PF_cs_soundupdate, 0, PF_NoMenu, D("float(entity ent, float channel, string sample, float volume, float attenuation, optional float pitch, optional float flags, optional float offset)", "Changes the current local entity sound. Only native pitch and zero flags are supported.")},
	{"getsoundtime", PF_NoSSQC, PF_cs_getsoundtime, 533, PF_NoMenu, "float(entity ent, float channel)"},
	{"getchannellevel", PF_NoSSQC, PF_cs_getchannellevel, 0, PF_NoMenu, "float(entity ent, float channel)"},
	{"getsoundindex", PF_NoSSQC, PF_cs_getsoundindex, 0, PF_NoMenu, "float(string sample, optional float queryonly)"},
	{"soundnameforindex", PF_NoSSQC, PF_cs_soundnameforindex, 0, PF_NoMenu, "string(float index)"},
	{"digest_hex",		PF_digest_hex,		PF_digest_hex,				639,	PF_digest_hex, 639, "string(string digest, string data, ...)"},
};

qboolean PR_Can_Particles(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	if (prot == PROTOCOL_VERSION_DP7)
		return true;	//a bit different, but works
	else if (pext2 || (pext1&PEXT1_CSQC))
		return true;	//a bit different, but works
	else
		return false;	//sorry. don't report it as supported.
}
qboolean PR_Can_Ent_Alpha(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	if (prot != PROTOCOL_NETQUAKE)
		return true;	//most base protocols support it
	else if (pext2 & PEXT2_REPLACEMENTDELTAS)
		return true;	//as does fte's extensions
	else
		return false;	//sorry. don't report it as supported.
}
qboolean PR_Can_Ent_ColorMod(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	if (prot == PROTOCOL_VERSION_DP7)
		return true;	//dpp7 supports it
	else if (pext2 & PEXT2_REPLACEMENTDELTAS)
		return true;	//as does fte's extensions
	else
		return false;	//sorry. don't report it as supported.
}
qboolean PR_Can_Ent_Scale(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	if (prot == PROTOCOL_RMQ || prot == PROTOCOL_VERSION_DP7)
		return true;	//some base protocols support it
	else if (pext2 & PEXT2_REPLACEMENTDELTAS)
		return true;	//as does fte's extensions
	else
		return false;	//sorry. don't report it as supported.
}
static void PR_EnablePrecacheAnyTime(void)
{
	qcvm->precacheanytime = true;
}
static qboolean PR_CanPushRotate(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	return !qcvm->qexlogic;	//QuakeEx QC advances pusher angles itself, so don't promise DP angular pushing.
}
static void PR_EnablePushRotate(void)
{
	qcvm->rotatingbmodelmode = ROTATINGBMODEL_ENGINE_PUSH;
}
qboolean PR_Can_EF_Red_Blue(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	return true;
}
static void PR_Enable_EF_Red_Blue(void)
{
	qcvm->brokeneffects = false;
}
qboolean PR_Can_EX_EXTENDED_EF(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	return qcvm->brokeneffects;
}
qboolean PR_Can_EX_MOVETYPE_GIB(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	return qcvm->brokenbouncemissile;
}
qboolean PR_NotQEX(unsigned int prot, unsigned int pext1, unsigned int pext2)
{	//extensions with builtins in the relevant range are broken by quakeex
	if (qcvm->brokenbouncemissile)
		return false;
	return true;
}
static qboolean PR_Can_MD3Attachments(unsigned int prot, unsigned int pext1, unsigned int pext2)
{
	return qcvm == &cl.qcvm || (pext2 & PEXT2_REPLACEMENTDELTAS);
}

enum
{
	QCEVM_SS = 1u<<0,
	QCEVM_CS = 1u<<1,
	QCEVM_MN = 1u<<2,
};
typedef struct
{
	const char *name;
	qboolean (*is_supported)(unsigned int prot, unsigned int pext1, unsigned int pext2);
	void (*on_enable)(void);
	unsigned int vms;
} qcextension_t;
static const qcextension_t qcextensions[] =
{
	{"DP_CON_SET"},
	{"DP_CON_SETA"},
	{"DP_CSQC_QUERYRENDERENTITY"},
	{"DP_CSQC_ROTATEMOVES",		NULL,	NULL,	QCEVM_CS},
	{"DP_EF_NOSHADOW"},
	{"DP_EF_BLUE",				PR_Can_EF_Red_Blue,	PR_Enable_EF_Red_Blue},
	{"DP_EF_RED",				PR_Can_EF_Red_Blue,	PR_Enable_EF_Red_Blue},
	{"DP_ENT_ALPHA",			PR_Can_Ent_Alpha},	//already in quakespasm, supposedly.
	{"DP_ENT_COLORMOD",			PR_Can_Ent_ColorMod},
	{"DP_ENT_EXTERIORMODELTOCLIENT"},
	{"DP_ENT_SCALE",			PR_Can_Ent_Scale},
	{"DP_ENT_TRAILEFFECTNUM",	PR_Can_Particles},
	{"DP_ENT_VIEWMODEL"},	//viewmodelforclient
	{"DP_GFX_QUAKE3MODELTAGS",	PR_Can_MD3Attachments, NULL, QCEVM_SS|QCEVM_CS},
	{"DP_QC_GETTAGINFO",		NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"DP_INPUTBUTTONS"},
	{"DP_QC_AUTOCVARS"},	//they won't update on changes
	{"DP_QC_ASINACOSATANATAN2TAN"},
	{"DP_QC_CHANGEPITCH",		PR_NotQEX,	NULL,	QCEVM_SS|QCEVM_CS},
	{"DP_QC_COPYENTITY"},
	{"DP_QC_CRC16"},
	//{"DP_QC_DIGEST"},	//fte doesn't list the generic one either, only the specific algorithms.
	{"DP_QC_DIGEST_SHA256"},
	{"DP_QC_CVAR_DEFSTRING"},
	{"DP_QC_CVAR_STRING"},
	{"DP_QC_CVAR_TYPE"},
	{"DP_QC_EDICT_NUM"},
	{"DP_QC_ENTITYDATA"},
	{"DP_QC_ETOS"},
	{"DP_QC_FINDCHAIN"},
	{"DP_QC_FINDCHAINFLAGS"},
	{"DP_QC_FINDCHAINFLOAT"},
	{"DP_QC_FINDFLAGS"},
	{"DP_QC_FINDFLOAT",			PR_NotQEX},
	{"DP_QC_FS_SEARCH"},
	{"DP_QC_FS_SEARCH_PACKFILE"},
	{"DP_QC_GETLIGHT",			PR_NotQEX},
	{"DP_QC_GETSURFACE"},
	{"DP_QC_GETSURFACETRIANGLE"},
	{"DP_QC_GETSURFACEPOINTATTRIBUTE"},
	{"DP_QC_MINMAXBOUND",		PR_NotQEX},
	{"DP_QC_MULTIPLETEMPSTRINGS"},
	{"DP_QC_RANDOMVEC",			PR_NotQEX},
	{"DP_QC_RENDER_SCENE"},	//meaningful for menuqc
	{"DP_QC_SINCOSSQRTPOW",		PR_NotQEX},
	{"DP_QC_SPRINTF"},
	{"DP_QC_STRFTIME"},
	{"DP_QC_STRING_CASE_FUNCTIONS"},
	{"DP_QC_STRINGBUFFERS"},
	{"DP_QC_STRINGCOLORFUNCTIONS"},
	{"DP_QC_STRREPLACE"},
	{"DP_QC_TOKENIZEBYSEPARATOR"},
	{"DP_QC_TRACEBOX",			PR_NotQEX},
	{"DP_QC_TRACETOSS"},
	{"DP_QC_TRACE_MOVETYPES"},
	{"DP_QC_URI_ESCAPE"},
//	{"DP_QC_URI_GET"},	//URI_Get_Callback passes raw HTTP status (200) instead of DP/FTE's 0-for-200 convention
//	{"DP_QC_URI_POST"},
	{"DP_QC_VECTOANGLES_WITH_ROLL"},
	{"DP_QC_VECTORVECTORS"},
	{"DP_QC_WHICHPACK"},
	{"DP_VIEWZOOM"},
	{"DP_REGISTERCVAR",			PR_NotQEX},
	{"DP_SV_BOTCLIENT"},
	{"DP_SV_CUSTOMIZEENTITYFORCLIENT"},
	{"DP_SV_DRAWONLYTOCLIENT"},
	{"DP_SV_DROPCLIENT"},
	{"DP_SV_EFFECT",			NULL,	NULL,	QCEVM_SS|QCEVM_CS},	//ssqc version only reaches clients with fte extensions
	{"DP_SV_NODRAWTOCLIENT"},
//	{"DP_SV_POINTPARTICLES",	PR_Can_Particles},	//can't enable this, because certain mods then assume that we're DP and all the particles break.
	{"DP_SV_POINTSOUND"},
	{"DP_SV_PRECACHEANYTIME",	NULL,				PR_EnablePrecacheAnyTime},
	{"DP_SV_PRINT"},
	{"DP_SV_ROTATINGBMODEL",	PR_CanPushRotate,		PR_EnablePushRotate},
	{"DP_SV_SETCOLOR"},
	{"DP_SV_SPAWNFUNC_PREFIX"},
	{"DP_SV_WRITEUNTERMINATEDSTRING"},
	{"DP_TE_BLOOD",				NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"DP_TE_CUSTOMFLASH",		NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"DP_TE_EXPLOSIONRGB",		NULL,	NULL,	QCEVM_SS|QCEVM_CS},
#ifdef PSET_SCRIPT
	{"DP_TE_PARTICLECUBE",		NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"DP_TE_PARTICLERAIN",		PR_Can_Particles},
	{"DP_TE_PARTICLESNOW",		PR_Can_Particles},
#endif
	{"DP_TE_SMALLFLASH",		NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"DP_TE_SPARK",				NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	//like fte, DP_TE_BLOODSHOWER/FLAMEJET/PLASMABURN/QUADEFFECTS1 stay unadvertised: they need an external particle config to look right.
	{"DP_TE_STANDARDEFFECTBUILTINS"},
	{"EXT_BITSHIFT"},
	{"EXT_CSQC"},
	{"EX_EXTENDED_EF",			PR_Can_EX_EXTENDED_EF},
	{"EX_MOVETYPE_GIB",			PR_Can_EX_MOVETYPE_GIB},
//	{"EX_PROMPT",				PR_Can_EX_PROMPT},	//clientside psuedo-centerprint menus to make things more game-controller friendly (FTE servers implement this by intercepting movement and generating centerprints).
	{"FRIK_FILE",				PR_NotQEX},		//lacks the file part, but does have the strings part.
	{"FTE_CALLTIMEOFDAY",		NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"FTE_CSQC_SERVERBROWSER"},	//callable from csqc too, for feature parity.
	{"FTE_CSQC_WINDOWCAPTION",	NULL,	NULL,	QCEVM_CS|QCEVM_MN},
	{"FTE_ENT_SKIN_CONTENTS"},	//SOLID_BSP&&skin==CONTENTS_FOO changes CONTENTS_SOLID to CONTENTS_FOO, allowing you to swim in moving ents without qc hacks, as well as correcting view cshifts etc.
#ifdef PSET_SCRIPT
	{"FTE_PART_SCRIPT"},
	{"FTE_PART_NAMESPACES"},
#ifdef PSET_SCRIPT_EFFECTINFO
	{"FTE_PART_NAMESPACE_EFFECTINFO"},
#endif
#endif
	{"FTE_QC_CHECKCOMMAND"},
	{"FTE_QC_CHECKPVS",			NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"FTE_QC_CROSSPRODUCT"},
	{"FTE_QC_DIGEST_SHA1"},
	{"FTE_QC_DIGEST_SHA224"},
	{"FTE_QC_DIGEST_SHA384"},
	{"FTE_QC_DIGEST_SHA512"},
	{"FTE_QC_FS_SEARCH_SIZEMTIME"},
	{"FTE_QC_HARDWARECURSORS"},
	{"FTE_QC_HASHTABLES", NULL, NULL, QCEVM_CS},
	{"FTE_QC_INFOKEY",			PR_NotQEX},
	{"FTE_QC_INTCONV"},
	{"FTE_QC_MULTICAST",		PR_NotQEX},
	{"FTE_QC_PAUSED",			NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	{"FTE_SOLID_BSPTRIGGER"},
	{"FTE_STRINGS",				PR_NotQEX},
#ifdef PSET_SCRIPT
	{"FTE_SV_POINTPARTICLES",	PR_Can_Particles},
#endif
	{"FTE_TE_STANDARDEFFECTBUILTINS",	NULL,	NULL,	QCEVM_SS|QCEVM_CS},
	//FTE_MVD_PLAYERSTATS: not advertised, getplayerstat only reports the local view player (no mvd playback).
	{"KRIMZON_SV_PARSECLIENTCOMMAND"},
	{"QSSM_SV_VIEWPVSFLAGS",	NULL,	NULL,	QCEVM_SS},	//.float viewpvsflags on a client widens what it is sent (observers seeing through liquids).
	{"ZQ_QC_STRINGS",			PR_NotQEX},
};

static void PF_checkextension(void)
{
	const char *extname = G_STRING(OFS_PARM0);
	unsigned int i;
	const qcextension_t *ext;
	size_t j;
	cvar_t *v;
	char *cvn;
	for (i = 0; i < countof(qcextensions); i++)
	{
		if (!strcmp(extname, qcextensions[i].name))
		{
			ext = &qcextensions[i];
			if (ext->vms)
			{
				unsigned int curvm = 0;
				if (qcvm == &sv.qcvm)
					curvm = QCEVM_SS;
				else if (qcvm == &cl.qcvm)
					curvm = QCEVM_CS;
				else if (qcvm == &cls.menu_qcvm)
					curvm = QCEVM_MN;
				if (!(ext->vms & curvm))
				{
					if (!pr_checkextension.value)
						Con_Printf("Mod queried extension %s, but not supported in this VM\n", extname);
					G_FLOAT(OFS_RETURN) = false;
					return;
				}
			}
			if (ext->is_supported)
			{
				unsigned int prot, pext1, pext2;
				extern unsigned int sv_protocol;
				extern unsigned int sv_protocol_pext1;
				extern unsigned int sv_protocol_pext2;
				extern cvar_t cl_nopext;
				if (sv.active || qcvm == &sv.qcvm)
				{	//server or client+server
					prot = sv_protocol;
					pext1 = sv_protocol_pext1;
					pext2 = sv_protocol_pext2;

					//if the server seems to be set up for singleplayer then filter by client settings. otherwise just assume the best.
					if (!isDedicated && svs.maxclients == 1 && cl_nopext.value)
						pext1 = pext2 = 0;
				}
				else if (cls.state == ca_connected)
				{	//client only (or demo)
					prot = cl.protocol;
					pext1 = cl.protocol_pext1;
					pext2 = cl.protocol_pext2;
				}
				else
				{	//menuqc? ooer
					prot = 0;
					pext1 = 0;
					pext2 = 0;
				}
				if (!ext->is_supported(prot, pext1, pext2))
				{
					if (!pr_checkextension.value)
						Con_Printf("Mod queried extension %s, but not enabled\n", extname);
					G_FLOAT(OFS_RETURN) = false;
					return;
				}
			}

			cvn = va("pr_ext_%s", ext->name);
			for (j = 0; cvn[j]; j++)
				if (cvn[j] >= 'A' && cvn[j] <= 'Z')
					cvn[j] = 'a' + (cvn[j]-'A');
			v = Cvar_Create(cvn, "1");
			if (v && !v->value)
			{
				if (!pr_checkextension.value)
					Con_Printf("Mod queried extension %s, but blocked by cvar\n", extname);
				G_FLOAT(OFS_RETURN) = false;
				return;
			}
			if (ext->on_enable)
				ext->on_enable();
			if (!pr_checkextension.value)
				Con_Printf("Mod found extension %s\n", extname);
			G_FLOAT(OFS_RETURN) = true;
			return;
		}
	}
	if (!pr_checkextension.value)
		Con_DPrintf("Mod tried extension %s\n", extname);
	G_FLOAT(OFS_RETURN) = false;
}

static qboolean PR_BuiltinStub(const char *desc, qboolean server)
{
	return desc && (!strncmp(desc, "stub.", 5) || (server && !strncmp(desc, "SSQC stub.", 10)));
}

static void PF_builtinsupported(void)
{
	const char *biname = G_STRING(OFS_PARM0);
	unsigned int i;
	for (i = 0; i < sizeof(extensionbuiltins) / sizeof(extensionbuiltins[0]); i++)
	{
		if (!strcmp(extensionbuiltins[i].name, biname))
		{	//don't report a number the current module has no handler for - mapping it would just fail on the call.
			if (qcvm == &cls.menu_qcvm)
				G_FLOAT(OFS_RETURN) = extensionbuiltins[i].menufunc?extensionbuiltins[i].number_menuqc:0;
			else if (qcvm == &cl.qcvm)
				G_FLOAT(OFS_RETURN) = extensionbuiltins[i].csqcfunc?extensionbuiltins[i].number:0;
			else if (qcvm == &sv.qcvm)
				G_FLOAT(OFS_RETURN) = extensionbuiltins[i].ssqcfunc?extensionbuiltins[i].number:0;
			else
				G_FLOAT(OFS_RETURN) = 0;
			return;
		}
	}
	G_FLOAT(OFS_RETURN) = 0;
}


static void PF_checkbuiltin (void)
{
	func_t funcref = G_INT(OFS_PARM0);
	if ((unsigned int)funcref < (unsigned int)qcvm->progs->numfunctions)
	{
		dfunction_t *fnc = &qcvm->functions[(unsigned int)funcref];
//		const char *funcname = PR_GetString(fnc->s_name);
		int binum = -fnc->first_statement;
		unsigned int i;

		//qc defines the function at least. nothing weird there...
		if (binum > 0 && binum < qcvm->numbuiltins)
		{
			if (qcvm->builtins[binum] == PF_Fixme)
			{
				G_FLOAT(OFS_RETURN) = false;	//the builtin with that number isn't defined.
				if (qcvm == &cls.menu_qcvm)
				{
					for (i = 0; i < sizeof(extensionbuiltins) / sizeof(extensionbuiltins[0]); i++)
					{
						if (extensionbuiltins[i].number_menuqc == binum)
						{	//but it will be defined if its actually executed.
							if (PR_BuiltinStub(extensionbuiltins[i].desc, qcvm == &sv.qcvm))
								G_FLOAT(OFS_RETURN) = false;	//pretend it won't work if it probably won't be useful
							else if (!extensionbuiltins[i].menufunc)
								G_FLOAT(OFS_RETURN) = false;	//works, but not in this module
							else
								G_FLOAT(OFS_RETURN) = true;
							break;
						}
					}
				}
				else
				{
					for (i = 0; i < sizeof(extensionbuiltins) / sizeof(extensionbuiltins[0]); i++)
					{
						if (extensionbuiltins[i].number == binum)
						{	//but it will be defined if its actually executed.
							if (PR_BuiltinStub(extensionbuiltins[i].desc, qcvm == &sv.qcvm))
								G_FLOAT(OFS_RETURN) = false;	//pretend it won't work if it probably won't be useful
							else if ((qcvm == &cl.qcvm && !extensionbuiltins[i].csqcfunc)
								 || (qcvm == &sv.qcvm && !extensionbuiltins[i].ssqcfunc))
								G_FLOAT(OFS_RETURN) = false;	//works, but not in this module
							else
								G_FLOAT(OFS_RETURN) = true;
							break;
						}
					}
				}
			}
			else
			{
				G_FLOAT(OFS_RETURN) = true;		//its defined, within the sane range, mapped, everything. all looks good.
				//we should probably go through the available builtins and validate that the qc's name matches what would be expected
				//this is really intended more for builtins defined as #0 though, in such cases, mismatched assumptions are impossible.
			}
		}
		else
			G_FLOAT(OFS_RETURN) = false;	//not a valid builtin (#0 builtins get remapped at load, even if the builtin is activated then)
	}
	else
	{	//not valid somehow.
		G_FLOAT(OFS_RETURN) = false;
	}
}

void PF_Fixme (void)
{
	//interrogate the vm to try to figure out exactly which builtin they just tried to execute.
	dstatement_t *st = &qcvm->statements[qcvm->xstatement];
	eval_t *glob = (eval_t*)&qcvm->globals[st->a];
	if ((unsigned int)glob->function < (unsigned int)qcvm->progs->numfunctions)
	{
		dfunction_t *fnc = &qcvm->functions[(unsigned int)glob->function];
		const char *funcname = PR_GetString(fnc->s_name);
		int binum = -fnc->first_statement;
		unsigned int i;
		if (binum >= 0)
		{
			//find an extension with the matching number
			for (i = 0; i < sizeof(extensionbuiltins) / sizeof(extensionbuiltins[0]); i++)
			{
				int num = (qcvm == &cls.menu_qcvm?extensionbuiltins[i].number_menuqc:extensionbuiltins[i].number);
				if (num == binum)
				{	//set it up so we're faster next time
					builtin_t bi = NULL;
					if (qcvm == &sv.qcvm)
						bi = extensionbuiltins[i].ssqcfunc;
					else if (qcvm == &cl.qcvm)
						bi = extensionbuiltins[i].csqcfunc;
					else if (qcvm == &cls.menu_qcvm)
						bi = extensionbuiltins[i].menufunc;
					if (!bi)
						continue;

					num = (qcvm == &cls.menu_qcvm?extensionbuiltins[i].documentednumber_menuqc:extensionbuiltins[i].documentednumber);
					if (!pr_checkextension.value || (PR_BuiltinStub(extensionbuiltins[i].desc, qcvm == &sv.qcvm)))
						Con_Warning("Mod is using builtin #%u - %s\n", num, extensionbuiltins[i].name);
					else
						Con_DPrintf2("Mod uses builtin #%u - %s\n", num, extensionbuiltins[i].name);
					qcvm->builtins[binum] = bi;
					qcvm->builtins[binum]();
					return;
				}
			}

			PR_RunError ("unimplemented builtin #%i - %s", binum, funcname);
		}
	}
	PR_RunError ("PF_Fixme: not a builtin...");
}

/*static void PF_Fixme_noext (void)
{
	//interrogate the vm to try to figure out exactly which builtin they just tried to execute.
	dstatement_t *st = &qcvm->statements[qcvm->xstatement];
	eval_t *glob = (eval_t*)&qcvm->globals[st->a];
	if ((unsigned int)glob->function < (unsigned int)qcvm->progs->numfunctions)
	{
		dfunction_t *fnc = &qcvm->functions[(unsigned int)glob->function];
		const char *funcname = PR_GetString(fnc->s_name);
		int binum = -fnc->first_statement;
		if (binum >= 0)
			PR_RunError ("unimplemented builtin #%i - %s", binum, funcname);
	}
	PR_RunError ("PF_Fixme: not a builtin...");
}*/


//called at map end
void PR_ShutdownExtensions(void)
{
	PR_UnzoneAll();
	PF_frikfile_shutdown();
	PF_search_shutdown();
	PF_buf_shutdown();
	tokenize_flush();
	if (qcvm->cursorhandle)
		VID_SetCursor(qcvm, NULL, NULL, 1);	//its handle is about to be forgotten
	if (qcvm == &cl.qcvm)
	{
		for (int i = 1; i < (int)countof(csqc_tables); ++i)
			if (csqc_tables[i].buckets)
				PR_HashClear(&csqc_tables[i]);
		free(csqcmapentitystring);
		csqcmapentitystring = NULL;
		csqcmapentitydata = NULL;
		PR_ReloadPics(true);
	}
	if (qcvm == &cls.menu_qcvm)
	{
		PR_MenuModels_Clear();
		memset(&polygon_state[1], 0, sizeof(polygon_state[1]));
	}

	pr_ext_warned_particleeffectnum = 0;
}

func_t PR_FindExtFunction(const char *entryname)
{	//depends on 0 being an invalid function,
	dfunction_t *func = ED_FindFunction(entryname);
	if (func)
		return func - qcvm->functions;
	return 0;
}
static void *PR_FindExtGlobal(int type, const char *name)
{
	ddef_t *def = ED_FindGlobal(name);
	int words = type == ev_vector ? 3 : 1;
	if (def && (def->type&~DEF_SAVEGLOBAL) == type && def->ofs <= qcvm->progs->numglobals - words)
		return qcvm->globals + def->ofs;
	return NULL;
}

void PR_AutoCvarChanged(cvar_t *var)
{
	char *n;
	ddef_t *glob;
	qcvm_t *oldqcvm = qcvm;
	PR_SwitchQCVM(NULL);
	if (sv.active)
	{
		PR_SwitchQCVM(&sv.qcvm);
		n = va("autocvar_%s", var->name);
		glob = ED_FindGlobal(n);
		if (glob)
		{
			if (!ED_ParseEpair ((void *)qcvm->globals, glob, var->string, true))
				Con_Warning("EXT: Unable to configure %s\n", n);
		}
		PR_SwitchQCVM(NULL);
	}
	if (cl.qcvm.globals)
	{
		PR_SwitchQCVM(&cl.qcvm);
		n = va("autocvar_%s", var->name);
		glob = ED_FindGlobal(n);
		if (glob)
		{
			if (!ED_ParseEpair ((void *)qcvm->globals, glob, var->string, true))
				Con_Warning("EXT: Unable to configure %s\n", n);
		}
		PR_SwitchQCVM(NULL);
	}
	if (cls.menu_qcvm.globals)
	{
		PR_SwitchQCVM(&cls.menu_qcvm);
		n = va("autocvar_%s", var->name);
		glob = ED_FindGlobal(n);
		if (glob)
		{
			if (!ED_ParseEpair ((void *)qcvm->globals, glob, var->string, true))
				Con_Warning("EXT: Unable to configure %s\n", n);
		}
		PR_SwitchQCVM(NULL);
	}
	PR_SwitchQCVM(oldqcvm);
}

void PR_InitExtensions(void)
{
	size_t i, g,m;
	//this only needs to be done once. because we're evil. 
	//it should help slightly with the 'documentation' above at least.
	g = m = sizeof(qcvm->builtins)/sizeof(qcvm->builtins[0]);
	for (i = 0; i < sizeof(extensionbuiltins)/sizeof(extensionbuiltins[0]); i++)
	{
		if (extensionbuiltins[i].documentednumber)
			extensionbuiltins[i].number = extensionbuiltins[i].documentednumber;
		else
			extensionbuiltins[i].number = --g;
		if (extensionbuiltins[i].documentednumber_menuqc)
			extensionbuiltins[i].number_menuqc = extensionbuiltins[i].documentednumber_menuqc;
		else
			extensionbuiltins[i].number_menuqc = --m;
	}
}

//qss-m originally gave these its csqc numbers in menuqc. fte's numbering (which we now follow)
//puts buf_del on #441, which is where qss-m's tokenize used to live - so bytecode built against
//either set would silently call the wrong builtin. remap the superseded pairs by name at load.
static const struct
{
	const char *name;
	int oldnum;
	int newnum;
} menuqc_legacybuiltins[] =
{
	{"tokenize",	441,	58},
	{"buf_del",		461,	441},
};

//called at map start
void PR_EnableExtensions(ddef_t *pr_globaldefs)
{
	unsigned int i, j;
	unsigned int numautocvars = 0;
	qboolean menuqc = qcvm == &cls.menu_qcvm;

	for (i = qcvm->numbuiltins; i < countof(qcvm->builtins); i++)
		qcvm->builtins[i] = PF_Fixme;
	qcvm->numbuiltins = i;
	if (qcvm == &sv.qcvm &&
		((PR_FindExtFunction("ex_centerprint") && !PR_FindExtFunction("centerprint")) ||	//if we've got an ext_centerprint builtin defined, but no centerprint, then assume its remaster-specific.
			PR_FindExtFunction("finaleFinished")))	//earlier versions of the remaster included builtins which lacked prefixes. any fteextensions.qc or whatever will include the ex_ prefix so this is useful for checking first versions, but not current. should still make it a little more robust.
	{
		qcvm->builtins[99] = PF_checkextension;

		qcvm->qexlogic = true;
		qcvm->brokenbouncemissile = true;
		qcvm->rotatingbmodelmode = ROTATINGBMODEL_EXTERNAL_ANGLES;
		qcvm->brokeneffects = true;
	}
	if (!pr_checkextension.value && qcvm == &sv.qcvm)
	{
		Con_DPrintf("not enabling qc extensions\n");
		return;
	}

#define QCEXTFUNC(n,t) qcvm->extfuncs.n = PR_FindExtFunction(#n);
	QCEXTFUNCS_COMMON

	//replace standard builtins with new replacement extended ones and selectively populate references to module-specific entrypoints.
	if (qcvm == &cl.qcvm)
	{	//csqc
		csqc_hash_disconnected = false;
		for (i = 0; i < sizeof(extensionbuiltins) / sizeof(extensionbuiltins[0]); i++)
		{
			int num = (extensionbuiltins[i].documentednumber);
			if (num && extensionbuiltins[i].csqcfunc && qcvm->builtins[num] != PF_Fixme)
				qcvm->builtins[num] = extensionbuiltins[i].csqcfunc;
		}

		QCEXTFUNCS_GAME
		QCEXTFUNCS_CS
	}
	else if (qcvm == &sv.qcvm)
	{	//ssqc
		for (i = 0; i < sizeof(extensionbuiltins) / sizeof(extensionbuiltins[0]); i++)
		{
			int num = (extensionbuiltins[i].documentednumber);
			if (num && extensionbuiltins[i].ssqcfunc && qcvm->builtins[num] != PF_Fixme)
				qcvm->builtins[num] = extensionbuiltins[i].ssqcfunc;
		}

		QCEXTFUNCS_GAME
		QCEXTFUNCS_SV
	}
	else if (qcvm == &cls.menu_qcvm)
	{	//menuqc
		for (i = 0; i < sizeof(extensionbuiltins) / sizeof(extensionbuiltins[0]); i++)
		{
			int num = (extensionbuiltins[i].documentednumber_menuqc);
			if (num && extensionbuiltins[i].menufunc && qcvm->builtins[num] != PF_Fixme)
				qcvm->builtins[num] = extensionbuiltins[i].menufunc;
		}

		QCEXTFUNCS_MENU
	}
#undef QCEXTFUNC


#define QCEXTGLOBAL_FLOAT(n) qcvm->extglobals.n = PR_FindExtGlobal(ev_float, #n);
#define QCEXTGLOBAL_INT(n) qcvm->extglobals.n = PR_FindExtGlobal(ev_ext_integer, #n);
#define QCEXTGLOBAL_VECTOR(n) qcvm->extglobals.n = PR_FindExtGlobal(ev_vector, #n);
#define QCEXTGLOBAL_STRING(n) qcvm->extglobals.n = PR_FindExtGlobal(ev_string, #n);
	QCEXTGLOBALS_COMMON
	QCEXTGLOBALS_GAME
	if (!menuqc)
	{
		QCEXTGLOBALS_TRACE
		if (!qcvm->extglobals.trace_surfaceflagsi && !qcvm->extglobals.trace_surfaceflagsf)
		{
			qcvm->extglobals.trace_surfaceflagsi = PR_FindExtGlobal(ev_ext_integer, "trace_surfaceflags");
			qcvm->extglobals.trace_surfaceflagsf = PR_FindExtGlobal(ev_float, "trace_surfaceflags");
		}
		if (!qcvm->extglobals.trace_endcontentsi && !qcvm->extglobals.trace_endcontentsf)
		{
			qcvm->extglobals.trace_endcontentsi = PR_FindExtGlobal(ev_ext_integer, "trace_endcontents");
			qcvm->extglobals.trace_endcontentsf = PR_FindExtGlobal(ev_float, "trace_endcontents");
		}
		if (qcvm->extglobals.global_gravitydir &&
			VectorCompare(qcvm->extglobals.global_gravitydir, vec3_origin))
			qcvm->extglobals.global_gravitydir[2] = -1;
	}
	if (qcvm == &cl.qcvm)
	{
		QCEXTGLOBALS_CSQC
	}
	if (qcvm == &cl.qcvm || menuqc)
	{
		QCEXTGLOBALS_CLIENT_UI
	}
#undef QCEXTGLOBAL_FLOAT
#undef QCEXTGLOBAL_INT
#undef QCEXTGLOBAL_VECTOR
#undef QCEXTGLOBAL_STRING

//some need guarentees they exist (inputs get copied into globals and then back out)
#define QCEXTGLOBAL_FLOAT(n)	if (!qcvm->extglobals.n) qcvm->extglobals.n = &qcvm->fallback_##n;
#define QCEXTGLOBAL_VECTOR(n)	if (!qcvm->extglobals.n) qcvm->extglobals.n = &qcvm->fallback_##n[0];
#define QCEXTGLOBAL_INT			QCEXTGLOBAL_FLOAT
#define QCEXTGLOBAL_UINT64		QCEXTGLOBAL_FLOAT
	QCEXTGLOBALS_INPUTS
#undef QCEXTGLOBAL_FLOAT
#undef QCEXTGLOBAL_VECTOR
#undef QCEXTGLOBAL_INT
#undef QCEXTGLOBAL_UINT64

	//any #0 functions are remapped to their builtins here, so we don't have to tweak the VM in an obscure potentially-breaking way.
	for (i = 0; i < (unsigned int)qcvm->progs->numfunctions; i++)
	{
		if (qcvm->functions[i].first_statement == 0 && qcvm->functions[i].s_name && !qcvm->functions[i].parm_start && !qcvm->functions[i].locals)
		{
			const char *name = PR_GetString(qcvm->functions[i].s_name);
			for (j = 0; j < sizeof(extensionbuiltins)/sizeof(extensionbuiltins[0]); j++)
			{
				if (!strcmp(extensionbuiltins[j].name, name))
				{	//okay, map it
					qcvm->functions[i].first_statement = -(menuqc?extensionbuiltins[j].number_menuqc:extensionbuiltins[j].number);
					break;
				}
			}
			if (j == sizeof(extensionbuiltins)/sizeof(extensionbuiltins[0]))
			{
				Con_DPrintf("QC builtin %s is not known\n", name);
			}
		}
		else if (menuqc && qcvm->functions[i].first_statement < 0 && qcvm->functions[i].s_name)
		{	//explicitly numbered - rewrite the superseded menuqc slots by name.
			const char *name = PR_GetString(qcvm->functions[i].s_name);
			int binum = -qcvm->functions[i].first_statement;
			for (j = 0; j < countof(menuqc_legacybuiltins); j++)
			{
				if (menuqc_legacybuiltins[j].oldnum == binum && !strcmp(menuqc_legacybuiltins[j].name, name))
				{
					qcvm->functions[i].first_statement = -menuqc_legacybuiltins[j].newnum;
					Con_DPrintf("remapped legacy menuqc builtin %s from #%i to #%i\n", name, binum, menuqc_legacybuiltins[j].newnum);
					break;
				}
			}
		}
	}

	//autocvars
	for (i = 0; i < (unsigned int)qcvm->progs->numglobaldefs; i++)
	{
		const char *n = PR_GetString(qcvm->globaldefs[i].s_name);
		if (!strncmp(n, "autocvar_", 9))
		{
			// These client globals follow the virtual canvas, not the cvar registry.
			if ((qcvm == &cl.qcvm || menuqc) &&
				(!strcmp(n, "autocvar_vid_conwidth") || !strcmp(n, "autocvar_vid_conheight")))
				continue;
			//really crappy approach
			const char *def;
			cvar_t *var;
			switch(qcvm->globaldefs[i].type&~DEF_SAVEGLOBAL)
			{
			case ev_float:	def = va("%g", ((eval_t*)(qcvm->globals + qcvm->globaldefs[i].ofs))->_float);	break;	//just to be a bit prettier. autocvars should not depend on denormals etc.
			case ev_ext_double:	def = va("%g", ((eval_t*)(qcvm->globals + qcvm->globaldefs[i].ofs))->_double);	break;
			case ev_vector:	def = va("%g %g %g", ((eval_t*)(qcvm->globals + qcvm->globaldefs[i].ofs))->vector[0], ((eval_t*)(qcvm->globals + qcvm->globaldefs[i].ofs))->vector[1], ((eval_t*)(qcvm->globals + qcvm->globaldefs[i].ofs))->vector[2]);	break;
			default:	//go generic
				def = PR_UglyValueString (qcvm->globaldefs[i].type, (eval_t*)(qcvm->globals + qcvm->globaldefs[i].ofs));
				break;
			}
			var = Cvar_Create(n + 9, def);
			numautocvars++;
			if (!var)
				continue;	//name conflicts with a command?
			if (var->flags & CVAR_SECRET)
				continue;	// woods #remotecmd -- the global keeps the progs' own default
	
			if (!ED_ParseEpair ((void *)qcvm->globals, &pr_globaldefs[i], var->string, true))
				Con_Warning("EXT: Unable to configure %s\n", n);
			var->flags |= CVAR_AUTOCVAR;
		}
	}
	if (numautocvars)
		Con_DPrintf2("Found %i autocvars\n", numautocvars);
}

void PR_DumpPlatform_f(void)
{
	char	name[MAX_OSPATH];
	FILE *f;
	const char *outname = NULL;
	unsigned int i, j;
	enum
	{
		SS=QCEVM_SS,
		CS=QCEVM_CS,
		MN=QCEVM_MN,
	};
	unsigned int targs = 0;
	for (i = 1; i < (unsigned)Cmd_Argc(); )
	{
		const char *arg = Cmd_Argv(i++);
		if (!strncmp(arg, "-O", 2))
		{
			if (arg[2])
				outname = arg+2;
			else
				outname = Cmd_Argv(i++);
		}
		else if (!q_strcasecmp(arg, "-Tcs"))
			targs |= CS;
		else if (!q_strcasecmp(arg, "-Tss"))
			targs |= SS;
		else if (!q_strcasecmp(arg, "-Tmenu"))
			targs |= MN;
		else
		{
			Con_Printf("%s: Unknown argument\n", Cmd_Argv(0));
			return;
		}
	}
	if (!outname)
	{	//each target gets its own name, so one dump cannot clobber another's defs.
		if (targs == CS)
			outname = "qscsextensions";
		else if (targs == MN)
			outname = "qsmenuextensions";
		else
			outname = "qsextensions";
	}
	if (!targs)
		targs = SS|CS;

	if ((targs & MN) && (targs & (SS|CS)))
	{	//builtin numbers differ between menuqc and the other modules, so a single file cannot serve both.
		Con_Printf("%s: -Tmenu cannot be combined with -Tcs or -Tss\n", Cmd_Argv(0));
		return;
	}

	if (strstr(outname, ".."))
		return;
	if ((size_t)q_snprintf (name, sizeof(name), "src/%s", outname) >= sizeof(name))
		return;
	COM_AddExtension (name, ".qc", sizeof(name));

	f = COM_OpenGameWrite(name, false);
	if (!f)
	{
		Con_Printf("%s: Couldn't write %s\n", Cmd_Argv(0), name);
		return;
	}
	Con_Printf("%s: Writing %s\n", Cmd_Argv(0), name);

	fprintf(f,
		"/*\n"
		"Extensions file for "ENGINE_NAME_AND_VER"\n"
		"This file is auto-generated by %s %s.\n"
		"You will probably need to use FTEQCC to compile this.\n"
		"*/\n"
		,Cmd_Argv(0), Cmd_Args()?Cmd_Args():"with no args");

	if (targs & MN)
		fprintf(f,
			"\n\n//This file only supports menuqc, so including this file in some other situation is a user error\n"
			"#if defined(QUAKEWORLD) || defined(CSQC) || defined(SSQC)\n"
			"#error Mixed up module defs\n"
			"#endif\n"
			);
	else
		fprintf(f,
			"\n\n//This file only supports csqc/ssqc, so including this file in some other situation is a user error\n"
			"#if defined(QUAKEWORLD) || defined(MENU)\n"
			"#error Mixed up module defs\n"
			"#endif\n"
			);
	if (targs & CS)
	{
		fprintf(f,
			"#if !defined(CSQC) && !defined(SSQC) && !defined(MENU)\n"
				"#define CSQC\n"
				"#ifndef CSQC_SIMPLE\n"	//quakespasm's csqc implementation is simplified, and can do huds+menus, but that's about it.
					"#define CSQC_SIMPLE\n"
				"#endif\n"
			"#endif\n"
			);
	}
	else if (targs & SS)
	{
		fprintf(f,
			"#if !defined(CSQC) && !defined(SSQC) && !defined(MENU)\n"
				"#define SSQC\n"
			"#endif\n"
			);
	}
	else if (targs & MN)
	{
		fprintf(f,
			"#if !defined(CSQC) && !defined(SSQC) && !defined(MENU)\n"
				"#define MENU\n"
			"#endif\n"
			);
	}
	fprintf(f,
		"#ifndef QSSDEP\n"
			"#define QSSDEP __deprecated\n"
		"#endif\n"
	);

	fprintf(f, "\n\n//List of advertised extensions\n");
	for (i = 0; i < countof(qcextensions); i++)
		if (!qcextensions[i].vms || (qcextensions[i].vms & targs))
			fprintf(f, "//%s\n", qcextensions[i].name);

	fprintf(f, "\n\n//Explicitly flag this stuff as probably-not-referenced, meaning fteqcc will shut up about it and silently strip what it can.\n");
	fprintf(f, "#pragma noref 1\n");

	if (targs & (SS|CS))	//qss uses the same system defs for both ssqc and csqc, as a simplification.
	{	//I really hope that fteqcc's unused variable logic is up to scratch
		fprintf(f, "#if defined(CSQC_SIMPLE) || defined(SSQC)\n");
		fprintf(f, "entity		self,other,world;\n");
		fprintf(f, "float		time,frametime,force_retouch;\n");
		fprintf(f, "string		mapname;\n");
		fprintf(f, "float		deathmatch,coop,teamplay,serverflags,total_secrets,total_monsters,found_secrets,killed_monsters,parm1, parm2, parm3, parm4, parm5, parm6, parm7, parm8, parm9, parm10, parm11, parm12, parm13, parm14, parm15, parm16;\n");
		fprintf(f, "vector		v_forward, v_up, v_right;\n");
		fprintf(f, "float		trace_allsolid,trace_startsolid,trace_fraction;\n");
		fprintf(f, "vector		trace_endpos,trace_plane_normal;\n");
		fprintf(f, "float		trace_plane_dist;\n");
		fprintf(f, "entity		trace_ent;\n");
		fprintf(f, "float		trace_inopen,trace_inwater;\n");
		fprintf(f, "entity		msg_entity;\n");
		fprintf(f, "void() 		main,StartFrame,PlayerPreThink,PlayerPostThink,ClientKill,ClientConnect,PutClientInServer,ClientDisconnect,SetNewParms,SetChangeParms;\n");
		fprintf(f, "void		end_sys_globals;\n\n");
		fprintf(f, ".float		modelindex;\n");
		fprintf(f, ".vector		absmin, absmax;\n");
		fprintf(f, ".float		ltime,movetype,solid;\n");
		fprintf(f, ".vector		origin,oldorigin,velocity,angles,avelocity,punchangle;\n");
		fprintf(f, ".string		classname,model;\n");
		fprintf(f, ".float		frame,skin,effects;\n");
		fprintf(f, ".vector		mins, maxs,size;\n");
		fprintf(f, ".void()		touch,use,think,blocked;\n");
		fprintf(f, ".float		nextthink;\n");
		fprintf(f, ".entity		groundentity;\n");
		fprintf(f, ".float		health,frags,weapon;\n");
		fprintf(f, ".string		weaponmodel;\n");
		fprintf(f, ".float		weaponframe,currentammo,ammo_shells,ammo_nails,ammo_rockets,ammo_cells,items,takedamage;\n");
		fprintf(f, ".entity		chain;\n");
		fprintf(f, ".float		deadflag;\n");
		fprintf(f, ".vector		view_ofs;\n");
		fprintf(f, ".float		button0,button1,button2,impulse,fixangle;\n");
		fprintf(f, ".vector		v_angle;\n");
		fprintf(f, ".float		idealpitch;\n");
		fprintf(f, ".string		netname;\n");
		fprintf(f, ".entity 	enemy;\n");
		fprintf(f, ".float		flags,colormap,team,max_health,teleport_time,armortype,armorvalue,waterlevel,watertype,ideal_yaw,yaw_speed;\n");
		fprintf(f, ".entity		aiment,goalentity;\n");
		fprintf(f, ".float		spawnflags;\n");
		fprintf(f, ".string		target,targetname;\n");
		fprintf(f, ".float		dmg_take,dmg_save;\n");
		fprintf(f, ".entity		dmg_inflictor,owner;\n");
		fprintf(f, ".vector		movedir;\n");
		fprintf(f, ".string		message;\n");
		fprintf(f, ".float		sounds;\n");
		fprintf(f, ".string		noise, noise1, noise2, noise3;\n");
		fprintf(f, "void		end_sys_fields;\n");
		fprintf(f, "#endif\n");
	}
	if (targs & MN)
	{
		fprintf(f, "#if defined(MENU)\n");
		fprintf(f, "entity		self;\n");
		fprintf(f, "void		end_sys_globals;\n\n");
		fprintf(f, "void		end_sys_fields;\n");
		fprintf(f, "#endif\n");
	}

	fprintf(f, "\n\n//Custom types and optional FTEQCC accessors\n");
	fprintf(f, "#ifdef _ACCESSORS\n");
	fprintf(f, "accessor strbuf:float;\n");
	fprintf(f, "accessor searchhandle:float;\n");
	fprintf(f, "accessor hashtable:float;\n");
	fprintf(f, "accessor infostring:string;\n");
	fprintf(f, "accessor filestream:float;\n");
	fprintf(f, "#else\n");
	fprintf(f, "#define strbuf float\n");
	fprintf(f, "#define searchhandle float\n");
	fprintf(f, "#define hashtable float\n");
	fprintf(f, "#define infostring string\n");
	fprintf(f, "#define filestream float\n");
	fprintf(f, "#endif\n");


	fprintf(f, "\n\n//Common entry points\n");
#define QCEXTFUNC(n,t) fprintf(f, t " " #n "\n");
	QCEXTFUNCS_COMMON
	if (targs & (SS|CS))
	{
		QCEXTFUNCS_GAME
	}

	if (targs & SS)
	{
		fprintf(f, "\n\n//Serverside entry points\n");
		QCEXTFUNCS_SV
	}
	if (targs & CS)
	{
		fprintf(f, "\n\n//CSQC entry points\n");
		QCEXTFUNCS_CS
	}
	if (targs & MN)
	{
		fprintf(f, "\n\n//MenuQC entry points\n");
		QCEXTFUNCS_MENU
	}
#undef QCEXTFUNC

#define QCEXTGLOBAL_INT(n) fprintf(f, "int " #n ";\n");
#define QCEXTGLOBAL_FLOAT(n) fprintf(f, "float " #n ";\n");
#define QCEXTGLOBAL_VECTOR(n) fprintf(f, "vector " #n ";\n");
#define QCEXTGLOBAL_STRING(n) fprintf(f, "string " #n ";\n");
	QCEXTGLOBALS_COMMON
	if (targs & (CS|SS))
	{
		QCEXTGLOBALS_GAME
		QCEXTGLOBALS_TRACE
		fprintf(f, "float cycle_wrapped;\n");
		fprintf(f, "const int CONTENTBIT_NONE = 0i;\n");
		fprintf(f, "const int CONTENTBIT_SOLID = 0x%xi;\n", SV_FTEContents(CONTENTS_SOLID));
		fprintf(f, "const int CONTENTBIT_LAVA = 0x%xi;\n", SV_FTEContents(CONTENTS_LAVA));
		fprintf(f, "const int CONTENTBIT_SLIME = 0x%xi;\n", SV_FTEContents(CONTENTS_SLIME));
		fprintf(f, "const int CONTENTBIT_WATER = 0x%xi;\n", SV_FTEContents(CONTENTS_WATER));
		fprintf(f, "const int CONTENTBIT_FTELADDER = 0x%xi;\n", SV_FTEContents(CONTENTS_LADDER));
		fprintf(f, "const int CONTENTBIT_PLAYERCLIP = 0x%xi;\n", FTE_CONTENTS_PLAYERCLIP);
		fprintf(f, "const int CONTENTBIT_MONSTERCLIP = 0x%xi;\n", FTE_CONTENTS_MONSTERCLIP);
		fprintf(f, "const int CONTENTBIT_BODY = 0x%xi;\n", FTE_CONTENTS_BODY);
		fprintf(f, "const int CONTENTBIT_CORPSE = 0x%xi;\n", FTE_CONTENTS_CORPSE);
		fprintf(f, "const int CONTENTBIT_SKY = 0x%xi;\n", SV_FTEContents(CONTENTS_SKY));
		fprintf(f, "const int CONTENTBITS_POINTSOLID = CONTENTBIT_SOLID | CONTENTBIT_BODY | 2i;\n");
		fprintf(f, "const int CONTENTBITS_BOXSOLID = CONTENTBITS_POINTSOLID | CONTENTBIT_PLAYERCLIP;\n");
		fprintf(f, "const int CONTENTBITS_FLUID = CONTENTBIT_WATER | CONTENTBIT_SLIME | CONTENTBIT_LAVA | CONTENTBIT_SKY;\n");
	}
	if (targs & CS)
	{
		QCEXTGLOBALS_CSQC
	}
#undef QCEXTGLOBAL_INT
#undef QCEXTGLOBAL_FLOAT
#undef QCEXTGLOBAL_VECTOR
#undef QCEXTGLOBAL_STRING

	if (targs & (CS|MN))
	{
		fprintf(f, "float autocvar_vid_conwidth, autocvar_vid_conheight;\n");
		fprintf(f, "var vector drawfontscale = '1 1 0';\n");
		fprintf(f, "#define rawfontscale drawfontscale\n");
	}

	if (targs & (CS|SS))
		fprintf(f, "const float FL_MOVECHAIN_ANGLE = %i;\n", FL_MOVECHAIN_ANGLE);

	fprintf(f, "const float FALSE		= 0;\n");
	fprintf(f, "const float TRUE		= 1;\n");

	if (targs & CS)
	{
		fprintf(f, "const float MASK_ENGINE = %i;\n", MASK_ENGINE);
		fprintf(f, "const float MASK_VIEWMODEL = %i;\n", MASK_VIEWMODEL);

		fprintf(f, "const float GE_MAXENTS = %i;\n", GE_MAXENTS);
		fprintf(f, "const float GE_ACTIVE = %i;\n", GE_ACTIVE);
		fprintf(f, "const float GE_ORIGIN = %i;\n", GE_ORIGIN);
		fprintf(f, "const float GE_FORWARD = %i;\n", GE_FORWARD);
		fprintf(f, "const float GE_RIGHT = %i;\n", GE_RIGHT);
		fprintf(f, "const float GE_UP = %i;\n", GE_UP);
		fprintf(f, "const float GE_SCALE = %i;\n", GE_SCALE);
		fprintf(f, "const float GE_ORIGINANDVECTORS = %i;\n", GE_ORIGINANDVECTORS);
		fprintf(f, "const float GE_ALPHA = %i;\n", GE_ALPHA);
		fprintf(f, "const float GE_COLORMOD = %i;\n", GE_COLORMOD);
		fprintf(f, "const float GE_PANTSCOLOR = %i;\n", GE_PANTSCOLOR);
		fprintf(f, "const float GE_SHIRTCOLOR = %i;\n", GE_SHIRTCOLOR);
		fprintf(f, "const float GE_SKIN = %i;\n", GE_SKIN);
		fprintf(f, "const float GE_MINS = %i;\n", GE_MINS);
		fprintf(f, "const float GE_MAXS = %i;\n", GE_MAXS);
		fprintf(f, "const float GE_ABSMIN = %i;\n", GE_ABSMIN);
		fprintf(f, "const float GE_ABSMAX = %i;\n", GE_ABSMAX);
		fprintf(f, "const float GE_LIGHT = %i;\n", GE_LIGHT);
		fprintf(f, "const float GE_MODELINDEX = %i;\n", GE_MODELINDEX);
		fprintf(f, "const float GE_MODELINDEX2 = %i;\n", GE_MODELINDEX2);
		fprintf(f, "const float GE_EFFECTS = %i;\n", GE_EFFECTS);
		fprintf(f, "const float GE_FRAME = %i;\n", GE_FRAME);
		fprintf(f, "const float GE_ANGLES = %i;\n", GE_ANGLES);
		fprintf(f, "const float GE_FATNESS = %i;\n", GE_FATNESS);
		fprintf(f, "const float GE_DRAWFLAGS = %i;\n", GE_DRAWFLAGS);
		fprintf(f, "const float GE_ABSLIGHT = %i;\n", GE_ABSLIGHT);
		fprintf(f, "const float GE_GLOWMOD = %i;\n", GE_GLOWMOD);
		fprintf(f, "const float GE_GLOWSIZE = %i;\n", GE_GLOWSIZE);
		fprintf(f, "const float GE_GLOWCOLOUR = %i;\n", GE_GLOWCOLOUR);
		fprintf(f, "const float GE_RTSTYLE = %i;\n", GE_RTSTYLE);
		fprintf(f, "const float GE_RTPFLAGS = %i;\n", GE_RTPFLAGS);
		fprintf(f, "const float GE_RTCOLOUR = %i;\n", GE_RTCOLOUR);
		fprintf(f, "const float GE_RTRADIUS = %i;\n", GE_RTRADIUS);
		fprintf(f, "const float GE_TAGENTITY = %i;\n", GE_TAGENTITY);
		fprintf(f, "const float GE_TAGINDEX = %i;\n", GE_TAGINDEX);
		fprintf(f, "const float GE_GRAVITYDIR = %i;\n", GE_GRAVITYDIR);
		fprintf(f, "const float GE_TRAILEFFECTNUM = %i;\n", GE_TRAILEFFECTNUM);
	}
	if (targs & (CS|SS))
	{
		fprintf(f, "const float STAT_HEALTH = 0;		/* Player's health. */\n");
//		fprintf(f, "const float STAT_FRAGS = 1;			/* unused */\n");
		fprintf(f, "const float STAT_WEAPONMODELI = 2;	/* This is the modelindex of the current viewmodel (renamed from the original name 'STAT_WEAPON' due to confusions). */\n");
		fprintf(f, "const float STAT_AMMO = 3;			/* player.currentammo */\n");
		fprintf(f, "const float STAT_ARMOR = 4;\n");
		fprintf(f, "const float STAT_WEAPONFRAME = 5;\n");
		fprintf(f, "const float STAT_SHELLS = 6;\n");
		fprintf(f, "const float STAT_NAILS = 7;\n");
		fprintf(f, "const float STAT_ROCKETS = 8;\n");
		fprintf(f, "const float STAT_CELLS = 9;\n");
		fprintf(f, "const float STAT_ACTIVEWEAPON = 10;	/* player.weapon */\n");
		fprintf(f, "const float STAT_TOTALSECRETS = 11;\n");
		fprintf(f, "const float STAT_TOTALMONSTERS = 12;\n");
		fprintf(f, "const float STAT_FOUNDSECRETS = 13;\n");
		fprintf(f, "const float STAT_KILLEDMONSTERS = 14;\n");
		fprintf(f, "const float STAT_ITEMS = 15;		/* self.items | (self.items2<<23). In order to decode this stat properly, you need to use getstatbits(STAT_ITEMS,0,23) to read self.items, and getstatbits(STAT_ITEMS,23,11) to read self.items2 or getstatbits(STAT_ITEMS,28,4) to read the visible part of serverflags, whichever is applicable. */\n");
		fprintf(f, "const float STAT_VIEWHEIGHT = 16;	/* player.view_ofs_z */\n");
		fprintf(f, "const float STAT_TIME = 17;\n");
		fprintf(f, "const float STAT_MATCHSTARTTIME = 18;\n");
//		fprintf(f, "const float STAT_UNUSED = 19;\n");
		fprintf(f, "const float STAT_VIEW2 = 20;		/* This stat contains the number of the entity in the server's .view2 field. */\n");
		fprintf(f, "const float STAT_VIEWZOOM = 21;		/* Scales fov and sensitiity. Part of DP_VIEWZOOM. */\n");
//		fprintf(f, "const float STAT_UNUSED = 22;\n");
//		fprintf(f, "const float STAT_UNUSED = 23;\n");
//		fprintf(f, "const float STAT_UNUSED = 24;\n");
		fprintf(f, "const float STAT_IDEALPITCH = 25;\n");
		fprintf(f, "const float STAT_PUNCHANGLE_X = 26;\n");
		fprintf(f, "const float STAT_PUNCHANGLE_Y = 27;\n");
		fprintf(f, "const float STAT_PUNCHANGLE_Z = 28;\n");
//		fprintf(f, "const float STAT_PUNCHVECTOR_X = 29;\n");
//		fprintf(f, "const float STAT_PUNCHVECTOR_Y = 30;\n");
//		fprintf(f, "const float STAT_PUNCHVECTOR_Z = 31;\n");

		fprintf(f, "const float SOLID_BBOX = %i;\n", SOLID_BBOX);
		fprintf(f, "const float SOLID_BSP = %i;\n", SOLID_BSP);
		fprintf(f, "const float SOLID_NOT = %i;\n", SOLID_NOT);
		fprintf(f, "const float SOLID_SLIDEBOX = %i;\n", SOLID_SLIDEBOX);
		fprintf(f, "const float SOLID_TRIGGER = %i;\n", SOLID_TRIGGER);
		fprintf(f, "const float SOLID_BSPTRIGGER = %i; /*requires FTE_SOLID_BSPTRIGGER*/\n", SOLID_EXT_BSPTRIGGER);

		fprintf(f, "const float MOVETYPE_NONE = %i;\n", MOVETYPE_NONE);
		fprintf(f, "const float MOVETYPE_WALK = %i;\n", MOVETYPE_WALK);
		fprintf(f, "const float MOVETYPE_STEP = %i;\n", MOVETYPE_STEP);
		fprintf(f, "const float MOVETYPE_FLY = %i;\n", MOVETYPE_FLY);
		fprintf(f, "const float MOVETYPE_TOSS = %i;\n", MOVETYPE_TOSS);
		fprintf(f, "const float MOVETYPE_PUSH = %i;\n", MOVETYPE_PUSH);
		fprintf(f, "const float MOVETYPE_NOCLIP = %i;\n", MOVETYPE_NOCLIP);
		fprintf(f, "const float MOVETYPE_FLYMISSILE = %i;\n", MOVETYPE_FLYMISSILE);
		fprintf(f, "const float MOVETYPE_BOUNCE = %i;\n", MOVETYPE_BOUNCE);
		fprintf(f, "const float MOVETYPE_FOLLOW = %i;\n", MOVETYPE_EXT_FOLLOW);

		fprintf(f, "const float CONTENT_EMPTY = %i;\n", CONTENTS_EMPTY);
		fprintf(f, "const float CONTENT_SOLID = %i;\n", CONTENTS_SOLID);
		fprintf(f, "const float CONTENT_WATER = %i;\n", CONTENTS_WATER);
		fprintf(f, "const float CONTENT_SLIME = %i;\n", CONTENTS_SLIME);
		fprintf(f, "const float CONTENT_LAVA = %i;\n", CONTENTS_LAVA);
		fprintf(f, "const float CONTENT_SKY = %i;\n", CONTENTS_SKY);
		fprintf(f, "const float CONTENT_LADDER = %i;\n", CONTENTS_LADDER);

		fprintf(f, "__used var float physics_mode = 2;\n");

		fprintf(f, "const float TE_SPIKE = %i;\n", TE_SPIKE);
		fprintf(f, "const float TE_SUPERSPIKE = %i;\n", TE_SUPERSPIKE);
		fprintf(f, "const float TE_GUNSHOT = %i;\n", TE_GUNSHOT);
		fprintf(f, "const float TE_EXPLOSION = %i;\n", TE_EXPLOSION);
		fprintf(f, "const float TE_TAREXPLOSION = %i;\n", TE_TAREXPLOSION);
		fprintf(f, "const float TE_LIGHTNING1 = %i;\n", TE_LIGHTNING1);
		fprintf(f, "const float TE_LIGHTNING2 = %i;\n", TE_LIGHTNING2);
		fprintf(f, "const float TE_WIZSPIKE = %i;\n", TE_WIZSPIKE);
		fprintf(f, "const float TE_KNIGHTSPIKE = %i;\n", TE_KNIGHTSPIKE);
		fprintf(f, "const float TE_LIGHTNING3 = %i;\n", TE_LIGHTNING3);
		fprintf(f, "const float TE_LAVASPLASH = %i;\n", TE_LAVASPLASH);
		fprintf(f, "const float TE_TELEPORT = %i;\n", TE_TELEPORT);
		fprintf(f, "const float TE_EXPLOSION2 = %i;\n", TE_EXPLOSION2);
		fprintf(f, "const float TE_BEAM = %i;\n", TE_BEAM);


		fprintf(f, "const float MF_ROCKET			= %#x;\n", EF_ROCKET);
		fprintf(f, "const float MF_GRENADE			= %#x;\n", EF_GRENADE);
		fprintf(f, "const float MF_GIB				= %#x;\n", EF_GIB);
		fprintf(f, "const float MF_ROTATE			= %#x;\n", EF_ROTATE);
		fprintf(f, "const float MF_TRACER			= %#x;\n", EF_TRACER);
		fprintf(f, "const float MF_ZOMGIB			= %#x;\n", EF_ZOMGIB);
		fprintf(f, "const float MF_TRACER2			= %#x;\n", EF_TRACER2);
		fprintf(f, "const float MF_TRACER3			= %#x;\n", EF_TRACER3);


		fprintf(f, "const float EF_BRIGHTFIELD = %i;\n", EF_BRIGHTFIELD);
		fprintf(f, "const float EF_MUZZLEFLASH = %i;\n", EF_MUZZLEFLASH);
		fprintf(f, "const float EF_BRIGHTLIGHT = %i;\n", EF_BRIGHTLIGHT);
		fprintf(f, "const float EF_DIMLIGHT = %i;\n", EF_DIMLIGHT);
		fprintf(f, "const float EF_ADDITIVE = %i;\n", EF_ADDITIVE);
		fprintf(f, "const float EF_BLUE = %i;\n", EF_BLUE);
		fprintf(f, "const float EF_RED = %i;\n", EF_RED);
		fprintf(f, "const float EF_FULLBRIGHT = %i;\n", EF_FULLBRIGHT);
		fprintf(f, "const float EF_NOSHADOW = %i;\n", EF_NOSHADOW);
		fprintf(f, "const float EF_NOMODELFLAGS = %i;\n", EF_NOMODELFLAGS);

		fprintf(f, "const float FL_FLY = %i;\n", FL_FLY);
		fprintf(f, "const float FL_SWIM = %i;\n", FL_SWIM);
		fprintf(f, "const float FL_CLIENT = %i;\n", FL_CLIENT);
		fprintf(f, "const float FL_INWATER = %i;\n", FL_INWATER);
		fprintf(f, "const float FL_MONSTER = %i;\n", FL_MONSTER);
		fprintf(f, "const float FL_GODMODE = %i;\n", FL_GODMODE);
		fprintf(f, "const float FL_NOTARGET = %i;\n", FL_NOTARGET);
		fprintf(f, "const float FL_ITEM = %i;\n", FL_ITEM);
		fprintf(f, "const float FL_ONGROUND = %i;\n", FL_ONGROUND);
		fprintf(f, "const float FL_PARTIALGROUND = %i;\n", FL_PARTIALGROUND);
		fprintf(f, "const float FL_WATERJUMP = %i;\n", FL_WATERJUMP);
		fprintf(f, "const float FL_JUMPRELEASED = %i;\n", FL_JUMPRELEASED);

		fprintf(f, "const float ATTN_NONE = %i;\n", 0);
		fprintf(f, "const float ATTN_NORM = %i;\n", 1);
		fprintf(f, "const float ATTN_IDLE = %i;\n", 2);
		fprintf(f, "const float ATTN_STATIC = %i;\n", 3);

		fprintf(f, "const float CHAN_AUTO = %i;\n", 0);
		fprintf(f, "const float CHAN_WEAPON = %i;\n", 1);
		fprintf(f, "const float CHAN_VOICE = %i;\n", 2);
		fprintf(f, "const float CHAN_ITEM = %i;\n", 3);
		fprintf(f, "const float CHAN_BODY = %i;\n", 4);

		fprintf(f, "const float SPA_POSITION = %i;\n", SPA_POSITION);
		fprintf(f, "const float SPA_S_AXIS = %i;\n", SPA_S_AXIS);
		fprintf(f, "const float SPA_T_AXIS = %i;\n", SPA_T_AXIS);
		fprintf(f, "const float SPA_R_AXIS = %i;\n", SPA_R_AXIS);
		fprintf(f, "const float SPA_TEXCOORDS0 = %i;\n", SPA_TEXCOORDS0);
		fprintf(f, "const float SPA_LIGHTMAP0_TEXCOORDS = %i;\n", SPA_LIGHTMAP0_TEXCOORDS);
		fprintf(f, "const float SPA_LIGHTMAP0_COLOR = %i;\n", SPA_LIGHTMAP0_COLOR);
	}

	if (targs & (CS|MN))
	{
		fprintf(f, "const float IE_KEYDOWN		= %i;\n", CSIE_KEYDOWN);
		fprintf(f, "const float IE_KEYUP		= %i;\n", CSIE_KEYUP);
		fprintf(f, "const float IE_MOUSEDELTA	= %i;\n", CSIE_MOUSEDELTA);
		fprintf(f, "const float IE_MOUSEABS		= %i;\n", CSIE_MOUSEABS);
		fprintf(f, "const float IE_JOYAXIS		= %i;\n", CSIE_JOYAXIS);
		fprintf(f, "const float IE_FOCUS = %i;\n", CSIE_FOCUS);
		fprintf(f, "const float IE_PASTE = %i;\n", CSIE_PASTE);
		if (targs & CS)
		{
			fprintf(f, "const float IE_ACCELEROMETER = %i;\n", CSIE_ACCELEROMETER);
			fprintf(f, "const float IE_GYROSCOPE = %i;\n", CSIE_GYROSCOPE);
		}

		fprintf(f, "const float VF_MIN = %i;", VF_MIN);
		fprintf(f, "const float VF_MIN_X = %i;", VF_MIN_X);
		fprintf(f, "const float VF_MIN_Y = %i;", VF_MIN_Y);
		fprintf(f, "const float VF_SIZE = %i;", VF_SIZE);
		fprintf(f, "const float VF_SIZE_X = %i;", VF_SIZE_X);
		fprintf(f, "const float VF_SIZE_Y = %i;", VF_SIZE_Y);
		fprintf(f, "const float VF_VIEWPORT = %i;", VF_VIEWPORT);
		fprintf(f, "const float VF_FOV = %i;", VF_FOV);
		fprintf(f, "const float VF_FOV_X = %i;", VF_FOV_X);
		fprintf(f, "const float VF_FOV_Y = %i;", VF_FOV_Y);
		fprintf(f, "const float VF_ORIGIN = %i;", VF_ORIGIN);
		fprintf(f, "const float VF_ORIGIN_X = %i;", VF_ORIGIN_X);
		fprintf(f, "const float VF_ORIGIN_Y = %i;", VF_ORIGIN_Y);
		fprintf(f, "const float VF_ORIGIN_Z = %i;", VF_ORIGIN_Z);
		fprintf(f, "const float VF_ANGLES = %i;", VF_ANGLES);
		fprintf(f, "const float VF_ANGLES_X = %i;", VF_ANGLES_X);
		fprintf(f, "const float VF_ANGLES_Y = %i;", VF_ANGLES_Y);
		fprintf(f, "const float VF_ANGLES_Z = %i;", VF_ANGLES_Z);
		fprintf(f, "const float VF_DRAWWORLD = %i;", VF_DRAWWORLD);
		fprintf(f, "const float VF_DRAWENGINESBAR = %i;", VF_DRAWENGINESBAR);
		fprintf(f, "const float VF_DRAWCROSSHAIR = %i;", VF_DRAWCROSSHAIR);
		fprintf(f, "const float VF_MINDIST = %i;", VF_MINDIST);
		fprintf(f, "const float VF_MAXDIST = %i;", VF_MAXDIST);
		fprintf(f, "const float VF_CL_VIEWANGLES = %i;", VF_CL_VIEWANGLES);
		fprintf(f, "const float VF_CL_VIEWANGLES_X = %i;", VF_CL_VIEWANGLES_X);
		fprintf(f, "const float VF_CL_VIEWANGLES_Y = %i;", VF_CL_VIEWANGLES_Y);
		fprintf(f, "const float VF_CL_VIEWANGLES_Z = %i;", VF_CL_VIEWANGLES_Z);
		//the newline matters: these are emitted without one, so a trailing // comment
		//would swallow every constant after it on the same line.
		fprintf(f, "const float VF_ACTIVESEAT = %i; //stub - must only be set to 0\n", VF_ACTIVESEAT);
		fprintf(f, "const float VF_AFOV = %i;", VF_AFOV);
		fprintf(f, "const float VF_SCREENVSIZE = %i;", VF_SCREENVSIZE);
		fprintf(f, "const float VF_SCREENPSIZE = %i;", VF_SCREENPSIZE);
		fprintf(f, "const float VF_PERSPECTIVE = %i;", VF_PERSPECTIVE);
		fprintf(f, "const float VF_DP_CLEARSCREEN = %i;\n", VF_DP_CLEARSCREEN);
		fprintf(f, "#define VF_CLEARSCREEN VF_DP_CLEARSCREEN\n");
		fprintf(f, "const float VF_SCREENVOFFSET = %i; // read only\n", VF_SCREENVOFFSET);
		fprintf(f, "const float VF_PIXELPSCALE = %i; // read only\n", VF_PIXELPSCALE);
		fprintf(f, "const float VF_PROJECTIONOFFSET = %i;\n", VF_PROJECTIONOFFSET);
		if (targs & CS)
		{
		fprintf(f, "const float VF_VIEWENTITY = %i;\n", VF_VIEWENTITY);
		fprintf(f, "const float VF_STATSENTITY = %i; // read only\n", VF_STATSENTITY);
		fprintf(f, "const float VF_SKYROOM_CAMERA = %i;\n", VF_SKYROOM_CAMERA);
		fprintf(f, "const float VF_DP_MAINVIEW = %i;\n", VF_DP_MAINVIEW);
		fprintf(f, "#define VF_MAINVIEW VF_DP_MAINVIEW\n");
		}

		fprintf(f, "const float RESTYPE_MODEL = %i;", RESTYPE_MODEL);
		fprintf(f, "const float RESTYPE_SOUND = %i;", RESTYPE_SOUND);
		fprintf(f, "const float RESTYPE_PARTICLE = %i;", RESTYPE_PARTICLE);
		fprintf(f, "const float RESTYPE_PIC = %i;", RESTYPE_PIC);
		fprintf(f, "const float RESTYPE_SKIN = %i;", RESTYPE_SKIN);
		fprintf(f, "const float RESTYPE_TEXTURE = %i;", RESTYPE_TEXTURE);
		fprintf(f, "const float RESSTATE_UNSUPPORTED = %i;", RESSTATE_UNSUPPORTED);
		fprintf(f, "const float RESSTATE_NOTKNOWN = %i;", RESSTATE_NOTKNOWN);
		fprintf(f, "const float RESSTATE_NOTLOADED = %i;", RESSTATE_NOTLOADED);
		fprintf(f, "const float RESSTATE_LOADING = %i;", RESSTATE_LOADING);
		fprintf(f, "const float RESSTATE_FAILED = %i;", RESSTATE_FAILED);
		fprintf(f, "const float RESSTATE_LOADED = %i;", RESSTATE_LOADED);

		fprintf(f, "const float LFIELD_ORIGIN = %i;", QCLFIELD_ORIGIN);
		fprintf(f, "const float LFIELD_COLOUR = %i;", QCLFIELD_COLOUR);
		fprintf(f, "const float LFIELD_RADIUS = %i;", QCLFIELD_RADIUS);
		fprintf(f, "const float LFIELD_STYLE = %i;", QCLFIELD_STYLE);
		fprintf(f, "const float LFIELD_DIETIME = %i;", QCLFIELD_DIETIME);
		fprintf(f, "const float LFIELD_RGBDECAY = %i;", QCLFIELD_RGBDECAY);
		fprintf(f, "const float LFIELD_RADIUSDECAY = %i;", QCLFIELD_RADIUSDECAY);

		fprintf(f, "const float RF_VIEWMODEL = %i;", RF_VIEWMODEL);
		fprintf(f, "const float RF_EXTERNALMODEL = %i;", RF_EXTERNALMODEL);
		fprintf(f, "const float RF_DEPTHHACK = %i;", RF_DEPTHHACK);
		fprintf(f, "const float RF_ADDITIVE = %i;", RF_ADDITIVE);
		fprintf(f, "const float RF_USEAXIS = %i;", RF_USEAXIS);
		fprintf(f, "const float RF_NOSHADOW = %i;", RF_NOSHADOW);
		fprintf(f, "const float RF_WEIRDFRAMETIMES = %i;", RF_WEIRDFRAMETIMES);
		if (targs & CS)
			fprintf(f, "const float RF_FIRSTPERSON = %i;", RF_FIRSTPERSON);

		fprintf(f, "const float PRECACHE_PIC_FROMWAD = %i;", PICFLAG_WAD);
		fprintf(f, "const float PRECACHE_PIC_WRAP = %i;", PICFLAG_WRAP);
		fprintf(f, "const float PRECACHE_PIC_MIPMAP = %i;", PICFLAG_MIPMAP);
		fprintf(f, "const float PRECACHE_PIC_TEST = %i;", PICFLAG_BLOCK);

		fprintf(f, "const float SLIST_HOSTCACHEVIEWCOUNT = %i;", SLIST_HOSTCACHEVIEWCOUNT);
		fprintf(f, "const float SLIST_TEST_CONTAINS = %i;", SLIST_TEST_CONTAINS);
		fprintf(f, "const float SLIST_TEST_NOTCONTAIN = %i;", SLIST_TEST_NOTCONTAIN);
		fprintf(f, "const float SLIST_TEST_LESSEQUAL = %i;", SLIST_TEST_LESSEQUAL);
		fprintf(f, "const float SLIST_TEST_LESS = %i;", SLIST_TEST_LESS);
		fprintf(f, "const float SLIST_TEST_EQUAL = %i;", SLIST_TEST_EQUAL);
		fprintf(f, "const float SLIST_TEST_GREATER = %i;", SLIST_TEST_GREATER);
		fprintf(f, "const float SLIST_TEST_GREATEREQUAL = %i;", SLIST_TEST_GREATEREQUAL);
		fprintf(f, "const float SLIST_TEST_NOTEQUAL = %i;", SLIST_TEST_NOTEQUAL);
		fprintf(f, "const float SLIST_TEST_STARTSWITH = %i;", SLIST_TEST_STARTSWITH);
		fprintf(f, "const float SLIST_TEST_NOTSTARTSWITH = %i;", SLIST_TEST_NOTSTARTSWITH);
		fprintf(f, "const float SLIST_HOSTCACHETOTALCOUNT = %i;", SLIST_HOSTCACHETOTALCOUNT);
		fprintf(f, "const float SLIST_SORTFIELD = %i;", SLIST_SORTFIELD);
		fprintf(f, "const float SLIST_SORTDESCENDING = %i;", SLIST_SORTDESCENDING);

		fprintf(f, "const float GGDI_GAMEDIR = %i;", GGDI_GAMEDIR);
		//fprintf(f, "const float GGDI_DESCRIPTION = %i;", GGDI_DESCRIPTION);
		//fprintf(f, "const float GGDI_OVERRIDES = %i;", GGDI_OVERRIDES);
		fprintf(f, "const float GGDI_LOADCOMMAND = %i;", GGDI_LOADCOMMAND);
		//fprintf(f, "const float GGDI_ICON = %i;", GGDI_ICON);
		//fprintf(f, "const float GGDI_GAMEDIRLIST = %i;", GGDI_GAMEDIRLIST);
	}
	fprintf(f, "const float STAT_USER = 32;			/* Custom user stats start here (lower values are reserved for engine use). */\n");
	fprintf(f, "const float STAT_QSSM_WHEEL_WEAPONS = %i;	/* QSS-M opt-in EV_INTEGER clientstat for canonical weapon wheel ownership bits. */\n", STAT_QSSM_WHEEL_WEAPONS);
	fprintf(f, "const float STAT_QSSM_WHEEL_ACTIVE = %i;	/* QSS-M opt-in EV_INTEGER clientstat for the current weapon in canonical wheel bits. */\n", STAT_QSSM_WHEEL_ACTIVE);
	if (targs & SS)
	{
		fprintf(f, "const float VIEWPVS_WATER = %i;	/* QSSM_SV_VIEWPVSFLAGS: set in a client's .viewpvsflags to send it entities seen through water (observers). */\n", VIEWPVS_WATER);
		fprintf(f, "const float VIEWPVS_SLIME = %i;\n", VIEWPVS_SLIME);
		fprintf(f, "const float VIEWPVS_LAVA = %i;\n", VIEWPVS_LAVA);
		fprintf(f, "const float VIEWPVS_TELE = %i;\n", VIEWPVS_TELE);
		fprintf(f, "const float VIEWPVS_IGNOREPVS = %i;	/* send this client every entity regardless of visibility. */\n", VIEWPVS_IGNOREPVS);
	}
	//these can be used for both custom stats and for reflection
	if (targs & CS)
	{
		fprintf(f, "hashtable gamestate; // table 0, persists across maps on this connection\n");
		fprintf(f, "const float HASH_ADD = %i;\n", QC_HASH_ADD);
		fprintf(f, "const float HASH_REPLACE = %i;\n", QC_HASH_REPLACE);
	}
	fprintf(f, "const float EV_VOID = %i;\n", ev_void);
	fprintf(f, "const float EV_STRING = %i;\n", ev_string);
	fprintf(f, "const float EV_FLOAT = %i;\n", ev_float);
	fprintf(f, "const float EV_FLOAT_PUN = %i; //to work around DP's stat limitations.\n", ev_ext_integer);
	fprintf(f, "const float EV_VECTOR = %i;\n", ev_vector);
	fprintf(f, "const float EV_ENTITY = %i;\n", ev_entity);
	fprintf(f, "const float EV_FIELD = %i;\n", ev_field);
	fprintf(f, "const float EV_FUNCTION = %i;\n", ev_function);
	fprintf(f, "const float EV_POINTER = %i;\n", ev_pointer);
	fprintf(f, "const float EV_INTEGER = %i;\n", ev_ext_integer);

#define QCEXTFIELD(n,t) fprintf(f, "%s %s;\n", t, #n);
	//extra fields
	fprintf(f, "\n\n//Supported Extension fields\n");
	QCEXTFIELDS_ALL
	if (targs & (SS|CS)) {QCEXTFIELDS_GAME}
	if (targs & (CS|MN)) {QCEXTFIELDS_CL}
	if (targs & (CS)) {QCEXTFIELDS_CS}
	if (targs & (SS)) {QCEXTFIELDS_SS}
#undef QCEXTFIELD

	if (targs & SS)
	{
		fprintf(f, ".float style;\n");		//not used by the engine, but is used by tools etc.
		fprintf(f, ".float light_lev;\n");	//ditto.

		//extra constants
		fprintf(f, "\n\n//Supported Extension Constants\n");
		fprintf(f, "const float MOVE_LAGGED = "STRINGIFY(MOVE_LAGGED)";\n");
		fprintf(f, "const float MOVETYPE_FOLLOW	= "STRINGIFY(MOVETYPE_EXT_FOLLOW)";\n");
		fprintf(f, "const float SOLID_CORPSE	= "STRINGIFY(SOLID_EXT_CORPSE)";\n");

		fprintf(f, "const float CLIENTTYPE_DISCONNECT	= "STRINGIFY(0)";\n");
		fprintf(f, "const float CLIENTTYPE_REAL			= "STRINGIFY(1)";\n");
		fprintf(f, "const float CLIENTTYPE_BOT			= "STRINGIFY(2)";\n");
		fprintf(f, "const float CLIENTTYPE_NOTCLIENT	= "STRINGIFY(3)";\n");

		fprintf(f, "const float EF_NOSHADOW			= %#x;\n", EF_NOSHADOW);
		fprintf(f, "const float EF_NOMODELFLAGS		= %#x; /*the standard modelflags from the model are ignored*/\n", EF_NOMODELFLAGS);

		fprintf(f, "const float DAMAGE_AIM = %i;\n", DAMAGE_AIM);
		fprintf(f, "const float DAMAGE_NO = %i;\n", DAMAGE_NO);
		fprintf(f, "const float DAMAGE_YES = %i;\n", DAMAGE_YES);

		fprintf(f, "const float MSG_BROADCAST = %i;\n", MSG_BROADCAST);
		fprintf(f, "const float MSG_ONE = %i;\n", MSG_ONE);
		fprintf(f, "const float MSG_ALL = %i;\n", MSG_ALL);
		fprintf(f, "const float MSG_INIT = %i;\n", MSG_INIT);
		fprintf(f, "const float MSG_MULTICAST = %i;\n", MSG_EXT_MULTICAST);
		fprintf(f, "const float MSG_ENTITY = %i;\n", MSG_EXT_ENTITY);

		fprintf(f, "const float MSG_MULTICAST	= %i;\n", 4);
		fprintf(f, "const float MULTICAST_ALL	= %i;\n", MULTICAST_ALL_U);
	//	fprintf(f, "const float MULTICAST_PHS	= %i;\n", MULTICAST_PHS_U);
		fprintf(f, "const float MULTICAST_PVS	= %i;\n", MULTICAST_PVS_U);
		fprintf(f, "const float MULTICAST_ONE	= %i;\n", MULTICAST_ONE_U);
		fprintf(f, "const float MULTICAST_ALL_R	= %i;\n", MULTICAST_ALL_R);
	//	fprintf(f, "const float MULTICAST_PHS_R	= %i;\n", MULTICAST_PHS_R);
		fprintf(f, "const float MULTICAST_PVS_R	= %i;\n", MULTICAST_PVS_R);
		fprintf(f, "const float MULTICAST_ONE_R	= %i;\n", MULTICAST_ONE_R);
		fprintf(f, "const float MULTICAST_INIT	= %i;\n", MULTICAST_INIT);
	}

	fprintf(f, "const float FILE_READ		= "STRINGIFY(0)";\n");
	fprintf(f, "const float FILE_APPEND		= "STRINGIFY(1)";\n");
	fprintf(f, "const float FILE_WRITE		= "STRINGIFY(2)";\n");

	//this is annoying. builtins from pr_cmds.c are not known here.
	if (targs & (CS|SS))
	{
		const char *conflictprefix = "";//(targs&CS)?"":"//";
		fprintf(f, "\n\n//Vanilla Builtin list (reduced, so as to avoid conflicts)\n");
		fprintf(f, "void(vector) makevectors = #1;\n");
		fprintf(f, "void(entity,vector) setorigin = #2;\n");
		fprintf(f, "void(entity,string) setmodel = #3;\n");
		fprintf(f, "void(entity,vector,vector) setsize = #4;\n");
		fprintf(f, "float() random = #7;\n");
		fprintf(f, "%svoid(entity e, float chan, string samp, float vol, float atten, optional float speedpct, optional float flags, optional float timeofs) sound = #8;\n", conflictprefix);
		fprintf(f, "vector(vector) normalize = #9;\n");
		fprintf(f, "void(string e) error = #10;\n");
		fprintf(f, "void(string n) objerror = #11;\n");
		fprintf(f, "float(vector) vlen = #12;\n");
		fprintf(f, "float(vector fwd) vectoyaw = #13;\n");
		fprintf(f, "entity() spawn = #14;\n");
		fprintf(f, "void(entity e) remove = #15;\n");
		fprintf(f, "void(vector v1, vector v2, float flags, entity ent) traceline = #16;\n");
		if (targs&SS)
			fprintf(f, "entity() checkclient = #17;\n");
		fprintf(f, "entity(entity start, .string fld, string match) find = #18;\n");
		fprintf(f, "string(string s) precache_sound = #19;\n");
		fprintf(f, "string(string s) precache_model = #20;\n");
		if (targs&SS)
			fprintf(f, "%svoid(entity client, string s) stuffcmd = #21;\n", conflictprefix);
		fprintf(f, "%sentity(vector org, float rad, optional .entity chainfield) findradius = #22;\n", conflictprefix);
		if (targs&SS)
		{
			fprintf(f, "%svoid(string s, optional string s2, optional string s3, optional string s4, optional string s5, optional string s6, optional string s7, optional string s8) bprint = #23;\n", conflictprefix);
			fprintf(f, "%svoid(entity pl, string s, optional string s2, optional string s3, optional string s4, optional string s5, optional string s6, optional string s7) sprint = #24;\n", conflictprefix);
		}
		fprintf(f, "void(string,...) dprint = #25;\n");
		fprintf(f, "string(float) ftos = #26;\n");
		fprintf(f, "string(vector) vtos = #27;\n");
		fprintf(f, "%sfloat(float yaw, float dist, optional float settraceglobals) walkmove = #32;\n", conflictprefix);
		fprintf(f, "float() droptofloor = #34;\n");
		fprintf(f, "%svoid(float lightstyle, string stylestring, optional vector rgb) lightstyle = #35;\n", conflictprefix);
		fprintf(f, "float(float n) rint = #36;\n");
		fprintf(f, "float(float n) floor = #37;\n");
		fprintf(f, "float(float n) ceil = #38;\n");
		fprintf(f, "float(entity e) checkbottom = #40;\n");
		fprintf(f, "float(vector point) pointcontents = #41;\n");
		fprintf(f, "float(float n) fabs = #43;\n");
		if (targs&SS)
			fprintf(f, "vector(entity e, float speed) aim = #44;\n");
		fprintf(f, "float(string) cvar = #45;\n");
		fprintf(f, "void(string,...) localcmd = #46;\n");
		fprintf(f, "entity(entity) nextent = #47;\n");
		fprintf(f, "void(vector o, vector d, float color, float count) particle = #48;\n");
		fprintf(f, "void() changeyaw = #49;\n");
		fprintf(f, "%svector(vector fwd, optional vector up) vectoangles = #51;\n", conflictprefix);
		if (targs&SS)
		{
			fprintf(f, "void(float to, float val) WriteByte = #52;\n");
			fprintf(f, "void(float to, float val) WriteChar = #53;\n");
			fprintf(f, "void(float to, float val) WriteShort = #54;\n");
			fprintf(f, "void(float to, float val) WriteLong = #55;\n");
			fprintf(f, "void(float to, float val) WriteCoord = #56;\n");
			fprintf(f, "void(float to, float val) WriteAngle = #57;\n");
			fprintf(f, "void(float to, string val) WriteString = #58;\n");
			fprintf(f, "void(float to, entity val) WriteEntity = #59;\n");
		}
		fprintf(f, "void(float step) movetogoal = #67;\n");
		fprintf(f, "string(string s) precache_file = #68;\n");
		fprintf(f, "void(entity e) makestatic = #69;\n");
		if (targs&SS)
			fprintf(f, "void(string mapname, optional string newmapstartspot) changelevel = #70;\n");
		fprintf(f, "void(string var, string val) cvar_set = #72;\n");
		if (targs&SS)
			fprintf(f, "void(entity ent, string text, optional string text2, optional string text3, optional string text4, optional string text5, optional string text6, optional string text7) centerprint = #73;\n");
		fprintf(f, "void (vector pos, string samp, float vol, float atten) ambientsound = #74;\n");
		fprintf(f, "string(string str) precache_model2 = #75;\n");
		fprintf(f, "string(string str) precache_sound2 = #76;\n");
		fprintf(f, "string(string str) precache_file2 = #77;\n");
		if (targs&SS)
			fprintf(f, "void(entity player) setspawnparms = #78;\n");
	}
	if (targs & MN)
	{
		fprintf(f, "void(string e) error = #2;\n");
		fprintf(f, "void(string n) objerror = #3;\n");
		fprintf(f, "float(vector) vlen = #9;\n");
		fprintf(f, "float(vector fwd) vectoyaw = #10;\n");
		fprintf(f, "vector(vector fwd, optional vector up) vectoangles = #11;\n");
		fprintf(f, "float() random = #12;\n");
		fprintf(f, "void(string,...) localcmd = #13;\n");
		fprintf(f, "float(string) cvar = #14;\n");
		fprintf(f, "void(string var, string val) cvar_set = #15;\n");
		fprintf(f, "void(string,...) dprint = #16;\n");
		fprintf(f, "string(float) ftos = #17;\n");
		fprintf(f, "float(float n) fabs = #18;\n");
		fprintf(f, "string(vector) vtos = #19;\n");
		fprintf(f, "entity() spawn = #22;\n");
		fprintf(f, "void(entity e) remove = #23;\n");
		fprintf(f, "entity(entity start, .string fld, string match) find = #24;\n");
		fprintf(f, "string(string s) precache_file = #28;\n");
		fprintf(f, "string(string s) precache_sound = #29;\n");
		fprintf(f, "float(float n) rint = #34;\n");
		fprintf(f, "float(float n) floor = #35;\n");
		fprintf(f, "float(float n) ceil = #36;\n");
		fprintf(f, "entity(entity) nextent = #37;\n");
		fprintf(f, "float() clientstate = #62;\n");
	}

	for (j = 0; j < 2; j++)
	{
		if (j)
			fprintf(f, "\n\n//Builtin Stubs List (these are present for simpler compatibility, but not properly supported in QuakeSpasm at this time).\n/*\n");
		else
			fprintf(f, "\n\n//Builtin list\n");
		for (i = 0; i < sizeof(extensionbuiltins)/sizeof(extensionbuiltins[0]); i++)
		{
			if ((targs & CS) && extensionbuiltins[i].csqcfunc)
				;
			else if ((targs & SS) && extensionbuiltins[i].ssqcfunc)
				;
			else if ((targs & MN) && extensionbuiltins[i].menufunc)
				;
			else
				continue;

			if (j != PR_BuiltinStub(extensionbuiltins[i].desc, targs == SS))
				continue;
			if (extensionbuiltins[i].desc && !strncmp(extensionbuiltins[i].desc, "alias.", 6))
				continue;	//still bound at load, but authors should use the canonical name
			const char *typestr = extensionbuiltins[i].typestr;
			if ((targs & CS) && extensionbuiltins[i].csqcfunc == PF_cs_pmove)
				typestr = "void(optional entity ent)";
			fprintf(f, "%s %s = #%i;", typestr, extensionbuiltins[i].name, (targs & MN)?extensionbuiltins[i].documentednumber_menuqc:extensionbuiltins[i].documentednumber);
			if (extensionbuiltins[i].desc && !j)
			{
				const char *line = extensionbuiltins[i].desc;
				const char *term;
				fprintf(f, " /*");
				while(*line)
				{
					fprintf(f, "\n\t\t");
					term = line;
					while(*term && *term != '\n')
						term++;
					fwrite(line, 1, term - line, f);
					if (*term == '\n')
					{
						term++;
					}
					line = term;
				}
				fprintf(f, " */\n\n");
			}
			else
				fprintf(f, "\n");
		}
		if (j)
			fprintf(f, "*/\n");
	}

	if (targs & CS)
		fprintf(f, "\n#ifdef _ACCESSORS\naccessor hashtable : float\n{\n"
			"	inline get vector v[string key] = {return hash_get(this, key, '0 0 0', EV_VECTOR);};\n"
			"	inline set vector v[string key] = {hash_add(this, key, value, HASH_REPLACE|EV_VECTOR);};\n"
			"	inline get string s[string key] = {return hash_get(this, key, \"\", EV_STRING);};\n"
			"	inline set string s[string key] = {hash_add(this, key, value, HASH_REPLACE|EV_STRING);};\n"
			"	inline get float f[string key] = {return hash_get(this, key, 0.0, EV_FLOAT);};\n"
			"	inline set float f[string key] = {hash_add(this, key, value, HASH_REPLACE|EV_FLOAT);};\n"
			"	inline get __variant[string key] = {return hash_get(this, key, __NULL__);};\n"
			"	inline set __variant[string key] = {hash_add(this, key, value, HASH_REPLACE);};\n"
			"};\n#endif\n");

	if (targs & 2)
	{
		for (i = 0; i < MAX_KEYS; i++)
		{
			const char *k = Key_KeynumToString(i);
			if (!k[0] || !k[1] || k[0] == '<')
				continue;	//skip simple keynames that can be swapped with 'k', and <invalid> keys.
			fprintf(f, "const float K_%s = %i;\n", k, Key_NativeToQC(i));
		}
	}


	fprintf(f, "\n\n//Reset this back to normal.\n");
	fprintf(f, "#pragma noref 0\n");
	fclose(f);
}
