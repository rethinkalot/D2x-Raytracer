/*
 * 3D cockpit (CM_MODEL_3D) for the OpenGL renderer.
 *
 * Ported from the Descent 2 Raytracer (DMAX). It uses the same model,
 * assets/cockpit_prototype.gltf (+ .bin and cockpit_textures/), and the same
 * placement keys in cockpit_3d.cfg. The transform chain matches the
 * raytracer's render.c exactly:
 *
 *   world = T(ship pos) * R(ship orient) * Rx * Ry * Rz * T(offset) * S(scale)
 *           * glTF root (x mirrored) * glTF node transforms
 *
 * Materials follow the glTF like the raytracer's: base colour, normal map and
 * metal/roughness, shaded by a small GLSL shader using the light at the ship's
 * position plus a key light from the canopy (fixed-function fallback if GLSL
 * is unavailable). The screen surfaces ("Screens_and_keycard_buttons") are
 * black with the gauges glowing on them, drawn each frame into a 1024x1024
 * HUD texture laid out exactly like the raytracer's cockpit HUD atlas.
 */

#ifdef OGL

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "internal.h"       // ogl_init.h, GL headers
#include "3d.h"
#include "../3d/globvars.h" // View_matrix, View_position
#include "physfsx.h"
#include "console.h"
#include "object.h"
#include "game.h"
#include "lighting.h"
#include "config.h"         // GameCfg.FOV (Graphics menu FOV slider)
#include "render.h"          // game_fov()
#include "cockpit3d.h"
#include "vr.h"
#include "player.h"          // cloak
#include "playsave.h"        // cockpit mode
#include "powerup.h"         // the cloak pickup's colour
#include "vclip.h"
#include "piggy.h"
#include "shieldfx.h"         // the invulnerability bubble lights the cockpit
#include "ogl_fx.h"          // anisotropic filtering, the view's lights and its picture

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#include "stb_image.h"

#define COCKPIT3D_DIR       "assets/"
#define COCKPIT3D_GLTF      COCKPIT3D_DIR "cockpit_prototype.gltf"
#define COCKPIT3D_CFG       "cockpit_3d.cfg"
#define COCKPIT3D_MAX_TEX   16
#define COCKPIT3D_PI        3.14159265358979f

typedef struct c3d_vert {
	float pos[3];
	float uv[2];
	float nrm[3];
	float tan[3];       // dP/du
	float bit[3];       // -dP/dv (glTF normal maps: green points up the image)
} c3d_vert;

typedef struct c3d_part {
	int first, count;   // range in the vertex array
	int tex;            // base colour texture (index into texture paths), -1 = none
	int tex_normal;     // normal map, -1 = none
	int tex_mr;         // metal (B) / roughness (G), -1 = none
	float color[4];     // glTF baseColorFactor
	float metallic, roughness;
	int is_screen;      // the HUD screen surfaces
} c3d_part;

typedef struct c3d_vec3 { float x, y, z; } c3d_vec3;

typedef struct c3d_settings {
	c3d_vec3 front_rotation, front_offset, front_scale;
	c3d_vec3 back_rotation,  back_offset,  back_scale;
	float min_light;        // lowest light level the model is drawn at (0..1)
	float screen_light;     // brightness of the (still blank) screen surfaces
	float fov;              // horizontal FOV (degrees) the cockpit is drawn with, like the raytracer's "fov"
	float vertical_offset;  // raytracer's 3D cockpit view shift, fraction of screen height
	float key_light;        // strength of the light from the canopy, relative to the room light
	float hud_brightness;   // brightness of the gauges on the screens
} c3d_settings;

// Defaults: RETHINK's approved layout for DMAX's cockpit model (assets/cockpit_prototype.gltf +
// hehcockpit.bin + salad_cockpit_textures), the D2x3 cockpit_3d.cfg of 2026-12-01.
static const c3d_settings c3d_defaults = {
	{ 0.242f, -COCKPIT3D_PI, 0.000f }, { 0.000f, -0.076f, -1.389f },    { 1.320f, 0.966f, 0.487f },
	{-0.196f, -COCKPIT3D_PI, 0.000f }, { 0.000f, -0.760f, -5.124992f }, { 1.000f, 1.040f, 0.883f },
	0.35f,
	0.60f,
	120.0f,           // the raytracer's fov (render_settings.vars)
	1.0f / 6.0f,      // RT_RaytraceSetVerticalOffset() for CM_MODEL_3D
	0.8f,
	1.0f,
};

static c3d_settings c3d_cfg;
static int c3d_cfg_loaded;

static int c3d_load_state;      // 0 = not tried, 1 = loaded, -1 = failed
static c3d_vert *c3d_verts;
static int c3d_num_verts;
static c3d_part *c3d_parts;
static int c3d_num_parts;
static char c3d_tex_path[COCKPIT3D_MAX_TEX][256];
static int c3d_num_tex;

static int c3d_gl_ready;
static GLuint c3d_vbo;
static GLuint c3d_gltex[COCKPIT3D_MAX_TEX];

// HUD texture the gauges are drawn into (see cockpit3d_hud_begin)
#define C3D_HUD_SIZE 1024
static GLuint c3d_hud_tex, c3d_hud_fbo, c3d_hud_depth;
static GLint c3d_saved_fbo, c3d_saved_viewport[4];

// Material shader
#define C3D_ATTR_TAN 6
#define C3D_ATTR_BIT 7
static GLuint c3d_prog;
static GLint c3d_u_base, c3d_u_norm, c3d_u_mr, c3d_u_hud;
static GLint c3d_u_has_base, c3d_u_has_norm, c3d_u_has_mr, c3d_u_screen;
static GLint c3d_u_color, c3d_u_metal, c3d_u_rough, c3d_u_ambient, c3d_u_key, c3d_u_keydir, c3d_u_hud_gain;
static GLint c3d_u_nl, c3d_u_lp, c3d_u_lc, c3d_u_env, c3d_u_has_env;
static GLint c3d_u_cloak, c3d_u_time, c3d_u_cloak_col, c3d_u_bubble;
#define C3D_MAX_LIGHTS 16   // the nearest/strongest of the view's moving lights light the cockpit

// ---------------------------------------------------------------------------
// File access through PhysFS, so the assets are found next to the game the
// same way every other data file is.

static void *c3d_read_file(const char *path, size_t *size_out)
{
	PHYSFS_file *f = PHYSFSX_openReadBuffered(path);
	PHYSFS_sint64 len;
	void *buf;

	if (!f)
		return NULL;
	len = PHYSFS_fileLength(f);
	if (len <= 0) {
		PHYSFS_close(f);
		return NULL;
	}
	buf = malloc((size_t)len);
	if (buf && PHYSFS_read(f, buf, 1, (PHYSFS_uint32)len) != len) {
		free(buf);
		buf = NULL;
	}
	PHYSFS_close(f);
	if (buf && size_out)
		*size_out = (size_t)len;
	return buf;
}

static cgltf_result c3d_cgltf_read(const struct cgltf_memory_options *mo, const struct cgltf_file_options *fo,
                                   const char *path, cgltf_size *size, void **data)
{
	size_t sz = 0;
	void *buf = c3d_read_file(path, &sz);
	(void)mo; (void)fo;
	if (!buf)
		return cgltf_result_file_not_found;
	*size = sz;
	*data = buf;
	return cgltf_result_success;
}

static void c3d_cgltf_release(const struct cgltf_memory_options *mo, const struct cgltf_file_options *fo, void *data)
{
	(void)mo; (void)fo;
	free(data);
}

static float c3d_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

// ---------------------------------------------------------------------------
// Small row-major 4x4 helpers (column vectors, same layout as RT_Mat4).

typedef struct c3d_mat4 { float m[4][4]; } c3d_mat4;

static c3d_mat4 c3d_identity(void)
{
	c3d_mat4 r;
	int i, j;
	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++)
			r.m[i][j] = (i == j) ? 1.0f : 0.0f;
	return r;
}

static c3d_mat4 c3d_mul(c3d_mat4 a, c3d_mat4 b)
{
	c3d_mat4 r;
	int i, j, k;
	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++) {
			float s = 0;
			for (k = 0; k < 4; k++)
				s += a.m[i][k] * b.m[k][j];
			r.m[i][j] = s;
		}
	return r;
}

static c3d_mat4 c3d_translate(c3d_vec3 t)
{
	c3d_mat4 r = c3d_identity();
	r.m[0][3] = t.x; r.m[1][3] = t.y; r.m[2][3] = t.z;
	return r;
}

static c3d_mat4 c3d_scale(c3d_vec3 s)
{
	c3d_mat4 r = c3d_identity();
	r.m[0][0] = s.x; r.m[1][1] = s.y; r.m[2][2] = s.z;
	return r;
}

static c3d_mat4 c3d_rot_x(float a)
{
	c3d_mat4 r = c3d_identity();
	float c = cosf(a), s = sinf(a);
	r.m[1][1] = c; r.m[1][2] = -s;
	r.m[2][1] = s; r.m[2][2] = c;
	return r;
}

static c3d_mat4 c3d_rot_y(float a)
{
	c3d_mat4 r = c3d_identity();
	float c = cosf(a), s = sinf(a);
	r.m[0][0] = c;  r.m[0][2] = s;
	r.m[2][0] = -s; r.m[2][2] = c;
	return r;
}

