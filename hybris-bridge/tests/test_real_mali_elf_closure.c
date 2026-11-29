/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "dijun_bionic_abi.h"
#include "dijun_bionic_loader.h"
#include "ohos_musl_exports.h"

#include <elf.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void *dijun_bionic_bridge_resolve_unified(const char *name, void *user);

static int cmp_str_ptr(const void *a, const void *b) {
    const char *ka = (const char *)a;
    const char *const *kb = (const char *const *)b;
    return strcmp(ka, *kb);
}

static void *host_musl_audit_resolver(const char *name, void *user) {
    (void)user;
    if (!name) return NULL;
    if (bsearch(name, g_ohos_musl_exports, g_ohos_musl_exports_count,
                sizeof(g_ohos_musl_exports[0]), cmp_str_ptr) != NULL) {
        return (void *)(uintptr_t)0x60000001ULL;
    }
    return NULL;
}

static int verify_mali_hmi_binary(const char *mali_path) {
    FILE *fp = fopen(mali_path, "rb");
    if (!fp) {
        fprintf(stderr, "FAIL: cannot open %s\n", mali_path);
        return -1;
    }
    Elf64_Ehdr eh;
    if (fread(&eh, 1, sizeof(eh), fp) != sizeof(eh)) {
        fclose(fp);
        return -1;
    }
    fseek(fp, (long)eh.e_phoff, SEEK_SET);
    Elf64_Phdr *ph = (Elf64_Phdr *)calloc(eh.e_phnum, sizeof(Elf64_Phdr));
    if (!ph || fread(ph, sizeof(Elf64_Phdr), eh.e_phnum, fp) != eh.e_phnum) {
        free(ph);
        fclose(fp);
        return -1;
    }

    /* Check PT_LOAD flags strictly W^X and read VA 0x2a80018 (HMI) */
    uint64_t hmi_va = 0x2a80018ULL;
    uint32_t hmi_tag = 0;
    int rwx_cnt = 0;
    for (uint16_t i = 0; i < eh.e_phnum; ++i) {
        if (ph[i].p_type == PT_LOAD) {
            if ((ph[i].p_flags & (PF_W | PF_X)) == (PF_W | PF_X)) rwx_cnt++;
            if (hmi_va >= ph[i].p_vaddr && hmi_va + 4 <= ph[i].p_vaddr + ph[i].p_filesz) {
                uint64_t foff = ph[i].p_offset + (hmi_va - ph[i].p_vaddr);
                fseek(fp, (long)foff, SEEK_SET);
                if (fread(&hmi_tag, 1, 4, fp) != 4) hmi_tag = 0;
            }
        }
    }
    free(ph);
    fclose(fp);

    if (rwx_cnt != 0 || hmi_tag != BIONIC_HWVULKAN_MODULE_TAG) {
        fprintf(stderr, "FAIL: Mali HMI check tag=0x%08x expected=0x%08x rwx=%d\n",
                hmi_tag, BIONIC_HWVULKAN_MODULE_TAG, rwx_cnt);
        return -1;
    }
    printf("[OK] real libGLES_mali.so HMI tag=0x%08x ('HWMT') rwx=%d\n", hmi_tag, rwx_cnt);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "Usage: %s <libz.so> <libc++.so> <libdijun_mali_bionic_shim.so> <libGLES_mali.so>\n", argv[0]);
        return 2;
    }
    const char *paths[4] = { argv[1], argv[2], argv[3], argv[4] };
    const uint64_t expected_relr[4] = { 28ULL, 517ULL, 29ULL, 101392ULL };
    const char *labels[4] = { "libz.so", "libc++.so", "libdijun_mali_bionic_shim.so", "libGLES_mali.so" };

    /* 1. Per-DSO RELR / DT_ANDROID_RELR decode count assertions */
    for (size_t i = 0; i < 4; ++i) {
        dijun_closure_stats_t single_st;
        char single_err[256] = {};
        (void)dijun_loader_audit_elf_closure(&paths[i], 1,
                                             dijun_bionic_bridge_resolve_unified,
                                             host_musl_audit_resolver, NULL,
                                             &single_st, single_err, sizeof(single_err));
        printf("[RELR] %s relr_relocs=%llu expected=%llu\n",
               labels[i],
               (unsigned long long)single_st.relr_relocs,
               (unsigned long long)expected_relr[i]);
        if (single_st.relr_relocs != expected_relr[i] || single_st.unknown_relocs != 0) {
            fprintf(stderr, "FAIL: %s RELR count mismatch got=%llu expected=%llu (err=%s)\n",
                    labels[i],
                    (unsigned long long)single_st.relr_relocs,
                    (unsigned long long)expected_relr[i],
                    single_err);
            return 1;
        }
    }

    /* 2. Full 4-DSO combined closure audit */
    dijun_closure_stats_t st;
    char err[256] = {};
    int rc = dijun_loader_audit_elf_closure(paths, 4,
                                            dijun_bionic_bridge_resolve_unified,
                                            host_musl_audit_resolver, NULL,
                                            &st, err, sizeof(err));
    const uint64_t expected_total_relr =
        expected_relr[0] + expected_relr[1] + expected_relr[2] + expected_relr[3];
    printf("Closure rc=%d dso=%u tls_mods=%u relr=%llu android_rela=%llu rela=%llu jmprel=%llu tlsdesc=%llu\n",
           rc, st.dso_count, st.tls_module_count,
           (unsigned long long)st.relr_relocs,
           (unsigned long long)st.android_rela_relocs,
           (unsigned long long)st.rela_relocs,
           (unsigned long long)st.jmp_relocs,
           (unsigned long long)st.tlsdesc_relocs);
    printf("Imports=%u override=%u internal_bionic=%u host_musl=%u weak_null=%u unresolved=%u unknown_reloc=%llu\n",
           st.total_imports, st.resolved_override, st.resolved_internal_bionic,
           st.resolved_host_musl, st.resolved_weak_null, st.unresolved_strong,
           (unsigned long long)st.unknown_relocs);

    for (uint32_t i = 0; i < st.unresolved_strong && i < DIJUN_LOADER_MAX_UNRES; ++i) {
        fprintf(stderr, "  UNRESOLVED[%u]: %s\n", i, st.unresolved_names[i]);
    }

    if (rc != 0 || st.unresolved_strong != 0 || st.unknown_relocs != 0 ||
        st.dso_count != 4 || st.relr_relocs != expected_total_relr ||
        st.tls_module_count < 2 || st.tlsdesc_relocs == 0) {
        fprintf(stderr, "FAIL: ELF closure invariants failed (relr=%llu expected=%llu err=%s)\n",
                (unsigned long long)st.relr_relocs,
                (unsigned long long)expected_total_relr,
                err);
        return 1;
    }
    if (verify_mali_hmi_binary(paths[3]) != 0) {
        return 1;
    }
    printf("TEST_REAL_MALI_ELF_CLOSURE=PASS\n");
    return 0;
}
