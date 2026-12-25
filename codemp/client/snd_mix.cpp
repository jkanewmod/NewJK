/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
Copyright (C) 2000 - 2013, Raven Software, Inc.
Copyright (C) 2001 - 2013, Activision, Inc.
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

// snd_mix.c -- portable code to mix sounds for snd_dma.c

#include "client.h"
#include "snd_local.h"
#include <cstring>
#include <string>
#include <sstream>
#include <map>
#include <memory>
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#define SND_MIX_SSE2
#include <emmintrin.h>
#endif

portable_samplepair_t paintbuffer[PAINTBUFFER_SIZE];
int 	*snd_p, snd_linear_count, snd_vol;
short	*snd_out;



// FIXME: proper fix for that ?
#if !defined(_MSC_VER) || !id386
void S_WriteLinearBlastStereo16 (void)
{
	int		i;
	int		val;

	for (i=0 ; i<snd_linear_count ; i+=2)
	{
		val = snd_p[i]>>8;
		if (val > 0x7fff)
			snd_out[i] = 0x7fff;
		else if (val < (short)0x8000)
			snd_out[i] = (short)0x8000;
		else
			snd_out[i] = val;

		val = snd_p[i+1]>>8;
		if (val > 0x7fff)
			snd_out[i+1] = 0x7fff;
		else if (val < (short)0x8000)
			snd_out[i+1] = (short)0x8000;
		else
			snd_out[i+1] = val;
	}
}
#else
unsigned int uiMMXAvailable = 0;	// leave as 32 bit
__declspec( naked ) void S_WriteLinearBlastStereo16 (void)
{
	__asm {

 push edi
 push ebx

 mov ecx,ds:dword ptr[snd_linear_count]		// snd_linear_count is always even at this point, but not nec. mult of 4
 mov ebx,ds:dword ptr[snd_p]
 mov edi,ds:dword ptr[snd_out]

 cmp		[uiMMXAvailable], dword ptr 0
 je			NoMMX

// writes 8 items (128 bits) per loop pass...
//
 cmp		ecx,8
 jb			NoMMX

LWLBLoopTop_MMX:

 movq		mm1,[-8+ebx+ecx*4]
 movq		mm0,[-16+ebx+ecx*4]
 movq		mm3,[-24+ebx+ecx*4]
 movq		mm2,[-32+ebx+ecx*4]
 psrad		mm0,8
 psrad		mm1,8
 psrad		mm2,8
 psrad		mm3,8
 packssdw	mm0,mm1
 packssdw	mm2,mm3
 movq		[-8+edi+ecx*2],mm0
 movq		[-16+edi+ecx*2],mm2

 sub		ecx,8
 cmp		ecx,8
 jae		LWLBLoopTop_MMX

 emms

 // now deal with any remaining count...
 //
 jecxz		LExit

NoMMX:

// writes 2 items (32 bits) per loop pass...
//
LWLBLoopTop:
 mov eax,ds:dword ptr[-8+ebx+ecx*4]
 sar eax,8
 cmp eax,07FFFh
 jg LClampHigh
 cmp eax,0FFFF8000h
 jnl LClampDone
 mov eax,0FFFF8000h
 jmp LClampDone
LClampHigh:
 mov eax,07FFFh
LClampDone:
 mov edx,ds:dword ptr[-4+ebx+ecx*4]
 sar edx,8
 cmp edx,07FFFh
 jg LClampHigh2
 cmp edx,0FFFF8000h
 jnl LClampDone2
 mov edx,0FFFF8000h
 jmp LClampDone2
LClampHigh2:
 mov edx,07FFFh
LClampDone2:
 shl edx,16
 and eax,0FFFFh
 or edx,eax
 mov ds:dword ptr[-4+edi+ecx*2],edx

 sub ecx,2
 jnz LWLBLoopTop

LExit:
 pop ebx
 pop edi
 ret
	}
}

#endif


