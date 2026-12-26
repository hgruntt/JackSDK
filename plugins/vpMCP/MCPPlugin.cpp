//=====================================================================================//
//
// Purpose: Embedded Streamable HTTP MCP Server plugin (vpMCP.dll) for BlackJack
//          Exposes live 2D/3D viewport capture, geometry/primitive builders,
//          texture/UV editing, entity/trigger/monster placement, raycasting, & undo.
//          Endpoint: http://127.0.0.1:27015/mcp
//
//=====================================================================================//

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale.h>
#include <map>
#include <mutex>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "PluginMeta.h"
#include "PluginWorld.h"
#include "PluginEntity.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace bjmcp
{

namespace
{

constexpr int kDefaultPort = 27015;
constexpr float kPi = 3.14159265358979323846f;

const bj_host_ext_t *g_hostExt = nullptr;
std::atomic<bool> g_running{ false };
std::atomic<int> g_port{ kDefaultPort };
SOCKET g_listenSock = INVALID_SOCKET;
std::thread g_serverThread;

static void LogMsg( const char *msg )
{
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnLogMessage && msg )
		g_hostExt->ui->pfnLogMessage( msg );
}

//-------------------------------------------------------------------------------------
// Minimal self-contained JSON value parser & serializer (zero external dependencies)
//-------------------------------------------------------------------------------------
struct JVal
{
	enum Type { JNULL, JBOOL, JNUM, JSTR, JARR, JOBJ };
	Type type = JNULL;
	bool bval = false;
	double nval = 0.0;
	std::string sval;
	std::vector<JVal> arr;
	std::map<std::string, JVal> obj;

	const JVal *get( const char *k ) const
	{
		if ( type != JOBJ ) return nullptr;
		auto it = obj.find( k );
		return ( it == obj.end() ) ? nullptr : &it->second;
	}
	std::string asStr( const std::string &def = "" ) const
	{
		return ( type == JSTR ) ? sval : def;
	}
	double asNum( double def = 0.0 ) const
	{
		return ( type == JNUM ) ? nval : def;
	}
	int asInt( int def = 0 ) const
	{
		return ( type == JNUM ) ? static_cast<int>( std::llround( nval ) ) : def;
	}
	bool asBool( bool def = false ) const
	{
		return ( type == JBOOL ) ? bval : def;
	}
};

static std::string JsonEscape( const std::string &s )
{
	std::string o = "\"";
	for ( unsigned char c : s )
	{
		switch ( c )
		{
		case '"':  o += "\\\""; break;
		case '\\': o += "\\\\"; break;
		case '\b': o += "\\b"; break;
		case '\f': o += "\\f"; break;
		case '\n': o += "\\n"; break;
		case '\r': o += "\\r"; break;
		case '\t': o += "\\t"; break;
		default:
			if ( c < 0x20 )
			{
				char buf[8];
				snprintf( buf, sizeof( buf ), "\\u%04x", c );
				o += buf;
			}
			else
			{
				o.push_back( static_cast<char>( c ) );
			}
		}
	}
	o.push_back( '"' );
	return o;
}

static void SkipWs( const std::string &s, size_t &p )
{
	while ( p < s.size() && ( s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n' ) ) ++p;
}

static bool ParseJsonString( const std::string &s, size_t &p, std::string &out )
{
	if ( p >= s.size() || s[p] != '"' ) return false;
	++p;
	out.clear();
	while ( p < s.size() )
	{
		char c = s[p++];
		if ( c == '"' ) return true;
		if ( c == '\\' )
		{
			if ( p >= s.size() ) return false;
			char e = s[p++];
			switch ( e )
			{
			case '"': out.push_back( '"' ); break;
			case '\\': out.push_back( '\\' ); break;
			case '/': out.push_back( '/' ); break;
			case 'b': out.push_back( '\b' ); break;
			case 'f': out.push_back( '\f' ); break;
			case 'n': out.push_back( '\n' ); break;
			case 'r': out.push_back( '\r' ); break;
			case 't': out.push_back( '\t' ); break;
			case 'u':
				if ( p + 4 <= s.size() )
				{
					unsigned int cp = 0;
					sscanf( s.substr( p, 4 ).c_str(), "%x", &cp );
					p += 4;
					if ( cp < 0x80 ) out.push_back( static_cast<char>( cp ) );
					else if ( cp < 0x800 )
					{
						out.push_back( static_cast<char>( 0xC0 | ( cp >> 6 ) ) );
						out.push_back( static_cast<char>( 0x80 | ( cp & 0x3F ) ) );
					}
					else
					{
						out.push_back( static_cast<char>( 0xE0 | ( cp >> 12 ) ) );
						out.push_back( static_cast<char>( 0x80 | ( ( cp >> 6 ) & 0x3F ) ) );
						out.push_back( static_cast<char>( 0x80 | ( cp & 0x3F ) ) );
					}
				}
				break;
			default: out.push_back( e ); break;
			}
		}
		else
		{
			out.push_back( c );
		}
	}
	return false;
}

static bool ParseJsonValue( const std::string &s, size_t &p, JVal &out, int depth = 0 )
{
	if ( depth > 48 ) return false;
	SkipWs( s, p );
	if ( p >= s.size() ) return false;
	char c = s[p];
	if ( c == '"' )
	{
		out.type = JVal::JSTR;
		return ParseJsonString( s, p, out.sval );
	}
	if ( c == '{' )
	{
		++p;
		out.type = JVal::JOBJ;
		out.obj.clear();
		SkipWs( s, p );
		if ( p < s.size() && s[p] == '}' ) { ++p; return true; }
		while ( p < s.size() )
		{
			SkipWs( s, p );
			std::string k;
			if ( !ParseJsonString( s, p, k ) ) return false;
			SkipWs( s, p );
			if ( p >= s.size() || s[p] != ':' ) return false;
			++p;
			JVal v;
			if ( !ParseJsonValue( s, p, v, depth + 1 ) ) return false;
			out.obj[k] = std::move( v );
			SkipWs( s, p );
			if ( p < s.size() && s[p] == ',' ) { ++p; continue; }
			if ( p < s.size() && s[p] == '}' ) { ++p; return true; }
			return false;
		}
		return false;
	}
	if ( c == '[' )
	{
		++p;
		out.type = JVal::JARR;
		out.arr.clear();
		SkipWs( s, p );
		if ( p < s.size() && s[p] == ']' ) { ++p; return true; }
		while ( p < s.size() )
		{
			JVal v;
			if ( !ParseJsonValue( s, p, v, depth + 1 ) ) return false;
			out.arr.push_back( std::move( v ) );
			SkipWs( s, p );
			if ( p < s.size() && s[p] == ',' ) { ++p; continue; }
			if ( p < s.size() && s[p] == ']' ) { ++p; return true; }
			return false;
		}
		return false;
	}
	if ( s.compare( p, 4, "true" ) == 0 ) { p += 4; out.type = JVal::JBOOL; out.bval = true; return true; }
	if ( s.compare( p, 5, "false" ) == 0 ) { p += 5; out.type = JVal::JBOOL; out.bval = false; return true; }
	if ( s.compare( p, 4, "null" ) == 0 ) { p += 4; out.type = JVal::JNULL; return true; }
	if ( c == '-' || ( c >= '0' && c <= '9' ) )
	{
		char *endPtr = nullptr;
		double d = strtod( s.c_str() + p, &endPtr );
		if ( endPtr == s.c_str() + p ) return false;
		p = static_cast<size_t>( endPtr - s.c_str() );
		out.type = JVal::JNUM;
		out.nval = d;
		return true;
	}
	return false;
}

static std::string Base64Encode( const uint8_t *data, size_t len )
{
	static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve( ( ( len + 2 ) / 3 ) * 4 );
	for ( size_t i = 0; i < len; i += 3 )
	{
		uint32_t b0 = data[i];
		uint32_t b1 = ( i + 1 < len ) ? data[i + 1] : 0;
		uint32_t b2 = ( i + 2 < len ) ? data[i + 2] : 0;
		uint32_t t = ( b0 << 16 ) | ( b1 << 8 ) | b2;
		out.push_back( tbl[( t >> 18 ) & 0x3F] );
		out.push_back( tbl[( t >> 12 ) & 0x3F] );
		out.push_back( ( i + 1 < len ) ? tbl[( t >> 6 ) & 0x3F] : '=' );
		out.push_back( ( i + 2 < len ) ? tbl[t & 0x3F] : '=' );
	}
	return out;
}

//-------------------------------------------------------------------------------------
// UI-thread task queue (dispatched safely from WinSock worker thread -> Qt tick hook)
//-------------------------------------------------------------------------------------
struct PendingCall
{
	std::string toolName;
	JVal args;
	std::mutex mtx;
	std::condition_variable cv;
	bool done = false;
	bool isError = false;
	std::string contentArrayJson; // JSON array for MCP result.content
};

std::mutex g_queueMtx;
std::queue<PendingCall *> g_callQueue;

static bool ReadVec3( const JVal *v, float out[3] )
{
	if ( !v || v->type != JVal::JARR || v->arr.size() < 3 ) return false;
	out[0] = static_cast<float>( v->arr[0].asNum() );
	out[1] = static_cast<float>( v->arr[1].asNum() );
	out[2] = static_cast<float>( v->arr[2].asNum() );
	return true;
}

static std::string WrapTextResult( const std::string &txt )
{
	return "[{\"type\":\"text\",\"text\":" + JsonEscape( txt ) + "}]";
}

struct Vec3 { float x, y, z; };
static Vec3 vsub( Vec3 a, Vec3 b ) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static Vec3 vcross( Vec3 a, Vec3 b ) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static float vdot( Vec3 a, Vec3 b ) { return a.x * b.x + a.y * b.y + a.z * b.z; }

static void AppendOutwardPlane9( std::vector<float> &arr, Vec3 p0, Vec3 p1, Vec3 p2, Vec3 inside )
{
	Vec3 n = vcross( vsub( p0, p1 ), vsub( p2, p1 ) );
	if ( vdot( n, vsub( inside, p1 ) ) > 0.0f )
	{
		Vec3 tmp = p0; p0 = p2; p2 = tmp;
	}
	arr.push_back( p0.x ); arr.push_back( p0.y ); arr.push_back( p0.z );
	arr.push_back( p1.x ); arr.push_back( p1.y ); arr.push_back( p1.z );
	arr.push_back( p2.x ); arr.push_back( p2.y ); arr.push_back( p2.z );
}

static uint32_t CreateBoxBrush( const float mn[3], const float mx[3], const char *tex )
{
	if ( !g_hostExt || !g_hostExt->scene || !g_hostExt->scene->pfnAddBrushFromPlanes ) return 0;
	float x0 = std::min( mn[0], mx[0] ), x1 = std::max( mn[0], mx[0] );
	float y0 = std::min( mn[1], mx[1] ), y1 = std::max( mn[1], mx[1] );
	float z0 = std::min( mn[2], mx[2] ), z1 = std::max( mn[2], mx[2] );
	Vec3 c = { ( x0 + x1 ) * 0.5f, ( y0 + y1 ) * 0.5f, ( z0 + z1 ) * 0.5f };
	std::vector<float> pts;
	pts.reserve( 6 * 9 );
	AppendOutwardPlane9( pts, { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, c );
	AppendOutwardPlane9( pts, { x0, y0, z0 }, { x0, y1, z0 }, { x1, y1, z0 }, c );
	AppendOutwardPlane9( pts, { x0, y0, z1 }, { x0, y0, z0 }, { x1, y0, z0 }, c );
	AppendOutwardPlane9( pts, { x1, y0, z1 }, { x1, y0, z0 }, { x1, y1, z0 }, c );
	AppendOutwardPlane9( pts, { x1, y1, z1 }, { x1, y1, z0 }, { x0, y1, z0 }, c );
	AppendOutwardPlane9( pts, { x0, y1, z1 }, { x0, y1, z0 }, { x0, y0, z0 }, c );
	return g_hostExt->scene->pfnAddBrushFromPlanes( 6, pts.data(), tex );
}

static void ExecuteToolOnUiThread( PendingCall *call )
{
	const std::string &tool = call->toolName;
	const JVal &args = call->args;
	const bj_ext_viewport_t *vp = g_hostExt ? g_hostExt->viewport : nullptr;
	const bj_ext_scene_t *sc = g_hostExt ? g_hostExt->scene : nullptr;
	const bj_ext_ui_t *ui = g_hostExt ? g_hostExt->ui : nullptr;

	if ( !vp || !sc || !ui )
	{
		call->isError = true;
		call->contentArrayJson = WrapTextResult( "BlackJack BJextAPI v3 host interfaces not ready." );
		return;
	}

	// 1. capture_viewport
	if ( tool == "capture_viewport" )
	{
		if ( !vp->pfnCaptureViewportPng || !vp->pfnFreeCapturedImage )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "Host missing pfnCaptureViewportPng." );
			return;
		}
		std::string viewStr = "3d";
		if ( auto *v = args.get( "view" ) ) viewStr = v->asStr( "3d" );
		int maxW = 1024;
		if ( auto *mw = args.get( "maxWidth" ) ) maxW = std::max( 128, std::min( 2048, mw->asInt( 1024 ) ) );

		std::vector<std::pair<int, const char *>> targets;
		if ( viewStr == "all" )
		{
			targets = { { 0, "3d" }, { 1, "xy" }, { 2, "xz" }, { 3, "yz" } };
		}
		else if ( viewStr == "xy" ) targets = { { 1, "xy" } };
		else if ( viewStr == "xz" ) targets = { { 2, "xz" } };
		else if ( viewStr == "yz" ) targets = { { 3, "yz" } };
		else targets = { { 0, "3d" } };

		std::string out = "[";
		bool first = true;
		for ( const auto &t : targets )
		{
			uint8_t *bytes = nullptr;
			int len = 0;
			if ( vp->pfnCaptureViewportPng( t.first, maxW, &bytes, &len ) && bytes && len > 0 )
			{
				std::string b64 = Base64Encode( bytes, static_cast<size_t>( len ) );
				vp->pfnFreeCapturedImage( bytes );
				if ( !first ) out += ",";
				out += "{\"type\":\"text\",\"text\":" + JsonEscape( std::string( "Viewport: " ) + t.second ) + "}";
				out += ",{\"type\":\"image\",\"data\":" + JsonEscape( b64 ) + ",\"mimeType\":\"image/png\"}";
				first = false;
			}
		}
		out += "]";
		if ( first )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "Failed to capture viewport (no open map window?)." );
		}
		else
		{
			call->contentArrayJson = out;
		}
		return;
	}

	// 2. get_map_info
	if ( tool == "get_map_info" )
	{
		qWorld_t *w = Global_GetCurrentWorld();
		int entCount = 0, brushCount = 0;
		if ( w )
		{
			for ( qEntity_t *e = w->m_entityList; e; e = e->next )
			{
				++entCount;
				for ( qBrush_t *b = e->m_brushList; b; b = b->next ) ++brushCount;
			}
		}
		float cpos[3]{}, cang[3]{};
		vp->pfnGetActiveCamera( cpos, cang );
		int gs = vp->pfnGetGridSize ? vp->pfnGetGridSize() : 32;
		int snap = vp->pfnIsSnapEnabled ? vp->pfnIsSnapEnabled() : 1;
		char buf[384];
		snprintf( buf, sizeof( buf ),
		          "{\"entities\":%d,\"brushes\":%d,\"gridSize\":%d,\"snapEnabled\":%s,"
		          "\"cameraPos\":[%.2f,%.2f,%.2f],\"cameraAngles\":[%.2f,%.2f,%.2f]}",
		          entCount, brushCount, gs, snap ? "true" : "false",
		          cpos[0], cpos[1], cpos[2], cang[0], cang[1], cang[2] );
		call->contentArrayJson = WrapTextResult( buf );
		return;
	}

	// 3. get_camera / set_camera
	if ( tool == "get_camera" )
	{
		float p[3]{}, a[3]{};
		vp->pfnGetActiveCamera( p, a );
		char buf[160];
		snprintf( buf, sizeof( buf ), "{\"pos\":[%.2f,%.2f,%.2f],\"angles\":[%.2f,%.2f,%.2f]}",
		          p[0], p[1], p[2], a[0], a[1], a[2] );
		call->contentArrayJson = WrapTextResult( buf );
		return;
	}
	if ( tool == "set_camera" )
	{
		float p[3]{}, a[3]{};
		vp->pfnGetActiveCamera( p, a );
		ReadVec3( args.get( "pos" ), p );
		ReadVec3( args.get( "angles" ), a );
		vp->pfnSetActiveCamera( p, a );
		ui->pfnInvalidateViewport();
		call->contentArrayJson = WrapTextResult( "Camera updated." );
		return;
	}

	// 4. raycast
	if ( tool == "raycast" )
	{
		float ro[3]{}, rd[3]{ 1, 0, 0 };
		ReadVec3( args.get( "origin" ), ro );
		ReadVec3( args.get( "dir" ), rd );
		float maxD = static_cast<float>( args.get( "maxDist" ) ? args.get( "maxDist" )->asNum( 8192.0 ) : 8192.0 );
		bj_ray_hit_t hit{};
		if ( vp->pfnRaycastWorld( ro, rd, maxD, &hit ) && hit.hit )
		{
			char buf[256];
			snprintf( buf, sizeof( buf ),
			          "{\"hit\":true,\"brushId\":%u,\"faceIndex\":%d,\"distance\":%.2f,"
			          "\"pos\":[%.2f,%.2f,%.2f],\"normal\":[%.3f,%.3f,%.3f]}",
			          hit.brushId, hit.faceIndex, hit.distance,
			          hit.pos[0], hit.pos[1], hit.pos[2],
			          hit.normal[0], hit.normal[1], hit.normal[2] );
			call->contentArrayJson = WrapTextResult( buf );
		}
		else
		{
			call->contentArrayJson = WrapTextResult( "{\"hit\":false}" );
		}
		return;
	}

	// 5. list_textures
	if ( tool == "list_textures" )
	{
		if ( !sc->pfnGetLoadedTextureCount || !sc->pfnGetLoadedTextureNameAt )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "Host missing texture list API." );
			return;
		}
		std::string filt = args.get( "filter" ) ? args.get( "filter" )->asStr() : "";
		for ( char &c : filt ) c = static_cast<char>( toupper( static_cast<unsigned char>( c ) ) );
		int limit = args.get( "limit" ) ? std::max( 1, std::min( 500, args.get( "limit" )->asInt( 100 ) ) ) : 100;
		int total = sc->pfnGetLoadedTextureCount();
		std::string json = "[";
		int added = 0;
		for ( int i = 0; i < total && added < limit; ++i )
		{
			const char *tn = sc->pfnGetLoadedTextureNameAt( i );
			if ( !tn ) continue;
			std::string up = tn;
			for ( char &c : up ) c = static_cast<char>( toupper( static_cast<unsigned char>( c ) ) );
			if ( !filt.empty() && up.find( filt ) == std::string::npos ) continue;
			if ( added > 0 ) json += ",";
			json += JsonEscape( tn );
			++added;
		}
		json += "]";
		call->contentArrayJson = WrapTextResult( json );
		return;
	}

	// 6. list_entities
	if ( tool == "list_entities" )
	{
		qWorld_t *w = Global_GetCurrentWorld();
		if ( !w ) { call->contentArrayJson = WrapTextResult( "[]" ); return; }
		std::string clsFilt = args.get( "classnameFilter" ) ? args.get( "classnameFilter" )->asStr() : "";
		int limit = args.get( "limit" ) ? std::max( 1, std::min( 500, args.get( "limit" )->asInt( 100 ) ) ) : 100;
		std::string json = "[";
		int added = 0;
		for ( qEntity_t *e = w->m_entityList; e && added < limit; e = e->next )
		{
			const char *cls = ( e->m_className && e->m_className[0] ) ? e->m_className : "unknown";
			if ( !clsFilt.empty() && _stricmp( cls, clsFilt.c_str() ) != 0 ) continue;
			float ox = 0.0f, oy = 0.0f, oz = 0.0f;
			for ( epair_t *ep = e->epairs; ep; ep = ep->next )
			{
				if ( ep->key && ep->value && _stricmp( ep->key, "origin" ) == 0 )
				{
					sscanf( ep->value, "%f %f %f", &ox, &oy, &oz );
					break;
				}
			}
			int bcnt = 0;
			for ( qBrush_t *b = e->m_brushList; b; b = b->next ) ++bcnt;
			if ( added > 0 ) json += ",";
			char item[256];
			snprintf( item, sizeof( item ), "{\"classname\":%s,\"brushes\":%d,\"origin\":[%.1f,%.1f,%.1f]}",
			          JsonEscape( cls ).c_str(), bcnt, ox, oy, oz );
			json += item;
			++added;
		}
		json += "]";
		call->contentArrayJson = WrapTextResult( json );
		return;
	}

	// 7. create_box
	if ( tool == "create_box" )
	{
		float mn[3]{ -64, -64, 0 }, mx[3]{ 64, 64, 128 };
		ReadVec3( args.get( "mins" ), mn );
		ReadVec3( args.get( "maxs" ), mx );
		std::string tex = args.get( "texture" ) ? args.get( "texture" )->asStr( "AAATRIGGER" ) : "AAATRIGGER";
		sc->pfnPushUndo();
		uint32_t bid = CreateBoxBrush( mn, mx, tex.c_str() );
		ui->pfnInvalidateViewport();
		char buf[96];
		snprintf( buf, sizeof( buf ), "{\"brushId\":%u}", bid );
		call->contentArrayJson = WrapTextResult( buf );
		return;
	}

	// 8. create_primitive (cylinder, arch, wedge, cone)
	if ( tool == "create_primitive" )
	{
		std::string ptype = args.get( "type" ) ? args.get( "type" )->asStr( "cylinder" ) : "cylinder";
		float ctr[3]{ 0, 0, 64 }, sz[3]{ 128, 128, 128 };
		ReadVec3( args.get( "center" ), ctr );
		ReadVec3( args.get( "size" ), sz );
		int sides = std::max( 3, std::min( 48, args.get( "sides" ) ? args.get( "sides" )->asInt( 12 ) : 12 ) );
		float thick = static_cast<float>( args.get( "thickness" ) ? args.get( "thickness" )->asNum( 24.0 ) : 24.0 );
		std::string tex = args.get( "texture" ) ? args.get( "texture" )->asStr( "AAATRIGGER" ) : "AAATRIGGER";

		sc->pfnPushUndo();
		std::vector<uint32_t> created;
		float rx = std::max( 4.0f, sz[0] * 0.5f );
		float ry = std::max( 4.0f, sz[1] * 0.5f );
		float hz = std::max( 4.0f, sz[2] * 0.5f );
		float z0 = ctr[2] - hz, z1 = ctr[2] + hz;

		if ( ptype == "wedge" )
		{
			Vec3 a{ ctr[0] - rx, ctr[1] - ry, z0 }, b{ ctr[0] + rx, ctr[1] - ry, z0 };
			Vec3 c{ ctr[0] + rx, ctr[1] + ry, z0 }, d{ ctr[0] - rx, ctr[1] + ry, z0 };
			Vec3 e{ ctr[0] - rx, ctr[1] - ry, z1 }, f{ ctr[0] - rx, ctr[1] + ry, z1 };
			Vec3 in{ ctr[0] - rx * 0.2f, ctr[1], ctr[2] - hz * 0.2f };
			std::vector<float> pts;
			AppendOutwardPlane9( pts, a, b, c, in ); // bottom
			AppendOutwardPlane9( pts, e, f, c, in ); // slope
			AppendOutwardPlane9( pts, a, d, f, in ); // back
			AppendOutwardPlane9( pts, a, b, e, in ); // side -Y
			AppendOutwardPlane9( pts, d, c, f, in ); // side +Y
			uint32_t id = sc->pfnAddBrushFromPlanes( 5, pts.data(), tex.c_str() );
			if ( id ) created.push_back( id );
		}
		else if ( ptype == "arch" )
		{
			float rIn = std::max( 8.0f, rx - thick );
			float rOut = rx;
			float y0 = ctr[1] - ry, y1 = ctr[1] + ry;
			for ( int i = 0; i < sides; ++i )
			{
				float a0 = ( kPi * i ) / sides, a1 = ( kPi * ( i + 1 ) ) / sides;
				Vec3 i0{ ctr[0] + cosf( a0 ) * rIn,  y0, ctr[2] + sinf( a0 ) * rIn };
				Vec3 i1{ ctr[0] + cosf( a1 ) * rIn,  y0, ctr[2] + sinf( a1 ) * rIn };
				Vec3 o0{ ctr[0] + cosf( a0 ) * rOut, y0, ctr[2] + sinf( a0 ) * rOut };
				Vec3 o1{ ctr[0] + cosf( a1 ) * rOut, y0, ctr[2] + sinf( a1 ) * rOut };
				Vec3 i0b{ i0.x, y1, i0.z }, i1b{ i1.x, y1, i1.z }, o0b{ o0.x, y1, o0.z }, o1b{ o1.x, y1, o1.z };
				Vec3 in{ ( i0.x + i1.x + o0.x + o1.x ) * 0.25f, ctr[1], ( i0.z + i1.z + o0.z + o1.z ) * 0.25f };
				std::vector<float> pts;
				AppendOutwardPlane9( pts, o0, o1, o1b, in );
				AppendOutwardPlane9( pts, i1, i0, i0b, in );
				AppendOutwardPlane9( pts, i0, o0, o0b, in );
				AppendOutwardPlane9( pts, o1, i1, i1b, in );
				AppendOutwardPlane9( pts, i0, i1, o1, in );
				AppendOutwardPlane9( pts, i1b, i0b, o0b, in );
				uint32_t id = sc->pfnAddBrushFromPlanes( 6, pts.data(), tex.c_str() );
				if ( id ) created.push_back( id );
			}
		}
		else if ( ptype == "cone" )
		{
			Vec3 apex{ ctr[0], ctr[1], z1 };
			Vec3 in{ ctr[0], ctr[1], ctr[2] - hz * 0.25f };
			std::vector<float> pts;
			AppendOutwardPlane9( pts, { ctr[0], ctr[1], z0 }, { ctr[0] + 1, ctr[1], z0 }, { ctr[0], ctr[1] + 1, z0 }, in );
			for ( int i = 0; i < sides; ++i )
			{
				float a0 = ( 2.0f * kPi * i ) / sides, a1 = ( 2.0f * kPi * ( i + 1 ) ) / sides;
				Vec3 p0{ ctr[0] + cosf( a0 ) * rx, ctr[1] + sinf( a0 ) * ry, z0 };
				Vec3 p1{ ctr[0] + cosf( a1 ) * rx, ctr[1] + sinf( a1 ) * ry, z0 };
				AppendOutwardPlane9( pts, p0, p1, apex, in );
			}
			uint32_t id = sc->pfnAddBrushFromPlanes( sides + 1, pts.data(), tex.c_str() );
			if ( id ) created.push_back( id );
		}
		else // cylinder
		{
			Vec3 in{ ctr[0], ctr[1], ctr[2] };
			std::vector<float> pts;
			AppendOutwardPlane9( pts, { ctr[0], ctr[1], z1 }, { ctr[0] + 1, ctr[1], z1 }, { ctr[0], ctr[1] + 1, z1 }, in );
			AppendOutwardPlane9( pts, { ctr[0], ctr[1], z0 }, { ctr[0], ctr[1] + 1, z0 }, { ctr[0] + 1, ctr[1], z0 }, in );
			for ( int i = 0; i < sides; ++i )
			{
				float a0 = ( 2.0f * kPi * i ) / sides, a1 = ( 2.0f * kPi * ( i + 1 ) ) / sides;
				Vec3 p0{ ctr[0] + cosf( a0 ) * rx, ctr[1] + sinf( a0 ) * ry, z0 };
				Vec3 p1{ ctr[0] + cosf( a1 ) * rx, ctr[1] + sinf( a1 ) * ry, z0 };
				Vec3 p0t{ p0.x, p0.y, z1 };
				AppendOutwardPlane9( pts, p0, p1, p0t, in );
			}
			uint32_t id = sc->pfnAddBrushFromPlanes( sides + 2, pts.data(), tex.c_str() );
			if ( id ) created.push_back( id );
		}

		ui->pfnInvalidateViewport();
		std::string res = "{\"createdBrushIds\":[";
		for ( size_t i = 0; i < created.size(); ++i )
		{
			if ( i > 0 ) res += ",";
			res += std::to_string( created[i] );
		}
		res += "]}";
		call->contentArrayJson = WrapTextResult( res );
		return;
	}

	// 9. create_brush_planes
	if ( tool == "create_brush_planes" )
	{
		const JVal *pl = args.get( "planes" );
		if ( !pl || pl->type != JVal::JARR || pl->arr.size() < 4 )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "planes must be an array of >=4 [x0,y0,z0,x1,y1,z1,x2,y2,z2] arrays." );
			return;
		}
		std::vector<float> flat;
		flat.reserve( pl->arr.size() * 9 );
		for ( const auto &item : pl->arr )
		{
			if ( item.type != JVal::JARR || item.arr.size() < 9 ) continue;
			for ( int k = 0; k < 9; ++k ) flat.push_back( static_cast<float>( item.arr[static_cast<size_t>( k )].asNum() ) );
		}
		int fc = static_cast<int>( flat.size() / 9 );
		std::string tex = args.get( "texture" ) ? args.get( "texture" )->asStr( "AAATRIGGER" ) : "AAATRIGGER";
		sc->pfnPushUndo();
		uint32_t bid = sc->pfnAddBrushFromPlanes( fc, flat.data(), tex.c_str() );
		ui->pfnInvalidateViewport();
		char buf[96];
		snprintf( buf, sizeof( buf ), "{\"brushId\":%u}", bid );
		call->contentArrayJson = WrapTextResult( buf );
		return;
	}

	// 10. set_brush_face_texture
	if ( tool == "set_brush_face_texture" )
	{
		if ( !sc->pfnSetBrushFaceTexture )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "Host missing pfnSetBrushFaceTexture." );
			return;
		}
		uint32_t bid = static_cast<uint32_t>( args.get( "brushId" ) ? args.get( "brushId" )->asInt( 0 ) : 0 );
		int fi = args.get( "faceIndex" ) ? args.get( "faceIndex" )->asInt( -1 ) : -1;
		std::string tex = args.get( "texture" ) ? args.get( "texture" )->asStr() : "";
		float uv[5] = { 1.0f, 1.0f, 0.0f, 0.0f, 0.0f };
		int mask = 0;
		if ( auto *v = args.get( "scaleU" ) ) { uv[0] = static_cast<float>( v->asNum( 1.0 ) ); mask |= 1; }
		if ( auto *v = args.get( "scaleV" ) ) { uv[1] = static_cast<float>( v->asNum( 1.0 ) ); mask |= 2; }
		if ( auto *v = args.get( "shiftU" ) ) { uv[2] = static_cast<float>( v->asNum( 0.0 ) ); mask |= 4; }
		if ( auto *v = args.get( "shiftV" ) ) { uv[3] = static_cast<float>( v->asNum( 0.0 ) ); mask |= 8; }
		if ( auto *v = args.get( "rotation" ) ) { uv[4] = static_cast<float>( v->asNum( 0.0 ) ); mask |= 16; }

		sc->pfnPushUndo();
		int n = sc->pfnSetBrushFaceTexture( bid, fi, tex.empty() ? nullptr : tex.c_str(), uv, mask );
		ui->pfnInvalidateViewport();
		char buf[96];
		snprintf( buf, sizeof( buf ), "{\"updatedFaces\":%d}", n );
		call->contentArrayJson = WrapTextResult( buf );
		return;
	}

	// 11. spawn_entity
	if ( tool == "spawn_entity" )
	{
		if ( !sc->pfnCreateEntityWithBox )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "Host missing pfnCreateEntityWithBox." );
			return;
		}
		std::string cls = args.get( "classname" ) ? args.get( "classname" )->asStr() : "";
		if ( cls.empty() )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "classname is required." );
			return;
		}
		float org[3]{}, ang[3]{};
		bool hasOrg = ReadVec3( args.get( "origin" ), org );
		bool hasAng = ReadVec3( args.get( "angles" ), ang );
		float bmin[3]{}, bmax[3]{};
		bool hasBox = ReadVec3( args.get( "boxMins" ), bmin ) && ReadVec3( args.get( "boxMaxs" ), bmax );
		std::string tex = args.get( "texture" ) ? args.get( "texture" )->asStr( "AAATRIGGER" ) : "AAATRIGGER";
		std::string kvText;
		if ( auto *kvs = args.get( "keyvalues" ); kvs && kvs->type == JVal::JOBJ )
		{
			for ( const auto &kv : kvs->obj )
			{
				if ( kv.second.type == JVal::JSTR ) kvText += kv.first + "=" + kv.second.sval + "\n";
				else if ( kv.second.type == JVal::JNUM ) kvText += kv.first + "=" + std::to_string( kv.second.nval ) + "\n";
			}
		}
		sc->pfnPushUndo();
		uint32_t eid = sc->pfnCreateEntityWithBox(
			cls.c_str(),
			hasOrg ? org : nullptr,
			hasAng ? ang : nullptr,
			kvText.empty() ? nullptr : kvText.c_str(),
			hasBox ? bmin : nullptr,
			hasBox ? bmax : nullptr,
			tex.c_str() );
		ui->pfnInvalidateViewport();
		char buf[96];
		snprintf( buf, sizeof( buf ), "{\"entityId\":%u}", eid );
		call->contentArrayJson = WrapTextResult( buf );
		return;
	}

	// 12. set_entity_keyvalue
	if ( tool == "set_entity_keyvalue" )
	{
		if ( !sc->pfnSetEntityKeyValueById )
		{
			call->isError = true;
			call->contentArrayJson = WrapTextResult( "Host missing pfnSetEntityKeyValueById." );
			return;
		}
		uint32_t eid = static_cast<uint32_t>( args.get( "entityId" ) ? args.get( "entityId" )->asInt( 0 ) : 0 );
		std::string k = args.get( "key" ) ? args.get( "key" )->asStr() : "";
		std::string v = args.get( "value" ) ? args.get( "value" )->asStr() : "";
		sc->pfnPushUndo();
		int ok = sc->pfnSetEntityKeyValueById( eid, k.c_str(), v.c_str() );
		ui->pfnInvalidateViewport();
		call->contentArrayJson = WrapTextResult( ok ? "{\"ok\":true}" : "{\"ok\":false}" );
		return;
	}

	// 13. transform_objects
	if ( tool == "transform_objects" )
	{
		std::vector<uint32_t> ids;
		if ( auto *arr = args.get( "ids" ); arr && arr->type == JVal::JARR )
		{
			for ( const auto &v : arr->arr ) ids.push_back( static_cast<uint32_t>( v.asInt( 0 ) ) );
		}
		if ( sc->pfnSelectByIds && !ids.empty() )
			sc->pfnSelectByIds( ids.data(), static_cast<int>( ids.size() ), 1 );

		sc->pfnPushUndo();
		float d3[3]{}, r3[3]{}, s3[3]{ 1, 1, 1 }, piv[3]{};
		float mn[3]{}, mx[3]{};
		if ( sc->pfnGetSelectionBounds( mn, mx ) )
		{
			piv[0] = ( mn[0] + mx[0] ) * 0.5f;
			piv[1] = ( mn[1] + mx[1] ) * 0.5f;
			piv[2] = ( mn[2] + mx[2] ) * 0.5f;
		}
		if ( ReadVec3( args.get( "translate" ), d3 ) ) sc->pfnTranslateSelection( d3 );
		if ( ReadVec3( args.get( "rotate" ), r3 ) ) sc->pfnRotateSelection( piv, r3 );
		if ( ReadVec3( args.get( "scale" ), s3 ) ) sc->pfnScaleSelection( piv, s3 );
		ui->pfnInvalidateViewport();
		call->contentArrayJson = WrapTextResult( "{\"ok\":true}" );
		return;
	}

	// 14. delete_objects / undo / redo
	if ( tool == "delete_objects" )
	{
		int del = 0;
		if ( auto *arr = args.get( "ids" ); arr && arr->type == JVal::JARR && sc->pfnDeleteById )
		{
			sc->pfnPushUndo();
			for ( const auto &v : arr->arr )
				if ( sc->pfnDeleteById( static_cast<uint32_t>( v.asInt( 0 ) ) ) ) ++del;
			ui->pfnInvalidateViewport();
		}
		char buf[64];
		snprintf( buf, sizeof( buf ), "{\"deleted\":%d}", del );
		call->contentArrayJson = WrapTextResult( buf );
		return;
	}
	if ( tool == "undo" && sc->pfnUndo ) { sc->pfnUndo(); ui->pfnInvalidateViewport(); call->contentArrayJson = WrapTextResult( "{\"ok\":true}" ); return; }
	if ( tool == "redo" && sc->pfnRedo ) { sc->pfnRedo(); ui->pfnInvalidateViewport(); call->contentArrayJson = WrapTextResult( "{\"ok\":true}" ); return; }

	call->isError = true;
	call->contentArrayJson = WrapTextResult( "Unknown tool: " + tool );
}

