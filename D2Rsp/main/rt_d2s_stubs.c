/*
 * Raytracer stand-ins for D2s features that live in the OpenGL renderer.
 *
 * D2s draws PNG textures (misc/pngfile.c) through OpenGL; the raytracer has its own
 * material system. The replacement 3D models (xmodel/) are raytraced (xmodel/xmodel.cpp).
 */

void free_png_cache(void) {}

/*
 * Display queries D2s's resolution menu and frame limiter use. D2s implements
 * them in its OpenGL arch/ogl/gr.c; the raytracer's display code is RT/RTgr.c.
 */
#include <windows.h>
#include <SDL.h>
#include <SDL_syswm.h>

// Size of the monitor the game window is on (the primary one before the window exists).
int gr_monitor_size(int *w, int *h)
{
	HWND hw = NULL;
	HMONITOR mon;
	MONITORINFO mi;
	SDL_SysWMinfo info;
	POINT origin = { 0, 0 };

	SDL_VERSION(&info.version);
	if (SDL_GetWMInfo(&info) > 0)
		hw = info.window;
	mon = hw ? MonitorFromWindow(hw, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
	mi.cbSize = sizeof(mi);
	if (!GetMonitorInfo(mon, &mi))
		return 0;
	*w = mi.rcMonitor.right - mi.rcMonitor.left;
	*h = mi.rcMonitor.bottom - mi.rcMonitor.top;
	return 1;
}

// The raytracer has its own VSync switch in its render settings, so D2s's
// GameCfg.VSync item stays hidden and the frame cap follows PlayerCfg.maxFps.
int gr_vsync_supported(void)
{
	return 0;
}

// The Descent icon (resource 101, arch/win32/raytracer-icon.rc) on the game window: title bar,
// taskbar and Alt-Tab. SDL 1.2 only looks for an icon named after the app.
void rt_set_window_icon(void)
{
	SDL_SysWMinfo info;
	HICON big, small;

	SDL_VERSION(&info.version);
	if (SDL_GetWMInfo(&info) <= 0 || !info.window)
		return;
	big = (HICON)LoadImage(GetModuleHandle(NULL), MAKEINTRESOURCE(101), IMAGE_ICON,
		GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
	small = (HICON)LoadImage(GetModuleHandle(NULL), MAKEINTRESOURCE(101), IMAGE_ICON,
		GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
	if (big)
		SendMessage(info.window, WM_SETICON, ICON_BIG, (LPARAM)big);
	if (small)
		SendMessage(info.window, WM_SETICON, ICON_SMALL, (LPARAM)small);
}
