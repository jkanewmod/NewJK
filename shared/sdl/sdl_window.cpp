/*
===========================================================================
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

#include <SDL.h>
#include <SDL_syswm.h>
#include <SDL_vulkan.h>					// surface creation and loader entry for the Vulkan backend
#include "qcommon/qcommon.h"
#include "rd-common/tr_types.h"
#include "sys/sys_local.h"
#include "sdl_icon.h"
#include "ui/ui_public.h"
#ifdef _WIN32
#include <windows.h>
#include <ShellScalingApi.h>
#endif

enum rserr_t
{
	RSERR_OK,

	RSERR_INVALID_FULLSCREEN,
	RSERR_INVALID_MODE,

	RSERR_UNKNOWN
};

static SDL_Window *screen = NULL;
static SDL_GLContext opengl_context;
static float displayAspect;
static qboolean blackBarsAspectDiffers;
static qboolean blackBarsActive;

cvar_t *r_sdlDriver;
cvar_t *r_allowSoftwareGL;

// Window cvars
cvar_t	*r_fullscreen = 0;
cvar_t	*r_noborder;
cvar_t	*r_centerWindow;
cvar_t	*r_customwidth;
cvar_t	*r_customheight;
cvar_t	*r_swapInterval;
cvar_t	*r_stereo;
cvar_t	*r_mode;
cvar_t	*r_displayRefresh;
cvar_t	*r_cgameControlsAlwaysOnTop;
cvar_t	*r_alwaysOnTop;
cvar_t	*r_blackBars;
cvar_t	*cl_monitor;

static int monitorApplied = 0;				// the cl_monitor value the window was last placed for

// where the window was when vid_restart destroyed it
static struct {
	qboolean	valid;
	qboolean	windowed;
	int			display;
	int			x, y;
} lastWindow;

// Window surface cvars
cvar_t	*r_stencilbits;
cvar_t	*r_depthbits;
cvar_t	*r_colorbits;
cvar_t	*r_ignorehwgamma;
cvar_t  *r_ext_multisample;

/*
** R_GetModeInfo
*/
typedef struct vidmode_s
{
    const char *description;
    int         width, height;
} vidmode_t;

const vidmode_t r_vidModes[] = {
    { "Mode  0: 320x240",		320,	240 },
    { "Mode  1: 400x300",		400,	300 },
    { "Mode  2: 512x384",		512,	384 },
    { "Mode  3: 640x480",		640,	480 },
    { "Mode  4: 800x600",		800,	600 },
    { "Mode  5: 960x720",		960,	720 },
    { "Mode  6: 1024x768",		1024,	768 },
    { "Mode  7: 1152x864",		1152,	864 },
    { "Mode  8: 1280x1024",		1280,	1024 },
    { "Mode  9: 1600x1200",		1600,	1200 },
    { "Mode 10: 2048x1536",		2048,	1536 },
    { "Mode 11: 856x480 (wide)", 856,	 480 },
    { "Mode 12: 2400x600(surround)",2400,600 }
};
static const int	s_numVidModes = ARRAY_LEN( r_vidModes );

#define R_MODE_FALLBACK (4) // 640x480

qboolean R_GetModeInfo( int *width, int *height, int mode ) {
	const vidmode_t	*vm;

    if ( mode < -1 ) {
        return qfalse;
	}
	if ( mode >= s_numVidModes ) {
		return qfalse;
	}

	if ( mode == -1 ) {
		*width = r_customwidth->integer;
		*height = r_customheight->integer;
		return qtrue;
	}

	vm = &r_vidModes[mode];

    *width  = vm->width;
    *height = vm->height;

    return qtrue;
}

/*
** R_ModeList_f
*/
static void R_ModeList_f( void )
{
	int i;

	Com_Printf( "\n" );
	Com_Printf( "Mode -2: Use desktop resolution\n" );
	Com_Printf( "Mode -1: Use r_customWidth and r_customHeight variables\n" );
	for ( i = 0; i < s_numVidModes; i++ )
	{
		Com_Printf( "%s\n", r_vidModes[i].description );
	}
	Com_Printf( "\n" );
}

/*
===============
GLimp_Minimize

Minimize the game so that user is back at the desktop
===============
*/
void WIN_VK_MinimizeFix(void);
void GLimp_Minimize(void)
{
	if ( cl_hiddenWindow->integer )
		return;	// minimizing shows a hidden window on Windows

	SDL_MinimizeWindow( screen );
	// mark minimized immediately; Vulkan must stop presenting before the swapchain is
	// rebuilt, and the SDL event arrives too late for that
	WIN_VK_MinimizeFix();
}

#ifdef _WIN32
static HWND flashWindowHandle = 0;
void GLimp_Alert(void) {
	if (flashWindowHandle)
		FlashWindow(flashWindowHandle, qtrue);
}
#endif

static void WIN_GetDrawableSize( window_t *window )
{
	int w = 0, h = 0;

	if ( window->api == GRAPHICS_API_VULKAN )
		SDL_Vulkan_GetDrawableSize( screen, &w, &h );
	else
		SDL_GL_GetDrawableSize( screen, &w, &h );

	if ( w > 0 && h > 0 )
	{
		window->drawableWidth = w;
		window->drawableHeight = h;
	}
}

qboolean WIN_GL_MakeCurrent( qboolean current )
{
	return (qboolean)( SDL_GL_MakeCurrent( screen, current ? opengl_context : NULL ) == 0 );
}

void WIN_GL_Swap( void )
{
	SDL_GL_SwapWindow( screen );
}

qboolean WIN_ChangesPending( void )
{
	return (qboolean)( r_swapInterval->modified || r_fullscreen->modified );
}

