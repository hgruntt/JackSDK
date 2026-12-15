//=====================================================================================//
//
// Purpose: Direct + multi-bounce Monte Carlo radiosity light solver
//
//=====================================================================================//

#pragma once

#include "LightBakeTypes.h"

namespace lightbake
{

class RadiositySolver
{
public:
	bool Solve( SceneData &scene, const BakeSettings &settings, const ProgressCallback &progressCb );

	float directSeconds = 0.0f;
	float bounceSeconds = 0.0f;

private:
	void ComputeDirectFace( const SceneData &scene, const BakeSettings &settings, int faceIdx, uint32_t seed ) const;
	Color3 EvaluateDirectSample( const SceneData &scene, const BakeSettings &settings, int faceIdx, const vec3_t &pos, uint32_t rngSeed ) const;
	Color3 EvaluateSkySample( const SceneData &scene, const BakeSettings &settings, const vec3_t &normal, const vec3_t &pos, uint32_t rngSeed ) const;
	bool RayHitsSkyOrMisses( const SceneData &scene, const vec3_t &origin, const vec3_t &dir ) const;
	void ComputeBounceFace( const SceneData &scene, const BakeSettings &settings, const std::vector<std::vector<Color3>> &prevBounce, int bounceIdx, int samplesPerLuxel, int faceIdx, std::vector<Color3> &outBounce ) const;
	void ApplyToneMapping( SceneData &scene, const BakeSettings &settings ) const;
};

} // namespace lightbake
