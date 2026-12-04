/*
 * ogl_gx: the game's OpenGL 1.x/2.x calls on top of a core-profile context.
 *
 * The renderer was written for the fixed-function pipeline (matrix stack,
 * glBegin/glEnd, client vertex arrays, glAlphaFunc, glTexEnv, luminance and
 * intensity textures). A core profile (OpenGL 3.3 to 4.6) has none of that.
 * Everything below emulates those calls with core features only: the
 * matrices, colour and enable bits live here, client arrays are streamed into
 * a vertex buffer, and one GLSL 330 program does what the fixed pipeline did.
 *
 * Each file that draws includes this header after its GL headers (ogl_init.h
 * does it for most of them). The macros at the end send the legacy names here;
 * ogl_gx.c itself defines OGL_GX_IMPL to reach the real driver functions.
 *
 * The game's own GLSL programs use these names, which are kept current for
 * whichever program is bound when it draws:
 *   attributes  0 gx_Vertex, 1 gx_Color, 2 gx_MultiTexCoord0,
 *               3 gx_MultiTexCoord1, 4 gx_Normal
 *   uniforms    mat4 gx_MVP, gx_ModelView, gx_Projection, gx_TexMatrix;
 *               mat3 gx_NormalMatrix; int gx_TexMode, gx_AlphaFunc;
 *               float gx_AlphaRef
 */

#ifndef _OGL_GX_H_
#define _OGL_GX_H_

#include <GL/glew.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GX_ATTR_VERTEX    0
#define GX_ATTR_COLOR     1
#define GX_ATTR_TEXCOORD0 2
#define GX_ATTR_TEXCOORD1 3
#define GX_ATTR_NORMAL    4

/* GLSL helpers the game's programs paste into their sources */
#define GX_GLSL_VERSION "#version 330 core\n"
#define GX_GLSL_ALPHA_TEST \
	"uniform int gx_AlphaFunc;\n" \
	"uniform float gx_AlphaRef;\n" \
	"bool gx_alpha_pass(float a) {\n" \
	"  if (gx_AlphaFunc == 0) return true;\n"                 /* ALWAYS */ \
	"  if (gx_AlphaFunc == 1) return false;\n"                /* NEVER */ \
	"  if (gx_AlphaFunc == 2) return a < gx_AlphaRef;\n" \
	"  if (gx_AlphaFunc == 3) return a == gx_AlphaRef;\n" \
	"  if (gx_AlphaFunc == 4) return a <= gx_AlphaRef;\n" \
	"  if (gx_AlphaFunc == 5) return a > gx_AlphaRef;\n" \
	"  if (gx_AlphaFunc == 6) return a != gx_AlphaRef;\n" \
	"  return a >= gx_AlphaRef;\n"                            /* GEQUAL */ \
	"}\n"

/* Context setup: after glewInit, and again whenever SDL made a new context.
   debug: log the driver's GL error messages to the console (-gldebug). */
void ogl_gx_init(int debug);
/* "OpenGL x.y core" or "... compatibility", for the log */
const char *ogl_gx_context_desc(void);

/* viewport; while tracking, the union of every viewport set is kept (ogl_fx's
   scene pass composites exactly the area the 3D view drew into) */
void gxViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void ogl_gx_track_viewports(int on);
void ogl_gx_viewport_union(GLint rect[4]);

/* matrices */
void gxMatrixMode(GLenum mode);
void gxLoadIdentity(void);
void gxLoadMatrixf(const GLfloat *m);
void gxMultMatrixf(const GLfloat *m);
void gxPushMatrix(void);
void gxPopMatrix(void);
void gxOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void gxFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void gxPerspective(GLdouble fovy, GLdouble aspect, GLdouble zn, GLdouble zf);
void gxScalef(GLfloat x, GLfloat y, GLfloat z);
void gxTranslatef(GLfloat x, GLfloat y, GLfloat z);

/* immediate mode */
void gxBegin(GLenum mode);
void gxEnd(void);
void gxVertex2f(GLfloat x, GLfloat y);
void gxVertex3f(GLfloat x, GLfloat y, GLfloat z);
void gxTexCoord2f(GLfloat s, GLfloat t);
void gxColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void gxColor3f(GLfloat r, GLfloat g, GLfloat b);

/* client vertex arrays */
void gxEnableClientState(GLenum array);
void gxDisableClientState(GLenum array);
void gxVertexPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);
void gxColorPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);
void gxTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *ptr);
void gxNormalPointer(GLenum type, GLsizei stride, const void *ptr);
void gxPushClientAttrib(GLbitfield mask);
void gxPopClientAttrib(void);
void gxDrawArrays(GLenum mode, GLint first, GLsizei count);

/* fixed-function state */
void gxEnable(GLenum cap);
void gxDisable(GLenum cap);
GLboolean gxIsEnabled(GLenum cap);
void gxAlphaFunc(GLenum func, GLclampf ref);
void gxTexEnvi(GLenum target, GLenum pname, GLint param);
void gxShadeModel(GLenum mode);
void gxHint(GLenum target, GLenum mode);
void gxPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities);
void gxPushAttrib(GLbitfield mask);
void gxPopAttrib(void);
void gxGetIntegerv(GLenum pname, GLint *v);
void gxGetFloatv(GLenum pname, GLfloat *v);
void gxGetBooleanv(GLenum pname, GLboolean *v);
const GLubyte *gxGetString(GLenum name);

/* textures */
/* called with a texture's name when it is deleted or its level 0 is uploaded again
   (ogl_fx keeps a bump map per wall texture) */
