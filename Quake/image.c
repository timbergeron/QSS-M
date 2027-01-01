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
//image.c -- image loading

#include "quakedef.h"

#ifdef USE_ZLIB
#include <zlib.h>
/* Compression is supplied below; omit LodePNG's duplicate implementation. */
#define LODEPNG_NO_COMPILE_ZLIB
#endif

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#define LODEPNG_NO_COMPILE_DECODER
#define LODEPNG_NO_COMPILE_CPP
#define LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
#include "lodepng.h"
#include "lodepng.c"

static char loadfilename[MAX_OSPATH]; //file scope so that error messages can use it

extern cvar_t gl_load24bit_skins; // woods #loadskins

typedef struct stdio_buffer_s {
	fshandle_t *f;
	unsigned char buffer[1024];
	int size;
	int pos;
} stdio_buffer_t;

static stdio_buffer_t *Buf_Alloc(fshandle_t *f)
{
	stdio_buffer_t *buf = (stdio_buffer_t *) calloc(1, sizeof(stdio_buffer_t));

	if (!buf)
		Sys_Error ("Buf_Alloc: out of memory");

	buf->f = f;
	return buf;
}

static void Buf_Free(stdio_buffer_t *buf)
{
	free(buf);
}

static inline int Buf_GetC(stdio_buffer_t *buf)
{
	if (buf->pos >= buf->size)
	{
		buf->size = (int)FS_fread(buf->buffer, 1, sizeof(buf->buffer), buf->f);
		buf->pos = 0;
		
		if (buf->size == 0)
			return EOF;
	}

	return buf->buffer[buf->pos++];
}

static qboolean File_ReadByte(fshandle_t *f, byte *out)
{
	int c = FS_fgetc(f);

	if (c == EOF)
		return false;

	*out = (byte)c;
	return true;
}

static qboolean File_ReadLittleShort(fshandle_t *f, unsigned short *out)
{
	byte b1, b2;

	if (!File_ReadByte(f, &b1) || !File_ReadByte(f, &b2))
		return false;

	*out = (unsigned short)(b1 + b2 * 256);
	return true;
}

static qboolean Buf_ReadByte(stdio_buffer_t *buf, byte *out)
{
	int c = Buf_GetC(buf);

	if (c == EOF)
		return false;

	*out = (byte)c;
	return true;
}

/*small function to read files with stb_image - single-file image loader library.
** downloaded from: https://raw.githubusercontent.com/nothings/stb/master/stb_image.h
** only use jpeg+png formats, because tbh there's not much need for the others.
** */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_FAILURE_STRINGS	// no shared error state; the prefetch decodes off-thread
#define STBI_ONLY_JPEG
#ifdef LODEPNG_NO_COMPILE_DECODER
	#define STBI_ONLY_PNG
#endif
#include "stb_image.h"
static int Image_STBIRead(void *context, char *buffer, int bytes)
{
	return (int)FS_fread(buffer, 1, bytes, context);
}

static void Image_STBISkip(void *context, int bytes)
{
	FS_fseek(context, bytes, SEEK_CUR);
}

static int Image_STBIEof(void *context)
{
	return FS_feof(context);
}

static byte *Image_LoadSTBI(fshandle_t *f, int *width, int *height, qboolean *malloced)
{
	int bytesPerPixel;
	static const stbi_io_callbacks callbacks = { Image_STBIRead, Image_STBISkip, Image_STBIEof };
	byte *heap = stbi_load_from_callbacks(&callbacks, f, width, height, &bytesPerPixel, 4);
	FS_fclose(f);
	if (heap)
	{
		if (*width <= 0 || *height <= 0 || (size_t)*width > (size_t)INT_MAX / (size_t)*height / 4)
		{
			free(heap);
			return NULL;
		}

		// Keep the decoder's allocation instead of copying it into the hunk.
		// Large replacement textures otherwise push the low hunk through the
		// alias-model cache and can evict models that were just precached.
		*malloced = true;
	}
	return heap;
}

byte *Image_LoadPNG(fshandle_t *f, int *width, int *height, qboolean *malloced)
{
#ifdef LODEPNG_NO_COMPILE_DECODER
	return Image_LoadSTBI (f, width, height, malloced);
#else
	unsigned w, h;
	unsigned char *out = NULL, *in;
	size_t insize = com_filesize;

	in = malloc(com_filesize);
	if (!in)
	{
		FS_fclose(f);
		return NULL;
	}
	if (com_filesize == FS_fread(in, 1, com_filesize, f))
	{
		*malloced = true;
		lodepng_decode32(&out, &w, &h, in, insize);
	}
	free(in);
	FS_fclose(f);
	return out;
#endif
}

/*
============
Image_LoadWebP -- tb

Lossy and lossless WebP through simplewebp, for hub levelshots.  The decoder
leaves the output allocation to us, and a corrupt header can claim up to
16383x16383, so the dimensions are capped before anything is allocated.
============
*/
#define SIMPLEWEBP_IMPLEMENTATION
#include "simplewebp.h"

#define WEBP_MAX_FILE_BYTES	(16 * 1024 * 1024)
#define WEBP_MAX_DIMENSION	4096

static byte *Image_LoadWebP (fshandle_t *f, int *width, int *height, qboolean *malloced)
{
	simplewebp	*webp = NULL;
	byte		*raw, *out = NULL;
	size_t		w, h;

	if (com_filesize <= 0 || com_filesize > WEBP_MAX_FILE_BYTES)
	{
		FS_fclose(f);
		return NULL;
	}
	raw = (byte *) malloc (com_filesize);
	if (!raw || FS_fread(raw, 1, com_filesize, f) != (size_t)com_filesize)
	{
		free (raw);
		FS_fclose(f);
		return NULL;
	}
	FS_fclose(f);

	if (simplewebp_load_from_memory (raw, com_filesize, NULL, &webp) == SIMPLEWEBP_NO_ERROR)
	{
		simplewebp_get_dimensions (webp, &w, &h);
		if (w > 0 && h > 0 && w <= WEBP_MAX_DIMENSION && h <= WEBP_MAX_DIMENSION)
		{
			out = (byte *) malloc (w * h * 4);
			if (out && simplewebp_decode (webp, out, NULL) != SIMPLEWEBP_NO_ERROR)
			{
				free (out);
				out = NULL;
			}
		}
		else
			Con_DPrintf ("%s: webp %ux%u exceeds %d\n", loadfilename,
				(unsigned) w, (unsigned) h, WEBP_MAX_DIMENSION);
		simplewebp_unload (webp);
	}
	free (raw);

	if (!out)
		return NULL;
	*width = (int) w;
	*height = (int) h;
	*malloced = true;
	return out;
}



/*spike -- start of dds loader
note that support for loading compressed mipchains is elsewhere. not all those listed here will work.
formats are dependant upon the user's hardware.
mip chains must be complete (no single-level images)
non-2d images are not supported.
dx10 dds files ARE supported (but probably won't be generated by your tools...), but bc7 is there if you want it (and the user's gpu drivers support it).
*/
typedef struct {
	unsigned int dwSize;
	unsigned int dwFlags;
	unsigned int dwFourCC;

	unsigned int bitcount;
	unsigned int redmask;
	unsigned int greenmask;
	unsigned int bluemask;
	unsigned int alphamask;
} ddspixelformat_t;

typedef struct {
	unsigned int magic;
	unsigned int dwSize;
	unsigned int dwFlags;
	unsigned int dwHeight;
	unsigned int dwWidth;
	unsigned int dwPitchOrLinearSize;
	unsigned int dwDepth;
	unsigned int dwMipMapCount;
	unsigned int dwReserved1[11];
	ddspixelformat_t ddpfPixelFormat;
	unsigned int ddsCaps[4];
	unsigned int dwReserved2;
} ddsheader_t;
typedef struct {
	unsigned int dxgiformat;
	unsigned int resourcetype; //0=unknown, 1=buffer, 2=1d, 3=2d, 4=3d
	unsigned int miscflag;	//singular... yeah. 4=cubemap.
	unsigned int arraysize;
	unsigned int miscflags2;
} dds10header_t;