static c3d_mat4 c3d_rot_z(float a)
{
	c3d_mat4 r = c3d_identity();
	float c = cosf(a), s = sinf(a);
	r.m[0][0] = c;  r.m[0][1] = s;
	r.m[1][0] = -s; r.m[1][1] = c;
	return r;
}

// ---------------------------------------------------------------------------
// cockpit_3d.cfg: "key = x, y, z" lines, the same format the raytracer writes,
// so a raytracer cockpit_3d.cfg can be copied over as a starting point.

static int c3d_parse_vec3(const char *s, c3d_vec3 *out)
{
	return sscanf(s, " %f , %f , %f", &out->x, &out->y, &out->z) == 3;
}

static void c3d_write_config(void)
{
	PHYSFS_file *f = PHYSFSX_openWriteBuffered(COCKPIT3D_CFG);
	if (!f)
		return;
	PHYSFSX_printf(f, "# 3D cockpit placement. Edit, then press F3 to cycle back to the 3D cockpit to see changes.\n");
	PHYSFSX_printf(f, "front_cockpit_rotation = %f, %f, %f\n", c3d_cfg.front_rotation.x, c3d_cfg.front_rotation.y, c3d_cfg.front_rotation.z);
	PHYSFSX_printf(f, "front_cockpit_offset = %f, %f, %f\n", c3d_cfg.front_offset.x, c3d_cfg.front_offset.y, c3d_cfg.front_offset.z);
	PHYSFSX_printf(f, "front_cockpit_scale = %f, %f, %f\n", c3d_cfg.front_scale.x, c3d_cfg.front_scale.y, c3d_cfg.front_scale.z);
	PHYSFSX_printf(f, "back_cockpit_rotation = %f, %f, %f\n", c3d_cfg.back_rotation.x, c3d_cfg.back_rotation.y, c3d_cfg.back_rotation.z);
	PHYSFSX_printf(f, "back_cockpit_offset = %f, %f, %f\n", c3d_cfg.back_offset.x, c3d_cfg.back_offset.y, c3d_cfg.back_offset.z);
	PHYSFSX_printf(f, "back_cockpit_scale = %f, %f, %f\n", c3d_cfg.back_scale.x, c3d_cfg.back_scale.y, c3d_cfg.back_scale.z);
	PHYSFSX_printf(f, "gl_min_light = %f\n", c3d_cfg.min_light);
	PHYSFSX_printf(f, "gl_key_light = %f\n", c3d_cfg.key_light);
	PHYSFSX_printf(f, "gl_hud_brightness = %f\n", c3d_cfg.hud_brightness);
	PHYSFSX_printf(f, "gl_cockpit_fov = %f\n", c3d_cfg.fov);
	PHYSFSX_printf(f, "gl_vertical_offset = %f\n", c3d_cfg.vertical_offset);
	PHYSFS_close(f);
}

void cockpit3d_reload_config(void)
{
	size_t size = 0;
	char *text, *orig, *line, *next;
	int found_any = 0;

	c3d_cfg = c3d_defaults;
	c3d_cfg_loaded = 1;

	text = (char *)c3d_read_file(COCKPIT3D_CFG, &size);
	if (!text) {
		c3d_write_config();
		return;
	}
	text = (char *)realloc(text, size + 1);
	if (!text)
		return;
	text[size] = 0;
	orig = (char *)malloc(size + 1);
	if (!orig) {
		free(text);
		return;
	}
	memcpy(orig, text, size + 1);   // parsing below cuts text up

	for (line = text; line && *line; line = next) {
		char *eq, *key, *val, *end;
		next = strpbrk(line, "\r\n");
		if (next) {
			*next++ = 0;
			while (*next == '\r' || *next == '\n')
				next++;
		}
		while (*line == ' ' || *line == '\t')
			line++;
		if (*line == '#' || !(eq = strchr(line, '=')))
			continue;
		*eq = 0;
		key = line;
		val = eq + 1;
		end = eq;
		while (end > key && (end[-1] == ' ' || end[-1] == '\t'))
			*--end = 0;
		if ((end = strchr(val, '#')) != NULL)
			*end = 0;
		while (*val == ' ' || *val == '\t' || *val == '"')
			val++;

		if      (!strcmp(key, "front_cockpit_rotation")) found_any |= c3d_parse_vec3(val, &c3d_cfg.front_rotation);
		else if (!strcmp(key, "front_cockpit_offset"))   found_any |= c3d_parse_vec3(val, &c3d_cfg.front_offset);
		else if (!strcmp(key, "front_cockpit_scale"))    found_any |= c3d_parse_vec3(val, &c3d_cfg.front_scale);
		else if (!strcmp(key, "back_cockpit_rotation"))  found_any |= c3d_parse_vec3(val, &c3d_cfg.back_rotation);
		else if (!strcmp(key, "back_cockpit_offset"))    found_any |= c3d_parse_vec3(val, &c3d_cfg.back_offset);
		else if (!strcmp(key, "back_cockpit_scale"))     found_any |= c3d_parse_vec3(val, &c3d_cfg.back_scale);
		else if (!strcmp(key, "gl_min_light"))           c3d_cfg.min_light = (float)atof(val);
		else if (!strcmp(key, "gl_screen_light"))        c3d_cfg.screen_light = (float)atof(val);
		else if (!strcmp(key, "gl_cockpit_fov"))         c3d_cfg.fov = (float)atof(val);
		else if (!strcmp(key, "gl_vertical_offset"))     c3d_cfg.vertical_offset = (float)atof(val);
		else if (!strcmp(key, "gl_key_light"))           c3d_cfg.key_light = (float)atof(val);
		else if (!strcmp(key, "gl_hud_brightness"))      c3d_cfg.hud_brightness = (float)atof(val);
	}

	// A cockpit_3d.cfg copied from the raytracer has no gl_ keys: add them so
	// they can be edited. The original lines are kept as they were.
	if (!strstr(orig, "gl_min_light") || !strstr(orig, "gl_key_light") || !strstr(orig, "gl_hud_brightness") ||
	    !strstr(orig, "gl_cockpit_fov") || !strstr(orig, "gl_vertical_offset")) {
		PHYSFS_file *f = PHYSFSX_openWriteBuffered(COCKPIT3D_CFG);
		if (f) {
			size_t len = strlen(orig);
			PHYSFS_write(f, orig, 1, (PHYSFS_uint32)len);
			if (len && orig[len - 1] != '\n')
				PHYSFSX_printf(f, "\n");
			if (!strstr(orig, "gl_min_light"))       PHYSFSX_printf(f, "gl_min_light = %f\n", c3d_cfg.min_light);
			if (!strstr(orig, "gl_key_light"))       PHYSFSX_printf(f, "gl_key_light = %f\n", c3d_cfg.key_light);
			if (!strstr(orig, "gl_hud_brightness"))  PHYSFSX_printf(f, "gl_hud_brightness = %f\n", c3d_cfg.hud_brightness);
			if (!strstr(orig, "gl_cockpit_fov"))     PHYSFSX_printf(f, "gl_cockpit_fov = %f\n", c3d_cfg.fov);
			if (!strstr(orig, "gl_vertical_offset")) PHYSFSX_printf(f, "gl_vertical_offset = %f\n", c3d_cfg.vertical_offset);
			PHYSFS_close(f);
		}
	}
	free(orig);
	free(text);

	if (!found_any)
		con_printf(CON_NORMAL, "3D cockpit: %s has no placement values, using defaults\n", COCKPIT3D_CFG);
}

// ---------------------------------------------------------------------------
// Model loading (CPU side). Vertices are baked into cockpit space, i.e. with
// the glTF root mirror and every node transform already applied.

static int c3d_find_or_add_texture(cgltf_data *data, cgltf_texture *t)
{
	int i;
	const char *uri;
	char path[256];

	if (!t || !t->image || !t->image->uri)
		return -1;
	uri = t->image->uri;
	snprintf(path, sizeof(path), "%s%s", COCKPIT3D_DIR, uri);
	for (i = 0; i < c3d_num_tex; i++)
		if (!strcmp(c3d_tex_path[i], path))
			return i;
	if (c3d_num_tex >= COCKPIT3D_MAX_TEX)
		return -1;
	(void)data;
	strncpy(c3d_tex_path[c3d_num_tex], path, sizeof(c3d_tex_path[0]) - 1);
	c3d_tex_path[c3d_num_tex][sizeof(c3d_tex_path[0]) - 1] = 0;
	return c3d_num_tex++;
}

static void c3d_normalize(float *v)
{
	float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (l > 1e-12f) {
		v[0] /= l; v[1] /= l; v[2] /= l;
	} else {
		v[0] = 0; v[1] = 0; v[2] = 1;
	}
}

