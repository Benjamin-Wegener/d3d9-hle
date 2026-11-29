/* SM3 transition tests on real Metal: the public SM3 rule (vs_3_0/ps_3_0 may
 * not be mixed with SM2 or the fixed-function pipeline), FFP vertex with
 * ps_2_0, a shader change mid-frame and one shader with different constants.
 * Expected colours come from
 * the constants we set, never from the translator output. Every shader is
 * checked for a successful translation before it may contribute to a PASS. */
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
#define F(f) fbits(f)
#define DEF(n,r,g,b,a) OP(0x51u,5), REG(2,n), F(r), F(g), F(b), F(a)
#define END 0x0000FFFFu
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void *cp(const void *s, size_t n) { void *p = hle_alloc((uint32_t)n); memcpy(p, s, n); return p; }
static uint32_t pixel(int x, int y) { uint32_t p = 0; hle_d3d9_metal_read_pixels(x, y, 1, 1, &p, 4); return p; }
static void expect(const char *w, int x, int y, uint32_t want) {
    uint32_t got = pixel(x, y); ok(w, got == want);
    if (got != want) printf("    got 0x%08X want 0x%08X\n", got, want);
}
static void setvc(uint32_t reg, float r, float g, float b, float a) {
    float v[4] = { r, g, b, a };
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4,
         (uint32_t[]){ dev, reg, A(cp(v, 16)), 1u });
}
static void setpc(uint32_t reg, float r, float g, float b, float a) {
    float v[4] = { r, g, b, a };
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4,
         (uint32_t[]){ dev, reg, A(cp(v, 16)), 1u });
}
static uint32_t make_vs(const char *name, uint32_t version, uint32_t constreg) {
    uint32_t t[] = { version, OP(1u,2), DST(4,0), SRC(1,0),
                     OP(1u,2), DST(6,0), SRC(2,constreg), END };
    char msl[32768], err[256], msg[160];
    snprintf(msg, sizeof msg, "%s (translated)", name);
    if (d3d9_translate_shader_to_msl(t, sizeof t / 4, 0, msl, sizeof msl, err, sizeof err) != 0) {
        ok(msg, 0); printf("    %s\n", err); return 0;
    }
    ok(msg, 1);
    uint32_t *g = (uint32_t *)hle_alloc(sizeof t); memcpy(g, t, sizeof t);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    snprintf(msg, sizeof msg, "%s (CreateVertexShader)", name);
    ok(msg, call("IDirect3DDevice9::CreateVertexShader", 3,
                 (uint32_t[]){ dev, A(g), A(p) }) == 0u && *p);
    return *p;
}
static uint32_t make_ps(const char *name, uint32_t version, uint32_t constreg) {
    uint32_t t[] = { version, OP(1u,2), DST(8,0), SRC(2,constreg), END };
    char msl[32768], err[256], msg[160];
    snprintf(msg, sizeof msg, "%s (translated)", name);
    if (d3d9_translate_shader_to_msl(t, sizeof t / 4, 1, msl, sizeof msl, err, sizeof err) != 0) {
        ok(msg, 0); printf("    %s\n", err); return 0;
    }
    ok(msg, 1);
    uint32_t *g = (uint32_t *)hle_alloc(sizeof t); memcpy(g, t, sizeof t);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    snprintf(msg, sizeof msg, "%s (CreatePixelShader)", name);
    ok(msg, call("IDirect3DDevice9::CreatePixelShader", 3,
                 (uint32_t[]){ dev, A(g), A(p) }) == 0u && *p);
    return *p;
}
static void draw(uint32_t vs, uint32_t ps) {
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps });
    uint32_t z; float one = 1.0f; memcpy(&z, &one, 4);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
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

    /* POSITION + TEXCOORD0 declaration and a fullscreen quad (256 B stride). */
    uint8_t *decl = (uint8_t *)hle_alloc(24);
    memset(decl, 0, 24);
    decl[4] = 3; decl[8 + 2] = 16; decl[8 + 4] = 3; decl[8 + 6] = 5;
    decl[16] = 0xFF; decl[20] = 17;
    uint32_t *pdecl = (uint32_t *)hle_alloc(4);
    ok("CreateVertexDeclaration", call("IDirect3DDevice9::CreateVertexDeclaration", 3,
       (uint32_t[]){ dev, A(decl), A(pdecl) }) == 0u && *pdecl);
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pdecl });
    uint32_t bytes = 6 * 256;
    uint32_t *pvb = (uint32_t *)hle_alloc(4); *pvb = 0;
    ok("CreateVertexBuffer", call("IDirect3DDevice9::CreateVertexBuffer", 7,
       (uint32_t[]){ dev, bytes, 0, 0, 1, A(pvb), 0 }) == 0u && *pvb);
    uint32_t *pl = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pvb, 0, bytes, A(pl), 0 });
    const float q[6][2] = { {-1,1},{1,1},{-1,-1},{-1,-1},{1,1},{1,-1} };
    uint8_t *base = (uint8_t *)hle_ptr(*pl);
    for (unsigned i = 0; i < 6; i++) {
        float *v = (float *)(base + i * 256);
        v[0] = q[i][0]; v[1] = q[i][1]; v[2] = 0.5f; v[3] = 1.0f;
        v[4] = 0.25f; v[5] = 0.5f; v[6] = 0.75f; v[7] = 1.0f;
    }
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pvb });
    ok("SetStreamSource", call("IDirect3DDevice9::SetStreamSource", 5,
       (uint32_t[]){ dev, 0, *pvb, 0, 256 }) == 0u);

    /* 1. vs_2_0 + ps_2_0: green. */
    setvc(0, 0, 1, 0, 1); setpc(0, 0, 1, 0, 1);
    uint32_t vs20 = make_vs("vs_2_0", 0xFFFE0200u, 0);
    uint32_t ps20 = make_ps("ps_2_0", 0xFFFF0200u, 0);
    ok("vs_2_0/ps_2_0 pair legal", d3d9_shader_pair_valid(2, 2, NULL, 0) == 1);
    draw(vs20, ps20);
    expect("vs_2_0 + ps_2_0 green", 16, 16, 0xFF00FF00u);

    /* 2. vs_2_0 + ps_3_0 is forbidden by the public SM3 rule. */
    uint32_t ps30 = make_ps("ps_3_0", 0xFFFF0300u, 0);
    {
        char err[256] = {0};
        ok("vs_2_0/ps_3_0 rejected with log",
           d3d9_shader_pair_valid(2, 3, err, sizeof err) == 0 &&
           strstr(err, "cannot be mixed") != NULL);
    }

    /* 3. vs_3_0 + ps_3_0: red. */
    setvc(0, 1, 0, 0, 1); setpc(0, 1, 0, 0, 1);
    uint32_t vs30 = make_vs("vs_3_0", 0xFFFE0300u, 0);
    ok("vs_3_0/ps_3_0 pair legal", d3d9_shader_pair_valid(3, 3, NULL, 0) == 1);
    draw(vs30, ps30);
    expect("vs_3_0 + ps_3_0 red", 16, 16, 0xFFFF0000u);

    /* 4. Forbidden pairing: honest error with a log, no invented output. */
    {
        char err[256] = {0};
        ok("vs_3_0/ps_2_0 rejected with log",
           d3d9_shader_pair_valid(3, 2, err, sizeof err) == 0 &&
           strstr(err, "cannot be mixed") != NULL);
    }

    /* 5. The public SM3 rule forbids combining either SM3 stage with the
     * fixed-function pipeline (null shader handle). Both directions must be
     * reported, never silently rendered as a false OK. */
    {
        char err[256] = {0};
        ok("FFP vertex + ps_3_0 rejected",
           d3d9_shader_pair_valid(0, 3, err, sizeof err) == 0 &&
           strstr(err, "fixed-function") != NULL);
        ok("vs_3_0 + FFP pixel rejected", d3d9_shader_pair_valid(3, 0, NULL, 0) == 0);
    }

    /* 6. Same shader with different constants: red, then green. */
    setvc(0, 1, 0, 0, 1); setpc(0, 1, 0, 0, 1);
    draw(vs30, ps30);
    expect("constants A -> red", 16, 16, 0xFFFF0000u);
    setvc(0, 0, 1, 0, 1); setpc(0, 0, 1, 0, 1);
    draw(vs30, ps30);
    expect("same shaders, constants B -> green", 16, 16, 0xFF00FF00u);

    /* 7. Shader change mid-frame: left half red, right half green in one
     * BeginScene/EndScene pair, using the scissor test for the second draw. */
    setvc(0, 1, 0, 0, 1); setpc(0, 1, 0, 0, 1);
    uint32_t z; float one = 1.0f; memcpy(&z, &one, 4);
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 3, 0xFF000000u, z, 0 });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 174, 1u }); /* SCISSORTESTENABLE */
    int32_t left[4] = { 0, 0, 16, 32 }, right[4] = { 16, 0, 32, 32 };
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::SetScissorRect", 2, (uint32_t[]){ dev, A(cp(left, sizeof left)) });
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs30 });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps30 });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    setvc(0, 0, 1, 0, 1); setpc(0, 0, 1, 0, 1);
    call("IDirect3DDevice9::SetScissorRect", 2, (uint32_t[]){ dev, A(cp(right, sizeof right)) });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 174, 0u });
    expect("mid-frame red left", 8, 16, 0xFFFF0000u);
    expect("mid-frame green right", 24, 16, 0xFF00FF00u);

    printf(fails == 0 ? "test_d3d9_shader_sm3_uebergaenge: OK\n"
                      : "test_d3d9_shader_sm3_uebergaenge: FAILED\n");
    return fails != 0;
}
