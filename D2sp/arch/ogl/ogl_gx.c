/*
 * ogl_gx: the game's fixed-function OpenGL on a core-profile context.
 * See include/ogl_gx.h for what is covered and why.
 *
 * Only core OpenGL 3.3 calls reach the driver from here (plus
 * ARB_buffer_storage and KHR_debug when the driver has them).
 */

#define OGL_GX_IMPL
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include "ogl_init.h"
#include "ogl_gx.h"
#include "console.h"
#include "dxxerror.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define GX_UNITS      4      /* fixed-function texture units emulated */
#define GX_GENERIC    16     /* generic vertex attributes tracked */
#define GX_MV_DEPTH   32
#define GX_PR_DEPTH   16
#define GX_TX_DEPTH   8
#define GX_ATTR_DEPTH 16
#define GX_RING_SEG   (8 * 1024 * 1024)
#define GX_RING_SEGS  3

/* ------------------------------------------------------------------------------------------------ */
/* state */

typedef struct {
	int on;
	GLint size;
	GLenum type;
	GLboolean norm;
	GLsizei stride;
	const char *ptr;     /* client pointer, or offset into buf */
	GLuint buf;          /* GL_ARRAY_BUFFER bound when the pointer was set */
} gx_array;

typedef struct {
	gx_array vtx, col, nrm, tc[GX_UNITS], gen[GX_GENERIC];
	int client_unit;
	GLuint array_buf;
} gx_client;

static struct {
	int ready;                       /* emulated state initialised */
	GLenum matrix_mode;
	int active_unit;                 /* glActiveTexture - GL_TEXTURE0 */
	float mv[GX_MV_DEPTH][16], pr[GX_PR_DEPTH][16], tx[GX_UNITS][GX_TX_DEPTH][16];
	int mv_top, pr_top, tx_top[GX_UNITS];
	unsigned mvpr_serial, tx_serial;
	float color[4];
	int tex2d[GX_UNITS];
	GLenum texenv[GX_UNITS];
	int alpha_on, fog_on, light_on, misc_on[16];
	GLenum alpha_func;
	float alpha_ref;
	gx_client cl;
	GLuint program;                  /* what the game bound; 0 = fixed function */
	int foreign_vao;                 /* someone else's VAO is bound: hands off */
} S;

/* GL objects of this context */
static GLuint gx_vao, gx_ff_prog, gx_ring;
static char *gx_ring_map;            /* persistent mapping, or NULL: glBufferSubData */
static size_t gx_ring_off;
static int gx_ring_seg;
static GLsync gx_ring_fence[GX_RING_SEGS];
static int gx_vao_on[GX_GENERIC];
static int gx_core, gx_ver_major, gx_ver_minor;
static char gx_desc[64];

/* debug output */
static volatile int gx_debug_count, gx_debug_off;

/* ------------------------------------------------------------------------------------------------ */
/* viewport */

static int gx_vp_track;
static GLint gx_vp_union[4];

void gxViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
	glViewport(x, y, w, h);
	if (gx_vp_track && w > 0 && h > 0)
	{
		if (gx_vp_union[2] <= 0 || gx_vp_union[3] <= 0)
		{
			gx_vp_union[0] = x; gx_vp_union[1] = y; gx_vp_union[2] = w; gx_vp_union[3] = h;
		}
		else
		{
			GLint x0 = x < gx_vp_union[0] ? x : gx_vp_union[0];
			GLint y0 = y < gx_vp_union[1] ? y : gx_vp_union[1];
			GLint x1 = x + w > gx_vp_union[0] + gx_vp_union[2] ? x + w : gx_vp_union[0] + gx_vp_union[2];
			GLint y1 = y + h > gx_vp_union[1] + gx_vp_union[3] ? y + h : gx_vp_union[1] + gx_vp_union[3];
			gx_vp_union[0] = x0; gx_vp_union[1] = y0; gx_vp_union[2] = x1 - x0; gx_vp_union[3] = y1 - y0;
		}
	}
}

/* on: start a new union from the current viewport */
void ogl_gx_track_viewports(int on)
{
	gx_vp_track = 0;
	if (on)
	{
		GLint vp[4];
		glGetIntegerv(GL_VIEWPORT, vp);
		gx_vp_union[2] = gx_vp_union[3] = 0;
		gx_vp_track = 1;
		gxViewport(vp[0], vp[1], vp[2], vp[3]);
	}
}

void ogl_gx_viewport_union(GLint rect[4])
{
	memcpy(rect, gx_vp_union, sizeof(gx_vp_union));
}

/* ------------------------------------------------------------------------------------------------ */
/* matrices (column-major, as OpenGL) */

static void m_identity(float *m)
{
	memset(m, 0, 16 * sizeof(float));
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void m_mul(float *out, const float *a, const float *b)
{
	float r[16];
	int c, k, w;
	for (c = 0; c < 4; c++)
		for (w = 0; w < 4; w++)
		{
			float s = 0;
			for (k = 0; k < 4; k++)
				s += a[k * 4 + w] * b[c * 4 + k];
			r[c * 4 + w] = s;
		}
	memcpy(out, r, sizeof(r));
}

static float *m_cur(void)
{
	switch (S.matrix_mode)
	{
		case GL_PROJECTION: return S.pr[S.pr_top];
		case GL_TEXTURE: return S.tx[S.active_unit][S.tx_top[S.active_unit]];
		default: return S.mv[S.mv_top];
	}
}

static void m_changed(void)
{
	if (S.matrix_mode == GL_TEXTURE)
		S.tx_serial++;
	else
		S.mvpr_serial++;
}

void gxMatrixMode(GLenum mode)
{
	if (mode == GL_PROJECTION || mode == GL_TEXTURE || mode == GL_MODELVIEW)
		S.matrix_mode = mode;
}

void gxLoadIdentity(void) { m_identity(m_cur()); m_changed(); }
void gxLoadMatrixf(const GLfloat *m) { memcpy(m_cur(), m, 16 * sizeof(float)); m_changed(); }
void gxMultMatrixf(const GLfloat *m) { m_mul(m_cur(), m_cur(), m); m_changed(); }

void gxPushMatrix(void)
{
	int *top, depth;
	float *base;
	switch (S.matrix_mode)
	{
		case GL_PROJECTION: top = &S.pr_top; depth = GX_PR_DEPTH; base = S.pr[0]; break;
		case GL_TEXTURE: top = &S.tx_top[S.active_unit]; depth = GX_TX_DEPTH; base = S.tx[S.active_unit][0]; break;
		default: top = &S.mv_top; depth = GX_MV_DEPTH; base = S.mv[0]; break;
	}
	if (*top + 1 >= depth)
		return; /* GL_STACK_OVERFLOW: the matrix stays as it is */
	memcpy(base + (*top + 1) * 16, base + *top * 16, 16 * sizeof(float));
	(*top)++;
}

void gxPopMatrix(void)
{
	int *top;
	switch (S.matrix_mode)
	{
		case GL_PROJECTION: top = &S.pr_top; break;
		case GL_TEXTURE: top = &S.tx_top[S.active_unit]; break;
		default: top = &S.mv_top; break;
	}
	if (*top == 0)
		return; /* GL_STACK_UNDERFLOW */
	(*top)--;
	m_changed();
}

void gxOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	float m[16];
	m_identity(m);
	m[0] = (float)(2.0 / (r - l));
	m[5] = (float)(2.0 / (t - b));
	m[10] = (float)(-2.0 / (f - n));
	m[12] = (float)(-(r + l) / (r - l));
	m[13] = (float)(-(t + b) / (t - b));
	m[14] = (float)(-(f + n) / (f - n));
	gxMultMatrixf(m);
}

void gxFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f)
{
	float m[16];
	memset(m, 0, sizeof(m));
	m[0] = (float)(2.0 * n / (r - l));
	m[5] = (float)(2.0 * n / (t - b));
	m[8] = (float)((r + l) / (r - l));
	m[9] = (float)((t + b) / (t - b));
	m[10] = (float)(-(f + n) / (f - n));
	m[11] = -1.0f;
	m[14] = (float)(-2.0 * f * n / (f - n));
	gxMultMatrixf(m);
}

/* what gluPerspective did */
void gxPerspective(GLdouble fovy, GLdouble aspect, GLdouble zn, GLdouble zf)
{
	double ymax = zn * tan(fovy * M_PI / 360.0), xmax = ymax * aspect;
	gxFrustum(-xmax, xmax, -ymax, ymax, zn, zf);
}

void gxScalef(GLfloat x, GLfloat y, GLfloat z)
{
	float m[16];
	m_identity(m);
	m[0] = x; m[5] = y; m[10] = z;
	gxMultMatrixf(m);
}

void gxTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
	float m[16];
	m_identity(m);
	m[12] = x; m[13] = y; m[14] = z;
	gxMultMatrixf(m);
}

/* ------------------------------------------------------------------------------------------------ */
/* programs: the fixed-function stand-in, and the gx_ uniforms of every program that draws */

static const char *gx_ff_vs =
	GX_GLSL_VERSION
	"layout(location = 0) in vec4 gx_Vertex;\n"
	"layout(location = 1) in vec4 gx_Color;\n"
	"layout(location = 2) in vec4 gx_MultiTexCoord0;\n"
	"uniform mat4 gx_MVP;\n"
	"uniform mat4 gx_TexMatrix;\n"
	"out vec4 v_color;\n"
	"out vec4 v_tex;\n"
	"void main() {\n"
	"  gl_Position = gx_MVP * gx_Vertex;\n"
	"  v_color = clamp(gx_Color, 0.0, 1.0);\n"   /* the fixed pipeline clamped vertex colours */
	"  v_tex = gx_TexMatrix * gx_MultiTexCoord0;\n"
	"}\n";

static const char *gx_ff_fs =
	GX_GLSL_VERSION
	"in vec4 v_color;\n"
	"in vec4 v_tex;\n"
	"uniform sampler2D gx_Tex0;\n"
	"uniform int gx_TexMode;\n"            /* 0 off, 1 GL_MODULATE, 2 GL_REPLACE */
	GX_GLSL_ALPHA_TEST
	"out vec4 gx_FragColor;\n"
	"void main() {\n"
	"  vec4 c = v_color;\n"
	"  if (gx_TexMode != 0) {\n"
	"    vec4 t = texture(gx_Tex0, v_tex.xy / (v_tex.w != 0.0 ? v_tex.w : 1.0));\n"
	"    c = (gx_TexMode == 2) ? t : c * t;\n"
	"  }\n"
	"  if (!gx_alpha_pass(c.a)) discard;\n"
	"  gx_FragColor = c;\n"
	"}\n";

typedef struct {
	GLuint prog;
	GLint mvp, mv, pr, nm, txm, texmode, afunc, aref;
	unsigned mvpr_serial, tx_serial;
	int texmode_v, afunc_v;
	float aref_v;
	int fresh;
} gx_prog;

#define GX_MAX_PROGS 64
static gx_prog gx_progs[GX_MAX_PROGS];
static int gx_nprogs, gx_last_prog;

static void gx_forget_prog(GLuint p)
{
	int i;
	for (i = 0; i < gx_nprogs; i++)
		if (gx_progs[i].prog == p)
		{
			gx_progs[i] = gx_progs[--gx_nprogs];
			gx_last_prog = 0;
			return;
		}
}

static gx_prog *gx_find_prog(GLuint p)
{
	gx_prog *e;
	int i;
	if (gx_last_prog < gx_nprogs && gx_progs[gx_last_prog].prog == p)
		return &gx_progs[gx_last_prog];
	for (i = 0; i < gx_nprogs; i++)
		if (gx_progs[i].prog == p)
			return &gx_progs[gx_last_prog = i];
	if (gx_nprogs == GX_MAX_PROGS)
		gx_nprogs = 0;
	e = &gx_progs[gx_last_prog = gx_nprogs++];
	memset(e, 0, sizeof(*e));
	e->prog = p;
	e->mvp = glGetUniformLocation(p, "gx_MVP");
	e->mv = glGetUniformLocation(p, "gx_ModelView");
	e->pr = glGetUniformLocation(p, "gx_Projection");
	e->nm = glGetUniformLocation(p, "gx_NormalMatrix");
	e->txm = glGetUniformLocation(p, "gx_TexMatrix");
	e->texmode = glGetUniformLocation(p, "gx_TexMode");
	e->afunc = glGetUniformLocation(p, "gx_AlphaFunc");
	e->aref = glGetUniformLocation(p, "gx_AlphaRef");
	e->fresh = 1;
	return e;
}

static int gx_alpha_code(void)
{
	if (!S.alpha_on)
		return 0;
	switch (S.alpha_func)
	{
		case GL_NEVER: return 1;
		case GL_LESS: return 2;
		case GL_EQUAL: return 3;
		case GL_LEQUAL: return 4;
		case GL_GREATER: return 5;
		case GL_NOTEQUAL: return 6;
		case GL_GEQUAL: return 7;
		default: return 0;
	}
}

static void gx_normal_matrix(const float *m, float *n)
{
	/* inverse transpose of the upper 3x3 */
	float a = m[0], b = m[4], c = m[8], d = m[1], e = m[5], f = m[9], g = m[2], h = m[6], i = m[10];
	float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
	float det = a * A + b * B + c * C, s;
	if (fabsf(det) < 1e-20f)
		det = 1.0f;
	s = 1.0f / det;
	/* transpose(inverse) = cofactor matrix / det; n is column-major: n[col * 3 + row] */
	n[0] = A * s;                    n[3] = B * s;                   n[6] = C * s;
	n[1] = -(b * i - c * h) * s;     n[4] = (a * i - c * g) * s;     n[7] = -(a * h - b * g) * s;
	n[2] = (b * f - c * e) * s;      n[5] = -(a * f - c * d) * s;    n[8] = (a * e - b * d) * s;
}

static void gx_update_uniforms(GLuint p)
{
	gx_prog *e = gx_find_prog(p);
	int texmode = S.tex2d[0] ? (S.texenv[0] == GL_REPLACE ? 2 : 1) : 0;
	int afunc = gx_alpha_code();

	if (e->fresh || e->mvpr_serial != S.mvpr_serial)
	{
		const float *mv = S.mv[S.mv_top], *pr = S.pr[S.pr_top];
		if (e->mvp >= 0)
		{
			float mvp[16];
			m_mul(mvp, pr, mv);
			glUniformMatrix4fv(e->mvp, 1, GL_FALSE, mvp);
		}
		if (e->mv >= 0)
			glUniformMatrix4fv(e->mv, 1, GL_FALSE, mv);
		if (e->pr >= 0)
			glUniformMatrix4fv(e->pr, 1, GL_FALSE, pr);
		if (e->nm >= 0)
		{
			float nm[9];
			gx_normal_matrix(mv, nm);
			glUniformMatrix3fv(e->nm, 1, GL_FALSE, nm);
		}
		e->mvpr_serial = S.mvpr_serial;
	}
	if (e->txm >= 0 && (e->fresh || e->tx_serial != S.tx_serial))
	{
		glUniformMatrix4fv(e->txm, 1, GL_FALSE, S.tx[0][S.tx_top[0]]);
		e->tx_serial = S.tx_serial;
	}
	if (e->texmode >= 0 && (e->fresh || e->texmode_v != texmode))
		glUniform1i(e->texmode, e->texmode_v = texmode);
	if (e->afunc >= 0 && (e->fresh || e->afunc_v != afunc))
		glUniform1i(e->afunc, e->afunc_v = afunc);
	if (e->aref >= 0 && (e->fresh || e->aref_v != S.alpha_ref))
		glUniform1f(e->aref, e->aref_v = S.alpha_ref);
	e->fresh = 0;
}

