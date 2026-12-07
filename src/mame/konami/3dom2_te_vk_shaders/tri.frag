// license:BSD-3-Clause
// copyright-holders:SPiRiT
// Konami M2 Triangle Engine pixels, as 3dom2_te.cpp computes them:
// perspective-correct texture coordinates, the texture mapper (texel
// formats, PIP, point or bilinear filter), the texture blender, and the
// destination blender.  Blending with the frame buffer is done by the
// fixed-function stage with dual-source blending: output 0 is the texture
// term (colour times its coefficient), output 1 the frame buffer
// coefficient, combined by the ALU operation (add, subtract).
#version 450
#extension GL_GOOGLE_include_directive : require

#include "layout.h"
#include "common.h"

layout(location = 0) flat in uint record;
layout(location = 1) noperspective in vec4 colour;
layout(location = 2) noperspective in vec3 uvw;
layout(location = 0, index = 0) out vec4 out_colour;
layout(location = 0, index = 1) out vec4 out_factor;

uint st;
uint S(uint offset) { return data[st + offset]; }

uint tram(uint addr) { return data[S(ST_TRAM) + (addr & (TRAM_WORDS - 1u))]; }
uint pip(uint addr) { return data[S(ST_PIP) + (addr & (PIP_WORDS - 1u))]; }

//-------------------------------------------------
//  texture mapper
//-------------------------------------------------

uint tram_bitdepth(uint exptype)
{
	uint depth = 0u;
	if ((exptype & 0x400u) != 0u) depth += exptype & 0xfu;
	if ((exptype & 0x800u) != 0u) depth += (exptype >> 4) & 0xfu;
	if ((exptype & 0x200u) != 0u) depth += 1u;
	return depth;
}

uvec2 addr_calc(uint u, uint v, uint tdepth)
{
	uint uvmask = S(ST_UVMASK);
	uint uvmax = S(ST_UVMAX);
	uint u_mask = (uvmask >> 16) & 0x3ffu;
	uint v_mask = uvmask & 0x3ffu;
	uint u_max = ((uvmax >> 16) & 0x3ffu) & u_mask;
	uint v_max = (uvmax & 0x3ffu) & v_mask;
	uint u0 = min((u >> 4) & u_mask, u_max);
	uint v0 = min((v >> 4) & v_mask, v_max);
	uint lod_shift = (S(ST_TEX_ADDR) & 0xfu) & 3u;
	uint offset = (((v0 * (u_max + 1u)) << lod_shift) + u0) >> lod_shift;
	uint adsum = (S(ST_LOD0) << 3) + offset * tdepth;
	return uvec2(adsum >> 5, adsum & 31u);
}

