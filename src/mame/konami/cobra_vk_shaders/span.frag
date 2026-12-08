// license:BSD-3-Clause
// copyright-holders:SPiRiT
// pixel writes: the ARGB value of the native pixel
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"

layout(std430, set = 0, binding = CB_DATA) readonly buffer data_t { uint data[]; };

layout(push_constant) uniform push_t
{
	vec2 inv_size;
	uint base;
	uint values;
	int scale;
} pc;

layout(location = 0) flat in uint values;
layout(location = 1) flat in int x0;
layout(location = 2) flat in uint flags;
layout(location = 0) out vec4 out_color;

void main()
{
	uint i = ((flags & SF_CONSTANT) != 0u) ? 0u : uint(int(gl_FragCoord.x) / pc.scale - x0);
	uint v = data[values + i];
	out_color = vec4(float((v >> 16) & 0xffu), float((v >> 8) & 0xffu), float(v & 0xffu), float(v >> 24)) * (1.0 / 255.0);
}
