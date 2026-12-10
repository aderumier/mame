// license:BSD-3-Clause
// copyright-holders:SPiRiT
// declarations shared by the shaders

layout(std430, set = 0, binding = VB_DATA) readonly buffer data_t { uint data[]; };

layout(push_constant) uniform push_t
{
	vec2 inv_size;      // of the target
	uint base;          // primitives: first record; mix: first overlay word
	int scale;
	int left;           // high-resolution screen pixel of target pixel (0, 0)
	int top;
	int native_top;     // native row of the first overlay row uploaded
	int color_width;    // 3D frame buffer size
	int color_height;
} pc;
