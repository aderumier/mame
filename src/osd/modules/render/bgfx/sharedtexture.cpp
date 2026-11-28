// license:BSD-3-Clause
// copyright-holders:njz3
//============================================================
//
//  sharedtexture.cpp - textures shared with the GPU renderers
//  of the emulation (mame3d)
//
//  bgfx draws on the emulation thread then (single-threaded):
//  its Direct3D 11 device and context (or OpenGL context, on the
//  other systems) are only used from there.
//  Each texture is a Direct3D 11 texture (a shader resource)
//  created with an NT handle that the GPU renderer imports, and
//  a bgfx texture overridden with it once bgfx made its own
//  (after a frame).  The GPU renderer waits for its copy before
//  the frame is drawn, and asks whether the draws that read a
//  texture are done before it writes it again: each frame that
//  draws shared textures ends with an event query of a ring, and
//  a frame is done once its query or a later one is (the GPU
//  runs the frames in order).
//
//============================================================

#include "sharedtexture.h"

#include "emu.h"
#include "hires3d.h"

#include <bgfx/platform.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#include <type_traits>
#define VK_NO_PROTOTYPES
#include "khronos/vulkan-local/vulkan.h"
#endif


namespace {

bgfx_shared_textures *s_instance = nullptr;


// bgfx's render thread, when MAME makes it (bgfx_shared_textures::
// start_render_thread): it calls bgfx::renderFrame() in a loop, and between
// two frames runs the tasks other threads post (run_on_render_thread) and the
// sink's own render-thread work (render_thread_hook)
struct render_thread_state
{
	std::thread thread;
	std::atomic<bool> started{ false };
	std::atomic<bool> stop{ false };
	std::mutex lock;
	std::condition_variable done;
	std::vector<std::function<void ()>> tasks;
	u64 posted = 0;
	u64 executed = 0;

	~render_thread_state()
	{
		if (thread.joinable())
		{
			stop = true;
			thread.join();
		}
	}
};
render_thread_state s_render;
std::mutex s_sink_lock;     // the sink the render thread works for

void render_thread_hook();  // the sink's work, under s_sink_lock

void render_thread_tick()
{
	std::vector<std::function<void ()>> todo;
	{
		std::lock_guard<std::mutex> guard(s_render.lock);
		todo.swap(s_render.tasks);
	}
	for (auto &task : todo)
		task();
	if (!todo.empty())
	{
		std::lock_guard<std::mutex> guard(s_render.lock);
		s_render.executed += todo.size();
	}
	s_render.done.notify_all();

	std::lock_guard<std::mutex> guard(s_sink_lock);
	render_thread_hook();
}

// runs task on the render thread between two frames and waits for it (here
// when there is no render thread of ours)
void run_on_render_thread(std::function<void ()> &&task)
{
	if (!s_render.started)
	{
		task();
		return;
	}
	std::unique_lock<std::mutex> guard(s_render.lock);
	s_render.tasks.push_back(std::move(task));
	u64 const target = ++s_render.posted;
	s_render.done.wait(guard, [target] () { return s_render.executed >= target; });
}


// a texture as a screen texture of the chains
class shared_provider : public bgfx_texture_handle_provider
{
public:
	bgfx::TextureHandle m_handle = BGFX_INVALID_HANDLE;
	uint16_t m_width = 0;
	uint16_t m_height = 0;
	uint16_t m_rowpixels = 0;

