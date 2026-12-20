//=====================================================================================//
//
// Purpose: MaterialLoader.dll — scans scripts/*.mat materials for BlackJack viewport
//          rendering and vpLightBake radiosity (diffuse, normal, gloss, luma, bump)
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <locale.h>
#include <set>
#include <string>
#include <vector>

#include "PluginMeta.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace matloader
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;
bj_material_settings_t g_settings = {
	1,    // enabled
	1,    // enableNormal
	1,    // enableGloss
	1,    // enableLuma
	1024, // maxTextureDim
	1.0f, // normalStrength
	1.0f  // specularStrength
};
char g_customDir[260] = {};
int g_lastLoadedFiles = 0;
int g_lastLoadedMaterials = 0;

std::string ToLowerAscii( std::string s )
{
	for ( char &c : s )
	{
		if ( c >= 'A' && c <= 'Z' )
			c = static_cast<char>( c + ( 'a' - 'A' ) );
		else if ( c == '\\' )
			c = '/';
	}
	return s;
}

void CopyStr( char *dst, size_t cap, const std::string &src )
{
	if ( !dst || cap == 0 )
		return;
	size_t n = std::min( cap - 1, src.size() );
	if ( n > 0 )
		memcpy( dst, src.data(), n );
	dst[n] = '\0';
}

bool IsPlaceholderMapPath( const std::string &val )
{
	if ( val.empty() )
		return true;
	char back = val.back();
	if ( back == '/' || back == '\\' )
		return true;
	std::string lo = ToLowerAscii( val );
	return ( lo == "textures" || lo == "textures/det" || lo == "textures/npc" );
}

void NormalizeSlashes( std::string &s )
{
	for ( char &c : s )
	{
		if ( c == '\\' )
			c = '/';
	}
}

void LogHostOrSys( const std::string &msg )
{
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnLogMessage )
		g_hostExt->ui->pfnLogMessage( msg.c_str() );
	else if ( gEditorfuncs.pfnSys_Printf )
		Sys_Printf( "%s", msg.c_str() );
}

std::string GetConfigPath()
{
	char buf[MAX_PATH] = {};
	DWORD n = GetEnvironmentVariableA( "APPDATA", buf, MAX_PATH );
	std::string base = ( n > 0 && n < MAX_PATH ) ? std::string( buf ) : std::string( "." );
	std::error_code ec;
	std::filesystem::path dir = std::filesystem::path( base ) / "BlackJack";
	std::filesystem::create_directories( dir, ec );
	return ( dir / "MaterialLoader.cfg" ).string();
}

void SaveConfig()
{
	std::string path = GetConfigPath();
	FILE *f = fopen( path.c_str(), "w" );
	if ( !f )
		return;
	fprintf( f, "enabled=%d\n", g_settings.enabled );
	fprintf( f, "enableNormal=%d\n", g_settings.enableNormal );
	fprintf( f, "enableGloss=%d\n", g_settings.enableGloss );
	fprintf( f, "enableLuma=%d\n", g_settings.enableLuma );
	fprintf( f, "maxTextureDim=%d\n", g_settings.maxTextureDim );
	fprintf( f, "normalStrength=%.4f\n", static_cast<double>( g_settings.normalStrength ) );
	fprintf( f, "specularStrength=%.4f\n", static_cast<double>( g_settings.specularStrength ) );
	fprintf( f, "customDir=%s\n", g_customDir );
	fclose( f );
}

