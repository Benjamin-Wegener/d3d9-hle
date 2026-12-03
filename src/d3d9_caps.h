/*
 * d3d9_caps.h - what this HLE's D3D9 implementation actually supports.
 *
 * The answers here are derived from the code that implements them, not from
 * what any one application expects. Supported formats come from d3d9_format.c; rendering
 * features from d3d9_metal.m; shader models from d3d9_shader.c.
 */
#ifndef WIN32HLE_D3D9_CAPS_H
#define WIN32HLE_D3D9_CAPS_H

#include <stdint.h>
#include "d3d9_hle.h"

#define D3D9_CAPS_ADAPTER_MODES 4

/* Public D3D9 cap bits used below, named so the reported value and its
 * meaning cannot drift apart (the previous numeric comment did). */
#define D3D9_CAPS_RASTER_ZTEST              0x00000010u /* D3DPRASTERCAPS_ZTEST */
#define D3D9_CAPS_RASTER_SCISSORTEST        0x01000000u /* D3DPRASTERCAPS_SCISSORTEST */
#define D3D9_CAPS_TEX_PERSPECTIVE           0x00000001u /* D3DPTEXTURECAPS_PERSPECTIVE */
#define D3D9_CAPS_TEX_ALPHA                 0x00000004u /* D3DPTEXTURECAPS_ALPHA */
#define D3D9_CAPS_TEX_CUBEMAP               0x00000800u /* D3DPTEXTURECAPS_CUBEMAP */
#define D3D9_CAPS_TEXFILTER_MINFPOINT       0x00000100u /* D3DPTFILTERCAPS_MINFPOINT */
#define D3D9_CAPS_TEXFILTER_MINFLINEAR      0x00000200u /* D3DPTFILTERCAPS_MINFLINEAR */
#define D3D9_CAPS_TEXFILTER_MIPFPOINT       0x00010000u /* D3DPTFILTERCAPS_MIPFPOINT */
#define D3D9_CAPS_TEXFILTER_MIPFLINEAR      0x00020000u /* D3DPTFILTERCAPS_MIPFLINEAR */
#define D3D9_CAPS_TEXFILTER_MAGFPOINT       0x01000000u /* D3DPTFILTERCAPS_MAGFPOINT */
#define D3D9_CAPS_TEXFILTER_MAGFLINEAR      0x02000000u /* D3DPTFILTERCAPS_MAGFLINEAR */
#define D3D9_CAPS_RASTER_ANISOTROPY         0x00020000u /* D3DPRASTERCAPS_ANISOTROPY */
#define D3D9_CAPS_ADDRESS_WRAP              0x00000001u /* D3DPTADDRESSCAPS_WRAP */
#define D3D9_CAPS_ADDRESS_MIRROR            0x00000002u /* D3DPTADDRESSCAPS_MIRROR */
#define D3D9_CAPS_ADDRESS_CLAMP             0x00000004u /* D3DPTADDRESSCAPS_CLAMP */
#define D3D9_CAPS_ADDRESS_BORDER            0x00000008u /* D3DPTADDRESSCAPS_BORDER */
#define D3D9_CAPS_ADDRESS_MIRRORONCE        0x00000020u /* D3DPTADDRESSCAPS_MIRRORONCE */
#define D3D9_CAPS_ZCMP_1_TO_8               0x000000FEu /* D3DCMP_NEVER..ALWAYS */
#define D3D9_CAPS_BLEND_ZERO_TO_INVDESTCOLOR 0x000007FEu /* D3DBLEND_1..10 */
/* Public d3d9caps.h: full-screen gamma ramps are applied by d3d9_metal.m's
 * Present pass. CANCALIBRATEGAMMA is deliberately NOT advertised: D3DSGR_
 * CALIBRATE transfers the ramp unchanged without hardware calibration. */
#define D3D9_CAPS2_FULLSCREENGAMMA           0x00020000u /* D3DCAPS2_FULLSCREENGAMMA */

