/*
 * ogl_fx: the 3D view's screen effects (HDR, bloom, grade, FXAA)
 * and per-pixel lighting with bump maps made from the wall textures.
 * See include/ogl_fx.h.
 */

#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "config.h" /* GameCfg.TexFilt; before console.h, whose CON_URGENT must win */
#include "ogl_init.h"
#include "ogl_fx.h"
#include "oglprog.h"
#include "args.h"
#include "gr.h"
#include "console.h"
#include "../../3d/globvars.h"

#define FX_BLOOM_LEVELS 6
#define FX_BUMP_SLOTS   8192   /* power of two */
#define FX_BUMP_PER_VIEW 24    /* new bump maps made per view, so a new room doesn't stall */
#define FX_BUMP_TEXELS_PER_VIEW (2048 * 2048) /* and texels: HD textures take longer */

/* ------------------------------------------------------------------------------------------------ */
/* state */

int ogl_fx_face_lit;
float ogl_fx_face_emissive;
float ogl_fx_face_emissive_base; /* overlay faces: the base texture's own glow (ogl_fx_face_emissive is the overlay's) */
float ogl_fx_face_tint[3] = { 1.0f, 1.0f, 1.0f };
float ogl_fx_face_core[4];
float ogl_fx_face_shot[3];
#define FX_HEAT_MAX 24
static float fx_heat[FX_HEAT_MAX][4]; /* heat shimmer this view: x, y, radius (pixels), strength */
static int fx_nheat;
static float fx_heat_mvp[16];        /* the view's projection, for lava faces (taken at the first one) */
static int fx_heat_mvp_ok;
static int fx_face_bump;           /* the face about to draw has a bump map bound */

static int fx_depth;               /* scene nesting */
static int fx_hdr_on, fx_ppl_on;   /* for the current scene */

/* lights of the current view */
static float fx_lp[OGL_FX_MAX_LIGHTS][4], fx_lc[OGL_FX_MAX_LIGHTS][4], fx_ld[OGL_FX_MAX_LIGHTS][4];
static float fx_score[OGL_FX_MAX_LIGHTS];
static int fx_nlights;
static float fx_v2w[16], fx_eye[3];

/* GL objects (recreated when the context is new) */
static GLuint fx_lit_prog, fx_pre_prog, fx_down_prog, fx_up_prog, fx_comp_prog, fx_fxaa_prog, fx_soft_prog;
static GLuint fx_fbo, fx_tex, fx_depth_tex, fx_ms_fbo, fx_ms_color, fx_ms_depth;
static GLuint fx_ldr_fbo, fx_ldr_tex, fx_soft_fbo, fx_soft_tex;
static GLuint fx_env_fbo, fx_env_tex;
static int fx_env_w, fx_env_h;
static GLint fx_sprite_prev_prog;
static GLuint fx_bloom_tex[FX_BLOOM_LEVELS], fx_bloom_fbo[FX_BLOOM_LEVELS];
static int fx_bloom_w[FX_BLOOM_LEVELS], fx_bloom_h[FX_BLOOM_LEVELS], fx_bloom_n;
static int fx_w, fx_h, fx_samples;
static GLint fx_fmt;               /* the colour targets' format: GL_RGBA16F, or GL_R11F_G11F_B10F for VR eyes */
static int fx_env_taken;           /* fx_env_tex holds a copy taken this frame (see ogl_fx_cockpit_env) */
int ogl_fx_vr_eye;
/* soft sprites in VR: the depth copied for the last sprite, kept while nothing else has drawn */
static unsigned fx_face_draws;     /* faces drawn in this view (counted after each draw) */
static unsigned fx_soft_stamp;     /* fx_face_draws when the copy was taken */
static int fx_soft_have, fx_soft_rect[4];
static int fx_broken; /* a shader didn't build: effects off for the session */
/* Two sets of targets are kept: the main view's and the cockpit monitors' (a rear view or a
   guided missile drawn into the 3D cockpit's 1024x1024 screen texture, not multisampled).
   With only one set, every monitor view threw away the main view's targets and built new
   ones, then the next eye did it all again: a big stall each time. */
typedef struct fx_set
{
	GLuint fbo, tex, depth_tex, ms_fbo, ms_color, ms_depth;
	GLuint ldr_fbo, ldr_tex, soft_fbo, soft_tex;
	GLuint env_fbo, env_tex;
	int env_w, env_h, env_taken;
	GLuint bloom_tex[FX_BLOOM_LEVELS], bloom_fbo[FX_BLOOM_LEVELS];
	int bloom_w[FX_BLOOM_LEVELS], bloom_h[FX_BLOOM_LEVELS], bloom_n;
	int w, h, samples;
	GLint fmt;
} fx_set;
static fx_set fx_spare;   /* the set not in use right now (fbo 0 = none) */

/* the scene in progress */
static GLint fx_dest_draw, fx_dest_read, fx_dest_samples;
static int fx_bumps_made;          /* this view */
static long fx_bump_texels;        /* this view */

/* bump maps: wall texture name -> bump texture name */
static GLuint fx_bump_key[FX_BUMP_SLOTS], fx_bump_val[FX_BUMP_SLOTS];
#define FX_BUMP_GONE 0xFFFFFFFFu   /* a deleted slot (keeps probe chains intact) */
#define FX_BUMP_NONE 0xFFFFFFFEu   /* this texture gets no bump map */

/* ------------------------------------------------------------------------------------------------ */
/* shaders */

#define FX_QUAD_VS \
	GX_GLSL_VERSION \
	"layout(location = 0) in vec4 gx_Vertex;\n" \
	"out vec2 uv;\n" \
	"void main() { uv = gx_Vertex.xy; gl_Position = vec4(gx_Vertex.xy * 2.0 - 1.0, 0.0, 1.0); }\n"

static const char *fx_lit_vs =
	GX_GLSL_VERSION
	"layout(location = 0) in vec4 gx_Vertex;\n"
	"layout(location = 1) in vec4 gx_Color;\n"
	"layout(location = 2) in vec4 gx_MultiTexCoord0;\n"
	"layout(location = 5) in vec4 fx_ctl;\n"
	"layout(location = 8) in vec3 fx_tint;\n"
	"layout(location = 9) in vec4 fx_corecol;\n"
	"layout(location = 10) in vec3 fx_shotp;\n"
	"uniform mat4 gx_MVP, gx_ModelView, gx_TexMatrix, fx_v2w;\n"
	"out vec4 v_color;\n"
	"out vec4 v_tex;\n"
	"out vec3 v_wp;\n"
	"flat out vec4 v_ctl;\n"
	"flat out vec3 v_tint;\n"
	"flat out vec4 v_core;\n"
	"flat out vec3 v_shot;\n"
	"void main() {\n"
	"  gl_Position = gx_MVP * gx_Vertex;\n"
	"  v_color = clamp(gx_Color, 0.0, 1.0);\n"
	"  v_tex = gx_TexMatrix * gx_MultiTexCoord0;\n"
	"  v_wp = (fx_v2w * (gx_ModelView * gx_Vertex)).xyz;\n"
	"  v_ctl = fx_ctl;\n"
	"  v_tint = fx_tint;\n"
	"  v_core = fx_corecol;\n"
	"  v_shot = fx_shotp;\n"
	"}\n";

static const char *fx_lit_fs =
	GX_GLSL_VERSION
	OGL_FX_GLSL_LIGHTING
	GX_GLSL_ALPHA_TEST
	"in vec4 v_color;\n"
	"in vec4 v_tex;\n"
	"in vec3 v_wp;\n"
	"flat in vec4 v_ctl;\n"
	"flat in vec3 v_tint;\n"
	"flat in vec4 v_core;\n"
	"flat in vec3 v_shot;\n"
	"uniform sampler2D gx_Tex0;\n"
	"uniform int gx_TexMode;\n"
	"out vec4 gx_FragColor;\n"
	"void main() {\n"
	"  vec2 uv = v_tex.xy / (v_tex.w != 0.0 ? v_tex.w : 1.0);\n"
	"  vec3 n = fx_normal(v_wp);\n"
	"  vec3 nd = fx_detail(n, v_wp, uv, v_ctl.z);\n"
	"  vec4 t = gx_TexMode != 0 ? texture(gx_Tex0, uv) : vec4(1.0);\n"
	"  vec3 light = v_color.rgb;\n"
	"  if (v_ctl.x > 0.5) light = fx_lit(light * fx_cavity(nd, n), fx_dynamic(v_wp, nd), v_ctl.y);\n"
	"  vec3 own = gx_TexMode != 0 ? t.rgb : v_color.rgb;\n" /* flat-shaded bolts: their colour is the vertex colour */
	"  vec4 c = vec4(t.rgb * light * fx_glow_shot(own, v_ctl.y, v_tint, v_core, v_shot) + fx_specular(t.rgb), t.a * v_color.a);\n"
	"  if (gx_TexMode == 2) c = t;\n"
	"  if (!gx_alpha_pass(c.a)) discard;\n"
	"  gx_FragColor = c;\n"
	"}\n";

