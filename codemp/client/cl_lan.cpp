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

#include "client.h"
#include <vector>

// This is for compatibility of old servercache only
// Remove when 64-bit
int				cls_nummplayerservers;
serverInfo_t	cls_mplayerServers[MAX_OTHER_SERVERS];

/*
====================
LAN_LoadCachedServers
====================
*/
void LAN_LoadCachedServers( ) {
	int size;
	fileHandle_t fileIn;
	cls.numglobalservers = cls_nummplayerservers = cls.numfavoriteservers = 0;
	cls.numGlobalServerAddresses = 0;
	if (FS_SV_FOpenFileRead("servercache.dat", &fileIn)) {
		FS_Read(&cls.numglobalservers, sizeof(int), fileIn);
		FS_Read(&cls_nummplayerservers, sizeof(int), fileIn);
		FS_Read(&cls.numfavoriteservers, sizeof(int), fileIn);
		FS_Read(&size, sizeof(int), fileIn);
		if (size == sizeof(cls.globalServers) + sizeof(cls.favoriteServers) + sizeof(cls_mplayerServers)) {
			FS_Read(&cls.globalServers, sizeof(cls.globalServers), fileIn);
			FS_Read(&cls_mplayerServers, sizeof(cls_mplayerServers), fileIn);
			FS_Read(&cls.favoriteServers, sizeof(cls.favoriteServers), fileIn);
		} else {
			cls.numglobalservers = cls_nummplayerservers = cls.numfavoriteservers = 0;
			cls.numGlobalServerAddresses = 0;
		}
		FS_FCloseFile(fileIn);
	}
}

/*
====================
LAN_SaveServersToCache
====================
*/
void LAN_SaveServersToCache( ) {
	int size;
	fileHandle_t fileOut;

	if ( com_noConfigWrite && com_noConfigWrite->integer )
		return;

	fileOut = FS_SV_FOpenFileWrite("servercache.dat");
	FS_Write(&cls.numglobalservers, sizeof(int), fileOut);
	FS_Write(&cls_nummplayerservers, sizeof(int), fileOut);
	FS_Write(&cls.numfavoriteservers, sizeof(int), fileOut);
	size = sizeof(cls.globalServers) + sizeof(cls.favoriteServers) + sizeof(cls_mplayerServers);
	FS_Write(&size, sizeof(int), fileOut);
	FS_Write(&cls.globalServers, sizeof(cls.globalServers), fileOut);
	FS_Write(&cls_mplayerServers, sizeof(cls_mplayerServers), fileOut);
	FS_Write(&cls.favoriteServers, sizeof(cls.favoriteServers), fileOut);
	FS_FCloseFile(fileOut);
}

#define RECENTS_FILE "recentservers.txt"

static void LAN_SaveRecentServers( void ) {
	if ( com_noConfigWrite && com_noConfigWrite->integer )
		return;

	fileHandle_t f = FS_SV_FOpenFileWrite( RECENTS_FILE );
	if ( !f )
		return;
	for ( int i = 0; i < cls.numrecentservers; i++ ) {
		const serverInfo_t *server = &cls.recentServers[i];
		const char *adr = NET_AdrToString( server->adr );
		const char *line = va( "%s\t%s\n", adr, Q_stricmp( server->hostName, adr ) ? server->hostName : "" );
		FS_Write( line, strlen( line ), f );
	}
	FS_FCloseFile( f );
	CL_UpdateJumpList();
}

// drops the control characters a hostname may carry, so it fits on one line of the file
static void LAN_CleanRecentName( char *out, const char *in, int size ) {
	int n = 0;
	for ( ; *in && n < size - 1; in++ ) {
		if ( (unsigned char)*in >= ' ' && *in != 0x7f )
			out[n++] = *in;
	}
	out[n] = '\0';
}

