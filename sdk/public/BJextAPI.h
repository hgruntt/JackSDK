#ifndef BJextAPI_H
#define BJextAPI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BJ_HOST_EXT_VERSION 3

// Subsystem interface IDs for pfnGetInterface()
#define BJ_EXT_IFACE_MATERIALS "BJ_Materials_v1"
#define BJ_EXT_IFACE_RENDER    "BJ_Render_v1"
#define BJ_EXT_IFACE_VIEWPORT  "BJ_Viewport_v1"
#define BJ_EXT_IFACE_SCENE     "BJ_Scene_v1"
#define BJ_EXT_IFACE_UI        "BJ_UI_v1"

//=====================================================================================
// Shared data structures
//=====================================================================================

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

typedef struct bj_fog_state_s {
    int enabled;
    int fogMode;        // 0 = linear (start/end), 1 = exp2 (density)
    float startDist;
    float endDist;
    float density;
    float colorR;
    float colorG;
    float colorB;
    int overrideSkyColor;
    float skyR;
    float skyG;
    float skyB;
} bj_fog_state_t;

typedef struct bj_ray_hit_s {
    int hit;
    uint32_t brushId;
    int faceIndex;
    float distance;
    float pos[3];
    float normal[3];
} bj_ray_hit_t;

// Input key mask for viewport tick / movement hooks
#define BJ_WALK_KEY_FORWARD  (1 << 0)
#define BJ_WALK_KEY_BACK     (1 << 1)
#define BJ_WALK_KEY_LEFT     (1 << 2)
#define BJ_WALK_KEY_RIGHT    (1 << 3)
#define BJ_WALK_KEY_JUMP     (1 << 4)
#define BJ_WALK_KEY_SPRINT   (1 << 5)
#define BJ_WALK_KEY_CROUCH   (1 << 6)
#define BJ_WALK_KEY_EXIT     (1 << 7)

// Tool event types for pfnSetToolHandler (0=hover, 1=press, 2=drag, 3=release, 4=exit)
#define BJ_TOOL_EVENT_HOVER   0
#define BJ_TOOL_EVENT_PRESS   1
#define BJ_TOOL_EVENT_DRAG    2
#define BJ_TOOL_EVENT_RELEASE 3
#define BJ_TOOL_EVENT_EXIT    4

typedef void (*pfnBjReloadCallback_t)(void* userData);
typedef void (*pfnBjWalkTickCallback_t)(float dtSeconds, int keyMask, void* userData);
typedef void (*pfnBjPaint3DCallback_t)(int eventType, const float* hitPos3, const float* hitNormal3, int shiftDown, void* userData);
typedef void (*pfnBjRenderOverlayCallback_t)(int renderMode3D, const float* camPos3, void* userData);
typedef void (*pfnBjTickCallback_t)(float dtSeconds, void* userData);
typedef void (*pfnBjToolbarCallback_t)(void* userData);

// Toolbar slots for plugin buttons
#define BJ_TOOLBAR_MAIN    0   // Top main toolbar
#define BJ_TOOLBAR_TOOLS   1   // Left vertical tools bar
#define BJ_TOOLBAR_PLUGINS 2   // Dedicated Plugins toolbar (created on demand)

typedef struct bj_toolbar_item_s {
    const char* id;          // Unique item id, e.g. "vpGizmo3D.translate"
    const char* label;       // Short label
    const char* tooltip;     // Tooltip text
    const char* iconKey;     // Built-in icon hint: "move", "rotate", "scale", "gizmo", "walk", "fog", "brush", "sound", "light"
    int toolbarSlot;         // BJ_TOOLBAR_*
    int checkable;           // 1 = toggle button
    int checked;             // initial checked state
    pfnBjToolbarCallback_t onClick;
    void* userData;
} bj_toolbar_item_t;

// Raw 3D viewport input event for gizmo / manipulation plugins
#define BJ_VP_EVENT_MOUSE_MOVE    0
#define BJ_VP_EVENT_MOUSE_PRESS   1
#define BJ_VP_EVENT_MOUSE_RELEASE 2
#define BJ_VP_EVENT_KEY_PRESS     3

#define BJ_MOD_SHIFT (1 << 0)
#define BJ_MOD_CTRL  (1 << 1)
#define BJ_MOD_ALT   (1 << 2)

#define BJ_BTN_LEFT   1
#define BJ_BTN_RIGHT  2
#define BJ_BTN_MIDDLE 3

