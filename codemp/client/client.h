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

#pragma once

// client.h -- primary header for client

#include "qcommon/q_shared.h"
#include "qcommon/qcommon.h"
#include "rd-common/tr_public.h"
#include "keys.h"
#include "snd_public.h"
#include "game/bg_public.h"
#include "cgame/cg_public.h"
#include "ui/ui_public.h"

#define	RETRANSMIT_TIMEOUT	3000	// time between connection packet retransmits

// file full of random crap that gets used to create ja_guid
#define QKEY_FILE "jakey"
#define QKEY_SIZE 2048

// Wind
extern vec3_t cl_windVec;

// snapshots are a view of the server at a given time
typedef struct clSnapshot_s {
	qboolean		valid;			// cleared if delta parsing was invalid
	int				snapFlags;		// rate delayed and dropped commands

	int				serverTime;		// server time the message is valid for (in msec)

	int				messageNum;		// copied from netchan->incoming_sequence
	int				deltaNum;		// messageNum the delta is from
	int				ping;			// time from when cmdNum-1 was sent to time packet was reeceived
	byte			areamask[MAX_MAP_AREA_BYTES];		// portalarea visibility bits

	int				cmdNum;			// the next cmdNum the server is expecting
	playerState_t	ps;						// complete information about the current player at this time
	playerState_t	vps; //vehicle I'm riding's playerstate (if applicable) -rww

	int				numEntities;			// all of the entities that need to be presented
	int				parseEntitiesNum;		// at the time of this snapshot

	int				serverCommandNum;		// execute all commands up to this before
											// making the snapshot current
} clSnapshot_t;



/*
=============================================================================

the clientActive_t structure is wiped completely at every
new gamestate_t, potentially several times during an established connection

=============================================================================
*/

typedef struct outPacket_s {
	int		p_cmdNumber;		// cl.cmdNumber when packet was sent
	int		p_serverTime;		// usercmd->serverTime when packet was sent
	int		p_realtime;			// cls.realtime when packet was sent
} outPacket_t;

// the parseEntities array must be large enough to hold PACKET_BACKUP frames of
// entities, so that when a delta compressed message arives from the server
// it can be un-deltad from the original
#define	MAX_PARSE_ENTITIES	( PACKET_BACKUP * MAX_SNAPSHOT_ENTITIES )

extern int g_console_field_width;

