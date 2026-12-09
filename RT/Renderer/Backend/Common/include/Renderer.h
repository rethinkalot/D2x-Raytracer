#pragma once

// The descent code likes to mess with padding, so public headers should use pragma pack to
// restore expected packing!
#pragma pack(push, 8)

#include "ApiTypes.h"
#include "Core/MiniMath.h"
#include "Core/Arena.h"

// ------------------------------------------------------------------

#define RT_MAX_TEXTURES  (3*2010)
#define RT_MAX_BITMAP_FILES (2620) // mirrored from the game to avoid dependency on game headers 
#define RT_MAX_OBJ_BITMAPS (700) // mirrored from the game to avoid dependency on game headers 
#define RT_EXTRA_BITMAP_COUNT (256) // for GLTF loading, the ASE models (xmodel) and such, some extra headroom
#define RT_EXTRA_BITMAPS_START (RT_MAX_BITMAP_FILES + RT_MAX_OBJ_BITMAPS)
#define RT_MAX_MATERIALS (RT_MAX_BITMAP_FILES + RT_MAX_OBJ_BITMAPS + RT_EXTRA_BITMAP_COUNT)
#define RT_MAX_SEGMENTS (9000) // mirrored from the game to avoid dependency on game headers
#define RT_SIDES_PER_SEGMENT (6)
#define RT_TRIANGLES_PER_SIDE (2)
#define RT_MAX_MATERIAL_EDGES (RT_MAX_SEGMENTS*RT_SIDES_PER_SEGMENT)
#define RT_MAX_TRIANGLES (RT_MAX_SEGMENTS*RT_SIDES_PER_SEGMENT*RT_TRIANGLES_PER_SIDE)
#define RT_MAX_LIGHTS (150)
#define RT_RENDER_MASK_LEVELGEOMETRY (1)
#define RT_RENDER_MASK_PORTALS (2)
#define RT_RENDER_MASK_TERRAIN (4)
#define RT_RENDER_MASK_OBJECTS (8)
#define RT_RENDER_MASK_COCKPIT (16)
#define RT_RENDER_MASK_PROJECTILES (32) // weapon objects (Projectiles Cast Shadows)
// OR this in for triangle->material_edge_index for poly objects and have them
// skip the material edges array...
#define RT_TRIANGLE_HOLDS_MATERIAL_EDGE  (1 << 31)
#define RT_TRIANGLE_HOLDS_MATERIAL_INDEX (1 << 30)
#define RT_TRIANGLE_MATERIAL_INSTANCE_OVERRIDE (0xFFFF)

// Some built in materials to use
#define RT_MATERIAL_FLAT_WHITE       (RT_MAX_MATERIALS - 1)
#define RT_MATERIAL_EMISSIVE_WHITE   (RT_MAX_MATERIALS - 2)
#define RT_MATERIAL_ENDLEVEL_TERRAIN (RT_MAX_MATERIALS - 3)
#define RT_MATERIAL_COCKPIT_UI       (RT_MAX_MATERIALS - 4)
#define RT_MATERIAL_SATELLITE        (RT_MAX_MATERIALS - 5)
#define RT_MATERIAL_BLACK            (RT_MAX_MATERIALS - 6)

typedef struct RT_Arena RT_Arena;
typedef struct RT_Config RT_Config;

typedef struct RT_MaterialEdge
{
	uint16_t mat1; // equivalent to tmap_num1
	uint16_t mat2; // equivalent to tmap_num2
	float u, v;
} RT_MaterialEdge;

typedef struct RT_Camera
{
	RT_Vec3 position;
	RT_Vec3 up;
	RT_Vec3 forward;
	RT_Vec3 right;
	float vfov; // degrees
	float near_plane;
	float far_plane;
} RT_Camera;

typedef struct RT_RendererInitParams
{
	RT_Arena* arena;
	void* window_handle;
} RT_RendererInitParams;

enum RT_RenderMeshFlags
{
	RT_RenderMeshFlags_ReverseCulling = (1 << 0),
	RT_RenderMeshFlags_Teleport       = (1 << 1), // signifies that the prev transform should be discarded, because the mesh moved in a discontinuous way.
};

