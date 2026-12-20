/*
 * Apple Silicon AArch64 Hardware JIT Oracle Runner
 *
 * Executes arbitrary 32-bit AArch64 instruction words on real Apple Silicon
 * hardware using a MAP_JIT page + pthread_jit_write_protect_np +
 * sys_icache_invalidate, surrounded by an AAPCS64-compliant trampoline that:
 *   - Initializes and captures x0..x17, x19..x28, x30, and NZCV flags
 *   - Provides a 256-byte aligned scratch memory buffer
 *   - Saves/restores host callee-saved registers (x19..x30)
 *   - NEVER writes or clobbers Apple-reserved x18 (verifies x18_preserved=1)
 *   - Maintains 16-byte SP alignment (verifies sp_preserved=1 & sp_aligned=1)
 */

#include <errno.h>
#include <inttypes.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if !defined(__aarch64__) || !defined(__APPLE__)
#error "jit_runner.c requires Apple Silicon (aarch64-apple-darwin)"
#endif

#define SCRATCH_SIZE 256u
#define MAX_INSNS    2048u

typedef struct {
    uint64_t x[31];          /* offset   0 .. 240 (x18 slot unused) */
    uint64_t nzcv;           /* offset 248 (bits [31:28])           */
    uint64_t sp_before;      /* offset 256                          */
    uint64_t sp_after;       /* offset 264                          */
    uint64_t x18_before;     /* offset 272                          */
    uint64_t x18_after;      /* offset 280                          */
    uint64_t ret_addr;       /* offset 288 (&oracle_trampoline_ret) */
    uint64_t jit_entry_addr; /* offset 296 (PC of insn[0])          */
    uint64_t jit_exit_addr;  /* offset 304 (exit stub after insns)  */
    uint64_t scratch_addr;   /* offset 312 (&scratch[0])            */
    uint8_t  scratch[SCRATCH_SIZE] __attribute__((aligned(16))); /* offset 320 */
} OracleState;

_Static_assert(offsetof(OracleState, x) == 0, "x offset");
_Static_assert(offsetof(OracleState, nzcv) == 248, "nzcv offset");
_Static_assert(offsetof(OracleState, sp_before) == 256, "sp_before offset");
_Static_assert(offsetof(OracleState, sp_after) == 264, "sp_after offset");
_Static_assert(offsetof(OracleState, x18_before) == 272, "x18_before offset");
_Static_assert(offsetof(OracleState, x18_after) == 280, "x18_after offset");
_Static_assert(offsetof(OracleState, ret_addr) == 288, "ret_addr offset");
_Static_assert(offsetof(OracleState, jit_entry_addr) == 296, "jit_entry offset");
_Static_assert(offsetof(OracleState, jit_exit_addr) == 304, "jit_exit offset");
_Static_assert(offsetof(OracleState, scratch_addr) == 312, "scratch_addr offset");
_Static_assert(offsetof(OracleState, scratch) == 320, "scratch offset");

extern void oracle_trampoline(OracleState *st, void *jit_preamble);
extern void oracle_trampoline_return(void);

/*
 * AAPCS64 trampoline:
 *   x0 = OracleState *st
 *   x1 = jit_preamble (points to `ldr x0, [x29, #0]` immediately preceding insn[0])
 *
 * Host frame layout (112 bytes, 16-byte aligned):
 *   [sp +  0..95]: saved host x19..x30
 * Test payload sees:
 *   x0..x17, x19..x28, nzcv = initial values from *st
 *   x29 = st (reserved by trampoline for zero-clobber entry/exit)
 *   x30 = st->jit_exit_addr (so `ret x30` returns cleanly)
 *   x18 = untouched (read-only snapshot before/after to verify preservation)
 *   sp  = 16-byte aligned; stack space below sp is safe for test STP/LDP
 */
