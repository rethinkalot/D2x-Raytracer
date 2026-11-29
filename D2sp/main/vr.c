/*
 * Game side of the OpenVR support (see vr.h, vr_openvr.cpp).
 *
 * Each frame, before the normal desktop render, both eyes are drawn into
 * their own framebuffers and handed to SteamVR. An eye uses the ship's view
 * (the same Viewer, rear view and all) with the head pose on top: the head
 * turns and moves the camera, it does not steer the ship or aim the guns,
 * exactly like the raytracer.
 *
 * Menus/HUD (stage 2): while VR is on, everything the game draws in 2D goes
 * into a transparent screen-sized target (vrsys_ui_begin, bound right after
 * each buffer swap) that is drawn into both eyes as a panel in front of the
 * seat just before they are submitted (vrsys_present). In a
 * level the desktop pass skips the world, so the panel only carries the HUD;
 * outside a level the eyes are submitted black so the menus float in the
 * dark. The reticle is drawn into each eye at the guns' aim point instead.
 *
 * Projection: the 3D library's culling sees a symmetric frustum wide enough
 * to contain the eye's (via a Matrix_scale override), and OpenGL draws the
 * eye's real, off-centre frustum (ogl_vr_frustum).
 */

#include <math.h>
#include <string.h>

#include "vr.h"
#include "args.h"
#include "console.h"
#include "key.h"
#include "gr.h"
#include "3d.h"
#include "object.h"
#include "render.h"
#include "game.h"
#include "gauges.h"
#include "endlevel.h"
#include "player.h"
#include "playsave.h"
#include "kconfig.h"
#include "laser.h"
#include "window.h"

#ifdef OGL
#include "internal.h"   // last_width, last_height
#endif

int VR_eye_pass = 0;
int VR_eyes_rendered = 0;
float VR_eye_tangents[4] = { -1.0f, 1.0f, -1.0f, 1.0f };

// Matrix_scale override in 3d/matrix.c.
extern int g3_scale_override;
extern vms_vector g3_scale_override_vec;

static void vr_log(const char *message)
{
	con_printf(CON_NORMAL, "VR: %s\n", message);
}

void vr_startup(void)
{
	if (!GameArg.SysOpenVR)
		return;
	vrsys_set_logger(vr_log);
	if (vrsys_init())
		vr_ui_begin();
}

void vr_shutdown(void)
{
	vrsys_shutdown();
}

int vr_compositor_paced(void)
{
	return vrsys_paced();
}

static void vr_combine(vms_vector *out, const vms_matrix *base, float x, float y, float z)
{
	out->x = fl2f(f2fl(base->rvec.x) * x + f2fl(base->uvec.x) * y + f2fl(base->fvec.x) * z);
	out->y = fl2f(f2fl(base->rvec.y) * x + f2fl(base->uvec.y) * y + f2fl(base->fvec.y) * z);
	out->z = fl2f(f2fl(base->rvec.z) * x + f2fl(base->uvec.z) * y + f2fl(base->fvec.z) * z);
}

void vr_apply_eye(const vms_matrix *base, const vms_vector *pos, vms_matrix *orient_out, vms_vector *pos_out)
{
	float m[3][4];
	float scale = vrsys_units_per_metre();
	vms_vector offset;
	int eye = VR_eye_pass - 1;

	vrsys_eye_pose(eye, m);
	// The pose's columns are the eye's right/up/forward in seat space, and
	// the seat is the ship: map them through the ship's own axes.
	vr_combine(&orient_out->rvec, base, m[0][0], m[1][0], m[2][0]);
	vr_combine(&orient_out->uvec, base, m[0][1], m[1][1], m[2][1]);
	vr_combine(&orient_out->fvec, base, m[0][2], m[1][2], m[2][2]);
	vr_combine(&offset, base, m[0][3] * scale, m[1][3] * scale, m[2][3] * scale);
	vm_vec_add(pos_out, pos, &offset);
}

