//=====================================================================================//
//
// Purpose: Viewport baked preview shader uploader, click auto-restore hook, and name repair
//
//=====================================================================================//

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "PreviewManager.h"

#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "SceneBuilder.h"
#include "WadLoader.h"

namespace lightbake
{

namespace
{

constexpr size_t kMaxPreviewTextureBudgetBytes = 192u * 1024u * 1024u; // 0xC000000

HHOOK g_mouseHook = nullptr;
bool g_restoringInHook = false;

LRESULT CALLBACK AutoRestoreMouseProc( int nCode, WPARAM wParam, LPARAM lParam )
{
	if ( nCode >= 0 && wParam == WM_LBUTTONDOWN && !g_restoringInHook && GetPreviewManager().HasActivePreview() )
	{
		const auto *mhs = reinterpret_cast<const MOUSEHOOKSTRUCT *>( lParam );
		if ( mhs && mhs->hwnd )
		{
			DWORD pid = 0;
			GetWindowThreadProcessId( mhs->hwnd, &pid );
			if ( pid != 0 && pid == GetCurrentProcessId() )
			{
				HWND root = GetAncestor( mhs->hwnd, GA_ROOT );
				wchar_t rootTitle[64] = {};
				bool insideCompileDialog = ( root && GetWindowTextW( root, rootTitle, 64 ) > 0 &&
				                             wcscmp( rootTitle, L"Compile Light" ) == 0 );
				if ( !insideCompileDialog )
				{
					g_restoringInHook = true;
					LogLine( "auto restore: left click, putting the original textures back" );
					GetPreviewManager().RestorePreview( false );
					g_restoringInHook = false;
				}
			}
		}
	}
	return CallNextHookEx( g_mouseHook, nCode, wParam, lParam );
}

int NextPowerOf2( int v )
{
	int p = 1;
	while ( p < v )
		p <<= 1;
	return p;
}

void SanitizeTextureSlug( const char *src, char *dst, size_t maxChars )
{
	memset( dst, 0, maxChars + 1 );
	if ( !src )
		return;
	for ( size_t i = 0; i < maxChars && src[i] != '\0'; ++i )
	{
		char c = src[i];
		bool ok = ( ( c >= 'A' && c <= 'Z' ) || ( c >= 'a' && c <= 'z' ) || ( c >= '0' && c <= '9' ) || c == '_' );
		dst[i] = ok ? c : '_';
	}
}

} // namespace

bool ParseBakedTextureName( const char *texName, char *outOriginal, size_t outSize )
{
	if ( !texName || !outOriginal || outSize < 2 )
		return false;
	if ( texName[0] != 'l' || texName[1] != 'b' )
		return false;

	const char *p = texName + 2;
	if ( !isdigit( static_cast<unsigned char>( *p ) ) )
		return false;
	while ( isdigit( static_cast<unsigned char>( *p ) ) )
		++p;
	if ( *p != '_' )
		return false;
	++p;

	if ( !isdigit( static_cast<unsigned char>( *p ) ) )
		return false;
	while ( isdigit( static_cast<unsigned char>( *p ) ) )
		++p;
	if ( *p != '_' || p[1] == '\0' )
		return false;

	strncpy( outOriginal, p + 1, outSize - 1 );
	outOriginal[outSize - 1] = '\0';
	return true;
}

PreviewManager &GetPreviewManager()
{
	static PreviewManager s_mgr;
	return s_mgr;
}

PreviewManager::~PreviewManager()
{
	UpdateMouseHook( false );
}

bool PreviewManager::HasActivePreview() const
{
	return !m_savedFaces.empty() || m_extLightmapPreview;
}

void PreviewManager::UpdateMouseHook( bool enable )
{
	if ( !enable )
	{
		if ( g_mouseHook )
		{
			UnhookWindowsHookEx( g_mouseHook );
			g_mouseHook = nullptr;
			LogLine( "auto restore hook: removed" );
		}
		return;
	}

	if ( !g_mouseHook )
	{
		DWORD tid = GetCurrentThreadId();
		g_mouseHook = SetWindowsHookExW( WH_MOUSE, AutoRestoreMouseProc, nullptr, tid );
		LogLine( "auto restore hook: %s", g_mouseHook ? "installed" : "FAILED" );
	}
}

void PreviewManager::DestroyDeferredShaders()
{
	for ( qShader_t *shader : m_deferredDestroy )
	{
		if ( shader )
			Shader_Destroy( shader );
	}
	m_deferredDestroy.clear();
}

qShader_t *PreviewManager::UploadBakedShader( const char *name, const uint8_t *rgbData, int width, int height )
{
	qShader_t *shader = Shader_Create( name, name, 0 );
	if ( !shader || shader->m_stage != nullptr )
		return nullptr;

	shader->m_textureWidth = width;
	shader->m_textureHeight = height;

	qTexture_t *tex = Shader_UploadTexture(
		shader, name, GL_RGB, GL_RGB, 3, width, height, true, const_cast<byte *>( rgbData ) );
	if ( !tex )
	{
		Shader_Destroy( shader );
		return nullptr;
	}

	qShaderStage_t stage;
	memset( &stage, 0, sizeof( stage ) );
	stage.m_currentTexture = tex;

	shader->m_texture = tex;
	Shader_AddStage( shader, &stage );
	Shader_Finish( shader );
	return shader;
}

qFace_t *PreviewManager::FindMatchingFace( qWorld_t *world, const SavedFaceState &saved ) const
{
	if ( !world )
		return nullptr;

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		if ( ent->m_editorId != saved.editorEntityId )
			continue;
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			if ( brush->m_editorId != saved.editorBrushId )
				continue;
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				if ( face->m_editorId == saved.editorFaceId )
					return face;
			}
		}
	}
	return nullptr;
}