/* bright parts of the view, into the first (half size) bloom level */
static const char *fx_pre_fs =
	GX_GLSL_VERSION
	"in vec2 uv;\n"
	"uniform sampler2D src;\n"
	"uniform vec2 texel;\n"          /* of src */
	"uniform vec4 rect;\n"           /* the drawn area, in src uv: x0 y0 x1 y1 */
	"uniform float thresh, knee;\n"
	"out vec4 o;\n"
	"vec3 tap(vec2 p) {\n"
	"  if (p.x < rect.x || p.y < rect.y || p.x > rect.z || p.y > rect.w) return vec3(0.0);\n"
	"  return max(texture(src, p).rgb, vec3(0.0));\n"
	"}\n"
	"void main() {\n"
	"  vec3 c = (tap(uv + texel * vec2(-0.5, -0.5)) + tap(uv + texel * vec2(0.5, -0.5))\n"
	"          + tap(uv + texel * vec2(-0.5, 0.5)) + tap(uv + texel * vec2(0.5, 0.5))) * 0.25;\n"
	"  float b = max(c.r, max(c.g, c.b));\n"
	"  float s = clamp(b - thresh + knee, 0.0, 2.0 * knee);\n"
	"  s = s * s / (4.0 * knee + 1e-5);\n"
	"  float w = max(s, b - thresh) / max(b, 1e-5);\n"
	"  o = vec4(c * w, 1.0);\n"
	"}\n";

static const char *fx_down_fs =
	GX_GLSL_VERSION
	"in vec2 uv;\n"
	"uniform sampler2D src;\n"
	"uniform vec2 texel;\n"
	"out vec4 o;\n"
	"void main() {\n"
	"  vec3 c = texture(src, uv).rgb * 4.0\n"
	"        + texture(src, uv + texel * vec2(-1.0, -1.0)).rgb + texture(src, uv + texel * vec2(1.0, -1.0)).rgb\n"
	"        + texture(src, uv + texel * vec2(-1.0, 1.0)).rgb + texture(src, uv + texel * vec2(1.0, 1.0)).rgb;\n"
	"  o = vec4(c / 8.0, 1.0);\n"
	"}\n";

/* tent filter from the smaller level, added onto the larger one */
static const char *fx_up_fs =
	GX_GLSL_VERSION
	"in vec2 uv;\n"
	"uniform sampler2D src;\n"
	"uniform vec2 texel;\n"
	"out vec4 o;\n"
	"void main() {\n"
	"  vec3 c = texture(src, uv).rgb * 4.0;\n"
	"  c += (texture(src, uv + texel * vec2(-1.0, 0.0)).rgb + texture(src, uv + texel * vec2(1.0, 0.0)).rgb\n"
	"      + texture(src, uv + texel * vec2(0.0, -1.0)).rgb + texture(src, uv + texel * vec2(0.0, 1.0)).rgb) * 2.0;\n"
	"  c += texture(src, uv + texel * vec2(-1.0, -1.0)).rgb + texture(src, uv + texel * vec2(1.0, -1.0)).rgb\n"
	"     + texture(src, uv + texel * vec2(-1.0, 1.0)).rgb + texture(src, uv + texel * vec2(1.0, 1.0)).rgb;\n"
	"  o = vec4(c / 16.0, 1.0);\n"
	"}\n";

/* the view + bloom, through the tone curve and the grade, onto the screen (or into the FXAA input) */
static const char *fx_comp_fs =
	GX_GLSL_VERSION
	"uniform sampler2D scene, bloom;\n"
	"uniform vec2 size;\n"           /* of the scene texture */
	"uniform float bloom_gain, grade;\n"
	"uniform int use_bloom;\n"
	"uniform int heat_n;\n"         /* heat shimmer (Enhanced Explosions): blasts on screen */
	"uniform vec4 heat[24];\n"      /* x, y, radius (pixels), strength */
	"uniform float heat_t;\n"
	"out vec4 o;\n"
	"vec3 tone(vec3 c) {\n"
	"  const float K = 0.8;\n"       /* untouched below this: the game looks as it always did */
	"  float m = max(c.r, max(c.g, c.b));\n"
	"  if (m <= K) return c;\n"
	"  float t = K + (1.0 - K) * (1.0 - exp(-(m - K) / (1.0 - K)));\n"
	"  return c * (t / m);\n"
	"}\n"
	"vec3 grade_it(vec3 c, float g) {\n"
	"  float l = dot(c, vec3(0.2126, 0.7152, 0.0722));\n"
	"  c = mix(c, c * c * (3.0 - 2.0 * c), 0.35 * g);\n"                 /* a little contrast */
	"  c = mix(vec3(l), c, 1.0 + 0.18 * g);\n"                           /* a little colour */
	"  c += g * (vec3(-0.012, 0.0, 0.02) * (1.0 - l) + vec3(0.02, 0.01, -0.012) * l);\n" /* cool shadows, warm light */
	"  return clamp(c, 0.0, 1.0);\n"
	"}\n"
	"void main() {\n"
	"  vec2 p = gl_FragCoord.xy / size;\n"
	"  for (int i = 0; i < heat_n; i++) {\n"
	"    vec2 d = gl_FragCoord.xy - heat[i].xy;\n"
	"    float r = length(d) / max(heat[i].z, 1.0);\n"
	"    if (r < 1.0) {\n"
	"      float f = (1.0 - r * r);\n"
	"      f *= f * heat[i].w * clamp(heat[i].z * 0.012, 0.8, 2.5);\n" /* how many pixels it shifts (a few at most) */
	"      vec2 q = gl_FragCoord.xy * (720.0 / size.y), w;\n"     /* the same look at any resolution */
	/* heat haze: fine ripples rising through it, wavering a little sideways */
	"      float y = q.y * 0.32 - heat_t * 16.0 + sin(q.x * 0.21 + heat_t * 3.0) * 1.6 + float(i) * 2.3;\n"
	"      w.x = sin(y) * 0.6 + sin(q.x * 0.47 + y * 0.5) * 0.25;\n"
	"      w.y = sin(y * 1.3 + q.x * 0.11) * 0.8;\n"
	"      p += w * f / size;\n"
	"    }\n"
	"  }\n"
	"  vec4 s = texture(scene, p);\n"
	"  vec3 c = max(s.rgb, vec3(0.0));\n"
	"  if (use_bloom != 0) c += texture(bloom, p).rgb * bloom_gain;\n"
	"  c = tone(c);\n"
	"  if (grade > 0.0) c = grade_it(c, grade);\n"
	"  o = vec4(c, clamp(s.a, 0.0, 1.0));\n"
	"}\n";

/* FXAA (the compact console version): smooths the stair steps on edges */
static const char *fx_fxaa_fs =
	GX_GLSL_VERSION
	"uniform sampler2D src;\n"
	"uniform vec2 size;\n"
	"out vec4 o;\n"
	"float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
	"void main() {\n"
	"  vec2 rcp = 1.0 / size;\n"
	"  vec2 p = gl_FragCoord.xy * rcp;\n"
	"  vec4 m = texture(src, p);\n"
	"  float lNW = luma(texture(src, p + vec2(-1.0, -1.0) * rcp).rgb);\n"
	"  float lNE = luma(texture(src, p + vec2(1.0, -1.0) * rcp).rgb);\n"
	"  float lSW = luma(texture(src, p + vec2(-1.0, 1.0) * rcp).rgb);\n"
	"  float lSE = luma(texture(src, p + vec2(1.0, 1.0) * rcp).rgb);\n"
	"  float lM = luma(m.rgb);\n"
	"  float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));\n"
	"  float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));\n"
	"  if (lMax - lMin < max(0.0312, lMax * 0.125)) { o = m; return; }\n"
	"  vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));\n"
	"  float red = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);\n"
	"  dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + red), vec2(-8.0), vec2(8.0)) * rcp;\n"
	"  vec3 a = 0.5 * (texture(src, p + dir * (1.0 / 3.0 - 0.5)).rgb + texture(src, p + dir * (2.0 / 3.0 - 0.5)).rgb);\n"
	"  vec3 b = a * 0.5 + 0.25 * (texture(src, p - dir * 0.5).rgb + texture(src, p + dir * 0.5).rgb);\n"
	"  float lB = luma(b);\n"
	"  o = vec4((lB < lMin || lB > lMax) ? a : b, m.a);\n"
	"}\n";

/* sprites (explosions, fireballs, weapon blobs, powerups): faded out where they meet a wall */
static const char *fx_soft_vs =
	GX_GLSL_VERSION
	"layout(location = 0) in vec4 gx_Vertex;\n"
	"layout(location = 1) in vec4 gx_Color;\n"
	"layout(location = 2) in vec4 gx_MultiTexCoord0;\n"
	"uniform mat4 gx_MVP, gx_ModelView, gx_TexMatrix;\n"
	"out vec4 v_color;\n"
	"out vec4 v_tex;\n"
	"out vec3 v_vp;\n"
	"void main() {\n"
	"  gl_Position = gx_MVP * gx_Vertex;\n"
	"  v_color = clamp(gx_Color, 0.0, 1.0);\n"
	"  v_tex = gx_TexMatrix * gx_MultiTexCoord0;\n"
	"  vec4 p = gx_ModelView * gx_Vertex;\n"
	"  v_vp = p.xyz / p.w;\n"
	"}\n";

