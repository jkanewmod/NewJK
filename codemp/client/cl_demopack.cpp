// compact rewriting of demo messages. see cl_demopack.h

#include "cl_demopack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DP_PAD				16					// readable zero bytes after a message
#define DP_MAX_CMDS			512
#define DP_STAT_WEAPONS		4
#define DP_HUFF_INTERNAL	257
#define DP_TEXT_MAX			( MAX_MSGLEN * 8 )	// command text of one message; a character takes a bit at least

// ---------------------------------------------------------------------------------------------
// layout

static void DP_WalkTree( dpLayout_t *L, const node_t *node, unsigned int code, int len, qboolean *bad ) {
	if ( !node || len > DP_HUFF_MAXLEN ) {
		*bad = qtrue;
		return;
	}
	if ( node->symbol == DP_HUFF_INTERNAL ) {
		DP_WalkTree( L, node->left, code, len + 1, bad );
		DP_WalkTree( L, node->right, code | ( 1u << len ), len + 1, bad );
		return;
	}
	if ( node->symbol < 0 || node->symbol > 255 ) {
		return;									// the not-yet-transmitted leaf
	}
	if ( len == 0 ) {
		*bad = qtrue;
		return;
	}
	L->huffCode[node->symbol] = code;
	L->huffLen[node->symbol] = len;
	if ( len > L->huffMaxLen ) {
		L->huffMaxLen = len;
	}
}

qboolean DP_BuildLayout( dpLayout_t *L, const void *huffTree ) {
	qboolean	bad = qfalse;
	int			i;

	memset( L->huffCode, 0, sizeof( L->huffCode ) );
	memset( L->huffLen, 0, sizeof( L->huffLen ) );
	L->huffMaxLen = 0;
	L->huffTable = NULL;
	DP_WalkTree( L, (const node_t *)huffTree, 0, 0, &bad );
	if ( bad || L->huffMaxLen < 1 ) {
		return qfalse;
	}
	for ( i = 0; i < 256; i++ ) {
		if ( !L->huffLen[i] ) {
			return qfalse;
		}
	}
	L->huffTable = (unsigned short *)calloc( (size_t)1 << L->huffMaxLen, sizeof( unsigned short ) );
	if ( !L->huffTable ) {
		return qfalse;
	}
	for ( i = 0; i < 256; i++ ) {
		const int		len = L->huffLen[i];
		unsigned int	hi;

		for ( hi = 0; hi < ( 1u << ( L->huffMaxLen - len ) ); hi++ ) {
			L->huffTable[L->huffCode[i] | ( hi << len )] = (unsigned short)( ( len << 8 ) | i );
		}
	}
	if ( L->numEnt <= 0 || L->numEnt > DP_MAX_FIELDS || L->numPs[0] <= 0 ) {
		return qfalse;
	}
	return qtrue;
}

void DP_FreeLayout( dpLayout_t *L ) {
	free( L->huffTable );
	L->huffTable = NULL;
}

// ---------------------------------------------------------------------------------------------
// bit reader: MSG_ReadBits of a compressed message. data must have DP_PAD readable bytes after cursize

typedef struct dpReader_s {
	const dpLayout_t	*L;
	const byte			*data;
	int					bit;
	int					cursize;
	qboolean			overflow;
} dpReader_t;

static inline unsigned int R_Peek( const dpReader_t *r ) {
	const byte *p = r->data + ( r->bit >> 3 );

	return ( ( (unsigned int)p[0] ) | ( (unsigned int)p[1] << 8 ) | ( (unsigned int)p[2] << 16 )
		| ( (unsigned int)p[3] << 24 ) ) >> ( r->bit & 7 );
}

static int R_Bits( dpReader_t *r, int bits ) {
	int			value = 0;
	int			i, nbits = 0;
	qboolean	sgn = qfalse;

	if ( bits < 0 ) {
		bits = -bits;
		sgn = qtrue;
	}
	if ( r->overflow || ( r->bit >> 3 ) > r->cursize ) {
		r->overflow = qtrue;
		return 0;
	}
	if ( bits & 7 ) {
		nbits = bits & 7;
		value = (int)( R_Peek( r ) & ( ( 1u << nbits ) - 1 ) );
		r->bit += nbits;
		bits -= nbits;
	}
	for ( i = 0; i < bits; i += 8 ) {
		unsigned int e;

		if ( ( r->bit >> 3 ) > r->cursize ) {
			r->overflow = qtrue;
			return 0;
		}
		e = r->L->huffTable[R_Peek( r ) & ( ( 1u << r->L->huffMaxLen ) - 1 )];
		if ( !( e >> 8 ) ) {
			r->overflow = qtrue;
			return 0;
		}
		value |= (int)( ( e & 255u ) << ( i + nbits ) );
		r->bit += (int)( e >> 8 );
	}
	if ( ( r->bit >> 3 ) + 1 > r->cursize ) {
		r->overflow = qtrue;					// MSG_Read* hand back -1 from here on
	}
	// the engine tests the byte part only, after the odd bits were taken off
	if ( sgn && bits > 0 && bits < 32 ) {
		if ( value & ( 1 << ( bits - 1 ) ) ) {
			value |= -1 ^ ( ( 1 << bits ) - 1 );
		}
	}
	return value;
}

static inline int R_Byte( dpReader_t *r ) { return (unsigned char)R_Bits( r, 8 ); }
static inline int R_Short( dpReader_t *r ) { return (short)R_Bits( r, 16 ); }
static inline int R_Long( dpReader_t *r ) { return R_Bits( r, 32 ); }

// ---------------------------------------------------------------------------------------------
// bit writer: MSG_WriteBits. the buffer starts zeroed

typedef struct dpWriter_s {
	const dpLayout_t	*L;
	byte				*data;
	int					bit;
	int					maxBits;
	qboolean			overflow;
} dpWriter_t;

static inline void W_Raw( dpWriter_t *w, unsigned int value, int n ) {		// n <= 24
	byte			*p = w->data + ( w->bit >> 3 );
	unsigned int	v = value << ( w->bit & 7 );

	p[0] |= (byte)v;
	p[1] |= (byte)( v >> 8 );
	p[2] |= (byte)( v >> 16 );
	p[3] |= (byte)( v >> 24 );
	w->bit += n;
}

static void W_Bits( dpWriter_t *w, int value, int bits ) {
	unsigned int	v = (unsigned int)value;
	int				i, nbits;

	if ( bits < 0 ) {
		bits = -bits;
	}
	if ( w->overflow || w->bit + 32 * 3 > w->maxBits ) {
		w->overflow = qtrue;
		return;
	}
	if ( bits != 32 ) {
		v &= ( 1u << bits ) - 1;
	}
	if ( bits & 7 ) {
		nbits = bits & 7;
		W_Raw( w, v & ( ( 1u << nbits ) - 1 ), nbits );
		v >>= nbits;
		bits -= nbits;
	}
	for ( i = 0; i < bits; i += 8 ) {
		W_Raw( w, w->L->huffCode[v & 255], w->L->huffLen[v & 255] );
		v >>= 8;
	}
}

static inline void W_Byte( dpWriter_t *w, int c ) { W_Bits( w, c, 8 ); }
static inline void W_Long( dpWriter_t *w, int c ) { W_Bits( w, c, 32 ); }