static GLuint gx_compile(GLenum type, const char *src)
{
	char log[2048];
	GLint ok = 0;
	GLuint sh = glCreateShader(type);
	glShaderSource(sh, 1, &src, NULL);
	glCompileShader(sh);
	glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		glGetShaderInfoLog(sh, sizeof(log), NULL, log);
		Error("OpenGL: the fixed-function shader did not compile: %s", log);
	}
	return sh;
}

static void gx_make_ff_prog(void)
{
	char log[2048];
	GLint ok = 0;
	GLuint vs = gx_compile(GL_VERTEX_SHADER, gx_ff_vs), fs = gx_compile(GL_FRAGMENT_SHADER, gx_ff_fs);
	gx_ff_prog = glCreateProgram();
	glAttachShader(gx_ff_prog, vs);
	glAttachShader(gx_ff_prog, fs);
	glLinkProgram(gx_ff_prog);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glGetProgramiv(gx_ff_prog, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		glGetProgramInfoLog(gx_ff_prog, sizeof(log), NULL, log);
		Error("OpenGL: the fixed-function shader did not link: %s", log);
	}
	glUseProgram(gx_ff_prog);
	glUniform1i(glGetUniformLocation(gx_ff_prog, "gx_Tex0"), 0);
}

/* ------------------------------------------------------------------------------------------------ */
/* streaming vertex data */

static int gx_type_size(GLenum type)
{
	switch (type)
	{
		case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
		case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: return 2;
		case GL_DOUBLE: return 8;
		default: return 4;
	}
}

static void gx_make_ring(void)
{
	int i;
	glGenBuffers(1, &gx_ring);
	glBindBuffer(GL_ARRAY_BUFFER, gx_ring);
	gx_ring_map = NULL;
	if (GLEW_ARB_buffer_storage && glBufferStorage && glMapBufferRange)
	{
		const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
		glBufferStorage(GL_ARRAY_BUFFER, (GLsizeiptr)GX_RING_SEG * GX_RING_SEGS, NULL, flags);
		gx_ring_map = (char *)glMapBufferRange(GL_ARRAY_BUFFER, 0, (GLsizeiptr)GX_RING_SEG * GX_RING_SEGS, flags);
		if (!gx_ring_map)
		{
			/* fall back to a mutable buffer */
			glDeleteBuffers(1, &gx_ring);
			glGenBuffers(1, &gx_ring);
			glBindBuffer(GL_ARRAY_BUFFER, gx_ring);
		}
	}
	if (!gx_ring_map)
		glBufferData(GL_ARRAY_BUFFER, GX_RING_SEG, NULL, GL_STREAM_DRAW);
	gx_ring_off = 0;
	gx_ring_seg = 0;
	for (i = 0; i < GX_RING_SEGS; i++)
		gx_ring_fence[i] = 0;
	glBindBuffer(GL_ARRAY_BUFFER, S.cl.array_buf);
}

/* Room for n bytes in the ring; the ring buffer must be bound to GL_ARRAY_BUFFER. -1: too big. */
static long gx_ring_reserve(size_t n)
{
	long off;
	n = (n + 15) & ~(size_t)15;
	if (n > GX_RING_SEG)
		return -1;
	if (gx_ring_map)
	{
		if (gx_ring_off + n > (size_t)(gx_ring_seg + 1) * GX_RING_SEG)
		{
			gx_ring_fence[gx_ring_seg] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
			gx_ring_seg = (gx_ring_seg + 1) % GX_RING_SEGS;
			if (gx_ring_fence[gx_ring_seg])
			{
				glClientWaitSync(gx_ring_fence[gx_ring_seg], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
				glDeleteSync(gx_ring_fence[gx_ring_seg]);
				gx_ring_fence[gx_ring_seg] = 0;
			}
			gx_ring_off = (size_t)gx_ring_seg * GX_RING_SEG;
		}
	}
	else if (gx_ring_off + n > GX_RING_SEG)
	{
		glBufferData(GL_ARRAY_BUFFER, GX_RING_SEG, NULL, GL_STREAM_DRAW); /* orphan */
		gx_ring_off = 0;
	}
	off = (long)gx_ring_off;
	gx_ring_off += n;
	return off;
}

static void gx_ring_write(long off, const void *data, size_t n)
{
	if (gx_ring_map)
		memcpy(gx_ring_map + off, data, n);
	else
		glBufferSubData(GL_ARRAY_BUFFER, off, (GLsizeiptr)n, data);
}

static const gx_array *gx_legacy_for(const gx_client *c, int loc)
{
	const gx_array *a;
	switch (loc)
	{
		case GX_ATTR_VERTEX: a = &c->vtx; break;
		case GX_ATTR_COLOR: a = &c->col; break;
		case GX_ATTR_TEXCOORD0: a = &c->tc[0]; break;
		case GX_ATTR_TEXCOORD1: a = &c->tc[1]; break;
		case GX_ATTR_NORMAL: a = &c->nrm; break;
		default: return NULL;
	}
	return a->on ? a : NULL;
}

static void gx_attr_off(int loc)
{
	static const float zero1[4] = { 0, 0, 0, 1 }, normal[4] = { 0, 0, 1, 0 };
	if (gx_vao_on[loc])
	{
		glDisableVertexAttribArray(loc);
		gx_vao_on[loc] = 0;
	}
	/* the "current" value of a missing array, as the fixed pipeline had */
	if (loc == GX_ATTR_COLOR)
		glVertexAttrib4fv(loc, S.color);
	else if (loc == GX_ATTR_NORMAL)
		glVertexAttrib4fv(loc, normal);
	else if (loc <= GX_ATTR_TEXCOORD1)
		glVertexAttrib4fv(loc, zero1);
}

/* Draws first..first+count-1 with the arrays of c (generic arrays too when use_generic). */
static void gx_draw_core(GLenum mode, GLint first, GLsizei count, const gx_client *c, int use_generic)
{
	const gx_array *src[GX_GENERIC];
	long off[GX_GENERIC];
	GLuint *idx = NULL;
	long idx_off = -1;
	int loc, have_client = 0;
	GLsizei nidx = 0;

	if (gx_debug_off == 1)
	{
		glDisable(GL_DEBUG_OUTPUT);
		gx_debug_off = 2;
	}

	/* modes the core profile dropped */
	if (mode == GL_POLYGON)
		mode = GL_TRIANGLE_FAN;
	else if (mode == GL_QUAD_STRIP)
		mode = GL_TRIANGLE_STRIP;
	else if (mode == GL_QUADS)
	{
		if (count == 4)
			mode = GL_TRIANGLE_FAN;
		else
		{
			int q, nq = count / 4;
			if (!nq)
				return;
			nidx = nq * 6;
			idx = (GLuint *)malloc(nidx * sizeof(GLuint));
			if (!idx)
				return;
			for (q = 0; q < nq; q++)
			{
				GLuint b = q * 4;
				idx[q * 6 + 0] = b; idx[q * 6 + 1] = b + 1; idx[q * 6 + 2] = b + 2;
				idx[q * 6 + 3] = b; idx[q * 6 + 4] = b + 2; idx[q * 6 + 5] = b + 3;
			}
			mode = GL_TRIANGLES;
		}
	}

	for (loc = 0; loc < GX_GENERIC; loc++)
	{
		src[loc] = (use_generic && c->gen[loc].on) ? &c->gen[loc] : gx_legacy_for(c, loc);
		if (src[loc] && !src[loc]->buf)
			have_client = 1;
	}

	glBindBuffer(GL_ARRAY_BUFFER, gx_ring);
	if (have_client)
		for (loc = 0; loc < GX_GENERIC; loc++)
		{
			const gx_array *a = src[loc];
			size_t esize, stride, n;
			if (!a || a->buf)
				continue;
			esize = (size_t)a->size * gx_type_size(a->type);
			stride = a->stride ? (size_t)a->stride : esize;
			n = (size_t)(count - 1) * stride + esize;
			off[loc] = gx_ring_reserve(n);
			if (off[loc] < 0)
			{
				free(idx);
				glBindBuffer(GL_ARRAY_BUFFER, S.cl.array_buf);
				return;
			}
			gx_ring_write(off[loc], a->ptr + (size_t)first * stride, n);
		}
	if (idx)
	{
		idx_off = gx_ring_reserve(nidx * sizeof(GLuint));
		if (idx_off < 0)
		{
			free(idx);
			glBindBuffer(GL_ARRAY_BUFFER, S.cl.array_buf);
			return;
		}
		gx_ring_write(idx_off, idx, nidx * sizeof(GLuint));
		free(idx);
	}

	for (loc = 0; loc < GX_GENERIC; loc++)
	{
		const gx_array *a = src[loc];
		size_t stride;
		GLboolean norm;
		if (!a)
		{
			if (gx_vao_on[loc] || loc <= GX_ATTR_NORMAL)
				gx_attr_off(loc);
			continue;
		}
		stride = a->stride ? (size_t)a->stride : (size_t)a->size * gx_type_size(a->type);
		norm = a->norm;
		if (a->buf)
		{
			glBindBuffer(GL_ARRAY_BUFFER, a->buf);
			glVertexAttribPointer(loc, a->size, a->type, norm, (GLsizei)stride, a->ptr + (size_t)first * stride);
		}
		else
		{
			glBindBuffer(GL_ARRAY_BUFFER, gx_ring);
			glVertexAttribPointer(loc, a->size, a->type, norm, (GLsizei)stride, (const void *)(size_t)off[loc]);
		}
		if (!gx_vao_on[loc])
		{
			glEnableVertexAttribArray(loc);
			gx_vao_on[loc] = 1;
		}
	}

	gx_update_uniforms(S.program ? S.program : gx_ff_prog);

	if (idx_off >= 0)
	{
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gx_ring);
		glDrawElements(mode, nidx, GL_UNSIGNED_INT, (const void *)(size_t)idx_off);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	}
	else
		glDrawArrays(mode, 0, count);

	glBindBuffer(GL_ARRAY_BUFFER, S.cl.array_buf);
}