static const char *fx_soft_fs =
	GX_GLSL_VERSION
	OGL_FX_GLSL_LIGHTING
	GX_GLSL_ALPHA_TEST
	"in vec4 v_color;\n"
	"in vec4 v_tex;\n"
	"in vec3 v_vp;\n"
	"uniform sampler2D gx_Tex0, soft_depth;\n"
	"uniform int gx_TexMode;\n"
	"uniform mat4 soft_iproj;\n"
	"uniform vec4 soft_vp;\n"        /* the view's viewport, in pixels */
	"uniform float soft_fade;\n"     /* fade distance, view units */
	"uniform float soft_emissive;\n"
	"uniform vec3 soft_tint;\n"
	"uniform vec3 soft_shot;\n"
	"uniform int soft_rgb;\n"        /* additive with source factor one: fade the colour, not the alpha */
	"out vec4 gx_FragColor;\n"
	"void main() {\n"
	"  vec4 t = gx_TexMode != 0 ? texture(gx_Tex0, v_tex.xy / (v_tex.w != 0.0 ? v_tex.w : 1.0)) : vec4(1.0);\n"
	"  vec4 c = gx_TexMode == 2 ? t : t * v_color;\n"
	"  c.rgb *= fx_glow_shot(t.rgb, soft_emissive, soft_tint, vec4(0.0), soft_shot);\n"
	"  if (!gx_alpha_pass(c.a)) discard;\n"
	"  float d = texelFetch(soft_depth, ivec2(gl_FragCoord.xy), 0).r;\n"
	"  if (d < 0.99999 && soft_fade > 0.0) {\n"
	"    vec4 q = soft_iproj * vec4((gl_FragCoord.xy - soft_vp.xy) / soft_vp.zw * 2.0 - 1.0, d * 2.0 - 1.0, 1.0);\n"
	"    float f = clamp((v_vp.z - q.z / q.w) / soft_fade, 0.0, 1.0);\n"
	"    f = f * f * (3.0 - 2.0 * f);\n"
	"    if (soft_rgb != 0) c.rgb *= f; else c.a *= f;\n"
	"  }\n"
	"  gx_FragColor = c;\n"
	"}\n";

static GLuint fx_compile(GLenum type, const char *src, const char *what)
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
		con_printf(CON_URGENT, "OpenGL effects: %s shader: %s\n", what, log);
		glDeleteShader(sh);
		return 0;
	}
	return sh;
}

static GLuint fx_program(const char *vs_src, const char *fs_src, const char *what)
{
	char log[2048];
	GLint ok = 0;
	GLuint vs = fx_compile(GL_VERTEX_SHADER, vs_src, what), fs = fx_compile(GL_FRAGMENT_SHADER, fs_src, what), p;
	if (!vs || !fs)
	{
		if (vs) glDeleteShader(vs);
		if (fs) glDeleteShader(fs);
		return 0;
	}
	p = glCreateProgram();
	glAttachShader(p, vs);
	glAttachShader(p, fs);
	glLinkProgram(p);
	glDeleteShader(vs);
	glDeleteShader(fs);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		glGetProgramInfoLog(p, sizeof(log), NULL, log);
		con_printf(CON_URGENT, "OpenGL effects: %s program: %s\n", what, log);
		glDeleteProgram(p);
		return 0;
	}
	return p;
}

static void fx_set_samplers(GLuint p, const char *a, const char *b)
{
	glUseProgram(p);
	if (a) glUniform1i(glGetUniformLocation(p, a), 0);
	if (b) glUniform1i(glGetUniformLocation(p, b), 1);
}

static void fx_texture_changed(GLuint name);

/* (re)build what a new GL context lacks; 0 when the effects can't run */
static int fx_ready(void)
{
	GLint prev = 0;
	if (fx_broken)
		return 0;
	if (fx_lit_prog && glIsProgram(fx_lit_prog))
		return 1;
	/* new context: every name is gone */
	fx_fbo = fx_tex = fx_depth_tex = fx_ms_fbo = fx_ms_color = fx_ms_depth = 0;
	fx_ldr_fbo = fx_ldr_tex = fx_soft_fbo = fx_soft_tex = 0;
	fx_env_fbo = fx_env_tex = 0;
	fx_env_w = fx_env_h = 0;
	memset(fx_bloom_tex, 0, sizeof(fx_bloom_tex));
	memset(fx_bloom_fbo, 0, sizeof(fx_bloom_fbo));
	memset(fx_bump_key, 0, sizeof(fx_bump_key));
	memset(fx_bump_val, 0, sizeof(fx_bump_val));
	fx_w = fx_h = fx_samples = fx_bloom_n = 0;
	memset(&fx_spare, 0, sizeof(fx_spare));

	glGetIntegerv(GL_CURRENT_PROGRAM, &prev);
	fx_lit_prog = fx_program(fx_lit_vs, fx_lit_fs, "lit");
	fx_pre_prog = fx_program(FX_QUAD_VS, fx_pre_fs, "bloom prefilter");
	fx_down_prog = fx_program(FX_QUAD_VS, fx_down_fs, "bloom down");
	fx_up_prog = fx_program(FX_QUAD_VS, fx_up_fs, "bloom up");
	fx_comp_prog = fx_program(FX_QUAD_VS, fx_comp_fs, "composite");
	fx_fxaa_prog = fx_program(FX_QUAD_VS, fx_fxaa_fs, "FXAA");
	fx_soft_prog = fx_program(fx_soft_vs, fx_soft_fs, "soft sprites");
	if (!fx_lit_prog || !fx_pre_prog || !fx_down_prog || !fx_up_prog || !fx_comp_prog || !fx_fxaa_prog || !fx_soft_prog)
	{
		con_printf(CON_URGENT, "OpenGL effects: off (a shader didn't build)\n");
		fx_broken = 1;
		glUseProgram(prev);
		return 0;
	}
	fx_set_samplers(fx_lit_prog, "gx_Tex0", NULL);
	fx_set_samplers(fx_pre_prog, "src", NULL);
	fx_set_samplers(fx_down_prog, "src", NULL);
	fx_set_samplers(fx_up_prog, "src", NULL);
	fx_set_samplers(fx_comp_prog, "scene", "bloom");
	fx_set_samplers(fx_fxaa_prog, "src", NULL);
	fx_set_samplers(fx_soft_prog, "gx_Tex0", "soft_depth");
	glUseProgram(prev);
	ogl_gx_texture_changed = fx_texture_changed;
	con_printf(CON_NORMAL, "OpenGL effects: HDR %s, bloom %d%%, per-pixel lighting %s, bump maps %s, FXAA %s, linear light %s, grade %d%%, specular %d%%, soft sprites %s, anisotropic filtering %s\n",
		GameArg.GfxNoHdr || !GameCfg.Hdr ? "off" : "on", GameArg.GfxNoHdr || !GameCfg.Hdr ? 0 : GameArg.GfxBloom, GameArg.GfxNoPpl ? "off" : "on",
		GameArg.GfxNoPpl || GameArg.GfxNoBump ? "off" : "on",
		GameArg.GfxNoHdr || GameArg.GfxNoFxaa ? "off" : "on (when multisampling is off)",
		GameArg.GfxNoPpl || GameArg.GfxNoLinear ? "off" : "on", GameArg.GfxNoHdr ? 0 : GameArg.GfxGrade,
		GameArg.GfxNoPpl ? 0 : GameArg.GfxSpec, GameArg.GfxNoHdr || GameArg.GfxNoSoft ? "off" : "on",
		ogl_maxanisotropy <= 1.0f ? "not supported" : GameCfg.TexFilt >= 3 ? "on" : "off (Options > Graphics > Texture Filtering: Anisotropic)");
	return 1;
}

/* ------------------------------------------------------------------------------------------------ */
/* lights */

void ogl_fx_lights_begin(void)
{
	fx_nlights = 0;
}

void ogl_fx_add_light(int type, const float pos[3], const float color[3], float range, const float dir[3])
{
	ogl_fx_add_light_radius(type, pos, color, range, dir, 0);
}

