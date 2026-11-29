/* Public-API test for the SM3 pairing rule at draw time: an illegal
 * vs_3_0/ps_2_0 (or FFP-mix) pair must make DrawPrimitive /
 * DrawIndexedPrimitive return D3DERR_INVALIDCALL with a log, never a crash or
 * a silent draw. A legal vs_3_0/ps_3_0 pair still draws (D3D_OK). Expected
 * values come from the public D3D9 rule, not from the implementation. */
#define RECOMP_GENERATED_CODE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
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
#define END 0x0000FFFFu
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void *cp(const void *s, size_t n) { void *p = hle_alloc((uint32_t)n); memcpy(p, s, n); return p; }

static uint32_t make_shader(const char *name, uint32_t version, int is_ps) {
    /* mov oPos/oC0, c0 -- a valid, minimal shader of the given model. */
    uint32_t t[] = { version, OP(1u,2), DST(is_ps ? 8 : 4, 0), SRC(2,0), END };
    uint32_t *g = (uint32_t *)hle_alloc(sizeof t); memcpy(g, t, sizeof t);
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    uint32_t hr = call(is_ps ? "IDirect3DDevice9::CreatePixelShader" : "IDirect3DDevice9::CreateVertexShader",
                       3, (uint32_t[]){ dev, A(g), A(p) });
    ok(name, hr == 0u && *p != 0);
    return *p;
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
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
       (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                     A(pp), A(pd) }) == 0u && *pd);
    if (!*pd) return 1;
    dev = *pd;

    /* Fullscreen quad + index buffer. */
    uint8_t *decl = (uint8_t *)hle_alloc(16); memset(decl, 0, 16);
    decl[4] = 3; decl[8] = 0xFF; decl[12] = 17;
    uint32_t *pdecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(decl), A(pdecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pdecl });
    uint32_t bytes = 6 * 256;
    uint32_t *pvb = (uint32_t *)hle_alloc(4); *pvb = 0;
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, bytes, 0, 0, 1, A(pvb), 0 });
    uint32_t *pl = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pvb, 0, bytes, A(pl), 0 });
    const float q[6][2] = { {-1,1},{1,1},{-1,-1},{-1,-1},{1,1},{1,-1} };
    uint8_t *base = (uint8_t *)hle_ptr(*pl);
    for (unsigned i = 0; i < 6; i++) { float *v = (float *)(base + i*256); v[0]=q[i][0]; v[1]=q[i][1]; v[2]=0.5f; v[3]=1.0f; }
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pvb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pvb, 0, 256 });
    uint32_t *pib = (uint32_t *)hle_alloc(4); *pib = 0;
    call("IDirect3DDevice9::CreateIndexBuffer", 8, (uint32_t[]){ dev, 6*2, 0, 1 /* 16-bit */, 1 /* MANAGED */, A(pib), 0 });
    uint32_t *pil = (uint32_t *)hle_alloc(4);
    call("IDirect3DIndexBuffer9::Lock", 5, (uint32_t[]){ *pib, 0, 6*2, A(pil), 0 });
    uint16_t *idx = (uint16_t *)hle_ptr(*pil);
    for (int i = 0; i < 6; i++) idx[i] = (uint16_t)i;
    call("IDirect3DIndexBuffer9::Unlock", 1, (uint32_t[]){ *pib });
    call("IDirect3DDevice9::SetIndices", 2, (uint32_t[]){ dev, *pib });

    float c0[4] = { 1, 0, 0, 1 };
    call("IDirect3DDevice9::SetVertexShaderConstantF", 4, (uint32_t[]){ dev, 0, A(cp(c0,16)), 1 });
    call("IDirect3DDevice9::SetPixelShaderConstantF", 4, (uint32_t[]){ dev, 0, A(cp(c0,16)), 1 });

    /* Illegal pair vs_3_0 + ps_2_0: both draws must be rejected via the API. */
    uint32_t vs30 = make_shader("vs_3_0", 0xFFFE0300u, 0);
    uint32_t ps20 = make_shader("ps_2_0", 0xFFFF0200u, 1);
    call("IDirect3DDevice9::SetVertexShader", 2, (uint32_t[]){ dev, vs30 });
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps20 });
    ok("DrawPrimitive(vs_3_0+ps_2_0) == D3DERR_INVALIDCALL",
       call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 }) == D3DERR_INVALIDCALL);
    ok("DrawIndexedPrimitive(vs_3_0+ps_2_0) == D3DERR_INVALIDCALL",
       call("IDirect3DDevice9::DrawIndexedPrimitive", 5, (uint32_t[]){ dev, 4, 0, 0, 0, 2 }) == D3DERR_INVALIDCALL);

    /* Legal pair vs_3_0 + ps_3_0: draw is accepted. */
    uint32_t ps30 = make_shader("ps_3_0", 0xFFFF0300u, 1);
    call("IDirect3DDevice9::SetPixelShader", 2, (uint32_t[]){ dev, ps30 });
    ok("DrawPrimitive(vs_3_0+ps_3_0) == D3D_OK",
       call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 }) == D3D_OK);

    printf(fails == 0 ? "test_d3d9_shader_paar_api: OK\n" : "test_d3d9_shader_paar_api: FAILED\n");
    return fails != 0;
}