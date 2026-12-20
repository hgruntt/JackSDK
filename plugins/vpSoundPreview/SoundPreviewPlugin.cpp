//=====================================================================================//
//
// Purpose: Soundscape / ambient_generic 3D Audio Preview plugin for BlackJack
//
//=====================================================================================//

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "PluginMeta.h"
#include "PluginWorld.h"
#include "PluginEntity.h"
#include "PluginActions.h"
#include "BJextAPI.h"

plugin_funcs_t gEditorfuncs;

namespace soundpreview
{

namespace
{

constexpr int kOutSampleRate = 44100;
constexpr int kOutChannels = 2;
constexpr int kBufFrames = 2048;
constexpr int kNumBufs = 3;

const bj_host_ext_t *g_hostExt = nullptr;

struct PcmClip
{
	int sampleRate = 22050;
	std::vector<float> monoSamples; // -1..1
};

struct ActiveSource
{
	std::shared_ptr<PcmClip> clip;
	double cursor = 0.0;
	double step = 1.0;
	bool looping = false;
	bool is3D = true;
	bool playEverywhere = false;
	vec3_t origin{};
	float volume = 1.0f;
	float radius = 800.0f;
	uint32_t entityId = 0;
};

struct PreviewSettings
{
	float masterVolume = 1.0f;
	float radiusScale = 1.0f;
	bool autoPreviewOnSelect = true;
	bool use3D = true;
};

PreviewSettings g_settings;

std::mutex g_audioMutex;
std::vector<ActiveSource> g_sources;
std::unordered_map<std::string, std::shared_ptr<PcmClip>> g_clipCache;

std::atomic<bool> g_ambientMode{ false };
std::atomic<bool> g_audioRunning{ false };
std::thread g_audioThread;

float g_listenerPos[3] = { 0.0f, 0.0f, 0.0f };
float g_listenerAngles[3] = { 0.0f, 0.0f, 0.0f };

bool g_tickRegistered = false;
uint32_t g_lastSelectedEntityId = 0;
int g_lastLoadedCount = 0;
int g_lastMissingCount = 0;

void LogMsg( const char *msg )
{
	if ( g_hostExt && g_hostExt->ui->pfnLogMessage && msg )
		g_hostExt->ui->pfnLogMessage( msg );
}

const char *GetEntityKV( const qEntity_t *ent, const char *key )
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

std::string NormalizeLower( std::string s )
{
	for ( char &c : s )
	{
		if ( c == '\\' )
			c = '/';
		else if ( c >= 'A' && c <= 'Z' )
			c = static_cast<char>( c - 'A' + 'a' );
	}
	return s;
}

bool LoadWavFile( const char *fullPath, PcmClip &outClip )
{
	FILE *f = fopen( fullPath, "rb" );
	if ( !f )
		return false;

	fseek( f, 0, SEEK_END );
	long fileSize = ftell( f );
	fseek( f, 0, SEEK_SET );
	if ( fileSize < 44 || fileSize > 64 * 1024 * 1024 )
	{
		fclose( f );
		return false;
	}

	std::vector<uint8_t> data( static_cast<size_t>( fileSize ) );
	size_t nRead = fread( data.data(), 1, data.size(), f );
	fclose( f );
	if ( nRead < 44 )
		return false;

	if ( memcmp( data.data(), "RIFF", 4 ) != 0 || memcmp( data.data() + 8, "WAVE", 4 ) != 0 )
		return false;

	uint16_t audioFormat = 0;
	uint16_t numChannels = 0;
	uint32_t sampleRate = 0;
	uint16_t bitsPerSample = 0;
	const uint8_t *pcmPtr = nullptr;
	uint32_t pcmSize = 0;

	size_t off = 12;
	while ( off + 8 <= nRead )
	{
		const char *id = reinterpret_cast<const char *>( data.data() + off );
		uint32_t chunkSize = 0;
		memcpy( &chunkSize, data.data() + off + 4, 4 );
		off += 8;
		if ( off + chunkSize > nRead )
			chunkSize = static_cast<uint32_t>( nRead - off );

		if ( memcmp( id, "fmt ", 4 ) == 0 && chunkSize >= 16 )
		{
			memcpy( &audioFormat, data.data() + off + 0, 2 );
			memcpy( &numChannels, data.data() + off + 2, 2 );
			memcpy( &sampleRate, data.data() + off + 4, 4 );
			memcpy( &bitsPerSample, data.data() + off + 14, 2 );
		}
		else if ( memcmp( id, "data", 4 ) == 0 )
		{
			pcmPtr = data.data() + off;
			pcmSize = chunkSize;
		}
		off += chunkSize + ( chunkSize & 1u );
	}

	if ( audioFormat != 1 || !pcmPtr || pcmSize == 0 || numChannels == 0 || numChannels > 2 || sampleRate == 0 )
		return false;
	if ( bitsPerSample != 8 && bitsPerSample != 16 )
		return false;

	size_t bytesPerSample = bitsPerSample / 8;
	size_t frameSize = bytesPerSample * numChannels;
	size_t frames = pcmSize / frameSize;
	if ( frames == 0 )
		return false;

	outClip.sampleRate = static_cast<int>( sampleRate );
	outClip.monoSamples.resize( frames );

	for ( size_t i = 0; i < frames; ++i )
	{
		float sum = 0.0f;
		const uint8_t *fp = pcmPtr + i * frameSize;
		for ( int c = 0; c < numChannels; ++c )
		{
			if ( bitsPerSample == 8 )
			{
				sum += ( static_cast<float>( fp[c] ) - 128.0f ) / 128.0f;
			}
			else
			{
				int16_t s16 = 0;
				memcpy( &s16, fp + c * 2, 2 );
				sum += static_cast<float>( s16 ) / 32768.0f;
			}
		}
		outClip.monoSamples[i] = sum / static_cast<float>( numChannels );
	}
	return true;
}

std::shared_ptr<PcmClip> ResolveAndLoadSound( const char *message )
{
	if ( !message || !*message )
		return nullptr;

	std::string raw( message );
	while ( !raw.empty() && ( raw.front() == ' ' || raw.front() == '\t' || raw.front() == '/' || raw.front() == '\\' ) )
		raw.erase( raw.begin() );
	if ( raw.empty() )
		return nullptr;

	// Strip GoldSrc special prefixes like '!' or '#' or '*'
	if ( raw[0] == '!' || raw[0] == '#' || raw[0] == '*' )
		raw.erase( raw.begin() );

	std::string key = NormalizeLower( raw );
	auto it = g_clipCache.find( key );
	if ( it != g_clipCache.end() )
		return it->second;

	std::string relPath = raw;
	if ( _strnicmp( relPath.c_str(), "sound/", 6 ) != 0 && _strnicmp( relPath.c_str(), "sound\\", 6 ) != 0 )
		relPath = "sound/" + relPath;

	char fullPath[512] = {};
	bool resolved = false;
	if ( g_hostExt && g_hostExt->materials->pfnResolveAssetPath )
	{
		resolved = ( g_hostExt->materials->pfnResolveAssetPath( relPath.c_str(), fullPath, sizeof( fullPath ) ) != 0 );
		if ( !resolved )
		{
			resolved = ( g_hostExt->materials->pfnResolveAssetPath( raw.c_str(), fullPath, sizeof( fullPath ) ) != 0 );
		}
	}

	if ( !resolved )
	{
		g_clipCache[key] = nullptr;
		return nullptr;
	}

	size_t len = strlen( fullPath );
	if ( len >= 4 && _stricmp( fullPath + len - 4, ".ogg" ) == 0 )
	{
		// Inform clearly: built-in mixer decodes PCM WAV natively
		LogMsg( ( std::string( "SoundPreview: .ogg decoding not built-in yet (" ) + fullPath + ")" ).c_str() );
		g_clipCache[key] = nullptr;
		return nullptr;
	}

	auto clip = std::make_shared<PcmClip>();
	if ( !LoadWavFile( fullPath, *clip ) )
	{
		g_clipCache[key] = nullptr;
		return nullptr;
	}

	g_clipCache[key] = clip;
	return clip;
}

float AmbientRadiusFromSpawnflags( int spawnflags )
{
	if ( spawnflags & 8 ) return 1600.0f;
	if ( spawnflags & 4 ) return 800.0f;
	if ( spawnflags & 2 ) return 384.0f;
	return 800.0f;
}

void AudioThreadMain()
{
	WAVEFORMATEX wfx{};
	wfx.wFormatTag = WAVE_FORMAT_PCM;
	wfx.nChannels = kOutChannels;
	wfx.nSamplesPerSec = kOutSampleRate;
	wfx.wBitsPerSample = 16;
	wfx.nBlockAlign = ( wfx.nChannels * wfx.wBitsPerSample ) / 8;
	wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

	HANDLE ev = CreateEventW( nullptr, FALSE, FALSE, nullptr );
	HWAVEOUT hwo = nullptr;
	if ( waveOutOpen( &hwo, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>( ev ), 0, CALLBACK_EVENT ) != MMSYSERR_NOERROR )
	{
		if ( ev ) CloseHandle( ev );
		g_audioRunning = false;
		return;
	}

	std::vector<int16_t> bufs[kNumBufs];
	WAVEHDR hdrs[kNumBufs] = {};
	for ( int b = 0; b < kNumBufs; ++b )
	{
		bufs[b].assign( kBufFrames * kOutChannels, 0 );
		hdrs[b].lpData = reinterpret_cast<LPSTR>( bufs[b].data() );
		hdrs[b].dwBufferLength = static_cast<DWORD>( bufs[b].size() * sizeof( int16_t ) );
		waveOutPrepareHeader( hwo, &hdrs[b], sizeof( WAVEHDR ) );
		hdrs[b].dwFlags |= WHDR_DONE;
	}

	while ( g_audioRunning.load( std::memory_order_relaxed ) )
	{
		bool queuedAny = false;
		for ( int b = 0; b < kNumBufs; ++b )
		{
			if ( !( hdrs[b].dwFlags & WHDR_DONE ) )
				continue;

			std::vector<float> mixL( kBufFrames, 0.0f );
			std::vector<float> mixR( kBufFrames, 0.0f );

			{
				std::lock_guard<std::mutex> lock( g_audioMutex );
				float yawRad = g_listenerAngles[1] * static_cast<float>( M_PI / 180.0 );
				float rightX = sinf( yawRad );
				float rightY = -cosf( yawRad );
				float lx = g_listenerPos[0];
				float ly = g_listenerPos[1];
				float lz = g_listenerPos[2];
				float masterVol = std::clamp( g_settings.masterVolume, 0.0f, 2.0f );
				float radScale = std::max( 0.1f, g_settings.radiusScale );
				bool use3D = g_settings.use3D;

				for ( size_t si = 0; si < g_sources.size(); )
				{
					ActiveSource &src = g_sources[si];
					if ( !src.clip || src.clip->monoSamples.empty() )
					{
						g_sources.erase( g_sources.begin() + static_cast<ptrdiff_t>( si ) );
						continue;
					}

					float gainL = src.volume * masterVol;
					float gainR = src.volume * masterVol;

					if ( src.is3D && use3D && !src.playEverywhere )
					{
						float dx = src.origin.x - lx;
						float dy = src.origin.y - ly;
						float dz = src.origin.z - lz;
						float dist = sqrtf( dx * dx + dy * dy + dz * dz );
						float maxR = src.radius * radScale;
						if ( dist >= maxR )
						{
							gainL = 0.0f;
							gainR = 0.0f;
						}
						else
						{
							float atten = 1.0f - ( dist / std::max( 1.0f, maxR ) );
							atten = atten * atten;
							float pan = 0.0f;
							if ( dist > 1.0f )
							{
								float nx = dx / dist;
								float ny = dy / dist;
								pan = std::clamp( nx * rightX + ny * rightY, -1.0f, 1.0f );
							}
							float vol = src.volume * masterVol * atten;
							gainL = vol * std::sqrt( 0.5f * ( 1.0f - pan ) );
							gainR = vol * std::sqrt( 0.5f * ( 1.0f + pan ) );
						}
					}

					const auto &pcm = src.clip->monoSamples;
					const size_t pcmLen = pcm.size();
					bool finished = false;

					for ( int f = 0; f < kBufFrames; ++f )
					{
						if ( src.cursor >= static_cast<double>( pcmLen ) )
						{
							if ( src.looping )
								src.cursor = fmod( src.cursor, static_cast<double>( pcmLen ) );
							else
							{
								finished = true;
								break;
							}
						}
						size_t i0 = static_cast<size_t>( src.cursor );
						size_t i1 = ( i0 + 1 < pcmLen ) ? ( i0 + 1 ) : ( src.looping ? 0 : i0 );
						float frac = static_cast<float>( src.cursor - static_cast<double>( i0 ) );
						float sample = pcm[i0] + ( pcm[i1] - pcm[i0] ) * frac;
						mixL[f] += sample * gainL;
						mixR[f] += sample * gainR;
						src.cursor += src.step;
					}

					if ( finished )
						g_sources.erase( g_sources.begin() + static_cast<ptrdiff_t>( si ) );
					else
						++si;
				}
			}

			auto &out = bufs[b];
			for ( int f = 0; f < kBufFrames; ++f )
			{
				float l = std::clamp( mixL[f], -1.0f, 1.0f );
				float r = std::clamp( mixR[f], -1.0f, 1.0f );
				out[f * 2 + 0] = static_cast<int16_t>( l * 32767.0f );
				out[f * 2 + 1] = static_cast<int16_t>( r * 32767.0f );
			}

			hdrs[b].dwFlags &= ~WHDR_DONE;
			waveOutWrite( hwo, &hdrs[b], sizeof( WAVEHDR ) );
			queuedAny = true;
		}

		if ( !queuedAny && ev )
			WaitForSingleObject( ev, 20 );
	}

	waveOutReset( hwo );
	for ( int b = 0; b < kNumBufs; ++b )
		waveOutUnprepareHeader( hwo, &hdrs[b], sizeof( WAVEHDR ) );
	waveOutClose( hwo );
	if ( ev ) CloseHandle( ev );
}

void EnsureAudioStarted()
{
	if ( g_audioRunning.load() )
		return;
	if ( g_audioThread.joinable() )
		g_audioThread.join();
	g_audioRunning = true;
	g_audioThread = std::thread( AudioThreadMain );
}

void StopAllSounds()
{
	std::lock_guard<std::mutex> lock( g_audioMutex );
	g_sources.clear();
}

void OnHostTick( float, void * );

void ShutdownAudio()
{
	if ( g_tickRegistered && g_hostExt && g_hostExt->viewport && g_hostExt->viewport->pfnUnregisterTickHandler )
	{
		g_hostExt->viewport->pfnUnregisterTickHandler( OnHostTick, nullptr );
		g_tickRegistered = false;
	}
	g_ambientMode = false;
	g_audioRunning = false;
	if ( g_audioThread.joinable() )
		g_audioThread.join();
	StopAllSounds();
}

bool PlayAmbientEntity( qEntity_t *ent, bool looping, bool is3D )
{
	if ( !ent )
		return false;
	const char *msg = GetEntityKV( ent, "message" );
	if ( !msg || !*msg )
		return false;

	auto clip = ResolveAndLoadSound( msg );
	if ( !clip )
		return false;

	float vol = 1.0f;
	if ( const char *hStr = GetEntityKV( ent, "health" ) )
	{
		float h = static_cast<float>( atof( hStr ) );
		if ( h > 0.0f )
			vol = std::clamp( h / 10.0f, 0.05f, 1.0f );
	}

	int spawnflags = 0;
	if ( const char *sfStr = GetEntityKV( ent, "spawnflags" ) )
		spawnflags = atoi( sfStr );

	vec3_t org = ent->m_vecOrigin;
	if ( const char *orgStr = GetEntityKV( ent, "origin" ) )
		sscanf( orgStr, "%f %f %f", &org.x, &org.y, &org.z );

	ActiveSource src;
	src.clip = clip;
	src.cursor = 0.0;
	src.step = static_cast<double>( clip->sampleRate ) / static_cast<double>( kOutSampleRate );
	src.looping = looping;
	src.is3D = is3D;
	src.playEverywhere = ( ( spawnflags & 1 ) != 0 );
	src.origin = org;
	src.volume = vol;
	src.radius = AmbientRadiusFromSpawnflags( spawnflags );
	src.entityId = ent->m_editorId;

	EnsureAudioStarted();
	std::lock_guard<std::mutex> lock( g_audioMutex );
	if ( !looping )
	{
		// Remove previous one-shot for the same entity
		for ( size_t i = 0; i < g_sources.size(); )
		{
			if ( !g_sources[i].looping && g_sources[i].entityId == src.entityId )
				g_sources.erase( g_sources.begin() + static_cast<ptrdiff_t>( i ) );
			else
				++i;
		}
	}
	if ( g_sources.size() < 32 )
		g_sources.push_back( std::move( src ) );
	return true;
}

qEntity_t *FindEntityByEditorId( uint32_t targetId )
{
	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world || targetId == 0 )
		return nullptr;
	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		if ( ent->m_editorId == targetId )
			return ent;
	}
	return nullptr;
}