// reads the recents file into out, newest first; qfalse if it can't be read
static qboolean LAN_ReadRecentServers( serverInfo_t *out, int *count ) {
	fileHandle_t f;
	*count = 0;
	int len = FS_SV_FOpenFileRead( RECENTS_FILE, &f );
	if ( !f )
		return qfalse;
	if ( len <= 0 || len > 16384 ) {
		FS_FCloseFile( f );
		return qfalse;
	}
	char *buf = (char *)Z_Malloc( len + 1, TAG_TEMP_WORKSPACE, qtrue );
	FS_Read( buf, len, f );
	FS_FCloseFile( f );
	buf[len] = '\0';

	char *p = buf;
	while ( *p && *count < MAX_RECENT_SERVERS ) {
		char *eol = strpbrk( p, "\r\n" );
		if ( eol )
			*eol = '\0';
		char *name = strchr( p, '\t' );
		if ( name )
			*name++ = '\0';
		netadr_t adr;
		if ( *p && NET_StringToAdr( p, &adr ) && adr.type != NA_BAD && adr.type != NA_LOOPBACK ) {
			int i;
			for ( i = 0; i < *count; i++ ) {
				if ( NET_CompareAdr( out[i].adr, adr ) )
					break;
			}
			if ( i == *count ) {
				serverInfo_t *server = &out[(*count)++];
				Com_Memset( server, 0, sizeof( *server ) );
				server->adr = adr;
				if ( name && *name )
					LAN_CleanRecentName( server->hostName, name, sizeof( server->hostName ) );
				else
					Q_strncpyz( server->hostName, p, sizeof( server->hostName ) );
				server->ping = -1;
				server->visible = qtrue;
			}
		}
		if ( !eol )
			break;
		p = eol + 1;
	}
	Z_Free( buf );
	return qtrue;
}

static void LAN_LoadRecentServers( void ) {
	LAN_ReadRecentServers( cls.recentServers, &cls.numrecentservers );
}

// takes the file's list, which another game window may have changed, keeping what this one knows of each server
static void LAN_SyncRecentServers( void ) {
	if ( com_noConfigWrite && com_noConfigWrite->integer )
		return;
	serverInfo_t *disk = (serverInfo_t *)Z_Malloc( sizeof( cls.recentServers ), TAG_TEMP_WORKSPACE, qtrue );
	int count;
	if ( LAN_ReadRecentServers( disk, &count ) ) {
		for ( int i = 0; i < count; i++ ) {
			for ( int j = 0; j < cls.numrecentservers; j++ ) {
				if ( NET_CompareAdr( cls.recentServers[j].adr, disk[i].adr ) ) {
					char name[MAX_NAME_LENGTH];
					Q_strncpyz( name, disk[i].hostName, sizeof( name ) );
					disk[i] = cls.recentServers[j];
					if ( cls.recentServers[j].ping <= 0 ) // no answer yet: the file's name may be newer
						Q_strncpyz( disk[i].hostName, name, sizeof( disk[i].hostName ) );
					break;
				}
			}
		}
		Com_Memcpy( cls.recentServers, disk, count * sizeof( serverInfo_t ) );
		cls.numrecentservers = count;
	}
	Z_Free( disk );
}

void LAN_InitRecentServers( void ) {
	LAN_LoadRecentServers();
	if ( !com_noConfigWrite || !com_noConfigWrite->integer )
		CL_UpdateJumpList();
}

static int LAN_FindRecentServer( netadr_t adr ) {
	for ( int i = 0; i < cls.numrecentservers; i++ ) {
		if ( NET_CompareAdr( cls.recentServers[i].adr, adr ) )
			return i;
	}
	return -1;
}

// records a recent server's real name, saving only when it changed
void LAN_SetRecentServerName( netadr_t adr, const char *name ) {
	char clean[MAX_NAME_LENGTH];
	LAN_CleanRecentName( clean, name, sizeof( clean ) );
	if ( !clean[0] )
		return;
	int i = LAN_FindRecentServer( adr );
	if ( i < 0 || !strcmp( cls.recentServers[i].hostName, clean ) )
		return;
	LAN_SyncRecentServers(); // a change to save: start from the newest list
	i = LAN_FindRecentServer( adr );
	if ( i >= 0 && strcmp( cls.recentServers[i].hostName, clean ) ) {
		Q_strncpyz( cls.recentServers[i].hostName, clean, sizeof( cls.recentServers[i].hostName ) );
		LAN_SaveRecentServers();
	}
}