static void W_CopyBits( dpWriter_t *w, const byte *src, int from, int to ) {
	while ( from < to ) {
		const byte		*p = src + ( from >> 3 );
		int				n = to - from;
		unsigned int	v = ( ( (unsigned int)p[0] ) | ( (unsigned int)p[1] << 8 ) | ( (unsigned int)p[2] << 16 )
							| ( (unsigned int)p[3] << 24 ) ) >> ( from & 7 );

		if ( n > 16 ) {
			n = 16;
		}
		if ( w->bit + 32 * 3 > w->maxBits ) {
			w->overflow = qtrue;
			return;
		}
		W_Raw( w, v & ( ( 1u << n ) - 1 ), n );
		from += n;
	}
}

// ---------------------------------------------------------------------------------------------
// MSG_ReadDeltaEntity / MSG_WriteDeltaEntity / MSG_ReadDeltaPlayerstate / MSG_WriteDeltaPlayerstate

static qboolean R_DeltaEntity( dpReader_t *r, const entityState_t *from, entityState_t *to, int number ) {
	const dpLayout_t	*L = r->L;
	const dpField_t		*field;
	int					i, lc;
	const int			bias = 1 << ( L->floatIntBits - 1 );

	if ( R_Bits( r, 1 ) == 1 ) {
		memset( to, 0, sizeof( *to ) );
		to->number = MAX_GENTITIES - 1;
		return qtrue;
	}
	if ( R_Bits( r, 1 ) == 0 ) {
		if ( to != from ) {
			*to = *from;
		}
		to->number = number;
		return qtrue;
	}
	lc = R_Byte( r );
	if ( r->overflow || lc > L->numEnt ) {
		return qfalse;
	}
	to->number = number;
	for ( i = 0, field = L->ent; i < lc; i++, field++ ) {
		const int	*fromF = (const int *)( (const byte *)from + field->offset );
		int			*toF = (int *)( (byte *)to + field->offset );

		if ( !R_Bits( r, 1 ) ) {
			*toF = *fromF;
		} else if ( field->bits == 0 ) {
			if ( R_Bits( r, 1 ) == 0 ) {
				*(float *)toF = 0.0f;
			} else if ( R_Bits( r, 1 ) == 0 ) {
				*(float *)toF = (float)( R_Bits( r, L->floatIntBits ) - bias );
			} else {
				*toF = R_Bits( r, 32 );
			}
		} else {
			if ( R_Bits( r, 1 ) == 0 ) {
				*toF = 0;
			} else {
				*toF = R_Bits( r, field->bits );
			}
		}
	}
	for ( i = lc, field = &L->ent[lc]; i < L->numEnt; i++, field++ ) {
		const int	*fromF = (const int *)( (const byte *)from + field->offset );
		int			*toF = (int *)( (byte *)to + field->offset );

		*toF = *fromF;
	}
	return (qboolean)!r->overflow;
}

// writes a float the way the engine would, unless that would not read back as the same bits
static void W_Float( dpWriter_t *w, int raw, qboolean zeroBit ) {
	const int	bias = 1 << ( w->L->floatIntBits - 1 );
	float		f;
	int			trunc;
	float		back;

	memcpy( &f, &raw, sizeof( f ) );
	if ( zeroBit ) {
		if ( raw == 0 ) {
			W_Bits( w, 0, 1 );
			return;
		}
		W_Bits( w, 1, 1 );
	}
	if ( f > -100000.0f && f < 100000.0f ) {
		trunc = (int)f;
		back = (float)trunc;
		if ( memcmp( &back, &f, sizeof( f ) ) == 0 && trunc + bias >= 0 && trunc + bias < ( 1 << w->L->floatIntBits ) ) {
			W_Bits( w, 0, 1 );
			W_Bits( w, trunc + bias, w->L->floatIntBits );
			return;
		}
	}
	W_Bits( w, 1, 1 );
	W_Bits( w, raw, 32 );
}

static void W_DeltaEntity( dpWriter_t *w, const entityState_t *from, const entityState_t *to, qboolean force ) {
	const dpLayout_t	*L = w->L;
	const dpField_t		*field;
	int					i, lc = 0;

	if ( !to ) {
		W_Bits( w, from->number, GENTITYNUM_BITS );
		W_Bits( w, 1, 1 );
		return;
	}
	for ( i = 0, field = L->ent; i < L->numEnt; i++, field++ ) {
		if ( *(const int *)( (const byte *)from + field->offset ) != *(const int *)( (const byte *)to + field->offset ) ) {
			lc = i + 1;
		}
	}
	if ( lc == 0 ) {
		if ( !force ) {
			return;
		}
		W_Bits( w, to->number, GENTITYNUM_BITS );
		W_Bits( w, 0, 1 );
		W_Bits( w, 0, 1 );
		return;
	}
	W_Bits( w, to->number, GENTITYNUM_BITS );
	W_Bits( w, 0, 1 );
	W_Bits( w, 1, 1 );
	W_Byte( w, lc );
	for ( i = 0, field = L->ent; i < lc; i++, field++ ) {
		const int fromV = *(const int *)( (const byte *)from + field->offset );
		const int toV = *(const int *)( (const byte *)to + field->offset );

		if ( fromV == toV ) {
			W_Bits( w, 0, 1 );
			continue;
		}
		W_Bits( w, 1, 1 );
		if ( field->bits == 0 ) {
			W_Float( w, toV, qtrue );
		} else if ( toV == 0 ) {
			W_Bits( w, 0, 1 );
		} else {
			W_Bits( w, 1, 1 );
			W_Bits( w, toV, field->bits );
		}
	}
}

// table: 0 normal, 1 pilot, 2 vehicle. the pilot bit is in the stream for 0 and 1
static qboolean R_DeltaPlayerstate( dpReader_t *r, const playerState_t *from, playerState_t *to, qboolean vehicle,
		int *pilotOut ) {
	const dpLayout_t	*L = r->L;
	const dpField_t		*field, *fields;
	int					i, lc, bits, numFields, table;
	const int			bias = 1 << ( L->floatIntBits - 1 );
	static const playerState_t	zero = {};

	if ( !from ) {
		from = &zero;
	}
	*to = *from;
	if ( vehicle ) {
		table = 2;
	} else {
		table = R_Bits( r, 1 ) ? 1 : 0;
		if ( pilotOut ) {
			*pilotOut = table;
		}
	}
	fields = L->ps[table];
	numFields = L->numPs[table];
	lc = R_Byte( r );
	if ( r->overflow || lc > numFields ) {
		return qfalse;
	}
	for ( i = 0, field = fields; i < lc; i++, field++ ) {
		int *toF = (int *)( (byte *)to + field->offset );

		if ( !R_Bits( r, 1 ) ) {
			continue;							// *to started as *from
		}
		if ( field->bits == 0 ) {
			if ( R_Bits( r, 1 ) == 0 ) {
				*(float *)toF = (float)( R_Bits( r, L->floatIntBits ) - bias );
			} else {
				*toF = R_Bits( r, 32 );
			}
		} else {
			*toF = R_Bits( r, field->bits );
		}
	}
	if ( R_Bits( r, 1 ) ) {
		if ( R_Bits( r, 1 ) ) {
			bits = R_Bits( r, MAX_STATS );
			for ( i = 0; i < MAX_STATS; i++ ) {
				if ( bits & ( 1 << i ) ) {
					to->stats[i] = ( i == DP_STAT_WEAPONS ) ? R_Bits( r, MAX_WEAPONS ) : R_Short( r );
				}
			}
		}
		if ( R_Bits( r, 1 ) ) {
			bits = R_Bits( r, MAX_PERSISTANT );
			for ( i = 0; i < MAX_PERSISTANT; i++ ) {
				if ( bits & ( 1 << i ) ) {
					to->persistant[i] = R_Short( r );
				}
			}
		}
		if ( R_Bits( r, 1 ) ) {
			bits = R_Bits( r, MAX_AMMO_TRANSMIT );
			for ( i = 0; i < MAX_AMMO_TRANSMIT; i++ ) {
				if ( bits & ( 1 << i ) ) {
					to->ammo[i] = R_Short( r );
				}
			}
		}
		if ( R_Bits( r, 1 ) ) {
			bits = R_Bits( r, MAX_POWERUPS );
			for ( i = 0; i < MAX_POWERUPS; i++ ) {
				if ( bits & ( 1 << i ) ) {
					to->powerups[i] = R_Long( r );
				}
			}
		}
	}
	return (qboolean)!r->overflow;
}