/* D3DUSAGE_QUERY_* bits from the public d3d9.h. They are queried at device
 * start and must not be confused with creation usages: answering D3D_OK for
 * an unimplemented capability is a false OK. */
#define D3DUSAGE_QUERY_SRGBREAD              0x00010000u
#define D3DUSAGE_QUERY_FILTER                0x00020000u
#define D3DUSAGE_QUERY_SRGBWRITE             0x00040000u
#define D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING 0x00080000u
#define D3DUSAGE_QUERY_VERTEXTEXTURE         0x00100000u
#define D3DUSAGE_QUERY_WRAPALL               0x00800000u

/* D3DSTENCILCAPS_* from the public d3d9types.h. Only operations the Metal
 * backend really applies are advertised. */
#define D3D9_CAPS_STENCIL_KEEP               0x00000001u
#define D3D9_CAPS_STENCIL_ZERO               0x00000002u
#define D3D9_CAPS_STENCIL_REPLACE            0x00000004u
#define D3D9_CAPS_STENCIL_INCRSAT            0x00000008u
#define D3D9_CAPS_STENCIL_DECRSAT            0x00000010u
#define D3D9_CAPS_STENCIL_INVERT             0x00000020u
#define D3D9_CAPS_STENCIL_INCR               0x00000040u
#define D3D9_CAPS_STENCIL_DECR               0x00000080u
#define D3D9_CAPS_STENCIL_TWOSIDED           0x00000100u
#define D3D9_CAPS_STENCIL_ALL (D3D9_CAPS_STENCIL_KEEP | D3D9_CAPS_STENCIL_ZERO | \
    D3D9_CAPS_STENCIL_REPLACE | D3D9_CAPS_STENCIL_INCRSAT | D3D9_CAPS_STENCIL_DECRSAT | \
    D3D9_CAPS_STENCIL_INVERT | D3D9_CAPS_STENCIL_INCR | D3D9_CAPS_STENCIL_DECR | \
    D3D9_CAPS_STENCIL_TWOSIDED)

/* Which real Metal depth attachment a D3DFMT maps to. The kinds are backend
 * independent tags; d3d9_metal.m translates them to MTLPixelFormat.
 *
 * Public sources: Microsoft D3D9 "Depth-Stencil Formats" and the MTLPixelFormat
 * reference (Apple). A runtime probe on the build machine (Apple M1 Max) showed
 * Depth16Unorm, Depth32Float and Depth32Float_Stencil8 are creatable and usable
 * as render-pass attachments; Depth24Unorm_Stencil8 (255) is rejected by the
 * Metal device there, so D24S8/D24FS8 are mapped to the float+stencil format
 * instead of claiming an attachment that cannot be created. D15S1 and D24X4S4
 * have no honest mapping (Metal stencil is 8 bit) and stay NOTAVAILABLE. */
typedef enum {
    D3D9_DEPTH_NONE = 0,
    D3D9_DEPTH_D16,        /* MTLPixelFormatDepth16Unorm          */
    D3D9_DEPTH_D32F,       /* MTLPixelFormatDepth32Float          */
    D3D9_DEPTH_D32F_S8     /* MTLPixelFormatDepth32Float_Stencil8 */
} d3d9_depth_kind_t;

typedef struct {
    uint32_t          d3dfmt;
    d3d9_depth_kind_t kind;
    uint8_t           stencil_bits;  /* 0 or 8 */
    uint8_t           texture_ok;    /* depth-stencil texture really created */
} d3d9_depth_format_t;

const d3d9_depth_format_t *d3d9_depth_format_lookup(uint32_t d3dfmt);
/* 1 when the format is the Depth32Float attachment (also used for MSAA). */
int d3d9_depth_format_is_float32(uint32_t d3dfmt);

/* An adapter mode list independent of any single title: standard desktop
 * resolutions plus refresh rate 60 Hz. */
