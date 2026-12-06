#pragma once

// compact rewriting of .dm_26 demo messages: every server command once, every snapshot a delta
// from the previous written one. no engine state; one instance may run on any one thread.

#include "qcommon/q_shared.h"
#include "qcommon/qcommon.h"

#define DP_MAX_FIELDS		256
#define DP_HUFF_MAXLEN		16

typedef struct dpField_s {
	int		offset;
	int		bits;
} dpField_t;

typedef struct dpLayout_s {
	dpField_t		ent[DP_MAX_FIELDS];
	int				numEnt;
	dpField_t		ps[3][DP_MAX_FIELDS];		// normal, pilot, vehicle
	int				numPs[3];
	int				floatIntBits;
	unsigned int	huffCode[256];				// first emitted bit in bit 0
	int				huffLen[256];
	int				huffMaxLen;
	unsigned short	*huffTable;					// ( len << 8 ) | symbol, indexed by the next huffMaxLen bits
} dpLayout_t;

typedef struct dpStats_s {
	int		records, written, dropped;
	int		redelta, origBase, spliced, raw, cmdOnly;
	int		poisonedAt;							// record index where parsing gave up, or -1
	int		checkFailed;						// encodings thrown away by the self check
	int64_t	bytesIn, bytesOut;
} dpStats_t;

typedef struct dpVerify_s {
	qboolean	ok;
	int			records, snapshots, commands, gamestates;
	int			failRecord;						// record index in the original, or -1
	char		reason[128];
} dpVerify_t;

typedef struct demoPack_s demoPack_t;

// fields: filled by MSG_DemoPackFields; tree: MSG_HuffDecodeTree
qboolean	DP_BuildLayout( dpLayout_t *L, const void *huffTree );
void		DP_FreeLayout( dpLayout_t *L );

// backup/parseMax: the snapshot ring and parse entity ring of the strictest reader to stay exact for.
// retail jamp and this engine have 128 and 32768, OpenJK 32 and 8192
#define DP_STRICT_BACKUP	32
#define DP_STRICT_PARSEMAX	8192
demoPack_t	*DP_New( const dpLayout_t *L, int backup, int parseMax );
void		DP_Free( demoPack_t *dp );
// one demo message in, at most one out. returns the output length, 0 when the message carries nothing new
int			DP_Message( demoPack_t *dp, int seq, const byte *in, int inLen, byte *out, int outMax );
const dpStats_t *DP_Stats( const demoPack_t *dp );

// whole files, stdio, OS paths
#define DP_FILE_OK			0
#define DP_FILE_OPEN		1
#define DP_FILE_WRITE		2
#define DP_FILE_CANCELED	3
typedef int (*dpPoll_t)( void *ctx );		// called between records; not 0 = stop
int			DP_ConvertFile( const dpLayout_t *L, const char *inPath, const char *outPath, int backup, int parseMax,
				dpStats_t *stats, dpPoll_t poll, void *ctx );
// every command, gamestate and valid snapshot of a must come out of b the same, for a reader with these rings
void		DP_VerifyFiles( const dpLayout_t *L, const char *aPath, const char *bPath, int backup, int parseMax,
				dpVerify_t *v, dpPoll_t poll, void *ctx );

// in place, cl_demopack_file.cpp
#define DPC_OK				0
#define DPC_NOGAIN			1	// already compact, or as good as
#define DPC_VERIFY			2
#define DPC_IO				3
#define DPC_CANCELED		4
#define DPC_CHANGED			5	// the file was written to meanwhile
#define DP_GAIN_PERCENT		97	// a rewrite bigger than this share of the original is not worth a replace

typedef struct dpPrepared_s {
	int64_t		oldSize, newSize;
	int64_t		mtimeSec, mtimeNsec;
	dpStats_t	stats;
	char		reason[128];
} dpPrepared_t;

// writes tmpPath and checks it against path for every reader; anything but DPC_OK leaves no tmpPath
int			DP_PrepareCompact( const dpLayout_t *L, const char *path, const char *tmpPath, dpPrepared_t *p, dpPoll_t poll, void *ctx );
// tmpPath takes path's place in one step, or is removed
int			DP_CommitCompact( const char *path, const char *tmpPath, dpPrepared_t *p );