void ogl_fx_add_light_radius(int type, const float pos[3], const float color[3], float range, const float dir[3], float radius)
{
	extern vms_vector Viewer_eye;
	float dx = pos[0] - f2fl(Viewer_eye.x), dy = pos[1] - f2fl(Viewer_eye.y), dz = pos[2] - f2fl(Viewer_eye.z);
	float score = (color[0] + color[1] + color[2]) / (sqrtf(dx * dx + dy * dy + dz * dz) + 10.0f);
	int i = fx_nlights;

	/* A light that can't reach anything in view is left out: every pixel would loop over it
	   for nothing, and it could push out one that matters. "In view" is a wide cone (80
	   degrees each way from straight ahead, more than any FOV or headset shows), and the
	   reach is how far the shader lets it shine, plus a margin for the cockpit. */
	if (type != OGL_FX_LIGHT_HEADLIGHT)
	{
		float reach = type == OGL_FX_LIGHT_DIM ? 4.0f * sqrtf(range > 0 ? range : 0) : range;
		float vx = pos[0] - f2fl(View_position.x), vy = pos[1] - f2fl(View_position.y), vz = pos[2] - f2fl(View_position.z);
		float dist = sqrtf(vx * vx + vy * vy + vz * vz);
		if (radius > 0 && radius < reach)
			reach = radius;
		reach += 4.0f;
		if (dist > reach)
		{
			float fx = f2fl(Unscaled_matrix.fvec.x), fy = f2fl(Unscaled_matrix.fvec.y), fz = f2fl(Unscaled_matrix.fvec.z);
			float fl = sqrtf(fx * fx + fy * fy + fz * fz);
			if (fl > 0)
			{
				float c = (vx * fx + vy * fy + vz * fz) / (dist * fl);
				float off = acosf(c < -1 ? -1 : c > 1 ? 1 : c);              /* angle off straight ahead */
				float widen = asinf(reach / dist);                            /* the light's reach as seen from here */
				if (off > 80.0f * 3.14159265f / 180.0f + widen)
					return;
			}
		}
	}

	/* VR eyes keep the strongest/nearest -vrlights (default 40: every pixel of two eyes loops
	   over them), other views up to OGL_FX_MAX_LIGHTS */
	if (fx_nlights >= (ogl_fx_vr_eye ? GameArg.GfxVRLights : OGL_FX_MAX_LIGHTS))
	{
		/* full: this one replaces the weakest, if it matters more */
		int j, weakest = 0;
		for (j = 1; j < fx_nlights; j++)
			if (fx_score[j] < fx_score[weakest])
				weakest = j;
		if (fx_score[weakest] >= score)
			return;
		i = weakest;
	}
	else
		fx_nlights++;
	fx_lp[i][0] = pos[0]; fx_lp[i][1] = pos[1]; fx_lp[i][2] = pos[2]; fx_lp[i][3] = range;
	fx_lc[i][0] = color[0]; fx_lc[i][1] = color[1]; fx_lc[i][2] = color[2]; fx_lc[i][3] = (float)type;
	fx_ld[i][0] = dir ? dir[0] : 0; fx_ld[i][1] = dir ? dir[1] : 0; fx_ld[i][2] = dir ? dir[2] : 1; fx_ld[i][3] = radius > 0 ? radius : 0;
	fx_score[i] = score;
}

/* the lights and the view, into every program that lights per pixel */
static void fx_upload(GLuint p)
{
	if (!p)
		return;
	glUseProgram(p);
	glUniform1i(glGetUniformLocation(p, "fx_n"), fx_ppl_on ? fx_nlights : 0);
	if (fx_nlights)
	{
		glUniform4fv(glGetUniformLocation(p, "fx_lp"), fx_nlights, fx_lp[0]);
		glUniform4fv(glGetUniformLocation(p, "fx_lc"), fx_nlights, fx_lc[0]);
		glUniform4fv(glGetUniformLocation(p, "fx_ld"), fx_nlights, fx_ld[0]);
	}
	glUniformMatrix4fv(glGetUniformLocation(p, "fx_v2w"), 1, GL_FALSE, fx_v2w);
	glUniform3fv(glGetUniformLocation(p, "fx_eye"), 1, fx_eye);
	glUniform1f(glGetUniformLocation(p, "fx_cap"), fx_hdr_on ? 1.15f : 1.0f);
	glUniform1f(glGetUniformLocation(p, "fx_emis"), fx_hdr_on ? 1.0f : 0.0f);
	glUniform1f(glGetUniformLocation(p, "fx_lamp"), GameArg.GfxLampGlow / 100.0f);
	glUniform1f(glGetUniformLocation(p, "fx_area"), GameArg.GfxAreaLight / 100.0f);
	glUniform1f(glGetUniformLocation(p, "fx_core"), 4.0f * GameArg.GfxLaserCore / 100.0f);
	glUniform1f(glGetUniformLocation(p, "fx_hl"), GameArg.GfxHeadlight / 100.0f);
	glUniform1i(glGetUniformLocation(p, "fx_linear"), !GameArg.GfxNoLinear);
	glUniform1i(glGetUniformLocation(p, "fx_bump"), OGL_FX_BUMP_UNIT);
	glUniform1f(glGetUniformLocation(p, "fx_spec"), fx_ppl_on ? GameArg.GfxSpec / 100.0f : 0.0f);
}

static void fx_upload_all(void)
{
	GLint prev = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prev);
	fx_upload(fx_lit_prog);
	fx_upload(fx_soft_prog);
#ifdef OGL_MERGE
	fx_upload(ogl_prog_tex2);
	fx_upload(ogl_prog_tex2m);
#endif
	glUseProgram(prev);
}

void ogl_fx_lights_end(void)
{
	static int logged;
	if (fx_depth > 0 && fx_ppl_on)
		fx_upload_all();
	if (GameArg.DbgGlDebug && fx_nlights && logged < 10)
	{
		/* -gldebug: what the per-pixel lighting gets, for the first few views with lights */
		logged++;
		con_printf(CON_NORMAL, "OpenGL effects: %d light(s) in view%s; first at %.0f %.0f %.0f, range %.0f, colour %.2f %.2f %.2f, type %d\n",
			fx_nlights, fx_depth > 0 && fx_ppl_on ? "" : " (not used: no scene or -noppl)",
			fx_lp[0][0], fx_lp[0][1], fx_lp[0][2], fx_lp[0][3], fx_lc[0][0], fx_lc[0][1], fx_lc[0][2], (int)fx_lc[0][3]);
	}
}

void ogl_fx_programs_changed(void)
{
	if (fx_depth > 0 && fx_ready())
		fx_upload_all();
}

/* view space (as the game sends vertices: x, y, -z, scaled by Matrix_scale) to world */
static void fx_compute_view(void)
{
	const float sx = f2fl(Matrix_scale.x), sy = f2fl(Matrix_scale.y), sz = f2fl(Matrix_scale.z);
	const float kx = sx != 0 ? 1.0f / (sx * sx) : 0, ky = sy != 0 ? 1.0f / (sy * sy) : 0, kz = sz != 0 ? 1.0f / (sz * sz) : 0;
	/* View_matrix rows are the view axes, each scaled by Matrix_scale */
	fx_v2w[0] = f2fl(View_matrix.rvec.x) * kx;  fx_v2w[1] = f2fl(View_matrix.rvec.y) * kx;  fx_v2w[2] = f2fl(View_matrix.rvec.z) * kx;  fx_v2w[3] = 0;
	fx_v2w[4] = f2fl(View_matrix.uvec.x) * ky;  fx_v2w[5] = f2fl(View_matrix.uvec.y) * ky;  fx_v2w[6] = f2fl(View_matrix.uvec.z) * ky;  fx_v2w[7] = 0;
	fx_v2w[8] = -f2fl(View_matrix.fvec.x) * kz; fx_v2w[9] = -f2fl(View_matrix.fvec.y) * kz; fx_v2w[10] = -f2fl(View_matrix.fvec.z) * kz; fx_v2w[11] = 0;
	fx_v2w[12] = f2fl(View_position.x); fx_v2w[13] = f2fl(View_position.y); fx_v2w[14] = f2fl(View_position.z); fx_v2w[15] = 1;
	fx_eye[0] = fx_v2w[12]; fx_eye[1] = fx_v2w[13]; fx_eye[2] = fx_v2w[14];
}

/* ------------------------------------------------------------------------------------------------ */
/* bump maps made from the wall textures */

static unsigned fx_bump_slot(GLuint key, int insert)
{
	unsigned h = (key * 2654435761u) & (FX_BUMP_SLOTS - 1), i, gone = FX_BUMP_SLOTS;
	for (i = 0; i < FX_BUMP_SLOTS; i++, h = (h + 1) & (FX_BUMP_SLOTS - 1))
	{
		if (fx_bump_key[h] == key)
			return h;
		if (fx_bump_key[h] == FX_BUMP_GONE && gone == FX_BUMP_SLOTS)
			gone = h;
		if (fx_bump_key[h] == 0)
			return insert ? (gone != FX_BUMP_SLOTS ? gone : h) : FX_BUMP_SLOTS;
	}
	return insert ? gone : FX_BUMP_SLOTS;
}

/* a wall texture went away or got new pixels: its bump map is stale */
static void fx_texture_changed(GLuint name)
{
	unsigned s;
	if (!name)
		return;
	s = fx_bump_slot(name, 0);
	if (s == FX_BUMP_SLOTS)
		return;
	if (fx_bump_val[s] && fx_bump_val[s] != FX_BUMP_NONE)
	{
		void (*cb)(GLuint) = ogl_gx_texture_changed;
		ogl_gx_texture_changed = NULL; /* deleting our own texture: no callback */
		glDeleteTextures(1, &fx_bump_val[s]);
		ogl_gx_texture_changed = cb;
	}
	fx_bump_key[s] = FX_BUMP_GONE;
	fx_bump_val[s] = 0;
}