// r, g, b, a and the SSB of a texel
uvec4 get_texel(uvec2 addr, uint tdepth, out uint ssb)
{
	uint exptype = S(ST_EXPTYPE);
	uint pipcntl = S(ST_PIP_CNTL);
	uint texel = tram(addr.x) >> (addr.y & ~7u);
	texel >>= (addr.y ^ (8u - tdepth)) & 7u;

	uint c_depth = exptype & 0xfu;
	uint a_depth = (exptype >> 4) & 0xfu;
	uvec3 ctex = uvec3(0u);
	if ((exptype & 0x1000u) != 0u && (exptype & 0x400u) != 0u)
	{
		uint mask = (1u << c_depth) - 1u;
		ctex.b = texel & mask; texel >>= c_depth;
		ctex.g = texel & mask; texel >>= c_depth;
		ctex.r = texel & mask; texel >>= c_depth;
	}
	uvec3 cpip = uvec3(0u);
	uint apip = 0u, ssbpip = 0u;
	if ((exptype & 0x400u) != 0u)
	{
		uint pipval = pip((pipcntl & 0xffu) + (texel & ((1u << c_depth) - 1u)));
		cpip = uvec3((pipval >> 16) & 0xffu, (pipval >> 8) & 0xffu, pipval & 0xffu);
		apip = (pipval >> 24) & 0x7fu;
		ssbpip = pipval >> 31;
		texel >>= c_depth;
	}
	uint atex = 0u;
	if ((exptype & 0x800u) != 0u)
	{
		atex = texel & ((1u << a_depth) - 1u);
		if (a_depth == 4u)
			atex = ((atex << 3) | (atex >> 1)) & 0xffu;
		texel >>= a_depth;
	}
	uint ssbtex = ((exptype & 0x200u) != 0u) ? (texel & 1u) : 0u;

	switch ((pipcntl >> 14) & 7u)
	{
		case 0u: ssb = ((ssbtex != 0u) ? S(ST_SRCCONST + 1u) : S(ST_SRCCONST)) >> 31; break;
		case 1u: ssb = ssbtex; break;
		case 2u: ssb = ssbpip; break;
		default: ssb = 0u; break;
	}
	uvec3 c = uvec3(0u);
	switch ((pipcntl >> 8) & 7u)
	{
		case 0u: { uint k = (ssb != 0u) ? S(ST_SRCCONST + 1u) : S(ST_SRCCONST); c = uvec3((k >> 16) & 0xffu, (k >> 8) & 0xffu, k & 0xffu); break; }
		case 1u: c = ctex; break;
		case 2u: c = cpip; break;
	}
	uint a = 0u;
	switch ((pipcntl >> 11) & 7u)
	{
		case 0u: a = (((ssb != 0u) ? S(ST_SRCCONST + 1u) : S(ST_SRCCONST)) >> 24) & 0x7fu; break;
		case 1u: a = atex; break;
		case 2u: a = apip; break;
	}
	a = ((a << 1) | (a >> 6)) & 0xffu;
	return uvec4(c, a);
}

uvec4 get_texture_color(uint u, uint v, out uint ssb)
{
	uint tdepth = tram_bitdepth(S(ST_EXPTYPE));
	uint filt = (S(ST_TEX_ADDR) >> 4) & 3u;
	if (filt < 2u)
		return get_texel(addr_calc(u, v, tdepth), tdepth, ssb);

	uint s0, s1, s2, s3;
	uvec4 t0 = get_texel(addr_calc(u, v, tdepth), tdepth, s0);
	uvec4 t1 = get_texel(addr_calc(u + 0x10u, v, tdepth), tdepth, s1);
	uvec4 t2 = get_texel(addr_calc(u, v + 0x10u, tdepth), tdepth, s2);
	uvec4 t3 = get_texel(addr_calc(u + 0x10u, v + 0x10u, tdepth), tdepth, s3);
	uint uf = u & 0xfu, vf = v & 0xfu;
	uvec4 lo = t0 * (0x10u - uf) + t1 * uf;
	uvec4 hi = t2 * (0x10u - uf) + t3 * uf;
	uint sl = s0 * 0xffu * (0x10u - uf) + s1 * 0xffu * uf;
	uint su = s2 * 0xffu * (0x10u - uf) + s3 * 0xffu * uf;
	ssb = (((sl * (0x10u - vf) + su * vf) >> 10) != 0u) ? 1u : 0u;
	return (lo * (0x10u - vf) + hi * vf) >> 8;
}

//-------------------------------------------------
//  texture blender
//-------------------------------------------------

uint lerp8(uint a, uint b, uint t)
{
	if (t == 255u) return b;
	if (t == 0u) return a;
	return (((255u - t) * a) >> 8) + ((t * b) >> 8);
}

uint mul8(uint a, uint b)
{
	if (b == 255u) return a;
	if (a == 255u) return b;
	return (a * b) >> 8;
}

