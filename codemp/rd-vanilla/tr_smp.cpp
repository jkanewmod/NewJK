/*
	tr_smp.cpp -- drawing on a second core (r_potato 2)

	A thread owns OpenGL and draws frame N while the main thread prepares N+1. The main thread takes OpenGL back (SMP_Sync)
	to load or read anything. Frames that need the engine while they are drawn are drawn the old way.
*/

#include "tr_local.h"
#include "tr_smp.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

int								smpFrame, smpBackFrame;
backEndData_t					*backEndDataBuffers[2];

color4ub_t						backStyleColors[MAX_LIGHT_STYLES];
float							backRangedFog;
int								backFrameCount;
int								backSkyboxPortal, backDrawSkyboxPortal;
distortion_t					frontDistortion = { 1.0f, 0.0f, qfalse, qfalse };
std::vector<trRefEntity_t *>	backForceWhiteEnts;
std::vector<FullbrightEnt>		backFullbrightPlayers;
static std::vector<FullbrightEnt>	backFullbrightEnts;

extern int							skyboxportal, drawskyboxportal;
extern float						tr_distortionAlpha, tr_distortionStretch;
extern qboolean						tr_distortionPrePost, tr_distortionNegate;
extern std::vector<trRefEntity_t *>	forceWhiteEnts;
extern std::vector<FullbrightEnt>	fullbrightPlayers;
extern std::vector<FullbrightEnt>	fullbrightEnts;

static cvar_t *const *const		drawnCvars[] = {
	&r_fullbrightcolor_weapon_sab, &r_fullbrightcolor_weapon_pis, &r_fullbrightcolor_weapon_bla, &r_fullbrightcolor_weapon_dis,
	&r_fullbrightcolor_weapon_bow, &r_fullbrightcolor_weapon_rep, &r_fullbrightcolor_weapon_dem, &r_fullbrightcolor_weapon_gol,
	&r_fullbrightcolor_weapon_roc, &r_fullbrightcolor_weapon_con, &r_fullbrightcolor_weapon_the, &r_fullbrightcolor_weapon_min,
	&r_fullbrightcolor_weapon_dpk, &r_fullbrightcolor_weapon_stu
};
static char						drawnCvarStrings[ARRAY_LEN( drawnCvars )][MAX_CVAR_VALUE_STRING];

const char *R_DrawnCvarString( const cvar_t *cvar ) {
	for ( size_t i = 0; i < ARRAY_LEN( drawnCvars ); i++ ) {
		if ( *drawnCvars[i] == cvar ) {
			return drawnCvarStrings[i];
		}
	}
	return "";
}

// the back end is idle: give it what the front end collected
void R_HandOverFrame( void ) {
	R_FrameDrawn();	// an error may have skipped it
	backForceWhiteEnts.swap( forceWhiteEnts );
	backFullbrightPlayers.swap( fullbrightPlayers );
	backFullbrightEnts.swap( fullbrightEnts );
	memcpy( backStyleColors, styleColors, sizeof( backStyleColors ) );
	for ( size_t i = 0; i < ARRAY_LEN( drawnCvars ); i++ ) {
		Q_strncpyz( drawnCvarStrings[i], ( *drawnCvars[i] )->string, sizeof( drawnCvarStrings[i] ) );
	}
	backRangedFog = tr.rangedFog;
	backFrameCount = tr.frameCount;
	backSkyboxPortal = skyboxportal;
	backDrawSkyboxPortal = drawskyboxportal;
	tr_distortionAlpha = frontDistortion.alpha;
	tr_distortionStretch = frontDistortion.stretch;
	tr_distortionPrePost = frontDistortion.prePost;
	tr_distortionNegate = frontDistortion.negate;
	smpBackFrame = smpFrame;
}

