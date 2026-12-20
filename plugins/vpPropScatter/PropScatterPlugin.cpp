//=====================================================================================//
//
// Purpose: Prop Scatter & Floor/Surface Aligner plugin for BlackJack
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale.h>
#include <vector>

#include "PluginMeta.h"
#include "PluginWorld.h"
#include "PluginEntity.h"
#include "PluginPrimitives.h"
#include "PluginFaces.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace propscatter
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;

struct ScatterSettings
{
	bool snapToSurface = true;
	int traceDir = 0; // 0 = Down (floor), 1 = Up (ceiling)
	float zOffset = 0.0f;
	bool alignToNormal = false;
	bool randomYaw = true;
	float yawMin = 0.0f;
	float yawMax = 360.0f;
	bool randomScale = false;
	float scaleMin = 0.9f;
	float scaleMax = 1.1f;
	int scatterCount = 8;
	float scatterRadius = 160.0f;
	float brushRadius = 64.0f;
	float brushSpacing = 48.0f;
	int brushDensity = 1;
	char fallbackClass[64] = "env_static";
	char fallbackModel[260] = "";
};

ScatterSettings g_settings;
uint32_t g_rngState = 0xA511E9B3u;

struct Tri
{
	vec3_t v0, v1, v2;
	vec3_t normal;
	vec3_t bmin, bmax;
};

bool g_brushActive = false;
uint32_t g_brushTemplateId = 0;
float g_brushBaseAng[3] = { 0.0f, 0.0f, 0.0f };
float g_brushBaseScale = 1.0f;
bool g_hasLastStrokePos = false;
vec3_t g_lastStrokePos{};
bool g_hoverHitValid = false;
vec3_t g_hoverHitPos{};
vec3_t g_hoverHitNormal( 0.0f, 0.0f, 1.0f );
std::vector<Tri> g_brushTris;

float Rand01()
{
	g_rngState ^= g_rngState << 13;
	g_rngState ^= g_rngState >> 17;
	g_rngState ^= g_rngState << 5;
	return static_cast<float>( g_rngState & 0xFFFFFFu ) * ( 1.0f / 16777216.0f );
}

float RandRange( float lo, float hi )
{
	if ( hi < lo )
		std::swap( lo, hi );
	return lo + ( hi - lo ) * Rand01();
}

const char *const kNonSolidEntities[] = {
	"func_illusionary",
	"func_water",
	"func_ladder",
	"func_monsterclip",
	"func_buyzone",
	"func_vehicleclip",
	"func_grenadeclip",
	"func_friction",
	nullptr
};

const char *const kIgnoreTextures[] = {
	"NULL",
	"HINT",
	"SKIP",
	"TRIGGER",
	"ORIGIN",
	"BOUNDS",
	"AAATRIGGER",
	"SOLIDHINT",
	"BEVEL",
	"SPLITFACE",
	"HIDDEN",
	"CONTENTWATER",
	nullptr
};

bool IsNonSolidEntity( const qEntity_t *ent )
{
	if ( !ent || !ent->m_className )
		return false;
	if ( _strnicmp( ent->m_className, "trigger_", 8 ) == 0 )
		return true;
	for ( int i = 0; kNonSolidEntities[i]; ++i )
	{
		if ( _stricmp( ent->m_className, kNonSolidEntities[i] ) == 0 )
			return true;
	}
	return false;
}

bool IsIgnoredTexture( const char *name )
{
	if ( !name || !*name )
		return false;
	for ( int i = 0; kIgnoreTextures[i]; ++i )
	{
		if ( _stricmp( name, kIgnoreTextures[i] ) == 0 )
			return true;
	}
	return false;
}

vec3_t NormalizeSafe( const vec3_t &v )
{
	float len = sqrtf( v.x * v.x + v.y * v.y + v.z * v.z );
	if ( len < 1e-6f )
		return vec3_t( 0.0f, 0.0f, 1.0f );
	float inv = 1.0f / len;
	return vec3_t( v.x * inv, v.y * inv, v.z * inv );
}

