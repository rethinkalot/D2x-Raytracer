#pragma once

#include "ApiTypes.h"
#include "Renderer.h"

extern RT_MaterialEdge g_rt_material_edges  [RT_MAX_MATERIAL_EDGES];
extern uint16_t        g_rt_material_indices[RT_MAX_MATERIALS];

namespace RenderBackend
{
	void Init(const RT_RendererInitParams* params);
	void Exit();
	void Flush();
	void FlushReleases();
	// Waits until shared per-frame scene data may be rewritten (see RenderBackend.cpp).
	void WaitForSharedSceneData();
	// Cockpit camera view 0 or 1: own scene data, targets and history for this
	// render. Returns an RT_CAMERA_VIEW_* value; EndCameraView() must follow
	// anything but RT_CAMERA_VIEW_UNAVAILABLE.
	int BeginCameraView(int view);
	void EndCameraView();

	void BeginFrame();
	void BeginScene(const RT_SceneSettings* scene_settings);
	void EndScene();
	void EndFrame();
	void SwapBuffers();
    void BlitVRMirror();
	void OnWindowResize(uint32_t width, uint32_t height);

	RT_RendererIO *GetIO();
	int CheckWindowMinimized();

	void DoDebugMenus(const RT_DoRendererDebugMenuParams *params);

	RT_ResourceHandle UploadTexture(const RT_UploadTextureParams& texture_params);
	//void UploadTextureData(const RT_ResourceHandle texture_handle, const RT_UploadTextureParams& texture_params);
	RT_ResourceHandle UploadMesh(const RT_UploadMeshParams& mesh_params);
	void ReleaseTexture(const RT_ResourceHandle texture_handle);
	void ReleaseMesh(const RT_ResourceHandle mesh_handle);
	uint16_t UpdateMaterial(uint16_t material_index, const RT_Material *material);

	RT_ResourceHandle GetDefaultWhiteTexture();
	RT_ResourceHandle GetDefaultBlackTexture();
	RT_ResourceHandle GetBillboardMesh();
	RT_ResourceHandle GetCubeMesh();

	// -----------------------------------------------------------------------------------------------
	// Raytracing

	void RaytraceSubmitLights(size_t size, const RT_Light* lights);
	void RaytraceSetVerticalOffset(float new_offset);
	float RaytraceGetVerticalOffset();
	uint32_t RaytraceGetCurrentLightCount();
	uint32_t RaytraceGetCurrentInstanceCount();
	uint32_t RaytraceGetInstanceCapacity();
	void RaytraceMesh(const RT_RenderMeshParams& render_mesh_params);
	void RaytraceBillboardColored(uint16_t material_index, RT_Vec3 color, RT_Vec2 dim, RT_Vec3 pos, RT_Vec3 prev_pos);
	void RaytraceBillboardColoredAlpha(uint16_t material_index, RT_Vec3 color, float alpha, RT_Vec2 dim, RT_Vec3 pos, RT_Vec3 prev_pos);
	void RaytraceRod(uint16_t material_index, RT_Vec3 bot_p, RT_Vec3 top_p, float width);
	void RaytraceRender();
    void RaytraceSetSkyColors(RT_Vec3 top, RT_Vec3 bottom);
	void SetShieldEffects(const RT_ShieldEffects* effects);

	// -----------------------------------------------------------------------------------------------
	// Rasterization (UI, debug rendering)

	void RasterSetViewport(float x, float y, float width, float height);
	void RasterSetRenderTarget(RT_ResourceHandle texture, bool clear_target = true);
	void RasterTriangles(RT_RasterTrianglesParams* params, uint32_t num_params);
	void RasterLines(RT_RasterLineVertex* vertices, uint32_t num_vertices);
	void RasterLinesWorld(RT_RasterLineVertex* vertices, uint32_t num_vertices);
	void RasterRender();
	void RasterSetDepthTest(bool enable);
	void RasterRenderDebugLines();
	void RasterBlitScene(const RT_Vec2* top_left, const RT_Vec2* bottom_right, bool blit_blend);
	void RasterBlit(RT_ResourceHandle src, const RT_Vec2* top_left, const RT_Vec2* bottom_right, bool blit_blend);

	// -----------------------------------------------------------------------------------------------
	// Dear ImGui

	void RenderImGuiTexture(RT_ResourceHandle texture_handle, float width, float height);
	void RenderImGui();

	void QueueScreenshot(const char *file_name);
	bool GetRetraceRays();

}