static byte *Image_LoadDDS(fshandle_t *f, int *width, int *height, enum srcformat *fmt)
{
	const char *fname = loadfilename;	//parameters as globals is a shitty practise, but I'm too lazy to fix up the other loaders too.
	int nummips;
	int mipnum;
	int mark;
	size_t datasize;
	byte *ret;
	enum srcformat encoding = SRC_EXTERNAL;

	ddsheader_t fmtheader;
	dds10header_t fmt10header;

	if (FS_fread(&fmtheader, 1, sizeof(fmtheader), f) != sizeof(fmtheader)) // woods
		goto fail;

	if (fmtheader.magic != (('D'<<0)|('D'<<8)|('S'<<16)|(' '<<24)))
		goto fail;

	fmtheader.dwSize += sizeof(fmtheader.magic);
	if (fmtheader.dwSize != sizeof(fmtheader))
		goto fail;	//corrupt/different version
	memset(&fmt10header, 0, sizeof(fmt10header));

	fmt10header.arraysize = (fmtheader.ddsCaps[1] & 0x200)?6:1; //cubemaps need 6 faces...

	if (fmtheader.dwMipMapCount > INT_MAX)
		goto fail;
	nummips = (int)fmtheader.dwMipMapCount;
	if (nummips < 1)
		nummips = 1;

	if (!(fmtheader.ddpfPixelFormat.dwFlags & 4))
	{
#define IsPacked(bits,r,g,b,a)	fmtheader.ddpfPixelFormat.bitcount==bits&&fmtheader.ddpfPixelFormat.redmask==r&&fmtheader.ddpfPixelFormat.greenmask==g&&fmtheader.ddpfPixelFormat.bluemask==b&&fmtheader.ddpfPixelFormat.alphamask==a
		if (IsPacked(24, 0xff0000, 0x00ff00, 0x0000ff, 0))
			encoding = TexMgr_FormatForName("BGR8");
		else if (IsPacked(24, 0x000000, 0x00ff00, 0xff0000, 0))
			encoding = TexMgr_FormatForName("RGB8");
		else if (IsPacked(32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0xff000000))
			encoding = TexMgr_FormatForName("BGRA8");
		else if (IsPacked(32, 0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000))
			encoding = TexMgr_FormatForName("RGBA8");
		else if (IsPacked(32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0))
			encoding = TexMgr_FormatForName("BGRX8");
		else if (IsPacked(32, 0x000000ff, 0x0000ff00, 0x00ff0000, 0))
			encoding = TexMgr_FormatForName("RGBX8");
		else if (IsPacked(32, 0x000003ff, 0x000ffc00, 0x3ff00000, 0xc0000000))
			encoding = TexMgr_FormatForName("A2BGR10");
		else if (IsPacked(16, 0xf800, 0x07e0, 0x001f, 0))
			encoding = TexMgr_FormatForName("RGB565");
		else if (IsPacked(16, 0xf800, 0x07c0, 0x003e, 0x0001))
			encoding = TexMgr_FormatForName("RGBA5551");
		else if (IsPacked(16, 0x7c00, 0x03e0, 0x001f, 0x8000))
			encoding = TexMgr_FormatForName("ARGB1555");
		else if (IsPacked(16, 0xf000, 0x0f00, 0x00f0, 0x000f))
			encoding = TexMgr_FormatForName("RGBA4444");
		else if (IsPacked(16, 0x0f00, 0x00f0, 0x000f, 0xf000))
			encoding = TexMgr_FormatForName("ARGB4444");
		else if (IsPacked( 8, 0x000000ff, 0x00000000, 0x00000000, 0x00000000))
			encoding = (fmtheader.ddpfPixelFormat.dwFlags&0x20000)?TexMgr_FormatForName("L8"):TexMgr_FormatForName("R8");
		else if (IsPacked(16, 0x000000ff, 0x00000000, 0x00000000, 0x0000ff00))
			encoding = TexMgr_FormatForName("L8A8");
		if (encoding == SRC_EXTERNAL)	//used as an error code
		{
			Con_Printf("Unsupported non-fourcc dds in %s\n", fname);
			Con_Printf(" bits: %u\n", fmtheader.ddpfPixelFormat.bitcount);
			Con_Printf("  red: %08x\n", fmtheader.ddpfPixelFormat.redmask);
			Con_Printf("green: %08x\n", fmtheader.ddpfPixelFormat.greenmask);
			Con_Printf(" blue: %08x\n", fmtheader.ddpfPixelFormat.bluemask);
			Con_Printf("alpha: %08x\n", fmtheader.ddpfPixelFormat.alphamask);
			Con_Printf(" used: %08x\n", fmtheader.ddpfPixelFormat.redmask^fmtheader.ddpfPixelFormat.greenmask^fmtheader.ddpfPixelFormat.bluemask^fmtheader.ddpfPixelFormat.alphamask);
			goto fail;
		}
#undef IsPacked
	}
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('D'<<0)|('X'<<8)|('T'<<16)|('1'<<24)))
		encoding = TexMgr_FormatForName("BC1_RGBA");	//alpha or not? Assume yes, and let the drivers decide.
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('D'<<0)|('X'<<8)|('T'<<16)|('2'<<24)))	//dx3 with premultiplied alpha
	{
//		if (!(tex->flags & IF_PREMULTIPLYALPHA))
//			return false;
		encoding = TexMgr_FormatForName("BC2_RGBA");
	}
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('D'<<0)|('X'<<8)|('T'<<16)|('3'<<24)))
	{
//		if (tex->flags & IF_PREMULTIPLYALPHA)
//			return false;
		encoding = TexMgr_FormatForName("BC2_RGBA");
	}
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('D'<<0)|('X'<<8)|('T'<<16)|('4'<<24)))	//dx5 with premultiplied alpha
	{
//		if (!(tex->flags & IF_PREMULTIPLYALPHA))
//			return false;
		encoding = TexMgr_FormatForName("BC3_RGBA");
	}
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('D'<<0)|('X'<<8)|('T'<<16)|('5'<<24)))
	{
//		if (tex->flags & IF_PREMULTIPLYALPHA)
//			return false;
		encoding = TexMgr_FormatForName("BC3_RGBA");
	}
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('A'<<0)|('T'<<8)|('I'<<16)|('1'<<24))
		||   *(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('B'<<0)|('C'<<8)|('4'<<16)|('U'<<24)))
		encoding = TexMgr_FormatForName("BC4_R");
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('A'<<0)|('T'<<8)|('I'<<16)|('2'<<24))
		||   *(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('B'<<0)|('C'<<8)|('5'<<16)|('U'<<24)))
		encoding = TexMgr_FormatForName("BC5_RG");
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('B'<<0)|('C'<<8)|('4'<<16)|('S'<<24)))
		encoding = TexMgr_FormatForName("BC4_R_SNORM");
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('B'<<0)|('C'<<8)|('5'<<16)|('S'<<24)))
		encoding = TexMgr_FormatForName("BC5_RG_SNORM");
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('E'<<0)|('T'<<8)|('C'<<16)|('2'<<24)))
		encoding = TexMgr_FormatForName("ETC2_RGB");
	else if (*(int*)&fmtheader.ddpfPixelFormat.dwFourCC == (('D'<<0)|('X'<<8)|('1'<<16)|('0'<<24)))
	{
		//this has some weird extra header with dxgi format types.
		if (FS_fread(&fmt10header, 1, sizeof(fmt10header), f) != sizeof(fmt10header)) // woods
			goto fail;
		switch(fmt10header.dxgiformat)
		{
//		case 0x0/*DXGI_FORMAT_UNKNOWN*/:				encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x1/*DXGI_FORMAT_R32G32B32A32_TYPELESS*/:	encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x2/*DXGI_FORMAT_R32G32B32A32_FLOAT*/:		encoding = TexMgr_FormatForName("RGBA32F");			break;
//		case 0x3/*DXGI_FORMAT_R32G32B32A32_UINT*/:		encoding = TexMgr_FormatForName("RGBA32_UINT");		break;
//		case 0x4/*DXGI_FORMAT_R32G32B32A32_SINT*/:		encoding = TexMgr_FormatForName("RGBA32_SINT");		break;
//		case 0x5/*DXGI_FORMAT_R32G32B32_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x6/*DXGI_FORMAT_R32G32B32_FLOAT*/:		encoding = TexMgr_FormatForName("RGB32F");			break;
//		case 0x7/*DXGI_FORMAT_R32G32B32_UINT*/:			encoding = TexMgr_FormatForName("RGB32_UINT");		break;
//		case 0x8/*DXGI_FORMAT_R32G32B32_SINT*/:			encoding = TexMgr_FormatForName("RGB32_SINT");		break;
//		case 0x9/*DXGI_FORMAT_R16G16B16A16_TYPELESS*/:	encoding = TexMgr_FormatForName("INVALID");			break;
		case 0xa/*DXGI_FORMAT_R16G16B16A16_FLOAT*/:		encoding = TexMgr_FormatForName("RGBA16F");			break;
		case 0xb/*DXGI_FORMAT_R16G16B16A16_UNORM*/:		encoding = TexMgr_FormatForName("RGBA16");			break;
//		case 0xc/*DXGI_FORMAT_R16G16B16A16_UINT*/:		encoding = TexMgr_FormatForName("RGBA16_UINT");		break;
//		case 0xd/*DXGI_FORMAT_R16G16B16A16_SNORM*/:		encoding = TexMgr_FormatForName("RGBA16_SNORM");	break;
//		case 0xe/*DXGI_FORMAT_R16G16B16A16_SINT*/:		encoding = TexMgr_FormatForName("RGBA16_SINT");		break;
//		case 0xf/*DXGI_FORMAT_R32G32_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x10/*DXGI_FORMAT_R32G32_FLOAT*/:			encoding = TexMgr_FormatForName("RG32F");			break;
//		case 0x11/*DXGI_FORMAT_R32G32_UINT*/:			encoding = TexMgr_FormatForName("RG32_UINT");		break;
//		case 0x12/*DXGI_FORMAT_R32G32_SINT*/:			encoding = TexMgr_FormatForName("RG32_SINT");		break;
//		case 0x13/*DXGI_FORMAT_R32G8X24_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x14/*DXGI_FORMAT_D32_FLOAT_S8X24_UINT*/:	encoding = TexMgr_FormatForName("DEPTH32_8");		break;
//		case 0x15/*DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS*/:encoding = TexMgr_FormatForName("INVALID");		break;
//		case 0x16/*DXGI_FORMAT_X32_TYPELESS_G8X24_UINT*/:encoding = TexMgr_FormatForName("INVALID");		break;
//		case 0x17/*DXGI_FORMAT_R10G10B10A2_TYPELESS*/:	encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x18/*DXGI_FORMAT_R10G10B10A2_UNORM*/:		encoding = TexMgr_FormatForName("A2BGR10");			break;
//		case 0x19/*DXGI_FORMAT_R10G10B10A2_UINT*/:		encoding = TexMgr_FormatForName("A2BGR10_UINT");	break;
		case 0x1a/*DXGI_FORMAT_R11G11B10_FLOAT*/:		encoding = TexMgr_FormatForName("B10G11R11F");		break;
//		case 0x1b/*DXGI_FORMAT_R8G8B8A8_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x1c/*DXGI_FORMAT_R8G8B8A8_UNORM*/:		encoding = TexMgr_FormatForName("RGBA8");			break;
		case 0x1d/*DXGI_FORMAT_R8G8B8A8_UNORM_SRGB*/:	encoding = TexMgr_FormatForName("RGBA8_SRGB");		break;
//		case 0x1e/*DXGI_FORMAT_R8G8B8A8_UINT*/:			encoding = TexMgr_FormatForName("RGBA8_UINT");		break;
//		case 0x1f/*DXGI_FORMAT_R8G8B8A8_SNORM*/:		encoding = TexMgr_FormatForName("RGBA8_SNORM");		break;
//		case 0x20/*DXGI_FORMAT_R8G8B8A8_SINT*/:			encoding = TexMgr_FormatForName("RGBA8_SINT");		break;
//		case 0x21/*DXGI_FORMAT_R16G16_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x22/*DXGI_FORMAT_R16G16_FLOAT*/:			encoding = TexMgr_FormatForName("RG16F");			break;
//		case 0x23/*DXGI_FORMAT_R16G16_UNORM*/:			encoding = TexMgr_FormatForName("RG16");			break;
//		case 0x24/*DXGI_FORMAT_R16G16_UINT*/:			encoding = TexMgr_FormatForName("RG16_UINT");		break;
//		case 0x25/*DXGI_FORMAT_R16G16_SNORM*/:			encoding = TexMgr_FormatForName("RG16_SNORM");		break;
//		case 0x26/*DXGI_FORMAT_R16G16_SINT*/:			encoding = TexMgr_FormatForName("RG16_SINT");		break;
//		case 0x27/*DXGI_FORMAT_R32_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x28/*DXGI_FORMAT_D32_FLOAT*/:				encoding = TexMgr_FormatForName("DEPTH32");			break;
		case 0x29/*DXGI_FORMAT_R32_FLOAT*/:				encoding = TexMgr_FormatForName("R32F");			break;
//		case 0x2a/*DXGI_FORMAT_R32_UINT*/:				encoding = TexMgr_FormatForName("R32_UINT");		break;
//		case 0x2b/*DXGI_FORMAT_R32_SINT*/:				encoding = TexMgr_FormatForName("R32_SINT");		break;
//		case 0x2c/*DXGI_FORMAT_R24G8_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x2d/*DXGI_FORMAT_D24_UNORM_S8_UINT*/:		encoding = TexMgr_FormatForName("DEPTH24_8");		break;
//		case 0x2e/*DXGI_FORMAT_R24_UNORM_X8_TYPELESS*/:	encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x2f/*DXGI_FORMAT_X24_TYPELESS_G8_UINT*/:	encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x30/*DXGI_FORMAT_R8G8_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x31/*DXGI_FORMAT_R8G8_UNORM*/:			encoding = TexMgr_FormatForName("RG8");				break;
//		case 0x32/*DXGI_FORMAT_R8G8_UINT*/:				encoding = TexMgr_FormatForName("RG8_UINT");		break;
		case 0x33/*DXGI_FORMAT_R8G8_SNORM*/:			encoding = TexMgr_FormatForName("RG8_SNORM");		break;
//		case 0x34/*DXGI_FORMAT_R8G8_SINT*/:				encoding = TexMgr_FormatForName("RG8_SINT");		break;
//		case 0x35/*DXGI_FORMAT_R16_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x36/*DXGI_FORMAT_R16_FLOAT*/:				encoding = TexMgr_FormatForName("R16F");			break;
		case 0x37/*DXGI_FORMAT_D16_UNORM*/:				encoding = TexMgr_FormatForName("DEPTH16");			break;
		case 0x38/*DXGI_FORMAT_R16_UNORM*/:				encoding = TexMgr_FormatForName("R16");				break;
//		case 0x39/*DXGI_FORMAT_R16_UINT*/:				encoding = TexMgr_FormatForName("R16_UINT");		break;
//		case 0x3a/*DXGI_FORMAT_R16_SNORM*/:				encoding = TexMgr_FormatForName("R16_SNORM");		break;
//		case 0x3b/*DXGI_FORMAT_R16_SINT*/:				encoding = TexMgr_FormatForName("R16_SINT");		break;
//		case 0x3c/*DXGI_FORMAT_R8_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x3d/*DXGI_FORMAT_R8_UNORM*/:				encoding = TexMgr_FormatForName("R8");				break;
//		case 0x3e/*DXGI_FORMAT_R8_UINT*/:				encoding = TexMgr_FormatForName("R8_UINT");			break;
		case 0x3f/*DXGI_FORMAT_R8_SNORM*/:				encoding = TexMgr_FormatForName("R8_SNORM");		break;
//		case 0x40/*DXGI_FORMAT_R8_SINT*/:				encoding = TexMgr_FormatForName("R8_SINT");			break;
		case 0x41/*DXGI_FORMAT_A8_UNORM*/:				encoding = TexMgr_FormatForName("A8");				break;
//		case 0x42/*DXGI_FORMAT_R1_UNORM*/:				encoding = TexMgr_FormatForName("R1");				break;
		case 0x43/*DXGI_FORMAT_R9G9B9E5_SHAREDEXP*/:	encoding = TexMgr_FormatForName("E5BGR9");			break;
//		case 0x44/*DXGI_FORMAT_R8G8_B8G8_UNORM*/:		encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x45/*DXGI_FORMAT_G8R8_G8B8_UNORM*/:		encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x46/*DXGI_FORMAT_BC1_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x47/*DXGI_FORMAT_BC1_UNORM*/:				encoding = TexMgr_FormatForName("BC1_RGBA");		break;
		case 0x48/*DXGI_FORMAT_BC1_UNORM_SRGB*/:		encoding = TexMgr_FormatForName("BC1_RGBA_SRGB");	break;
//		case 0x49/*DXGI_FORMAT_BC2_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x4a/*DXGI_FORMAT_BC2_UNORM*/:				encoding = TexMgr_FormatForName("BC2_RGBA");		break;
		case 0x4b/*DXGI_FORMAT_BC2_UNORM_SRGB*/:		encoding = TexMgr_FormatForName("BC2_RGBA_SRGB");	break;
//		case 0x4c/*DXGI_FORMAT_BC3_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x4d/*DXGI_FORMAT_BC3_UNORM*/:				encoding = TexMgr_FormatForName("BC3_RGBA");		break;
		case 0x4e/*DXGI_FORMAT_BC3_UNORM_SRGB*/:		encoding = TexMgr_FormatForName("BC3_RGBA_SRGB");	break;
//		case 0x4f/*DXGI_FORMAT_BC4_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x50/*DXGI_FORMAT_BC4_UNORM*/:				encoding = TexMgr_FormatForName("BC4_R");			break;
		case 0x51/*DXGI_FORMAT_BC4_SNORM*/:				encoding = TexMgr_FormatForName("BC4_R_SNORM");		break;
//		case 0x52/*DXGI_FORMAT_BC5_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x53/*DXGI_FORMAT_BC5_UNORM*/:				encoding = TexMgr_FormatForName("BC5_RG");			break;
		case 0x54/*DXGI_FORMAT_BC5_SNORM*/:				encoding = TexMgr_FormatForName("BC5_RG_SNORM");	break;
		case 0x55/*DXGI_FORMAT_B5G6R5_UNORM*/:			encoding = TexMgr_FormatForName("RGB565");			break;
		case 0x56/*DXGI_FORMAT_B5G5R5A1_UNORM*/:		encoding = TexMgr_FormatForName("ARGB1555");		break;
		case 0x57/*DXGI_FORMAT_B8G8R8A8_UNORM*/:		encoding = TexMgr_FormatForName("BGRA8");			break;
		case 0x58/*DXGI_FORMAT_B8G8R8X8_UNORM*/:		encoding = TexMgr_FormatForName("BGRX8");			break;
//		case 0x59/*DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM*/:encoding = TexMgr_FormatForName("INVALID");		break;
//		case 0x5a/*DXGI_FORMAT_B8G8R8A8_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x5b/*DXGI_FORMAT_B8G8R8A8_UNORM_SRGB*/:	encoding = TexMgr_FormatForName("BGRA8_SRGB");		break;
//		case 0x5c/*DXGI_FORMAT_B8G8R8X8_TYPELESS*/:		encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x5d/*DXGI_FORMAT_B8G8R8X8_UNORM_SRGB*/:	encoding = TexMgr_FormatForName("BGRX8_SRGB");		break;
//		case 0x5e/*DXGI_FORMAT_BC6H_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x5f/*DXGI_FORMAT_BC6H_UF16*/:				encoding = TexMgr_FormatForName("BC6_RGB_UFLOAT");	break;
		case 0x60/*DXGI_FORMAT_BC6H_SF16*/:				encoding = TexMgr_FormatForName("BC6_RGB_SFLOAT");	break;
//		case 0x61/*DXGI_FORMAT_BC7_TYPELESS*/:			encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x62/*DXGI_FORMAT_BC7_UNORM*/:				encoding = TexMgr_FormatForName("BC7_RGBA");		break;
		case 0x63/*DXGI_FORMAT_BC7_UNORM_SRGB*/:		encoding = TexMgr_FormatForName("BC7_RGBA_SRGB");	break;
//		case 0x64/*DXGI_FORMAT_AYUV*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x65/*DXGI_FORMAT_Y410*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x66/*DXGI_FORMAT_Y416*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x67/*DXGI_FORMAT_NV12*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x68/*DXGI_FORMAT_P010*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x69/*DXGI_FORMAT_P016*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x6a/*DXGI_FORMAT_420_OPAQUE*/:			encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x6b/*DXGI_FORMAT_YUY2*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x6c/*DXGI_FORMAT_Y210*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x6d/*DXGI_FORMAT_Y216*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x6e/*DXGI_FORMAT_NV11*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x6f/*DXGI_FORMAT_AI44*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x70/*DXGI_FORMAT_IA44*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x71/*DXGI_FORMAT_P8*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x72/*DXGI_FORMAT_A8P8*/:					encoding = TexMgr_FormatForName("INVALID");			break;
		case 0x73/*DXGI_FORMAT_B4G4R4A4_UNORM*/:		encoding = TexMgr_FormatForName("ARGB4444");		break;
//		case 0x82/*DXGI_FORMAT_P208*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x83/*DXGI_FORMAT_V208*/:					encoding = TexMgr_FormatForName("INVALID");			break;
//		case 0x84/*DXGI_FORMAT_V408*/:					encoding = TexMgr_FormatForName("INVALID");			break;
		case 134:	encoding = TexMgr_FormatForName("ASTC_4X4");		break;
		case 135:	encoding = TexMgr_FormatForName("ASTC_4X4_SRGB");	break;
		case 138:	encoding = TexMgr_FormatForName("ASTC_5X4");		break;
		case 139:	encoding = TexMgr_FormatForName("ASTC_5X4_SRGB");	break;
		case 142:	encoding = TexMgr_FormatForName("ASTC_5X5");		break;
		case 143:	encoding = TexMgr_FormatForName("ASTC_5X5_SRGB");	break;
		case 146:	encoding = TexMgr_FormatForName("ASTC_6X5");		break;
		case 147:	encoding = TexMgr_FormatForName("ASTC_6X5_SRGB");	break;
		case 150:	encoding = TexMgr_FormatForName("ASTC_6X6");		break;
		case 151:	encoding = TexMgr_FormatForName("ASTC_6X6_SRGB");	break;
		case 154:	encoding = TexMgr_FormatForName("ASTC_8X5");		break;
		case 155:	encoding = TexMgr_FormatForName("ASTC_8X5_SRGB");	break;
		case 158:	encoding = TexMgr_FormatForName("ASTC_8X6");		break;
		case 159:	encoding = TexMgr_FormatForName("ASTC_8X6_SRGB");	break;
		case 162:	encoding = TexMgr_FormatForName("ASTC_8X8");		break;
		case 163:	encoding = TexMgr_FormatForName("ASTC_8X8_SRGB");	break;
		case 166:	encoding = TexMgr_FormatForName("ASTC_10X5");		break;
		case 167:	encoding = TexMgr_FormatForName("ASTC_10X5_SRGB");	break;
		case 170:	encoding = TexMgr_FormatForName("ASTC_10X6");		break;
		case 171:	encoding = TexMgr_FormatForName("ASTC_10X6_SRGB");	break;
		case 174:	encoding = TexMgr_FormatForName("ASTC_10X8");		break;
		case 175:	encoding = TexMgr_FormatForName("ASTC_10X8_SRGB");	break;
		case 178:	encoding = TexMgr_FormatForName("ASTC_10X10");		break;
		case 179:	encoding = TexMgr_FormatForName("ASTC_10X10_SRGB");	break;
		case 182:	encoding = TexMgr_FormatForName("ASTC_12X10");		break;
		case 183:	encoding = TexMgr_FormatForName("ASTC_12X10_SRGB");	break;
		case 186:	encoding = TexMgr_FormatForName("ASTC_12X12");		break;
		case 187:	encoding = TexMgr_FormatForName("ASTC_12X12_SRGB");	break;

		default:
			Con_Printf("Unsupported dds10 dxgi in %s - %u\n", fname, fmt10header.dxgiformat);
			goto fail;
		}
	}
	if (encoding == SRC_EXTERNAL)	//used as an error code
	{
		Con_Printf("Unsupported encoding in %s - \"%c%c%c%c\"\n", fname,
			((char*)&fmtheader.ddpfPixelFormat.dwFourCC)[0],
			((char*)&fmtheader.ddpfPixelFormat.dwFourCC)[1],
			((char*)&fmtheader.ddpfPixelFormat.dwFourCC)[2],
			((char*)&fmtheader.ddpfPixelFormat.dwFourCC)[3]);
		goto fail;
	}

	if ((fmtheader.ddsCaps[1] & 0x200) && (fmtheader.ddsCaps[1] & 0xfc00) != 0xfc00)
		goto fail;	//cubemap without all 6 faces defined.

	if (fmtheader.ddsCaps[1] & 0x200)
	{
		if (fmt10header.arraysize % 6)	//weird number of faces.
			goto fail;

		if (fmt10header.arraysize == 6)
		{
			//layers = 6;
			goto fail;	//don't try to load cubemaps.
		}
		else
		{
			//layers = fmt10header.arraysize;
			goto fail;	//don't try to load cubemap arrays.
		}
	}
	else if (fmtheader.ddsCaps[1] & 0x200000)
	{
		if (fmt10header.arraysize != 1)	//no 2d arrays
			goto fail;
		goto fail;	//don't try to load 3d textures.
	}
	else
	{
		if (fmt10header.arraysize == 1)
			;	//yay, we can load 2d images.
		else
			goto fail;	//don't try to load 2d arrays.
		//layers = fmt10header.arraysize;
	}

	if (!fmtheader.dwWidth || !fmtheader.dwHeight ||
		fmtheader.dwWidth > INT_MAX || fmtheader.dwHeight > INT_MAX)
		goto fail;

	for (mipnum = 0; ; mipnum++)
	{
		int mipwidth = (int)(fmtheader.dwWidth >> mipnum);
		int mipheight = (int)(fmtheader.dwHeight >> mipnum);
		if (!mipwidth && !mipheight)
			break;
		mipwidth = q_max(1,mipwidth);	//include the 1*1 mip with non-square textures.
		mipheight = q_max(1,mipheight);
	}
	if (mipnum != nummips)
	{
		Con_Printf("%s: dds with incomplete mip chain\n", fname);
		goto fail;
	}

	datasize = TexMgr_ImageSize((int)fmtheader.dwWidth, (int)fmtheader.dwHeight, encoding);
	if (!datasize || datasize > INT_MAX)
		goto fail;	//werid/unsupported

	//just read the mipchain into a new bit of memory and return that.
	//note that layers and mips are awkward, but we don't support layers here so its just a densely packed pyramid.
	mark = Hunk_LowMark ();
	ret = (byte *) Hunk_AllocNoFill ((int)datasize);
	if (FS_fread(ret, 1, datasize, f) != datasize) // woods
	{
		Hunk_FreeToLowMark (mark);
		goto fail;
	}

	FS_fclose(f);

	*width = (int)fmtheader.dwWidth;
	*height = (int)fmtheader.dwHeight;
	*fmt = encoding;
	return ret;