static void OnUiTick( float, void * )
{
	std::vector<PendingCall *> batch;
	{
		std::lock_guard<std::mutex> lk( g_queueMtx );
		while ( !g_callQueue.empty() )
		{
			batch.push_back( g_callQueue.front() );
			g_callQueue.pop();
		}
	}
	for ( PendingCall *c : batch )
	{
		ExecuteToolOnUiThread( c );
		{
			std::lock_guard<std::mutex> lk( c->mtx );
			c->done = true;
		}
		c->cv.notify_one();
	}
}

static std::string BuildToolsListJson()
{
	return "["
	       "{\"name\":\"capture_viewport\",\"description\":\"Capture live PNG screenshot of 2D/3D BlackJack viewports\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"view\":{\"type\":\"string\",\"enum\":[\"3d\",\"xy\",\"xz\",\"yz\",\"all\"]},\"maxWidth\":{\"type\":\"integer\"}}}},"
	       "{\"name\":\"get_map_info\",\"description\":\"Get entity/brush counts, grid size, snap state, and 3D camera\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
	       "{\"name\":\"get_camera\",\"description\":\"Get active 3D camera pos [x,y,z] and angles [pitch,yaw,roll]\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
	       "{\"name\":\"set_camera\",\"description\":\"Move active 3D camera to pos [x,y,z] and angles [pitch,yaw,roll]\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"pos\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"angles\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}}}}},"
	       "{\"name\":\"raycast\",\"description\":\"Raycast against solid brush faces in the map\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"origin\",\"dir\"],\"properties\":{\"origin\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"dir\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"maxDist\":{\"type\":\"number\"}}}},"
	       "{\"name\":\"list_textures\",\"description\":\"List loaded texture names from WAD/materials\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"filter\":{\"type\":\"string\"},\"limit\":{\"type\":\"integer\"}}}},"
	       "{\"name\":\"list_entities\",\"description\":\"List entities on the map\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"classnameFilter\":{\"type\":\"string\"},\"limit\":{\"type\":\"integer\"}}}},"
	       "{\"name\":\"create_box\",\"description\":\"Create a convex box brush in worldspawn\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"mins\",\"maxs\"],\"properties\":{\"mins\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"maxs\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"texture\":{\"type\":\"string\"}}}},"
	       "{\"name\":\"create_primitive\",\"description\":\"Create 3D brush primitive (cylinder, arch, wedge, cone)\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"type\"],\"properties\":{\"type\":{\"type\":\"string\",\"enum\":[\"cylinder\",\"arch\",\"wedge\",\"cone\"]},\"center\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"size\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"sides\":{\"type\":\"integer\"},\"thickness\":{\"type\":\"number\"},\"texture\":{\"type\":\"string\"}}}},"
	       "{\"name\":\"create_brush_planes\",\"description\":\"Create an arbitrary convex brush from plane point triplets\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"planes\"],\"properties\":{\"planes\":{\"type\":\"array\"},\"texture\":{\"type\":\"string\"}}}},"
	       "{\"name\":\"set_brush_face_texture\",\"description\":\"Set texture and UV (scaleU, scaleV, shiftU, shiftV, rotation) on a brush face or all faces (faceIndex=-1)\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"brushId\"],\"properties\":{\"brushId\":{\"type\":\"integer\"},\"faceIndex\":{\"type\":\"integer\"},\"texture\":{\"type\":\"string\"},\"scaleU\":{\"type\":\"number\"},\"scaleV\":{\"type\":\"number\"},\"shiftU\":{\"type\":\"number\"},\"shiftV\":{\"type\":\"number\"},\"rotation\":{\"type\":\"number\"}}}},"
	       "{\"name\":\"spawn_entity\",\"description\":\"Spawn a point entity (monster_*, env_static, light, etc.) or brush entity (trigger_*, func_*, with boxMins/boxMaxs)\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"classname\"],\"properties\":{\"classname\":{\"type\":\"string\"},\"origin\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"angles\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"keyvalues\":{\"type\":\"object\"},\"boxMins\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"boxMaxs\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"texture\":{\"type\":\"string\"}}}},"
	       "{\"name\":\"set_entity_keyvalue\",\"description\":\"Set a keyvalue on an entity by ID\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"entityId\",\"key\",\"value\"],\"properties\":{\"entityId\":{\"type\":\"integer\"},\"key\":{\"type\":\"string\"},\"value\":{\"type\":\"string\"}}}},"
	       "{\"name\":\"transform_objects\",\"description\":\"Translate, rotate, or scale objects by IDs\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"ids\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}},\"translate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"rotate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}},\"scale\":{\"type\":\"array\",\"items\":{\"type\":\"number\"}}}}},"
	       "{\"name\":\"delete_objects\",\"description\":\"Delete entities or brushes by IDs\",\"inputSchema\":{\"type\":\"object\",\"required\":[\"ids\"],\"properties\":{\"ids\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}}}},"
	       "{\"name\":\"undo\",\"description\":\"Undo last edit\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
	       "{\"name\":\"redo\",\"description\":\"Redo last undone edit\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}"
	       "]";
}