void gxDrawArrays(GLenum mode, GLint first, GLsizei count)
{
	if (count <= 0)
		return;
	if (S.foreign_vao)
	{
		glDrawArrays(mode, first, count);
		return;
	}
	gx_draw_core(mode, first, count, &S.cl, 1);
}

/* ------------------------------------------------------------------------------------------------ */
/* immediate mode */

typedef struct { float pos[4], col[4], tex[4]; } gx_ivert;
static gx_ivert *gx_imm;
static int gx_imm_n, gx_imm_cap, gx_imm_active;
static GLenum gx_imm_mode;
static float gx_imm_tex[4] = { 0, 0, 0, 1 };

void gxBegin(GLenum mode)
{
	gx_imm_mode = mode;
	gx_imm_n = 0;
	gx_imm_active = 1;
}

static void gx_imm_vertex(float x, float y, float z)
{
	gx_ivert *v;
	if (!gx_imm_active)
		return;
	if (gx_imm_n == gx_imm_cap)
	{
		int cap = gx_imm_cap ? gx_imm_cap * 2 : 64;
		gx_ivert *p = (gx_ivert *)realloc(gx_imm, cap * sizeof(gx_ivert));
		if (!p)
			return;
		gx_imm = p;
		gx_imm_cap = cap;
	}
	v = &gx_imm[gx_imm_n++];
	v->pos[0] = x; v->pos[1] = y; v->pos[2] = z; v->pos[3] = 1.0f;
	memcpy(v->col, S.color, sizeof(v->col));
	memcpy(v->tex, gx_imm_tex, sizeof(v->tex));
}

void gxVertex2f(GLfloat x, GLfloat y) { gx_imm_vertex(x, y, 0.0f); }
void gxVertex3f(GLfloat x, GLfloat y, GLfloat z) { gx_imm_vertex(x, y, z); }

void gxTexCoord2f(GLfloat s, GLfloat t)
{
	gx_imm_tex[0] = s; gx_imm_tex[1] = t; gx_imm_tex[2] = 0.0f; gx_imm_tex[3] = 1.0f;
}

void gxColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
	S.color[0] = r; S.color[1] = g; S.color[2] = b; S.color[3] = a;
}

void gxColor3f(GLfloat r, GLfloat g, GLfloat b) { gxColor4f(r, g, b, 1.0f); }

void gxEnd(void)
{
	gx_client c;
	if (!gx_imm_active)
		return;
	gx_imm_active = 0;
	if (!gx_imm_n || S.foreign_vao)
		return;
	memset(&c, 0, sizeof(c));
	c.array_buf = S.cl.array_buf;
	c.vtx.on = 1; c.vtx.size = 4; c.vtx.type = GL_FLOAT; c.vtx.stride = sizeof(gx_ivert); c.vtx.ptr = (const char *)gx_imm->pos;
	c.col.on = 1; c.col.size = 4; c.col.type = GL_FLOAT; c.col.stride = sizeof(gx_ivert); c.col.ptr = (const char *)gx_imm->col;
	c.tc[0].on = 1; c.tc[0].size = 4; c.tc[0].type = GL_FLOAT; c.tc[0].stride = sizeof(gx_ivert); c.tc[0].ptr = (const char *)gx_imm->tex;
	gx_draw_core(gx_imm_mode, 0, gx_imm_n, &c, 0);
}

/* ------------------------------------------------------------------------------------------------ */
/* client arrays */

static gx_array *gx_client_array(GLenum array)
{
	switch (array)
	{
		case GL_VERTEX_ARRAY: return &S.cl.vtx;
		case GL_COLOR_ARRAY: return &S.cl.col;
		case GL_NORMAL_ARRAY: return &S.cl.nrm;
		case GL_TEXTURE_COORD_ARRAY: return &S.cl.tc[S.cl.client_unit];
		default: return NULL;
	}
}

void gxEnableClientState(GLenum array) { gx_array *a = gx_client_array(array); if (a) a->on = 1; }
void gxDisableClientState(GLenum array) { gx_array *a = gx_client_array(array); if (a) a->on = 0; }

static void gx_set_array(gx_array *a, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void *ptr)
{
	a->size = size;
	a->type = type;
	a->norm = norm;
	a->stride = stride;
	a->ptr = (const char *)ptr;
	a->buf = S.cl.array_buf;
}

void gxVertexPointer(GLint size, GLenum type, GLsizei stride, const void *ptr) { gx_set_array(&S.cl.vtx, size, type, GL_FALSE, stride, ptr); }
void gxColorPointer(GLint size, GLenum type, GLsizei stride, const void *ptr) { gx_set_array(&S.cl.col, size, type, type != GL_FLOAT && type != GL_DOUBLE, stride, ptr); }
void gxTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *ptr) { gx_set_array(&S.cl.tc[S.cl.client_unit], size, type, GL_FALSE, stride, ptr); }
void gxNormalPointer(GLenum type, GLsizei stride, const void *ptr) { gx_set_array(&S.cl.nrm, 3, type, type != GL_FLOAT && type != GL_DOUBLE, stride, ptr); }