void R_FrameDrawn( void ) {
	for ( auto &x : backFullbrightEnts ) {
		VectorCopy( x.ambientLight, x.ent->ambientLight );
		VectorCopy( x.directedLight, x.ent->directedLight );
		VectorCopy( x.lightDir, x.ent->lightDir );
		x.ent->ambientLightInt = x.ambientLightInt;
	}
	backFullbrightEnts.clear();
	backForceWhiteEnts.clear();
	backFullbrightPlayers.clear();
}

#define FRAME_BLOCK ( 256 * 1024 )
static std::vector<byte *>		frameBlocks[2];
static size_t					frameBlock[2], frameUsed[2];

void *R_FrameAlloc( size_t size ) {
	std::vector<byte *> &blocks = frameBlocks[smpFrame];
	size_t &block = frameBlock[smpFrame], &used = frameUsed[smpFrame];

	size = PAD( size, 16 );
	assert( size <= FRAME_BLOCK );
	if ( used + size > FRAME_BLOCK ) {
		block++;
		used = 0;
	}
	if ( block == blocks.size() ) {
		blocks.push_back( new byte[FRAME_BLOCK] );
	}
	byte *data = blocks[block] + used;
	used += size;
	return data;
}

void R_FrameAllocReset( void ) {
	frameBlock[smpFrame] = frameUsed[smpFrame] = 0;
}

void R_FrameAllocFree( void ) {
	for ( int i = 0; i < 2; i++ ) {
		for ( byte *block : frameBlocks[i] ) {
			delete[] block;
		}
		frameBlocks[i].clear();
		frameBlock[i] = frameUsed[i] = 0;
	}
}


enum smpJob_t { SMP_IDLE, SMP_DRAW, SMP_RELEASE, SMP_QUIT };

struct smpError_t {};

static std::thread				*smpThread;
static thread_local bool		onThread;
// never destroyed: exit() would hang on them while the thread waits
static std::mutex				&smpLock = *new std::mutex;
static std::condition_variable	&wakeThread = *new std::condition_variable, &wakeMain = *new std::condition_variable;
static smpJob_t					smpJob;
static const void				*smpCommands;
static bool						threadHasGL;	// only touched while the thread is idle, or by it
static bool						oneCore;
static std::atomic<bool>		smpFailed;		// the system refused the thread, or OpenGL on it

static decltype( refimport_t::Printf )	enginePrintf;
static decltype( refimport_t::Error )	engineError;
static std::vector<std::pair<int, std::string>>	smpMessages;	// written by the thread, read while it is idle
static std::string				smpErrorText;
static int						smpErrorLevel;
static bool						smpErrorPending;

bool SMP_Active( void ) { return smpThread != NULL; }
bool SMP_OnThread( void ) { return onThread; }
void SMP_DrawOnOneCore( void ) { oneCore = true; }

static void QDECL SMP_Printf( int level, const char *fmt, ... ) {
	char	text[MAXPRINTMSG];
	va_list	args;

	va_start( args, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, args );
	va_end( args );

	if ( onThread ) {
		smpMessages.emplace_back( level, text );
	} else {
		enginePrintf( level, "%s", text );
	}
}

static void NORETURN QDECL SMP_Error( int level, const char *fmt, ... ) {
	char	text[MAXPRINTMSG];
	va_list	args;

	va_start( args, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, args );
	va_end( args );

	if ( onThread ) {
		smpErrorLevel = level;
		smpErrorText = text;
		smpErrorPending = true;
		throw smpError_t();
	}
	engineError( level, "%s", text );
}

void SMP_HookImports( void ) {
	enginePrintf = ri.Printf;
	engineError = ri.Error;
	ri.Printf = SMP_Printf;
	ri.Error = SMP_Error;
}

