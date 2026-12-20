//=====================================================================================//
//
// Purpose: Simple brush-collision Walk Mode plugin for BlackJack
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <locale.h>
#include <string>
#include <vector>

#include "PluginMeta.h"
#include "PluginWorld.h"
#include "PluginEntity.h"
#include "PluginPrimitives.h"
#include "PluginFaces.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace walkmode
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;

struct CollisionPlane
{
	vec3_t normal;
	float dist;
};

struct CollisionBrush
{
	vec3_t mins;
	vec3_t maxs;
	std::vector<CollisionPlane> planes;
};

struct TraceResult
{
	float fraction = 1.0f;
	vec3_t endPos{};
	vec3_t hitNormal{};
	bool hit = false;
	bool startSolid = false;
};

struct WalkSettings
{
	float playerRadius = 16.0f;
	float standHeight = 72.0f;
	float standEyeHeight = 64.0f;
	float crouchHeight = 36.0f;
	float crouchEyeHeight = 30.0f;
	float stepHeight = 18.0f;
	float walkSpeed = 220.0f;
	float sprintSpeed = 380.0f;
	float crouchSpeed = 115.0f;
	float jumpSpeed = 275.0f;
	float gravity = 800.0f;
	bool collideClip = true;
};

struct WalkState
{
	bool active = false;
	bool onGround = false;
	bool crouching = false;
	vec3_t playerCenter{};
	vec3_t velocity{};
	std::vector<CollisionBrush> brushes;
};

WalkSettings g_settings;
WalkState g_state;

constexpr float kGroundAccel = 12.0f;
constexpr float kAirAccel = 3.0f;
constexpr float kFriction = 8.0f;
constexpr float kDistEps = 0.03125f;

std::string GetConfigPath()
{
	char modPath[MAX_PATH] = {};
	HMODULE hm = nullptr;
	if ( GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                         reinterpret_cast<LPCSTR>( &GetConfigPath ), &hm ) &&
	     GetModuleFileNameA( hm, modPath, MAX_PATH ) > 0 )
	{
		std::string p( modPath );
		size_t slash = p.find_last_of( "\\/" );
		if ( slash != std::string::npos )
			return p.substr( 0, slash + 1 ) + "vpWalkMode.ini";
	}
	return "vpWalkMode.ini";
}

void LoadSettings()
{
	std::string path = GetConfigPath();
	FILE *f = fopen( path.c_str(), "r" );
	if ( !f )
		return;

	char line[256];
	while ( fgets( line, sizeof( line ), f ) )
	{
		char key[64] = {};
		float val = 0.0f;
		if ( sscanf( line, "%63[^=]=%f", key, &val ) == 2 )
		{
			if ( _stricmp( key, "playerRadius" ) == 0 ) g_settings.playerRadius = std::clamp( val, 4.0f, 64.0f );
			else if ( _stricmp( key, "standHeight" ) == 0 ) g_settings.standHeight = std::clamp( val, 16.0f, 200.0f );
			else if ( _stricmp( key, "standEyeHeight" ) == 0 ) g_settings.standEyeHeight = std::clamp( val, 8.0f, 190.0f );
			else if ( _stricmp( key, "crouchHeight" ) == 0 ) g_settings.crouchHeight = std::clamp( val, 12.0f, 160.0f );
			else if ( _stricmp( key, "crouchEyeHeight" ) == 0 ) g_settings.crouchEyeHeight = std::clamp( val, 6.0f, 150.0f );
			else if ( _stricmp( key, "stepHeight" ) == 0 ) g_settings.stepHeight = std::clamp( val, 0.0f, 64.0f );
			else if ( _stricmp( key, "walkSpeed" ) == 0 ) g_settings.walkSpeed = std::clamp( val, 20.0f, 3000.0f );
			else if ( _stricmp( key, "sprintSpeed" ) == 0 ) g_settings.sprintSpeed = std::clamp( val, 20.0f, 4000.0f );
			else if ( _stricmp( key, "crouchSpeed" ) == 0 ) g_settings.crouchSpeed = std::clamp( val, 10.0f, 1500.0f );
			else if ( _stricmp( key, "jumpSpeed" ) == 0 ) g_settings.jumpSpeed = std::clamp( val, 0.0f, 2000.0f );
			else if ( _stricmp( key, "gravity" ) == 0 ) g_settings.gravity = std::clamp( val, 0.0f, 4000.0f );
			else if ( _stricmp( key, "collideClip" ) == 0 ) g_settings.collideClip = ( val != 0.0f );
		}
	}
	fclose( f );
}