static gx_client gx_client_stack[GX_ATTR_DEPTH];
static int gx_client_top;

void gxPushClientAttrib(GLbitfield mask)
{
	(void)mask; /* only vertex-array state exists here */
	if (gx_client_top < GX_ATTR_DEPTH)
		gx_client_stack[gx_client_top++] = S.cl;
}

void gxPopClientAttrib(void)
{
	if (!gx_client_top)
		return;
	S.cl = gx_client_stack[--gx_client_top];
	glBindBuffer(GL_ARRAY_BUFFER, S.cl.array_buf);
}

/* entry points GLEW reaches through pointers */

static void gxActiveTexture(GLenum unit)
{
	int u = (int)unit - GL_TEXTURE0;
	S.active_unit = (u >= 0 && u < GX_UNITS) ? u : 0;
	glActiveTexture(unit);
}

static void gxClientActiveTexture(GLenum unit)
{
	int u = (int)unit - GL_TEXTURE0;
	S.cl.client_unit = (u >= 0 && u < GX_UNITS) ? u : 0;
}

static void gxUseProgram(GLuint p)
{
	S.program = p;
	glUseProgram(p ? p : gx_ff_prog);
}

static void gxBindVertexArray(GLuint v)
{
	if (!v || v == gx_vao)
	{
		glBindVertexArray(gx_vao);
		S.foreign_vao = 0;
	}
	else
	{
		glBindVertexArray(v);
		S.foreign_vao = 1;
	}
}

static void gxLinkProgram(GLuint p) { gx_forget_prog(p); glLinkProgram(p); }

static void gxDeleteProgram(GLuint p)
{
	gx_forget_prog(p);
	if (p && p == S.program)
		gxUseProgram(0);
	glDeleteProgram(p);
}

static void gxEnableVertexAttribArray(GLuint i)
{
	if (S.foreign_vao)
		glEnableVertexAttribArray(i);
	else if (i < GX_GENERIC)
		S.cl.gen[i].on = 1;
}

static void gxDisableVertexAttribArray(GLuint i)
{
	if (S.foreign_vao)
		glDisableVertexAttribArray(i);
	else if (i < GX_GENERIC)
		S.cl.gen[i].on = 0;
}

static void gxBindBuffer(GLenum target, GLuint b)
{
	if (target == GL_ARRAY_BUFFER)
		S.cl.array_buf = b;
	glBindBuffer(target, b);
}

static void gxVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void *ptr)
{
	if (S.foreign_vao)
		glVertexAttribPointer(i, size, type, norm, stride, ptr);
	else if (i < GX_GENERIC)
		gx_set_array(&S.cl.gen[i], size, type, norm, stride, ptr);
}

gx_enum_fp gxActiveTexture_p = gxActiveTexture, gxClientActiveTexture_p = gxClientActiveTexture;
gx_uint_fp gxUseProgram_p = gxUseProgram, gxBindVertexArray_p = gxBindVertexArray, gxLinkProgram_p = gxLinkProgram, gxDeleteProgram_p = gxDeleteProgram;
gx_uint_fp gxEnableVertexAttribArray_p = gxEnableVertexAttribArray, gxDisableVertexAttribArray_p = gxDisableVertexAttribArray;
gx_enum_uint_fp gxBindBuffer_p = gxBindBuffer;
gx_attrib_fp gxVertexAttribPointer_p = gxVertexAttribPointer;

/* ------------------------------------------------------------------------------------------------ */
/* enables and other fixed-function state */

/* capabilities that only exist in the fixed pipeline: kept here, never sent */
static int *gx_emulated_cap(GLenum cap)
{
	switch (cap)
	{
		case GL_TEXTURE_2D: return &S.tex2d[S.active_unit];
		case GL_ALPHA_TEST: return &S.alpha_on;
		case GL_FOG: return &S.fog_on;
		case GL_LIGHTING: return &S.light_on;
		case GL_NORMALIZE: return &S.misc_on[0];
		case GL_COLOR_MATERIAL: return &S.misc_on[1];
		case GL_TEXTURE_1D: return &S.misc_on[2];
		case GL_POINT_SMOOTH: return &S.misc_on[3];
		case GL_TEXTURE_GEN_S: return &S.misc_on[4];
		case GL_TEXTURE_GEN_T: return &S.misc_on[5];
		case GL_LIGHT0: case GL_LIGHT1: case GL_LIGHT2: case GL_LIGHT3:
		case GL_LIGHT4: case GL_LIGHT5: case GL_LIGHT6: case GL_LIGHT7:
			return &S.misc_on[6 + (cap - GL_LIGHT0)];
		default: return NULL;
	}
}

void gxEnable(GLenum cap)
{
	int *e = gx_emulated_cap(cap);
	if (e)
		*e = 1;
	else
		glEnable(cap);
}

void gxDisable(GLenum cap)
{
	int *e = gx_emulated_cap(cap);
	if (e)
		*e = 0;
	else
		glDisable(cap);
}

GLboolean gxIsEnabled(GLenum cap)
{
	int *e = gx_emulated_cap(cap);
	gx_array *a;
	if (e)
		return *e ? GL_TRUE : GL_FALSE;
	a = gx_client_array(cap);
	if (a)
		return a->on ? GL_TRUE : GL_FALSE;
	return glIsEnabled(cap);
}

void gxAlphaFunc(GLenum func, GLclampf ref)
{
	S.alpha_func = func;
	S.alpha_ref = ref < 0 ? 0 : ref > 1 ? 1 : ref;
}

void gxTexEnvi(GLenum target, GLenum pname, GLint param)
{
	if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
		S.texenv[S.active_unit] = (GLenum)param;
}

void gxShadeModel(GLenum mode) { (void)mode; /* always smooth */ }

void gxHint(GLenum target, GLenum mode)
{
	switch (target)
	{
		case GL_PERSPECTIVE_CORRECTION_HINT: /* always perspective correct */
		case GL_POINT_SMOOTH_HINT:
		case GL_FOG_HINT:
		case GL_GENERATE_MIPMAP_HINT:
			return;
		default:
			glHint(target, mode);
	}
}

void gxPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities)
{
	(void)n; (void)textures; (void)priorities; /* the driver decides residency */
}

/* glPushAttrib / glPopAttrib */
typedef struct {
	GLbitfield mask;
	float color[4];
	int tex2d[GX_UNITS], alpha_on, fog_on, light_on, misc_on[16];
	GLenum alpha_func, texenv[GX_UNITS], matrix_mode;
	float alpha_ref;
	GLboolean blend, depth, cull, scissor, stencil, msaa, srgb, dither;
	GLint bsrc, bdst, bsrca, bdsta, depth_func, cull_mode, front_face, draw_buf, draw_fb;
	GLboolean depth_mask, cmask[4];
	GLfloat clear[4], clear_depth, depth_range[2], line_width;
	GLint viewport[4], scissor_box[4];
	int active_unit;
	GLint tex_bind[GX_UNITS];
} gx_attr;

static gx_attr gx_attr_stack[GX_ATTR_DEPTH];
static int gx_attr_top;

static void gx_set(GLenum cap, GLboolean on) { if (on) glEnable(cap); else glDisable(cap); }

