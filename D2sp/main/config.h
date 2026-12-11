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
 * prototype definitions for descent.cfg reading/writing
 *
 */


#ifndef _CONFIG_H
#define _CONFIG_H

#include "player.h"
#include "mission.h"

typedef struct Cfg
{
	ubyte DigiVolume;
	ubyte MusicVolume;
	int ReverseStereo;
	int OrigTrackOrder;
	int MusicType;
	int CMLevelMusicPlayOrder;
	int CMLevelMusicTrack[2];
	char CMLevelMusicPath[PATH_MAX+1];
	char CMMiscMusic[5][PATH_MAX+1];
	int GammaLevel;
	char LastPlayer[CALLSIGN_LEN+1];
	char LastMission[MISSION_NAME_LEN+1];
	int ResolutionX;
	int ResolutionY;
	int AspectX;
	int AspectY;
	int WindowMode;
	int TexFilt;
	int MovieTexFilt;
	int BriefingRobots3D; // briefings draw robots as live 3D models instead of the low-resolution movies
	int MovieSubtitles;
	int VSync;
	int Multisample;
	int UseCustomModels;
	int UseCustomTextures;
	// Reduced palette flash effects, in the same spirit as UseCustomModels:
	// single player always honours it, multiplayer only when the netgame allows
	// it, and the menu item is a check that reads "on" in both cases.
	int ReducedFlash;
	int ReducedShieldFlash; // your own shield / invulnerability bubble only faint when you are hit (shieldgl.c)
	int Hdr;  // OpenGL effects: HDR (bloom, tone curve, soft sprites, cockpit reflections); -nohdr still forces it off
	int EnhancedExplosions; // OpenGL effects: sparks, embers, smoke and heat shimmer (ogl_particles)
	int FPSIndicator;
	int FOV; // horizontal field of view in degrees, 90-120 (90 = stock Descent at 16:9; same math as the raytracer)
	int Grabinput;
	int ClassicDepth;
	int BorderlessWindow;
	int GamePort; // Join Manually GAME PORT: the port games are searched on; 0 = use -udp_gameport or the default
	// Screen Resolution menu "use custom values": while on, the list shows only the ResFilterW:ResFilterH
	// shape (0 = every shape) plus up to 2 custom resolutions (SM() modes, 0 = empty)
	int ResCustom;
	int ResFilterW;
	int ResFilterH;
	u_int32_t ResExtra[2];
} __pack__ Cfg;

extern struct Cfg GameCfg;

//#ifdef USE_SDLMIXER
//#define EXT_MUSIC_ON (GameCfg.SndEnableRedbook || GameCfg.JukeboxOn)
//#else
//#define EXT_MUSIC_ON (GameCfg.SndEnableRedbook)		// JukeboxOn shouldn't do anything if it's not supported
//#endif

extern int ReadConfigFile(void);
extern int WriteConfigFile(void);

#endif
