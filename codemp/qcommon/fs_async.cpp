// fs_async.cpp -- file writes done in order on a thread of their own, so a slow disk never holds up a frame

#include "qcommon/qcommon.h"
#include "qcommon/fs_async.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <atomic>
#include <chrono>
#include <thread>
#include <unordered_map>
#include <vector>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <limits.h>
#include <signal.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#endif

#define FSA_MAX_QUEUED	( 32 * 1024 * 1024 )

typedef enum {
	FSAO_OPEN,
	FSAO_WRITE,
	FSAO_FLUSH,
	FSAO_CLOSE,
} fsaOpType_t;

typedef struct {
	fsaOpType_t			type;
	int					stream;
	uint64_t			seq;
	std::vector<byte>	data;
} fsaOp_t;

typedef struct {
	std::string	osPath;		// the file the stream ends up as
	std::string	qpath;		// as the game names it, for the ordering checks
	qboolean	replace;	// written to <osPath>.tmp, renamed over osPath at close
	uint64_t	lastSeq;	// last op queued for it
	FILE		*fp;		// thread only, until detached
	std::string	writePath;	// thread only
	qboolean	failed;		// thread only
} fsaStream_t;

static std::mutex				fsa_lock;
static std::condition_variable	fsa_wake;		// to the thread: work queued, or quit
static std::condition_variable	fsa_progress;	// to waiters: an op finished
static std::deque<fsaOp_t>		fsa_queue;
static std::unordered_map<int, fsaStream_t> fsa_streams;
static std::thread				*fsa_thread;	// never destroyed while running: exit() must not find it joinable
static std::atomic<bool>		fsa_mainBusy;	// a main-thread call is inside; a signal handler must not re-enter
static bool						fsa_running;
static bool						fsa_quit;
static uint64_t					fsa_nextSeq = 1;
static uint64_t					fsa_doneSeq;
static size_t					fsa_queuedBytes;
static int						fsa_nextStream = 1;
static std::vector<std::string>	fsa_errors;

// held by every main-thread entry; ok is false when re-entered (from a signal handler), and the call is skipped
struct fsaEnter_t {
	bool ok;
	fsaEnter_t() { ok = !fsa_mainBusy.exchange( true ); }
	~fsaEnter_t() { if ( ok ) fsa_mainBusy = false; }
};

static std::string FSA_NormName( const char *qpath ) {
	std::string s( qpath ? qpath : "" );
	for ( size_t i = 0; i < s.size(); i++ ) {
		if ( s[i] == '\\' ) {
			s[i] = '/';
		}
	}
	while ( !s.empty() && s[0] == '/' ) {
		s.erase( 0, 1 );
	}
	return s;
}

static void FSA_Error( const char *fmt, const char *path ) {
	char buf[MAX_OSPATH + 128];
	snprintf( buf, sizeof( buf ), fmt, path );	// not Com_sprintf: this runs on the thread
	if ( fsa_errors.size() < 32 ) {
		fsa_errors.push_back( buf );
	}
}

#ifndef _WIN32
// a symlinked file is replaced at its target, so the link stays
static std::string FSA_ResolveLink( const std::string &path ) {
	char real[PATH_MAX];
	struct stat st;
	if ( lstat( path.c_str(), &st ) == 0 && S_ISLNK( st.st_mode ) && realpath( path.c_str(), real ) ) {
		return real;
	}
	return path;
}
#endif

static bool FSA_ReplaceFile( const std::string &from, const std::string &to ) {
#ifdef _WIN32
	// scanners and sync tools hold files briefly
	for ( int tries = 0; tries < 20; tries++ ) {
		if ( MoveFileExA( from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH ) ) {
			return true;
		}
		const DWORD attr = GetFileAttributesA( to.c_str() );
		if ( attr != INVALID_FILE_ATTRIBUTES && ( attr & FILE_ATTRIBUTE_READONLY ) ) {
			return false;	// a read-only config stays as it is
		}
		std::this_thread::sleep_for( std::chrono::milliseconds( 50 ) );
	}
	return false;
#else
	return rename( from.c_str(), to.c_str() ) == 0;
#endif
}

