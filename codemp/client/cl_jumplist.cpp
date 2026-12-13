// Windows jump list: the newest recent servers, each launching the game with +connect

#include "client.h"

#ifdef _WIN32

#include <windows.h>
#include <shobjidl.h>
#include <initguid.h>
#include <propkey.h>

#define JUMPLIST_SERVERS 5

static void JL_Widen( const char *in, wchar_t *out, int size ) {
	if ( !MultiByteToWideChar( 1252, 0, in, -1, out, size ) )
		out[0] = L'\0';
	out[size - 1] = L'\0';
}

static qboolean JL_WasRemoved( IObjectArray *removed, const wchar_t *args ) {
	UINT count = 0;
	if ( !removed || FAILED( removed->GetCount( &count ) ) )
		return qfalse;
	for ( UINT i = 0; i < count; i++ ) {
		IShellLinkW *link;
		if ( FAILED( removed->GetAt( i, IID_PPV_ARGS( &link ) ) ) )
			continue;
		wchar_t linkArgs[MAX_PATH];
		qboolean same = (qboolean)( SUCCEEDED( link->GetArguments( linkArgs, MAX_PATH ) ) && !wcscmp( linkArgs, args ) );
		link->Release();
		if ( same )
			return qtrue;
	}
	return qfalse;
}

static IShellLinkW *JL_MakeLink( const wchar_t *exe, const wchar_t *dir, const serverInfo_t *server, const wchar_t *args ) {
	IShellLinkW *link;
	if ( FAILED( CoCreateInstance( CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS( &link ) ) ) )
		return NULL;

	const char *adr = NET_AdrToString( server->adr );
	char title[MAX_NAME_LENGTH];
	Q_strncpyz( title, server->hostName, sizeof( title ) );
	Q_StripColor( title );
	if ( !title[0] )
		Q_strncpyz( title, adr, sizeof( title ) );

	wchar_t wtitle[MAX_NAME_LENGTH], wadr[64];
	JL_Widen( title, wtitle, ARRAY_LEN( wtitle ) );
	JL_Widen( adr, wadr, ARRAY_LEN( wadr ) );

	link->SetPath( exe );
	link->SetArguments( args );
	link->SetWorkingDirectory( dir );
	link->SetIconLocation( exe, 0 );
	link->SetDescription( wadr );

	IPropertyStore *props;
	qboolean ok = qfalse;
	if ( SUCCEEDED( link->QueryInterface( IID_PPV_ARGS( &props ) ) ) ) {
		size_t bytes = ( wcslen( wtitle ) + 1 ) * sizeof( wchar_t );
		PROPVARIANT pv;
		PropVariantInit( &pv );
		pv.vt = VT_LPWSTR;
		pv.pwszVal = (wchar_t *)CoTaskMemAlloc( bytes );
		if ( pv.pwszVal ) {
			memcpy( pv.pwszVal, wtitle, bytes );
			ok = (qboolean)( SUCCEEDED( props->SetValue( PKEY_Title, pv ) ) && SUCCEEDED( props->Commit() ) );
			PropVariantClear( &pv );
		}
		props->Release();
	}
	if ( !ok ) {
		link->Release();
		return NULL;
	}
	return link;
}

static const char *JL_Build( void ) {
	wchar_t exe[MAX_PATH], dir[MAX_PATH];
	DWORD len = GetModuleFileNameW( NULL, exe, MAX_PATH );
	if ( !len || len >= MAX_PATH )
		return "no exe path";
	wcscpy( dir, exe );
	wchar_t *slash = wcsrchr( dir, L'\\' );
	if ( slash )
		*slash = L'\0';

	ICustomDestinationList *list;
	if ( FAILED( CoCreateInstance( CLSID_DestinationList, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS( &list ) ) ) )
		return "no destination list";

	const char *err = NULL;
	UINT maxSlots = 0;
	IObjectArray *removed = NULL;
	IObjectCollection *items = NULL;
	if ( FAILED( list->BeginList( &maxSlots, IID_PPV_ARGS( &removed ) ) ) ) {
		err = "BeginList failed";
	} else if ( FAILED( CoCreateInstance( CLSID_EnumerableObjectCollection, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS( &items ) ) ) ) {
		err = "no object collection";
		list->AbortList();
	} else {
		int added = 0;
		for ( int i = 0; i < cls.numrecentservers && added < JUMPLIST_SERVERS && added < (int)maxSlots; i++ ) {
			wchar_t args[96];
			char cargs[96];
			Com_sprintf( cargs, sizeof( cargs ), "+connect %s", NET_AdrToString( cls.recentServers[i].adr ) );
			JL_Widen( cargs, args, ARRAY_LEN( args ) );
			if ( JL_WasRemoved( removed, args ) )
				continue;
			IShellLinkW *link = JL_MakeLink( exe, dir, &cls.recentServers[i], args );
			if ( link ) {
				items->AddObject( link );
				link->Release();
				added++;
			}
		}
		if ( added ) {
			IObjectArray *array;
			if ( SUCCEEDED( items->QueryInterface( IID_PPV_ARGS( &array ) ) ) ) {
				if ( FAILED( list->AppendCategory( L"Recents", array ) ) )
					err = "AppendCategory failed";
				array->Release();
			}
		}
		if ( FAILED( list->CommitList() ) && !err )
			err = "CommitList failed";
	}

	if ( items )
		items->Release();
	if ( removed )
		removed->Release();
	list->Release();
	return err;
}

void CL_UpdateJumpList( void ) {
	HRESULT hr = CoInitializeEx( NULL, COINIT_APARTMENTTHREADED );
	const char *err = JL_Build();
	if ( hr != RPC_E_CHANGED_MODE )
		CoUninitialize();
	if ( err )
		Com_DPrintf( "jump list not updated: %s\n", err );
}

#else

void CL_UpdateJumpList( void ) {
}

#endif