void SaveSettings()
{
	std::string path = GetConfigPath();
	FILE *f = fopen( path.c_str(), "w" );
	if ( !f )
		return;
	fprintf( f, "playerRadius=%.2f\n", g_settings.playerRadius );
	fprintf( f, "standHeight=%.2f\n", g_settings.standHeight );
	fprintf( f, "standEyeHeight=%.2f\n", g_settings.standEyeHeight );
	fprintf( f, "crouchHeight=%.2f\n", g_settings.crouchHeight );
	fprintf( f, "crouchEyeHeight=%.2f\n", g_settings.crouchEyeHeight );
	fprintf( f, "stepHeight=%.2f\n", g_settings.stepHeight );
	fprintf( f, "walkSpeed=%.2f\n", g_settings.walkSpeed );
	fprintf( f, "sprintSpeed=%.2f\n", g_settings.sprintSpeed );
	fprintf( f, "crouchSpeed=%.2f\n", g_settings.crouchSpeed );
	fprintf( f, "jumpSpeed=%.2f\n", g_settings.jumpSpeed );
	fprintf( f, "gravity=%.2f\n", g_settings.gravity );
	fprintf( f, "collideClip=%d\n", g_settings.collideClip ? 1 : 0 );
	fclose( f );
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

const char *const kPassThroughTextures[] = {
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

	if ( ent->m_renderMode.m_renderMode == 4 || ent->m_renderMode.m_renderMode == 5 )
		return true;

	return false;
}

bool IsPassThroughTexture( const char *name )
{
	if ( !name || !*name )
		return false;
	if ( !g_settings.collideClip && _stricmp( name, "CLIP" ) == 0 )
		return true;
	if ( name[0] == '!' )
	{
		if ( _stricmp( name, "!water" ) == 0 || _stricmp( name, "!lava" ) == 0 || _stricmp( name, "!slime" ) == 0 )
			return true;
	}
	for ( int i = 0; kPassThroughTextures[i]; ++i )
	{
		if ( _stricmp( name, kPassThroughTextures[i] ) == 0 )
			return true;
	}
	return false;
}

vec3_t NormalizeSafe( const vec3_t &v )
{
	float len = sqrtf( v.x * v.x + v.y * v.y + v.z * v.z );
	if ( len < 1e-6f )
		return vec3_t( 0.0f, 0.0f, 0.0f );
	float inv = 1.0f / len;
	return vec3_t( v.x * inv, v.y * inv, v.z * inv );
}

void AddAxialPlaneIfUnique( std::vector<CollisionPlane> &planes, const vec3_t &n, float dist )
{
	for ( const auto &p : planes )
	{
		if ( fabsf( p.normal.x - n.x ) < 1e-3f &&
		     fabsf( p.normal.y - n.y ) < 1e-3f &&
		     fabsf( p.normal.z - n.z ) < 1e-3f &&
		     fabsf( p.dist - dist ) < 0.05f )
		{
			return;
		}
	}
	planes.push_back( { n, dist } );
}

void BuildCollisionWorld()
{
	g_state.brushes.clear();
	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
		return;

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		if ( IsNonSolidEntity( ent ) )
			continue;

		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			CollisionBrush cb;
			cb.mins = vec3_t( 1e30f, 1e30f, 1e30f );
			cb.maxs = vec3_t( -1e30f, -1e30f, -1e30f );
			bool hasSolidFace = false;

			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				if ( !IsPassThroughTexture( face->m_texDef.m_textureName ) )
					hasSolidFace = true;

				vec3_t n = NormalizeSafe( face->m_plane.normal );
				if ( n.x == 0.0f && n.y == 0.0f && n.z == 0.0f )
					continue;

				float dist = face->m_plane.dist;
				if ( face->m_vertices && face->m_vertexCount > 0 )
				{
					dist = DotProduct( face->m_vertices[0].coords, n );
					for ( int v = 0; v < face->m_vertexCount; ++v )
					{
						const vec3_t &p = face->m_vertices[v].coords;
						cb.mins.x = std::min( cb.mins.x, p.x );
						cb.mins.y = std::min( cb.mins.y, p.y );
						cb.mins.z = std::min( cb.mins.z, p.z );
						cb.maxs.x = std::max( cb.maxs.x, p.x );
						cb.maxs.y = std::max( cb.maxs.y, p.y );
						cb.maxs.z = std::max( cb.maxs.z, p.z );
					}
				}
				cb.planes.push_back( { n, dist } );
			}

			if ( !hasSolidFace || cb.planes.size() < 4 || cb.mins.x > cb.maxs.x )
				continue;

			// Add axial bevel planes from the brush AABB so AABB sweeps never snag on acute edges.
			AddAxialPlaneIfUnique( cb.planes, vec3_t( 1.0f, 0.0f, 0.0f ), cb.maxs.x );
			AddAxialPlaneIfUnique( cb.planes, vec3_t( -1.0f, 0.0f, 0.0f ), -cb.mins.x );
			AddAxialPlaneIfUnique( cb.planes, vec3_t( 0.0f, 1.0f, 0.0f ), cb.maxs.y );
			AddAxialPlaneIfUnique( cb.planes, vec3_t( 0.0f, -1.0f, 0.0f ), -cb.mins.y );
			AddAxialPlaneIfUnique( cb.planes, vec3_t( 0.0f, 0.0f, 1.0f ), cb.maxs.z );
			AddAxialPlaneIfUnique( cb.planes, vec3_t( 0.0f, 0.0f, -1.0f ), -cb.mins.z );

			g_state.brushes.push_back( std::move( cb ) );
		}
	}
}