static void W_DeltaPlayerstate( dpWriter_t *w, const playerState_t *from, const playerState_t *to, int table ) {
	const dpLayout_t	*L = w->L;
	const dpField_t		*field, *fields = L->ps[table];
	const int			numFields = L->numPs[table];
	int					i, lc = 0;
	int					statsbits = 0, persistantbits = 0, ammobits = 0, powerupbits = 0;
	static const playerState_t	zero = {};

	if ( !from ) {
		from = &zero;
	}
	if ( table != 2 ) {
		W_Bits( w, table, 1 );
	}
	for ( i = 0, field = fields; i < numFields; i++, field++ ) {
		if ( *(const int *)( (const byte *)from + field->offset ) != *(const int *)( (const byte *)to + field->offset ) ) {
			lc = i + 1;
		}
	}
	W_Byte( w, lc );
	for ( i = 0, field = fields; i < lc; i++, field++ ) {
		const int fromV = *(const int *)( (const byte *)from + field->offset );
		const int toV = *(const int *)( (const byte *)to + field->offset );

		if ( fromV == toV ) {
			W_Bits( w, 0, 1 );
			continue;
		}
		W_Bits( w, 1, 1 );
		if ( field->bits == 0 ) {
			W_Float( w, toV, qfalse );
		} else {
			W_Bits( w, toV, field->bits );
		}
	}
	for ( i = 0; i < MAX_STATS; i++ ) {
		if ( to->stats[i] != from->stats[i] ) statsbits |= 1 << i;
	}
	for ( i = 0; i < MAX_PERSISTANT; i++ ) {
		if ( to->persistant[i] != from->persistant[i] ) persistantbits |= 1 << i;
	}
	for ( i = 0; i < MAX_AMMO_TRANSMIT; i++ ) {
		if ( to->ammo[i] != from->ammo[i] ) ammobits |= 1 << i;
	}
	for ( i = 0; i < MAX_POWERUPS; i++ ) {
		if ( to->powerups[i] != from->powerups[i] ) powerupbits |= 1 << i;
	}
	if ( !statsbits && !persistantbits && !ammobits && !powerupbits ) {
		W_Bits( w, 0, 1 );
		return;
	}
	W_Bits( w, 1, 1 );
	if ( statsbits ) {
		W_Bits( w, 1, 1 );
		W_Bits( w, statsbits, MAX_STATS );
		for ( i = 0; i < MAX_STATS; i++ ) {
			if ( statsbits & ( 1 << i ) ) {
				W_Bits( w, to->stats[i], ( i == DP_STAT_WEAPONS ) ? MAX_WEAPONS : 16 );
			}
		}
	} else {
		W_Bits( w, 0, 1 );
	}
	if ( persistantbits ) {
		W_Bits( w, 1, 1 );
		W_Bits( w, persistantbits, MAX_PERSISTANT );
		for ( i = 0; i < MAX_PERSISTANT; i++ ) {
			if ( persistantbits & ( 1 << i ) ) W_Bits( w, to->persistant[i], 16 );
		}
	} else {
		W_Bits( w, 0, 1 );
	}
	if ( ammobits ) {
		W_Bits( w, 1, 1 );
		W_Bits( w, ammobits, MAX_AMMO_TRANSMIT );
		for ( i = 0; i < MAX_AMMO_TRANSMIT; i++ ) {
			if ( ammobits & ( 1 << i ) ) W_Bits( w, to->ammo[i], 16 );
		}
	} else {
		W_Bits( w, 0, 1 );
	}
	if ( powerupbits ) {
		W_Bits( w, 1, 1 );
		W_Bits( w, powerupbits, MAX_POWERUPS );
		for ( i = 0; i < MAX_POWERUPS; i++ ) {
			if ( powerupbits & ( 1 << i ) ) W_Long( w, to->powerups[i] );
		}
	} else {
		W_Bits( w, 0, 1 );
	}
}

// ---------------------------------------------------------------------------------------------
// the reader model: what CL_ParseServerMessage keeps of a demo, for a client with the given ring sizes

typedef struct dpSnap_s {
	qboolean		valid;
	/*
	valid, read from the frame its delta byte names, and that frame sound too. A reader with bigger
	rings then holds the same state. The other valid ones can be garbage: the search for a newer base
	below reads a delta against a frame the server never used, and bigger rings would not.
	*/
	qboolean		sound;
	int				snapFlags;
	int				serverTime;
	int				messageNum;
	int				deltaNum;
	int				areaLen;
	byte			areamask[MAX_MAP_AREA_BYTES];
	int				pilot;
	playerState_t	ps;
	playerState_t	vps;
	int				numEntities;
	int				parseEntitiesNum;
	int				serverCommandNum;
} dpSnap_t;

typedef struct dpClient_s {
	const dpLayout_t	*L;
	int					backup, mask;
	int					parseMax, parseMask;
	dpSnap_t			snap;
	dpSnap_t			*snapshots;
	entityState_t		*parseEntities;
	int					parseEntitiesNum;
	entityState_t		*baselines;
	int					serverCommandSequence;
	int					entLimit;					// a snapshot with more entities than this fails to parse, -1 = any
} dpClient_t;

typedef struct dpCmd_s {
	int			seq;
	int			textOfs, textLen;
	qboolean	isNew;
} dpCmd_t;

typedef struct dpMsg_s {
	int			ack;
	int			numCmds, numNew;
	dpCmd_t		cmds[DP_MAX_CMDS];
	int			numSnaps;
	dpSnap_t	snap;							// the last one parsed
	qboolean	clean;							// its base was the frame the delta byte names
	int			snapBit, endBit;				// first snapshot op .. after svc_EOF
	qboolean	plain;							// commands, then at most one snapshot, nothing else
	qboolean	gamestate;
	qboolean	error;
	int			cmdSeq, pe;						// reader state after the message
} dpMsg_t;

