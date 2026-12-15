//=====================================================================================//
//
// Purpose: Reconstructed vpLightBake plugin types and shared math helpers
//
//=====================================================================================//

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "PluginMeta.h"
#include "JackMaterialApi.h"

namespace lightbake
{

struct Color3
{
	float r = 0.0f;
	float g = 0.0f;
	float b = 0.0f;

	Color3() = default;
	Color3( float r_, float g_, float b_ ) : r( r_ ), g( g_ ), b( b_ ) {}

	Color3 operator+( const Color3 &o ) const { return { r + o.r, g + o.g, b + o.b }; }
	Color3 operator*( float s ) const { return { r * s, g * s, b * s }; }
	Color3 operator*( const Color3 &o ) const { return { r * o.r, g * o.g, b * o.b }; }
	Color3 &operator+=( const Color3 &o ) { r += o.r; g += o.g; b += o.b; return *this; }
};

struct BakeSettings
{
	int chop = 16;
	int bounces = 4;
	bool bounceEnabled = true;
	float surfaceReflectWeight = 0.65f; // Blends default 0.5 grey reflectance with face albedo when > 0
	float brightness = 2.0f;           // -scale
	float sky = 1.0f;                  // -sky
	float gamma = 0.5f;
	float limiter188 = 188.0f;         // hlrad 188 limiter; >= 255 disables
	float minAmbient = 0.0f;
	bool shadows = true;
	int threads = 0;                   // 0 = auto (4..32)
	bool texLights = true;
	int directSamples = 32;
	bool preview = true;
	bool restoreOnClick = true;
	bool applyVertexUVs = true;
	bool renameTextures = false;
	bool logPreviewSummary = true;
};

struct BakedFace
{
	qFace_t *face = nullptr;
	qBrush_t *brush = nullptr;
	qEntity_t *entity = nullptr;

	int editorFaceId = 0;
	int editorBrushId = 0;
	int editorEntityId = 0;

	vec3_t normal;
	float planeDist = 0.0f;
	vec3_t tangentU;
	vec3_t tangentV;

	float minS = 0.0f;
	float minT = 0.0f;
	float maxS = 0.0f;
	float maxT = 0.0f;

	std::vector<vec3_t> polyVerts;
	std::vector<vec2_t> polyUVs;

	// Affine mapping from face tangent coordinates (dS, dT) relative to v0 -> base texture pixel coords
	float gradU_S = 1.0f;
	float gradU_T = 0.0f;
	float gradV_S = 0.0f;
	float gradV_T = 1.0f;
	float uvOffsetU = 0.0f;
	float uvOffsetV = 0.0f;
	float origUvMinU = 0.0f;
	float origUvMinV = 0.0f;
	float origUvMaxU = 0.0f;
	float origUvMaxV = 0.0f;

	char textureName[64] = {};
	int texWidth = 64;
	int texHeight = 64;

	bool castsShadow = true;
	bool isSky = false;
	bool isLit = true;
	bool isLiquid = false;

	Color3 albedo{ 0.5f, 0.5f, 0.5f };
	bool hasMatLuma = false;
	Color3 matLumaEmission;
	bool isTexLight = false;
	Color3 emission;

	// Lightmap sample grid
	float lmChop = 16.0f;
	int lmWidth = 0;
	int lmHeight = 0;
	float lmOriginS = 0.0f;
	float lmOriginT = 0.0f;