void LoadConfig()
{
	std::string path = GetConfigPath();
	FILE *f = fopen( path.c_str(), "r" );
	if ( !f )
		return;
	char line[512] = {};
	while ( fgets( line, sizeof( line ), f ) )
	{
		char *eq = strchr( line, '=' );
		if ( !eq )
			continue;
		*eq = '\0';
		char *val = eq + 1;
		size_t len = strlen( val );
		while ( len > 0 && ( val[len - 1] == '\n' || val[len - 1] == '\r' ) )
			val[--len] = '\0';

		if ( _stricmp( line, "enabled" ) == 0 )
			g_settings.enabled = atoi( val ) ? 1 : 0;
		else if ( _stricmp( line, "enableNormal" ) == 0 )
			g_settings.enableNormal = atoi( val ) ? 1 : 0;
		else if ( _stricmp( line, "enableGloss" ) == 0 )
			g_settings.enableGloss = atoi( val ) ? 1 : 0;
		else if ( _stricmp( line, "enableLuma" ) == 0 )
			g_settings.enableLuma = atoi( val ) ? 1 : 0;
		else if ( _stricmp( line, "maxTextureDim" ) == 0 )
		{
			int d = atoi( val );
			g_settings.maxTextureDim = ( d == 512 || d == 1024 || d == 2048 ) ? d : 1024;
		}
		else if ( _stricmp( line, "normalStrength" ) == 0 )
			g_settings.normalStrength = std::clamp( static_cast<float>( atof( val ) ), 0.0f, 3.0f );
		else if ( _stricmp( line, "specularStrength" ) == 0 )
			g_settings.specularStrength = std::clamp( static_cast<float>( atof( val ) ), 0.0f, 3.0f );
		else if ( _stricmp( line, "customDir" ) == 0 )
			CopyStr( g_customDir, sizeof( g_customDir ), val );
	}
	fclose( f );
}

struct MatToken
{
	std::string text;
	bool quoted = false;
};

bool NextMatToken( const std::string &buf, size_t &pos, MatToken &out )
{
	const size_t n = buf.size();
	while ( pos < n )
	{
		char c = buf[pos];
		if ( isspace( static_cast<unsigned char>( c ) ) )
		{
			++pos;
			continue;
		}
		if ( c == '/' && pos + 1 < n && buf[pos + 1] == '/' )
		{
			pos += 2;
			while ( pos < n && buf[pos] != '\n' )
				++pos;
			continue;
		}
		if ( c == '/' && pos + 1 < n && buf[pos + 1] == '*' )
		{
			pos += 2;
			while ( pos + 1 < n && !( buf[pos] == '*' && buf[pos + 1] == '/' ) )
				++pos;
			if ( pos + 1 < n )
				pos += 2;
			continue;
		}
		break;
	}
	if ( pos >= n )
		return false;

	out.text.clear();
	out.quoted = false;
	char c = buf[pos];
	if ( c == '{' || c == '}' )
	{
		out.text.push_back( c );
		++pos;
		return true;
	}
	if ( c == '"' )
	{
		out.quoted = true;
		++pos;
		while ( pos < n && buf[pos] != '"' )
		{
			if ( buf[pos] == '\r' || buf[pos] == '\n' )
				break;
			out.text.push_back( buf[pos++] );
		}
		if ( pos < n && buf[pos] == '"' )
			++pos;
		return true;
	}

	while ( pos < n )
	{
		char ch = buf[pos];
		if ( isspace( static_cast<unsigned char>( ch ) ) || ch == '{' || ch == '}' || ch == '"' )
			break;
		if ( ch == '/' && pos + 1 < n && ( buf[pos + 1] == '/' || buf[pos + 1] == '*' ) )
			break;
		out.text.push_back( ch );
		++pos;
	}
	return !out.text.empty();
}

void ParseScale2( const std::string &val, float &outX, float &outY )
{
	float x = 1.0f, y = 1.0f;
	int parsed = sscanf( val.c_str(), "%f %f", &x, &y );
	if ( parsed == 1 )
		y = x;
	if ( parsed >= 1 )
	{
		outX = x;
		outY = y;
	}
}

