/*
===========================================================================
Copyright (C) 1999 - 2005, Id Software, Inc.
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

// cl_scrn.c -- master for refresh, status bar, console, chat, notify, etc

#include "client.h"
#include "cl_uiapi.h"

extern console_t con;
qboolean	scr_initialized;		// ready to draw

cvar_t		*cl_timegraph;
cvar_t		*cl_debuggraph;
cvar_t		*cl_graphheight;
cvar_t		*cl_graphscale;
cvar_t		*cl_graphshift;

/*
================
SCR_DrawNamedPic

Coordinates are 640*480 virtual values
=================
*/
void SCR_DrawNamedPic( float x, float y, float width, float height, const char *picname ) {
	qhandle_t	hShader;

	assert( width != 0 );

	hShader = re->RegisterShader( picname );
	re->DrawStretchPic( x, y, width, height, 0, 0, 1, 1, hShader );
}


/*
================
SCR_FillRect

Coordinates are 640*480 virtual values
=================
*/
void SCR_FillRect( float x, float y, float width, float height, const float *color ) {
	re->SetColor( color );

	re->DrawStretchPic( x, y, width, height, 0, 0, 0, 0, cls.whiteShader );

	re->SetColor( NULL );
}


/*
================
SCR_DrawPic

Coordinates are 640*480 virtual values
=================
*/
void SCR_DrawPic( float x, float y, float width, float height, qhandle_t hShader ) {
	re->DrawStretchPic( x, y, width, height, 0, 0, 1, 1, hShader );
}

static void GetHunRowCol(int ch, int &row, int &col, float &coef) {
	switch (ch) {
	case 213/*'Õ'*/:
		col = 0;
		row = 0;
		coef = 0.5f;
		return;
	case 245/*'õ'*/:
		col = 0;
		row = 1;
		coef = 0.5f;
		return;
	case 219/*'Û'*/:
		col = 1;
		row = 0;
		coef = 0.5f;
		return;
	case 251/*'û'*/:
		col = 1;
		row = 1;
		coef = 0.5f;
		return;
	default:
		assert(qfalse);
		row = ch >> 4;
		col = ch & 15;
		coef = 0.0625f;
		return;
	}
}

static qhandle_t GetCharSetShader(bool forceDefaultFont, int preferredFont, bool small, int ch, int &row, int &col, float &coef) {
	int fontNum = forceDefaultFont ? 0 : !!preferredFont;

	int hun = !!(cg_languageFix && Q_stristrWord(cg_languageFix->string, "hu") && (ch == 213/*'Õ'*/ || ch == 245/*'õ'*/ || ch == 219/*'Û'*/ || ch == 251/*'û'*/));
	qhandle_t handle = cls.consoleFonts[fontNum][(int)small][hun];
	if (hun) {
		if (handle) {
			GetHunRowCol(ch, row, col, coef);
		}
		else if (small) {
			handle = cls.consoleFonts[fontNum][0][1];
			if (handle)
				GetHunRowCol(ch, row, col, coef);
		}
		if (!handle)
			hun = false;
	}

	if (!handle && small)
		handle = cls.consoleFonts[fontNum][0][0];

	if (!handle)
		handle = cls.consoleFonts[0][0][0];

	if (!hun) {
		row = ch >> 4;
		col = ch & 15;
		coef = 0.0625f;
	}

	return handle;
}

/*
** SCR_DrawChar
** chars are drawn at 640*480 virtual screen size
*/
static void SCR_DrawChar( int x, int y, float size, int ch ) {
	int row, col;
	float frow, fcol;
	float	ax, ay, aw, ah;

	ch &= 255;

	if ( ch == ' ' ) {
		return;
	}

	if ( y < -size ) {
		return;
	}

	ax = x;
	ay = y;
	aw = size;
	ah = size;

	float coef;
	qhandle_t shader = GetCharSetShader(true, 0, false, ch, row, col, coef);

	frow = row*coef;
	fcol = col*coef;
	size = coef*0.5f;
	float size2 = coef;

	re->DrawStretchPic( ax, ay, aw, ah,
					   fcol, frow,
					   fcol + size, frow + size2,
					shader);
}
void SCR_DrawChar2(float x, float y, float width, float height, int ch) {
	int row, col;
	float frow, fcol;
	float ax, ay, aw, ah;
	float size, size2;

	ch &= 255;

	if (ch == ' ') {
		return;
	}

	ax = x;
	ay = y;
	aw = width;
	ah = height;

	float coef;
	qhandle_t shader = GetCharSetShader(true, 0, false, ch, row, col, coef);

	frow = row * coef;
	fcol = col * coef;
	size = coef*0.5f;
	size2 = coef;

	re->DrawStretchPic(ax, ay, aw, ah,
		fcol, frow,
		fcol + size, frow + size2,
		shader);
}

