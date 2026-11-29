/* SkyRoads-like shader test: one track row per shader instruction/effect the
 * D3D9 HLE exposes. Every tile has a colour computed independently from the
 * public D3D9 semantics; a wrong row names the broken path.
 *
 * Sollwerte come from the shader source, the texture we write and public
 * D3D9 documentation only -- never from the rendered image.
 * SKYROADS_PPM=<file> saves the frame for visual inspection. */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3dx9_asm.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static uint32_t dev;
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)
#define W 192
#define NCOL 8

/* Channels stay <= 0.5 so that shift/_bx2 results remain in [0,1]. */
static const float kBase[NCOL][3] = {
    { 0.25f, 0.125f, 0.0625f }, { 0.0625f, 0.25f, 0.125f },
    { 0.125f, 0.0625f, 0.25f }, { 0.375f, 0.0625f, 0.0625f },
    { 0.0625f, 0.375f, 0.0625f }, { 0.0625f, 0.0625f, 0.375f },
    { 0.25f, 0.25f, 0.25f },    { 0.5f, 0.125f, 0.25f }
};
/* texel(x,y) = colour * kScale[(x + 4*y) % 8], point sampled, clamp. */
static const float kScale[8] = { 1.0f, 0.5f, 0.25f, 0.125f, 0.75f, 0.375f, 0.625f, 0.875f };

enum {
    CM_COLOR, CM_QUARTER, CM_BIAS, CM_BX2, CM_CMP, CM_NORMAL, CM_DSX, CM_DEF
};
enum {
    E_COLOR, E_2COLOR, E_HALF, E_QUARTER, E_THREEQ, E_INV, E_BIAS, E_BX2,
    E_CND, E_TEX_UNIFORM, E_TEX_HALF, E_GRID02, E_GRID20, E_GRID21,
    E_DEF, E_RED, E_LIGHT, E_DSX, E_DSY, E_LRP, E_DP2ADD, E_FOURTH, E_TEXLDP, E_COUNT
};
enum { TEX_NONE, TEX_UNIFORM, TEX_GRID, TEX_HALF, TEX_NORMAL };

typedef struct {
    const char *name;
    const char *ps;
    int cmode, tex, expect, tol;
    float u, v, w;              /* vertex TEXCOORD0, w also = projected q / bias */
} path_t;

#define DCL_PS2 "dcl_2d s0\ndcl t0\n"
#define DCL_PS3 "dcl_2d s0\ndcl_texcoord v0\n"
#define OUT_PS  "mov oC0, r0\n"

