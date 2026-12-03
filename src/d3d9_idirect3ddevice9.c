#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include "d3d9_internal.h"
#include "d3d9_shader.h"
#include "d3d9_ffp.h"
#include "d3d9_prim.h"
#include "d3d9_metal.h"
#include "d3d9_caps.h"
/* Bindings hold a reference, as D3D9 does: SetTexture, SetStreamSource and
 * SetIndices AddRef the new object and Release the one they replace. Without
 * it, a program that releases a buffer after binding it leaves the device
 * pointing at freed memory, and those draws are refused. */
static void bind_ref(uint32_t o) { if (o) MEM32(o + 4)++; }
static void bind_unref(uint32_t o) {
    if (!o) return;
    uint32_t a[1] = { o };
    hle_call_guest(MEM32(MEM32(o) + 8u), 1, a);      /* slot 2 = Release */
}


/* The Metal implementation lives in d3d9_metal.m, which the mock-GPU selftests
 * do not link. A weak fallback keeps those builds linkable; the real .m
 * definition overrides it in the game. */
/* Mock-GPU selftests do not link d3d9_metal.m: the FPS/buffer diagnostic gets
 * a silent zero there instead of an unresolved symbol. */
__attribute__((weak)) uint64_t hle_d3d9_metal_buffer_stats(uint64_t *copies) {
    if (copies) *copies = 0;
    return 0;
}
/* Mock-GPU selftests do not link d3d9_metal.m either: texture upload
 * counters read as zero there. The real .m definition (d3d9_metal.m)
 * overrides this weakly-linked fallback in game builds. */
__attribute__((weak)) void hle_d3d9_metal_upload_stats(uint64_t *uploads, uint64_t *bytes) {
    if (uploads) *uploads = 0;
    if (bytes) *bytes = 0;
}
__attribute__((weak)) uint64_t hle_d3d9_metal_working_set_bytes(void) { return 0; }
__attribute__((weak)) void hle_d3d9_metal_set_vertex_streams(void *const *bufs, const uint32_t *offsets, const uint32_t *strides) {
    (void)bufs; (void)offsets; (void)strides;
}
/* Mock-GPU selftests do not link d3d9_metal.m either; keep Present linkable. */
__attribute__((weak)) void hle_d3d9_metal_set_present_params(const int32_t src[4],
                                                             const int32_t dst[4],
                                                             uint32_t fullscreen)
{ (void)src; (void)dst; (void)fullscreen; }

/* Redundant-state fast path: the counters make the optimisation observable to
 * selftests without adding any debug output to the guest-facing API. */
static d3d9_state_cache_counters_t g_state_cache;
const d3d9_state_cache_counters_t *d3d9_state_cache_counters(void) {
    return &g_state_cache;
}
void d3d9_state_cache_reset(void) {
    memset(&g_state_cache, 0, sizeof g_state_cache);
}

/* D3DRENDERSTATETYPE / D3DBLEND / D3DCULL / D3DCMP values, public D3D9 enums. */
#define D3DRS_ZENABLE         7u
#define D3DRS_ZFUNC          23u
#define D3DRS_ZWRITEENABLE   14u
#define D3DRS_ALPHATESTENABLE 15u
#define D3DRS_ALPHAREF       24u
#define D3DRS_ALPHAFUNC      25u
#define D3DRS_FOGENABLE      28u
#define D3DRS_FOGCOLOR       34u
#define D3DRS_FOGTABLEMODE   35u
#define D3DRS_FOGSTART       36u
#define D3DRS_FOGEND         37u
#define D3DRS_FOGDENSITY     38u
#define D3DRS_RANGEFOGENABLE 48u
#define D3DRS_SPECULARENABLE 29u
#define D3DRS_LIGHTING       137u
#define D3DRS_AMBIENT        139u
#define D3DRS_FOGVERTEXMODE  140u
#define D3DRS_COLORVERTEX    141u
#define D3DRS_LOCALVIEWER    142u
#define D3DRS_NORMALIZENORMALS 143u
#define D3DRS_DIFFUSEMATERIALSOURCE  145u
#define D3DRS_SPECULARMATERIALSOURCE 146u
#define D3DRS_AMBIENTMATERIALSOURCE  147u
#define D3DRS_EMISSIVEMATERIALSOURCE 148u
#define D3DRS_CULLMODE       22u
#define D3DRS_SRCBLEND       19u
#define D3DRS_DESTBLEND      20u
#define D3DRS_ALPHABLENDENABLE 27u
#define D3DRS_SCISSORTESTENABLE 174u
/* D3DTEXTUREFILTERTYPE (public d3d9types.h). StretchRect accepts NONE, POINT
 * and LINEAR; anything else is rejected below instead of being ignored. */
#define D3DTEXF_NONE          0u
#define D3DTEXF_POINT         1u
#define D3DTEXF_LINEAR        2u
#define D3DBLEND_SRCALPHA     5u
#define D3DBLEND_INVSRCALPHA  6u
#define D3DCULL_NONE          1u
#define D3DCMP_LESSEQUAL      4u

/* Texture stage state indices */
#define D3DTSS_COLOROP        1u
#define D3DTSS_COLORARG1      2u
#define D3DTSS_COLORARG2      3u
#define D3DTSS_ALPHAOP        4u
#define D3DTSS_ALPHAARG1      5u
#define D3DTSS_ALPHAARG2      6u

/* Transforms */
#define D3DTS_VIEW            2u
#define D3DTS_PROJECTION      3u
#define D3DTS_WORLD           256u

/* Seed the public D3D9 default render states (d3d9types.h / MSDN Pixel and
 * Vertex state tables). Device creation and Reset both call this after the
 * zero-init so GetRenderState returns the documented defaults instead of 0. */
void d3d9_seed_default_render_states(d3d9_device_ctx_t *ctx) {
    if (!ctx) return;
    uint32_t *rs = ctx->render_states;
    /* Booleans */
    rs[14u] = 1u;                                  /* D3DRS_ZWRITEENABLE */
    rs[D3DRS_LASTPIXEL] = 1u;
    rs[137u] = 1u;                                 /* D3DRS_LIGHTING */
    rs[141u] = 1u;                                 /* D3DRS_COLORVERTEX */
    rs[142u] = 1u;
    /* Non-zero numeric defaults */
    rs[37u] = 0x3f800000u;                         /* D3DRS_FOGEND = 1.0f */
    rs[38u] = 0x3f800000u;                         /* D3DRS_FOGDENSITY = 1.0f */
    /* Depth testing */
    rs[23u] = 4u;                                  /* D3DRS_ZFUNC = D3DCMP_LESSEQUAL */
    /* Blending */
    rs[19u] = 2u;
    rs[20u] = 1u;
    rs[171u] = 1u;
    rs[207u] = 2u;
    rs[208u] = 1u;
    rs[209u] = 1u;
    /* Stencil */
    rs[56u] = 8u;
    rs[58u] = 0xFFFFFFFFu;
    rs[59u] = 0xFFFFFFFFu;
    rs[189u] = 8u;
    /* Fill / shading */
    rs[D3DRS_FILLMODE] = 3u;
    rs[D3DRS_SHADEMODE] = 2u;
    /* MSAA mask */
    rs[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFFu;
    /* Factor colors default to opaque white (public D3D9). */
    /* Public D3D9 sampler defaults (MSDN D3DSAMPLERSTATETYPE /
     * "Saving Pixel State With a StateBlock": ADDRESSU/V/W = WRAP,
     * MAGFILTER = POINT, MINFILTER = POINT, MIPFILTER = NONE,
     * MAXANISOTROPY = 1; MAXMIPLEVEL defaults to 0, MIPMAPLODBIAS to 0.
     * (Die fruehere Annahme LINEAR war falsch.) */
    for (int i = 0; i < MAX_SAMPLERS; i++) {
        ctx->sampler_states[i][1] = 1u; /* D3DSAMP_ADDRESSU = D3DTADDRESS_WRAP */
        ctx->sampler_states[i][2] = 1u; /* D3DSAMP_ADDRESSV = D3DTADDRESS_WRAP */
        ctx->sampler_states[i][3] = 1u; /* D3DSAMP_ADDRESSW = D3DTADDRESS_WRAP */
        ctx->sampler_states[i][5] = 1u; /* D3DSAMP_MAGFILTER = D3DTEXF_POINT */
        ctx->sampler_states[i][6] = 1u; /* D3DSAMP_MINFILTER = D3DTEXF_POINT */
        ctx->sampler_states[i][7] = 0u; /* D3DSAMP_MIPFILTER = D3DTEXF_NONE */
        ctx->sampler_states[i][8] = 1u; /* D3DSAMP_MAXANISOTROPY = 1 */
    }
    rs[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFFu;
    rs[D3DRS_BLENDFACTOR] = 0xFFFFFFFFu;
    /* Material sources */
    rs[145u] = 1u;                                 /* D3DRS_DIFFUSEMATERIALSOURCE = D3DMCS_COLOR1 */
    rs[146u] = 2u;
    /* Clipping is enabled by default (public D3D9); the backend gates the
     * CLIPPLANEENABLE mask with this flag in apply_render_state. */
    rs[D3DRS_CLIPPING] = 1u;
    /* Clear-color masks and cull mode remain set by the caller (0xF / CCW) */
    hle_d3d9_metal_set_srgb_write((int)(rs[D3DRS_SRGBWRITEENABLE] != 0));
}

/* Push the device's render states into the GPU backend before a draw. Doing
 * it here also covers states restored by a state block or changed since the
 * last SetRenderState. */
static void apply_render_state(const d3d9_device_ctx_t *ctx) {
    if (!hle_d3d9_gpu || !hle_d3d9_gpu->set_render_state) return;
    const uint32_t *rs = ctx->render_states;
    if (hle_d3d9_gpu->set_blend_op)
        hle_d3d9_gpu->set_blend_op(rs[D3DRS_BLENDOP] ? rs[D3DRS_BLENDOP] : D3DBLENDOP_ADD);
    /* D3DRS_SRGBWRITEENABLE and D3DRS_BLENDFACTOR live in render_states[] (no
     * dedicated device field), so they have to be pushed here as well. This
     * covers draws after a StateBlock::Apply, which bypasses the setters. */
    hle_d3d9_metal_set_srgb_write((int)(rs[D3DRS_SRGBWRITEENABLE] != 0));
    if (hle_d3d9_gpu->set_blend_color)
        hle_d3d9_gpu->set_blend_color(rs[D3DRS_BLENDFACTOR]);
    hle_d3d9_gpu->set_render_state(
        rs[D3DRS_ALPHABLENDENABLE],
        rs[D3DRS_SRCBLEND] ? rs[D3DRS_SRCBLEND] : D3DBLEND_SRCALPHA,
        rs[D3DRS_DESTBLEND] ? rs[D3DRS_DESTBLEND] : D3DBLEND_INVSRCALPHA,
        rs[D3DRS_ZENABLE], rs[D3DRS_ZWRITEENABLE],
        rs[D3DRS_ZFUNC] ? rs[D3DRS_ZFUNC] : D3DCMP_LESSEQUAL,
        rs[D3DRS_CULLMODE], rs[D3DRS_SCISSORTESTENABLE],
        (const int32_t *)&ctx->scissor_rect,
        /* D3DRS_COLORWRITEENABLE=0 is a valid public mask: protect all
         * colour channels. Device creation seeds the documented 0xF default,
         * so pass the value through instead of treating 0 as "unset". */
        rs[D3DRS_COLORWRITEENABLE]);
    if (hle_d3d9_gpu->set_stencil_state) {
        hle_d3d9_gpu->set_stencil_state(
            rs[D3DRS_STENCILENABLE],
            rs[D3DRS_STENCILFUNC] ? rs[D3DRS_STENCILFUNC] : D3DCMP_ALWAYS,
            rs[D3DRS_STENCILREF], rs[D3DRS_STENCILMASK], rs[D3DRS_STENCILWRITEMASK],
            rs[D3DRS_STENCILFAIL] ? rs[D3DRS_STENCILFAIL] : D3DSTENCILOP_KEEP,
            rs[D3DRS_STENCILZFAIL] ? rs[D3DRS_STENCILZFAIL] : D3DSTENCILOP_KEEP,
            rs[D3DRS_STENCILPASS] ? rs[D3DRS_STENCILPASS] : D3DSTENCILOP_KEEP,
            rs[D3DRS_TWOSIDEDSTENCILMODE],
            rs[D3DRS_CCW_STENCILFUNC] ? rs[D3DRS_CCW_STENCILFUNC] : D3DCMP_ALWAYS,
            rs[D3DRS_CCW_STENCILFAIL] ? rs[D3DRS_CCW_STENCILFAIL] : D3DSTENCILOP_KEEP,
            rs[D3DRS_CCW_STENCILZFAIL] ? rs[D3DRS_CCW_STENCILZFAIL] : D3DSTENCILOP_KEEP,
            rs[D3DRS_CCW_STENCILPASS] ? rs[D3DRS_CCW_STENCILPASS] : D3DSTENCILOP_KEEP);
    }
    if (hle_d3d9_gpu->set_clip_planes) {
        /* Public D3D9: D3DRS_CLIPPING=FALSE disables all user clip planes
         * regardless of the CLIPPLANEENABLE mask. */
        uint32_t mask = rs[D3DRS_CLIPPING]
            ? (rs[D3DRS_CLIPPLANEENABLE] & ((1u << D3D9_MAX_CLIP_PLANES) - 1u)) : 0u;
        hle_d3d9_gpu->set_clip_planes((const float (*)[4])ctx->clip_planes, mask);
    }
}

/* Push the shader-facing state into the backend before a draw. Constants are
 * copied (not borrowed) so the backend can upload them to both Metal stages. */
static void apply_shader_resources(const d3d9_device_ctx_t *ctx) {
    if (!hle_d3d9_gpu) return;
    if (hle_d3d9_metal_is_active()) {
        void *bufs[8] = { 0 };
        uint32_t offs[8] = { 0 }, strides[8] = { 0 };
        for (uint32_t i = 1; i < 8 && i < MAX_STREAMS; i++) {
            if (!ctx->streams[i].vb) continue;
            d3d9_vb_ctx_t *vc = (d3d9_vb_ctx_t *)OBJ_CTX(ctx->streams[i].vb);
            if (!vc) continue;
            bufs[i] = vc->gpu_buf;
            offs[i] = ctx->streams[i].offset;
            strides[i] = ctx->streams[i].stride;
        }
        hle_d3d9_metal_set_vertex_streams(bufs, offs, strides);
    }
    if (hle_d3d9_gpu->set_vertex_decl && ctx->vertex_decl) {
        d3d9_decl_ctx_t *d = (d3d9_decl_ctx_t *)OBJ_CTX(ctx->vertex_decl);
        if (d) hle_d3d9_gpu->set_vertex_decl(d->elements, d->num_elements);
    }
    if (hle_d3d9_gpu->set_shader_constants) {
        hle_d3d9_gpu->set_shader_constants(
            (const float *)ctx->vs_const_f, (const int32_t *)ctx->vs_const_i,
            (const uint32_t *)ctx->vs_const_b,
            (const float *)ctx->ps_const_f, (const int32_t *)ctx->ps_const_i,
            (const uint32_t *)ctx->ps_const_b);
    }
}

/* Return the Metal texture behind a texture or cube-texture COM pointer. */
static void *gpu_texture_of(uint32_t tex) {
    if (!tex) return NULL;
    if (MEM32(tex) == g_vt_cubetex9) {
        d3d9_cubetexture_ctx_t *cc = (d3d9_cubetexture_ctx_t *)OBJ_CTX(tex);
        return cc ? cc->gpu_tex : NULL;
    }
    d3d9_texture_ctx_t *tc = (d3d9_texture_ctx_t *)OBJ_CTX(tex);
    return tc ? tc->gpu_tex : NULL;
}

/* Re-synchronise the GPU backend with the device's current state. Setters
 * already update the backend eagerly, but a StateBlock::Apply changes device
 * state in bulk, so the same state has to be pushed again afterwards. */

void d3d9_device_push_backend(const d3d9_device_ctx_t *ctx) {
    if (!ctx || !hle_d3d9_gpu) return;
    apply_render_state(ctx);
    apply_shader_resources(ctx);
    if (hle_d3d9_gpu->set_render_target) {
        d3d9_surface_ctx_t *sc = ctx->render_target
            ? (d3d9_surface_ctx_t *)OBJ_CTX(ctx->render_target) : NULL;
        if (sc && sc->msaa_samples) hle_d3d9_metal_set_msaa_render_target(sc->gpu_rt);
        else { hle_d3d9_metal_set_msaa_render_target(NULL); hle_d3d9_gpu->set_render_target(sc ? sc->gpu_rt : NULL); }
    }
    if (hle_d3d9_gpu->set_texture) {
        hle_d3d9_gpu->set_texture(gpu_texture_of(ctx->textures[0]));
    }
    if (hle_d3d9_gpu->set_sampler) {
        for (uint32_t i = 0; i < MAX_SAMPLERS; i++) {
            hle_d3d9_gpu->set_sampler(i, gpu_texture_of(ctx->textures[i]));
        }
    }
    /* Sampler states are deliberately NOT pushed here. Unlike render states
     * and textures they are not per-stage in the Metal backend: one global
     * MTLSamplerState is used for all stages, and SetSamplerState ignores its
     * stage. A bulk loop over all stages would let the last stage (usually its
     * untouched defaults) overwrite the sampler that the game last selected.
     * Leaving the global sampler untouched on StateBlock::Apply keeps the
     * original behaviour, which this optimisation must not change. */
}

/* =========================================================================
 * IDirect3DDevice9 Implementation
 * ========================================================================= */

void dev9_QueryInterface(void) {
    uint32_t self = A32(0);
    uint32_t ppv = A32(2);
    if (!ppv) FAIL_RET(D3DERR_INVALIDCALL, 3);
    MEM32(ppv) = self;
    MEM32(self + 4)++;
    RET(D3D_OK, 3);
}

void dev9_Release(void) {
    uint32_t self = A32(0);
    uint32_t n = --MEM32(self + 4);
    if (!n) {
        d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
        if (ctx) {
            if (ctx->recording_state_block) sb9_abort_record(ctx);
            if (ctx->dynamic_ib && hle_d3d9_gpu && hle_d3d9_gpu->destroy_buffer) {
                hle_d3d9_gpu->destroy_buffer(ctx->dynamic_ib);
                ctx->dynamic_ib = NULL;
                ctx->dynamic_ib_size = 0;
            }
            free(ctx);
        }
        d3d9_free_obj(self);
    }
    RET(n, 1);
}

/* IDirect3DDevice9::TestCooperativeLevel: reports the cooperative-level
 * status of the device. The public D3D9 contract distinguishes the operational
 * state (D3D_OK), a lost device that cannot be restored right now
 * (D3DERR_DEVICELOST) and a lost device whose reset is pending
 * (D3DERR_DEVICENOTRESET, after a failed Reset asked the app to release the
 * D3DPOOL_DEFAULT resources and retry). */
void dev9_TestCooperativeLevel(void) {
    uint32_t self = A32(0);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint32_t hr = D3D_OK;
    if (!ctx) {
        hr = D3DERR_INVALIDCALL;
    } else {
        switch (ctx->device_state) {
            case D3D9_DEVICE_STATE_LOST:      hr = D3DERR_DEVICELOST; break;
            case D3D9_DEVICE_STATE_NOT_RESET: hr = D3DERR_DEVICENOTRESET; break;
            default:                           hr = D3D_OK; break;
        }
    }
    RET(hr, 1);
}
/* Public D3D9 docs: bytes of texture memory available to the device. The HLE
 * has no texture pool of its own: textures live in the guest heap and Metal's
 * working set is the only real limit. Report the Metal device's public
 * recommendedMaxWorkingSetSize, clamped to the DWORD return type, instead of
 * a fixed 1 GiB. A value of 0 means no Metal device was enabled. */
void dev9_GetAvailableTextureMem(void) {
    uint64_t bytes = hle_d3d9_metal_working_set_bytes();
    if (!bytes) {
        fprintf(stderr, "[d3d9] GetAvailableTextureMem: no Metal device\n");
        RET(0u, 1);
    }
    if (bytes > 0xFFFFFFFFull) bytes = 0xFFFFFFFFull;
    RET((uint32_t)bytes, 1);
}
void dev9_EvictManagedResources(void) { RET(D3D_OK, 1); }

/* This shim serves both IDirect3DDevice9::GetDirect3D and every resource's
 * GetDevice (d3d9.c maps both to it). The two cases are distinguished by the
 * object's vtable: only the device returns its parent IDirect3D9 object, all
 * resources return their owning device. */
void dev9_GetDirect3D(void) {
    uint32_t self = A32(0);
    uint32_t ppOut = A32(1);
    if (!ppOut) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx) FAIL_RET(D3DERR_INVALIDCALL, 2);

    uint32_t out = ctx->d3d9_obj;
    if (MEM32(self) != g_vt_device9) {
        /* Every resource context starts with { self, device, ... }. */
        struct { uint32_t self; uint32_t device; } *res = (void *)ctx;
        out = res->device;
        d3d9_device_ctx_t *dev = out ? (d3d9_device_ctx_t *)OBJ_CTX(out) : NULL;
        if (dev) out = dev->self;
    }
    MEM32(ppOut) = out;
    if (out) MEM32(out + 4)++;
    RET(D3D_OK, 2);
}

void dev9_GetDeviceCaps(void) {
    uint32_t pCaps = A32(1);
    if (!pCaps) FAIL_RET(D3DERR_INVALIDCALL, 2);
    D3DCAPS9 *c = (D3DCAPS9 *)hle_ptr(pCaps);
    fill_device_caps(c);
    RET(D3D_OK, 2);
}

void dev9_GetDisplayMode(void) {
    uint32_t pMode = A32(2);
    if (!pMode) FAIL_RET(D3DERR_INVALIDCALL, 3);
    uint32_t self = A32(0);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);

    D3DDISPLAYMODE *dm = (D3DDISPLAYMODE *)hle_ptr(pMode);
    dm->Width = ctx->pp.BackBufferWidth ? ctx->pp.BackBufferWidth : D3D9_DEFAULT_WIDTH;
    dm->Height = ctx->pp.BackBufferHeight ? ctx->pp.BackBufferHeight : D3D9_DEFAULT_HEIGHT;
    dm->RefreshRate = 60;
    dm->Format = ctx->pp.BackBufferFormat ? ctx->pp.BackBufferFormat : D3DFMT_X8R8G8B8;
    RET(D3D_OK, 3);
}

void dev9_GetCreationParameters(void) {
    uint32_t self = A32(0);
    uint32_t pParams = A32(1);
    if (!pParams) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);

    /* D3DDEVICE_CREATION_PARAMETERS: AdapterOrdinal (4), DeviceType (4), hFocusWindow (4), BehaviorFlags (4) */
    MEM32(pParams) = ctx->adapter;
    MEM32(pParams + 4) = ctx->dev_type;
    MEM32(pParams + 8) = ctx->focus_window;
    MEM32(pParams + 12) = ctx->behavior_flags;
    RET(D3D_OK, 2);
}

/* Public D3D9 docs: SetCursorProperties(XHotSpot, YHotSpot, pCursorBitmap)
 * configures the device's hardware cursor image and returns HRESULT. This HLE
 * has no hardware cursor (the visible pointer is the host SDL cursor), so a
 * valid call cannot be honoured: report NOTAVAILABLE instead of a fake OK. */
void dev9_SetCursorProperties(void) {
    uint32_t pCursorBitmap = A32(3);
    if (!pCursorBitmap) {
        fprintf(stderr, "[d3d9] SetCursorProperties: NULL pCursorBitmap\n");
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }
    fprintf(stderr, "[d3d9] SetCursorProperties: no hardware cursor in HLE\n");
    FAIL_RET(D3DERR_NOTAVAILABLE, 4);
}
void dev9_SetCursorPosition(void) {
    /* Public D3D9 docs: void SetCursorPosition(UINT X, UINT Y, DWORD Flags).
     * The HLE has no device cursor, so this is a documented no-op; EAX is
     * undefined for void and the stdcall pop is 4 args including this. */
    RET(0, 4);
}
void dev9_ShowCursor(void) {
    /* Public D3D9 docs: BOOL ShowCursor(BOOL bShow) returns the PREVIOUS
     * visibility state. Track it per device instead of a constant 1. The host
     * SDL cursor is not changed: only the reported device state is honest. */
    uint32_t self = A32(0), show = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx) RET(0, 2);
    uint32_t prev = ctx->cursor_visible;
    ctx->cursor_visible = show ? 1u : 0u;
    RET(prev, 2);
}
static uint32_t get_swapchain_ptr(d3d9_device_ctx_t *ctx, uint32_t i) {
    if (!ctx) return 0;
    if (i == 0) {
        if (!ctx->swapchain) ctx->swapchain = create_swapchain_internal(ctx);
        return ctx->swapchain;
    }
    if (i - 1 < ctx->num_extra) return ctx->extra_swapchains[i - 1];
    return 0;
}
static void ensure_swapchain_defaults(d3d9_device_ctx_t *ctx, uint32_t sc) {
    if (!ctx || !sc) return;
    d3d9_swapchain_ctx_t *sctx = (d3d9_swapchain_ctx_t *)OBJ_CTX(sc);
    if (!sctx) return;
    if (!sctx->backbuffer) {
        if (sc == ctx->swapchain) sctx->backbuffer = ctx->render_target;
    }
    if (!sctx->pp.BackBufferWidth) {
        if (sc == ctx->swapchain) sctx->pp = ctx->pp;
    }
}

void dev9_CreateAdditionalSwapChain(void) {
    /* (this, pPresentParameters, ppSwapChain) */
    uint32_t self = A32(0);
    uint32_t pParams = A32(1);
    uint32_t ppSwap = A32(2);
    if (!pParams || !ppSwap) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx) FAIL_RET(D3DERR_INVALIDCALL, 3);
    if (ctx->num_extra >= 15) FAIL_RET(D3DERR_OUTOFVIDEOMEMORY, 3);

    D3DPRESENT_PARAMETERS pp;
    memcpy(&pp, hle_ptr(pParams), sizeof(D3DPRESENT_PARAMETERS));
    if (!d3d9_vsync_interval_valid(pp.PresentationInterval, pp.Windowed)) {
        fprintf(stderr, "[d3d9] CreateAdditionalSwapChain: PresentationInterval 0x%X invalid\n",
                pp.PresentationInterval);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    uint32_t sc = create_swapchain_internal(ctx);
    d3d9_swapchain_ctx_t *sctx = (d3d9_swapchain_ctx_t *)OBJ_CTX(sc);
    if (sctx) {
        sctx->pp = pp;
        sctx->vsync_period_ns = d3d9_vsync_period_ns(pp.PresentationInterval, 60u);
        sctx->vsync_next_ns = 0u;
        uint32_t w = pp.BackBufferWidth ? pp.BackBufferWidth : D3D9_DEFAULT_WIDTH;
        uint32_t h = pp.BackBufferHeight ? pp.BackBufferHeight : D3D9_DEFAULT_HEIGHT;
        uint32_t fmt = pp.BackBufferFormat ? pp.BackBufferFormat : D3DFMT_A8R8G8B8;
        sctx->backbuffer = create_surface_internal(ctx, w, h, fmt, D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT);
        if (sctx->backbuffer) {
            d3d9_surface_ctx_t *bb = (d3d9_surface_ctx_t *)OBJ_CTX(sctx->backbuffer);
            if (bb) bb->lockable = 1;
        }
    }
    ctx->extra_swapchains[ctx->num_extra++] = sc;
    MEM32(ppSwap) = sc;
    MEM32(sc + 4)++;
    RET(D3D_OK, 3);
}

