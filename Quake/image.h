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

#ifndef GL_IMAGE_H
#define GL_IMAGE_H

//image.h -- image reading / writing

enum srcformat;

//The format-specific loaders return hunk-allocated data.
byte *Image_LoadTGA (fshandle_t *f, int *width, int *height);
byte *Image_LoadPCX (fshandle_t *f, int *width, int *height);
byte *Image_LoadLMP (fshandle_t *f, int *width, int *height, enum srcformat *fmt);
//Image_LoadImage may return hunk- or heap-allocated data. If *malloced is true,
//the caller must release the result with free().
byte *Image_LoadImage (const char *name, int *width, int *height, enum srcformat *fmt, qboolean *malloced);
//As above, but leaves out game directories with a path_id below min_path_id.
byte *Image_LoadImageFrom (const char *name, unsigned int min_path_id, int *width, int *height, enum srcformat *fmt, qboolean *malloced);

//Decodes the named replacement textures in parallel ahead of the Image_LoadImage calls that follow.
//Queue each texture in the order it will be requested: its primary name, then the fallback tried
//if the primary is missing. End the prefetch when the batch of requests is done.
//Begin returns false if a prefetch is already under way, which its owner will end.
//Only requests with the same min_path_id are answered from it.
qboolean Image_PrefetchBegin (unsigned int min_path_id);
void Image_PrefetchTexture (const char *primary, const char *fallback);
void Image_PrefetchImage (const char *name);	//a single image, with no fallback or glow variants
void Image_PrefetchEnd (void);

//Decodes images a later Image_LoadImage will ask for on a thread, starting now. Each one
//is used only if the same file would still be loaded; the rest are freed by Release.
void Image_PreloadStart (const char **names, int count);
void Image_PreloadRelease (void);

qboolean Image_WriteTGA (const char *name, byte *data, int width, int height, int bpp, qboolean upsidedown);
qboolean Image_WritePNG (const char *name, byte *data, int width, int height, int bpp, qboolean upsidedown);
qboolean Image_WriteJPG (const char *name, byte *data, int width, int height, int bpp, int quality, qboolean upsidedown);
qboolean Image_WriteTGA_OSPath (const char *path, byte *data, int width, int height, int bpp, qboolean upsidedown);
qboolean Image_WritePNG_OSPath (const char *path, byte *data, int width, int height, int bpp, qboolean upsidedown, char *error_text, size_t error_text_size);
qboolean Image_WriteJPG_OSPath (const char *path, byte *data, int width, int height, int bpp, int quality, qboolean upsidedown);
//upsidedown means data is already top-down. Release *png with Image_FreePNGMemory.
qboolean Image_EncodePNGMemory (const byte *data, int width, int height, int bpp, qboolean upsidedown, byte **png, size_t *pngsize, char *error_text, size_t error_text_size);
void Image_FreePNGMemory (void *png);
qboolean Image_WriteEncoded_OSPath (const char *path, const byte *data, size_t size, char *error_text, size_t error_text_size);
qboolean Image_WriteLMP (const char *name, byte *data, int width, int height);

#endif	/* GL_IMAGE_H */