/*
** SCR_DrawSmallChar
** small chars are drawn at native screen resolution
*/
void SCR_DrawSmallChar( int x, int y, int ch ) {
	int row, col;
	float frow, fcol;
	float size;

	ch &= 255;

	if ( ch == ' ' ) {
		return;
	}

	if ( y < -SMALLCHAR_HEIGHT ) {
		return;
	}

	float coef;
	qhandle_t shader = GetCharSetShader(false, cl_consoleFont->integer, !!(cl_consoleFontSize && cl_consoleFontSize->integer < SMALLCHAR_DEFAULT_WIDTH), ch, row, col, coef);

	frow = row*coef;
	fcol = col* coef;

	size = coef*0.5f;
//	size = 0.0625;

	float size2 = coef;

	re->DrawStretchPic( x * con.xadjust, y * con.yadjust,
						SMALLCHAR_WIDTH * con.xadjust, SMALLCHAR_HEIGHT * con.yadjust,
					   fcol, frow,
					   fcol + size, frow + size2,
						shader);
}

// console font at fractional position and size, for animated text
void SCR_DrawSmallCharF( float x, float y, float w, float h, int ch ) {
	int row, col;
	float coef;
	ch &= 255;
	if ( ch == ' ' )
		return;
	qhandle_t shader = GetCharSetShader(false, cl_consoleFont->integer, !!(cl_consoleFontSize && cl_consoleFontSize->integer < SMALLCHAR_DEFAULT_WIDTH), ch, row, col, coef);
	float frow = row * coef, fcol = col * coef;
	re->DrawStretchPic( x * con.xadjust, y * con.yadjust, w * con.xadjust, h * con.yadjust, fcol, frow, fcol + coef * 0.5f, frow + coef, shader );
}

void SCR_DrawSmallChar_ConsoleNotify(int x, int y, int ch) {
	int row, col;
	float frow, fcol;
	float size;

	ch &= 255;

	if (ch == ' ') {
		return;
	}

	if (y < -SMALLCHAR_NOTIFY_HEIGHT) {
		return;
	}

	float coef;
	qhandle_t shader = GetCharSetShader(false, cl_topLeftFont->integer, !!(cl_topLeftFontSize && cl_topLeftFontSize->integer < SMALLCHAR_DEFAULT_WIDTH), ch, row, col, coef);

	frow = row * coef;
	fcol = col * coef;

	size = coef*0.5f;
	//	size = 0.0625;

	float size2 = coef;

	re->DrawStretchPic(x * con.xadjust, y * con.yadjust,
		SMALLCHAR_NOTIFY_WIDTH * con.xadjust, SMALLCHAR_NOTIFY_HEIGHT * con.yadjust,
		fcol, frow,
		fcol + size, frow + size2,
		shader);
}


/*
==================
SCR_DrawBigString[Color]

Draws a multi-colored string with a drop shadow, optionally forcing
to a fixed color.

Coordinates are at 640 by 480 virtual resolution
==================
*/
void SCR_DrawStringExt( int x, int y, float size, const char *string, float *setColor, qboolean forceColor, qboolean noColorEscape ) {
	vec4_t		color;
	const char	*s;
	int			xx;

	// draw the drop shadow
	color[0] = color[1] = color[2] = 0;
	color[3] = setColor[3];
	re->SetColor( color );
	s = string;
	xx = x;
	while ( *s ) {
		if ( Q_IsColorString( s ) ) {
			s += 2;
			continue;
		}
		SCR_DrawChar( xx+2, y+2, size, *s );
		xx += size;
		s++;
	}


	// draw the colored text
	s = string;
	xx = x;
	re->SetColor( setColor );
	while ( *s ) {
		if ( Q_IsColorString( s ) ) {
			if ( !forceColor ) {
				Com_Memcpy( color, g_color_table[ColorIndex(*(s+1))], sizeof( color ) );
				color[3] = setColor[3];
				re->SetColor( color );
			}
			s += 2;
			continue;
		}
		SCR_DrawChar( xx, y, size, *s );
		xx += size;
		s++;
	}
	re->SetColor( NULL );
}

