// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    3dom2_te_vk.cpp

    Vulkan renderer for the Konami M2 Triangle Engine at a higher resolution
    (mame3d).

    Each frame buffer address the Triangle Engine draws into gets a colour
    image, each depth buffer address a depth image, both at the high
    resolution and kept between frames like the memory.  The lists'
    triangles are drawn into them in batches without waiting; a screen
    update showing one of them copies it to a display image placed (and
    pixel doubled) as the display unit places the lines, which is read back
    or handed to the display.

***************************************************************************/

#include "emu.h"
#include "3dom2_te_vk.h"

#include "vk3d_context.h"
#include "vk3d_share.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <vector>


namespace {

#include "3dom2_te_vk_shaders/layout.h"

// shaders compiled with glslc from 3dom2_te_vk_shaders (see NOTES.md)
u32 const s_tri_vert[] = {
#include "3dom2_te_vk_shaders/tri.vert.spv.inc"
};
u32 const s_tri_frag[] = {
#include "3dom2_te_vk_shaders/tri.frag.spv.inc"
};

constexpr VkFormat COLOR_FORMAT = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;
constexpr int SLOTS = 3;
constexpr int READBACKS = 3;
constexpr size_t BATCH_WORDS = 1 << 20;

enum command_type : u8 { CMD_TRIS, CMD_PRESENT, CMD_COPY, CMD_CLEAR };

struct command
{
	command_type type;
	int target;             // triangles: frame buffer pair; present: colour surface
	u32 key;                // triangles: KEY_*
	u32 first;              // triangles: first record; copy: region
	u32 count;
	int entry;              // copy: read-back entry
	vk3d_share::target *shared;
	VkImageBlit blit;       // present
};

struct push_constants
{
	float inv_width, inv_height;
	s32 scale_x, scale_y;           // ivec2: after the vec2, before base (alignment)
	u32 base;
};

} // anonymous namespace


struct m2_te_vk::impl : vk3d_context
{
	struct slot
	{
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
		bool busy = false;
		buffer host;
	};

	struct readback_entry
	{
		buffer host;
		bitmap_rgb32 view;
		int slot = -1;
		bool ready = false;
	};

	// a frame buffer or depth buffer copy
	struct surface
	{
		image img;
		int width = 0, height = 0;  // high-resolution pixels
		bool cleared = false;       // initialised on the GPU
		VkClearValue clear{};       // what it is cleared to (at the next pass)
	};

	// a colour and a depth surface drawn together
	struct target
	{
		u32 color, depth;
		VkFramebuffer framebuffer = VK_NULL_HANDLE;
		int width = 0, height = 0;
		int scale_x = 1;            // image pixels per frame buffer pixel, across
	};

	int scale = 1;
	bool failed = false;

	VkRenderPass passes[4]{};           // colour cleared | depth cleared << 1
	VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
	VkPipelineLayout layout = VK_NULL_HANDLE;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkShaderModule vertex = VK_NULL_HANDLE;
	VkShaderModule fragment = VK_NULL_HANDLE;
	std::map<u32, VkPipeline> pipelines;

	std::map<u32, surface> colors;      // by frame buffer address
	std::map<u32, surface> depths;      // by depth buffer address
	std::vector<target> targets;

	// the display's pixel doubling of each frame buffer it showed: their
	// copies are drawn that much wider, a pixel per screen pixel
	std::map<u32, int> hmul;

	image display;                      // the screen, at the high resolution
	int display_width = 0, display_height = 0;
	bool display_fresh = false;         // not yet in the general layout

	buffer data;
	bool descriptors_dirty = true;
	slot slots[SLOTS];
	int next_slot = 0;

	readback_entry readback[READBACKS];
	int readback_width = 0;
	int readback_height = 0;
	int next_readback = 0;
	int shown = -1;

	std::unique_ptr<vk3d_share> share;
	vk3d_share::target *finishing = nullptr;
	vk3d_share::target *shown_shared = nullptr;