__asm__(
    ".text\n"
    ".globl _oracle_trampoline\n"
    ".p2align 2\n"
    "_oracle_trampoline:\n"
    "    sub sp, sp, #112\n"
    "    stp x19, x20, [sp, #0]\n"
    "    stp x21, x22, [sp, #16]\n"
    "    stp x23, x24, [sp, #32]\n"
    "    stp x25, x26, [sp, #48]\n"
    "    stp x27, x28, [sp, #64]\n"
    "    stp x29, x30, [sp, #80]\n"
    "\n"
    "    mov x29, x0\n"
    "    mov x2, sp\n"
    "    str x2, [x29, #256]\n"     /* st->sp_before  */
    "    mov x2, x18\n"
    "    str x2, [x29, #272]\n"     /* st->x18_before */
    "\n"
    "    ldr x2, [x29, #248]\n"
    "    msr nzcv, x2\n"
    "\n"
    "    ldp x19, x20, [x29, #152]\n"
    "    ldp x21, x22, [x29, #168]\n"
    "    ldp x23, x24, [x29, #184]\n"
    "    ldp x25, x26, [x29, #200]\n"
    "    ldp x27, x28, [x29, #216]\n"
    "    ldr x30, [x29, #304]\n"    /* x30 = st->jit_exit_addr */
    "\n"
    "    mov x0, x1\n"              /* x0 = jit_preamble */
    "    ldr x1, [x29, #8]\n"
    "    ldp x2, x3, [x29, #16]\n"
    "    ldp x4, x5, [x29, #32]\n"
    "    ldp x6, x7, [x29, #48]\n"
    "    ldp x8, x9, [x29, #64]\n"
    "    ldp x10, x11, [x29, #80]\n"
    "    ldp x12, x13, [x29, #96]\n"
    "    ldp x14, x15, [x29, #112]\n"
    "    ldp x16, x17, [x29, #128]\n"
    "    br x0\n"
    "\n"
    ".globl _oracle_trampoline_return\n"
    ".p2align 2\n"
    "_oracle_trampoline_return:\n"
    "    /* x0 was already saved at [x29, #0] by the JIT exit stub */\n"
    "    str x1, [x29, #8]\n"
    "    stp x2, x3, [x29, #16]\n"
    "    stp x4, x5, [x29, #32]\n"
    "    stp x6, x7, [x29, #48]\n"
    "    stp x8, x9, [x29, #64]\n"
    "    stp x10, x11, [x29, #80]\n"
    "    stp x12, x13, [x29, #96]\n"
    "    stp x14, x15, [x29, #112]\n"
    "    stp x16, x17, [x29, #128]\n"
    "    stp x19, x20, [x29, #152]\n"
    "    stp x21, x22, [x29, #168]\n"
    "    stp x23, x24, [x29, #184]\n"
    "    stp x25, x26, [x29, #200]\n"
    "    stp x27, x28, [x29, #216]\n"
    "    str x30, [x29, #240]\n"
    "\n"
    "    mrs x0, nzcv\n"
    "    str x0, [x29, #248]\n"     /* st->nzcv       */
    "    mov x0, sp\n"
    "    str x0, [x29, #264]\n"     /* st->sp_after   */
    "    mov x0, x18\n"
    "    str x0, [x29, #280]\n"     /* st->x18_after  */
    "\n"
    "    /* Restore host sp before popping host callee-saved registers */\n"
    "    ldr x0, [x29, #256]\n"
    "    mov sp, x0\n"
    "    ldp x19, x20, [sp, #0]\n"
    "    ldp x21, x22, [sp, #16]\n"
    "    ldp x23, x24, [sp, #32]\n"
    "    ldp x25, x26, [sp, #48]\n"
    "    ldp x27, x28, [sp, #64]\n"
    "    ldp x29, x30, [sp, #80]\n"
    "    add sp, sp, #112\n"
    "    ret\n"
);

/* Fixed AArch64 helper instructions for the JIT page preamble/exit stub */
static const uint32_t INSN_LDR_X0_X29_0   = 0xf94003a0u; /* ldr x0, [x29, #0]   */
static const uint32_t INSN_STR_X0_X29_0   = 0xf90003a0u; /* str x0, [x29, #0]   */
static const uint32_t INSN_LDR_X0_X29_288 = 0xf94093a0u; /* ldr x0, [x29, #288] */
static const uint32_t INSN_BR_X0          = 0xd61f0000u; /* br  x0              */

static int parse_u64(const char *s, uint64_t *out) {
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0') {
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}

