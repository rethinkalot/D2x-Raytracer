/*
 * 3D cockpit (OpenGL): the raytracer's cockpit model (assets/cockpit_prototype.gltf) drawn around the
 * player, with every gauge drawn into one 1024x1024 HUD texture shown on its screens.
 * The HUD layout is the raytracer's (gauges.c pos_* table), so the same model works in both games.
 * Placement and look come from cockpit_3d.cfg (same file as the raytracer and DMAX's build).
 */

#ifndef COCKPIT3D_H
#define COCKPIT3D_H

#include "piggy.h"

#define COCKPIT3D_HUD_SIZE 1024

int   cockpit3d_available(void);        // model loaded (loads it on first use); 0 = use the 2D cockpits
void  cockpit3d_reload_config(void);    // re-read cockpit_3d.cfg (on F3 into the 3D cockpit)
float cockpit3d_view_shift(void);       // desktop: share of the screen the 3D view is moved up (gl_vertical_offset)
int   cockpit3d_fov(void);              // desktop: horizontal FOV while in the 3D cockpit, 0 = the game's FOV
int   cockpit3d_flat_available(void);   // assets/cockpit_flat.png present (a flat picture of the cockpit)
int   cockpit3d_flat(void);             // 1 = show the flat picture instead of the model, screens still live
void  cockpit3d_set_flat(int on);

// HUD texture. Between begin and end, 2D drawing lands in the texture in 1024x1024 pixel coordinates.
// Calls can nest (a cockpit monitor's 3D view rebinds it after render_frame).
int   cockpit3d_begin_hud(int clear);
void  cockpit3d_end_hud(void);
// A gauge picture on the HUD: the stock game bitmap or assets/cockpit_hud/<name>.png,
// never the 2D HUD's replacement art. Honours the canvas fade level (gr_settransblend).
void  cockpit3d_hud_bitmap(bitmap_index bi, float x1, float y1, float x2, float y2);
void  cockpit3d_hud_bitmap_tint(bitmap_index bi, float x1, float y1, float x2, float y2, float r, float g, float b, float a);
void  cockpit3d_hud_poly(const float *xy, int n, float r, float g, float b, float a); // filled polygon, HUD pixels

// Draws the cockpit model. Call inside render_frame (3D projection active), main view only.
void  cockpit3d_draw(int rear);

void  cockpit3d_gl_reset(void);         // GL context (re)created: drop GL objects, they are rebuilt on use

#endif