void BuildBrushTriangles( std::vector<Tri> &outTris )
{
	outTris.clear();
	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
		return;

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		if ( IsNonSolidEntity( ent ) )
			continue;

		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				if ( IsIgnoredTexture( face->m_texDef.m_textureName ) )
					continue;
				if ( !face->m_vertices || face->m_vertexCount < 3 )
					continue;

				vec3_t n = NormalizeSafe( face->m_plane.normal );
				const vec3_t &v0 = face->m_vertices[0].coords;
				for ( int i = 1; i + 1 < face->m_vertexCount; ++i )
				{
					const vec3_t &v1 = face->m_vertices[i].coords;
					const vec3_t &v2 = face->m_vertices[i + 1].coords;
					Tri t;
					t.v0 = v0;
					t.v1 = v1;
					t.v2 = v2;
					t.normal = n;
					t.bmin.x = std::min( { v0.x, v1.x, v2.x } );
					t.bmin.y = std::min( { v0.y, v1.y, v2.y } );
					t.bmin.z = std::min( { v0.z, v1.z, v2.z } );
					t.bmax.x = std::max( { v0.x, v1.x, v2.x } );
					t.bmax.y = std::max( { v0.y, v1.y, v2.y } );
					t.bmax.z = std::max( { v0.z, v1.z, v2.z } );
					outTris.push_back( t );
				}
			}
		}
	}
}

bool RaycastTrisVertical( const std::vector<Tri> &tris, const vec3_t &origin, bool down, float maxDist,
                          vec3_t &outHitPos, vec3_t &outHitNormal )
{
	const vec3_t dir( 0.0f, 0.0f, down ? -1.0f : 1.0f );
	float bestT = maxDist;
	bool hit = false;

	for ( const auto &tri : tris )
	{
		if ( origin.x < tri.bmin.x - 0.05f || origin.x > tri.bmax.x + 0.05f ||
		     origin.y < tri.bmin.y - 0.05f || origin.y > tri.bmax.y + 0.05f )
			continue;

		if ( down && tri.bmax.z < origin.z - bestT )
			continue;
		if ( !down && tri.bmin.z > origin.z + bestT )
			continue;

		vec3_t e1 = tri.v1 - tri.v0;
		vec3_t e2 = tri.v2 - tri.v0;
		vec3_t pvec;
		CrossProduct( dir, e2, pvec );
		float det = DotProduct( e1, pvec );
		if ( det > -1e-6f && det < 1e-6f )
			continue;

		float invDet = 1.0f / det;
		vec3_t tvec = origin - tri.v0;
		float u = DotProduct( tvec, pvec ) * invDet;
		if ( u < -1e-4f || u > 1.0001f )
			continue;

		vec3_t qvec;
		CrossProduct( tvec, e1, qvec );
		float v = DotProduct( dir, qvec ) * invDet;
		if ( v < -1e-4f || u + v > 1.0001f )
			continue;

		float t = DotProduct( e2, qvec ) * invDet;
		if ( t >= 0.05f && t < bestT )
		{
			bestT = t;
			outHitPos = origin + dir * t;
			outHitNormal = tri.normal;
			if ( DotProduct( outHitNormal, dir ) > 0.0f )
				outHitNormal = vec3_t( -outHitNormal.x, -outHitNormal.y, -outHitNormal.z );
			hit = true;
		}
	}
	return hit;
}

void ApplyNormalToAngles( const vec3_t &n, float yawDeg, float *outAngles3 )
{
	float yawRad = yawDeg * static_cast<float>( M_PI / 180.0 );
	vec3_t up = NormalizeSafe( n );
	vec3_t fwdRef( cosf( yawRad ), sinf( yawRad ), 0.0f );
	vec3_t right;
	CrossProduct( fwdRef, up, right );
	right = NormalizeSafe( right );
	vec3_t fwd;
	CrossProduct( up, right, fwd );
	fwd = NormalizeSafe( fwd );

	float pitch = asinf( std::clamp( -fwd.z, -1.0f, 1.0f ) ) * static_cast<float>( 180.0 / M_PI );
	float yaw = atan2f( fwd.y, fwd.x ) * static_cast<float>( 180.0 / M_PI );
	float roll = atan2f( right.z, up.z ) * static_cast<float>( 180.0 / M_PI );
	outAngles3[0] = pitch;
	outAngles3[1] = yaw;
	outAngles3[2] = roll;
}

bool SnapOriginToSurface( const std::vector<Tri> &tris, float *pos3, float *outNormal3 )
{
	bool down = ( g_settings.traceDir == 0 );
	vec3_t probe( pos3[0], pos3[1], pos3[2] + ( down ? 16.0f : -16.0f ) );
	vec3_t hitPos{}, hitNorm{};
	if ( !RaycastTrisVertical( tris, probe, down, 4096.0f, hitPos, hitNorm ) )
		return false;
	pos3[0] = hitPos.x;
	pos3[1] = hitPos.y;
	pos3[2] = hitPos.z + ( down ? g_settings.zOffset : -g_settings.zOffset );
	if ( outNormal3 )
	{
		outNormal3[0] = hitNorm.x;
		outNormal3[1] = hitNorm.y;
		outNormal3[2] = hitNorm.z;
	}
	return true;
}

