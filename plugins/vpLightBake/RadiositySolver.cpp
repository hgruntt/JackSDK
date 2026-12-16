//=====================================================================================//
//
// Purpose: Direct + multi-bounce Monte Carlo radiosity light solver
//
//=====================================================================================//

#include "RadiositySolver.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <thread>

#include "SceneBuilder.h"

namespace lightbake
{

namespace
{

constexpr int kSkyMonteCarloSamples = 16;

uint32_t XorShift32( uint32_t &state )
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

int ResolveThreadCount( int requested )
{
	if ( requested > 0 )
		return requested;
	unsigned int hw = std::thread::hardware_concurrency();
	if ( hw == 0 )
		return 4;
	return std::min<int>( static_cast<int>( hw ), 32 );
}

template <typename WorkerFn>
void ParallelForFaces( int faceCount, int threadCount, const ProgressCallback &progressCb, const char *stage, WorkerFn &&fn )
{
	if ( faceCount <= 0 )
		return;

	int threads = std::clamp( threadCount, 1, faceCount );
	std::atomic<int> nextIndex{ 0 };
	std::atomic<int> finished{ 0 };

	std::vector<std::thread> pool;
	pool.reserve( threads );
	for ( int t = 0; t < threads; ++t )
	{
		pool.emplace_back( [&]() {
			while ( true )
			{
				int idx = nextIndex.fetch_add( 1, std::memory_order_relaxed );
				if ( idx >= faceCount )
					break;
				fn( idx );
				finished.fetch_add( 1, std::memory_order_relaxed );
			}
		} );
	}

	if ( progressCb )
	{
		while ( true )
		{
			int done = finished.load( std::memory_order_relaxed );
			if ( done >= faceCount )
				break;
			progressCb( done, faceCount, stage );
			std::this_thread::sleep_for( std::chrono::milliseconds( 40 ) );
		}
		progressCb( faceCount, faceCount, stage );
	}

	for ( auto &th : pool )
		th.join();
}

} // namespace

bool RadiositySolver::RayHitsSkyOrMisses( const SceneData &scene, const vec3_t &origin, const vec3_t &dir ) const
{
	int triIdx = -1;
	float t = RaycastBVH( scene, origin, dir, 131072.0f, &triIdx );
	if ( t <= 0.0f )
		return false;

	if ( triIdx >= 0 && triIdx < static_cast<int>( scene.occluders.size() ) )
	{
		int faceIdx = scene.occluders[triIdx].faceIndex;
		if ( faceIdx >= 0 && faceIdx < static_cast<int>( scene.faces.size() ) )
			return scene.faces[faceIdx].isSky;
	}
	return false;
}

Color3 RadiositySolver::EvaluateSkySample( const SceneData &scene, const BakeSettings &settings, const vec3_t &normal, const vec3_t &pos, uint32_t rngSeed ) const
{
	Color3 sum;
	if ( !scene.sky.enabled )
		return sum;

	vec3_t toSun = VecSafeNormalize( vec3_t( -scene.sky.sunDir.x, -scene.sky.sunDir.y, -scene.sky.sunDir.z ) );
	vec3_t rayOrigin = pos + normal * 0.75f;

	float ndl = DotProduct( normal, toSun );
	if ( ndl > 1e-5f )
	{
		if ( RayHitsSkyOrMisses( scene, rayOrigin, toSun ) )
		{
			sum.r += scene.sky.sunColor.r * ndl;
			sum.g += scene.sky.sunColor.g * ndl;
			sum.b += scene.sky.sunColor.b * ndl;
		}
	}

	if ( settings.sky > 0.0f )
	{
		vec3_t b1, b2;
		BuildOrthonormalBasis( normal, b1, b2 );

		uint32_t rng = rngSeed ? rngSeed : 0x9E3779B9u;
		int skyHits = 0;
		for ( int i = 0; i < kSkyMonteCarloSamples; ++i )
		{
			float u1 = static_cast<float>( XorShift32( rng ) & 0xFFFFFF ) * ( 1.0f / 16777216.0f );
			float u2 = static_cast<float>( XorShift32( rng ) & 0xFFFFFF ) * ( 1.0f / 16777216.0f ) * ( 2.0f * static_cast<float>( M_PI ) );
			float z = sqrtf( std::max( 0.0f, 1.0f - u1 ) );
			float r = sqrtf( std::max( 0.0f, u1 ) );
			float lx = cosf( u2 ) * r;
			float ly = sinf( u2 ) * r;

			vec3_t sampleDir = VecSafeNormalize( b1 * lx + b2 * ly + normal * z );
			if ( RayHitsSkyOrMisses( scene, rayOrigin, sampleDir ) )
				++skyHits;
		}

		float diffFactor = ( static_cast<float>( skyHits ) / static_cast<float>( kSkyMonteCarloSamples ) ) * settings.sky * 0.125f;
		sum.r += scene.sky.diffuseColor.r * diffFactor;
		sum.g += scene.sky.diffuseColor.g * diffFactor;
		sum.b += scene.sky.diffuseColor.b * diffFactor;
	}

	return sum;
}

Color3 RadiositySolver::EvaluateDirectSample( const SceneData &scene, const BakeSettings &settings, int faceIdx, const vec3_t &pos, uint32_t rngSeed ) const
{
	const BakedFace &face = scene.faces[faceIdx];
	Color3 total;

	for ( const auto &light : scene.pointLights )
	{
		vec3_t delta = light.origin - pos;
		float dist = VecLength( delta );
		float invDist = 1.0f / ( dist + FLT_EPSILON );
		vec3_t dir( delta.x * invDist, delta.y * invDist, delta.z * invDist );

		float ndl = DotProduct( dir, face.normal );
		if ( ndl <= 1e-5f )
			continue;

		float effDist = std::max( 1.0f, dist );
		float denom = ( light.falloffMode == 3 ) ? ( effDist * effDist ) : effDist;
		float atten = ndl / denom;

		if ( light.isSpot )
		{
			float spotDot = -DotProduct( dir, light.dir );
			if ( spotDot <= light.coneOuterCos )
				continue;
			atten *= spotDot;
			if ( spotDot <= light.coneInnerCos )
				atten *= ( spotDot - light.coneOuterCos ) / ( light.coneInnerCos - light.coneOuterCos );
		}

		if ( light.distance > 0.0f && effDist > light.distance )
			continue;

		if ( !IsSegmentUnoccluded( scene, pos, face.normal, light.origin ) )
			continue;

		total.r += light.color.r * atten;
		total.g += light.color.g * atten;
		total.b += light.color.b * atten;
	}

	total += EvaluateSkySample( scene, settings, face.normal, pos, rngSeed );

	for ( const auto &em : scene.surfaceEmitters )
	{
		vec3_t delta = em.pos - pos;
		float distSq = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
		if ( distSq > em.maxRangeSq )
			continue;

		float effDist = std::max( 1.0f, sqrtf( distSq ) );
		float invDist = 1.0f / effDist;
		vec3_t dir( delta.x * invDist, delta.y * invDist, delta.z * invDist );

		float ndl = DotProduct( dir, face.normal );
		if ( ndl <= 1e-5f )
			continue;

		float emDot = -DotProduct( dir, em.normal );
		if ( emDot * effDist <= 0.04f )
			continue;

		if ( em.coneOuterCos > 0.0f && emDot <= em.coneOuterCos )
			continue;
		if ( em.maxRange > 0.0f && effDist > em.maxRange )
			continue;

		float geomFactor = ( emDot * ndl ) / ( effDist * effDist );
		if ( em.area * geomFactor > 0.4f )
			geomFactor = 0.4f / em.area;
		if ( em.coneInnerCos > 0.0f && emDot <= em.coneInnerCos )
			geomFactor *= ( emDot - em.coneOuterCos ) / ( em.coneInnerCos - em.coneOuterCos );

		float fluxScale = em.area * geomFactor;
		Color3 contrib = em.color * fluxScale;
		float maxC = std::max( { contrib.r, contrib.g, contrib.b } );
		if ( maxC < 0.05f )
			continue;

		if ( IsSegmentUnoccluded( scene, pos, face.normal, em.pos ) )
			total += contrib;
	}

	return total;
}

void RadiositySolver::ComputeDirectFace( const SceneData &scene, const BakeSettings &settings, int faceIdx, uint32_t seed ) const
{
	BakedFace &face = const_cast<BakedFace &>( scene.faces[faceIdx] );
	if ( !face.isLit )
		return;

	for ( size_t i = 0; i < face.samplePositions.size(); ++i )
	{
		uint32_t luxelSeed = seed ^ static_cast<uint32_t>( i * 2654435761u );
		Color3 c = EvaluateDirectSample( scene, settings, faceIdx, face.samplePositions[i], luxelSeed );
		face.directLight[i] = c;
		face.totalLight[i] = c;
	}
}

static void SmoothBounceGrid( int w, int h, std::vector<Color3> &grid )
{
	if ( w < 2 || h < 2 || static_cast<int>( grid.size() ) != w * h )
		return;

	std::vector<Color3> tmp( grid.size() );
	for ( int pass = 0; pass < 2; ++pass )
	{
		for ( int y = 0; y < h; ++y )
		{
			int y0 = std::max( 0, y - 1 );
			int y1 = y;
			int y2 = std::min( h - 1, y + 1 );
			for ( int x = 0; x < w; ++x )
			{
				int x0 = std::max( 0, x - 1 );
				int x1 = x;
				int x2 = std::min( w - 1, x + 1 );

				Color3 sum;
				sum += grid[static_cast<size_t>( y0 ) * w + x0] * 1.0f;
				sum += grid[static_cast<size_t>( y0 ) * w + x1] * 2.0f;
				sum += grid[static_cast<size_t>( y0 ) * w + x2] * 1.0f;
				sum += grid[static_cast<size_t>( y1 ) * w + x0] * 2.0f;
				sum += grid[static_cast<size_t>( y1 ) * w + x1] * 4.0f;
				sum += grid[static_cast<size_t>( y1 ) * w + x2] * 2.0f;
				sum += grid[static_cast<size_t>( y2 ) * w + x0] * 1.0f;
				sum += grid[static_cast<size_t>( y2 ) * w + x1] * 2.0f;
				sum += grid[static_cast<size_t>( y2 ) * w + x2] * 1.0f;
				tmp[static_cast<size_t>( y ) * w + x] = sum * ( 1.0f / 16.0f );
			}
		}
		grid.swap( tmp );
	}
}

void RadiositySolver::ComputeBounceFace( const SceneData &scene, const BakeSettings &settings, const std::vector<std::vector<Color3>> &prevBounce, int bounceIdx, int samplesPerLuxel, int faceIdx, std::vector<Color3> &outBounce ) const
{
	const BakedFace &face = scene.faces[faceIdx];
	if ( !face.isLit || face.samplePositions.empty() )
		return;

	outBounce.assign( face.samplePositions.size(), Color3{} );

	uint32_t rng = static_cast<uint32_t>( bounceIdx * 747796405 + faceIdx * 2891336453 + 12345 );
	if ( rng == 0 )
		rng = 0x9E3779B9u;

	vec3_t b1, b2;
	BuildOrthonormalBasis( face.normal, b1, b2 );

	Color3 refl( 0.5f, 0.5f, 0.5f );
	if ( settings.surfaceReflectWeight > 0.0f )
	{
		float w = std::min( 1.0f, settings.surfaceReflectWeight );
		float base = ( 1.0f - w ) * 0.5f;
		refl = Color3( w * face.albedo.r + base, w * face.albedo.g + base, w * face.albedo.b + base );
	}

	const int gridU = ( bounceIdx == 0 ) ? 6 : 4;
	const int gridV = ( bounceIdx == 0 ) ? 6 : 4;
	const int totalSamples = gridU * gridV;
	(void)samplesPerLuxel;

	constexpr float kMaxBounceIrr = 512.0f;
	const int luxelCount = static_cast<int>( face.samplePositions.size() );
	for ( int i = 0; i < luxelCount; ++i )
	{
		vec3_t origin = face.samplePositions[i] + face.normal * 0.75f;
		Color3 accum;

		for ( int sv = 0; sv < gridV; ++sv )
		{
			for ( int su = 0; su < gridU; ++su )
			{
				float j1 = static_cast<float>( XorShift32( rng ) & 0xFFFFFF ) * ( 1.0f / 16777216.0f );
				float j2 = static_cast<float>( XorShift32( rng ) & 0xFFFFFF ) * ( 1.0f / 16777216.0f );
				float u1 = ( static_cast<float>( su ) + j1 ) / static_cast<float>( gridU );
				float phi = ( ( static_cast<float>( sv ) + j2 ) / static_cast<float>( gridV ) ) * ( 2.0f * static_cast<float>( M_PI ) );
				float cosTheta = sqrtf( std::max( 0.0f, 1.0f - u1 ) );
				float sinTheta = sqrtf( std::max( 0.0f, u1 ) );
				float lx = cosf( phi ) * sinTheta;
				float ly = sinf( phi ) * sinTheta;

				vec3_t rayDir = VecSafeNormalize( b1 * lx + b2 * ly + face.normal * cosTheta );
				int hitTriIdx = -1;
				float hitT = RaycastBVH( scene, origin, rayDir, 8000.0f, &hitTriIdx );
				if ( hitT > 0.0f && hitTriIdx >= 0 && hitTriIdx < static_cast<int>( scene.occluders.size() ) )
				{
					int hitFaceIdx = scene.occluders[hitTriIdx].faceIndex;
					if ( hitFaceIdx >= 0 && hitFaceIdx < static_cast<int>( scene.faces.size() ) )
					{
						const BakedFace &hitFace = scene.faces[hitFaceIdx];
						if ( !hitFace.isSky )
						{
							if ( !prevBounce[hitFaceIdx].empty() )
							{
								vec3_t hitPos = origin + rayDir * hitT;
								Color3 hitIrr;
								SampleFaceLightGrid( hitFace, prevBounce[hitFaceIdx], hitPos, hitIrr );
								float peakIrr = std::max( { hitIrr.r, hitIrr.g, hitIrr.b } );
								if ( peakIrr > kMaxBounceIrr )
									hitIrr = hitIrr * ( kMaxBounceIrr / peakIrr );
								accum += hitIrr * refl;
							}
						}
						else if ( scene.sky.enabled )
						{
							float sDot = std::max( 0.0f, -DotProduct( rayDir, scene.sky.sunDir ) ) + 0.5f;
							accum.r += ( sDot * scene.sky.sunColor.r + scene.sky.diffuseColor.r * 0.125f ) * refl.r * settings.sky;
							accum.g += ( sDot * scene.sky.sunColor.g + scene.sky.diffuseColor.g * 0.125f ) * refl.g * settings.sky;
							accum.b += ( sDot * scene.sky.sunColor.b + scene.sky.diffuseColor.b * 0.125f ) * refl.b * settings.sky;
						}
					}
				}
				else if ( scene.sky.enabled )
				{
					float sunAmt = -DotProduct( rayDir, scene.sky.sunDir );
					if ( sunAmt > 0.0f )
					{
						float k = sunAmt * settings.sky;
						accum.r += scene.sky.sunColor.r * k;
						accum.g += scene.sky.sunColor.g * k;
						accum.b += scene.sky.sunColor.b * k;
					}
				}
			}
		}

		outBounce[i] = accum * ( 1.0f / static_cast<float>( totalSamples ) );
	}

	SmoothBounceGrid( face.lmWidth, face.lmHeight, outBounce );
}

void RadiositySolver::ApplyToneMapping( SceneData &scene, const BakeSettings &settings ) const
{
	float scale = ( settings.brightness > 0.0f ) ? settings.brightness : 1.0f;
	float gamma = ( settings.gamma > 0.0f ) ? settings.gamma : 1.0f;
	float limiter = settings.limiter188;
	float minAmb = settings.minAmbient;

	for ( auto &face : scene.faces )
	{
		if ( !face.isLit )
			continue;

		for ( auto &c : face.totalLight )
		{
			c.r *= scale;
			c.g *= scale;
			c.b *= scale;

			if ( minAmb > 0.0f )
			{
				c.r = std::max( c.r, minAmb );
				c.g = std::max( c.g, minAmb );
				c.b = std::max( c.b, minAmb );
			}

			if ( fabsf( gamma - 1.0f ) > 0.001f )
			{
				c.r = powf( std::max( 0.0f, c.r ) * ( 1.0f / 256.0f ), gamma ) * 256.0f;
				c.g = powf( std::max( 0.0f, c.g ) * ( 1.0f / 256.0f ), gamma ) * 256.0f;
				c.b = powf( std::max( 0.0f, c.b ) * ( 1.0f / 256.0f ), gamma ) * 256.0f;
			}

			float peak = std::max( { c.r, c.g, c.b } );
			if ( limiter > 0.0f && peak > limiter )
			{
				float factor = limiter / peak;
				c.r *= factor;
				c.g *= factor;
				c.b *= factor;
			}

			c.r = std::clamp( c.r, 0.0f, 255.0f );
			c.g = std::clamp( c.g, 0.0f, 255.0f );
			c.b = std::clamp( c.b, 0.0f, 255.0f );
		}
	}
}

bool RadiositySolver::Solve( SceneData &scene, const BakeSettings &settings, const ProgressCallback &progressCb )
{
	if ( scene.faces.empty() )
		return false;

	const int faceCount = static_cast<int>( scene.faces.size() );
	const int threads = ResolveThreadCount( settings.threads );
	LogLine( "rad: start, faces=%d luxels=%d threads=%d", faceCount, scene.totalLuxels, threads );

	clock_t tStart = clock();
	ParallelForFaces( faceCount, threads, progressCb, "Computing direct lighting...", [&]( int idx ) {
		ComputeDirectFace( scene, settings, idx, static_cast<uint32_t>( idx * 131 + 17 ) );
	} );
	clock_t tDirectEnd = clock();
	directSeconds = static_cast<float>( tDirectEnd - tStart ) / CLOCKS_PER_SEC;
	LogLine( "rad: direct done (%.2fs)", static_cast<double>( directSeconds ) );

	if ( settings.bounceEnabled && settings.bounces > 0 )
	{
		if ( progressCb )
			progressCb( 1, 1, "Computing indirect lighting..." );

		int samples = ( settings.bounces > 2 ) ? 16 : 32;
		std::vector<std::vector<Color3>> prevBounce( faceCount );
		std::vector<std::vector<Color3>> currBounce( faceCount );
		for ( int i = 0; i < faceCount; ++i )
		{
			prevBounce[i] = scene.faces[i].directLight;
			currBounce[i].resize( prevBounce[i].size() );
		}

		for ( int b = 0; b < settings.bounces; ++b )
		{
			LogLine( "rad: bounce %d/%d (samples=%d)", b + 1, settings.bounces, samples );
			clock_t tb0 = clock();
			ParallelForFaces( faceCount, threads, progressCb, "Gathering indirect light...", [&]( int idx ) {
				ComputeBounceFace( scene, settings, prevBounce, b, samples, idx, currBounce[idx] );
			} );

			for ( int i = 0; i < faceCount; ++i )
			{
				auto &tot = scene.faces[i].totalLight;
				const auto &add = currBounce[i];
				for ( size_t k = 0; k < tot.size(); ++k )
					tot[k] += add[k];
				prevBounce[i] = currBounce[i];
			}
			clock_t tb1 = clock();
			LogLine( "rad: bounce %d done (%.2fs)", b + 1, static_cast<double>( tb1 - tb0 ) / CLOCKS_PER_SEC );
		}
		LogLine( "rad: bounce done" );
	}

	clock_t tEnd = clock();
	bounceSeconds = static_cast<float>( tEnd - tDirectEnd ) / CLOCKS_PER_SEC;

	ApplyToneMapping( scene, settings );
	return true;
}

} // namespace lightbake