typedef struct RT_RenderKey
{
	union
	{
		struct
		{
			int signature;
			int submodel_index;
		};
		uint64_t value;
	};
} RT_RenderKey;

typedef struct RT_RenderMeshParams
{
	RT_RenderKey key; // unique identifier to automatically track prev transforms (adding this to the renderer was maybe a mistake, but it's here now)
	uint32_t flags;
	RT_ResourceHandle mesh_handle;
	const RT_Mat4* transform;
	const RT_Mat4* prev_transform; // if you supply this the renderer uses it instead of the tracked prev transform it knows from the key
	uint32_t color;
	uint16_t material_override;
	uint32_t instance_mask;
} RT_RenderMeshParams;

// Volatile: Must match common.hlsl
typedef enum RT_DebugRenderMode
{
	RT_DebugRenderMode_None,
	RT_DebugRenderMode_Normals,
	RT_DebugRenderMode_Depth,
	RT_DebugRenderMode_Albedo,
	RT_DebugRenderMode_Emissive,
	RT_DebugRenderMode_Diffuse,
	RT_DebugRenderMode_Specular,
	RT_DebugRenderMode_Motion,
	RT_DebugRenderMode_MetallicRoughness,
	RT_DebugRenderMode_HistoryLength,
	RT_DebugRenderMode_Materials,
	RT_DebugRenderMode_FirstMoment,
	RT_DebugRenderMode_SecondMoment,
	RT_DebugRenderMode_Variance,
	RT_DebugRenderMode_Bloom0,
	RT_DebugRenderMode_Bloom1,
	RT_DebugRenderMode_Bloom2,
	RT_DebugRenderMode_Bloom3,
	RT_DebugRenderMode_Bloom4,
	RT_DebugRenderMode_Bloom5,
	RT_DebugRenderMode_Bloom6,
	RT_DebugRenderMode_Bloom7,
	RT_DebugRenderMode_COUNT,
} RT_DebugRenderMode;

typedef struct RT_RendererIO
{
	// in:
	bool scene_transition; // set to true on a frame where there is a jumpcut or scene transition to avoid ghosting
	bool debug_line_depth_enabled;
	RT_Vec4 screen_overlay_color;
	float delta_time;
	// 3D cockpit effects, set by the game every frame (render.c)
	float cockpit_floor;        // minimum brightness, x the Cockpit Brightness setting
	RT_Vec3 cockpit_glow;       // invulnerability light on the cockpit
	float cockpit_cloak;        // 0..1 cloaked
	RT_Vec3 cockpit_cloak_color;
	float cockpit_time;

	// in/out:
	int debug_render_mode;
	RT_Config *config;

	// out:
	bool frame_frozen;

	// in: the render profile the game is on (file name in assets/render_presets, "" = none yet),
	// shown at the top of the Save Settings "Save to profile:" popup.
	char active_profile[64];

	// in: the pilot's own adjustments from the game's Raytracing Options, put on top of the renderer's
	// values only when they go to the GPU, so the renderer window and the profiles keep their plain
	// values. Scales are 0..1 of the renderer's value; offsets only ever darken. Off until pilot_set.
	bool  pilot_set;
	float pilot_bloom, pilot_sharpen, pilot_vignette, pilot_specular, pilot_roughness;
	float pilot_exposure; // added, -2..0
	float pilot_gamma;    // added, 0..1 (higher gamma = darker)
	float pilot_surface_glow;            // the faint self-glow, as a strength (0.15 = as authored), capped by surface_glow
	float pilot_light_glow, pilot_effect_glow; // 0..1 of the renderer's light_glow / effect_glow
} RT_RendererIO;

static char g_rt_texture_format_bpp[] =
{
	4,
	4,
	1,
};

typedef enum RT_TextureFlag
{
	RT_TextureFlag_None,
	RT_TextureFlag_NoMips = 1
} RT_TextureFlag;

typedef struct RT_UploadTextureParams
{
	RT_Image image;
	uint8_t  flags;
	const char *name; // Optional, used for enhanced graphics debugging
} RT_UploadTextureParams;

