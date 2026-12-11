/*
 * ogl_particles: Enhanced Explosions. See include/ogl_particles.h.
 *
 * Sparks and embers are streaks from where they are to where they were a moment ago, drawn
 * additively (they glow, and bloom in HDR). Smoke puffs are soft round billboards, alpha
 * blended back to front. Both are drawn after the world with the depth test on and depth
 * writes off, so walls and robots hide them. The vertices are made in view space, as the game
 * sends its own (x, y, -z), and go through the game's projection.
 */

#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "config.h"
#include "ogl_init.h"
#include "ogl_fx.h"
#include "ogl_particles.h"
#include "console.h"
#include "../../3d/globvars.h"

#define PT_MAX      4096
#define PT_HEAT_MAX 8

enum { PT_SPARK, PT_EMBER, PT_SMOKE };

typedef struct
{
	float p[3], v[3];
	float age, life;
	float size, grow;      /* width (sparks) or radius (smoke); growth per second */
	float drag;
	float shade;           /* smoke: how dark; sparks: how hot */
	float alpha;           /* smoke: how thick at its thickest */
	unsigned char kind;
	unsigned char lava;    /* smoke off lava: lit warm from below all its life */
} pt_particle;

typedef struct { float p[3], radius, age, life; } pt_heat;

static pt_particle pt[PT_MAX];
static int pt_n;
static pt_heat pt_heats[PT_HEAT_MAX];
static int pt_nheat;
static int pt_nlava;              /* lava faces seen lately (lava smoke, below) */
static double pt_last = -1;
static unsigned pt_seed = 0x2545F491u;

static GLuint pt_prog, pt_vao, pt_vbo;
static int pt_broken;
static float *pt_verts;
static int pt_verts_cap;

extern int ogl_fx_enhanced_allowed(void);

int ogl_particles_enabled(void)
{
	return GameCfg.EnhancedExplosions && ogl_fx_enhanced_allowed();
}

static float pt_rand(void)
{
	pt_seed ^= pt_seed << 13;
	pt_seed ^= pt_seed >> 17;
	pt_seed ^= pt_seed << 5;
	return (pt_seed & 0xFFFFFF) / 16777216.0f;
}

static float pt_range(float a, float b)
{
	return a + (b - a) * pt_rand();
}

/* a random direction */
static void pt_dir(float d[3])
{
	float z = pt_range(-1, 1), a = pt_range(0, 6.2831853f), r = sqrtf(1 - z * z);
	d[0] = r * cosf(a);
	d[1] = r * sinf(a);
	d[2] = z;
}

static pt_particle *pt_new(void)
{
	if (pt_n >= PT_MAX)
		return NULL;
	memset(&pt[pt_n], 0, sizeof(pt[0]));
	return &pt[pt_n++];
}

void ogl_particles_clear(void)
{
	pt_n = pt_nheat = 0;
	pt_nlava = 0;
}

int ogl_particles_quiet;

