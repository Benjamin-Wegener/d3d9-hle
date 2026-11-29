/*
 * d3dx9_effect.c - first step of the compiled D3DX9 effect framework.
 *
 * ID3DXEffectPool is the shared parameter store every effect built from the
 * same compiled data writes into. It needs neither a d3d9 device nor the D3DX
 * math module, so it can be built and tested on its own now; technique/pass
 * evaluation and the fx_2_0 binary parser come in later steps.
 *
 * The object is a guest-side COM object (hle_com_new): [0] vtable, [4] refcount,
 * [8..] the parameter table below. All state lives in guest memory. Every
 * method is stdcall with `this` as its first argument and purges its own stack.
 */
#include <stdint.h>
#include "d3d9_hle.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "win32hle.h"
void d3d_QueryInterface(void);
#include "d3dx9_effect_hle.h"
#include "d3dx9_fxvtbl.h"

#define D3D_OK              0u
#define D3DERR_INVALIDCALL  0x8876086Cu
#define NAME_LEN    64

enum { PT_FLOAT = 1, PT_INT, PT_BOOL, PT_VECTOR, PT_MATRIX, PT_TEXTURE };

typedef struct {
    char name[NAME_LEN];
    uint32_t type;
    float f[16];                 /* float/int/bool/vector/matrix (ints in f[0]'s bits) */
    uint32_t tex;                /* a guest texture handle */
    uint32_t stage;              /* sampler stage for a texture/sampler parameter */
    char semantic[64];
    char annotation[256];
    uint8_t *raw;                /* array/string bytes when longer than f[] */
    uint32_t raw_n;
    uint32_t range_start, range_count;   /* SetArrayRange */
    uint32_t str_va;                     /* guest VA for string params / annotations */
} param_t;
typedef struct { uint32_t n, cap; param_t *p; } pool_t;

#define POOL(o) ((pool_t *)((char *)hle_ptr(o) + 8))

static uint32_t g_vt;
static uint32_t g_vt_effect;

static void *hle_realloc_zero(void *old_ptr, size_t old_bytes, size_t new_bytes) {
    void *np = hle_alloc((uint32_t)new_bytes);
    if (!np) return NULL;
    memset(np, 0, new_bytes);
    if (old_ptr && old_bytes) memcpy(np, old_ptr, old_bytes < new_bytes ? old_bytes : new_bytes);
    hle_free(old_ptr);
    return np;
}

static param_t *find(pool_t *pool, const char *name, int create) {
    if (!name) return 0;
    for (uint32_t i = 0; i < pool->n; i++)
        if (!strcmp(pool->p[i].name, name)) return &pool->p[i];
    if (create) {
        if (pool->n >= pool->cap) {
            uint32_t nc = pool->cap ? pool->cap * 2u : 32u;
            param_t *np = hle_realloc_zero(pool->p, pool->cap * sizeof *np, nc * sizeof *np);
            if (!np) return 0;
            pool->p = np;
            pool->cap = nc;
        }
        param_t *p = &pool->p[pool->n++];
        memset(p, 0, sizeof *p);
        snprintf(p->name, NAME_LEN, "%s", name);
        return p;
    }
    return 0;
}

/* The value's first component is shared by float/int/bool; vector uses four,
 * matrix sixteen. f32(a32) reinterprets a by-value float argument. */
static float f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static uint32_t set_param(uint32_t this, uint32_t name, uint32_t type, uint32_t src, uint32_t count) {
    pool_t *pool = POOL(this);
    param_t *p = find(pool, (const char *)hle_ptr(name), 1);
    if (!p) return D3DERR_INVALIDCALL;
    p->type = type;
    memset(p->f, 0, sizeof p->f);
    if (type == PT_TEXTURE) p->tex = src;
    else if (src) memcpy(p->f, hle_ptr(src), 4 * (size_t)count);
    return D3D_OK;
}
static uint32_t get_param(uint32_t this, uint32_t name, uint32_t type, uint32_t dst, uint32_t count) {
    pool_t *pool = POOL(this);
    param_t *p = find(pool, (const char *)hle_ptr(name), 0);
    if (!p || p->type != type) return D3DERR_INVALIDCALL;
    if (type == PT_TEXTURE) { if (dst) MEM32(dst) = p->tex; }
    else if (dst) memcpy(hle_ptr(dst), p->f, 4 * (size_t)count);
    return D3D_OK;
}

/* ---- ID3DXEffectPool methods (stdcall) ----
 * The scalar setters read their by-value argument directly; a vector/matrix is
 * a guest pointer and goes through the shared copy helper. */
static void p_set_float(void) {
    uint32_t this = A32(0), bits = A32(2);
    pool_t *pool = POOL(this);
    param_t *p = find(pool, (const char *)hle_ptr(A32(1)), 1);
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3);
    p->type = PT_FLOAT, p->f[0] = f32(bits);
    RET(D3D_OK, 3);
}
static void p_get_float(void) { RET(get_param(A32(0), A32(1), PT_FLOAT, A32(2), 1), 3); }
static void p_set_int(void) {
    uint32_t this = A32(0), v = A32(2);
    pool_t *pool = POOL(this);
    param_t *p = find(pool, (const char *)hle_ptr(A32(1)), 1);
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3);
    p->type = PT_INT, p->f[0] = f32(v);
    RET(D3D_OK, 3);
}
static void p_get_int(void) { RET(get_param(A32(0), A32(1), PT_INT, A32(2), 1), 3); }
static void p_set_bool(void) {
    uint32_t this = A32(0), v = A32(2);
    pool_t *pool = POOL(this);
    param_t *p = find(pool, (const char *)hle_ptr(A32(1)), 1);
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3);
    p->type = PT_BOOL, p->f[0] = v ? 1.0f : 0.0f;
    RET(D3D_OK, 3);
}
static void p_get_bool(void) { RET(get_param(A32(0), A32(1), PT_BOOL, A32(2), 1), 3); }
static void p_set_vector(void) { RET(set_param(A32(0), A32(1), PT_VECTOR, A32(2), 4), 3); }
static void p_get_vector(void) { RET(get_param(A32(0), A32(1), PT_VECTOR, A32(2), 4), 3); }
static void p_set_matrix(void) { RET(set_param(A32(0), A32(1), PT_MATRIX, A32(2), 16), 3); }
static void p_get_matrix(void) { RET(get_param(A32(0), A32(1), PT_MATRIX, A32(2), 16), 3); }
static void p_set_texture(void) { RET(set_param(A32(0), A32(1), PT_TEXTURE, A32(2), 0), 3); }
static void p_get_texture(void) { RET(get_param(A32(0), A32(1), PT_TEXTURE, A32(2), 0), 3); }

/* The IUnknown methods are the shared COM helpers; the prefixed names keep
 * them in this vtable without polluting the global shim namespace. */
static const win32hle_shim pool_methods[] = {
    { "ID3DXEffectPool::QueryInterface", d3d_QueryInterface },
    { "ID3DXEffectPool::AddRef", hle_com_AddRef },
    { "ID3DXEffectPool::Release", hle_com_Release },
    { 0, 0 }
};



static void f_create_pool(void) {                       /* D3DXCreateEffectPool(ppPool): 1 arg */
    uint32_t out = A32(0);
    if (!out) FAIL_RET(D3DERR_INVALIDCALL, 1);
    if (!g_vt) g_vt = hle_com_vtable(pool_methods);
    MEM32(out) = hle_com_new(g_vt, 8 + sizeof(pool_t));
    RET(MEM32(out) ? D3D_OK : 0x8007000Eu /* E_OUTOFMEMORY */, 1);
}

uint32_t hle_d3d9fx_pool_values(uint32_t pool) {
    pool_t *p = pool ? POOL(pool) : 0;
    return p ? p->n : 0;
}
uint32_t hle_d3d9fx_pool_param(uint32_t pool, const char *name, int create) {
    pool_t *p = pool ? POOL(pool) : 0;
    param_t *v = p ? find(p, name, create) : 0;
    return v ? hle_va(v) : 0;
}
uint32_t hle_d3d9fx_pool_new(void) {
    if (!g_vt) g_vt = hle_com_vtable(pool_methods);
    return hle_com_new(g_vt, 8 + sizeof(pool_t));
}
/* The public ID3DXEffectPool interface is IUnknown-only (Wine d3dx9effect.h).
 * The .fx source loader writes initial parameter values through these host
 * helpers instead of calling non-public vtable slots. */
uint32_t hle_d3d9fx_param_set_float(uint32_t handle, float value) {
    param_t *p = (param_t *)hle_ptr(handle);
    if (!p) return D3DERR_INVALIDCALL;
    p->type = PT_FLOAT, p->f[0] = value;
    return D3D_OK;
}
uint32_t hle_d3d9fx_param_set_vector(uint32_t handle, const float *value) {
    param_t *p = (param_t *)hle_ptr(handle);
    if (!p || !value) return D3DERR_INVALIDCALL;
    p->type = PT_VECTOR;
    memcpy(p->f, value, 4 * sizeof(float));
    return D3D_OK;
}
/* D3DXMATRIX is a row-major 4x4 float matrix (public d3dx9math.h). The .fx
 * loader uses this for a matrix declared without an initialiser: the neutral
 * transform is the identity, never twelve zeroes plus a scalar. */
uint32_t hle_d3d9fx_param_set_matrix(uint32_t handle, const float *value) {
    param_t *p = (param_t *)hle_ptr(handle);
    if (!p || !value) return D3DERR_INVALIDCALL;
    p->type = PT_MATRIX;
    memcpy(p->f, value, 16 * sizeof(float));
    return D3D_OK;
}
uint32_t hle_d3d9fx_param_set_texture(uint32_t handle, uint32_t texture) {
    param_t *p = (param_t *)hle_ptr(handle);
    if (!p) return D3DERR_INVALIDCALL;
    p->type = PT_TEXTURE, p->tex = texture;
    return D3D_OK;
}
void hle_d3d9fx_param_set_stage(uint32_t handle, uint32_t stage) {
    if (!handle) return;
    ((param_t *)hle_ptr(handle))->stage = stage;
}
uint32_t hle_d3d9fx_param_get_stage(uint32_t handle) {
    return handle ? ((param_t *)hle_ptr(handle))->stage : 0u;
}

/* ---- technique / pass state machine ----
 * The future fx_2_0 parser fills this description; for now a host API seeds it
 * so the COM methods and their stdcall frames can be tested on their own. */
typedef struct {
    char name[64];
    uint32_t npass;
    uint32_t *pass;                          /* guest VAs of pass name strings */
    uint32_t *vs;                            /* compiled vertex shader token VAs (0 = none) */
    uint32_t *ps;                            /* compiled pixel shader token VAs (0 = none) */
    uint32_t *vs_ct;                         /* ID3DXConstantTable for the VS */
    uint32_t *ps_ct;                         /* ID3DXConstantTable for the PS */
    uint32_t *vs_obj;                        /* IDirect3DVertexShader9 made from vs[] (0 = not yet) */
    uint32_t *ps_obj;                        /* IDirect3DPixelShader9 made from ps[] */
    uint32_t nannot;                         /* parsed technique annotations */
    param_t  *annot;                         /* guest-allocated array of annotation param_t */
} tech_t;

/* A device state an effect pass applies: a D3DRS render state or a D3DSAMP
 * sampler state on a given stage. The public enum values are used directly. */
typedef struct {
    uint32_t kind;                           /* 0 = D3DRS, 1 = D3DSAMP */
    uint32_t stage;                          /* sampler stage when kind == 1 */
    uint32_t state;
    uint32_t value;
    int16_t  tech;                           /* technique index, -1 = any */
    int16_t  pass;                           /* pass index within technique, -1 = any */
    char     ref[NAME_LEN];                  /* parameter name if value is a <ref>, else "" */
} fxstate_t;