/* height = brightness; the normal from its slope. The wall texture is bound on the active unit. */
static GLuint fx_make_bump(void)
{
	GLint w = 0, h = 0;
	unsigned char *src, *dst;
	float *lum, k;
	GLuint bump = 0;
	int x, y;
	void (*cb)(GLuint);

	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
	glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
	if (w < 8 || h < 8 || w > 2048 || h > 2048)
		return 0;
	src = (unsigned char *)malloc((size_t)w * h * 4);
	dst = (unsigned char *)malloc((size_t)w * h * 4);
	lum = (float *)malloc((size_t)w * h * sizeof(float));
	if (!src || !dst || !lum)
	{
		free(src); free(dst); free(lum);
		return 0;
	}
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, src);
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
		{
			const unsigned char *p = src + ((size_t)y * w + x) * 4;
			lum[y * w + x] = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.0f;
		}
	/* the same bump depth at any texture resolution (HD textures have more texels per feature) */
	k = 1.2f * sqrtf((float)w / 64.0f);
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
		{
			/* Sobel slope, wrapping like the wall texture */
			int xm = (x + w - 1) % w, xp = (x + 1) % w, ym = (y + h - 1) % h, yp = (y + 1) % h;
			float gx = (lum[ym * w + xp] + 2 * lum[y * w + xp] + lum[yp * w + xp]) - (lum[ym * w + xm] + 2 * lum[y * w + xm] + lum[yp * w + xm]);
			float gy = (lum[yp * w + xm] + 2 * lum[yp * w + x] + lum[yp * w + xp]) - (lum[ym * w + xm] + 2 * lum[ym * w + x] + lum[ym * w + xp]);
			float nx = -gx * k * 0.25f, ny = -gy * k * 0.25f, nz = 1.0f;
			float l = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);
			unsigned char *q = dst + ((size_t)y * w + x) * 4;
			q[0] = (unsigned char)((nx * l * 0.5f + 0.5f) * 255.0f + 0.5f);
			q[1] = (unsigned char)((ny * l * 0.5f + 0.5f) * 255.0f + 0.5f);
			q[2] = (unsigned char)((nz * l * 0.5f + 0.5f) * 255.0f + 0.5f);
			q[3] = 255;
		}
	cb = ogl_gx_texture_changed;
	ogl_gx_texture_changed = NULL;
	glGenTextures(1, &bump);
	glBindTexture(GL_TEXTURE_2D, bump);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, dst);
	glGenerateMipmap(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	ogl_fx_texture_aniso();
	ogl_gx_texture_changed = cb;
	fx_bump_texels += (long)w * h;
	free(src); free(dst); free(lum);
	return bump;
}

void ogl_fx_face_detail(unsigned texture)
{
	GLint active = GL_TEXTURE0, prev_bind = 0;
	unsigned s;
	GLuint bump;

	fx_face_bump = 0;
	if (!texture || fx_depth <= 0 || !fx_ppl_on || GameArg.GfxNoBump || !ogl_fx_face_lit)
		return;
	s = fx_bump_slot(texture, 0);
	if (s != FX_BUMP_SLOTS)
		bump = fx_bump_val[s];
	else
	{
		if (fx_bumps_made >= FX_BUMP_PER_VIEW || fx_bump_texels >= FX_BUMP_TEXELS_PER_VIEW)
			return; /* next view */
		fx_bumps_made++;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
		glActiveTexture(GL_TEXTURE0 + OGL_FX_BUMP_UNIT);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_bind);
		glBindTexture(GL_TEXTURE_2D, texture);
		bump = fx_make_bump();
		glBindTexture(GL_TEXTURE_2D, (GLuint)prev_bind);
		glActiveTexture(active);
		s = fx_bump_slot(texture, 1);
		if (s == FX_BUMP_SLOTS)
		{
			if (bump)
			{
				void (*cb)(GLuint) = ogl_gx_texture_changed;
				ogl_gx_texture_changed = NULL;
				glDeleteTextures(1, &bump);
				ogl_gx_texture_changed = cb;
			}
			return;
		}
		fx_bump_key[s] = texture;
		fx_bump_val[s] = bump ? bump : FX_BUMP_NONE;
	}
	if (!bump || bump == FX_BUMP_NONE)
		return;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	glActiveTexture(GL_TEXTURE0 + OGL_FX_BUMP_UNIT);
	glBindTexture(GL_TEXTURE_2D, bump);
	glActiveTexture(active);
	fx_face_bump = 1;
}

/* ------------------------------------------------------------------------------------------------ */
/* faces */

unsigned ogl_fx_lit_program(void)
{
	if (fx_depth <= 0)
		return 0;
	/* lit per pixel, or a glowing face (lasers, lamps) in HDR */
	if ((fx_ppl_on && ogl_fx_face_lit) || (fx_hdr_on && ogl_fx_face_emissive > 0))
		return fx_lit_prog;
	return 0;
}

void ogl_fx_face_attrib(int lit)
{
	if (fx_depth <= 0)
		return;
	if (lit < 0) /* after the draw */
	{
		fx_face_draws++;
		glVertexAttrib4f(OGL_FX_ATTR_CTL, 0.0f, 0.0f, 0.0f, 0.0f);
		glVertexAttrib3f(OGL_FX_ATTR_TINT, 1.0f, 1.0f, 1.0f);
		glVertexAttrib4f(OGL_FX_ATTR_CORE, 0.0f, 0.0f, 0.0f, 0.0f);
		glVertexAttrib3f(OGL_FX_ATTR_SHOT, 0.0f, 0.0f, 0.0f);
		fx_face_bump = 0;
	}
	else
	{
		glVertexAttrib4f(OGL_FX_ATTR_CTL, lit && fx_ppl_on ? 1.0f : 0.0f, fx_hdr_on ? ogl_fx_face_emissive : 0.0f,
			lit && fx_ppl_on && fx_face_bump ? 1.0f : 0.0f, fx_hdr_on ? ogl_fx_face_emissive_base : 0.0f);
		glVertexAttrib3f(OGL_FX_ATTR_TINT, ogl_fx_face_tint[0], ogl_fx_face_tint[1], ogl_fx_face_tint[2]);
		glVertexAttrib4f(OGL_FX_ATTR_CORE, ogl_fx_face_core[0], ogl_fx_face_core[1], ogl_fx_face_core[2], ogl_fx_face_core[3]);
		glVertexAttrib3f(OGL_FX_ATTR_SHOT, ogl_fx_face_shot[0], ogl_fx_face_shot[1], ogl_fx_face_shot[2]);
	}
}

int ogl_fx_hdr_active(void) { return fx_depth > 0 && fx_hdr_on; }

void ogl_fx_heat_add(float x, float y, float radius, float strength)
{
	int i = fx_nheat;
	if (fx_depth <= 0 || !fx_hdr_on || radius < 1.0f || strength <= 0.0f)
		return;
	if (fx_nheat >= FX_HEAT_MAX)
	{
		/* full: this one replaces the smallest, if it's bigger */
		int j;
		i = 0;
		for (j = 1; j < FX_HEAT_MAX; j++)
			if (fx_heat[j][2] * fx_heat[j][3] < fx_heat[i][2] * fx_heat[i][3])
				i = j;
		if (fx_heat[i][2] * fx_heat[i][3] >= radius * strength)
			return;
	}
	else
		fx_nheat++;
	fx_heat[i][0] = x;
	fx_heat[i][1] = y;
	fx_heat[i][2] = radius;
	fx_heat[i][3] = strength;
}