void TraceBrushBox( const CollisionBrush &brush, const vec3_t &start, const vec3_t &end, const vec3_t &halfExt, TraceResult &best )
{
	vec3_t sweepMin(
		std::min( start.x, end.x ) - halfExt.x - 1.0f,
		std::min( start.y, end.y ) - halfExt.y - 1.0f,
		std::min( start.z, end.z ) - halfExt.z - 1.0f );
	vec3_t sweepMax(
		std::max( start.x, end.x ) + halfExt.x + 1.0f,
		std::max( start.y, end.y ) + halfExt.y + 1.0f,
		std::max( start.z, end.z ) + halfExt.z + 1.0f );

	if ( sweepMax.x < brush.mins.x || sweepMin.x > brush.maxs.x ||
	     sweepMax.y < brush.mins.y || sweepMin.y > brush.maxs.y ||
	     sweepMax.z < brush.mins.z || sweepMin.z > brush.maxs.z )
	{
		return;
	}

	float enterFrac = -1.0f;
	float leaveFrac = 1.0f;
	bool startsOut = false;
	vec3_t hitNormal{};

	for ( const auto &p : brush.planes )
	{
		float expand = fabsf( p.normal.x ) * halfExt.x +
		               fabsf( p.normal.y ) * halfExt.y +
		               fabsf( p.normal.z ) * halfExt.z;
		float dist = p.dist + expand;

		float d1 = DotProduct( start, p.normal ) - dist;
		float d2 = DotProduct( end, p.normal ) - dist;

		if ( d1 > 0.0f )
			startsOut = true;

		if ( d1 > 0.0f && ( d2 >= kDistEps || d2 >= d1 ) )
			return;

		if ( d1 <= 0.0f && d2 <= 0.0f )
			continue;

		if ( d1 > d2 )
		{
			float f = ( d1 - kDistEps ) / ( d1 - d2 );
			if ( f < 0.0f )
				f = 0.0f;
			if ( f > enterFrac )
			{
				enterFrac = f;
				hitNormal = p.normal;
			}
		}
		else
		{
			float f = ( d1 + kDistEps ) / ( d1 - d2 );
			if ( f > 1.0f )
				f = 1.0f;
			if ( f < leaveFrac )
				leaveFrac = f;
		}
	}

	if ( !startsOut )
	{
		best.startSolid = true;
		best.hit = true;
		best.fraction = 0.0f;
		return;
	}

	if ( enterFrac >= 0.0f && enterFrac < leaveFrac && enterFrac < best.fraction )
	{
		best.fraction = enterFrac;
		best.hitNormal = hitNormal;
		best.hit = true;
	}
}

