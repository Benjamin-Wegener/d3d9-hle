/* Self-written checks for the optional vkd3d shader path.
 *
 * Six feature groups from the task (bump-env/luminance, alpha test, fog,
 * fixed-function vertex + translated pixel shader, vs_3_0 semantics with
 * differing register numbers, int/bool constant layout) plus a direct E9022
 * test.  Every expectation is fixed here from public D3D9 semantics or from
 * the clearly documented fallback contract; nothing is read back from the
 * translator.  Without -DHLE_SHADER_SPIRV or HLE_SHADER_BACKEND=vkd3d the
 * program skips cleanly.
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
    printf("test_d3d9_shader_spirv_features: SKIP (not built with -DHLE_SHADER_SPIRV)\n");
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
#define BLACK 0xFF000000u
#define RED   0xFFFF0000u
#define GREEN 0xFF00FF00u
#define BLUE  0xFF0000FFu
#define WHITE 0xFFFFFFFFu

/* Public D3D9 render-state numbers (d3d9.h). */
#define RS_ALPHATESTENABLE 15u
#define RS_ALPHAFUNC       25u
#define RS_ALPHAREF        24u
#define RS_FOGENABLE       28u
#define RS_FOGCOLOR        33u
#define RS_FOGTABLEMODE    35u
#define RS_FOGSTART        36u
#define RS_FOGEND          37u
#define CMP_GREATER        5u

#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DST(t,n) (0x80000000u|REG(t,n)|(0xFu<<16u))
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))
#define DCL(u,idx) (0x80000000u|((uint32_t)(u)&0x1Fu)|(((uint32_t)(idx)&0xFu)<<16u))
#define END 0x0000FFFFu
#define OP_MOV ((2u<<24u)|0x01u)
#define MOV(d,s) OP_MOV, (d), (s)
/* Public D3D9 vs_3_0 requires a dcl for every input and output register used.
 * Declare both outputs (oPos/o1) and inputs (v0/v1) with the full write mask. */
#define VS_PASSTHROUGH() { 0xFFFE0300u, \
    0x0200001Fu, DCL(0,0), DST(4,0), /* dcl_position oPos */ \
    0x0200001Fu, DCL(5,1), DST(6,1), /* dcl_texcoord1 o1 */ \
    0x0200001Fu, DCL(0,0), DST(1,0), /* dcl_position v0 */ \
    0x0200001Fu, DCL(5,1), DST(1,1), /* dcl_texcoord1 v1 */ \
    MOV(DST(4,0),SRC(1,0)), MOV(DST(6,1),SRC(1,1)), END }
#define DCL2D(s) 0x0200001Fu, (2u<<27u), DST(10,(s))
#define TEXI(op,n) ((uint32_t)(n)<<24u)|(uint32_t)(op)
#define TEXLD_BIAS 0x00020000u
#define OP(o,n) (((uint32_t)(n)<<24u)|(uint32_t)(o))
#define SRC_SWZ(t,n,sw) (REG(t,n)|((uint32_t)(sw)<<16u))
#define SWZ_WWWW 0xFFu /* replicate .w (3 | 3<<2 | 3<<4 | 3<<6) */
#define F32(v) f32(v)
static uint32_t f32(float v) { uint32_t b; memcpy(&b,&v,4); return b; }
#define OP_DEF ((5u<<24u)|0x51u)
#define DEF(n,x,y,z,w) OP_DEF, REG(2,n), f32(x), f32(y), f32(z), f32(w)
/* Control-flow tokens use the instruction's operand count in bits 24..27 and
 * the 0x20 control bits for SM3 flow control. */
#define IFB   ((1u<<24u)|(0x20u<<16u)|0x28u)
#define ELSEB ((0u<<24u)|(0x20u<<16u)|0x2Au)
#define ENDIF ((0u<<24u)|(0x20u<<16u)|0x2Bu)

