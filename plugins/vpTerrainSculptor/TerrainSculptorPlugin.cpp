//=====================================================================================//
//
// Purpose: Live 3D Terrain Sculptor & Metro Tunnel Generator for BlackJack
//          - Live interactive 3D brush sculpting right in the 3D viewport:
//            Raise / Lower / Smooth / Flatten with soft falloff & 3D cursor ring
//          - Optional fBm noise generation & Reset Flat
//          - Exports leak-free convex triangular prism terrain & arch tunnel .map prefabs
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <locale.h>
#include <string>
#include <vector>

#include "PluginMeta.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace terrain
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;
const bj_host_ext_t *g_hostExt = nullptr;

enum SculptMode
{
	SCULPT_RAISE   = 0,
	SCULPT_LOWER   = 1,
	SCULPT_SMOOTH  = 2,
	SCULPT_FLATTEN = 3
};

struct Settings
{
	int gridCells = 16;
	float cellSize = 64.0f;
	float heightAmp = 64.0f;
	float baseThickness = 32.0f;
	float noiseSeed = 1.0f;
	char terrainTex[64] = "AAATRIGGER";

	// Live 3D brush settings
	int sculptMode = SCULPT_RAISE;
	float brushRadius = 160.0f;
	float brushStrength = 10.0f;
	float flattenHeight = 0.0f;
	bool autoApplyOnStroke = true;

	// Tunnel settings
	float tunnelRadius = 128.0f;
	float tunnelThickness = 24.0f;
	float tunnelLength = 512.0f;
	int tunnelSegs = 10;
	char tunnelTex[64] = "AAATRIGGER";
};

Settings g_settings;

struct Vec3 { float x, y, z; };
static Vec3 vsub( Vec3 a, Vec3 b ) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static Vec3 vadd( Vec3 a, Vec3 b ) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static Vec3 vmul( Vec3 a, float s ) { return { a.x * s, a.y * s, a.z * s }; }
static Vec3 vcross( Vec3 a, Vec3 b ) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static float vdot( Vec3 a, Vec3 b ) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float vlen( Vec3 a ) { return sqrtf( vdot( a, a ) ); }
static Vec3 vnorm( Vec3 a ) { float l = vlen( a ); return l > 1e-6f ? Vec3{ a.x / l, a.y / l, a.z / l } : Vec3{ 0, 0, 1 }; }

struct LiveTerrain
{
	bool brushActive = false;
	bool painting = false;
	bool hasHit = false;
	Vec3 hitPos{ 0, 0, 0 };
	Vec3 origin{ 0, 0, 0 }; // world-space center of terrain
	int size = 17;          // gridCells + 1 vertices per side
	float cellSize = 64.0f;
	std::vector<float> heights; // size * size
	std::vector<int> appliedBrushIds; // map brushes owned by current heightfield
};

LiveTerrain g_live;

static void LogMsg( const char *msg )
{
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnLogMessage && msg )
		g_hostExt->ui->pfnLogMessage( msg );
}

static void SyncToolbarCheck()
{
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnSetToolbarButtonChecked )
		g_hostExt->ui->pfnSetToolbarButtonChecked( "vpTerrainSculptor.brush", g_live.brushActive ? 1 : 0 );
}

static void EnsureHeightfield( bool resetHeights )
{
	int cells = std::max( 2, std::min( 64, g_settings.gridCells ) );
	int newSize = cells + 1;
	float cs = std::max( 16.0f, std::min( 1024.0f, g_settings.cellSize ) );
	if ( resetHeights || g_live.size != newSize || g_live.heights.size() != static_cast<size_t>( newSize * newSize ) )
	{
		g_live.size = newSize;
		g_live.cellSize = cs;
		g_live.heights.assign( static_cast<size_t>( newSize * newSize ), 0.0f );
	}
	else
	{
		g_live.cellSize = cs;
	}
}

static Vec3 VertexPos( int gx, int gy )
{
	int n = g_live.size - 1;
	float wx = g_live.origin.x + ( gx - n * 0.5f ) * g_live.cellSize;
	float wy = g_live.origin.y + ( gy - n * 0.5f ) * g_live.cellSize;
	float wz = g_live.origin.z + g_live.heights[static_cast<size_t>( gy * g_live.size + gx )];
	return { wx, wy, wz };
}

static float Hash2( int x, int y, int seed )
{
	uint32_t n = static_cast<uint32_t>( x * 374761393 + y * 668265263 + seed * 1442695041 );
	n = ( n ^ ( n >> 13 ) ) * 1274126177u;
	n = n ^ ( n >> 16 );
	return ( n & 0xFFFFu ) / 65535.0f;
}

static float SmoothNoise( float x, float y, int seed )
{
	int ix = static_cast<int>( floorf( x ) ), iy = static_cast<int>( floorf( y ) );
	float fx = x - ix, fy = y - iy;
	float u = fx * fx * ( 3.0f - 2.0f * fx );
	float v = fy * fy * ( 3.0f - 2.0f * fy );
	float a = Hash2( ix, iy, seed );
	float b = Hash2( ix + 1, iy, seed );
	float c = Hash2( ix, iy + 1, seed );
	float d = Hash2( ix + 1, iy + 1, seed );
	return a + ( b - a ) * u + ( c - a ) * v + ( a - b - c + d ) * u * v;
}

static float Fbm( float x, float y, int seed )
{
	return SmoothNoise( x, y, seed ) * 0.6f + SmoothNoise( x * 2.1f, y * 2.1f, seed + 17 ) * 0.3f + SmoothNoise( x * 4.3f, y * 4.3f, seed + 53 ) * 0.1f;
}

