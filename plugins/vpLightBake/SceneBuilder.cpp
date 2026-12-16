//=====================================================================================//
//
// Purpose: Scene geometry/entity collector, BVH raycaster, and luxel grid builder
//
//=====================================================================================//

#include "SceneBuilder.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "WadLoader.h"

namespace lightbake
{

namespace
{

constexpr int kMaxTotalLuxels = 2000000;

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

const char *const kUtilityTextures[] = {
	"NULL",
	"CLIP",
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

int ParseRenderModeString( const char *str )
{
	if ( !str || !*str )
		return 0;

	char *endPtr = nullptr;
	long val = strtol( str, &endPtr, 10 );
	if ( endPtr && *endPtr == '\0' )
		return static_cast<int>( val );

	if ( _stricmp( str, "normal" ) == 0 ) return 0;
	if ( _stricmp( str, "color" ) == 0 ) return 1;
	if ( _stricmp( str, "texture" ) == 0 ) return 2;
	if ( _stricmp( str, "glow" ) == 0 ) return 3;
	if ( _stricmp( str, "solid" ) == 0 ) return 4;
	if ( _stricmp( str, "additive" ) == 0 ) return 5;
	return 0;
}

bool IsLiquidTexture( const char *name )
{
	if ( !name || !*name )
		return false;
	if ( name[0] == '!' )
	{
		if ( _stricmp( name, "!water" ) == 0 || _stricmp( name, "!lava" ) == 0 || _stricmp( name, "!slime" ) == 0 )
			return true;
	}
	return _stricmp( name, "water" ) == 0 || _stricmp( name, "lava" ) == 0 || _stricmp( name, "slime" ) == 0;
}

bool IsSkyTexture( const char *name )
{
	if ( !name || !*name )
		return false;
	return _strnicmp( name, "sky", 3 ) == 0 || _strnicmp( name, "t_sky", 5 ) == 0;
}

bool IsUtilityTexture( const char *name )
{
	if ( !name || !*name || name[0] == '+' )
		return true;

	for ( int i = 0; kUtilityTextures[i]; ++i )
	{
		if ( _stricmp( name, kUtilityTextures[i] ) == 0 )
			return true;
	}
	return false;
}

bool ParseLightColorKey( const char *str, vec3_t &outRGB, float &outIntensity )
{
	outRGB = vec3_t( 255.0f, 255.0f, 255.0f );
	outIntensity = 0.0f;
	if ( !str || !*str )
		return false;

	float r = 255.0f, g = 255.0f, b = 255.0f, a = 200.0f;
	int count = sscanf( str, "%f %f %f %f", &r, &g, &b, &a );
	if ( count == 4 )
	{
		outRGB = vec3_t( r, g, b );
		outIntensity = a;
		return true;
	}
	if ( count == 3 )
	{
		outRGB = vec3_t( r, g, b );
		outIntensity = 200.0f;
		return true;
	}
	if ( count == 1 )
	{
		outIntensity = r;
		return true;
	}
	return false;
}

bool RayIntersectsAABB( const vec3_t &origin, const vec3_t &invDir, const vec3_t &bmin, const vec3_t &bmax, float maxT )
{
	float tmin = 0.0f;
	float tmax = maxT;
	for ( int axis = 0; axis < 3; ++axis )
	{
		float t1 = ( bmin[axis] - origin[axis] ) * invDir[axis];
		float t2 = ( bmax[axis] - origin[axis] ) * invDir[axis];
		if ( t1 > t2 )
			std::swap( t1, t2 );
		tmin = std::max( tmin, t1 );
		tmax = std::min( tmax, t2 );
		if ( tmin > tmax )
			return false;
	}
	return true;
}

bool RayIntersectsTriangle( const OccluderTri &tri, const vec3_t &origin, const vec3_t &dir, float maxT, float &outT )
{
	vec3_t e1 = tri.v1 - tri.v0;
	vec3_t e2 = tri.v2 - tri.v0;
	vec3_t pvec;
	CrossProduct( dir, e2, pvec );
	float det = DotProduct( e1, pvec );
	if ( det > -1e-7f && det < 1e-7f )
		return false;

	float invDet = 1.0f / det;
	vec3_t tvec = origin - tri.v0;
	float u = DotProduct( tvec, pvec ) * invDet;
	if ( u < 0.0f || u > 1.0f )
		return false;

	vec3_t qvec;
	CrossProduct( tvec, e1, qvec );
	float v = DotProduct( dir, qvec ) * invDet;
	if ( v < 0.0f || u + v > 1.0f )
		return false;

	float t = DotProduct( e2, qvec ) * invDet;
	if ( t < 0.01f || t > maxT )
		return false;

	outT = t;
	return true;
}

int BuildBVHRecursive( SceneData &scene, int start, int end )
{
	int nodeIdx = static_cast<int>( scene.bvhNodes.size() );
	scene.bvhNodes.emplace_back();

	vec3_t bmin( 1e30f, 1e30f, 1e30f );
	vec3_t bmax( -1e30f, -1e30f, -1e30f );
	for ( int i = start; i < end; ++i )
	{
		const OccluderTri &tri = scene.occluders[scene.bvhIndices[i]];
		const vec3_t pts[3] = { tri.v0, tri.v1, tri.v2 };
		for ( const auto &p : pts )
		{
			for ( int a = 0; a < 3; ++a )
			{
				bmin[a] = std::min( bmin[a], p[a] );
				bmax[a] = std::max( bmax[a], p[a] );
			}
		}
	}

	scene.bvhNodes[nodeIdx].bboxMin = bmin;
	scene.bvhNodes[nodeIdx].bboxMax = bmax;

	const int count = end - start;
	if ( count <= 4 )
	{
		scene.bvhNodes[nodeIdx].firstTri = start;
		scene.bvhNodes[nodeIdx].triCount = count;
		return nodeIdx;
	}

	vec3_t ext = bmax - bmin;
	int axis = 0;
	if ( ext.y > ext.x ) axis = 1;
	if ( ext.z > ext[axis] ) axis = 2;

	float splitVal = 0.5f * ( bmin[axis] + bmax[axis] );
	int mid = static_cast<int>( std::partition(
		scene.bvhIndices.begin() + start,
		scene.bvhIndices.begin() + end,
		[&]( int triIdx ) {
			const OccluderTri &t = scene.occluders[triIdx];
			float c = ( t.v0[axis] + t.v1[axis] + t.v2[axis] ) / 3.0f;
			return c < splitVal;
		} ) - scene.bvhIndices.begin() );

	if ( mid == start || mid == end )
		mid = start + count / 2;

	int leftIdx = BuildBVHRecursive( scene, start, mid );
	int rightIdx = BuildBVHRecursive( scene, mid, end );
	scene.bvhNodes[nodeIdx].left = leftIdx;
	scene.bvhNodes[nodeIdx].right = rightIdx;
	return nodeIdx;
}

void CollectLightsForEntity( SceneData &scene, qWorld_t *world, qEntity_t *ent )
{
	if ( !ent || !ent->m_className )
		return;

	bool isSpot = _stricmp( ent->m_className, "light_spot" ) == 0;
	bool isEnv = _stricmp( ent->m_className, "light_environment" ) == 0;
	bool isPoint = _stricmp( ent->m_className, "light" ) == 0;
	if ( !isSpot && !isEnv && !isPoint )
		return;

	vec3_t origin = ent->m_vecOrigin;
	if ( const char *orgStr = GetEntityKeyValue( ent, "origin" ) )
		sscanf( orgStr, "%f %f %f", &origin.x, &origin.y, &origin.z );
	else if ( const char *orgStr2 = GetEntityKeyValue( ent, "_origin" ) )
		sscanf( orgStr2, "%f %f %f", &origin.x, &origin.y, &origin.z );

	vec3_t rawRGB;
	float intensity = 0.0f;
	if ( !ParseLightColorKey( GetEntityKeyValue( ent, "_light" ), rawRGB, intensity ) || intensity <= 0.0f )
		return;
	if ( rawRGB.x <= 0.0f && rawRGB.y <= 0.0f && rawRGB.z <= 0.0f )
		return;

	vec3_t angles = ent->m_vecAngles;
	const char *angStr = GetEntityKeyValue( ent, "angles" );
	if ( !angStr )
		angStr = GetEntityKeyValue( ent, "angle" );
	if ( angStr )
	{
		float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f;
		int parsed = sscanf( angStr, "%f %f %f", &a0, &a1, &a2 );
		if ( parsed == 1 )
			angles = vec3_t( 0.0f, a0, 0.0f );
		else if ( parsed >= 2 )
			angles = vec3_t( a0, a1, a2 );
	}
	if ( const char *pitchStr = GetEntityKeyValue( ent, "pitch" ) )
		angles.x = static_cast<float>( atof( pitchStr ) );

	float norm = intensity / 255.0f;
	if ( isEnv )
	{
		vec3_t sunDir;
		DirectionFromAngles( angles, sunDir );
		sunDir = VecSafeNormalize( sunDir );

		scene.sky.enabled = true;
		scene.sky.sunColor = Color3( rawRGB.x * norm, rawRGB.y * norm, rawRGB.z * norm );
		scene.sky.sunDir = sunDir;

		vec3_t diffRGB;
		float diffIntensity = 0.0f;
		if ( ParseLightColorKey( GetEntityKeyValue( ent, "_diffuse_light" ), diffRGB, diffIntensity ) && diffIntensity > 0.0f )
		{
			float dn = diffIntensity / 255.0f;
			scene.sky.diffuseColor = Color3( diffRGB.x * dn, diffRGB.y * dn, diffRGB.z * dn );
		}
		else
		{
			scene.sky.diffuseColor = scene.sky.sunColor;
		}
		return;
	}

	PointLight light;
	light.origin = origin;
	Color3 scaled( rawRGB.x * norm, rawRGB.y * norm, rawRGB.z * norm );
	float maxC = std::max( { scaled.r, scaled.g, scaled.b } );
	float powerFactor = ( maxC * maxC ) / 10.0f;
	if ( powerFactor > 0.0f )
		light.color = scaled * powerFactor;
	else
		light.color = scaled;

	if ( const char *distStr = GetEntityKeyValue( ent, "_distance" ) )
		light.distance = static_cast<float>( atof( distStr ) );
	if ( const char *falloffStr = GetEntityKeyValue( ent, "_falloff" ) )
	{
		int f = atoi( falloffStr );
		// In hlrad / pxrad, _falloff 0 (default) and 2/3 use inverse-square; 1 is linear (1/d).
		light.falloffMode = ( f == 1 ) ? 1 : 3;
	}
	if ( const char *fadeStr = GetEntityKeyValue( ent, "_fade" ) )
	{
		float fade = static_cast<float>( atof( fadeStr ) );
		if ( fade > 0.01f )
			light.color = light.color * ( 1.0f / fade );
	}

	light.isSpot = isSpot;
	if ( isSpot )
	{
		float innerDeg = 30.0f;
		float outerDeg = 45.0f;
		if ( const char *c1 = GetEntityKeyValue( ent, "_cone" ) )
			innerDeg = static_cast<float>( atof( c1 ) );
		if ( const char *c2 = GetEntityKeyValue( ent, "_cone2" ) )
			outerDeg = static_cast<float>( atof( c2 ) );
		if ( outerDeg < innerDeg )
			std::swap( innerDeg, outerDeg );

		if ( const char *skyKey = GetEntityKeyValue( ent, "_sky" ) )
		{
			if ( atoi( skyKey ) != 0 )
			{
				++scene.skyLightCount;
				return;
			}
		}

		bool aimedByTarget = false;
		if ( const char *target = GetEntityKeyValue( ent, "target" ); target && *target && world )
		{
			for ( qEntity_t *tEnt = world->m_entityList; tEnt; tEnt = tEnt->next )
			{
				if ( tEnt->m_targetName && _stricmp( tEnt->m_targetName, target ) == 0 )
				{
					light.dir = VecSafeNormalize( tEnt->m_vecOrigin - origin );
					aimedByTarget = true;
					break;
				}
			}
		}
		if ( !aimedByTarget )
		{
			vec3_t dir;
			DirectionFromAngles( angles, dir );
			light.dir = VecSafeNormalize( dir );
		}

		light.coneInnerCos = cosf( innerDeg * static_cast<float>( M_PI / 180.0 ) );
		light.coneOuterCos = cosf( outerDeg * static_cast<float>( M_PI / 180.0 ) );
	}

	scene.pointLights.push_back( light );
}

void CollectLightSurfaceRule( SceneData &scene, qEntity_t *ent )
{
	if ( !ent || !ent->m_className || _stricmp( ent->m_className, "light_surface" ) != 0 )
		return;

	LightSurfaceRule rule;
	if ( const char *v = GetEntityKeyValue( ent, "_tex" ) )
		strncpy( rule.texName, v, sizeof( rule.texName ) - 1 );
	if ( const char *v = GetEntityKeyValue( ent, "_fclass" ) )
		strncpy( rule.entityClass, v, sizeof( rule.entityClass ) - 1 );
	if ( const char *v = GetEntityKeyValue( ent, "_fname" ) )
		strncpy( rule.entityName, v, sizeof( rule.entityName ) - 1 );

	vec3_t rgb;
	float intensity = 0.0f;
	ParseLightColorKey( GetEntityKeyValue( ent, "_light" ), rgb, intensity );
	float n = intensity / 255.0f;
	rule.light = Color3( rgb.x * n, rgb.y * n, rgb.z * n );

	if ( const char *v = GetEntityKeyValue( ent, "_scale" ) )
		rule.scale = static_cast<float>( atof( v ) );

	vec3_t trgb;
	float tint = 0.0f;
	if ( ParseLightColorKey( GetEntityKeyValue( ent, "_texcolor" ), trgb, tint ) )
	{
		float tn = tint / 255.0f;
		rule.hasTexColor = true;
		rule.texColor = Color3( trgb.x * tn, trgb.y * tn, trgb.z * tn );
	}

	float c1 = 0.0f, c2 = 0.0f;
	if ( const char *v = GetEntityKeyValue( ent, "_cone" ) ) c1 = static_cast<float>( atof( v ) );
	if ( const char *v = GetEntityKeyValue( ent, "_cone2" ) ) c2 = static_cast<float>( atof( v ) );
	if ( c2 < c1 ) std::swap( c1, c2 );
	if ( c1 > 0.0f && c1 < 90.0f ) rule.coneInnerCos = cosf( c1 * static_cast<float>( M_PI / 180.0 ) );
	if ( c2 > 0.0f && c2 < 90.0f ) rule.coneOuterCos = cosf( c2 * static_cast<float>( M_PI / 180.0 ) );
	if ( const char *v = GetEntityKeyValue( ent, "_frange" ) )
		rule.maxRange = static_cast<float>( atof( v ) );

	scene.surfaceRules.push_back( rule );
}

void ExtractFaceGeometry( SceneData &scene, qEntity_t *ent, qBrush_t *brush, qFace_t *face, int &debugEntLogCount, int &debugSkipLogCount, int &debugUnlitLogCount )
{
	if ( !face || !face->m_vertices || face->m_vertexCount < 3 )
		return;

	BakedFace bf;
	bf.face = face;
	bf.brush = brush;
	bf.entity = ent;
	bf.editorFaceId = face->m_editorId;
	bf.editorBrushId = brush->m_editorId;
	bf.editorEntityId = ent->m_editorId;
	bf.normal = VecSafeNormalize( face->m_plane.normal );
	bf.planeDist = face->m_plane.dist;

	strncpy( bf.textureName, face->m_texDef.m_textureName, sizeof( bf.textureName ) - 1 );
	char origName[260] = {};
	if ( ParseBakedTextureName( bf.textureName, origName, sizeof( origName ) ) )
	{
		LogLine( "geometry: face '%s' carried a baked name, using '%s'", bf.textureName, origName );
		memset( bf.textureName, 0, sizeof( bf.textureName ) );
		strncpy( bf.textureName, origName, sizeof( bf.textureName ) - 1 );
	}

	uint32_t matType = face->m_shaderInfo ? static_cast<uint32_t>( face->m_shaderInfo->m_materialType ) : 0u;
	bf.isSky = IsSkyTexture( bf.textureName ) || ( ( matType & MAT_SKY ) != 0 );
	bf.isLiquid = IsLiquidTexture( bf.textureName ) || ( ( matType & MAT_LIQUID ) != 0 );
	bool isUtil = IsUtilityTexture( bf.textureName ) || ( ( matType & ( MAT_NULL | MAT_CLIP | MAT_HINT | MAT_TRIGGER | MAT_UTILITY ) ) != 0 );
	bool entSkip = IsNonSolidEntity( ent );

	bf.castsShadow = !isUtil && !bf.isLiquid && !entSkip;
	bf.isLit = !isUtil && !bf.isSky && !entSkip;

	if ( !bf.isLit )
	{
		if ( bf.isSky )
			++scene.skyFaceCount;
		if ( entSkip && debugSkipLogCount < 8 )
		{
			++debugSkipLogCount;
			LogLine( "geometry: face '%s' of '%s' skipped (non solid / transparent, rendermode=%d)",
			         bf.textureName, ent->m_className ? ent->m_className : "?", ent->m_renderMode.m_renderMode );
		}
		else if ( debugUnlitLogCount < 10 )
		{
			++debugUnlitLogCount;
			LogLine( "geometry: face '%s' not lit (utility=%d sky=%d)", bf.textureName, isUtil ? 1 : 0, bf.isSky ? 1 : 0 );
		}
	}

	const DecodedWadTexture *wadTex = GetWadCache().FindOrDecode( bf.textureName );
	Color3 matLumaAvg;
	const DecodedWadTexture *matTex = GetExtTextureCache().FindOrDecodeMatDiffuse( bf.textureName, wadTex == nullptr, &matLumaAvg );
	const DecodedWadTexture *albedoTex = matTex ? matTex : wadTex;

	if ( wadTex && wadTex->width > 0 && wadTex->height > 0 )
	{
		bf.texWidth = wadTex->width;
		bf.texHeight = wadTex->height;
	}
	else if ( matTex && matTex->width > 0 && matTex->height > 0 )
	{
		bf.texWidth = matTex->width;
		bf.texHeight = matTex->height;
	}

	if ( albedoTex && !albedoTex->rgb.empty() )
	{
		double r = 0.0, g = 0.0, b = 0.0;
		const size_t nPix = albedoTex->rgb.size() / 3;
		for ( size_t i = 0; i < nPix; ++i )
		{
			r += albedoTex->rgb[i * 3 + 0];
			g += albedoTex->rgb[i * 3 + 1];
			b += albedoTex->rgb[i * 3 + 2];
		}
		if ( nPix > 0 )
		{
			bf.albedo.r = static_cast<float>( ( r / nPix ) / 255.0 );
			bf.albedo.g = static_cast<float>( ( g / nPix ) / 255.0 );
			bf.albedo.b = static_cast<float>( ( b / nPix ) / 255.0 );
		}
	}

	if ( matLumaAvg.r > 0.015f || matLumaAvg.g > 0.015f || matLumaAvg.b > 0.015f )
	{
		bf.hasMatLuma = true;
		bf.matLumaEmission = matLumaAvg;
	}

	BuildTangentFrame( bf.normal, bf.tangentU, bf.tangentV );

	const int vc = face->m_vertexCount;
	bf.polyVerts.resize( vc );
	bf.polyUVs.resize( vc );
	bf.minS = 1e30f; bf.minT = 1e30f;
	bf.maxS = -1e30f; bf.maxT = -1e30f;
	float uMin = 1e30f, uMax = -1e30f, vMin = 1e30f, vMax = -1e30f;

	for ( int i = 0; i < vc; ++i )
	{
		const qVertex_t &qv = face->m_vertices[i];
		bf.polyVerts[i] = qv.coords;
		bf.polyUVs[i] = vec2_t( qv.uv.x, qv.uv.y );

		float s = DotProduct( qv.coords, bf.tangentU );
		float t = DotProduct( qv.coords, bf.tangentV );
		bf.minS = std::min( bf.minS, s );
		bf.minT = std::min( bf.minT, t );
		bf.maxS = std::max( bf.maxS, s );
		bf.maxT = std::max( bf.maxT, t );

		uMin = std::min( uMin, qv.uv.x );
		uMax = std::max( uMax, qv.uv.x );
		vMin = std::min( vMin, qv.uv.y );
		vMax = std::max( vMax, qv.uv.y );
	}

	if ( ( uMax - uMin ) < 0.001f && ( vMax - vMin ) < 0.001f )
	{
		float sx = ( face->m_texDef.m_scale.x != 0.0f ) ? face->m_texDef.m_scale.x : 1.0f;
		float sy = ( face->m_texDef.m_scale.y != 0.0f ) ? face->m_texDef.m_scale.y : 1.0f;
		for ( int i = 0; i < vc; ++i )
		{
			const vec3_t &p = bf.polyVerts[i];
			float uVal = ( p.x * face->m_texDef.m_UAxis.x + p.y * face->m_texDef.m_UAxis.y + p.z * face->m_texDef.m_UAxis.z ) / sx + face->m_texDef.m_UAxis.w;
			float vVal = ( p.x * face->m_texDef.m_VAxis.x + p.y * face->m_texDef.m_VAxis.y + p.z * face->m_texDef.m_VAxis.z ) / sy + face->m_texDef.m_VAxis.w;
			bf.polyUVs[i] = vec2_t( uVal, vVal );
		}
	}

	double sumSS = 0.0, sumST = 0.0, sumTT = 0.0;
	double sumSU = 0.0, sumTU = 0.0, sumSV = 0.0, sumTV = 0.0;
	const vec3_t &v0 = bf.polyVerts[0];
	const vec2_t &uv0 = bf.polyUVs[0];
	for ( int i = 1; i < vc; ++i )
	{
		vec3_t dp = bf.polyVerts[i] - v0;
		float ds = DotProduct( dp, bf.tangentU );
		float dt = DotProduct( dp, bf.tangentV );
		double du = bf.polyUVs[i].x - uv0.x;
		double dv = bf.polyUVs[i].y - uv0.y;
		sumSS += ds * ds;
		sumST += ds * dt;
		sumTT += dt * dt;
		sumSU += ds * du;
		sumTU += dt * du;
		sumSV += ds * dv;
		sumTV += dt * dv;
	}

	float s0 = DotProduct( v0, bf.tangentU );
	float t0 = DotProduct( v0, bf.tangentV );
	double det = sumSS * sumTT - sumST * sumST;
	if ( fabs( det ) <= 1e-6 )
	{
		bf.gradU_S = 1.0f; bf.gradU_T = 0.0f;
		bf.gradV_S = 0.0f; bf.gradV_T = 1.0f;
		bf.uvOffsetU = -bf.minS;
		bf.uvOffsetV = -bf.minT;
	}
	else
	{
		double invDet = 1.0 / det;
		bf.gradU_S = static_cast<float>( ( sumSU * sumTT - sumTU * sumST ) * invDet );
		bf.gradU_T = static_cast<float>( ( sumTU * sumSS - sumSU * sumST ) * invDet );
		bf.gradV_S = static_cast<float>( ( sumSV * sumTT - sumTV * sumST ) * invDet );
		bf.gradV_T = static_cast<float>( ( sumTV * sumSS - sumSV * sumST ) * invDet );
		bf.uvOffsetU = uv0.x - s0 * bf.gradU_S - t0 * bf.gradU_T;
		bf.uvOffsetV = uv0.y - s0 * bf.gradV_S - t0 * bf.gradV_T;
	}

	float sx = ( face->m_texDef.m_scale.x != 0.0f ) ? face->m_texDef.m_scale.x : 1.0f;
	float sy = ( face->m_texDef.m_scale.y != 0.0f ) ? face->m_texDef.m_scale.y : 1.0f;
	float magU = sqrtf( bf.gradU_S * bf.gradU_S + bf.gradU_T * bf.gradU_T );
	float magV = sqrtf( bf.gradV_S * bf.gradV_S + bf.gradV_T * bf.gradV_T );
	float mulU = ( bf.texWidth > 0 && fabsf( bf.texWidth * magU - 1.0f / sx ) < fabsf( magU - 1.0f / sx ) ) ? static_cast<float>( bf.texWidth ) : 1.0f;
	float mulV = ( bf.texHeight > 0 && fabsf( bf.texHeight * magV - 1.0f / sy ) < fabsf( magV - 1.0f / sy ) ) ? static_cast<float>( bf.texHeight ) : 1.0f;
	if ( mulU != 1.0f || mulV != 1.0f )
	{
		bf.gradU_S *= mulU; bf.gradU_T *= mulU; bf.uvOffsetU *= mulU;
		bf.gradV_S *= mulV; bf.gradV_T *= mulV; bf.uvOffsetV *= mulV;
	}

	if ( bf.isLit )
		++scene.litFaceCount;
	scene.faces.push_back( std::move( bf ) );
	(void)debugEntLogCount;
}

} // namespace

const char *GetEntityKeyValue( const qEntity_t *ent, const char *key )
{
	if ( !ent || !key )
		return nullptr;
	for ( epair_t *ep = ent->epairs; ep; ep = ep->next )
	{
		if ( ep->key && ep->value && _stricmp( ep->key, key ) == 0 )
			return ep->value;
	}
	return nullptr;
}

bool IsNonSolidEntity( const qEntity_t *ent )
{
	if ( !ent || !ent->m_className || !*ent->m_className )
		return false;

	if ( _stricmp( ent->m_className, "worldspawn" ) == 0 )
		return false;

	for ( int i = 0; kNonSolidEntities[i]; ++i )
	{
		if ( _stricmp( ent->m_className, kNonSolidEntities[i] ) == 0 )
			return true;
	}

	if ( _strnicmp( ent->m_className, "trigger_", 8 ) == 0 )
		return true;

	if ( const char *lf = GetEntityKeyValue( ent, "zhlt_lightflags" ) )
	{
		if ( ( atoi( lf ) & 8 ) != 0 )
			return true;
	}

	int rm = ent->m_renderMode.m_renderMode;
	if ( const char *rmStr = GetEntityKeyValue( ent, "rendermode" ) )
	{
		int parsed = ParseRenderModeString( rmStr );
		if ( parsed != 0 )
			rm = parsed;
	}

	if ( rm == 3 || rm == 5 ) // kRenderGlow / kRenderTransAdd
		return true;

	int amt = ent->m_renderMode.m_renderColor.a;
	if ( const char *amtStr = GetEntityKeyValue( ent, "renderamt" ) )
	{
		int parsed = atoi( amtStr );
		if ( parsed > 0 )
			amt = parsed;
	}

	return ( amt >= 1 && amt <= 254 );
}

bool BuildSceneFromWorld( SceneData &scene, qWorld_t *world )
{
	scene = SceneData{};
	if ( !world )
		return false;

	int debugEntLog = 0;
	int debugSkipLog = 0;
	int debugUnlitLog = 0;

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		CollectLightsForEntity( scene, world, ent );
		CollectLightSurfaceRule( scene, ent );

		if ( ent->m_brushList && debugEntLog < 200 )
		{
			++debugEntLog;
			LogLine( "entity: '%s' renderMode=%d renderFlags=0x%x alpha=%d fx=%d keyMode='%s' keyAmt='%s' skip=%d",
			         ent->m_className ? ent->m_className : "?",
			         ent->m_renderMode.m_renderMode,
			         ent->m_renderMode.m_renderFlags,
			         static_cast<int>( ent->m_renderMode.m_renderColor.a ),
			         ent->m_renderMode.m_renderFx,
			         GetEntityKeyValue( ent, "rendermode" ) ? GetEntityKeyValue( ent, "rendermode" ) : "",
			         GetEntityKeyValue( ent, "renderamt" ) ? GetEntityKeyValue( ent, "renderamt" ) : "",
			         IsNonSolidEntity( ent ) ? 1 : 0 );
		}

		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				ExtractFaceGeometry( scene, ent, brush, face, debugEntLog, debugSkipLog, debugUnlitLog );
			}
		}
	}

	for ( size_t fi = 0; fi < scene.faces.size(); ++fi )
	{
		const BakedFace &bf = scene.faces[fi];
		if ( !bf.castsShadow || bf.polyVerts.size() < 3 )
			continue;

		for ( size_t k = 2; k < bf.polyVerts.size(); ++k )
		{
			OccluderTri tri;
			tri.v0 = bf.polyVerts[0];
			tri.v1 = bf.polyVerts[k - 1];
			tri.v2 = bf.polyVerts[k];
			tri.normal = bf.normal;
			tri.dist = bf.planeDist;
			tri.faceIndex = static_cast<int>( fi );
			scene.occluders.push_back( tri );
		}
	}

	BuildBVH( scene );
	return scene.litFaceCount > 0;
}

