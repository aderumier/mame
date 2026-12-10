// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Type Zero triangles: the GPU rasterises them and interpolates their
// parameters in screen space, as the scanline renderers do
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"
#include "common.h"

layout(location = 0) flat out uint record;
layout(location = 1) noperspective out vec3 params0;   // 1/Z, U/Z, V/Z (U, V)
layout(location = 2) noperspective out vec3 params1;   // normal
layout(location = 3) noperspective out vec2 params2;   // second U/Z, V/Z

float F(uint offset) { return uintBitsToFloat(data[offset]); }

void main()
{
	uint index = uint(gl_VertexIndex);
	record = pc.base + (index / 3u) * uint(TR_SIZE);
	uint vert = record + uint(TR_VERTS) + (index % 3u) * uint(TV_SIZE);
	vec2 pos = vec2(F(vert + uint(TV_X)), F(vert + uint(TV_Y)));
	params0 = vec3(F(vert + uint(TV_P)), F(vert + uint(TV_P + 1)), F(vert + uint(TV_P + 2)));
	params1 = vec3(F(vert + uint(TV_P + 3)), F(vert + uint(TV_P + 4)), F(vert + uint(TV_P + 5)));
	params2 = vec2(F(vert + uint(TV_P + 6)), F(vert + uint(TV_P + 7)));

	// depth: 1/Z scaled by a power of two, compared greater; the direct
	// polygons have no depth test
	float z = ((data[record + uint(TR_FLAGS)] & TF_DIRECT) != 0u) ? 0.0 : params0.x * (1.0 / 4096.0);
	gl_Position = vec4(pos * pc.inv_size * 2.0 - 1.0, z, 1.0);
}
