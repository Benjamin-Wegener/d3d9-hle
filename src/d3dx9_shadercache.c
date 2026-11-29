/*
 * d3dx9_shadercache.c - portable on-disk cache for compiled HLSL shaders.
 *
 * Format (all little-endian DWORDs; checksum SHA-256 over everything before
 * it): magic "PCSC", format version, key[32], profile_len + profile bytes,
 * code_len + code bytes, messages_len + messages bytes, checksum[32].
 * Writes go to a unique temporary file and are atomically renamed, so two
 * threads (or two processes) never see a half-written entry.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/stat.h>
#include "d3dx9_shadercache.h"

#define CACHE_MAGIC 0x43535043u   /* "PCSC" little-endian */
#define CACHE_VERSION 1u

/* ---- SHA-256 (FIPS 180-4), written from the public algorithm specification. */
static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
void hle_sha256(const void *data, size_t len, unsigned char out[32]) {
    static const uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t h[8] = { 0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                      0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u };
    uint64_t bits = (uint64_t)len * 8u;
    size_t total = (len + 9u + 63u) & ~(size_t)63u;
    unsigned char *buf = (unsigned char *)calloc(total, 1);
    if (!buf) return;
    memcpy(buf, data, len);
    buf[len] = 0x80;
    for (size_t i = 0; i < 8; i++) buf[total - 1 - i] = (unsigned char)(bits >> (8 * i));
    for (size_t off = 0; off < total; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)buf[off + 4*i] << 24) | ((uint32_t)buf[off + 4*i + 1] << 16) |
                   ((uint32_t)buf[off + 4*i + 2] << 8) | buf[off + 4*i + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = ror(w[i-15],7) ^ ror(w[i-15],18) ^ (w[i-15] >> 3);
            uint32_t s1 = ror(w[i-2],17) ^ ror(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = ror(e,6) ^ ror(e,11) ^ ror(e,25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = ror(a,2) ^ ror(a,13) ^ ror(a,22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    free(buf);
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) out[i*4+j] = (unsigned char)(h[i] >> (24 - 8*j));
}

/* ---- cache directory and entry I/O. */
static int cache_enabled(void) {
    const char *v = getenv("PCRECOMP_SHADER_CACHE");
    return !(v && !strcmp(v, "0"));
}

static void cache_dir(char *out, size_t cap) {
    const char *v = getenv("PCRECOMP_SHADER_CACHE");
    if (v && *v && strcmp(v, "0")) {
        snprintf(out, cap, "%s", v);
        return;
    }
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) snprintf(out, cap, "%s/pcrecomp/shaders", xdg);
    else {
        const char *home = getenv("HOME");
        snprintf(out, cap, "%s/Library/Caches/pcrecomp/shaders", home ? home : ".");
    }
}

static void entry_path(char *out, size_t cap, const void *key, size_t key_len) {
    char dir[1024];
    cache_dir(dir, sizeof dir);
    unsigned char h[32];
    hle_sha256(key, key_len, h);
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + i*2, 3, "%02x", h[i]);
    snprintf(out, cap, "%s/%s.pcsc", dir, hex);
}

static void put32(unsigned char *p, uint32_t v) {
    p[0]=(unsigned char)v; p[1]=(unsigned char)(v>>8);
    p[2]=(unsigned char)(v>>16); p[3]=(unsigned char)(v>>24);
}
static uint32_t get32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