void S_TransferStereo16 (unsigned long *pbuf, int endtime)
{
	int		lpos;
	int		ls_paintedtime;

	snd_p = (int *) paintbuffer;
	ls_paintedtime = s_paintedtime;

	while (ls_paintedtime < endtime)
	{
	// handle recirculating buffer issues
		lpos = ls_paintedtime & ((dma.samples>>1)-1);

		snd_out = (short *) pbuf + (lpos<<1);

		snd_linear_count = (dma.samples>>1) - lpos;
		if (ls_paintedtime + snd_linear_count > endtime)
			snd_linear_count = endtime - ls_paintedtime;

		snd_linear_count <<= 1;

	// write a linear blast of samples
		S_WriteLinearBlastStereo16 ();

		snd_p += snd_linear_count;
		ls_paintedtime += (snd_linear_count>>1);

		if( CL_VideoRecording( ) )
		{
			if ( cls.state == CA_ACTIVE || cl_forceavidemo->integer) {
				CL_WriteAVIAudioFrame( (byte *)snd_out, snd_linear_count << 1 );
			}
		}
	}
}

/*
===================
S_TransferPaintBuffer

===================
*/
void S_TransferPaintBuffer(int endtime)
{
	int 	out_idx;
	int 	count;
	int 	out_mask;
	int 	*p;
	int 	step;
	int		val;
	unsigned long *pbuf;

	pbuf = (unsigned long *)dma.buffer;


	if ( s_testsound->integer ) {
		int		i;
		int		count;

		// write a fixed sine wave
		count = (endtime - s_paintedtime);
		for (i=0 ; i<count ; i++)
			paintbuffer[i].left = paintbuffer[i].right = (int)(sin((s_paintedtime+i)*0.1)*20000*256);
	}


	if (dma.samplebits == 16 && dma.channels == 2)
	{	// optimized case
		S_TransferStereo16 (pbuf, endtime);
	}
	else
	{	// general case
		p = (int *) paintbuffer;
		count = (endtime - s_paintedtime) * dma.channels;
		out_mask = dma.samples - 1;
		out_idx = s_paintedtime * dma.channels & out_mask;
		step = 3 - dma.channels;

		if (dma.samplebits == 16)
		{
			short *out = (short *) pbuf;
			while (count--)
			{
				val = *p >> 8;
				p+= step;
				if (val > 0x7fff)
					val = 0x7fff;
				else if (val < (short)0x8000)
					val = (short)0x8000;
				out[out_idx] = (short)val;
				out_idx = (out_idx + 1) & out_mask;
			}
		}
		else if (dma.samplebits == 8)
		{
			unsigned char *out = (unsigned char *) pbuf;
			while (count--)
			{
				val = *p >> 8;
				p+= step;
				if (val > 0x7fff)
					val = 0x7fff;
				else if (val < (short)0x8000)
					val = (short)0x8000;
				out[out_idx] = (short)((val>>8) + 128);
				out_idx = (out_idx + 1) & out_mask;
			}
		}
	}
}