	virtual bgfx::TextureHandle texture() const override { return m_handle; }
	virtual bool is_target() const override { return false; }
	virtual uint16_t width() const override { return m_width; }
	virtual uint16_t width_margin() const override { return 0; }
	virtual uint16_t height() const override { return m_height; }
	virtual uint16_t rowpixels() const override { return m_rowpixels; }
	virtual int width_div_factor() const override { return 1; }
	virtual int width_mul_factor() const override { return 1; }
};


#if defined(_WIN32)

class shared_d3d11 : public bgfx_shared_textures, public hires3d_gpu_sink
{
public:
	shared_d3d11(ID3D11Device *device)
		: m_device(device)
	{
		m_device->AddRef();
		m_device->GetImmediateContext(&m_context);
		D3D11_QUERY_DESC const query{ D3D11_QUERY_EVENT, 0 };
		for (ID3D11Query *&q : m_queries)
			m_device->CreateQuery(&query, &q);
		IDXGIDevice *dxgi = nullptr;
		if (SUCCEEDED(m_device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi))))
		{
			IDXGIAdapter *adapter = nullptr;
			if (SUCCEEDED(dxgi->GetAdapter(&adapter)))
			{
				DXGI_ADAPTER_DESC desc;
				if (SUCCEEDED(adapter->GetDesc(&desc)))
					m_luid = desc.AdapterLuid;
				adapter->Release();
			}
			dxgi->Release();
		}
	}

	virtual ~shared_d3d11()
	{
		for (auto &item : m_entries)
			release(item.second);
		for (ID3D11Query *q : m_queries)
			if (q)
				q->Release();
		if (m_context)
			m_context->Release();
		m_device->Release();
	}

	// hires3d_gpu_sink
	virtual void adapter_luid(u8 *luid) const override
	{
		std::memcpy(luid, &m_luid, sizeof(m_luid));
	}

	virtual int create(int width, int height, void *&handle) override
	{
		handle = nullptr;
		if ((width <= 0) || (height <= 0) || (width > 16384) || (height > 16384))
			return 0;
		entry e;
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

		// black, and initialized on the GPU before the GPU renderer gets it
		// (it writes the texture from its own queue)
		std::vector<uint32_t> const black(size_t(width) * height, 0xff000000);
		D3D11_SUBRESOURCE_DATA const initial{ black.data(), UINT(width * 4), 0 };
		if (FAILED(m_device->CreateTexture2D(&desc, &initial, &e.texture)))
			return 0;
		IDXGIResource1 *resource = nullptr;
		bool ok = SUCCEEDED(e.texture->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void **>(&resource)));
		if (ok)
		{
			ok = SUCCEEDED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &e.handle));
			resource->Release();
		}
		if (!ok)
		{
			release(e);
			return 0;
		}
		finish();

		// bgfx makes its texture at the next frame, and it is overridden then
		uint64_t const flags = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_MIP_POINT;
		e.bgfx = bgfx::createTexture2D(uint16_t(width), uint16_t(height), false, 1, bgfx::TextureFormat::BGRA8, flags);
		e.width = uint16_t(width);
		e.height = uint16_t(height);
		int const id = m_next_id++;
		handle = e.handle;
		m_entries.emplace(id, e);
		return id;
	}

	virtual bool ready(int id) const override
	{
		auto const found = m_entries.find(id);
		return (found != m_entries.end()) && found->second.ready;
	}

	virtual void written(int id) override
	{
		auto const found = m_entries.find(id);
		if (found != m_entries.end())
			found->second.drawable = true;
	}

	virtual bool idle(int id, bool wait) override
	{
		// the GPU renderer writes the texture again: it is not drawable
		// until written(), and the draws that used it must be done
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return true;
		entry &e = found->second;
		if (!done(e.drawn_frame, wait))
			return false;
		e.drawable = false;
		return true;
	}

	virtual void destroy(int id) override
	{
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return;
		release(found->second);
		m_entries.erase(found);
	}

	// bgfx_shared_textures
	virtual void before_frame() override
	{
		for (auto &item : m_entries)
		{
			entry &e = item.second;
			if (!e.ready && bgfx::isValid(e.bgfx) && bgfx::overrideInternal(e.bgfx, uintptr_t(e.texture)))
				e.ready = true;
		}
	}

	virtual void after_frame() override
	{
		// the frame that drew shared textures ends with a query
		bool drawn = false;
		for (auto &item : m_entries)
			drawn = drawn || item.second.drawn;
		if (!drawn)
			return;
		m_frame++;
		int const index = int(m_frame % QUERIES);
		if (m_queries[index])
		{
			m_context->End(m_queries[index]);
			m_query_frame[index] = m_frame;
		}
		for (auto &item : m_entries)
		{
			entry &e = item.second;
			if (e.drawn)
				e.drawn_frame = m_frame;
			e.drawn = false;
		}
	}

	virtual bgfx_texture_handle_provider *provider(int id, uint16_t width, uint16_t height, uint16_t rowpixels) override
	{
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return nullptr;
		entry &e = found->second;
		if (!e.ready || !e.drawable || (e.width != rowpixels) || (e.height != height) || (width > rowpixels))
			return nullptr;
		e.provider.m_handle = e.bgfx;
		e.provider.m_width = width;
		e.provider.m_height = height;
		e.provider.m_rowpixels = rowpixels;
		e.drawn = true;
		return &e.provider;
	}

private:
	struct entry
	{
		ID3D11Texture2D *texture = nullptr;
		HANDLE handle = nullptr;
		bgfx::TextureHandle bgfx = BGFX_INVALID_HANDLE;
		uint16_t width = 0;
		uint16_t height = 0;
		bool ready = false;     // the bgfx texture is overridden
		bool drawable = false;  // holds a frame the GPU renderer wrote
		bool drawn = false;     // drawn in the frame being built
		u64 drawn_frame = 0;    // last frame that drew it, 0 if none
		shared_provider provider;
	};

	// wait until the GPU is done with everything sent so far (a second at most)
	void finish()
	{
		ID3D11Query *query = nullptr;
		D3D11_QUERY_DESC const desc{ D3D11_QUERY_EVENT, 0 };
		if (FAILED(m_device->CreateQuery(&desc, &query)))
			return;
		m_context->End(query);
		m_context->Flush();
		osd_ticks_t const start = osd_ticks();
		while ((m_context->GetData(query, nullptr, 0, 0) == S_FALSE) && (osd_ticks() - start < osd_ticks_per_second()))
			std::this_thread::yield();
		query->Release();
	}

	// true once the draws of frame are done on the GPU (with wait, waits
	// for them, a second at most)
	bool done(u64 frame, bool wait)
	{
		osd_ticks_t const start = osd_ticks();
		while (m_done < frame)
		{
			for (int i = 0; i < QUERIES; i++)
				if (m_queries[i] && (m_query_frame[i] > m_done) && (m_context->GetData(m_queries[i], nullptr, 0, wait ? 0 : D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK))
					m_done = std::max(m_done, m_query_frame[i]);
			if (m_done >= frame)
				break;
			if (!wait)
				return false;
			if (osd_ticks() - start > osd_ticks_per_second())
				return true;
			std::this_thread::yield();
		}
		return true;
	}
	void release(entry &e)
	{
		// bgfx keeps its view of the texture (and a reference) until its
		// texture is destroyed, at the next frame
		if (bgfx::isValid(e.bgfx))
			bgfx::destroy(e.bgfx);
		if (e.texture)
			e.texture->Release();
		if (e.handle)
			CloseHandle(e.handle);
		e = entry();
	}

	ID3D11Device *m_device;
	ID3D11DeviceContext *m_context = nullptr;
	LUID m_luid{};
	std::map<int, entry> m_entries;
	int m_next_id = 1;
	static constexpr int QUERIES = 8;
	ID3D11Query *m_queries[QUERIES]{};
	u64 m_query_frame[QUERIES]{};   // frame each query ends
	u64 m_frame = 0;                // frames that drew shared textures
	u64 m_done = 0;                 // the last of them known done on the GPU
};