void GenerateTexLightEmitters( SceneData &scene, int chop )
{
	scene.surfaceEmitters.clear();
	scene.texLightFaceCount = 0;

	float emitterStep = static_cast<float>( std::max( 4, chop ) );
	const TexLightCatalog &catalog = GetTexLightCatalog();

	for ( auto &face : scene.faces )
	{
		if ( !face.isLit || face.isSky || face.polyVerts.size() < 3 )
			continue;

		bool matched = false;
		bool scalar = false;
		Color3 emitColor;
		float scale = 1.0f;
		float coneInner = 0.0f, coneOuter = 0.0f, maxRange = 0.0f;

		for ( const auto &rule : scene.surfaceRules )
		{
			if ( rule.texName[0] && _stricmp( rule.texName, face.textureName ) != 0 )
				continue;
			if ( rule.entityClass[0] && ( !face.entity || !face.entity->m_className || _stricmp( rule.entityClass, face.entity->m_className ) != 0 ) )
				continue;
			if ( rule.entityName[0] && ( !face.entity || !face.entity->m_targetName || _stricmp( rule.entityName, face.entity->m_targetName ) != 0 ) )
				continue;

			emitColor = rule.hasTexColor ? rule.texColor : rule.light;
			scale = rule.scale;
			coneInner = rule.coneInnerCos;
			coneOuter = rule.coneOuterCos;
			maxRange = rule.maxRange;
			scalar = false;
			matched = true;
			break;
		}

		bool fromLuma = false;
		if ( !matched )
			matched = catalog.Lookup( face.textureName, emitColor, scalar );

		if ( !matched && face.hasMatLuma )
		{
			emitColor = face.matLumaEmission;
			scale = 1.5f;
			scalar = false;
			matched = true;
			fromLuma = true;
		}

		if ( !matched || scale <= 0.0f )
			continue;

		Color3 radColor = fromLuma
			? Color3( emitColor.r * scale, emitColor.g * scale, emitColor.b * scale )
			: ( scalar
				? Color3( face.albedo.r * emitColor.r * scale, face.albedo.g * emitColor.r * scale, face.albedo.b * emitColor.r * scale )
				: Color3( face.albedo.r * emitColor.r * scale, face.albedo.g * emitColor.g * scale, face.albedo.b * emitColor.b * scale ) );

		if ( radColor.r <= 0.0f && radColor.g <= 0.0f && radColor.b <= 0.0f )
			continue;

		face.isTexLight = true;
		face.emission = radColor;
		++scene.texLightFaceCount;

		float spanS = face.maxS - face.minS;
		float spanT = face.maxT - face.minT;
		if ( spanS < 1.0f || spanT < 1.0f )
			continue;

		int nx = std::clamp( static_cast<int>( ceilf( spanS / emitterStep ) ), 1, 8 );
		int ny = std::clamp( static_cast<int>( ceilf( spanT / emitterStep ) ), 1, 8 );
		while ( nx * ny > 16 )
		{
			if ( ny > nx ) ny = std::max( 1, ny / 2 );
			else nx = std::max( 1, nx / 2 );
		}

		float stepS = spanS / nx;
		float stepT = spanT / ny;
		float patchArea = stepS * stepT;
		float invPi = 1.0f / static_cast<float>( M_PI );
		Color3 surfFlux = radColor * ( patchArea * invPi * 20.0f );
		float maxFlux = std::max( { surfFlux.r, surfFlux.g, surfFlux.b } );
		float rangeSq = std::min( 67108864.0f, std::max( 0.0f, maxFlux ) );

		const vec3_t &v0 = face.polyVerts[0];
		float s0 = DotProduct( v0, face.tangentU );
		float t0 = DotProduct( v0, face.tangentV );

		for ( int iy = 0; iy < ny; ++iy )
		{
			float ptT = face.minT + ( iy + 0.5f ) * stepT;
			float dT = ptT - t0;
			for ( int ix = 0; ix < nx; ++ix )
			{
				float ptS = face.minS + ( ix + 0.5f ) * stepS;
				float dS = ptS - s0;
				vec3_t pt = v0 + face.tangentU * dS + face.tangentV * dT;
				float dist = DotProduct( face.normal, pt ) - face.planeDist;
				vec3_t onPlane = pt - face.normal * dist + face.normal;

				SurfaceEmitter em;
				em.pos = onPlane;
				em.normal = face.normal;
				em.color = radColor * invPi;
				em.area = patchArea;
				em.coneInnerCos = coneInner;
				em.coneOuterCos = coneOuter;
				em.maxRange = maxRange;
				em.maxRangeSq = rangeSq;
				scene.surfaceEmitters.push_back( em );
			}
		}
	}

	if ( scene.texLightFaceCount > 0 )
		LogLine( "texlights: %d emitting faces, %d emitters", scene.texLightFaceCount, static_cast<int>( scene.surfaceEmitters.size() ) );
}

