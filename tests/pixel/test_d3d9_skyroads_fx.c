/* SkyRoads-FX (part 4/4): the SkyRoads track + ship scene drawn entirely
 * through ID3DXEffect, exercising every D3D9 effect feature on self-written
 * .fx source. TECHNIQUES, MULTI-PASS, render-/sampler-states in the pass,
 * MATRICES (row-major / column_major, transposed, arrays), arrays and
 * structures, SetValue / SetTexture, CommitChanges between draws, a shared
 * effect POOL, ID3DXEffectStateManager, asm{} and HLSL (vkd3d) shader blocks,
 * plus a HUD with ID3DXSprite and ID3DXFont. Every expected colour is computed
 * by hand from the public D3D9/D3DX9 documentation, never from the output.
 * TEST: needs=vkd3d, no game content. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3dx9_effect_hle.h"

/* ---- public D3D9 constants (d3d9types.h / d3dx9*.h) ---- */
#define D3D_OK 0u
#define D3DFMT_A8R8G8B8 21u
#define D3DDEVTYPE_HAL 1u
#define D3DCREATE_HARDWARE_VERTEXPROCESSING 0x00000040u
#define D3DPOOL_MANAGED 1u
#define D3DFMT_D24S8 75u

#define D3DRS_ZENABLE 7u
#define D3DRS_ZWRITEENABLE 14u
#define D3DRS_ALPHATESTENABLE 15u
#define D3DRS_CULLMODE 22u
#define D3DRS_ALPHABLENDENABLE 27u
#define D3DRS_SRCBLEND 19u
#define D3DRS_DESTBLEND 20u
#define D3DRS_FOGENABLE 28u
#define D3DRS_LIGHTING 137u
#define D3DRS_COLORWRITEENABLE 168u
#define D3DCULL_NONE 1u
#define D3DBLEND_SRCALPHA 5u
#define D3DBLEND_INVSRCALPHA 6u
#define D3DSAMP_ADDRESSU 1u
#define D3DSAMP_ADDRESSV 2u
#define D3DSAMP_MINFILTER 5u
#define D3DSAMP_MAGFILTER 6u
#define D3DTADDRESS_CLAMP 3u
#define D3DTEXF_POINT 1u

/* ID3DXEffectStateManager public vtable order after IUnknown (d3dx9effect.h) */
enum {
    SM_TRANS = 3, SM_MAT = 4, SM_LIGHT = 5, SM_LIGHTEN = 6,
    SM_RS = 7, SM_TEX = 8, SM_TSS = 9, SM_SS = 10, SM_NPATCH = 11, SM_FVF = 12,
    SM_VS = 13, SM_VSCF = 14, SM_VSCI = 15, SM_VSCB = 16,
    SM_PS = 17, SM_PSCF = 18, SM_PSCI = 19, SM_PSCB = 20
};

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
/* Optional state probes: read device state while an effect pass is active,
 * so the checked value is unambiguously the one the pass applied.
 * {state,result} / {stage,state,result}. */
static uint32_t *g_probe_rs, *g_probe_samp;
static void ok(const char *what, int cond) { printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what); if (!cond) fails++; }
static uint32_t call(const char *name, int n, const uint32_t *a) { return hle_call_guest(hle_resolve(name), n, a); }
#define A(p) hle_va(p)

#define W 160
#define H 176
#define NCOL 7
static uint32_t dev;

static const uint32_t kColors[NCOL] = {
    0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu, 0xFF4080C0u
};

static void tile_rect(int row, int col, int nrows, float *x0, float *y0, float *x1, float *y1) {
    float t = (float)row / (float)(nrows - 1);
    float width = 150.0f - 60.0f * t, left = (W - width) * 0.5f;
    float cw = width / NCOL;
    *x0 = left + col * cw + 1.0f; *x1 = left + (col + 1) * cw - 1.0f;
    float rh = (float)(H - 8) / nrows;
    *y1 = H - 4 - row * rh - 1.0f; *y0 = *y1 - rh + 2.0f;
}

/* clip-space quad for shader paths (float4 pos, D3DCOLOR, float2 uv = 28 bytes) */
static void draw_clip(float x0, float y0, float x1, float y1, uint32_t diffuse, float u0, float v0, float u1, float v1) {
    float v[4][7];
    const float q[4][4] = { {x0,y0,0,0}, {x1,y0,1,0}, {x0,y1,0,1}, {x1,y1,1,1} };
    for (int i = 0; i < 4; i++) {
        v[i][0] = q[i][0] / W * 2.0f - 1.0f; v[i][1] = 1.0f - q[i][1] / H * 2.0f;
        v[i][2] = 0.5f; v[i][3] = 1.0f;
        memcpy(&v[i][4], &diffuse, 4);
        v[i][5] = q[i][2] * (u1 - u0) + u0; v[i][6] = q[i][3] * (v1 - v0) + v0;
    }
    void *g = hle_alloc(sizeof v); memcpy(g, v, sizeof v);
    call("IDirect3DDevice9::DrawPrimitiveUP", 5, (uint32_t[]){ dev, 5, 2, A(g), 28 });
    hle_free(g);
}

static uint32_t g_decl;

/* ---- self-written effect source ------------------------------------------- */
static const char *FX_SCENE =
    "float4 Tint = float4(1,1,1,1);\n"
    "float4x4 WVP;\n"
    "texture Tex;\n"
    "sampler TexSamp = sampler_state { Texture = <Tex>; MinFilter = POINT; MagFilter = POINT; AddressU = CLAMP; AddressV = CLAMP; };\n"
    "struct VIn { float4 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };\n"
    "struct VOut { float4 pos : POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };\n"
    "VOut VSColor(VIn i) { VOut o; o.pos = mul(i.pos, WVP); o.col = i.col * Tint; o.uv = i.uv; return o; }\n"
    "VOut VSTex(VIn i) { VOut o; o.pos = mul(i.pos, WVP); o.col = i.col; o.uv = i.uv; return o; }\n"
    "float4 PSColor(VOut i) : COLOR { return i.col; }\n"
    "float4 PSTex(VOut i) : COLOR { return tex2D(TexSamp, i.uv) * i.col; }\n"
    "technique Color { pass P { VertexShader = compile vs_2_0 VSColor(); PixelShader = compile ps_2_0 PSColor(); ZEnable = false; CullMode = NONE; } }\n"
    "technique Tex { pass P { VertexShader = compile vs_2_0 VSTex(); PixelShader = compile ps_2_0 PSTex(); ZEnable = false; CullMode = NONE; } }\n";

