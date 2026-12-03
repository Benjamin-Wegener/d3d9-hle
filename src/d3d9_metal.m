/*
 * d3d9_metal.m - Direct3D 9 Metal GPU backend for macOS.
 *
 * Implements the hardware rendering backend on Apple Metal:
 * device, command queue, swapchain, render passes, texture/buffer uploads,
 * pipeline state compilation from MSL, and drawing.
 *
 * Built without ARC (explicit retain/release).
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <time.h>
#include <SDL.h>
#include <SDL_metal.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <pthread.h>
#include "d3d9_metal.h"
#include "d3d9_hle.h"

static int g_metal_active = 0;
static id<MTLDevice> g_dev = nil;
static id<MTLCommandQueue> g_cmd_queue = nil;
static id<MTLCommandBuffer> g_curr_cmd_buf = nil;
/* Present commits the draw buffer without waiting and clears g_curr_cmd_buf.
 * A following getBytes used to see a buffer that had only been cleared (or
 * not written at all). Keep the last committed draw buffer so flush_gpu()
 * can wait on it before any pixel read. */
static id<MTLCommandBuffer> g_pending_draw_cb = nil;
static uint32_t g_snap_outstanding;  /* snapshots held by the current command buffer */
static id<MTLRenderCommandEncoder> g_curr_encoder = nil;
static void flush_gpu(void);
int hle_d3d9_metal_begin_scene(void);

/* Occlusion queries: one shared MTLBuffer bound as every render pass's
 * visibilityResultBuffer. Each query owns an 8-byte slot; Metal writes a
 * uint64 count of depth/stencil-passing samples there while counting is on.
 * 8-byte alignment is required by setVisibilityResultMode:offset:. */
#define VIS_SLOT_SIZE 8u
#define VIS_BUF_SIZE  (64u * 1024u)
static id<MTLBuffer> g_vis_buf = nil;
static uint32_t g_vis_next_offset = 0;
static uint32_t g_vis_free[VIS_BUF_SIZE / VIS_SLOT_SIZE];
static uint32_t g_vis_free_n = 0;

static void apply_visibility(MTLRenderPassDescriptor *rpd) {
    if (g_vis_buf) rpd.visibilityResultBuffer = g_vis_buf;
}

/* Default offscreen render target and depth-stencil */
static id<MTLTexture> g_rt_tex = nil;
static id<MTLTexture> msaa_resolved_texture(void);
static uint32_t g_rt_samples = 1;
static id<MTLTexture> g_msaa_ds_tex = nil;
static int g_msaa_needs_resolve = 0;
static int g_srgb_write = 0;
static id<MTLTexture> g_rt_srgb_view = nil;
static id<MTLTexture> g_ds_tex = nil;
static id<MTLTexture> g_owned_rt = nil;        /* backbuffer texture created by init_device */

/* The implicit depth attachment is configured by the public D3DFMT chosen in
 * CreateDevice/Reset. Kept as a Metal format plus its stencil flag so a pixel
 * test can rely on the attachment being the one caps advertised. */
static MTLPixelFormat g_mtl_depth_format = MTLPixelFormatDepth32Float;
static int g_ds_has_stencil = 0;
static uint32_t g_device_ds_fmt = D3DFMT_D32F_LOCKABLE;
static id<MTLTexture> g_bound_ds = nil;        /* borrowed explicit surface */

typedef struct {
    id<MTLTexture> tex;
    MTLPixelFormat fmt;
    int stencil;
} depth_surface_t;

/* Mirrors d3d9_caps.c s_depth_formats. Any format not here is rejected by
 * CheckDeviceFormat, so an unsupported value is an error, never a fallback. */
static int depth_format_to_mtl(uint32_t d3dfmt, MTLPixelFormat *out, int *stencil) {
    switch (d3dfmt) {
    case D3DFMT_D16:
    case D3DFMT_D16_LOCKABLE:  *out = MTLPixelFormatDepth16Unorm; *stencil = 0; return 1;
    case D3DFMT_D24X8:
    case D3DFMT_D32:
    case D3DFMT_D32F_LOCKABLE: *out = MTLPixelFormatDepth32Float; *stencil = 0; return 1;
    case D3DFMT_D24S8:
    case D3DFMT_D24FS8:        *out = MTLPixelFormatDepth32Float_Stencil8;
                               *stencil = 1; return 1;
    default: return 0;
    }
}


/* An MSAA render target owns a sampleCount>1 colour texture and a 1-sample
 * resolve texture; the public D3D9 surface reads the resolved one. */
typedef struct {
    id<MTLTexture> colour, resolved;
    uint32_t w, h, samples;
} msaa_rt_t;
static msaa_rt_t *g_msaa_rt = NULL;
static id<MTLTexture> current_ds_texture(void) {
    if (g_msaa_ds_tex) return g_msaa_ds_tex;
    return g_bound_ds ? g_bound_ds : g_ds_tex;
}

/* A pipeline with a stencil attachment format requires the render pass to
 * bind one too; Load/Store keeps stencil untouched by depth-only draws. */
static void apply_depth_attachment(MTLRenderPassDescriptor *rpd, MTLLoadAction load) {
    if (!g_ds_tex && !g_bound_ds && !g_msaa_ds_tex) return;
    rpd.depthAttachment.texture = current_ds_texture();
    rpd.depthAttachment.loadAction = load;
    rpd.depthAttachment.storeAction = MTLStoreActionStore;
    if (g_ds_has_stencil) {
        rpd.stencilAttachment.texture = current_ds_texture();
        rpd.stencilAttachment.loadAction = load;
        rpd.stencilAttachment.storeAction = MTLStoreActionStore;
    }
}
/* Set the render pass to resolve the MSAA attachment into its single-sample
 * texture when the pass ends. This is the portable Metal resolve path. */
static id<MTLTexture> current_rt_view(void) {
    return (g_srgb_write && g_rt_srgb_view) ? g_rt_srgb_view : g_rt_tex;
}
static void rebuild_rt_srgb_view(void) {
    if (g_rt_srgb_view) { [g_rt_srgb_view release]; g_rt_srgb_view = nil; }
    if (g_srgb_write && g_rt_tex && !g_msaa_rt) {
        g_rt_srgb_view = [[g_rt_tex newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB] retain];
        if (!g_rt_srgb_view) fprintf(stderr, "[d3d9_metal] sRGB render target view failed\n");
    }
}
void hle_d3d9_metal_set_srgb_write(int enabled) {
    g_srgb_write = enabled ? 1 : 0;
    rebuild_rt_srgb_view();
}
static void apply_msaa_resolve(MTLRenderPassDescriptor *rpd) {
    if (!g_msaa_rt) return;
    rpd.colorAttachments[0].storeAction = MTLStoreActionMultisampleResolve;
    rpd.colorAttachments[0].resolveTexture = g_msaa_rt->resolved;
}
static id<MTLTexture> g_bound_texture = nil;   /* sampler slot 0 */
static id<MTLTexture> g_samplers[16];           /* sampler slots 0..15 */
static id<MTLTexture> g_samplers_srgb[16];      /* sRGB views of the same textures */
/* D3D9 sampler states are per stage (D3DSAMP_*, stages 0..15). Every stage
 * keeps its own filter, address and border state and its own MTLSamplerState;
 * defaults follow the public D3D9 defaults (POINT filters, no mip filter,
 * D3DTADDRESS_WRAP, anisotropy 1). */
static id<MTLSamplerState> g_sampler_a[16];
static uint32_t g_samp_min_a[16], g_samp_mag_a[16], g_samp_mip_a[16], g_samp_aniso_a[16];
static uint32_t g_samp_addr_u_a[16], g_samp_addr_v_a[16], g_samp_addr_w_a[16], g_samp_border_a[16];
static uint32_t g_samp_max_mip_a[16];
static int g_samp_srgb = 0;                   /* D3DSAMP_SRGBTEXTURE */
static void samp_defaults_init(void) {
    for (int i = 0; i < 16; i++) {
        g_samp_min_a[i] = 1; g_samp_mag_a[i] = 1; g_samp_mip_a[i] = 0; g_samp_aniso_a[i] = 1;
        g_samp_addr_u_a[i] = g_samp_addr_v_a[i] = g_samp_addr_w_a[i] = 1; /* D3DTADDRESS_WRAP */
        g_samp_border_a[i] = 0;
        g_samp_max_mip_a[i] = 0;
    }
}

/* Shader constants uploaded to [[buffer(1..3)]] for both shader stages. */
static float g_vs_const_f[256][4], g_ps_const_f[256][4];
static int32_t g_vs_const_i[16][4], g_ps_const_i[16][4];
static uint32_t g_vs_const_b[16][4], g_ps_const_b[16][4];  /* bool4: x = value */
/* Vertex declaration of the current draw (when a shader is bound). */
static D3DVERTEXELEMENT9 g_decl[64];
static uint32_t g_decl_count;
static uint32_t g_decl_hash;
static uint32_t g_rt_width = 0;
static uint32_t g_rt_height = 0;

/* FFP uniforms buffer. Sized from the shared payload struct (d3d9_metal.h) so
 * all 8 lights and the texture-stage transforms fit; a fixed small buffer
 * silently dropped the upper lights / texTransform tail. */
static uint8_t g_ffp_uniforms[sizeof(ffp_uniforms_payload_t)];
static uint32_t g_ffp_uniforms_size = 0;

/* User clip planes.  Rendered by the generated MSL, not by any render-pass
 * property: bit i of g_clip_mask enables g_clip_planes[i] (a,b,c,d). */
static float g_clip_planes[6][4];
static uint32_t g_clip_mask;
static uint8_t g_clip_uniforms[16 + 6 * 16];  /* uint mask + 6 float4, buffer(4) */

/* Indexed instancing: per-stream vertex layouts and the instance count. */
typedef struct {
    void   *buf;
    uint32_t stride;
    uint32_t offset;
    uint32_t divisor;   /* 0 = per vertex, 1 = per instance */
} stream_layout_t;
static stream_layout_t g_streams[16];
static uint32_t g_instanced_stream = 0xFFFFFFFFu;

/* Gamma ramp for the implicit swap chain.  Applied by a real Metal pass at
 * Present, writing a separate texture; the display gamma is never changed. */
static id<MTLTexture> g_gamma_lut = nil;
static id<MTLTexture> g_present_tex = nil;
static id<MTLRenderPipelineState> g_gamma_pipe = nil;
static id<MTLCommandBuffer> g_present_cb = nil;
static int g_gamma_active = 0;

/* Windowed presentation into a CAMetalLayer. g_layer is non-owning: SDL owns
 * the layer behind an SDL_MetalView, and a host-set layer is owned by the host.
 * The drawable texture and the last display command buffer are retained so a
 * pixel test can read exactly what was presented (framebufferOnly = NO). */
static CAMetalLayer *g_layer = nil;
static int g_vsync_enabled = 1;   /* DEFAULT/ONE: wait for the refresh */

void hle_d3d9_metal_set_vsync(int enabled) {
    g_vsync_enabled = enabled ? 1 : 0;
    if (g_layer) g_layer.displaySyncEnabled = g_vsync_enabled ? YES : NO;
}
static SDL_MetalView g_metal_view = NULL;
static SDL_Window *g_window = NULL;
static id<MTLTexture> g_drawable_tex = nil;
static id<MTLCommandBuffer> g_display_cb = nil;
static id<MTLRenderPipelineState> g_blit_pipe = nil;
static int g_display_active = 0;
static int32_t g_src_rect[4] = { 0, 0, 0, 0 };
static int32_t g_dst_rect[4] = { 0, 0, 0, 0 };
static uint32_t g_fullscreen = 0;
static void release_display(void);
static void auto_bind_window(uint32_t width, uint32_t height);

/* Default shaders */
static const char *s_default_shader =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct D3D9Clip { uint4 mask; float4 planes[6]; };\n"
"struct VS_IN {\n"
"    float4 pos [[attribute(0)]];\n"
"    float4 color [[attribute(1)]];\n"
"    float2 uv [[attribute(2)]];\n"
"};\n"
"struct VS_OUT {\n"
"    float4 pos [[position]];\n"
"    float4 color;\n"
"    float2 uv;\n"
"    float4 clip_pos;\n"
"};\n"
"vertex VS_OUT vs_main(VS_IN in [[stage_in]], constant D3D9Clip& clip [[buffer(4)]]) {\n"
"    VS_OUT out;\n"
"    out.pos = in.pos;\n"
"    out.color = in.color;\n"
"    out.uv = in.uv;\n"
"    out.clip_pos = in.pos;\n"
"    return out;\n"
"}\n"
"fragment float4 ps_main(VS_OUT in [[stage_in]],\n"
"                        constant D3D9Clip& clip [[buffer(4)]],\n"
"                        texture2d<float> tx [[texture(0)]],\n"
"                        sampler smp [[sampler(0)]]) {\n"
"    for (uint i = 0u; i < 6u; ++i)\n"
"        if ((clip.mask.x & (1u << i)) != 0u && dot(clip.planes[i], in.clip_pos) < 0.0f)\n"
"            discard_fragment();\n"
"    return in.color;\n"
"}\n";

/* Same input layout, but the fragment stage samples the bound texture. */
static const char *s_textured_ps =
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct D3D9Clip { uint4 mask; float4 planes[6]; };\n"
"struct VS_OUT {\n"
"    float4 pos [[position]];\n"
"    float4 color;\n"
"    float2 uv;\n"
"    float4 clip_pos;\n"
"};\n"
"fragment float4 ps_tex(VS_OUT in [[stage_in]],\n"
"                       constant D3D9Clip& clip [[buffer(4)]],\n"
"                       texture2d<float> tx [[texture(0)]],\n"
"                       sampler smp [[sampler(0)]]) {\n"
"    for (uint i = 0u; i < 6u; ++i)\n"
"        if ((clip.mask.x & (1u << i)) != 0u && dot(clip.planes[i], in.clip_pos) < 0.0f)\n"
"            discard_fragment();\n"
"    return tx.sample(smp, in.uv);\n"
"}\n";

/* Render states that affect a Metal pipeline, kept by the backend between
 * draws. Scissor is an encoder property and applied separately. */
static uint32_t g_blend_enable = 0, g_src_blend = 5, g_dst_blend = 6;
static uint32_t g_blend_op = 1;               /* D3DBLENDOP_ADD */
void hle_d3d9_metal_set_blend_op(uint32_t op) { g_blend_op = op >= 1u && op <= 5u ? op : 1u; }
/* D3DRS_BLENDFACTOR as normalized RGBA floats (D3DCOLOR ARGB order in memory:
 * low byte blue, then green, red, high byte alpha). */
static float g_blend_color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
void hle_d3d9_metal_set_blend_color(uint32_t argb) {
    g_blend_color[0] = ((argb >> 16) & 0xFFu) / 255.0f;
    g_blend_color[1] = ((argb >> 8) & 0xFFu) / 255.0f;
    g_blend_color[2] = (argb & 0xFFu) / 255.0f;
    g_blend_color[3] = ((argb >> 24) & 0xFFu) / 255.0f;
}
static uint32_t g_cwm = 0xF;   /* D3DRS_COLORWRITEENABLE: RGBA by default */
static uint32_t g_z_enable = 0, g_z_write = 0, g_z_func = 4;
static uint32_t g_cull_mode = 0, g_scissor_enable = 0;
static int32_t g_scissor[4] = { 0, 0, 0, 0 };

typedef struct {
    char *vs, *ps;               /* MSL sources */
    const char *vs_fn, *ps_fn;   /* entry point names */
    int translated;              /* translator output: 16 float4 attributes */
    uint64_t hash;               /* of both sources, for the cache lookup */
    id<MTLFunction> vfn, pfn;    /* compiled once, shared by every variant */
    int fn_state;                /* 0 not compiled, 1 ok, -1 compile failed */
    /* One pipeline per render-state signature (keys) and attachment
     * formats (fmts); grows as the program uses more combinations. */
    uint64_t *keys, *fmts;
    id<MTLRenderPipelineState> *pipes;
    int n, cap;
} pipe_bundle_t;

static pipe_bundle_t *g_default_bundle = NULL, *g_textured_bundle = NULL;
static pipe_bundle_t **g_pipeline_cache;
static int g_pipeline_n, g_pipeline_cap;
static id<MTLDepthStencilState> g_depth_states[16];
static uint64_t g_depth_keys[16];
static int g_depth_n = 0;

/* Sampler states are immutable in Metal. A 2007 D3D9 game cycles through
 * sampler states many thousands of times per second; a small fixed cache
 * without eviction allocates a fresh MTLSamplerState on every change and the
 * driver keeps those allocations alive (tens of GB of dirty GPU memory).
 * Keep a bounded LRU of the normalized state, so repeated states never
 * allocate and old ones are released when they leave the cache. */
#define MAX_SAMPLER_CACHE 256
static id<MTLSamplerState> g_sampler_cache[MAX_SAMPLER_CACHE];
static uint64_t g_sampler_keys[MAX_SAMPLER_CACHE];
static int g_sampler_n = 0;

static uint32_t normalized_border(uint32_t s) {
    if ((g_samp_addr_u_a[s] != 4 && g_samp_addr_v_a[s] != 4 && g_samp_addr_w_a[s] != 4)) return 0;
    uint8_t a = (uint8_t)(g_samp_border_a[s] >> 24);
    uint8_t r = (uint8_t)(g_samp_border_a[s] >> 16);
    uint8_t g = (uint8_t)(g_samp_border_a[s] >> 8);
    uint8_t b = (uint8_t)g_samp_border_a[s];
    if (a == 0) return 0;
    if (r == 0 && g == 0 && b == 0 && a == 255) return 1;
    if (r == 255 && g == 255 && b == 255 && a == 255) return 2;
    return 0; /* custom colors are mapped to TransparentBlack by Metal */
}

static uint64_t sampler_state_key(uint32_t s) {
    uint32_t aniso = (g_samp_min_a[s] == 3 || g_samp_mag_a[s] == 3) ?
                     (g_samp_aniso_a[s] > 16u ? 16u : g_samp_aniso_a[s]) : 0u;
    uint32_t v[9] = { g_samp_min_a[s], g_samp_mag_a[s], g_samp_mip_a[s], aniso,
                      g_samp_addr_u_a[s], g_samp_addr_v_a[s], g_samp_addr_w_a[s], normalized_border(s),
                      g_samp_max_mip_a[s] };
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 9; i++) { h ^= v[i]; h *= 1099511628211ull; }
    return h;
}