bool PreviewManager::ApplyPreview( const SceneData &scene, const BakeSettings &settings, const ProgressCallback &progressCb )
{
	if ( HasActivePreview() )
		RestorePreview( true );

	DestroyDeferredShaders();
	++m_generation;
	m_previewWorld = Global_GetCurrentWorld();

	size_t usedBytes = 0;
	int previewed = 0;
	int skipped = 0;
	const int faceCount = static_cast<int>( scene.faces.size() );

	WadTextureCache &wadCache = GetWadCache();
	ExternalTextureCache &extTexCache = GetExtTextureCache();
	const bj_host_ext_t *ext = GetHostExt();
	const bool useSeparateLightmap = ( ext != nullptr && ext->render != nullptr && ext->render->pfnSetFaceLightmap != nullptr && !settings.renameTextures );

	for ( int i = 0; i < faceCount; ++i )
	{
		const BakedFace &bf = scene.faces[i];
		if ( !bf.isLit || bf.totalLight.empty() || !bf.face )
		{
			++skipped;
			continue;
		}

		if ( progressCb && ( i & 0xF ) == 0 )
			progressCb( i, faceCount, "Building viewport preview..." );

		float spanS = bf.maxS - bf.minS;
		float spanT = bf.maxT - bf.minT;
		if ( spanS < 1.0f || spanT < 1.0f )
		{
			++skipped;
			continue;
		}

		if ( useSeparateLightmap )
		{
			float lmResStep = std::max( { 2.0f, bf.lmChop * 0.25f, spanS / 128.0f, spanT / 128.0f } );
			int texW = std::clamp( NextPowerOf2( std::max( 4, static_cast<int>( ceilf( spanS / lmResStep ) ) + 1 ) ), 4, 128 );
			int texH = std::clamp( NextPowerOf2( std::max( 4, static_cast<int>( ceilf( spanT / lmResStep ) ) + 1 ) ), 4, 128 );

			size_t texBytes = static_cast<size_t>( texW ) * texH * 3;
			if ( usedBytes + texBytes > kMaxPreviewTextureBudgetBytes )
			{
				int rem = faceCount - i;
				Sys_Warning( "LightBake: texture budget exhausted, %d faces were not previewed", rem );
				skipped += rem;
				break;
			}

			std::vector<uint8_t> rgb( texBytes );
			for ( int y = 0; y < texH; ++y )
			{
				float fy = ( texH > 1 ) ? ( static_cast<float>( y ) / static_cast<float>( texH - 1 ) ) : 0.5f;
				float sT = bf.minT + fy * spanT;
				for ( int x = 0; x < texW; ++x )
				{
					float fx = ( texW > 1 ) ? ( static_cast<float>( x ) / static_cast<float>( texW - 1 ) ) : 0.5f;
					float sS = bf.minS + fx * spanS;

					vec3_t samplePos;
					if ( !bf.polyVerts.empty() )
					{
						const vec3_t &v0 = bf.polyVerts[0];
						float dS = sS - DotProduct( v0, bf.tangentU );
						float dT = sT - DotProduct( v0, bf.tangentV );
						samplePos = v0 + bf.tangentU * dS + bf.tangentV * dT;
					}
					else
					{
						samplePos = bf.tangentU * sS + bf.tangentV * sT + bf.normal * bf.planeDist;
					}

					Color3 irr;
					SampleFaceLightGrid( bf, bf.totalLight, samplePos, irr );
					size_t dstIdx = ( static_cast<size_t>( y ) * texW + x ) * 3;
					rgb[dstIdx + 0] = static_cast<uint8_t>( std::clamp( static_cast<int>( irr.r + 0.5f ), 0, 255 ) );
					rgb[dstIdx + 1] = static_cast<uint8_t>( std::clamp( static_cast<int>( irr.g + 0.5f ), 0, 255 ) );
					rgb[dstIdx + 2] = static_cast<uint8_t>( std::clamp( static_cast<int>( irr.b + 0.5f ), 0, 255 ) );
				}
			}

			const int vc = bf.face->m_vertexCount;
			if ( vc < 3 || !bf.face->m_vertices )
			{
				++skipped;
				continue;
			}

			std::vector<float> uvPairs( static_cast<size_t>( vc ) * 2 );
			for ( int v = 0; v < vc; ++v )
			{
				const vec3_t &pos = bf.face->m_vertices[v].coords;
				float uNorm = std::clamp( ( DotProduct( pos, bf.tangentU ) - bf.minS ) / spanS, 0.0f, 1.0f );
				float vNorm = std::clamp( ( DotProduct( pos, bf.tangentV ) - bf.minT ) / spanT, 0.0f, 1.0f );
				uvPairs[static_cast<size_t>( v ) * 2 + 0] = ( 0.5f + uNorm * static_cast<float>( texW - 1 ) ) / static_cast<float>( texW );
				uvPairs[static_cast<size_t>( v ) * 2 + 1] = ( 0.5f + vNorm * static_cast<float>( texH - 1 ) ) / static_cast<float>( texH );
			}

			if ( !ext->render->pfnSetFaceLightmap( bf.editorEntityId, bf.editorBrushId, bf.editorFaceId,
			                               texW, texH, rgb.data(), uvPairs.data(), vc ) )
			{
				++skipped;
				continue;
			}

			usedBytes += texBytes;
			++previewed;
			continue;
		}

		float step = 1.0f;
		float maxSpan = std::max( spanS, spanT );
		if ( maxSpan > 512.0f )
			step = maxSpan / 512.0f;

		int texW = std::min( 512, NextPowerOf2( std::max( 4, static_cast<int>( ceilf( spanS / step ) ) ) ) );
		int texH = std::min( 512, NextPowerOf2( std::max( 4, static_cast<int>( ceilf( spanT / step ) ) ) ) );

		size_t texBytes = static_cast<size_t>( texW ) * texH * 3;
		if ( usedBytes + texBytes > kMaxPreviewTextureBudgetBytes )
		{
			int rem = faceCount - i;
			Sys_Warning( "LightBake: texture budget exhausted, %d faces were not previewed", rem );
			skipped += rem;
			break;
		}

		std::vector<uint8_t> rgb( texBytes );
		const DecodedWadTexture *wadTex = wadCache.FindOrDecode( bf.textureName );
		const DecodedWadTexture *matTex = extTexCache.FindOrDecodeMatDiffuse( bf.textureName, wadTex == nullptr );
		const DecodedWadTexture *sampleTex = matTex ? matTex : wadTex;
		const float sampleScaleU = ( sampleTex && bf.texWidth > 0 ) ? ( static_cast<float>( sampleTex->width ) / static_cast<float>( bf.texWidth ) ) : 1.0f;
		const float sampleScaleV = ( sampleTex && bf.texHeight > 0 ) ? ( static_cast<float>( sampleTex->height ) / static_cast<float>( bf.texHeight ) ) : 1.0f;
		const int subSamples = ( step > 1.01f ) ? std::clamp( static_cast<int>( ceilf( step ) ), 2, 4 ) : 1;

		for ( int y = 0; y < texH; ++y )
		{
			float sT = bf.minT + ( y + 0.5f ) * step;
			for ( int x = 0; x < texW; ++x )
			{
				float sS = bf.minS + ( x + 0.5f ) * step;

				float baseR = 0.0f, baseG = 0.0f, baseB = 0.0f;
				if ( subSamples == 1 )
				{
					float texU = ( bf.gradU_S * sS + bf.gradU_T * sT + bf.uvOffsetU ) * sampleScaleU;
					float texV = ( bf.gradV_S * sS + bf.gradV_T * sT + bf.uvOffsetV ) * sampleScaleV;
					WadTextureCache::SampleBilinearRGB( sampleTex, texU, texV, baseR, baseG, baseB );
				}
				else
				{
					float invSub = 1.0f / static_cast<float>( subSamples );
					for ( int sy = 0; sy < subSamples; ++sy )
					{
						float subT = bf.minT + ( y + ( sy + 0.5f ) * invSub ) * step;
						for ( int sx = 0; sx < subSamples; ++sx )
						{
							float subS = bf.minS + ( x + ( sx + 0.5f ) * invSub ) * step;
							float texU = ( bf.gradU_S * subS + bf.gradU_T * subT + bf.uvOffsetU ) * sampleScaleU;
							float texV = ( bf.gradV_S * subS + bf.gradV_T * subT + bf.uvOffsetV ) * sampleScaleV;
							float sr = 160.0f, sg = 160.0f, sb = 160.0f;
							WadTextureCache::SampleBilinearRGB( sampleTex, texU, texV, sr, sg, sb );
							baseR += sr;
							baseG += sg;
							baseB += sb;
						}
					}
					float norm = 1.0f / static_cast<float>( subSamples * subSamples );
					baseR *= norm;
					baseG *= norm;
					baseB *= norm;
				}

				vec3_t samplePos;
				if ( !bf.polyVerts.empty() )
				{
					const vec3_t &v0 = bf.polyVerts[0];
					float dS = sS - DotProduct( v0, bf.tangentU );
					float dT = sT - DotProduct( v0, bf.tangentV );
					samplePos = v0 + bf.tangentU * dS + bf.tangentV * dT;
				}
				else
				{
					samplePos = bf.tangentU * sS + bf.tangentV * sT + bf.normal * bf.planeDist;
				}

				Color3 irr;
				SampleFaceLightGrid( bf, bf.totalLight, samplePos, irr );

				size_t dstIdx = ( static_cast<size_t>( y ) * texW + x ) * 3;
				rgb[dstIdx + 0] = static_cast<uint8_t>( std::clamp( static_cast<int>( ( irr.r / 255.0f ) * baseR ), 0, 255 ) );
				rgb[dstIdx + 1] = static_cast<uint8_t>( std::clamp( static_cast<int>( ( irr.g / 255.0f ) * baseG ), 0, 255 ) );
				rgb[dstIdx + 2] = static_cast<uint8_t>( std::clamp( static_cast<int>( ( irr.b / 255.0f ) * baseB ), 0, 255 ) );
			}
		}

		char slug[32] = {};
		SanitizeTextureSlug( bf.textureName, slug, 31 );
		char shaderName[64] = {};
		snprintf( shaderName, sizeof( shaderName ), "lb%u_%d_%s", m_generation, i, slug );

		qShader_t *shader = UploadBakedShader( shaderName, rgb.data(), texW, texH );
		if ( !shader )
		{
			++skipped;
			continue;
		}

		usedBytes += texBytes;
		++previewed;

		SavedFaceState state;
		state.editorEntityId = bf.editorEntityId;
		state.editorBrushId = bf.editorBrushId;
		state.editorFaceId = bf.editorFaceId;
		state.origShader = bf.face->m_shaderInfo;
		state.origTexDef = bf.face->m_texDef;
		state.bakedShader = shader;
		state.bakedShaderName = shaderName;
		state.applied = true;
		state.origUVs.resize( bf.face->m_vertexCount );
		for ( int v = 0; v < bf.face->m_vertexCount; ++v )
			state.origUVs[v] = bf.face->m_vertices[v].uv;
		m_savedFaces.push_back( std::move( state ) );

		if ( settings.applyVertexUVs && bf.face->m_vertices )
		{
			for ( int v = 0; v < bf.face->m_vertexCount; ++v )
			{
				const vec3_t &pos = bf.face->m_vertices[v].coords;
				bf.face->m_vertices[v].uv.x = ( DotProduct( pos, bf.tangentU ) - bf.minS ) / ( texW * step );
				bf.face->m_vertices[v].uv.y = ( DotProduct( pos, bf.tangentV ) - bf.minT ) / ( texH * step );
				bf.face->m_vertices[v].uv.z = 0.0f;
			}

			if ( settings.renameTextures )
			{
				bf.face->m_texDef.m_UAxis = vec4_t( bf.tangentU.x, bf.tangentU.y, bf.tangentU.z, -bf.minS / step );
				bf.face->m_texDef.m_VAxis = vec4_t( bf.tangentV.x, bf.tangentV.y, bf.tangentV.z, -bf.minT / step );
				bf.face->m_texDef.m_scale = vec2_t( step, step );
				bf.face->m_texDef.m_rotate = 0.0f;
				bf.face->m_texDef.m_textureAlignment = TEXALIGN_FACE;
				strncpy( bf.face->m_texDef.m_textureName, shaderName, 63 );
				bf.face->m_texDef.m_textureName[63] = '\0';
			}
		}

		bf.face->m_shaderInfo = shader;
		if ( bf.brush )
			bf.brush->render_unkint = 0;
	}

	if ( useSeparateLightmap && previewed > 0 )
	{
		m_extLightmapPreview = true;
		if ( ext->render && ext->render->pfnCommitLightmaps )
			ext->render->pfnCommitLightmaps();
	}

	if ( progressCb )
		progressCb( faceCount, faceCount, "Building viewport preview..." );

	if ( settings.logPreviewSummary )
		Sys_Printf( "LightBake: %d faces previewed, %d skipped, %d KiB of %s",
		            previewed, skipped, static_cast<int>( usedBytes >> 10 ),
		            useSeparateLightmap ? "lightmaps" : "textures" );

	if ( previewed > 0 && settings.restoreOnClick )
		UpdateMouseHook( true );

	return previewed > 0;
}

