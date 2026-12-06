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
COPYRIGHT 1993-1998 PARALLAX SOFTWARE CORPORATION.  ALL RIGHTS RESERVED.
*/

/*
 *
 * Functions for accessing arguments.
 *
 */

#include <stdlib.h>
#include <string.h>
#include <SDL_stdinc.h>
#include "physfsx.h"
#include "args.h"
#include "u_mem.h"
#include "strio.h"
#include "strutil.h"
#include "digi.h"
#include "game.h"
#include "gauges.h"
#include "console.h"
#ifdef USE_UDP
#include "net_udp.h"
#endif

#define MAX_ARGS 1000
#define INI_FILENAME "d2x.ini"

int Num_args=0;
char * Args[MAX_ARGS];

struct Arg GameArg;

void ReadCmdArgs(void);

static int FindArg(const char *const s)
{
	int i;

	for (i=0; i<Num_args; i++ )
		if (! d_stricmp( Args[i], s))
			return i;

	return 0;
}

int FindResArg(char *prefix, int *sw, int *sh)
{
	int i;
	int w, h;
	char *endptr;
	int prefixlen = strlen(prefix);

	for (i = 0; i < Num_args; ++i)
		if (Args[i][0] == '-' && !d_strnicmp(Args[i] + 1, prefix, prefixlen))
		{
			w = strtol(Args[i] + 1 + prefixlen, &endptr, 10);
			if (w > 0 && endptr && endptr[0] == 'x')
			{
				h = strtol(endptr + 1, &endptr, 10);
				if (h > 0 && endptr[0] == '\0')
				{
					*sw = w;
					*sh = h;
					return i;
				}
			}
		}

	return 0;
}

void AppendIniArgs(void)
{
	PHYSFS_file *f;
	char *line, *token;
	char separator[] = " ";

	f = PHYSFSX_openReadBuffered(INI_FILENAME);

	if(f) {
		while(!PHYSFS_eof(f) && Num_args < MAX_ARGS)
		{
			line=fgets_unlimited(f);

			token = strtok(line, separator);        /* first token in current line */
			if (token)
				Args[Num_args++] = d_strdup(token);
			while( token != NULL )
			{
				token = strtok(NULL, separator);        /* next tokens in current line */
				if (token)
					Args[Num_args++] = d_strdup(token);
			}

			d_free(line);
		}
		PHYSFS_close(f);
	}
}

// Utility function to get an integer provided as argument
int get_int_arg(char *arg_name, int default_value) {
	int t;
	return ((t = FindArg(arg_name)) ? atoi(Args[t+1]) : default_value);

}
// Utility function to get a string provided as argument
char *get_str_arg(char *arg_name, char *default_value) {
	int t;
	return ((t = FindArg(arg_name)) ? Args[t+1] : default_value);
}

