// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Zeus polygons, rasterised as poly_manager::render_polygon does: the edges
// of the left and right chains at this row give its extent and the
// parameters at its first pixel, stepped in integers to this pixel; then
// render_poly: depth, colour key and bilinear filter of the palette texels,
// and the blend modes as colour + factor * destination (dual-source
// blending), or render_poly_solid_fixedz
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"
#include "common.h"

layout(std430, set = 0, binding = VB_WAVERAM) readonly buffer waveram_t { uint waveram[]; };

layout(location = 0) flat in uint record;
layout(location = 0, index = 0) out vec4 out_colour;
layout(location = 0, index = 1) out vec4 out_factor;

uint state;

float F(uint offset) { return uintBitsToFloat(data[record + offset]); }
uint S(uint offset) { return data[state + offset]; }

// poly_manager::round_coordinate
int round_coordinate(float value)
{
	float ipart = floor(value);
	return int(ipart) + ((value - ipart > 0.5) ? 1 : 0);
}

// WAVERAM_READ8 and WAVERAM_READ16 from a byte offset in wave RAM 0
uint read8(uint byteoffs)
{
	byteoffs &= WAVERAM_BYTES - 1u;
	return (waveram[byteoffs >> 2] >> ((byteoffs & 3u) * 8u)) & 0xffu;
}

uint read16(uint byteoffs)
{
	byteoffs &= WAVERAM_BYTES - 2u;
	return (waveram[byteoffs >> 2] >> ((byteoffs & 2u) * 8u)) & 0xffffu;
}

// get_texel_4bit, get_texel_8bit, get_texel_alt_4bit, get_texel_alt_8bit
uint get_texel(uint format, uint base, int y, int x, int width)
{
	if (format == TF_4BIT)
		return (read8(base + uint((y / 2) * (width * 2) + ((x / 8) << 3) + ((y & 1) << 2) + ((x / 2) & 3))) >> (4u * uint(x & 1))) & 0x0fu;
	if (format == TF_8BIT)
		return read8(base + uint((y / 2) * (width * 2) + ((x / 4) << 3) + ((y & 1) << 2) + (x & 3)));
	if (format == TF_4BIT_ALT)
		return (read8(base + uint((y / 4) * (width * 4) + ((x / 4) << 3) + ((y & 3) << 1) + ((x / 2) & 1))) >> (4u * uint(x & 1))) & 0x0fu;
	return read8(base + uint((y / 4) * (width * 4) + ((x / 2) << 3) + ((y & 3) << 1) + (x & 1)));
}

// an RGB555 colour, each channel pal5bit
uvec3 rgb555(uint colour)
{
	uvec3 c = uvec3((colour >> 10) & 0x1fu, (colour >> 5) & 0x1fu, colour & 0x1fu);
	return (c << 3) | (c >> 2);
}

// rgbaint_t::bilinear_filter (SSE): each row interpolated, halved, then
// the rows interpolated
uvec3 bilinear_filter(uvec3 c00, uvec3 c01, uvec3 c10, uvec3 c11, uint u, uint v)
{
	uvec3 row0 = c00 * (256u - u) + c01 * u;
	uvec3 row1 = c10 * (256u - u) + c11 * u;
	return ((row0 >> 1u) * (256u - v) + (row1 >> 1u) * v) >> 15u;
}

// the colour written: clamped, then its top 5 bits (pal5bit when shown)
vec4 quantised(uvec3 c)
{
	c = min(c, uvec3(0xffu)) >> 3u;
	c = (c << 3) | (c >> 2);
	return vec4(vec3(c) * (1.0 / 255.0), 1.0);
}

