// mouse selection in the console: drag to select, release copies to the clipboard

#include "client.h"

extern console_t con;
extern vec4_t console_color;

#define CONSEL_TOAST_MS			2500
#define CONSEL_TOAST_FADE_MS	500
#define CONSEL_FX_MS			1300
#define CONSEL_LABEL_MS			1050
#define CONSEL_FOCUS_GUARD_MS	150
#define CONSEL_DOUBLECLICK_MS	400

/*
A selection on one row covers characters lo.col..hi.col (exclusive); one spanning several rows covers those
rows whole. Rows continued by a line wrap are joined into one line when copied.
*/
typedef struct {
	int			lo, hi;			// absolute console rows
	int			loCol, hiCol;	// only for partial
	qboolean	partial;
} conselRange_t;

typedef struct {
	char	*buf;		// NULL = only count
	size_t	size, len;
	int		chars, lines;
} conselOut_t;

static struct {
	qboolean	active;
	int			anchor, head;		// absolute console rows
	int			anchorCol, headCol;	// caret columns, 0..linewidth
	qboolean	lineMode;			// started by a double-click: whole messages
	int			pressX;

	conLayout_t	layout;				// as last drawn
	int			layoutFrame;

	float		vx, vy;				// virtual cursor (relative mouse mode), console pixels
	qboolean	vMoved;
	qboolean	wasOpen;
	float		scrollAccum;

	int			focusGainMs;
	qboolean	ibeam;

	int			clickMs, clickRow;	// last plain click, for double-click

	conselRange_t	countKey;		// hint count cache
	int			countCurrent, countX;
	qboolean	countColor, countValid;
	conselOut_t	count;

	char		toast[128];
	qboolean	toastOk, toastColor;
	int			toastTime;
	conselRange_t	flash;
	qboolean	flashColor;
	conLayout_t	fxLayout;
} cs;

static int ConSel_MinRow( void ) {
	int r = con.current - con.totallines + 1;
	return r > 0 ? r : 0;
}

// rows drawn above the bottom one that are at least partly on screen
static int ConSel_MaxK( const conLayout_t *l ) {
	int k = ( l->bottomY + l->step - 1 ) / l->step;
	if ( k > l->rows - 1 )
		k = l->rows - 1;
	return k;
}

// k = rows above the bottom text row; negative = below it
static int ConSel_KAt( const conLayout_t *l, int y ) {
	return (int)floorf( (float)( l->bottomY + l->step - 1 - y ) / (float)l->step );
}

static qboolean ConSel_Cursor( int *x, int *y ) {
	if ( IN_GetAbsoluteCursor( x, y ) ) {
		cs.vx = (float)*x;
		cs.vy = (float)*y;
		return qtrue;
	}
	*x = (int)cs.vx;
	*y = (int)cs.vy;
	return qfalse;
}

static qboolean ConSel_LayoutFresh( void ) {
	return (qboolean)( cs.layoutFrame && cls.framecount - cs.layoutFrame <= 2 && cs.layout.step > 0 );
}

static const short *ConSel_Text( int row ) {
	return con.text + ( row % con.totallines ) * con.linewidth;
}

// row length without the trailing fill
static int ConSel_TextLen( int row ) {
	const short *t = ConSel_Text( row );
	int len = con.linewidth;
	while ( len > 0 && ( t[len - 1] & 0xff ) == ' ' )
		len--;
	return len;
}

// caret column under pixel x; text column c is drawn at con.xadjust + (c+1)*SMALLCHAR_WIDTH
static int ConSel_ColAt( int x ) {
	int c = (int)floorf( ( x - con.xadjust ) / SMALLCHAR_WIDTH - 0.5f );
	return c < 0 ? 0 : c > con.linewidth ? con.linewidth : c;
}

