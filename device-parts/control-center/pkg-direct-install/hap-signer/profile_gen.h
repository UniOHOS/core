/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_PROFILE_GEN_H
#define DIJUN_PROFILE_GEN_H

#include "sha256_p256.h"
#include <stddef.h>
#include <stdint.h>

#define MAX_EXTRACTED_PERMS 128

typedef struct {
    char bundle_name[256];
    char perms[MAX_EXTRACTED_PERMS][128];
    size_t num_perms;
} hap_module_meta_t;

int parse_module_json_meta(const char *json, size_t len, hap_module_meta_t *meta);

/* Generate UTF-8 OpenHarmony .p7b JSON payload (profile_type: "release" or "debug") */
int generate_provision_profile_json_ex(const hap_module_meta_t *meta,
                                       const char *app_cert_pem_path,
                                       const x509_cert_info_t *app_cert,
                                       const char *apl,
                                       const char *dist_type,
                                       const char *profile_type,
                                       char **json_out, size_t *json_len_out);

/* Backward-compatible wrapper defaulting to profile_type="release" */
int generate_provision_profile_json(const hap_module_meta_t *meta,
                                    const char *app_cert_pem_path,
                                    const x509_cert_info_t *app_cert,
                                    const char *apl,
                                    const char *dist_type,
                                    char **json_out, size_t *json_len_out);

#endif /* DIJUN_PROFILE_GEN_H */
