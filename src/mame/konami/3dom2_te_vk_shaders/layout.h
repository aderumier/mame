// license:BSD-3-Clause
// copyright-holders:SPiRiT
/***************************************************************************

    layout.h

    Data shared by 3dom2_te_vk.cpp, 3dom2_te.cpp and the shaders, as 32-bit
    word offsets into the data buffer.

    A triangle record holds its vertices as the Triangle Engine set it up
    (frame buffer pixels, truncated to integers; colours 0-255; 1/w, u/w and
    v/w as floats) and the offset of its state record.  A state record holds
    the texture mapper and destination blender registers the fragment shader
    needs, and the offsets of the snapshots of the texture RAM (4096 words)
    and PIP RAM (256 words) it reads.

***************************************************************************/

// triangle records
#define GR_STATE        0       // state record offset
#define GR_DSCALE       1       // float: depth scale (8^wrange)
#define GR_VERTS        2       // three vertices of GV_SIZE floats
#define GV_X            0
#define GV_Y            1
#define GV_R            2
#define GV_G            3
#define GV_B            4
#define GV_A            5
#define GV_W            6
#define GV_UW           7
#define GV_VW           8
#define GV_SIZE         9
#define GR_SIZE         29

// state records
#define ST_FLAGS        0       // SF_*
#define ST_TEX_ADDR     1       // tex_addr_cntl
#define ST_PIP_CNTL     2
#define ST_TAB          3
#define ST_LOD0         4       // tex_lod_base0-3
#define ST_UVMAX        8
#define ST_UVMASK       9
#define ST_EXPTYPE      10
#define ST_SRCCONST     11      // tex_srcconst0-3
#define ST_TRAM         15      // texture RAM snapshot offset
#define ST_PIP          16      // PIP RAM snapshot offset
#define ST_USERGEN      17
#define ST_DISCARD      18
#define ST_FBCLIP       19
#define ST_XWINCLIP     20
#define ST_YWINCLIP     21
#define ST_TXTMULT      22
#define ST_SRCMULT      23
#define ST_TXTCOEF0     24
#define ST_TXTCOEF1     25
#define ST_SRCCOEF0     26
#define ST_SRCCOEF1     27
#define ST_CONSTIN      28
#define ST_SRCALPHA     29
#define ST_DSTALPHA     30
#define ST_DSTACONST    31
#define ST_SSBDSB       32
#define ST_ALU          33
#define ST_SIZE         34

// state flags
#define SF_TEXTURED     0x01u   // the texture mapper looks up texels
#define SF_DSHADE       0x02u   // iterated colour disabled (white)
#define SF_PERSPOFF     0x04u   // no perspective division
#define SF_BLEND        0x08u   // the destination blender combines
#define SF_HWBLEND      0x10u   // ... with the frame buffer: the GPU blends

#define TRAM_WORDS      4096
#define PIP_WORDS       256

// descriptor bindings
#define VB_DATA         0       // records, states and snapshots