static void SMP_Thread( void ) {
	std::unique_lock<std::mutex> lock( smpLock );

	onThread = true;
	while ( 1 ) {
		wakeThread.wait( lock, [] { return smpJob != SMP_IDLE; } );
		const smpJob_t job = smpJob;
		lock.unlock();

		if ( job == SMP_DRAW ) {
			if ( !threadHasGL ) {
				threadHasGL = true;	// even if refused: the main thread has to take it back
				if ( !ri.WIN_GL_MakeCurrent( qtrue ) ) {
					smpFailed = true;
				}
			}
			try {
				if ( !smpFailed ) {
					RB_ExecuteRenderCommands( smpCommands );
				}
			} catch ( const smpError_t & ) {
			}
			R_FrameDrawn();
		} else if ( threadHasGL ) {
			ri.WIN_GL_MakeCurrent( qfalse );
			threadHasGL = false;
		}

		lock.lock();
		smpJob = SMP_IDLE;
		wakeMain.notify_one();
		if ( job == SMP_QUIT ) {
			return;
		}
	}
}

static void SMP_Post( smpJob_t job ) {
	{
		std::lock_guard<std::mutex> lock( smpLock );
		smpJob = job;
	}
	wakeThread.notify_one();
}

void SMP_Wait( void ) {
	if ( !smpThread || onThread ) {
		return;
	}
	{
		std::unique_lock<std::mutex> lock( smpLock );
		wakeMain.wait( lock, [] { return smpJob == SMP_IDLE; } );
	}
	if ( !smpMessages.empty() ) {
		std::vector<std::pair<int, std::string>> messages;

		messages.swap( smpMessages );
		for ( const auto &message : messages ) {
			enginePrintf( message.first, "%s", message.second.c_str() );
		}
	}
}

void SMP_Sync( void ) {
	if ( !smpThread || onThread ) {
		return;
	}
	SMP_Wait();
	if ( threadHasGL ) {
		SMP_Post( SMP_RELEASE );
		SMP_Wait();
		ri.WIN_GL_MakeCurrent( qtrue );
	}
}

void SMP_Go( const void *commands ) {
	if ( !threadHasGL ) {
		ri.WIN_GL_MakeCurrent( qfalse );
	}
	smpCommands = commands;
	SMP_Post( SMP_DRAW );
}

bool SMP_ErrorPending( void ) { return smpErrorPending; }

void SMP_RaiseError( void ) {
	if ( smpErrorPending ) {
		smpErrorPending = false;
		engineError( smpErrorLevel, "%s", smpErrorText.c_str() );
	}
}

bool SMP_CanHandOver( void ) {
	const bool can = smpThread && !oneCore && !window.blackBars && !ri.WIN_ChangesPending() && r_ignoreGLErrors->integer &&
		!r_skipBackEnd->integer && !r_measureOverdraw->integer && !r_showImages->integer && !r_speeds->integer && !r_logFile->integer;

	oneCore = false;
	return can;
}

void SMP_Stop( void ) {
	if ( !smpThread || onThread ) {
		return;
	}
	SMP_Sync();
	SMP_Post( SMP_QUIT );
	smpThread->join();
	delete smpThread;
	smpThread = NULL;
	smpJob = SMP_IDLE;
	if ( smpErrorPending ) {	// too late to raise it
		smpErrorPending = false;
		enginePrintf( PRINT_WARNING, "%s\n", smpErrorText.c_str() );
	}
}

void SMP_Update( void ) {
#ifdef __APPLE__
	const bool want = false;	// SDL waits for the main thread there
#else
	const bool want = r_potato->integer >= 2 && !smpFailed;
#endif

	if ( want && !smpThread ) {
		threadHasGL = false;
		smpJob = SMP_IDLE;
		try {
			smpThread = new std::thread( SMP_Thread );
		} catch ( ... ) {
			smpThread = NULL;
			smpFailed = true;
			ri.Printf( PRINT_WARNING, "r_potato: no thread to draw on, using one core\n" );
		}
	} else if ( !want && smpThread ) {
		SMP_Wait();
		const bool failed = smpErrorPending;
		smpErrorPending = false;
		SMP_Stop();
		if ( smpFailed ) {
			ri.Printf( PRINT_WARNING, "r_potato: no OpenGL on a second thread, using one core\n" );
		}
		smpErrorPending = failed;
		SMP_RaiseError();
	}
}