#ifdef OGL
// The reticle, drawn into the current eye at the guns' aim point (a fixed
// sight on the central barrel line, 1000 units out, as in the raytracer), so
// it sits in the world instead of on the panel. It keeps the angular size it
// would have across the panel times D2_VR_RETICLE_SCALE.
static void vr_draw_reticle(int eye_w, int eye_h, const float t[4], short screen_w, short screen_h, grs_canvas *screen_canvas, int guided)
{
	vms_vector gun, target, eye_pos, corner, d;
	vms_matrix eye_orient;
	float l = t[0], r = t[1], up = -t[2], down = -t[3];
	float W, H, dist, tangent_w;
	float a[3][3];	/* eye-space x/y/z of: u axis, v axis, corner */
	GLfloat m[16], saved_proj[16], saved_model[16];
	GLint saved_mode;
	grs_canvas reticle_canvas;
	int i;

	if (!Player_ship || !Viewer)
		return;
	if (guided)	// guided missile: straight ahead of the missile
		vm_vec_zero(&gun);
	else
	{
		gun = Player_ship->gun_points[0];
		vm_vec_add2(&gun, &Player_ship->gun_points[1]);
		vm_vec_scale(&gun, F1_0 / 2);
	}
	gun.z += i2f(1000);
	target = Viewer->pos;
	vm_vec_scale_add2(&target, &Viewer->orient.rvec, gun.x);
	vm_vec_scale_add2(&target, &Viewer->orient.uvec, gun.y);
	vm_vec_scale_add2(&target, &Viewer->orient.fvec, gun.z);

	/* The reticle is a flat card at the aim point, square to the SHIP (its
	 * right and up axes), so turning or tilting the head moves the eyes
	 * around it instead of carrying it along. */
	dist = f2fl(gun.z);
	tangent_w = 2.0f * tanf(2.0f * 3.14159265f / 180.0f) * vrsys_reticle_scale() / 0.07f;
	W = tangent_w * dist;
	H = W * (float)screen_h / (float)screen_w;

	vr_apply_eye(&Viewer->orient, &Viewer->pos, &eye_orient, &eye_pos);
	corner = target;
	vm_vec_scale_add2(&corner, &Viewer->orient.rvec, fl2f(-W * 0.5f));
	vm_vec_scale_add2(&corner, &Viewer->orient.uvec, fl2f(-H * 0.5f));
	vm_vec_sub(&d, &corner, &eye_pos);
	a[0][0] = W * f2fl(vm_vec_dot(&Viewer->orient.rvec, &eye_orient.rvec));
	a[0][1] = W * f2fl(vm_vec_dot(&Viewer->orient.rvec, &eye_orient.uvec));
	a[0][2] = W * f2fl(vm_vec_dot(&Viewer->orient.rvec, &eye_orient.fvec));
	a[1][0] = H * f2fl(vm_vec_dot(&Viewer->orient.uvec, &eye_orient.rvec));
	a[1][1] = H * f2fl(vm_vec_dot(&Viewer->orient.uvec, &eye_orient.uvec));
	a[1][2] = H * f2fl(vm_vec_dot(&Viewer->orient.uvec, &eye_orient.fvec));
	a[2][0] = f2fl(vm_vec_dot(&d, &eye_orient.rvec));
	a[2][1] = f2fl(vm_vec_dot(&d, &eye_orient.uvec));
	a[2][2] = f2fl(vm_vec_dot(&d, &eye_orient.fvec));
	if (a[2][2] + 0.5f * (a[0][2] + a[1][2]) <= 1.0f)
		return;	/* aim point behind the eye */

	/* Projection taking the game's 2D screen (0..1 each way, y up) onto
	 * that card as seen from this eye: clip = (2x-(r+l)z)/(r-l),
	 * (2y-(up+down)z)/(up-down), 0, z with x,y,z the eye-space point. */
	memset(m, 0, sizeof(m));
	for (i = 0; i < 3; i++) {
		int col = (i == 2) ? 3 : i;	/* u, v, then the constant term */
		m[col * 4 + 0] = (2.0f * a[i][0] - (r + l) * a[i][2]) / (r - l);
		m[col * 4 + 1] = (2.0f * a[i][1] - (up + down) * a[i][2]) / (up - down);
		m[col * 4 + 3] = a[i][2];
	}

	grd_curscreen->sc_w = screen_w;
	grd_curscreen->sc_h = screen_h;
	grd_curscreen->sc_canvas.cv_bitmap.bm_w = screen_w;
	grd_curscreen->sc_canvas.cv_bitmap.bm_h = screen_h;
	reticle_canvas = *screen_canvas;
	reticle_canvas.cv_bitmap.bm_x = reticle_canvas.cv_bitmap.bm_y = 0;
	reticle_canvas.cv_bitmap.bm_w = screen_w;
	reticle_canvas.cv_bitmap.bm_h = screen_h;
	gr_set_current_canvas(&reticle_canvas);
	glViewport(0, 0, eye_w, eye_h);
	last_width = screen_w;
	last_height = screen_h;
	glGetIntegerv(GL_MATRIX_MODE, &saved_mode);
	glGetFloatv(GL_PROJECTION_MATRIX, saved_proj);
	glGetFloatv(GL_MODELVIEW_MATRIX, saved_model);
	glMatrixMode(GL_PROJECTION);
	glLoadMatrixf(m);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glDisable(GL_DEPTH_TEST);
	if (guided)
		show_reticle(RET_TYPE_CROSS_V1, 0);	// as in the flat guided missile view
	else
		show_reticle(PlayerCfg.ReticleType, 1);
	gr_settransblend(GR_FADE_OFF, GR_BLEND_NORMAL);
	glMatrixMode(GL_PROJECTION);
	glLoadMatrixf(saved_proj);
	glMatrixMode(GL_MODELVIEW);
	glLoadMatrixf(saved_model);
	glMatrixMode(saved_mode);
	last_width = last_height = -1;
}
#endif

