/*
===========================================================================
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
Copyright (C) 2005 - 2015, ioquake3 contributors
Copyright (C) 2013 - 2015, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

#ifndef TR_COMMON_H
#define TR_COMMON_H

#include "../rd-common/tr_public.h"
#include "../rd-common/tr_font.h"

// a value rather than a pointer, so these shared sources compile identically against
// all three backends
extern refimport_t ri;

/*
================================================================================
 Noise Generation
================================================================================
*/
// Initialize the noise generator.
void R_NoiseInit( void );

// Get random 4-component vector.
float R_NoiseGet4f( float x, float y, float z, float t );

// Get the noise time.
float GetNoiseTime( int t );

/*
================================================================================
 Image Loading
================================================================================
*/
// Initialize the image loader.
void R_ImageLoader_Init();

typedef void (*ImageLoaderFn)( const char *filename, byte **pic, int *width, int *height );

// Adds a new image loader to handle a new image type. The extension should not
// begin with a period (a full stop).
qboolean R_ImageLoader_Add( const char *extension, ImageLoaderFn imageLoader );

// Load an image from file.
void R_LoadImage( const char *shortname, byte **pic, int *width, int *height );

// Load raw image data from TGA image.
void LoadTGA( const char *name, byte **pic, int *width, int *height );

// Load raw image data from JPEG image.
void LoadJPG( const char *filename, byte **pic, int *width, int *height );

// Load raw image data from PNG image.
void LoadPNG( const char *filename, byte **data, int *width, int *height );

// decode ahead on worker threads (tr_image_predecode.cpp)
void R_PredecodeBegin( void );
void R_PredecodeHint( const char *name );
void R_PredecodeEnd( void );
void R_PredecodeReset( qboolean stopThreads );
qboolean R_PredecodeTake( const char *filename, byte **pic, int *width, int *height );
qboolean R_JPGPeek( const byte *file, int len, int *width, int *height );
qboolean R_JPGDecodeInto( const byte *file, int len, byte *out, int width, int height );
qboolean R_PNGPeek( const byte *file, int len, int *width, int *height );
qboolean R_PNGDecodeInto( const byte *file, int len, byte *out, int width, int height );
void R_PredecodeShaderText( const char *text, void (*image)( const char *name ) );
void R_PredecodeListBegin( const char *name, void (*image)( const char *name ) );
void R_PredecodeListEnd( qboolean save );
void R_PredecodeNote( const char *name, int arg );
typedef struct { int v[4]; } predecodePrep_t;
void R_PredecodeSetPrepare( qboolean (*arg)( const char *name, int arg, predecodePrep_t *in ),
	void *(*prepare)( const char *file, const byte *pic, int width, int height, const predecodePrep_t *in ) );
void *R_PredecodeTakePrepared( const byte *pic );
void R_PredecodeForgetPrepared( void );
void R_PredecodeNotePause( qboolean pause );
void R_PredecodeNoteLoaded( const char *name );

struct predecodeBatch_t {
	predecodeBatch_t() { R_PredecodeBegin(); }
	~predecodeBatch_t() { R_PredecodeEnd(); }
};


/*
================================================================================
 Image saving
================================================================================
*/
// Convert raw image data to JPEG format and store in buffer.
size_t RE_SaveJPGToBuffer( byte *buffer, size_t bufSize, int quality, int image_width, int image_height, byte *image_buffer, int padding );

// Save raw image data as JPEG image file.
void RE_SaveJPG( const char * filename, int quality, int image_width, int image_height, byte *image_buffer, int padding );

// Save raw image data as PNG image file.
int RE_SavePNG( const char *filename, byte *buf, size_t width, size_t height, int byteDepth );

/*
================================================================================
 Near plane
================================================================================
*/
#define ZNEAR_CLEARANCE		3.9f	// the view origin is kept 4 units away from solids

// the largest near plane whose corners stay within ZNEAR_CLEARANCE of the view origin
static inline float R_ZNearForFov( float fovX, float fovY )
{
	const float x = tanf( fovX * (float)M_PI / 360.0f );
	const float y = tanf( fovY * (float)M_PI / 360.0f );

	return ZNEAR_CLEARANCE / sqrtf( 1.0f + x * x + y * y );
}

#endif
