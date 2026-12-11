/*
THE COMPUTER CODE CONTAINED HEREIN IS THE SOLE PROPERTY OF PARALLAX
SOFTWARE CORPORATION ("PARALLAX").  PARALLAX, IN DISTRIBUTING THE CODE TO
END-USERS, AND SUBJECT TO ALL OF THE TERMS AND CONDITIONS HEREIN, GRANTS A
ROYALTY-FREE, PERPETUAL LICENSE TO SUCH END-USERS FOR USE BY SUCH END-USERS
IN USING, DISPLAYING,  AND CREATING DERIVATIVE WORKS THEREOF, SO LONG AS
SUCH USE, DISPLAY OR CREATION IS FOR NON-COMMERCIAL, ROYALTY OR REVENUE
FREE PURPOSES.  IN NO EVENT SHALL THE END-USER USE THE COMPUTER CODE
CONTAINED HEREIN FOR REVENUE-BEARING PURPOSES.  THE END-USER UNDERSTANDS
AND AGREES TO THE TERMS HEREIN AND ACCEPTS THE SAME BY USE OF THIS FILE.
COPYRIGHT 1993-1999 PARALLAX SOFTWARE CORPORATION.  ALL RIGHTS RESERVED.
*/

/*
 *
 * Lighting functions.
 *
 */

#include <stdio.h>
#include <string.h>	// for memset()
#include <stdlib.h>

#include "fix.h"
#include "vecmat.h"
#include "gr.h"
#include "inferno.h"
#include "segment.h"
#include "dxxerror.h"
#include "render.h"
#include "game.h"
#include "vclip.h"
#include "lighting.h"
#include "3d.h"
#include "interp.h"
#include "laser.h"
#include "timer.h"
#include "player.h"
#include "playsave.h"
#include "config.h"
#include "weapon.h"
#include "powerup.h"
#include "fvi.h"
#include "robot.h"
#include "multi.h"
#include "palette.h"
#include "bm.h"
#include "rle.h"
#include "wall.h"
#ifdef OGL
#include "ogl_fx.h"
extern int ogl_fx_vr_eye;                     // arch/ogl/ogl_fx.c: 1/2 = drawing a VR eye
#include "args.h"
#include "physfsx.h"
#include "strutil.h"
#include "console.h"
#endif

int	Do_dynamic_light=1;
int use_fcd_lighting = 0;
g3s_lrgb Dynamic_light[MAX_VERTICES];

// The headlight fades in and out instead of switching (per player, by game time, so
// several views a frame - VR eyes - don't speed it up).
#define HEADLIGHT_FADE_IN	0.15f	// seconds
#define HEADLIGHT_FADE_OUT	0.25f
static float Headlight_fade[MAX_PLAYERS];
static fix64 Headlight_fade_time[MAX_PLAYERS];
static fix Headlight_glow[MAX_PLAYERS];	// the ship's own light, seen while the headlight fades

static float headlight_fade_update(int pnum)
{
	float target = (Players[pnum].flags & PLAYER_FLAGS_HEADLIGHT_ON) ? 1.0f : 0.0f;
	fix64 dt = GameTime64 - Headlight_fade_time[pnum];
	Headlight_fade_time[pnum] = GameTime64;
	if (dt < 0 || dt > F1_0)
		Headlight_fade[pnum] = target;	// first time, new level, long pause: no fade
	else if (Headlight_fade[pnum] < target)
	{
		Headlight_fade[pnum] += f2fl((fix)dt) / HEADLIGHT_FADE_IN;
		if (Headlight_fade[pnum] > target)
			Headlight_fade[pnum] = target;
	}
	else if (Headlight_fade[pnum] > target)
	{
		Headlight_fade[pnum] -= f2fl((fix)dt) / HEADLIGHT_FADE_OUT;
		if (Headlight_fade[pnum] < target)
			Headlight_fade[pnum] = target;
	}
	return Headlight_fade[pnum];
}

// the player object's headlight is (partly) on, as last computed
static int obj_headlight(int objnum)
{
	return objnum != -1 && Objects[objnum].type == OBJ_PLAYER && Objects[objnum].id < MAX_PLAYERS && Headlight_fade[Objects[objnum].id] > 0;
}

// push a light colour toward its hue at the same brightness (a texture's average colour is
// washed out by white and grey pixels)
static void light_color_vivid(float col[3], float k)
{
	float l = (col[0] + col[1] + col[2]) / 3.0f, sum = 0, gain;
	int i;
	for (i = 0; i < 3; i++)
	{
		col[i] = l + (col[i] - l) * k;
		if (col[i] < 0)
			col[i] = 0;
		sum += col[i];
	}
	gain = sum > 0 ? 3.0f * l / sum : 1.0f;
	for (i = 0; i < 3; i++)
		col[i] *= gain;
}

// ---------------------------------------------------------
// weapon_fx.cfg: the look of each weapon's shots, adjustable while the balance is found.
// One line per weapon:  name  r g b | auto  light  radius  glow  core  white
//   r g b   the colour of its light and glow, 0-255 ("auto" = from the weapon's own colours)
//   light   how brightly it lights walls and the cockpit, percent of -shotlight
//   radius  how far its light reaches, game units (0 = the game's own reach)
//   glow    how strongly the bolt itself glows (bloom), percent
//   core    how hot its centre burns, percent of -lasercore
//   white   how far the core is pushed toward white, percent (0 = its own colour)
// The values below are the defaults. The game no longer writes the file; one placed in the
// game folder by hand is still read (and again whenever it changes), so it can be edited
// while the game runs. "default" covers every weapon not listed (robots'
// shots too), "explosions" the blasts.

#define WEAPON_FX_CFG "weapon_fx.cfg"
#define WFX_EXPLOSIONS MAX_WEAPON_TYPES   // the slot after the weapons
#define WFX_DEFAULT    (MAX_WEAPON_TYPES + 1)

static weapon_fx Weapon_fx[MAX_WEAPON_TYPES + 2];
static int Weapon_fx_loaded;
static PHYSFS_sint64 Weapon_fx_mtime = -2;
static fix64 Weapon_fx_checked;