void SCR_DrawStringExt2(float x, float y, float charWidth, float charHeight, const char *string, float *setColor, qboolean forceColor, qboolean noColorEscape) {
	noColorEscape = qfalse;
	vec4_t		color;
	const char	*s;
	float		xx;

	// draw the drop shadow
	color[0] = color[1] = color[2] = 0;
	color[3] = setColor[3];
	re->SetColor(color);
	s = string;
	xx = x;
	while (*s) {
		if (Q_IsColorString(s)) {
			s += 2;
			continue;
		}
		SCR_DrawChar2(xx + 2, y + 2, charWidth, charHeight, *s);
		xx += charWidth;
		s++;
	}


	// draw the colored text
	s = string;
	xx = x;
	re->SetColor(setColor);
	while (*s) {
		if (Q_IsColorString(s)) {
			if (!forceColor) {
				Com_Memcpy(color, g_color_table[ColorIndex(*(s + 1))], sizeof(color));
				color[3] = setColor[3];
				re->SetColor(color);
			}
			if (!noColorEscape) {
				s += 2;
				continue;
			}
		}
		SCR_DrawChar2(xx, y, charWidth, charHeight, *s);
		xx += charWidth;
		s++;
	}
	re->SetColor(NULL);
}


void SCR_DrawBigString( int x, int y, const char *s, float alpha, qboolean noColorEscape ) {
	float	color[4];

	color[0] = color[1] = color[2] = 1.0;
	color[3] = alpha;
	SCR_DrawStringExt( x, y, BIGCHAR_WIDTH, s, color, qfalse, noColorEscape );
}

void SCR_DrawBigStringColor( int x, int y, const char *s, vec4_t color, qboolean noColorEscape ) {
	SCR_DrawStringExt( x, y, BIGCHAR_WIDTH, s, color, qtrue, noColorEscape );
}


/*
==================
SCR_DrawSmallString[Color]

Draws a multi-colored string with a drop shadow, optionally forcing
to a fixed color.

Coordinates are at 640 by 480 virtual resolution
==================
*/
void SCR_DrawSmallStringExt( int x, int y, const char *string, float *setColor, qboolean forceColor, qboolean noColorEscape ) {
	vec4_t		color;
	const char	*s;
	int			xx;

	// draw the colored text
	s = string;
	xx = x;
	re->SetColor( setColor );
	while ( *s ) {
		if ( Q_IsColorString( s ) ) {
			if ( !forceColor ) {
				Com_Memcpy( color, g_color_table[ColorIndex(*(s+1))], sizeof( color ) );
				color[3] = setColor[3];
				re->SetColor( color );
			}
			s += 2;
			continue;
		}
		SCR_DrawSmallChar( xx, y, *s );
		xx += SMALLCHAR_WIDTH;
		s++;
	}
	re->SetColor( NULL );
}



/*
** SCR_Strlen -- skips color escape codes
*/
int SCR_Strlen( const char *str ) {
	const char *s = str;
	int count = 0;

	while ( *s ) {
		if ( Q_IsColorString( s ) ) {
			s += 2;
		} else {
			count++;
			s++;
		}
	}

	return count;
}

/*
** SCR_GetBigStringWidth
*/
int	SCR_GetBigStringWidth( const char *str ) {
	return SCR_Strlen( str ) * BIGCHAR_WIDTH;
}


//===============================================================================

/*
=================
SCR_DrawDemoRecording
=================
*/
void SCR_DrawDemoRecording( void ) {
	char	string[1024];
	int		pos;

	if ( !clc.demorecording ) {
		return;
	}
	if ( clc.spDemoRecording ) {
		return;
	}
	if (!cl_drawRecording->integer) {
		return;
	}

	pos = FS_FTell( clc.demofile );
	Com_sprintf( string, sizeof(string), "RECORDING %s: %ik", clc.demoName, pos / 1024 );

	SCR_DrawStringExt( 320 - strlen( string ) * 4, 20, 8, string, g_color_table[7], qtrue, qfalse );
}


