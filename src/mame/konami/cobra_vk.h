// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    cobra_vk.h

    Vulkan renderer for the Konami Cobra 3D board at a higher resolution
    (mame3d).

    With -hires3d, the triangles, pixel writes and buffer flips of the
    graphics board are also sent to this renderer, which draws them into
    a front and a back page (and a depth image) on the GPU at N times the
    resolution, with a port of render_color_scan and render_texture_scan
    (texture RAM mirrored on the GPU).  The screen is composed there from
    the native PSAC layers and the page shown.  The native frame buffers
    are still drawn by the software renderer for the emulation (pixel
    reads).

***************************************************************************/

#ifndef MAME_KONAMI_COBRA_VK_H
#define MAME_KONAMI_COBRA_VK_H

#pragma once

#include "hires3d.h"

#include <memory>
#include <string>


class cobra_vk
{
public:
	// a vertex in native pixels, with what the scanline renderers interpolate
	struct vertex
	{
		float x, y;
		float z, w, u, v;           // z, 1/z, u/z, v/z
		float r, g, b, a;           // 0 .. 255
	};

	// what the scanline renderers read from their object data
	struct poly
	{
		bool texture;               // render_texture_scan, else render_color_scan
		bool alpha_test;
		u32 zmode;                  // 7: no depth test or write, else less or equal
		bool depth_write;           // the depth mask
		u32 blend_src, blend_dst;   // blend factors: 0 zero, 1 one, 4 alpha, 5 1 - alpha
		u32 tex_format;             // (tex_format >> 2) & 7
		u32 tex_address;            // in 32-bit words
		u32 tex_width, tex_height;
	};

	enum { FRONT = 0, BACK = 1 };

	// texture_ram: 0x100000 32-bit words, read with each batch (pages
	// written since the previous one); width, height: native frame buffer
	static std::unique_ptr<cobra_vk> create(int scale, int width, int height, u32 const *texture_ram, std::string &error);
	~cobra_vk();

	std::string const &device_name() const;

	// drawing, in order: triangles into the back buffer, pixels written into
	// the front or back buffer (ARGB, count values or one value for all)
	void triangle(poly const &p, vertex const *v);
	void pixels(int buffer, int x, int y, int count, u32 const *values, bool constant);

	// the back buffer becomes the front buffer, and is cleared with the depth
	void flip();

	// a word of texture RAM is about to be written
	void texture_written(u32 offset);

	// the state was replaced (state load): textures uploaded again
	void resync();

	// the screen at the high resolution: the native back layer, the pixels of
	// the buffer shown that are not 0, the opaque pixels of the native front
	// layer; clip is the native area of the screen the frame buffer covers
	// (from its first pixel), the result a bitmap in high-resolution screen
	// pixels, intact until the next frame is composed (nullptr if clip does
	// not match the frame buffer); it is drawn by the GPU without waiting
	bitmap_rgb32 *compose(int buffer, bitmap_rgb32 const &back, bitmap_rgb32 const &front, rectangle const &clip);

	// the frame compose() returned is about to be read: waits for the GPU
	void frame_ready();

	// the texture of the display holding a frame compose() returned, if it
	// went there instead of being read back
	hires3d_output::gpu_texture shared_texture(bitmap_rgb32 const *frame);

private:
	struct impl;

	cobra_vk(std::unique_ptr<impl> &&state);

	std::unique_ptr<impl> m;
};

#endif // MAME_KONAMI_COBRA_VK_H