static const struct { const char *name; int id; int r, g, b; float light, radius, glow, core, white; } Weapon_fx_defaults[] = {
	// RETHINK's stock values (2026-12-03): homing light blue, explosions dark orange
	// name                   id                         colour        light rad  glow  core white
	{ "flare",               FLARE_ID,                     -1,   0,   0,   100,  20,    50,   25,  10 },
	{ "laser1",              LASER_ID_L1,                  -1,   0,   0,    40,  60,    20,  120,  35 },
	{ "laser2",              LASER_ID_L2,                  -1,   0,   0,    40,  35,    20,  100,  20 },
	{ "laser3",              LASER_ID_L3,                  -1,   0,   0,    40,  35,    20,  100,  20 },
	{ "laser4",              LASER_ID_L4,                  -1,   0,   0,    40,  20,    20,  100,  35 },
	{ "vulcan",              VULCAN_ID,                   255, 179,  67,   125,  80,    30,   50,  10 },
	{ "spreadfire",          SPREADFIRE_ID,                42,  39, 255,    60,  35,    40,   60,  20 },
	{ "plasma",              PLASMA_ID,                    -1,   0,   0,    40,  35,    15,   20,  20 },
	{ "fusion",              FUSION_ID,                    -1,   0,   0,    40,  40,     2,    5,   5 },
	{ "concussion",          CONCUSSION_ID,                -1,   0,   0,    60,  40,    10,  100,  35 },
	{ "homing",              HOMING_ID,                   120, 200, 255,    60,  35,    20,   40,  35 },
	{ "smart",               SMART_ID,                    130, 255,  12,    40,  40,    10,  100,  35 },
	{ "smartblob",           PLAYER_SMART_HOMING_ID,       -1,   0,   0,    50,  35,    10,   20,  20 },
	{ "mega",                MEGA_ID,                      -1,   0,   0,    20,  50,    15,  100,  35 },
	{ "proximity",           PROXIMITY_ID,                255,  71,  76,     0,  25,    10,   30,  35 },
	{ "laser5",              LASER_ID_L5,                  -1,   0,   0,   100,  35,    80,  100,  35 },
	{ "laser6",              LASER_ID_L6,                  21,  21,  21,    60,  60,    40,   20,  15 },
	{ "gauss",               GAUSS_ID,                    255, 179,   6,   125,  80,   100,   80,  20 },
	{ "helix",               HELIX_ID,                     -1,   0,   0,   100,  25,    30,   60,  35 },
	{ "phoenix",             PHOENIX_ID,                   -1,   0,   0,    40,  30,    30,   50,  35 },
	{ "omega",               OMEGA_ID,                     -1,   0,   0,    40,  40,    20,   20,  10 },
	{ "mercury",             MERCURY_ID,                   -1,   0,   0,    40,  10,    20,   50,  35 },
	{ "flash",               FLASH_ID,                     -1,   0,   0,    50,  40,    10,   20,  10 },
	{ "guided",              GUIDEDMISS_ID,                -1,   0,   0,    40,  40,    10,  100,  30 },
	{ "smartmine",           SUPERPROX_ID,                 -1,   0,   0,    30,  45,    25,  100,  35 },
	{ "earthshaker",         EARTHSHAKER_ID,               -1,   0,   0,   100,  50,    30,  100,  35 },
	{ "earthshaker_bomblet", EARTHSHAKER_MEGA_ID,          -1,   0,   0,   100,  45,    30,  100,  35 },
	{ "explosions",          WFX_EXPLOSIONS,              127,  43,  10,    60,  70,   100,  100,  35 },
	{ "default",             WFX_DEFAULT,                  -1,   0,   0,    50,  50,    20,   30,  35 },
};
#define N_WEAPON_FX_DEFAULTS ((int)(sizeof(Weapon_fx_defaults) / sizeof(Weapon_fx_defaults[0])))

static void weapon_fx_set_defaults(void)
{
	int i;
	memset(Weapon_fx, 0, sizeof(Weapon_fx));
	for (i = 0; i < MAX_WEAPON_TYPES + 2; i++)
		Weapon_fx[i].set = 0;
	for (i = 0; i < N_WEAPON_FX_DEFAULTS; i++)
	{
		weapon_fx *w = &Weapon_fx[Weapon_fx_defaults[i].id];
		w->set = 1;
		w->has_color = Weapon_fx_defaults[i].r >= 0;
		w->color[0] = w->color[1] = w->color[2] = 1.0f;
		if (w->has_color)
		{
			w->color[0] = Weapon_fx_defaults[i].r / 255.0f;
			w->color[1] = Weapon_fx_defaults[i].g / 255.0f;
			w->color[2] = Weapon_fx_defaults[i].b / 255.0f;
		}
		w->light = Weapon_fx_defaults[i].light / 100.0f;
		w->radius = Weapon_fx_defaults[i].radius;
		w->glow = Weapon_fx_defaults[i].glow / 100.0f;
		w->core = Weapon_fx_defaults[i].core / 100.0f;
		w->white = Weapon_fx_defaults[i].white / 100.0f;
	}
}

static int weapon_fx_slot(const char *name)
{
	int i;
	char *end;
	long id;
	for (i = 0; i < N_WEAPON_FX_DEFAULTS; i++)
		if (!d_stricmp(name, Weapon_fx_defaults[i].name))
			return Weapon_fx_defaults[i].id;
	id = strtol(name, &end, 10); // a weapon number works too
	if (*name && !*end && id >= 0 && id < MAX_WEAPON_TYPES)
		return (int)id;
	return -1;
}

static void weapon_fx_load(void)
{
	PHYSFS_file *f;
	PHYSFS_sint64 len;
	char *text, *line, *next;
	int lineno = 0;

	weapon_fx_set_defaults();
	f = PHYSFSX_openReadBuffered(WEAPON_FX_CFG);
	if (!f)
		return; // no file: the built-in values above (the game no longer writes one)
	len = PHYSFS_fileLength(f);
	text = len > 0 ? (char *)malloc((size_t)len + 1) : NULL;
	if (!text || PHYSFS_read(f, text, 1, (PHYSFS_uint32)len) != len)
	{
		free(text);
		PHYSFS_close(f);
		return;
	}
	PHYSFS_close(f);
	text[len] = 0;
	for (line = text; line && *line; line = next)
	{
		char name[64], c1[16];
		float v[8];
		int slot, n, pos = 0;
		weapon_fx *w;
		lineno++;
		next = strpbrk(line, "\r\n");
		if (next)
		{
			*next++ = 0;
			while (*next == '\r' || *next == '\n')
				next++;
		}
		while (*line == ' ' || *line == '\t')
			line++;
		if (!*line || *line == '#')
			continue;
		if (sscanf(line, "%63s %15s%n", name, c1, &pos) != 2)
			continue;
		if ((slot = weapon_fx_slot(name)) < 0)
		{
			con_printf(CON_NORMAL, "%s line %d: unknown weapon \"%s\"\n", WEAPON_FX_CFG, lineno, name);
			continue;
		}
		w = &Weapon_fx[slot];
		if (!d_stricmp(c1, "auto"))
		{
			n = sscanf(line + pos, "%f %f %f %f %f", &v[3], &v[4], &v[5], &v[6], &v[7]);
			w->has_color = 0;
		}
		else
		{
			v[0] = (float)atof(c1);
			n = sscanf(line + pos, "%f %f %f %f %f %f %f", &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) - 2;
			if (n < 0)
			{
				con_printf(CON_NORMAL, "%s line %d: expected r g b\n", WEAPON_FX_CFG, lineno);
				continue;
			}
			w->has_color = 1;
			w->color[0] = v[0] / 255.0f; w->color[1] = v[1] / 255.0f; w->color[2] = v[2] / 255.0f;
		}
		w->set = 1;
		if (n >= 1) w->light = v[3] / 100.0f;
		if (n >= 2) w->radius = v[4];
		if (n >= 3) w->glow = v[5] / 100.0f;
		if (n >= 4) w->core = v[6] / 100.0f;
		if (n >= 5) w->white = v[7] / 100.0f;
	}
	free(text);
	Weapon_fx_loaded = 1;
}