void gxPushAttrib(GLbitfield mask)
{
	gx_attr *a;
	int u;
	if (gx_attr_top == GX_ATTR_DEPTH)
		return;
	a = &gx_attr_stack[gx_attr_top++];
	a->mask = mask;
	memcpy(a->color, S.color, sizeof(a->color));
	memcpy(a->tex2d, S.tex2d, sizeof(a->tex2d));
	memcpy(a->misc_on, S.misc_on, sizeof(a->misc_on));
	memcpy(a->texenv, S.texenv, sizeof(a->texenv));
	a->alpha_on = S.alpha_on; a->fog_on = S.fog_on; a->light_on = S.light_on;
	a->alpha_func = S.alpha_func; a->alpha_ref = S.alpha_ref;
	a->matrix_mode = S.matrix_mode;
	a->active_unit = S.active_unit;
	a->blend = glIsEnabled(GL_BLEND);
	a->depth = glIsEnabled(GL_DEPTH_TEST);
	a->cull = glIsEnabled(GL_CULL_FACE);
	a->scissor = glIsEnabled(GL_SCISSOR_TEST);
	a->stencil = glIsEnabled(GL_STENCIL_TEST);
	a->msaa = glIsEnabled(GL_MULTISAMPLE);
	a->srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
	a->dither = glIsEnabled(GL_DITHER);
	glGetIntegerv(GL_BLEND_SRC_RGB, &a->bsrc);
	glGetIntegerv(GL_BLEND_DST_RGB, &a->bdst);
	glGetIntegerv(GL_BLEND_SRC_ALPHA, &a->bsrca);
	glGetIntegerv(GL_BLEND_DST_ALPHA, &a->bdsta);
	glGetIntegerv(GL_DEPTH_FUNC, &a->depth_func);
	glGetIntegerv(GL_CULL_FACE_MODE, &a->cull_mode);
	glGetIntegerv(GL_FRONT_FACE, &a->front_face);
	glGetIntegerv(GL_DRAW_BUFFER, &a->draw_buf);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &a->draw_fb);
	glGetBooleanv(GL_DEPTH_WRITEMASK, &a->depth_mask);
	glGetBooleanv(GL_COLOR_WRITEMASK, a->cmask);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, a->clear);
	glGetFloatv(GL_DEPTH_CLEAR_VALUE, &a->clear_depth);
	glGetFloatv(GL_DEPTH_RANGE, a->depth_range);
	glGetFloatv(GL_LINE_WIDTH, &a->line_width);
	glGetIntegerv(GL_VIEWPORT, a->viewport);
	glGetIntegerv(GL_SCISSOR_BOX, a->scissor_box);
	if (mask & GL_TEXTURE_BIT)
	{
		for (u = 0; u < GX_UNITS; u++)
		{
			glActiveTexture(GL_TEXTURE0 + u);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &a->tex_bind[u]);
		}
		glActiveTexture(GL_TEXTURE0 + S.active_unit);
	}
}

void gxPopAttrib(void)
{
	gx_attr *a;
	GLbitfield m;
	int u;
	if (!gx_attr_top)
		return;
	a = &gx_attr_stack[--gx_attr_top];
	m = a->mask;
	if (m & GL_CURRENT_BIT)
		memcpy(S.color, a->color, sizeof(S.color));
	if (m & (GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT))
	{
		S.alpha_on = a->alpha_on;
		gx_set(GL_BLEND, a->blend);
		gx_set(GL_DITHER, a->dither);
		gx_set(GL_FRAMEBUFFER_SRGB, a->srgb);
	}
	if (m & GL_ENABLE_BIT)
	{
		memcpy(S.tex2d, a->tex2d, sizeof(S.tex2d));
		memcpy(S.misc_on, a->misc_on, sizeof(S.misc_on));
		S.fog_on = a->fog_on;
		S.light_on = a->light_on;
		gx_set(GL_DEPTH_TEST, a->depth);
		gx_set(GL_CULL_FACE, a->cull);
		gx_set(GL_SCISSOR_TEST, a->scissor);
		gx_set(GL_STENCIL_TEST, a->stencil);
		gx_set(GL_MULTISAMPLE, a->msaa);
	}
	if (m & GL_COLOR_BUFFER_BIT)
	{
		GLint fb = 0;
		S.alpha_func = a->alpha_func;
		S.alpha_ref = a->alpha_ref;
		glBlendFuncSeparate(a->bsrc, a->bdst, a->bsrca, a->bdsta);
		glColorMask(a->cmask[0], a->cmask[1], a->cmask[2], a->cmask[3]);
		glClearColor(a->clear[0], a->clear[1], a->clear[2], a->clear[3]);
		/* the draw buffer belongs to the framebuffer it was read from */
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
		if (fb == a->draw_fb)
			glDrawBuffer(a->draw_buf);
	}
	if (m & GL_DEPTH_BUFFER_BIT)
	{
		gx_set(GL_DEPTH_TEST, a->depth);
		glDepthFunc(a->depth_func);
		glDepthMask(a->depth_mask);
		glClearDepth(a->clear_depth);
	}
	if (m & GL_VIEWPORT_BIT)
	{
		glViewport(a->viewport[0], a->viewport[1], a->viewport[2], a->viewport[3]);
		glDepthRange(a->depth_range[0], a->depth_range[1]);
	}
	if (m & GL_SCISSOR_BIT)
	{
		gx_set(GL_SCISSOR_TEST, a->scissor);
		glScissor(a->scissor_box[0], a->scissor_box[1], a->scissor_box[2], a->scissor_box[3]);
	}
	if (m & GL_POLYGON_BIT)
	{
		gx_set(GL_CULL_FACE, a->cull);
		glCullFace(a->cull_mode);
		glFrontFace(a->front_face);
	}
	if (m & GL_LINE_BIT)
		glLineWidth(a->line_width);
	if (m & GL_MULTISAMPLE_BIT)
		gx_set(GL_MULTISAMPLE, a->msaa);
	if (m & GL_STENCIL_BUFFER_BIT)
		gx_set(GL_STENCIL_TEST, a->stencil);
	if (m & GL_TRANSFORM_BIT)
		S.matrix_mode = a->matrix_mode;
	if (m & GL_TEXTURE_BIT)
	{
		memcpy(S.tex2d, a->tex2d, sizeof(S.tex2d));
		memcpy(S.texenv, a->texenv, sizeof(S.texenv));
		for (u = 0; u < GX_UNITS; u++)
		{
			glActiveTexture(GL_TEXTURE0 + u);
			glBindTexture(GL_TEXTURE_2D, a->tex_bind[u]);
		}
		S.active_unit = a->active_unit;
		glActiveTexture(GL_TEXTURE0 + S.active_unit);
	}
}

/* ------------------------------------------------------------------------------------------------ */
/* queries */

/* bits of the bound draw framebuffer (GL_RED_BITS and friends are gone from the core profile) */
static GLint gx_fb_bits(GLenum pname)
{
	GLint fb = 0, type = GL_NONE, v = 0;
	GLenum att, q;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
	switch (pname)
	{
		case GL_RED_BITS: att = fb ? GL_COLOR_ATTACHMENT0 : GL_BACK_LEFT; q = GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE; break;
		case GL_GREEN_BITS: att = fb ? GL_COLOR_ATTACHMENT0 : GL_BACK_LEFT; q = GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE; break;
		case GL_BLUE_BITS: att = fb ? GL_COLOR_ATTACHMENT0 : GL_BACK_LEFT; q = GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE; break;
		case GL_ALPHA_BITS: att = fb ? GL_COLOR_ATTACHMENT0 : GL_BACK_LEFT; q = GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE; break;
		case GL_DEPTH_BITS: att = fb ? GL_DEPTH_ATTACHMENT : GL_DEPTH; q = GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE; break;
		default: att = fb ? GL_STENCIL_ATTACHMENT : GL_STENCIL; q = GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE; break;
	}
	glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, att, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
	if (type == GL_NONE)
		return 0;
	glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, att, q, &v);
	return v;
}

