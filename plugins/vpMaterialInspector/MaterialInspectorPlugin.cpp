//=====================================================================================//
//
// Purpose: Material / Surface Inspector & Batch Replacer for BlackJack
//          - Report textures actually used on the map (face count, surface area, .mat status)
//          - Batch replace texture name (all or selected brushes)
//          - Batch reset/adjust UV scale & shift
//          - Auto-fit UV scale to .mat diffuse resolution (vs reference WAD size)
//          - Generate starter .mat template file for a new texture
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <locale.h>
#include <map>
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

namespace matinsp
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;

struct Settings
{
	char findTex[64] = "";
	char replaceTex[64] = "";
	bool onlySelected = false;
	float scaleX = 1.0f;
	float scaleY = 1.0f;
	float refWadSize = 128.0f;
	char templateName[64] = "new_surface";
	char templatePath[260] = "new_surface.mat";
};

Settings g_settings;

static void LogMsg( const char *msg )
{
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnLogMessage && msg )
		g_hostExt->ui->pfnLogMessage( msg );
}

static std::string ToUpper( std::string s )
{
	for ( char &c : s )
		c = static_cast<char>( toupper( static_cast<unsigned char>( c ) ) );
	return s;
}

static float ComputeFaceArea( const qFace_t *face )
{
	if ( !face || !face->m_vertices || face->m_vertexCount < 3 )
		return 0.0f;
	float area = 0.0f;
	const vec3_t &v0 = face->m_vertices[0].coords;
	for ( int i = 1; i + 1 < face->m_vertexCount; ++i )
	{
		vec3_t e1 = face->m_vertices[i].coords - v0;
		vec3_t e2 = face->m_vertices[i + 1].coords - v0;
		vec3_t cr;
		CrossProduct( e1, e2, cr );
		area += 0.5f * sqrtf( cr.x * cr.x + cr.y * cr.y + cr.z * cr.z );
	}
	return area;
}

struct TexStat
{
	std::string name;
	int faces = 0;
	double area = 0.0;
	bool hasMat = false;
};

static std::vector<TexStat> CollectStats( bool onlySel )
{
	std::map<std::string, TexStat> byName;
	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
		return {};

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			if ( onlySel && !( brush->m_editorFlags & 1 ) )
				continue;
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				const char *tn = face->m_texDef.m_textureName;
				if ( !tn || !tn[0] )
					continue;
				std::string key = ToUpper( tn );
				TexStat &st = byName[key];
				if ( st.name.empty() )
				{
					st.name = tn;
					if ( g_hostExt && g_hostExt->materials && g_hostExt->materials->pfnFindMaterial )
					{
						bj_material_desc_t md{};
						st.hasMat = ( g_hostExt->materials->pfnFindMaterial( tn, nullptr, &md ) != 0 );
					}
				}
				st.faces++;
				st.area += ComputeFaceArea( face );
			}
		}
	}

	std::vector<TexStat> out;
	out.reserve( byName.size() );
	for ( auto &kv : byName )
		out.push_back( kv.second );
	std::sort( out.begin(), out.end(), []( const TexStat &a, const TexStat &b ) {
		return a.faces > b.faces;
	} );
	return out;
}

static void ReportUsedTextures()
{
	auto stats = CollectStats( g_settings.onlySelected );
	int matCount = 0;
	for ( const auto &s : stats )
		if ( s.hasMat ) ++matCount;

	char hdr[256];
	snprintf( hdr, sizeof( hdr ), "MaterialInspector: %zu unique textures used (%d with .mat):", stats.size(), matCount );
	LogMsg( hdr );
	size_t show = std::min<size_t>( stats.size(), 40 );
	for ( size_t i = 0; i < show; ++i )
	{
		char line[256];
		snprintf( line, sizeof( line ), "  %-24s  faces=%-5d  area=%.0f  %s",
		          stats[i].name.c_str(), stats[i].faces, stats[i].area, stats[i].hasMat ? "[.mat]" : "[wad]" );
		LogMsg( line );
	}
	if ( stats.size() > show )
	{
		char more[96];
		snprintf( more, sizeof( more ), "  ... and %zu more textures", stats.size() - show );
		LogMsg( more );
	}
	Dialog_Printf( "Found %zu textures (%d with .mat). Details written to log.", stats.size(), matCount );
}

static void OnInspectClicked()
{
	g_settings.onlySelected = Dialog_QueryArgumentInt( "onlySel" ) != 0;
	ReportUsedTextures();
}