// moves adr to the top of the recents, adding it if new
void LAN_AddRecentServer( netadr_t adr, const char *name ) {
	if ( adr.type == NA_LOOPBACK || adr.type == NA_BAD )
		return;

	LAN_SyncRecentServers();
	serverInfo_t entry;
	int i;
	for ( i = 0; i < cls.numrecentservers; i++ ) {
		if ( NET_CompareAdr( cls.recentServers[i].adr, adr ) )
			break;
	}
	if ( i < cls.numrecentservers ) {
		entry = cls.recentServers[i];
	} else {
		Com_Memset( &entry, 0, sizeof( entry ) );
		entry.adr = adr;
		Q_strncpyz( entry.hostName, name, sizeof( entry.hostName ) );
		entry.ping = -1;
		entry.visible = qtrue;
		if ( cls.numrecentservers < MAX_RECENT_SERVERS )
			cls.numrecentservers++;
		i = cls.numrecentservers - 1;
	}
	memmove( &cls.recentServers[1], &cls.recentServers[0], i * sizeof( serverInfo_t ) );
	cls.recentServers[0] = entry;
	LAN_SaveRecentServers();
}

/*
====================
LAN_ResetPings
====================
*/
void LAN_ResetPings(int source) {
	int count,i;
	serverInfo_t *servers = NULL;
	count = 0;

	switch (source) {
		case AS_LOCAL :
			servers = &cls.localServers[0];
			count = MAX_OTHER_SERVERS;
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			servers = &cls.globalServers[0];
			count = MAX_GLOBAL_SERVERS;
			break;
		case AS_FAVORITES :
			servers = &cls.favoriteServers[0];
			count = MAX_OTHER_SERVERS;
			break;
		case AS_RECENTS :
			servers = &cls.recentServers[0];
			count = MAX_RECENT_SERVERS;
			break;
	}
	if (servers) {
		for (i = 0; i < count; i++) {
			servers[i].ping = -1;
		}
	}
}

/*
====================
LAN_AddServer
====================
*/
int LAN_AddServer(int source, const char *name, const char *address) {
	int max, *count, i;
	netadr_t adr;
	serverInfo_t *servers = NULL;
	max = MAX_OTHER_SERVERS;
	count = NULL;

	switch (source) {
		case AS_LOCAL :
			count = &cls.numlocalservers;
			servers = &cls.localServers[0];
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			max = MAX_GLOBAL_SERVERS;
			count = &cls.numglobalservers;
			servers = &cls.globalServers[0];
			break;
		case AS_FAVORITES :
			count = &cls.numfavoriteservers;
			servers = &cls.favoriteServers[0];
			break;
	}
	if (servers && *count < max) {
		NET_StringToAdr( address, &adr );
		for ( i = 0; i < *count; i++ ) {
			if (NET_CompareAdr(servers[i].adr, adr)) {
				break;
			}
		}
		if (i >= *count) {
			servers[*count].adr = adr;
			Q_strncpyz(servers[*count].hostName, name, sizeof(servers[*count].hostName));
			servers[*count].visible = qtrue;
			(*count)++;
			return 1;
		}
		return 0;
	}
	return -1;
}

int LAN_AddFavAddr( const char *address ) {
	if ( cls.numfavoriteservers < MAX_OTHER_SERVERS ) {
		netadr_t adr;
		if ( !NET_StringToAdr( address, &adr ) ) {
			return 2;
		}
		if ( adr.type == NA_BAD ) {
			return 3;
		}

		for ( int i = 0; i < cls.numfavoriteservers; i++ ) {
			if ( NET_CompareAdr( cls.favoriteServers[i].adr, adr ) ) {
				return 0;
			}
		}
		cls.favoriteServers[cls.numfavoriteservers].adr = adr;
		Q_strncpyz( cls.favoriteServers[cls.numfavoriteservers].hostName, address,
			sizeof(cls.favoriteServers[cls.numfavoriteservers].hostName) );
		cls.favoriteServers[cls.numfavoriteservers].visible = qtrue;
		cls.numfavoriteservers++;
		return 1;
	}

	return -1;
}

/*
====================
LAN_RemoveServer
====================
*/
void LAN_RemoveServer(int source, const char *addr) {
	int *count, i;
	serverInfo_t *servers = NULL;
	count = NULL;
	switch (source) {
		case AS_LOCAL :
			count = &cls.numlocalservers;
			servers = &cls.localServers[0];
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			count = &cls.numglobalservers;
			servers = &cls.globalServers[0];
			break;
		case AS_FAVORITES :
			count = &cls.numfavoriteservers;
			servers = &cls.favoriteServers[0];
			break;
		case AS_RECENTS :
			count = &cls.numrecentservers;
			servers = &cls.recentServers[0];
			break;
	}
	if (source == AS_RECENTS) {
		LAN_SyncRecentServers();
	}
	if (servers) {
		netadr_t comp;
		NET_StringToAdr( addr, &comp );
		for (i = 0; i < *count; i++) {
			if (NET_CompareAdr( comp, servers[i].adr)) {
				int j = i;
				while (j < *count - 1) {
					Com_Memcpy(&servers[j], &servers[j+1], sizeof(servers[j]));
					j++;
				}
				(*count)--;
				break;
			}
		}
		if (source == AS_RECENTS) {
			LAN_SaveRecentServers();
		}
	}
}


