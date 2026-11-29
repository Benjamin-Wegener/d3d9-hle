/* SM3 texture instructions on real Metal. Every expected colour is fixed from
 * public D3D9/MSL sampling semantics and the texel data written below, never
 * from the translator's generated code. Each expectation is preceded by its
 * own CLEAR + DRAW with the shader under test, so a missing draw cannot leave
 * a previous test's pixel in place. */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_internal.h"
#include "d3d9_shader.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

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

/* D3D9 shader token encoding, from the public D3DSHADER* documentation. */
#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DSTM(t,n,m) (0x80000000u|REG(t,n)|((uint32_t)(m)<<16u))
#define DST(t,n) DSTM(t,n,0xFu)
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))          /* .xyzw */
#define END 0x0000FFFFu
#define OP_MOV ((2u<<24u)|0x01u)
#define OP_ADD ((3u<<24u)|0x02u)
#define OP_MUL ((3u<<24u)|0x05u)
#define OP_ABS ((2u<<24u)|0x23u)
#define MOV(d,s) OP_MOV, (d), (s)
#define MUL(d,a,b) OP_MUL, (d), (a), (b)
#define ADD(d,a,b) OP_ADD, (d), (a), (b)
#define DCL2D(s) 0x0200001Fu, (2u<<27u), DST(10,(s))
#define DCLCUBE(s) 0x0200001Fu, (3u<<27u), DST(10,(s))
#define DCLVOL(s) 0x0200001Fu, (4u<<27u), DST(10,(s))
#define TEXI(op,n) ((uint32_t)(n)<<24u)|(uint32_t)(op)
#define TEXLD_PROJ 0x00010000u
#define TEXLD_BIAS 0x00020000u
#define DSX ((2u<<24u)|0x5Bu)
#define DSY ((2u<<24u)|0x5Cu)
#define TEXLDD 0x5Du
#define TEXLDL 0x5Fu

