#include "tr_common.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/*
image files a batch of shaders is about to read are decoded ahead on worker threads.
a loader only takes a result for the exact file it was going to read, and anything unusual
(loose file, odd format, decoder warning) is left to the loader, so results never differ.
all bookkeeping is on the main thread; workers see only the file bytes and the output buffer.
*/

#define PD_MAX_BYTES	( 48 * 1024 * 1024 )	// decoded bytes waiting to be taken
#define PD_MAX_AGE		48						// loader calls an untaken result survives
#define PD_LIST_NAMES	4096
#define PD_LIST_KEPT	32						// lists in the file
#define PD_LIST_FILE	"imagehints.dat"		// .dat: readable on a pure server

enum { PD_JPG, PD_PNG };
enum { PD_QUEUED, PD_RUNNING, PD_DONE };

struct pdJob_t {
	std::string	file;
	int			type;
	void		*data;
	int			len;
	byte		*out;
	int			width, height;
	int			state;
	bool		ok;
	bool		list;
	unsigned	seq;
	int			search;
	size_t		bytes;
	bool		prep;			// the renderer's own processing follows the decode
	predecodePrep_t	in;
	void		*prepared;
};

// image names a stretch of loading asked for last time, hinted ahead of the loader this time
struct pdList_t {
	bool		active, paused;
	std::string	name;
	std::vector<std::string>		quiet;		// asked while paused: remembered for its arg only
	std::unordered_map<std::string, int>	args, newArgs;
	std::vector<std::string>		order;
	std::unordered_set<std::string>	asked, loaded, old;
};

struct pdState_t {
	std::mutex					mutex;
	std::condition_variable		work, done;
	std::deque<pdJob_t *>		queue;
	std::vector<std::thread>	threads;
	bool						quit;

	std::unordered_map<std::string, pdJob_t *>	issued;
	std::deque<std::string>						pending, listPending;
	std::unordered_set<std::string>				seen, listSeen, consumed;
	pdList_t	list;
	int			depth;
	size_t		bytes[2];		// waiting, per class: batch, list
	int			count[2];
	unsigned	seq[2];
	qboolean	(*prepArg)( const char *name, int arg, predecodePrep_t *in );
	void		*(*prepare)( const char *file, const byte *pic, int width, int height, const predecodePrep_t *in );
	const byte	*lastPic;
	void		*lastPrepared;
};

static pdState_t *pd;

// what the renderer builds from a decoded image can be built on the worker too, when a list remembers how it was asked for
static qboolean (*s_prepArg)( const char *name, int arg, predecodePrep_t *in );
static void *(*s_prepare)( const char *file, const byte *pic, int width, int height, const predecodePrep_t *in );

static void PD_Run( pdJob_t *job, bool worker )
{
	job->ok = ( job->type == PD_JPG )
		? R_JPGDecodeInto( (const byte *)job->data, job->len, job->out, job->width, job->height ) == qtrue
		: R_PNGDecodeInto( (const byte *)job->data, job->len, job->out, job->width, job->height ) == qtrue;
	if ( worker && job->ok && job->prep ) {
		job->prepared = pd->prepare( job->file.c_str(), job->out, job->width, job->height, &job->in );
	}
}

static void PD_Worker( void )
{
	std::unique_lock<std::mutex> lock( pd->mutex );
	for ( ;; ) {
		while ( !pd->quit && pd->queue.empty() ) {
			pd->work.wait( lock );
		}
		if ( pd->quit ) {
			return;
		}
		pdJob_t *job = pd->queue.front();
		pd->queue.pop_front();
		job->state = PD_RUNNING;
		lock.unlock();
		PD_Run( job, true );
		lock.lock();
		job->state = PD_DONE;
		pd->done.notify_all();
	}
}

static qboolean PD_Start( void )
{
	if ( pd ) {
		return (qboolean)!pd->threads.empty();
	}
	pd = new pdState_t();
	pd->prepArg = s_prepArg;
	pd->prepare = s_prepare;
	unsigned n = std::thread::hardware_concurrency();
	n = ( n <= 1 ) ? 0 : ( n - 1 > 6 ? 6 : n - 1 );
	for ( unsigned i = 0; i < n; i++ ) {
		pd->threads.emplace_back( PD_Worker );
	}
	return (qboolean)( n > 0 );
}