std::unique_ptr<shared_d3d11> s_d3d11;

void render_thread_hook()
{
}

#else // defined(_WIN32)

// OpenGL, through GL_EXT_memory_object_fd: the GPU renderer exports the
// memory of each frame image and the textures are made over it.  The GL
// context is bgfx's, current on this thread (single-threaded bgfx).  The
// frames that draw shared textures end with a fence of a ring, as the
// event queries of Direct3D 11.

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLubyte;
typedef unsigned long long GLuint64;
typedef unsigned int GLbitfield;
typedef struct __GLsync *GLsync;

constexpr GLenum GL_TEXTURE_2D = 0x0DE1;
constexpr GLenum GL_TEXTURE_BINDING_2D = 0x8069;
constexpr GLenum GL_TEXTURE_MIN_FILTER = 0x2801;
constexpr GLenum GL_TEXTURE_MAG_FILTER = 0x2800;
constexpr GLint GL_NEAREST = 0x2600;
constexpr GLenum GL_TEXTURE_SWIZZLE_R = 0x8E42;
constexpr GLenum GL_TEXTURE_SWIZZLE_B = 0x8E44;
constexpr GLint GL_RED = 0x1903;
constexpr GLint GL_BLUE = 0x1905;
constexpr GLenum GL_RGBA8 = 0x8058;
constexpr GLenum GL_EXTENSIONS = 0x1F03;
constexpr GLenum GL_NUM_EXTENSIONS = 0x821D;
constexpr GLenum GL_TEXTURE_TILING_EXT = 0x9580;
constexpr GLenum GL_DEDICATED_MEMORY_OBJECT_EXT = 0x9581;
constexpr GLint GL_OPTIMAL_TILING_EXT = 0x9584;
constexpr GLenum GL_HANDLE_TYPE_OPAQUE_FD_EXT = 0x9586;
constexpr GLenum GL_NUM_DEVICE_UUIDS_EXT = 0x9596;
constexpr GLenum GL_DEVICE_UUID_EXT = 0x9597;
constexpr GLenum GL_SYNC_GPU_COMMANDS_COMPLETE = 0x9117;
constexpr GLenum GL_ALREADY_SIGNALED = 0x911A;
constexpr GLenum GL_CONDITION_SATISFIED = 0x911C;
constexpr GLbitfield GL_SYNC_FLUSH_COMMANDS_BIT = 0x00000001;

struct gl_functions
{
	void (*GetIntegerv)(GLenum, GLint *) = nullptr;
	GLubyte const *(*GetStringi)(GLenum, GLuint) = nullptr;
	void (*GenTextures)(GLsizei, GLuint *) = nullptr;
	void (*DeleteTextures)(GLsizei, GLuint const *) = nullptr;
	void (*BindTexture)(GLenum, GLuint) = nullptr;
	void (*TexParameteri)(GLenum, GLenum, GLint) = nullptr;
	void (*CreateMemoryObjectsEXT)(GLsizei, GLuint *) = nullptr;
	void (*DeleteMemoryObjectsEXT)(GLsizei, GLuint const *) = nullptr;
	void (*MemoryObjectParameterivEXT)(GLuint, GLenum, GLint const *) = nullptr;
	void (*ImportMemoryFdEXT)(GLuint, GLuint64, GLenum, GLint) = nullptr;
	void (*TexStorageMem2DEXT)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, GLuint64) = nullptr;
	void (*GetUnsignedBytei_vEXT)(GLenum, GLuint, GLubyte *) = nullptr;
	GLsync (*FenceSync)(GLenum, GLbitfield) = nullptr;
	GLenum (*ClientWaitSync)(GLsync, GLbitfield, GLuint64) = nullptr;
	void (*DeleteSync)(GLsync) = nullptr;
	void (*Flush)() = nullptr;

	// from the GL library bgfx uses (GLX, or EGL); false if anything is missing
	bool load()
	{
		using proc_loader = void *(*)(char const *);
		proc_loader loader = nullptr;
		if (void *const glx = dlsym(RTLD_DEFAULT, "glXGetProcAddressARB"))
			loader = reinterpret_cast<proc_loader>(glx);
		else if (void *const egl = dlsym(RTLD_DEFAULT, "eglGetProcAddress"))
			loader = reinterpret_cast<proc_loader>(egl);
		if (!loader)
			return false;
		bool ok = true;
		auto const get = [&loader, &ok] (auto &function, char const *name)
		{
			function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(loader(name));
			ok = ok && function;
		};
		get(GetIntegerv, "glGetIntegerv");
		get(GetStringi, "glGetStringi");
		get(GenTextures, "glGenTextures");
		get(DeleteTextures, "glDeleteTextures");
		get(BindTexture, "glBindTexture");
		get(TexParameteri, "glTexParameteri");
		get(CreateMemoryObjectsEXT, "glCreateMemoryObjectsEXT");
		get(DeleteMemoryObjectsEXT, "glDeleteMemoryObjectsEXT");
		get(MemoryObjectParameterivEXT, "glMemoryObjectParameterivEXT");
		get(ImportMemoryFdEXT, "glImportMemoryFdEXT");
		get(TexStorageMem2DEXT, "glTexStorageMem2DEXT");
		get(GetUnsignedBytei_vEXT, "glGetUnsignedBytei_vEXT");
		get(FenceSync, "glFenceSync");
		get(ClientWaitSync, "glClientWaitSync");
		get(DeleteSync, "glDeleteSync");
		get(Flush, "glFlush");
		return ok;
	}

	bool has_extension(char const *name) const
	{
		GLint count = 0;
		GetIntegerv(GL_NUM_EXTENSIONS, &count);
		for (GLint i = 0; i < count; i++)
		{
			char const *const extension = reinterpret_cast<char const *>(GetStringi(GL_EXTENSIONS, GLuint(i)));
			if (extension && !std::strcmp(extension, name))
				return true;
		}
		return false;
	}
};