static PHYSFS_sint64 weapon_fx_mtime(void)
{
	PHYSFS_Stat st;
	return PHYSFS_stat(WEAPON_FX_CFG, &st) ? st.modtime : -1;
}

// read weapon_fx.cfg again when it changed (checked about once a second)
void weapon_fx_poll(void)
{
	fix64 now = timer_query();
	PHYSFS_sint64 mt;
	if (Weapon_fx_mtime != -2 && now - Weapon_fx_checked < F1_0 && now >= Weapon_fx_checked)
		return;
	Weapon_fx_checked = now;
	mt = weapon_fx_mtime();
	if (mt == Weapon_fx_mtime && Weapon_fx_mtime != -2)
		return;
	weapon_fx_load();
	if (Weapon_fx_mtime != -2)
		con_printf(CON_NORMAL, "%s reloaded\n", WEAPON_FX_CFG);
	Weapon_fx_mtime = weapon_fx_mtime();
}

// the look of a shot (or an explosion): its weapon's line, else "default"; NULL for anything else
const weapon_fx *weapon_fx_get(const object *obj)
{
	if (Weapon_fx_mtime == -2)
		weapon_fx_poll();
	if (obj->type == OBJ_FIREBALL)
		return &Weapon_fx[WFX_EXPLOSIONS];
	if (obj->type != OBJ_WEAPON)
		return NULL;
	if (obj->id < MAX_WEAPON_TYPES && Weapon_fx[obj->id].set)
		return &Weapon_fx[obj->id];
	return &Weapon_fx[WFX_DEFAULT];
}
int Object_light_skip_dynamic;

#define	HEADLIGHT_CONE_DOT	(F1_0*9/10)
#define	HEADLIGHT_SCALE		(F1_0*10)

