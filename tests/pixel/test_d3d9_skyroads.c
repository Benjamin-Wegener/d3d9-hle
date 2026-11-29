/* SkyRoads-like colour test: a track of coloured tiles, one row per drawing
 * path a game typically uses (fixed function with vertex colour, textures in every
 * common format, vs/ps 1.1 and 2.0 with vertex colour, texture and constant).
 * Every tile has a known colour, so a row with wrong colours names the path
 * that converts or swaps channels. SKYROADS_PPM=<file> saves the frame. */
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
#define W 160
#define H 176
#define NCOL 7

static const uint32_t kColors[NCOL] = {
    0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu, 0xFF4080C0u
};

/* ---- textures ------------------------------------------------------------ */
static uint16_t to565(uint32_t c)  { return (uint16_t)(((c >> 19) & 31) << 11 | ((c >> 10) & 63) << 5 | ((c >> 3) & 31)); }
static uint16_t to1555(uint32_t c) { return (uint16_t)(0x8000 | ((c >> 19) & 31) << 10 | ((c >> 11) & 31) << 5 | ((c >> 3) & 31)); }
static uint16_t to4444(uint32_t c) { return (uint16_t)(0xF000 | ((c >> 20) & 15) << 8 | ((c >> 12) & 15) << 4 | ((c >> 4) & 15)); }

static uint32_t make_tex(uint32_t fmt, uint32_t color) {
    uint32_t *pt = (uint32_t *)hle_alloc(4); *pt = 0;
    uint32_t hr = call("IDirect3DDevice9::CreateTexture", 9,
                       (uint32_t[]){ dev, 4, 4, 1, 0, fmt, D3DPOOL_MANAGED, A(pt), 0 });
    if (hr || !*pt) return 0;
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ *pt, 0, A(lr), 0, 0 });
    uint32_t pitch = lr[0], bits = lr[1];
    if (fmt == D3DFMT_DXT1) {                         /* one 4x4 block, colour0 everywhere */
        uint16_t c = to565(color);
        uint8_t *b = (uint8_t *)hle_ptr(bits);
        b[0] = (uint8_t)c; b[1] = (uint8_t)(c >> 8); b[2] = (uint8_t)c; b[3] = (uint8_t)(c >> 8);
        memset(b + 4, 0, 4);
    } else {
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 4; x++) {
                uint32_t at = bits + y * pitch;
                if (fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8) MEM32(at + 4 * x) = color;
                else {
                    uint16_t v = fmt == D3DFMT_R5G6B5 ? to565(color) : fmt == D3DFMT_A1R5G5B5 ? to1555(color) : to4444(color);
                    *(uint16_t *)hle_ptr(at + 2 * x) = v;
                }
            }
    }
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ *pt, 0 });
    return *pt;
}

/* ---- shaders ------------------------------------------------------------- */
static uint32_t make_shader(const char *src, int pixel) {
    uint32_t *words = NULL, n = 0;
    char err[256];
    if (d3dx9_assemble(src, (uint32_t)strlen(src), &words, &n, err, sizeof err) != 0) {
        printf("  [FAIL] assemble: %s\n", err); fails++; return 0;
    }
    uint32_t *g = (uint32_t *)hle_alloc(n * 4); memcpy(g, words, n * 4); free(words);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    call(pixel ? "IDirect3DDevice9::CreatePixelShader" : "IDirect3DDevice9::CreateVertexShader", 3,
         (uint32_t[]){ dev, A(g), A(p) });
    if (!*p) { printf("  [FAIL] create shader:\n%s\n", src); fails++; }
    return *p;
}

/* ---- track geometry: SkyRoads perspective, near rows wide, far rows narrow */
static void tile_rect(int row, int col, int nrows, float *x0, float *y0, float *x1, float *y1) {
    float t = (float)row / (float)(nrows - 1);            /* 0 near (bottom) .. 1 far (top) */
    float width = 150.0f - 60.0f * t, left = (W - width) * 0.5f;
    float cw = width / NCOL;
    *x0 = left + col * cw + 1.0f; *x1 = left + (col + 1) * cw - 1.0f;
    float rh = (float)(H - 8) / nrows;
    *y1 = H - 4 - row * rh - 1.0f; *y0 = *y1 - rh + 2.0f;
}

