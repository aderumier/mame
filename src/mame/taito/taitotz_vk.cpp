// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    taitotz_vk.cpp

    Vulkan renderer for the Taito Type Zero at a higher resolution
    (mame3d).

    Triangles, depth clears and screen mixes are recorded on the CPU in
    emulation order and sent to the GPU in batches, without waiting.  Each
    batch uploads its records and the texture RAM pages written since the
    previous batch.  The screen is mixed into a display image band by band
    and read back once its bottom is reached.

***************************************************************************/

#include "emu.h"
#include "taitotz_vk.h"

#include "vk3d_context.h"
#include "vk3d_share.h"

#include <algorithm>
#include <cstring>
#include <vector>


namespace {

#include "taitotz_vk_shaders/layout.h"

// shaders compiled with glslc from taitotz_vk_shaders (see NOTES.md)
u32 const s_poly_vert[] = {
#include "taitotz_vk_shaders/poly.vert.spv.inc"
};
u32 const s_poly_frag[] = {
#include "taitotz_vk_shaders/poly.frag.spv.inc"
};
u32 const s_mix_vert[] = {
#include "taitotz_vk_shaders/mix.vert.spv.inc"
};
u32 const s_mix_frag[] = {
#include "taitotz_vk_shaders/mix.frag.spv.inc"
};

constexpr VkFormat COLOR_FORMAT = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;
constexpr VkFormat DISPLAY_FORMAT = VK_FORMAT_B8G8R8A8_UNORM;
constexpr u32 TEXTURE_PAGE = 0x1000;                // words: one texture
constexpr u32 TEXTURE_PAGES = TEXTURE_WORDS / TEXTURE_PAGE;
constexpr int SLOTS = 3;
constexpr int READBACKS = 3;
constexpr size_t BATCH_RECORDS = 1 << 18;           // words

enum command_type : u8 { CMD_OBJECTS, CMD_DIRECT, CMD_CLEARZ, CMD_MIX, CMD_LATCH };

struct push_constants
{
	float inv_width, inv_height;
	u32 base;
	s32 scale;
	s32 left, top;
	s32 native_top;
	s32 color_width, color_height;
};

struct command
{
	command_type type;
	u32 first;          // triangle record
	u32 count;
	s32 top, bottom;    // clear: frame buffer rows; mix: display rows
	s32 width;          // mix: display columns
	push_constants mix;
};

u32 float_bits(float value)
{
	u32 bits;
	std::memcpy(&bits, &value, 4);
	return bits;
}

} // anonymous namespace


struct taitotz_vk::impl : vk3d_context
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
		bitmap_rgb32 view;      // over host, for the display
		int slot = -1;          // batch that copies it
		bool ready = false;
	};

	int scale = 1;
	int width = 0;              // high-resolution frame buffer
	int height = 0;
	bool failed = false;

	VkRenderPass color_passes[2]{};     // loaded, cleared
	VkRenderPass display_passes[2]{};
	VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
	VkPipelineLayout layout = VK_NULL_HANDLE;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkSampler sampler = VK_NULL_HANDLE;
	VkPipeline object_pipeline = VK_NULL_HANDLE;
	VkPipeline direct_pipeline = VK_NULL_HANDLE;
	VkPipeline mix_pipeline = VK_NULL_HANDLE;

	image color;
	image front;                // the frame shown, copied from color (CMD_LATCH)
	bool front_ready = false;
	image depth;
	VkFramebuffer color_framebuffer = VK_NULL_HANDLE;
	bool color_ready = false;
	image display;
	VkFramebuffer display_framebuffer = VK_NULL_HANDLE;
	int display_width = 0;
	int display_height = 0;
	bool display_ready = false;

	buffer texbuf;
	u32 const *texram = nullptr;
	std::vector<bool> texture_dirty;    // per texture
	bool prims_pending = false;         // triangles of the batch read texture RAM
	buffer data;
	bool descriptors_dirty = true;
	slot slots[SLOTS];
	int next_slot = 0;

	readback_entry readback[READBACKS];
	int next_readback = 0;
	int last_readback = -1;
	int shown = -1;

	// textures of the display the frames go to instead of being read back
	std::unique_ptr<vk3d_share> share;
	rectangle share_area;                       // shown area of the frame being finished
	vk3d_share::target *last_shared = nullptr;  // texture of the last frame finished
	vk3d_share::target *shown_shared = nullptr; // texture of the frame shown
	bool band_pending = false;

	std::vector<u32> tris;
	std::vector<u32> values;
	std::vector<command> commands;

	// statistics, shown with -verbose
	osd_ticks_t wait_ticks = 0;
	u64 prim_count = 0;
	u32 flushes = 0;
	u32 texture_flushes = 0;
	u32 mixes = 0;
	u32 frames = 0;

	~impl();

	bool init(std::string &error);
	VkPipeline make_pipeline(u32 const *vertex, size_t vertex_size, u32 const *fragment, size_t fragment_size, VkRenderPass pass, int kind);
	bool create_targets();
	bool ensure_display(int w, int h);
	void wait_slot(slot &target);
	void wait_all();
	void add_triangle(vertex const *v, rectangle const &clip, bool direct, u32 texture, u32 alpha, u32 texmode, u32 fog);
	bool mix(push_constants const &push, int top, int bottom, rectangle const &visible, bool flipping, bitmap_rgb32 *&frame);
	void latch(bool clear);
	void begin_pass(VkCommandBuffer cmd, VkRenderPass const *variants, VkFramebuffer framebuffer, bool &ready, int w, int h);
	bool flush(int readback_width, int readback_height);
	void complete(readback_entry &entry);
	bitmap_rgb32 *show(int index, rectangle const &visible);
};