typedef struct clientActive_s {
	int			timeoutcount;		// it requres several frames in a timeout condition
									// to disconnect, preventing debugging breaks from
									// causing immediate disconnects on continue
	clSnapshot_t	snap;			// latest received from server

	int			serverTime;			// may be paused during play
	int			oldServerTime;		// to prevent time from flowing bakcwards
	int			oldFrameServerTime;	// to check tournament restarts
	int			serverTimeDelta;	// cl.serverTime = cls.realtime + cl.serverTimeDelta
									// this value changes as net lag varies
	qboolean	extrapolatedSnapshot;	// set if any cgame frame has been forced to extrapolate
									// cleared when CL_AdjustTimeDelta looks at it
	qboolean	newSnapshots;		// set on parse of any valid packet

	// measured snapshot stream (ms, EWMA 1/8 over consecutive messages), 0 until sampled
	float		snapInterval;
	float		snapJitter;
	int			snapLastMessageNum;
	int			snapLastServerTime;
	int			snapLastRealtime;
	float		timeDeltaFrac;		// sub-ms remainder of scaled time delta steps
	int			lastAdjustServerTime;	// cl.snap.serverTime at the previous CL_AdjustTimeDelta

	gameState_t	gameState;			// configstrings
	char		mapname[MAX_QPATH];	// extracted from CS_SERVERINFO

	int			parseEntitiesNum;	// index (not anded off) into cl_parse_entities[]

	int			mouseDx[2], mouseDy[2];	// added to by mouse events
	int			mouseIndex;
	int			joystickAxis[MAX_JOYSTICK_AXIS];	// set by joystick events

	// cgame communicates a few values to the client system
	int			cgameUserCmdValue;	// current weapon to add to usercmd_t
	vec3_t		cgameViewAngleForce;
	int			cgameViewAngleForceTime;
	float		cgameSensitivity;

	int			cgameForceSelection;
	int			cgameInvenSelection;

	qboolean	gcmdSendValue;
	qboolean	gcmdSentValue;
	byte		gcmdValue;
	uint32_t	gcmdsDesiredThisFrame;
	uint32_t	gcmdsPending;

	// cmds[cmdNumber] is the predicted command, [cmdNumber-1] is the last
	// properly generated command
	usercmd_t	cmds[CMD_BACKUP];	// each mesage will send several old cmds
	int			cmdNumber;			// incremented each frame, because multiple
									// frames may need to be packed into a single packet

	outPacket_t	outPackets[PACKET_BACKUP];	// information about each packet we have sent out

	// the client maintains its own idea of view angles, which are
	// sent to the server each frame.  It is cleared to 0 upon entering each level.
	// the server sends a delta each frame which is added to the locally
	// tracked view angles to account for standing on rotating objects,
	// and teleport direction changes
	vec3_t		viewangles;

	int			serverId;			// included in each client message so the server
												// can tell if it is for a prior map_restart
	// big stuff at end of structure so most offsets are 15 bits or less
	clSnapshot_t	snapshots[PACKET_BACKUP];

	entityState_t	entityBaselines[MAX_GENTITIES];	// for delta compression when not in previous frame

	entityState_t	parseEntities[MAX_PARSE_ENTITIES];

	char			*mSharedMemory;

#if defined(DISCORD) && !defined(_DEBUG)
	struct {
		qboolean		needPassword;
		char			hostName[MAX_HOSTNAMELENGTH];
		char			mapName[MAX_QPATH];
		int				gametype;
		int				timelimit;
		int				playerCount;
		int				redTeam;
		int				blueTeam;
		int				specCount;
		int				botCount;
		int				maxPlayers;
		char			fs_game[MAX_QPATH];
		int				myTeam;
		int				redScore;
		int				blueScore;
		int				levelStartTime;
	} discord;
#endif
	qboolean		extendedTalk;	// set by cgame, read through CL_ExtendedTalk
} clientActive_t;

extern	clientActive_t		cl;

#define MAX_HEIGHTMAP_SIZE	16000

typedef struct
{
	int			mType;
	int			mSide;
	vec3_t		mOrigin;

} rmAutomapSymbol_t;

#define	MAX_AUTOMAP_SYMBOLS	512

/*
=============================================================================

the clientConnection_t structure is wiped when disconnecting from a server,
either to go to a full screen console, play a demo, or connect to a different server

A connection can be to either a server through the network layer or a
demo through a file.

=============================================================================
*/