// All FindArg calls should be here to keep the code clean
void ReadCmdArgs(void)
{
	// System Options

	GameArg.SysShowCmdHelp 		= (FindArg( "-help" ) || FindArg( "-h" ) || FindArg( "-?" ) || FindArg( "?" ));
	GameArg.SysUseNiceFPS 		= !FindArg("-nonicefps");

	GameArg.SysMaxFPS = get_int_arg("-maxfps", MAXIMUM_FPS);
	if (GameArg.SysMaxFPS <= 0 || GameArg.SysMaxFPS > MAXIMUM_FPS)
		GameArg.SysMaxFPS = MAXIMUM_FPS;

	GameArg.SysHogDir = get_str_arg("-hogdir", NULL);
	GameArg.SysTextureDir = get_str_arg("-texturedir", NULL);
	if (GameArg.SysHogDir == NULL)
		GameArg.SysNoHogDir = FindArg("-nohogdir");

	GameArg.SysUsePlayersDir 	= FindArg("-use_players_dir");
	GameArg.SysLowMem 		= FindArg("-lowmem");
	GameArg.SysPilot 		= get_str_arg("-pilot", NULL);
	GameArg.SysWindow 		= FindArg("-window");
	GameArg.SysNoBorders 		= FindArg("-noborders");
	GameArg.SysNoMovies 		= FindArg("-nomovies");
	GameArg.SysNoTitles 		= FindArg("-notitles");
	GameArg.SysOpenVR 		= FindArg("-OpenVR");
	GameArg.SysAutoDemo 		= FindArg("-autodemo");

	// Control Options

	GameArg.CtlNoCursor 		= FindArg("-nocursor");
	GameArg.CtlNoMouse 		= FindArg("-nomouse");
	GameArg.CtlNoJoystick 		= FindArg("-nojoystick");
	GameArg.CtlNoStickyKeys		= FindArg("-nostickykeys");
	if (GameArg.CtlNoStickyKeys) // Must happen before SDL_Init!
		SDL_putenv("SDL_DISABLE_LOCK_KEYS=1");
	else
		SDL_putenv("SDL_DISABLE_LOCK_KEYS=0");

	// Sound Options

	GameArg.SndNoSound 		= FindArg("-nosound");
	GameArg.SndNoMusic 		= FindArg("-nomusic");
	GameArg.SndDigiSampleRate 	= (FindArg("-sound11k") ? SAMPLE_RATE_11K : SAMPLE_RATE_22K);

#ifdef USE_SDLMIXER
	GameArg.SndDisableSdlMixer 	= FindArg("-nosdlmixer");
#else
	GameArg.SndDisableSdlMixer	= 1;
#endif


	// Graphics Options

	GameArg.GfxHiresGFXAvailable	= !FindArg("-lowresgraphics");
	GameArg.GfxHiresFNTAvailable	= !FindArg("-lowresfont");
	GameArg.GfxMovieHires 		= !FindArg( "-lowresmovies" );

#ifdef OGL
	// OpenGL Options

	GameArg.OglFixedFont 		= FindArg("-gl_fixedfont");
#endif

	// Multiplayer Options

#ifdef USE_UDP
	GameArg.MplUdpHostAddr		= get_str_arg("-udp_hostaddr", UDP_MANUAL_ADDR_DEFAULT);
	GameArg.MplUdpHostPort		= get_int_arg("-udp_hostport", 0);
	GameArg.MplUdpMyPort		= get_int_arg("-udp_myport", 0);
	GameArg.MplUdpGamePort		= get_int_arg("-udp_gameport", 0);
	GameArg.MplSlikenetNoLink	= FindArg("-slikenet_nolink");
#ifdef USE_TRACKER
	GameArg.MplTrackerAddr		= get_str_arg("-tracker_hostaddr", TRACKER_ADDR_DEFAULT);
	GameArg.MplTrackerPort		= get_int_arg("-tracker_hostport", TRACKER_PORT_DEFAULT);
#endif
#endif

#ifdef EDITOR
	// Editor Options

	GameArg.EdiAutoLoad 		= get_str_arg("-autoload", NULL);
	GameArg.EdiMacData 		= FindArg("-macdata");
	GameArg.EdiSaveHoardData 	= FindArg("-hoarddata");
#endif

	// Debug Options

	if (FindArg("-debug"))		GameArg.DbgVerbose = CON_DEBUG;
	else if (FindArg("-verbose"))	GameArg.DbgVerbose = CON_VERBOSE;
	else				GameArg.DbgVerbose = CON_NORMAL;

	GameArg.DbgVerboseGiven = (FindArg("-verbose") != 0);

	GameArg.DbgSafelog 		= FindArg("-safelog");
	GameArg.DbgNoRun 		= FindArg("-norun");
	GameArg.DbgRenderStats 		= FindArg("-renderstats");
	GameArg.DbgAltTex 		= get_str_arg("-text", NULL);
	GameArg.DbgTexMap 		= get_str_arg("-tmap", NULL);
	GameArg.DbgShowMemInfo 		= FindArg("-showmeminfo");
	GameArg.DbgUseDoubleBuffer 	= !FindArg("-nodoublebuffer");
	GameArg.DbgBigPig 		= !FindArg("-bigpig");
	GameArg.DbgBpp 			= (FindArg("-16bpp") ? 16 : 32);

#ifdef OGL
	GameArg.DbgAltTexMerge 		= !FindArg("-gl_oldtexmerge");
	GameArg.DbgGlIntensity4Ok 	= get_int_arg("-gl_intensity4_ok", 1);
	GameArg.DbgGlLuminance4Alpha4Ok = get_int_arg("-gl_luminance4_alpha4_ok", 1);
	GameArg.DbgGlRGBA2Ok 		= get_int_arg("-gl_rgba2_ok", 1);
	GameArg.DbgGlReadPixelsOk 	= get_int_arg("-gl_readpixels_ok", 1);
	GameArg.DbgGlGetTexLevelParamOk = get_int_arg("-gl_gettexlevelparam_ok", 1);
	GameArg.DbgGlCompat 		= FindArg("-glcompat");
	GameArg.DbgGlDebug 		= FindArg("-gldebug");
	GameArg.GfxNoHdr 		= FindArg("-nohdr");
	GameArg.GfxNoPpl 		= FindArg("-noppl");
	GameArg.GfxBloom 		= get_int_arg("-bloom", 100);
	if (GameArg.GfxBloom < 0) GameArg.GfxBloom = 0;
	if (GameArg.GfxBloom > 400) GameArg.GfxBloom = 400;
	GameArg.GfxNoBump 		= FindArg("-nobump");
	GameArg.GfxNoFxaa 		= FindArg("-nofxaa");
	GameArg.GfxNoLinear 		= FindArg("-nolinear");
	GameArg.GfxGrade 		= get_int_arg("-grade", 40);
	if (GameArg.GfxGrade < 0) GameArg.GfxGrade = 0;
	if (GameArg.GfxGrade > 100) GameArg.GfxGrade = 100;
	GameArg.GfxSpec 		= get_int_arg("-spec", 100);
	if (GameArg.GfxSpec < 0) GameArg.GfxSpec = 0;
	if (GameArg.GfxSpec > 300) GameArg.GfxSpec = 300;
	GameArg.GfxNoSoft 		= FindArg("-nosoft");
	GameArg.GfxShotLight 		= get_int_arg("-shotlight", 102);
	if (GameArg.GfxShotLight < 0) GameArg.GfxShotLight = 0;
	if (GameArg.GfxShotLight > 400) GameArg.GfxShotLight = 400;
	GameArg.GfxLampGlow 		= get_int_arg("-lampglow", 40);
	if (GameArg.GfxLampGlow < 0) GameArg.GfxLampGlow = 0;
	if (GameArg.GfxLampGlow > 200) GameArg.GfxLampGlow = 200;
	GameArg.GfxLaserCore 		= get_int_arg("-lasercore", 100);
	if (GameArg.GfxLaserCore < 0) GameArg.GfxLaserCore = 0;
	if (GameArg.GfxLaserCore > 300) GameArg.GfxLaserCore = 300;
	GameArg.GfxVRLights 		= get_int_arg("-vrlights", 40);
	if (GameArg.GfxVRLights < 1) GameArg.GfxVRLights = 1;
	if (GameArg.GfxVRLights > 64) GameArg.GfxVRLights = 64; // OGL_FX_MAX_LIGHTS
	GameArg.GfxVRGlow 		= get_int_arg("-vrglow", 130);
	if (GameArg.GfxVRGlow < 0) GameArg.GfxVRGlow = 0;
	if (GameArg.GfxVRGlow > 300) GameArg.GfxVRGlow = 300;
	GameArg.GfxHeadlight 		= get_int_arg("-headlight", 100);
	if (GameArg.GfxHeadlight < 0) GameArg.GfxHeadlight = 0;
	if (GameArg.GfxHeadlight > 200) GameArg.GfxHeadlight = 200;
	GameArg.GfxLavaGlow 		= get_int_arg("-lavaglow", 35);
	if (GameArg.GfxLavaGlow < 0) GameArg.GfxLavaGlow = 0;
	if (GameArg.GfxLavaGlow > 200) GameArg.GfxLavaGlow = 200;
	GameArg.GfxShotRadius 		= get_int_arg("-shotradius", 35);
	if (GameArg.GfxShotRadius < 0) GameArg.GfxShotRadius = 0;
	if (GameArg.GfxShotRadius > 400) GameArg.GfxShotRadius = 400;
	GameArg.GfxAreaLight 		= get_int_arg("-arealight", 115);
	if (GameArg.GfxAreaLight < 50) GameArg.GfxAreaLight = 50;
	if (GameArg.GfxAreaLight > 200) GameArg.GfxAreaLight = 200;
#else
	GameArg.DbgSdlHWSurface = FindArg("-hwsurface");
	GameArg.DbgSdlASyncBlit = FindArg("-asyncblit");
#endif

	GameArg.LogNetTraffic 		= FindArg("-netlog");

	GameArg.GameLogTimeStamp	= FindArg("-gamelog_timestamp");
	GameArg.GameLogSplit		= FindArg("-gamelog_split");
	GameArg.DemoLog		= FindArg("-demolog");
}

void args_exit(void)
{
	int i;
	for (i=0; i< Num_args; i++ )
		d_free(Args[i]);
}

void InitArgs( int argc,char **argv )
{
	int i;

	Num_args=0;

	for (i=0; i<argc; i++ )
		Args[Num_args++] = d_strdup( argv[i] );


	for (i=0; i< Num_args; i++ ) {
		if ( Args[i][0] == '-' )
			d_strlwr( Args[i]  );  // Convert all args to lowercase
	}

	AppendIniArgs();
	ReadCmdArgs();
}