// the job ends up done; one no worker has started runs here
static void PD_Finish( pdJob_t *job )
{
	std::unique_lock<std::mutex> lock( pd->mutex );
	if ( job->state == PD_QUEUED ) {
		for ( auto it = pd->queue.begin(); it != pd->queue.end(); ++it ) {
			if ( *it == job ) {
				pd->queue.erase( it );
				break;
			}
		}
		lock.unlock();
		PD_Run( job, false );	// prepare leaves thread_local data that would keep the library from unloading
		job->state = PD_DONE;
		return;
	}
	while ( job->state != PD_DONE ) {
		pd->done.wait( lock );
	}
}

// an untaken job: never started, or waited for
static void PD_Drop( pdJob_t *job )
{
	{
		std::unique_lock<std::mutex> lock( pd->mutex );
		if ( job->state == PD_QUEUED ) {
			for ( auto it = pd->queue.begin(); it != pd->queue.end(); ++it ) {
				if ( *it == job ) {
					pd->queue.erase( it );
					break;
				}
			}
		} else {
			while ( job->state != PD_DONE ) {
				pd->done.wait( lock );
			}
		}
	}
	pd->bytes[job->list] -= job->bytes;
	pd->count[job->list]--;
	free( job->prepared );
	ri->Z_Free( job->out );
	ri->FS_FreeFile( job->data );
	delete job;
}

static std::string PD_Key( const char *name, bool strip )
{
	std::string s( name );
	if ( strip ) {
		const size_t dot = s.rfind( '.' ), slash = s.rfind( '/' );
		if ( dot != std::string::npos && ( slash == std::string::npos || dot > slash ) ) {
			s.erase( dot );
		}
	}
	for ( auto &c : s ) {
		c = (char)tolower( (unsigned char)c );
	}
	return s;
}

// the files R_LoadImage would try for this name, in its order
static void PD_Issue( const std::string &name, bool list )
{
	static const char *exts[] = { "jpg", "png", "tga" };	// R_ImageLoader_Init order
	char stripped[MAX_QPATH];
	const char *ext = COM_GetExtension( name.c_str() );
	int first = -1;

	for ( int i = 0; i < 3; i++ ) {
		if ( !Q_stricmp( ext, exts[i] ) ) {
			first = i;
		}
	}
	COM_StripExtension( name.c_str(), stripped, sizeof( stripped ) );

	for ( int n = ( first >= 0 ) ? -1 : 0; n < 3; n++ ) {
		int e = ( n < 0 ) ? first : n;
		if ( n >= 0 && e == first ) {
			continue;
		}
		char file[MAX_QPATH * 2];
		if ( n < 0 ) {
			Q_strncpyz( file, name.c_str(), sizeof( file ) );
		} else {
			Com_sprintf( file, sizeof( file ), "%s.%s", stripped, exts[e] );
		}

		if ( e == 2 ) {
			if ( ri->FS_ReadFile( file, NULL ) > 0 ) {
				return;		// a tga is the loader's
			}
			continue;
		}

		void *data = NULL;
		const int looseReads = ri->FS_LooseReadCount();
		int len = ri->FS_ReadFile( file, &data );
		if ( !data || len < 0 ) {
			continue;
		}
		int width, height;
		qboolean ok = ( e == 0 ) ? R_JPGPeek( (const byte *)data, len, &width, &height )
								 : R_PNGPeek( (const byte *)data, len, &width, &height );
		std::string key = PD_Key( file, false );
		if ( !ok || ri->FS_LooseReadCount() != looseReads || pd->issued.count( key ) ) {
			ri->FS_FreeFile( data );
			return;
		}

		pdJob_t *job = new pdJob_t();
		job->file = key;
		job->type = ( e == 0 ) ? PD_JPG : PD_PNG;
		job->data = data;
		job->len = len;
		job->width = width;
		job->height = height;
		// the tags and alignment the loaders use
		job->out = ( e == 0 ) ? (byte *)ri->Z_Malloc( width * height * 4, TAG_TEMP_WORKSPACE, qfalse, 4 )
							  : (byte *)ri->Z_Malloc( width * height * 4, TAG_TEMP_PNG, qfalse, 4 );
		job->state = PD_QUEUED;
		job->list = list;
		job->search = ri->FS_SearchIdentity();
		job->seq = pd->seq[list];
		job->bytes = (size_t)width * height * 4;
		const auto arg = pd->list.args.find( PD_Key( name.c_str(), true ) );
		if ( pd->prepare && arg != pd->list.args.end() && arg->second >= 0 && pd->prepArg( file, arg->second, &job->in ) ) {
			job->prep = true;
			job->bytes *= 2;
		}
		pd->issued[key] = job;
		pd->bytes[list] += job->bytes;
		pd->count[list]++;
		{
			std::lock_guard<std::mutex> lock( pd->mutex );
			pd->queue.push_back( job );
		}
		pd->work.notify_one();
		return;
	}
}