typedef struct clientConnection_s {

	int			clientNum;
	int			lastPacketSentTime;			// for retransmits during connection
	int			lastPacketTime;				// for timeouts

	netadr_t	serverAddress;
	int			connectTime;				// for connection retransmits
	int			connectPacketCount;			// for display on connection dialog
	char		serverMessage[MAX_STRING_TOKENS];	// for display on connection dialog

	int			challenge;					// from the server to use for connecting
	int			checksumFeed;				// from the server for checksum calculations

	// these are our reliable messages that go to the server
	int			reliableSequence;
	int			reliableAcknowledge;		// the last one the server has executed
	char		reliableCommands[MAX_RELIABLE_COMMANDS][MAX_STRING_CHARS];

	// server message (unreliable) and command (reliable) sequence
	// numbers are NOT cleared at level changes, but continue to
	// increase as long as the connection is valid

	// message sequence is used by both the network layer and the
	// delta compression layer
	int			serverMessageSequence;

	// reliable messages received from server
	int			serverCommandSequence;
	int			lastExecutedServerCommand;		// last server command grabbed or executed with CL_GetServerCommand
	char		serverCommands[MAX_RELIABLE_COMMANDS][MAX_STRING_CHARS];

	// file transfer from server
	fileHandle_t download;
	char		downloadTempName[MAX_OSPATH];
	char		downloadName[MAX_OSPATH];
	int			downloadNumber;
	int			downloadBlock;	// block we are waiting for
	int			downloadCount;	// how many bytes we got
	int			downloadSize;	// how many bytes we got
	char		downloadList[MAX_INFO_STRING]; // list of paks we need to download
	qboolean	downloadRestart;	// if true, we need to do another FS_Restart because we downloaded a pak

	// demo information
	char		demoName[MAX_OSPATH];
	qboolean	spDemoRecording;
	qboolean	demorecording;
	qboolean	demoplaying;
	qboolean	demowaiting;	// don't record until a non-delta message is received
	qboolean	firstDemoFrameSkipped;
	fileHandle_t	demofile;

	int			timeDemoFrames;		// counter of rendered frames
	int			timeDemoStart;		// cls.realtime before first frame
	int			timeDemoBaseTime;	// each frame will be at this time + frameNum * 50

	float		aviVideoFrameRemainder;
	float		aviSoundFrameRemainder;

	qboolean	demoRewinding;				// suppresses the cgame reload a gamestate parse would normally cause
	float		demoTimescaleRemainder;

	// big stuff at end of structure so most offsets are 15 bits or less
	netchan_t	netchan;
} clientConnection_t;

extern	clientConnection_t clc;

/*
==================================================================

the clientStatic_t structure is never wiped, and is used even when
no client connection is active at all

==================================================================
*/

typedef struct ping_s {
	netadr_t	adr;
	int			start;
	int			time;
	char		info[MAX_INFO_STRING];
} ping_t;

typedef struct serverInfo_s {
	netadr_t	adr;
	char	  	hostName[MAX_NAME_LENGTH];
	char	  	mapName[MAX_NAME_LENGTH];
	char	  	game[MAX_NAME_LENGTH];
	int			netType;
	int			gameType;
	int		  	clients;
	int		  	maxClients;
	int			minPing;
	int			maxPing;
	int			ping;
	qboolean	visible;
	qboolean	needPassword;
	int			trueJedi;
	int			weaponDisable;
	int			forceDisable;
	int			humans, bots;
} serverInfo_t;

typedef struct clientStatic_s {
	connstate_t	state;				// connection status

	char		servername[MAX_OSPATH];		// name of server from original connect (used by reconnect)

	// when the server clears the hunk, all of these must be restarted
	qboolean	rendererStarted;
	qboolean	soundStarted;
	qboolean	soundRegistered;
	qboolean	uiStarted;
	qboolean	cgameStarted;

	int			framecount;
	int			frametime;			// msec since last frame

	int			realtime;			// ignores pause
	int			realFrametime;		// ignoring pause, so console always works

#if defined(DISCORD) && !defined(_DEBUG)
	qboolean	discordInitialized;
	int			discordUpdateTime;
#endif

	int			numlocalservers;
	serverInfo_t	localServers[MAX_OTHER_SERVERS];

	int			numglobalservers;
	serverInfo_t  globalServers[MAX_GLOBAL_SERVERS];
	// additional global servers
	int			numGlobalServerAddresses;
	netadr_t		globalServerAddresses[MAX_GLOBAL_SERVERS];

	int			numfavoriteservers;
	serverInfo_t	favoriteServers[MAX_OTHER_SERVERS];

	int			numrecentservers;
	serverInfo_t	recentServers[MAX_RECENT_SERVERS];	// newest first

	int pingUpdateSource;		// source currently pinging or updating

	// update server info
	netadr_t	updateServer;
	char		updateChallenge[MAX_TOKEN_CHARS];
	char		updateInfoString[MAX_INFO_STRING];

	netadr_t	authorizeServer;

	// rendering info
	glconfig_t	glconfig;
	// Physical window resolution, as reported by the renderer via CL_SetRealResolution().
	// May differ from glconfig.vidWidth/vidHeight, which a renderer can repoint at an
	// internal render-scaled target (e.g. rd-vulkan's r_renderScale/r_ext_supersample).
	// 0 until a renderer actually reports it, meaning "same as glconfig" -- see
	// CL_RealVidWidth()/CL_RealVidHeight() below.
	int			realVidWidth;
	int			realVidHeight;
	qhandle_t	consoleFonts[2][2][2];
	qhandle_t	whiteShader;
	qhandle_t	consoleShader;
	float		widthRatioCoef;
} clientStatic_t;