static std::string HandleJsonRpc( const std::string &body )
{
	size_t p = 0;
	JVal req;
	if ( !ParseJsonValue( body, p, req ) || req.type != JVal::JOBJ )
	{
		return "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"Parse error\"}}";
	}

	std::string idJson = "null";
	if ( const JVal *idV = req.get( "id" ) )
	{
		if ( idV->type == JVal::JSTR ) idJson = JsonEscape( idV->sval );
		else if ( idV->type == JVal::JNUM ) idJson = std::to_string( static_cast<long long>( idV->nval ) );
	}
	std::string method = req.get( "method" ) ? req.get( "method" )->asStr() : "";

	if ( method == "initialize" )
	{
		return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":{"
		       "\"protocolVersion\":\"2024-11-05\","
		       "\"capabilities\":{\"tools\":{}},"
		       "\"serverInfo\":{\"name\":\"blackjack-mcp\",\"version\":\"1.0.0\"}}}";
	}
	if ( method == "notifications/initialized" || method == "ping" )
	{
		return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":{}}";
	}
	if ( method == "tools/list" )
	{
		return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":{\"tools\":" + BuildToolsListJson() + "}}";
	}
	if ( method == "tools/call" )
	{
		const JVal *params = req.get( "params" );
		std::string name = ( params && params->get( "name" ) ) ? params->get( "name" )->asStr() : "";
		JVal args;
		args.type = JVal::JOBJ;
		if ( params && params->get( "arguments" ) && params->get( "arguments" )->type == JVal::JOBJ )
			args = *params->get( "arguments" );

		PendingCall call;
		call.toolName = name;
		call.args = std::move( args );
		{
			std::lock_guard<std::mutex> lk( g_queueMtx );
			g_callQueue.push( &call );
		}
		std::unique_lock<std::mutex> lk( call.mtx );
		call.cv.wait_for( lk, std::chrono::seconds( 10 ), [&] { return call.done; } );
		if ( !call.done )
		{
			return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":{\"isError\":true,\"content\":[{\"type\":\"text\",\"text\":\"Timed out waiting for UI thread\"}]}}";
		}
		return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"result\":{\"isError\":" +
		       ( call.isError ? "true" : "false" ) + ",\"content\":" + call.contentArrayJson + "}}";
	}
	return "{\"jsonrpc\":\"2.0\",\"id\":" + idJson + ",\"error\":{\"code\":-32601,\"message\":\"Method not found\"}}";
}

