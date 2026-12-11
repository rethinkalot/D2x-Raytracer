/*
 * ogl_particles: Enhanced Explosions (Graphics Options > Enhanced Explosions).
 *
 *  - Sparks: white-hot streaks thrown out of every explosion and shot impact, cooling to orange
 *    and red as they slow down.
 *  - Debris: glowing embers from the bigger blasts, slower and longer lived than the sparks.
 *  - Smoke: soft dark puffs that billow out of a blast and drift and fade over a few seconds.
 *  - Heat shimmer: the air around a fresh blast ripples for a moment (with HDR on: it is done
 *    when the view is put on the screen, ogl_fx).
 *
 * Purely visual. Off where a netgame turns Enhanced Lighting Effects off.
 */

#ifndef _OGL_PARTICLES_H_
#define _OGL_PARTICLES_H_

#ifdef __cplusplus
extern "C" {
#endif

#define OGL_PT_IMPACT 1   /* a hit, not a blast: a small spray of sparks, whatever its size */
#define OGL_PT_QUIET  2   /* a light or monitor shot out: a few sparks only (no smoke, no shimmer) */
/* an explosion (fireball.c): world position, its size in world units, OGL_PT_ flags */
void ogl_particles_explosion(const float pos[3], float size, int flags);
/* a ship's afterburner (fireball.c drop_afterburner_blobs): a wisp of exhaust smoke left behind
   at pos (an engine), size the blob's size in world units */
void ogl_particles_trail(const float pos[3], float size);
/* a missile in flight (once a frame): a thin smoke trail behind it */
void ogl_particles_missile(int objnum, int signature, const float pos[3], float size);
/* render_face: a lava face in view (id: segment * 6 + side; its corners in world units). Lava
   floors give off thin smoke over their surface, lava falls from their bottom edge (the pool) */
void ogl_particles_lava_face(int id, int nv, const float *xyz);
/* set by the game around an explosion that is a light or monitor shot out (collide.c) */
extern int ogl_particles_quiet;
/* once per frame, before the views draw: game time in seconds (stops while paused) */
void ogl_particles_update(double now);
/* in the 3D view, after the world and its objects */
void ogl_particles_draw(void);
/* forget them all (a new level, the option turned off) */
void ogl_particles_clear(void);
/* Enhanced Explosions is on and allowed */
int ogl_particles_enabled(void);

#ifdef __cplusplus
}
#endif

#endif