// Per-triangle tangent frames from positions and UVs, made orthogonal to each
// vertex normal. Vertices are an unshared triangle list.
static void c3d_compute_tangents(c3d_vert *v, int count)
{
	int t, k, i;
	for (t = 0; t + 2 < count; t += 3) {
		c3d_vert *a = &v[t], *b = &v[t + 1], *c = &v[t + 2];
		float e1[3], e2[3], T[3], B[3];
		float du1 = b->uv[0] - a->uv[0], dv1 = b->uv[1] - a->uv[1];
		float du2 = c->uv[0] - a->uv[0], dv2 = c->uv[1] - a->uv[1];
		float det = du1 * dv2 - du2 * dv1;
		for (i = 0; i < 3; i++) {
			e1[i] = b->pos[i] - a->pos[i];
			e2[i] = c->pos[i] - a->pos[i];
		}
		if (fabsf(det) > 1e-12f) {
			float r = 1.0f / det;
			for (i = 0; i < 3; i++) {
				T[i] = (e1[i] * dv2 - e2[i] * dv1) * r;      // dP/du
				B[i] = -(e2[i] * du1 - e1[i] * du2) * r;     // -dP/dv
			}
		} else {
			T[0] = 1; T[1] = 0; T[2] = 0;
			B[0] = 0; B[1] = 1; B[2] = 0;
		}
		for (k = 0; k < 3; k++) {
			c3d_vert *p = &v[t + k];
			const float *n = p->nrm;
			float dt = T[0] * n[0] + T[1] * n[1] + T[2] * n[2];
			float db = B[0] * n[0] + B[1] * n[1] + B[2] * n[2];
			for (i = 0; i < 3; i++) {
				p->tan[i] = T[i] - n[i] * dt;
				p->bit[i] = B[i] - n[i] * db;
			}
			c3d_normalize(p->tan);
			c3d_normalize(p->bit);
		}
	}
}

static int c3d_load_model(void)
{
	cgltf_options options;
	cgltf_data *data = NULL;
	cgltf_result res;
	size_t n, p, total = 0, num_parts = 0;
	int vi = 0, pi = 0;

	memset(&options, 0, sizeof(options));
	options.file.read = c3d_cgltf_read;
	options.file.release = c3d_cgltf_release;

	res = cgltf_parse_file(&options, COCKPIT3D_GLTF, &data);
	if (res != cgltf_result_success) {
		con_printf(CON_URGENT, "3D cockpit: cannot read %s (error %d). 3D cockpit disabled.\n", COCKPIT3D_GLTF, (int)res);
		return 0;
	}
	res = cgltf_load_buffers(&options, data, COCKPIT3D_GLTF);
	if (res != cgltf_result_success) {
		con_printf(CON_URGENT, "3D cockpit: cannot read the model's .bin (error %d). 3D cockpit disabled.\n", (int)res);
		cgltf_free(data);
		return 0;
	}

	// Count triangles' vertices and parts first.
	for (n = 0; n < data->nodes_count; n++) {
		cgltf_mesh *mesh = data->nodes[n].mesh;
		if (!mesh)
			continue;
		for (p = 0; p < mesh->primitives_count; p++) {
			cgltf_primitive *prim = &mesh->primitives[p];
			if (prim->type != cgltf_primitive_type_triangles)
				continue;
			total += prim->indices ? prim->indices->count : 0;
			num_parts++;
		}
	}
	if (!total) {
		con_printf(CON_URGENT, "3D cockpit: %s has no triangles. 3D cockpit disabled.\n", COCKPIT3D_GLTF);
		cgltf_free(data);
		return 0;
	}

	c3d_verts = (c3d_vert *)calloc(total, sizeof(c3d_vert));
	c3d_parts = (c3d_part *)calloc(num_parts, sizeof(c3d_part));
	if (!c3d_verts || !c3d_parts) {
		cgltf_free(data);
		return 0;
	}

	for (n = 0; n < data->nodes_count; n++) {
		cgltf_node *node = &data->nodes[n];
		cgltf_mesh *mesh = node->mesh;
		float w[16];

		if (!mesh)
			continue;
		cgltf_node_transform_world(node, w); // column-major

		for (p = 0; p < mesh->primitives_count; p++) {
			cgltf_primitive *prim = &mesh->primitives[p];
			cgltf_accessor *apos = NULL, *auv = NULL, *anrm = NULL;
			c3d_part *part;
			size_t a, k;

			if (prim->type != cgltf_primitive_type_triangles || !prim->indices)
				continue;
			for (a = 0; a < prim->attributes_count; a++) {
				if (prim->attributes[a].type == cgltf_attribute_type_position)
					apos = prim->attributes[a].data;
				else if (prim->attributes[a].type == cgltf_attribute_type_texcoord && prim->attributes[a].index == 0)
					auv = prim->attributes[a].data;
				else if (prim->attributes[a].type == cgltf_attribute_type_normal)
					anrm = prim->attributes[a].data;
			}
			if (!apos)
				continue;

			part = &c3d_parts[pi++];
			part->first = vi;
			part->tex = part->tex_normal = part->tex_mr = -1;
			part->color[0] = part->color[1] = part->color[2] = part->color[3] = 1.0f;
			part->metallic = 1.0f;
			part->roughness = 1.0f;
			if (prim->material) {
				cgltf_material *mat = prim->material;
				if (mat->has_pbr_metallic_roughness) {
					memcpy(part->color, mat->pbr_metallic_roughness.base_color_factor, sizeof(part->color));
					part->metallic = mat->pbr_metallic_roughness.metallic_factor;
					part->roughness = mat->pbr_metallic_roughness.roughness_factor;
					part->tex = c3d_find_or_add_texture(data, mat->pbr_metallic_roughness.base_color_texture.texture);
					part->tex_mr = c3d_find_or_add_texture(data, mat->pbr_metallic_roughness.metallic_roughness_texture.texture);
				}
				part->tex_normal = c3d_find_or_add_texture(data, mat->normal_texture.texture);
				// The raytracer replaces this material with its cockpit HUD
				// (black, gauges emissive): RT_InitglTFModels()
				if (mat->name && !strcmp(mat->name, "Screens_and_keycard_buttons"))
					part->is_screen = 1;
			}

			for (k = 0; k < prim->indices->count; k++) {
				cgltf_size idx = cgltf_accessor_read_index(prim->indices, k);
				float lp[3] = { 0, 0, 0 }, uv[2] = { 0, 0 }, ln[3] = { 0, 0, 1 };
				c3d_vert *v = &c3d_verts[vi++];

				cgltf_accessor_read_float(apos, idx, lp, 3);
				if (auv)
					cgltf_accessor_read_float(auv, idx, uv, 2);
				if (anrm)
					cgltf_accessor_read_float(anrm, idx, ln, 3);

				// node world transform, then the raytracer's root mirror on X
				v->pos[0] = -(w[0] * lp[0] + w[4] * lp[1] + w[8]  * lp[2] + w[12]);
				v->pos[1] =   w[1] * lp[0] + w[5] * lp[1] + w[9]  * lp[2] + w[13];
				v->pos[2] =   w[2] * lp[0] + w[6] * lp[1] + w[10] * lp[2] + w[14];
				v->uv[0] = uv[0];
				v->uv[1] = uv[1];
				// node transforms here are rotation + uniform scale, so the
				// normal goes through the same 3x3 (renormalised below)
				v->nrm[0] = -(w[0] * ln[0] + w[4] * ln[1] + w[8]  * ln[2]);
				v->nrm[1] =   w[1] * ln[0] + w[5] * ln[1] + w[9]  * ln[2];
				v->nrm[2] =   w[2] * ln[0] + w[6] * ln[1] + w[10] * ln[2];
				c3d_normalize(v->nrm);
			}
			part->count = vi - part->first;
			c3d_compute_tangents(&c3d_verts[part->first], part->count);
		}
	}

	c3d_num_verts = vi;
	c3d_num_parts = pi;
	cgltf_free(data);

	con_printf(CON_VERBOSE, "3D cockpit: loaded %d triangles in %d parts, %d textures\n", c3d_num_verts / 3, c3d_num_parts, c3d_num_tex);
	return 1;
}

int cockpit3d_available(void)
{
	if (!c3d_load_state)
		c3d_load_state = c3d_load_model() ? 1 : -1;
	if (!c3d_cfg_loaded)
		cockpit3d_reload_config();
	return c3d_load_state == 1;
}

int cockpit3d_view_height(int screen_height)
{
	float off;
	if (!c3d_cfg_loaded)
		cockpit3d_reload_config();
	off = c3d_clampf(c3d_cfg.vertical_offset, 0.0f, 0.25f);
	return (int)(screen_height * (1.0f - 2.0f * off) + 0.5f);
}

fix cockpit3d_world_zoom(void)
{
	// The world view follows the Graphics menu FOV slider (GameCfg.FOV,
	// horizontal degrees). The cockpit model keeps its own fixed projection
	// (gl_cockpit_fov in cockpit3d_draw), so moving the slider widens or
	// narrows the world outside the canopy without changing the cockpit.
	// The game's projection gives tan(hfov/2) = zoom / Window_scale.x for
	// both zoom-in (<1) and zoom-out (>1), so solve for zoom.
	float hfov, zoom;
	if (!c3d_cfg_loaded)
		cockpit3d_reload_config();
	hfov = c3d_clampf((float)game_fov(), 30.0f, 170.0f) * (COCKPIT3D_PI / 180.0f);
	zoom = f2fl(Window_scale.x) * tanf(hfov * 0.5f);
	if (zoom <= 0.01f)
		zoom = 0.01f;
	return fl2f(zoom);
}

// ---------------------------------------------------------------------------
// GL side