// the engine reads the file the loader will want for name ahead, on a thread of its own
static void PD_Prefetch( const char *name, bool urgent )
{
	static const char *exts[] = { "jpg", "png", "tga" };	// R_ImageLoader_Init order
	char stripped[MAX_QPATH];
	const char *ext = COM_GetExtension( name );
	int first = -1;

	for ( int i = 0; i < 3; i++ ) {
		if ( !Q_stricmp( ext, exts[i] ) ) {
			first = i;
		}
	}
	COM_StripExtension( name, stripped, sizeof( stripped ) );

	for ( int n = ( first >= 0 ) ? -1 : 0; n < 3; n++ ) {
		int e = ( n < 0 ) ? first : n;
		if ( n >= 0 && e == first ) {
			continue;
		}
		char file[MAX_QPATH * 2];
		if ( n < 0 ) {
			Q_strncpyz( file, name, sizeof( file ) );
		} else {
			Com_sprintf( file, sizeof( file ), "%s.%s", stripped, exts[e] );
		}
		if ( ri->FS_Prefetch( file, (qboolean)urgent ) != 0 ) {
			return;		// found in a pk3, or a loose file is the loader's
		}
	}
}

static void PD_Pump( void )
{
	for ( auto it = pd->issued.begin(); it != pd->issued.end(); ) {
		if ( pd->seq[it->second->list] - it->second->seq > PD_MAX_AGE ) {
			PD_Drop( it->second );
			it = pd->issued.erase( it );
		} else {
			++it;
		}
	}
	const int maxOut = (int)pd->threads.size() * 2 + 2;
	for ( int list = 0; list < 2; list++ ) {
		std::deque<std::string> &q = list ? pd->listPending : pd->pending;
		while ( !q.empty() && pd->count[list] < maxOut && ( !pd->count[list] || pd->bytes[list] < PD_MAX_BYTES ) ) {
			std::string name = q.front();
			q.pop_front();
			if ( !pd->consumed.count( PD_Key( name.c_str(), true ) ) ) {
				PD_Issue( name, list != 0 );
			}
		}
	}
}

static void PD_Clear( void )
{
	for ( auto &it : pd->issued ) {
		PD_Drop( it.second );
	}
	pd->issued.clear();
	pd->pending.clear();
	pd->listPending.clear();
	pd->seen.clear();
	pd->listSeen.clear();
	pd->consumed.clear();
	free( pd->lastPrepared );
	pd->lastPrepared = NULL;
	pd->lastPic = NULL;
	ri->FS_PrefetchClear();
}

void R_PredecodeSetPrepare( qboolean (*arg)( const char *name, int arg, predecodePrep_t *in ),
	void *(*prepare)( const char *file, const byte *pic, int width, int height, const predecodePrep_t *in ) )
{
	s_prepArg = arg;
	s_prepare = prepare;
	if ( pd ) {
		pd->prepArg = arg;
		pd->prepare = prepare;
	}
}