static void sampler_cache_touch(int idx) {
    if (idx == g_sampler_n - 1) return;
    id<MTLSamplerState> s = g_sampler_cache[idx];
    uint64_t k = g_sampler_keys[idx];
    for (int i = idx; i + 1 < g_sampler_n; i++) {
        g_sampler_cache[i] = g_sampler_cache[i + 1];
        g_sampler_keys[i] = g_sampler_keys[i + 1];
    }
    g_sampler_cache[g_sampler_n - 1] = s;
    g_sampler_keys[g_sampler_n - 1] = k;
}

static void invalidate_sampler_cache(void) {
    for (int i = 0; i < g_sampler_n; i++)
        if (g_sampler_cache[i]) [g_sampler_cache[i] release];
    g_sampler_n = 0;
}

/* Public D3D9 stencil states pushed from the device before each draw. */
static uint32_t g_stencil_enable, g_s_func, g_s_ref, g_s_mask, g_s_wmask;
static uint32_t g_s_fail, g_s_zfail, g_s_pass, g_s_two;
static uint32_t g_s_ccw_func, g_s_ccw_fail, g_s_ccw_zfail, g_s_ccw_pass;

static MTLStencilOperation stencil_op(uint32_t op) {
    switch (op) {
    case 1:  return MTLStencilOperationKeep;            /* D3DSTENCILOP_KEEP */
    case 2:  return MTLStencilOperationZero;            /* ZERO */
    case 3:  return MTLStencilOperationReplace;         /* REPLACE */
    case 4:  return MTLStencilOperationIncrementClamp;  /* INCRSAT */
    case 5:  return MTLStencilOperationDecrementClamp;  /* DECRSAT */
    case 6:  return MTLStencilOperationInvert;          /* INVERT */
    case 7:  return MTLStencilOperationIncrementWrap;   /* INCR */
    case 8:  return MTLStencilOperationDecrementWrap;   /* DECR */
    default: return MTLStencilOperationKeep;
    }
}

void hle_d3d9_metal_set_stencil_state(uint32_t enable, uint32_t func, uint32_t ref,
                                      uint32_t mask, uint32_t write_mask,
                                      uint32_t fail, uint32_t zfail, uint32_t pass,
                                      uint32_t two_sided, uint32_t ccw_func,
                                      uint32_t ccw_fail, uint32_t ccw_zfail,
                                      uint32_t ccw_pass) {
    g_stencil_enable = enable;
    g_s_func = func; g_s_ref = ref & 0xFFu;
    /* Public D3D9 defaults for D3DRS_STENCILMASK and D3DRS_STENCILWRITEMASK
     * are 0xFFFFFFFF.  The device layer stores "never set" as 0, so without
     * this fallback a read mask of zero makes every stencil comparison pass
     * (stencil & 0) == (ref & 0). */
    g_s_mask = mask ? mask : 0xFFFFFFFFu;
    g_s_wmask = write_mask ? write_mask : 0xFFFFFFFFu;
    g_s_fail = fail; g_s_zfail = zfail; g_s_pass = pass;
    g_s_two = two_sided;
    g_s_ccw_func = ccw_func; g_s_ccw_fail = ccw_fail;
    g_s_ccw_zfail = ccw_zfail; g_s_ccw_pass = ccw_pass;
}

static uint64_t state_key(void) {
    /* 64-bit: the full 32-bit vertex-declaration hash must stay in the key.
     * Shifting it into a uint32_t used to truncate it and let pipelines with
     * different vertex layouts share a descriptor. */
    uint64_t k = (g_blend_enable ? 1u : 0u) | ((g_src_blend & 0xFu) << 1) |
                 ((g_dst_blend & 0xFu) << 5) | ((g_z_enable ? 1u : 0u) << 9) |
                 ((g_z_write ? 1u : 0u) << 10) | ((g_z_func & 0xFu) << 11) |
                 ((g_cull_mode & 3u) << 15) | ((g_cwm & 0xFu) << 21) |
                 ((uint64_t)(g_blend_op & 7u) << 25);
    return k | ((uint64_t)g_decl_hash << 32);
}

static MTLBlendFactor blend_factor(uint32_t d3d) {
    switch (d3d) {
    case 1:  return MTLBlendFactorZero;
    case 2:  return MTLBlendFactorOne;
    case 3:  return MTLBlendFactorSourceColor;
    case 4:  return MTLBlendFactorOneMinusSourceColor;
    case 5:  return MTLBlendFactorSourceAlpha;
    case 6:  return MTLBlendFactorOneMinusSourceAlpha;
    case 7:  return MTLBlendFactorDestinationAlpha;
    case 8:  return MTLBlendFactorOneMinusDestinationAlpha;
    case 9:  return MTLBlendFactorDestinationColor;
    case 10: return MTLBlendFactorOneMinusDestinationColor;
    case 11: return MTLBlendFactorSourceAlphaSaturated;
    case 14: return MTLBlendFactorBlendColor;
    case 15: return MTLBlendFactorOneMinusBlendColor;
    /* 12/13 (BOTHSRCALPHA/BOTHINVSRCALPHA) are obsolete legacy modes with no
     * Metal equivalent; the device refuses draws that use them (see
     * dev9_draw_blocked) instead of silently mapping them to One. */
    default: return MTLBlendFactorOne;
    }
}

static MTLCompareFunction depth_compare(uint32_t d3d) {
    switch (d3d) {
    case 1:  return MTLCompareFunctionNever;
    case 2:  return MTLCompareFunctionLess;
    case 3:  return MTLCompareFunctionEqual;
    case 4:  return MTLCompareFunctionLessEqual;
    case 5:  return MTLCompareFunctionGreater;
    case 6:  return MTLCompareFunctionNotEqual;
    case 7:  return MTLCompareFunctionGreaterEqual;
    default: return MTLCompareFunctionAlways;
    }
}

static MTLCullMode cull_mode(uint32_t d3d) {
    /* Public D3DCULL: NONE = 1, CW = 2, CCW = 3. Metal's front face is the
     * clockwise one by default, so culling CW means culling the front. */
    if (d3d == 2) return MTLCullModeFront;   /* D3DCULL_CW */
    if (d3d == 3) return MTLCullModeBack;    /* D3DCULL_CCW */
    return MTLCullModeNone;
}

static uint64_t depth_state_key(void) {
    uint32_t v[15] = { g_z_enable, g_z_func, g_z_write,
        g_stencil_enable, g_s_func, g_s_mask, g_s_wmask, g_s_fail, g_s_zfail, g_s_pass,
        g_s_two, g_s_ccw_func, g_s_ccw_fail, g_s_ccw_zfail, g_s_ccw_pass };
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 15; i++) { h ^= v[i]; h *= 1099511628211ull; }
    return h;
}

static id<MTLDepthStencilState> current_depth_state(void) {
    uint64_t key = depth_state_key();
    for (int i = 0; i < g_depth_n; i++)
        if (g_depth_keys[i] == key) return g_depth_states[i];
    if (g_depth_n >= 16) return nil;
    MTLDepthStencilDescriptor *d = [[MTLDepthStencilDescriptor alloc] init];
    d.depthCompareFunction = g_z_enable ? depth_compare(g_z_func) : MTLCompareFunctionAlways;
    d.depthWriteEnabled = g_z_enable && g_z_write ? YES : NO;
    if (g_stencil_enable && g_ds_has_stencil) {
        MTLStencilDescriptor *front = d.frontFaceStencil;
        front.stencilCompareFunction = depth_compare(g_s_func);
        front.readMask = g_s_mask;
        front.writeMask = g_s_wmask;
        front.stencilFailureOperation = stencil_op(g_s_fail);
        front.depthFailureOperation = stencil_op(g_s_zfail);
        front.depthStencilPassOperation = stencil_op(g_s_pass);
        if (g_s_two) {
            MTLStencilDescriptor *back = d.backFaceStencil;
            back.stencilCompareFunction = depth_compare(g_s_ccw_func);
            back.readMask = g_s_mask;
            back.writeMask = g_s_wmask;
            back.stencilFailureOperation = stencil_op(g_s_ccw_fail);
            back.depthFailureOperation = stencil_op(g_s_ccw_zfail);
            back.depthStencilPassOperation = stencil_op(g_s_ccw_pass);
        } else {
            /* With TWOSIDEDSTENCILMODE off D3D9 applies one state to both
             * faces; copying the descriptor keeps them identical. */
            d.backFaceStencil = front;
        }
    }
    id<MTLDepthStencilState> st = [g_dev newDepthStencilStateWithDescriptor:d];
    [d release];
    g_depth_keys[g_depth_n] = key;
    g_depth_states[g_depth_n] = st;
    g_depth_n++;
    return st;
}

static void apply_scissor(void) {
    if (!g_curr_encoder) return;
    if (g_scissor_enable) {
        int32_t x = g_scissor[0], y = g_scissor[1];
        int32_t w = g_scissor[2] - x, h = g_scissor[3] - y;
        if (w < 0) w = 0;
        if (h < 0) h = 0;
        [g_curr_encoder setScissorRect:(MTLScissorRect){(NSUInteger)x, (NSUInteger)y,
                                                        (NSUInteger)w, (NSUInteger)h}];
    } else {
        [g_curr_encoder setScissorRect:(MTLScissorRect){0, 0, g_rt_width, g_rt_height}];
    }
}

/* Public D3D9: the viewport is the render-target rectangle into which
 * geometry is transformed, and primitives outside it are clipped.  Metal has
 * no separate viewport encoder state; the FFP uniforms carry the rectangle
 * (d3d9_metal.h).  Intersect it with the current scissor so a small viewport
 * really confines a draw.  Without this, a full-target quad stayed visible
 * everywhere inside the scissor even when SetViewport selected 32x32 of 64x64. */
static void apply_viewport_clip(const pipe_bundle_t *bundle) {
    if (!g_curr_encoder || !bundle) return;
    if (bundle->translated != 2 && bundle->translated != 3) return;
    const uint32_t need = (uint32_t)(offsetof(ffp_uniforms_payload_t, viewportXYWH) +
                                     4 * sizeof(float));
    if (g_ffp_uniforms_size < need) return;
    const ffp_uniforms_payload_t *u = (const ffp_uniforms_payload_t *)g_ffp_uniforms;
    int32_t vx0 = (int32_t)u->viewportXYWH[0], vy0 = (int32_t)u->viewportXYWH[1];
    int32_t vx1 = vx0 + (int32_t)u->viewportXYWH[2];
    int32_t vy1 = vy0 + (int32_t)u->viewportXYWH[3];
    int32_t x0 = g_scissor_enable ? g_scissor[0] : 0;
    int32_t y0 = g_scissor_enable ? g_scissor[1] : 0;
    int32_t x1 = g_scissor_enable ? g_scissor[2] : (int32_t)g_rt_width;
    int32_t y1 = g_scissor_enable ? g_scissor[3] : (int32_t)g_rt_height;
    if (vx0 > x0) x0 = vx0;
    if (vy0 > y0) y0 = vy0;
    if (vx1 < x1) x1 = vx1;
    if (vy1 < y1) y1 = vy1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)g_rt_width) x1 = (int32_t)g_rt_width;
    if (y1 > (int32_t)g_rt_height) y1 = (int32_t)g_rt_height;
    uint32_t w = x1 > x0 ? (uint32_t)(x1 - x0) : 0;
    uint32_t h = y1 > y0 ? (uint32_t)(y1 - y0) : 0;
    [g_curr_encoder setScissorRect:(MTLScissorRect){(NSUInteger)x0, (NSUInteger)y0,
                                                     (NSUInteger)w, (NSUInteger)h}];
}

void hle_d3d9_metal_set_render_state(uint32_t blend_enable, uint32_t src_blend,
                                     uint32_t dst_blend, uint32_t z_enable,
                                     uint32_t z_write, uint32_t z_func,
                                     uint32_t cull_mode, uint32_t scissor_enable,
                                     const int32_t scissor[4], uint32_t color_write_mask) {
    g_cwm = color_write_mask & 0xFu;
    g_blend_enable = blend_enable;
    g_src_blend = src_blend;
    g_dst_blend = dst_blend;
    g_z_enable = z_enable;
    g_z_write = z_write;
    g_z_func = z_func;
    g_cull_mode = cull_mode;
    g_scissor_enable = scissor_enable;
    if (scissor) memcpy(g_scissor, scissor, sizeof g_scissor);
    apply_scissor();
}

static MTLVertexFormat d3d_decl_format(uint8_t type) {
    switch (type) {
    case 0:  return MTLVertexFormatFloat;       /* FLOAT1 */
    case 1:  return MTLVertexFormatFloat2;      /* FLOAT2 */
    case 2:  return MTLVertexFormatFloat3;      /* FLOAT3 */
    case 3:  return MTLVertexFormatFloat4;      /* FLOAT4 */
    case 4:  return MTLVertexFormatUChar4Normalized_BGRA; /* D3DCOLOR: ARGB in memory -> BGRA */
    case 5:  return MTLVertexFormatUChar4;      /* UBYTE4 */
    case 6:  return MTLVertexFormatShort2;      /* SHORT2 */
    case 7:  return MTLVertexFormatShort4;      /* SHORT4 */
    case 8:  return MTLVertexFormatUChar4Normalized; /* UBYTE4N */
    case 9:  return MTLVertexFormatShort2Normalized; /* SHORT2N */
    case 10: return MTLVertexFormatShort4Normalized; /* SHORT4N */
    case 11: return MTLVertexFormatUShort2Normalized; /* USHORT2N */
    case 12: return MTLVertexFormatUShort4Normalized; /* USHORT4N */
    case 13: return MTLVertexFormatUInt1010102Normalized; /* UDEC3 (approx) */
    case 14: return MTLVertexFormatInt1010102Normalized;  /* DEC3N (approx) */
    case 15: return MTLVertexFormatHalf2;       /* FLOAT16_2 */
    case 16: return MTLVertexFormatHalf4;       /* FLOAT16_4 */
    default: return MTLVertexFormatFloat4;
    }
}

static uint32_t d3d_decl_size(uint8_t type) {
    switch (type) {
    case 0:  return 4;   /* FLOAT1 */
    case 1:  return 8;   /* FLOAT2 */
    case 2:  return 12;  /* FLOAT3 */
    case 3:  return 16;  /* FLOAT4 */
    case 4:
    case 5:
    case 6:
    case 8:
    case 9:
    case 11:
    case 13:
    case 14:
    case 15: return 4;
    case 7:
    case 10:
    case 12:
    case 16: return 8;
    default: return 16;
    }
}

/* Interleaved D3D9-style vertices as the standalone tests upload them:
 * float4 position, float4 diffuse colour, float2 texture coordinates. */
/* Vertex streams 1..7 (stream 0 is the vb passed to each draw). Their Metal
 * buffers use indices 8..14; index 16 feeds shader inputs that the vertex
 * declaration lacks, which D3D9 reads as (0,0,0,1). */
#define VS_STREAMS 8
#define VS_STREAM_SLOT(s) (7 + (s))
#define VS_ZERO_SLOT 16
static void *g_vstream_buf[VS_STREAMS];
static uint32_t g_vstream_off[VS_STREAMS], g_vstream_stride[VS_STREAMS];
static uint32_t g_inst_mask;                       /* streams stepped per instance */
static const char *g_vs_inputs_msl;                /* source of the shader being built */
/* Stream 0 is the draw's vb argument; its byte offset/stride come from the
 * public SetStreamSource call and are applied at bind time. */
static uint32_t g_stream0_offset, g_stream0_stride;

void hle_d3d9_metal_set_vertex_streams(void *const *bufs, const uint32_t *offsets,
                                       const uint32_t *strides) {
    for (int i = 1; i < VS_STREAMS; i++) {
        g_vstream_buf[i] = bufs[i];
        g_vstream_off[i] = offsets[i];
        g_vstream_stride[i] = strides[i];
    }
}

void hle_d3d9_metal_set_vertex_stream0(uint32_t offset, uint32_t stride) {
    g_stream0_offset = offset;
    g_stream0_stride = stride;
}

/* Everything about the extra streams that is baked into a pipeline. */
static uint64_t stream_key(void) {
    /* The guest-provided stream 0 stride is baked into the pipeline's vertex
     * descriptor, so a different stride needs a different pipeline. */
    uint64_t h = g_inst_mask * 1000003u + g_stream0_stride;
    for (int i = 1; i < VS_STREAMS; i++) h = h * 1000003u + g_vstream_stride[i];
    return h;
}

/* The declaration element for each shader input v#. With D3D9_VS_INPUT lines
 * the semantic decides; shaders without dcl keep declaration order. */
static void map_vs_inputs(int elem_of[16]) {
    for (int i = 0; i < 16; i++) elem_of[i] = -1;
    const char *p = g_vs_inputs_msl ? strstr(g_vs_inputs_msl, "// D3D9_VS_INPUT ") : NULL;
    if (!p) {
        for (uint32_t k = 0; k < g_decl_count && k < 16; k++) {
            if (g_decl[k].Stream == 0xFF) break;
            elem_of[k] = (int)k;
        }
        return;
    }
    for (; p; p = strstr(p + 1, "// D3D9_VS_INPUT ")) {
        unsigned reg, usage, index;
        if (sscanf(p, "// D3D9_VS_INPUT %u %u %u", &reg, &usage, &index) != 3 || reg >= 16) continue;
        for (uint32_t k = 0; k < g_decl_count; k++) {
            const D3DVERTEXELEMENT9 *e = &g_decl[k];
            if (e->Stream == 0xFF) break;
            unsigned u = e->Usage == 9 ? 0u : e->Usage;          /* POSITIONT feeds POSITION */
            if (u == (usage == 9 ? 0u : usage) && e->UsageIndex == index) { elem_of[reg] = (int)k; break; }
        }
    }
}

