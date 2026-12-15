//=====================================================================================//
//
// Purpose: WAD3 texture cache and .rad / info_texlights emission catalog
//
//=====================================================================================//

#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "LightBakeTypes.h"

namespace lightbake
{

struct DecodedWadTexture
{
	std::string name;
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgb; // width * height * 3
};

class WadTextureCache
{
public:
	void ScanDirectory( const std::string &dirPath );
	const DecodedWadTexture *FindOrDecode( const char *name );
	int IndexedCount() const { return static_cast<int>( m_entries.size() ); }
	int DecodedCount() const { return m_decodedCount; }
	void Clear();

	static void SampleBilinearRGB( const DecodedWadTexture *tex, float uTexel, float vTexel, float &outR, float &outG, float &outB );

private:
	struct IndexEntry
	{
		std::string name;
		std::string wadPath;
		int fileOffset = 0;
		int diskSize = 0;
	};

	bool IndexWadFile( const std::string &wadPath );
	bool DecodeEntry( size_t index, DecodedWadTexture &outTex );
	static std::string NormalizeName( const char *name );

	std::vector<IndexEntry> m_entries;
	std::unordered_map<std::string, size_t> m_lookup;
	std::unordered_map<size_t, DecodedWadTexture> m_decoded;
	int m_decodedCount = 0;
};

class TexLightCatalog
{
public:
	void Clear();
	void ScanRadDirectory( const std::string &dirPath );
	void LoadInfoTexlights( qWorld_t *world );
	bool Lookup( const char *texName, Color3 &outColor, bool &outScalar ) const;
	int Count() const { return static_cast<int>( m_rules.size() ); }

private:
	struct Entry
	{
		std::string name;
		Color3 color;
		bool scalar = false;
	};

	void AddOrUpdate( const char *name, const Color3 &color, bool scalar );
	int ParseRadFile( const std::string &radPath );
	static const char *StripAnimatedPrefix( const char *name );

	std::vector<Entry> m_rules;
};

class ExternalTextureCache
{
public:
	void Clear();
	const DecodedWadTexture *FindOrDecodeMatDiffuse( const char *texName, bool allowDirectFallback, Color3 *outAvgLuma = nullptr );

private:
	struct CacheItem
	{
		bool hasDiffuse = false;
		DecodedWadTexture diffuse;
		bool hasLuma = false;
		Color3 avgLuma;
	};
	std::unordered_map<std::string, CacheItem> m_cache;
};

WadTextureCache &GetWadCache();
ExternalTextureCache &GetExtTextureCache();
TexLightCatalog &GetTexLightCatalog();

} // namespace lightbake