#define	CON_TEXTSIZE	0x300000 //was 32768
#define	NUM_CON_TIMES	4

typedef struct console_s {
	qboolean	initialized;

	short	text[CON_TEXTSIZE];
	byte	wrapped[CON_TEXTSIZE / 8];	// bit per row: started by a line wrap
	byte	wrapSpace[CON_TEXTSIZE / 8];	// that wrap replaced a space
	int		current;		// line where next message will be printed
	int		x;				// offset in current line for next print
	int		display;		// bottom of console displays this line

	int 	linewidth;		// characters across screen
	int		totallines;		// total lines in console scrollback

	float	xadjust;		// for wide aspect screens
	float	yadjust;		// for wide aspect screens

	float	displayFrac;	// aproaches finalFrac at scr_conspeed
	float	finalFrac;		// 0.0 to 1.0 lines of console to display

	int		vislines;		// in scanlines

	int		times[NUM_CON_TIMES];	// cls.realtime time the line was generated
								// for transparent notify lines
	vec4_t	color;

	int     notifyHead;                // current index for notify lines
	int     notifyIndex[NUM_CON_TIMES];  // maps to con.current line number
	int     notifyTime[NUM_CON_TIMES];   // timestamps for those lines
} console_t;

extern	clientStatic_t		cls;

// The console/notify-area font size (cl_consoleFontSize/cl_topLeftFontSize) is expressed in
// real on-screen pixels, so it must be measured against the true window size, not
// cls.glconfig.vidWidth/vidHeight -- those can be repointed at an internal render-scaled
// target by the active renderer (see CL_SetRealResolution). Falls back to glconfig when no
// renderer has reported a real size (e.g. rd-vanilla/rd-rend2, which don't decouple the two).
static inline int CL_RealVidWidth( void )  { return cls.realVidWidth  ? cls.realVidWidth  : cls.glconfig.vidWidth; }
static inline int CL_RealVidHeight( void ) { return cls.realVidHeight ? cls.realVidHeight : cls.glconfig.vidHeight; }

extern	refexport_t		*re;		// interface to refresh .dll

//
// cvars
//
extern	cvar_t	*cl_consoleFontSize;
extern	cvar_t	*cl_topLeftFontSize;
extern	cvar_t	*cl_useToggle;
extern	cvar_t	*cl_attackToggle;

extern	cvar_t	*cl_nodelta;
extern	cvar_t	*cl_debugMove;
extern	cvar_t	*cl_noprint;
extern	cvar_t	*cl_consoleFeedYBase;
extern	cvar_t	*cl_consoleFeedYOffset;
extern	cvar_t	*cl_timegraph;
extern	cvar_t	*cl_maxpackets;
extern	cvar_t	*cl_packetdup;
extern	cvar_t	*cl_shownet;
extern	cvar_t	*cl_showSend;
extern	cvar_t	*cl_timeNudge;
extern	cvar_t	*cl_enableTimeNudge;
extern	cvar_t	*cl_showTimeDelta;
extern	cvar_t	*cl_demoTimeFrac;
extern	cvar_t	*cl_demoTimeDebug;
extern	cvar_t	*cl_demoKeyframeMB;
#define DEMOKF_BUDGET_MB	64
void CL_PlayDemo_f( void );
void CL_DemoRestart_f( void );
void CL_DemoSeekServer_f( void );
#ifdef DEMO_DEBUG
void CL_DemoRawGolden_f( void );
#endif
void CL_DuckHoldCatcherChange( int oldCatcher, int newCatcher );
extern	cvar_t	*cl_keycatchLock;