	std::vector<vec3_t> samplePositions;
	std::vector<Color3> directLight;
	std::vector<Color3> totalLight;
};

struct PointLight
{
	vec3_t origin;
	Color3 color;
	vec3_t dir;
	float distance = 0.0f;
	float coneInnerCos = 1.0f;
	float coneOuterCos = 1.0f;
	bool isSpot = false;
	int falloffMode = 3; // 3 = inverse-square (1/(d*d))
};

struct SurfaceEmitter
{
	vec3_t pos;
	vec3_t normal;
	Color3 color;
	float area = 0.0f;
	float coneInnerCos = 0.0f;
	float coneOuterCos = 0.0f;
	float maxRange = 0.0f;
	float maxRangeSq = 67108864.0f; // 8192^2
};

struct LightSurfaceRule
{
	char texName[64] = {};
	char entityClass[64] = {};
	char entityName[64] = {};
	Color3 light;
	Color3 texColor;
	float scale = 1.0f;
	float coneInnerCos = 0.0f;
	float coneOuterCos = 0.0f;
	float maxRange = 0.0f;
	bool hasTexColor = false;
};

struct SkyLightConfig
{
	bool enabled = false;
	Color3 sunColor;
	Color3 diffuseColor;
	vec3_t sunDir{ 0.0f, 0.0f, -1.0f };
};

struct OccluderTri
{
	vec3_t v0;
	vec3_t v1;
	vec3_t v2;
	vec3_t normal;
	float dist = 0.0f;
	int faceIndex = -1;
};

struct BVHNode
{
	vec3_t bboxMin;
	vec3_t bboxMax;
	int left = -1;
	int right = -1;
	int firstTri = 0;
	int triCount = 0;
};

struct SceneData
{
	std::vector<BakedFace> faces;
	std::vector<PointLight> pointLights;
	std::vector<SurfaceEmitter> surfaceEmitters;
	std::vector<LightSurfaceRule> surfaceRules;
	SkyLightConfig sky;
	std::vector<OccluderTri> occluders;
	std::vector<BVHNode> bvhNodes;
	std::vector<int> bvhIndices;
	int litFaceCount = 0;
	int texLightFaceCount = 0;
	int totalLuxels = 0;
	int skyLightCount = 0;
	int skyFaceCount = 0;
};

using ProgressCallback = std::function<void( int done, int total, const char *stage )>;

void LogLine( const char *format, ... );

inline float VecLength( const vec3_t &v )
{
	return sqrtf( v.x * v.x + v.y * v.y + v.z * v.z );
}

inline vec3_t VecSafeNormalize( const vec3_t &v )
{
	float len = VecLength( v );
	float inv = 1.0f / ( len + FLT_EPSILON );
	return vec3_t( v.x * inv, v.y * inv, v.z * inv );
}

inline void BuildTangentFrame( const vec3_t &normal, vec3_t &tangentU, vec3_t &tangentV )
{
	vec3_t up( 0.0f, 0.0f, 1.0f );
	if ( fabsf( normal.z ) > 0.999f )
		up = vec3_t( 1.0f, 0.0f, 0.0f );

	CrossProduct( up, normal, tangentU );
	tangentU = VecSafeNormalize( tangentU );

	CrossProduct( normal, tangentU, tangentV );
	tangentV = VecSafeNormalize( tangentV );
}

inline void BuildOrthonormalBasis( const vec3_t &n, vec3_t &b1, vec3_t &b2 )
{
	float s = ( n.z < 0.0f ) ? -1.0f : 1.0f;
	float a = -1.0f / ( s + n.z );
	float b = n.x * n.y * a;
	b1 = vec3_t( 1.0f + s * n.x * n.x * a, s * b, -s * n.x );
	b2 = vec3_t( b, s + n.y * n.y * a, -n.y );
}

inline void DirectionFromAngles( const vec3_t &angles, vec3_t &forwardOut )
{
	float sp = sinf( angles.x * (float)( M_PI / 180.0 ) );
	float cp = cosf( angles.x * (float)( M_PI / 180.0 ) );
	float sy = sinf( angles.y * (float)( M_PI / 180.0 ) );
	float cy = cosf( angles.y * (float)( M_PI / 180.0 ) );
	forwardOut.x = cp * cy;
	forwardOut.y = cp * sy;
	forwardOut.z = sp;
}

bool ParseBakedTextureName( const char *texName, char *outOriginal, size_t outSize );
const bj_host_ext_t *GetHostExt();
void SetHostExt( const bj_host_ext_t *ext );

} // namespace lightbake