class shared_gl : public bgfx_shared_textures, public hires3d_gpu_sink
{
public:
	// nullptr when the context cannot import memory
	static std::unique_ptr<shared_gl> create()
	{
		gl_functions gl;
		if (!gl.load() || !gl.has_extension("GL_EXT_memory_object") || !gl.has_extension("GL_EXT_memory_object_fd"))
			return nullptr;
		GLint devices = 0;
		gl.GetIntegerv(GL_NUM_DEVICE_UUIDS_EXT, &devices);
		if (devices < 1)
			return nullptr;
		std::unique_ptr<shared_gl> result(new shared_gl(gl));
		gl.GetUnsignedBytei_vEXT(GL_DEVICE_UUID_EXT, 0, result->m_uuid);
		return result;
	}

	virtual ~shared_gl()
	{
		for (auto &item : m_entries)
			release(item.second);
		for (GLsync &sync : m_syncs)
			if (sync)
				m_gl.DeleteSync(sync);
	}

	// hires3d_gpu_sink
	virtual void adapter_luid(u8 *luid) const override
	{
		std::memset(luid, 0, 8);
	}

	virtual int create(int width, int height, void *&handle) override
	{
		// textures come from import() here
		handle = nullptr;
		return 0;
	}

	virtual bool device_uuid(u8 *uuid) const override
	{
		std::memcpy(uuid, m_uuid, sizeof(m_uuid));
		return true;
	}

	virtual int import(int width, int height, int fd, u64 size, u32 memory_type) override
	{
		if ((width <= 0) || (height <= 0) || (width > 16384) || (height > 16384))
		{
			close(fd);
			return 0;
		}
		entry e;
		m_gl.CreateMemoryObjectsEXT(1, &e.memory);
		if (!e.memory)
		{
			close(fd);
			return 0;
		}
		GLint const dedicated = 1;
		m_gl.MemoryObjectParameterivEXT(e.memory, GL_DEDICATED_MEMORY_OBJECT_EXT, &dedicated);
		m_gl.ImportMemoryFdEXT(e.memory, size, GL_HANDLE_TYPE_OPAQUE_FD_EXT, fd); // owns fd now

		// the texture over it, bound without disturbing bgfx's own bindings
		GLint previous = 0;
		m_gl.GetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
		m_gl.GenTextures(1, &e.texture);
		m_gl.BindTexture(GL_TEXTURE_2D, e.texture);
		m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_TILING_EXT, GL_OPTIMAL_TILING_EXT);
		m_gl.TexStorageMem2DEXT(GL_TEXTURE_2D, 1, GL_RGBA8, width, height, e.memory, 0);
		m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		// the image holds BGRA pixels in its RGBA channels
		m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
		m_gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
		m_gl.BindTexture(GL_TEXTURE_2D, GLuint(previous));

		// bgfx makes its texture at the next frame, and it is overridden then
		uint64_t const flags = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_MIP_POINT;
		e.bgfx = bgfx::createTexture2D(uint16_t(width), uint16_t(height), false, 1, bgfx::TextureFormat::BGRA8, flags);
		e.width = uint16_t(width);
		e.height = uint16_t(height);
		int const id = m_next_id++;
		m_entries.emplace(id, e);
		return id;
	}

	virtual bool ready(int id) const override
	{
		auto const found = m_entries.find(id);
		return (found != m_entries.end()) && found->second.ready;
	}

	virtual void written(int id) override
	{
		auto const found = m_entries.find(id);
		if (found != m_entries.end())
			found->second.drawable = true;
	}

	virtual bool idle(int id, bool wait) override
	{
		// the GPU renderer writes the texture again: it is not drawable
		// until written(), and the draws that used it must be done
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return true;
		entry &e = found->second;
		if (!done(e.drawn_frame, wait))
			return false;
		e.drawable = false;
		return true;
	}

	virtual void destroy(int id) override
	{
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return;
		release(found->second);
		m_entries.erase(found);
	}

	// bgfx_shared_textures
	virtual void before_frame() override
	{
		for (auto &item : m_entries)
		{
			entry &e = item.second;
			if (!e.ready && bgfx::isValid(e.bgfx) && bgfx::overrideInternal(e.bgfx, uintptr_t(e.texture)))
				e.ready = true;
		}
	}

	virtual void after_frame() override
	{
		// the frame that drew shared textures ends with a fence
		bool drawn = false;
		for (auto &item : m_entries)
			drawn = drawn || item.second.drawn;
		if (!drawn)
			return;
		m_frame++;
		int const index = int(m_frame % SYNCS);
		if (m_syncs[index])
			m_gl.DeleteSync(m_syncs[index]);
		m_syncs[index] = m_gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		m_sync_frame[index] = m_frame;
		m_gl.Flush();
		for (auto &item : m_entries)
		{
			entry &e = item.second;
			if (e.drawn)
				e.drawn_frame = m_frame;
			e.drawn = false;
		}
	}

	virtual bgfx_texture_handle_provider *provider(int id, uint16_t width, uint16_t height, uint16_t rowpixels) override
	{
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return nullptr;
		entry &e = found->second;
		if (!e.ready || !e.drawable || (e.width != rowpixels) || (e.height != height) || (width > rowpixels))
			return nullptr;
		e.provider.m_handle = e.bgfx;
		e.provider.m_width = width;
		e.provider.m_height = height;
		e.provider.m_rowpixels = rowpixels;
		e.drawn = true;
		return &e.provider;
	}