// runs on the thread, without the lock; s is stable (streams are erased only by the thread or once idle)
static void FSA_Run( fsaOp_t &op, fsaStream_t &s ) {
	switch ( op.type ) {
	case FSAO_OPEN:
		s.writePath = s.osPath;
#ifndef _WIN32
		if ( s.replace ) {
			s.writePath = FSA_ResolveLink( s.osPath );
		}
#endif
#ifndef _WIN32
		// a read-only config stays as it is, as it did when it was rewritten in place
		if ( s.replace && access( s.writePath.c_str(), F_OK ) == 0 && access( s.writePath.c_str(), W_OK ) != 0 ) {
			std::lock_guard<std::mutex> g( fsa_lock );
			s.failed = qtrue;
			FSA_Error( "Couldn't write %s.\n", s.osPath.c_str() );
			break;
		}
#endif
		if ( s.replace ) {
			s.writePath += ".tmp";
		}
		s.fp = fopen( s.writePath.c_str(), "wb" );
		if ( !s.fp ) {
			std::lock_guard<std::mutex> g( fsa_lock );
			s.failed = qtrue;
			FSA_Error( "Couldn't write %s.\n", s.osPath.c_str() );
		}
		break;
	case FSAO_WRITE:
		if ( s.fp && !s.failed && !op.data.empty() && fwrite( op.data.data(), 1, op.data.size(), s.fp ) != op.data.size() ) {
			std::lock_guard<std::mutex> g( fsa_lock );
			s.failed = qtrue;
			FSA_Error( "FS_Write: 0 bytes written (%s)\n", s.osPath.c_str() );
		}
		break;
	case FSAO_FLUSH:
		if ( s.fp ) {
			fflush( s.fp );
		}
		break;
	case FSAO_CLOSE:
		if ( s.fp ) {
			const bool ok = fclose( s.fp ) == 0 && !s.failed;
			s.fp = NULL;
			if ( s.replace ) {
				const std::string target = s.writePath.substr( 0, s.writePath.size() - 4 );
#ifndef _WIN32
				struct stat st;
				if ( stat( target.c_str(), &st ) == 0 ) {
					chmod( s.writePath.c_str(), st.st_mode & 07777 );
				}
#endif
				if ( !ok || !FSA_ReplaceFile( s.writePath, target ) ) {
					remove( s.writePath.c_str() );
					std::lock_guard<std::mutex> g( fsa_lock );
					FSA_Error( "Couldn't write %s.\n", s.osPath.c_str() );
				}
			}
		}
		break;
	}

}

static void FSA_Thread( void ) {
#ifndef _WIN32
	sigset_t all;
	sigfillset( &all );
	pthread_sigmask( SIG_BLOCK, &all, NULL );	// signals go to the main thread
#endif
	std::unique_lock<std::mutex> lk( fsa_lock );
	for ( ;; ) {
		fsa_wake.wait( lk, [] { return fsa_quit || !fsa_queue.empty(); } );
		if ( fsa_queue.empty() ) {
			return;		// quit, with everything done
		}
		fsaOp_t op = std::move( fsa_queue.front() );
		fsa_queue.pop_front();
		fsa_queuedBytes -= op.data.size();
		fsaStream_t &s = fsa_streams[op.stream];
		lk.unlock();

		FSA_Run( op, s );

		lk.lock();
		if ( op.type == FSAO_CLOSE ) {
			fsa_streams.erase( op.stream );
		}
		fsa_doneSeq = op.seq;
		fsa_progress.notify_all();
	}
}

static void FSA_Start( void ) {
	if ( fsa_running ) {
		return;
	}
	fsa_quit = false;
	fsa_running = true;
	fsa_thread = new std::thread( FSA_Thread );
}

// main thread, lock held
static uint64_t FSA_Queue( fsaOpType_t type, int stream, const void *data, int len ) {
	FSA_Start();
	fsaStream_t &s = fsa_streams[stream];
	if ( type == FSAO_WRITE && !fsa_queue.empty() ) {
		fsaOp_t &last = fsa_queue.back();
		if ( last.type == FSAO_WRITE && last.stream == stream ) {
			last.data.insert( last.data.end(), (const byte *)data, (const byte *)data + len );
			fsa_queuedBytes += len;
			return last.seq;
		}
	}
	fsaOp_t op;
	op.type = type;
	op.stream = stream;
	op.seq = fsa_nextSeq++;
	if ( len > 0 ) {
		op.data.assign( (const byte *)data, (const byte *)data + len );
		fsa_queuedBytes += len;
	}
	s.lastSeq = op.seq;
	fsa_queue.push_back( std::move( op ) );
	fsa_wake.notify_one();
	return s.lastSeq;
}

static void FSA_WaitSeqLocked( std::unique_lock<std::mutex> &lk, uint64_t seq ) {
	fsa_progress.wait( lk, [seq] { return fsa_doneSeq >= seq; } );
}

int FSA_Open( const char *osPath, const char *qpath, qboolean replace ) {
	fsaEnter_t in;
	if ( !in.ok ) {
		return 0;
	}
	std::unique_lock<std::mutex> lk( fsa_lock );
	const int id = fsa_nextStream++;
	fsaStream_t &s = fsa_streams[id];
	s.osPath = osPath;
	s.qpath = FSA_NormName( qpath );
	s.replace = replace;
	s.lastSeq = 0;
	s.fp = NULL;
	s.failed = qfalse;
	FSA_Queue( FSAO_OPEN, id, NULL, 0 );
	return id;
}