void ReadSettingsFromDialog()
{
	g_settings.snapToSurface = ( Dialog_QueryArgumentInt( "snapToSurface" ) != 0 );
	g_settings.traceDir = Dialog_QueryArgumentInt( "traceDir" );
	g_settings.zOffset = Dialog_QueryArgumentFloat( "zOffset" );
	g_settings.alignToNormal = ( Dialog_QueryArgumentInt( "alignToNormal" ) != 0 );
	g_settings.randomYaw = ( Dialog_QueryArgumentInt( "randomYaw" ) != 0 );
	g_settings.yawMin = Dialog_QueryArgumentFloat( "yawMin" );
	g_settings.yawMax = Dialog_QueryArgumentFloat( "yawMax" );
	g_settings.randomScale = ( Dialog_QueryArgumentInt( "randomScale" ) != 0 );
	g_settings.scaleMin = std::max( 0.05f, Dialog_QueryArgumentFloat( "scaleMin" ) );
	g_settings.scaleMax = std::max( g_settings.scaleMin, Dialog_QueryArgumentFloat( "scaleMax" ) );
	g_settings.scatterCount = std::clamp( Dialog_QueryArgumentInt( "scatterCount" ), 1, 200 );
	g_settings.scatterRadius = std::max( 0.0f, Dialog_QueryArgumentFloat( "scatterRadius" ) );
	g_settings.brushRadius = std::clamp( Dialog_QueryArgumentFloat( "brushRadius" ), 0.0f, 512.0f );
	g_settings.brushSpacing = std::clamp( Dialog_QueryArgumentFloat( "brushSpacing" ), 4.0f, 512.0f );
	g_settings.brushDensity = std::clamp( Dialog_QueryArgumentInt( "brushDensity" ), 1, 20 );
	Dialog_QueryArgument( "fallbackClass", g_settings.fallbackClass, sizeof( g_settings.fallbackClass ) );
	Dialog_QueryArgument( "fallbackModel", g_settings.fallbackModel, sizeof( g_settings.fallbackModel ) );
	for ( char *p = g_settings.fallbackModel; *p; ++p )
	{
		if ( *p == '\\' )
			*p = '/';
	}
	const char *mPtr = nullptr;
	for ( const char *p = g_settings.fallbackModel; *p; ++p )
	{
		if ( _strnicmp( p, "/models/", 8 ) == 0 || _strnicmp( p, "/sprites/", 9 ) == 0 )
		{
			mPtr = p + 1;
			break;
		}
	}
	if ( mPtr && mPtr != g_settings.fallbackModel )
	{
		size_t len = strlen( mPtr );
		memmove( g_settings.fallbackModel, mPtr, len + 1 );
	}
}