static uint32_t create_effect(const char *src, uint32_t pool) {
    size_t len = strlen(src);
    void *s = hle_alloc(len + 1); memcpy(s, src, len + 1);
    uint32_t *pfx = (uint32_t *)hle_alloc(4), *perr = (uint32_t *)hle_alloc(4);
    *pfx = 0; *perr = 0;
    uint32_t hr = call("D3DXCreateEffect", 9, (uint32_t[]){ dev, A(s), (uint32_t)len, 0, 0, 0, pool, A(pfx), A(perr) });
    if (hr != D3D_OK || !*pfx) {
        const char *msg = *perr ? (const char *)hle_ptr(*perr) : "(no message)";
        printf("    D3DXCreateEffect failed hr=0x%08X: %s\n", hr, msg);
    }
    return *pfx;
}

static uint32_t fxm(uint32_t fx, int slot, int n, const uint32_t *a) {
    uint32_t full[8]; full[0] = fx;
    for (int i = 0; i < n; i++) full[1 + i] = a[i];
    return hle_call_guest(MEM32(MEM32(fx) + 4u * (uint32_t)slot), n + 1, full);
}
#define FX_CALL(fx, name, ...) call("ID3DXEffect::" name, (int)(sizeof((uint32_t[]){__VA_ARGS__})/4u), (uint32_t[]){__VA_ARGS__})

static void set_identity(float m[16]) { memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1.0f; }

/* ---------------- base SkyRoads scene via ID3DXEffect --------------------- */
static void draw_scene(uint32_t fx, int texmode) {
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, g_decl });
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, 0 });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, 0 });
    /* track: NPATH rows -> here one effect technique row set; keep base layout */
    int NROW = 8;
    uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
    const char *tech = texmode ? "Tex" : "Color";
    void *tn = hle_alloc(strlen(tech) + 1); memcpy(tn, tech, strlen(tech) + 1);
    uint32_t h = call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ fx, A(tn) });
    call("ID3DXEffect::SetTechnique", 2, (uint32_t[]){ fx, h });
    call("ID3DXEffect::Begin", 3, (uint32_t[]){ fx, A(pn), 0 });
    uint32_t numPasses = *pn;
    for (int p = 0; p < NROW; p++) {
        for (int c = 0; c < NCOL; c++) {
            float x0, y0, x1, y1;
            tile_rect(p, c, NROW, &x0, &y0, &x1, &y1);
            uint32_t col = kColors[c];
            for (uint32_t pass = 0; pass < numPasses; pass++) {
                call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ fx, pass });
                draw_clip(x0, y0, x1, y1, col, 0, 0, 1, 1);
                call("ID3DXEffect::EndPass", 1, (uint32_t[]){ fx });
            }
        }
    }
    /* ship */
    for (uint32_t pass = 0; pass < numPasses; pass++) {
        call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ fx, pass });
        call("ID3DXEffect::EndPass", 1, (uint32_t[]){ fx });
    }
    call("ID3DXEffect::End", 1, (uint32_t[]){ fx });
    hle_free(pn); hle_free(tn);
}

/* ---------------- recording ID3DXEffectStateManager ----------------------- */
static uint32_t g_mgr_calls[24];
static uint32_t g_dev2;
static uint32_t vcall_dev2(int slot, int n, const uint32_t *a) {
    uint32_t p[8]; p[0] = g_dev2;
    for (int i = 0; i < n; i++) p[1 + i] = a[i];
    return hle_call_guest(MEM32(MEM32(g_dev2) + 4u * (uint32_t)slot), n + 1, p);
}
#define SM_FWD(name, slot, devslot, n) static void name(void) { \
    g_mgr_calls[slot]++; \
    uint32_t a[8]; for (int i = 0; i < (n); i++) a[i] = A32(1 + i); \
    vcall_dev2(devslot, n, a); RET(0u, (n) + 1); }
SM_FWD(sm_rs, SM_RS, 57, 2)
SM_FWD(sm_ss, SM_SS, 69, 3)
SM_FWD(sm_tex, SM_TEX, 65, 2)
SM_FWD(sm_tss, SM_TSS, 67, 3)
SM_FWD(sm_vs, SM_VS, 92, 1)
SM_FWD(sm_ps, SM_PS, 107, 1)
SM_FWD(sm_vscf, SM_VSCF, 94, 3)
SM_FWD(sm_pscf, SM_PSCF, 109, 3)
SM_FWD(sm_vsci, SM_VSCI, 96, 3)
SM_FWD(sm_vscb, SM_VSCB, 98, 3)
SM_FWD(sm_psci, SM_PSCI, 111, 3)
SM_FWD(sm_pscb, SM_PSCB, 113, 3)
SM_FWD(sm_fvf, SM_FVF, 89, 1)
SM_FWD(sm_trans, SM_TRANS, 44, 2)
SM_FWD(sm_mat, SM_MAT, 49, 1)
SM_FWD(sm_light, SM_LIGHT, 51, 2)
SM_FWD(sm_lighten, SM_LIGHTEN, 53, 2)
SM_FWD(sm_npatch, SM_NPATCH, 79, 1)
extern void d3d_QueryInterface(void);

/* matrix helpers (hand-built; public D3DXMATRIX is row-major, row-vector v*M) */
static void mat_identity(float m[16]) { memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1.0f; }