typedef struct RT_Triangle
{
	// NOTE(daniel): I go through the effort of making these unions mostly to indicate
	// that there is code that depends on these members being packed together in order.
	union
	{
		struct
		{
			RT_Vec3 pos0;
			RT_Vec3 pos1;
			RT_Vec3 pos2;
		};
		RT_Vec3 positions[3];
	};

	union
	{
		struct
		{
			RT_Vec3 normal0;
			RT_Vec3 normal1;
			RT_Vec3 normal2;
		};
		RT_Vec3 normals[3];
	};

	union
	{
		struct
		{
			RT_Vec4 tangent0;
			RT_Vec4 tangent1;
			RT_Vec4 tangent2;
		};
		RT_Vec4 tangents[3];
	};

	union
	{
		struct
		{
			RT_Vec2 uv0;
			RT_Vec2 uv1;
			RT_Vec2 uv2;
		};
		RT_Vec2 uvs[3];
	};

	uint32_t color;
	uint32_t material_edge_index;

	// Level/portal ownership used by Retrace Rays. Non-level geometry must use -1.
	bool portal;
	int32_t segment;
	int32_t segment_adjacent;
	bool terrain;
    uint32_t baked_lighting; // Three 10-bit original mine vertex light values.
} RT_Triangle;

typedef struct RT_UploadMeshParams
{
	size_t triangle_count;
	RT_Triangle* triangles;

	const char* name; // Optional, used for enhanced graphics debugging
} RT_UploadMeshParams;

typedef struct RT_DoRendererDebugMenuParams
{
	bool ui_has_cursor_focus;
} RT_DoRendererDebugMenuParams;

// @Volatile: Must match definition in common.hlsl
typedef enum RT_MaterialFlags
{
	RT_MaterialFlag_BlackbodyRadiator = 0x1, // things like lava, basically just treats the albedo as an emissive map and skips all shading
	RT_MaterialFlag_NoCastingShadow   = 0x2,
	RT_MaterialFlag_Light             = 0x4,
	RT_MaterialFlag_Fsr2ReactiveMask  = 0x8,
	RT_MaterialFlag_GameBitmap        = 0x10,
	RT_MaterialFlag_Flicker           = 0x40  // .material "flicker = 1": glow flickers (reactor walls); 0x20 is taken by the VR opaque path
} RT_MaterialFlags;

typedef enum RT_MaterialTextureSlot
{
    RT_MaterialTextureSlot_Albedo,
    RT_MaterialTextureSlot_Normal,
    RT_MaterialTextureSlot_Metalness,
    RT_MaterialTextureSlot_Roughness,
    RT_MaterialTextureSlot_Emissive,
    RT_MaterialTextureSlot_COUNT
} RT_MaterialTextureSlot;

typedef enum RT_MaterialTextureLoadState
{
	RT_MaterialTextureLoadState_Unloaded,
	RT_MaterialTextureLoadState_Loaded,
	RT_MaterialTextureLoadState_Obsolete
} RT_MaterialTextureLoadState;

typedef struct RT_Material
{
	union
	{
		struct
		{
			RT_ResourceHandle albedo_texture;
			RT_ResourceHandle normal_texture;
			RT_ResourceHandle metalness_texture;
			RT_ResourceHandle roughness_texture;
			RT_ResourceHandle emissive_texture;
		};
		RT_ResourceHandle textures[RT_MaterialTextureSlot_COUNT];
	};
	float metalness;
	float roughness;
	RT_Vec3 emissive_color;
	float emissive_strength;
	uint32_t flags;
	bool always_load_texture;
	RT_MaterialTextureLoadState texture_load_state;
	RT_MaterialTextureLoadState texture_load_state_next;  // used when loading level to determine if the texture should be loaded or unloaded
} RT_Material;

typedef struct RT_SceneSettings
{
	RT_Camera* camera;
	uint32_t render_width_override;
	uint32_t render_height_override;
	bool render_blit;
	int32_t render_segment;
	bool external;
} RT_SceneSettings;

typedef struct RT_RasterTrianglesParams
{
	RT_ResourceHandle texture_handle;
	RT_RasterTriVertex* vertices;
	uint32_t num_vertices;
	RT_ResourceHandle emissive_handle; // optional: added on top, unlit (briefing robot glow)
} RT_RasterTrianglesParams;