static MTLVertexDescriptor *make_vertex_descriptor(int translated) {
    MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
    vd.layouts[0].stepFunction = MTLVertexStepFunctionPerVertex;
    if (translated == 2 || translated == 3) {
        /* FFP pipeline: layout matches g_decl exactly with dense stride */
        uint32_t stride = 0;
        for (uint32_t k = 0; k < g_decl_count; k++) {
            const D3DVERTEXELEMENT9 *e = &g_decl[k];
            if (e->Stream == 0xFF) break;
            if (e->Stream != 0) continue;
            vd.attributes[k].format = d3d_decl_format(e->Type);
            vd.attributes[k].offset = e->Offset;
            vd.attributes[k].bufferIndex = 0;
            uint32_t sz = 16;
            switch (e->Type) {
            case 0: sz = 4; break;
            case 1: sz = 8; break;
            case 2: sz = 12; break;
            case 3: sz = 16; break;
            case 4: sz = 4; break;
            default: sz = 16; break;
            }
            if (e->Offset + sz > stride) stride = e->Offset + sz;
        }
        /* D3D9's SetStreamSource stride is authoritative: the declaration only
         * gives element offsets inside that stride. Padding between vertices is
         * legal, so a declaration-derived span must not replace the bound stride. */
        vd.layouts[0].stride = g_stream0_stride ? g_stream0_stride : (stride ? stride : 32);
        return vd;
    }
    if (translated) {
        /* The translator declares v0..v15 as float4 attributes at indices 0..15.
         * The D3D9 vertex declaration maps stream elements onto those slots;
         * when present, use its offsets/formats so the declaration really
         * drives the layout. Stride stays 256 (16 float4) as the translator
         * ABI unless a decl element requires a larger span.
         *
         * Indexed instancing (public SetStreamSourceFreq + D3DSTREAMSOURCE_*)
         * keeps geometry in stream 0 and moves the per-instance attributes to
         * a stream > 0. Those attributes come from a separate Metal buffer
         * with a per-instance step function so one draw covers every copy. */
        uint32_t stride = g_decl_count > 0 ? 0 : 256;
        for (uint32_t i = 0; i < 16; i++) {
            vd.attributes[i].format = MTLVertexFormatFloat4;
            vd.attributes[i].offset = i * 16;
            vd.attributes[i].bufferIndex = 0;
        }
        uint32_t end_of[VS_STREAMS] = { 0 };
        int zero_used = 0;
        if (g_decl_count > 0) {
            int elem_of[16];
            map_vs_inputs(elem_of);
            for (uint32_t k = 0; k < g_decl_count; k++) {       /* stream spans */
                const D3DVERTEXELEMENT9 *e = &g_decl[k];
                if (e->Stream == 0xFF) break;
                if (e->Stream >= VS_STREAMS) continue;
                uint32_t end = e->Offset + d3d_decl_size(e->Type);
                if (end > end_of[e->Stream]) end_of[e->Stream] = end;
            }
            for (int idx = 0; idx < 16; idx++) {
                int k = elem_of[idx];
                if (k < 0 || g_decl[k].Stream >= VS_STREAMS) {
                    vd.attributes[idx].format = MTLVertexFormatFloat4;
                    vd.attributes[idx].offset = 0;
                    vd.attributes[idx].bufferIndex = VS_ZERO_SLOT;
                    zero_used = 1;
                    continue;
                }
                const D3DVERTEXELEMENT9 *e = &g_decl[k];
                vd.attributes[idx].format = d3d_decl_format(e->Type);
                vd.attributes[idx].offset = e->Offset;
                vd.attributes[idx].bufferIndex = e->Stream ? VS_STREAM_SLOT(e->Stream) : 0;
            }
            stride = end_of[0] ? end_of[0] : 256;
        }
        vd.layouts[0].stride = g_stream0_stride ? g_stream0_stride : stride;
        for (int s = 1; s < VS_STREAMS; s++) {
            int used = 0;
            for (int idx = 0; idx < 16; idx++)
                if (vd.attributes[idx].bufferIndex == (NSUInteger)VS_STREAM_SLOT(s) && g_decl_count > 0) used = 1;
            if (!used) continue;
            uint32_t st = g_vstream_stride[s] > end_of[s] ? g_vstream_stride[s] : end_of[s];
            vd.layouts[VS_STREAM_SLOT(s)].stride = (st + 3u) & ~3u;
            vd.layouts[VS_STREAM_SLOT(s)].stepFunction = (g_inst_mask >> s) & 1u
                ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
            vd.layouts[VS_STREAM_SLOT(s)].stepRate = 1;
        }
        if (zero_used) {
            vd.layouts[VS_ZERO_SLOT].stride = 16;
            vd.layouts[VS_ZERO_SLOT].stepFunction = MTLVertexStepFunctionConstant;
            vd.layouts[VS_ZERO_SLOT].stepRate = 0;
        }
        return vd;
    }
    vd.layouts[0].stride = g_stream0_stride ? g_stream0_stride : 40;
    vd.attributes[0].format = MTLVertexFormatFloat4;
    vd.attributes[0].offset = 0;
    vd.attributes[0].bufferIndex = 0;
    vd.attributes[1].format = MTLVertexFormatFloat4;
    vd.attributes[1].offset = 16;
    vd.attributes[1].bufferIndex = 0;
    vd.attributes[2].format = MTLVertexFormatFloat2;
    vd.attributes[2].offset = 32;
    vd.attributes[2].bufferIndex = 0;
    return vd;
}

static id<MTLRenderPipelineState> make_pipeline_functions(id<MTLFunction> vs, id<MTLFunction> ps,
                                                          int translated) {
    MTLRenderPipelineDescriptor *pdesc = [[MTLRenderPipelineDescriptor alloc] init];
    pdesc.vertexFunction = vs;
    pdesc.fragmentFunction = ps;
    /* The pipeline's attachment formats must match the render pass: the
     * bound render target can be BGRA8, its sRGB view, or a float format. */
    id<MTLTexture> rtv = current_rt_view();
    pdesc.colorAttachments[0].pixelFormat = rtv ? rtv.pixelFormat : MTLPixelFormatBGRA8Unorm;
    /* D3DRS_COLORWRITEENABLE is per-channel; Metal encodes it in the pipeline
     * (not in the encoder), so it must be part of state_key() as well. */
    pdesc.colorAttachments[0].writeMask =
        ((g_cwm & 1u) ? MTLColorWriteMaskRed : 0) |
        ((g_cwm & 2u) ? MTLColorWriteMaskGreen : 0) |
        ((g_cwm & 4u) ? MTLColorWriteMaskBlue : 0) |
        ((g_cwm & 8u) ? MTLColorWriteMaskAlpha : 0);
    pdesc.sampleCount = g_rt_samples;   /* MSAA pipelines must match the RT */
    pdesc.vertexDescriptor = make_vertex_descriptor(translated);
    id<MTLTexture> dst = (g_ds_tex || g_bound_ds || g_msaa_ds_tex) ? current_ds_texture() : nil;
    pdesc.depthAttachmentPixelFormat = dst ? dst.pixelFormat : MTLPixelFormatInvalid;
    if (dst && g_ds_has_stencil) pdesc.stencilAttachmentPixelFormat = dst.pixelFormat;
    if (g_blend_enable) {
        MTLRenderPipelineColorAttachmentDescriptor *ca = pdesc.colorAttachments[0];
        ca.blendingEnabled = YES;
        ca.sourceRGBBlendFactor = blend_factor(g_src_blend);
        ca.destinationRGBBlendFactor = blend_factor(g_dst_blend);
        ca.sourceAlphaBlendFactor = blend_factor(g_src_blend);
        ca.destinationAlphaBlendFactor = blend_factor(g_dst_blend);
        /* D3DBLENDOP: ADD, SUBTRACT (src-dst), REVSUBTRACT (dst-src), MIN, MAX;
         * without separate alpha blending it applies to alpha as well. */
        static const MTLBlendOperation ops[6] = { MTLBlendOperationAdd,
            MTLBlendOperationAdd, MTLBlendOperationSubtract,
            MTLBlendOperationReverseSubtract, MTLBlendOperationMin, MTLBlendOperationMax };
        ca.rgbBlendOperation = ops[g_blend_op];
        ca.alphaBlendOperation = ops[g_blend_op];
    }
    NSError *err = nil;
    id<MTLRenderPipelineState> pipe = [g_dev newRenderPipelineStateWithDescriptor:pdesc error:&err];
    if (!pipe) {
        fprintf(stderr, "[d3d9_metal] Pipeline create error: %s\n",
                err ? err.localizedDescription.UTF8String : "unknown");
    }
    [pdesc release];
    return pipe;
}

/* Compile both MSL sources once per bundle; every state variant reuses the
 * functions. A failed compile is reported once and not retried each draw. */
static int bundle_functions(pipe_bundle_t *b) {
    if (b->fn_state) return b->fn_state > 0;
    @autoreleasepool {
        NSError *verr = nil, *perr = nil;
        id<MTLLibrary> vlib = [g_dev newLibraryWithSource:[NSString stringWithUTF8String:b->vs]
                                                  options:nil error:&verr];
        id<MTLLibrary> plib = [g_dev newLibraryWithSource:[NSString stringWithUTF8String:b->ps]
                                                  options:nil error:&perr];
        b->vfn = vlib ? [vlib newFunctionWithName:[NSString stringWithUTF8String:b->vs_fn]] : nil;
        b->pfn = plib ? [plib newFunctionWithName:[NSString stringWithUTF8String:b->ps_fn]] : nil;
        if (vlib) [vlib release];
        if (plib) [plib release];
        if (!b->vfn || !b->pfn) {
            static int logged;
            if (logged < 32) {
                logged++;
                fprintf(stderr, "[d3d9_metal] MSL compile failed (%s%s): %s\n",
                        b->vfn ? "" : "vertex ", b->pfn ? "" : "pixel",
                        (!b->vfn && verr) ? verr.localizedDescription.UTF8String :
                        (perr ? perr.localizedDescription.UTF8String : "function not found"));
            }
            if (b->vfn) { [b->vfn release]; b->vfn = nil; }
            if (b->pfn) { [b->pfn release]; b->pfn = nil; }
            b->fn_state = -1;
            return 0;
        }
        b->fn_state = 1;
        return 1;
    }
}

static id<MTLRenderPipelineState> make_pipeline_msl(pipe_bundle_t *b) {
    if (!bundle_functions(b)) return nil;
    @autoreleasepool {
        g_vs_inputs_msl = b->vs;
        id<MTLRenderPipelineState> p = make_pipeline_functions(b->vfn, b->pfn, b->translated);
        g_vs_inputs_msl = NULL;
        return p;
    }
}

/* FNV-1a over both sources: the cache compares the full text only on a
 * hash match instead of for every cached pair on every draw. */
static uint64_t msl_pair_hash(const char *vs, const char *ps) {
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char *q = (const unsigned char *)(vs ? vs : ""); *q; q++) h = (h ^ *q) * 1099511628211ull;
    h = (h ^ 0xFFu) * 1099511628211ull;
    for (const unsigned char *q = (const unsigned char *)(ps ? ps : ""); *q; q++) h = (h ^ *q) * 1099511628211ull;
    return h;
}

static pipe_bundle_t *make_bundle(const char *vs_msl, const char *ps_msl,
                                 const char *vs_fn, const char *ps_fn, int translated) {
    pipe_bundle_t *b = (pipe_bundle_t *)calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->vs = vs_msl ? strdup(vs_msl) : NULL;
    b->ps = ps_msl ? strdup(ps_msl) : NULL;
    b->vs_fn = vs_fn;
    b->ps_fn = ps_fn;
    b->translated = translated;
    b->hash = msl_pair_hash(vs_msl, ps_msl);
    return b;
}

static void destroy_bundle(pipe_bundle_t *b) {
    if (!b) return;
    for (int i = 0; i < b->n; i++) if (b->pipes[i]) [b->pipes[i] release];
    if (b->vfn) [b->vfn release];
    if (b->pfn) [b->pfn release];
    free(b->keys); free(b->fmts); free(b->pipes);
    free(b->vs); free(b->ps); free(b);
}

static void invalidate_pipelines(void) {
    for (int i = 0; i < g_pipeline_n; i++) destroy_bundle(g_pipeline_cache[i]);
    g_pipeline_n = 0;
    /* Pipelines are compiled lazily, so fresh empty bundles are enough and
     * select_pipeline() never sees a NULL bundle. */
    if (g_default_bundle) {
        destroy_bundle(g_default_bundle);
        g_default_bundle = make_bundle(s_default_shader, s_default_shader,
                                       "vs_main", "ps_main", 0);
    }
    if (g_textured_bundle) {
        destroy_bundle(g_textured_bundle);
        g_textured_bundle = make_bundle(s_default_shader, s_textured_ps,
                                        "vs_main", "ps_tex", 0);
    }
}

static void apply_depth_format(MTLPixelFormat fmt, int stencil) {
    if (g_mtl_depth_format == fmt && g_ds_has_stencil == stencil) return;
    g_mtl_depth_format = fmt;
    g_ds_has_stencil = stencil;
    /* Pipelines encode both attachment formats; rebuild them on next draw. */
    invalidate_pipelines();
    /* init_device() short-circuits on an unchanged size, so a format change
     * must replace the existing attachment here, not only on the next Reset. */
    if (g_dev && g_rt_width && g_rt_height) {
        @autoreleasepool {
            if (g_ds_tex) { [g_ds_tex release]; g_ds_tex = nil; }
            MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
                                          width:g_rt_width height:g_rt_height mipmapped:NO];
            dd.usage = MTLTextureUsageRenderTarget;
            dd.storageMode = MTLStorageModePrivate;
            g_ds_tex = [g_dev newTextureWithDescriptor:dd];
            if (g_msaa_ds_tex) { [g_msaa_ds_tex release]; g_msaa_ds_tex = nil; }
            if (g_rt_samples > 1) {
                MTLTextureDescriptor *md = [[MTLTextureDescriptor alloc] init];
                md.textureType = MTLTextureType2DMultisample;
                md.pixelFormat = fmt;
                md.width = g_rt_width; md.height = g_rt_height; md.depth = 1;
                md.mipmapLevelCount = 1; md.arrayLength = 1;
                md.usage = MTLTextureUsageRenderTarget;
                md.storageMode = MTLStorageModePrivate;
                md.sampleCount = g_rt_samples;
                g_msaa_ds_tex = [[g_dev newTextureWithDescriptor:md] retain];
                [md release];
            }
        }
    }
}

void hle_d3d9_metal_set_depth_format(uint32_t d3dfmt) {
    MTLPixelFormat fmt;
    int stencil;
    if (!depth_format_to_mtl(d3dfmt, &fmt, &stencil)) {
        fprintf(stderr, "[d3d9_metal] unsupported depth format %u\n", d3dfmt);
        return;
    }
    g_device_ds_fmt = d3dfmt;
    apply_depth_format(fmt, stencil);
}

void *hle_d3d9_metal_create_depth_surface(uint32_t w, uint32_t h, uint32_t d3dfmt) {
    MTLPixelFormat fmt;
    int stencil;
    if (!depth_format_to_mtl(d3dfmt, &fmt, &stencil)) {
        fprintf(stderr, "[d3d9_metal] CreateDepthStencilSurface: format %u unavailable\n", d3dfmt);
        return NULL;
    }
    depth_surface_t *ds = (depth_surface_t *)calloc(1, sizeof(*ds));
    if (!ds) return NULL;
    @autoreleasepool {
        MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
                                      width:w ? w : 1 height:h ? h : 1 mipmapped:NO];
        dd.usage = MTLTextureUsageRenderTarget;
        dd.storageMode = MTLStorageModePrivate;
        ds->tex = [[g_dev newTextureWithDescriptor:dd] retain];
    }
    if (!ds->tex) { free(ds); return NULL; }
    ds->fmt = fmt;
    ds->stencil = stencil;
    apply_depth_format(fmt, stencil);
    return ds;
}

void hle_d3d9_metal_set_depth_surface(void *surface) {
    depth_surface_t *ds = (depth_surface_t *)surface;
    if (ds) apply_depth_format(ds->fmt, ds->stencil);
    else {
        MTLPixelFormat fmt;
        int stencil;
        if (depth_format_to_mtl(g_device_ds_fmt, &fmt, &stencil))
            apply_depth_format(fmt, stencil);
    }
    g_bound_ds = ds ? ds->tex : nil;   /* borrowed; the surface owns the texture */
}

void hle_d3d9_metal_destroy_depth_surface(void *surface) {
    depth_surface_t *ds = (depth_surface_t *)surface;
    if (!ds) return;
    if (g_bound_ds == ds->tex) g_bound_ds = nil;
    [ds->tex release];
    free(ds);
}

/* A pipeline captures blend/cull/depth settings, so keep one variant per
 * render-state signature instead of silently reusing the wrong pipeline. */
/* The attachment formats and sample count a pipeline is built for. */
static uint64_t attachment_key(void) {
    id<MTLTexture> rtv = current_rt_view();
    id<MTLTexture> dst = (g_ds_tex || g_bound_ds || g_msaa_ds_tex) ? current_ds_texture() : nil;
    uint64_t c = rtv ? (uint64_t)rtv.pixelFormat : 0u;
    uint64_t d = dst ? (uint64_t)dst.pixelFormat : 0u;
    return (c & 0xFFFFu) | ((d & 0xFFFFu) << 16) | ((uint64_t)(dst && g_ds_has_stencil) << 32) |
           ((uint64_t)(g_rt_samples & 0xFFu) << 40);
}

static id<MTLRenderPipelineState> bundle_pipeline(pipe_bundle_t *b) {
    if (!b || !b->vs || !b->ps) return nil;
    uint64_t key = state_key(), fmt = attachment_key() ^ (stream_key() * 0x9E3779B97F4A7C15ull);
    for (int i = 0; i < b->n; i++) if (b->keys[i] == key && b->fmts[i] == fmt) return b->pipes[i];
    if (b->n == b->cap) {
        int cap = b->cap ? b->cap * 2 : 8;
        uint64_t *k = (uint64_t *)realloc(b->keys, (size_t)cap * sizeof *k);
        if (k) b->keys = k;
        uint64_t *f = (uint64_t *)realloc(b->fmts, (size_t)cap * sizeof *f);
        if (f) b->fmts = f;
        id<MTLRenderPipelineState> *pp = (id<MTLRenderPipelineState> *)realloc(b->pipes, (size_t)cap * sizeof *pp);
        if (pp) b->pipes = pp;
        if (!k || !f || !pp) return nil;
        b->cap = cap;
    }
    id<MTLRenderPipelineState> p = make_pipeline_msl(b);
    if (!p) return nil;
    b->keys[b->n] = key;
    b->fmts[b->n] = fmt;
    b->pipes[b->n] = [p retain];
    b->n++;
    return p;
}

