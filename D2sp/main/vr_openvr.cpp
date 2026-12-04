/*
 * OpenVR (SteamVR) headset layer for the OpenGL renderer.
 *
 * Ported from the D2 raytracer's OpenVRPrototype.cpp: seated tracking space,
 * recentring that keeps the horizon level (heading + position only), eye
 * poses relative to the recentred seat, SteamVR pacing via WaitGetPoses.
 * The DirectX 12 / ray tracing parts are replaced by one OpenGL framebuffer
 * per eye that is submitted as an OpenGL texture.
 *
 * Stage 2: the game draws its menus and HUD to the window as always (in a
 * level the desktop pass skips the world, so that is the HUD over a clear,
 * transparent background). Right before the buffer swap that picture is
 * copied into the panel image (double-buffered), which is drawn into both
 * eyes as a panel in front of the recentred seat (1.4 m wide at 1.6 m, like
 * the raytracer's SteamVR overlay) before the eyes are submitted. The desktop window
 * mirrors the left eye with the menus/HUD on top. D2_VR_STEAM_PANEL=1 uses a
 * SteamVR overlay for the panel instead (it did not show with OpenGL here).
 *
 * MinGW note: openvr_api.dll is built with MSVC. Calling its C++ interfaces
 * from g++ works for everything used here except methods that return a
 * struct by value (MSVC passes `this` before the hidden return pointer, g++
 * the other way round). The only such call, GetEyeToHeadTransform, goes
 * through the vtable with an explicit MSVC-style signature.
 */

#include <GL/glew.h>
#include <openvr.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <chrono>
#include "vr.h"
#ifdef _WIN32
#include <windows.h>    // wglGetCurrentContext
#endif
#include "ogl_gx.h"     // the fixed-function calls below run on the core-profile layer
#ifdef VR_SELFTEST
void *vr_selftest_current_context();   // headless test harness only
#endif

namespace {

struct Pose { float m[3][4]; };

vr::IVRSystem *systemVR = nullptr;
bool active = false;
bool paced = false;
bool haveOrigin = false;
bool recenterRequested = false;
bool frameStarted = false;
Pose origin, head, eyeToHead[2];
float tangents[2][4];
uint32_t eyeWidth = 0, eyeHeight = 0;
float unitsPerMetre = 1.0f;     // same default as the raytracer (D2_VR_UNITS_PER_METRE)
GLuint fbo[2] = {0, 0}, colorTex[2] = {0, 0}, depthRb[2] = {0, 0};
GLsizei targetWidth = 0, targetHeight = 0;
GLint savedFbo = 0;
GLint savedViewport[4] = {0, 0, 0, 0};
bool rendered[2] = {false, false};
void (*logger)(const char *) = nullptr;

// Menus/HUD panel.
vr::VROverlayHandle_t uiOverlay = vr::k_ulOverlayHandleInvalid;
float hudDistance = 1.6f;       // D2_VR_HUD_DISTANCE (0.5..3.0 m)
bool hudFlip = false;           // D2_VR_HUD_FLIP=1 if the panel shows upside down
bool steamPanel = false;        // D2_VR_STEAM_PANEL=1: SteamVR overlay instead of drawing the panel into the eyes
float flash[3] = {0, 0, 0};     // screen flash for this frame (damage, flash missiles...), added over both eyes
// A full-white flash inches from the eyes is painful, so the headset gets a
// dimmed one: scaled by D2_VR_FLASH (0-1, default 0.3) and never above 0.25
// added brightness per colour, however strong the flash is on the monitor.
float flashScale = 0.3f;
const float kFlashCap = 0.25f;
bool passiveUI = false;         // D2_VR_PASSIVE_UI=1 (test): leave the window and its 2D drawing completely alone
GLuint uiFbo[2] = {0, 0}, uiTex[2] = {0, 0}, uiDepth[2] = {0, 0};
GLsizei uiWidth = 0, uiHeight = 0;
int uiIndex = 0;
bool uiBound = false;
float reticleScale = 1.5f;      // D2_VR_RETICLE_SCALE, the raytracer's default
bool havePose = false;          // a valid headset pose has been seen
void *glContext = nullptr;      // the OpenGL context our framebuffers belong to
bool panelAdditive = false;     // the window has no alpha channel: black counts as see-through
// A menu is open over a level (pause, options...): the world behind is dimmed
// and the panel drawn solid where the game drew anything, so menu boxes are
// not see-through. Only pure black stays clear. See vrsys_set_menu_over_level.
bool menuOverLevel = false;
GLuint keyProg = 0;             // fragment program: keep drawn pixels solid, drop pure black
bool keyProgFailed = false;
bool alphaChecked = false;
int panelDraws = 0, panelChecks = 0, uiBegins = 0, presents = 0;
double nextPanelCheck = 0;



void Log(const char *message)
{
	if (logger) logger(message);
}

Pose Identity()
{
	Pose r = {{{1,0,0,0},{0,1,0,0},{0,0,1,0}}};
	return r;
}

Pose FromHmd(const vr::HmdMatrix34_t &value)
{
	Pose r;
	std::memcpy(r.m, value.m, sizeof(r.m));
	return r;
}

bool Finite(const Pose &p)
{
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 4; j++)
			if (!std::isfinite(p.m[i][j])) return false;
	return true;
}

Pose Multiply(const Pose &a, const Pose &b)
{
	Pose r = {};
	for (int i = 0; i < 3; ++i) {
		for (int j = 0; j < 3; ++j)
			for (int k = 0; k < 3; ++k) r.m[i][j] += a.m[i][k] * b.m[k][j];
		r.m[i][3] = a.m[i][3];
		for (int k = 0; k < 3; ++k) r.m[i][3] += a.m[i][k] * b.m[k][3];
	}
	return r;
}

Pose Inverse(const Pose &p)
{
	Pose r = {};
	for (int i = 0; i < 3; ++i) {
		for (int j = 0; j < 3; ++j) r.m[i][j] = p.m[j][i];
		for (int j = 0; j < 3; ++j) r.m[i][3] -= r.m[i][j] * p.m[j][3];
	}
	return r;
}

// OpenVR is right-handed (+Y up, looking down -Z); Descent is left-handed
// (+Z forward). Flipping Z on both sides turns the head's -Z into +Z.
Pose ToLeftHanded(const Pose &p)
{
	Pose r = p;
	const float sign[3] = {1, 1, -1};
	for (int i = 0; i < 3; ++i) {
		for (int j = 0; j < 3; ++j) r.m[i][j] = sign[i] * p.m[i][j] * sign[j];
		r.m[i][3] = sign[i] * p.m[i][3];
	}
	return r;
}

// Seated recentring keeps the head's position and heading only, so looking
// down at the keyboard while recentring does not tilt the horizon.
Pose YawOnly(const Pose &p)
{
	float fx = -p.m[0][2], fz = -p.m[2][2];
	float len = std::sqrt(fx * fx + fz * fz);
	if (len < 1e-3f) {
		const float sign = -p.m[1][2] > 0 ? -1.0f : 1.0f;
		fx = sign * p.m[0][1]; fz = sign * p.m[2][1]; len = std::sqrt(fx * fx + fz * fz);
	}
	Pose r = Identity();
	if (len >= 1e-3f && std::isfinite(len)) {
		const float s = -fx / len, c = -fz / len;
		r.m[0][0] = c; r.m[0][2] = s;
		r.m[2][0] = -s; r.m[2][2] = c;
	}
	for (int i = 0; i < 3; ++i) r.m[i][3] = p.m[i][3];
	return r;
}