static GLuint c3d_upload_texture(const char *path)
{
	size_t size = 0;
	unsigned char *file = (unsigned char *)c3d_read_file(path, &size);
	unsigned char *pixels;
	int w, h, comp;
	GLuint tex = 0;

	if (!file) {
		con_printf(CON_URGENT, "3D cockpit: missing texture %s\n", path);
		return 0;
	}
	pixels = stbi_load_from_memory(file, (int)size, &w, &h, &comp, 4);
	free(file);
	if (!pixels) {
		con_printf(CON_URGENT, "3D cockpit: cannot decode %s\n", path);
		return 0;
	}

	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	if (glGenerateMipmap) {
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glGenerateMipmap(GL_TEXTURE_2D);
		ogl_fx_texture_aniso();
	} else
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	stbi_image_free(pixels);
	return tex;
}

// ---------------------------------------------------------------------------
// Material shader (GLSL 3.30 core; the matrices and the vertex, normal and
// texcoord arrays come from the game's GL layer, ogl_gx). Base colour x metal/roughness, normal mapped, lit by the
// room light (ambient) and a key light coming in through the canopy.

static const char *c3d_vs_src =
	GX_GLSL_VERSION
	"layout(location = 0) in vec4 gx_Vertex;\n"
	"layout(location = 2) in vec4 gx_MultiTexCoord0;\n"
	"layout(location = 4) in vec3 gx_Normal;\n"
	"in vec3 a_tan;\n"
	"in vec3 a_bit;\n"
	"uniform mat4 gx_ModelView, gx_Projection;\n"
	"uniform mat3 gx_NormalMatrix;\n"
	"out vec2 v_uv;\n"
	"out vec3 v_pos, v_n, v_t, v_b;\n"
	"void main() {\n"
	"	vec4 ep = gx_ModelView * gx_Vertex;\n"
	"	mat3 mv = mat3(gx_ModelView);\n"
	"	v_pos = ep.xyz;\n"
	"	v_n = gx_NormalMatrix * gx_Normal;\n"
	"	v_t = mv * a_tan;\n"
	"	v_b = mv * a_bit;\n"
	"	v_uv = gx_MultiTexCoord0.xy;\n"
	"	gl_Position = gx_Projection * ep;\n"
	"}\n";

static const char *c3d_fs_src =
	GX_GLSL_VERSION
	"uniform sampler2D u_base, u_norm, u_mr, u_hud;\n"
	"uniform int u_has_base, u_has_norm, u_has_mr, u_screen;\n"
	"uniform vec4 u_color;\n"
	"uniform float u_metal, u_rough, u_hud_gain;\n"
	"uniform vec3 u_ambient, u_key, u_keydir;\n"
	/* the moving lights around the ship (shots, explosions, flares...), in eye space: */
	/* xyz position, w radius (0 = none), rgb colour (already dimmed when the hull is in the way), a range */
	"uniform int u_nl;\n"
	"uniform vec4 u_lp[16], u_lc[16];\n"
	/* the view drawn so far, small and blurred: what the cockpit reflects, and the colour of the room */
	"uniform sampler2D u_env;\n"
	"uniform int u_has_env;\n"
	/* cloaked: 0 = solid, 1 = see-through (hull 50%, screens 70%) with a shimmer; u_time in seconds */
	"uniform float u_cloak, u_time;\n"
	"uniform vec3 u_cloak_col;\n"
	"uniform vec3 u_bubble;\n"   /* your invulnerability bubble's light round the cockpit (0 = none) */   /* the cloak pickup's colour, brightest channel 1 */
	"in vec2 v_uv;\n"
	"in vec3 v_pos, v_n, v_t, v_b;\n"
	"out vec4 gx_FragColor;\n"
	"void main() {\n"
	"	if (u_screen != 0) {\n"
	"		// HUD texture is rendered upside down relative to glTF UVs\n"
	"		vec3 h = texture(u_hud, vec2(v_uv.x, 1.0 - v_uv.y)).rgb * u_hud_gain;\n"
	"		/* cloaked: the screens fade with the hull, but less (70%) so the gauges stay readable */\n"
	"		h = mix(h, h * (0.6 + 0.6 * u_cloak_col), 0.25 * u_cloak);\n"
	"		gx_FragColor = vec4(h, mix(1.0, 0.70, u_cloak));\n"
	"		return;\n"
	"	}\n"
	"	vec4 base = u_color;\n"
	"	if (u_has_base != 0) base *= texture(u_base, v_uv);\n"
	"	float metal = u_metal, rough = u_rough;\n"
	"	if (u_has_mr != 0) { vec4 mr = texture(u_mr, v_uv); rough *= mr.g; metal *= mr.b; }\n"
	"	vec3 N = normalize(v_n);\n"
	"	vec3 V = normalize(-v_pos);\n"
	"	if (dot(N, V) < 0.0) N = -N;\n"
	"	vec3 Ng = N;\n"   /* the surface without its normal-map detail */
	"	if (u_has_norm != 0) {\n"
	"		vec3 tn = texture(u_norm, v_uv).xyz * 2.0 - 1.0;\n"
	"		vec3 T = normalize(v_t - N * dot(N, v_t));\n"
	"		vec3 B = normalize(v_b - N * dot(N, v_b));\n"
	"		N = normalize(tn.x * T + tn.y * B + tn.z * N);\n"
	"	}\n"
	"	vec3 L = normalize(u_keydir);\n"
	"	vec3 H = normalize(L + V);\n"
	"	float ndl = max(dot(N, L), 0.0);\n"
	"	float r2 = max(rough * rough, 0.02);\n"
	"	float shin = clamp(2.0 / (r2 * r2) - 2.0, 1.0, 512.0);\n"
	"	float spec = pow(max(dot(N, H), 0.0), shin) * (shin + 8.0) / 25.1327;\n"
	"	vec3 F0 = mix(vec3(0.04), base.rgb, metal);\n"
	"	vec3 diff = base.rgb * (1.0 - metal);\n"
	"	vec3 env = F0 * (1.0 - 0.6 * rough);\n"   /* stand-in for reflections */
	"	vec3 amb = u_ambient;\n"
	"	if (u_has_env != 0) {\n"
	/* the room's colour tints the light around the cockpit (a red lava room, a blue ice cave) */
	"		vec3 avg = textureLod(u_env, vec2(0.5, 0.6), 20.0).rgb;\n"
	"		float al = dot(avg, vec3(0.2126, 0.7152, 0.0722));\n"
	"		if (al > 0.002) amb *= mix(vec3(1.0), clamp(avg / al, 0.0, 2.5), 0.35);\n"
	/* reflections: the view in the reflected direction, blurrier the rougher the surface, */
	/* what's behind (not on screen) reflects as the room's average colour */
	"		vec3 R = reflect(-V, N);\n"
	"		vec2 ruv = clamp(vec2(0.5) + 0.5 * R.xy / (abs(R.z) + 0.6), vec2(0.0), vec2(1.0));\n"
	"		float lod = 2.0 + rough * 4.0;\n"
	"		vec3 seen = mix(textureLod(u_env, ruv, lod).rgb, avg, smoothstep(-0.2, 0.4, R.z));\n"
	"		env = F0 * (1.0 - 0.6 * rough) * min(seen * 1.4, vec3(1.5));\n"
	"	}\n"
	/* Room light that follows the normal map, so grooves and panel lines show from
	   every angle: brighter where the detail tilts up or toward you, darker in the
	   creases. A flat surface gets exactly the old ambient (all terms are 0 or 1 there). */
	"	float relief = 1.0 + 0.45 * (N.y - Ng.y) + 0.35 * (dot(N, V) - dot(Ng, V));\n"
	"	relief *= mix(0.55, 1.0, clamp(dot(N, Ng), 0.0, 1.0));\n"
	"	relief = max(relief, 0.0);\n"
	"	vec3 col = amb * relief * diff + (u_has_env != 0 ? env : u_ambient * relief * env) + u_key * ndl * (diff + F0 * (spec + 0.35));\n"
	/* the moving lights: lasers, explosions and flares light the cockpit from where they are */
	"	for (int i = 0; i < u_nl; i++) {\n"
	"		vec3 d = u_lp[i].xyz - v_pos;\n"
	"		float dist = length(d), range = u_lc[i].w;\n"
	"		if (dist >= range) continue;\n"
	"		float k = (1.0 - smoothstep(0.7 * range, range, dist)) / max(dist, 4.0);\n"
	"		if (u_lp[i].w > 0.0) {\n"
	"			if (dist >= u_lp[i].w) continue;\n"
	"			float f = 1.0 - dist * dist / (u_lp[i].w * u_lp[i].w);\n"
	"			k *= f * f;\n"
	"		}\n"
	"		vec3 Ld = d / max(dist, 1e-4);\n"
	"		float nl = max(dot(N, Ld), 0.0);\n"
	"		float sp = pow(max(dot(N, normalize(Ld + V)), 0.0), shin) * (shin + 8.0) / 25.1327;\n"
	"		col += u_lc[i].rgb * (k * nl) * (diff + F0 * (sp + 0.35));\n"
	"	}\n"
	/* Cloaked: the hull turns to glass. 50% visible, more toward the edges that face
	   sideways (so its shape still reads), tinted cool, with ripples of light running
	   across it. The ripples follow the view direction, so they don't depend on the
	   model's size. */
	/* Invulnerable: the bubble round the ship lights the cockpit from all around (glancing
	   surfaces catch the most), and the hull shimmers like the cloak's, but solid and in the
	   invulnerability colours: ripples of navy blue running into silver, brighter toward the
	   edges that face sideways. */
	"	if (u_bubble.r + u_bubble.g + u_bubble.b > 0.0) {\n"
	"		float around = 0.55 + 0.45 * (1.0 - abs(dot(Ng, V)));\n"
	"		col += u_bubble * (diff * 0.35 * around + F0 * 0.4);\n"
	"		float k = clamp(dot(u_bubble, vec3(0.3333)) * 7.0, 0.0, 1.0);\n"
	"		float fres = pow(1.0 - clamp(abs(dot(Ng, V)), 0.0, 1.0), 2.0);\n"
	"		vec3 dir = normalize(v_pos);\n"
	"		float w1 = sin(dir.x * 23.0 + dir.y * 9.0 - u_time * 3.3);\n"
	"		float w2 = sin(dir.y * 19.0 - dir.x * 7.0 + u_time * 2.1 + w1 * 0.8);\n"
	"		float rip = pow(clamp(0.5 + 0.25 * (w1 + w2), 0.0, 1.0), 3.0);\n"
	"		vec3 navy = vec3(0.05, 0.12, 1.0), silver = vec3(0.80, 0.85, 0.95);\n"
	"		vec3 deep = vec3(0.012, 0.035, 0.40);\n"   /* the shimmer's blue: a dark navy */
	"		col = mix(col, col * (0.6 + 0.6 * navy), 0.3 * k);\n"
	"		col += mix(deep, silver, rip) * (0.04 + 0.35 * fres + 0.30 * rip * (0.3 + fres)) * k;\n"
	"	}\n"
	"	float alpha = 1.0;\n"
	"	if (u_cloak > 0.0) {\n"
	"		float fres = pow(1.0 - clamp(abs(dot(Ng, V)), 0.0, 1.0), 2.0);\n"
	"		vec3 dir = normalize(v_pos);\n"
	"		float w1 = sin(dir.x * 23.0 + dir.y * 9.0 - u_time * 3.3);\n"
	"		float w2 = sin(dir.y * 19.0 - dir.x * 7.0 + u_time * 2.1 + w1 * 0.8);\n"
	"		float rip = pow(clamp(0.5 + 0.25 * (w1 + w2), 0.0, 1.0), 3.0);\n"
	"		col = mix(col, col * (0.6 + 0.6 * u_cloak_col), 0.5 * u_cloak);\n"
	"		col += u_cloak_col * (0.04 + 0.35 * fres + 0.30 * rip * (0.3 + fres)) * u_cloak;\n"
	"		alpha = clamp(mix(1.0, 0.50, u_cloak) + 0.25 * fres * u_cloak, 0.0, 1.0);\n"
	"	}\n"
	"	gx_FragColor = vec4(col, alpha);\n"
	"}\n";