typedef struct {
    uint32_t pool;                           /* the shared pool object */
    uint32_t ntech, cap_tech;
    tech_t *tech;
    uint32_t device;                         /* the IDirect3DDevice9 the effect draws with */
    uint32_t current;                        /* 1-based technique index, 0 = none */
    int begun, pass;                         /* pass: -1 = none */
    uint32_t commits;
    uint32_t shaders_created, shaders_live;  /* device shader objects made / still held */
    fxstate_t *state;                        /* render + sampler states */
    uint32_t nstate, cap_state;
    uint32_t state_mgr;                      /* guest ID3DXEffectStateManager or 0 */
    uint32_t nfunctions;                     /* for GetDesc */
    uint32_t blocks;                         /* first parameter block (guest VA) */
    uint32_t recording;                      /* open parameter block, 0 = none */
} effect_t;
#define EFFECT(o) ((effect_t *)((char *)hle_ptr(o) + 8))

/* A parameter block records the values of the parameters changed through this
 * effect between BeginParameterBlock and EndParameterBlock. The handle given
 * to the guest is the guest VA of one of these blocks; they are kept in a
 * per-effect list so a foreign handle can be rejected by comparing addresses
 * before anything is dereferenced. */
#define PARAMBLOCK_MAGIC 0x424D5042u /* 'BMPB' */
typedef struct {
    uint32_t magic;
    uint32_t id;
    uint32_t next;               /* guest VA of the next block, 0 ends the list */
    uint32_t nrec, cap;          /* number of recorded values */
    param_t *rec;                /* one snapshot per changed parameter */
} paramblock_t;

static uint32_t g_paramblock_id;

static paramblock_t *pb_from_handle(const effect_t *e, uint32_t h) {
    uint32_t cur;
    if (!e || !h) return 0;
    for (cur = e->blocks; cur; ) {
        paramblock_t *b = (paramblock_t *)hle_ptr(cur);
        if (!b) return 0;
        if (cur == h) return b->magic == PARAMBLOCK_MAGIC ? b : 0;
        cur = b->next;
    }
    return 0;
}

static void pb_record(effect_t *e, const param_t *p) {
    paramblock_t *b;
    uint32_t i;
    if (!e || !e->recording || !p) return;
    b = (paramblock_t *)hle_ptr(e->recording);
    if (!b || b->magic != PARAMBLOCK_MAGIC) return;
    for (i = 0; i < b->nrec; i++)
        if (!strcmp(b->rec[i].name, p->name)) { b->rec[i] = *p; return; }
    if (b->nrec >= b->cap) {
        uint32_t nc = b->cap ? b->cap * 2u : 16u;
        param_t *nr = realloc(b->rec, nc * sizeof *nr);
        if (!nr) return;
        b->rec = nr;
        b->cap = nc;
    }
    b->rec[b->nrec++] = *p;
}

static void pb_free_list(effect_t *e) {
    uint32_t cur;
    if (!e) return;
    cur = e->blocks;
    while (cur) {
        paramblock_t *b = (paramblock_t *)hle_ptr(cur);
        if (!b) break;
        cur = b->next;
        hle_free(b);
    }
    e->blocks = 0;
    e->recording = 0;
}

/* ---- IDirect3DDevice9 vtable slots (in the order d3d9.c registers them) ---- */
enum {
    DEV_AddRef = 1, DEV_Release = 2, DEV_GetDeviceCaps = 7,
    DEV_SetTransform = 44, DEV_GetViewport = 48,
    DEV_SetRenderState = 57, DEV_CreateStateBlock = 59,
    DEV_BeginStateBlock = 60, DEV_EndStateBlock = 61,
    DEV_SetTexture = 65, DEV_SetTextureStageState = 67, DEV_SetSamplerState = 69,
    DEV_SetNPatchMode = 79, DEV_DrawPrimitiveUP = 83,
    DEV_CreateVertexDeclaration = 86, DEV_SetVertexDeclaration = 87,
    DEV_CreateVertexShader = 91, DEV_SetVertexShader = 92, DEV_GetVertexShader = 93,
    DEV_SetStreamSource = 100, DEV_SetIndices = 104,
    DEV_CreatePixelShader = 106, DEV_SetPixelShader = 107, DEV_GetPixelShader = 108,
    DEV_SetPixelShaderConstantF = 109, DEV_SetPixelShaderConstantI = 111,
    DEV_SetPixelShaderConstantB = 113,
    DEV_SetVertexShaderConstantF = 94, DEV_SetVertexShaderConstantI = 96,
    DEV_SetVertexShaderConstantB = 98
};

/* Device call: read a COM object's vtable and invoke one of its slots. */
static uint32_t vcall(uint32_t obj, int slot, int nargs, const uint32_t *args) {
    uint32_t a[8];
    a[0] = obj;
    for (int i = 0; i < nargs; i++) a[1 + i] = args[i];
    return hle_call_guest(MEM32(MEM32(obj) + 4u * (uint32_t)slot), nargs + 1, a);
}

/* Ask the compiler's constant table for the register that backs `name`.
 * D3DXCONSTANT_DESC layout: Name(0), RegisterSet(4), RegisterIndex(8),
 * RegisterCount(12). Only float4 registers can be set through
 * Set*ShaderConstantF; a parameter absent from the table is simply unused by
 * that shader and is skipped. Returns 1 when idx/count were filled. */
#define D3DXRS_FLOAT4 2u
typedef struct {
    uint32_t ct;                 /* 0: free slot */
    uint32_t hash;
    char *name;
    uint32_t h;
    uint32_t idx;
    uint32_t count;
    int8_t reg_ok;               /* -1 not asked yet, 0 absent, 1 register known */
    int8_t stage_ok;             /* the same for the sampler stage */
    uint8_t col_major;
    uint8_t stage;
} ct_cache_entry_t;
/* One entry per (constant table, parameter name). The table grows: with a
 * fixed size a program with many effects filled it, and every further lookup then
 * asked the constant table again on every CommitChanges. Entries of a table
 * are dropped when it is released (its address can be reused). */
static ct_cache_entry_t **g_ct_cache;
static uint32_t g_ct_cap, g_ct_used;

/* The two constant-table calls, resolved once (hle_resolve is a linear search). */
static uint32_t ct_va_by_name(void) {
    static uint32_t va;
    if (!va) va = hle_resolve("ID3DXConstantTable::GetConstantByName");
    return va;
}
static uint32_t ct_va_desc(void) {
    static uint32_t va;
    if (!va) va = hle_resolve("ID3DXConstantTable::GetConstantDesc");
    return va;
}

static uint32_t ct_hash(uint32_t ct, const char *name) {
    uint32_t h = ct * 2654435761u;
    for (const char *p = name; *p; p++) h = (h * 131u) ^ (unsigned char)*p;
    return h;
}

static void ct_cache_place(ct_cache_entry_t **tab, uint32_t cap, ct_cache_entry_t *e) {
    uint32_t i = e->hash & (cap - 1u);
    while (tab[i]) i = (i + 1u) & (cap - 1u);
    tab[i] = e;
}

/* Rebuild with the given capacity, leaving out the entries of drop_ct. */
static int ct_cache_rebuild(uint32_t cap, uint32_t drop_ct) {
    ct_cache_entry_t **tab = (ct_cache_entry_t **)calloc(cap, sizeof *tab);
    if (!tab) return 0;
    uint32_t used = 0;
    for (uint32_t i = 0; i < g_ct_cap; i++) {
        ct_cache_entry_t *e = g_ct_cache[i];
        if (!e) continue;
        if (drop_ct && e->ct == drop_ct) { free(e->name); free(e); continue; }
        ct_cache_place(tab, cap, e);
        used++;
    }
    free(g_ct_cache);
    g_ct_cache = tab, g_ct_cap = cap, g_ct_used = used;
    return 1;
}

void hle_d3dx9fx_ct_forget(uint32_t ct) {
    for (uint32_t i = 0; i < g_ct_cap; i++)
        if (g_ct_cache[i] && g_ct_cache[i]->ct == ct) { ct_cache_rebuild(g_ct_cap, ct); return; }
}

static ct_cache_entry_t *ct_cache_lookup(uint32_t ct, const char *name) {
    if (!ct || !name || !name[0]) return NULL;
    uint32_t h = ct_hash(ct, name);
    if (g_ct_cap)
        for (uint32_t i = h & (g_ct_cap - 1u); g_ct_cache[i]; i = (i + 1u) & (g_ct_cap - 1u)) {
            ct_cache_entry_t *e = g_ct_cache[i];
            if (e->hash == h && e->ct == ct && strcmp(e->name, name) == 0) return e;
        }
    if ((g_ct_used + 1u) * 2u > g_ct_cap && !ct_cache_rebuild(g_ct_cap ? g_ct_cap * 2u : 8192u, 0))
        return NULL;
    ct_cache_entry_t *e = (ct_cache_entry_t *)calloc(1, sizeof *e);
    if (!e || !(e->name = strdup(name))) { free(e); return NULL; }
    e->ct = ct, e->hash = h, e->reg_ok = -1, e->stage_ok = -1;
    uint32_t nv = hle_guest_strdup(name);
    e->h = nv ? hle_call_guest(ct_va_by_name(), 3, (uint32_t[]){ ct, 0u, nv }) : 0u;
    if (nv) hle_free(hle_ptr(nv));
    ct_cache_place(g_ct_cache, g_ct_cap, e);
    g_ct_used++;
    return e;
}

static uint32_t ct_find_const(uint32_t ct, const char *name) {
    if (!ct || !name) return 0;
    ct_cache_entry_t *ce = ct_cache_lookup(ct, name);
    if (ce) return ce->h;
    uint32_t nv = hle_guest_strdup(name);
    if (!nv) return 0;
    uint32_t h = hle_call_guest(ct_va_by_name(), 3, (uint32_t[]){ ct, 0u, nv });
    hle_free(hle_ptr(nv));
    return h;
}
static int ct_register(uint32_t ct, const char *name, uint32_t *idx, uint32_t *count, int *col_major) {
    ct_cache_entry_t *ce = ct_cache_lookup(ct, name);
    if (ce && ce->reg_ok >= 0) {
        if (ce->reg_ok) { *idx = ce->idx; *count = ce->count; if (col_major) *col_major = ce->col_major; }
        return ce->reg_ok;
    }
    uint32_t h = ce ? ce->h : ct_find_const(ct, name);
    if (!h) { if (ce) ce->reg_ok = 0; return 0; }
    void *desc = hle_alloc(48);
    uint32_t *pcount = (uint32_t *)hle_alloc(4);
    if (!desc || !pcount) { if (desc) hle_free(desc); if (pcount) hle_free(pcount); return 0; }
    MEM32(hle_va(pcount)) = 0;
    uint32_t rc = hle_call_guest(ct_va_desc(), 4,
                                 (uint32_t[]){ ct, h, hle_va(desc), hle_va(pcount) });
    int ok = 0, cm = 0;
    if (rc == D3D_OK && MEM32(hle_va(pcount)) >= 1u) {
        uint32_t *d = (uint32_t *)desc;
        if (d[1] == D3DXRS_FLOAT4 && d[2] < 256u) {
            *idx = d[2];
            uint32_t n = d[3] ? d[3] : 1u;
            *count = n;
            cm = (d[4] == 3u); /* D3DXPC_MATRIX_COLUMNS */
            ok = 1;
        }
    }
    hle_free(desc);
    hle_free(pcount);
    if (ce) {
        ce->reg_ok = (int8_t)ok;
        if (ok) { ce->idx = *idx; ce->count = *count; ce->col_major = (uint8_t)cm; }
    }
    if (ok && col_major) *col_major = cm;
    return ok;
}

/* Look up a sampler stage in a constant table for a texture parameter `name`
 * (either `name` itself or `sampler<Suffix>` when `name` is `map<Suffix>`).
 * Returns 1 and sets *stage (0..15) if found as D3DXRS_SAMPLER (register set 3). */
