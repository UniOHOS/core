/* SPDX-License-Identifier: Apache-2.0
 * dijun_prop_area.h — Exact Android 17 (SDK 37) Bionic /dev/__properties__ initializer
 * and dual property_service / property_service_for_system protocol handler.
 */
#ifndef DIJUN_PROP_AREA_H
#define DIJUN_PROP_AREA_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DIJUN_PROP_AREA_MAGIC   0x504f5250u /* "PROP" */
#define DIJUN_PROP_AREA_VERSION 0xfc6ed0abu
#define DIJUN_PROP_AREA_SIZE    (512u * 1024u)
#define DIJUN_PROP_HEADER_SIZE  128u
#define DIJUN_PROP_DATA_SIZE    (DIJUN_PROP_AREA_SIZE - DIJUN_PROP_HEADER_SIZE)
#define DIJUN_PROP_VALUE_MAX    92u
/* Verified at libc.so:0x79e40: root prop_bt (20B) + dirty_backup (92B) = 0x70 (112B) */
#define DIJUN_PROP_INIT_USED    0x70u

#define DIJUN_PROP_MSG_SETPROP  0x00010001u
#define DIJUN_PROP_MSG_SETPROP2 0x00020001u
#define DIJUN_PROP_SUCCESS      0

struct dijun_prop_ctx {
    char     dir_path[256];
    uint8_t *area_map;       /* mmap of u:object_r:default_prop:s0 */
    uint8_t *serial_map;     /* mmap of properties_serial */
    int      sock_std;       /* /dev/socket/property_service */
    int      sock_sys;       /* /dev/socket/property_service_for_system */
    uint32_t prop_count;
};

int dijun_prop_init(struct dijun_prop_ctx *ctx, const char *prop_dir);
int dijun_prop_set(struct dijun_prop_ctx *ctx, const char *name, const char *value);
int dijun_prop_get(const struct dijun_prop_ctx *ctx, const char *name, char *out_val, size_t cap);
int dijun_prop_load_file(struct dijun_prop_ctx *ctx, const char *file_path, bool allow_ro_override);
int dijun_prop_open_sockets(struct dijun_prop_ctx *ctx, const char *sock_std_path, const char *sock_sys_path);
int dijun_prop_handle_client(struct dijun_prop_ctx *ctx, int client_fd,
                             void (*on_change)(const char *key, const char *val, void *user),
                             void *user);
void dijun_prop_close(struct dijun_prop_ctx *ctx);

#ifdef __cplusplus
}
#endif

#endif /* DIJUN_PROP_AREA_H */
