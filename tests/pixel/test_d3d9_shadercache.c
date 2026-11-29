/* Shader cache: one compile per distinct input, warm hit without vkd3d,
 * key separation, damaged entry replacement and concurrent writes.
 * TEST: needs=vkd3d  (the cold compile needs the library; the warm run
 * uses SHADER_CACHE_ONLY=1 with HLE_VKD3D_SHADER pointing nowhere).
 */
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "win32hle.h"
#include "host.h"
#include "d3dx9_hlsl.h"
#include "d3dx9_shadercache.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }

static const char *SRC =
    "float4 main(float2 uv : TEXCOORD0) : COLOR {\n"
    "  float4 c = float4(uv.x, uv.y, 0.0, 1.0);\n"
    "  return c * 0.5;\n"
    "}\n";

static int compile_one(const char *src, const char *profile,
                       const hle_vkd3d_macro *defs, unsigned ndef,
                       unsigned flags, hle_vkd3d_code *out, char **msgs,
                       uint64_t *ns) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int rc = hle_vkd3d_compile_hlsl(src, strlen(src), "effect.fx", "main", profile,
                                    defs, ndef, NULL, NULL, NULL, flags, out, msgs);
    clock_gettime(CLOCK_MONOTONIC, &b);
    *ns = (uint64_t)(b.tv_sec - a.tv_sec) * 1000000000ull + (uint64_t)(b.tv_nsec - a.tv_nsec);
    return rc;
}

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* Two threads compile DIFFERENT shaders into the same cache directory. */
static void *thread_compile(void *arg) {
    long id = (long)arg;
    char src[512];
    snprintf(src, sizeof src,
             "float4 main(float2 uv : TEXCOORD0) : COLOR { return float4(uv.x * %ld, uv.y, 0, 1); }\n", id + 2);
    hle_vkd3d_code code = { 0 };
    char *msgs = NULL;
    uint64_t ns;
    int rc = compile_one(src, "ps_2_0", NULL, 0, 0, &code, &msgs, &ns);
    if (rc != HLE_VKD3D_OK) __atomic_fetch_add(&fails, 1, __ATOMIC_RELAXED);
    hle_vkd3d_free_messages(msgs);
    hle_vkd3d_free_code(&code);
    return NULL;
}

static void corrupt_one_entry(const char *dir) {
    /* Find the first .pcsc file and flip a byte inside its payload. */
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "for f in '%s'/*.pcsc; do "
             "[ -f \"$f\" ] && printf '\\001' | dd of=\"$f\" bs=1 seek=60 conv=notrunc status=none; "
             "done", dir);
    int rc = system(cmd);
    (void)rc;
}

int main(void) {
    const char *cache_only = getenv("SHADER_CACHE_ONLY");
    char *dir = getenv("PCRECOMP_SHADER_CACHE");
    static char own_dir[256];
    if (!dir) {
        snprintf(own_dir, sizeof own_dir, "/tmp/pcrecomp-shadercache-selftest-%ld", (long)getpid());
        mkdir(own_dir, 0777);
        setenv("PCRECOMP_SHADER_CACHE", own_dir, 1);
        setenv("PCRECOMP_VKD3D_TOKEN", "fixed-test-token", 1);
        dir = own_dir;
    }

    recomp_host_init();
    if (cache_only && *cache_only && strcmp(cache_only, "0")) {
        hle_vkd3d_code code = { 0 };
        char *msgs = NULL;
        uint64_t ns;
        unsigned before = hle_vkd3d_compile_calls();
        int rc = compile_one(SRC, "ps_2_0", NULL, 0, 0, &code, &msgs, &ns);
        ok("warm compile succeeds without vkd3d", rc == HLE_VKD3D_OK && code.code && code.size);
        ok("warm compile made zero vkd3d calls", hle_vkd3d_compile_calls() == before);
        hle_vkd3d_free_messages(msgs);
        hle_vkd3d_free_code(&code);
        printf(fails ? "test_d3d9_shadercache: FAILED\n" : "test_d3d9_shadercache: OK (warm)\n");
        return fails != 0;
    }

    hle_vkd3d_code code = { 0 }, code2 = { 0 };
    char *msgs = NULL, *msgs2 = NULL;
    uint64_t cold_ns = 0, warm_ns = 0;

    unsigned before = hle_vkd3d_compile_calls();
    ok("cold compile", compile_one(SRC, "ps_2_0", NULL, 0, 0, &code, &msgs, &cold_ns) == HLE_VKD3D_OK);
    unsigned after_first = hle_vkd3d_compile_calls();
    ok("cold compile called vkd3d", after_first > before);
    hle_vkd3d_free_messages(msgs); msgs = NULL;
    hle_vkd3d_free_code(&code);

    ok("warm compile", compile_one(SRC, "ps_2_0", NULL, 0, 0, &code2, &msgs2, &warm_ns) == HLE_VKD3D_OK);
    ok("warm compile made zero additional vkd3d calls", hle_vkd3d_compile_calls() == after_first);
    ok("warm bytecode is non-empty", code2.code && code2.size);
    printf("    cold=%.3f ms warm=%.3f ms\n", cold_ns / 1e6, warm_ns / 1e6);
    hle_vkd3d_free_messages(msgs2); msgs2 = NULL;
    hle_vkd3d_free_code(&code2);

    /* A different define, flag or profile must be a different entry. */
    hle_vkd3d_macro d = { "FOO", "1" };
    before = hle_vkd3d_compile_calls();
    hle_vkd3d_code c3 = { 0 }; char *m3 = NULL;
    compile_one(SRC, "ps_2_0", &d, 1, 0, &c3, &m3, &warm_ns);
    ok("changed define => new compile", hle_vkd3d_compile_calls() > before);
    hle_vkd3d_free_messages(m3); hle_vkd3d_free_code(&c3);
    before = hle_vkd3d_compile_calls();
    hle_vkd3d_code c4 = { 0 }; char *m4 = NULL;
    compile_one(SRC, "ps_2_0", NULL, 0, 2, &c4, &m4, &warm_ns);
    ok("changed flags => new compile", hle_vkd3d_compile_calls() > before);
    hle_vkd3d_free_messages(m4); hle_vkd3d_free_code(&c4);
    before = hle_vkd3d_compile_calls();
    hle_vkd3d_code c5 = { 0 }; char *m5 = NULL;
    compile_one(SRC, "vs_2_0", NULL, 0, 0, &c5, &m5, &warm_ns);
    ok("changed profile => new compile", hle_vkd3d_compile_calls() > before);
    hle_vkd3d_free_messages(m5); hle_vkd3d_free_code(&c5);

    /* Damaged entry: must be detected and replaced by a fresh compile. */
    corrupt_one_entry(dir);
    before = hle_vkd3d_compile_calls();
    hle_vkd3d_code c6 = { 0 }; char *m6 = NULL;
    compile_one(SRC, "ps_2_0", NULL, 0, 0, &c6, &m6, &warm_ns);
    ok("damaged entry recompiled", hle_vkd3d_compile_calls() > before);
    hle_vkd3d_free_messages(m6); hle_vkd3d_free_code(&c6);

    /* Concurrent writes into the same directory. */
    pthread_t th[4];
    for (long i = 0; i < 4; i++) pthread_create(&th[i], NULL, thread_compile, (void *)i);
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    ok("concurrent writers produced no errors", fails == 0);

    printf(fails ? "test_d3d9_shadercache: FAILED\n" : "test_d3d9_shadercache: OK\n");
    return fails != 0;
}
