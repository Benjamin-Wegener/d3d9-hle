/*
 * test_d3d9_shader_sm3.c - Standalone D3D9 tests for Shader Model 3.0 features
 * on real Metal backend with direct pixel readback.
 *
 * Exercises the SM 3.0 features that are really translated and tested here:
 * 1. vFace front-facing vs back-facing identification
 * 2. vPos screen-space coordinate evaluation
 * 3. loop with aL relative constant index c[aL + n]
 * 4. predicates: SETP plus a predicated MOV
 * 5. breakc inside a loop
 * Features not covered by this file (e.g. texldl, texldd, dsx/dsy) are listed
 * in berichte/shader-sm3.md and are NOT claimed as tested here.
 */
#include "test_d3d9_common.h"

#define W 32
#define H 32

#define REG(t, n)  ((((uint32_t)(t) & 7u) << 28u) | ((((uint32_t)(t) >> 3u) & 3u) << 11u) | (uint32_t)(n))
#define DST(t, n)  (0x80000000u | REG(t, n) | (0xFu << 16u))
#define SRC(t, n)  (REG(t, n) | (0xE4u << 16u))
#define SRC_SWZ(t, n, swz) (REG(t, n) | (((uint32_t)(swz) & 0xFFu) << 16u))
#define END        0x0000FFFFu
#define DEFI(i, count, start, step) (0x00000030u | (5u << 24u)), REG(7, (i)), (count), (start), (step), 0u
#define DEFB(b, val) (0x0000002Fu | (2u << 24u)), REG(14, (b)), (val)
#define PRED_X     SRC_SWZ(19, 0, 0x00u)
#define PRED_Y     SRC_SWZ(19, 0, 0x55u)
/* D3DSPSM_NOT (0x0D) is the boolean negation for a predicate register;
 * numeric NEG (1) would be a float negate and would not invert a bool4. */
#define PRED_NEG_X (SRC_SWZ(19, 0, 0x00u) | (13u << 24u))
#define SM3_CMP_GT 1u
#define SM3_CMP_EQ 2u
#define SM3_CMP_GE 3u
#define SM3_CMP_LT 4u
#define SM3_CMP_NE 5u
#define SM3_CMP_LE 6u

static void set_c(uint32_t dev, uint32_t reg, float x) {
    float v[4] = { x, x, x, x };
    void *g = G_copy(v, sizeof v);
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
         (uint32_t[]){ dev, reg, A(g), 1 });
}
static uint32_t full_pixel(uint32_t dev) {
    uint32_t p = 0;
    ok("Metal readback", hle_d3d9_metal_read_pixels(16, 16, 1, 1, &p, 4) == 0);
    return p;
}
static uint32_t pixel(uint32_t dev) { return full_pixel(dev) & 0x00FF0000u; }
static void expect_pixel(uint32_t dev, const char *what, float value) {
    uint32_t want = 0xFF000000u | ((uint32_t)(value * 255.0f + 0.5f) << 16);
    uint32_t got = (full_pixel(dev) >> 16) & 0xFFu;  /* the test constant fills RGB alike */
    uint32_t exp = (want >> 16) & 0xFFu;
    ok(what, got == exp);
    if (got != exp) printf("    got 0x%02X, want 0x%02X\n", got, exp);
}

static uint32_t make_ps(uint32_t dev, const char *name, const uint32_t *tokens, size_t count) {
    uint32_t *guest = (uint32_t *)hle_alloc((uint32_t)(count * sizeof(uint32_t)));
    memcpy(guest, tokens, count * sizeof(uint32_t));
    uint32_t *out = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("IDirect3DDevice9::CreatePixelShader", 3, (uint32_t[]){ dev, A(guest), A(out) });
    ok(name, hr == D3D_OK && *out);
    return *out;
}

static uint32_t make_vs(uint32_t dev, const char *name, const uint32_t *tokens, size_t count) {
    uint32_t *guest = (uint32_t *)hle_alloc((uint32_t)(count * sizeof(uint32_t)));
    memcpy(guest, tokens, count * sizeof(uint32_t));
    uint32_t *out = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("IDirect3DDevice9::CreateVertexShader", 3, (uint32_t[]){ dev, A(guest), A(out) });
    ok(name, hr == D3D_OK && *out);
    return *out;
}

static void draw(uint32_t dev) {
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
}

/* Quiet pixel readback for VS flow tests (no extra ok() line). */
static uint32_t pixel_quiet(void) {
    uint32_t p = 0;
    if (hle_d3d9_metal_read_pixels(16, 16, 1, 1, &p, 4) != 0) return 0xFFDEADBEu;
    return p;
}
static void set_vc(uint32_t dev, uint32_t reg, float x, float y, float z, float w) {
    float v[4] = { x, y, z, w };
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4,
         (uint32_t[]){ dev, reg, A(G_copy(v, sizeof v)), 1 });
}
static void set_vc1(uint32_t dev, uint32_t reg, float x) { set_vc(dev, reg, x, x, x, x); }
static void set_vb(uint32_t dev, uint32_t reg, uint32_t b) {
    uint32_t v[4] = { b, 0, 0, 0 };
    call("IDirect3DDevice9::SetVertexShaderConstantB", 4,
         (uint32_t[]){ dev, reg, A(G_copy(v, sizeof v)), 1 });
}
/* VS flow tests: PS is fixed white, VS chooses v0 (white) or c2 (black). */
static void vs_expect(uint32_t dev, const char *name, const uint32_t *t, size_t n,
                      int on) {
    uint32_t vs = make_vs(dev, name, t, n);
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs });
    clear(dev, 0xFF000000u, 1, 1.0f);
    draw(dev);
    uint32_t p = pixel_quiet();
    int pass = on ? (p == 0xFFFFFFFFu) : (p == 0xFF000000u);
    ok(name, pass);
    if (!pass) printf("    got 0x%08X, want %s\n", p, on ? "white" : "black");
}
static void vs_on(uint32_t dev, const char *name, const uint32_t *t, size_t n) {
    vs_expect(dev, name, t, n, 1);
}
static void vs_off(uint32_t dev, const char *name, const uint32_t *t, size_t n) {
    vs_expect(dev, name, t, n, 0);
}

