/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2010-2011 O. Sezer <sezero@users.sourceforge.net>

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

// snd_mem.c: sound caching

#include "quakedef.h"
#include "f_modified.h"
#include "snd_codec.h"

// Longest resampled sound: paintedtime (up to 0x40000000) plus this, and the
// 16-bit cache size in bytes, both have to fit an int
#define MAX_SFX_SAMPLES	0x08000000

/*
================
ResampleSfx_Outcount

How many samples inlength frames make at the output rate, or 0 if the sound
can't be used. The cache is sized by this count and ResampleSfx fills it.
================
*/
static int ResampleSfx_Outcount (const char *name, int inlength, int inrate)
{
	double	outcount;

	if (inrate <= 0)
	{
		Con_Printf ("%s has a bad sample rate (%i)\n", name, inrate);
		return 0;
	}

	outcount = inlength / ((double)inrate / shm->speed);
	if (outcount >= MAX_SFX_SAMPLES + 1.0)
	{
		Con_Printf ("%s is too long to load\n", name);
		return 0;
	}
	if (outcount < 1)
	{
		Con_Printf ("%s has zero samples\n", name);
		return 0;
	}

	return (int)outcount;
}

static int ResampleSfx_SafeOutcount (int outcount, int inlength, double stepscale)
{
	while (outcount > 0 && (int)((outcount - 1) * stepscale) >= inlength)
		outcount--;

	return outcount;
}

static int ResampleSfx_GetMonoSample (const byte *data, int inwidth, int srcsample)
{
	if (inwidth == 2)
		return LittleShort (((const short *)data)[srcsample]);

	//left-shifting a negative value is undefined; the multiply is the same result
	return ((int)((unsigned char)data[srcsample]) - 128) * 256;
}

static int ResampleSfx_GetStereoSample (const byte *data, int inwidth, int srcsample)
{
	srcsample <<= 1;

	if (inwidth == 2)
		return (LittleShort (((const short *)data)[srcsample]) +
			LittleShort (((const short *)data)[srcsample + 1])) / 2;

	return ((((int)((unsigned char)data[srcsample]) - 128) * 256) +
		(((int)((unsigned char)data[srcsample + 1]) - 128) * 256)) / 2;
}

