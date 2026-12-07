// license:BSD-3-Clause
// copyright-holders:njz3
/***************************************************************************

    voodoo_vk.cpp

    Vulkan renderer for the Voodoo 1/2, Banshee and Voodoo 3 at a higher
    resolution (mame3d).

    Work is recorded on the CPU in emulation order (triangle records, CPU
    pixel writes, clears) and sent to the GPU in batches: every few
    thousand triangles without waiting, and when the display needs the
    front buffer, which waits for the image.  Each batch uploads its
    records, the new palettes and fog tables and the texture memory pages
    that changed, then replays the commands into the colour images,
    switching render passes when the target buffer changes.

***************************************************************************/

#include "emu.h"
#include "voodoo.h"

#include "vk3d_context.h"
#include "vk3d_share.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <vector>


namespace voodoo {

namespace {

#include "voodoo_vk_shaders/layout.h"

// shaders compiled with glslc from voodoo_vk_shaders (see NOTES.md)
u32 const s_tri_vert[] = {
#include "voodoo_vk_shaders/tri.vert.spv.inc"
};
u32 const s_tri_frag[] = {
#include "voodoo_vk_shaders/tri.frag.spv.inc"
};
// the same with a waterfall loop over the triangles of a wave (WATERFALL,
// SPIR-V 1.3): for the GPUs with subgroup ballot in fragment shaders
u32 const s_tri_wf_frag[] = {
#include "voodoo_vk_shaders/tri_wf.frag.spv.inc"
};
u32 const s_lfb_vert[] = {
#include "voodoo_vk_shaders/lfb.vert.spv.inc"
};
u32 const s_lfb_frag[] = {
#include "voodoo_vk_shaders/lfb.frag.spv.inc"
};
u32 const s_present_vert[] = {
#include "voodoo_vk_shaders/present.vert.spv.inc"
};
u32 const s_present_frag[] = {
#include "voodoo_vk_shaders/present.frag.spv.inc"
};
u32 const s_load_vert[] = {
#include "voodoo_vk_shaders/load.vert.spv.inc"
};
u32 const s_load_frag[] = {
#include "voodoo_vk_shaders/load.frag.spv.inc"
};
u32 const s_copy_comp[] = {
#include "voodoo_vk_shaders/copy.comp.spv.inc"
};

constexpr VkFormat COLOR_FORMAT = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;

// texture memory is uploaded in pages
constexpr u32 PAGE_SHIFT = 12;

// pipeline keys: triangles use the low bits (see triangle_key), the CPU
// pixel writes have their own
constexpr u32 KEY_BLEND = 1 << 0;           // + source factor << 1, destination factor << 5
constexpr u32 KEY_SRC_ALPHA_ONE = 1 << 9;
constexpr u32 KEY_DST_ALPHA_ONE = 1 << 10;
constexpr u32 KEY_DEPTH = 1 << 11;          // + depth function << 12
constexpr u32 KEY_DEPTH_WRITE = 1 << 15;
constexpr u32 KEY_RGB_WRITE = 1 << 16;
constexpr u32 KEY_ALPHA_WRITE = 1 << 17;
constexpr u32 KEY_LFB_COLOR = 0x80000000;
constexpr u32 KEY_LFB_DEPTH = 0x80000001;
constexpr u32 KEY_LOAD = 0x80000002;

// the copies of the colour buffers (0-2), then the narrow targets
constexpr int MAIN_TARGETS = 3;
constexpr int NARROW_TARGETS = 8;
constexpr int TARGETS = MAIN_TARGETS + NARROW_TARGETS;

enum command_type : u8 { CMD_TRIANGLES, CMD_CLEAR, CMD_LFB_COLOR, CMD_LFB_DEPTH, CMD_COPY, CMD_LOAD, CMD_MOVE };

struct command
{
	command_type type;
	s8 buffer;
	bool clear_color;
	bool clear_depth;
	u32 key;
	VkRect2D rect;      // scissor, or area to clear
	u32 first;          // first triangle or pixel
	u32 count;
	u32 color;          // clear colour
	float depth;        // clear depth
	u32 dest;           // copy: byte address of the first destination pixel
	u32 stride;         // copy: destination row stride in bytes
	s32 step;           // copy: source row of destination row y is rect.offset.y + y * step
	s32 to_x, to_y;     // move: destination corner (native pixels)
	u8 counted;         // triangles: 1 + the counting interval of their pixels, or 0
};

inline u32 float_bits(float value)
{
	u32 bits;
	std::memcpy(&bits, &value, sizeof(bits));
	return bits;
}

inline void put64(u32 *dest, s64 value)
{
	dest[0] = u32(value);
	dest[1] = u32(u64(value) >> 32);
}

VkBlendFactor src_factor(u32 code)
{
	switch (code)
	{
		case 1: return VK_BLEND_FACTOR_SRC_ALPHA;
		case 2: return VK_BLEND_FACTOR_DST_COLOR;
		case 3: return VK_BLEND_FACTOR_DST_ALPHA;
		case 4: return VK_BLEND_FACTOR_ONE;
		case 5: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		case 6: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
		case 7: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
		case 15: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
		default: return VK_BLEND_FACTOR_ZERO;
	}
}

VkBlendFactor dst_factor(u32 code)
{
	switch (code)
	{
		case 1: return VK_BLEND_FACTOR_SRC_ALPHA;
		case 2: return VK_BLEND_FACTOR_SRC_COLOR;
		case 3: return VK_BLEND_FACTOR_DST_ALPHA;
		case 4: return VK_BLEND_FACTOR_ONE;
		case 5: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
		case 7: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
		case 15: return VK_BLEND_FACTOR_SRC1_COLOR; // colour before fog
		default: return VK_BLEND_FACTOR_ZERO;
	}
}

} // anonymous namespace


//**************************************************************************
//  STATE
//**************************************************************************

struct voodoo_vk::impl : vk3d_context
{
	// a host buffer copied into a device buffer before drawing
	struct stream
	{
		buffer host;
		buffer device;
	};

	struct palette
	{
		rgb_t const *source;
		u32 index;
	};

	int scale = 1;

	VkRenderPass passes[4]{};   // colour cleared (1) or loaded, depth cleared (2) or loaded
	VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
	VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
	VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkShaderModule tri_vert = VK_NULL_HANDLE;
	VkShaderModule tri_frag = VK_NULL_HANDLE;
	VkShaderModule lfb_vert = VK_NULL_HANDLE;
	VkShaderModule lfb_frag = VK_NULL_HANDLE;
	VkShaderModule load_vert = VK_NULL_HANDLE;
	VkShaderModule load_frag = VK_NULL_HANDLE;
	std::unordered_map<u32, VkPipeline> pipelines;

	// CLUT pass: when the DAC table is not linear, the colour buffer is drawn
	// through it into the display image, which is read back instead
	VkRenderPass present_pass = VK_NULL_HANDLE;
	VkDescriptorSetLayout present_set_layout = VK_NULL_HANDLE;
	VkPipelineLayout present_layout = VK_NULL_HANDLE;
	VkDescriptorPool present_pool = VK_NULL_HANDLE;
	VkDescriptorSet present_sets[3]{};
	VkSampler present_sampler = VK_NULL_HANDLE;
	VkPipeline present_pipeline = VK_NULL_HANDLE;
	image display;
	image move_scratch; // a move within a colour buffer goes through it
	VkFramebuffer display_framebuffer = VK_NULL_HANDLE;

	// 2D blits out of a colour buffer into the texture memory (copy.comp);
	// the pages they write hold data the emulated memory lacks until they
	// are downloaded
	VkDescriptorSetLayout copy_set_layout = VK_NULL_HANDLE;
	VkPipelineLayout copy_layout = VK_NULL_HANDLE;
	VkDescriptorPool copy_pool = VK_NULL_HANDLE;
	VkDescriptorSet copy_sets[TARGETS]{};
	VkShaderModule copy_module = VK_NULL_HANDLE;   // owned by vk3d_context
	VkPipeline copy_pipeline = VK_NULL_HANDLE;
	struct copy_area { u32 dest, stride, bytes, rows; };
	std::vector<copy_area> gpu_areas; // written since the last download
	std::vector<u8> gpu_pages;  // pages of TMU 0 they touch
	u32 gpu_page_count = 0;
	buffer download;            // host copy of the pages downloaded
	u32 copies = 0;
	u32 moves = 0;              // blits within a colour buffer
	u32 downloads = 0;
	osd_ticks_t download_wait_ticks = 0;
	u64 download_bytes = 0;
	buffer clut;                // 3 x 256 words
	bool clut_linear = true;

	// targets
	u32 rowpixels = 0;
	u32 rows = 0;
	int width = 0;
	int height = 0;
	image color[TARGETS];
	image depth;
	image narrow_depth;         // the narrow targets' own (their memory has its own aux buffer)
	VkFramebuffer framebuffers[TARGETS]{};
	bool color_ready[TARGETS]{};
	s32 target_width[TARGETS]{};   // image sizes (0: no image)
	s32 target_height[TARGETS]{};

	// narrow targets (render-to-texture into a narrower row width): drawn
	// on the GPU, loaded from the memory when it changed under them, and
	// their drawn area written back into the memory (as a copy) when the
	// drawing moves on
	struct narrow_state
	{
		u32 address = ~0U;      // byte address in the memory
		u32 rowpixels = 0;
		bool valid = false;     // the image holds the memory
		bool dirty = false;     // drawn since written back
		s32 left = 0, top = 0, right = 0, bottom = 0; // drawn area (target pixels, exclusive)
		u64 use = 0;
	};
	narrow_state narrow[NARROW_TARGETS];
	int active_narrow = -1;     // the target drawn into lately, if dirty
	u64 narrow_uses = 0;
	u32 narrow_loads = 0;
	u32 narrow_resolves = 0;
	bool depth_ready = false;
	bool narrow_depth_ready = false;
	// read-backs: a ring of host copies of colour buffers, shown directly by
	// the display (frame()) or copied (read()); the one shown last is kept
	struct readback_entry
	{
		vk3d_context::buffer host;
		bitmap_rgb32 view;      // over host, for the display
		int buffer = -1;        // colour buffer it holds, -1 if none
		u32 version = 0;        // version of that buffer
		int slot = -1;          // batch that copies it
		bool ready = false;     // copied and visible to the CPU
	};
	static constexpr int READBACKS = 3;
	readback_entry readback[READBACKS];
	int next_readback = 0;
	int last_readback = -1;     // entry of the last flush with a read-back
	int shown_readback = -1;    // entry given to the display by frame()
	u32 versions[TARGETS]{};    // bumped by every command that changes a colour buffer

	// textures of the display the buffers shown are copied into instead
	struct shared_copy
	{
		vk3d_share::target *target = nullptr;
		int buffer = -1;        // colour buffer it holds
		u32 version = 0;        // version of that buffer
		rectangle area;         // as asked by frame()
		s32 xoffs = 0;
		s32 yoffs = 0;
	};
	std::unique_ptr<vk3d_share> share;
	shared_copy last_shared;    // the last buffer copied into one
	u32 shared_frames = 0;

	// batch data: each batch copies its records, offsets, palettes and fog
	// tables, and pixels from its own host buffers into the device buffers;
	// up to SLOTS batches are in flight
	enum { DATA_RECORDS, DATA_OFFSETS, DATA_LOOKUP, DATA_PIXELS, DATA_COUNT };
	static constexpr int SLOTS = 3;
	struct slot
	{
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
		bool busy = false;
		buffer host[DATA_COUNT];
		buffer texels;          // texture memory pages the batch uploads
		u64 number = 0;         // batches are numbered from 1 as they are sent
		VkQueryPool queries = VK_NULL_HANDLE; // pixels written by counted triangles
		u32 queries_used = 0;
		u8 query_interval[1024];  // the counting interval of each query
	};
	slot slots[SLOTS];
	static constexpr u32 QUERIES = 1024;

	// pixel counters, by interval between two resets of the counters (a
	// ring): the shader's (VKC_* for each interval), the pixels written by
	// the triangles of the interval (occlusion queries of the finished
	// batches) and by fast fills; an interval is done when the batch that
	// holds its last triangles is
	struct interval
	{
		bool closed = false;
		u64 batch = 0;
		u64 written = 0;
		u32 fills = 0;
	};
	static constexpr int INTERVALS = 64;
	buffer counters;
	bool counting = false;
	bool counter_queries = false;
	interval intervals[INTERVALS];
	int current_interval = 0;
	u64 sent_batches = 0;
	u64 done_batches = 0;
	void harvest(slot &target);
	int next_slot = 0;
	buffer data[DATA_COUNT];
	stream tmu[2];              // texture memory on the GPU (host unused: the batches stage their uploads)
	bool descriptors_dirty = true;

	// texture memory
	u8 const *tmu_ram[2]{};
	u32 tmu_size[2]{};
	std::vector<u8> tmu_dirty[2];
	bool tmu_any_dirty[2]{};

	// texel tables, palettes and fog tables; the static tables come first
	rgb_t const *static_tables[7]{};
	std::vector<u32> lookup_data;
	bool static_uploaded = false;
	std::vector<palette> palettes;
	rgb_t const *last_texture[2]{};        // last palette of each TMU
	u32 last_texture_lookup[2]{};
	u8 fog_cache[128]{};
	u32 fog_index = ~0U;

