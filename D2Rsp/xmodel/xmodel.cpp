#include <stdio.h>
#include <stddef.h>
#ifdef RT_DX12
#include <array>
#include <map>
#include <vector>
#include "Renderer.h" // before the game headers (see polymodel_viewer.cpp)
#endif

#include "xdescent.h"
#include "carray.h"
#include "tga.h"
#include "ase.h"
#include "submodel.h"
#include "xmodel.h"
#include "xmodelnames.h"
extern "C" {
#ifndef RT_DX12
#include "internal.h"
#include "ogl_fx.h"
#include "../3d/globvars.h"
#endif
#undef FILENAME_LEN
#include "config.h"
#undef FILENAME_LEN
#include "polyobj.h"
#include "texmap.h"
#include "powerup.h"
#include "laser.h"
#ifdef RT_DX12
#include "gr.h"
#include "console.h"
#include "RTutil.h"
#endif
}

struct CGameFolders gameFolders;
struct CGameStates gameStates;

struct vert {
	CFloatVector3 pos;
	tTexCoord2f tex;
};

#ifdef RT_DX12
#define XMODEL_RT_TEAMS 9 // xmodel_show's team index: 0 none, 1 mpcolor >= 7, 2..8 mpcolor 0..6
#endif

struct render_model {
	ASE::CModel m;
	int *bmvertofs;
	int *bmvertcount;
	struct vert *verts;
	int vertcount;
#ifndef RT_DX12
	GLuint *bmtex;
	GLuint vbo;
	int glloaded;
#else
	RT_ResourceHandle *rttex;                   // per bitmap
	RT_ResourceHandle rtmesh[XMODEL_RT_TEAMS];  // [0] own textures, [team] team colours swapped in
	uint16_t first_mat;                         // material slot of bitmap 0
	int has_team;                               // has team-colour bitmaps (the ship)
	int rtloaded;                               // 0 not yet, 1 uploaded, -1 failed (sprite is drawn)
#endif
};

void *xmodels[NUM_XMODELS];

// Team-colour textures swap only within their own group, the name part before "color" (e.g. "pyrogx-wings-"),
// so a ship can have several team-coloured parts. Old models with one group behave as before.
static int xmodel_same_team_group(render_model& rm, int a, int b) {
	const char *na = rm.m.m_textures.m_names[a].Buffer(), *nb = rm.m.m_textures.m_names[b].Buffer();
	if (!na || !nb)
		return 1;
	const char *ca = strstr(na, "color"), *cb = strstr(nb, "color");
	return ca && cb && ca - na == cb - nb && !strncmp(na, nb, ca - na);
}

#ifndef RT_DX12
// return -1 on error
int xmodel_load_gl(void *model) {
	#ifdef WIN32
	static int glew_loaded;
	if (!glew_loaded) {
		glewExperimental = GL_TRUE; // core profile: load everything the driver has
		glewInit();
		while (glGetError() != GL_NO_ERROR)
			;
		glew_loaded = 1;
	}
	#endif

	render_model& rm = *(render_model *)model;
	int num_bitmaps = rm.m.m_textures.m_nBitmaps;
	glGenTextures(num_bitmaps, rm.bmtex);
	for (int i = 0; i < num_bitmaps; i++) {
		CBitmap& bm = rm.m.m_textures.m_bitmaps[i];
		if (!bm.Width() || (!rm.bmvertcount[i] && !bm.Team()))
			continue;
		glBindTexture(GL_TEXTURE_2D, rm.bmtex[i]);
		if (bm.BPP() == 4)
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
				bm.Width(), bm.Height(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
				bm.Buffer());
		else
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB,
				bm.Width(), bm.Height(), 0, GL_RGB, GL_UNSIGNED_BYTE,
				bm.Buffer());
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glGenerateMipmap(GL_TEXTURE_2D);
		ogl_fx_texture_aniso();
	}

	glGenBuffers(1, &rm.vbo);

	glBindBuffer(GL_ARRAY_BUFFER, rm.vbo);
	glBufferData(GL_ARRAY_BUFFER, rm.vertcount * sizeof(rm.verts[0]), rm.verts, GL_STATIC_DRAW);
	glBindBuffer(GL_ARRAY_BUFFER, 0);

	rm.glloaded = 1;
	return 0;
}

