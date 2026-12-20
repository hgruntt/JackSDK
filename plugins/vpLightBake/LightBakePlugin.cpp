//=====================================================================================//
//
// Purpose: Reconstructed vpLightBake entry point, menu actions, and UI dialog (API v121)
//
//=====================================================================================//

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale.h>

#include "LightBakeTypes.h"
#include "PreviewManager.h"
#include "RadiositySolver.h"
#include "SceneBuilder.h"
#include "WadLoader.h"

plugin_funcs_t gEditorfuncs;

namespace lightbake
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;
BakeSettings g_settings;
char g_wadPath[260] = {};
char g_lastStage[128] = {};

void EnsureDefaultWadPath()
{
	if ( g_wadPath[0] == '\0' )
		Sys_GetModDirectory( g_wadPath, sizeof( g_wadPath ) );
}

void ScanWadsAndLog( const char *userDir )
{
	WadTextureCache &cache = GetWadCache();
	if ( cache.IndexedCount() > 0 && ( !userDir || !*userDir ) )
		return;

	char modDir[260] = {};
	char baseDir[260] = {};
	if ( Sys_GetModDirectory( modDir, sizeof( modDir ) ) && modDir[0] != '\0' )
	{
		LogLine( "wad: scanning mod dir '%s'", modDir );
		cache.ScanDirectory( modDir );
	}
	if ( Sys_GetBaseDirectory( baseDir, sizeof( baseDir ) ) && baseDir[0] != '\0' )
	{
		if ( modDir[0] == '\0' || _stricmp( modDir, baseDir ) != 0 )
		{
			LogLine( "wad: scanning base dir '%s'", baseDir );
			cache.ScanDirectory( baseDir );
		}
	}
	if ( userDir && *userDir )
	{
		LogLine( "wad: scanning user dir '%s'", userDir );
		cache.ScanDirectory( userDir );
	}

	LogLine( "wad: %d textures indexed, %d decoded", cache.IndexedCount(), cache.DecodedCount() );
	Sys_Printf( "LightBake: %d textures indexed", cache.IndexedCount() );
}

void LoadTexLights( const char *userDir, qWorld_t *world )
{
	TexLightCatalog &cat = GetTexLightCatalog();
	cat.Clear();

	char modDir[260] = {};
	char baseDir[260] = {};
	if ( Sys_GetModDirectory( modDir, sizeof( modDir ) ) && modDir[0] != '\0' )
		cat.ScanRadDirectory( modDir );
	if ( Sys_GetBaseDirectory( baseDir, sizeof( baseDir ) ) && baseDir[0] != '\0' )
	{
		if ( modDir[0] == '\0' || _stricmp( modDir, baseDir ) != 0 )
			cat.ScanRadDirectory( baseDir );
	}
	if ( userDir && *userDir )
		cat.ScanRadDirectory( userDir );

	cat.LoadInfoTexlights( world );
	LogLine( "texlights: %d textures known", cat.Count() );
}

void ReportProgress( int done, int total, const char *stage )
{
	int maxVal = ( total > 0 ) ? total : 1;
	Dialog_SetProgress( done, maxVal );
	if ( stage && *stage && strcmp( g_lastStage, stage ) != 0 )
	{
		strncpy( g_lastStage, stage, sizeof( g_lastStage ) - 1 );
		g_lastStage[sizeof( g_lastStage ) - 1] = '\0';
		Dialog_Printf( "%s", stage );
	}
}

