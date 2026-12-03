/* SM3 arithmetic pixel tests on real Metal. Every case uses constants with
 * exact binary fractions, so the expected framebuffer colour is computed from
 * public D3D9 semantics (and never from the translator's MSL). Every program
 * first checks that d3d9_translate_shader_to_msl() succeeded; a silent
 * translator failure leaves the clear colour and is reported as FAIL. */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3d9_shader.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static uint32_t dev;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)
#define W 32
#define H 32
#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DST(t,n) (0x80000000u|REG(t,n)|(0xFu<<16u))
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))
#define OP(o,n) (((uint32_t)(n)<<24u)|(uint32_t)(o))
#define DEF(n,r,g,b,a) OP(0x51u,5), REG(2,n), F(r), F(g), F(b), F(a)
#define OUT_R0 OP(1u,2), DST(8,0), SRC(0,0)
#define END 0x0000FFFFu

static uint32_t F(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void *G_copy_local(const void *s, size_t n) { void *p = hle_alloc((uint32_t)n); memcpy(p, s, n); return p; }
static void setc(uint32_t reg, float a, float b, float c, float d) {
    float v[4] = { a, b, c, d };
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
         (uint32_t[]){ dev, reg, A(G_copy_local(v, 16)), 1u });
}

static uint32_t ps_forward;

/* VS cases: forward oT9 through the PS as v9 (the same path the other SM3
 * tests use), with the same translation-success guard. */
static void run_vs(const char *name, const uint32_t *t, unsigned n, uint32_t want) {
    char msl[32768], err[256], msg[160];
    snprintf(msg, sizeof msg, "%s (VS translated)", name);
    if (d3d9_translate_shader_to_msl(t, n, 0, msl, sizeof msl, err, sizeof err) != 0) {
        ok(msg, 0); printf("    %s\n", err); return;
    }
    ok(msg, 1);
    uint32_t *g = (uint32_t *)hle_alloc(n * 4); memcpy(g, t, n * 4);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    snprintf(msg, sizeof msg, "%s (VS)", name);
    if (call("IDirect3DDevice9::CreateVertexShader", 3,
             (uint32_t[]){ dev, A(g), A(p) }) != 0u || !*p) { ok(msg, 0); return; }
    ok(msg, 1);
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, *p });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps_forward });
    uint32_t z; float one = 1.0f; memcpy(&z, &one, 4);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    uint32_t got = 0; hle_d3d9_metal_read_pixels(8, 8, 1, 1, &got, 4);
    ok(name, got == want);
    if (got != want) printf("    got 0x%08X want 0x%08X\n", got, want);
}

