#include <time.h>
#include <io.h>

// ------------------------------------------------------------------

#include "piggy.h"

// ------------------------------------------------------------------

#include "ApiTypes.h"
#include "Renderer.h"
#include "ImageReadWrite.h"

#include "Core/Arena.h"
#include "Core/Config.h"
#include "Core/String.h"

#include "dx12.h"
#include "rle.h"
#include "bm.h"
#include "gauges.h"
#include "weapon.h"
#include "console.h"
#include "config.h"

// ------------------------------------------------------------------

#include "RTmaterials.h"
#include "RTtexload.h"

#pragma pack(push, 8)

// #define RT_DUMP_GAME_BITMAPS

// NOTE(daniel): These warnings, the second one especially, are really useful when writing C.
// They prevent you from accidentally using functions from headers you never included and such other hilarious jokes C gets up to.
#pragma warning(error: 4431) // default-int (variables)
#pragma warning(error: 4013) // default-int (function returns)

RT_TextureFormat g_rt_material_texture_slot_formats[RT_MaterialTextureSlot_COUNT] =
{
	// NOTE(daniel): These formats are kind of misleading with DDS textures, for them we look at them just to know if it's sRGB or not.
	[RT_MaterialTextureSlot_Albedo]    = RT_TextureFormat_RGBA8_SRGB,
	[RT_MaterialTextureSlot_Normal]    = RT_TextureFormat_RGBA8,
	[RT_MaterialTextureSlot_Metalness] = RT_TextureFormat_R8,
	[RT_MaterialTextureSlot_Roughness] = RT_TextureFormat_R8,
	[RT_MaterialTextureSlot_Emissive]  = RT_TextureFormat_RGBA8_SRGB, // TODO(daniel): Double check emissive textures should be sRGB encoded.
};

char *g_rt_texture_slot_names[RT_MaterialTextureSlot_COUNT] =
{
	[RT_MaterialTextureSlot_Albedo]    = "basecolor",
	[RT_MaterialTextureSlot_Normal]    = "normal",
	[RT_MaterialTextureSlot_Metalness] = "metalness",
	[RT_MaterialTextureSlot_Roughness] = "roughness",
	[RT_MaterialTextureSlot_Emissive]  = "emissive",
};

RT_Material				g_rt_materials				[RT_MAX_TEXTURES];
RT_MaterialPaths		g_rt_material_paths			[RT_MAX_TEXTURES];
RT_MaterialPathsExist	g_rt_material_paths_exist	[RT_MAX_TEXTURES];
RT_Material				g_rt_materials_default		[RT_MAX_TEXTURES];
RT_MaterialPaths		g_rt_material_paths_default	[RT_MAX_TEXTURES];

static int g_rt_last_texture_update_time = 0;

// ------------------------------------------------------------------
// Texture packs: every folder inside assets/textures/ is a pack. The loose files in
// assets/textures/ are the Original set the game ships with and are never replaced.
// With a pack selected, each texture and .material is taken from
// assets/textures/<pack>/ when the pack has it, and from Original otherwise.

static char g_rt_texture_pack[RT_TEXTURE_PACK_NAME_MAX]; // "" = Original only
static bool g_rt_materials_initialized = false;

// File index: the file names in assets/textures/ and in the selected pack folder, listed once
// (one directory read each) and kept in a hash set, so existence checks don't open files.
// Paths in any other folder still go through fopen. Rebuilt by RT_FileIndexRebuild().
static char   **g_fi_slots;
static uint32_t g_fi_cap;
static char     g_fi_pack_dir[RT_TEXTURE_PACK_NAME_MAX + 24];  // "assets/textures/<pack>" lowercase, "" = none
static bool     g_fi_valid;