fail:
	FS_fclose(f);
	return NULL;
}
/*spike -- end of dds loader*/


/*
============
Image_LoadImage

Returns either hunk-allocated or heap-allocated data. If *malloced is true,
the caller must release the result with free(). The data is either RGBA8 or a
compressed mip chain.

TODO: search order: tga png jpg pcx lmp
============
*/
double image_load_time;	//tb -- load profiling
unsigned int image_load_calls;

static byte *Image_LoadImage_impl (const char *name, unsigned int min_path_id, int *width, int *height, enum srcformat *fmt, qboolean *malloced);

byte *Image_LoadImage (const char *name, int *width, int *height, enum srcformat *fmt, qboolean *malloced)
{
	return Image_LoadImageFrom (name, 0, width, height, fmt, malloced);
}

byte *Image_LoadImageFrom (const char *name, unsigned int min_path_id, int *width, int *height, enum srcformat *fmt, qboolean *malloced)
{
	double t;
	byte *ret;

	if (!developer.value)
		return Image_LoadImage_impl (name, min_path_id, width, height, fmt, malloced);

	t = Sys_DoubleTime ();
	ret = Image_LoadImage_impl (name, min_path_id, width, height, fmt, malloced);
	image_load_time += Sys_DoubleTime () - t;
	image_load_calls++;
	return ret;
}

