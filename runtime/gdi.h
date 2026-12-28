// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "win.h"
typedef struct Bitmap { int w, h, bpp, stride; bool down; u32 bits; u32 pal[256]; bool own; u32 rm, gm, bm; } Bitmap;   // bits: guest address; down: top row first
typedef struct Region { int n, cap; struct { int l, t, r, b; } *r; } Region;
Bitmap *gdi_bitmap(u32 h);
u32 gdi_new_bitmap(int w, int h, int bpp, const u8 *rgba);
u32 gdi_from_dib(const u8 *head, const u8 *bits);
u32 gdi_get(Bitmap *, int x, int y);                        // AARRGGBB
u32 gdi_window_dc(int w, int h);
void gdi_delete(u32 h);
void gdi_fill(u32 dc, const i32 *rect, u32 brush);
Region *region(u32 h);
void region_rect(Region *, int l, int t, int r, int b);
