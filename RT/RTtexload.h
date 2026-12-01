#pragma once
// Parallel texture decoding for RT_SyncMaterialStates: the PNGs a level needs are decoded on worker
// threads (all CPU cores) in small batches, then uploaded on the main thread as before.

#include <stdbool.h>
#include "ApiTypes.h"

// Fixed packing: game headers change #pragma pack, and this struct is shared by two files that
// include it after different headers (RTmaterials.c fills it, RTtexload.c reads it).
#pragma pack(push, 8)
typedef struct RT_TexJob
{
	unsigned short bm_index;
	unsigned char  slot;        // RT_MaterialTextureSlot
	bool           srgb;
	bool           premultiply; // emissive: multiply colour by alpha (as RT_LoadMaterialTexturesFromPaths does)
	int            bpp;         // channels to decode to (1 or 4)
	char           path[260];
	RT_Image       image;       // filled by RT_TexDecodeJobs; pixels are malloc'd (NULL = file missing/unreadable)
	size_t         bytes;
	bool           taken;       // handed to the uploader (it frees the pixels)
} RT_TexJob;
#pragma pack(pop)

// Decode every job in parallel. Blocks until all are done.
void RT_TexDecodeJobs(RT_TexJob *jobs, int count);
void RT_TexFreeJob(RT_TexJob *job);
int  RT_TexWorkerCount(void);
double RT_TexNowMs(void);

// Shown only while a level loads (level.c sets it), never during a frame.
extern bool g_rt_texload_show_progress;
void RT_TexShowProgress(int done, int total);