void xmodel_free_gl(void *model) {
	render_model& rm = *(render_model *)model;
	if (!rm.glloaded)
		return;
	glDeleteTextures(rm.m.m_textures.m_nBitmaps, rm.bmtex);
	memset(rm.bmtex, 0, rm.m.m_textures.m_nBitmaps * sizeof(rm.bmtex[0]));
	glDeleteBuffers(1, &rm.vbo);
	rm.vbo = 0;
	rm.glloaded = 0;
}
#endif

#ifdef RT_DX12
static void xmodel_rt_free(render_model& rm) {
	for (int t = 0; t < XMODEL_RT_TEAMS; t++)
		if (RT_RESOURCE_HANDLE_VALID(rm.rtmesh[t]))
			RT_ReleaseMesh(rm.rtmesh[t]);
	if (rm.rttex)
		for (int i = 0; i < rm.m.m_textures.m_nBitmaps; i++)
			if (RT_RESOURCE_HANDLE_VALID(rm.rttex[i]))
				RT_ReleaseTexture(rm.rttex[i]);
	delete[] rm.rttex;
}
#endif

void xmodel_free(void *model) {
	render_model* rmp = (render_model *)model;
	render_model& rm = *rmp;
#ifndef RT_DX12
	xmodel_free_gl(model);
	delete[] rm.bmtex;
#else
	xmodel_rt_free(rm);
#endif
	delete[] rm.verts;
	delete[] rm.bmvertcount;
	delete[] rm.bmvertofs;
	delete rmp;
}

// return NULL on error
void *xmodel_load(const char *filename) {
	render_model* rmp = new render_model();
	render_model& rm = *rmp;
	ASE::CModel& m = rm.m;
	int ret = m.Read(filename, 0, 0);
	if (!ret) {
		delete rmp;
		return NULL;
	}
#ifndef RT_DX12
	rm.glloaded = 0;
#endif
	int num_bitmaps = m.m_textures.m_nBitmaps;
	for (int i = 0; i < num_bitmaps; i++) {
		CBitmap& bm = m.m_textures.m_bitmaps[i];
		uint8_t *data = bm.Buffer();
		if (!data || bm.BPP() != 3)
			continue;
		int size = bm.Size();
		for (int j = 0; j < size; j += 3) {
			uint8_t x = data[j];
			data[j] = data[j + 2];
			data[j + 2] = x;
		}
	}
	int *bmvertcount = rm.bmvertcount = new int[num_bitmaps]();
	int i, v;
	ASE::CSubModel *sm;
	for (sm = m.m_subModels, i = 0; sm; sm = sm->m_next, i++) {
		if (ExcludeSubModel(sm, 0, -1, 0, 0))
			continue;
		for (int f = 0; f < sm->m_nFaces; f++)
			bmvertcount[sm->/*m_faces[f].*/m_nBitmap]+=3;
	}

	int *bmvertofs = rm.bmvertofs = new int[num_bitmaps]();
	v = 0;
	for (int i = 0; i < num_bitmaps; i++) {
		bmvertofs[i] = v;
		v += bmvertcount[i];
	}
	int vertcount = rm.vertcount = v;

	int *bmvertpos = new int[num_bitmaps]();
	memcpy(bmvertpos, rm.bmvertofs, num_bitmaps * sizeof(int));

	vert *verts = rm.verts = new vert[vertcount];
	for (sm = m.m_subModels; sm; sm = sm->m_next) {
		if (ExcludeSubModel(sm, 0, -1, 0, 0))
			continue;
		int hastex = sm->m_nTexCoord;
		CFloatVector3 ofs = sm->m_vOffset;
		for (int fi = 0; fi < sm->m_nFaces; fi++) {
			ASE::CFace& f = sm->m_faces[fi];
			int bm = sm->m_nBitmap, v = bmvertpos[bm];
			for (int j = 0; j < 3; j++) {
				verts[v + j].pos = sm->m_vertices[f.m_nVerts[j]].m_vertex + ofs;
				if (hastex)
					verts[v + j].tex = sm->m_texCoord[f.m_nTexCoord[j]];
			}
			bmvertpos[bm] += 3;
		}
	}
	delete[] bmvertpos;

#ifndef RT_DX12
	rm.bmtex = new GLuint[num_bitmaps]();
	rm.vbo = 0;
#else
	rm.rttex = NULL;
	memset(rm.rtmesh, 0, sizeof(rm.rtmesh));
	rm.rtloaded = 0;
#endif

	return rmp;
}