static int ct_sampler_stage_uncached(uint32_t ct, const char *name, uint32_t *stage);
static int ct_sampler_stage(uint32_t ct, const char *name, uint32_t *stage) {
    if (!ct || !name || !name[0]) return 0;
    ct_cache_entry_t *ce = ct_cache_lookup(ct, name);
    if (ce && ce->stage_ok >= 0) {
        if (ce->stage_ok && stage) *stage = ce->stage;
        return ce->stage_ok;
    }
    uint32_t found = 0;
    int ok = ct_sampler_stage_uncached(ct, name, &found);
    /* the lookups above may have grown the table; entries themselves stay put */
    if (ce) ce->stage_ok = (int8_t)ok, ce->stage = (uint8_t)found;
    if (ok && stage) *stage = found;
    return ok;
}
static int ct_sampler_stage_uncached(uint32_t ct, const char *name, uint32_t *stage) {
    char alt[128];
    const char *cand[2] = { name, NULL };
    if (!strncmp(name, "map", 3) && name[3]) {
        snprintf(alt, sizeof alt, "sampler%s", name + 3);
        cand[1] = alt;
    }
    for (int ci = 0; ci < 2 && cand[ci]; ci++) {
        uint32_t h = ct_find_const(ct, cand[ci]);
        if (!h) continue;
        void *desc = hle_alloc(48);
        uint32_t *pcount = (uint32_t *)hle_alloc(4);
        int ok = 0;
        if (desc && pcount) {
            MEM32(hle_va(pcount)) = 0;
            uint32_t rc = hle_call_guest(ct_va_desc(), 4,
                                         (uint32_t[]){ ct, h, hle_va(desc), hle_va(pcount) });
            if (rc == D3D_OK && MEM32(hle_va(pcount)) >= 1u) {
                uint32_t *d = (uint32_t *)desc;
                if (d[1] == 3u /* D3DXRS_SAMPLER */ && d[2] < 16u) {
                    if (stage) *stage = d[2];
                    ok = 1;
                }
            }
        }
        if (desc) hle_free(desc);
        if (pcount) hle_free(pcount);
        if (ok) return 1;
    }
    return 0;
}

static uint32_t g_state_mgr_for_pool;
static uint32_t sm_call(uint32_t mgr, int slot, int nargs, const uint32_t *args);
static void pool_const_f(uint32_t dev, int slot, const uint32_t *a);
static void push_const_f(uint32_t dev, int slot, uint32_t idx, uint32_t count, const param_t *q, int col_major) {
    /* total 4-float registers = count; copy to a guest buffer (the store may
     * hold large arrays in p->raw host memory, which hle_va cannot reach). */
    uint32_t total = count * 4u;
    const float *src;
    if (q->raw && q->raw_n >= total * 4u) src = (const float *)q->raw; else src = q->f;
    float *t = (float *)hle_alloc(total * 4u);
    if (!t) return;
    memcpy(t, src, (size_t)total * 4u);
    /* The shader constant's class decides the register layout: an effect
     * parameter holds a matrix in D3DXMATRIX (row-major) order whichever
     * setter wrote it (SetMatrix, SetValue, SetFloatArray, ...); a
     * D3DXPC_MATRIX_COLUMNS constant takes one column per register, and for
     * a matrix array every element is transposed independently. */
    if (col_major) {
        uint32_t nmat = count / 4u;
        for (uint32_t m = 0; m < nmat; m++) {
            float *base = t + m * 16u, tmp[16];
            memcpy(tmp, base, sizeof tmp);
            for (int r = 0; r < 4; r++)
                for (int c = 0; c < 4; c++)
                    base[c * 4 + r] = tmp[r * 4 + c];
        }
    }
    uint32_t a[3] = { idx, hle_va(t), count };
    pool_const_f(dev, slot, a);
    hle_free(t);
}
/* route a constant update through the state manager when one is installed;
 * public ID3DXEffectStateManager order (d3dx9effect.h) */
static void pool_const_f(uint32_t dev, int slot, const uint32_t *a) {
    int sm_slot = slot == DEV_SetPixelShaderConstantF ? 18 : 14; /* SM_PSCF/SM_VSCF */
    if (g_state_mgr_for_pool) sm_call(g_state_mgr_for_pool, sm_slot, 3, a);
    else vcall(dev, slot, 3, a);
}

/* Push the shared parameter store to the device. Constant register indices
 * come from each shader's constant table (no declaration-order guessing);
 * textures are bound at the sampler stage recorded for the parameter, with
 * SetTexture(stage, texture) in the public argument order. */
int hle_d3d9fx_pool_apply(uint32_t pool, uint32_t dev, uint32_t vs_ct, uint32_t ps_ct) {
    pool_t *p = POOL(pool);
    if (!p || !dev) return 0;
    for (uint32_t i = 0; i < p->n; i++) {
        param_t *q = &p->p[i];
        if (q->type == PT_TEXTURE) {
            if (q->tex) {
                uint32_t stg = q->stage;
                if (!ct_sampler_stage(ps_ct, q->name, &stg))
                    ct_sampler_stage(vs_ct, q->name, &stg);
                uint32_t ta[2] = { stg, q->tex };   /* (Stage, pTexture) */
                if (g_state_mgr_for_pool) sm_call(g_state_mgr_for_pool, 8, 2, ta); /* SM_SET_TEX */
                else vcall(dev, DEV_SetTexture, 2, ta);
            }
            continue;
        }
        uint32_t idx, count;
        int cm = 0;
        if (ct_register(ps_ct, q->name, &idx, &count, &cm)) {
            push_const_f(dev, DEV_SetPixelShaderConstantF, idx, count, q, cm);
        }
        if (ct_register(vs_ct, q->name, &idx, &count, &cm)) {
            push_const_f(dev, DEV_SetVertexShaderConstantF, idx, count, q, cm);
        }
    }
    return 0;
}

/* Public ID3DXEffectStateManager vtable (d3dx9effect.h): 3 IUnknown slots,
 * then SetTransform(3), SetMaterial(4), SetLight(5), LightEnable(6),
 * SetRenderState(7), SetTexture(8), SetTextureStageState(9), SetSamplerState(10),
 * SetNPatchMode(11), SetFVF(12), SetVertexShader(13),
 * SetVertexShaderConstantF/I/B(14..16), SetPixelShader(17),
 * SetPixelShaderConstantF/I/B(18..20). Only order/signatures from the public
 * header are used; no code from any Microsoft DLL. */
enum {
    SM_SET_TRANSFORM = 3, SM_SET_MATERIAL = 4, SM_SET_LIGHT = 5, SM_LIGHT_ENABLE = 6,
    SM_SET_RS = 7, SM_SET_TEX = 8, SM_SET_TSS = 9, SM_SET_SS = 10,
    SM_SET_NPATCH = 11, SM_SET_FVF = 12, SM_SET_VS = 13,
    SM_SET_VSCF = 14, SM_SET_VSCI = 15, SM_SET_VSCB = 16,
    SM_SET_PS = 17,
    SM_SET_PSCF = 18, SM_SET_PSCI = 19, SM_SET_PSCB = 20
};
static uint32_t sm_call(uint32_t mgr, int slot, int nargs, const uint32_t *args) {
    uint32_t a[8];
    if (!mgr || nargs > 7) return 0;
    a[0] = mgr;
    for (int i = 0; i < nargs; i++) a[1 + i] = args[i];
    return hle_call_guest(MEM32(MEM32(mgr) + 4u * (uint32_t)slot), nargs + 1, a);
}
/* The state manager (when set) receives every state change instead of the
 * device. This is what the public ID3DXEffectStateManager contract requires. */
static uint32_t state_call(effect_t *e, uint32_t dev, int dev_slot, int sm_slot,
                           int nargs, const uint32_t *args) {
    return e->state_mgr ? sm_call(e->state_mgr, sm_slot, nargs, args)
                        : vcall(dev, dev_slot, nargs, args);
}


/* D3DRS states whose DWORD holds an IEEE float (public d3d9types.h). */
static int rs_is_float(uint32_t rs) {
    switch (rs) {
    case 36: case 37: case 38:                     /* FOGSTART, FOGEND, FOGDENSITY */
    case 154: case 155: case 158: case 159: case 160: case 166:  /* POINTSIZE*, POINTSCALE_* */
    case 170: case 175: case 178: case 179:        /* TWEENFACTOR, SLOPESCALEDEPTHBIAS, TESS levels */
    case 180: case 181: case 182: case 183: case 195:  /* ADAPTIVETESS_*, DEPTHBIAS */
        return 1;
    }
    return 0;
}

/* Shader-constant pass state (kind 4): VertexShaderConstantF[n] = <param>
 * and friends. stage = first register; state = bit 7 pixel shader,
 * bits 4..5 type (0 F, 1 I, 2 B), bits 0..3 register count (0 = as many as
 * the parameter holds). The parameter's current value is uploaded, as with
 * the other <param> states, at BeginPass / CommitChanges. */
static void apply_shader_constant(effect_t *e, uint32_t dev, const fxstate_t *s) {
    if (!s->ref[0] || !e->pool) return;
    param_t *pp = find(POOL(e->pool), s->ref, 0);
    if (!pp || pp->type == PT_TEXTURE) return;
    int ps = (s->state >> 7) & 1u, ctype = (s->state >> 4) & 3u;
    uint32_t count = s->state & 0xFu;
    uint32_t nfloats = (pp->raw && pp->raw_n > sizeof pp->f) ? pp->raw_n / 4u : 16u;
    const float *src = (pp->raw && pp->raw_n > sizeof pp->f) ? (const float *)pp->raw : pp->f;
    if (!count) {
        if (pp->type == PT_MATRIX) count = 4u;
        else if (pp->raw && pp->raw_n > 16u) count = (pp->raw_n + 15u) / 16u;
        else count = 1u;
    }
    if (count > 64u) count = 64u;
    uint32_t n = count * 4u;
    uint32_t *buf = (uint32_t *)hle_alloc(n * 4u);
    if (!buf) return;
    for (uint32_t i = 0; i < n; i++) {
        float f = i < nfloats ? src[i] : 0.0f;
        if (ctype == 0) memcpy(&buf[i], &f, 4);
        else if (ctype == 1) buf[i] = (uint32_t)(int32_t)f;
        else buf[i] = f != 0.0f;
    }
    /* Bool constants are one BOOL per register, not four. */
    uint32_t a[3] = { s->stage, hle_va(buf), count };
    if (ctype == 2) {
        for (uint32_t i = 0; i < count; i++) buf[i] = buf[i * 4u];
    }
    static const int dslot[2][3] = {
        { DEV_SetVertexShaderConstantF, DEV_SetVertexShaderConstantI, DEV_SetVertexShaderConstantB },
        { DEV_SetPixelShaderConstantF,  DEV_SetPixelShaderConstantI,  DEV_SetPixelShaderConstantB } };
    static const int sslot[2][3] = {
        { SM_SET_VSCF, SM_SET_VSCI, SM_SET_VSCB }, { SM_SET_PSCF, SM_SET_PSCI, SM_SET_PSCB } };
    state_call(e, dev, dslot[ps][ctype], sslot[ps][ctype], 3, a);
    hle_free(buf);
}

/* Apply recorded render/sampler states for the current technique+pass.
 * Sampler states (kind==1) are effect-global (tech/pass < 0). Pass render
 * states are only applied when they belong to the given technique and pass. */