TraceResult TraceBox( const vec3_t &start, const vec3_t &end, const vec3_t &halfExt )
{
	TraceResult res;
	res.fraction = 1.0f;
	res.endPos = end;

	for ( const auto &b : g_state.brushes )
	{
		TraceBrushBox( b, start, end, halfExt, res );
		if ( res.startSolid )
			break;
	}

	if ( res.fraction < 1.0f )
		res.endPos = start + ( end - start ) * res.fraction;

	return res;
}

void DepenetrateBox( vec3_t &pos, const vec3_t &halfExt )
{
	for ( int iter = 0; iter < 6; ++iter )
	{
		bool moved = false;
		for ( const auto &b : g_state.brushes )
		{
			if ( pos.x + halfExt.x <= b.mins.x || pos.x - halfExt.x >= b.maxs.x ||
			     pos.y + halfExt.y <= b.mins.y || pos.y - halfExt.y >= b.maxs.y ||
			     pos.z + halfExt.z <= b.mins.z || pos.z - halfExt.z >= b.maxs.z )
			{
				continue;
			}

			float bestDepth = 1e30f;
			vec3_t bestNormal{};
			bool inside = true;
			for ( const auto &p : b.planes )
			{
				float expand = fabsf( p.normal.x ) * halfExt.x +
				               fabsf( p.normal.y ) * halfExt.y +
				               fabsf( p.normal.z ) * halfExt.z;
				float signedDist = DotProduct( pos, p.normal ) - ( p.dist + expand );
				if ( signedDist >= 0.0f )
				{
					inside = false;
					break;
				}
				float depth = -signedDist;
				if ( depth < bestDepth )
				{
					bestDepth = depth;
					bestNormal = p.normal;
				}
			}

			if ( inside && bestDepth < 128.0f )
			{
				pos = pos + bestNormal * ( bestDepth + kDistEps );
				moved = true;
			}
		}
		if ( !moved )
			break;
	}
}

void ClipVelocity( const vec3_t &in, const vec3_t &normal, vec3_t &out, float overbounce )
{
	float backoff = DotProduct( in, normal ) * overbounce;
	out = in - normal * backoff;
}

bool SlideMove( vec3_t &pos, vec3_t &vel, const vec3_t &halfExt, float dt, vec3_t *firstWallNormal )
{
	float timeLeft = dt;
	bool hitWall = false;
	vec3_t planes[5];
	int numPlanes = 0;

	for ( int bump = 0; bump < 4; ++bump )
	{
		if ( timeLeft <= 1e-5f )
			break;

		vec3_t end = pos + vel * timeLeft;
		TraceResult tr = TraceBox( pos, end, halfExt );

		if ( tr.startSolid )
		{
			DepenetrateBox( pos, halfExt );
			vel = vec3_t( 0.0f, 0.0f, 0.0f );
			return true;
		}

		if ( tr.fraction > 0.0f )
			pos = tr.endPos;

		if ( tr.fraction >= 1.0f )
			break;

		hitWall = true;
		if ( firstWallNormal && fabsf( tr.hitNormal.z ) < 0.7f &&
		     firstWallNormal->x == 0.0f && firstWallNormal->y == 0.0f && firstWallNormal->z == 0.0f )
		{
			*firstWallNormal = tr.hitNormal;
		}

		timeLeft -= timeLeft * tr.fraction;

		if ( numPlanes < 5 )
			planes[numPlanes++] = tr.hitNormal;

		bool clipped = false;
		for ( int i = 0; i < numPlanes; ++i )
		{
			vec3_t newVel;
			ClipVelocity( vel, planes[i], newVel, 1.001f );
			bool ok = true;
			for ( int j = 0; j < numPlanes; ++j )
			{
				if ( j != i && DotProduct( newVel, planes[j] ) < 0.0f )
				{
					ok = false;
					break;
				}
			}
			if ( ok )
			{
				vel = newVel;
				clipped = true;
				break;
			}
		}

		if ( !clipped )
		{
			if ( numPlanes >= 2 )
			{
				vec3_t dir;
				CrossProduct( planes[0], planes[1], dir );
				dir = NormalizeSafe( dir );
				float d = DotProduct( dir, vel );
				vel = dir * d;
			}
			else
			{
				vel = vec3_t( 0.0f, 0.0f, 0.0f );
				break;
			}
		}
	}

	return hitWall;
}

