// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    midzeus_vk.h

    Vulkan renderer for the Midway Zeus (Mortal Kombat 4, Invasion) at a
    higher resolution (mame3d).

    With -hires3d, a high-resolution copy of the frame buffers of wave
    RAM 1 (colour and depth, 512-pixel rows) lives on the GPU.  The
    polygons are drawn there by a port of render_polygon and render_poly,
    the fills and host writes are copied there, and the rows shown are
    read back, or copied into a texture of the display on the GPU when the
    display can draw it.  Wave RAM 0 (textures and palettes) is mirrored on
    the GPU, and the native frame buffer is still drawn by the software
    renderer for the emulation.

***************************************************************************/

#ifndef MAME_WILLIAMS_MIDZEUS_VK_H
#define MAME_WILLIAMS_MIDZEUS_VK_H

#pragma once

#include "hires3d.h"

#include <memory>
#include <string>


class midzeus_vk
{
public:
	// a polygon vertex in native pixels: z, u, v as render_poly gets them
	struct vertex
	{
		float x, y;
		float p[3];
	};

	enum
	{
		MODE_TEXTURE,       // palette texels
		MODE_SOLID,         // the solid colour
		MODE_FILL           // render_poly_solid_fixedz
	};

	enum
	{
		TEXEL_4BIT,
		TEXEL_8BIT,
		TEXEL_4BIT_ALT,
		TEXEL_8BIT_ALT
	};

	// what render_poly uses from mz_poly_extra_data
	struct state
	{
		int mode;
		int texel_format;
		u32 texbase;        // byte offsets in wave RAM 0
		u32 palbase;
		u32 texwidth;
		u32 voffset;
		u32 solidcolor;     // RGB555
		u32 transcolor;
		s32 zoffset;
		u32 alpha;
		u32 blend;
		bool depth_test;
		bool depth_write;
	};

	// frame: wave RAM 1 (the frame buffers, 4 MB); waveram: wave RAM 0 (8 MB)
	static std::unique_ptr<midzeus_vk> create(int scale, u32 const *frame, u32 const *waveram, std::string &error);
	~midzeus_vk();

	std::string const &device_name() const;

	// a polygon of render_polygon: native vertices, render window (frame
	// buffer pixel) and clip
	void polygon(state const &st, u32 window, rectangle const &clip, int numverts, vertex const *v);

	// a host write into wave RAM 1 (block of two pixels, done): its pixels
	// are copied from the native frame buffer
	void frame_written(u32 block);

	// a host write into wave RAM 0 (byte offset), before it is done
	void waveram_written(offs_t offset);

	// the frame buffers and wave RAM were replaced (state load)
	void resync();

	// a screen update showing the cliprect rows from the display address
	// (frame buffer pixel; the first column of the visible area shows its
	// first column); once the bottom of the visible area is reached, frame
	// is a bitmap in high-resolution screen coordinates over the read-back
	// memory, intact until the next frame is shown, else nullptr; false if
	// the GPU failed
	bool update(u32 display, rectangle const &cliprect, rectangle const &visible, bitmap_rgb32 *&frame);

	// the frame shown is about to be drawn by the display: waits for the GPU
	void frame_ready();

	// the texture of the display holding frame (from update), if any
	hires3d_output::gpu_texture shared_texture(bitmap_rgb32 const *frame);

private:
	struct impl;

	midzeus_vk(std::unique_ptr<impl> &&p);

	std::unique_ptr<impl> m;
};

#endif // MAME_WILLIAMS_MIDZEUS_VK_H