static void run(const char *name, const uint32_t *t, unsigned n, uint32_t want) {
    char msl[32768], err[256], msg[160];
    snprintf(msg, sizeof msg, "%s (translated)", name);
    if (d3d9_translate_shader_to_msl(t, n, 1, msl, sizeof msl, err, sizeof err) != 0) {
        ok(msg, 0);
        printf("    %s\n", err);
        return;
    }
    ok(msg, 1);
    uint32_t *g = (uint32_t *)hle_alloc(n * 4);
    memcpy(g, t, n * 4);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    snprintf(msg, sizeof msg, "%s (shader)", name);
    if (call("IDirect3DDevice9::CreatePixelShader", 3,
             (uint32_t[]){ dev, A(g), A(p) }) != 0u || !*p) { ok(msg, 0); return; }
    ok(msg, 1);
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, *p });
    uint32_t z; float one = 1.0f; memcpy(&z, &one, 4);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    uint32_t got = 0;
    hle_d3d9_metal_read_pixels(8, 8, 1, 1, &got, 4);
    ok(name, got == want);
    if (got != want) printf("    got 0x%08X want 0x%08X\n", got, want);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                      A(pp), A(pd) }) == 0u && *pd);
    if (!*pd) return 1;
    dev = *pd;

    /* oPos/oC0-only VS: no interpolants needed for these PS cases. */
    uint32_t vs[] = { 0xFFFE0300u, OP(1u,2), DST(4,0), SRC(1,0), END };
    uint32_t *gv = (uint32_t *)hle_alloc(sizeof vs); memcpy(gv, vs, sizeof vs);
    uint32_t *pv = (uint32_t *)hle_alloc(4); *pv = 0;
    call("IDirect3DDevice9::CreateVertexShader", 3, (uint32_t[]){ dev, A(gv), A(pv) });
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, *pv });
    uint8_t *decl = (uint8_t *)hle_alloc(11 * 8);
    memset(decl, 0, 11 * 8);
    for (unsigned i = 0; i < 10; i++) {
        uint8_t *e = decl + i * 8;
        ((uint16_t *)e)[1] = (uint16_t)(i * 16);
        e[4] = 3; e[6] = (uint8_t)(i < 8 ? 0 : 5);
    }
    uint8_t *de = decl + 10 * 8;
    ((uint16_t *)de)[0] = 0xFF; de[4] = 17;
    uint32_t *pdecl = (uint32_t *)hle_alloc(4);
    ok("CreateVertexDeclaration", call("IDirect3DDevice9::CreateVertexDeclaration", 3,
       (uint32_t[]){ dev, A(decl), A(pdecl) }) == 0u && *pdecl);
    ok("SetVertexDeclaration", call("IDirect3DDevice9::SetVertexDeclaration", 2,
       (uint32_t[]){ dev, *pdecl }) == 0u);
    const float quad[6][2] = { {-1,1},{1,1},{-1,-1},{-1,-1},{1,1},{1,-1} };
    const uint32_t stride = 256;
    uint32_t bytes = 6 * stride;
    uint32_t *pvb = (uint32_t *)hle_alloc(4); *pvb = 0;
    ok("CreateVertexBuffer", call("IDirect3DDevice9::CreateVertexBuffer", 7,
       (uint32_t[]){ dev, bytes, 0, 0, 1, A(pvb), 0 }) == 0u && *pvb);
    uint32_t *plock = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pvb, 0, bytes, A(plock), 0 });
    float *verts = (float *)hle_ptr(*plock);
    memset(verts, 0, bytes);
    for (unsigned i = 0; i < 6; i++) {
        float *q = verts + i * 64;
        q[0] = quad[i][0]; q[1] = quad[i][1]; q[2] = 0.5f; q[3] = 1.0f;
    }
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pvb });
    ok("SetStreamSource", call("IDirect3DDevice9::SetStreamSource", 5,
       (uint32_t[]){ dev, 0, *pvb, 0, stride }) == 0u);

    /* Pixel shader forwarding v9 for the VS-only cases. */
    uint32_t fwd[] = { 0xFFFF0300u, OP(1u,2), DST(8,0), SRC(1,9), END };
    uint32_t *pf = (uint32_t *)hle_alloc(sizeof fwd); memcpy(pf, fwd, sizeof fwd);
    uint32_t *pfo = (uint32_t *)hle_alloc(4); *pfo = 0;
    ok("forward PS", call("IDirect3DDevice9::CreatePixelShader", 3,
       (uint32_t[]){ dev, A(pf), A(pfo) }) == 0u && *pfo);
    ps_forward = *pfo;

    /* add: 0.25 + 0.5 = 0.75 in every component. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.25f,0.25f,0.25f,0.25f), DEF(1,0.5f,0.5f,0.5f,0.5f),
                       OP(2u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("add", t, sizeof t / 4, 0xBFBFBFBFu); }
    /* sub: 1.0 - 0.25 = 0.75. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,1,1,1,1), DEF(1,0.25f,0.25f,0.25f,0.25f),
                       OP(3u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("sub", t, sizeof t / 4, 0xBFBFBFBFu); }
    /* mul: 0.5 * 0.5 = 0.25. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.5f,0.5f,0.5f,0.5f), DEF(1,0.5f,0.5f,0.5f,0.5f),
                       OP(5u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("mul", t, sizeof t / 4, 0x40404040u); }
    /* mad: 0.5*0.5 + 0.5 = 0.75. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.5f,0.5f,0.5f,0.5f), DEF(1,0.5f,0.5f,0.5f,0.5f), DEF(2,0.5f,0.5f,0.5f,0),
                       OP(4u,4), DST(0,0), SRC(2,0), SRC(2,1), SRC(2,2), OUT_R0, END };
      run("mad", t, sizeof t / 4, 0x40BFBFBFu); }
    /* dp3: dot((0.25,0.25,0.25),(1,1,1)) = 0.75. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.25f,0.25f,0.25f,0.25f), DEF(1,1,1,1,1),
                       OP(8u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("dp3", t, sizeof t / 4, 0xBFBFBFBFu); }
    /* dp4: 4 * 0.25 = 1.0. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.25f,0.25f,0.25f,0.25f), DEF(1,1,1,1,1),
                       OP(9u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("dp4", t, sizeof t / 4, 0xFFFFFFFFu); }
    /* dp2add: 0.25 + 0.5*0.5 + 0.5*0.5 = 0.75. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.5f,0.5f,0.5f,0.5f), DEF(1,0.5f,0.5f,0.5f,0.5f), DEF(2,0.25f,0.25f,0.25f,0.25f),
                       OP(0x5Au,4), DST(0,0), SRC(2,0), SRC(2,1), SRC(2,2), OUT_R0, END };
      run("dp2add", t, sizeof t / 4, 0xBFBFBFBFu); }
    /* rcp(4) = 0.25. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,4,4,4,4), OP(6u,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("rcp", t, sizeof t / 4, 0x40404040u); }
    /* rsq(4) = 0.5. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,4,4,4,4), OP(7u,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("rsq", t, sizeof t / 4, 0x80808080u); }
    /* exp/expP use .w: exp2(-1) = 0.5. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0,0,0,-1), OP(0xEu,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("exp", t, sizeof t / 4, 0x80808080u); }
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0,0,0,-1), OP(0x4Eu,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("expp", t, sizeof t / 4, 0x80808080u); }
    /* log2(sqrt(2)) = 0.5. */
    { float sq = 1.41421356f;
      uint32_t t[] = { 0xFFFF0300u, DEF(0,sq,sq,sq,sq), OP(0xFu,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("log", t, sizeof t / 4, 0x7F7F7F7Fu); }
    { float sq = 1.41421356f;
      uint32_t t[] = { 0xFFFF0300u, DEF(0,sq,sq,sq,sq), OP(0x4Fu,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("logp", t, sizeof t / 4, 0x7F7F7F7Fu); }
    /* pow(0.5, 2) = 0.25. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.5f,0.5f,0.5f,0.5f), DEF(1,2,2,2,2),
                       OP(0x20u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("pow", t, sizeof t / 4, 0x40404040u); }
    /* min with zero: min(0, 0.5) = 0, then +0.5 keeps the pixel non-black. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0,0,0,0), DEF(1,0.5f,0.5f,0.5f,0.5f), DEF(2,0.5f,0.5f,0.5f,0.5f),
                       OP(0xAu,3), DST(0,0), SRC(2,0), SRC(2,1),
                       OP(2u,3), DST(0,0), SRC(0,0), SRC(2,2), OUT_R0, END };
      run("min zero", t, sizeof t / 4, 0x80808080u); }
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.25f,0.25f,0.25f,0.25f), DEF(1,0.5f,0.5f,0.5f,0.5f),
                       OP(0xBu,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("max zero", t, sizeof t / 4, 0x80808080u); }
    /* slt/sge: true -> 1.0 (white). */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.25f,0.25f,0.25f,0.25f), DEF(1,0.5f,0.5f,0.5f,0.5f),
                       OP(0xCu,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("slt", t, sizeof t / 4, 0xFFFFFFFFu); }
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.5f,0.5f,0.5f,0.5f), DEF(1,0.25f,0.25f,0.25f,0.25f),
                       OP(0xDu,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("sge", t, sizeof t / 4, 0xFFFFFFFFu); }
    /* sgn is a vertex-shader instruction in SM3; ps_3_0 must reject it with
     * a log instead of inventing a result (public opcode table). */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,-0.75f,-0.75f,-0.75f,-0.75f),
                       OP(0x22u,2), DST(0,0), SRC(2,0), OUT_R0, END };
      char msl[32768], err[256];
      ok("sgn rejected in ps_3_0",
         d3d9_translate_shader_to_msl(t, sizeof t / 4, 1, msl, sizeof msl, err, sizeof err) != 0 &&
         strstr(err, "not supported") != NULL); }
    /* abs(-0.5) = 0.5. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,-0.5f,-0.5f,-0.5f,-0.5f), OP(0x23u,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("abs", t, sizeof t / 4, 0x80808080u); }
    /* frc(1.75) = 0.75. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,1.75f,1.75f,1.75f,1.75f), OP(0x13u,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("frc", t, sizeof t / 4, 0xBFBFBFBFu); }
    /* lrp: mix(0.5, 1.0, 0.5) = 0.75. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0.5f,0.5f,0.5f,0.5f), DEF(1,1,1,1,1), DEF(2,0.5f,0.5f,0.5f,0.5f),
                       OP(0x12u,4), DST(0,0), SRC(2,0), SRC(2,1), SRC(2,2), OUT_R0, END };
      run("lrp", t, sizeof t / 4, 0xBFBFBFBFu); }
    /* cmp: sign 1 -> src1 0.75. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,1,1,1,1), DEF(1,0.75f,0.75f,0.75f,0.75f), DEF(2,0.25f,0.25f,0.25f,0.25f),
                       OP(0x58u,4), DST(0,0), SRC(2,0), SRC(2,1), SRC(2,2), OUT_R0, END };
      run("cmp", t, sizeof t / 4, 0xBFBFBFBFu); }
    /* cnd is a Shader Model 1.x instruction; ps_3_0 must reject it honestly
     * instead of emitting an invented implementation (public opcode table). */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,1,1,1,1), DEF(1,0.75f,0.75f,0.75f,0.75f), DEF(2,0.25f,0.25f,0.25f,0.25f),
                       OP(0x50u,4), DST(0,0), SRC(2,0), SRC(2,1), SRC(2,2), OUT_R0, END };
      char msl[32768], err[256];
      ok("cnd rejected in ps_3_0",
         d3d9_translate_shader_to_msl(t, sizeof t / 4, 1, msl, sizeof msl, err, sizeof err) != 0 &&
         strstr(err, "not supported") != NULL); }
    /* crs: cross((1,0,0),(0,1,0)) = (0,0,1). */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,1,0,0,1), DEF(1,0,1,0,1), OP(0x21u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("crs", t, sizeof t / 4, 0x000000FFu); }
    /* nrm: normalize((0,2,0)) = (0,1,0). */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0,2,0,1), OP(0x24u,2), DST(0,0), SRC(2,0), OUT_R0, END };
      run("nrm", t, sizeof t / 4, 0xFF00FF00u); }
    /* sincos .x at 0 -> cos(0) = 1. */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0,0,0,1), OP(0x25u,2), (0x80000000u|REG(0,0)|(1u<<16u)), SRC(2,0), OUT_R0, END };
      run("sincos", t, sizeof t / 4, 0x00FF0000u); }
    /* lit: (1, 0.5, 0, 0.25^2) = (1, 0.5, 0, 0.0625). */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0,0.5f,0.25f,2), OP(0x10u,2), DST(0,0), SRC(2,0), OUT_R0, END };
      char msl[32768], err[256];
      ok("lit rejected in ps_3_0",
         d3d9_translate_shader_to_msl(t, sizeof t / 4, 1, msl, sizeof msl, err, sizeof err) != 0 &&
         strstr(err, "not supported") != NULL); }
    /* dst: (1, 0.5*1, 0.75, 1). */
    { uint32_t t[] = { 0xFFFF0300u, DEF(0,0,0.5f,0.75f,0), DEF(1,0,1,0,1),
                       OP(0x11u,3), DST(0,0), SRC(2,0), SRC(2,1), OUT_R0, END };
      run("dst", t, sizeof t / 4, 0xFFFF80BFu); }

    /* Matrix forms: rows come from SetPixelShaderConstantF (def-backed matrices
     * are deliberately rejected by the translator). */
    setc(0, 1,0,0,0); setc(1, 0,1,0,0); setc(2, 0,0,1,0); setc(3, 0,0,0,1);
    { uint32_t t[] = { 0xFFFF0300u, DEF(4,0.25f,0.5f,0.75f,1),
                       OP(0x14u,3), DST(0,0), SRC(2,4), SRC(2,0), OUT_R0, END };
      run("m4x4", t, sizeof t / 4, 0xFF4080BFu); }
    { uint32_t t[] = { 0xFFFF0300u, DEF(4,0.25f,0.5f,0.75f,1),
                       OP(0x15u,3), DST(0,0), SRC(2,4), SRC(2,0), OUT_R0, END };
      run("m4x3", t, sizeof t / 4, 0xFF4080BFu); }
    { uint32_t t[] = { 0xFFFF0300u, DEF(4,0.25f,0.5f,0.75f,1),
                       OP(0x16u,3), DST(0,0), SRC(2,4), SRC(2,0), OUT_R0, END };
      run("m3x4", t, sizeof t / 4, 0x004080BFu); }
    { uint32_t t[] = { 0xFFFF0300u, DEF(4,0.25f,0.5f,0.75f,1),
                       OP(0x17u,3), DST(0,0), SRC(2,4), SRC(2,0), OUT_R0, END };
      run("m3x3", t, sizeof t / 4, 0xFF4080BFu); }
    { uint32_t t[] = { 0xFFFF0300u, DEF(4,0.25f,0.5f,0.75f,1),
                       OP(0x18u,3), DST(0,0), SRC(2,4), SRC(2,0), OUT_R0, END };
      run("m3x2", t, sizeof t / 4, 0xFF408000u); }

    /* VS-only cases: sgn(-0.75)+1.25 = 0.25, cnd(1,0.75,0.25) = 0.75. */
    { uint32_t t[] = { 0xFFFE0300u, OP(1u,2), DST(4,0), SRC(1,0),
                       DEF(0,-0.75f,-0.75f,-0.75f,-0.75f), DEF(1,1.25f,1.25f,1.25f,1.25f),
                       OP(0x22u,2), DST(0,0), SRC(2,0),
                       OP(2u,3), DST(0,0), SRC(0,0), SRC(2,1),
                       OP(1u,2), DST(6,9), SRC(0,0), END };
      run_vs("sgn vs_3_0", t, sizeof t / 4, 0x40404040u); }
    { uint32_t t[] = { 0xFFFE0300u, OP(1u,2), DST(4,0), SRC(1,0),
                       DEF(0,1,1,1,1), DEF(1,0.75f,0.75f,0.75f,0.75f), DEF(2,0.25f,0.25f,0.25f,0.25f),
                       OP(0x50u,4), DST(0,0), SRC(2,0), SRC(2,1), SRC(2,2),
                       OP(1u,2), DST(6,9), SRC(0,0), END };
      char msl[32768], err[256];
      ok("cnd rejected in vs_3_0",
         d3d9_translate_shader_to_msl(t, sizeof t / 4, 0, msl, sizeof msl, err, sizeof err) != 0 &&
         strstr(err, "not supported") != NULL); }
    /* lit is VS-only in SM3. d3d9_lit(1,0.5,0.25,2) sets .y = src.x = 1
     * (diffuse); broadcast .yyyy so the varying carries one unambiguous
     * scalar.  The old 0x80808080 expected 0.5 from src.y, which is not
     * what the documented lit instruction writes into dest.y. */
    { uint32_t t[] = { 0xFFFE0300u, OP(1u,2), DST(4,0), SRC(1,0),
                       DEF(0,1,0.5f,0.25f,2), OP(0x10u,2), DST(0,0), SRC(2,0),
                       OP(1u,2), DST(0,1), (REG(0,0)|(0x55u<<16u)),
                       OP(1u,2), DST(6,9), SRC(0,1), END };
      run_vs("lit vs_3_0", t, sizeof t / 4, 0xFFFFFFFFu); }

    printf(fails == 0 ? "test_d3d9_shader_sm3_rechnen: OK\n" : "test_d3d9_shader_sm3_rechnen: FAILED\n");
    return fails != 0;
}
