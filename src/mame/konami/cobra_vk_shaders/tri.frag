// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Cobra pixel pipeline, ported from render_color_scan and
// render_texture_scan: texel fetch from texture RAM, bilinear filter, alpha
// test, Gouraud modulation and the blend against the frame buffer, output
// as colour + factor * destination (dual-source blending).  Compiled with
// ALPHA_TEST for the polygons with the alpha test; without it the shader
// never discards, so the depth test can run before it
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"

layout(std430, set = 0, binding = CB_TEXTURE) readonly buffer texture_t { uint tex[]; };
layout(std430, set = 0, binding = CB_DATA) readonly buffer data_t { uint data[]; };

layout(location = 0) noperspective in vec4 wuv;
layout(location = 1) noperspective in vec4 rgba;
layout(location = 2) flat in uvec4 info;    // the polygon record

layout(location = 0, index = 0) out vec4 out_color;
layout(location = 0, index = 1) out vec4 out_factor;

// cobra_renderer::texture_fetch, as (a, r, g, b): the texture repeats
ivec4 fetch(uint base, uint u, uint v, uint width, uint height, uint format)
{
	u &= width - 1u;
	v &= height - 1u;
	uint word = tex[(base + ((v * width + u) >> 1)) & (TEXTURE_WORDS - 1u)];
	uint texel = ((u & 1u) != 0u) ? (word & 0xffffu) : (word >> 16);
	if (format == 6u)
	{
		int a = int(texel & 0xfu);
		return ivec4(a | (a << 4), int((texel & 0xf000u) >> 8), int((texel & 0x0f00u) >> 4), int(texel & 0x00f0u));
	}
	return ivec4(((texel & 1u) != 0u) ? 0xff : 0, int((texel & 0xf800u) >> 8), int((texel & 0x07c0u) >> 3), int((texel & 0x003eu) << 2));
}

// rgbaint_t::bilinear_filter: each row interpolated and halved, then the
// rows interpolated
ivec4 bilinear_filter(ivec4 c00, ivec4 c01, ivec4 c10, ivec4 c11, int u, int v)
{
	ivec4 row0 = c00 * (256 - u) + c01 * u;
	ivec4 row1 = c10 * (256 - u) + c11 * u;
	return ((row0 >> 1) * (256 - v) + (row1 >> 1) * v) >> 15;
}

void main()
{
	uint flags = info.x;

	// render_color_scan: the Gouraud colour, opaque
	if ((flags & CF_TEXTURE) == 0u)
	{
		uvec3 c = min(uvec3(ivec3(rgba.xyz)), uvec3(255u));
		out_color = vec4(vec3(c) * (1.0 / 255.0), 1.0);
		out_factor = vec4(0.0);
		return;
	}

	// render_texture_scan
	float w = wuv.x;
	float oow = (w == 0.0) ? 1.0 : (1.0 / w);
	uint width = info.z;
	uint height = info.w;
	float tex_u = (wuv.y * oow) * float(width);
	float tex_v = (wuv.z * oow) * float(height);
	float fu = floor(tex_u);
	float fv = floor(tex_v);
	uint iu = uint(int(fu));
	uint iv = uint(int(fv));
	int lerp_u = int((tex_u - fu) * 255.0) & 0xff;
	int lerp_v = int((tex_v - fv) * 255.0) & 0xff;
	uint base = info.y;
	uint format = (flags >> CF_FORMAT_SHIFT) & 7u;
	ivec4 texel = bilinear_filter(
			fetch(base, iu, iv, width, height, format), fetch(base, iu + 1u, iv, width, height, format),
			fetch(base, iu, iv + 1u, width, height, format), fetch(base, iu + 1u, iv + 1u, width, height, format),
			lerp_u, lerp_v);

	int a = texel.x;
#ifdef ALPHA_TEST
	if (a == 0)
		discard;
#endif

	ivec3 gouraud = ivec3(rgba.xyz);
	ivec3 c = (texel.yzw * gouraud) >> 8;
	if (a != 0xff)
	{
		// ((c * a) >> 8) + ((fb * (0xff - a)) >> 8), clamped
		out_color = vec4(vec3((c * a) >> 8) * (1.0 / 255.0), 1.0);
		out_factor = vec4(vec3(float(0xff - a) * (1.0 / 256.0)), 0.0);
	}
	else
	{
		out_color = vec4(vec3(clamp(c, 0, 255)) * (1.0 / 255.0), 1.0);
		out_factor = vec4(0.0);
	}
}