void ogl_particles_explosion(const float pos[3], float size, int flags)
{
	int i, n_sparks, n_embers, n_smoke;
	float k;
	if (!ogl_particles_enabled() || size <= 0)
		return;
	if (ogl_particles_quiet)
		flags |= OGL_PT_QUIET;
	if (flags & OGL_PT_QUIET)
	{
		/* a light or monitor shot out: a few sparks */
		n_sparks = 6;
		n_embers = 0;
		n_smoke = 0;
		k = 0.7f;
		size = 2.0f;
	}
	else if (size < 4.0f || (flags & OGL_PT_IMPACT))
	{
		/* a shot hitting something: a quick spray of sparks */
		if (size > 3.5f)
			size = 3.5f;
		n_sparks = 4 + (int)(size * 2);
		n_embers = 0;
		n_smoke = size >= 2.5f ? 1 : 0;
		k = 0.6f + size * 0.15f;
	}
	else
	{
		n_sparks = 14 + (int)(size * 1.5f);
		n_embers = 4 + (int)(size * 0.5f);
		n_smoke = 4 + (int)(size * 0.4f);
		k = size / 8.0f;
		if (k > 1.5f) k = 1.5f;
		if (n_sparks > 40) n_sparks = 40;
		if (n_embers > 12) n_embers = 12;
		if (n_smoke > 10) n_smoke = 10;
		if (pt_nheat < PT_HEAT_MAX)
		{
			pt_heat *h = &pt_heats[pt_nheat++];
			memcpy(h->p, pos, sizeof(h->p));
			h->radius = size * 1.8f;
			h->age = 0;
			h->life = 0.7f + size * 0.02f;
		}
	}
	for (i = 0; i < n_sparks; i++)
	{
		pt_particle *s = pt_new();
		int impact = n_embers == 0;
		float d[3], sp = impact ? pt_range(8, 22) : pt_range(20, 55) * k;
		if (!s) break;
		pt_dir(d);
		memcpy(s->p, pos, sizeof(s->p));
		s->v[0] = d[0] * sp; s->v[1] = d[1] * sp; s->v[2] = d[2] * sp;
		s->age = 0;
		s->life = impact ? pt_range(0.15f, 0.35f) : pt_range(0.25f, 0.55f) * (0.8f + 0.2f * k);
		s->size = pt_range(0.06f, 0.12f) * (0.7f + 0.3f * k);
		s->grow = 0;
		s->drag = impact ? 6.0f : 4.0f;
		s->shade = pt_range(0.8f, 1.0f);
		s->kind = PT_SPARK;
	}
	for (i = 0; i < n_embers; i++)
	{
		pt_particle *s = pt_new();
		float d[3], sp = pt_range(6, 20) * k;
		if (!s) break;
		pt_dir(d);
		memcpy(s->p, pos, sizeof(s->p));
		s->v[0] = d[0] * sp; s->v[1] = d[1] * sp; s->v[2] = d[2] * sp;
		s->age = 0;
		s->life = pt_range(0.8f, 1.6f);
		s->size = pt_range(0.14f, 0.28f) * (0.7f + 0.3f * k);
		s->grow = 0;
		s->drag = 1.8f;
		s->shade = pt_range(0.6f, 1.0f);
		s->kind = PT_EMBER;
	}
	for (i = 0; i < n_smoke; i++)
	{
		pt_particle *s = pt_new();
		float d[3], sp = pt_range(0.8f, 2.5f) * (size < 4.0f ? 0.5f : k), off = size * 0.2f * pt_rand();
		if (!s) break;
		pt_dir(d);
		s->p[0] = pos[0] + d[0] * off; s->p[1] = pos[1] + d[1] * off; s->p[2] = pos[2] + d[2] * off;
		s->v[0] = d[0] * sp; s->v[1] = d[1] * sp; s->v[2] = d[2] * sp;
		s->age = 0;
		s->life = size < 4.0f ? pt_range(0.6f, 1.0f) : pt_range(1.8f, 3.0f);
		s->size = size < 4.0f ? size * 0.35f : size * pt_range(0.22f, 0.36f);
		s->grow = size < 4.0f ? size * 0.3f : size * pt_range(0.1f, 0.18f);
		s->drag = 0.9f;
		s->shade = pt_range(0.12f, 0.24f);
		s->alpha = size < 4.0f ? 0.35f : 0.5f;
		s->kind = PT_SMOKE;
	}
}

/* the last few exhaust points, so each engine's trail is filled in from its last blob */
#define PT_TRAIL_SLOTS 8
static float pt_trail_last[PT_TRAIL_SLOTS][3];
static double pt_trail_when[PT_TRAIL_SLOTS] = { -1, -1, -1, -1, -1, -1, -1, -1 };
static double pt_now;

static void pt_trail_puff(const float pos[3], float size, float young)
{
	pt_particle *s = pt_new();
	float d[3], sp = pt_range(0.4f, 1.2f), off = size * 0.15f * pt_rand();
	if (!s)
		return;
	pt_dir(d);
	s->p[0] = pos[0] + d[0] * off; s->p[1] = pos[1] + d[1] * off; s->p[2] = pos[2] + d[2] * off;
	s->v[0] = d[0] * sp; s->v[1] = d[1] * sp; s->v[2] = d[2] * sp;
	s->life = pt_range(0.9f, 1.5f);
	s->age = young * 0.2f;                 /* the ones filled in behind are a moment older */
	s->size = size * pt_range(0.45f, 0.6f);
	s->grow = size * pt_range(0.4f, 0.6f);
	s->drag = 1.5f;
	s->shade = pt_range(0.3f, 0.42f);   /* paler than a blast's smoke: hot exhaust */
	s->alpha = 0.22f;
	s->kind = PT_SMOKE;
}