static void apply_states(uint32_t effect, uint32_t dev, int tech, int pass) {
    effect_t *e = EFFECT(effect);
    for (uint32_t i = 0; i < e->nstate; i++) {
        fxstate_t *s = &e->state[i];
        /* Only effect-global states (tech/pass == -1) apply in every pass;
         * pass states of any family honour their recorded technique/pass. */
        if (!(s->tech < 0 && s->pass < 0)) {
            if (s->tech >= 0 && s->tech != (int16_t)tech) continue;
            if (s->pass >= 0 && s->pass != (int16_t)pass) continue;
        }
        uint32_t a[3];
        uint32_t value = s->value;
        if (s->ref[0] && e->pool) {
            /* Parameter reference: evaluate the current value at BeginPass or
             * CommitChanges, not the value frozen at effect creation. */
            param_t *pp = find(POOL(e->pool), s->ref, 0);
            if (pp) {
                if (pp->type == PT_TEXTURE) {
                    value = pp->tex;                         /* SetTexture handle */
                } else if (pp->type == PT_VECTOR) {
                    uint8_t r = (uint8_t)(pp->f[0]*255.0f + 0.5f), g = (uint8_t)(pp->f[1]*255.0f + 0.5f),
                            b = (uint8_t)(pp->f[2]*255.0f + 0.5f), al = (uint8_t)(pp->f[3]*255.0f + 0.5f);
                    value = ((uint32_t)al << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
                } else if (pp->type == PT_FLOAT && s->kind == 0u && rs_is_float(s->state)) {
                    value = u32(pp->f[0]);               /* float render state: IEEE bits */
                } else if (pp->type == PT_FLOAT) {
                    value = (uint32_t)(int32_t)pp->f[0];
                } else if (pp->type == PT_INT) {
                    value = u32(pp->f[0]);               /* integer bits in f[0] */
                } else if (pp->type == PT_BOOL) {
                    value = pp->f[0] != 0.0f ? 1u : 0u;
                } else {                 /* PT_MATRIX and unknown types */
                    value = u32(pp->f[0]);
                }
            }
        }
        if (s->kind == 4u) {
            apply_shader_constant(e, dev, s);
            continue;
        }
        if (s->kind == 1u) {
            a[0] = s->stage; a[1] = s->state; a[2] = value; /* SetSamplerState */
            state_call(e, dev, DEV_SetSamplerState, SM_SET_SS, 3, a);
        } else if (s->kind == 2u) {
            a[0] = s->stage; a[1] = s->state; a[2] = value; /* SetTextureStageState */
            state_call(e, dev, DEV_SetTextureStageState, SM_SET_TSS, 3, a);
        } else if (s->kind == 3u) {
            a[0] = s->stage; a[1] = value;                   /* SetTexture */
            state_call(e, dev, DEV_SetTexture, SM_SET_TEX, 2, a);
        } else {
            a[0] = s->state; a[1] = value;                   /* SetRenderState */
            state_call(e, dev, DEV_SetRenderState, SM_SET_RS, 2, a);
        }
    }
}

/* Device shader objects are made once per effect and pass, on the first
 * BeginPass that needs them, and live until the effect is released or the
 * device is lost (hle_d3d9fx_effect_on_lost). */
static uint32_t make_shader(effect_t *e, int create_slot, uint32_t tokens) {
    uint32_t *pout = (uint32_t *)hle_alloc(4), obj = 0;
    if (!pout) return 0;
    *pout = 0;
    uint32_t a[2] = { tokens, hle_va(pout) };
    if (vcall(e->device, create_slot, 2, a) == D3D_OK && *pout) {
        obj = *pout;
        e->shaders_created++; e->shaders_live++;
    }
    hle_free(pout);
    return obj;
}

/* Drop the effect's reference to a shader object. The device keeps only a
 * pointer to the shader it has bound (no reference), so first unbind it when it
 * is ours; an application that took its own reference keeps the object alive. */
static void drop_shader(effect_t *e, uint32_t *obj, int get_slot, int set_slot) {
    if (!*obj) return;
    /* Get*Shader hands out an AddRef'ed pointer. */
    uint32_t *pcur = (uint32_t *)hle_alloc(4);
    if (pcur) {
        uint32_t a[1] = { hle_va(pcur) }, cur;
        *pcur = 0;
        if (vcall(e->device, get_slot, 1, a) == D3D_OK && *pcur) {
            cur = *pcur;
            uint32_t r[1] = { 0 };
            if (cur == *obj) vcall(e->device, set_slot, 1, r);
            hle_call_guest(MEM32(MEM32(cur) + 8u), 1, (uint32_t[]){ cur });   /* drop the Get's reference */
        }
        hle_free(pcur);
    }
    hle_call_guest(MEM32(MEM32(*obj) + 8u), 1, (uint32_t[]){ *obj });          /* the effect's reference */
    *obj = 0;
    e->shaders_live--;
}

static void release_shaders(effect_t *e) {
    if (!e->device) return;
    for (uint32_t i = 0; i < e->ntech; i++)
        for (uint32_t k = 0; k < e->tech[i].npass; k++) {
            drop_shader(e, &e->tech[i].vs_obj[k], DEV_GetVertexShader, DEV_SetVertexShader);
            drop_shader(e, &e->tech[i].ps_obj[k], DEV_GetPixelShader, DEV_SetPixelShader);
        }
}

/* Apply one pass of one technique to the device: create (when needed) and bind
 * the compiled vertex/pixel shader. A pass without compiled shaders keeps the
 * previously bound pipeline (a host may have set its own shader objects). */
static void apply_pass_shaders(uint32_t effect, int pass_idx) {
    effect_t *e = EFFECT(effect);
    uint32_t dev = e->device;
    if (!dev) return;
    tech_t *t = &e->tech[e->current ? e->current - 1 : 0];
    uint32_t vs = pass_idx >= 0 && (uint32_t)pass_idx < t->npass ? t->vs[pass_idx] : 0;
    uint32_t ps = pass_idx >= 0 && (uint32_t)pass_idx < t->npass ? t->ps[pass_idx] : 0;
    uint32_t vct = pass_idx >= 0 && (uint32_t)pass_idx < t->npass ? t->vs_ct[pass_idx] : 0;
    uint32_t pct = pass_idx >= 0 && (uint32_t)pass_idx < t->npass ? t->ps_ct[pass_idx] : 0;
    g_state_mgr_for_pool = e->state_mgr;
    hle_d3d9fx_pool_apply(e->pool, dev, vct, pct);
    g_state_mgr_for_pool = 0;
    int tech_idx = e->current ? (int)e->current - 1 : 0;
    apply_states(effect, dev, tech_idx, pass_idx);
    if (vs) {
        if (!t->vs_obj[pass_idx]) t->vs_obj[pass_idx] = make_shader(e, DEV_CreateVertexShader, vs);
        if (t->vs_obj[pass_idx]) {
            uint32_t sa[1] = { t->vs_obj[pass_idx] };
            state_call(e, dev, DEV_SetVertexShader, SM_SET_VS, 1, sa);
        }
    }
    if (ps) {
        if (!t->ps_obj[pass_idx]) t->ps_obj[pass_idx] = make_shader(e, DEV_CreatePixelShader, ps);
        if (t->ps_obj[pass_idx]) {
            uint32_t sa[1] = { t->ps_obj[pass_idx] };
            state_call(e, dev, DEV_SetPixelShader, SM_SET_PS, 1, sa);
        }
    }
}

static void e_begin(void) {                  /* (this, &numPasses, Flags) */
    effect_t *e = EFFECT(A32(0));
    uint32_t t = e->current ? e->current - 1 : 0;
    if (A32(2) & ~0x00000007u /* D3DXFX_DONOTSAVE{STATE,SHADERSTATE,SAMPLERSTATE} */) FAIL_RET(D3DERR_INVALIDCALL, 3);
    if (e->begun || !e->ntech) FAIL_RET(D3DERR_INVALIDCALL, 3);
    if (A32(1)) MEM32(A32(1)) = e->tech[t].npass;
    e->begun = 1, e->pass = -1;
    apply_pass_shaders(A32(0), 0);
    RET(D3D_OK, 3);
}
static void e_end(void) {
    effect_t *e = EFFECT(A32(0));
    if (!e->begun) FAIL_RET(D3DERR_INVALIDCALL, 1);
    e->begun = 0, e->pass = -1;
    RET(D3D_OK, 1);
}
static void e_beginpass(void) {              /* (this, pass index) */
    effect_t *e = EFFECT(A32(0));
    uint32_t p = A32(1), t = e->current ? e->current - 1 : 0;
    if (!e->begun || p >= e->tech[t].npass) FAIL_RET(D3DERR_INVALIDCALL, 2);
    e->pass = (int)p;
    apply_pass_shaders(A32(0), (int)p);
    RET(D3D_OK, 2);
}
static void e_endpass(void) {
    effect_t *e = EFFECT(A32(0));
    if (!e->begun || e->pass < 0) FAIL_RET(D3DERR_INVALIDCALL, 1);
    e->pass = -1;
    RET(D3D_OK, 1);
}
/* CommitChanges really applies the current parameter values and states to the
 * device (not just a counter). The technique/pass state does not change. */
static void e_commit(void) {
    uint32_t effect = A32(0);
    effect_t *e = EFFECT(effect);
    e->commits++;
    if (e->device && e->ntech) {
        int tech_idx = e->current ? (int)e->current - 1 : 0;
        if ((uint32_t)tech_idx < e->ntech) {
            tech_t *t = &e->tech[tech_idx];
            if (t->npass > 0) {
                int pass = e->pass >= 0 && (uint32_t)e->pass < t->npass ? e->pass : 0;
                g_state_mgr_for_pool = e->state_mgr;
                hle_d3d9fx_pool_apply(e->pool, e->device, t->vs_ct[pass], t->ps_ct[pass]);
                g_state_mgr_for_pool = 0;
                apply_states(effect, e->device, tech_idx, pass);
            }
        }
    }
    RET(D3D_OK, 1);
}
static void e_tech_by_name(void) {           /* (this, name) -> technique handle */
    effect_t *e = EFFECT(A32(0));
    const char *name = (const char *)hle_ptr(A32(1));
    if (name) for (uint32_t i = 0; i < e->ntech; i++)
        if (!strcmp(e->tech[i].name, name)) RET(hle_va(&e->tech[i]), 2);
    RET(0, 2);
}
static void e_pass_by_name(void) {           /* (this, technique, name) -> pass handle */
    tech_t *t = (tech_t *)hle_ptr(A32(1));
    const char *name = (const char *)hle_ptr(A32(2));
    if (t && name) for (uint32_t i = 0; i < t->npass; i++) {
        const char *pn = (const char *)hle_ptr(t->pass[i]);
        if (pn && !strcmp(pn, name)) RET(t->pass[i], 3);
    }
    RET(0, 3);
}
static void e_set_tech(void) {               /* (this, technique handle) */
    effect_t *e = EFFECT(A32(0));
    uint32_t idx = 0;
    for (uint32_t i = 0; i < e->ntech; i++)
        if (A32(1) && hle_va(&e->tech[i]) == A32(1)) { idx = i + 1; break; }
    if (!idx) FAIL_RET(D3DERR_INVALIDCALL, 2);
    e->current = idx, e->begun = 0, e->pass = -1;
    RET(D3D_OK, 2);
}
static void e_current_tech(void) {
    effect_t *e = EFFECT(A32(0));
    RET(e->current ? hle_va(&e->tech[e->current - 1]) : 0, 1);
}
static void e_param_by_name(void) {          /* (this, parent handle, name) -> parameter handle */
    effect_t *e = EFFECT(A32(0));
    uint32_t name = A32(2);                  /* A32(1) is the parent D3DXHANDLE */
    const char *ns = name ? (const char *)hle_ptr(name) : NULL;
    uint32_t r = ns ? hle_d3d9fx_pool_param(e->pool, ns, 0) : 0u;
    RET(r, 3);
}
static void e_set_float(void) {              /* (this, parameter handle, value) */
    uint32_t h = A32(1);
    if (!h) FAIL_RET(D3DERR_INVALIDCALL, 3);
    param_t *p = (param_t *)hle_ptr(h);
    p->type = PT_FLOAT, p->f[0] = f32(A32(2));
    pb_record(EFFECT(A32(0)), p);
    RET(D3D_OK, 3);
}
static void e_set_int(void) {               /* (this, handle, int value) */
    uint32_t h = A32(1);
    param_t *p = h ? (param_t *)hle_ptr(h) : NULL;
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3);
    p->type = PT_INT, p->f[0] = f32(A32(2));
    pb_record(EFFECT(A32(0)), p);
    RET(D3D_OK, 3);
}
static void e_set_bool(void) {              /* (this, handle, BOOL value) */
    uint32_t h = A32(1);
    param_t *p = h ? (param_t *)hle_ptr(h) : NULL;
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3);
    p->type = PT_BOOL, p->f[0] = A32(2) ? 1.0f : 0.0f;
    pb_record(EFFECT(A32(0)), p);
    RET(D3D_OK, 3);
}
static void e_set_vector(void) {           /* (this, handle, const float4*) */
    uint32_t h = A32(1), v = A32(2);
    param_t *p = h ? (param_t *)hle_ptr(h) : NULL;
    if (!p || !v) FAIL_RET(D3DERR_INVALIDCALL, 3);
    p->type = PT_VECTOR;
    memcpy(p->f, hle_ptr(v), 16);
    pb_record(EFFECT(A32(0)), p);
    RET(D3D_OK, 3);
}
static void e_get_float(void) {
    uint32_t h = A32(1);
    if (!h) FAIL_RET(D3DERR_INVALIDCALL, 3);
    param_t *p = (param_t *)hle_ptr(h);
    if (p->type != PT_FLOAT || !A32(2)) FAIL_RET(D3DERR_INVALIDCALL, 3);
    memcpy(hle_ptr(A32(2)), &p->f[0], 4);
    RET(D3D_OK, 3);
}
static void e_set_texture(void) {
    uint32_t h = A32(1);
    if (!h) FAIL_RET(D3DERR_INVALIDCALL, 3);
    param_t *p = (param_t *)hle_ptr(h);
    p->type = PT_TEXTURE, p->tex = A32(2);
    pb_record(EFFECT(A32(0)), p);
    RET(D3D_OK, 3);
}
static void e_get_texture(void) {
    uint32_t h = A32(1);
    if (!h) FAIL_RET(D3DERR_INVALIDCALL, 3);
    param_t *p = (param_t *)hle_ptr(h);
    if (p->type != PT_TEXTURE || !A32(2)) FAIL_RET(D3DERR_INVALIDCALL, 3);
    MEM32(A32(2)) = p->tex;
    RET(D3D_OK, 3);
}

