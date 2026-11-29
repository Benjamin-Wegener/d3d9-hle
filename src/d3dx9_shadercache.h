/*
 * d3dx9_shadercache.h - on-disk cache for HLSL -> D3D9 bytecode translation.
 *
 * A cache entry is keyed by a SHA-256 over the full compile input (source,
 * entry, profile, flags, defines, vkd3d version and cache format version).
 * Bytecode, compiler messages and the profile actually used are stored with a
 * checksum; a damaged entry is ignored and recompiled. No vkd3d library is
 * loaded on a cache hit, so a program can run with only the cache present.
 */
#ifndef WIN32HLE_D3DX9_SHADER_CACHE_H
#define WIN32HLE_D3DX9_SHADER_CACHE_H

#include <stddef.h>

/* Return 1 on a valid hit. *profile is a malloc'd string (the profile that
 * was actually used, possibly a fallback); *code is malloc'd; *messages is a
 * malloc'd NUL-terminated string or NULL. All three are owned by the caller. */
int hle_shader_cache_get(const void *key, size_t key_len,
                         char **profile, void **code, size_t *code_size,
                         char **messages);
/* Store one entry. Returns 1 on success, 0 when the cache is disabled or an
 * I/O error occurred (never fatal: the caller can still use the fresh code). */
int hle_shader_cache_put(const void *key, size_t key_len,
                         const char *profile, const void *code, size_t code_size,
                         const char *messages);
/* Free a buffer returned by hle_shader_cache_get. */
void hle_shader_cache_free(void *p);

/* SHA-256 of a byte string, 32 bytes into out[]. Public FIPS 180-4 algorithm. */
void hle_sha256(const void *data, size_t len, unsigned char out[32]);

#endif /* WIN32HLE_D3DX9_SHADER_CACHE_H */
