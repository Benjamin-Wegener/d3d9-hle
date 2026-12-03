/*
 * d3d9_caps.c - capability answers derived from what this HLE can render.
 * See the evidence table in d3d9_caps.h.
 */
#include <string.h>
#include "d3d9_hle.h"
#include "d3d9_format.h"
#include "d3d9_caps.h"

/* The one table both CheckDeviceFormat and CheckDepthStencilMatch use. Only
 * attachments d3d9_metal.m really creates are listed; see d3d9_caps.h. */
/* D15S1/D24X4S4 are legacy 16-bit depth/stencil formats. Metal has no native
 * equivalent, so they stay NOTAVAILABLE (honest, documented as wontfix). */
static const d3d9_depth_format_t s_depth_formats[] = {
    { D3DFMT_D16,           D3D9_DEPTH_D16,     0u, 1u },
    { D3DFMT_D16_LOCKABLE,  D3D9_DEPTH_D16,     0u, 1u },
    { D3DFMT_D24X8,         D3D9_DEPTH_D32F,    0u, 1u },
    { D3DFMT_D32,           D3D9_DEPTH_D32F,    0u, 1u },
    { D3DFMT_D32F_LOCKABLE, D3D9_DEPTH_D32F,    0u, 1u },
    { D3DFMT_D24S8,         D3D9_DEPTH_D32F_S8, 8u, 1u },
    { D3DFMT_D24FS8,        D3D9_DEPTH_D32F_S8, 8u, 1u },
};

const d3d9_depth_format_t *d3d9_depth_format_lookup(uint32_t d3dfmt)
{
    for (size_t i = 0; i < sizeof(s_depth_formats) / sizeof(s_depth_formats[0]); i++)
        if (s_depth_formats[i].d3dfmt == d3dfmt) return &s_depth_formats[i];
    return NULL;
}

int d3d9_depth_format_is_float32(uint32_t d3dfmt)
{
    const d3d9_depth_format_t *d = d3d9_depth_format_lookup(d3dfmt);
    return d != NULL && d->kind == D3D9_DEPTH_D32F;
}

/* create_render_target() only produces BGRA8; these are also the only formats
 * an adapter/display mode can report. */
static int colour_renderable(uint32_t fmt)
{
    return fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8;
}

uint32_t d3d9_caps_check_format(uint32_t adapter_format, uint32_t usage,
                                uint32_t res_type, uint32_t check_format)
{
    const d3d9_depth_format_t *depth = d3d9_depth_format_lookup(check_format);

    /* AdapterFormat must be a valid display format (X8R8G8B8 or A8R8G8B8). */
    if (!colour_renderable(adapter_format))
        return D3DERR_NOTAVAILABLE;

    if (usage & D3DUSAGE_DEPTHSTENCIL) {
        /* Depth-stencil cannot be combined with RENDERTARGET or QUERY_*. */
        if ((usage & ~(uint32_t)D3DUSAGE_DEPTHSTENCIL) != 0u || !depth)
            return D3DERR_NOTAVAILABLE;
        if (res_type == D3DRTYPE_SURFACE) return D3D_OK;
        if (res_type == D3DRTYPE_TEXTURE)
            return depth->texture_ok ? D3D_OK : D3DERR_NOTAVAILABLE;
        return D3DERR_NOTAVAILABLE;
    }

    /* QUERY_* are capability questions. A positive answer must name a real
     * pass: only the sRGB write pass exists in d3d9_metal.m. */
    if (usage == D3DUSAGE_QUERY_SRGBWRITE)
        return colour_renderable(check_format) &&
               (res_type == D3DRTYPE_SURFACE || res_type == D3DRTYPE_TEXTURE)
               ? D3D_OK : D3DERR_NOTAVAILABLE;
    if (usage != 0u && usage != D3DUSAGE_RENDERTARGET)
        return D3DERR_NOTAVAILABLE;

    /* A depth format without D3DUSAGE_DEPTHSTENCIL is not a colour surface. */
    if (depth) return D3DERR_NOTAVAILABLE;
    if (check_format == D3DFMT_UNKNOWN || !d3d9_format_is_supported(check_format))
        return D3DERR_NOTAVAILABLE;
    /* Metal has 2D textures (also cube) and surfaces, but no volume path. */
    if (res_type != D3DRTYPE_SURFACE && res_type != D3DRTYPE_TEXTURE &&
        res_type != D3DRTYPE_CUBETEXTURE)
        return D3DERR_NOTAVAILABLE;
    if (usage == D3DUSAGE_RENDERTARGET && !colour_renderable(check_format))
        return D3DERR_NOTAVAILABLE;
    return D3D_OK;
}