int hle_shader_cache_get(const void *key, size_t key_len,
                         char **profile, void **code, size_t *code_size,
                         char **messages) {
    *profile = NULL; *code = NULL; *code_size = 0; *messages = NULL;
    if (!cache_enabled()) return 0;
    char path[1200];
    entry_path(path, sizeof path, key, key_len);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 76) { fclose(f); return 0; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return 0; }
    fclose(f);
    if (get32(buf) != CACHE_MAGIC || get32(buf + 4) != CACHE_VERSION) { free(buf); return 0; }
    size_t payload = (size_t)sz - 32;
    unsigned char sum[32];
    hle_sha256(buf, payload, sum);
    if (memcmp(sum, buf + payload, 32)) { free(buf); return 0; }  /* damaged: recompile */
    size_t p = 8 + 32;  /* magic, version, key */
    if (p + 4 > payload) { free(buf); return 0; }
    uint32_t plen = get32(buf + p); p += 4;
    if (plen > payload - p) { free(buf); return 0; }
    *profile = (char *)malloc(plen + 1);
    if (!*profile) { free(buf); return 0; }
    memcpy(*profile, buf + p, plen); (*profile)[plen] = 0; p += plen;
    if (p + 4 > payload) goto bad;
    uint32_t clen = get32(buf + p); p += 4;
    if (clen > payload - p) goto bad;
    *code = malloc(clen ? clen : 1);
    if (!*code) goto bad;
    if (clen) memcpy(*code, buf + p, clen);
    *code_size = clen; p += clen;
    if (p + 4 > payload) goto bad;
    uint32_t mlen = get32(buf + p); p += 4;
    if (mlen > payload - p) goto bad;
    if (mlen) {
        *messages = (char *)malloc(mlen + 1);
        if (!*messages) goto bad;
        memcpy(*messages, buf + p, mlen); (*messages)[mlen] = 0;
    }
    free(buf);
    return 1;
bad:
    free(*profile); *profile = NULL;
    free(*code); *code = NULL; *code_size = 0;
    free(*messages); *messages = NULL;
    free(buf);
    return 0;
}

int hle_shader_cache_put(const void *key, size_t key_len,
                         const char *profile, const void *code, size_t code_size,
                         const char *messages) {
    if (!cache_enabled()) return 0;
    char path[1200];
    entry_path(path, sizeof path, key, key_len);
    char dir[1024];
    cache_dir(dir, sizeof dir);
    /* mkdir -p only the last two levels; ancestors are expected to exist. */
    char parent[1024];
    snprintf(parent, sizeof parent, "%s", dir);
    char *slash = strrchr(parent, '/');
    if (slash) { *slash = 0; mkdir(parent, 0777); }
    mkdir(dir, 0777);

    size_t plen = strlen(profile), mlen = messages ? strlen(messages) : 0;
    size_t payload = 8 + 32 + 4 + plen + 4 + code_size + 4 + mlen;
    size_t sz = payload + 32;
    unsigned char *buf = (unsigned char *)calloc(sz, 1);
    if (!buf) return 0;
    put32(buf, CACHE_MAGIC);
    put32(buf + 4, CACHE_VERSION);
    memcpy(buf + 8, key, key_len);
    size_t p = 8 + 32;
    put32(buf + p, (uint32_t)plen); p += 4;
    memcpy(buf + p, profile, plen); p += plen;
    put32(buf + p, (uint32_t)code_size); p += 4;
    if (code_size) memcpy(buf + p, code, code_size);
    p += code_size;
    put32(buf + p, (uint32_t)mlen); p += 4;
    if (mlen) memcpy(buf + p, messages, mlen);
    p += mlen;
    hle_sha256(buf, payload, buf + payload);

    /* Unique temporary name: pid + a static atomic counter (no two threads
     * in one process write the same file), then rename over the target. */
    static uint32_t seq;
    uint32_t n = __sync_fetch_and_add(&seq, 1u);
    char tmp[1250];
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld.%u", path, (long)getpid(), n);
    FILE *f = fopen(tmp, "wb");
    if (!f) { free(buf); return 0; }
    int ok = fwrite(buf, 1, sz, f) == sz;
    if (fclose(f)) ok = 0;
    free(buf);
    if (!ok) { unlink(tmp); return 0; }
    if (rename(tmp, path)) { unlink(tmp); return 0; }
    return 1;
}

void hle_shader_cache_free(void *p) { free(p); }
