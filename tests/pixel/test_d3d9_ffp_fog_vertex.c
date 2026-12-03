/* Fixed-function fog distance tests with hand-computed D3D9 expectations.
 *
 * Public sources (no game/MS DLL reverse engineering):
 *   https://learn.microsoft.com/en-us/windows/win32/direct3d9/fog-formulas
 *   https://learn.microsoft.com/en-us/windows/win32/direct3d9/vertex-fog
 *   https://learn.microsoft.com/en-us/windows/win32/direct3d9/pixel-fog
 *
 * Fog Formulas: d is |z_camera| for non-range vertex fog and the camera-to-
 * vertex distance for range fog. Vertex Fog: range fog exists only with the
 * Direct3D transform+lighting engine. Pixel Fog: an affine projection (fourth
 * column 0,0,0,1) uses device-space z, a compliant perspective projection
 * uses eye-relative w; there is no per-pixel range fog.
 *
 * The generated MSL is run on the real Metal backend. Each case clears black
 * (fog colour black, vertex colour white), so the grey level is exactly the
 * fog factor f rounded to 8 bits. All expected values below are computed from
 * the public formulas and the chosen matrices - never from a rendered image.
 */
#include "test_d3d9_common.h"
#include "d3d9_ffp.h"

#define W 32u
#define H 32u
#define TOL 3u

/* Public D3DRENDERSTATETYPE values used by the device-layer cases below. */
#define RS_FOGENABLE       28u
#define RS_FOGCOLOR        34u
#define RS_FOGTABLEMODE    35u
#define RS_FOGSTART        36u
#define RS_FOGEND          37u
#define RS_RANGEFOGENABLE  48u
#define RS_FOGVERTEXMODE  140u
#define XFORM_WORLD       256u
#define XFORM_VIEW          2u
#define XFORM_PROJECTION    3u

typedef struct { float x, y, z, w; } VtxPos;
typedef struct { float x, y, z; uint32_t color; } DevVtx;

static void identity(float m[16]) {
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

/* Row-major D3D matrix. With input w=1: clip.z = zs*z + zo, clip.w = 1. */
static void affine_proj(float m[16], float sx, float sy, float zs, float zo) {
    identity(m);
    m[0] = sx; m[5] = sy; m[10] = zs; m[14] = zo;
}

/* Compliant perspective matrix: clip.z = z - 0.1, clip.w = z. */
static void perspective_proj(float m[16]) {
    identity(m);
    m[0] = 2.0f; m[5] = 2.0f;
    m[10] = 1.0f; m[11] = 1.0f; m[14] = -0.1f; m[15] = 0.0f;
}

static uint32_t gray(float f) {
    return (uint32_t)(f * 255.0f + 0.5f);
}

static int close_enough(uint32_t got, uint32_t want) {
    return got + TOL >= want && want + TOL >= got;
}

static uint32_t run_case(const char *name, const d3d9_ffp_desc_t *d,
                         const VtxPos *v, uint32_t nv, uint32_t x, uint32_t y,
                         uint32_t want) {
    char *msl = NULL;
    size_t len = 0;
    const char *err = NULL;
    char generated[128];
    snprintf(generated, sizeof generated, "generate: %s", name);
    ok(generated, d3d9_ffp_generate(d, &msl, &len, &err) == 0 && msl != NULL);
    if (!msl) { if (err) printf("    %s\n", err); return 0; }

    void *pipe = hle_d3d9_metal_create_pipeline(msl, msl);
    ok("metal pipeline", pipe != NULL);
    if (!pipe) { free(msl); return 0; }

    ffp_uniforms_payload_t u;
    memset(&u, 0, sizeof u);
    memcpy(u.mvp, d->proj_matrix, sizeof u.mvp);
    memcpy(u.world, d->world_matrix, sizeof u.world);
    memcpy(u.view, d->view_matrix, sizeof u.view);
    memcpy(u.proj, d->proj_matrix, sizeof u.proj);
    u.fogColor[3] = 1.0f;
    u.fogStart = d->fog_start;
    u.fogEnd = d->fog_end;
    u.fogDensity = d->fog_density;
    u.viewportXYWH[2] = (float)W;
    u.viewportXYWH[3] = (float)H;
    hle_d3d9_metal_set_ffp_uniforms(&u, sizeof u);

    D3DVERTEXELEMENT9 decl[2];
    memset(decl, 0, sizeof decl);
    decl[0].Type = D3DDECLTYPE_FLOAT4;
    decl[0].Usage = D3DDECLUSAGE_POSITION;
    decl[1].Stream = 0xFF;
    decl[1].Type = D3DDECLTYPE_UNUSED;
    hle_d3d9_metal_set_vertex_decl(decl, 2);
    hle_d3d9_metal_set_vertex_stream0(0, (uint32_t)sizeof(VtxPos));

    void *vb = hle_d3d9_metal_create_buffer((uint32_t)(sizeof(VtxPos) * nv), 0);
    ok("vertex buffer", vb != NULL);
    if (vb) {
        hle_d3d9_metal_upload_buffer(vb, 0, v, (uint32_t)(sizeof(VtxPos) * nv));
        int32_t scissor[4] = { 0, 0, (int32_t)W, (int32_t)H };
        hle_d3d9_metal_set_render_state(0, 1, 0, 0, 0, 1, 1, 0, scissor, 0xFu);
        hle_d3d9_metal_clear(D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xFF000000u, 1.0f, 0);
        hle_d3d9_metal_begin_scene();
        hle_d3d9_metal_draw(D3DPT_TRIANGLESTRIP, 0, nv, pipe, vb, (uint32_t)sizeof(VtxPos));
        hle_d3d9_metal_end_scene();
        uint32_t got = 0;
        hle_d3d9_metal_read_pixels(x, y, 1, 1, &got, 4);
        uint32_t grey = got & 0xFFu; /* readback is BGRA8 */
        ok(name, close_enough(grey, want));
        if (!close_enough(grey, want))
            printf("    got 0x%08X (grey %u) want grey %u (f=%.4f)\n", got, grey, want, want / 255.0f);
        hle_d3d9_metal_destroy_buffer(vb);
    }
    hle_d3d9_metal_destroy_pipeline(pipe);
    free(msl);
    return 0;
}

static void set_rs_u32(uint32_t dev, uint32_t state, uint32_t value) {
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, state, value });
}
static void set_rs_f32(uint32_t dev, uint32_t state, float value) {
    uint32_t u; memcpy(&u, &value, 4); set_rs_u32(dev, state, u);
}

