// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Zeus polygons: the box of the columns and rows they may cover, in the
// render window
#version 450
#extension GL_GOOGLE_include_directive : require

#define VERTEX_SHADER
#include "layout.h"
#include "common.h"

layout(location = 0) flat out uint record;

void main()
{
	record = pc.base + (uint(gl_VertexIndex) / 6u) * PR_SIZE;
	float winx = float(int(data[record + PR_WINX]));
	float winy = float(int(data[record + PR_WINY]));
	gl_Position = box_position(
			winx + float(int(data[record + PR_BOXLEFT])), winy + float(int(data[record + PR_TOP])),
			winx + float(int(data[record + PR_BOXRIGHT])), winy + float(int(data[record + PR_BOTTOM])));
}