static GLuint c3d_compile(GLenum type, const char *src)
{
	GLuint sh = glCreateShader(type);
	GLint ok = 0;
	glShaderSource(sh, 1, &src, NULL);
	glCompileShader(sh);
	glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[1024];
		glGetShaderInfoLog(sh, sizeof(log), NULL, log);
		con_printf(CON_URGENT, "3D cockpit: shader compile failed, using simple shading: %s\n", log);
		glDeleteShader(sh);
		return 0;
	}
	return sh;
}

static void c3d_build_program(void)
{
	GLuint vs, fs;
	GLint ok = 0;

	if (!glCreateShader || !glCreateProgram || !glVertexAttribPointer)
		return;
	vs = c3d_compile(GL_VERTEX_SHADER, c3d_vs_src);
	fs = c3d_compile(GL_FRAGMENT_SHADER, c3d_fs_src);
	if (!vs || !fs) {
		if (vs) glDeleteShader(vs);
		if (fs) glDeleteShader(fs);
		return;
	}
	c3d_prog = glCreateProgram();
	glAttachShader(c3d_prog, vs);
	glAttachShader(c3d_prog, fs);
	glBindAttribLocation(c3d_prog, C3D_ATTR_TAN, "a_tan");
	glBindAttribLocation(c3d_prog, C3D_ATTR_BIT, "a_bit");
	glLinkProgram(c3d_prog);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glGetProgramiv(c3d_prog, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[1024];
		glGetProgramInfoLog(c3d_prog, sizeof(log), NULL, log);
		con_printf(CON_URGENT, "3D cockpit: shader link failed, using simple shading: %s\n", log);
		glDeleteProgram(c3d_prog);
		c3d_prog = 0;
		return;
	}
	c3d_u_base     = glGetUniformLocation(c3d_prog, "u_base");
	c3d_u_norm     = glGetUniformLocation(c3d_prog, "u_norm");
	c3d_u_mr       = glGetUniformLocation(c3d_prog, "u_mr");
	c3d_u_hud      = glGetUniformLocation(c3d_prog, "u_hud");
	c3d_u_has_base = glGetUniformLocation(c3d_prog, "u_has_base");
	c3d_u_has_norm = glGetUniformLocation(c3d_prog, "u_has_norm");
	c3d_u_has_mr   = glGetUniformLocation(c3d_prog, "u_has_mr");
	c3d_u_screen   = glGetUniformLocation(c3d_prog, "u_screen");
	c3d_u_color    = glGetUniformLocation(c3d_prog, "u_color");
	c3d_u_metal    = glGetUniformLocation(c3d_prog, "u_metal");
	c3d_u_rough    = glGetUniformLocation(c3d_prog, "u_rough");
	c3d_u_ambient  = glGetUniformLocation(c3d_prog, "u_ambient");
	c3d_u_key      = glGetUniformLocation(c3d_prog, "u_key");
	c3d_u_keydir   = glGetUniformLocation(c3d_prog, "u_keydir");
	c3d_u_hud_gain = glGetUniformLocation(c3d_prog, "u_hud_gain");
	c3d_u_nl       = glGetUniformLocation(c3d_prog, "u_nl");
	c3d_u_lp       = glGetUniformLocation(c3d_prog, "u_lp");
	c3d_u_lc       = glGetUniformLocation(c3d_prog, "u_lc");
	c3d_u_env      = glGetUniformLocation(c3d_prog, "u_env");
	c3d_u_has_env  = glGetUniformLocation(c3d_prog, "u_has_env");
	c3d_u_cloak    = glGetUniformLocation(c3d_prog, "u_cloak");
	c3d_u_time     = glGetUniformLocation(c3d_prog, "u_time");
	c3d_u_cloak_col = glGetUniformLocation(c3d_prog, "u_cloak_col");
	c3d_u_bubble   = glGetUniformLocation(c3d_prog, "u_bubble");
}

static void c3d_build_hud_target(void)
{
	GLint prev_fbo = 0;

	if (!glGenFramebuffers || !glBindFramebuffer || !glFramebufferTexture2D || !glCheckFramebufferStatus) {
		con_printf(CON_URGENT, "3D cockpit: no framebuffer objects, cockpit screens stay blank\n");
		return;
	}
	glGenTextures(1, &c3d_hud_tex);
	glBindTexture(GL_TEXTURE_2D, c3d_hud_tex);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, C3D_HUD_SIZE, C3D_HUD_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glBindTexture(GL_TEXTURE_2D, 0);

	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
	glGenFramebuffers(1, &c3d_hud_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, c3d_hud_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c3d_hud_tex, 0);
	// Depth for the camera views rendered onto the monitors
	if (glGenRenderbuffers && glBindRenderbuffer && glRenderbufferStorage && glFramebufferRenderbuffer) {
		glGenRenderbuffers(1, &c3d_hud_depth);
		glBindRenderbuffer(GL_RENDERBUFFER, c3d_hud_depth);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, C3D_HUD_SIZE, C3D_HUD_SIZE);
		glBindRenderbuffer(GL_RENDERBUFFER, 0);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, c3d_hud_depth);
	}
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		con_printf(CON_URGENT, "3D cockpit: HUD framebuffer incomplete, cockpit screens stay blank\n");
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
		glDeleteFramebuffers(1, &c3d_hud_fbo);
		glDeleteTextures(1, &c3d_hud_tex);
		if (c3d_hud_depth && glDeleteRenderbuffers)
			glDeleteRenderbuffers(1, &c3d_hud_depth);
		c3d_hud_fbo = c3d_hud_tex = c3d_hud_depth = 0;
		return;
	}
	glClearColor(0, 0, 0, 0);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
}

static void c3d_upload_gl(void)
{
	int i;

	for (i = 0; i < c3d_num_tex; i++)
		c3d_gltex[i] = c3d_upload_texture(c3d_tex_path[i]);

	if (glGenBuffers) {
		glGenBuffers(1, &c3d_vbo);
		glBindBuffer(GL_ARRAY_BUFFER, c3d_vbo);
		glBufferData(GL_ARRAY_BUFFER, c3d_num_verts * sizeof(c3d_vert), c3d_verts, GL_STATIC_DRAW);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
	}
	c3d_build_program();
	c3d_build_hud_target();
	c3d_gl_ready = 1;
}