// before a loader runs: a result nobody asked for must not meet a later pic at the same address
void R_PredecodeForgetPrepared( void )
{
	if ( pd && pd->lastPrepared ) {
		free( pd->lastPrepared );
		pd->lastPrepared = NULL;
	}
	if ( pd ) {
		pd->lastPic = NULL;
	}
}

// the prepared result for the pic the last take returned; the caller frees it
void *R_PredecodeTakePrepared( const byte *pic )
{
	if ( !pd || !pd->lastPrepared || pd->lastPic != pic ) {
		return NULL;
	}
	void *out = pd->lastPrepared;
	pd->lastPrepared = NULL;
	return out;
}

void R_PredecodeBegin( void )
{
	if ( !PD_Start() ) {
		return;
	}
	pd->depth++;
}

// name as the image lookup gets it
void R_PredecodeHint( const char *name )
{
	if ( !pd || pd->depth <= 0 || pd->threads.empty() || !name || !name[0] || strlen( name ) >= MAX_QPATH ) {
		return;
	}
	// a hint from a batch inside a list's stretch goes ahead of the list
	const bool list = pd->list.active && pd->depth == 1;
	if ( !( list ? pd->listSeen : pd->seen ).insert( PD_Key( name, true ) ).second ) {
		return;
	}
	( list ? pd->listPending : pd->pending ).push_back( name );
	PD_Prefetch( name, !list );	// a batch's images are wanted now, a list's later
	PD_Pump();
}

void R_PredecodeEnd( void )
{
	if ( !pd || pd->depth <= 0 ) {
		return;
	}
	if ( --pd->depth == 0 ) {
		PD_Clear();
	} else if ( pd->depth == 1 && pd->list.active ) {
		// the batch is over, the list goes on
		for ( auto it = pd->issued.begin(); it != pd->issued.end(); ) {
			if ( !it->second->list ) {
				PD_Drop( it->second );
				it = pd->issued.erase( it );
			} else {
				++it;
			}
		}
		pd->pending.clear();
		pd->seen.clear();
		PD_Pump();
	}
}

// after an error unwound through a batch, and before the renderer goes away
void R_PredecodeReset( qboolean stopThreads )
{
	if ( !pd ) {
		return;
	}
	PD_Clear();
	pd->depth = 0;
	pd->list = pdList_t();
	if ( stopThreads ) {
		{
			std::lock_guard<std::mutex> lock( pd->mutex );
			pd->quit = true;
		}
		pd->work.notify_all();
		for ( auto &t : pd->threads ) {
			t.join();
		}
		delete pd;
		pd = NULL;
	}
}

// from a loader about to read filename
qboolean R_PredecodeTake( const char *filename, byte **pic, int *width, int *height )
{
	if ( !pd || pd->depth <= 0 ) {
		return qfalse;
	}
	pd->seq[0]++;
	pd->consumed.insert( PD_Key( filename, true ) );
	auto it = pd->issued.find( PD_Key( filename, false ) );
	if ( it == pd->issued.end() ) {
		PD_Pump();
		return qfalse;
	}
	pdJob_t *job = it->second;
	pd->issued.erase( it );
	PD_Finish( job );
	const bool ok = job->ok && job->search == ri->FS_SearchIdentity();
	free( pd->lastPrepared );
	pd->lastPrepared = NULL;
	pd->lastPic = NULL;
	if ( ok ) {
		pd->lastPic = job->out;
		pd->lastPrepared = job->prepared;
		job->prepared = NULL;
		*pic = job->out;
		*width = job->width;
		*height = job->height;
	} else {
		ri->Z_Free( job->out );
		free( job->prepared );
	}
	pd->bytes[job->list] -= job->bytes;
	pd->count[job->list]--;
	ri->FS_FreeFile( job->data );
	delete job;
	PD_Pump();
	return (qboolean)ok;
}

typedef std::vector<std::pair<std::string, std::string> > pdSections_t;