static const d3d9_gpu_ops_t s_ops = {
    "metal",
    hle_d3d9_metal_is_active,
    hle_d3d9_metal_enable,
    hle_d3d9_metal_init_device,
    hle_d3d9_metal_shutdown_device,
    hle_d3d9_metal_begin_scene,
    hle_d3d9_metal_end_scene,
    hle_d3d9_metal_clear,
    hle_d3d9_metal_present,
    hle_d3d9_metal_create_texture,
    hle_d3d9_metal_destroy_texture,
    hle_d3d9_metal_upload_texture,
    hle_d3d9_metal_create_buffer,
    hle_d3d9_metal_destroy_buffer,
    hle_d3d9_metal_upload_buffer,
    hle_d3d9_metal_create_pipeline,
    hle_d3d9_metal_destroy_pipeline,
    hle_d3d9_metal_draw,
    hle_d3d9_metal_set_render_target,
    hle_d3d9_metal_create_render_target,
    hle_d3d9_metal_destroy_render_target,
    hle_d3d9_metal_set_texture,
    hle_d3d9_metal_read_render_target,
    hle_d3d9_metal_copy_texture_rect,
    hle_d3d9_metal_draw_indexed,
    hle_d3d9_metal_set_render_state,
    hle_d3d9_metal_set_vertex_decl,
    hle_d3d9_metal_set_shader_constants,
    hle_d3d9_metal_set_sampler,
    hle_d3d9_metal_set_ffp_uniforms,
    hle_d3d9_metal_set_clip_planes,
    hle_d3d9_metal_draw_indexed32,
    hle_d3d9_metal_set_gamma_ramp,
    hle_d3d9_metal_set_stream_divisor,
    hle_d3d9_metal_draw_instanced,
    hle_d3d9_metal_draw_indexed_instanced,
    hle_d3d9_metal_create_volume_texture,
    hle_d3d9_metal_upload_volume_texture,
    hle_d3d9_metal_query_create,
    hle_d3d9_metal_query_issue,
    hle_d3d9_metal_query_get_data,
    hle_d3d9_metal_query_destroy,
    hle_d3d9_metal_set_depth_format,
    hle_d3d9_metal_create_depth_surface,
    hle_d3d9_metal_set_depth_surface,
    hle_d3d9_metal_destroy_depth_surface,
    hle_d3d9_metal_set_stencil_state,
    hle_d3d9_metal_set_vsync,
    hle_d3d9_metal_set_blend_op,
    hle_d3d9_metal_set_blend_color,
};

/* Register the backend at load time. Creating the Metal device stays lazy in
 * hle_d3d9_metal_init_device(), so a headless process can still load the HLE
 * and d3d9.c can size the render targets on CreateDevice. */
__attribute__((constructor)) static void d3d9_metal_register(void) {
    hle_d3d9_set_gpu(&s_ops);
}

int hle_d3d9_metal_is_active(void) {
    return g_metal_active;
}

uint64_t hle_d3d9_metal_working_set_bytes(void) {
    if (!g_metal_active) return 0;
    return (uint64_t)[g_dev recommendedMaxWorkingSetSize];
}

static MTLSamplerAddressMode d3d9_mtl_address(uint32_t mode);

int hle_d3d9_metal_enable(void) {
    if (g_metal_active) return 0;

    @autoreleasepool {
        g_dev = MTLCreateSystemDefaultDevice();
        if (!g_dev) {
            fprintf(stderr, "[d3d9_metal] No Metal device found\n");
            return -1;
        }

        g_cmd_queue = [g_dev newCommandQueue];
        if (!g_cmd_queue) {
            fprintf(stderr, "[d3d9_metal] Failed to create MTLCommandQueue\n");
            [g_dev release];
            g_dev = nil;
            return -1;
        }

        /* Built-in shader sources are kept as bundles so a pipeline variant
         * can be compiled for each render-state signature. */
        g_default_bundle = make_bundle(s_default_shader, s_default_shader, "vs_main", "ps_main", 0);
        g_textured_bundle = make_bundle(s_default_shader, s_textured_ps, "vs_main", "ps_tex", 0);

        samp_defaults_init();
        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        sd.minFilter = MTLSamplerMinMagFilterNearest;
        sd.magFilter = MTLSamplerMinMagFilterNearest;
        sd.sAddressMode = d3d9_mtl_address(g_samp_addr_u_a[0]);
        sd.tAddressMode = d3d9_mtl_address(g_samp_addr_v_a[0]);
        sd.rAddressMode = d3d9_mtl_address(g_samp_addr_w_a[0]);
        id<MTLSamplerState> def = [g_dev newSamplerStateWithDescriptor:sd];
        [sd release];
        for (int i = 0; i < 16; i++) g_sampler_a[i] = def ? [def retain] : nil;
        if (def && g_sampler_n < MAX_SAMPLER_CACHE) {
            g_sampler_cache[g_sampler_n] = [def retain];
            g_sampler_keys[g_sampler_n] = sampler_state_key(0);
            g_sampler_n++;
        }
        if (def) [def release];

        g_metal_active = 1;
        hle_d3d9_set_gpu(&s_ops);
        fprintf(stderr, "[d3d9_metal] Metal backend initialized on %s\n", g_dev.name.UTF8String);
    }
    return 0;
}

int hle_d3d9_metal_init_device(uint32_t width, uint32_t height) {
    if (!g_metal_active && hle_d3d9_metal_enable() != 0) return -1;

    @autoreleasepool {
        if (width == 0) width = D3D9_DEFAULT_WIDTH;
        if (height == 0) height = D3D9_DEFAULT_HEIGHT;

        if (g_rt_tex && g_rt_width == width && g_rt_height == height) {
            return 0;
        }

        /* g_rt_tex may be a texture borrowed from a render-target surface;
         * that surface owns it and releases it in surf9_Release. Only the
         * backbuffer created here may be released by the backend. */
        if (g_rt_tex == g_owned_rt) g_rt_tex = nil;
        if (g_owned_rt) { [g_owned_rt release]; g_owned_rt = nil; }
        if (g_ds_tex) { [g_ds_tex release]; g_ds_tex = nil; }

        g_rt_width = width;
        g_rt_height = height;

        /* Create render target texture */
        MTLTextureDescriptor *rt_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                          width:width
                                                                                         height:height
                                                                                      mipmapped:NO];
        rt_desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        rt_desc.storageMode = MTLStorageModeShared;
        g_owned_rt = [g_dev newTextureWithDescriptor:rt_desc];  /* backend-owned */
        g_rt_tex = g_owned_rt;      /* until a surface RT is bound */

        /* Create the depth-stencil texture in the format caps advertised for
         * this device. g_device_ds_fmt is set by CreateDevice/Reset. */
        MTLTextureDescriptor *ds_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:g_mtl_depth_format
                                                                                          width:width
                                                                                         height:height
                                                                                      mipmapped:NO];
        ds_desc.usage = MTLTextureUsageRenderTarget;
        ds_desc.storageMode = MTLStorageModePrivate;
        g_ds_tex = [g_dev newTextureWithDescriptor:ds_desc];

        /* One shared, CPU-visible visibility result buffer for all occlusion
         * queries. Created once; resizing the render target does not invalidate
         * query slots. */
        if (!g_vis_buf) {
            g_vis_buf = [g_dev newBufferWithLength:VIS_BUF_SIZE
                                           options:MTLResourceStorageModeShared];
            if (g_vis_buf) memset([g_vis_buf contents], 0, VIS_BUF_SIZE);
        }
    }
    /* CreateDevice/Reset: bind the target SDL window (if any) to a
     * CAMetalLayer so Present becomes visible. No window / dummy driver /
     * hidden window leaves the backend offscreen-only. */
    if (g_rt_tex) auto_bind_window(width, height);
    return (g_rt_tex != nil) ? 0 : -1;
}

void hle_d3d9_metal_shutdown_device(void) {
    @autoreleasepool {
        if (g_curr_encoder) { [g_curr_encoder endEncoding]; [g_curr_encoder release]; g_curr_encoder = nil; }
        if (g_curr_cmd_buf) { [g_curr_cmd_buf commit]; [g_curr_cmd_buf release]; g_curr_cmd_buf = nil; }
        if (g_pending_draw_cb) { [g_pending_draw_cb waitUntilCompleted]; [g_pending_draw_cb release]; g_pending_draw_cb = nil; }
        /* g_rt_tex may be a borrowed surface texture; only the backend-owned
         * backbuffer and the objects created here are released. */
        if (g_owned_rt) { [g_owned_rt release]; g_owned_rt = nil; }
        g_rt_tex = nil;
        if (g_bound_texture) { [g_bound_texture release]; g_bound_texture = nil; }
        if (g_ds_tex) { [g_ds_tex release]; g_ds_tex = nil; }
        if (g_vis_buf) { [g_vis_buf release]; g_vis_buf = nil; }
        if (g_gamma_lut) { [g_gamma_lut release]; g_gamma_lut = nil; }
        if (g_present_tex) { [g_present_tex release]; g_present_tex = nil; }
        if (g_gamma_pipe) { [g_gamma_pipe release]; g_gamma_pipe = nil; }
        if (g_present_cb) { [g_present_cb release]; g_present_cb = nil; }
        g_gamma_active = 0;
        release_display();
        if (g_blit_pipe) { [g_blit_pipe release]; g_blit_pipe = nil; }
        g_vis_next_offset = 0;
        g_vis_free_n = 0;
        destroy_bundle(g_default_bundle); g_default_bundle = NULL;
        destroy_bundle(g_textured_bundle); g_textured_bundle = NULL;
        for (int i = 0; i < g_pipeline_n; i++) destroy_bundle(g_pipeline_cache[i]);
        g_pipeline_n = 0;
        for (int i = 0; i < g_depth_n; i++) if (g_depth_states[i]) [g_depth_states[i] release];
        g_depth_n = 0;
        invalidate_sampler_cache();
        for (int i = 0; i < 16; i++) if (g_sampler_a[i]) { [g_sampler_a[i] release]; g_sampler_a[i] = nil; }
        if (g_cmd_queue) { [g_cmd_queue release]; g_cmd_queue = nil; }
        if (g_dev) { [g_dev release]; g_dev = nil; }
        g_metal_active = 0;
    }
}


int hle_d3d9_metal_clear(uint32_t flags, uint32_t color, float z, uint32_t stencil) {
    if (!g_metal_active || !g_rt_tex) return 0;
    /* A Metal clear needs its own render pass. D3D9 allows Clear between
     * BeginScene and EndScene, so the scene's encoder is reopened below;
     * without it every later draw of the scene would be dropped. */
    int in_scene = g_curr_encoder != nil;

    @autoreleasepool {
        if (g_curr_encoder) {
            [g_curr_encoder endEncoding];
            [g_curr_encoder release];       /* retained when stored in the global */
            g_curr_encoder = nil;
        }
        if (!g_curr_cmd_buf) {
            /* commandBuffer is autoreleased: keep it past this pool's drain. */
            g_curr_cmd_buf = [[g_cmd_queue commandBuffer] retain];
        }

        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        apply_visibility(rpd);
        if (flags & D3DCLEAR_TARGET) {
            rpd.colorAttachments[0].texture = current_rt_view();
            rpd.colorAttachments[0].loadAction = MTLLoadActionClear;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore; apply_msaa_resolve(rpd);
            float a = ((color >> 24) & 0xFF) / 255.0f;
            float r = ((color >> 16) & 0xFF) / 255.0f;
            float g = ((color >> 8) & 0xFF) / 255.0f;
            float b = (color & 0xFF) / 255.0f;
            rpd.colorAttachments[0].clearColor = MTLClearColorMake(r, g, b, a);
        }

        if ((flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && g_ds_tex) {
            if (flags & D3DCLEAR_ZBUFFER) {
                rpd.depthAttachment.texture = current_ds_texture();
                rpd.depthAttachment.loadAction = MTLLoadActionClear;
                rpd.depthAttachment.storeAction = MTLStoreActionStore;
                rpd.depthAttachment.clearDepth = (double)z;
            }
            if ((flags & D3DCLEAR_STENCIL) && g_ds_has_stencil) {
                rpd.stencilAttachment.texture = current_ds_texture();
                rpd.stencilAttachment.loadAction = MTLLoadActionClear;
                rpd.stencilAttachment.storeAction = MTLStoreActionStore;
                rpd.stencilAttachment.clearStencil = (uint8_t)stencil;
            }
        }

        id<MTLRenderCommandEncoder> enc = [g_curr_cmd_buf renderCommandEncoderWithDescriptor:rpd];
        [enc endEncoding];
    }
    if (in_scene) hle_d3d9_metal_begin_scene();
    return 0;
}

int hle_d3d9_metal_begin_scene(void) {
    if (!g_metal_active || !g_rt_tex) return 0;
    @autoreleasepool {
        if (!g_curr_cmd_buf) {
            g_curr_cmd_buf = [[g_cmd_queue commandBuffer] retain];
        }
        if (!g_curr_encoder) {
            MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            rpd.colorAttachments[0].texture = current_rt_view();
            rpd.colorAttachments[0].loadAction = MTLLoadActionLoad;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore; apply_msaa_resolve(rpd);
            if (g_ds_tex) {
                apply_depth_attachment(rpd, MTLLoadActionLoad);
            }
            apply_visibility(rpd);
            /* The encoder is autoreleased too: keep it across pools so
             * DrawPrimitive can use it after BeginScene returns. */
            g_curr_encoder = [[g_curr_cmd_buf renderCommandEncoderWithDescriptor:rpd] retain];
        }
    }
    return 0;
}

int hle_d3d9_metal_end_scene(void) {
    if (!g_metal_active) return 0;
    @autoreleasepool {
        if (g_curr_encoder) {
            [g_curr_encoder endEncoding];
            [g_curr_encoder release];
            g_curr_encoder = nil;
        }
    }
    return 0;
}

/* Present-time gamma pass.  The D3DGAMMARAMP entries are 16-bit values; a
 * 256x1 RGBA16Unorm texture stores them and the fragment shader remaps each
 * 8-bit channel through its own ramp.  Rendering into a separate texture
 * keeps GetRenderTargetData / surface reads linear, matching D3D9 semantics
 * (the ramp belongs to the swap chain, not to the render target). */
static const char *s_gamma_vs =
"#include <metal_stdlib>\nusing namespace metal;\n"
"struct GOut { float4 pos [[position]]; };\n"
"vertex GOut gamma_vs(uint vid [[vertex_id]]) {\n"
"  GOut o;\n"
"  float x = (vid == 1u) ? 3.0f : -1.0f;\n"
"  float y = (vid == 2u) ? 3.0f : -1.0f;\n"
"  o.pos = float4(x, y, 0.0f, 1.0f);\n"
"  return o;\n}\n";

static const char *s_gamma_fs =
"#include <metal_stdlib>\nusing namespace metal;\n"
"fragment float4 gamma_fs(float4 pos [[position]],\n"
"  texture2d<float, access::read> src [[texture(0)]],\n"
"  texture2d<float, access::read> lut [[texture(1)]]) {\n"
"  float4 c = src.read(uint2(pos.xy));\n"
"  uint ri = clamp(uint(round(c.r * 255.0f)), 0u, 255u);\n"
"  uint gi = clamp(uint(round(c.g * 255.0f)), 0u, 255u);\n"
"  uint bi = clamp(uint(round(c.b * 255.0f)), 0u, 255u);\n"
"  float4 r = lut.read(uint2(ri, 0u));\n"
"  float4 g = lut.read(uint2(gi, 0u));\n"
"  float4 b = lut.read(uint2(bi, 0u));\n"
"  return float4(r.r, g.g, b.b, c.a);\n}\n";

void hle_d3d9_metal_set_gamma_ramp(const uint16_t ramp[256][3]) {
    if (!g_metal_active || !ramp) return;
    @autoreleasepool {
        if (!g_gamma_lut) {
            MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Unorm
                                                                                        width:256 height:1 mipmapped:NO];
            d.usage = MTLTextureUsageShaderRead;
            d.storageMode = MTLStorageModeShared;
            g_gamma_lut = [g_dev newTextureWithDescriptor:d];
        }
        uint16_t pixels[256][4];
        for (unsigned i = 0; i < 256; i++) {
            pixels[i][0] = ramp[i][0];
            pixels[i][1] = ramp[i][1];
            pixels[i][2] = ramp[i][2];
            pixels[i][3] = 0xFFFFu;
        }
        [g_gamma_lut replaceRegion:MTLRegionMake2D(0, 0, 256, 1)
                       mipmapLevel:0 withBytes:pixels bytesPerRow:256 * sizeof(pixels[0])];
        g_gamma_active = 1;
    }
}

static id<MTLRenderPipelineState> gamma_pipeline(void) {
    if (g_gamma_pipe) return g_gamma_pipe;
    NSError *err = nil;
    id<MTLLibrary> lib = [g_dev newLibraryWithSource:[NSString stringWithUTF8String:s_gamma_vs]
                                            options:nil error:&err];
    id<MTLFunction> vs = lib ? [lib newFunctionWithName:@"gamma_vs"] : nil;
    [lib release];
    lib = [g_dev newLibraryWithSource:[NSString stringWithUTF8String:s_gamma_fs]
                              options:nil error:&err];
    id<MTLFunction> fs = lib ? [lib newFunctionWithName:@"gamma_fs"] : nil;
    [lib release];
    if (!vs || !fs) {
        fprintf(stderr, "[d3d9_metal] gamma pipeline compile failed: %s\n",
                err ? err.localizedDescription.UTF8String : "unknown");
        [vs release]; [fs release];
        return nil;
    }
    MTLRenderPipelineDescriptor *pdesc = [[MTLRenderPipelineDescriptor alloc] init];
    pdesc.vertexFunction = vs;
    pdesc.fragmentFunction = fs;
    pdesc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    g_gamma_pipe = [g_dev newRenderPipelineStateWithDescriptor:pdesc error:&err];
    [pdesc release];
    [vs release]; [fs release];
    return g_gamma_pipe;
}

int hle_d3d9_metal_read_present_pixels(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                       void *out, uint32_t out_bytes_per_row) {
    if (!g_metal_active || !g_present_tex || !out || !w || !h) return -1;
    @autoreleasepool {
        flush_gpu();
        if (g_present_cb) {
            [g_present_cb waitUntilCompleted];
            [g_present_cb release];
            g_present_cb = nil;
        }
        [g_present_tex getBytes:out bytesPerRow:out_bytes_per_row
                    fromRegion:MTLRegionMake2D(x, y, w, h) mipmapLevel:0];
    }
    return 0;
}

/* ---- Windowed presentation ---------------------------------------------
 * Public D3D9 swap chain: at Present the backbuffer is copied into the next
 * CAMetalLayer drawable. A single full-screen triangle samples the (gamma
 * corrected) render target; the source/destination RECTs of Present map
 * destination pixels back to source pixels, so scaling and cropping work for
 * windowed and fullscreen mode alike. */