// row and caret under the cursor, clamped to the drawn rows
static void ConSel_HeadAt( int x, int y, int *row, int *col ) {
	const conLayout_t *l = &cs.layout;
	int k = ConSel_KAt( l, y ), maxK = ConSel_MaxK( l );
	*col = ConSel_ColAt( x );
	if ( k > maxK ) {
		k = maxK;
		*col = 0;
	}
	if ( k < 0 ) {
		k = 0;
		*col = con.linewidth;
	}
	*row = l->bottomRow - k;
	if ( *row < ConSel_MinRow() ) {
		*row = ConSel_MinRow();
		*col = 0;
	}
	if ( re->Language_IsAsian() )	// drawn as font strings: no column mapping, whole row once dragged sideways
		*col = abs( x - cs.pressX ) >= SMALLCHAR_WIDTH ? con.linewidth : 0;
}

static int ConSel_MessageStart( int row ) {
	while ( row > ConSel_MinRow() && Con_RowWrap( row ) )
		row--;
	return row;
}

static int ConSel_MessageEnd( int row ) {
	while ( row < con.current && Con_RowWrap( row + 1 ) )
		row++;
	return row;
}

static qboolean ConSel_GetRange( conselRange_t *r ) {
	int a = cs.anchor, h = cs.head;
	r->lo = a < h ? a : h;
	r->hi = a < h ? h : a;
	r->partial = (qboolean)( a == h && !cs.lineMode );
	r->loCol = r->hiCol = 0;
	if ( cs.lineMode ) {
		r->lo = ConSel_MessageStart( r->lo );
		r->hi = ConSel_MessageEnd( r->hi );
	}
	if ( r->lo < ConSel_MinRow() )
		r->lo = ConSel_MinRow();
	if ( r->hi < r->lo )
		return qfalse;
	if ( r->partial ) {
		int len = ConSel_TextLen( r->lo );
		r->loCol = cs.anchorCol < cs.headCol ? cs.anchorCol : cs.headCol;
		r->hiCol = cs.anchorCol < cs.headCol ? cs.headCol : cs.anchorCol;
		if ( r->hiCol > len )
			r->hiCol = len;
		if ( r->loCol >= r->hiCol )
			return qfalse;
	}
	return qtrue;
}

qboolean ConSel_Active( void ) {
	return cs.active;
}

void ConSel_Cancel( void ) {
	cs.active = qfalse;
	cs.scrollAccum = 0;
	cs.countValid = qfalse;
}

void ConSel_FocusChanged( qboolean focused ) {
	if ( focused )
		cs.focusGainMs = Sys_Milliseconds();
	else
		ConSel_Cancel();
}

void ConSel_MouseDelta( int dx, int dy ) {
	cs.vx = Com_Clamp( 0.0f, (float)( CL_RealVidWidth() - 1 ), cs.vx + dx );
	cs.vy = Com_Clamp( 0.0f, (float)( CL_RealVidHeight() - 1 ), cs.vy + dy );
	cs.vMoved = qtrue;
}

static qboolean ConSel_WithColor( void ) {
	return (qboolean)( Key_IsDown( A_SHIFT ) || Key_IsDown( A_SHIFT2 ) );
}

/*
cp1252 bytes 0x80-0x9f; 0 = undefined, copied as '?'. Console bytes are an ambiguous mix of codepages
(see ConvertUTF32ToExpectedCharset); cp1252 matches the console font.
*/
static const unsigned short cp1252[32] = {
	0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
	0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178,
};

static void ConSel_Put( conselOut_t *o, char c ) {
	if ( o->buf && o->len + 1 < o->size )
		o->buf[o->len] = c;
	o->len++;
}

static void ConSel_PutChar( conselOut_t *o, int c ) {
	uint32_t u = (uint32_t)c;
	if ( c >= 0x80 && c < 0xA0 )
		u = cp1252[c - 0x80] ? cp1252[c - 0x80] : '?';
	if ( u < 0x80 ) {
		ConSel_Put( o, (char)u );
	} else if ( u < 0x800 ) {
		ConSel_Put( o, (char)( 0xC0 | ( u >> 6 ) ) );
		ConSel_Put( o, (char)( 0x80 | ( u & 0x3F ) ) );
	} else {
		ConSel_Put( o, (char)( 0xE0 | ( u >> 12 ) ) );
		ConSel_Put( o, (char)( 0x80 | ( ( u >> 6 ) & 0x3F ) ) );
		ConSel_Put( o, (char)( 0x80 | ( u & 0x3F ) ) );
	}
	o->chars++;
}