// ----------------------------------------------------------------------------------------------
void apply_light(g3s_lrgb obj_light_emission, int obj_seg, vms_vector *obj_pos, int n_render_vertices, int *render_vertices, int *vert_segnum_list, int objnum)
{
	int	vv;

#ifdef OGL
	// the same light for the per-pixel lighting (ogl_fx): same falloff and range as below
	if (((obj_light_emission.r+obj_light_emission.g+obj_light_emission.b)/3) > 0)
	{
		fix obji = abs(((obj_light_emission.r+obj_light_emission.g+obj_light_emission.b)/3)*64);
		float pos[3], col[3], dir[3] = { 0, 0, 1 };
		int type = OGL_FX_LIGHT_POINT;

		pos[0] = f2fl(obj_pos->x); pos[1] = f2fl(obj_pos->y); pos[2] = f2fl(obj_pos->z);
		col[0] = f2fl(obj_light_emission.r); col[1] = f2fl(obj_light_emission.g); col[2] = f2fl(obj_light_emission.b);
		if (obj_headlight(objnum))
		{
			float f = Headlight_fade[Objects[objnum].id];
			type = OGL_FX_LIGHT_HEADLIGHT;
			dir[0] = f2fl(Objects[objnum].orient.fvec.x);
			dir[1] = f2fl(Objects[objnum].orient.fvec.y);
			dir[2] = f2fl(Objects[objnum].orient.fvec.z);
			obji = HEADLIGHT_SCALE*64; // the beam's full reach while it fades (only its brightness fades)
			if (f < 1.0f && Headlight_glow[Objects[objnum].id] > 0)
			{
				// the ship's own glow fades the other way
				float g = f2fl(Headlight_glow[Objects[objnum].id]) * (1.0f - f), gc[3];
				gc[0] = gc[1] = gc[2] = g;
				ogl_fx_add_light(Headlight_glow[Objects[objnum].id]*64 <= F1_0*8 ? OGL_FX_LIGHT_DIM : OGL_FX_LIGHT_POINT,
					pos, gc, f2fl(Headlight_glow[Objects[objnum].id]*64), NULL);
			}
		}
		else if (obji <= F1_0*8 || (objnum != -1 && Objects[objnum].type == OBJ_MARKER))
			type = OGL_FX_LIGHT_DIM;
		if (objnum != -1 && (Objects[objnum].type == OBJ_WEAPON || Objects[objnum].type == OBJ_FIREBALL))
		{
			// a shot's colour comes from its texture's average, which is washed out by its
			// white-hot core: push it back toward the colour of the bolt (same brightness)
			float lum, avg, k = 1.0f;
			const weapon_fx *wfx = weapon_fx_get(&Objects[objnum]);
			const int full_colour = enhanced_lighting_effects_on(); // off: the grey light with its faint tint stays as it is
			if (full_colour && wfx && wfx->has_color)
			{
				// its colour from weapon_fx.cfg, at the same strength
				float sum = col[0] + col[1] + col[2], csum = wfx->color[0] + wfx->color[1] + wfx->color[2];
				if (csum > 0.0f)
				{
					col[0] = wfx->color[0] * sum / csum;
					col[1] = wfx->color[1] * sum / csum;
					col[2] = wfx->color[2] * sum / csum;
				}
			}
			else if (full_colour)
				light_color_vivid(col, 1.4f);
			// about as bright to the eye as the white light it replaces: blue and red read darker
			// than white at the same strength (up to 1.5 times)
			avg = (col[0] + col[1] + col[2]) / 3.0f;
			lum = 0.2126f * col[0] + 0.7152f * col[1] + 0.0722f * col[2];
			if (lum > 0.0f && avg > lum)
				k = avg / lum < 1.5f ? avg / lum : 1.5f;
			if (Objects[objnum].type == OBJ_WEAPON && Objects[objnum].id != FLARE_ID)
			{
				// weak shots (spreadfire blobs...) at least a modest light on the walls, then
				// -shotlight <percent>; flares as they were
				if (avg > 0.0f && avg < 1.0f)
					k *= 1.0f / avg;
				k *= GameArg.GfxShotLight / 100.0f;
			}
			if (wfx)
				k *= wfx->light;
			col[0] *= k; col[1] *= k; col[2] *= k;
		}
		{
			// shots and explosions light the walls around them, not the whole corridor (-shotradius)
			// (per weapon from weapon_fx.cfg; -shotradius scales them, 35 = as written)
			float radius = 0;
			const weapon_fx *wfx = objnum != -1 ? weapon_fx_get(&Objects[objnum]) : NULL;
			if (wfx)
				radius = wfx->radius * GameArg.GfxShotRadius / 35.0f;
			ogl_fx_add_light_radius(type, pos, col, f2fl(obji), dir, radius);
		}
	}
#endif

	if (((obj_light_emission.r+obj_light_emission.g+obj_light_emission.b)/3) > 0)
	{
		fix obji_64 = ((obj_light_emission.r+obj_light_emission.g+obj_light_emission.b)/3)*64;
		sbyte is_marker = 0;
		
		if (objnum != -1)
			if (Objects[objnum].type == OBJ_MARKER)
				is_marker = 1;

		// for pretty dim sources, only process vertices in object's own segment.
		//	12/04/95, MK, markers only cast light in own segment.
		if ((abs(obji_64) <= F1_0*8) || is_marker) {
			int *vp = Segments[obj_seg].verts;

			for (vv=0; vv<MAX_VERTICES_PER_SEGMENT; vv++) {
				int			vertnum;
				vms_vector	*vertpos;
				fix			dist;

				vertnum = vp[vv];
				vertpos = &Vertices[vertnum];
				dist = vm_vec_dist_quick(obj_pos, vertpos);
				dist = fixmul(dist/4, dist/4);
				if (dist < abs(obji_64)) {
					if (dist < MIN_LIGHT_DIST)
						dist = MIN_LIGHT_DIST;

					Dynamic_light[vertnum].r += fixdiv(obj_light_emission.r, dist);
					Dynamic_light[vertnum].g += fixdiv(obj_light_emission.g, dist);
					Dynamic_light[vertnum].b += fixdiv(obj_light_emission.b, dist);
				}
			}
		} else {
			int	headlight_shift = 0;
			fix	max_headlight_dist = F1_0*200;

			if (objnum != -1)
				if (Objects[objnum].type == OBJ_PLAYER)
					if (obj_headlight(objnum)) { // on, or fading
						headlight_shift = 3;
						if (Objects[objnum].id != Player_num) {
							vms_vector	tvec;
							fvi_query	fq;
							fvi_info		hit_data;
							int			fate;

							vm_vec_scale_add(&tvec, &Objects[objnum].pos, &Objects[objnum].orient.fvec, F1_0*200);

							fq.startseg				= Objects[objnum].segnum;
							fq.p0						= &Objects[objnum].pos;
							fq.p1						= &tvec;
							fq.rad					= 0;
							fq.thisobjnum			= objnum;
							fq.ignore_obj_list	= NULL;
							fq.flags					= FQ_TRANSWALL;

							fate = find_vector_intersection(&fq, &hit_data);
							if (fate != HIT_NONE)
								max_headlight_dist = vm_vec_mag_quick(vm_vec_sub(&tvec, &hit_data.hit_pnt, &Objects[objnum].pos)) + F1_0*4;
						}
					}

			for (vv=0; vv<n_render_vertices; vv++) {
				int			vertnum, vsegnum;
				vms_vector	*vertpos;
				fix			dist;
				int			apply_light = 0;

				vertnum = render_vertices[vv];
				vsegnum = vert_segnum_list[vv];
				vertpos = &Vertices[vertnum];

				if (use_fcd_lighting && abs(obji_64) > F1_0*32)
				{
					dist = find_connected_distance(obj_pos, obj_seg, vertpos, vsegnum, n_render_vertices, WID_RENDPAST_FLAG+WID_FLY_FLAG);
					if (dist >= 0)
						apply_light = 1;
				}
				else
				{
					dist = vm_vec_dist_quick(obj_pos, vertpos);
					apply_light = 1;
				}

				if (apply_light && ((dist >> headlight_shift) < abs(obji_64))) {

					if (dist < MIN_LIGHT_DIST)
						dist = MIN_LIGHT_DIST;

					if (headlight_shift && objnum != -1)
					{
						fix dot;
						vms_vector vec_to_point;

						vm_vec_sub(&vec_to_point, vertpos, obj_pos);
						vm_vec_normalize_quick(&vec_to_point); // MK, Optimization note: You compute distance about 15 lines up, this is partially redundant
						dot = vm_vec_dot(&vec_to_point, &Objects[objnum].orient.fvec);
						if (dot < F1_0/2)
						{
							// Do the normal thing, but darken around headlight.
							Dynamic_light[vertnum].r += fixdiv(obj_light_emission.r, fixmul(HEADLIGHT_SCALE, dist));
							Dynamic_light[vertnum].g += fixdiv(obj_light_emission.g, fixmul(HEADLIGHT_SCALE, dist));
							Dynamic_light[vertnum].b += fixdiv(obj_light_emission.b, fixmul(HEADLIGHT_SCALE, dist));
						}
						else
						{
							if (Game_mode & GM_MULTI)
							{
								if (dist < max_headlight_dist)
								{
									Dynamic_light[vertnum].r += fixmul(fixmul(dot, dot), obj_light_emission.r)/8;
									Dynamic_light[vertnum].g += fixmul(fixmul(dot, dot), obj_light_emission.g)/8;
									Dynamic_light[vertnum].b += fixmul(fixmul(dot, dot), obj_light_emission.b)/8;
								}
							}
							else
							{
								Dynamic_light[vertnum].r += fixmul(fixmul(dot, dot), obj_light_emission.r)/8;
								Dynamic_light[vertnum].g += fixmul(fixmul(dot, dot), obj_light_emission.g)/8;
								Dynamic_light[vertnum].b += fixmul(fixmul(dot, dot), obj_light_emission.b)/8;
							}
						}
					}
					else
					{
						Dynamic_light[vertnum].r += fixdiv(obj_light_emission.r, dist);
						Dynamic_light[vertnum].g += fixdiv(obj_light_emission.g, dist);
						Dynamic_light[vertnum].b += fixdiv(obj_light_emission.b, dist);
					}
				}
			}
		}
	}
}

#define FLASH_LEN_FIXED_SECONDS (F1_0/3)
#define FLASH_SCALE             (3*F1_0/FLASH_LEN_FIXED_SECONDS)

// ----------------------------------------------------------------------------------------------
void cast_muzzle_flash_light(int n_render_vertices, int *render_vertices, int *vert_segnum_list)
{
	fix64 current_time;
	int i;
	short time_since_flash;

	current_time = timer_query();

	for (i=0; i<MUZZLE_QUEUE_MAX; i++)
	{
		if (Muzzle_data[i].create_time)
		{
			time_since_flash = current_time - Muzzle_data[i].create_time;
			if (time_since_flash < FLASH_LEN_FIXED_SECONDS)
			{
				g3s_lrgb ml;
				ml.r = ml.g = ml.b = ((FLASH_LEN_FIXED_SECONDS - time_since_flash) * FLASH_SCALE);
				apply_light(ml, Muzzle_data[i].segnum, &Muzzle_data[i].pos, n_render_vertices, render_vertices, vert_segnum_list, -1);
			}
			else
			{
				Muzzle_data[i].create_time = 0; // turn off this muzzle flash
			}
		}
	}
}

