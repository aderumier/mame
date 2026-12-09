// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    cobra_vk.cpp

    Vulkan renderer for the Konami Cobra 3D board at a higher resolution
    (mame3d).

    Triangles (a record per triangle, three vertices), pixel writes and
    clears are recorded on the CPU in emulation order and sent to the GPU
    in batches, up to three in flight.  Each batch uploads its data and the
    texture RAM pages written since the previous batch, and draws into the
    page images.  At the screen update a batch composes the screen (native
    PSAC layers and the page shown) into the display image, which is read
    back or copied into a texture of the display (vk3d_share).

***************************************************************************/

#include "emu.h"
#include "cobra_vk.h"

#include "vk3d_context.h"
#include "vk3d_share.h"

#include <algorithm>
#include <cstring>
#include <vector>


namespace {

#include "cobra_vk_shaders/layout.h"

// shaders compiled with glslc from cobra_vk_shaders (see NOTES.md)
u32 const s_tri_vert[] = {
#include "cobra_vk_shaders/tri.vert.spv.inc"
};
u32 const s_tri_frag[] = {
#include "cobra_vk_shaders/tri.frag.spv.inc"
};
u32 const s_tri_at_frag[] = {
#include "cobra_vk_shaders/tri_at.frag.spv.inc"
};
u32 const s_span_vert[] = {
#include "cobra_vk_shaders/span.vert.spv.inc"
};
u32 const s_span_frag[] = {
#include "cobra_vk_shaders/span.frag.spv.inc"
};
u32 const s_compose_vert[] = {
#include "cobra_vk_shaders/compose.vert.spv.inc"
};
u32 const s_compose_frag[] = {
#include "cobra_vk_shaders/compose.frag.spv.inc"
};

constexpr VkFormat COLOR_FORMAT = VK_FORMAT_B8G8R8A8_UNORM;
constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_D32_SFLOAT;
constexpr float FAR_DEPTH = 0.0f;   // the cleared depth: 1/Z, infinitely far
constexpr u32 TEXTURE_BYTES = TEXTURE_WORDS * 4;
constexpr u32 TEXTURE_PAGE = 0x4000;                    // texture RAM uploaded in pages
constexpr u32 TEXTURE_PAGES = TEXTURE_BYTES / TEXTURE_PAGE;
constexpr int SLOTS = 3;
constexpr int READBACKS = 3;
constexpr size_t BATCH_VERTICES = 3 * 4096;

enum command_type : u8 { CMD_TRIANGLES, CMD_SPANS, CMD_CLEAR };

struct command
{
	command_type type;
	u8 page;
	u8 variant;         // triangles: zmode 7 | alpha test << 1 | no depth write << 2
	u32 first;          // first vertex or span
	u32 count;
};

struct push_constants
{
	float inv_width, inv_height;
	u32 base, values;
	s32 scale;
};

struct compose_constants
{
	u32 back, front;
	s32 native_width, scale;
};

} // anonymous namespace