// Ctrl+Alt+Home recenters the seated view, as in the raytracer. Checked
// every frame, in the menus as well as in a level.
static void vr_poll_recenter_keys(void)
{
	static int recenter_held = 0;
	int recenter_down = (keyd_pressed[KEY_LCTRL] || keyd_pressed[KEY_RCTRL]) &&
	                    (keyd_pressed[KEY_LALT] || keyd_pressed[KEY_RALT]) && keyd_pressed[KEY_HOME];
	if (recenter_down && !recenter_held)
		vrsys_recenter();
	recenter_held = recenter_down;
}

// The "Recenter VR" control (Controls > Customize VR Controls): any bound
// key, joystick button or mouse button, in the menus or in a level.
void vr_handle_event(struct d_event *event)
{
	if (vrsys_active() && kconfig_vr_recenter_event(event))
		vrsys_recenter();
}

int VR_guided_view = 0;

// The guided missile in flight, if any (the same test the game uses).
static object *vr_active_guided(void)
{
	object *g = Guided_missile[Player_num];
	if (g && g->type == OBJ_WEAPON && g->id == GUIDEDMISS_ID && g->signature == Guided_missile_sig[Player_num])
		return g;
	return NULL;
}

int vr_guided_view_active(void)
{
	return vrsys_active() && !Player_is_dead && !Endlevel_sequence && vr_active_guided() != NULL;
}

// Flashes (damage, flash missiles, the reactor, the brightness setting):
// in the headset they tint the whole view, not just the menu/HUD panel.
int vr_palfx(int on, float r, float g, float b)
{
	if (!vrsys_active())
		return 0;
	vrsys_set_flash(on ? r : 0.0f, on ? g : 0.0f, on ? b : 0.0f);
	return 1;
}

