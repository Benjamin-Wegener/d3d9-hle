/* SPIRV-Cross/Vulkan texldb bias on a flat 2D coordinate.
 *
 * Public D3D9 semantics: texldb adds its bias to the implicit LOD.  Metal's
 * sample(..., bias()) does not select another mip level for a flat quad, so
 * the vkd3d path must turn it into an explicit LOD (as d3d9_shader.c does).
 * Expected colours come from the texel data below, never from a shader.
 *
 * Without -DHLE_SHADER_SPIRV (or without the vkd3d backend) this program
 * skips cleanly: it tests the optional second path only.
 */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_internal.h"
#include "d3d9_shader.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

#ifndef HLE_SHADER_SPIRV
int main(void) {
    printf("test_d3d9_shader_spirv_bias: SKIP (not built with -DHLE_SHADER_SPIRV)\n");
    return 0;
}
#else

int d3d9_translate_shader_vkd3d(const uint32_t *tokens, uint32_t count, int ps,
                                char *msl, size_t msl_max, char *err, size_t err_max);

static int fails;
static void ok(const char *what, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)
#define W 32
#define H 32

#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DSTM(t,n,m) (0x80000000u|REG(t,n)|((uint32_t)(m)<<16u))
#define DST(t,n) DSTM(t,n,0xFu)
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))
#define END 0x0000FFFFu
#define OP_MOV ((2u<<24u)|0x01u)
#define MOV(d,s) OP_MOV, (d), (s)
#define DCL2D(s) 0x0200001Fu, (2u<<27u), DST(10,(s))
#define TEXI(op,n) ((uint32_t)(n)<<24u)|(uint32_t)(op)
#define TEXLD_BIAS 0x00020000u

#define RED     0xFFFF0000u
#define GREEN   0xFF00FF00u
#define BLUE    0xFF0000FFu
#define YELLOW  0xFFFFFF00u
#define MAGENTA 0xFFFF00FFu
#define BLACK   0xFF000000u

typedef struct { float x,y,z,w; float r,g,b,a; float u,v; } Vtx;
static Vtx quad(float x, float y, float u, float v) {
    Vtx t; memset(&t,0,sizeof t);
    t.x=x; t.y=y; t.z=0.5f; t.w=1;
    t.r=t.g=t.b=t.a=1;
    t.u=u; t.v=v;
    return t;
}
static void *G_copy(const void *src, size_t n) { void *p=hle_alloc((uint32_t)n); memcpy(p,src,n); return p; }

static uint32_t dev;
static uint32_t pixel(int x,int y) {
    uint32_t p=0; hle_d3d9_metal_read_pixels(x,y,1,1,&p,4); return p;
}
static void expect(const char *what, uint32_t want) {
    uint32_t got=pixel(8,8);
    ok(what, got==want);
    if (got!=want) printf("    got 0x%08X, want 0x%08X\n", got, want);
}
static void set_const(uint32_t reg, const float v[4]) {
    call("IDirect3DDevice9::SetPixelShaderConstantF",4,
         (uint32_t[]){dev,reg,A(G_copy(v,sizeof(float)*4)),1});
}
static uint32_t make_ps(const uint32_t *t, size_t words, const char *name) {
    char msl[16384], err[256];
    /* The shader must really go through the vkd3d path: a silent fallback to
     * the built-in translator would hide a broken bias rewrite. */
    int rc=d3d9_translate_shader_vkd3d(t,(uint32_t)words,1,msl,sizeof msl,err,sizeof err);
    ok(name, rc==0);
    ok("vkd3d path uses explicit LOD for 2D bias",
       rc==0 && strstr(msl,"d3d9_bias_lod_2d(")!=NULL);
    uint32_t *g=(uint32_t*)hle_alloc((uint32_t)(words*4)); memcpy(g,t,words*4);
    uint32_t *o=(uint32_t*)hle_alloc(4); *o=0;
    call("IDirect3DDevice9::CreatePixelShader",3,(uint32_t[]){dev,A(g),A(o)});
    call("IDirect3DDevice9::SetPixelShader",2,(uint32_t[]){dev,*o});
    return *o;
}
#define MAKE_PS(t,n) make_ps((t),sizeof(t)/sizeof((t)[0]),(n))
#define CLEAR do { uint32_t z; float one=1.0f; memcpy(&z,&one,4); \
    call("IDirect3DDevice9::Clear",7,(uint32_t[]){dev,0,0,3,BLACK,z,0}); } while(0)
#define DRAW do { \
    call("IDirect3DDevice9::BeginScene",1,(uint32_t[]){dev}); \
    call("IDirect3DDevice9::DrawPrimitive",4,(uint32_t[]){dev,5 /*strip*/,0,2}); \
    call("IDirect3DDevice9::EndScene",1,(uint32_t[]){dev}); } while(0)

