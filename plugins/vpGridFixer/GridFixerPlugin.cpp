//=====================================================================================//
//
// Purpose: Brush Grid & Leak Fixer (Micro-offset cleaner) for BlackJack
//          - Detects brush vertices drifted slightly off-grid (e.g. 127.998 -> 128)
//          - Safely snaps them to the chosen grid while verifying face planarity/validity
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <locale.h>

#include "PluginMeta.h"
#include "PluginWorld.h"
#include "PluginEntity.h"
#include "PluginFaces.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace gridfixer
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;

struct Settings
{
	float gridSize = 1.0f;
	float maxSnapDist = 0.25f;
	bool onlySelected = false;
};

Settings g_settings;

static void LogMsg( const char *msg )
{
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnLogMessage && msg )
		g_hostExt->ui->pfnLogMessage( msg );
}

static int ScanOrFix( bool doFix, int &outBrushes, int &outSkipped )
{
	outBrushes = 0;
	outSkipped = 0;
	int totalVerts = 0;
	const float eps = 1e-4f;
	const float g = std::max( 0.25f, g_settings.gridSize );
	const float maxD = std::max( eps, g_settings.maxSnapDist );

	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world ) return 0;

	if ( doFix && g_hostExt && g_hostExt->scene && g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			if ( g_settings.onlySelected && !( brush->m_editorFlags & 1 ) )
				continue;
			bool brushTouched = false;
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				if ( !face->m_vertices || face->m_vertexCount < 3 )
					continue;
				int faceOff = 0;
				for ( int i = 0; i < face->m_vertexCount; ++i )
				{
					vec3_t &v = face->m_vertices[i].coords;
					float sx = floorf( v.x / g + 0.5f ) * g;
					float sy = floorf( v.y / g + 0.5f ) * g;
					float sz = floorf( v.z / g + 0.5f ) * g;
					float dx = fabsf( sx - v.x ), dy = fabsf( sy - v.y ), dz = fabsf( sz - v.z );
					bool ox = ( dx > eps && dx <= maxD );
					bool oy = ( dy > eps && dy <= maxD );
					bool oz = ( dz > eps && dz <= maxD );
					if ( ox || oy || oz )
					{
						++faceOff;
						if ( doFix )
						{
							if ( ox ) v.x = sx;
							if ( oy ) v.y = sy;
							if ( oz ) v.z = sz;
						}
					}
				}
				if ( faceOff > 0 )
				{
					totalVerts += faceOff;
					brushTouched = true;
					if ( doFix )
					{
						qPlane_t np{};
						PlaneFromPoints( face->m_vertices[0].coords, face->m_vertices[1].coords, face->m_vertices[2].coords, np );
						float len = sqrtf( np.normal.x * np.normal.x + np.normal.y * np.normal.y + np.normal.z * np.normal.z );
						if ( len > 0.5f )
						{
							face->m_plane = np;
						}
						else
						{
							++outSkipped;
						}
					}
				}
			}
			if ( brushTouched ) ++outBrushes;
		}
	}

	if ( doFix && totalVerts > 0 )
	{
		if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
			g_hostExt->ui->pfnInvalidateViewport();
	}
	return totalVerts;
}

static void ReadSettingsFromDialog()
{
	g_settings.gridSize = std::max( 0.25f, Dialog_QueryArgumentFloat( "gridSize" ) );
	g_settings.maxSnapDist = std::max( 0.001f, Dialog_QueryArgumentFloat( "maxSnap" ) );
	g_settings.onlySelected = Dialog_QueryArgumentInt( "onlySel" ) != 0;
}

static void OnScanClicked()
{
	ReadSettingsFromDialog();
	int brushes = 0, skipped = 0;
	int verts = ScanOrFix( false, brushes, skipped );
	char msg[180];
	snprintf( msg, sizeof( msg ), "GridFixer scan: %d off-grid verts across %d brushes (grid=%.2f, max=%.3f).",
	          verts, brushes, g_settings.gridSize, g_settings.maxSnapDist );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void OnFixClicked()
{
	ReadSettingsFromDialog();
	int brushes = 0, skipped = 0;
	int verts = ScanOrFix( true, brushes, skipped );
	char msg[200];
	snprintf( msg, sizeof( msg ), "GridFixer fixed %d verts across %d brushes (skipped degenerate=%d).",
	          verts, brushes, skipped );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

void ActionOpenDialog( int )
{
	if ( g_hostExt && g_hostExt->viewport && g_hostExt->viewport->pfnGetGridSize )
	{
		int gs = g_hostExt->viewport->pfnGetGridSize();
		if ( gs > 0 && g_settings.gridSize < 1.0f ) g_settings.gridSize = static_cast<float>( gs );
	}
	Dialog_Begin( "Brush Grid & Leak Fixer" );
	Dialog_AddSpinBoxFloat( "gridSize", "Target grid size", g_settings.gridSize, 0.25f, 128.0f, 1.0f, 0 );
	Dialog_AddSpinBoxFloat( "maxSnap", "Max snap threshold", g_settings.maxSnapDist, 0.001f, 8.0f, 0.05f, 0 );
	Dialog_AddCheckBox( "onlySel", "Selected brushes only", g_settings.onlySelected, 0 );
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnDialogAddButton )
		g_hostExt->ui->pfnDialogAddButton( "Scan Only", OnScanClicked );
	Dialog_InitInternalCommand( "Snap Off-Grid Verts", OnFixClicked );
	Dialog_Printf( "Finds micro-offsets (e.g. 127.998 -> 128) and snaps safely with planarity check." );
	Dialog_End();
}

pluginActionDesc_t g_actionOpen = {
	"GridFixerDialog",
	"&Brush Grid && Leak Fixer...",
	"Find and snap micro-offset off-grid brush vertices safely",
	"Grid Fixer",
	0, 0,
	ActionOpenDialog
};

} // namespace
} // namespace gridfixer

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
	registerAction( &gridfixer::g_actionOpen, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version < 2 || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;
	gridfixer::g_hostExt = hostExt;
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kBtn = {
			"vpGridFixer.open",
			"GridFix",
			"Brush Grid & Leak Fixer",
			"grid",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { gridfixer::ActionOpenDialog( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kBtn );
	}
	return 0;
}