static const path_t kPath[] = {
    /* ps_1_1 .. ps_1_4: colour, result shifts, source modifiers, cnd/cmp. */
    { "ps_1_1 mov v0", "ps_1_1\nmov r0, v0\n", CM_COLOR, TEX_NONE, E_COLOR, 4, 0,0,1 },
    { "ps_1_2 mov_x2", "ps_1_2\nmov_x2 r0, v0\n", CM_COLOR, TEX_NONE, E_2COLOR, 6, 0,0,1 },
    { "ps_1_3 mov_d2", "ps_1_3\nmov_d2 r0, v0\n", CM_COLOR, TEX_NONE, E_HALF, 4, 0,0,1 },
    { "ps_1_4 mov_x4 c0/4", "ps_1_4\nmov_x4 r0, c0\n", CM_QUARTER, TEX_NONE, E_COLOR, 6, 0,0,1 },
    { "ps_1_1 1- complement", "ps_1_1\nmov r0, 1-v0\n", CM_COLOR, TEX_NONE, E_INV, 4, 0,0,1 },
    { "ps_1_1 _abs", "ps_1_1\nmov r0, c2_abs\n", CM_COLOR, TEX_NONE, E_COLOR, 4, 0,0,1 },
    { "ps_1_1 _bias", "ps_1_1\nmov r0, c0_bias\n", CM_BIAS, TEX_NONE, E_COLOR, 5, 0,0,1 },
    { "ps_1_1 _bx2", "ps_1_1\nmov r0, c0_bx2\n", CM_BX2, TEX_NONE, E_COLOR, 5, 0,0,1 },
    { "ps_1_1 neg", "ps_1_1\nadd r0, c0, -c1\n", CM_COLOR, TEX_NONE, E_THREEQ, 5, 0,0,1 },
    { "ps_1_1 cnd", "ps_1_1\ncnd r0, c3, c0, c1\n", CM_COLOR, TEX_NONE, E_CND, 6, 0,0,1 },
    { "ps_1_1 _sat chained", "ps_1_1\nmov_sat r1, c2\nadd r0, r1, c0\n",
      CM_COLOR, TEX_NONE, E_COLOR, 6, 0,0,1 },
    { "ps_1_2 cmp", "ps_1_2\ncmp r0, c3, c0, c1\n", CM_CMP, TEX_NONE, E_CND, 6, 0,0,1 },
    /* ps_1_x texture effects; sampler comes from the destination t#. */
    { "ps_1_1 tex", "ps_1_1\ntex t0\nmov r0, t0\n", CM_COLOR, TEX_UNIFORM, E_TEX_UNIFORM, 5, 0.125f,0.625f,1 },
    { "ps_1_1 tex_bx2", "ps_1_1\ntex t0\nmov r0, t0_bx2\n", CM_COLOR, TEX_HALF, E_TEX_HALF, 6, 0.125f,0.625f,1 },
    { "ps_1_1 texbem", "ps_1_1\ntexbem t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_1 texbeml", "ps_1_1\ntexbeml t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_1 texreg2ar", "ps_1_1\ntexreg2ar t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID20, 8, 0.125f,0.625f,1 },
    { "ps_1_1 texreg2gb", "ps_1_1\ntexreg2gb t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID21, 8, 0.125f,0.625f,1 },
    { "ps_1_2 texreg2rgb", "ps_1_2\ntexreg2rgb t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texdp3", "ps_1_3\ntexdp3 t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texdp3tex", "ps_1_3\ntexdp3tex t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texm3x2pad/tex", "ps_1_3\ntexm3x2pad t0, c3\ntexm3x2tex t1, c3\nmov r0, t1\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texm3x3pad/tex", "ps_1_3\ntexm3x3pad t0, c3\ntexm3x3pad t1, c3\ntexm3x3tex t2, c3\nmov r0, t2\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texm3x3", "ps_1_3\ntexm3x3 t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texm3x3diff", "ps_1_3\ntexm3x3diff t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texm3x3spec", "ps_1_3\ntexm3x3spec t0, c3, c0\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_1_3 texm3x3vspec", "ps_1_3\ntexm3x3vspec t0, c3\nmov r0, t0\n", CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    /* ps_2_0/ps_3_0: texld (the original failure), projective/bias loads. */
    { "ps_2_0 texld", "ps_2_0\n" DCL_PS2 "texld r0, t0, s0\n" OUT_PS, CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,1 },
    { "ps_2_x if", "ps_2_x\nif c0.x\nmov r0, c1\nelse\nmov r0, c2\nendif\n" OUT_PS,
      CM_COLOR, TEX_NONE, E_FOURTH, 6, 0,0,1 },
    { "ps_3_0 texldp", "ps_3_0\n" DCL_PS3 "texldp r0, v0, s0\n" OUT_PS, CM_COLOR, TEX_GRID, E_TEXLDP, 8, 0.25f,1.25f,2 },
    { "ps_3_0 texldb", "ps_3_0\n" DCL_PS3 "texldb r0, v0, s0\n" OUT_PS, CM_COLOR, TEX_GRID, E_GRID02, 8, 0.125f,0.625f,-2 },
    /* Constants, loops, derivatives, semantic outputs and per-pixel light. */
    { "ps_3_0 def", "ps_3_0\ndef c0, 0.5, 0.25, 0.125, 1\nmov oC0, c0\n", CM_DEF, TEX_NONE, E_DEF, 5, 0,0,1 },
    { "ps_3_0 defi", "ps_3_0\ndefi i0, 255, 0, 0, 0\nmov r0, i0\nmov oC0, r0\n", CM_DEF, TEX_NONE, E_RED, 4, 0,0,1 },
    { "ps_3_0 defb/if", "ps_3_0\ndefb b0, 1\nif b0\nmov oC0, c0\nelse\nmov oC0, c6\nendif\n", CM_COLOR, TEX_NONE, E_COLOR, 4, 0,0,1 },
    { "ps_3_0 loop", "ps_3_0\ndefi i0, 3, 0, 0, 0\nmov r0, c6\nloop aL, i0\nadd r0.xyz, r0, c1\nendloop\nmov oC0, r0\n", CM_COLOR, TEX_NONE, E_THREEQ, 8, 0,0,1 },
    /* lrp: c4.x=0.25 interpolates c0=base with c1=base/4 -> 7/16*base.
     * dp2add: c6.x=0, so c0.xy dot c4.xy = 0.25*r + 0.5*g in every channel. */
    { "ps_3_0 lrp", "ps_3_0\nlrp r0, c4.x, c0, c1\n" OUT_PS,
      CM_COLOR, TEX_NONE, E_LRP, 5, 0,0,1 },
    { "ps_3_0 dp2add", "ps_3_0\ndp2add r0, c0, c4, c6\n" OUT_PS,
      CM_COLOR, TEX_NONE, E_DP2ADD, 8, 0,0,1 },
    { "ps_3_0 dsx", "ps_3_0\ndcl_texcoord v0\ndsx r0, v0\nmul r0, r0, c5\nabs r0, r0\nadd r0, r0, c6\nmov oC0, r0\n", CM_DSX, TEX_NONE, E_DSX, 24, 0,0,1 },
    { "ps_3_0 dsy", "ps_3_0\ndsy r0, vPos\nmul r0, r0, c5\nabs r0, r0\nadd r0, r0, c6\nmov oC0, r0\n", CM_DSX, TEX_NONE, E_DSY, 24, 0,0,1 },
    { "ps_3_0 semantic oD0", "ps_3_0\ndcl_color v0\nmov oC0, v0\n", CM_COLOR, TEX_NONE, E_COLOR, 4, 0,0,1 },
    { "ps_3_0 normal lighting", "ps_3_0\n" DCL_PS3
      "texld r1, v0, s0\nmov r2, r1_bx2\ndp3 r3.xyz, r2, c5\nmul r0, c0, r3.z\n" OUT_PS,
      CM_NORMAL, TEX_NORMAL, E_LIGHT, 8, 0.125f,0.625f,1 }
};
#define NPATH ((int)(sizeof kPath / sizeof kPath[0]))
#define H (NPATH * 6 + 8)

static const char *kVS1 = "vs_1_1\ndcl_position v0\ndcl_color v1\ndcl_texcoord v2\n"
                          "mov oPos, v0\nmov oD0, v1\nmov oT0, v2\n";
static const char *kVS2 = "vs_2_0\ndcl_position v0\ndcl_color v1\ndcl_texcoord v2\n"
                          "mov oPos, v0\nmov oD0, v1\nmov oT0, v2\n";
static const char *kVS3 = "vs_3_0\ndcl_position v0\ndcl_color v1\ndcl_texcoord v2\n"
                          "mov oPos, v0\nmov oD0, v1\nmov oT0, v2\n";

static uint32_t make_shader(const char *src, int pixel) {
    uint32_t *words = NULL, n = 0;
    char err[256];
    if (d3dx9_assemble(src, (uint32_t)strlen(src), &words, &n, err, sizeof err) != 0) {
        printf("  [FAIL] assemble %s: %s\n", pixel ? "ps" : "vs", err);
        fails++; return 0;
    }
    uint32_t *g = (uint32_t *)hle_alloc(n * 4); memcpy(g, words, n * 4); free(words);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    uint32_t hr = call(pixel ? "IDirect3DDevice9::CreatePixelShader"
                            : "IDirect3DDevice9::CreateVertexShader", 3,
                       (uint32_t[]){ dev, A(g), A(p) });
    if (hr || !*p) { printf("  [FAIL] create shader:\n%s\n", src); fails++; return 0; }
    return *p;
}

static uint32_t texel_value(int mode, uint32_t colour, uint32_t x, uint32_t y) {
    if (mode == TEX_UNIFORM) return colour;
    if (mode == TEX_HALF) {
        /* colour is 0xAARRGGBB: c/2 + 0.5, so _bx2 recovers c exactly. */
        uint32_t r = ((colour >> 16) & 255) / 2u + 128u;
        uint32_t g = ((colour >> 8) & 255) / 2u + 128u;
        uint32_t b = (colour & 255) / 2u + 128u;
        return 0xFF000000u | (r << 16) | (g << 8) | b;
    }
    if (mode == TEX_NORMAL) {
        /* N = (_bx2(r), _bx2(g), _bx2(1)) = (2r-1, 2g-1, 1); with
         * L = (0,0,1) the diffuse dot product is 1 for every tile. */
        uint32_t r = (colour >> 16) & 255, g = (colour >> 8) & 255;
        return 0xFF000000u | (r << 16) | (g << 8) | 0xFFu;
    }
    float s = kScale[(x + 4u * y) & 7u];
    uint32_t r = (uint32_t)(((colour >> 16) & 255) * s + 0.5f);
    uint32_t g = (uint32_t)(((colour >> 8) & 255) * s + 0.5f);
    uint32_t b = (uint32_t)((colour & 255) * s + 0.5f);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

/* Three levels: texldp must use q for projective division and keep the
 * automatic LOD (0). Treating its q as an explicit LOD samples level 2, which
 * is bright green here, so the wrong path is visible. */
static uint32_t make_tex(int mode, uint32_t colour) {
    uint32_t *pt = (uint32_t *)hle_alloc(4); *pt = 0;
    call("IDirect3DDevice9::CreateTexture", 9,
         (uint32_t[]){ dev, 4, 4, 3, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pt), 0 });
    if (!*pt) { printf("  [FAIL] CreateTexture\n"); fails++; return 0; }
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    for (uint32_t lv = 0; lv < 3; lv++) {
        uint32_t side = 4u >> lv;
        call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pt, lv, A(lr), 0, 0 });
        uint32_t pitch = lr[0], bits = lr[1];
        for (uint32_t y = 0; y < side; y++) for (uint32_t x = 0; x < side; x++) {
            uint32_t v = lv == 2 ? 0xFF00FF00u
                                 : texel_value(mode, colour, x, y);
            MEM32(bits + y * pitch + 4 * x) = v;
        }
        call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pt, lv });
    }
    return *pt;
}