int main(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    const char *backend=getenv("HLE_SHADER_BACKEND");
    if (!backend || strcmp(backend,"vkd3d")) {
        printf("test_d3d9_shader_spirv_bias: SKIP (HLE_SHADER_BACKEND != vkd3d)\n");
        return 0;
    }
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable()!=0) { ok("Metal backend",0); return 1; }
    uint32_t d3d9=call("Direct3DCreate9",1,(uint32_t[]){32});
    D3DPRESENT_PARAMETERS *pp=(D3DPRESENT_PARAMETERS*)hle_alloc(sizeof(*pp));
    memset(pp,0,sizeof(*pp));
    pp->BackBufferWidth=W; pp->BackBufferHeight=H;
    pp->BackBufferFormat=D3DFMT_A8R8G8B8; pp->BackBufferCount=1; pp->Windowed=1;
    uint32_t *pDev=(uint32_t*)hle_alloc(4); *pDev=0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice",7,
        (uint32_t[]){d3d9,0,D3DDEVTYPE_HAL,0,D3DCREATE_HARDWARE_VERTEXPROCESSING,A(pp),A(pDev)})==D3D_OK && *pDev);
    dev=*pDev;

    uint32_t tex=0;
    {
        uint32_t *p=(uint32_t*)hle_alloc(4); *p=0;
        ok("CreateTexture 2x2 full chain", call("IDirect3DDevice9::CreateTexture",9,
            (uint32_t[]){dev,2,2,0,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,A(p),0})==D3D_OK && *p);
        tex=*p;
        D3DLOCKED_RECT *lr=(D3DLOCKED_RECT*)hle_alloc(sizeof(*lr));
        ok("LockRect level 0", call("IDirect3DTexture9::LockRect",5,
            (uint32_t[]){tex,0,A(lr),0,0})==D3D_OK && lr->pBits!=0);
        uint32_t *t0=(uint32_t*)hle_ptr(lr->pBits);
        t0[0]=RED; t0[1]=GREEN; t0[2]=BLUE; t0[3]=YELLOW;
        call("IDirect3DTexture9::UnlockRect",2,(uint32_t[]){tex,0});
        ok("LockRect level 1", call("IDirect3DTexture9::LockRect",5,
            (uint32_t[]){tex,1,A(lr),0,0})==D3D_OK && lr->pBits!=0);
        *(uint32_t*)hle_ptr(lr->pBits)=MAGENTA;
        call("IDirect3DTexture9::UnlockRect",2,(uint32_t[]){tex,1});
        ok("SetSamplerState MIPFILTER POINT", call("IDirect3DDevice9::SetSamplerState",4,
            (uint32_t[]){dev,0,7,1})==D3D_OK);
    }
    call("IDirect3DDevice9::SetTexture",3,(uint32_t[]){dev,0,tex});

    {
        uint32_t vs[]={ 0xFFFE0300u, MOV(DST(4,0),SRC(1,0)), MOV(DST(6,1),SRC(1,1)), END };
        uint32_t *g=(uint32_t*)hle_alloc(sizeof vs); memcpy(g,vs,sizeof vs);
        uint32_t *p=(uint32_t*)hle_alloc(4); *p=0;
        ok("CreateVertexShader vs_3_0 passthrough", call("IDirect3DDevice9::CreateVertexShader",3,
            (uint32_t[]){dev,A(g),A(p)})==D3D_OK && *p);
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,*p});
    }
    uint8_t *decl=(uint8_t*)hle_alloc(24); memset(decl,0,24);
    decl[4]=3; decl[6]=0;
    uint8_t *e1=decl+8; ((uint16_t*)e1)[1]=32; e1[4]=1; e1[6]=5;
    uint8_t *e2=decl+16; ((uint16_t*)e2)[0]=0xFF; e2[4]=17;
    uint32_t *pdecl=(uint32_t*)hle_alloc(4);
    ok("CreateVertexDeclaration", call("IDirect3DDevice9::CreateVertexDeclaration",3,
        (uint32_t[]){dev,A(decl),A(pdecl)})==D3D_OK && *pdecl);
    call("IDirect3DDevice9::SetVertexDeclaration",2,(uint32_t[]){dev,*pdecl});

    const uint32_t stride=256;
    uint32_t vb=0, bytes=4*stride; uint32_t *pvb=(uint32_t*)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer",7,
         (uint32_t[]){dev,bytes,0,0,D3DPOOL_MANAGED,A(pvb),0});
    vb=*pvb;
    uint32_t *pdata=(uint32_t*)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock",5,(uint32_t[]){vb,0,bytes,A(pdata),0});
    uint8_t *base=(uint8_t*)hle_ptr(*pdata);
    Vtx qv[4]={ quad(-1,1,0,0), quad(1,1,1,0), quad(-1,-1,0,1), quad(1,-1,1,1) };
    for (int i=0;i<4;i++) memcpy(base+(size_t)i*stride,&qv[i],sizeof(Vtx));
    call("IDirect3DVertexBuffer9::Unlock",1,(uint32_t[]){vb});
    call("IDirect3DDevice9::SetStreamSource",5,(uint32_t[]){dev,0,vb,0,stride});

    uint32_t t[]={ 0xFFFF0300u, DCL2D(0), MOV(DST(0,0),SRC(2,4)),
                   TEXI(0x42|TEXLD_BIAS,3), DST(0,0), SRC(0,0), SRC(10,0),
                   MOV(DST(8,0),SRC(0,0)), END };
    MAKE_PS(t,"CreatePixelShader(texldb)");
    float c[4]={0.25f,0.25f,0.0f,0.0f}; set_const(4,c);
    CLEAR; DRAW; expect("texldb bias 0 -> level0 red", RED);
    c[3]=1.0f; set_const(4,c);
    CLEAR; DRAW; expect("texldb bias 1 -> level1 magenta", MAGENTA);

    printf("test_d3d9_shader_spirv_bias: %s (%d failures)\n",
           fails ? "FAILED" : "OK", fails);
    return fails != 0;
}
#endif