static void ApplyFbmNoise()
{
	EnsureHeightfield( true );
	const int seed = static_cast<int>( g_settings.noiseSeed );
	const float amp = g_settings.heightAmp;
	for ( int y = 0; y < g_live.size; ++y )
	{
		for ( int x = 0; x < g_live.size; ++x )
		{
			g_live.heights[static_cast<size_t>( y * g_live.size + x )] = Fbm( x * 0.25f, y * 0.25f, seed ) * amp;
		}
	}
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
		g_hostExt->ui->pfnInvalidateViewport();
}

static bool RayTri( Vec3 ro, Vec3 rd, Vec3 v0, Vec3 v1, Vec3 v2, float &outT )
{
	Vec3 e1 = vsub( v1, v0 );
	Vec3 e2 = vsub( v2, v0 );
	Vec3 h = vcross( rd, e2 );
	float a = vdot( e1, h );
	if ( a > -1e-6f && a < 1e-6f ) return false;
	float f = 1.0f / a;
	Vec3 s = vsub( ro, v0 );
	float u = f * vdot( s, h );
	if ( u < 0.0f || u > 1.0f ) return false;
	Vec3 q = vcross( s, e1 );
	float v = f * vdot( rd, q );
	if ( v < 0.0f || u + v > 1.0f ) return false;
	float t = f * vdot( e2, q );
	if ( t > 0.05f ) { outT = t; return true; }
	return false;
}

static bool RaycastTerrain( Vec3 ro, Vec3 rd, Vec3 &outHit )
{
	EnsureHeightfield( false );
	float bestT = 32768.0f;
	bool found = false;
	int n = g_live.size - 1;
	for ( int y = 0; y < n; ++y )
	{
		for ( int x = 0; x < n; ++x )
		{
			Vec3 p00 = VertexPos( x, y );
			Vec3 p10 = VertexPos( x + 1, y );
			Vec3 p01 = VertexPos( x, y + 1 );
			Vec3 p11 = VertexPos( x + 1, y + 1 );
			float t = 0.0f;
			if ( RayTri( ro, rd, p00, p10, p11, t ) && t < bestT ) { bestT = t; found = true; }
			if ( RayTri( ro, rd, p00, p11, p01, t ) && t < bestT ) { bestT = t; found = true; }
		}
	}
	if ( found )
	{
		outHit = vadd( ro, vmul( rd, bestT ) );
		return true;
	}
	// Fallback to ground plane Z = origin.z so you can always see the brush
	if ( fabsf( rd.z ) > 1e-4f )
	{
		float t = ( g_live.origin.z - ro.z ) / rd.z;
		if ( t > 0.05f && t < 32768.0f )
		{
			outHit = vadd( ro, vmul( rd, t ) );
			return true;
		}
	}
	return false;
}

static void ApplyBrushStroke( Vec3 center, int mode )
{
	EnsureHeightfield( false );
	float rad = std::max( 8.0f, g_settings.brushRadius );
	float str = std::max( 0.5f, g_settings.brushStrength );
	std::vector<float> oldH;
	if ( mode == SCULPT_SMOOTH ) oldH = g_live.heights;

	for ( int y = 0; y < g_live.size; ++y )
	{
		for ( int x = 0; x < g_live.size; ++x )
		{
			Vec3 p = VertexPos( x, y );
			float dx = p.x - center.x;
			float dy = p.y - center.y;
			float d = sqrtf( dx * dx + dy * dy );
			if ( d > rad ) continue;
			float t = 1.0f - ( d / rad );
			float falloff = 0.5f - 0.5f * cosf( t * kPi ); // smooth cosine bell

			size_t idx = static_cast<size_t>( y * g_live.size + x );
			if ( mode == SCULPT_RAISE )
			{
				g_live.heights[idx] += str * falloff;
			}
			else if ( mode == SCULPT_LOWER )
			{
				g_live.heights[idx] -= str * falloff;
			}
			else if ( mode == SCULPT_FLATTEN )
			{
				float target = g_settings.flattenHeight;
				g_live.heights[idx] += ( target - g_live.heights[idx] ) * std::min( 1.0f, falloff * 0.35f );
			}
			else if ( mode == SCULPT_SMOOTH )
			{
				float sum = oldH[idx];
				int cnt = 1;
				if ( x > 0 ) { sum += oldH[idx - 1]; ++cnt; }
				if ( x + 1 < g_live.size ) { sum += oldH[idx + 1]; ++cnt; }
				if ( y > 0 ) { sum += oldH[idx - g_live.size]; ++cnt; }
				if ( y + 1 < g_live.size ) { sum += oldH[idx + g_live.size]; ++cnt; }
				float avg = sum / static_cast<float>( cnt );
				g_live.heights[idx] += ( avg - oldH[idx] ) * std::min( 1.0f, falloff * 0.5f );
			}
		}
	}
}

static void ApplyTerrainToMap( bool keepBrushActive = false );

static int OnViewportInput( const bj_viewport_event_t *ev, void * )
{
	if ( !ev || !g_live.brushActive ) return 0;

	if ( ev->type == BJ_VP_EVENT_KEY_PRESS )
	{
		if ( ev->key == 27 ) // Esc exits sculpt mode
		{
			g_live.brushActive = false;
			g_live.painting = false;
			SyncToolbarCheck();
			LogMsg( "TerrainSculptor: 3D Sculpt Brush OFF" );
			return 1;
		}
		return 0;
	}

	Vec3 ro{ ev->rayOrigin[0], ev->rayOrigin[1], ev->rayOrigin[2] };
	Vec3 rd{ ev->rayDir[0], ev->rayDir[1], ev->rayDir[2] };
	g_live.hasHit = RaycastTerrain( ro, rd, g_live.hitPos );

	int effMode = g_settings.sculptMode;
	if ( ev->modifiers & BJ_MOD_SHIFT ) effMode = SCULPT_SMOOTH;
	else if ( ev->modifiers & BJ_MOD_CTRL ) effMode = ( effMode == SCULPT_LOWER ) ? SCULPT_RAISE : SCULPT_LOWER;

	if ( ev->type == BJ_VP_EVENT_MOUSE_PRESS && ev->button == BJ_BTN_LEFT )
	{
		if ( g_live.hasHit )
		{
			g_live.painting = true;
			ApplyBrushStroke( g_live.hitPos, effMode );
			return 1;
		}
		return 0;
	}
	if ( ev->type == BJ_VP_EVENT_MOUSE_MOVE )
	{
		if ( g_live.painting && g_live.hasHit )
		{
			ApplyBrushStroke( g_live.hitPos, effMode );
			return 1;
		}
		return g_live.hasHit ? 1 : 0;
	}
	if ( ev->type == BJ_VP_EVENT_MOUSE_RELEASE && ev->button == BJ_BTN_LEFT )
	{
		if ( g_live.painting )
		{
			g_live.painting = false;
			if ( g_settings.autoApplyOnStroke )
				ApplyTerrainToMap( true );
			return 1;
		}
	}
	return 0;
}

