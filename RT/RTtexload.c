// Parallel texture decoding (see RTtexload.h). Windows threads; each worker decodes into its own arena
// and hands back a malloc'd copy, so the main thread can upload and free it.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "RTtexload.h"
#include "ImageReadWrite.h"
#include "Core/Arena.h"
#include "Core/MiniMath.h"

#include "gr.h"
#include "game.h"
#include "Renderer.h"
#include "RTgr.h"

bool g_rt_texload_show_progress = false;

typedef struct RT_TexWork
{
	RT_TexJob     *jobs;
	int            count;
	volatile LONG  next;
} RT_TexWork;

static void RT_TexDecodeOne(RT_TexJob *job, RT_Arena *arena)
{
	if (!job->path[0])
		return;  // no such file

	RT_ArenaMarker marker = RT_ArenaGetMarker(arena);
	// A separate arena from the DLL's thread arena, so RT_LoadImageFromDisk copies the result here
	// and resets its own scratch memory.
	RT_Image img = RT_LoadImageFromDisk(arena, job->path, job->bpp, job->srgb);
	if (img.pixels)
	{
		size_t bytes = (size_t)img.width * img.height * job->bpp;
		void *copy = malloc(bytes);
		if (copy)
		{
			memcpy(copy, img.pixels, bytes);
			if (job->premultiply && job->bpp == 4)
			{
				uint32_t *at = (uint32_t *)copy;
				for (size_t i = 0; i < (size_t)img.width * img.height; i++)
				{
					RT_Vec4 color = RT_UnpackRGBA(*at);
					color.xyz = RT_Vec3Muls(color.xyz, color.w);
					*at++ = RT_PackRGBA(color);
				}
			}
			img.pixels = copy;
			job->image = img;
			job->bytes = bytes;
		}
	}
	RT_ArenaResetToMarker(arena, marker);
}

static DWORD WINAPI RT_TexWorker(LPVOID param)
{
	RT_TexWork *work = (RT_TexWork *)param;
	RT_Arena arena = {0};
	for (;;)
	{
		LONG i = InterlockedIncrement(&work->next) - 1;
		if (i >= work->count)
			break;
		RT_TexDecodeOne(&work->jobs[i], &arena);
	}
	RT_ArenaRelease(&arena);
	return 0;
}

int RT_TexWorkerCount(void)
{
	static int count = 0;
	if (!count)
	{
		SYSTEM_INFO si;
		GetSystemInfo(&si);
		count = (int)si.dwNumberOfProcessors - 1;  // leave one core for the game / driver
		if (count < 1) count = 1;
		if (count > 16) count = 16;
	}
	return count;
}

void RT_TexDecodeJobs(RT_TexJob *jobs, int count)
{
	if (count <= 0)
		return;
	RT_TexWork work = { jobs, count, 0 };
	HANDLE threads[16];
	int n = RT_TexWorkerCount();
	if (n > count) n = count;
	int started = 0;
	for (int t = 0; t < n; t++)
	{
		threads[started] = CreateThread(NULL, 0, RT_TexWorker, &work, 0, NULL);
		if (threads[started]) started++;
	}
	RT_TexWorker(&work);  // the calling thread helps too
	if (started)
		WaitForMultipleObjects(started, threads, TRUE, INFINITE);
	for (int t = 0; t < started; t++)
		CloseHandle(threads[t]);
}

void RT_TexFreeJob(RT_TexJob *job)
{
	if (job->image.pixels && !job->taken)
		free(job->image.pixels);
	job->image.pixels = NULL;
}

double RT_TexNowMs(void)
{
	static LARGE_INTEGER freq;
	LARGE_INTEGER now;
	if (!freq.QuadPart)
		QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&now);
	return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
}

// One frame with "Loading textures... N/M" in a box, at most every 150 ms.
void RT_TexShowProgress(int done, int total)
{
	static double last = 0;
	char msg[64];
	double now = RT_TexNowMs();
	if (!g_rt_texload_show_progress || (now - last < 150.0 && done < total))
		return;
	last = now;
	snprintf(msg, sizeof(msg), "Loading textures... %d/%d", done, total);
	RT_BeginFrame();
	RT_StartImGuiFrame();
	show_boxed_message(msg, 1);
	RT_EndImguiFrame();
	RT_EndFrame();
	gr_flip();
}