/*
================
ResampleSfx
================
*/
static void ResampleSfx (sfx_t *sfx, int inrate, int inwidth, int outcount, const byte *data)
{
	int		safe_outcount;
	int		srcsample;
	int		inlength;
	double	stepscale;
	int		i;
	int		sample;
	sfxcache_t	*sc;

	sc = (sfxcache_t *) Cache_Check (&sfx->cache);
	if (!sc)
		return;

	inlength = sc->length;
	stepscale = (double)inrate / shm->speed;	// this is usually 0.5, 1, or 2

	/* resampling math can round the last output sample past the source buffer */
	safe_outcount = ResampleSfx_SafeOutcount(outcount, inlength, stepscale);
	sc->length = outcount;
	if (sc->loopstart != -1)
	{
		sc->loopstart = sc->loopstart / stepscale;
		if (sc->loopstart >= outcount)	// rounded onto the end, nothing left to loop
			sc->loopstart = -1;
	}

	sc->speed = shm->speed;
	if (loadas8bit.value)
		sc->width = 1;
	else
		sc->width = inwidth;
	if (sc->stereo == 1)
	{	//crappy approach to stereo - strip it out by merging left+right channels
		for (i = 0; i < safe_outcount; i++)
		{
			srcsample = (int)(i * stepscale);
			sample = ResampleSfx_GetStereoSample(data, inwidth, srcsample);
			if (sc->width == 2)
				((short *)sc->data)[i] = sample;
			else
				((signed char *)sc->data)[i] = sample >> 8;
		}
		if (safe_outcount < outcount)
		{
			sample = ResampleSfx_GetStereoSample(data, inwidth, inlength - 1);
			for (i = safe_outcount; i < outcount; i++)
			{
				if (sc->width == 2)
					((short *)sc->data)[i] = sample;
				else
					((signed char *)sc->data)[i] = sample >> 8;
			}
		}
		sc->stereo = 0;
	}
	else
	{
		// resample / decimate to the current source rate

		if (stepscale == 1 && inwidth == 1 && sc->width == 1)
		{
	// fast special case: 1x 8-bit
			signed char *dst = (signed char *)sc->data;
			for (i = 0; i < outcount; i++)
				dst[i] = (signed char)(data[i] ^ 0x80u);
		}
		else if (stepscale == 0.25 && inwidth == 1 && sc->width == 1 && outcount == inlength * 4)
		{
	// fast special case: exact 4x 8-bit upsample (e.g. 11025 Hz -> 44100 Hz)
			byte *dst = sc->data;
			for (i = 0; i < inlength; i++)
			{
				unsigned int w = (unsigned int)(data[i] ^ 0x80u) * 0x01010101u;
				memcpy (dst + (size_t)i * 4, &w, 4);
			}
		}
		else if (stepscale == 0.5 && inwidth == 1 && sc->width == 1 && outcount == inlength * 2)
		{
	// fast special case: exact 2x 8-bit upsample (e.g. 22050 Hz -> 44100 Hz)
			byte *dst = sc->data;
			for (i = 0; i < inlength; i++)
			{
				unsigned short w = (unsigned short)((unsigned int)(data[i] ^ 0x80u) * 0x0101u);
				memcpy (dst + (size_t)i * 2, &w, 2);
			}
		}
		else if (stepscale == 1 && inwidth == 2 && sc->width == 2)
		{
	// fast special case: 1x 16-bit
			const short *src = (const short *)data;
			short *dst = (short *)sc->data;
			if (!host_bigendian)
				memcpy (dst, src, (size_t)outcount * sizeof(short));
			else
			{
				for (i = 0; i < outcount; i++)
					dst[i] = LittleShort (src[i]);
			}
		}
		else if (inwidth == 1 && sc->width == 1)
		{
			signed char *dst = (signed char *)sc->data;
			for (i = 0; i < safe_outcount; i++)
				dst[i] = (signed char)(data[(int)(i * stepscale)] ^ 0x80u);
			if (safe_outcount < outcount)
			{
				signed char tail = (signed char)(data[inlength - 1] ^ 0x80u);
				memset (dst + safe_outcount, (unsigned char)tail, (size_t)(outcount - safe_outcount));
			}
		}
		else
		{
	// general case
			for (i = 0; i < safe_outcount; i++)
			{
				srcsample = (int)(i * stepscale);
				sample = ResampleSfx_GetMonoSample(data, inwidth, srcsample);
				if (sc->width == 2)
					((short *)sc->data)[i] = sample;
				else
					((signed char *)sc->data)[i] = sample >> 8;
			}
			if (safe_outcount < outcount)
			{
				sample = ResampleSfx_GetMonoSample(data, inwidth, inlength - 1);
				for (i = safe_outcount; i < outcount; i++)
				{
					if (sc->width == 2)
						((short *)sc->data)[i] = sample;
					else
						((signed char *)sc->data)[i] = sample >> 8;
				}
			}
		}
	}
}

//=============================================================================