static void ConSel_Build( conselOut_t *o, const conselRange_t *rg, qboolean withColor ) {
	int cur = ColorIndex( COLOR_WHITE );
	o->lines = 1;
	for ( int r = rg->lo; r <= rg->hi; r++ ) {
		const short *t = ConSel_Text( r );
		int len = ConSel_TextLen( r );
		int c0 = rg->partial ? rg->loCol : 0;
		int c1 = rg->partial ? rg->hiCol : len;

		for ( int x = c0; x < c1; x++ ) {
			int c = t[x] & 0xff;
			int col = ( t[x] >> 8 ) & Q_COLOR_BITS;
			if ( c < ' ' || c == 0x7f )
				continue;
			if ( withColor && c != ' ' && col != cur && col <= 9 ) {
				ConSel_Put( o, Q_COLOR_ESCAPE );
				ConSel_Put( o, (char)( '0' + col ) );
				cur = col;
			}
			ConSel_PutChar( o, c );
		}
		if ( r == rg->hi )
			break;
		int wrap = Con_RowWrap( r + 1 );
		if ( wrap ) {
			if ( wrap == 2 && len > 0 )	// the space the wrap replaced, trimmed with the fill
				ConSel_PutChar( o, ' ' );
		} else {
			ConSel_Put( o, '\n' );
			o->lines++;
			cur = ColorIndex( COLOR_WHITE );
		}
	}
}

// qfalse if there is nothing to copy (only blank rows)
static qboolean ConSel_Copy( const conselRange_t *rg, qboolean withColor ) {
	conselOut_t o = { NULL, 0, 0, 0, 0 };
	ConSel_Build( &o, rg, withColor );
	if ( !o.chars )
		return qfalse;
	o.size = o.len + 1;
	o.buf = (char *)Z_Malloc( (int)o.size, TAG_CLIPBOARD, qfalse );
	o.len = o.chars = 0;
	ConSel_Build( &o, rg, withColor );
	o.buf[o.len < o.size ? o.len : o.size - 1] = '\0';

	cs.toastOk = Sys_SetClipboardData( o.buf );
	Z_Free( o.buf );

	cs.toastColor = withColor;
	if ( !cs.toastOk )
		Q_strncpyz( cs.toast, "Copy failed", sizeof( cs.toast ) );
	else if ( rg->partial )
		Com_sprintf( cs.toast, sizeof( cs.toast ), "%d character%s copied to clipboard%s", o.chars, o.chars == 1 ? "" : "s", withColor ? " with color" : "" );
	else
		Com_sprintf( cs.toast, sizeof( cs.toast ), "%d line%s copied to clipboard%s", o.lines, o.lines == 1 ? "" : "s", withColor ? " with color" : "" );
	cs.toastTime = cls.realtime;
	cs.flash = *rg;
	cs.flashColor = withColor;
	return qtrue;
}

qboolean ConSel_KeyDown( int key ) {
	if ( key != A_MOUSE1 )
		return qfalse;
	if ( cs.active )
		return qtrue;
	if ( !ConSel_LayoutFresh() )
		return qfalse;

	// the click that focused the window is not meant for the console
	if ( ( com_unfocused && com_unfocused->integer ) || Sys_Milliseconds() - cs.focusGainMs < CONSEL_FOCUS_GUARD_MS )
		return qtrue;

	// in relative mode the drawn cursor only appears once moved; don't select where nothing is shown
	int x, y;
	if ( !ConSel_Cursor( &x, &y ) && !cs.vMoved )
		return qfalse;
	const conLayout_t *l = &cs.layout;
	int k = ConSel_KAt( l, y );
	if ( k < 0 || k > ConSel_MaxK( l ) )
		return qfalse;
	int r = l->bottomRow - k;
	if ( r < ConSel_MinRow() )
		return qfalse;

	cs.active = qtrue;
	cs.anchor = cs.head = r;
	cs.pressX = x;
	cs.anchorCol = cs.headCol = re->Language_IsAsian() ? 0 : ConSel_ColAt( x );
	cs.lineMode = (qboolean)( cs.clickMs && Sys_Milliseconds() - cs.clickMs < CONSEL_DOUBLECLICK_MS && cs.clickRow == r );
	cs.clickMs = 0;
	cs.scrollAccum = 0;
	cs.toastTime = 0;
	return qtrue;
}