#ifdef RT_DX12
// ---------------------------------------------------------------------------------------------
// Raytracer: the same models as the GL build, as RT meshes. Model space is the object's own: x right,
// y up, z forward, drawn with its matrix the way a polymodel is (the GL build's z flip is in its view only).

#define XMODEL_RT_GLOW       0.25f // self-glow: the texture also lights itself, so powerups stay readable in dark corners
#define XMODEL_RT_SMOOTH_COS 0.5f  // faces less than 60 degrees apart share a smoothed normal; sharper edges stay hard

int xmodel_rt_key; // the drawn object's signature (callers set it), so motion vectors follow each object

static uint16_t rt_first_mat[NUM_XMODELS]; // material slots per model, kept for reloads (the "3D Models" toggle)

// Models (ship, powerups) at twice the light: sRGB texels x 2^(1/2.2), clamped, doubles both lit and self-glow.
#define XMODEL_RT_BRIGHT 1.3687f
static uint32_t xmodel_rt_bright(uint8_t c) { float v = c * XMODEL_RT_BRIGHT + 0.5f; return v > 255.0f ? 255 : (uint32_t)v; }

static int xmodel_rt_team(int mpcolor) { return mpcolor == -1 ? 0 : mpcolor >= 7 ? 1 : mpcolor + 2; }

// Textures and materials; 0 if the model can't be shown (no material slots left).
static int xmodel_rt_upload(render_model& rm, int xmodelnum) {
	int num_bitmaps = rm.m.m_textures.m_nBitmaps;
	if (!rt_first_mat[xmodelnum])
		rt_first_mat[xmodelnum] = RT_AllocExtraMaterials((uint16_t)num_bitmaps);
	if (rt_first_mat[xmodelnum] == UINT16_MAX) {
		con_printf(CON_URGENT, "3D models: no material slots left for %s\n", xmodelnames[xmodelnum]);
		return 0;
	}
	rm.first_mat = rt_first_mat[xmodelnum];
	rm.rttex = new RT_ResourceHandle[num_bitmaps]();
	rm.has_team = 0;
	for (int i = 0; i < num_bitmaps; i++) {
		CBitmap& bm = rm.m.m_textures.m_bitmaps[i];
		RT_Material mat = {};
		if (bm.Team())
			rm.has_team = 1;
		if (bm.Width() && bm.Buffer() && (rm.bmvertcount[i] || bm.Team())) {
			int npix = bm.Width() * bm.Height(), bpp = bm.BPP();
			uint32_t *px = new uint32_t[npix];
			const uint8_t *s = bm.Buffer();
			for (int p = 0; p < npix; p++, s += bpp) // RGB(A) as xmodel_load left it, brightened
				px[p] = xmodel_rt_bright(s[0]) | xmodel_rt_bright(s[1]) << 8 | xmodel_rt_bright(s[2]) << 16 | (uint32_t)(bpp == 4 ? s[3] : 255) << 24;
			RT_UploadTextureParams tp = {};
			tp.image.format = RT_TextureFormat_RGBA8_SRGB;
			tp.image.width = bm.Width();
			tp.image.height = bm.Height();
			tp.image.pixels = px;
			tp.name = xmodelnames[xmodelnum];
			rm.rttex[i] = RT_UploadTexture(&tp);
			delete[] px;
			mat.albedo_texture = mat.emissive_texture = rm.rttex[i];
			mat.emissive_color = RT_Vec3Make(1.0f, 1.0f, 1.0f);
			mat.emissive_strength = XMODEL_RT_GLOW;
			mat.roughness = 0.5f;
		}
		RT_UpdateMaterial(rm.first_mat + i, &mat);
	}
	return 1;
}

