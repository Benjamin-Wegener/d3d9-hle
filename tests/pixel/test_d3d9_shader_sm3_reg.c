/* SM3 register/semantics pixel tests on real Metal. All expected values come
 * from the public D3D9 register rules and the constants we set, never from
 * the translator's output. */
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
static void ok(const char *w,int c){ printf("  [%s] %s\n",c?"PASS":"FAIL",w); if(!c) fails++; }
static uint32_t call(const char *n,int c,const uint32_t *a){ return hle_call_guest(hle_resolve(n),c,a); }
#define A(p) hle_va(p)
#define W 32
#define H 32
#define REG(t,n) ((((uint32_t)(t)&7u)<<28u)|((((uint32_t)(t)>>3u)&3u)<<11u)|(uint32_t)(n))
#define DST(t,n) (0x80000000u|REG(t,n)|(0xFu<<16u))
/* Destination modifier lives in bits 20..23 (D3DSP_DSTMOD_SHIFT); the write
 * mask stays in bits 16..19. _sat=1, _pp=2, _centroid=4. */
#define DSTM(t,n,m) (0x80000000u|REG(t,n)|(0xFu<<16u)|((uint32_t)(m)<<20u))
#define SRC(t,n) (REG(t,n)|(0xE4u<<16u))
/* D3DSHADER source modifiers live in bits 24..27; bits 16..23 stay the
 * swizzle. Keep D3DSP_NOSWIZZLE (0xE4) so only the modifier changes. */
#define SRCM(t,n,m) (REG(t,n)|(0xE4u<<16u)|((uint32_t)(m)<<24u))
#define END 0x0000FFFFu

static void *G_copy(const void *s,size_t n){ void *p=hle_alloc((uint32_t)n); memcpy(p,s,n); return p; }
static uint32_t pixel(void){ uint32_t p=0; hle_d3d9_metal_read_pixels(8,8,1,1,&p,4); return p; }
static void expect(const char *w,uint32_t want){ uint32_t g=pixel(); ok(w,g==want); if(g!=want) printf("    got 0x%08X want 0x%08X\n",g,want); }

