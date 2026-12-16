#ifndef JACK_MATERIAL_API_H
#define JACK_MATERIAL_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BJ_HOST_EXT_VERSION 1

typedef struct bj_material_desc_s {
    char name[128];
    char sourceFile[260];
    char surfaceMaterial[64];
    char diffusePath[260];
    char normalPath[260];
    char glossPath[260];
    char bumpPath[260];
    char lumaPath[260];
    char detailPath[260];
    float smoothness;
    float reflectScale;
    float refractScale;
    float reliefScale;
    float aberrationScale;
    float textureScaleX;
    float textureScaleY;
    float detailScaleX;
    float detailScaleY;
} bj_material_desc_t;

typedef struct bj_decoded_image_s {
    uint32_t width;
    uint32_t height;
    int numChannels; // 1 = grayscale/BC4, 2 = BC5, 3 = RGB, 4 = RGBA
    int hasAlpha;
    uint8_t* rgba;   // width * height * 4 bytes, freed via pfnFreeDecodedImage
} bj_decoded_image_t;

typedef struct bj_material_settings_s {
    int enabled;
    int enableNormal;
    int enableGloss;
    int enableLuma;
    int maxTextureDim; // 512, 1024, 2048
    float normalStrength;
    float specularStrength;
} bj_material_settings_t;

typedef void (*pfnBjReloadCallback_t)(void* userData);

typedef struct bj_host_ext_s {
    uint32_t structSize;
    uint32_t apiVersion;

    // Material registry
    void (*pfnClearMaterials)(void);
    int  (*pfnRegisterMaterial)(const bj_material_desc_t* mat);
    int  (*pfnFindMaterial)(const char* texName, const char* ownerHint, bj_material_desc_t* outMat);
    int  (*pfnGetMaterialCount)(void);
    int  (*pfnGetMaterialAt)(int index, bj_material_desc_t* outMat);

    // Material render settings
    void (*pfnGetMaterialSettings)(bj_material_settings_t* outSettings);
    void (*pfnSetMaterialSettings)(const bj_material_settings_t* settings);

    // Asset resolution & image decoding (.dds DXT1/3/5/ATI1/ATI2/BC7/BC6H, .tga, .png, .bmp, .jpg)
    int  (*pfnResolveAssetPath)(const char* relPath, char* outFullPath, int outFullPathCap);
    int  (*pfnDecodeImageFile)(const char* relOrAbsPath, int maxDim, bj_decoded_image_t* outImg);
    void (*pfnFreeDecodedImage)(bj_decoded_image_t* img);

    // Separate lightmap preview channel (leaves face base texture & UV untouched)
    void (*pfnClearFaceLightmaps)(void);
    int  (*pfnSetFaceLightmap)(uint32_t entityId, uint32_t brushId, int faceIndex,
                               int texW, int texH, const uint8_t* rgbData,
                               const float* uvXYPairs, int vertCount);
    void (*pfnCommitLightmaps)(void);

    // Plugin callback invoked automatically after active profile/assets reload
    void (*pfnRegisterReloadHandler)(pfnBjReloadCallback_t cb, void* userData);

    // UI helpers
    void (*pfnInvalidateViewport)(void);
    void (*pfnLogMessage)(const char* msg);

    // Camera & Walk Mode helpers
    int (*pfnGetActiveCamera)(float* outPos3, float* outAngles3);
    void (*pfnSetActiveCamera)(const float* pos3, const float* angles3);
    void (*pfnSetWalkModeHandler)(void (*cb)(float dtSeconds, int keyMask, void* userData), void* userData);

    // Dialog helpers
    void (*pfnDialogAddButton)(const char* btnText, void (*cb)(void));
    void (*pfnDialogSetFloat)(const char* key, float value);
    void (*pfnDialogSetInt)(const char* key, int value);
} bj_host_ext_t;

#define BJ_WALK_KEY_FORWARD  (1 << 0)
#define BJ_WALK_KEY_BACK     (1 << 1)
#define BJ_WALK_KEY_LEFT     (1 << 2)
#define BJ_WALK_KEY_RIGHT    (1 << 3)
#define BJ_WALK_KEY_JUMP     (1 << 4)
#define BJ_WALK_KEY_SPRINT   (1 << 5)
#define BJ_WALK_KEY_CROUCH   (1 << 6)
#define BJ_WALK_KEY_EXIT     (1 << 7)

typedef void (*pfnBjWalkTickCallback_t)(float dtSeconds, int keyMask, void* userData);

typedef int (*vpBlackJackExtInit_t)(const bj_host_ext_t* hostExt, int version);

#ifdef __cplusplus
}
#endif

#endif // JACK_MATERIAL_API_H