// See the MinGW note at the top. IVRSystem vtable slot 4 (IVRSystem_023).
Pose EyeToHead(int eye)
{
	vr::HmdMatrix34_t m;
#if defined(_MSC_VER)
	m = systemVR->GetEyeToHeadTransform(static_cast<vr::EVREye>(eye));
#else
	typedef vr::HmdMatrix34_t *(*EyeToHeadFn)(void *self, vr::HmdMatrix34_t *ret, int eye);
	void **vtable = *reinterpret_cast<void ***>(systemVR);
	reinterpret_cast<EyeToHeadFn>(vtable[4])(systemVR, &m, eye);
#endif
	Pose p = FromHmd(m);
	// Sanity check: an eye is a few centimetres from the head centre.
	if (!Finite(p) || std::fabs(p.m[0][3]) > 0.2f || std::fabs(p.m[1][3]) > 0.2f || std::fabs(p.m[2][3]) > 0.2f) {
		vr::ETrackedPropertyError error = vr::TrackedProp_Success;
		float ipd = systemVR->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_UserIpdMeters_Float, &error);
		if (error != vr::TrackedProp_Success || !std::isfinite(ipd) || ipd < 0.04f || ipd > 0.09f)
			ipd = 0.064f;
		p = Identity();
		p.m[0][3] = eye == 0 ? -ipd * 0.5f : ipd * 0.5f;
		Log("Eye transform from SteamVR looked wrong; using the IPD instead.");
	}
	return p;
}

void ReadEyes()
{
	for (int eye = 0; eye < 2; ++eye) {
		eyeToHead[eye] = EyeToHead(eye);
		systemVR->GetProjectionRaw(static_cast<vr::EVREye>(eye), &tangents[eye][0], &tangents[eye][1], &tangents[eye][2], &tangents[eye][3]);
	}
	char text[200];
	std::snprintf(text, sizeof(text), "Eye FOV tangents L(%.2f %.2f %.2f %.2f) R(%.2f %.2f %.2f %.2f); eye offset %.4f m.",
		tangents[0][0], tangents[0][1], tangents[0][2], tangents[0][3],
		tangents[1][0], tangents[1][1], tangents[1][2], tangents[1][3], eyeToHead[1].m[0][3] - eyeToHead[0].m[0][3]);
	Log(text);
}

void *CurrentContext()
{
#ifdef _WIN32
	return reinterpret_cast<void *>(wglGetCurrentContext());
#elif defined(VR_SELFTEST)
	return ::vr_selftest_current_context();
#else
	return nullptr;
#endif
}

// The game recreates its OpenGL context when the video mode changes (the
// title screens do this at startup), and our framebuffer/texture names do
// not exist in the new one. Forget them there (they died with the old
// context) and build new ones on next use.
void CheckContext()
{
	void *current = CurrentContext();
	if (glContext && current != glContext) {
		for (int i = 0; i < 2; ++i) {
			fbo[i] = colorTex[i] = depthRb[i] = 0;
			uiFbo[i] = uiTex[i] = uiDepth[i] = 0;
		}
		targetWidth = targetHeight = 0;
		uiWidth = uiHeight = 0;
		uiBound = false;
		keyProg = 0;
		keyProgFailed = false;
		Log("OpenGL context was recreated (video mode change); rebuilding the VR render targets.");
	}
	glContext = current;
}


// ---- OpenGL state guard around SteamVR calls --------------------------------
// OpenVR's OpenGL path (WaitGetPoses/Submit/SetOverlayTexture) can change GL
// state behind the game's back. The 3D renderer resets most state every
// frame, but the menus and HUD rely on what was left set, so everything is
// saved before each SteamVR call and put back afterwards.
struct GLSnapshot {
	GLint program, activeTex, clientActiveTex, tex2d[4], texOn[4];
	GLint drawFb, readFb, rbo, arrayBuf, elementBuf, vao, packBuf, unpackBuf;
	GLint matrixMode, drawBuffer, readBuffer, viewport[4], scissorBox[4];
	GLboolean colorMask[4], depthMask;
	GLint blendSrc, blendDst, depthFunc;
	GLboolean depthTest, blend, cull, scissor, alphaTest, stencilTest, srgb, multisample;
	GLfloat projection[16], modelview[16], texture0[16];
	GLboolean vertexArray, colorArray, texCoordArray[4];
};

void Snapshot(GLSnapshot &g)
{
	std::memset(&g, 0, sizeof(g));
	glGetIntegerv(GL_CURRENT_PROGRAM, &g.program);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &g.activeTex);
	glGetIntegerv(GL_CLIENT_ACTIVE_TEXTURE, &g.clientActiveTex);
	if (glBindVertexArray) glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &g.vao);
	for (int i = 0; i < 4; ++i) {
		glActiveTexture(GL_TEXTURE0 + i);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &g.tex2d[i]);
		g.texOn[i] = glIsEnabled(GL_TEXTURE_2D);
	}
	glActiveTexture(GL_TEXTURE0);
	glGetFloatv(GL_TEXTURE_MATRIX, g.texture0);
	glActiveTexture(g.activeTex);
	// Client arrays as seen with no vertex array object bound (the game's).
	if (glBindVertexArray && g.vao) glBindVertexArray(0);
	g.vertexArray = glIsEnabled(GL_VERTEX_ARRAY);
	g.colorArray = glIsEnabled(GL_COLOR_ARRAY);
	for (int i = 0; i < 4; ++i) { glClientActiveTexture(GL_TEXTURE0 + i); g.texCoordArray[i] = glIsEnabled(GL_TEXTURE_COORD_ARRAY); }
	glClientActiveTexture(g.clientActiveTex);
	if (glBindVertexArray && g.vao) glBindVertexArray(g.vao);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &g.drawFb);
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &g.readFb);
	glGetIntegerv(GL_RENDERBUFFER_BINDING, &g.rbo);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &g.arrayBuf);
	glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &g.elementBuf);
	glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &g.packBuf);
	glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &g.unpackBuf);
	glGetIntegerv(GL_MATRIX_MODE, &g.matrixMode);
	glGetIntegerv(GL_DRAW_BUFFER, &g.drawBuffer);
	glGetIntegerv(GL_READ_BUFFER, &g.readBuffer);
	glGetIntegerv(GL_VIEWPORT, g.viewport);
	glGetIntegerv(GL_SCISSOR_BOX, g.scissorBox);
	glGetBooleanv(GL_COLOR_WRITEMASK, g.colorMask);
	glGetBooleanv(GL_DEPTH_WRITEMASK, &g.depthMask);
	glGetIntegerv(GL_BLEND_SRC, &g.blendSrc);
	glGetIntegerv(GL_BLEND_DST, &g.blendDst);
	glGetIntegerv(GL_DEPTH_FUNC, &g.depthFunc);
	g.depthTest = glIsEnabled(GL_DEPTH_TEST);
	g.blend = glIsEnabled(GL_BLEND);
	g.cull = glIsEnabled(GL_CULL_FACE);
	g.scissor = glIsEnabled(GL_SCISSOR_TEST);
	g.alphaTest = glIsEnabled(GL_ALPHA_TEST);
	g.stencilTest = glIsEnabled(GL_STENCIL_TEST);
	g.srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
	g.multisample = glIsEnabled(GL_MULTISAMPLE);
	glGetFloatv(GL_PROJECTION_MATRIX, g.projection);
	glGetFloatv(GL_MODELVIEW_MATRIX, g.modelview);
}

void SetEnabled(GLenum cap, GLboolean on) { if (on) glEnable(cap); else glDisable(cap); }

void SetClient(GLenum array, GLboolean on) { if (on) glEnableClientState(array); else glDisableClientState(array); }