enum imgkind { IMG_NONE, IMG_DDS, IMG_TGA, IMG_PNG, IMG_JPEG, IMG_PCX, IMG_WEBP, IMG_LMP };

/*
============
Image_Locate -- tb

Finds the first image file Image_LoadImage would load for this name and
returns its format with the file open.  loadfilename is left set to the hit.
============
*/
static enum imgkind Image_Locate (const char *name, unsigned int min_path_id, fshandle_t *out)
{
	static const char *const prefixes[] = {"", "textures/", "textures/"};
	static const char *const extensions[] = {"dds", "tga", "png", "jpeg", "jpg", "pcx"};
	static const enum imgkind kinds[] = {IMG_DDS, IMG_TGA, IMG_PNG, IMG_JPEG, IMG_JPEG, IMG_PCX};
	char paths[20][MAX_OSPATH];
	const char *candidates[20];
	enum imgkind formats[20];
	int i, j, count = 0, hit;

	const char *origname = name;

	for (i = 0; i < sizeof(prefixes)/sizeof(prefixes[0]); i++)
	{
		if (i == 2)	//last resort...
		{
			name = COM_SkipPath(name);
			if (origname == name)
				continue;	//no point trying.
			if (!strncmp (origname, "textures/", 9) && origname + 9 == name)
				continue;	//identical to i == 0
		}

		if (strstr(name, "progs/player.mdl_") && !gl_load24bit_skins.value) // woods #loadskins
			break;

		for (j = 0; j < countof(extensions); j++)
		{
			q_snprintf (paths[count], sizeof(paths[count]), "%s%s.%s", prefixes[i], name, extensions[j]);
			candidates[count] = paths[count];
			formats[count++] = kinds[j];
		}
	}

	/* WebP only where the hub's levelshots land: every texture lookup walks
	   this list, so a general extension would cost each one another probe. */
	if (!q_strncasecmp (origname, "levelshots/", 11))
	{
		q_snprintf (paths[count], sizeof(paths[count]), "%s.webp", origname);
		candidates[count] = paths[count];
		formats[count++] = IMG_WEBP;
	}

	q_snprintf (paths[count], sizeof(paths[count]), "%s.lmp", origname);
	candidates[count] = paths[count];
	formats[count++] = IMG_LMP;
	hit = COM_FOpenFileCandidates (candidates, count, out, NULL, min_path_id);
	q_strlcpy (loadfilename, paths[hit >= 0 ? hit : count - 1], sizeof(loadfilename));
	return hit >= 0 ? formats[hit] : IMG_NONE;
}

static qboolean Image_PrefetchTake (const char *name, unsigned int min_path_id, byte **data, int *width, int *height, qboolean *malloced);
static qboolean Image_PreloadTake (const char *name, byte **data, int *width, int *height, qboolean *malloced);

static byte *Image_LoadImage_impl (const char *name, unsigned int min_path_id, int *width, int *height, enum srcformat *fmt, qboolean *malloced)
{
	fshandle_t f;
	byte	*prefetched;

	*malloced = false;
	*fmt = SRC_RGBA;

	if (!min_path_id && Image_PreloadTake (name, &prefetched, width, height, malloced))
		return prefetched;
	if (Image_PrefetchTake (name, min_path_id, &prefetched, width, height, malloced))
		return prefetched;

	switch (Image_Locate (name, min_path_id, &f))
	{
	case IMG_DDS:	return Image_LoadDDS (&f, width, height, fmt);
	case IMG_TGA:	return Image_LoadTGA (&f, width, height);
	case IMG_PNG:	return Image_LoadPNG (&f, width, height, malloced);
	case IMG_JPEG:	return Image_LoadSTBI (&f, width, height, malloced);
	case IMG_PCX:	return Image_LoadPCX (&f, width, height);
	case IMG_WEBP:	return Image_LoadWebP (&f, width, height, malloced);
	case IMG_LMP:	return Image_LoadLMP (&f, width, height, fmt);
	default:	return NULL;
	}
}

/*
==============================================================================

PARALLEL PNG/JPEG DECODE -- tb

Mod_LoadTextures asks for each replacement texture in turn, and decoding
dominated the load of maps with large retextures.  A map queues the names it is
about to request (Image_PrefetchTexture), mirroring the order of lookups in
Mod_LoadTextures: primary, then the fallback if that misses, then the glow
image and, failing that, the luma image of whichever was found.  The first
request for a name that hasn't been scanned yet locates and reads a window of
files serially, because the filesystem layer isn't thread safe, then decodes
that window across the texture workers.  Requests are answered from the
resulting table.  Other formats and names that weren't queued take the
ordinary path, so the results are the same as without any of this.

==============================================================================
*/
#define IMGPF_MAX_GROUPS	24		// textures scanned per window
#define IMGPF_MAX_BYTES		(48u * 1024u * 1024u)	// decoded bytes held per window

typedef enum { IMGPF_UNUSABLE, IMGPF_READY, IMGPF_MISS } imgpf_state_t;

typedef struct
{
	char		*name;
	imgpf_state_t	state;
	byte		*raw;		// file contents, until decoded
	size_t		rawsize;
	byte		*pixels;	// decoded RGBA, owned until taken
	int		width, height;
} imgpf_entry_t;

typedef struct
{
	char		*primary;
	char		*fallback;	// tried if primary is missing
	qboolean	plain;		// no glow or luma image to go with it
} imgpf_group_t;

static struct
{
	qboolean	active;
	unsigned int	min_path_id;	// game directories below this were left out
	imgpf_group_t	*groups;
	int		numgroups, maxgroups;
	int		scanned;	// groups below this index have entries
	imgpf_entry_t	*entries;
	int		numentries, maxentries;
} imgpf;

void Image_PrefetchEnd (void)
{
	int i;

	for (i = 0; i < imgpf.numentries; i++)
	{
		free (imgpf.entries[i].name);
		free (imgpf.entries[i].raw);
		free (imgpf.entries[i].pixels);
	}
	for (i = 0; i < imgpf.numgroups; i++)
	{
		free (imgpf.groups[i].primary);
		free (imgpf.groups[i].fallback);
	}
	free (imgpf.entries);
	free (imgpf.groups);
	memset (&imgpf, 0, sizeof(imgpf));
}

qboolean Image_PrefetchBegin (unsigned int min_path_id)
{
	Image_PreloadRelease ();	// a map is loading; the startup images weren't wanted
	if (imgpf.active)	// one at a time; the caller that began it ends it
		return false;
	imgpf.active = true;
	imgpf.min_path_id = min_path_id;
	return true;
}

void Image_PrefetchTexture (const char *primary, const char *fallback)
{
	imgpf_group_t *group;

	if (!imgpf.active || imgpf.entries)	// the table is sized when the first window is scanned
		return;
	if (imgpf.numgroups == imgpf.maxgroups)
	{
		int newmax = imgpf.maxgroups ? imgpf.maxgroups * 2 : 64;
		imgpf_group_t *grown = (imgpf_group_t *) realloc (imgpf.groups, newmax * sizeof(*grown));
		if (!grown)
			return;
		imgpf.groups = grown;
		imgpf.maxgroups = newmax;
	}
	group = &imgpf.groups[imgpf.numgroups++];
	group->primary = strdup (primary);
	group->fallback = fallback ? strdup (fallback) : NULL;
	group->plain = false;
}

