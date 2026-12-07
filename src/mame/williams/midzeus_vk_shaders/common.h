// license:BSD-3-Clause
// copyright-holders:SPiRiT
// declarations shared by the shaders

layout(std430, set = 0, binding = VB_DATA) readonly buffer data_t { uint data[]; };

layout(push_constant) uniform push_t
{
	vec2 inv_size;      // of the frame buffer image
	uint base;          // first record
	uint states;        // state records
	uint values;        // span values
	int scale;
} pc;

// a frame buffer depth (16-bit) as a depth attachment value
float depth_value(int depth)
{
	return float(depth & 0xffff) * (1.0 / 16777216.0);
}

// an RGB555 frame buffer pixel as an attachment colour (pal5bit)
vec4 colour_value(uint colour)
{
	uvec3 c = uvec3((colour >> 10) & 0x1fu, (colour >> 5) & 0x1fu, colour & 0x1fu);
	c = (c << 3) | (c >> 2);
	return vec4(vec3(c) * (1.0 / 255.0), 1.0);
}

#ifdef VERTEX_SHADER
// box of target pixels, two triangles from the vertex index
vec4 box_position(float left, float top, float right, float bottom)
{
	uint corner = uint(gl_VertexIndex) % 6u;
	bool r = (corner == 1u) || (corner == 3u) || (corner == 4u);
	bool b = (corner == 2u) || (corner == 4u) || (corner == 5u);
	vec2 pos = vec2(r ? right : left, b ? bottom : top);
	return vec4(pos * pc.inv_size * 2.0 - 1.0, 0.0, 1.0);
}
#endif
