// license:BSD-3-Clause
// copyright-holders:SPiRiT
// the screen as screen_update_cobra builds it: the native PSAC back layer,
// the frame buffer over it (pixels of value 0 are transparent, as for
// copybitmap_trans), the opaque pixels of the native front layer over both
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"

layout(std430, set = 0, binding = CB_DATA) readonly buffer data_t { uint data[]; };
layout(set = 1, binding = 0) uniform sampler2D page;

layout(push_constant) uniform push_t
{
	uint back;          // native layers, ARGB, native_width per row
	uint front;
	int native_width;
	int scale;
} pc;

layout(location = 0) out vec4 out_color;

vec4 color_of(uint v) { return vec4(float((v >> 16) & 0xffu), float((v >> 8) & 0xffu), float(v & 0xffu), float(v >> 24)) * (1.0 / 255.0); }

void main()
{
	ivec2 xy = ivec2(gl_FragCoord.xy);
	ivec2 n = xy / pc.scale;
	uint index = uint(n.y * pc.native_width + n.x);
	uint front = data[pc.front + index];
	if ((front >> 24) != 0u)
	{
		out_color = color_of(front);
		return;
	}
	vec4 c = texelFetch(page, xy, 0);
	if (c != vec4(0.0))
	{
		out_color = vec4(c.rgb, 1.0);
		return;
	}
	out_color = color_of(data[pc.back + index]);
}