typedef struct { float x,y,z,w; float r,g,b,a; float u,v; } Vtx;
static Vtx quad(float x, float y, float u, float v) {
    Vtx t; memset(&t,0,sizeof t);
    t.x=x; t.y=y; t.z=0.5f; t.w=1;
    t.r=t.g=t.b=t.a=1; t.u=u; t.v=v;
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
static uint32_t set_ps(const uint32_t *t, size_t words, const char *name) {
    uint32_t *g=(uint32_t*)hle_alloc((uint32_t)(words*4)); memcpy(g,t,words*4);
    uint32_t *o=(uint32_t*)hle_alloc(4); *o=0;
    ok(name, call("IDirect3DDevice9::CreatePixelShader",3,(uint32_t[]){dev,A(g),A(o)})==D3D_OK && *o);
    call("IDirect3DDevice9::SetPixelShader",2,(uint32_t[]){dev,*o});
    return *o;
}
#define SET_PS(t,n) set_ps((t),sizeof(t)/sizeof((t)[0]),(n))

#define CLEAR do { uint32_t z; float one=1.0f; memcpy(&z,&one,4); \
    call("IDirect3DDevice9::Clear",7,(uint32_t[]){dev,0,0,3,BLACK,z,0}); } while(0)
#define DRAW do { \
    call("IDirect3DDevice9::BeginScene",1,(uint32_t[]){dev}); \
    call("IDirect3DDevice9::DrawPrimitive",4,(uint32_t[]){dev,5,0,2}); \
    call("IDirect3DDevice9::EndScene",1,(uint32_t[]){dev}); } while(0)

/* One fallback cause: the wrapper itself must return rc==0 with a message
 * naming the cause, and the drawn pixel must match the expectation fixed here
 * from public D3D9 semantics and from the constants/texture data above.  With
 * the old wrapper the direct call fails; with the fix both checks pass. */
static void check_fallback(const char *label, const uint32_t *t, uint32_t n,
                           const char *cause, uint32_t want) {
    char msl[16384], err[256];
    int rc = d3d9_translate_shader_vkd3d(t, n, 1, msl, sizeof msl, err, sizeof err);
    ok(label, rc == 0 && strstr(err, cause) != NULL);
    if (rc || !strstr(err, cause)) printf("    rc=%d err=%.160s\n", rc, err);
    set_ps(t, n, label);
    CLEAR; DRAW; expect(label, want);
}