void dev9_GetSwapChain(void) {
    /* (this, iSwapChain, ppSwapChain) */
    uint32_t self = A32(0);
    uint32_t iSwap = A32(1);
    uint32_t ppSwap = A32(2);
    if (!ppSwap) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx) FAIL_RET(D3DERR_INVALIDCALL, 3);
    uint32_t total = 1 + ctx->num_extra;
    if (iSwap >= total) {
        MEM32(ppSwap) = 0;
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    uint32_t sc = get_swapchain_ptr(ctx, iSwap);
    ensure_swapchain_defaults(ctx, sc);
    MEM32(ppSwap) = sc;
    if (sc) MEM32(sc + 4)++;
    RET(D3D_OK, 3);
}

void dev9_GetNumberOfSwapChains(void) {
    uint32_t self = A32(0);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint32_t n = ctx ? (1 + ctx->num_extra) : 1;
    RET(n, 1);
}

/* True while the device still holds video-memory (D3DPOOL_DEFAULT) resources
 * the application must release before a Reset can recover: the public D3D9
 * contract makes Reset fail with D3DERR_INVALIDCALL until all D3DPOOL_DEFAULT
 * resources are freed, while D3DPOOL_MANAGED and D3DPOOL_SYSTEMMEM resources
 * are not released by the application and do not block a reset. The
 * device-created implicit back buffer and depth stencil are owned by the
 * device and therefore do not count as application-held resources. */
/* Reset fails only while the program still holds references to default-pool
 * resources (public D3D9). A resource that is merely still bound after the
 * program released it does not count: Reset drops all bindings itself. The
 * reference count of a bound object is the program's own count here, since
 * binding does not add one. */
static int dev9_app_holds(uint32_t obj, const char *what, uint32_t device_refs) {
    /* device_refs: references the device itself holds through the binding
     * (1 for textures, streams and index buffers, 0 for targets). */
    uint32_t refs = MEM32(obj + 4);
    int held = refs > device_refs && refs < 0x10000u;
    if (held) fprintf(stderr, "[d3d9] Reset refused: the program still holds a default-pool %s\n", what);
    return held;
}

static int dev9_default_pool_live(const d3d9_device_ctx_t *ctx) {
    if (ctx->depth_stencil && ctx->depth_stencil != ctx->implicit_ds &&
        dev9_app_holds(ctx->depth_stencil, "depth stencil surface", 0)) return 1;
    if (ctx->render_target && ctx->render_target != ctx->implicit_rt &&
        dev9_app_holds(ctx->render_target, "render target", 0)) return 1;
    for (uint32_t i = 0; i < MAX_SAMPLERS; i++) {
        uint32_t t = ctx->textures[i];
        if (!t) continue;
        d3d9_texture_ctx_t *tc = (d3d9_texture_ctx_t *)OBJ_CTX(t);
        if (tc && tc->pool == D3DPOOL_DEFAULT && dev9_app_holds(t, "texture", 1)) return 1;
    }
    for (int i = 0; i < MAX_STREAMS; i++) {
        if (!ctx->streams[i].vb) continue;
        d3d9_vb_ctx_t *vc = (d3d9_vb_ctx_t *)OBJ_CTX(ctx->streams[i].vb);
        if (vc && vc->desc.Pool == D3DPOOL_DEFAULT && dev9_app_holds(ctx->streams[i].vb, "vertex buffer", 1)) return 1;
    }
    if (ctx->indices) {
        d3d9_ib_ctx_t *ic = (d3d9_ib_ctx_t *)OBJ_CTX(ctx->indices);
        if (ic && ic->desc.Pool == D3DPOOL_DEFAULT && dev9_app_holds(ctx->indices, "index buffer", 1)) return 1;
    }
    return 0;
}

void dev9_Reset(void) {
    uint32_t self = A32(0);
    uint32_t pParams = A32(1);
    if (!pParams) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx) FAIL_RET(D3DERR_INVALIDCALL, 2);

    /* A failed Reset puts the device into the lost state (D3DERR_DEVICELOST via
     * TestCooperativeLevel) unless it already sits in the not-reset state. While
     * default-pool resources are still held the Reset fails with
     * D3DERR_INVALIDCALL; managed/systemmem resources may stay allocated. */
    if (dev9_default_pool_live(ctx)) {
        if (ctx->device_state != D3D9_DEVICE_STATE_NOT_RESET) ctx->device_state = D3D9_DEVICE_STATE_LOST;
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }

    const D3DPRESENT_PARAMETERS *newpp = (const D3DPRESENT_PARAMETERS *)hle_ptr(pParams);
    if (!d3d9_vsync_interval_valid(newpp->PresentationInterval, newpp->Windowed)) {
        fprintf(stderr, "[d3d9] Reset: PresentationInterval 0x%X invalid\n",
                newpp->PresentationInterval);
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }
    memcpy(&ctx->pp, newpp, sizeof(D3DPRESENT_PARAMETERS));
    if (!ctx->pp.Windowed) hle_d3d9_set_current_mode(ctx->pp.BackBufferWidth, ctx->pp.BackBufferHeight);
    else hle_d3d9_set_current_mode(0, 0);
    ctx->vsync_period_ns = d3d9_vsync_period_ns(ctx->pp.PresentationInterval, 60u);
    ctx->vsync_next_ns = 0u;

    /* D3D9 resets the viewport and scissor to the new backbuffer on Reset,
     * and the GPU backend must resize its render/depth targets to match. */
    ctx->viewport.X = 0;
    ctx->viewport.Y = 0;
    ctx->viewport.Width = ctx->pp.BackBufferWidth ? ctx->pp.BackBufferWidth : D3D9_DEFAULT_WIDTH;
    ctx->viewport.Height = ctx->pp.BackBufferHeight ? ctx->pp.BackBufferHeight : D3D9_DEFAULT_HEIGHT;
    ctx->scissor_rect.x1 = 0;
    ctx->scissor_rect.y1 = 0;
    ctx->scissor_rect.x2 = (int32_t)ctx->viewport.Width;
    ctx->scissor_rect.y2 = (int32_t)ctx->viewport.Height;

    /* D3D9 Reset clears transforms to identity for all supported slots. */
    for (int st = 0; st < MAX_TEXTURE_STAGES; st++)
        for (int ty = 0; ty < MAX_TSS; ty++)
            ctx->texture_stage_states[st][ty] = 0;
    for (int st = 0; st < MAX_TEXTURE_STAGES; st++)
        ctx->texture_stage_states[st][D3DTSS_CONSTANT_INTERNAL] = 0xFFFFFFFFu;
    /* Public D3D9 texture-stage argument defaults (D3DTEXTURESTAGESTATETYPE /
     * "Saving pixel states with a state block"): COLORARG1 and ALPHAARG1 are
     * D3DTA_TEXTURE, every other argument is D3DTA_CURRENT.  COLOROP/ALPHAOP
     * stay 0 here and are resolved to MODULATE/SELECTARG1 (stage 0) or DISABLE
     * when the fixed-function descriptor is built.  Leaving the args at 0
     * (D3DTA_DIFFUSE) instead made an app that never touched them modulate by
     * the diffuse colour rather than the texture. */
    for (int st = 0; st < MAX_TEXTURE_STAGES; st++) {
        ctx->texture_stage_states[st][D3DTSS_COLORARG1] = D3D9_TA_TEXTURE; /* 2 */
        ctx->texture_stage_states[st][D3DTSS_ALPHAARG1] = D3D9_TA_TEXTURE; /* 5 */
        ctx->texture_stage_states[st][D3DTSS_COLORARG2] = D3D9_TA_CURRENT; /* 3 */
        ctx->texture_stage_states[st][D3DTSS_ALPHAARG2] = D3D9_TA_CURRENT; /* 6 */
        ctx->texture_stage_states[st][D3DTSS_COLORARG0_INTERNAL] = D3D9_TA_CURRENT;
        ctx->texture_stage_states[st][D3DTSS_ALPHAARG0_INTERNAL] = D3D9_TA_CURRENT;
        ctx->texture_stage_states[st][D3DTSS_RESULTARG_INTERNAL] = D3D9_TA_CURRENT;
    }
    for (int t = 0; t < 512; t++) {
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                ctx->transforms[t].m[i][j] = (i == j) ? 1.0f : 0.0f;
    }
    /* ... and all render states to their defaults (D3DRS_DEFAULT). */
    memset(ctx->render_states, 0, sizeof(ctx->render_states));
    d3d9_seed_default_render_states(ctx);
    /* Re-apply the remaining public non-zero defaults (same as CreateDevice). */
    ctx->render_states[D3DRS_COLORWRITEENABLE] = 0xFu;
    ctx->render_states[D3DRS_COLORWRITEENABLE1] = 0xFu;
    ctx->render_states[D3DRS_COLORWRITEENABLE2] = 0xFu;
    ctx->render_states[D3DRS_COLORWRITEENABLE3] = 0xFu;
    ctx->render_states[D3DRS_CULLMODE] = 3u /* D3DCULL_CCW */;
    hle_d3d9_metal_set_srgb_write((int)(ctx->render_states[D3DRS_SRGBWRITEENABLE] != 0));
    if (ctx->dynamic_ib && hle_d3d9_gpu && hle_d3d9_gpu->destroy_buffer) {
        hle_d3d9_gpu->destroy_buffer(ctx->dynamic_ib);
        ctx->dynamic_ib = NULL;
        ctx->dynamic_ib_size = 0;
    }

    /* Reset selects a new implicit depth-stencil format exactly like
     * CreateDevice; the backend texture and pipelines follow that choice. */
    uint32_t ds_fmt = ctx->pp.EnableAutoDepthStencil
                      ? (ctx->pp.AutoDepthStencilFormat ? ctx->pp.AutoDepthStencilFormat : D3DFMT_D24S8)
                      : D3DFMT_D32F_LOCKABLE;
    if (ctx->pp.EnableAutoDepthStencil &&
        d3d9_caps_check_format(ctx->pp.BackBufferFormat ? ctx->pp.BackBufferFormat : D3DFMT_A8R8G8B8,
                               D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, ds_fmt) != D3D_OK) {
        fprintf(stderr, "[d3d9] Reset: AutoDepthStencilFormat %u unavailable\n", ds_fmt);
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_depth_format)
        hle_d3d9_gpu->set_depth_format(ds_fmt);
    if (ctx->depth_stencil == ctx->implicit_ds && ctx->depth_stencil) {
        uint32_t rel[1] = { ctx->depth_stencil };
        hle_call_guest(MEM32(MEM32(ctx->depth_stencil) + 8u), 1, rel);  /* slot 2 = Release */
        ctx->depth_stencil = 0;
        ctx->implicit_ds = 0;
    }
    if (ctx->pp.EnableAutoDepthStencil)
        ctx->depth_stencil = ctx->implicit_ds =
            create_surface_internal(ctx, ctx->viewport.Width, ctx->viewport.Height, ds_fmt,
                                    D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT);
    {
        const d3d9_depth_format_t *d = d3d9_depth_format_lookup(ds_fmt);
        ctx->ds_has_stencil = ctx->pp.EnableAutoDepthStencil && d && d->stencil_bits != 0u;
    }
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_depth_surface)
        hle_d3d9_gpu->set_depth_surface(NULL);   /* back to the implicit surface */

    if (hle_d3d9_gpu && hle_d3d9_gpu->init_device) {
        hle_d3d9_gpu->init_device(ctx->viewport.Width, ctx->viewport.Height);
        T("Reset: GPU init_device %ux%u\n", ctx->viewport.Width, ctx->viewport.Height);
    }
    /* The implicit back buffer takes the new size and format. The surface
     * object stays the same (programs may keep its pointer across Reset). */
    if (ctx->implicit_rt) {
        resize_surface_internal(ctx->implicit_rt, ctx->viewport.Width, ctx->viewport.Height,
                                ctx->pp.BackBufferFormat ? ctx->pp.BackBufferFormat : D3DFMT_A8R8G8B8);
        ctx->render_target = ctx->implicit_rt;
        if (ctx->swapchain) {
            d3d9_swapchain_ctx_t *sctx = (d3d9_swapchain_ctx_t *)OBJ_CTX(ctx->swapchain);
            if (sctx) sctx->pp = ctx->pp;
        }
    }
    /* Reset leaves no resource bound. */
    for (uint32_t i = 0; i < MAX_SAMPLERS; i++) {
        uint32_t t = ctx->textures[i];
        ctx->textures[i] = 0;
        bind_unref(t);
        if (hle_d3d9_gpu && hle_d3d9_gpu->set_sampler) hle_d3d9_gpu->set_sampler(i, NULL);
    }
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_texture) hle_d3d9_gpu->set_texture(NULL);
    for (uint32_t i = 0; i < MAX_STREAMS; i++) {
        uint32_t vb = ctx->streams[i].vb;
        memset(&ctx->streams[i], 0, sizeof ctx->streams[i]);
        ctx->streams[i].freq = 1u;
        bind_unref(vb);
    }
    { uint32_t ib = ctx->indices; ctx->indices = 0; bind_unref(ib); }
    ctx->vertex_shader = 0;
    ctx->pixel_shader = 0;
    ctx->vertex_decl = 0;
    ctx->fvf = 0;

    /* init_device only resizes the backend-owned backbuffer. The backbuffer
     * surface keeps its own texture, so rebind it or Metal would draw into a
     * different target than GetBackBuffer reports after a Reset. */
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_render_target) {
        d3d9_surface_ctx_t *sc = ctx->render_target ? (d3d9_surface_ctx_t *)OBJ_CTX(ctx->render_target) : NULL;
        if (sc && sc->msaa_samples) hle_d3d9_metal_set_msaa_render_target(sc->gpu_rt);
        else { hle_d3d9_metal_set_msaa_render_target(NULL); hle_d3d9_gpu->set_render_target(sc ? sc->gpu_rt : NULL); }
    }
    T("Reset -> %ux%u format=%u\n", ctx->pp.BackBufferWidth, ctx->pp.BackBufferHeight, ctx->pp.BackBufferFormat);
    ctx->device_state = D3D9_DEVICE_STATE_OK;
    RET(D3D_OK, 2);
}


/* ---- Frame trace (HLE_FRAMETRACE=1) --------------------------------------
 * Logs every rendering call of one whole frame, every 600th frame: render targets, textures, clears, copies,
 * shaders, state and draws, with what each texture/surface really is. */
static int g_ft_on = -1, g_ft_active;
static unsigned g_ft_frame, g_ft_done, g_ft_lines;
static uint32_t g_ft_pending_rt;          /* surface drawn into since the last dump */
static unsigned g_ft_seq, g_ft_draws_in_pass;
#define FT_TEX_MAX 256
static uint32_t ft_tex_seen[FT_TEX_MAX];
static unsigned ft_tex_n;
static void ft_flush_pass(void);
static int ft_enabled(void) {
    if (g_ft_on < 0) { const char *e = getenv("HLE_FRAMETRACE"); g_ft_on = e && *e == '1'; }
    return g_ft_on;
}
void hle_d3d9_ft_frame_end(void) {
    if (!ft_enabled()) return;
    if (g_ft_active) { ft_flush_pass(); fprintf(stderr, "[ft] ===== end of traced frame %u =====\n", g_ft_frame); g_ft_active = 0; g_ft_done++; }
    g_ft_frame++;
    /* Touching ~/Library/Caches/pcrecomp/frametrace.now traces the next
     * frame at once (the file is removed), besides every 600th frame. */
    static char trig[512];
    if (!trig[0]) { const char *h = getenv("HOME"); snprintf(trig, sizeof trig, "%s/Library/Caches/pcrecomp/frametrace.now", h ? h : "/tmp"); }
    int now = access(trig, F_OK) == 0;
    if (now) unlink(trig);
    if (now || (g_ft_frame >= 600 && g_ft_frame % 600 == 0)) {
        g_ft_active = 1; g_ft_lines = 0; g_ft_seq = 0; g_ft_pending_rt = 0; g_ft_draws_in_pass = 0;
        ft_tex_n = 0;
        fprintf(stderr, "[ft] ===== begin traced frame %u =====\n", g_ft_frame);
    }
}
#define FT(...) do { if (g_ft_active && g_ft_lines++ < 60000) fprintf(stderr, "[ft] " __VA_ARGS__); } while (0)
/* In a traced frame, the render target's pixels after each pass are saved as
 * PPM files in ~/Library/Caches/pcrecomp/ftdump/, so the pass that turns the
 * picture black can be seen. Small quads are the post-processing passes. */
static void ft_dump(const char *tag, uint32_t surf) {
    if (!g_ft_active || !surf || g_ft_seq >= 150) return;
    d3d9_surface_ctx_t *c = (d3d9_surface_ctx_t *)OBJ_CTX(surf);
    if (!c || !c->gpu_rt || !hle_d3d9_gpu || !hle_d3d9_gpu->read_render_target) return;
    uint32_t w = c->desc.Width, h = c->desc.Height;
    if (!w || !h || w > 4096 || h > 4096 || (c->desc.Format != 21 && c->desc.Format != 22)) return;
    uint8_t *px = (uint8_t *)malloc((size_t)w * h * 4u);
    if (!px) return;
    if (hle_d3d9_gpu->read_render_target(c->gpu_rt, 0, 0, w, h, px, w * 4u) == 0) {
        uint64_t sum = 0, nz = 0, asum = 0;
        for (size_t i = 0; i < (size_t)w * h; i++) {
            const uint8_t *q = px + 4 * i;
            sum += q[0] + q[1] + q[2]; asum += q[3];
            if (q[0] > 8 || q[1] > 8 || q[2] > 8) nz++;
        }
        char fn[600];
        const char *home = getenv("HOME");
        snprintf(fn, sizeof fn, "%s/Library/Caches/pcrecomp/ftdump", home ? home : "/tmp");
        mkdir(fn, 0755);
        snprintf(fn, sizeof fn, "%s/Library/Caches/pcrecomp/ftdump/f%06u_%03u_%s_%ux%u.ppm", home ? home : "/tmp",
                 g_ft_frame, g_ft_seq, tag, w, h);
        FILE *f = fopen(fn, "wb");
        if (f) {
            fprintf(f, "P6\n%u %u\n255\n", w, h);
            for (size_t i = 0; i < (size_t)w * h; i++) { uint8_t o[3] = { px[4*i+2], px[4*i+1], px[4*i] }; fwrite(o, 1, 3, f); }
            fclose(f);
        }
        FT("DUMP %03u %s surf 0x%x %ux%u: %.1f%% not black, mean rgb %.1f, mean alpha %.1f\n", g_ft_seq, tag, surf, w, h,
           100.0 * (double)nz / ((double)w * h), (double)sum / (3.0 * w * h), (double)asum / ((double)w * h));
        g_ft_seq++;
    }
    free(px);
}
static void ft_flush_pass(void) {
    if (g_ft_pending_rt) { char tag[24]; snprintf(tag, sizeof tag, "pass%u", g_ft_draws_in_pass); ft_dump(tag, g_ft_pending_rt); }
    g_ft_pending_rt = 0; g_ft_draws_in_pass = 0;
}
/* Before a draw: after every single quad, and when the target changes. */
static void ft_before_draw(uint32_t surf, int is_quad) {
    if (!g_ft_active) return;
    if (g_ft_pending_rt && (is_quad || g_ft_pending_rt != surf)) ft_flush_pass();
    g_ft_pending_rt = surf; g_ft_draws_in_pass++;
}
static const char *ft_obj(uint32_t o, char *buf, size_t n);

/* Which sampler registers a translated pixel shader actually declares. The
 * translator spells every declaration as "[[texture(N)]]" in the MSL it keeps
 * on the shader context, so the mask can be read without touching d3d9_shader.c. */
static uint32_t ft_ps_sampler_mask(const d3d9_device_ctx_t *ctx) {
    if (!ctx || !ctx->pixel_shader) return 0;
    d3d9_shader_ctx_t *ps = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->pixel_shader);
    if (!ps || !ps->msl) return 0;
    uint32_t mask = 0;
    const char *s = ps->msl;
    while ((s = strstr(s, "[[texture(")) != NULL) {
        s += 10;
        unsigned long n = strtoul(s, NULL, 10);
        if (n < 16) mask |= 1u << n;
    }
    return mask;
}
/* Log what the draw really sees: declared samplers and every guest stage's
 * texture. A sampler reading a stage the guest never set can then be told
 * apart from a wrong texture on a stage that was set. */
static void ft_draw_state(const d3d9_device_ctx_t *ctx) {
    if (!g_ft_active || !ctx) return;
    char b[256];
    FT("DRAWSTATE ps 0x%x samp 0x%04x\n", ctx->pixel_shader, ft_ps_sampler_mask(ctx));
    d3d9_vb_ctx_t *vbc = ctx->streams[0].vb ? (d3d9_vb_ctx_t *)OBJ_CTX(ctx->streams[0].vb) : NULL;
    d3d9_ib_ctx_t *ibc = ctx->indices ? (d3d9_ib_ctx_t *)OBJ_CTX(ctx->indices) : NULL;
    FT("  VB0 vb=0x%x off=%u stride=%u size=%u decl=0x%x FVF=0x%x IB=0x%x fmt=%u size=%u\n",
       ctx->streams[0].vb, ctx->streams[0].offset, ctx->streams[0].stride,
       vbc ? vbc->desc.Size : 0, ctx->vertex_decl, ctx->fvf,
       ctx->indices, ibc ? ibc->desc.Format : 0, ibc ? ibc->desc.Size : 0);
    for (unsigned i = 0; i < 16; i++) {
        if (!ctx->textures[i]) continue;
        FT("  stage %u = %s\n", i, ft_obj(ctx->textures[i], b, sizeof b));
    }
}

/* Dump level 0 of a guest texture once per traced frame, decoded with the
 * documented D3D9 format rules, so a blotchy pattern in a pass image can be
 * traced back to the texture that supplies it. */
static void ft_dump_texture(uint32_t tex) {
    if (!g_ft_active || !tex || ft_tex_n >= FT_TEX_MAX) return;
    /* Only 2D textures share d3d9_texture_ctx_t; cube/volume objects do not. */
    const char *cls = hle_name(MEM32(MEM32(tex)));
    if (!cls || strncmp(cls, "IDirect3DTexture9", 17)) return;
    for (unsigned i = 0; i < ft_tex_n; i++) if (ft_tex_seen[i] == tex) return;
    ft_tex_seen[ft_tex_n++] = tex;
    d3d9_texture_ctx_t *t = (d3d9_texture_ctx_t *)OBJ_CTX(tex);
    if (!t || !t->surfaces || !t->width || !t->height || t->width > 1024 || t->height > 1024) return;
    d3d9_surface_ctx_t *s = (d3d9_surface_ctx_t *)OBJ_CTX(t->surfaces[0]);
    if (!s || !s->pixels) return;
    uint32_t w = t->width, h = t->height;
    uint8_t *bgra = (uint8_t *)malloc((size_t)w * h * 4u);
    if (!bgra) return;
    if (d3d9_format_to_bgra8(t->format, s->pixels, s->pitch, w, h, bgra, w * 4u) == 0) {
        const char *home = getenv("HOME");
        char fn[600];
        snprintf(fn, sizeof fn, "%s/Library/Caches/pcrecomp/ftdump", home ? home : "/tmp");
        mkdir(fn, 0755);
        snprintf(fn, sizeof fn, "%s/Library/Caches/pcrecomp/ftdump/f%06u_tex%08x_%ux%u.ppm",
                 home ? home : "/tmp", g_ft_frame, tex, w, h);
        FILE *f = fopen(fn, "wb");
        if (f) {
            fprintf(f, "P6\n%u %u\n255\n", w, h);
            for (size_t i = 0; i < (size_t)w * h; i++) {
                uint8_t o[3] = { bgra[4*i+2], bgra[4*i+1], bgra[4*i] };
                fwrite(o, 1, 3, f);
            }
            fclose(f);
            FT("TEXDUMP tex 0x%x fmt %u %ux%u\n", tex, t->format, w, h);
        }
    }
    free(bgra);
}
static const char *ft_obj(uint32_t o, char *buf, size_t n) {
    if (!o) { snprintf(buf, n, "NULL"); return buf; }
    const char *cls = hle_name(MEM32(MEM32(o)));
    if (!cls) cls = "?";
    if (!strncmp(cls, "IDirect3DTexture9", 17)) {
        d3d9_texture_ctx_t *t = (d3d9_texture_ctx_t *)OBJ_CTX(o);
        snprintf(buf, n, "tex 0x%x %ux%u fmt %u usage 0x%x lv %u gpu %p", o, t ? t->width : 0, t ? t->height : 0,
                 t ? t->format : 0, t ? t->usage : 0, t ? t->levels : 0, t ? t->gpu_tex : NULL);
    } else if (!strncmp(cls, "IDirect3DSurface9", 17)) {
        d3d9_surface_ctx_t *c = (d3d9_surface_ctx_t *)OBJ_CTX(o);
        snprintf(buf, n, "surf 0x%x %ux%u fmt %u usage 0x%x gpu_rt %p parent_gpu %p lv %u", o,
                 c ? c->desc.Width : 0, c ? c->desc.Height : 0, c ? c->desc.Format : 0, c ? c->desc.Usage : 0,
                 c ? c->gpu_rt : NULL, (c && c->parent_tex) ? ((d3d9_texture_ctx_t *)c->parent_tex)->gpu_tex : NULL,
                 c ? c->level : 0);
    } else {
        const char *q = strstr(cls, "::");
        snprintf(buf, n, "%.*s 0x%x", q ? (int)(q - cls) : 24, cls, o);
    }
    return buf;
}