void Restore(const GLSnapshot &g)
{
	if (glBindVertexArray) glBindVertexArray(0);
	SetClient(GL_VERTEX_ARRAY, g.vertexArray);
	SetClient(GL_COLOR_ARRAY, g.colorArray);
	for (int i = 0; i < 4; ++i) { glClientActiveTexture(GL_TEXTURE0 + i); SetClient(GL_TEXTURE_COORD_ARRAY, g.texCoordArray[i]); }
	glClientActiveTexture(g.clientActiveTex);
	if (glBindVertexArray) glBindVertexArray(g.vao);
	glBindBuffer(GL_ARRAY_BUFFER, g.arrayBuf);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.elementBuf);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, g.packBuf);
	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, g.unpackBuf);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g.drawFb);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, g.readFb);
	glBindRenderbuffer(GL_RENDERBUFFER, g.rbo);
	glDrawBuffer(g.drawBuffer);
	glReadBuffer(g.readBuffer);
	glUseProgram(g.program);
	for (int i = 0; i < 4; ++i) {
		glActiveTexture(GL_TEXTURE0 + i);
		glBindTexture(GL_TEXTURE_2D, g.tex2d[i]);
		SetEnabled(GL_TEXTURE_2D, static_cast<GLboolean>(g.texOn[i]));
	}
	glActiveTexture(GL_TEXTURE0);
	glMatrixMode(GL_TEXTURE); glLoadMatrixf(g.texture0);
	glActiveTexture(g.activeTex);
	glClientActiveTexture(g.clientActiveTex);
	glViewport(g.viewport[0], g.viewport[1], g.viewport[2], g.viewport[3]);
	glScissor(g.scissorBox[0], g.scissorBox[1], g.scissorBox[2], g.scissorBox[3]);
	glColorMask(g.colorMask[0], g.colorMask[1], g.colorMask[2], g.colorMask[3]);
	glDepthMask(g.depthMask);
	glBlendFunc(g.blendSrc, g.blendDst);
	glDepthFunc(g.depthFunc);
	SetEnabled(GL_DEPTH_TEST, g.depthTest);
	SetEnabled(GL_BLEND, g.blend);
	SetEnabled(GL_CULL_FACE, g.cull);
	SetEnabled(GL_SCISSOR_TEST, g.scissor);
	SetEnabled(GL_ALPHA_TEST, g.alphaTest);
	SetEnabled(GL_STENCIL_TEST, g.stencilTest);
	SetEnabled(GL_FRAMEBUFFER_SRGB, g.srgb);
	SetEnabled(GL_MULTISAMPLE, g.multisample);
	glMatrixMode(GL_PROJECTION); glLoadMatrixf(g.projection);
	glMatrixMode(GL_MODELVIEW); glLoadMatrixf(g.modelview);
	glMatrixMode(g.matrixMode);
}

// Log, once per call site, which of these SteamVR changed.
void ReportChanges(const char *call, const GLSnapshot &a, const GLSnapshot &b, bool &reported)
{
	if (reported) return;
	reported = true;
	char text[600];
	int n = std::snprintf(text, sizeof(text), "SteamVR %s changed GL state:", call);
	const int before = n;
	auto add = [&](const char *name, long x, long y) {
		if (x != y && n < static_cast<int>(sizeof(text)) - 40)
			n += std::snprintf(text + n, sizeof(text) - n, " %s %ld->%ld", name, x, y);
	};
	add("program", a.program, b.program);
	add("activeTexture", a.activeTex, b.activeTex);
	for (int i = 0; i < 4; ++i) { add("tex2d", a.tex2d[i], b.tex2d[i]); add("texEnable", a.texOn[i], b.texOn[i]); }
	add("drawFb", a.drawFb, b.drawFb); add("readFb", a.readFb, b.readFb);
	add("arrayBuffer", a.arrayBuf, b.arrayBuf); add("elementBuffer", a.elementBuf, b.elementBuf); add("vao", a.vao, b.vao);
	add("packBuffer", a.packBuf, b.packBuf); add("unpackBuffer", a.unpackBuf, b.unpackBuf);
	add("matrixMode", a.matrixMode, b.matrixMode); add("drawBuffer", a.drawBuffer, b.drawBuffer); add("readBuffer", a.readBuffer, b.readBuffer);
	for (int i = 0; i < 4; ++i) add("viewport", a.viewport[i], b.viewport[i]);
	for (int i = 0; i < 4; ++i) add("colorMask", a.colorMask[i], b.colorMask[i]);
	add("depthMask", a.depthMask, b.depthMask); add("blendSrc", a.blendSrc, b.blendSrc); add("blendDst", a.blendDst, b.blendDst);
	add("depthTest", a.depthTest, b.depthTest); add("blend", a.blend, b.blend); add("cull", a.cull, b.cull); add("scissor", a.scissor, b.scissor);
	add("alphaTest", a.alphaTest, b.alphaTest); add("srgb", a.srgb, b.srgb);
	add("vertexArray", a.vertexArray, b.vertexArray); add("colorArray", a.colorArray, b.colorArray);
	for (int i = 0; i < 4; ++i) add("texCoordArray", a.texCoordArray[i], b.texCoordArray[i]);
	bool matrixChanged = std::memcmp(a.projection, b.projection, sizeof(a.projection)) || std::memcmp(a.modelview, b.modelview, sizeof(a.modelview));
	if (matrixChanged) n += std::snprintf(text + n, sizeof(text) - n, " matrices");
	if (n == before) std::snprintf(text + n, sizeof(text) - n, " nothing.");
	Log(text);
}

void DeleteTargets()
{
	for (int eye = 0; eye < 2; ++eye) {
		if (fbo[eye]) glDeleteFramebuffers(1, &fbo[eye]);
		if (colorTex[eye]) glDeleteTextures(1, &colorTex[eye]);
		if (depthRb[eye]) glDeleteRenderbuffers(1, &depthRb[eye]);
		fbo[eye] = colorTex[eye] = depthRb[eye] = 0;
	}
	targetWidth = targetHeight = 0;
}

bool EnsureTargets()
{
	GLint maxSize = 0;
	GLsizei w = static_cast<GLsizei>(eyeWidth), h = static_cast<GLsizei>(eyeHeight);
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxSize);
	if (maxSize > 0) {
		if (w > maxSize) { h = static_cast<GLsizei>(static_cast<long long>(h) * maxSize / w); w = maxSize; }
		if (h > maxSize) { w = static_cast<GLsizei>(static_cast<long long>(w) * maxSize / h); h = maxSize; }
	}
	if (fbo[0] && targetWidth == w && targetHeight == h) return true;
	DeleteTargets();

	// Keep the game's texture binding cache valid.
	GLint savedTex = 0, savedRb = 0, savedFb = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &savedTex);
	glGetIntegerv(GL_RENDERBUFFER_BINDING, &savedRb);
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &savedFb);

	bool ok = true;
	for (int eye = 0; eye < 2 && ok; ++eye) {
		glGenTextures(1, &colorTex[eye]);
		glBindTexture(GL_TEXTURE_2D, colorTex[eye]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

		glGenRenderbuffers(1, &depthRb[eye]);
		glBindRenderbuffer(GL_RENDERBUFFER, depthRb[eye]);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);

		glGenFramebuffers(1, &fbo[eye]);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo[eye]);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex[eye], 0);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depthRb[eye]);
		ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	}

	glBindFramebuffer(GL_FRAMEBUFFER, savedFb);
	glBindRenderbuffer(GL_RENDERBUFFER, savedRb);
	glBindTexture(GL_TEXTURE_2D, savedTex);

	if (!ok) {
		Log("Could not create the eye render targets (framebuffer incomplete).");
		DeleteTargets();
		return false;
	}
	targetWidth = w; targetHeight = h;
	char text[120];
	std::snprintf(text, sizeof(text), "Eye render targets %dx%d (SteamVR recommends %ux%u).", w, h, eyeWidth, eyeHeight);
	Log(text);
	return true;
}

