//=====================================================================================//
//
// Purpose: Arch / Pipe / Curve UV Auto-Aligner for BlackJack
//          - Seamlessly wraps UVs along arches, pipes, cylinders, and curved walls
//            by ordering curved faces along the arc and accumulating edge arc length.
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <locale.h>
#include <vector>

#include "PluginMeta.h"
#include "PluginWorld.h"
#include "PluginEntity.h"
#include "PluginFaces.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace curveuv
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;

struct Settings
{
	int curveAxis = 2; // 0=X, 1=Y, 2=Z (axis perpendicular to the curve ring)
	float texScaleU = 1.0f;
	float texScaleV = 1.0f;
	float startShiftU = 0.0f;
	float startShiftV = 0.0f;
};

Settings g_settings;

static void LogMsg( const char *msg )
{
	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnLogMessage && msg )
		g_hostExt->ui->pfnLogMessage( msg );
}

static vec3_t FaceCenter( const qFace_t *f )
{
	vec3_t c = { 0, 0, 0 };
	if ( !f || !f->m_vertices || f->m_vertexCount <= 0 ) return c;
	for ( int i = 0; i < f->m_vertexCount; ++i )
		c = c + f->m_vertices[i].coords;
	float inv = 1.0f / static_cast<float>( f->m_vertexCount );
	return { c.x * inv, c.y * inv, c.z * inv };
}

static float FaceSpanAlongDir( const qFace_t *f, const vec3_t &dir )
{
	if ( !f || !f->m_vertices || f->m_vertexCount < 2 ) return 0.0f;
	float mn = 1e30f, mx = -1e30f;
	for ( int i = 0; i < f->m_vertexCount; ++i )
	{
		float d = DotProduct( f->m_vertices[i].coords, dir );
		if ( d < mn ) mn = d;
		if ( d > mx ) mx = d;
	}
	return std::max( 0.0f, mx - mn );
}

static float FaceMinAlongDir( const qFace_t *f, const vec3_t &dir )
{
	if ( !f || !f->m_vertices || f->m_vertexCount < 1 ) return 0.0f;
	float mn = 1e30f;
	for ( int i = 0; i < f->m_vertexCount; ++i )
	{
		float d = DotProduct( f->m_vertices[i].coords, dir );
		if ( d < mn ) mn = d;
	}
	return mn;
}

static void RunAlign()
{
	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world ) return;

	vec3_t ringAxis = ( g_settings.curveAxis == 0 ) ? vec3_t{ 1, 0, 0 }
	                : ( g_settings.curveAxis == 1 ) ? vec3_t{ 0, 1, 0 }
	                                                : vec3_t{ 0, 0, 1 };

	struct FaceItem
	{
		qFace_t *face;
		vec3_t center;
		float angle;
	};
	std::vector<FaceItem> items;
	vec3_t sumCenter = { 0, 0, 0 };

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		for ( qBrush_t *brush = ent->m_brushList; brush; brush = brush->next )
		{
			if ( !( brush->m_editorFlags & 1 ) ) continue;
			for ( qFace_t *face = brush->m_faceList; face; face = face->next )
			{
				if ( !face->m_vertices || face->m_vertexCount < 3 ) continue;
				vec3_t n = face->m_plane.normal;
				VectorNormalize( n );
				// Skip cap faces nearly parallel to the curve ring axis
				if ( fabsf( DotProduct( n, ringAxis ) ) > 0.85f ) continue;
				vec3_t fc = FaceCenter( face );
				items.push_back( { face, fc, 0.0f } );
				sumCenter = sumCenter + fc;
			}
		}
	}

	if ( items.empty() )
	{
		Dialog_Printf( "Select cylinder/arch/pipe brushes first (no curved faces found)." );
		return;
	}

	float invN = 1.0f / static_cast<float>( items.size() );
	vec3_t pivot = { sumCenter.x * invN, sumCenter.y * invN, sumCenter.z * invN };

	vec3_t refU = ( g_settings.curveAxis == 2 ) ? vec3_t{ 1, 0, 0 }
	            : ( g_settings.curveAxis == 1 ) ? vec3_t{ 1, 0, 0 }
	                                            : vec3_t{ 0, 1, 0 };
	vec3_t refV;
	CrossProduct( ringAxis, refU, refV );
	VectorNormalize( refV );

	for ( auto &it : items )
	{
		vec3_t d = it.center - pivot;
		it.angle = atan2f( DotProduct( d, refV ), DotProduct( d, refU ) );
	}
	std::sort( items.begin(), items.end(), []( const FaceItem &a, const FaceItem &b ) {
		return a.angle < b.angle;
	} );

	if ( g_hostExt && g_hostExt->scene && g_hostExt->scene->pfnPushUndo )
		g_hostExt->scene->pfnPushUndo();

	const float su = ( fabsf( g_settings.texScaleU ) > 1e-4f ) ? g_settings.texScaleU : 1.0f;
	const float sv = ( fabsf( g_settings.texScaleV ) > 1e-4f ) ? g_settings.texScaleV : 1.0f;
	float accumU = g_settings.startShiftU;

	for ( auto &it : items )
	{
		qFace_t *f = it.face;
		vec3_t n = f->m_plane.normal;
		VectorNormalize( n );
		vec3_t tangent;
		CrossProduct( ringAxis, n, tangent );
		if ( sqrtf( DotProduct( tangent, tangent ) ) < 1e-4f ) continue;
		VectorNormalize( tangent );

		float minProj = FaceMinAlongDir( f, tangent );
		float span = FaceSpanAlongDir( f, tangent );

		f->m_texDef.m_UAxis.x = tangent.x;
		f->m_texDef.m_UAxis.y = tangent.y;
		f->m_texDef.m_UAxis.z = tangent.z;
		f->m_texDef.m_UAxis.w = accumU - minProj / su;

		f->m_texDef.m_VAxis.x = ringAxis.x;
		f->m_texDef.m_VAxis.y = ringAxis.y;
		f->m_texDef.m_VAxis.z = ringAxis.z;
		f->m_texDef.m_VAxis.w = g_settings.startShiftV;

		f->m_texDef.m_scale.x = su;
		f->m_texDef.m_scale.y = sv;
		f->m_texDef.m_rotate = 0.0f;

		accumU += span / su;
	}

	if ( g_hostExt && g_hostExt->ui && g_hostExt->ui->pfnInvalidateViewport )
		g_hostExt->ui->pfnInvalidateViewport();

	char msg[160];
	snprintf( msg, sizeof( msg ), "CurveUV aligned %zu faces seamlessly (total arc=%.1f px).", items.size(), accumU - g_settings.startShiftU );
	LogMsg( msg );
	Dialog_Printf( "%s", msg );
}