static const char *s_blit_fs =
"#include <metal_stdlib>\nusing namespace metal;\n"
"struct BlitParams {\n"
"  float4 src;    // source RECT in source pixels (left,top,right,bottom)\n"
"  float4 dst;    // destination RECT in drawable pixels\n"
"  float2 srcSize;\n"
"  float2 pad;\n"
"};\n"
"fragment float4 blit_fs(float4 pos [[position]],\n"
"  constant BlitParams& p [[buffer(0)]],\n"
"  texture2d<float, access::read> src [[texture(0)]]) {\n"
"  float sx = p.src.x + (pos.x - p.dst.x) * (p.src.z - p.src.x) / max(p.dst.z - p.dst.x, 1.0f);\n"
"  float sy = p.src.y + (pos.y - p.dst.y) * (p.src.w - p.src.y) / max(p.dst.w - p.dst.y, 1.0f);\n"
"  int2 q = clamp(int2(sx, sy), int2(0), int2(p.srcSize) - int2(1));\n"
"  return src.read(uint2(q));\n}\n";

typedef struct { float src[4], dst[4], srcSize[2], pad[2]; } blit_params_t;

static id<MTLRenderPipelineState> blit_pipeline(void) {
    if (g_blit_pipe) return g_blit_pipe;
    NSError *err = nil;
    id<MTLLibrary> lib = [g_dev newLibraryWithSource:[NSString stringWithUTF8String:s_gamma_vs]
                                            options:nil error:&err];
    id<MTLFunction> vs = lib ? [lib newFunctionWithName:@"gamma_vs"] : nil;
    [lib release];
    lib = [g_dev newLibraryWithSource:[NSString stringWithUTF8String:s_blit_fs]
                             options:nil error:&err];
    id<MTLFunction> fs = lib ? [lib newFunctionWithName:@"blit_fs"] : nil;
    [lib release];
    if (!vs || !fs) {
        fprintf(stderr, "[d3d9_metal] blit pipeline compile failed: %s\n",
                err ? err.localizedDescription.UTF8String : "unknown");
        [vs release]; [fs release];
        return nil;
    }
    MTLRenderPipelineDescriptor *pdesc = [[MTLRenderPipelineDescriptor alloc] init];
    pdesc.vertexFunction = vs;
    pdesc.fragmentFunction = fs;
    pdesc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    g_blit_pipe = [g_dev newRenderPipelineStateWithDescriptor:pdesc error:&err];
    [pdesc release];
    [vs release]; [fs release];
    return g_blit_pipe;
}

static void release_display(void) {
    if (g_display_cb) { [g_display_cb waitUntilCompleted]; [g_display_cb release]; g_display_cb = nil; }
    if (g_drawable_tex) { [g_drawable_tex release]; g_drawable_tex = nil; }
    if (g_metal_view && g_window) { SDL_Metal_DestroyView(g_metal_view); g_metal_view = NULL; }
    g_window = NULL;
    g_layer = nil;          /* non-owning: SDL or the host owns it */
    g_display_active = 0;
}

void hle_d3d9_metal_set_window(void *sdl_window) {
    if (!g_metal_active) return;
    @autoreleasepool {
        release_display();
        if (!sdl_window || !SDL_WasInit(SDL_INIT_VIDEO)) return;
        const char *drv = SDL_GetCurrentVideoDriver();
        if (drv && !strcmp(drv, "dummy")) {
            fprintf(stderr, "[d3d9_metal] SDL dummy driver: no window display\n");
            return;
        }
        SDL_Window *w = (SDL_Window *)sdl_window;
        if (!(SDL_GetWindowFlags(w) & SDL_WINDOW_SHOWN)) return;
        SDL_MetalView view = SDL_Metal_CreateView(w);
        if (!view) { fprintf(stderr, "[d3d9_metal] SDL_Metal_CreateView: %s\n", SDL_GetError()); return; }
        CAMetalLayer *layer = (CAMetalLayer *)SDL_Metal_GetLayer(view);
        if (!layer) {
            fprintf(stderr, "[d3d9_metal] SDL_Metal_GetLayer: %s\n", SDL_GetError());
            SDL_Metal_DestroyView(view);
            return;
        }
        if (g_dev) layer.device = g_dev;   /* otherwise nextDrawable returns nil */
        layer.framebufferOnly = NO;   /* drawable readback for tests */
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.displaySyncEnabled = g_vsync_enabled ? YES : NO;
        g_metal_view = view;
        g_window = w;
        g_layer = layer;
        g_display_active = 1;
    }
}

void hle_d3d9_metal_set_layer(void *cametal_layer) {
    if (!g_metal_active) return;
    @autoreleasepool {
        release_display();
        if (!cametal_layer) return;
        CAMetalLayer *l = (CAMetalLayer *)cametal_layer;
        if (g_dev) l.device = g_dev;
        l.framebufferOnly = NO;
        l.pixelFormat = MTLPixelFormatBGRA8Unorm;
        l.displaySyncEnabled = g_vsync_enabled ? YES : NO;
        g_layer = l;
        g_display_active = 1;
    }
}

void *hle_d3d9_metal_create_layer(void) {
    @autoreleasepool {
        CAMetalLayer *l = [[CAMetalLayer alloc] init];
        if (g_dev) l.device = g_dev;
        l.framebufferOnly = NO;
        l.pixelFormat = MTLPixelFormatBGRA8Unorm;
        return (void *)l;   /* caller owns it */
    }
}

void hle_d3d9_metal_release_layer(void *layer) {
    if (layer) @autoreleasepool { [(CAMetalLayer *)layer release]; }
}

void hle_d3d9_metal_set_present_params(const int32_t src[4], const int32_t dst[4],
                                       uint32_t fullscreen) {
    if (src) memcpy(g_src_rect, src, sizeof g_src_rect);
    else memset(g_src_rect, 0, sizeof g_src_rect);
    if (dst) memcpy(g_dst_rect, dst, sizeof g_dst_rect);
    else memset(g_dst_rect, 0, sizeof g_dst_rect);
    g_fullscreen = fullscreen;
}

/* Find the SDL application window when no host set one. The games create
 * their SDL_Window before CreateDevice/Reset; scanning SDL's window IDs finds
 * it without any game change. Hidden windows and the dummy driver are skipped
 * so headless test mode keeps the offscreen-only behaviour. */
static void auto_bind_window(uint32_t width, uint32_t height) {
    if (g_display_active || !SDL_WasInit(SDL_INIT_VIDEO)) return;
    const char *drv = SDL_GetCurrentVideoDriver();
    if (drv && !strcmp(drv, "dummy")) return;
    SDL_Window *best = NULL;
    for (Uint32 id = 1; id <= 4096; ++id) {
        SDL_Window *win = SDL_GetWindowFromID(id);
        if (!win || !(SDL_GetWindowFlags(win) & SDL_WINDOW_SHOWN)) continue;
        int ww = 0, wh = 0;
        SDL_GetWindowSize(win, &ww, &wh);
        if (ww == (int)width && wh == (int)height) { best = win; break; }
        if (!best) best = win;
    }
    if (best) hle_d3d9_metal_set_window(best);
}

static void display_drawable(void) {
    if (!g_display_active || !g_layer || !g_cmd_queue) return;
    id<MTLTexture> source = (g_gamma_active && g_present_tex) ? g_present_tex : msaa_resolved_texture();
    if (!source || !source.width || !source.height) return;
    @autoreleasepool {
        CGSize dsize = CGSizeMake((CGFloat)source.width, (CGFloat)source.height);
        if (!CGSizeEqualToSize(g_layer.drawableSize, dsize)) [g_layer setDrawableSize:dsize];
        id<CAMetalDrawable> drawable = [g_layer nextDrawable];
        if (!drawable || !drawable.texture) {
            fprintf(stderr, "[d3d9_metal] Present: no CAMetalDrawable\n");
            return;
        }
        id<MTLRenderPipelineState> pipe = blit_pipeline();
        if (!pipe) return;
        blit_params_t bp;
        int32_t sr[4] = { 0, 0, (int32_t)source.width, (int32_t)source.height };
        int32_t dr[4] = { 0, 0, (int32_t)drawable.texture.width, (int32_t)drawable.texture.height };
        if (g_src_rect[2] > g_src_rect[0] && g_src_rect[3] > g_src_rect[1])
            memcpy(sr, g_src_rect, sizeof sr);
        if (g_dst_rect[2] > g_dst_rect[0] && g_dst_rect[3] > g_dst_rect[1])
            memcpy(dr, g_dst_rect, sizeof dr);
        for (int i = 0; i < 4; i++) { bp.src[i] = (float)sr[i]; bp.dst[i] = (float)dr[i]; }
        bp.srcSize[0] = (float)source.width;
        bp.srcSize[1] = (float)source.height;
        bp.pad[0] = bp.pad[1] = 0.0f;
        id<MTLCommandBuffer> cb = [g_cmd_queue commandBuffer];
        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        rpd.colorAttachments[0].texture = drawable.texture;
        rpd.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
        [enc setRenderPipelineState:pipe];
        [enc setFragmentBytes:&bp length:sizeof bp atIndex:0];
        [enc setFragmentTexture:source atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb presentDrawable:drawable];
        [cb commit];
        if (g_display_cb) [g_display_cb release];
        g_display_cb = [cb retain];
        if (g_drawable_tex) [g_drawable_tex release];
        g_drawable_tex = [drawable.texture retain];
        (void)g_fullscreen;   // rects already describe windowed/fullscreen blit
    }
}

int hle_d3d9_metal_read_drawable_pixels(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                        void *out, uint32_t out_bytes_per_row) {
    if (!g_display_active || !g_drawable_tex || !out || !w || !h) return -1;
    @autoreleasepool {
        if (g_display_cb) [g_display_cb waitUntilCompleted];
        [g_drawable_tex getBytes:out bytesPerRow:out_bytes_per_row
                     fromRegion:MTLRegionMake2D(x, y, w, h) mipmapLevel:0];
    }
    return 0;
}

/* Marker every 120 frames: how many draws reached Metal and how many were
 * dropped, and what the last render target was. A black picture with
 * draws > 0 and dropped 0 points at shading or targets, not at refusals. */
static unsigned g_stat_draws, g_stat_dropped;   /* draws reaching Metal / dropped */
static void frame_marker(void) {
    static unsigned frame;
    static int on = -1;                     /* HLE_D3D9_STATS=1: a line every 120 frames */
    if (on < 0) { const char *e = getenv("HLE_D3D9_STATS"); on = e && *e == '1'; }
    if (!on) { g_stat_draws = g_stat_dropped = 0; return; }
    if (++frame % 120u) return;
    id<MTLTexture> t = g_rt_tex;
    static uint64_t last_ns;
    struct timespec now_ts;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    uint64_t now_ns = (uint64_t)now_ts.tv_sec * 1000000000ull + (uint64_t)now_ts.tv_nsec;
    double secs = last_ns ? (double)(now_ns - last_ns) / 1e9 : 0.0;
    last_ns = now_ns;
    fprintf(stderr, "[d3d9_metal] MARK fps %.1f\n", secs > 0.0 ? 120.0 / secs : 0.0);
    fprintf(stderr, "[d3d9_metal] MARK frame %u: %u draws, %u dropped in the last 120 frames, %d shader pairs, rt %ux%u fmt %lu\n",
            frame, g_stat_draws, g_stat_dropped, g_pipeline_n,
            t ? (unsigned)t.width : 0u, t ? (unsigned)t.height : 0u, t ? (unsigned long)t.pixelFormat : 0ul);
    g_stat_draws = g_stat_dropped = 0;
}

int hle_d3d9_metal_present(void) {
    frame_marker();
    if (!g_metal_active) return 0;
    @autoreleasepool {
        if (g_curr_encoder) {
            [g_curr_encoder endEncoding];
            [g_curr_encoder release];
            g_curr_encoder = nil;
        }
        if (g_curr_cmd_buf) {
            [g_curr_cmd_buf commit];
            /* Both fixes for the Present/getBytes race: wait here (main's
             * variant) and keep the buffer so a later pixel read also waits
             * via flush_gpu (this task's variant). The second wait is cheap
             * once the command buffer is complete. */
            [g_curr_cmd_buf waitUntilCompleted];
            if (g_pending_draw_cb) [g_pending_draw_cb release];
            g_pending_draw_cb = [g_curr_cmd_buf retain];
            [g_curr_cmd_buf release];
            g_curr_cmd_buf = nil;
        }
        g_snap_outstanding = 0;
        if (g_gamma_active && g_rt_tex) {
            if (!g_present_tex || g_present_tex.width != g_rt_tex.width ||
                g_present_tex.height != g_rt_tex.height) {
                if (g_present_tex) { [g_present_tex release]; g_present_tex = nil; }
                MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                           width:g_rt_tex.width
                                                                                          height:g_rt_tex.height
                                                                                       mipmapped:NO];
                d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
                d.storageMode = MTLStorageModeShared;
                g_present_tex = [g_dev newTextureWithDescriptor:d];
            }
            id<MTLRenderPipelineState> pipe = gamma_pipeline();
            if (g_present_tex && pipe && g_gamma_lut) {
                id<MTLCommandBuffer> cb = [g_cmd_queue commandBuffer];
                MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                rpd.colorAttachments[0].texture = g_present_tex;
                rpd.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                rpd.colorAttachments[0].storeAction = MTLStoreActionStore; apply_msaa_resolve(rpd);
                id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
                [enc setRenderPipelineState:pipe];
                [enc setFragmentTexture:msaa_resolved_texture() atIndex:0];
                [enc setFragmentTexture:g_gamma_lut atIndex:1];
                [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                [enc endEncoding];
                if (g_present_cb) [g_present_cb release];
                g_present_cb = [cb retain];
                [cb commit];
            } else {
                fprintf(stderr, "[d3d9_metal] Present: gamma pass unavailable\n");
            }
        }
        /* Windowed presentation: copy the (gamma-corrected) backbuffer into
         * the CAMetalLayer drawable. Headless/test mode has no layer and keeps
         * the offscreen-only behaviour above. */
        display_drawable();
    }
    return 0;
}

static MTLPixelFormat d3d_to_mtl_format(uint32_t fmt) {
    switch (fmt) {
    case D3DFMT_A8R8G8B8:
    case D3DFMT_X8R8G8B8:
        return MTLPixelFormatBGRA8Unorm;
    case D3DFMT_A8B8G8R8:
    case D3DFMT_X8B8G8R8:
        return MTLPixelFormatRGBA8Unorm;
    case D3DFMT_DXT1:
        return MTLPixelFormatBC1_RGBA;
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
        return MTLPixelFormatBC2_RGBA;
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
        return MTLPixelFormatBC3_RGBA;
    case D3DFMT_A16B16G16R16F:
        return MTLPixelFormatRGBA16Float;
    case D3DFMT_R16F:
        return MTLPixelFormatR16Float;
    case D3DFMT_R32F:
        return MTLPixelFormatR32Float;
    case D3DFMT_G16R16F:
        return MTLPixelFormatRG16Float;
    case D3DFMT_UNKNOWN:
    case D3DFMT_MULTI2_ARGB8:
        /* Honest: these have no texture representation at all. Callers must
         * check and return NOTAVAILABLE instead of a fake BGRA8 texture. */
        return MTLPixelFormatInvalid;
    default:
        /* 16-bit/luminance and other convertible formats are emulated as
         * BGRA8 with CPU-side conversion (d3d9_format_to_bgra8). This is a
         * documented emulation, not a fake: sampling matches the D3D9 colour. */
        return MTLPixelFormatBGRA8Unorm;
    }
}

static uint32_t d3d9_mip_levels(uint32_t w, uint32_t h) {
    uint32_t n = 1;
    while (w > 1 || h > 1) { if (w > 1) w >>= 1; if (h > 1) h >>= 1; n++; }
    return n;
}

/* Texture usage for the next create_texture: render-target textures must
 * also be renderable, so a surface of the texture can draw into it. */
static MTLTextureUsage g_next_tex_usage = MTLTextureUsageShaderRead;
void *hle_d3d9_metal_create_rt_texture(uint32_t width, uint32_t height, uint32_t format, int is_cube, uint32_t levels) {
    g_next_tex_usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    void *t = hle_d3d9_metal_create_texture(width, height, format, is_cube, levels);
    g_next_tex_usage = MTLTextureUsageShaderRead;
    if (!t) fprintf(stderr, "[d3d9_metal] ERROR render-target texture %ux%u fmt %u could not be created\n", width, height, format);
    return t;
}
/* One mip level (and cube face) of a texture as its own render target. The
 * view shares the texture's storage: drawing into it is what a later
 * SetTexture samples. Returned retained; release with destroy_render_target. */
void *hle_d3d9_metal_texture_level_view(void *tex, uint32_t level, uint32_t face) {
    id<MTLTexture> t = (id<MTLTexture>)tex;
    if (!t) return NULL;
    if (!(t.usage & MTLTextureUsageRenderTarget)) {
        fprintf(stderr, "[d3d9_metal] ERROR texture level view: texture is not renderable\n");
        return NULL;
    }
    if (t.textureType == MTLTextureType2D && t.mipmapLevelCount == 1 && level == 0) return (void *)[t retain];
    id<MTLTexture> v = [t newTextureViewWithPixelFormat:t.pixelFormat textureType:MTLTextureType2D
                                                 levels:NSMakeRange(level, 1)
                                                 slices:NSMakeRange(t.textureType == MTLTextureTypeCube ? face : 0, 1)];
    if (!v) fprintf(stderr, "[d3d9_metal] ERROR texture level view %u/%u failed\n", level, face);
    return (void *)v;
}