/*
==============
S_LoadSound
==============
*/
sfxcache_t *S_LoadSound (sfx_t *s)
{
	char	namebuffer[256];
	char	fmod_name[256];
	byte	*data;
	wavinfo_t	info;
	int		len;
	qofs_t	sound_filelen;
	sfxcache_t	*sc;

// see if still in memory, resampled for the current output rate
	sc = (sfxcache_t *) Cache_Check (&s->cache);
	if (sc && (!shm || sc->speed == shm->speed))
		return sc;
	if (sc)
		Cache_Free (&s->cache);
	s->source = NULL;
	if (!shm || shm->speed <= 0)
		return NULL;	// no output rate to resample to

//	Con_Printf ("S_LoadSound: %x\n", (int)stackbuf);

// load it in
	q_strlcpy(namebuffer, "sound/", sizeof(namebuffer));
	q_strlcat(namebuffer, s->name, sizeof(namebuffer));

	if (strcmp("wav", COM_FileGetExtension(s->name)))
	{	//if its an ogg (or even an mp3) then decode it now. our mixer doesn't support streaming anything but music.
		//FIXME: I hate depending on extensions for this sort of thing. Its not a very quakey thing to do.
		snd_stream_t *stream = S_CodecOpenStreamExt(namebuffer, false);
		if (!stream)
			stream = S_CodecOpenStreamExt(s->name, false);
		if (stream)
		{
			snd_info_t	streaminfo;
			int decodedsize = 1024*1024*16;
			void *decoded = malloc(decodedsize);
			int res;

			if (!decoded)
			{
				S_CodecCloseStream(stream);
				return NULL;
			}

			res = S_CodecReadStream(stream, decodedsize, decoded);
			streaminfo = stream->info;
			S_CodecCloseStream(stream);

			if (res <= 0)
			{
				free(decoded);
				return NULL;
			}

			if ((streaminfo.width != 1 && streaminfo.width != 2) ||
				(streaminfo.channels != 1 && streaminfo.channels != 2))
			{
				Con_Printf("%s is not 8 or 16 bit mono or stereo\n", s->name);
				free(decoded);
				return NULL;
			}

			res /= streaminfo.width * streaminfo.channels;

			len = ResampleSfx_Outcount (s->name, res, streaminfo.rate);
			if (!len)
			{
				free(decoded);
				return NULL;
			}

			sc = (sfxcache_t *) Cache_Alloc ( &s->cache, len * streaminfo.width + sizeof(sfxcache_t), s->name, NULL);
			if (!sc)
			{
				free(decoded);
				return NULL;
			}

			sc->length = res;
			sc->loopstart = -1;
			sc->speed = streaminfo.rate;
			sc->width = streaminfo.width;
			sc->stereo = streaminfo.channels-1;

			ResampleSfx (s, sc->speed, sc->width, len, decoded);
			free(decoded);
			return sc;
		}
	}

//	Con_Printf ("loading %s\n",namebuffer);

	sound_filelen = 0;
	data = COM_LoadMallocFile(namebuffer, NULL);
	if (data)
	{
		sound_filelen = com_filesize;
		if (file_from_pak)
			s->source = com_last_searchpath;	// lets S_FindName reuse it on later maps
	}
	if (!data)
	{
		data = COM_LoadMallocFile(s->name, NULL);
		if (data)
			sound_filelen = com_filesize;
	}

	if (!data)
	{
		if (cl.suppress_precache_miss_warnings)
			cl.suppressed_sound_precache_warnings++;
		else
			Con_Printf ("Couldn't load %s\n", namebuffer);
		return NULL;
	}

	if (!q_strncasecmp(s->name, "sound/", 6))
		q_strlcpy(fmod_name, s->name, sizeof(fmod_name));
	else
		q_strlcpy(fmod_name, namebuffer, sizeof(fmod_name));
	FMod_CheckModel (fmod_name, data, (sound_filelen > 0) ? (size_t)sound_filelen : 0);

	info = GetWavinfo (s->name, data, sound_filelen);
	if (info.channels != 1 && info.channels != 2)
	{
		Con_Printf ("%s is not a usable mono or stereo WAV\n",s->name);
		free (data);
		return NULL;
	}

	if (info.width != 1 && info.width != 2)
	{
		Con_Printf("%s is not 8 or 16 bit\n", s->name);
		free (data);
		return NULL;
	}

	len = ResampleSfx_Outcount (s->name, info.samples, info.rate);
	if (!len)
	{
		free (data);
		return NULL;
	}

	sc = (sfxcache_t *) Cache_Alloc ( &s->cache, len * info.width + sizeof(sfxcache_t), s->name, NULL);
	if (!sc)
	{
		free (data);
		return NULL;
	}

	sc->length = info.samples;
	sc->loopstart = info.loopstart;
	sc->speed = info.rate;
	sc->width = info.width;
	sc->stereo = info.channels-1;

	ResampleSfx (s, sc->speed, sc->width, len, data + info.dataofs);

	free (data);
	return sc;
}



/*
===============================================================================

WAV loading

===============================================================================
*/

#define WAV_FORMAT_EXTENSIBLE 0xfffe

static byte	*data_p;
static byte	*iff_end;
static byte	*last_chunk;
static byte	*iff_data;
static int	iff_chunk_len;

static short GetLittleShort (void)
{
	short val = 0;
	val = *data_p;
	val = val + (*(data_p+1)<<8);
	data_p += 2;
	return val;
}

static int GetLittleLong (void)
{
	unsigned int val = (unsigned int)data_p[0] |
		((unsigned int)data_p[1] << 8) |
		((unsigned int)data_p[2] << 16) |
		((unsigned int)data_p[3] << 24);
	data_p += 4;
	return (int)val;
}

static void FindNextChunk (const char *name)
{
	while (1)
	{
	// Need at least 8 bytes for a chunk
		if (last_chunk + 8 >= iff_end)
		{
			data_p = NULL;
			return;
		}

		data_p = last_chunk + 4;
		iff_chunk_len = GetLittleLong();
		if (iff_chunk_len < 0 || iff_chunk_len > iff_end - data_p)
		{
			data_p = NULL;
			Con_DPrintf2("bad \"%s\" chunk length (%d)\n", name, iff_chunk_len);
			return;
		}
		last_chunk = data_p + ((iff_chunk_len + 1) & ~1);
		data_p -= 8;
		if (!strncmp((char *)data_p, name, 4))
			return;
	}
}