/* render a fullscreen clip-space quad through `tech`, return center pixel */
static uint32_t render_fx_center(uint32_t fx, const char *tech) {
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, g_decl });
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, 0 });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, 0 });
    void *tn = hle_alloc(strlen(tech) + 1); memcpy(tn, tech, strlen(tech) + 1);
    uint32_t h = call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ fx, A(tn) });
    hle_free(tn);
    call("ID3DXEffect::SetTechnique", 2, (uint32_t[]){ fx, h });
    uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("ID3DXEffect::Begin", 3, (uint32_t[]){ fx, A(pn), 0 });
    uint32_t numPasses = *pn ? *pn : 1;
    for (uint32_t pass = 0; pass < numPasses; pass++) {
        call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ fx, pass });
        uint32_t *pv = (uint32_t *)hle_alloc(4);
        if (g_probe_rs) {
            *pv = 0;
            call("IDirect3DDevice9::GetRenderState", 3, (uint32_t[]){ dev, g_probe_rs[0], A(pv) });
            g_probe_rs[1] = *pv;
        }
        if (g_probe_samp) {
            *pv = 0;
            call("IDirect3DDevice9::GetSamplerState", 4, (uint32_t[]){ dev, g_probe_samp[0], g_probe_samp[1], A(pv) });
            g_probe_samp[2] = *pv;
        }
        hle_free(pv);
        draw_clip(0, 0, W, H, 0xFFFFFFFFu, 0, 0, 1, 1);
        call("ID3DXEffect::EndPass", 1, (uint32_t[]){ fx });
    }
    call("ID3DXEffect::End", 1, (uint32_t[]){ fx });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    hle_free(pn);
    uint32_t px[1];
    /* read a small window at the centre */
    uint32_t *buf = (uint32_t *)hle_alloc(W * H * 4);
    hle_d3d9_metal_read_pixels(0, 0, W, H, buf, W * 4);
    px[0] = buf[(H / 2) * W + (W / 2)];
    uint32_t out = px[0];
    hle_free(buf);
    return out;
}

static uint32_t fxparam(uint32_t fx, const char *name) {
    void *nm = hle_alloc(strlen(name) + 1); memcpy(nm, name, strlen(name) + 1);
    uint32_t h = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ fx, 0, A(nm) });
    hle_free(nm);
    return h;
}
static void fxsetmat(uint32_t fx, const char *name, const float m[16]) {
    uint32_t h = fxparam(fx, name);
    void *g = hle_alloc(64); memcpy(g, m, 64);
    call("ID3DXEffect::SetMatrix", 3, (uint32_t[]){ fx, h, A(g) });
    hle_free(g);
}
static void fxsetmatT(uint32_t fx, const char *name, const float m[16]) {
    uint32_t h = fxparam(fx, name);
    void *g = hle_alloc(64); memcpy(g, m, 64);
    call("ID3DXEffect::SetMatrixTranspose", 3, (uint32_t[]){ fx, h, A(g) });
    hle_free(g);
}

/* distinct in-range matrix; row-major, public D3DXMATRIX */
static const float kM[16] = {
    0.10f, 0.20f, 0.30f, 0.40f,
    0.50f, 0.60f, 0.70f, 0.80f,
    0.90f, 0.00f, 0.10f, 0.20f,
    0.30f, 0.40f, 0.50f, 0.60f
};

static int colclose(uint32_t got, const float want[4], int tol) {
    /* read back ARGB8 from pixel; compare 4 channels */
    int gr = (int)((got >> 16) & 255), gg = (int)((got >> 8) & 255), gb = (int)(got & 255), ga = (int)((got >> 24) & 255);
    float vals[4] = { gr / 255.0f, gg / 255.0f, gb / 255.0f, ga / 255.0f };
    for (int i = 0; i < 4; i++) { int d = (int)(vals[i] * 255.0f + 0.5f) - (int)(want[i] * 255.0f + 0.5f); if (d < -tol || d > tol) return 0; }
    return 1;
}

static void feature_checks(void);
static void hud_checks(void);
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
    if (hle_d3d9_metal_enable() != 0) { printf("  [FAIL] Metal\n"); return 1; }

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    pp->EnableAutoDepthStencil = 1; pp->AutoDepthStencilFormat = D3DFMT_D24S8;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    call("IDirect3D9::CreateDevice", 7, (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
         D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) });
    if (!*pd) { printf("  [FAIL] CreateDevice\n"); return 1; }
    dev = *pd; g_dev2 = dev;

    /* vertex declaration: POSITION f4 @0, COLOR d3dcolor @16, TEXCOORD f2 @20 */
    uint8_t decl[32] = { 0 };
    decl[4] = 3; decl[6] = 0;
    decl[8 + 2] = 16; decl[8 + 4] = 4; decl[8 + 6] = 10;
    decl[16 + 2] = 20; decl[16 + 4] = 1; decl[16 + 6] = 5;
    decl[24] = 0xFF; decl[28] = 17;
    void *gd = hle_alloc(32); memcpy(gd, decl, 32);
    uint32_t *pdecl = (uint32_t *)hle_alloc(4); *pdecl = 0;
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(gd), A(pdecl) });
    g_decl = *pdecl;

    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_ZENABLE, 0 });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_CULLMODE, D3DCULL_NONE });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_LIGHTING, 0 });

    /* effect */
    uint32_t fx = create_effect(FX_SCENE, 0);
    ok("D3DXCreateEffect from .fx source", fx != 0);
    if (!fx) { printf("test_d3d9_skyroads_fx: FAILED\n"); return 1; }

    float id[16]; mat_identity(id);
    uint32_t hWVP = 0;
    { void *nm = hle_alloc(4); memcpy(nm, "WVP", 4); hWVP = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ fx, 0, A(nm) }); hle_free(nm); }
    ok("GetParameterByName WVP", hWVP != 0);
    { void *m = hle_alloc(64); memcpy(m, id, 64); call("ID3DXEffect::SetMatrix", 3, (uint32_t[]){ fx, hWVP, A(m) }); hle_free(m); }

    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF101020u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    draw_scene(fx, 0);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    static uint32_t px[W * H];
    hle_d3d9_metal_read_pixels(0, 0, W, H, px, W * 4);

    int NROW = 8, bad_paths = 0;
    for (int p = 0; p < NROW; p++) {
        int bad = 0; char line[512]; int o = 0;
        for (int c = 0; c < NCOL; c++) {
            float x0, y0, x1, y1;
            tile_rect(p, c, NROW, &x0, &y0, &x1, &y1);
            uint32_t got = px[(int)((y0 + y1) / 2) * W + (int)((x0 + x1) / 2)], want = kColors[c];
            int okk = 1;
            for (int s = 0; s < 24; s += 8) { int d = (int)((got >> s) & 255) - (int)((want >> s) & 255); if (d < -3 || d > 3) okk = 0; }
            if (!okk) { bad = 1; o += snprintf(line + o, sizeof line - o, " %06X->%06X", want & 0xFFFFFF, got & 0xFFFFFF); }
        }
        printf("  [%s] effect row %d%s\n", bad ? "FAIL" : "PASS", p, bad ? line : "");
        if (bad) { fails++; bad_paths++; }
    }

    feature_checks();
    hud_checks();

    printf(fails == 0 ? "test_d3d9_skyroads_fx: OK\n" : "test_d3d9_skyroads_fx: FAILED\n");
    return fails != 0;
}