uint32_t d3d9_caps_check_multisample(uint32_t format, uint32_t windowed,
                                     uint32_t sample_type, uint32_t *quality)
{
    (void)windowed;
    /* The backend renders into a real multisample texture and resolves it with
     * a blit pass. Its MSAA depth attachment is Depth32Float, so only colour
     * render targets and the float-depth formats can be honestly reported. */
    if (quality) *quality = 0;
    if (!colour_renderable(format) && !d3d9_depth_format_is_float32(format))
        return D3DERR_NOTAVAILABLE;
    if (sample_type == 0u || sample_type == 2u || sample_type == 4u) return D3D_OK;
    return D3DERR_NOTAVAILABLE;
}

uint32_t d3d9_caps_check_depth_stencil(uint32_t adapter, uint32_t device_type,
                                       uint32_t adapter_format, uint32_t rt_format,
                                       uint32_t ds_format)
{
    if (adapter != 0u || device_type != D3DDEVTYPE_HAL)
        return D3DERR_INVALIDCALL;
    if (!colour_renderable(adapter_format) ||
        d3d9_caps_check_format(adapter_format, D3DUSAGE_RENDERTARGET,
                               D3DRTYPE_SURFACE, rt_format) != D3D_OK)
        return D3DERR_NOTAVAILABLE;
    /* Exactly the same answer as CheckDeviceFormat(...DEPTHSTENCIL...) on a
     * surface: one table, so the two queries cannot drift apart. */
    return d3d9_caps_check_format(adapter_format, D3DUSAGE_DEPTHSTENCIL,
                                  D3DRTYPE_SURFACE, ds_format);
}

uint32_t d3d9_caps_mode_count(uint32_t format)
{
    if (!colour_renderable(format)) return 0u;
    return D3D9_CAPS_ADAPTER_MODES;
}

uint32_t d3d9_caps_enum_mode(uint32_t format, uint32_t index, d3d9_caps_mode *out)
{
    /* Standard desktop modes. */
    static const uint16_t modes[D3D9_CAPS_ADAPTER_MODES][2] = {
        { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1280, 720 }
    };
    if (!out || index >= D3D9_CAPS_ADAPTER_MODES) return D3DERR_INVALIDCALL;
    if (format == D3DFMT_UNKNOWN) return D3DERR_INVALIDCALL;
    if (!colour_renderable(format)) return D3DERR_NOTAVAILABLE;
    out->Width = modes[index][0];
    out->Height = modes[index][1];
    out->RefreshRate = 60u;
    out->Format = format;
    return D3D_OK;
}

void d3d9_caps_display_mode(d3d9_caps_mode *out)
{
    if (!out) return;
    out->Width = D3D9_DEFAULT_WIDTH;
    out->Height = D3D9_DEFAULT_HEIGHT;
    out->RefreshRate = 60u;
    out->Format = D3DFMT_X8R8G8B8;
}