void vr_render_eyes(void)
{
#ifdef OGL
	int eye, w, h;
	object *guided = NULL, *viewer_save = NULL;
	grs_canvas eye_canvas, *saved_canvas, saved_screen_canvas;
	short saved_sc_w, saved_sc_h, saved_bm_w, saved_bm_h;
	int draw_reticle;

	VR_eyes_rendered = 0;
	if (!vrsys_active())
		return;

	vr_poll_recenter_keys();

	if (!vrsys_begin_frame())
		return;

	draw_reticle = !Player_is_dead && !Rear_view && Viewer == ConsoleObject &&
	               PlayerCfg.CurrentCockpitMode != CM_LETTERBOX && !Endlevel_sequence;

	// Guided missile: the headset flies with the missile, full view, instead
	// of a small window on the panel (whatever "Guided Missile in Big
	// Window" is set to). No cockpit around it, a cross sight on its nose.
	if (vr_guided_view_active() && Viewer == ConsoleObject)
	{
		guided = vr_active_guided();
		viewer_save = Viewer;
		Viewer = guided;
		draw_reticle = 1;
	}

	saved_canvas = grd_curcanv;
	saved_screen_canvas = grd_curscreen->sc_canvas;
	saved_sc_w = grd_curscreen->sc_w;
	saved_sc_h = grd_curscreen->sc_h;
	saved_bm_w = grd_curscreen->sc_canvas.cv_bitmap.bm_w;
	saved_bm_h = grd_curscreen->sc_canvas.cv_bitmap.bm_h;

	for (eye = 0; eye < 2; eye++)
	{
		float t[4], tx, ty;

		if (!vrsys_bind_eye(eye, &w, &h))
			break;

		// OpenVR raw tangents: left (-), right (+), top (-), bottom (+); y down.
		vrsys_eye_tangents(eye, t);
		tx = -t[0] > t[1] ? -t[0] : t[1];
		ty = -t[2] > t[3] ? -t[2] : t[3];
		if (!(tx > 0.1f)) tx = 1.0f;
		if (!(ty > 0.1f)) ty = 1.0f;

		// Culling: a symmetric frustum of half-tangents tx, ty.
		g3_scale_override = 1;
		g3_scale_override_vec.x = fl2f(1.0f / tx);
		g3_scale_override_vec.y = fl2f(1.0f / ty);
		g3_scale_override_vec.z = F1_0;
		// Drawing: the eye's real frustum in those scaled units (GL y is up).
		ogl_vr_frustum[0] = t[0] / tx;
		ogl_vr_frustum[1] = t[1] / tx;
		ogl_vr_frustum[2] = -t[3] / ty;
		ogl_vr_frustum[3] = -t[2] / ty;
		ogl_vr_frustum_active = 1;
		// The 3D cockpit model uses the eye's true frustum (cockpit3d.c).
		VR_eye_tangents[0] = t[0];
		VR_eye_tangents[1] = t[1];
		VR_eye_tangents[2] = -t[3];
		VR_eye_tangents[3] = -t[2];

		// The OpenGL code takes viewport heights from the screen canvas, so
		// the screen is the eye target for the length of this pass.
		grd_curscreen->sc_w = w;
		grd_curscreen->sc_h = h;
		grd_curscreen->sc_canvas.cv_bitmap.bm_w = w;
		grd_curscreen->sc_canvas.cv_bitmap.bm_h = h;
		eye_canvas = grd_curscreen->sc_canvas;
		eye_canvas.cv_bitmap.bm_x = 0;
		eye_canvas.cv_bitmap.bm_y = 0;
		eye_canvas.cv_bitmap.bm_w = w;
		eye_canvas.cv_bitmap.bm_h = h;
		gr_set_current_canvas(&eye_canvas);
		last_width = last_height = -1;

		VR_eye_pass = eye + 1;
		VR_guided_view = guided != NULL;
		render_frame(0, 0);
		if (draw_reticle)
			vr_draw_reticle(w, h, t, saved_sc_w, saved_sc_h, &saved_screen_canvas, guided != NULL);
		VR_guided_view = 0;
		VR_eye_pass = 0;

		ogl_vr_frustum_active = 0;
		g3_scale_override = 0;
		vrsys_unbind_eye();
	}

	if (guided)
	{
		wake_up_rendered_objects(guided, 0);	// robots the missile sees notice it, as in the flat view
		Viewer = viewer_save;
	}

	grd_curscreen->sc_w = saved_sc_w;
	grd_curscreen->sc_h = saved_sc_h;
	grd_curscreen->sc_canvas.cv_bitmap.bm_w = saved_bm_w;
	grd_curscreen->sc_canvas.cv_bitmap.bm_h = saved_bm_h;
	gr_set_current_canvas(saved_canvas);
	// The desktop pass skips the world in VR, so nothing else would put the
	// 2D (HUD) viewport back to the whole screen.
	last_width = last_height = -1;
	OGL_VIEWPORT(0, 0, grd_curscreen->sc_w, grd_curscreen->sc_h);

	// The eyes go to SteamVR at the buffer swap (vr_present), once this
	// frame's menus/HUD panel has been drawn into them.
	if (eye == 2)
		VR_eyes_rendered = 1;
#endif
}

