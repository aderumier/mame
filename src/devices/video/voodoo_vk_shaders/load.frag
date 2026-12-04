// license:BSD-3-Clause
// copyright-holders:njz3
// each pixel of a narrow target from its native pixel in the frame buffer
// memory (RGB 5-6-5), as the native rasterizer would find it
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"

layout(std430, set = 0, binding = VKB_TMU0) readonly buffer tmu0_t { uint ram0[]; };

layout(push_constant) uniform push_t
{
	vec2 inv_size;
	int scale;
	int pad;
} pc;

layout(location = 0) flat in uint address;
layout(location = 1) flat in uint stride;
layout(location = 0) out vec4 out_color;

void main()
{
	uvec2 native = uvec2(gl_FragCoord.xy) / uint(pc.scale);
	uint byte = address + native.y * stride + native.x * 2u;
	uint word = byte >> 2;
	uint value = (word < uint(ram0.length())) ? ((ram0[word] >> ((byte & 2u) * 8u)) & 0xffffu) : 0u;
	uint r = (value >> 11) & 31u;
	uint g = (value >> 5) & 63u;
	uint b = value & 31u;
	out_color = vec4(float((r << 3) | (r >> 2)), float((g << 2) | (g >> 4)), float((b << 3) | (b >> 2)), 255.0) * (1.0 / 255.0);
}