typedef struct RT_RasterLinesParams
{
	RT_RasterLineVertex* vertices;
	uint32_t num_vertices;
} RT_RasterLinesParams;

// ------------------------------------------------------------------

RT_API void RT_RendererInit(const RT_RendererInitParams* renderInitParams);
RT_API RT_RendererIO *RT_GetRendererIO(void);
RT_API void RT_RendererExit(void);

RT_API void RT_BeginFrame(void);
RT_API void RT_BeginScene(const RT_SceneSettings* scene_settings);
RT_API void RT_EndScene(void);
// VR-specific preferences are independent of desktop render settings.
typedef struct RT_VRGraphicsSettings {
    int resolution_mode; // 0=spatial default, 1/2=legacy sizing, 3/4/5=FSR Quality/Balanced/Performance
    int scale_percent;  // linear percentage per axis, 50..150
    int mirror_mode;    // 0=fill/crop, 1=fit full eye, 2=disable gameplay mirror
    int show_timing;
} RT_VRGraphicsSettings;
typedef struct RT_VRGraphicsState {
    RT_VRGraphicsSettings settings;
    unsigned recommended_width,recommended_height,eye_width,eye_height,legacy_cap;
    float refresh_hz,gpu_ms;
      float runtime_gpu_ms,frame_interval_ms;
    int active,timing_enabled;
    char headset[128];
} RT_VRGraphicsState;
RT_API RT_VRGraphicsState RT_VRGetGraphicsState(void);
RT_API bool RT_VRSaveGraphicsSettings(const RT_VRGraphicsSettings* settings);

RT_API bool RT_VRActive(void);
// True while the headset compositor is pacing frames; false means use the normal frame cap.
RT_API bool RT_VRCompositorPaced(void);
// Cockpit camera monitors (desktop and VR): gives view 0 or 1 its own scene
// data, render targets and history, so it never waits for another view's GPU
// work or blends in the other monitor's image.
//   RT_CAMERA_VIEW_UNAVAILABLE: render the old way (wait for shared data).
//   RT_CAMERA_VIEW_RENDER: render the view, then blit it.
//   RT_CAMERA_VIEW_REUSE: skip rendering (VR half-rate); blit its last image.
// RT_EndCameraView must follow anything but UNAVAILABLE, after the blit.
#define RT_CAMERA_VIEW_UNAVAILABLE 0
#define RT_CAMERA_VIEW_RENDER 1
#define RT_CAMERA_VIEW_REUSE 2
RT_API int RT_BeginCameraView(int view);
RT_API void RT_EndCameraView(void);
RT_API float RT_VRObjectScale(void);
RT_API void RT_EndFrame(void);
RT_API void RT_SwapBuffers(void);

RT_API RT_MaterialEdge *RT_GetMaterialEdgesArray(void);
RT_API uint16_t        *RT_GetMaterialIndicesArray(void);

// Needs to be called in a place where Dear ImGui can be used.
RT_API void RT_DoRendererDebugMenus(const RT_DoRendererDebugMenuParams *params);

RT_API RT_ResourceHandle RT_UploadTexture(const RT_UploadTextureParams* params);
RT_API void RT_UploadTextureData(const RT_ResourceHandle texture_handle, const RT_UploadTextureParams* params);
// Updates the material on the GPU at the given index, so long as it is less than RT_MAX_MATERIALS.
// Returns the material_index you passed in, or UINT16_MAX if it was out of bounds.
RT_API uint16_t RT_UpdateMaterial(uint16_t material_index, const RT_Material *material);
// Reserves count consecutive material slots in the extra range (GLTF, ASE models); returns the first, or UINT16_MAX when full.
RT_API uint16_t RT_AllocExtraMaterials(uint16_t count);
RT_API RT_ResourceHandle RT_UploadMesh(const RT_UploadMeshParams* params);
RT_API void RT_ReleaseTexture(const RT_ResourceHandle texture_handle);
RT_API void RT_ReleaseMesh(const RT_ResourceHandle mesh_handle);
RT_API bool RT_GenerateTangents(RT_Triangle *triangles, size_t triangle_count); // Will modify triangles in-place to add tangent vectors