uvec3 select_lerp(uint sel, uvec4 ci, uvec4 ct, uint ssb)
{
	uint k = (ssb != 0u) ? S(ST_SRCCONST + 3u) : S(ST_SRCCONST + 2u);
	switch (sel)
	{
		case 0u: return uvec3(ci.a);
		case 1u: return ci.rgb;
		case 2u: return uvec3(ct.a);
		case 3u: return ct.rgb;
		case 4u: { uint a = (k >> 24) & 0x7fu; return uvec3(((a << 1) | (a >> 6)) & 0xffu); }
		case 5u: return uvec3((k >> 16) & 0xffu, (k >> 8) & 0xffu, k & 0xffu);
	}
	return uvec3(0u);
}

uint select_mul(uint sel, uint ai, uint at, uint ssb)
{
	uint k = (ssb != 0u) ? S(ST_SRCCONST + 3u) : S(ST_SRCCONST + 2u);
	switch (sel)
	{
		case 0u: return ai;
		case 1u: return at;
		case 2u: { uint a = (k >> 24) & 0x7fu; return ((a << 1) | (a >> 6)) & 0xffu; }
	}
	return 0u;
}

uvec4 texture_blend(uvec4 ci, uvec4 ct, uint ssb)
{
	uint tab = S(ST_TAB);
	uvec3 a = select_lerp(tab & 7u, ci, ct, ssb);
	uvec3 b = select_lerp((tab >> 3) & 7u, ci, ct, ssb);
	uvec3 t = select_lerp((tab >> 6) & 7u, ci, ct, ssb);
	uvec3 bl;
	uint abl = 0u;
	if (((tab >> 17) & 1u) == 0u)
		bl = uvec3(lerp8(a.r, b.r, t.r), lerp8(a.g, b.g, t.g), lerp8(a.b, b.b, t.b));
	else
	{
		uint aa = select_mul((tab >> 11) & 3u, ci.a, ct.a, ssb);
		uint ba = select_mul((tab >> 13) & 3u, ci.a, ct.a, ssb);
		bl = uvec3(mul8(a.r, b.r), mul8(a.g, b.g), mul8(a.b, b.b));
		abl = mul8(aa, ba);
	}
	uvec4 o;
	switch ((tab >> 9) & 3u)
	{
		case 0u: o.rgb = ci.rgb; break;
		case 1u: o.rgb = ct.rgb; break;
		case 2u: o.rgb = bl; break;
		default: o.rgb = uvec3(0u); break;
	}
	switch ((tab >> 15) & 3u)
	{
		case 0u: o.a = ci.a; break;
		case 1u: o.a = ct.a; break;
		case 2u: o.a = abl; break;
		default: o.a = 0u; break;
	}
	return o;
}

//-------------------------------------------------
//  destination blender
//-------------------------------------------------

uint channel(uint value, uint ch) { return (value >> (ch * 8u)) & 0xffu; }