void Image_PrefetchImage (const char *name)
{
	Image_PrefetchTexture (name, NULL);
	if (imgpf.active && imgpf.numgroups && !imgpf.entries)
		imgpf.groups[imgpf.numgroups - 1].plain = true;
}

static imgpf_entry_t *Image_PrefetchNewEntry (const char *name)
{
	imgpf_entry_t *e = &imgpf.entries[imgpf.numentries++];

	memset (e, 0, sizeof(*e));
	e->name = strdup (name);
	e->state = IMGPF_UNUSABLE;
	return e;
}

// returns whether any file exists for the name
static qboolean Image_PrefetchLocate (const char *name)
{
	imgpf_entry_t *e = Image_PrefetchNewEntry (name);
	enum imgkind kind;
	fshandle_t f;

	kind = Image_Locate (name, imgpf.min_path_id, &f);
	if (kind == IMG_NONE)
	{
		e->state = IMGPF_MISS;
		return false;
	}
	if ((kind == IMG_PNG || kind == IMG_JPEG) && com_filesize > 0 && com_filesize < INT_MAX)
	{
		byte *raw = (byte *) malloc (com_filesize);

		if (raw && FS_fread(raw, 1, com_filesize, &f) == (size_t)com_filesize)
		{
			e->raw = raw;
			e->rawsize = com_filesize;
		}
		else
			free (raw);
	}
	FS_fclose(&f);	// anything else is left to the ordinary loader
	return true;
}

static void Image_PrefetchScanGroup (const imgpf_group_t *group)
{
	const char *chosen = NULL;
	char name[MAX_OSPATH];

	if (Image_PrefetchLocate (group->primary))
		chosen = group->primary;
	else if (group->fallback && Image_PrefetchLocate (group->fallback))
		chosen = group->fallback;
	if (!chosen || group->plain)
		return;

	q_snprintf (name, sizeof(name), "%s_glow", chosen);
	if (!Image_PrefetchLocate (name))
	{
		q_snprintf (name, sizeof(name), "%s_luma", chosen);
		Image_PrefetchLocate (name);
	}
}

static void Image_PrefetchDecode (void *context, unsigned int index)
{
	imgpf_entry_t *e = ((imgpf_entry_t **)context)[index];
	int w = 0, h = 0, comp;
	byte *pixels;

	pixels = stbi_load_from_memory (e->raw, (int)e->rawsize, &w, &h, &comp, 4);
	if (pixels && (w <= 0 || h <= 0 || (size_t)w > (size_t)INT_MAX / (size_t)h / 4))
	{	// same sanity check as Image_LoadSTBI
		free (pixels);
		pixels = NULL;
	}
	free (e->raw);
	e->raw = NULL;
	e->pixels = pixels;
	e->width = w;
	e->height = h;
	e->state = IMGPF_READY;
}

// scans and decodes the next window of queued textures
static void Image_PrefetchFill (void)
{
	imgpf_entry_t **jobs;
	size_t bytes = 0;
	int count = 0, njobs = 0, first, i;

	if (!imgpf.entries)
	{
		imgpf.maxentries = imgpf.numgroups * 4;
		imgpf.entries = (imgpf_entry_t *) calloc (imgpf.maxentries ? imgpf.maxentries : 1, sizeof(*imgpf.entries));
		if (!imgpf.entries)
		{
			imgpf.active = false;
			return;
		}
	}

	first = imgpf.numentries;
	while (imgpf.scanned < imgpf.numgroups && count < IMGPF_MAX_GROUPS && bytes < IMGPF_MAX_BYTES)
	{
		int before = imgpf.numentries;

		Image_PrefetchScanGroup (&imgpf.groups[imgpf.scanned++]);
		count++;
		for (i = before; i < imgpf.numentries; i++)
		{
			imgpf_entry_t *e = &imgpf.entries[i];
			int w, h, comp;

			size_t decoded;

			if (!e->raw)
				continue;
			// an image that wouldn't fit the window's budget is left to the ordinary loader
			if (!stbi_info_from_memory (e->raw, (int)e->rawsize, &w, &h, &comp) || w <= 0 || h <= 0 ||
				(size_t)w > IMGPF_MAX_BYTES / 4 / (size_t)h ||
				(decoded = (size_t)w * (size_t)h * 4) > IMGPF_MAX_BYTES - bytes)
			{
				free (e->raw);
				e->raw = NULL;
				continue;
			}
			bytes += decoded;
		}
	}

	jobs = (imgpf_entry_t **) malloc ((imgpf.numentries - first + 1) * sizeof(*jobs));
	if (!jobs)
	{
		imgpf.active = false;
		return;
	}
	for (i = first; i < imgpf.numentries; i++)
		if (imgpf.entries[i].raw)
			jobs[njobs++] = &imgpf.entries[i];
	if (njobs > 1 && !stbi__zdefault_distance[31])
		stbi__init_zdefaults ();	// stb fills its fixed huffman lengths on first use; don't let workers race to
	TexMgr_ParallelFor (Image_PrefetchDecode, jobs, (unsigned int)njobs);
	free (jobs);
}

static qboolean Image_PrefetchTake (const char *name, unsigned int min_path_id, byte **data, int *width, int *height, qboolean *malloced)
{
	int pass, i;

	if (!imgpf.active || imgpf.min_path_id != min_path_id)
		return false;

	for (pass = 0; pass < 2; pass++)
	{
		for (i = 0; i < imgpf.numentries; i++)
		{
			imgpf_entry_t *e = &imgpf.entries[i];

			if (e->state == IMGPF_UNUSABLE || strcmp (e->name, name))
				continue;
			if (e->state == IMGPF_READY && e->pixels)
			{
				*data = e->pixels;
				*width = e->width;
				*height = e->height;
				*malloced = true;
				e->pixels = NULL;
			}
			else
				*data = NULL;
			e->state = IMGPF_UNUSABLE;	// taken: a repeat request goes the ordinary way
			return true;
		}

		if (pass)
			break;
		for (i = imgpf.scanned; i < imgpf.numgroups; i++)
			if (!strcmp (imgpf.groups[i].primary, name))
				break;
		if (i == imgpf.numgroups)
			break;
		Image_PrefetchFill ();
		if (!imgpf.active)
			break;
	}
	return false;
}

/*
==============================================================================

STARTUP PRELOAD -- tb

The console background and main menu are drawn on the first frame, and their
replacement images take ~80 ms to decode.  Image_PreloadStart reads them (the
filesystem layer isn't thread safe) and decodes them on a thread while the
window and GL context are created.  A request is answered from the preload
only if the same file would still be loaded, so a game directory change in
between falls back to the ordinary path.

==============================================================================
*/
#define IMGPL_MAX		24
#define IMGPL_MAX_THREADS	4
#define IMGPL_MAX_BYTES		(48u * 1024u * 1024u)

typedef struct
{
	char		name[MAX_QPATH];
	char		file[MAX_OSPATH];	// what Image_Locate found
	qofs_t		filesize;
	int		from_pak;
	byte		*raw;
	size_t		rawsize;
	byte		*pixels;
	int		width, height;
	SDL_AtomicInt	done;
	qboolean	taken;
} imgpl_entry_t;

static struct
{
	imgpl_entry_t	entries[IMGPL_MAX];
	int		count;
	int		untaken;
	SDL_AtomicInt	next_index;
	SDL_Thread	*threads[IMGPL_MAX_THREADS];
	int		num_threads;
	SDL_Mutex	*mutex;
	SDL_Condition	*cond;
} imgpl;

static void Image_PreloadDecodeOne (imgpl_entry_t *e)
{
	int w = 0, h = 0, comp;

	e->pixels = stbi_load_from_memory (e->raw, (int)e->rawsize, &w, &h, &comp, 4);
	if (e->pixels && (w <= 0 || h <= 0 || (size_t)w > (size_t)INT_MAX / (size_t)h / 4))
	{	// same sanity check as Image_LoadSTBI
		free (e->pixels);
		e->pixels = NULL;
	}
	free (e->raw);
	e->raw = NULL;
	e->width = w;
	e->height = h;
	if (imgpl.mutex)
	{
		SDL_LockMutex (imgpl.mutex);
		SDL_SetAtomicInt (&e->done, 1);
		SDL_BroadcastCondition (imgpl.cond);
		SDL_UnlockMutex (imgpl.mutex);
	}
	else
		SDL_SetAtomicInt (&e->done, 1);
}

static int SDLCALL Image_PreloadThread (void *unused)
{
	(void)unused;
	for (;;)
	{
		int i = SDL_AddAtomicInt (&imgpl.next_index, 1);
		if (i < 0 || i >= imgpl.count)
			break;
		Image_PreloadDecodeOne (&imgpl.entries[i]);
	}
	return 0;
}

static void Image_PreloadWaitEntry (imgpl_entry_t *e)
{
	if (SDL_GetAtomicInt (&e->done))
		return;
	if (imgpl.mutex && imgpl.cond)
	{
		SDL_LockMutex (imgpl.mutex);
		while (!SDL_GetAtomicInt (&e->done))
			SDL_WaitCondition (imgpl.cond, imgpl.mutex);
		SDL_UnlockMutex (imgpl.mutex);
	}
	else
	{
		int i;
		for (i = 0; i < imgpl.num_threads; i++)
		{
			if (imgpl.threads[i])
			{
				SDL_WaitThread (imgpl.threads[i], NULL);
				imgpl.threads[i] = NULL;
			}
		}
		imgpl.num_threads = 0;
	}
}

static void Image_PreloadWaitAll (void)
{
	int i;
	for (i = 0; i < imgpl.num_threads; i++)
	{
		if (imgpl.threads[i])
		{
			SDL_WaitThread (imgpl.threads[i], NULL);
			imgpl.threads[i] = NULL;
		}
	}
	imgpl.num_threads = 0;
}