/*
===============================================================================

CHANNEL MIXING

===============================================================================
*/
// adds count samples at the given volumes to dest
static void S_MixSamples( portable_samplepair_t *dest, const short *samples, int count, int leftVol, int rightVol )
{
	int i = 0;

#ifdef SND_MIX_SSE2
	// a volume can exceed 16 bits: it is split in two, sample * vol = ( ( sample * high ) << 15 ) + sample * low
	const __m128i zero = _mm_setzero_si128();
	const __m128i low = _mm_setr_epi16( leftVol & 0x7fff, 0, rightVol & 0x7fff, 0, leftVol & 0x7fff, 0, rightVol & 0x7fff, 0 );
	const int leftHigh = leftVol >> 15, rightHigh = rightVol >> 15;

	if ( leftHigh == (short)leftHigh && rightHigh == (short)rightHigh )
	{
		const __m128i high = _mm_setr_epi16( leftHigh, 0, rightHigh, 0, leftHigh, 0, rightHigh, 0 );
		const bool useHigh = leftHigh || rightHigh;

		for ( ; i + 4 <= count ; i += 4 )
		{
			const __m128i s = _mm_unpacklo_epi16( _mm_loadl_epi64( (const __m128i *)( samples + i ) ), zero );
			const __m128i s0 = _mm_unpacklo_epi32( s, s ), s1 = _mm_unpackhi_epi32( s, s );
			__m128i v0 = _mm_madd_epi16( s0, low ), v1 = _mm_madd_epi16( s1, low );
			__m128i *out = (__m128i *)( dest + i );

			if ( useHigh )
			{
				v0 = _mm_add_epi32( v0, _mm_slli_epi32( _mm_madd_epi16( s0, high ), 15 ) );
				v1 = _mm_add_epi32( v1, _mm_slli_epi32( _mm_madd_epi16( s1, high ), 15 ) );
			}
			_mm_storeu_si128( out, _mm_add_epi32( _mm_loadu_si128( out ), _mm_srai_epi32( v0, 8 ) ) );
			_mm_storeu_si128( out + 1, _mm_add_epi32( _mm_loadu_si128( out + 1 ), _mm_srai_epi32( v1, 8 ) ) );
		}
	}
#endif
	for ( ; i < count ; i++ )
	{
		dest[i].left += ( samples[i] * leftVol ) >> 8;
		dest[i].right += ( samples[i] * rightVol ) >> 8;
	}
}

static void S_PaintChannelFrom16( channel_t *ch, const sfx_t *sfx, int count, int sampleOffset, int bufferOffset, portable_samplepair_t *dest )
{
	portable_samplepair_t	*pSamplesDest;
	int iData;
	float ofst = sampleOffset;

	int iLeftVol	= ch->leftvol  * snd_vol;
	int iRightVol	= ch->rightvol * snd_vol;

	pSamplesDest	= &dest[ bufferOffset ];

	if ( !( ch->doppler && ch->dopplerScale > 1 ) )
	{
		S_MixSamples( pSamplesDest, sfx->pSoundData + sampleOffset, Q_min( count, sfx->iSoundLengthInSamples - sampleOffset ), iLeftVol, iRightVol );
		return;
	}

	for ( int i=0 ; i<count ; i++ )
	{
		// a doppler-scaled read reaches the sound's end before count does
		if ( (int)ofst >= sfx->iSoundLengthInSamples ) {
			break;
		}
		iData = sfx->pSoundData[ (int)ofst ];

		pSamplesDest[i].left  += (iData * iLeftVol )>>8;
		pSamplesDest[i].right += (iData * iRightVol)>>8;
		ofst += 1 * ch->dopplerScale;
	}
}


void S_PaintChannelFromMP3( channel_t *ch, const sfx_t *sc, int count, int sampleOffset, int bufferOffset, portable_samplepair_t *dest )
{
	static short tempMP3Buffer[PAINTBUFFER_SIZE];

	MP3Stream_GetSamples( ch, sampleOffset, count, tempMP3Buffer, qfalse );	// qfalse = not stereo

	S_MixSamples( &dest[ bufferOffset ], tempMP3Buffer, count, ch->leftvol * snd_vol, ch->rightvol * snd_vol );
}


// subroutinised to save code dup (called twice)	-ste
//
void ChannelPaint(channel_t *ch, sfx_t *sc, int count, int sampleOffset, int bufferOffset, portable_samplepair_t *dest)
{
	switch (sc->eSoundCompressionMethod)
	{
		case ct_16:

			S_PaintChannelFrom16		(ch, sc, count, sampleOffset, bufferOffset, dest);
			break;

		case ct_MP3:

			S_PaintChannelFromMP3		(ch, sc, count, sampleOffset, bufferOffset, dest);
			break;

		default:

			assert(0);	// debug aid, ignored in release. FIXME: Should we ERR_DROP here for badness-catch?
			break;
	}
}