void DeleteUI()
{
	for (int i = 0; i < 2; ++i) {
		if (uiFbo[i]) glDeleteFramebuffers(1, &uiFbo[i]);
		if (uiTex[i]) glDeleteTextures(1, &uiTex[i]);
		if (uiDepth[i]) glDeleteRenderbuffers(1, &uiDepth[i]);
		uiFbo[i] = uiTex[i] = uiDepth[i] = 0;
	}
	uiWidth = uiHeight = 0;
	uiBound = false;
}

bool EnsureUI(int w, int h)
{
	if (w <= 0 || h <= 0) return false;
	if (uiFbo[0] && uiWidth == w && uiHeight == h) return true;
	DeleteUI();
	GLint savedTex = 0, savedRb = 0, savedFb = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &savedTex);
	glGetIntegerv(GL_RENDERBUFFER_BINDING, &savedRb);
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &savedFb);
	bool ok = true;
	for (int i = 0; i < 2 && ok; ++i) {
		glGenTextures(1, &uiTex[i]);
		glBindTexture(GL_TEXTURE_2D, uiTex[i]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		// Depth too: the missile/rear camera windows draw 3D into the HUD.
		glGenRenderbuffers(1, &uiDepth[i]);
		glBindRenderbuffer(GL_RENDERBUFFER, uiDepth[i]);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
		glGenFramebuffers(1, &uiFbo[i]);
		glBindFramebuffer(GL_FRAMEBUFFER, uiFbo[i]);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, uiTex[i], 0);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, uiDepth[i]);
		ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, savedFb);
	glBindRenderbuffer(GL_RENDERBUFFER, savedRb);
	glBindTexture(GL_TEXTURE_2D, savedTex);
	if (!ok) {
		Log("Could not create the menu/HUD panel targets; menus stay on the desktop only.");
		DeleteUI();
		return false;
	}
	uiWidth = w; uiHeight = h;
	return true;
}

void UpdatePanel()
{
	if (uiOverlay == vr::k_ulOverlayHandleInvalid || !uiTex[uiIndex] || !haveOrigin) return;
	Pose local = Identity();
	local.m[2][3] = -hudDistance;
	const Pose panel = Multiply(origin, local);
	vr::HmdMatrix34_t placement;
	std::memcpy(placement.m, panel.m, sizeof(placement.m));
	vr::VROverlay()->SetOverlayTransformAbsolute(uiOverlay, vr::TrackingUniverseSeated, &placement);
	vr::Texture_t texture = {reinterpret_cast<void *>(static_cast<uintptr_t>(uiTex[uiIndex])), vr::TextureType_OpenGL, vr::ColorSpace_Gamma};
	GLSnapshot before, after;
	Snapshot(before);
	const vr::EVROverlayError error = vr::VROverlay()->SetOverlayTexture(uiOverlay, &texture);
	Snapshot(after);
	static bool overlayReported;
	ReportChanges("SetOverlayTexture", before, after, overlayReported);
	Restore(before);
	if (error == vr::VROverlayError_None)
		vr::VROverlay()->ShowOverlay(uiOverlay);
	else {
		static bool logged;
		if (!logged) {
			char text[80];
			std::snprintf(text, sizeof(text), "SteamVR menu/HUD panel submission failed: %d", static_cast<int>(error));
			Log(text);
			logged = true;
		}
	}
}

void Quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1)
{
	glBegin(GL_QUADS);
	glTexCoord2f(u0, v0); glVertex2f(x0, y0);
	glTexCoord2f(u1, v0); glVertex2f(x1, y0);
	glTexCoord2f(u1, v1); glVertex2f(x1, y1);
	glTexCoord2f(u0, v1); glVertex2f(x0, y1);
	glEnd();
}

// Desktop window: the left eye (cropped to fill, like the raytracer's
// default mirror) with the menus/HUD on top.

// Solid panel for menus over a level: every pixel the game drew is opaque,
// pure black (where nothing was drawn) is discarded.
bool UseKeyProgram()
{
	if (!keyProg && !keyProgFailed) {
		static const char *vertexSource =
			GX_GLSL_VERSION
			"layout(location = 0) in vec4 gx_Vertex;\n"
			"layout(location = 2) in vec4 gx_MultiTexCoord0;\n"
			"uniform mat4 gx_MVP, gx_TexMatrix;\n"
			"out vec2 v_tex;\n"
			"void main() {\n"
			"  gl_Position = gx_MVP * gx_Vertex;\n"
			"  v_tex = (gx_TexMatrix * gx_MultiTexCoord0).xy;\n"
			"}\n";
		static const char *source =
			GX_GLSL_VERSION
			"uniform sampler2D tex;\n"
			"in vec2 v_tex;\n"
			"out vec4 gx_FragColor;\n"
			"void main() {\n"
			"  vec4 c = texture(tex, v_tex);\n"
			"  if (max(c.r, max(c.g, c.b)) < 0.004) discard;\n"
			"  gx_FragColor = vec4(c.rgb, 1.0);\n"
			"}\n";
		GLuint vertexShader = glCreateShader(GL_VERTEX_SHADER);
		glShaderSource(vertexShader, 1, &vertexSource, nullptr);
		glCompileShader(vertexShader);
		GLint ok = 0;
		glGetShaderiv(vertexShader, GL_COMPILE_STATUS, &ok);
		GLuint shader = glCreateShader(GL_FRAGMENT_SHADER);
		if (ok) {
			glShaderSource(shader, 1, &source, nullptr);
			glCompileShader(shader);
			glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
		}
		GLuint program = 0;
		if (ok) {
			program = glCreateProgram();
			glAttachShader(program, vertexShader);
			glAttachShader(program, shader);
			glLinkProgram(program);
			glGetProgramiv(program, GL_LINK_STATUS, &ok);
		}
		glDeleteShader(vertexShader);
		glDeleteShader(shader);
		if (!ok) {
			if (program) glDeleteProgram(program);
			keyProgFailed = true;
			Log("Could not build the solid menu panel program; menus over a level stay see-through.");
			return false;
		}
		keyProg = program;
		glUseProgram(keyProg);
		glUniform1i(glGetUniformLocation(keyProg, "tex"), 0);
	}
	if (!keyProg) return false;
	glUseProgram(keyProg);
	return true;
}

// Darken what is already in the bound target (the world behind a menu).
void DimBehindMenu()
{
	glDisable(GL_TEXTURE_2D);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(0, 0, 0, 0.6f);
	// Callers set every matrix they need afterwards, so no push/pop here.
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 1, 0, 1, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glBegin(GL_QUADS);
	glVertex2f(0, 0); glVertex2f(1, 0); glVertex2f(1, 1); glVertex2f(0, 1);
	glEnd();
	glColor4f(1, 1, 1, 1);
	glEnable(GL_TEXTURE_2D);
}

// Panel blending for this frame; returns true when the solid program is bound.
bool SetPanelBlend()
{
	if (menuOverLevel && UseKeyProgram()) {
		glDisable(GL_BLEND);
		return true;
	}
	glEnable(GL_BLEND);
	if (panelAdditive) glBlendFunc(GL_ONE, GL_ONE);
	else glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // the panel is premultiplied
	return false;
}