/* pre-transformed: x y z rhw, diffuse, u v (FVF 0x144) */
static void draw_rhw(float x0, float y0, float x1, float y1, uint32_t diffuse) {
    float v[4][7];
    const float q[4][4] = { {x0,y0,0,0}, {x1,y0,1,0}, {x0,y1,0,1}, {x1,y1,1,1} };
    for (int i = 0; i < 4; i++) {
        v[i][0] = q[i][0] - 0.5f; v[i][1] = q[i][1] - 0.5f; v[i][2] = 0.0f; v[i][3] = 1.0f;
        memcpy(&v[i][4], &diffuse, 4); v[i][5] = q[i][2]; v[i][6] = q[i][3];
    }
    void *g = hle_alloc(sizeof v); memcpy(g, v, sizeof v);
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(g), 28 });
}
/* clip space for shaders: float4 position, D3DCOLOR, float2 uv (decl below) */
static void draw_clip(float x0, float y0, float x1, float y1, uint32_t diffuse) {
    float v[4][7];
    const float q[4][4] = { {x0,y0,0,0}, {x1,y0,1,0}, {x0,y1,0,1}, {x1,y1,1,1} };
    for (int i = 0; i < 4; i++) {
        v[i][0] = q[i][0] / W * 2.0f - 1.0f; v[i][1] = 1.0f - q[i][1] / H * 2.0f;
        v[i][2] = 0.5f; v[i][3] = 1.0f;
        memcpy(&v[i][4], &diffuse, 4); v[i][5] = q[i][2]; v[i][6] = q[i][3];
    }
    void *g = hle_alloc(sizeof v); memcpy(g, v, sizeof v);
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(g), 28 });
}

enum { P_FFP_DIFFUSE, P_TEX_A8R8G8B8, P_TEX_X8R8G8B8, P_TEX_R5G6B5, P_TEX_A1R5G5B5, P_TEX_A4R4G4B4,
       P_TEX_DXT1, P_VS11_PS11_COLOR, P_VS11_PS11_TEX, P_VS20_PS20_COLOR, P_VS20_PS20_TEX, P_PS20_CONST, NPATH };
static const char *kPathName[NPATH] = {
    "FFP vertex colour", "FFP tex A8R8G8B8", "FFP tex X8R8G8B8", "FFP tex R5G6B5", "FFP tex A1R5G5B5",
    "FFP tex A4R4G4B4", "FFP tex DXT1", "vs1.1/ps1.1 colour", "vs1.1/ps1.1 tex", "vs2.0/ps2.0 colour",
    "vs2.0/ps2.0 tex", "ps2.0 constant"
};
static const uint32_t kTexFmt[NPATH] = { 0, D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8, D3DFMT_R5G6B5, D3DFMT_A1R5G5B5,
    D3DFMT_A4R4G4B4, D3DFMT_DXT1, 0, D3DFMT_A8R8G8B8, 0, D3DFMT_A8R8G8B8, 0 };