static void tile_rect(int row, int col, float *x0, float *y0, float *x1, float *y1) {
    float t = (float)row / (float)(NPATH - 1);
    float width = W - 12.0f - 40.0f * t, left = (W - width) * 0.5f;
    float cw = width / NCOL;
    *x0 = left + col * cw + 0.5f; *x1 = left + (col + 1) * cw - 0.5f;
    float rh = 6.0f;
    *y1 = H - 4 - row * rh - 0.5f; *y0 = *y1 - rh + 1.0f;
}

/* 9 floats: clip xyzw, D3DCOLOR, texcoord float4 (stride 36). */
static void draw_tile(int p, int c, uint32_t colour) {
    float x0, y0, x1, y1;
    tile_rect(p, c, &x0, &y0, &x1, &y1);
    const float q[4][4] = { {x0,y0,0,0}, {x1,y0,1,0}, {x0,y1,0,1}, {x1,y1,1,1} };
    float v[4][9];
    for (int i = 0; i < 4; i++) {
        v[i][0] = q[i][0] / W * 2.0f - 1.0f;
        v[i][1] = 1.0f - q[i][1] / H * 2.0f;
        v[i][2] = 0.5f; v[i][3] = 1.0f;
        memcpy(&v[i][4], &colour, 4);
        if (kPath[p].expect == E_DSX || kPath[p].expect == E_DSY) {
            v[i][5] = q[i][2]; v[i][6] = q[i][3];
        } else {
            v[i][5] = kPath[p].u; v[i][6] = kPath[p].v;
        }
        /* TEXCOORD float4: x, y, z, w. Projective q / explicit LOD / LOD bias
         * all live in .w, not .z. */
        v[i][7] = 0.0f; v[i][8] = kPath[p].w;
    }
    void *g = hle_alloc(sizeof v); memcpy(g, v, sizeof v);
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(g), 36 });
}