void DrawMirror(int w, int h, bool eyeValid)
{
	// Matrices are saved by value, not pushed: the game's own matrix
	// pushes can leave the shallow projection stack with no room.
	GLSnapshot saved;
	Snapshot(saved);
	glPushAttrib(GL_ALL_ATTRIB_BITS);
	glActiveTexture(GL_TEXTURE0);
	glUseProgram(0);
	if (glBindVertexArray) glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 1, 0, 1, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glMatrixMode(GL_TEXTURE); glLoadIdentity();

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glDisable(GL_SCISSOR_TEST);
	glViewport(0, 0, w, h);
	glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_ALPHA_TEST);
	glDisable(GL_LIGHTING); glDisable(GL_FOG);
	for (int unit = 3; unit >= 0; --unit) { glActiveTexture(GL_TEXTURE0 + unit); glDisable(GL_TEXTURE_2D); }
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glColor4f(1, 1, 1, 1);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	if (eyeValid && colorTex[0] && targetWidth > 0 && targetHeight > 0) {
		const float eyeAspect = static_cast<float>(targetWidth) / targetHeight;
		const float windowAspect = static_cast<float>(w) / h;
		float u0 = 0, u1 = 1, v0 = 0, v1 = 1;
		if (windowAspect > eyeAspect) { const float span = eyeAspect / windowAspect; v0 = 0.5f - span * 0.5f; v1 = 0.5f + span * 0.5f; }
		else { const float span = windowAspect / eyeAspect; u0 = 0.5f - span * 0.5f; u1 = 0.5f + span * 0.5f; }
		glDisable(GL_BLEND);
		glBindTexture(GL_TEXTURE_2D, colorTex[0]);
		Quad(0, 0, 1, 1, u0, v0, u1, v1);
	}
	if (uiTex[uiIndex]) {
		if (menuOverLevel && eyeValid) DimBehindMenu();
		const bool keyed = SetPanelBlend();
		glBindTexture(GL_TEXTURE_2D, uiTex[uiIndex]);
		Quad(0, 0, 1, 1, 0, 0, 1, 1);
		if (keyed) glUseProgram(0);
	}

	// Pop the draw-buffer state onto the framebuffer it was saved from.
	glBindFramebuffer(GL_FRAMEBUFFER, saved.drawFb);
	glPopAttrib();
	Restore(saved);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);   // the window, for the swap
}

// Copy the game's picture (menus/HUD) from the window's back buffer into
// the panel image.
bool CaptureUI(int w, int h)
{
	if (!EnsureUI(w, h)) return false;
	uiIndex ^= 1;   // SteamVR/the last frame may still be reading the other one
	GLint savedFb = 0, savedRead = 0, doubleBuffered = 1, alphaBits = 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &savedFb);
	const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
	glDisable(GL_SCISSOR_TEST);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glGetIntegerv(GL_READ_BUFFER, &savedRead);
	glGetIntegerv(GL_DOUBLEBUFFER, &doubleBuffered);
	if (!alphaChecked) {
		glGetIntegerv(GL_ALPHA_BITS, &alphaBits);
		panelAdditive = alphaBits <= 0;
		alphaChecked = true;
		char text[160];
		std::snprintf(text, sizeof(text), "Window has %d alpha bits; the in-level HUD panel is %s.", alphaBits,
			panelAdditive ? "additive (black is see-through)" : "alpha blended");
		Log(text);
	}
	glReadBuffer(doubleBuffered ? GL_BACK : GL_FRONT);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, uiFbo[uiIndex]);
	glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glReadBuffer(savedRead);
	glBindFramebuffer(GL_FRAMEBUFFER, savedFb);
	if (scissor) glEnable(GL_SCISSOR_TEST);
	return true;
}

double Seconds()
{
	using namespace std::chrono;
	return duration<double>(steady_clock::now().time_since_epoch()).count();
}


// Diagnostics: read the window's back buffer straight (no copy) before VR
// touches it, and record the state the game's 2D drawing ran with.
int probes = 0;
double nextProbe = 0;
void ProbeWindow(int w, int h)
{
	if (probes >= 4 || Seconds() < nextProbe) return;
	nextProbe = Seconds() + 3.0;
	++probes;
	GLint savedFb = 0, savedRead = 0, packAlign = 4, packRow = 0, winW = 0, winH = 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &savedFb);
	const GLenum errBefore = glGetError();
	glGetIntegerv(GL_PACK_ALIGNMENT, &packAlign);
	glGetIntegerv(GL_PACK_ROW_LENGTH, &packRow);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glGetIntegerv(GL_READ_BUFFER, &savedRead);
	glReadBuffer(GL_BACK);
	static unsigned char row[8192 * 4];
	const int rw = w < 8192 ? w : 8192;
	long lit = 0, samples = 0;
	unsigned maxv = 0;
	for (int y = 0; y < h; y += h / 24 + 1) {
		glReadPixels(0, y, rw, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
		for (int x = 0; x < rw; x += 8) {
			const unsigned char *p = row + x * 4;
			++samples;
			if (p[0] > 8 || p[1] > 8 || p[2] > 8) ++lit;
			for (int c = 0; c < 3; ++c) if (p[c] > maxv) maxv = p[c];
		}
	}
	const GLenum errRead = glGetError();
	glReadBuffer(savedRead);
	glBindFramebuffer(GL_FRAMEBUFFER, savedFb);
	glPixelStorei(GL_PACK_ALIGNMENT, packAlign);
	glPixelStorei(GL_PACK_ROW_LENGTH, packRow);

	GLboolean mask[4] = {1, 1, 1, 1};
	GLint vp[4] = {0, 0, 0, 0}, blendSrc = 0, blendDst = 0, alphaFunc = 0, depthFunc = 0, program = 0, activeTex = 0, drawBuf = 0, vao = 0, arrayBuf = 0, tex = 0;
	GLfloat alphaRef = 0, proj[16], model[16], color[4];
	glGetBooleanv(GL_COLOR_WRITEMASK, mask);
	glGetIntegerv(GL_VIEWPORT, vp);
	glGetIntegerv(GL_BLEND_SRC, &blendSrc);
	glGetIntegerv(GL_BLEND_DST, &blendDst);
	glGetIntegerv(GL_ALPHA_TEST_FUNC, &alphaFunc);
	glGetFloatv(GL_ALPHA_TEST_REF, &alphaRef);
	glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
	glGetIntegerv(GL_CURRENT_PROGRAM, &program);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
	glGetIntegerv(GL_DRAW_BUFFER, &drawBuf);
	if (glBindVertexArray) glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &arrayBuf);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
	glGetFloatv(GL_PROJECTION_MATRIX, proj);
	glGetFloatv(GL_MODELVIEW_MATRIX, model);
	glGetFloatv(GL_CURRENT_COLOR, color);
	GLint depthBits = 0, stencilBits = 0, samplesMS = 0;
	glGetIntegerv(GL_DEPTH_BITS, &depthBits);
	glGetIntegerv(GL_STENCIL_BITS, &stencilBits);
	glGetIntegerv(GL_SAMPLES, &samplesMS);
	(void)winW; (void)winH;
	char text[900];
	std::snprintf(text, sizeof(text),
		"Window probe %d (%dx%d, before VR touches it): %ld%% lit, brightest %u; read error 0x%x (earlier 0x%x). "
		"2D state: framebuffer %d, draw buffer 0x%x, viewport %d,%d %dx%d, colour mask %d%d%d%d, blend %d (0x%x,0x%x), alpha test %d (0x%x %.2f), "
		"depth test %d (0x%x, %d bits), stencil test %d, scissor %d, cull %d, texture2D %d (unit 0x%x, tex %d), program %d, vao %d, array buffer %d, sRGB %d, samples %d, "
		"projection diag %.3f %.3f %.3f offs %.3f %.3f, modelview diag %.3f %.3f %.3f offs %.3f %.3f, colour %.2f %.2f %.2f %.2f.",
		probes, w, h, samples ? lit * 100 / samples : 0, maxv, static_cast<unsigned>(errRead), static_cast<unsigned>(errBefore),
		savedFb, drawBuf, vp[0], vp[1], vp[2], vp[3], mask[0], mask[1], mask[2], mask[3],
		glIsEnabled(GL_BLEND), blendSrc, blendDst, glIsEnabled(GL_ALPHA_TEST), alphaFunc, alphaRef,
		glIsEnabled(GL_DEPTH_TEST), depthFunc, depthBits, glIsEnabled(GL_STENCIL_TEST), glIsEnabled(GL_SCISSOR_TEST), glIsEnabled(GL_CULL_FACE),
		glIsEnabled(GL_TEXTURE_2D), activeTex, tex, program, vao, arrayBuf, glIsEnabled(GL_FRAMEBUFFER_SRGB), samplesMS,
		proj[0], proj[5], proj[10], proj[12], proj[13], model[0], model[5], model[10], model[12], model[13],
		color[0], color[1], color[2], color[3]);
	(void)stencilBits;
	Log(text);
}

