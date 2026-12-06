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
 * contains routine(s) to read in the configuration file which contains
 * game configuration stuff like detail level, sound card, etc
 *
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <io.h>

#include "config.h"
#include "pstypes.h"
#include "game.h"
#include "songs.h"
#include "kconfig.h"
#include "palette.h"
#include "args.h"
#include "player.h"
#include "mission.h"
#include "physfsx.h"

struct Cfg GameCfg;

static const char DigiVolumeStr[] = "DigiVolume";
static const char MusicVolumeStr[] = "MusicVolume";
static const char ReverseStereoStr[] = "ReverseStereo";
static const char OrigTrackOrderStr[] = "OrigTrackOrder";
static const char MusicTypeStr[] = "MusicType";
static const char CMLevelMusicPlayOrderStr[] = "CMLevelMusicPlayOrder";
static const char CMLevelMusicTrack0Str[] = "CMLevelMusicTrack0";
static const char CMLevelMusicTrack1Str[] = "CMLevelMusicTrack1";
static const char CMLevelMusicPathStr[] = "CMLevelMusicPath";
static const char CMMiscMusic0Str[] = "CMMiscMusic0";
static const char CMMiscMusic1Str[] = "CMMiscMusic1";
static const char CMMiscMusic2Str[] ="CMMiscMusic2";
static const char CMMiscMusic3Str[] = "CMMiscMusic3";
static const char CMMiscMusic4Str[] = "CMMiscMusic4";
static const char GammaLevelStr[] = "GammaLevel";
static const char LastPlayerStr[] = "LastPlayer";
static const char LastMissionStr[] = "LastMission";
static const char ResolutionXStr[] ="ResolutionX";
static const char ResolutionYStr[] ="ResolutionY";
static const char AspectXStr[] ="AspectX";
static const char AspectYStr[] ="AspectY";
static const char WindowModeStr[] ="WindowMode";
static const char TexFiltStr[] ="TexFilt";
static const char MovieTexFiltStr[] ="MovieTexFilt";
static const char BriefingRobots3DStr[] ="BriefingRobots3D";
static const char MovieSubtitlesStr[] ="MovieSubtitles";
static const char VSyncStr[] ="VSync";
static const char MultisampleStr[] ="Multisample";
static const char CustomModelsStr[] ="CustomModels";
static const char CustomTexturesStr[] ="CustomTextures";
static const char TexturePackStr[] ="TexturePack";
static const char RenderProfileStr[] ="RenderProfile";
static const char ReducedFlashStr[] ="ReducedFlash";
static const char ClassicDepthStr[] ="ClassicDepth";
static const char FPSIndicatorStr[] ="FPSIndicator";
static const char GrabinputStr[] ="GrabInput";
static const char BorderlessWindowStr[] ="BorderlessWindow";
static const char GamePortStr[] ="GamePort";
static const char ResCustomStr[] ="ResCustom";
static const char ResFilterStr[] ="ResFilter";
static const char ResExtra1Str[] ="ResExtra1";
static const char ResExtra2Str[] ="ResExtra2";

// "16x9" style pair from the config, 0 if not set
static void config_read_pair(const char *value, int *a, int *b)
{
	const char *x = strchr(value, 'x');
	*a = *b = 0;
	if (x)
	{
		*a = strtol(value, NULL, 10);
		*b = strtol(x + 1, NULL, 10);
	}
	if (*a <= 0 || *b <= 0)
		*a = *b = 0;
}