void ogl_particles_trail(const float pos[3], float size)
{
	int i, best = -1, oldest = 0, n;
	float bd = 12.0f;
	if (!ogl_particles_enabled())
		return;
	/* this engine's last point: the nearest recent one */
	for (i = 0; i < PT_TRAIL_SLOTS; i++)
	{
		float dx = pos[0] - pt_trail_last[i][0], dy = pos[1] - pt_trail_last[i][1], dz = pos[2] - pt_trail_last[i][2];
		float d = sqrtf(dx * dx + dy * dy + dz * dz);
		if (pt_trail_when[i] >= 0 && pt_now - pt_trail_when[i] < 0.3 && pt_now >= pt_trail_when[i] && d < bd)
		{
			bd = d;
			best = i;
		}
		if (pt_trail_when[i] < pt_trail_when[oldest])
			oldest = i;
	}
	if (best >= 0)
	{
		/* puffs along the way from there, about one per 0.6 units */
		const float *q = pt_trail_last[best];
		n = (int)(bd / 0.6f);
		if (n > 12)
			n = 12;
		for (i = 1; i <= n; i++)
		{
			float t = (float)i / (n + 1), m[3];
			m[0] = q[0] + (pos[0] - q[0]) * t; m[1] = q[1] + (pos[1] - q[1]) * t; m[2] = q[2] + (pos[2] - q[2]) * t;
			pt_trail_puff(m, size, 1.0f - t);
		}
	}
	else
		best = oldest;
	pt_trail_puff(pos, size, 0.0f);
	memcpy(pt_trail_last[best], pos, sizeof(pt_trail_last[best]));
	pt_trail_when[best] = pt_now;
}

/* missile smoke: a thin trail from each missile in flight */
#define PT_MISSILE_OBJS 1000
static float pt_mis_last[PT_MISSILE_OBJS][3];
static double pt_mis_when[PT_MISSILE_OBJS];
static int pt_mis_sig[PT_MISSILE_OBJS];

static void pt_missile_puff(const float pos[3], float size, float young)
{
	pt_particle *s = pt_new();
	float d[3], sp = pt_range(0.2f, 0.8f);
	if (!s)
		return;
	pt_dir(d);
	memcpy(s->p, pos, sizeof(s->p));
	s->v[0] = d[0] * sp; s->v[1] = d[1] * sp; s->v[2] = d[2] * sp;
	s->life = pt_range(0.8f, 1.3f);
	s->age = young * 0.05f;               /* the ones filled in behind are a moment older */
	s->size = size * pt_range(0.4f, 0.55f);
	s->grow = size * pt_range(1.0f, 1.4f);
	s->drag = 2.0f;
	s->shade = pt_range(0.38f, 0.5f);     /* pale exhaust */
	s->alpha = 0.24f;
	s->kind = PT_SMOKE;
}

void ogl_particles_missile(int objnum, int signature, const float pos[3], float size)
{
	int i, n;
	if (!ogl_particles_enabled() || objnum < 0 || objnum >= PT_MISSILE_OBJS)
		return;
	if (size < 1.0f)
		size = 1.0f;
	if (size > 3.0f)
		size = 3.0f;
	if (pt_mis_sig[objnum] == signature && pt_mis_when[objnum] > 0 && pt_now - pt_mis_when[objnum] < 0.3 && pt_now >= pt_mis_when[objnum])
	{
		/* puffs along the way since last frame, about one per 1.5 units */
		const float *q = pt_mis_last[objnum];
		float dx = pos[0] - q[0], dy = pos[1] - q[1], dz = pos[2] - q[2];
		float d = sqrtf(dx * dx + dy * dy + dz * dz);
		if (pt_now == pt_mis_when[objnum] || d < 1.5f)
			return;  /* not far enough yet: keep the old point */
		n = (int)(d / 1.5f);
		if (n > 16)
			n = 16;
		if (pt_n < PT_MAX - 600)
			for (i = 1; i <= n; i++)
			{
				float t = (float)i / n, m[3];
				m[0] = q[0] + dx * t; m[1] = q[1] + dy * t; m[2] = q[2] + dz * t;
				pt_missile_puff(m, size, 1.0f - t);
			}
	}
	memcpy(pt_mis_last[objnum], pos, sizeof(pt_mis_last[objnum]));
	pt_mis_when[objnum] = pt_now;
	pt_mis_sig[objnum] = signature;
}