void OnCompileClicked()
{
	Dialog_Printf( "----------------------------------------" );
	LogLine( "=== compile requested ===" );

	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
	{
		Dialog_Printf( "Error: no world loaded" );
		LogLine( "no world" );
		Dialog_MessageBox( "Compile Light", "No map is loaded.", DIALOG_MB_ICONERROR );
		return;
	}

	g_settings.bounceEnabled = ( Dialog_QueryArgumentInt( "bounceEnabled" ) != 0 );
	g_settings.texLights = ( Dialog_QueryArgumentInt( "texLights" ) != 0 );
	g_settings.bounces = std::max( 0, Dialog_QueryArgumentInt( "bounce" ) );
	g_settings.chop = std::max( 4, Dialog_QueryArgumentInt( "chop" ) );
	g_settings.brightness = Dialog_QueryArgumentFloat( "brightness" );
	if ( g_settings.brightness <= 0.0f )
		g_settings.brightness = 1.0f;
	g_settings.gamma = Dialog_QueryArgumentFloat( "gamma" );
	g_settings.limiter188 = ( Dialog_QueryArgumentInt( "limiter188" ) != 0 ) ? 188.0f : 255.0f;
	g_settings.sky = Dialog_QueryArgumentFloat( "sky" );
	g_settings.preview = ( Dialog_QueryArgumentInt( "preview" ) != 0 );
	g_settings.restoreOnClick = ( Dialog_QueryArgumentInt( "restoreOnClick" ) != 0 );
	g_settings.renameTextures = ( Dialog_QueryArgumentInt( "renameTextures" ) != 0 );
	Dialog_QueryArgument( "wadpath", g_wadPath, sizeof( g_wadPath ) );

	LogLine( "settings: chop=%d bounce=%d preview=%d scale=%.2f gamma=%.2f limiter=%.1f sky=%.2f wads=%s",
	         g_settings.chop, g_settings.bounces, g_settings.preview ? 1 : 0,
	         static_cast<double>( g_settings.brightness ),
	         static_cast<double>( g_settings.gamma ),
	         static_cast<double>( g_settings.limiter188 ),
	         static_cast<double>( g_settings.sky ),
	         g_wadPath );

	if ( GetPreviewManager().HasActivePreview() )
	{
		LogLine( "restoring previous preview before rebuilding geometry" );
		GetPreviewManager().RestorePreview( true );
	}

	GetExtTextureCache().Clear();
	if ( const bj_host_ext_t *ext = GetHostExt() )
	{
		LogLine( "hostExt: active (%d .mat materials registered)",
		         ( ext->materials && ext->materials->pfnGetMaterialCount ) ? ext->materials->pfnGetMaterialCount() : 0 );
	}

	ScanWadsAndLog( g_wadPath );
	if ( g_settings.texLights )
		LoadTexLights( g_wadPath, world );

	g_lastStage[0] = '\0';
	Dialog_SetProgress( 0, 1 );
	Dialog_Printf( "Loading geometry..." );
	LogLine( "loading geometry" );

	SceneData scene;
	if ( !BuildSceneFromWorld( scene, world ) )
	{
		Dialog_Printf( "Error: the map has no lit faces" );
		LogLine( "no lit faces" );
		Dialog_MessageBox( "Compile Light", "The map has no lit faces.", DIALOG_MB_ICONERROR );
		return;
	}

	LogLine( "faces=%d lit=%d occluderTris=%d lights=%d sky=%d",
	         static_cast<int>( scene.faces.size() ),
	         scene.litFaceCount,
	         static_cast<int>( scene.occluders.size() ),
	         static_cast<int>( scene.pointLights.size() ),
	         scene.sky.enabled ? 1 : 0 );

	if ( g_settings.texLights )
	{
		GenerateTexLightEmitters( scene, g_settings.chop );
		if ( scene.texLightFaceCount > 0 )
			Dialog_Printf( "%d texture light faces, %d emitters",
			               scene.texLightFaceCount, static_cast<int>( scene.surfaceEmitters.size() ) );
	}

	BuildLightmapSamples( scene, g_settings.chop );
	Dialog_Printf( "%d faces (%d lit), %d occluder triangles, %d lights",
	               static_cast<int>( scene.faces.size() ),
	               scene.litFaceCount,
	               static_cast<int>( scene.occluders.size() ),
	               static_cast<int>( scene.pointLights.size() ) );

	if ( scene.sky.enabled )
	{
		Dialog_Printf( "Sky lighting enabled, %d sky faces", scene.skyFaceCount );
		LogLine( "sky: %d sky faces, sun=(%.0f %.0f %.0f) diffuse=(%.0f %.0f %.0f) dir=(%.2f %.2f %.2f)",
		         scene.skyFaceCount,
		         static_cast<double>( scene.sky.sunColor.r ),
		         static_cast<double>( scene.sky.sunColor.g ),
		         static_cast<double>( scene.sky.sunColor.b ),
		         static_cast<double>( scene.sky.diffuseColor.r ),
		         static_cast<double>( scene.sky.diffuseColor.g ),
		         static_cast<double>( scene.sky.diffuseColor.b ),
		         static_cast<double>( scene.sky.sunDir.x ),
		         static_cast<double>( scene.sky.sunDir.y ),
		         static_cast<double>( scene.sky.sunDir.z ) );
	}
	else
	{
		LogLine( "sky: %d sky faces, no light_environment in the map", scene.skyFaceCount );
	}

	int effectiveChop = scene.faces.empty() ? g_settings.chop : static_cast<int>( scene.faces[0].lmChop );
	Dialog_Printf( "%d lightmap samples, chop %d", scene.totalLuxels, effectiveChop );
	LogLine( "luxels=%d", scene.totalLuxels );

	RadiositySolver solver;
	if ( !solver.Solve( scene, g_settings, ReportProgress ) )
	{
		Dialog_Printf( "Error: light compile failed" );
		LogLine( "compile failed" );
		return;
	}

	Dialog_Printf( "Direct lighting: %.2f seconds", static_cast<double>( solver.directSeconds ) );
	if ( g_settings.bounceEnabled && g_settings.bounces > 0 )
		Dialog_Printf( "Indirect lighting (%d bounces): %.2f seconds",
		               g_settings.bounces, static_cast<double>( solver.bounceSeconds ) );

	if ( g_settings.preview )
	{
		LogLine( "preview start" );
		if ( GetPreviewManager().ApplyPreview( scene, g_settings, ReportProgress ) )
		{
			Dialog_Printf( "Preview applied. Use \"Restore baked lighting\" to put the textures back." );
			if ( g_settings.renameTextures )
				Dialog_Printf( "WARNING: face texture names were changed. Restore before saving the map!" );
			else
				Dialog_Printf( "Face texture names are untouched, preview is safe to save." );
		}
		else
		{
			Dialog_Printf( "Warning: preview could not be applied" );
		}
		LogLine( "preview done" );
	}

	Dialog_SetProgress( 1, 1 );
	Dialog_Printf( "Compile finished" );
	LogLine( "compile finished" );
}

