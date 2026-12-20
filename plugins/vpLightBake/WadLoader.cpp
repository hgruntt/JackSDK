//=====================================================================================//
//
// Purpose: WAD3 texture cache and .rad / info_texlights emission catalog
//
//=====================================================================================//

#include "WadLoader.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace fs = std::filesystem;

namespace lightbake
{

namespace
{

constexpr int kMaxIndexedWadTextures = 20000;
constexpr int kMaxWadFilesPerScan = 64;

bool EqualsIgnoreCase( const std::string &a, const std::string &b )
{
	if ( a.size() != b.size() )
		return false;
	for ( size_t i = 0; i < a.size(); ++i )
	{
		if ( tolower( static_cast<unsigned char>( a[i] ) ) != tolower( static_cast<unsigned char>( b[i] ) ) )
			return false;
	}
	return true;
}

bool HasExtensionCaseInsensitive( const fs::path &p, const char *ext )
{
	std::string s = p.extension().string();
	return _stricmp( s.c_str(), ext ) == 0;
}

} // namespace

WadTextureCache &GetWadCache()
{
	static WadTextureCache s_cache;
	return s_cache;
}

TexLightCatalog &GetTexLightCatalog()
{
	static TexLightCatalog s_catalog;
	return s_catalog;
}

std::string WadTextureCache::NormalizeName( const char *name )
{
	if ( !name )
		return {};
	std::string out;
	out.reserve( 16 );
	for ( const char *p = name; *p; ++p )
		out.push_back( static_cast<char>( tolower( static_cast<unsigned char>( *p ) ) ) );
	return out;
}

void WadTextureCache::Clear()
{
	m_entries.clear();
	m_lookup.clear();
	m_decoded.clear();
	m_decodedCount = 0;
}

void WadTextureCache::ScanDirectory( const std::string &dirPath )
{
	if ( dirPath.empty() )
		return;

	std::error_code ec;
	fs::path root( dirPath );
	if ( !fs::exists( root, ec ) || !fs::is_directory( root, ec ) )
		return;

	int wadCount = 0;
	fs::recursive_directory_iterator it( root, fs::directory_options::skip_permission_denied, ec );
	fs::recursive_directory_iterator end;
	for ( ; it != end && !ec && wadCount < kMaxWadFilesPerScan; it.increment( ec ) )
	{
		if ( it->is_directory( ec ) )
		{
			if ( it.depth() >= 2 )
				it.disable_recursion_pending();
			continue;
		}
		if ( !it->is_regular_file( ec ) )
			continue;
		if ( HasExtensionCaseInsensitive( it->path(), ".wad" ) )
		{
			if ( IndexWadFile( it->path().string() ) )
				++wadCount;
		}
	}
}

bool WadTextureCache::IndexWadFile( const std::string &wadPath )
{
	FILE *f = fopen( wadPath.c_str(), "rb" );
	if ( !f )
		return false;

#pragma pack( push, 1 )
	struct WadHeader
	{
		char magic[4];
		int32_t numLumps;
		int32_t dirOffset;
	};
	struct WadLump
	{
		int32_t filePos;
		int32_t diskSize;
		int32_t size;
		uint8_t type;
		uint8_t compression;
		uint16_t pad;
		char name[16];
	};
#pragma pack( pop )

	WadHeader hdr{};
	if ( fread( &hdr, 1, sizeof( hdr ), f ) != sizeof( hdr ) ||
	     memcmp( hdr.magic, "WAD3", 4 ) != 0 ||
	     hdr.numLumps <= 0 ||
	     fseek( f, hdr.dirOffset, SEEK_SET ) != 0 )
	{
		fclose( f );
		return false;
	}

	int indexed = 0;
	for ( int i = 0; i < hdr.numLumps; ++i )
	{
		if ( static_cast<int>( m_entries.size() ) >= kMaxIndexedWadTextures )
			break;

		WadLump lump{};
		if ( fread( &lump, 1, sizeof( lump ), f ) != sizeof( lump ) )
			break;

		if ( lump.type != 'C' || lump.filePos < 0 || lump.diskSize < 40 )
			continue;

		char cleanName[17] = {};
		memcpy( cleanName, lump.name, 16 );
		cleanName[16] = '\0';
		if ( cleanName[0] == '\0' )
			continue;

		std::string key = NormalizeName( cleanName );
		if ( m_lookup.find( key ) != m_lookup.end() )
			continue;

		IndexEntry entry;
		entry.name = cleanName;
		entry.wadPath = wadPath;
		entry.fileOffset = lump.filePos;
		entry.diskSize = lump.diskSize;

		size_t idx = m_entries.size();
		m_entries.push_back( std::move( entry ) );
		m_lookup[key] = idx;
		++indexed;
	}

	fclose( f );
	LogLine( "wad: %s indexed %d textures", wadPath.c_str(), indexed );
	return true;
}

bool WadTextureCache::DecodeEntry( size_t index, DecodedWadTexture &outTex )
{
	if ( index >= m_entries.size() )
		return false;

	const IndexEntry &e = m_entries[index];
	if ( e.diskSize < 40 || e.diskSize >= 0x1000000 )
		return false;

	FILE *f = fopen( e.wadPath.c_str(), "rb" );
	if ( !f )
		return false;

	std::vector<uint8_t> raw( static_cast<size_t>( e.diskSize ) );
	bool readOk = ( fseek( f, e.fileOffset, SEEK_SET ) == 0 ) &&
	              ( fread( raw.data(), 1, raw.size(), f ) == raw.size() );
	fclose( f );
	if ( !readOk )
		return false;

#pragma pack( push, 1 )
	struct MipTex
	{
		char name[16];
		uint32_t width;
		uint32_t height;
		uint32_t offsets[4];
	};
#pragma pack( pop )

	const auto *mip = reinterpret_cast<const MipTex *>( raw.data() );
	if ( mip->width == 0 || mip->height == 0 || mip->width > 4096 || mip->height > 4096 || mip->offsets[0] == 0 )
		return false;

	const size_t pixelCount = static_cast<size_t>( mip->width ) * static_cast<size_t>( mip->height );
	if ( static_cast<size_t>( mip->offsets[0] ) + pixelCount > raw.size() )
		return false;

	// Palette sits right after the 4 mip levels (mip3 ends at offsets[3] + (w/8)*(h/8))
	const size_t mip3End = static_cast<size_t>( mip->offsets[3] ) +
	                       ( static_cast<size_t>( mip->width ) / 8 ) * ( static_cast<size_t>( mip->height ) / 8 );
	if ( mip3End + 2 > raw.size() )
		return false;

	uint16_t palCount = 0;
	memcpy( &palCount, raw.data() + mip3End, sizeof( palCount ) );
	if ( palCount < 2 || palCount > 256 || mip3End + 2 + static_cast<size_t>( palCount ) * 3 > raw.size() )
		return false;

	const uint8_t *palette = raw.data() + mip3End + 2;
	const uint8_t *pixels = raw.data() + mip->offsets[0];

	outTex.name = e.name;
	outTex.width = static_cast<int>( mip->width );
	outTex.height = static_cast<int>( mip->height );
	outTex.rgb.resize( pixelCount * 3 );

	for ( size_t i = 0; i < pixelCount; ++i )
	{
		uint8_t palIdx = pixels[i];
		uint32_t safeIdx = ( palIdx < palCount ) ? palIdx : 0u;
		outTex.rgb[i * 3 + 0] = palette[safeIdx * 3 + 0];
		outTex.rgb[i * 3 + 1] = palette[safeIdx * 3 + 1];
		outTex.rgb[i * 3 + 2] = palette[safeIdx * 3 + 2];
	}

	return true;
}

const DecodedWadTexture *WadTextureCache::FindOrDecode( const char *name )
{
	if ( !name || !*name )
		return nullptr;

	auto it = m_lookup.find( NormalizeName( name ) );
	if ( it == m_lookup.end() )
		return nullptr;

	auto dit = m_decoded.find( it->second );
	if ( dit != m_decoded.end() )
		return &dit->second;

	DecodedWadTexture decoded;
	if ( !DecodeEntry( it->second, decoded ) )
		return nullptr;

	auto [inserted, ok] = m_decoded.emplace( it->second, std::move( decoded ) );
	++m_decodedCount;
	return &inserted->second;
}

void WadTextureCache::SampleBilinearRGB( const DecodedWadTexture *tex, float uTexel, float vTexel, float &outR, float &outG, float &outB )
{
	if ( !tex || tex->rgb.empty() || tex->width <= 0 || tex->height <= 0 )
	{
		outR = 160.0f;
		outG = 160.0f;
		outB = 160.0f;
		return;
	}

	const int w = tex->width;
	const int h = tex->height;
	float x = fmodf( uTexel, static_cast<float>( w ) );
	float y = fmodf( vTexel, static_cast<float>( h ) );
	if ( x < 0.0f ) x += static_cast<float>( w );
	if ( y < 0.0f ) y += static_cast<float>( h );

	int x0 = static_cast<int>( floorf( x ) ) % w;
	int y0 = static_cast<int>( floorf( y ) ) % h;
	int x1 = ( x0 + 1 ) % w;
	int y1 = ( y0 + 1 ) % h;

	float fx = x - floorf( x );
	float fy = y - floorf( y );
	float wx0 = 1.0f - fx;
	float wy0 = 1.0f - fy;

	const uint8_t *p00 = &tex->rgb[( static_cast<size_t>( y0 ) * w + x0 ) * 3];
	const uint8_t *p10 = &tex->rgb[( static_cast<size_t>( y0 ) * w + x1 ) * 3];
	const uint8_t *p01 = &tex->rgb[( static_cast<size_t>( y1 ) * w + x0 ) * 3];
	const uint8_t *p11 = &tex->rgb[( static_cast<size_t>( y1 ) * w + x1 ) * 3];

	outR = ( p00[0] * wx0 + p10[0] * fx ) * wy0 + ( p01[0] * wx0 + p11[0] * fx ) * fy;
	outG = ( p00[1] * wx0 + p10[1] * fx ) * wy0 + ( p01[1] * wx0 + p11[1] * fx ) * fy;
	outB = ( p00[2] * wx0 + p10[2] * fx ) * wy0 + ( p01[2] * wx0 + p11[2] * fx ) * fy;
}

void TexLightCatalog::Clear()
{
	m_rules.clear();
}

const char *TexLightCatalog::StripAnimatedPrefix( const char *name )
{
	if ( !name )
		return "";
	if ( ( name[0] == '+' || name[0] == '-' ) &&
	     ( isdigit( static_cast<unsigned char>( name[1] ) ) || ( name[1] >= 'a' && name[1] <= 'j' ) || ( name[1] >= 'A' && name[1] <= 'J' ) ) )
	{
		return name + 2;
	}
	return name;
}

void TexLightCatalog::AddOrUpdate( const char *name, const Color3 &color, bool scalar )
{
	if ( !name || !*name )
		return;

	for ( auto &entry : m_rules )
	{
		if ( _stricmp( entry.name.c_str(), name ) == 0 )
		{
			entry.color = color;
			entry.scalar = scalar;
			return;
		}
	}

	Entry entry;
	entry.name = name;
	entry.color = color;
	entry.scalar = scalar;
	m_rules.push_back( std::move( entry ) );
}

bool TexLightCatalog::Lookup( const char *texName, Color3 &outColor, bool &outScalar ) const
{
	if ( !texName || !*texName )
		return false;

	for ( const auto &entry : m_rules )
	{
		if ( _stricmp( entry.name.c_str(), texName ) == 0 ||
		     _stricmp( StripAnimatedPrefix( entry.name.c_str() ), texName ) == 0 )
		{
			outColor = entry.color;
			outScalar = entry.scalar;
			return true;
		}
	}
	return false;
}

int TexLightCatalog::ParseRadFile( const std::string &radPath )
{
	FILE *f = fopen( radPath.c_str(), "rb" );
	if ( !f )
		return 0;

	int count = 0;
	char lineBuf[1024];
	while ( fgets( lineBuf, sizeof( lineBuf ), f ) != nullptr )
	{
		if ( char *comment = strstr( lineBuf, "//" ) )
			*comment = '\0';

		std::istringstream iss( lineBuf );
		std::string texName;
		if ( !( iss >> texName ) || texName.size() >= 64 )
			continue;

		float nums[4]{};
		int numCount = 0;
		std::string tok;
		while ( numCount < 4 && ( iss >> tok ) )
		{
			char *endPtr = nullptr;
			double val = strtod( tok.c_str(), &endPtr );
			if ( endPtr == tok.c_str() )
			{
				numCount = 0;
				break;
			}
			nums[numCount++] = static_cast<float>( val );
		}

		Color3 color;
		if ( numCount == 1 )
		{
			color = Color3( nums[0], nums[0], nums[0] );
		}
		else if ( numCount >= 3 )
		{
			color = Color3( nums[0], nums[1], nums[2] );
			if ( numCount == 4 )
				color = color * ( nums[3] / 255.0f );
		}
		else
		{
			continue;
		}

		AddOrUpdate( texName.c_str(), color, false );
		++count;
	}

	fclose( f );
	if ( count > 0 )
		LogLine( "texlights: %s added %d textures", radPath.c_str(), count );
	return count;
}

void TexLightCatalog::ScanRadDirectory( const std::string &dirPath )
{
	if ( dirPath.empty() )
		return;

	std::error_code ec;
	fs::path root( dirPath );
	if ( !fs::exists( root, ec ) || !fs::is_directory( root, ec ) )
		return;

	fs::recursive_directory_iterator it( root, fs::directory_options::skip_permission_denied, ec );
	fs::recursive_directory_iterator end;
	for ( ; it != end && !ec; it.increment( ec ) )
	{
		if ( it->is_directory( ec ) && it.depth() >= 1 )
		{
			it.disable_recursion_pending();
			continue;
		}
		if ( it->is_regular_file( ec ) && HasExtensionCaseInsensitive( it->path(), ".rad" ) )
		{
			ParseRadFile( it->path().string() );
		}
	}
}

void TexLightCatalog::LoadInfoTexlights( qWorld_t *world )
{
	if ( !world )
		return;

	int added = 0;
	for ( qEntity_t *ent = world->m_entityList; ent; ent = ent->next )
	{
		if ( !ent->m_className || _stricmp( ent->m_className, "info_texlights" ) != 0 )
			continue;

		for ( epair_t *ep = ent->epairs; ep; ep = ep->next )
		{
			if ( !ep->key || !ep->value || !*ep->key )
				continue;
			if ( _stricmp( ep->key, "classname" ) == 0 ||
			     _stricmp( ep->key, "origin" ) == 0 ||
			     _stricmp( ep->key, "angle" ) == 0 )
				continue;

			float intensity = static_cast<float>( atof( ep->value ) );
			if ( intensity > 0.0f )
			{
				AddOrUpdate( ep->key, Color3( intensity, intensity, intensity ), true );
				++added;
			}
		}
	}

	if ( added > 0 )
		LogLine( "texlights: info_texlights added %d textures", added );
}

ExternalTextureCache &GetExtTextureCache()
{
	static ExternalTextureCache s_cache;
	return s_cache;
}

void ExternalTextureCache::Clear()
{
	m_cache.clear();
}

const DecodedWadTexture *ExternalTextureCache::FindOrDecodeMatDiffuse( const char *texName, bool allowDirectFallback, Color3 *outAvgLuma )
{
	if ( outAvgLuma )
		*outAvgLuma = Color3{};
	if ( !texName || !*texName )
		return nullptr;

	const bj_host_ext_t *ext = GetHostExt();
	if ( !ext || !ext->materials || !ext->materials->pfnDecodeImageFile )
		return nullptr;

	std::string key;
	for ( const char *p = texName; *p; ++p )
	{
		char c = static_cast<char>( toupper( static_cast<unsigned char>( *p ) ) );
		if ( c == '\\' ) c = '/';
		key.push_back( c );
	}

	auto it = m_cache.find( key );
	if ( it != m_cache.end() )
	{
		if ( outAvgLuma && it->second.hasLuma )
			*outAvgLuma = it->second.avgLuma;
		return it->second.hasDiffuse ? &it->second.diffuse : nullptr;
	}

	CacheItem item;
	bj_material_desc_t mat{};
	bool foundMat = ( ext->materials->pfnFindMaterial && ext->materials->pfnFindMaterial( texName, nullptr, &mat ) != 0 );

	if ( foundMat && mat.lumaPath[0] != '\0' )
	{
		bj_decoded_image_t lumaImg{};
		if ( ext->materials->pfnDecodeImageFile( mat.lumaPath, 64, &lumaImg ) && lumaImg.rgba && lumaImg.width > 0 && lumaImg.height > 0 )
		{
			size_t nPix = static_cast<size_t>( lumaImg.width ) * static_cast<size_t>( lumaImg.height );
			double sr = 0.0, sg = 0.0, sb = 0.0;
			for ( size_t i = 0; i < nPix; ++i )
			{
				sr += lumaImg.rgba[i * 4 + 0];
				sg += lumaImg.rgba[i * 4 + 1];
				sb += lumaImg.rgba[i * 4 + 2];
			}
			if ( nPix > 0 )
			{
				item.hasLuma = true;
				item.avgLuma = Color3(
					static_cast<float>( ( sr / nPix ) / 255.0 ),
					static_cast<float>( ( sg / nPix ) / 255.0 ),
					static_cast<float>( ( sb / nPix ) / 255.0 ) );
			}
		}
		if ( ext->materials->pfnFreeDecodedImage )
			ext->materials->pfnFreeDecodedImage( &lumaImg );
	}

	std::string diffPath;
	if ( foundMat && mat.diffusePath[0] != '\0' )
		diffPath = mat.diffusePath;
	else if ( allowDirectFallback )
		diffPath = std::string( "textures/" ) + texName;

	if ( !diffPath.empty() )
	{
		bj_decoded_image_t diffImg{};
		if ( ext->materials->pfnDecodeImageFile( diffPath.c_str(), 128, &diffImg ) && diffImg.rgba && diffImg.width > 0 && diffImg.height > 0 )
		{
			size_t nPix = static_cast<size_t>( diffImg.width ) * static_cast<size_t>( diffImg.height );
			item.hasDiffuse = true;
			item.diffuse.name = texName;
			item.diffuse.width = static_cast<int>( diffImg.width );
			item.diffuse.height = static_cast<int>( diffImg.height );
			item.diffuse.rgb.resize( nPix * 3 );
			for ( size_t i = 0; i < nPix; ++i )
			{
				item.diffuse.rgb[i * 3 + 0] = diffImg.rgba[i * 4 + 0];
				item.diffuse.rgb[i * 3 + 1] = diffImg.rgba[i * 4 + 1];
				item.diffuse.rgb[i * 3 + 2] = diffImg.rgba[i * 4 + 2];
			}
		}
		if ( ext->materials->pfnFreeDecodedImage )
			ext->materials->pfnFreeDecodedImage( &diffImg );
	}

	auto [ins, ok] = m_cache.emplace( std::move( key ), std::move( item ) );
	if ( outAvgLuma && ins->second.hasLuma )
		*outAvgLuma = ins->second.avgLuma;
	return ins->second.hasDiffuse ? &ins->second.diffuse : nullptr;
}

} // namespace lightbake