int main(void){
    setvbuf(stdout,NULL,_IONBF,0);
    recomp_host_init(); win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable()!=0){ ok("Metal",0); return 1; }
    uint32_t d3d9=call("Direct3DCreate9",1,(uint32_t[]){32});
    D3DPRESENT_PARAMETERS *pp=(D3DPRESENT_PARAMETERS*)hle_alloc(sizeof(*pp));
    memset(pp,0,sizeof(*pp)); pp->BackBufferWidth=W; pp->BackBufferHeight=H;
    pp->BackBufferFormat=D3DFMT_A8R8G8B8; pp->BackBufferCount=1; pp->Windowed=1;
    uint32_t *pd=(uint32_t*)hle_alloc(4); *pd=0;
    ok("CreateDevice",call("IDirect3D9::CreateDevice",7,
       (uint32_t[]){d3d9,0,D3DDEVTYPE_HAL,0,D3DCREATE_HARDWARE_VERTEXPROCESSING,A(pp),A(pd)})==D3D_OK && *pd);
    uint32_t dev=*pd;
    uint32_t *pvs=(uint32_t*)hle_alloc(4), *pps=(uint32_t*)hle_alloc(4);

    /* VS passthrough with 10 FLOAT4 inputs -> v0..v9 available to the PS. */
    uint32_t vs[]={ 0xFFFE0300u, 0x02000001u, DST(4,0), SRC(1,0),
                      0x02000001u, DST(6,9), SRC(1,9), END };  /* oT9 = v9 */
    uint32_t *gv=(uint32_t*)hle_alloc(sizeof vs); memcpy(gv,vs,sizeof vs);
    ok("CreateVertexShader",call("IDirect3DDevice9::CreateVertexShader",3,(uint32_t[]){dev,A(gv),A(pvs)})==D3D_OK && *pvs);
    call("IDirect3DDevice9::SetVertexShader",2,(uint32_t[]){dev,*pvs});
    uint8_t *decl=(uint8_t*)hle_alloc(11*8); memset(decl,0,11*8);
    for(int i=0;i<10;i++){ uint8_t *e=decl+i*8; ((uint16_t*)e)[1]=i*16; e[4]=3; e[6]=i<8?0:5; }
    uint8_t *end=decl+10*8; ((uint16_t*)end)[0]=0xFF; end[4]=17;
    uint32_t *pdecl=(uint32_t*)hle_alloc(4);
    ok("CreateVertexDeclaration v0..v9",call("IDirect3DDevice9::CreateVertexDeclaration",3,
       (uint32_t[]){dev,A(decl),A(pdecl)})==D3D_OK && *pdecl);
    call("IDirect3DDevice9::SetVertexDeclaration",2,(uint32_t[]){dev,*pdecl});
    /* Translated ABI: 16 float4 (256 bytes) per vertex. */
    const uint32_t stride=256; uint32_t bytes=6*stride;
    uint32_t *pvb=(uint32_t*)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer",7,(uint32_t[]){dev,bytes,0,0,D3DPOOL_MANAGED,A(pvb),0});
    uint32_t vb=*pvb; uint32_t *ppd=(uint32_t*)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock",5,(uint32_t[]){vb,0,bytes,A(ppd),0});
    uint8_t *base=(uint8_t*)hle_ptr(*ppd);
    const float quad[6][2]={{ -1,1},{1,1},{-1,-1},{-1,-1},{1,1},{1,-1}};
    for(int i=0;i<6;i++){ float *q=(float*)(base+i*stride);
        q[0]=quad[i][0]; q[1]=quad[i][1]; q[2]=0.5f; q[3]=1;
        for(int k=4;k<64;k++) q[k]=(float)k/100.0f;   /* v1..v9 nonzero, distinct */
    }
    call("IDirect3DVertexBuffer9::Unlock",1,(uint32_t[]){vb});
    call("IDirect3DDevice9::SetStreamSource",5,(uint32_t[]){dev,0,vb,0,stride});

    #define PS(toks,name) do{ \
        char _msl[32768], _err[256]; \
        ok(name " (translate)", d3d9_translate_shader_to_msl((toks), sizeof(toks)/sizeof((toks)[0]), 1, _msl, sizeof _msl, _err, sizeof _err) == 0); \
        uint32_t *_g=(uint32_t*)hle_alloc(sizeof(toks)); memcpy(_g,(toks),sizeof(toks)); \
        ok(name,call("IDirect3DDevice9::CreatePixelShader",3,(uint32_t[]){dev,A(_g),A(pps)})==D3D_OK && *pps); \
        call("IDirect3DDevice9::SetPixelShader",2,(uint32_t[]){dev,*pps}); }while(0)
    #define DRAW do{ uint32_t z; float one=1; memcpy(&z,&one,4); \
        call("IDirect3DDevice9::Clear",7,(uint32_t[]){dev,0,0,3,0xFF000000u,z,0}); \
        call("IDirect3DDevice9::BeginScene",1,(uint32_t[]){dev}); \
        call("IDirect3DDevice9::DrawPrimitive",4,(uint32_t[]){dev,4,0,2}); \
        call("IDirect3DDevice9::EndScene",1,(uint32_t[]){dev}); }while(0)

    /* 3. SetPixelShaderConstantI feeds ifc: i0.x = 1, c0.x = 0.5 -> GE true. */
    {
        int32_t iv[4]={1,0,0,0}; float cf[4]={0.5f,0,0,0};
        call("IDirect3DDevice9::SetPixelShaderConstantI",4,(uint32_t[]){dev,0,A(G_copy(iv,16)),1});
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,0,A(G_copy(cf,16)),1});
        float green[4]={0,1,0,1}, red[4]={1,0,0,1};
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,1,A(G_copy(green,16)),1});
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,2,A(G_copy(red,16)),1});
        uint32_t t[]={0xFFFF0300u,
            0x02000029u|(3u<<16), SRC(7,0), SRC(2,0),   /* ifc_ge i0.x, c0.x */
            0x02000001u, DST(0,0), SRC(2,1),
            0x0000002Au, 0x02000001u, DST(0,0), SRC(2,2), 0x0000002Bu,
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(t,"CreatePixelShader(SetConstantI + ifc)"); DRAW;
        expect("int constant ifc -> green", 0xFF00FF00u);
    }
    /* 4. SetPixelShaderConstantB + if b0: TRUE -> green (no defb override). */
    {
        int32_t bv[4]={1,0,0,0}; float green[4]={0,1,0,1}, red[4]={1,0,0,1};
        call("IDirect3DDevice9::SetPixelShaderConstantB",4,(uint32_t[]){dev,0,A(G_copy(bv,16)),1});
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,1,A(G_copy(green,16)),1});
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,2,A(G_copy(red,16)),1});
        uint32_t t[]={0xFFFF0300u,
            0x01000028u, SRC(14,0),              /* if b0 (from SetPixelShaderConstantB) */
            0x02000001u, DST(0,0), SRC(2,1),
            0x0000002Au,
            0x02000001u, DST(0,0), SRC(2,2),
            0x0000002Bu,
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(t,"CreatePixelShader(SetConstantB + if b0)"); DRAW;
        expect("bool constant if -> green", 0xFF00FF00u);
    }
    /* 5. Source modifiers abs (mod 11) and neg (mod 1), each with a value that
     * distinguishes it from absneg (mod 12) / none after the 8-bit clamp:
     * abs(c1=-0.5)=0.5 -> 0x80; neg(c2=-0.5)=0.5, +c3(0.5) -> 1.0 (red). */
    {
        float c1[4]={-0.5f,0,0,1}, c2[4]={-0.5f,0,0,1}, c3[4]={0.5f,0,0,1};
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,1,A(G_copy(c1,16)),1});
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,2,A(G_copy(c2,16)),1});
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,3,A(G_copy(c3,16)),1});
        uint32_t ta[]={0xFFFF0300u,
            0x02000001u, DST(0,0), SRCM(2,1,11),   /* mov r0, abs(c1) */
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(ta,"CreatePixelShader(abs modifier)"); DRAW;
        expect("abs(-0.5) = 0.5", 0xFF800000u);
        uint32_t tn[]={0xFFFF0300u,
            0x02000001u, DST(0,0), SRCM(2,2,1),    /* mov r0, neg(c2=-0.5) -> r0.x=0.5 */
            0x03000002u, DST(0,0), SRC(0,0), SRC(2,3), /* add r0, r0, c3=(0.5) -> r0.x=1.0 */
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(tn,"CreatePixelShader(neg modifier)"); DRAW;
        expect("neg(-0.5)+0.5 = 1.0 (red)", 0x00FF0000u);
    }
    /* 6. _sat destination modifier, made observable by chaining: the 8-bit
     * framebuffer clamps anyway, so a direct mov_sat would be a false OK.
     * c1.y=-0.5, c2=(0,0.5,0,1): mov_sat r1,c1 -> r1.y=0; add r0,r1,c2 ->
     * r0.y=0.5 (green 0x80). Without _sat r1.y=-0.5 -> r0.y=0 (black). */
    {
        float c1[4]={0,-0.5f,0,0}, c2[4]={0,0.5f,0,1};
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,1,A(G_copy(c1,16)),1});
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,2,A(G_copy(c2,16)),1});
        uint32_t t[]={0xFFFF0300u,
            0x02000001u, DSTM(0,1,1), SRC(2,1),        /* mov_sat r1, c1 */
            0x03000002u, DST(0,0), SRC(0,1), SRC(2,2), /* add r0, r1, c2 (len=3) */
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(t,"CreatePixelShader(_sat modifier)"); DRAW;
        expect("_sat clamps -0.5 to 0 before the add", 0xFF008000u);
    }
    /* 7. oC0 is the one bound render target: a constant colour reaches it. */
    {
        float gold[4]={1.0f,0.84f,0.0f,1.0f};
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,0,A(G_copy(gold,16)),1});
        uint32_t t[]={0xFFFF0300u,
            0x02000001u, DST(8,0), SRC(2,0),   /* mov oC0, c0 */
            END};
        PS(t,"CreatePixelShader(oC0 writes the target)"); DRAW;
        expect("oC0 reaches the render target", 0xFFFFD600u); /* 1.0,0.84,0 -> 255,214,0 */
    }
    /* 8. vFace is populated with +/-1; abs (mod 11) makes it 1 for either
     * winding (absneg would give -1 -> clamp 0). */
    {
        uint32_t t[]={0xFFFF0300u,
            0x02000001u, DST(0,0), SRCM(17,1,11),   /* mov r0, abs(vFace) */
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(t,"CreatePixelShader(vFace populated)"); DRAW;
        expect("abs(vFace) is 1 for either winding", 0xFFFFFFFFu);
    }
    /* 9. _pp (precise) destination modifier is accepted and does not change the
     * result for a constant move. */
    {
        float cyan[4]={0.0f,1.0f,1.0f,1.0f};
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,0,A(G_copy(cyan,16)),1});
        uint32_t t[]={0xFFFF0300u,
            0x02000001u, DSTM(0,0,2), SRC(2,0),   /* mov_pp r0, c0 */
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(t,"CreatePixelShader(_pp modifier)"); DRAW;
        expect("_pp mov keeps the constant colour", 0xFF00FFFFu);
    }
    /* 10. _centroid (dest-modifier bit 4) is accepted and renders the constant
     * unchanged; its interpolation semantics (center vs centroid) are not
     * pixel-distinguishable for a non-edge sample. */
    {
        float magenta[4]={1.0f,0.0f,1.0f,1.0f};
        call("IDirect3DDevice9::SetPixelShaderConstantF",4,(uint32_t[]){dev,0,A(G_copy(magenta,16)),1});
        uint32_t t[]={0xFFFF0300u,
            0x02000001u, DSTM(0,0,4), SRC(2,0),   /* mov r0, c0 with _centroid */
            0x02000001u, DST(8,0), SRC(0,0), END};
        PS(t,"CreatePixelShader(_centroid accepted)"); DRAW;
        expect("_centroid mov keeps the constant colour", 0xFFFF00FFu);
    }
    {
        uint32_t mrt[]={0xFFFF0300u,0x02000001u,DST(8,1),SRC(2,0),END};
        uint32_t *_g=(uint32_t*)hle_alloc(sizeof(mrt)); memcpy(_g,mrt,sizeof(mrt));
        ok("oC1 CreatePixelShader rejected",
           call("IDirect3DDevice9::CreatePixelShader",3,(uint32_t[]){dev,A(_g),A(pps)})==D3DERR_INVALIDCALL);
        uint32_t dep[]={0xFFFF0300u,0x02000001u,DST(9,0),SRC(2,0),END};
        uint32_t *_d=(uint32_t*)hle_alloc(sizeof(dep)); memcpy(_d,dep,sizeof(dep));
        ok("oDepth CreatePixelShader rejected",
           call("IDirect3DDevice9::CreatePixelShader",3,(uint32_t[]){dev,A(_d),A(pps)})==D3DERR_INVALIDCALL);
    }

    printf(fails==0?"test_d3d9_shader_sm3_reg: OK\n":"test_d3d9_shader_sm3_reg: FAILED\n");
    return fails!=0;
}