int ParseMatFile( const std::filesystem::path &filePath, const bj_host_ext_t *ext )
{
	FILE *f = _wfopen( filePath.wstring().c_str(), L"rb" );
	if ( !f )
		return 0;

	fseek( f, 0, SEEK_END );
	long sz = ftell( f );
	fseek( f, 0, SEEK_SET );
	if ( sz <= 0 || sz > 32 * 1024 * 1024 )
	{
		fclose( f );
		return 0;
	}

	std::string buf( static_cast<size_t>( sz ), '\0' );
	size_t readSz = fread( &buf[0], 1, static_cast<size_t>( sz ), f );
	fclose( f );
	buf.resize( readSz );

	// Skip UTF-8 BOM if present
	size_t pos = 0;
	if ( buf.size() >= 3 &&
	     static_cast<unsigned char>( buf[0] ) == 0xEF &&
	     static_cast<unsigned char>( buf[1] ) == 0xBB &&
	     static_cast<unsigned char>( buf[2] ) == 0xBF )
	{
		pos = 3;
	}

	std::string srcStr = filePath.string();
	NormalizeSlashes( srcStr );

	int registered = 0;
	MatToken tok;
	while ( NextMatToken( buf, pos, tok ) )
	{
		if ( !tok.quoted && ( tok.text == "{" || tok.text == "}" ) )
			continue;

		std::string matName = tok.text;
		NormalizeSlashes( matName );

		MatToken openBrace;
		if ( !NextMatToken( buf, pos, openBrace ) )
			break;
		if ( openBrace.quoted || openBrace.text != "{" )
		{
			// Unexpected token outside block; skip gracefully
			continue;
		}

		bj_material_desc_t desc{};
		// Sane defaults ONLY when omitted in .mat; explicit 0.0 values in .mat are preserved verbatim.
		desc.smoothness = 0.5f;
		desc.reflectScale = 0.35f;
		desc.reliefScale = 1.0f;
		desc.textureScaleX = 1.0f;
		desc.textureScaleY = 1.0f;
		desc.detailScaleX = 1.0f;
		desc.detailScaleY = 1.0f;
		CopyStr( desc.name, sizeof( desc.name ), matName );
		CopyStr( desc.sourceFile, sizeof( desc.sourceFile ), srcStr );

		int depth = 1;
		while ( depth > 0 && NextMatToken( buf, pos, tok ) )
		{
			if ( !tok.quoted && tok.text == "}" )
			{
				--depth;
				break;
			}
			if ( !tok.quoted && tok.text == "{" )
			{
				++depth;
				while ( depth > 1 && NextMatToken( buf, pos, tok ) )
				{
					if ( !tok.quoted && tok.text == "{" ) ++depth;
					else if ( !tok.quoted && tok.text == "}" ) --depth;
				}
				continue;
			}

			std::string key = tok.text;
			MatToken valTok;
			if ( !NextMatToken( buf, pos, valTok ) )
				break;
			if ( !valTok.quoted && valTok.text == "}" )
			{
				--depth;
				break;
			}
			if ( !valTok.quoted && valTok.text == "{" )
			{
				++depth;
				while ( depth > 1 && NextMatToken( buf, pos, tok ) )
				{
					if ( !tok.quoted && tok.text == "{" ) ++depth;
					else if ( !tok.quoted && tok.text == "}" ) --depth;
				}
				continue;
			}

			std::string val = valTok.text;
			if ( _stricmp( key.c_str(), "diffuseMap" ) == 0 )
			{
				if ( !IsPlaceholderMapPath( val ) )
				{
					NormalizeSlashes( val );
					CopyStr( desc.diffusePath, sizeof( desc.diffusePath ), val );
				}
			}
			else if ( _stricmp( key.c_str(), "normalMap" ) == 0 )
			{
				if ( !IsPlaceholderMapPath( val ) )
				{
					NormalizeSlashes( val );
					CopyStr( desc.normalPath, sizeof( desc.normalPath ), val );
				}
			}
			else if ( _stricmp( key.c_str(), "glossMap" ) == 0 )
			{
				if ( !IsPlaceholderMapPath( val ) )
				{
					NormalizeSlashes( val );
					CopyStr( desc.glossPath, sizeof( desc.glossPath ), val );
				}
			}
			else if ( _stricmp( key.c_str(), "bumpMap" ) == 0 )
			{
				if ( !IsPlaceholderMapPath( val ) )
				{
					NormalizeSlashes( val );
					CopyStr( desc.bumpPath, sizeof( desc.bumpPath ), val );
				}
			}
			else if ( _stricmp( key.c_str(), "LumaMap" ) == 0 )
			{
				if ( !IsPlaceholderMapPath( val ) )
				{
					NormalizeSlashes( val );
					CopyStr( desc.lumaPath, sizeof( desc.lumaPath ), val );
				}
			}
			else if ( _stricmp( key.c_str(), "detailmap" ) == 0 || _stricmp( key.c_str(), "detailMap" ) == 0 )
			{
				if ( !IsPlaceholderMapPath( val ) )
				{
					NormalizeSlashes( val );
					CopyStr( desc.detailPath, sizeof( desc.detailPath ), val );
				}
			}
			else if ( _stricmp( key.c_str(), "material" ) == 0 )
			{
				CopyStr( desc.surfaceMaterial, sizeof( desc.surfaceMaterial ), val );
			}
			else if ( _stricmp( key.c_str(), "smoothness" ) == 0 )
			{
				desc.smoothness = static_cast<float>( atof( val.c_str() ) );
			}
			else if ( _stricmp( key.c_str(), "reflectScale" ) == 0 )
			{
				desc.reflectScale = static_cast<float>( atof( val.c_str() ) );
			}
			else if ( _stricmp( key.c_str(), "refractScale" ) == 0 )
			{
				desc.refractScale = static_cast<float>( atof( val.c_str() ) );
			}
			else if ( _stricmp( key.c_str(), "reliefScale" ) == 0 )
			{
				desc.reliefScale = static_cast<float>( atof( val.c_str() ) );
			}
			else if ( _stricmp( key.c_str(), "aberrationScale" ) == 0 )
			{
				desc.aberrationScale = static_cast<float>( atof( val.c_str() ) );
			}
			else if ( _stricmp( key.c_str(), "textureScale" ) == 0 )
			{
				ParseScale2( val, desc.textureScaleX, desc.textureScaleY );
			}
			else if ( _stricmp( key.c_str(), "detailScale" ) == 0 )
			{
				ParseScale2( val, desc.detailScaleX, desc.detailScaleY );
			}
		}

		if ( desc.name[0] != '\0' && ext->materials && ext->materials->pfnRegisterMaterial( &desc ) )
			++registered;
	}

	return registered;
}

