// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    layout.h

    Data shared by taitotz_vk.cpp and its shaders, as 32-bit word offsets.

    A triangle holds its three vertices in high-resolution pixels, for the
    GPU to rasterise, and the eight parameters the scanline renderers
    interpolate: 1/Z, U/Z, V/Z, the normal and the second U/Z, V/Z for the
    transformed objects, U and V for the direct polygons.

***************************************************************************/

#define TR_TEXTURE      0       // texture number (0x1000 words each)
#define TR_FLAGS        1       // alpha (bits 0-7), texture mode (8-9), kind (12)
#define TR_FOG          2       // fog: video register 0x10000103
#define TR_CLIP_MIN     3       // the view window, native pixels: left (bits 0-15), top (16-31)
#define TR_CLIP_MAX     4       // right, bottom (inclusive)
#define TR_VERTS        5
#define TV_X            0
#define TV_Y            1
#define TV_P            2
#define TV_SIZE         10
#define TR_SIZE         (TR_VERTS + 3 * TV_SIZE)

#define TF_ALPHA        0xffu
#define TF_MODE_SHIFT   8u
#define TF_DIRECT       0x1000u
#define TF_UPPER        0x2000u     // mode 0: the color in the high half, the transparency in the low half
#define TF_ENV          0x4000u     // mode 3: the high half at the second coordinates, added
#define TF_LOW          0x8000u     // direct: the color in the low half

// the 2D layer over the 3D: 512 x 384 pixels, two per word
#define OVERLAY_WIDTH   512

#define TEXTURE_WORDS   0x800000

// descriptor bindings
#define VB_TEXTURE      0       // texture RAM, 32-bit words
#define VB_DATA         1       // records and values
#define VB_COLOR        2       // the 3D frame buffer