/* One full D3D9 device-layer fog draw.  The affine projection keeps its
 * fourth column at (0,0,0,1); zs scales camera z into NDC z.  With zs=0.5 and
 * z_eye=1.5 the NDC depth is 0.75 while |z_eye| is 1.5, so vertex fog and
 * table fog produce different, hand-computable grey levels. */
static void run_device_case(uint32_t dev, const char *name, float zs, float zeye,
                            uint32_t table_mode, uint32_t vertex_mode,
                            uint32_t range, float fog_start, float fog_end,
                            uint32_t want) {
    D3DMATRIX ident, proj;
    memset(&ident, 0, sizeof ident);
    ident.m[0][0] = ident.m[1][1] = ident.m[2][2] = ident.m[3][3] = 1.0f;
    memset(&proj, 0, sizeof proj);
    proj.m[0][0] = 1.0f; proj.m[1][1] = 1.0f;
    proj.m[2][2] = zs;
    proj.m[3][3] = 1.0f;
    call("IDirect3DDevice9::SetTransform", 3,
         (uint32_t[]){ dev, XFORM_WORLD, A(G_copy(&ident, sizeof ident)) });
    call("IDirect3DDevice9::SetTransform", 3,
         (uint32_t[]){ dev, XFORM_VIEW, A(G_copy(&ident, sizeof ident)) });
    call("IDirect3DDevice9::SetTransform", 3,
         (uint32_t[]){ dev, XFORM_PROJECTION, A(G_copy(&proj, sizeof proj)) });

    set_rs_u32(dev, RS_FOGENABLE, 1);
    set_rs_u32(dev, RS_FOGCOLOR, 0xFF000000u);   /* black fog, white vertices */
    set_rs_u32(dev, RS_FOGTABLEMODE, table_mode);
    set_rs_u32(dev, RS_FOGVERTEXMODE, vertex_mode);
    set_rs_u32(dev, RS_RANGEFOGENABLE, range);
    set_rs_f32(dev, RS_FOGSTART, fog_start);
    set_rs_f32(dev, RS_FOGEND, fog_end);

    DevVtx v[4] = {
        { -1.0f, -1.0f, zeye, 0xFFFFFFFFu },
        {  1.0f, -1.0f, zeye, 0xFFFFFFFFu },
        {  1.0f,  1.0f, zeye, 0xFFFFFFFFu },
        { -1.0f,  1.0f, zeye, 0xFFFFFFFFu }
    };
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7,
         (uint32_t[]){ dev, (uint32_t)sizeof v, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    ok("device-layer vertex buffer", *pVB != 0);
    if (*pVB) {
        uint32_t *pData = (uint32_t *)hle_alloc(4);
        call("IDirect3DVertexBuffer9::Lock", 5,
             (uint32_t[]){ *pVB, 0, (uint32_t)sizeof v, A(pData), 0 });
        memcpy(hle_ptr(*pData), v, sizeof v);
        call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
        call("IDirect3DDevice9::SetStreamSource", 5,
             (uint32_t[]){ dev, 0, *pVB, 0, (uint32_t)sizeof(DevVtx) });
        call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x002u | 0x040u });
        clear(dev, 0xFF000000u, 1, 1.0f);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        call("IDirect3DDevice9::DrawPrimitive", 4,
             (uint32_t[]){ dev, D3DPT_TRIANGLEFAN, 0, 2 });
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        uint32_t pixels[W * H];
        read_all(pixels);
        uint32_t grey = pixels[16 * W + 16] & 0xFFu;  /* BGRA8 readback */
        ok(name, close_enough(grey, want));
        if (!close_enough(grey, want))
            printf("    got 0x%08X (grey %u) want grey %u\n",
                   pixels[16 * W + 16], grey, want);
        call("IDirect3DVertexBuffer9::Release", 1, (uint32_t[]){ *pVB });
    }
}

