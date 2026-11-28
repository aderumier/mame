// license:BSD-3-Clause
// copyright-holders:njz3
//============================================================
//
//  sharedtexture.h - textures shared with the GPU renderers
//  of the emulation (mame3d)
//
//  With -hires3d, a GPU renderer of the emulation can copy its
//  frames into textures of the bgfx renderer instead of reading
//  them back: on Direct3D 11, the textures are shared through
//  NT handles, and on OpenGL or Vulkan elsewhere the GPU
//  renderers' images are imported (GL_EXT_memory_object_fd,
//  VK_KHR_external_memory_fd); they are drawn like the screen
//  textures.
//
//============================================================

#ifndef MAME_RENDER_BGFX_SHAREDTEXTURE_H
#define MAME_RENDER_BGFX_SHAREDTEXTURE_H

#pragma once

#include "texturehandleprovider.h"

#include <bgfx/bgfx.h>

#include <memory>


class bgfx_shared_textures
{
public:
	virtual ~bgfx_shared_textures() = default;

	// the textures of the running bgfx library, or nullptr (Direct3D 11, or
	// OpenGL or Vulkan able to import memory)
	static bgfx_shared_textures *instance();

	// start once bgfx is initialized (registers the sink with hires3d_output:
	// the textures are made and tracked from the emulation thread), stop
	// before bgfx shuts down. Single-threaded, the emulation thread is bgfx's
	// render thread too; with render_thread, bgfx renders on the thread
	// start_render_thread() made (Vulkan only), which also does the sink's
	// work that has to happen on the render thread.
	static void start(bool render_thread = false);
	static void stop();

	// make bgfx's render thread before bgfx::init (once for the process:
	// bgfx keeps the choice), and whether it runs
	static void start_render_thread();
	static bool render_thread_running();

	// around bgfx::frame(): the textures made since the previous frame can
	// be drawn after it, the ones drawn in it are tracked
	virtual void before_frame() = 0;
	virtual void after_frame() = 0;

	// the texture holding a screen texture of width x height and rowpixels
	// (the frame at its top left corner), or nullptr if it cannot be drawn
	virtual bgfx_texture_handle_provider *provider(int id, uint16_t width, uint16_t height, uint16_t rowpixels) = 0;
};

#endif // MAME_RENDER_BGFX_SHAREDTEXTURE_H