private:
	struct entry
	{
		GLuint memory = 0;
		GLuint texture = 0;
		bgfx::TextureHandle bgfx = BGFX_INVALID_HANDLE;
		uint16_t width = 0;
		uint16_t height = 0;
		bool ready = false;     // the bgfx texture is overridden
		bool drawable = false;  // holds a frame the GPU renderer wrote
		bool drawn = false;     // drawn in the frame being built
		u64 drawn_frame = 0;    // last frame that drew it, 0 if none
		shared_provider provider;
	};

	shared_gl(gl_functions const &gl) : m_gl(gl) { }

	// true once the draws of frame are done on the GPU (with wait, waits
	// for them, a second at most)
	bool done(u64 frame, bool wait)
	{
		osd_ticks_t const start = osd_ticks();
		while (m_done < frame)
		{
			for (int i = 0; i < SYNCS; i++)
				if (m_syncs[i] && (m_sync_frame[i] > m_done))
				{
					GLenum const status = m_gl.ClientWaitSync(m_syncs[i], wait ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, 0);
					if ((status == GL_ALREADY_SIGNALED) || (status == GL_CONDITION_SATISFIED))
						m_done = std::max(m_done, m_sync_frame[i]);
				}
			if (m_done >= frame)
				break;
			if (!wait)
				return false;
			if (osd_ticks() - start > osd_ticks_per_second())
				return true;
			std::this_thread::yield();
		}
		return true;
	}

	void release(entry &e)
	{
		// bgfx only forgets the texture (shared, it does not delete it) when
		// its own is destroyed, at the next frame
		if (bgfx::isValid(e.bgfx))
			bgfx::destroy(e.bgfx);
		if (e.texture)
			m_gl.DeleteTextures(1, &e.texture);
		if (e.memory)
			m_gl.DeleteMemoryObjectsEXT(1, &e.memory);
		e = entry();
	}

	gl_functions m_gl;
	u8 m_uuid[16]{};
	std::map<int, entry> m_entries;
	int m_next_id = 1;
	static constexpr int SYNCS = 8;
	GLsync m_syncs[SYNCS]{};
	u64 m_sync_frame[SYNCS]{};     // frame each fence ends
	u64 m_frame = 0;               // frames that drew shared textures
	u64 m_done = 0;                // the last of them known done on the GPU
};

std::unique_ptr<shared_gl> s_gl;


// Vulkan: the memory of each frame image is imported in bgfx's own device
// (VK_KHR_external_memory_fd, enabled by bgfx where supported) as a BGRA8
// image, and bgfx's texture is overridden with it (bgfx keeps it in
// VK_IMAGE_LAYOUT_GENERAL).  bgfx waits for its command buffers before it
// reuses them, at most BGFX_CONFIG_MAX_FRAME_LATENCY frames later: the draws
// of a frame are done once that many more frames went through bgfx, which
// tells when a texture can be written again or its image freed.  bgfx
// samples the image in VK_IMAGE_LAYOUT_GENERAL with no ownership transfer:
// the GPU renderer's batch is done (waited for on the CPU) before bgfx
// submits the draws.