// Diagnostics for the first few seconds: how much of the menus/HUD image
// actually has something drawn in it, and whether the panel reached the eyes.
void CheckPanel()
{
	if (panelChecks >= 6 || !uiFbo[uiIndex] || Seconds() < nextPanelCheck) return;
	nextPanelCheck = Seconds() + 2.0;
	++panelChecks;
	static unsigned char row[8192 * 4];
	const int w = uiWidth < 8192 ? uiWidth : 8192;
	long lit = 0, opaque = 0, samples = 0, winLit = 0, winSamples = 0;
	GLint savedFb = 0, readBuf = 0, drawBuf = 0, viewport[4] = {0, 0, 0, 0}, scissorOn = 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &savedFb);
	glGetIntegerv(GL_DRAW_BUFFER, &drawBuf);
	glGetIntegerv(GL_VIEWPORT, viewport);
	scissorOn = glIsEnabled(GL_SCISSOR_TEST);
	const GLenum errBefore = glGetError();
	GLint packAlign = 4, packRow = 0;
	glGetIntegerv(GL_PACK_ALIGNMENT, &packAlign);
	glGetIntegerv(GL_PACK_ROW_LENGTH, &packRow);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, uiFbo[uiIndex]);
	glGetIntegerv(GL_READ_BUFFER, &readBuf);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	for (int y = 0; y < uiHeight; y += uiHeight / 24 + 1) {
		glReadPixels(0, y, w, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
		for (int x = 0; x < w; x += 8) {
			const unsigned char *p = row + x * 4;
			++samples;
			if (p[0] > 8 || p[1] > 8 || p[2] > 8) ++lit;
			if (p[3] > 8) ++opaque;
		}
	}
	// The window's back buffer too: if the menus are there, the game drew past the panel target.
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glReadBuffer(GL_BACK);
	for (int y = 0; y < uiHeight; y += uiHeight / 24 + 1) {
		glReadPixels(0, y, w, 1, GL_RGBA, GL_UNSIGNED_BYTE, row);
		for (int x = 0; x < w; x += 8) {
			const unsigned char *p = row + x * 4;
			++winSamples;
			if (p[0] > 8 || p[1] > 8 || p[2] > 8) ++winLit;
		}
	}
	glBindFramebuffer(GL_FRAMEBUFFER, savedFb);
	glPixelStorei(GL_PACK_ALIGNMENT, packAlign);
	glPixelStorei(GL_PACK_ROW_LENGTH, packRow);
	char text[400];
	std::snprintf(text, sizeof(text), "Panel check: menus/HUD image %dx%d has %ld%% lit, %ld%% opaque; window back buffer %ld%% lit; bound framebuffer %d (panel target %u), draw buffer 0x%x, read buffer 0x%x, viewport %d,%d %dx%d, scissor %d; drawn into the eyes %d times; panel starts %d, presents %d; GL error 0x%x then 0x%x.",
		uiWidth, uiHeight, samples ? lit * 100 / samples : 0, samples ? opaque * 100 / samples : 0, winSamples ? winLit * 100 / winSamples : 0,
		savedFb, uiFbo[uiIndex], drawBuf, readBuf, viewport[0], viewport[1], viewport[2], viewport[3], scissorOn,
		panelDraws, uiBegins, presents, static_cast<unsigned>(errBefore), static_cast<unsigned>(glGetError()));
	Log(text);
}

void SetOrigin(const char *why)
{
	origin = YawOnly(head);
	haveOrigin = true;
	char text[200];
	std::snprintf(text, sizeof(text), "%s Seat origin at head position (%.2f, %.2f, %.2f) m; the menu/HUD panel is %.2f m in front of it.",
		why, head.m[0][3], head.m[1][3], head.m[2][3], hudDistance);
	Log(text);
}

// Column-major 4x4 for GL from a 3x4 rigid pose.
void ToGL(const Pose &p, GLfloat out[16])
{
	for (int c = 0; c < 4; ++c)
		for (int r = 0; r < 4; ++r)
			out[c * 4 + r] = (r < 3) ? p.m[r][c] : (c == 3 ? 1.0f : 0.0f);
}

// The menus/HUD panel, drawn into both eyes on top of everything (like a
// SteamVR overlay), fixed in front of the recentred seat.
void DrawPanelIntoEyes()
{
	if (!uiTex[uiIndex] || !uiWidth || !uiHeight || !fbo[0] || !fbo[1]) return;
	const float width = 1.4f * hudDistance / 1.6f;
	const float height = width * static_cast<float>(uiHeight) / static_cast<float>(uiWidth);
	const float x0 = -width * 0.5f, x1 = width * 0.5f, y0 = -height * 0.5f, y1 = height * 0.5f, z = -hudDistance;
	const float v0 = hudFlip ? 1.0f : 0.0f, v1 = hudFlip ? 0.0f : 1.0f;

	GLSnapshot saved;
	Snapshot(saved);
	glPushAttrib(GL_ALL_ATTRIB_BITS);
	glActiveTexture(GL_TEXTURE0);
	glUseProgram(0);
	if (glBindVertexArray) glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glMatrixMode(GL_TEXTURE); glLoadIdentity();

	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_ALPHA_TEST);
	glDisable(GL_LIGHTING); glDisable(GL_FOG);
	for (int unit = 3; unit >= 0; --unit) { glActiveTexture(GL_TEXTURE0 + unit); glDisable(GL_TEXTURE_2D); }
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glColor4f(1, 1, 1, 1);
	glBindTexture(GL_TEXTURE_2D, uiTex[uiIndex]);

	if (menuOverLevel)
		for (int eye = 0; eye < 2; ++eye) {
			glBindFramebuffer(GL_FRAMEBUFFER, fbo[eye]);
			glViewport(0, 0, targetWidth, targetHeight);
			DimBehindMenu();
		}
	glBindTexture(GL_TEXTURE_2D, uiTex[uiIndex]);
	const bool keyed = SetPanelBlend();

	for (int eye = 0; eye < 2; ++eye) {
		const float n = 0.05f;
		// Seat space (OpenVR, right-handed): eye pose relative to the recentred seat.
		const Pose eyeInSeat = Multiply(Multiply(Inverse(origin), head), eyeToHead[eye]);
		GLfloat view[16];
		ToGL(Inverse(eyeInSeat), view);
		glBindFramebuffer(GL_FRAMEBUFFER, fbo[eye]);
		glViewport(0, 0, targetWidth, targetHeight);
		glMatrixMode(GL_PROJECTION);
		glLoadIdentity();
		// OpenVR raw tangents are y-down: top is negative, bottom positive.
		glFrustum(n * tangents[eye][0], n * tangents[eye][1], n * -tangents[eye][3], n * -tangents[eye][2], n, 100.0);
		glMatrixMode(GL_MODELVIEW);
		glLoadMatrixf(view);
		glBegin(GL_QUADS);
		glTexCoord2f(0, v0); glVertex3f(x0, y0, z);
		glTexCoord2f(1, v0); glVertex3f(x1, y0, z);
		glTexCoord2f(1, v1); glVertex3f(x1, y1, z);
		glTexCoord2f(0, v1); glVertex3f(x0, y1, z);
		glEnd();
	}
	if (keyed) glUseProgram(0);

	glBindFramebuffer(GL_FRAMEBUFFER, saved.drawFb);
	glPopAttrib();
	Restore(saved);
}

