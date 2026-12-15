//=====================================================================================//
//
// Purpose: Viewport baked preview shader uploader, click auto-restore hook, and name repair
//
//=====================================================================================//

#pragma once

#include "LightBakeTypes.h"

namespace lightbake
{

class PreviewManager
{
public:
	~PreviewManager();

	bool HasActivePreview() const;
	bool ApplyPreview( const SceneData &scene, const BakeSettings &settings, const ProgressCallback &progressCb );
	bool RestorePreview( bool immediateDestroy );
	void DestroyDeferredShaders();
	void UpdateMouseHook( bool enable );
	void FixBakedTextureNames( qWorld_t *world );

private:
	struct SavedFaceState
	{
		int editorEntityId = 0;
		int editorBrushId = 0;
		int editorFaceId = 0;
		qShader_t *origShader = nullptr;
		qTexDef_t origTexDef{};
		std::vector<vec3_t> origUVs;
		qShader_t *bakedShader = nullptr;
		std::string bakedShaderName;
		bool applied = false;
	};

	qShader_t *UploadBakedShader( const char *name, const uint8_t *rgbData, int width, int height );
	qFace_t *FindMatchingFace( qWorld_t *world, const SavedFaceState &saved ) const;

	qWorld_t *m_previewWorld = nullptr;
	uint32_t m_generation = 0;
	bool m_extLightmapPreview = false;
	std::vector<SavedFaceState> m_savedFaces;
	std::vector<qShader_t *> m_deferredDestroy;
};

PreviewManager &GetPreviewManager();

} // namespace lightbake