class shared_vulkan : public bgfx_shared_textures, public hires3d_gpu_sink
{
public:
	// nullptr when bgfx's device cannot import memory; threaded: bgfx renders
	// on our render thread, which overrides the textures (render_thread_work)
	static std::unique_ptr<shared_vulkan> create(bool threaded)
	{
		VkDevice const device = reinterpret_cast<VkDevice>(bgfx::getInternalData()->context);
		void *const library = device ? dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL) : nullptr;
		if (!library)
			return nullptr;
		std::unique_ptr<shared_vulkan> result(new shared_vulkan(library, device, threaded));
		if (!result->load() || !result->find_uuid())
			return nullptr;
		return result;
	}

	// on the render thread when threaded (no queue submission meanwhile)
	virtual ~shared_vulkan()
	{
		if (vkDeviceWaitIdle)
			vkDeviceWaitIdle(m_device);
		for (auto &item : m_entries)
			release(item.second, true);
		for (dead const &d : m_dead)
			free_image(d.image, d.memory);
		dlclose(m_library);
	}

	// hires3d_gpu_sink
	virtual void adapter_luid(u8 *luid) const override
	{
		std::memset(luid, 0, 8);
	}

	virtual int create(int width, int height, void *&handle) override
	{
		// textures come from import() here
		handle = nullptr;
		return 0;
	}

	virtual bool device_uuid(u8 *uuid) const override
	{
		std::memcpy(uuid, m_uuid, sizeof(m_uuid));
		return true;
	}

	virtual bool import_bgra() const override
	{
		return true;
	}

	virtual int import(int width, int height, int fd, u64 size, u32 memory_type) override
	{
		if ((width <= 0) || (height <= 0) || (width > 16384) || (height > 16384))
		{
			close(fd);
			return 0;
		}

		// the same image as the GPU renderer's, over its memory
		entry e;
		VkExternalMemoryImageCreateInfo external{ VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO };
		external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
		VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		info.pNext = &external;
		info.imageType = VK_IMAGE_TYPE_2D;
		info.format = VK_FORMAT_B8G8R8A8_UNORM;
		info.extent = { u32(width), u32(height), 1 };
		info.mipLevels = 1;
		info.arrayLayers = 1;
		info.samples = VK_SAMPLE_COUNT_1_BIT;
		info.tiling = VK_IMAGE_TILING_OPTIMAL;
		info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if (vkCreateImage(m_device, &info, nullptr, &e.image) != VK_SUCCESS)
		{
			close(fd);
			return 0;
		}
		VkMemoryRequirements requirements;
		vkGetImageMemoryRequirements(m_device, e.image, &requirements);
		VkMemoryDedicatedAllocateInfo dedicated{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
		dedicated.image = e.image;
		VkImportMemoryFdInfoKHR imported{ VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR };
		imported.pNext = &dedicated;
		imported.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
		imported.fd = fd;
		VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
		alloc.pNext = &imported;
		alloc.allocationSize = std::max<VkDeviceSize>(size, requirements.size);
		alloc.memoryTypeIndex = memory_type;
		if (!(requirements.memoryTypeBits & (1U << memory_type)) || (vkAllocateMemory(m_device, &alloc, nullptr, &e.memory) != VK_SUCCESS))
		{
			// the descriptor is only taken by a successful import
			close(fd);
			free_image(e.image, VK_NULL_HANDLE);
			return 0;
		}
		if (vkBindImageMemory(m_device, e.image, e.memory, 0) != VK_SUCCESS)
		{
			free_image(e.image, e.memory);
			return 0;
		}

		// bgfx makes its texture at the next frame, and it is overridden then
		// (on the render thread when threaded)
		uint64_t const flags = BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP | BGFX_SAMPLER_MIN_POINT | BGFX_SAMPLER_MAG_POINT | BGFX_SAMPLER_MIP_POINT;
		e.bgfx = bgfx::createTexture2D(uint16_t(width), uint16_t(height), false, 1, bgfx::TextureFormat::BGRA8, flags);
		e.width = uint16_t(width);
		e.height = uint16_t(height);
		std::lock_guard<std::mutex> guard(m_lock);
		int const id = m_next_id++;
		m_entries.emplace(id, e);
		return id;
	}

	virtual bool ready(int id) const override
	{
		std::lock_guard<std::mutex> guard(m_lock);
		auto const found = m_entries.find(id);
		return (found != m_entries.end()) && found->second.ready;
	}

	virtual void written(int id) override
	{
		std::lock_guard<std::mutex> guard(m_lock);
		auto const found = m_entries.find(id);
		if (found != m_entries.end())
			found->second.drawable = true;
	}

	virtual bool idle(int id, bool wait) override
	{
		// the GPU renderer writes the texture again: it is not drawable
		// until written(), and the draws that used it must be done
		std::unique_lock<std::mutex> guard(m_lock);
		auto found = m_entries.find(id);
		if (found == m_entries.end())
			return true;
		if (!done(found->second.drawn_frame))
		{
			if (!wait)
				return false;

			// the device must be idle while nothing is submitted: on the render
			// thread when it is ours (without the lock, which it takes)
			u64 const frame = m_frame;
			guard.unlock();
			run_on_render_thread([this] () { vkDeviceWaitIdle(m_device); });
			guard.lock();
			m_waited = std::max(m_waited, frame);
			found = m_entries.find(id);
			if (found == m_entries.end())
				return true;
		}
		found->second.drawable = false;
		return true;
	}

	virtual void destroy(int id) override
	{
		std::lock_guard<std::mutex> guard(m_lock);
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return;
		release(found->second, false);
		m_entries.erase(found);
	}

	// bgfx_shared_textures
	virtual void before_frame() override
	{
		if (!m_threaded)
			override_textures();
	}

	// the bgfx textures, released on the API thread before the sink is freed
	// (on the render thread when threaded)
	void destroy_bgfx_textures()
	{
		std::lock_guard<std::mutex> guard(m_lock);
		for (auto &item : m_entries)
		{
			entry &e = item.second;
			if (bgfx::isValid(e.bgfx))
				bgfx::destroy(e.bgfx);
			e.bgfx = BGFX_INVALID_HANDLE;
			e.ready = false;
		}
	}

	// on the render thread, between two frames (threaded)
	void render_thread_work()
	{
		if (m_threaded)
			override_textures();
	}

	virtual void after_frame() override
	{
		// every frame counts: bgfx waits for them in turn
		std::lock_guard<std::mutex> guard(m_lock);
		m_frame++;
		for (auto &item : m_entries)
		{
			entry &e = item.second;
			if (e.drawn)
				e.drawn_frame = m_frame;
			e.drawn = false;
		}

		// the images bgfx can no longer use
		m_dead.erase(std::remove_if(m_dead.begin(), m_dead.end(), [this] (dead const &d)
		{
			if (!done(d.frame))
				return false;
			free_image(d.image, d.memory);
			return true;
		}), m_dead.end());
	}

	virtual bgfx_texture_handle_provider *provider(int id, uint16_t width, uint16_t height, uint16_t rowpixels) override
	{
		std::lock_guard<std::mutex> guard(m_lock);
		auto const found = m_entries.find(id);
		if (found == m_entries.end())
			return nullptr;
		entry &e = found->second;
		if (!e.ready || !e.drawable || (e.width != rowpixels) || (e.height != height) || (width > rowpixels))
			return nullptr;
		e.provider.m_handle = e.bgfx;
		e.provider.m_width = width;
		e.provider.m_height = height;
		e.provider.m_rowpixels = rowpixels;
		e.drawn = true;
		return &e.provider;
	}

private:
	// bgfx's textures made since, overridden with the images (bgfx makes them
	// when it renders the frame that created them; the render thread)
	void override_textures()
	{
		std::lock_guard<std::mutex> guard(m_lock);
		for (auto &item : m_entries)
		{
			entry &e = item.second;
			if (!e.ready && bgfx::isValid(e.bgfx) && bgfx::overrideInternal(e.bgfx, uintptr_t(e.image)))
				e.ready = true;
		}
	}

	struct entry
	{
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		bgfx::TextureHandle bgfx = BGFX_INVALID_HANDLE;
		uint16_t width = 0;
		uint16_t height = 0;
		bool ready = false;     // the bgfx texture is overridden
		bool drawable = false;  // holds a frame the GPU renderer wrote
		bool drawn = false;     // drawn in the frame being built
		u64 drawn_frame = 0;    // last frame that drew it, 0 if none
		shared_provider provider;
	};

	// an image freed once bgfx is done with frame
	struct dead
	{
		VkImage image;
		VkDeviceMemory memory;
		u64 frame;
	};

	// frames bgfx keeps in flight (BGFX_CONFIG_MAX_FRAME_LATENCY in bgfx's
	// config.h, the most it allows), plus the one being built, plus the one
	// the render thread is rendering when it is not this thread
	static constexpr u64 LATENCY = 3 + 1;

	shared_vulkan(void *library, VkDevice device, bool threaded) : m_library(library), m_device(device), m_threaded(threaded), m_latency(LATENCY + (threaded ? 1 : 0)) { }

	bool load()
	{
		auto const get_device_proc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(m_library, "vkGetDeviceProcAddr"));
		if (!get_device_proc)
			return false;
		bool ok = true;
		auto const get = [this, get_device_proc, &ok] (auto &function, char const *name)
		{
			function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(get_device_proc(m_device, name));
			ok = ok && function;
		};
		get(vkCreateImage, "vkCreateImage");
		get(vkDestroyImage, "vkDestroyImage");
		get(vkGetImageMemoryRequirements, "vkGetImageMemoryRequirements");
		get(vkAllocateMemory, "vkAllocateMemory");
		get(vkFreeMemory, "vkFreeMemory");
		get(vkBindImageMemory, "vkBindImageMemory");
		get(vkDeviceWaitIdle, "vkDeviceWaitIdle");
		// only there when bgfx enabled VK_KHR_external_memory_fd
		PFN_vkVoidFunction const get_fd = get_device_proc(m_device, "vkGetMemoryFdKHR");
		return ok && get_fd;
	}

	// the UUID of the GPU bgfx draws on: the one with its vendor and device
	// IDs (two identical GPUs are told apart by the import failing)
	bool find_uuid()
	{
		auto const get_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(m_library, "vkGetInstanceProcAddr"));
		auto const create_instance = get_instance_proc ? reinterpret_cast<PFN_vkCreateInstance>(get_instance_proc(nullptr, "vkCreateInstance")) : nullptr;
		if (!create_instance)
			return false;
		VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
		app.pApplicationName = "mame3d";
		app.apiVersion = VK_API_VERSION_1_1;
		VkInstanceCreateInfo info{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
		info.pApplicationInfo = &app;
		VkInstance instance = VK_NULL_HANDLE;
		if (create_instance(&info, nullptr, &instance) != VK_SUCCESS)
			return false;
		auto const destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(get_instance_proc(instance, "vkDestroyInstance"));
		auto const enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(get_instance_proc(instance, "vkEnumeratePhysicalDevices"));
		auto const properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(get_instance_proc(instance, "vkGetPhysicalDeviceProperties2"));
		bool found = false;
		if (enumerate && properties2)
		{
			bgfx::Caps const *const caps = bgfx::getCaps();
			u32 count = 0;
			enumerate(instance, &count, nullptr);
			std::vector<VkPhysicalDevice> devices(count);
			enumerate(instance, &count, devices.data());
			for (VkPhysicalDevice physical : devices)
			{
				VkPhysicalDeviceIDProperties id{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
				VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
				properties.pNext = &id;
				properties2(physical, &properties);
				if ((properties.properties.vendorID == caps->vendorId) && (properties.properties.deviceID == caps->deviceId))
				{
					std::memcpy(m_uuid, id.deviceUUID, sizeof(m_uuid));
					found = true;
					break;
				}
			}
		}
		if (destroy_instance)
			destroy_instance(instance, nullptr);
		return found;
	}

	// true once bgfx is done with the draws of frame
	bool done(u64 frame) const
	{
		return !frame || (m_frame >= frame + m_latency) || (m_waited >= frame);
	}

	void free_image(VkImage image, VkDeviceMemory memory)
	{
		if (image)
			vkDestroyImage(m_device, image, nullptr);
		if (memory)
			vkFreeMemory(m_device, memory, nullptr);
	}

	void release(entry &e, bool now)
	{
		// bgfx only forgets the image (shared, it does not free it) when its
		// own texture is destroyed, at the next frame; frames still in flight
		// may sample it
		if (bgfx::isValid(e.bgfx))
			bgfx::destroy(e.bgfx);
		if (now)
			free_image(e.image, e.memory);
		else if (e.image || e.memory)
			m_dead.push_back(dead{ e.image, e.memory, m_frame + 1 });
		e = entry();
	}

	void *m_library;
	VkDevice m_device;
	bool const m_threaded;
	u64 const m_latency;
	mutable std::mutex m_lock;     // the entries, shared with the render thread
	PFN_vkCreateImage vkCreateImage = nullptr;
	PFN_vkDestroyImage vkDestroyImage = nullptr;
	PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
	PFN_vkAllocateMemory vkAllocateMemory = nullptr;
	PFN_vkFreeMemory vkFreeMemory = nullptr;
	PFN_vkBindImageMemory vkBindImageMemory = nullptr;
	PFN_vkDeviceWaitIdle vkDeviceWaitIdle = nullptr;
	u8 m_uuid[16]{};
	std::map<int, entry> m_entries;
	std::vector<dead> m_dead;
	int m_next_id = 1;
	u64 m_frame = 0;               // frames that went through bgfx
	u64 m_waited = 0;              // the device was idle after this frame
};