static qboolean C_Init( dpClient_t *c, const dpLayout_t *L, int backup, int parseMax ) {
	memset( c, 0, sizeof( *c ) );
	c->L = L;
	c->backup = backup;
	c->mask = backup - 1;
	c->parseMax = parseMax;
	c->parseMask = parseMax - 1;
	c->entLimit = -1;
	c->snapshots = (dpSnap_t *)calloc( backup, sizeof( dpSnap_t ) );
	c->parseEntities = (entityState_t *)calloc( parseMax, sizeof( entityState_t ) );
	c->baselines = (entityState_t *)calloc( MAX_GENTITIES, sizeof( entityState_t ) );
	return (qboolean)( c->snapshots && c->parseEntities && c->baselines );
}

static void C_Shutdown( dpClient_t *c ) {
	free( c->snapshots );
	free( c->parseEntities );
	free( c->baselines );
	memset( c, 0, sizeof( *c ) );
}

// CL_ClearState
static void C_Clear( dpClient_t *c ) {
	memset( &c->snap, 0, sizeof( c->snap ) );
	memset( c->snapshots, 0, sizeof( dpSnap_t ) * c->backup );
	memset( c->parseEntities, 0, sizeof( entityState_t ) * c->parseMax );
	memset( c->baselines, 0, sizeof( entityState_t ) * MAX_GENTITIES );
	c->parseEntitiesNum = 0;
}

static inline entityState_t *C_Ent( const dpClient_t *c, int index ) {
	return &c->parseEntities[index & c->parseMask];
}

// CL_DeltaEntity
static qboolean C_DeltaEntity( dpClient_t *c, dpReader_t *r, dpSnap_t *frame, int *pe, int newnum,
		const entityState_t *old, qboolean unchanged ) {
	entityState_t *state = C_Ent( c, *pe );

	if ( c->entLimit >= 0 && frame->numEntities > c->entLimit ) {
		return qfalse;
	}
	if ( unchanged ) {
		*state = *old;
	} else if ( !R_DeltaEntity( r, old, state, newnum ) ) {
		return qfalse;
	}
	if ( state->number == MAX_GENTITIES - 1 ) {
		return qtrue;
	}
	( *pe )++;
	frame->numEntities++;
	return qtrue;
}

// CL_ParsePacketEntities
static qboolean C_PacketEntities( dpClient_t *c, dpReader_t *r, const dpSnap_t *oldframe, dpSnap_t *newframe, int *pe ) {
	const entityState_t	*oldstate = NULL;
	int					newnum, oldindex = 0, oldnum;

	newframe->parseEntitiesNum = *pe;
	newframe->numEntities = 0;

#define DP_NEXT_OLD() \
	if ( !oldframe || oldindex >= oldframe->numEntities ) { \
		oldnum = 99999; \
	} else { \
		oldstate = C_Ent( c, oldframe->parseEntitiesNum + oldindex ); \
		oldnum = oldstate->number; \
	}

	DP_NEXT_OLD();
	while ( 1 ) {
		newnum = R_Bits( r, GENTITYNUM_BITS );
		if ( newnum == MAX_GENTITIES - 1 ) {
			break;
		}
		if ( r->overflow ) {
			return qfalse;
		}
		while ( oldnum < newnum ) {
			if ( !C_DeltaEntity( c, r, newframe, pe, oldnum, oldstate, qtrue ) ) return qfalse;
			oldindex++;
			DP_NEXT_OLD();
		}
		if ( oldnum == newnum ) {
			if ( !C_DeltaEntity( c, r, newframe, pe, newnum, oldstate, qfalse ) ) return qfalse;
			oldindex++;
			DP_NEXT_OLD();
			continue;
		}
		if ( !C_DeltaEntity( c, r, newframe, pe, newnum, &c->baselines[newnum], qfalse ) ) return qfalse;
		if ( newframe->numEntities > c->parseMax ) {
			return qfalse;
		}
	}
	while ( oldnum != 99999 ) {
		if ( !C_DeltaEntity( c, r, newframe, pe, oldnum, oldstate, qtrue ) ) return qfalse;
		oldindex++;
		DP_NEXT_OLD();
	}
#undef DP_NEXT_OLD
	return (qboolean)!r->overflow;
}

// CL_ParseSnapshot up to, not including, the commit
static qboolean C_ParseSnapshot( dpClient_t *c, dpReader_t *r, int seq, int cmdSeq, int *pe, dpSnap_t *ns,
		qboolean *clean ) {
	const dpSnap_t	*old;
	int				deltaByte, len, i;

	memset( ns, 0, sizeof( *ns ) );
	*clean = qfalse;
	ns->serverCommandNum = cmdSeq;
	ns->serverTime = R_Long( r );
	ns->messageNum = seq;
	deltaByte = R_Byte( r );
	ns->deltaNum = deltaByte ? seq - deltaByte : -1;
	ns->snapFlags = R_Byte( r );
	if ( r->overflow ) {
		return qfalse;
	}
	if ( ns->deltaNum <= 0 ) {
		ns->valid = qtrue;
		old = NULL;
		*clean = (qboolean)( deltaByte == 0 );
		ns->sound = *clean;
	} else {
		qboolean direct = qtrue;

		old = &c->snapshots[ns->deltaNum & c->mask];
		if ( !old->valid ) {
			direct = qfalse;
			while ( ( ns->deltaNum & c->mask ) != ( ns->messageNum & c->mask ) && !old->valid ) {
				ns->deltaNum++;
				old = &c->snapshots[ns->deltaNum & c->mask];
			}
		}
		if ( !old->valid ) {
		} else if ( old->messageNum != ns->deltaNum ) {
		} else if ( *pe - old->parseEntitiesNum > c->parseMax - 128 ) {
		} else {
			ns->valid = qtrue;
			*clean = direct;
			ns->sound = (qboolean)( direct && old->sound );
		}
	}
	len = R_Byte( r );
	if ( r->overflow || len > (int)sizeof( ns->areamask ) ) {
		return qfalse;
	}
	ns->areaLen = len;
	for ( i = 0; i < len; i++ ) {
		ns->areamask[i] = (byte)R_Byte( r );
	}
	if ( !R_DeltaPlayerstate( r, old ? &old->ps : NULL, &ns->ps, qfalse, &ns->pilot ) ) {
		return qfalse;
	}
	if ( ns->ps.m_iVehicleNum ) {
		if ( !R_DeltaPlayerstate( r, old ? &old->vps : NULL, &ns->vps, qtrue, NULL ) ) {
			return qfalse;
		}
	}
	return C_PacketEntities( c, r, old, ns, pe );
}

static void C_CommitSnap( dpClient_t *c, const dpSnap_t *ns ) {
	int oldMessageNum;

	if ( !ns->valid ) {
		return;
	}
	oldMessageNum = c->snap.messageNum + 1;
	if ( ns->messageNum - oldMessageNum >= c->backup ) {
		oldMessageNum = ns->messageNum - ( c->backup - 1 );
	}
	for ( ; oldMessageNum < ns->messageNum; oldMessageNum++ ) {
		c->snapshots[oldMessageNum & c->mask].valid = qfalse;
	}
	c->snap = *ns;
	c->snapshots[ns->messageNum & c->mask] = *ns;
}

