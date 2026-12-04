/*
 * 3D cockpit (CM_MODEL_3D) for the OpenGL renderer.
 *
 * Ported from the Descent 2 Raytracer's 3D cockpit: the same glTF model
 * (assets/cockpit_prototype.gltf) and the same placement values
 * (cockpit_3d.cfg), drawn with plain OpenGL after the mine is rendered.
 *
 * The gauges are drawn onto the cockpit screens through a 1024x1024 HUD
 * texture laid out like the raytracer's (see render_gauges in gauges.c).
 */

#ifndef _COCKPIT3D_H
#define _COCKPIT3D_H

#include "maths.h"

// Loads the model on first call. Returns 1 if the 3D cockpit can be used.
int cockpit3d_available(void);

// Re-reads cockpit_3d.cfg (writes it with defaults if missing). Called each
// time the 3D cockpit mode is (re)initialised, so edits apply on the next F3.
void cockpit3d_reload_config(void);

// Draws the cockpit for the current view. Call between g3_start_frame() and
// g3_end_frame(), after the mine has been rendered.
void cockpit3d_draw(void);
// Cloaked with the see-through cockpit: draws the main view over the whole screen (the
// mine shows through the lower cockpit too), framed exactly as the normal view. 1 when it
// drew the view, 0 when the normal render_frame should.
int cockpit3d_render_cloaked_view(void);

// The GL context's textures/buffers are going away (resolution change etc.).
void cockpit3d_free_gl(void);

// Height of the 3D world view in the 3D cockpit mode. Like the raytracer, the
// view's centre (and the reticle) sits gl_vertical_offset above the screen
// centre, so the world is drawn in the top part of the screen and the cockpit
// model covers the rest.
int cockpit3d_view_height(int screen_height);

// Zoom for the world view: horizontal FOV from the Graphics menu slider
// (GameCfg.FOV), sized for the 3D cockpit's world canvas. The cockpit model
// itself uses gl_cockpit_fov and is unaffected. Call after g3_start_frame().
fix cockpit3d_world_zoom(void);

// Redirect 2D drawing into the cockpit HUD texture (1024x1024, cleared to
// black). Returns 0 if unavailable. The caller sets the canvas/last_width/
// last_height to 1024x1024 while drawing, like the raytracer does.
int cockpit3d_hud_begin(void);
// Same, without clearing: the camera views (rear, missile, guided, coop) are
// drawn onto the monitors after the gauges, later in the same frame.
int cockpit3d_hud_begin_ex(int clear);
void cockpit3d_hud_end(void);
// Black quad in HUD texture pixels (used to cut the energy bars).
void cockpit3d_hud_quad(const float x[4], const float y[4]);
// Black rectangle in HUD texture pixels with the given opacity (0..1).
void cockpit3d_hud_fill(float x1, float y1, float x2, float y2, float alpha);

#endif