// Translation table to make flares flicker at different rates
fix Obj_light_xlate[16] = { 0x1234, 0x3321, 0x2468, 0x1735,
			    0x0123, 0x19af, 0x3f03, 0x232a,
			    0x2123, 0x39af, 0x0f03, 0x132a,
			    0x3123, 0x29af, 0x1f03, 0x032a };
#define MAX_HEADLIGHTS	8
object *Headlights[MAX_HEADLIGHTS];
int Num_headlights;

// ---------------------------------------------------------
// the colour of the light an object casts: from its model's or bitmaps' colours
static void object_light_rgb(object *obj, g3s_lrgb *c)
{
	int i, t_idx_s = -1, t_idx_e = -1;

	c->r = c->g = c->b = 255;

	switch (obj->render_type)
	{
		case RT_NONE:
			break; // no object - no light
		case RT_POLYOBJ:
		{
			polymodel *po = &Polygon_models[obj->rtype.pobj_info.model_num];
			if (po->n_textures <= 0)
			{
				// the colour of its outer shell (a laser bolt's colour); else all of its flat
				// polygons, the coloured ones first (the old way took whichever polygon happened
				// to face the camera last, often a laser's white core)
				int rgb[3], shell15, core15;
				if (g3_poly_get_shell_core(po->model_data, &shell15, &core15))
				{
					c->r = ((shell15 >> 10) & 31) * 255 / 31;
					c->g = ((shell15 >> 5) & 31) * 255 / 31;
					c->b = (shell15 & 31) * 255 / 31;
				}
				else if (g3_poly_get_vivid_rgb(po->model_data, rgb))
				{
					c->r = rgb[0];
					c->g = rgb[1];
					c->b = rgb[2];
				}
				else
				{
					int color = g3_poly_get_color(po->model_data);
					if (color)
					{
						c->r = gr_current_pal[color*3];
						c->g = gr_current_pal[color*3+1];
						c->b = gr_current_pal[color*3+2];
					}
				}
			}
			else
			{
				t_idx_s = ObjBitmaps[ObjBitmapPtrs[po->first_texture]].index;
				t_idx_e = t_idx_s + po->n_textures - 1;
			}
			break;
		}
		case RT_LASER:
		{
			t_idx_s = t_idx_e = Weapon_info[obj->id].bitmap.index;
			break;
		}
		case RT_POWERUP:
		{
			t_idx_s = Vclip[obj->rtype.vclip_info.vclip_num].frames[0].index;
			t_idx_e = Vclip[obj->rtype.vclip_info.vclip_num].frames[Vclip[obj->rtype.vclip_info.vclip_num].num_frames-1].index;
			break;
		}
		case RT_WEAPON_VCLIP:
		{
			t_idx_s = Vclip[Weapon_info[obj->id].weapon_vclip].frames[0].index;
			t_idx_e = Vclip[Weapon_info[obj->id].weapon_vclip].frames[Vclip[Weapon_info[obj->id].weapon_vclip].num_frames-1].index;
			break;
		}
		default:
		{
			t_idx_s = Vclip[obj->id].frames[0].index;
			t_idx_e = Vclip[obj->id].frames[Vclip[obj->id].num_frames-1].index;
			break;
		}
	}

	if (t_idx_s != -1 && t_idx_e != -1)
	{
		c->r = c->g = c->b = 0;
		for (i = t_idx_s; i <= t_idx_e; i++)
		{
			grs_bitmap *bm = &GameBitmaps[i];
			bitmap_index bi;
			bi.index = i;
			PIGGY_PAGE_IN(bi);
			c->r += bm->avg_color_rgb[0];
			c->g += bm->avg_color_rgb[1];
			c->b += bm->avg_color_rgb[2];
		}
	}

	// obviously this object did not give us any usable color. so let's do our own but with blackjack and hookers!
	if (c->r <= 0 && c->g <= 0 && c->b <= 0)
		c->r = c->g = c->b = 255;
}

// the colour a shot's or explosion's glow takes (ogl_fx): the colour of its light, strongest
// channel 1. A white-hot core then glows in the colour of the bolt.
void object_glow_tint(object *obj, float tint[3])
{
	g3s_lrgb c;
	float mx;
	const weapon_fx *wfx = weapon_fx_get(obj);
	if (wfx && wfx->has_color)
	{
		tint[0] = wfx->color[0]; tint[1] = wfx->color[1]; tint[2] = wfx->color[2];
	}
	else
	{
		object_light_rgb(obj, &c);
		tint[0] = (float)c.r; tint[1] = (float)c.g; tint[2] = (float)c.b;
		light_color_vivid(tint, 1.7f);
	}
	mx = tint[0] > tint[1] ? (tint[0] > tint[2] ? tint[0] : tint[2]) : (tint[1] > tint[2] ? tint[1] : tint[2]);
	if (mx <= 0)
	{
		tint[0] = tint[1] = tint[2] = 1.0f;
		return;
	}
	tint[0] /= mx; tint[1] /= mx; tint[2] /= mx;
}

// a flat-shaded shot's core colour, as it is drawn (ogl_fx makes it outshine the shell):
// core[3] = 1 when found, else 0
void object_glow_core(object *obj, float core[4])
{
	core[0] = core[1] = core[2] = core[3] = 0;
	if (obj->render_type == RT_POLYOBJ)
	{
		polymodel *po = &Polygon_models[obj->rtype.pobj_info.model_num];
		int shell15, core15;
		if (po->n_textures <= 0 && g3_poly_get_shell_core(po->model_data, &shell15, &core15) == 2)
		{
			int c = gr_find_closest_color_15bpp(core15);
			core[0] = gr_palette[c*3] / 63.0f; // as drawn (ogl_pal)
			core[1] = gr_palette[c*3+1] / 63.0f;
			core[2] = gr_palette[c*3+2] / 63.0f;
			core[3] = 1;
		}
	}
}

// set up a shot's or explosion's glow for ogl_fx (its colour, core strength and whiteness, from
// weapon_fx.cfg); returns the glow strength to draw it with: base times the weapon's glow
float object_glow_fx(object *obj, float base)
{
	const weapon_fx *wfx = weapon_fx_get(obj);
	object_glow_tint(obj, ogl_fx_face_tint);
	ogl_fx_face_shot[0] = 1.0f;
	ogl_fx_face_shot[1] = wfx ? wfx->core : 1.0f;
	ogl_fx_face_shot[2] = wfx ? wfx->white : 0.35f;
	// VR eyes: energy weapons' shots glow (and so bloom) more, -vrglow (missiles and other
	// matter weapons as on the desktop)
	if (ogl_fx_vr_eye && obj->type == OBJ_WEAPON && !Weapon_info[obj->id].matter)
		return base * (wfx ? wfx->glow : 1.0f) * GameArg.GfxVRGlow / 100.0f;
	return base * (wfx ? wfx->glow : 1.0f);
}