/*
===============================================================================

DEBUG GRAPH

===============================================================================
*/

typedef struct graphsamp_s {
	float	value;
	int		color;
} graphsamp_t;

static	int			current;
static	graphsamp_t	values[1024];

/*
==============
SCR_DebugGraph
==============
*/
void SCR_DebugGraph (float value, int color)
{
	values[current&1023].value = value;
	values[current&1023].color = color;
	current++;
}

/*
==============
SCR_DrawDebugGraph
==============
*/
void SCR_DrawDebugGraph (void)
{
	int		a, x, y, w, i, h;
	float	v;

	//
	// draw the graph
	//
	w = 640;
	x = 0;
	y = 480;
	re->SetColor( g_color_table[0] );
	re->DrawStretchPic(x, y - cl_graphheight->integer,
		w, cl_graphheight->integer, 0, 0, 0, 0, cls.whiteShader );
	re->SetColor( NULL );

	for (a=0 ; a<w ; a++)
	{
		i = (current-1-a+1024) & 1023;
		v = values[i].value;
		v = v * cl_graphscale->integer + cl_graphshift->integer;

		if (v < 0)
			v += cl_graphheight->integer * (1+(int)(-v / cl_graphheight->integer));
		h = (int)v % cl_graphheight->integer;
		re->DrawStretchPic( x+w-1-a, y - h, 1, h, 0, 0, 0, 0, cls.whiteShader );
	}
}

//=============================================================================

/*
==================
SCR_Init
==================
*/
void SCR_Init( void ) {
	cl_timegraph = Cvar_Get ("timegraph", "0", CVAR_CHEAT);
	cl_debuggraph = Cvar_Get ("debuggraph", "0", CVAR_CHEAT);
	cl_graphheight = Cvar_Get ("graphheight", "32", CVAR_CHEAT);
	cl_graphscale = Cvar_Get ("graphscale", "1", CVAR_CHEAT);
	cl_graphshift = Cvar_Get ("graphshift", "0", CVAR_CHEAT);

	scr_initialized = qtrue;
}


//=======================================================

/*
==================
SCR_DrawScreenField

This will be called twice if rendering in stereo mode
==================
*/
void SCR_DrawScreenField( stereoFrame_t stereoFrame ) {
	re->BeginFrame( stereoFrame );

	qboolean uiFullscreen = (qboolean)(cls.uiStarted && UIVM_IsFullscreen());

	if ( !cls.uiStarted ) {
		Com_DPrintf("draw screen without UI loaded\n");
		return;
	}

	// if the menu is going to cover the entire screen, we
	// don't need to render anything under it
	//actually, yes you do, unless you want clients to cycle out their reliable
	//commands from sitting in the menu. -rww
	if ( (cls.uiStarted && !uiFullscreen) || (!(cls.framecount&7) && cls.state == CA_ACTIVE) ) {
		switch( cls.state ) {
		default:
			Com_Error( ERR_FATAL, "SCR_DrawScreenField: bad cls.state" );
			break;
		case CA_CINEMATIC:
			SCR_DrawCinematic();
			break;
		case CA_DISCONNECTED:
			// force menu up
			S_StopAllSounds();
			UIVM_SetActiveMenu( UIMENU_MAIN );
			break;
		case CA_CONNECTING:
		case CA_CHALLENGING:
		case CA_CONNECTED:
			// connecting clients will only show the connection dialog
			// refresh to update the time
			UIVM_Refresh( cls.realtime );
			UIVM_DrawConnectScreen( qfalse );
			break;
		case CA_LOADING:
		case CA_PRIMED:
			// draw the game information screen and loading progress
			CL_CGameRendering( stereoFrame );

			// also draw the connection information, so it doesn't
			// flash away too briefly on local or lan games
			// refresh to update the time
			UIVM_Refresh( cls.realtime );
			UIVM_DrawConnectScreen( qtrue );
			break;
		case CA_ACTIVE:
			CL_CGameRendering( stereoFrame );
			SCR_DrawDemoRecording();
			break;
		}
	}

	// the menu draws next
	if ( Key_GetCatcher( ) & KEYCATCH_UI && cls.uiStarted ) {
		UIVM_Refresh( cls.realtime );
	}

	// console draws next
	Con_DrawConsole ();

	// debug graph can be drawn on top of anything
	if ( cl_debuggraph->integer || cl_timegraph->integer || cl_debugMove->integer ) {
		SCR_DrawDebugGraph ();
	}
}