struct cobra_vk::impl : vk3d_context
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

	VkRenderPass passes[4]{};   // colour cleared (1) or loaded, depth cleared (2) or loaded
	VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
	VkPipelineLayout layout = VK_NULL_HANDLE;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkDescriptorSet set = VK_NULL_HANDLE;
	VkPipeline tri_pipelines[8]{};  // zmode 7 | alpha test << 1 | no depth write << 2
	VkPipeline span_pipeline = VK_NULL_HANDLE;

	// composing the screen into the display image
	VkRenderPass compose_pass = VK_NULL_HANDLE;
	VkDescriptorSetLayout compose_set_layout = VK_NULL_HANDLE;
	VkPipelineLayout compose_layout = VK_NULL_HANDLE;
	VkDescriptorPool compose_pool = VK_NULL_HANDLE;
	VkDescriptorSet compose_sets[2]{};
	VkSampler sampler = VK_NULL_HANDLE;
	VkPipeline compose_pipeline = VK_NULL_HANDLE;
	image display;
	VkFramebuffer display_framebuffer = VK_NULL_HANDLE;
	bool compose_pending = false;
	int compose_page = 0;
	int native_width = 0;
	std::vector<u32> layers;    // native back and front layers
	int shown_readback = -1;

	// textures of the display the composed frames go to instead of being read back
	std::unique_ptr<vk3d_share> share;
	vk3d_share::target *compose_shared = nullptr; // texture of the frame being composed
	vk3d_share::target *shown_shared = nullptr;   // texture of the frame shown

	int scale = 1;
	int width = 0;              // page images
	int height = 0;
	image color[2];
	image depth;
	VkFramebuffer framebuffers[2]{};
	bool color_ready[2]{};
	bool depth_ready = false;
	int back_page = 1;          // the front page is the other one

	u32 const *texture_ram = nullptr;
	buffer texture;
	std::vector<bool> texture_dirty;    // per texture RAM page
	bool tris_pending = false;          // triangles of the batch read texture RAM
	buffer data;
	bool descriptors_dirty = true;
	slot slots[SLOTS];
	int next_slot = 0;
	bool failed = false;

	readback_entry readback[READBACKS];
	int next_readback = 0;
	int last_readback = -1;

	std::vector<u32> records;
	std::vector<u32> vertices;
	std::vector<u32> spans;
	std::vector<u32> values;
	std::vector<command> commands;

	// statistics, shown with -verbose
	osd_ticks_t wait_ticks = 0;
	u64 triangles = 0;
	u32 flushes = 0;
	u32 composes = 0;
	u32 flips = 0;

	~impl();

	bool init(std::string &error);
	bool init_compose(std::string &error);
	VkPipeline make_pipeline(VkShaderModule vertex, VkShaderModule fragment, bool triangles, int zmode, bool depth_write);
	bool create_targets();
	void wait_slot(slot &target);
	void wait_all();
	void add(command const &cmd);
	void begin_pass(VkCommandBuffer cmd, int page);
	bool flush(bool wait);
	void complete(readback_entry &entry);
};


//**************************************************************************
//  SETUP
//**************************************************************************