	std::vector<u32> words;
	std::vector<VkBufferImageCopy> copies;
	std::vector<command> commands;

	// statistics, shown with -verbose
	osd_ticks_t wait_ticks = 0;
	u64 tri_count = 0;
	u32 flushes = 0;
	u32 frames = 0;

	~impl();

	bool init(std::string &error);
	VkPipeline pipeline(u32 key);
	surface *ensure_surface(std::map<u32, surface> &surfaces, u32 addr, int w, int h, bool depth);
	int ensure_target(u32 color, u32 depth, int w, int h);
	bool ensure_display(int w, int h);
	bool ensure_readback(int w, int h);
	void wait_slot(slot &target);
	void wait_all();
	int pick_entry();
	bool flush();
	void complete(readback_entry &entry);
	bitmap_rgb32 *show(int index, rectangle const &visible);
};


//**************************************************************************
//  SETUP
//**************************************************************************

m2_te_vk::impl::~impl()
{
	if (flushes)
		osd_printf_verbose("m2_te_vk: %u batches, %u frames, %u triangles, %.1f ms waiting for the GPU\n",
				flushes, frames, u32(tri_count), wait_ticks * 1000.0 / osd_ticks_per_second());
	if (device && vkDestroyDevice)
	{
		vkDeviceWaitIdle(device);
		for (target &t : targets)
			if (t.framebuffer)
				vkDestroyFramebuffer(device, t.framebuffer, nullptr);
		for (auto &s : colors)
			destroy_image(s.second.img);
		for (auto &s : depths)
			destroy_image(s.second.img);
		destroy_image(display);
		for (readback_entry &entry : readback)
			destroy_buffer(entry.host);
		for (slot &target : slots)
		{
			destroy_buffer(target.host);
			if (target.fence)
				vkDestroyFence(device, target.fence, nullptr);
		}
		destroy_buffer(data);
		for (auto &p : pipelines)
			vkDestroyPipeline(device, p.second, nullptr);
		if (layout)
			vkDestroyPipelineLayout(device, layout, nullptr);
		if (pool)
			vkDestroyDescriptorPool(device, pool, nullptr);
		if (set_layout)
			vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
		for (VkRenderPass pass : passes)
			if (pass)
				vkDestroyRenderPass(device, pass, nullptr);
	}
}