/*
CL_ParseServerMessage. data needs DP_PAD zero bytes after len. text receives the command strings.
commit: apply to the client as the message is read. Without it the client only has its parse entity
ring written past parseEntitiesNum, and C_Apply finishes the job; that form takes one snapshot at most
and no gamestate.
*/
static void C_Parse( dpClient_t *c, int seq, const byte *data, int len, dpMsg_t *m, char *text, qboolean commit ) {
	dpReader_t	r;
	int			cmdSeq = c->serverCommandSequence;
	int			pe = c->parseEntitiesNum;
	int			textUsed = 0;

	m->ack = 0;
	m->numCmds = m->numNew = m->numSnaps = 0;
	m->clean = qfalse;
	m->snapBit = m->endBit = 0;
	m->plain = qtrue;
	m->gamestate = qfalse;
	m->error = qfalse;
	m->snap.valid = qfalse;

	r.L = c->L;
	r.data = data;
	r.bit = 0;
	r.cursize = len;
	r.overflow = qfalse;

	m->ack = R_Long( &r );
	while ( 1 ) {
		int opBit, cmd;

		if ( r.overflow ) {
			m->error = qtrue;
			break;
		}
		opBit = r.bit;
		cmd = R_Byte( &r );
		if ( r.overflow ) {
			m->error = qtrue;
			break;
		}
		if ( cmd == svc_EOF ) {
			m->endBit = r.bit;
			break;
		}
		if ( cmd == svc_nop ) {
			m->plain = qfalse;
		} else if ( cmd == svc_serverCommand ) {
			dpCmd_t	*dc;
			int		l, ch = 1;

			if ( m->numCmds >= DP_MAX_CMDS ) {
				m->error = qtrue;
				break;
			}
			if ( m->numSnaps ) {
				m->plain = qfalse;
			}
			dc = &m->cmds[m->numCmds++];
			dc->seq = R_Long( &r );
			dc->textOfs = textUsed;
			// MSG_ReadString takes MAX_STRING_CHARS characters at most, the terminator among them
			for ( l = 0; l < MAX_STRING_CHARS; l++ ) {
				ch = R_Byte( &r );
				if ( r.overflow || ch == 0 ) {
					break;
				}
				if ( textUsed >= DP_TEXT_MAX ) {
					ch = 1;
					break;
				}
				text[textUsed++] = (char)ch;
			}
			if ( r.overflow || ch != 0 ) {
				m->error = qtrue;
				break;
			}
			dc->textLen = textUsed - dc->textOfs;
			dc->isNew = (qboolean)( dc->seq > cmdSeq );
			if ( dc->isNew ) {
				cmdSeq = dc->seq;
				m->numNew++;
			}
		} else if ( cmd == svc_gamestate ) {
			entityState_t	nullstate;
			qboolean		bad = qfalse;

			m->gamestate = qtrue;
			m->plain = qfalse;
			if ( !commit ) {
				m->error = qtrue;
				break;
			}
			C_Clear( c );
			pe = 0;
			cmdSeq = R_Long( &r );
			while ( !bad ) {
				int g = R_Byte( &r );

				if ( r.overflow ) {
					bad = qtrue;
				} else if ( g == svc_EOF ) {
					break;
				} else if ( g == svc_configstring ) {
					int l, ch = 1;
					int index = R_Short( &r );

					if ( r.overflow || index < 0 || index >= MAX_CONFIGSTRINGS ) {
						bad = qtrue;
						break;
					}
					for ( l = 0; l < BIG_INFO_STRING - 1; l++ ) {
						ch = R_Byte( &r );
						if ( r.overflow || ch == 0 ) {
							break;
						}
					}
					if ( r.overflow || ch != 0 ) {
						bad = qtrue;
					}
				} else if ( g == svc_baseline ) {
					int newnum = R_Bits( &r, GENTITYNUM_BITS );

					memset( &nullstate, 0, sizeof( nullstate ) );
					if ( r.overflow || !R_DeltaEntity( &r, &nullstate, &c->baselines[newnum], newnum ) ) {
						bad = qtrue;
					}
				} else {
					bad = qtrue;
				}
			}
			R_Long( &r );
			R_Long( &r );
			if ( R_Short( &r ) != 0 ) {
				bad = qtrue;						// RMG data follows
			}
			if ( bad || r.overflow ) {
				m->error = qtrue;
				break;
			}
		} else if ( cmd == svc_snapshot ) {
			if ( m->numSnaps && !commit ) {
				m->error = qtrue;
				break;
			}
			if ( m->numSnaps ) {
				m->plain = qfalse;
			} else {
				m->snapBit = opBit;
			}
			if ( !C_ParseSnapshot( c, &r, seq, cmdSeq, &pe, &m->snap, &m->clean ) ) {
				m->error = qtrue;
				break;
			}
			m->numSnaps++;
			if ( commit ) {
				C_CommitSnap( c, &m->snap );
			}
		} else if ( cmd == svc_mapchange ) {
			m->plain = qfalse;
		} else {
			// svc_setgame can swap the field tables, svc_download is not worth following
			m->error = qtrue;
			break;
		}
	}
	m->cmdSeq = cmdSeq;
	m->pe = pe;
	if ( commit ) {
		c->serverCommandSequence = cmdSeq;
		c->parseEntitiesNum = pe;
	}
}

static void C_Apply( dpClient_t *c, const dpMsg_t *m ) {
	c->serverCommandSequence = m->cmdSeq;
	c->parseEntitiesNum = m->pe;
	if ( m->numSnaps ) {
		C_CommitSnap( c, &m->snap );
	}
}

