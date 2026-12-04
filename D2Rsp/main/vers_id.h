/* Version defines */

#ifndef _VERS_ID
#define _VERS_ID

#define __stringize2(X)	#X
#define __stringize(X)	__stringize2(X)

#define DXX_VERSION_MAJOR __stringize(DXX_VERSION_MAJORi)
#define DXX_VERSION_MINOR __stringize(DXX_VERSION_MINORi)
#define DXX_VERSION_MICRO __stringize(DXX_VERSION_MICROi)

#if DXX_VERSION_MICROi
#define RH_VERSION DXX_VERSION_MAJOR "." DXX_VERSION_MINOR "." DXX_VERSION_MICRO
#else
#define RH_VERSION DXX_VERSION_MAJOR "." DXX_VERSION_MINOR
#endif

#define D2XMAJOR __stringize(DXX_VERSION_MAJORi)
#define D2XMINOR __stringize(DXX_VERSION_MINORi)
#define D2XMICRO __stringize(DXX_VERSION_MICROi)

#define BASED_VERSION "Full Version v1.2"
#define VERSION D2XMAJOR "." D2XMINOR "." D2XMICRO
#define D1X_RAYTRACER_VERSION_MAJOR __stringize(D1X_RAYTRACER_VERSION_MAJORi)
#define D1X_RAYTRACER_VERSION_MINOR __stringize(D1X_RAYTRACER_VERSION_MINORi)
#define D1X_RAYTRACER_VERSION_MICRO __stringize(D1X_RAYTRACER_VERSION_MICROi)
#define RT_VERSION D1X_RAYTRACER_VERSION_MAJOR "." D1X_RAYTRACER_VERSION_MINOR "." D1X_RAYTRACER_VERSION_MICRO
// Test build number at the end of the version text (main menu bottom, window title, log).
// Display only: the network version stays DXX_VERSION_*. Same number in all four builds
// (D1/D2 SLikeNet, D1/D2 raytracer); raise by 0.1 for each test build.
#define D2R_BUILD "4.0"
#define DESCENT_VERSION "D2X Raytracer " RT_VERSION " SLikeNet " D2R_BUILD

#define VERSION_EXTRA_MAIN_SCREEN " - DMAX 12"
#define VERSION_EXTRA_MAIN_SCREEN_VR " - DMAX 12 VR"

extern const char g_descent_build_datetime[21];

#endif /* _VERS_ID */