void ActionCompileLight( int /*state*/ )
{
	EnsureDefaultWadPath();

	Dialog_Begin( "Compile Light" );
	Dialog_AddCheckBox( "bounceEnabled", "Bounce light", g_settings.bounceEnabled, 0 );
	Dialog_AddCheckBox( "texLights", "Texture lights (rad / info_texlights)", g_settings.texLights, 0 );
	Dialog_AddSpinBox( "bounce", "Bounces", g_settings.bounces, 0, 32, 1, 0 );
	Dialog_AddSpinBox( "chop", "Lightmap resolution (chop)", g_settings.chop, 4, 64, 4, 0 );
	Dialog_AddSpinBoxFloat( "brightness", "Brightness (-scale)", g_settings.brightness, 0.1f, 8.0f, 0.1f, 0 );
	Dialog_AddSpinBoxFloat( "gamma", "Light gamma", g_settings.gamma, 0.1f, 2.0f, 0.1f, 0 );
	bool useLimiter = ( g_settings.limiter188 > 0.0f && g_settings.limiter188 < 255.0f );
	Dialog_AddCheckBox( "limiter188", "Limiter (hlrad 188)", useLimiter, 0 );
	Dialog_AddSpinBoxFloat( "sky", "Sky brightness (-sky)", g_settings.sky, 0.0f, 4.0f, 0.1f, 0 );
	Dialog_AddCheckBox( "preview", "Preview in viewport", g_settings.preview, 0 );
	Dialog_AddCheckBox( "restoreOnClick", "Restore on first left click", g_settings.restoreOnClick, 0 );
	Dialog_AddCheckBox( "renameTextures", "Rename face textures (writes into the map)", g_settings.renameTextures, 0 );
	Dialog_AddDirectoryEdit( "wadpath", "WAD directory", g_wadPath, 0 );
	Dialog_InitInternalCommand( "Compile", OnCompileClicked );
	Dialog_Printf( "Press \"Compile\" to bake the lighting of the current map." );
	Dialog_End();
}