/* lava smoke: the lava faces seen lately */
#define PT_LAVA_MAX 96
typedef struct
{
	int id;
	float c[4][3];
	int nv;
	double seen;
	float budget;
} pt_lava;
static pt_lava pt_lavas[PT_LAVA_MAX];
static int pt_nlava, pt_lava_puffs;

void ogl_particles_lava_face(int id, int nv, const float *xyz)
{
	int i, slot = -1, oldest = 0;
	if (!ogl_particles_enabled() || nv < 3)
		return;
	for (i = 0; i < pt_nlava; i++)
	{
		if (pt_lavas[i].id == id)
		{
			slot = i;
			break;
		}
		if (pt_lavas[i].seen < pt_lavas[oldest].seen)
			oldest = i;
	}
	if (slot < 0)
	{
		slot = pt_nlava < PT_LAVA_MAX ? pt_nlava++ : oldest;
		pt_lavas[slot].id = id;
		pt_lavas[slot].budget = pt_rand();
	}
	if (nv > 4)
		nv = 4;
	if (pt_lavas[slot].seen != pt_now || pt_lavas[slot].nv < nv)
	{
		/* (a side drawn as two triangles comes in twice: keep the bigger) */
		memcpy(pt_lavas[slot].c, xyz, sizeof(float) * 3 * nv);
		pt_lavas[slot].nv = nv;
	}
	pt_lavas[slot].seen = pt_now;
}

static void pt_lava_puff(const float p[3])
{
	pt_particle *s = pt_new();
	if (!s)
		return;
	memcpy(s->p, p, sizeof(s->p));
	s->v[0] = pt_range(-0.4f, 0.4f);
	s->v[1] = pt_range(2.5f, 4.5f);   /* rising */
	s->v[2] = pt_range(-0.4f, 0.4f);
	s->age = 0;
	s->life = pt_range(3.0f, 4.5f);
	s->size = pt_range(2.2f, 3.4f);
	s->grow = pt_range(1.2f, 2.0f);
	s->drag = 0.15f;
	s->shade = pt_range(0.30f, 0.40f);  /* a pale haze, not soot */
	s->alpha = 0.28f;
	s->kind = PT_SMOKE;
	s->lava = 1;
	pt_lava_puffs++;
}

/* new lava smoke from the faces seen in the last moments, near the eye */
static void pt_lava_emit(float dt)
{
	const float eye[3] = { f2fl(View_position.x), f2fl(View_position.y), f2fl(View_position.z) };
	int i;
	for (i = 0; i < pt_nlava; i++)
	{
		pt_lava *l = &pt_lavas[i];
		float e1[3], e2[3], n[3], len, ctr[3] = { 0, 0, 0 }, d[3], dist, rate;
		int k, j;
		if (pt_now - l->seen > 0.25 || l->nv < 3)
			continue;
		for (k = 0; k < l->nv; k++)
			for (j = 0; j < 3; j++)
				ctr[j] += l->c[k][j] / l->nv;
		for (j = 0; j < 3; j++)
			d[j] = ctr[j] - eye[j];
		dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (dist > 160.0f)
			continue;
		for (j = 0; j < 3; j++)
		{
			e1[j] = l->c[1][j] - l->c[0][j];
			e2[j] = l->c[l->nv - 1][j] - l->c[0][j];
		}
		n[0] = e1[1] * e2[2] - e1[2] * e2[1];
		n[1] = e1[2] * e2[0] - e1[0] * e2[2];
		n[2] = e1[0] * e2[1] - e1[1] * e2[0];
		len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (len < 1e-4f)
			continue;
		/* the side we see it from */
		if (n[0] * (eye[0] - ctr[0]) + n[1] * (eye[1] - ctr[1]) + n[2] * (eye[2] - ctr[2]) < 0)
			len = -len;
		for (j = 0; j < 3; j++)
			n[j] /= len;
		if (n[1] < -0.5f)
			continue;  /* a lava ceiling: nothing rises from it */
		/* about a puff per second per 15x15 of lava floor; a fall by the width of its pool */
		rate = n[1] > 0.6f ? fabsf(len) / 230.0f : 1.4f;
		if (rate > 3.0f)
			rate = 3.0f;
		l->budget += rate * dt;
		while (l->budget >= 1.0f)
		{
			float p[3], u = pt_rand(), v = pt_rand();
			l->budget -= 1.0f;
			if (pt_lava_puffs >= 240 || pt_n > PT_MAX - 400)
				continue;
			if (n[1] > 0.6f)
			{
				/* a pool: anywhere over it, just above */
				for (j = 0; j < 3; j++)
					p[j] = l->c[0][j] + e1[j] * u + e2[j] * v * (1.0f - u) + n[j] * 0.8f;
			}
			else
			{
				/* a fall: along its lowest edge, out from it a little */
				int lo = 0, lo2;
				for (k = 1; k < l->nv; k++)
					if (l->c[k][1] < l->c[lo][1])
						lo = k;
				lo2 = l->c[(lo + 1) % l->nv][1] < l->c[(lo + l->nv - 1) % l->nv][1] ? (lo + 1) % l->nv : (lo + l->nv - 1) % l->nv;
				for (j = 0; j < 3; j++)
					p[j] = l->c[lo][j] + (l->c[lo2][j] - l->c[lo][j]) * u + n[j] * 1.5f;
				p[1] += 0.5f;
			}
			pt_lava_puff(p);
		}
	}
}

