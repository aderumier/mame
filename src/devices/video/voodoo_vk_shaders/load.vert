// license:BSD-3-Clause
// copyright-holders:njz3
// a narrow target drawn again from the frame buffer memory (load.frag):
// record N (address, row stride in bytes) covers the whole target with
// vertices 6N to 6N+5
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"

layout(std430, set = 0, binding = VKB_PIXELS) readonly buffer pixels_t { uint pixels[]; };

layout(location = 0) flat out uint address;
layout(location = 1) flat out uint stride;

const vec2 corners[6] = vec2[6](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));

void main()
{
	uint index = uint(gl_VertexIndex) / 6u;
	address = pixels[index * 2u];
	stride = pixels[index * 2u + 1u];
	gl_Position = vec4(corners[uint(gl_VertexIndex) % 6u] * 2.0 - 1.0, 0.0, 1.0);
}