extern	cvar_t	*cl_yawspeed;
extern	cvar_t	*cl_pitchspeed;
extern	cvar_t	*cl_run;
extern	cvar_t	*cl_anglespeedkey;

extern	cvar_t	*cl_sensitivity;
extern	cvar_t	*cl_freelook;

extern	cvar_t	*cl_mouseAccel;
extern	cvar_t	*cl_mouseAccelOffset;
extern	cvar_t	*cl_mouseAccelStyle;
extern	cvar_t	*cl_showMouseRate;

extern	cvar_t	*m_pitchVeh;
extern	cvar_t	*m_pitch;
extern	cvar_t	*m_yaw;
extern	cvar_t	*m_forward;
extern	cvar_t	*m_side;
extern	cvar_t	*m_filter;

extern	cvar_t	*cl_commandSize;

extern	cvar_t	*cl_timedemo;
extern	cvar_t	*cl_aviFrameRate;
extern	cvar_t	*cl_aviMotionJpeg;
extern	cvar_t	*cl_avi2GBLimit;

extern	cvar_t	*cl_forceavidemo;

extern	cvar_t	*cl_activeAction;

extern	cvar_t	*cl_allowDownload;
extern	cvar_t	*cl_allowAltEnter;
extern	cvar_t	*cl_shiftToggleConsole;
extern	cvar_t	*cl_allowOSClose;
extern	cvar_t	*cl_allowEnterCompletion;
extern	cvar_t	*cl_conXOffset;
extern	cvar_t	*cl_inGameVideo;

extern	cvar_t	*cl_consoleKeys;
extern	cvar_t	*cl_consoleUseScanCode;

extern  cvar_t  *cl_lanForcePackets;

#if defined(DISCORD) && !defined(_DEBUG)
extern cvar_t *cl_discord;
#endif

extern	cvar_t	*cl_drawRecording;

extern	cvar_t	*cg_languageFix;
extern	cvar_t	*cl_consoleFont;
extern	cvar_t	*cl_topLeftFont;

extern	cvar_t	*r_potato;
extern	cvar_t	*cl_ratioFix;
#define CL_RatioFix() RatioFixInEffect( cl_ratioFix->integer, cls.glconfig.vidWidth, cls.glconfig.vidHeight )

extern	cvar_t	*cl_fixSimultaneousInputs;
extern	cvar_t	*ui_forceAlignment;

//=================================================

//
// cl_main
//
void CL_SetRecordConfigstring( int index, const char *value );

void CL_Init (void);
void CL_FlushMemory(void);
qboolean CL_HoldFrame( qboolean hold );
void CL_HeldFrameArrived( void );
void CL_HoldMenu( void );
qboolean CL_HoldChat( const char *cmd );
void CL_DropHeldFrame( void );
qboolean CL_FrameHeld( void );
int CL_KeepBlock( void *data, int size, qboolean store );
void CL_ShutdownAll( qboolean shutdownRef );
void CL_AddReliableCommand( const char *cmd, qboolean isDisconnectCmd );

void CL_StartHunkUsers( void );

qboolean CL_GetSnapshot( int snapshotNumber, snapshot_t *snapshot );
qboolean CL_GetDefaultState( int index, entityState_t *state );
qboolean CL_GetServerCommand( int serverCommandNumber );
qboolean CL_GetUserCmd( int cmdNumber, usercmd_t *ucmd );
void CL_SetUserCmdValue( int userCmdValue, float sensitivityScale, float mPitchOverride, float mYawOverride, float mSensitivityOverride, int fpSel, int invenSel );

void CL_Disconnect_f (void);
void CL_GetChallengePacket (void);
void CL_Vid_Restart_f( void );
void CL_Snd_Restart_f (void);
void CL_StartDemoLoop( void );
void CL_NextDemo( void );
void CL_DemoCacheClear( void );
int  CL_DemoParsingSegment( void );
void CL_DemoNoteStreamSegment( void );
int  CL_DemoLoadedSegment( void );
void CL_DemoSetLoadedSegment( int fileOffset );