void WIN_Present( window_t *window )
{
	if ( window->api == GRAPHICS_API_OPENGL )
	{
		SDL_GL_SwapWindow(screen);

		if ( window->blackBars )
			WIN_GetDrawableSize( window );

		if ( r_swapInterval->modified )
		{
			r_swapInterval->modified = qfalse;
			if ( SDL_GL_SetSwapInterval( r_swapInterval->integer ) == -1 )
			{
				Com_DPrintf( "SDL_GL_SetSwapInterval failed: %s\n", SDL_GetError() );
			}
		}
	}

	if ( r_fullscreen->modified && cl_hiddenWindow->integer )
		r_fullscreen->modified = qfalse;	// a hidden window stays windowed

	if ( r_fullscreen->modified )
	{
		bool	fullscreen;
		bool	needToToggle;
		bool	sdlToggled = qfalse;

		// Find out the current state. Compare against the full FULLSCREEN_DESKTOP
		// mask, not just the shared SDL_WINDOW_FULLSCREEN bit, so a borderless
		// window that's using SDL_WINDOW_FULLSCREEN_DESKTOP (see GLimp_SetMode)
		// isn't mistaken for the true-exclusive-fullscreen state r_fullscreen
		// actually controls - otherwise toggling r_fullscreen while r_noborder's
		// desktop-filling borderless window is active would think it's already
		// in the requested state and silently no-op.
		fullscreen = (SDL_GetWindowFlags( screen ) & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN;

		if ( r_fullscreen->integer && Cvar_VariableIntegerValue( "in_nograb" ) )
		{
			Com_Printf( "Fullscreen not allowed with in_nograb 1\n" );
			Cvar_Set( "r_fullscreen", "0" );
			r_fullscreen->modified = qfalse;
		}

		// Is the state we want different from the current state?
		needToToggle = !!r_fullscreen->integer != fullscreen;

		if ( needToToggle )
		{
			// the black bars window size depends on the fullscreen state
			if ( !r_blackBars->integer || !blackBarsAspectDiffers )
				sdlToggled = SDL_SetWindowFullscreen( screen, r_fullscreen->integer ) >= 0;

			// SDL_WM_ToggleFullScreen didn't work, so do it the slow way
			if ( !sdlToggled )
				Cbuf_AddText( "vid_restart\n" );

			IN_Restart();
		}

		r_fullscreen->modified = qfalse;
	}
}

/*
===============
GLimp_CompareModes
===============
*/
static int GLimp_CompareModes( const void *a, const void *b )
{
	const float ASPECT_EPSILON = 0.001f;
	SDL_Rect *modeA = (SDL_Rect *)a;
	SDL_Rect *modeB = (SDL_Rect *)b;
	float aspectA = (float)modeA->w / (float)modeA->h;
	float aspectB = (float)modeB->w / (float)modeB->h;
	int areaA = modeA->w * modeA->h;
	int areaB = modeB->w * modeB->h;
	float aspectDiffA = fabs( aspectA - displayAspect );
	float aspectDiffB = fabs( aspectB - displayAspect );
	float aspectDiffsDiff = aspectDiffA - aspectDiffB;

	if( aspectDiffsDiff > ASPECT_EPSILON )
		return 1;
	else if( aspectDiffsDiff < -ASPECT_EPSILON )
		return -1;
	else
		return areaA - areaB;
}

/*
===============
GLimp_DetectAvailableModes
===============
*/
static bool GLimp_DetectAvailableModes(void)
{
	int i, j;
	char buf[ MAX_STRING_CHARS ] = { 0 };
	SDL_Rect *modes;
	int numModes = 0;

	int display = SDL_GetWindowDisplayIndex( screen );
	if ( display < 0 )
	{
		Com_Printf( S_COLOR_YELLOW "WARNING: Couldn't get window display index, no resolutions detected: %s\n", SDL_GetError() );
		return false;
	}

	SDL_DisplayMode windowMode;

	if( SDL_GetWindowDisplayMode( screen, &windowMode ) < 0 )
	{
		Com_Printf( S_COLOR_YELLOW "WARNING: Couldn't get window display mode, no resolutions detected (%s).\n", SDL_GetError() );
		return false;
	}

	int numDisplayModes = SDL_GetNumDisplayModes( display );
	if ( numDisplayModes < 0 )
		Com_Error( ERR_FATAL, "SDL_GetNumDisplayModes() FAILED (%s)", SDL_GetError() );

	modes = (SDL_Rect *)SDL_calloc( (size_t)numDisplayModes, sizeof( SDL_Rect ) );
	if ( !modes )
		Com_Error( ERR_FATAL, "Out of memory" );

	for( i = 0; i < numDisplayModes; i++ )
	{
		SDL_DisplayMode mode;

		if( SDL_GetDisplayMode( display, i, &mode ) < 0 )
			continue;

		if( !mode.w || !mode.h )
		{
			Com_Printf( "Display supports any resolution\n" );
			SDL_free( modes );
			return true;
		}

		if( windowMode.format != mode.format )
			continue;

		// SDL can give the same resolution with different refresh rates.
		// Only list resolution once.
		for( j = 0; j < numModes; j++ )
		{
			if( mode.w == modes[ j ].w && mode.h == modes[ j ].h )
				break;
		}

		if( j != numModes )
			continue;

		modes[ numModes ].w = mode.w;
		modes[ numModes ].h = mode.h;
		numModes++;
	}

	if( numModes > 1 )
		qsort( modes, numModes, sizeof( SDL_Rect ), GLimp_CompareModes );

	for( i = 0; i < numModes; i++ )
	{
		const char *newModeString = va( "%ux%u ", modes[ i ].w, modes[ i ].h );

		if( strlen( newModeString ) < (int)sizeof( buf ) - strlen( buf ) )
			Q_strcat( buf, sizeof( buf ), newModeString );
		else
			Com_Printf( "Skipping mode %ux%u, buffer too small\n", modes[ i ].w, modes[ i ].h );
	}

	if( *buf )
	{
		buf[ strlen( buf ) - 1 ] = 0;
		Com_Printf( "Available modes: '%s'\n", buf );
		Cvar_Set( "r_availableModes", buf );
	}

	SDL_free( modes );
	return true;
}

#ifdef _WIN32
static void GetDisplayDPI(int displayIndex, float &dpi, float &defaultDpi) {
	const float systemDefaultDpi =
#ifdef __APPLE__
		72.0f;
#elif defined(_WIN32)
		96.0f;
#else
		static_assert(false, "GetDisplayDPI: no system default DPI for this platform.");
#endif

	if (SDL_GetDisplayDPI(displayIndex, NULL, &dpi, NULL) != 0)
		dpi = systemDefaultDpi; // fall back to the known default if SDL_GetDisplayDPI fails

	defaultDpi = systemDefaultDpi;
}
#endif

/*
With GLCONTEXT_NEWEST_CORE the requested version is only a minimum. Some drivers trim
the advertised extension list for executables they recognize as old games (NVIDIA does
for jamp.exe), but still grant a newer core context, whose core features cover most of
what the trimmed extensions would have provided.
*/
static SDL_GLContext GLimp_CreateContext( SDL_Window *window, const windowDesc_t *windowDesc )
{
	static const int coreVersions[][2] = { {4,6}, {4,5}, {4,4}, {4,3}, {4,2}, {4,1}, {4,0}, {3,3} };
	const int requested = windowDesc->gl.majorVersion * 10 + windowDesc->gl.minorVersion;

	if ( windowDesc->gl.majorVersion && windowDesc->gl.profile == GLPROFILE_CORE
		&& ( windowDesc->gl.contextFlags & GLCONTEXT_NEWEST_CORE ) )
	{
		for ( size_t i = 0; i < ARRAY_LEN( coreVersions ); i++ )
		{
			if ( coreVersions[i][0] * 10 + coreVersions[i][1] <= requested )
				break;

			SDL_GL_SetAttribute( SDL_GL_CONTEXT_MAJOR_VERSION, coreVersions[i][0] );
			SDL_GL_SetAttribute( SDL_GL_CONTEXT_MINOR_VERSION, coreVersions[i][1] );

			SDL_GLContext context = SDL_GL_CreateContext( window );
			if ( context )
				return context;

			Com_DPrintf( "OpenGL %d.%d core context not available: %s\n", coreVersions[i][0], coreVersions[i][1], SDL_GetError() );
		}

		SDL_GL_SetAttribute( SDL_GL_CONTEXT_MAJOR_VERSION, windowDesc->gl.majorVersion );
		SDL_GL_SetAttribute( SDL_GL_CONTEXT_MINOR_VERSION, windowDesc->gl.minorVersion );
	}

	return SDL_GL_CreateContext( window );
}

// cl_monitor 0 is the primary; the rest are the other displays in SDL order
static int WIN_PrimaryDisplay( void )
{
#ifdef _WIN32
	// the primary monitor is the one at the desktop origin
	const int num = SDL_GetNumVideoDisplays();
	for ( int i = 0; i < num; i++ )
	{
		SDL_Rect bounds;
		if ( SDL_GetDisplayBounds( i, &bounds ) == 0 && bounds.x == 0 && bounds.y == 0 )
			return i;
	}
#endif
	// SDL lists the primary output first on X11
	return 0;
}

static int WIN_MonitorToDisplay( int monitor )
{
	const int num = SDL_GetNumVideoDisplays();
	if ( monitor < 0 || monitor >= num )
		return -1;

	const int primary = WIN_PrimaryDisplay();
	if ( monitor == 0 )
		return primary;
	return monitor <= primary ? monitor - 1 : monitor;
}

// out-of-range values warn and use the primary
static int WIN_ResolveMonitor( int monitor )
{
	const int display = WIN_MonitorToDisplay( monitor );
	if ( display >= 0 )
		return display;

	Com_Printf( S_COLOR_YELLOW "cl_monitor %d: no such monitor (%d connected), using the primary monitor\n",
		monitor, SDL_GetNumVideoDisplays() );
	return WIN_PrimaryDisplay();
}

int WIN_GetMonitors( monitorInfo_t *out, int max )
{
	if ( !SDL_WasInit( SDL_INIT_VIDEO ) || !out || max <= 0 )
		return 0;

	const int num = SDL_GetNumVideoDisplays();
	const int windowDisplay = screen ? SDL_GetWindowDisplayIndex( screen ) : -1;
	int count = 0;

	for ( int monitor = 0; monitor < num && count < max; monitor++ )
	{
		const int display = WIN_MonitorToDisplay( monitor );
		monitorInfo_t *info = &out[count++];
		const char *name = SDL_GetDisplayName( display );
		SDL_DisplayMode mode;

		Com_Memset( info, 0, sizeof( *info ) );
		Q_strncpyz( info->name, VALIDSTRING( name ) ? name : va( "Monitor %d", monitor ), sizeof( info->name ) );
		if ( SDL_GetDesktopDisplayMode( display, &mode ) == 0 )
		{
			info->width = mode.w;
			info->height = mode.h;
			info->refresh = mode.refresh_rate;
		}
		info->current = ( display == windowDisplay );
	}

	return count;
}

/*
===============
GLimp_SetMode
===============
*/
static rserr_t GLimp_SetMode(glconfig_t *glConfig, const windowDesc_t *windowDesc, const char *windowTitle, int mode, qboolean fullscreen, qboolean noborder)
{
	int perChannelColorBits;
	int colorBits, depthBits, stencilBits;
	int samples;
	int i = 0;
	SDL_Surface *icon = NULL;
	Uint32 flags = cl_hiddenWindow->integer ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN;
	SDL_DisplayMode desktopMode;
	int display = 0;
	int x = SDL_WINDOWPOS_UNDEFINED, y = SDL_WINDOWPOS_UNDEFINED;

	// the window must be created with the right client-API flag up front; it cannot be
	// changed afterwards
	switch ( windowDesc->api )
	{
		case GRAPHICS_API_OPENGL:
			flags |= SDL_WINDOW_OPENGL;
			break;
		case GRAPHICS_API_VULKAN:
			flags |= SDL_WINDOW_VULKAN;
			break;
		default:
			break;
	}

	Com_Printf( "Initializing display\n");

	icon = SDL_CreateRGBSurfaceFrom(
		(void *)CLIENT_WINDOW_ICON.pixel_data,
		CLIENT_WINDOW_ICON.width,
		CLIENT_WINDOW_ICON.height,
		CLIENT_WINDOW_ICON.bytes_per_pixel * 8,
		CLIENT_WINDOW_ICON.bytes_per_pixel * CLIENT_WINDOW_ICON.width,
#ifdef Q3_LITTLE_ENDIAN
		0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000
#else
		0xFF000000, 0x00FF0000, 0x0000FF00, 0x000000FF
#endif
		);

	// If a window exists, note its display index
	if ( screen != NULL )
	{
		display = SDL_GetWindowDisplayIndex( screen );
		if ( display < 0 )
		{
			Com_DPrintf( "SDL_GetWindowDisplayIndex() failed: %s\n", SDL_GetError() );
		}
	}

	/*
	cl_monitor (latched) places the window at launch and after vid_restart applies a new value.
	a window dragged to another monitor stays there through vid_restart, which destroys and
	recreates it
	*/
	qboolean placeOnMonitor = qfalse;
	const bool monitorChanged = cl_monitor->integer != monitorApplied;
	if ( screen == NULL || monitorChanged )
	{
		const int target = WIN_ResolveMonitor( cl_monitor->integer );

		if ( screen == NULL && !monitorChanged && lastWindow.valid && ( lastWindow.display != target || cl_monitor->integer != 0 )
			&& lastWindow.display < SDL_GetNumVideoDisplays() )
		{
			display = lastWindow.display;
			if ( lastWindow.windowed && !fullscreen )
			{
				x = lastWindow.x;
				y = lastWindow.y;
			}
			else
				x = y = SDL_WINDOWPOS_CENTERED_DISPLAY( display );
			placeOnMonitor = qtrue;
		}
		else if ( monitorChanged || cl_monitor->integer != 0 || target != 0 )
		{
			display = target;
			x = y = SDL_WINDOWPOS_CENTERED_DISPLAY( display );
			placeOnMonitor = qtrue;
		}
	}
	monitorApplied = cl_monitor->integer;

	if( display >= 0 && SDL_GetDesktopDisplayMode( display, &desktopMode ) == 0 )
	{
		displayAspect = (float)desktopMode.w / (float)desktopMode.h;

		Com_Printf( "Display aspect: %.3f\n", displayAspect );
	}
	else
	{
		Com_Memset( &desktopMode, 0, sizeof( SDL_DisplayMode ) );

		Com_Printf( "Cannot determine display aspect, assuming 1.333\n" );
	}

	Com_Printf( "...setting mode %d:", mode );

	if (mode == -2)
	{
		// use desktop video resolution
		if( desktopMode.h > 0 )
		{
			glConfig->vidWidth = desktopMode.w;
			glConfig->vidHeight = desktopMode.h;
		}
		else
		{
			glConfig->vidWidth = 640;
			glConfig->vidHeight = 480;
			Com_Printf( "Cannot determine display resolution, assuming 640x480\n" );
		}

		//glConfig.windowAspect = (float)glConfig.vidWidth / (float)glConfig.vidHeight;
	}
	else if ( !R_GetModeInfo( &glConfig->vidWidth, &glConfig->vidHeight, /*&glConfig.windowAspect,*/ mode ) )
	{
		Com_Printf( " invalid mode\n" );
		SDL_FreeSurface( icon );
		return RSERR_INVALID_MODE;
	}

	// differs by more than 1%, so rounding-only mismatches (1366x768 on 1920x1080) count as equal
	blackBarsAspectDiffers = qfalse;
	if ( desktopMode.w > 0 && desktopMode.h > 0 )
	{
		int64_t a = (int64_t)glConfig->vidWidth * desktopMode.h;
		int64_t b = (int64_t)glConfig->vidHeight * desktopMode.w;
		blackBarsAspectDiffers = (qboolean)( ( a > b ? a - b : b - a ) * 100 > b );
	}
	blackBarsActive = (qboolean)( blackBarsAspectDiffers
		&& ( ( r_blackBars->integer == 1 && fullscreen ) || r_blackBars->integer == 2 ) );

	int windowWidth = glConfig->vidWidth, windowHeight = glConfig->vidHeight;
	qboolean blackBarsBordered = qfalse;
	if ( blackBarsActive )
	{
		windowWidth = desktopMode.w;
		windowHeight = desktopMode.h;
		if ( !fullscreen && !noborder )
		{
			// a bordered window the size of the desktop ends up partly off-screen once the
			// decorations are added: take the usable area instead and let the window manager
			// fit it, as a maximized window
			SDL_Rect usable;

			if ( SDL_GetDisplayUsableBounds( display, &usable ) == 0 && usable.w > 0 && usable.h > 0 )
			{
				windowWidth = usable.w;
				windowHeight = usable.h;
				x = usable.x;
				y = usable.y;
			}
			flags |= SDL_WINDOW_MAXIMIZED;
			blackBarsBordered = qtrue;
		}
	}

	int windowDpiScaledWidth = windowWidth, windowDpiScaledHeight = windowHeight;
#ifdef _WIN32
	if (fullscreen) { // fix fullscreen dpi scaling
		float dpi, defaultDpi;
		GetDisplayDPI(display, dpi, defaultDpi);

		windowDpiScaledWidth = int(windowWidth * dpi / defaultDpi);
		windowDpiScaledHeight = int(windowHeight * dpi / defaultDpi);

		if (dpi != defaultDpi)
			Com_Printf(" %d %d (DPI scaled: %d %d)\n", glConfig->vidWidth, glConfig->vidHeight, windowDpiScaledWidth, windowDpiScaledHeight);
		else
			Com_Printf(" %d %d\n", glConfig->vidWidth, glConfig->vidHeight);
		/*Com_Printf("dpi is %f, defaultDpi is %f, vid width is %d, scaled width is %d, vid height is %d, scaled height is %d\n",
			dpi, defaultDpi, glConfig->vidWidth, windowDpiScaledWidth, glConfig->vidHeight, windowDpiScaledHeight);*/
	}
	else {
#endif
		Com_Printf(" %d %d\n", glConfig->vidWidth, glConfig->vidHeight);
#ifdef _WIN32
	}
#endif

	if ( blackBarsActive )
		Com_Printf( "...black bars: %d %d window\n", windowWidth, windowHeight );

	// Center window
	if( r_centerWindow->integer && !fullscreen && !blackBarsBordered && !placeOnMonitor )
	{
		x = ( desktopMode.w / 2 ) - ( windowWidth / 2 );
		y = ( desktopMode.h / 2 ) - ( windowHeight / 2 );
	}

	// Destroy existing state if it exists
	if( opengl_context != NULL )
	{
		SDL_GL_DeleteContext( opengl_context );
		opengl_context = NULL;
	}

	if( screen != NULL )
	{
		if ( !placeOnMonitor )
			SDL_GetWindowPosition( screen, &x, &y );
		Com_DPrintf( "Existing window at %dx%d before being destroyed\n", x, y );
		SDL_DestroyWindow( screen );
		screen = NULL;
	}

	if( fullscreen )
	{
		flags |= SDL_WINDOW_FULLSCREEN;
		glConfig->isFullscreen = qtrue;
	}
	else
	{
		if( noborder )
		{
			// A plain SDL_WINDOW_BORDERLESS top-level window, even one sized to
			// cover the whole desktop, is still just an ordinary window as far as
			// the compositor is concerned - on Wayland (and some X11 WMs, KDE
			// Plasma included) that means always-on-top panels/taskbars are
			// deliberately drawn over it, since there's no client-side way to ask
			// an ordinary window to sit above compositor-owned surfaces. Real
			// "borderless fullscreen windowed" (what SDL_WINDOW_FULLSCREEN_DESKTOP
			// actually is - borderless, no display mode change, but a genuine
			// xdg-shell/EWMH fullscreen request under the hood) gets the
			// compositor's normal fullscreen handling instead, which does cover
			// panels. Only do this when the requested size actually matches the
			// desktop resolution, since FULLSCREEN_DESKTOP always uses the
			// desktop's current mode and ignores any smaller requested size - a
			// genuinely small borderless window still needs plain BORDERLESS.
			if ( desktopMode.w > 0 && windowWidth == desktopMode.w
				&& windowHeight == desktopMode.h )
				flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
			else
				flags |= SDL_WINDOW_BORDERLESS;
		}

		glConfig->isFullscreen = qfalse;
	}

	colorBits = r_colorbits->integer;
	if ((!colorBits) || (colorBits >= 32))
		colorBits = 24;

	if (!r_depthbits->integer)
		depthBits = 24;
	else
		depthBits = r_depthbits->integer;

	stencilBits = r_stencilbits->integer;
	samples = r_ext_multisample->integer;

	// both accelerated APIs walk the same color/depth/stencil fallback ladder
	if ( windowDesc->api == GRAPHICS_API_OPENGL || windowDesc->api == GRAPHICS_API_VULKAN )
	{
		for (i = 0; i < 16; i++)
		{
			int testColorBits, testDepthBits, testStencilBits;

			// 0 - default
			// 1 - minus colorBits
			// 2 - minus depthBits
			// 3 - minus stencil
			if ((i % 4) == 0 && i)
			{
				// one pass, reduce
				switch (i / 4)
				{
					case 2 :
						if (colorBits == 24)
							colorBits = 16;
						break;
					case 1 :
						if (depthBits == 24)
							depthBits = 16;
						else if (depthBits == 16)
							depthBits = 8;
					case 3 :
						if (stencilBits == 24)
							stencilBits = 16;
						else if (stencilBits == 16)
							stencilBits = 8;
				}
			}

			testColorBits = colorBits;
			testDepthBits = depthBits;
			testStencilBits = stencilBits;

			if ((i % 4) == 3)
			{ // reduce colorBits
				if (testColorBits == 24)
					testColorBits = 16;
			}

			if ((i % 4) == 2)
			{ // reduce depthBits
				if (testDepthBits == 24)
					testDepthBits = 16;
				else if (testDepthBits == 16)
					testDepthBits = 8;
			}

			if ((i % 4) == 1)
			{ // reduce stencilBits
				if (testStencilBits == 24)
					testStencilBits = 16;
				else if (testStencilBits == 16)
					testStencilBits = 8;
				else
					testStencilBits = 0;
			}

			if (testColorBits == 24)
				perChannelColorBits = 8;
			else
				perChannelColorBits = 4;

			// everything to the swap-interval call below is GL context setup; Vulkan
			// configures its own device and swapchain later, inside the renderer
			if ( windowDesc->api == GRAPHICS_API_OPENGL )
			{
				SDL_GL_SetAttribute( SDL_GL_RED_SIZE, perChannelColorBits );
				SDL_GL_SetAttribute( SDL_GL_GREEN_SIZE, perChannelColorBits );
				SDL_GL_SetAttribute( SDL_GL_BLUE_SIZE, perChannelColorBits );
				SDL_GL_SetAttribute( SDL_GL_DEPTH_SIZE, testDepthBits );
				SDL_GL_SetAttribute( SDL_GL_STENCIL_SIZE, testStencilBits );

				SDL_GL_SetAttribute( SDL_GL_MULTISAMPLEBUFFERS, samples ? 1 : 0 );
				SDL_GL_SetAttribute( SDL_GL_MULTISAMPLESAMPLES, samples );

				if ( windowDesc->gl.majorVersion )
				{
					int compactVersion = windowDesc->gl.majorVersion * 100 + windowDesc->gl.minorVersion * 10;

					SDL_GL_SetAttribute( SDL_GL_CONTEXT_MAJOR_VERSION, windowDesc->gl.majorVersion );
					SDL_GL_SetAttribute( SDL_GL_CONTEXT_MINOR_VERSION, windowDesc->gl.minorVersion );

					if ( windowDesc->gl.profile == GLPROFILE_ES || compactVersion >= 320 )
					{
						int profile;
						switch ( windowDesc->gl.profile )
						{
						default:
						case GLPROFILE_COMPATIBILITY:
							profile = SDL_GL_CONTEXT_PROFILE_COMPATIBILITY;
							break;

						case GLPROFILE_CORE:
							profile = SDL_GL_CONTEXT_PROFILE_CORE;
							break;

						case GLPROFILE_ES:
							profile = SDL_GL_CONTEXT_PROFILE_ES;
							break;
						}

						SDL_GL_SetAttribute( SDL_GL_CONTEXT_PROFILE_MASK, profile );
					}
				}

				if ( windowDesc->gl.contextFlags & GLCONTEXT_DEBUG )
				{
					SDL_GL_SetAttribute( SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG );
				}

				if(r_stereo->integer)
				{
					glConfig->stereoEnabled = qtrue;
					SDL_GL_SetAttribute(SDL_GL_STEREO, 1);
				}
				else
				{
					glConfig->stereoEnabled = qfalse;
					SDL_GL_SetAttribute(SDL_GL_STEREO, 0);
				}

				SDL_GL_SetAttribute( SDL_GL_DOUBLEBUFFER, 1 );
				SDL_GL_SetAttribute( SDL_GL_ACCELERATED_VISUAL, !r_allowSoftwareGL->integer );
			}

			if( ( screen = SDL_CreateWindow( windowTitle, x, y,
				windowDpiScaledWidth, windowDpiScaledHeight, flags ) ) == NULL )
			{
				Com_DPrintf( "SDL_CreateWindow failed: %s\n", SDL_GetError( ) );
				continue;
			}

#ifndef MACOS_X
			SDL_SetWindowIcon( screen, icon );
#endif

			if( fullscreen )
			{
				SDL_DisplayMode mode;

				switch( testColorBits )
				{
					case 16: mode.format = SDL_PIXELFORMAT_RGB565; break;
					case 24: mode.format = SDL_PIXELFORMAT_RGB24;  break;
					default: Com_DPrintf( "testColorBits is %d, can't fullscreen\n", testColorBits ); continue;
				}

				mode.w = windowWidth;
				mode.h = windowHeight;
				mode.refresh_rate = glConfig->displayFrequency = r_displayRefresh->integer;
				mode.driverdata = NULL;

				if( SDL_SetWindowDisplayMode( screen, &mode ) < 0 )
				{
					Com_DPrintf( "SDL_SetWindowDisplayMode failed: %s\n", SDL_GetError( ) );
					continue;
				}
			}

			if ( windowDesc->api == GRAPHICS_API_OPENGL )
			{
				if( ( opengl_context = GLimp_CreateContext( screen, windowDesc ) ) == NULL )
				{
					Com_Printf( "SDL_GL_CreateContext failed: %s\n", SDL_GetError( ) );
					continue;
				}

				if ( SDL_GL_SetSwapInterval( r_swapInterval->integer ) == -1 )
				{
					Com_DPrintf( "SDL_GL_SetSwapInterval failed: %s\n", SDL_GetError() );
				}
			}

			glConfig->colorBits = testColorBits;
			glConfig->depthBits = testDepthBits;
			glConfig->stencilBits = testStencilBits;

			Com_Printf( "Using %d color bits, %d depth, %d stencil display.\n",
					glConfig->colorBits, glConfig->depthBits, glConfig->stencilBits );
			break;
		}

		// only GL has a context that could have failed here; Vulkan has none yet
		if ( windowDesc->api == GRAPHICS_API_OPENGL && opengl_context == NULL ) {
			SDL_FreeSurface(icon);
			return RSERR_UNKNOWN;
		}
	}
	else
	{
		// Just create a regular window
		if( ( screen = SDL_CreateWindow( windowTitle, x, y,
			windowDpiScaledWidth, windowDpiScaledHeight, flags ) ) == NULL )
		{
			Com_DPrintf( "SDL_CreateWindow failed: %s\n", SDL_GetError( ) );
		}
		else
		{
#ifndef MACOS_X
			SDL_SetWindowIcon( screen, icon );
#endif
			if( fullscreen )
			{
				if( SDL_SetWindowDisplayMode( screen, NULL ) < 0 )
				{
					Com_DPrintf( "SDL_SetWindowDisplayMode failed: %s\n", SDL_GetError( ) );
				}
			}
		}
	}

	SDL_FreeSurface( icon );

	if (!GLimp_DetectAvailableModes())
	{
		return RSERR_UNKNOWN;
	}

	// fix mouse when unfocused/minimized; skipped for a hidden window, which these would show
	if ( !cl_hiddenWindow->integer )
	{
		SDL_MinimizeWindow(screen);
		SDL_RestoreWindow(screen);
	}

	return RSERR_OK;
}

/*
===============
GLimp_StartDriverAndSetMode
===============
*/
static qboolean GLimp_StartDriverAndSetMode(glconfig_t *glConfig, const windowDesc_t *windowDesc, int mode, qboolean fullscreen, qboolean noborder)
{
	rserr_t err;

	if (!SDL_WasInit(SDL_INIT_VIDEO))
	{
		const char *driverName;
#ifdef _WIN32
		// not in Windows 7
		static HMODULE shcore = LoadLibraryA( "shcore.dll" );
		decltype( SetProcessDpiAwareness ) *setDpiAwareness = shcore ? (decltype( SetProcessDpiAwareness ) *)GetProcAddress( shcore, "SetProcessDpiAwareness" ) : NULL;
		if (setDpiAwareness)
			setDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
#endif
		if (SDL_Init(SDL_INIT_VIDEO) == -1)
		{
			Com_Printf( "SDL_Init( SDL_INIT_VIDEO ) FAILED (%s)\n", SDL_GetError());
			return qfalse;
		}

		driverName = SDL_GetCurrentVideoDriver();

		if (!driverName)
		{
			Com_Error( ERR_FATAL, "No video driver initialized" );
			return qfalse;
		}

		Com_Printf( "SDL using driver \"%s\"\n", driverName );
		Cvar_Set( "r_sdlDriver", driverName );
	}

	if (SDL_GetNumVideoDisplays() <= 0)
	{
		Com_Error( ERR_FATAL, "SDL_GetNumVideoDisplays() FAILED (%s)", SDL_GetError() );
	}

	if ( cl_hiddenWindow->integer )
	{
		fullscreen = qfalse;
		noborder = qfalse;
	}

	if (fullscreen && Cvar_VariableIntegerValue( "in_nograb" ) )
	{
		Com_Printf( "Fullscreen not allowed with in_nograb 1\n");
		Cvar_Set( "r_fullscreen", "0" );
		r_fullscreen->modified = qfalse;
		fullscreen = qfalse;
	}

	err = GLimp_SetMode(glConfig, windowDesc, CLIENT_WINDOW_TITLE, mode, fullscreen, noborder);

	switch ( err )
	{
		case RSERR_INVALID_FULLSCREEN:
			Com_Printf( "...WARNING: fullscreen unavailable in this mode\n" );
			return qfalse;
		case RSERR_INVALID_MODE:
			Com_Printf( "...WARNING: could not set the given mode (%d)\n", mode );
			return qfalse;
		case RSERR_UNKNOWN:
			Com_Printf( "...ERROR: no display modes could be found.\n" );
			return qfalse;
		default:
			break;
	}

	return qtrue;
}

window_t WIN_Init( const windowDesc_t *windowDesc, glconfig_t *glConfig )
{
	Cmd_AddCommand("modelist", R_ModeList_f);
	Cmd_AddCommand("minimize", GLimp_Minimize);

	r_sdlDriver			= Cvar_Get( "r_sdlDriver",			"",			CVAR_ROM );
	r_allowSoftwareGL	= Cvar_Get( "r_allowSoftwareGL",	"0",		CVAR_ARCHIVE|CVAR_LATCH );

	// Window cvars
	r_fullscreen		= Cvar_Get( "r_fullscreen",			"1",		CVAR_ARCHIVE|CVAR_LATCH );
	r_noborder			= Cvar_Get( "r_noborder",			"0",		CVAR_ARCHIVE|CVAR_LATCH );
	r_centerWindow		= Cvar_Get( "r_centerWindow",		"0",		CVAR_ARCHIVE|CVAR_LATCH );
	r_customwidth		= Cvar_Get( "r_customwidth",		"1920",		CVAR_ARCHIVE|CVAR_LATCH );
	r_customheight		= Cvar_Get( "r_customheight",		"1080",		CVAR_ARCHIVE|CVAR_LATCH );
	r_swapInterval		= Cvar_Get( "r_swapInterval",		"0",		CVAR_ARCHIVE );
	r_stereo			= Cvar_Get( "r_stereo",				"0",		CVAR_ARCHIVE|CVAR_LATCH );
	r_mode				= Cvar_Get( "r_mode",				"-2",		CVAR_ARCHIVE|CVAR_LATCH );
	r_displayRefresh	= Cvar_Get( "r_displayRefresh",		"0",		CVAR_LATCH );
	r_cgameControlsAlwaysOnTop = Cvar_Get( "r_cgameControlsAlwaysOnTop",	"0",		CVAR_ROM | CVAR_TEMP );
	r_alwaysOnTop		= Cvar_Get( "r_alwaysOnTop",		"0",		CVAR_ARCHIVE );
	r_blackBars			= Cvar_Get( "r_blackBars",			"0",		CVAR_ARCHIVE_ND|CVAR_LATCH, "Black bars instead of stretching when the resolution's aspect ratio differs from the monitor's:\n 0 - off\n 1 - in fullscreen\n 2 - in fullscreen and windowed\n" );
	cl_monitor			= Cvar_Get( "cl_monitor",			"0",		CVAR_ARCHIVE_ND | CVAR_LATCH, "Monitor the game appears on: 0 is the primary monitor, 1 and up the others\n" );
	Cvar_CheckRange( r_displayRefresh, 0, 240, qtrue );
	Cvar_CheckRange( r_blackBars, 0, 2, qtrue );

	// Window render surface cvars
	r_stencilbits		= Cvar_Get( "r_stencilbits",		"8",		CVAR_ARCHIVE|CVAR_LATCH );
	r_depthbits			= Cvar_Get( "r_depthbits",			"0",		CVAR_ARCHIVE|CVAR_LATCH );
	r_colorbits			= Cvar_Get( "r_colorbits",			"0",		CVAR_ARCHIVE|CVAR_LATCH );
	r_ignorehwgamma		= Cvar_Get( "r_ignorehwgamma",		"0",		CVAR_ARCHIVE|CVAR_LATCH );
	r_ext_multisample	= Cvar_Get( "r_ext_multisample",	"0",		CVAR_ARCHIVE|CVAR_LATCH );
	Cvar_Get( "r_availableModes", "", CVAR_ROM );

	// Create the window and set up the context
	if(!GLimp_StartDriverAndSetMode( glConfig, windowDesc, r_mode->integer,
										(qboolean)r_fullscreen->integer, (qboolean)r_noborder->integer ))
	{
		if( r_mode->integer != R_MODE_FALLBACK )
		{
			Com_Printf( "Setting r_mode %d failed, falling back on r_mode %d\n", r_mode->integer, R_MODE_FALLBACK );

			if (!GLimp_StartDriverAndSetMode( glConfig, windowDesc, R_MODE_FALLBACK, qfalse, qfalse ))
			{
				// Nothing worked, give up
				Com_Error( ERR_FATAL, "GLimp_Init() - could not load OpenGL subsystem" );
			}
		}
	}

	glConfig->deviceSupportsGamma =
		(qboolean)(!r_ignorehwgamma->integer && SDL_SetWindowBrightness( screen, 1.0f ) >= 0);

	// This depends on SDL_INIT_VIDEO, hence having it here
	IN_Init( screen );

	// window_t is only really useful for Windows if the renderer wants to create a D3D context.
	window_t window = {};

	window.api = windowDesc->api;
	window.blackBars = blackBarsActive;
	window.drawableWidth = glConfig->vidWidth;
	window.drawableHeight = glConfig->vidHeight;
	if ( blackBarsActive )
		WIN_GetDrawableSize( &window );

#if defined(_WIN32)
	SDL_SysWMinfo info;
	SDL_VERSION(&info.version);

	if ( SDL_GetWindowWMInfo(screen, &info) )
	{
		switch(info.subsystem) {
			case SDL_SYSWM_WINDOWS:
				window.handle = info.info.win.window;
				flashWindowHandle = info.info.win.window;
				break;

			default:
				break;
		}
	}
#endif

	return window;
}

/*
===============
GLimp_Shutdown
===============
*/
void WIN_Shutdown( void )
{
	Cmd_RemoveCommand("modelist");
	Cmd_RemoveCommand("minimize");

	IN_Shutdown();

	lastWindow.valid = qfalse;
	if ( screen )
	{
		lastWindow.display = SDL_GetWindowDisplayIndex( screen );
		lastWindow.windowed = (qboolean)!( SDL_GetWindowFlags( screen ) & SDL_WINDOW_FULLSCREEN );
		SDL_GetWindowPosition( screen, &lastWindow.x, &lastWindow.y );
		lastWindow.valid = (qboolean)( lastWindow.display >= 0 );
	}

	SDL_QuitSubSystem( SDL_INIT_VIDEO );
	screen = NULL;
}

void GLimp_EnableLogging( qboolean enable )
{
}

void GLimp_LogComment( char *comment )
{
}

void WIN_SetGamma( glconfig_t *glConfig, byte red[256], byte green[256], byte blue[256] )
{
	Uint16 table[3][256];
	int i, j;

	if( !glConfig->deviceSupportsGamma || r_ignorehwgamma->integer > 0 )
		return;

	for (i = 0; i < 256; i++)
	{
		table[0][i] = ( ( ( Uint16 ) red[i] ) << 8 ) | red[i];
		table[1][i] = ( ( ( Uint16 ) green[i] ) << 8 ) | green[i];
		table[2][i] = ( ( ( Uint16 ) blue[i] ) << 8 ) | blue[i];
	}

#if defined(_WIN32)
	// Win2K and newer put this odd restriction on gamma ramps...
	{
		OSVERSIONINFO	vinfo;

		vinfo.dwOSVersionInfoSize = sizeof( vinfo );
		GetVersionEx( &vinfo );
		if( vinfo.dwMajorVersion >= 5 && vinfo.dwPlatformId == VER_PLATFORM_WIN32_NT )
		{
			Com_DPrintf( "performing gamma clamp.\n" );
			for( j = 0 ; j < 3 ; j++ )
			{
				for( i = 0 ; i < 128 ; i++ )
				{
					table[j][i] = Q_min(table[j][i], (128 + i) << 8);
				}

				table[j][127] = Q_min(table[j][127], 254 << 8);
			}
		}
	}
#endif

	// enforce constantly increasing
	for (j = 0; j < 3; j++)
	{
		for (i = 1; i < 256; i++)
		{
			if (table[j][i] < table[j][i-1])
				table[j][i] = table[j][i-1];
		}
	}

	if ( SDL_SetWindowGammaRamp( screen, table[0], table[1], table[2] ) < 0 )
	{
		Com_DPrintf( "SDL_SetWindowGammaRamp() failed: %s\n", SDL_GetError() );
	}
}

void *WIN_GL_GetProcAddress( const char *proc )
{
	return SDL_GL_GetProcAddress( proc );
}

qboolean WIN_GL_ExtensionSupported( const char *extension )
{
	return SDL_GL_ExtensionSupported( extension ) == SDL_TRUE ? qtrue : qfalse;
}

// Vulkan platform hooks, mirroring the WIN_GL_* set above.

// set com_minimized here rather than waiting for the SDL event, so presentation stops
// before the swapchain becomes invalid
void WIN_VK_MinimizeFix(void) {
	Cvar_SetValue("com_minimized", 1);
}

// re-checks the window flags before trusting com_minimized, and clears it once the window
// is back, so a stale flag cannot stall presentation forever
qboolean WIN_VK_IsMinimized(void) {
	if ( cl_hiddenWindow->integer )
		return qtrue;	// nothing to present to

	if ( com_minimized->integer )
	{
		//double check
		Uint32 flags = SDL_GetWindowFlags( screen );

		if( ( flags & SDL_WINDOW_MINIMIZED ) || ( flags & SDL_WINDOW_HIDDEN ) )
			return qtrue;

		Cvar_SetValue( "com_minimized", 0 );
	}

	return qfalse;
}

// loads the Vulkan loader via SDL and returns vkGetInstanceProcAddr; fatal on failure,
// since the renderer cannot continue without it
void *WIN_VK_GetInstanceProcAddress(void)
{
	int code = SDL_Vulkan_LoadLibrary(NULL);

	if (code) {
		Com_Error(ERR_FATAL, "Failed to load Vulkan library (code %d): %s", code, SDL_GetError());
	}

	return SDL_Vulkan_GetVkGetInstanceProcAddr();
}

// SDL owns the window, so it also creates the platform surface for it
qboolean WIN_VK_createSurfaceImpl(VkInstance instance, VkSurfaceKHR *surface)
{
	if (!SDL_Vulkan_CreateSurface(screen, instance, surface))
	{
		surface = VK_NULL_HANDLE;
		Com_Error(ERR_FATAL, "SDL_Vulkan_CreateSurface(): %s", SDL_GetError());
	}

	return qtrue;
}

// nothing to do: the window belongs to SDL and outlives the Vulkan device, which destroys
// its own surface
void WIN_VK_destroyWindow(void)
{
	return;
}

int WIN_VK_ProbeSupport(unsigned int *gpuFingerprint)
{
	// Headless check: try to create a throwaway VkInstance and see at least one physical
	// device, without ever creating a window or surface. Kept to instance/device enumeration
	// only -- real-world Vulkan crashes on broken/old drivers cluster around surface and
	// swapchain teardown, not bare instance creation, so a window/surface is never touched
	// here. Every step is failure-checked and this never calls Com_Error -- a probe must
	// never be fatal, that's the entire point of it existing.
	int result = VK_PROBE_NONE;
	unsigned int fingerprint = 2166136261u;

	*gpuFingerprint = 0;

	// SDL_Vulkan_LoadLibrary() requires SDL_INIT_VIDEO, which otherwise doesn't happen until
	// a window is actually created (GLimp_StartDriverAndSetMode, later, during real renderer
	// init). Bring it up here using the same SDL_WasInit guard that call already uses, rather
	// than tearing it back down afterward -- whichever renderer actually loads next (Vulkan or
	// the fallback) needs it a moment later anyway, so this is strictly earlier, not extra.
	if ( !SDL_WasInit( SDL_INIT_VIDEO ) && SDL_InitSubSystem( SDL_INIT_VIDEO ) != 0 )
		return VK_PROBE_NONE;

	if ( SDL_Vulkan_LoadLibrary( NULL ) != 0 )
		return VK_PROBE_NONE;

	PFN_vkGetInstanceProcAddr getInstanceProcAddr = (PFN_vkGetInstanceProcAddr)SDL_Vulkan_GetVkGetInstanceProcAddr();
	PFN_vkCreateInstance createInstance = getInstanceProcAddr ?
		(PFN_vkCreateInstance)getInstanceProcAddr( NULL, "vkCreateInstance" ) : NULL;

	if ( createInstance )
	{
		VkApplicationInfo appInfo = {};
		appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
		appInfo.apiVersion = VK_API_VERSION_1_0;

		VkInstanceCreateInfo createInfo = {};
		createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
		createInfo.pApplicationInfo = &appInfo;

		VkInstance instance = VK_NULL_HANDLE;
		if ( createInstance( &createInfo, NULL, &instance ) == VK_SUCCESS && instance != VK_NULL_HANDLE )
		{
			PFN_vkEnumeratePhysicalDevices enumeratePhysicalDevices =
				(PFN_vkEnumeratePhysicalDevices)getInstanceProcAddr( instance, "vkEnumeratePhysicalDevices" );
			PFN_vkDestroyInstance destroyInstance =
				(PFN_vkDestroyInstance)getInstanceProcAddr( instance, "vkDestroyInstance" );

			PFN_vkGetPhysicalDeviceProperties getProperties =
				(PFN_vkGetPhysicalDeviceProperties)getInstanceProcAddr( instance, "vkGetPhysicalDeviceProperties" );

			if ( enumeratePhysicalDevices )
			{
				VkPhysicalDevice devices[16];
				uint32_t deviceCount = ARRAY_LEN( devices );
				VkResult res = enumeratePhysicalDevices( instance, &deviceCount, devices );

				if ( ( res == VK_SUCCESS || res == VK_INCOMPLETE ) && deviceCount > 0 )
				{
					// a CPU device (Mesa's lavapipe) draws in software; only hardware counts as a GPU
					uint32_t ids[ARRAY_LEN( devices )][3];
					uint32_t numIds = 0;

					result = VK_PROBE_CPU;
					for ( uint32_t i = 0; i < deviceCount && getProperties; i++ )
					{
						VkPhysicalDeviceProperties props;
						getProperties( devices[i], &props );
						if ( props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU )
							continue;
						result = VK_PROBE_GPU;
						ids[numIds][0] = props.vendorID;
						ids[numIds][1] = props.deviceID;
						ids[numIds][2] = props.driverVersion;
						numIds++;
					}

					// sorted, so the same devices hash the same in whatever order the loader lists them
					qsort( ids, numIds, sizeof( ids[0] ), []( const void *a, const void *b ) {
						return memcmp( a, b, sizeof( uint32_t[3] ) );
					} );
					const unsigned char *bytes = (const unsigned char *)ids;
					for ( size_t j = 0; j < numIds * sizeof( ids[0] ); j++ )
						fingerprint = ( fingerprint ^ bytes[j] ) * 16777619u;
				}
			}

			if ( destroyInstance )
				destroyInstance( instance, NULL );
		}
	}

	SDL_Vulkan_UnloadLibrary();

	if ( result == VK_PROBE_GPU )
		*gpuFingerprint = fingerprint ? fingerprint : 1;
	return result;
}

void CL_SetWindowTitle(const char *s) {
	SDL_SetWindowTitle(screen, VALIDSTRING(s) ? s : CLIENT_WINDOW_TITLE);
}

void WIN_FlashWindow(void) {
#if SDL_VERSION_ATLEAST(2, 0, 16)
	if (screen && !cl_hiddenWindow->integer)
		SDL_FlashWindow(screen, SDL_FLASH_UNTIL_FOCUSED);
#endif
}

void SetAlwaysOnTop(bool cgameStarted) {
	static bool initialized = false;
	static bool lastCgameStarted = false;
	if (!initialized || r_alwaysOnTop->modified || r_cgameControlsAlwaysOnTop->modified || cgameStarted != lastCgameStarted) {
		initialized = qtrue;
		r_alwaysOnTop->modified = r_cgameControlsAlwaysOnTop->modified = qfalse;
		if (!cgameStarted)
			SDL_SetWindowAlwaysOnTop(screen, SDL_FALSE);
		else if (r_cgameControlsAlwaysOnTop->integer)
			SDL_SetWindowAlwaysOnTop(screen, r_cgameControlsAlwaysOnTop->integer == 2 ? SDL_TRUE : SDL_FALSE);
		else
			SDL_SetWindowAlwaysOnTop(screen, r_alwaysOnTop->integer ? SDL_TRUE : SDL_FALSE);
	}
	lastCgameStarted = cgameStarted;
}

void FixFocusLoss(bool cgameStarted) {
	if (!cgameStarted || cl_hiddenWindow->integer)
		return;

	if (r_cgameControlsAlwaysOnTop->integer) {
		if (r_cgameControlsAlwaysOnTop->integer != 2)
			return;
	}
	else {
		if (r_alwaysOnTop->integer != 2)
			return;
	}

	SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
	SDL_RaiseWindow(screen);
	SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "0");
}