void Image_PreloadStart (const char **names, int count)
{
	int i;
	size_t bytes = 0;

	Image_PreloadRelease ();
	for (i = 0; i < count && imgpl.count < IMGPL_MAX; i++)
	{
		imgpl_entry_t *e = &imgpl.entries[imgpl.count];
		enum imgkind kind;
		fshandle_t f;

		kind = Image_Locate (names[i], 0, &f);
		if (kind == IMG_NONE)
			continue;
		if ((kind == IMG_PNG || kind == IMG_JPEG) && com_filesize > 0 &&
			com_filesize < (qofs_t)(IMGPL_MAX_BYTES - bytes))
		{
			memset (e, 0, sizeof(*e));
			e->raw = (byte *) malloc (com_filesize);
			if (e->raw && FS_fread(e->raw, 1, com_filesize, &f) == (size_t)com_filesize)
			{
				int w, h, comp;
				size_t decoded;

				/* Speculative preloading must not reserve unbounded memory for
				 * custom menu replacements. Larger images use the ordinary path. */
				if (!stbi_info_from_memory (e->raw, (int)com_filesize, &w, &h, &comp) ||
					w <= 0 || h <= 0 || (size_t)w > IMGPL_MAX_BYTES / 4 / (size_t)h ||
					(decoded = (size_t)w * (size_t)h * 4) > IMGPL_MAX_BYTES - bytes - (size_t)com_filesize)
				{
					free (e->raw);
					e->raw = NULL;
					FS_fclose(&f);
					continue;
				}
				q_strlcpy (e->name, names[i], sizeof(e->name));
				q_strlcpy (e->file, loadfilename, sizeof(e->file));
				e->filesize = com_filesize;
				e->from_pak = file_from_pak;
				e->rawsize = (size_t)com_filesize;
				bytes += e->rawsize + decoded;
				imgpl.count++;
			}
			else
			{
				free (e->raw);
				e->raw = NULL;
			}
		}
		FS_fclose(&f);	// anything else is left to the ordinary loader
	}

	imgpl.untaken = imgpl.count;
	if (!imgpl.count)
		return;
	if (!stbi__zdefault_distance[31])
		stbi__init_zdefaults ();	// filled on first use; don't race the main thread to it
	SDL_SetAtomicInt (&imgpl.next_index, 0);
	imgpl.mutex = SDL_CreateMutex ();
	imgpl.cond = imgpl.mutex ? SDL_CreateCondition () : NULL;
	if (!imgpl.cond && imgpl.mutex)
	{
		SDL_DestroyMutex (imgpl.mutex);
		imgpl.mutex = NULL;
	}
	{
		int cores = SDL_GetNumLogicalCPUCores ();
		int want = q_min (imgpl.count, q_min (IMGPL_MAX_THREADS, q_max (1, cores)));
		int t;
		for (t = 0; t < want; t++)
		{
			SDL_Thread *th = SDL_CreateThread (Image_PreloadThread, "ImagePreload", NULL);
			if (!th)
				break;
			imgpl.threads[imgpl.num_threads++] = th;
		}
		if (!imgpl.num_threads)
			Image_PreloadThread (NULL);
	}
}

void Image_PreloadRelease (void)
{
	int i;

	if (!imgpl.count && !imgpl.num_threads)
		return;
	Image_PreloadWaitAll ();
	if (imgpl.cond)
		SDL_DestroyCondition (imgpl.cond);
	if (imgpl.mutex)
		SDL_DestroyMutex (imgpl.mutex);
	for (i = 0; i < imgpl.count; i++)
	{
		free (imgpl.entries[i].raw);
		free (imgpl.entries[i].pixels);
	}
	memset (&imgpl, 0, sizeof(imgpl));
}

static qboolean Image_PreloadTake (const char *name, byte **data, int *width, int *height, qboolean *malloced)
{
	imgpl_entry_t *e = NULL;
	enum imgkind kind;
	qboolean same;
	fshandle_t f;
	int i;

	if (!imgpl.untaken)
		return false;
	for (i = 0; i < imgpl.count; i++)
	{
		if (!imgpl.entries[i].taken && !strcmp (imgpl.entries[i].name, name))
		{
			e = &imgpl.entries[i];
			break;
		}
	}
	if (!e)
		return false;

	e->taken = true;
	imgpl.untaken--;
	kind = Image_Locate (name, 0, &f);
	same = (kind == IMG_PNG || kind == IMG_JPEG) && com_filesize == e->filesize &&
		file_from_pak == e->from_pak && !strcmp (loadfilename, e->file);
	if (FS_IsOpen(&f))
		FS_fclose(&f);

	Image_PreloadWaitEntry (e);
	if (same && e->pixels)
	{
		*data = e->pixels;
		*width = e->width;
		*height = e->height;
		*malloced = true;
		e->pixels = NULL;
	}
	if (!imgpl.untaken)
		Image_PreloadRelease ();
	return same && *malloced;
}

//==============================================================================
//
//  TGA
//
//==============================================================================

typedef struct targaheader_s {
	unsigned char 	id_length, colormap_type, image_type;
	unsigned short	colormap_index, colormap_length;
	unsigned char	colormap_size;
	unsigned short	x_origin, y_origin, width, height;
	unsigned char	pixel_size, attributes;
} targaheader_t;

#define TARGAHEADERSIZE 18		/* size on disk */

/*
============
Image_WriteTGA -- writes RGB or RGBA data to a TGA file

returns true if successful

TODO: support BGRA and BGR formats (since opengl can return them, and we don't have to swap)
============
*/
qboolean Image_WriteTGA (const char *name, byte *data, int width, int height, int bpp, qboolean upsidedown)
{
	char	pathname[MAX_OSPATH];

	if ((size_t)q_snprintf (pathname, sizeof(pathname), "%s/%s", com_gamedir, name) >= sizeof(pathname))
		return false;
	COM_TryCreatePath (pathname);
	return Image_WriteTGA_OSPath (pathname, data, width, height, bpp, upsidedown);
}

qboolean Image_WriteTGA_OSPath (const char *path, byte *data, int width, int height, int bpp, qboolean upsidedown)
{
	FILE	*file;
	size_t	i, size;
	int		temp, bytes;
	byte	header[TARGAHEADERSIZE];
	qboolean ok;

	if (!path || !data || width <= 0 || height <= 0 ||
		width > 65535 || height > 65535 ||
		!(bpp == 24 || bpp == 32))
		return false;
	bytes = bpp / 8;
	if ((size_t)width > (size_t)-1 / (size_t)height / (size_t)bytes)
		return false;

	file = fopen (path, "wb");
	if (!file)
		return false;

	Q_memset (header, 0, TARGAHEADERSIZE);
	header[2] = 2; // uncompressed type
	header[12] = width&255;
	header[13] = width>>8;
	header[14] = height&255;
	header[15] = height>>8;
	header[16] = bpp; // pixel size
	if (upsidedown)
		header[17] = 0x20; //upside-down attribute

	// swap red and blue bytes
	size = (size_t)width * (size_t)height * (size_t)bytes;
	for (i=0; i<size; i+=bytes)
	{
		temp = data[i];
		data[i] = data[i+2];
		data[i+2] = temp;
	}

	ok = fwrite (header, 1, TARGAHEADERSIZE, file) == TARGAHEADERSIZE &&
		fwrite (data, 1, size, file) == size;
	if (fclose (file) != 0)
		ok = false;
	if (!ok)
		remove (path);

	return ok;
}

