/*
 * ogl_fx: the 3D view's modern look.
 *
 *  - HDR: the world is drawn into a half-float target, so lights, lasers and
 *    explosions can go past white. At the end of the view a tone curve maps it
 *    back to the screen (unchanged below 0.8, a smooth shoulder above) and bloom
 *    adds the glow around whatever went past white.
 *  - Per-pixel dynamic lighting: the game's moving lights (lasers, flares,
 *    explosions, muzzle flashes, headlights, glowing robots) are evaluated per
 *    pixel for walls and robots, with the game's own falloff, instead of being
 *    added at the corners of each face.
 *
 *  - Surface detail: a bump map made from each wall texture tilts the per-pixel light.
 *  - Overlapping dynamic lights mixed in linear space, FXAA, an optional colour grade.
 *  - Specular highlights from the dynamic lights (shine strength from the texture: grey
 *    metal shines, coloured rock barely).
 *  - Soft sprites: explosions, fireballs and weapon blobs fade out where they meet a wall
 *    instead of being cut by it, and glow (bloom) in HDR.
 *
 * Command line: -nohdr (none of the screen effects), -bloom <percent> (default 100,
 * 0 = off), -noppl (per-vertex dynamic lighting, as before), -nobump,
 * -nofxaa, -nolinear, -grade <percent> (default 40, 0 = off), -spec <percent> (default 100,
 * 0 = off), -nosoft, -lampglow <percent> (default 50; 100 = as bright as before),
 * -lasercore <percent> (default 100, 0 = the core glows like the shell),
 * -headlight <percent> (default 100 = the game's own strength), -lavaglow <percent> (default 35),
 * -shotradius <units> (default 35; how far a shot's light reaches, explosions twice that),
 * -arealight <percent> (default 115; the mine's own light). Per weapon: weapon_fx.cfg.
 */

#ifndef _OGL_FX_H_
#define _OGL_FX_H_

#define OGL_FX_MAX_LIGHTS 64
#define OGL_FX_ATTR_CTL   5   /* vertex attribute: x = per-pixel lit, y = emissive (light-casting texture), z = has a bump map */
#define OGL_FX_BUMP_UNIT  3   /* texture unit of the wall's bump map */
#define OGL_FX_ATTR_TINT  8   /* vertex attribute: the glow colour of a shot or explosion (1 1 1 = its own colours) */
#define OGL_FX_ATTR_CORE  9   /* vertex attribute: a flat-shaded shot's core colour (w = 1 when it has one) */
#define OGL_FX_ATTR_SHOT  10  /* vertex attribute: a shot (1, core strength, core whiteness), or 0 */

/* Lights of the current view, in world units (render.c / lighting.c) */
#define OGL_FX_LIGHT_POINT     0   /* emission / distance, up to range */
#define OGL_FX_LIGHT_DIM       1   /* emission / (distance/4)^2, up to range (dim sources) */
#define OGL_FX_LIGHT_HEADLIGHT 2   /* the headlight cone along dir */