bool m2_te_vk::impl::init(std::string &error)
{
	// dual-source blending for the destination blender
	VkPhysicalDeviceFeatures wanted{};
	wanted.dualSrcBlend = VK_TRUE;
	if (!init_device(error, &wanted))
		return false;
	share = std::make_unique<vk3d_share>(*this);
	if (!enabled_features().dualSrcBlend)
	{
		error = "the GPU lacks dualSrcBlend";
		return false;
	}

	// render passes: the colour images stay in the general layout, so that
	// they can be copied out between passes; cleared on first use
	for (int variant = 0; variant < 4; variant++)
	{
		bool const clear_color = variant & 1;
		bool const clear_depth = variant & 2;
		VkAttachmentDescription attachments[2]{};
		attachments[0].format = COLOR_FORMAT;
		attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
		attachments[0].loadOp = clear_color ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachments[0].initialLayout = clear_color ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
		attachments[0].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
		attachments[1].format = DEPTH_FORMAT;
		attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
		attachments[1].loadOp = clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
		attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		attachments[1].initialLayout = clear_depth ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		VkAttachmentReference color_ref{ 0, VK_IMAGE_LAYOUT_GENERAL };
		VkAttachmentReference depth_ref{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
		VkSubpassDescription subpass{};
		subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		subpass.colorAttachmentCount = 1;
		subpass.pColorAttachments = &color_ref;
		subpass.pDepthStencilAttachment = &depth_ref;
		VkPipelineStageFlags const stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		VkAccessFlags const access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		VkSubpassDependency dependencies[2]{};
		dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		dependencies[0].dstSubpass = 0;
		dependencies[0].srcStageMask = stages | VK_PIPELINE_STAGE_TRANSFER_BIT;
		dependencies[0].dstStageMask = stages;
		dependencies[0].srcAccessMask = access | VK_ACCESS_TRANSFER_READ_BIT;
		dependencies[0].dstAccessMask = access;
		dependencies[1].srcSubpass = 0;
		dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		dependencies[1].srcStageMask = stages;
		dependencies[1].dstStageMask = stages | VK_PIPELINE_STAGE_TRANSFER_BIT;
		dependencies[1].srcAccessMask = access;
		dependencies[1].dstAccessMask = access | VK_ACCESS_TRANSFER_READ_BIT;
		VkRenderPassCreateInfo info{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
		info.attachmentCount = 2;
		info.pAttachments = attachments;
		info.subpassCount = 1;
		info.pSubpasses = &subpass;
		info.dependencyCount = 2;
		info.pDependencies = dependencies;
		if (vkCreateRenderPass(device, &info, nullptr, &passes[variant]) != VK_SUCCESS)
		{
			error = "vkCreateRenderPass failed";
			return false;
		}
	}

	VkDescriptorSetLayoutBinding binding{};
	binding.binding = VB_DATA;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	binding.descriptorCount = 1;
	binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	VkDescriptorSetLayoutCreateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = 1;
	set_info.pBindings = &binding;
	vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout);
	VkPushConstantRange push_range{ VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push_constants) };
	VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push_range;
	vkCreatePipelineLayout(device, &layout_info, nullptr, &layout);
	VkDescriptorPoolSize const pool_size{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
	VkDescriptorPoolCreateInfo pool_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool_info.maxSets = 1;
	pool_info.poolSizeCount = 1;
	pool_info.pPoolSizes = &pool_size;
	vkCreateDescriptorPool(device, &pool_info, nullptr, &pool);
	VkDescriptorSetAllocateInfo alloc{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	alloc.descriptorPool = pool;
	alloc.descriptorSetCount = 1;
	alloc.pSetLayouts = &set_layout;
	if (vkAllocateDescriptorSets(device, &alloc, &set) != VK_SUCCESS)
	{
		error = "descriptor set allocation failed";
		return false;
	}

	vertex = create_module(s_tri_vert, sizeof(s_tri_vert));
	fragment = create_module(s_tri_frag, sizeof(s_tri_frag));
	if (!vertex || !fragment)
	{
		error = "shader module creation failed";
		return false;
	}
	if (!pipeline(VK_COMPARE_OP_ALWAYS | (0xf << KEY_WRITE_SHIFT)))
	{
		error = "pipeline creation failed";
		return false;
	}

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
	return true;
}


VkPipeline m2_te_vk::impl::pipeline(u32 key)
{
	auto const found = pipelines.find(key);
	if (found != pipelines.end())
		return found->second;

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

	// the depth is 1/w, greater is nearer
	VkPipelineDepthStencilStateCreateInfo depth_state{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	depth_state.depthTestEnable = VK_TRUE;
	depth_state.depthWriteEnable = (key & KEY_DEPTH_WRITE) ? VK_TRUE : VK_FALSE;
	depth_state.depthCompareOp = VkCompareOp(key & KEY_COMPARE_MASK);

	// colour = output 0 (op) output 1 * frame buffer
	static VkBlendOp const ops[4] = { VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_ADD };
	VkPipelineColorBlendAttachmentState blend_state{};
	blend_state.blendEnable = (key & KEY_BLEND) ? VK_TRUE : VK_FALSE;
	blend_state.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	blend_state.dstColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR;
	blend_state.colorBlendOp = ops[(key & KEY_OP_MASK) >> KEY_OP_SHIFT];
	blend_state.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blend_state.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
	blend_state.alphaBlendOp = VK_BLEND_OP_ADD;
	blend_state.colorWriteMask = (key & KEY_WRITE_MASK) >> KEY_WRITE_SHIFT;
	VkPipelineColorBlendStateCreateInfo blending{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	blending.attachmentCount = 1;
	blending.pAttachments = &blend_state;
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
	info.layout = layout;
	info.renderPass = passes[0];
	VkPipeline result = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &result) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	pipelines[key] = result;
	return result;
}


m2_te_vk::impl::surface *m2_te_vk::impl::ensure_surface(std::map<u32, surface> &surfaces, u32 addr, int w, int h, bool depth)
{
	surface &s = surfaces[addr];
	if (s.img.handle && (s.width >= w) && (s.height >= h))
		return &s;

	// a new or larger buffer at this address: the batches in flight are
	// done with the old image and the pairs using it
	if (s.img.handle)
	{
		flush();
		wait_all();
		for (target &t : targets)
			if (t.framebuffer && ((depth ? t.depth : t.color) == addr))
			{
				vkDestroyFramebuffer(device, t.framebuffer, nullptr);
				t.framebuffer = VK_NULL_HANDLE;
			}
		destroy_image(s.img);
	}
	s.width = std::max(w, s.width);
	s.height = std::max(h, s.height);
	s.cleared = false;
	if (!depth && !s.img.handle)
		s.clear.color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
	if ((u32(std::max(s.width, s.height)) > properties.limits.maxImageDimension2D) ||
			!create_image(s.img, s.width, s.height, depth ? DEPTH_FORMAT : COLOR_FORMAT,
					depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT),
					depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT))
	{
		failed = true;
		return nullptr;
	}
	return &s;
}


int m2_te_vk::impl::ensure_target(u32 color, u32 depth, int w, int h)
{
	surface *const c = ensure_surface(colors, color, w, h, false);
	surface *const d = c ? ensure_surface(depths, depth, w, h, true) : nullptr;
	if (!d)
		return -1;
	int const fw = std::min(c->width, d->width);
	int const fh = std::min(c->height, d->height);
	int const sx = scale * (hmul.count(color) ? hmul[color] : 1);
	for (size_t i = 0; i < targets.size(); i++)
	{
		target &t = targets[i];
		if ((t.color == color) && (t.depth == depth) && t.framebuffer && (t.width == fw) && (t.height == fh))
		{
			t.scale_x = sx;
			return int(i);
		}
	}

	// a new pair (or the images changed)
	int index = -1;
	for (size_t i = 0; i < targets.size(); i++)
		if ((targets[i].color == color) && (targets[i].depth == depth))
			index = int(i);
	if (index < 0)
	{
		index = int(targets.size());
		targets.push_back(target{ color, depth });
	}
	target &t = targets[index];
	if (t.framebuffer)
	{
		flush();
		wait_all();
		vkDestroyFramebuffer(device, t.framebuffer, nullptr);
		t.framebuffer = VK_NULL_HANDLE;
	}
	VkImageView const views[2] = { c->img.view, d->img.view };
	VkFramebufferCreateInfo fb_info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	fb_info.renderPass = passes[0];
	fb_info.attachmentCount = 2;
	fb_info.pAttachments = views;
	fb_info.width = fw;
	fb_info.height = fh;
	fb_info.layers = 1;
	if (vkCreateFramebuffer(device, &fb_info, nullptr, &t.framebuffer) != VK_SUCCESS)
	{
		failed = true;
		return -1;
	}
	t.width = fw;
	t.height = fh;
	t.scale_x = sx;
	return index;
}


bool m2_te_vk::impl::ensure_display(int w, int h)
{
	if (display.handle && (w <= display_width) && (h <= display_height))
		return true;
	flush();
	wait_all();
	destroy_image(display);
	display_width = std::max(w, display_width);
	display_height = std::max(h, display_height);
	if (!create_image(display, display_width, display_height, COLOR_FORMAT, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
	{
		failed = true;
		return false;
	}
	display_fresh = true;
	return true;
}


bool m2_te_vk::impl::ensure_readback(int w, int h)
{
	if ((w <= readback_width) && (h <= readback_height))
		return true;
	wait_all();
	readback_width = std::max(w, readback_width);
	readback_height = std::max(h, readback_height);
	for (readback_entry &entry : readback)
	{
		destroy_buffer(entry.host);
		entry.slot = -1;
		entry.ready = false;
		if (!create_buffer(entry.host, VkDeviceSize(readback_width) * readback_height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
			return false;
	}
	shown = -1;
	return true;
}


void m2_te_vk::impl::wait_slot(slot &target)
{
	if (!target.busy)
		return;
	osd_ticks_t const start = osd_ticks();
	vkWaitForFences(device, 1, &target.fence, VK_TRUE, ~u64(0));
	wait_ticks += osd_ticks() - start;
	target.busy = false;
}


void m2_te_vk::impl::wait_all()
{
	for (slot &target : slots)
		wait_slot(target);
}


int m2_te_vk::impl::pick_entry()
{
	int result = -1;
	for (int i = 0; (i < READBACKS) && (result < 0); i++)
	{
		int const index = (next_readback + i) % READBACKS;
		if (index != shown)
			result = index;
	}
	next_readback = (result + 1) % READBACKS;
	return result;
}


//-------------------------------------------------
//  flush - send the pending work to the GPU
//-------------------------------------------------

bool m2_te_vk::impl::flush()
{
	if (failed)
		return false;
	if (commands.empty())
		return true;

	int const slot_index = next_slot;
	slot &sl = slots[slot_index];
	next_slot = (next_slot + 1) % SLOTS;
	wait_slot(sl);

	VkDeviceSize const bytes = std::max<VkDeviceSize>(VkDeviceSize(words.size()) * 4, 4);
	if (data.size < bytes)
	{
		wait_all();
		destroy_buffer(data);
		if (!create_device_buffer(data, std::max<VkDeviceSize>(bytes * 3 / 2, 1 << 22), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
		{
			failed = true;
			return false;
		}
		descriptors_dirty = true;
	}
	if (sl.host.size < bytes)
	{
		destroy_buffer(sl.host);
		if (!create_buffer(sl.host, std::max<VkDeviceSize>(bytes * 3 / 2, 1 << 22), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false))
		{
			failed = true;
			return false;
		}
	}
	std::copy(words.begin(), words.end(), reinterpret_cast<u32 *>(sl.host.mapped));
	flush_buffer(sl.host, 0, bytes);

	if (descriptors_dirty)
	{
		wait_all();
		VkDescriptorBufferInfo buf_info{ data.handle, 0, VK_WHOLE_SIZE };
		VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
		write.dstSet = set;
		write.dstBinding = VB_DATA;
		write.descriptorCount = 1;
		write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		write.pBufferInfo = &buf_info;
		vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
		descriptors_dirty = false;
	}

	VkCommandBuffer const cmd = sl.cmd;
	vkResetCommandBuffer(cmd, 0);
	VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &begin);

	VkMemoryBarrier reused_memory{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	reused_memory.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	reused_memory.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &reused_memory, 0, nullptr, 0, nullptr);
	VkBufferCopy const region{ 0, 0, bytes };
	vkCmdCopyBuffer(cmd, sl.host.handle, data.handle, 1, &region);
	VkMemoryBarrier uploaded{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	uploaded.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	uploaded.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &uploaded, 0, nullptr, 0, nullptr);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);

	// all transfers wait for what came before them
	auto const transfer_barrier = [this, cmd] ()
	{
		VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
	};

	int current = -1;
	bool copied = false;
	vk3d_share::target *band_target = finishing;
	VkPipeline bound = VK_NULL_HANDLE;
	for (command const &c : commands)
	{
		if (c.type == CMD_CLEAR)
		{
			// the CPUs filled a buffer: its copy is cleared at its next pass
			surface &sf = c.entry ? depths[u32(c.target)] : colors[u32(c.target)];
			sf.cleared = false;
			if (c.entry)
				sf.clear.depthStencil = { *reinterpret_cast<float const *>(&c.key), 0 };
			else
				sf.clear.color = { { ((c.key >> 16) & 0xff) / 255.0f, ((c.key >> 8) & 0xff) / 255.0f, (c.key & 0xff) / 255.0f, (c.key >> 24) / 255.0f } };
			if ((current >= 0) && (c.entry ? (targets[current].depth == u32(c.target)) : (targets[current].color == u32(c.target))))
			{
				vkCmdEndRenderPass(cmd);
				current = -1;
			}
			continue;
		}
		if (c.type != CMD_TRIS)
		{
			if (current >= 0)
				vkCmdEndRenderPass(cmd);
			current = -1;
			transfer_barrier();
			if (c.type == CMD_PRESENT)
			{
				if (display_fresh)
				{
					VkImageMemoryBarrier to_general{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
					to_general.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					to_general.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
					to_general.newLayout = VK_IMAGE_LAYOUT_GENERAL;
					to_general.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					to_general.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					to_general.image = display.handle;
					to_general.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
					vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_general);
					display_fresh = false;
				}
				VkClearColorValue const black{ { 0.0f, 0.0f, 0.0f, 1.0f } };
				VkImageSubresourceRange const range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
				vkCmdClearColorImage(cmd, display.handle, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &range);
				if (c.target >= 0)
				{
					transfer_barrier();
					auto const found = colors.find(u32(c.target));
					if ((found != colors.end()) && found->second.cleared)
						vkCmdBlitImage(cmd, found->second.img.handle, VK_IMAGE_LAYOUT_GENERAL, display.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &c.blit, VK_FILTER_NEAREST);
				}
				continue;
			}
			if (c.shared)
			{
				VkBufferImageCopy const &copy = copies[c.first];
				share->record(cmd, *c.shared, display.handle, VK_IMAGE_LAYOUT_GENERAL, copy.imageOffset.x, copy.imageOffset.y, 0, s32(copy.imageExtent.height));
				share->tag(*c.shared) = slot_index;
				band_target = c.shared;
				continue;
			}
			vkCmdCopyImageToBuffer(cmd, display.handle, VK_IMAGE_LAYOUT_GENERAL, readback[c.entry].host.handle, 1, &copies[c.first]);
			readback[c.entry].slot = slot_index;
			readback[c.entry].ready = false;
			copied = true;
			continue;
		}

		// triangles into a pair of images: a render pass per pair
		target &t = targets[c.target];
		if (current != c.target)
		{
			if (current >= 0)
				vkCmdEndRenderPass(cmd);
			surface &col = colors[t.color];
			surface &dep = depths[t.depth];
			VkClearValue clears[2] = { col.clear, dep.clear };
			VkRenderPassBeginInfo pass{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
			pass.renderPass = passes[(col.cleared ? 0 : 1) | (dep.cleared ? 0 : 2)];
			pass.framebuffer = t.framebuffer;
			pass.renderArea = { { 0, 0 }, { u32(t.width), u32(t.height) } };
			pass.clearValueCount = 2;
			pass.pClearValues = clears;
			vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
			col.cleared = dep.cleared = true;
			VkViewport const viewport{ 0.0f, 0.0f, float(t.width), float(t.height), 0.0f, 1.0f };
			vkCmdSetViewport(cmd, 0, 1, &viewport);
			vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
			current = c.target;
			bound = VK_NULL_HANDLE;
		}
		VkPipeline const p = pipeline(c.key);
		if (!p)
		{
			failed = true;
			break;
		}
		if (p != bound)
		{
			bound = p;
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
		}
		push_constants const push = { 1.0f / t.width, 1.0f / t.height, t.scale_x, scale, c.first };
		vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
		vkCmdDraw(cmd, c.count * 3, 1, 0, 0);
	}
	if (current >= 0)
		vkCmdEndRenderPass(cmd);
	if (copied)
	{
		VkMemoryBarrier host{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
		host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
	}
	vkEndCommandBuffer(cmd);

	VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &cmd;
	vkResetFences(device, 1, &sl.fence);
	bool const ok = !failed && (vkQueueSubmit(queue, 1, &submit, sl.fence) == VK_SUCCESS);
	if (ok && band_target)
	{
		share->submitted(*band_target, band_target == finishing);
		share->tag(*band_target) = slot_index;
	}
	sl.busy = ok;
	flushes++;
	commands.clear();
	words.clear();
	copies.clear();
	if (!ok)
		failed = true;
	return ok;
}


void m2_te_vk::impl::complete(readback_entry &entry)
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


bitmap_rgb32 *m2_te_vk::impl::show(int index, rectangle const &visible)
{
	// high-resolution screen pixel (x, y) is read-back pixel (x - left, y - top)
	readback_entry &entry = readback[index];
	s32 const left = visible.left() * scale;
	s32 const top = visible.top() * scale;
	s32 const w = visible.width() * scale;
	s32 const h = visible.height() * scale;
	u32 *const base = reinterpret_cast<u32 *>(entry.host.mapped) - (ptrdiff_t(top) * w + left);
	entry.view.wrap(base, left + w, top + h, w);
	shown = index;
	frames++;
	return &entry.view;
}


//**************************************************************************
//  PUBLIC INTERFACE
//**************************************************************************

std::unique_ptr<m2_te_vk> m2_te_vk::create(int scale, std::string &error)
{
	auto state = std::make_unique<impl>();
	state->scale = scale;
	if (!state->init(error))
		return nullptr;
	return std::unique_ptr<m2_te_vk>(new m2_te_vk(std::move(state)));
}


m2_te_vk::m2_te_vk(std::unique_ptr<impl> &&p)
	: m(std::move(p))
{
}


m2_te_vk::~m2_te_vk()
{
}


std::string const &m2_te_vk::device_name() const
{
	return m->name;
}


void m2_te_vk::submit(batch &b)
{
	impl &s = *m;
	if (s.failed || b.empty())
	{
		b.clear();
		return;
	}

	// the images first: making them can send what is pending
	std::vector<int> draw_targets(b.draws.size(), -1);
	for (size_t i = 0; i < b.draws.size(); i++)
	{
		batch::draw const &d = b.draws[i];
		if (d.type != batch::TRIANGLES)
			continue;
		int const sx = s.scale * (s.hmul.count(d.dst) ? s.hmul[d.dst] : 1);
		draw_targets[i] = s.ensure_target(d.dst, d.zbase, int(d.width) * sx, int(d.height) * s.scale);
		if (draw_targets[i] < 0)
		{
			b.clear();
			return;
		}
	}

	// the batch's offsets move by where it lands
	u32 const base = u32(s.words.size());
	for (batch::draw const &d : b.draws)
		if (d.type == batch::TRIANGLES)
			for (u32 i = 0; i < d.count; i++)
				b.data[d.first + i * GR_SIZE + GR_STATE] += base;
	for (u32 const state : b.states)
	{
		b.data[state + ST_TRAM] += base;
		b.data[state + ST_PIP] += base;
	}
	s.words.insert(s.words.end(), b.data.begin(), b.data.end());

	for (size_t i = 0; i < b.draws.size(); i++)
	{
		batch::draw const &d = b.draws[i];
		if (d.type != batch::TRIANGLES)
		{
			command cmd{};
			cmd.type = CMD_CLEAR;
			cmd.target = int(d.dst);
			cmd.key = d.key;
			cmd.entry = (d.type == batch::CLEAR_DEPTH) ? 1 : 0;
			s.commands.push_back(cmd);
			continue;
		}
		int const t = draw_targets[i];
		u32 const first = base + d.first;
		if (!s.commands.empty())
		{
			command &prev = s.commands.back();
			if ((prev.type == CMD_TRIS) && (prev.target == t) && (prev.key == d.key) && (prev.first + prev.count * GR_SIZE == first))
			{
				prev.count += d.count;
				s.tri_count += d.count;
				continue;
			}
		}
		command cmd{};
		cmd.type = CMD_TRIS;
		cmd.target = t;
		cmd.key = d.key;
		cmd.first = first;
		cmd.count = d.count;
		cmd.entry = -1;
		s.commands.push_back(cmd);
		s.tri_count += d.count;
	}
	b.clear();

	// send batches to the GPU as they fill, without waiting
	if (s.words.size() >= BATCH_WORDS)
		s.flush();
}


int m2_te_vk::update(rectangle const &cliprect, rectangle const &visible, display const &shown, bitmap_rgb32 *&frame)
{
	impl &s = *m;
	frame = nullptr;
	if (s.failed)
		return -1;
	// copies of what is shown doubled are drawn as wide as the screen shows them
	if ((shown.hmul > 0) && (!s.hmul.count(shown.addr) || (s.hmul[shown.addr] != shown.hmul)))
		s.hmul[shown.addr] = shown.hmul;
	auto const found = s.colors.find(shown.addr);
	if ((found == s.colors.end()) || visible.empty() || (visible.left() < 0) || (visible.top() < 0))
		return 0;
	int const sx = s.scale * s.hmul[shown.addr];

	// the whole frame once its bottom is reached
	if (cliprect.bottom() < visible.bottom())
		return 1;
	int const w = visible.width() * s.scale;
	int const h = visible.height() * s.scale;
	if (!s.ensure_display(w, h) || !s.ensure_readback(w, h))
		return -1;

	// the frame buffer lines, placed and doubled as the display places them
	command present{};
	present.type = CMD_PRESENT;
	present.target = int(shown.addr);
	present.entry = -1;
	VkImageBlit &blit = present.blit;
	blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	int const sw = std::min(shown.width * sx, found->second.width);
	int const sh = std::min(shown.lines * s.scale, found->second.height);
	blit.srcOffsets[0] = { 0, 0, 0 };
	blit.srcOffsets[1] = { sw, sh, 1 };
	s32 const dx = (shown.x - visible.left()) * s.scale;
	s32 const dy = (shown.y - visible.top()) * s.scale;
	blit.dstOffsets[0] = { std::clamp(dx, 0, w), std::clamp(dy, 0, h), 0 };
	blit.dstOffsets[1] = { std::clamp(dx + shown.width * shown.hmul * s.scale, 0, w), std::clamp(dy + sh * shown.vmul, 0, h), 1 };
	s.commands.push_back(present);

	// read back, or into a texture of the display
	vk3d_share::target *const shared = s.share->acquire(rectangle(visible.left() * s.scale, visible.left() * s.scale + w - 1, visible.top() * s.scale, visible.top() * s.scale + h - 1));
	int const index = shared ? -1 : s.pick_entry();
	VkBufferImageCopy copy{};
	copy.bufferRowLength = w;
	copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	copy.imageOffset = { 0, 0, 0 };
	copy.imageExtent = { u32(w), u32(h), 1 };
	command cmd{};
	cmd.type = CMD_COPY;
	cmd.first = u32(s.copies.size());
	cmd.count = 1;
	cmd.entry = index;
	cmd.shared = shared;
	s.copies.push_back(copy);
	s.commands.push_back(cmd);

	s.finishing = shared;
	bool const flushed = s.flush();
	s.finishing = nullptr;
	if (!flushed)
		return -1;
	if (shared)
	{
		s.shown_shared = shared;
		s.frames++;
		frame = &s.share->bitmap(*shared);
		return 1;
	}
	s.shown_shared = nullptr;
	frame = s.show(index, visible);
	return 1;
}


void m2_te_vk::frame_ready()
{
	impl &s = *m;
	if (s.shown_shared)
	{
		int const slot = s.share->tag(*s.shown_shared);
		if (slot >= 0)
			s.wait_slot(s.slots[slot]);
		return;
	}
	if (s.shown >= 0)
		s.complete(s.readback[s.shown]);
}


hires3d_output::gpu_texture m2_te_vk::shared_texture(bitmap_rgb32 const *frame)
{
	impl &s = *m;
	vk3d_share::target *const shared = s.share->find(frame);
	return shared ? s.share->texture(*shared) : hires3d_output::gpu_texture();
}