void StepSlideMove( vec3_t &pos, vec3_t &vel, const vec3_t &halfExt, float dt )
{
	vec3_t origPos = pos;
	vec3_t origVel = vel;
	vec3_t wallNormal{};

	bool hit = SlideMove( pos, vel, halfExt, dt, &wallNormal );
	if ( !hit || !g_state.onGround )
		return;

	if ( wallNormal.x == 0.0f && wallNormal.y == 0.0f && wallNormal.z == 0.0f )
		return;

	// Try stepping up onto low ledges / stairs
	if ( g_settings.stepHeight <= 0.0f )
		return;
	vec3_t upPos = origPos;
	upPos.z += g_settings.stepHeight;
	TraceResult upTr = TraceBox( origPos, upPos, halfExt );
	if ( upTr.startSolid || upTr.fraction <= 0.0f )
		return;

	vec3_t stepPos = upTr.endPos;
	vec3_t stepVel = origVel;
	stepVel.z = 0.0f;
	SlideMove( stepPos, stepVel, halfExt, dt, nullptr );

	vec3_t downTarget = stepPos;
	downTarget.z -= g_settings.stepHeight + 1.0f;
	TraceResult downTr = TraceBox( stepPos, downTarget, halfExt );
	if ( downTr.startSolid )
		return;

	stepPos = downTr.endPos;
	float origDistSq = ( pos.x - origPos.x ) * ( pos.x - origPos.x ) + ( pos.y - origPos.y ) * ( pos.y - origPos.y );
	float stepDistSq = ( stepPos.x - origPos.x ) * ( stepPos.x - origPos.x ) + ( stepPos.y - origPos.y ) * ( stepPos.y - origPos.y );
	if ( stepDistSq > origDistSq + 0.01f && ( !downTr.hit || downTr.hitNormal.z >= 0.7f ) )
	{
		pos = stepPos;
		vel.x = stepVel.x;
		vel.y = stepVel.y;
		if ( downTr.hit && downTr.hitNormal.z >= 0.7f )
			vel.z = 0.0f;
	}
}

void StopWalkMode()
{
	if ( !g_state.active )
		return;
	g_state.active = false;
	g_state.brushes.clear();
	if ( g_hostExt && g_hostExt->viewport->pfnSetInputTickHandler )
		g_hostExt->viewport->pfnSetInputTickHandler( nullptr, nullptr );
}