static int parse_u32_hex(const char *s, uint32_t *out) {
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 16);
    if (errno != 0 || end == s || *end != '\0' || v > 0xffffffffULL) {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_mem_hex(const char *s, uint8_t *buf, size_t max_len) {
    size_t n = strlen(s);
    if (n % 2 != 0 || n / 2 > max_len) {
        return -1;
    }
    for (size_t i = 0; i < n / 2; i++) {
        int hi = hex_nibble(s[2 * i]);
        int lo = hex_nibble(s[2 * i + 1]);
        if (hi < 0 || lo < 0) return -1;
        buf[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

static int execute_case(uint32_t *jit_page,
                        size_t page_size,
                        OracleState *st,
                        const uint32_t *insns,
                        size_t n_insns) {
    size_t total_words = 1 + n_insns + 3;
    size_t total_bytes = total_words * sizeof(uint32_t);
    if (n_insns > MAX_INSNS || total_bytes > page_size) {
        fprintf(stderr, "error: too many instructions (%zu)\n", n_insns);
        return -1;
    }

    st->ret_addr       = (uint64_t)(uintptr_t)&oracle_trampoline_return;
    st->jit_entry_addr = (uint64_t)(uintptr_t)(jit_page + 1);
    st->jit_exit_addr  = (uint64_t)(uintptr_t)(jit_page + 1 + n_insns);
    st->scratch_addr   = (uint64_t)(uintptr_t)&st->scratch[0];

    pthread_jit_write_protect_np(0);
    jit_page[0] = INSN_LDR_X0_X29_0;
    for (size_t i = 0; i < n_insns; i++) {
        jit_page[1 + i] = insns[i];
    }
    jit_page[1 + n_insns + 0] = INSN_STR_X0_X29_0;
    jit_page[1 + n_insns + 1] = INSN_LDR_X0_X29_288;
    jit_page[1 + n_insns + 2] = INSN_BR_X0;
    pthread_jit_write_protect_np(1);

    sys_icache_invalidate(jit_page, total_bytes);

    oracle_trampoline(st, (void *)jit_page);
    return 0;
}

static void print_state_multiline(const OracleState *st) {
    for (int i = 0; i <= 28; i++) {
        if (i == 18) continue;
        printf("x%d=0x%016" PRIx64 "\n", i, st->x[i]);
    }
    printf("x30=0x%016" PRIx64 "\n", st->x[30]);
    printf("nzcv=0x%" PRIx64 "\n", (st->nzcv >> 28) & 0xfu);
    printf("jit_entry=0x%016" PRIx64 "\n", st->jit_entry_addr);
    printf("jit_exit=0x%016" PRIx64 "\n", st->jit_exit_addr);
    printf("scratch_addr=0x%016" PRIx64 "\n", st->scratch_addr);
    printf("x18_preserved=%d\n", st->x18_before == st->x18_after ? 1 : 0);
    printf("sp_preserved=%d\n", st->sp_before == st->sp_after ? 1 : 0);
    printf("sp_aligned=%d\n", ((st->sp_before & 0xfu) == 0 && (st->sp_after & 0xfu) == 0) ? 1 : 0);
    printf("scratch=");
    for (size_t i = 0; i < SCRATCH_SIZE; i++) {
        printf("%02x", st->scratch[i]);
    }
    printf("\n");
}

static void print_state_oneline(const OracleState *st) {
    for (int i = 0; i <= 28; i++) {
        if (i == 18) continue;
        printf("x%d=%016" PRIx64 " ", i, st->x[i]);
    }
    printf("x30=%016" PRIx64 " ", st->x[30]);
    printf("nzcv=%" PRIx64 " ", (st->nzcv >> 28) & 0xfu);
    printf("jit_entry=%016" PRIx64 " ", st->jit_entry_addr);
    printf("jit_exit=%016" PRIx64 " ", st->jit_exit_addr);
    printf("scratch_addr=%016" PRIx64 " ", st->scratch_addr);
    printf("x18_preserved=%d ", st->x18_before == st->x18_after ? 1 : 0);
    printf("sp_preserved=%d ", st->sp_before == st->sp_after ? 1 : 0);
    printf("sp_aligned=%d ", ((st->sp_before & 0xfu) == 0 && (st->sp_after & 0xfu) == 0) ? 1 : 0);
    printf("scratch=");
    for (size_t i = 0; i < SCRATCH_SIZE; i++) {
        printf("%02x", st->scratch[i]);
    }
    printf("\n");
}

/*
 * Batch mode protocol (one test case per stdin line):
 *   Tokens separated by spaces:
 *     x<N>=<hex|dec>       initial register value (N in 0..17, 19..28)
 *     nzcv=<0..f>          initial 4-bit NZCV flags (N=8, Z=4, C=2, V=1)
 *     scratch_reg=<N>      set x<N> = &scratch[0] + optional scratch_off
 *     scratch_off=<u64>    offset added to scratch_addr for scratch_reg
 *     mem=<hexbytes>       initial scratch buffer prefix (up to 256 bytes)
 *     insns=<w0,w1,...>    comma-separated 32-bit hex instruction words
 */
static int run_batch(uint32_t *jit_page, size_t page_size) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    uint32_t insns[MAX_INSNS];

    while ((len = getline(&line, &cap, stdin)) >= 0) {
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0 || line[0] == '#') {
            continue;
        }

        OracleState st;
        memset(&st, 0, sizeof(st));
        size_t n_insns = 0;
        int scratch_reg = -1;
        uint64_t scratch_off = 0;
        int scratch_regs[31];
        int n_scratch_regs = 0;

        char *saveptr = NULL;
        for (char *tok = strtok_r(line, " \t", &saveptr);
             tok != NULL;
             tok = strtok_r(NULL, " \t", &saveptr)) {
            char *eq = strchr(tok, '=');
            if (!eq) {
                fprintf(stderr, "batch error: malformed token '%s'\n", tok);
                free(line);
                return 1;
            }
            *eq = '\0';
            const char *k = tok;
            const char *v = eq + 1;

            if (k[0] == 'x' && k[1] >= '0' && k[1] <= '9') {
                char *end = NULL;
                long idx = strtol(k + 1, &end, 10);
                if (*end != '\0' || idx < 0 || idx > 28 || idx == 18) {
                    fprintf(stderr, "batch error: invalid register '%s'\n", k);
                    free(line);
                    return 1;
                }
                uint64_t val = 0;
                if (parse_u64(v, &val) != 0) {
                    fprintf(stderr, "batch error: invalid value '%s'\n", v);
                    free(line);
                    return 1;
                }
                st.x[idx] = val;
            } else if (strcmp(k, "nzcv") == 0) {
                uint64_t val = 0;
                if (parse_u64(v, &val) != 0 || val > 0xfu) {
                    fprintf(stderr, "batch error: invalid nzcv '%s'\n", v);
                    free(line);
                    return 1;
                }
                st.nzcv = val << 28;
            } else if (strcmp(k, "scratch_reg") == 0) {
                char *end = NULL;
                long idx = strtol(v, &end, 10);
                if (*end != '\0' || idx < 0 || idx > 28 || idx == 18) {
                    fprintf(stderr, "batch error: invalid scratch_reg '%s'\n", v);
                    free(line);
                    return 1;
                }
                scratch_reg = (int)idx;
                if (n_scratch_regs < 31) {
                    scratch_regs[n_scratch_regs++] = scratch_reg;
                }
            } else if (strcmp(k, "scratch_off") == 0) {
                if (parse_u64(v, &scratch_off) != 0) {
                    fprintf(stderr, "batch error: invalid scratch_off '%s'\n", v);
                    free(line);
                    return 1;
                }
            } else if (strcmp(k, "mem") == 0) {
                if (parse_mem_hex(v, st.scratch, SCRATCH_SIZE) != 0) {
                    fprintf(stderr, "batch error: invalid mem hex\n");
                    free(line);
                    return 1;
                }
            } else if (strcmp(k, "insns") == 0) {
                char *copy = strdup(v);
                if (!copy) {
                    free(line);
                    return 1;
                }
                char *isave = NULL;
                for (char *w = strtok_r(copy, ",", &isave);
                     w != NULL;
                     w = strtok_r(NULL, ",", &isave)) {
                    if (n_insns >= MAX_INSNS) {
                        fprintf(stderr, "batch error: too many insns\n");
                        free(copy);
                        free(line);
                        return 1;
                    }
                    if (parse_u32_hex(w, &insns[n_insns++]) != 0) {
                        fprintf(stderr, "batch error: invalid insn '%s'\n", w);
                        free(copy);
                        free(line);
                        return 1;
                    }
                }
                free(copy);
            } else {
                fprintf(stderr, "batch error: unknown key '%s'\n", k);
                free(line);
                return 1;
            }
        }

        uint64_t base = (uint64_t)(uintptr_t)&st.scratch[0];
        for (int i = 0; i < n_scratch_regs; i++) {
            st.x[scratch_regs[i]] = base + scratch_off;
        }

        if (execute_case(jit_page, page_size, &st, insns, n_insns) != 0) {
            free(line);
            return 1;
        }
        print_state_oneline(&st);
    }

    fflush(stdout);
    free(line);
    return 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s --batch\n"
            "  %s [--xN VAL] [--nzcv 0..f] [--scratch-reg N] [--scratch-off OFF] [--mem HEX] WORD0 [WORD1 ...]\n",
            prog, prog);
}

int main(int argc, char **argv) {
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) {
        perror("sysconf(_SC_PAGESIZE)");
        return 1;
    }
    size_t page_size = (size_t)ps;

    void *mem = mmap(NULL,
                     page_size,
                     PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT,
                     -1,
                     0);
    if (mem == MAP_FAILED) {
        perror("mmap(MAP_JIT)");
        return 1;
    }
    uint32_t *jit_page = (uint32_t *)mem;

    if (argc == 2 && strcmp(argv[1], "--batch") == 0) {
        int rc = run_batch(jit_page, page_size);
        munmap(mem, page_size);
        return rc;
    }

    OracleState st;
    memset(&st, 0, sizeof(st));
    uint32_t insns[MAX_INSNS];
    size_t n_insns = 0;
    int x16_explicit = 0;
    int scratch_reg = -1;
    uint64_t scratch_off = 0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(argv[0]);
            munmap(mem, page_size);
            return 0;
        } else if (strncmp(arg, "--x", 3) == 0 && i + 1 < argc) {
            char *end = NULL;
            long idx = strtol(arg + 3, &end, 10);
            if (*end != '\0' || idx < 0 || idx > 28 || idx == 18) {
                fprintf(stderr, "error: invalid register option '%s'\n", arg);
                munmap(mem, page_size);
                return 1;
            }
            if (parse_u64(argv[++i], &st.x[idx]) != 0) {
                fprintf(stderr, "error: invalid value for '%s'\n", arg);
                munmap(mem, page_size);
                return 1;
            }
            if (idx == 16) x16_explicit = 1;
        } else if (strcmp(arg, "--nzcv") == 0 && i + 1 < argc) {
            uint64_t val = 0;
            if (parse_u64(argv[++i], &val) != 0 || val > 0xfu) {
                fprintf(stderr, "error: invalid --nzcv value\n");
                munmap(mem, page_size);
                return 1;
            }
            st.nzcv = val << 28;
        } else if (strcmp(arg, "--scratch-reg") == 0 && i + 1 < argc) {
            char *end = NULL;
            long idx = strtol(argv[++i], &end, 10);
            if (*end != '\0' || idx < 0 || idx > 28 || idx == 18) {
                fprintf(stderr, "error: invalid --scratch-reg\n");
                munmap(mem, page_size);
                return 1;
            }
            scratch_reg = (int)idx;
        } else if (strcmp(arg, "--scratch-off") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], &scratch_off) != 0) {
                fprintf(stderr, "error: invalid --scratch-off\n");
                munmap(mem, page_size);
                return 1;
            }
        } else if (strcmp(arg, "--mem") == 0 && i + 1 < argc) {
            if (parse_mem_hex(argv[++i], st.scratch, SCRATCH_SIZE) != 0) {
                fprintf(stderr, "error: invalid --mem hex\n");
                munmap(mem, page_size);
                return 1;
            }
        } else if (arg[0] == '-') {
            fprintf(stderr, "error: unknown option '%s'\n", arg);
            print_usage(argv[0]);
            munmap(mem, page_size);
            return 1;
        } else {
            if (n_insns >= MAX_INSNS) {
                fprintf(stderr, "error: too many instruction words\n");
                munmap(mem, page_size);
                return 1;
            }
            if (parse_u32_hex(arg, &insns[n_insns++]) != 0) {
                fprintf(stderr, "error: invalid 32-bit hex word '%s'\n", arg);
                munmap(mem, page_size);
                return 1;
            }
        }
    }

    if (n_insns == 0) {
        print_usage(argv[0]);
        munmap(mem, page_size);
        return 1;
    }

    if (scratch_reg >= 0) {
        st.x[scratch_reg] = (uint64_t)(uintptr_t)&st.scratch[0] + scratch_off;
    } else if (!x16_explicit) {
        st.x[16] = (uint64_t)(uintptr_t)&st.scratch[0] + scratch_off;
    }

    if (execute_case(jit_page, page_size, &st, insns, n_insns) != 0) {
        munmap(mem, page_size);
        return 1;
    }

    print_state_multiline(&st);
    munmap(mem, page_size);
    return 0;
}