void BuildLightmapSamples( SceneData &scene, int requestedChop )
{
	int chop = ( requestedChop > 0 ) ? requestedChop : 16;
	for ( int attempt = 0; attempt < 8; ++attempt )
	{
		int64_t total = 0;
		float fChop = static_cast<float>( chop );
		for ( auto &face : scene.faces )
		{
			face.lmChop = fChop;
			if ( !face.isLit )
			{
				face.lmWidth = 0;
				face.lmHeight = 0;
				continue;
			}

			float faceChop = fChop;
			float oS = floorf( face.minS / faceChop );
			float oT = floorf( face.minT / faceChop );
			face.lmOriginS = oS * faceChop;
			face.lmOriginT = oT * faceChop;
			int rawW = static_cast<int>( floorf( ( face.maxS - face.lmOriginS ) / faceChop ) ) + 1;
			int rawH = static_cast<int>( floorf( ( face.maxT - face.lmOriginT ) / faceChop ) ) + 1;
			if ( rawW > 256 || rawH > 256 )
			{
				float needS = ( rawW > 256 ) ? ( face.maxS - face.minS ) / 254.0f : faceChop;
				float needT = ( rawH > 256 ) ? ( face.maxT - face.minT ) / 254.0f : faceChop;
				faceChop = std::max( { fChop, needS, needT } );
				face.lmChop = faceChop;
				face.lmOriginS = floorf( face.minS / faceChop ) * faceChop;
				face.lmOriginT = floorf( face.minT / faceChop ) * faceChop;
			}
			int w = std::clamp( static_cast<int>( floorf( ( face.maxS - face.lmOriginS ) / faceChop ) ) + 1, 2, 256 );
			int h = std::clamp( static_cast<int>( floorf( ( face.maxT - face.lmOriginT ) / faceChop ) ) + 1, 2, 256 );
			face.lmWidth = w;
			face.lmHeight = h;
			total += static_cast<int64_t>( w ) * h;
		}

		if ( total <= kMaxTotalLuxels || chop >= 256 )
			break;

		LogLine( "geometry: %lld luxels is too many, chop raised to %d", static_cast<long long>( total ), chop * 2 );
		chop *= 2;
	}

	scene.totalLuxels = 0;
	for ( auto &face : scene.faces )
	{
		if ( !face.isLit || face.lmWidth <= 0 || face.lmHeight <= 0 )
			continue;

		const size_t count = static_cast<size_t>( face.lmWidth ) * face.lmHeight;
		face.samplePositions.resize( count );
		face.directLight.assign( count, Color3{} );
		face.totalLight.assign( count, Color3{} );

		const vec3_t &v0 = face.polyVerts[0];
		float s0 = DotProduct( v0, face.tangentU );
		float t0 = DotProduct( v0, face.tangentV );
		float step = face.lmChop;

		const size_t nPoly = face.polyVerts.size();
		std::vector<vec2_t> poly2D( nPoly );
		float cS = 0.0f, cT = 0.0f;
		for ( size_t k = 0; k < nPoly; ++k )
		{
			poly2D[k].x = DotProduct( face.polyVerts[k], face.tangentU );
			poly2D[k].y = DotProduct( face.polyVerts[k], face.tangentV );
			cS += poly2D[k].x;
			cT += poly2D[k].y;
		}
		if ( nPoly > 0 )
		{
			cS /= static_cast<float>( nPoly );
			cT /= static_cast<float>( nPoly );
		}

		size_t outIdx = 0;
		for ( int iy = 0; iy < face.lmHeight; ++iy )
		{
			float pT = iy * step + face.lmOriginT;
			for ( int ix = 0; ix < face.lmWidth; ++ix )
			{
				float pS = ix * step + face.lmOriginS;

				if ( nPoly >= 3 )
				{
					bool inside = true;
					for ( size_t k = 0; k < nPoly; ++k )
					{
						const vec2_t &a = poly2D[k];
						const vec2_t &b = poly2D[( k + 1 ) % nPoly];
						float ex = b.x - a.x;
						float ey = b.y - a.y;
						float sideC = ex * ( cT - a.y ) - ey * ( cS - a.x );
						float sideP = ex * ( pT - a.y ) - ey * ( pS - a.x );
						if ( sideC * sideP < -1e-4f )
						{
							inside = false;
							break;
						}
					}

					if ( !inside )
					{
						float bestDistSq = 1e30f;
						float bestS = pS, bestT = pT;
						for ( size_t k = 0; k < nPoly; ++k )
						{
							const vec2_t &a = poly2D[k];
							const vec2_t &b = poly2D[( k + 1 ) % nPoly];
							float ex = b.x - a.x;
							float ey = b.y - a.y;
							float lenSq = ex * ex + ey * ey;
							float u = ( lenSq > 1e-8f ) ? std::clamp( ( ( pS - a.x ) * ex + ( pT - a.y ) * ey ) / lenSq, 0.0f, 1.0f ) : 0.0f;
							float qx = a.x + ex * u;
							float qy = a.y + ey * u;
							float dx = pS - qx;
							float dy = pT - qy;
							float d2 = dx * dx + dy * dy;
							if ( d2 < bestDistSq )
							{
								bestDistSq = d2;
								bestS = qx;
								bestT = qy;
							}
						}
						float toCx = cS - bestS;
						float toCy = cT - bestT;
						float toCLen = sqrtf( toCx * toCx + toCy * toCy );
						if ( toCLen > 1e-4f )
						{
							float nudge = std::min( 0.25f, toCLen * 0.5f );
							bestS += ( toCx / toCLen ) * nudge;
							bestT += ( toCy / toCLen ) * nudge;
						}
						pS = bestS;
						pT = bestT;
					}
				}

				float dS = pS - s0;
				float dT = pT - t0;
				vec3_t pt = v0 + face.tangentU * dS + face.tangentV * dT;
				float planeOff = DotProduct( face.normal, pt ) - face.planeDist;
				face.samplePositions[outIdx++] = pt - face.normal * planeOff;
			}
		}

		scene.totalLuxels += static_cast<int>( count );
	}
}