void *hle_d3d9_metal_create_texture(uint32_t width, uint32_t height, uint32_t format, int is_cube, uint32_t levels) {
    if (!g_metal_active && hle_d3d9_metal_enable() != 0) return NULL;

    @autoreleasepool {
        uint32_t w = width ? width : 1;
        uint32_t h = height ? height : 1;
        uint32_t maxLevels = d3d9_mip_levels(w, h);
        if (levels == 0) levels = maxLevels;
        if (levels > maxLevels) levels = maxLevels;
        MTLPixelFormat mtl_fmt = d3d_to_mtl_format(format);
        if (mtl_fmt == MTLPixelFormatInvalid) {
            fprintf(stderr, "[d3d9_metal] create_texture: unsupported format %u\n", format);
            return NULL;
        }
        MTLTextureDescriptor *desc = nil;
        if (is_cube) {
            desc = [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:mtl_fmt
                                                                        size:w
                                                                   mipmapped:(levels > 1)];
            desc.textureType = MTLTextureTypeCube;
        } else {
            desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:mtl_fmt
                                                                     width:w
                                                                    height:h
                                                                 mipmapped:(levels > 1)];
        }
        if (levels > 1) desc.mipmapLevelCount = levels;
        desc.usage = g_next_tex_usage;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [g_dev newTextureWithDescriptor:desc];
        if (!tex) fprintf(stderr, "[d3d9_metal] create_texture failed w=%u h=%u fmt=%u cube=%d levels=%u\n", w, h, format, is_cube, levels);
        return (void *)tex;
    }
}

void *hle_d3d9_metal_create_volume_texture(uint32_t width, uint32_t height, uint32_t depth, uint32_t levels, uint32_t format) {
    if (!g_metal_active && hle_d3d9_metal_enable() != 0) return NULL;

    @autoreleasepool {
        MTLPixelFormat mtl_fmt = d3d_to_mtl_format(format);
        if (mtl_fmt == MTLPixelFormatInvalid) {
            fprintf(stderr, "[d3d9_metal] create_volume_texture: unsupported format %u\n", format);
            return NULL;
        }
        MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:mtl_fmt
                                                                                        width:width ? width : 1
                                                                                       height:height ? height : 1
                                                                                    mipmapped:(levels > 1)];
        desc.textureType = MTLTextureType3D;
        desc.depth = depth ? depth : 1;
        if (levels > 1) {
            desc.mipmapLevelCount = levels;
        }
        desc.usage = MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [g_dev newTextureWithDescriptor:desc];
        return (void *)tex;
    }
}

void hle_d3d9_metal_upload_volume_texture(void *tex, int level, const void *bytes, uint32_t bytes_per_row, uint32_t bytes_per_image) {
    if (!tex || !bytes) return;
    @autoreleasepool {
        id<MTLTexture> mtl_tex = (id<MTLTexture>)tex;
        NSUInteger w = mtl_tex.width >> level;
        NSUInteger h = mtl_tex.height >> level;
        NSUInteger d = mtl_tex.depth >> level;
        if (w == 0) w = 1;
        if (h == 0) h = 1;
        if (d == 0) d = 1;

        MTLRegion region = MTLRegionMake3D(0, 0, 0, w, h, d);
        [mtl_tex replaceRegion:region
                   mipmapLevel:(NSUInteger)level
                         slice:0
                     withBytes:bytes
                   bytesPerRow:(NSUInteger)bytes_per_row
                 bytesPerImage:(NSUInteger)bytes_per_image];
    }
}

int hle_d3d9_metal_read_volume_texture(void *tex, int level, void *out, uint32_t bytes_per_row, uint32_t bytes_per_image) {
    if (!g_metal_active || !tex || !out) return -1;
    @autoreleasepool {
        flush_gpu();
        id<MTLTexture> mtl_tex = (id<MTLTexture>)tex;
        NSUInteger w = mtl_tex.width >> level;
        NSUInteger h = mtl_tex.height >> level;
        NSUInteger d = mtl_tex.depth >> level;
        if (w == 0) w = 1;
        if (h == 0) h = 1;
        if (d == 0) d = 1;

        MTLRegion region = MTLRegionMake3D(0, 0, 0, w, h, d);
        [mtl_tex getBytes:out
              bytesPerRow:(NSUInteger)bytes_per_row
            bytesPerImage:(NSUInteger)bytes_per_image
               fromRegion:region
              mipmapLevel:(NSUInteger)level
                    slice:0];
    }
    return 0;
}

void hle_d3d9_metal_destroy_texture(void *tex) {
    if (tex) {
        id<MTLTexture> mtl_tex = (id<MTLTexture>)tex;
        [mtl_tex release];
    }
}

/* Texture upload counters for HLE_PERF_SPLIT=1 attribution (see Present).
 * Counting is always on (two integer adds); only the extended output line
 * is gated behind the environment switch. */
static uint64_t g_tex_uploads, g_tex_upload_bytes;
void hle_d3d9_metal_upload_stats(uint64_t *uploads, uint64_t *bytes) {
    if (uploads) *uploads = g_tex_uploads;
    if (bytes) *bytes = g_tex_upload_bytes;
}
void hle_d3d9_metal_upload_texture(void *tex, int face, int level, const void *bytes, uint32_t bytes_per_row) {
    if (!tex || !bytes) return;
    { id<MTLTexture> mt = (id<MTLTexture>)tex;
      NSUInteger uw = mt.width >> level; if (uw == 0) uw = 1;
      NSUInteger uh = mt.height >> level; if (uh == 0) uh = 1;
      g_tex_uploads++;
      g_tex_upload_bytes += (uint64_t)uh * (uint64_t)bytes_per_row;
      (void)uw; }
    @autoreleasepool {
        flush_gpu();
        id<MTLTexture> mtl_tex = (id<MTLTexture>)tex;
        NSUInteger w = mtl_tex.width >> level;
        NSUInteger h = mtl_tex.height >> level;
        if (w == 0) w = 1;
        if (h == 0) h = 1;

        MTLRegion region = MTLRegionMake2D(0, 0, w, h);
        [mtl_tex replaceRegion:region
                   mipmapLevel:(NSUInteger)level
                         slice:(NSUInteger)face
                     withBytes:bytes
                   bytesPerRow:(NSUInteger)bytes_per_row
                 bytesPerImage:0];
    }
}

/* Buffer renaming: a buffer that has not been written since it was last bound
 * needs no copy at bind time. The generation is bumped on every upload; a
 * DISCARD lock gets new storage and the old one is freed when the command
 * buffer that may still reference it has completed. */
typedef struct {
    id<MTLBuffer> mtl;          /* key: the buffer handed to the guest layer */
    uint32_t gen;               /* writes since creation / rename */
    uint32_t bound_gen;         /* generation of the last bind snapshot */
    int      has_snapshot;       /* the last bind owns an immutable snapshot */
    int      fresh;              /* first upload after create/rename: no copy yet */
} buf_track_t;
#define MAX_BUF_TRACK 512
static buf_track_t g_buf_track[MAX_BUF_TRACK];
static int g_buf_track_n;
static uint64_t g_buf_copy_bytes, g_buf_copies;

/* Renamed buffers are not freed immediately: a draw already recorded in the
 * current command buffer may still reference the old one. The old buffer is
 * returned to this pool when that command buffer completes and is reused by the
 * next create/rename of the same size, so renaming does not allocate. */
#define MAX_BUF_POOL 64
static id<MTLBuffer> g_buf_pool[MAX_BUF_POOL];
static int g_buf_pool_n;

/* Obtain a shared buffer of exactly `size` bytes, reusing a pooled one when
 * possible. The returned buffer is owned by the caller (retain count 1). */
static id<MTLBuffer> acquire_buffer(uint32_t size) {
    if (size == 0) size = 16;
    while (g_buf_pool_n > 0) {
        id<MTLBuffer> b = g_buf_pool[--g_buf_pool_n];
        if (b.length == size) return b;
        [b release];
    }
    id<MTLBuffer> b = [g_dev newBufferWithLength:size options:MTLResourceStorageModeShared];
    return b;
}

uint64_t hle_d3d9_metal_buffer_stats(uint64_t *copies) {
    if (copies) *copies = g_buf_copies;
    return g_buf_copy_bytes;
}

static buf_track_t *buf_track(id<MTLBuffer> b, int create) {
    for (int i = 0; i < g_buf_track_n; i++)
        if (g_buf_track[i].mtl == b) return &g_buf_track[i];
    if (!create || g_buf_track_n >= MAX_BUF_TRACK) return NULL;
    buf_track_t *t = &g_buf_track[g_buf_track_n++];
    /* Every guest write bumps the generation (see upload_buffer). The bind
     * then takes an immutable snapshot; treating the first write as a
     * snapshot left the shared MTLBuffer mutable and let a later Lock in the
     * same frame overwrite vertices of a draw that was already recorded. */
    t->mtl = b; t->gen = 1; t->bound_gen = 1; t->has_snapshot = 1; t->fresh = 1;
    return t;
}
static void buf_track_forget(id<MTLBuffer> b) {
    for (int i = 0; i < g_buf_track_n; i++) {
        if (g_buf_track[i].mtl == b) {
            g_buf_track[i] = g_buf_track[g_buf_track_n - 1];
            g_buf_track_n--;
            return;
        }
    }
}

void *hle_d3d9_metal_create_buffer(uint32_t size, int is_index) {
    (void)is_index;
    if (!g_metal_active && hle_d3d9_metal_enable() != 0) return NULL;
    @autoreleasepool {
        if (size == 0) size = 16;
        id<MTLBuffer> buf = acquire_buffer(size);
        if (buf) buf_track(buf, 1);
        return (void *)buf;
    }
}

void hle_d3d9_metal_destroy_buffer(void *buf) {
    if (buf) {
        id<MTLBuffer> mtl_buf = (id<MTLBuffer>)buf;
        buf_track_forget(mtl_buf);
        [mtl_buf release];
    }
}

void hle_d3d9_metal_upload_buffer(void *buf, uint32_t offset, const void *bytes, uint32_t size) {
    if (!buf || !bytes || size == 0) return;
    id<MTLBuffer> mtl_buf = (id<MTLBuffer>)buf;
    if (offset + size <= mtl_buf.length) {
        memcpy((uint8_t *)mtl_buf.contents + offset, bytes, size);
        /* A buffer that is bound without a snapshot copy needs the CPU write
         * made visible to the GPU explicitly. */
        [mtl_buf didModifyRange:NSMakeRange(offset, size)];
        buf_track_t *t = buf_track(mtl_buf, 1);
        if (t) {
            /* A freshly renamed buffer is not referenced by any recorded
             * draw: its first upload is itself the snapshot. Later writes to
             * an already bound buffer need a copy so recorded draws keep
             * their contents. */
            if (t->fresh) t->fresh = 0;
            else { t->gen++; t->has_snapshot = 0; }
        }
    }
}

void *hle_d3d9_metal_rename_buffer(void *buf, int fresh_snapshot) {
    /* Public D3D9 Lock(DISCARD/no flags) hands out new storage; a recorded
     * draw must keep the old bytes. Give the guest a fresh Metal buffer and
     * return the old one to the size pool when the command buffer completes.
     * No snapshot copy is then needed at the next bind. */
    if (!buf || !g_dev) return buf;
    id<MTLBuffer> old = (id<MTLBuffer>)buf;
    id<MTLBuffer> fresh = acquire_buffer((uint32_t)old.length);
    if (!fresh) return buf;
    memcpy(fresh.contents, old.contents, (size_t)old.length);
    buf_track_t *nt = buf_track(fresh, 1);
    if (nt && !fresh_snapshot) {
        /* NOOVERWRITE writes in place: the first upload must bump the
         * generation so an already recorded draw keeps its old contents. */
        nt->fresh = 0;
    }
    id<MTLCommandBuffer> cb = g_curr_cmd_buf;
    if (cb) {
        [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
            (void)done;
            if (g_buf_pool_n < MAX_BUF_POOL) g_buf_pool[g_buf_pool_n++] = old;
            else [old release];
        }];
    } else {
        if (g_buf_pool_n < MAX_BUF_POOL) g_buf_pool[g_buf_pool_n++] = old;
        else [old release];
    }
    buf_track_forget(old);
    return (void *)fresh;
}
void *hle_d3d9_metal_create_pipeline(const char *vs_msl, const char *ps_msl) {
    if (!g_metal_active && hle_d3d9_metal_enable() != 0) return NULL;
    if (!vs_msl || !ps_msl) return NULL;
    /* Cache by the shader pair: a new PS with the same VS needs a new
     * pipeline, and caching only on the VS would silently keep the old one. */
    uint64_t h = msl_pair_hash(vs_msl, ps_msl);
    for (int i = 0; i < g_pipeline_n; i++) {
        pipe_bundle_t *b = g_pipeline_cache[i];
        if (b && b->hash == h && !strcmp(b->vs, vs_msl) && !strcmp(b->ps, ps_msl)) return b;
    }
    if (g_pipeline_n == g_pipeline_cap) {
        int cap = g_pipeline_cap ? g_pipeline_cap * 2 : 128;
        pipe_bundle_t **c = (pipe_bundle_t **)realloc(g_pipeline_cache, (size_t)cap * sizeof *c);
        if (!c) return NULL;
        g_pipeline_cache = c;
        g_pipeline_cap = cap;
    }
    int mixed = (strstr(vs_msl, "// FFP_VS_FOR_PS") != NULL);   /* FFP vertex + translated PS */
    int is_ffp = !mixed && (strstr(vs_msl, "ffp_vs") != NULL);
    const char *vs_fn = mixed ? "ffp_vs_ps" : is_ffp ? "ffp_vs" : "vs_main";
    const char *ps_fn = (!mixed && strstr(ps_msl, "ffp_ps")) ? "ffp_ps" : "ps_main";
    pipe_bundle_t *b = make_bundle(vs_msl, ps_msl, vs_fn, ps_fn, mixed ? 3 : is_ffp ? 2 : 1);
    if (b) g_pipeline_cache[g_pipeline_n++] = b;
    return b;
}

void hle_d3d9_metal_destroy_pipeline(void *pipe) {
    destroy_bundle((pipe_bundle_t *)pipe);
}

static MTLPrimitiveType primitive_type(int prim_type) {
    switch (prim_type) {
    case 1:  return MTLPrimitiveTypePoint;      /* D3DPT_POINTLIST */
    case 2:  return MTLPrimitiveTypeLine;       /* D3DPT_LINELIST */
    case 3:  return MTLPrimitiveTypeLineStrip;
    case 4:  return MTLPrimitiveTypeTriangle;
    case 5:  return MTLPrimitiveTypeTriangleStrip;
    default: return MTLPrimitiveTypeTriangle;
    }
}

static id<MTLRenderPipelineState> select_pipeline(void *pipe) {
    pipe_bundle_t *b = (pipe_bundle_t *)pipe;
    if (!b) b = g_bound_texture ? g_textured_bundle : g_default_bundle;
    return bundle_pipeline(b);
}

/* D3D9: Lock/Unlock without NOOVERWRITE must not change draws that are
  * already recorded. The draws only run on the GPU at commit time
  * (Present/flush), but the upload writes the shared MTLBuffer at once. So
  * binding uses a copy of the current contents; the command buffer keeps
  * it alive until it finishes (retainedReferences). */
static id<MTLBuffer> snap_buffer(void *buf) {
    if (!buf || !g_dev) return (id<MTLBuffer>)buf;
    id<MTLBuffer> src = (id<MTLBuffer>)buf;
    buf_track_t *t = buf_track(src, 0);
    /* No Lock/Unlock since the last bind: the contents are unchanged, so the
     * original buffer is safe for the draw and no copy is needed. */
    if (t && t->has_snapshot && t->gen == t->bound_gen) return src;
    id<MTLBuffer> c = [g_dev newBufferWithBytes:src.contents length:src.length
                                        options:MTLResourceStorageModeShared];
    if (c) {
        if (!t) t = buf_track(src, 1);
        if (t) { t->bound_gen = t->gen; t->has_snapshot = 1; }
        g_buf_copy_bytes += src.length;
        g_buf_copies++;
        g_snap_outstanding++;
        return [c autorelease];
    }
    return src;
}