// One mesh: every triangle with its bitmap's material, or for team > 0 the team-colour swap xmodel_show does.
static RT_ResourceHandle xmodel_rt_mesh(render_model& rm, int team) {
	int num_bitmaps = rm.m.m_textures.m_nBitmaps, ntri = rm.vertcount / 3;
	CBitmap *bms = &rm.m.m_textures.m_bitmaps[0];
	std::vector<RT_Triangle> tris(ntri);
	std::vector<RT_Vec3> face_n(ntri);
	std::map<std::array<float, 3>, std::vector<int> > at_pos; // triangles touching each corner position

	// Winding: the file's corner order is kept unless most faces point toward the model's centre (then corners 1/2 swap),
	// so normals face outward whichever way the model was exported.
	int flip;
	{
		RT_Vec3 centre = RT_Vec3Make(0.0f, 0.0f, 0.0f);
		for (int v = 0; v < rm.vertcount; v++)
			centre = RT_Vec3Add(centre, RT_Vec3Make(rm.verts[v].pos.v.coord.x, rm.verts[v].pos.v.coord.y, rm.verts[v].pos.v.coord.z));
		centre = RT_Vec3Muls(centre, 1.0f / (float)(rm.vertcount ? rm.vertcount : 1));
		int outward = 0, inward = 0;
		for (int t = 0; t < ntri; t++) {
			RT_Vec3 p[3];
			for (int c = 0; c < 3; c++)
				p[c] = RT_Vec3Make(rm.verts[t * 3 + c].pos.v.coord.x, rm.verts[t * 3 + c].pos.v.coord.y, rm.verts[t * 3 + c].pos.v.coord.z);
			RT_Vec3 n = RT_Vec3Cross(RT_Vec3Sub(p[1], p[0]), RT_Vec3Sub(p[2], p[0]));
			RT_Vec3 mid = RT_Vec3Muls(RT_Vec3Add(RT_Vec3Add(p[0], p[1]), p[2]), 1.0f / 3.0f);
			if (RT_Vec3Dot(n, RT_Vec3Sub(mid, centre)) >= 0.0f) outward++; else inward++;
		}
		flip = inward > outward;
	}

	for (int i = 0; i < num_bitmaps; i++) {
		int mi = i;
		if (team && bms[i].Team() && bms[i].Team() != team)
			for (int j = 0; j < num_bitmaps; j++)
				if (bms[j].Team() == team && xmodel_same_team_group(rm, i, j))
					mi = j;
		for (int t = rm.bmvertofs[i] / 3; t < (rm.bmvertofs[i] + rm.bmvertcount[i]) / 3; t++) {
			RT_Triangle& tri = tris[t];
			for (int c = 0; c < 3; c++) {
				// model axes are the object's right/up/forward as they are (no mirror); Descent's order has cross(p1 - p0, p2 - p0) outward
				const vert& v = rm.verts[t * 3 + (flip && c ? 3 - c : c)];
				tri.positions[c] = RT_Vec3Make(v.pos.v.coord.x, v.pos.v.coord.y, v.pos.v.coord.z);
				tri.uvs[c] = RT_Vec2Make(v.tex.v.u, v.tex.v.v);
				at_pos[{ tri.positions[c].x, tri.positions[c].y, tri.positions[c].z }].push_back(t);
			}
			RT_Vec3 n = RT_Vec3Cross(RT_Vec3Sub(tri.pos1, tri.pos0), RT_Vec3Sub(tri.pos2, tri.pos0));
			face_n[t] = RT_Vec3Dot(n, n) > 0.0f ? RT_Vec3Normalize(n) : RT_Vec3Make(0.0f, 0.0f, 0.0f);
			tri.material_edge_index = (uint32_t)(rm.first_mat + mi) | RT_TRIANGLE_HOLDS_MATERIAL_INDEX;
			tri.color = 0xFFFFFFFF;
			tri.segment = tri.segment_adjacent = -1;
		}
	}
	// Smoothed normals: each corner averages the faces at that position that bend less than the crease angle.
	for (int t = 0; t < ntri; t++)
		for (int c = 0; c < 3; c++) {
			const RT_Vec3& p = tris[t].positions[c];
			RT_Vec3 sum = RT_Vec3Make(0.0f, 0.0f, 0.0f);
			for (int u : at_pos[{ p.x, p.y, p.z }])
				if (RT_Vec3Dot(face_n[u], face_n[t]) >= XMODEL_RT_SMOOTH_COS)
					sum = RT_Vec3Add(sum, face_n[u]);
			tris[t].normals[c] = RT_Vec3Dot(sum, sum) > 0.0f ? RT_Vec3Normalize(sum) : RT_Vec3Make(0.0f, 1.0f, 0.0f);
		}
	RT_GenerateTangents(tris.data(), tris.size());

	RT_UploadMeshParams mp = {};
	mp.triangle_count = tris.size();
	mp.triangles = tris.data();
	mp.name = "xmodel";
	return RT_UploadMesh(&mp);
}