	// pending work
	std::vector<u32> record_data;
	std::vector<u32> offset_data;
	size_t idle_check = 0;      // triangles in the batch when the GPU is next checked for idleness
	std::vector<u32> pixel_data;
	std::vector<command> commands;

	// pixels written through the LFB, gathered per kind (colour, depth) until
	// something else is drawn: games writing colour and depth together would
	// otherwise alternate them, one draw per pixel (Vapor TRX: 100k per batch)
	struct lfb_run
	{
		command cmd{};
		std::vector<u32> data;
		bool active = false;
	};
	lfb_run lfb_runs[2];
	bool textured_pending = false;

	// time spent waiting for the GPU, shown with -verbose
	osd_ticks_t wait_ticks = 0;
	osd_ticks_t tmu_wait_ticks = 0;     // of which before uploading texture memory
	osd_ticks_t native_wait_ticks = 0;  // of which reading back for the native frame buffer
	u32 flushes = 0;
	u32 readbacks = 0;
	u64 texture_bytes = 0;
	u32 direct_frames = 0;      // of which shared_frames from textures of the display
	u32 copied_frames = 0;
	u32 lut_frames = 0;
	u32 native_reads = 0;      // buffers copied back for the native frame buffer

	~impl();

	bool init(std::string &error);
	bool init_present(std::string &error);
	bool init_copy(std::string &error);
	void download_areas();
	void forget_areas();
	VkPipeline pipeline(u32 key);
	bool create_targets();
	void destroy_targets();
	bool ensure_stream(stream &s, VkDeviceSize bytes);
	bool ensure_host(buffer &buf, VkDeviceSize bytes);
	bool ensure_device(buffer &buf, VkDeviceSize bytes);
	void wait_slot(slot &target);
	void wait_all();
	void reset_batch();
	void complete(readback_entry &entry);
	int current_readback(int buffer);
	u32 lookup_index(int tmu, rasterizer_texture const &tex);
	u32 fog_table(u8 const *blend, u8 const *delta);
	void texture_block(u32 *block, int tmu, rasterizer_texture const &tex, u32 texmode, s64 const *iter);
	void add(command const &cmd, bool send = true);
	void lfb_pixel(int which, command const &templ, u32 xy, u16 value);
	void lfb_commit();
	VkRect2D clip(int buffer, s32 left, s32 top, s32 right, s32 bottom) const; // right/bottom exclusive
	void add_copy(int buffer, s32 sx, s32 sy, u32 width, u32 height, u32 dest, u32 stride);
	int narrow_target(u32 address, u32 rowpixels);
	bool create_narrow(int target);
	void destroy_narrow(int target);
	void leave_narrow();
	void send_when_due();
	void invalidate_narrow(u32 offset, u32 bytes, int except);
	void begin_pass(VkCommandBuffer cmd, int buffer);
	bool flush(int readback_index, bool wait, vk3d_share::target *shared = nullptr, s32 sx = 0, s32 sy = 0);
	bool failed = false;
	bool shared_holds(int buffer, rectangle const &area, s32 xoffs, s32 yoffs) const;
	void copy_shared(int buffer, rectangle const &area, s32 xoffs, s32 yoffs);
};


voodoo_vk::impl::~impl()
{
	if (narrow_loads || narrow_resolves)
		osd_printf_verbose("voodoo_vk: narrow targets drawn on the GPU: %u loads from the memory, %u write-backs\n", narrow_loads, narrow_resolves);
	if (copies || downloads)
		osd_printf_verbose("voodoo_vk: %u blits on the GPU (%u within a buffer), %u downloads of their memory (%.1f MB, %.1f ms waiting)\n", copies + moves, moves, downloads, download_bytes / 1048576.0, download_wait_ticks * 1000.0 / osd_ticks_per_second());
	if (flushes)
		osd_printf_verbose("voodoo_vk: of the waits, %.1f ms before texture uploads, %.1f ms reading back for the native frame buffer\n", tmu_wait_ticks * 1000.0 / osd_ticks_per_second(), native_wait_ticks * 1000.0 / osd_ticks_per_second());
	if (flushes)
		osd_printf_verbose("voodoo_vk: %dx%d images, %u batches, %u read-backs, %.1f ms waiting for the GPU (%.2f ms per batch), %.1f MB of textures uploaded, %u updates shown directly (%u from textures of the display), %u copied, %u through the CLUT, %u for the native frame buffer\n",
				width, height, flushes, readbacks, wait_ticks * 1000.0 / osd_ticks_per_second(), wait_ticks * 1000.0 / osd_ticks_per_second() / flushes, texture_bytes / 1048576.0, direct_frames, shared_frames, copied_frames, lut_frames, native_reads);
	if (device && vkDestroyDevice)
	{
		vkDeviceWaitIdle(device);
		destroy_targets();
		for (slot &target : slots)
		{
			for (buffer &buf : target.host)
				destroy_buffer(buf);
			destroy_buffer(target.texels);
			if (target.fence)
				vkDestroyFence(device, target.fence, nullptr);
			if (target.queries)
				vkDestroyQueryPool(device, target.queries, nullptr);
		}
		destroy_buffer(counters);
		for (buffer &buf : data)
			destroy_buffer(buf);
		for (stream &s : tmu)
		{
			destroy_buffer(s.host);
			destroy_buffer(s.device);
		}
		for (auto const &entry : pipelines)
			vkDestroyPipeline(device, entry.second, nullptr);
		if (present_pipeline)
			vkDestroyPipeline(device, present_pipeline, nullptr);
		if (copy_pipeline)
			vkDestroyPipeline(device, copy_pipeline, nullptr);
		if (copy_layout)
			vkDestroyPipelineLayout(device, copy_layout, nullptr);
		if (copy_pool)
			vkDestroyDescriptorPool(device, copy_pool, nullptr);
		if (copy_set_layout)
			vkDestroyDescriptorSetLayout(device, copy_set_layout, nullptr);
		destroy_buffer(download);
		if (present_layout)
			vkDestroyPipelineLayout(device, present_layout, nullptr);
		if (present_pool)
			vkDestroyDescriptorPool(device, present_pool, nullptr);
		if (present_set_layout)
			vkDestroyDescriptorSetLayout(device, present_set_layout, nullptr);
		if (present_sampler)
			vkDestroySampler(device, present_sampler, nullptr);
		if (present_pass)
			vkDestroyRenderPass(device, present_pass, nullptr);
		destroy_buffer(clut);
		if (descriptor_pool)
			vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
		if (pipeline_layout)
			vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
		if (set_layout)
			vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
		for (VkRenderPass pass : passes)
			if (pass)
				vkDestroyRenderPass(device, pass, nullptr);
	}
}


bool voodoo_vk::impl::init(std::string &error)
{
	// 64-bit integers for the W and texture iterators, dual-source blending
	// for the colour-before-fog blend factor
	VkPhysicalDeviceFeatures wanted{};
	wanted.shaderInt64 = VK_TRUE;
	wanted.dualSrcBlend = VK_TRUE;
	wanted.occlusionQueryPrecise = VK_TRUE;
	if (!init_device(error, &wanted))
		return false;
	share = std::make_unique<vk3d_share>(*this);
	if (!enabled_features().shaderInt64 || !enabled_features().dualSrcBlend)
	{
		error = "the GPU lacks shaderInt64 or dualSrcBlend";
		return false;
	}

	// render passes: images stay in attachment layout between passes
	for (int variant = 0; variant < 4; variant++)
	{
		bool const clear_color = (variant & 1) != 0;
		bool const clear_depth = (variant & 2) != 0;
		VkAttachmentDescription attachments[2]{};
		attachments[0].format = COLOR_FORMAT;
		attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
		attachments[0].loadOp = clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachments[0].initialLayout = clear_color ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		attachments[1].format = DEPTH_FORMAT;
		attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
		attachments[1].loadOp = clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachments[1].initialLayout = clear_depth ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		VkAttachmentReference color_ref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
		VkAttachmentReference depth_ref{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
		VkSubpassDescription subpass{};
		subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		subpass.colorAttachmentCount = 1;
		subpass.pColorAttachments = &color_ref;
		subpass.pDepthStencilAttachment = &depth_ref;
		VkPipelineStageFlags const attachment_stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		VkAccessFlags const attachment_access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		VkSubpassDependency dependencies[2]{};
		dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		dependencies[0].dstSubpass = 0;
		dependencies[0].srcStageMask = attachment_stages | VK_PIPELINE_STAGE_TRANSFER_BIT;
		dependencies[0].dstStageMask = attachment_stages;
		dependencies[0].srcAccessMask = attachment_access | VK_ACCESS_TRANSFER_READ_BIT;
		dependencies[0].dstAccessMask = attachment_access;
		dependencies[1].srcSubpass = 0;
		dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		dependencies[1].srcStageMask = attachment_stages;
		dependencies[1].dstStageMask = attachment_stages | VK_PIPELINE_STAGE_TRANSFER_BIT;
		dependencies[1].srcAccessMask = attachment_access;
		dependencies[1].dstAccessMask = attachment_access | VK_ACCESS_TRANSFER_READ_BIT;
		VkRenderPassCreateInfo pass_info{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
		pass_info.attachmentCount = 2;
		pass_info.pAttachments = attachments;
		pass_info.subpassCount = 1;
		pass_info.pSubpasses = &subpass;
		pass_info.dependencyCount = 2;
		pass_info.pDependencies = dependencies;
		if (vkCreateRenderPass(device, &pass_info, nullptr, &passes[variant]) != VK_SUCCESS)
		{
			error = "vkCreateRenderPass failed";
			return false;
		}
	}

	// one set of storage buffers for everything, a small push constant block
	VkDescriptorSetLayoutBinding bindings[VKB_COUNT]{};
	for (int i = 0; i < VKB_COUNT; i++)
	{
		bindings[i].binding = i;
		bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[i].descriptorCount = 1;
		bindings[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	VkDescriptorSetLayoutCreateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = VKB_COUNT;
	set_info.pBindings = bindings;
	vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout);
	VkPushConstantRange push_range{ VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 };
	VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push_range;
	vkCreatePipelineLayout(device, &layout_info, nullptr, &pipeline_layout);
	VkDescriptorPoolSize pool_size{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VKB_COUNT };
	VkDescriptorPoolCreateInfo descriptor_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	descriptor_info.maxSets = 1;
	descriptor_info.poolSizeCount = 1;
	descriptor_info.pPoolSizes = &pool_size;
	vkCreateDescriptorPool(device, &descriptor_info, nullptr, &descriptor_pool);
	VkDescriptorSetAllocateInfo alloc{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	alloc.descriptorPool = descriptor_pool;
	alloc.descriptorSetCount = 1;
	alloc.pSetLayouts = &set_layout;
	if (vkAllocateDescriptorSets(device, &alloc, &set) != VK_SUCCESS)
	{
		error = "descriptor set allocation failed";
		return false;
	}

	tri_vert = create_module(s_tri_vert, sizeof(s_tri_vert));
	tri_frag = fragment_ballot() ? create_module(s_tri_wf_frag, sizeof(s_tri_wf_frag)) : create_module(s_tri_frag, sizeof(s_tri_frag));
	lfb_vert = create_module(s_lfb_vert, sizeof(s_lfb_vert));
	lfb_frag = create_module(s_lfb_frag, sizeof(s_lfb_frag));
	load_vert = create_module(s_load_vert, sizeof(s_load_vert));
	load_frag = create_module(s_load_frag, sizeof(s_load_frag));
	if (!tri_vert || !tri_frag || !lfb_vert || !lfb_frag || !load_vert || !load_frag)
	{
		error = "shader rejected";
		return false;
	}

	// a first pipeline checks that the shaders link
	if (!pipeline(KEY_RGB_WRITE) || !pipeline(KEY_LFB_COLOR))
	{
		error = "pipeline creation failed";
		return false;
	}
	if (!init_present(error))
		return false;
	if (!init_copy(error))
		return false;

	// command buffers and fences of the batches
	for (slot &target : slots)
	{
		VkCommandBufferAllocateInfo alloc_info{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
		alloc_info.commandPool = command_pool;
		alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		alloc_info.commandBufferCount = 1;
		VkFenceCreateInfo fence_info{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		if ((vkAllocateCommandBuffers(device, &alloc_info, &target.cmd) != VK_SUCCESS) ||
				(vkCreateFence(device, &fence_info, nullptr, &target.fence) != VK_SUCCESS))
		{
			error = "command buffer allocation failed";
			return false;
		}
	}

	// pixel counters, when the device counts exactly
	counter_queries = enabled_features().occlusionQueryPrecise && create_buffer(counters, INTERVALS * VKC_SIZE * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
	if (counters.handle)
		std::memset(counters.mapped, 0, INTERVALS * VKC_SIZE * 4);
	else if (!create_device_buffer(counters, INTERVALS * VKC_SIZE * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
	{
		error = "counter buffer creation failed";
		return false;
	}
	for (slot &target : slots)
	{
		VkQueryPoolCreateInfo query_info{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
		query_info.queryType = VK_QUERY_TYPE_OCCLUSION;
		query_info.queryCount = QUERIES;
		if (counter_queries && (vkCreateQueryPool(device, &query_info, nullptr, &target.queries) != VK_SUCCESS))
			counter_queries = false;
	}

	lookup_data.resize(VKL_STATIC_SIZE);
	return true;
}


bool voodoo_vk::impl::init_copy(std::string &error)
{
	VkDescriptorSetLayoutBinding bindings[2]{};
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	VkDescriptorSetLayoutCreateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = 2;
	set_info.pBindings = bindings;
	if (vkCreateDescriptorSetLayout(device, &set_info, nullptr, &copy_set_layout) != VK_SUCCESS)
	{
		error = "copy descriptor layout creation failed";
		return false;
	}
	VkPushConstantRange push_range{ VK_SHADER_STAGE_COMPUTE_BIT, 0, 36 };
	VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &copy_set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push_range;
	if (vkCreatePipelineLayout(device, &layout_info, nullptr, &copy_layout) != VK_SUCCESS)
	{
		error = "copy pipeline layout creation failed";
		return false;
	}
	VkDescriptorPoolSize pool_sizes[2]{ { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, TARGETS }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, TARGETS } };
	VkDescriptorPoolCreateInfo pool_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool_info.maxSets = TARGETS;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = pool_sizes;
	if (vkCreateDescriptorPool(device, &pool_info, nullptr, &copy_pool) != VK_SUCCESS)
	{
		error = "copy descriptor pool creation failed";
		return false;
	}
	VkDescriptorSetLayout layouts[TARGETS];
	std::fill(std::begin(layouts), std::end(layouts), copy_set_layout);
	VkDescriptorSetAllocateInfo alloc{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	alloc.descriptorPool = copy_pool;
	alloc.descriptorSetCount = TARGETS;
	alloc.pSetLayouts = layouts;
	if (vkAllocateDescriptorSets(device, &alloc, copy_sets) != VK_SUCCESS)
	{
		error = "copy descriptor set allocation failed";
		return false;
	}
	copy_module = create_module(s_copy_comp, sizeof(s_copy_comp));
	if (!copy_module)
	{
		error = "copy shader rejected";
		return false;
	}
	VkComputePipelineCreateInfo info{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	info.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = copy_module;
	info.stage.pName = "main";
	info.layout = copy_layout;
	if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &copy_pipeline) != VK_SUCCESS)
	{
		error = "copy pipeline creation failed";
		return false;
	}
	return true;
}


//-------------------------------------------------
//  download_areas - copy what the 2D blits wrote
//  on the GPU back into the emulated memory, only
//  their rows (the native rasterizer may have drawn
//  around them), waiting for the GPU
//-------------------------------------------------

void voodoo_vk::impl::forget_areas()
{
	gpu_areas.clear();
	std::fill(gpu_pages.begin(), gpu_pages.end(), 0);
	gpu_page_count = 0;
}


void voodoo_vk::impl::download_areas()
{
	// the pending work first, then a batch of copies out of the device buffer
	flush(-1, false);
	if (failed || !tmu[0].device.handle || gpu_areas.empty())
	{
		forget_areas();
		return;
	}
	std::vector<VkBufferCopy> regions;
	VkDeviceSize bytes = 0;
	for (copy_area const &area : gpu_areas)
		for (u32 row = 0; row < area.rows; row++)
		{
			VkDeviceSize const offset = area.dest + VkDeviceSize(row) * area.stride;
			if (!regions.empty() && (regions.back().srcOffset + regions.back().size == offset))
				regions.back().size += area.bytes;
			else
				regions.push_back({ offset, bytes, area.bytes });
			bytes += area.bytes;
		}
	if (download.size < bytes)
	{
		destroy_buffer(download);
		if (!create_buffer(download, std::max<VkDeviceSize>(bytes, 64 * 1024), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
		{
			failed = true;
			forget_areas();
			return;
		}
	}
	slot &sl = slots[next_slot];
	next_slot = (next_slot + 1) % SLOTS;
	wait_slot(sl);
	VkCommandBuffer const cmd = sl.cmd;
	vkResetCommandBuffer(cmd, 0);
	VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &begin);
	VkMemoryBarrier written{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	written.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &written, 0, nullptr, 0, nullptr);
	vkCmdCopyBuffer(cmd, tmu[0].device.handle, download.handle, u32(regions.size()), regions.data());
	VkMemoryBarrier host{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
	vkEndCommandBuffer(cmd);
	VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &cmd;
	vkResetFences(device, 1, &sl.fence);
	if (vkQueueSubmit(queue, 1, &submit, sl.fence) != VK_SUCCESS)
	{
		failed = true;
		forget_areas();
		return;
	}
	sl.busy = true;
	osd_ticks_t const w0 = wait_ticks;
	wait_slot(sl);
	download_wait_ticks += wait_ticks - w0;
	if (!download.coherent)
	{
		VkMappedMemoryRange range{ VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE };
		range.memory = download.memory;
		range.size = VK_WHOLE_SIZE;
		vkInvalidateMappedMemoryRanges(device, 1, &range);
	}

	// the emulated memory is the TMU memory given to set_tmu_memory
	u8 *const ram = const_cast<u8 *>(tmu_ram[0]);
	u8 const *const src = reinterpret_cast<u8 const *>(download.mapped);
	for (VkBufferCopy const &region : regions)
		std::memcpy(ram + region.srcOffset, src + region.dstOffset, region.size);
	forget_areas();
	downloads++;
	download_bytes += bytes;
}


bool voodoo_vk::impl::init_present(std::string &error)
{
	// render pass into the display image, left ready for the copy
	VkAttachmentDescription attachment{};
	attachment.format = COLOR_FORMAT;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	VkAttachmentReference color_ref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription subpass{};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color_ref;
	VkSubpassDependency dependencies[2]{};
	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].dstSubpass = 0;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].srcSubpass = 0;
	dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	VkRenderPassCreateInfo pass_info{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
	pass_info.attachmentCount = 1;
	pass_info.pAttachments = &attachment;
	pass_info.subpassCount = 1;
	pass_info.pSubpasses = &subpass;
	pass_info.dependencyCount = 2;
	pass_info.pDependencies = dependencies;
	if (vkCreateRenderPass(device, &pass_info, nullptr, &present_pass) != VK_SUCCESS)
	{
		error = "vkCreateRenderPass failed";
		return false;
	}

	// a colour buffer and the table, one set per colour buffer
	VkSamplerCreateInfo sampler_info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sampler_info.magFilter = VK_FILTER_NEAREST;
	sampler_info.minFilter = VK_FILTER_NEAREST;
	sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	vkCreateSampler(device, &sampler_info, nullptr, &present_sampler);
	VkDescriptorSetLayoutBinding bindings[2]{};
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	VkDescriptorSetLayoutCreateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = 2;
	set_info.pBindings = bindings;
	vkCreateDescriptorSetLayout(device, &set_info, nullptr, &present_set_layout);
	VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &present_set_layout;
	vkCreatePipelineLayout(device, &layout_info, nullptr, &present_layout);
	VkDescriptorPoolSize pool_sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 } };
	VkDescriptorPoolCreateInfo pool_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool_info.maxSets = 3;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = pool_sizes;
	vkCreateDescriptorPool(device, &pool_info, nullptr, &present_pool);
	VkDescriptorSetLayout const set_layouts[3] = { present_set_layout, present_set_layout, present_set_layout };
	VkDescriptorSetAllocateInfo alloc{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	alloc.descriptorPool = present_pool;
	alloc.descriptorSetCount = 3;
	alloc.pSetLayouts = set_layouts;
	if ((vkAllocateDescriptorSets(device, &alloc, present_sets) != VK_SUCCESS) ||
			!create_buffer(clut, 3 * 256 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false))
	{
		error = "CLUT pass allocation failed";
		return false;
	}

	VkShaderModule const vertex = create_module(s_present_vert, sizeof(s_present_vert));
	VkShaderModule const fragment = create_module(s_present_frag, sizeof(s_present_frag));
	if (!vertex || !fragment)
	{
		error = "shader rejected";
		return false;
	}
	VkPipelineShaderStageCreateInfo stages[2]{};
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertex;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragment;
	stages[1].pName = "main";
	VkPipelineVertexInputStateCreateInfo vertex_input{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo assembly{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo viewport{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineColorBlendAttachmentState blend{};
	blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	VkPipelineColorBlendStateCreateInfo blending{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	blending.attachmentCount = 1;
	blending.pAttachments = &blend;
	VkDynamicState const dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dynamic{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = dynamic_states;
	VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pColorBlendState = &blending;
	info.pDynamicState = &dynamic;
	info.layout = present_layout;
	info.renderPass = present_pass;
	if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &present_pipeline) != VK_SUCCESS)
	{
		error = "CLUT pipeline creation failed";
		return false;
	}
	return true;
}


VkPipeline voodoo_vk::impl::pipeline(u32 key)
{
	auto const found = pipelines.find(key);
	if (found != pipelines.end())
		return found->second;

	bool const lfb = (key & KEY_LFB_COLOR) != 0;
	VkPipelineShaderStageCreateInfo stages[2]{};
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = (key == KEY_LOAD) ? load_vert : lfb ? lfb_vert : tri_vert;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = (key == KEY_LOAD) ? load_frag : lfb ? lfb_frag : tri_frag;
	stages[1].pName = "main";

	VkPipelineVertexInputStateCreateInfo vertex_input{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo assembly{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo viewport{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	VkPipelineDepthStencilStateCreateInfo depth_state{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	VkPipelineColorBlendAttachmentState blend{};
	if ((key == KEY_LFB_COLOR) || (key == KEY_LOAD))
	{
		blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
	}
	else if (key == KEY_LFB_DEPTH)
	{
		depth_state.depthTestEnable = VK_TRUE;
		depth_state.depthWriteEnable = VK_TRUE;
		depth_state.depthCompareOp = VK_COMPARE_OP_ALWAYS;
	}
	else
	{
		// the Voodoo depth functions are in Vulkan order (never, <, =, <=, >, !=, >=, always)
		if (key & KEY_DEPTH)
		{
			depth_state.depthTestEnable = VK_TRUE;
			depth_state.depthWriteEnable = (key & KEY_DEPTH_WRITE) ? VK_TRUE : VK_FALSE;
			depth_state.depthCompareOp = VkCompareOp(BIT(key, 12, 3));
		}
		if (key & KEY_BLEND)
		{
			blend.blendEnable = VK_TRUE;
			blend.srcColorBlendFactor = src_factor(BIT(key, 1, 4));
			blend.dstColorBlendFactor = dst_factor(BIT(key, 5, 4));
			blend.colorBlendOp = VK_BLEND_OP_ADD;
			blend.srcAlphaBlendFactor = (key & KEY_SRC_ALPHA_ONE) ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
			blend.dstAlphaBlendFactor = (key & KEY_DST_ALPHA_ONE) ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
			blend.alphaBlendOp = VK_BLEND_OP_ADD;
		}
		if (key & KEY_RGB_WRITE)
			blend.colorWriteMask |= VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
		if (key & KEY_ALPHA_WRITE)
			blend.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
	}
	VkPipelineColorBlendStateCreateInfo blending{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	blending.attachmentCount = 1;
	blending.pAttachments = &blend;
	VkDynamicState const dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dynamic{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = dynamic_states;

	VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertex_input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth_state;
	info.pColorBlendState = &blending;
	info.pDynamicState = &dynamic;
	info.layout = pipeline_layout;
	info.renderPass = passes[0];
	VkPipeline result = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &result) != VK_SUCCESS)
		result = VK_NULL_HANDLE;
	pipelines.emplace(key, result);
	return result;
}


bool voodoo_vk::impl::create_targets()
{
	for (int i = 0; i < 3; i++)
	{
		if (!create_image(color[i], width, height, COLOR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
			return false;
		color_ready[i] = false;
		target_width[i] = width;
		target_height[i] = height;
	}
	if (!create_image(depth, width, height, DEPTH_FORMAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT))
		return false;
	depth_ready = false;
	if (!create_image(narrow_depth, width, height, DEPTH_FORMAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT))
		return false;
	narrow_depth_ready = false;
	for (int i = 0; i < 3; i++)
	{
		VkImageView const views[2] = { color[i].view, depth.view };
		VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
		info.renderPass = passes[0];
		info.attachmentCount = 2;
		info.pAttachments = views;
		info.width = width;
		info.height = height;
		info.layers = 1;
		if (vkCreateFramebuffer(device, &info, nullptr, &framebuffers[i]) != VK_SUCCESS)
			return false;
	}
	if (!create_image(move_scratch, width, height, COLOR_FORMAT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
		return false;
	// the CLUT pass reads a colour buffer and writes the display image
	if (!create_image(display, width, height, COLOR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
		return false;
	VkFramebufferCreateInfo display_info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	display_info.renderPass = present_pass;
	display_info.attachmentCount = 1;
	display_info.pAttachments = &display.view;
	display_info.width = width;
	display_info.height = height;
	display_info.layers = 1;
	if (vkCreateFramebuffer(device, &display_info, nullptr, &display_framebuffer) != VK_SUCCESS)
		return false;
	for (int i = 0; i < 3; i++)
	{
		VkDescriptorImageInfo image_info{ present_sampler, color[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkDescriptorBufferInfo buffer_info{ clut.handle, 0, VK_WHOLE_SIZE };
		VkWriteDescriptorSet writes[2]{ { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }, { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET } };
		writes[0].dstSet = present_sets[i];
		writes[0].dstBinding = 0;
		writes[0].descriptorCount = 1;
		writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[0].pImageInfo = &image_info;
		writes[1].dstSet = present_sets[i];
		writes[1].dstBinding = 1;
		writes[1].descriptorCount = 1;
		writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		writes[1].pBufferInfo = &buffer_info;
		vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
	}

	for (int i = 0; i < 3; i++)
	{
		VkDescriptorImageInfo image_info{ present_sampler, color[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
		write.dstSet = copy_sets[i];
		write.dstBinding = 0;
		write.descriptorCount = 1;
		write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		write.pImageInfo = &image_info;
		vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
	}

	for (readback_entry &entry : readback)
	{
		entry.buffer = -1;
		entry.version = 0;
		entry.slot = -1;
		entry.ready = false;
		if (!create_buffer(entry.host, VkDeviceSize(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
			return false;
	}
	last_readback = shown_readback = -1;
	return true;
}


void voodoo_vk::impl::destroy_targets()
{
	for (int i = 0; i < 3; i++)
	{
		if (framebuffers[i])
			vkDestroyFramebuffer(device, framebuffers[i], nullptr);
		framebuffers[i] = VK_NULL_HANDLE;
		destroy_image(color[i]);
		target_width[i] = target_height[i] = 0;
	}
	for (int i = MAIN_TARGETS; i < TARGETS; i++)
		destroy_narrow(i);
	active_narrow = -1;
	destroy_image(depth);
	destroy_image(narrow_depth);
	if (display_framebuffer)
		vkDestroyFramebuffer(device, display_framebuffer, nullptr);
	display_framebuffer = VK_NULL_HANDLE;
	destroy_image(display);
	destroy_image(move_scratch);
	for (readback_entry &entry : readback)
	{
		destroy_buffer(entry.host);
		entry.buffer = -1;
	}
	last_readback = shown_readback = -1;
	last_shared = shared_copy();
}


bool voodoo_vk::impl::ensure_stream(stream &s, VkDeviceSize bytes)
{
	// the batches stage what they upload (slot::texels): no host copy here
	if (s.device.size >= bytes)
		return true;
	vkDeviceWaitIdle(device);
	destroy_buffer(s.host);
	destroy_buffer(s.device);
	VkDeviceSize const size = std::max<VkDeviceSize>(bytes * 3 / 2, 64 * 1024);
	descriptors_dirty = true;
	return create_device_buffer(s.device, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
}


bool voodoo_vk::impl::ensure_host(buffer &buf, VkDeviceSize bytes)
{
	if (buf.size >= bytes)
		return true;
	destroy_buffer(buf);
	return create_buffer(buf, std::max<VkDeviceSize>(bytes * 3 / 2, 64 * 1024), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
}


bool voodoo_vk::impl::ensure_device(buffer &buf, VkDeviceSize bytes)
{
	if (buf.size >= bytes)
		return true;
	wait_all();
	destroy_buffer(buf);
	descriptors_dirty = true;
	return create_device_buffer(buf, std::max<VkDeviceSize>(bytes * 3 / 2, 64 * 1024), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
}


void voodoo_vk::impl::wait_slot(slot &target)
{
	if (!target.busy)
		return;
	osd_ticks_t const start = osd_ticks();
	if (vkWaitForFences(device, 1, &target.fence, VK_TRUE, ~u64(0)) != VK_SUCCESS)
		failed = true;
	wait_ticks += osd_ticks() - start;
	target.busy = false;
	done_batches = std::max(done_batches, target.number);
	harvest(target);
}


void voodoo_vk::impl::harvest(slot &target)
{
	// the pixels written by the counted triangles of a finished batch
	if (!target.queries_used)
		return;
	u64 results[QUERIES];
	if (vkGetQueryPoolResults(device, target.queries, 0, target.queries_used, sizeof(u64) * target.queries_used, results, sizeof(u64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
		for (u32 i = 0; i < target.queries_used; i++)
			intervals[target.query_interval[i]].written += results[i];
	target.queries_used = 0;
}


void voodoo_vk::impl::wait_all()
{
	for (slot &target : slots)
		wait_slot(target);
}


void voodoo_vk::impl::reset_batch()
{
	commands.clear();
	lfb_runs[0].active = lfb_runs[1].active = false;
	record_data.clear();
	offset_data.clear();
	idle_check = 0;
	pixel_data.clear();
	lookup_data.resize(VKL_STATIC_SIZE);
	palettes.clear();
	last_texture[0] = last_texture[1] = nullptr;
	fog_index = ~0U;
	textured_pending = false;
}


//-------------------------------------------------
//  lookup_index - lookup buffer word of the texel
//  table of a texture: one of the static tables,
//  or a palette copied once per batch
//-------------------------------------------------

u32 voodoo_vk::impl::lookup_index(int tmu, rasterizer_texture const &tex)
{
	static u32 const s_static_offset[7] = { VKL_RGB332, VKL_ALPHA8, VKL_INT8, VKL_AI44, VKL_RGB565, VKL_ARGB1555, VKL_ARGB4444 };
	rgb_t const *const table = tex.lookup();
	for (int i = 0; i < 7; i++)
		if (table == static_tables[i])
			return s_static_offset[i];

	// palettes are identified by their content: the renderer reuses its slots
	if ((table == last_texture[tmu]) && !std::memcmp(&lookup_data[last_texture_lookup[tmu]], table, 256 * sizeof(u32)))
		return last_texture_lookup[tmu];

	u32 index = ~0U;
	for (palette const &entry : palettes)
		if ((entry.source == table) && !std::memcmp(&lookup_data[entry.index], table, 256 * sizeof(u32)))
		{
			index = entry.index;
			break;
		}
	if (index == ~0U)
	{
		index = u32(lookup_data.size());
		lookup_data.resize(index + 256);
		std::memcpy(&lookup_data[index], table, 256 * sizeof(u32));
		palettes.push_back({ table, index });
	}
	last_texture[tmu] = table;
	last_texture_lookup[tmu] = index;
	return index;
}


u32 voodoo_vk::impl::fog_table(u8 const *blend, u8 const *delta)
{
	if ((fog_index != ~0U) && !std::memcmp(fog_cache, blend, 64) && !std::memcmp(fog_cache + 64, delta, 64))
		return fog_index;
	std::memcpy(fog_cache, blend, 64);
	std::memcpy(fog_cache + 64, delta, 64);
	fog_index = u32(lookup_data.size());
	for (int i = 0; i < 64; i++)
		lookup_data.push_back(delta[i] | (blend[i] << 8));
	return fog_index;
}


void voodoo_vk::impl::texture_block(u32 *block, int tmu, rasterizer_texture const &tex, u32 texmode, s64 const *iter)
{
	block[VKT_TEXMODE] = texmode;
	block[VKT_LOOKUP] = lookup_index(tmu, tex);
	block[VKT_WMASK] = tex.wmask();
	block[VKT_HMASK] = tex.hmask();
	block[VKT_LODMIN] = u32(s32(tex.lodmin()));
	block[VKT_LODMAX] = u32(s32(tex.lodmax()));
	block[VKT_LODBIAS] = u32(s32(tex.lodbias()));
	block[VKT_LODMASK] = tex.lodmask();
	block[VKT_DETAILMAX] = u32(tex.detailmax());
	block[VKT_DETAILBIAS] = u32(tex.detailbias());
	block[VKT_DETAILSCALE] = tex.detailscale();
	block[VKT_RAMMASK] = tex.ram_mask() | (tex.tiled() ? 0x80000000 : 0);
	for (int lod = 0; lod < 9; lod++)
		block[VKT_LODOFFSET + lod] = tex.lodoffset(lod);
	for (int i = 0; i < 9; i++)
		put64(&block[VKT_ST + 2 * i], iter[i]);
}


VkRect2D voodoo_vk::impl::clip(int buffer, s32 left, s32 top, s32 right, s32 bottom) const
{
	s32 const w = target_width[buffer], h = target_height[buffer];
	left = std::clamp<s32>(left, 0, w);
	right = std::clamp<s32>(right, left, w);
	top = std::clamp<s32>(top, 0, h);
	bottom = std::clamp<s32>(bottom, top, h);
	return { { left, top }, { u32(right - left), u32(bottom - top) } };
}


void voodoo_vk::impl::lfb_pixel(int which, command const &templ, u32 xy, u16 value)
{
	lfb_run &run = lfb_runs[which];
	if (run.active && ((run.cmd.buffer != templ.buffer) || std::memcmp(&run.cmd.rect, &templ.rect, sizeof(VkRect2D))))
		lfb_commit();
	if (!run.active)
	{
		run.cmd = templ;
		run.data.clear();
		run.data.reserve(65536);
		run.active = true;
	}
	run.data.push_back(xy);
	run.data.push_back(value);
	if (which == 0)
		versions[templ.buffer]++;   // read-backs of the buffer are out of date now
	if (lfb_runs[0].data.size() + lfb_runs[1].data.size() >= 2 * 262144)
	{
		lfb_commit();
		send_when_due();
	}
}


void voodoo_vk::impl::lfb_commit()
{
	// colour and depth written through the LFB never affect each other: their
	// order between them does not matter
	for (lfb_run &run : lfb_runs)
	{
		if (!run.active)
			continue;
		run.active = false;
		run.cmd.first = u32(pixel_data.size() / 2);
		run.cmd.count = u32(run.data.size() / 2);
		pixel_data.insert(pixel_data.end(), run.data.begin(), run.data.end());
		add(run.cmd, false);
	}
}


void voodoo_vk::impl::add(command const &cmd, bool send)
{
	// anything else drawn comes after the pixels written through the LFB
	if ((cmd.type != CMD_LFB_COLOR) && (cmd.type != CMD_LFB_DEPTH))
		lfb_commit();

	// drawing into a narrow target: the one drawn before is written back
	// first, and the memory loaded if it changed under the image
	bool const draw = (cmd.type == CMD_TRIANGLES) || (cmd.type == CMD_CLEAR) || (cmd.type == CMD_LFB_COLOR) || (cmd.type == CMD_LFB_DEPTH);
	if ((active_narrow >= 0) && (!draw || (cmd.buffer != active_narrow)))
		leave_narrow();
	if (draw && (cmd.buffer >= MAIN_TARGETS))
	{
		narrow_state &n = narrow[cmd.buffer - MAIN_TARGETS];
		if (!n.valid)
		{
			n.valid = true;
			command load{};
			load.type = CMD_LOAD;
			load.buffer = cmd.buffer;
			load.rect = clip(cmd.buffer, 0, 0, target_width[cmd.buffer], target_height[cmd.buffer]);
			load.first = u32(pixel_data.size() / 2);
			load.count = 1;
			pixel_data.push_back(n.address);
			pixel_data.push_back(n.rowpixels * 2);
			add(load);
			narrow_loads++;
		}
		if ((cmd.type != CMD_LFB_DEPTH) && ((cmd.type != CMD_CLEAR) || cmd.clear_color) && cmd.rect.extent.width && cmd.rect.extent.height)
		{
			s32 const left = cmd.rect.offset.x, top = cmd.rect.offset.y;
			s32 const right = left + s32(cmd.rect.extent.width), bottom = top + s32(cmd.rect.extent.height);
			if (!n.dirty)
			{
				n.left = left; n.top = top; n.right = right; n.bottom = bottom;
				n.dirty = true;
			}
			else
			{
				n.left = std::min(n.left, left); n.top = std::min(n.top, top);
				n.right = std::max(n.right, right); n.bottom = std::max(n.bottom, bottom);
			}
		}
		active_narrow = cmd.buffer;
	}

	if ((cmd.type != CMD_LFB_DEPTH) && (cmd.type != CMD_COPY))
		versions[cmd.buffer]++;

	// extend the previous command when nothing changes in between
	if (!commands.empty() && (cmd.type != CMD_CLEAR) && (cmd.type != CMD_COPY) && (cmd.type != CMD_MOVE))
	{
		command &last = commands.back();
		if ((last.type == cmd.type) && (last.buffer == cmd.buffer) && (last.key == cmd.key) && (last.counted == cmd.counted) &&
				(last.first + last.count == cmd.first) && !std::memcmp(&last.rect, &cmd.rect, sizeof(VkRect2D)))
		{
			last.count += cmd.count;
			if (send)
				send_when_due();
			return;
		}
	}
	commands.push_back(cmd);
	if (send)
		send_when_due();
}


void voodoo_vk::impl::send_when_due()
{
	// send a batch to the GPU without waiting when the GPU ran out of work
	// (checked every 64 triangles from 1024 on), else when it is large: each
	// batch costs the GPU a fixed time (its barriers flush the caches), so
	// while the GPU is busy the triangles wait in a larger batch
	size_t const triangles = offset_data.size();
	bool idle = false;
	if (triangles >= std::max<size_t>(idle_check, 1024))
	{
		idle_check = triangles + 64;
		slot const &last = slots[(next_slot + SLOTS - 1) % SLOTS];
		idle = !last.busy || (vkGetFenceStatus(device, last.fence) == VK_SUCCESS);
	}
	if (idle || (triangles >= 4096) || (pixel_data.size() >= 2 * 262144) || (lookup_data.size() >= VKL_STATIC_SIZE + 65536))
		flush(-1, false);
}


void voodoo_vk::impl::begin_pass(VkCommandBuffer cmd, int buffer)
{
	bool &dready = (buffer >= MAIN_TARGETS) ? narrow_depth_ready : depth_ready;
	int const variant = (color_ready[buffer] ? 0 : 1) | (dready ? 0 : 2);
	VkClearValue clears[2];
	clears[0].color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
	clears[1].depthStencil = { 0.0f, 0 };
	VkRenderPassBeginInfo pass{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
	pass.renderPass = passes[variant];
	pass.framebuffer = framebuffers[buffer];
	s32 const w = target_width[buffer], h = target_height[buffer];
	pass.renderArea = { { 0, 0 }, { u32(w), u32(h) } };
	pass.clearValueCount = 2;
	pass.pClearValues = clears;
	vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
	color_ready[buffer] = true;
	dready = true;

	VkViewport const viewport{ 0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f };
	vkCmdSetViewport(cmd, 0, 1, &viewport);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &set, 0, nullptr);
	struct { float inv_width, inv_height; s32 scale, pad; } const push = { 1.0f / w, 1.0f / h, scale, 0 };
	vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
}


//-------------------------------------------------
//  flush - send the pending work to the GPU, and
//  copy a buffer to the read-back buffer if asked;
//  waits for the GPU when reading back or asked
//-------------------------------------------------

bool voodoo_vk::impl::flush(int readback_index, bool wait, vk3d_share::target *shared, s32 sx, s32 sy)
{
	lfb_commit();
	if (commands.empty() && (readback_index < 0))
		return true;
	if (!width)
	{
		reset_batch();
		return false;
	}

	// the slot's host buffers are reused once its last batch is done
	int const slot_index = next_slot;
	slot &sl = slots[slot_index];
	next_slot = (next_slot + 1) % SLOTS;
	wait_slot(sl);

	// the read-back goes to the oldest entry that is not on display
	int rb = -1;
	if ((readback_index >= 0) && !shared)
	{
		for (int i = 0; (i < READBACKS) && (rb < 0); i++)
			if (((next_readback + i) % READBACKS) != shown_readback)
				rb = (next_readback + i) % READBACKS;
		next_readback = (rb + 1) % READBACKS;
		readback[rb].buffer = -1;
	}

	// size the buffers (a new device lookup buffer gets the static tables again)
	VkDeviceSize const bytes[DATA_COUNT] = {
			std::max<size_t>(record_data.size(), 1) * 4, std::max<size_t>(offset_data.size(), 1) * 4,
			lookup_data.size() * 4, std::max<size_t>(pixel_data.size(), 2) * 4 };
	VkBuffer const old_lookup = data[DATA_LOOKUP].handle;
	for (int i = 0; i < DATA_COUNT; i++)
		if (!ensure_device(data[i], bytes[i]) || !ensure_host(sl.host[i], bytes[i]))
		{
			failed = true;
			return false;
		}
	if (data[DATA_LOOKUP].handle != old_lookup)
		static_uploaded = false;
	size_t const lookup_start = static_uploaded ? VKL_STATIC_SIZE : 0;
	for (int i = 0; i < 2; i++)
	{
		VkBuffer const old_tmu = tmu[i].device.handle;
		if (tmu_size[i] && !ensure_stream(tmu[i], tmu_size[i]))
		{
			failed = true;
			return false;
		}
		if (tmu[i].device.handle != old_tmu)
		{
			std::fill(tmu_dirty[i].begin(), tmu_dirty[i].end(), 1);
			tmu_any_dirty[i] = true;
		}
	}
	std::memcpy(sl.host[DATA_RECORDS].mapped, record_data.data(), record_data.size() * 4);
	std::memcpy(sl.host[DATA_OFFSETS].mapped, offset_data.data(), offset_data.size() * 4);
	std::memcpy(reinterpret_cast<u32 *>(sl.host[DATA_LOOKUP].mapped) + lookup_start, &lookup_data[lookup_start], (lookup_data.size() - lookup_start) * 4);
	std::memcpy(sl.host[DATA_PIXELS].mapped, pixel_data.data(), pixel_data.size() * 4);
	for (buffer &buf : sl.host)
		flush_buffer(buf, 0, buf.size);

	// texture memory pages that changed, staged in the slot's own buffer:
	// the batches in flight keep theirs, so there is no waiting for them (the
	// barrier at the start of the batch orders the copies after their reads)
	std::vector<VkBufferCopy> tmu_regions[2];
	if (tmu_any_dirty[0] || tmu_any_dirty[1])
	{
		VkDeviceSize staged = 0;
		for (int i = 0; i < 2; i++)
			if (tmu_any_dirty[i])
				for (u32 page = 0; page < tmu_dirty[i].size(); page++)
					if (tmu_dirty[i][page])
						staged += VkDeviceSize(1) << PAGE_SHIFT;
		if (!ensure_host(sl.texels, staged))
		{
			failed = true;
			return false;
		}
		u8 *const host = reinterpret_cast<u8 *>(sl.texels.mapped);
		VkDeviceSize used = 0;
		for (int i = 0; i < 2; i++)
		{
			if (!tmu_any_dirty[i])
				continue;
			for (u32 page = 0; page < tmu_dirty[i].size(); page++)
			{
				if (!tmu_dirty[i][page])
					continue;
				VkDeviceSize const offset = VkDeviceSize(page) << PAGE_SHIFT;
				VkDeviceSize const size = std::min<VkDeviceSize>(VkDeviceSize(1) << PAGE_SHIFT, tmu_size[i] - offset);
				std::memcpy(host + used, tmu_ram[i] + offset, size);
				texture_bytes += size;
				VkBufferCopy *const last = tmu_regions[i].empty() ? nullptr : &tmu_regions[i].back();
				if (last && (last->srcOffset + last->size == used) && (last->dstOffset + last->size == offset))
					last->size += size;
				else
					tmu_regions[i].push_back({ used, offset, size });
				used += size;
				tmu_dirty[i][page] = 0;
			}
			tmu_any_dirty[i] = false;
		}
		flush_buffer(sl.texels, 0, used);
	}

	// point the descriptors at the device buffers (a missing TMU 1 reads
	// TMU 0); they cannot change under a batch in flight
	if (descriptors_dirty)
	{
		wait_all();
		buffer const *const sources[VKB_COUNT] = { &data[DATA_RECORDS], &data[DATA_OFFSETS], &data[DATA_LOOKUP], &tmu[0].device, tmu[1].device.handle ? &tmu[1].device : &tmu[0].device, &data[DATA_PIXELS], &counters };
		VkDescriptorBufferInfo infos[VKB_COUNT];
		VkWriteDescriptorSet writes[VKB_COUNT];
		for (int i = 0; i < VKB_COUNT; i++)
		{
			infos[i] = { sources[i]->handle, 0, VK_WHOLE_SIZE };
			writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
			writes[i].dstSet = set;
			writes[i].dstBinding = i;
			writes[i].descriptorCount = 1;
			writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[i].pBufferInfo = &infos[i];
		}
		vkUpdateDescriptorSets(device, VKB_COUNT, writes, 0, nullptr);
		if (tmu[0].device.handle)
		{
			VkDescriptorBufferInfo ram_info{ tmu[0].device.handle, 0, VK_WHOLE_SIZE };
			VkWriteDescriptorSet copy_writes[TARGETS];
			for (int i = 0; i < TARGETS; i++)
			{
				copy_writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
				copy_writes[i].dstSet = copy_sets[i];
				copy_writes[i].dstBinding = 1;
				copy_writes[i].descriptorCount = 1;
				copy_writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
				copy_writes[i].pBufferInfo = &ram_info;
			}
			vkUpdateDescriptorSets(device, TARGETS, copy_writes, 0, nullptr);
		}
		descriptors_dirty = false;
	}

	VkCommandBuffer const cmd = sl.cmd;
	vkResetCommandBuffer(cmd, 0);
	VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &begin);
	if (sl.queries)
		vkCmdResetQueryPool(cmd, sl.queries, 0, QUERIES);

	// uploads, once the previous batch is done reading the device buffers
	VkMemoryBarrier reused{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	reused.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	reused.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &reused, 0, nullptr, 0, nullptr);
	VkDeviceSize const copy_start[DATA_COUNT] = { 0, 0, lookup_start * 4, 0 };
	VkDeviceSize const copy_bytes[DATA_COUNT] = { record_data.size() * 4, offset_data.size() * 4, (lookup_data.size() - lookup_start) * 4, pixel_data.size() * 4 };
	for (int i = 0; i < DATA_COUNT; i++)
	{
		if (!copy_bytes[i])
			continue;
		VkBufferCopy const region{ copy_start[i], copy_start[i], copy_bytes[i] };
		vkCmdCopyBuffer(cmd, sl.host[i].handle, data[i].handle, 1, &region);
	}
	for (int i = 0; i < 2; i++)
		if (!tmu_regions[i].empty())
			vkCmdCopyBuffer(cmd, sl.texels.handle, tmu[i].device.handle, u32(tmu_regions[i].size()), tmu_regions[i].data());
	static_uploaded = true;
	VkMemoryBarrier uploaded{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	uploaded.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	uploaded.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &uploaded, 0, nullptr, 0, nullptr);

	// replay the commands
	int current = -1;
	u32 bound = ~0U;
	size_t skip_until = 0;
	bool skipping = false;
	bool query_open = false;
	u8 query_counted = 0;
	auto const close_query = [&] ()
	{
		if (query_open)
			vkCmdEndQuery(cmd, sl.queries, sl.queries_used - 1);
		query_open = false;
	};
	for (command const &c : commands)
	{
		if (skipping)
		{
			if (size_t(&c - commands.data()) < skip_until)
				continue;
			skipping = false;
			continue;
		}
		if (c.type == CMD_COPY)
		{
			// outside the render pass: the colour buffers are read as textures;
			// a run of copies shares the barriers
			close_query();
			if (current >= 0)
				vkCmdEndRenderPass(cmd);
			current = -1;
			bound = ~0U;
			size_t const first = size_t(&c - commands.data());
			size_t last = first;
			while ((last + 1 < commands.size()) && (commands[last + 1].type == CMD_COPY))
				last++;
			bool used[TARGETS]{};
			for (size_t i = first; i <= last; i++)
				used[commands[i].buffer] = color_ready[commands[i].buffer];
			VkImageMemoryBarrier barriers[TARGETS];
			u32 count = 0;
			for (int i = 0; i < TARGETS; i++)
				if (used[i])
				{
					VkImageMemoryBarrier &barrier = barriers[count++];
					barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
					barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					barrier.image = color[i].handle;
					barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
					barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
					barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
					barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
					barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
				}
			// the triangles before read the memory the copies write
			VkMemoryBarrier reads{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
			reads.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			reads.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
					VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &reads, 0, nullptr, count, barriers);
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, copy_pipeline);
			for (size_t i = first; i <= last; i++)
			{
				command const &copy = commands[i];
				if (!used[copy.buffer] || !copy.rect.extent.width || !copy.rect.extent.height)
					continue;
				// in order: a later copy into the same place wins
				if (i != first)
				{
					VkMemoryBarrier order{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
					order.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
					order.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
					vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &order, 0, nullptr, 0, nullptr);
				}
				vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, copy_layout, 0, 1, &copy_sets[copy.buffer], 0, nullptr);
				struct { s32 sx, sy; u32 width, height, dest, stride; s32 scale; u32 mask; s32 step; } const push = {
						copy.rect.offset.x, copy.rect.offset.y, copy.rect.extent.width, copy.rect.extent.height, copy.dest, copy.stride, scale, tmu_size[0] - 1, copy.step };
				vkCmdPushConstants(cmd, copy_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
				vkCmdDispatch(cmd, (copy.rect.extent.width * copy.rect.extent.height + 63) / 64, 1, 1);
			}
			// back to drawing; the triangles after read the memory written
			for (u32 i = 0; i < count; i++)
			{
				barriers[i].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
				barriers[i].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
				barriers[i].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
				barriers[i].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			}
			VkMemoryBarrier written{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
			written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
			written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
					VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
					0, 1, &written, 0, nullptr, count, barriers);
			skip_until = last;
			skipping = last > first;
			continue;
		}
		if (c.type == CMD_MOVE)
		{
			// outside the render pass, through the scratch image (the regions
			// of a copy within one image must not overlap)
			close_query();
			if (current >= 0)
				vkCmdEndRenderPass(cmd);
			current = -1;
			bound = ~0U;
			if (!color_ready[c.buffer])
			{
				begin_pass(cmd, c.buffer);
				vkCmdEndRenderPass(cmd);
			}
			u32 const w = c.rect.extent.width * scale, h = c.rect.extent.height * scale;
			VkImageMemoryBarrier barriers[2]{};
			for (VkImageMemoryBarrier &b : barriers)
			{
				b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
				b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
			}
			barriers[0].image = color[c.buffer].handle;
			barriers[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			barriers[0].oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			barriers[1].image = move_scratch.handle;
			barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			barriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
			VkImageCopy region{};
			region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			region.dstSubresource = region.srcSubresource;
			region.srcOffset = { c.rect.offset.x * scale, c.rect.offset.y * scale, 0 };
			region.extent = { w, h, 1 };
			vkCmdCopyImage(cmd, color[c.buffer].handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, move_scratch.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
			barriers[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			barriers[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
			region.srcOffset = { 0, 0, 0 };
			region.dstOffset = { c.to_x * scale, c.to_y * scale, 0 };
			vkCmdCopyImage(cmd, move_scratch.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, color[c.buffer].handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
			barriers[0].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			barriers[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
			barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barriers[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
					VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
					0, 0, nullptr, 0, nullptr, 1, barriers);
			continue;
		}
		if (c.buffer != current)
		{
			close_query();
			if (current >= 0)
				vkCmdEndRenderPass(cmd);
			begin_pass(cmd, c.buffer);
			current = c.buffer;
			bound = ~0U;
		}
		if (c.type == CMD_CLEAR)
		{
			VkClearAttachment attachments[2];
			u32 count = 0;
			if (c.clear_color)
			{
				attachments[count] = { VK_IMAGE_ASPECT_COLOR_BIT, 0, {} };
				attachments[count].clearValue.color = { { BIT(c.color, 16, 8) / 255.0f, BIT(c.color, 8, 8) / 255.0f, BIT(c.color, 0, 8) / 255.0f, 1.0f } };
				count++;
			}
			if (c.clear_depth)
			{
				attachments[count] = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, {} };
				attachments[count].clearValue.depthStencil = { c.depth, 0 };
				count++;
			}
			VkClearRect const rect{ c.rect, 0, 1 };
			if (count && rect.rect.extent.width && rect.rect.extent.height)
				vkCmdClearAttachments(cmd, count, attachments, 1, &rect);
			continue;
		}

		u32 const key = (c.type == CMD_TRIANGLES) ? c.key : (c.type == CMD_LFB_COLOR) ? KEY_LFB_COLOR : (c.type == CMD_LOAD) ? KEY_LOAD : KEY_LFB_DEPTH;
		VkPipeline const p = pipeline(key);
		if (!p || !c.rect.extent.width || !c.rect.extent.height)
			continue;
		if (key != bound)
		{
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
			bound = key;
		}
		if ((c.type == CMD_TRIANGLES) && c.counted)
		{
			// a query counts the pixels of one interval
			if (query_open && (query_counted != c.counted))
				close_query();
			if (!query_open && (sl.queries_used < QUERIES))
			{
				sl.query_interval[sl.queries_used] = c.counted - 1;
				vkCmdBeginQuery(cmd, sl.queries, sl.queries_used++, VK_QUERY_CONTROL_PRECISE_BIT);
				query_open = true;
				query_counted = c.counted;
			}
		}
		else
			close_query();
		vkCmdSetScissor(cmd, 0, 1, &c.rect);
		if (c.type == CMD_TRIANGLES)
			vkCmdDraw(cmd, c.count * 3, 1, c.first * 3, 0);
		else
			vkCmdDraw(cmd, c.count * 6, 1, c.first * 6, 0);
	}
	close_query();
	if (current >= 0)
		vkCmdEndRenderPass(cmd);

	// copy a colour buffer out
	if (readback_index >= 0)
	{
		if (!color_ready[readback_index])
		{
			begin_pass(cmd, readback_index);
			vkCmdEndRenderPass(cmd);
		}
		VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = color[readback_index].handle;
		barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		VkBufferImageCopy region{};
		region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		region.imageExtent = { u32(width), u32(height), 1 };
		if (!clut_linear)
		{
			// through the CLUT into the display image, which is copied out
			barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
			VkRenderPassBeginInfo pass{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
			pass.renderPass = present_pass;
			pass.framebuffer = display_framebuffer;
			pass.renderArea = { { 0, 0 }, { u32(width), u32(height) } };
			vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
			VkViewport const viewport{ 0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f };
			vkCmdSetViewport(cmd, 0, 1, &viewport);
			vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, present_pipeline);
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &present_sets[readback_index], 0, nullptr);
			vkCmdDraw(cmd, 3, 1, 0, 0);
			vkCmdEndRenderPass(cmd);
			barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
			if (shared)
				share->record(cmd, *shared, display.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sx, sy);
			else
				vkCmdCopyImageToBuffer(cmd, display.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback[rb].host.handle, 1, &region);
		}
		else
		{
			barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
			if (shared)
				share->record(cmd, *shared, color[readback_index].handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sx, sy);
			else
				vkCmdCopyImageToBuffer(cmd, color[readback_index].handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback[rb].host.handle, 1, &region);
			barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
		}
		if (!shared)
		{
			VkBufferMemoryBarrier host{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
			host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
			host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			host.buffer = readback[rb].host.handle;
			host.size = VK_WHOLE_SIZE;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host, 0, nullptr);
		}
	}
	if (counting)
	{
		// the counters are read by the host once the batch is done
		VkMemoryBarrier counted{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		counted.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
		counted.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &counted, 0, nullptr, 0, nullptr);
	}
	vkEndCommandBuffer(cmd);
	VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &cmd;
	vkResetFences(device, 1, &sl.fence);
	sl.number = ++sent_batches;
	bool const ok = vkQueueSubmit(queue, 1, &submit, sl.fence) == VK_SUCCESS;
	if (ok && shared)
		share->submitted(*shared, true);
	sl.busy = ok;
	flushes++;
	reset_batch();
	if (!ok)
	{
		failed = true;
		return false;
	}

	// the copy into the texture of the display is drawable once the batch is done
	if ((readback_index >= 0) && shared)
	{
		share->tag(*shared) = slot_index;
		last_shared.target = shared;
		last_shared.buffer = readback_index;
		last_shared.version = versions[readback_index];
	}

	// the read-back is ready once the batch is done
	if ((readback_index >= 0) && !shared)
	{
		readbacks++;
		readback_entry &entry = readback[rb];
		entry.buffer = readback_index;
		entry.version = versions[readback_index];
		entry.slot = slot_index;
		entry.ready = false;
		last_readback = rb;
	}
	if (wait)
		wait_slot(sl);
	return true;
}


//-------------------------------------------------
//  shared_holds - the last texture of the display
//  written holds the current image of a buffer
//  for this area
//-------------------------------------------------

bool voodoo_vk::impl::shared_holds(int buffer, rectangle const &area, s32 xoffs, s32 yoffs) const
{
	return last_shared.target && (last_shared.buffer == buffer) && (last_shared.version == versions[buffer]) &&
			(last_shared.area == area) && (last_shared.xoffs == xoffs) && (last_shared.yoffs == yoffs);
}


//-------------------------------------------------
//  copy_shared - copy the area of a buffer into a
//  texture of the display, if there is one
//-------------------------------------------------

void voodoo_vk::impl::copy_shared(int buffer, rectangle const &area, s32 xoffs, s32 yoffs)
{
	if ((area.left() < xoffs) || (area.right() - xoffs >= width) || (area.top() < yoffs) || (area.bottom() - yoffs >= height))
		return;
	vk3d_share::target *const shared = share->acquire(area);
	if (!shared)
		return;
	if (flush(buffer, false, shared, area.left() - xoffs, area.top() - yoffs))
	{
		last_shared.area = area;
		last_shared.xoffs = xoffs;
		last_shared.yoffs = yoffs;
	}
	else
		last_shared = shared_copy();
}


void voodoo_vk::impl::complete(readback_entry &entry)
{
	if (entry.ready)
		return;
	if (entry.slot >= 0)
		wait_slot(slots[entry.slot]);
	if (!entry.host.coherent)
	{
		VkMappedMemoryRange range{ VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE };
		range.memory = entry.host.memory;
		range.size = VK_WHOLE_SIZE;
		vkInvalidateMappedMemoryRanges(device, 1, &range);
	}
	entry.ready = true;
}


//-------------------------------------------------
//  current_readback - the read-back entry holding
//  the current image of a buffer, copied now if
//  no read-back has it yet
//-------------------------------------------------

int voodoo_vk::impl::current_readback(int buffer)
{
	int found = -1;
	for (int i = 0; i < READBACKS; i++)
		if ((readback[i].buffer == buffer) && (readback[i].version == versions[buffer]))
			found = i;
	if (found < 0)
	{
		if (!flush(buffer, false) || (last_readback < 0))
			return -1;
		found = last_readback;
	}
	complete(readback[found]);
	return found;
}


//**************************************************************************
//  PUBLIC INTERFACE
//**************************************************************************

std::unique_ptr<voodoo_vk> voodoo_vk::create(int scale, std::string &error)
{
	auto state = std::make_unique<impl>();
	state->scale = scale;
	if (!state->init(error))
		return nullptr;
	return std::unique_ptr<voodoo_vk>(new voodoo_vk(std::move(state)));
}


voodoo_vk::voodoo_vk(std::unique_ptr<impl> &&state)
	: m(std::move(state))
{
}


voodoo_vk::~voodoo_vk()
{
}


std::string const &voodoo_vk::device_name() const
{
	return m->name;
}


bool voodoo_vk::failed() const
{
	return m->failed;
}


void voodoo_vk::set_static_lookups(rgb_t const *const tables[7])
{
	static u32 const s_offset[7] = { VKL_RGB332, VKL_ALPHA8, VKL_INT8, VKL_AI44, VKL_RGB565, VKL_ARGB1555, VKL_ARGB4444 };
	static u32 const s_size[7] = { 256, 256, 256, 256, 65536, 65536, 65536 };
	for (int i = 0; i < 7; i++)
	{
		m->static_tables[i] = tables[i];
		std::memcpy(&m->lookup_data[s_offset[i]], tables[i], s_size[i] * sizeof(u32));
	}
	m->static_uploaded = false;
}


void voodoo_vk::set_tmu_memory(int tmu, u8 const *ram, u32 size)
{
	m->tmu_ram[tmu] = ram;
	m->tmu_size[tmu] = size;
	m->tmu_dirty[tmu].assign((size + (1 << PAGE_SHIFT) - 1) >> PAGE_SHIFT, 1);
	m->tmu_any_dirty[tmu] = true;
	if (tmu == 0)
	{
		m->gpu_areas.clear();
		m->gpu_pages.assign(m->tmu_dirty[0].size(), 0);
		m->gpu_page_count = 0;
	}
}


void voodoo_vk::tmu_written(int tmu, u8 const *ptr, u32 bytes)
{
	impl &s = *m;
	if (!s.tmu_ram[tmu] || (ptr < s.tmu_ram[tmu]) || (ptr + bytes > s.tmu_ram[tmu] + s.tmu_size[tmu]))
		return;

	// pages a 2D blit wrote on the GPU come back before the memory changes,
	// and the narrow targets in it are loaded again before they are drawn
	u32 const offset = u32(ptr - s.tmu_ram[tmu]);
	if (tmu == 0)
	{
		if (s.active_narrow >= 0)
			s.leave_narrow();
		s.invalidate_narrow(offset, bytes, -1);
	}
	if ((tmu == 0) && s.gpu_page_count)
		for (u32 page = offset >> PAGE_SHIFT; page <= ((offset + bytes - 1) >> PAGE_SHIFT); page++)
			if (s.gpu_pages[page])
			{
				s.download_areas();
				break;
			}

	// triangles already recorded must see the old texels
	if (s.textured_pending)
		s.flush(-1, false);
	for (u32 page = offset >> PAGE_SHIFT; page <= ((offset + bytes - 1) >> PAGE_SHIFT); page++)
		s.tmu_dirty[tmu][page] = 1;
	s.tmu_any_dirty[tmu] = true;
}


void voodoo_vk::tmu_reload()
{
	impl &s = *m;
	if (s.textured_pending)
		s.flush(-1, false);
	s.forget_areas();
	for (impl::narrow_state &n : s.narrow)
		n.valid = n.dirty = false;
	s.active_narrow = -1;
	for (int tmu = 0; tmu < 2; tmu++)
		if (s.tmu_ram[tmu])
		{
			std::fill(s.tmu_dirty[tmu].begin(), s.tmu_dirty[tmu].end(), 1);
			s.tmu_any_dirty[tmu] = true;
		}
}


void voodoo_vk::set_layout(u32 rowpixels, u32 rows)
{
	impl &s = *m;
	if ((rowpixels == s.rowpixels) && (rows == s.rows))
		return;
	if (s.active_narrow >= 0)
		s.leave_narrow();
	s.flush(-1, false);
	s.wait_all();
	s.destroy_targets();
	s.rowpixels = rowpixels;
	s.rows = rows;
	s.width = rowpixels * s.scale;
	s.height = rows * s.scale;
	if (!s.width || !s.height || !s.create_targets())
	{
		s.destroy_targets();
		s.width = s.height = 0;
	}
}


void voodoo_vk::triangle(int buffer, bool has_aux, poly_data const &poly, voodoo_renderer::vertex_t const *vert, triangle_state const &state)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer >= TARGETS) || !s.target_width[buffer])
		return;

	auto const fbzmode = poly.raster.fbzmode();
	auto const alphamode = poly.raster.alphamode();
	auto const fogmode = poly.raster.fogmode();
	u32 const generic = poly.raster.generic();
	bool const textured = (generic & (rasterizer_params::GENERIC_TEX0 | rasterizer_params::GENERIC_TEX1)) != 0;

	u32 const base = u32(s.record_data.size());
	s.record_data.resize(base + (textured ? VKR_SIZE_TEX : VKR_SIZE_NOTEX), 0);
	u32 *const r = &s.record_data[base];

	// the target rows are the frame buffer rows
	for (int i = 0; i < 3; i++)
	{
		float const y = fbzmode.y_origin() ? float(poly.yorigin + 1) - vert[i].y : vert[i].y;
		r[VKR_VX0 + 2 * i] = float_bits(vert[i].x);
		r[VKR_VX0 + 2 * i + 1] = float_bits(y);
	}
	r[VKR_AX] = u32(poly.ax);
	r[VKR_AY] = u32(poly.ay);
	r[VKR_YORIGIN] = u32(poly.yorigin);
	r[VKR_FBZCP] = poly.raster.fbzcp().raw();
	r[VKR_FBZMODE] = fbzmode.raw();
	r[VKR_ALPHAMODE] = alphamode.raw();
	r[VKR_FOGMODE] = fogmode.raw();
	r[VKR_GENERIC] = generic;
	r[VKR_COLOR0] = poly.color0;
	r[VKR_COLOR1] = poly.color1;
	r[VKR_CHROMAKEY] = poly.chromakey;
	r[VKR_CHROMARANGE] = state.chroma_range;
	r[VKR_FOGCOLOR] = poly.fogcolor;
	r[VKR_ZACOLOR] = poly.zacolor;
	r[VKR_STIPPLE] = poly.stipple;
	r[VKR_ALPHAREF] = poly.alpharef;
	r[VKR_FOGTABLE] = (fogmode.enable_fog() && !fogmode.fog_constant() && (fogmode.fog_zalpha() == 0)) ? s.fog_table(state.fogblend, state.fogdelta) : 0;
	r[VKR_MISC] = state.fogdelta_mask | (state.bilinear_mask << 8) | (s.counting ? (VKM_COUNT | (s.current_interval << VKM_INTERVAL_SHIFT)) : 0);
	r[VKR_TMUCONFIG] = state.tmu_config;
	s32 const start[5] = { poly.startr, poly.startg, poly.startb, poly.starta, poly.startz };
	s32 const ddx[5] = { poly.drdx, poly.dgdx, poly.dbdx, poly.dadx, poly.dzdx };
	s32 const ddy[5] = { poly.drdy, poly.dgdy, poly.dbdy, poly.dady, poly.dzdy };
	for (int i = 0; i < 5; i++)
	{
		r[VKR_START + i] = u32(start[i]);
		r[VKR_DDX + i] = u32(ddx[i]);
		r[VKR_DDY + i] = u32(ddy[i]);
	}
	put64(&r[VKR_W + 0], poly.startw);
	put64(&r[VKR_W + 2], poly.dwdx);
	put64(&r[VKR_W + 4], poly.dwdy);
	if (textured)
	{
		if (poly.tex0)
		{
			s64 const iter[9] = { poly.starts0, poly.startt0, poly.startw0, poly.ds0dx, poly.dt0dx, poly.dw0dx, poly.ds0dy, poly.dt0dy, poly.dw0dy };
			s.texture_block(&r[VKR_TMU0], 0, *poly.tex0, poly.raster.texmode0().raw(), iter);
		}
		if (poly.tex1)
		{
			s64 const iter[9] = { poly.starts1, poly.startt1, poly.startw1, poly.ds1dx, poly.dt1dx, poly.dw1dx, poly.ds1dy, poly.dt1dy, poly.dw1dy };
			s.texture_block(&r[VKR_TMU1], 1, *poly.tex1, poly.raster.texmode1().raw(), iter);
		}
		s.textured_pending = true;
	}

	// pipeline: blending, depth and write masks
	u32 key = 0;
	if (alphamode.alphablend())
	{
		key |= KEY_BLEND | (alphamode.srcrgbblend() << 1) | (alphamode.dstrgbblend() << 5);
		if (alphamode.srcalphablend() == 4)
			key |= KEY_SRC_ALPHA_ONE;
		if (alphamode.dstalphablend() == 4)
			key |= KEY_DST_ALPHA_ONE;
	}
	bool const planes = fbzmode.enable_alpha_planes();
	bool const depth_test = has_aux && !planes && fbzmode.enable_depthbuf();
	bool const depth_write = has_aux && !planes && fbzmode.aux_buffer_mask();
	if (depth_test || depth_write)
		key |= KEY_DEPTH | ((depth_test ? fbzmode.depth_function() : 7) << 12) | (depth_write ? KEY_DEPTH_WRITE : 0);
	if (fbzmode.rgb_buffer_mask())
		key |= KEY_RGB_WRITE;
	if (has_aux && planes && fbzmode.aux_buffer_mask())
		key |= KEY_ALPHA_WRITE;

	command cmd{};
	cmd.type = CMD_TRIANGLES;
	cmd.buffer = s8(buffer);
	cmd.key = key;
	cmd.counted = s.counting ? u8(s.current_interval + 1) : 0;
	// the clip rectangle is in the coordinates of the Y origin, as for a fast
	// fill: flipped to frame buffer rows with it
	s32 cliptop = poly.cliptop;
	s32 clipbottom = poly.clipbottom;
	if (fbzmode.y_origin())
	{
		s32 const flipped = poly.yorigin + 1 - clipbottom;
		clipbottom = poly.yorigin + 1 - cliptop;
		cliptop = flipped;
	}
	cmd.rect = fbzmode.enable_clipping()
			? s.clip(buffer, poly.clipleft, cliptop, poly.clipright, clipbottom)
			: s.clip(buffer, 0, 0, s.target_width[buffer], s.target_height[buffer]);
	cmd.first = u32(s.offset_data.size());
	cmd.count = 1;
	s.offset_data.push_back(base);
	s.add(cmd);
}


void voodoo_vk::fastfill(int buffer, bool has_aux, poly_data const &poly)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer >= TARGETS) || !s.target_width[buffer])
		return;

	auto const fbzmode = poly.raster.fbzmode();
	command cmd{};
	cmd.type = CMD_CLEAR;
	cmd.buffer = s8(buffer);
	cmd.clear_color = fbzmode.rgb_buffer_mask();
	cmd.clear_depth = fbzmode.aux_buffer_mask() && has_aux && !fbzmode.enable_alpha_planes();
	if (!cmd.clear_color && !cmd.clear_depth)
		return;

	// the clip rectangle is in screen rows: flip it with the Y origin
	s32 top = poly.cliptop;
	s32 bottom = poly.clipbottom;
	if (fbzmode.y_origin())
	{
		s32 const flipped = poly.yorigin + 1 - bottom;
		bottom = poly.yorigin + 1 - top;
		top = flipped;
	}
	cmd.rect = s.clip(buffer, poly.clipleft, top, poly.clipright, bottom);
	cmd.color = poly.color1;
	cmd.depth = float(poly.zacolor & 0xffff) * (1.0f / 65536.0f);
	s.add(cmd);
}


void voodoo_vk::write_color(int buffer, s32 x, s32 scry, u16 value)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width || (x < 0) || (scry < 0) || (x >= s32(s.rowpixels)) || (scry >= s32(s.rows)))
		return;

	// the next pixel of the run being gathered (games write whole frames)
	impl::lfb_run &run = s.lfb_runs[0];
	if (run.active && (run.cmd.buffer == buffer) && (run.data.size() < 2 * 131072))
	{
		run.data.push_back(u32(x) | (u32(scry) << 16));
		run.data.push_back(value);
		s.versions[buffer]++;
		return;
	}
	command cmd{};
	cmd.type = CMD_LFB_COLOR;
	cmd.buffer = s8(buffer);
	cmd.rect = s.clip(buffer, 0, 0, s.width, s.height);
	s.lfb_pixel(0, cmd, u32(x) | (u32(scry) << 16), value);
}


void voodoo_vk::write_depth(s32 x, s32 scry, u16 value)
{
	impl &s = *m;
	if (!s.width || (x < 0) || (scry < 0) || (x >= s32(s.rowpixels)) || (scry >= s32(s.rows)))
		return;

	// the next pixel of the run being gathered, through the same buffer
	impl::lfb_run &run = s.lfb_runs[1];
	if (run.active && (!s.lfb_runs[0].active || (s.lfb_runs[0].cmd.buffer == run.cmd.buffer)) && (run.data.size() < 2 * 131072))
	{
		run.data.push_back(u32(x) | (u32(scry) << 16));
		run.data.push_back(value);
		return;
	}

	// the depth image is shared by the main buffers: draw it through whichever
	// copy of a colour buffer is current (not a narrow target, which has its own)
	int const current = s.lfb_runs[0].active ? s.lfb_runs[0].cmd.buffer : s.lfb_runs[1].active ? s.lfb_runs[1].cmd.buffer : s.commands.empty() ? 0 : s.commands.back().buffer;
	command cmd{};
	cmd.type = CMD_LFB_DEPTH;
	cmd.buffer = ((current >= MAIN_TARGETS) || !s.target_width[current]) ? 0 : current;
	cmd.rect = s.clip(cmd.buffer, 0, 0, s.width, s.height);
	s.lfb_pixel(1, cmd, u32(x) | (u32(scry) << 16), value);
}


void voodoo_vk::fill_rows(int buffer, u32 first, u32 count, u16 value)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width)
		return;
	command cmd{};
	cmd.type = CMD_CLEAR;
	cmd.buffer = s8(buffer);
	cmd.clear_color = true;
	cmd.rect = s.clip(buffer, 0, first * s.scale, s.width, (first + count) * s.scale);
	cmd.color = rgbexpand<5,6,5>(value, 11, 5, 0);
	s.add(cmd);
}


bool voodoo_vk::read(int buffer, bitmap_rgb32 &dest, rectangle const &hclip, s32 xoffs, s32 yoffs, u8 const *lut)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width)
		return false;
	int const entry = s.current_readback(buffer);
	if (entry < 0)
		return false;

	u32 const *const image = reinterpret_cast<u32 const *>(s.readback[entry].host.mapped);
	if (lut)
		s.lut_frames++;
	else
		s.copied_frames++;
	for (s32 y = hclip.top(); y <= hclip.bottom(); y++)
	{
		u32 *const dst = &dest.pix(y);
		s32 const sy = y - yoffs;
		if ((sy < 0) || (sy >= s.height))
		{
			std::fill_n(&dst[hclip.left()], hclip.width(), rgb_t::black());
			continue;
		}
		// the columns inside the image, black around them
		s32 const left = std::clamp(hclip.left(), xoffs, xoffs + s.width);
		s32 const right = std::clamp(hclip.right() + 1, left, xoffs + s.width);
		std::fill(&dst[hclip.left()], &dst[left], rgb_t::black());
		std::fill(&dst[right], &dst[hclip.right() + 1], rgb_t::black());
		u32 const *const src = image + size_t(sy) * s.width - xoffs;
		if (!lut)
			std::copy(&src[left], &src[right], &dst[left]);
		else
		{
			for (s32 x = left; x < right; x++)
			{
				u32 const pixel = src[x];
				dst[x] = rgb_t(lut[BIT(pixel, 16, 8)], lut[256 + BIT(pixel, 8, 8)], lut[512 + BIT(pixel, 0, 8)]);
			}
		}
	}
	return true;
}

//-------------------------------------------------
//  add_copy - record a copy out of a target into
//  the memory, merged with the previous one when
//  it continues it; the rows it writes are only
//  up to date on the GPU
//-------------------------------------------------

void voodoo_vk::impl::add_copy(int buffer, s32 sx, s32 sy, u32 width, u32 height, u32 dest, u32 stride)
{
	lfb_commit();
	command *const last = commands.empty() ? nullptr : &commands.back();
	bool merged = false;
	if (last && (last->type == CMD_COPY) && (last->buffer == buffer) && (last->stride == stride) && (last->rect.offset.x == sx) &&
			(last->rect.extent.width == width) && (dest == last->dest + last->rect.extent.height * stride) && !gpu_areas.empty())
	{
		// the next rows of the previous copy, going down or up the source
		s32 const rows = s32(last->rect.extent.height);
		if ((last->step == 1) && (sy == last->rect.offset.y + rows))
		{
			last->rect.extent.height += height;
			gpu_areas.back().rows += height;
			merged = true;
		}
		else if ((height == 1) && (sy == last->rect.offset.y - rows) && ((last->step == -1) || (rows == 1)))
		{
			last->step = -1;
			last->rect.extent.height += 1;
			gpu_areas.back().rows += 1;
			merged = true;
		}
	}
	if (!merged)
	{
		command cmd{};
		cmd.type = CMD_COPY;
		cmd.buffer = s8(buffer);
		cmd.rect = { { sx, sy }, { width, height } };
		cmd.dest = dest;
		cmd.stride = stride;
		cmd.step = 1;
		add(cmd);
		gpu_areas.push_back({ dest, stride, width * 2, height });
	}
	for (u32 row = 0; row < height; row++)
	{
		u32 const first = (dest + row * stride) >> PAGE_SHIFT;
		u32 const lastpage = (dest + row * stride + width * 2 - 1) >> PAGE_SHIFT;
		for (u32 page = first; page <= lastpage; page++)
			if (!gpu_pages[page])
			{
				gpu_pages[page] = 1;
				gpu_page_count++;
			}
	}
}


//-------------------------------------------------
//  narrow targets
//-------------------------------------------------

bool voodoo_vk::impl::create_narrow(int target)
{
	narrow_state const &n = narrow[target - MAIN_TARGETS];
	s32 const w = s32(n.rowpixels) * scale;
	if (!create_image(color[target], w, height, COLOR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
		return false;
	// a depth image of their own (shared by the narrow targets, it is larger):
	// drawing one between the clear and the scene of the main frame (Police
	// 911's cabinet monitor) must not overwrite the depth of the main buffers
	VkImageView const views[2] = { color[target].view, narrow_depth.view };
	VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	info.renderPass = passes[0];
	info.attachmentCount = 2;
	info.pAttachments = views;
	info.width = w;
	info.height = height;
	info.layers = 1;
	if (vkCreateFramebuffer(device, &info, nullptr, &framebuffers[target]) != VK_SUCCESS)
		return false;
	VkDescriptorImageInfo image_info{ present_sampler, color[target].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
	VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
	write.dstSet = copy_sets[target];
	write.dstBinding = 0;
	write.descriptorCount = 1;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
	color_ready[target] = false;
	target_width[target] = w;
	target_height[target] = height;
	return true;
}


void voodoo_vk::impl::destroy_narrow(int target)
{
	if (framebuffers[target])
		vkDestroyFramebuffer(device, framebuffers[target], nullptr);
	framebuffers[target] = VK_NULL_HANDLE;
	destroy_image(color[target]);
	target_width[target] = target_height[target] = 0;
	narrow[target - MAIN_TARGETS] = narrow_state();
}


int voodoo_vk::impl::narrow_target(u32 address, u32 rowpixels)
{
	if (!width || !copy_pipeline || !tmu_ram[0] || !rowpixels || (rowpixels >= this->rowpixels))
		return -1;
	if (u64(address) + u64(rowpixels) * rows * 2 > tmu_size[0])
		return -1;
	int found = -1;
	for (int i = 0; i < NARROW_TARGETS; i++)
		if ((narrow[i].address == address) && (narrow[i].rowpixels == rowpixels) && target_width[MAIN_TARGETS + i])
			found = MAIN_TARGETS + i;
	if (found < 0)
	{
		// a free one, or the least recently used, written back first
		int victim = 0;
		for (int i = 0; i < NARROW_TARGETS; i++)
		{
			if (!target_width[MAIN_TARGETS + i])
			{
				victim = i;
				break;
			}
			if (narrow[i].use < narrow[victim].use)
				victim = i;
		}
		found = MAIN_TARGETS + victim;
		if (target_width[found])
		{
			if (active_narrow == found)
				leave_narrow();
			flush(-1, false);
			wait_all();
			destroy_narrow(found);
		}
		narrow_state &n = narrow[victim];
		n.address = address;
		n.rowpixels = rowpixels;
		if (!create_narrow(found))
		{
			destroy_narrow(found);
			return -1;
		}
	}
	narrow[found - MAIN_TARGETS].use = ++narrow_uses;
	return found;
}


void voodoo_vk::impl::leave_narrow()
{
	int const target = active_narrow;
	active_narrow = -1;
	if (target < 0)
		return;
	narrow_state &n = narrow[target - MAIN_TARGETS];
	if (!n.dirty)
		return;
	n.dirty = false;

	// the drawn area at the native resolution, written back as a copy
	s32 const left = n.left / scale, top = n.top / scale;
	s32 const right = std::min<s32>((n.right + scale - 1) / scale, n.rowpixels);
	s32 const bottom = std::min<s32>((n.bottom + scale - 1) / scale, rows);
	if ((left >= right) || (top >= bottom))
		return;
	u32 const stride = n.rowpixels * 2;
	u32 const dest = n.address + top * stride + left * 2;
	add_copy(target, left, top, right - left, bottom - top, dest, stride);
	narrow_resolves++;
	invalidate_narrow(dest, (bottom - top - 1) * stride + (right - left) * 2, target);
}


void voodoo_vk::impl::invalidate_narrow(u32 offset, u32 bytes, int except)
{
	for (int i = 0; i < NARROW_TARGETS; i++)
	{
		narrow_state &n = narrow[i];
		if ((MAIN_TARGETS + i == except) || (n.address == ~0U))
			continue;
		u64 const end = u64(n.address) + u64(n.rowpixels) * rows * 2;
		if ((u64(offset) + bytes > n.address) && (offset < end))
			n.valid = false;
	}
}


bool voodoo_vk::copy_to_memory(int buffer, s32 sx, s32 sy, u32 width, u32 height, u32 dest, u32 stride)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width || !s.copy_pipeline || !s.tmu_ram[0] || !width || !height ||
			(sx < 0) || (sy < 0) || (sx + width > s.rowpixels) || (sy + height > s.rows) || (stride & 1) || (dest & 1))
		return false;
	u64 const end = u64(dest) + u64(height - 1) * stride + width * 2;
	if (end > s.tmu_size[0])
		return false;

	// the pending uploads of these pages come before the copy (flush()); a
	// narrow target in that memory is loaded again before it is drawn
	s.copies++;
	s.add_copy(buffer, sx, sy, width, height, dest, stride);
	s.invalidate_narrow(dest, u32(end - dest), -1);
	return true;
}


bool voodoo_vk::count_pixels(bool enable)
{
	impl &s = *m;
	s.counting = enable && s.counter_queries;
	return s.counter_queries;
}


void voodoo_vk::count_boundary()
{
	impl &s = *m;
	if (!s.counting)
		return;

	// the last triangles of the interval are in the batch being built, or
	// in the last one sent
	impl::interval &closing = s.intervals[s.current_interval];
	closing.closed = true;
	closing.batch = s.commands.empty() ? s.sent_batches : (s.sent_batches + 1);

	// the next one starts from 0, once the GPU is done with its last use
	s.current_interval = (s.current_interval + 1) % impl::INTERVALS;
	impl::interval &next = s.intervals[s.current_interval];
	if (next.closed && (next.batch > s.done_batches))
		s.wait_all();
	next = impl::interval();
	std::memset(reinterpret_cast<u32 *>(s.counters.mapped) + s.current_interval * VKC_SIZE, 0, VKC_SIZE * 4);
}


bool voodoo_vk::count_fastfill(u32 pixels)
{
	impl &s = *m;
	if (!s.counting)
		return false;
	s.intervals[s.current_interval].fills += pixels;
	return true;
}


bool voodoo_vk::pixel_counts(u32 counts[5])
{
	impl &s = *m;
	if (!s.counter_queries)
		return false;

	// the batches the GPU finished, without waiting for the others
	for (impl::slot &target : s.slots)
		if (target.busy && (s.vkGetFenceStatus(s.device, target.fence) == VK_SUCCESS))
			s.wait_slot(target);

	// the last interval they complete
	for (int back = 1; back < impl::INTERVALS; back++)
	{
		int const index = (s.current_interval + impl::INTERVALS - back) % impl::INTERVALS;
		impl::interval const &done = s.intervals[index];
		if (!done.closed)
			return false;
		if (done.batch > s.done_batches)
			continue;
		u32 const *const c = reinterpret_cast<u32 const *>(s.counters.mapped) + index * VKC_SIZE;
		u64 const scale2 = u64(s.scale) * s.scale;
		u64 const in = c[VKC_IN] / scale2, written = done.written / scale2;
		u64 const chroma = c[VKC_CHROMA] / scale2, afunc = c[VKC_AFUNC] / scale2, stipple = c[VKC_STIPPLE] / scale2;
		u64 const passed = written + chroma + afunc + stipple;
		counts[0] = u32(in);
		counts[1] = u32(chroma);
		counts[2] = u32((in > passed) ? (in - passed) : 0);
		counts[3] = u32(afunc);
		counts[4] = u32(written + done.fills);
		return true;
	}
	return false;
}


bool voodoo_vk::move_within(int buffer, s32 sx, s32 sy, u32 width, u32 height, s32 dx, s32 dy)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width || !width || !height || (sx < 0) || (sy < 0) || (dx < 0) || (dy < 0) ||
			(sx + width > s.rowpixels) || (sy + height > s.rows) || (dx + width > s.rowpixels) || (dy + height > s.rows))
		return false;

	// strips moved by the same offset that continue the previous move (a
	// shift of rows: no strip reads what another wrote) are one move
	s.lfb_commit();
	if (!s.commands.empty())
	{
		command &last = s.commands.back();
		if ((last.type == CMD_MOVE) && (last.buffer == buffer) && (sy == dy) && (last.rect.offset.y == last.to_y) &&
				(last.rect.offset.x == sx) && (last.to_x == dx) && (last.rect.extent.width == width))
		{
			s32 const top = last.rect.offset.y, bottom = top + s32(last.rect.extent.height);
			if ((sy == bottom) || (sy + s32(height) == top))
			{
				last.rect.offset.y = last.to_y = std::min(top, sy);
				last.rect.extent.height += height;
				s.versions[buffer]++;
				return true;
			}
		}
	}
	command cmd{};
	cmd.type = CMD_MOVE;
	cmd.buffer = s8(buffer);
	cmd.rect = { { sx, sy }, { width, height } };
	cmd.to_x = dx;
	cmd.to_y = dy;
	s.add(cmd);
	s.moves++;
	return true;
}


int voodoo_vk::narrow_target(u32 address, u32 rowpixels)
{
	return m->narrow_target(address, rowpixels);
}


void voodoo_vk::fetch_memory(u32 offset, u32 bytes)
{
	impl &s = *m;
	if (!bytes || !s.tmu_ram[0] || (offset >= s.tmu_size[0]))
		return;
	if (s.active_narrow >= 0)
		s.leave_narrow();
	if (!s.gpu_page_count)
		return;
	u32 const last = std::min<u32>(offset + bytes - 1, s.tmu_size[0] - 1) >> PAGE_SHIFT;
	for (u32 page = offset >> PAGE_SHIFT; page <= last; page++)
		if (s.gpu_pages[page])
		{
			s.download_areas();
			return;
		}
}


bool voodoo_vk::memory_on_gpu() const
{
	return (m->gpu_page_count != 0) || (m->active_narrow >= 0);
}


bool voodoo_vk::read_native(int buffer, u16 *dest, u32 rowpixels, u32 rows)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width || !s.clut_linear || (rowpixels != s.rowpixels) || (rows > s.rows))
		return false;
	osd_ticks_t const w0 = s.wait_ticks;
	int const entry = s.current_readback(buffer);
	s.native_wait_ticks += s.wait_ticks - w0;
	if (entry < 0)
		return false;

	// one sample of each magnified pixel, truncated to 5-6-5 bits
	u32 const *const image = reinterpret_cast<u32 const *>(s.readback[entry].host.mapped);
	size_t const scale = s.scale;
	for (u32 y = 0; y < rows; y++)
	{
		u32 const *const src = image + y * scale * s.width;
		u16 *const dst = dest + size_t(y) * rowpixels;
		for (u32 x = 0; x < rowpixels; x++)
		{
			u32 const pixel = src[x * scale];
			dst[x] = u16((BIT(pixel, 19, 5) << 11) | (BIT(pixel, 10, 6) << 5) | BIT(pixel, 3, 5));
		}
	}
	s.native_reads++;
	return true;
}


void voodoo_vk::set_clut(u8 const *lut)
{
	impl &s = *m;
	u32 *const table = reinterpret_cast<u32 *>(s.clut.mapped);
	bool changed = (lut == nullptr) != s.clut_linear;
	if (lut)
		for (int i = 0; (i < 3 * 256) && !changed; i++)
			changed = (table[i] != lut[i]);
	if (!changed)
		return;

	// the batches in flight may read the table; the read-backs went through
	// the old one
	s.wait_all();
	if (lut)
		for (int i = 0; i < 3 * 256; i++)
			table[i] = lut[i];
	s.flush_buffer(s.clut, 0, s.clut.size);
	s.clut_linear = (lut == nullptr);
	for (impl::readback_entry &entry : s.readback)
		entry.buffer = -1;
	s.last_shared.target = nullptr;
}


void voodoo_vk::prefetch(int buffer, rectangle const &area, s32 xoffs, s32 yoffs)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width)
		return;

	// into a texture of the display when it can draw one
	if (s.shared_holds(buffer, area, xoffs, yoffs))
		return;
	s.copy_shared(buffer, area, xoffs, yoffs);
	if (s.shared_holds(buffer, area, xoffs, yoffs))
		return;
	for (impl::readback_entry const &entry : s.readback)
		if ((entry.buffer == buffer) && (entry.version == s.versions[buffer]))
			return;
	s.flush(buffer, false);
}


bitmap_rgb32 *voodoo_vk::frame(int buffer, rectangle const &area, s32 xoffs, s32 yoffs)
{
	impl &s = *m;
	if ((buffer < 0) || (buffer > 2) || !s.width)
		return nullptr;
	if ((area.left() < xoffs) || (area.right() - xoffs >= s.width) || (area.top() < yoffs) || (area.bottom() - yoffs >= s.height))
		return nullptr;

	// from a texture of the display when it can draw one; its batch is
	// waited for in frame_ready()
	if (!s.shared_holds(buffer, area, xoffs, yoffs))
		s.copy_shared(buffer, area, xoffs, yoffs);
	if (s.shared_holds(buffer, area, xoffs, yoffs))
	{
		s.direct_frames++;
		s.shared_frames++;
		return &s.share->bitmap(*s.last_shared.target);
	}

	int const index = s.current_readback(buffer);
	if (index < 0)
		return nullptr;

	// target pixel (x - xoffs, y - yoffs) at (x, y)
	impl::readback_entry &entry = s.readback[index];
	u32 *const base = reinterpret_cast<u32 *>(entry.host.mapped) - (ptrdiff_t(yoffs) * s.width + xoffs);
	entry.view.wrap(base, area.right() + 1, area.bottom() + 1, s.width);
	s.shown_readback = index;
	s.direct_frames++;
	return &entry.view;
}

void voodoo_vk::frame_ready(bitmap_rgb32 const *frame)
{
	impl &s = *m;
	if (vk3d_share::target *const shared = s.share->find(frame))
	{
		int const slot = s.share->tag(*shared);
		if (slot >= 0)
			s.wait_slot(s.slots[slot]);
	}
}


hires3d_output::gpu_texture voodoo_vk::shared_texture(bitmap_rgb32 const *frame)
{
	impl &s = *m;
	vk3d_share::target *const shared = s.share->find(frame);
	return shared ? s.share->texture(*shared) : hires3d_output::gpu_texture();
}

} // namespace voodoo
