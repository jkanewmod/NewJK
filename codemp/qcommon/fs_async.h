#pragma once

// file writes queued to a thread of their own; the main thread never waits on the disk for them

#include <stdio.h>
#include "qcommon/q_shared.h"

int		FSA_Open( const char *osPath, const char *qpath, qboolean replace );
void	FSA_Write( int stream, const void *data, int len );
void	FSA_Flush( int stream );			// waits until it is on disk
void	FSA_Close( int stream );
FILE	*FSA_Detach( int stream );			// waits, then hands the file over for ordinary use
void	FSA_WaitName( const char *qpath );	// waits for queued writes to this game path, if any
void	FSA_WaitOSPath( const char *osPath );
void	FSA_Shutdown( void );				// finishes everything queued
void	FSA_ExitDrain( void );				// the same at process exit, bounded
qboolean FSA_Failed( int stream );
void	FSA_Frame( void );