static void OnBatchReplaceClicked()
{
	Dialog_QueryArgument( "findTex", g_settings.findTex, sizeof( g_settings.findTex ) );
	Dialog_QueryArgument( "replaceTex", g_settings.replaceTex, sizeof( g_settings.replaceTex ) );
	g_settings.onlySelected = Dialog_QueryArgumentInt( "onlySel" ) != 0;

	if ( !g_settings.findTex[0] || !g_settings.replaceTex[0] )
	{
		Dialog_Printf( "Enter both Find and Replace texture names." );
		return;
	}

	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
	{
		Dialog_Printf( "No active map." );
		return;
	}

	std::string targetKey = ToUpper( g_settings.findTex );
	int changed = 0;
	if ( g_hostExt && g_hostExt->scene && g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			if ( g_settings.onlySelected && !( brush->m_editorFlags & 1 ) )
				continue;
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				if ( ToUpper( face->m_texDef.m_textureName ) == targetKey )
				{
					strncpy( face->m_texDef.m_textureName, g_settings.replaceTex, sizeof( face->m_texDef.m_textureName ) - 1 );
					face->m_texDef.m_textureName[sizeof( face->m_texDef.m_textureName ) - 1] = '\0';
					++changed;
				}
			}
		}
	}

	if ( changed > 0 )
	{
		if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
			g_hostExt->ui->pfnInvalidateViewport();
	}
	char msg[160];
	snprintf( msg, sizeof( msg ), "Replaced %d faces (%s -> %s).", changed, g_settings.findTex, g_settings.replaceTex );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void OnAutoFitMatScaleClicked()
{
	g_settings.onlySelected = Dialog_QueryArgumentInt( "onlySel" ) != 0;
	g_settings.refWadSize = std::max( 16.0f, Dialog_QueryArgumentFloat( "refWadSize" ) );
	if ( !g_hostExt || !g_hostExt->materials || !g_hostExt->materials->pfnFindMaterial )
	{
		Dialog_Printf( "MaterialLoader / BJextAPI materials interface unavailable." );
		return;
	}

	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
		return;

	std::map<std::string, float> scaleCache;
	int updated = 0;

	if ( g_hostExt->scene && g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			if ( g_settings.onlySelected && !( brush->m_editorFlags & 1 ) )
				continue;
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				const char *tn = face->m_texDef.m_textureName;
				if ( !tn || !tn[0] ) continue;
				std::string key = ToUpper( tn );
				float targetScale = -1.0f;
				auto it = scaleCache.find( key );
				if ( it != scaleCache.end() )
				{
					targetScale = it->second;
				}
				else
				{
					bj_material_desc_t md{};
					if ( g_hostExt->materials->pfnFindMaterial( tn, nullptr, &md ) && md.diffusePath[0] &&
					     g_hostExt->materials->pfnDecodeImageFile && g_hostExt->materials->pfnFreeDecodedImage )
					{
						bj_decoded_image_t img{};
						if ( g_hostExt->materials->pfnDecodeImageFile( md.diffusePath, 2048, &img ) && img.width > 0 )
						{
							targetScale = g_settings.refWadSize / static_cast<float>( img.width );
							if ( targetScale < 0.05f ) targetScale = 0.05f;
							if ( targetScale > 4.0f ) targetScale = 4.0f;
						}
						if ( img.rgba ) g_hostExt->materials->pfnFreeDecodedImage( &img );
					}
					scaleCache[key] = targetScale;
				}
				if ( targetScale > 0.0f )
				{
					face->m_texDef.m_scale.x = targetScale;
					face->m_texDef.m_scale.y = targetScale;
					++updated;
				}
			}
		}
	}

	if ( updated > 0 )
	{
		if ( g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
			g_hostExt->ui->pfnInvalidateViewport();
	}
	char msg[160];
	snprintf( msg, sizeof( msg ), "Auto-fit .mat scale on %d faces (ref=%.0f).", updated, g_settings.refWadSize );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void OnGenerateTemplateClicked()
{
	Dialog_QueryArgument( "tplName", g_settings.templateName, sizeof( g_settings.templateName ) );
	std::string outPath = std::string( g_settings.templateName ) + ".mat";

	std::ofstream out( outPath, std::ios::out | std::ios::trunc );
	if ( !out.is_open() )
	{
		Dialog_Printf( "Failed to write %s", outPath.c_str() );
		return;
	}
	out << "materials/" << g_settings.templateName << "\n{\n"
	    << "\tdiffuseMap \"textures/" << g_settings.templateName << ".dds\"\n"
	    << "\tnormalMap  \"textures/" << g_settings.templateName << "_norm.dds\"\n"
	    << "\tglossMap   \"textures/" << g_settings.templateName << "_gloss.dds\"\n"
	    << "\tsmoothness 0.35\n"
	    << "\treflectScale 0.1\n"
	    << "\treliefScale 1.0\n"
	    << "}\n";
	out.close();
	char msg[200];
	snprintf( msg, sizeof( msg ), "Generated .mat template: %s", outPath.c_str() );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void OnApplyScaleShiftClicked()
{
	g_settings.onlySelected = Dialog_QueryArgumentInt( "onlySel" ) != 0;
	g_settings.scaleX = Dialog_QueryArgumentFloat( "scaleX" );
	g_settings.scaleY = Dialog_QueryArgumentFloat( "scaleY" );
	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world ) return;

	if ( g_hostExt && g_hostExt->scene && g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	int count = 0;
	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			if ( g_settings.onlySelected && !( brush->m_editorFlags & 1 ) )
				continue;
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				face->m_texDef.m_scale.x = ( fabsf( g_settings.scaleX ) > 1e-4f ) ? g_settings.scaleX : 1.0f;
				face->m_texDef.m_scale.y = ( fabsf( g_settings.scaleY ) > 1e-4f ) ? g_settings.scaleY : 1.0f;
				face->m_texDef.m_UAxis.w = 0.0f;
				face->m_texDef.m_VAxis.w = 0.0f;
				++count;
			}
		}
	}
	if ( count > 0 )
	{
		if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
			g_hostExt->ui->pfnInvalidateViewport();
	}
	Dialog_Printf( "Applied scale (%.2f, %.2f) & reset shift on %d faces.", g_settings.scaleX, g_settings.scaleY, count );
}