#ifdef __cplusplus
extern "C" {
#endif

void ogl_fx_lights_begin(void);
void ogl_fx_add_light(int type, const float pos[3], const float color[3], float range, const float dir[3]);
/* the same, with the light kept within radius (world units; 0 = the game's own reach): it fades
   out smoothly by then, so a shot lights the walls around it, not the whole corridor */
void ogl_fx_add_light_radius(int type, const float pos[3], const float color[3], float range, const float dir[3], float radius);
void ogl_fx_lights_end(void);

/* around the 3D view (render_frame); nested views are drawn straight into the outer one */
void ogl_fx_scene_begin(void);
void ogl_fx_scene_end(void);

int ogl_fx_hdr_active(void);   /* inside a scene, HDR on */
int ogl_fx_enhanced_allowed(void); /* the netgame allows Enhanced Lighting Effects (lighting.c); 1 outside netgames */
int ogl_fx_ppl_active(void);   /* inside a scene, per-pixel lighting on */

/* What the next textured faces are (g3_draw_tmap / g3_draw_tmap_2 read these) */
extern int ogl_fx_face_lit;        /* add the per-pixel dynamic light */
extern float ogl_fx_face_emissive; /* 0..1: how much this face is a light source (bloom) */
extern float ogl_fx_face_emissive_base; /* overlay faces: the base texture's glow; the overlay's own pixels use ogl_fx_face_emissive */
extern float ogl_fx_face_tint[3];  /* the colour its glow takes (shots: the colour of the bolt; else 1 1 1) */
extern float ogl_fx_face_shot[3];  /* a shot: 1, its core strength and whiteness (weapon_fx.cfg); else 0 */
extern float ogl_fx_face_core[4];  /* a laser bolt's core colour, w = 1 when known (its polygons of that colour burn white-hot) */
/* Enhanced Explosions (ogl_particles): heat shimmer around a fresh blast in this view, at x, y
   (pixels of the view's target, as the viewport), radius in pixels, strength 0..1. Done when
   the view goes on the screen (HDR only). */
void ogl_fx_heat_add(float x, float y, float radius, float strength);
/* render_face: a lava face (its corners as sent: view space x, y, -z); it shimmers steadily */
void ogl_fx_heat_face(int nv, const float *xyz);

/* g3_draw_tmap: the per-pixel lit program, or 0 when the face isn't lit */
unsigned ogl_fx_lit_program(void);
/* the bump map of the wall texture about to draw (binds unit 3); 0 = none */
void ogl_fx_face_detail(unsigned texture);
/* set the per-face vertex attribute for the program about to draw (lit or not; -1 after the draw) */
void ogl_fx_face_attrib(int lit);

/* the 3D cockpit: the view's lights (positions/ranges, colours/types, directions/radii, as
   ogl_fx_add_light took them; returns how many) */
int ogl_fx_light_list(const float (**lp)[4], const float (**lc)[4], const float (**ld)[4]);
/* the 3D cockpit, before it draws: a small, blurred (mipmapped) copy of the view drawn so far,
   for its reflections and the colour of the light around it; 0 when there's none (no HDR).
   reuse = 1: hand back the copy already taken this frame (the second VR eye) instead of
   taking a new one, when there is one. */
unsigned ogl_fx_cockpit_env(int reuse);

/* set before ogl_fx_scene_begin: 0 = a normal view, 1/2 = a VR eye. The eyes draw into
   lighter HDR targets (11/11/10-bit float colour, half the memory traffic of 16-bit RGBA). */
extern int ogl_fx_vr_eye;

/* g3_draw_bitmap: a sprite about to draw, v = its n corners as sent (view space), size = its
   smaller half-extent. 1 = the soft sprite program is bound: draw, then ogl_fx_sprite_end(). */
int ogl_fx_sprite_begin(const float *v, int n, float size);
void ogl_fx_sprite_end(void);

/* anisotropic filtering for the texture bound on the active unit, when the game's
   Texture Filtering option is Anisotropic (mipmapped textures only) */
void ogl_fx_texture_aniso(void);


/* the game's programs that include OGL_FX_GLSL_LIGHTING get the lights too */
void ogl_fx_programs_changed(void);

#ifdef __cplusplus
}
#endif

/* GLSL for a fragment shader:
 *   fx_normal(wp)                  the surface normal at world position wp (toward the eye)
 *   fx_detail(n, wp, uv, has)      n tilted by the wall texture's bump map (unit 3) when has > 0.5
 *   fx_dynamic(wp, n)              the dynamic light there (several lights summed in linear light when fx_linear)
 *   fx_specular(texel)             the shine of those lights on this texel (call after fx_dynamic)
 *   fx_combine(static, dynamic)    static + dynamic, as the game adds them
 *   fx_lit(static, dynamic, emis)  the light a surface takes: eased into fx_cap, light sources take less
 *   fx_cavity(nd, n)               slight darkening where the bump tilts away (1 on flat ground)
 *   fx_glow(texel, emissive)       brightening of a light-casting texture's bright texels
 *   fx_glow_shot(.., tint, core)   a shot: its coloured shell glows in the tint, its core white-hot
 *   fx_glow_tinted(.., tint)       the same, the core found by colour (blob shots) */
