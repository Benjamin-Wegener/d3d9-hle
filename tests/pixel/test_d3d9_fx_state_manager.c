/* ID3DXEffectStateManager: when a guest COM state manager is installed, every
 * state change goes through its vtable instead of directly to the device, and
 * the rendered pixels are identical to the run without a manager.
 * TEST: needs=vkd3d, no game content. */
#include "test_d3d9_common.h"
#include "d3dx9_effect_hle.h"

extern void d3d_QueryInterface(void);

/* Public ID3DXEffectStateManager order (d3dx9effect.h) after
 * QueryInterface/AddRef/Release: SetTransform, SetMaterial, SetLight,
 * LightEnable, SetRenderState, SetTexture, SetTextureStageState,
 * SetSamplerState, SetNPatchMode, SetFVF, SetVertexShader,
 * SetVertexShaderConstantF/I/B, SetPixelShader, SetPixelShaderConstantF/I/B. */
enum {
    SM_TRANS = 3, SM_MAT = 4, SM_LIGHT = 5, SM_LIGHTEN = 6,
    SM_RS = 7, SM_TEX = 8, SM_TSS = 9, SM_SS = 10, SM_NPATCH = 11, SM_FVF = 12,
    SM_VS = 13, SM_VSCF = 14, SM_VSCI = 15, SM_VSCB = 16,
    SM_PS = 17, SM_PSCF = 18, SM_PSCI = 19, SM_PSCB = 20
};
static uint32_t g_dev, g_mgr_calls[24];

static uint32_t vcall_dev(int slot, int n, const uint32_t *a) {
    uint32_t p[8];
    p[0] = g_dev;
    for (int i = 0; i < n; i++) p[1 + i] = a[i];
    return hle_call_guest(MEM32(MEM32(g_dev) + 4u * (uint32_t)slot), n + 1, p);
}
/* Every state-manager method has the public stdcall argument count; the
 * counter slot records the call and the supported ones forward to the device. */
#define SM_FWD(name, slot, devslot, n) static void name(void) { \
    g_mgr_calls[slot]++; \
    uint32_t a[4]; for (int i = 0; i < (n); i++) a[i] = A32(1 + i); \
    vcall_dev(devslot, n, a); RET(0u, (n) + 1); }
SM_FWD(sm_rs, SM_RS, 57, 2)
SM_FWD(sm_ss, SM_SS, 69, 3)
SM_FWD(sm_tex, SM_TEX, 65, 2)
SM_FWD(sm_tss, SM_TSS, 67, 3)
SM_FWD(sm_vs, SM_VS, 92, 1)
SM_FWD(sm_ps, SM_PS, 107, 1)
SM_FWD(sm_vscf, SM_VSCF, 94, 3)
SM_FWD(sm_pscf, SM_PSCF, 109, 3)
#define SM_STUB(name, slot, n) static void name(void) { g_mgr_calls[slot]++; RET(0u, (n) + 1); }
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

static const char *FX =
    "void VS(float4 pos : POSITION, float2 uv : TEXCOORD0, "
    "        out float4 oPos : POSITION, out float2 oUv : TEXCOORD0) "
    "{ oPos = pos; oUv = uv; }\n"
    "float4 PS(float2 uv : TEXCOORD0) : COLOR { return float4(1,0,0,1); }\n"
    "technique T { pass P { VertexShader = compile vs_1_1 VS(); "
    "PixelShader = compile ps_2_0 PS(); ZEnable = false; } }\n";