static void OnRenderOverlay( int, const float *, void * )
{
	if ( !g_live.brushActive ) return;
	EnsureHeightfield( false );

	glPushAttrib( GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT );
	glDisable( GL_TEXTURE_2D );
	glDisable( GL_LIGHTING );
	glEnable( GL_BLEND );
	glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	glEnable( GL_DEPTH_TEST );

	int n = g_live.size - 1;
	// Draw translucent preview mesh only before first apply or while actively painting a stroke;
	// once optimized brushes are on the map and idle, show the real brushes + brush cursor ring (no Z-fighting).
	if ( g_live.appliedBrushIds.empty() || g_live.painting )
	{
		glEnable( GL_POLYGON_OFFSET_FILL );
		glPolygonOffset( -2.0f, -2.0f );
		glBegin( GL_TRIANGLES );
		for ( int y = 0; y < n; ++y )
		{
			for ( int x = 0; x < n; ++x )
			{
				Vec3 p00 = VertexPos( x, y );
				Vec3 p10 = VertexPos( x + 1, y );
				Vec3 p01 = VertexPos( x, y + 1 );
				Vec3 p11 = VertexPos( x + 1, y + 1 );

				auto emitTri = []( Vec3 a, Vec3 b, Vec3 c ) {
					Vec3 nr = vnorm( vcross( vsub( b, a ), vsub( c, a ) ) );
					float shade = 0.45f + 0.55f * fabsf( nr.z );
					float h = std::max( 0.0f, std::min( 1.0f, ( ( a.z + b.z + c.z ) / 3.0f + 32.0f ) / 128.0f ) );
					glColor4f( ( 0.25f + 0.35f * h ) * shade, ( 0.55f + 0.20f * h ) * shade, 0.28f * shade, 0.58f );
					glVertex3f( a.x, a.y, a.z + 0.5f );
					glVertex3f( b.x, b.y, b.z + 0.5f );
					glVertex3f( c.x, c.y, c.z + 0.5f );
				};
				emitTri( p00, p10, p11 );
				emitTri( p00, p11, p01 );
			}
		}
		glEnd();
		glDisable( GL_POLYGON_OFFSET_FILL );

		// Crisp wireframe grid
		glLineWidth( 1.0f );
		glColor4f( 0.85f, 1.0f, 0.78f, 0.45f );
		glBegin( GL_LINES );
		for ( int y = 0; y <= n; ++y )
		{
			for ( int x = 0; x < n; ++x )
			{
				Vec3 a = VertexPos( x, y ), b = VertexPos( x + 1, y );
				glVertex3f( a.x, a.y, a.z + 0.9f );
				glVertex3f( b.x, b.y, b.z + 0.9f );
			}
		}
		for ( int x = 0; x <= n; ++x )
		{
			for ( int y = 0; y < n; ++y )
			{
				Vec3 a = VertexPos( x, y ), b = VertexPos( x, y + 1 );
				glVertex3f( a.x, a.y, a.z + 0.9f );
				glVertex3f( b.x, b.y, b.z + 0.9f );
			}
		}
		glEnd();
	}

	// 3D Brush Cursor Ring
	if ( g_live.hasHit )
	{
		glDisable( GL_DEPTH_TEST );
		glEnable( GL_LINE_SMOOTH );
		glLineWidth( 2.6f );
		if ( g_settings.sculptMode == SCULPT_LOWER ) glColor4f( 1.0f, 0.30f, 0.25f, 0.95f );
		else if ( g_settings.sculptMode == SCULPT_SMOOTH ) glColor4f( 0.35f, 0.70f, 1.0f, 0.95f );
		else if ( g_settings.sculptMode == SCULPT_FLATTEN ) glColor4f( 1.0f, 0.90f, 0.25f, 0.95f );
		else glColor4f( 0.30f, 1.0f, 0.45f, 0.95f );

		float r = std::max( 8.0f, g_settings.brushRadius );
		const int segs = 40;
		glBegin( GL_LINE_LOOP );
		for ( int i = 0; i < segs; ++i )
		{
			float a = ( 2.0f * kPi * i ) / segs;
			glVertex3f( g_live.hitPos.x + cosf( a ) * r, g_live.hitPos.y + sinf( a ) * r, g_live.hitPos.z + 2.0f );
		}
		glEnd();
	}

	glPopAttrib();
}

