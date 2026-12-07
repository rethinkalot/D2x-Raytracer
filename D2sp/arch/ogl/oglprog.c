#include "ogl_init.h"
#include "oglprog.h"
#include "dxxerror.h"
#include "ogl_fx.h"

GLuint ogl_prog_tex2, ogl_prog_tex2m;
GLuint ogl_tex2_mat, ogl_tex2m_mat;

GLfloat ogl_mat_ortho[16] = {
	1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 1, 0,
    0, 0, 0, 1 };

GLuint ogl_mk_prog(const char *vert_src, const char *frag_src) {
	char msg[2048];
	GLint val = 0;
	GLuint vert = glCreateShader(GL_VERTEX_SHADER);
	if (!vert) {
		Error("creating vert failed");
		return 0;
	}
	glShaderSource(vert, 1, &vert_src, NULL);
	glCompileShader(vert);
	glGetShaderiv(vert, GL_COMPILE_STATUS, &val);
	if (!val) {
        glGetShaderInfoLog(vert, sizeof(msg), NULL, msg);
		Error("compiling vert failed: %s", msg);
		return 0;
	}
	GLuint frag = glCreateShader(GL_FRAGMENT_SHADER);
	if (!frag) {
		Error("creating frag failed");
		return 0;
	}
	glShaderSource(frag, 1, &frag_src, NULL);
	glCompileShader(frag);
	val = 0;
	glGetShaderiv(frag, GL_COMPILE_STATUS, &val);
	if (!val) {
        glGetShaderInfoLog(frag, sizeof(msg), NULL, msg);
        Error("compiling frag failed: %s", msg);
        return 0;
	}
	GLuint prog = glCreateProgram();
	if (!prog) {
		Error("creating prog failed");
		return 0;
	}
	glAttachShader(prog, vert);
	glAttachShader(prog, frag);
	glBindAttribLocation(prog, OGL_APOS, "apos");
	glBindAttribLocation(prog, OGL_ACOLOR, "acolor");
	glBindAttribLocation(prog, OGL_ATEXCOORD, "atexcoord");
	glBindAttribLocation(prog, OGL_ATEXCOORD2, "atexcoord2");
	glLinkProgram(prog);
	glGetProgramiv(prog, GL_LINK_STATUS, &val);
	if (!val) {
        glGetProgramInfoLog(prog, sizeof(msg), NULL, msg);
		Error("linking prog failed: %s", msg);
	}
	glDeleteShader(frag);
	glDeleteShader(vert);
	return prog;
}

#include "../../main/shieldfx_gl.h"

