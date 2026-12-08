// license:BSD-3-Clause
// copyright-holders:SPiRiT
// pixel writes: a run of native pixels in a row, each a block of scale x
// scale target pixels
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

layout(location = 0) flat out uint values;
layout(location = 1) flat out int x0;
layout(location = 2) flat out uint flags;

void main()
{
	uint span = pc.base + (uint(gl_VertexIndex) / 6u) * SR_SIZE;
	int x = int(data[span + SR_X]);
	int y = int(data[span + SR_Y]);
	int count = int(data[span + SR_COUNT]);
	values = pc.values + data[span + SR_VALUES];
	x0 = x;
	flags = data[span + SR_FLAGS];

	uint corner = uint(gl_VertexIndex) % 6u;
	bool r = (corner == 1u) || (corner == 3u) || (corner == 4u);
	bool b = (corner == 2u) || (corner == 4u) || (corner == 5u);
	vec2 pos = vec2(float((r ? (x + count) : x) * pc.scale), float((b ? (y + 1) : y) * pc.scale));
	gl_Position = vec4(pos * pc.inv_size * 2.0 - 1.0, 0.0, 1.0);
}