static uint32_t make_effect(void) {
    void *s = G_copy(FX, strlen(FX) + 1);
    uint32_t *pc = (uint32_t *)hle_alloc(4), *pb = (uint32_t *)hle_alloc(4);
    *pc = *pb = 0;
    call("D3DXCreateEffectCompiler", 6,
         (uint32_t[]){ A(s), (uint32_t)strlen(FX), 0, 0, 0, A(pc) });
    if (!*pc) return 0;
    uint32_t vt = MEM32(*pc);
    hle_call_guest(MEM32(vt + 4u * 59u), 4,
                   (uint32_t[]){ *pc, 0, A(pb), 0 });
    if (!*pb) return 0;
    uint32_t bp = call("ID3DXBuffer::GetBufferPointer", 1, (uint32_t[]){ *pb });
    uint32_t bl = call("ID3DXBuffer::GetBufferSize", 1, (uint32_t[]){ *pb });
    uint32_t *pfx = (uint32_t *)hle_alloc(4);
    *pfx = 0;
    call("D3DXCreateEffect", 9,
         (uint32_t[]){ g_dev, bp, bl, 0, 0, 0, 0, A(pfx), 0 });
    return *pfx;
}
static uint32_t g_vb, g_decl;
static void make_quad(void) {                 /* same layout as the working pixel tests */
    const float pos[6][2] = { { -1,1 }, { 1,1 }, { -1,-1 }, { -1,-1 }, { 1,1 }, { 1,-1 } };
    float *verts = (float *)hle_alloc(sizeof(float) * 6 * 16 * 4);
    memset(verts, 0, sizeof(float) * 6 * 16 * 4);
    for (int i = 0; i < 6; i++) {
        float *q = verts + i * 16 * 4;
        q[0] = pos[i][0]; q[1] = pos[i][1]; q[2] = 0.5f; q[3] = 1.0f;
        q[4] = pos[i][0] > 0 ? 1.0f : 0.0f;
        q[5] = pos[i][1] > 0 ? 0.0f : 1.0f;
    }
    uint32_t bytes = (uint32_t)(sizeof(float) * 6 * 16 * 4);
    uint32_t *pVB = (uint32_t *)hle_alloc(4), *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7,
         (uint32_t[]){ g_dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), verts, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ g_dev, 0, *pVB, 0, bytes / 6 });
    uint8_t *decl = (uint8_t *)hle_alloc(24);
    memset(decl, 0, 24);
    decl[4] = 3; decl[8+2] = 16; decl[8+4] = 1; decl[8+6] = 5;
    decl[16] = 0xFF; decl[16+4] = 17;
    uint32_t *pDecl = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexDeclaration", 3, (uint32_t[]){ g_dev, A(decl), A(pDecl) });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ g_dev, *pDecl });
    g_vb = *pVB; g_decl = *pDecl;
}
static void draw(uint32_t fx) {
    uint32_t *pn = (uint32_t *)hle_alloc(4);
    *pn = 0;
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ g_dev, 0, 0, 1, 0xFF00FF00u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ g_dev });
    call("ID3DXEffect::Begin", 3, (uint32_t[]){ fx, A(pn), 0 });
    uint32_t hrbp = call("ID3DXEffect::BeginPass", 2, (uint32_t[]){ fx, 0 });
    uint32_t hrdp = call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ g_dev, 4, 0, 2 });
(void)hrbp; (void)hrdp;
    call("ID3DXEffect::EndPass", 1, (uint32_t[]){ fx });
    call("ID3DXEffect::End", 1, (uint32_t[]){ fx });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ g_dev });
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    win32hle_register(win32hle_d3d9fx);
    g_dev = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof *pp);
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
       (uint32_t[]){ g_dev, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                     A(pp), A(pd) }) == D3D_OK && *pd);
    g_dev = *pd;

    make_quad();
    uint32_t fx = make_effect();
    ok("CompileEffect + effect", fx != 0);
    if (!fx) return 1;
    draw(fx);
    uint32_t plain[32 * 32];
    read_all(plain);
    ok("without manager: red", plain[16 * 32 + 16] == 0xFFFF0000u);
    if (plain[16 * 32 + 16] != 0xFFFF0000u) printf("    plain 0x%08X\n", plain[16 * 32 + 16]);

    /* Guest COM state manager: IUnknown + the 18 methods in public order. */
    win32hle_shim sm[] = {
        { "QueryInterface", d3d_QueryInterface }, { "AddRef", hle_com_AddRef },
        { "Release", hle_com_Release },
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
    call("ID3DXEffect::SetStateManager", 2, (uint32_t[]){ fx, mgr });
    uint32_t *got = (uint32_t *)hle_alloc(4);
    *got = 0;
    uint32_t vt = MEM32(fx);
    hle_call_guest(MEM32(vt + 4u * 72u), 2, (uint32_t[]){ fx, A(got) }); /* GetStateManager */
    ok("GetStateManager returns the manager", *got == mgr);

    memset(g_mgr_calls, 0, sizeof g_mgr_calls);
    draw(fx);
    uint32_t managed[32 * 32];
    read_all(managed);
    ok("with manager: identical pixels", managed[16 * 32 + 16] == plain[16 * 32 + 16]);
    ok("manager received state calls", g_mgr_calls[SM_RS] > 0);
    printf("    manager calls: RS=%u SS=%u VS=%u PS=%u FVF=%u\n",
           g_mgr_calls[SM_RS], g_mgr_calls[SM_SS], g_mgr_calls[SM_VS],
           g_mgr_calls[SM_PS], g_mgr_calls[SM_FVF]);
    printf(fails ? "test_d3d9_fx_state_manager: FAILED\n" : "test_d3d9_fx_state_manager: OK\n");
    return fails != 0;
}
