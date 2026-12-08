// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    layout.h

    Data shared by cobra_vk.cpp and its shaders, as 32-bit word offsets.

***************************************************************************/

// polygon record, what render_texture_scan reads from its object data
#define CR_FLAGS        0       // CF_*, texture format << CF_FORMAT_SHIFT
#define CR_TEXADDR      1       // in 32-bit words of texture RAM
#define CR_TEXWIDTH     2       // texture width, height in texels
#define CR_TEXHEIGHT    3
#define CR_SIZE         4

#define CF_TEXTURE      1u      // render_texture_scan, else render_color_scan
#define CF_ALPHATEST    2u
#define CF_FORMAT_SHIFT 4u      // (tex_format >> 2) & 7: 6 = RGBA4444, else RGBA5551
#define CF_SRC_SHIFT    8u      // blend factors: 0 zero, 1 one, 4 alpha, 5 1 - alpha
#define CF_DST_SHIFT    12u

// vertex: x, y in target pixels, z, 1/z, u/z, v/z, r, g, b, a, record word
#define CV_SIZE         12

// span record: pixels written into a row (native coordinates), one ARGB
// value per pixel or the same value for all
#define SR_X            0
#define SR_Y            1
#define SR_COUNT        2
#define SR_VALUES       3       // first value, from the values base
#define SR_FLAGS        4       // SF_*
#define SR_SIZE         5

#define SF_CONSTANT     1u

#define TEXTURE_WORDS   0x100000    // texture RAM, 32-bit words

// descriptor bindings
#define CB_TEXTURE      0       // texture RAM
#define CB_DATA         1       // records, vertices, spans, values, layers