/*
=============
Image_LoadTGA
=============
*/
byte *Image_LoadTGA (fshandle_t *fin, int *width, int *height)
{
	int				columns, rows;
	byte			*pixbuf;
	int				row, column;
	byte			*targa_rgba;
	int				realrow; //johnfitz -- fix for upside-down targas
	qboolean		upside_down; //johnfitz -- fix for upside-down targas
	stdio_buffer_t	*buf;
	targaheader_t	targa_header;
	int				hunkmark;
	size_t			numPixels, dataSize;

	hunkmark = Hunk_LowMark ();
	buf = NULL;

	if (!File_ReadByte(fin, &targa_header.id_length) ||
		!File_ReadByte(fin, &targa_header.colormap_type) ||
		!File_ReadByte(fin, &targa_header.image_type) ||
		!File_ReadLittleShort(fin, &targa_header.colormap_index) ||
		!File_ReadLittleShort(fin, &targa_header.colormap_length) ||
		!File_ReadByte(fin, &targa_header.colormap_size) ||
		!File_ReadLittleShort(fin, &targa_header.x_origin) ||
		!File_ReadLittleShort(fin, &targa_header.y_origin) ||
		!File_ReadLittleShort(fin, &targa_header.width) ||
		!File_ReadLittleShort(fin, &targa_header.height) ||
		!File_ReadByte(fin, &targa_header.pixel_size) ||
		!File_ReadByte(fin, &targa_header.attributes))
	{
		Con_Warning ("Image_LoadTGA: %s is truncated\n", loadfilename);
		goto invalid;
	}

	if (targa_header.image_type==1)
	{
		if (targa_header.pixel_size != 8 || targa_header.colormap_size != 24 || targa_header.colormap_length > 256)
		{
			Con_Warning ("Image_LoadTGA: %s has an %ibit palette\n", loadfilename, targa_header.colormap_size);
			goto invalid;
		}
	}
	else
	{
		if (targa_header.image_type!=2 && targa_header.image_type!=3 && targa_header.image_type!=10)
		{
			Con_Warning ("Image_LoadTGA: %s is not a type 2, 3, or 10 targa (%i)\n", loadfilename, targa_header.image_type);
			goto invalid;
		}

		if (targa_header.image_type == 3)
		{
			if (targa_header.colormap_type != 0 || targa_header.pixel_size != 8)
			{
				Con_Warning ("Image_LoadTGA: %s is not an 8bit grayscale targa\n", loadfilename);
				goto invalid;
			}
		}
		else
		{
			if (targa_header.colormap_type !=0 || (targa_header.pixel_size!=32 && targa_header.pixel_size!=24))
			{
				Con_Warning ("Image_LoadTGA: %s is not a 24bit or 32bit targa\n", loadfilename);
				goto invalid;
			}
		}
	}

	columns = targa_header.width;
	rows = targa_header.height;
	if (columns <= 0 || rows <= 0)
	{
		Con_Warning ("Image_LoadTGA: %s has invalid dimensions %dx%d\n", loadfilename, columns, rows);
		goto invalid;
	}
	numPixels = (size_t)columns * (size_t)rows;
	if (numPixels > (size_t)INT_MAX / 4)
	{
		Con_Warning ("Image_LoadTGA: %s dimensions %dx%d are too large\n", loadfilename, columns, rows);
		goto invalid;
	}
	dataSize = numPixels * 4;
	upside_down = !(targa_header.attributes & 0x20); //johnfitz -- fix for upside-down targas

	targa_rgba = (byte *) Hunk_AllocNoFill ((int)dataSize);

	if (targa_header.id_length != 0)
		FS_fseek(fin, targa_header.id_length, SEEK_CUR);  // skip TARGA image comment

	buf = Buf_Alloc(fin);
	if (!buf)
		goto invalid;

	if (targa_header.image_type==1) // Uncompressed, paletted images
	{
		byte palette[256*4];
		int i;
		//palette data comes first
		for (i = 0; i < targa_header.colormap_length; i++)
		{	//this palette data is bgr.
			if (!Buf_ReadByte(buf, &palette[i*4+2]) ||
				!Buf_ReadByte(buf, &palette[i*4+1]) ||
				!Buf_ReadByte(buf, &palette[i*4+0]))
				goto truncated;
			palette[i*4+3] = 255;
		}
		for (i = targa_header.colormap_length*4; i < sizeof(palette); i++)
			palette[i] = 0;
		for(row=rows-1; row>=0; row--)
		{
			realrow = upside_down ? row : rows - 1 - row;
			pixbuf = targa_rgba + realrow*columns*4;

			for(column=0; column<columns; column++)
			{
				byte palindex;

				if (!Buf_ReadByte(buf, &palindex))
					goto truncated;
				i = palindex;
				*pixbuf++= palette[i*4+0];
				*pixbuf++= palette[i*4+1];
				*pixbuf++= palette[i*4+2];
				*pixbuf++= palette[i*4+3];
			}
		}
	}
	else if (targa_header.image_type==2) // Uncompressed, RGB images
	{
		for(row=rows-1; row>=0; row--)
		{
			//johnfitz -- fix for upside-down targas
			realrow = upside_down ? row : rows - 1 - row;
			pixbuf = targa_rgba + realrow*columns*4;
			//johnfitz
			for(column=0; column<columns; column++)
			{
				unsigned char red,green,blue,alphabyte;
				switch (targa_header.pixel_size)
				{
				case 24:
					if (!Buf_ReadByte(buf, &blue) ||
						!Buf_ReadByte(buf, &green) ||
						!Buf_ReadByte(buf, &red))
						goto truncated;
					*pixbuf++ = red;
					*pixbuf++ = green;
					*pixbuf++ = blue;
					*pixbuf++ = 255;
					break;
				case 32:
					if (!Buf_ReadByte(buf, &blue) ||
						!Buf_ReadByte(buf, &green) ||
						!Buf_ReadByte(buf, &red) ||
						!Buf_ReadByte(buf, &alphabyte))
						goto truncated;
					*pixbuf++ = red;
					*pixbuf++ = green;
					*pixbuf++ = blue;
					*pixbuf++ = alphabyte;
					break;
				}
			}
		}
	}
	else if (targa_header.image_type==3) // Uncompressed grayscale images
	{
		for(row=rows-1; row>=0; row--)
		{
			realrow = upside_down ? row : rows - 1 - row;
			pixbuf = targa_rgba + realrow*columns*4;

			for(column=0; column<columns; column++)
			{
				byte gray;

				if (!Buf_ReadByte(buf, &gray))
					goto truncated;
				*pixbuf++ = gray; // R
				*pixbuf++ = gray; // G
				*pixbuf++ = gray; // B
				*pixbuf++ = 255; // A
			}
		}
	}
	else if (targa_header.image_type==10) // Runlength encoded RGB images
	{
		unsigned char red,green,blue,alphabyte,packetHeader,packetSize,j;
		for(row=rows-1; row>=0; row--)
		{
			//johnfitz -- fix for upside-down targas
			realrow = upside_down ? row : rows - 1 - row;
			pixbuf = targa_rgba + realrow*columns*4;
			//johnfitz
			for(column=0; column<columns; )
			{
				if (!Buf_ReadByte(buf, &packetHeader))
					goto truncated;
				packetSize = 1 + (packetHeader & 0x7f);
				if (packetHeader & 0x80) // run-length packet
				{
					switch (targa_header.pixel_size)
					{
					case 24:
						if (!Buf_ReadByte(buf, &blue) ||
							!Buf_ReadByte(buf, &green) ||
							!Buf_ReadByte(buf, &red))
							goto truncated;
						alphabyte = 255;
						break;
					case 32:
						if (!Buf_ReadByte(buf, &blue) ||
							!Buf_ReadByte(buf, &green) ||
							!Buf_ReadByte(buf, &red) ||
							!Buf_ReadByte(buf, &alphabyte))
							goto truncated;
						break;
					default: /* avoid compiler warnings */
						blue = red = green = alphabyte = 0;
					}

					for(j=0;j<packetSize;j++)
					{
						*pixbuf++=red;
						*pixbuf++=green;
						*pixbuf++=blue;
						*pixbuf++=alphabyte;
						column++;
						if (column==columns) // run spans across rows
						{
							column=0;
							if (row>0)
								row--;
							else
								goto breakOut;
							//johnfitz -- fix for upside-down targas
							realrow = upside_down ? row : rows - 1 - row;
							pixbuf = targa_rgba + realrow*columns*4;
							//johnfitz
						}
					}
				}
				else // non run-length packet
				{
					for(j=0;j<packetSize;j++)
					{
						switch (targa_header.pixel_size)
						{
						case 24:
							if (!Buf_ReadByte(buf, &blue) ||
								!Buf_ReadByte(buf, &green) ||
								!Buf_ReadByte(buf, &red))
								goto truncated;
							*pixbuf++ = red;
							*pixbuf++ = green;
							*pixbuf++ = blue;
							*pixbuf++ = 255;
							break;
						case 32:
							if (!Buf_ReadByte(buf, &blue) ||
								!Buf_ReadByte(buf, &green) ||
								!Buf_ReadByte(buf, &red) ||
								!Buf_ReadByte(buf, &alphabyte))
								goto truncated;
							*pixbuf++ = red;
							*pixbuf++ = green;
							*pixbuf++ = blue;
							*pixbuf++ = alphabyte;
							break;
						default: /* avoid compiler warnings */
							blue = red = green = alphabyte = 0;
						}
						column++;
						if (column==columns) // pixel packet run spans across rows
						{
							column=0;
							if (row>0)
								row--;
							else
								goto breakOut;
							//johnfitz -- fix for upside-down targas
							realrow = upside_down ? row : rows - 1 - row;
							pixbuf = targa_rgba + realrow*columns*4;
							//johnfitz
						}
					}
				}
			}
			breakOut:;
		}
	}

	Buf_Free(buf);
	FS_fclose(fin);

	*width = (int)(targa_header.width);
	*height = (int)(targa_header.height);
	return targa_rgba;

truncated:
	Con_Warning ("Image_LoadTGA: %s is truncated\n", loadfilename);

invalid:
	if (buf)
		Buf_Free(buf);
	FS_fclose(fin);
	Hunk_FreeToLowMark (hunkmark);
	return NULL;
}

//==============================================================================
//
//  PCX
//
//==============================================================================

typedef struct
{
    char			signature;
    char			version;
    char			encoding;
    char			bits_per_pixel;
    unsigned short	xmin,ymin,xmax,ymax;
    unsigned short	hdpi,vdpi;
    byte			colortable[48];
    char			reserved;
    char			color_planes;
    unsigned short	bytes_per_line;
    unsigned short	palette_type;
    char			filler[58];
} pcxheader_t;

/*
============
Image_LoadPCX
============
*/
byte *Image_LoadPCX (fshandle_t *f, int *width, int *height)
{
	pcxheader_t	pcx;
	int			x, y, w, h, readbyte, runlength;
	long		start;
	byte		*p, *data;
	byte		palette[768];
	stdio_buffer_t  *buf;
	size_t		pixels;

	start = FS_ftell(f); //save start of file (since we might be inside a pak file, SEEK_SET might not be the start of the pcx)

	if (FS_fread(&pcx, sizeof(pcx), 1, f) != 1) // woods
		Sys_Error("Failed to read PCX header from '%s'", loadfilename);
	pcx.xmin = (unsigned short)LittleShort (pcx.xmin);
	pcx.ymin = (unsigned short)LittleShort (pcx.ymin);
	pcx.xmax = (unsigned short)LittleShort (pcx.xmax);
	pcx.ymax = (unsigned short)LittleShort (pcx.ymax);
	pcx.bytes_per_line = (unsigned short)LittleShort (pcx.bytes_per_line);

	if (pcx.signature != 0x0A)
		Sys_Error ("'%s' is not a valid PCX file", loadfilename);

	if (pcx.version != 5)
		Sys_Error ("'%s' is version %i, should be 5", loadfilename, pcx.version);

	if (pcx.encoding != 1 || pcx.bits_per_pixel != 8 || pcx.color_planes != 1)
		Sys_Error ("'%s' has wrong encoding or bit depth", loadfilename);

	w = pcx.xmax - pcx.xmin + 1;
	h = pcx.ymax - pcx.ymin + 1;

	if (w <= 0 || h <= 0 || pcx.bytes_per_line < w)
		Sys_Error ("'%s' has invalid PCX dimensions", loadfilename);

	if ((size_t)w > ((size_t)INT_MAX / 4) / (size_t)h)
		Sys_Error ("'%s' is too large", loadfilename);

	pixels = (size_t)w * (size_t)h;
	data = (byte *) Hunk_AllocNoFill((int)(pixels * 4));

	//load palette
	FS_fseek(f, start + com_filesize - 768, SEEK_SET);
	if (FS_fread(palette, 1, 768, f) != 768) // woods
		Sys_Error("Failed to read PCX palette from '%s'", loadfilename);

	//back to start of image data
	FS_fseek(f, start + sizeof(pcx), SEEK_SET);

	buf = Buf_Alloc(f);
	if (!buf)
		Sys_Error ("Image_LoadPCX: failed to allocate stdio buffer for '%s'", loadfilename);

	for (y=0; y<h; y++)
	{
		p = data + y * w * 4;

		for (x=0; x<(pcx.bytes_per_line); ) //read the extra padding byte if necessary
		{
			readbyte = Buf_GetC(buf);
			if (readbyte == EOF)
				Sys_Error("Failed to read PCX data from '%s'", loadfilename);

			if(readbyte >= 0xC0)
			{
				runlength = readbyte & 0x3F;
				readbyte = Buf_GetC(buf);
				if (readbyte == EOF)
					Sys_Error("Failed to read PCX data from '%s'", loadfilename);
			}
			else
				runlength = 1;

			while(runlength-- && x < pcx.bytes_per_line)
			{
				if (x < w)
				{
					p[0] = palette[readbyte*3];
					p[1] = palette[readbyte*3+1];
					p[2] = palette[readbyte*3+2];
					p[3] = 255;
					p += 4;
				}
				x++;
			}
		}
	}

	Buf_Free(buf);
	FS_fclose(f);

	*width = w;
	*height = h;
	return data;
}

//==============================================================================
//
//  QPIC (aka '.lmp')
//
//==============================================================================

typedef struct
{
    unsigned int width, height;
} lmpheader_t;

/*
============
Image_LoadLMP
============
*/
byte *Image_LoadLMP (fshandle_t *f, int *width, int *height, enum srcformat *fmt)
{
	lmpheader_t	qpic;
	size_t		pix;
	int			mark;
	void		*data;

	if (FS_fread(&qpic, sizeof(qpic), 1, f) != 1) // woods
	{
		FS_fclose(f);
		return NULL;
	}
	qpic.width = LittleLong (qpic.width);
	qpic.height = LittleLong (qpic.height);

	if (!qpic.width || !qpic.height || qpic.width > INT_MAX || qpic.height > INT_MAX)
	{
		FS_fclose(f);
		return NULL;
	}

	if ((size_t)qpic.width > (size_t)INT_MAX / (size_t)qpic.height)
	{
		FS_fclose(f);
		return NULL;
	}

	pix = (size_t)qpic.width * (size_t)qpic.height;

	if (com_filesize != (qofs_t)(sizeof (qpic) + pix))
	{
		FS_fclose(f);
		return NULL;
	}

	mark = Hunk_LowMark ();
	data = (byte *) Hunk_AllocNoFill((int)pix);
	if (FS_fread(data, 1, pix, f) != pix) // woods
	{
		Hunk_FreeToLowMark (mark);
		FS_fclose(f);
		return NULL;
	}
	FS_fclose(f);

	*width = qpic.width;
	*height = qpic.height;
	*fmt = SRC_INDEXED;
	return data;
}