void CollectMatFilesFromDir( const std::filesystem::path &scriptsDir,
                             std::set<std::string> &seenPaths,
                             std::vector<std::filesystem::path> &outFiles )
{
	std::error_code ec;
	if ( !std::filesystem::exists( scriptsDir, ec ) || !std::filesystem::is_directory( scriptsDir, ec ) )
		return;

	std::vector<std::filesystem::path> found;
	for ( const auto &entry : std::filesystem::recursive_directory_iterator( scriptsDir, ec ) )
	{
		if ( ec )
			break;
		if ( !entry.is_regular_file( ec ) )
			continue;
		std::string ext = ToLowerAscii( entry.path().extension().string() );
		if ( ext == ".mat" )
			found.push_back( entry.path() );
	}
	std::sort( found.begin(), found.end() );
	for ( const auto &p : found )
	{
		std::filesystem::path can = std::filesystem::weakly_canonical( p, ec );
		std::string key = ToLowerAscii( ( ec ? p : can ).string() );
		if ( seenPaths.insert( key ).second )
			outFiles.push_back( p );
	}
}

void AddRootDirsCandidate( const char *dirStr, std::vector<std::filesystem::path> &dirs )
{
	if ( !dirStr || !*dirStr )
		return;
	std::error_code ec;
	std::filesystem::path p( dirStr );
	if ( !std::filesystem::exists( p, ec ) )
		return;
	dirs.push_back( p );
}