void hle_wake_message_loop(void);   /* user32.c */
void dev9_Present(void) {
    hle_wake_message_loop();   /* user32.c: the game renders when its message loop runs */
    {
        static struct timespec last;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (last.tv_sec) {
            double ms = (now.tv_sec - last.tv_sec) * 1000.0 + (now.tv_nsec - last.tv_nsec) / 1e6;
            uint64_t copies = 0;
            uint64_t bytes = hle_d3d9_metal_buffer_stats(&copies);
            uint64_t tu = 0, tb = 0;
            hle_d3d9_metal_upload_stats(&tu, &tb);
            if (getenv("HLE_PERF_SPLIT") && getenv("HLE_PERF_SPLIT")[0] == '1')
                fprintf(stderr, "[perf] frame ms %.2f (%.1f fps), buffer copies %llu bytes %llu tex %llu/%llu\n",
                   ms, ms > 0 ? 1000.0 / ms : 0.0,
                   (unsigned long long)copies, (unsigned long long)bytes,
                   (unsigned long long)tu, (unsigned long long)tb);
            else
                fprintf(stderr, "[perf] frame ms %.2f (%.1f fps), buffer copies %llu bytes %llu\n",
                   ms, ms > 0 ? 1000.0 / ms : 0.0,
                   (unsigned long long)copies, (unsigned long long)bytes);
        }
        last = now;
    }
    FT("Present\n");
    hle_d3d9_ft_frame_end();
    /* (this, pSrcRect, pDstRect, hDestWindowOverride, pDirtyRegion)
     * Public D3D9: pSrcRect/pDstRect are RECT {left,top,right,bottom}; NULL
     * means the whole backbuffer / the whole client area. */
    uint32_t pSrc = A32(1), pDst = A32(2), hOverride = A32(3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(A32(0));
    if (ctx && ctx->device_state != D3D9_DEVICE_STATE_OK) {
        /* A lost or not-reset device fails presenting until it is reset back
         * to the operational state (public D3D9: Present -> D3DERR_DEVICELOST). */
        FAIL_RET(D3DERR_DEVICELOST, 5);
    }
    {
        int32_t src[4] = { 0, 0, 0, 0 }, dst[4] = { 0, 0, 0, 0 };
        if (pSrc) memcpy(src, hle_ptr(pSrc), sizeof src);
        if (pDst) memcpy(dst, hle_ptr(pDst), sizeof dst);
        uint32_t fullscreen = ctx ? (ctx->pp.Windowed ? 0u : 1u) : 0u;
        hle_d3d9_metal_set_present_params(src, dst, fullscreen);
        (void)hOverride;
    }
    if (ctx) {
        int wait = ctx->pp.PresentationInterval != D3DPRESENT_INTERVAL_IMMEDIATE;
        if (hle_d3d9_gpu && hle_d3d9_gpu->set_vsync)
            hle_d3d9_gpu->set_vsync(wait);
        /* Same schedule with or without a window: headless tests must not
         * render unboundedly fast either. */
        d3d9_vsync_wait(&ctx->vsync_next_ns, ctx->vsync_period_ns);
    }
    if (hle_d3d9_gpu && hle_d3d9_gpu->present) {
        hle_d3d9_gpu->present();
    }
    RET(D3D_OK, 5);
}

void dev9_GetBackBuffer(void) {
    /* (this, iSwapChain, iBackBuffer, Type, ppBackBuffer) */
    uint32_t self = A32(0);
    uint32_t iSwap = A32(1);
    uint32_t iBack = A32(2);
    uint32_t type = A32(3);
    uint32_t ppBack = A32(4);
    if (!ppBack) FAIL_RET(D3DERR_INVALIDCALL, 5);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx) FAIL_RET(D3DERR_INVALIDCALL, 5);
    uint32_t total = 1 + ctx->num_extra;
    if (iSwap >= total) {
        MEM32(ppBack) = 0;
        FAIL_RET(D3DERR_INVALIDCALL, 5);
    }
    uint32_t sc = get_swapchain_ptr(ctx, iSwap);
    ensure_swapchain_defaults(ctx, sc);
    d3d9_swapchain_ctx_t *sctx = sc ? (d3d9_swapchain_ctx_t *)OBJ_CTX(sc) : NULL;
    /* Public D3D9: iBackBuffer must index a back buffer of this swap chain
     * (0 .. BackBufferCount-1) and Type must be D3DBACKBUFFER_TYPE_MONO for a
     * non-stereo chain. The HLE only provides a single mono back buffer. */
    const D3DPRESENT_PARAMETERS *pp = (sctx && sctx->pp.BackBufferWidth) ? &sctx->pp : &ctx->pp;
    uint32_t count = pp->BackBufferCount ? pp->BackBufferCount : 1u;
    if (iBack >= count || type != D3DBACKBUFFER_TYPE_MONO) {
        MEM32(ppBack) = 0;
        fprintf(stderr, "[d3d9] GetBackBuffer: unsupported iBackBuffer=%u (count %u) / Type=%u\n",
                iBack, count, type);
        FAIL_RET(D3DERR_INVALIDCALL, 5);
    }
    uint32_t bb = (sctx && sctx->backbuffer) ? sctx->backbuffer
                : (iSwap == 0 ? ctx->render_target : 0);
    MEM32(ppBack) = bb;
    if (bb) MEM32(bb + 4)++;
    RET(D3D_OK, 5);
}

void dev9_GetRasterStatus(void) {
    uint32_t self = A32(0);
    uint32_t iSwap = A32(1);
    uint32_t pRaster = A32(2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint32_t total = ctx ? (1 + ctx->num_extra) : 1;
    if (iSwap >= total) {
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (pRaster) {
        /* The same presentation schedule as Present(): near the next present
         * we are in the vertical blank, otherwise we are scanning. */
        uint64_t period = ctx ? ctx->vsync_period_ns : 0u;
        uint64_t next = ctx ? ctx->vsync_next_ns : 0u;
        MEM32(pRaster) = d3d9_vsync_in_vblank(next, period);
        MEM32(pRaster + 4) = period ? (uint32_t)((d3d9_vsync_now_ns() % period) * 480u / period) : 0u;
    }
    RET(D3D_OK, 3);
}

void dev9_SetDialogBoxMode(void) {
    fprintf(stderr, "[d3d9] IDirect3DDevice9::SetDialogBoxMode: not implemented\n");
    FAIL_RET(D3DERR_NOTAVAILABLE, 2);
}
void dev9_SetGammaRamp(void) {
    /* (this, iSwapChain, Flags, pRamp) - public d3d9.h. */
    uint32_t self = A32(0), swap = A32(1), flags = A32(2), pRamp = A32(3);
    d3d9_device_ctx_t *ctx0 = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint32_t total = ctx0 ? (1 + ctx0->num_extra) : 1;
    if (!pRamp || swap >= total) {
        fprintf(stderr, "[d3d9] SetGammaRamp: invalid ramp/swap chain (%u, %u)\n", swap, pRamp);
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }
    /* D3DSGR_NO_CALIBRATION / D3DSGR_CALIBRATE are the only public flags.
     * No gamma calibrator exists here, so CALIBRATE transfers the supplied
     * ramp unchanged, exactly as the public docs specify for that case.
     * The ramp is applied by the GPU backend at Present; the process display
     * gamma is never touched. */
    if (flags > D3DSGR_CALIBRATE) {
        fprintf(stderr, "[d3d9] SetGammaRamp: unsupported flags 0x%x\n", flags);
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint8_t *ramp_dst = ctx->gamma_ramp;
    d3d9_swapchain_ctx_t *sctx = NULL;
    if (swap == 0) {
        memcpy(ctx->gamma_ramp, hle_ptr(pRamp), sizeof ctx->gamma_ramp);
    } else {
        uint32_t sc = get_swapchain_ptr(ctx, swap);
        ensure_swapchain_defaults(ctx, sc);
        sctx = sc ? (d3d9_swapchain_ctx_t *)OBJ_CTX(sc) : NULL;
        if (sctx) { memcpy(sctx->gamma_ramp, hle_ptr(pRamp), sizeof sctx->gamma_ramp); ramp_dst = sctx->gamma_ramp; }
    }
    /* Public D3DGAMMARAMP is planar: red[256], green[256], blue[256]. The
     * backend LUT is interleaved RGB per index, so deinterleave here. */
    uint16_t aligned[256][3], raw[768];
    memcpy(raw, ramp_dst, sizeof raw);
    for (unsigned i = 0; i < 256; i++) {
        aligned[i][0] = raw[i];         /* red */
        aligned[i][1] = raw[256 + i];   /* green */
        aligned[i][2] = raw[512 + i];   /* blue */
    }
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_gamma_ramp)
        hle_d3d9_gpu->set_gamma_ramp(aligned);
    else {
        fprintf(stderr, "[d3d9] SetGammaRamp: no GPU backend, ramp cannot be applied\n");
        FAIL_RET(D3DERR_NOTAVAILABLE, 4);
    }
    RET(D3D_OK, 4);
}
void dev9_GetGammaRamp(void) {
    /* (this, iSwapChain, pRamp) - public d3d9.h. */
    uint32_t self = A32(0), swap = A32(1), pRamp = A32(2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint32_t total = ctx ? (1 + ctx->num_extra) : 1;
    if (!pRamp || swap >= total) {
        fprintf(stderr, "[d3d9] GetGammaRamp: invalid ramp/swap chain (%u, %u)\n", swap, pRamp);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (swap == 0) {
        memcpy(hle_ptr(pRamp), ctx->gamma_ramp, sizeof ctx->gamma_ramp);
    } else {
        uint32_t sc = get_swapchain_ptr(ctx, swap);
        ensure_swapchain_defaults(ctx, sc);
        d3d9_swapchain_ctx_t *sctx = sc ? (d3d9_swapchain_ctx_t *)OBJ_CTX(sc) : NULL;
        if (sctx) memcpy(hle_ptr(pRamp), sctx->gamma_ramp, sizeof sctx->gamma_ramp);
        else memset(hle_ptr(pRamp), 0, D3D9_GAMMARAMP_BYTES);
    }
    RET(D3D_OK, 3);
}

void dev9_CreateTexture(void);
void dev9_CreateVolumeTexture(void);
void dev9_CreateCubeTexture(void);
void dev9_CreateVertexBuffer(void);
void dev9_CreateIndexBuffer(void);
void dev9_CreateRenderTarget(void);
void dev9_CreateDepthStencilSurface(void);
void dev9_UpdateSurface(void) {
    { char b1[256], b2[256]; FT("UpdateSurface %s -> %s\n", ft_obj(A32(1), b1, sizeof b1), ft_obj(A32(3), b2, sizeof b2)); }
    /* (this, pSourceSurface, pSourceRect, pDestinationSurface, pDestPoint) */
    uint32_t self = A32(0);
    uint32_t pSrc = A32(1);
    uint32_t pSrcRect = A32(2);
    uint32_t pDst = A32(3);
    uint32_t pDestPoint = A32(4);
    (void)self;
    if (!pSrc || !pDst) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: NULL source (%u) or dest (%u)\n", pSrc, pDst);
        FAIL_RET(D3DERR_INVALIDCALL, 5);
    }
    d3d9_surface_ctx_t *sc = (d3d9_surface_ctx_t *)OBJ_CTX(pSrc);
    d3d9_surface_ctx_t *dc = (d3d9_surface_ctx_t *)OBJ_CTX(pDst);
    if (!sc || !dc) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: invalid surface context\n");
        FAIL_RET(D3DERR_INVALIDCALL, 5);
    }
    /* Public D3D9: source must be SYSTEMMEM; destination may be DEFAULT,
     * MANAGED or SCRATCH (a system-memory copy). */
    if (sc->desc.Pool != D3DPOOL_SYSTEMMEM ||
        (dc->desc.Pool != D3DPOOL_DEFAULT && dc->desc.Pool != D3DPOOL_MANAGED &&
         dc->desc.Pool != D3DPOOL_SCRATCH)) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: invalid pool (src %u must be SYSTEMMEM 2, dst %u must be DEFAULT/MANAGED/SCRATCH)\n",
                sc->desc.Pool, dc->desc.Pool);
        FAIL_RET(D3DERR_INVALIDCALL, 5);
    }
    if (sc->desc.Format != dc->desc.Format) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: format mismatch (%u != %u)\n",
                sc->desc.Format, dc->desc.Format);
        FAIL_RET(D3DERR_INVALIDCALL, 5);
    }

    int32_t sx1 = 0, sy1 = 0, sx2 = sc->desc.Width, sy2 = sc->desc.Height;
    if (pSrcRect) {
        int32_t *r = (int32_t *)hle_ptr(pSrcRect);
        sx1 = r[0]; sy1 = r[1]; sx2 = r[2]; sy2 = r[3];
    }
    int32_t dx = 0, dy = 0;
    if (pDestPoint) {
        int32_t *pt = (int32_t *)hle_ptr(pDestPoint);
        dx = pt[0]; dy = pt[1];
    }

    if (sx1 < 0 || sy1 < 0 || sx2 > (int32_t)sc->desc.Width || sy2 > (int32_t)sc->desc.Height ||
        sx2 <= sx1 || sy2 <= sy1 ||
        dx < 0 || dy < 0 ||
        (dx + (sx2 - sx1)) > (int32_t)dc->desc.Width ||
        (dy + (sy2 - sy1)) > (int32_t)dc->desc.Height) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: rect/point out of bounds\n");
        FAIL_RET(D3DERR_INVALIDCALL, 5);
    }

    uint32_t copy_w = sx2 - sx1;
    uint32_t copy_h = sy2 - sy1;
    uint32_t bpp = format_bpp(sc->desc.Format);

    /* If destination has a GPU render target, sync GPU pixels to CPU dc->pixels first */
    if (dc->gpu_rt && dc->pixels && hle_d3d9_gpu && hle_d3d9_gpu->read_render_target) {
        hle_d3d9_gpu->read_render_target(dc->gpu_rt, 0, 0, dc->desc.Width, dc->desc.Height, dc->pixels, dc->pitch);
    }

    if (sc->pixels && dc->pixels) {
        uint32_t row_bytes = copy_w * bpp;
        for (uint32_t y = 0; y < copy_h; y++) {
            uint8_t *src_row = sc->pixels + (sy1 + y) * sc->pitch + sx1 * bpp;
            uint8_t *dst_row = dc->pixels + (dy + y) * dc->pitch + dx * bpp;
            memcpy(dst_row, src_row, row_bytes);
        }
    }

    /* Upload to GPU if dest has GPU texture or GPU render target */
    if (dc->pixels && hle_d3d9_gpu) {
        if (dc->parent_tex && hle_d3d9_gpu->upload_texture) {
            d3d9_texture_ctx_t *pt = (d3d9_texture_ctx_t *)dc->parent_tex;
            if (pt->gpu_tex) {
                uint32_t w = dc->desc.Width ? dc->desc.Width : 1;
                uint32_t h = dc->desc.Height ? dc->desc.Height : 1;
                void *bgra = hle_alloc(w * 4u * h);
                if (!bgra) {
                    fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: out of memory allocating conversion buffer\n");
                    FAIL_RET(D3DERR_OUTOFVIDEOMEMORY, 5);
                }
                if (d3d9_format_to_bgra8(dc->desc.Format, dc->pixels, dc->pitch, w, h, bgra, w * 4u) != 0) {
                    fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: format %u cannot be converted to BGRA8 for GPU upload\n", dc->desc.Format);
                    hle_free(bgra);
                    FAIL_RET(D3DERR_INVALIDCALL, 5);
                }
                hle_d3d9_gpu->upload_texture(pt->gpu_tex, 0, dc->level, bgra, w * 4u);
                hle_free(bgra);
            }
        } else if (dc->gpu_rt && hle_d3d9_gpu->upload_texture) {
            uint32_t w = dc->desc.Width ? dc->desc.Width : 1;
            uint32_t h = dc->desc.Height ? dc->desc.Height : 1;
            void *bgra = hle_alloc(w * 4u * h);
            if (!bgra) {
                fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: out of memory allocating conversion buffer\n");
                FAIL_RET(D3DERR_OUTOFVIDEOMEMORY, 5);
            }
            if (d3d9_format_to_bgra8(dc->desc.Format, dc->pixels, dc->pitch, w, h, bgra, w * 4u) != 0) {
                fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateSurface: format %u cannot be converted to BGRA8 for GPU upload\n", dc->desc.Format);
                hle_free(bgra);
                FAIL_RET(D3DERR_INVALIDCALL, 5);
            }
            hle_d3d9_gpu->upload_texture(dc->gpu_rt, 0, 0, bgra, w * 4u);
            hle_free(bgra);
        }
    }

    RET(D3D_OK, 5);
}
/* UpdateTexture requires matching texture types. The three context structs
 * have different layouts, so casting a cube/volume object to the 2D context
 * would read unrelated fields and report a false OK. Public D3D9 docs:
 * UpdateTexture copies a source texture into a destination of the same type,
 * format and dimensions. */
enum d3d9_update_kind { UPD_NONE = 0, UPD_2D, UPD_CUBE, UPD_VOLUME };
static enum d3d9_update_kind update_kind(uint32_t o) {
    if (!o) return UPD_NONE;
    uint32_t vt = MEM32(o);
    if (vt == g_vt_tex9) return UPD_2D;
    if (vt == g_vt_cubetex9) return UPD_CUBE;
    if (vt == g_vt_volumetex9) return UPD_VOLUME;
    return UPD_NONE;
}

static int update_is_bc(uint32_t fmt) {
    return fmt == D3DFMT_DXT1 || fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3 ||
           fmt == D3DFMT_DXT4 || fmt == D3DFMT_DXT5;
}

static void update_copy_rows(d3d9_surface_ctx_t *s, d3d9_surface_ctx_t *d) {
    if (!s->pixels || !d->pixels) return;
    uint32_t h = s->desc.Height < d->desc.Height ? s->desc.Height : d->desc.Height;
    uint32_t pitch = s->pitch < d->pitch ? s->pitch : d->pitch;
    for (uint32_t y = 0; y < h; y++) {
        memcpy(d->pixels + y * d->pitch, s->pixels + y * s->pitch, pitch);
    }
}

/* Partial copy for a dirty rect (Left,Top,Right,Bottom, exclusive).
 * Only for uncompressed formats; BC formats fall back to full copy. */
static void update_copy_rect(d3d9_surface_ctx_t *s, d3d9_surface_ctx_t *d,
                             int32_t l, int32_t t, int32_t r, int32_t b,
                             uint32_t bpp) {
    if (!s->pixels || !d->pixels || !bpp) return;
    if (l < 0) l = 0; if (t < 0) t = 0;
    if (r > (int32_t)s->desc.Width) r = s->desc.Width;
    if (b > (int32_t)s->desc.Height) b = s->desc.Height;
    if (r > (int32_t)d->desc.Width) r = d->desc.Width;
    if (b > (int32_t)d->desc.Height) b = d->desc.Height;
    if (r <= l || b <= t) return;
    uint32_t row_bytes = (uint32_t)(r - l) * bpp;
    for (int32_t y = t; y < b; y++) {
        memcpy(d->pixels + y * d->pitch + l * bpp,
               s->pixels + y * s->pitch + l * bpp, row_bytes);
    }
}

static void update_upload_surface(void *gpu_tex, uint32_t fmt, int face,
                                  int level, d3d9_surface_ctx_t *d) {
    if (!gpu_tex || !d->pixels || !hle_d3d9_gpu || !hle_d3d9_gpu->upload_texture) return;
    uint32_t w = d->desc.Width ? d->desc.Width : 1;
    uint32_t h = d->desc.Height ? d->desc.Height : 1;
    if (update_is_bc(fmt)) {
        hle_d3d9_gpu->upload_texture(gpu_tex, face, level, d->pixels, d->pitch);
    } else {
        void *bgra = hle_alloc(w * 4u * h);
        if (bgra) {
            if (d3d9_format_to_bgra8(fmt, d->pixels, d->pitch, w, h, bgra, w * 4u) == 0)
                hle_d3d9_gpu->upload_texture(gpu_tex, face, level, bgra, w * 4u);
            hle_free(bgra);
        }
    }
}

void dev9_UpdateTexture(void) {
    { char b1[256], b2[256]; FT("UpdateTexture %s -> %s\n", ft_obj(A32(1), b1, sizeof b1), ft_obj(A32(2), b2, sizeof b2)); }
    /* (this, pSourceTexture, pDestTexture) */
    uint32_t self = A32(0);
    uint32_t pSrc = A32(1);
    uint32_t pDst = A32(2);
    (void)self;
    if (!pSrc || !pDst) FAIL_RET(D3DERR_INVALIDCALL, 3);
    enum d3d9_update_kind kind = update_kind(pSrc);
    if (kind == UPD_NONE || kind != update_kind(pDst)) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::UpdateTexture: source/dest type mismatch or unknown object\n");
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }

    if (kind == UPD_2D) {
        d3d9_texture_ctx_t *src_ctx = (d3d9_texture_ctx_t *)OBJ_CTX(pSrc);
        d3d9_texture_ctx_t *dst_ctx = (d3d9_texture_ctx_t *)OBJ_CTX(pDst);
        if (!src_ctx || !dst_ctx || src_ctx->format != dst_ctx->format) FAIL_RET(D3DERR_INVALIDCALL, 3);
        uint32_t copy_levels = src_ctx->levels < dst_ctx->levels ? src_ctx->levels : dst_ctx->levels;
        uint32_t bpp = format_bpp(src_ctx->format);
        int is_bc = update_is_bc(src_ctx->format);
        for (uint32_t i = 0; i < copy_levels; i++) {
            uint32_t a = src_ctx->surfaces ? src_ctx->surfaces[i] : 0;
            uint32_t b = dst_ctx->surfaces ? dst_ctx->surfaces[i] : 0;
            if (!a || !b) continue;
            d3d9_surface_ctx_t *sc = (d3d9_surface_ctx_t *)OBJ_CTX(a);
            d3d9_surface_ctx_t *dc = (d3d9_surface_ctx_t *)OBJ_CTX(b);
            if (!sc || !dc) continue;
            /* Dirty-region copy for level 0: only the unioned AddDirtyRect
             * area is transferred (uncompressed formats). Other levels and
             * BC formats copy fully, which is still correct. */
            if (i == 0 && src_ctx->has_dirty[0] && !is_bc) {
                update_copy_rect(sc, dc,
                                 src_ctx->dirty_rect[0][0], src_ctx->dirty_rect[0][1],
                                 src_ctx->dirty_rect[0][2], src_ctx->dirty_rect[0][3], bpp);
            } else {
                update_copy_rows(sc, dc);
            }
            update_upload_surface(dst_ctx->gpu_tex, dst_ctx->format, 0, (int)i, dc);
        }
        /* Dirty regions are consumed by UpdateTexture. */
        for (uint32_t i = 0; i < 16; i++) src_ctx->has_dirty[i] = 0;
        RET(D3D_OK, 3);
    }

    if (kind == UPD_CUBE) {
        d3d9_cubetexture_ctx_t *src_ctx = (d3d9_cubetexture_ctx_t *)OBJ_CTX(pSrc);
        d3d9_cubetexture_ctx_t *dst_ctx = (d3d9_cubetexture_ctx_t *)OBJ_CTX(pDst);
        if (!src_ctx || !dst_ctx || src_ctx->format != dst_ctx->format ||
            src_ctx->edge_length != dst_ctx->edge_length) FAIL_RET(D3DERR_INVALIDCALL, 3);
        uint32_t copy_levels = src_ctx->levels < dst_ctx->levels ? src_ctx->levels : dst_ctx->levels;
        for (int f = 0; f < 6; f++) {
            for (uint32_t i = 0; i < copy_levels; i++) {
                uint32_t a = src_ctx->surfaces[f][i], b = dst_ctx->surfaces[f][i];
                if (!a || !b) continue;
                d3d9_surface_ctx_t *sc = (d3d9_surface_ctx_t *)OBJ_CTX(a);
                d3d9_surface_ctx_t *dc = (d3d9_surface_ctx_t *)OBJ_CTX(b);
                if (!sc || !dc) continue;
                update_copy_rows(sc, dc);
                update_upload_surface(dst_ctx->gpu_tex, dst_ctx->format, f, (int)i, dc);
            }
        }
        RET(D3D_OK, 3);
    }

    /* Volume textures: copy each mip level slice by slice. */
    {
        d3d9_volumetexture_ctx_t *src_ctx = (d3d9_volumetexture_ctx_t *)OBJ_CTX(pSrc);
        d3d9_volumetexture_ctx_t *dst_ctx = (d3d9_volumetexture_ctx_t *)OBJ_CTX(pDst);
        if (!src_ctx || !dst_ctx || src_ctx->format != dst_ctx->format ||
            src_ctx->width != dst_ctx->width || src_ctx->height != dst_ctx->height ||
            src_ctx->depth != dst_ctx->depth) FAIL_RET(D3DERR_INVALIDCALL, 3);
        uint32_t copy_levels = src_ctx->levels < dst_ctx->levels ? src_ctx->levels : dst_ctx->levels;
        for (uint32_t i = 0; i < copy_levels; i++) {
            uint32_t a = src_ctx->volumes ? src_ctx->volumes[i] : 0;
            uint32_t b = dst_ctx->volumes ? dst_ctx->volumes[i] : 0;
            if (!a || !b) continue;
            d3d9_volume_ctx_t *sv = (d3d9_volume_ctx_t *)OBJ_CTX(a);
            d3d9_volume_ctx_t *dv = (d3d9_volume_ctx_t *)OBJ_CTX(b);
            if (!sv || !dv || !sv->pixels || !dv->pixels) continue;
            uint32_t rows = sv->desc.Height < dv->desc.Height ? sv->desc.Height : dv->desc.Height;
            uint32_t slices = sv->desc.Depth < dv->desc.Depth ? sv->desc.Depth : dv->desc.Depth;
            uint32_t pitch = sv->row_pitch < dv->row_pitch ? sv->row_pitch : dv->row_pitch;
            for (uint32_t z = 0; z < slices; z++) {
                for (uint32_t y = 0; y < rows; y++) {
                    memcpy(dv->pixels + z * dv->slice_pitch + y * dv->row_pitch,
                           sv->pixels + z * sv->slice_pitch + y * sv->row_pitch, pitch);
                }
            }
            if (dst_ctx->gpu_tex && hle_d3d9_gpu && hle_d3d9_gpu->upload_volume_texture) {
                hle_d3d9_gpu->upload_volume_texture(dst_ctx->gpu_tex, (int)i, dv->pixels,
                                                     dv->row_pitch, dv->slice_pitch);
            }
        }
        RET(D3D_OK, 3);
    }
}