/* The last Release frees the shader objects and lets go of the device. */
static void e_release(void) {
    uint32_t self = A32(0), n = --MEM32(self + 4);
    if (!n) {
        effect_t *e = EFFECT(self);
        release_shaders(e);
        pb_free_list(e);
        if (e->device) hle_call_guest(MEM32(MEM32(e->device) + 8u), 1, (uint32_t[]){ e->device });
        hle_com_free(self);
    }
    RET(n, 1);
}

/* ID3DXEffect::GetDevice(ppDevice): the device the effect was created for. */
static void e_get_device(void) {
    effect_t *e = EFFECT(A32(0));
    uint32_t out = A32(1);
    if (!out) FAIL_RET(D3DERR_INVALIDCALL, 2);
    MEM32(out) = e->device;
    if (e->device) MEM32(e->device + 4)++;
    RET(e->device ? D3D_OK : D3DERR_INVALIDCALL, 2);
}
/* ID3DXEffect::GetPool(ppPool) */
/* GetPool returns an interface pointer through an out parameter (HRESULT). */
static void e_get_pool_out(void) {
    uint32_t out = A32(1);
    if (out) MEM32(out) = EFFECT(A32(0))->pool;
    RET(D3D_OK, 2);
}
static void e_get_pool(void) {
    effect_t *e = EFFECT(A32(0));
    uint32_t out = A32(1);
    if (!out) FAIL_RET(D3DERR_INVALIDCALL, 2);
    MEM32(out) = e->pool;
    if (e->pool) MEM32(e->pool + 4)++;
    RET(D3D_OK, 2);
}
/* OnLostDevice: the device shader objects go; OnResetDevice has nothing to rebuild
 * (BeginPass remakes the shaders on demand). */
static void e_on_lost(void) { hle_d3d9fx_effect_on_lost(A32(0)); RET(D3D_OK, 1); }
static void e_on_reset(void) { RET(D3D_OK, 1); }

/* ---- ID3DXEffect methods added for this task ----
 * Signatures and order follow Wine's include/d3dx9effect.h, ID3DXEffect with
 * D3DX_SDK_VERSION >= 27. Every method has exactly one RET with the stdcall
 * argument count of its header declaration (this included). Base slots this
 * HLE does not implement keep the logging stubs in d3dx9_fxvtbl.c. */

/* BeginParameterBlock(): starts recording; Wine declares an HRESULT return. */
static void e_begin_paramblock(void) {
    uint32_t hr = D3DERR_INVALIDCALL;
    uint32_t self = A32(0);
    effect_t *e = self ? EFFECT(self) : 0;
    if (e && !e->recording) {
        paramblock_t *b = (paramblock_t *)hle_alloc(sizeof *b);
        if (b) {
            memset(b, 0, sizeof *b);
            b->magic = PARAMBLOCK_MAGIC;
            b->id = ++g_paramblock_id;
            e->recording = hle_va(b);
            hr = D3D_OK;
        } else hr = 0x8007000Eu; /* E_OUTOFMEMORY */
    }
    RET(hr, 1);
}

/* EndParameterBlock(): returns the handle of the finished block. */
static void e_end_paramblock(void) {
    uint32_t h = 0;
    uint32_t self = A32(0);
    effect_t *e = self ? EFFECT(self) : 0;
    if (e && e->recording) {
        paramblock_t *b = (paramblock_t *)hle_ptr(e->recording);
        if (b && b->magic == PARAMBLOCK_MAGIC) {
            b->next = e->blocks;
            e->blocks = e->recording;
            h = e->recording;
        }
        e->recording = 0;
    }
    RET(h, 1);
}

/* ApplyParameterBlock(this, handle): replay the recorded values. */
static void e_apply_paramblock(void) {
    uint32_t hr = D3DERR_INVALIDCALL;
    uint32_t self = A32(0);
    effect_t *e = self ? EFFECT(self) : 0;
    paramblock_t *b = pb_from_handle(e, A32(1));
    if (b && b->nrec) {
        pool_t *pool = POOL(e->pool);
        uint32_t i;
        if (pool) {
            for (i = 0; i < b->nrec; i++) {
                param_t *src = &b->rec[i], *dst = find(pool, src->name, 1);
                if (!dst) break;
                dst->type = src->type;
                memcpy(dst->f, src->f, sizeof dst->f);
                dst->tex = src->tex;
                dst->stage = src->stage;
            }
            if (i == b->nrec) hr = D3D_OK;
        }
    }
    RET(hr, 2);
}

/* DeleteParameterBlock(this, handle): unlink and free one of our blocks. */
static void e_delete_paramblock(void) {
    uint32_t hr = D3DERR_INVALIDCALL;
    uint32_t self = A32(0), h = A32(1);
    effect_t *e = self ? EFFECT(self) : 0;
    paramblock_t *b = pb_from_handle(e, h);
    if (b) {
        uint32_t *link = e ? &e->blocks : 0;
        while (link && *link && *link != h) {
            paramblock_t *cur = (paramblock_t *)hle_ptr(*link);
            if (!cur) break;
            link = &cur->next;
        }
        if (link && *link == h) *link = b->next;
        if (e && e->recording == h) e->recording = 0;
        hle_free(b);
        hr = D3D_OK;
    }
    RET(hr, 2);
}

/* ValidateTechnique(this, handle): a D3DXHANDLE identifies a technique by
 * address; it is never an array index. */
static void e_validate_technique(void) {
    uint32_t hr = D3DERR_INVALIDCALL;
    uint32_t self = A32(0), h = A32(1);
    effect_t *e = self ? EFFECT(self) : 0;
    if (e && h) {
        for (uint32_t i = 0; i < e->ntech; i++)
            if (hle_va(&e->tech[i]) == h) { hr = D3D_OK; break; }
    }
    RET(hr, 2);
}

/* FindNextValidTechnique(this, handle, &next): a NULL handle asks for the
 * first technique. Every technique in this HLE is valid; with no more, the
 * out handle is NULL and S_FALSE is returned (Wine). */
static void e_find_next_valid_technique(void) {
    uint32_t hr = D3DERR_INVALIDCALL;
    uint32_t self = A32(0), h = A32(1), out = A32(2);
    effect_t *e = self ? EFFECT(self) : 0;
    if (e && out) {
        uint32_t start = 0;
        int valid = 1;
        if (h) {
            valid = 0;
            for (uint32_t i = 0; i < e->ntech; i++)
                if (hle_va(&e->tech[i]) == h) { start = i + 1; valid = 1; break; }
        }
        if (valid) {
            if (start < e->ntech) { MEM32(out) = hle_va(&e->tech[start]); hr = D3D_OK; }
            else { MEM32(out) = 0; hr = 1u; /* S_FALSE */ }
        }
    }
    RET(hr, 3);
}

/* CloneEffect(this, device, &out): the device is required and the clone
 * shares the source pool, with its own copy of the techniques and states. */
static void e_clone_effect(void) {
    uint32_t hr = D3DERR_INVALIDCALL;
    uint32_t self = A32(0), dev = A32(1), out = A32(2);
    effect_t *src = self ? EFFECT(self) : 0;
    if (src && dev && out) {
        uint32_t clone = hle_d3d9fx_effect_new(src->pool);
        if (clone) {
            effect_t *dst = EFFECT(clone);
            for (uint32_t i = 0; i < src->ntech; i++) {
                uint32_t np = src->tech[i].npass;
                const char **passes = np ? calloc(np, sizeof *passes) : NULL;
                for (uint32_t j = 0; j < np; j++)
                    passes[j] = (const char *)hle_ptr(src->tech[i].pass[j]);
                hle_d3d9fx_effect_add_tech_ct(clone, src->tech[i].name, passes,
                    np, src->tech[i].vs, src->tech[i].ps,
                    src->tech[i].vs_ct, src->tech[i].ps_ct);
                free(passes);
            }
            for (uint32_t i = 0; i < src->nstate; i++)
                hle_d3d9fx_effect_add_state(clone, src->state[i].kind, src->state[i].stage,
                    src->state[i].state, src->state[i].value, src->state[i].tech,
                    src->state[i].pass);
            hle_d3d9fx_effect_set_device(clone, dev);
            dst->current = src->current;
            MEM32(out) = clone;
            hr = D3D_OK;
        } else hr = 0x8007000Eu; /* E_OUTOFMEMORY */
    }
    RET(hr, 3);
}

static uint32_t param_data_size(const param_t *p) {
    if (!p) return 0;
    if (p->type == PT_VECTOR) return 16;
    if (p->type == PT_MATRIX) return 64;
    return 4;
}

/* A parameter handle is a guest VA into the shared pool. Compare addresses
 * instead of dereferencing an unchecked guest value. */
static param_t *effect_param(const effect_t *e, uint32_t h) {
    pool_t *pool;
    if (!e || !h) return 0;
    pool = POOL(e->pool);
    if (!pool) return 0;
    for (uint32_t i = 0; i < pool->n; i++)
        if (hle_va(&pool->p[i]) == h) return &pool->p[i];
    return 0;
}

/* SetRawValue(this, parameter, data, byte_offset, bytes). */
static void e_set_raw_value(void) {
    uint32_t hr = D3DERR_INVALIDCALL;
    uint32_t self = A32(0), h = A32(1), data = A32(2), off = A32(3), bytes = A32(4);
    effect_t *e = self ? EFFECT(self) : 0;
    param_t *p = effect_param(e, h);
    if (p && data) {
        if (p->type == PT_TEXTURE) {
            if (off == 0 && bytes == 4) { p->tex = MEM32(data); hr = D3D_OK; }
        } else {
            uint32_t total = param_data_size(p);
            if (off <= total && bytes <= total - off) {
                memcpy((char *)p->f + off, hle_ptr(data), bytes);
                hr = D3D_OK;
            }
        }
        if (hr == D3D_OK) pb_record(e, p);
    }
    RET(hr, 5);
}


/* Public D3DX* descriptor layouts (32-bit guest): see d3dx9effect.h docs.
 * D3DXEFFECT_DESC   { LPCSTR Creator; UINT Parameters, Techniques, Functions; }
 * D3DXTECHNIQUE_DESC{ LPCSTR Name; UINT Passes; LPCSTR Annotations; UINT Count; }
 * D3DXPASS_DESC     { LPCSTR Name; LPCSTR Annotations; UINT Count; }
 * D3DXFUNCTION_DESC { LPCSTR Name; LPCSTR Annotations; UINT Count; }
 * D3DXPARAMETER_DESC{ LPCSTR Name, Semantic; D3DXPARAMETER_CLASS Class;
 *                     D3DXPARAMETER_TYPE Type; UINT Rows, Columns, Elements;
 *                     LPCSTR Annotations; UINT AnnotationsCount, Flags; }
 */