/*
============
Image_WriteLMP -- writes paletted (qpic/lmp) data: width/height header then indexed bytes
============
*/
qboolean Image_WriteLMP (const char *name, byte *data, int width, int height)
{
	FILE		*file;
	char		pathname[MAX_OSPATH];
	unsigned int	hdr[2];
	size_t		size;
	qboolean	ok;

	if (!name || !data || width <= 0 || height <= 0 ||
		(size_t)width > (size_t)INT_MAX / (size_t)height)
		return false;
	size = (size_t)width * (size_t)height;

	if ((size_t)q_snprintf (pathname, sizeof(pathname), "%s/%s", com_gamedir, name) >= sizeof(pathname))
		return false;
	COM_TryCreatePath (pathname);
	file = fopen (pathname, "wb");
	if (!file)
		return false;

	hdr[0] = LittleLong (width);
	hdr[1] = LittleLong (height);
	ok = fwrite (hdr, 1, sizeof(hdr), file) == sizeof(hdr) &&
		fwrite (data, 1, size, file) == size;
	if (fclose (file) != 0)
		ok = false;
	if (!ok)
		remove (pathname);
	COM_MarkLoadCacheStale ();

	return ok;
}

//==============================================================================
//
//  STB_IMAGE_WRITE
//
//==============================================================================

static byte *CopyFlipped(const byte *data, int width, int height, int bpp)
{
	int	y;
	int	bytes;
	size_t	rowsize;
	byte	*flipped;

	if (!data || width <= 0 || height <= 0 ||
		!(bpp == 24 || bpp == 32))
		return NULL;
	bytes = bpp / 8;
	if ((size_t)width > (size_t)-1 / (size_t)bytes)
		return NULL;
	rowsize = (size_t)width * (size_t)bytes;
	if ((size_t)height > (size_t)-1 / rowsize)
		return NULL;
	flipped = (byte *) malloc((size_t)height * rowsize);
	if (!flipped)
		return NULL;

	for (y=0; y<height; y++)
	{
		memcpy(&flipped[y * rowsize], &data[(height - 1 - y) * rowsize], rowsize);
	}
	return flipped;
}

typedef struct image_jpg_write_context_s
{
	FILE *file;
	qboolean ok;
} image_jpg_write_context_t;

static void Image_JPGWriteCallback (void *opaque, void *data, int size)
{
	image_jpg_write_context_t *context = (image_jpg_write_context_t *)opaque;

	if (!context->ok)
		return;
	if (size < 0)
	{
		context->ok = false;
		return;
	}
	if (size > 0 && fwrite (data, 1, (size_t)size, context->file) != (size_t)size)
		context->ok = false;
}

static void Image_SetWriteError (char *error_text, size_t error_text_size,
	const char *message)
{
	if (error_text && error_text_size)
		q_strlcpy (error_text, message, error_text_size);
}

/*
============
Image_WriteJPG -- writes using stb_image_write

returns true if successful
============
*/
qboolean Image_WriteJPG (const char *name, byte *data, int width, int height, int bpp, int quality, qboolean upsidedown)
{
	char	pathname[MAX_OSPATH];

	if ((size_t)q_snprintf (pathname, sizeof(pathname), "%s/%s", com_gamedir, name) >= sizeof(pathname))
		return false;
	COM_TryCreatePath (pathname);
	return Image_WriteJPG_OSPath (pathname, data, width, height, bpp, quality, upsidedown);
}

qboolean Image_WriteJPG_OSPath (const char *path, byte *data, int width, int height, int bpp, int quality, qboolean upsidedown)
{
	image_jpg_write_context_t context;
	byte	*flipped;
	FILE	*file;
	int	bytes_per_pixel;
	qboolean encoded, ok;

	if (!path || !data || width <= 0 || height <= 0 ||
		!(bpp == 32 || bpp == 24) || quality < 1 || quality > 100)
		return false;

	bytes_per_pixel = bpp / 8;

	if (!upsidedown)
	{
		flipped = CopyFlipped (data, width, height, bpp);
		if (!flipped)
			return false;
	}
	else
		flipped = data;

	file = fopen (path, "wb");
	if (!file)
	{
		if (!upsidedown)
			free (flipped);
		return false;
	}

	context.file = file;
	context.ok = true;
	encoded = stbi_write_jpg_to_func (Image_JPGWriteCallback, &context, width,
		height, bytes_per_pixel, flipped, quality) != 0;
	ok = encoded && context.ok && !ferror (file);
	if (fclose (file) != 0)
		ok = false;
	if (!upsidedown)
		free (flipped);
	if (!ok)
		remove (path);

	return ok;
}

qboolean Image_WritePNG (const char *name, byte *data, int width, int height, int bpp, qboolean upsidedown)
{
	char	pathname[MAX_OSPATH];

	if ((size_t)q_snprintf (pathname, sizeof(pathname), "%s/%s", com_gamedir, name) >= sizeof(pathname))
		return false;
	COM_TryCreatePath (pathname);
	return Image_WritePNG_OSPath (pathname, data, width, height, bpp, upsidedown,
		NULL, 0);
}

qboolean Image_WritePNG_OSPath (const char *path, byte *data, int width, int height,
	int bpp, qboolean upsidedown, char *error_text, size_t error_text_size)
{
	byte	*png;
	size_t	pngsize;
	qboolean	saved;

	if (error_text && error_text_size)
		error_text[0] = '\0';
	if (!path)
	{
		Image_SetWriteError (error_text, error_text_size,
			"invalid image parameters");
		return false;
	}
	if (!Image_EncodePNGMemory (data, width, height, bpp, upsidedown, &png,
		&pngsize, error_text, error_text_size))
		return false;

	saved = Image_WriteEncoded_OSPath (path, png, pngsize, error_text,
		error_text_size);
	Image_FreePNGMemory (png);
	return saved;
}

qboolean Image_WriteEncoded_OSPath (const char *path, const byte *data, size_t size,
	char *error_text, size_t error_text_size)
{
	FILE	*file;
	qboolean	saved;

	if (!path || !data || !size)
	{
		Image_SetWriteError (error_text, error_text_size,
			"invalid image parameters");
		return false;
	}

	file = fopen (path, "wb");
	if (!file)
	{
		Image_SetWriteError (error_text, error_text_size, "file write failed");
		return false;
	}
	saved = fwrite (data, 1, size, file) == size;
	if (fclose (file) != 0)
		saved = false;
	if (!saved)
	{
		remove (path);
		Image_SetWriteError (error_text, error_text_size, "file write failed");
	}
	return saved;
}

void Image_FreePNGMemory (void *png)
{
	lodepng_free (png); /* png was allocated by lodepng */
}

#ifdef USE_ZLIB
/* Keep LodePNG's filtering/container, but use the optimized compressor already
   linked into the engine. Each call owns its state, including on image workers. */
static unsigned Image_CompressPNG (unsigned char **out, size_t *outsize,
	const unsigned char *in, size_t insize, const LodePNGCompressSettings *settings)
{
	z_stream stream;
	uLong capacity;
	size_t input_left, output_left;
	int result;
	(void)settings;

	if (insize > ULONG_MAX)
		return 83; /* input cannot be represented by zlib's size counters */
	memset (&stream, 0, sizeof(stream));
	/* Like the old fast encoder, skip match searching. zlib's Huffman path
	   encodes the filtered pixels faster without changing their precision. */
	if (deflateInit2 (&stream, Z_BEST_SPEED, Z_DEFLATED, MAX_WBITS, 8,
		Z_HUFFMAN_ONLY) != Z_OK)
		return 83;
	capacity = deflateBound (&stream, (uLong)insize);
	if (capacity < insize || (uLong)(size_t)capacity != capacity)
	{
		deflateEnd (&stream);
		return 83;
	}
	*out = (unsigned char *)lodepng_malloc ((size_t)capacity);
	if (!*out)
	{
		deflateEnd (&stream);
		return 83;
	}
	stream.next_in = (Bytef *)in;
	stream.next_out = *out;
	input_left = insize;
	output_left = capacity;
	do
	{
		if (!stream.avail_in)
		{
			stream.avail_in = (uInt)q_min (input_left, UINT_MAX);
			input_left -= stream.avail_in;
		}
		if (!stream.avail_out)
		{
			stream.avail_out = (uInt)q_min (output_left, UINT_MAX);
			output_left -= stream.avail_out;
		}
		result = deflate (&stream, input_left ? Z_NO_FLUSH : Z_FINISH);
	} while (result == Z_OK);
	*outsize = (size_t)stream.total_out;
	deflateEnd (&stream);
	if (result != Z_STREAM_END)
	{
		lodepng_free (*out);
		*out = NULL;
		*outsize = 0;
		return 83;
	}
	return 0;
}
#endif

/*
============
Image_EncodePNGMemory

Encodes with the fast screenshot settings. On success *png must be released
with Image_FreePNGMemory. Safe to call from worker threads.
============
*/
qboolean Image_EncodePNGMemory (const byte *data, int width, int height, int bpp,
	qboolean upsidedown, byte **png, size_t *pngsize, char *error_text,
	size_t error_text_size)
{
	unsigned error;
	byte	*flipped;
	unsigned char	*filters;
	unsigned char	*encoded = NULL;
	size_t		encodedsize = 0;
	LodePNGState	state;

	if (error_text && error_text_size)
		error_text[0] = '\0';
	if (png)
		*png = NULL;
	if (pngsize)
		*pngsize = 0;
	if (!data || !png || !pngsize || width <= 0 || height <= 0 ||
		!(bpp == 32 || bpp == 24))
	{
		Image_SetWriteError (error_text, error_text_size,
			"invalid image parameters");
		return false;
	}

	flipped = (!upsidedown)? CopyFlipped (data, width, height, bpp) : (byte *)data;
	filters = (unsigned char *) malloc (height);
	if (!filters || !flipped)
	{
		if (!upsidedown)
		  free (flipped);
		free (filters);
		Image_SetWriteError (error_text, error_text_size, "out of memory");
		return false;
	}

// set some options for faster compression
	lodepng_state_init(&state);
#ifdef USE_ZLIB
	state.encoder.zlibsettings.custom_zlib = Image_CompressPNG;
#endif
	state.encoder.zlibsettings.use_lz77 = 0;
	state.encoder.auto_convert = 0;
	state.encoder.filter_strategy = LFS_PREDEFINED;
	memset(filters, 1, height); //use filter 1; see https://www.w3.org/TR/PNG-Filters.html
	state.encoder.predefined_filters = filters;

	if (bpp == 24)
	{
		state.info_raw.colortype = LCT_RGB;
		state.info_png.color.colortype = LCT_RGB;
	}
	else
	{
		state.info_raw.colortype = LCT_RGBA;
		state.info_png.color.colortype = LCT_RGBA;
	}

	error = lodepng_encode (&encoded, &encodedsize, flipped, width, height, &state);
	if (error == 0)
	{
		*png = encoded;
		*pngsize = encodedsize;
	}
	else
	{
		lodepng_free (encoded);
		Image_SetWriteError (error_text, error_text_size,
			lodepng_error_text (error));
	}

	lodepng_state_cleanup (&state);
	free (filters);
	if (!upsidedown) {
	  free (flipped);
	}

	return error == 0;
}