void object_glow_reset(void)
{
	ogl_fx_face_tint[0] = ogl_fx_face_tint[1] = ogl_fx_face_tint[2] = 1.0f;
	ogl_fx_face_core[3] = 0;
	ogl_fx_face_shot[0] = ogl_fx_face_shot[1] = ogl_fx_face_shot[2] = 0;
}

// Enhanced Lighting Effects in a netgame: the host's switch (the netgame flag that was
// "Allow Colored Dynamic Lighting") also turns HDR off for everyone (ogl_fx.c)
int ogl_fx_enhanced_allowed(void)
{
	return !(Game_mode & GM_MULTI) || Netgame.AllowColoredLighting;
}

int enhanced_lighting_effects_on(void)
{
#ifdef OGL
	return PlayerCfg.DynLightColor && GameCfg.Hdr && !GameArg.GfxNoHdr && ogl_fx_enhanced_allowed();
#else
	return 0;
#endif
}

// Spawn-in flare (Enhanced Lighting Effects): where a ship appears, a bright blue-white light
// flares up and fades in a little over a second, lighting the walls round it (per pixel, so
// with their bumps and shine) and blooming in HDR. Only drawn, nothing sent over the network:
// every player's game makes its own when it shows a ship appearing.
#define SPAWN_PULSES        8
#define SPAWN_PULSE_RISE    0.08f   // seconds to full brightness
#define SPAWN_PULSE_LENGTH  1.2f    // seconds in all
#define SPAWN_PULSE_RADIUS  60.0f   // game units (a wall segment is 20)
static struct { float pos[3]; fix64 start; int on; } Spawn_pulse[SPAWN_PULSES];
static int Spawn_pulse_next;

void spawn_light_pulse(const vms_vector *pos)
{
	if (!enhanced_lighting_effects_on())
		return;
	Spawn_pulse[Spawn_pulse_next].pos[0] = f2fl(pos->x);
	Spawn_pulse[Spawn_pulse_next].pos[1] = f2fl(pos->y);
	Spawn_pulse[Spawn_pulse_next].pos[2] = f2fl(pos->z);
	Spawn_pulse[Spawn_pulse_next].start = GameTime64;
	Spawn_pulse[Spawn_pulse_next].on = 1;
	Spawn_pulse_next = (Spawn_pulse_next + 1) % SPAWN_PULSES;
}

#ifdef OGL
static void spawn_light_pulses_add(void)
{
	static const float dir[3] = { 0, 0, 1 };
	int i;
	for (i = 0; i < SPAWN_PULSES; i++)
	{
		float age, k, col[3];
		if (!Spawn_pulse[i].on)
			continue;
		age = f2fl(GameTime64 - Spawn_pulse[i].start);
		if (age < 0.0f || age >= SPAWN_PULSE_LENGTH || !enhanced_lighting_effects_on())
		{
			Spawn_pulse[i].on = 0; // done, or the clock went back (new level, loaded game)
			continue;
		}
		if (age < SPAWN_PULSE_RISE)
			k = age / SPAWN_PULSE_RISE;
		else
		{
			k = 1.0f - (age - SPAWN_PULSE_RISE) / (SPAWN_PULSE_LENGTH - SPAWN_PULSE_RISE);
			k *= k;
		}
		col[0] = 2.2f * k; col[1] = 3.4f * k; col[2] = 6.0f * k;
		ogl_fx_add_light_radius(OGL_FX_LIGHT_POINT, Spawn_pulse[i].pos, col, 3.8f * 64.0f, dir, SPAWN_PULSE_RADIUS);
	}
}
#endif

// ---------------------------------------------------------
// Enhanced Lighting Effects off (or not allowed by the host): the light of shots and explosions stays
// grey at the game's own strength, with only a faint tint of the weapon's colour (25%), so the light
// is still there and still reads as the right weapon, without the full colours.
#define GREY_TINT_PERCENT 25
static int grey_tint(const object *obj, int rgb[3])
{
	static const struct { int id; int r, g, b; } tints[] = {
		{ LASER_ID_L1, 150, 200, 255 }, { LASER_ID_L2, 150, 200, 255 }, { LASER_ID_L3, 150, 200, 255 },
		{ LASER_ID_L4, 150, 200, 255 }, { LASER_ID_L5, 150, 200, 255 }, { LASER_ID_L6, 150, 200, 255 }, // lasers: light blue
		{ VULCAN_ID, 255, 190, 90 }, { GAUSS_ID, 255, 190, 90 },                                           // vulcan, gauss: orange-yellow
		{ SPREADFIRE_ID, 150, 170, 255 }, { HOMING_ID, 150, 170, 255 },                                    // spreadfire, homers: bluish
		{ SMART_ID, 140, 255, 140 }, { PLAYER_SMART_HOMING_ID, 140, 255, 140 },                            // smart missile and its children: green
		{ FLARE_ID, 255, 240, 100 },                                                                       // flare: yellow
	};
	int i;
	if (obj->type == OBJ_FIREBALL)
	{
		rgb[0] = 255; rgb[1] = 200; rgb[2] = 120;                                                          // explosions: faint orange-yellow
		return 1;
	}
	if (obj->type != OBJ_WEAPON)
		return 0;
	for (i = 0; i < (int)(sizeof(tints) / sizeof(tints[0])); i++)
		if (tints[i].id == obj->id)
		{
			rgb[0] = tints[i].r; rgb[1] = tints[i].g; rgb[2] = tints[i].b;
			return 1;
		}
	return 0;
}

static g3s_lrgb grey_tinted(const object *obj, g3s_lrgb grey)
{
	int t[3];
	float c[3], sum, base;
	int i;
	if (!grey_tint(obj, t) || grey.r <= 0)
		return grey;
	for (i = 0; i < 3; i++)
		c[i] = (100 - GREY_TINT_PERCENT) / 100.0f + GREY_TINT_PERCENT / 100.0f * (t[i] / 255.0f);
	sum = c[0] + c[1] + c[2];
	base = (float)grey.r * 3.0f / sum;   // the same total light as the grey
	grey.r = (fix)(base * c[0]);
	grey.g = (fix)(base * c[1]);
	grey.b = (fix)(base * c[2]);
	return grey;
}