void dev9_GetRenderTargetData(void) {
    { char b1[256], b2[256]; FT("GetRenderTargetData %s -> %s\n", ft_obj(A32(1), b1, sizeof b1), ft_obj(A32(2), b2, sizeof b2)); }
    /* (this, pRenderTarget, pDestSurface) */
    uint32_t self = A32(0);
    uint32_t pRT = A32(1);
    uint32_t pDest = A32(2);
    (void)self;
    if (!pRT || !pDest) {
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    d3d9_surface_ctx_t *rt_ctx = (d3d9_surface_ctx_t *)OBJ_CTX(pRT);
    d3d9_surface_ctx_t *dst_ctx = (d3d9_surface_ctx_t *)OBJ_CTX(pDest);
    if (!rt_ctx || !dst_ctx) {
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    /* Public D3D9: the destination must be a SYSTEMMEM surface, the source
     * must be a render-target surface. */
    if (dst_ctx->desc.Pool != D3DPOOL_SYSTEMMEM) {
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (!(rt_ctx->desc.Usage & D3DUSAGE_RENDERTARGET) && !rt_ctx->gpu_rt) {
        fprintf(stderr, "[d3d9] GetRenderTargetData: source is not a render target\n");
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (rt_ctx->desc.Width != dst_ctx->desc.Width ||
        rt_ctx->desc.Height != dst_ctx->desc.Height ||
        rt_ctx->desc.Format != dst_ctx->desc.Format) {
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }

    uint32_t w = rt_ctx->desc.Width;
    uint32_t h = rt_ctx->desc.Height;

    /* If on GPU, read back pixels to destination CPU memory */
    if (hle_d3d9_gpu && hle_d3d9_gpu->read_render_target && dst_ctx->pixels) {
        void *rt_handle = rt_ctx->gpu_rt;
        hle_d3d9_gpu->read_render_target(rt_handle, 0, 0, w, h, dst_ctx->pixels, dst_ctx->pitch);
    } else if (rt_ctx->pixels && dst_ctx->pixels) {
        /* CPU fallback */
        for (uint32_t y = 0; y < h; y++) {
            memcpy(dst_ctx->pixels + y * dst_ctx->pitch, rt_ctx->pixels + y * rt_ctx->pitch, dst_ctx->pitch);
        }
    }
    RET(D3D_OK, 3);
}

void dev9_GetFrontBufferData(void) {
    /* (this, iSwapChain, pDestSurface) */
    uint32_t self = A32(0);
    uint32_t iSwapChain = A32(1);
    uint32_t pDest = A32(2);
    if (!pDest) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::GetFrontBufferData: pDestSurface is NULL\n");
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint32_t total = ctx ? (1 + ctx->num_extra) : 1;
    if (iSwapChain >= total) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::GetFrontBufferData: swapchain index %u >= %u\n", iSwapChain, total);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    d3d9_surface_ctx_t *dst_ctx = (d3d9_surface_ctx_t *)OBJ_CTX(pDest);
    if (!ctx || !dst_ctx) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::GetFrontBufferData: invalid context\n");
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (dst_ctx->desc.Pool != D3DPOOL_SYSTEMMEM) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::GetFrontBufferData: dest pool %u is not SYSTEMMEM\n", dst_ctx->desc.Pool);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }

    uint32_t w = dst_ctx->desc.Width;
    uint32_t h = dst_ctx->desc.Height;

    /* Front buffer is represented by the swapchain's backbuffer render target */
    uint32_t sc = get_swapchain_ptr(ctx, iSwapChain);
    ensure_swapchain_defaults(ctx, sc);
    d3d9_swapchain_ctx_t *sctx = sc ? (d3d9_swapchain_ctx_t *)OBJ_CTX(sc) : NULL;
    uint32_t src = (sctx && sctx->backbuffer) ? sctx->backbuffer : (iSwapChain == 0 ? ctx->render_target : 0);
    d3d9_surface_ctx_t *rt_ctx = src ? (d3d9_surface_ctx_t *)OBJ_CTX(src) : NULL;
    void *rt_handle = rt_ctx ? rt_ctx->gpu_rt : NULL;

    if (hle_d3d9_gpu && hle_d3d9_gpu->read_render_target && dst_ctx->pixels) {
        hle_d3d9_gpu->read_render_target(rt_handle, 0, 0, w, h, dst_ctx->pixels, dst_ctx->pitch);
    } else if (rt_ctx && rt_ctx->pixels && dst_ctx->pixels) {
        for (uint32_t y = 0; y < h && y < rt_ctx->desc.Height; y++) {
            uint32_t copy_bytes = dst_ctx->pitch < rt_ctx->pitch ? dst_ctx->pitch : rt_ctx->pitch;
            memcpy(dst_ctx->pixels + y * dst_ctx->pitch, rt_ctx->pixels + y * rt_ctx->pitch, copy_bytes);
        }
    }
    RET(D3D_OK, 3);
}

/* Centred D3D9 sampling rule: the source coordinate for destination pixel x
 * is (x + 0.5) * src / dst - 0.5. Return it in 1/256 units, clamped to the
 * source rectangle (D3D9 clamps texel fetches at the edges). */
static int32_t stretch_sample_pos(uint32_t x, uint32_t src, uint32_t dst) {
    int32_t u = (int32_t)(((uint64_t)(2u * x + 1u) * src * 128u) / dst) - 128;
    int32_t hi = (int32_t)(src - 1u) * 256;
    if (u < 0) u = 0;
    if (u > hi) u = hi;
    return u;
}

/* Linear blend of two 8-bit channels; wb is the weight of b (0..256). */
static uint8_t stretch_lerp8(uint8_t a, uint8_t b, uint32_t wb) {
    return (uint8_t)((a * (256u - wb) + b * wb + 128u) / 256u);
}

void dev9_StretchRect(void) {
    ft_flush_pass();
    ft_dump("stretchsrc", A32(1));
    { char b1[256], b2[256]; FT("StretchRect %s rect 0x%x -> %s rect 0x%x filter %u\n", ft_obj(A32(1), b1, sizeof b1), A32(2), ft_obj(A32(3), b2, sizeof b2), A32(4), A32(5)); }
    /* (this, pSourceSurface, pSourceRect, pDestSurface, pDestRect, Filter) */
    uint32_t self = A32(0);
    uint32_t pSrc = A32(1);
    uint32_t pSrcRect = A32(2);
    uint32_t pDst = A32(3);
    uint32_t pDstRect = A32(4);
    uint32_t filter = A32(5);
    (void)self;
    if (filter != D3DTEXF_NONE && filter != D3DTEXF_POINT && filter != D3DTEXF_LINEAR) {
        fprintf(stderr, "[d3d9] StretchRect: unsupported filter %u (only NONE/POINT/LINEAR)\n", filter);
        FAIL_RET(D3DERR_INVALIDCALL, 6);
    }
    if (!pSrc || !pDst) {
        FAIL_RET(D3DERR_INVALIDCALL, 6);
    }
    d3d9_surface_ctx_t *sc = (d3d9_surface_ctx_t *)OBJ_CTX(pSrc);
    d3d9_surface_ctx_t *dc = (d3d9_surface_ctx_t *)OBJ_CTX(pDst);
    if (!sc || !dc) {
        FAIL_RET(D3DERR_INVALIDCALL, 6);
    }
    if (sc->desc.Format != dc->desc.Format) {
        FAIL_RET(D3DERR_INVALIDCALL, 6);
    }
    /* Public D3D9: linear filtering is undefined for block-compressed
     * formats, even for a 1:1 copy. Reject it before the fast path. */
    if (filter == D3DTEXF_LINEAR && update_is_bc(sc->desc.Format)) {
        fprintf(stderr, "[d3d9] StretchRect: D3DTEXF_LINEAR unsupported for BC format %u\n",
                sc->desc.Format);
        FAIL_RET(D3DERR_INVALIDCALL, 6);
    }

    /* Source rect */
    int32_t sx1 = 0, sy1 = 0, sx2 = sc->desc.Width, sy2 = sc->desc.Height;
    if (pSrcRect) {
        int32_t *r = (int32_t *)hle_ptr(pSrcRect);
        sx1 = r[0]; sy1 = r[1]; sx2 = r[2]; sy2 = r[3];
    }
    /* Dest rect */
    int32_t dx1 = 0, dy1 = 0, dx2 = dc->desc.Width, dy2 = dc->desc.Height;
    if (pDstRect) {
        int32_t *r = (int32_t *)hle_ptr(pDstRect);
        dx1 = r[0]; dy1 = r[1]; dx2 = r[2]; dy2 = r[3];
    }

    if (sx1 < 0 || sy1 < 0 || sx2 > (int32_t)sc->desc.Width || sy2 > (int32_t)sc->desc.Height ||
        sx2 <= sx1 || sy2 <= sy1 ||
        dx1 < 0 || dy1 < 0 || dx2 > (int32_t)dc->desc.Width || dy2 > (int32_t)dc->desc.Height ||
        dx2 <= dx1 || dy2 <= dy1) {
        FAIL_RET(D3DERR_INVALIDCALL, 6);
    }

    uint32_t sw = sx2 - sx1;
    uint32_t sh = sy2 - sy1;
    uint32_t dw = dx2 - dx1;
    uint32_t dh = dy2 - dy1;
    uint32_t bpp = format_bpp(sc->desc.Format);

    /* If source has a GPU render target and dest is CPU only, read GPU pixels first */
    if (sc->gpu_rt && sc->pixels && hle_d3d9_gpu && hle_d3d9_gpu->read_render_target) {
        hle_d3d9_gpu->read_render_target(sc->gpu_rt, 0, 0, sc->desc.Width, sc->desc.Height, sc->pixels, sc->pitch);
    }

    /* CPU blit / stretch */
    if (sc->pixels && dc->pixels) {
        if (sw == dw && sh == dh) {
            /* 1:1 copy */
            uint32_t row_bytes = sw * bpp;
            for (uint32_t y = 0; y < sh; y++) {
                uint8_t *src_row = sc->pixels + (sy1 + y) * sc->pitch + sx1 * bpp;
                uint8_t *dst_row = dc->pixels + (dy1 + y) * dc->pitch + dx1 * bpp;
                memcpy(dst_row, src_row, row_bytes);
            }
        } else if (filter == D3DTEXF_LINEAR) {
            /* Bilinear stretch. A8R8G8B8/X8R8G8B8 store four independent
             * 8-bit channels, so interpolating the bytes is interpolating the
             * colour components. Other formats cannot be blended bytewise;
             * block-compressed formats reject LINEAR with INVALIDCALL. */
            if (bpp != 4 || (sc->desc.Format != D3DFMT_A8R8G8B8 &&
                             sc->desc.Format != D3DFMT_X8R8G8B8)) {
                fprintf(stderr, "[d3d9] StretchRect: D3DTEXF_LINEAR unsupported for format %u\n",
                        sc->desc.Format);
                FAIL_RET(D3DERR_INVALIDCALL, 6);
            }
            for (uint32_t y = 0; y < dh; y++) {
                int32_t v = stretch_sample_pos(y, sh, dh);
                uint32_t j0 = (uint32_t)v >> 8, j1 = j0 + 1u;
                uint32_t ty = (uint32_t)v & 255u;
                if (j1 >= sh) j1 = j0;
                if (v == (int32_t)(sh - 1u) * 256) ty = 0;
                uint8_t *dst_row = dc->pixels + (dy1 + y) * dc->pitch + dx1 * bpp;
                for (uint32_t x = 0; x < dw; x++) {
                    int32_t u = stretch_sample_pos(x, sw, dw);
                    uint32_t i0 = (uint32_t)u >> 8, i1 = i0 + 1u;
                    uint32_t tx = (uint32_t)u & 255u;
                    if (i1 >= sw) i1 = i0;
                    if (u == (int32_t)(sw - 1u) * 256) tx = 0;
                    const uint8_t *p00 = sc->pixels + (sy1 + j0) * sc->pitch + (sx1 + i0) * bpp;
                    const uint8_t *p01 = sc->pixels + (sy1 + j0) * sc->pitch + (sx1 + i1) * bpp;
                    const uint8_t *p10 = sc->pixels + (sy1 + j1) * sc->pitch + (sx1 + i0) * bpp;
                    const uint8_t *p11 = sc->pixels + (sy1 + j1) * sc->pitch + (sx1 + i1) * bpp;
                    for (uint32_t c = 0; c < 4; c++) {
                        dst_row[x * bpp + c] = stretch_lerp8(
                            stretch_lerp8(p00[c], p01[c], tx),
                            stretch_lerp8(p10[c], p11[c], tx), ty);
                    }
                }
            }
        } else {
            /* D3DTEXF_NONE / D3DTEXF_POINT: nearest neighbour */
            for (uint32_t y = 0; y < dh; y++) {
                uint32_t sy = sy1 + (y * sh) / dh;
                uint8_t *src_row = sc->pixels + sy * sc->pitch;
                uint8_t *dst_row = dc->pixels + (dy1 + y) * dc->pitch + dx1 * bpp;
                for (uint32_t x = 0; x < dw; x++) {
                    uint32_t sx = sx1 + (x * sw) / dw;
                    memcpy(dst_row + x * bpp, src_row + sx * bpp, bpp);
                }
            }
        }
    }

    /* GPU texture blit if both have GPU representations and 1:1 match */
    void *src_gpu = sc->gpu_rt ? sc->gpu_rt : (sc->parent_tex ? ((d3d9_texture_ctx_t *)sc->parent_tex)->gpu_tex : NULL);
    void *dst_gpu = dc->gpu_rt ? dc->gpu_rt : (dc->parent_tex ? ((d3d9_texture_ctx_t *)dc->parent_tex)->gpu_tex : NULL);

    if (src_gpu && dst_gpu && sw == dw && sh == dh &&
        hle_d3d9_gpu && hle_d3d9_gpu->copy_texture_rect) {
        hle_d3d9_gpu->copy_texture_rect(src_gpu, sx1, sy1, dst_gpu, dx1, dy1, sw, sh);
    } else if (dst_gpu && dc->pixels && hle_d3d9_gpu) {
        /* Upload modified CPU pixels to GPU texture/RT */
        if (dc->parent_tex && hle_d3d9_gpu->upload_texture) {
            d3d9_texture_ctx_t *pt = (d3d9_texture_ctx_t *)dc->parent_tex;
            hle_d3d9_gpu->upload_texture(pt->gpu_tex, 0, dc->level, dc->pixels, dc->pitch);
        } else if (dc->gpu_rt && hle_d3d9_gpu->upload_texture) {
            hle_d3d9_gpu->upload_texture(dc->gpu_rt, 0, 0, dc->pixels, dc->pitch);
        }
    }

    RET(D3D_OK, 6);
}
void dev9_ColorFill(void) {
    /* (this, pSurface, pRect, Color) */
    uint32_t self = A32(0);
    uint32_t pSurf = A32(1);
    uint32_t pRect = A32(2);
    uint32_t color = A32(3);
    (void)self;
    if (!pSurf) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: pSurface is NULL\n");
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }
    d3d9_surface_ctx_t *sc = (d3d9_surface_ctx_t *)OBJ_CTX(pSurf);
    if (!sc) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: invalid surface context\n");
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }
    if (sc->desc.Pool != D3DPOOL_DEFAULT) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: surface pool %u is not D3DPOOL_DEFAULT\n", sc->desc.Pool);
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }

    int32_t x1 = 0, y1 = 0, x2 = sc->desc.Width, y2 = sc->desc.Height;
    if (pRect) {
        int32_t *r = (int32_t *)hle_ptr(pRect);
        x1 = r[0]; y1 = r[1]; x2 = r[2]; y2 = r[3];
    }
    if (x1 < 0 || y1 < 0 || x2 > (int32_t)sc->desc.Width || y2 > (int32_t)sc->desc.Height ||
        x2 <= x1 || y2 <= y1) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: rect out of bounds\n");
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }

    uint32_t fill_w = x2 - x1;
    uint32_t fill_h = y2 - y1;
    /* Public D3D9: ColorFill on block-compressed surfaces has no defined
     * solid-colour encoding. Reject honestly instead of writing garbage. */
    if (update_is_bc(sc->desc.Format)) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: BC format %u not supported\n",
                sc->desc.Format);
        FAIL_RET(D3DERR_INVALIDCALL, 4);
    }
    uint32_t bpp = format_bpp(sc->desc.Format);

    /* If surface has a GPU render target, sync GPU pixels to CPU sc->pixels first */
    if (sc->gpu_rt && sc->pixels && hle_d3d9_gpu && hle_d3d9_gpu->read_render_target) {
        hle_d3d9_gpu->read_render_target(sc->gpu_rt, 0, 0, sc->desc.Width, sc->desc.Height, sc->pixels, sc->pitch);
    }

    /* Fill CPU pixels if present */
    if (sc->pixels) {
        for (uint32_t y = 0; y < fill_h; y++) {
            uint8_t *row = sc->pixels + (y1 + y) * sc->pitch + x1 * bpp;
            if (bpp == 4) {
                uint32_t *row32 = (uint32_t *)row;
                for (uint32_t x = 0; x < fill_w; x++) {
                    row32[x] = color;
                }
            } else if (bpp == 2) {
                uint16_t *row16 = (uint16_t *)row;
                /* Convert ARGB8 to RGB565 */
                uint16_t c16 = (uint16_t)((((color >> 16) & 0xF8) << 8) |
                                          (((color >> 8) & 0xFC) << 3) |
                                          ((color & 0xF8) >> 3));
                for (uint32_t x = 0; x < fill_w; x++) {
                    row16[x] = c16;
                }
            } else if (bpp == 1) {
                uint8_t c8 = (uint8_t)((color >> 8) & 0xFF);
                memset(row, c8, fill_w);
            }
        }
    }

    /* Upload to GPU if dest has GPU texture or GPU render target */
    if (sc->pixels && hle_d3d9_gpu) {
        if (sc->parent_tex && hle_d3d9_gpu->upload_texture) {
            d3d9_texture_ctx_t *pt = (d3d9_texture_ctx_t *)sc->parent_tex;
            if (pt->gpu_tex) {
                uint32_t w = sc->desc.Width ? sc->desc.Width : 1;
                uint32_t h = sc->desc.Height ? sc->desc.Height : 1;
                void *bgra = hle_alloc(w * 4u * h);
                if (!bgra) {
                    fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: out of memory allocating conversion buffer\n");
                    FAIL_RET(D3DERR_OUTOFVIDEOMEMORY, 4);
                }
                if (d3d9_format_to_bgra8(sc->desc.Format, sc->pixels, sc->pitch, w, h, bgra, w * 4u) != 0) {
                    fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: format %u cannot be converted to BGRA8 for GPU upload\n", sc->desc.Format);
                    hle_free(bgra);
                    FAIL_RET(D3DERR_INVALIDCALL, 4);
                }
                hle_d3d9_gpu->upload_texture(pt->gpu_tex, 0, sc->level, bgra, w * 4u);
                hle_free(bgra);
            }
        } else if (sc->gpu_rt && hle_d3d9_gpu->upload_texture) {
            uint32_t w = sc->desc.Width ? sc->desc.Width : 1;
            uint32_t h = sc->desc.Height ? sc->desc.Height : 1;
            void *bgra = hle_alloc(w * 4u * h);
            if (!bgra) {
                fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: out of memory allocating conversion buffer\n");
                FAIL_RET(D3DERR_OUTOFVIDEOMEMORY, 4);
            }
            if (d3d9_format_to_bgra8(sc->desc.Format, sc->pixels, sc->pitch, w, h, bgra, w * 4u) != 0) {
                fprintf(stderr, "[d3d9] IDirect3DDevice9::ColorFill: format %u cannot be converted to BGRA8 for GPU upload\n", sc->desc.Format);
                hle_free(bgra);
                FAIL_RET(D3DERR_INVALIDCALL, 4);
            }
            hle_d3d9_gpu->upload_texture(sc->gpu_rt, 0, 0, bgra, w * 4u);
            hle_free(bgra);
        }
    }

    RET(D3D_OK, 4);
}
void dev9_CreateOffscreenPlainSurface(void);

void dev9_SetRenderTarget(void) {
    ft_flush_pass();
    { char b[256]; FT("SetRenderTarget %u %s\n", A32(1), ft_obj(A32(2), b, sizeof b)); }
    uint32_t self = A32(0);
    uint32_t index = A32(1);
    uint32_t pSurface = A32(2);
    if (index >= 1) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::SetRenderTarget: index %u >= NumSimultaneousRTs (1)\n", index);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (!pSurface) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::SetRenderTarget: pSurface is NULL for index 0\n");
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    d3d9_surface_ctx_t *sc = (d3d9_surface_ctx_t *)OBJ_CTX(pSurface);
    /* Public SetRenderTarget docs: a non-NULL but invalid render target is
     * D3DERR_INVALIDCALL. A valid target must be a D3DUSAGE_RENDERTARGET
     * surface with nonzero dimensions. With NumSimultaneousRTs == 1 (see
     * d3d9_caps.c) index 0 is the only bindable slot; the MRT rules about
     * equal size / bit depth therefore have no second surface to compare. */
    if (!sc || !(sc->desc.Usage & D3DUSAGE_RENDERTARGET) ||
        !sc->desc.Width || !sc->desc.Height) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::SetRenderTarget: invalid surface 0x%x\n", pSurface);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->render_target = pSurface;
    /* Public SetRenderTarget docs: the viewport becomes the whole new target
     * (and the scissor rect with it). Keeping the old one drew the smaller
     * post-processing passes into a corner of their targets. */
    ctx->viewport.X = ctx->viewport.Y = 0;
    ctx->viewport.Width = sc->desc.Width;
    ctx->viewport.Height = sc->desc.Height;
    ctx->viewport.MinZ = 0.0f;
    ctx->viewport.MaxZ = 1.0f;
    ctx->scissor_rect.x1 = ctx->scissor_rect.y1 = 0;
    ctx->scissor_rect.x2 = (int32_t)sc->desc.Width;
    ctx->scissor_rect.y2 = (int32_t)sc->desc.Height;
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_render_target) {
        if (sc->msaa_samples) hle_d3d9_metal_set_msaa_render_target(sc->gpu_rt);
        else { hle_d3d9_metal_set_msaa_render_target(NULL); hle_d3d9_gpu->set_render_target(sc->gpu_rt); }
    }
    RET(D3D_OK, 3);
}

void dev9_GetRenderTarget(void) {
    uint32_t self = A32(0);
    uint32_t index = A32(1);
    uint32_t ppSurface = A32(2);
    if (!ppSurface) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::GetRenderTarget: ppRenderTarget is NULL\n");
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (index >= 1) {
        fprintf(stderr, "[d3d9] IDirect3DDevice9::GetRenderTarget: index %u >= NumSimultaneousRTs (1)\n", index);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    MEM32(ppSurface) = ctx->render_target;
    if (ctx->render_target) MEM32(ctx->render_target + 4)++;
    RET(D3D_OK, 3);
}

void dev9_SetDepthStencilSurface(void) {
    { char b[256]; FT("SetDepthStencilSurface %s\n", ft_obj(A32(1), b, sizeof b)); }
    uint32_t self = A32(0);
    uint32_t pSurface = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->depth_stencil = pSurface;
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_depth_surface) {
        d3d9_surface_ctx_t *sc = pSurface ? (d3d9_surface_ctx_t *)OBJ_CTX(pSurface) : NULL;
        hle_d3d9_gpu->set_depth_surface(sc ? sc->gpu_ds : NULL);
    }
    const d3d9_depth_format_t *d = pSurface ? d3d9_depth_format_lookup(
        ((d3d9_surface_ctx_t *)OBJ_CTX(pSurface))->desc.Format) : NULL;
    ctx->ds_has_stencil = d != NULL && d->stencil_bits != 0u;
    RET(D3D_OK, 2);
}

void dev9_GetDepthStencilSurface(void) {
    uint32_t self = A32(0);
    uint32_t ppSurface = A32(1);
    if (!ppSurface) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    MEM32(ppSurface) = ctx->depth_stencil;
    /* Public docs: D3DERR_NOTFOUND when the device has no depth-stencil
     * surface; a D3D_OK with NULL would be a false success. */
    if (!ctx->depth_stencil) FAIL_RET(D3DERR_NOTFOUND, 2);
    MEM32(ctx->depth_stencil + 4)++;
    RET(D3D_OK, 2);
}

void dev9_BeginScene(void) {
    FT("BeginScene\n");
    uint32_t self = A32(0);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->in_scene = 1;
    if (hle_d3d9_gpu && hle_d3d9_gpu->begin_scene) {
        hle_d3d9_gpu->begin_scene();
    }
    RET(D3D_OK, 1);
}

void dev9_EndScene(void) {
    FT("EndScene\n");
    uint32_t self = A32(0);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->in_scene = 0;
    if (hle_d3d9_gpu && hle_d3d9_gpu->end_scene) {
        hle_d3d9_gpu->end_scene();
    }
    RET(D3D_OK, 1);
}

void dev9_Clear(void) {
    FT("Clear count %u rects 0x%x flags 0x%x color 0x%08x z %f stencil %u\n", A32(1), A32(2), A32(3), A32(4), *(float *)&(uint32_t){A32(5)}, A32(6));
    /* (this, Count, pRects, Flags, Color, Z, Stencil) */
    uint32_t flags = A32(3);
    uint32_t color = A32(4);
    uint32_t z_raw = A32(5);
    uint32_t stencil = A32(6);
    float z;
    memcpy(&z, &z_raw, 4);

    if (hle_d3d9_gpu && hle_d3d9_gpu->clear) {
        hle_d3d9_gpu->clear(flags, color, z, stencil);
    }
    RET(D3D_OK, 7);
}

void dev9_SetTransform(void) {
    uint32_t self = A32(0);
    uint32_t state = A32(1);
    uint32_t pMatrix = A32(2);
    if (!pMatrix) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (state < 512) {
        memcpy(&ctx->transforms[state], hle_ptr(pMatrix), sizeof(D3DMATRIX));
        sb9_mark(ctx, SBK_XFORM, state, 1);
    }
    RET(D3D_OK, 3);
}

void dev9_GetTransform(void) {
    uint32_t self = A32(0);
    uint32_t state = A32(1);
    uint32_t pMatrix = A32(2);
    if (!pMatrix) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (state < 512) {
        /* Fresh devices zero-fill ctx; D3D9 defaults transforms to identity.
         * CreateDevice init is outside allowed files, so normalize on access. */
        float *m = (float *)&ctx->transforms[state];
        int all_zero = 1;
        for (int k = 0; k < 16; k++) { if (m[k] != 0.0f) { all_zero = 0; break; } }
        if (all_zero) {
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < 4; j++)
                    ctx->transforms[state].m[i][j] = (i == j) ? 1.0f : 0.0f;
        }
        memcpy(hle_ptr(pMatrix), &ctx->transforms[state], sizeof(D3DMATRIX));
    }
    RET(D3D_OK, 3);
}

/* (this, State, pMatrix): the transform becomes current * pMatrix (row-vector
 * convention). A never-set transform is the identity, like GetTransform. */
void dev9_MultiplyTransform(void) {
    uint32_t self = A32(0), state = A32(1), pMatrix = A32(2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!pMatrix || state >= 512) FAIL_RET(D3DERR_INVALIDCALL, 3);
    float *cur = (float *)&ctx->transforms[state];
    int all_zero = 1;
    for (int k = 0; k < 16; k++) if (cur[k] != 0.0f) { all_zero = 0; break; }
    if (all_zero) for (int k = 0; k < 4; k++) cur[k * 5] = 1.0f;
    float a[16], r[16];
    const float *b = (const float *)hle_ptr(pMatrix);
    memcpy(a, cur, sizeof a);
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i * 4 + j] = a[i * 4 + 0] * b[0 * 4 + j] + a[i * 4 + 1] * b[1 * 4 + j] +
                           a[i * 4 + 2] * b[2 * 4 + j] + a[i * 4 + 3] * b[3 * 4 + j];
    memcpy(cur, r, sizeof r);
    sb9_mark(ctx, SBK_XFORM, state, 1);
    RET(D3D_OK, 3);
}

/* Public IDirect3DDevice9::SetViewport docs: D3DERR_INVALIDCALL if the
 * viewport "describes a region that cannot exist within the render target
 * surface". Use the currently bound render target (not just the presentation
 * parameters): SetRenderTarget may bind a differently sized offscreen surface.
 * The presentation parameters are only a fallback for a missing/invalid
 * surface context. */