void ogl_fx_heat_face(int nv, const float *xyz)
{
	GLint vp[4];
	float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
	int i, n = 0;
	if (fx_depth <= 0 || !fx_hdr_on || nv < 3)
		return;
	if (!fx_heat_mvp_ok)
	{
		float p[16], m[16];
		int r, c;
		glGetFloatv(GL_PROJECTION_MATRIX, p);
		glGetFloatv(GL_MODELVIEW_MATRIX, m);
		for (c = 0; c < 4; c++)
			for (r = 0; r < 4; r++)
				fx_heat_mvp[c * 4 + r] = p[r] * m[c * 4] + p[4 + r] * m[c * 4 + 1] + p[8 + r] * m[c * 4 + 2] + p[12 + r] * m[c * 4 + 3];
		fx_heat_mvp_ok = 1;
	}
	glGetIntegerv(GL_VIEWPORT, vp);
	/* where it is on the screen: the box round its corners in front of the eye */
	for (i = 0; i < nv; i++)
	{
		const float *v = xyz + i * 3, *k = fx_heat_mvp;
		float cx = k[0] * v[0] + k[4] * v[1] + k[8] * v[2] + k[12];
		float cy = k[1] * v[0] + k[5] * v[1] + k[9] * v[2] + k[13];
		float cw = k[3] * v[0] + k[7] * v[1] + k[11] * v[2] + k[15];
		float sx, sy;
		if (cw < 0.5f)
			continue;
		sx = vp[0] + (cx / cw * 0.5f + 0.5f) * vp[2];
		sy = vp[1] + (cy / cw * 0.5f + 0.5f) * vp[3];
		if (sx < x0) x0 = sx;
		if (sx > x1) x1 = sx;
		if (sy < y0) y0 = sy;
		if (sy > y1) y1 = sy;
		n++;
	}
	if (n < 2 || x1 < vp[0] || y1 < vp[1] || x0 > vp[0] + vp[2] || y0 > vp[1] + vp[3])
		return;
	{
		/* steady and gentle: the air above the lava, a little past its edges */
		float r = 0.5f * sqrtf((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
		float lim = 0.75f * (vp[2] > vp[3] ? vp[2] : vp[3]);
		ogl_fx_heat_add(0.5f * (x0 + x1), 0.5f * (y0 + y1), r < lim ? r : lim, 0.35f);
	}
}
int ogl_fx_ppl_active(void) { return fx_depth > 0 && fx_ppl_on; }

/* ------------------------------------------------------------------------------------------------ */
/* HDR target */

static void fx_set_get(fx_set *t)
{
	t->fbo = fx_fbo; t->tex = fx_tex; t->depth_tex = fx_depth_tex;
	t->ms_fbo = fx_ms_fbo; t->ms_color = fx_ms_color; t->ms_depth = fx_ms_depth;
	t->ldr_fbo = fx_ldr_fbo; t->ldr_tex = fx_ldr_tex;
	t->soft_fbo = fx_soft_fbo; t->soft_tex = fx_soft_tex;
	t->env_fbo = fx_env_fbo; t->env_tex = fx_env_tex; t->env_w = fx_env_w; t->env_h = fx_env_h; t->env_taken = fx_env_taken;
	memcpy(t->bloom_tex, fx_bloom_tex, sizeof(fx_bloom_tex));
	memcpy(t->bloom_fbo, fx_bloom_fbo, sizeof(fx_bloom_fbo));
	memcpy(t->bloom_w, fx_bloom_w, sizeof(fx_bloom_w));
	memcpy(t->bloom_h, fx_bloom_h, sizeof(fx_bloom_h));
	t->bloom_n = fx_bloom_n;
	t->w = fx_w; t->h = fx_h; t->samples = fx_samples; t->fmt = fx_fmt;
}

static void fx_set_put(const fx_set *t)
{
	fx_fbo = t->fbo; fx_tex = t->tex; fx_depth_tex = t->depth_tex;
	fx_ms_fbo = t->ms_fbo; fx_ms_color = t->ms_color; fx_ms_depth = t->ms_depth;
	fx_ldr_fbo = t->ldr_fbo; fx_ldr_tex = t->ldr_tex;
	fx_soft_fbo = t->soft_fbo; fx_soft_tex = t->soft_tex;
	fx_env_fbo = t->env_fbo; fx_env_tex = t->env_tex; fx_env_w = t->env_w; fx_env_h = t->env_h; fx_env_taken = t->env_taken;
	memcpy(fx_bloom_tex, t->bloom_tex, sizeof(fx_bloom_tex));
	memcpy(fx_bloom_fbo, t->bloom_fbo, sizeof(fx_bloom_fbo));
	memcpy(fx_bloom_w, t->bloom_w, sizeof(fx_bloom_w));
	memcpy(fx_bloom_h, t->bloom_h, sizeof(fx_bloom_h));
	fx_bloom_n = t->bloom_n;
	fx_w = t->w; fx_h = t->h; fx_samples = t->samples; fx_fmt = t->fmt;
}

static void fx_free_targets(void)
{
	int i;
	void (*cb)(GLuint) = ogl_gx_texture_changed;
	ogl_gx_texture_changed = NULL;
	if (fx_fbo) glDeleteFramebuffers(1, &fx_fbo);
	if (fx_tex) glDeleteTextures(1, &fx_tex);
	if (fx_depth_tex) glDeleteTextures(1, &fx_depth_tex);
	if (fx_ms_fbo) glDeleteFramebuffers(1, &fx_ms_fbo);
	if (fx_ms_color) glDeleteRenderbuffers(1, &fx_ms_color);
	if (fx_ms_depth) glDeleteRenderbuffers(1, &fx_ms_depth);
	if (fx_ldr_fbo) glDeleteFramebuffers(1, &fx_ldr_fbo);
	if (fx_ldr_tex) glDeleteTextures(1, &fx_ldr_tex);
	if (fx_soft_fbo) glDeleteFramebuffers(1, &fx_soft_fbo);
	if (fx_soft_tex) glDeleteTextures(1, &fx_soft_tex);
	if (fx_env_fbo) glDeleteFramebuffers(1, &fx_env_fbo);
	if (fx_env_tex) glDeleteTextures(1, &fx_env_tex);
	fx_env_fbo = fx_env_tex = 0;
	fx_env_w = fx_env_h = fx_env_taken = 0;
	for (i = 0; i < FX_BLOOM_LEVELS; i++)
	{
		if (fx_bloom_fbo[i]) glDeleteFramebuffers(1, &fx_bloom_fbo[i]);
		if (fx_bloom_tex[i]) glDeleteTextures(1, &fx_bloom_tex[i]);
	}
	ogl_gx_texture_changed = cb;
	fx_fbo = fx_tex = fx_depth_tex = fx_ms_fbo = fx_ms_color = fx_ms_depth = 0;
	fx_ldr_fbo = fx_ldr_tex = fx_soft_fbo = fx_soft_tex = 0;
	memset(fx_bloom_tex, 0, sizeof(fx_bloom_tex));
	memset(fx_bloom_fbo, 0, sizeof(fx_bloom_fbo));
	fx_w = fx_h = fx_samples = fx_bloom_n = 0;
	fx_fmt = 0;
}

static GLuint fx_make_tex(int w, int h, GLint ifmt, GLenum fmt, GLenum type, GLint filter)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, type, NULL);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	return t;
}

static int fx_fbo_tex(GLuint *fbo, GLuint tex)
{
	glGenFramebuffers(1, fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

/* targets of w x h with this many samples; 0 when the driver refuses */
/* the colour format's pixel format and type, for fx_make_tex */
static GLenum fx_fmt_pix(GLint fmt) { return fmt == GL_R11F_G11F_B10F ? GL_RGB : GL_RGBA; }

static int fx_targets(int w, int h, int samples, GLint fmt)
{
	GLint prev_tex = 0;
	int i, ok = 1;
	if (fx_fbo && fx_w == w && fx_h == h && fx_samples == samples && fx_fmt == fmt)
		return 1;
	if (fx_spare.fbo && fx_spare.w == w && fx_spare.h == h && fx_spare.samples == samples && fx_spare.fmt == fmt)
	{
		/* the other view's set: swap them */
		fx_set cur;
		fx_set_get(&cur);
		fx_set_put(&fx_spare);
		fx_spare = cur;
		return 1;
	}
	if (fx_fbo)
	{
		/* keep the current set as the spare (dropping the old spare) and build a new one */
		fx_set cur;
		fx_set_get(&cur);
		fx_set_put(&fx_spare);
		fx_free_targets();
		fx_spare = cur;
	}
	else
		fx_free_targets();
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);

	/* the view: colour + depth textures (depth for the soft sprites) */
	fx_tex = fx_make_tex(w, h, fmt, fx_fmt_pix(fmt), GL_FLOAT, GL_LINEAR);
	fx_depth_tex = fx_make_tex(w, h, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, GL_NEAREST);
	glGenFramebuffers(1, &fx_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fx_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fx_tex, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, fx_depth_tex, 0);
	ok &= glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	if (samples > 1)
	{
		/* multisampled like the window, resolved into the textures */
		glGenRenderbuffers(1, &fx_ms_color);
		glBindRenderbuffer(GL_RENDERBUFFER, fx_ms_color);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, fmt, w, h);
		glGenRenderbuffers(1, &fx_ms_depth);
		glBindRenderbuffer(GL_RENDERBUFFER, fx_ms_depth);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, w, h);
		glGenFramebuffers(1, &fx_ms_fbo);
		glBindFramebuffer(GL_FRAMEBUFFER, fx_ms_fbo);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, fx_ms_color);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, fx_ms_depth);
		ok &= glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
		glBindRenderbuffer(GL_RENDERBUFFER, 0);
	}
	fx_ldr_tex = fx_make_tex(w, h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, GL_LINEAR);
	ok &= fx_fbo_tex(&fx_ldr_fbo, fx_ldr_tex);
	/* a copy of the depth under each sprite, for the soft edges */
	fx_soft_tex = fx_make_tex(w, h, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, GL_NEAREST);
	glGenFramebuffers(1, &fx_soft_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fx_soft_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, fx_soft_tex, 0);
	glDrawBuffer(GL_NONE);
	glReadBuffer(GL_NONE);
	ok &= glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;

	/* bloom chain, from half size down (VR eyes: from quarter size, a soft glow needs no more) */
	fx_bloom_n = 0;
	for (i = 0; i < FX_BLOOM_LEVELS; i++)
	{
		int sh = i + (fmt == GL_R11F_G11F_B10F ? 2 : 1);
		int bw = w >> sh, bh = h >> sh;
		if (bw < 4 || bh < 4)
			break;
		fx_bloom_w[i] = bw;
		fx_bloom_h[i] = bh;
		fx_bloom_tex[i] = fx_make_tex(bw, bh, fmt, fx_fmt_pix(fmt), GL_FLOAT, GL_LINEAR);
		ok &= fx_fbo_tex(&fx_bloom_fbo[i], fx_bloom_tex[i]);
		fx_bloom_n++;
	}
	glBindTexture(GL_TEXTURE_2D, prev_tex);
	fx_w = w;
	fx_h = h;
	fx_samples = samples;
	fx_fmt = fmt;
	if (!ok)
	{
		con_printf(CON_URGENT, "OpenGL effects: the HDR target (%dx%d, %d samples) isn't supported; HDR off\n", w, h, samples);
		fx_free_targets();
		return 0;
	}
	return 1;
}