/*
====================
LAN_GetServerCount
====================
*/
int LAN_GetServerCount( int source ) {
	switch (source) {
		case AS_LOCAL :
			return cls.numlocalservers;
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			return cls.numglobalservers;
			break;
		case AS_FAVORITES :
			return cls.numfavoriteservers;
			break;
		case AS_RECENTS :
			return cls.numrecentservers;
			break;
	}
	return 0;
}

/*
====================
LAN_GetLocalServerAddressString
====================
*/
void LAN_GetServerAddressString( int source, int n, char *buf, int buflen ) {
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				Q_strncpyz(buf, NET_AdrToString( cls.localServers[n].adr) , buflen );
				return;
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < MAX_GLOBAL_SERVERS) {
				Q_strncpyz(buf, NET_AdrToString( cls.globalServers[n].adr) , buflen );
				return;
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				Q_strncpyz(buf, NET_AdrToString( cls.favoriteServers[n].adr) , buflen );
				return;
			}
			break;
		case AS_RECENTS :
			if (n >= 0 && n < MAX_RECENT_SERVERS) {
				Q_strncpyz(buf, NET_AdrToString( cls.recentServers[n].adr) , buflen );
				return;
			}
			break;
	}
	buf[0] = '\0';
}

// the countries servers report, by address; not in serverInfo_t, whose size servercache.dat depends on
typedef struct lanCountry_s {
	netadr_t	adr;
	char		country[3];
} lanCountry_t;

static std::vector<lanCountry_t> lanCountries;

void LAN_SetServerCountry( netadr_t adr, const char *country ) {
	const bool valid = strlen( country ) == 2 && Q_isalpha( country[0] ) && Q_isalpha( country[1] );
	for ( size_t i = 0; i < lanCountries.size(); i++ ) {
		if ( !NET_CompareAdr( lanCountries[i].adr, adr ) )
			continue;
		if ( valid )
			Q_strncpyz( lanCountries[i].country, country, sizeof( lanCountries[i].country ) );
		else
			lanCountries.erase( lanCountries.begin() + i );
		return;
	}
	if ( valid && lanCountries.size() < MAX_GLOBAL_SERVERS ) {
		lanCountry_t entry;
		entry.adr = adr;
		Q_strncpyz( entry.country, country, sizeof( entry.country ) );
		lanCountries.push_back( entry );
	}
}

static const char *LAN_GetServerCountry( const netadr_t &adr ) {
	for ( size_t i = 0; i < lanCountries.size(); i++ ) {
		if ( NET_CompareAdr( lanCountries[i].adr, adr ) )
			return lanCountries[i].country;
	}
	return "";
}