void ConSel_KeyUp( int key ) {
	if ( key != A_MOUSE1 || !cs.active )
		return;
	if ( ConSel_LayoutFresh() ) {
		int x, y;
		conselRange_t rg;
		ConSel_Cursor( &x, &y );
		ConSel_HeadAt( x, y, &cs.head, &cs.headCol );
		if ( !( ConSel_GetRange( &rg ) && ConSel_Copy( &rg, ConSel_WithColor() ) ) && !cs.lineMode && cs.head == cs.anchor ) {
			cs.clickMs = Sys_Milliseconds();
			cs.clickRow = cs.anchor;
		}
	}
	ConSel_Cancel();
}

void ConSel_Frame( void ) {
	qboolean open = (qboolean)( ( Key_GetCatcher() & KEYCATCH_CONSOLE ) != 0 );
	if ( open && !cs.wasOpen ) {
		cs.vx = CL_RealVidWidth() * 0.5f;
		cs.vy = CL_RealVidHeight() * 0.25f;
		cs.vMoved = qfalse;
	}
	cs.wasOpen = open;

	if ( !ConSel_LayoutFresh() ) {
		ConSel_Cancel();
		if ( cs.ibeam ) {
			cs.ibeam = qfalse;
			IN_SetTextCursor( qfalse );
		}
	}
}

// rows per second for a cursor dist pixels into (or past) an edge band one row high
static float ConSel_ScrollRate( float dist, float step ) {
	float t = dist / step;
	float rate = t <= 1.0f ? 8.0f + 22.0f * t : 30.0f + 60.0f * ( t - 1.0f );
	return rate > 150.0f ? 150.0f : rate;
}

void ConSel_Update( int lines, const conLayout_t *l ) {
	cs.layout = *l;
	cs.layoutFrame = cls.framecount;

	int x, y;
	ConSel_Cursor( &x, &y );

	if ( !cs.active ) {
		int k = ConSel_KAt( l, y );
		qboolean overText = (qboolean)( y < lines && k >= 0 && k <= ConSel_MaxK( l ) && l->bottomRow - k >= ConSel_MinRow() );
		if ( overText != cs.ibeam ) {
			cs.ibeam = overText;
			IN_SetTextCursor( overText );
		}
		return;
	}

	// auto-scroll past the top text row or below the bottom one
	float rate = 0;
	int dir = 0;
	if ( y < l->step ) {
		rate = ConSel_ScrollRate( (float)( l->step - y ), (float)l->step );
		dir = -1;
	} else if ( y >= l->bottomY + l->step && con.display < con.current ) {
		rate = ConSel_ScrollRate( (float)( y - ( l->bottomY + l->step ) + 1 ), (float)l->step );
		dir = 1;
	}
	if ( dir ) {
		int top = l->bottomRow - ConSel_MaxK( l ), display = con.display;
		cs.scrollAccum += rate * cls.realFrametime * 0.001f;
		while ( cs.scrollAccum >= 1.0f ) {
			cs.scrollAccum -= 1.0f;
			if ( dir < 0 ) {
				if ( top - 1 < ConSel_MinRow() )
					break;
				top--;
				con.display--;
			} else {
				if ( con.display >= con.current )
					break;
				con.display++;
			}
		}
		if ( con.display != display )
			Con_GetLayout( lines, &cs.layout );	// head must come from the layout about to be drawn
	} else {
		cs.scrollAccum = 0;
	}

	ConSel_HeadAt( x, y, &cs.head, &cs.headCol );
}