std::unique_ptr<char[]> GetKeyValue(const char *input, const char *key) {
	assert(VALIDSTRING(key));
	if (!VALIDSTRING(input))
		return nullptr;

	std::istringstream iss(input);
	std::string token;
	while (std::getline(iss, token, ' ')) {
		size_t pos = token.find('=');
		if (pos == std::string::npos || pos == token.length() - 1)
			continue;

		if (token.substr(0, pos) == key) {
			std::string valueStr = token.substr(pos + 1);
			std::unique_ptr<char[]> value(new char[valueStr.length() + 1]);
			std::strcpy(value.get(), valueStr.c_str());
			return value;
		}
	}
	return nullptr;
}

// table is painted from *paintedtime to endtime into dest; muted zeroes every volume; transferToDma = the speaker
// paint (music, the test tone, the output mute, the DMA buffer and the AVI audio)
static void S_FadePaintBuffer( int count );

void S_PaintChannelsCore( channel_t *table, int *paintedtime, int endtime, portable_samplepair_t *dest, qboolean muted, qboolean transferToDma ) {
	int 	i;
	int 	end;
	channel_t *ch;
	sfx_t	*sc;
	int		ltime, count;
	int		sampleOffset;
	int	normal_vol,voice_vol,announcer_vol;

	snd_vol = normal_vol = (s_volume->value*s_volumeMaster->value)*256;
	voice_vol  = (int)((s_volumeVoice->value*s_volumeMaster->value)*256);
	if (s_volumeAnnouncer->string[0])
		announcer_vol  = (int)((s_volumeAnnouncer->value*s_volumeMaster->value)*256);
	else // null string = copy s_volume
		announcer_vol  = (int)((s_volume->value*s_volumeMaster->value)*256);

	static float weapon_vol_static = 128.0f, weapon_vol_local_static = 128.0f;

	static char weaponVolumeCvar[MAX_STRING_CHARS] = { 0 };
	if (!weaponVolumeCvar[0] || strcmp(weaponVolumeCvar, s_volumeWeapon->string)) {
		if (s_volumeWeapon->string[0])
			Q_strncpyz(weaponVolumeCvar, s_volumeWeapon->string, sizeof(weaponVolumeCvar));
		else // null string = copy s_volume
			Q_strncpyz(weaponVolumeCvar, s_volume->string, sizeof(weaponVolumeCvar));

		auto self_ptr = GetKeyValue(weaponVolumeCvar, "self"), other_ptr = GetKeyValue(weaponVolumeCvar, "other");
		const char *self = self_ptr ? self_ptr.get() : nullptr, *other = other_ptr ? other_ptr.get() : nullptr;

		if (!self && !other)
			self = other = weaponVolumeCvar;
		else if (!self)
			self = other;
		else if (!other)
			other = self;

		weapon_vol_local_static = atof(self) * 256;
		weapon_vol_static = atof(other) * 256;
	}

	int weapon_vol = (int)(weapon_vol_static * s_volumeMaster->value), weapon_vol_local = (int)(weapon_vol_local_static * s_volumeMaster->value);
	if ( !transferToDma ) {
		/*
			capture: the classes keep their ratios, the loudest at a fixed level with headroom (a full-scale mix clips
			in fights); the listening level (s_volumeMaster, and how high all classes are set) does not apply
		*/
		const float ref = 0.15f * 256;
		const float n = s_volume->value, v = s_volumeVoice->value, a = s_volumeAnnouncer->string[0] ? s_volumeAnnouncer->value : n;
		const float w = weapon_vol_static / 256.0f, wl = weapon_vol_local_static / 256.0f;
		const float top = Q_max( Q_max( n, v ), Q_max( a, Q_max( w, wl ) ) );

		if ( top <= 0.0f ) {
			snd_vol = normal_vol = voice_vol = announcer_vol = weapon_vol = weapon_vol_local = (int)ref;
		} else {
			snd_vol = normal_vol = (int)( n / top * ref );
			voice_vol = (int)( v / top * ref );
			announcer_vol = (int)( a / top * ref );
			weapon_vol = (int)( w / top * ref );
			weapon_vol_local = (int)( wl / top * ref );
		}
	}
	if (muted)
		snd_vol = normal_vol = voice_vol = announcer_vol = weapon_vol = weapon_vol_local = 0;

//Com_Printf ("%i to %i\n", *paintedtime, endtime);
	while ( *paintedtime < endtime ) {
		const int painted = *paintedtime;

		// if paintbuffer is smaller than DMA buffer
		// we may need to fill it multiple times
		end = endtime;
		if ( endtime - painted > PAINTBUFFER_SIZE ) {
			end = painted + PAINTBUFFER_SIZE;
		}

		// clear the paint buffer to either music or zeros
		if ( !transferToDma ) {
			memset(dest, 0, (end - painted) * sizeof(portable_samplepair_t));
		} else if ( s_rawend < painted ) {
			if ( s_rawend ) {
				//Com_DPrintf ("background sound underrun\n");
			}
			memset(paintbuffer, 0, (end - painted) * sizeof(portable_samplepair_t));
		} else {
			// copy from the streaming sound source
			int		s;
			int		stop;

			stop = (end < s_rawend) ? end : s_rawend;

			for ( i = painted ; i < stop ; i++ ) {
				s = i&(MAX_RAW_SAMPLES-1);
				paintbuffer[i-painted] = s_rawsamples[s];
			}
//		if (i != end)
//			Com_Printf ("partial stream\n");
//		else
//			Com_Printf ("full stream\n");
			for ( ; i < end ; i++ ) {
				paintbuffer[i-painted].left =
				paintbuffer[i-painted].right = 0;
			}
		}

		// paint in the channels.
		ch = table;
		for ( i = 0; i < MAX_CHANNELS ; i++, ch++ ) {
			if ( !ch->thesfx || (ch->leftvol<0.25 && ch->rightvol<0.25 )) {
				continue;
			}
			if ( !transferToDma && !ch->thesfx->bInMemory ) {
				continue;	// the capture table outlived the sound's data
			}

			if (ch->entchannel == CHAN_VOICE || ch->entchannel == CHAN_VOICE_ATTEN || ch->entchannel == CHAN_VOICE_GLOBAL) {
				snd_vol = voice_vol;
			}
			else if (ch->entchannel == CHAN_ANNOUNCER || ch->entchannel == CHAN_ANNOUNCER2 || ch->entchannel == CHAN_ANNOUNCER3 ||
				ch->entchannel == CHAN_ANNOUNCERLEFT || ch->entchannel == CHAN_ANNOUNCERRIGHT) {
				snd_vol = announcer_vol;
			}
			else if (ch->entchannel == CHAN_SPECIAL1) {
				float specialVolume = normal_vol;
				specialVolume *= 4;
				snd_vol = specialVolume;
			}
			else if (ch->entchannel == CHAN_WEAPON || ch->entchannel == CHAN_AUTO_WEAPON) {
				snd_vol = weapon_vol;
			}
			else if (ch->entchannel == CHAN_WEAPON_LOCAL || ch->entchannel == CHAN_AUTO_WEAPON_LOCAL) {
				snd_vol = weapon_vol_local;
			}
			else {
				snd_vol = normal_vol;
			}

			ltime = painted;
			sc = ch->thesfx;

			// we might have to make 2 passes if it is
			//	a looping sound effect and the end of
			//	the sameple is hit...
			//
			do
			{
				if (ch->loopSound) {
					sampleOffset = ltime % sc->iSoundLengthInSamples;
				} else {
					sampleOffset = ltime - ch->startSample;
				}

				count = end - ltime;
				if ( sampleOffset + count > sc->iSoundLengthInSamples ) {
					count = sc->iSoundLengthInSamples - sampleOffset;
				}

				if ( count > 0 ) {
					ChannelPaint(ch, sc, count, sampleOffset, ltime - painted, dest);
					ltime += count;
				}
			} while ( ltime < end && ch->loopSound );
		}
/* temprem
		// paint in the looped channels.
		ch = loop_channels;
		for ( i = 0; i < numLoopChannels ; i++, ch++ ) {
			if ( !ch->thesfx || (!ch->leftvol && !ch->rightvol )) {
				continue;
			}

			{

				ltime = s_paintedtime;
				sc = ch->thesfx;

				if (sc->soundData==NULL || sc->soundLength==0) {
					continue;
				}
				// we might have to make two passes if it
				// is a looping sound effect and the end of
				// the sample is hit
				do {
					sampleOffset = (ltime % sc->soundLength);

					count = end - ltime;
					if ( sampleOffset + count > sc->soundLength ) {
						count = sc->soundLength - sampleOffset;
					}

					if ( count > 0 )
					{
						ChannelPaint(ch, sc, count, sampleOffset, ltime - s_paintedtime);
						ltime += count;
					}

				} while ( ltime < end);
			}
		}
*/
		if ( transferToDma ) {
			if ( CL_CaptureMuteSpeakers() ) {
				Com_Memset( paintbuffer, 0, ( end - painted ) * sizeof( paintbuffer[0] ) );
			}
			S_FadePaintBuffer( end - painted );
			// transfer out according to DMA format
			S_TransferPaintBuffer( end );
		}
		*paintedtime = end;
	}
}