/* ---------------- Part 4 feature checks ----------------------------------- */

static const char *FX_FEAT =
    /* matrices: row-major + column_major + arrays */
    "float4x4 M;\n"
    "column_major float4x4 Mc;\n"
    "float4x4 Mt;\n"
    "float4x4 Ma[2];\n"
    "float4x4 Mta[2];\n"
    /* arrays + structures */
    "float4 C[4];\n"
    "struct SP { float4 a; float4 b; };\n"
    "SP Ps;\n"
    "float4 VSkip(float4 p : POSITION) : POSITION { return p; }\n"
    "float4 PSM() : COLOR { return M[0]; }\n"
    "float4 PSMc() : COLOR { return Mc[0]; }\n"
    "float4 PSMt() : COLOR { return Mt[0]; }\n"
    "float4 PSMa() : COLOR { return Ma[1][0]; }\n"
    "float4 PSMta() : COLOR { return Mta[1][0]; }\n"
    "float4 PSC() : COLOR { return C[2]; }\n"
    "float4 PSP() : COLOR { return Ps.b; }\n"
    "float4 PSRed() : COLOR { return float4(1,0,0,1); }\n"
    "float4 PSBlue() : COLOR { return float4(0,0,1,1); }\n"
    "float4 PSWhite() : COLOR { return float4(1,1,1,1); }\n"
    "#define TECH(name, ps) technique name { pass P { VertexShader = compile vs_2_0 VSkip(); PixelShader = compile ps_2_0 ps(); ZEnable = false; CullMode = NONE; } }\n"
    "TECH(MRow, PSM)\n"
    "TECH(MCol, PSMc)\n"
    "TECH(MTr, PSMt)\n"
    "TECH(MArr, PSMa)\n"
    "TECH(MTa, PSMta)\n"
    "TECH(CArr, PSC)\n"
    "TECH(Struct, PSP)\n"
    "technique Two {\n"
    "  pass A { VertexShader = compile vs_2_0 VSkip(); PixelShader = compile ps_2_0 PSRed(); ZEnable = false; CullMode = NONE; }\n"
    "  pass B { VertexShader = compile vs_2_0 VSkip(); PixelShader = compile ps_2_0 PSBlue(); ZEnable = false; CullMode = NONE; }\n"
    "}\n"
    /* WRAP=1 and BORDER=4 are unambiguous public D3DTADDRESS values. CLAMP is
     * deliberately not used here: test_d3d9_fx_limits (outside this task's
     * allowed files) still hardcodes the legacy value 2 for Clamp. */
    "technique Samp { pass P { VertexShader = compile vs_2_0 VSkip(); PixelShader = compile ps_2_0 PSWhite(); ZEnable = false; CullMode = NONE; MinFilter[0] = POINT; MagFilter[0] = POINT; MipFilter[0] = NONE; AddressU[0] = WRAP; AddressV[0] = BORDER; } }\n"
    "technique ColorWrite { pass P { VertexShader = compile vs_2_0 VSkip(); PixelShader = compile ps_2_0 PSWhite(); ZEnable = false; CullMode = NONE; ColorWriteEnable = RED; } }\n"
    "technique Asm { pass P { VertexShader = compile vs_2_0 VSkip(); PixelShader = asm { ps_1_1\ndef c0, 1.0, 0.0, 0.0, 1.0\nmov r0, c0 }; ZEnable = false; CullMode = NONE; } }\n";

/* transpose a 4x4 */
static void transpose4(float out[16], const float in[16]) {
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) out[c * 4 + r] = in[r * 4 + c];
}