void cockpit3d_free_gl(void)
{
	int i;

	if (!c3d_gl_ready)
		return;
	for (i = 0; i < c3d_num_tex; i++)
		if (c3d_gltex[i]) {
			glDeleteTextures(1, &c3d_gltex[i]);
			c3d_gltex[i] = 0;
		}
	if (c3d_vbo && glDeleteBuffers)
		glDeleteBuffers(1, &c3d_vbo);
	c3d_vbo = 0;
	if (c3d_prog && glDeleteProgram)
		glDeleteProgram(c3d_prog);
	c3d_prog = 0;
	if (c3d_hud_fbo && glDeleteFramebuffers)
		glDeleteFramebuffers(1, &c3d_hud_fbo);
	c3d_hud_fbo = 0;
	if (c3d_hud_tex)
		glDeleteTextures(1, &c3d_hud_tex);
	c3d_hud_tex = 0;
	if (c3d_hud_depth && glDeleteRenderbuffers)
		glDeleteRenderbuffers(1, &c3d_hud_depth);
	c3d_hud_depth = 0;
	c3d_gl_ready = 0;
}

// ---------------------------------------------------------------------------
// HUD texture: gauges.c draws into it between begin/end with the usual 2D
// routines, the canvas pretending to be 1024x1024 (same as the raytracer).

int cockpit3d_hud_begin_ex(int clear)
{
	if (!cockpit3d_available())
		return 0;
	if (!c3d_gl_ready)
		c3d_upload_gl();
	if (!c3d_hud_fbo)
		return 0;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &c3d_saved_fbo);
	glGetIntegerv(GL_VIEWPORT, c3d_saved_viewport);
	glBindFramebuffer(GL_FRAMEBUFFER, c3d_hud_fbo);
	glViewport(0, 0, C3D_HUD_SIZE, C3D_HUD_SIZE);
	if (clear) {
		glClearColor(0, 0, 0, 0);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	return 1;
}

int cockpit3d_hud_begin(void)
{
	return cockpit3d_hud_begin_ex(1);
}

void cockpit3d_hud_end(void)
{
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)c3d_saved_fbo);
	glViewport(c3d_saved_viewport[0], c3d_saved_viewport[1], c3d_saved_viewport[2], c3d_saved_viewport[3]);
}

// Black overlay in HUD texture pixels with its own alpha. Sets the GL state it
// needs explicitly (and restores it), so it doesn't depend on the renderer's
// cached texture/blend state.
void cockpit3d_hud_fill(float x1, float y1, float x2, float y2, float alpha)
{
	const float xs[4] = { x1, x2, x2, x1 };
	const float ys[4] = { y1, y1, y2, y2 };
	GLfloat verts[8];
	int i;

	if (alpha <= 0.0f)
		return;
	for (i = 0; i < 4; i++) {
		verts[i * 2]     = xs[i] / (float)C3D_HUD_SIZE;
		verts[i * 2 + 1] = 1.0f - ys[i] / (float)C3D_HUD_SIZE;
	}
	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT | GL_TEXTURE_BIT);
	glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
	if (glActiveTexture)
		glActiveTexture(GL_TEXTURE0);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_ALPHA_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glEnableClientState(GL_VERTEX_ARRAY);
	if (glBindBuffer)
		glBindBuffer(GL_ARRAY_BUFFER, 0);
	glColor4f(0, 0, 0, alpha > 1.0f ? 1.0f : alpha);
	glVertexPointer(2, GL_FLOAT, 0, verts);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	glPopClientAttrib();
	glPopAttrib();
}

void cockpit3d_hud_quad(const float x[4], const float y[4])
{
	GLfloat verts[8];
	int i;

	for (i = 0; i < 4; i++) {
		verts[i * 2]     = x[i] / (float)C3D_HUD_SIZE;
		verts[i * 2 + 1] = 1.0f - y[i] / (float)C3D_HUD_SIZE;
	}
	glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
	OGL_DISABLE(TEXTURE_2D);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glEnableClientState(GL_VERTEX_ARRAY);
	if (glBindBuffer)
		glBindBuffer(GL_ARRAY_BUFFER, 0);
	glColor4f(0, 0, 0, 1);
	glVertexPointer(2, GL_FLOAT, 0, verts);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	glPopClientAttrib();
}

// ---------------------------------------------------------------------------

static void c3d_bind_tex(GLenum unit, GLuint tex)
{
	glActiveTexture(unit);
	glBindTexture(GL_TEXTURE_2D, tex);
}

// The view's moving lights (shots, explosions, flares, glowing robots...) into the cockpit
// shader, in its eye space: the strongest few, dimmed where the hull is between them and
// the canopy. The ship's own lights (its glow, its headlight) don't light its inside.
static void c3d_set_lights(const c3d_mat4 *view)
{
	const float (*lp)[4], (*lc)[4], (*ld)[4];
	float pos[C3D_MAX_LIGHTS][4], col[C3D_MAX_LIGHTS][4], score[C3D_MAX_LIGHTS];
	int n = ogl_fx_light_list(&lp, &lc, &ld), i, j, count = 0;
	float sx = f2fl(Viewer->pos.x), sy = f2fl(Viewer->pos.y), sz = f2fl(Viewer->pos.z);

	for (i = 0; i < n; i++)
	{
		float dx = lp[i][0] - sx, dy = lp[i][1] - sy, dz = lp[i][2] - sz;
		float dist = sqrtf(dx * dx + dy * dy + dz * dz), fwd, up, w, s;
		int slot;
		if ((int)(lc[i][3] + 0.5f) == OGL_FX_LIGHT_HEADLIGHT || dist < 0.5f || dist >= lp[i][3])
			continue;
		if (ld[i][3] > 0.0f && dist >= ld[i][3])
			continue;
		// light reaches the inside through the canopy (ahead and above), not through the hull
		fwd = (dx * f2fl(Viewer->orient.fvec.x) + dy * f2fl(Viewer->orient.fvec.y) + dz * f2fl(Viewer->orient.fvec.z)) / dist;
		up = (dx * f2fl(Viewer->orient.uvec.x) + dy * f2fl(Viewer->orient.uvec.y) + dz * f2fl(Viewer->orient.uvec.z)) / dist;
		w = c3d_clampf((0.85f * fwd + 0.5f * up + 0.25f) / 0.6f, 0.0f, 1.0f);
		w = w * w * (3.0f - 2.0f * w);
		if (w < 0.01f)
			continue;
		s = w * (lc[i][0] + lc[i][1] + lc[i][2]) / (dist > 4.0f ? dist : 4.0f);
		if (count < C3D_MAX_LIGHTS)
			slot = count++;
		else
		{
			// full: replace the weakest, if this one matters more
			slot = 0;
			for (j = 1; j < count; j++)
				if (score[j] < score[slot])
					slot = j;
			if (score[slot] >= s)
				continue;
		}
		for (j = 0; j < 3; j++)
			pos[slot][j] = view->m[j][0] * lp[i][0] + view->m[j][1] * lp[i][1] + view->m[j][2] * lp[i][2] + view->m[j][3];
		pos[slot][3] = ld[i][3];
		col[slot][0] = lc[i][0] * w; col[slot][1] = lc[i][1] * w; col[slot][2] = lc[i][2] * w;
		col[slot][3] = lp[i][3];
		score[slot] = s;
	}
	glUniform1i(c3d_u_nl, count);
	if (count)
	{
		glUniform4fv(c3d_u_lp, count, pos[0]);
		glUniform4fv(c3d_u_lc, count, col[0]);
	}
}

// Cloaked (Enhanced Lighting Effects): how see-through the cockpit is, 0 (solid) to 1.
// It fades in and out over half a second (no flicker as the cloak runs out: the game's own
// warning is enough).
static float c3d_cloak_amount(void)
{
	static float amount = 0.0f;
	static fix64 last = 0;
	fix64 dt = GameTime64 - last;
	int cloaked = Viewer == ConsoleObject && Player_num >= 0 && Player_num < MAX_PLAYERS &&
		(Players[Player_num].flags & PLAYER_FLAGS_CLOAKED) && enhanced_lighting_effects_on();
	float step;

	last = GameTime64;
	if (dt < 0 || dt > F1_0 / 4)
		dt = 0; // new level, or the second eye of the same frame
	step = f2fl((fix)dt) * 2.0f;
	amount = cloaked ? (amount + step < 1.0f ? amount + step : 1.0f) : (amount - step > 0.0f ? amount - step : 0.0f);
	return amount;
}

extern int g3_scale_override;
extern vms_vector g3_scale_override_vec;