static void ConSel_FillRect( float x, float y, float w, float h, const vec4_t color ) {
	re->SetColor( color );
	re->DrawStretchPic( x * con.xadjust, y * con.yadjust, w * con.xadjust, h * con.yadjust, 0, 0, 0, 0, cls.whiteShader );
}

static void ConSel_DrawRange( const conLayout_t *l, const conselRange_t *rg, const vec4_t color ) {
	int maxK = ConSel_MaxK( l );
	float w = (float)CL_RealVidWidth() - SMALLCHAR_WIDTH;
	for ( int r = rg->lo; r <= rg->hi; r++ ) {
		int k = l->bottomRow - r;
		if ( k < 0 || k > maxK || r < ConSel_MinRow() )
			continue;
		float y = (float)( l->bottomY - k * l->step );
		if ( rg->partial && !re->Language_IsAsian() ) {
			float x0 = con.xadjust + ( rg->loCol + 1 ) * SMALLCHAR_WIDTH;
			ConSel_FillRect( x0, y, (float)( ( rg->hiCol - rg->loCol ) * SMALLCHAR_WIDTH ), (float)l->step, color );
		} else {
			ConSel_FillRect( SMALLCHAR_WIDTH * 0.5f, y, w, (float)l->step, color );
		}
	}
}

static const vec4_t conselBlue = { 0.35f, 0.55f, 1.0f, 0.30f };
static const vec4_t conselGold = { 0.85f, 0.55f, 0.1f, 0.30f };

// screen rect of the visible part of a range; *bottom = its lowest visible row
static qboolean ConSel_RangeRect( const conLayout_t *l, const conselRange_t *rg, float *x0, float *y0, float *x1, float *y1, int *bottom ) {
	int maxK = ConSel_MaxK( l );
	qboolean any = qfalse;
	for ( int r = rg->lo; r <= rg->hi; r++ ) {
		int k = l->bottomRow - r;
		if ( k < 0 || k > maxK || r < ConSel_MinRow() )
			continue;
		float y = (float)( l->bottomY - k * l->step );
		if ( !any )
			*y0 = y;
		*y1 = y + l->step;
		*bottom = r;
		any = qtrue;
	}
	if ( rg->partial && !re->Language_IsAsian() ) {
		*x0 = con.xadjust + ( rg->loCol + 1 ) * SMALLCHAR_WIDTH;
		*x1 = *x0 + ( rg->hiCol - rg->loCol ) * SMALLCHAR_WIDTH;
	} else {
		*x0 = SMALLCHAR_WIDTH * 0.5f;
		*x1 = (float)CL_RealVidWidth() - SMALLCHAR_WIDTH * 0.5f;
	}
	return any;
}

// the selection color, brighter
static void ConSel_FxRgb( vec4_t c ) {
	if ( cs.flashColor )
		VectorSet( c, 1.0f, 0.7f, 0.15f );
	else
		VectorSet( c, 0.45f, 0.65f, 1.0f );
}

static qboolean ConSel_FxLiveFor( float *t, int end ) {
	*t = (float)( cls.realtime - cs.toastTime );
	return (qboolean)( !cs.active && cs.toastTime && cs.toastOk && *t < end );
}

// the copied text lights up and fades while a shine sweeps across it
static void ConSel_DrawFx( const conLayout_t *l ) {
	int bottom;
	float t, x0, y0, x1, y1;
	if ( !ConSel_FxLiveFor( &t, CONSEL_FX_MS ) || !ConSel_RangeRect( l, &cs.flash, &x0, &y0, &x1, &y1, &bottom ) )
		return;
	vec4_t c;
	ConSel_FxRgb( c );
	c[3] = t < 300 ? 0.8f : 0.8f * ( 1.0f - ( t - 300 ) / 1000.0f );
	ConSel_DrawRange( l, &cs.flash, c );
	if ( t < 500 ) {
		float f = t / 500.0f, sw = 10.0f * SMALLCHAR_WIDTH;
		f = f * f * ( 3 - 2 * f );
		float cx = x0 - sw + ( x1 - x0 + 2 * sw ) * f;
		const int slices = 8;
		for ( int i = 0; i < slices; i++ ) {
			float s0 = cx - sw * 0.5f + sw * i / slices, s1 = s0 + sw / slices;
			if ( s0 < x0 ) s0 = x0;
			if ( s1 > x1 ) s1 = x1;
			if ( s1 <= s0 )
				continue;
			float tri = 1.0f - fabsf( ( i + 0.5f ) / slices * 2.0f - 1.0f );
			vec4_t w = { 1.0f, 1.0f, 1.0f, 0.75f * tri };
			ConSel_FillRect( s0, y0, s1 - s0, y1 - y0, w );
		}
	}
}