static void SendHttp( SOCKET s, const char *status, const char *ctype, const std::string &body )
{
	char hdr[256];
	int hlen = snprintf( hdr, sizeof( hdr ),
	                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
	                     "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
	                     status, ctype, body.size() );
	send( s, hdr, hlen, 0 );
	if ( !body.empty() ) send( s, body.data(), static_cast<int>( body.size() ), 0 );
}

static void ServerLoop()
{
	while ( g_running.load() )
	{
		fd_set rfds;
		FD_ZERO( &rfds );
		FD_SET( g_listenSock, &rfds );
		timeval tv{ 0, 200000 };
		int r = select( 0, &rfds, nullptr, nullptr, &tv );
		if ( r <= 0 || !g_running.load() ) continue;

		SOCKET cli = accept( g_listenSock, nullptr, nullptr );
		if ( cli == INVALID_SOCKET ) continue;

		std::string raw;
		char buf[4096];
		size_t hdrEnd = std::string::npos;
		size_t contentLen = 0;
		while ( raw.size() < 4 * 1024 * 1024 )
		{
			int n = recv( cli, buf, sizeof( buf ), 0 );
			if ( n <= 0 ) break;
			raw.append( buf, n );
			if ( hdrEnd == std::string::npos )
			{
				hdrEnd = raw.find( "\r\n\r\n" );
				if ( hdrEnd != std::string::npos )
				{
					std::string hdrLower = raw.substr( 0, hdrEnd );
					for ( char &c : hdrLower ) c = static_cast<char>( tolower( static_cast<unsigned char>( c ) ) );
					size_t cl = hdrLower.find( "content-length:" );
					if ( cl != std::string::npos )
						contentLen = static_cast<size_t>( atoi( hdrLower.c_str() + cl + 15 ) );
				}
			}
			if ( hdrEnd != std::string::npos && raw.size() >= hdrEnd + 4 + contentLen ) break;
		}

		if ( hdrEnd != std::string::npos )
		{
			std::string reqLine = raw.substr( 0, raw.find( "\r\n" ) );
			std::string body = raw.substr( hdrEnd + 4, contentLen );
			if ( reqLine.rfind( "OPTIONS ", 0 ) == 0 )
			{
				SendHttp( cli, "204 No Content", "text/plain", "" );
			}
			else if ( reqLine.rfind( "GET ", 0 ) == 0 )
			{
				SendHttp( cli, "200 OK", "application/json", "{\"status\":\"ok\",\"server\":\"blackjack-mcp\",\"port\":27015}" );
			}
			else
			{
				std::string resp = HandleJsonRpc( body );
				SendHttp( cli, "200 OK", "application/json", resp );
			}
		}
		closesocket( cli );
	}
}