// The desktop 3D cockpit's world view covers only the top of the screen (the cockpit model
// hides the rest). See-through when cloaked, the mine has to go on below it, so for those
// frames the view is drawn over the whole screen height with the same framing: the same
// scale, and the projection's centre where the short view had it (an off-centre frustum,
// the way the VR eyes do it). Culling uses a symmetric frustum that takes in the lot.
int cockpit3d_render_cloaked_view(void)
{
	grs_canvas full, *prev = grd_curcanv;
	int w, hv, h;
	fix s, wx, wy;
	float aspect = 16.0f / 9.0f, hf, v, zoom, sx, sy, b, ty;

	if (PlayerCfg.CurrentCockpitMode != CM_MODEL_3D || VR_eye_pass || !c3d_gl_ready || !c3d_prog || !c3d_vbo)
		return 0;
	if (!Viewer || Viewer->type != OBJ_PLAYER || !cockpit3d_available() || c3d_cloak_amount() <= 0.0f)
		return 0;
	w = grd_curcanv->cv_bitmap.bm_w;
	hv = grd_curcanv->cv_bitmap.bm_h;
	h = grd_curscreen->sc_h - grd_curcanv->cv_bitmap.bm_y;
	if (w <= 0 || hv <= 0 || h <= hv + 1)
		return 0;

	// what the normal view's scale is (g3_start_frame, render_fov_zoom, scale_matrix), as x, y with z = 1
	s = fixmuldiv(grd_curscreen->sc_aspect, hv, w);
	if (s <= F1_0) { wx = s; wy = F1_0; }
	else { wx = F1_0; wy = fixdiv(F1_0, s); }
	if (grd_curscreen->sc_w > 0 && grd_curscreen->sc_h > 0)
		aspect = (float)grd_curscreen->sc_w / (float)grd_curscreen->sc_h;
	hf = (float)game_fov() * (COCKPIT3D_PI / 180.0f);
	v = 2.0f * atanf(tanf(hf * 0.5f) / aspect);
	zoom = tanf(v * 0.5f);
	if (zoom < 0.01f)
		zoom = 0.01f;
	sx = f2fl(wx) / zoom;
	sy = f2fl(wy) / zoom;

	// the short view's y runs -1..1; the whole screen down from its top edge runs 1..b
	b = 1.0f - 2.0f * (float)h / (float)hv;
	ty = -b;
	g3_scale_override = 1;
	g3_scale_override_vec.x = fl2f(sx);
	g3_scale_override_vec.y = fl2f(sy / ty);
	g3_scale_override_vec.z = F1_0;
	ogl_vr_frustum[0] = -1.0f;
	ogl_vr_frustum[1] = 1.0f;
	ogl_vr_frustum[2] = -1.0f;
	ogl_vr_frustum[3] = 1.0f / ty;
	ogl_vr_frustum_active = 1;

	full = *grd_curcanv;
	full.cv_bitmap.bm_h = h;
	gr_set_current_canvas(&full);
	render_frame(0, 0);
	gr_set_current_canvas(prev);

	ogl_vr_frustum_active = 0;
	g3_scale_override = 0;
	return 1;
}

// The cloak's tint and shimmer: the colour of the cloak pickup itself (the average of its
// animation's frames, as the game lights the walls with it), strongest channel 1. Worked
// out once; a soft violet if the pickup gives nothing usable.
static void c3d_cloak_color(float out[3])
{
	static float col[3];
	static int have = 0;
	if (!have)
	{
		float r = 0, g = 0, b = 0, mx;
		int v = Powerup_info[POW_CLOAK].vclip_num, i;
		if (v >= 0 && v < VCLIP_MAXNUM)
			for (i = 0; i < Vclip[v].num_frames; i++)
			{
				bitmap_index bi = Vclip[v].frames[i];
				PIGGY_PAGE_IN(bi);
				r += f2fl(GameBitmaps[bi.index].avg_color_rgb[0]);
				g += f2fl(GameBitmaps[bi.index].avg_color_rgb[1]);
				b += f2fl(GameBitmaps[bi.index].avg_color_rgb[2]);
			}
		mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
		if (mx > 0.0f)
		{
			col[0] = r / mx; col[1] = g / mx; col[2] = b / mx;
		}
		else
		{
			col[0] = 1.0f; col[1] = 0.45f; col[2] = 0.9f;
		}
		have = 1;
	}
	out[0] = col[0]; out[1] = col[1]; out[2] = col[2];
}

// the model's parts, with the shader (cockpit3d_draw)
static void c3d_draw_parts(void)
{
	int i;
	for (i = 0; i < c3d_num_parts; i++) {
		const c3d_part *part = &c3d_parts[i];
		GLuint tb = (part->tex >= 0) ? c3d_gltex[part->tex] : 0;
		GLuint tn = (part->tex_normal >= 0) ? c3d_gltex[part->tex_normal] : 0;
		GLuint tm = (part->tex_mr >= 0) ? c3d_gltex[part->tex_mr] : 0;

		glUniform1i(c3d_u_screen, part->is_screen ? 1 : 0);
		glUniform1i(c3d_u_has_base, tb != 0);
		glUniform1i(c3d_u_has_norm, tn != 0);
		glUniform1i(c3d_u_has_mr, tm != 0);
		glUniform4f(c3d_u_color, part->color[0], part->color[1], part->color[2], part->color[3]);
		glUniform1f(c3d_u_metal, part->metallic);
		glUniform1f(c3d_u_rough, part->roughness);
		c3d_bind_tex(GL_TEXTURE0, tb);
		c3d_bind_tex(GL_TEXTURE1, tn);
		c3d_bind_tex(GL_TEXTURE2, tm);
		glDrawArrays(GL_TRIANGLES, part->first, part->count);
	}
}