RT_API RT_ResourceHandle RT_GetDefaultWhiteTexture(void);
RT_API RT_ResourceHandle RT_GetDefaultBlackTexture(void);
RT_API RT_ResourceHandle RT_GetBillboardMesh(void);
RT_API RT_ResourceHandle RT_GetCubeMesh(void);

RT_API int RT_CheckWindowMinimized(void);

// -------------------------------------------------------------------------------
// Raytracing functions

RT_API uint32_t RT_RaytraceSetRenderFlagsOverride(uint32_t flags);
// Instance mask for objects submitted until reset (0 = normal objects); returns the previous one.
RT_API uint32_t RT_RaytraceSetInstanceMaskOverride(uint32_t mask);
RT_API void RT_RaytraceMeshEx(RT_RenderMeshParams* render_mesh_params);
RT_API void RT_RaytraceMeshColor(RT_ResourceHandle mesh, RT_Vec4 color, const RT_Mat4* transform, const RT_Mat4* prev_transform);
RT_API void RT_RaytraceMesh(RT_ResourceHandle mesh, const RT_Mat4* transform, const RT_Mat4* prev_transform);
RT_API void RT_RaytraceMeshMasked(RT_ResourceHandle mesh, const RT_Mat4* transform, const RT_Mat4* prev_transform, uint32_t instance_mask);
RT_API void RT_RaytraceMeshOverrideMaterial(RT_ResourceHandle mesh, uint16_t material_override, const RT_Mat4* transform, const RT_Mat4* prev_transform);
// NOTE(daniel): I'd prefer it if these functions were not part of the "core" renderer, but instead the core call was just
// RT_RenderQuad or something and then that can just be used to draw a billboard. But drawing a billboard requires knowledge
// of the camera, and right now the camera isn't that well organized, so meh. Imma figure out the billboards in RenderBackend.cpp
// first.
RT_API void RT_RaytraceBillboard(uint16_t material_index, RT_Vec2 dim, RT_Vec3 pos, RT_Vec3 prev_pos);
RT_API void RT_RaytraceBillboardColored(uint16_t material_index, RT_Vec3 color, RT_Vec2 dim, RT_Vec3 pos, RT_Vec3 prev_pos);
RT_API void RT_RaytraceBillboardColoredAlpha(uint16_t material_index, RT_Vec3 color, float alpha, RT_Vec2 dim, RT_Vec3 pos, RT_Vec3 prev_pos);
RT_API void RT_RaytraceRod(uint16_t material_index, RT_Vec3 bot_p, RT_Vec3 top_p, float width);
RT_API void RT_RaytraceRender();
RT_API void RT_RaytraceSubmitLights(size_t light_count, const RT_Light *lights); 
static inline void RT_RaytraceSubmitLight(RT_Light light)
{
	RT_RaytraceSubmitLights(1, &light);
}
RT_API uint32_t RT_RaytraceGetCurrentLightCount();
// Meshes submitted this frame, and the per-frame limit. Meshes past the limit are dropped.
RT_API uint32_t RT_RaytraceGetCurrentInstanceCount(void);
RT_API uint32_t RT_RaytraceGetInstanceCapacity(void);
RT_API void RT_RaytraceSetVerticalOffset(float new_offset);
RT_API float RT_RaytraceGetVerticalOffset();
// Capture the classic reticle independently from menus; target is ship-local.
RT_API void RT_VRBeginReticle(RT_Vec3 target);
RT_API void RT_VREndReticle(void);
RT_API void RT_RaytraceSetSkyColors(RT_Vec3 sky_top, RT_Vec3 sky_bottom);