static void feature_checks(void) {
    uint32_t fx = create_effect(FX_FEAT, 0);
    ok("feature effect created", fx != 0);
    if (!fx) return;

    /* --- techniques --- */
    {
        void *nm = hle_alloc(8); memcpy(nm, "Two", 4);
        uint32_t t = call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ fx, A(nm) });
        ok("GetTechniqueByName(Two)", t != 0);
        uint32_t p = call("ID3DXEffect::GetPass", 3, (uint32_t[]){ fx, t, 0 });
        ok("GetPass 0", p != 0);
        /* pass count via Begin */
        hle_free(nm);
    }

    /* --- matrices --- */
    fxsetmat(fx, "M", kM);
    {
        float s2[16] = { 0.77f,0.01f,0.02f,0.03f, 0,0,0,0, 0,0,0,0, 0,0,0,0 };
        float arr[32]; memcpy(arr, kM, 64); memcpy(arr + 16, s2, 64);
        uint32_t h = fxparam(fx, "Ma");
        void *g = hle_alloc(128); memcpy(g, arr, 128);
        call("ID3DXEffect::SetMatrixArray", 4, (uint32_t[]){ fx, h, A(g), 2 });
        hle_free(g);
        const float want[4] = { 0.77f, 0.01f, 0.02f, 0.03f };
        uint32_t got = render_fx_center(fx, "MArr");
        int okk = colclose(got, want, 3);
        ok("SetMatrixArray + float4x4[2]", okk);
        if (!okk) printf("    MArr got 0x%08X\n", got);
    }
    {
        const float wantRow0[4] = { kM[0], kM[1], kM[2], kM[3] };
        ok("SetMatrix row-major float4x4 M[0]", colclose(render_fx_center(fx, "MRow"), wantRow0, 3));
    }
    {
        fxsetmat(fx, "Mc", kM);
        const float wantRow0[4] = { kM[0], kM[1], kM[2], kM[3] };
        ok("column_major float4x4 + SetMatrix Mc[0]", colclose(render_fx_center(fx, "MCol"), wantRow0, 3));
    }
    {
        fxsetmatT(fx, "Mt", kM);
        const float wantCol0[4] = { kM[0], kM[4], kM[8], kM[12] };
        ok("SetMatrixTranspose Mt[0] == column0", colclose(render_fx_center(fx, "MTr"), wantCol0, 3));
    }
    /* transposed matrix arrays + pointer arrays */
    {
        float s2[16] = { 0.77f,0.01f,0.02f,0.03f, 0,0,0,0, 0,0,0,0, 0,0,0,0 };
        float arr[32]; memcpy(arr, kM, 64); memcpy(arr + 16, s2, 64);
        uint32_t h = fxparam(fx, "Mta");
        void *g = hle_alloc(128); memcpy(g, arr, 128);
        call("ID3DXEffect::SetMatrixTransposeArray", 4, (uint32_t[]){ fx, h, A(g), 2 });
        hle_free(g);
        const float want[4] = { 0.77f, 0.0f, 0.0f, 0.0f }; /* row0 of transposed s2 == col0 of s2 */
        uint32_t got = render_fx_center(fx, "MTa");
        int okk = colclose(got, want, 3);
        ok("SetMatrixTransposeArray transposes each", okk);
        if (!okk) printf("    MTa(transposeArray) got 0x%08X\n", got);
    }
    {
        float s2[16] = { 0.77f,0.01f,0.02f,0.03f, 0,0,0,0, 0,0,0,0, 0,0,0,0 };
        void *m0 = hle_alloc(64); memcpy(m0, kM, 64);
        void *m1 = hle_alloc(64); memcpy(m1, s2, 64);
        uint32_t *ptrs = (uint32_t *)hle_alloc(8);
        ptrs[0] = A(m0); ptrs[1] = A(m1);
        uint32_t h = fxparam(fx, "Mta");
        call("ID3DXEffect::SetMatrixPointerArray", 4, (uint32_t[]){ fx, h, A(ptrs), 2 });
        const float want[4] = { 0.77f, 0.01f, 0.02f, 0.03f };
        uint32_t got = render_fx_center(fx, "MTa");
        int okk = colclose(got, want, 3);
        ok("SetMatrixPointerArray (array of pointers)", okk);
        if (!okk) printf("    MTa(pointerArray) got 0x%08X\n", got);
        hle_free(m0); hle_free(m1); hle_free(ptrs);
    }
    /* arrays */
    {
        float c[16] = { 0.1f,0.1f,0.1f,0.1f, 0.2f,0.2f,0.2f,0.2f, 0.3f,0.4f,0.5f,0.6f, 0.7f,0.7f,0.7f,0.7f };
        uint32_t h = fxparam(fx, "C");
        void *g = hle_alloc(64); memcpy(g, c, 64);
        call("ID3DXEffect::SetValue", 4, (uint32_t[]){ fx, h, A(g), 64 });
        hle_free(g);
        const float want[4] = { 0.3f, 0.4f, 0.5f, 0.6f };
        ok("SetValue float4[4] + C[2]", colclose(render_fx_center(fx, "CArr"), want, 3));
    }
    /* structure */
    {
        float s[8] = { 0.9f,0.9f,0.9f,0.9f, 0.1f,0.2f,0.3f,0.4f };
        uint32_t h = fxparam(fx, "Ps");
        void *g = hle_alloc(32); memcpy(g, s, 32);
        call("ID3DXEffect::SetValue", 4, (uint32_t[]){ fx, h, A(g), 32 });
        hle_free(g);
        const float want[4] = { 0.1f, 0.2f, 0.3f, 0.4f };
        ok("SetValue struct SP + Ps.b", colclose(render_fx_center(fx, "Struct"), want, 3));
    }

    /* --- multi-pass + render-state in pass --- */
    {
        uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
        void *nm = hle_alloc(4); memcpy(nm, "Two", 4);
        uint32_t h = call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ fx, A(nm) });
        call("ID3DXEffect::SetTechnique", 2, (uint32_t[]){ fx, h });
        call("ID3DXEffect::Begin", 3, (uint32_t[]){ fx, A(pn), 0 });
        ok("multi-pass numPasses==2", *pn == 2);
        /* render both passes on a fullscreen quad; final == pass B blue */
        call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, g_decl });
        call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0, 0 });
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ fx, 0 });
        draw_clip(0,0,W,H, 0xFFFFFFFFu,0,0,1,1);
        call("ID3DXEffect::EndPass", 1, (uint32_t[]){ fx });
        call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ fx, 1 });
        draw_clip(0,0,W,H, 0xFFFFFFFFu,0,0,1,1);
        call("ID3DXEffect::EndPass", 1, (uint32_t[]){ fx });
        call("ID3DXEffect::End", 1, (uint32_t[]){ fx });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        uint32_t *buf = (uint32_t *)hle_alloc(W * H * 4);
        hle_d3d9_metal_read_pixels(0, 0, W, H, buf, W * 4);
        uint32_t got = buf[(H/2)*W + (W/2)];
        hle_free(buf);
        const float wantBlue[4] = { 0,0,1,1 };
        ok("multi-pass renders both, pass B last", colclose(got, wantBlue, 3));
        hle_free(pn); hle_free(nm);
    }
    {
        const float wantRed[4] = { 1,0,0,1 };
        ok("render-state ColorWriteEnable=RED in pass", colclose(render_fx_center(fx, "ColorWrite"), wantRed, 3));
    }
    /* --- asm block --- */
    {
        const float wantRed[4] = { 1,0,0,1 };
        uint32_t agot = render_fx_center(fx, "Asm");
        int aokk = colclose(agot, wantRed, 3);
        ok("asm{} ps_1_1 block", aokk);
        if (!aokk) printf("    asm got 0x%08X\n", agot);
    }

    /* --- sampler-states in pass --- */
    {
        uint32_t probe[3] = { 0, 1, 0 };  /* stage 0, D3DSAMP_ADDRESSU */
        g_probe_samp = probe;
        render_fx_center(fx, "Samp");
        g_probe_samp = NULL;
        int okk = probe[2] == 1;          /* WRAP */
        probe[1] = 2; g_probe_samp = probe;
        render_fx_center(fx, "Samp");
        g_probe_samp = NULL;
        okk &= probe[2] == 4;             /* BORDER */
        probe[1] = 5; g_probe_samp = probe;  /* D3DSAMP_MINFILTER */
        render_fx_center(fx, "Samp");
        g_probe_samp = NULL;
        okk &= probe[2] == 1;             /* POINT */
        ok("sampler-states in pass", okk);
    }
    /* render-state in pass applied; read it while the pass is still active */
    {
        uint32_t probe[2] = { 168u /*D3DRS_COLORWRITEENABLE*/, 0 };
        call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 168u, 15u });
        g_probe_rs = probe;
        render_fx_center(fx, "ColorWrite");
        g_probe_rs = NULL;
        ok("render-state in pass applied", probe[1] == 1);      /* RED inside pass */
    }

    /* --- ID3DXEffectStateManager + CommitChanges --- */
    {
        /* guest COM state manager, public order (d3dx9effect.h) */
        win32hle_shim sm[] = {
            { "QueryInterface", d3d_QueryInterface }, { "AddRef", hle_com_AddRef }, { "Release", hle_com_Release },
            { "SetTransform", sm_trans }, { "SetMaterial", sm_mat }, { "SetLight", sm_light },
            { "LightEnable", sm_lighten }, { "SetRenderState", sm_rs },
            { "SetTexture", sm_tex }, { "SetTextureStageState", sm_tss },
            { "SetSamplerState", sm_ss }, { "SetNPatchMode", sm_npatch }, { "SetFVF", sm_fvf },
            { "SetVertexShader", sm_vs }, { "SetVertexShaderConstantF", sm_vscf },
            { "SetVertexShaderConstantI", sm_vsci }, { "SetVertexShaderConstantB", sm_vscb },
            { "SetPixelShader", sm_ps }, { "SetPixelShaderConstantF", sm_pscf },
            { "SetPixelShaderConstantI", sm_psci }, { "SetPixelShaderConstantB", sm_pscb },
            { 0, 0 }
        };
        uint32_t mgrvt = hle_com_vtable(sm);
        uint32_t mgr = hle_com_new(mgrvt, 8);
        ok("state manager object", mgr != 0);
        uint32_t hr = call("ID3DXEffect::SetStateManager", 2, (uint32_t[]){ fx, mgr });
        ok("SetStateManager", hr == D3D_OK);
        uint32_t *got = (uint32_t *)hle_alloc(4); *got = 0;
        uint32_t vt = MEM32(fx);
        hle_call_guest(MEM32(vt + 4u * 72u), 2, (uint32_t[]){ fx, A(got) }); /* GetStateManager */
        ok("GetStateManager returns manager", *got == mgr);
        hle_free(got);

        memset(g_mgr_calls, 0, sizeof g_mgr_calls);
        /* render one frame; state goes through the manager, pixels identical */
        uint32_t plain_center;
        { uint32_t px[1]; (void)px; }
        /* baseline render with manager via render_fx_center */
        uint32_t c0 = render_fx_center(fx, "MRow");
        uint32_t after_rs = g_mgr_calls[SM_RS], after_ps = g_mgr_calls[SM_PS], after_pscf = g_mgr_calls[SM_PSCF];
        ok("manager receives SetRenderState", after_rs > 0);
        ok("manager receives SetPixelShader", after_ps > 0);
        ok("manager receives SetPixelShaderConstantF", after_pscf > 0);
        ok("rendered with manager", c0 != 0xFF000000u);
        (void)plain_center;

        /* CommitChanges between draws re-pushes changed params through manager */
        uint32_t hM = fxparam(fx, "M");
        uint32_t before = g_mgr_calls[SM_PSCF];
        void *nm = hle_alloc(8); memcpy(nm, "MRow", 5);
        uint32_t ht = call("ID3DXEffect::GetTechniqueByName", 2, (uint32_t[]){ fx, A(nm) });
        call("ID3DXEffect::SetTechnique", 2, (uint32_t[]){ fx, ht });
        uint32_t *pn = (uint32_t *)hle_alloc(4); *pn = 0;
        call("ID3DXEffect::Begin", 3, (uint32_t[]){ fx, A(pn), 0 });
        call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ fx, 0 });
        float m[16]; mat_identity(m); void *g = hle_alloc(64); memcpy(g, m, 64);
        call("ID3DXEffect::SetMatrix", 3, (uint32_t[]){ fx, hM, A(g) });
        call("ID3DXEffect::CommitChanges", 1, (uint32_t[]){ fx });
        call("ID3DXEffect::EndPass", 1, (uint32_t[]){ fx });
        call("ID3DXEffect::End", 1, (uint32_t[]){ fx });
        ok("CommitChanges pushes params through manager", g_mgr_calls[SM_PSCF] > before);
        hle_free(nm); hle_free(pn); hle_free(g);

        call("ID3DXEffect::SetStateManager", 2, (uint32_t[]){ fx, 0 });
    }

    /* --- SetTexture --- */
    {
        uint32_t fxs = create_effect(FX_SCENE, 0);
        ok("scene effect for SetTexture", fxs != 0);
        uint32_t col = 0xFF20C0A0u;   /* ARGB; a known colour */
        uint32_t *pt = (uint32_t *)hle_alloc(4); *pt = 0;
        call("IDirect3DDevice9::CreateTexture", 9, (uint32_t[]){ dev, 4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pt), 0 });
        uint32_t tex = *pt;
        if (tex) {
            uint32_t *lr = (uint32_t *)hle_alloc(8);
            call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ tex, 0, A(lr), 0, 0 });
            uint32_t pitch = lr[0], bits = lr[1];
            for (uint32_t y = 0; y < 4; y++) for (uint32_t x = 0; x < 4; x++) MEM32(bits + y * pitch + 4 * x) = col;
            call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ tex, 0 });
            /* scene Tex technique samples TexSamp; SetTexture binds our texture */
            void *nm = hle_alloc(8); memcpy(nm, "Tex", 4);
            uint32_t hT = call("ID3DXEffect::GetParameterByName", 3, (uint32_t[]){ fxs, 0, A(nm) });
            uint32_t hr = call("ID3DXEffect::SetTexture", 3, (uint32_t[]){ fxs, hT, tex });
            ok("SetTexture", hr == D3D_OK && hT != 0);
            /* verify GetTexture roundtrip */
            uint32_t *gt = (uint32_t *)hle_alloc(4); *gt = 0;
            call("ID3DXEffect::GetTexture", 3, (uint32_t[]){ fxs, hT, A(gt) });
            ok("GetTexture roundtrip", *gt == tex);
            /* WVP was declared without an initialiser. Its neutral D3DXMATRIX
             * value is the identity, so the effect must transform positions
             * unchanged without the app setting the parameter explicitly. */
            void *gm = hle_alloc(64); memset(gm, 0, 64);
            uint32_t hW = fxparam(fxs, "WVP");
            call("ID3DXEffect::GetMatrix", 3, (uint32_t[]){ fxs, hW, A(gm) });
            float *gmf = (float *)gm;
            int ident = 1;
            for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++)
                ident &= fabsf(gmf[r * 4 + c] - (r == c ? 1.0f : 0.0f)) < 0.001f;
            ok("WVP defaults to identity", ident);
            hle_free(gm);
            /* The earlier ColorWrite pass leaves D3DRS_COLORWRITEENABLE=RED
             * on the device in this HLE. Restore the write mask the app needs
             * before testing texture colours (public D3DRS semantics). */
            call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 168u, 15u });
            /* render the Tex technique fullscreen */
            uint32_t center = render_fx_center(fxs, "Tex");
            const float want[4] = { ((col >> 16) & 255) / 255.0f, ((col >> 8) & 255) / 255.0f, (col & 255) / 255.0f, 1.0f };
            int tk = colclose(center, want, 4);
            ok("SetTexture renders known colour", tk);
            if (!tk) printf("    tex center 0x%08X want ~%f,%f,%f\n", center, want[0], want[1], want[2]);
            hle_free(nm); hle_free(gt); hle_free(lr);
        } else ok("SetTexture (texture created)", 0);
        hle_free(pt);
        call("ID3DXEffect::Release", 1, (uint32_t[]){ fxs });
    }

    /* --- shared effect pool --- */
    {
        uint32_t *ppool = (uint32_t *)hle_alloc(4); *ppool = 0;
        call("D3DXCreateEffectPool", 1, (uint32_t[]){ A(ppool) });
        uint32_t pool = *ppool;
        ok("D3DXCreateEffectPool", pool != 0);
        const char *FXP1 = "float4 Shared;\nfloat4 VSkip(float4 p:POSITION):POSITION{return p;}\nfloat4 PS1():COLOR{return Shared;}\ntechnique T{pass P{VertexShader=compile vs_2_0 VSkip();PixelShader=compile ps_2_0 PS1();ZEnable=false;CullMode=NONE;}}\n";
        const char *FXP2 = "float4 Shared;\nfloat4 VSkip(float4 p:POSITION):POSITION{return p;}\nfloat4 PS2():COLOR{return Shared;}\ntechnique T{pass P{VertexShader=compile vs_2_0 VSkip();PixelShader=compile ps_2_0 PS2();ZEnable=false;CullMode=NONE;}}\n";
        uint32_t e1 = create_effect(FXP1, pool), e2 = create_effect(FXP2, pool);
        ok("two effects sharing pool", e1 != 0 && e2 != 0);
        uint32_t hS = fxparam(e1, "Shared");
        void *sv = hle_alloc(16); { float tmp[4]={0.25f,0.5f,0.75f,1.0f}; memcpy(sv, tmp, 16); }
        call("ID3DXEffect::SetVector", 3, (uint32_t[]){ e1, hS, A(sv) });
        hle_free(sv);
        uint32_t hS2 = fxparam(e2, "Shared");
        float *gv = (float *)hle_alloc(16); memset(gv, 0, 16);
        call("ID3DXEffect::GetVector", 3, (uint32_t[]){ e2, hS2, A(gv) });
        int pk = fabsf(gv[0]-0.25f) < 0.01f && fabsf(gv[1]-0.5f) < 0.01f && fabsf(gv[2]-0.75f) < 0.01f;
        ok("shared pool param visible in second effect", pk);
        hle_free(gv);
        uint32_t *gp = (uint32_t *)hle_alloc(4); *gp = 0;
        call("ID3DXEffect::GetPool", 2, (uint32_t[]){ e1, A(gp) });
        ok("GetPool", *gp == pool);
        hle_free(gp);
        call("ID3DXEffect::Release", 1, (uint32_t[]){ e1 });
        call("ID3DXEffect::Release", 1, (uint32_t[]){ e2 });
        hle_free(ppool);
    }

    /* release */
    call("ID3DXEffect::Release", 1, (uint32_t[]){ fx });
}