void ActionRestoreBakedLighting( int /*state*/ )
{
	if ( !GetPreviewManager().HasActivePreview() )
	{
		Dialog_MessageBox( "Restore baked lighting", "Nothing to restore: no baked preview is active.", DIALOG_MB_ICONINFORMATION );
		return;
	}
	if ( GetPreviewManager().RestorePreview( true ) )
		Dialog_MessageBox( "Restore baked lighting", "The original face textures were restored.", DIALOG_MB_ICONINFORMATION );
	else
		Dialog_MessageBox( "Restore baked lighting", "Failed to restore the face textures.", DIALOG_MB_ICONERROR );
}

void ActionFixBakedTextureNames( int /*state*/ )
{
	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
	{
		Dialog_MessageBox( "Fix baked texture names", "No map is loaded.", DIALOG_MB_ICONERROR );
		return;
	}
	EnsureDefaultWadPath();
	ScanWadsAndLog( g_wadPath );
	GetPreviewManager().FixBakedTextureNames( world );
}

pluginActionDesc_t g_actionCompileLight = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"LightBakeCompile",
#endif
	"&Compile Light",
	"Bakes lighting for the current map (hlrad style) and previews it",
	"Half-Life",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	0,
	ActionCompileLight
};

pluginActionDesc_t g_actionRestoreBakedLighting = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"LightBakeRestore",
#endif
	"&Restore baked lighting",
	"Restores the face textures changed by the light baker",
	"Half-Life",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	1,
	ActionRestoreBakedLighting
};

pluginActionDesc_t g_actionFixBakedTextureNames = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"LightBakeFixNames",
#endif
	"&Fix baked texture names",
	"Removes light baker texture names that were saved into the map",
	"Half-Life",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	2,
	ActionFixBakedTextureNames
};

} // namespace

const bj_host_ext_t *GetHostExt()
{
	return g_hostExt;
}

void SetHostExt( const bj_host_ext_t *ext )
{
	g_hostExt = ext;
}

void LogLine( const char *format, ... )
{
	const char *tmp = getenv( "TEMP" );
	if ( !tmp )
		tmp = getenv( "TMP" );
	if ( !tmp )
		tmp = ".";

	char logPath[272] = {};
	snprintf( logPath, sizeof( logPath ), "%s\\vpLightBake.log", tmp );
	FILE *f = fopen( logPath, "a" );
	if ( !f )
		return;

	va_list ap;
	va_start( ap, format );
	vfprintf( f, format, ap );
	va_end( ap );
	fputc( '\n', f );
	fclose( f );
}

} // namespace lightbake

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
	registerAction( &lightbake::g_actionCompileLight, pluginManager );
	registerAction( &lightbake::g_actionRestoreBakedLighting, pluginManager );
	registerAction( &lightbake::g_actionFixBakedTextureNames, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version != BJ_HOST_EXT_VERSION || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;
	lightbake::SetHostExt( hostExt );
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kBake = {
			"vpLightBake.compile",
			"Bake",
			"Compile Light Preview (vpLightBake)",
			"light",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { lightbake::ActionCompileLight( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kBake );
	}
	return 0;
}