/* per-path tolerance: 16-bit and DXT formats lose low bits */
static const int kTol[NPATH] = { 3, 3, 3, 9, 9, 18, 9, 3, 3, 3, 3, 3 };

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

    uint32_t vs11c = make_shader("vs_1_1\ndcl_position v0\ndcl_color v1\nmov oPos, v0\nmov oD0, v1\n", 0);
    uint32_t vs11t = make_shader("vs_1_1\ndcl_position v0\ndcl_color v1\ndcl_texcoord v2\nmov oPos, v0\nmov oD0, v1\nmov oT0, v2\n", 0);
    uint32_t ps11c = make_shader("ps_1_1\nmov r0, v0\n", 1);
    uint32_t ps11t = make_shader("ps_1_1\ntex t0\nmov r0, t0\n", 1);
    uint32_t vs20 = make_shader("vs_2_0\ndcl_position v0\ndcl_color v1\ndcl_texcoord v2\nmov oPos, v0\nmov oD0, v1\nmov oT0, v2\n", 0);
    uint32_t ps20c = make_shader("ps_2_0\ndcl v0\nmov oC0, v0\n", 1);
    uint32_t ps20t = make_shader("ps_2_0\ndcl t0.xy\ndcl_2d s0\ntexld r0, t0, s0\nmov oC0, r0\n", 1);
    uint32_t ps20k = make_shader("ps_2_0\nmov oC0, c0\n", 1);

    uint8_t decl[32] = { 0 };                     /* POSITION f4 @0, COLOR d3dcolor @16, TEXCOORD f2 @20 */
    decl[4] = 3;  decl[6] = 0;
    decl[8 + 2] = 16; decl[8 + 4] = 4; decl[8 + 6] = 10;
    decl[16 + 2] = 20; decl[16 + 4] = 1; decl[16 + 6] = 5;
    decl[24] = 0xFF; decl[28] = 17;
    void *gd = hle_alloc(32); memcpy(gd, decl, 32);
    uint32_t *pdecl = (uint32_t *)hle_alloc(4); *pdecl = 0;
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(gd), A(pdecl) });

    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7, 0 });     /* ZENABLE off */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22, 1 });    /* CULL none */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 137, 0 });   /* LIGHTING off */
    for (uint32_t s = 1; s <= 2; s++) call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, s, 3 });
    for (uint32_t s = 5; s <= 6; s++) call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, 0, s, 1 });
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF101020u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });

    for (int p = 0; p < NPATH; p++) {
        for (int c = 0; c < NCOL; c++) {
            float x0, y0, x1, y1;
            tile_rect(p, c, NPATH, &x0, &y0, &x1, &y1);
            uint32_t col = kColors[c];
            uint32_t tex = kTexFmt[p] ? make_tex(kTexFmt[p], col) : 0;
            call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, tex });
            if (p <= P_TEX_DXT1) {
                call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, 0 });
                call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, 0 });
                call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x144 });
                draw_rhw(x0, y0, x1, y1, tex ? 0xFFFFFFFFu : col);
                continue;
            }
            uint32_t vs = p == P_VS11_PS11_COLOR ? vs11c : p == P_VS11_PS11_TEX ? vs11t : vs20;
            uint32_t ps = p == P_VS11_PS11_COLOR ? ps11c : p == P_VS11_PS11_TEX ? ps11t
                        : p == P_VS20_PS20_COLOR ? ps20c : p == P_VS20_PS20_TEX ? ps20t : ps20k;
            if (p == P_PS20_CONST) {
                float k[4] = { ((col >> 16) & 255) / 255.0f, ((col >> 8) & 255) / 255.0f, (col & 255) / 255.0f, 1.0f };
                void *gk = hle_alloc(16); memcpy(gk, k, 16);
                call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(gk), 1 });
            }
            call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pdecl });
            call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs });
            call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
            draw_clip(x0, y0, x1, y1, (p == P_VS11_PS11_TEX || p == P_VS20_PS20_TEX) ? 0xFFFFFFFFu : col);
        }
    }
    /* the ship: a grey wedge on the near end, fixed function */
    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, 0 });
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, 0 });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, 0 });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x144 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    static uint32_t px[W * H];
    hle_d3d9_metal_read_pixels(0, 0, W, H, px, W * 4);
    int bad_paths = 0;
    for (int p = 0; p < NPATH; p++) {
        int bad = 0;
        char line[512]; int o = 0;
        for (int c = 0; c < NCOL; c++) {
            float x0, y0, x1, y1;
            tile_rect(p, c, NPATH, &x0, &y0, &x1, &y1);
            uint32_t got = px[(int)((y0 + y1) / 2) * W + (int)((x0 + x1) / 2)], want = kColors[c];
            int ok = 1;
            for (int s = 0; s < 24; s += 8) {
                int d = (int)((got >> s) & 255) - (int)((want >> s) & 255);
                if (d < -kTol[p] || d > kTol[p]) ok = 0;
            }
            if (!ok) { bad = 1; o += snprintf(line + o, sizeof line - o, " %06X->%06X", want & 0xFFFFFF, got & 0xFFFFFF); }
        }
        printf("  [%s] %s%s\n", bad ? "FAIL" : "PASS", kPathName[p], bad ? line : "");
        if (bad) { fails++; bad_paths++; }
    }
    const char *ppm = getenv("SKYROADS_PPM");
    if (ppm) {
        FILE *f = fopen(ppm, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", W, H);
            for (int i = 0; i < W * H; i++) { uint8_t rgb[3] = { (uint8_t)(px[i] >> 16), (uint8_t)(px[i] >> 8), (uint8_t)px[i] }; fwrite(rgb, 1, 3, f); }
            fclose(f);
        }
    }
    printf("    %d of %d paths with wrong colours\n", bad_paths, NPATH);
    printf(fails == 0 ? "test_d3d9_skyroads: OK\n" : "test_d3d9_skyroads: FAILED\n");
    return fails != 0;
}