void ogl_particles_update(double now)
{
	float dt;
	int i;
	if (!ogl_particles_enabled())
	{
		ogl_particles_clear();
		pt_last = now;
		return;
	}
	if (pt_last < 0 || now < pt_last || now - pt_last > 1.0)
	{
		/* a new level, a restored game, a long pause: start over */
		if (pt_last >= 0 && (now < pt_last || now - pt_last > 1.0))
			ogl_particles_clear();
		pt_last = now;
		return;
	}
	dt = (float)(now - pt_last);
	pt_last = now;
	pt_now = now;
	if (dt <= 0)
		return;
	pt_lava_puffs = 0;
	for (i = 0; i < pt_n; )
	{
		pt_particle *s = &pt[i];
		float f;
		s->age += dt;
		if (s->age >= s->life)
		{
			pt[i] = pt[--pt_n];
			continue;
		}
		if (s->lava)
			pt_lava_puffs++;
		f = expf(-s->drag * dt);
		s->v[0] *= f; s->v[1] *= f; s->v[2] *= f;
		s->p[0] += s->v[0] * dt; s->p[1] += s->v[1] * dt; s->p[2] += s->v[2] * dt;
		s->size += s->grow * dt;
		i++;
	}
	pt_lava_emit(dt);
	for (i = 0; i < pt_nheat; )
	{
		pt_heats[i].age += dt;
		if (pt_heats[i].age >= pt_heats[i].life)
		{
			pt_heats[i] = pt_heats[--pt_nheat];
			continue;
		}
		i++;
	}
}

/* ------------------------------------------------------------------------------------------------ */
/* drawing */

static const char *pt_vs =
	"#version 330 core\n"
	"layout(location = 0) in vec3 a_pos;\n"
	"layout(location = 1) in vec2 a_uv;\n"
	"layout(location = 2) in vec4 a_col;\n"
	"layout(location = 3) in float a_kind;\n"
	"uniform mat4 u_mvp;\n"
	"out vec2 v_uv;\n"
	"out vec4 v_col;\n"
	"flat out float v_kind;\n"
	"void main() {\n"
	"  v_uv = a_uv; v_col = a_col; v_kind = a_kind;\n"
	"  gl_Position = u_mvp * vec4(a_pos, 1.0);\n"
	"}\n";

static const char *pt_fs =
	"#version 330 core\n"
	"in vec2 v_uv;\n"
	"in vec4 v_col;\n"
	"flat in float v_kind;\n"
	"out vec4 o;\n"
	"float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }\n"
	"float noise(vec2 p) {\n"
	"  vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);\n"
	"  return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);\n"
	"}\n"
	"void main() {\n"
	"  if (v_kind < 0.5) {\n"
	/* a streak: bright down its middle, tapering at both ends (additive, rgb is light) */
	"    float across = 1.0 - abs(v_uv.y * 2.0 - 1.0);\n"
	"    float along = smoothstep(0.0, 0.25, v_uv.x) * smoothstep(1.0, 0.6, v_uv.x);\n"
	"    o = vec4(v_col.rgb * (across * across * along), 0.0);\n"
	"  } else {\n"
	/* a smoke puff: soft and round, broken up a little (alpha blended) */
	"    vec2 d = v_uv * 2.0 - 1.0;\n"
	"    float r = dot(d, d);\n"
	"    if (r >= 1.0) discard;\n"
	"    float puff = (1.0 - r) * (1.0 - r);\n"
	"    puff *= 0.6 + 0.6 * noise(v_uv * 4.0 + v_col.a * 3.0);\n"
	"    o = vec4(v_col.rgb, clamp(puff * v_col.a * 0.9, 0.0, 1.0));\n"
	"  }\n"
	"}\n";