void vr_present(void)
{
#ifdef OGL
	int eye, w, h;

	if (!vrsys_active())
		return;
	vr_poll_recenter_keys();
	// No level drawn this frame (menus, briefings, automap...): keep SteamVR
	// fed with black eyes so the menu panel floats in the dark.
	if (!VR_eyes_rendered && !vrsys_frame_started() && vrsys_begin_frame()) {
		for (eye = 0; eye < 2; eye++)
			if (vrsys_bind_eye(eye, &w, &h))	// cleared to black
				vrsys_unbind_eye();
	}
	// A menu over a level (pause, options...): dim the world behind it and
	// draw the menu solid, so its boxes are not see-through.
	vrsys_set_menu_over_level(VR_eyes_rendered && Game_wind && window_get_front() != Game_wind);
	// Desktop mirror, the menus/HUD panel into both eyes, then submit them.
	vrsys_present(grd_curscreen->sc_w, grd_curscreen->sc_h, VR_eyes_rendered);
	VR_eyes_rendered = 0;
#endif
}

void vr_ui_begin(void)
{
#ifdef OGL
	if (!vrsys_active())
		return;
	vrsys_ui_begin(grd_curscreen->sc_w, grd_curscreen->sc_h);
	// last_width/last_height are not just a cache: the 2D drawing divides
	// by them to place everything, so they must hold the real screen size
	// (left at -1, every menu and HUD item landed off-screen).
	last_width = last_height = -1;
	OGL_VIEWPORT(0, 0, grd_curscreen->sc_w, grd_curscreen->sc_h);
#endif
}

#ifndef DXX_OPENVR
// Builds without the OpenVR SDK: VR is never available.
int   vrsys_init(void) { vr_log("this build has no OpenVR support."); return 0; }
void  vrsys_shutdown(void) { }
int   vrsys_active(void) { return 0; }
int   vrsys_paced(void) { return 0; }
int   vrsys_begin_frame(void) { return 0; }
void  vrsys_eye_pose(int eye, float m[3][4]) { (void)eye; memset(m, 0, sizeof(float) * 12); m[0][0] = m[1][1] = m[2][2] = 1.0f; }
void  vrsys_eye_tangents(int eye, float t[4]) { (void)eye; t[0] = -1; t[1] = 1; t[2] = -1; t[3] = 1; }
int   vrsys_bind_eye(int eye, int *w, int *h) { (void)eye; (void)w; (void)h; return 0; }
void  vrsys_unbind_eye(void) { }
void  vrsys_submit(void) { }
void  vrsys_free_gl(void) { }
void  vrsys_recenter(void) { }
float vrsys_units_per_metre(void) { return 1.0f; }
void  vrsys_set_logger(void (*fn)(const char *)) { (void)fn; }
float vrsys_reticle_scale(void) { return 1.5f; }
int   vrsys_frame_started(void) { return 0; }
void  vrsys_ui_begin(int w, int h) { (void)w; (void)h; }
void  vrsys_present(int w, int h, int eye_valid) { (void)w; (void)h; (void)eye_valid; }
void  vrsys_set_flash(float r, float g, float b) { (void)r; (void)g; (void)b; }
void  vrsys_set_menu_over_level(int on) { (void)on; }
#endif