static void set_constants(int p, int c) {
    float k[7][4];
    for (int i = 0; i < 7; i++) { k[i][0] = k[i][1] = k[i][2] = k[i][3] = 0.0f; }
    for (int ch = 0; ch < 3; ch++) {
        float v = kBase[c][ch];
        k[0][ch] = v; k[1][ch] = v * 0.25f; k[2][ch] = -v;
    }
    k[0][3] = k[1][3] = k[2][3] = 1.0f;
    k[3][0] = 0.125f; k[3][1] = 0.625f; k[3][2] = 0.25f; k[3][3] = 0.625f;
    k[4][0] = 0.25f; k[4][1] = 0.5f; k[4][2] = 1.0f; k[4][3] = 1.0f;
    k[5][0] = 0.0f; k[5][1] = 0.0f; k[5][2] = 1.0f; k[5][3] = 0.0f;
    k[6][3] = 1.0f;
    switch (kPath[p].cmode) {
    case CM_QUARTER: for (int ch = 0; ch < 3; ch++) k[0][ch] = kBase[c][ch] * 0.25f; break;
    case CM_BIAS:    for (int ch = 0; ch < 3; ch++) k[0][ch] = kBase[c][ch] + 0.5f; break;
    case CM_BX2:     for (int ch = 0; ch < 3; ch++) k[0][ch] = kBase[c][ch] * 0.5f + 0.5f; break;
    case CM_CMP:     k[3][0] = -0.125f; k[3][2] = -0.25f; break;
    case CM_NORMAL:  k[4][0] = 0.5f; k[4][1] = 0.5f; k[4][2] = 1.0f; break;
    case CM_DSX: {
        /* dFdx(u) = 1/tile_width for the interpolated tile, so scaling by the
         * width gives exactly 1 before abs() and the alpha add. */
        float x0, y0, x1, y1;
        tile_rect(p, c, &x0, &y0, &x1, &y1);
        if (kPath[p].expect == E_DSY) {
            /* vPos is the pixel coordinate: dfdy(vPos.y) = 1 per public
             * D3D9 semantics, dfdy(vPos.x) = 0. */
            k[5][0] = 0.0f; k[5][1] = 1.0f;
        } else {
            k[5][0] = x1 - x0; k[5][1] = y1 - y0;
        }
        break;
    }
    default: break;
    }
    void *g = hle_alloc(sizeof k); memcpy(g, k, sizeof k);
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(g), 7 });
}