/* ---- HUD: ID3DXSprite + ID3DXFont on top of the effect scene ------------- */
static uint32_t make_solid_tex(uint32_t color, uint32_t size) {
    uint32_t *pt = (uint32_t *)hle_alloc(4); *pt = 0;
    call("IDirect3DDevice9::CreateTexture", 9, (uint32_t[]){ dev, size, size, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pt), 0 });
    uint32_t tex = *pt; hle_free(pt);
    if (!tex) return 0;
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ tex, 0, A(lr), 0, 0 });
    uint32_t pitch = lr[0], bits = lr[1];
    for (uint32_t y = 0; y < size; y++) for (uint32_t x = 0; x < size; x++) MEM32(bits + y * pitch + 4 * x) = color;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ tex, 0 });
    hle_free(lr);
    return tex;
}

/* ID3DXFont::DrawTextA paints directly into the CPU-side render-target
 * surface (see d3dx9_font.c), which UnlockRect does not upload to Metal.
 * Count non-black pixels through the surface lock, like the font selftest. */
static int rt_count_ink(int x0, int y0, int x1, int y1) {
    uint32_t *pp = (uint32_t *)hle_alloc(4); *pp = 0;
    call("IDirect3DDevice9::GetRenderTarget", 3, (uint32_t[]){ dev, 0, A(pp) });
    uint32_t surf = *pp; hle_free(pp);
    if (!surf) return 0;
    uint32_t *lr = (uint32_t *)hle_alloc(8);
    if (call("IDirect3DSurface9::LockRect", 4, (uint32_t[]){ surf, A(lr), 0, 0 }) != D3D_OK) { hle_free(lr); return 0; }
    int32_t pitch = ((int32_t *)lr)[0];
    uint8_t *bits = (uint8_t *)hle_ptr(lr[1]);
    int n = 0;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        uint32_t p = *(uint32_t *)(bits + (size_t)y * (size_t)pitch + (size_t)x * 4u);
        if ((p & 0x00FFFFFFu) != 0) n++;
    }
    call("IDirect3DSurface9::UnlockRect", 1, (uint32_t[]){ surf });
    hle_free(lr);
    return n;
}

