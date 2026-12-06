#ifndef _DX_12_H
#define _DX_12_H

#include "ApiTypes.h"
#include "Renderer.h"

#include "gr.h"

typedef struct _dx_texture
{
	RT_ResourceHandle handle;
	int w, h, tw, th, lw;
	float u, v;
	ubyte is_png;
} dx_texture;

void dx12_start_frame();
void dx12_end_frame();

void dx12_set_render_target(RT_ResourceHandle hud_texture);
void dx12_set_render_target_no_clear(RT_ResourceHandle hud_texture);
void dx12_urect(int left, int top, int right, int bot);

void dx12_init_texture(grs_bitmap* bm);
int dx12_internal_string(int x, int y, const char* s);
void dx12_init_font(grs_font* font);
uint32_t* dx12_load_bitmap_pixel_data(RT_Arena* arena, grs_bitmap* bitmap);
// Game textures for the raytracer are converted with the game's own palette (set by load_palette),
// not whatever palette is active: a D2 briefing picture's palette turned the no-pack briefing robot blue.
extern unsigned char rt_texture_palette[256 * 3];
extern int rt_texture_palette_valid;
uint32_t* dx12_load_bitmap_pixel_data_pal(RT_Arena* arena, grs_bitmap* bitmap, const unsigned char* palette);
uint32_t* dx12_load_texture_pixel_data(RT_Arena* arena, grs_bitmap* bitmap);
bool dx12_ubitmapm_cs(int x, int y, int dw, int dh, grs_bitmap* bm, int c, int scale);
// Draws bm as a flat colour (r,g,b) with opacity a, shaped by bm's alpha.
bool dx12_ubitmapm_cs_mask(int x, int y, int dw, int dh, grs_bitmap* bm, float r, float g, float b, float a, int scale);
bool dx12_ubitblt(int dw, int dh, int dx, int dy, int sw, int sh, int sx, int sy, grs_bitmap* src, grs_bitmap* dst, int texfilt);
void dx12_freebmtexture(grs_bitmap *bm);
void dx12_mark_gamebitmap_obsolete(int index);
void dx12_load_png(grs_bitmap *bm, const char *basename);

#endif //_DX_12_H