static void d3d9_render_target_size(d3d9_device_ctx_t *ctx, uint32_t *w, uint32_t *h) {
    d3d9_surface_ctx_t *sc = ctx->render_target ?
        (d3d9_surface_ctx_t *)OBJ_CTX(ctx->render_target) : NULL;
    if (sc && sc->desc.Width && sc->desc.Height) {
        *w = sc->desc.Width;
        *h = sc->desc.Height;
        return;
    }
    *w = ctx->pp.BackBufferWidth ? ctx->pp.BackBufferWidth : D3D9_DEFAULT_WIDTH;
    *h = ctx->pp.BackBufferHeight ? ctx->pp.BackBufferHeight : D3D9_DEFAULT_HEIGHT;
}

void dev9_SetViewport(void) {
    if (A32(1)) { uint32_t *v = (uint32_t *)hle_ptr(A32(1)); FT("SetViewport %u,%u %ux%u z %f..%f\n", v[0], v[1], v[2], v[3], *(float *)&v[4], *(float *)&v[5]); }
    uint32_t self = A32(0);
    uint32_t pVp = A32(1);
    if (!pVp) FAIL_RET(D3DERR_INVALIDCALL, 2);
    D3DVIEWPORT9 *vp = (D3DVIEWPORT9 *)hle_ptr(pVp);
    if (vp->Width == 0 || vp->Height == 0 || vp->MinZ < 0.0f || vp->MinZ > 1.0f || vp->MaxZ < 0.0f || vp->MaxZ > 1.0f || vp->MinZ > vp->MaxZ) {
        fprintf(stderr, "[d3d9] SetViewport: invalid params (W=%u H=%u MinZ=%f MaxZ=%f)\n", vp->Width, vp->Height, vp->MinZ, vp->MaxZ);
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    uint32_t tw, th;
    d3d9_render_target_size(ctx, &tw, &th);
    /* Subtraction form avoids X+Width / Y+Height wrapping around DWORD. */
    if (vp->X > tw || vp->Width > tw - vp->X ||
        vp->Y > th || vp->Height > th - vp->Y) {
        fprintf(stderr, "[d3d9] SetViewport: region X=%u Y=%u W=%u H=%u outside render target %ux%u\n",
                vp->X, vp->Y, vp->Width, vp->Height, tw, th);
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }
    memcpy(&ctx->viewport, vp, sizeof(D3DVIEWPORT9));
    sb9_mark(ctx, SBK_VIEWPORT, 0, 1);
    RET(D3D_OK, 2);
}

void dev9_GetViewport(void) {
    uint32_t self = A32(0);
    uint32_t pVp = A32(1);
    if (!pVp) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(hle_ptr(pVp), &ctx->viewport, sizeof(D3DVIEWPORT9));
    RET(D3D_OK, 2);
}

void dev9_SetMaterial(void) {
    uint32_t self = A32(0), pMat = A32(1);
    if (!pMat) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(ctx->material, hle_ptr(pMat), sizeof ctx->material);
    sb9_mark(ctx, SBK_MATERIAL, 0, 1);
    RET(D3D_OK, 2);
}
void dev9_GetMaterial(void) {
    uint32_t self = A32(0), pMat = A32(1);
    if (!pMat) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(hle_ptr(pMat), ctx->material, sizeof ctx->material);
    RET(D3D_OK, 2);
}
void dev9_SetLight(void) {
    uint32_t self = A32(0), idx = A32(1), pLight = A32(2);
    if (!pLight || idx >= D3D9_MAX_LIGHTS) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(ctx->lights[idx], hle_ptr(pLight), D3D9_LIGHT_BYTES);
    ctx->light_defined[idx] = 1;
    sb9_mark(ctx, SBK_LIGHT, idx, 1);
    RET(D3D_OK, 3);
}
void dev9_GetLight(void) {
    uint32_t self = A32(0), idx = A32(1), pLight = A32(2);
    if (!pLight || idx >= D3D9_MAX_LIGHTS) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx->light_defined[idx]) FAIL_RET(D3DERR_INVALIDCALL, 3);
    memcpy(hle_ptr(pLight), ctx->lights[idx], D3D9_LIGHT_BYTES);
    RET(D3D_OK, 3);
}
void dev9_LightEnable(void) {
    uint32_t self = A32(0), idx = A32(1);
    if (idx >= D3D9_MAX_LIGHTS) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->light_enable[idx] = A32(2) ? 1u : 0u;
    sb9_mark(ctx, SBK_LIGHT_EN, idx, 1);
    RET(D3D_OK, 3);
}
void dev9_GetLightEnable(void) {
    uint32_t self = A32(0), idx = A32(1), pEnable = A32(2);
    if (idx >= D3D9_MAX_LIGHTS) FAIL_RET(D3DERR_INVALIDCALL, 3);
    if (pEnable) MEM32(pEnable) = ((d3d9_device_ctx_t *)OBJ_CTX(self))->light_enable[idx];
    RET(D3D_OK, 3);
}
void dev9_SetClipPlane(void) {
    uint32_t self = A32(0), idx = A32(1), pPlane = A32(2);
    if (!pPlane || idx >= D3D9_MAX_CLIP_PLANES) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(ctx->clip_planes[idx], hle_ptr(pPlane), 4 * sizeof(float));
    sb9_mark(ctx, SBK_CLIP, idx, 1);
    RET(D3D_OK, 3);
}
void dev9_GetClipPlane(void) {
    uint32_t self = A32(0), idx = A32(1), pPlane = A32(2);
    if (!pPlane || idx >= D3D9_MAX_CLIP_PLANES) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(hle_ptr(pPlane), ctx->clip_planes[idx], 4 * sizeof(float));
    RET(D3D_OK, 3);
}

/* Public-enum validation for dev9_SetRenderState (public docs:
 * IDirect3DDevice9::SetRenderState returns D3DERR_INVALIDCALL when an
 * argument is invalid; values are the public D3D9 ones, Wine 11.0
 * include/d3d9types.h). */
static int dev9_rs_valid(uint32_t state, uint32_t value) {
    static const uint32_t cmp_funcs[] = {
        D3DCMP_NEVER, D3DCMP_LESS, D3DCMP_EQUAL, D3DCMP_LESSEQUAL,
        D3DCMP_GREATER, D3DCMP_NOTEQUAL, D3DCMP_GREATEREQUAL, D3DCMP_ALWAYS
    };
    static const uint32_t blends[] = {
        D3DBLEND_ZERO, D3DBLEND_ONE, D3DBLEND_SRCCOLOR, D3DBLEND_INVSRCCOLOR,
        D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLEND_DESTALPHA,
        D3DBLEND_INVDESTALPHA, D3DBLEND_DESTCOLOR, D3DBLEND_INVDESTCOLOR,
        D3DBLEND_SRCALPHASAT, D3DBLEND_BOTHSRCALPHA, D3DBLEND_BOTHINVSRCALPHA,
        D3DBLEND_BLENDFACTOR, D3DBLEND_INVBLENDFACTOR
    };
    static const uint32_t blend_ops[] = {
        D3DBLENDOP_ADD, D3DBLENDOP_SUBTRACT, D3DBLENDOP_REVSUBTRACT,
        D3DBLENDOP_MIN, D3DBLENDOP_MAX
    };
    static const uint32_t stencil_ops[] = {
        D3DSTENCILOP_KEEP, D3DSTENCILOP_ZERO, D3DSTENCILOP_REPLACE,
        D3DSTENCILOP_INCRSAT, D3DSTENCILOP_DECRSAT, D3DSTENCILOP_INVERT,
        D3DSTENCILOP_INCR, D3DSTENCILOP_DECR
    };
    const uint32_t *tab;
    uint32_t n, i;
    switch (state) {
        case D3DRS_SRCBLEND: case D3DRS_DESTBLEND:
        case D3DRS_SRCBLENDALPHA: case D3DRS_DESTBLENDALPHA:
        case D3DRS_BLENDOPALPHA:
            tab = blends; n = sizeof blends / sizeof blends[0]; break;
        case D3DRS_ZFUNC: case D3DRS_ALPHAFUNC:
        case D3DRS_STENCILFUNC: case D3DRS_CCW_STENCILFUNC:
            tab = cmp_funcs; n = sizeof cmp_funcs / sizeof cmp_funcs[0]; break;
        case D3DRS_BLENDOP:
            tab = blend_ops; n = sizeof blend_ops / sizeof blend_ops[0]; break;
        case D3DRS_STENCILFAIL: case D3DRS_STENCILZFAIL: case D3DRS_STENCILPASS:
        case D3DRS_CCW_STENCILFAIL: case D3DRS_CCW_STENCILZFAIL: case D3DRS_CCW_STENCILPASS:
            tab = stencil_ops; n = sizeof stencil_ops / sizeof stencil_ops[0]; break;
        case D3DRS_STENCILENABLE: case D3DRS_TWOSIDEDSTENCILMODE:
        case D3DRS_ALPHATESTENABLE: case D3DRS_SEPARATEALPHABLENDENABLE:
            return value <= 1;
        case D3DRS_COLORWRITEENABLE: case D3DRS_COLORWRITEENABLE1:
        case D3DRS_COLORWRITEENABLE2: case D3DRS_COLORWRITEENABLE3:
            return (value & ~0xFu) == 0;
        case D3DRS_CULLMODE:
            /* Public D3D9: D3DCULL_NONE=1, D3DCULL_CW=2, D3DCULL_CCW=3. */
            return value >= 1 && value <= 3;
        case D3DRS_FILLMODE:
            /* Public D3D9: D3DFILL_POINT=1, D3DFILL_WIREFRAME=2, D3DFILL_SOLID=3. */
            return value >= 1 && value <= 3;
        case D3DRS_SHADEMODE:
            /* Public D3D9: D3DSHADE_FLAT=1, D3DSHADE_GOURAUD=2, D3DSHADE_PHONG=3. */
            return value >= 1 && value <= 3;
        case D3DRS_ZENABLE:
            /* Public D3D9: D3DZB_FALSE=0, D3DZB_TRUE=1, D3DZB_USEW=2. */
            return value <= 2;
        default:
            return 1;
    }
    for (i = 0; i < n; i++) if (tab[i] == value) return 1;
    return 0;
}

/* Draw-time honesty (public docs): the Metal backend cannot apply these
 * combinations; drawing fails with D3DERR_NOTAVAILABLE and a log instead of
 * a false OK. Alpha test is supported by the HLE's fixed-function pipeline. */
static int dev9_draw_blocked(const d3d9_device_ctx_t *ctx) {
    if (ctx->render_states[D3DRS_STENCILENABLE] && !ctx->ds_has_stencil) {
        /* Stencil is real for D24S8/D24FS8; a depth-only format has no
         * stencil attachment, so enabling it must be an honest error. */
        fprintf(stderr, "[d3d9] draw: stencil enabled without a stencil format\n");
        return 1;
    }
    if (ctx->render_states[D3DRS_DEPTHBIAS]) {
        fprintf(stderr, "[d3d9] draw: D3DRS_DEPTHBIAS is not supported by the Metal backend\n");
        return 1;
    }
    if (ctx->render_states[D3DRS_SLOPESCALEDEPTHBIAS]) {
        fprintf(stderr, "[d3d9] draw: D3DRS_SLOPESCALEDEPTHBIAS is not supported by the Metal backend\n");
        return 1;
    }
    if (ctx->render_states[D3DRS_SEPARATEALPHABLENDENABLE]) {
        /* Compare against the effective blend factors (same defaults the
         * backend applies): a separate alpha setting equal to them is not
         * a distinct request. */
        uint32_t src_eff = ctx->render_states[D3DRS_SRCBLEND] ? ctx->render_states[D3DRS_SRCBLEND] : D3DBLEND_SRCALPHA;
        uint32_t dst_eff = ctx->render_states[D3DRS_DESTBLEND] ? ctx->render_states[D3DRS_DESTBLEND] : D3DBLEND_INVSRCALPHA;
        if (ctx->render_states[D3DRS_SRCBLENDALPHA] != src_eff ||
            ctx->render_states[D3DRS_DESTBLENDALPHA] != dst_eff) {
            fprintf(stderr, "[d3d9] draw: separate alpha blend factors are not supported by the Metal backend\n");
            return 1;
        }
    }
    /* BLENDOP's public default is D3DBLENDOP_ADD; the HLE stores 0 for unset.
     * A backend with set_blend_op applies it; others must refuse. */
    if (!(hle_d3d9_gpu && hle_d3d9_gpu->set_blend_op) && ctx->render_states[D3DRS_BLENDOP] &&
        ctx->render_states[D3DRS_BLENDOP] != D3DBLENDOP_ADD) {
        fprintf(stderr, "[d3d9] draw: D3DRS_BLENDOP != D3DBLENDOP_ADD is not supported by the Metal backend\n");
        return 1;
    }
    if (ctx->render_states[D3DRS_SEPARATEALPHABLENDENABLE] &&
        ctx->render_states[D3DRS_BLENDOPALPHA] &&
        ctx->render_states[D3DRS_BLENDOPALPHA] != D3DBLENDOP_ADD) {
        fprintf(stderr, "[d3d9] draw: D3DRS_BLENDOPALPHA is not supported by the Metal backend\n");
        return 1;
    }
    if (ctx->render_states[D3DRS_ALPHABLENDENABLE]) {
        /* D3DBLEND_BOTHSRCALPHA/BOTHINVSRCALPHA are obsolete legacy modes with
         * no Metal equivalent (unlike BLENDFACTOR/INVBLENDFACTOR and
         * SRCALPHASAT, which the backend maps in blend_factor()). */
        uint32_t sb = ctx->render_states[D3DRS_SRCBLEND];
        uint32_t db = ctx->render_states[D3DRS_DESTBLEND];
        if (sb == D3DBLEND_BOTHSRCALPHA || sb == D3DBLEND_BOTHINVSRCALPHA ||
            db == D3DBLEND_BOTHSRCALPHA || db == D3DBLEND_BOTHINVSRCALPHA) {
            fprintf(stderr, "[d3d9] draw: obsolete D3DBLEND mode %u/%u is not supported by the Metal backend\n", sb, db);
            return 1;
        }
    }
    return 0;
}