//**************************************************************************
//  SETUP
//**************************************************************************

taitotz_vk::impl::~impl()
{
	if (flushes)
		osd_printf_verbose("taitotz_vk: %u batches (%u for texture writes), %u frames, %u mixes, %u triangles, %.1f ms waiting for the GPU\n",
				flushes, texture_flushes, frames, mixes, u32(prim_count), wait_ticks * 1000.0 / osd_ticks_per_second());
	if (device && vkDestroyDevice)
	{
		vkDeviceWaitIdle(device);
		if (color_framebuffer)
			vkDestroyFramebuffer(device, color_framebuffer, nullptr);
		destroy_image(color);
		destroy_image(front);
		destroy_image(depth);
		if (display_framebuffer)
			vkDestroyFramebuffer(device, display_framebuffer, nullptr);
		destroy_image(display);
		for (readback_entry &entry : readback)
			destroy_buffer(entry.host);
		for (slot &target : slots)
		{
			destroy_buffer(target.host);
			if (target.fence)
				vkDestroyFence(device, target.fence, nullptr);
		}
		destroy_buffer(texbuf);
		destroy_buffer(data);
		for (VkPipeline p : { object_pipeline, direct_pipeline, mix_pipeline })
			if (p)
				vkDestroyPipeline(device, p, nullptr);
		if (layout)
			vkDestroyPipelineLayout(device, layout, nullptr);
		if (pool)
			vkDestroyDescriptorPool(device, pool, nullptr);
		if (set_layout)
			vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
		if (sampler)
			vkDestroySampler(device, sampler, nullptr);
		for (int i = 0; i < 2; i++)
		{
			if (color_passes[i])
				vkDestroyRenderPass(device, color_passes[i], nullptr);
			if (display_passes[i])
				vkDestroyRenderPass(device, display_passes[i], nullptr);
		}
	}
}


