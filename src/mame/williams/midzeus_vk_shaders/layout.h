// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    layout.h

    Data shared by midzeus_vk.cpp and its shaders, as 32-bit word offsets.

    A polygon record holds poly_manager::render_polygon's setup in
    high-resolution pixels relative to the render window: the edges of
    the left chain then of the right chain (the horizontal ones left
    out), each with its slope and the parameter steps down it.  The GPU
    fills the box of the polygon; the fragment shader finds the extent of
    its row and the parameters at its pixel from them, as render_polygon
    and render_poly do, then runs render_poly with the state record.

***************************************************************************/

// polygon record
#define PR_STATE        0       // state record index
#define PR_TOP          1       // window rows top .. bottom - 1
#define PR_BOTTOM       2
#define PR_CLIPLEFT     3       // clip columns left .. right - 1
#define PR_CLIPRIGHT    4
#define PR_WINX         5       // target pixel of the window origin
#define PR_WINY         6
#define PR_BOXLEFT      7       // window columns the extents may cover
#define PR_BOXRIGHT     8
#define PR_MAXY         9       // float: Y of the bottom vertex
#define PR_LEFT         10      // edges of the left chain
#define PR_RIGHT        11      // edges of the right chain (after the left ones)
#define PR_EDGES        12
#define PR_MAX_EDGES    6
#define PR_SIZE         (PR_EDGES + PR_MAX_EDGES * ES_SIZE)

// an edge, floats
#define ES_X1           0       // first vertex
#define ES_Y1           1
#define ES_Y2           2       // Y of the second vertex
#define ES_DXDY         3
#define ES_P            4       // z, u, v at the first vertex
#define ES_DPDY         7       // their steps down the edge
#define ES_SIZE         10

// state record: mz_poly_extra_data
#define PS_FLAGS        0       // PM_* | texel format << 2 | PF_*
#define PS_TEXBASE      1       // byte offset in wave RAM
#define PS_TEXWIDTH     2
#define PS_VOFFSET      3
#define PS_PALETTE      4       // byte offset in wave RAM
#define PS_SOLID        5       // RGB555
#define PS_TRANS        6
#define PS_ZOFFSET      7
#define PS_ALPHA        8
#define PS_BLEND        9
#define PS_SIZE         10

#define PF_MODE         3u
#define PF_FORMAT_SHIFT 2u
#define PF_FORMAT       (3u << PF_FORMAT_SHIFT)
#define PF_DEPTH_TEST   16u

#define PM_TEXTURE      0u      // palette texels (or the solid colour, from ctrl_word)
#define PM_SOLID        1u      // the solid colour
#define PM_FILL         2u      // render_poly_solid_fixedz: the solid colour and zoffset

#define TF_4BIT         0u      // 4x2 blocks
#define TF_8BIT         1u
#define TF_4BIT_ALT     2u      // 2x2 blocks
#define TF_8BIT_ALT     3u

// blend modes (zeusbase[0x5c])
#define BLEND_OPAQUE1   0x00000000u
#define BLEND_OPAQUE2   0x4b23cb00u
#define BLEND_OPAQUE3   0x4b23dd00u
#define BLEND_OPAQUE4   0x00004800u
#define BLEND_OPAQUE5   0xdd23dd00u
#define BLEND_ADD1      0x40b68800u
#define BLEND_ADD2      0xc9b78800u
#define BLEND_MUL1      0x4093c800u

// span record: frame buffer writes into a row, a colour and a depth per pixel
#define SR_X            0       // native column, row
#define SR_Y            1
#define SR_COUNT        2
#define SR_VALUES       3       // first value pair, from the values base
#define SR_FLAGS        4       // SF_*
#define SR_SIZE         5

#define SF_CONSTANT     1u      // one value pair for every pixel

#define WAVERAM_BYTES   0x800000

// descriptor bindings
#define VB_WAVERAM      0       // wave RAM 0: textures and palettes
#define VB_DATA         1       // records and values