void dev9_SetRenderState(void) {
    FT("SetRenderState %u = 0x%x\n", A32(1), A32(2));
    uint32_t self = A32(0);
    uint32_t state = A32(1);
    uint32_t val = A32(2);
    /* A null device handle (e.g. CreateDevice failed and the title kept the
     * zero handle) must be an honest error, not a crash in OBJ_CTX(0). This is
     * defence in depth: the reported first-SetRenderState crash was a stale
     * build (missing header dependencies), not a null device. */
    if (!self) {
        fprintf(stderr, "[d3d9] SetRenderState on a null device (state %u)\n", state);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    /* Public D3DRENDERSTATETYPE ends at D3DRS_BLENDOPALPHA (209); higher
     * states are invalid (MSDN: SetRenderState returns D3DERR_INVALIDCALL). */
    if (state >= MAX_RENDER_STATES) {
        fprintf(stderr, "[d3d9] SetRenderState(state %u, value 0x%x): invalid state\n", state, val);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (!dev9_rs_valid(state, val)) {
        fprintf(stderr, "[d3d9] SetRenderState(state %u, value 0x%x): invalid value for state\n", state, val);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    if (state < MAX_RENDER_STATES) {
        if (ctx->render_states[state] == val) {
            /* BeginStateBlock records a state even if its value does not
             * change, so the block can restore it after a later mutation. */
            if (ctx->sb_rec) sb9_mark(ctx, SBK_RS, state, 1);
            g_state_cache.rs_skipped++;
            RET(D3D_OK, 3);
        }
        ctx->render_states[state] = val;
        sb9_mark(ctx, SBK_RS, state, 1);
        g_state_cache.rs_written++;
        /* Keep the eager sRGB-write hook consistent with the stored state. */
        if (state == D3DRS_SRGBWRITEENABLE) hle_d3d9_metal_set_srgb_write((int)(val ? 1u : 0u));
        if (state == D3DRS_BLENDFACTOR && hle_d3d9_gpu && hle_d3d9_gpu->set_blend_color)
            hle_d3d9_gpu->set_blend_color(val);
    }
    RET(D3D_OK, 3);
}

void dev9_GetRenderState(void) {
    uint32_t self = A32(0);
    uint32_t state = A32(1);
    uint32_t pVal = A32(2);
    if (!pVal) FAIL_RET(D3DERR_INVALIDCALL, 3);
    /* Public D3DRENDERSTATETYPE ends at D3DRS_BLENDOPALPHA (209); higher
     * states are invalid (MSDN: GetRenderState returns D3DERR_INVALIDCALL). */
    if (state >= MAX_RENDER_STATES) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (state < MAX_RENDER_STATES) {
        MEM32(pVal) = ctx->render_states[state];
    } else {
        MEM32(pVal) = 0;
    }
    RET(D3D_OK, 3);
}
/* Wrap a filled block context in a COM object. */
static uint32_t sb_wrap(uint32_t self, d3d9_sb_ctx_t *ctx) {
    init_d3d9_vtables();
    ctx->device = self;
    uint32_t o = hle_com_new(g_vt_sb9, 16);
    ctx->self = o;
    SET_OBJ_CTX(o, ctx);
    return o;
}

/* CreateStateBlock: the type is validated as D3D9 does; a block cannot be
 * created while another one is being recorded. */
void dev9_CreateStateBlock(void) {
    uint32_t self = A32(0), type = A32(1), ppSB = A32(2);
    d3d9_device_ctx_t *dev = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ppSB || !dev || dev->recording_state_block ||
        (type != D3DSBT_ALL && type != D3DSBT_PIXELSTATE && type != D3DSBT_VERTEXSTATE))
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_sb_ctx_t *ctx = (d3d9_sb_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) RET(0x8007000Eu, 3);  /* E_OUTOFMEMORY */
    ctx->device = self;
    sb9_select_type(ctx, type);
    sb9_capture_state(ctx, dev);
    MEM32(ppSB) = sb_wrap(self, ctx);
    RET(D3D_OK, 3);
}

void dev9_BeginStateBlock(void) {
    d3d9_device_ctx_t *dev = (d3d9_device_ctx_t *)OBJ_CTX(A32(0));
    if (!dev || dev->recording_state_block) FAIL_RET(D3DERR_INVALIDCALL, 1);
    if (!sb9_begin_record(dev)) RET(0x8007000Eu, 1);  /* E_OUTOFMEMORY */
    RET(D3D_OK, 1);
}

void dev9_EndStateBlock(void) {
    uint32_t self = A32(0), ppSB = A32(1);
    d3d9_device_ctx_t *dev = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!dev || !dev->recording_state_block) FAIL_RET(D3DERR_INVALIDCALL, 2);
    if (!ppSB) {                       /* the recording ends, nothing is kept */
        sb9_abort_record(dev);
        d3d9_device_push_backend(dev);
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }
    d3d9_sb_ctx_t *ctx = sb9_end_record(dev);
    if (!ctx) FAIL_RET(D3DERR_INVALIDCALL, 2);
    MEM32(ppSB) = sb_wrap(self, ctx);
    RET(D3D_OK, 2);
}
void dev9_SetClipStatus(void) { RET(D3D_OK, 2); }
void dev9_GetClipStatus(void) { RET(D3D_OK, 2); }

void dev9_GetTexture(void) {
    uint32_t self = A32(0);
    uint32_t stage = A32(1);
    uint32_t ppTex = A32(2);
    if (!ppTex) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (stage < MAX_SAMPLERS) {
        MEM32(ppTex) = ctx->textures[stage];
        if (ctx->textures[stage]) MEM32(ctx->textures[stage] + 4)++;
    } else {
        MEM32(ppTex) = 0;
    }
    RET(D3D_OK, 3);
}

void dev9_SetTexture(void) {
    { char b[256]; FT("SetTexture stage %u %s ret=0x%08X\n", A32(1), ft_obj(A32(2), b, sizeof b), MEM32(g_esp)); }
    if (g_ft_active) ft_dump_texture(A32(2));
    uint32_t self = A32(0);
    uint32_t stage = A32(1);
    uint32_t pTex = A32(2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (stage < MAX_SAMPLERS) {
        if (ctx->textures[stage] == pTex) {
            if (ctx->sb_rec) sb9_mark(ctx, SBK_TEX, stage, 1);
            g_state_cache.tex_skipped++;
            RET(D3D_OK, 3);
        }
        bind_ref(pTex);
        uint32_t old_tex = ctx->textures[stage];
        ctx->textures[stage] = pTex;
        bind_unref(old_tex);
        sb9_mark(ctx, SBK_TEX, stage, 1);
        if (hle_d3d9_gpu && hle_d3d9_gpu->set_sampler) {
            hle_d3d9_gpu->set_sampler(stage, gpu_texture_of(pTex));
        }
        if (stage == 0 && hle_d3d9_gpu && hle_d3d9_gpu->set_texture) {
            hle_d3d9_gpu->set_texture(gpu_texture_of(pTex));
        }
        g_state_cache.tex_written++;
    }
    RET(D3D_OK, 3);
}

void dev9_GetTextureStageState(void) {
    uint32_t self = A32(0);
    uint32_t stage = A32(1);
    uint32_t type = A32(2);
    uint32_t pVal = A32(3);
    if (!pVal) FAIL_RET(D3DERR_INVALIDCALL, 4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (stage < MAX_TEXTURE_STAGES && type < MAX_TSS) {
        MEM32(pVal) = ctx->texture_stage_states[stage][type];
    } else {
        MEM32(pVal) = 0;
    }
    RET(D3D_OK, 4);
}

void dev9_SetTextureStageState(void) {
    uint32_t self = A32(0);
    uint32_t stage = A32(1);
    uint32_t type = A32(2);
    uint32_t val = A32(3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (stage < MAX_TEXTURE_STAGES && type < MAX_TSS) {
        if (ctx->texture_stage_states[stage][type] == val) {
            if (ctx->sb_rec) sb9_mark(ctx, SBK_TSS, stage * 64 + type, 1);
            g_state_cache.tss_skipped++;
            RET(D3D_OK, 4);
        }
        ctx->texture_stage_states[stage][type] = val;
        sb9_mark(ctx, SBK_TSS, stage * 64 + type, 1);
        g_state_cache.tss_written++;
    }
    RET(D3D_OK, 4);
}

void dev9_GetSamplerState(void) {
    uint32_t self = A32(0);
    uint32_t sampler = A32(1);
    uint32_t type = A32(2);
    uint32_t pVal = A32(3);
    if (!pVal) FAIL_RET(D3DERR_INVALIDCALL, 4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (sampler < MAX_SAMPLERS && type < MAX_SAMPLER_STATES) {
        MEM32(pVal) = ctx->sampler_states[sampler][type];
    } else {
        MEM32(pVal) = 0;
    }
    RET(D3D_OK, 4);
}

__attribute__((weak)) void hle_d3d9_metal_set_sampler_state(uint32_t stage, uint32_t type, uint32_t value) {
    (void)stage; (void)type; (void)value;
}

void dev9_SetSamplerState(void) {
    uint32_t self = A32(0);
    uint32_t sampler = A32(1);
    uint32_t type = A32(2);
    uint32_t val = A32(3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (sampler < MAX_SAMPLERS && type < MAX_SAMPLER_STATES) {
        if (ctx->sampler_states[sampler][type] != val) {
            ctx->sampler_states[sampler][type] = val;
            sb9_mark(ctx, SBK_SAMP, sampler * 16 + type, 1);
            g_state_cache.samp_written++;
        } else {
            if (ctx->sb_rec) sb9_mark(ctx, SBK_SAMP, sampler * 16 + type, 1);
            g_state_cache.samp_skipped++;
        }
    }
    /* The Metal backend currently maps every sampler stage onto one global
     * sampler. Push even an unchanged per-stage value: a later stage may have
     * changed that global state, and repeating the value must restore it. */
    hle_d3d9_metal_set_sampler_state(sampler, type, val);
    RET(D3D_OK, 4);
}

/* Public D3D9 docs: ValidateDevice(pNumPasses) asks the driver whether the
 * current texture-blend state can be done in hardware and how many passes it
 * needs. The HLE cannot validate texture-blend caps, so claiming "1 pass, OK"
 * would be a fake success. Reject with NOTAVAILABLE and leave the output
 * untouched; a NULL out-pointer is INVALIDCALL. */
void dev9_ValidateDevice(void) {
    uint32_t pPasses = A32(1);
    if (!pPasses) {
        fprintf(stderr, "[d3d9] ValidateDevice: NULL pNumPasses\n");
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }
    fprintf(stderr, "[d3d9] ValidateDevice: hardware pass validation not available\n");
    FAIL_RET(D3DERR_NOTAVAILABLE, 2);
}

/* Guest ABI: (this, PaletteNumber, PALETTEENTRY[256]). All 256 entries are
 * transferred; a palette number outside the D3D9 range is an invalid call. */
void dev9_SetPaletteEntries(void) {
    uint32_t self = A32(0), pal = A32(1), pEntries = A32(2);
    if (!pEntries || pal >= D3D9_MAX_PALETTES) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(ctx->palette[pal], hle_ptr(pEntries), D3D9_PALETTE_ENTRIES * 4);
    sb9_mark(ctx, SBK_PALETTE, pal, 1);
    RET(D3D_OK, 3);
}
void dev9_GetPaletteEntries(void) {
    uint32_t self = A32(0), pal = A32(1), pEntries = A32(2);
    if (!pEntries || pal >= D3D9_MAX_PALETTES) FAIL_RET(D3DERR_INVALIDCALL, 3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(hle_ptr(pEntries), ctx->palette[pal], D3D9_PALETTE_ENTRIES * 4);
    RET(D3D_OK, 3);
}
void dev9_SetCurrentTexturePalette(void) {
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(A32(0));
    ctx->current_texture_palette = A32(1);
    sb9_mark(ctx, SBK_CUR_PALETTE, 0, 1);
    RET(D3D_OK, 2);
}
void dev9_GetCurrentTexturePalette(void) {
    uint32_t pPal = A32(1);
    if (pPal) MEM32(pPal) = ((d3d9_device_ctx_t *)OBJ_CTX(A32(0)))->current_texture_palette;
    RET(D3D_OK, 2);
}

void dev9_SetScissorRect(void) {
    if (A32(1)) { int32_t *r = (int32_t *)hle_ptr(A32(1)); FT("SetScissorRect %d,%d-%d,%d\n", r[0], r[1], r[2], r[3]); }
    uint32_t self = A32(0);
    uint32_t pRect = A32(1);
    if (!pRect) FAIL_RET(D3DERR_INVALIDCALL, 2);
    D3DRECT *r = (D3DRECT *)hle_ptr(pRect);
    /* D3D9 rectangles have an inclusive upper-left and an exclusive lower-right
     * corner; left > right or top > bottom cannot describe a rendering area,
     * so the public method reports D3DERR_INVALIDCALL. An empty rect (equal
     * edges) is valid: it simply clips everything while the test is enabled. */
    if (r->x1 > r->x2 || r->y1 > r->y2) {
        fprintf(stderr, "[d3d9] SetScissorRect: inverted rect (%d,%d)-(%d,%d)\n",
                r->x1, r->y1, r->x2, r->y2);
        FAIL_RET(D3DERR_INVALIDCALL, 2);
    }
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(&ctx->scissor_rect, r, sizeof(D3DRECT));
    sb9_mark(ctx, SBK_SCISSOR, 0, 1);
    RET(D3D_OK, 2);
}

void dev9_GetScissorRect(void) {
    uint32_t self = A32(0);
    uint32_t pRect = A32(1);
    if (!pRect) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    memcpy(hle_ptr(pRect), &ctx->scissor_rect, sizeof(D3DRECT));
    RET(D3D_OK, 2);
}

void dev9_SetSoftwareVertexProcessing(void) {
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(A32(0));
    ctx->software_vertex_processing = A32(1) ? 1u : 0u;
    sb9_mark(ctx, SBK_SVP, 0, 1);
    RET(D3D_OK, 2);
}
void dev9_GetSoftwareVertexProcessing(void) {
    RET(((d3d9_device_ctx_t *)OBJ_CTX(A32(0)))->software_vertex_processing, 1);
}
void dev9_SetNPatchMode(void) {
    /* FLOAT nSegments is passed by value on the guest stack, not by pointer. */
    uint32_t bits = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(A32(0));
    memcpy(&ctx->n_patch_mode, &bits, sizeof ctx->n_patch_mode);
    sb9_mark(ctx, SBK_NPATCH, 0, 1);
    RET(D3D_OK, 2);
}
void dev9_GetNPatchMode(void) {
    uint32_t bits;
    memcpy(&bits, &((d3d9_device_ctx_t *)OBJ_CTX(A32(0)))->n_patch_mode, sizeof bits);
    RET(bits, 1);
}

static void mul_mat(const float *a, const float *b, float *out) {
    float r[16];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            r[i * 4 + j] = a[i * 4 + 0] * b[0 * 4 + j] +
                           a[i * 4 + 1] * b[1 * 4 + j] +
                           a[i * 4 + 2] * b[2 * 4 + j] +
                           a[i * 4 + 3] * b[3 * 4 + j];
        }
    }
    memcpy(out, r, sizeof(r));
}

/* ffp_light_payload_t / ffp_mat_payload_t / ffp_uniforms_payload_t are shared
 * with the Metal backend via d3d9_metal.h so both sides use the same sizeof.
 * The unified payload carries lighting (mat/lights/globalAmbient) and texture
 * stage transforms (view/proj/textureFactor/texTransform). */

static uint32_t fvf_stride(uint32_t fvf) {
    uint32_t s = 0;
    if (fvf & D3D9_FVF_XYZ) s += 12;
    else if (fvf & D3D9_FVF_XYZRHW) s += 16;
    if (fvf & D3D9_FVF_NORMAL) s += 12;
    if (fvf & D3D9_FVF_DIFFUSE) s += 4;
    if (fvf & D3D9_FVF_SPECULAR) s += 4;
    uint32_t tc = (fvf & D3D9_FVF_TEXCOUNT_MASK) >> D3D9_FVF_TEXCOUNT_SHIFT;
    s += tc * 8;
    return s ? s : 32;
}

/* Public D3D9: D3DRS_ALPHATESTENABLE is part of the output merger and applies
 * to translated pixel shaders too. The FFP generator already emits the
 * discard; add the same comparison to a translated ps_main before it returns.
 * The literal func/ref become part of the MSL, hence part of the pipeline
 * cache key, so a state change gets its own correct pipeline. */
static const char *d3d9_alpha_op(uint32_t func) {
    switch (func) {
    case 2: return "<";
    case 3: return "==";
    case 4: return "<=";
    case 5: return ">";
    case 6: return "!=";
    case 7: return ">=";
    default: return NULL;
    }
}
static void *create_ps_pipeline(d3d9_device_ctx_t *ctx, const char *vs_msl,
                                d3d9_shader_ctx_t *ps) {
    if (!hle_d3d9_gpu || !hle_d3d9_gpu->create_pipeline || !ps || !ps->msl) return NULL;
    const char *ps_msl = ps->msl;
    char *patched = NULL;
    if (ctx && ctx->render_states[D3DRS_ALPHATESTENABLE]) {
        uint32_t func = ctx->render_states[D3DRS_ALPHAFUNC];
        uint32_t ref = ctx->render_states[D3DRS_ALPHAREF] & 0xFFu;
        const char *op = d3d9_alpha_op(func);
        const char *ret = strstr(ps_msl, "return d3d9_pack(s);");
        if (ret) {
            char snippet[128];
            if (func == 1) snprintf(snippet, sizeof snippet, "discard_fragment();\n    ");
            else if (op) snprintf(snippet, sizeof snippet,
                                  "if (!(s.oC[0].a * 255.0f %s %.1ff)) discard_fragment();\n    ",
                                  op, (float)ref);
            else snippet[0] = 0;   /* D3DCMP_ALWAYS and the default need none */
            if (snippet[0]) {
                size_t pre = (size_t)(ret - ps_msl), sn = strlen(snippet);
                patched = (char *)malloc(strlen(ps_msl) + sn + 1);
                if (patched) {
                    memcpy(patched, ps_msl, pre);
                    memcpy(patched + pre, snippet, sn);
                    memcpy(patched + pre + sn, ret, strlen(ret) + 1);
                    ps_msl = patched;
                }
            }
        }
    }
    void *pipe = hle_d3d9_gpu->create_pipeline(vs_msl, ps_msl);
    free(patched);
    return pipe;
}

/* Element size for the declaration types the fixed-function generator accepts.
 * Anything else is reported as unsupported, never silently drawn. */
static uint32_t ffp_decl_type_size(uint32_t type) {
    static const uint8_t sz[18] = { 4, 8, 12, 16, 4, 4, 8, 16, 4, 8, 16, 4, 8, 4, 4, 4, 8, 0 };
    return type < 18 ? sz[type] : 0;
}

/* Translate a public IDirect3DVertexDeclaration9 into the equivalent FVF bits
 * understood by the FFP MSL generator. Public D3D9 allows either SetFVF or
 * SetVertexDeclaration; DrawPrimitiveUP previously only honoured SetFVF. */
static uint32_t ffp_decl_fvf(const D3DVERTEXELEMENT9 *e, uint32_t n, uint32_t *out_stride) {
    uint32_t fvf = 0, stride = 0;
    for (uint32_t i = 0; i < n; i++) {
        const D3DVERTEXELEMENT9 *q = &e[i];
        if (q->Stream == 0xFF || q->Type == D3DDECLTYPE_UNUSED) break;
        if (q->Stream != 0) continue;
        uint32_t sz = ffp_decl_type_size(q->Type);
        if (!sz) return 0;
        if ((uint32_t)q->Offset + sz > stride) stride = (uint32_t)q->Offset + sz;
        switch (q->Usage) {
        case D3DDECLUSAGE_POSITION:
            if (q->Type != D3DDECLTYPE_FLOAT3 || q->UsageIndex != 0) return 0;
            fvf |= D3D9_FVF_XYZ;
            break;
        case D3DDECLUSAGE_POSITIONT:
            if (q->Type != D3DDECLTYPE_FLOAT4 || q->UsageIndex != 0) return 0;
            fvf |= D3D9_FVF_XYZRHW;
            break;
        case D3DDECLUSAGE_NORMAL:
            if (q->Type != D3DDECLTYPE_FLOAT3 || q->UsageIndex != 0) return 0;
            fvf |= D3D9_FVF_NORMAL;
            break;
        case D3DDECLUSAGE_COLOR:
            if (q->Type != D3DDECLTYPE_D3DCOLOR) return 0;
            if (q->UsageIndex == 0) fvf |= D3D9_FVF_DIFFUSE;
            else if (q->UsageIndex == 1) fvf |= D3D9_FVF_SPECULAR;
            else return 0;
            break;
        case D3DDECLUSAGE_TEXCOORD:
            if (q->Type != D3DDECLTYPE_FLOAT2 || q->UsageIndex >= 8) return 0;
            fvf |= 1u << (D3D9_FVF_TEXCOUNT_SHIFT + q->UsageIndex);
            break;
        default:
            return 0;
        }
    }
    if (!(fvf & (D3D9_FVF_XYZ | D3D9_FVF_XYZRHW))) return 0;
    if (out_stride) *out_stride = stride;
    return fvf;
}

/* decl_elems/decl_n are the bound vertex declaration when no FVF is set. */
static void *ensure_ffp_pipeline_ex(d3d9_device_ctx_t *ctx, uint32_t *out_stride,
                                    const D3DVERTEXELEMENT9 *decl_elems, uint32_t decl_n) {
    uint32_t fvf = ctx->fvf;
    /* Construct vertex elements to set vertex decl for FVF */
    D3DVERTEXELEMENT9 elems[16];
    uint32_t nelems = 0;
    uint16_t off = 0;
    uint32_t decl_stride = 0;
    if (!fvf && decl_elems && decl_n) {
        fvf = ffp_decl_fvf(decl_elems, decl_n, &decl_stride);
        if (!fvf) {
            if (out_stride) *out_stride = 0;
            return NULL;
        }
        for (uint32_t i = 0; i < decl_n && nelems < 15; i++) {
            if (decl_elems[i].Stream == 0xFF || decl_elems[i].Type == D3DDECLTYPE_UNUSED) break;
            if (decl_elems[i].Stream == 0) elems[nelems++] = decl_elems[i];
        }
        if (out_stride) *out_stride = decl_stride;
    } else {
        if (!fvf) {
            if (out_stride) *out_stride = 0;
            return NULL;
        }
        if (out_stride) *out_stride = fvf_stride(fvf);
        if (fvf & D3D9_FVF_XYZ) {
            elems[nelems++] = (D3DVERTEXELEMENT9){ 0, off, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0 };
            off += 12;
        } else if (fvf & D3D9_FVF_XYZRHW) {
            elems[nelems++] = (D3DVERTEXELEMENT9){ 0, off, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0 };
            off += 16;
        }
        if (fvf & D3D9_FVF_NORMAL) {
            elems[nelems++] = (D3DVERTEXELEMENT9){ 0, off, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_NORMAL, 0 };
            off += 12;
        }
        if (fvf & D3D9_FVF_DIFFUSE) {
            elems[nelems++] = (D3DVERTEXELEMENT9){ 0, off, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0 };
            off += 4;
        }
        if (fvf & D3D9_FVF_SPECULAR) {
            elems[nelems++] = (D3DVERTEXELEMENT9){ 0, off, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 1 };
            off += 4;
        }
        uint32_t tc = (fvf & D3D9_FVF_TEXCOUNT_MASK) >> D3D9_FVF_TEXCOUNT_SHIFT;
        for (uint32_t i = 0; i < tc && i < 8; i++) {
            elems[nelems++] = (D3DVERTEXELEMENT9){ 0, off, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, (uint8_t)i };
            off += 8;
        }
    }
    elems[nelems] = (D3DVERTEXELEMENT9){ 0xFF, 0, D3DDECLTYPE_UNUSED, 0, 0, 0 };
    if (hle_d3d9_gpu && hle_d3d9_gpu->set_vertex_decl) {
        hle_d3d9_gpu->set_vertex_decl(elems, nelems);
    }

    /* tc is derived from the effective format (FVF or declaration). */
    uint32_t tc = (fvf & D3D9_FVF_TEXCOUNT_MASK) >> D3D9_FVF_TEXCOUNT_SHIFT;

    /* Build d3d9_ffp_desc_t */
    d3d9_ffp_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.fvf = fvf;

    d3d9_ffp_stage_t stages[8];
    memset(stages, 0, sizeof(stages));
    desc.stage_count = tc > 0 ? (tc > 8 ? 8 : tc) : (ctx->textures[0] ? 1 : 0);
    /* D3DTSS constant indices */
    #define TSS_COLORARG0 26u
    #define TSS_ALPHAARG0 27u
    #define TSS_RESULTARG 28u
    #define TSS_CONSTANT 32u
    #define TSS_TEXCOORDINDEX 11u
    #define TSS_TEXTURETRANSFORMFLAGS 24u
    #define TSS_BUMPENVMAT00 7u
    #define TSS_BUMPENVMAT01 8u
    #define TSS_BUMPENVMAT10 9u
    #define TSS_BUMPENVMAT11 10u
    #define TSS_BUMPENVLSCALE 22u
    #define TSS_BUMPENVLOFFSET 23u
    for (uint32_t i = 0; i < desc.stage_count; i++) {
        uint32_t cop = ctx->texture_stage_states[i][D3DTSS_COLOROP];
        uint32_t ca1 = ctx->texture_stage_states[i][D3DTSS_COLORARG1];
        uint32_t ca2 = ctx->texture_stage_states[i][D3DTSS_COLORARG2];
        uint32_t aop = ctx->texture_stage_states[i][D3DTSS_ALPHAOP];
        uint32_t aa1 = ctx->texture_stage_states[i][D3DTSS_ALPHAARG1];
        uint32_t aa2 = ctx->texture_stage_states[i][D3DTSS_ALPHAARG2];
        uint32_t ca0 = ctx->texture_stage_states[i][TSS_COLORARG0];
        uint32_t aa0 = ctx->texture_stage_states[i][TSS_ALPHAARG0];
        uint32_t res = ctx->texture_stage_states[i][TSS_RESULTARG];
        uint32_t tci = ctx->texture_stage_states[i][TSS_TEXCOORDINDEX];
        uint32_t ttf = ctx->texture_stage_states[i][TSS_TEXTURETRANSFORMFLAGS];
        uint32_t cst = ctx->texture_stage_states[i][TSS_CONSTANT];
        /* Public D3D9 (D3DTSS_COLOROP): stage 0 defaults to D3DTOP_MODULATE,
         * every higher stage to D3DTOP_DISABLE.  Deriving the default from
         * "a texture is bound" made stage 1+ silently modulate away the
         * previous stage's colour when an app never touched their op. */
        stages[i].color_op = cop ? cop : ((i == 0 && ctx->textures[i]) ? D3D9_TEXOP_MODULATE : D3D9_TEXOP_DISABLE);
        stages[i].color_arg0 = ca0 & 0x3Fu;
        stages[i].color_arg1 = ca1 & 0x3Fu;
        stages[i].color_arg2 = ca2 & 0x3Fu;
        /* Public D3D9 (D3DTSS_ALPHAOP): SELECTARG1 on stage 0, DISABLE above. */
        stages[i].alpha_op = aop ? aop : ((i == 0 && ctx->textures[i]) ? D3D9_TEXOP_SELECTARG1 : D3D9_TEXOP_DISABLE);
        stages[i].alpha_arg0 = aa0 & 0x3Fu;
        stages[i].alpha_arg1 = aa1 & 0x3Fu;
        stages[i].alpha_arg2 = aa2 & 0x3Fu;
        stages[i].result_arg = res ? res : D3D9_TA_CURRENT;
        stages[i].texcoord_index = tci;
        stages[i].texture_transform_flags = ttf;
        stages[i].constant = cst;
        /* bump params */
        uint32_t b00 = ctx->texture_stage_states[i][TSS_BUMPENVMAT00];
        uint32_t b01 = ctx->texture_stage_states[i][TSS_BUMPENVMAT01];
        uint32_t b10 = ctx->texture_stage_states[i][TSS_BUMPENVMAT10];
        uint32_t b11 = ctx->texture_stage_states[i][TSS_BUMPENVMAT11];
        memcpy(&stages[i].bumpenv_mat00, &b00, 4);
        memcpy(&stages[i].bumpenv_mat01, &b01, 4);
        memcpy(&stages[i].bumpenv_mat10, &b10, 4);
        memcpy(&stages[i].bumpenv_mat11, &b11, 4);
        uint32_t bls = ctx->texture_stage_states[i][TSS_BUMPENVLSCALE];
        uint32_t blo = ctx->texture_stage_states[i][TSS_BUMPENVLOFFSET];
        memcpy(&stages[i].bumpenv_lscale, &bls, 4);
        memcpy(&stages[i].bumpenv_loffset, &blo, 4);
    }
    desc.stages = stages;
    desc.texture_factor = ctx->render_states[D3DRS_TEXTUREFACTOR];
    /* world/view/proj */
    {
        float *w = (float *)&ctx->transforms[D3DTS_WORLD];
        float *v = (float *)&ctx->transforms[D3DTS_VIEW];
        float *p = (float *)&ctx->transforms[D3DTS_PROJECTION];
        /* identity fallback */
        int zw=1,zv=1,zp=1;
        for (int k=0;k<16;k++){ if(w[k]!=0)zw=0; if(v[k]!=0)zv=0; if(p[k]!=0)zp=0;}
        if (zw) { memset(desc.world_matrix,0,sizeof(desc.world_matrix)); desc.world_matrix[0]=desc.world_matrix[5]=desc.world_matrix[10]=desc.world_matrix[15]=1.0f; }
        else memcpy(desc.world_matrix, w, sizeof(desc.world_matrix));
        if (zv) { memset(desc.view_matrix,0,sizeof(desc.view_matrix)); desc.view_matrix[0]=desc.view_matrix[5]=desc.view_matrix[10]=desc.view_matrix[15]=1.0f; }
        else memcpy(desc.view_matrix, v, sizeof(desc.view_matrix));
        if (zp) { memset(desc.proj_matrix,0,sizeof(desc.proj_matrix)); desc.proj_matrix[0]=desc.proj_matrix[5]=desc.proj_matrix[10]=desc.proj_matrix[15]=1.0f; }
        else memcpy(desc.proj_matrix, p, sizeof(desc.proj_matrix));
    }
    for (uint32_t ti = 0; ti < 8; ti++) {
        float *t = (float *)&ctx->transforms[16 + ti];
        int z=1; for (int k=0;k<16;k++) if (t[k]!=0) z=0;
        if (z) { memset(desc.texture_transforms[ti],0,sizeof(desc.texture_transforms[ti])); desc.texture_transforms[ti][0]=desc.texture_transforms[ti][5]=desc.texture_transforms[ti][10]=desc.texture_transforms[ti][15]=1.0f; }
        else memcpy(desc.texture_transforms[ti], t, sizeof(desc.texture_transforms[ti]));
    }

    /* Fog */
    if (ctx->render_states[D3DRS_FOGENABLE]) {
        uint32_t fm = ctx->render_states[D3DRS_FOGTABLEMODE];
        if (!fm) fm = ctx->render_states[D3DRS_FOGVERTEXMODE];
        desc.fog_mode = fm ? fm : D3D9_FOG_LINEAR;
        /* Public D3D9: FOGTABLEMODE != 0 selects per-pixel (table) fog and
         * RANGEFOGENABLE switches vertex fog to the camera-to-vertex distance.
         * The generator in d3d9_ffp.c consumes both fields; leaving them zero
         * silently kept table/range fog on the plain vertex-fog path. */
        desc.fog_table_mode = ctx->render_states[D3DRS_FOGTABLEMODE];
        desc.range_fog_enable = ctx->render_states[D3DRS_RANGEFOGENABLE] ? 1u : 0u;
        uint32_t fcolor = ctx->render_states[D3DRS_FOGCOLOR];
        desc.fog_color = fcolor;
        uint32_t fstart = ctx->render_states[D3DRS_FOGSTART];
        uint32_t fend = ctx->render_states[D3DRS_FOGEND];
        uint32_t fdensity = ctx->render_states[D3DRS_FOGDENSITY];
        memcpy(&desc.fog_start, &fstart, 4);
        memcpy(&desc.fog_end, &fend, 4);
        memcpy(&desc.fog_density, &fdensity, 4);
    } else {
        desc.fog_mode = D3D9_FOG_NONE;
    }

    /* Alpha test */
    if (ctx->render_states[D3DRS_ALPHATESTENABLE]) {
        desc.alpha_test_enable = 1;
        uint32_t afunc = ctx->render_states[D3DRS_ALPHAFUNC];
        desc.alpha_func = afunc ? afunc : D3D9_CMP_ALWAYS;
        desc.alpha_ref = ctx->render_states[D3DRS_ALPHAREF] & 0xFFu;
    }

    /* Lighting — public D3D9 docs: XYZRHW (POSITIONT) vertices are
     * pre-transformed and lit vertices are not supported; FFP lighting
     * is forced off for XYZRHW regardless of D3DRS_LIGHTING. */
    desc.lighting = ctx->render_states[D3DRS_LIGHTING] ? 1u : 0u;
    if (fvf & D3D9_FVF_XYZRHW) desc.lighting = 0;
    desc.specular_enable = ctx->render_states[D3DRS_SPECULARENABLE] ? 1u : 0u;
    desc.local_viewer = ctx->render_states[D3DRS_LOCALVIEWER] ? 1u : 0u;
    desc.normalize_normals = ctx->render_states[D3DRS_NORMALIZENORMALS] ? 1u : 0u;
    desc.color_vertex = ctx->render_states[D3DRS_COLORVERTEX] ? 1u : 0u;
    desc.diff_mat_source = ctx->render_states[D3DRS_DIFFUSEMATERIALSOURCE];
    desc.spec_mat_source = ctx->render_states[D3DRS_SPECULARMATERIALSOURCE];
    desc.amb_mat_source = ctx->render_states[D3DRS_AMBIENTMATERIALSOURCE];
    desc.emiss_mat_source = ctx->render_states[D3DRS_EMISSIVEMATERIALSOURCE];

    /* Uniforms */
    ffp_uniforms_payload_t u;
    memset(&u, 0, sizeof(u));
    /* Global Ambient */
    uint32_t amb_c = ctx->render_states[D3DRS_AMBIENT];
    u.globalAmbient[0] = ((amb_c >> 16) & 0xFFu) / 255.0f;
    u.globalAmbient[1] = ((amb_c >> 8) & 0xFFu) / 255.0f;
    u.globalAmbient[2] = (amb_c & 0xFFu) / 255.0f;
    u.globalAmbient[3] = ((amb_c >> 24) & 0xFFu) / 255.0f;

    /* Material */
    const D3DMATERIAL9 *pMat = (const D3DMATERIAL9 *)ctx->material;
    memcpy(u.mat.diffuse, &pMat->Diffuse, 16);
    memcpy(u.mat.ambient, &pMat->Ambient, 16);
    memcpy(u.mat.specular, &pMat->Specular, 16);
    memcpy(u.mat.emissive, &pMat->Emissive, 16);
    u.mat.power_pad[0] = pMat->Power;

    /* Lights */
    for (uint32_t i = 0; i < 8; i++) {
        if (!ctx->light_enable[i] || !ctx->light_defined[i]) {
            u.lights[i].params2[3] = 0.0f; /* inactive */
            continue;
        }
        const D3DLIGHT9 *lt = (const D3DLIGHT9 *)ctx->lights[i];
        memcpy(u.lights[i].diffuse, &lt->Diffuse, 16);
        memcpy(u.lights[i].specular, &lt->Specular, 16);
        memcpy(u.lights[i].ambient, &lt->Ambient, 16);
        memcpy(u.lights[i].pos, &lt->Position, 12); u.lights[i].pos[3] = 1.0f;
        memcpy(u.lights[i].dir, &lt->Direction, 12); u.lights[i].dir[3] = 0.0f;
        u.lights[i].params1[0] = lt->Range;
        u.lights[i].params1[1] = lt->Falloff;
        u.lights[i].params1[2] = lt->Theta;
        u.lights[i].params1[3] = lt->Phi;
        u.lights[i].params2[0] = lt->Attenuation0;
        u.lights[i].params2[1] = lt->Attenuation1;
        u.lights[i].params2[2] = lt->Attenuation2;
        u.lights[i].params2[3] = (float)lt->Type;
    }
    /* Identity matrix by default */
    u.mvp[0] = u.mvp[5] = u.mvp[10] = u.mvp[15] = 1.0f;
    if (fvf & D3D9_FVF_XYZ) {
        /* MVP = Proj * View * World */
        const float *world = (const float *)&ctx->transforms[D3DTS_WORLD];
        const float *view = (const float *)&ctx->transforms[D3DTS_VIEW];
        const float *proj = (const float *)&ctx->transforms[D3DTS_PROJECTION];
        /* Check if identity */
        float w[16], v[16], p[16];
        memcpy(w, world, 64);
        memcpy(v, view, 64);
        memcpy(p, proj, 64);
        /* If all zeros, make identity */
        int zero_w = 1, zero_v = 1, zero_p = 1;
        for (int k = 0; k < 16; k++) {
            if (w[k] != 0.0f) zero_w = 0;
            if (v[k] != 0.0f) zero_v = 0;
            if (p[k] != 0.0f) zero_p = 0;
        }
        if (zero_w) w[0] = w[5] = w[10] = w[15] = 1.0f;
        if (zero_v) v[0] = v[5] = v[10] = v[15] = 1.0f;
        if (zero_p) p[0] = p[5] = p[10] = p[15] = 1.0f;
        memcpy(u.world, w, sizeof(u.world));
        memcpy(u.view, v, sizeof(u.view));
        memcpy(u.proj, p, sizeof(u.proj));

        float wv[16];
        mul_mat(w, v, wv);
        mul_mat(wv, p, u.mvp);
    } else {
        u.world[0] = u.world[5] = u.world[10] = u.world[15] = 1.0f;
        u.view[0] = u.view[5] = u.view[10] = u.view[15] = 1.0f;
        u.proj[0] = u.proj[5] = u.proj[10] = u.proj[15] = 1.0f;
    }
    {
        uint32_t tf = desc.texture_factor;
        u.textureFactor[0] = ((tf >> 16) & 0xFFu) / 255.0f;
        u.textureFactor[1] = ((tf >> 8) & 0xFFu) / 255.0f;
        u.textureFactor[2] = (tf & 0xFFu) / 255.0f;
        u.textureFactor[3] = ((tf >> 24) & 0xFFu) / 255.0f;
        for (uint32_t ti = 0; ti < 8; ti++) {
            memcpy(u.texTransform[ti], desc.texture_transforms[ti], sizeof(u.texTransform[ti]));
        }
    }
    uint32_t fc = desc.fog_color;
    u.fogColor[0] = ((fc >> 16) & 0xFFu) / 255.0f;
    u.fogColor[1] = ((fc >> 8) & 0xFFu) / 255.0f;
    u.fogColor[2] = (fc & 0xFFu) / 255.0f;
    u.fogColor[3] = ((fc >> 24) & 0xFFu) / 255.0f;
    u.fogStart = desc.fog_start;
    u.fogEnd = desc.fog_end;
    u.fogDensity = desc.fog_density;
    /* Viewport for XYZRHW screen-pixel→clip conversion in the shader. */
    u.viewportXYWH[0] = (float)ctx->viewport.X;
    u.viewportXYWH[1] = (float)ctx->viewport.Y;
    u.viewportXYWH[2] = (float)ctx->viewport.Width;
    u.viewportXYWH[3] = (float)ctx->viewport.Height;
    u.viewportZ[0] = ctx->viewport.MinZ;
    u.viewportZ[1] = ctx->viewport.MaxZ;
    u.viewportZ[2] = 0.0f;
    u.viewportZ[3] = 0.0f;

    if (hle_d3d9_gpu && hle_d3d9_gpu->set_ffp_uniforms) {
        hle_d3d9_gpu->set_ffp_uniforms(&u, sizeof(u));
    }

    char *msl = NULL; size_t len = 0; const char *err = NULL;
    int rc = d3d9_ffp_generate(&desc, &msl, &len, &err);
    if (rc != 0 || !msl) {
        return NULL;
    }
    void *pipe = NULL;
    if (hle_d3d9_gpu && hle_d3d9_gpu->create_pipeline) {
        /* A pixel shader bound without a vertex shader runs after the
         * fixed-function vertex stage (public D3D9 pipeline). Ignoring it
         * drew post-processing quads with fixed-function texturing instead. */
        d3d9_shader_ctx_t *ps = ctx->pixel_shader ? (d3d9_shader_ctx_t *)OBJ_CTX(ctx->pixel_shader) : NULL;
        if (ps && ps->msl) {
            size_t n = strlen(msl);
            char *mixed = (char *)malloc(n + 32);
            if (mixed) {
                memcpy(mixed, "// FFP_VS_FOR_PS\n", 17);
                memcpy(mixed + 17, msl, n + 1);
                pipe = create_ps_pipeline(ctx, mixed, ps);
                free(mixed);
            }
            if (!pipe) fprintf(stderr, "[d3d9] ERROR fixed-function vertex + pixel shader pipeline unavailable\n");
        } else if (ctx->pixel_shader) {
            fprintf(stderr, "[d3d9] ERROR pixel shader 0x%x has no translation; drawn without it\n", ctx->pixel_shader);
            pipe = hle_d3d9_gpu->create_pipeline(msl, msl);
        } else {
            pipe = hle_d3d9_gpu->create_pipeline(msl, msl);
        }
    }
    free(msl);
    return pipe;
}

/* Other draw paths keep their previous FVF-only behaviour. */
static void *ensure_ffp_pipeline(d3d9_device_ctx_t *ctx, uint32_t *out_stride) {
    return ensure_ffp_pipeline_ex(ctx, out_stride, NULL, 0);
}

static void *ensure_dynamic_ib(d3d9_device_ctx_t *ctx, uint32_t size) {
    if (ctx->dynamic_ib && ctx->dynamic_ib_size >= size) {
        return ctx->dynamic_ib;
    }
    if (ctx->dynamic_ib && hle_d3d9_gpu && hle_d3d9_gpu->destroy_buffer) {
        hle_d3d9_gpu->destroy_buffer(ctx->dynamic_ib);
        ctx->dynamic_ib = NULL;
        ctx->dynamic_ib_size = 0;
    }
    uint32_t alloc_sz = size < 4096 ? 4096 : size;
    if (hle_d3d9_gpu && hle_d3d9_gpu->create_buffer) {
        ctx->dynamic_ib = hle_d3d9_gpu->create_buffer(alloc_sz, 1);
        if (ctx->dynamic_ib) ctx->dynamic_ib_size = alloc_sz;
    }
    return ctx->dynamic_ib;
}

/* Public SM3 rule: vs_3_0/ps_3_0 may not be mixed with another shader model
 * or the fixed-function pipeline. major 0 denotes a null (FFP) shader. */

static int draw_shader_pair_invalid(d3d9_device_ctx_t *ctx, const char *caller) {
    uint32_t vm = 0, pm = 0;
    /* A stage without a bound shader is the fixed-function default; it is
     * handled by the shader-model helper itself, not by draw-time rejection
     * (a program may legitimately set only one stage). */
    if (!ctx->vertex_shader || !ctx->pixel_shader) return 0;
    if (ctx->vertex_shader) {
        d3d9_shader_ctx_t *vs = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->vertex_shader);
        if (vs && vs->tokens) vm = (vs->tokens[0] >> 8u) & 0xFu;
    }
    if (ctx->pixel_shader) {
        d3d9_shader_ctx_t *ps = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->pixel_shader);
        if (ps && ps->tokens) pm = (ps->tokens[0] >> 8u) & 0xFu;
    }
    char err[256] = {0};
    if (d3d9_shader_pair_valid(vm, pm, err, sizeof err)) return 0;
    /* The debug runtime refuses such pairs; the retail runtime does not
     * validate them at draw time. HLE_D3D9_RETAIL_PAIRS=1 selects the retail
     * behaviour: the draw goes ahead, reported once. */
    static int retail = -1;
    if (retail < 0) { const char *e = getenv("HLE_D3D9_RETAIL_PAIRS"); retail = e && *e == '1'; }
    if (retail) {
        static int told;
        if (!told++) fprintf(stderr, "[d3d9] %s: %s (drawn: retail runtime behaviour)\n", caller, err);
        return 0;
    }
    fprintf(stderr, "[d3d9] %s: %s\n", caller, err);
    return 1;
}

/* SetStreamSource OffsetInBytes (public D3D9): vertex i of stream 0 is fetched
 * at offset + i * stride. The offset is a byte offset and need not be a
 * multiple of the stride, so it is handed to the backend as-is; folding it
 * into vertexStart/baseVertex loses that byte precision and rejects legal
 * draws. The mock-GPU selftests do not link d3d9_metal.m. */
__attribute__((weak)) void hle_d3d9_metal_set_vertex_stream0(uint32_t offset, uint32_t stride) {
    (void)offset; (void)stride;
}
static int stream0_old_mode(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("HLE_STREAM0_OLD"); v = e && *e == '1'; }
    return v;
}
/* A/B diagnostic: restore the pre-a3b1a0f behaviour (offset folded into the
 * draw's vertex start) when HLE_STREAM0_OLD=1. */
static uint32_t stream0_fold_vertices(d3d9_device_ctx_t *ctx, uint32_t stride) {
    uint32_t off = ctx->streams[0].offset;
    if (!stream0_old_mode()) return 0;
    if (!off) return 0;
    if (stride && off % stride == 0) return off / stride;
    fprintf(stderr, "[d3d9] A/B stream0 offset %u not a multiple of stride %u\n", off, stride);
    return 0;
}
static void push_stream0(d3d9_device_ctx_t *ctx, uint32_t stride) {
    hle_d3d9_metal_set_vertex_stream0(stream0_old_mode() ? 0 : ctx->streams[0].offset, stride);
}

void dev9_DrawPrimitive(void) {
    FT("DrawPrimitive type %u start %u count %u\n", A32(1), A32(2), A32(3));
    if (g_ft_active) ft_draw_state((d3d9_device_ctx_t *)OBJ_CTX(A32(0)));
    if (g_ft_active) ft_before_draw(((d3d9_device_ctx_t *)OBJ_CTX(A32(0)))->render_target, A32(3) <= 2);
    /* (this, PrimitiveType, StartVertex, PrimitiveCount) */
    uint32_t self = A32(0);
    uint32_t type = A32(1);
    uint32_t start = A32(2);
    uint32_t count = A32(3);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);

    apply_render_state(ctx);
    apply_shader_resources(ctx);

    if (dev9_draw_blocked(ctx)) FAIL_RET(D3DERR_NOTAVAILABLE, 4);
    if (draw_shader_pair_invalid(ctx, "DrawPrimitive")) FAIL_RET(D3DERR_INVALIDCALL, 4);

    /* Public docs: non-indexed instancing is not hardware accelerated and is
     * not supported by this backend. Never report a false OK for it. */
    for (uint32_t i = 0; i < MAX_STREAMS; i++) {
        uint32_t f = ctx->streams[i].freq;
        if ((f & D3DSTREAMSOURCE_INDEXEDDATA) || (f & D3DSTREAMSOURCE_INSTANCEDATA)) {
            fprintf(stderr, "[d3d9] DrawPrimitive: non-indexed instancing is not supported\n");
            FAIL_RET(D3DERR_INVALIDCALL, 4);
        }
    }

    if (hle_d3d9_gpu && hle_d3d9_gpu->draw) {
        void *vb = NULL;
        uint32_t stride = 32;
        if (ctx->streams[0].vb) {
            d3d9_vb_ctx_t *vbc = (d3d9_vb_ctx_t *)OBJ_CTX(ctx->streams[0].vb);
            if (vbc) vb = vbc->gpu_buf;
            if (ctx->streams[0].stride) stride = ctx->streams[0].stride;
        }
        /* The FVF declaration has no explicit stream stride; its natural size
         * is the fallback. Publish offset/stride before any pipeline is built:
         * the Metal vertex descriptor is created inside create_pipeline(). */
        if (!ctx->streams[0].stride && ctx->fvf) stride = fvf_stride(ctx->fvf);
        push_stream0(ctx, stride);
        start += stream0_fold_vertices(ctx, stride);

        int use_ffp = 0;
        void *pipe = NULL;
        if (ctx->vertex_shader && ctx->pixel_shader) {
            d3d9_shader_ctx_t *vs = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->vertex_shader);
            d3d9_shader_ctx_t *ps = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->pixel_shader);
            if (vs && ps && vs->msl && ps->msl && hle_d3d9_gpu->create_pipeline) {
                pipe = create_ps_pipeline(ctx, vs->msl, ps);
            }
            if (!pipe) {
                fprintf(stderr, "[d3d9] DrawPrimitive: shader pipeline unavailable\n");
                FAIL_RET(D3DERR_INVALIDCALL, 4);
            }
        } else if (ctx->fvf) {
            use_ffp = 1;
            pipe = ensure_ffp_pipeline(ctx, NULL);
            if (!pipe) {
                fprintf(stderr, "[d3d9] DrawPrimitive: FFP pipeline unavailable (fvf=0x%x)\n", ctx->fvf);
                FAIL_RET(D3DERR_INVALIDCALL, 4);
            }
        }

        if (type == D3DPT_TRIANGLEFAN) {
            /* Expand TRIANGLEFAN to an index list; use 32-bit indices to avoid
             * truncation for large vertex ranges or 32-bit index sources. */
            uint32_t tris = d3d9_prim_triangle_count(type, count);
            uint32_t out_indices = 0;
            uint32_t idx_buf[3072];
            uint32_t *p_idx = idx_buf;
            if (tris * 3 > 3072) p_idx = (uint32_t *)malloc(tris * 3 * sizeof(uint32_t));
            if (p_idx && d3d9_prim_expand_nonindexed(type, start, count, p_idx, tris * 3, &out_indices) == 0 && out_indices > 0) {
                void *dyn_ib = ensure_dynamic_ib(ctx, out_indices * 4);
                if (dyn_ib && hle_d3d9_gpu->upload_buffer) {
                    hle_d3d9_gpu->upload_buffer(dyn_ib, 0, p_idx, out_indices * 4);
                    if (hle_d3d9_gpu->draw_indexed32) {
                        hle_d3d9_gpu->draw_indexed32(D3DPT_TRIANGLELIST, 0, 0, out_indices, pipe, vb, dyn_ib, stride);
                    } else if (hle_d3d9_gpu->draw_indexed) {
                        /* Fallback: 16-bit only when all indices fit. */
                        int fits16 = 1;
                        for (uint32_t k = 0; k < out_indices; k++) if (p_idx[k] > 0xFFFFu) { fits16 = 0; break; }
                        if (fits16) {
                            uint16_t *ib16 = (uint16_t *)malloc(out_indices * 2);
                            if (ib16) {
                                for (uint32_t k = 0; k < out_indices; k++) ib16[k] = (uint16_t)p_idx[k];
                                hle_d3d9_gpu->upload_buffer(dyn_ib, 0, ib16, out_indices * 2);
                                hle_d3d9_gpu->draw_indexed(D3DPT_TRIANGLELIST, 0, 0, out_indices, pipe, vb, dyn_ib, stride);
                                free(ib16);
                            }
                        } else {
                            fprintf(stderr, "[d3d9] DrawPrimitive: TRIANGLEFAN needs 32-bit indices\n");
                        }
                    }
                }
            }
            if (p_idx && p_idx != idx_buf) free(p_idx);
        } else {
            uint32_t vert_count = count;
            if (type == D3DPT_TRIANGLELIST) vert_count = count * 3;
            else if (type == D3DPT_TRIANGLESTRIP) vert_count = count + 2;
            else if (type == D3DPT_LINELIST) vert_count = count * 2;
            hle_d3d9_gpu->draw((int)type, start, vert_count, pipe, vb, stride);
        }
        (void)use_ffp;
    }
    RET(D3D_OK, 4);
}