void xmodel_show_at(void *model, vms_vector *pos, vms_matrix *orient, int mpcolor, g3s_lrgb *light) {
	render_model& rm = *(render_model *)model;
	int team = rm.has_team ? xmodel_rt_team(mpcolor) : 0;
	(void)light; // the raytracer lights it

	if (!RT_RESOURCE_HANDLE_VALID(rm.rtmesh[team]))
		rm.rtmesh[team] = xmodel_rt_mesh(rm, team);

	RT_Mat4 transform = RT_Mat4Mul(RT_Mat4FromTranslation(RT_Vec3Fromvms_vector(pos)), RT_Mat4Fromvms_matrix(orient));
	const float scale = RT_VRObjectScale(); // VR display preference, as RT_DrawPolyModelTree does for objects
	transform = RT_Mat4Mul(transform, RT_Mat4FromScale(RT_Vec3Make(scale, scale, scale)));

	// cloak: black, fading out, the same as a cloaked polymodel (RT_DrawSubPolyModel)
	float component = 1.0f, alpha = 1.0f;
	if (grd_curcanv->cv_fade_level < GR_FADE_OFF) {
		component = 0.0f;
		alpha = 1.0f - (float)grd_curcanv->cv_fade_level / ((float)GR_FADE_LEVELS - 1.0f) + 0.5f;
	}

	RT_RenderMeshParams params = {};
	params.key.signature = xmodel_rt_key;
	params.mesh_handle = rm.rtmesh[team];
	params.transform = &transform;
	params.color = RT_PackRGBA(RT_Vec4Make(component, component, component, alpha));
	RT_RaytraceMeshEx(&params);
}
#else

void xmodel_show(void *model, int mpcolor, g3s_lrgb *light) {
	render_model& rm = *(render_model *)model;
	int num_bitmaps = rm.m.m_textures.m_nBitmaps;

	if (!rm.vbo)
		return;

	if (GameCfg.ClassicDepth && !(Game_mode & GM_MULTI))
		glEnable(GL_DEPTH_TEST);

	float color_alpha;
	if (tmap_drawer_ptr == draw_tmap_flat) { // cloaked effect
		OGL_DISABLE(TEXTURE_2D);
		color_alpha = 1.0 - (grd_curcanv->cv_fade_level/(GLfloat)GR_FADE_LEVELS) * 0.9;
		glColor4f(0, 0, 0, color_alpha);
	} else {
		OGL_ENABLE(TEXTURE_2D);
		color_alpha = (grd_curcanv->cv_fade_level >= GR_FADE_OFF)?1.0:(1.0 - (float)grd_curcanv->cv_fade_level / ((float)GR_FADE_LEVELS - 1.0));
		glColor4f(f2fl(light->r), f2fl(light->g), f2fl(light->b), color_alpha);
	}

	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_NORMAL_ARRAY);
	glBindBuffer(GL_ARRAY_BUFFER, rm.vbo);
	glVertexPointer(3, GL_FLOAT, sizeof(vert), (void *)0);
	glTexCoordPointer(2, GL_FLOAT, sizeof(vert), (void *)offsetof(vert, tex));
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	int team = mpcolor == -1 ? 0 : mpcolor >= 7 ? 1 : mpcolor + 2;
	// robots: per-pixel dynamic light; lasers: glow (ogl_fx)
	GLuint fx_prog = tmap_drawer_ptr == draw_tmap ? ogl_fx_lit_program() : 0;
	GLint fx_prev_prog = 0;
	if (fx_prog) {
		glGetIntegerv(GL_CURRENT_PROGRAM, &fx_prev_prog);
		glUseProgram(fx_prog);
		ogl_fx_face_attrib(ogl_fx_face_lit);
	}
	for (int i = 0; i < num_bitmaps; i++) {
		if (!rm.bmvertcount[i])
			continue;
		if (rm.m.m_textures.m_bitmaps[i].Team() && team && rm.m.m_textures.m_bitmaps[i].Team() != team) {
			for (int j = 0; j < num_bitmaps; j++)
				if (rm.m.m_textures.m_bitmaps[j].Team() == team && xmodel_same_team_group(rm, i, j))
					glBindTexture(GL_TEXTURE_2D, rm.bmtex[j]);
		} else
			glBindTexture(GL_TEXTURE_2D, rm.bmtex[i]);
		glDrawArrays(GL_TRIANGLES, rm.bmvertofs[i], rm.bmvertcount[i]);
	}
	if (fx_prog) {
		ogl_fx_face_attrib(-1);
		glUseProgram((GLuint)fx_prev_prog);
	}
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	if (GameCfg.ClassicDepth && !(Game_mode & GM_MULTI))
		glDisable(GL_DEPTH_TEST);
}