g3s_lrgb compute_light_emission(int objnum)
{
	object *obj = &Objects[objnum];
	int compute_color = 0;
	float cscale = 255.0;
	fix hoardlight,s,light_intensity = 0;
	g3s_lrgb lemission, obj_color = { 255, 255, 255 };
        
	switch (obj->type)
	{
		case OBJ_PLAYER:
		{
			float hf = obj->id < MAX_PLAYERS ? headlight_fade_update(obj->id) : 0;
			if ((Game_mode & GM_HOARD) && Players[obj->id].secondary_ammo[PROXIMITY_INDEX]) // If hoard game and player, add extra light based on how many orbs you have Pulse as well.
			{
				hoardlight=i2f(Players[obj->id].secondary_ammo[PROXIMITY_INDEX])/2; //i2f(12));
				hoardlight++;
				fix_sincos (((fix)(GameTime64/2)) & 0xFFFF,&s,NULL); // probably a bad way to do it
				s+=F1_0; 
				s>>=1;
				hoardlight=fixmul (s,hoardlight);
				light_intensity = (hoardlight);
			}
			else
			{
				vms_vector sthrust = obj->mtype.phys_info.thrust;
				fix k = fixmuldiv(obj->mtype.phys_info.mass,obj->mtype.phys_info.drag,(f1_0-obj->mtype.phys_info.drag));
				// smooth thrust value like set_thrust_from_velocity()
				vm_vec_copy_scale(&sthrust,&obj->mtype.phys_info.velocity,k);
				light_intensity = max(vm_vec_mag_quick(&sthrust)/4, F1_0*2) + F1_0/2;
			}
			if (obj->id < MAX_PLAYERS)
				Headlight_glow[obj->id] = light_intensity;
			if (hf > 0) // the headlight, on or fading (the ship's own glow fades the other way: apply_light)
			{
				if (Num_headlights < MAX_HEADLIGHTS)
					Headlights[Num_headlights++] = obj;
				light_intensity = fixmul(HEADLIGHT_SCALE, fl2f(hf));
				if (light_intensity <= 0)
					light_intensity = 1;
			}
			break;
		}
		case OBJ_FIREBALL:
			if (obj->id != 0xff)
			{
				if (obj->lifeleft < F1_0*4)
					light_intensity = fixmul(fixdiv(obj->lifeleft, Vclip[obj->id].play_time), Vclip[obj->id].light_value);
				else
					light_intensity = Vclip[obj->id].light_value;
			}
			else
				 light_intensity = 0;
			break;
		case OBJ_ROBOT:
			light_intensity = F1_0*Robot_info[obj->id].lightcast;
			break;
		case OBJ_WEAPON:
		{
			fix tval = Weapon_info[obj->id].light;
			if (Game_mode & GM_MULTI)
				if (obj->id == OMEGA_ID)
					if (d_rand() > 8192)
						light_intensity = 0; // 3/4 of time, omega blobs will cast 0 light!

			if (obj->id == FLARE_ID )
				light_intensity = 2*(min(tval, obj->lifeleft) + ((((fix)GameTime64) ^ Obj_light_xlate[objnum&0x0f]) & 0x3fff));
			else
				light_intensity = tval;
			break;
		}
		case OBJ_MARKER:
		{
			fix lightval = obj->lifeleft;

			lightval &= 0xffff;
			lightval = 8 * abs(F1_0/2 - lightval);

			if (obj->lifeleft < F1_0*1000)
				obj->lifeleft += F1_0; // Make sure this object doesn't go out.

			light_intensity = lightval;
			break;
		}
		case OBJ_POWERUP:
			light_intensity = Powerup_info[obj->id].light;
			break;
		case OBJ_DEBRIS:
			light_intensity = F1_0/4;
			break;
		case OBJ_LIGHT:
			light_intensity = obj->ctype.light_info.intensity;
			break;
		default:
			light_intensity = 0;
			break;
	}

	lemission.r = lemission.g = lemission.b = light_intensity;

	if (!PlayerCfg.DynLightColor) // colored lights not desired so use intensity only OR no intensity (== no light == no color) at all
		return grey_tinted(obj, lemission);

	if(Game_mode & GM_MULTI && ! Netgame.AllowColoredLighting)
		return grey_tinted(obj, lemission);

	switch (obj->type) // find out if given object should cast colored light and compute if so
	{
		case OBJ_FIREBALL:
		case OBJ_WEAPON:
		case OBJ_FLARE:
		case OBJ_MARKER:
			compute_color = 1;
			break;
		case OBJ_POWERUP:
		{
			switch (obj->id)
			{
				case POW_EXTRA_LIFE:
				case POW_ENERGY:
				case POW_SHIELD_BOOST:
				case POW_KEY_BLUE:
				case POW_KEY_RED:
				case POW_KEY_GOLD:
				case POW_CLOAK:
				case POW_INVULNERABILITY:
				case POW_HOARD_ORB:
					compute_color = 1;
					break;
				default:
					break;
			}
			break;
		}
	}

	if (compute_color)
	{
		if (light_intensity < F1_0) // for every effect we want color, increase light_intensity so the effect becomes barely visible
			light_intensity = F1_0;

		object_light_rgb(obj, &obj_color);

		// scale color to light intensity
		cscale = ((float)(light_intensity*3)/(obj_color.r+obj_color.g+obj_color.b));
		lemission.r = obj_color.r * cscale;
		lemission.g = obj_color.g * cscale;
		lemission.b = obj_color.b * cscale;
	}

	return lemission;
}

// ----------------------------------------------------------------------------------------------
void set_dynamic_light(void)
{
	int	vv;
	int	objnum;
	int	n_render_vertices;
	int	render_vertices[MAX_VERTICES];
	int	vert_segnum_list[MAX_VERTICES];
	sbyte   render_vertex_flags[MAX_VERTICES];
	int	render_seg,segnum, v;
	//static fix light_time;

	Num_headlights = 0;
	weapon_fx_poll();

#ifdef OGL
	ogl_fx_lights_begin();
#endif
	if (!Do_dynamic_light)
	{
#ifdef OGL
		ogl_fx_lights_end();
#endif
		return;
	}

	#if 0 // causes flickering with headlight on, CPU can handle it now
	light_time += FrameTime;
	if (light_time < (F1_0/60)) // it's enough to stress the CPU 60 times per second
		return;
	light_time = light_time - (F1_0/60);
	#endif

	memset(render_vertex_flags, 0, Highest_vertex_index+1);

	//	Create list of vertices that need to be looked at for setting of ambient light.
	n_render_vertices = 0;
	for (render_seg=0; render_seg<N_render_segs; render_seg++) {
		segnum = Render_list[render_seg];
		if (segnum != -1) {
			int	*vp = Segments[segnum].verts;
			for (v=0; v<MAX_VERTICES_PER_SEGMENT; v++) {
				int	vnum = vp[v];
				if (vnum<0 || vnum>Highest_vertex_index) {
					Int3();		//invalid vertex number
					continue;	//ignore it, and go on to next one
				}
				if (!render_vertex_flags[vnum]) {
					render_vertex_flags[vnum] = 1;
					render_vertices[n_render_vertices] = vnum;
					vert_segnum_list[n_render_vertices] = segnum;
					n_render_vertices++;
				}
			}
		}
	}

	for (vv=0; vv<n_render_vertices; vv++) {
		int	vertnum;

		vertnum = render_vertices[vv];
		Assert(vertnum >= 0 && vertnum <= Highest_vertex_index);
		Dynamic_light[vertnum].r = Dynamic_light[vertnum].g = Dynamic_light[vertnum].b = 0;
	}

	cast_muzzle_flash_light(n_render_vertices, render_vertices, vert_segnum_list);

	for (objnum=0; objnum<=Highest_object_index; objnum++)
	{
		object		*obj = &Objects[objnum];
		vms_vector	*objpos = &obj->pos;
		g3s_lrgb	obj_light_emission;

		obj_light_emission = compute_light_emission(objnum);

		if (((obj_light_emission.r+obj_light_emission.g+obj_light_emission.b)/3) > 0)
			apply_light(obj_light_emission, obj->segnum, objpos, n_render_vertices, render_vertices, vert_segnum_list, objnum);
	}
#ifdef OGL
	spawn_light_pulses_add();
	ogl_fx_lights_end();
#endif
}

