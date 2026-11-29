/* FX preprocessor test: guest ID3DXInclude (2-slot vtable: Open=0, Close=1),
 * nested includes, macros (object + function-like), conditionals, D3DXMACRO,
 * CompileEffect -> D3DXCreateEffect -> real Metal pixel check, and error line/file. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"
#include "d3dx9_effect_hle.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

static const char *INC_COMMON =
    "#include <nested.fx>\n"
    "#define MAKE_COL(r,g,b) float4(r, g, b, 1.0)\n";
static const char *INC_NESTED =
    "#define USE_GREEN 1\n";

static uint32_t g_open_calls, g_close_calls;

static void guest_inc_open(void) {
    /* (this, IncludeType, pFileName, pParentData, ppData, pBytes) */
    uint32_t fname_va = A32(2), ppdata = A32(4), pbytes = A32(5);
    const char *fn = fname_va ? (const char *)hle_ptr(fname_va) : "";
    g_open_calls++;
    const char *body = NULL;
    if (strcmp(fn, "common.fx") == 0) body = INC_COMMON;
    else if (strcmp(fn, "nested.fx") == 0) body = INC_NESTED;
    if (!body) { RET(0x80004005u /* E_FAIL */, 6); return; }
    uint32_t n = (uint32_t)strlen(body);
    void *mem = hle_alloc(n + 1);
    memcpy(mem, body, n + 1);
    MEM32(ppdata) = hle_va(mem);
    MEM32(pbytes) = n;
    RET(0u, 6);
}
static void guest_inc_close(void) {
    g_close_calls++;
    RET(0u, 2);
}