#define E_INVALIDARG_ 0x80070057u
#define E_OUTOFMEMORY_ 0x8007000Eu
static uint8_t *param_bytes(param_t *p, uint32_t need) {
    if (!p) return NULL;
    if (need <= sizeof p->f) return (uint8_t *)p->f;
    if (p->raw_n >= need) return p->raw;
    uint8_t *np = realloc(p->raw, need);
    if (!np) return NULL;
    p->raw = np; p->raw_n = need;
    return np;
}
static void set_vec(param_t *p, uint32_t type, const float *v, int n) {
    p->type = type;
    uint8_t *b = param_bytes(p, (uint32_t)(n * 4));
    if (b) { memcpy(b, v, (size_t)n * 4); if (b == (uint8_t *)p->f) memset(p->f + n, 0, sizeof p->f - (size_t)n * 4); }
}
static void get_vec(param_t *p, float *v, int n) {
    const uint8_t *b = (p->raw && p->raw_n >= (uint32_t)n * 4) ? p->raw : (const uint8_t *)p->f;
    memcpy(v, b, (size_t)n * 4);
}
#define SET_SCALAR(fn, type_t, readfn) static void fn(void) { \
    param_t *p = (param_t *)hle_ptr(A32(1)); \
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3); \
    float v = readfn(A32(2)); set_vec(p, type_t, &v, 1); pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 3); }
static void desc_param(param_t *p, uint32_t out) {
    uint32_t *d = (uint32_t *)hle_ptr(out);
    uint32_t cls = 0, type = 3, rows = 1, cols = 1;   /* scalar float default */
    switch (p->type) {
    case PT_INT:    type = 2; break;
    case PT_BOOL:   type = 1; break;
    case PT_VECTOR: cls = 1; cols = 4; break;
    case PT_MATRIX: cls = 3; rows = 4; cols = 4; break; /* D3DXPC_MATRIX_COLUMNS */
    case PT_TEXTURE:cls = 4; type = 5; break;
    default: break;
    }
    memset(d, 0, 40);
    d[0] = hle_guest_strdup(p->name);
    d[1] = p->semantic[0] ? hle_guest_strdup(p->semantic) : 0;
    d[2] = cls; d[3] = type; d[4] = rows; d[5] = cols; d[6] = 1;
    if (p->annotation[0]) { d[7] = hle_guest_strdup(p->annotation); d[8] = 1; }
    d[9] = 0;                                  /* flags: public header default */
}
uint32_t hle_d3d9fx_param_set_meta(uint32_t handle, const char *semantic, const char *annotation) {
    param_t *p = handle ? (param_t *)hle_ptr(handle) : NULL;
    if (!p) return 0;
    snprintf(p->semantic, sizeof p->semantic, "%s", semantic ? semantic : "");
    snprintf(p->annotation, sizeof p->annotation, "%s", annotation ? annotation : "");
    return 1;
}
static void e_get_desc(void) {
    uint32_t out = A32(1);
    if (!out) RET(E_INVALIDARG_, 2);
    effect_t *e = EFFECT(A32(0));
    uint32_t *d = (uint32_t *)hle_ptr(out);
    d[0] = 0;                                  /* Creator: not published by our compiler */
    d[1] = e->pool ? POOL(e->pool)->n : 0;
    d[2] = e->ntech;
    d[3] = e->nfunctions;
    RET(D3D_OK, 2);
}
static void e_get_param_desc(void) {
    uint32_t h = A32(1), out = A32(2);
    if (!h || !out) RET(E_INVALIDARG_, 3);
    desc_param((param_t *)hle_ptr(h), out);
    RET(D3D_OK, 3);
}
static void e_get_param(void) {
    uint32_t parent = A32(1), idx = A32(2);
    effect_t *e = EFFECT(A32(0));
    pool_t *p = e->pool ? POOL(e->pool) : NULL;
    RET(p && idx < p->n ? hle_va(&p->p[idx]) : 0u, 3);
}
static void e_get_param_semantic(void) {
    effect_t *e = EFFECT(A32(0));
    const char *s = (const char *)hle_ptr(A32(2));
    pool_t *p = e->pool ? POOL(e->pool) : NULL;
    if (p && s) for (uint32_t i = 0; i < p->n; i++)
        if (!strcasecmp(p->p[i].semantic, s)) RET(hle_va(&p->p[i]), 3);
    RET(0u, 3);
}
static void e_get_param_element(void) {
    uint32_t h = A32(1), idx = A32(2);
    RET(h && idx == 0 ? h : 0u, 3);            /* scalar elements only */
}
static void e_get_tech_desc(void) {
    uint32_t h = A32(1), out = A32(2);
    if (!h || !out) RET(E_INVALIDARG_, 3);
    tech_t *t = (tech_t *)hle_ptr(h);
    uint32_t *d = (uint32_t *)hle_ptr(out);
    memset(d, 0, 16);
    d[0] = hle_guest_strdup(t->name); d[1] = t->npass; d[2] = t->nannot;
    RET(D3D_OK, 3);
}
static void e_get_pass_desc(void) {
    uint32_t h = A32(1), out = A32(2);
    if (!h || !out) RET(E_INVALIDARG_, 3);
    uint32_t *d = (uint32_t *)hle_ptr(out);
    memset(d, 0, 12);
    d[0] = h;
    RET(D3D_OK, 3);
}
static void e_get_function_desc(void) {         /* functions are shader entry points by name */
    uint32_t h = A32(1), out = A32(2);
    if (!h || !out) RET(E_INVALIDARG_, 3);
    uint32_t *d = (uint32_t *)hle_ptr(out);
    memset(d, 0, 12);
    d[0] = h;
    RET(D3D_OK, 3);
}
static void e_get_function(void) {              /* by index: shader entry strings are pass shaders */
    effect_t *e = EFFECT(A32(0));
    uint32_t idx = A32(1);
    uint32_t n = 0;
    for (uint32_t t = 0; t < e->ntech; t++)
        for (uint32_t k = 0; k < e->tech[t].npass; k++) {
            if (n++ == idx) RET(e->tech[t].vs[k] ? e->tech[t].vs[k] : e->tech[t].ps[k], 2);
        }
    RET(0u, 2);
}
static void e_get_tech(void) {
    effect_t *e = EFFECT(A32(0));
    uint32_t idx = A32(1);
    RET(idx < e->ntech ? hle_va(&e->tech[idx]) : 0u, 2);
}
static void e_get_pass(void) {
    tech_t *t = (tech_t *)hle_ptr(A32(1));
    uint32_t idx = A32(2);
    RET(t && idx < t->npass ? t->pass[idx] : 0u, 3);
}
static tech_t *find_tech_by_handle(effect_t *e, uint32_t h) {
    if (!e || !h) return NULL;
    for (uint32_t i = 0; i < e->ntech; i++)
        if (hle_va(&e->tech[i]) == h) return &e->tech[i];
    return NULL;
}
static void e_get_annotation(void) {            /* annotation by index */
    effect_t *e = EFFECT(A32(0));
    uint32_t h = A32(1), idx = A32(2);
    tech_t *t = find_tech_by_handle(e, h);
    if (t) RET(idx < t->nannot ? hle_va(&t->annot[idx]) : 0u, 3);
    RET(h && idx == 0 ? h : 0u, 3);
}
static void e_get_annotation_by_name(void) {
    effect_t *e = EFFECT(A32(0));
    uint32_t h = A32(1);
    const char *name = (const char *)hle_ptr(A32(2));
    if (!e || !h || !name) RET(0u, 3);
    tech_t *t = find_tech_by_handle(e, h);
    if (t) {
        for (uint32_t i = 0; i < t->nannot; i++) {
            if (!strcasecmp(t->annot[i].name, name))
                RET(hle_va(&t->annot[i]), 3);
        }
    }
    RET(0u, 3);
}
static void e_set_state_manager(void) {
    effect_t *e = EFFECT(A32(0));
    e->state_mgr = A32(1);
    RET(D3D_OK, 2);
}
static void e_get_state_manager(void) {
    uint32_t out = A32(1);
    if (out) MEM32(out) = EFFECT(A32(0))->state_mgr;
    RET(D3D_OK, 2);                             /* HRESULT + out pointer, per header */
}
static void e_is_parameter_used(void) {
    effect_t *e = EFFECT(A32(0));
    param_t *p = (param_t *)hle_ptr(A32(1));
    tech_t *t = find_tech_by_handle(e, A32(2));
    if (!e || !p || !t) RET(0u, 3);
    int has_ct = 0;
    for (uint32_t i = 0; i < t->npass; i++) {
        if (t->vs_ct[i] || t->ps_ct[i]) has_ct = 1;
        if (ct_find_const(t->vs_ct[i], p->name) || ct_find_const(t->ps_ct[i], p->name))
            RET(1u, 3);
        if (p->type == PT_TEXTURE &&
            (ct_sampler_stage(t->ps_ct[i], p->name, NULL) || ct_sampler_stage(t->vs_ct[i], p->name, NULL)))
            RET(1u, 3);
    }
    int16_t tech_idx = (int16_t)(t - e->tech);
    for (uint32_t i = 0; i < e->nstate; i++) {
        fxstate_t *s = &e->state[i];
        if ((s->tech == tech_idx || s->tech < 0) && s->ref[0] && !strcmp(s->ref, p->name))
            RET(1u, 3);
    }
    RET(has_ct ? 0u : 1u, 3);
}

/* Typed parameter setters/getters. All follow the public ID3DXBaseEffect
 * signatures: (this, handle, value[, count]) with exactly one RET. */

static void e_get_bool(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t *out = (uint32_t *)hle_ptr(A32(2));
    if (!p || !out) RET(E_INVALIDARG_, 3);
    float v; get_vec(p, &v, 1); *out = v != 0.0f;
    RET(D3D_OK, 3);
}
static void e_get_int(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t *out = (uint32_t *)hle_ptr(A32(2));
    if (!p || !out) RET(E_INVALIDARG_, 3);
    float v; get_vec(p, &v, 1); *out = u32(v);
    RET(D3D_OK, 3);
}
static float f32_(uint32_t x) { float v; memcpy(&v, &x, 4); return v; }
static void e_set_value(void) {                 /* (this, handle, data, bytes) */
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t src = A32(2), bytes = A32(3);
    if (!p || !src || !bytes || bytes > 65536) RET(E_INVALIDARG_, 4);
    uint8_t *b = param_bytes(p, bytes);
    if (!b) RET(E_OUTOFMEMORY_, 4);
    memcpy(b, hle_ptr(src), bytes);
    pb_record(EFFECT(A32(0)), p);
    RET(D3D_OK, 4);
}
static void e_get_value(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t dst = A32(2), bytes = A32(3);
    if (!p || !dst || !bytes) RET(E_INVALIDARG_, 4);
    uint32_t n = bytes;
    const uint8_t *b = (p->raw && p->raw_n >= n) ? p->raw : (const uint8_t *)p->f;
    if (n > sizeof p->f && (!p->raw || p->raw_n < n)) n = sizeof p->f;
    memcpy(hle_ptr(dst), b, n);
    RET(D3D_OK, 4);
}
#define ARRAY_SETTER(fn, ty, ncomp) static void fn(void) { \
    param_t *p = (param_t *)hle_ptr(A32(1)); \
    uint32_t src = A32(2), count = A32(3); \
    if (!p || !src || !count || count > 4096) RET(E_INVALIDARG_, 4); \
    const float *s = (const float *)hle_ptr(src); \
    uint8_t *b = param_bytes(p, count * (ncomp) * 4); \
    if (!b) RET(E_OUTOFMEMORY_, 4); \
    for (uint32_t i = 0; i < count * (ncomp); i++) { float v = s[i]; memcpy(b + i * 4, &v, 4); } \
    p->type = (ty); pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 4); }