void BuildBVH( SceneData &scene )
{
	scene.bvhNodes.clear();
	scene.bvhIndices.resize( scene.occluders.size() );
	for ( size_t i = 0; i < scene.bvhIndices.size(); ++i )
		scene.bvhIndices[i] = static_cast<int>( i );

	if ( !scene.occluders.empty() )
	{
		scene.bvhNodes.reserve( scene.occluders.size() * 2 );
		BuildBVHRecursive( scene, 0, static_cast<int>( scene.occluders.size() ) );
	}
}

float RaycastBVH( const SceneData &scene, const vec3_t &origin, const vec3_t &dir, float maxDist, int *outTriIndex )
{
	if ( outTriIndex )
		*outTriIndex = -1;
	if ( scene.bvhNodes.empty() || scene.occluders.empty() )
		return -1.0f;

	float bestT = -1.0f;
	float effectiveMax = ( maxDist > 0.0f ) ? maxDist : 1e30f;

	vec3_t invDir(
		( fabsf( dir.x ) >= 1e-9f ) ? ( 1.0f / dir.x ) : 1e30f,
		( fabsf( dir.y ) >= 1e-9f ) ? ( 1.0f / dir.y ) : 1e30f,
		( fabsf( dir.z ) >= 1e-9f ) ? ( 1.0f / dir.z ) : 1e30f );

	int stack[128];
	int sp = 1;
	stack[0] = 0;

	while ( sp > 0 )
	{
		int nodeIdx = stack[--sp];
		const BVHNode &node = scene.bvhNodes[nodeIdx];
		float curMax = ( bestT > 0.0f ) ? bestT : effectiveMax;
		if ( !RayIntersectsAABB( origin, invDir, node.bboxMin, node.bboxMax, curMax ) )
			continue;

		if ( node.triCount > 0 )
		{
			for ( int i = 0; i < node.triCount; ++i )
			{
				int triIdx = scene.bvhIndices[node.firstTri + i];
				float hitT = 0.0f;
				float triMax = ( bestT > 0.0f ) ? bestT : effectiveMax;
				if ( RayIntersectsTriangle( scene.occluders[triIdx], origin, dir, triMax, hitT ) )
				{
					bestT = hitT;
					if ( outTriIndex )
						*outTriIndex = triIdx;
				}
			}
		}
		else
		{
			if ( sp + 2 < 128 )
			{
				if ( node.left >= 0 ) stack[sp++] = node.left;
				if ( node.right >= 0 ) stack[sp++] = node.right;
			}
		}
	}

	return bestT;
}