void OnWalkTick( float dt, int keyMask, void * )
{
	if ( !g_state.active || !g_hostExt )
		return;

	if ( keyMask & BJ_WALK_KEY_EXIT )
	{
		StopWalkMode();
		return;
	}

	float camPos[3] = {};
	float camAngles[3] = {};
	if ( !g_hostExt->viewport->pfnGetActiveCamera || !g_hostExt->viewport->pfnGetActiveCamera( camPos, camAngles ) )
	{
		StopWalkMode();
		return;
	}

	const float standHalfH = g_settings.standHeight * 0.5f;
	const float crouchHalfH = g_settings.crouchHeight * 0.5f;
	const float standEyeOff = g_settings.standEyeHeight - standHalfH;
	const float crouchEyeOff = g_settings.crouchEyeHeight - crouchHalfH;

	bool wantCrouch = ( keyMask & BJ_WALK_KEY_CROUCH ) != 0;
	if ( wantCrouch && !g_state.crouching )
	{
		g_state.crouching = true;
		g_state.playerCenter.z -= ( standHalfH - crouchHalfH );
	}
	else if ( !wantCrouch && g_state.crouching )
	{
		vec3_t standCenter = g_state.playerCenter;
		standCenter.z += ( standHalfH - crouchHalfH );
		TraceResult tr = TraceBox( standCenter, standCenter, vec3_t( g_settings.playerRadius, g_settings.playerRadius, standHalfH ) );
		if ( !tr.startSolid )
		{
			g_state.crouching = false;
			g_state.playerCenter = standCenter;
		}
	}

	const float halfH = g_state.crouching ? crouchHalfH : standHalfH;
	const float eyeOff = g_state.crouching ? crouchEyeOff : standEyeOff;
	const vec3_t halfExt( g_settings.playerRadius, g_settings.playerRadius, halfH );

	float yawRad = camAngles[1] * static_cast<float>( M_PI / 180.0 );
	vec3_t fwd( cosf( yawRad ), sinf( yawRad ), 0.0f );
	vec3_t right( sinf( yawRad ), -cosf( yawRad ), 0.0f );

	vec3_t wishDir( 0.0f, 0.0f, 0.0f );
	if ( keyMask & BJ_WALK_KEY_FORWARD ) wishDir = wishDir + fwd;
	if ( keyMask & BJ_WALK_KEY_BACK )    wishDir = wishDir - fwd;
	if ( keyMask & BJ_WALK_KEY_RIGHT )   wishDir = wishDir + right;
	if ( keyMask & BJ_WALK_KEY_LEFT )    wishDir = wishDir - right;
	wishDir = NormalizeSafe( wishDir );

	float maxSpeed = g_settings.walkSpeed;
	if ( g_state.crouching )
		maxSpeed = g_settings.crouchSpeed;
	else if ( keyMask & BJ_WALK_KEY_SPRINT )
		maxSpeed = g_settings.sprintSpeed;

	// Friction
	if ( g_state.onGround )
	{
		float speed2D = sqrtf( g_state.velocity.x * g_state.velocity.x + g_state.velocity.y * g_state.velocity.y );
		if ( speed2D > 0.001f )
		{
			float drop = std::max( speed2D, 80.0f ) * kFriction * dt;
			float newSpeed = std::max( 0.0f, speed2D - drop );
			float scale = newSpeed / speed2D;
			g_state.velocity.x *= scale;
			g_state.velocity.y *= scale;
		}
	}

	// Accelerate
	vec3_t wishVel = wishDir * maxSpeed;
	float accel = g_state.onGround ? kGroundAccel : kAirAccel;
	float blend = std::min( 1.0f, accel * dt );
	g_state.velocity.x += ( wishVel.x - g_state.velocity.x ) * blend;
	g_state.velocity.y += ( wishVel.y - g_state.velocity.y ) * blend;

	// Jump & Gravity
	if ( g_state.onGround && ( keyMask & BJ_WALK_KEY_JUMP ) )
	{
		g_state.velocity.z = g_settings.jumpSpeed;
		g_state.onGround = false;
	}
	else if ( !g_state.onGround )
	{
		g_state.velocity.z -= g_settings.gravity * dt;
	}

	// Move & collide
	StepSlideMove( g_state.playerCenter, g_state.velocity, halfExt, dt );

	// Ground check
	vec3_t groundEnd = g_state.playerCenter;
	groundEnd.z -= 1.25f;
	TraceResult groundTr = TraceBox( g_state.playerCenter, groundEnd, halfExt );
	if ( groundTr.hit && !groundTr.startSolid && groundTr.hitNormal.z >= 0.7f )
	{
		g_state.onGround = true;
		if ( g_state.velocity.z < 0.0f )
			g_state.velocity.z = 0.0f;
	}
	else
	{
		g_state.onGround = false;
	}

	float outPos[3] = {
		g_state.playerCenter.x,
		g_state.playerCenter.y,
		g_state.playerCenter.z + eyeOff
	};
	g_hostExt->viewport->pfnSetActiveCamera( outPos, camAngles );
}

void StartWalkMode( bool fromPlayerStart )
{
	if ( !g_hostExt || !g_hostExt->viewport->pfnSetInputTickHandler || !g_hostExt->viewport->pfnGetActiveCamera || !g_hostExt->viewport->pfnSetActiveCamera )
	{
		Dialog_MessageBox( "Walk Mode",
		                   "vpWalkMode requires BlackJack camera/walk host extensions.",
		                   MB_OK | MB_ICONWARNING );
		return;
	}

	BuildCollisionWorld();
	if ( g_state.brushes.empty() )
	{
		Dialog_MessageBox( "Walk Mode",
		                   "No solid brushes found in the current map.",
		                   MB_OK | MB_ICONINFORMATION );
		return;
	}

	float camPos[3] = {};
	float camAngles[3] = {};
	g_hostExt->viewport->pfnGetActiveCamera( camPos, camAngles );

	const float standHalfH = g_settings.standHeight * 0.5f;
	const float standEyeOff = g_settings.standEyeHeight - standHalfH;

	vec3_t startEye( camPos[0], camPos[1], camPos[2] );
	if ( fromPlayerStart )
	{
		qEntity_t *ps = Entity_FindByClassname( nullptr, "info_player_start" );
		if ( ps )
		{
			startEye = ps->m_vecOrigin + vec3_t( 0.0f, 0.0f, standEyeOff );
			camAngles[0] = 0.0f;
			camAngles[1] = ps->m_vecAngles.y;
		}
	}

	g_state.crouching = false;
	g_state.onGround = false;
	g_state.velocity = vec3_t( 0.0f, 0.0f, 0.0f );
	g_state.playerCenter = startEye - vec3_t( 0.0f, 0.0f, standEyeOff );
	DepenetrateBox( g_state.playerCenter, vec3_t( g_settings.playerRadius, g_settings.playerRadius, standHalfH ) );

	float initPos[3] = {
		g_state.playerCenter.x,
		g_state.playerCenter.y,
		g_state.playerCenter.z + standEyeOff
	};
	g_hostExt->viewport->pfnSetActiveCamera( initPos, camAngles );

	g_state.active = true;
	g_hostExt->viewport->pfnSetInputTickHandler( OnWalkTick, nullptr );
}

