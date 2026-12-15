#pragma once
#include <stddef.h>
size_t etc1_size(int w, int h);                                      // bytes of an ETC1 image
void etc1_to_rgba8(const void *src, int w, int h, void *dst);        // dst: w * h * 4 bytes
// 16-bit RGBA (4444, or 5551 when is5551) rows src_stride bytes apart, into tightly packed RGBA8
void rgba16_to_rgba8(const void *src, int w, int h, int src_stride, int is5551, void *dst);