// ---------------------------------------------------------

void toggle_headlight_active()
{
	if (Players[Player_num].flags & PLAYER_FLAGS_HEADLIGHT) {
		Players[Player_num].flags ^= PLAYER_FLAGS_HEADLIGHT_ON;
#ifdef NETWORK
		if (Game_mode & GM_MULTI)
			multi_send_flags(Player_num);
#endif
	}
}

#define HEADLIGHT_BOOST_SCALE 8		//how much to scale light when have headlight boost

fix	Beam_brightness = (F1_0/2);	//global saying how bright the light beam is

#define MAX_DIST_LOG	6							//log(MAX_DIST-expressed-as-integer)
#define MAX_DIST		(f1_0<<MAX_DIST_LOG)	//no light beyond this dist

fix compute_headlight_light_on_object(object *objp)
{
	int	i;
	fix	light;

	//	Let's just illuminate players and robots for speed reasons, ok?
	if ((objp->type != OBJ_ROBOT) && (objp->type	!= OBJ_PLAYER))
		return 0;

	light = 0;

	for (i=0; i<Num_headlights; i++) {
		fix			dot, dist;
		vms_vector	vec_to_obj;
		object		*light_objp;

		light_objp = Headlights[i];

		vm_vec_sub(&vec_to_obj, &objp->pos, &light_objp->pos);
		dist = vm_vec_normalize_quick(&vec_to_obj);
		if (dist > 0) {
			dot = vm_vec_dot(&light_objp->orient.fvec, &vec_to_obj);

			fix l;
			if (dot < F1_0/2)
				l = fixdiv(HEADLIGHT_SCALE, fixmul(HEADLIGHT_SCALE, dist));	//	Do the normal thing, but darken around headlight.
			else
				l = fixmul(fixmul(dot, dot), HEADLIGHT_SCALE)/8;
			if (light_objp->type == OBJ_PLAYER && light_objp->id < MAX_PLAYERS)
				l = fixmul(l, fl2f(Headlight_fade[light_objp->id])); // fading in or out
			light += l;
		}
	}

	return light;
}

//compute the average dynamic light in a segment.  Takes the segment number
g3s_lrgb compute_seg_dynamic_light(int segnum)
{
	g3s_lrgb sum, seg_lrgb;
	segment *seg;
	int *verts;

	seg = &Segments[segnum];

	verts = seg->verts;
	sum.r = sum.g = sum.b = 0;

	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts++].b;
	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts++].b;
	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts++].b;
	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts++].b;
	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts++].b;
	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts++].b;
	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts++].b;
	sum.r += Dynamic_light[*verts].r;
	sum.g += Dynamic_light[*verts].g;
	sum.b += Dynamic_light[*verts].b;
	
	seg_lrgb.r = sum.r >> 3;
	seg_lrgb.g = sum.g >> 3;
	seg_lrgb.b = sum.b >> 3;

	return seg_lrgb;
}

g3s_lrgb object_light[MAX_OBJECTS];
int object_sig[MAX_OBJECTS];
object *old_viewer;
int reset_lighting_hack;
#define LIGHT_RATE i2f(4) //how fast the light ramps up

void start_lighting_frame(object *viewer)
{
	reset_lighting_hack = (viewer != old_viewer);
	old_viewer = viewer;
}

//compute the lighting for an object.  Takes a pointer to the object,
//and possibly a rotated 3d point.  If the point isn't specified, the
//object's center point is rotated.
g3s_lrgb compute_object_light(object *obj,vms_vector *rotated_pnt)
{
	g3s_lrgb light, seg_dl;
	fix mlight;
	g3s_point objpnt;
	int objnum = obj-Objects;

	if (!rotated_pnt)
	{
		g3_rotate_point(&objpnt,&obj->pos);
		rotated_pnt = &objpnt.p3_vec;
	}

	//First, get static (mono) light for this segment
	light.r = light.g = light.b = Segment2s[obj->segnum].static_light;

	//Now, maybe return different value to smooth transitions
	if (!reset_lighting_hack && object_sig[objnum] == obj->signature)
	{
		fix frame_delta;
		g3s_lrgb delta_light;

		delta_light.r = light.r - object_light[objnum].r;
		delta_light.g = light.g - object_light[objnum].g;
		delta_light.b = light.b - object_light[objnum].b;

		frame_delta = fixmul(LIGHT_RATE,FrameTime);

		if (abs(((delta_light.r+delta_light.g+delta_light.b)/3)) <= frame_delta)
		{
			object_light[objnum] = light;		//we've hit the goal
		}
		else
		{
			if (((delta_light.r+delta_light.g+delta_light.b)/3) < 0)
			{
				light.r = object_light[objnum].r -= frame_delta;
				light.g = object_light[objnum].g -= frame_delta;
				light.b = object_light[objnum].b -= frame_delta;
			}
			else
			{
				light.r = object_light[objnum].r += frame_delta;
				light.g = object_light[objnum].g += frame_delta;
				light.b = object_light[objnum].b += frame_delta;
			}
		}

	}
	else //new object, initialize 
	{
		object_sig[objnum] = obj->signature;
		object_light[objnum].r = light.r;
		object_light[objnum].g = light.g;
		object_light[objnum].b = light.b;
	}

	//Next, add in (NOTE: WHITE) headlight on this object
	mlight = compute_headlight_light_on_object(obj);
	light.r += mlight;
	light.g += mlight;
	light.b += mlight;
 
	//Finally, add in dynamic light for this segment
	if (!Object_light_skip_dynamic) // unless the shader adds it per pixel (ogl_fx)
	{
		seg_dl = compute_seg_dynamic_light(obj->segnum);
		light.r += seg_dl.r;
		light.g += seg_dl.g;
		light.b += seg_dl.b;
	}

	return light;
}