#define SFADE_SECONDS 0.3f
#define SFADE_SILENCE ( 64 << 8 )

static float fadeGain = 1.0f, fadeTarget = 1.0f;
static int fadeInTime;

void S_Fade( soundFade_t fade ) {
	if ( fade == SFADE_IN ) {
		fadeGain = 0.0f;
		fadeInTime = Sys_Milliseconds();
	} else if ( fade == SFADE_NONE ) {
		fadeGain = 1.0f;
	}
	fadeTarget = ( fade == SFADE_OUT ) ? 0.0f : 1.0f;
}

static void S_StepFade( float seconds ) {
	if ( fadeGain < fadeTarget ) {
		fadeGain = Q_min( fadeTarget, fadeGain + seconds / SFADE_SECONDS );
	} else if ( fadeGain > fadeTarget ) {
		fadeGain = Q_max( fadeTarget, fadeGain - seconds / SFADE_SECONDS );
	}
}

static void S_FadePaintBuffer( int count ) {
	const float step = 1.0f / dma.speed;
	qboolean waiting;
	int i;

	if ( fadeGain == 1.0f && fadeTarget == 1.0f ) {
		return;
	}
	// a fade in starts with the first sound, music may take a moment
	waiting = (qboolean)( fadeGain == 0.0f && fadeTarget == 1.0f && Sys_Milliseconds() - fadeInTime < 500 );
	for ( i = 0; i < count; i++ ) {
		if ( waiting && abs( paintbuffer[i].left ) < SFADE_SILENCE && abs( paintbuffer[i].right ) < SFADE_SILENCE ) {
			continue;
		}
		waiting = qfalse;
		S_StepFade( step );
		paintbuffer[i].left = (int)( paintbuffer[i].left * fadeGain );
		paintbuffer[i].right = (int)( paintbuffer[i].right * fadeGain );
	}
}

#ifdef USE_OPENAL
void S_AL_UpdateFade( qboolean muted ) {
	static float applied = 1.0f;
	static int lastTime;
	const int now = Sys_Milliseconds();

	S_StepFade( Com_Clampi( 0, 50, now - lastTime ) * 0.001f );
	lastTime = now;
	if ( muted ) {
		applied = -1.0f;	// unmuting sets the gain to 1
	} else if ( applied != fadeGain ) {
		applied = fadeGain;
		alListenerf( AL_GAIN, fadeGain );
	}
}
#endif

void S_PaintChannels( int endtime ) {
	S_PaintChannelsCore( s_channels, &s_paintedtime, endtime, paintbuffer, (qboolean)( s_mute->integer
		|| (com_minimized->integer && !s_unfocused->integer) || (com_unfocused->integer && !s_unfocused->integer) ), qtrue );
}