int AlignSelectedEntitiesToSurface( bool logToDialog )
{
	if ( !g_hostExt || !g_hostExt->scene->pfnGetSelectedEntityCount || !g_hostExt->scene->pfnSetEntityTransform )
		return 0;

	int selCount = g_hostExt->scene->pfnGetSelectedEntityCount();
	if ( selCount <= 0 )
	{
		if ( logToDialog )
			Dialog_Printf( "No point entities selected." );
		return 0;
	}

	std::vector<Tri> tris;
	BuildBrushTriangles( tris );
	if ( tris.empty() )
	{
		if ( logToDialog )
			Dialog_Printf( "No solid brush geometry found." );
		return 0;
	}

	if ( g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	int aligned = 0;
	for ( int i = 0; i < selCount; ++i )
	{
		uint32_t id = g_hostExt->scene->pfnGetSelectedEntityIdAt( i );
		float pos[3] = {}, ang[3] = {}, sc = 1.0f;
		if ( !g_hostExt->scene->pfnGetEntityTransform( id, pos, ang, &sc ) )
			continue;

		float norm[3] = { 0.0f, 0.0f, 1.0f };
		if ( SnapOriginToSurface( tris, pos, norm ) )
		{
			if ( g_settings.alignToNormal )
				ApplyNormalToAngles( vec3_t( norm[0], norm[1], norm[2] ), ang[1], ang );
			g_hostExt->scene->pfnSetEntityTransform( id, pos, g_settings.alignToNormal ? ang : nullptr, sc, 0 );
			++aligned;
		}
	}

	if ( logToDialog )
		Dialog_Printf( "Aligned %d / %d selected entities to %s.",
		               aligned, selCount, ( g_settings.traceDir == 0 ) ? "floor" : "ceiling" );
	return aligned;
}

void OnAlignClicked()
{
	ReadSettingsFromDialog();
	AlignSelectedEntitiesToSurface( true );
}

void OnRandomizeSelectedClicked()
{
	if ( !g_hostExt || !g_hostExt->scene->pfnGetSelectedEntityCount || !g_hostExt->scene->pfnSetEntityTransform )
		return;
	ReadSettingsFromDialog();

	int selCount = g_hostExt->scene->pfnGetSelectedEntityCount();
	if ( selCount <= 0 )
	{
		Dialog_Printf( "No point entities selected." );
		return;
	}

	if ( g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	for ( int i = 0; i < selCount; ++i )
	{
		uint32_t id = g_hostExt->scene->pfnGetSelectedEntityIdAt( i );
		float pos[3] = {}, ang[3] = {}, sc = 1.0f;
		if ( !g_hostExt->scene->pfnGetEntityTransform( id, pos, ang, &sc ) )
			continue;

		if ( g_settings.randomYaw )
			ang[1] = RandRange( g_settings.yawMin, g_settings.yawMax );
		int hasScale = 0;
		if ( g_settings.randomScale )
		{
			sc = RandRange( g_settings.scaleMin, g_settings.scaleMax );
			hasScale = 1;
		}
		g_hostExt->scene->pfnSetEntityTransform( id, nullptr, g_settings.randomYaw ? ang : nullptr, sc, hasScale );
	}
	Dialog_Printf( "Randomized %d selected entities (yaw=%s, scale=%s).",
	               selCount, g_settings.randomYaw ? "on" : "off", g_settings.randomScale ? "on" : "off" );
}

void OnScatterAroundClicked()
{
	if ( !g_hostExt || !g_hostExt->scene->pfnSpawnEntityCopy )
		return;
	ReadSettingsFromDialog();

	uint32_t tplId = 0;
	float center[3] = { 0.0f, 0.0f, 64.0f };
	float baseAng[3] = { 0.0f, 0.0f, 0.0f };
	float baseScale = 1.0f;

	if ( g_hostExt->scene->pfnGetSelectedEntityCount && g_hostExt->scene->pfnGetSelectedEntityCount() > 0 )
	{
		tplId = g_hostExt->scene->pfnGetSelectedEntityIdAt( 0 );
		g_hostExt->scene->pfnGetEntityTransform( tplId, center, baseAng, &baseScale );
	}
	else if ( g_hostExt->viewport->pfnGetActiveCamera )
	{
		g_hostExt->viewport->pfnGetActiveCamera( center, baseAng );
	}

	std::vector<Tri> tris;
	if ( g_settings.snapToSurface )
		BuildBrushTriangles( tris );

	if ( g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	int spawned = 0;
	for ( int i = 0; i < g_settings.scatterCount; ++i )
	{
		float a = Rand01() * static_cast<float>( 2.0 * M_PI );
		float r = sqrtf( Rand01() ) * g_settings.scatterRadius;
		float pos[3] = { center[0] + cosf( a ) * r, center[1] + sinf( a ) * r, center[2] };
		float ang[3] = { baseAng[0], baseAng[1], baseAng[2] };
		float norm[3] = { 0.0f, 0.0f, 1.0f };
		bool snapped = ( g_settings.snapToSurface && !tris.empty() ) ? SnapOriginToSurface( tris, pos, norm ) : false;

		if ( g_settings.randomYaw )
			ang[1] = RandRange( g_settings.yawMin, g_settings.yawMax );
		if ( snapped && g_settings.alignToNormal )
			ApplyNormalToAngles( vec3_t( norm[0], norm[1], norm[2] ), ang[1], ang );

		float sc = g_settings.randomScale ? RandRange( g_settings.scaleMin, g_settings.scaleMax ) : baseScale;
		if ( g_hostExt->scene->pfnSpawnEntityCopy( tplId, g_settings.fallbackClass, g_settings.fallbackModel,
		                                    pos, ang, sc, g_settings.randomScale ? 1 : 0 ) != 0 )
		{
			++spawned;
		}
	}
	Dialog_Printf( "Scattered %d props around (%.0f, %.0f, %.0f), radius=%.0f.",
	               spawned, center[0], center[1], center[2], g_settings.scatterRadius );
}

void OnScatterLineClicked()
{
	if ( !g_hostExt || !g_hostExt->scene->pfnSpawnEntityCopy || !g_hostExt->scene->pfnGetSelectedEntityCount )
		return;
	ReadSettingsFromDialog();

	int selCount = g_hostExt->scene->pfnGetSelectedEntityCount();
	if ( selCount < 2 )
	{
		Dialog_Printf( "Select at least 2 point entities to define a line." );
		return;
	}

	uint32_t idA = g_hostExt->scene->pfnGetSelectedEntityIdAt( 0 );
	uint32_t idB = g_hostExt->scene->pfnGetSelectedEntityIdAt( selCount - 1 );
	float pA[3] = {}, aA[3] = {}, sA = 1.0f;
	float pB[3] = {}, aB[3] = {}, sB = 1.0f;
	g_hostExt->scene->pfnGetEntityTransform( idA, pA, aA, &sA );
	g_hostExt->scene->pfnGetEntityTransform( idB, pB, aB, &sB );

	std::vector<Tri> tris;
	if ( g_settings.snapToSurface )
		BuildBrushTriangles( tris );

	if ( g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	int n = std::max( 1, g_settings.scatterCount );
	float lineYaw = atan2f( pB[1] - pA[1], pB[0] - pA[0] ) * static_cast<float>( 180.0 / M_PI );
	int spawned = 0;
	for ( int i = 0; i < n; ++i )
	{
		float t = ( n > 1 ) ? ( static_cast<float>( i + 1 ) / static_cast<float>( n + 1 ) ) : 0.5f;
		float pos[3] = {
			pA[0] + ( pB[0] - pA[0] ) * t,
			pA[1] + ( pB[1] - pA[1] ) * t,
			pA[2] + ( pB[2] - pA[2] ) * t
		};
		if ( g_settings.scatterRadius > 0.0f )
		{
			float jAng = Rand01() * static_cast<float>( 2.0 * M_PI );
			float jRad = Rand01() * std::min( g_settings.scatterRadius * 0.25f, 32.0f );
			pos[0] += cosf( jAng ) * jRad;
			pos[1] += sinf( jAng ) * jRad;
		}
		float norm[3] = { 0.0f, 0.0f, 1.0f };
		bool snapped = ( g_settings.snapToSurface && !tris.empty() ) ? SnapOriginToSurface( tris, pos, norm ) : false;

		float ang[3] = { aA[0], lineYaw, aA[2] };
		if ( g_settings.randomYaw )
			ang[1] = RandRange( g_settings.yawMin, g_settings.yawMax );
		if ( snapped && g_settings.alignToNormal )
			ApplyNormalToAngles( vec3_t( norm[0], norm[1], norm[2] ), ang[1], ang );

		float sc = g_settings.randomScale ? RandRange( g_settings.scaleMin, g_settings.scaleMax ) : sA;
		if ( g_hostExt->scene->pfnSpawnEntityCopy( idA, g_settings.fallbackClass, g_settings.fallbackModel,
		                                    pos, ang, sc, g_settings.randomScale ? 1 : 0 ) != 0 )
		{
			++spawned;
		}
	}
	Dialog_Printf( "Spawned %d props along line between selected entities.", spawned );
}

void OnRenderOverlay( int, const float *, void * )
{
	if ( !g_brushActive || !g_hoverHitValid )
		return;

	vec3_t n = NormalizeSafe( g_hoverHitNormal );
	vec3_t refUp = ( fabsf( n.z ) > 0.9f ) ? vec3_t( 1.0f, 0.0f, 0.0f ) : vec3_t( 0.0f, 0.0f, 1.0f );
	vec3_t uAxis;
	CrossProduct( refUp, n, uAxis );
	uAxis = NormalizeSafe( uAxis );
	vec3_t vAxis;
	CrossProduct( n, uAxis, vAxis );
	vAxis = NormalizeSafe( vAxis );

	vec3_t c = g_hoverHitPos + n * 1.0f;
	float r = std::max( 4.0f, g_settings.brushRadius );

	glLineWidth( 2.0f );
	glColor3f( 0.15f, 1.0f, 0.45f );
	glBegin( GL_LINE_LOOP );
	for ( int i = 0; i < 32; ++i )
	{
		float a = ( static_cast<float>( i ) / 32.0f ) * 6.2831853f;
		vec3_t pt = c + uAxis * ( cosf( a ) * r ) + vAxis * ( sinf( a ) * r );
		glVertex3f( pt.x, pt.y, pt.z );
	}
	glEnd();

	glBegin( GL_LINES );
	glColor3f( 1.0f, 0.9f, 0.2f );
	glVertex3f( c.x, c.y, c.z );
	vec3_t tip = c + n * 24.0f;
	glVertex3f( tip.x, tip.y, tip.z );
	glEnd();
	glLineWidth( 1.0f );
}

void StopBrushMode()
{
	if ( !g_brushActive )
		return;
	g_brushActive = false;
	g_hasLastStrokePos = false;
	g_hoverHitValid = false;
	g_brushTris.clear();
	if ( g_hostExt && g_hostExt->render && g_hostExt->render->pfnUnregisterOverlayHook )
		g_hostExt->render->pfnUnregisterOverlayHook( OnRenderOverlay, nullptr );
	if ( g_hostExt && g_hostExt->viewport && g_hostExt->viewport->pfnSetToolHandler )
		g_hostExt->viewport->pfnSetToolHandler( nullptr, nullptr );
}

void PaintStampAt( const float *hitPos3, const float *hitNormal3 )
{
	if ( !g_hostExt || !g_hostExt->scene->pfnSpawnEntityCopy || !hitPos3 || !hitNormal3 )
		return;

	vec3_t center( hitPos3[0], hitPos3[1], hitPos3[2] );
	vec3_t n = NormalizeSafe( vec3_t( hitNormal3[0], hitNormal3[1], hitNormal3[2] ) );
	vec3_t refUp = ( fabsf( n.z ) > 0.9f ) ? vec3_t( 1.0f, 0.0f, 0.0f ) : vec3_t( 0.0f, 0.0f, 1.0f );
	vec3_t uAxis;
	CrossProduct( refUp, n, uAxis );
	uAxis = NormalizeSafe( uAxis );
	vec3_t vAxis;
	CrossProduct( n, uAxis, vAxis );
	vAxis = NormalizeSafe( vAxis );

	int count = std::max( 1, g_settings.brushDensity );
	for ( int i = 0; i < count; ++i )
	{
		vec3_t pt = center;
		if ( g_settings.brushRadius > 0.5f && ( count > 1 || g_hasLastStrokePos ) )
		{
			float a = Rand01() * static_cast<float>( 2.0 * M_PI );
			float r = sqrtf( Rand01() ) * g_settings.brushRadius;
			pt = pt + uAxis * ( cosf( a ) * r ) + vAxis * ( sinf( a ) * r );
		}

		float pos[3] = { pt.x, pt.y, pt.z };
		float norm[3] = { n.x, n.y, n.z };
		if ( g_settings.snapToSurface && !g_brushTris.empty() )
		{
			// Probe along the inverse hit normal for walls/ceilings/slopes, or vertical if floor
			if ( fabsf( n.z ) >= 0.5f )
			{
				SnapOriginToSurface( g_brushTris, pos, norm );
			}
			else
			{
				pos[0] += n.x * g_settings.zOffset;
				pos[1] += n.y * g_settings.zOffset;
				pos[2] += n.z * g_settings.zOffset;
			}
		}
		else
		{
			pos[0] += n.x * g_settings.zOffset;
			pos[1] += n.y * g_settings.zOffset;
			pos[2] += n.z * g_settings.zOffset;
		}

		float ang[3] = { g_brushBaseAng[0], g_brushBaseAng[1], g_brushBaseAng[2] };
		if ( g_settings.randomYaw )
			ang[1] = RandRange( g_settings.yawMin, g_settings.yawMax );
		if ( g_settings.alignToNormal )
			ApplyNormalToAngles( vec3_t( norm[0], norm[1], norm[2] ), ang[1], ang );

		float sc = g_settings.randomScale ? RandRange( g_settings.scaleMin, g_settings.scaleMax ) : g_brushBaseScale;
		g_hostExt->scene->pfnSpawnEntityCopy( g_brushTemplateId, g_settings.fallbackClass, g_settings.fallbackModel,
		                               pos, ang, sc, g_settings.randomScale ? 1 : 0 );
	}
}

void OnPaint3DEvent( int eventType, const float *hitPos3, const float *hitNormal3, int, void * )
{
	if ( eventType == 4 )
	{
		StopBrushMode();
		return;
	}
	if ( !g_brushActive || !hitPos3 || !hitNormal3 )
		return;

	vec3_t hp( hitPos3[0], hitPos3[1], hitPos3[2] );
	g_hoverHitValid = true;
	g_hoverHitPos = hp;
	g_hoverHitNormal = vec3_t( hitNormal3[0], hitNormal3[1], hitNormal3[2] );
	if ( eventType == 1 )
	{
		if ( g_hostExt && g_hostExt->scene->pfnPushUndo )
			g_hostExt->scene->pfnPushUndo();
		g_hasLastStrokePos = false;
		PaintStampAt( hitPos3, hitNormal3 );
		g_hasLastStrokePos = true;
		g_lastStrokePos = hp;
	}
	else if ( eventType == 2 )
	{
		float dx = hp.x - g_lastStrokePos.x;
		float dy = hp.y - g_lastStrokePos.y;
		float dz = hp.z - g_lastStrokePos.z;
		float dist = sqrtf( dx * dx + dy * dy + dz * dz );
		if ( !g_hasLastStrokePos || dist >= g_settings.brushSpacing )
		{
			PaintStampAt( hitPos3, hitNormal3 );
			g_hasLastStrokePos = true;
			g_lastStrokePos = hp;
		}
	}
	else if ( eventType == 3 )
	{
		g_hasLastStrokePos = false;
	}
}

void StartBrushMode()
{
	if ( !g_hostExt || !g_hostExt->viewport->pfnSetToolHandler || !g_hostExt->scene->pfnSpawnEntityCopy )
	{
		Dialog_MessageBox( "Prop Scatter Brush",
		                   "vpPropScatter brush mode requires BlackJack Paint3D host extensions.",
		                   MB_OK | MB_ICONWARNING );
		return;
	}

	g_brushTemplateId = 0;
	g_brushBaseAng[0] = g_brushBaseAng[1] = g_brushBaseAng[2] = 0.0f;
	g_brushBaseScale = 1.0f;
	if ( g_hostExt->scene->pfnGetSelectedEntityCount && g_hostExt->scene->pfnGetSelectedEntityCount() > 0 )
	{
		g_brushTemplateId = g_hostExt->scene->pfnGetSelectedEntityIdAt( 0 );
		float dummyPos[3] = {};
		g_hostExt->scene->pfnGetEntityTransform( g_brushTemplateId, dummyPos, g_brushBaseAng, &g_brushBaseScale );
	}

	if ( g_settings.snapToSurface )
		BuildBrushTriangles( g_brushTris );
	else
		g_brushTris.clear();

	g_hasLastStrokePos = false;
	g_hoverHitValid = false;
	g_brushActive = true;
	if ( g_hostExt->render && g_hostExt->render->pfnRegisterOverlayHook )
		g_hostExt->render->pfnRegisterOverlayHook( OnRenderOverlay, nullptr );
	g_hostExt->viewport->pfnSetToolHandler( OnPaint3DEvent, nullptr );
}

void OnToggleBrushClicked()
{
	ReadSettingsFromDialog();
	if ( g_brushActive )
	{
		StopBrushMode();
		Dialog_Printf( "Prop Scatter Brush: OFF." );
	}
	else
	{
		StartBrushMode();
		Dialog_Printf( "Prop Scatter Brush: ON (close dialog and drag LMB on brushes in 3D; Esc to exit)." );
	}
}

void ActionTogglePaintBrush( int )
{
	if ( g_brushActive )
		StopBrushMode();
	else
		StartBrushMode();
}

void ActionQuickAlignFloor( int )
{
	if ( !g_hostExt || !g_hostExt->scene->pfnGetSelectedEntityCount )
	{
		Dialog_MessageBox( "Prop Scatter & Aligner",
		                   "vpPropScatter requires BlackJack entity/scatter host extensions.",
		                   MB_OK | MB_ICONWARNING );
		return;
	}
	int prevDir = g_settings.traceDir;
	g_settings.traceDir = 0;
	int n = AlignSelectedEntitiesToSurface( false );
	g_settings.traceDir = prevDir;
	if ( g_hostExt->ui->pfnLogMessage )
	{
		char msg[128];
		std::snprintf( msg, sizeof( msg ), "PropScatter: aligned %d selected entity(s) to floor.", n );
		g_hostExt->ui->pfnLogMessage( msg );
	}
}

void ActionOpenDialog( int )
{
	if ( !g_hostExt || !g_hostExt->scene->pfnGetSelectedEntityCount )
	{
		Dialog_MessageBox( "Prop Scatter & Aligner",
		                   "vpPropScatter requires BlackJack entity/scatter host extensions.",
		                   MB_OK | MB_ICONWARNING );
		return;
	}

	Dialog_Begin( "Prop Scatter & Aligner" );
	Dialog_AddCheckBox( "snapToSurface", "Snap to floor/ceiling (brush raycast)", g_settings.snapToSurface, 0 );
	Dialog_AddComboBox( "traceDir", "Surface direction", g_settings.traceDir, "Down (floor)\nUp (ceiling)", 0 );
	Dialog_AddSpinBoxFloat( "zOffset", "Z offset from hit surface", g_settings.zOffset, -128.0f, 128.0f, 1.0f, 0 );
	Dialog_AddCheckBox( "alignToNormal", "Align pitch/roll to surface normal", g_settings.alignToNormal, 0 );
	Dialog_AddCheckBox( "randomYaw", "Random yaw", g_settings.randomYaw, 0 );
	Dialog_AddSpinBoxFloat( "yawMin", "Yaw min", g_settings.yawMin, -360.0f, 360.0f, 5.0f, 0 );
	Dialog_AddSpinBoxFloat( "yawMax", "Yaw max", g_settings.yawMax, -360.0f, 360.0f, 5.0f, 0 );
	Dialog_AddCheckBox( "randomScale", "Random scale", g_settings.randomScale, 0 );
	Dialog_AddSpinBoxFloat( "scaleMin", "Scale min", g_settings.scaleMin, 0.05f, 10.0f, 0.05f, 0 );
	Dialog_AddSpinBoxFloat( "scaleMax", "Scale max", g_settings.scaleMax, 0.05f, 10.0f, 0.05f, 0 );
	Dialog_AddSpinBox( "scatterCount", "Scatter count", g_settings.scatterCount, 1, 200, 1, 0 );
	Dialog_AddSpinBoxFloat( "scatterRadius", "Scatter radius (area)", g_settings.scatterRadius, 0.0f, 2048.0f, 16.0f, 0 );
	Dialog_AddSpinBoxFloat( "brushRadius", "Brush radius (3D paint)", g_settings.brushRadius, 0.0f, 512.0f, 8.0f, 0 );
	Dialog_AddSpinBoxFloat( "brushSpacing", "Brush stroke spacing", g_settings.brushSpacing, 4.0f, 512.0f, 4.0f, 0 );
	Dialog_AddSpinBox( "brushDensity", "Brush props per stamp", g_settings.brushDensity, 1, 20, 1, 0 );
	Dialog_AddTextEdit( "fallbackClass", "Fallback classname (if none selected)", g_settings.fallbackClass, 0 );
	Dialog_AddFileEdit( "fallbackModel", "Fallback model (.mdl)", g_settings.fallbackModel, "Models (*.mdl);;Sprites (*.spr);;All Files (*.*)", 1 );

	if ( g_hostExt->ui->pfnDialogAddButton )
	{
		g_hostExt->ui->pfnDialogAddButton( "Paint Brush", OnToggleBrushClicked );
		g_hostExt->ui->pfnDialogAddButton( "Scatter Line", OnScatterLineClicked );
		g_hostExt->ui->pfnDialogAddButton( "Scatter Area", OnScatterAroundClicked );
		g_hostExt->ui->pfnDialogAddButton( "Randomize", OnRandomizeSelectedClicked );
	}
	Dialog_InitInternalCommand( "Align to Surface", OnAlignClicked );
	Dialog_Printf( "Brush: %s | Select 1 entity as template, then click 'Paint Brush' and drag LMB in 3D.",
	               g_brushActive ? "ON" : "OFF" );
	Dialog_End();
}

pluginActionDesc_t g_actionPaintBrush = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"PropScatterPaintBrush",
#endif
	"&Paint Props Brush (Toggle)",
	"Paint selected prop (or fallback model) directly onto brush surfaces in the 3D viewport (Esc to exit)",
	"Prop Scatter",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	2,
	ActionTogglePaintBrush
};

pluginActionDesc_t g_actionQuickAlign = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"PropScatterQuickAlign",
#endif
	"&Align Selected to Floor",
	"Raycast down against solid brushes and snap selected point entities to the floor",
	"Prop Scatter",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	0,
	ActionQuickAlignFloor
};

pluginActionDesc_t g_actionScatterDlg = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"PropScatterDialog",
#endif
	"Prop &Scatter && Aligner...",
	"Align props to floor/ceiling, randomize yaw/scale, and scatter props in an area or along a line",
	"Prop Scatter",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	1,
	ActionOpenDialog
};

} // namespace

} // namespace propscatter