void ReloadMapAmbientSources()
{
	StopAllSounds();
	g_lastLoadedCount = 0;
	g_lastMissingCount = 0;

	qWorld_t *world = Global_GetCurrentWorld();
	if ( !world )
		return;

	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		if ( !ent->m_className || _stricmp( ent->m_className, "ambient_generic" ) != 0 )
			continue;
		if ( PlayAmbientEntity( ent, true, true ) )
			++g_lastLoadedCount;
		else
			++g_lastMissingCount;
	}

	char msg[160];
	std::snprintf( msg, sizeof( msg ), "SoundPreview: 3D Ambient loaded %d sound(s), %d missing/unsupported.",
	               g_lastLoadedCount, g_lastMissingCount );
	LogMsg( msg );
}

void OnHostTick( float, void * )
{
	if ( !g_hostExt )
		return;

	if ( g_ambientMode.load() && g_hostExt->viewport && g_hostExt->viewport->pfnGetActiveCamera )
	{
		float pos[3] = {}, ang[3] = {};
		if ( g_hostExt->viewport->pfnGetActiveCamera( pos, ang ) )
		{
			std::lock_guard<std::mutex> lock( g_audioMutex );
			memcpy( g_listenerPos, pos, sizeof( pos ) );
			memcpy( g_listenerAngles, ang, sizeof( ang ) );
		}
	}

	if ( g_settings.autoPreviewOnSelect && !g_ambientMode.load() &&
	     g_hostExt->scene && g_hostExt->scene->pfnGetSelectedEntityCount && g_hostExt->scene->pfnGetSelectedEntityIdAt )
	{
		int cnt = g_hostExt->scene->pfnGetSelectedEntityCount();
		uint32_t curId = ( cnt == 1 ) ? g_hostExt->scene->pfnGetSelectedEntityIdAt( 0 ) : 0;
		if ( curId != g_lastSelectedEntityId )
		{
			g_lastSelectedEntityId = curId;
			if ( curId != 0 )
			{
				qEntity_t *ent = FindEntityByEditorId( curId );
				if ( ent && ent->m_className && _stricmp( ent->m_className, "ambient_generic" ) == 0 )
				{
					PlayAmbientEntity( ent, false, false );
				}
			}
		}
	}
}

