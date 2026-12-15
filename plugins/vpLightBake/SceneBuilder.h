//=====================================================================================//
//
// Purpose: Scene geometry/entity collector, BVH raycaster, and luxel grid builder
//
//=====================================================================================//

#pragma once

#include "LightBakeTypes.h"

namespace lightbake
{

const char *GetEntityKeyValue( const qEntity_t *ent, const char *key );
bool IsNonSolidEntity( const qEntity_t *ent );

bool BuildSceneFromWorld( SceneData &scene, qWorld_t *world );
void GenerateTexLightEmitters( SceneData &scene, int chop );
void BuildLightmapSamples( SceneData &scene, int requestedChop );
void BuildBVH( SceneData &scene );

// Returns hit distance > 0 on hit, < 0 on miss.
float RaycastBVH( const SceneData &scene, const vec3_t &origin, const vec3_t &dir, float maxDist, int *outTriIndex = nullptr );
bool IsSegmentUnoccluded( const SceneData &scene, const vec3_t &from, const vec3_t &normal, const vec3_t &to );

void SampleFaceLightGrid( const BakedFace &face, const std::vector<Color3> &grid, const vec3_t &worldPos, Color3 &outColor );

} // namespace lightbake
