// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Cobra triangles: vertices read from the batch data; the parameters are
// interpolated linearly across the screen like poly_manager does; the depth
// is Z scaled by 2^-24 (exact in floating point), clamped by the GPU
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"

layout(std430, set = 0, binding = CB_DATA) readonly buffer data_t { uint data[]; };

layout(push_constant) uniform push_t
{
	vec2 inv_size;
	uint base;
} pc;

layout(location = 0) noperspective out vec4 wuv;     // 1/z, u/z, v/z
layout(location = 1) noperspective out vec4 rgba;
layout(location = 2) flat out uvec4 info;   // the polygon record

float F(uint index) { return uintBitsToFloat(data[index]); }

void main()
{
	uint v = pc.base + uint(gl_VertexIndex) * CV_SIZE;
	vec2 pos = vec2(F(v), F(v + 1u));
	float z = F(v + 2u);
	wuv = vec4(F(v + 3u), F(v + 4u), F(v + 5u), 0.0);
	rgba = vec4(F(v + 6u), F(v + 7u), F(v + 8u), F(v + 9u));
	uint record = data[v + 10u];
	info = uvec4(data[record + CR_FLAGS], data[record + CR_TEXADDR], data[record + CR_TEXWIDTH], data[record + CR_TEXHEIGHT]);
	gl_Position = vec4(pos * pc.inv_size * 2.0 - 1.0, z * (1.0 / 16777216.0), 1.0);
}
