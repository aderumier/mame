// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    taitotz_vk.h

    Vulkan renderer for the Taito Type Zero at a higher resolution
    (mame3d).

    With -hires3d, the 3D frame buffer and its depth buffer live on the GPU
    at the high resolution.  The objects are still transformed and clipped
    on the CPU; the GPU rasterises their triangles and the direct polygons,
    and a fragment shader computes the pixels of the scanline renderers,
    with texture RAM mirrored on the GPU.  The native 2D layer is mixed
    over the 3D there, then the screen is read back.  Nothing is
    rasterised on the CPU.

***************************************************************************/

#ifndef MAME_TAITO_TAITOTZ_VK_H
#define MAME_TAITO_TAITOTZ_VK_H

#pragma once

#include "hires3d.h"

#include <memory>
#include <string>


class taitotz_vk
{
public:
	// a vertex in native pixels and the parameters the scanline renderers
	// interpolate: 1/Z, U/Z, V/Z, normal, second U/Z, V/Z (objects) or 0, U, V
	// (direct)
	struct vertex
	{
		float x, y;
		float p[8];
	};

	// width and height: the screen; texture_ram: 0x800000 words
	static std::unique_ptr<taitotz_vk> create(int scale, int width, int height, u32 const *texture_ram, std::string &error);
	~taitotz_vk();

	std::string const &device_name() const;

	// a triangle of a transformed object (draw_scanline, depth tested) or
	// of a direct polygon (draw_scanline_noz); alpha: the polygon alpha
	// (bits 0-4, enabled by bit 7); texmode: the object's texture switch
	// texmode: texture mode (bits 0-1), color in the high half (bit 2),
	// second texture added (bit 3), direct polygon color in the low half
	// (bit 4);
	// clip: the view window, in native pixels
	void triangle(vertex const *v, rectangle const &clip, bool direct, u32 texture, u32 alpha, u32 texmode, u32 fog = 0);

	// a write into texture RAM (word offset), before it is done; state load
	void texture_written(offs_t offset);
	void resync();

	// a screen update: the 3D with the native 2D layer over it (512 x 384
	// 16-bit pixels, overlay pointing at its first row), then the depth of
	// the rows cleared (flipping: the frame of the last flip() instead,
	// nothing cleared); once the bottom of the visible area is reached,
	// frame is a bitmap in high-resolution screen coordinates over the
	// read-back memory, intact until the next frame is shown, else nullptr;
	// false if the GPU failed
	// key: video register 0x20000009, a 2D color shown as transparent when bit 15 is set
	bool update(u32 const *overlay, rectangle const &cliprect, rectangle const &visible, bitmap_rgb32 *&frame, bool flipping, u32 key = 0);

	// the game flipped the frame buffers: the frame drawn is shown from now
	// on, the next one drawn into a cleared frame buffer
	void flip();

	// the frame returned last is read back: call before reading it
	void frame_ready();

	// the texture of the display holding a frame returned, if it went there
	// instead of being read back
	hires3d_output::gpu_texture shared_texture(bitmap_rgb32 const *frame);

private:
	struct impl;

	taitotz_vk(std::unique_ptr<impl> &&p);

	std::unique_ptr<impl> m;
};

#endif // MAME_TAITO_TAITOTZ_VK_H