int main(void) {
    setvbuf(stdout,NULL,_IONBF,0);
    const char *backend=getenv("HLE_SHADER_BACKEND");
    if (!backend || strcmp(backend,"vkd3d")) {
        printf("test_d3d9_shader_spirv_features: SKIP (HLE_SHADER_BACKEND != vkd3d)\n");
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

    /* Shared 2x2 texture with a mip level, used by the bump-env group. */
    uint32_t tex=0;
    {
        uint32_t *p=(uint32_t*)hle_alloc(4); *p=0;
        ok("CreateTexture", call("IDirect3DDevice9::CreateTexture",9,
            (uint32_t[]){dev,2,2,0,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,A(p),0})==D3D_OK && *p);
        tex=*p;
        D3DLOCKED_RECT *lr=(D3DLOCKED_RECT*)hle_alloc(sizeof(*lr));
        call("IDirect3DTexture9::LockRect",5,(uint32_t[]){tex,0,A(lr),0,0});
        uint32_t *t0=(uint32_t*)hle_ptr(lr->pBits);
        t0[0]=RED; t0[1]=GREEN; t0[2]=BLUE; t0[3]=WHITE;
        call("IDirect3DTexture9::UnlockRect",2,(uint32_t[]){tex,0});
        call("IDirect3DTexture9::LockRect",5,(uint32_t[]){tex,1,A(lr),0,0});
        *(uint32_t*)hle_ptr(lr->pBits)=WHITE;
        call("IDirect3DTexture9::UnlockRect",2,(uint32_t[]){tex,1});
    }
    call("IDirect3DDevice9::SetTexture",3,(uint32_t[]){dev,0,tex});

    /* The vkd3d path maps v# by D3D9 semantics (D3D9_VS_INPUT); the declaration
     * must therefore really declare POSITION for v0 and TEXCOORD1 for v1.
     * TEXCOORD1 points at the quad's white colour data at offset 16 so the
     * expected pixel is a hand-determined constant. */
    D3DVERTEXELEMENT9 *decl=(D3DVERTEXELEMENT9*)hle_alloc(sizeof(D3DVERTEXELEMENT9)*3);
    decl[0]=(D3DVERTEXELEMENT9){ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 };
    decl[1]=(D3DVERTEXELEMENT9){ 0, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1 };
    decl[2]=(D3DVERTEXELEMENT9){ 0xFF, 0, 17, 0, 0, 0 };
    uint32_t *pdecl=(uint32_t*)hle_alloc(4);
    ok("CreateVertexDeclaration", call("IDirect3DDevice9::CreateVertexDeclaration",3,
        (uint32_t[]){dev,A(decl),A(pdecl)})==D3D_OK && *pdecl);
    call("IDirect3DDevice9::SetVertexDeclaration",2,(uint32_t[]){dev,*pdecl});
    const uint32_t stride=256;
    uint32_t bytes=4*stride, vb=0; uint32_t *pvb=(uint32_t*)hle_alloc(4);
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

    uint32_t vsp[]=VS_PASSTHROUGH();
    uint32_t *vsg=(uint32_t*)hle_alloc(sizeof vsp); memcpy(vsg,vsp,sizeof vsp);
    uint32_t *vso=(uint32_t*)hle_alloc(4); *vso=0;
    ok("CreateVertexShader(passthrough)", call("IDirect3DDevice9::CreateVertexShader",3,
        (uint32_t[]){dev,A(vsg),A(vso)})==D3D_OK && *vso);
    uint32_t vs_passthrough=*vso;

    /* 1. FFP vertex (no vertex shader) + translated pixel shader. */
    {
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,0});
        uint32_t t[]={ 0xFFFF0300u, MOV(DST(8,0),SRC(2,0)), END };
        SET_PS(t,"CreatePixelShader(constant red)");
        float c[4]={1,0,0,1}; set_const(0,c);
        CLEAR; DRAW; expect("FFP vertex + translated PS -> red", RED);
        /* restore a translated VS for the following pixel-shader groups */
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,vs_passthrough});
    }

    /* 2. Alpha test: alpha 0 is discarded with GREATER 0x80, kept without. */
    {
        uint32_t t[]={ 0xFFFF0300u, MOV(DST(8,0),SRC(2,4)), END };
        SET_PS(t,"CreatePixelShader(alpha=0 green)");
        float green[4]={0,1,0,0}; set_const(4,green);
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_ALPHATESTENABLE,0});
        CLEAR; DRAW;
        expect("alpha test off -> green (alpha 0)", 0x0000FF00u);
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_ALPHAREF,0x80});
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_ALPHAFUNC,CMP_GREATER});
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_ALPHATESTENABLE,1});
        CLEAR; DRAW; expect("alpha test GREATER 0x80 discards", BLACK);
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_ALPHATESTENABLE,0});
    }

    /* 3. Fog (FFP vertex supplies oFog): a white PS pixel becomes fog-coloured. */
    call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,0});
    {
        float white[4]={1,1,1,1}, fogc[4]={0,0,1,1}, fs[4]={0,0,0,0}, fe[4]={1,0,0,0};
        uint32_t t[]={ 0xFFFF0300u, MOV(DST(8,0),SRC(2,0)), END };
        SET_PS(t,"CreatePixelShader(white for fog)");
        set_const(0,white);
        uint32_t fc; memcpy(&fc,fogc,4);
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_FOGCOLOR,fc});
        float *f0=(float*)G_copy(fs,sizeof fs), *f1=(float*)G_copy(fe,sizeof fe);
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_FOGSTART,*(uint32_t*)f0});
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_FOGEND,*(uint32_t*)f1});
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_FOGTABLEMODE,1});
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_FOGENABLE,1});
        CLEAR; DRAW; ok("fog changes the PS colour", pixel(8,8)!=WHITE);
        call("IDirect3DDevice9::SetRenderState",3,(uint32_t[]){dev,RS_FOGENABLE,0});
        /* restore the translated VS for ps_3_0 groups */
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,vs_passthrough});
    }

    /* 4. Bump-env/luminance (texbeml, opcode 0x44) with default values:
     * this vkd3d version rejects it, so the wrapper must classify the cause
     * and use the built-in translator inside the same call. */
    {
        uint32_t t[]={ 0xFFFF0101u, TEXI(0x44,2), DST(0,0), SRC(0,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,0});
        char msl[16384], err[256];
        int rc=d3d9_translate_shader_vkd3d(t,sizeof(t)/4,1,msl,sizeof msl,err,sizeof err);
        ok("texbeml translated by documented fallback", rc==0 && strstr(err,"texbeml")!=NULL);
        if (rc || !strstr(err,"texbeml")) printf("    texbeml rc=%d err=%.160s\n", rc, err);
        SET_PS(t,"CreatePixelShader(texbeml)");
        CLEAR; DRAW; ok("texbeml fallback draws a defined pixel", pixel(8,8)!=BLACK);
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,vs_passthrough});
    }

    /* 5. vs_3_0 semantics with differing register numbers: VS writes o1
     * (TEXCOORD1) from v1, PS declares v0 as TEXCOORD1 and reads it.  Both
     * shaders are declared per public D3D9 SM3 rules and must really take the
     * vkd3d path: a silent fallback would turn this into a false OK. */
    {
        uint32_t vs[]=VS_PASSTHROUGH();
        char vmsl[16384], verr[256];
        int vrc=d3d9_translate_shader_vkd3d(vs,sizeof(vs)/4,0,vmsl,sizeof vmsl,verr,sizeof verr);
        ok("oT1 <- v1 translated by vkd3d path", vrc==0);
        if (vrc) printf("    VS rc=%d err=%.160s\n", vrc, verr);
        uint32_t *g=(uint32_t*)hle_alloc(sizeof vs); memcpy(g,vs,sizeof vs);
        uint32_t *o=(uint32_t*)hle_alloc(4); *o=0;
        ok("CreateVertexShader(oT1 <- v1)", call("IDirect3DDevice9::CreateVertexShader",3,
            (uint32_t[]){dev,A(g),A(o)})==D3D_OK && *o);
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,*o});
        /* dcl v0, TEXCOORD1: the register token needs write mask 0xF (DST),
         * REG(1,0) would be the invalid mask 0 that vkd3d rejects. */
        uint32_t ps[]={ 0xFFFF0300u, 0x0200001Fu, 0x00010005u, DST(1,0),
                        MOV(DST(8,0),SRC(1,0)), END };
        char pmsl[16384], perr[256];
        int prc=d3d9_translate_shader_vkd3d(ps,sizeof(ps)/4,1,pmsl,sizeof pmsl,perr,sizeof perr);
        ok("dcl v0 TEXCOORD1 translated by vkd3d path", prc==0);
        if (prc) printf("    PS rc=%d err=%.160s\n", prc, perr);
        SET_PS(ps,"CreatePixelShader(dcl v0 TEXCOORD1)");
        CLEAR; DRAW; expect("vs_3_0 differing register number -> v1", WHITE);
    }

    /* 6. int/bool constant layout: vkd3d describes i#/b# as float4 structs,
     * while the HLE uploads int4/uint4 banks.  The wrapper now converts those
     * values numerically into a thread-local struct.  Both shaders must really
     * translate (no silent fallback) and return the documented colours. */
    {
        uint32_t psb[]={ 0xFFFF0300u, IFB, SRC(14,0),
                         MOV(DST(8,0),SRC(2,0)), ELSEB,
                         MOV(DST(8,0),SRC(2,1)), ENDIF, END };
        char msl[16384], err[256];
        int brc=d3d9_translate_shader_vkd3d(psb,sizeof(psb)/4,1,msl,sizeof msl,err,sizeof err);
        ok("bool constant shader translated by vkd3d path", brc==0);
        if (brc) printf("    b# rc=%d err=%.160s\n", brc, err);
        SET_PS(psb,"CreatePixelShader(if b0)");
        float cred[4]={1,0,0,1}, cgreen[4]={0,1,0,1};
        set_const(0,cred); set_const(1,cgreen);
        uint32_t btrue[4]={1,1,1,1}, bfalse[4]={0,0,0,0};
        call("IDirect3DDevice9::SetPixelShaderConstantB",4,
             (uint32_t[]){dev,0,A(G_copy(btrue,sizeof btrue)),1});
        CLEAR; DRAW; expect("b0 true -> red", RED);
        call("IDirect3DDevice9::SetPixelShaderConstantB",4,
             (uint32_t[]){dev,0,A(G_copy(bfalse,sizeof bfalse)),1});
        CLEAR; DRAW; expect("b0 false -> green", GREEN);

        uint32_t psi[]={ 0xFFFF0300u, MOV(DST(8,0),SRC(7,0)), END }; /* mov oC0,i0 */
        int irc=d3d9_translate_shader_vkd3d(psi,sizeof(psi)/4,1,msl,sizeof msl,err,sizeof err);
        ok("int constant shader translated by vkd3d path", irc==0);
        if (irc) printf("    i# rc=%d err=%.160s\n", irc, err);
        SET_PS(psi,"CreatePixelShader(mov oC0,i0)");
        int32_t ired[4]={1,0,0,1}, igreen[4]={0,1,0,1};
        call("IDirect3DDevice9::SetPixelShaderConstantI",4,
             (uint32_t[]){dev,0,A(G_copy(ired,sizeof ired)),1});
        CLEAR; DRAW; expect("i0 int 1 -> red", RED);
        call("IDirect3DDevice9::SetPixelShaderConstantI",4,
             (uint32_t[]){dev,0,A(G_copy(igreen,sizeof igreen)),1});
        CLEAR; DRAW; expect("i0 int values -> green", GREEN);
    }

    /* E9022 narrowing: the message is vkd3d's diagnostic for a register that
     * has no matching signature element.  Our earlier reproduction was simply
     * undeclared vs_3_0 bytecode, which is invalid per public D3D9 rules - not
     * a vkd3d limitation.  With dcl for v9/o9 the same shader must translate;
     * without dcl it stays as a negative control for invalid bytecode only. */
    {
        uint32_t declared[]={ 0xFFFE0300u,
            0x0200001Fu, DCL(0,0), DST(4,0),  /* dcl_position oPos */
            0x0200001Fu, DCL(5,9), DST(6,9),  /* dcl_texcoord9 o9 */
            0x0200001Fu, DCL(0,0), DST(1,0),  /* dcl_position v0 */
            0x0200001Fu, DCL(5,9), DST(1,9),  /* dcl_texcoord9 v9 */
            MOV(DST(4,0),SRC(1,0)), MOV(DST(6,9),SRC(1,9)), END };
        char msl[16384], err[256];
        int rc=d3d9_translate_shader_vkd3d(declared,sizeof(declared)/4,0,msl,sizeof msl,err,sizeof err);
        ok("declared vs_3_0 v9/o9 translates without E9022", rc==0);
        if (rc) printf("    declared rc=%d err=%.160s\n", rc, err);
        uint32_t undeclared[]={ 0xFFFE0300u, MOV(DST(4,0),SRC(1,0)),
                                MOV(DST(6,9),SRC(1,9)), END };
        rc=d3d9_translate_shader_vkd3d(undeclared,sizeof(undeclared)/4,0,msl,sizeof msl,err,sizeof err);
        ok("undeclared registers give E9022 (negative control)",
           rc!=0 && strstr(err,"Unable to resolve I/O register")!=NULL);
        printf("    E9022 negative control rc=%d err=%.120s\n", rc, err);
    }

    /* 7. Every documented fallback cause gets its own hand-written shader.
     * The direct wrapper call must succeed and name the cause; the drawn pixel
     * is compared with a value derived from public D3D9 semantics and from the
     * constant/texture data written in this file, never from generated MSL. */
    call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,vs_passthrough});
    {
        uint32_t t[]={ 0xFFFF0300u,
            DEF(0,0.5f,0.5f,0.75f,0), DEF(1,0,0.5f,0,1),
            OP(0x11u,3), DST(0,0), SRC(2,0), SRC(2,1),
            MOV(DST(8,0),SRC(0,0)), END };
        check_fallback("dst fallback",t,sizeof(t)/4,"dst",0xFFFF40BFu);
    }
    {
        uint32_t t[]={ 0xFFFF0300u,
            DEF(0,1,0,0,1), DEF(1,0,1,0,1),
            OP(0x21u,3), DST(0,0), SRC(2,0), SRC(2,1),
            MOV(DST(8,0),SRC(0,0)), END };
        check_fallback("crs fallback",t,sizeof(t)/4,"crs",0x000000FFu);
    }
    {
        uint32_t t[]={ 0xFFFF0300u,
            DEF(0,1,0,0,3),
            OP(0x4Eu,2), DST(0,0), SRC_SWZ(2,0,SWZ_WWWW),
            MOV(DST(8,0),SRC(0,0)), END };
        check_fallback("expp fallback",t,sizeof(t)/4,"expp",WHITE);
    }
    {
        /* texldd with flat gradients: LOD is clamped to level 0, whose
         * texel (0.25,0.25) was filled with RED above. */
        uint32_t t[]={ 0xFFFF0300u, DCL2D(0),
            MOV(DST(0,0),SRC(2,4)),
            TEXI(0x5Du,5), DST(0,0), SRC(0,0), SRC(2,1), SRC(2,2), SRC(10,0),
            MOV(DST(8,0),SRC(0,0)), END };
        float uv[4]={0.25f,0.25f,0,0}, grad[4]={0.125f,0.125f,0,0};
        set_const(4,uv); set_const(1,grad); set_const(2,grad);
        check_fallback("texldd fallback",t,sizeof(t)/4,"texldd",RED);
    }
    {
        /* Minimal synthetic CTAB comment plus hand-written ps_3_0 dcl tokens
         * for input/output registers 0..8.  This vkd3d version cannot resolve
         * input register 9 from that combination (E9022); a shader without a
         * CTAB and without dcl stays an error (negative control in group 6).
         * The wrapper must accept this one documented combination. */
        uint32_t t[]={ 0xFFFF0300u,
            0x0001FFFEu, 0x42415443u, /* comment, one word: CTAB */
            0x0200001Fu, 0x8000000Au, 0x900F0000u,
            0x0200001Fu, 0x8001000Au, 0x900F0001u,
            0x0200001Fu, 0x80000005u, 0x900F0002u,
            0x0200001Fu, 0x80010005u, 0x90070003u,
            0x0200001Fu, 0x80020005u, 0x90070004u,
            0x0200001Fu, 0x80030005u, 0x90070005u,
            0x0200001Fu, 0x80040005u, 0x90070006u,
            0x0200001Fu, 0x80050005u, 0x900F0007u,
            0x0200001Fu, 0x80060005u, 0x90010008u,
            0x0200001Fu, 0x80000000u, 0x90011001u,
            DEF(0,1,0,0,1), MOV(DST(0,0),SRC(2,0)),
            MOV(DST(8,0),SRC(0,0)), END };
        char msl[16384], err[256];
        int rc=d3d9_translate_shader_vkd3d(t,sizeof(t)/4,1,msl,sizeof msl,err,sizeof err);
        ok("v9/CTAB fallback", rc==0 && strstr(err,"v9")!=NULL);
        if (rc || !strstr(err,"v9")) printf("    v9 rc=%d err=%.160s\n", rc, err);
        set_ps(t,sizeof(t)/4,"CreatePixelShader(v9/CTAB)");
        CLEAR; DRAW; expect("v9/CTAB fallback draws red", RED);
    }

    printf("test_d3d9_shader_spirv_features: %s (%d failures)\n",
           fails ? "FAILED" : "OK", fails);
    return fails != 0;
}
#endif