// Raytracer: the shipped pack and render profile are both called RTX-X (RETHINK 2026-12-06). A pack or profile that is
// no longer installed (XTextures, ZTextures, RTXDmax, RTXRethink, gamer.vars, ...) falls back to RTX-X when that is
// present, so older descent.cfg / pilot files don't land on Original. Without the RTX-X pack: Original.
void config_fix_rt_pack_profile(void)
{
	char path[160];
	if (GameCfg.TexturePack[0])
	{
		snprintf(path, sizeof(path), "assets/textures/%s", GameCfg.TexturePack);
		if (_access(path, 0) != 0)
			snprintf(GameCfg.TexturePack, sizeof(GameCfg.TexturePack), "%s", _access("assets/textures/RTX-X", 0) == 0 ? "RTX-X" : "");
	}
	snprintf(path, sizeof(path), "assets/render_presets/%s", GameCfg.RenderProfile);
	if (!GameCfg.RenderProfile[0] || _access(path, 0) != 0)
		snprintf(GameCfg.RenderProfile, sizeof(GameCfg.RenderProfile), "%s", "RTX-X.vars");
}

int ReadConfigFile()
{
	PHYSFS_file *infile;
	char *line, *token, *value, *ptr;

	// set defaults
	GameCfg.DigiVolume = 8;
	GameCfg.MusicVolume = 8;
	GameCfg.ReverseStereo = 0;
	GameCfg.OrigTrackOrder = 0;
#if defined(__APPLE__) && defined(__MACH__)
	GameCfg.MusicType = MUSIC_TYPE_REDBOOK;
#else
	GameCfg.MusicType = MUSIC_TYPE_BUILTIN;
#endif
	GameCfg.CMLevelMusicPlayOrder = MUSIC_CM_PLAYORDER_CONT;
	GameCfg.CMLevelMusicTrack[0] = -1;
	GameCfg.CMLevelMusicTrack[1] = -1;
	memset(GameCfg.CMLevelMusicPath,0,PATH_MAX+1);
	memset(GameCfg.CMMiscMusic[SONG_TITLE],0,PATH_MAX+1);
	memset(GameCfg.CMMiscMusic[SONG_BRIEFING],0,PATH_MAX+1);
	memset(GameCfg.CMMiscMusic[SONG_ENDLEVEL],0,PATH_MAX+1);
	memset(GameCfg.CMMiscMusic[SONG_ENDGAME],0,PATH_MAX+1);
	memset(GameCfg.CMMiscMusic[SONG_CREDITS],0,PATH_MAX+1);
#if defined(__APPLE__) && defined(__MACH__)
	GameCfg.OrigTrackOrder = 1;
	snprintf(GameCfg.CMLevelMusicPath,				PATH_MAX, "%s", "descent2.m3u");
	snprintf(GameCfg.CMMiscMusic[SONG_TITLE],		PATH_MAX, "%s%s", PHYSFS_getUserDir(), "Music/iTunes/iTunes Music/Redbook Soundtrack/Descent II, Macintosh CD-ROM/02 Title.mp3");
	snprintf(GameCfg.CMMiscMusic[SONG_BRIEFING],	PATH_MAX, "%s%s", PHYSFS_getUserDir(), "Music/iTunes/iTunes Music/Insanity/Descent/03 Outerlimits.mp3");
	snprintf(GameCfg.CMMiscMusic[SONG_ENDLEVEL],	PATH_MAX, "%s%s", PHYSFS_getUserDir(), "Music/iTunes/iTunes Music/Insanity/Descent/04 Close Call.mp3");
	snprintf(GameCfg.CMMiscMusic[SONG_ENDGAME],		PATH_MAX, "%s%s", PHYSFS_getUserDir(), "Music/iTunes/iTunes Music/Insanity/Descent/14 Insanity.mp3");
	snprintf(GameCfg.CMMiscMusic[SONG_CREDITS],		PATH_MAX, "%s%s", PHYSFS_getUserDir(), "Music/iTunes/iTunes Music/Redbook Soundtrack/Descent II, Macintosh CD-ROM/03 Crawl.mp3");
#endif
	GameCfg.GammaLevel = 0;
	memset(GameCfg.LastPlayer,0,CALLSIGN_LEN+1);
	memset(GameCfg.LastMission,0,MISSION_NAME_LEN+1);
	GameCfg.ResolutionX = BASE_SCREEN_SIZE_X;
	GameCfg.ResolutionY = BASE_SCREEN_SIZE_Y;
	GameCfg.AspectX = BASE_SCREEN_ASPECT_X;
	GameCfg.AspectY = BASE_SCREEN_ASPECT_Y;
	GameCfg.WindowMode = BASE_SCREEN_WINDOWED;
	GameCfg.TexFilt = 0;
	GameCfg.MovieTexFilt = 0;
	GameCfg.BriefingRobots3D = 1;
	GameCfg.MovieSubtitles = 0;
	GameCfg.VSync = 0;
	GameCfg.Multisample = 0;
	GameCfg.UseCustomModels = 1;
	GameCfg.UseCustomTextures = 1;
	snprintf(GameCfg.TexturePack, sizeof(GameCfg.TexturePack), "%s", "RTX-X"); // Original if not installed (config_fix_rt_pack_profile)
	snprintf(GameCfg.RenderProfile, sizeof(GameCfg.RenderProfile), "%s", "RTX-X.vars"); // first-run profile (RenderBackend.cpp RT_FIRST_RUN_PROFILE): RTX-X is the default
	// Off by default: full-strength flashes are what D1/D2 players expect unless
	// they deliberately ask for calmer effects.
	GameCfg.ReducedFlash = 0;
	GameCfg.ClassicDepth = 0;
	GameCfg.FPSIndicator = BASE_FPS_INDICATOR;
	GameCfg.Grabinput = 1;
	GameCfg.BorderlessWindow = 0;
	GameCfg.GamePort = 0;
	GameCfg.ResCustom = 0;
	GameCfg.ResFilterW = GameCfg.ResFilterH = 0;
	GameCfg.ResExtra[0] = GameCfg.ResExtra[1] = 0;


	infile = PHYSFSX_openReadBuffered("descent.cfg");

	if (infile == NULL) {
		config_fix_rt_pack_profile();
		if (GameCfg.ResolutionX >= 320 && GameCfg.ResolutionY >= 200)
			Game_screen_mode = SM(GameCfg.ResolutionX, GameCfg.ResolutionY);
		return 1;
	}

	while (!PHYSFS_eof(infile))
	{
		int max_len = PHYSFS_fileLength(infile); // to be fully safe, assume the whole cfg consists of one big line
		CALLOC(line, char, max_len);
		PHYSFSX_gets(infile, line);
		ptr = &(line[0]);
		while (isspace(*ptr))
			ptr++;
		if (*ptr != '\0') {
			token = strtok(ptr, "=");
			value = strtok(NULL, "=");
			if (!value)
				value = "";
			if (!strcmp(token, DigiVolumeStr))
				GameCfg.DigiVolume = strtol(value, NULL, 10);
			else if (!strcmp(token, MusicVolumeStr))
				GameCfg.MusicVolume = strtol(value, NULL, 10);
			else if (!strcmp(token, ReverseStereoStr))
				GameCfg.ReverseStereo = strtol(value, NULL, 10);
			else if (!strcmp(token, OrigTrackOrderStr))
				GameCfg.OrigTrackOrder = strtol(value, NULL, 10);
			else if (!strcmp(token, MusicTypeStr))
				GameCfg.MusicType = strtol(value, NULL, 10);
			else if (!strcmp(token, CMLevelMusicPlayOrderStr))
				GameCfg.CMLevelMusicPlayOrder = strtol(value, NULL, 10);
			else if (!strcmp(token, CMLevelMusicTrack0Str))
				GameCfg.CMLevelMusicTrack[0] = strtol(value, NULL, 10);
			else if (!strcmp(token, CMLevelMusicTrack1Str))
				GameCfg.CMLevelMusicTrack[1] = strtol(value, NULL, 10);
			else if (!strcmp(token, CMLevelMusicPathStr))	{
				char * p;
				strncpy( GameCfg.CMLevelMusicPath, value, PATH_MAX );
				p = strchr( GameCfg.CMLevelMusicPath, '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, CMMiscMusic0Str))	{
				char * p;
				strncpy( GameCfg.CMMiscMusic[SONG_TITLE], value, PATH_MAX );
				p = strchr( GameCfg.CMMiscMusic[SONG_TITLE], '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, CMMiscMusic1Str))	{
				char * p;
				strncpy( GameCfg.CMMiscMusic[SONG_BRIEFING], value, PATH_MAX );
				p = strchr( GameCfg.CMMiscMusic[SONG_BRIEFING], '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, CMMiscMusic2Str))	{
				char * p;
				strncpy( GameCfg.CMMiscMusic[SONG_ENDLEVEL], value, PATH_MAX );
				p = strchr( GameCfg.CMMiscMusic[SONG_ENDLEVEL], '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, CMMiscMusic3Str))	{
				char * p;
				strncpy( GameCfg.CMMiscMusic[SONG_ENDGAME], value, PATH_MAX );
				p = strchr( GameCfg.CMMiscMusic[SONG_ENDGAME], '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, CMMiscMusic4Str))	{
				char * p;
				strncpy( GameCfg.CMMiscMusic[SONG_CREDITS], value, PATH_MAX );
				p = strchr( GameCfg.CMMiscMusic[SONG_CREDITS], '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, GammaLevelStr)) {
				GameCfg.GammaLevel = strtol(value, NULL, 10);
				gr_palette_set_gamma( GameCfg.GammaLevel );
			}
			else if (!strcmp(token, LastPlayerStr))	{
				char * p;
				strncpy( GameCfg.LastPlayer, value, CALLSIGN_LEN );
				p = strchr( GameCfg.LastPlayer, '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, LastMissionStr))	{
				char * p;
				strncpy( GameCfg.LastMission, value, MISSION_NAME_LEN );
				p = strchr( GameCfg.LastMission, '\n');
				if ( p ) *p = 0;
			}
			else if (!strcmp(token, ResolutionXStr))
				GameCfg.ResolutionX = strtol(value, NULL, 10);
			else if (!strcmp(token, ResolutionYStr))
				GameCfg.ResolutionY = strtol(value, NULL, 10);
			else if (!strcmp(token, AspectXStr))
				GameCfg.AspectX = strtol(value, NULL, 10);
			else if (!strcmp(token, AspectYStr))
				GameCfg.AspectY = strtol(value, NULL, 10);
			else if (!strcmp(token, WindowModeStr))
				GameCfg.WindowMode = strtol(value, NULL, 10);
			else if (!strcmp(token, TexFiltStr))
				GameCfg.TexFilt = strtol(value, NULL, 10);
			else if (!strcmp(token, MovieTexFiltStr))
				GameCfg.MovieTexFilt = strtol(value, NULL, 10);
			else if (!strcmp(token, BriefingRobots3DStr))
				GameCfg.BriefingRobots3D = strtol(value, NULL, 10);
			else if (!strcmp(token, MovieSubtitlesStr))
				GameCfg.MovieSubtitles = strtol(value, NULL, 10);
			else if (!strcmp(token, VSyncStr))
				GameCfg.VSync = strtol(value, NULL, 10);
			else if (!strcmp(token, MultisampleStr))
				GameCfg.Multisample = strtol(value, NULL, 10);
			else if (!strcmp(token, CustomModelsStr))
				GameCfg.UseCustomModels = strtol(value, NULL, 10);
			else if (!strcmp(token, CustomTexturesStr))
				GameCfg.UseCustomTextures = strtol(value, NULL, 10);
			else if (!strcmp(token, TexturePackStr))
			{
				size_t n;
				snprintf(GameCfg.TexturePack, sizeof(GameCfg.TexturePack), "%s", value);
				n = strlen(GameCfg.TexturePack);
				while (n && isspace((unsigned char)GameCfg.TexturePack[n - 1]))
					GameCfg.TexturePack[--n] = 0;
			}
			else if (!strcmp(token, RenderProfileStr))
			{
				size_t n;
				snprintf(GameCfg.RenderProfile, sizeof(GameCfg.RenderProfile), "%s", value);
				n = strlen(GameCfg.RenderProfile);
				while (n && isspace((unsigned char)GameCfg.RenderProfile[n - 1]))
					GameCfg.RenderProfile[--n] = 0;
			}
			else if (!strcmp(token, ReducedFlashStr))
				GameCfg.ReducedFlash = strtol(value, NULL, 10);
			else if (!strcmp(token, ClassicDepthStr))
				GameCfg.ClassicDepth = strtol(value, NULL, 10);
			else if (!strcmp(token, FPSIndicatorStr))
				GameCfg.FPSIndicator = strtol(value, NULL, 10);
			else if (!strcmp(token, GrabinputStr))
				GameCfg.Grabinput = strtol(value, NULL, 10);
			else if (!strcmp(token, BorderlessWindowStr))
				GameCfg.BorderlessWindow = strtol(value, NULL, 10);
			else if (!strcmp(token, GamePortStr))
				GameCfg.GamePort = strtol(value, NULL, 10);
			else if (!strcmp(token, ResCustomStr))
				GameCfg.ResCustom = strtol(value, NULL, 10);
			else if (!strcmp(token, ResFilterStr))
				config_read_pair(value, &GameCfg.ResFilterW, &GameCfg.ResFilterH);
			else if (!strcmp(token, ResExtra1Str) || !strcmp(token, ResExtra2Str))
			{
				int w, h;
				config_read_pair(value, &w, &h);
				GameCfg.ResExtra[token[8] == '2'] = (w >= 320 && h >= 200) ? SM(w, h) : 0;
			}
		}
		d_free(line);
	}

	PHYSFS_close(infile);

	if ( GameCfg.DigiVolume > 8 ) GameCfg.DigiVolume = 8;
	if ( GameCfg.MusicVolume > 8 ) GameCfg.MusicVolume = 8;

	if (GameCfg.ResolutionX >= 320 && GameCfg.ResolutionY >= 200)
		Game_screen_mode = SM(GameCfg.ResolutionX,GameCfg.ResolutionY);

	config_fix_rt_pack_profile();
	return 0;
}

int WriteConfigFile()
{
	PHYSFS_file *infile;

	GameCfg.GammaLevel = gr_palette_get_gamma();

	infile = PHYSFSX_openWriteBuffered("descent.cfg");

	if (infile == NULL) {
		return 1;
	}

	PHYSFSX_printf(infile, "%s=%d\n", DigiVolumeStr, GameCfg.DigiVolume);
	PHYSFSX_printf(infile, "%s=%d\n", MusicVolumeStr, GameCfg.MusicVolume);
	PHYSFSX_printf(infile, "%s=%d\n", ReverseStereoStr, GameCfg.ReverseStereo);
	PHYSFSX_printf(infile, "%s=%d\n", OrigTrackOrderStr, GameCfg.OrigTrackOrder);
	PHYSFSX_printf(infile, "%s=%d\n", MusicTypeStr, GameCfg.MusicType);
	PHYSFSX_printf(infile, "%s=%d\n", CMLevelMusicPlayOrderStr, GameCfg.CMLevelMusicPlayOrder);
	PHYSFSX_printf(infile, "%s=%d\n", CMLevelMusicTrack0Str, GameCfg.CMLevelMusicTrack[0]);
	PHYSFSX_printf(infile, "%s=%d\n", CMLevelMusicTrack1Str, GameCfg.CMLevelMusicTrack[1]);
	PHYSFSX_printf(infile, "%s=%s\n", CMLevelMusicPathStr, GameCfg.CMLevelMusicPath);
	PHYSFSX_printf(infile, "%s=%s\n", CMMiscMusic0Str, GameCfg.CMMiscMusic[SONG_TITLE]);
	PHYSFSX_printf(infile, "%s=%s\n", CMMiscMusic1Str, GameCfg.CMMiscMusic[SONG_BRIEFING]);
	PHYSFSX_printf(infile, "%s=%s\n", CMMiscMusic2Str, GameCfg.CMMiscMusic[SONG_ENDLEVEL]);
	PHYSFSX_printf(infile, "%s=%s\n", CMMiscMusic3Str, GameCfg.CMMiscMusic[SONG_ENDGAME]);
	PHYSFSX_printf(infile, "%s=%s\n", CMMiscMusic4Str, GameCfg.CMMiscMusic[SONG_CREDITS]);
	PHYSFSX_printf(infile, "%s=%d\n", GammaLevelStr, GameCfg.GammaLevel);
	PHYSFSX_printf(infile, "%s=%s\n", LastPlayerStr, Players[Player_num].callsign);
	PHYSFSX_printf(infile, "%s=%s\n", LastMissionStr, GameCfg.LastMission);
	PHYSFSX_printf(infile, "%s=%i\n", ResolutionXStr, SM_W(Game_screen_mode));
	PHYSFSX_printf(infile, "%s=%i\n", ResolutionYStr, SM_H(Game_screen_mode));
	PHYSFSX_printf(infile, "%s=%i\n", AspectXStr, GameCfg.AspectX);
	PHYSFSX_printf(infile, "%s=%i\n", AspectYStr, GameCfg.AspectY);
	PHYSFSX_printf(infile, "%s=%i\n", WindowModeStr, GameCfg.WindowMode);
	PHYSFSX_printf(infile, "%s=%i\n", TexFiltStr, GameCfg.TexFilt);
	PHYSFSX_printf(infile, "%s=%i\n", MovieTexFiltStr, GameCfg.MovieTexFilt);
	PHYSFSX_printf(infile, "%s=%i\n", BriefingRobots3DStr, GameCfg.BriefingRobots3D);
	PHYSFSX_printf(infile, "%s=%i\n", MovieSubtitlesStr, GameCfg.MovieSubtitles);
	PHYSFSX_printf(infile, "%s=%i\n", VSyncStr, GameCfg.VSync);
	PHYSFSX_printf(infile, "%s=%i\n", MultisampleStr, GameCfg.Multisample);
	PHYSFSX_printf(infile, "%s=%i\n", CustomModelsStr, GameCfg.UseCustomModels);
	PHYSFSX_printf(infile, "%s=%i\n", CustomTexturesStr, GameCfg.UseCustomTextures);
	PHYSFSX_printf(infile, "%s=%s\n", TexturePackStr, GameCfg.TexturePack);
	PHYSFSX_printf(infile, "%s=%s\n", RenderProfileStr, GameCfg.RenderProfile);
	PHYSFSX_printf(infile, "%s=%i\n", ReducedFlashStr, GameCfg.ReducedFlash);
	PHYSFSX_printf(infile, "%s=%i\n", ClassicDepthStr, GameCfg.ClassicDepth);
	PHYSFSX_printf(infile, "%s=%i\n", FPSIndicatorStr, GameCfg.FPSIndicator);
	PHYSFSX_printf(infile, "%s=%i\n", GrabinputStr, GameCfg.Grabinput);
	PHYSFSX_printf(infile, "%s=%i\n", BorderlessWindowStr, GameCfg.BorderlessWindow);
	PHYSFSX_printf(infile, "%s=%i\n", GamePortStr, GameCfg.GamePort);
	PHYSFSX_printf(infile, "%s=%i\n", ResCustomStr, GameCfg.ResCustom);
	PHYSFSX_printf(infile, "%s=%ix%i\n", ResFilterStr, GameCfg.ResFilterW, GameCfg.ResFilterH);
	PHYSFSX_printf(infile, "%s=%ix%i\n", ResExtra1Str, SM_W(GameCfg.ResExtra[0]), SM_H(GameCfg.ResExtra[0]));
	PHYSFSX_printf(infile, "%s=%ix%i\n", ResExtra2Str, SM_W(GameCfg.ResExtra[1]), SM_H(GameCfg.ResExtra[1]));

	PHYSFS_close(infile);

	return 0;
}