// Screen flash (the game's palette flash), added over the whole of both
// eyes so it fills the headset view like it fills the monitor.
void DrawFlashIntoEyes()
{
	if (flash[0] <= 0.0f && flash[1] <= 0.0f && flash[2] <= 0.0f) return;
	if (!fbo[0] || !fbo[1]) return;
	GLSnapshot saved;
	Snapshot(saved);
	glPushAttrib(GL_ALL_ATTRIB_BITS);
	glActiveTexture(GL_TEXTURE0);
	glUseProgram(0);
	if (glBindVertexArray) glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	for (int unit = 3; unit >= 0; --unit) { glActiveTexture(GL_TEXTURE0 + unit); glDisable(GL_TEXTURE_2D); }
	glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_ALPHA_TEST);
	glDisable(GL_LIGHTING); glDisable(GL_FOG);
	glEnable(GL_BLEND);
	glBlendFunc(GL_ONE, GL_ONE);   // additive, as the game does it on the monitor
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 1, 0, 1, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glColor4f(flash[0], flash[1], flash[2], 1.0f);
	for (int eye = 0; eye < 2; ++eye) {
		glBindFramebuffer(GL_FRAMEBUFFER, fbo[eye]);
		glViewport(0, 0, targetWidth, targetHeight);
		glBegin(GL_QUADS);
		glVertex2f(0, 0); glVertex2f(1, 0); glVertex2f(1, 1); glVertex2f(0, 1);
		glEnd();
	}
	glBindFramebuffer(GL_FRAMEBUFFER, saved.drawFb);
	glPopAttrib();
	Restore(saved);
}

void SubmitEyes();

float EnvFloat(const char *name, float fallback, float lo, float hi)
{
	const char *value = std::getenv(name);
	if (!value) return fallback;
	const float v = static_cast<float>(std::atof(value));
	return (std::isfinite(v) && v >= lo && v <= hi) ? v : fallback;
}

} // namespace

extern "C" {

void vrsys_set_logger(void (*fn)(const char *))
{
	logger = fn;
}

int vrsys_init(void)
{
	if (active) return 1;
	Log("OpenVR requested (Valve OpenVR SDK).");
	if (!vr::VR_IsRuntimeInstalled() || !vr::VR_IsHmdPresent()) {
		Log("SteamVR runtime/headset not available. Continuing in desktop mode; connect the headset and restart with -OpenVR.");
		return 0;
	}
	vr::EVRInitError error = vr::VRInitError_None;
	systemVR = vr::VR_Init(&error, vr::VRApplication_Scene);
	if (error != vr::VRInitError_None || !systemVR || !vr::VRCompositor()) {
		Log(vr::VR_GetVRInitErrorAsEnglishDescription(error));
		if (systemVR) vr::VR_Shutdown();
		systemVR = nullptr;
		return 0;
	}
	vr::VRCompositor()->SetTrackingSpace(vr::TrackingUniverseSeated);
	systemVR->GetRecommendedRenderTargetSize(&eyeWidth, &eyeHeight);
	const float maxEdge = EnvFloat("D2_VR_MAX_EYE_EDGE", 0.0f, 512.0f, 8192.0f);
	if (maxEdge > 0) {
		const uint32_t edge = static_cast<uint32_t>(maxEdge);
		const uint32_t longest = eyeWidth > eyeHeight ? eyeWidth : eyeHeight;
		if (longest > edge) {
			eyeWidth = static_cast<uint32_t>(static_cast<unsigned long long>(eyeWidth) * edge / longest);
			eyeHeight = static_cast<uint32_t>(static_cast<unsigned long long>(eyeHeight) * edge / longest);
		}
	}
	if (!eyeWidth || !eyeHeight) { eyeWidth = 1600; eyeHeight = 1600; }
	unitsPerMetre = EnvFloat("D2_VR_UNITS_PER_METRE", 1.0f, 0.1f, 10.0f);
	hudDistance = EnvFloat("D2_VR_HUD_DISTANCE", 1.6f, 0.5f, 3.0f);
	reticleScale = EnvFloat("D2_VR_RETICLE_SCALE", 1.5f, 0.5f, 3.0f);
	{
		const char *flip = std::getenv("D2_VR_HUD_FLIP");
		hudFlip = flip && std::atoi(flip) != 0;
		const char *steam = std::getenv("D2_VR_STEAM_PANEL");
		steamPanel = steam && std::atoi(steam) != 0;
		const char *flashEnv = std::getenv("D2_VR_FLASH");
		if (flashEnv) {
			flashScale = static_cast<float>(std::atof(flashEnv));
			if (!(flashScale >= 0.0f)) flashScale = 0.0f;
			if (flashScale > 1.0f) flashScale = 1.0f;
		}
		const char *passive = std::getenv("D2_VR_PASSIVE_UI");
		passiveUI = passive && std::atoi(passive) != 0;
		if (passiveUI) Log("D2_VR_PASSIVE_UI test: the window is left alone; no menus/HUD in the headset.");
	}
	if (!steamPanel) {
		char text[120];
		std::snprintf(text, sizeof(text), "Menu/HUD panel: %.2f m wide, %.2f m ahead of the recentred seat (drawn into the eyes).", 1.4f * hudDistance / 1.6f, hudDistance);
		Log(text);
	}
	if (steamPanel && vr::VROverlay()) {
		char key[64];
		std::snprintf(key, sizeof(key), "d2x.redux.ui.%p", static_cast<void *>(&uiOverlay));
		if (vr::VROverlay()->CreateOverlay(key, "Descent 2 menus and HUD", &uiOverlay) == vr::VROverlayError_None) {
			// Same apparent size at any distance (1.4 m wide at 1.6 m).
			vr::VROverlay()->SetOverlayWidthInMeters(uiOverlay, 1.4f * hudDistance / 1.6f);
			vr::VROverlay()->SetOverlayFlag(uiOverlay, vr::VROverlayFlags_IsPremultiplied, true);
			if (hudFlip) {
				vr::VRTextureBounds_t bounds = {0.0f, 1.0f, 1.0f, 0.0f};
				vr::VROverlay()->SetOverlayTextureBounds(uiOverlay, &bounds);
			}
			char text[120];
			std::snprintf(text, sizeof(text), "Menu/HUD panel: %.2f m wide, %.2f m ahead of the recentred seat.", 1.4f * hudDistance / 1.6f, hudDistance);
			Log(text);
		} else {
			uiOverlay = vr::k_ulOverlayHandleInvalid;
			Log("Could not create the SteamVR menu/HUD panel; menus stay on the desktop only.");
		}
	}
	ReadEyes();
	haveOrigin = false;
	havePose = false;
	paced = false;
	active = true;
	const float frequency = systemVR->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float);
	char text[160];
	std::snprintf(text, sizeof(text), "OpenVR active: %ux%u per eye, %.0f Hz, %.2f game units per metre. Recenter: Ctrl+Alt+Home.", eyeWidth, eyeHeight, frequency, unitsPerMetre);
	Log(text);
	return 1;
}