/*
====================
LAN_GetServerInfo
====================
*/
void LAN_GetServerInfo( int source, int n, char *buf, int buflen ) {
	char info[MAX_STRING_CHARS];
	serverInfo_t *server = NULL;
	info[0] = '\0';
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.localServers[n];
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < MAX_GLOBAL_SERVERS) {
				server = &cls.globalServers[n];
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.favoriteServers[n];
			}
			break;
		case AS_RECENTS :
			if (n >= 0 && n < MAX_RECENT_SERVERS) {
				server = &cls.recentServers[n];
			}
			break;
	}
	if (server && buf) {
		buf[0] = '\0';
		Info_SetValueForKey( info, "hostname", server->hostName);
		Info_SetValueForKey( info, "mapname", server->mapName);
		Info_SetValueForKey( info, "clients", va("%i",server->clients));
		Info_SetValueForKey( info, "sv_maxclients", va("%i",server->maxClients));
		Info_SetValueForKey( info, "ping", va("%i",server->ping));
		Info_SetValueForKey( info, "minping", va("%i",server->minPing));
		Info_SetValueForKey( info, "maxping", va("%i",server->maxPing));
		Info_SetValueForKey( info, "nettype", va("%i",server->netType));
		Info_SetValueForKey( info, "needpass", va("%i", server->needPassword ) );
		Info_SetValueForKey( info, "truejedi", va("%i", server->trueJedi ) );
		Info_SetValueForKey( info, "wdisable", va("%i", server->weaponDisable ) );
		Info_SetValueForKey( info, "fdisable", va("%i", server->forceDisable ) );
		Info_SetValueForKey( info, "game", server->game);
		Info_SetValueForKey( info, "gametype", va("%i",server->gameType));
		Info_SetValueForKey( info, "addr", NET_AdrToString(server->adr));
		Info_SetValueForKey( info, "g_humanplayers", va( "%i", server->humans ) );
		Info_SetValueForKey( info, "bots", va( "%i", server->bots ) );
		Info_SetValueForKey( info, "country", LAN_GetServerCountry( server->adr ) );
//		Info_SetValueForKey( info, "sv_allowAnonymous", va("%i", server->allowAnonymous));
//		Info_SetValueForKey( info, "pure", va("%i", server->pure ) );
		Q_strncpyz(buf, info, buflen);
	} else {
		if (buf) {
			buf[0] = '\0';
		}
	}
}

/*
====================
LAN_GetServerPing
====================
*/
int LAN_GetServerPing( int source, int n ) {
	serverInfo_t *server = NULL;
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.localServers[n];
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < MAX_GLOBAL_SERVERS) {
				server = &cls.globalServers[n];
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				server = &cls.favoriteServers[n];
			}
			break;
		case AS_RECENTS :
			if (n >= 0 && n < MAX_RECENT_SERVERS) {
				server = &cls.recentServers[n];
			}
			break;
	}
	if (server) {
		return server->ping;
	}
	return -1;
}

/*
====================
LAN_GetServerPtr
====================
*/
static serverInfo_t *LAN_GetServerPtr( int source, int n ) {
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return &cls.localServers[n];
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < MAX_GLOBAL_SERVERS) {
				return &cls.globalServers[n];
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return &cls.favoriteServers[n];
			}
			break;
		case AS_RECENTS :
			if (n >= 0 && n < MAX_RECENT_SERVERS) {
				return &cls.recentServers[n];
			}
			break;
	}
	return NULL;
}

// remove colors and anything that is not 0-9 or Az-Zz
static void CleanLanString(char *string) {
	char*	d;
	char*	s;
	int		c;

	s = string;
	d = string;
	while ((c = *s) != 0) {
		if (Q_IsColorString(s)) {
			s++;
		}
		else if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
			*d++ = c;
		}
		s++;
	}
	*d = '\0';
}

/*
====================
LAN_CompareServers
====================
*/
int LAN_CompareServers( int source, int sortKey, int sortDir, int s1, int s2 ) {
	int res;
	serverInfo_t *server1, *server2;

	server1 = LAN_GetServerPtr(source, s1);
	server2 = LAN_GetServerPtr(source, s2);
	if (!server1 || !server2) {
		return 0;
	}

	// recents always keep their order, newest first
	if (source == AS_RECENTS) {
		return s1 < s2 ? -1 : (s1 > s2 ? 1 : 0);
	}

	char clean[2][MAX_HOSTNAMELENGTH];
	memset(&clean, 0, sizeof(clean));

	res = 0;
	switch( sortKey ) {
		case SORT_HOST:
			if ( server1->hostName[0] ) {
				Q_strncpyz( clean[0], server1->hostName, sizeof( clean[0] ) );
				CleanLanString( clean[0] );
			}
			if ( server2->hostName[0] ) {
				Q_strncpyz( clean[1], server2->hostName, sizeof( clean[1] ) );
				CleanLanString( clean[1] );
			}
			res = Q_stricmp( clean[0], clean[1] );
			break;

		case SORT_MAP:
			if ( server1->mapName[0] ) {
				Q_strncpyz( clean[0], server1->mapName, sizeof( clean[0] ) );
				CleanLanString( clean[0] );
			}
			if ( server2->mapName[0] ) {
				Q_strncpyz( clean[1], server2->mapName, sizeof( clean[1] ) );
				CleanLanString( clean[1] );
			}
			res = Q_stricmp( clean[0], clean[1] );
			break;
		case SORT_CLIENTS:
			if (server1->clients < server2->clients) {
				res = -1;
			}
			else if (server1->clients > server2->clients) {
				res = 1;
			}
			else {
				res = 0;
			}
			break;
		case SORT_GAME:
			if (server1->gameType < server2->gameType) {
				res = -1;
			}
			else if (server1->gameType > server2->gameType) {
				res = 1;
			}
			else {
				res = 0;
			}
			break;
		case SORT_PING:
			if (server1->ping < server2->ping) {
				res = -1;
			}
			else if (server1->ping > server2->ping) {
				res = 1;
			}
			else {
				res = 0;
			}
			break;
	}

	if (sortDir) {
		if (res < 0)
			return 1;
		if (res > 0)
			return -1;
		return 0;
	}
	return res;
}

