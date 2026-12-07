// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Konami M2 Triangle Engine triangles, as the Triangle Engine set them up:
// the colours, u/w, v/w and 1/w are iterated linearly on the screen, as it
// does, and the depth is 1/w
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"
#include "common.h"

layout(location = 0) flat out uint record;
layout(location = 1) noperspective out vec4 colour;
layout(location = 2) noperspective out vec3 uvw;

float F(uint offset) { return uintBitsToFloat(data[offset]); }

void main()
{
	uint index = uint(gl_VertexIndex);
	record = pc.base + (index / 3u) * GR_SIZE;
	uint v = record + GR_VERTS + (index % 3u) * GV_SIZE;
	vec2 pos = vec2(F(v + GV_X), F(v + GV_Y)) * float(pc.scale);
	colour = vec4(F(v + GV_R), F(v + GV_G), F(v + GV_B), F(v + GV_A));
	uvw = vec3(F(v + GV_UW), F(v + GV_VW), F(v + GV_W));
	// stored as 16 bits of 1/w (the setup scaling by 8^wrange is undone)
	float depth = clamp(F(v + GV_W), 0.0, 65535.0 / 65536.0);
	gl_Position = vec4(pos * pc.inv_size * 2.0 - 1.0, depth, 1.0);
}