static const char *FX_MAIN =
    "#pragma warning(disable: 3206)\n"
    "#include \"common.fx\"\n"
    "#ifndef FROM_PDEFINES\n"
    "#error missing define\n"
    "#endif\n"
    "#if defined(USE_GREEN) && (USE_GREEN == 1)\n"
    "#define OUT_COL MAKE_COL(0.0, 1.0, 0.0)\n"
    "#else\n"
    "#define OUT_COL MAKE_COL(1.0, 0.0, 0.0)\n"
    "#endif\n"
    "void VS(float4 pos : POSITION, out float4 oPos : POSITION) { oPos = pos; }\n"
    "float4 PS() : COLOR { return OUT_COL; }\n"
    "technique T { pass P { VertexShader = compile vs_1_1 VS(); PixelShader = compile ps_2_0 PS(); } }\n";

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
    extern const win32hle_shim win32hle_d3dx9_fxsource[];
    win32hle_register(win32hle_d3dx9_fxsource);

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4);
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) }) == D3D_OK && *pd);
    uint32_t dev = *pd;

    /* 2-slot ID3DXInclude vtable (Open=0, Close=1; no IUnknown!). */
    static const win32hle_shim inc_m[] = {
        { "Open", guest_inc_open },
        { "Close", guest_inc_close },
        { 0, 0 }
    };
    uint32_t inc_vt = hle_com_vtable(inc_m);
    uint32_t inc_obj = hle_va(hle_alloc(4));
    MEM32(inc_obj) = inc_vt;

    /* D3DXMACRO pDefines[] = { {"FROM_PDEFINES", "1"}, {NULL, NULL} } */
    uint32_t defs = hle_va(hle_alloc(16));
    MEM32(defs + 0) = hle_guest_strdup("FROM_PDEFINES");
    MEM32(defs + 4) = hle_guest_strdup("1");
    MEM32(defs + 8) = 0; MEM32(defs + 12) = 0;

    uint32_t src_va = hle_guest_strdup(FX_MAIN);
    uint32_t *pComp = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("D3DXCreateEffectCompiler", 7,
        (uint32_t[]){ src_va, (uint32_t)strlen(FX_MAIN), defs, inc_obj, 0, A(pComp), 0 });
    ok("D3DXCreateEffectCompiler == D3D_OK", hr == D3D_OK && *pComp != 0);

    uint32_t *pBuf = (uint32_t *)hle_alloc(4);
    uint32_t comp = *pComp;
    uint32_t chr = hle_call_guest(MEM32(MEM32(comp) + 4u * 59u), 4, (uint32_t[]){ comp, 0, A(pBuf), 0 });
    ok("CompileEffect(preprocessed) == D3D_OK", chr == D3D_OK && *pBuf != 0);
    ok("ID3DXInclude Open/Close called for nested includes", g_open_calls == 2u && g_close_calls == 2u);

    /* Render the compiled effect -> must be green (0xFF00FF00). */
    uint32_t buf = *pBuf;
    uint32_t bptr = hle_call_guest(MEM32(MEM32(buf) + 4u * 3u), 1, (uint32_t[]){ buf });
    uint32_t bsz  = hle_call_guest(MEM32(MEM32(buf) + 4u * 4u), 1, (uint32_t[]){ buf });
    uint32_t *pEff = (uint32_t *)hle_alloc(4);
    ok("D3DXCreateEffect(compiled) == D3D_OK",
       call("D3DXCreateEffect", 9, (uint32_t[]){ dev, bptr, bsz, 0, 0, 0, 0, A(pEff), 0 }) == D3D_OK && *pEff);

    const float quad[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 }, { -1,-1 }, { 1,1 }, { 1,-1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int i = 0; i < 6; i++) { float *q = verts + i * 16 * 4; q[0] = quad[i][0]; q[1] = quad[i][1]; q[2] = 0.5f; q[3] = 1.0f; }
    uint32_t *pvb = (uint32_t *)hle_alloc(4), *ppd = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, sizeof(float) * 6 * 16 * 4, 0, 0, 1, A(pvb), 0 });
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pvb, 0, sizeof(float) * 6 * 16 * 4, A(ppd), 0 });
    memcpy(hle_ptr(*ppd), verts, sizeof(float) * 6 * 16 * 4);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pvb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pvb, 0, 16u * 4u * 4u });
    D3DVERTEXELEMENT9 *ve = (D3DVERTEXELEMENT9 *)hle_alloc(sizeof(D3DVERTEXELEMENT9) * 2);
    ve[0] = (D3DVERTEXELEMENT9){ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 };
    ve[1] = (D3DVERTEXELEMENT9){ 0xFF, 0, 17, 0, 0, 0 };
    uint32_t *pdecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ dev, A(ve), A(pdecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, *pdecl });

    uint32_t eff = *pEff, evt = MEM32(eff);
    uint32_t tech = hle_call_guest(MEM32(evt + 4u * 13u), 2, (uint32_t[]){ eff, hle_guest_strdup("T") });
    hle_call_guest(MEM32(evt + 4u * 58u), 2, (uint32_t[]){ eff, tech });
    call("IDirect3DDevice9::Clear", 6, (uint32_t[]){ dev, 0, 0, 1, 0xFFFF0000u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    uint32_t *pPasses = (uint32_t *)hle_alloc(4);
    hle_call_guest(MEM32(evt + 4u * 63u), 3, (uint32_t[]){ eff, A(pPasses), 0 });
    hle_call_guest(MEM32(evt + 4u * 64u), 2, (uint32_t[]){ eff, 0 });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 4, 0, 2 });
    hle_call_guest(MEM32(evt + 4u * 66u), 1, (uint32_t[]){ eff });
    hle_call_guest(MEM32(evt + 4u * 67u), 1, (uint32_t[]){ eff });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    uint32_t px = 0;
    hle_d3d9_metal_read_pixels(16, 16, 1, 1, &px, 4);
    ok("preprocessed FX rendered green (0xFF00FF00)", px == 0xFF00FF00u);

    /* Counter-case: missing include on line 2 reports file and line in ppErrors. */
    const char *bad = "\n#include \"missing.fx\"\n";
    uint32_t *pErr = (uint32_t *)hle_alloc(4);
    hr = call("D3DXCreateEffect", 9, (uint32_t[]){ dev, hle_guest_strdup(bad), (uint32_t)strlen(bad), 0, inc_obj, 0, 0, A(pEff), A(pErr) });
    ok("missing include fails cleanly", hr != D3D_OK && *pErr != 0);
    if (*pErr) {
        const char *msg = (const char *)hle_ptr(*pErr);
        ok("error message has file and line 2", strstr(msg, "effect.fx(2") != NULL);
    }

    printf(fails == 0 ? "test_d3d9_fx_praeprozessor: OK\n" : "test_d3d9_fx_praeprozessor: FAILED\n");
    return fails != 0;
}