void main()
{
	st = data[record + GR_STATE];
	uint flags = S(ST_FLAGS);
	uint usergen = S(ST_USERGEN);

	// clipping, at the frame buffer's pixel
	ivec2 p = ivec2(gl_FragCoord.xy) / pc.scale;
	uint fbclip = S(ST_FBCLIP);
	if ((uint(p.x) >= ((fbclip >> 16) & 0x7ffu)) || (uint(p.y) >= (fbclip & 0x7ffu)))
		discard;
	uint xw = S(ST_XWINCLIP), yw = S(ST_YWINCLIP);
	bool inside = (uint(p.x) >= ((xw >> 16) & 0x7ffu)) && (uint(p.x) < (xw & 0x7ffu)) && (uint(p.y) >= ((yw >> 16) & 0x7ffu)) && (uint(p.y) < (yw & 0x7ffu));
	if ((((usergen & 0x100u) != 0u) && inside) || (((usergen & 0x80u) != 0u) && !inside))
		discard;

	// a 2D image (upright, without perspective: text, panels, logos): the
	// hardware shows texel u(x) across the whole pixel from its corner x, and
	// games lay their images out for that.  One texel per frame buffer pixel
	// (text): sampled at the corner, as natively, a hundredth of a pixel in
	// so that rounding keeps the texel.  Scaled (logos): filtered smoothly,
	// half a frame buffer pixel back, which joins the quads they are made of
	vec4 c_iter = colour;
	vec3 uvw_iter = uvw;
	if ((flags & SF_TEXTURED) != 0u)
	{
		vec2 uv = ((flags & SF_PERSPOFF) != 0u) ? uvw.xy : uvw.xy / uvw.z;
		vec2 dx = dFdx(uv) * float(pc.scale.x);
		vec2 dy = dFdy(uv) * float(pc.scale.y);
		bool flat_w = ((flags & SF_PERSPOFF) != 0u) || (abs(dFdx(uvw.z)) + abs(dFdy(uvw.z)) < 1e-6 * abs(uvw.z));
		if (flat_w && (abs(dx.y) < 0.02) && (abs(dy.x) < 0.02) && (abs(dx.x) > 0.01) && (abs(dy.y) > 0.01))
		{
			vec2 f;
			if ((abs(abs(dx.x) - 1.0) < 0.02) && (abs(abs(dy.y) - 1.0) < 0.02))
				f = gl_FragCoord.xy - (floor(gl_FragCoord.xy / vec2(pc.scale)) + 0.01) * vec2(pc.scale);
			else
				f = 0.5 * vec2(pc.scale);
			c_iter -= f.x * dFdx(colour) + f.y * dFdy(colour);
			uvw_iter -= f.x * dFdx(uvw) + f.y * dFdy(uvw);
		}
	}

	// iterated colour, truncated as the 8.11 values are
	uvec4 ci = ((flags & SF_DSHADE) != 0u) ? uvec4(255u) : uvec4(clamp(c_iter, 0.0, 255.0));

	// texel at the perspective-correct texture coordinates (10.4)
	uvec4 ct = uvec4(0u);
	uint ssb = 0u;
	if ((flags & SF_TEXTURED) != 0u)
	{
		vec2 uv = ((flags & SF_PERSPOFF) != 0u) ? uvw_iter.xy : uvw_iter.xy / uvw_iter.z;
		// 10.4; the setup engine clamps u/w and v/w to positive values
		uvec2 uv16 = uvec2(max(uv * 16.0, vec2(0.0)));
		ct = get_texture_color(uv16.x, uv16.y, ssb);
	}
	uvec4 ti = texture_blend(ci, ct, ssb);

	// texture path
	uint srcalpha = S(ST_SRCALPHA);
	uint acntl = (ti.a == 0u) ? ((srcalpha >> 4) & 3u) : ((ti.a == 255u) ? (srcalpha & 3u) : ((srcalpha >> 2) & 3u));
	uint texa = (acntl == 1u) ? 255u : ((acntl == 2u) ? 0u : ti.a);
	uint txtmult = S(ST_TXTMULT);
	uint constin = S(ST_CONSTIN);
	uvec3 ctp;
	switch ((txtmult >> 6) & 3u)
	{
		case 0u: ctp = ti.rgb; break;
		case 1u: ctp = uvec3(channel(constin, 2u), channel(constin, 1u), channel(constin, 0u)); break;
		case 2u: ctp = uvec3(255u); break;          // ~frame buffer: not read here
		default: ctp = uvec3(ti.a); break;
	}
	if ((txtmult & 1u) != 0u)
		ctp >>= 3;

	// frame buffer path: read by the fixed-function blend when SF_HWBLEND,
	// otherwise not read (source input disabled: zero)
	uint srcmult = S(ST_SRCMULT);
	bool hwblend = (flags & SF_HWBLEND) != 0u;
	uvec3 csp = uvec3(0u);
	switch ((srcmult >> 6) & 3u)
	{
		case 1u: csp = uvec3(channel(constin, 2u), channel(constin, 1u), channel(constin, 0u)); break;
		case 2u: csp = uvec3(~ti.rgb & 0xffu); break;
	}
	if ((srcmult & 1u) != 0u)
		csp >>= 3;
	uint srca = 0u;

	uvec3 blend, factor = uvec3(0u);
	uint dsta;
	if ((flags & SF_BLEND) != 0u)
	{
		uint ssbsel = ssb;
		uint tsel = (((txtmult >> 2) & 3u) == 0u) ? ssbsel : 0u;
		uint ssel = (((srcmult >> 2) & 3u) == 0u) ? ssbsel : 0u;
		uint tk = (tsel != 0u) ? S(ST_TXTCOEF1) : S(ST_TXTCOEF0);
		uint sk = (ssel != 0u) ? S(ST_SRCCOEF1) : S(ST_SRCCOEF0);
		uint aluop = (S(ST_ALU) >> 5) & 7u;
		uint fdiv = S(ST_ALU) & 7u;
		for (uint ch = 0u; ch < 3u; ch++)
		{
			// r, g, b are channels 2, 1, 0 of the coefficient constants
			uint i = 2u - ch;
			uint tcoef, scoef;
			switch ((txtmult >> 4) & 3u)
			{
				case 0u: tcoef = texa; break;
				case 1u: tcoef = srca; break;
				case 2u: tcoef = channel(tk, i); break;
				default: tcoef = 255u; break;      // frame buffer colour: not read here
			}
			if ((txtmult & 2u) != 0u) tcoef = ~tcoef & 0xffu;
			switch ((srcmult >> 4) & 3u)
			{
				case 0u: scoef = texa; break;
				case 1u: scoef = srca; break;
				case 2u: scoef = channel(sk, i); break;
				default: scoef = ti[ch]; break;
			}
			if ((srcmult & 2u) != 0u) scoef = ~scoef & 0xffu;
			uint tm = mul8(tcoef, ctp[ch]);
			if (hwblend)
			{
				blend[ch] = tm;
				factor[ch] = scoef;
			}
			else
			{
				uint sm = mul8(scoef, csp[ch]);
				int result;
				if ((aluop & 4u) == 0u)
					result = int(tm + sm);
				else if ((aluop & 2u) != 0u)
					result = max(int(sm) - int(tm), 0);
				else
					result = max(int(tm) - int(sm), 0);
				result &= 0x1ff;
				switch (fdiv)
				{
					case 1u: result <<= 1; break;
					case 2u: result <<= 2; break;
					case 3u: result <<= 3; break;
					case 7u: result >>= 1; break;
					case 6u: result >>= 2; break;
					case 5u: result >>= 3; break;
				}
				blend[ch] = uint(min(result, 255));
			}
		}
		uint dstactl = S(ST_DSTALPHA);
		uint dstaconst = S(ST_DSTACONST);
		uint asel = ((((dstactl >> 2) & 3u) == 0u) ? ssb : 0u);
		uint aconst = (asel != 0u) ? (dstaconst & 0xffu) : ((dstaconst >> 16) & 0xffu);
		switch (dstactl & 3u)
		{
			case 0u: dsta = texa; break;
			case 1u: dsta = aconst; break;
			case 2u: dsta = srca; break;
			default: dsta = blend.r; break;
		}
	}
	else
	{
		blend = ti.rgb;
		dsta = texa;
	}

	// discards
	uint discardctl = S(ST_DISCARD);
	if ((((discardctl & 4u) != 0u) && (ssb == 0u)) ||
			(((discardctl & 1u) != 0u) && (dsta == 0u)) ||
			(((discardctl & 2u) != 0u) && !hwblend && all(equal(blend, uvec3(0u)))))
		discard;

	out_colour = vec4(vec3(blend), float(dsta)) * (1.0 / 255.0);
	out_factor = vec4(vec3(factor) * (1.0 / 255.0) * (((srcmult & 1u) != 0u) ? 0.125 : 1.0), 0.0);
}