// "[name]" lines, each followed by its image names
static void PD_ReadLists( pdSections_t &out )
{
	void *data = NULL;
	const int len = ri->FS_ReadFile( PD_LIST_FILE, &data );
	if ( data && len > 0 ) {
		const std::string text( (const char *)data, len );
		size_t pos = 0;
		while ( pos < text.size() ) {
			size_t end = text.find( '\n', pos );
			if ( end == std::string::npos ) {
				end = text.size();
			}
			if ( text[pos] == '[' && end > pos + 2 && text[end - 1] == ']' ) {
				out.push_back( std::make_pair( text.substr( pos + 1, end - pos - 2 ), std::string() ) );
			} else if ( !out.empty() && end > pos ) {
				out.back().second.append( text, pos, end - pos );
				out.back().second += '\n';
			}
			pos = end + 1;
		}
	}
	if ( data ) {
		ri->FS_FreeFile( data );
	}
}

/*
a list covers a stretch whose image names are not known ahead (menu start, a load's module init).
the names asked for are written down when the stretch ends and hinted when it next begins.
*/
void R_PredecodeListBegin( const char *name, void (*image)( const char *name ) )
{
	R_PredecodeListEnd( qfalse );
	if ( !PD_Start() || pd->depth != 0 ) {
		return;
	}
	R_PredecodeBegin();
	pdList_t &l = pd->list;
	l = pdList_t();
	l.active = true;
	l.name = name;

	// "load_<map>" without a list of its own takes the latest "load_" one
	pdSections_t lists;
	PD_ReadLists( lists );
	const char *sep = strchr( name, '_' );
	const std::string kind = sep ? std::string( name, sep - name + 1 ) : std::string();
	const std::string *text = NULL;
	for ( const auto &it : lists ) {
		if ( it.first == l.name ) {
			text = &it.second;
			break;
		}
		if ( !text && !kind.empty() && !it.first.compare( 0, kind.size(), kind ) ) {
			text = &it.second;
		}
	}
	if ( !text ) {
		return;
	}
	size_t pos = 0;
	std::vector<std::string> hinted;
	while ( pos < text->size() && l.old.size() < PD_LIST_NAMES && l.args.size() < PD_LIST_NAMES ) {
		size_t end = text->find( '\n', pos );
		if ( end == std::string::npos ) {
			end = text->size();
		}
		// "name", "name arg", or "!name arg" for one that is not hinted from here
		std::string line = text->substr( pos, end - pos );
		pos = end + 1;
		const bool quiet = !line.empty() && line[0] == '!';
		if ( quiet ) {
			line.erase( 0, 1 );
		}
		int arg = -1;
		const size_t space = line.find( ' ' );
		if ( space != std::string::npos ) {
			arg = atoi( line.c_str() + space + 1 );
			line.erase( space );
		}
		bool ok = !line.empty() && line.size() < MAX_QPATH;
		for ( size_t i = 0; ok && i < line.size(); i++ ) {
			ok = line[i] > ' ' && line[i] < 127;
		}
		if ( !ok ) {
			continue;
		}
		const std::string key = PD_Key( line.c_str(), true );
		if ( arg >= 0 ) {
			l.args[key] = arg;
		}
		if ( !quiet && l.old.insert( key ).second ) {
			hinted.push_back( line );
		}
	}
	for ( const auto &name : hinted ) {
		image( name.c_str() );
	}
}