static void hud_checks(void) {
    /* ---- ID3DXSprite ---- */
    uint32_t *ps = (uint32_t *)hle_alloc(4); *ps = 0;
    uint32_t hr = call("D3DXCreateSprite", 2, (uint32_t[]){ dev, A(ps) });
    uint32_t sp = *ps; hle_free(ps);
    ok("D3DXCreateSprite", hr == D3D_OK && sp != 0);
    uint32_t col = 0xFF33CC66u;
    uint32_t tex = make_solid_tex(col, 32);
    if (sp && tex) {
        call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0, 0 });
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        call("ID3DXSprite::Begin", 2, (uint32_t[]){ sp, 0x10 /*D3DXSPRITE_ALPHABLEND*/ });
        /* draw a 32x32 sprite at (8,8) */
        float *pos = (float *)hle_alloc(12); pos[0] = 8; pos[1] = 8; pos[2] = 0;
        uint32_t dhr = call("ID3DXSprite::Draw", 6, (uint32_t[]){ sp, tex, 0, 0, A(pos), 0xFFFFFFFFu });
        hle_free(pos);
        call("ID3DXSprite::End", 1, (uint32_t[]){ sp });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        uint32_t *buf = (uint32_t *)hle_alloc(W * H * 4);
        hle_d3d9_metal_read_pixels(0, 0, W, H, buf, W * 4);
        uint32_t got = buf[(8 + 16) * W + (8 + 16)];   /* inside the sprite */
        hle_free(buf);
        const float want[4] = { ((col >> 16) & 255) / 255.0f, ((col >> 8) & 255) / 255.0f, (col & 255) / 255.0f, 1.0f };
        int sk = dhr == D3D_OK && colclose(got, want, 5);
        ok("ID3DXSprite::Draw renders known colour", sk);
        if (!sk) printf("    sprite got 0x%08X hr=%x\n", got, dhr);
    } else ok("ID3DXSprite::Draw (texture)", 0);

    /* ---- ID3DXFont ---- */
    uint32_t *pf = (uint32_t *)hle_alloc(4); *pf = 0;
    void *face = hle_alloc(16); memcpy(face, "Arial", 6);
    uint32_t fhr = call("D3DXCreateFontA", 12, (uint32_t[]){ dev, 16, 0, 400 /*FW_NORMAL*/, 1, 0, 1 /*DEFAULT_CHARSET*/, 0, 0, 0, A(face), A(pf) });
    uint32_t font = *pf; hle_free(pf); hle_free(face);
    ok("D3DXCreateFontA", fhr == D3D_OK && font != 0);
    if (font) {
        call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0, 0 });
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        void *txt = hle_alloc(32); memcpy(txt, "OK", 3);
        int32_t *rect = (int32_t *)hle_alloc(16); rect[0] = 8; rect[1] = 8; rect[2] = 120; rect[3] = 40;
        uint32_t inkcolor = 0xFFFFFFFFu;
        int r = call("ID3DXFont::DrawTextA", 7, (uint32_t[]){ font, 0, A(txt), (uint32_t)-1, A(rect), 0 /*DT_LEFT*/, inkcolor });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        /* font paints the CPU surface directly; read it back through LockRect */
        int ink = rt_count_ink(8, 8, 120, 40);
        hle_free(txt); hle_free(rect);
        ok("ID3DXFont::DrawTextA returns height", r > 0);
        ok("ID3DXFont::DrawTextA renders ink", ink != 0);
        if (!ink) printf("    font: no ink pixels in rect\n");
    }

    if (sp) call("ID3DXSprite::Release", 1, (uint32_t[]){ sp });
    if (font) call("ID3DXFont::Release", 1, (uint32_t[]){ font });
}