DLL_EXPORT int vpMain( plugin_funcs_t *editorFuncs, int editorPluginVersion )
{
	if ( !editorFuncs || editorFuncs->m_intefaceVersion < sizeof( plugin_funcs_t ) )
		return -1;

	if ( editorPluginVersion != PLUGIN_VERSION )
		return PLUGIN_VERSION;

	size_t copySize = editorFuncs->m_intefaceVersion;
	if ( copySize > sizeof( gEditorfuncs ) )
		copySize = sizeof( gEditorfuncs );
	memcpy( &gEditorfuncs, editorFuncs, copySize );

	setlocale( LC_ALL, "C" );
	return 0;
}

DLL_EXPORT int vpEnumActions( pfnRegisterAction registerAction, void *pluginManager )
{
	registerAction( &propscatter::g_actionQuickAlign, pluginManager );
	registerAction( &propscatter::g_actionScatterDlg, pluginManager );
	registerAction( &propscatter::g_actionPaintBrush, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version != BJ_HOST_EXT_VERSION || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;

	propscatter::g_hostExt = hostExt;
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kBrush = {
			"vpPropScatter.brush",
			"Scatter",
			"Paint Props Brush (Toggle)",
			"brush",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { propscatter::ActionTogglePaintBrush( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kBrush );
	}
	return 0;
}