static float ConSel_Clamp01( float f ) {
	return f < 0 ? 0 : f > 1 ? 1 : f;
}

static float ConSel_EaseOutCubic( float f ) {
	f = 1 - f;
	return 1 - f * f * f;
}

static float ConSel_EaseOutBack( float f ) {
	const float c1 = 1.70158f, c3 = c1 + 1;
	f -= 1;
	return 1 + c3 * f * f * f + c1 * f * f;
}

static void ConSel_Rect( float x, float y, float w, float h, float r, float g, float b, float a ) {
	vec4_t c = { r, g, b, a };
	ConSel_FillRect( x, y, w, h, c );
}

/*
"Copied!" popup over the text: pops out of the selection's end with a slight overshoot, rises and fades.
Everything is placed in floats from the frame time, so it moves without pixel snapping.
*/
static void ConSel_DrawFxLabel( void ) {
	int bottom;
	float t, x0, y0, x1, y1;
	const conLayout_t *l = &cs.fxLayout;
	if ( l->step <= 0 || !ConSel_FxLiveFor( &t, CONSEL_LABEL_MS ) || !ConSel_RangeRect( l, &cs.flash, &x0, &y0, &x1, &y1, &bottom ) )
		return;

	const char *s = cs.flashColor ? "Copied with color!" : "Copied!";
	int len = strlen( s );
	vec4_t c;
	ConSel_FxRgb( c );

	float appear = ConSel_EaseOutBack( ConSel_Clamp01( t / 260.0f ) );
	float scale = 0.5f + 0.5f * appear;
	float alpha = 0.8f * ConSel_EaseOutCubic( ConSel_Clamp01( t / 160.0f ) );
	float out = ConSel_Clamp01( ( t - 700.0f ) / 350.0f );
	alpha *= 1 - out * out;
	float rise = 0.55f * l->step * ConSel_EaseOutCubic( ConSel_Clamp01( t / 500.0f ) ) + 0.35f * l->step * out * out;

	float cw = (float)SMALLCHAR_WIDTH, ch = (float)SMALLCHAR_HEIGHT;
	float padX = cw * 0.8f, padY = ch * 0.3f;
	float bw = len * cw + 2 * padX, bh = ch + 2 * padY;
	int col = cs.flash.partial ? cs.flash.hiCol : ConSel_TextLen( bottom );
	float ax = con.xadjust + ( col + 1 ) * cw + cw * 1.25f;	// left edge, unscaled
	if ( ax + bw > CL_RealVidWidth() - cw * 0.5f )
		ax = CL_RealVidWidth() - cw * 0.5f - bw;
	float ay = y1 - l->step * 0.5f - rise;					// vertical center
	// scaled about the left middle, so it grows out of the selection
	float bx = ax, by = ay - bh * scale * 0.5f, sw = bw * scale, sh = bh * scale;

	float glow = 0.5f + 0.5f * ( 1 - ConSel_Clamp01( t / 600.0f ) );
	for ( int i = 3; i >= 1; i-- ) {
		float g = i * 2.0f * scale;
		ConSel_Rect( bx - g, by - g, sw + 2 * g, sh + 2 * g, c[0], c[1], c[2], alpha * glow * 0.09f * ( 4 - i ) );
	}
	ConSel_Rect( bx + 2 * scale, by + 3 * scale, sw, sh, 0, 0, 0, alpha * 0.55f );	// shadow
	ConSel_Rect( bx, by, sw, sh, c[0] * 0.16f, c[1] * 0.16f, c[2] * 0.16f, alpha * 0.85f );
	ConSel_Rect( bx, by, sw, sh * 0.45f, c[0], c[1], c[2], alpha * 0.16f );			// sheen on the top half
	vec4_t edge = { c[0], c[1], c[2], alpha };
	float b = 1.5f * scale;
	ConSel_FillRect( bx, by, sw, b, edge );
	ConSel_FillRect( bx, by + sh - b, sw, b, edge );
	ConSel_FillRect( bx, by + b, b, sh - 2 * b, edge );
	ConSel_FillRect( bx + sw - b, by + b, b, sh - 2 * b, edge );

	float tx = bx + padX * scale, ty = by + padY * scale, gw = cw * scale, gh = ch * scale;
	vec4_t shadow = { 0, 0, 0, alpha * 0.8f };
	re->SetColor( shadow );
	for ( int i = 0; i < len; i++ )
		SCR_DrawSmallCharF( tx + i * gw + scale, ty + scale, gw, gh, s[i] );
	vec4_t text = { 0.55f + 0.45f * c[0], 0.55f + 0.45f * c[1], 0.55f + 0.45f * c[2], alpha };
	re->SetColor( text );
	for ( int i = 0; i < len; i++ )
		SCR_DrawSmallCharF( tx + i * gw, ty, gw, gh, s[i] );
	re->SetColor( NULL );
}

