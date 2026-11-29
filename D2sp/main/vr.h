/*
 * OpenVR (SteamVR) support, ported from the D2 raytracer's OpenVR prototype
 * to the OpenGL renderer. Start the game with -OpenVR to enable it.
 *
 * vrsys_* is the headset layer (vr_openvr.cpp, or stubs in vr.c when the
 * build has no OpenVR SDK). vr_* is the game side (vr.c).
 */

#ifndef _VR_H
#define _VR_H

#ifdef __cplusplus
extern "C" {
#endif

// ---- headset layer -------------------------------------------------------
int   vrsys_init(void);                  // 1 = SteamVR running and headset ready
void  vrsys_shutdown(void);
int   vrsys_active(void);
int   vrsys_paced(void);                 // SteamVR's WaitGetPoses is pacing frames
int   vrsys_begin_frame(void);           // poll events + WaitGetPoses; 1 = render the eyes this frame
void  vrsys_eye_pose(int eye, float m[3][4]); // eye relative to the recentred seat, left-handed (x right, y up, z forward), metres
void  vrsys_eye_tangents(int eye, float t[4]); // OpenVR raw projection: left, right, top, bottom
int   vrsys_bind_eye(int eye, int *w, int *h); // bind and clear that eye's render target
void  vrsys_unbind_eye(void);
void  vrsys_submit(void);                // hand both eyes to SteamVR
void  vrsys_free_gl(void);               // GL context going away
void  vrsys_recenter(void);
float vrsys_units_per_metre(void);
void  vrsys_set_logger(void (*fn)(const char *));
float vrsys_reticle_scale(void);
int   vrsys_frame_started(void);         // WaitGetPoses done, eyes not yet submitted
void  vrsys_ui_begin(int w, int h);      // bind + clear the menu/HUD panel target (after a swap)
void  vrsys_present(int w, int h, int eye_valid); // panel to SteamVR, desktop mirror into the window
void  vrsys_set_flash(float r, float g, float b); // screen flash added over both eyes at the next present (0 = none)
void  vrsys_set_menu_over_level(int on);  // a menu is open over a level: dim the world, solid menu panel

// ---- OpenGL renderer hook (defined in arch/ogl/ogl.c) ---------------------
// While set, ogl_start_frame() uses this off-centre frustum (left, right,
// bottom, top at a near plane of 1) instead of the fixed 90 degree one.
extern int   ogl_vr_frustum_active;
extern float ogl_vr_frustum[4];

// ---- game side -------------------------------------------------------------
extern int VR_eye_pass;                  // 0 = normal render, 1 = left eye, 2 = right eye
extern int VR_eyes_rendered;             // both eyes drew the world this frame (the desktop pass skips it)
extern float VR_eye_tangents[4];         // current eye's frustum: left, right, bottom, top (y up, at distance 1)
extern int VR_guided_view;               // this eye pass flies with the guided missile (no cockpit)
int  vr_guided_view_active(void);        // VR is flying a guided missile in the headset this frame
int  vr_palfx(int on, float r, float g, float b); // 1 = the flash goes to the headset (VR running)

void vr_startup(void);
void vr_shutdown(void);
int  vr_compositor_paced(void);          // skip the game's own frame limiter
void vr_render_eyes(void);               // render and submit both eyes for this frame
void vr_present(void);                   // just before the buffer swap
void vr_ui_begin(void);                  // just after the buffer swap
struct d_event;
void vr_handle_event(struct d_event *event);   // every input event (Recenter VR control)

#ifndef __cplusplus
#include "vecmat.h"
// Turn the ship view (base orientation and position) into the current eye's.
void vr_apply_eye(const vms_matrix *base, const vms_vector *pos, vms_matrix *orient_out, vms_vector *pos_out);
#endif

#ifdef __cplusplus
}
#endif

#endif
