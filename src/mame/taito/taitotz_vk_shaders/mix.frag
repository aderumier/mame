// license:BSD-3-Clause
// copyright-holders:SPiRiT
// the Type Zero screen at the high resolution: the 3D frame buffer, with
// the opaque pixels of the native 2D layer over it (screen_update)
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"
#include "common.h"

layout(set = 0, binding = VB_COLOR) uniform sampler2D color;

layout(location = 0) out vec4 out_color;

void main()
{
	int x = int(gl_FragCoord.x) + pc.left;
	int y = int(gl_FragCoord.y) + pc.top;
	int sx = x / pc.scale;
	int sy = y / pc.scale;

	// pixel sx of a row is the 16-bit value sx ^ 1 of the row
	uint k = uint((sy - pc.native_top) * OVERLAY_WIDTH + (sx ^ 1));
	uint p = (data[pc.base + (k >> 1)] >> ((k & 1u) * 16u)) & 0xffffu;
	if ((p & 0x8000u) != 0u)
	{
		out_color = vec4(float((p >> 10) & 0x1fu), float((p >> 5) & 0x1fu), float(p & 0x1fu), 31.875) * (8.0 / 255.0);
		return;
	}
	vec4 c = vec4(0.0, 0.0, 0.0, 1.0);
	if ((x < pc.color_width) && (y < pc.color_height))
		c = vec4(texelFetch(color, ivec2(x, y), 0).rgb, 1.0);
	out_color = c;
}