static struct {
	screenFade_t	kind;
	connstate_t		from;		// starts once this state is left
	qboolean		black, started;
	int				slot;		// 1: the load screen's own picture
	int				time, last;
} fade;

#define FADE_MS 175

static qboolean screenShown, loadScreenKept, grabScreen;
static int updating;			// stays set when an error leaves SCR_UpdateScreen

qboolean SCR_Fading( void ) {
	return (qboolean)( fade.kind != FADE_NONE && !fade.black );
}

// a load redraws its screen only now and then: in between, a picture of it is shown
static qboolean SCR_Loading( void ) {
	return (qboolean)( cls.state == CA_LOADING || ( cls.state == CA_CONNECTED && clc.demoplaying ) );
}

void SCR_CancelFade( void ) {
	const qboolean held = (qboolean)( SCR_Fading() && !fade.slot );

	Com_Memset( &fade, 0, sizeof( fade ) );
	if ( held && re && re->ext.HoldFrame ) {
		re->ext.HoldFrame( 0, qfalse );
	}
	if ( loadScreenKept && !SCR_Loading() && cls.state != CA_PRIMED && re && re->ext.HoldFrame ) {
		re->ext.HoldFrame( 1, qfalse );
		loadScreenKept = qfalse;
	}
}

static void SCR_BeginFade( screenFade_t kind, qboolean black ) {
	fade.kind = kind;
	fade.from = cls.state;
	fade.black = black;
	fade.slot = 0;
	fade.started = qfalse;
	fade.time = 0;
	fade.last = Sys_Milliseconds();
}

static void SCR_DrawLoadFade( void );

static qboolean SCR_Unwanted( void ) {
	return (qboolean)( !scr_initialized || CL_FrameHeld() || !re || !re->ext.HoldFrame || !re->ext.DrawHeldFrame
		|| cls.glconfig.stereoEnabled || cl_hiddenWindow->integer || CL_CaptureActive() || CL_VideoRecording() || cl_timedemo->integer );
}

void SCR_FadeFrom( screenFade_t kind ) {
	// already kept, its screen is gone
	if ( fade.kind != FADE_NONE && !fade.started && cls.state != fade.from ) {
		return;
	}
	// in CA_LOADING cgame is still the old one, on cleared client state
	if ( updating || cls.state == CA_LOADING || !cls.uiStarted || !cls.rendererStarted || SCR_Unwanted() ) {
		SCR_CancelFade();
		return;
	}

	if ( !screenShown ) {
		SCR_BeginFade( kind, qtrue );
		return;
	}

	// cgame draws the game as soon as it can
	if ( kind == FADE_GAME ) {
		if ( loadScreenKept ) {
			const qboolean unfinished = (qboolean)( fade.kind != FADE_NONE && fade.started );

			if ( unfinished ) {
				grabScreen = qtrue;
				SCR_DrawLoadFade();
				grabScreen = qfalse;
			} else {
				SCR_CancelFade();
			}
			SCR_BeginFade( kind, qfalse );
			fade.slot = unfinished ? 0 : 1;
		}
		return;
	}

	grabScreen = qtrue;
	SCR_UpdateScreen();
	if ( CL_FrameHeld() ) {
		return;		// cgame took this very frame
	}
	SCR_BeginFade( kind, qfalse );
}

// an error left the current screen: only what is safe to draw again
void CL_FadeFromError( void ) {
	if ( cls.state == CA_LOADING || cls.state == CA_PRIMED ) {
		if ( loadScreenKept && !SCR_Unwanted() ) {
			SCR_CancelFade();
			SCR_BeginFade( FADE_MENU, qfalse );
			fade.slot = 1;
		}
	} else if ( cls.state > CA_DISCONNECTED && ( cls.state != CA_ACTIVE || cls.cgameStarted ) ) {
		SCR_FadeFrom( FADE_MENU );
	}
}