void ogl_fx_scene_begin(void)
{
	GLint vp[4], samples = 0;
	int w, h;

	if (fx_depth++ > 0)
		return; /* a view inside a view: drawn into the outer one as it is */
	fx_hdr_on = fx_ppl_on = 0;
	fx_bumps_made = 0;
	fx_bump_texels = 0;
	fx_face_bump = 0;
	ogl_fx_face_lit = 0;
	ogl_fx_face_emissive = 0;
	if (!fx_ready())
		return;
	fx_ppl_on = !GameArg.GfxNoPpl;
	fx_hdr_on = !GameArg.GfxNoHdr && GameCfg.Hdr && ogl_fx_enhanced_allowed();
	fx_nheat = 0;
	fx_heat_mvp_ok = 0;
	fx_compute_view();

	if (fx_hdr_on)
	{
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fx_dest_draw);
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &fx_dest_read);
		glGetIntegerv(GL_VIEWPORT, vp);
		glGetIntegerv(GL_SAMPLES, &samples);
		fx_dest_samples = samples;
		w = grd_curscreen->sc_w > vp[0] + vp[2] ? grd_curscreen->sc_w : vp[0] + vp[2];
		h = grd_curscreen->sc_h > vp[1] + vp[3] ? grd_curscreen->sc_h : vp[1] + vp[3];
		if (w <= 0 || h <= 0)
			fx_hdr_on = 0;
		else
		{
			/* VR eyes: the lighter format, unless the driver turned it down once already */
			static int r11_bad;
			int ss = samples > 1 ? samples : 1, light = ogl_fx_vr_eye && !r11_bad;
			if (!fx_targets(w, h, ss, light ? GL_R11F_G11F_B10F : GL_RGBA16F))
			{
				if (light)
					r11_bad = 1;
				if (!light || !fx_targets(w, h, ss, GL_RGBA16F))
					fx_hdr_on = 0;
			}
		}
		fx_soft_have = 0;
		/* a new frame's view: the reflection copy is taken again (the second VR eye reuses it) */
		if (ogl_fx_vr_eye != 2)
			fx_env_taken = 0;
	}
	if (fx_hdr_on)
	{
		GLint scissor = glIsEnabled(GL_SCISSOR_TEST);
		GLuint target = fx_samples > 1 ? fx_ms_fbo : fx_fbo;
		glDisable(GL_SCISSOR_TEST);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
		if (fx_dest_samples <= 1 && !(ogl_fx_vr_eye && vp[0] == 0 && vp[1] == 0 && vp[2] >= fx_w && vp[3] >= fx_h))
		{
			/* start from what's already there, so anything the view doesn't cover stays */
			GLint read_buf = 0;
			glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)fx_dest_draw);
			glGetIntegerv(GL_READ_BUFFER, &read_buf);
			glReadBuffer(fx_dest_draw ? GL_COLOR_ATTACHMENT0 : GL_BACK);
			glBlitFramebuffer(0, 0, fx_w, fx_h, 0, 0, fx_w, fx_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
			glReadBuffer(read_buf);
		}
		else
		{
			GLfloat cc[4];
			glGetFloatv(GL_COLOR_CLEAR_VALUE, cc);
			glClearColor(0, 0, 0, 0);
			glClear(GL_COLOR_BUFFER_BIT);
			glClearColor(cc[0], cc[1], cc[2], cc[3]);
		}
		glBindFramebuffer(GL_FRAMEBUFFER, target);
		{
			/* the depth the view starts with: cleared, as the window's is each frame */
			GLboolean dm;
			glGetBooleanv(GL_DEPTH_WRITEMASK, &dm);
			glDepthMask(GL_TRUE);
			glClear(GL_DEPTH_BUFFER_BIT);
			glDepthMask(dm);
		}
		if (scissor)
			glEnable(GL_SCISSOR_TEST);
		ogl_gx_track_viewports(1);
	}
	fx_upload_all();
}

static void fx_quad(void)
{
	glBegin(GL_TRIANGLE_FAN);
	glVertex2f(0, 0); glVertex2f(1, 0); glVertex2f(1, 1); glVertex2f(0, 1);
	glEnd();
}

/* 4x4 inverse (column-major); 0 when singular */
static int fx_invert(const float *m, float *o)
{
	float inv[16], det;
	int i;
	inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
	inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
	inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
	inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
	inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
	inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
	inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
	inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
	inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
	inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
	inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
	inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
	inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
	inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
	inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
	inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
	det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
	if (fabsf(det) < 1e-30f)
		return 0;
	det = 1.0f / det;
	for (i = 0; i < 16; i++)
		o[i] = inv[i] * det;
	return 1;
}

/* ------------------------------------------------------------------------------------------------ */
/* soft sprites */

int ogl_fx_sprite_begin(const float *v, int n, float size)
{
	GLint vp[4], draw = 0, target, src = 0, dst = 0;
	GLfloat proj[16], iproj[16];

	if (fx_depth <= 0 || !fx_hdr_on || !fx_fbo || !fx_soft_fbo || GameArg.GfxNoSoft || n <= 0 || size <= 0)
		return 0;
	/* only into the view's own target (not a nested canvas drawn elsewhere) */
	target = fx_samples > 1 ? fx_ms_fbo : fx_fbo;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
	if (draw != target)
		return 0;
	glGetFloatv(GL_PROJECTION_MATRIX, proj);
	if (!fx_invert(proj, iproj))
		return 0;
	glGetIntegerv(GL_VIEWPORT, vp);
	if (vp[2] <= 0 || vp[3] <= 0)
		return 0;

	/* No fading where the sprite meets a wall any more (and so no copy of the depth under
	   it): Descent puts a shot's impact splash, and a missile's explosion, right on the wall
	   it hit, so the fade all but erased them (shots looked as if they went through the
	   wall). The shader is still used for the sprites' glow in HDR. */

	glGetIntegerv(GL_BLEND_SRC_RGB, &src);
	glGetIntegerv(GL_BLEND_DST_RGB, &dst);
	glGetIntegerv(GL_CURRENT_PROGRAM, &fx_sprite_prev_prog);
	glUseProgram(fx_soft_prog);
	glUniformMatrix4fv(glGetUniformLocation(fx_soft_prog, "soft_iproj"), 1, GL_FALSE, iproj);
	glUniform4f(glGetUniformLocation(fx_soft_prog, "soft_vp"), (float)vp[0], (float)vp[1], (float)vp[2], (float)vp[3]);
	glUniform1f(glGetUniformLocation(fx_soft_prog, "soft_fade"), 0.0f); /* no fade (see above) */
	glUniform1f(glGetUniformLocation(fx_soft_prog, "soft_emissive"), ogl_fx_face_emissive);
	glUniform3fv(glGetUniformLocation(fx_soft_prog, "soft_tint"), 1, ogl_fx_face_tint);
	glUniform3fv(glGetUniformLocation(fx_soft_prog, "soft_shot"), 1, ogl_fx_face_shot);
	glUniform1i(glGetUniformLocation(fx_soft_prog, "soft_rgb"), glIsEnabled(GL_BLEND) && src == GL_ONE && dst == GL_ONE);
	{
		GLint active = GL_TEXTURE0;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, fx_soft_tex);
		glActiveTexture(active);
	}
	return 1;
}

void ogl_fx_sprite_end(void)
{
	GLint active = GL_TEXTURE0;
	glUseProgram((GLuint)fx_sprite_prev_prog);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, 0);
	glActiveTexture(active);
}

int ogl_fx_light_list(const float (**lp)[4], const float (**lc)[4], const float (**ld)[4])
{
	*lp = (const float (*)[4])fx_lp;
	*lc = (const float (*)[4])fx_lc;
	*ld = (const float (*)[4])fx_ld;
	return fx_nlights;
}