static bool StartServer()
{
	if ( g_running.load() ) return true;
	WSADATA wsa{};
	if ( WSAStartup( MAKEWORD( 2, 2 ), &wsa ) != 0 ) return false;

	SOCKET s = socket( AF_INET, SOCK_STREAM, IPPROTO_TCP );
	if ( s == INVALID_SOCKET ) return false;

	int opt = 1;
	setsockopt( s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>( &opt ), sizeof( opt ) );

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl( INADDR_LOOPBACK );
	addr.sin_port = htons( static_cast<u_short>( g_port.load() ) );
	if ( bind( s, reinterpret_cast<sockaddr *>( &addr ), sizeof( addr ) ) != 0 || listen( s, 16 ) != 0 )
	{
		closesocket( s );
		return false;
	}

	g_listenSock = s;
	g_running = true;
	if ( g_hostExt && g_hostExt->viewport && g_hostExt->viewport->pfnRegisterTickHandler )
		g_hostExt->viewport->pfnRegisterTickHandler( OnUiTick, nullptr );
	g_serverThread = std::thread( ServerLoop );

	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnSetToolbarButtonChecked )
		g_hostExt->ui->pfnSetToolbarButtonChecked( "vpMCP.toggle", 1 );

	char msg[128];
	snprintf( msg, sizeof( msg ), "vpMCP: HTTP MCP server listening on http://127.0.0.1:%d/mcp", g_port.load() );
	LogMsg( msg );
	return true;
}