bool PreviewManager::RestorePreview( bool immediateDestroy )
{
	if ( m_savedFaces.empty() && !m_extLightmapPreview )
		return false;

	bool restoredExt = false;
	if ( m_extLightmapPreview )
	{
		if ( const bj_host_ext_t *ext = GetHostExt(); ext && ext->render && ext->render->pfnClearFaceLightmaps )
		{
			ext->render->pfnClearFaceLightmaps();
			restoredExt = true;
		}
		m_extLightmapPreview = false;
	}

	if ( m_savedFaces.empty() )
	{
		m_previewWorld = nullptr;
		UpdateMouseHook( false );
		return restoredExt;
	}

	qWorld_t *world = Global_GetCurrentWorld();
	bool exactMirror = ( world != nullptr && world == m_previewWorld );
	bool sameWorld = exactMirror;
	if ( !sameWorld && world != nullptr )
	{
		for ( const auto &saved : m_savedFaces )
		{
			if ( !saved.applied )
				continue;
			qFace_t *face = FindMatchingFace( world, saved );
			if ( !face )
				continue;
			bool matchesBaked = ( face->m_shaderInfo == saved.bakedShader ) ||
			                    ( face->m_shaderInfo && _stricmp( face->m_shaderInfo->m_name, saved.bakedShaderName.c_str() ) == 0 ) ||
			                    ( _stricmp( face->m_texDef.m_textureName, saved.bakedShaderName.c_str() ) == 0 );
			if ( matchesBaked )
			{
				sameWorld = true;
				break;
			}
		}
	}

	if ( sameWorld )
	{
		for ( const auto &saved : m_savedFaces )
		{
			if ( !saved.applied )
				continue;

			qFace_t *face = FindMatchingFace( world, saved );
			if ( !face )
				continue;

			face->m_shaderInfo = ( exactMirror && saved.origShader ) ? saved.origShader : Shader_Lookup( saved.origTexDef.m_textureName );
			face->m_texDef = saved.origTexDef;
			if ( face->m_vertices && static_cast<int>( saved.origUVs.size() ) == face->m_vertexCount )
			{
				for ( int v = 0; v < face->m_vertexCount; ++v )
					face->m_vertices[v].uv = saved.origUVs[v];
			}
			if ( face->m_ownerBrush )
				face->m_ownerBrush->render_unkint = 0;
		}
	}

	for ( const auto &saved : m_savedFaces )
	{
		if ( !saved.bakedShader )
			continue;
		if ( immediateDestroy )
			Shader_Destroy( saved.bakedShader );
		else
			m_deferredDestroy.push_back( saved.bakedShader );
	}

	m_savedFaces.clear();
	m_previewWorld = nullptr;
	UpdateMouseHook( false );
	return restoredExt || sameWorld;
}