int main(void) {
    /* One device for the whole process: CreateDevice initialises the Metal
     * backend, and calling hle_d3d9_metal_init_device() a second time later
     * would corrupt its object tracking. */
    uint32_t dev = make_device();
    if (!dev) return 1;

    /* Full-screen quad, constant camera-space z. */
    const VtxPos full[4] = {
        { -1.0f, -1.0f, 0.75f, 1.0f },
        {  1.0f, -1.0f, 0.75f, 1.0f },
        { -1.0f,  1.0f, 0.75f, 1.0f },
        {  1.0f,  1.0f, 0.75f, 1.0f }
    };
    /* Full-screen quad at constant camera-space z=1.5. Every vertex also has
     * the same camera-to-origin distance: (±1)^2+(±1)^2+1.5^2 = 4.25. That
     * makes both the non-range and range fog factors constant over the whole
     * quad, so the expected grey is independent of rasterisation details. */
    const VtxPos rangefull[4] = {
        { -1.0f, -1.0f, 1.5f, 1.0f },
        {  1.0f, -1.0f, 1.5f, 1.0f },
        { -1.0f,  1.0f, 1.5f, 1.0f },
        {  1.0f,  1.0f, 1.5f, 1.0f }
    };
    const VtxPos farfull[4] = {
        { -1.0f, -1.0f, 2.0f, 1.0f },
        {  1.0f, -1.0f, 2.0f, 1.0f },
        { -1.0f,  1.0f, 2.0f, 1.0f },
        {  1.0f,  1.0f, 2.0f, 1.0f }
    };

    d3d9_ffp_desc_t d;
    memset(&d, 0, sizeof d);
    d.fvf = D3D9_FVF_XYZ;
    identity(d.world_matrix);
    identity(d.view_matrix);

    /* ---- vertex fog, non-range: d = |z_eye| = 0.75 ----------------------
     * The affine projection maps z=0.75 to NDC z=0.5. Using NDC depth (the
     * old bug) would give f=0.5 instead of the documented 0.25. */
    affine_proj(d.proj_matrix, 1.0f, 1.0f, 2.0f, -1.0f);
    d.fog_mode = D3D9_FOG_LINEAR;
    d.fog_start = 0.0f; d.fog_end = 1.0f; d.fog_density = 0.0f;
    run_case("vertex LINEAR uses |z_eye| (f=0.25)", &d, full, 4, 16, 16, gray(0.25f));

    /* EXP with density ln(2): f = 2^(-0.75) = 0.594604. */
    d.fog_mode = D3D9_FOG_EXP;
    d.fog_density = 0.69314718f;
    run_case("vertex EXP uses |z_eye| (f=2^-0.75)", &d, full, 4, 16, 16,
             gray(expf(-0.69314718f * 0.75f)));

    /* EXP2 with density 1: f = exp(-(1*0.75)^2) = 0.569783. */
    d.fog_mode = D3D9_FOG_EXP2;
    d.fog_density = 1.0f;
    run_case("vertex EXP2 uses |z_eye| (f=e^-0.5625)", &d, full, 4, 16, 16,
             gray(expf(-0.75f * 0.75f)));

    /* ---- RANGEFOGENABLE off / on ---------------------------------------
     * Camera space (x,y,z) = (±1, ±1, 1.5). Non-range d = |z| = 1.5, so with
     * FOGSTART=0, FOGEND=3 the factor is (3-1.5)/3 = 0.5. Range fog takes the
     * camera-to-vertex distance sqrt(1+1+2.25) = sqrt(4.25) = 2.06155, giving
     * (3-2.06155)/3 = 0.31282. The affine projection maps z=1.5 to NDC z=0.75;
     * the old NDC-depth bug would have produced (3-0.75)/3 = 0.75 instead. */
    affine_proj(d.proj_matrix, 1.0f, 1.0f, 0.5f, 0.0f);
    d.fog_mode = D3D9_FOG_LINEAR;
    d.fog_start = 0.0f; d.fog_end = 3.0f; d.fog_density = 0.0f;
    d.range_fog_enable = 0;
    run_case("range off uses |z_eye| (f=0.5)", &d, rangefull, 4, 16, 16, gray(0.5f));
    d.range_fog_enable = 1;
    run_case("range on uses camera distance (f~0.3128)", &d, rangefull, 4, 16, 16,
             gray((3.0f - sqrtf(4.25f)) / 3.0f));

    /* ---- table (per-pixel) fog -----------------------------------------
     * Affine projection: device-space z of z=0.75 is NDC z=0.5, so f=0.5.
     * RANGEFOGENABLE must be ignored for per-pixel fog. */
    affine_proj(d.proj_matrix, 1.0f, 1.0f, 2.0f, -1.0f);
    d.fog_table_mode = D3D9_FOG_LINEAR;
    d.fog_start = 0.0f; d.fog_end = 1.0f;
    run_case("table LINEAR affine z (f=0.5), range ignored", &d, full, 4, 16, 16,
             gray(0.5f));

    /* Compliant perspective projection: z=2 gives clip.w=2 and NDC z=0.95.
     * Pixel fog uses eye-relative w=2, hence f=(4-2)/4=0.5; using NDC depth
     * (the old bug) would give f=0.7625. Range must stay ignored. */
    perspective_proj(d.proj_matrix);
    d.fog_start = 0.0f; d.fog_end = 4.0f;
    run_case("table LINEAR perspective w (f=0.5), range ignored", &d, farfull, 4, 16, 16,
             gray(0.5f));

    /* ---- device-layer wiring -------------------------------------------
     * The cases above call d3d9_ffp_generate() directly with the descriptor
     * fields set by hand.  The cases below go through the real device layer
     * (SetRenderState/SetTransform/DrawPrimitive) and therefore also check
     * that ensure_ffp_pipeline_ex forwards D3DRS_RANGEFOGENABLE and
     * D3DRS_FOGTABLEMODE into the descriptor.  Expectations are again from
     * the public formulas, not from a rendered image.
     *
     * zs=0.5, z_eye=1.5 => NDC z=0.75 but |z_eye|=1.5, FOGSTART=0, FOGEND=3:
     *   non-range vertex f=(3-1.5)/3=0.5                     -> grey 128
     *   range vertex     f=(3-sqrt(4.25))/3 ~ 0.3128         -> grey  80
     *   table (pixel)    f=(3-0.75)/3=0.75, range ignored    -> grey 191
     */
    /* D3DFOG_LINEAR is 3 in the public D3DFOGMODE enum. */
    run_device_case(dev, "device: range off uses |z_eye| (f=0.5)",
                    0.5f, 1.5f, 0, 3, 0, 0.0f, 3.0f, gray(0.5f));
    run_device_case(dev, "device: range on uses camera distance",
                    0.5f, 1.5f, 0, 3, 1, 0.0f, 3.0f,
                    gray((3.0f - sqrtf(4.25f)) / 3.0f));
    run_device_case(dev, "device: table mode uses device z (f=0.75)",
                    0.5f, 1.5f, 3, 0, 1, 0.0f, 3.0f, gray(0.75f));

    printf("test_d3d9_ffp_fog_vertex: %s\n", fails ? "FAILED" : "OK");
    return fails != 0;
}