void ReloadAllMaterials( bool logResult )
{
	if ( !g_hostExt )
		return;

	if ( g_hostExt->materials )
	{
		g_hostExt->materials->pfnSetMaterialSettings( &g_settings );
		g_hostExt->materials->pfnClearMaterials();
	}

	std::vector<std::filesystem::path> rootDirs;
	char buf[260] = {};
	if ( gEditorfuncs.filesystemfuncs.pfnSys_GetModDirectory && Sys_GetModDirectory( buf, sizeof( buf ) ) )
		AddRootDirsCandidate( buf, rootDirs );
	buf[0] = '\0';
	if ( gEditorfuncs.filesystemfuncs.pfnSys_GetBaseDirectory && Sys_GetBaseDirectory( buf, sizeof( buf ) ) )
		AddRootDirsCandidate( buf, rootDirs );
	buf[0] = '\0';
	if ( gEditorfuncs.filesystemfuncs.pfnSys_GetFallbackDirectory && Sys_GetFallbackDirectory( buf, sizeof( buf ) ) )
		AddRootDirsCandidate( buf, rootDirs );

	std::set<std::string> seen;
	std::vector<std::filesystem::path> matFiles;
	for ( const auto &root : rootDirs )
	{
		CollectMatFilesFromDir( root / "scripts", seen, matFiles );
		CollectMatFilesFromDir( root / "materials", seen, matFiles );
	}

	if ( g_customDir[0] != '\0' )
	{
		std::filesystem::path custom( g_customDir );
		CollectMatFilesFromDir( custom, seen, matFiles );
		CollectMatFilesFromDir( custom / "scripts", seen, matFiles );
		CollectMatFilesFromDir( custom / "materials", seen, matFiles );
	}

	int totalMats = 0;
	for ( const auto &mf : matFiles )
		totalMats += ParseMatFile( mf, g_hostExt );

	g_lastLoadedFiles = static_cast<int>( matFiles.size() );
	g_lastLoadedMaterials = totalMats;

	if ( g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
		g_hostExt->ui->pfnInvalidateViewport();

	if ( logResult || totalMats > 0 )
	{
		char logBuf[256] = {};
		snprintf( logBuf, sizeof( logBuf ),
		          "MaterialLoader: loaded %d materials from %d .mat file(s)",
		          totalMats, g_lastLoadedFiles );
		LogHostOrSys( logBuf );
	}
}

void OnHostReload( void * /*userData*/ )
{
	ReloadAllMaterials( true );
}

void ActionReloadMaterials( int /*state*/ )
{
	if ( !g_hostExt )
	{
		Dialog_MessageBox( "Material Loader",
		                   "MaterialLoader.dll requires BlackJack host extensions (vpBlackJackExtInit).",
		                   DIALOG_MB_ICONWARNING );
		return;
	}
	ReloadAllMaterials( true );
}

void OnApplySettingsClicked()
{
	g_settings.enabled = ( Dialog_QueryArgumentInt( "enableMaterials" ) != 0 ) ? 1 : 0;
	g_settings.enableNormal = ( Dialog_QueryArgumentInt( "enableNormal" ) != 0 ) ? 1 : 0;
	g_settings.enableGloss = ( Dialog_QueryArgumentInt( "enableGloss" ) != 0 ) ? 1 : 0;
	g_settings.enableLuma = ( Dialog_QueryArgumentInt( "enableLuma" ) != 0 ) ? 1 : 0;
	g_settings.normalStrength = std::clamp( Dialog_QueryArgumentFloat( "normalStrength" ), 0.0f, 3.0f );
	g_settings.specularStrength = std::clamp( Dialog_QueryArgumentFloat( "specularStrength" ), 0.0f, 3.0f );

	int dimIdx = Dialog_QueryArgumentInt( "maxTexDim" );
	if ( dimIdx == 0 ) g_settings.maxTextureDim = 512;
	else if ( dimIdx == 2 ) g_settings.maxTextureDim = 2048;
	else g_settings.maxTextureDim = 1024;

	Dialog_QueryArgument( "customDir", g_customDir, sizeof( g_customDir ) );
	SaveConfig();
	ReloadAllMaterials( true );

	Dialog_Printf( "Applied: %d materials from %d .mat file(s), maxDim=%d px.",
	               g_lastLoadedMaterials, g_lastLoadedFiles, g_settings.maxTextureDim );
}

void ActionMaterialSettings( int /*state*/ )
{
	if ( !g_hostExt )
	{
		Dialog_MessageBox( "Material Loader Settings",
		                   "MaterialLoader.dll requires BlackJack host extensions (vpBlackJackExtInit).",
		                   DIALOG_MB_ICONWARNING );
		return;
	}

	if ( g_hostExt->materials )
		g_hostExt->materials->pfnGetMaterialSettings( &g_settings );
	int dimIdx = ( g_settings.maxTextureDim <= 512 ) ? 0 : ( ( g_settings.maxTextureDim >= 2048 ) ? 2 : 1 );

	Dialog_Begin( "Material Loader Settings" );
	Dialog_AddCheckBox( "enableMaterials", "Enable .mat materials in 3D viewport", g_settings.enabled != 0, 0 );
	Dialog_AddCheckBox( "enableNormal", "Normal maps (normalMap / bumpMap)", g_settings.enableNormal != 0, 0 );
	Dialog_AddCheckBox( "enableGloss", "Gloss / metalness / specular (glossMap)", g_settings.enableGloss != 0, 0 );
	Dialog_AddCheckBox( "enableLuma", "Emissive glow maps (LumaMap)", g_settings.enableLuma != 0, 0 );
	Dialog_AddSpinBoxFloat( "normalStrength", "Normal strength", g_settings.normalStrength, 0.0f, 3.0f, 0.1f, 0 );
	Dialog_AddSpinBoxFloat( "specularStrength", "Specular strength", g_settings.specularStrength, 0.0f, 3.0f, 0.1f, 0 );
	Dialog_AddComboBox( "maxTexDim", "Max material texture resolution", dimIdx, "512 px\n1024 px\n2048 px", 0 );
	Dialog_AddDirectoryEdit( "customDir", "Additional scripts/.mat directory (optional)", g_customDir, 0 );
	Dialog_InitInternalCommand( "Apply & Reload", OnApplySettingsClicked );
	Dialog_Printf( "Currently active: %d materials from %d .mat file(s).",
	               g_lastLoadedMaterials, g_lastLoadedFiles );
	Dialog_End();
}

pluginActionDesc_t g_actionReloadMaterials = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"MaterialLoaderReload",
#endif
	"&Reload .mat Materials",
	"Scans scripts/*.mat files in the active game directories and refreshes 3D viewport shaders",
	"Material Loader",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	0,
	ActionReloadMaterials
};

pluginActionDesc_t g_actionMaterialSettings = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"MaterialLoaderSettings",
#endif
	"&Material Loader Settings...",
	"Configures normal, gloss, luma, resolution limits, and extra .mat directories",
	"Material Loader",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	1,
	ActionMaterialSettings
};

} // namespace

} // namespace matloader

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
	registerAction( &matloader::g_actionReloadMaterials, pluginManager );
	registerAction( &matloader::g_actionMaterialSettings, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version != BJ_HOST_EXT_VERSION || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;

	matloader::g_hostExt = hostExt;
	matloader::LoadConfig();
	if ( hostExt->materials )
	{
		hostExt->materials->pfnSetMaterialSettings( &matloader::g_settings );
		hostExt->materials->pfnRegisterReloadHandler( &matloader::OnHostReload, nullptr );
	}
	matloader::ReloadAllMaterials( false );
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kMat = {
			"MaterialLoader.reload",
			"Mats",
			"Reload Materials (.mat)",
			"mat",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { matloader::ActionReloadMaterials( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kMat );
	}
	return 0;
}