typedef struct {
    uint32_t Width, Height, RefreshRate, Format;
} d3d9_caps_mode;

/* Evidence table (all rows verified against the current source):
 *
 * | Answer                          | Code evidence                                   |
 * |---------------------------------|-------------------------------------------------|
 * | A8/L8/A8L8/R5G6B5/X1R5G5B5/     | d3d9_format.c d3d9_format_bytes_per_pixel()      |
 * | A1R5G5B5/A4R4G4B4/X4R4G4B4/     |                                                 |
 * | A8R8G8B8/X8R8G8B8                |                                                 |
 * | DXT1/DXT3/DXT5                  | d3d9_format.c d3d9_format_block_bytes()          |
 * | everything else: not available  | d3d9_format_is_supported() returns 0             |
 * | MSAA_NONE only                  | d3d9_metal.m: render pass has no sample count    |
 * | one render target (index 0)     | dev9_SetRenderTarget handles only index 0        |
 * | D16/D24X8/D32/D32F_LOCKABLE depth | d3d9_caps.c d3d9_depth_format_lookup(): Depth16Unorm / Depth32Float |
 * | D24S8 + D24FS8 depth+stencil    | d3d9_caps.c lookup(): Depth32Float_Stencil8, 8-bit stencil attachment |
 * | D15S1/D24X4S4 NOTAVAILABLE      | no matching Metal stencil width (8 bit only)      |
 * | StencilCaps = KEEP..DECR|TWOSIDED | d3d9_metal.m set_stencil_state() + MTLDepthStencilState |
 * | CheckDepthStencilMatch == CheckDeviceFormat(DEPTHSTENCIL) | d3d9_caps.c single table |
 * | 2D texture + 2D render target   | d3d9_metal.m create_texture / create_render_target|
 * | arbitrary W/H, not square/POW2 only | d3d9_metal.m create_texture(width, height), NPOT allowed with clamp |
 * | cube texture layout supported   | d3d9_metal.m create_texture(is_cube != 0)        |
 * | 2D/cube mipmaps                 | d3d9_metal.m create_texture(levels), MIPFILTER in sampler |
 * | no volume texture / volume RT   | no backend entry point                           |
 * | VS/PS SM 1.1..3.0               | d3d9_shader.c d3d9_translate_shader_to_msl()     |
 * | MIN/MAG/MIP filtering           | d3d9_metal.m g_sampler: D3DSAMP 5/6/7 -> MTLSampler filters |
 * | clamp addressing only           | d3d9_metal.m g_sampler: s/t ClampToEdge          |
 * | ZTEST + SCISSORTEST only        | d3d9_metal.m current_depth_state()/apply_scissor()|
 * | compare funcs 1..8              | d3d9_metal.m depth_compare()                     |
 * | blend factors 1..10             | d3d9_metal.m blend_factor()                      |
 * | cull none/CW/CCW                | d3d9_metal.m cull_mode()                         |
 * | max texture 8192                | d3dx9_texture.h D3D9_TEX_MAX_DIM                 |
 */

uint32_t d3d9_caps_check_format(uint32_t adapter_format, uint32_t usage,
                                uint32_t res_type, uint32_t check_format);
uint32_t d3d9_caps_check_multisample(uint32_t format, uint32_t windowed,
                                     uint32_t sample_type, uint32_t *quality);
uint32_t d3d9_caps_check_depth_stencil(uint32_t adapter, uint32_t device_type,
                                       uint32_t adapter_format, uint32_t rt_format,
                                       uint32_t ds_format);
uint32_t d3d9_caps_mode_count(uint32_t format);
uint32_t d3d9_caps_enum_mode(uint32_t format, uint32_t index, d3d9_caps_mode *out);
void d3d9_caps_display_mode(d3d9_caps_mode *out);
void d3d9_caps_fill(D3DCAPS9 *caps);

#endif /* WIN32HLE_D3D9_CAPS_H */
