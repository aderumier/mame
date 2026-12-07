// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Konami M2 Triangle Engine: declarations shared by the shaders

layout(std430, set = 0, binding = VB_DATA) readonly buffer data_t { uint data[]; };

layout(push_constant) uniform push_t
{
	vec2 inv_size;      // 1 / image size
	uint base;          // first triangle record of the draw
	int scale;          // image pixels per frame buffer pixel
} pc;