/*
====================
LAN_GetPingQueueCount
====================
*/
int LAN_GetPingQueueCount( void ) {
	return (CL_GetPingQueueCount());
}

/*
====================
LAN_ClearPing
====================
*/
void LAN_ClearPing( int n ) {
	CL_ClearPing( n );
}

/*
====================
LAN_GetPing
====================
*/
void LAN_GetPing( int n, char *buf, int buflen, int *pingtime ) {
	CL_GetPing( n, buf, buflen, pingtime );
}

/*
====================
LAN_GetPingInfo
====================
*/
void LAN_GetPingInfo( int n, char *buf, int buflen ) {
	CL_GetPingInfo( n, buf, buflen );
}

/*
====================
LAN_MarkServerVisible
====================
*/
void LAN_MarkServerVisible(int source, int n, qboolean visible ) {
	if (n == -1) {
		int count = MAX_OTHER_SERVERS;
		serverInfo_t *server = NULL;
		switch (source) {
			case AS_LOCAL :
				server = &cls.localServers[0];
				break;
			case AS_MPLAYER:
			case AS_GLOBAL :
				server = &cls.globalServers[0];
				count = MAX_GLOBAL_SERVERS;
				break;
			case AS_FAVORITES :
				server = &cls.favoriteServers[0];
				break;
			case AS_RECENTS :
				server = &cls.recentServers[0];
				count = MAX_RECENT_SERVERS;
				break;
		}
		if (server) {
			for (n = 0; n < count; n++) {
				server[n].visible = visible;
			}
		}

	} else {
		switch (source) {
			case AS_LOCAL :
				if (n >= 0 && n < MAX_OTHER_SERVERS) {
					cls.localServers[n].visible = visible;
				}
				break;
			case AS_MPLAYER:
			case AS_GLOBAL :
				if (n >= 0 && n < MAX_GLOBAL_SERVERS) {
					cls.globalServers[n].visible = visible;
				}
				break;
			case AS_FAVORITES :
				if (n >= 0 && n < MAX_OTHER_SERVERS) {
					cls.favoriteServers[n].visible = visible;
				}
				break;
			case AS_RECENTS :
				if (n >= 0 && n < MAX_RECENT_SERVERS) {
					cls.recentServers[n].visible = visible;
				}
				break;
		}
	}
}


/*
=======================
LAN_ServerIsVisible
=======================
*/
int LAN_ServerIsVisible(int source, int n ) {
	switch (source) {
		case AS_LOCAL :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return cls.localServers[n].visible;
			}
			break;
		case AS_MPLAYER:
		case AS_GLOBAL :
			if (n >= 0 && n < MAX_GLOBAL_SERVERS) {
				return cls.globalServers[n].visible;
			}
			break;
		case AS_FAVORITES :
			if (n >= 0 && n < MAX_OTHER_SERVERS) {
				return cls.favoriteServers[n].visible;
			}
			break;
		case AS_RECENTS :
			if (n >= 0 && n < MAX_RECENT_SERVERS) {
				return cls.recentServers[n].visible;
			}
			break;
	}
	return qfalse;
}

/*
=======================
LAN_UpdateVisiblePings
=======================
*/
qboolean LAN_UpdateVisiblePings(int source ) {
	return CL_UpdateVisiblePings_f(source);
}

/*
====================
LAN_GetServerStatus
====================
*/
int LAN_GetServerStatus( const char *serverAddress, char *serverStatus, int maxLen ) {
	return CL_ServerStatus( serverAddress, serverStatus, maxLen );
}