static uint32_t RT_FiHash(const char *s)
{
	uint32_t h = 2166136261u;
	for (; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

static void RT_FiLower(char *dst, size_t size, const char *src)
{
	size_t i = 0;
	for (; src[i] && i + 1 < size; i++)
	{
		char c = src[i] == '\\' ? '/' : src[i];
		dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
	}
	dst[i] = 0;
}

static void RT_FiInsert(const char *key)
{
	uint32_t i = RT_FiHash(key) & (g_fi_cap - 1);
	while (g_fi_slots[i])
	{
		if (!strcmp(g_fi_slots[i], key))
			return;
		i = (i + 1) & (g_fi_cap - 1);
	}
	g_fi_slots[i] = _strdup(key);
}

static int RT_FiAddDir(const char *dir, bool insert)
{
	char pattern[300], key[300];
	int count = 0;
	struct _finddata_t fd;
	snprintf(pattern, sizeof(pattern), "%s/*", dir);
	intptr_t find = _findfirst(pattern, &fd);
	if (find == -1)
		return 0;
	do
	{
		if (fd.attrib & _A_SUBDIR)
			continue;
		count++;
		if (insert)
		{
			char full[300];
			snprintf(full, sizeof(full), "%s/%s", dir, fd.name);
			RT_FiLower(key, sizeof(key), full);
			RT_FiInsert(key);
		}
	} while (_findnext(find, &fd) == 0);
	_findclose(find);
	return count;
}

static void RT_FileIndexRebuild(void)
{
	if (g_fi_slots)
	{
		for (uint32_t i = 0; i < g_fi_cap; i++)
			free(g_fi_slots[i]);
		free(g_fi_slots);
		g_fi_slots = NULL;
	}
	g_fi_valid = false;
	char pack_dir[RT_TEXTURE_PACK_NAME_MAX + 24] = "";
	if (g_rt_texture_pack[0])
		snprintf(pack_dir, sizeof(pack_dir), "assets/textures/%s", g_rt_texture_pack);
	int n = RT_FiAddDir("assets/textures", false) + (pack_dir[0] ? RT_FiAddDir(pack_dir, false) : 0);
	g_fi_cap = 1024;
	while (g_fi_cap < (uint32_t)n * 2 + 16)
		g_fi_cap *= 2;
	g_fi_slots = calloc(g_fi_cap, sizeof(char *));
	if (!g_fi_slots)
		return;  // no index: everything falls back to fopen
	RT_FiAddDir("assets/textures", true);
	if (pack_dir[0])
		RT_FiAddDir(pack_dir, true);
	RT_FiLower(g_fi_pack_dir, sizeof(g_fi_pack_dir), pack_dir);
	g_fi_valid = true;
}

static bool RT_FileExists(const char *path)
{
	if (g_fi_valid)
	{
		char key[300];
		RT_FiLower(key, sizeof(key), path);
		char *slash = strrchr(key, '/');
		if (slash)
		{
			*slash = 0;
			bool indexed = !strcmp(key, "assets/textures") || (g_fi_pack_dir[0] && !strcmp(key, g_fi_pack_dir));
			*slash = '/';
			if (indexed)
			{
				uint32_t i = RT_FiHash(key) & (g_fi_cap - 1);
				while (g_fi_slots[i])
				{
					if (!strcmp(g_fi_slots[i], key))
						return true;
					i = (i + 1) & (g_fi_cap - 1);
				}
				return false;
			}
		}
	}
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	fclose(f);
	return true;
}

char *RT_TexturePath(RT_Arena *arena, const char *rel)
{
	if (g_rt_texture_pack[0])
	{
		char *pack_path = RT_ArenaPrintF(arena, "assets/textures/%s/%s", g_rt_texture_pack, rel);
		if (RT_FileExists(pack_path))
			return pack_path;
	}
	return RT_ArenaPrintF(arena, "assets/textures/%s", rel);
}

const char *RT_GetTexturePack(void)
{
	return g_rt_texture_pack;
}

static int RT_ComparePackNames(const void *a, const void *b)
{
	return _stricmp((const char *)a, (const char *)b);
}

int RT_ListTexturePacks(char names[][RT_TEXTURE_PACK_NAME_MAX], int max)
{
	int count = 0;
	struct _finddata_t fd;
	intptr_t find = _findfirst("assets/textures/*", &fd);
	if (find == -1)
		return 0;
	do
	{
		if (!(fd.attrib & _A_SUBDIR) || fd.name[0] == '.')
			continue;
		if (!_stricmp(fd.name, "noise")) // the renderer's own noise textures, not a pack
			continue;
		if (strlen(fd.name) >= RT_TEXTURE_PACK_NAME_MAX)
			continue;
		if (count < max)
			snprintf(names[count++], RT_TEXTURE_PACK_NAME_MAX, "%s", fd.name);
	} while (_findnext(find, &fd) == 0);
	_findclose(find);
	qsort(names, count, RT_TEXTURE_PACK_NAME_MAX, RT_ComparePackNames);
	return count;
}

static void RT_ApplyMaterialFile(const char *material_file, RT_Material *material, RT_MaterialPaths *paths, bool *has_roughness, bool *has_metalness);

static void RT_ParseMaterialDefinitionFile(int bm_index, RT_Material *material, RT_MaterialPaths *paths, 
										   // NOTE(daniel): These are dumb, but I have to set metalness/roughness to 1 by default
										   // if there exists a metalness/roughness map, but if the file changed the metalness/roughness
										   // factor then I don't want to override it...
										   bool *default_metalness, 
										   bool *default_roughness) 
{
	if (default_metalness) *default_metalness = true;
	if (default_roughness) *default_roughness = true;

	RT_ArenaMemoryScope(&g_thread_arena)
	{
		char bitmap_name[13];
		piggy_get_bitmap_name(bm_index, bitmap_name);

		// NOTE(daniel): Substance Designer does not like hashtags in names and
		// turns them into underscores.
		for (char *c = bitmap_name; *c; c++)
		{
			if (*c == '#')
			{
				*c = '_';
			}
		}

		// ------------------------------------------------------------------
		// - IMPORTANT ------------------------------------------------------
		// ------------------------------------------------------------------

		// Don't initialize any defaults for the material or material paths
		// in this function. Don't do it, I tell you! Just things read from
		// the material definition file!!

		// The flags below come only from .material files; clear them so the layers
		// decide them (a key missing from every layer means off, as before).
		material->flags &= ~(RT_MaterialFlag_BlackbodyRadiator | RT_MaterialFlag_NoCastingShadow |
		                     RT_MaterialFlag_Light | RT_MaterialFlag_Fsr2ReactiveMask);

		bool has_roughness = false, has_metalness = false;

		// Original first, then the selected pack on top of it.
		RT_ApplyMaterialFile(RT_ArenaPrintF(&g_thread_arena, "assets/textures/%s.material", bitmap_name),
		                     material, paths, &has_roughness, &has_metalness);
		if (g_rt_texture_pack[0])
			RT_ApplyMaterialFile(RT_ArenaPrintF(&g_thread_arena, "assets/textures/%s/%s.material", g_rt_texture_pack, bitmap_name),
			                     material, paths, &has_roughness, &has_metalness);

		if (default_roughness) *default_roughness = !has_roughness;
		if (default_metalness) *default_metalness = !has_metalness;

		// Animated cloak and invulnerability sprites change substantially every
		// frame. Mark them reactive so FSR does not treat their stippled/emissive
		// pixels as stable history.
		if (!strncmp(bitmap_name, "invuln_", 7) || !strncmp(bitmap_name, "cloak_", 6))
		{
			material->flags |= RT_MaterialFlag_Fsr2ReactiveMask;
		}
	}
}

// Applies one .material file on top of what is already in material/paths. Only keys
// present in the file change anything, and a blank texture path never replaces one below.
static void RT_ApplyMaterialFile(const char *material_file, RT_Material *material, RT_MaterialPaths *paths, bool *has_roughness, bool *has_metalness)
{
	if (!RT_FileExists(material_file))
		return;

	RT_Config cfg;
	RT_InitializeConfig(&cfg, &g_thread_arena);

	if (!RT_DeserializeConfigFromFile(&cfg, (char *)material_file))
		return;

	static const char *const texture_keys[RT_MaterialTextureSlot_COUNT] =
	{
		[RT_MaterialTextureSlot_Albedo]    = "albedo_texture",
		[RT_MaterialTextureSlot_Normal]    = "normal_texture",
		[RT_MaterialTextureSlot_Metalness] = "metalness_texture",
		[RT_MaterialTextureSlot_Roughness] = "roughness_texture",
		[RT_MaterialTextureSlot_Emissive]  = "emissive_texture",
	};
	for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
	{
		RT_String string;
		if (RT_ConfigReadString(&cfg, RT_StringFromCString(texture_keys[i]), &string) && string.count > 0)
			RT_CopyStringToBufferNullTerm(string, sizeof(paths->textures[i]), paths->textures[i]);
	}

	if (RT_ConfigReadFloat(&cfg, RT_StringLiteral("roughness"), &material->roughness)) *has_roughness = true;
	if (RT_ConfigReadFloat(&cfg, RT_StringLiteral("metalness"), &material->metalness)) *has_metalness = true;
	RT_ConfigReadVec3(&cfg, RT_StringLiteral("emissive_color"), &material->emissive_color);
	RT_ConfigReadFloat(&cfg, RT_StringLiteral("emissive_strength"), &material->emissive_strength);

	int value;
	if (RT_ConfigReadInt(&cfg, RT_StringLiteral("blackbody"), &value))
		material->flags = RT_SET_FLAG(material->flags, RT_MaterialFlag_BlackbodyRadiator, value);
	if (RT_ConfigReadInt(&cfg, RT_StringLiteral("no_casting_shadow"), &value))
		material->flags = RT_SET_FLAG(material->flags, RT_MaterialFlag_NoCastingShadow, value);
	if (RT_ConfigReadInt(&cfg, RT_StringLiteral("is_light"), &value))
		material->flags = RT_SET_FLAG(material->flags, RT_MaterialFlag_Light, value);
	if (RT_ConfigReadInt(&cfg, RT_StringLiteral("fsr2_reactive_mask"), &value))
		material->flags = RT_SET_FLAG(material->flags, RT_MaterialFlag_Fsr2ReactiveMask, value);
	if (RT_ConfigReadInt(&cfg, RT_StringLiteral("flicker"), &value))
		material->flags = RT_SET_FLAG(material->flags, RT_MaterialFlag_Flicker, value);
}

static void RT_VerifyMaterialTexturesFromPaths(uint16_t bm_index, RT_MaterialPaths* paths, RT_MaterialPathsExist* paths_exist, uint32_t load_mask)
{
	for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
	{
		if (load_mask & RT_BITN(i))
		{
			// first see if compressed dds version of the file exists
			RT_ArenaMemoryScope(&g_thread_arena)
			{
				char* dds_file = RT_TexturePath(&g_thread_arena, RT_ArenaPrintF(&g_thread_arena, "%s.dds", paths->textures[i]));

				if (RT_FileExists(dds_file))
					paths_exist->textures[i] = true;
			}

			if (!paths_exist->textures[i]) // dds file not found try png
			{
				RT_ArenaMemoryScope(&g_thread_arena)
				{
					char* file = RT_TexturePath(&g_thread_arena, RT_ArenaPrintF(&g_thread_arena, "%s.png", paths->textures[i]));

					if (RT_FileExists(file))
						paths_exist->textures[i] = true;
				}
			}
		}
	}
}

// ------------------------------------------------------------------
// Parallel texture prefetch (RTtexload.c). RT_SyncMaterialStates lists the materials it is about to
// load; when the loop reaches one, that material and the next few are decoded on all CPU cores at
// once, then RT_LoadMaterialTexturesFromPaths uploads the decoded images instead of decoding them
// one by one. Anything not prefetched (a DDS, a prediction miss) still loads the old way.

#define RT_PREFETCH_MATERIALS 10
static uint16_t  g_pf_list[MAX_BITMAP_FILES];  // predicted materials, in loop order
static int       g_pf_count, g_pf_pos, g_pf_chunk_first = -1, g_pf_chunk_end = -1;
static RT_TexJob g_pf_jobs[RT_PREFETCH_MATERIALS * RT_MaterialTextureSlot_COUNT];
static int       g_pf_njobs;
static double    g_pf_decode_ms;
static int       g_pf_images;
static int       g_pf_jobs_total, g_pf_jobs_ok, g_serial_png, g_serial_dds;

static void RT_PrefetchFreeChunk(void)
{
	for (int j = 0; j < g_pf_njobs; j++)
		RT_TexFreeJob(&g_pf_jobs[j]);
	g_pf_njobs = 0;
	g_pf_chunk_first = g_pf_chunk_end = -1;
}

// Same file RT_LoadMaterialTexturesFromPaths would read for this slot, or false if it would use
// a DDS (left to the serial path) or has no texture name.
static bool RT_PrefetchPngPath(RT_MaterialPaths *paths, int slot, char *out, size_t out_size)
{
	const char *rel = paths->textures[slot];
	if (!rel[0] || strstr(rel, ".dds"))
		return false;
	bool result = false;
	RT_ArenaMemoryScope(&g_thread_arena)
	{
		// a DDS wins in the loader: leave those to the serial path
		bool has_dds = !strstr(rel, ".png") &&
			RT_FileExists(RT_TexturePath(&g_thread_arena, RT_ArenaPrintF(&g_thread_arena, "%s.dds", rel)));
		if (!has_dds)
		{
			char *png = strstr(rel, ".png") ? RT_TexturePath(&g_thread_arena, rel)
			                                : RT_TexturePath(&g_thread_arena, RT_ArenaPrintF(&g_thread_arena, "%s.png", rel));
			// a missing file stays a job with an empty path: the loader then knows there is nothing to load
			snprintf(out, out_size, "%s", RT_FileExists(png) ? png : "");
			result = true;
		}
	}
	return result;
}

static void RT_PrefetchFor(uint16_t bm_index)
{
	while (g_pf_pos < g_pf_count && g_pf_list[g_pf_pos] < bm_index)
		g_pf_pos++;
	if (g_pf_pos >= g_pf_count || g_pf_list[g_pf_pos] != bm_index)
		return;  // not predicted: loads serially
	if (g_pf_pos >= g_pf_chunk_first && g_pf_pos < g_pf_chunk_end)
		return;  // already decoded
	RT_PrefetchFreeChunk();
	g_pf_chunk_first = g_pf_pos;
	g_pf_chunk_end = RT_MIN(g_pf_pos + RT_PREFETCH_MATERIALS, g_pf_count);
	for (int k = g_pf_chunk_first; k < g_pf_chunk_end; k++)
	{
		uint16_t bm = g_pf_list[k];
		for (int slot = 0; slot < RT_MaterialTextureSlot_COUNT; slot++)
		{
			RT_TexJob *job = &g_pf_jobs[g_pf_njobs];
			memset(job, 0, sizeof(*job));
			if (!RT_PrefetchPngPath(&g_rt_material_paths[bm], slot, job->path, sizeof(job->path)))
				continue;
			RT_TextureFormat format = g_rt_material_texture_slot_formats[slot];
			job->bm_index = bm;
			job->slot = (unsigned char)slot;
			job->srgb = format == RT_TextureFormat_RGBA8_SRGB;
			job->bpp = g_rt_texture_format_bpp[format];
			job->premultiply = slot == RT_MaterialTextureSlot_Emissive;
			g_pf_njobs++;
		}
	}
	double t0 = RT_TexNowMs();
	RT_TexDecodeJobs(g_pf_jobs, g_pf_njobs);
	g_pf_jobs_total += g_pf_njobs;
	for (int j = 0; j < g_pf_njobs; j++)
		if (g_pf_jobs[j].image.pixels) g_pf_jobs_ok++;
	g_pf_decode_ms += RT_TexNowMs() - t0;
	RT_TexShowProgress(g_pf_chunk_end, g_pf_count);
}

// The prefetched image for this slot, if any (pixels may be NULL: the file was missing).
static bool RT_PrefetchTake(uint16_t bm_index, int slot, RT_Image *out)
{
	for (int j = 0; j < g_pf_njobs; j++)
	{
		RT_TexJob *job = &g_pf_jobs[j];
		if (job->bm_index == bm_index && job->slot == slot && !job->taken)
		{
			*out = job->image;
			job->taken = true;  // the caller frees the pixels
			return true;
		}
	}
	return false;
}

static int RT_LoadMaterialTexturesFromPaths(uint16_t bm_index, RT_Material *material, RT_MaterialPaths *paths, uint32_t load_mask)
{
	// TODO(daniel): Free existing textures if they're being overwritten.
	// TODO(daniel): Handle original game bitmaps in here as well.

	int textures_reloaded = 0;

	for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
	{
		if (load_mask & RT_BITN(i))
		{
			// first try loading the compressed dds version of the file if it exists
			bool dds_loaded = false, png_loaded = false;
			RT_Image prefetched = {0};
			bool have_prefetched = RT_PrefetchTake(bm_index, (int)i, &prefetched);
			if (have_prefetched)
			{
				// decoded in parallel already (no DDS for this slot)
				if (prefetched.pixels)
				{
					png_loaded = true;
					RT_ArenaMemoryScope(&g_thread_arena)
					{
						material->textures[i] = RT_UploadTexture(&(RT_UploadTextureParams) {
							.image = prefetched,
							.name  = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:%s (source: %s)", bm_index, g_rt_texture_slot_names[i], paths->textures[i]),
						});
					}
					free(prefetched.pixels);
					textures_reloaded += 1;
					g_pf_images += 1;
				}
			}
			else
			RT_ArenaMemoryScope(&g_thread_arena)
			{
				RT_TextureFormat format = g_rt_material_texture_slot_formats[i];
				bool is_srgb = (format == RT_TextureFormat_RGBA8_SRGB);

				char* dds_file = NULL;

				// check for dds extension to already be part of texture path.
				if (strstr(paths->textures[i], ".dds") || strstr(paths->textures[i], ".png"))
				{
					dds_file = RT_TexturePath(&g_thread_arena, paths->textures[i]);
				}
				else
				{
					dds_file = RT_TexturePath(&g_thread_arena, RT_ArenaPrintF(&g_thread_arena, "%s.dds", paths->textures[i]));
				}

				// TODO(daniel): It's dumb that RT_ArenaPrintF doesn't return an RT_String
				RT_Image image = RT_LoadDDSFromDisk(&g_thread_arena, RT_StringFromCString(dds_file));

				if (is_srgb)
				{
					image.format = RT_TextureFormatToSRGB(image.format);
				}

				if (image.pixels)
				{
					dds_loaded = true;
					g_serial_dds++;

					material->textures[i] = RT_UploadTexture(&(RT_UploadTextureParams) {
						.image = image,
						.name  = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:%s (source: %s)", bm_index, g_rt_texture_slot_names[i], dds_file),
					});

					textures_reloaded += 1;
				}
			}

			if (!have_prefetched && !dds_loaded && paths->textures[i][0]) // dds file not loaded try png
			{
				RT_ArenaMemoryScope(&g_thread_arena)
				{
					char* file = NULL;

					// check for png extension to already be part of texture path.
					if (strstr(paths->textures[i], ".png"))
					{
						file = RT_TexturePath(&g_thread_arena, paths->textures[i]);
					}
					else
					{
						file = RT_TexturePath(&g_thread_arena, RT_ArenaPrintF(&g_thread_arena, "%s.png", paths->textures[i]));
					}

					RT_TextureFormat format = g_rt_material_texture_slot_formats[i];

					bool is_srgb = format == RT_TextureFormat_RGBA8_SRGB;
					int  bpp     = g_rt_texture_format_bpp[format];

					RT_Image image = RT_LoadImageFromDisk(&g_thread_arena, file, bpp, is_srgb);

					// NOTE(daniel): Mildly sketchy code, that format check is checking it's an uncompressed format.
					if (i == RT_MaterialTextureSlot_Emissive && image.format == format)
					{
						// Premultiply emissive by alpha to avoid white transparent backgrounds from showing...

						uint32_t* at = (uint32_t*)image.pixels;
						for (size_t i = 0; i < image.width * image.height; i++)
						{
							RT_Vec4 color = RT_UnpackRGBA(*at);
							color.xyz = RT_Vec3Muls(color.xyz, color.w);
							*at++ = RT_PackRGBA(color);
						}
					}

					if (image.pixels)
					{
						png_loaded = true;
						g_serial_png++;

						material->textures[i] = RT_UploadTexture(&(RT_UploadTextureParams) {
							.image = image,
							.name  = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:%s (source: %s)", bm_index, g_rt_texture_slot_names[i], file),
						});

						textures_reloaded += 1;
					}
				}
			}
			if (i == RT_MaterialTextureSlot_Albedo && (dds_loaded || png_loaded))
				material->flags &= ~RT_MaterialFlag_GameBitmap;
		}
	}

	return textures_reloaded;
}

void RT_InitAllBitmaps(void) 
{
	// This function creates all materials for all GameBitmaps. It has no insight into
	// the indirection of the Textures / ObjBitmaps / ObjBitmapPtrs arrays.
	// - Daniel 01/03/2023

	double init_t0 = RT_TexNowMs();
	remove("texload.log");  // texture load timings: a fresh file each launch
	// The pack picked in Graphics > Use Custom Textures (descent.cfg), layered over Original.
	snprintf(g_rt_texture_pack, sizeof(g_rt_texture_pack), "%s", GameCfg.UseCustomTextures ? GameCfg.TexturePack : "");
	con_printf(CON_NORMAL, "Texture pack: %s\n", g_rt_texture_pack[0] ? g_rt_texture_pack : "Original only");
	RT_FileIndexRebuild();

	// define a list of textures that always need to be loaded (sprites for example that can spawn at anytime)
	char texture_always_load_list[][13] = //{"none"};
	{
		"blob01#0","blob01#1","blob01#2","blob01#3","blob01#4",
		"blob02#0","blob02#1","blob02#2","blob02#3","blob02#4",
		"blob03#0","blob03#1","blob03#2","blob03#3","blob03#4",
		"blown01","blown02","blown03","blown04","blown05","blown06","blown07",
		"cloak#0","cloak#1","cloak#2","cloak#3","cloak#4","cloak#5","cloak#6","cloak#7","cloak#8","cloak#9","cloak#10","cloak#11","cloak#12","cloak#13","cloak#14","cloak#15",
		"cmissil1#0","cmissil1#1","cmissil1#2","cmissil1#3","cmissil1#4","cmissil1#5","cmissil1#6","cmissil1#7","cmissil1#8","cmissil1#9","cmissil1#10","cmissil1#11","cmissil1#12","cmissil1#13","cmissil1#14",
		"cmissil2#0","cmissil2#1","cmissil2#2","cmissil2#3","cmissil2#4","cmissil2#5","cmissil2#6","cmissil2#7","cmissil2#8","cmissil2#9","cmissil2#10","cmissil2#11","cmissil2#12","cmissil2#13","cmissil2#14",
		"exp03#0","exp03#1","exp03#2","exp03#3","exp03#4",
		"exp06#0","exp06#1","exp06#2","exp06#3","exp06#4","exp06#5","exp06#6","exp06#7","exp06#8","exp06#9","exp06#10","exp06#11",
		"exp09#0","exp09#1","exp09#2","exp09#3","exp09#4",
		"exp10#0","exp10#1","exp10#2","exp10#3","exp10#4",
		"exp11#0","exp11#1","exp11#2","exp11#3","exp11#4",
		"exp13#0","exp13#1","exp13#2","exp13#3","exp13#4","exp13#5","exp13#6","exp13#7","exp13#8","exp13#9","exp13#10","exp13#11","exp13#12","exp13#13","exp13#14","exp13#15","exp13#16",
		"exp15#0","exp15#1","exp15#2","exp15#3","exp15#4","exp15#5","exp15#6","exp15#7","exp15#8","exp15#9","exp15#10","exp15#11","exp15#12","exp15#13","exp15#14","exp15#15","exp15#16",
		"exp17#0","exp17#1","exp17#2","exp17#3","exp17#4","exp17#5","exp17#6","exp17#7","exp17#8","exp17#9","exp17#10","exp17#11","exp17#12","exp17#13","exp17#14","exp17#15","exp17#16",
		"exp18#0","exp18#1","exp18#2","exp18#3","exp18#4","exp18#5","exp18#6","exp18#7","exp18#8",
		"exp19#0","exp19#1","exp19#2","exp19#3","exp19#4","exp19#5","exp19#6","exp19#7","exp19#8","exp19#9","exp19#10",
		"exp20#0","exp20#1","exp20#2","exp20#3","exp20#4","exp20#5","exp20#6","exp20#7","exp20#8","exp20#9",
		"exp21#0","exp21#1","exp21#2","exp21#3","exp21#4","exp21#5","exp21#6","exp21#7","exp21#8","exp21#9","exp21#10","exp21#11","exp21#12",
		"exp22#0","exp22#1","exp22#2","exp22#3","exp22#4","exp22#5","exp22#6","exp22#7","exp22#8","exp22#9",
		"eye01#0","eye01#1","eye01#2","eye01#3","eye01#4","eye01#5",
		"eye02#0","eye02#1","eye02#2","eye02#3","eye02#4","eye02#5","eye02#6","eye02#7","eye02#8","eye02#9","eye02#10",
		"eye03#0","eye03#1","eye03#2","eye03#3","eye03#4","eye03#5","eye03#6","eye03#7","eye03#8","eye03#9",
		"fusion#0","fusion#1","fusion#2","fusion#3","fusion#4","fusion#5","fusion#6","fusion#7","fusion#8","fusion#9","fusion#10","fusion#11","fusion#12","fusion#13","fusion#14",
		"gauge01#0","gauge01#1","gauge01#2","gauge01#3","gauge01#4","gauge01#5","gauge01#6","gauge01#7","gauge01#8","gauge01#9","gauge01#10","gauge01#11","gauge01#12","gauge01#13","gauge01#14","gauge01#15","gauge01#16","gauge01#17","gauge01#18","gauge01#19",
		"gauge02#0","gauge02#1","gauge02#2","gauge02#3","gauge02#4",
		"gauge03","gauge04","gauge05",
		"gauge06#0","gauge06#1","gauge06#2","gauge06#3","gauge06#4","gauge06#5","gauge06#6","gauge06#7",
		"gauge07","gauge08","gauge09","gauge10","gauge11","gauge12","gauge13","gauge14","gauge15","gauge16","gauge17",
		"gauge18#0","gauge18#1","gauge18#2",
		"hmissil1#0","hmissil1#1","hmissil1#2","hmissil1#3","hmissil1#4","hmissil1#5","hmissil1#6","hmissil1#7","hmissil1#8","hmissil1#9","hmissil1#10","hmissil1#11","hmissil1#12","hmissil1#13","hmissil1#14",
		"hmissil2#0","hmissil2#1","hmissil2#2","hmissil2#3","hmissil2#4","hmissil2#5","hmissil2#6","hmissil2#7","hmissil2#8","hmissil2#9","hmissil2#10","hmissil2#11","hmissil2#12","hmissil2#13","hmissil2#14",
		"hostage#0","hostage#1","hostage#2","hostage#3","hostage#4","hostage#5","hostage#6","hostage#7",
		"invuln#0","invuln#1","invuln#2","invuln#3","invuln#4","invuln#5","invuln#6","invuln#7","invuln#8","invuln#9","invuln#10","invuln#11","invuln#12","invuln#13","invuln#14","invuln#15",
		"key01#0","key01#1","key01#2","key01#3","key01#4","key01#5","key01#6","key01#7","key01#8","key01#9","key01#10","key01#11","key01#12","key01#13","key01#14",
		"key02#0","key02#1","key02#2","key02#3","key02#4","key02#5","key02#6","key02#7","key02#8","key02#9","key02#10","key02#11","key02#12","key02#13","key02#14",
		"key03#0","key03#1","key03#2","key03#3","key03#4","key03#5","key03#6","key03#7","key03#8","key03#9","key03#10","key03#11","key03#12","key03#13","key03#14",
		"laser#0","laser#1","laser#2","laser#3","laser#4","laser#5","laser#6","laser#7","laser#8","laser#9","laser#10","laser#11","laser#12","laser#13","laser#14",
		"life01#0","life01#1","life01#2","life01#3","life01#4","life01#5","life01#6","life01#7","life01#8","life01#9","life01#10","life01#11","life01#12","life01#13","life01#14",
		"lives",
		"misc17#0","misc17#1","misc17#2","misc17#3","misc17#4","misc17#5","misc17#6","misc17#7","misc17#8","misc17#9","misc17#10","misc17#11","misc17#12","misc17#13","misc17#14","misc17#15",
		"misc060b#0","misc060b#1","misc060b#2","misc060d#0","misc060d#1","misc060d#2",
		"misc061b#0","misc061b#1","misc061b#2","misc061d#0","misc061d#1","misc061d#2",
		"misc062b#0","misc062b#1","misc062b#2","misc062d#0","misc062d#1","misc062d#2",
		"misc065b#0","misc065b#1","misc065b#2","misc065d#0","misc065d#1","misc065d#2",
		"misc066b#0","misc066b#1","misc066b#2","misc066d#0","misc066d#1","misc066d#2","misc066d#3",
		"misc068b#0","misc068b#1","misc068b#2","misc068b#3","misc068d#0","misc068d#1","misc068d#2","misc068d#3","misc068d#4","misc068d#5","misc068d#6","misc068d#7","misc068d#8","misc068d#9",
		"missile",
		"mmissile#0","mmissile#1","mmissile#2","mmissile#3","mmissile#4","mmissile#5","mmissile#6","mmissile#7","mmissile#8","mmissile#9","mmissile#10","mmissile#11","mmissile#12","mmissile#13","mmissile#14",
		"mtrl01#0","mtrl01#1","mtrl01#2","mtrl01#3","mtrl01#4","mtrl01#5","mtrl01#6","mtrl01#7","mtrl01#8","mtrl01#9","mtrl01#10","mtrl01#11","mtrl01#12","mtrl01#13","mtrl01#14","mtrl01#15","mtrl01#16","mtrl01#17",
		"mtrl02#0","mtrl02#1","mtrl01#2","mtrl02#3","mtrl02#4","mtrl02#5","mtrl02#6","mtrl02#7","mtrl02#8","mtrl02#9","mtrl02#10","mtrl02#11",
		"mtrl03#0","mtrl03#1","mtrl03#2","mtrl03#3","mtrl03#4","mtrl03#5","mtrl03#6","mtrl03#7","mtrl03#8",
		"muzl02#0","muzl02#1","muzl02#2",
		"muzl03#0","muzl03#1","muzl03#2",
		"muzl05#0","muzl05#1","muzl05#2",
		"muzl06#0","muzl06#1","muzl06#2",
		"pbomb#0","pbomb#1","pbomb#2","pbomb#3","pbomb#4","pbomb#5","pbomb#6","pbomb#7","pbomb#8","pbomb#9",
		"pbombs#0","pbombs#1","pbombs#2","pbombs#3","pbombs#4","pbombs#5","pbombs#6","pbombs#7","pbombs#8","pbombs#9",
		"plasblob#0","plasblob#1","plasblob#2","plasblob#3","plasblob#4","plasblob#5",
		"plasma#0","plasma#1","plasma#2","plasma#3","plasma#4","plasma#5","plasma#6","plasma#7","plasma#8","plasma#9","plasma#10","plasma#11","plasma#12","plasma#13","plasma#14",
		"pwr01#0","pwr01#1","pwr01#2","pwr01#3","pwr01#4","pwr01#5","pwr01#6","pwr01#7","pwr01#8","pwr01#9","pwr01#10","pwr01#11","pwr01#12","pwr01#13","pwr01#14",
		"pwr02#0","pwr02#1","pwr02#2","pwr02#3","pwr02#4","pwr02#5","pwr02#6","pwr02#7",
		"quad#0","quad#1","quad#2","quad#3","quad#4","quad#5","quad#6","quad#7","quad#8","quad#9","quad#10","quad#11","quad#12","quad#13","quad#14",
		"rbot006","rbot007","rbot008","rbot009","rbot010","rbot011","rbot012","rbot018","rbot019","rbot020","rbot021",
		"rbot031","rbot032","rbot035","rbot036","rbot037","rbot042","rbot044","rbot045","rbot046","rbot047","rbot048",
		"rbot049","rbot051","rbot052","rbot053","rbot054","rbot055","rbot056","rbot057","rbot058","rbot059","rbot060",
		"rbot061","rbot062","rbot063","rbot064","rbot065",
		"rmap01#0","rmap01#1","rmap01#2","rmap01#3","rmap01#4","rmap01#5","rmap01#6","rmap01#7",
		"rmap02#0","rmap02#1","rmap02#2",
		"rmap03#0","rmap03",
		"rmap04#0","rmap04#1","rmap04#2","rmap04#3","rmap04#4",
		"sbenergy","sbkb_off","sbkb_on","sbkr_off","sbkr_on","sbky_off","sbky_on",
		"ship1-1","ship1-2","ship1-3","ship1-4","ship1-5",
		"ship2-4","ship2-5",
		"ship3-4","ship3-5",
		"ship4-4","ship4-5",
		"ship5-4","ship5-5",
		"ship6-4","ship6-5",
		"ship7-4","ship7-5",
		"ship8-4","ship8-5",
		"smissile#0","smissile#1","smissile#2","smissile#3","smissile#4","smissile#5","smissile#6","smissile#7","smissile#8","smissile#9","smissile#10","smissile#11","smissile#12","smissile#13","smissile#14",
		"spark01#0","spark01#1","spark01#2","spark01#3","spark01#4",
		"spark02#0","spark02#1","spark02#2","spark02#3","spark02#4",
		"spark03#0","spark03#1","spark03#2","spark03#3","spark03#4",
		"spark04#0","spark04#1","spark04#2","spark04#3","spark04#4",
		"spark05#0","spark05#1","spark05#2","spark05#3","spark05#4",
		"sprdblob",
		"spread#0","spread#1","spread#2","spread#3","spread#4","spread#5","spread#6","spread#7","spread#8","spread#9","spread#10","spread#11","spread#12","spread#13","spread#14",
		"targ01#0","targ01#1",
		"targ02#0","targ02#1","targ02#2",
		"targ03#0","targ03#1","targ03#2","targ03#3","targ03#4",
		"targ04#0","targ04#1",
		"targ05#0","targ05#1","targ05#2",
		"targ06#0","targ06#1","targ06#2","targ06#3","targ06#4",
		"vammo#0","vammo#1","vammo#2","vammo#3","vammo#4","vammo#5","vammo#6","vammo#7","vammo#8","vammo#9","vammo#10","vammo#11","vammo#12","vammo#13","vammo#14",
		"vulcan#0","vulcan#1","vulcan#2","vulcan#3","vulcan#4","vulcan#5","vulcan#6","vulcan#7","vulcan#8","vulcan#9","vulcan#10","vulcan#11","vulcan#12","vulcan#13","vulcan#14",
	};

	//printf("Found %d Always Load Textures\n", (int)RT_ARRAY_COUNT(texture_always_load_list));

	// mark all the always load materials
	for (int i = 0; i < RT_ARRAY_COUNT(texture_always_load_list); i++)
	{
		bitmap_index game_texture = piggy_find_bitmap(texture_always_load_list[i]);
		if (game_texture.index > 0) 
		{
			g_rt_materials[game_texture.index].always_load_texture = true;
		}
		else
		{
			printf("Always Load Texture Not Found in Bitmap List: %s\n", texture_always_load_list[i]);
		}
	}
	
	for (uint16_t bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
	{
		grs_bitmap *bitmap = &GameBitmaps[bm_index];

		if (bitmap->bm_w == 0 ||
			bitmap->bm_h == 0)
		{
			continue;
		}

		PIGGY_PAGE_IN((bitmap_index){bm_index});

		RT_ArenaMemoryScope(&g_thread_arena)
		{
			if (bitmap->bm_flags & BM_FLAG_RLE)
			{
				bitmap = rle_expand_texture(bitmap);
			}

			char bitmap_name[13];
			piggy_get_bitmap_name(bm_index, bitmap_name);

			// NOTE(daniel): Substance Designer does not like hashtags in names and
			// turns them into underscores.
			for (char *c = bitmap_name; *c; c++)
			{
				if (*c == '#')
				{
					*c = '_';
				}
			}

            // Try to load the material definition
			RT_Material *material = &g_rt_materials[bm_index];
			RT_MaterialPaths *paths = &g_rt_material_paths[bm_index];
			RT_MaterialPathsExist* paths_exist = &g_rt_material_paths_exist[bm_index];

			// ------------------------------------------------------------------
			// Initialize all the defaults
			material->texture_load_state = RT_MaterialTextureLoadState_Unloaded;

			material->metalness = 0.0f;
			material->roughness = strncmp(bitmap_name, "rock", 4) == 0 ? 0.95f : 0.8f;
			material->emissive_color = RT_Vec3FromScalar(1.0f);
			material->emissive_strength = 1.0f;

			if (strstr(bitmap_name, "metl"))
			{
				material->metalness = 1.0f;
				material->roughness = 0.5f;
			}

			snprintf(paths->albedo_texture, sizeof(paths->albedo_texture), "%s_basecolor", bitmap_name);
			snprintf(paths->normal_texture, sizeof(paths->normal_texture), "%s_normal", bitmap_name);
			snprintf(paths->metalness_texture, sizeof(paths->metalness_texture), "%s_metallic", bitmap_name);
			snprintf(paths->roughness_texture, sizeof(paths->roughness_texture), "%s_roughness", bitmap_name);
			snprintf(paths->emissive_texture, sizeof(paths->emissive_texture), "%s_emissive", bitmap_name);

			// ------------------------------------------------------------------

			memcpy(&g_rt_materials_default[bm_index], material, sizeof(*material));
			memcpy(&g_rt_material_paths_default[bm_index], paths, sizeof(*paths));

			bool default_metalness, default_roughness;
            RT_ParseMaterialDefinitionFile(bm_index, material, paths, &default_metalness, &default_roughness);

			RT_VerifyMaterialTexturesFromPaths(bm_index, paths, paths_exist, ~0u);

			if (default_metalness && paths_exist->metalness_texture)
			{
				material->metalness = 1.0f;
				// AND ALSO make note of this quirk for the defaults, where after all that we should store the default
				// metalness and roughness if it was affected by whether or not there was a metal/roughness map:
				g_rt_materials_default[bm_index].metalness = material->metalness;
			}

			if (default_roughness && paths_exist->roughness_texture)
			{
				material->roughness = 1.0f;
				// AND ALSO make note of this quirk for the defaults, where after all that we should store the default
				// metalness and roughness if it was affected by whether or not there was a metal/roughness map:
				g_rt_materials_default[bm_index].roughness = material->roughness;
			}

#if 0
			if (!RT_RESOURCE_HANDLE_VALID(material->albedo_texture))
			{
                uint32_t *pixels = dx12_load_texture_pixel_data(&g_thread_arena, bitmap);

                material->albedo_texture = RT_UploadTexture(&(RT_UploadTextureParams) {
                    .image.width  = bitmap->bm_w,
                    .image.height = bitmap->bm_h,
                    .image.pixels = pixels,
                    .image.format = g_rt_material_texture_slot_formats[RT_MaterialTextureSlot_Albedo],
                    .name         = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:basecolor (original)", bm_index),
                });
				material->flags |= RT_MaterialFlag_GameBitmap;

#ifdef RT_DUMP_GAME_BITMAPS
				{
					const char *png_path = RT_ArenaPrintF(&g_thread_arena, "assets/texture_dump/%s.png", bitmap_name);
					RT_WritePNGToDisk(png_path, bitmap->bm_w, bitmap->bm_h, 4, pixels, 4*bitmap->bm_w);
				}
#endif
			}

			RT_UpdateMaterial(bm_index, material);
#endif
		}

	}
	double init_scan_ms = RT_TexNowMs() - init_t0;
	RT_SyncMaterialStates();
	{
		FILE *tl = fopen("texload.log", "a");
		if (tl)
		{
			fprintf(tl, "startup: material scan %.0f ms, first texture sync %.0f ms\n", init_scan_ms, RT_TexNowMs() - init_t0 - init_scan_ms);
			fclose(tl);
		}
	}

	piggy_bitmap_page_out_all();

	g_rt_last_texture_update_time = time(NULL);
	g_rt_materials_initialized = true;
}

void RT_UpdatePagedIn(void)
{
	for (uint16_t bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
	{
		RT_Material* def = &g_rt_materials[bm_index];
		if (!(GameBitmaps[bm_index].bm_flags & BM_FLAG_PAGED_OUT) &&
			def->texture_load_state_next == RT_MaterialTextureLoadState_Unloaded)
			def->texture_load_state_next = GameBitmaps[bm_index].bm_flags & BM_FLAG_PAGED_OUT ? RT_MaterialTextureLoadState_Unloaded : RT_MaterialTextureLoadState_Loaded;
	}
}

void RT_UpdateAllBitmaps(void) 
{
	for (uint16_t bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
	{
		#if 0
		grs_bitmap *bitmap = &GameBitmaps[bm_index];

		if (bitmap->bm_w == 0 ||
			bitmap->bm_h == 0)
		{
			continue;
		}
		#endif

		RT_Material *material = &g_rt_materials[bm_index];
		if (!(material->flags & RT_MaterialFlag_GameBitmap))
			continue;


		//if (material->texture_load_state == RT_MaterialTextureLoadState_Loaded)
			material->texture_load_state = RT_MaterialTextureLoadState_Obsolete;

		#if 0
		PIGGY_PAGE_IN((bitmap_index){bm_index});


		uint32_t *pixels = dx12_load_texture_pixel_data(&g_thread_arena, bitmap);
		
		#if 0
		RT_UploadTextureData(material->albedo_texture, &(RT_UploadTextureParams) {
				.width  = bitmap->bm_w,
				.height = bitmap->bm_h,
				.pixels = pixels,
				.name   = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:basecolor (original)", bm_index),
				.format = g_rt_material_texture_slot_formats[RT_MaterialTextureSlot_Albedo],
		});
		#else
		RT_ReleaseTexture(material->albedo_texture);
		material->albedo_texture = RT_UploadTexture(&(RT_UploadTextureParams) {
			.image.width = bitmap->bm_w,
				.image.height = bitmap->bm_h,
				.image.pixels = pixels,
				.image.format = g_rt_material_texture_slot_formats[RT_MaterialTextureSlot_Albedo],
				.name = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:basecolor (original)", bm_index)
		});
		#endif

		RT_UpdateMaterial(bm_index, material);
		#endif
	}
	//g_rt_last_texture_update_time = time(NULL);
}

static bool TextureFileIsOutdated(char *name)
{
	RT_ArenaMemoryScope(&g_thread_arena)
	{
		char *path = RT_TexturePath(&g_thread_arena, name);

		PHYSFS_Stat stat;
		if (PHYSFS_stat(path, &stat))
		{
			if (stat.createtime > g_rt_last_texture_update_time || stat.accesstime > g_rt_last_texture_update_time)
				return true;
		}
	}
	// NOTE(daniel): Returns false if file does not exist.
	return false;
}

// Material editor thumbnails: a small (64px) copy of each material's basecolor, so the editor shows
// every texture and not only the ones the current level loaded. Pack first, then the Original root, then
// the original game bitmap. Loaded while the editor shows them (a few ms per frame), freed on pack switch
// and material reload.
static RT_ResourceHandle g_rt_thumbs[MAX_BITMAP_FILES];
static ubyte g_rt_thumb_tried[MAX_BITMAP_FILES];
static double g_rt_thumb_deadline;

void RT_ClearMaterialThumbnails(void)
{
	for (int i = 0; i < MAX_BITMAP_FILES; i++)
	{
		if (RT_RESOURCE_HANDLE_VALID(g_rt_thumbs[i]))
			RT_ReleaseTexture(g_rt_thumbs[i]);
		g_rt_thumbs[i] = RT_RESOURCE_HANDLE_NULL;
		g_rt_thumb_tried[i] = 0;
	}
}

void RT_MaterialThumbnailsFrame(void)
{
	g_rt_thumb_deadline = RT_TexNowMs() + 8.0;
}

static RT_ResourceHandle RT_UploadThumbnail(uint16_t bm_index, const uint32_t *src, uint32_t sw, uint32_t sh)
{
	uint32_t s = 1;
	while (sw / s > 64 || sh / s > 64)
		s *= 2;
	uint32_t w = sw / s ? sw / s : 1, h = sh / s ? sh / s : 1;
	uint32_t *dst = RT_ArenaAllocArray(&g_thread_arena, w * h, uint32_t);
	for (uint32_t y = 0; y < h; y++)
		for (uint32_t x = 0; x < w; x++)
		{
			uint32_t sum[4] = { 0 }, n = 0;
			for (uint32_t yy = y * s; yy < (y + 1) * s && yy < sh; yy++)
				for (uint32_t xx = x * s; xx < (x + 1) * s && xx < sw; xx++, n++)
				{
					uint32_t p = src[yy * sw + xx];
					for (int c = 0; c < 4; c++)
						sum[c] += (p >> (8 * c)) & 0xFF;
				}
			uint32_t o = 0;
			for (int c = 0; c < 4; c++)
				o |= (n ? sum[c] / n : 0) << (8 * c);
			dst[y * w + x] = o;
		}
	return RT_UploadTexture(&(RT_UploadTextureParams) {
		.image.width  = w,
		.image.height = h,
		.image.pixels = dst,
		.image.format = g_rt_material_texture_slot_formats[RT_MaterialTextureSlot_Albedo],
		.name = RT_ArenaPrintF(&g_thread_arena, "Material Editor Thumbnail %hu", bm_index),
	});
}

RT_ResourceHandle RT_GetMaterialThumbnail(uint16_t bm_index, bool load)
{
	RT_Material *material = &g_rt_materials[bm_index];
	if (RT_RESOURCE_HANDLE_VALID(material->albedo_texture) && !(material->flags & RT_MaterialFlag_GameBitmap))
		return material->albedo_texture; // the level has it loaded already
	if (RT_RESOURCE_HANDLE_VALID(g_rt_thumbs[bm_index]) || g_rt_thumb_tried[bm_index] || !load ||
		RT_TexNowMs() > g_rt_thumb_deadline)
		return RT_RESOURCE_HANDLE_VALID(g_rt_thumbs[bm_index]) ? g_rt_thumbs[bm_index] : material->albedo_texture;

	g_rt_thumb_tried[bm_index] = 1;
	RT_ArenaMemoryScope(&g_thread_arena)
	{
		const char *p = g_rt_material_paths[bm_index].albedo_texture;
		RT_Image img = { 0 };
		if (p[0] && !strstr(p, ".dds"))
		{
			char *file = RT_TexturePath(&g_thread_arena, strstr(p, ".png") ? p : RT_ArenaPrintF(&g_thread_arena, "%s.png", p));
			img = RT_LoadImageFromDisk(&g_thread_arena, file, 4, true);
		}
		if (img.pixels && img.width && img.height)
			g_rt_thumbs[bm_index] = RT_UploadThumbnail(bm_index, (const uint32_t *)img.pixels, img.width, img.height);
		else
		{
			grs_bitmap *bitmap = &GameBitmaps[bm_index];
			if (bitmap->bm_w && bitmap->bm_h)
			{
				PIGGY_PAGE_IN((bitmap_index) { bm_index });
				if (bitmap->bm_flags & BM_FLAG_RLE)
					bitmap = rle_expand_texture(bitmap);
				uint32_t *pixels = dx12_load_texture_pixel_data(&g_thread_arena, bitmap);
				if (pixels)
					g_rt_thumbs[bm_index] = RT_UploadThumbnail(bm_index, pixels, bitmap->bm_w, bitmap->bm_h);
			}
		}
	}
	return RT_RESOURCE_HANDLE_VALID(g_rt_thumbs[bm_index]) ? g_rt_thumbs[bm_index] : material->albedo_texture;
}

int RT_ReloadMaterials(void)
{
	RT_ClearMaterialThumbnails(); // basecolors may have changed on disk
	// Function loads bitmaps changed during runtime

	int textures_reloaded = 0;
	RT_FileIndexRebuild();  // new or removed files since the last look

	for (uint16_t bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
	{
		grs_bitmap *bitmap = &GameBitmaps[bm_index];

		if (bitmap->bm_w == 0 ||
			bitmap->bm_h == 0)
		{
			continue;
		}

		char bitmap_name[13];
		piggy_get_bitmap_name(bm_index, bitmap_name);

		char bitmap_file_name[13];
		strcpy(bitmap_file_name, bitmap_name);

		// Fix up the name because substance doesn't like hashtags...
		for (char *c = bitmap_file_name; *c; c++)
		{
			if (*c == '#') *c = '_';
		}

		RT_Material *material = &g_rt_materials[bm_index];
		RT_MaterialPaths *paths = &g_rt_material_paths[bm_index];

		uint32_t needs_reload = 0;

		// TextureFileIsOutdated adds the "assets/textures/" prefix itself.
		char *material_definition_path = RT_ArenaPrintF(&g_thread_arena, "%s.material", bitmap_file_name);
		if (TextureFileIsOutdated(material_definition_path))
		{
			RT_MaterialPaths new_paths = {0};
			RT_ParseMaterialDefinitionFile(bm_index, material, &new_paths, NULL, NULL);

			for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
			{
				// Reload a slot whose texture path changed (this compared for equality before).
				if (strncmp(paths->textures[i], new_paths.textures[i], sizeof(paths->textures[i])) != 0)
				{
					needs_reload |= RT_BITN(i);
				}
			}

			memcpy(paths, &new_paths, sizeof(new_paths));
		}

		for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
		{
			if (!(needs_reload & (1u << i)))
			{
				if (!RT_RESOURCE_HANDLE_VALID(material->textures[i]) || // always try to load textures if there weren't any for this kind
					TextureFileIsOutdated(paths->textures[i]))
				{
					if (RT_RESOURCE_HANDLE_VALID(material->textures[i]))
						RT_ReleaseTexture(material->textures[i]);
					needs_reload |= (1u << i);
				}
			}
		}

		textures_reloaded += RT_LoadMaterialTexturesFromPaths(bm_index, material, paths, needs_reload);
		RT_UpdateMaterial(bm_index, material);
	}

	// Remember what time we last reloaded textures
	// NOTE(daniel): I wanted to double check: Yes, the result of time() should be
	// compatible with PHYSFS's file timestamps. They're good old unix time. It still
	// makes me feel slightly uncomfortable though, I'd prefer to only compare file times
	// provided by PHYSFS so that you know for sure it always works.
	g_rt_last_texture_update_time = time(NULL);

	return textures_reloaded;
}

static int bitmap_is_custom(int bm_index)
{
#ifdef D2
	return Bitmap_replacement_data &&
		(GameBitmaps[bm_index].bm_data >= Bitmap_replacement_data && GameBitmaps[bm_index].bm_data < Bitmap_replacement_data + Bitmap_replacement_size);
#else
	return 0;
#endif
}

void RT_SyncMaterialStates(void) 
{
	int upd = 0;

	ubyte is_obj[MAX_BITMAP_FILES];
	ubyte is_gauge[MAX_BITMAP_FILES];

	memset(is_obj, 0, sizeof(is_obj));
	for (int i = 0; i < MAX_OBJ_BITMAPS; i++)
		is_obj[ObjBitmaps[i].index] = 1;

	memset(is_gauge, 0, sizeof(is_gauge));
	for (int i = 0; i < MAX_GAUGE_BMS; i++) {
		is_gauge[Gauges[i].index] = 1;
#ifdef D2
		is_gauge[Gauges_hires[i].index] = 1;
#endif
	}
	for (int i = 0; i < Num_cockpits; i++)
		is_gauge[cockpit_bitmap[i].index] = 1;
	// Weapon box icons (laser, vulcan, missiles, ...) are 2D HUD art like the
	// gauges, so their assets/textures/<name>_basecolor.png replacements must
	// take the same path. Without this they only got a (never drawn) 3D
	// material and the HUD kept showing the original icon.
	for (int i = 0; i < N_weapon_types; i++) {
		if (Weapon_info[i].picture.index)
			is_gauge[Weapon_info[i].picture.index] = 1;
#ifdef D2
		if (Weapon_info[i].hires_picture.index)
			is_gauge[Weapon_info[i].hires_picture.index] = 1;
#endif
	}

	// Materials this sync is about to load (same rule as the load branch below). Only a prediction,
	// used to decode their PNGs in parallel batches; the loop itself decides as before.
	double sync_t0 = RT_TexNowMs();
	RT_FileIndexRebuild();  // picks up files added since the last sync
	int sync_loaded = 0;
	g_pf_count = g_pf_pos = 0; g_pf_decode_ms = 0; g_pf_images = 0; g_pf_jobs_total = g_pf_jobs_ok = g_serial_png = g_serial_dds = 0;
	RT_PrefetchFreeChunk();
	for (int bm = 1; bm < MAX_BITMAP_FILES; bm++)
	{
		RT_Material *m = &g_rt_materials[bm];
		if (is_gauge[bm] || bitmap_is_custom(bm))
			continue;
		if ((m->always_load_texture || m->texture_load_state_next == RT_MaterialTextureLoadState_Loaded) &&
			m->texture_load_state != RT_MaterialTextureLoadState_Loaded)
			g_pf_list[g_pf_count++] = (uint16_t)bm;
	}

	// disable hires material if it is customized
	for (int bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
		if (bitmap_is_custom(bm_index) &&
			g_rt_materials[bm_index].texture_load_state_next == RT_MaterialTextureLoadState_Loaded &&
			g_rt_materials[bm_index].texture_load_state == RT_MaterialTextureLoadState_Loaded &&
			(is_gauge[bm_index] ? GameBitmaps[bm_index].dxtexture && GameBitmaps[bm_index].dxtexture->is_png :
				!(g_rt_materials[bm_index].flags & RT_MaterialFlag_GameBitmap) || RT_RESOURCE_HANDLE_VALID(g_rt_materials[bm_index].emissive_texture)))
			g_rt_materials[bm_index].texture_load_state = RT_MaterialTextureLoadState_Obsolete;

	// Pack switch (and other reloads): release every obsolete material's textures first and free them on the GPU
	// right away, before anything new loads. Before, the old pack stayed in video memory until the new one had
	// loaded (twice the memory, up to the whole card), and switching packs a few times crashed the game.
	{
		int released = 0;
		for (uint16_t bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
		{
			RT_Material *material = &g_rt_materials[bm_index];
			if (is_gauge[bm_index] || material->texture_load_state != RT_MaterialTextureLoadState_Obsolete)
				continue;
			for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
			{
				if (RT_RESOURCE_HANDLE_VALID(material->textures[i]))
				{
					RT_ReleaseTexture(material->textures[i]);
					released++;
				}
				material->textures[i] = RT_RESOURCE_HANDLE_NULL;
			}
			material->texture_load_state = RT_MaterialTextureLoadState_Unloaded;
			material->flags &= ~RT_MaterialFlag_GameBitmap;
			RT_UpdateMaterial(bm_index, material);
			upd++;
			if (GameBitmaps[bm_index].dxtexture && GameBitmaps[bm_index].dxtexture->w != GameBitmaps[bm_index].bm_w)
				dx12_freebmtexture(&GameBitmaps[bm_index]);
		}
		if (released > 0)
			RT_FlushReleases();
	}

	for (uint16_t bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
	{
		char bitmap_name[13];
		piggy_get_bitmap_name(bm_index, bitmap_name);

		//if (strncmp(bitmap_name, "targ", 4) == 0)
		//	con_printf(CON_NORMAL, "targ %d: %s\n", bm_index, bitmap_name);

		// NOTE(daniel): Substance Designer does not like hashtags in names and
		// turns them into underscores.
		for (char* c = bitmap_name; *c; c++)
		{
			if (*c == '#')
			{
				*c = '_';
			}
		}

		// Try to load the material definition
		RT_Material* material = &g_rt_materials[bm_index];
		RT_MaterialPaths* paths = &g_rt_material_paths[bm_index];

		if (material->texture_load_state_next == RT_MaterialTextureLoadState_Unloaded || material->texture_load_state == RT_MaterialTextureLoadState_Obsolete)
		{
			if (is_gauge[bm_index]) {
				if (material->texture_load_state == RT_MaterialTextureLoadState_Obsolete) {
					if (GameBitmaps[bm_index].dxtexture && GameBitmaps[bm_index].dxtexture->is_png)
						dx12_freebmtexture(&GameBitmaps[bm_index]);
					material->texture_load_state = RT_MaterialTextureLoadState_Unloaded;
				}
			} else if (material->texture_load_state == RT_MaterialTextureLoadState_Obsolete ||
				!(material->flags & RT_MaterialFlag_GameBitmap)) // unload hires to make space
			{
				// Unload the material
				for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
				{
					if (RT_RESOURCE_HANDLE_VALID(material->textures[i]))
						RT_ReleaseTexture(material->textures[i]);
					material->textures[i] = RT_RESOURCE_HANDLE_NULL;
				}
				material->texture_load_state = RT_MaterialTextureLoadState_Unloaded;
				material->flags &= ~RT_MaterialFlag_GameBitmap;

				RT_UpdateMaterial(bm_index, material);
				upd++;

				if (GameBitmaps[bm_index].dxtexture && GameBitmaps[bm_index].dxtexture->w != GameBitmaps[bm_index].bm_w)
					dx12_freebmtexture(&GameBitmaps[bm_index]);
			}
			if (material->texture_load_state_next == RT_MaterialTextureLoadState_Unloaded)
				continue;
		}

		if (is_gauge[bm_index]) {
			if (!bitmap_is_custom(bm_index) &&
				(material->texture_load_state != RT_MaterialTextureLoadState_Loaded ||
				!GameBitmaps[bm_index].dxtexture || GameBitmaps[bm_index].dxtexture->is_png)) {
				dx12_load_png(&GameBitmaps[bm_index], bitmap_name);
				material->texture_load_state = GameBitmaps[bm_index].dxtexture && GameBitmaps[bm_index].dxtexture->is_png ?
					RT_MaterialTextureLoadState_Loaded : RT_MaterialTextureLoadState_Unloaded;
			}
			continue;
		}

		if (!bitmap_is_custom(bm_index) && (material->always_load_texture || ( material->texture_load_state != material->texture_load_state_next)))
		{
			if ((material->always_load_texture && material->texture_load_state == RT_MaterialTextureLoadState_Unloaded) || (material->texture_load_state == RT_MaterialTextureLoadState_Unloaded && material->texture_load_state_next == RT_MaterialTextureLoadState_Loaded ) )
			{
				// Load the material
				RT_PrefetchFor(bm_index);  // decodes this material and the next few in parallel
				sync_loaded++;

				RT_ArenaMemoryScope(&g_thread_arena)
				{
					
					RT_LoadMaterialTexturesFromPaths(bm_index, material, paths, ~0u);

					// Robots/reactor/powerups with pack art keep the .material metalness/roughness (RETHINK 2026-12-06):
					// they scale the pack's metal/roughness maps. The old forced 0.64 overrode the tuned values.

					material->texture_load_state = RT_MaterialTextureLoadState_Loaded;

					RT_UpdateMaterial(bm_index, material);

					if (RT_RESOURCE_HANDLE_VALID(material->albedo_texture))
						material->flags &= ~RT_MaterialFlag_GameBitmap;
				}
			}
			else if (!material->always_load_texture && (material->texture_load_state == RT_MaterialTextureLoadState_Loaded && material->texture_load_state_next == RT_MaterialTextureLoadState_Unloaded) )
			{
				// Unload the material
				for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
				{
					if (RT_RESOURCE_HANDLE_VALID(material->textures[i])) {
						RT_ReleaseTexture(material->textures[i]);
						material->textures[i] = RT_RESOURCE_HANDLE_NULL;
					}
							
				}
				material->texture_load_state = RT_MaterialTextureLoadState_Unloaded;
				material->flags &= ~RT_MaterialFlag_GameBitmap;

				RT_UpdateMaterial(bm_index, material);
				upd++;

#if 0
				// load the original low res texture (for the material viewer)
				RT_ArenaMemoryScope(&g_thread_arena)
				{
					grs_bitmap* bitmap = &GameBitmaps[bm_index];

					if (bitmap->bm_w == 0 ||
						bitmap->bm_h == 0)
					{
						continue;
					}

					PIGGY_PAGE_IN((bitmap_index) { bm_index });

					if (bitmap->bm_flags & BM_FLAG_RLE)
					{
						bitmap = rle_expand_texture(bitmap);
					}

					if (bitmap->bm_flags & BM_FLAG_RLE)
					{
						bitmap = rle_expand_texture(bitmap);
					}

					uint32_t* pixels = dx12_load_texture_pixel_data(&g_thread_arena, bitmap);

					material->albedo_texture = RT_UploadTexture(&(RT_UploadTextureParams) {
						.image.width = bitmap->bm_w,
							.image.height = bitmap->bm_h,
							.image.pixels = pixels,
							.image.format = g_rt_material_texture_slot_formats[RT_MaterialTextureSlot_Albedo],
							.name = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:basecolor (original)", bm_index)
					});
					material->flags |= RT_MaterialFlag_GameBitmap;

#ifdef RT_DUMP_GAME_BITMAPS
					{
						const char* png_path = RT_ArenaPrintF(&g_thread_arena, "assets/texture_dump/%s.png", bitmap_name);
						RT_WritePNGToDisk(png_path, bitmap->bm_w, bitmap->bm_h, 4, pixels, 4 * bitmap->bm_w);
					}
#endif
				}

				RT_UpdateMaterial(bm_index, material);
				upd++;
#endif
			}
		}

		// ensure that an albedo texture is present, if not load the original texture (mainly for material viewer)
		
		if (!RT_RESOURCE_HANDLE_VALID(material->albedo_texture))
		{
			RT_ArenaMemoryScope(&g_thread_arena)
			{
				grs_bitmap* bitmap = &GameBitmaps[bm_index];

				if (bitmap->bm_w == 0 ||
					bitmap->bm_h == 0)
				{
					continue;
				}

				PIGGY_PAGE_IN((bitmap_index) { bm_index });


				if (bitmap->bm_flags & BM_FLAG_RLE)
				{
					bitmap = rle_expand_texture(bitmap);
				}

				uint32_t* pixels = dx12_load_texture_pixel_data(&g_thread_arena, bitmap);

				material->albedo_texture = RT_UploadTexture(&(RT_UploadTextureParams) {
					.image.width = bitmap->bm_w,
						.image.height = bitmap->bm_h,
						.image.pixels = pixels,
						.image.format = g_rt_material_texture_slot_formats[RT_MaterialTextureSlot_Albedo],
						.name = RT_ArenaPrintF(&g_thread_arena, "Game Texture %hu:basecolor (original)", bm_index),
				});

				if (is_obj[bm_index]) {
					material->metalness = 0.64f;
					material->roughness = 0.64f;
				}

				material->flags |= RT_MaterialFlag_GameBitmap;

#ifdef RT_DUMP_GAME_BITMAPS
				{
					const char* png_path = RT_ArenaPrintF(&g_thread_arena, "assets/texture_dump/%s.png", bitmap_name);
					RT_WritePNGToDisk(png_path, bitmap->bm_w, bitmap->bm_h, 4, pixels, 4 * bitmap->bm_w);
				}
#endif
			}
			
			RT_UpdateMaterial(bm_index, material);
			upd++;
		}
	}

	if (upd)
		RT_Flush();

	RT_PrefetchFreeChunk();  // anything predicted but not used
	if (sync_loaded || RT_TexNowMs() - sync_t0 > 100)
	{
		double total_ms = RT_TexNowMs() - sync_t0;
		con_printf(CON_NORMAL, "Textures: %d materials, %d images in %.0f ms (decode %.0f ms on %d threads)\n",
			sync_loaded, g_pf_images, total_ms, g_pf_decode_ms, RT_TexWorkerCount() + 1);
		FILE *tl = fopen("texload.log", "a");  // the game log is buffered; this line is always on disk
		if (tl)
		{
			time_t now = time(NULL);
			char stamp[32];
			strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", localtime(&now));
			fprintf(tl, "%s  pack '%s': %d materials, %d images in %.0f ms (decode %.0f ms on %d threads; %d serial)\n",
				stamp, g_rt_texture_pack[0] ? g_rt_texture_pack : "Original", sync_loaded, g_pf_images, total_ms,
				g_pf_decode_ms, RT_TexWorkerCount() + 1, g_serial_png + g_serial_dds);
			fclose(tl);
		}
	}

	//piggy_bitmap_page_out_all();
}

void RT_MarkMaterialObsolete(int bm_index)
{
	//if (g_rt_materials[bm_index].texture_load_state == RT_MaterialTextureLoadState_Loaded)
		g_rt_materials[bm_index].texture_load_state = RT_MaterialTextureLoadState_Obsolete;
}

// Switches the texture pack (NULL/"" = Original only). Every material is rebuilt from its
// defaults + Original + the new pack, and whatever is loaded right now is reloaded.
void RT_SetTexturePack(const char *name)
{
	if (!name)
		name = "";
	if (!strcmp(name, g_rt_texture_pack))
		return;
	snprintf(g_rt_texture_pack, sizeof(g_rt_texture_pack), "%s", name);
	RT_ClearMaterialThumbnails(); // editor thumbnails show the selected pack
	con_printf(CON_NORMAL, "Texture pack: %s\n", g_rt_texture_pack[0] ? g_rt_texture_pack : "Original only");
	RT_FileIndexRebuild();

	if (!g_rt_materials_initialized)
		return; // RT_InitAllBitmaps reads it

	for (uint16_t bm_index = 1; bm_index < MAX_BITMAP_FILES; bm_index++)
	{
		if (GameBitmaps[bm_index].bm_w == 0 || GameBitmaps[bm_index].bm_h == 0)
			continue;

		RT_Material *material = &g_rt_materials[bm_index];
		const RT_Material old = *material;

		// Back to the defaults, keeping what is loaded and the load bookkeeping.
		*material = g_rt_materials_default[bm_index];
		for (size_t i = 0; i < RT_MaterialTextureSlot_COUNT; i++)
			material->textures[i] = old.textures[i];
		material->texture_load_state      = old.texture_load_state;
		material->texture_load_state_next = old.texture_load_state_next;
		material->always_load_texture     = old.always_load_texture;
		material->flags = (material->flags & ~RT_MaterialFlag_GameBitmap) | (old.flags & RT_MaterialFlag_GameBitmap);

		g_rt_material_paths[bm_index] = g_rt_material_paths_default[bm_index];
		memset(&g_rt_material_paths_exist[bm_index], 0, sizeof(g_rt_material_paths_exist[bm_index]));

		RT_ParseMaterialDefinitionFile(bm_index, material, &g_rt_material_paths[bm_index], NULL, NULL);
		RT_ArenaMemoryScope(&g_thread_arena)
		{
			RT_VerifyMaterialTexturesFromPaths(bm_index, &g_rt_material_paths[bm_index], &g_rt_material_paths_exist[bm_index], ~0u);
		}

		if (material->texture_load_state == RT_MaterialTextureLoadState_Loaded)
			material->texture_load_state = RT_MaterialTextureLoadState_Obsolete; // reloaded below
		else
			RT_UpdateMaterial(bm_index, material);
	}

	RT_SyncMaterialStates();
	g_rt_last_texture_update_time = time(NULL);
}
