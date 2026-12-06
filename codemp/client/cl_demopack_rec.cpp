// compact demo recording: demo messages go through cl_demopack on their way to the file

#include "client.h"
#include "cl_demopack.h"

cvar_t	*cl_demoCompact;

static dpLayout_t	recLayout;
static demoPack_t	*recPack;
static qboolean		recFirst;
static int			recGamestateSeq;
static byte			recOut[MAX_MSGLEN];

qboolean CL_DemoPack_FillLayout( dpLayout_t *L ) {
	int offsets[DP_MAX_FIELDS], bits[DP_MAX_FIELDS];
	int	i, t, n;

	Com_Memset( L, 0, sizeof( *L ) );
	n = MSG_FieldOffsets( 0, offsets, bits, DP_MAX_FIELDS );
	L->numEnt = n;
	for ( i = 0; i < n; i++ ) {
		L->ent[i].offset = offsets[i];
		L->ent[i].bits = bits[i];
	}
	for ( t = 0; t < 3; t++ ) {
		n = MSG_FieldOffsets( t + 1, offsets, bits, DP_MAX_FIELDS );
		L->numPs[t] = n;
		for ( i = 0; i < n; i++ ) {
			L->ps[t][i].offset = offsets[i];
			L->ps[t][i].bits = bits[i];
		}
	}
	if ( !MSG_EntityFieldLayout( bits, DP_MAX_FIELDS, &L->floatIntBits ) ) {
		return qfalse;
	}
	return DP_BuildLayout( L, MSG_HuffDecodeTree() );
}

static void CL_DemoPack_RawRecord( int seq, const byte *data, int len ) {
	int sw;

	sw = LittleLong( seq );
	FS_Write( &sw, 4, clc.demofile );
	sw = LittleLong( len );
	FS_Write( &sw, 4, clc.demofile );
	FS_Write( data, len, clc.demofile );
}

void CL_DemoPack_RecordStop( void ) {
	DP_Free( recPack );
	recPack = NULL;
	DP_FreeLayout( &recLayout );
}

// the command sequence the demo's gamestate should name
int CL_DemoPack_RecordStart( void ) {
	CL_DemoPack_RecordStop();
	recGamestateSeq = clc.serverCommandSequence;
	if ( !cl_demoCompact || !cl_demoCompact->integer ) {
		return recGamestateSeq;
	}
	if ( !CL_DemoPack_FillLayout( &recLayout ) ) {
		return recGamestateSeq;
	}
	recPack = DP_New( &recLayout, DP_STRICT_BACKUP, DP_STRICT_PARSEMAX );
	if ( !recPack ) {
		DP_FreeLayout( &recLayout );
		return recGamestateSeq;
	}
	recFirst = qtrue;
	/*
	the gamestate holds the configstrings as cgame has made them, so it stands at the last command
	cgame ran; later ones are written out by CL_DemoPack_Missed
	*/
	if ( clc.lastExecutedServerCommand < recGamestateSeq
		&& recGamestateSeq - clc.lastExecutedServerCommand < MAX_RELIABLE_COMMANDS ) {
		recGamestateSeq = clc.lastExecutedServerCommand;
	}
	return recGamestateSeq;
}

static void CL_DemoPack_Feed( int seq, const byte *data, int len ) {
	const int out = DP_Message( recPack, seq, data, len, recOut, sizeof( recOut ) );

	if ( out < 0 ) {
		CL_DemoPack_RawRecord( seq, data, len );
	} else if ( out > 0 ) {
		CL_DemoPack_RawRecord( seq, recOut, out );
	}
}

/*
commands that came in after the gamestate was written and were acknowledged before the first
recorded message never reach a stock demo. give them a message of their own in front of it.
*/
static void CL_DemoPack_Missed( int seq ) {
	byte	data[MAX_MSGLEN];
	msg_t	buf;
	int		i, first = recGamestateSeq + 1;
	int		pending = 0;

	if ( first < clc.serverCommandSequence - MAX_RELIABLE_COMMANDS + 1 ) {
		first = clc.serverCommandSequence - MAX_RELIABLE_COMMANDS + 1;
	}
	for ( i = first; i <= clc.serverCommandSequence; i++ ) {
		if ( !pending ) {
			MSG_Init( &buf, data, sizeof( data ) );
			MSG_Bitstream( &buf );
			MSG_WriteLong( &buf, clc.reliableSequence );
		}
		MSG_WriteByte( &buf, svc_serverCommand );
		MSG_WriteLong( &buf, i );
		MSG_WriteString( &buf, clc.serverCommands[i & ( MAX_RELIABLE_COMMANDS - 1 )] );
		pending++;
		if ( buf.cursize > MAX_MSGLEN / 3 || i == clc.serverCommandSequence ) {
			MSG_WriteByte( &buf, svc_EOF );
			CL_DemoPack_Feed( seq, buf.data, buf.cursize );
			pending = 0;
		}
	}
}

void CL_DemoPack_Write( int seq, const byte *data, int len, qboolean gamestateRecord ) {
	if ( !recPack ) {
		CL_DemoPack_RawRecord( seq, data, len );
		return;
	}
	if ( recFirst && !gamestateRecord ) {
		recFirst = qfalse;
		CL_DemoPack_Missed( seq - 1 );
	}
	CL_DemoPack_Feed( seq, data, len );
}