typedef struct bj_viewport_event_s {
    int type;           // BJ_VP_EVENT_*
    int button;         // BJ_BTN_* for mouse press/release
    int key;            // ASCII upper ('G','R','S','X','Y','Z') or special (27=Esc, 13=Enter)
    int modifiers;      // BJ_MOD_*
    int mouseX;
    int mouseY;
    int deltaX;
    int deltaY;
    float rayOrigin[3];
    float rayDir[3];
    int viewWidth;
    int viewHeight;
    float fovDeg;
} bj_viewport_event_t;

// Return non-zero if event was consumed by the plugin.
typedef int (*pfnBjViewportInputCallback_t)(const bj_viewport_event_t* ev, void* userData);

//=====================================================================================
// Modular subsystem interfaces (versioned & independently extensible)
//=====================================================================================

typedef struct bj_ext_materials_s {
    uint32_t structSize;
    uint32_t apiVersion;

    void (*pfnClearMaterials)(void);
    int  (*pfnRegisterMaterial)(const bj_material_desc_t* mat);
    int  (*pfnFindMaterial)(const char* texName, const char* ownerHint, bj_material_desc_t* outMat);
    int  (*pfnGetMaterialCount)(void);
    int  (*pfnGetMaterialAt)(int index, bj_material_desc_t* outMat);

    void (*pfnGetMaterialSettings)(bj_material_settings_t* outSettings);
    void (*pfnSetMaterialSettings)(const bj_material_settings_t* settings);

    int  (*pfnResolveAssetPath)(const char* relPath, char* outFullPath, int outFullPathCap);
    int  (*pfnDecodeImageFile)(const char* relOrAbsPath, int maxDim, bj_decoded_image_t* outImg);
    void (*pfnFreeDecodedImage)(bj_decoded_image_t* img);

    void (*pfnRegisterReloadHandler)(pfnBjReloadCallback_t cb, void* userData);
} bj_ext_materials_t;

typedef struct bj_ext_render_s {
    uint32_t structSize;
    uint32_t apiVersion;

    // Separate lightmap preview channel (leaves face base texture & UV untouched)
    void (*pfnClearFaceLightmaps)(void);
    int  (*pfnSetFaceLightmap)(uint32_t entityId, uint32_t brushId, int faceIndex,
                               int texW, int texH, const uint8_t* rgbData,
                               const float* uvXYPairs, int vertCount);
    void (*pfnCommitLightmaps)(void);

    // Environment (fog & skybox color)
    void (*pfnSetEnvironment)(const bj_fog_state_t* state);
    void (*pfnGetEnvironment)(bj_fog_state_t* outState);

    // Plugin 3D overlay render hook (called inside active GL context at end of 3D pass)
    void (*pfnRegisterOverlayHook)(pfnBjRenderOverlayCallback_t cb, void* userData);
    void (*pfnUnregisterOverlayHook)(pfnBjRenderOverlayCallback_t cb, void* userData);
} bj_ext_render_t;

typedef struct bj_ext_viewport_s {
    uint32_t structSize;
    uint32_t apiVersion;

    // Active 3D camera
    int  (*pfnGetActiveCamera)(float* outPos3, float* outAngles3);
    void (*pfnSetActiveCamera)(const float* pos3, const float* angles3);

    // Movement / input override hook (e.g. Walk Mode)
    void (*pfnSetInputTickHandler)(pfnBjWalkTickCallback_t cb, void* userData);

    // Interactive 3D viewport tool hook (hover/press/drag/release/exit on brush faces)
    void (*pfnSetToolHandler)(pfnBjPaint3DCallback_t cb, void* userData);

    // Passive periodic UI-thread tick (e.g. 3D sound listener & selection polling)
    void (*pfnRegisterTickHandler)(pfnBjTickCallback_t cb, void* userData);
    void (*pfnUnregisterTickHandler)(pfnBjTickCallback_t cb, void* userData);

    // Host raycast against renderable brush faces
    int  (*pfnRaycastWorld)(const float* origin3, const float* dir3, float maxDist, bj_ray_hit_t* outHit);

    // Grid / snap info and raw 3D viewport input hook (for gizmo/transform plugins)
    int  (*pfnGetGridSize)(void);
    int  (*pfnIsSnapEnabled)(void);
    void (*pfnRegisterViewportInputHook)(pfnBjViewportInputCallback_t cb, void* userData);
    void (*pfnUnregisterViewportInputHook)(pfnBjViewportInputCallback_t cb, void* userData);

    // Viewport PNG screenshot capture (0=3D, 1=TopXY, 2=FrontXZ, 3=SideYZ)
    int  (*pfnCaptureViewportPng)(int viewId, int maxWidth, uint8_t** outPngBytes, int* outByteLen);
    void (*pfnFreeCapturedImage)(uint8_t* ptr);
} bj_ext_viewport_t;

