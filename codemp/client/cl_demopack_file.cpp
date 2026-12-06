// replacing a demo file with its compact rewrite: prepared beside it, verified, then put in place in one step

#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <sys/utime.h>
#else
#include <unistd.h>
#include <fcntl.h>
#endif
#include "cl_demopack.h"

static qboolean DPF_Stat( const char *path, int64_t *size, int64_t *sec, int64_t *nsec ) {
#ifdef _WIN32
	struct _stat64 st;

	if ( _stat64( path, &st ) != 0 ) {
		return qfalse;
	}
	*nsec = 0;
#else
	struct stat st;

	if ( stat( path, &st ) != 0 ) {
		return qfalse;
	}
	*nsec = st.st_mtim.tv_nsec;
#endif
	*size = st.st_size;
	*sec = st.st_mtime;
	return qtrue;
}

// on disk, with the original's time
static qboolean DPF_Settle( const char *path, int64_t sec, int64_t nsec ) {
#ifdef _WIN32
	struct __utimbuf64 t;
	FILE *f = fopen( path, "rb+" );

	if ( !f ) {
		return qfalse;
	}
	if ( _commit( _fileno( f ) ) != 0 ) {
		fclose( f );
		return qfalse;
	}
	fclose( f );
	t.actime = sec;
	t.modtime = sec;
	return (qboolean)( _utime64( path, &t ) == 0 );
#else
	struct timespec ts[2];
	int fd = open( path, O_RDWR );

	if ( fd < 0 ) {
		return qfalse;
	}
	ts[0].tv_sec = sec;
	ts[0].tv_nsec = nsec;
	ts[1] = ts[0];
	if ( futimens( fd, ts ) != 0 || fsync( fd ) != 0 ) {
		close( fd );
		return qfalse;
	}
	return (qboolean)( close( fd ) == 0 );
#endif
}

static int DPF_Fail( const char *tmpPath, dpPrepared_t *p, int result, const char *reason ) {
	remove( tmpPath );
	strncpy( p->reason, reason, sizeof( p->reason ) - 1 );
	p->reason[sizeof( p->reason ) - 1] = '\0';
	return result;
}

int DP_PrepareCompact( const dpLayout_t *L, const char *path, const char *tmpPath, dpPrepared_t *p, dpPoll_t poll, void *ctx ) {
	static const int	rings[2][2] = { { DP_STRICT_BACKUP, DP_STRICT_PARSEMAX }, { 128, 32768 } };
	int64_t				size, sec, nsec;
	dpVerify_t			v;
	int					i, r;

	memset( p, 0, sizeof( *p ) );
	if ( !DPF_Stat( path, &p->oldSize, &p->mtimeSec, &p->mtimeNsec ) ) {
		return DPF_Fail( tmpPath, p, DPC_IO, "cannot read the file" );
	}
	r = DP_ConvertFile( L, path, tmpPath, DP_STRICT_BACKUP, DP_STRICT_PARSEMAX, &p->stats, poll, ctx );
	if ( r == DP_FILE_CANCELED ) {
		return DPF_Fail( tmpPath, p, DPC_CANCELED, "canceled" );
	}
	if ( r != DP_FILE_OK ) {
		return DPF_Fail( tmpPath, p, DPC_IO, r == DP_FILE_OPEN ? "cannot open" : "cannot write" );
	}
	if ( !DPF_Stat( tmpPath, &p->newSize, &sec, &nsec ) ) {
		return DPF_Fail( tmpPath, p, DPC_IO, "cannot read the new file" );
	}
	if ( p->newSize * 100 >= p->oldSize * DP_GAIN_PERCENT ) {
		return DPF_Fail( tmpPath, p, DPC_NOGAIN, "nothing to gain" );
	}
	for ( i = 0; i < 2; i++ ) {
		DP_VerifyFiles( L, path, tmpPath, rings[i][0], rings[i][1], &v, poll, ctx );
		if ( !v.ok ) {
			if ( poll && poll( ctx ) ) {
				return DPF_Fail( tmpPath, p, DPC_CANCELED, "canceled" );
			}
			return DPF_Fail( tmpPath, p, DPC_VERIFY, v.reason );
		}
	}
	if ( !DPF_Stat( path, &size, &sec, &nsec ) || size != p->oldSize || sec != p->mtimeSec || nsec != p->mtimeNsec ) {
		return DPF_Fail( tmpPath, p, DPC_CHANGED, "the file changed" );
	}
	if ( !DPF_Settle( tmpPath, p->mtimeSec, p->mtimeNsec ) ) {
		return DPF_Fail( tmpPath, p, DPC_IO, "cannot flush the new file" );
	}
	return DPC_OK;
}

int DP_CommitCompact( const char *path, const char *tmpPath, dpPrepared_t *p ) {
	int64_t size, sec, nsec;

	if ( !DPF_Stat( path, &size, &sec, &nsec ) || size != p->oldSize || sec != p->mtimeSec || nsec != p->mtimeNsec ) {
		return DPF_Fail( tmpPath, p, DPC_CHANGED, "the file changed" );
	}
	if ( !DPF_Stat( tmpPath, &size, &sec, &nsec ) || size != p->newSize ) {
		return DPF_Fail( tmpPath, p, DPC_IO, "the new file is gone" );
	}
#ifdef _WIN32
	if ( !MoveFileExA( tmpPath, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH ) ) {
		return DPF_Fail( tmpPath, p, DPC_IO, "cannot replace the file" );
	}
#else
	if ( rename( tmpPath, path ) != 0 ) {
		return DPF_Fail( tmpPath, p, DPC_IO, "cannot replace the file" );
	}
	{
		// the rename itself on disk
		char		dir[1024];
		const char	*slash = strrchr( path, '/' );
		size_t		n = slash ? (size_t)( slash - path ) : 0;

		if ( n > 0 && n < sizeof( dir ) ) {
			int fd;

			memcpy( dir, path, n );
			dir[n] = '\0';
			fd = open( dir, O_RDONLY );
			if ( fd >= 0 ) {
				fsync( fd );
				close( fd );
			}
		}
	}
#endif
	return DPC_OK;
}