bool IsSegmentUnoccluded( const SceneData &scene, const vec3_t &from, const vec3_t &normal, const vec3_t &to )
{
	vec3_t delta = to - from;
	float dist = VecLength( delta );
	if ( dist <= 0.75f )
		return true;

	vec3_t dir = delta * ( 1.0f / ( dist + FLT_EPSILON ) );
	vec3_t origin = from + normal * 0.75f;
	float hitT = RaycastBVH( scene, origin, dir, dist );
	return hitT <= 0.0f;
}

void SampleFaceLightGrid( const BakedFace &face, const std::vector<Color3> &grid, const vec3_t &worldPos, Color3 &outColor )
{
	if ( face.lmWidth <= 0 || face.lmHeight <= 0 || grid.empty() )
	{
		outColor = Color3{};
		return;
	}

	float u = std::clamp( ( DotProduct( worldPos, face.tangentU ) - face.lmOriginS ) / face.lmChop, 0.0f, static_cast<float>( face.lmWidth - 1 ) );
	float v = std::clamp( ( DotProduct( worldPos, face.tangentV ) - face.lmOriginT ) / face.lmChop, 0.0f, static_cast<float>( face.lmHeight - 1 ) );

	int x0 = static_cast<int>( floorf( u ) );
	int y0 = static_cast<int>( floorf( v ) );
	int x1 = std::min( x0 + 1, face.lmWidth - 1 );
	int y1 = std::min( y0 + 1, face.lmHeight - 1 );

	float fx = u - x0;
	float fy = v - y0;
	float wx0 = 1.0f - fx;
	float wy0 = 1.0f - fy;

	const Color3 &c00 = grid[static_cast<size_t>( y0 ) * face.lmWidth + x0];
	const Color3 &c10 = grid[static_cast<size_t>( y0 ) * face.lmWidth + x1];
	const Color3 &c01 = grid[static_cast<size_t>( y1 ) * face.lmWidth + x0];
	const Color3 &c11 = grid[static_cast<size_t>( y1 ) * face.lmWidth + x1];

	outColor = ( c00 * wx0 + c10 * fx ) * wy0 + ( c01 * wx0 + c11 * fx ) * fy;
}

} // namespace lightbake