void EnsureUiTimer()
{
	if ( !g_tickRegistered && g_hostExt && g_hostExt->viewport && g_hostExt->viewport->pfnRegisterTickHandler )
	{
		g_hostExt->viewport->pfnRegisterTickHandler( OnHostTick, nullptr );
		g_tickRegistered = true;
	}
}

void OnDialogChanged( const char * )
{
	g_settings.masterVolume = Dialog_QueryArgumentFloat( "masterVol" ) / 100.0f;
	g_settings.radiusScale = Dialog_QueryArgumentFloat( "radiusScale" );
	g_settings.autoPreviewOnSelect = ( Dialog_QueryArgumentInt( "autoSelect" ) != 0 );
	g_settings.use3D = ( Dialog_QueryArgumentInt( "use3D" ) != 0 );
}

void OnPlaySelectedClicked()
{
	if ( !g_hostExt || !g_hostExt->scene->pfnGetSelectedEntityCount )
		return;
	if ( g_hostExt->scene->pfnGetSelectedEntityCount() <= 0 )
	{
		Dialog_Printf( "Select an ambient_generic entity first." );
		return;
	}
	uint32_t id = g_hostExt->scene->pfnGetSelectedEntityIdAt( 0 );
	qEntity_t *ent = FindEntityByEditorId( id );
	if ( !ent || !ent->m_className || _stricmp( ent->m_className, "ambient_generic" ) != 0 )
	{
		Dialog_Printf( "Selected entity is not ambient_generic." );
		return;
	}
	if ( PlayAmbientEntity( ent, false, false ) )
		Dialog_Printf( "Playing: %s", GetEntityKV( ent, "message" ) ? GetEntityKV( ent, "message" ) : "?" );
	else
		Dialog_Printf( "Could not load sound (missing file or non-PCM/non-WAV format)." );
}