/* Independent colours from the texel data, not from any shader output. */
#define RED     0xFFFF0000u
#define GREEN   0xFF00FF00u
#define BLUE    0xFF0000FFu
#define YELLOW  0xFFFFFF00u
#define MAGENTA 0xFFFF00FFu
#define CYAN    0xFF00FFFFu
#define WHITE   0xFFFFFFFFu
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
    /* CreatePixelShader returns D3D_OK even when translation logs a note;
     * check the translator directly so a malformed bytecode cannot pass as
     * a real pixel test with an unchanged render target. */
    char msl[16384], err[256];
    int rc=d3d9_translate_shader_to_msl(t,(uint32_t)words,1,msl,sizeof msl,err,sizeof err);
    uint32_t *g=(uint32_t*)hle_alloc((uint32_t)(words*4)); memcpy(g,t,words*4);
    uint32_t *o=(uint32_t*)hle_alloc(4); *o=0;
    ok(name, rc==0 && call("IDirect3DDevice9::CreatePixelShader",3,(uint32_t[]){dev,A(g),A(o)})==D3D_OK && *o);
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

    /* 2x2 2D texture with a full mip chain.
     * level 0: (0,0)=red (1,0)=green (0,1)=blue (1,1)=yellow
     * level 1: magenta, everywhere. */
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

    /* 2x2 cube: face 0 (+X)=red, 1 (-X)=green, 2 (+Y)=blue,
     * 3 (-Y)=yellow, 4 (+Z)=magenta, 5 (-Z)=cyan. */
    uint32_t cube=0;
    {
        uint32_t *p=(uint32_t*)hle_alloc(4); *p=0;
        ok("CreateCubeTexture 2x2", call("IDirect3DDevice9::CreateCubeTexture",8,
            (uint32_t[]){dev,2,1,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,A(p),0})==D3D_OK && *p);
        cube=*p;
        const uint32_t faces[6]={RED,GREEN,BLUE,YELLOW,MAGENTA,CYAN};
        D3DLOCKED_RECT *lr=(D3DLOCKED_RECT*)hle_alloc(sizeof(*lr));
        for (uint32_t f=0; f<6; f++) {
            ok("cube LockRect", call("IDirect3DCubeTexture9::LockRect",6,
                (uint32_t[]){cube,f,0,A(lr),0,0})==D3D_OK && lr->pBits!=0);
            uint32_t *bits=(uint32_t*)hle_ptr(lr->pBits);
            for (int y=0;y<2;y++) for (int x=0;x<2;x++)
                *(uint32_t*)((uint8_t*)bits+(size_t)y*lr->Pitch+(size_t)x*4)=faces[f];
            call("IDirect3DCubeTexture9::UnlockRect",3,(uint32_t[]){cube,f,0});
        }
    }

    /* 2x2x2 volume: z slice 0 = red, slice 1 = magenta. */
    uint32_t vol=0;
    {
        uint32_t *p=(uint32_t*)hle_alloc(4); *p=0;
        ok("CreateVolumeTexture 2x2x2", call("IDirect3DDevice9::CreateVolumeTexture",10,
            (uint32_t[]){dev,2,2,2,1,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,A(p),0})==D3D_OK && *p);
        vol=*p;
        D3DLOCKED_BOX *lb=(D3DLOCKED_BOX*)hle_alloc(sizeof(*lb));
        ok("volume LockBox", call("IDirect3DVolumeTexture9::LockBox",5,
            (uint32_t[]){vol,0,A(lb),0,0})==D3D_OK && lb->pBits!=0);
        const uint32_t slices[2]={RED,MAGENTA};
        for (int z=0;z<2;z++) for (int y=0;y<2;y++) for (int x=0;x<2;x++)
            *(uint32_t*)((uint8_t*)hle_ptr(lb->pBits)+(size_t)z*lb->SlicePitch+
                         (size_t)y*lb->RowPitch+(size_t)x*4)=slices[z];
        call("IDirect3DVolumeTexture9::UnlockBox",2,(uint32_t[]){vol,0});
    }

    /* Bind each texture to its own sampler slot. The backend binds fragment
     * textures for all 16 slots (g_samplers[0..15]). */
    for (unsigned i=0;i<16;i++)
        call("IDirect3DDevice9::SetTexture",3,(uint32_t[]){dev,i,tex});

    /* VS 3.0: oPos = v0, oT1 = v1. TEXCOORD0 is interpolated over the quad,
     * from (0,0) top-left to (1,1) bottom-right. */
    {
        uint32_t vs[]={ 0xFFFE0300u, MOV(DST(4,0),SRC(1,0)), MOV(DST(6,1),SRC(1,1)), END };
        uint32_t *g=(uint32_t*)hle_alloc(sizeof vs); memcpy(g,vs,sizeof vs);
        uint32_t *p=(uint32_t*)hle_alloc(4); *p=0;
        ok("CreateVertexShader vs_3_0 passthrough", call("IDirect3DDevice9::CreateVertexShader",3,
            (uint32_t[]){dev,A(g),A(p)})==D3D_OK && *p);
        call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,*p});
    }
    uint8_t *decl=(uint8_t*)hle_alloc(24); memset(decl,0,24);
    decl[4]=3; decl[6]=0;                       /* POSITION0 FLOAT4 -> v0 */
    uint8_t *e1=decl+8; ((uint16_t*)e1)[1]=32; e1[4]=1; e1[6]=5; /* TEXCOORD0 FLOAT2 -> v1 */
    uint8_t *e2=decl+16; ((uint16_t*)e2)[0]=0xFF; e2[4]=17;
    uint32_t *pdecl=(uint32_t*)hle_alloc(4);
    ok("CreateVertexDeclaration", call("IDirect3DDevice9::CreateVertexDeclaration",3,
        (uint32_t[]){dev,A(decl),A(pdecl)})==D3D_OK && *pdecl);
    call("IDirect3DDevice9::SetVertexDeclaration",2,(uint32_t[]){dev,*pdecl});

    const uint32_t stride=256;  /* translated-shader ABI: 16 float4 per vertex */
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

    /* ---- 0. control: the quad really draws and a constant reaches oC0. ---- */
    {
        float one[4]={1,1,1,1}; set_const(0,one);
        uint32_t t[]={ 0xFFFF0300u, MOV(DST(8,0),SRC(2,0)), END };
        MAKE_PS(t,"CreatePixelShader(white control)");
        CLEAR; DRAW; expect("control quad draws white", WHITE);
    }

    /* ---- 1. texld 2D: constant UV (0.25,0.25) -> level0 red. ---- */
    {
        float c[4]={0.25f,0.25f,0.0f,0.0f}; set_const(4,c);
        uint32_t t[]={ 0xFFFF0300u, DCL2D(0), MOV(DST(0,0),SRC(2,4)),
                       TEXI(0x42,3), DST(0,0), SRC(0,0), SRC(10,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        MAKE_PS(t,"CreatePixelShader(texld)");
        CLEAR; DRAW; expect("texld UV(0.25,0.25) -> level0 red", RED);
    }

    /* ---- 2. texldp: coordinate = (x/w,y/w).
     *   c4=(0.5,0.5,0,2) -> (0.25,0.25) -> red.
     *   c4=(0.5,0.5,0,1) -> (0.5,0.5) -> yellow (the counter-case). ---- */
    {
        uint32_t t[]={ 0xFFFF0300u, DCL2D(0), MOV(DST(0,0),SRC(2,4)),
                       TEXI(0x42|TEXLD_PROJ,3), DST(0,0), SRC(0,0), SRC(10,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        MAKE_PS(t,"CreatePixelShader(texldp)");
        float c[4]={0.5f,0.5f,0.0f,2.0f}; set_const(4,c);
        CLEAR; DRAW; expect("texldp w=2 -> UV(0.25,0.25) red", RED);
        c[3]=1.0f; set_const(4,c);
        CLEAR; DRAW; expect("texldp w=1 -> UV(0.5,0.5) yellow", YELLOW);
    }

    /* ---- 3. texldb: bias adds to the computed LOD. Flat UV gives LOD 0;
     *   bias 0 -> level 0 red, bias 1 -> level 1 magenta. ---- */
    {
        uint32_t t[]={ 0xFFFF0300u, DCL2D(0), MOV(DST(0,0),SRC(2,4)),
                       TEXI(0x42|TEXLD_BIAS,3), DST(0,0), SRC(0,0), SRC(10,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        MAKE_PS(t,"CreatePixelShader(texldb)");
        float c[4]={0.25f,0.25f,0.0f,0.0f}; set_const(4,c);
        CLEAR; DRAW; expect("texldb bias 0 -> level0 red", RED);
        c[3]=1.0f; set_const(4,c);
        CLEAR; DRAW; expect("texldb bias 1 -> level1 magenta", MAGENTA);
    }

    /* ---- 4. texldl: explicit LOD in coordinate .w.
     *   LOD 0 -> level0 red, LOD 1 -> level1 magenta. ---- */
    {
        uint32_t t[]={ 0xFFFF0300u, DCL2D(0), MOV(DST(0,0),SRC(2,4)),
                       TEXI(TEXLDL,3), DST(0,0), SRC(0,0), SRC(10,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        MAKE_PS(t,"CreatePixelShader(texldl)");
        float c[4]={0.25f,0.25f,0.0f,0.0f}; set_const(4,c);
        CLEAR; DRAW; expect("texldl LOD 0 -> level0 red", RED);
        c[3]=1.0f; set_const(4,c);
        CLEAR; DRAW; expect("texldl LOD 1 -> level1 magenta", MAGENTA);
    }

    /* ---- 5. texldd: explicit gradients. For a 2x2 texture,
     *   LOD = log2(max(|dU|,|dV|) * 2) (D3D9/OpenGL-style).
     *   gradient 0.125 -> LOD -2 -> clamped level 0 -> red.
     *   gradient 2.0    -> LOD +2 -> clamped level 1 -> magenta. ---- */
    {
        uint32_t t[]={ 0xFFFF0300u, DCL2D(0), MOV(DST(0,0),SRC(2,4)),
                       TEXI(TEXLDD,5), DST(0,0), SRC(0,0), SRC(2,1), SRC(2,2), SRC(10,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        MAKE_PS(t,"CreatePixelShader(texldd)");
        float c[4]={0.25f,0.25f,0.0f,0.0f}; set_const(4,c);
        float small[4]={0.125f,0.125f,0.0f,0.0f}; set_const(1,small); set_const(2,small);
        CLEAR; DRAW; expect("texldd gradient 0.125 -> level0 red", RED);
        float big[4]={2.0f,2.0f,0.0f,0.0f}; set_const(1,big); set_const(2,big);
        CLEAR; DRAW; expect("texldd gradient 2.0 -> level1 magenta", MAGENTA);
    }

    /* ---- 6. dsx / dsy. The quad spans 32 px with u varying along screen x
     *   and v along screen y. dFdx(TEXCOORD0) = (1/32,0,0,0) and
     *   dFdy(TEXCOORD0) = (0,1/32,0,0) up to sign; abs() removes the flip
     *   ambiguity. Scaling by 32 gives (1,0,0,0) / (0,1,0,0); adding alpha 1
     *   gives opaque red / opaque green. Flat z/w derivatives are 0. ---- */
    {
        float scale[4]={32.0f,32.0f,32.0f,32.0f}; set_const(5,scale);
        float alpha[4]={0.0f,0.0f,0.0f,1.0f}; set_const(6,alpha);
        {
            uint32_t t[]={ 0xFFFF0300u,
                DSX, DSTM(0,0,0xFu), SRC(1,1),
                OP_ABS, DSTM(0,0,0xFu), SRC(0,0),
                OP_MUL, DSTM(0,0,0xFu), SRC(0,0), SRC(2,5),
                OP_ADD, DSTM(0,0,0xFu), SRC(0,0), SRC(2,6),
                MOV(DST(8,0),SRC(0,0)), END };
            MAKE_PS(t,"CreatePixelShader(dsx)");
            CLEAR; DRAW; expect("dsx(TEXCOORD0) scaled -> opaque red", RED);
        }
        {
            uint32_t t[]={ 0xFFFF0300u,
                DSY, DSTM(0,0,0xFu), SRC(1,1),
                OP_ABS, DSTM(0,0,0xFu), SRC(0,0),
                OP_MUL, DSTM(0,0,0xFu), SRC(0,0), SRC(2,5),
                OP_ADD, DSTM(0,0,0xFu), SRC(0,0), SRC(2,6),
                MOV(DST(8,0),SRC(0,0)), END };
            MAKE_PS(t,"CreatePixelShader(dsy)");
            CLEAR; DRAW; expect("dsy(TEXCOORD0) scaled -> opaque green", GREEN);
        }
        /* A constant has derivative zero: scaled result is (0,0,0,0), plus
         * alpha 1 -> opaque black. This must fail if dsx ignores its input. */
        {
            float c[4]={0.75f,0.25f,0.5f,1.0f}; set_const(4,c);
            uint32_t t[]={ 0xFFFF0300u,
                DSX, DSTM(0,0,0xFu), SRC(2,4),
                OP_MUL, DSTM(0,0,0xFu), SRC(0,0), SRC(2,5),
                OP_ADD, DSTM(0,0,0xFu), SRC(0,0), SRC(2,6),
                MOV(DST(8,0),SRC(0,0)), END };
            MAKE_PS(t,"CreatePixelShader(dsx constant)");
            CLEAR; DRAW; expect("dsx(constant) -> opaque black", BLACK);
        }
    }

    /* ---- 7. Cube sampler: real sampling, not just a declaration.
     *   direction (1,0.25,0.25) selects +X face (face 0) -> red;
     *   direction (-1,0.25,0.25) selects -X face (face 1) -> green. ---- */
    {
        call("IDirect3DDevice9::SetTexture",3,(uint32_t[]){dev,0,cube});
        uint32_t t[]={ 0xFFFF0300u, DCLCUBE(0), MOV(DST(0,0),SRC(2,4)),
                       TEXI(0x42,3), DST(0,0), SRC(0,0), SRC(10,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        MAKE_PS(t,"CreatePixelShader(dcl_s0 CUBE + texld)");
        float px[4]={1.0f,0.25f,0.25f,0.0f}; set_const(4,px);
        CLEAR; DRAW; expect("cube sample +X face -> red", RED);
        float nx[4]={-1.0f,0.25f,0.25f,0.0f}; set_const(4,nx);
        CLEAR; DRAW; expect("cube sample -X face -> green", GREEN);
        call("IDirect3DDevice9::SetTexture",3,(uint32_t[]){dev,0,tex});
    }

    /* ---- 8. Volume sampler: real sampling. z=0.25 -> slice 0 red;
     *   z=0.75 -> slice 1 magenta. IDirect3DDevice9::SetTexture currently
     *   routes volume objects through the 2D texture context (outside this
     *   task's editable files), so bind the already-created Metal volume
     *   texture directly; the sampling itself still uses the real backend. ---- */
    {
        d3d9_volumetexture_ctx_t *vc=(d3d9_volumetexture_ctx_t*)OBJ_CTX(vol);
        ok("volume GPU texture exists", vc && vc->gpu_tex!=NULL);
        hle_d3d9_metal_set_sampler(0,vc->gpu_tex);
        uint32_t t[]={ 0xFFFF0300u, DCLVOL(0), MOV(DST(0,0),SRC(2,4)),
                       TEXI(0x42,3), DST(0,0), SRC(0,0), SRC(10,0),
                       MOV(DST(8,0),SRC(0,0)), END };
        MAKE_PS(t,"CreatePixelShader(dcl_s0 VOLUME + texld)");
        float z0[4]={0.25f,0.25f,0.25f,0.0f}; set_const(4,z0);
        CLEAR; DRAW; expect("volume sample z=0.25 -> slice0 red", RED);
        float z1[4]={0.25f,0.25f,0.75f,0.0f}; set_const(4,z1);
        CLEAR; DRAW; expect("volume sample z=0.75 -> slice1 magenta", MAGENTA);
        d3d9_texture_ctx_t *tc=(d3d9_texture_ctx_t*)OBJ_CTX(tex);
        hle_d3d9_metal_set_sampler(0,tc->gpu_tex);
    }

    /* ---- 9. s0..s15: each sampler is declared, sampled and pixel-verified.
     *   The same red level0 texel is bound to every stage. ---- */
    {
        float uv[4]={0.25f,0.25f,0.0f,0.0f}; set_const(4,uv);
        for (unsigned s=0;s<16;s++) {
            uint32_t t[]={ 0xFFFF0300u, DCL2D(s), MOV(DST(0,0),SRC(2,4)),
                           TEXI(0x42,3), DST(0,0), SRC(0,0), SRC(10,(s)),
                           MOV(DST(8,0),SRC(0,0)), END };
            char name[64]; snprintf(name,sizeof name,"CreatePixelShader(dcl_2d s%u)",s);
            MAKE_PS(t,name);
            CLEAR; DRAW;
            snprintf(name,sizeof name,"sampler s%u pixel",s);
            expect(name,RED);
        }
    }

    /* ---- 10. Honest errors for features the backend cannot execute. ---- */
    {
        /* Vertex texture fetch needs Metal vertex-texture binding, which this
         * backend does not implement. The translator must fail, not emit a
         * shader that silently samples an unbound texture. */
        uint32_t vs[]={ 0xFFFE0300u, MOV(DST(4,0),SRC(1,0)),
                        MOV(DST(0,0),SRC(2,4)),
                        TEXI(TEXLDL,3), DST(0,0), SRC(0,0), SRC(10,4), END };
        char msl[16384], err[256];
        int rc=d3d9_translate_shader_to_msl(vs,sizeof vs/sizeof vs[0],0,
                                            msl,sizeof msl,err,sizeof err);
        ok("vs_3_0 vertex texture fetch rejected by translator", rc!=0);
        ok("vertex texture failure is logged in err", strstr(err,"vertex texture")!=NULL);
        if (rc==0) printf("    translator said: %s\n", msl);
        else printf("    translator error: %s\n", err);
        /* Sampler s16 is outside the documented s0..s15 range. */
        uint32_t ps[]={ 0xFFFF0300u, DCL2D(16), MOV(DST(8,0),SRC(2,0)), END };
        rc=d3d9_translate_shader_to_msl(ps,sizeof ps/sizeof ps[0],1,
                                        msl,sizeof msl,err,sizeof err);
        ok("dcl s16 rejected", rc!=0);
        ok("s16 failure is logged in err", strstr(err,"sampler")!=NULL || strstr(err,"register")!=NULL);
    }

    printf(fails==0 ? "test_d3d9_shader_sm3_tex: OK\n" : "test_d3d9_shader_sm3_tex: FAILED\n");
    return fails!=0;
}