void ogl_init_prog() {
	ogl_init_shield_prog(); // shield bubbles (shieldgl.c)
	ogl_prog_tex2 = ogl_mk_prog(GX_GLSL_VERSION
		"in vec3 apos;"
		"\n in vec4 acolor;"
		"\n in vec2 atexcoord;"
		"\n in vec2 atexcoord2;"
		"\n out vec2 vtexcoord;"
		"\n out vec2 vtexcoord2;"
		"\n out vec4 vcolor;"
		"\n layout(location = 5) in vec4 fx_ctl;" // per-pixel lighting / glow (ogl_fx)
		"\n uniform mat4 fx_v2w;"
		"\n out vec3 vwp;"
		"\n flat out vec4 vctl;"
		"\n uniform mat4 umat;"
		"\n void main() {"
		"\n  gl_Position = umat * vec4(apos, 1.0);"
		"\n  vcolor = acolor; vtexcoord = atexcoord; vtexcoord2 = atexcoord2;"
		"\n  vwp = (fx_v2w * vec4(apos, 1.0)).xyz; vctl = fx_ctl;"
		"\n }",
		//"precision mediump float;"
		GX_GLSL_VERSION
		GX_GLSL_ALPHA_TEST // glAlphaFunc, which the fixed pipeline applied after this program
		OGL_FX_GLSL_LIGHTING
		"\n in vec3 vwp;"
		"\n flat in vec4 vctl;"
		"\n in vec2 vtexcoord;"
		"\n in vec2 vtexcoord2;"
		"\n in vec4 vcolor;"
		"\n out vec4 gx_FragColor;"
		"\n uniform sampler2D utex;"
		"\n uniform sampler2D utex2;"
		"\n void main() {"
		"\n  vec3 n = fx_normal(vwp);"
		"\n  vec4 bot = texture(utex, vtexcoord), ovl = texture(utex2, vtexcoord2);"
		"\n  vec3 nd = normalize(mix(fx_detail(n, vwp, vtexcoord, vctl.z), n, ovl.a));" // the overlay (switches, decals) stays flat
		"\n  vec4 lit = vcolor;"
		"\n  float em = mix(vctl.w, vctl.y, ovl.a);" // a lamp/sign overlay is the light source, not the rock around it
		"\n  if (vctl.x > 0.5) lit.rgb = fx_lit(lit.rgb * fx_cavity(nd, n), fx_dynamic(vwp, nd), em);"
		"\n  vec4 c = vec4(mix(bot.rgb, ovl.rgb, ovl.a), bot.a + ovl.a - bot.a * ovl.a);" // same as 1 - (1 - bot.a) * (1 - ovl.a)
		"\n  gx_FragColor = lit * vec4(c.rgb * fx_glow(c.rgb, em), c.a);"
		"\n  gx_FragColor.rgb += fx_specular(c.rgb);"
		"\n  if (!gx_alpha_pass(gx_FragColor.a)) discard;"
		"\n }");

	ogl_prog_tex2m = ogl_mk_prog(GX_GLSL_VERSION
		"in vec3 apos;"
		"\n in vec4 acolor;"
		"\n in vec2 atexcoord;"
		"\n in vec2 atexcoord2;"
		"\n out vec2 vtexcoord;"
		"\n out vec2 vtexcoord2;"
		"\n out vec4 vcolor;"
		"\n layout(location = 5) in vec4 fx_ctl;" // per-pixel lighting / glow (ogl_fx)
		"\n uniform mat4 fx_v2w;"
		"\n out vec3 vwp;"
		"\n flat out vec4 vctl;"
		"\n uniform mat4 umat;"
		"\n void main() {"
		"\n  gl_Position = umat * vec4(apos, 1.0);"
		"\n  vcolor = acolor; vtexcoord = atexcoord; vtexcoord2 = atexcoord2;"
		"\n  vwp = (fx_v2w * vec4(apos, 1.0)).xyz; vctl = fx_ctl;"
		"\n }",
		//"precision mediump float;"
		GX_GLSL_VERSION
		GX_GLSL_ALPHA_TEST // glAlphaFunc, which the fixed pipeline applied after this program
		OGL_FX_GLSL_LIGHTING
		"\n in vec3 vwp;"
		"\n flat in vec4 vctl;"
		"\n in vec2 vtexcoord;"
		"\n in vec2 vtexcoord2;"
		"\n in vec4 vcolor;"
		"\n out vec4 gx_FragColor;"
		"\n uniform sampler2D utex;"
		"\n uniform sampler2D utex2;"
		"\n uniform sampler2D utex2m;"
		"\n void main() {"
		"\n  vec3 n = fx_normal(vwp);"
		"\n  vec4 bot = texture(utex, vtexcoord), ovl = texture(utex2, vtexcoord2);"
		"\n  vec3 nd = normalize(mix(fx_detail(n, vwp, vtexcoord, vctl.z), n, ovl.a));" // the overlay (switches, decals) stays flat
		"\n  vec4 lit = vcolor;"
		"\n  float em = mix(vctl.w, vctl.y, ovl.a);" // a lamp/sign overlay is the light source, not the rock around it
		"\n  if (vctl.x > 0.5) lit.rgb = fx_lit(lit.rgb * fx_cavity(nd, n), fx_dynamic(vwp, nd), em);"
		"\n  vec4 c = vec4(mix(bot.rgb, ovl.rgb, ovl.a), bot.a + ovl.a - bot.a * ovl.a);" // same as 1 - (1 - bot.a) * (1 - ovl.a)
		"\n  vec4 mask = texture(utex2m, vtexcoord2);"
		"\n  gx_FragColor = lit * vec4(c.rgb * fx_glow(c.rgb, em), c.a * mask.a);"
		"\n  gx_FragColor.rgb += fx_specular(c.rgb);"
		"\n  if (!gx_alpha_pass(gx_FragColor.a)) discard;"
		"\n }");

	ogl_tex2_mat = glGetUniformLocation(ogl_prog_tex2, "umat");
	ogl_tex2m_mat = glGetUniformLocation(ogl_prog_tex2m, "umat");

	glUseProgram(ogl_prog_tex2);
	glUniform1i(glGetUniformLocation(ogl_prog_tex2, "utex"), 0);
	glUniform1i(glGetUniformLocation(ogl_prog_tex2, "utex2"), 1);

	glUseProgram(ogl_prog_tex2m);
	glUniform1i(glGetUniformLocation(ogl_prog_tex2m, "utex"), 0);
	glUniform1i(glGetUniformLocation(ogl_prog_tex2m, "utex2"), 1);
	glUniform1i(glGetUniformLocation(ogl_prog_tex2m, "utex2m"), 2);

	glUseProgram(0);
	ogl_fx_programs_changed(); // new programs: give them the lights
}

void ogl_done_prog() {
	ogl_done_shield_prog();
	if (ogl_prog_tex2m) {
		glDeleteProgram(ogl_prog_tex2m);
		ogl_prog_tex2m = 0;
	}
	if (ogl_prog_tex2) {
		glDeleteProgram(ogl_prog_tex2);
		ogl_prog_tex2 = 0;
	}
}

void ogl_prog_set_matrix(GLfloat *mat) {
	if (ogl_prog_tex2) {
		glUseProgram(ogl_prog_tex2);
		glUniformMatrix4fv(ogl_tex2_mat, 1, GL_FALSE, mat);
	}

	if (ogl_prog_tex2m) {
		glUseProgram(ogl_prog_tex2m);
		glUniformMatrix4fv(ogl_tex2m_mat, 1, GL_FALSE, mat);
	}

	glUseProgram(0);
}