void OnToggle3DClicked()
{
	bool next = !g_ambientMode.load();
	g_ambientMode = next;
	EnsureUiTimer();
	if ( next )
	{
		ReloadMapAmbientSources();
		Dialog_Printf( "3D Ambient Preview ON (%d loaded, %d missing).", g_lastLoadedCount, g_lastMissingCount );
	}
	else
	{
		StopAllSounds();
		Dialog_Printf( "3D Ambient Preview OFF." );
	}
}

void OnStopAllClicked()
{
	g_ambientMode = false;
	StopAllSounds();
	Dialog_Printf( "Stopped all sounds." );
}

void OnReloadSoundsClicked()
{
	g_clipCache.clear();
	if ( g_ambientMode.load() )
		ReloadMapAmbientSources();
	Dialog_Printf( "Cleared sound cache." );
}

void ActionPreviewSelected( int )
{
	if ( !g_hostExt || !g_hostExt->scene->pfnGetSelectedEntityCount )
		return;
	if ( g_hostExt->scene->pfnGetSelectedEntityCount() <= 0 )
	{
		LogMsg( "SoundPreview: no entity selected." );
		return;
	}
	qEntity_t *ent = FindEntityByEditorId( g_hostExt->scene->pfnGetSelectedEntityIdAt( 0 ) );
	if ( ent && ent->m_className && _stricmp( ent->m_className, "ambient_generic" ) == 0 )
	{
		if ( !PlayAmbientEntity( ent, false, false ) )
			LogMsg( "SoundPreview: failed to load sound for selected ambient_generic." );
	}
}