bool taitotz_vk::impl::init(std::string &error)
{
	// dual-source blending for the blends that read the frame buffer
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

	// render passes: the frame buffer stays in the general layout, so that
	// the mix can read it between passes
	for (int target = 0; target < 2; target++)
	{
		for (int clear = 0; clear < 2; clear++)
		{
			VkAttachmentDescription attachments[2]{};
			attachments[0].format = target ? DISPLAY_FORMAT : COLOR_FORMAT;
			attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
			attachments[0].loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
			attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			attachments[0].initialLayout = clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
			attachments[0].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
			attachments[1].format = DEPTH_FORMAT;
			attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
			attachments[1].loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
			attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
			attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
			attachments[1].initialLayout = clear ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
			VkAttachmentReference color_ref{ 0, VK_IMAGE_LAYOUT_GENERAL };
			VkAttachmentReference depth_ref{ 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
			VkSubpassDescription subpass{};
			subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
			subpass.colorAttachmentCount = 1;
			subpass.pColorAttachments = &color_ref;
			subpass.pDepthStencilAttachment = target ? nullptr : &depth_ref;
			VkPipelineStageFlags const stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
			VkAccessFlags const access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
			VkSubpassDependency dependencies[2]{};
			dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
			dependencies[0].dstSubpass = 0;
			dependencies[0].srcStageMask = stages | VK_PIPELINE_STAGE_TRANSFER_BIT;
			dependencies[0].dstStageMask = stages;
			dependencies[0].srcAccessMask = access | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
			dependencies[0].dstAccessMask = access;
			dependencies[1].srcSubpass = 0;
			dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
			dependencies[1].srcStageMask = stages;
			dependencies[1].dstStageMask = stages | VK_PIPELINE_STAGE_TRANSFER_BIT;
			dependencies[1].srcAccessMask = access;
			dependencies[1].dstAccessMask = access | VK_ACCESS_TRANSFER_READ_BIT;
			VkRenderPassCreateInfo info{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
			info.attachmentCount = target ? 1 : 2;
			info.pAttachments = attachments;
			info.subpassCount = 1;
			info.pSubpasses = &subpass;
			info.dependencyCount = 2;
			info.pDependencies = dependencies;
			if (vkCreateRenderPass(device, &info, nullptr, target ? &display_passes[clear] : &color_passes[clear]) != VK_SUCCESS)
			{
				error = "vkCreateRenderPass failed";
				return false;
			}
		}
	}

	// texture RAM, records and values, the frame buffer
	VkDescriptorSetLayoutBinding bindings[3]{};
	for (int i = 0; i < 3; i++)
	{
		bindings[i].binding = i;
		bindings[i].descriptorType = (i < 2) ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		bindings[i].descriptorCount = 1;
		bindings[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	VkDescriptorSetLayoutCreateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = 3;
	set_info.pBindings = bindings;
	vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout);
	VkPushConstantRange push_range{ VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push_constants) };
	VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push_range;
	vkCreatePipelineLayout(device, &layout_info, nullptr, &layout);
	VkDescriptorPoolSize const pool_sizes[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 } };
	VkDescriptorPoolCreateInfo pool_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool_info.maxSets = 1;
	pool_info.poolSizeCount = 2;
	pool_info.pPoolSizes = pool_sizes;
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
	VkSamplerCreateInfo sampler_info{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
	sampler_info.magFilter = VK_FILTER_NEAREST;
	sampler_info.minFilter = VK_FILTER_NEAREST;
	sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	vkCreateSampler(device, &sampler_info, nullptr, &sampler);

	object_pipeline = make_pipeline(s_poly_vert, sizeof(s_poly_vert), s_poly_frag, sizeof(s_poly_frag), color_passes[0], 0);
	direct_pipeline = make_pipeline(s_poly_vert, sizeof(s_poly_vert), s_poly_frag, sizeof(s_poly_frag), color_passes[0], 1);
	mix_pipeline = make_pipeline(s_mix_vert, sizeof(s_mix_vert), s_mix_frag, sizeof(s_mix_frag), display_passes[0], 2);
	if (!object_pipeline || !direct_pipeline || !mix_pipeline)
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


// kind: 0 objects (depth tested), 1 direct polygons, 2 the mix
VkPipeline taitotz_vk::impl::make_pipeline(u32 const *vertex, size_t vertex_size, u32 const *fragment, size_t fragment_size, VkRenderPass pass, int kind)
{
	VkShaderModule const vertex_module = create_module(vertex, vertex_size);
	VkShaderModule const fragment_module = create_module(fragment, fragment_size);
	if (!vertex_module || !fragment_module)
		return VK_NULL_HANDLE;
	VkPipelineShaderStageCreateInfo stages[2]{};
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertex_module;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragment_module;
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

	// objects: 1/Z greater than the stored one, then written, even where the
	// texel is transparent; direct polygons: neither
	VkPipelineDepthStencilStateCreateInfo depth_state{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	depth_state.depthTestEnable = (kind == 0) ? VK_TRUE : VK_FALSE;
	depth_state.depthWriteEnable = (kind == 0) ? VK_TRUE : VK_FALSE;
	depth_state.depthCompareOp = VK_COMPARE_OP_GREATER;

	// colour + destination * keep
	VkPipelineColorBlendAttachmentState blend{};
	blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	if (kind != 2)
	{
		blend.blendEnable = VK_TRUE;
		blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
		blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR;
		blend.colorBlendOp = VK_BLEND_OP_ADD;
		blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
		blend.alphaBlendOp = VK_BLEND_OP_ADD;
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
	info.pDepthStencilState = (kind != 2) ? &depth_state : nullptr;
	info.pColorBlendState = &blending;
	info.pDynamicState = &dynamic;
	info.layout = layout;
	info.renderPass = pass;
	VkPipeline result = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &result) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return result;
}


bool taitotz_vk::impl::create_targets()
{
	if ((u32(std::max(width, height)) > properties.limits.maxImageDimension2D) ||
			!create_image(depth, width, height, DEPTH_FORMAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT) ||
			!create_image(color, width, height, COLOR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT) ||
			!create_image(front, width, height, COLOR_FORMAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
		return false;
	VkImageView const views[2] = { color.view, depth.view };
	VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	info.renderPass = color_passes[0];
	info.attachmentCount = 2;
	info.pAttachments = views;
	info.width = width;
	info.height = height;
	info.layers = 1;
	if (vkCreateFramebuffer(device, &info, nullptr, &color_framebuffer) != VK_SUCCESS)
		return false;
	VkDescriptorImageInfo image_info{ sampler, front.view, VK_IMAGE_LAYOUT_GENERAL };
	VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
	write.dstSet = set;
	write.dstBinding = VB_COLOR;
	write.descriptorCount = 1;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

	if (!create_device_buffer(texbuf, VkDeviceSize(TEXTURE_WORDS) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
		return false;
	texture_dirty.assign(TEXTURE_PAGES, true);
	return true;
}


bool taitotz_vk::impl::ensure_display(int w, int h)
{
	if ((w <= display_width) && (h <= display_height))
		return true;

	// a larger visible area: everything read back so far is dropped
	wait_all();
	if (display_framebuffer)
		vkDestroyFramebuffer(device, display_framebuffer, nullptr);
	display_framebuffer = VK_NULL_HANDLE;
	destroy_image(display);
	for (readback_entry &entry : readback)
	{
		destroy_buffer(entry.host);
		entry.slot = -1;
		entry.ready = false;
	}
	shown = last_readback = -1;
	band_pending = false;
	display_ready = false;
	display_width = std::max(w, display_width);
	display_height = std::max(h, display_height);
	if (!create_image(display, display_width, display_height, DISPLAY_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
		return false;
	VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	info.renderPass = display_passes[0];
	info.attachmentCount = 1;
	info.pAttachments = &display.view;
	info.width = display_width;
	info.height = display_height;
	info.layers = 1;
	if (vkCreateFramebuffer(device, &info, nullptr, &display_framebuffer) != VK_SUCCESS)
		return false;
	for (readback_entry &entry : readback)
		if (!create_buffer(entry.host, VkDeviceSize(display_width) * display_height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
			return false;
	return true;
}


void taitotz_vk::impl::wait_slot(slot &target)
{
	if (!target.busy)
		return;
	osd_ticks_t const start = osd_ticks();
	vkWaitForFences(device, 1, &target.fence, VK_TRUE, ~u64(0));
	wait_ticks += osd_ticks() - start;
	target.busy = false;
}


void taitotz_vk::impl::wait_all()
{
	for (slot &target : slots)
		wait_slot(target);
}


//-------------------------------------------------
//  recording
//-------------------------------------------------

void taitotz_vk::impl::add_triangle(vertex const *v, rectangle const &clip, bool direct, u32 texture, u32 alpha, u32 texmode, u32 fog)
{
	u32 const index = u32(tris.size() / TR_SIZE);
	size_t const base = tris.size();
	tris.resize(base + TR_SIZE, 0);
	u32 *const r = &tris[base];
	r[TR_TEXTURE] = texture & 0x7ff;
	r[TR_FLAGS] = (alpha & TF_ALPHA) | ((texmode & 3) << TF_MODE_SHIFT) | (BIT(texmode, 2) ? TF_UPPER : 0) | (BIT(texmode, 3) ? TF_ENV : 0) | (BIT(texmode, 4) ? TF_LOW : 0) | (direct ? TF_DIRECT : 0);
	r[TR_FOG] = fog;
	r[TR_CLIP_MIN] = (clip.left() & 0xffff) | (u32(clip.top() & 0xffff) << 16);
	r[TR_CLIP_MAX] = (clip.right() & 0xffff) | (u32(clip.bottom() & 0xffff) << 16);
	for (int i = 0; i < 3; i++)
	{
		u32 *const out = &r[TR_VERTS + i * TV_SIZE];
		out[TV_X] = float_bits(v[i].x * scale);
		out[TV_Y] = float_bits(v[i].y * scale);
		for (int p = 0; p < 8; p++)
			out[TV_P + p] = float_bits(v[i].p[p]);
	}

	command_type const type = direct ? CMD_DIRECT : CMD_OBJECTS;
	if (!commands.empty() && (commands.back().type == type) && (commands.back().first + commands.back().count == index))
		commands.back().count++;
	else
	{
		command cmd{};
		cmd.type = type;
		cmd.first = index;
		cmd.count = 1;
		commands.push_back(cmd);
	}
	prims_pending = true;
	prim_count++;
}


void taitotz_vk::impl::begin_pass(VkCommandBuffer cmd, VkRenderPass const *variants, VkFramebuffer framebuffer, bool &ready, int w, int h)
{
	VkClearValue clears[2]{};
	clears[0].color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
	clears[1].depthStencil = { 0.0f, 0 };
	VkRenderPassBeginInfo pass{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
	pass.renderPass = variants[ready ? 0 : 1];
	pass.framebuffer = framebuffer;
	pass.renderArea = { { 0, 0 }, { u32(w), u32(h) } };
	pass.clearValueCount = 2;
	pass.pClearValues = clears;
	vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
	ready = true;
	VkViewport const viewport{ 0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f };
	vkCmdSetViewport(cmd, 0, 1, &viewport);
	vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
}


//-------------------------------------------------
//  flush - send the pending work to the GPU, and
//  copy the display image to a read-back buffer if
//  asked
//-------------------------------------------------

bool taitotz_vk::impl::flush(int readback_width, int readback_height)
{
	if (failed)
		return false;
	bool const copy_out = (readback_width > 0) && (readback_height > 0);
	bool const textures = std::find(texture_dirty.begin(), texture_dirty.end(), true) != texture_dirty.end();
	if (commands.empty() && !copy_out && !textures)
		return true;

	int const slot_index = next_slot;
	slot &sl = slots[slot_index];
	next_slot = (next_slot + 1) % SLOTS;
	wait_slot(sl);

	// triangle records, values, then the texture pages
	u32 const tri_base = 0;
	u32 const value_base = tri_base + u32(tris.size());
	u32 const total = value_base + u32(values.size());
	VkDeviceSize const bytes = std::max<VkDeviceSize>(VkDeviceSize(total) * 4, 4);
	u32 dirty_pages = 0;
	for (bool dirty : texture_dirty)
		dirty_pages += dirty ? 1 : 0;
	VkDeviceSize const host_bytes = bytes + VkDeviceSize(dirty_pages) * TEXTURE_PAGE * 4;
	if (data.size < bytes)
	{
		wait_all();
		destroy_buffer(data);
		if (!create_device_buffer(data, std::max<VkDeviceSize>(bytes * 3 / 2, 1 << 20), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
			return false;
		descriptors_dirty = true;
	}
	if (sl.host.size < host_bytes)
	{
		destroy_buffer(sl.host);
		if (!create_buffer(sl.host, std::max<VkDeviceSize>(host_bytes * 3 / 2, 1 << 20), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false))
			return false;
	}
	u32 *const out = reinterpret_cast<u32 *>(sl.host.mapped);
	std::copy(tris.begin(), tris.end(), out + tri_base);
	std::copy(values.begin(), values.end(), out + value_base);
	std::vector<VkBufferCopy> texture_copies;
	VkDeviceSize staged = bytes;
	for (u32 page = 0; page < TEXTURE_PAGES; page++)
	{
		if (!texture_dirty[page])
			continue;
		VkDeviceSize const page_bytes = VkDeviceSize(TEXTURE_PAGE) * 4;
		std::memcpy(reinterpret_cast<u8 *>(sl.host.mapped) + staged, texram + page * TEXTURE_PAGE, page_bytes);
		if (!texture_copies.empty() && (texture_copies.back().dstOffset + texture_copies.back().size == page * page_bytes))
			texture_copies.back().size += page_bytes;
		else
			texture_copies.push_back({ staged, page * page_bytes, page_bytes });
		staged += page_bytes;
		texture_dirty[page] = false;
	}
	flush_buffer(sl.host, 0, host_bytes);

	if (descriptors_dirty)
	{
		wait_all();
		buffer const *const sources[2] = { &texbuf, &data };
		VkDescriptorBufferInfo infos[2];
		VkWriteDescriptorSet writes[2]{};
		for (int i = 0; i < 2; i++)
		{
			infos[i] = { sources[i]->handle, 0, VK_WHOLE_SIZE };
			writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			writes[i].dstSet = set;
			writes[i].dstBinding = i;
			writes[i].descriptorCount = 1;
			writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			writes[i].pBufferInfo = &infos[i];
		}
		vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
		descriptors_dirty = false;
	}

	VkCommandBuffer const cmd = sl.cmd;
	vkResetCommandBuffer(cmd, 0);
	VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vkBeginCommandBuffer(cmd, &begin);

	// uploads, once the previous batches are done reading and copying
	VkMemoryBarrier reused_memory{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	reused_memory.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	reused_memory.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &reused_memory, 0, nullptr, 0, nullptr);
	VkBufferCopy const region{ 0, 0, bytes };
	vkCmdCopyBuffer(cmd, sl.host.handle, data.handle, 1, &region);
	if (!texture_copies.empty())
		vkCmdCopyBuffer(cmd, sl.host.handle, texbuf.handle, u32(texture_copies.size()), texture_copies.data());
	VkMemoryBarrier uploaded{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	uploaded.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	uploaded.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &uploaded, 0, nullptr, 0, nullptr);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);

	// replay
	bool in_pass = false;
	VkPipeline bound = VK_NULL_HANDLE;
	for (command const &c : commands)
	{
		if (c.type == CMD_LATCH)
		{
			// the frame buffer copied to the frame shown, then cleared
			// for the next frame (count set)
			if (in_pass)
				vkCmdEndRenderPass(cmd);
			in_pass = false;
			bound = VK_NULL_HANDLE;
			if (!color_ready)
			{
				begin_pass(cmd, color_passes, color_framebuffer, color_ready, width, height);
				vkCmdEndRenderPass(cmd);
			}
			VkImageMemoryBarrier before[2]{};
			for (VkImageMemoryBarrier &b : before)
			{
				b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
				b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
				b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
			}
			before[0].image = color.handle;
			before[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			before[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			before[1].image = front.handle;
			before[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
			before[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			if (!front_ready)
				before[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			front_ready = true;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, before);
			VkImageCopy region{};
			region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			region.extent = { u32(width), u32(height), 1 };
			vkCmdCopyImage(cmd, color.handle, VK_IMAGE_LAYOUT_GENERAL, front.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
			VkImageMemoryBarrier after[2] = { before[0], before[1] };
			after[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
			after[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
			after[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			after[1].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
			after[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
			after[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 2, after);
			if (c.count)
			{
				begin_pass(cmd, color_passes, color_framebuffer, color_ready, width, height);
				in_pass = true;
				VkClearAttachment clears[2]{};
				clears[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				clears[0].colorAttachment = 0;
				clears[0].clearValue.color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
				clears[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
				clears[1].clearValue.depthStencil = { 0.0f, 0 };
				VkClearRect rect{};
				rect.rect = { { 0, 0 }, { u32(width), u32(height) } };
				rect.layerCount = 1;
				vkCmdClearAttachments(cmd, 2, clears, 1, &rect);
			}
			continue;
		}
		if (c.type == CMD_MIX)
		{
			if (in_pass)
				vkCmdEndRenderPass(cmd);
			in_pass = false;
			bound = VK_NULL_HANDLE;
			if (!color_ready)
			{
				begin_pass(cmd, color_passes, color_framebuffer, color_ready, width, height);
				vkCmdEndRenderPass(cmd);
			}
			begin_pass(cmd, display_passes, display_framebuffer, display_ready, display_width, display_height);
			VkRect2D const band{ { 0, c.top }, { u32(c.width), u32(c.bottom - c.top) } };
			vkCmdSetScissor(cmd, 0, 1, &band);
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mix_pipeline);
			push_constants push = c.mix;
			push.inv_width = 1.0f / display_width;
			push.inv_height = 1.0f / display_height;
			push.base += value_base;
			vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
			vkCmdDraw(cmd, 3, 1, 0, 0);
			vkCmdEndRenderPass(cmd);
			continue;
		}
		if (!in_pass)
		{
			begin_pass(cmd, color_passes, color_framebuffer, color_ready, width, height);
			in_pass = true;
		}
		if (c.type == CMD_CLEARZ)
		{
			// the depth of the rows shown (taitotz_renderer::draw)
			VkClearAttachment clear{};
			clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
			clear.clearValue.depthStencil = { 0.0f, 0 };
			VkClearRect rect{};
			rect.rect = { { 0, c.top }, { u32(width), u32(c.bottom - c.top) } };
			rect.layerCount = 1;
			vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
			continue;
		}
		VkPipeline const pipeline = (c.type == CMD_DIRECT) ? direct_pipeline : object_pipeline;
		if (pipeline != bound)
		{
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			bound = pipeline;
		}
		push_constants push{};
		push.inv_width = 1.0f / width;
		push.inv_height = 1.0f / height;
		push.base = tri_base + c.first * TR_SIZE;
		push.scale = scale;
		vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
		vkCmdDraw(cmd, c.count * 3, 1, 0, 0);
	}
	if (in_pass)
		vkCmdEndRenderPass(cmd);

	// copy the display image into a texture of the display, or out (not
	// into the frame being shown)
	int rb = -1;
	vk3d_share::target *const shared = copy_out ? share->acquire(share_area) : nullptr;
	if (shared)
		share->record(cmd, *shared, display.handle, VK_IMAGE_LAYOUT_GENERAL, 0, 0);
	else if (copy_out)
	{
		for (int i = 0; (i < READBACKS) && (rb < 0); i++)
		{
			int const index = (next_readback + i) % READBACKS;
			if (index != shown)
				rb = index;
		}
		next_readback = (rb + 1) % READBACKS;
		VkBufferImageCopy copy{};
		copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
		copy.imageExtent = { u32(readback_width), u32(readback_height), 1 };
		vkCmdCopyImageToBuffer(cmd, display.handle, VK_IMAGE_LAYOUT_GENERAL, readback[rb].host.handle, 1, &copy);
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
	bool const ok = vkQueueSubmit(queue, 1, &submit, sl.fence) == VK_SUCCESS;
	if (ok && shared)
		share->submitted(*shared, true);
	sl.busy = ok;
	flushes++;
	commands.clear();
	tris.clear();
	values.clear();
	prims_pending = false;
	if (!ok)
	{
		failed = true;
		return false;
	}
	if (copy_out)
		last_shared = shared;
	if (shared)
		share->tag(*shared) = slot_index;
	if (rb >= 0)
	{
		readback[rb].slot = slot_index;
		readback[rb].ready = false;
		last_readback = rb;
	}
	return true;
}


void taitotz_vk::impl::complete(readback_entry &entry)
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


bitmap_rgb32 *taitotz_vk::impl::show(int index, rectangle const &visible)
{
	// high-resolution screen pixel (x, y) is display pixel (x - left, y - top);
	// the read-back is waited for in frame_ready()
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


void taitotz_vk::impl::latch(bool clear)
{
	command cmd{};
	cmd.type = CMD_LATCH;
	cmd.count = clear ? 1 : 0;
	commands.push_back(cmd);
}


bool taitotz_vk::impl::mix(push_constants const &push, int top, int bottom, rectangle const &visible, bool flipping, bitmap_rgb32 *&frame)
{
	// the rows of this update into the display image, then their depth
	// cleared; the frame is read back once its bottom is reached
	frame = nullptr;
	int const w = visible.width() * scale;
	int const h = visible.height() * scale;
	bool const last = bottom >= visible.bottom();
	int const first_row = top;
	int const last_row = bottom;
	top = std::max(top, visible.top());
	bottom = std::min(bottom, visible.bottom());
	if (top <= bottom)
	{
		// without flips, the frame buffer as it is
		if (!flipping)
			latch(false);
		command cmd{};
		cmd.type = CMD_MIX;
		cmd.top = (top - visible.top()) * scale;
		cmd.bottom = (bottom + 1 - visible.top()) * scale;
		cmd.width = w;
		cmd.mix = push;
		cmd.mix.scale = scale;
		cmd.mix.color_width = width;
		cmd.mix.color_height = height;
		cmd.mix.left = visible.left() * scale;
		cmd.mix.top = visible.top() * scale;
		commands.push_back(cmd);
		mixes++;
	}
	int const clear_top = std::max(first_row, 0) * scale;
	int const clear_bottom = std::min((last_row + 1) * scale, height);
	if (!flipping && (clear_top < clear_bottom))
	{
		command cmd{};
		cmd.type = CMD_CLEARZ;
		cmd.top = clear_top;
		cmd.bottom = clear_bottom;
		commands.push_back(cmd);
	}
	if (!last)
	{
		band_pending = true;
		return true;
	}
	band_pending = false;
	share_area = rectangle(visible.left() * scale, visible.left() * scale + w - 1, visible.top() * scale, visible.top() * scale + h - 1);
	if (!flush(w, h))
		return false;
	if (last_shared)
	{
		// in a texture of the display: its batch is waited for in frame_ready()
		shown_shared = last_shared;
		frames++;
		frame = &share->bitmap(*last_shared);
		return true;
	}
	if (last_readback < 0)
		return false;
	shown_shared = nullptr;
	frame = show(last_readback, visible);
	return true;
}


//**************************************************************************
//  PUBLIC INTERFACE
//**************************************************************************

std::unique_ptr<taitotz_vk> taitotz_vk::create(int scale, int width, int height, u32 const *texture_ram, std::string &error)
{
	auto state = std::make_unique<impl>();
	if (!state->init(error))
		return nullptr;
	state->scale = scale;
	state->width = width * scale;
	state->height = height * scale;
	state->texram = texture_ram;
	if (!state->create_targets())
	{
		error = "frame buffer allocation failed";
		return nullptr;
	}
	return std::unique_ptr<taitotz_vk>(new taitotz_vk(std::move(state)));
}


taitotz_vk::taitotz_vk(std::unique_ptr<impl> &&p)
	: m(std::move(p))
{
}


taitotz_vk::~taitotz_vk()
{
}


std::string const &taitotz_vk::device_name() const
{
	return m->name;
}


void taitotz_vk::triangle(vertex const *v, rectangle const &clip, bool direct, u32 texture, u32 alpha, u32 texmode, u32 fog)
{
	impl &s = *m;
	if (s.failed)
		return;
	s.add_triangle(v, clip, direct, texture, alpha, texmode, fog);

	// send batches to the GPU as they fill, without waiting
	if (s.tris.size() >= BATCH_RECORDS)
		s.flush(0, 0);
}


void taitotz_vk::texture_written(offs_t offset)
{
	impl &s = *m;

	// the triangles waiting to be sent read texture RAM as it was
	if (s.prims_pending)
	{
		s.texture_flushes++;
		s.flush(0, 0);
	}
	s.texture_dirty[(offset & (TEXTURE_WORDS - 1)) / TEXTURE_PAGE] = true;
}


void taitotz_vk::resync()
{
	impl &s = *m;
	std::fill(s.texture_dirty.begin(), s.texture_dirty.end(), true);
}


void taitotz_vk::frame_ready()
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


void taitotz_vk::flip()
{
	impl &s = *m;
	if (!s.failed)
		s.latch(true);
}


bool taitotz_vk::update(u32 const *overlay, rectangle const &cliprect, rectangle const &visible, bitmap_rgb32 *&frame, bool flipping, u32 key)
{
	impl &s = *m;
	frame = nullptr;
	if (s.failed || visible.empty() || (visible.left() < 0) || (visible.top() < 0) || !s.ensure_display(visible.width() * s.scale, visible.height() * s.scale))
		return false;

	// the 2D layer of the rows of this update, two pixels per word
	push_constants push{};
	int const first = std::max(cliprect.top(), visible.top());
	int const last = std::min(cliprect.bottom(), visible.bottom());
	push.base = u32(s.values.size());
	push.native_top = first;
	if (first <= last)
	{
		size_t const words = size_t(last + 1 - first) * (OVERLAY_WIDTH / 2);
		s.values.resize(s.values.size() + words);
		std::memcpy(&s.values[push.base], overlay + size_t(first) * (OVERLAY_WIDTH / 2), words * 4);
		if (BIT(key, 15))
		{
			// the key color is transparent
			u32 const k = key & 0x7fff;
			for (size_t i = 0; i < words; i++)
			{
				u32 &w = s.values[push.base + i];
				if ((w & 0xffff) == (0x8000 | k))
					w &= ~0x8000u;
				if ((w >> 16) == (0x8000 | k))
					w &= ~0x80000000u;
			}
		}
	}
	return s.mix(push, cliprect.top(), cliprect.bottom(), visible, flipping, frame);
}


hires3d_output::gpu_texture taitotz_vk::shared_texture(bitmap_rgb32 const *frame)
{
	impl &s = *m;
	vk3d_share::target *const shared = s.share->find(frame);
	return shared ? s.share->texture(*shared) : hires3d_output::gpu_texture();
}