void cockpit3d_draw(void)
{
	c3d_mat4 view, ship, local, final_m;
	const c3d_vec3 *rot, *ofs, *scl;
	GLfloat glm[16], glp[16];
	GLint prev_program = 0, prev_active_tex = 0;
	g3s_lrgb light;
	float lr, lg, lb;
	const char *base;
	int i, r, c, use_shader;
	GLuint env_tex = 0;
	float cloak;

	if (!Viewer || Viewer->type != OBJ_PLAYER)
		return;
	if (!cockpit3d_available())
		return;
	if (!c3d_gl_ready)
		c3d_upload_gl();

	// View: GL eye = flip_z * Unscaled_matrix(rows) * (p - View_position).
	// The game's own zoom/aspect scaling is left out: the cockpit gets its own
	// projection below so it is framed exactly like the raytracer frames it.
	view = c3d_identity();
	{
		const vms_vector *rows[3] = { &Unscaled_matrix.rvec, &Unscaled_matrix.uvec, &Unscaled_matrix.fvec };
		float vp[3] = { f2fl(View_position.x), f2fl(View_position.y), f2fl(View_position.z) };
		for (r = 0; r < 3; r++) {
			float sign = (r == 2) ? -1.0f : 1.0f;
			view.m[r][0] = sign * f2fl(rows[r]->x);
			view.m[r][1] = sign * f2fl(rows[r]->y);
			view.m[r][2] = sign * f2fl(rows[r]->z);
			view.m[r][3] = -(view.m[r][0] * vp[0] + view.m[r][1] * vp[1] + view.m[r][2] * vp[2]);
		}
	}

	// Ship: columns are the orientation's r/u/f vectors (RT_Mat4Fromvms_matrix)
	ship = c3d_identity();
	ship.m[0][0] = f2fl(Viewer->orient.rvec.x); ship.m[0][1] = f2fl(Viewer->orient.uvec.x); ship.m[0][2] = f2fl(Viewer->orient.fvec.x);
	ship.m[1][0] = f2fl(Viewer->orient.rvec.y); ship.m[1][1] = f2fl(Viewer->orient.uvec.y); ship.m[1][2] = f2fl(Viewer->orient.fvec.y);
	ship.m[2][0] = f2fl(Viewer->orient.rvec.z); ship.m[2][1] = f2fl(Viewer->orient.uvec.z); ship.m[2][2] = f2fl(Viewer->orient.fvec.z);
	ship.m[0][3] = f2fl(Viewer->pos.x);
	ship.m[1][3] = f2fl(Viewer->pos.y);
	ship.m[2][3] = f2fl(Viewer->pos.z);

	if (Rear_view) {
		rot = &c3d_cfg.back_rotation; ofs = &c3d_cfg.back_offset; scl = &c3d_cfg.back_scale;
	} else {
		rot = &c3d_cfg.front_rotation; ofs = &c3d_cfg.front_offset; scl = &c3d_cfg.front_scale;
	}
	// The desktop cockpit is pitched down for the framing; in VR the head
	// does the looking, so the front cockpit sits level (as in the raytracer).
	local = c3d_rot_x((VR_eye_pass && !Rear_view) ? 0.0f : rot->x);
	local = c3d_mul(local, c3d_rot_y(rot->y));
	local = c3d_mul(local, c3d_rot_z(rot->z));
	local = c3d_mul(local, c3d_translate(*ofs));
	local = c3d_mul(local, c3d_scale(*scl));

	final_m = c3d_mul(view, c3d_mul(ship, local));
	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
			glm[c * 4 + r] = final_m.m[r][c]; // GL wants column-major

	// Projection like the raytracer's: horizontal FOV -> vertical FOV for this
	// window's aspect, then the picture shifted up by vertical_offset of the
	// screen height (the raytracer centres the 3D cockpit view at 1/3 from the top).
	{
		const float znear = 0.05f, zfar = 1000.0f;
		float aspect = (grd_curscreen && grd_curscreen->sc_h > 0) ? (float)grd_curscreen->sc_w / (float)grd_curscreen->sc_h : 16.0f / 9.0f;
		float hfov = c3d_clampf(c3d_cfg.fov, 30.0f, 170.0f) * (COCKPIT3D_PI / 180.0f);
		float f = aspect / tanf(hfov * 0.5f);   // = 1 / tan(vfov / 2)
		memset(glp, 0, sizeof(glp));
		if (VR_eye_pass) {
			// VR eye: the headset's own off-centre frustum, the same one the
			// world was drawn with (no desktop FOV or vertical offset).
			const float l = VR_eye_tangents[0], rr = VR_eye_tangents[1], b = VR_eye_tangents[2], t = VR_eye_tangents[3];
			glp[0] = 2.0f / (rr - l);
			glp[5] = 2.0f / (t - b);
			glp[8] = (rr + l) / (rr - l);
			glp[9] = (t + b) / (t - b);
		} else {
			glp[0]  = f / aspect;
			glp[5]  = f;
			glp[8]  = 0.0f;
			glp[9]  = -2.0f * c3d_cfg.vertical_offset;   // y_ndc += 2 * offset
		}
		glp[10] = (zfar + znear) / (znear - zfar);
		glp[11] = -1.0f;
		glp[14] = 2.0f * zfar * znear / (znear - zfar);
	}

	use_shader = c3d_prog && c3d_vbo && glActiveTexture;
	cloak = use_shader ? c3d_cloak_amount() : 0.0f;
	// With the shader the moving lights come in from where they are (below), so the room light
	// leaves them out; the fixed-function fallback keeps the old all-round mix.
	Object_light_skip_dynamic = use_shader;
	light = compute_object_light(Viewer, NULL);
	Object_light_skip_dynamic = 0;
	lr = c3d_clampf(f2fl(light.r), c3d_cfg.min_light, 1.0f);
	lg = c3d_clampf(f2fl(light.g), c3d_cfg.min_light, 1.0f);
	lb = c3d_clampf(f2fl(light.b), c3d_cfg.min_light, 1.0f);


	// the view so far, for reflections (taken before the cockpit draws over it).
	// Not in VR: the copy costs a full-screen pass, and the cockpit falls back to its
	// plain stand-in reflections (the moving lights still light it).
	if (use_shader && !VR_eye_pass)
		env_tex = ogl_fx_cockpit_env(0);

	// Save everything we touch so the rest of the renderer's cached state
	// (GL_TEXTURE_2D_enabled, bound textures, shader) stays valid.
	glPushAttrib(GL_ALL_ATTRIB_BITS);
	glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
	if (glUseProgram) {
		glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
		glUseProgram(0);
	}
	if (glActiveTexture) {
		glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_tex);
		glActiveTexture(GL_TEXTURE0);
	}
	if (glClientActiveTexture)
		glClientActiveTexture(GL_TEXTURE0);

	glMatrixMode(GL_PROJECTION);
	glPushMatrix();
	glLoadMatrixf(glp);
	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glLoadMatrixf(glm);

	// The world view only covers the top of the screen; the cockpit model
	// covers the whole screen, framed like the raytracer's.
	if (grd_curscreen)
		glViewport(0, 0, grd_curscreen->sc_w, grd_curscreen->sc_h);

	// The cockpit is always in front of the mine: start it on a clean depth
	// buffer so walls never poke through it.
	glDepthMask(GL_TRUE);
	glClear(GL_DEPTH_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDisable(GL_CULL_FACE);    // materials are double sided
	glDisable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);
	glDisable(GL_LIGHTING);
	glDisable(GL_FOG);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	if (c3d_vbo) {
		glBindBuffer(GL_ARRAY_BUFFER, c3d_vbo);
		base = NULL;
	} else
		base = (const char *)c3d_verts;
	glDisableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glVertexPointer(3, GL_FLOAT, sizeof(c3d_vert), base + offsetof(c3d_vert, pos));
	glTexCoordPointer(2, GL_FLOAT, sizeof(c3d_vert), base + offsetof(c3d_vert, uv));

	if (use_shader) {
		// key light comes in through the canopy: ahead and above, in eye space
		static const float keydir[3] = { 0.0f, 0.75f, -0.66f };
		float key = c3d_cfg.key_light;

		glEnableClientState(GL_NORMAL_ARRAY);
		glNormalPointer(GL_FLOAT, sizeof(c3d_vert), base + offsetof(c3d_vert, nrm));
		glEnableVertexAttribArray(C3D_ATTR_TAN);
		glEnableVertexAttribArray(C3D_ATTR_BIT);
		glVertexAttribPointer(C3D_ATTR_TAN, 3, GL_FLOAT, GL_FALSE, sizeof(c3d_vert), base + offsetof(c3d_vert, tan));
		glVertexAttribPointer(C3D_ATTR_BIT, 3, GL_FLOAT, GL_FALSE, sizeof(c3d_vert), base + offsetof(c3d_vert, bit));

		glUseProgram(c3d_prog);
		glUniform1i(c3d_u_base, 0);
		glUniform1i(c3d_u_norm, 1);
		glUniform1i(c3d_u_mr, 2);
		glUniform1i(c3d_u_hud, 3);
		glUniform3f(c3d_u_ambient, lr, lg, lb);
		glUniform3f(c3d_u_key, lr * key, lg * key, lb * key);
		glUniform3f(c3d_u_keydir, keydir[0], keydir[1], keydir[2]);
		glUniform1f(c3d_u_hud_gain, c3d_cfg.hud_brightness);
		c3d_bind_tex(GL_TEXTURE3, c3d_hud_tex);
		c3d_set_lights(&view);
		glUniform1i(c3d_u_env, 4);
		glUniform1i(c3d_u_has_env, env_tex != 0);
		c3d_bind_tex(GL_TEXTURE4, env_tex);
		glUniform1f(c3d_u_cloak, cloak);
		{
			float cc[3];
			c3d_cloak_color(cc);
			glUniform3f(c3d_u_cloak_col, cc[0], cc[1], cc[2]);
		}
		{
			// your invulnerability bubble's light (Enhanced Lighting Effects)
			float bg[3] = { 0, 0, 0 };
			if (enhanced_lighting_effects_on())
				shieldfx_self_invul_glow(bg);
			glUniform3f(c3d_u_bubble, bg[0] * 0.35f, bg[1] * 0.35f, bg[2] * 0.35f);
		}
		glUniform1f(c3d_u_time, f2fl((fix)(GameTime64 & 0x3fffffff)));

		if (cloak > 0.0f) {
			// See-through: first only the depth, so each pixel keeps just the nearest
			// surface; then that surface blended over the view. Faded as one shell, with
			// no inner faces or parts behind parts showing through.
			glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
			c3d_draw_parts();
			glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
			glDepthMask(GL_FALSE);
			glDepthFunc(GL_LEQUAL);
			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			c3d_draw_parts();
			glDisable(GL_BLEND);
			glDepthMask(GL_TRUE);
		} else
			c3d_draw_parts();

		glUseProgram(0);
		glDisableVertexAttribArray(C3D_ATTR_TAN);
		glDisableVertexAttribArray(C3D_ATTR_BIT);
		c3d_bind_tex(GL_TEXTURE4, 0);
		c3d_bind_tex(GL_TEXTURE3, 0);
		c3d_bind_tex(GL_TEXTURE2, 0);
		c3d_bind_tex(GL_TEXTURE1, 0);
		glActiveTexture(GL_TEXTURE0);
	} else {
		// Fixed-function fallback: base colour tinted by the room light,
		// screens show the HUD texture (or black).
		glDisableClientState(GL_NORMAL_ARRAY);
		for (i = 0; i < c3d_num_parts; i++) {
			const c3d_part *part = &c3d_parts[i];
			GLuint tex = part->is_screen ? c3d_hud_tex : ((part->tex >= 0) ? c3d_gltex[part->tex] : 0);

			if (tex) {
				glEnable(GL_TEXTURE_2D);
				glBindTexture(GL_TEXTURE_2D, tex);
			} else
				glDisable(GL_TEXTURE_2D);
			if (part->is_screen) {
				// HUD texture is upside down relative to the glTF UVs
				glMatrixMode(GL_TEXTURE);
				glPushMatrix();
				glLoadIdentity();
				glTranslatef(0.0f, 1.0f, 0.0f);
				glScalef(1.0f, -1.0f, 1.0f);
				glMatrixMode(GL_MODELVIEW);
				glColor4f(tex ? c3d_cfg.hud_brightness : 0.0f, tex ? c3d_cfg.hud_brightness : 0.0f, tex ? c3d_cfg.hud_brightness : 0.0f, 1.0f);
			} else
				glColor4f(part->color[0] * lr, part->color[1] * lg, part->color[2] * lb, 1.0f);
			glDrawArrays(GL_TRIANGLES, part->first, part->count);
			if (part->is_screen) {
				glMatrixMode(GL_TEXTURE);
				glPopMatrix();
				glMatrixMode(GL_MODELVIEW);
			}
		}
	}

	if (c3d_vbo)
		glBindBuffer(GL_ARRAY_BUFFER, 0);

	glPopMatrix();                 // modelview
	glMatrixMode(GL_PROJECTION);
	glPopMatrix();
	glMatrixMode(GL_MODELVIEW);
	if (glActiveTexture)
		glActiveTexture((GLenum)prev_active_tex);
	if (glUseProgram)
		glUseProgram((GLuint)prev_program);
	glPopClientAttrib();
	glPopAttrib();
}

#else // !OGL

#include "cockpit3d.h"
int cockpit3d_available(void) { return 0; }
void cockpit3d_reload_config(void) { }
void cockpit3d_draw(void) { }
int cockpit3d_render_cloaked_view(void) { return 0; }
void cockpit3d_free_gl(void) { }
int cockpit3d_view_height(int screen_height) { return screen_height; }
fix cockpit3d_world_zoom(void) { return F1_0; }
int cockpit3d_hud_begin(void) { return 0; }
int cockpit3d_hud_begin_ex(int clear) { (void)clear; return 0; }
void cockpit3d_hud_end(void) { }
void cockpit3d_hud_quad(const float x[4], const float y[4]) { (void)x; (void)y; }
void cockpit3d_hud_fill(float x1, float y1, float x2, float y2, float alpha) { (void)x1; (void)y1; (void)x2; (void)y2; (void)alpha; }

#endif