/* 1: pname is emulated here, value(s) in iv/fv */
static int gx_query(GLenum pname, GLint *iv, GLfloat *fv)
{
	int n, i;
	switch (pname)
	{
		case GL_MODELVIEW_MATRIX: memcpy(fv, S.mv[S.mv_top], 16 * sizeof(float)); for (i = 0; i < 16; i++) iv[i] = (GLint)fv[i]; return 1;
		case GL_PROJECTION_MATRIX: memcpy(fv, S.pr[S.pr_top], 16 * sizeof(float)); for (i = 0; i < 16; i++) iv[i] = (GLint)fv[i]; return 1;
		case GL_TEXTURE_MATRIX: memcpy(fv, S.tx[S.active_unit][S.tx_top[S.active_unit]], 16 * sizeof(float)); for (i = 0; i < 16; i++) iv[i] = (GLint)fv[i]; return 1;
		case GL_CURRENT_COLOR:
			memcpy(fv, S.color, 4 * sizeof(float));
			for (i = 0; i < 4; i++) iv[i] = (GLint)(S.color[i] * 2147483647.0);
			return 1;
		case GL_ALPHA_TEST_REF: fv[0] = S.alpha_ref; iv[0] = (GLint)(S.alpha_ref * 2147483647.0); return 1;
		case GL_ALPHA_TEST_FUNC: n = (GLint)S.alpha_func; break;
		case GL_MATRIX_MODE: n = (GLint)S.matrix_mode; break;
		case GL_CLIENT_ACTIVE_TEXTURE: n = GL_TEXTURE0 + S.cl.client_unit; break;
		case GL_ACTIVE_TEXTURE: n = GL_TEXTURE0 + S.active_unit; break;
		case GL_CURRENT_PROGRAM: n = (GLint)S.program; break;
		case GL_ARRAY_BUFFER_BINDING: n = (GLint)S.cl.array_buf; break;
		case GL_VERTEX_ARRAY_BINDING:
			glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &n);
			if ((GLuint)n == gx_vao)
				n = 0;
			break;
		case GL_MODELVIEW_STACK_DEPTH: n = S.mv_top + 1; break;
		case GL_PROJECTION_STACK_DEPTH: n = S.pr_top + 1; break;
		case GL_TEXTURE_STACK_DEPTH: n = S.tx_top[S.active_unit] + 1; break;
		case GL_MAX_MODELVIEW_STACK_DEPTH: n = GX_MV_DEPTH; break;
		case GL_MAX_PROJECTION_STACK_DEPTH: n = GX_PR_DEPTH; break;
		case GL_MAX_TEXTURE_STACK_DEPTH: n = GX_TX_DEPTH; break;
		case GL_MAX_TEXTURE_UNITS: case GL_MAX_TEXTURE_COORDS: n = GX_UNITS; break;
		case GL_SHADE_MODEL: n = GL_SMOOTH; break;
		case GL_BLEND_SRC: glGetIntegerv(GL_BLEND_SRC_RGB, &n); break;
		case GL_BLEND_DST: glGetIntegerv(GL_BLEND_DST_RGB, &n); break;
		case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS:
		case GL_DEPTH_BITS: case GL_STENCIL_BITS:
			n = gx_fb_bits(pname); break;
		case GL_INDEX_BITS:
		case GL_ACCUM_RED_BITS: case GL_ACCUM_GREEN_BITS: case GL_ACCUM_BLUE_BITS: case GL_ACCUM_ALPHA_BITS:
			n = 0; break;
		case GL_ALPHA_TEST: case GL_TEXTURE_2D: case GL_FOG: case GL_LIGHTING:
		case GL_VERTEX_ARRAY: case GL_COLOR_ARRAY: case GL_NORMAL_ARRAY: case GL_TEXTURE_COORD_ARRAY:
			n = gxIsEnabled(pname); break;
		default:
			return 0;
	}
	iv[0] = n;
	fv[0] = (GLfloat)n;
	return 1;
}

void gxGetIntegerv(GLenum pname, GLint *v)
{
	GLint iv[16];
	GLfloat fv[16];
	if (!gx_query(pname, iv, fv))
	{
		glGetIntegerv(pname, v);
		return;
	}
	memcpy(v, iv, (pname == GL_MODELVIEW_MATRIX || pname == GL_PROJECTION_MATRIX || pname == GL_TEXTURE_MATRIX) ? 16 * sizeof(GLint) : pname == GL_CURRENT_COLOR ? 4 * sizeof(GLint) : sizeof(GLint));
}

void gxGetFloatv(GLenum pname, GLfloat *v)
{
	GLint iv[16];
	GLfloat fv[16];
	if (!gx_query(pname, iv, fv))
	{
		glGetFloatv(pname, v);
		return;
	}
	memcpy(v, fv, (pname == GL_MODELVIEW_MATRIX || pname == GL_PROJECTION_MATRIX || pname == GL_TEXTURE_MATRIX) ? 16 * sizeof(GLfloat) : pname == GL_CURRENT_COLOR ? 4 * sizeof(GLfloat) : sizeof(GLfloat));
}

void gxGetBooleanv(GLenum pname, GLboolean *v)
{
	GLint iv[16];
	GLfloat fv[16];
	int i, n;
	if (!gx_query(pname, iv, fv))
	{
		glGetBooleanv(pname, v);
		return;
	}
	n = (pname == GL_MODELVIEW_MATRIX || pname == GL_PROJECTION_MATRIX || pname == GL_TEXTURE_MATRIX) ? 16 : pname == GL_CURRENT_COLOR ? 4 : 1;
	for (i = 0; i < n; i++)
		v[i] = fv[i] != 0.0f ? GL_TRUE : GL_FALSE;
}

/* GL_EXTENSIONS as one string; a core profile only lists them one by one */
const GLubyte *gxGetString(GLenum name)
{
	static char *ext;
	if (name == GL_EXTENSIONS && gx_core)
	{
		if (!ext)
		{
			GLint i, n = 0;
			size_t len = 1;
			glGetIntegerv(GL_NUM_EXTENSIONS, &n);
			for (i = 0; i < n; i++)
			{
				const char *e = (const char *)glGetStringi(GL_EXTENSIONS, i);
				if (e)
					len += strlen(e) + 1;
			}
			ext = (char *)malloc(len);
			if (!ext)
				return (const GLubyte *)"";
			ext[0] = 0;
			for (i = 0; i < n; i++)
			{
				const char *e = (const char *)glGetStringi(GL_EXTENSIONS, i);
				if (e)
				{
					strcat(ext, e);
					strcat(ext, " ");
				}
			}
		}
		return (const GLubyte *)ext;
	}
	return glGetString(name);
}

/* ------------------------------------------------------------------------------------------------ */
/* textures: luminance, intensity and alpha formats become red/red-green ones with a swizzle */

static GLint gx_proxy_asked, gx_proxy_given;

void (*ogl_gx_texture_changed)(GLuint name);

void gxDeleteTextures(GLsizei n, const GLuint *names)
{
	GLsizei i;
	if (ogl_gx_texture_changed && names)
		for (i = 0; i < n; i++)
			if (names[i])
				ogl_gx_texture_changed(names[i]);
	glDeleteTextures(n, names);
}

void gxTexParameteri(GLenum target, GLenum pname, GLint param)
{
	if (pname == GL_GENERATE_MIPMAP)
		return; /* gxBuild2DMipmaps does it */
	if ((pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T || pname == GL_TEXTURE_WRAP_R) && param == GL_CLAMP)
		param = GL_CLAMP_TO_EDGE;
	glTexParameteri(target, pname, param);
}

void gxTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
	if (pname == GL_GENERATE_MIPMAP)
		return;
	if ((pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T || pname == GL_TEXTURE_WRAP_R) && param == (GLfloat)GL_CLAMP)
		param = (GLfloat)GL_CLAMP_TO_EDGE;
	glTexParameterf(target, pname, param);
}

void gxTexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint border, GLenum fmt, GLenum type, const void *pixels)
{
	GLint swz[4] = { GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA };
	GLint nifmt = ifmt;
	GLenum nfmt = fmt;
	int family = 0; /* 1 luminance, 2 luminance-alpha, 3 intensity, 4 alpha */

	switch (ifmt)
	{
		case 1: case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16:
			family = 1; break;
		case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2: case GL_LUMINANCE8_ALPHA8:
		case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12: case GL_LUMINANCE16_ALPHA16:
			family = 2; break;
		case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16:
			family = 3; break;
		case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16:
			family = 4; break;
		case 3: nifmt = GL_RGB8; break;
		case 4: nifmt = GL_RGBA8; break;
		default: break;
	}
	if (!family)
	{
		/* a colour internal format fed with legacy one-channel data */
		if (fmt == GL_LUMINANCE) family = 1;
		else if (fmt == GL_LUMINANCE_ALPHA) family = 2;
		else if (fmt == GL_INTENSITY) family = 3;
		else if (fmt == GL_ALPHA) family = 4;
	}
	switch (family)
	{
		case 1: nifmt = GL_R8; swz[0] = swz[1] = swz[2] = GL_RED; swz[3] = GL_ONE; break;
		case 2: nifmt = GL_RG8; swz[0] = swz[1] = swz[2] = GL_RED; swz[3] = GL_GREEN; break;
		case 3: nifmt = GL_R8; swz[0] = swz[1] = swz[2] = swz[3] = GL_RED; break;
		case 4: nifmt = GL_R8; swz[0] = swz[1] = swz[2] = GL_ONE; swz[3] = GL_RED; break;
	}
	if (fmt == GL_LUMINANCE || fmt == GL_INTENSITY || fmt == GL_ALPHA)
		nfmt = GL_RED;
	else if (fmt == GL_LUMINANCE_ALPHA)
		nfmt = GL_RG;

	glTexImage2D(target, level, nifmt, w, h, border, nfmt, type, pixels);
	if (target == GL_PROXY_TEXTURE_2D)
	{
		gx_proxy_asked = ifmt;
		gx_proxy_given = nifmt;
	}
	else if (level == 0 && target == GL_TEXTURE_2D)
	{
		glTexParameteriv(target, GL_TEXTURE_SWIZZLE_RGBA, swz);
		if (ogl_gx_texture_changed)
		{
			GLint bound = 0;
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
			if (bound)
				ogl_gx_texture_changed((GLuint)bound);
		}
	}
}

void gxGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *v)
{
	if (pname == GL_TEXTURE_LUMINANCE_SIZE || pname == GL_TEXTURE_INTENSITY_SIZE)
	{
		*v = 0; /* counted as red */
		return;
	}
	glGetTexLevelParameteriv(target, level, pname, v);
	/* a format that was swapped for a core one still counts as supported */
	if (pname == GL_TEXTURE_INTERNAL_FORMAT && target == GL_PROXY_TEXTURE_2D && *v == gx_proxy_given && gx_proxy_given != gx_proxy_asked)
		*v = gx_proxy_asked;
}

/* what gluBuild2DMipmaps did (the game's textures are already power-of-two sized) */
GLint gxBuild2DMipmaps(GLenum target, GLint internalformat, GLsizei w, GLsizei h, GLenum format, GLenum type, const void *pixels)
{
	gxTexImage2D(target, 0, internalformat, w, h, 0, format, type, pixels);
	glGenerateMipmap(target);
	return 0;
}

/* ------------------------------------------------------------------------------------------------ */
/* setup */

static void GLAPIENTRY gx_debug_cb(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar *message, const void *user)
{
	(void)source; (void)id; (void)length; (void)user;
	if (gx_debug_off)
		return;
	con_printf(CON_URGENT, "OpenGL %s: %s\n",
		type == GL_DEBUG_TYPE_ERROR ? "error" : type == GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR ? "deprecated" : "undefined behaviour",
		message);
	if (++gx_debug_count >= 30)
	{
		con_printf(CON_URGENT, "OpenGL: 30 messages logged, no more will be shown\n");
		gx_debug_off = 1; /* switched off at the next draw: no GL calls from here */
	}
	(void)severity;
}

static void gx_init_state(void)
{
	int u;
	memset(&S, 0, sizeof(S));
	S.matrix_mode = GL_MODELVIEW;
	m_identity(S.mv[0]);
	m_identity(S.pr[0]);
	for (u = 0; u < GX_UNITS; u++)
	{
		m_identity(S.tx[u][0]);
		S.texenv[u] = GL_MODULATE;
	}
	S.color[0] = S.color[1] = S.color[2] = S.color[3] = 1.0f;
	S.alpha_func = GL_ALWAYS;
	S.ready = 1;
}

const char *ogl_gx_context_desc(void)
{
	return gx_desc;
}

void ogl_gx_init(int debug)
{
	const char *ver;

	/* sdl12-compat keeps the context through most video mode changes: nothing to redo then */
	if (gx_vao && glIsVertexArray && glIsVertexArray(gx_vao))
		return;
	if (!S.ready)
		gx_init_state();

	ver = (const char *)glGetString(GL_VERSION);
	gx_ver_major = gx_ver_minor = 0;
	if (ver)
		sscanf(ver, "%d.%d", &gx_ver_major, &gx_ver_minor);
	if (gx_ver_major < 3 || (gx_ver_major == 3 && gx_ver_minor < 3) || !glGenVertexArrays)
		Error("This build of D2X needs OpenGL 3.3 or newer; the graphics driver offers %s.", ver ? ver : "nothing");
	gx_core = 0;
	if (gx_ver_major > 3 || gx_ver_minor >= 2)
	{
		GLint mask = 0;
		glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask);
		gx_core = (mask & GL_CONTEXT_CORE_PROFILE_BIT) != 0;
	}
	snprintf(gx_desc, sizeof(gx_desc), "OpenGL %d.%d %s", gx_ver_major, gx_ver_minor, gx_core ? "core" : "compatibility");
	while (glGetError() != GL_NO_ERROR)
		; /* glewInit leaves one behind on a core profile */

	gx_debug_count = 0;
	gx_debug_off = 0;
	if (debug && (GLEW_KHR_debug || GLEW_VERSION_4_3) && glDebugMessageCallback && glDebugMessageControl)
	{
		glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_FALSE);
		glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_ERROR, GL_DONT_CARE, 0, NULL, GL_TRUE);
		glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR, GL_DONT_CARE, 0, NULL, GL_TRUE);
		glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR, GL_DONT_CARE, 0, NULL, GL_TRUE);
		glDebugMessageCallback(gx_debug_cb, NULL);
		glEnable(GL_DEBUG_OUTPUT);
		glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS); /* the log line comes from the call that failed */
		con_printf(CON_NORMAL, "OpenGL: logging driver errors (-gldebug)\n");
	}

	/* objects of the new context */
	gx_nprogs = gx_last_prog = 0;
	memset(gx_vao_on, 0, sizeof(gx_vao_on));
	S.program = 0;
	S.foreign_vao = 0;
	S.cl.array_buf = 0;
	glGenVertexArrays(1, &gx_vao);
	glBindVertexArray(gx_vao);
	gx_make_ring();
	gx_make_ff_prog();
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	con_printf(CON_NORMAL, "%s context (%s)\n", gx_desc, ver);
}