std::unique_ptr<shared_vulkan> s_vulkan;

void render_thread_hook()
{
	if (s_vulkan)
		s_vulkan->render_thread_work();
}

#endif // defined(_WIN32)

} // anonymous namespace


bgfx_shared_textures *bgfx_shared_textures::instance()
{
	return s_instance;
}


void bgfx_shared_textures::start_render_thread()
{
	if (s_render.thread.joinable())
		return;

	// renderFrame() before bgfx::init makes the caller bgfx's render thread
	s_render.thread = std::thread([] ()
	{
		bgfx::renderFrame(0);
		s_render.started = true;
		while (!s_render.stop)
		{
			render_thread_tick();
			if (bgfx::renderFrame(10) == bgfx::RenderFrame::NoContext)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	});
	while (!s_render.started)
		std::this_thread::yield();
}


bool bgfx_shared_textures::render_thread_running()
{
	return s_render.started;
}


void bgfx_shared_textures::start(bool render_thread)
{
	stop();
#if defined(_WIN32)
	if (bgfx::getRendererType() == bgfx::RendererType::Direct3D11)
	{
		auto *const device = reinterpret_cast<ID3D11Device *>(bgfx::getInternalData()->context);
		if (device)
		{
			s_d3d11 = std::make_unique<shared_d3d11>(device);
			s_instance = s_d3d11.get();
			hires3d_output::set_gpu_sink(s_d3d11.get());
			osd_printf_verbose("BGFX: frames of the GPU renderers can be drawn without read-back\n");
		}
	}
#else
	if (bgfx::getRendererType() == bgfx::RendererType::OpenGL)
	{
		s_gl = shared_gl::create();
		if (s_gl)
		{
			s_instance = s_gl.get();
			hires3d_output::set_gpu_sink(s_gl.get());
			osd_printf_verbose("BGFX: frames of the GPU renderers can be drawn without read-back (OpenGL)\n");
		}
		else
			osd_printf_verbose("BGFX: OpenGL cannot import the GPU renderers' memory (GL_EXT_memory_object_fd), frames are read back\n");
	}
	else if (bgfx::getRendererType() == bgfx::RendererType::Vulkan)
	{
		std::unique_ptr<shared_vulkan> sink = shared_vulkan::create(render_thread);
		if (sink)
		{
			{
				std::lock_guard<std::mutex> guard(s_sink_lock);
				s_vulkan = std::move(sink);
			}
			s_instance = s_vulkan.get();
			hires3d_output::set_gpu_sink(s_vulkan.get());
			osd_printf_verbose("BGFX: frames of the GPU renderers can be drawn without read-back (Vulkan, %s)\n", render_thread ? "bgfx on its own thread" : "bgfx on the emulation thread");
		}
		else
			osd_printf_verbose("BGFX: Vulkan cannot import the GPU renderers' memory (VK_KHR_external_memory_fd), frames are read back\n");
	}
#endif
}


void bgfx_shared_textures::stop()
{
#if defined(_WIN32)
	if (s_d3d11)
	{
		hires3d_output::set_gpu_sink(nullptr);
		s_instance = nullptr;
		s_d3d11.reset();
	}
#else
	if (s_gl || s_vulkan)
	{
		hires3d_output::set_gpu_sink(nullptr);
		s_instance = nullptr;
		s_gl.reset();

		// the render thread no longer works for it, and frees it between two
		// frames (its device idle while nothing is submitted)
		std::unique_ptr<shared_vulkan> sink;
		{
			std::lock_guard<std::mutex> guard(s_sink_lock);
			sink = std::move(s_vulkan);
		}
		if (sink)
		{
			sink->destroy_bgfx_textures();
			shared_vulkan *const raw = sink.release();
			run_on_render_thread([raw] () { delete raw; });
		}
	}
#endif
}