void dev9_DrawIndexedPrimitive(void) {
    if (g_ft_active) ft_draw_state((d3d9_device_ctx_t *)OBJ_CTX(A32(0)));
    if (g_ft_active) ft_before_draw(((d3d9_device_ctx_t *)OBJ_CTX(A32(0)))->render_target, 0);
    FT("DrawIndexedPrimitive type %u base %d min %u num %u start %u count %u\n", A32(1), (int32_t)A32(2), A32(3), A32(4), A32(5), A32(6));
    /* (this, PrimitiveType, BaseVertexIndex, MinVertexIndex, NumVertices, startIndex, primCount) */
    uint32_t self = A32(0), type = A32(1), base = A32(2), min_vtx = A32(3), num_vtx = A32(4), start = A32(5), count = A32(6);
    (void)min_vtx;
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    apply_render_state(ctx);
    apply_shader_resources(ctx);
    if (dev9_draw_blocked(ctx)) FAIL_RET(D3DERR_NOTAVAILABLE, 7);
    if (draw_shader_pair_invalid(ctx, "DrawIndexedPrimitive")) FAIL_RET(D3DERR_INVALIDCALL, 7);

    void *vb = NULL, *ib = NULL;
    uint32_t stride = 32;
    if (ctx->streams[0].vb) {
        d3d9_vb_ctx_t *vbc = (d3d9_vb_ctx_t *)OBJ_CTX(ctx->streams[0].vb);
        if (vbc) vb = vbc->gpu_buf;
        if (ctx->streams[0].stride) stride = ctx->streams[0].stride;
    }
    d3d9_ib_ctx_t *ibc = NULL;
    if (ctx->indices) {
        ibc = (d3d9_ib_ctx_t *)OBJ_CTX(ctx->indices);
        if (ibc) ib = ibc->gpu_buf;
    }
    /* As in DrawPrimitive: the vertex descriptor is built during pipeline
     * creation, so the bound stream-0 byte offset and stride must be current
     * before create_pipeline()/ensure_ffp_pipeline() runs. */
    if (!ctx->streams[0].stride && ctx->fvf) stride = fvf_stride(ctx->fvf);
    push_stream0(ctx, stride);
    base += stream0_fold_vertices(ctx, stride);

    void *pipe = NULL;
    if (ctx->vertex_shader && ctx->pixel_shader) {
        d3d9_shader_ctx_t *vs = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->vertex_shader);
        d3d9_shader_ctx_t *ps = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->pixel_shader);
        if (vs && ps && vs->msl && ps->msl && hle_d3d9_gpu && hle_d3d9_gpu->create_pipeline) {
            pipe = create_ps_pipeline(ctx, vs->msl, ps);
        }
        if (!pipe) {
            fprintf(stderr, "[d3d9] DrawIndexedPrimitive: shader pipeline unavailable\n");
            FAIL_RET(D3DERR_INVALIDCALL, 7);
        }
    } else if (ctx->fvf) {
        pipe = ensure_ffp_pipeline(ctx, NULL);
        if (!pipe) {
            fprintf(stderr, "[d3d9] DrawIndexedPrimitive: FFP pipeline unavailable (fvf=0x%x)\n", ctx->fvf);
            FAIL_RET(D3DERR_INVALIDCALL, 7);
        }
    }
    if (!ib || !ibc) FAIL_RET(D3DERR_INVALIDCALL, 7);

    uint32_t idx_fmt = ibc->desc.Format;
    uint32_t idx_stride = (idx_fmt == D3DFMT_INDEX32) ? D3D9_PRIM_IDX32 : D3D9_PRIM_IDX16;

    /* Indexed instancing (public SetStreamSourceFreq + the indexed instancing
     * article): stream 0 carries INDEXEDDATA|numInstances, one stream > 0
     * carries INSTANCEDATA|1, and a vs_3_0 programmable pipeline is required.
     * Everything else is rejected with a log and the correct RET. */
    uint32_t inst_count = 0, inst_stream = 0xFFFFFFFFu, inst_stride = 0;
    void *inst_vb = NULL;
    int instanced = 0;
    for (uint32_t i = 0; i < MAX_STREAMS; i++) {
        uint32_t f = ctx->streams[i].freq;
        if (f & D3DSTREAMSOURCE_INDEXEDDATA) {
            inst_count = f & D3DSTREAMSOURCE_MASK;
            instanced = 1;
        } else if (f & D3DSTREAMSOURCE_INSTANCEDATA) {
            inst_stream = i;
            inst_stride = ctx->streams[i].stride;
            if (ctx->streams[i].vb) {
                d3d9_vb_ctx_t *ivbc = (d3d9_vb_ctx_t *)OBJ_CTX(ctx->streams[i].vb);
                if (ivbc) inst_vb = ivbc->gpu_buf;
            }
        }
    }
    if (instanced) {
        uint32_t vsmaj = 0;
        if (ctx->vertex_shader) {
            d3d9_shader_ctx_t *vs = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->vertex_shader);
            if (vs && vs->tokens) vsmaj = (vs->tokens[0] >> 8u) & 0xFFu;
        }
        if (type == D3DPT_TRIANGLEFAN || !ctx->vertex_shader || !ctx->pixel_shader ||
            vsmaj < 3 || !inst_count || inst_stream == 0xFFFFFFFFu || !inst_vb) {
            fprintf(stderr, "[d3d9] DrawIndexedPrimitive: instancing needs vs_3_0, an instance stream, "
                            "an instance count and no TRIANGLEFAN\n");
            FAIL_RET(D3DERR_INVALIDCALL, 7);
        }
        if (!hle_d3d9_gpu || !hle_d3d9_gpu->draw_indexed_instanced) {
            fprintf(stderr, "[d3d9] DrawIndexedPrimitive: backend has no instancing support\n");
            FAIL_RET(D3DERR_NOTAVAILABLE, 7);
        }
        uint32_t index_count = (type == D3DPT_TRIANGLELIST) ? count * 3u :
                               (type == D3DPT_TRIANGLESTRIP) ? count + 2u : count;
        hle_d3d9_gpu->draw_indexed_instanced((int)type, base, start, index_count, inst_count,
                                             pipe, vb, ib, stride, idx_fmt == D3DFMT_INDEX32,
                                             inst_stream, inst_vb, inst_stride);
        RET(D3D_OK, 7);
    }

    if (type == D3DPT_TRIANGLEFAN) {
        /* Expand indexed TRIANGLEFAN to a 32-bit index list to avoid
         * truncating large resolved vertex indices. */
        uint32_t tris = d3d9_prim_triangle_count(type, count);
        uint32_t out_indices = 0;
        uint32_t idx_buf[3072];
        uint32_t *p_idx = idx_buf;
        if (tris * 3 > 3072) p_idx = (uint32_t *)malloc(tris * 3 * sizeof(uint32_t));
        if (p_idx && d3d9_prim_expand_indexed(type, ibc->data, idx_stride, start, count,
                                              base, num_vtx ? num_vtx + base : 0xFFFFFFFFu,
                                              p_idx, tris * 3, &out_indices) == 0 && out_indices > 0) {
            void *dyn_ib = ensure_dynamic_ib(ctx, out_indices * 4);
            if (dyn_ib && hle_d3d9_gpu->upload_buffer) {
                hle_d3d9_gpu->upload_buffer(dyn_ib, 0, p_idx, out_indices * 4);
                if (hle_d3d9_gpu->draw_indexed32) {
                    hle_d3d9_gpu->draw_indexed32(D3DPT_TRIANGLELIST, 0, 0, out_indices, pipe, vb, dyn_ib, stride);
                } else if (hle_d3d9_gpu->draw_indexed) {
                    int fits16 = 1;
                    for (uint32_t k = 0; k < out_indices; k++) if (p_idx[k] > 0xFFFFu) { fits16 = 0; break; }
                    if (fits16) {
                        uint16_t *ib16 = (uint16_t *)malloc(out_indices * 2);
                        if (ib16) {
                            for (uint32_t k = 0; k < out_indices; k++) ib16[k] = (uint16_t)p_idx[k];
                            hle_d3d9_gpu->upload_buffer(dyn_ib, 0, ib16, out_indices * 2);
                            hle_d3d9_gpu->draw_indexed(D3DPT_TRIANGLELIST, 0, 0, out_indices, pipe, vb, dyn_ib, stride);
                            free(ib16);
                        }
                    } else {
                        fprintf(stderr, "[d3d9] DrawIndexedPrimitive: TRIANGLEFAN needs 32-bit indices\n");
                    }
                }
            }
        }
        if (p_idx && p_idx != idx_buf) free(p_idx);
    } else {
        uint32_t index_count = count;
        if (type == D3DPT_TRIANGLELIST) index_count = count * 3;
        else if (type == D3DPT_TRIANGLESTRIP) index_count = count + 2;

        if (idx_fmt == D3DFMT_INDEX32) {
            if (hle_d3d9_gpu && hle_d3d9_gpu->draw_indexed32)
                hle_d3d9_gpu->draw_indexed32((int)type, base, start, index_count, pipe, vb, ib, stride);
            else
                fprintf(stderr, "[d3d9] DrawIndexedPrimitive: 32-bit indices not supported by backend\n");
        } else {
            if (hle_d3d9_gpu && hle_d3d9_gpu->draw_indexed)
                hle_d3d9_gpu->draw_indexed((int)type, base, start, index_count, pipe, vb, ib, stride);
        }
    }
    RET(D3D_OK, 7);
}

void dev9_DrawPrimitiveUP(void) {
    { float *v = (float *)hle_ptr(A32(3)); FT("DrawPrimitiveUP type %u count %u stride %u v0 %.2f %.2f %.2f %.2f\n", A32(1), A32(2), A32(4), v ? v[0] : 0, v ? v[1] : 0, v ? v[2] : 0, v ? v[3] : 0); }
    /* (this, PrimitiveType, PrimitiveCount, pVertexStreamZeroData, VertexStreamZeroStride) */
    uint32_t self = A32(0);
    uint32_t type = A32(1);
    uint32_t prim_count = A32(2);
    uint32_t data_ptr = A32(3);
    uint32_t stride = A32(4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (g_ft_active) ft_draw_state(ctx);

    apply_render_state(ctx);
    apply_shader_resources(ctx);
    if (dev9_draw_blocked(ctx)) FAIL_RET(D3DERR_NOTAVAILABLE, 5);
    if (!prim_count || !stride || !data_ptr) RET(D3D_OK, 5);

    uint32_t vert_count = d3d9_prim_vertex_count(type, prim_count);
    if (!vert_count) FAIL_RET(D3DERR_INVALIDCALL, 5);

    uint32_t data_size = vert_count * stride;
    const uint8_t *verts = (const uint8_t *)hle_ptr(data_ptr);

    /* Create a temp GPU vertex buffer and upload the user-pointer data. */
    if (!hle_d3d9_gpu || !hle_d3d9_gpu->create_buffer || !hle_d3d9_gpu->upload_buffer) {
        fprintf(stderr, "[d3d9] DrawPrimitiveUP: GPU buffer API unavailable\n");
        FAIL_RET(D3DERR_NOTAVAILABLE, 5);
    }
    void *gpu_vb = hle_d3d9_gpu->create_buffer(data_size, 0);
    if (!gpu_vb) {
        fprintf(stderr, "[d3d9] DrawPrimitiveUP: create_buffer failed\n");
        FAIL_RET(D3DERR_OUTOFVIDEOMEMORY, 5);
    }
    hle_d3d9_gpu->upload_buffer(gpu_vb, 0, verts, data_size);

    /* Set up the pipeline (FFP or custom shader), same as DrawPrimitive.
     * DrawPrimitiveUP ignores SetStreamSource: its data starts at byte 0 of the
     * temporary buffer. Publish that fact before the pipeline is created. */
    void *pipe = NULL;
    uint32_t draw_stride = stride;
    hle_d3d9_metal_set_vertex_stream0(0, draw_stride);
    if (ctx->vertex_shader && ctx->pixel_shader) {
        d3d9_shader_ctx_t *vs = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->vertex_shader);
        d3d9_shader_ctx_t *ps = (d3d9_shader_ctx_t *)OBJ_CTX(ctx->pixel_shader);
        if (vs && ps && vs->msl && ps->msl && hle_d3d9_gpu->create_pipeline) {
            pipe = hle_d3d9_gpu->create_pipeline(vs->msl, ps->msl);
        }
        if (!pipe) {
            fprintf(stderr, "[d3d9] DrawPrimitiveUP: shader pipeline unavailable\n");
            hle_d3d9_gpu->destroy_buffer(gpu_vb);
            FAIL_RET(D3DERR_INVALIDCALL, 5);
        }
    } else {
        /* Public D3D9 allows the fixed-function vertex format to come from a
         * bound IDirect3DVertexDeclaration9 instead of SetFVF. DrawPrimitiveUP
         * previously only looked at ctx->fvf: with a declaration and FVF 0 it
         * drew with a NULL pipeline (dropped by the backend) yet returned OK. */
        const D3DVERTEXELEMENT9 *decl_elems = NULL;
        uint32_t decl_n = 0;
        if (!ctx->fvf && ctx->vertex_decl) {
            d3d9_decl_ctx_t *d = (d3d9_decl_ctx_t *)OBJ_CTX(ctx->vertex_decl);
            if (d) { decl_elems = d->elements; decl_n = d->num_elements; }
        }
        uint32_t ffp_stride = 0;
        pipe = ensure_ffp_pipeline_ex(ctx, &ffp_stride, decl_elems, decl_n);
        if (ffp_stride && !draw_stride) draw_stride = ffp_stride;
        if (!pipe) {
            fprintf(stderr, "[d3d9] DrawPrimitiveUP: no fixed-function pipeline "
                    "(fvf=0x%x, decl=0x%x, elements=%u); unsupported vertex format\n",
                    ctx->fvf, ctx->vertex_decl, decl_n);
            hle_d3d9_gpu->destroy_buffer(gpu_vb);
            FAIL_RET(D3DERR_INVALIDCALL, 5);
        }
    }

    /* Draw. */
    if (type == D3DPT_TRIANGLEFAN) {
        uint32_t tris = d3d9_prim_triangle_count(type, prim_count);
        uint32_t out_indices = 0;
        uint32_t idx_buf[3072];
        uint32_t *p_idx = idx_buf;
        if (tris * 3 > 3072) p_idx = (uint32_t *)malloc(tris * 3 * sizeof(uint32_t));
        if (p_idx && d3d9_prim_expand_nonindexed(type, 0, vert_count, p_idx, tris * 3, &out_indices) == 0 && out_indices > 0) {
            void *dyn_ib = ensure_dynamic_ib(ctx, out_indices * 4);
            if (dyn_ib && hle_d3d9_gpu->upload_buffer) {
                hle_d3d9_gpu->upload_buffer(dyn_ib, 0, p_idx, out_indices * 4);
                if (hle_d3d9_gpu->draw_indexed32) {
                    hle_d3d9_gpu->draw_indexed32(D3DPT_TRIANGLELIST, 0, 0, out_indices, pipe, gpu_vb, dyn_ib, draw_stride);
                }
            }
        }
        if (p_idx && p_idx != idx_buf) free(p_idx);
    } else {
        if (hle_d3d9_gpu->draw) {
            hle_d3d9_gpu->draw((int)type, 0, vert_count, pipe, gpu_vb, draw_stride);
        }
    }

    hle_d3d9_gpu->destroy_buffer(gpu_vb);
    RET(D3D_OK, 5);
}