void ConSel_DrawHighlight( const conLayout_t *l ) {
	conselRange_t rg;
	cs.fxLayout = *l;
	if ( cs.active ) {
		if ( ConSel_GetRange( &rg ) )
			ConSel_DrawRange( l, &rg, ConSel_WithColor() ? conselGold : conselBlue );
	} else {
		ConSel_DrawFx( l );
	}
	re->SetColor( NULL );
}

// what releasing now would copy; NULL for nothing
static const conselOut_t *ConSel_Count( conselRange_t *rg, qboolean withColor ) {
	if ( !ConSel_GetRange( rg ) )
		return NULL;
	if ( !cs.countValid || memcmp( rg, &cs.countKey, sizeof( *rg ) ) || cs.countColor != withColor
		|| cs.countCurrent != con.current || cs.countX != con.x ) {
		memset( &cs.count, 0, sizeof( cs.count ) );
		ConSel_Build( &cs.count, rg, withColor );
		cs.countKey = *rg;
		cs.countColor = withColor;
		cs.countCurrent = con.current;
		cs.countX = con.x;
		cs.countValid = qtrue;
	}
	return cs.count.chars ? &cs.count : NULL;
}

static void ConSel_DrawRight( const char *s, int y, const vec4_t color ) {
	int len = strlen( s );
	re->SetColor( color );
	for ( int x = 0; x < len; x++ )
		SCR_DrawSmallChar( CL_RealVidWidth() - ( len - x + 1 ) * SMALLCHAR_WIDTH, y, s[x] );
}