typedef struct bj_ext_scene_s {
    uint32_t structSize;
    uint32_t apiVersion;

    void     (*pfnPushUndo)(void);
    int      (*pfnGetSelectedEntityCount)(void);
    uint32_t (*pfnGetSelectedEntityIdAt)(int index);
    int      (*pfnGetEntityTransform)(uint32_t entityId, float* outOrigin3, float* outAngles3, float* outScale);
    int      (*pfnSetEntityTransform)(uint32_t entityId, const float* origin3, const float* angles3, float scale, int hasScale);
    int      (*pfnUpsertEntityKeyValue)(const char* classname, const char* key, const char* value);
    uint32_t (*pfnSpawnEntityCopy)(uint32_t templateEntityId, const char* fallbackClass, const char* fallbackModel,
                                   const float* origin3, const float* angles3, float scale, int hasScale);

    // Selection bounds & transforms (entities + brushes, preserves clipped brush geometry)
    int      (*pfnGetSelectedBrushCount)(void);
    uint32_t (*pfnGetSelectedBrushIdAt)(int index);
    int      (*pfnGetSelectionBounds)(float* outMins3, float* outMaxs3);
    void     (*pfnTranslateSelection)(const float* delta3);
    void     (*pfnRotateSelection)(const float* pivot3, const float* anglesDelta3);
    void     (*pfnScaleSelection)(const float* pivot3, const float* scaleFactor3);
    void*    (*pfnCaptureSelectionSnapshot)(void);
    void     (*pfnRestoreSelectionSnapshot)(void* snapshot);
    void     (*pfnFreeSelectionSnapshot)(void* snapshot);
    // Create a convex solid brush directly in worldspawn from plane triplets (faceCount * 9 floats).
    uint32_t (*pfnAddBrushFromPlanes)(int faceCount, const float* planePts9Array, const char* textureName);

    // MCP / automation scene manipulation helpers
    uint32_t (*pfnCreateEntityWithBox)(const char* classname, const float* origin3, const float* angles3,
                                       const char* kvPairsNewline, const float* boxMins3, const float* boxMaxs3,
                                       const char* textureName);
    int      (*pfnSetEntityKeyValueById)(uint32_t entityId, const char* key, const char* value);
    // faceIndex == -1 updates all faces; uvMask bits: 1=scaleU, 2=scaleV, 4=shiftU, 8=shiftV, 16=rotation
    int      (*pfnSetBrushFaceTexture)(uint32_t brushId, int faceIndex, const char* textureName,
                                       const float* uvScaleShiftRot5, int uvMask);
    int      (*pfnDeleteById)(uint32_t objectId);
    void     (*pfnSelectByIds)(const uint32_t* ids, int count, int clearPrev);
    int      (*pfnGetLoadedTextureCount)(void);
    const char* (*pfnGetLoadedTextureNameAt)(int index);
    void     (*pfnUndo)(void);
    void     (*pfnRedo)(void);
} bj_ext_scene_t;

typedef struct bj_ext_ui_s {
    uint32_t structSize;
    uint32_t apiVersion;

    void (*pfnInvalidateViewport)(void);
    void (*pfnLogMessage)(const char* msg);

    void (*pfnDialogAddButton)(const char* btnText, void (*cb)(void));
    void (*pfnDialogSetFloat)(const char* key, float value);
    void (*pfnDialogSetInt)(const char* key, int value);
    void (*pfnDialogAddSliderFloat)(const char* key, const char* label, float value, float minVal, float maxVal, float step);
    void (*pfnDialogRegisterChangeHandler)(void (*cb)(const char* key));

    // Toolbar integration (BJextAPI v3)
    int  (*pfnRegisterToolbarButton)(const bj_toolbar_item_t* item);
    void (*pfnSetToolbarButtonChecked)(const char* id, int checked);
} bj_ext_ui_t;

//=====================================================================================
// Root host extension descriptor passed to vpBlackJackExtInit()
//=====================================================================================

typedef struct bj_host_ext_s {
    uint32_t structSize;
    uint32_t apiVersion;

    // Lookup versioned subsystem tables by BJ_EXT_IFACE_* name
    const void* (*pfnGetInterface)(const char* ifaceName);

    // Direct pointers for convenient zero-overhead access
    const bj_ext_materials_t* materials;
    const bj_ext_render_t*    render;
    const bj_ext_viewport_t*  viewport;
    const bj_ext_scene_t*     scene;
    const bj_ext_ui_t*        ui;
} bj_host_ext_t;

typedef int (*vpBlackJackExtInit_t)(const bj_host_ext_t* hostExt, int version);

#ifdef __cplusplus
}
#endif

#endif // BJextAPI_H