// the demo playback service -- cg_demoapi.h; implemented in cl_demo_api.cpp
void CL_DemoApiDetach( void );
void CL_DemoRelease( void );
qboolean CL_DemoApiSetClientTime( void );
qboolean CL_DemoApiGetGameState( gameState_t *gs );
int  CL_DemoApiGetInfo( demoApiInfo_t *out );
int  CL_DemoApiLevelStarts( int first, demoApiLevelStart_t *out, int max );
int  CL_DemoApiFrameClock( demoApiClock_t *out );
int  CL_DemoApiEvents( demoApiEventCursor_t *c, entityState_t *out );
void CL_SetGameDir( const char *newGameDir );
void CL_DemoSetConsumedKeys( const int *keys, int count );
int  CL_DemoApiEnsure( demoApiEnsure_t *e );
extern qboolean demoApiServiceDemo;
int  CL_DemoApiFindSnapshot( int serverTime, int mode );
int  CL_DemoApiGetSnapshot( int serverTime, snapshot_t *out );

// the capture service -- cg_capture.h; implemented in cl_capture.cpp
typedef struct captureState_s {
	qboolean		targetActive;
	captureTarget_t	target;
	qboolean		clockActive;
	captureClock_t	clock;
	float			remainder;
	int				frameCounter;		// frames since SETCLOCK
	qboolean		grabPending;		// grabs not yet polled
	int				grabFrameNum;		// cl_demoFrameNum of the newest grab
	int				grabFormat;
	qboolean		audioActive;
	int				audioFrameCounter;
	qboolean		speakerMute;
	int				notifyFrame;		// cls.framecount + 1 of the last grab that drew the notify lines
} captureState_t;
extern captureState_t cl_capture;
qboolean CL_CaptureActive( void );
qboolean CL_CaptureOwnsNotify( void );
qboolean CL_CaptureGetCaps( captureCaps_t *out );
qboolean CL_CaptureSetTarget( const captureTarget_t *t );
qboolean CL_CaptureSetClock( const captureClock_t *c );
qboolean CL_CaptureGrabFrame( byte *buffer, int bufSize, int pixelFormat );
qboolean CL_CapturePollFrame( captureFrameInfo_t *out, qboolean wait );
void     CL_CaptureReset( void );
int      CL_CaptureFrameMsec( float *exactMsec );
qboolean CL_CaptureMuteSpeakers( void );
qboolean CL_CapturePresentThisFrame( void );
qboolean CL_CaptureMixAudio( short *pcm, int maxFrames, int *outFrames, int flags );
int      CL_CaptureAudioControl( int op, int value );
qboolean CL_VulkanSupported( void );
const char *CL_NormalizeRendererName( const char *value );
const char *CL_RendererLibrary( void );
#define CL_RENDERER_CHECKED_CVAR "cl_haveCheckedRenderer"
qboolean CL_RequestRenderer( const char *name );
int  CL_DemoApiCommands( demoApiCmdCursor_t *c );
void CL_DemoApiSetTimeFraction( float g2Frac, float fxFrac, int sceneTime );

// the demo file scanner -- cg_demoscan.h; implemented in cl_demoscan.cpp
struct demoScanRequest_s;
struct demoScanResultHeader_s;
void CL_DemoScan_Init( void );
void CL_DemoScan_Shutdown( void );
void CL_DemoScan_CancelAll( void );
int  CL_DemoScan_Submit( const char *demoPath, const struct demoScanRequest_s *req );
int  CL_DemoScan_Poll( struct demoScanResultHeader_s *out, int max );
int  CL_DemoScan_Fetch( int jobId, void *buf, int bufSize );
int  CL_DemoScan_Control( int op, int jobId, int value );
void CL_DemoScan_RefreshLayout( void );

