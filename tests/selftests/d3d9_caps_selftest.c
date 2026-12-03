/*
 * d3d9_caps_selftest.c - capability answers must match what the HLE can
 * actually render (d3d9_format.c + d3d9_metal.m), never a title's needs.
 */
#define RECOMP_GENERATED_CODE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_format.h"
#include "d3d9_caps.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *what, int cond) { if (!cond) { printf("FAIL %s\n", what); fails++; } }
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)

int main(void)
{
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    ok("Direct3DCreate9", d3d9 != 0);

    /* ---- GetDeviceCaps ---- */
    D3DCAPS9 *caps = (D3DCAPS9 *)hle_alloc(sizeof(*caps));
    memset(caps, 0, sizeof(*caps));
    ok("GetDeviceCaps", call("IDirect3D9::GetDeviceCaps", 4,
                             (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, A(caps) }) == D3D_OK);
    ok("VS 3.0 really translated", caps->VertexShaderVersion == D3DVS_VERSION(3, 0));
    ok("PS 3.0 really translated", caps->PixelShaderVersion == D3DPS_VERSION(3, 0));
    ok("6 user clip planes really supported", caps->MaxUserClipPlanes == 6);
    ok("fullscreen gamma ramp advertised", caps->Caps2 == D3D9_CAPS2_FULLSCREENGAMMA);
    ok("all D3DPRESENT_INTERVAL_* advertised", caps->PresentationIntervals == 0x8000000Fu);
    ok("no driver gamma calibration advertised", (caps->Caps2 & 0x00100000u) == 0);
    ok("max texture == d3d9_format/d3dx9_texture limit", caps->MaxTextureWidth == 8192);
    ok("no volume extent advertised", caps->MaxVolumeExtent == 0);
    /* Public d3d9types.h: KEEP..DECR + TWOSIDED = bits 0..8 = 0x1FF. */
    ok("all applied stencil ops advertised (0x1FF)", caps->StencilCaps == 0x1FFu);
    ok("raster caps are ZTEST|SCISSORTEST|ANISOTROPY",
       caps->RasterCaps == (D3D9_CAPS_RASTER_ZTEST | D3D9_CAPS_RASTER_SCISSORTEST |
                            D3D9_CAPS_RASTER_ANISOTROPY));
    ok("compare caps are exactly D3DCMP_1..8", caps->ZCmpCaps == D3D9_CAPS_ZCMP_1_TO_8);
    ok("blend caps match blend_factor()'s 1..10",
       caps->SrcBlendCaps == D3D9_CAPS_BLEND_ZERO_TO_INVDESTCOLOR &&
       caps->DestBlendCaps == D3D9_CAPS_BLEND_ZERO_TO_INVDESTCOLOR);
    ok("min+mag+mip point+linear filtering advertised",
       (caps->TextureFilterCaps & (D3D9_CAPS_TEXFILTER_MINFPOINT |
                                   D3D9_CAPS_TEXFILTER_MAGFPOINT |
                                   D3D9_CAPS_TEXFILTER_MINFLINEAR |
                                   D3D9_CAPS_TEXFILTER_MAGFLINEAR |
                                   D3D9_CAPS_TEXFILTER_MIPFPOINT |
                                   D3D9_CAPS_TEXFILTER_MIPFLINEAR)) ==
       (D3D9_CAPS_TEXFILTER_MINFPOINT |
        D3D9_CAPS_TEXFILTER_MAGFPOINT |
        D3D9_CAPS_TEXFILTER_MINFLINEAR |
        D3D9_CAPS_TEXFILTER_MAGFLINEAR |
        D3D9_CAPS_TEXFILTER_MIPFPOINT |
        D3D9_CAPS_TEXFILTER_MIPFLINEAR));
    ok("cube sampler uses the same filter",
       caps->CubeTextureFilterCaps == caps->TextureFilterCaps);
    ok("all 5 addressing modes advertised",
       (caps->TextureAddressCaps & (D3D9_CAPS_ADDRESS_WRAP |
                                    D3D9_CAPS_ADDRESS_MIRROR |
                                    D3D9_CAPS_ADDRESS_CLAMP |
                                    D3D9_CAPS_ADDRESS_BORDER |
                                    D3D9_CAPS_ADDRESS_MIRRORONCE)) ==
       (D3D9_CAPS_ADDRESS_WRAP |
        D3D9_CAPS_ADDRESS_MIRROR |
        D3D9_CAPS_ADDRESS_CLAMP |
        D3D9_CAPS_ADDRESS_BORDER |
        D3D9_CAPS_ADDRESS_MIRRORONCE));
    ok("anisotropy advertised (>=16)", caps->MaxAnisotropy >= 16);
    ok("texture caps are PERSPECTIVE|ALPHA|CUBEMAP only",
       caps->TextureCaps == (D3D9_CAPS_TEX_PERSPECTIVE | D3D9_CAPS_TEX_ALPHA |
                             D3D9_CAPS_TEX_CUBEMAP));
    ok("no POW2/SQUAREONLY restriction advertised",
       (caps->TextureCaps & 0x00000022u) == 0);
    ok("sampler slots match backend", caps->MaxSimultaneousTextures == 16);

    /* ---- CheckDeviceFormat: formats really supported by d3d9_format ---- */
    uint32_t *q = (uint32_t *)hle_alloc(4);
    (void)q;
    uint32_t a_fmt[7] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                          D3DUSAGE_RENDERTARGET, D3DRTYPE_SURFACE, D3DFMT_A8R8G8B8 };
    ok("A8R8G8B8 render target OK", call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3D_OK);
    a_fmt[6] = D3DFMT_DXT1;
    ok("DXT1 not available as render target", call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[4] = 0; /* USAGE 0 -> texture usage path */
    a_fmt[6] = D3DFMT_DXT1;
    ok("DXT1 OK as texture", call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3D_OK);
    a_fmt[5] = D3DRTYPE_CUBETEXTURE;
    a_fmt[6] = D3DFMT_A8R8G8B8;
    ok("A8R8G8B8 OK als Cube-Texture",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3D_OK);
    a_fmt[5] = D3DRTYPE_SURFACE;
    a_fmt[4] = D3DUSAGE_RENDERTARGET;
    a_fmt[6] = D3DFMT_R16F;
    ok("R16F is an honest error", call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[6] = D3DFMT_DXT2;
    ok("DXT2 is an honest error", call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[6] = D3DFMT_UNKNOWN;
    ok("UNKNOWN is an honest error", call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[5] = D3DRTYPE_VOLUME; a_fmt[6] = D3DFMT_A8R8G8B8;
    ok("volume resource is an honest error",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    /* ---- Depth/stencil formats: one table, independent expected values ----
     * Expected set derived from the public D3D9 depth-format list and the
     * Metal attachment probe: D16, D24X8, D32, D32F_LOCKABLE (no stencil) and
     * D24S8, D24FS8 (8-bit stencil) are really creatable. D15S1/D24X4S4 are not.
     */
    static const uint32_t depth_ok[] = {
        D3DFMT_D16, D3DFMT_D16_LOCKABLE, D3DFMT_D24X8, D3DFMT_D32,
        D3DFMT_D32F_LOCKABLE, D3DFMT_D24S8, D3DFMT_D24FS8
    };
    static const uint32_t depth_bad[] = {
        D3DFMT_D15S1, D3DFMT_D24X4S4,
        D3DFMT_D32_LOCKABLE, D3DFMT_UNKNOWN, D3DFMT_A8R8G8B8
    };
    a_fmt[4] = D3DUSAGE_DEPTHSTENCIL;
    a_fmt[5] = D3DRTYPE_SURFACE;
    for (size_t i = 0; i < sizeof(depth_ok) / sizeof(depth_ok[0]); i++) {
        a_fmt[6] = depth_ok[i];
        ok("depth surface reported OK",
           call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3D_OK);
        a_fmt[5] = D3DRTYPE_TEXTURE;
        ok("depth-stencil texture reported OK",
           call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3D_OK);
        a_fmt[5] = D3DRTYPE_SURFACE;
    }
    for (size_t i = 0; i < sizeof(depth_bad) / sizeof(depth_bad[0]); i++) {
        a_fmt[6] = depth_bad[i];
        ok("unmappable depth format is NOTAVAILABLE",
           call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    }
    a_fmt[5] = D3DRTYPE_VOLUME; a_fmt[6] = D3DFMT_D24S8;
    ok("depth volume is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[4] |= D3DUSAGE_RENDERTARGET; a_fmt[5] = D3DRTYPE_SURFACE;
    ok("depth+render usage is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);

    /* QUERY_* usages must not produce false OKs. */
    a_fmt[4] = D3DUSAGE_QUERY_FILTER; a_fmt[6] = D3DFMT_A8R8G8B8;
    ok("QUERY_FILTER is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[4] = D3DUSAGE_QUERY_VERTEXTEXTURE;
    ok("QUERY_VERTEXTEXTURE is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[4] = D3DUSAGE_QUERY_SRGBREAD;
    ok("QUERY_SRGBREAD is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[4] = D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING;
    ok("QUERY_POSTPIXELSHADER_BLENDING is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[4] = D3DUSAGE_QUERY_WRAPALL;
    ok("QUERY_WRAPALL is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[4] = D3DUSAGE_QUERY_SRGBWRITE;
    ok("QUERY_SRGBWRITE is OK for BGRA8",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3D_OK);
    a_fmt[5] = D3DRTYPE_CUBETEXTURE;
    ok("QUERY_SRGBWRITE for a cube texture is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[5] = D3DRTYPE_SURFACE;
    a_fmt[6] = D3DFMT_DXT1;
    ok("QUERY_SRGBWRITE is NOTAVAILABLE for DXT1",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[2] = D3DDEVTYPE_REF; a_fmt[4] = 0; a_fmt[6] = D3DFMT_A8R8G8B8;
    ok("non-HAL device type is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormat", 7, a_fmt) == D3DERR_NOTAVAILABLE);
    a_fmt[2] = D3DDEVTYPE_HAL;

    /* ---- CheckDepthStencilMatch: same set as CheckDeviceFormat ---- */
    uint32_t a_ds[6] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                         D3DFMT_A8R8G8B8, D3DFMT_D32F_LOCKABLE };
    for (size_t i = 0; i < sizeof(depth_ok) / sizeof(depth_ok[0]); i++) {
        a_ds[5] = depth_ok[i];
        ok("depth match OK", call("IDirect3D9::CheckDepthStencilMatch", 6, a_ds) == D3D_OK);
    }
    for (size_t i = 0; i < sizeof(depth_bad) / sizeof(depth_bad[0]); i++) {
        a_ds[5] = depth_bad[i];
        ok("unmappable depth match is NOTAVAILABLE",
           call("IDirect3D9::CheckDepthStencilMatch", 6, a_ds) == D3DERR_NOTAVAILABLE);
    }
    a_ds[1] = 1; a_ds[5] = D3DFMT_D32F_LOCKABLE;
    ok("nonzero adapter is INVALIDCALL",
       call("IDirect3D9::CheckDepthStencilMatch", 6, a_ds) == D3DERR_INVALIDCALL);
    a_ds[1] = 0; a_ds[4] = D3DFMT_R16F;
    ok("unsupported render target is NOTAVAILABLE",
       call("IDirect3D9::CheckDepthStencilMatch", 6, a_ds) == D3DERR_NOTAVAILABLE);
    a_ds[4] = D3DFMT_DXT1;  /* supported as a texture, not as a render target */
    ok("non-renderable render target is NOTAVAILABLE",
       call("IDirect3D9::CheckDepthStencilMatch", 6, a_ds) == D3DERR_NOTAVAILABLE);

    /* ---- CheckDeviceMultiSampleType: Metal RT has real sample counts ---- */
    uint32_t *quality = (uint32_t *)hle_alloc(4);
    *quality = 99;
    uint32_t a_ms[7] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, 1, 0, A(quality) };
    ok("D3DMULTISAMPLE_NONE OK", call("IDirect3D9::CheckDeviceMultiSampleType", 7, a_ms) == D3D_OK);
    ok("quality is 0 for NONE", *quality == 0);
    a_ms[5] = 2;   /* D3DMULTISAMPLE_2_SAMPLES */
    *quality = 99;
    ok("2x MSAA is supported at quality 0",
       call("IDirect3D9::CheckDeviceMultiSampleType", 7, a_ms) == D3D_OK && *quality == 0);
    a_ms[5] = 4;
    ok("4x MSAA is supported at quality 0",
       call("IDirect3D9::CheckDeviceMultiSampleType", 7, a_ms) == D3D_OK && *quality == 0);
    a_ms[5] = 8;
    ok("8x MSAA is an honest error",
       call("IDirect3D9::CheckDeviceMultiSampleType", 7, a_ms) == D3DERR_NOTAVAILABLE);
    a_ms[3] = D3DFMT_DXT1; a_ms[5] = 2;
    ok("MSAA for a non-renderable format is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceMultiSampleType", 7, a_ms) == D3DERR_NOTAVAILABLE);
    a_ms[3] = D3DFMT_D32F_LOCKABLE;
    ok("MSAA for the real float depth is OK",
       call("IDirect3D9::CheckDeviceMultiSampleType", 7, a_ms) == D3D_OK);
    a_ms[3] = D3DFMT_D24S8;
    ok("MSAA for stencil depth is NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceMultiSampleType", 7, a_ms) == D3DERR_NOTAVAILABLE);

    /* ---- CheckDeviceType / CheckDeviceFormatConversion at device start ----
     * CheckDeviceType answers honestly for windowed and full screen and for all
     * usual back buffer formats; only the two that can really be created (BGRA8)
     * are confirmed, R5G6B5/X1R5G5B5/A2R10G10B10 are reported as NOTAVAILABLE
     * because the HLE cannot create a render target in these formats
     * ("refuse honestly what does not work").
     */
    uint32_t a_ct[6] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                         D3DFMT_X8R8G8B8, 1 };
    ok("CheckDeviceType HAL X8R8G8B8 windowed OK",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3D_OK);
    a_ct[5] = 0;
    ok("CheckDeviceType HAL X8R8G8B8 fullscreen OK",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3D_OK);
    a_ct[5] = 1;
    a_ct[4] = D3DFMT_A8R8G8B8;
    ok("CheckDeviceType HAL A8R8G8B8 windowed OK",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3D_OK);
    static const uint32_t bb_notavail[] = {
        D3DFMT_R5G6B5, D3DFMT_X1R5G5B5, D3DFMT_A2R10G10B10
    };
    for (size_t i = 0; i < sizeof(bb_notavail) / sizeof(bb_notavail[0]); i++) {
        a_ct[4] = bb_notavail[i];
        ok("CheckDeviceType backbuffer NOTAVAILABLE",
           call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3DERR_NOTAVAILABLE);
    }
    a_ct[4] = D3DFMT_DXT1;
    ok("CheckDeviceType DXT1 backbuffer NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3DERR_NOTAVAILABLE);
    a_ct[4] = D3DFMT_A8R8G8B8; a_ct[3] = D3DFMT_DXT1;
    ok("CheckDeviceType DXT1 display NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3DERR_NOTAVAILABLE);
    a_ct[3] = D3DFMT_X8R8G8B8; a_ct[2] = D3DDEVTYPE_REF;
    ok("CheckDeviceType REF NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3DERR_NOTAVAILABLE);
    a_ct[2] = D3DDEVTYPE_HAL; a_ct[1] = 1;
    ok("CheckDeviceType bad adapter INVALIDCALL",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3DERR_INVALIDCALL);
    a_ct[1] = 0; a_ct[2] = D3DDEVTYPE_HAL; a_ct[4] = D3DFMT_X8R8G8B8; a_ct[3] = D3DFMT_X8R8G8B8;
    a_ct[5] = 2;
    ok("CheckDeviceType invalid Windowed flag INVALIDCALL",
       call("IDirect3D9::CheckDeviceType", 6, a_ct) == D3DERR_INVALIDCALL);
    a_ct[5] = 1;

    uint32_t a_cv[5] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8 };
    ok("CheckDeviceFormatConversion to BGRA8 OK",
       call("IDirect3D9::CheckDeviceFormatConversion", 5, a_cv) == D3D_OK);
    a_cv[4] = D3DFMT_D24S8;
    ok("CheckDeviceFormatConversion to depth NOTAVAILABLE",
       call("IDirect3D9::CheckDeviceFormatConversion", 5, a_cv) == D3DERR_NOTAVAILABLE);

    /* ---- Adapter modes: standard desktop resolutions ---- */
    uint32_t count = call("IDirect3D9::GetAdapterModeCount", 3,
                          (uint32_t[]){ d3d9, 0, D3DFMT_X8R8G8B8 });
    ok("mode count matches the caps table", count == D3D9_CAPS_ADAPTER_MODES);
    int distinct = 1;
    uint32_t first_w = 0, first_h = 0;
    for (uint32_t i = 0; i < count; i++) {
        D3DDISPLAYMODE *dm = (D3DDISPLAYMODE *)hle_alloc(sizeof(*dm));
        memset(dm, 0, sizeof(*dm));
        uint32_t hr = call("IDirect3D9::EnumAdapterModes", 5,
                           (uint32_t[]){ d3d9, 0, D3DFMT_X8R8G8B8, i, A(dm) });
        ok("enum mode call", hr == D3D_OK);
        if (i == 0) { first_w = dm->Width; first_h = dm->Height; }
        else if (dm->Width == first_w && dm->Height == first_h) distinct = 0;
        ok("mode has a refresh rate", dm->RefreshRate > 0);
    }
    ok("modes are distinct", distinct);
    ok("out of range mode is an error",
       call("IDirect3D9::EnumAdapterModes", 5,
            (uint32_t[]){ d3d9, 0, D3DFMT_X8R8G8B8, count, A(quality) }) != D3D_OK);

    D3DDISPLAYMODE *disp = (D3DDISPLAYMODE *)hle_alloc(sizeof(*disp));
    memset(disp, 0, sizeof(*disp));
    ok("GetAdapterDisplayMode", call("IDirect3D9::GetAdapterDisplayMode", 3,
                                     (uint32_t[]){ d3d9, 0, A(disp) }) == D3D_OK);
    ok("display mode is the documented default",
       disp->Width == D3D9_DEFAULT_WIDTH && disp->Height == D3D9_DEFAULT_HEIGHT);
    ok("display mode dimensions positive", disp->Width > 0 && disp->Height > 0);

    if (!fails) printf("d3d9_caps_selftest: all checks passed\n");
    return fails != 0;
}