#if 0
#define GLAPIENTRY
#define GL_DEBUG_TYPE_ERROR               0x824C
#define GL_DEBUG_OUTPUT                   0x92E0

void GLAPIENTRY gl_debug_callback(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length,
	const GLchar* message, const void* userParam) {
	//if (severity == 0x826b) return;
	fprintf(stderr, "GL CALLBACK: %s type = 0x%x, severity = 0x%x, message = %s\n",
		(type == GL_DEBUG_TYPE_ERROR ? "** GL ERROR **" : ""),
		type, severity, message);
}

void gl_debug() {
	glEnable(GL_DEBUG_OUTPUT);
	glDebugMessageCallback(gl_debug_callback, 0 );
	glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DEBUG_SEVERITY_NOTIFICATION, 0, NULL, GL_FALSE);
}
#endif

void xmodel_show_at(void *model, vms_vector *pos, vms_matrix *orient, int mpcolor, g3s_lrgb *light) {
	if (!((render_model *)model)->glloaded)
		xmodel_load_gl(model);

	vms_vector v,v2,vpos;
	vms_matrix vmat,m;
	vm_vec_sub(&v,&View_position,pos);
	vm_vec_rotate(&v2,&v,orient);
	vm_copy_transpose_matrix(&m,orient);
	vm_matrix_x_matrix(&vmat,&m,&View_matrix);
	vm_vec_rotate(&vpos,&v2,&vmat);

	vpos.z *= -1;

	// create 4x4 lookat matrix
	float fm[16];
	fix *xp = &vmat.rvec.x;
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++)
			fm[i * 4 + j] = f2fl(xp[j * 3 + i]);
		fm[i * 4 + 3] = 0;
	}
	xp = &vpos.x;
	for (int j = 0; j < 3; j++)
		fm[3 * 4 + j] = -f2fl(xp[j]);
	fm[15] = 1;

	// forward vec -> backward vec
	for (int j = 0; j < 3; j++)
		fm[2 + j * 4] *= -1;

	glPushMatrix();
	glLoadMatrixf(fm);
	xmodel_show(model, mpcolor, light);
	glPopMatrix();
}
#endif // RT_DX12

void xmodel_free_all() {
	for (int i = 0; i < NUM_XMODELS; i++)
		if (xmodels[i]) {
			xmodel_free(xmodels[i]);
			xmodels[i] = NULL;
		}
}

void xmodel_load_all() {
	static int free_registered;
	for (int i = 0; i < NUM_XMODELS; i++)
		if (!xmodels[i])
			xmodels[i] = xmodel_load(xmodelnames[i]);
	if (!free_registered) {
		atexit(xmodel_free_all);
		free_registered = 1;
	}
}

#ifndef RT_DX12
void xmodel_load_gl_all() {
	for (int i = 0; i < NUM_XMODELS; i++)
		if (xmodels[i])
			xmodel_load_gl(xmodels[i]);
}

void xmodel_free_gl_all() {
	for (int i = 0; i < NUM_XMODELS; i++)
		if (xmodels[i])
			xmodel_free_gl(xmodels[i]);
}
#endif

#define ELMS(x) (sizeof(x) / sizeof((x)[0]))

