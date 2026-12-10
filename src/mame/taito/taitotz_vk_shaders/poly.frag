// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Type Zero pixels: draw_scanline and draw_scanline_noz of taitotz.cpp.
// The result is blended as color + destination * keep (dual-source), which
// gives the opaque, kept, additive, alpha and per-channel blends.
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"
#include "common.h"

layout(std430, set = 0, binding = VB_TEXTURE) readonly buffer texture_t { uint texram[]; };

layout(location = 0) flat in uint record;
layout(location = 1) noperspective in vec3 params0;
layout(location = 2) noperspective in vec3 params1;
layout(location = 3) noperspective in vec2 params2;

layout(location = 0, index = 0) out vec4 out_color;
layout(location = 0, index = 1) out vec4 out_keep;

uint fetch(uint texture, float u, float v)
{
	// generate_texel_address
	int iu = int(u) & 0x3f;
	int iv = int(v) & 0x3f;
	uint addr = uint(iu & 1) + uint(iu >> 1) * 4u + uint(iv & 1) * 2u + uint(iv >> 1) * 128u;
	return texram[texture * 0x1000u + addr];
}

void put(ivec3 color, vec3 keep)
{
	out_color = vec4(vec3(color) * (1.0 / 255.0), 1.0);
	out_keep = vec4(keep, 0.0);
}

// fog (video register 0x10000103), at view depth z: toward the fog color,
// or toward black for the additive polygons
ivec3 fogged(ivec3 c, float z, uint fog, bool to_black)
{
	if ((fog & 0x80000000u) == 0u)
		return c;
	float x = float((fog >> 8) & 0x1fu) / 507904.0;
	float y = -float(fog & 0x1fu) / 31.0;
	float amount = 1.0 - exp2(-1.66015 * max(x * z + y, 0.0));
	uint col = fog >> 16;
	vec3 target = to_black ? vec3(0.0) : vec3(float((col >> 10) & 0x1fu), float((col >> 5) & 0x1fu), float(col & 0x1fu)) * 8.0;
	return ivec3(mix(vec3(c), target, amount));
}

void leave()
{
	out_color = vec4(0.0);
	out_keep = vec4(1.0);
}

void main()
{
	// the view window (the cliprect of the scanline renderers)
	ivec2 n = ivec2(gl_FragCoord.xy) / pc.scale;
	uint lo = data[record + uint(TR_CLIP_MIN)];
	uint hi = data[record + uint(TR_CLIP_MAX)];
	if ((n.x < int(lo & 0xffffu)) || (n.y < int(lo >> 16)) || (n.x > int(hi & 0xffffu)) || (n.y > int(hi >> 16)))
		discard;

	uint texture = data[record + uint(TR_TEXTURE)];
	uint flags = data[record + uint(TR_FLAGS)];
	int alpha = int(flags & 0x1fu);
	bool alpha_enable = (flags & 0x80u) != 0u;

	if ((flags & TF_DIRECT) != 0u)
	{
		// draw_scanline_noz
		uint texel = fetch(texture, params0.y, params0.z);
		uint texel0 = texel & 0xffffu;
		uint texel1 = ((flags & TF_LOW) != 0u) ? texel0 : (texel >> 16);
		if ((texel0 & 0x8000u) != 0u)
		{
			leave();
			return;
		}
		ivec3 c = ivec3((texel1 & 0x7c00u) >> 7, (texel1 & 0x03e0u) >> 2, (texel1 & 0x001fu) << 3);
		c |= c >> 5;
		if (alpha_enable && (alpha < 0x1f))
		{
			int a = alpha + 1;
			put((c * a) >> 5, vec3(float(32 - a) / 32.0));
		}
		else
			put(c, vec3(0.0));
		return;
	}

	// draw_scanline
	uint fog = data[record + uint(TR_FOG)];
	float z = 1.0 / params0.x;
	uint texel = fetch(texture, params0.y * z, params0.z * z);
	uint texmode = (flags >> TF_MODE_SHIFT) & 3u;
	// modes 0 (opaque, the road and terrain; in the high half when the
	// polygon selects it) and 3 (lit; a second texture in the high half):
	// the colour is in the low half
	bool low = ((texmode == 0u) && ((flags & TF_UPPER) == 0u)) || (texmode == 3u);
	uint texel0 = low ? (texel & 0xffffu) : (texel >> 16);
	uint texel1 = low ? (texel >> 16) : (texel & 0xffffu);
	uint mask = ((flags & TF_UPPER) != 0u) ? texel : texel0;
	if ((mask & 0x8000u) != 0u)
	{
		leave();
		return;
	}
	ivec3 c0 = ivec3((texel0 & 0x7c00u) >> 7, (texel0 & 0x03e0u) >> 2, (texel0 & 0x001fu) << 3);
	if (texmode == 2u)
	{
		// texture alpha mask: added
		if ((texel1 & 0x8000u) != 0u)
			leave();
		else
			put(fogged(c0, z, fog, true), vec3(1.0));
	}
	else if (texmode == 1u)
	{
		// texel0: RGB alpha levels, texel1: RGB colour
		ivec3 a = ivec3((texel0 >> 10) & 0x1fu, (texel0 >> 5) & 0x1fu, texel0 & 0x1fu);
		ivec3 c1 = ivec3((texel1 & 0x7c00u) >> 7, (texel1 & 0x03e0u) >> 2, (texel1 & 0x001fu) << 3);
		put((fogged(c1, z, fog, false) * (31 - a)) >> 5, vec3(a) / 32.0);
	}
	else if (texmode == 0u)
		put(fogged(c0, z, fog, false), vec3(0.0));
	else
	{
		// lighting (params1: the per-vertex light of each component), then
		// polygon alpha blending
		ivec3 c = clamp(ivec3(vec3(c0) * params1), 0, 255);
		if ((flags & TF_ENV) != 0u)
		{
			// the second texture, added
			uint env = fetch(texture, params2.x * z, params2.y * z) >> 16;
			c = min(c + ivec3((env & 0x7c00u) >> 7, (env & 0x03e0u) >> 2, (env & 0x001fu) << 3), 255);
		}
		c = fogged(c, z, fog, false);
		if (alpha_enable && (alpha < 0x1f))
		{
			int a = alpha + 1;
			put((c * a) >> 5, vec3(float(31 - a) / 32.0));
		}
		else
			put(c, vec3(0.0));
	}
}