// cl_demopack_rec.cpp
extern cvar_t *cl_demoCompact;
int  CL_DemoPack_RecordStart( void );
void CL_DemoPack_RecordStop( void );
qboolean CL_DemoPack_FillLayout( struct dpLayout_s *L );
void CL_DemoPack_Write( int seq, const byte *data, int len, qboolean gamestateRecord );
#ifdef DEMO_DEBUG
int  CL_DemoScan_WaitJob( int jobId, demoScanResultHeader_t *out, int tries );
#endif
extern float cl_demoFxTimeFrac;
extern int cl_demoSceneTime;
void CL_DemoNoteGamestateParsed( void );
void CL_ReadDemoMessage( void );

void CL_InitDownloads(void);
void CL_NextDownload(void);

void CL_GetPing( int n, char *buf, int buflen, int *pingtime );
void CL_GetPingInfo( int n, char *buf, int buflen );
void CL_ClearPing( int n );
int CL_GetPingQueueCount( void );

void CL_InitRef( void );

int CL_ServerStatus( const char *serverAddress, char *serverStatusString, int maxLen );

#if defined(DISCORD) && !defined(_DEBUG)
void CL_DiscordInitialize(void);
void CL_DiscordShutdown(void);
void CL_DiscordUpdatePresence(void);
#endif

qboolean CL_CheckPaused(void);

//
// cl_input
//
typedef struct kbutton_s {
	int			down[2];		// key nums holding it down
	unsigned	downtime;		// msec timestamp
	unsigned	msec;			// msec down this frame if both a down and up happened
	qboolean	active;			// current state
	qboolean	wasPressed;		// set when down, not cleared when up
} kbutton_t;

void CL_InitInput (void);
void CL_ShutdownInput(void);
void CL_SendCmd (void);
void CL_ClearState (void);

void CL_WritePacket( void );

float CL_KeyState (kbutton_t *key);
const char *Key_KeynumToString( int keynum/*, qboolean bTranslate */ ); //note: translate is only called for menu display not configs

//
// cl_parse.c
//
extern int cl_connectedToPureServer;
extern int cl_connectedToCheatServer;

void CL_SystemInfoChanged( void );
void CL_ParseServerMessage( msg_t *msg );

//====================================================================

void	CL_ServerInfoPacket( netadr_t from, msg_t *msg );
void	CL_LocalServers_f( void );
void	CL_GlobalServers_f( void );
void	CL_FavoriteServers_f( void );
void	CL_Ping_f( void );
qboolean CL_UpdateVisiblePings_f( int source );


//
// console
//

void Con_CheckResize (void);
void Con_Init (void);
void Con_Shutdown(void);
void Con_Clear_f (void);
void Con_ToggleConsole_f (void);
void Con_DrawNotify (void);
void Con_ClearNotify (void);
void Con_RunConsole (void);
void Con_DrawConsole (void);
void Con_PageUp( void );
void Con_PageDown( void );
void Con_Top( void );
void Con_Bottom( void );
void Con_Close( void );

typedef struct conLayout_s {
	int		bottomRow;	// console row drawn at bottomY
	int		bottomY;	// top of the bottom text row, in pixels
	int		step;		// pixels between rows
	int		rows;		// rows drawn, bottom up
} conLayout_t;

void Con_GetLayout( int lines, conLayout_t *l );
int Con_RowWrap( int row );

//
// cl_consoleselect.cpp
//
qboolean ConSel_Active( void );
void ConSel_Cancel( void );
void ConSel_FocusChanged( qboolean focused );
void ConSel_MouseDelta( int dx, int dy );
qboolean ConSel_KeyDown( int key );
void ConSel_KeyUp( int key );
void ConSel_Frame( void );
void ConSel_Update( int lines, const conLayout_t *l );
void ConSel_DrawHighlight( const conLayout_t *l );
qboolean ConSel_DrawCorner( int lines, const char *version, const char *rendererLine );
void ConSel_DrawCursor( void );

// sdl_input.cpp
qboolean IN_GetAbsoluteCursor( int *x, int *y );
void IN_SetTextCursor( qboolean ibeam );


//
// cl_scrn.c
//
void	SCR_Init (void);
void	SCR_UpdateScreen (void);