void ActionToggle3DAmbient( int )
{
	bool next = !g_ambientMode.load();
	g_ambientMode = next;
	EnsureUiTimer();
	if ( next )
		ReloadMapAmbientSources();
	else
	{
		StopAllSounds();
		LogMsg( "SoundPreview: 3D Ambient OFF." );
	}
}

void ActionStopAll( int )
{
	g_ambientMode = false;
	StopAllSounds();
	LogMsg( "SoundPreview: stopped all sounds." );
}

void ActionOpenDialog( int )
{
	EnsureUiTimer();
	Dialog_Begin( "Soundscape / Ambient Preview" );
	if ( g_hostExt && g_hostExt->ui->pfnDialogAddSliderFloat )
	{
		g_hostExt->ui->pfnDialogAddSliderFloat( "masterVol", "Master volume (%)", g_settings.masterVolume * 100.0f, 0.0f, 200.0f, 5.0f );
		g_hostExt->ui->pfnDialogAddSliderFloat( "radiusScale", "Radius scale", g_settings.radiusScale, 0.25f, 4.0f, 0.05f );
	}
	Dialog_AddCheckBox( "autoSelect", "Auto-preview when selecting ambient_generic", g_settings.autoPreviewOnSelect, 0 );
	Dialog_AddCheckBox( "use3D", "3D attenuation & stereo panning", g_settings.use3D, 0 );

	if ( g_hostExt && g_hostExt->ui->pfnDialogRegisterChangeHandler )
		g_hostExt->ui->pfnDialogRegisterChangeHandler( OnDialogChanged );
	if ( g_hostExt && g_hostExt->ui->pfnDialogAddButton )
	{
		g_hostExt->ui->pfnDialogAddButton( "Reload Cache", OnReloadSoundsClicked );
		g_hostExt->ui->pfnDialogAddButton( "Stop All", OnStopAllClicked );
		g_hostExt->ui->pfnDialogAddButton( "Play Selected", OnPlaySelectedClicked );
	}
	Dialog_InitInternalCommand( "Toggle 3D Ambient", OnToggle3DClicked );
	Dialog_Printf( "3D Ambient: %s | Supports PCM WAV (8/16-bit mono/stereo). Works live with vpWalkMode.",
	               g_ambientMode.load() ? "ON" : "OFF" );
	Dialog_End();
}