static int pt_ready(void)
{
	GLuint vs, fs;
	GLint ok = 0, prev_buf = 0;
	char log[1024];
	if (pt_broken)
		return 0;
	if (pt_prog && glIsProgram(pt_prog))
		return 1;
	vs = glCreateShader(GL_VERTEX_SHADER);
	fs = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(vs, 1, &pt_vs, NULL);
	glShaderSource(fs, 1, &pt_fs, NULL);
	glCompileShader(vs);
	glCompileShader(fs);
	pt_prog = glCreateProgram();
	glAttachShader(pt_prog, vs);
	glAttachShader(pt_prog, fs);
	glLinkProgram(pt_prog);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glGetProgramiv(pt_prog, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		glGetProgramInfoLog(pt_prog, sizeof(log), NULL, log);
		con_printf(CON_URGENT, "Enhanced Explosions: off (the shader didn't build: %s)\n", log);
		glDeleteProgram(pt_prog);
		pt_prog = 0;
		pt_broken = 1;
		return 0;
	}
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_buf);
	glGenVertexArrays(1, &pt_vao);
	glGenBuffers(1, &pt_vbo);
	glBindVertexArray(pt_vao);
	glBindBuffer(GL_ARRAY_BUFFER, pt_vbo);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (const void *)0);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (const void *)(3 * sizeof(float)));
	glEnableVertexAttribArray(2);
	glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (const void *)(5 * sizeof(float)));
	glEnableVertexAttribArray(3);
	glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, 10 * sizeof(float), (const void *)(9 * sizeof(float)));
	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev_buf);
	return 1;
}

/* world to the view space the game sends vertices in (x, y, -z; View_matrix carries the scale) */
static void pt_to_view(const float w[3], float o[3])
{
	float d0 = w[0] - f2fl(View_position.x), d1 = w[1] - f2fl(View_position.y), d2 = w[2] - f2fl(View_position.z);
	o[0] = d0 * f2fl(View_matrix.rvec.x) + d1 * f2fl(View_matrix.rvec.y) + d2 * f2fl(View_matrix.rvec.z);
	o[1] = d0 * f2fl(View_matrix.uvec.x) + d1 * f2fl(View_matrix.uvec.y) + d2 * f2fl(View_matrix.uvec.z);
	o[2] = -(d0 * f2fl(View_matrix.fvec.x) + d1 * f2fl(View_matrix.fvec.y) + d2 * f2fl(View_matrix.fvec.z));
}

static float *pt_quad(float *v, const float c[4][3], const float col[4], float kind)
{
	static const int order[6] = { 0, 1, 2, 0, 2, 3 };
	static const float uv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
	int i;
	for (i = 0; i < 6; i++)
	{
		int k = order[i];
		v[0] = c[k][0]; v[1] = c[k][1]; v[2] = c[k][2];
		v[3] = uv[k][0]; v[4] = uv[k][1];
		v[5] = col[0]; v[6] = col[1]; v[7] = col[2]; v[8] = col[3];
		v[9] = kind;
		v += 10;
	}
	return v;
}

static int pt_cmp_depth(const void *a, const void *b)
{
	float za = ((const float *)a)[0], zb = ((const float *)b)[0];
	return za < zb ? -1 : za > zb;   /* farthest (most negative z) first */
}

static void mat4_mul(float *o, const float *a, const float *b)
{
	int r, c;
	for (c = 0; c < 4; c++)
		for (r = 0; r < 4; r++)
			o[c * 4 + r] = a[r] * b[c * 4] + a[4 + r] * b[c * 4 + 1] + a[8 + r] * b[c * 4 + 2] + a[12 + r] * b[c * 4 + 3];
}