static void OnAlignClicked()
{
	g_settings.curveAxis = Dialog_QueryArgumentInt( "curveAxis" );
	g_settings.texScaleU = Dialog_QueryArgumentFloat( "scaleU" );
	g_settings.texScaleV = Dialog_QueryArgumentFloat( "scaleV" );
	g_settings.startShiftU = Dialog_QueryArgumentFloat( "shiftU" );
	g_settings.startShiftV = Dialog_QueryArgumentFloat( "shiftV" );
	RunAlign();
}

void ActionOpenDialog( int )
{
	Dialog_Begin( "Arch / Pipe / Curve UV Auto-Aligner" );
	Dialog_AddComboBox( "curveAxis", "Ring axis (pipe/cylinder axis)", g_settings.curveAxis, "X Axis\nY Axis\nZ Axis", 0 );
	Dialog_AddSpinBoxFloat( "scaleU", "Scale U (along curve)", g_settings.texScaleU, 0.05f, 16.0f, 0.05f, 0 );
	Dialog_AddSpinBoxFloat( "scaleV", "Scale V (along axis)", g_settings.texScaleV, 0.05f, 16.0f, 0.05f, 0 );
	Dialog_AddSpinBoxFloat( "shiftU", "Start Shift U", g_settings.startShiftU, -4096.0f, 4096.0f, 1.0f, 0 );
	Dialog_AddSpinBoxFloat( "shiftV", "Start Shift V", g_settings.startShiftV, -4096.0f, 4096.0f, 1.0f, 0 );
	Dialog_InitInternalCommand( "Auto-Align Curve UVs", OnAlignClicked );
	Dialog_Printf( "Select curved/cylinder/arch brushes and click Auto-Align." );
	Dialog_End();
}

pluginActionDesc_t g_actionOpen = {
	"CurveUVDialog",
	"&Curve / Arch UV Auto-Aligner...",
	"Seamlessly align UVs along selected arches, pipes, cylinders, and curved walls",
	"Curve UV",
	0, 0,
	ActionOpenDialog
};

} // namespace
} // namespace curveuv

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
	registerAction( &curveuv::g_actionOpen, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version < 2 || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;
	curveuv::g_hostExt = hostExt;
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kBtn = {
			"vpCurveUV.open",
			"CurveUV",
			"Arch / Pipe / Curve UV Auto-Aligner",
			"uv",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { curveuv::ActionOpenDialog( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kBtn );
	}
	return 0;
}