unsigned ogl_fx_cockpit_env(int reuse)
{
	GLint draw = 0, read = 0, active = GL_TEXTURE0, prev_tex = 0, scissor;
	int ew, eh;
	void (*cb)(GLuint);

	if (fx_depth != 1 || !fx_hdr_on || !fx_fbo)
		return 0;
	if (reuse && fx_env_tex && fx_env_taken)
		return fx_env_tex;
	ew = fx_w / 4 > 16 ? fx_w / 4 : 16;
	eh = fx_h / 4 > 16 ? fx_h / 4 : 16;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	glActiveTexture(GL_TEXTURE0);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
	cb = ogl_gx_texture_changed;
	ogl_gx_texture_changed = NULL;
	if (!fx_env_tex || fx_env_w != ew || fx_env_h != eh)
	{
		GLint prev_fbo = 0;
		if (fx_env_fbo) glDeleteFramebuffers(1, &fx_env_fbo);
		if (fx_env_tex) glDeleteTextures(1, &fx_env_tex);
		fx_env_tex = fx_make_tex(ew, eh, fx_fmt, fx_fmt_pix(fx_fmt), GL_FLOAT, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glGenerateMipmap(GL_TEXTURE_2D);
		glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
		if (!fx_fbo_tex(&fx_env_fbo, fx_env_tex))
		{
			glDeleteFramebuffers(1, &fx_env_fbo);
			glDeleteTextures(1, &fx_env_tex);
			fx_env_fbo = fx_env_tex = 0;
		}
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
		fx_env_w = ew;
		fx_env_h = eh;
	}
	if (!fx_env_tex)
	{
		glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
		glActiveTexture(active);
		ogl_gx_texture_changed = cb;
		return 0;
	}
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
	scissor = glIsEnabled(GL_SCISSOR_TEST);
	glDisable(GL_SCISSOR_TEST);
	if (fx_samples > 1)
	{
		/* resolve what's drawn so far (the end of the view resolves again) */
		glBindFramebuffer(GL_READ_FRAMEBUFFER, fx_ms_fbo);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fx_fbo);
		glBlitFramebuffer(0, 0, fx_w, fx_h, 0, 0, fx_w, fx_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	}
	glBindFramebuffer(GL_READ_FRAMEBUFFER, fx_fbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fx_env_fbo);
	glBlitFramebuffer(0, 0, fx_w, fx_h, 0, 0, ew, eh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read);
	if (scissor)
		glEnable(GL_SCISSOR_TEST);
	glBindTexture(GL_TEXTURE_2D, fx_env_tex);
	glGenerateMipmap(GL_TEXTURE_2D);   /* the blur: the cockpit reads a coarse level */
	fx_env_taken = 1;
	glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
	glActiveTexture(active);
	ogl_gx_texture_changed = cb;
	return fx_env_tex;
}

void ogl_fx_texture_aniso(void)
{
	if (GameCfg.TexFilt >= 3 && ogl_maxanisotropy > 1.0f)
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, ogl_maxanisotropy);
}

static void fx_resolve(void)
{
	GLint rect[4], prev_prog = 0;
	int i, bloom = GameArg.GfxBloom > 0 && fx_bloom_n > 0;
	int fxaa = !GameArg.GfxNoFxaa && fx_samples <= 1 && fx_ldr_fbo;

	ogl_gx_viewport_union(rect);
	ogl_gx_track_viewports(0);
	if (rect[2] <= 0 || rect[3] <= 0)
	{
		rect[0] = rect[1] = 0;
		rect[2] = fx_w;
		rect[3] = fx_h;
	}

	glPushAttrib(GL_ALL_ATTRIB_BITS);
	glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);
	glDepthMask(GL_FALSE);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	if (fx_samples > 1)
	{
		glBindFramebuffer(GL_READ_FRAMEBUFFER, fx_ms_fbo);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fx_fbo);
		glBlitFramebuffer(0, 0, fx_w, fx_h, 0, 0, fx_w, fx_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	}

	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, 0);
	glActiveTexture(GL_TEXTURE0);

	if (bloom)
	{
		/* bright parts, then down the chain and back up */
		glUseProgram(fx_pre_prog);
		/* the taps spread to cover every source pixel under a bloom pixel (2x2 or 4x4) */
		{
			float k = fx_bloom_w[0] * 3 < fx_w ? 2.0f : 1.0f;
			glUniform2f(glGetUniformLocation(fx_pre_prog, "texel"), k / fx_w, k / fx_h);
		}
		glUniform4f(glGetUniformLocation(fx_pre_prog, "rect"), (float)rect[0] / fx_w, (float)rect[1] / fx_h,
			(float)(rect[0] + rect[2]) / fx_w, (float)(rect[1] + rect[3]) / fx_h);
		glUniform1f(glGetUniformLocation(fx_pre_prog, "thresh"), 1.0f);
		glUniform1f(glGetUniformLocation(fx_pre_prog, "knee"), 0.25f);
		glBindFramebuffer(GL_FRAMEBUFFER, fx_bloom_fbo[0]);
		glViewport(0, 0, fx_bloom_w[0], fx_bloom_h[0]);
		glBindTexture(GL_TEXTURE_2D, fx_tex);
		fx_quad();

		glUseProgram(fx_down_prog);
		for (i = 1; i < fx_bloom_n; i++)
		{
			glUniform2f(glGetUniformLocation(fx_down_prog, "texel"), 1.0f / fx_bloom_w[i - 1], 1.0f / fx_bloom_h[i - 1]);
			glBindFramebuffer(GL_FRAMEBUFFER, fx_bloom_fbo[i]);
			glViewport(0, 0, fx_bloom_w[i], fx_bloom_h[i]);
			glBindTexture(GL_TEXTURE_2D, fx_bloom_tex[i - 1]);
			fx_quad();
		}

		glUseProgram(fx_up_prog);
		glEnable(GL_BLEND);
		glBlendFunc(GL_ONE, GL_ONE);
		for (i = fx_bloom_n - 2; i >= 0; i--)
		{
			glUniform2f(glGetUniformLocation(fx_up_prog, "texel"), 1.0f / fx_bloom_w[i + 1], 1.0f / fx_bloom_h[i + 1]);
			glBindFramebuffer(GL_FRAMEBUFFER, fx_bloom_fbo[i]);
			glViewport(0, 0, fx_bloom_w[i], fx_bloom_h[i]);
			glBindTexture(GL_TEXTURE_2D, fx_bloom_tex[i + 1]);
			fx_quad();
		}
		glDisable(GL_BLEND);
	}

	/* tone curve + grade: straight onto the real target, or into the FXAA input */
	if (fxaa)
	{
		/* FXAA reads around each pixel: tone-map a small margin too */
		GLint x0 = rect[0] > 2 ? rect[0] - 2 : 0, y0 = rect[1] > 2 ? rect[1] - 2 : 0;
		GLint x1 = rect[0] + rect[2] + 2 < fx_w ? rect[0] + rect[2] + 2 : fx_w;
		GLint y1 = rect[1] + rect[3] + 2 < fx_h ? rect[1] + rect[3] + 2 : fx_h;
		glBindFramebuffer(GL_FRAMEBUFFER, fx_ldr_fbo);
		glViewport(x0, y0, x1 - x0, y1 - y0);
	}
	else
	{
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)fx_dest_draw);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)fx_dest_read);
		glViewport(rect[0], rect[1], rect[2], rect[3]);
	}
	glUseProgram(fx_comp_prog);
	glUniform2f(glGetUniformLocation(fx_comp_prog, "size"), (float)fx_w, (float)fx_h);
	glUniform1f(glGetUniformLocation(fx_comp_prog, "bloom_gain"), 0.35f * GameArg.GfxBloom / 100.0f);
	glUniform1f(glGetUniformLocation(fx_comp_prog, "grade"), GameArg.GfxGrade / 100.0f);
	glUniform1i(glGetUniformLocation(fx_comp_prog, "use_bloom"), bloom);
	{
		/* heat shimmer from this view's blasts (Enhanced Explosions) */
		extern fix64 GameTime64;
		glUniform1i(glGetUniformLocation(fx_comp_prog, "heat_n"), fx_nheat);
		if (fx_nheat)
			glUniform4fv(glGetUniformLocation(fx_comp_prog, "heat"), fx_nheat, fx_heat[0]);
		glUniform1f(glGetUniformLocation(fx_comp_prog, "heat_t"), (float)((GameTime64 >> 6) & 0xFFFFF) / 1024.0f);
		fx_nheat = 0;
	}
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, bloom ? fx_bloom_tex[0] : 0);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, fx_tex);
	fx_quad();

	if (fxaa)
	{
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)fx_dest_draw);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)fx_dest_read);
		glViewport(rect[0], rect[1], rect[2], rect[3]);
		glUseProgram(fx_fxaa_prog);
		glUniform2f(glGetUniformLocation(fx_fxaa_prog, "size"), (float)fx_w, (float)fx_h);
		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, 0);
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, fx_ldr_tex);
		fx_quad();
	}

	glUseProgram(prev_prog);
	glPopAttrib();
}

void ogl_fx_scene_end(void)
{
	if (fx_depth <= 0)
		return;
	if (--fx_depth > 0)
		return;
	if (fx_hdr_on && fx_fbo)
		fx_resolve();
	else if (fx_hdr_on)
		ogl_gx_track_viewports(0);
	fx_hdr_on = 0;
	ogl_fx_face_lit = 0;
	ogl_fx_face_emissive = 0;
	fx_face_bump = 0;
	glVertexAttrib4f(OGL_FX_ATTR_CTL, 0.0f, 0.0f, 0.0f, 0.0f);
	if (fx_ppl_on)
	{
		/* tex2 draws outside a scene must not light */
		int n = fx_nlights;
		fx_nlights = 0;
		fx_upload_all();
		fx_nlights = n;
	}
	fx_ppl_on = 0;
}