void ActionToggleWalkMode( int )
{
	if ( g_state.active )
		StopWalkMode();
	else
		StartWalkMode( false );
}

void ActionWalkFromPlayerStart( int )
{
	if ( g_state.active )
		StopWalkMode();
	StartWalkMode( true );
}

void OnSaveSettingsClicked()
{
	bool prevClip = g_settings.collideClip;
	g_settings.playerRadius = Dialog_QueryArgumentFloat( "playerRadius" );
	g_settings.standHeight = Dialog_QueryArgumentFloat( "standHeight" );
	g_settings.standEyeHeight = std::min( Dialog_QueryArgumentFloat( "standEyeHeight" ), g_settings.standHeight - 1.0f );
	g_settings.crouchHeight = std::min( Dialog_QueryArgumentFloat( "crouchHeight" ), g_settings.standHeight );
	g_settings.crouchEyeHeight = std::min( Dialog_QueryArgumentFloat( "crouchEyeHeight" ), g_settings.crouchHeight - 1.0f );
	g_settings.stepHeight = Dialog_QueryArgumentFloat( "stepHeight" );
	g_settings.walkSpeed = Dialog_QueryArgumentFloat( "walkSpeed" );
	g_settings.sprintSpeed = Dialog_QueryArgumentFloat( "sprintSpeed" );
	g_settings.crouchSpeed = Dialog_QueryArgumentFloat( "crouchSpeed" );
	g_settings.jumpSpeed = Dialog_QueryArgumentFloat( "jumpSpeed" );
	g_settings.gravity = Dialog_QueryArgumentFloat( "gravity" );
	g_settings.collideClip = ( Dialog_QueryArgumentInt( "collideClip" ) != 0 );
	SaveSettings();

	if ( g_state.active && prevClip != g_settings.collideClip )
		BuildCollisionWorld();

	Dialog_Printf( "Saved to vpWalkMode.ini" );
}

void OnResetSettingsClicked()
{
	bool prevClip = g_settings.collideClip;
	g_settings = WalkSettings{};
	SaveSettings();

	if ( g_hostExt )
	{
		if ( g_hostExt->ui->pfnDialogSetFloat )
		{
			g_hostExt->ui->pfnDialogSetFloat( "playerRadius", g_settings.playerRadius );
			g_hostExt->ui->pfnDialogSetFloat( "standHeight", g_settings.standHeight );
			g_hostExt->ui->pfnDialogSetFloat( "standEyeHeight", g_settings.standEyeHeight );
			g_hostExt->ui->pfnDialogSetFloat( "crouchHeight", g_settings.crouchHeight );
			g_hostExt->ui->pfnDialogSetFloat( "crouchEyeHeight", g_settings.crouchEyeHeight );
			g_hostExt->ui->pfnDialogSetFloat( "stepHeight", g_settings.stepHeight );
			g_hostExt->ui->pfnDialogSetFloat( "walkSpeed", g_settings.walkSpeed );
			g_hostExt->ui->pfnDialogSetFloat( "sprintSpeed", g_settings.sprintSpeed );
			g_hostExt->ui->pfnDialogSetFloat( "crouchSpeed", g_settings.crouchSpeed );
			g_hostExt->ui->pfnDialogSetFloat( "jumpSpeed", g_settings.jumpSpeed );
			g_hostExt->ui->pfnDialogSetFloat( "gravity", g_settings.gravity );
		}
		if ( g_hostExt->ui->pfnDialogSetInt )
			g_hostExt->ui->pfnDialogSetInt( "collideClip", g_settings.collideClip ? 1 : 0 );
	}

	if ( g_state.active && prevClip != g_settings.collideClip )
		BuildCollisionWorld();

	Dialog_Printf( "Reset to default values." );
}