void PreviewManager::FixBakedTextureNames( qWorld_t *world )
{
	if ( !world )
	{
		Dialog_MessageBox( "Fix baked texture names", "No map is loaded.", DIALOG_MB_ICONERROR );
		return;
	}

	int repaired = 0;
	int unrecoverable = 0;
	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				char origName[260] = {};
				if ( !ParseBakedTextureName( face->m_texDef.m_textureName, origName, sizeof( origName ) ) )
					continue;

				const DecodedWadTexture *tex = GetWadCache().FindOrDecode( origName );
				qShader_t *existingShader = Shader_Lookup( origName );
				if ( !tex && !existingShader )
				{
					++unrecoverable;
					continue;
				}

				strncpy( face->m_texDef.m_textureName, origName, 63 );
				face->m_texDef.m_textureName[63] = '\0';
				face->m_shaderInfo = existingShader;
				brush->render_unkint = 0;
				++repaired;
			}
		}
	}

	LogLine( "repair: %d names repaired, %d unrecoverable", repaired, unrecoverable );
	char msg[512] = {};
	snprintf( msg, sizeof( msg ),
	          "Repaired %d face(s).\n\n%d face(s) carried a name from an older plugin build that does not contain the original texture name, so they cannot be recovered automatically. Restore those from a backup of the map.",
	          repaired, unrecoverable );
	Dialog_MessageBox( "Fix baked texture names", msg,
	                   ( repaired > 0 ) ? DIALOG_MB_ICONINFORMATION : DIALOG_MB_ICONWARNING );
}

} // namespace lightbake