void R_PredecodeListEnd( qboolean save )
{
	if ( !pd || !pd->list.active ) {
		return;
	}
	pdList_t &l = pd->list;
	if ( save ) {
		std::string text;
		for ( int quiet = 0; quiet < 2; quiet++ ) {
			for ( const auto &name : quiet ? l.quiet : l.order ) {
				const std::string key = PD_Key( name.c_str(), true );
				const auto arg = l.newArgs.find( key );
				if ( quiet ? arg == l.newArgs.end() : ( !l.loaded.count( key ) && !l.old.count( key ) ) ) {
					continue;
				}
				if ( quiet ) {
					text += '!';
				}
				text += name;
				if ( arg != l.newArgs.end() ) {
					text += va( " %d", arg->second );
				}
				text += '\n';
			}
		}
		// latest first, the oldest lists fall off
		pdSections_t lists;
		PD_ReadLists( lists );
		size_t at = 0;
		while ( at < lists.size() && lists[at].first != l.name ) {
			at++;
		}
		if ( at >= lists.size() || at >= PD_LIST_KEPT / 4 || lists[at].second != text ) {
			if ( at < lists.size() ) {
				lists.erase( lists.begin() + at );
			}
			lists.insert( lists.begin(), std::make_pair( l.name, text ) );
			if ( lists.size() > PD_LIST_KEPT ) {
				lists.resize( PD_LIST_KEPT );
			}
			std::string out;
			for ( const auto &it : lists ) {
				out += '[' + it.first + "]\n" + it.second;
			}
			ri->FS_WriteFile( PD_LIST_FILE, out.data(), (int)out.size() );
		}
	}
	l = pdList_t();
	R_PredecodeEnd();
}

// an image lookup by name, found or not. arg: how the renderer was asked, for its prepare step, or -1
void R_PredecodeNote( const char *name, int arg )
{
	if ( !pd || !pd->list.active || !name[0] || name[0] == '*' || name[0] == '$' || strlen( name ) >= MAX_QPATH ) {
		return;
	}
	pdList_t &l = pd->list;
	if ( (int)l.asked.size() < PD_LIST_NAMES && l.asked.insert( PD_Key( name, true ) ).second ) {
		( l.paused ? l.quiet : l.order ).push_back( name );
		if ( arg >= 0 ) {
			l.newArgs[PD_Key( name, true )] = arg;
		}
	}
}

// the world's images are hinted by its own batch
void R_PredecodeNotePause( qboolean pause )
{
	if ( pd && pd->list.active ) {
		pd->list.paused = pause != qfalse;
	}
}

// name was read from a jpg or png
void R_PredecodeNoteLoaded( const char *name )
{
	if ( pd && pd->list.active ) {
		pd->list.loaded.insert( PD_Key( name, true ) );
		if ( pd->depth == 1 ) {
			pd->seq[1]++;	// a list result ages by images loaded outside a batch
		}
	}
}

// the image names in a shader body (text starts after the shader's name)
void R_PredecodeShaderText( const char *text, void (*image)( const char *name ) )
{
	static const char *suf[6] = { "rt", "bk", "lf", "ft", "up", "dn" };
	const char *p = text;
	char *token = COM_ParseExt( &p, qtrue );
	int depth = 1;

	if ( token[0] != '{' ) {
		return;
	}
	while ( depth > 0 ) {
		token = COM_ParseExt( &p, qtrue );
		if ( !token[0] ) {
			return;
		}
		if ( token[0] == '{' ) {
			depth++;
		} else if ( token[0] == '}' ) {
			depth--;
		} else if ( depth == 2 && ( !Q_stricmp( token, "map" ) || !Q_stricmp( token, "clampmap" ) ) ) {
			token = COM_ParseExt( &p, qfalse );
			if ( token[0] ) {
				image( token );
			}
		} else if ( depth == 2 && ( !Q_stricmp( token, "animMap" ) || !Q_stricmp( token, "clampanimMap" ) || !Q_stricmp( token, "oneshotanimMap" ) ) ) {
			COM_ParseExt( &p, qfalse );
			for ( ;; ) {
				token = COM_ParseExt( &p, qfalse );
				if ( !token[0] ) {
					break;
				}
				image( token );
			}
		} else if ( depth == 1 && !Q_stricmp( token, "skyParms" ) ) {
			for ( int box = 0; box < 3; box++ ) {
				char name[MAX_QPATH];
				token = COM_ParseExt( &p, qfalse );
				if ( !token[0] ) {
					break;
				}
				if ( box == 1 || !strcmp( token, "-" ) ) {
					continue;
				}
				Q_strncpyz( name, token, sizeof( name ) );
				for ( int i = 0; i < 6; i++ ) {
					image( va( "%s_%s", name, suf[i] ) );
				}
			}
		}
	}
}