void ActionWalkModeSettings( int )
{
	Dialog_Begin( "Walk Mode Settings" );
	Dialog_AddSpinBoxFloat( "playerRadius", "Player radius (half-width)", g_settings.playerRadius, 4.0f, 64.0f, 1.0f, 0 );
	Dialog_AddSpinBoxFloat( "standHeight", "Stand height", g_settings.standHeight, 16.0f, 200.0f, 2.0f, 0 );
	Dialog_AddSpinBoxFloat( "standEyeHeight", "Stand eye height (from floor)", g_settings.standEyeHeight, 8.0f, 190.0f, 2.0f, 0 );
	Dialog_AddSpinBoxFloat( "crouchHeight", "Crouch height", g_settings.crouchHeight, 12.0f, 160.0f, 2.0f, 0 );
	Dialog_AddSpinBoxFloat( "crouchEyeHeight", "Crouch eye height (from floor)", g_settings.crouchEyeHeight, 6.0f, 150.0f, 2.0f, 0 );
	Dialog_AddSpinBoxFloat( "stepHeight", "Max step height", g_settings.stepHeight, 0.0f, 64.0f, 1.0f, 0 );
	Dialog_AddSpinBoxFloat( "walkSpeed", "Walk speed (units/sec)", g_settings.walkSpeed, 20.0f, 3000.0f, 10.0f, 0 );
	Dialog_AddSpinBoxFloat( "sprintSpeed", "Sprint speed (Shift)", g_settings.sprintSpeed, 20.0f, 4000.0f, 10.0f, 0 );
	Dialog_AddSpinBoxFloat( "crouchSpeed", "Crouch speed", g_settings.crouchSpeed, 10.0f, 1500.0f, 10.0f, 0 );
	Dialog_AddSpinBoxFloat( "jumpSpeed", "Jump speed", g_settings.jumpSpeed, 0.0f, 2000.0f, 10.0f, 0 );
	Dialog_AddSpinBoxFloat( "gravity", "Gravity", g_settings.gravity, 0.0f, 4000.0f, 25.0f, 0 );
	Dialog_AddCheckBox( "collideClip", "Collide with CLIP brushes", g_settings.collideClip, 0 );
	if ( g_hostExt && g_hostExt->ui->pfnDialogAddButton )
		g_hostExt->ui->pfnDialogAddButton( "Reset to Default", OnResetSettingsClicked );
	Dialog_InitInternalCommand( "Save", OnSaveSettingsClicked );
	Dialog_End();
}

pluginActionDesc_t g_actionToggleWalk = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"WalkModeToggle",
#endif
	"&Walk Mode (Toggle)",
	"Walk around the map in the 3D viewport with simple brush collision (Esc to exit)",
	"Walk Mode",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	0,
	ActionToggleWalkMode
};

pluginActionDesc_t g_actionWalkSpawn = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"WalkModeSpawn",
#endif
	"Walk from &info_player_start",
	"Move the 3D camera to info_player_start and enter Walk Mode",
	"Walk Mode",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	1,
	ActionWalkFromPlayerStart
};

pluginActionDesc_t g_actionWalkSettings = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"WalkModeSettings",
#endif
	"Walk Mode &Settings...",
	"Configure player height, eye height, crouch, speeds, jump, gravity, and CLIP collision",
	"Walk Mode",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	2,
	ActionWalkModeSettings
};

} // namespace

} // namespace walkmode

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
	walkmode::LoadSettings();
	return 0;
}

DLL_EXPORT int vpEnumActions( pfnRegisterAction registerAction, void *pluginManager )
{
	registerAction( &walkmode::g_actionToggleWalk, pluginManager );
	registerAction( &walkmode::g_actionWalkSpawn, pluginManager );
	registerAction( &walkmode::g_actionWalkSettings, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version != BJ_HOST_EXT_VERSION || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;

	walkmode::g_hostExt = hostExt;
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kItem = {
			"vpWalkMode.toggle",
			"Walk",
			"Walk Mode (Toggle)",
			"walk",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { walkmode::ActionToggleWalkMode( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kItem );
	}
	return 0;
}