void FSA_Write( int stream, const void *data, int len ) {
	fsaEnter_t in;
	if ( len <= 0 || !in.ok ) {
		return;
	}
	std::unique_lock<std::mutex> lk( fsa_lock );
	if ( fsa_queuedBytes + len > FSA_MAX_QUEUED ) {
		fsa_progress.wait( lk, [len] { return fsa_queuedBytes + len <= FSA_MAX_QUEUED || fsa_queue.empty(); } );
	}
	FSA_Queue( FSAO_WRITE, stream, data, len );
}

void FSA_Flush( int stream ) {
	fsaEnter_t in;
	if ( !in.ok ) {
		return;
	}
	std::unique_lock<std::mutex> lk( fsa_lock );
	const uint64_t seq = FSA_Queue( FSAO_FLUSH, stream, NULL, 0 );
	FSA_WaitSeqLocked( lk, seq );
}

void FSA_Close( int stream ) {
	fsaEnter_t in;
	if ( !in.ok ) {
		return;
	}
	std::unique_lock<std::mutex> lk( fsa_lock );
	FSA_Queue( FSAO_CLOSE, stream, NULL, 0 );
}

qboolean FSA_Failed( int stream ) {
	fsaEnter_t in;
	if ( !in.ok ) {
		return qfalse;
	}
	std::lock_guard<std::mutex> g( fsa_lock );
	auto it = fsa_streams.find( stream );
	return ( it != fsa_streams.end() && it->second.failed ) ? qtrue : qfalse;
}

FILE *FSA_Detach( int stream ) {
	fsaEnter_t in;
	if ( !in.ok ) {
		return NULL;
	}
	std::unique_lock<std::mutex> lk( fsa_lock );
	auto it = fsa_streams.find( stream );
	if ( it == fsa_streams.end() ) {
		return NULL;
	}
	FSA_WaitSeqLocked( lk, it->second.lastSeq );
	it = fsa_streams.find( stream );
	if ( it == fsa_streams.end() ) {
		return NULL;
	}
	FILE *fp = it->second.fp;
	fsa_streams.erase( it );
	return fp;
}

// waits for the queued work on files matching the test, if any
template <typename T> static void FSA_WaitMatching( T match ) {
	fsaEnter_t in;
	if ( !in.ok ) {
		return;
	}
	std::unique_lock<std::mutex> lk( fsa_lock );
	uint64_t seq = 0;
	for ( auto &kv : fsa_streams ) {
		if ( kv.second.lastSeq > fsa_doneSeq && kv.second.lastSeq > seq && match( kv.second ) ) {
			seq = kv.second.lastSeq;
		}
	}
	if ( !seq ) {
		return;
	}
	FSA_WaitSeqLocked( lk, seq );
}

void FSA_WaitName( const char *qpath ) {
	if ( !qpath ) {
		return;
	}
	const std::string n = FSA_NormName( qpath );
	FSA_WaitMatching( [&n]( const fsaStream_t &s ) { return !Q_stricmp( s.qpath.c_str(), n.c_str() ); } );
}

void FSA_WaitOSPath( const char *osPath ) {
	if ( !osPath ) {
		return;
	}
	const std::string p( osPath );
	FSA_WaitMatching( [&p]( const fsaStream_t &s ) {
#ifdef _WIN32
		return !Q_stricmp( s.osPath.c_str(), p.c_str() );
#else
		return s.osPath == p;
#endif
	} );
}

// finishes the queue and ends the thread; limitMsec > 0 gives up on a disk stuck that long
static void FSA_Stop( int limitMsec ) {
	fsaEnter_t in;
	if ( !in.ok ) {
		return;
	}
	std::unique_lock<std::mutex> lk( fsa_lock );
	if ( !fsa_running ) {
		return;
	}
	fsa_quit = true;
	fsa_wake.notify_one();
	bool done = true;
	if ( limitMsec > 0 ) {
		const uint64_t last = fsa_nextSeq - 1;
		done = fsa_progress.wait_for( lk, std::chrono::milliseconds( limitMsec ), [last] { return fsa_doneSeq >= last; } );
	}
	lk.unlock();
	if ( done ) {
		fsa_thread->join();
	} else {
		fsa_thread->detach();
	}
	delete fsa_thread;
	fsa_thread = NULL;
	fsa_running = false;
}

void FSA_Shutdown( void ) {
	FSA_Stop( 0 );
	FSA_Frame();
}

// any process exit, signals included
void FSA_ExitDrain( void ) {
	FSA_Stop( 10000 );
}

// main thread, once a frame: errors to the console
void FSA_Frame( void ) {
	std::vector<std::string> errors;
	{
		std::lock_guard<std::mutex> g( fsa_lock );
		if ( fsa_errors.empty() ) {
			return;
		}
		errors.swap( fsa_errors );
	}
	for ( const std::string &e : errors ) {
		Com_Printf( "%s", e.c_str() );
	}
}