static void prepare_encoder(id<MTLRenderPipelineState> pipe, void *vb, pipe_bundle_t *bundle) {
    [g_curr_encoder setRenderPipelineState:pipe];
    [g_curr_encoder setCullMode:cull_mode(g_cull_mode)];
    /* D3DRS_BLENDFACTOR (D3DBLEND_BLENDFACTOR/INVBLENDFACTOR): the factor is
     * encoder state in Metal, not pipeline state, so it is set here for every
     * draw instead of being baked into the pipeline key. */
    [g_curr_encoder setBlendColorRed:g_blend_color[0] green:g_blend_color[1]
                               blue:g_blend_color[2] alpha:g_blend_color[3]];
    id<MTLDepthStencilState> ds = current_depth_state();
    if (ds) [g_curr_encoder setDepthStencilState:ds];
    if (g_stencil_enable && g_ds_has_stencil)
        [g_curr_encoder setStencilReferenceValue:g_s_ref];
    apply_scissor();
    apply_viewport_clip(bundle);
    /* SetStreamSource(0, ..., OffsetInBytes, ...) is a byte offset, applied
     * here just like the extra streams' offsets. Folding it into the draw's
     * vertexStart/baseVertex instead rejects legal unaligned offsets. */
    if (vb) [g_curr_encoder setVertexBuffer:snap_buffer(vb)
                                    offset:(NSUInteger)g_stream0_offset atIndex:0];
    if (bundle && bundle->translated == 1) {
        static const float zero_attr[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        [g_curr_encoder setVertexBytes:zero_attr length:sizeof zero_attr atIndex:VS_ZERO_SLOT];
        for (int s = 1; s < VS_STREAMS; s++)
            if (g_vstream_buf[s] && g_vstream_off[s] < ((id<MTLBuffer>)g_vstream_buf[s]).length)
                [g_curr_encoder setVertexBuffer:snap_buffer(g_vstream_buf[s]) offset:g_vstream_off[s]
                                        atIndex:VS_STREAM_SLOT(s)];
    }
    if (bundle && bundle->translated == 2 && g_ffp_uniforms_size > 0) {
        [g_curr_encoder setVertexBytes:g_ffp_uniforms length:g_ffp_uniforms_size atIndex:1];
        [g_curr_encoder setFragmentBytes:g_ffp_uniforms length:g_ffp_uniforms_size atIndex:1];
    } else if (bundle && bundle->translated == 3) {
        /* FFP vertex stage + translated pixel shader: FFP uniforms for the
         * vertex function, the pixel shader's c/ci/cb and fog for fragment. */
        if (g_ffp_uniforms_size > 0) {
            [g_curr_encoder setVertexBytes:g_ffp_uniforms length:g_ffp_uniforms_size atIndex:1];
            [g_curr_encoder setFragmentBytes:g_ffp_uniforms length:g_ffp_uniforms_size atIndex:5];
        }
        [g_curr_encoder setFragmentBytes:g_ps_const_f length:sizeof(g_ps_const_f) atIndex:1];
        [g_curr_encoder setFragmentBytes:g_ps_const_i length:sizeof(g_ps_const_i) atIndex:2];
        [g_curr_encoder setFragmentBytes:g_ps_const_b length:sizeof(g_ps_const_b) atIndex:3];
    } else {
        /* Translated shaders read c/ci/cb from [[buffer(1..3)]] in both stages. */
        [g_curr_encoder setVertexBytes:g_vs_const_f length:sizeof(g_vs_const_f) atIndex:1];
        [g_curr_encoder setFragmentBytes:g_ps_const_f length:sizeof(g_ps_const_f) atIndex:1];
        [g_curr_encoder setVertexBytes:g_vs_const_i length:sizeof(g_vs_const_i) atIndex:2];
        [g_curr_encoder setFragmentBytes:g_ps_const_i length:sizeof(g_ps_const_i) atIndex:2];
        [g_curr_encoder setVertexBytes:g_vs_const_b length:sizeof(g_vs_const_b) atIndex:3];
        [g_curr_encoder setFragmentBytes:g_ps_const_b length:sizeof(g_ps_const_b) atIndex:3];
    }
    /* buffer(4): user clip planes for both FFP and translated shaders. */
    [g_curr_encoder setVertexBytes:g_clip_uniforms length:sizeof(g_clip_uniforms) atIndex:4];
    [g_curr_encoder setFragmentBytes:g_clip_uniforms length:sizeof(g_clip_uniforms) atIndex:4];
    /* buffer(5): FOG (first fields of ffp_uniforms_payload_t) for translated
     * shaders; FFP shaders keep their own uniform block at index 1. */
    if (bundle && bundle->translated == 1 && g_ffp_uniforms_size > 0) {
        [g_curr_encoder setFragmentBytes:g_ffp_uniforms length:g_ffp_uniforms_size atIndex:5];
    }
    for (uint32_t i = 0; i < 16; i++) {
        if (!g_samplers[i]) continue;
        [g_curr_encoder setFragmentTexture:(g_samp_srgb && g_samplers_srgb[i]) ? g_samplers_srgb[i] : g_samplers[i] atIndex:i];
        [g_curr_encoder setFragmentSamplerState:g_sampler_a[i] atIndex:i];
    }
}

/* Snapshots are immutable copies held by the command buffer until commit. A
 * 2007 D3D9 game can issue tens of thousands of draws between Presents; the
 * driver keeps every copy alive, which used to grow to tens of GB. Commit and
 * wait once the bound is reached so the copies can be released. */
#define MAX_OUTSTANDING_SNAPS 256
static void bound_snapshots(void) {
    if (g_snap_outstanding > MAX_OUTSTANDING_SNAPS) {
        flush_gpu();
        g_snap_outstanding = 0;
    }
}

/* A draw without an open render encoder or without a pipeline is dropped:
 * messaging nil does nothing in Objective-C, so without this report the
 * draw vanished silently. */
static int draw_dropped(const char *who, id<MTLRenderPipelineState> mtl_pipe) {
    if (g_curr_encoder && mtl_pipe) { g_stat_draws++; return 0; }
    g_stat_dropped++;
    static unsigned n_enc, n_pipe;
    unsigned *n = g_curr_encoder ? &n_pipe : &n_enc;
    (*n)++;
    if (*n <= 8 || (*n & (*n - 1)) == 0)
        fprintf(stderr, "[d3d9_metal] %s dropped: %s (%u so far)\n", who,
                g_curr_encoder ? "no pipeline for this state" : "no open render encoder", *n);
    return 1;
}

int hle_d3d9_metal_draw(int prim_type, uint32_t start_vert, uint32_t vert_count, void *pipe, void *vb, uint32_t stride) {
    (void)stride;
    bound_snapshots();
    @autoreleasepool {
        pipe_bundle_t *b = (pipe_bundle_t *)pipe;
        id<MTLRenderPipelineState> mtl_pipe = select_pipeline(pipe);
        if (draw_dropped("draw", mtl_pipe)) return 0;
        prepare_encoder(mtl_pipe, vb, b);
        [g_curr_encoder drawPrimitives:primitive_type(prim_type)
                          vertexStart:start_vert vertexCount:vert_count];
    }
    return 0;
}

int hle_d3d9_metal_draw_indexed(int prim_type, uint32_t base_vertex, uint32_t start_index,
                                uint32_t index_count, void *pipe, void *vb, void *ib,
                                uint32_t stride) {
    (void)stride;
    bound_snapshots();
    @autoreleasepool {
        pipe_bundle_t *b = (pipe_bundle_t *)pipe;
        id<MTLRenderPipelineState> mtl_pipe = select_pipeline(pipe);
        if (draw_dropped("draw_indexed", mtl_pipe)) return 0;
        prepare_encoder(mtl_pipe, vb, b);
        [g_curr_encoder drawIndexedPrimitives:primitive_type(prim_type)
                                   indexCount:index_count
                                    indexType:MTLIndexTypeUInt16
                                  indexBuffer:snap_buffer(ib)
                            indexBufferOffset:(NSUInteger)start_index * 2u
                                instanceCount:1
                                   baseVertex:(NSInteger)base_vertex
                                  baseInstance:0];
    }
    return 0;
}

int hle_d3d9_metal_draw_indexed32(int prim_type, uint32_t base_vertex, uint32_t start_index,
                                  uint32_t index_count, void *pipe, void *vb, void *ib,
                                  uint32_t stride) {
    (void)stride;
    if (!g_metal_active || !ib) { fprintf(stderr, "[d3d9_metal] draw_indexed32 dropped: %s\n", ib ? "Metal inactive" : "no index buffer"); return 0; }
    @autoreleasepool {
        pipe_bundle_t *b = (pipe_bundle_t *)pipe;
        id<MTLRenderPipelineState> mtl_pipe = select_pipeline(pipe);
        if (draw_dropped("draw_indexed32", mtl_pipe)) return 0;
        prepare_encoder(mtl_pipe, vb, b);
        [g_curr_encoder drawIndexedPrimitives:primitive_type(prim_type)
                                   indexCount:index_count
                                    indexType:MTLIndexTypeUInt32
                                  indexBuffer:snap_buffer(ib)
                            indexBufferOffset:(NSUInteger)start_index * 4u
                                instanceCount:1
                                   baseVertex:(NSInteger)base_vertex
                                  baseInstance:0];
    }
    return 0;
}

void hle_d3d9_metal_set_stream_divisor(uint32_t stream, uint32_t divisor) {
    if (stream >= 16) return;
    g_streams[stream].divisor = divisor;
    if (divisor) g_instanced_stream = stream;
    else if (g_instanced_stream == stream) g_instanced_stream = 0xFFFFFFFFu;
}

int hle_d3d9_metal_draw_instanced(int prim_type, uint32_t start_vert, uint32_t vert_count,
                                  uint32_t instance_count, void *pipe, void *vb, uint32_t stride) {
    (void)stride;
    if (!g_metal_active || !instance_count) return -1;
    @autoreleasepool {
        pipe_bundle_t *b = (pipe_bundle_t *)pipe;
        id<MTLRenderPipelineState> mtl_pipe = select_pipeline(pipe);
        if (draw_dropped("draw_instanced", mtl_pipe)) return -1;
        prepare_encoder(mtl_pipe, vb, b);
        [g_curr_encoder drawPrimitives:primitive_type(prim_type)
                          vertexStart:start_vert vertexCount:vert_count
                        instanceCount:instance_count baseInstance:0];
    }
    return 0;
}

int hle_d3d9_metal_draw_indexed_instanced(int prim_type, uint32_t base_vertex, uint32_t start_index,
                                          uint32_t index_count, uint32_t instance_count,
                                          void *pipe, void *vb, void *ib, uint32_t stride, int index32,
                                          uint32_t inst_stream, void *inst_vb, uint32_t inst_stride) {
    (void)stride;
    if (!g_metal_active || !ib || !instance_count) return -1;
    if (inst_stream > 0 && inst_stream < VS_STREAMS && inst_vb) {
        g_vstream_buf[inst_stream] = inst_vb;
        g_vstream_off[inst_stream] = 0;
        g_vstream_stride[inst_stream] = inst_stride;
        g_inst_mask = 1u << inst_stream;
    }
    @autoreleasepool {
        pipe_bundle_t *b = (pipe_bundle_t *)pipe;
        id<MTLRenderPipelineState> mtl_pipe = select_pipeline(pipe);
        if (draw_dropped("draw_instanced", mtl_pipe)) { g_inst_mask = 0; return -1; }
        prepare_encoder(mtl_pipe, vb, b);
        [g_curr_encoder drawIndexedPrimitives:primitive_type(prim_type)
                                   indexCount:index_count
                                    indexType:index32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                                  indexBuffer:snap_buffer(ib)
                            indexBufferOffset:(NSUInteger)start_index * (index32 ? 4u : 2u)
                                instanceCount:instance_count
                                   baseVertex:(NSInteger)base_vertex
                                  baseInstance:0];
    }
    g_inst_mask = 0;
    return 0;
}

/* ---- Render target selection, texture binding, pixel readback ---- */

void *hle_d3d9_metal_create_msaa_render_target(uint32_t width, uint32_t height, uint32_t samples) {
    if (!g_metal_active && hle_d3d9_metal_enable() != 0) return NULL;
    if (samples != 2u && samples != 4u) return NULL;
    @autoreleasepool {
        MTLTextureDescriptor *d = [[MTLTextureDescriptor alloc] init];
        d.textureType = MTLTextureType2DMultisample;
        d.pixelFormat = MTLPixelFormatBGRA8Unorm;
        d.width = width ? width : 1;
        d.height = height ? height : 1;
        d.depth = 1;
        d.mipmapLevelCount = 1;
        d.arrayLength = 1;
        d.storageMode = MTLStorageModePrivate;
        d.sampleCount = samples;
        d.usage = MTLTextureUsageRenderTarget;   /* MSAA textures are render targets only */
        id<MTLTexture> c = [g_dev newTextureWithDescriptor:d];
        d.textureType = MTLTextureType2D;       /* the resolve target is single-sample */
        d.sampleCount = 1;
        d.storageMode = MTLStorageModeShared;   /* CPU readback via getBytes */
        d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        id<MTLTexture> r = [g_dev newTextureWithDescriptor:d];
        if (!c || !r) { fprintf(stderr, "[d3d9_metal] MSAA RT allocation failed\n"); [c release]; [r release]; return NULL; }
        msaa_rt_t *rt = (msaa_rt_t *)calloc(1, sizeof *rt);
        rt->colour = [c retain]; rt->resolved = [r retain];
        rt->w = width; rt->h = height; rt->samples = samples;
        [c release]; [r release];
        return rt;
    }
}

void hle_d3d9_metal_destroy_msaa_render_target(void *rt) {
    if (!rt) return;
    msaa_rt_t *m = (msaa_rt_t *)rt;
    if (g_msaa_ds_tex && (m->w != g_rt_width || m->h != g_rt_height)) { /* leave depth alone */ }
    [m->colour release]; [m->resolved release];
    free(m);
}

void hle_d3d9_metal_resolve_msaa_render_target(void *rt) {
    /* The render pass resolves into the single-sample texture via
     * MTLStoreActionMultisampleResolve; just make sure pending work is done. */
    (void)rt;
    /* flush_gpu() ends the scene encoder and reopens it when a scene is
     * active; a manual end here would leave later draws of that scene
     * dropped. */
    flush_gpu();
    g_msaa_needs_resolve = 0;
}

void *hle_d3d9_metal_create_render_target(uint32_t width, uint32_t height) {
    if (!g_metal_active && hle_d3d9_metal_enable() != 0) return NULL;
    if (!width) width = 1;
    if (!height) height = 1;
    @autoreleasepool {
        MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                       width:width
                                                                                      height:height
                                                                                   mipmapped:NO];
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> rt = [g_dev newTextureWithDescriptor:desc];  /* +1: owned by the surface ctx */
        return (void *)rt;
    }
}

void hle_d3d9_metal_destroy_render_target(void *rt) {
    if (rt) [(id<MTLTexture>)rt release];
}

static void bind_rt_texture(id<MTLTexture> next) {
    /* Borrowed pointer: the surface context owns the texture. NULL restores
     * the backbuffer texture created by init_device. */
    if (next == g_rt_tex) return;
    @autoreleasepool {
        /* An encoder opened by BeginScene still targets the old texture: a
         * Metal render pass cannot change its colour attachment in place.
         * End it, bind the new target, and reopen so draws in the same scene
         * go to the new target instead of silently using the old one. */
        BOOL was_in_scene = (g_curr_encoder != nil);
        if (g_curr_encoder) {
            [g_curr_encoder endEncoding];
            [g_curr_encoder release];
            g_curr_encoder = nil;
        }
        g_rt_tex = next;
        rebuild_rt_srgb_view();
        if (was_in_scene && g_curr_cmd_buf) {
            MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
            apply_visibility(rpd);
            rpd.colorAttachments[0].texture = current_rt_view();
            rpd.colorAttachments[0].loadAction = MTLLoadActionLoad;
            rpd.colorAttachments[0].storeAction = MTLStoreActionStore; apply_msaa_resolve(rpd);
            if (g_ds_tex) {
                apply_depth_attachment(rpd, MTLLoadActionLoad);
            }
            g_curr_encoder = [[g_curr_cmd_buf renderCommandEncoderWithDescriptor:rpd] retain];
        }
    }
}

void hle_d3d9_metal_set_render_target(void *rt) {
    if (g_msaa_rt) { hle_d3d9_metal_resolve_msaa_render_target(g_msaa_rt); g_msaa_rt = NULL; }
    g_rt_samples = 1;
    bind_rt_texture(rt ? (id<MTLTexture>)rt : g_owned_rt);
}

void hle_d3d9_metal_set_msaa_render_target(void *rt) {
    msaa_rt_t *m = (msaa_rt_t *)rt;
    if (g_msaa_rt && g_msaa_rt != m) hle_d3d9_metal_resolve_msaa_render_target(g_msaa_rt);
    g_msaa_rt = m;
    if (g_msaa_ds_tex) { [g_msaa_ds_tex release]; g_msaa_ds_tex = nil; }
    if (m) {
        @autoreleasepool {
            MTLTextureDescriptor *dd = [[MTLTextureDescriptor alloc] init];
            dd.textureType = MTLTextureType2DMultisample;
            dd.pixelFormat = g_mtl_depth_format;
            dd.width = m->w; dd.height = m->h; dd.depth = 1;
            dd.mipmapLevelCount = 1; dd.arrayLength = 1;
            dd.usage = MTLTextureUsageRenderTarget;
            dd.storageMode = MTLStorageModePrivate;
            dd.sampleCount = m->samples;
            g_msaa_ds_tex = [[g_dev newTextureWithDescriptor:dd] retain];
        }
    }
    uint32_t samples = m ? m->samples : 1u;
    if (samples != g_rt_samples) {
        /* Pipelines encode sampleCount; attachment_key() keeps one
         * variant per count, so nothing has to be rebuilt here. */
        g_rt_samples = samples;
    }
    bind_rt_texture(m ? m->colour : g_owned_rt);
}

static id<MTLTexture> msaa_resolved_texture(void) {
    if (g_msaa_rt) {
        hle_d3d9_metal_resolve_msaa_render_target(g_msaa_rt);
        return g_msaa_rt->resolved;
    }
    return g_rt_tex;
}

void hle_d3d9_metal_set_texture(void *tex) {
    if (g_bound_texture == (id<MTLTexture>)tex) return;
    if (g_bound_texture) [g_bound_texture release];
    g_bound_texture = (id<MTLTexture>)tex;
    if (g_bound_texture) [g_bound_texture retain];
    hle_d3d9_metal_set_sampler(0, tex);
}

static MTLSamplerMinMagFilter d3d9_mtl_filter(uint32_t f) {
    /* D3DTEXF_NONE=0, POINT=1, LINEAR=2, ANISOTROPIC=3 */
    return (f == 2 || f == 3) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
}
static MTLSamplerMipFilter d3d9_mtl_mip(uint32_t f) {
    if (f == 1) return MTLSamplerMipFilterNearest;
    if (f == 2 || f == 3) return MTLSamplerMipFilterLinear;
    return MTLSamplerMipFilterNotMipmapped;
}
static MTLSamplerAddressMode d3d9_mtl_address(uint32_t mode) {
    /* D3DTADDRESS: WRAP=1, MIRROR=2, CLAMP=3, BORDER=4, MIRRORONCE=5 */
    switch (mode) {
        case 1: return MTLSamplerAddressModeRepeat;
        case 2: return MTLSamplerAddressModeMirrorRepeat;
        case 3: return MTLSamplerAddressModeClampToEdge;
        case 4: return MTLSamplerAddressModeClampToZero; /* border color set via sd.borderColor below */
        case 5: return MTLSamplerAddressModeMirrorClampToEdge;
        default: return MTLSamplerAddressModeClampToEdge;
    }
}

/* D3DCOLOR = 0xAARRGGBB -> MTLSamplerBorderColor. Metal only knows the
  * standard colours TransparentBlack/OpaqueBlack/OpaqueWhite; arbitrary
  * custom colours are not supported and fall back to TransparentBlack
  * (which is logged). Source: Apple MTLSamplerBorderColor documentation. */
static MTLSamplerBorderColor d3d9_mtl_border_color(uint32_t d3dcolor) {
    uint8_t a = (uint8_t)(d3dcolor >> 24);
    uint8_t r = (uint8_t)(d3dcolor >> 16);
    uint8_t g = (uint8_t)(d3dcolor >> 8);
    uint8_t b = (uint8_t)d3dcolor;
    if (a == 0) return MTLSamplerBorderColorTransparentBlack;
    if (r == 0 && g == 0 && b == 0 && a == 255) return MTLSamplerBorderColorOpaqueBlack;
    if (r == 255 && g == 255 && b == 255 && a == 255) return MTLSamplerBorderColorOpaqueWhite;
    fprintf(stderr, "[d3d9_metal] Border color 0x%08X: Metal has no arbitrary border colour, using TransparentBlack\n", d3dcolor);
    return MTLSamplerBorderColorTransparentBlack;
}