static void StopServer()
{
	if ( !g_running.exchange( false ) ) return;
	if ( g_listenSock != INVALID_SOCKET )
	{
		closesocket( g_listenSock );
		g_listenSock = INVALID_SOCKET;
	}
	if ( g_serverThread.joinable() ) g_serverThread.join();
	if ( g_hostExt && g_hostExt->viewport && g_hostExt->viewport->pfnUnregisterTickHandler )
		g_hostExt->viewport->pfnUnregisterTickHandler( OnUiTick, nullptr );
	WSACleanup();
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnSetToolbarButtonChecked )
		g_hostExt->ui->pfnSetToolbarButtonChecked( "vpMCP.toggle", 0 );
	LogMsg( "vpMCP: stopped." );
}

void ActionToggleMcp( int )
{
	if ( g_running.load() ) StopServer();
	else StartServer();
}

void ActionShowStatus( int )
{
	char buf[256];
	snprintf( buf, sizeof( buf ), "MCP Server: %s | URL: http://127.0.0.1:%d/mcp (Streamable HTTP)",
	          g_running.load() ? "RUNNING" : "STOPPED", g_port.load() );
	Dialog_MessageBox( "BlackJack MCP Server", buf, MB_OK | MB_ICONINFORMATION );
}

pluginActionDesc_t g_actToggle = { "MCPToggle", "&Toggle MCP Server", "Start/stop local HTTP MCP server on 127.0.0.1:27015/mcp", "MCP Server", 0, 0, ActionToggleMcp };
pluginActionDesc_t g_actStatus = { "MCPStatus", "MCP &Status / URL...", "Show MCP server URL and status", "MCP Server", 0, 1, ActionShowStatus };

} // namespace
} // namespace bjmcp