static void RegisterHooks()
{
	if ( !g_hostExt ) return;
	if ( g_hostExt->render && g_hostExt->render->pfnRegisterOverlayHook )
		g_hostExt->render->pfnRegisterOverlayHook( OnRenderOverlay, nullptr );
	if ( g_hostExt->viewport && g_hostExt->viewport->pfnRegisterViewportInputHook )
		g_hostExt->viewport->pfnRegisterViewportInputHook( OnViewportInput, nullptr );
	if ( g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
		g_hostExt->ui->pfnInvalidateViewport();
}

static void WritePlane( std::ofstream &out, Vec3 p0, Vec3 p1, Vec3 p2, const char *tex )
{
	Vec3 n = vnorm( vcross( vsub( p0, p1 ), vsub( p2, p1 ) ) );
	Vec3 ref = ( fabsf( n.z ) < 0.9f ) ? Vec3{ 0, 0, 1 } : Vec3{ 0, 1, 0 };
	Vec3 u = vnorm( vcross( ref, n ) );
	Vec3 v = vnorm( vcross( n, u ) );
	char buf[384];
	snprintf( buf, sizeof( buf ),
	          "( %.1f %.1f %.1f ) ( %.1f %.1f %.1f ) ( %.1f %.1f %.1f ) %s [ %.4f %.4f %.4f 0 ] [ %.4f %.4f %.4f 0 ] 0 1 1\n",
	          p0.x, p0.y, p0.z, p1.x, p1.y, p1.z, p2.x, p2.y, p2.z,
	          tex, u.x, u.y, u.z, v.x, v.y, v.z );
	out << buf;
}

static void WriteTriPrism( std::ofstream &out, Vec3 a, Vec3 b, Vec3 c, float baseZ, const char *tex )
{
	Vec3 ab = { a.x, a.y, baseZ }, bb = { b.x, b.y, baseZ }, cb = { c.x, c.y, baseZ };
	out << "{\n";
	WritePlane( out, a, c, b, tex );
	WritePlane( out, ab, bb, cb, tex );
	WritePlane( out, a, b, bb, tex );
	WritePlane( out, b, c, cb, tex );
	WritePlane( out, c, a, ab, tex );
	out << "}\n";
}

static void AppendOutwardPlane9( std::vector<float> &arr, Vec3 p0, Vec3 p1, Vec3 p2, Vec3 insideCenter )
{
	Vec3 n = vcross( vsub( p0, p1 ), vsub( p2, p1 ) );
	// Ensure normal points strictly away from the brush interior (matches BrushGeometry::planeFromPoints)
	if ( vdot( n, vsub( insideCenter, p1 ) ) > 0.0f )
	{
		Vec3 tmp = p0; p0 = p2; p2 = tmp;
	}
	arr.push_back( p0.x ); arr.push_back( p0.y ); arr.push_back( p0.z );
	arr.push_back( p1.x ); arr.push_back( p1.y ); arr.push_back( p1.z );
	arr.push_back( p2.x ); arr.push_back( p2.y ); arr.push_back( p2.z );
}

static void ApplyTerrainToMap( bool keepBrushActive )
{
	EnsureHeightfield( false );
	if ( !g_hostExt || !g_hostExt->scene || !g_hostExt->scene->pfnAddBrushFromPlanes )
	{
		Dialog_Printf( "Host missing pfnAddBrushFromPlanes (BJextAPI v3)." );
		return;
	}
	if ( g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	if ( g_hostExt->scene->pfnDeleteById && !g_live.appliedBrushIds.empty() )
	{
		for ( int id : g_live.appliedBrushIds )
			g_hostExt->scene->pfnDeleteById( id );
		g_live.appliedBrushIds.clear();
	}

	int n = g_live.size - 1;
	float minH = 1e30f;
	for ( int y = 0; y <= n; ++y )
		for ( int x = 0; x <= n; ++x )
			minH = std::min( minH, VertexPos( x, y ).z );
	const float baseZ = minH - std::max( 32.0f, g_settings.baseThickness );
	const int rawTris = n * n * 2;
	const float flatTol = 1.5f;

	int added = 0;
	std::vector<float> pts;
	pts.reserve( 6 * 9 );

	auto addBox = [&]( float x0, float y0, float x1, float y1, float zTop ) {
		Vec3 p00 = { x0, y0, zTop }, p10 = { x1, y0, zTop }, p11 = { x1, y1, zTop }, p01 = { x0, y1, zTop };
		Vec3 b00 = { x0, y0, baseZ }, b10 = { x1, y0, baseZ }, b11 = { x1, y1, baseZ }, b01 = { x0, y1, baseZ };
		Vec3 c = { ( x0 + x1 ) * 0.5f, ( y0 + y1 ) * 0.5f, ( baseZ + zTop ) * 0.5f };
		pts.clear();
		AppendOutwardPlane9( pts, p00, p10, p11, c ); // top
		AppendOutwardPlane9( pts, b00, b01, b11, c ); // bottom
		AppendOutwardPlane9( pts, p00, b00, b10, c ); // -Y
		AppendOutwardPlane9( pts, p10, b10, b11, c ); // +X
		AppendOutwardPlane9( pts, p11, b11, b01, c ); // +Y
		AppendOutwardPlane9( pts, p01, b01, b00, c ); // -X
		int newId = g_hostExt->scene->pfnAddBrushFromPlanes( 6, pts.data(), g_settings.terrainTex );
		if ( newId != 0 )
		{
			g_live.appliedBrushIds.push_back( newId );
			++added;
		}
	};

	auto addQuadPrism = [&]( Vec3 p00, Vec3 p10, Vec3 p11, Vec3 p01 ) {
		Vec3 b00 = { p00.x, p00.y, baseZ }, b10 = { p10.x, p10.y, baseZ };
		Vec3 b11 = { p11.x, p11.y, baseZ }, b01 = { p01.x, p01.y, baseZ };
		Vec3 c = {
			( p00.x + p10.x + p11.x + p01.x ) * 0.25f,
			( p00.y + p10.y + p11.y + p01.y ) * 0.25f,
			( baseZ + ( p00.z + p10.z + p11.z + p01.z ) * 0.25f ) * 0.5f
		};
		pts.clear();
		AppendOutwardPlane9( pts, p00, p10, p11, c ); // top
		AppendOutwardPlane9( pts, b00, b01, b11, c ); // bottom
		AppendOutwardPlane9( pts, p00, b00, b10, c ); // -Y
		AppendOutwardPlane9( pts, p10, b10, b11, c ); // +X
		AppendOutwardPlane9( pts, p11, b11, b01, c ); // +Y
		AppendOutwardPlane9( pts, p01, b01, b00, c ); // -X
		int newId = g_hostExt->scene->pfnAddBrushFromPlanes( 6, pts.data(), g_settings.terrainTex );
		if ( newId != 0 )
		{
			g_live.appliedBrushIds.push_back( newId );
			++added;
		}
	};

	auto addPrism = [&]( Vec3 a, Vec3 b, Vec3 c ) {
		Vec3 ab = { a.x, a.y, baseZ }, bb = { b.x, b.y, baseZ }, cb = { c.x, c.y, baseZ };
		Vec3 center = {
			( a.x + b.x + c.x + ab.x + bb.x + cb.x ) / 6.0f,
			( a.y + b.y + c.y + ab.y + bb.y + cb.y ) / 6.0f,
			( a.z + b.z + c.z + ab.z + bb.z + cb.z ) / 6.0f
		};
		pts.clear();
		AppendOutwardPlane9( pts, a, c, b, center );
		AppendOutwardPlane9( pts, ab, bb, cb, center );
		AppendOutwardPlane9( pts, a, b, bb, center );
		AppendOutwardPlane9( pts, b, c, cb, center );
		AppendOutwardPlane9( pts, c, a, ab, center );
		int newId = g_hostExt->scene->pfnAddBrushFromPlanes( 5, pts.data(), g_settings.terrainTex );
		if ( newId != 0 )
		{
			g_live.appliedBrushIds.push_back( newId );
			++added;
		}
	};

	// Pass 1: classify cells (flat vs non-flat) and greedy-merge flat cells into large rectangles
	std::vector<uint8_t> used( static_cast<size_t>( n * n ), 0 );
	std::vector<uint8_t> isFlat( static_cast<size_t>( n * n ), 0 );
	std::vector<float> flatZ( static_cast<size_t>( n * n ), 0.0f );

	for ( int y = 0; y < n; ++y )
	{
		for ( int x = 0; x < n; ++x )
		{
			float z0 = VertexPos( x, y ).z;
			float z1 = VertexPos( x + 1, y ).z;
			float z2 = VertexPos( x, y + 1 ).z;
			float z3 = VertexPos( x + 1, y + 1 ).z;
			float mn = std::min( std::min( z0, z1 ), std::min( z2, z3 ) );
			float mx = std::max( std::max( z0, z1 ), std::max( z2, z3 ) );
			size_t idx = static_cast<size_t>( y * n + x );
			if ( mx - mn <= flatTol )
			{
				isFlat[idx] = 1;
				flatZ[idx] = ( z0 + z1 + z2 + z3 ) * 0.25f;
			}
		}
	}

	for ( int y = 0; y < n; ++y )
	{
		for ( int x = 0; x < n; ++x )
		{
			size_t idx = static_cast<size_t>( y * n + x );
			if ( used[idx] || !isFlat[idx] ) continue;
			float targetZ = flatZ[idx];
			auto okCell = [&]( int cx, int cy ) -> bool {
				size_t ni = static_cast<size_t>( cy * n + cx );
				return !used[ni] && isFlat[ni] && fabsf( flatZ[ni] - targetZ ) <= flatTol;
			};

			// Candidate A: expand width first, then height
			int wA = 1;
			while ( x + wA < n && okCell( x + wA, y ) ) ++wA;
			int hA = 1;
			while ( y + hA < n )
			{
				bool rowOk = true;
				for ( int dx = 0; dx < wA; ++dx )
					if ( !okCell( x + dx, y + hA ) ) { rowOk = false; break; }
				if ( !rowOk ) break;
				++hA;
			}

			// Candidate B: expand height first, then width (avoids skinny 1-row strips!)
			int hB = 1;
			while ( y + hB < n && okCell( x, y + hB ) ) ++hB;
			int wB = 1;
			while ( x + wB < n )
			{
				bool colOk = true;
				for ( int dy = 0; dy < hB; ++dy )
					if ( !okCell( x + wB, y + dy ) ) { colOk = false; break; }
				if ( !colOk ) break;
				++wB;
			}

			int w = ( wB * hB > wA * hA ) ? wB : wA;
			int h = ( wB * hB > wA * hA ) ? hB : hA;

			for ( int dy = 0; dy < h; ++dy )
				for ( int dx = 0; dx < w; ++dx )
					used[static_cast<size_t>( ( y + dy ) * n + ( x + dx ) )] = 1;

			Vec3 mnP = VertexPos( x, y );
			Vec3 mxP = VertexPos( x + w, y + h );
			addBox( mnP.x, mnP.y, mxP.x, mxP.y, targetZ );
		}
	}

	// Pass 2: for sculpted non-flat cells, merge coplanar triangles into 1 quad prism when possible
	for ( int y = 0; y < n; ++y )
	{
		for ( int x = 0; x < n; ++x )
		{
			size_t idx = static_cast<size_t>( y * n + x );
			if ( used[idx] ) continue;
			Vec3 p00 = VertexPos( x, y );
			Vec3 p10 = VertexPos( x + 1, y );
			Vec3 p01 = VertexPos( x, y + 1 );
			Vec3 p11 = VertexPos( x + 1, y + 1 );

			Vec3 n1 = vnorm( vcross( vsub( p10, p00 ), vsub( p11, p00 ) ) );
			Vec3 n2 = vnorm( vcross( vsub( p11, p00 ), vsub( p01, p00 ) ) );
			float distToPlane = fabsf( vdot( n1, vsub( p01, p00 ) ) );
			if ( vdot( n1, n2 ) >= 0.9993f && distToPlane <= flatTol )
			{
				addQuadPrism( p00, p10, p11, p01 );
			}
			else
			{
				addPrism( p00, p10, p11 );
				addPrism( p00, p11, p01 );
			}
		}
	}

	if ( !keepBrushActive )
	{
		g_live.brushActive = false;
		g_live.painting = false;
		SyncToolbarCheck();
	}
	if ( g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
		g_hostExt->ui->pfnInvalidateViewport();

	float pct = ( rawTris > 0 ) ? ( 100.0f * ( 1.0f - static_cast<float>( added ) / static_cast<float>( rawTris ) ) ) : 0.0f;
	char msg[240];
	snprintf( msg, sizeof( msg ), "TerrainSculptor: applied %d optimized brushes (from %d raw tris, %.1f%% reduction, Ctrl+Z to undo).",
	          added, rawTris, pct );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void ApplyTunnelToMap()
{
	if ( !g_hostExt || !g_hostExt->scene || !g_hostExt->scene->pfnAddBrushFromPlanes )
	{
		Dialog_Printf( "Host missing pfnAddBrushFromPlanes (BJextAPI v3)." );
		return;
	}
	if ( g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	const int segs = std::max( 4, std::min( 64, g_settings.tunnelSegs ) );
	const float rIn = std::max( 32.0f, g_settings.tunnelRadius );
	const float rOut = rIn + std::max( 8.0f, g_settings.tunnelThickness );
	const float len = std::max( 32.0f, g_settings.tunnelLength );

	int added = 0;
	std::vector<float> pts;
	pts.reserve( 6 * 9 );

	for ( int i = 0; i < segs; ++i )
	{
		float a0 = ( kPi * i ) / segs;
		float a1 = ( kPi * ( i + 1 ) ) / segs;
		Vec3 i0 = { cosf( a0 ) * rIn,  0.0f, sinf( a0 ) * rIn };
		Vec3 i1 = { cosf( a1 ) * rIn,  0.0f, sinf( a1 ) * rIn };
		Vec3 o0 = { cosf( a0 ) * rOut, 0.0f, sinf( a0 ) * rOut };
		Vec3 o1 = { cosf( a1 ) * rOut, 0.0f, sinf( a1 ) * rOut };
		Vec3 i0b = { i0.x, i0.y + len, i0.z }, i1b = { i1.x, i1.y + len, i1.z };
		Vec3 o0b = { o0.x, o0.y + len, o0.z }, o1b = { o1.x, o1.y + len, o1.z };
		Vec3 center = {
			( i0.x + i1.x + o0.x + o1.x + i0b.x + i1b.x + o0b.x + o1b.x ) / 8.0f,
			( i0.y + i1.y + o0.y + o1.y + i0b.y + i1b.y + o0b.y + o1b.y ) / 8.0f,
			( i0.z + i1.z + o0.z + o1.z + i0b.z + i1b.z + o0b.z + o1b.z ) / 8.0f
		};

		pts.clear();
		AppendOutwardPlane9( pts, o0, o1, o1b, center );
		AppendOutwardPlane9( pts, i1, i0, i0b, center );
		AppendOutwardPlane9( pts, i0, o0, o0b, center );
		AppendOutwardPlane9( pts, o1, i1, i1b, center );
		AppendOutwardPlane9( pts, i0, i1, o1, center );
		AppendOutwardPlane9( pts, i1b, i0b, o0b, center );
		if ( g_hostExt->scene->pfnAddBrushFromPlanes( 6, pts.data(), g_settings.tunnelTex ) != 0 )
			++added;
	}

	if ( g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
		g_hostExt->ui->pfnInvalidateViewport();

	char msg[200];
	snprintf( msg, sizeof( msg ), "TerrainSculptor: applied %d tunnel vault brushes directly to open map (Ctrl+Z to undo).", added );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void ExportTerrainMap()
{
	EnsureHeightfield( false );
	const float baseZ = g_live.origin.z - std::max( 16.0f, g_settings.baseThickness );
	const char *outPath = "generated_terrain.map";

	std::ofstream out( outPath, std::ios::out | std::ios::trunc );
	if ( !out.is_open() )
	{
		Dialog_Printf( "Failed to write %s", outPath );
		return;
	}
	out << "{\n\"classname\" \"worldspawn\"\n\"mapversion\" \"220\"\n";

	int n = g_live.size - 1;
	int brushes = 0;
	for ( int y = 0; y < n; ++y )
	{
		for ( int x = 0; x < n; ++x )
		{
			Vec3 p00 = VertexPos( x, y );
			Vec3 p10 = VertexPos( x + 1, y );
			Vec3 p01 = VertexPos( x, y + 1 );
			Vec3 p11 = VertexPos( x + 1, y + 1 );
			WriteTriPrism( out, p00, p10, p11, baseZ, g_settings.terrainTex );
			WriteTriPrism( out, p00, p11, p01, baseZ, g_settings.terrainTex );
			brushes += 2;
		}
	}
	out << "}\n";
	out.close();
	char msg[200];
	snprintf( msg, sizeof( msg ), "TerrainSculptor: exported sculpted terrain to %s (%d convex prisms).", outPath, brushes );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void WriteQuadBox( std::ofstream &out, Vec3 i0, Vec3 i1, Vec3 o0, Vec3 o1, float len, const char *tex )
{
	Vec3 i0b = { i0.x, i0.y + len, i0.z }, i1b = { i1.x, i1.y + len, i1.z };
	Vec3 o0b = { o0.x, o0.y + len, o0.z }, o1b = { o1.x, o1.y + len, o1.z };
	out << "{\n";
	WritePlane( out, o0, o1, o1b, tex );
	WritePlane( out, i1, i0, i0b, tex );
	WritePlane( out, i0, o0, o0b, tex );
	WritePlane( out, o1, i1, i1b, tex );
	WritePlane( out, i0, i1, o1, tex );
	WritePlane( out, i1b, i0b, o0b, tex );
	out << "}\n";
}

static void GenerateTunnelMap()
{
	const int segs = std::max( 4, std::min( 32, g_settings.tunnelSegs ) );
	const float rIn = std::max( 32.0f, g_settings.tunnelRadius );
	const float rOut = rIn + std::max( 8.0f, g_settings.tunnelThickness );
	const float len = std::max( 32.0f, g_settings.tunnelLength );
	const char *outPath = "generated_tunnel.map";

	std::ofstream out( outPath, std::ios::out | std::ios::trunc );
	if ( !out.is_open() )
	{
		Dialog_Printf( "Failed to write %s", outPath );
		return;
	}
	out << "{\n\"classname\" \"worldspawn\"\n\"mapversion\" \"220\"\n";

	for ( int i = 0; i < segs; ++i )
	{
		float a0 = ( kPi * i ) / segs;
		float a1 = ( kPi * ( i + 1 ) ) / segs;
		Vec3 i0 = { cosf( a0 ) * rIn,  0.0f, sinf( a0 ) * rIn };
		Vec3 i1 = { cosf( a1 ) * rIn,  0.0f, sinf( a1 ) * rIn };
		Vec3 o0 = { cosf( a0 ) * rOut, 0.0f, sinf( a0 ) * rOut };
		Vec3 o1 = { cosf( a1 ) * rOut, 0.0f, sinf( a1 ) * rOut };
		WriteQuadBox( out, i0, i1, o0, o1, len, g_settings.tunnelTex );
	}
	out << "}\n";
	out.close();
	char msg[180];
	snprintf( msg, sizeof( msg ), "TerrainSculptor: generated %s (%d arch wedge brushes).", outPath, segs );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void ReadSettings()
{
	g_settings.gridCells = static_cast<int>( Dialog_QueryArgumentFloat( "gridCells" ) );
	g_settings.cellSize = Dialog_QueryArgumentFloat( "cellSize" );
	g_settings.heightAmp = Dialog_QueryArgumentFloat( "heightAmp" );
	g_settings.noiseSeed = Dialog_QueryArgumentFloat( "seed" );
	g_settings.sculptMode = Dialog_QueryArgumentInt( "sculptMode" );
	g_settings.brushRadius = Dialog_QueryArgumentFloat( "brushRad" );
	g_settings.brushStrength = Dialog_QueryArgumentFloat( "brushStr" );
	g_settings.flattenHeight = Dialog_QueryArgumentFloat( "flatH" );
	g_settings.autoApplyOnStroke = ( Dialog_QueryArgumentInt( "autoApply" ) != 0 );
	Dialog_QueryArgument( "terrainTex", g_settings.terrainTex, sizeof( g_settings.terrainTex ) );

	g_settings.tunnelRadius = Dialog_QueryArgumentFloat( "tRadius" );
	g_settings.tunnelThickness = Dialog_QueryArgumentFloat( "tThick" );
	g_settings.tunnelLength = Dialog_QueryArgumentFloat( "tLen" );
	g_settings.tunnelSegs = static_cast<int>( Dialog_QueryArgumentFloat( "tSegs" ) );
	Dialog_QueryArgument( "tunnelTex", g_settings.tunnelTex, sizeof( g_settings.tunnelTex ) );
}

static void OnToggleBrushClicked()
{
	ReadSettings();
	EnsureHeightfield( false );
	g_live.brushActive = !g_live.brushActive;
	g_live.painting = false;
	if ( g_live.brushActive ) RegisterHooks();
	SyncToolbarCheck();
	Dialog_Printf( g_live.brushActive ? "3D Sculpt Brush ON (LMB paint, Shift=Smooth, Ctrl=Invert, Esc=Exit)." : "3D Sculpt Brush OFF." );
	LogMsg( g_live.brushActive ? "TerrainSculptor: 3D Sculpt Brush ON (LMB paint, Shift=Smooth, Ctrl=Invert, Esc=Exit)" : "TerrainSculptor: 3D Sculpt Brush OFF" );
}

static void OnApplyNoiseClicked()
{
	ReadSettings();
	ApplyFbmNoise();
	if ( g_settings.autoApplyOnStroke )
		ApplyTerrainToMap( g_live.brushActive );
	else
		Dialog_Printf( "Applied fBm noise to live terrain." );
}
static void OnResetFlatClicked()
{
	ReadSettings();
	EnsureHeightfield( true );
	if ( !g_live.appliedBrushIds.empty() && g_hostExt && g_hostExt->scene && g_hostExt->scene->pfnDeleteById )
	{
		if ( g_hostExt->scene->pfnPushUndo ) g_hostExt->scene->pfnPushUndo();
		for ( int id : g_live.appliedBrushIds )
			g_hostExt->scene->pfnDeleteById( id );
		g_live.appliedBrushIds.clear();
	}
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
		g_hostExt->ui->pfnInvalidateViewport();
	Dialog_Printf( "Reset terrain to flat." );
}
static void OnApplyTerrainClicked() { ReadSettings(); ApplyTerrainToMap( false ); }
static void OnApplyTunnelClicked()  { ReadSettings(); ApplyTunnelToMap(); }
static void OnExportTerrainClicked() { ReadSettings(); ExportTerrainMap(); }
static void OnGenTunnelClicked()  { ReadSettings(); GenerateTunnelMap(); }

void ActionToggleBrush( int )
{
	EnsureHeightfield( false );
	g_live.brushActive = !g_live.brushActive;
	g_live.painting = false;
	if ( g_live.brushActive ) RegisterHooks();
	SyncToolbarCheck();
	LogMsg( g_live.brushActive ? "TerrainSculptor: 3D Sculpt Brush ON (LMB paint, Shift=Smooth, Ctrl=Invert, Esc=Exit)" : "TerrainSculptor: 3D Sculpt Brush OFF" );
}

void ActionOpenDialog( int )
{
	Dialog_Begin( "Terrain & Metro Tunnel Sculptor (Live 3D Brush)" );
	Dialog_AddComboBox( "sculptMode", "3D Brush Mode", g_settings.sculptMode, "Raise\nLower\nSmooth\nFlatten", 0 );
	Dialog_AddSpinBoxFloat( "brushRad", "Brush radius", g_settings.brushRadius, 16.0f, 4096.0f, 16.0f, 0 );
	Dialog_AddSpinBoxFloat( "brushStr", "Brush strength", g_settings.brushStrength, 1.0f, 512.0f, 4.0f, 0 );
	Dialog_AddSpinBoxFloat( "flatH", "Flatten target height", g_settings.flattenHeight, -8192.0f, 8192.0f, 16.0f, 0 );
	Dialog_AddCheckBox( "autoApply", "Auto-apply optimized brushes on stroke", g_settings.autoApplyOnStroke, 0 );

	Dialog_AddSpinBoxFloat( "gridCells", "Terrain grid cells (NxN)", static_cast<float>( g_settings.gridCells ), 2.0f, 64.0f, 2.0f, 0 );
	Dialog_AddSpinBoxFloat( "cellSize", "Terrain cell size", g_settings.cellSize, 16.0f, 1024.0f, 16.0f, 0 );
	Dialog_AddSpinBoxFloat( "heightAmp", "fBm amplitude", g_settings.heightAmp, 0.0f, 4096.0f, 16.0f, 0 );
	Dialog_AddSpinBoxFloat( "seed", "Noise seed", g_settings.noiseSeed, 0.0f, 99999.0f, 1.0f, 0 );
	Dialog_AddTextEdit( "terrainTex", "Terrain texture", g_settings.terrainTex, 0 );

	Dialog_AddSpinBoxFloat( "tRadius", "Tunnel inner radius", g_settings.tunnelRadius, 32.0f, 4096.0f, 16.0f, 0 );
	Dialog_AddSpinBoxFloat( "tThick", "Tunnel wall thickness", g_settings.tunnelThickness, 8.0f, 512.0f, 8.0f, 0 );
	Dialog_AddSpinBoxFloat( "tLen", "Tunnel length", g_settings.tunnelLength, 32.0f, 16384.0f, 64.0f, 0 );
	Dialog_AddSpinBoxFloat( "tSegs", "Tunnel arch segments", static_cast<float>( g_settings.tunnelSegs ), 4.0f, 64.0f, 1.0f, 0 );
	Dialog_AddTextEdit( "tunnelTex", "Tunnel texture", g_settings.tunnelTex, 0 );

	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnDialogAddButton )
	{
		g_hostExt->ui->pfnDialogAddButton( "Reset Flat", OnResetFlatClicked );
		g_hostExt->ui->pfnDialogAddButton( "Apply fBm", OnApplyNoiseClicked );
		g_hostExt->ui->pfnDialogAddButton( "Apply Terrain -> Map", OnApplyTerrainClicked );
		g_hostExt->ui->pfnDialogAddButton( "Apply Tunnel -> Map", OnApplyTunnelClicked );
		g_hostExt->ui->pfnDialogAddButton( "Export .map", OnExportTerrainClicked );
	}
	Dialog_InitInternalCommand( "Toggle 3D Sculpt Brush", OnToggleBrushClicked );
	Dialog_Printf( "Brush: %s | Click 'Apply Terrain -> Map' / 'Apply Tunnel -> Map' to insert directly into open map.", g_live.brushActive ? "ON" : "OFF" );
	Dialog_End();
}

pluginActionDesc_t g_actionBrush = {
	"TerrainSculptorBrush",
	"&3D Terrain Sculpt Brush (Toggle)",
	"Sculpt live terrain directly in the 3D viewport (LMB raise/lower/smooth, Esc exit)",
	"Terrain Sculptor",
	0, 0,
	ActionToggleBrush
};

pluginActionDesc_t g_actionOpen = {
	"TerrainSculptorDialog",
	"&Terrain && Tunnel Sculptor...",
	"Live 3D brush terrain sculpting, fBm noise, and metro tunnel vault export",
	"Terrain Sculptor",
	0, 1,
	ActionOpenDialog
};

} // namespace
} // namespace terrain

DLL_EXPORT int vpMain( plugin_funcs_t *editorFuncs, int editorPluginVersion )
{
	if ( !editorFuncs || editorFuncs->m_intefaceVersion < sizeof( plugin_funcs_t ) )
		return -1;
	if ( editorPluginVersion != PLUGIN_VERSION )
		return PLUGIN_VERSION;
	size_t copySize = editorFuncs->m_intefaceVersion;
	if ( copySize > sizeof( gEditorfuncs ) ) copySize = sizeof( gEditorfuncs );
	memcpy( &gEditorfuncs, editorFuncs, copySize );
	setlocale( LC_ALL, "C" );
	return 0;
}

DLL_EXPORT int vpEnumActions( pfnRegisterAction registerAction, void *pluginManager )
{
	registerAction( &terrain::g_actionBrush, pluginManager );
	registerAction( &terrain::g_actionOpen, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version < 2 || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;
	terrain::g_hostExt = hostExt;
	terrain::EnsureHeightfield( true );
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kBrushBtn = {
			"vpTerrainSculptor.brush",
			"Sculpt",
			"3D Terrain Sculpt Brush (Toggle)",
			"terrain",
			BJ_TOOLBAR_PLUGINS,
			1, 0,
			[]( void * ) { terrain::ActionToggleBrush( 0 ); },
			nullptr
		};
		static const bj_toolbar_item_t kDlgBtn = {
			"vpTerrainSculptor.open",
			"Terrain",
			"Terrain & Tunnel Sculptor Settings / Export",
			"terrain",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { terrain::ActionOpenDialog( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kBrushBtn );
		hostExt->ui->pfnRegisterToolbarButton( &kDlgBtn );
	}
	return 0;
}