// what cgame can see of a snapshot
static qboolean C_SnapSame( const dpClient_t *a, const dpSnap_t *sa, const dpClient_t *b, const dpSnap_t *sb ) {
	int i;

	if ( sa->valid != sb->valid || sa->messageNum != sb->messageNum || sa->serverTime != sb->serverTime
		|| sa->snapFlags != sb->snapFlags || sa->serverCommandNum != sb->serverCommandNum
		|| sa->numEntities != sb->numEntities ) {
		return qfalse;
	}
	if ( memcmp( sa->areamask, sb->areamask, sizeof( sa->areamask ) ) || memcmp( &sa->ps, &sb->ps, sizeof( sa->ps ) )
		|| memcmp( &sa->vps, &sb->vps, sizeof( sa->vps ) ) ) {
		return qfalse;
	}
	for ( i = 0; i < sa->numEntities; i++ ) {
		if ( memcmp( C_Ent( a, sa->parseEntitiesNum + i ), C_Ent( b, sb->parseEntitiesNum + i ), sizeof( entityState_t ) ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

// ---------------------------------------------------------------------------------------------
// the rewriter

struct demoPack_s {
	const dpLayout_t	*L;
	dpClient_t			in, out;
	dpMsg_t				m, t;
	byte				*pad;					// a message with DP_PAD zero bytes after it
	byte				*work;
	char				*text, *text2;
	qboolean			poisoned;
	dpStats_t			stats;
};

demoPack_t *DP_New( const dpLayout_t *L, int backup, int parseMax ) {
	demoPack_t *dp = (demoPack_t *)calloc( 1, sizeof( demoPack_t ) );

	if ( !dp ) {
		return NULL;
	}
	dp->L = L;
	dp->pad = (byte *)malloc( MAX_MSGLEN + DP_PAD );
	dp->work = (byte *)malloc( MAX_MSGLEN + DP_PAD );
	dp->text = (char *)malloc( DP_TEXT_MAX );
	dp->text2 = (char *)malloc( DP_TEXT_MAX );
	dp->stats.poisonedAt = -1;
	if ( !C_Init( &dp->in, L, backup, parseMax ) || !C_Init( &dp->out, L, backup, parseMax )
		|| !dp->pad || !dp->work || !dp->text || !dp->text2 ) {
		DP_Free( dp );
		return NULL;
	}
	return dp;
}

void DP_Free( demoPack_t *dp ) {
	if ( !dp ) {
		return;
	}
	C_Shutdown( &dp->in );
	C_Shutdown( &dp->out );
	free( dp->pad );
	free( dp->work );
	free( dp->text );
	free( dp->text2 );
	free( dp );
}

const dpStats_t *DP_Stats( const demoPack_t *dp ) {
	return &dp->stats;
}

// SV_EmitPacketEntities, from the output reader's view of the base to the input reader's new frame
static void DP_EmitEntities( demoPack_t *dp, dpWriter_t *w, const dpSnap_t *from, const dpSnap_t *to ) {
	const entityState_t	*oldent = NULL, *newent = NULL;
	int					oldindex = 0, newindex = 0;
	const int			fromNum = from ? from->numEntities : 0;

	while ( newindex < to->numEntities || oldindex < fromNum ) {
		int newnum, oldnum;

		if ( newindex >= to->numEntities ) {
			newnum = 9999;
		} else {
			newent = C_Ent( &dp->in, to->parseEntitiesNum + newindex );
			newnum = newent->number;
		}
		if ( oldindex >= fromNum ) {
			oldnum = 9999;
		} else {
			oldent = C_Ent( &dp->out, from->parseEntitiesNum + oldindex );
			oldnum = oldent->number;
		}
		if ( newnum == oldnum ) {
			W_DeltaEntity( w, oldent, newent, qfalse );
			oldindex++;
			newindex++;
		} else if ( newnum < oldnum ) {
			W_DeltaEntity( w, &dp->out.baselines[newnum], newent, qtrue );
			newindex++;
		} else {
			W_DeltaEntity( w, oldent, NULL, qtrue );
			oldindex++;
		}
	}
	W_Bits( w, MAX_GENTITIES - 1, GENTITYNUM_BITS );
}

// mode 0: commands only. 1: snapshot delta'd from base (NULL = full). 2: the original snapshot bits
static int DP_Encode( demoPack_t *dp, const byte *in, int mode, const dpSnap_t *base, int deltaByte, byte *out, int outMax ) {
	const dpMsg_t	*m = &dp->m;
	dpWriter_t		w;
	int				i, len;

	if ( outMax > MAX_MSGLEN ) {
		outMax = MAX_MSGLEN;
	}
	memset( out, 0, outMax );
	w.L = dp->L;
	w.data = out;
	w.bit = 0;
	w.maxBits = outMax * 8;
	w.overflow = qfalse;

	W_Long( &w, m->ack );
	for ( i = 0; i < m->numCmds; i++ ) {
		const dpCmd_t	*dc = &m->cmds[i];
		int				k;

		if ( !dc->isNew ) {
			continue;
		}
		W_Byte( &w, svc_serverCommand );
		W_Long( &w, dc->seq );
		for ( k = 0; k < dc->textLen; k++ ) {
			W_Byte( &w, (byte)dp->text[dc->textOfs + k] );
		}
		W_Byte( &w, 0 );
	}
	if ( mode == 2 ) {
		W_CopyBits( &w, in, m->snapBit, m->endBit );
	} else {
		if ( mode == 1 ) {
			const dpSnap_t *to = &m->snap;

			W_Byte( &w, svc_snapshot );
			W_Long( &w, to->serverTime );
			W_Byte( &w, deltaByte );
			W_Byte( &w, to->snapFlags );
			W_Byte( &w, to->areaLen );
			for ( i = 0; i < to->areaLen; i++ ) {
				W_Byte( &w, to->areamask[i] );
			}
			W_DeltaPlayerstate( &w, base ? &base->ps : NULL, &to->ps, to->pilot ? 1 : 0 );
			if ( to->ps.m_iVehicleNum ) {
				W_DeltaPlayerstate( &w, base ? &base->vps : NULL, &to->vps, 2 );
			}
			DP_EmitEntities( dp, &w, base, to );
		}
		W_Byte( &w, svc_EOF );
	}
	if ( w.overflow ) {
		return -1;
	}
	len = ( w.bit >> 3 ) + 1;
	return len <= outMax ? len : -1;
}

// reads a candidate with the output reader and takes it only if it gives exactly what the input gave
static qboolean DP_Accept( demoPack_t *dp, int seq, const byte *cand, int len ) {
	const dpMsg_t	*m = &dp->m;
	dpMsg_t			*t = &dp->t;
	int				i, k = 0;

	memcpy( dp->work, cand, len );
	memset( dp->work + len, 0, DP_PAD );
	// a wrong candidate must not write over ring entries the reader of the file still has
	dp->out.entLimit = m->numSnaps ? m->snap.numEntities : 0;
	C_Parse( &dp->out, seq, dp->work, len, t, dp->text2, qfalse );
	dp->out.entLimit = -1;
	if ( t->error || !t->plain || t->cmdSeq != m->cmdSeq || t->numCmds != m->numNew || t->numSnaps != m->numSnaps ) {
		return qfalse;
	}
	for ( i = 0; i < m->numCmds; i++ ) {
		const dpCmd_t *a = &m->cmds[i], *b;

		if ( !a->isNew ) {
			continue;
		}
		b = &t->cmds[k++];
		if ( !b->isNew || a->seq != b->seq || a->textLen != b->textLen
			|| memcmp( dp->text + a->textOfs, dp->text2 + b->textOfs, a->textLen ) ) {
			return qfalse;
		}
	}
	if ( m->numSnaps ) {
		if ( m->snap.valid != t->snap.valid ) {
			return qfalse;
		}
		if ( m->snap.valid && !C_SnapSame( &dp->in, &m->snap, &dp->out, &t->snap ) ) {
			return qfalse;
		}
		if ( !m->snap.valid && m->snap.numEntities != t->snap.numEntities ) {
			return qfalse;
		}
	}
	C_Apply( &dp->out, t );
	return qtrue;
}

int DP_Message( demoPack_t *dp, int seq, const byte *in, int inLen, byte *out, int outMax ) {
	dpMsg_t	*m = &dp->m;
	int		len;

	dp->stats.records++;
	dp->stats.bytesIn += inLen + 8;
	if ( inLen < 0 || inLen > MAX_MSGLEN || inLen > outMax ) {
		dp->poisoned = qtrue;						// the caller keeps it as it is, and so everything after it
		return -1;
	}
	if ( !dp->poisoned ) {
		memcpy( dp->pad, in, inLen );
		memset( dp->pad + inLen, 0, DP_PAD );
		C_Parse( &dp->in, seq, dp->pad, inLen, m, dp->text, qtrue );
		if ( m->error ) {
			dp->poisoned = qtrue;
			dp->stats.poisonedAt = dp->stats.records - 1;
		}
	}
	if ( dp->poisoned ) {
		goto raw;
	}

	if ( m->plain && m->numSnaps == 0 ) {
		if ( m->numNew == 0 ) {
			dp->stats.dropped++;
			return 0;
		}
		len = DP_Encode( dp, dp->pad, 0, NULL, 0, out, outMax );
		if ( len > 0 && DP_Accept( dp, seq, out, len ) ) {
			dp->stats.cmdOnly++;
			goto wrote;
		}
		dp->stats.checkFailed++;
	} else if ( m->plain ) {
		if ( m->snap.sound ) {
			// the previous written snapshot as base
			const dpSnap_t	*base = &dp->out.snap;
			const int		d = seq - base->messageNum;

			if ( base->valid && base->sound && d > 0 && d < dp->out.backup && d < 256 ) {
				len = DP_Encode( dp, dp->pad, 1, base, d, out, outMax );
				if ( len > 0 && DP_Accept( dp, seq, out, len ) ) {
					dp->stats.redelta++;
					goto wrote;
				}
				dp->stats.checkFailed++;
			}
			// the base the server used
			if ( m->snap.deltaNum <= 0 ) {
				len = DP_Encode( dp, dp->pad, 1, NULL, 0, out, outMax );
			} else {
				base = &dp->out.snapshots[m->snap.deltaNum & dp->out.mask];
				len = ( base->valid && base->sound && base->messageNum == m->snap.deltaNum && seq - m->snap.deltaNum < 256 )
					? DP_Encode( dp, dp->pad, 1, base, seq - m->snap.deltaNum, out, outMax ) : -1;
			}
			if ( len > 0 && DP_Accept( dp, seq, out, len ) ) {
				dp->stats.origBase++;
				goto wrote;
			}
			dp->stats.checkFailed++;
		}
		// the snapshot as the server wrote it, behind the new commands only
		if ( m->numNew < m->numCmds ) {
			len = DP_Encode( dp, dp->pad, 2, NULL, 0, out, outMax );
			if ( len > 0 && DP_Accept( dp, seq, out, len ) ) {
				dp->stats.spliced++;
				goto wrote;
			}
			dp->stats.checkFailed++;
		}
	}

raw:
	memcpy( out, in, inLen );
	len = inLen;
	dp->stats.raw++;
	if ( !dp->poisoned ) {
		dpMsg_t *t = &dp->t;

		C_Parse( &dp->out, seq, dp->pad, inLen, t, dp->text2, qtrue );
		if ( t->error || dp->out.serverCommandSequence != dp->in.serverCommandSequence
			|| dp->out.parseEntitiesNum != dp->in.parseEntitiesNum
			|| !C_SnapSame( &dp->in, &dp->in.snap, &dp->out, &dp->out.snap ) ) {
			// cannot happen while both readers saw the same things; from here on only copy
			dp->poisoned = qtrue;
			dp->stats.poisonedAt = dp->stats.records - 1;
			dp->stats.checkFailed++;
		}
	}
wrote:
	dp->stats.written++;
	dp->stats.bytesOut += len + 8;
	return len;
}

// ---------------------------------------------------------------------------------------------
// files

static qboolean DP_ReadRecordHeader( FILE *f, int *seq, int *len ) {
	byte h[8];

	if ( fread( h, 1, 8, f ) != 8 ) {
		return qfalse;
	}
	*seq = (int)( h[0] | ( h[1] << 8 ) | ( h[2] << 16 ) | ( (unsigned int)h[3] << 24 ) );
	*len = (int)( h[4] | ( h[5] << 8 ) | ( h[6] << 16 ) | ( (unsigned int)h[7] << 24 ) );
	return qtrue;
}

static qboolean DP_WriteRecord( FILE *f, int seq, const byte *data, int len ) {
	byte h[8];

	h[0] = (byte)seq; h[1] = (byte)( seq >> 8 ); h[2] = (byte)( seq >> 16 ); h[3] = (byte)( seq >> 24 );
	h[4] = (byte)len; h[5] = (byte)( len >> 8 ); h[6] = (byte)( len >> 16 ); h[7] = (byte)( len >> 24 );
	if ( fwrite( h, 1, 8, f ) != 8 ) {
		return qfalse;
	}
	return (qboolean)( len <= 0 || fwrite( data, 1, len, f ) == (size_t)len );
}

static qboolean DP_CopyRest( FILE *in, long from, FILE *out, int64_t *bytes ) {
	byte	buf[65536];
	size_t	n;

	if ( fseek( in, from, SEEK_SET ) ) {
		return qfalse;
	}
	while ( ( n = fread( buf, 1, sizeof( buf ), in ) ) > 0 ) {
		if ( fwrite( buf, 1, n, out ) != n ) {
			return qfalse;
		}
		*bytes += (int64_t)n;
	}
	return qtrue;
}

/*
a file that stops without the -1 -1 end record, or holds a record no reader accepts, keeps its last
bytes as they are from that point, so every reader ends the same way it did
*/
int DP_ConvertFile( const dpLayout_t *L, const char *inPath, const char *outPath, int backup, int parseMax,
		dpStats_t *stats, dpPoll_t poll, void *ctx ) {
	FILE		*in, *out;
	demoPack_t	*dp;
	byte		*buf, *obuf;
	int			result = DP_FILE_OK;

	if ( stats ) {
		memset( stats, 0, sizeof( *stats ) );
		stats->poisonedAt = -1;
	}
	in = fopen( inPath, "rb" );
	if ( !in ) {
		return DP_FILE_OPEN;
	}
	out = fopen( outPath, "wb" );
	dp = DP_New( L, backup, parseMax );
	buf = (byte *)malloc( MAX_MSGLEN + DP_PAD );
	obuf = (byte *)malloc( MAX_MSGLEN + DP_PAD );
	if ( !out || !dp || !buf || !obuf ) {
		result = out ? DP_FILE_WRITE : DP_FILE_OPEN;
		goto done;
	}
	while ( 1 ) {
		const long	at = ftell( in );
		int			seq, len, olen;

		if ( poll && poll( ctx ) ) {
			result = DP_FILE_CANCELED;
			break;
		}
		if ( !DP_ReadRecordHeader( in, &seq, &len ) ) {
			if ( !DP_CopyRest( in, at, out, &dp->stats.bytesOut ) ) result = DP_FILE_WRITE;
			break;
		}
		if ( seq == -1 && len == -1 ) {
			// the end record; whatever follows it is kept too
			if ( !DP_CopyRest( in, at, out, &dp->stats.bytesOut ) ) result = DP_FILE_WRITE;
			break;
		}
		if ( len < 0 || len > MAX_MSGLEN || fread( buf, 1, len, in ) != (size_t)len ) {
			if ( !DP_CopyRest( in, at, out, &dp->stats.bytesOut ) ) result = DP_FILE_WRITE;
			break;
		}
		olen = DP_Message( dp, seq, buf, len, obuf, MAX_MSGLEN );
		if ( olen < 0 ) {
			result = DP_FILE_WRITE;
			break;
		}
		// an empty record is kept as it is
		if ( ( olen > 0 || len == 0 ) && !DP_WriteRecord( out, seq, obuf, olen ) ) {
			result = DP_FILE_WRITE;
			break;
		}
	}
	if ( result == DP_FILE_OK && fflush( out ) ) {
		result = DP_FILE_WRITE;
	}
	if ( stats && dp ) {
		*stats = dp->stats;
		fseek( in, 0, SEEK_END );
		stats->bytesIn = ftell( in );
	}
done:
	if ( in ) fclose( in );
	if ( out && fclose( out ) && result == DP_FILE_OK ) result = DP_FILE_WRITE;
	DP_Free( dp );
	free( buf );
	free( obuf );
	return result;
}

static void DP_VerifyFail( dpVerify_t *v, int record, const char *reason ) {
	v->ok = qfalse;
	v->failRecord = record;
	strncpy( v->reason, reason, sizeof( v->reason ) - 1 );
	v->reason[sizeof( v->reason ) - 1] = '\0';
}

static qboolean DP_RestSame( FILE *a, long aAt, FILE *b, long bAt ) {
	byte	ba[65536], bb[65536];
	size_t	na, nb;

	if ( fseek( a, aAt, SEEK_SET ) || fseek( b, bAt, SEEK_SET ) ) {
		return qfalse;
	}
	do {
		na = fread( ba, 1, sizeof( ba ), a );
		nb = fread( bb, 1, sizeof( bb ), b );
		if ( na != nb || memcmp( ba, bb, na ) ) {
			return qfalse;
		}
	} while ( na > 0 );
	return qtrue;
}

void DP_VerifyFiles( const dpLayout_t *L, const char *aPath, const char *bPath, int backup, int parseMax,
		dpVerify_t *v, dpPoll_t poll, void *ctx ) {
	FILE		*fa = fopen( aPath, "rb" ), *fb = fopen( bPath, "rb" );
	dpClient_t	ca, cb;
	dpMsg_t		*ma = (dpMsg_t *)malloc( sizeof( dpMsg_t ) ), *mb = (dpMsg_t *)malloc( sizeof( dpMsg_t ) );
	byte		*da = (byte *)malloc( MAX_MSGLEN + DP_PAD ), *db = (byte *)malloc( MAX_MSGLEN + DP_PAD );
	char		*ta = (char *)malloc( DP_TEXT_MAX ), *tb = (char *)malloc( DP_TEXT_MAX );
	qboolean	inited;

	memset( v, 0, sizeof( *v ) );
	v->ok = qtrue;
	v->failRecord = -1;
	inited = (qboolean)( C_Init( &ca, L, backup, parseMax ) & C_Init( &cb, L, backup, parseMax ) );
	if ( !fa || !fb || !inited || !ma || !mb || !da || !db || !ta || !tb ) {
		DP_VerifyFail( v, -1, "cannot open or allocate" );
		goto done;
	}
	while ( 1 ) {
		const long	aAt = ftell( fa );
		long		bAt = ftell( fb );
		int			aSeq, aLen, bSeq, bLen;
		qboolean	aNothing;
		int			i, k;

		if ( poll && poll( ctx ) ) {
			DP_VerifyFail( v, v->records, "canceled" );
			break;
		}
		if ( !DP_ReadRecordHeader( fa, &aSeq, &aLen ) || ( aSeq == -1 && aLen == -1 ) || aLen < 0 || aLen > MAX_MSGLEN
			|| fread( da, 1, aLen, fa ) != (size_t)aLen ) {
			// the end of what a reader takes from the original: the rest must be the same bytes
			if ( !DP_RestSame( fa, aAt, fb, bAt ) ) {
				DP_VerifyFail( v, v->records, "the files end differently" );
			}
			break;
		}
		memset( da + aLen, 0, DP_PAD );
		C_Parse( &ca, aSeq, da, aLen, ma, ta, qtrue );
		if ( ma->error ) {
			// a reader stops here; the new file must hold the same bytes from here on
			if ( !DP_RestSame( fa, aAt, fb, bAt ) ) {
				DP_VerifyFail( v, v->records, "differs after an unreadable message" );
			}
			break;
		}
		v->records++;
		aNothing = (qboolean)( ma->plain && ma->numSnaps == 0 && ma->numNew == 0 );

		if ( !DP_ReadRecordHeader( fb, &bSeq, &bLen ) || ( bSeq == -1 && bLen == -1 ) || bLen < 0 || bLen > MAX_MSGLEN ) {
			if ( aNothing ) {
				fseek( fb, bAt, SEEK_SET );
				continue;
			}
			DP_VerifyFail( v, v->records - 1, "the new file ends early" );
			break;
		}
		if ( bSeq != aSeq ) {
			if ( aNothing ) {
				fseek( fb, bAt, SEEK_SET );
				continue;
			}
			DP_VerifyFail( v, v->records - 1, "a message is missing from the new file" );
			break;
		}
		if ( fread( db, 1, bLen, fb ) != (size_t)bLen ) {
			DP_VerifyFail( v, v->records - 1, "the new file is cut short" );
			break;
		}
		memset( db + bLen, 0, DP_PAD );
		C_Parse( &cb, bSeq, db, bLen, mb, tb, qtrue );
		if ( mb->error ) {
			DP_VerifyFail( v, v->records - 1, "the new file has an unreadable message" );
			break;
		}
		if ( ma->ack != mb->ack || ma->numNew != mb->numNew || ma->cmdSeq != mb->cmdSeq || ma->numSnaps != mb->numSnaps
			|| ma->gamestate != mb->gamestate ) {
			DP_VerifyFail( v, v->records - 1, "message contents differ" );
			break;
		}
		for ( i = 0, k = 0; i < ma->numCmds; i++ ) {
			const dpCmd_t *a = &ma->cmds[i], *b = NULL;

			if ( !a->isNew ) {
				continue;
			}
			while ( k < mb->numCmds ) {
				b = &mb->cmds[k++];
				if ( b->isNew ) break;
				b = NULL;
			}
			if ( !b || a->seq != b->seq || a->textLen != b->textLen || memcmp( ta + a->textOfs, tb + b->textOfs, a->textLen ) ) {
				DP_VerifyFail( v, v->records - 1, "a server command differs" );
				break;
			}
			v->commands++;
		}
		if ( !v->ok ) {
			break;
		}
		if ( !ma->plain ) {
			// gamestates, map changes and other oddities must be the very same bytes
			if ( aLen != bLen || memcmp( da, db, aLen ) ) {
				DP_VerifyFail( v, v->records - 1, "a message that must be copied was changed" );
				break;
			}
			if ( ma->gamestate ) {
				v->gamestates++;
			}
		}
		if ( ma->numSnaps ) {
			if ( ma->snap.valid != mb->snap.valid || ca.parseEntitiesNum != cb.parseEntitiesNum ) {
				DP_VerifyFail( v, v->records - 1, "a snapshot is usable in one file only" );
				break;
			}
			if ( ma->snap.valid ) {
				if ( !C_SnapSame( &ca, &ca.snap, &cb, &cb.snap ) ) {
					DP_VerifyFail( v, v->records - 1, "a snapshot differs" );
					break;
				}
				v->snapshots++;
			}
		}
	}
done:
	if ( fa ) fclose( fa );
	if ( fb ) fclose( fb );
	C_Shutdown( &ca );
	C_Shutdown( &cb );
	free( ma ); free( mb ); free( da ); free( db ); free( ta ); free( tb );
}