// Player shield bubbles and the first-person shield sweep, drawn over the
// ray-traced image in every view (desktop, VR eyes, cockpit monitors; the sweep
// only in the first-person view). Set once per frame before the main view is
// rendered; the values stay in effect until the next call. The layout matches
// the shader's constant buffer (post_process.hlsl), so keep both in step.
#define RT_MAX_SHIELD_BUBBLES 8
typedef struct RT_ShieldBubble
{
	RT_Vec3 center;           float radius;          // world units
	RT_Vec3 shield_color;     float visibility;      // HDR colour, 0..1
	RT_Vec3 impact_color;     float impact_strength;
	RT_Vec3 impact_direction; float impact_fade;     // unit vector from the centre
	float damage;             // 1 - shield fraction
	float invulnerable;       // 1 for the gold invulnerability layer
	float shutdown_fade;      // 0..1 discharge sweep (collapse or invulnerability end)
	float expiry_warning;     // 0..1 over the last 4 s of invulnerability
	float activation_fade;    // 0..1 charge-up sweep; 1 = fully on
	float destabilizing;      // 1 when shields are critical
	float self_bubble;        // 1 = your own ship seen from inside (VR): faint, hits and arcs only
	float charging;           // 0..1 energy-to-shield transfer in progress
} RT_ShieldBubble;

typedef struct RT_ShieldEffects
{
	uint32_t bubble_count;
	float time;               // seconds, drives the animation
	float sweep_progress;     // first-person sweep 0..1; < 0 = none
	float sweep_fade;
	float sweep_invulnerable; // 1 = gold invulnerability colours
	float sweep_activating;   // 1 = power-up (no peeling fragments)
	float sweep_elapsed;      // seconds since the sweep started
	float sweep_pad;
	RT_ShieldBubble bubbles[RT_MAX_SHIELD_BUBBLES];
} RT_ShieldEffects;

RT_API void RT_SetShieldEffects(const RT_ShieldEffects* effects);

// -------------------------------------------------------------------------------
// Rasterizer functions

// Sets the rasterization viewport for the upcoming rasterization submissions
RT_API void RT_RasterSetViewport(float x, float y, float width, float height);
// Sets the render target for the upcoming rasterization submissions. Also clears the render target
RT_API void RT_RasterSetRenderTarget(RT_ResourceHandle texture);
RT_API void RT_RasterSetRenderTargetNoClear(RT_ResourceHandle texture);
// Used to rasterize triangles to the currently set render target
RT_API void RT_RasterTriangles(RT_RasterTrianglesParams* params, uint32_t num_params);
// Used to rasterize lines to the currently set render target
RT_API void RT_RasterLines(RT_RasterLineVertex* vertices, uint32_t num_vertices);
// Used to rasterize debug lines in the actual 3D world. This will always render to the final ouput, not the currently set rasterization target
RT_API void RT_RasterLineWorld(RT_Vec3 a, RT_Vec3 b, RT_Vec4 color);
RT_API void RT_RasterLinesWorld(RT_RasterLineVertex* vertices, uint32_t num_vertices);
RT_API void RT_RasterBlitScene(const RT_Vec2* top_left, const RT_Vec2* bottom_right, bool blit_blend);
RT_API void RT_RasterBlit(RT_ResourceHandle src, const RT_Vec2* top_left, const RT_Vec2* bottom_right, bool blit_blend);
// Used to flush the rasterizer with all pending geometry that needs to be drawn
RT_API void RT_RasterRender();
RT_API void RT_RasterSetDepthTest(bool enable); // triangles flushed while on are depth-tested (pos.z: nearer = larger, 0..1)

// -------------------------------------------------------------------------------
// Dear ImGui functions

RT_API void RT_RenderImGuiTexture(RT_ResourceHandle texture_handle, float width, float height);
RT_API void RT_RenderImGui();

// -------------------------------------------------------------------------------
// Utility functions

RT_API void RT_QueueScreenshot(const char *file_name);
RT_API bool RT_GetRetraceRays();

RT_API void RT_Flush();
// Waits until the GPU is idle and frees every released texture/mesh right away (instead of a few frames later).
// Used when a texture pack is switched, so the old and new packs are never both in video memory.
RT_API void RT_FlushReleases(void);
// Before rendering another view (e.g. a cockpit camera) that reuses this frame's
// scene data. Same as RT_Flush on desktop; in VR it does not wait for the eyes.
RT_API void RT_WaitForSharedSceneData(void);

RT_API RT_Arena *RT_ArenaGetThreadArena();

// Don't forget to pop.
#pragma pack(pop)