void d3d9_caps_fill(D3DCAPS9 *c)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->DeviceType = D3DDEVTYPE_HAL;
    c->AdapterOrdinal = 0;

    /* Shader models 1.1..3.0 are really translated by d3d9_shader.c. */
    c->VertexShaderVersion = D3DVS_VERSION(3, 0);
    c->PixelShaderVersion = D3DPS_VERSION(3, 0);
    c->MaxVertexShaderConst = 256;

    /* 6 user clip planes are honoured by the FFP and translated shaders
     * (d3d9_metal.m buffer(4), g_clip_planes[6][4]). */
    c->MaxUserClipPlanes = 6;
    /* Gamma ramps are applied to swap chain 0 at Present by a Metal pass;
     * D3DCAPS2_CANCALIBRATEGAMMA stays clear (no driver calibration). */
    c->Caps2 = D3D9_CAPS2_FULLSCREENGAMMA;

    /* d3dx9_texture.c uses 8192 as its dimension limit; larger levels are
     * rejected by d3dx9_texture_create(). */
    c->MaxTextureWidth = 8192;
    c->MaxTextureHeight = 8192;
    c->MaxTextureRepeat = 8192;
    c->MaxTextureAspectRatio = 8192;

    /* A vertex shader can transform vertices, so this bit is kept; the FFP
     * generator (d3d9_ffp.c) covers the public fixed-function operations. */
    c->DevCaps = 0x00020000u;        /* D3DDEVCAPS_HWTRANSFORMANDLIGHT */

    /* Only the modes cull_mode() and current_depth_state() implement. */
    c->PrimitiveMiscCaps = 0x00000070u; /* CULLNONE|CULLCW|CULLCCW */
    c->RasterCaps = D3D9_CAPS_RASTER_ZTEST | D3D9_CAPS_RASTER_SCISSORTEST |
                    D3D9_CAPS_RASTER_ANISOTROPY;
    c->ZCmpCaps = D3D9_CAPS_ZCMP_1_TO_8;
    c->SrcBlendCaps = D3D9_CAPS_BLEND_ZERO_TO_INVDESTCOLOR;
    c->DestBlendCaps = D3D9_CAPS_BLEND_ZERO_TO_INVDESTCOLOR;

    /* Metal sampler supports point, linear, mipmap filtering, all 5 address
     * modes, and up to 16x anisotropy. */
    c->TextureFilterCaps = D3D9_CAPS_TEXFILTER_MINFPOINT |
                           D3D9_CAPS_TEXFILTER_MAGFPOINT |
                           D3D9_CAPS_TEXFILTER_MINFLINEAR |
                           D3D9_CAPS_TEXFILTER_MAGFLINEAR |
                           D3D9_CAPS_TEXFILTER_MIPFPOINT |
                           D3D9_CAPS_TEXFILTER_MIPFLINEAR;
    c->CubeTextureFilterCaps = c->TextureFilterCaps;
    c->TextureAddressCaps = D3D9_CAPS_ADDRESS_WRAP |
                            D3D9_CAPS_ADDRESS_MIRROR |
                            D3D9_CAPS_ADDRESS_CLAMP |
                            D3D9_CAPS_ADDRESS_BORDER |
                            D3D9_CAPS_ADDRESS_MIRRORONCE;
    c->MaxAnisotropy = 16;

    /* 2D/cube textures with alpha and perspective-correct interpolation exist;
     * arbitrary dimensions are allowed, so POW2/SQUAREONLY are not advertised. */
    c->TextureCaps = D3D9_CAPS_TEX_PERSPECTIVE | D3D9_CAPS_TEX_ALPHA |
                     D3D9_CAPS_TEX_CUBEMAP;
    c->MaxVolumeExtent = 0;
    /* D24S8/D24FS8 create a real 8-bit stencil attachment and d3d9_metal.m
     * applies every one of these ops through MTLDepthStencilState. */
    c->StencilCaps = D3D9_CAPS_STENCIL_ALL;
    c->MaxTextureBlendStages = 8;
    c->MaxSimultaneousTextures = 16;    /* 16 sampler slots in prepare_encoder() */
    c->MaxStreams = 16;
    c->MaxStreamStride = 1024;
    c->MaxPrimitiveCount = 0x00555555u;
    c->MaxVertexIndex = 0x00FFFFFFu;

    /* Public D3DPRESENT_INTERVAL_* values: DEFAULT/ONE/TWO/THREE/FOUR and
     * IMMEDIATE (0x80000000) are all honoured by d3d9_vsync.c; TWO..FOUR
     * only in fullscreen. */
    c->PresentationIntervals = 0x8000000Fu;   /* ONE|TWO|THREE|FOUR|IMMEDIATE */

    /* Only render-target index 0 is bound (dev9_SetRenderTarget). */
    c->NumSimultaneousRTs = 1;
}