void ogl_particles_draw(void)
{
	float proj[16], mv[16], mvp[16];
	const float sx = f2fl(Matrix_scale.x), sy = f2fl(Matrix_scale.y);
	const float kx = sx != 0 ? 1.0f / sx : 1, ky = sy != 0 ? 1.0f / sy : 1; /* undo the scale in the axes for sizes */
	GLint prev_prog = 0, prev_buf = 0, vp[4];
	GLboolean depth_on, blend_on, cull_on, dmask;
	GLint bsrc = GL_ONE, bdst = GL_ZERO;
	float *v, (*smoke_order)[2] = NULL;
	int i, n_smoke = 0, n_glow = 0, n_verts;

	if (!ogl_particles_enabled() || (!pt_n && !pt_nheat) || !pt_ready())
		return;

	glGetFloatv(GL_PROJECTION_MATRIX, proj);
	glGetFloatv(GL_MODELVIEW_MATRIX, mv);
	mat4_mul(mvp, proj, mv);
	glGetIntegerv(GL_VIEWPORT, vp);

	/* heat shimmer: where the fresh blasts are on the screen */
	for (i = 0; i < pt_nheat; i++)
	{
		const pt_heat *h = &pt_heats[i];
		float e[3], c[4], edge[4], r;
		int k;
		pt_to_view(h->p, e);
		for (k = 0; k < 4; k++)
		{
			c[k] = mvp[k] * e[0] + mvp[4 + k] * e[1] + mvp[8 + k] * e[2] + mvp[12 + k];
			edge[k] = mvp[k] * (e[0] + h->radius * sx) + mvp[4 + k] * e[1] + mvp[8 + k] * e[2] + mvp[12 + k];
		}
		if (c[3] <= 0.5f)
			continue;
		r = fabsf(edge[0] / edge[3] - c[0] / c[3]) * 0.5f * vp[2];
		{
			float t = h->age / h->life;
			ogl_fx_heat_add(vp[0] + (c[0] / c[3] * 0.5f + 0.5f) * vp[2], vp[1] + (c[1] / c[3] * 0.5f + 0.5f) * vp[3], r,
				(1.0f - t) * (1.0f - t) * (t < 0.1f ? t / 0.1f : 1.0f));
		}
	}

	if (!pt_n)
		return;
	if (pt_verts_cap < pt_n * 60)
	{
		float *nv = (float *)realloc(pt_verts, sizeof(float) * pt_n * 60);
		if (!nv)
			return;
		pt_verts = nv;
		pt_verts_cap = pt_n * 60;
	}
	smoke_order = (float (*)[2])malloc(sizeof(float) * 2 * pt_n);
	if (!smoke_order)
		return;

	/* smoke first (back to front), then the glowing streaks */
	for (i = 0; i < pt_n; i++)
		if (pt[i].kind == PT_SMOKE)
		{
			float e[3];
			pt_to_view(pt[i].p, e);
			smoke_order[n_smoke][0] = e[2];
			smoke_order[n_smoke][1] = (float)i;
			n_smoke++;
		}
	qsort(smoke_order, n_smoke, sizeof(smoke_order[0]), pt_cmp_depth);
	v = pt_verts;
	for (i = 0; i < n_smoke; i++)
	{
		const pt_particle *s = &pt[(int)smoke_order[i][1]];
		float e[3], q[4][3], col[4], t = s->age / s->life, a, warm;
		pt_to_view(s->p, e);
		q[0][0] = e[0] - s->size * sx; q[0][1] = e[1] - s->size * sy; q[0][2] = e[2];
		q[1][0] = e[0] + s->size * sx; q[1][1] = e[1] - s->size * sy; q[1][2] = e[2];
		q[2][0] = e[0] + s->size * sx; q[2][1] = e[1] + s->size * sy; q[2][2] = e[2];
		q[3][0] = e[0] - s->size * sx; q[3][1] = e[1] + s->size * sy; q[3][2] = e[2];
		/* lit orange by the blast at first, then dark grey; fades in fast, out slowly */
		warm = t < 0.15f ? 1.0f - t / 0.15f : 0.0f;
		a = (t < 0.08f ? t / 0.08f : 1.0f) * (1.0f - t) * s->alpha;
		if (s->lava)
		{
			/* lava haze: glows orange low down, cools as it rises; fades in slowly */
			warm = 0.45f * (1.0f - t);
			a = (t < 0.2f ? t / 0.2f : 1.0f) * (1.0f - t) * s->alpha;
		}
		col[0] = s->shade + warm * 0.9f;
		col[1] = s->shade + warm * 0.45f;
		col[2] = s->shade + warm * 0.15f;
		col[3] = a;
		v = pt_quad(v, (const float (*)[3])q, col, 1.0f);
	}
	for (i = 0; i < pt_n; i++)
	{
		const pt_particle *s = &pt[i];
		float e0[3], e1[3], tail[3], dx, dy, len, nx, ny, w, q[4][3], col[4], t, heat;
		float trail = s->kind == PT_SPARK ? 0.07f : 0.09f;
		if (s->kind == PT_SMOKE)
			continue;
		/* from where it is back along its path */
		tail[0] = s->p[0] - s->v[0] * trail;
		tail[1] = s->p[1] - s->v[1] * trail;
		tail[2] = s->p[2] - s->v[2] * trail;
		pt_to_view(s->p, e0);
		pt_to_view(tail, e1);
		w = s->size;
		dx = (e0[0] - e1[0]) * kx;
		dy = (e0[1] - e1[1]) * ky;
		len = sqrtf(dx * dx + dy * dy);
		if (len < 1e-4f)
		{
			/* coming straight at the eye: a dot */
			e1[0] = e0[0] - w * sx;
			e1[1] = e0[1];
			dx = w;
			dy = 0;
			len = w;
		}
		if (len < w * 2)
		{
			/* at least as long as it is wide: a slow one is a dot, not nothing */
			float k = w * 2 / len, m[3];
			int j;
			for (j = 0; j < 3; j++)
			{
				m[j] = 0.5f * (e0[j] + e1[j]);
				e0[j] = m[j] + (e0[j] - m[j]) * k;
				e1[j] = m[j] + (e1[j] - m[j]) * k;
			}
		}
		nx = -dy / len;
		ny = dx / len;
		q[0][0] = e1[0] - nx * w * sx; q[0][1] = e1[1] - ny * w * sy; q[0][2] = e1[2];
		q[1][0] = e0[0] - nx * w * sx; q[1][1] = e0[1] - ny * w * sy; q[1][2] = e0[2];
		q[2][0] = e0[0] + nx * w * sx; q[2][1] = e0[1] + ny * w * sy; q[2][2] = e0[2];
		q[3][0] = e1[0] + nx * w * sx; q[3][1] = e1[1] + ny * w * sy; q[3][2] = e1[2];
		/* white-hot, cooling through yellow and orange to a dull red (HDR: brighter than white) */
		t = s->age / s->life;
		heat = s->shade * (1.0f - t);
		col[0] = 1.3f * (0.35f + 0.65f * heat) * (1.0f - t * 0.5f);
		col[1] = 1.3f * heat * heat * 0.85f;
		col[2] = 1.3f * heat * heat * heat * 0.6f;
		if (s->kind == PT_EMBER)
		{
			col[0] *= 0.6f; col[1] *= 0.5f; col[2] *= 0.4f;
		}
		col[3] = 1.0f;
		v = pt_quad(v, (const float (*)[3])q, col, 0.0f);
		n_glow++;
	}
	free(smoke_order);
	n_verts = (int)((v - pt_verts) / 10);
	if (!n_verts)
		return;

	glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_buf);
	glGetIntegerv(GL_BLEND_SRC_RGB, &bsrc);
	glGetIntegerv(GL_BLEND_DST_RGB, &bdst);
	glGetBooleanv(GL_DEPTH_WRITEMASK, &dmask);
	depth_on = glIsEnabled(GL_DEPTH_TEST);
	blend_on = glIsEnabled(GL_BLEND);
	cull_on = glIsEnabled(GL_CULL_FACE);

	glUseProgram(pt_prog);
	glUniformMatrix4fv(glGetUniformLocation(pt_prog, "u_mvp"), 1, GL_FALSE, mvp);
	glBindVertexArray(pt_vao);
	glBindBuffer(GL_ARRAY_BUFFER, pt_vbo);
	glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(float) * 10 * n_verts, pt_verts, GL_STREAM_DRAW);
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	if (n_smoke)
	{
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDrawArrays(GL_TRIANGLES, 0, n_smoke * 6);
	}
	if (n_glow)
	{
		glBlendFunc(GL_ONE, GL_ONE);
		glDrawArrays(GL_TRIANGLES, n_smoke * 6, n_glow * 6);
	}
	glBindVertexArray(0);
	glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev_buf);
	glUseProgram((GLuint)prev_prog);
	glBlendFunc((GLenum)bsrc, (GLenum)bdst);
	if (!blend_on) glDisable(GL_BLEND);
	if (cull_on) glEnable(GL_CULL_FACE);
	if (!depth_on) glDisable(GL_DEPTH_TEST);
	glDepthMask(dmask);
}