#define ARRAY_GETTER(fn, ncomp) static void fn(void) { \
    param_t *p = (param_t *)hle_ptr(A32(1)); \
    uint32_t dst = A32(2), count = A32(3); \
    if (!p || !dst || !count) RET(E_INVALIDARG_, 4); \
    const uint8_t *b = (p->raw && p->raw_n >= count * (ncomp) * 4) ? p->raw : (const uint8_t *)p->f; \
    uint32_t n = count * (ncomp) * 4; \
    if (n > sizeof p->f && (!p->raw || p->raw_n < n)) n = sizeof p->f; \
    memcpy(hle_ptr(dst), b, n); RET(D3D_OK, 4); }
ARRAY_SETTER(e_set_bool_array, PT_BOOL, 1)
ARRAY_SETTER(e_set_int_array, PT_INT, 1)
ARRAY_SETTER(e_set_float_array, PT_FLOAT, 1)
ARRAY_SETTER(e_set_vector_array, PT_VECTOR, 4)
ARRAY_SETTER(e_set_matrix_array, PT_MATRIX, 16)
/* SetMatrixPointerArray / SetMatrixTransposePointerArray take an array of
 * pointers to D3DXMATRIX (public d3dx9effect.h), not contiguous floats.
 * Transposed variants transpose every matrix. */
static void matrix_array_set(param_t *p, const float *mats, uint32_t count, int transpose) {
    uint8_t *b = param_bytes(p, count * 16u * 4u);
    if (!b) return;
    for (uint32_t i = 0; i < count; i++)
        for (uint32_t r = 0; r < 4; r++)
            for (uint32_t c = 0; c < 4; c++) {
                float v = mats[i * 16u + (transpose ? c * 4u + r : r * 4u + c)];
                memcpy(b + (i * 16u + r * 4u + c) * 4u, &v, 4);
            }
    p->type = PT_MATRIX;
}
static void e_set_matrix_transpose_array(void) {  /* contiguous array, transpose each */
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t src = A32(2), count = A32(3);
    if (!p || !src || !count || count > 4096) RET(E_INVALIDARG_, 4);
    matrix_array_set(p, (const float *)hle_ptr(src), count, 1);
    pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 4);
}
static void e_set_matrix_pointer_array(void) {    /* array of D3DXMATRIX pointers */
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t src = A32(2), count = A32(3);
    if (!p || !src || !count || count > 4096) RET(E_INVALIDARG_, 4);
    const uint32_t *ptrs = (const uint32_t *)hle_ptr(src);
    float *tmp = (float *)malloc((size_t)count * 16u * 4u);
    if (!tmp) RET(E_OUTOFMEMORY_, 4);
    for (uint32_t i = 0; i < count; i++) {
        const float *m = (const float *)hle_ptr(ptrs[i]);
        memcpy(tmp + i * 16u, m, 16u * 4u);
    }
    matrix_array_set(p, tmp, count, 0);
    free(tmp);
    pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 4);
}
static void e_set_matrix_transpose_pointer_array(void) { /* array of pointers, transpose each */
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t src = A32(2), count = A32(3);
    if (!p || !src || !count || count > 4096) RET(E_INVALIDARG_, 4);
    const uint32_t *ptrs = (const uint32_t *)hle_ptr(src);
    float *tmp = (float *)malloc((size_t)count * 16u * 4u);
    if (!tmp) RET(E_OUTOFMEMORY_, 4);
    for (uint32_t i = 0; i < count; i++) {
        const float *m = (const float *)hle_ptr(ptrs[i]);
        memcpy(tmp + i * 16u, m, 16u * 4u);
    }
    matrix_array_set(p, tmp, count, 1);
    free(tmp);
    pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 4);
}
ARRAY_GETTER(e_get_bool_array, 1)
ARRAY_GETTER(e_get_int_array, 1)
ARRAY_GETTER(e_get_float_array, 1)
ARRAY_GETTER(e_get_vector_array, 4)
ARRAY_GETTER(e_get_matrix_array, 16)
ARRAY_GETTER(e_get_matrix_pointer_array, 16)
ARRAY_GETTER(e_get_matrix_transpose_array, 16)
ARRAY_GETTER(e_get_matrix_transpose_pointer_array, 16)
static void e_get_vector(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t *out = (uint32_t *)hle_ptr(A32(2));
    if (!p || !out) RET(E_INVALIDARG_, 3);
    float v[4]; get_vec(p, v, 4);
    for (int i = 0; i < 4; i++) memcpy(out + i, &v[i], 4);
    RET(D3D_OK, 3);
}
static void e_set_matrix(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3);
    float v[16]; const uint32_t *s = (const uint32_t *)hle_ptr(A32(2));
    for (int i = 0; i < 16; i++) v[i] = f32_(s[i]);
    set_vec(p, PT_MATRIX, v, 16); pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 3);
}
static void e_set_matrix_transpose(void) {       /* transposed input: store column-major */
    param_t *p = (param_t *)hle_ptr(A32(1));
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 3);
    float v[16]; const uint32_t *s = (const uint32_t *)hle_ptr(A32(2));
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) v[c*4+r] = f32_(s[r*4+c]);
    set_vec(p, PT_MATRIX, v, 16); pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 3);
}
static void e_get_matrix(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t *out = (uint32_t *)hle_ptr(A32(2));
    if (!p || !out) RET(E_INVALIDARG_, 3);
    float v[16]; get_vec(p, v, 16);
    for (int i = 0; i < 16; i++) memcpy(out + i, &v[i], 4);
    RET(D3D_OK, 3);
}
static void e_get_matrix_transpose(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t *out = (uint32_t *)hle_ptr(A32(2));
    if (!p || !out) RET(E_INVALIDARG_, 3);
    float v[16]; get_vec(p, v, 16);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) memcpy(out + r*4+c, &v[c*4+r], 4);
    RET(D3D_OK, 3);
}
static void e_set_string(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    const char *s = (const char *)hle_ptr(A32(2));
    if (!p || !s) RET(E_INVALIDARG_, 3);
    p->str_va = hle_guest_strdup(s);
    p->type = PT_INT;
    pb_record(EFFECT(A32(0)), p); RET(D3D_OK, 3);
}
static void e_get_string(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    uint32_t out = A32(2);
    if (!p || !out) RET(E_INVALIDARG_, 3);
    MEM32(out) = p->str_va ? p->str_va : hle_guest_strdup(p->name);
    RET(D3D_OK, 3);
}
static void e_get_pixel_shader(void) {
    effect_t *e = EFFECT(A32(0));
    int t = e->current ? e->current - 1 : 0;
    uint32_t s = A32(2);
    RET((uint32_t)t < e->ntech && s < e->tech[t].npass ? e->tech[t].ps_obj[s] : 0u, 3);
}
static void e_get_vertex_shader(void) {
    effect_t *e = EFFECT(A32(0));
    int t = e->current ? e->current - 1 : 0;
    uint32_t s = A32(2);
    RET((uint32_t)t < e->ntech && s < e->tech[t].npass ? e->tech[t].vs_obj[s] : 0u, 3);
}
static void e_set_array_range(void) {
    param_t *p = (param_t *)hle_ptr(A32(1));
    if (!p) FAIL_RET(D3DERR_INVALIDCALL, 4);
    p->range_start = A32(2); p->range_count = A32(3);
    RET(D3D_OK, 4);
}
static void e_get_function_by_name(void) {       /* no named functions are published by our compiler */
    RET(0u, 2);
}

/* Implemented methods; every other slot of the public 79-slot layout comes from
 * d3dx9_fxvtbl.c as a logged "not supported". */
static const win32hle_shim effect_impl[] = {
    { "GetPool", e_get_pool_out },
    { "GetDesc", e_get_desc },
    { "GetParameterDesc", e_get_param_desc }, { "GetParameter", e_get_param },
    { "GetParameterBySemantic", e_get_param_semantic }, { "GetParameterElement", e_get_param_element },
    { "GetTechniqueDesc", e_get_tech_desc }, { "GetPassDesc", e_get_pass_desc },
    { "GetFunctionDesc", e_get_function_desc }, { "GetFunction", e_get_function },
    { "GetTechnique", e_get_tech }, { "GetPass", e_get_pass },
    { "GetAnnotation", e_get_annotation }, { "GetAnnotationByName", e_get_annotation_by_name },
    { "SetStateManager", e_set_state_manager }, { "GetStateManager", e_get_state_manager },
    { "IsParameterUsed", e_is_parameter_used },
    { "GetFunctionByName", e_get_function_by_name },
    { "SetValue", e_set_value }, { "GetValue", e_get_value },
    { "GetBool", e_get_bool }, { "SetBoolArray", e_set_bool_array }, { "GetBoolArray", e_get_bool_array },
    { "GetInt", e_get_int }, { "SetIntArray", e_set_int_array }, { "GetIntArray", e_get_int_array },
    { "SetFloatArray", e_set_float_array }, { "GetFloatArray", e_get_float_array },
    { "SetVector", e_set_vector }, { "GetVector", e_get_vector },
    { "SetVectorArray", e_set_vector_array }, { "GetVectorArray", e_get_vector_array },
    { "SetMatrix", e_set_matrix }, { "GetMatrix", e_get_matrix },
    { "SetMatrixArray", e_set_matrix_array }, { "GetMatrixArray", e_get_matrix_array },
    { "SetMatrixPointerArray", e_set_matrix_pointer_array }, { "GetMatrixPointerArray", e_get_matrix_pointer_array },
    { "SetMatrixTranspose", e_set_matrix_transpose }, { "GetMatrixTranspose", e_get_matrix_transpose },
    { "SetMatrixTransposeArray", e_set_matrix_transpose_array }, { "GetMatrixTransposeArray", e_get_matrix_transpose_array },
    { "SetMatrixTransposePointerArray", e_set_matrix_transpose_pointer_array },
    { "GetMatrixTransposePointerArray", e_get_matrix_transpose_pointer_array },
    { "SetString", e_set_string }, { "GetString", e_get_string },
    { "GetPixelShader", e_get_pixel_shader }, { "GetVertexShader", e_get_vertex_shader },
    { "SetArrayRange", e_set_array_range },
    { "QueryInterface", d3d_QueryInterface },
    { "AddRef", hle_com_AddRef },
    { "Release", e_release },
    { "Begin", e_begin }, { "End", e_end },
    { "BeginPass", e_beginpass }, { "EndPass", e_endpass },
    { "CommitChanges", e_commit },
    { "GetTechniqueByName", e_tech_by_name },
    { "GetPassByName", e_pass_by_name },
    { "SetTechnique", e_set_tech },
    { "GetCurrentTechnique", e_current_tech },
    { "GetParameterByName", e_param_by_name },
    { "SetFloat", e_set_float }, { "GetFloat", e_get_float },
    { "SetInt", e_set_int }, { "SetBool", e_set_bool },
    { "SetTexture", e_set_texture }, { "GetTexture", e_get_texture },
    { "SetVector", e_set_vector },
    { "GetDevice", e_get_device },
    { "OnLostDevice", e_on_lost },
    { "OnResetDevice", e_on_reset },
    { "ValidateTechnique", e_validate_technique },
    { "FindNextValidTechnique", e_find_next_valid_technique },
    { "BeginParameterBlock", e_begin_paramblock },
    { "EndParameterBlock", e_end_paramblock },
    { "ApplyParameterBlock", e_apply_paramblock },
    { "DeleteParameterBlock", e_delete_paramblock },
    { "CloneEffect", e_clone_effect },
    { "SetRawValue", e_set_raw_value },
    { 0, 0 }
};