void main()
{
	int x = int(gl_FragCoord.x) - int(data[record + PR_WINX]);
	int y = int(gl_FragCoord.y) - int(data[record + PR_WINY]);
	state = pc.states + data[record + PR_STATE] * PS_SIZE;
	if ((y < int(data[record + PR_TOP])) || (y >= int(data[record + PR_BOTTOM])))
		discard;

	// the edges of the left and right chains at this row
	precise float fully = float(y) + 0.5;
	float maxy = F(PR_MAXY);
	uint nleft = data[record + PR_LEFT];
	uint nright = data[record + PR_RIGHT];
	uint ledge = PR_EDGES;
	uint lend = PR_EDGES + (nleft - 1u) * ES_SIZE;
	while ((ledge < lend) && (fully > F(ledge + ES_Y2)) && (fully < maxy))
		ledge += ES_SIZE;
	uint redge = PR_EDGES + nleft * ES_SIZE;
	uint rend = redge + (nright - 1u) * ES_SIZE;
	while ((redge < rend) && (fully > F(redge + ES_Y2)) && (fully < maxy))
		redge += ES_SIZE;
	precise float startx = F(ledge + ES_X1) + (fully - F(ledge + ES_Y1)) * F(ledge + ES_DXDY);
	precise float stopx = F(redge + ES_X1) + (fully - F(redge + ES_Y1)) * F(redge + ES_DXDY);

	// the extent, clipped
	int istartx = round_coordinate(startx);
	int istopx = round_coordinate(stopx);
	if (istartx > istopx)
	{
		int swap = istartx;
		istartx = istopx;
		istopx = swap;
	}
	istartx = max(istartx, int(data[record + PR_CLIPLEFT]));
	istopx = min(istopx, int(data[record + PR_CLIPRIGHT]));
	if ((x < istartx) || (x >= istopx))
		discard;

	uint flags = S(PS_FLAGS);
	uint mode = flags & PF_MODE;
	if (mode == PM_FILL)
	{
		out_colour = colour_value(S(PS_SOLID));
		out_factor = vec4(0.0);
		gl_FragDepth = depth_value(int(S(PS_ZOFFSET)));
		return;
	}

	// the parameters at the first pixel of the extent, then this pixel's,
	// in integer steps: z, u, v
	precise float ldy = fully - F(ledge + ES_Y1);
	precise float rdy = fully - F(redge + ES_Y1);
	precise float oox = 1.0 / (stopx - startx);
	int steps = x - istartx;
	int param[3];
	for (uint i = 0u; i < 3u; i++)
	{
		precise float lparam = F(ledge + ES_P + i) + ldy * F(ledge + ES_DPDY + i);
		precise float rparam = F(redge + ES_P + i) + rdy * F(redge + ES_DPDY + i);
		precise float dpdx = (rparam - lparam) * oox;
		precise float start = lparam + (float(istartx) + 0.5 - startx) * dpdx;
		param[i] = int(start) + steps * int(dpdx);
	}
	int curz = param[0];
	int curu = param[1];
	int curv = param[2];

	// depth
	int depth = min((curz >> 16) + int(S(PS_ZOFFSET)), 0x7fff);
	if (((flags & PF_DEPTH_TEST) != 0u) && (depth < 0))
		discard;
	gl_FragDepth = depth_value(depth);

	// source colour
	uvec3 src;
	if (mode == PM_SOLID)
	{
		src = rgb555(S(PS_SOLID));
	}
	else
	{
		uint format = (flags & PF_FORMAT) >> PF_FORMAT_SHIFT;
		uint base = S(PS_TEXBASE);
		int width = int(S(PS_TEXWIDTH));
		int u0 = curu >> 8;
		int v0 = int(S(PS_VOFFSET)) + (curv >> 8);
		uint texels[4];
		texels[0] = get_texel(format, base, v0, u0, width);
		texels[1] = get_texel(format, base, v0, u0 + 1, width);
		texels[2] = get_texel(format, base, v0 + 1, u0, width);
		texels[3] = get_texel(format, base, v0 + 1, u0 + 1, width);

		// zeus_apply_color_key: keyed on the nearest texel, the keyed
		// neighbours take its colour
		uint ufrac = uint(curu) & 0xffu;
		uint vfrac = uint(curv) & 0xffu;
		uint transcolor = S(PS_TRANS);
		uint nearest = texels[((vfrac > 0x80u) ? 2 : 0) + ((ufrac > 0x80u) ? 1 : 0)];
		if (nearest == transcolor)
			discard;
		uint palette = S(PS_PALETTE);
		uvec3 colour[4];
		for (int i = 0; i < 4; i++)
			colour[i] = rgb555(read16(palette + ((texels[i] == transcolor) ? nearest : texels[i]) * 2u));
		src = bilinear_filter(colour[0], colour[1], colour[2], colour[3], ufrac, vfrac);
	}

	// blend modes; the destination is added by the blending, unquantised
	uint alpha = S(PS_ALPHA);
	uint srca = alpha & 0xffu;
	uint dsta = (alpha >> 8) & 0xffu;
	uint blend = S(PS_BLEND);
	if ((blend == BLEND_OPAQUE2) || (blend == BLEND_OPAQUE3))
	{
		out_colour = quantised((src * 0xffu) >> 8u);
		out_factor = vec4(0.0);
	}
	else if (blend == BLEND_OPAQUE5)
	{
		out_colour = quantised((src * srca) >> 8u);
		out_factor = vec4(0.0);
	}
	else if (blend == BLEND_ADD1)
	{
		out_colour = vec4(vec3((src * srca) >> 8u) * (1.0 / 255.0), 1.0);
		out_factor = vec4(1.0);
	}
	else if (blend == BLEND_ADD2)
	{
		out_colour = vec4(vec3((src * srca) >> 8u) * (1.0 / 255.0), 1.0);
		out_factor = vec4(float(dsta << 1) * (1.0 / 256.0));
	}
	else if (blend == BLEND_MUL1)
	{
		out_colour = vec4(0.0, 0.0, 0.0, 1.0);
		out_factor = vec4(vec3((src * (srca << 1)) >> 8u) * (1.0 / 256.0), 0.0);
	}
	else
	{
		out_colour = quantised(src);
		out_factor = vec4(0.0);
	}
}
