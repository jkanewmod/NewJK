#pragma once

// state the two halves of a frame would otherwise share: the front end fills buffers [smpFrame], the back end draws [smpBackFrame]
extern int							smpFrame, smpBackFrame;
extern backEndData_t				*backEndDataBuffers[2];

// the drawn frame's copies
extern color4ub_t					backStyleColors[MAX_LIGHT_STYLES];
extern float						backRangedFog;
extern int							backFrameCount;
extern int							backSkyboxPortal, backDrawSkyboxPortal;
extern std::vector<trRefEntity_t *>	backForceWhiteEnts;
extern std::vector<FullbrightEnt>	backFullbrightPlayers;

// what the game asked for, the back end draws with tr_distortion*
struct distortion_t {
	float		alpha, stretch;
	qboolean	prePost, negate;
};
extern distortion_t					frontDistortion;

bool SMP_Active( void );
bool SMP_OnThread( void );
void SMP_HookImports( void );	// messages and errors from the thread reach the engine on the main thread
void SMP_Sync( void );			// before OpenGL, or changing what is drawn from, on the main thread
void SMP_Wait( void );			// the thread is idle, but keeps OpenGL
void SMP_Go( const void *commands );
bool SMP_ErrorPending( void );	// ask while the thread is idle
void SMP_RaiseError( void );
void SMP_Update( void );		// follow r_potato, between frames
void SMP_Stop( void );
void SMP_DrawOnOneCore( void );	// the frame being filled needs the engine while it is drawn
bool SMP_CanHandOver( void );

void R_HandOverFrame( void );
void R_FrameDrawn( void );
const char *R_DrawnCvarString( const cvar_t *cvar );	// changing a cvar frees its string

// memory that lasts until the frame being filled has been drawn
void *R_FrameAlloc( size_t size );
void R_FrameAllocReset( void );
void R_FrameAllocFree( void );