void dev9_DrawIndexedPrimitiveUP(void) {
    FT("DrawIndexedPrimitiveUP type %u num %u count %u stride %u\n", A32(1), A32(3), A32(4), A32(7));
    /* (this, PrimitiveType, MinVertexIndex, NumVertices, PrimitiveCount, pIndexData, IndexDataFormat, pVertexStreamZeroData, VertexStreamZeroStride) */
    RET(D3D_OK, 9);
}

/* ProcessVertices: fixed-function vertex processing of stream 0 into a vertex
 * buffer (public IDirect3DDevice9::ProcessVertices). Position is transformed
 * by World * View * Projection; a POSITIONT/XYZRHW destination gets the
 * viewport-mapped (x, y, z, 1/w), a POSITION destination the clip-space
 * position. Every other destination element is copied from the source element
 * with the same usage, usage index and type, else zeroed. A bound vertex
 * shader is not emulated here: that is reported, never faked. */
#define PV_FVF_XYZ      0x002u
#define PV_FVF_XYZRHW   0x004u
#define PV_FVF_POSMASK  0x00Eu
#define PV_FVF_NORMAL   0x010u
#define PV_FVF_DIFFUSE  0x040u
#define PV_FVF_SPECULAR 0x080u
#define PV_FVF_TEXMASK  0xF00u

static uint32_t pv_type_size(uint32_t t) {
    static const uint8_t sz[8] = { 4, 8, 12, 16, 4, 4, 4, 8 };
    return t < 8 ? sz[t] : 0;
}

/* Builds the element list for an FVF (plain XYZ/XYZRHW layouts only).
 * Returns the stride, or 0 when the FVF is not supported. */
static uint32_t pv_fvf_layout(uint32_t fvf, D3DVERTEXELEMENT9 *e, uint32_t *n) {
    uint32_t pos = fvf & PV_FVF_POSMASK, off = 0, k = 0;
    if (fvf & ~(PV_FVF_POSMASK | PV_FVF_NORMAL | PV_FVF_DIFFUSE | PV_FVF_SPECULAR | PV_FVF_TEXMASK)) return 0;
    if (pos == PV_FVF_XYZ) {
        e[k++] = (D3DVERTEXELEMENT9){ 0, (uint16_t)off, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0 }; off += 12;
    } else if (pos == PV_FVF_XYZRHW) {
        e[k++] = (D3DVERTEXELEMENT9){ 0, (uint16_t)off, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITIONT, 0 }; off += 16;
    } else return 0;
    if (fvf & PV_FVF_NORMAL) { e[k++] = (D3DVERTEXELEMENT9){ 0, (uint16_t)off, D3DDECLTYPE_FLOAT3, 0, 3, 0 }; off += 12; }
    if (fvf & PV_FVF_DIFFUSE) { e[k++] = (D3DVERTEXELEMENT9){ 0, (uint16_t)off, 4, 0, 10, 0 }; off += 4; }
    if (fvf & PV_FVF_SPECULAR) { e[k++] = (D3DVERTEXELEMENT9){ 0, (uint16_t)off, 4, 0, 10, 1 }; off += 4; }
    for (uint32_t t = 0; t < ((fvf & PV_FVF_TEXMASK) >> 8); t++) {
        e[k++] = (D3DVERTEXELEMENT9){ 0, (uint16_t)off, D3DDECLTYPE_FLOAT2, 0, 5, (uint8_t)t }; off += 8;
    }
    *n = k;
    return off;
}

static uint32_t pv_decl_layout(const d3d9_decl_ctx_t *d, D3DVERTEXELEMENT9 *e, uint32_t *n) {
    uint32_t k = 0, stride = 0;
    for (uint32_t i = 0; i < d->num_elements && k < 32; i++) {
        if (d->elements[i].Stream != 0) continue;
        uint32_t sz = pv_type_size(d->elements[i].Type);
        e[k++] = d->elements[i];
        if (d->elements[i].Offset + sz > stride) stride = d->elements[i].Offset + sz;
    }
    *n = k;
    return stride;
}

void dev9_ProcessVertices(void) {
    /* (this, SrcStartIndex, DestIndex, VertexCount, pDestBuffer, pVertexDecl, Flags) */
    uint32_t self = A32(0), src_start = A32(1), dst_index = A32(2), count = A32(3);
    uint32_t pDest = A32(4), pDecl = A32(5);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    D3DVERTEXELEMENT9 se[32], de[32];
    uint32_t sn = 0, dn = 0, sstride, dstride;

    if (ctx->vertex_shader) {
        fprintf(stderr, "[d3d9] ProcessVertices: a bound vertex shader is not emulated\n");
        FAIL_RET(D3DERR_NOTAVAILABLE, 7);
    }
    if (!ctx->streams[0].vb || !pDest) FAIL_RET(D3DERR_INVALIDCALL, 7);
    d3d9_vb_ctx_t *svb = (d3d9_vb_ctx_t *)OBJ_CTX(ctx->streams[0].vb);
    d3d9_vb_ctx_t *dvb = (d3d9_vb_ctx_t *)OBJ_CTX(pDest);
    if (!svb || !dvb || !svb->data || !dvb->data) FAIL_RET(D3DERR_INVALIDCALL, 7);

    if (ctx->vertex_decl) {
        d3d9_decl_ctx_t *dc = (d3d9_decl_ctx_t *)OBJ_CTX(ctx->vertex_decl);
        sstride = dc ? pv_decl_layout(dc, se, &sn) : 0;
    } else {
        sstride = pv_fvf_layout(ctx->fvf, se, &sn);
    }
    if (pDecl) {
        d3d9_decl_ctx_t *dc = (d3d9_decl_ctx_t *)OBJ_CTX(pDecl);
        dstride = dc ? pv_decl_layout(dc, de, &dn) : 0;
    } else {
        dstride = pv_fvf_layout(dvb->desc.FVF, de, &dn);
    }
    if (!sstride || !dstride) FAIL_RET(D3DERR_INVALIDCALL, 7);
    if (ctx->streams[0].stride && ctx->streams[0].stride < sstride) FAIL_RET(D3DERR_INVALIDCALL, 7);
    uint32_t step = ctx->streams[0].stride ? ctx->streams[0].stride : sstride;
    if (count == 0) RET(D3D_OK, 7);
    if ((uint64_t)ctx->streams[0].offset + (uint64_t)(src_start + count) * step > svb->desc.Size ||
        (uint64_t)(dst_index + count) * dstride > dvb->desc.Size) FAIL_RET(D3DERR_INVALIDCALL, 7);

    const D3DVERTEXELEMENT9 *sp = NULL;
    for (uint32_t i = 0; i < sn; i++)
        if ((se[i].Usage == D3DDECLUSAGE_POSITION || se[i].Usage == D3DDECLUSAGE_POSITIONT) && se[i].UsageIndex == 0) { sp = &se[i]; break; }
    if (!sp || (sp->Type != D3DDECLTYPE_FLOAT3 && sp->Type != D3DDECLTYPE_FLOAT4)) FAIL_RET(D3DERR_INVALIDCALL, 7);

    /* M = World * View * Projection (row vectors, as in D3D). */
    const D3DMATRIX *W = &ctx->transforms[256], *V = &ctx->transforms[2], *P = &ctx->transforms[3];
    float WV[4][4], M[4][4];
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
        float a = 0; for (int k = 0; k < 4; k++) a += W->m[i][k] * V->m[k][j];
        WV[i][j] = a;
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
        float a = 0; for (int k = 0; k < 4; k++) a += WV[i][k] * P->m[k][j];
        M[i][j] = a;
    }

    for (uint32_t v = 0; v < count; v++) {
        const uint8_t *src = svb->data + ctx->streams[0].offset + (uint64_t)(src_start + v) * step;
        uint8_t *dst = dvb->data + (uint64_t)(dst_index + v) * dstride;
        memset(dst, 0, dstride);
        float in[4] = { 0, 0, 0, 1 }, out[4];
        memcpy(in, src + sp->Offset, sp->Type == D3DDECLTYPE_FLOAT4 ? 12 : 12);
        if (sp->Type == D3DDECLTYPE_FLOAT4) memcpy(&in[3], src + sp->Offset + 12, 4);
        int pre = sp->Usage == D3DDECLUSAGE_POSITIONT;   /* already transformed */
        for (int j = 0; j < 4; j++)
            out[j] = pre ? in[j] : in[0] * M[0][j] + in[1] * M[1][j] + in[2] * M[2][j] + in[3] * M[3][j];
        for (uint32_t i = 0; i < dn; i++) {
            uint8_t *d = dst + de[i].Offset;
            uint32_t sz = pv_type_size(de[i].Type);
            if (de[i].Usage == D3DDECLUSAGE_POSITIONT || (de[i].Usage == D3DDECLUSAGE_POSITION && de[i].UsageIndex == 0)) {
                float r[4];
                if (de[i].Usage == D3DDECLUSAGE_POSITIONT && !pre) {
                    /* POSITION source → POSITIONT dest: clip → viewport. */
                    float rhw = out[3] != 0.0f ? 1.0f / out[3] : 1.0f;
                    r[0] = (float)ctx->viewport.X + (out[0] * rhw * 0.5f + 0.5f) * (float)ctx->viewport.Width;
                    r[1] = (float)ctx->viewport.Y + (1.0f - (out[1] * rhw * 0.5f + 0.5f)) * (float)ctx->viewport.Height;
                    r[2] = ctx->viewport.MinZ + out[2] * rhw * (ctx->viewport.MaxZ - ctx->viewport.MinZ);
                    r[3] = rhw;
                } else if (de[i].Usage == D3DDECLUSAGE_POSITION && pre) {
                    /* POSITIONT source → POSITION dest: viewport → clip. */
                    float w_clip = out[3] != 0.0f ? 1.0f / out[3] : 1.0f;
                    float z_range = ctx->viewport.MaxZ - ctx->viewport.MinZ;
                    float x_ndc = 2.0f * (out[0] - (float)ctx->viewport.X) / (float)ctx->viewport.Width - 1.0f;
                    float y_ndc = 1.0f - 2.0f * (out[1] - (float)ctx->viewport.Y) / (float)ctx->viewport.Height;
                    /* D3D9 (like Metal) clips z in [0, 1]; the OpenGL-style
                     * 2*z-1 remap made every pre-transformed z < 0.5 vanish. */
                    float z_ndc = z_range != 0.0f ?
                                  (out[2] - ctx->viewport.MinZ) / z_range : out[2];
                    r[0] = x_ndc * w_clip;
                    r[1] = y_ndc * w_clip;
                    r[2] = z_ndc * w_clip;
                    r[3] = w_clip;
                } else {
                    memcpy(r, out, sizeof r);
                }
                memcpy(d, r, sz < 16 ? sz : 16);
                continue;
            }
            for (uint32_t k = 0; k < sn; k++)
                if (se[k].Usage == de[i].Usage && se[k].UsageIndex == de[i].UsageIndex && se[k].Type == de[i].Type) {
                    memcpy(d, src + se[k].Offset, sz);
                    break;
                }
        }
    }
    /* ProcessVertices writes the destination VB without a guest Lock/Unlock,
     * so the backend's GPU buffer would keep the old bytes. Upload the range
     * we just produced, exactly as vb9_Unlock does. */
    if (dvb->gpu_buf && hle_d3d9_gpu && hle_d3d9_gpu->upload_buffer) {
        uint32_t off = dst_index * dstride, len = count * dstride;
        uint32_t bytes = dvb->desc.Size ? dvb->desc.Size : 16;
        if (off > bytes) off = bytes;
        if (off + len > bytes) len = bytes - off;
        if (len) hle_d3d9_gpu->upload_buffer(dvb->gpu_buf, off, dvb->data + off, len);
    }
    RET(D3D_OK, 7);
}
void dev9_CreateVertexDeclaration(void);

void dev9_SetVertexDeclaration(void) {
    FT("SetVertexDeclaration 0x%x\n", A32(1));
    uint32_t self = A32(0);
    uint32_t pDecl = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->vertex_decl = pDecl;
    sb9_mark(ctx, SBK_DECL, 0, 1);
    RET(D3D_OK, 2);
}

void dev9_GetVertexDeclaration(void) {
    uint32_t self = A32(0);
    uint32_t ppDecl = A32(1);
    if (!ppDecl) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    MEM32(ppDecl) = ctx->vertex_decl;
    if (ctx->vertex_decl) MEM32(ctx->vertex_decl + 4)++;
    RET(D3D_OK, 2);
}

void dev9_SetFVF(void) {
    FT("SetFVF 0x%x\n", A32(1));
    uint32_t self = A32(0);
    uint32_t fvf = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->fvf = fvf;
    sb9_mark(ctx, SBK_FVF, 0, 1);
    RET(D3D_OK, 2);
}

void dev9_GetFVF(void) {
    uint32_t self = A32(0);
    uint32_t pFvf = A32(1);
    if (!pFvf) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    MEM32(pFvf) = ctx->fvf;
    RET(D3D_OK, 2);
}

void dev9_CreateVertexShader(void);

void dev9_SetVertexShader(void) {
    FT("SetVertexShader 0x%x\n", A32(1));
    uint32_t self = A32(0);
    uint32_t pShader = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->vertex_shader = pShader;
    sb9_mark(ctx, SBK_VS, 0, 1);
    RET(D3D_OK, 2);
}

void dev9_GetVertexShader(void) {
    uint32_t self = A32(0);
    uint32_t ppShader = A32(1);
    if (!ppShader) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    MEM32(ppShader) = ctx->vertex_shader;
    if (ctx->vertex_shader) MEM32(ctx->vertex_shader + 4)++;
    RET(D3D_OK, 2);
}

void dev9_SetVertexShaderConstantF(void) {
    FT("SetVertexShaderConstantF c%u n %u\n", A32(1), A32(3));
    uint32_t self = A32(0);
    uint32_t start = A32(1);
    uint32_t pData = A32(2);
    uint32_t count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (start < MAX_VS_CONST_F) {
        uint32_t n = count;
        if (start + n > MAX_VS_CONST_F) n = MAX_VS_CONST_F - start;
        memcpy(&ctx->vs_const_f[start], hle_ptr(pData), n * 16);
        sb9_mark(ctx, SBK_VSF, start, n);
    }
    RET(D3D_OK, 4);
}

void dev9_GetVertexShaderConstantF(void) {
    uint32_t self = A32(0);
    uint32_t start = A32(1);
    uint32_t pData = A32(2);
    uint32_t count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (start < MAX_VS_CONST_F) {
        uint32_t n = count;
        if (start + n > MAX_VS_CONST_F) n = MAX_VS_CONST_F - start;
        memcpy(hle_ptr(pData), &ctx->vs_const_f[start], n * 16);
    }
    RET(D3D_OK, 4);
}

void dev9_SetVertexShaderConstantI(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_VS_CONST_I) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_VS_CONST_I - start) n = D3D9_MAX_VS_CONST_I - start;
    memcpy(&((d3d9_device_ctx_t *)OBJ_CTX(self))->vs_const_i[start], hle_ptr(pData), n * 16);
    sb9_mark((d3d9_device_ctx_t *)OBJ_CTX(self), SBK_VSI, start, n);
    RET(D3D_OK, 4);
}
void dev9_GetVertexShaderConstantI(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_VS_CONST_I) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_VS_CONST_I - start) n = D3D9_MAX_VS_CONST_I - start;
    memcpy(hle_ptr(pData), &((d3d9_device_ctx_t *)OBJ_CTX(self))->vs_const_i[start], n * 16);
    RET(D3D_OK, 4);
}
void dev9_SetVertexShaderConstantB(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_VS_CONST_B) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_VS_CONST_B - start) n = D3D9_MAX_VS_CONST_B - start;
    memcpy(&((d3d9_device_ctx_t *)OBJ_CTX(self))->vs_const_b[start], hle_ptr(pData), n * 4);
    sb9_mark((d3d9_device_ctx_t *)OBJ_CTX(self), SBK_VSB, start, n);
    RET(D3D_OK, 4);
}
void dev9_GetVertexShaderConstantB(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_VS_CONST_B) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_VS_CONST_B - start) n = D3D9_MAX_VS_CONST_B - start;
    memcpy(hle_ptr(pData), &((d3d9_device_ctx_t *)OBJ_CTX(self))->vs_const_b[start], n * 4);
    RET(D3D_OK, 4);
}

void dev9_SetStreamSource(void) {
    FT("SetStreamSource %u vb 0x%x off %u stride %u\n", A32(1), A32(2), A32(3), A32(4));
    uint32_t self = A32(0);
    uint32_t stream = A32(1);
    uint32_t pData = A32(2);
    uint32_t offset = A32(3);
    uint32_t stride = A32(4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (stream < MAX_STREAMS) {
        if (offset != 0) {
        }
        if (ctx->streams[stream].vb != pData) {
            bind_ref(pData);
            uint32_t old = ctx->streams[stream].vb;
            ctx->streams[stream].vb = pData;
            bind_unref(old);
        }
        ctx->streams[stream].offset = offset;
        ctx->streams[stream].stride = stride;
        sb9_mark(ctx, SBK_STREAM, stream, 1);
    }
    RET(D3D_OK, 5);
}

void dev9_GetStreamSource(void) {
    uint32_t self = A32(0);
    uint32_t stream = A32(1);
    uint32_t ppData = A32(2);
    uint32_t pOffset = A32(3);
    uint32_t pStride = A32(4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (stream < MAX_STREAMS) {
        if (ppData) {
            MEM32(ppData) = ctx->streams[stream].vb;
            if (ctx->streams[stream].vb) MEM32(ctx->streams[stream].vb + 4)++;
        }
        if (pOffset) MEM32(pOffset) = ctx->streams[stream].offset;
        if (pStride) MEM32(pStride) = ctx->streams[stream].stride;
    }
    RET(D3D_OK, 5);
}

void dev9_SetStreamSourceFreq(void) {
    /* (this, StreamNumber, Setting) - public d3d9.h / SetStreamSourceFreq.
     * High two bits select indexed / instanced data; low bits are the count
     * (INDEXEDDATA) or divisor (INSTANCEDATA). See public d3d9types.h:
     *   D3DSTREAMSOURCE_INDEXEDDATA  (1u << 30)
     *   D3DSTREAMSOURCE_INSTANCEDATA (2u << 30)
     * Plain values are frequency dividers and are stored unchanged. */
    uint32_t self = A32(0), stream = A32(1), setting = A32(2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (!ctx || stream >= MAX_STREAMS) {
        fprintf(stderr, "[d3d9] SetStreamSourceFreq: invalid stream %u\n", stream);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    uint32_t kind = setting & 0xC0000000u;
    uint32_t low  = setting & D3DSTREAMSOURCE_MASK;
    if (kind == D3DSTREAMSOURCE_INDEXEDDATA) {
        /* Public docs: index data must be in stream 0 with a nonzero count. */
        if (stream != 0 || low == 0) {
            fprintf(stderr, "[d3d9] SetStreamSourceFreq: INDEXEDDATA requires stream 0 and count>0 (%u, %u)\n",
                    stream, low);
            FAIL_RET(D3DERR_INVALIDCALL, 3);
        }
    } else if (kind == D3DSTREAMSOURCE_INSTANCEDATA) {
        /* Instance data lives in a stream > 0 with a divisor of 1. */
        if (stream == 0 || low != 1) {
            fprintf(stderr, "[d3d9] SetStreamSourceFreq: INSTANCEDATA requires stream>0 and divisor 1 (%u, %u)\n",
                    stream, low);
            FAIL_RET(D3DERR_INVALIDCALL, 3);
        }
    } else if (kind != 0) {
        fprintf(stderr, "[d3d9] SetStreamSourceFreq: reserved frequency bits set (0x%x)\n", setting);
        FAIL_RET(D3DERR_INVALIDCALL, 3);
    }
    ctx->streams[stream].freq = setting;
    sb9_mark(ctx, SBK_FREQ, stream, 1);
    RET(D3D_OK, 3);
}

void dev9_GetStreamSourceFreq(void) {
    uint32_t self = A32(0), stream = A32(1), pSetting = A32(2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (pSetting) {
        MEM32(pSetting) = (ctx && stream < MAX_STREAMS) ? ctx->streams[stream].freq : 0;
    }
    RET(D3D_OK, 3);
}

void dev9_SetIndices(void) {
    uint32_t self = A32(0);
    uint32_t pIndices = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (ctx->indices != pIndices) {
        bind_ref(pIndices);
        uint32_t old = ctx->indices;
        ctx->indices = pIndices;
        bind_unref(old);
    }
    sb9_mark(ctx, SBK_INDICES, 0, 1);
    RET(D3D_OK, 2);
}

void dev9_GetIndices(void) {
    uint32_t self = A32(0);
    uint32_t ppIndices = A32(1);
    if (!ppIndices) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    MEM32(ppIndices) = ctx->indices;
    if (ctx->indices) MEM32(ctx->indices + 4)++;
    RET(D3D_OK, 2);
}

void dev9_CreatePixelShader(void);

void dev9_SetPixelShader(void) {
    FT("SetPixelShader 0x%x\n", A32(1));
    uint32_t self = A32(0);
    uint32_t pShader = A32(1);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    ctx->pixel_shader = pShader;
    sb9_mark(ctx, SBK_PS, 0, 1);
    RET(D3D_OK, 2);
}

void dev9_GetPixelShader(void) {
    uint32_t self = A32(0);
    uint32_t ppShader = A32(1);
    if (!ppShader) FAIL_RET(D3DERR_INVALIDCALL, 2);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    MEM32(ppShader) = ctx->pixel_shader;
    if (ctx->pixel_shader) MEM32(ctx->pixel_shader + 4)++;
    RET(D3D_OK, 2);
}

void dev9_SetPixelShaderConstantF(void) {
    if (A32(2)) { float *f = (float *)hle_ptr(A32(2)); uint32_t n = A32(3);
        FT("SetPixelShaderConstantF c%u n %u: %.3f %.3f %.3f %.3f%s\n", A32(1), n, f[0], f[1], f[2], f[3], n > 1 ? " ..." : "");
        for (uint32_t k = 1; k < n && k < 8; k++) FT("    c%u: %.3f %.3f %.3f %.3f\n", A32(1) + k, f[4*k], f[4*k+1], f[4*k+2], f[4*k+3]); }
    uint32_t self = A32(0);
    uint32_t start = A32(1);
    uint32_t pData = A32(2);
    uint32_t count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (start < MAX_PS_CONST_F) {
        uint32_t n = count;
        if (start + n > MAX_PS_CONST_F) n = MAX_PS_CONST_F - start;
        memcpy(&ctx->ps_const_f[start], hle_ptr(pData), n * 16);
        sb9_mark(ctx, SBK_PSF, start, n);
    }
    RET(D3D_OK, 4);
}

void dev9_GetPixelShaderConstantF(void) {
    uint32_t self = A32(0);
    uint32_t start = A32(1);
    uint32_t pData = A32(2);
    uint32_t count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    d3d9_device_ctx_t *ctx = (d3d9_device_ctx_t *)OBJ_CTX(self);
    if (start < MAX_PS_CONST_F) {
        uint32_t n = count;
        if (start + n > MAX_PS_CONST_F) n = MAX_PS_CONST_F - start;
        memcpy(hle_ptr(pData), &ctx->ps_const_f[start], n * 16);
    }
    RET(D3D_OK, 4);
}

void dev9_SetPixelShaderConstantI(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_PS_CONST_I) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_PS_CONST_I - start) n = D3D9_MAX_PS_CONST_I - start;
    memcpy(&((d3d9_device_ctx_t *)OBJ_CTX(self))->ps_const_i[start], hle_ptr(pData), n * 16);
    sb9_mark((d3d9_device_ctx_t *)OBJ_CTX(self), SBK_PSI, start, n);
    RET(D3D_OK, 4);
}
void dev9_GetPixelShaderConstantI(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_PS_CONST_I) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_PS_CONST_I - start) n = D3D9_MAX_PS_CONST_I - start;
    memcpy(hle_ptr(pData), &((d3d9_device_ctx_t *)OBJ_CTX(self))->ps_const_i[start], n * 16);
    RET(D3D_OK, 4);
}
void dev9_SetPixelShaderConstantB(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_PS_CONST_B) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_PS_CONST_B - start) n = D3D9_MAX_PS_CONST_B - start;
    memcpy(&((d3d9_device_ctx_t *)OBJ_CTX(self))->ps_const_b[start], hle_ptr(pData), n * 4);
    sb9_mark((d3d9_device_ctx_t *)OBJ_CTX(self), SBK_PSB, start, n);
    RET(D3D_OK, 4);
}
void dev9_GetPixelShaderConstantB(void) {
    uint32_t self = A32(0), start = A32(1), pData = A32(2), count = A32(3);
    if (!pData) FAIL_RET(D3DERR_INVALIDCALL, 4);
    if (start >= D3D9_MAX_PS_CONST_B) FAIL_RET(D3DERR_INVALIDCALL, 4);
    uint32_t n = count;
    if (n > D3D9_MAX_PS_CONST_B - start) n = D3D9_MAX_PS_CONST_B - start;
    memcpy(hle_ptr(pData), &((d3d9_device_ctx_t *)OBJ_CTX(self))->ps_const_b[start], n * 4);
    RET(D3D_OK, 4);
}
void dev9_DrawRectPatch(void) {
    fprintf(stderr, "[d3d9] IDirect3DDevice9::DrawRectPatch: not implemented\n");
    FAIL_RET(D3DERR_NOTAVAILABLE, 4);
}
void dev9_DrawTriPatch(void) {
    fprintf(stderr, "[d3d9] IDirect3DDevice9::DrawTriPatch: not implemented\n");
    FAIL_RET(D3DERR_NOTAVAILABLE, 4);
}
void dev9_DeletePatch(void) {
    /* Public D3D9 docs: DeletePatch frees a high-order patch previously
     * cached by DrawRectPatch/DrawTriPatch. Both of those are unimplemented
     * here and return D3DERR_NOTAVAILABLE, so no patch is ever cached and
     * there is nothing to free; D3D_OK is the documented success result. */
    RET(D3D_OK, 2);
}
void dev9_CreateQuery(void);

void hle_d3d9_fail_log(const char *fn, const char *file, int line, uint32_t code) {
    static struct { const char *file; int line; unsigned n; } seen[256];
    static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;
    pthread_mutex_lock(&mx);
    int i = 0;
    while (i < 256 && seen[i].line && !(seen[i].line == line && seen[i].file == file)) i++;
    unsigned n = 1;
    if (i < 256) { seen[i].file = file; seen[i].line = line; n = ++seen[i].n; }
    pthread_mutex_unlock(&mx);
    if (n <= 4 || (n & (n - 1)) == 0)
        fprintf(stderr, "[d3d9] ERROR %s refused at %s:%d -> 0x%08X (%u so far)\n", fn, base, line, code, n);
}
