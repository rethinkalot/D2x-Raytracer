/*
 * 3D cockpit for D2s (OpenGL). Same idea as the D2X Raytracer's cockpit (RT/RTgr.c, render.c):
 *  - assets/cockpit_prototype.gltf drawn around the player, placed by cockpit_3d.cfg
 *    (rotation, offset, scale in ship space: x right, y up, z forward; same math as the raytracer);
 *  - every gauge is drawn into one 1024x1024 HUD texture (the raytracer's layout, gauges.c pos_*),
 *    shown on the model's "Screens_and_keycard_buttons" material.
 *
 * Two HUDs: the 2D cockpits keep using the game bitmaps with their PNG replacements (XD1D2_HUD.DXA).
 * The 3D screens never use those: each gauge gets its own texture from assets/cockpit_hud/<name>.png,
 * or the stock game bitmap when there is none.
 *
 * VR-ready: the cockpit is a model in camera space drawn with the scene's own projection, and the HUD
 * texture is drawn once per frame and could be shared by both eyes. The desktop-only knobs
 * (gl_vertical_offset, gl_cockpit_fov) are read through cockpit3d_view_shift() / cockpit3d_fov().
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

#include "ogl_init.h"
#include "internal.h"
#include "gr.h"
#include "3d.h"
#include "palette.h"
#include "rle.h"
#include "physfsx.h"
#include "pngfile.h"
#include "piggy.h"
#include "console.h"
#include "game.h"
#include "playsave.h"
#include "cockpit3d.h"

#define MODEL_PATH  "assets/cockpit_prototype.gltf"
#define CONFIG_PATH "cockpit_3d.cfg"
#define SCREEN_MATERIAL "Screens_and_keycard_buttons"

// ------------------------------------------------------------------------------------------------
// Settings (cockpit_3d.cfg). Defaults are the values the raytracer and DMAX's build ship with.

static float Front_rot[3]   = { 0.237f, -3.141593f, 0.0f };
static float Front_off[3]   = { 0.0f, -0.071f, -1.614f };
static float Front_scale[3] = { 1.165f, 0.969f, 0.728f };
static float Back_rot[3]    = { -0.196f, -3.141593f, 0.0f };
static float Back_off[3]    = { 0.0f, -0.759f, -3.442333f };
static float Back_scale[3]  = { 1.0f, 1.04f, 0.884f };
static float Min_light = 0.35f, Key_light = 0.8f, Hud_brightness = 1.0f;
static float Cockpit_fov = 120.0f, Vertical_offset = 0.166667f;

static void write_config(void)
{
	PHYSFS_file *f = PHYSFSX_openWriteBuffered(CONFIG_PATH);
	if (!f)
		return;
	PHYSFSX_printf(f, "# 3D cockpit placement. Edit, then press F3 to cycle back to the 3D cockpit to see changes.\n");
	PHYSFSX_printf(f, "front_cockpit_rotation = %f, %f, %f\n", Front_rot[0], Front_rot[1], Front_rot[2]);
	PHYSFSX_printf(f, "front_cockpit_offset = %f, %f, %f\n", Front_off[0], Front_off[1], Front_off[2]);
	PHYSFSX_printf(f, "front_cockpit_scale = %f, %f, %f\n", Front_scale[0], Front_scale[1], Front_scale[2]);
	PHYSFSX_printf(f, "back_cockpit_rotation = %f, %f, %f\n", Back_rot[0], Back_rot[1], Back_rot[2]);
	PHYSFSX_printf(f, "back_cockpit_offset = %f, %f, %f\n", Back_off[0], Back_off[1], Back_off[2]);
	PHYSFSX_printf(f, "back_cockpit_scale = %f, %f, %f\n", Back_scale[0], Back_scale[1], Back_scale[2]);
	PHYSFSX_printf(f, "gl_min_light = %f\n", Min_light);
	PHYSFSX_printf(f, "gl_key_light = %f\n", Key_light);
	PHYSFSX_printf(f, "gl_hud_brightness = %f\n", Hud_brightness);
	PHYSFSX_printf(f, "gl_cockpit_fov = %f\n", Cockpit_fov);
	PHYSFSX_printf(f, "gl_vertical_offset = %f\n", Vertical_offset);
	PHYSFS_close(f);
}

void cockpit3d_reload_config(void)
{
	static const struct { const char *name; float *v; int n; } keys[] = {
		{ "front_cockpit_rotation", Front_rot, 3 }, { "front_cockpit_offset", Front_off, 3 }, { "front_cockpit_scale", Front_scale, 3 },
		{ "back_cockpit_rotation", Back_rot, 3 },   { "back_cockpit_offset", Back_off, 3 },   { "back_cockpit_scale", Back_scale, 3 },
		{ "gl_min_light", &Min_light, 1 }, { "gl_key_light", &Key_light, 1 },
		{ "gl_hud_brightness", &Hud_brightness, 1 }, { "gl_screen_light", &Hud_brightness, 1 }, // older name
		{ "gl_cockpit_fov", &Cockpit_fov, 1 }, { "gl_vertical_offset", &Vertical_offset, 1 },
	};
	char line[256], key[64];
	float v[3];
	int found = 0;
	unsigned i;
	PHYSFS_file *f = PHYSFSX_openReadBuffered(CONFIG_PATH);

	if (!f)
	{
		write_config(); // first run: leave a file to edit
		return;
	}
	while (PHYSFSX_fgets(line, sizeof(line), f))
	{
		int n = sscanf(line, " %63[^= \t] = %f , %f , %f", key, &v[0], &v[1], &v[2]) - 1;
		if (n < 1 || key[0] == '#')
			continue;
		for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
			if (!strcmp(key, keys[i].name) && n >= keys[i].n)
			{
				memcpy(keys[i].v, v, keys[i].n * sizeof(float));
				found++;
			}
	}
	PHYSFS_close(f);
	if (!found)
		con_printf(CON_NORMAL, "3D cockpit: %s has no placement values, using defaults\n", CONFIG_PATH);
}

// ------------------------------------------------------------------------------------------------
// Model (CPU side; GL objects are made on first draw and again after a GL reset)

typedef struct { char path[PATH_MAX]; GLuint tex; int failed; } c3d_image;

typedef struct {
	float  *v;            // per vertex: pos 3, normal 3, uv 2, tangent 3, bitangent 3
	GLuint *idx;
	int     nvert, nidx;
	int     base, norm, mr; // image numbers, -1 = none
	float   color[4], metal, rough;
	int     screen;
} c3d_part;

#define VSTRIDE 14

static int Model_state;   // 0 not tried, 1 loaded, -1 failed
static c3d_part  *Parts;
static int        Num_parts;
static c3d_image *Images;
static int        Num_images;

static cgltf_result physfs_read(const struct cgltf_memory_options *mo, const struct cgltf_file_options *fo, const char *path, cgltf_size *size, void **data)
{
	PHYSFS_file *f = PHYSFS_openRead(path);
	PHYSFS_sint64 len;
	void *buf;
	(void)mo; (void)fo;
	if (!f)
		return cgltf_result_file_not_found;
	len = PHYSFS_fileLength(f);
	buf = len > 0 ? malloc((size_t)len) : NULL;
	if (!buf || PHYSFS_readBytes(f, buf, len) != len)
	{
		free(buf);
		PHYSFS_close(f);
		return cgltf_result_io_error;
	}
	PHYSFS_close(f);
	*size = (cgltf_size)len;
	*data = buf;
	return cgltf_result_success;
}

static void physfs_release(const struct cgltf_memory_options *mo, const struct cgltf_file_options *fo, void *data)
{
	(void)mo; (void)fo;
	free(data);
}

static int image_number(cgltf_data *d, const cgltf_texture_view *tv)
{
	if (!tv->texture || !tv->texture->image)
		return -1;
	return (int)(tv->texture->image - d->images);
}

// Tangent and bitangent per vertex from the UVs (the model has none), for the normal maps
static void make_tangents(c3d_part *p)
{
	int i, k;
	for (i = 0; i + 2 < p->nidx; i += 3)
	{
		float *a = &p->v[p->idx[i] * VSTRIDE], *b = &p->v[p->idx[i + 1] * VSTRIDE], *c = &p->v[p->idx[i + 2] * VSTRIDE];
		float e1[3], e2[3], du1 = b[6] - a[6], dv1 = b[7] - a[7], du2 = c[6] - a[6], dv2 = c[7] - a[7];
		float det = du1 * dv2 - du2 * dv1, r;
		if (fabsf(det) < 1e-12f)
			continue;
		r = 1.0f / det;
		for (k = 0; k < 3; k++) { e1[k] = b[k] - a[k]; e2[k] = c[k] - a[k]; }
		for (k = 0; k < 3; k++)
		{
			float t = (e1[k] * dv2 - e2[k] * dv1) * r, s = (e2[k] * du1 - e1[k] * du2) * r;
			a[8 + k] += t; b[8 + k] += t; c[8 + k] += t;
			a[11 + k] += s; b[11 + k] += s; c[11 + k] += s;
		}
	}
}

static int load_primitive(cgltf_data *d, const cgltf_primitive *prim, const float *world)
{
	const cgltf_accessor *pos = NULL, *nrm = NULL, *uv = NULL;
	const cgltf_material *m = prim->material;
	c3d_part *p;
	float nm[9];
	size_t i;

	if (prim->type != cgltf_primitive_type_triangles)
		return 0;
	for (i = 0; i < prim->attributes_count; i++)
	{
		const cgltf_attribute *a = &prim->attributes[i];
		if (a->type == cgltf_attribute_type_position) pos = a->data;
		else if (a->type == cgltf_attribute_type_normal) nrm = a->data;
		else if (a->type == cgltf_attribute_type_texcoord && a->index == 0) uv = a->data;
	}
	if (!pos || !pos->count)
		return 0;

	// normals: inverse transpose of the node's 3x3 (column-major, world[c*4+r])
	{
		const float a = world[0], b = world[4], c = world[8], dd = world[1], e = world[5], f = world[9], g = world[2], h = world[6], k = world[10];
		const float A = e * k - f * h, B = -(dd * k - f * g), C = dd * h - e * g;
		const float det = a * A + b * B + c * C, id = fabsf(det) > 1e-12f ? 1.0f / det : 1.0f;
		// rows of the inverse transpose = columns of the inverse
		nm[0] = A * id;                  nm[1] = B * id;                  nm[2] = C * id;
		nm[3] = -(b * k - c * h) * id;   nm[4] = (a * k - c * g) * id;    nm[5] = -(a * h - b * g) * id;
		nm[6] = (b * f - c * e) * id;    nm[7] = -(a * f - c * dd) * id; nm[8] = (a * e - b * dd) * id;
	}

	Parts = realloc(Parts, sizeof(c3d_part) * (Num_parts + 1));
	p = &Parts[Num_parts];
	memset(p, 0, sizeof(*p));
	p->nvert = (int)pos->count;
	p->v = calloc((size_t)p->nvert * VSTRIDE, sizeof(float));
	for (i = 0; i < pos->count; i++)
	{
		float *v = &p->v[i * VSTRIDE], t[3] = { 0, 0, 0 }, n[3] = { 0, 0, 1 };
		cgltf_accessor_read_float(pos, i, t, 3);
		v[0] = world[0] * t[0] + world[4] * t[1] + world[8] * t[2] + world[12];
		v[1] = world[1] * t[0] + world[5] * t[1] + world[9] * t[2] + world[13];
		v[2] = world[2] * t[0] + world[6] * t[1] + world[10] * t[2] + world[14];
		if (nrm)
			cgltf_accessor_read_float(nrm, i, n, 3);
		v[3] = nm[0] * n[0] + nm[3] * n[1] + nm[6] * n[2];
		v[4] = nm[1] * n[0] + nm[4] * n[1] + nm[7] * n[2];
		v[5] = nm[2] * n[0] + nm[5] * n[1] + nm[8] * n[2];
		if (uv)
			cgltf_accessor_read_float(uv, i, &v[6], 2);
	}
	if (prim->indices)
	{
		p->nidx = (int)prim->indices->count;
		p->idx = malloc(sizeof(GLuint) * p->nidx);
		for (i = 0; i < prim->indices->count; i++)
			p->idx[i] = (GLuint)cgltf_accessor_read_index(prim->indices, i);
	}
	else
	{
		p->nidx = p->nvert;
		p->idx = malloc(sizeof(GLuint) * p->nidx);
		for (i = 0; i < (size_t)p->nidx; i++)
			p->idx[i] = (GLuint)i;
	}
	make_tangents(p);

	p->base = p->norm = p->mr = -1;
	p->color[0] = p->color[1] = p->color[2] = p->color[3] = 1.0f;
	p->metal = 1.0f;
	p->rough = 1.0f;
	if (m)
	{
		p->screen = m->name && !strcmp(m->name, SCREEN_MATERIAL);
		if (m->has_pbr_metallic_roughness)
		{
			const cgltf_pbr_metallic_roughness *pbr = &m->pbr_metallic_roughness;
			memcpy(p->color, pbr->base_color_factor, sizeof(p->color));
			p->metal = pbr->metallic_factor;
			p->rough = pbr->roughness_factor;
			p->base = image_number(d, &pbr->base_color_texture);
			p->mr = image_number(d, &pbr->metallic_roughness_texture);
		}
		p->norm = image_number(d, &m->normal_texture);
	}
	Num_parts++;
	return (int)(pos->count / 3);
}

int cockpit3d_available(void)
{
	cgltf_options opt;
	cgltf_data *d = NULL;
	cgltf_result r;
	size_t i, j;
	int tris = 0;

	if (Model_state)
		return Model_state > 0;
	Model_state = -1;
	cockpit3d_reload_config();

	memset(&opt, 0, sizeof(opt));
	opt.file.read = physfs_read;
	opt.file.release = physfs_release;
	r = cgltf_parse_file(&opt, MODEL_PATH, &d);
	if (r != cgltf_result_success)
	{
		con_printf(CON_NORMAL, "3D cockpit: cannot read %s (error %d). 3D cockpit disabled.\n", MODEL_PATH, (int)r);
		return 0;
	}
	r = cgltf_load_buffers(&opt, d, MODEL_PATH);
	if (r != cgltf_result_success)
	{
		con_printf(CON_NORMAL, "3D cockpit: cannot read the model's .bin (error %d). 3D cockpit disabled.\n", (int)r);
		cgltf_free(d);
		return 0;
	}

	Num_images = (int)d->images_count;
	Images = calloc(Num_images ? Num_images : 1, sizeof(c3d_image));
	for (i = 0; i < d->images_count; i++)
		if (d->images[i].uri)
			snprintf(Images[i].path, sizeof(Images[i].path), "assets/%s", d->images[i].uri);

	for (i = 0; i < d->nodes_count; i++)
	{
		const cgltf_node *n = &d->nodes[i];
		float world[16];
		if (!n->mesh)
			continue;
		cgltf_node_transform_world(n, world);
		for (j = 0; j < n->mesh->primitives_count; j++)
			tris += load_primitive(d, &n->mesh->primitives[j], world);
	}
	cgltf_free(d);

	if (!Num_parts)
	{
		con_printf(CON_NORMAL, "3D cockpit: %s has no triangles. 3D cockpit disabled.\n", MODEL_PATH);
		return 0;
	}
	con_printf(CON_NORMAL, "3D cockpit: loaded %d triangles in %d parts, %d textures\n", tris, Num_parts, Num_images);
	Model_state = 1;
	return 1;
}

float cockpit3d_view_shift(void)
{
	return (PlayerCfg.CurrentCockpitMode == CM_MODEL_3D && Model_state > 0) ? Vertical_offset : 0.0f;
}

int cockpit3d_fov(void)
{
	return (PlayerCfg.CurrentCockpitMode == CM_MODEL_3D && Model_state > 0) ? (int)(Cockpit_fov + 0.5f) : 0;
}

// ------------------------------------------------------------------------------------------------
// Textures

static GLuint upload_rgba(const unsigned char *rgba, int w, int h, int wrap)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, glGenerateMipmap ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	if (glGenerateMipmap)
		glGenerateMipmap(GL_TEXTURE_2D);
	return t;
}

// PNG (8 bit: paletted, grey, grey+alpha, rgb, rgba) as RGBA; NULL if not readable
static unsigned char *read_png_rgba(const char *path, int *w, int *h)
{
	png_data p;
	unsigned char *out;
	unsigned i, n;

	memset(&p, 0, sizeof(p));
	if (!read_png(path, &p))
		return NULL;
	if (p.depth != 8 || !p.data)
	{
		free(p.data); free(p.palette);
		return NULL;
	}
	n = p.width * p.height;
	out = malloc((size_t)n * 4);
	for (i = 0; out && i < n; i++)
	{
		unsigned char *o = &out[i * 4];
		if (p.paletted)
		{
			unsigned c = p.data[i];
			if (c < (unsigned)p.num_palette) memcpy(o, &p.palette[c * 3], 3); else memset(o, 0, 3);
			o[3] = 255;
		}
		else
		{
			const unsigned char *s = &p.data[i * p.channels];
			switch (p.channels)
			{
				case 1: o[0] = o[1] = o[2] = s[0]; o[3] = 255; break;
				case 2: o[0] = o[1] = o[2] = s[0]; o[3] = s[1]; break;
				case 3: o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 255; break;
				default: memcpy(o, s, 4); break;
			}
		}
	}
	*w = (int)p.width;
	*h = (int)p.height;
	free(p.data);
	free(p.palette);
	return out;
}

static GLuint image_texture(int n)
{
	c3d_image *im;
	unsigned char *rgba;
	int w, h;

	if (n < 0 || n >= Num_images)
		return 0;
	im = &Images[n];
	if (im->tex || im->failed)
		return im->tex;
	rgba = im->path[0] ? read_png_rgba(im->path, &w, &h) : NULL;
	if (!rgba)
	{
		con_printf(CON_NORMAL, "3D cockpit: missing texture %s\n", im->path);
		im->failed = 1;
		return 0;
	}
	im->tex = upload_rgba(rgba, w, h, GL_REPEAT);
	free(rgba);
	return im->tex;
}

// Flat cockpit: one full-screen picture of the cockpit (DMAX's look) with the model's live screens
// drawn on top in the same place. Lines up when the picture was taken at the window's aspect.
#define FLAT_PATH "assets/cockpit_flat.png"
static int    Flat_on, Flat_state; // Flat_state: 0 not tried, 1 loaded, -1 missing
static GLuint Flat_tex;

int cockpit3d_flat_available(void)
{
	unsigned char *rgba;
	int w, h;
	if (Flat_state)
		return Flat_state > 0;
	Flat_state = -1;
	if (!cockpit3d_available() || !(rgba = read_png_rgba(FLAT_PATH, &w, &h)))
		return 0;
	Flat_tex = upload_rgba(rgba, w, h, GL_CLAMP_TO_EDGE);
	free(rgba);
	Flat_state = 1;
	return 1;
}

int cockpit3d_flat(void)
{
	return Flat_on;
}

void cockpit3d_set_flat(int on)
{
	Flat_on = on;
}

static void draw_flat_picture(void)
{
	static const GLfloat vert[8] = { -1, 1, 1, 1, 1, -1, -1, -1 };
	static const GLfloat tc[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
	GLint src, dst;

	glUseProgram(0);
	glGetIntegerv(GL_BLEND_SRC, &src);
	glGetIntegerv(GL_BLEND_DST, &dst);
	glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
	glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
	glDisable(GL_DEPTH_TEST);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); // the windshield is see-through
	glColor4f(1, 1, 1, 1);
	OGL_ENABLE(TEXTURE_2D);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, Flat_tex);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, vert);
	glTexCoordPointer(2, GL_FLOAT, 0, tc);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glBlendFunc(src, dst);
	glMatrixMode(GL_PROJECTION); glPopMatrix();
	glMatrixMode(GL_MODELVIEW); glPopMatrix();
}

// Gauge pictures for the 3D screens: assets/cockpit_hud/<name>.png, else the HUD pack's <name>.png if it
// has anything visible, else the stock game bitmap
static GLuint Hud_bm_tex[MAX_BITMAP_FILES];

static GLuint hud_bitmap_texture(bitmap_index bi)
{
	grs_bitmap *bm;
	const char *name;
	unsigned char *rgba = NULL, *idx;
	char path[PATH_MAX];
	int w, h, i;

	if (bi.index >= MAX_BITMAP_FILES)
		return 0;
	if (Hud_bm_tex[bi.index])
		return Hud_bm_tex[bi.index];

	PIGGY_PAGE_IN(bi);
	bm = &GameBitmaps[bi.index];
	name = piggy_game_bitmap_name(bm);
	if (name)
	{
		snprintf(path, sizeof(path), "assets/cockpit_hud/%s.png", name);
		rgba = read_png_rgba(path, &w, &h);
		if (!rgba)
		{
			// the HUD pack's gauge (same file the 2D HUD uses), unless it is fully see-through:
			// those are the bars baked into the 2D cockpit picture and would show nothing here
			snprintf(path, sizeof(path), "%s.png", name);
			rgba = read_png_rgba(path, &w, &h);
			for (i = 0; rgba && i < w * h && !rgba[i * 4 + 3]; i++)
				;
			if (rgba && i == w * h)
			{
				free(rgba);
				rgba = NULL;
			}
		}
	}
	if (!rgba)
	{
		if (!bm->bm_data || bm->bm_w <= 0 || bm->bm_h <= 0)
			return 0;
		w = bm->bm_w;
		h = bm->bm_h;
		idx = malloc((size_t)w * h);
		rgba = malloc((size_t)w * h * 4);
		if (!idx || !rgba)
		{
			free(idx); free(rgba);
			return 0;
		}
		if (bm->bm_flags & BM_FLAG_RLE)
		{
			const int ofs = (bm->bm_flags & BM_FLAG_RLE_BIG) ? 2 : 1;
			ubyte *s = &bm->bm_data[4 + h * ofs];
			for (i = 0; i < h; i++)
			{
				gr_rle_decode(s, &idx[i * w]);
				s += (bm->bm_flags & BM_FLAG_RLE_BIG) ? (int)INTEL_SHORT(*((short *)&bm->bm_data[4 + i * ofs])) : (int)bm->bm_data[4 + i];
			}
		}
		else
			for (i = 0; i < h; i++)
				memcpy(&idx[i * w], &bm->bm_data[i * bm->bm_rowsize], w);
		for (i = 0; i < w * h; i++)
		{
			const unsigned c = idx[i];
			unsigned char *o = &rgba[i * 4];
			const int clear = (c == 255 && (bm->bm_flags & BM_FLAG_TRANSPARENT)) || (c == 254 && (bm->bm_flags & BM_FLAG_SUPER_TRANSPARENT));
			o[0] = gr_palette[c * 3] * 4;
			o[1] = gr_palette[c * 3 + 1] * 4;
			o[2] = gr_palette[c * 3 + 2] * 4;
			o[3] = clear ? 0 : 255;
		}
		free(idx);
	}
	Hud_bm_tex[bi.index] = upload_rgba(rgba, w, h, GL_CLAMP_TO_EDGE);
	free(rgba);
	return Hud_bm_tex[bi.index];
}

// ------------------------------------------------------------------------------------------------
// HUD texture (an FBO; drawing in 1024x1024 HUD pixels, top left = 0,0 like the raytracer's atlas)

static GLuint Hud_fbo, Hud_tex, Hud_depth;
static int    Hud_state;     // 0 not tried, 1 ok, -1 failed
static int    Hud_nest;
static GLint  Hud_prev_fbo;
static int    Hud_saved_w, Hud_saved_h;

static int hud_create(void)
{
	if (Hud_state)
		return Hud_state > 0;
	Hud_state = -1;
	if (!(GLEW_VERSION_3_0 || GLEW_ARB_framebuffer_object))
	{
		con_printf(CON_NORMAL, "3D cockpit: no framebuffer objects, cockpit screens stay blank\n");
		return 0;
	}
	glGenTextures(1, &Hud_tex);
	glBindTexture(GL_TEXTURE_2D, Hud_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, COCKPIT3D_HUD_SIZE, COCKPIT3D_HUD_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glGenerateMipmap(GL_TEXTURE_2D);
	glGenRenderbuffers(1, &Hud_depth); // the cockpit monitors render 3D views into the HUD
	glBindRenderbuffer(GL_RENDERBUFFER, Hud_depth);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, COCKPIT3D_HUD_SIZE, COCKPIT3D_HUD_SIZE);
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &Hud_prev_fbo);
	glGenFramebuffers(1, &Hud_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, Hud_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Hud_tex, 0);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, Hud_depth);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
	{
		glBindFramebuffer(GL_FRAMEBUFFER, Hud_prev_fbo);
		con_printf(CON_NORMAL, "3D cockpit: HUD framebuffer incomplete, cockpit screens stay blank\n");
		return 0;
	}
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearColor(0, 0, 0, 0);
	glBindFramebuffer(GL_FRAMEBUFFER, Hud_prev_fbo);
	Hud_state = 1;
	return 1;
}

int cockpit3d_begin_hud(int clear)
{
	grs_bitmap *scr;

	if (!hud_create())
		return 0;
	scr = &grd_curscreen->sc_canvas.cv_bitmap;
	if (Hud_nest++ == 0)
	{
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &Hud_prev_fbo);
		Hud_saved_w = scr->bm_w;
		Hud_saved_h = scr->bm_h;
		// The HUD is a fixed 1024x1024 screen: the 2D code maps pixels with these
		scr->bm_w = scr->bm_h = COCKPIT3D_HUD_SIZE;
	}
	glBindFramebuffer(GL_FRAMEBUFFER, Hud_fbo);
	glViewport(0, 0, COCKPIT3D_HUD_SIZE, COCKPIT3D_HUD_SIZE);
	last_width = last_height = COCKPIT3D_HUD_SIZE;
	if (clear)
	{
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glClearColor(0, 0, 0, 0);
	}
	return 1;
}

void cockpit3d_end_hud(void)
{
	grs_bitmap *scr;

	if (Hud_nest <= 0 || --Hud_nest > 0)
		return;
	scr = &grd_curscreen->sc_canvas.cv_bitmap;
	glBindFramebuffer(GL_FRAMEBUFFER, Hud_prev_fbo);
	scr->bm_w = Hud_saved_w;
	scr->bm_h = Hud_saved_h;
	// back to the state ogl_end_frame leaves: whole screen
	glViewport(0, 0, grd_curscreen->sc_w, grd_curscreen->sc_h);
	last_width = grd_curscreen->sc_w;
	last_height = grd_curscreen->sc_h;
	glBindTexture(GL_TEXTURE_2D, Hud_tex);
	glGenerateMipmap(GL_TEXTURE_2D); // the screens are seen at an angle
}

static float fade_alpha(void)
{
	const int f = grd_curcanv->cv_fade_level;
	return f >= GR_FADE_OFF ? 1.0f : (float)f / (float)(GR_FADE_LEVELS - 1);
}

static void hud_quad(GLuint tex, float x1, float y1, float x2, float y2, float r, float g, float b, float a)
{
	const float ox = (float)grd_curcanv->cv_bitmap.bm_x, oy = (float)grd_curcanv->cv_bitmap.bm_y;
	const float xo = (x1 + ox) / last_width, xf = (x2 + ox) / last_width;
	const float yo = 1.0f - (y1 + oy) / last_height, yf = 1.0f - (y2 + oy) / last_height;
	GLfloat vert[8] = { xo, yo, xf, yo, xf, yf, xo, yf };
	GLfloat tc[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
	GLfloat col[16];
	int i;

	for (i = 0; i < 4; i++) { col[i * 4] = r; col[i * 4 + 1] = g; col[i * 4 + 2] = b; col[i * 4 + 3] = a; }
	OGL_ENABLE(TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, tex);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, vert);
	glColorPointer(4, GL_FLOAT, 0, col);
	glTexCoordPointer(2, GL_FLOAT, 0, tc);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
}

void cockpit3d_hud_bitmap(bitmap_index bi, float x1, float y1, float x2, float y2)
{
	cockpit3d_hud_bitmap_tint(bi, x1, y1, x2, y2, 1.0f, 1.0f, 1.0f, fade_alpha());
}

void cockpit3d_hud_bitmap_tint(bitmap_index bi, float x1, float y1, float x2, float y2, float r, float g, float b, float a)
{
	const GLuint tex = hud_bitmap_texture(bi);
	if (tex)
		hud_quad(tex, x1, y1, x2, y2, r, g, b, a);
}

void cockpit3d_hud_poly(const float *xy, int n, float r, float g, float b, float a)
{
	const float ox = (float)grd_curcanv->cv_bitmap.bm_x, oy = (float)grd_curcanv->cv_bitmap.bm_y;
	GLfloat vert[16], col[32];
	int i;

	if (n > 8)
		n = 8;
	for (i = 0; i < n; i++)
	{
		vert[i * 2] = (xy[i * 2] + ox) / last_width;
		vert[i * 2 + 1] = 1.0f - (xy[i * 2 + 1] + oy) / last_height;
		col[i * 4] = r; col[i * 4 + 1] = g; col[i * 4 + 2] = b; col[i * 4 + 3] = a;
	}
	OGL_DISABLE(TEXTURE_2D);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, vert);
	glColorPointer(4, GL_FLOAT, 0, col);
	glDrawArrays(GL_TRIANGLE_FAN, 0, n);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
}

// ------------------------------------------------------------------------------------------------
// Shader (GLSL 1.20): base colour, normal map, metal-roughness, one key light + ambient; screens show the HUD

enum { A_POS, A_NRM, A_UV, A_TAN, A_BIT };

static const char *Vs =
	"#version 120\n"
	"attribute vec3 a_pos; attribute vec3 a_nrm; attribute vec2 a_uv; attribute vec3 a_tan; attribute vec3 a_bit;\n"
	"uniform mat4 u_mvp; uniform mat4 u_mv; uniform mat3 u_nm;\n"
	"varying vec2 v_uv; varying vec3 v_pos, v_n, v_t, v_b;\n"
	"void main() {\n"
	"  v_pos = (u_mv * vec4(a_pos, 1.0)).xyz;\n"
	"  v_n = u_nm * a_nrm;\n"
	"  v_t = mat3(u_mv) * a_tan;\n"
	"  v_b = mat3(u_mv) * a_bit;\n"
	"  v_uv = a_uv;\n"
	"  gl_Position = u_mvp * vec4(a_pos, 1.0);\n"
	"}\n";

static const char *Fs =
	"#version 120\n"
	"uniform sampler2D u_base, u_norm, u_mr, u_hud;\n"
	"uniform int u_has_base, u_has_norm, u_has_mr, u_screen;\n"
	"uniform vec4 u_color;\n"
	"uniform float u_metal, u_rough, u_hud_gain;\n"
	"uniform vec3 u_ambient, u_key, u_keydir;\n"
	"varying vec2 v_uv; varying vec3 v_pos, v_n, v_t, v_b;\n"
	"void main() {\n"
	"  if (u_screen != 0) {\n"
	"    // the HUD texture is drawn top-down into the FBO; glTF UVs start at the top\n"
	"    gl_FragColor = vec4(texture2D(u_hud, vec2(v_uv.x, 1.0 - v_uv.y)).rgb * u_hud_gain, 1.0);\n"
	"    return;\n"
	"  }\n"
	"  vec4 base = u_color;\n"
	"  if (u_has_base != 0) base *= texture2D(u_base, v_uv);\n"
	"  float metal = u_metal, rough = u_rough;\n"
	"  if (u_has_mr != 0) { vec4 mr = texture2D(u_mr, v_uv); rough *= mr.g; metal *= mr.b; }\n"
	"  vec3 N = normalize(v_n);\n"
	"  vec3 V = normalize(-v_pos);\n"
	"  if (dot(N, V) < 0.0) N = -N;\n"
	"  if (u_has_norm != 0) {\n"
	"    vec3 tn = texture2D(u_norm, v_uv).xyz * 2.0 - 1.0;\n"
	"    vec3 T = normalize(v_t - N * dot(N, v_t));\n"
	"    vec3 B = normalize(v_b - N * dot(N, v_b));\n"
	"    N = normalize(tn.x * T + tn.y * B + tn.z * N);\n"
	"  }\n"
	"  vec3 L = normalize(u_keydir);\n"
	"  vec3 H = normalize(L + V);\n"
	"  float ndl = max(dot(N, L), 0.0);\n"
	"  float r2 = max(rough * rough, 0.02);\n"
	"  float shin = clamp(2.0 / (r2 * r2) - 2.0, 1.0, 512.0);\n"
	"  float spec = pow(max(dot(N, H), 0.0), shin) * (shin + 8.0) / 25.1327;\n"
	"  vec3 F0 = mix(vec3(0.04), base.rgb, metal);\n"
	"  vec3 diff = base.rgb * (1.0 - metal);\n"
	"  vec3 env = F0 * (1.0 - 0.6 * rough);\n"
	"  gl_FragColor = vec4(u_ambient * (diff + env) + u_key * ndl * (diff + F0 * (spec + 0.35)), 1.0);\n"
	"}\n";

static GLuint Prog;
static int    Prog_state; // 0 not tried, 1 ok, -1 failed
static GLint  U_mvp, U_mv, U_nm, U_base, U_norm, U_mr, U_hud, U_has_base, U_has_norm, U_has_mr, U_screen;
static GLint  U_color, U_metal, U_rough, U_hud_gain, U_ambient, U_key, U_keydir;

static GLuint compile(GLenum type, const char *src)
{
	char msg[1024];
	GLint ok = 0;
	GLuint s = glCreateShader(type);
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		glGetShaderInfoLog(s, sizeof(msg), NULL, msg);
		con_printf(CON_NORMAL, "3D cockpit: shader compile failed, 3D cockpit disabled: %s\n", msg);
		glDeleteShader(s);
		return 0;
	}
	return s;
}

static int prog_create(void)
{
	GLuint vs, fs;
	GLint ok = 0;

	if (Prog_state)
		return Prog_state > 0;
	Prog_state = -1;
	vs = compile(GL_VERTEX_SHADER, Vs);
	fs = vs ? compile(GL_FRAGMENT_SHADER, Fs) : 0;
	if (!fs)
	{
		if (vs) glDeleteShader(vs);
		return 0;
	}
	Prog = glCreateProgram();
	glAttachShader(Prog, vs);
	glAttachShader(Prog, fs);
	glBindAttribLocation(Prog, A_POS, "a_pos");
	glBindAttribLocation(Prog, A_NRM, "a_nrm");
	glBindAttribLocation(Prog, A_UV, "a_uv");
	glBindAttribLocation(Prog, A_TAN, "a_tan");
	glBindAttribLocation(Prog, A_BIT, "a_bit");
	glLinkProgram(Prog);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glGetProgramiv(Prog, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		char msg[1024];
		glGetProgramInfoLog(Prog, sizeof(msg), NULL, msg);
		con_printf(CON_NORMAL, "3D cockpit: shader link failed, 3D cockpit disabled: %s\n", msg);
		glDeleteProgram(Prog);
		Prog = 0;
		return 0;
	}
#define U(v, n) v = glGetUniformLocation(Prog, n)
	U(U_mvp, "u_mvp"); U(U_mv, "u_mv"); U(U_nm, "u_nm");
	U(U_base, "u_base"); U(U_norm, "u_norm"); U(U_mr, "u_mr"); U(U_hud, "u_hud");
	U(U_has_base, "u_has_base"); U(U_has_norm, "u_has_norm"); U(U_has_mr, "u_has_mr"); U(U_screen, "u_screen");
	U(U_color, "u_color"); U(U_metal, "u_metal"); U(U_rough, "u_rough"); U(U_hud_gain, "u_hud_gain");
	U(U_ambient, "u_ambient"); U(U_key, "u_key"); U(U_keydir, "u_keydir");
#undef U
	Prog_state = 1;
	return 1;
}

void cockpit3d_gl_reset(void)
{
	int i;
	if (Prog) glDeleteProgram(Prog);
	if (Hud_fbo) glDeleteFramebuffers(1, &Hud_fbo);
	if (Hud_depth) glDeleteRenderbuffers(1, &Hud_depth);
	if (Hud_tex) glDeleteTextures(1, &Hud_tex);
	if (Flat_tex) glDeleteTextures(1, &Flat_tex);
	Prog = Hud_fbo = Hud_depth = Hud_tex = Flat_tex = 0;
	Flat_state = 0;
	Prog_state = Hud_state = Hud_nest = 0;
	for (i = 0; i < MAX_BITMAP_FILES; i++)
		if (Hud_bm_tex[i])
		{
			glDeleteTextures(1, &Hud_bm_tex[i]);
			Hud_bm_tex[i] = 0;
		}
	for (i = 0; i < Num_images; i++)
	{
		if (Images[i].tex)
			glDeleteTextures(1, &Images[i].tex);
		Images[i].tex = 0;
		Images[i].failed = 0;
	}
}

// ------------------------------------------------------------------------------------------------
// Drawing. Matrices are column-major (m[col*4+row]), column vectors, like OpenGL.

static void mat_mul(float *out, const float *a, const float *b)
{
	float r[16];
	int c, k;
	for (c = 0; c < 4; c++)
		for (k = 0; k < 4; k++)
			r[c * 4 + k] = a[k] * b[c * 4] + a[4 + k] * b[c * 4 + 1] + a[8 + k] * b[c * 4 + 2] + a[12 + k] * b[c * 4 + 3];
	memcpy(out, r, sizeof(r));
}

// Row-major 3x3 (as written in the raytracer's MiniMath.h) into a column-major 4x4
static void mat_from_rows(float *m, float a, float b, float c, float d, float e, float f, float g, float h, float k)
{
	memset(m, 0, 16 * sizeof(float));
	m[0] = a; m[4] = b; m[8] = c;
	m[1] = d; m[5] = e; m[9] = f;
	m[2] = g; m[6] = h; m[10] = k;
	m[15] = 1.0f;
}

// Placement in ship space: Rx * Ry * Rz * T(offset) * S(scale), exactly the raytracer's order and signs
static void placement(float *m, const float *rot, const float *off, const float *scale)
{
	float t[16];
	float c = cosf(rot[0]), s = sinf(rot[0]);
	mat_from_rows(m, 1, 0, 0, 0, c, -s, 0, s, c);
	c = cosf(rot[1]); s = sinf(rot[1]);
	mat_from_rows(t, c, 0, s, 0, 1, 0, -s, 0, c);
	mat_mul(m, m, t);
	c = cosf(rot[2]); s = sinf(rot[2]);
	mat_from_rows(t, c, s, 0, -s, c, 0, 0, 0, 1);
	mat_mul(m, m, t);
	mat_from_rows(t, 1, 0, 0, 0, 1, 0, 0, 0, 1);
	t[12] = off[0]; t[13] = off[1]; t[14] = off[2];
	mat_mul(m, m, t);
	mat_from_rows(t, scale[0], 0, 0, 0, scale[1], 0, 0, 0, scale[2]);
	mat_mul(m, m, t);
}

void cockpit3d_draw(int rear)
{
	float place[16], eye[16], mvp[16], proj[16], view[16], nm[9];
	GLboolean depth_test, cull, blend;
	int i, flat;

	if (!cockpit3d_available() || !prog_create())
		return;
	flat = !rear && Flat_on && cockpit3d_flat_available();

	placement(place, rear ? Back_rot : Front_rot, rear ? Back_off : Front_off, rear ? Back_scale : Front_scale);
	// Mirror left-right in ship space: the raytracer shows the model this way round (laser screen on
	// the left, text readable); without it the whole cockpit came out backwards here
	place[0] = -place[0]; place[4] = -place[4]; place[8] = -place[8]; place[12] = -place[12];

	// Ship space -> OpenGL eye space (z flipped). The rear view looks backwards: heading turned 180.
	mat_from_rows(view, rear ? -1.0f : 1.0f, 0, 0, 0, 1, 0, 0, 0, rear ? 1.0f : -1.0f);
	mat_mul(eye, view, place);

	// Same projection as the scene: the g3 view scale, then the current GL projection
	mat_from_rows(view, rear ? -f2fl(Matrix_scale.x) : f2fl(Matrix_scale.x), 0, 0, 0, f2fl(Matrix_scale.y), 0, 0, 0, rear ? f2fl(Matrix_scale.z) : -f2fl(Matrix_scale.z));
	glGetFloatv(GL_PROJECTION_MATRIX, proj);
	mat_mul(mvp, view, place);
	mat_mul(mvp, proj, mvp);

	// normal matrix: inverse transpose of the eye 3x3
	{
		const float a = eye[0], b = eye[4], c = eye[8], d = eye[1], e = eye[5], f = eye[9], g = eye[2], h = eye[6], k = eye[10];
		const float A = e * k - f * h, B = -(d * k - f * g), C = d * h - e * g;
		const float det = a * A + b * B + c * C, id = fabsf(det) > 1e-12f ? 1.0f / det : 1.0f;
		nm[0] = A * id;                nm[1] = B * id;                nm[2] = C * id;
		nm[3] = -(b * k - c * h) * id; nm[4] = (a * k - c * g) * id;  nm[5] = -(a * h - b * g) * id;
		nm[6] = (b * f - c * e) * id;  nm[7] = -(a * f - c * d) * id; nm[8] = (a * e - b * d) * id;
	}

	depth_test = glIsEnabled(GL_DEPTH_TEST);
	cull = glIsEnabled(GL_CULL_FACE);
	blend = glIsEnabled(GL_BLEND);
	glDepthMask(GL_TRUE);
	glClear(GL_DEPTH_BUFFER_BIT);        // the cockpit is always in front of the mine
	if (flat)
		draw_flat_picture();             // then only the screens go on top of it
	glEnable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);             // the model is double-sided
	glDisable(GL_BLEND);

	glUseProgram(Prog);
	glUniformMatrix4fv(U_mvp, 1, GL_FALSE, mvp);
	glUniformMatrix4fv(U_mv, 1, GL_FALSE, eye);
	glUniformMatrix3fv(U_nm, 1, GL_FALSE, nm);
	glUniform1i(U_base, 0); glUniform1i(U_norm, 1); glUniform1i(U_mr, 2); glUniform1i(U_hud, 3);
	glUniform3f(U_ambient, Min_light, Min_light, Min_light);
	glUniform3f(U_key, Key_light, Key_light, Key_light);
	glUniform3f(U_keydir, 0.25f, 0.9f, 0.35f);   // from above, slightly in front
	glUniform1f(U_hud_gain, Hud_state > 0 ? Hud_brightness : 0.0f);

	glActiveTexture(GL_TEXTURE3);
	glBindTexture(GL_TEXTURE_2D, Hud_state > 0 ? Hud_tex : 0);

	glEnableVertexAttribArray(A_POS);
	glEnableVertexAttribArray(A_NRM);
	glEnableVertexAttribArray(A_UV);
	glEnableVertexAttribArray(A_TAN);
	glEnableVertexAttribArray(A_BIT);
	for (i = 0; i < Num_parts; i++)
	{
		const c3d_part *p = &Parts[i];
		if (flat && !p->screen)
			continue;
		const GLuint tb = image_texture(p->base), tn = image_texture(p->norm), tm = image_texture(p->mr);

		glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, tb);
		glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, tn);
		glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, tm);
		glUniform1i(U_has_base, tb != 0);
		glUniform1i(U_has_norm, tn != 0);
		glUniform1i(U_has_mr, tm != 0);
		glUniform1i(U_screen, p->screen);
		glUniform4fv(U_color, 1, p->color);
		glUniform1f(U_metal, p->metal);
		glUniform1f(U_rough, p->rough);
		glVertexAttribPointer(A_POS, 3, GL_FLOAT, GL_FALSE, VSTRIDE * sizeof(float), &p->v[0]);
		glVertexAttribPointer(A_NRM, 3, GL_FLOAT, GL_FALSE, VSTRIDE * sizeof(float), &p->v[3]);
		glVertexAttribPointer(A_UV, 2, GL_FLOAT, GL_FALSE, VSTRIDE * sizeof(float), &p->v[6]);
		glVertexAttribPointer(A_TAN, 3, GL_FLOAT, GL_FALSE, VSTRIDE * sizeof(float), &p->v[8]);
		glVertexAttribPointer(A_BIT, 3, GL_FLOAT, GL_FALSE, VSTRIDE * sizeof(float), &p->v[11]);
		glDrawElements(GL_TRIANGLES, p->nidx, GL_UNSIGNED_INT, p->idx);
	}
	glDisableVertexAttribArray(A_POS);
	glDisableVertexAttribArray(A_NRM);
	glDisableVertexAttribArray(A_UV);
	glDisableVertexAttribArray(A_TAN);
	glDisableVertexAttribArray(A_BIT);
	glUseProgram(0);

	for (i = 3; i >= 0; i--)
	{
		glActiveTexture(GL_TEXTURE0 + i);
		glBindTexture(GL_TEXTURE_2D, 0);
	}
	if (blend) glEnable(GL_BLEND);
	if (cull) glEnable(GL_CULL_FACE);
	if (!depth_test) glDisable(GL_DEPTH_TEST);
}