extern void (*ogl_gx_texture_changed)(GLuint name);
void gxDeleteTextures(GLsizei n, const GLuint *names);
void gxTexParameteri(GLenum target, GLenum pname, GLint param);
void gxTexParameterf(GLenum target, GLenum pname, GLfloat param);
void gxTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void *pixels);
void gxGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *v);
GLint gxBuild2DMipmaps(GLenum target, GLint internalformat, GLsizei w, GLsizei h, GLenum format, GLenum type, const void *pixels);

/* entry points GLEW reaches through pointers: kept as pointers, so the
   game's "if (glActiveTexture)" checks still read the same */
typedef void (*gx_enum_fp)(GLenum);
typedef void (*gx_uint_fp)(GLuint);
typedef void (*gx_enum_uint_fp)(GLenum, GLuint);
typedef void (*gx_attrib_fp)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
extern gx_enum_fp gxActiveTexture_p, gxClientActiveTexture_p;
extern gx_uint_fp gxUseProgram_p, gxBindVertexArray_p, gxLinkProgram_p, gxDeleteProgram_p;
extern gx_uint_fp gxEnableVertexAttribArray_p, gxDisableVertexAttribArray_p;
extern gx_enum_uint_fp gxBindBuffer_p;
extern gx_attrib_fp gxVertexAttribPointer_p;

#ifdef __cplusplus
}
#endif

#ifndef OGL_GX_IMPL
/* Legacy names to the emulation. On Windows loadgl.h first maps the GL 1.1
   names to its dgl* pointers; those are replaced here. */
#undef glViewport
#undef glMatrixMode
#undef glLoadIdentity
#undef glLoadMatrixf
#undef glMultMatrixf
#undef glPushMatrix
#undef glPopMatrix
#undef glOrtho
#undef glFrustum
#undef glScalef
#undef glTranslatef
#undef glBegin
#undef glEnd
#undef glVertex2f
#undef glVertex3f
#undef glTexCoord2f
#undef glColor4f
#undef glColor3f
#undef glEnableClientState
#undef glDisableClientState
#undef glVertexPointer
#undef glColorPointer
#undef glTexCoordPointer
#undef glNormalPointer
#undef glPushClientAttrib
#undef glPopClientAttrib
#undef glDrawArrays
#undef glEnable
#undef glDisable
#undef glIsEnabled
#undef glAlphaFunc
#undef glTexEnvi
#undef glShadeModel
#undef glHint
#undef glPrioritizeTextures
#undef glPushAttrib
#undef glPopAttrib
#undef glGetIntegerv
#undef glGetFloatv
#undef glGetBooleanv
#undef glGetString
#undef glTexParameteri
#undef glTexParameterf
#undef glTexImage2D
#undef glDeleteTextures
#undef glGetTexLevelParameteriv
#undef glActiveTexture
#undef glClientActiveTexture
#undef glUseProgram
#undef glBindVertexArray
#undef glLinkProgram
#undef glDeleteProgram
#undef glEnableVertexAttribArray
#undef glDisableVertexAttribArray
#undef glBindBuffer
#undef glVertexAttribPointer

#define glViewport gxViewport
#define glMatrixMode gxMatrixMode
#define glLoadIdentity gxLoadIdentity
#define glLoadMatrixf gxLoadMatrixf
#define glMultMatrixf gxMultMatrixf
#define glPushMatrix gxPushMatrix
#define glPopMatrix gxPopMatrix
#define glOrtho gxOrtho
#define glFrustum gxFrustum
#define glScalef gxScalef
#define glTranslatef gxTranslatef
#define glBegin gxBegin
#define glEnd gxEnd
#define glVertex2f gxVertex2f
#define glVertex3f gxVertex3f
#define glTexCoord2f gxTexCoord2f
#define glColor4f gxColor4f
#define glColor3f gxColor3f
#define glEnableClientState gxEnableClientState
#define glDisableClientState gxDisableClientState
#define glVertexPointer gxVertexPointer
#define glColorPointer gxColorPointer
#define glTexCoordPointer gxTexCoordPointer
#define glNormalPointer gxNormalPointer
#define glPushClientAttrib gxPushClientAttrib
#define glPopClientAttrib gxPopClientAttrib
#define glDrawArrays gxDrawArrays
#define glEnable gxEnable
#define glDisable gxDisable
#define glIsEnabled gxIsEnabled
#define glAlphaFunc gxAlphaFunc
#define glTexEnvi gxTexEnvi
#define glShadeModel gxShadeModel
#define glHint gxHint
#define glPrioritizeTextures gxPrioritizeTextures
#define glPushAttrib gxPushAttrib
#define glPopAttrib gxPopAttrib
#define glGetIntegerv gxGetIntegerv
#define glGetFloatv gxGetFloatv
#define glGetBooleanv gxGetBooleanv
#define glGetString gxGetString
#define glTexParameteri gxTexParameteri
#define glTexParameterf gxTexParameterf
#define glTexImage2D gxTexImage2D
#define glDeleteTextures gxDeleteTextures
#define glGetTexLevelParameteriv gxGetTexLevelParameteriv
#define glActiveTexture gxActiveTexture_p
#define glClientActiveTexture gxClientActiveTexture_p
#define glUseProgram gxUseProgram_p
#define glBindVertexArray gxBindVertexArray_p
#define glLinkProgram gxLinkProgram_p
#define glDeleteProgram gxDeleteProgram_p
#define glEnableVertexAttribArray gxEnableVertexAttribArray_p
#define glDisableVertexAttribArray gxDisableVertexAttribArray_p
#define glBindBuffer gxBindBuffer_p
#define glVertexAttribPointer gxVertexAttribPointer_p
#endif /* !OGL_GX_IMPL */

#endif /* _OGL_GX_H_ */
