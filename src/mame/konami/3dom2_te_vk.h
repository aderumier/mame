// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    3dom2_te_vk.h

    Vulkan renderer for the Konami M2 / 3DO M2 Triangle Engine at a higher
    resolution (mame3d).

    The Triangle Engine still draws every list into main RAM, so the CPUs
    and the display see exact pixels.  With -hires3d, the triangles it sets
    up are also recorded (on the thread running the list) and drawn on the
    GPU into high-resolution copies of the frame buffers, keyed by their
    address in main RAM; a fragment shader computes the texture mapper,
    texture blender and destination blender.  When the display shows a
    frame buffer with a copy, the copy is shown instead.

***************************************************************************/

#ifndef MAME_KONAMI_3DOM2_TE_VK_H
#define MAME_KONAMI_3DOM2_TE_VK_H

#pragma once

#include "hires3d.h"

#include <memory>
#include <string>
#include <vector>


class m2_te_vk
{
public:
	// fixed-function state of a draw (key bits)
	enum : u32
	{
		KEY_COMPARE_MASK = 0x0007,  // VkCompareOp
		KEY_DEPTH_WRITE  = 0x0008,
		KEY_WRITE_SHIFT  = 4,       // VkColorComponentFlags (R, G, B, A)
		KEY_WRITE_MASK   = 0x00f0,
		KEY_BLEND        = 0x0100,  // blended with the frame buffer
		KEY_OP_SHIFT     = 9,       // 0: add, 1: subtract, 2: reverse subtract
		KEY_OP_MASK      = 0x0600
	};

	// triangles recorded by the Triangle Engine, in the words of the data
	// buffer (see 3dom2_te_vk_shaders/layout.h): offsets within the batch
	struct batch
	{
		enum : u32 { TRIANGLES, CLEAR_COLOR, CLEAR_DEPTH };

		struct draw
		{
			u32 type;       // TRIANGLES, or a buffer the CPUs filled
			u32 dst;        // frame buffer address (the depth buffer's for CLEAR_DEPTH)
			u32 zbase;      // depth buffer address
			u32 width;      // frame buffer stride (pixels)
			u32 height;     // its rows (frame buffer clip)
			u32 key;        // KEY_*; clears: B8G8R8A8 colour or float depth
			u32 first;      // first triangle record (word offset)
			u32 count;      // triangles
		};

		std::vector<u32> data;      // triangle records, states, snapshots
		std::vector<u32> states;    // offsets of the state records
		std::vector<draw> draws;

		bool empty() const { return draws.empty(); }
		void clear() { data.clear(); states.clear(); draws.clear(); }
	};

	// what the display shows: frame buffer lines placed on the screen
	struct display
	{
		u32 addr;           // first line's address
		int x, y;           // screen position of its first pixel
		int width, lines;   // frame buffer pixels and lines shown
		int hmul, vmul;     // pixel and line doubling
	};

	static std::unique_ptr<m2_te_vk> create(int scale, std::string &error);
	~m2_te_vk();

	std::string const &device_name() const;

	// the triangles of a list (emulation thread); the batch is emptied
	void submit(batch &b);

	// a screen update showing the cliprect rows: 1 when a copy of the frame
	// buffer shown is drawn (frame is the high-resolution frame once the
	// bottom of the visible area is reached, else nullptr), 0 when there is
	// none (the native frame is shown), -1 if the GPU failed
	int update(rectangle const &cliprect, rectangle const &visible, display const &shown, bitmap_rgb32 *&frame);

	// the frame returned last is read back: call before reading it
	void frame_ready();

	// the texture of the display holding a frame returned, if it went there
	hires3d_output::gpu_texture shared_texture(bitmap_rgb32 const *frame);

private:
	struct impl;

	m2_te_vk(std::unique_ptr<impl> &&p);

	std::unique_ptr<impl> m;
};

#endif // MAME_KONAMI_3DOM2_TE_VK_H