uint32_t hle_d3d9fx_effect_new(uint32_t pool) {
    if (!g_vt_effect) g_vt_effect = d3dx9_fx_vtable("ID3DXEffect", 0, effect_impl);
    uint32_t obj = hle_com_new(g_vt_effect, 8 + sizeof(effect_t));
    effect_t *e = EFFECT(obj);
    memset(e, 0, sizeof *e);
    e->pool = pool, e->pass = -1;
    return obj;
}
int hle_d3d9fx_effect_add_tech(uint32_t effect, const char *name, const char **passes, int npass) {
    return hle_d3d9fx_effect_add_tech_full(effect, name, passes, npass, NULL, NULL);
}
int hle_d3d9fx_effect_add_tech_full(uint32_t effect, const char *name, const char **passes, int npass, const uint32_t *vs, const uint32_t *ps) {
    return hle_d3d9fx_effect_add_tech_ct(effect, name, passes, npass, vs, ps, NULL, NULL);
}
static uint32_t ct_from_shader(uint32_t shader_va) {
    if (!shader_va) return 0;
    uint32_t fn = hle_resolve("D3DXGetShaderConstantTable");
    if (!fn) return 0;
    uint32_t *out = (uint32_t *)hle_alloc(4);
    if (!out) return 0;
    MEM32(hle_va(out)) = 0;
    uint32_t rc = hle_call_guest(fn, 2, (uint32_t[]){ shader_va, hle_va(out) });
    uint32_t ct = (rc == D3D_OK) ? MEM32(hle_va(out)) : 0;
    hle_free(out);
    return ct;
}
int hle_d3d9fx_effect_add_tech_ct(uint32_t effect, const char *name, const char **passes, int npass,
                                  const uint32_t *vs, const uint32_t *ps,
                                  const uint32_t *vs_ct, const uint32_t *ps_ct) {
    if (!effect || npass < 0) return 0;
    effect_t *e = EFFECT(effect);
    if (e->ntech >= e->cap_tech) {
        uint32_t nc = e->cap_tech ? e->cap_tech * 2u : 8u;
        tech_t *nt = hle_realloc_zero(e->tech, e->cap_tech * sizeof *nt, nc * sizeof *nt);
        if (!nt) return 0;
        e->tech = nt;
        e->cap_tech = nc;
    }
    tech_t *t = &e->tech[e->ntech];
    memset(t, 0, sizeof *t);
    snprintf(t->name, sizeof t->name, "%s", name ? name : "");
    if (npass > 0) {
        t->pass   = calloc((size_t)npass, sizeof *t->pass);
        t->vs     = calloc((size_t)npass, sizeof *t->vs);
        t->ps     = calloc((size_t)npass, sizeof *t->ps);
        t->vs_ct  = calloc((size_t)npass, sizeof *t->vs_ct);
        t->ps_ct  = calloc((size_t)npass, sizeof *t->ps_ct);
        t->vs_obj = calloc((size_t)npass, sizeof *t->vs_obj);
        t->ps_obj = calloc((size_t)npass, sizeof *t->ps_obj);
        if (!t->pass || !t->vs || !t->ps || !t->vs_ct || !t->ps_ct || !t->vs_obj || !t->ps_obj)
            return 0;
    }
    t->npass = 0;
    for (int i = 0; i < npass; i++) {
        if (!passes || !passes[i]) break;
        t->pass[t->npass] = hle_guest_strdup(passes[i]);
        t->npass++;
        t->vs[i] = vs ? vs[i] : 0;
        t->ps[i] = ps ? ps[i] : 0;
        t->vs_ct[i] = (vs_ct && vs_ct[i]) ? vs_ct[i] : ct_from_shader(t->vs[i]);
        t->ps_ct[i] = (ps_ct && ps_ct[i]) ? ps_ct[i] : ct_from_shader(t->ps[i]);
    }
    return (int)++e->ntech;
}
void hle_d3d9fx_tech_set_annotation(uint32_t effect, int tech_idx, const char *annotation) {
    if (!effect || !annotation || !*annotation) return;
    effect_t *e = EFFECT(effect);
    if (tech_idx < 0 || (uint32_t)tech_idx >= e->ntech) return;
    tech_t *t = &e->tech[tech_idx];

    /* Count ';' to bound the guest-allocated param_t array. */
    uint32_t max_ann = 1;
    for (const char *q = annotation; *q; q++) if (*q == ';') max_ann++;
    param_t *arr = (param_t *)hle_alloc(max_ann * sizeof(param_t));
    if (!arr) return;
    memset(arr, 0, max_ann * sizeof(param_t));

    uint32_t count = 0;
    const char *p = annotation;
    while (*p && count < max_ann) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ';') p++;
        if (!*p) break;

        /* Skip type token (e.g. string, int, float, bool). */
        const char *type_s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != ';' && *p != '=') p++;
        if (!*p || *p == ';') { if (*p == ';') p++; continue; }
        while (*p == ' ' || *p == '\t') p++;

        /* Read annotation name token. */
        const char *name_s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '=' && *p != ';' && *p != '[') p++;
        size_t nlen = (size_t)(p - name_s);
        if (nlen == 0) { while (*p && *p != ';') p++; continue; }

        /* Advance to '=' if present. */
        while (*p && *p != '=' && *p != ';') p++;
        if (*p != '=') { if (*p == ';') p++; continue; }
        p++; /* skip '=' */
        while (*p == ' ' || *p == '\t') p++;

        const char *val_s = p;
        while (*p && *p != ';') {
            if (*p == '"') {
                p++;
                while (*p && *p != '"') { if (*p == '\\' && p[1]) p += 2; else p++; }
                if (*p == '"') p++;
            } else {
                p++;
            }
        }
        const char *val_e = p;
        while (val_e > val_s && (val_e[-1] == ' ' || val_e[-1] == '\t')) val_e--;

        param_t *a = &arr[count++];
        if (nlen >= NAME_LEN) nlen = NAME_LEN - 1;
        memcpy(a->name, name_s, nlen);
        a->name[nlen] = '\0';

        if (val_e - val_s >= 2 && val_s[0] == '"' && val_e[-1] == '"') {
            char buf[512];
            size_t bi = 0;
            for (const char *c = val_s + 1; c < val_e - 1 && bi + 1 < sizeof(buf); c++) {
                if (*c == '\\' && c + 1 < val_e - 1) c++;
                buf[bi++] = *c;
            }
            buf[bi] = '\0';
            a->type = PT_INT;
            a->str_va = hle_guest_strdup(buf);
            snprintf(a->annotation, sizeof a->annotation, "%s", buf);
        } else {
            char buf[64];
            size_t vlen = (size_t)(val_e - val_s);
            if (vlen >= sizeof(buf)) vlen = sizeof(buf) - 1;
            memcpy(buf, val_s, vlen);
            buf[vlen] = '\0';
            if (!strcasecmp(buf, "true")) { a->type = PT_BOOL; a->f[0] = 1.0f; }
            else if (!strcasecmp(buf, "false")) { a->type = PT_BOOL; a->f[0] = 0.0f; }
            else if (!strncasecmp(type_s, "int", 3)) {
                int iv = (int)strtol(buf, NULL, 0);
                a->type = PT_INT;
                memcpy(&a->f[0], &iv, 4);
            } else {
                a->type = PT_FLOAT;
                a->f[0] = strtof(buf, NULL);
            }
            a->str_va = hle_guest_strdup(buf);
        }
    }
    t->annot = arr;
    t->nannot = count;
}
void hle_d3d9fx_tech_add_annot(uint32_t effect, int tech_idx, const char *name, const char *val) {
    if (!effect || !name || !*name) return;
    effect_t *e = EFFECT(effect);
    if (tech_idx < 0 || (uint32_t)tech_idx >= e->ntech) return;
    tech_t *t = &e->tech[tech_idx];
    param_t *arr = (param_t *)hle_realloc_zero(t->annot, t->nannot * sizeof(param_t),
                                               (t->nannot + 1) * sizeof(param_t));
    if (!arr) return;
    t->annot = arr;
    param_t *a = &t->annot[t->nannot++];
    snprintf(a->name, sizeof a->name, "%s", name);
    a->type = PT_INT;
    if (val && *val) {
        a->str_va = hle_guest_strdup(val);
        snprintf(a->annotation, sizeof a->annotation, "%s", val);
    }
}
static fxstate_t *alloc_state(effect_t *e) {
    if (e->nstate >= e->cap_state) {
        uint32_t nc = e->cap_state ? e->cap_state * 2u : 32u;
        fxstate_t *ns = realloc(e->state, nc * sizeof *ns);
        if (!ns) return NULL;
        memset(ns + e->cap_state, 0, (nc - e->cap_state) * sizeof *ns);
        e->state = ns;
        e->cap_state = nc;
    }
    fxstate_t *s = &e->state[e->nstate++];
    memset(s, 0, sizeof *s);
    return s;
}
int hle_d3d9fx_effect_add_state(uint32_t effect, uint32_t kind, uint32_t stage,
                                uint32_t state, uint32_t value, int tech, int pass) {
    effect_t *e = effect ? EFFECT(effect) : NULL;
    if (!e || kind > 4u) return 0;
    fxstate_t *s = alloc_state(e);
    if (!s) return 0;
    s->kind = kind; s->stage = stage; s->state = state; s->value = value;
    s->tech = (int16_t)tech; s->pass = (int16_t)pass;
    return 1;
}
/* Like add_state, but the value is a parameter reference (evaluated from the
 * parameter's current value at BeginPass / CommitChanges). */
int hle_d3d9fx_effect_add_state_ref(uint32_t effect, uint32_t kind, uint32_t stage,
                                    uint32_t state, const char *ref, int tech, int pass) {
    effect_t *e = effect ? EFFECT(effect) : NULL;
    if (!e || kind > 4u || !ref || !*ref) return 0;
    fxstate_t *s = alloc_state(e);
    if (!s) return 0;
    s->kind = kind; s->stage = stage; s->state = state; s->value = 0;
    s->tech = (int16_t)tech; s->pass = (int16_t)pass;
    snprintf(s->ref, sizeof s->ref, "%s", ref);
    return 1;
}
void hle_d3d9fx_effect_set_functions(uint32_t effect, uint32_t n) {
    effect_t *e = effect ? EFFECT(effect) : NULL;
    if (e) e->nfunctions = n;
}
uint32_t hle_d3d9fx_effect_set_device(uint32_t effect, uint32_t dev) {
    if (!effect) return 0;
    effect_t *e = EFFECT(effect);
    if (e->device == dev) return dev;
    if (dev) hle_call_guest(MEM32(MEM32(dev) + 4u), 1, (uint32_t[]){ dev });             /* AddRef */
    if (e->device) { release_shaders(e); hle_call_guest(MEM32(MEM32(e->device) + 8u), 1, (uint32_t[]){ e->device }); }
    e->device = dev;
    return dev;
}
/* Device lost: the shader objects belong to the device and are dropped; the next
 * BeginPass makes them again. */
void hle_d3d9fx_effect_on_lost(uint32_t effect) {
    if (effect) release_shaders(EFFECT(effect));
}
uint32_t hle_d3d9fx_effect_shader_stats(uint32_t effect, uint32_t *live) {
    effect_t *e = effect ? EFFECT(effect) : 0;
    if (live) *live = e ? e->shaders_live : 0;
    return e ? e->shaders_created : 0;
}
uint32_t hle_d3d9fx_effect_stats(uint32_t effect, uint32_t *commits) {
    effect_t *e = effect ? EFFECT(effect) : 0;
    if (!e) return 0;
    if (commits) *commits = e->commits;
    return (e->ntech << 16) | ((uint32_t)(e->pass + 1) << 8) | (uint32_t)(e->begun != 0);
}

const win32hle_shim win32hle_d3d9fx[] = {
    { "D3DXCreateEffectPool", f_create_pool },
    { "d3dx9fx_host::PoolSetFloat", p_set_float }, { "d3dx9fx_host::PoolGetFloat", p_get_float },
    { "d3dx9fx_host::PoolSetInt", p_set_int }, { "d3dx9fx_host::PoolGetInt", p_get_int },
    { "d3dx9fx_host::PoolSetBool", p_set_bool }, { "d3dx9fx_host::PoolGetBool", p_get_bool },
    { "d3dx9fx_host::PoolSetVector", p_set_vector }, { "d3dx9fx_host::PoolGetVector", p_get_vector },
    { "d3dx9fx_host::PoolSetMatrix", p_set_matrix }, { "d3dx9fx_host::PoolGetMatrix", p_get_matrix },
    { "d3dx9fx_host::PoolSetTexture", p_set_texture }, { "d3dx9fx_host::PoolGetTexture", p_get_texture },
    { 0, 0 }
};