static int xmodel_translate(enum xmodel_type type, int modelnum)
{
	if (type == XM_POLYOBJ && modelnum >= 0 && modelnum < ELMS(xmodel_xlate))
		return xmodel_xlate[modelnum];

	if (type == XM_POWERUP)
	{
		switch (modelnum)
		{
			case POW_EXTRA_LIFE: return model_pow_extralife;
			case POW_ENERGY: return model_pow_energy;
			case POW_SHIELD_BOOST: return model_pow_shield;
			case POW_LASER: return model_pow_laser;
			case POW_KEY_BLUE: return model_pow_bluekey;
			case POW_KEY_RED: return model_pow_redkey;
			case POW_KEY_GOLD: return model_pow_goldkey;
			case POW_MISSILE_1: return model_concussion;
			case POW_MISSILE_4: return model_pow_concussion4;
			case POW_QUAD_FIRE: return model_pow_quadlaser;
			case POW_VULCAN_WEAPON: return model_pow_vulcan;
			case POW_SPREADFIRE_WEAPON: return model_pow_spreadfire;
			case POW_PLASMA_WEAPON: return model_pow_plasma;
			case POW_FUSION_WEAPON: return model_pow_fusion;
			case POW_PROXIMITY_WEAPON: return model_pow_pminepack;
			case POW_HOMING_AMMO_1: return model_homer;
			case POW_HOMING_AMMO_4: return model_pow_homer4;
			case POW_SMARTBOMB_WEAPON: return model_smartmsl;
			case POW_MEGA_WEAPON: return model_mega;
			case POW_VULCAN_AMMO: return model_pow_vulcanammo;
			case POW_CLOAK: return model_pow_cloak;
			case POW_INVULNERABILITY: return model_pow_invul;
			case POW_GAUSS_WEAPON: return model_gauss;
			case POW_HELIX_WEAPON: return model_helix;
			case POW_PHOENIX_WEAPON: return model_phoenix;
			case POW_OMEGA_WEAPON: return model_omega;
			case POW_SUPER_LASER: return model_superlaser;
			case POW_FULL_MAP: return model_pow_full_map;
			case POW_CONVERTER: return model_converter;
			case POW_AMMO_RACK: return model_armorack;
			case POW_AFTERBURNER: return model_afterburner;
			case POW_HEADLIGHT: return model_pow_headlight;
			case POW_SMISSILE1_1: return model_smartmsl;
			case POW_SMISSILE1_4: return model_smartmsl;
			case POW_GUIDED_MISSILE_1: return model_guided;
			case POW_GUIDED_MISSILE_4: return model_guided4;
			case POW_SMART_MINE: return model_sminepack;
			case POW_MERCURY_MISSILE_1: return model_mercury;
			case POW_MERCURY_MISSILE_4: return model_mercury4;
			case POW_EARTHSHAKER_MISSILE: return model_eshaker;
			default: return -1;
		}
	}

	if (type == XM_WEAPON)
	{
		switch (modelnum)
		{
			case SUPERPROX_ID:
			case ROBOT_SUPERPROX_ID: return model_nsmartmine; // smartmine.ase
			case PROXIMITY_ID: return model_proxmine;
			default: return -1;
		}
	}
	return -1;
}

// returns 1 if drawn
int xmodel_show_if_loaded(enum xmodel_type type, int modelnum, vms_vector *pos, vms_matrix *orient, int mpcolor, g3s_lrgb *light) {
	int xmodelnum = xmodel_translate(type, modelnum);
	if (xmodelnum == -1 || !xmodels[xmodelnum])
		return 0;
#ifdef RT_DX12
	render_model& rm = *(render_model *)xmodels[xmodelnum];
	if (!rm.rtloaded)
		rm.rtloaded = xmodel_rt_upload(rm, xmodelnum) ? 1 : -1;
	if (rm.rtloaded < 0)
		return 0; // the sprite / polymodel is drawn instead
#endif
	xmodel_show_at(xmodels[xmodelnum], pos, orient, mpcolor, light);
	return 1;
}

int xmodel_exists(enum xmodel_type type, int modelnum) {
	int xmodelnum = xmodel_translate(type, modelnum);
	return xmodelnum != -1 && xmodels[xmodelnum];
}