static void want_colour(int p, int c, uint8_t out[3]) {
    float r = kBase[c][0], g = kBase[c][1], b = kBase[c][2], s;
    switch (kPath[p].expect) {
    case E_2COLOR: r *= 2; g *= 2; b *= 2; break;
    case E_HALF: case E_QUARTER: r *= 0.5f; g *= 0.5f; b *= 0.5f; break;
    case E_THREEQ: r *= 0.75f; g *= 0.75f; b *= 0.75f; break;
    case E_INV: r = 1-r; g = 1-g; b = 1-b; break;
    case E_BIAS: case E_BX2: case E_TEX_UNIFORM: case E_TEX_HALF: break; /* == C */
    case E_CND:
        /* c3 = (0.125, 0.625, 0.25, 0.625) -> select c1 for r/b, c0 for g */
        r *= 0.25f; b *= 0.25f; break;
    case E_GRID02: case E_TEXLDP: s = kScale[(0 + 4 * 2) & 7]; r *= s; g *= s; b *= s; break;
    case E_GRID20: s = kScale[(2 + 4 * 0) & 7]; r *= s; g *= s; b *= s; break;
    case E_GRID21: s = kScale[(2 + 4 * 1) & 7]; r *= s; g *= s; b *= s; break;
    case E_DEF: r = 0.5f; g = 0.25f; b = 0.125f; break;
    case E_RED: r = 1.0f; g = 0.0f; b = 0.0f; break;
    case E_LIGHT: /* N = _bx2(0.5,0.5,1) = (0,0,1), L = (0,0,1), dot = 1 */
        break;
    case E_DSX: case E_DSY: r = g = b = 0.0f; break; /* overwritten below */
    case E_FOURTH: r *= 0.25f; g *= 0.25f; b *= 0.25f; break;
    case E_LRP: r *= 7.0f/16.0f; g *= 7.0f/16.0f; b *= 7.0f/16.0f; break;
    case E_DP2ADD: {
        float d = 0.25f * r + 0.5f * g;
        r = g = b = d;
        break;
    }
    default: break;
    }
    for (int i = 0; i < 3; i++) {
        float f = i == 0 ? r : i == 1 ? g : b;
        if (kPath[p].expect == E_DSX) f = i == 0 ? 1.0f : 0.0f;
        if (kPath[p].expect == E_DSY) f = i == 1 ? 1.0f : 0.0f;
        if (f < 0) f = 0; if (f > 1) f = 1;
        out[i] = (uint8_t)(f * 255.0f + 0.5f);
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { printf("  [FAIL] Metal\n"); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    call("IDirect3D9::CreateDevice", 7, (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
          D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) });
    if (!*pd) { printf("  [FAIL] CreateDevice\n"); return 1; }
    dev = *pd;

    uint32_t vs1 = make_shader(kVS1, 0), vs2 = make_shader(kVS2, 0), vs3 = make_shader(kVS3, 0);
    uint32_t *psid = (uint32_t *)hle_alloc((size_t)NPATH * 4);
    for (int p = 0; p < NPATH; p++) psid[p] = make_shader(kPath[p].ps, 1);

    uint8_t decl[32] = { 0 };
    decl[4] = 3;  decl[6] = 0;                       /* POSITION float4 @0 */
    decl[8 + 2] = 16; decl[8 + 4] = 4; decl[8 + 6] = 10;   /* COLOR @16 */
    decl[16 + 2] = 20; decl[16 + 4] = 3; decl[16 + 6] = 5; /* TEXCOORD float4 @20 */
    decl[24] = 0xFF; decl[28] = 17;
    void *gd = hle_alloc(32); memcpy(gd, decl, 32);
    uint32_t *pdecl = (uint32_t *)hle_alloc(4); *pdecl = 0;
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(gd), A(pdecl) });

    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7, 0 });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, 1 });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 137, 0 });
    /* D3DSAMP: ADDRESSU/V/W=1/2/3, MAG/MIN/MIPFILTER=5/6/7, LOD BIAS=9.
     * MIPFILTER must be enabled: texldp's q must not be mistaken for an
     * explicit LOD, and that is only observable with more than one level. */
    for (uint32_t s = 1; s <= 3; s++)
        for (uint32_t st = 0; st < 4; st++)
            call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, st, s, 3 });
    for (uint32_t st = 0; st < 4; st++) {
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, st, 5, 1 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, st, 6, 1 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, st, 7, 1 });
        call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, st, 9, 0 });
    }

    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF101820u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    for (int p = 0; p < NPATH; p++) {
        uint32_t vs = strncmp(kPath[p].ps, "ps_3_0", 6) == 0 ? vs3 :
                      strncmp(kPath[p].ps, "ps_2", 4) == 0 ? vs2 : vs1;
        call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pdecl });
        call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs });
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, psid[p] });
        if (kPath[p].tex != TEX_NONE) {
            for (int c = 0; c < NCOL; c++) {
                uint32_t raw = ((uint32_t)(kBase[c][2] * 255.0f + 0.5f))
                             | ((uint32_t)(kBase[c][1] * 255.0f + 0.5f)) << 8
                             | ((uint32_t)(kBase[c][0] * 255.0f + 0.5f)) << 16
                             | 0xFF000000u;
                uint32_t t = make_tex(kPath[p].tex, raw);
                for (uint32_t st = 0; st < 4; st++)
                    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, st, t });
                set_constants(p, c);
                draw_tile(p, c, raw);
            }
        } else {
            for (int c = 0; c < NCOL; c++) {
                uint32_t raw = ((uint32_t)(kBase[c][2] * 255.0f + 0.5f))
                             | ((uint32_t)(kBase[c][1] * 255.0f + 0.5f)) << 8
                             | ((uint32_t)(kBase[c][0] * 255.0f + 0.5f)) << 16
                             | 0xFF000000u;
                set_constants(p, c);
                draw_tile(p, c, raw);
            }
        }
    }
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    static uint32_t px[W * H];
    hle_d3d9_metal_read_pixels(0, 0, W, H, px, W * 4);
    int bad_paths = 0;
    for (int p = 0; p < NPATH; p++) {
        int bad = 0;
        char line[768]; int o = 0;
        for (int c = 0; c < NCOL; c++) {
            float x0, y0, x1, y1;
            tile_rect(p, c, &x0, &y0, &x1, &y1);
            uint32_t got = px[(int)((y0 + y1) / 2) * W + (int)((x0 + x1) / 2)];
            uint8_t exp[3]; want_colour(p, c, exp);
            int ok = 1;
            for (int ch = 0; ch < 3; ch++) {
                int g = (int)((got >> (16 - 8 * ch)) & 255), e = exp[ch];
                if (g < e - kPath[p].tol || g > e + kPath[p].tol) ok = 0;
            }
            if (!ok) { bad = 1;
                o += snprintf(line + o, sizeof line - o, " %02X%02X%02X->%02X%02X%02X",
                              exp[0], exp[1], exp[2], (got >> 16) & 255, (got >> 8) & 255, got & 255); }
        }
        printf("  [%s] %s%s\n", bad ? "FAIL" : "PASS", kPath[p].name, bad ? line : "");
        if (bad) { fails++; bad_paths++; }
    }
    const char *ppm = getenv("SKYROADS_PPM");
    FILE *f = ppm ? fopen(ppm, "wb") : NULL;
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", W, H);
        for (int i = 0; i < W * H; i++) {
            uint8_t v[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] };
            fwrite(v, 1, 3, f);
        }
        fclose(f);
    }
    printf("    %d of %d paths with wrong colours\n", bad_paths, NPATH);
    printf(fails == 0 ? "test_d3d9_skyroads_shader: OK\n" : "test_d3d9_skyroads_shader: FAILED\n");
    return fails != 0;
}