void vrsys_free_gl(void)
{
	DeleteTargets();
	DeleteUI();
}

void vrsys_shutdown(void)
{
	if (!systemVR) return;
	if (uiBound) glBindFramebuffer(GL_FRAMEBUFFER, 0);
	DeleteTargets();
	DeleteUI();
	if (uiOverlay != vr::k_ulOverlayHandleInvalid && vr::VROverlay())
		vr::VROverlay()->DestroyOverlay(uiOverlay);
	uiOverlay = vr::k_ulOverlayHandleInvalid;
	vr::VR_Shutdown();
	systemVR = nullptr;
	active = paced = frameStarted = false;
	Log("OpenVR shut down; desktop rendering only.");
}

int vrsys_active(void) { return active ? 1 : 0; }
int vrsys_paced(void) { return (active && paced) ? 1 : 0; }
void vrsys_recenter(void) { recenterRequested = true; }
void vrsys_set_menu_over_level(int on) { menuOverLevel = on != 0; }

void vrsys_set_flash(float r, float g, float b)
{
	const float in[3] = {r, g, b};
	for (int c = 0; c < 3; ++c) {
		float v = in[c] * flashScale;
		flash[c] = v < 0.0f ? 0.0f : (v > kFlashCap ? kFlashCap : v);
	}
}
float vrsys_units_per_metre(void) { return unitsPerMetre; }
float vrsys_reticle_scale(void) { return reticleScale; }
int vrsys_frame_started(void) { return (active && frameStarted) ? 1 : 0; }

void vrsys_ui_begin(int w, int h)
{
	uiBound = false;
	if (!active || passiveUI) return;
	CheckContext();
	glViewport(0, 0, w, h);   // the game's 2D drawing expects the whole screen
	// The game keeps drawing to the window; the frame is cleared to fully
	// transparent black (gr_flip clears with this colour right after the
	// swap) so the in-level HUD panel is see-through where nothing is drawn.
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	uiBound = true;
	++uiBegins;
}

void vrsys_present(int w, int h, int eye_valid)
{
	if (!active) return;
	CheckContext();
	++presents;
	ProbeWindow(w, h);
	if (frameStarted && rendered[0] && rendered[1])
		DrawFlashIntoEyes();   // before the mirror, so the desktop shows it too
	if (passiveUI) { SubmitEyes(); return; }
	if (uiBound && CaptureUI(w, h)) {
		if (steamPanel) UpdatePanel();
		DrawMirror(w, h, eye_valid != 0);   // desktop: left eye without the panel, menus/HUD full size on top
		CheckPanel();
		if (!steamPanel && frameStarted && rendered[0] && rendered[1]) {
			DrawPanelIntoEyes();
			++panelDraws;
		}
		uiBound = false;
	}
	SubmitEyes();
}

int vrsys_begin_frame(void)
{
	frameStarted = false;
	rendered[0] = rendered[1] = false;
	if (!active) return 0;

	vr::VREvent_t event;
	while (systemVR->PollNextEvent(&event, sizeof(event))) {
		if (event.eventType == vr::VREvent_Quit) {
			Log("SteamVR requested shutdown; returning to desktop rendering.");
			vrsys_shutdown();
			return 0;
		}
		if (event.eventType == vr::VREvent_SeatedZeroPoseReset) haveOrigin = false;
		if (event.eventType == vr::VREvent_IpdChanged) ReadEyes();
		// Headset put on (proximity sensor): recentre on the player.
		if (event.eventType == vr::VREvent_TrackedDeviceUserInteractionStarted && event.trackedDeviceIndex == vr::k_unTrackedDeviceIndex_Hmd)
			recenterRequested = true;
	}

	vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
	std::memset(poses, 0, sizeof(poses));
	GLSnapshot before, after;
	Snapshot(before);
	const vr::EVRCompositorError waitError = vr::VRCompositor()->WaitGetPoses(poses, vr::k_unMaxTrackedDeviceCount, nullptr, 0);
	Snapshot(after);
	static bool waitReported;
	ReportChanges("WaitGetPoses", before, after, waitReported);
	Restore(before);
	if (waitError != vr::VRCompositorError_None) {
		// Another VR app has focus or the compositor is not ready: let the
		// game's own frame limiter run instead of spinning uncapped.
		paced = false;
		return 0;
	}
	paced = true;

	const vr::TrackedDevicePose_t &hmd = poses[vr::k_unTrackedDeviceIndex_Hmd];
	bool fresh = false;
	if (hmd.bDeviceIsConnected && hmd.bPoseIsValid) {
		const Pose sample = FromHmd(hmd.mDeviceToAbsoluteTracking);
		if (Finite(sample)) { head = sample; fresh = true; }
	}
	if (!havePose && !fresh) {
		// No valid pose yet: use the seated zero until one arrives, without
		// fixing the seat there.
		head = Identity();
		origin = Identity();
	} else if (!haveOrigin || !havePose || recenterRequested) {
		if (fresh) {
			SetOrigin(recenterRequested ? "Seated view recentered (heading and position only; horizon kept level)." : "First headset pose.");
			recenterRequested = false;
			havePose = true;
		}
	}
	frameStarted = true;
	return 1;
}

void vrsys_eye_pose(int eye, float m[3][4])
{
	if (eye < 0 || eye > 1) eye = 0;
	const Pose local = ToLeftHanded(Multiply(Multiply(Inverse(origin), head), eyeToHead[eye]));
	std::memcpy(m, local.m, sizeof(local.m));
}

void vrsys_eye_tangents(int eye, float t[4])
{
	if (eye < 0 || eye > 1) eye = 0;
	for (int i = 0; i < 4; ++i) t[i] = tangents[eye][i];
}

int vrsys_bind_eye(int eye, int *w, int *h)
{
	if (!active || !frameStarted || eye < 0 || eye > 1) return 0;
	CheckContext();
	if (!EnsureTargets()) return 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &savedFbo);
	glGetIntegerv(GL_VIEWPORT, savedViewport);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo[eye]);
	glViewport(0, 0, targetWidth, targetHeight);
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClearDepth(1.0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	rendered[eye] = true;
	*w = targetWidth;
	*h = targetHeight;
	return 1;
}

void vrsys_unbind_eye(void)
{
	glBindFramebuffer(GL_FRAMEBUFFER, savedFbo);
	glViewport(savedViewport[0], savedViewport[1], savedViewport[2], savedViewport[3]);
}

void vrsys_submit(void)
{
	SubmitEyes();
}

} // extern "C"

namespace {
void SubmitEyes()
{
	if (!active || !frameStarted || !rendered[0] || !rendered[1]) return;
	GLSnapshot before, after;
	Snapshot(before);
	for (int eye = 0; eye < 2; ++eye) {
		vr::Texture_t texture = {reinterpret_cast<void *>(static_cast<uintptr_t>(colorTex[eye])), vr::TextureType_OpenGL, vr::ColorSpace_Gamma};
		const vr::EVRCompositorError error = vr::VRCompositor()->Submit(static_cast<vr::EVREye>(eye), &texture, nullptr, vr::Submit_Default);
		if (error != vr::VRCompositorError_None) {
			static bool logged;
			if (!logged) {
				char text[80];
				std::snprintf(text, sizeof(text), "SteamVR eye submission failed: %d", static_cast<int>(error));
				Log(text);
				logged = true;
			}
		}
	}
	Snapshot(after);
	static bool submitReported;
	ReportChanges("Submit", before, after, submitReported);
	Restore(before);
	glFlush();
	frameStarted = false;
}
} // namespace