static void FindChunk (const char *name)
{
	last_chunk = iff_data;
	FindNextChunk (name);
}

#if 0
static void DumpChunks (void)
{
	char	str[5];

	str[4] = 0;
	data_p = iff_data;
	do
	{
		memcpy (str, data_p, 4);
		data_p += 4;
		iff_chunk_len = GetLittleLong();
		Con_Printf ("0x%x : %s (%d)\n", (int)(data_p - 4), str, iff_chunk_len);
		data_p += (iff_chunk_len + 1) & ~1;
	} while (data_p < iff_end);
}
#endif

/*
============
GetWavinfo
============
*/
wavinfo_t GetWavinfo (const char *name, byte *wav, qofs_t wavlength)
{
	// KSDATAFORMAT_SUBTYPE_PCM as stored in a RIFF fmt chunk.
	static const byte pcm_subformat[] = {
		0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
		0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71
	};
	const byte *fmt;
	wavinfo_t	info;
	int	i;
	int	format;
	int	samples;

	memset (&info, 0, sizeof(info));

	if (!wav)
		return info;

	iff_data = wav;
	iff_end = wav + wavlength;

// find "RIFF" chunk
	FindChunk("RIFF");
	if (!data_p || iff_chunk_len < 4 || strncmp((char *)data_p + 8, "WAVE", 4))
	{
		Con_Printf("%s missing RIFF/WAVE chunks\n", name);
		return info;
	}

// get "fmt " chunk
	iff_data = data_p + 12;
#if 0
	DumpChunks ();
#endif

	FindChunk("fmt ");
	if (!data_p || iff_chunk_len < 16)
	{
		Con_Printf("%s has a missing or incomplete fmt chunk\n", name);
		return info;
	}
	data_p += 8;
	fmt = data_p;
	format = (unsigned short)GetLittleShort();
	if (format == WAV_FORMAT_EXTENSIBLE && iff_chunk_len >= 40)
	{
		int extension_size = fmt[16] | (fmt[17] << 8);
		if (extension_size >= 22 && extension_size <= iff_chunk_len - 18 &&
			!memcmp(fmt + 24, pcm_subformat, sizeof(pcm_subformat)))
			format = WAV_FORMAT_PCM;
	}
	if (format != WAV_FORMAT_PCM)
	{
		Con_Printf("%s is not Microsoft PCM format\n", name);
		return info;
	}

	info.channels = GetLittleShort();
	info.rate = GetLittleLong();
	data_p += 4 + 2;
	i = GetLittleShort();
	if (i != 8 && i != 16)
		return info;
	info.width = i / 8;
	if (info.channels != 1 && info.channels != 2)
		return info;

// get cue chunk
	info.loopstart = -1;
	FindChunk("cue ");
	if (data_p && iff_chunk_len >= 28)	// cue count + first cue point
	{
		data_p += 32;
		i = GetLittleLong();
		if (i >= 0)
			info.loopstart = i;
	//	Con_Printf("loopstart=%d\n", sfx->loopstart);
	}

	// if the next chunk is a LIST chunk, look for a cue length marker
	if (info.loopstart >= 0)
	{
		FindNextChunk ("LIST");
		if (data_p)
		{
			if (iff_chunk_len >= 32)
			{
				if (!strncmp((char *)data_p + 28, "mark", 4))
				{	// this is not a proper parse, but it works with cooledit...
					data_p += 24;
					i = GetLittleLong();	// samples in loop
					if (i > 0 && i <= INT_MAX - info.loopstart)
						info.samples = info.loopstart + i;
			//		Con_Printf("looped length: %i\n", i);
				}
			}
		}
	}

// find data chunk
	FindChunk("data");
	if (!data_p)
	{
		Con_Printf("%s is missing data chunk\n", name);
		memset (&info, 0, sizeof(info));	// a loop mark may have set a length already
		return info;
	}

	data_p += 4;
	samples = GetLittleLong() / info.width / info.channels;	// frames, like the loop marks

	if (info.samples)
	{
		if (samples < info.samples)
		{	// cut to what the file holds (libretro tyrquake cb8e54f)
			Con_Warning ("%s has a bad loop length\n", name);
			info.samples = samples;
		}
	}
	else
		info.samples = samples;

	if (info.loopstart >= info.samples)
	{
		Con_Warning ("%s has loop start >= end\n", name);
		info.loopstart = -1;
		info.samples = samples;
	}

	info.dataofs = data_p - wav;

	return info;
}