qboolean ConSel_DrawCorner( int lines, const char *version, const char *rendererLine ) {
	char l1[128], l2[128];
	float alpha = 1.0f;
	qboolean toast = qfalse;
	vec4_t c1 = { 1.0f, 1.0f, 1.0f, 1.0f }, c2 = { 0.75f, 0.75f, 0.75f, 1.0f };
	int maxChars = CL_RealVidWidth() / SMALLCHAR_WIDTH - 2;

	if ( cs.active ) {
		qboolean withColor = ConSel_WithColor();
		conselRange_t rg;
		const conselOut_t *o = ConSel_Count( &rg, withColor );
		const char *col = withColor ? " with color" : "";
		if ( !o ) {
			Q_strncpyz( l1, "Drag to select text", sizeof( l1 ) );
		} else if ( rg.partial ) {
			Com_sprintf( l1, sizeof( l1 ), "Release mouse1 to copy %d character%s%s", o->chars, o->chars == 1 ? "" : "s", col );
		} else {
			Com_sprintf( l1, sizeof( l1 ), "Release mouse1 to copy %d line%s%s", o->lines, o->lines == 1 ? "" : "s", col );
		}
		Q_strncpyz( l2, withColor ? "Release Shift to copy without color" : "Hold Shift to copy with color", sizeof( l2 ) );
		if ( (int)strlen( l1 ) > maxChars || (int)strlen( l2 ) > maxChars ) {
			if ( o )
				Com_sprintf( l1, sizeof( l1 ), "Release: copy %d%s", rg.partial ? o->chars : o->lines, withColor ? " +color" : "" );
			else
				Q_strncpyz( l1, "Drag to select", sizeof( l1 ) );
			Com_sprintf( l2, sizeof( l2 ), "Shift: color %s", withColor ? "on" : "off" );
		}
		if ( withColor )
			VectorSet( c1, 1.0f, 0.82f, 0.3f );
	} else if ( cs.toastTime && cls.realtime - cs.toastTime < CONSEL_TOAST_MS ) {
		int left = CONSEL_TOAST_MS - ( cls.realtime - cs.toastTime );
		if ( left < CONSEL_TOAST_FADE_MS )
			alpha = (float)left / CONSEL_TOAST_FADE_MS;
		Q_strncpyz( l1, cs.toast, sizeof( l1 ) );
		if ( (int)strlen( l1 ) > maxChars && cs.toastOk )
			Q_strncpyz( l1, "Copied", sizeof( l1 ) );
		Q_strncpyz( l2, rendererLine, sizeof( l2 ) );
		toast = qtrue;
		if ( !cs.toastOk )
			VectorSet( c1, 1.0f, 0.4f, 0.4f );
		else if ( cs.toastColor )
			VectorSet( c1, 1.0f, 0.82f, 0.3f );
		else
			VectorSet( c1, 0.55f, 1.0f, 0.55f );
		VectorCopy( console_color, c2 );
	} else {
		return qfalse;
	}

	int y1 = ( lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 2 ) ) - SMALLCHAR_HEIGHT;
	int y2 = lines - ( SMALLCHAR_HEIGHT + SMALLCHAR_HEIGHT / 2 );
	// a toast boxes and fades only its own line; the renderer line under it is drawn as without one
	int len = toast || strlen( l1 ) > strlen( l2 ) ? strlen( l1 ) : strlen( l2 );
	float x = (float)( CL_RealVidWidth() - ( len + 1 ) * SMALLCHAR_WIDTH - SMALLCHAR_WIDTH / 2 );
	int boxBottom = toast ? y1 + SMALLCHAR_HEIGHT + 1 : y2 + SMALLCHAR_HEIGHT + 2;
	vec4_t bg = { 0, 0, 0, 0.7f * alpha };
	ConSel_FillRect( x, (float)( y1 - 2 ), (float)CL_RealVidWidth() - x, (float)( boxBottom - ( y1 - 2 ) ), bg );
	c1[3] = alpha;
	c2[3] = toast ? 1.0f : alpha;
	if ( toast && alpha < 1.0f ) {
		vec4_t cv;
		VectorCopy( console_color, cv );
		cv[3] = 1.0f - alpha;
		ConSel_DrawRight( version, y1, cv );
	}
	ConSel_DrawRight( l1, y1, c1 );
	ConSel_DrawRight( l2, y2, c2 );
	re->SetColor( NULL );
	return qtrue;
}

void ConSel_DrawCursor( void ) {
	int x, y;
	ConSel_DrawFxLabel();
	if ( ConSel_Cursor( &x, &y ) || !cs.vMoved )
		return;
	float size = CL_RealVidHeight() / 12.0f;
	re->SetColor( NULL );
	re->DrawStretchPic( x * con.xadjust, y * con.yadjust, size * con.xadjust, size * con.yadjust, 0, 0, 1, 1,
		re->RegisterShaderNoMip( "cursor" ) );
}