#define OGL_FX_GLSL_LIGHTING \
	"uniform int fx_n;\n" \
	"uniform vec4 fx_lp[64];\n"      /* xyz position, w range */ \
	"uniform vec4 fx_lc[64];\n"      /* rgb emission, w type */ \
	"uniform vec4 fx_ld[64];\n"      /* headlight direction; w: point lights' radius (0 = none) */ \
	"uniform vec3 fx_eye;\n" \
	"uniform float fx_cap;\n"        /* most light a surface takes */ \
	"uniform float fx_emis;\n"       /* glow gain for light-casting textures (HDR only) */ \
	"uniform float fx_area;\n"       /* the mine's own light (-arealight) */ \
	"uniform float fx_lamp;\n"       /* lamps, light fixtures, door lights: how much of that (-lampglow) */ \
	"uniform float fx_hl;\n"         /* headlight strength (-headlight) */ \
	"uniform float fx_core;\n"       /* how far a shot's core outshines its shell (-laser core) */ \
	"uniform int fx_linear;\n" \
	"uniform sampler2D fx_bump;\n" \
	"uniform float fx_spec;\n"       /* specular strength, 0 = off */ \
	"vec3 fx_spec_acc = vec3(0.0);\n" \
	"vec3 fx_normal(vec3 wp) {\n" \
	"  vec3 n = cross(dFdx(wp), dFdy(wp));\n" \
	"  float l = length(n);\n" \
	"  n = l > 1e-12 ? n / l : vec3(0.0, 0.0, 1.0);\n" \
	"  return dot(n, fx_eye - wp) < 0.0 ? -n : n;\n" \
	"}\n" \
	"vec3 fx_detail(vec3 n, vec3 wp, vec2 uv, float has) {\n" \
	"  vec3 dp1 = dFdx(wp), dp2 = dFdy(wp);\n" \
	"  vec2 du1 = dFdx(uv), du2 = dFdy(uv);\n" \
	"  vec3 tn = texture(fx_bump, uv).xyz * 2.0 - 1.0;\n" \
	"  vec3 p2 = cross(dp2, n), p1 = cross(n, dp1);\n" \
	"  vec3 t = p2 * du1.x + p1 * du2.x, b = p2 * du1.y + p1 * du2.y;\n" \
	"  float m = max(dot(t, t), dot(b, b));\n" \
	"  if (has < 0.5 || m < 1e-20) return n;\n" \
	"  m = inversesqrt(m);\n" \
	"  vec3 d = normalize(t * m * tn.x + b * m * tn.y + n * tn.z);\n" \
	"  return dot(d, n) > 0.05 ? d : n;\n" \
	"}\n" \
	"vec3 fx_dynamic(vec3 wp, vec3 n) {\n" \
	"  vec3 sum = vec3(0.0), v = normalize(fx_eye - wp);\n" \
	"  fx_spec_acc = vec3(0.0);\n" \
	"  for (int i = 0; i < fx_n; i++) {\n" \
	"    vec3 d = wp - fx_lp[i].xyz;\n" \
	"    float dist = length(d), range = fx_lp[i].w, k;\n" \
	"    int type = int(fx_lc[i].w + 0.5);\n" \
	"    vec3 dn = d / max(dist, 1e-4);\n" \
	"    if (type == 1) {\n" \
	"      float q = dist * dist / 16.0;\n" \
	"      if (q >= range) continue;\n" \
	"      k = (1.0 - smoothstep(0.7 * range, range, q)) / max(q, 4.0);\n" \
	"    } else if (type == 2) {\n" \
	"      float q = dist * 0.125;\n" \
	"      if (q >= range) continue;\n" \
	"      float dt = dot(dn, fx_ld[i].xyz);\n" \
	"      k = dt < 0.5 ? 1.0 / (10.0 * max(dist, 4.0)) : dt * dt / 8.0;\n" \
	"      k *= 1.0 - smoothstep(0.7 * range, range, q);\n" \
	"      k *= fx_hl;\n" /* -headlight; 100 = the game's own strength */ \
	"    } else {\n" \
	"      if (dist >= range) continue;\n" \
	"      k = (1.0 - smoothstep(0.7 * range, range, dist)) / max(dist, 4.0);\n" \
	"    }\n" \
	/* shots and explosions: kept within their radius, bright up close, gone by its edge */ \
	"    if (type != 2 && fx_ld[i].w > 0.0) {\n" \
	"      if (dist >= fx_ld[i].w) continue;\n" \
	"      float f = 1.0 - (dist * dist) / (fx_ld[i].w * fx_ld[i].w);\n" \
	"      k *= f * f;\n" \
	"    }\n" \
	"    float facing = clamp((dot(n, -dn) + 0.3) / 1.3, 0.0, 1.0);\n" \
	"    vec3 c = max(fx_lc[i].rgb * (k * facing), vec3(0.0));\n" \
	"    sum += fx_linear != 0 ? pow(c, vec3(2.2)) : c;\n" \
	"    float nl = dot(n, -dn);\n" \
	"    if (fx_spec > 0.0 && nl > 0.0) {\n" \
	"      float nh = max(dot(n, normalize(v - dn)), 0.0);\n" \
	"      float sk = type == 2 ? 0.15 : 1.0;\n" /* the headlight shines straight back at you: little shine */ \
	/* nh^8 and nh^48 by multiplying (cheaper than pow, same values) */ \
	"      float n2 = nh * nh, n4 = n2 * n2, n8 = n4 * n4, n16 = n8 * n8;\n" \
	"      fx_spec_acc += max(fx_lc[i].rgb * (sk * k * nl * (n16 * n16 * n16 + n8 * 0.08)), vec3(0.0));\n" \
	"    }\n" \
	"  }\n" \
	"  return fx_linear != 0 ? pow(sum, vec3(1.0 / 2.2)) : sum;\n" \
	"}\n" \
	"vec3 fx_specular(vec3 texel) {\n" \
	"  float l = dot(texel, vec3(0.299, 0.587, 0.114));\n" \
	"  float mx = max(texel.r, max(texel.g, texel.b)), mn = min(texel.r, min(texel.g, texel.b));\n" \
	"  float gloss = 0.7 * smoothstep(0.1, 0.55, l) * (1.0 - 0.8 * (mx > 0.0 ? (mx - mn) / mx : 0.0));\n" \
	"  vec3 s = fx_spec_acc * (gloss * fx_spec);\n" \
	"  return s / (vec3(1.0) + 0.8 * s);\n" /* rolls off: a bright glint, never a white blot */ \
	"}\n" \
	"vec3 fx_lit(vec3 s, vec3 dyn, float emissive) {\n" \
	/* a light source (lamp, lava) takes little of the passing light: it's already bright */ \
	/* the area light up a little, the lamps themselves (white light panels) down a little */ \
	"  s *= mix(fx_area, 0.9, clamp(emissive * 2.0, 0.0, 1.0));\n" \
	"  vec3 x = s + dyn * (1.0 - 0.7 * clamp(emissive, 0.0, 1.0));\n" \
	/* near full light, ease into the cap instead of clipping: lit walls keep their detail */ \
	"  float knee = 0.9 * min(1.0, fx_cap), room = fx_cap - knee;\n" \
	"  vec3 over = max(x - vec3(knee), vec3(0.0));\n" \
	"  return min(x, vec3(knee)) + room * (vec3(1.0) - exp(-over / room));\n" \
	"}\n" \
	"vec3 fx_combine(vec3 s, vec3 dyn) {\n" \
	"  return s + dyn;\n" \
	"}\n" \
	"float fx_cavity(vec3 nd, vec3 n) {\n" \
	"  return 1.0 - 0.45 * (1.0 - clamp(dot(nd, n), 0.0, 1.0));\n" \
	"}\n" \
	"vec3 fx_glow(vec3 texel, float emissive) {\n" \
	"  float b = max(texel.r, max(texel.g, texel.b));\n" \
	"  return vec3(1.0 + fx_emis * fx_lamp * emissive * smoothstep(0.55, 0.95, b));\n" /* only their brightest parts */ \
	"}\n" \
	/* shot: x 1 for a shot (0: a lamp), y core strength, z how far the core goes toward white */ \
	"vec3 fx_glow_shot(vec3 texel, float emissive, vec3 tint, vec4 corecol, vec3 shot) {\n" \
	"  float b = max(texel.r, max(texel.g, texel.b));\n" \
	"  if (shot.x < 0.5) return fx_glow(texel, emissive);\n" /* lamps */ \
	"  float e = fx_emis * emissive;\n" \
	/* the shell (the bolt's colour): a deep glow in the tint */ \
	"  vec3 shell = (vec3(1.0) + (e * 0.5 * smoothstep(0.35, 0.9, b)) * tint) * mix(vec3(1.0), tint, 0.5 * e);\n" \
	/* the core: a laser's polygons of its core colour; else the part paler than, or a different */ \
	/* colour from, the shell (blob shots, textured bolts) */ \
	"  float core;\n" \
	"  if (corecol.w > 0.5) core = 1.0 - smoothstep(0.08, 0.16, distance(texel, corecol.rgb));\n" \
	"  else {\n" \
	"    float sat = b > 0.0 ? (b - min(texel.r, min(texel.g, texel.b))) / b : 0.0;\n" \
	"    float hue = b > 0.0 ? distance(texel / b, tint) : 0.0;\n" \
	"    core = max(1.0 - smoothstep(0.15, 0.5, sat), smoothstep(0.3, 0.6, hue)) * smoothstep(0.45, 0.85, b);\n" \
	"  }\n" \
	/* white-hot in its own colour, far above the shell */ \
	"  vec3 hot = vec3(1.0 + e * fx_core * shot.y);\n" \
	/* and paler, toward white-hot (like a real hot core), so it reads apart from the shell */ \
	"  hot *= min(mix(vec3(1.0), vec3(b) / max(texel, vec3(0.05)), shot.z * min(e, 1.0) * min(fx_core * shot.y, 1.0)), vec3(6.0));\n" \
	"  return mix(shell, max(shell, hot), core);\n" \
	"}\n" \
	"vec3 fx_glow_tinted(vec3 texel, float emissive, vec3 tint) { return fx_glow_shot(texel, emissive, tint, vec4(0.0), vec3(1.0, 1.0, 0.35)); }\n"

#endif