pluginActionDesc_t g_actionPlaySel = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"SoundPreviewPlaySelected",
#endif
	"&Preview Selected ambient_generic",
	"Play the sound referenced by the selected ambient_generic entity",
	"Soundscape Preview",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	0,
	ActionPreviewSelected
};

pluginActionDesc_t g_actionToggle3D = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"SoundPreviewToggle3D",
#endif
	"&Toggle 3D Ambient Preview",
	"Play all ambient_generic sounds in 3D as you fly or walk in vpWalkMode",
	"Soundscape Preview",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	1,
	ActionToggle3DAmbient
};

pluginActionDesc_t g_actionStop = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"SoundPreviewStop",
#endif
	"&Stop All Sounds",
	"Stop all active sound previews",
	"Soundscape Preview",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	2,
	ActionStopAll
};

pluginActionDesc_t g_actionDlg = {
#if JACK_API_VERSION >= API_VERSION_STEAM_BETA
	"SoundPreviewSettings",
#endif
	"Soundscape &Preview Settings...",
	"Volume, radius scale, auto-preview on select, and live 3D ambient controls",
	"Soundscape Preview",
#if JACK_API_VERSION <= API_VERSION_STEAM_PUBLIC
	0,
#endif
	0,
	3,
	ActionOpenDialog
};

} // namespace

} // namespace soundpreview