int main(void) {
    uint32_t dev = make_device();
    if (!dev) return 1;

    /* Common passthrough VS: mov oPos, v0 */
    uint32_t vs_tokens[] = {
        0xFFFE0300u,                  /* vs_3_0 */
        0x02000001u, DST(4, 0), SRC(1, 0),  /* mov oPos, v0 */
        END
    };
    uint32_t vs_passthrough = make_vs(dev, "CreateVertexShader(vs_3_0 mov oPos, v0)", vs_tokens, sizeof(vs_tokens)/sizeof(vs_tokens[0]));
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs_passthrough });

    /* Vertex declaration: POSITION0 float4 */
    uint8_t *e = (uint8_t *)hle_alloc(sizeof(D3DVERTEXELEMENT9) * 2);
    memset(e, 0, sizeof(D3DVERTEXELEMENT9) * 2);
    ((uint16_t *)e)[0] = 0;    /* Stream */
    ((uint16_t *)e)[1] = 0;    /* Offset */
    e[4] = 3;                  /* Type = D3DDECLTYPE_FLOAT4 */
    e[5] = 0;                  /* Method */
    e[6] = 0;                  /* Usage = D3DDECLUSAGE_POSITION */
    e[7] = 0;                  /* UsageIndex */
    ((uint16_t *)(e + 8))[0] = 0xFF; /* Stream */
    e[8 + 4] = 17;             /* Type = D3DDECLTYPE_UNUSED */
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(e), A(pDecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pDecl });

    /* Vertex buffer for fullscreen quad: 2 triangles */
    const float quad[6][2] = { { -1, 1 }, { 1, 1 }, { -1, -1 },
                               { -1, -1 }, { 1, 1 }, { 1, -1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int v = 0; v < 6; v++) {
        float *q = verts + v * 16 * 4;
        q[0] = quad[v][0]; q[1] = quad[v][1]; q[2] = 0.5f; q[3] = 1.0f;
    }
    uint32_t bytes = (uint32_t)(sizeof(float) * 6 * 16 * 4);
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7,
         (uint32_t[]){ dev, bytes, 0, 0, 1, A(pVB), 0 });
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), verts, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pVB, 0, bytes / 6 });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0 });

    uint32_t pixels[W * H];

    /* Test 1: vFace in PS:
     * mov r0, vFace
     * cmp oC0, r0, c0 (green if vFace >= 0), c1 (red if vFace < 0)
     */
    {
        uint32_t ps_vface_tokens[] = {
            0xFFFF0300u,                  /* ps_3_0 */
            0x04000058u, DST(8, 0),       /* cmp oC0, ... */
            SRC(17, 1),                   /* vFace (MISCTYPE 1) */
            SRC(2, 0),                    /* c0 */
            SRC(2, 1),                    /* c1 */
            END
        };
        uint32_t ps_vface = make_ps(dev, "CreatePixelShader(vFace test)", ps_vface_tokens, sizeof(ps_vface_tokens)/sizeof(ps_vface_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps_vface });
        float green[4] = { 0, 1, 0, 1 }, red[4] = { 1, 0, 0, 1 };
        void *g_green = G_copy(green, sizeof green), *g_red = G_copy(red, sizeof red);
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(g_green), 1 });
        /* c0: green, c1: red. D3D9 cmp: src0 >= 0 ? src1 : src2. So green is at src1 (c0), red is at src2 (c1) */
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(g_green), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 1, A(g_red), 1 });

        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback vFace", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
        /* In D3D9, ARGB8888 in memory on little-endian is BGRA bytes: B=0, G=0xFF, R=0, A=0xFF -> 0xFF00FF00 */
        ok("vFace front facing is green", pixels[16 * W + 16] == 0xFF00FF00u);
        if (pixels[16 * W + 16] != 0xFF00FF00u) printf("    got 0x%08X\n", pixels[16 * W + 16]);
    }

    /* Test 2: vPos in PS:
     * vPos gives screen pixel coordinates.
     * At (16, 16), vPos.x is ~16.5.
     * slt r0, c0 (10.0), vPos -> r0 is 1.0 when 10.0 < vPos.x
     * sub r0, r0, c3 (0.5) -> when r0==1 (vPos > 10), r0.x becomes 0.5 (>=0 -> c1/blue).
     * cmp oC0, r0.xxxx, c1 (blue), c2 (black)
     */
    {
        uint32_t ps_vpos_tokens[] = {
            0xFFFF0300u,
            0x0300000Cu, DST(0, 0), SRC(2, 0), SRC(17, 0), /* slt r0, c0 (10.0), vPos */
            0x03000003u, DST(0, 0), SRC(0, 0), SRC(2, 3), /* sub r0, r0, c3 (0.5) */
            0x04000058u, DST(8, 0), SRC_SWZ(0, 0, 0x00u), SRC(2, 1), SRC(2, 2), /* cmp oC0, r0.xxxx, c1, c2 */
            END
        };
        uint32_t ps_vpos = make_ps(dev, "CreatePixelShader(vPos test)", ps_vpos_tokens, sizeof(ps_vpos_tokens)/sizeof(ps_vpos_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps_vpos });
        float threshold[4] = { 10.0f, 10.0f, 10.0f, 10.0f };
        float blue[4] = { 0, 0, 1, 1 }, black[4] = { 0, 0, 0, 1 };
        float half[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
        void *g_th = G_copy(threshold, sizeof threshold);
        void *g_blue = G_copy(blue, sizeof blue);
        void *g_black = G_copy(black, sizeof black);
        void *g_half = G_copy(half, sizeof half);
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(g_th), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 1, A(g_blue), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 2, A(g_black), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 3, A(g_half), 1 });

        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback vPos", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
        /* Pixel (16, 16) has vPos.x > 10, so blue (ARGB: 0xFF0000FF) */
        ok("vPos at (16,16) > threshold is blue", pixels[16 * W + 16] == 0xFF0000FFu);
        if (pixels[16 * W + 16] != 0xFF0000FFu) printf("    got 0x%08X\n", pixels[16 * W + 16]);
        /* Pixel (5, 5) has vPos.x <= 10, so black */
        ok("vPos at (5,5) <= threshold is black", pixels[5 * W + 5] == 0xFF000000u);
        if (pixels[5 * W + 5] != 0xFF000000u) printf("    got 0x%08X\n", pixels[5 * W + 5]);
    }

    /* Test 3: loop with aL relative constant index c[aL + 1] in PS */
    {
        uint32_t ps_loop_tokens[] = {
            0xFFFF0300u,
            /* defi i0, 3, 0, 1, 0 */
            0x00000030u | (5u << 24u), REG(7, 0), 3, 0, 1, 0,
            /* mov r0, c4 (0,0,0,0) */
            0x02000001u, DST(0, 0), SRC(2, 4),
            /* loop aL, i0 */
            0x0200001Bu, REG(15, 0), SRC(7, 0),
            /* add r0, r0, c[aL + 1] */
            0x04000002u, DST(0, 0), SRC(0, 0), (SRC(2, 1) | (1u << 13u)), REG(15, 0),
            /* endloop */
            0x0000001Du,
            /* mov oC0, r0 */
            0x02000001u, DST(8, 0), SRC(0, 0),
            END
        };
        uint32_t ps_loop = make_ps(dev, "CreatePixelShader(loop aL rel c[aL+1])", ps_loop_tokens, sizeof(ps_loop_tokens)/sizeof(ps_loop_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps_loop });
        float zero[4] = { 0, 0, 0, 0 };
        float c1[4] = { 0.2f, 0.0f, 0.0f, 0.2f };
        float c2[4] = { 0.3f, 0.0f, 0.0f, 0.3f };
        float c3[4] = { 0.5f, 0.0f, 0.0f, 0.5f };
        void *g_zero = G_copy(zero, sizeof zero);
        void *g_c1 = G_copy(c1, sizeof c1);
        void *g_c2 = G_copy(c2, sizeof c2);
        void *g_c3 = G_copy(c3, sizeof c3);
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 4, A(g_zero), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 1, A(g_c1), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 2, A(g_c2), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 3, A(g_c3), 1 });

        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback loop aL", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
        /* Accumulated red = 0.2 + 0.3 + 0.5 = 1.0, alpha = 1.0 -> 0xFFFF0000 (red) */
        ok("loop aL relative addressing accumulated red", (pixels[16 * W + 16] & 0x00FF0000u) == 0x00FF0000u);
    }

    /* Test 4: SETP p0 (c0.x >= c1.x) followed by a predicated MOV.
     * p0 is true, so green must overwrite the earlier red. A translator that
     * ignores SETP or the predicate leaves red. */
    {
        uint32_t ps_setp_tokens[] = {
            0xFFFF0300u,
            0x02000001u, DST(0, 0), SRC(2, 3),                 /* mov r0, c3 = red */
            0x0303005Eu, DST(19, 0), SRC(2, 0), SRC(2, 1),     /* setp p0, c0 >= c1 */
            0x13000001u, DST(0, 0), SRC_SWZ(19, 0, 0x00u), SRC(2, 2), /* if p0: mov r0, c2 = green */
            0x02000001u, DST(8, 0), SRC(0, 0),                 /* mov oC0, r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(SETP + predicated mov)",
                              ps_setp_tokens, sizeof(ps_setp_tokens)/sizeof(ps_setp_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float c0[4] = { 1.0f, 0, 0, 0 }, c1[4] = { 0.5f, 0, 0, 0 };
        float green[4] = { 0, 1, 0, 1 }, red[4] = { 1, 0, 0, 1 };
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 0, A(G_copy(c0, sizeof c0)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 1, A(G_copy(c1, sizeof c1)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 2, A(G_copy(green, sizeof green)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 3, A(G_copy(red, sizeof red)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback SETP", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        ok("SETP predicate moved green", pixels[16*W+16] == 0xFF00FF00u);
        if (pixels[16*W+16] != 0xFF00FF00u) printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* Test 5: breakc inside loop. count=4, add 0.25 per iteration, break when
     * r0.x >= 0.6 -> three iterations -> 0.75 -> red byte 0xBF. Without breakc
     * four iterations would give 1.0 (0xFF). */
    {
        uint32_t ps_breakc_tokens[] = {
            0xFFFF0300u,
            0x00000030u | (5u << 24u), REG(7, 0), 4, 0, 1, 0,  /* defi i0, 4, 0, 1, 0 */
            0x02000001u, DST(0, 0), SRC(2, 4),                 /* mov r0, c4 = 0 */
            0x0200001Bu, REG(15, 0), SRC(7, 0),                /* loop aL, i0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),      /* add r0, r0, c5 = 0.25 */
            0x0203002Du, SRC(0, 0), SRC(2, 6),                 /* breakc ge r0.x, c6.x=0.6 */
            0x0000001Du,                                       /* endloop */
            0x02000001u, DST(8, 0), SRC(0, 0),                 /* mov oC0, r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(breakc in loop)",
                              ps_breakc_tokens, sizeof(ps_breakc_tokens)/sizeof(ps_breakc_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float zero[4] = { 0, 0, 0, 0 }, step[4] = { 0.25f, 0, 0, 1 };
        float limit[4] = { 0.6f, 0, 0, 0 };
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 4, A(G_copy(zero, sizeof zero)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 5, A(G_copy(step, sizeof step)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 6, A(G_copy(limit, sizeof limit)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback breakc", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        uint32_t got = pixels[16*W+16] & 0x00FF0000u;
        ok("breakc stopped after 3 iterations (0xBF0000)", got == 0x00BF0000u);
        if (got != 0x00BF0000u) printf("    got 0x%08X\n", got);
    }

    /* Test 6: if/else/endif dynamic branch. c0.x = 1, so green is selected. */
    {
        uint32_t ps_if_tokens[] = {
            0xFFFF0300u,
            0x01000028u, SRC(2, 0),                            /* if c0.x */
            0x02000001u, DST(0, 0), SRC(2, 2),                 /*   mov r0, c2 green */
            0x0000002Au,                                       /* else */
            0x02000001u, DST(0, 0), SRC(2, 3),                 /*   mov r0, c3 red */
            0x0000002Bu,                                       /* endif */
            0x02000001u, DST(8, 0), SRC(0, 0),                 /* mov oC0, r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(if/else)",
                              ps_if_tokens, sizeof(ps_if_tokens)/sizeof(ps_if_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float cond[4] = { 1, 0, 0, 0 }, green[4] = { 0, 1, 0, 1 }, red[4] = { 1, 0, 0, 1 };
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 0, A(G_copy(cond, sizeof cond)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 2, A(G_copy(green, sizeof green)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 3, A(G_copy(red, sizeof red)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback if/else", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        ok("if branch selected green", pixels[16*W+16] == 0xFF00FF00u);
        if (pixels[16*W+16] != 0xFF00FF00u) printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* Test 7: rep/endrep. i0.x = 3, add 0.3 each pass -> 0.9 -> red 0xE6. */
    {
        uint32_t ps_rep_tokens[] = {
            0xFFFF0300u,
            0x00000030u | (5u << 24u), REG(7, 0), 3, 0, 0, 0, /* defi i0, 3, 0, 0, 0 */
            0x02000001u, DST(0, 0), SRC(2, 4),                 /* mov r0, c4 = 0 */
            0x01000026u, SRC(7, 0),                            /* rep i0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),      /* add r0, r0, c5 = 0.3 */
            0x00000027u,                                       /* endrep */
            0x02000001u, DST(8, 0), SRC(0, 0),                 /* mov oC0, r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(rep)",
                              ps_rep_tokens, sizeof(ps_rep_tokens)/sizeof(ps_rep_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float zero[4] = { 0, 0, 0, 0 }, step[4] = { 0.3f, 0, 0, 1 };
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 4, A(G_copy(zero, sizeof zero)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 5, A(G_copy(step, sizeof step)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback rep", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        ok("rep ran three passes (0xE60000)",
           (pixels[16*W+16] & 0x00FF0000u) == 0x00E60000u);
        if ((pixels[16*W+16] & 0x00FF0000u) != 0x00E60000u)
            printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* Test 8: defb b0 + if b0. Unabhaengig: b0=TRUE -> gruener Zweig. */
    {
        uint32_t ps_tokens[] = {
            0xFFFF0300u,
            0x0200002Fu, REG(14, 0), 1u,                         /* defb b0, TRUE */
            0x01000028u, SRC(14, 0),                             /* if b0 */
            0x02000001u, DST(0, 0), SRC(2, 2),                  /*   mov r0, c2 green */
            0x0000002Au,                                        /* else */
            0x02000001u, DST(0, 0), SRC(2, 3),                  /*   mov r0, c3 red */
            0x0000002Bu,                                        /* endif */
            0x02000001u, DST(8, 0), SRC(0, 0),                  /* mov oC0, r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(defb+if b0)", ps_tokens, sizeof(ps_tokens)/sizeof(ps_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float green[4] = { 0, 1, 0, 1 }, red[4] = { 1, 0, 0, 1 };
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 2, A(G_copy(green, sizeof green)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 3, A(G_copy(red, sizeof red)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback defb/if b0", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        ok("defb b0 selected green", pixels[16*W+16] == 0xFF00FF00u);
        if (pixels[16*W+16] != 0xFF00FF00u) printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* Test 9: ifc_ge c0.x, c1.x. c0=1, c1=0.5 -> true -> green. */
    {
        uint32_t ps_tokens[] = {
            0xFFFF0300u,
            0x02030029u, SRC(2, 0), SRC(2, 1),                  /* ifc_ge c0, c1 */
            0x02000001u, DST(0, 0), SRC(2, 2),                  /*   mov r0, c2 green */
            0x0000002Au,                                        /* else */
            0x02000001u, DST(0, 0), SRC(2, 3),                  /*   mov r0, c3 red */
            0x0000002Bu,                                        /* endif */
            0x02000001u, DST(8, 0), SRC(0, 0),                  /* mov oC0, r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(ifc_ge)", ps_tokens, sizeof(ps_tokens)/sizeof(ps_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float c0[4]={1,0,0,0}, c1[4]={0.5f,0,0,0}, green[4]={0,1,0,1}, red[4]={1,0,0,1};
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(G_copy(c0,sizeof c0)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 1, A(G_copy(c1,sizeof c1)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 2, A(G_copy(green,sizeof green)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 3, A(G_copy(red,sizeof red)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback ifc_ge", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        ok("ifc_ge selected green", pixels[16*W+16] == 0xFF00FF00u);
        if (pixels[16*W+16] != 0xFF00FF00u) printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* Test 10: breakp p0.x inside loop. setp makes p0 true when r0.x >= 0.5.
     * 4 iterations, add 0.25, breakp -> 2 iterations give 0.5 but break at >=0.5
     * happens after add: iter1 add->0.25, setp false; iter2 add->0.5, setp true, breakp.
     * Result 0.5 -> 0x7F/0x80 depending rounding. We expect 0.5. */
    {
        uint32_t ps_tokens[] = {
            0xFFFF0300u,
            0x00000030u | (5u << 24u), REG(7, 0), 4, 0, 1, 0,   /* defi i0,4,0,1,0 */
            0x02000001u, DST(0, 0), SRC(2, 4),                   /* mov r0, c4=0 */
            0x0200001Bu, REG(15, 0), SRC(7, 0),                  /* loop aL,i0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),        /* add r0,r0,c5=0.25 */
            0x0303005Eu, DST(19, 0), SRC(0, 0), SRC(2, 6),       /* setp_ge p0, r0, c6=0.5 */
            0x01000060u, SRC(19, 0),                             /* breakp p0 */
            0x0000001Du,                                         /* endloop */
            0x02000001u, DST(8, 0), SRC(0, 0),                   /* mov oC0,r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(breakp)", ps_tokens, sizeof(ps_tokens)/sizeof(ps_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float zero[4]={0,0,0,1}, step[4]={0.25f,0,0,1}, limit[4]={0.5f,0,0,0};
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 4, A(G_copy(zero,sizeof zero)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 5, A(G_copy(step,sizeof step)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 6, A(G_copy(limit,sizeof limit)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback breakp", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        uint32_t r = (pixels[16*W+16] >> 16) & 0xFFu;
        ok("breakp stopped at 0.5 (0x7F/0x80)", r == 0x7Fu || r == 0x80u);
        if (!(r == 0x7Fu || r == 0x80u)) printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* Test 11: sincos (SM3 PS form, 1 src). sincos r0, c0.x -> r0.x=cos, r0.y=sin.
     * c0.x=0 => cos=1. Unabhaengig: oC0.rgb=r0.xxx=(1,1,1), oC0.a=1 -> weiss. */
    {
        uint32_t ps_tokens[] = {
            0xFFFF0300u,
            0x02000025u, (0x80000000u | REG(0, 0) | (0x3u << 16u)), SRC_SWZ(2, 0, 0x00u), /* sincos r0.xy, c0.x */
            0x02000001u, (0x80000000u | REG(0, 0) | (0x4u << 16u)), SRC_SWZ(2, 1, 0xAAu), /* mov r0.z, c1.z */
            0x02000001u, (0x80000000u | REG(0, 0) | (0x8u << 16u)), SRC_SWZ(2, 1, 0xFFu), /* mov r0.w, c1.w */
            0x02000001u, (0x80000000u | REG(8, 0) | (0x7u << 16u)), SRC_SWZ(0, 0, 0x00u), /* mov oC0.xyz, r0.xxx */
            0x02000001u, (0x80000000u | REG(8, 0) | (0x8u << 16u)), SRC_SWZ(2, 1, 0xFFu), /* mov oC0.w, c1.w */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(sincos)", ps_tokens, sizeof(ps_tokens)/sizeof(ps_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float c0[4]={0.0f,0,0,0}; /* angle 0 */
        float c1[4]={0.0f,0,0,1}; /* w=1 */
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(G_copy(c0,sizeof c0)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 1, A(G_copy(c1,sizeof c1)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback sincos", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        ok("sincos(0) cos=1 gives white", pixels[16*W+16] == 0xFFFFFFFFu);
        if (pixels[16*W+16] != 0xFFFFFFFFu) printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* Test 12: dp2add. r0 = dp2add(c0.xy, c1.xy, c2.x) = 0.5*0.4 + 0.2*0.5 + 0.5 = 0.8 */
    {
        uint32_t ps_tokens[] = {
            0xFFFF0300u,
            0x0400005Au, DST(0, 0), SRC(2, 0), SRC(2, 1), SRC(2, 2), /* dp2add r0,c0,c1,c2 */
            0x02000001u, DST(8, 0), SRC(0, 0),                   /* mov oC0, r0 */
            END
        };
        uint32_t ps = make_ps(dev, "CreatePixelShader(dp2add)", ps_tokens, sizeof(ps_tokens)/sizeof(ps_tokens[0]));
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float c0[4]={0.5f,0.2f,0,0}, c1[4]={0.4f,0.5f,0,0}, c2[4]={0.5f,0,0,1};
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(G_copy(c0,sizeof c0)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 1, A(G_copy(c1,sizeof c1)), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 2, A(G_copy(c2,sizeof c2)), 1 });
        clear(dev, 0xFF000000u, 1, 1.0f);
        draw(dev);
        ok("Metal readback dp2add", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W*4) == 0);
        uint32_t rr = (pixels[16*W+16] >> 16) & 0xFFu;
        ok("dp2add gives ~0.8 (0xCC/0xCD)", rr == 0xCCu || rr == 0xCDu);
        if (!(rr == 0xCCu || rr == 0xCDu)) printf("    got 0x%08X\n", pixels[16*W+16]);
    }

    /* --- Flusssteuerung: alle Vergleiche, Aufrufe, Praedikate, Verschachtelung ---
     * Sollwerte kommen aus der oeffentlichen D3D9-Semantik (Vergleichsergebnis
     * und Anzahl der Schleifendurchlaeufe), nicht aus dem Uebersetzer. */
    {
        struct { uint32_t mode; float limit, step, want; const char *name; } bc[] = {
            { SM3_CMP_GT, 0.45f, 0.2f, 0.6f, "breakc_gt" },
            { SM3_CMP_EQ, 0.60f, 0.2f, 0.6f, "breakc_eq" },
            { SM3_CMP_GE, 0.50f, 0.2f, 0.6f, "breakc_ge" },
            { SM3_CMP_LT, 0.30f, 0.2f, 0.2f, "breakc_lt" },
            { SM3_CMP_NE, 0.20f, 0.2f, 0.4f, "breakc_ne" },
            { SM3_CMP_LE, 0.40f, 0.2f, 0.2f, "breakc_le" },  /* 0.2 <= 0.4 -> sofort */
        };
        for (size_t i = 0; i < sizeof bc / sizeof bc[0]; i++) {
            uint32_t t[] = {
                0xFFFF0300u, DEFI(0, 4, 0, 1),
                0x02000001u, DST(0, 0), SRC(2, 4),
                0x0200001Bu, REG(15, 0), SRC(7, 0),
                0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
                0x0200002Du | (bc[i].mode << 16), SRC(0, 0), SRC(2, 6),
                0x0000001Du,
                0x02000001u, DST(8, 0), SRC(0, 0), END
            };
            set_c(dev, 4, 0.0f); set_c(dev, 5, bc[i].step); set_c(dev, 6, bc[i].limit);
            uint32_t ps = make_ps(dev, bc[i].name, t, sizeof t / sizeof t[0]);
            call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
            clear(dev, 0xFF000000u, 1, 1.0f);
            draw(dev);
            expect_pixel(dev, bc[i].name, bc[i].want);
        }
    }
    {
        struct { uint32_t mode; uint32_t green; const char *name; } ic[] = {
            { SM3_CMP_GT, 0, "ifc_gt" }, { SM3_CMP_EQ, 1, "ifc_eq" },
            { SM3_CMP_GE, 1, "ifc_ge" }, { SM3_CMP_LT, 0, "ifc_lt" },
            { SM3_CMP_NE, 0, "ifc_ne" }, { SM3_CMP_LE, 1, "ifc_le" },
        };
        float green[4] = { 0, 1, 0, 1 }, red[4] = { 1, 0, 0, 1 };
        void *g = G_copy(green, sizeof green), *r = G_copy(red, sizeof red);
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 2, A(g), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 3, A(r), 1 });
        for (size_t i = 0; i < sizeof ic / sizeof ic[0]; i++) {
            uint32_t t[] = {
                0xFFFF0300u,
                0x02000029u | (ic[i].mode << 16), SRC(2, 0), SRC(2, 1),
                0x02000001u, DST(0, 0), SRC(2, 2),
                0x0000002Au,
                0x02000001u, DST(0, 0), SRC(2, 3),
                0x0000002Bu,
                0x02000001u, DST(8, 0), SRC(0, 0), END
            };
            set_c(dev, 0, 0.5f); set_c(dev, 1, 0.5f);   /* equal: GT/LT/NE false */
            uint32_t ps = make_ps(dev, ic[i].name, t, sizeof t / sizeof t[0]);
            call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
            clear(dev, 0xFF000000u, 1, 1.0f);
            draw(dev);
            ok(ic[i].name, pixel(dev) == (ic[i].green ? 0u : 0x00FF0000u));
        }
    }
    {
        /* Plain break inside ifc: r0 reaches 0.6 after three 0.2 additions. */
        uint32_t t[] = {
            0xFFFF0300u, DEFI(0, 4, 0, 1),
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x0200001Bu, REG(15, 0), SRC(7, 0),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x02000029u | (SM3_CMP_GE << 16), SRC(0, 0), SRC(2, 6),
            0x0000002Cu, 0x0000002Bu, 0x0000001Du,
            0x02000001u, DST(8, 0), SRC(0, 0), END
        };
        set_c(dev, 4, 0.0f); set_c(dev, 5, 0.2f); set_c(dev, 6, 0.5f);
        uint32_t ps = make_ps(dev, "break inside ifc", t, sizeof t / sizeof t[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        expect_pixel(dev, "break stops after 3 iterations", 0.6f);
    }
    {
        /* call/label/ret: add 0.2 in the subroutine, 0.3 in main -> 0.5. */
        uint32_t t[] = {
            0xFFFF0300u,
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x01000019u, SRC(18, 0),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x02000001u, DST(8, 0), SRC(0, 0),
            0x0000001Cu,
            0x0100001Eu, SRC(18, 0),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 6),
            0x0000001Cu, END
        };
        set_c(dev, 4, 0.0f); set_c(dev, 5, 0.3f); set_c(dev, 6, 0.2f);
        uint32_t ps = make_ps(dev, "call/label/ret", t, sizeof t / sizeof t[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        expect_pixel(dev, "call executed the subroutine", 0.5f);
    }
    {
        /* callnz: c0.x = 1 calls (0.5), c0.x = 0 skips (0.3). */
        uint32_t t[] = {
            0xFFFF0300u,
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x0200001Au, SRC(18, 0), SRC(2, 0),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x02000001u, DST(8, 0), SRC(0, 0),
            0x0000001Cu,
            0x0100001Eu, SRC(18, 0),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 6),
            0x0000001Cu, END
        };
        set_c(dev, 4, 0.0f); set_c(dev, 5, 0.3f); set_c(dev, 6, 0.2f);
        uint32_t ps = make_ps(dev, "callnz/label/ret", t, sizeof t / sizeof t[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        set_c(dev, 0, 1.0f); clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        expect_pixel(dev, "callnz with true condition", 0.5f);
        set_c(dev, 0, 0.0f); clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        expect_pixel(dev, "callnz with false condition skips", 0.3f);
    }
    {
        /* SETP with predicate source in IF, plus negation and .y component. */
        float green[4] = { 0, 1, 0, 1 }, red[4] = { 1, 0, 0, 1 };
        void *g = G_copy(green, sizeof green), *r = G_copy(red, sizeof red);
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 2, A(g), 1 });
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 3, A(r), 1 });
        set_c(dev, 0, 1.0f); set_c(dev, 1, 0.5f);
        uint32_t t_if[] = {
            0xFFFF0300u,
            0x0303005Eu, DST(19, 0), SRC(2, 0), SRC(2, 1),
            0x01000028u, PRED_X,
            0x02000001u, DST(0, 0), SRC(2, 2),
            0x0000002Au,
            0x02000001u, DST(0, 0), SRC(2, 3),
            0x0000002Bu,
            0x02000001u, DST(8, 0), SRC(0, 0), END
        };
        uint32_t ps = make_ps(dev, "if pred p0.x", t_if, sizeof t_if / sizeof t_if[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        ok("if p0.x selects the green branch", full_pixel(dev) == 0xFF00FF00u);

        /* Negated predicate masks the true condition: red must remain. */
        uint32_t t_neg[] = {
            0xFFFF0300u,
            0x0303005Eu, DST(19, 0), SRC(2, 0), SRC(2, 1),
            0x01000028u, PRED_NEG_X,
            0x02000001u, DST(0, 0), SRC(2, 3),
            0x0000002Au,
            0x02000001u, DST(0, 0), SRC(2, 2),
            0x0000002Bu,
            0x02000001u, DST(8, 0), SRC(0, 0), END
        };
        ps = make_ps(dev, "predicate negation", t_neg, sizeof t_neg / sizeof t_neg[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev); draw(dev);
        ok("negated p0.x selects the else branch", full_pixel(dev) == 0xFF00FF00u);

        /* SETP writing p0.y and a .y-predicated mov. */
        uint32_t t_mask[] = {
            0xFFFF0300u,
            0x0303005Eu, (0x80000000u | REG(19, 0) | (2u << 16u)), SRC(2, 0), SRC(2, 1),
            0x01000028u, PRED_Y,
            0x02000001u, DST(0, 0), SRC(2, 2),
            0x0000002Au,
            0x02000001u, DST(0, 0), SRC(2, 3),
            0x0000002Bu,
            0x02000001u, DST(8, 0), SRC(0, 0), END
        };
        ps = make_ps(dev, "predicate .y mask", t_mask, sizeof t_mask / sizeof t_mask[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        ok("p0.y predicate moves green", full_pixel(dev) == 0xFF00FF00u);
    }
    {
        /* Nesting: loop(2) with an inner rep(3) -> six 0.1 additions. */
        uint32_t t[] = {
            0xFFFF0300u, DEFI(0, 2, 0, 1), DEFI(1, 3, 0, 1),
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x0200001Bu, REG(15, 0), SRC(7, 0),
            0x01000026u, SRC(7, 1),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x00000027u, 0x0000001Du,
            0x02000001u, DST(8, 0), SRC(0, 0), END
        };
        set_c(dev, 4, 0.0f); set_c(dev, 5, 0.1f);
        uint32_t ps = make_ps(dev, "loop+rep nested", t, sizeof t / sizeof t[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        expect_pixel(dev, "nested loop+rep ran 6 times", 0.6f);
    }

    /* ==================== VS flow control ====================
     * PS is fixed white; VS flow control decides whether the fullscreen quad
     * is placed at v0 (white pixel) or at an off-screen constant c2 (black).
     * Expected values come from public D3D9 semantics, not from the shader. */
    {
        uint32_t pt[] = { 0xFFFF0300u, 0x02000001u, DST(8, 0), SRC(2, 0), END };
        uint32_t ps = make_ps(dev, "CreatePixelShader(white for VS flow)",
                              pt, sizeof pt / sizeof pt[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        float white[4] = { 1, 1, 1, 1 };
        call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
             (uint32_t[]){ dev, 0, A(G_copy(white, sizeof white)), 1 });
        set_vc(dev, 2, -10.0f, -10.0f, 0.5f, 1.0f);
    }

    /* VS if b0 (host constant) and defb b0. */
    {
        uint32_t t[] = {
            0xFFFE0300u,
            0x01000028u, SRC(14, 0),            /* if b0 */
            0x02000001u, DST(4, 0), SRC(1, 0),  /*   mov oPos, v0 */
            0x0000002Au,                        /* else */
            0x02000001u, DST(4, 0), SRC(2, 2),  /*   mov oPos, c2 offscreen */
            0x0000002Bu,                        /* endif */
            0x0000001Cu, END                    /* ret */
        };
        set_vb(dev, 0, 1); vs_on(dev, "VS if b0 TRUE -> onscreen", t, sizeof t / sizeof t[0]);
        set_vb(dev, 0, 0); vs_off(dev, "VS if b0 FALSE -> offscreen", t, sizeof t / sizeof t[0]);
        uint32_t d[] = {
            0xFFFE0300u, DEFB(0, 1),            /* defb b0, TRUE */
            0x01000028u, SRC(14, 0),
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu, END
        };
        vs_on(dev, "VS defb b0 TRUE -> onscreen", d, sizeof d / sizeof d[0]);
    }

    /* VS ifc all six comparisons at c0 == c1 == 0.5. */
    {
        struct { uint32_t mode; int on; const char *name; } ic[] = {
            { SM3_CMP_GT, 0, "VS ifc_gt" }, { SM3_CMP_EQ, 1, "VS ifc_eq" },
            { SM3_CMP_GE, 1, "VS ifc_ge" }, { SM3_CMP_LT, 0, "VS ifc_lt" },
            { SM3_CMP_NE, 0, "VS ifc_ne" }, { SM3_CMP_LE, 1, "VS ifc_le" },
        };
        set_vc1(dev, 0, 0.5f); set_vc1(dev, 1, 0.5f);
        for (size_t i = 0; i < sizeof ic / sizeof ic[0]; i++) {
            uint32_t t[] = {
                0xFFFE0300u,
                0x02000029u | (ic[i].mode << 16u), SRC(2, 0), SRC(2, 1),
                0x02000001u, DST(4, 0), SRC(1, 0),
                0x0000002Au,
                0x02000001u, DST(4, 0), SRC(2, 2),
                0x0000002Bu, 0x0000001Cu, END
            };
            if (ic[i].on) vs_on(dev, ic[i].name, t, sizeof t / sizeof t[0]);
            else          vs_off(dev, ic[i].name, t, sizeof t / sizeof t[0]);
        }
    }

    /* VS loop aL with relative constant c[aL+5]: 0.1+0.2+0.3 = 0.6. */
    {
        uint32_t t[] = {
            0xFFFE0300u, DEFI(0, 3, 0, 1),
            0x02000001u, DST(0, 0), SRC(2, 4),                 /* mov r0, c4 = 0 */
            0x0200001Bu, REG(15, 0), SRC(7, 0),                /* loop aL, i0 */
            0x04000002u, DST(0, 0), SRC(0, 0),
                (SRC(2, 5) | (1u << 13u)), REG(15, 0),         /* add r0, r0, c[aL+5] */
            0x0000001Du,                                       /* endloop */
            0x02000029u | (SM3_CMP_EQ << 16u), SRC(0, 0), SRC(2, 8), /* ifc_eq r0, c8 */
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu, END
        };
        set_vc1(dev, 4, 0.0f);
        set_vc1(dev, 5, 0.1f); set_vc1(dev, 6, 0.2f); set_vc1(dev, 7, 0.3f);
        set_vc1(dev, 8, 0.6f);
        vs_on(dev, "VS loop aL rel c[aL+5] = 0.6", t, sizeof t / sizeof t[0]);
    }

    /* VS rep/endrep: four 0.25 additions = 1.0. */
    {
        uint32_t t[] = {
            0xFFFE0300u, DEFI(0, 4, 0, 0),
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x01000026u, SRC(7, 0),                            /* rep i0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x00000027u,                                       /* endrep */
            0x02000029u | (SM3_CMP_EQ << 16u), SRC(0, 0), SRC(2, 6),
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu, END
        };
        set_vc1(dev, 4, 0.0f); set_vc1(dev, 5, 0.25f); set_vc1(dev, 6, 1.0f);
        vs_on(dev, "VS rep 4x0.25 = 1.0", t, sizeof t / sizeof t[0]);
    }

    /* VS breakc all six comparisons. */
    {
        struct { uint32_t mode; float limit, step, want; const char *name; } bc[] = {
            { SM3_CMP_GT, 0.45f, 0.2f, 0.6f, "VS breakc_gt" },
            { SM3_CMP_EQ, 0.60f, 0.2f, 0.6f, "VS breakc_eq" },
            { SM3_CMP_GE, 0.50f, 0.2f, 0.6f, "VS breakc_ge" },
            { SM3_CMP_LT, 0.30f, 0.2f, 0.2f, "VS breakc_lt" },
            { SM3_CMP_NE, 0.20f, 0.2f, 0.4f, "VS breakc_ne" },
            { SM3_CMP_LE, 0.40f, 0.2f, 0.2f, "VS breakc_le" },
        };
        for (size_t i = 0; i < sizeof bc / sizeof bc[0]; i++) {
            uint32_t t[] = {
                0xFFFE0300u, DEFI(0, 4, 0, 1),
                0x02000001u, DST(0, 0), SRC(2, 4),
                0x0200001Bu, REG(15, 0), SRC(7, 0),
                0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
                0x0200002Du | (bc[i].mode << 16u), SRC(0, 0), SRC(2, 6),
                0x0000001Du,
                0x02000029u | (SM3_CMP_EQ << 16u), SRC(0, 0), SRC(2, 7),
                0x02000001u, DST(4, 0), SRC(1, 0),
                0x0000002Au,
                0x02000001u, DST(4, 0), SRC(2, 2),
                0x0000002Bu, 0x0000001Cu, END
            };
            set_vc1(dev, 4, 0.0f);
            set_vc1(dev, 5, bc[i].step);
            set_vc1(dev, 6, bc[i].limit);
            set_vc1(dev, 7, bc[i].want);
            vs_on(dev, bc[i].name, t, sizeof t / sizeof t[0]);
        }
    }

    /* VS breakp: setp_ge p0 after each 0.25; break at 0.5. */
    {
        uint32_t t[] = {
            0xFFFE0300u, DEFI(0, 4, 0, 1),
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x0200001Bu, REG(15, 0), SRC(7, 0),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x0303005Eu, DST(19, 0), SRC(0, 0), SRC(2, 6), /* setp_ge p0 */
            0x01000060u, SRC(19, 0),                       /* breakp p0 */
            0x0000001Du,
            0x02000029u | (SM3_CMP_EQ << 16u), SRC(0, 0), SRC(2, 7),
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu, END
        };
        set_vc1(dev, 4, 0.0f); set_vc1(dev, 5, 0.25f);
        set_vc1(dev, 6, 0.5f); set_vc1(dev, 7, 0.5f);
        vs_on(dev, "VS breakp at 0.5", t, sizeof t / sizeof t[0]);
    }

    /* VS call/label/ret: subroutine adds 0.2, main adds 0.3 -> 0.5. */
    {
        uint32_t t[] = {
            0xFFFE0300u,
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x01000019u, SRC(18, 0),                           /* call l0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x02000029u | (SM3_CMP_EQ << 16u), SRC(0, 0), SRC(2, 6),
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu,                          /* ret */
            0x0100001Eu, SRC(18, 0),                           /* label l0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 7),
            0x0000001Cu, END
        };
        set_vc1(dev, 4, 0.0f); set_vc1(dev, 5, 0.3f);
        set_vc1(dev, 6, 0.5f); set_vc1(dev, 7, 0.2f);
        vs_on(dev, "VS call/label/ret = 0.5", t, sizeof t / sizeof t[0]);
    }

    /* VS callnz/label/ret: c0=1 calls (0.2), c0=0 skips (0.0). */
    {
        uint32_t t[] = {
            0xFFFE0300u,
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x0200001Au, SRC(18, 0), SRC(2, 0),                /* callnz l0, c0.x */
            0x02000029u | (SM3_CMP_EQ << 16u), SRC(0, 0), SRC(2, 1),
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu,
            0x0100001Eu, SRC(18, 0),                           /* label l0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x0000001Cu, END
        };
        set_vc1(dev, 4, 0.0f); set_vc1(dev, 5, 0.2f);
        set_vc1(dev, 0, 1.0f); set_vc1(dev, 1, 0.2f);
        vs_on(dev, "VS callnz true -> 0.2", t, sizeof t / sizeof t[0]);
        set_vc1(dev, 0, 0.0f); set_vc1(dev, 1, 0.0f);
        vs_on(dev, "VS callnz false -> 0.0", t, sizeof t / sizeof t[0]);
    }

    /* VS setp + predicate if: x, negation and .y component. */
    {
        set_vc1(dev, 0, 1.0f); set_vc1(dev, 1, 0.5f);
        uint32_t t_if[] = {
            0xFFFE0300u,
            0x0303005Eu, DST(19, 0), SRC(2, 0), SRC(2, 1),
            0x01000028u, PRED_X,
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu, END
        };
        vs_on(dev, "VS setp + if p0.x", t_if, sizeof t_if / sizeof t_if[0]);

        uint32_t t_neg[] = {
            0xFFFE0300u,
            0x0303005Eu, DST(19, 0), SRC(2, 0), SRC(2, 1),
            0x01000028u, PRED_NEG_X,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Bu, 0x0000001Cu, END
        };
        vs_on(dev, "VS predicate negation !p0.x", t_neg, sizeof t_neg / sizeof t_neg[0]);

        uint32_t t_y[] = {
            0xFFFE0300u,
            0x0303005Eu, (0x80000000u | REG(19, 0) | (2u << 16u)), SRC(2, 0), SRC(2, 1),
            0x01000028u, PRED_Y,
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu, END
        };
        vs_on(dev, "VS predicate .y mask", t_y, sizeof t_y / sizeof t_y[0]);
    }

    /* Documented nesting depth: loop/rep nesting 4, call nesting 4
     * (public D3D9 SM3 Flow Control Nesting Limits). */
    {
        /* PS: four nested loops, 2^4 * 0.0625 = 1.0 -> red 0xFF. */
        uint32_t t[] = {
            0xFFFF0300u, DEFI(0, 2, 0, 1), DEFI(1, 2, 0, 1),
            DEFI(2, 2, 0, 1), DEFI(3, 2, 0, 1),
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x0200001Bu, REG(15, 0), SRC(7, 0),
            0x0200001Bu, REG(15, 1), SRC(7, 1),
            0x0200001Bu, REG(15, 2), SRC(7, 2),
            0x0200001Bu, REG(15, 3), SRC(7, 3),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x0000001Du, 0x0000001Du, 0x0000001Du, 0x0000001Du,
            0x02000001u, DST(8, 0), SRC(0, 0), END
        };
        set_c(dev, 4, 0.0f); set_c(dev, 5, 0.0625f);
        uint32_t ps = make_ps(dev, "CreatePixelShader(loop nest depth 4)",
                              t, sizeof t / sizeof t[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        expect_pixel(dev, "PS loop nesting depth 4 -> 1.0", 1.0f);

        /* PS: four nested calls, each adds 0.25 -> 1.0 -> red 0xFF. */
        uint32_t c[] = {
            0xFFFF0300u,
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x01000019u, SRC(18, 0),                          /* call l0 */
            0x02000001u, DST(8, 0), SRC(0, 0),
            0x0000001Cu,
            0x0100001Eu, SRC(18, 0),                          /* label l0 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x01000019u, SRC(18, 1),                          /* call l1 */
            0x0000001Cu,
            0x0100001Eu, SRC(18, 1),                          /* label l1 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x01000019u, SRC(18, 2),                          /* call l2 */
            0x0000001Cu,
            0x0100001Eu, SRC(18, 2),                          /* label l2 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x01000019u, SRC(18, 3),                          /* call l3 */
            0x0000001Cu,
            0x0100001Eu, SRC(18, 3),                          /* label l3 */
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x0000001Cu, END
        };
        set_c(dev, 4, 0.0f); set_c(dev, 5, 0.25f);
        ps = make_ps(dev, "CreatePixelShader(call nest depth 4)",
                     c, sizeof c / sizeof c[0]);
        call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
        clear(dev, 0xFF000000u, 1, 1.0f); draw(dev);
        expect_pixel(dev, "PS call nesting depth 4 -> 1.0", 1.0f);

        /* VS: four nested loops, 2^4 * 0.0625 = 1.0 -> on-screen. */
        uint32_t vt[] = {
            0xFFFE0300u, DEFI(0, 2, 0, 1), DEFI(1, 2, 0, 1),
            DEFI(2, 2, 0, 1), DEFI(3, 2, 0, 1),
            0x02000001u, DST(0, 0), SRC(2, 4),
            0x0200001Bu, REG(15, 0), SRC(7, 0),
            0x0200001Bu, REG(15, 1), SRC(7, 1),
            0x0200001Bu, REG(15, 2), SRC(7, 2),
            0x0200001Bu, REG(15, 3), SRC(7, 3),
            0x03000002u, DST(0, 0), SRC(0, 0), SRC(2, 5),
            0x0000001Du, 0x0000001Du, 0x0000001Du, 0x0000001Du,
            0x02000029u | (SM3_CMP_EQ << 16u), SRC(0, 0), SRC(2, 6),
            0x02000001u, DST(4, 0), SRC(1, 0),
            0x0000002Au,
            0x02000001u, DST(4, 0), SRC(2, 2),
            0x0000002Bu, 0x0000001Cu, END
        };
        set_vc1(dev, 4, 0.0f); set_vc1(dev, 5, 0.0625f); set_vc1(dev, 6, 1.0f);
        vs_on(dev, "VS loop nesting depth 4 -> 1.0", vt, sizeof vt / sizeof vt[0]);
    }

    printf(fails == 0 ? "test_d3d9_shader_sm3: OK\n" : "test_d3d9_shader_sm3: FAILED\n");
    return fails != 0;
}