static void d3d9_metal_rebuild_sampler(uint32_t st) {
    if (!g_dev) return;
    uint64_t key = sampler_state_key(st);
    for (int i = 0; i < g_sampler_n; i++) {
        if (g_sampler_keys[i] == key && g_sampler_cache[i]) {
            id<MTLSamplerState> cached = g_sampler_cache[i];
            sampler_cache_touch(i);
            if (g_sampler_a[st] != cached) {
                if (g_sampler_a[st]) [g_sampler_a[st] release];
                g_sampler_a[st] = [cached retain];
            }
            return; /* redundant SetSamplerState: no Metal allocation */
        }
    }
    @autoreleasepool {
        MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
        sd.minFilter = d3d9_mtl_filter(g_samp_min_a[st]);
        sd.magFilter = d3d9_mtl_filter(g_samp_mag_a[st]);
        sd.mipFilter = d3d9_mtl_mip(g_samp_mip_a[st]);
        sd.lodMinClamp = (float)g_samp_max_mip_a[st];
        sd.sAddressMode = d3d9_mtl_address(g_samp_addr_u_a[st]);
        sd.tAddressMode = d3d9_mtl_address(g_samp_addr_v_a[st]);
        sd.rAddressMode = d3d9_mtl_address(g_samp_addr_w_a[st]);
        /* D3DTADDRESS_BORDER: Metal has no "clamp to border with custom
          * color" mode. sd.borderColor is set as soon as U, V or W is BORDER;
          * whether Metal really applies the colour depends on the device. */
        if (g_samp_addr_u_a[st] == 4 || g_samp_addr_v_a[st] == 4 || g_samp_addr_w_a[st] == 4) {
            sd.borderColor = d3d9_mtl_border_color(g_samp_border_a[st]);
            fprintf(stderr, "[d3d9_metal] BORDER address mode, border color 0x%08X -> %s\n",
                g_samp_border_a[st],
                sd.borderColor == MTLSamplerBorderColorTransparentBlack ? "TransparentBlack" :
                sd.borderColor == MTLSamplerBorderColorOpaqueBlack ? "OpaqueBlack" :
                sd.borderColor == MTLSamplerBorderColorOpaqueWhite ? "OpaqueWhite" : "Custom");
        }
        /* D3DTEXF_ANISOTROPIC on either filter selects anisotropic sampling;
         * Metal caps it at the device's maxAnisotropy. */
        if (g_samp_min_a[st] == 3 || g_samp_mag_a[st] == 3)
            sd.maxAnisotropy = g_samp_aniso_a[st] > 16u ? 16u : g_samp_aniso_a[st];
        id<MTLSamplerState> ns = [g_dev newSamplerStateWithDescriptor:sd];
        [sd release];
        if (ns) {
            if (g_sampler_a[st]) [g_sampler_a[st] release];
            g_sampler_a[st] = ns; /* transfers the +1 from newSamplerStateWithDescriptor */
            if (g_sampler_n >= MAX_SAMPLER_CACHE) {
                /* Evict the least recently used entry before adding a new one. */
                if (g_sampler_cache[0]) [g_sampler_cache[0] release];
                for (int i = 1; i < g_sampler_n; i++) {
                    g_sampler_cache[i - 1] = g_sampler_cache[i];
                    g_sampler_keys[i - 1] = g_sampler_keys[i];
                }
                g_sampler_n--;
            }
            g_sampler_cache[g_sampler_n] = [ns retain];
            g_sampler_keys[g_sampler_n] = key;
            g_sampler_n++;
        }
    }
}

static void rebuild_srgb_views(void) {
    for (unsigned i = 0; i < 16; i++) {
        if (g_samplers_srgb[i]) { [g_samplers_srgb[i] release]; g_samplers_srgb[i] = nil; }
        if (g_samp_srgb && g_samplers[i]) {
            id<MTLTexture> view = [g_samplers[i] newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB];
            if (view) g_samplers_srgb[i] = view;
            else fprintf(stderr, "[d3d9_metal] sRGB view failed for stage %u\n", i);
        }
    }
}

void hle_d3d9_metal_set_sampler_state(uint32_t stage, uint32_t type, uint32_t value) {
    if (stage >= 16) return;   /* vertex-texture samplers are not mapped */
    /* D3DSAMP: ADDRESSU=1, ADDRESSV=2, ADDRESSW=3, BORDERCOLOR=4,
     * MAGFILTER=5, MINFILTER=6, MIPFILTER=7, MAXANISOTROPY=8,
     * MIPMAPLODBIAS=9, MAXMIPLEVEL=10, SRGBTEXTURE=11 */
    if (type == 1) { g_samp_addr_u_a[stage] = value ? value : 1; }
    else if (type == 2) { g_samp_addr_v_a[stage] = value ? value : 1; }
    else if (type == 3) { g_samp_addr_w_a[stage] = value ? value : 1; }
    else if (type == 4) { g_samp_border_a[stage] = value; }
    else if (type == 5) g_samp_mag_a[stage] = value;
    else if (type == 6) g_samp_min_a[stage] = value;
    else if (type == 7) g_samp_mip_a[stage] = value;
    else if (type == 10) {
        if (g_samp_max_mip_a[stage] == value) return;
        g_samp_max_mip_a[stage] = value;
        d3d9_metal_rebuild_sampler(stage);
        return;
    }
    else if (type == 8) {
        uint32_t a = value ? value : 1u;
        if (g_samp_aniso_a[stage] == a) return; /* idempotent: no Metal allocation */
        g_samp_aniso_a[stage] = a;
        d3d9_metal_rebuild_sampler(stage);
        return;
    } else if (type == 11) {
        uint32_t srgb = value ? 1u : 0u;
        /* dev9_SetSamplerState forwards unchanged values as well (the global
         * sampler must be restored). Rebuilding 16 texture views on every
         * such call allocates tens of thousands of short-lived GPU objects;
         * only a real state change needs new views. */
        if (g_samp_srgb == srgb) return;
        g_samp_srgb = srgb;
        rebuild_srgb_views();
        return;
    } else return;
    d3d9_metal_rebuild_sampler(stage);
}

void hle_d3d9_metal_set_sampler(uint32_t stage, void *tex) {
    if (stage >= 16) return;
    id<MTLTexture> t = (id<MTLTexture>)tex;
    if (g_samplers[stage] == t) return;
    if (g_samplers[stage]) [g_samplers[stage] release];
    g_samplers[stage] = t;
    if (t) [t retain];
    if (g_samplers_srgb[stage]) { [g_samplers_srgb[stage] release]; g_samplers_srgb[stage] = nil; }
    if (t && g_samp_srgb) {
        /* A sRGB view decodes the same texels on read (public D3DSAMP_SRGBTEXTURE). */
        id<MTLTexture> view = [t newTextureViewWithPixelFormat:MTLPixelFormatBGRA8Unorm_sRGB];
        if (view) g_samplers_srgb[stage] = view;
        else fprintf(stderr, "[d3d9_metal] sRGB texture view failed for stage %u\n", stage);
    }
}

void hle_d3d9_metal_set_clip_planes(const float planes[6][4], uint32_t mask) {
    if (planes) memcpy(g_clip_planes, planes, sizeof(g_clip_planes));
    else memset(g_clip_planes, 0, sizeof(g_clip_planes));
    g_clip_mask = mask;
    memset(g_clip_uniforms, 0, sizeof(g_clip_uniforms));
    memcpy(g_clip_uniforms, &mask, sizeof(mask));
    memcpy(g_clip_uniforms + 16, g_clip_planes, sizeof(g_clip_planes));
}

void hle_d3d9_metal_set_ffp_uniforms(const void *uniforms, uint32_t size) {
    if (!uniforms || size == 0) {
        g_ffp_uniforms_size = 0;
        return;
    }
    if (size > sizeof(g_ffp_uniforms)) {
        /* Never silently truncate: dropping the tail would lose the upper
         * lights while still reporting success. Refuse and log instead. */
        fprintf(stderr, "[d3d9_metal] FFP uniforms %u bytes exceed buffer %zu; not uploaded\n",
                size, sizeof(g_ffp_uniforms));
        g_ffp_uniforms_size = 0;
        return;
    }
    memcpy(g_ffp_uniforms, uniforms, size);
    g_ffp_uniforms_size = size;
}

static void copy_consts(uint32_t dst_b[16][4], const uint32_t *src_b) {
    for (uint32_t k = 0; k < 16; k++) dst_b[k][0] = src_b ? src_b[k] : 0;
}

void hle_d3d9_metal_set_shader_constants(const float *vsf, const int32_t *vsi, const uint32_t *vsb,
                                         const float *psf, const int32_t *psi, const uint32_t *psb) {
    if (vsf) memcpy(g_vs_const_f, vsf, sizeof(g_vs_const_f));
    if (vsi) memcpy(g_vs_const_i, vsi, sizeof(g_vs_const_i));
    copy_consts(g_vs_const_b, vsb);
    if (psf) memcpy(g_ps_const_f, psf, sizeof(g_ps_const_f));
    if (psi) memcpy(g_ps_const_i, psi, sizeof(g_ps_const_i));
    copy_consts(g_ps_const_b, psb);
}

void hle_d3d9_metal_set_vertex_decl(const D3DVERTEXELEMENT9 *elements, uint32_t count) {
    if (count > 64) count = 64;
    uint32_t hash = count;
    for (uint32_t k = 0; k < count; k++) {
        g_decl[k] = elements[k];
        hash = hash * 33u + elements[k].Stream * 101u + elements[k].Offset + elements[k].Type * 7u +
               elements[k].Usage * 11u + elements[k].UsageIndex * 13u;
    }
    g_decl_count = count;
    g_decl_hash = hash;
}

/* End the open encoder, submit and wait, so a following getBytes sees every
 * clear and draw that the D3D9 calls issued. D3D9 permits resource updates
 * between BeginScene and EndScene; closing the scene encoder here without
 * reopening it makes every later draw of that scene disappear silently. */
static void flush_gpu(void) {
    BOOL in_scene = (g_curr_encoder != nil);
    if (g_curr_encoder) {
        [g_curr_encoder endEncoding];
        [g_curr_encoder release];
        g_curr_encoder = nil;
    }
    if (g_curr_cmd_buf) {
        [g_curr_cmd_buf commit];
        [g_curr_cmd_buf waitUntilCompleted];
        [g_curr_cmd_buf release];
        g_curr_cmd_buf = nil;
    }
    /* The buffer committed by Present is no longer in g_curr_cmd_buf. Wait on
     * it explicitly: getBytes must not race the clear/draw it contains. */
    if (g_pending_draw_cb) {
        [g_pending_draw_cb waitUntilCompleted];
        [g_pending_draw_cb release];
        g_pending_draw_cb = nil;
    }
    if (in_scene) hle_d3d9_metal_begin_scene();
}

/* ---- IDirect3DQuery9 backend ------------------------------------------- */

typedef struct {
    uint32_t type;                       /* D3DQUERYTYPE_EVENT / _OCCLUSION */
    uint32_t offset;                     /* visibility result buffer slot */
    uint32_t counting;                   /* 1 between BEGIN and END */
    id<MTLCommandBuffer> cb;             /* retained; EVENT only */
} metal_query_t;

void *hle_d3d9_metal_query_create(uint32_t type) {
    if (!g_metal_active) return NULL;
    if (type != D3DQUERYTYPE_OCCLUSION && type != D3DQUERYTYPE_EVENT) return NULL;
    if (type == D3DQUERYTYPE_OCCLUSION && !g_vis_buf) return NULL;

    metal_query_t *q = (metal_query_t *)calloc(1, sizeof(*q));
    if (!q) return NULL;
    q->type = type;
    if (type == D3DQUERYTYPE_OCCLUSION) {
        if (g_vis_free_n) {
            q->offset = g_vis_free[--g_vis_free_n];
        } else {
            if (g_vis_next_offset + VIS_SLOT_SIZE > VIS_BUF_SIZE) { free(q); return NULL; }
            q->offset = g_vis_next_offset;
            g_vis_next_offset += VIS_SLOT_SIZE;
        }
        memset((uint8_t *)[g_vis_buf contents] + q->offset, 0, VIS_SLOT_SIZE);
    }
    return q;
}

int hle_d3d9_metal_query_issue(void *handle, uint32_t flags) {
    metal_query_t *q = (metal_query_t *)handle;
    if (!q || !g_metal_active) return -1;
    if (!(flags & (D3DISSUE_BEGIN | D3DISSUE_END))) return -1;

    @autoreleasepool {
        if (q->type == D3DQUERYTYPE_OCCLUSION) {
            if (!g_vis_buf) return -1;
            if (flags & D3DISSUE_BEGIN) {
                memset((uint8_t *)[g_vis_buf contents] + q->offset, 0, VIS_SLOT_SIZE);
                if (g_curr_encoder) {
                    [g_curr_encoder setVisibilityResultMode:MTLVisibilityResultModeCounting
                                                    offset:(NSUInteger)q->offset];
                }
                q->counting = 1;
            }
            if (flags & D3DISSUE_END) {
                if (g_curr_encoder) {
                    [g_curr_encoder setVisibilityResultMode:MTLVisibilityResultModeDisabled
                                                    offset:(NSUInteger)0];
                }
                q->counting = 0;
            }
        } else if (q->type == D3DQUERYTYPE_EVENT) {
            if (flags & D3DISSUE_END) {
                /* An event is a fence: everything encoded so far belongs to
                 * the command buffer we commit here. Its completion status is
                 * what GetData reports -- no fabricated "done" value. */
                if (g_curr_encoder) {
                    [g_curr_encoder endEncoding];
                    [g_curr_encoder release];
                    g_curr_encoder = nil;
                }
                if (!g_curr_cmd_buf)
                    g_curr_cmd_buf = [[g_cmd_queue commandBuffer] retain];
                if (q->cb) [q->cb release];
                q->cb = [g_curr_cmd_buf retain];        /* keep the fenced buffer alive */
                [g_curr_cmd_buf commit];
                [g_curr_cmd_buf release];
                g_curr_cmd_buf = nil;
                /* Draws after Issue(END) go to a fresh render pass. */
                hle_d3d9_metal_begin_scene();
            }
        } else {
            return -1;
        }
    }
    return 0;
}

int hle_d3d9_metal_query_get_data(void *handle, void *out, uint32_t size, uint32_t flags) {
    metal_query_t *q = (metal_query_t *)handle;
    if (!q || !out || size < 4 || !g_metal_active) return -1;

    @autoreleasepool {
        if (q->type == D3DQUERYTYPE_OCCLUSION) {
            if (!g_vis_buf || q->counting) return -1;   /* Issue(END) missing */
            if (flags & D3DGETDATA_FLUSH) {
                flush_gpu();                            /* commit + wait, read real counter */
                hle_d3d9_metal_begin_scene();           /* keep drawing after GetData */
            }
            uint64_t count = 0;
            memcpy(&count, (const uint8_t *)[g_vis_buf contents] + q->offset, sizeof(count));
            *(uint32_t *)out = (uint32_t)count;
        } else if (q->type == D3DQUERYTYPE_EVENT) {
            if (!q->cb) { *(uint32_t *)out = 0; return 1; }  /* Issue(END) missing: S_FALSE */
            if (flags & D3DGETDATA_FLUSH) [q->cb waitUntilCompleted];
            MTLCommandBufferStatus st = [q->cb status];
            int done = (st == MTLCommandBufferStatusCompleted);
            *(uint32_t *)out = done ? 1 : 0;
            if (!done) return 1;                        /* S_FALSE, not an error */
        } else {
            return -1;
        }
    }
    return 0;
}

void hle_d3d9_metal_query_destroy(void *handle) {
    metal_query_t *q = (metal_query_t *)handle;
    if (!q) return;
    @autoreleasepool {
        if (q->cb) { [q->cb release]; q->cb = nil; }
        if (q->type == D3DQUERYTYPE_OCCLUSION && g_vis_buf &&
            g_vis_free_n < VIS_BUF_SIZE / VIS_SLOT_SIZE) {
            g_vis_free[g_vis_free_n++] = q->offset;   /* recycle the 8-byte slot */
        }
    }
    free(q);
}

int hle_d3d9_metal_read_pixels(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                               void *out, uint32_t out_bytes_per_row) {
    if (!g_metal_active || !g_rt_tex || !out || !w || !h) return -1;
    @autoreleasepool {
        flush_gpu();
        /* Present commits the draw buffer without waiting, then commits the
         * gamma pass on the same queue. Waiting on that last buffer (if any)
         * guarantees the draw that produced this render target has finished;
         * otherwise getBytes can read a stale target while the GPU still
         * works (the gamma_ramp pixel test saw 0 instead of the drawn gray). */
        if (g_present_cb) {
            [g_present_cb waitUntilCompleted];
            [g_present_cb release];
            g_present_cb = nil;
        }
        MTLRegion region = MTLRegionMake2D(x, y, w, h);
        [msaa_resolved_texture() getBytes:out bytesPerRow:out_bytes_per_row fromRegion:region mipmapLevel:0];
    }
    return 0;
}

int hle_d3d9_metal_read_render_target(void *rt, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                      void *out, uint32_t out_bytes_per_row) {
    id<MTLTexture> target_tex = rt ? (id<MTLTexture>)rt : g_rt_tex;
    if (g_msaa_rt && rt == (void *)g_msaa_rt) {
        hle_d3d9_metal_resolve_msaa_render_target(g_msaa_rt);
        target_tex = g_msaa_rt->resolved;
    }
    if (!g_metal_active || !target_tex || !out || !w || !h) return -1;
    @autoreleasepool {
        flush_gpu();
        MTLRegion region = MTLRegionMake2D(x, y, w, h);
        [target_tex getBytes:out bytesPerRow:out_bytes_per_row fromRegion:region mipmapLevel:0];
    }
    return 0;
}

int hle_d3d9_metal_copy_texture_rect(void *src_tex, uint32_t sx, uint32_t sy,
                                     void *dst_tex, uint32_t dx, uint32_t dy,
                                     uint32_t w, uint32_t h) {
    if (!g_metal_active || !src_tex || !dst_tex || !w || !h) return -1;
    @autoreleasepool {
        flush_gpu();
        id<MTLCommandBuffer> cmd_buf = [g_cmd_queue commandBuffer];
        if (!cmd_buf) return -1;
        id<MTLBlitCommandEncoder> blit = [cmd_buf blitCommandEncoder];
        if (!blit) return -1;
        [blit copyFromTexture:(id<MTLTexture>)src_tex
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(sx, sy, 0)
                   sourceSize:MTLSizeMake(w, h, 1)
                    toTexture:(id<MTLTexture>)dst_tex
             destinationSlice:0
             destinationLevel:0
            destinationOrigin:MTLOriginMake(dx, dy, 0)];
        [blit endEncoding];
        [cmd_buf commit];
        [cmd_buf waitUntilCompleted];
    }
    return 0;
}