BOOL APIENTRY DllMain( HMODULE, DWORD reason, LPVOID )
{
	if ( reason == DLL_PROCESS_DETACH )
	{
		soundpreview::ShutdownAudio();
	}
	return TRUE;
}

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
	registerAction( &soundpreview::g_actionPlaySel, pluginManager );
	registerAction( &soundpreview::g_actionToggle3D, pluginManager );
	registerAction( &soundpreview::g_actionStop, pluginManager );
	registerAction( &soundpreview::g_actionDlg, pluginManager );
	return 1;
}

DLL_EXPORT int vpBlackJackExtInit( const bj_host_ext_t *hostExt, int version )
{
	if ( !hostExt || version != BJ_HOST_EXT_VERSION || hostExt->structSize < sizeof( bj_host_ext_t ) )
		return -1;

	soundpreview::g_hostExt = hostExt;
	soundpreview::EnsureUiTimer();
	if ( hostExt->ui && hostExt->ui->pfnRegisterToolbarButton )
	{
		static const bj_toolbar_item_t kAmb = {
			"vpSoundPreview.toggle3D",
			"Sound",
			"Toggle 3D Ambient Preview",
			"sound",
			BJ_TOOLBAR_PLUGINS,
			0, 0,
			[]( void * ) { soundpreview::ActionToggle3DAmbient( 0 ); },
			nullptr
		};
		hostExt->ui->pfnRegisterToolbarButton( &kAmb );
	}
	return 0;
}