BOOL APIENTRY DllMain( HMODULE, DWORD reason, LPVOID )
{
	if ( reason == DLL_PROCESS_DETACH ) bjmcp::StopServer();
	return TRUE;
}

DLL_EXPORT int vpMain( plugin_funcs_t *editorFuncs, int editorPluginVersion )
{
	if ( !editorFuncs || editorFuncs->m_intefaceVersion < sizeof( plugin_funcs_t ) ) return -1;
	if ( editorPluginVersion != PLUGIN_VERSION ) return PLUGIN_VERSION;
	size_t copySize = std::min<size_t>( editorFuncs->m_intefaceVersion, sizeof( gEditorfuncs ) );
	memcpy( &gEditorfuncs, editorFuncs, copySize );
	setlocale( LC_ALL, "C" );
	return 0;
}

DLL_EXPORT int vpEnumActions( pfnRegisterAction registerAction, void *pluginManager )
{
	registerAction( &bjmcp::g_actToggle, pluginManager );
	registerAction( &bjmcp::g_actStatus, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version < 2 || hostExt->structSize < sizeof( bj_host_ext_t ) ) return -1;
	bjmcp::g_hostExt = hostExt;
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kBtn = {
			"vpMCP.toggle",
			"MCP",
			"Toggle BlackJack MCP Server (http://127.0.0.1:27015/mcp)",
			"mcp",
			BJ_TOOLBAR_PLUGINS,
			1, 0,
			[]( void * ) { bjmcp::ActionToggleMcp( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kBtn );
	}
	bjmcp::StartServer();
	return 0;
}
