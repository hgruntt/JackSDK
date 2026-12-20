//=====================================================================================//
//
// Purpose: Live Fog & Skybox Atmosphere Previewer plugin for BlackJack
//
//=====================================================================================//

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale.h>

#include "PluginMeta.h"
#include "PluginWorld.h"
#include "PluginEntity.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace fogpreview
{

namespace
{

const bj_host_ext_t *g_hostExt = nullptr;

bj_fog_state_t MakeDefaultFogState()
{
	bj_fog_state_t s{};
	s.enabled = 1;
	s.fogMode = 0; // Linear
	s.startDist = 128.0f;
	s.endDist = 2048.0f;
	s.density = 0.0015f;
	s.colorR = 90.0f / 255.0f;
	s.colorG = 105.0f / 255.0f;
	s.colorB = 125.0f / 255.0f;
	s.overrideSkyColor = 0;
	s.skyR = 46.0f / 255.0f;
	s.skyG = 77.0f / 255.0f;
	s.skyB = 133.0f / 255.0f;
	return s;
}

bj_fog_state_t g_state = MakeDefaultFogState();
bool g_initializedFromMap = false;

const char *GetKV( const qEntity_t *ent, const char *key )
{
	if ( !ent || !key )
		return nullptr;
	for ( epair_t *ep = ent->epairs; ep; ep = ep->next )
	{
		if ( ep->key && ep->value && _stricmp( ep->key, key ) == 0 )
			return ep->value;
	}
	return nullptr;
}

bool ParseRGB255( const char *str, float &r, float &g, float &b )
{
	if ( !str || !*str )
		return false;
	float rr = 0.0f, gg = 0.0f, bb = 0.0f;
	if ( sscanf( str, "%f %f %f", &rr, &gg, &bb ) >= 3 )
	{
		r = std::clamp( rr / 255.0f, 0.0f, 1.0f );
		g = std::clamp( gg / 255.0f, 0.0f, 1.0f );
		b = std::clamp( bb / 255.0f, 0.0f, 1.0f );
		return true;
	}
	return false;
}

void ApplyFogToHost()
{
	if ( g_hostExt && g_hostExt->render->pfnSetEnvironment )
		g_hostExt->render->pfnSetEnvironment( &g_state );
}

bool ReadFogFromMap( bj_fog_state_t &out )
{
	bool found = false;
	qEntity_t *fogEnt = Entity_FindByClassname( nullptr, "env_fog" );
	if ( fogEnt )
	{
		found = true;
		out.enabled = 1;
		if ( const char *v = GetKV( fogEnt, "rendercolor" ) )
			ParseRGB255( v, out.colorR, out.colorG, out.colorB );
		if ( const char *v = GetKV( fogEnt, "startdist" ) )
			out.startDist = std::clamp( static_cast<float>( atof( v ) ), 0.0f, 4096.0f );
		else if ( const char *v2 = GetKV( fogEnt, "fogstart" ) )
			out.startDist = std::clamp( static_cast<float>( atof( v2 ) ), 0.0f, 4096.0f );

		if ( const char *v = GetKV( fogEnt, "enddist" ) )
			out.endDist = std::clamp( static_cast<float>( atof( v ) ), 64.0f, 8192.0f );
		else if ( const char *v2 = GetKV( fogEnt, "fogend" ) )
			out.endDist = std::clamp( static_cast<float>( atof( v2 ) ), 64.0f, 8192.0f );

		if ( const char *v = GetKV( fogEnt, "density" ) )
		{
			float d = static_cast<float>( atof( v ) );
			if ( d > 0.0f )
			{
				out.density = std::clamp( d, 0.0001f, 0.015f );
				out.fogMode = 1;
			}
		}
		if ( const char *v = GetKV( fogEnt, "fogmode" ) )
		{
			int m = atoi( v );
			out.fogMode = ( m != 0 ) ? 1 : 0;
		}
	}

	qEntity_t *skyEnt = Entity_FindByClassname( nullptr, "light_environment" );
	if ( skyEnt )
	{
		if ( const char *v = GetKV( skyEnt, "_diffuse_light" ) )
			ParseRGB255( v, out.skyR, out.skyG, out.skyB );
		else if ( const char *v2 = GetKV( skyEnt, "_light" ) )
			ParseRGB255( v2, out.skyR, out.skyG, out.skyB );
	}
	return found;
}

void SyncDialogWidgetsFromState()
{
	if ( !g_hostExt )
		return;
	if ( g_hostExt->ui->pfnDialogSetInt )
	{
		g_hostExt->ui->pfnDialogSetInt( "fogEnabled", g_state.enabled ? 1 : 0 );
		g_hostExt->ui->pfnDialogSetInt( "fogMode", g_state.fogMode );
		g_hostExt->ui->pfnDialogSetInt( "overrideSky", g_state.overrideSkyColor ? 1 : 0 );
	}
	if ( g_hostExt->ui->pfnDialogSetFloat )
	{
		g_hostExt->ui->pfnDialogSetFloat( "startDist", g_state.startDist );
		g_hostExt->ui->pfnDialogSetFloat( "endDist", g_state.endDist );
		g_hostExt->ui->pfnDialogSetFloat( "density", g_state.density );
		g_hostExt->ui->pfnDialogSetFloat( "fogR", floorf( g_state.colorR * 255.0f + 0.5f ) );
		g_hostExt->ui->pfnDialogSetFloat( "fogG", floorf( g_state.colorG * 255.0f + 0.5f ) );
		g_hostExt->ui->pfnDialogSetFloat( "fogB", floorf( g_state.colorB * 255.0f + 0.5f ) );
		g_hostExt->ui->pfnDialogSetFloat( "skyR", floorf( g_state.skyR * 255.0f + 0.5f ) );
		g_hostExt->ui->pfnDialogSetFloat( "skyG", floorf( g_state.skyG * 255.0f + 0.5f ) );
		g_hostExt->ui->pfnDialogSetFloat( "skyB", floorf( g_state.skyB * 255.0f + 0.5f ) );
	}
}

void OnDialogFieldChanged( const char * )
{
	g_state.enabled = ( Dialog_QueryArgumentInt( "fogEnabled" ) != 0 ) ? 1 : 0;
	g_state.fogMode = Dialog_QueryArgumentInt( "fogMode" );
	g_state.startDist = Dialog_QueryArgumentFloat( "startDist" );
	g_state.endDist = std::max( g_state.startDist + 16.0f, Dialog_QueryArgumentFloat( "endDist" ) );
	g_state.density = Dialog_QueryArgumentFloat( "density" );
	g_state.colorR = std::clamp( Dialog_QueryArgumentFloat( "fogR" ) / 255.0f, 0.0f, 1.0f );
	g_state.colorG = std::clamp( Dialog_QueryArgumentFloat( "fogG" ) / 255.0f, 0.0f, 1.0f );
	g_state.colorB = std::clamp( Dialog_QueryArgumentFloat( "fogB" ) / 255.0f, 0.0f, 1.0f );
	g_state.overrideSkyColor = ( Dialog_QueryArgumentInt( "overrideSky" ) != 0 ) ? 1 : 0;
	g_state.skyR = std::clamp( Dialog_QueryArgumentFloat( "skyR" ) / 255.0f, 0.0f, 1.0f );
	g_state.skyG = std::clamp( Dialog_QueryArgumentFloat( "skyG" ) / 255.0f, 0.0f, 1.0f );
	g_state.skyB = std::clamp( Dialog_QueryArgumentFloat( "skyB" ) / 255.0f, 0.0f, 1.0f );
	ApplyFogToHost();
}

void OnLoadFromMapClicked()
{
	bj_fog_state_t loaded = MakeDefaultFogState();
	bool found = ReadFogFromMap( loaded );
	g_state = loaded;
	g_initializedFromMap = true;
	SyncDialogWidgetsFromState();
	ApplyFogToHost();
	Dialog_Printf( found ? "Loaded settings from env_fog on map." : "No env_fog entity found; loaded defaults." );
}

void OnResetDefaultClicked()
{
	g_state = MakeDefaultFogState();
	SyncDialogWidgetsFromState();
	ApplyFogToHost();
	Dialog_Printf( "Reset fog & skybox preview to defaults." );
}

void OnSaveToMapClicked()
{
	if ( !g_hostExt || !g_hostExt->scene->pfnUpsertEntityKeyValue )
	{
		Dialog_Printf( "Save to Map requires BlackJack host extension." );
		return;
	}

	OnDialogFieldChanged( nullptr );

	char colBuf[64];
	std::snprintf( colBuf, sizeof( colBuf ), "%d %d %d",
	               static_cast<int>( floorf( g_state.colorR * 255.0f + 0.5f ) ),
	               static_cast<int>( floorf( g_state.colorG * 255.0f + 0.5f ) ),
	               static_cast<int>( floorf( g_state.colorB * 255.0f + 0.5f ) ) );

	char startBuf[32], endBuf[32], densBuf[32], modeBuf[16];
	std::snprintf( startBuf, sizeof( startBuf ), "%.0f", g_state.startDist );
	std::snprintf( endBuf, sizeof( endBuf ), "%.0f", g_state.endDist );
	std::snprintf( densBuf, sizeof( densBuf ), "%.4f", g_state.density );
	std::snprintf( modeBuf, sizeof( modeBuf ), "%d", g_state.fogMode );

	g_hostExt->scene->pfnUpsertEntityKeyValue( "env_fog", "rendercolor", colBuf );
	g_hostExt->scene->pfnUpsertEntityKeyValue( "env_fog", "startdist", startBuf );
	g_hostExt->scene->pfnUpsertEntityKeyValue( "env_fog", "enddist", endBuf );
	g_hostExt->scene->pfnUpsertEntityKeyValue( "env_fog", "density", densBuf );
	g_hostExt->scene->pfnUpsertEntityKeyValue( "env_fog", "fogmode", modeBuf );

	if ( g_state.overrideSkyColor )
	{
		char skyBuf[64];
		std::snprintf( skyBuf, sizeof( skyBuf ), "%d %d %d 200",
		               static_cast<int>( floorf( g_state.skyR * 255.0f + 0.5f ) ),
		               static_cast<int>( floorf( g_state.skyG * 255.0f + 0.5f ) ),
		               static_cast<int>( floorf( g_state.skyB * 255.0f + 0.5f ) ) );
		g_hostExt->scene->pfnUpsertEntityKeyValue( "light_environment", "_diffuse_light", skyBuf );
	}

	Dialog_Printf( "Saved fog values to env_fog (%s, start=%s, end=%s, density=%s).",
	               colBuf, startBuf, endBuf, densBuf );
}

void ActionFogPreviewDialog( int )
{
	if ( !g_hostExt || !g_hostExt->render->pfnSetEnvironment || !g_hostExt->ui->pfnDialogAddSliderFloat )
	{
		Dialog_MessageBox( "Fog & Atmosphere Previewer",
		                   "vpFogPreview requires BlackJack fog & slider host extensions.",
		                   MB_OK | MB_ICONWARNING );
		return;
	}

	if ( !g_initializedFromMap )
	{
		ReadFogFromMap( g_state );
		g_initializedFromMap = true;
	}
	ApplyFogToHost();

	Dialog_Begin( "Fog & Atmosphere Previewer" );
	Dialog_AddCheckBox( "fogEnabled", "Enable Fog Preview in 3D", g_state.enabled != 0, 0 );
	Dialog_AddComboBox( "fogMode", "Fog Mode", g_state.fogMode, "Linear (start / end)\nExp2 (density)", 0 );

	g_hostExt->ui->pfnDialogAddSliderFloat( "startDist", "Start Distance", g_state.startDist, 0.0f, 4096.0f, 16.0f );
	g_hostExt->ui->pfnDialogAddSliderFloat( "endDist", "End Distance", g_state.endDist, 64.0f, 8192.0f, 32.0f );
	g_hostExt->ui->pfnDialogAddSliderFloat( "density", "Density (Exp2)", g_state.density, 0.0001f, 0.0150f, 0.0001f );

	g_hostExt->ui->pfnDialogAddSliderFloat( "fogR", "Fog Red", floorf( g_state.colorR * 255.0f + 0.5f ), 0.0f, 255.0f, 1.0f );
	g_hostExt->ui->pfnDialogAddSliderFloat( "fogG", "Fog Green", floorf( g_state.colorG * 255.0f + 0.5f ), 0.0f, 255.0f, 1.0f );
	g_hostExt->ui->pfnDialogAddSliderFloat( "fogB", "Fog Blue", floorf( g_state.colorB * 255.0f + 0.5f ), 0.0f, 255.0f, 1.0f );

	Dialog_AddCheckBox( "overrideSky", "Override Skybox Color", g_state.overrideSkyColor != 0, 0 );
	g_hostExt->ui->pfnDialogAddSliderFloat( "skyR", "Sky Red", floorf( g_state.skyR * 255.0f + 0.5f ), 0.0f, 255.0f, 1.0f );
	g_hostExt->ui->pfnDialogAddSliderFloat( "skyG", "Sky Green", floorf( g_state.skyG * 255.0f + 0.5f ), 0.0f, 255.0f, 1.0f );
	g_hostExt->ui->pfnDialogAddSliderFloat( "skyB", "Sky Blue", floorf( g_state.skyB * 255.0f + 0.5f ), 0.0f, 255.0f, 1.0f );

	if ( g_hostExt->ui->pfnDialogRegisterChangeHandler )
		g_hostExt->ui->pfnDialogRegisterChangeHandler( OnDialogFieldChanged );
	if ( g_hostExt->ui->pfnDialogAddButton )
	{
		g_hostExt->ui->pfnDialogAddButton( "Reset to Default", OnResetDefaultClicked );
		g_hostExt->ui->pfnDialogAddButton( "Load from Map", OnLoadFromMapClicked );
	}
	Dialog_InitInternalCommand( "Save to Map", OnSaveToMapClicked );
	Dialog_Printf( "Drag sliders for live 3D preview. Click 'Save to Map' to write env_fog." );
	Dialog_End();
}

void ActionToggleFogPreview( int )
{
	if ( !g_initializedFromMap )
	{
		ReadFogFromMap( g_state );
		g_initializedFromMap = true;
	}
	g_state.enabled = g_state.enabled ? 0 : 1;
	ApplyFogToHost();
}

pluginActionDesc_t g_actionFogDialog = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"FogPreviewDialog",
#endif
	"&Fog && Atmosphere Preview...",
	"Live 3D preview of env_fog and skybox color with sliders and Save to Map",
	"Fog & Atmosphere",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	0,
	ActionFogPreviewDialog
};

pluginActionDesc_t g_actionFogToggle = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"FogPreviewToggle",
#endif
	"&Toggle Fog Preview",
	"Quickly toggle live fog preview in the 3D viewport",
	"Fog & Atmosphere",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	1,
	ActionToggleFogPreview
};

} // namespace

} // namespace fogpreview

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
	registerAction( &fogpreview::g_actionFogDialog, pluginManager );
	registerAction( &fogpreview::g_actionFogToggle, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version != BJ_HOST_EXT_VERSION || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;

	fogpreview::g_hostExt = hostExt;
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kToggle = {
			"vpFogPreview.toggle",
			"Fog",
			"Toggle Fog Preview in 3D",
			"fog",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { fogpreview::ActionToggleFogPreview( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kToggle );
	}
	return 0;
}