// the screen being left fades out on top of the next one
typedef enum { FADE_NONE, FADE_START, FADE_CONNECT, FADE_LOAD, FADE_GAME, FADE_MENU } screenFade_t;
void	SCR_FadeFrom( screenFade_t kind );	// call before leaving a screen
void	SCR_CancelFade( void );
qboolean SCR_Fading( void );
void	SCR_StepLoadFade( void );
qboolean SCR_LoadFading( void );

void	SCR_DebugGraph (float value, int color);

int		SCR_GetBigStringWidth( const char *str );	// returns in virtual 640x480 coordinates

void	SCR_FillRect( float x, float y, float width, float height,
					 const float *color );
void	SCR_DrawPic( float x, float y, float width, float height, qhandle_t hShader );
void	SCR_DrawNamedPic( float x, float y, float width, float height, const char *picname );

void	SCR_DrawBigString( int x, int y, const char *s, float alpha, qboolean noColorEscape );			// draws a string with embedded color control characters with fade
void	SCR_DrawStringExt2(float x, float y, float charWidth, float charHeight, const char *string, float *setColor, qboolean forceColor, qboolean noColorEscape); //from jaMME
void	SCR_DrawBigStringColor( int x, int y, const char *s, vec4_t color, qboolean noColorEscape );	// ignores embedded color control characters
void	SCR_DrawSmallStringExt( int x, int y, const char *string, float *setColor, qboolean forceColor, qboolean noColorEscape );
int		SCR_Strlen(const char *str);
void	SCR_DrawSmallChar( int x, int y, int ch );
void	SCR_DrawSmallChar_ConsoleNotify( int x, int y, int ch );
void	SCR_DrawSmallCharF( float x, float y, float w, float h, int ch );


//
// cl_cin.c
//

void CL_PlayCinematic_f( void );
void SCR_DrawCinematic (void);
void SCR_RunCinematic (void);
void SCR_StopCinematic (void);
int CIN_PlayCinematic( const char *arg0, int xpos, int ypos, int width, int height, int bits);
e_status CIN_StopCinematic(int handle);
e_status CIN_RunCinematic (int handle);
void CIN_DrawCinematic (int handle);
void CIN_SetExtents (int handle, int x, int y, int w, int h);
void CIN_SetLooping (int handle, qboolean loop);
void CIN_UploadCinematic(int handle);
void CIN_CloseAllVideos(void);

//
// cl_cgame.c
//
void CL_InitCGame( void );
void CL_ShutdownCGame( void );
qboolean CL_GameCommand( void );
void CL_CGameRendering( stereoFrame_t stereo );
void CL_SetCGameTime( void );
void CL_FirstSnapshot( void );
void CL_BecomeActive( void );
void CL_ShaderStateChanged(void);

//
// cl_ui.c
//
void CL_InitUI( void );
void CL_ShutdownUI( void );
int Key_GetCatcher( void );
void Key_SetCatcher( int catcher );
void LAN_LoadCachedServers();
void LAN_SaveServersToCache();
void LAN_InitRecentServers( void );
void LAN_SetRecentServerName( netadr_t adr, const char *name );
void LAN_SetServerCountry( netadr_t adr, const char *country );
void CL_UpdateJumpList( void );
void LAN_AddRecentServer( netadr_t adr, const char *name );


//
// cl_net_chan.c
//
void CL_Netchan_Transmit( netchan_t *chan, msg_t* msg);	//int length, const byte *data );
void CL_Netchan_TransmitNextFragment( netchan_t *chan );
qboolean CL_Netchan_Process( netchan_t *chan, msg_t *msg );

//
// cl_avi.c
//
qboolean CL_OpenAVIForWriting( const char *filename );
void CL_TakeVideoFrame( void );
void CL_WriteAVIVideoFrame( const byte *imageBuffer, int size );
void CL_WriteAVIAudioFrame( const byte *pcmBuffer, int size );
qboolean CL_CloseAVI( void );
void CL_FreeStaleAVIBuffers( void );
qboolean CL_VideoRecording( void );