void ActionOpenDialog( int )
{
	Dialog_Begin( "Material / Surface Inspector & Batch Replacer" );
	Dialog_AddCheckBox( "onlySel", "Selected brushes only", g_settings.onlySelected, 0 );
	Dialog_AddTextEdit( "findTex", "Find texture", g_settings.findTex, 0 );
	Dialog_AddTextEdit( "replaceTex", "Replace with", g_settings.replaceTex, 0 );
	Dialog_AddSpinBoxFloat( "scaleX", "Batch Scale X", g_settings.scaleX, 0.05f, 16.0f, 0.05f, 0 );
	Dialog_AddSpinBoxFloat( "scaleY", "Batch Scale Y", g_settings.scaleY, 0.05f, 16.0f, 0.05f, 0 );
	Dialog_AddSpinBoxFloat( "refWadSize", "Reference WAD size for .mat auto-fit", g_settings.refWadSize, 16.0f, 1024.0f, 16.0f, 0 );
	Dialog_AddTextEdit( "tplName", "New .mat template name", g_settings.templateName, 0 );
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnDialogAddButton )
	{
		g_hostExt->ui->pfnDialogAddButton( "Inspect Used", OnInspectClicked );
		g_hostExt->ui->pfnDialogAddButton( "Batch Replace", OnBatchReplaceClicked );
		g_hostExt->ui->pfnDialogAddButton( "Apply Scale/Shift", OnApplyScaleShiftClicked );
		g_hostExt->ui->pfnDialogAddButton( "Auto-Fit .mat Scale", OnAutoFitMatScaleClicked );
		g_hostExt->ui->pfnDialogAddButton( "Generate .mat", OnGenerateTemplateClicked );
	}
	Dialog_Printf( "Click 'Inspect Used' to list map textures + area + .mat status." );
	Dialog_End();
}

void ActionQuickInspect( int )
{
	ReportUsedTextures();
}

pluginActionDesc_t g_actionOpen = {
	"MatInspectorDialog",
	"&Material Inspector && Replacer...",
	"Inspect used textures/area, batch replace, auto-fit .mat scale, generate .mat templates",
	"Material Inspector",
	0, 0,
	ActionOpenDialog
};

pluginActionDesc_t g_actionInspect = {
	"MatInspectorQuick",
	"&List Used Textures in Log",
	"Print all textures used on the map with face counts and world area",
	"Material Inspector",
	0, 1,
	ActionQuickInspect
};

} // namespace
} // namespace matinsp

DLL_EXPORT int vpMain( plugin_funcs_t *editorFuncs, int editorPluginVersion )
{
	if ( !editorFuncs || editorFuncs->m_intefaceVersion < sizeof( plugin_funcs_t ) )
		return -1;
	if ( editorPluginVersion != PLUGIN_VERSION )
		return PLUGIN_VERSION;
	size_t copySize = editorFuncs->m_intefaceVersion;
	if ( copySize > sizeof( gEditorfuncs ) ) copySize = sizeof( gEditorfuncs );
	memcpy( &gEditorfuncs, editorFuncs, copySize );
	setlocale( LC_ALL, "C" );
	return 0;
}

DLL_EXPORT int vpEnumActions( pfnRegisterAction registerAction, void *pluginManager )
{
	registerAction( &matinsp::g_actionOpen, pluginManager );
	registerAction( &matinsp::g_actionInspect, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version < 2 || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;
	matinsp::g_hostExt = hostExt;
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kBtn = {
			"vpMaterialInspector.open",
			"MatInsp",
			"Material / Surface Inspector & Batch Replacer",
			"mat",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { matinsp::ActionOpenDialog( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kBtn );
	}
	return 0;
}