cobra_vk::impl::~impl()
{
	if (flushes)
		osd_printf_verbose("cobra_vk: %u batches, %u flips, %u composed frames, %u triangles, %.1f ms waiting for the GPU\n",
				flushes, flips, composes, u32(triangles), wait_ticks * 1000.0 / osd_ticks_per_second());
	if (device && vkDestroyDevice)
	{
		vkDeviceWaitIdle(device);
		for (int i = 0; i < 2; i++)
		{
			if (framebuffers[i])
				vkDestroyFramebuffer(device, framebuffers[i], nullptr);
			destroy_image(color[i]);
		}
		destroy_image(depth);
		if (display_framebuffer)
			vkDestroyFramebuffer(device, display_framebuffer, nullptr);
		destroy_image(display);
		for (readback_entry &entry : readback)
			destroy_buffer(entry.host);
		if (compose_pipeline)
			vkDestroyPipeline(device, compose_pipeline, nullptr);
		if (compose_layout)
			vkDestroyPipelineLayout(device, compose_layout, nullptr);
		if (compose_pool)
			vkDestroyDescriptorPool(device, compose_pool, nullptr);
		if (compose_set_layout)
			vkDestroyDescriptorSetLayout(device, compose_set_layout, nullptr);
		if (sampler)
			vkDestroySampler(device, sampler, nullptr);
		if (compose_pass)
			vkDestroyRenderPass(device, compose_pass, nullptr);
		for (slot &target : slots)
		{
			destroy_buffer(target.host);
			if (target.fence)
				vkDestroyFence(device, target.fence, nullptr);
		}
		destroy_buffer(texture);
		destroy_buffer(data);
		for (VkPipeline p : tri_pipelines)
			if (p)
				vkDestroyPipeline(device, p, nullptr);
		if (span_pipeline)
			vkDestroyPipeline(device, span_pipeline, nullptr);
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


bool cobra_vk::impl::init(std::string &error)
{
	// dual-source blending for the frame buffer blend, depth clamping for
	// the Z beyond the cleared depth
	VkPhysicalDeviceFeatures wanted{};
	wanted.dualSrcBlend = VK_TRUE;
	wanted.depthClamp = VK_TRUE;
	if (!init_device(error, &wanted))
		return false;
	share = std::make_unique<vk3d_share>(*this);
	if (!enabled_features().dualSrcBlend || !enabled_features().depthClamp)
	{
		error = "the GPU lacks dualSrcBlend or depthClamp";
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
		VkPipelineStageFlags const stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		VkAccessFlags const access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		VkSubpassDependency dependencies[2]{};
		dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		dependencies[0].dstSubpass = 0;
		dependencies[0].srcStageMask = stages | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		dependencies[0].dstStageMask = stages;
		dependencies[0].srcAccessMask = access | VK_ACCESS_SHADER_READ_BIT;
		dependencies[0].dstAccessMask = access;
		dependencies[1].srcSubpass = 0;
		dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		dependencies[1].srcStageMask = stages;
		dependencies[1].dstStageMask = stages | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		dependencies[1].srcAccessMask = access;
		dependencies[1].dstAccessMask = access | VK_ACCESS_SHADER_READ_BIT;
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

	// texture RAM; records, vertices, spans, values and layers
	VkDescriptorSetLayoutBinding bindings[2]{};
	for (int i = 0; i < 2; i++)
	{
		bindings[i].binding = i;
		bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		bindings[i].descriptorCount = 1;
		bindings[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	VkDescriptorSetLayoutCreateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = 2;
	set_info.pBindings = bindings;
	vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout);
	VkPushConstantRange push_range{ VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push_constants) };
	VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 1;
	layout_info.pSetLayouts = &set_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push_range;
	vkCreatePipelineLayout(device, &layout_info, nullptr, &layout);
	VkDescriptorPoolSize pool_size{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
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

	VkShaderModule const tri_vert = create_module(s_tri_vert, sizeof(s_tri_vert));
	VkShaderModule const tri_frag = create_module(s_tri_frag, sizeof(s_tri_frag));
	VkShaderModule const tri_at_frag = create_module(s_tri_at_frag, sizeof(s_tri_at_frag));
	VkShaderModule const span_vert = create_module(s_span_vert, sizeof(s_span_vert));
	VkShaderModule const span_frag = create_module(s_span_frag, sizeof(s_span_frag));
	if (!tri_vert || !tri_frag || !tri_at_frag || !span_vert || !span_frag)
	{
		error = "shader rejected";
		return false;
	}
	for (int variant = 0; variant < 8; variant++)
		if (!(tri_pipelines[variant] = make_pipeline(tri_vert, (variant & 2) ? tri_at_frag : tri_frag, true, (variant & 1) ? 7 : 3, !(variant & 5))))
		{
			error = "pipeline creation failed";
			return false;
		}
	span_pipeline = make_pipeline(span_vert, span_frag, false, 7, false);
	if (!span_pipeline)
	{
		error = "pipeline creation failed";
		return false;
	}
	if (!init_compose(error))
		return false;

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

	if (!create_device_buffer(texture, TEXTURE_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
	{
		error = "texture RAM allocation failed";
		return false;
	}
	texture_dirty.assign(TEXTURE_PAGES, true);
	return true;
}


bool cobra_vk::impl::init_compose(std::string &error)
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
	VkAttachmentReference ref{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkSubpassDescription subpass{};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &ref;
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
	if (vkCreateRenderPass(device, &pass_info, nullptr, &compose_pass) != VK_SUCCESS)
	{
		error = "vkCreateRenderPass failed";
		return false;
	}

	// set 0: the batch data, set 1: a page
	VkDescriptorSetLayoutBinding binding{};
	binding.binding = 0;
	binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	binding.descriptorCount = 1;
	binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	VkDescriptorSetLayoutCreateInfo set_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
	set_info.bindingCount = 1;
	set_info.pBindings = &binding;
	vkCreateDescriptorSetLayout(device, &set_info, nullptr, &compose_set_layout);
	VkDescriptorSetLayout const set_layouts[2] = { set_layout, compose_set_layout };
	VkPushConstantRange push_range{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(compose_constants) };
	VkPipelineLayoutCreateInfo layout_info{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	layout_info.setLayoutCount = 2;
	layout_info.pSetLayouts = set_layouts;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges = &push_range;
	vkCreatePipelineLayout(device, &layout_info, nullptr, &compose_layout);
	VkDescriptorPoolSize pool_size{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 };
	VkDescriptorPoolCreateInfo pool_info{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
	pool_info.maxSets = 2;
	pool_info.poolSizeCount = 1;
	pool_info.pPoolSizes = &pool_size;
	vkCreateDescriptorPool(device, &pool_info, nullptr, &compose_pool);
	VkDescriptorSetLayout const page_layouts[2] = { compose_set_layout, compose_set_layout };
	VkDescriptorSetAllocateInfo alloc{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
	alloc.descriptorPool = compose_pool;
	alloc.descriptorSetCount = 2;
	alloc.pSetLayouts = page_layouts;
	if (vkAllocateDescriptorSets(device, &alloc, compose_sets) != VK_SUCCESS)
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

	VkShaderModule const vertex = create_module(s_compose_vert, sizeof(s_compose_vert));
	VkShaderModule const fragment = create_module(s_compose_frag, sizeof(s_compose_frag));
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
	info.layout = compose_layout;
	info.renderPass = compose_pass;
	if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &compose_pipeline) != VK_SUCCESS)
	{
		error = "compose pipeline creation failed";
		return false;
	}
	return true;
}


VkPipeline cobra_vk::impl::make_pipeline(VkShaderModule vertex, VkShaderModule fragment, bool triangles, int zmode, bool depth_write)
{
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
	raster.depthClampEnable = VK_TRUE;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

	// triangles: 1/Z >= stored 1/Z (nearer or equal), written unless the
	// depth mask is 0, or zmode 7: always, the depth left alone; pixel
	// writes leave the depth alone
	VkPipelineDepthStencilStateCreateInfo depth_state{ VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	depth_state.depthTestEnable = VK_TRUE;
	depth_state.depthWriteEnable = (triangles && depth_write) ? VK_TRUE : VK_FALSE;
	depth_state.depthCompareOp = (zmode == 7) ? VK_COMPARE_OP_ALWAYS : VK_COMPARE_OP_GREATER_OR_EQUAL;

	// triangles: colour = output 0 + output 1 * destination
	VkPipelineColorBlendAttachmentState blend{};
	blend.blendEnable = triangles ? VK_TRUE : VK_FALSE;
	blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
	blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR;
	blend.colorBlendOp = VK_BLEND_OP_ADD;
	blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
	blend.alphaBlendOp = VK_BLEND_OP_ADD;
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
	info.pDepthStencilState = &depth_state;
	info.pColorBlendState = &blending;
	info.pDynamicState = &dynamic;
	info.layout = layout;
	info.renderPass = passes[0];
	VkPipeline result = VK_NULL_HANDLE;
	if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &result) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return result;
}


bool cobra_vk::impl::create_targets()
{
	if (u32(std::max(width, height)) > properties.limits.maxImageDimension2D)
		return false;
	for (int i = 0; i < 2; i++)
		if (!create_image(color[i], width, height, COLOR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
			return false;
	if (!create_image(display, width, height, COLOR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
		return false;
	VkFramebufferCreateInfo display_info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	display_info.renderPass = compose_pass;
	display_info.attachmentCount = 1;
	display_info.pAttachments = &display.view;
	display_info.width = width;
	display_info.height = height;
	display_info.layers = 1;
	if (vkCreateFramebuffer(device, &display_info, nullptr, &display_framebuffer) != VK_SUCCESS)
		return false;
	for (int i = 0; i < 2; i++)
	{
		VkDescriptorImageInfo image_info{ sampler, color[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
		VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
		write.dstSet = compose_sets[i];
		write.dstBinding = 0;
		write.descriptorCount = 1;
		write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		write.pImageInfo = &image_info;
		vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
	}
	if (!create_image(depth, width, height, DEPTH_FORMAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT))
		return false;
	for (int i = 0; i < 2; i++)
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
	for (readback_entry &entry : readback)
		if (!create_buffer(entry.host, VkDeviceSize(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
			return false;
	return true;
}


void cobra_vk::impl::wait_slot(slot &target)
{
	if (!target.busy)
		return;
	osd_ticks_t const start = osd_ticks();
	vkWaitForFences(device, 1, &target.fence, VK_TRUE, ~u64(0));
	wait_ticks += osd_ticks() - start;
	target.busy = false;
}


void cobra_vk::impl::wait_all()
{
	for (slot &target : slots)
		wait_slot(target);
}


void cobra_vk::impl::add(command const &cmd)
{
	if (!commands.empty() && (cmd.type != CMD_CLEAR))
	{
		command &last = commands.back();
		if ((last.type == cmd.type) && (last.page == cmd.page) && (last.variant == cmd.variant) && (last.first + last.count == cmd.first))
		{
			last.count += cmd.count;
			return;
		}
	}
	commands.push_back(cmd);

	// send batches to the GPU as they fill, without waiting
	if ((vertices.size() >= BATCH_VERTICES * CV_SIZE) || (values.size() >= (1 << 20)))
		flush(false);
}


void cobra_vk::impl::begin_pass(VkCommandBuffer cmd, int page)
{
	// a page not drawn yet starts transparent, the depth at the cleared Z
	int const variant = (color_ready[page] ? 0 : 1) | (depth_ready ? 0 : 2);
	VkClearValue clears[2];
	clears[0].color = { { 0.0f, 0.0f, 0.0f, 0.0f } };
	clears[1].depthStencil = { FAR_DEPTH, 0 };
	VkRenderPassBeginInfo pass{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
	pass.renderPass = passes[variant];
	pass.framebuffer = framebuffers[page];
	pass.renderArea = { { 0, 0 }, { u32(width), u32(height) } };
	pass.clearValueCount = 2;
	pass.pClearValues = clears;
	vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
	color_ready[page] = true;
	depth_ready = true;
	VkViewport const viewport{ 0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f };
	vkCmdSetViewport(cmd, 0, 1, &viewport);
	vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
}


//-------------------------------------------------
//  flush - send the pending work to the GPU, with
//  the composition of the screen if pending
//-------------------------------------------------

bool cobra_vk::impl::flush(bool wait)
{
	if (failed)
		return false;
	bool const textures = std::find(texture_dirty.begin(), texture_dirty.end(), true) != texture_dirty.end();
	if (commands.empty() && !compose_pending && !textures)
		return true;

	int const slot_index = next_slot;
	slot &sl = slots[slot_index];
	next_slot = (next_slot + 1) % SLOTS;
	wait_slot(sl);

	// records, vertices, spans, values, layers, then the texture RAM pages
	u32 const rec = 0;
	u32 const vert = rec + u32(records.size());
	u32 const span = vert + u32(vertices.size());
	u32 const val = span + u32(spans.size());
	u32 const lay = val + u32(values.size());
	u32 const total = lay + (compose_pending ? u32(layers.size()) : 0);
	VkDeviceSize const bytes = std::max<VkDeviceSize>(VkDeviceSize(total) * 4, 4);
	u32 dirty_pages = 0;
	for (bool dirty : texture_dirty)
		dirty_pages += dirty ? 1 : 0;
	VkDeviceSize const host_bytes = bytes + VkDeviceSize(dirty_pages) * TEXTURE_PAGE;
	if (data.size < bytes)
	{
		wait_all();
		destroy_buffer(data);
		if (!create_device_buffer(data, std::max<VkDeviceSize>(bytes * 3 / 2, 1 << 20), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
			return failed = true, false;
		descriptors_dirty = true;
	}
	if (sl.host.size < host_bytes)
	{
		destroy_buffer(sl.host);
		if (!create_buffer(sl.host, std::max<VkDeviceSize>(host_bytes * 3 / 2, 1 << 20), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false))
			return failed = true, false;
	}
	u32 *const out = reinterpret_cast<u32 *>(sl.host.mapped);
	std::copy(records.begin(), records.end(), out + rec);
	std::copy(vertices.begin(), vertices.end(), out + vert);
	std::copy(spans.begin(), spans.end(), out + span);
	std::copy(values.begin(), values.end(), out + val);
	if (compose_pending)
		std::copy(layers.begin(), layers.end(), out + lay);
	std::vector<VkBufferCopy> texture_copies;
	VkDeviceSize staged = bytes;
	for (u32 page = 0; page < TEXTURE_PAGES; page++)
	{
		if (!texture_dirty[page])
			continue;
		std::memcpy(reinterpret_cast<u8 *>(sl.host.mapped) + staged, reinterpret_cast<u8 const *>(texture_ram) + page * TEXTURE_PAGE, TEXTURE_PAGE);
		if (!texture_copies.empty() && (texture_copies.back().dstOffset + texture_copies.back().size == VkDeviceSize(page) * TEXTURE_PAGE))
			texture_copies.back().size += TEXTURE_PAGE;
		else
			texture_copies.push_back({ staged, VkDeviceSize(page) * TEXTURE_PAGE, TEXTURE_PAGE });
		staged += TEXTURE_PAGE;
		texture_dirty[page] = false;
	}
	flush_buffer(sl.host, 0, host_bytes);

	if (descriptors_dirty)
	{
		wait_all();
		buffer const *const sources[2] = { &texture, &data };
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

	// uploads, once the previous batch is done reading
	VkMemoryBarrier reused{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	reused.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
	reused.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &reused, 0, nullptr, 0, nullptr);
	VkBufferCopy const region{ 0, 0, bytes };
	vkCmdCopyBuffer(cmd, sl.host.handle, data.handle, 1, &region);
	if (!texture_copies.empty())
		vkCmdCopyBuffer(cmd, sl.host.handle, texture.handle, u32(texture_copies.size()), texture_copies.data());
	VkMemoryBarrier uploaded{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	uploaded.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	uploaded.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &uploaded, 0, nullptr, 0, nullptr);

	// replay
	int current = -1;
	VkPipeline bound = VK_NULL_HANDLE;
	for (command const &c : commands)
	{
		if (c.page != current)
		{
			if (current >= 0)
				vkCmdEndRenderPass(cmd);
			begin_pass(cmd, c.page);
			current = c.page;
			bound = VK_NULL_HANDLE;
		}
		if (c.type == CMD_CLEAR)
		{
			// fill(0xff000000) and the depth at the cleared Z
			VkClearAttachment attachments[2] = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, {} }, { VK_IMAGE_ASPECT_DEPTH_BIT, 0, {} } };
			attachments[0].clearValue.color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
			attachments[1].clearValue.depthStencil = { FAR_DEPTH, 0 };
			VkClearRect const rect{ { { 0, 0 }, { u32(width), u32(height) } }, 0, 1 };
			vkCmdClearAttachments(cmd, 2, attachments, 1, &rect);
			continue;
		}
		VkPipeline const pipeline = (c.type == CMD_TRIANGLES) ? tri_pipelines[c.variant] : span_pipeline;
		if (pipeline != bound)
		{
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			bound = pipeline;
		}
		if (c.type == CMD_TRIANGLES)
		{
			push_constants const push = { 1.0f / width, 1.0f / height, vert, val, scale };
			vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
			vkCmdDraw(cmd, c.count, 1, c.first, 0);
		}
		else
		{
			push_constants const push = { 1.0f / width, 1.0f / height, span + c.first * SR_SIZE, val, scale };
			vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
			vkCmdDraw(cmd, c.count * 6, 1, 0, 0);
		}
	}
	if (current >= 0)
		vkCmdEndRenderPass(cmd);

	// compose the screen into the display image and copy it out
	int rb = -1;
	if (compose_pending)
	{
		int const page = compose_page;
		if (!color_ready[page])
		{
			begin_pass(cmd, page);
			vkCmdEndRenderPass(cmd);
		}
		if (!compose_shared)
		{
			for (int i = 0; (i < READBACKS) && (rb < 0); i++)
				if (((next_readback + i) % READBACKS) != shown_readback)
					rb = (next_readback + i) % READBACKS;
			next_readback = (rb + 1) % READBACKS;
		}

		VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
		barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = color[page].handle;
		barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
		VkRenderPassBeginInfo pass{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
		pass.renderPass = compose_pass;
		pass.framebuffer = display_framebuffer;
		pass.renderArea = { { 0, 0 }, { u32(width), u32(height) } };
		vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
		VkViewport const viewport{ 0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f };
		vkCmdSetViewport(cmd, 0, 1, &viewport);
		vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compose_pipeline);
		VkDescriptorSet const sets[2] = { set, compose_sets[page] };
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compose_layout, 0, 2, sets, 0, nullptr);
		compose_constants const constants = { lay, lay + u32(layers.size() / 2), native_width, scale };
		vkCmdPushConstants(cmd, compose_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
		vkCmdDraw(cmd, 3, 1, 0, 0);
		vkCmdEndRenderPass(cmd);
		barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
		barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

		if (compose_shared)
			share->record(cmd, *compose_shared, display.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 0);
		else
		{
			VkBufferImageCopy copy{};
			copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			copy.imageExtent = { u32(width), u32(height), 1 };
			vkCmdCopyImageToBuffer(cmd, display.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback[rb].host.handle, 1, &copy);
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
	vkEndCommandBuffer(cmd);

	VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &cmd;
	vkResetFences(device, 1, &sl.fence);
	bool const ok = vkQueueSubmit(queue, 1, &submit, sl.fence) == VK_SUCCESS;
	sl.busy = ok;
	flushes++;
	if (ok && compose_pending && compose_shared)
	{
		share->submitted(*compose_shared, true);
		share->tag(*compose_shared) = slot_index;
	}
	commands.clear();
	records.clear();
	vertices.clear();
	spans.clear();
	values.clear();
	tris_pending = false;
	if (!ok)
		return failed = true, false;

	if (rb >= 0)
	{
		readback[rb].slot = slot_index;
		readback[rb].ready = false;
		last_readback = rb;
	}
	if (wait)
		wait_slot(sl);
	return true;
}


void cobra_vk::impl::complete(readback_entry &entry)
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


//**************************************************************************
//  PUBLIC INTERFACE
//**************************************************************************

std::unique_ptr<cobra_vk> cobra_vk::create(int scale, int width, int height, u32 const *texture_ram, std::string &error)
{
	auto state = std::make_unique<impl>();
	if (!state->init(error))
		return nullptr;
	state->scale = scale;
	state->width = width * scale;
	state->height = height * scale;
	state->texture_ram = texture_ram;
	if (!state->create_targets())
	{
		error = "frame buffer allocation failed";
		return nullptr;
	}
	return std::unique_ptr<cobra_vk>(new cobra_vk(std::move(state)));
}


cobra_vk::cobra_vk(std::unique_ptr<impl> &&state)
	: m(std::move(state))
{
}


cobra_vk::~cobra_vk()
{
}


std::string const &cobra_vk::device_name() const
{
	return m->name;
}


void cobra_vk::triangle(poly const &p, vertex const *v)
{
	impl &s = *m;
	if (s.failed)
		return;
	u32 const record = u32(s.records.size());
	s.records.push_back((p.texture ? CF_TEXTURE : 0) | (p.alpha_test ? CF_ALPHATEST : 0) | ((p.tex_format & 7) << CF_FORMAT_SHIFT) |
			((p.blend_src & 0xf) << CF_SRC_SHIFT) | ((p.blend_dst & 0xf) << CF_DST_SHIFT));
	s.records.push_back(p.tex_address & (TEXTURE_WORDS - 1));
	s.records.push_back(p.tex_width);
	s.records.push_back(p.tex_height);

	u32 const first = u32(s.vertices.size() / CV_SIZE);
	for (int i = 0; i < 3; i++)
	{
		float const values[10] = { v[i].x * s.scale, v[i].y * s.scale, v[i].z, v[i].w, v[i].u, v[i].v, v[i].r, v[i].g, v[i].b, v[i].a };
		for (float value : values)
		{
			u32 bits;
			std::memcpy(&bits, &value, 4);
			s.vertices.push_back(bits);
		}
		s.vertices.push_back(record);
		s.vertices.push_back(0);
	}
	if (p.texture)
		s.tris_pending = true;

	command cmd{};
	cmd.type = CMD_TRIANGLES;
	cmd.page = u8(s.back_page);
	cmd.variant = ((p.zmode == 7) ? 1 : 0) | ((p.texture && p.alpha_test) ? 2 : 0) | (p.depth_write ? 0 : 4);
	cmd.first = first;
	cmd.count = 3;
	s.triangles++;
	s.add(cmd);
}


void cobra_vk::pixels(int buffer, int x, int y, int count, u32 const *values, bool constant)
{
	impl &s = *m;
	if (s.failed || (count <= 0) || (y < 0) || (y * s.scale >= s.height) || (x < 0) || (x * s.scale >= s.width))
		return;
	count = std::min(count, s.width / s.scale - x);
	u32 const index = u32(s.spans.size() / SR_SIZE);
	s.spans.push_back(x);
	s.spans.push_back(y);
	s.spans.push_back(count);
	s.spans.push_back(u32(s.values.size()));
	s.spans.push_back(constant ? SF_CONSTANT : 0);
	s.values.insert(s.values.end(), values, values + (constant ? 1 : count));

	command cmd{};
	cmd.type = CMD_SPANS;
	cmd.page = u8((buffer == BACK) ? s.back_page : (s.back_page ^ 1));
	cmd.first = index;
	cmd.count = 1;
	s.add(cmd);
}


void cobra_vk::flip()
{
	impl &s = *m;
	s.flips++;
	s.back_page ^= 1;
	command cmd{};
	cmd.type = CMD_CLEAR;
	cmd.page = u8(s.back_page);
	s.add(cmd);
}


void cobra_vk::texture_written(u32 offset)
{
	impl &s = *m;

	// the triangles waiting to be sent read texture RAM as it was
	if (s.tris_pending)
		s.flush(false);
	s.texture_dirty[(offset & (TEXTURE_WORDS - 1)) * 4 / TEXTURE_PAGE] = true;
}


void cobra_vk::resync()
{
	impl &s = *m;
	std::fill(s.texture_dirty.begin(), s.texture_dirty.end(), true);
}


bitmap_rgb32 *cobra_vk::compose(int buffer, bitmap_rgb32 const &back, bitmap_rgb32 const &front, rectangle const &clip)
{
	impl &s = *m;
	if (s.failed || (clip.width() * s.scale != s.width) || (clip.height() * s.scale != s.height))
		return nullptr;

	// the native layers of the area the frame buffer covers
	int const nwidth = clip.width();
	int const nheight = clip.height();
	s.native_width = nwidth;
	s.layers.resize(size_t(2) * nwidth * nheight);
	for (int y = 0; y < nheight; y++)
	{
		std::memcpy(&s.layers[size_t(y) * nwidth], &back.pix(clip.top() + y, clip.left()), nwidth * 4);
		std::memcpy(&s.layers[size_t(nheight + y) * nwidth], &front.pix(clip.top() + y, clip.left()), nwidth * 4);
	}
	s.composes++;
	s.compose_pending = true;
	s.compose_page = (buffer == BACK) ? s.back_page : (s.back_page ^ 1);

	// into a texture of the display when it can draw one: high-resolution
	// screen pixel (x, y) is image pixel (x - left, y - top)
	s32 const left = clip.left() * s.scale;
	s32 const top = clip.top() * s.scale;
	s.compose_shared = s.share->acquire(rectangle(left, left + s.width - 1, top, top + s.height - 1));
	vk3d_share::target *const shared = s.compose_shared;
	bool const ok = s.flush(false);
	s.compose_pending = false;
	s.compose_shared = nullptr;
	if (ok && shared)
	{
		s.shown_shared = shared;
		s.shown_readback = -1;
		return &s.share->bitmap(*shared);
	}
	s.shown_shared = nullptr;
	if (!ok || (s.last_readback < 0))
		return nullptr;
	// read back in frame_ready()
	int const index = s.last_readback;
	impl::readback_entry &entry = s.readback[index];
	u32 *const base = reinterpret_cast<u32 *>(entry.host.mapped) - (ptrdiff_t(top) * s.width + left);
	entry.view.wrap(base, left + s.width, top + s.height, s.width);
	s.shown_readback = index;
	return &entry.view;
}


void cobra_vk::frame_ready()
{
	impl &s = *m;
	if (s.shown_shared)
	{
		// a frame shown again needs no wait: the batch is only waited for once
		int &slot = s.share->tag(*s.shown_shared);
		if (slot >= 0)
			s.wait_slot(s.slots[slot]);
		slot = -1;
	}
	else if (s.shown_readback >= 0)
		s.complete(s.readback[s.shown_readback]);
}


hires3d_output::gpu_texture cobra_vk::shared_texture(bitmap_rgb32 const *frame)
{
	impl &s = *m;
	vk3d_share::target *const shared = s.share->find(frame);
	return shared ? s.share->texture(*shared) : hires3d_output::gpu_texture();
}