static void SCR_DrawFade( void ) {
	const int now = Sys_Milliseconds();
	float alpha;

	if ( !screenShown && cls.state != CA_CINEMATIC ) {
		screenShown = qtrue;
		if ( fade.kind == FADE_NONE && cls.state == CA_DISCONNECTED && !cl_hiddenWindow->integer ) {
			SCR_BeginFade( FADE_START, qtrue );
			fade.from = CA_UNINITIALIZED;
		}
	}
	if ( fade.kind == FADE_NONE ) {
		return;
	}
	if ( CL_CaptureActive() || CL_VideoRecording() || cl_timedemo->integer ) {
		SCR_CancelFade();
		return;
	}

	if ( !fade.started ) {
		if ( cls.state == fade.from ) {
			// it was not left after all
			if ( now - fade.last > 1000 && fade.from != CA_PRIMED ) {
				SCR_CancelFade();
			}
			return;
		}
		fade.started = qtrue;
		fade.last = now;
		if ( fade.kind == FADE_MENU ) {
			S_Fade( SFADE_IN );
		}
	}

	// a slow frame doesn't skip ahead
	fade.time += Com_Clampi( 0, 25, now - fade.last );
	fade.last = now;
	alpha = 1.0f - (float)fade.time / FADE_MS;
	if ( alpha <= 0.0f ) {
		SCR_CancelFade();
	} else if ( fade.black ) {
		const vec4_t color = { 0.0f, 0.0f, 0.0f, alpha };
		SCR_FillRect( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, color );
	} else if ( !re->ext.DrawHeldFrame( fade.slot, alpha ) ) {
		SCR_CancelFade();
	}
}

static void SCR_DrawLoadFade( void ) {
	updating = 1;
	re->BeginFrame( STEREO_CENTER );
	if ( re->ext.DrawHeldFrame( 1, 1.0f ) ) {
		SCR_DrawFade();
	} else {
		SCR_CancelFade();
	}
	if ( grabScreen ) {
		re->ext.HoldFrame( 0, qtrue );
	}
	re->EndFrame( NULL, NULL );
	updating = 0;
}

// it only moves when stepped
qboolean SCR_LoadFading( void ) {
	return (qboolean)( loadScreenKept && fade.started && !updating && SCR_Loading() );
}

void SCR_StepLoadFade( void ) {
	if ( SCR_LoadFading() && Sys_Milliseconds() - fade.last >= 16 ) {
		SCR_DrawLoadFade();
	}
}

extern void SetAlwaysOnTop(bool cgameStarted);

/*
==================
SCR_UpdateScreen

This is called every frame, and can also be called explicitly to flush
text to the screen.
==================
*/
void SCR_UpdateScreen( void ) {
	const qboolean grab = grabScreen;

	grabScreen = qfalse;	// drawing can throw
	if ( !scr_initialized ) {
		return;				// not initialized yet
	}

	SetAlwaysOnTop(cls.cgameStarted);

	if ( ++updating > 2 ) {
		Com_Error( ERR_FATAL, "SCR_UpdateScreen: recursively called" );
	}
	updating = 1;

	// If there is no VM, there are also no rendering commands issued. Stop the renderer in
	// that case.
	if( cls.uiStarted || com_dedicated->integer )
	{
		// if running in stereo, we need to draw the frame twice
		if ( cls.glconfig.stereoEnabled ) {
			SCR_DrawScreenField( STEREO_LEFT );
			SCR_DrawScreenField( STEREO_RIGHT );
		} else {
			SCR_DrawScreenField( STEREO_CENTER );
		}

		if ( SCR_Loading() && !grab && !SCR_Unwanted() ) {
			re->ext.HoldFrame( 1, qtrue );
			loadScreenKept = qtrue;
		}
		SCR_DrawFade();
		if ( grab && !CL_FrameHeld() ) {
			re->ext.HoldFrame( 0, qtrue );
		}

		if ( com_speeds->integer ) {
			re->EndFrame( &time_frontend, &time_backend );
		} else {
			re->EndFrame( NULL, NULL );
		}
	}

	updating = 0;
}
