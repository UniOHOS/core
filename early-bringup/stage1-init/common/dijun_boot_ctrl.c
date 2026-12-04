/* SPDX-License-Identifier: Apache-2.0
 * dijun_boot_ctrl.c - Independent 64-byte one-shot Boot Control Block ('DJBC')
 */
#define _GNU_SOURCE
#include "dijun_boot_ctrl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static void djbc_set_err(char *buf, size_t cap, const char *msg) {
    if (!buf || cap == 0) return;
    if (!msg) {
        buf[0] = '\0';
        return;
    }
    size_t n = strlen(msg);
    if (n >= cap) n = cap - 1U;
    memcpy(buf, msg, n);
    buf[n] = '\0';
}

static void put_le16(uint8_t out[2], uint16_t v) {
    out[0] = (uint8_t)(v & 0xFFU);
    out[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_le32(uint8_t out[4], uint32_t v) {
    out[0] = (uint8_t)(v & 0xFFU);
    out[1] = (uint8_t)((v >> 8) & 0xFFU);
    out[2] = (uint8_t)((v >> 16) & 0xFFU);
    out[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint16_t get_le16(const uint8_t in[2]) {
    return (uint16_t)((uint16_t)in[0] | ((uint16_t)in[1] << 8));
}

static uint32_t get_le32(const uint8_t in[4]) {
    return (uint32_t)in[0] |
           ((uint32_t)in[1] << 8) |
           ((uint32_t)in[2] << 16) |
           ((uint32_t)in[3] << 24);
}

uint32_t djbc_crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static int pread_exact(int fd, uint8_t *buf, size_t len, off_t off) {
    size_t got = 0;
    while (got < len) {
        ssize_t r = pread(fd, buf + got, len - got, off + (off_t)got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int pwrite_exact(int fd, const uint8_t *buf, size_t len, off_t off) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = pwrite(fd, buf + sent, len - sent, off + (off_t)sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        sent += (size_t)w;
    }
    return 0;
}

static int is_all_zero(const uint8_t *buf, size_t len) {
    uint8_t acc = 0;
    for (size_t i = 0; i < len; ++i) acc |= buf[i];
    return acc == 0;
}

int djbc_pack_block(const djbc_block_t *in, uint8_t out_raw[DJBC_BLOCK_SIZE]) {
    if (!in || !out_raw) return -1;
    if (in->target_mode > DJBC_MODE_AUTO_OTA) return -2;
    if (strcmp(in->slot_hint, "_b") != 0) return -3;

    memset(out_raw, 0, DJBC_BLOCK_SIZE);
    put_le32(out_raw + 0, DJBC_MAGIC_LE);
    put_le16(out_raw + 4, DJBC_VERSION_V1);
    put_le16(out_raw + 6, (uint16_t)(in->flags | DJBC_FLAG_ONESHOT));
    put_le32(out_raw + 8, in->target_mode);
    memcpy(out_raw + 12, "_b", 2U);
    put_le32(out_raw + 16, in->nonce);

    size_t plen = strnlen(in->ota_pkg_path, sizeof(in->ota_pkg_path) - 1U);
    if (plen > 0) {
        memcpy(out_raw + 20, in->ota_pkg_path, plen);
    }
    uint32_t crc = djbc_crc32_ieee(out_raw, 60U);
    put_le32(out_raw + 60, crc);
    return 0;
}

int djbc_unpack_block(const uint8_t raw[DJBC_BLOCK_SIZE], djbc_block_t *out) {
    if (!raw || !out) return -1;
    if (is_all_zero(raw, DJBC_BLOCK_SIZE)) return 0;

    uint32_t magic = get_le32(raw + 0);
    if (magic != DJBC_MAGIC_LE) return -2;

    uint32_t expect_crc = djbc_crc32_ieee(raw, 60U);
    uint32_t got_crc = get_le32(raw + 60);
    if (expect_crc != got_crc) return -3;

    uint16_t ver = get_le16(raw + 4);
    if (ver != DJBC_VERSION_V1) return -4;

    uint32_t mode = get_le32(raw + 8);
    if (mode > DJBC_MODE_AUTO_OTA) return -5;

    memset(out, 0, sizeof(*out));
    out->magic = magic;
    out->version = ver;
    out->flags = get_le16(raw + 6);
    out->target_mode = mode;
    memcpy(out->slot_hint, raw + 12, 3U);
    out->slot_hint[3] = '\0';
    if (strcmp(out->slot_hint, "_b") != 0) return -6;
    out->nonce = get_le32(raw + 16);
    memcpy(out->ota_pkg_path, raw + 20, 39U);
    out->ota_pkg_path[39] = '\0';
    out->crc32 = got_crc;

    if (out->target_mode == DJBC_MODE_AUTO_OTA) {
        if (out->ota_pkg_path[0] != '/' || strstr(out->ota_pkg_path, "..") != NULL) {
            return -7;
        }
    }
    return 1;
}

int djbc_write_oneshot(const char *misc_path, uint32_t target_mode,
                       const char *ota_pkg_path, uint32_t nonce,
                       char *err_buf, size_t err_cap) {
    const char *path = (misc_path && misc_path[0]) ? misc_path : DJBC_MISC_DEFAULT_PATH;
    if (target_mode > DJBC_MODE_AUTO_OTA) {
        djbc_set_err(err_buf, err_cap, "invalid DJBC target_mode");
        return -1;
    }
    if (target_mode == DJBC_MODE_AUTO_OTA) {
        if (!ota_pkg_path || ota_pkg_path[0] != '/' ||
            strlen(ota_pkg_path) >= 40U || strstr(ota_pkg_path, "..") != NULL) {
            djbc_set_err(err_buf, err_cap, "invalid or overlong AUTO_OTA package path");
            return -2;
        }
    }

    int fd = open(path, O_RDWR);
    if (fd < 0) {
        djbc_set_err(err_buf, err_cap, "cannot open misc device for DJBC write");
        return -3;
    }

    uint8_t cur[DJBC_BLOCK_SIZE];
    if (pread_exact(fd, cur, DJBC_BLOCK_SIZE, (off_t)DJBC_MISC_OFFSET) != 0) {
        close(fd);
        djbc_set_err(err_buf, err_cap, "misc smaller than 0x1040 or pread failed");
        return -4;
    }

    /* Guardrail: never overwrite non-zero unknown vendor data at 0x1000 */
    if (!is_all_zero(cur, DJBC_BLOCK_SIZE) && memcmp(cur, DJBC_MAGIC_STR, 4U) != 0) {
        close(fd);
        djbc_set_err(err_buf, err_cap, "BLOCKED: misc+0x1000 holds non-zero non-DJBC data");
        return -5;
    }

    djbc_block_t blk;
    memset(&blk, 0, sizeof(blk));
    blk.magic = DJBC_MAGIC_LE;
    blk.version = DJBC_VERSION_V1;
    blk.flags = DJBC_FLAG_ONESHOT | DJBC_FLAG_SAFE_BRI25;
    blk.target_mode = target_mode;
    memcpy(blk.slot_hint, "_b", 3U);
    blk.nonce = nonce;
    if (ota_pkg_path && ota_pkg_path[0]) {
        snprintf(blk.ota_pkg_path, sizeof(blk.ota_pkg_path), "%s", ota_pkg_path);
    }

    uint8_t raw[DJBC_BLOCK_SIZE];
    if (djbc_pack_block(&blk, raw) != 0) {
        close(fd);
        djbc_set_err(err_buf, err_cap, "failed packing DJBC block");
        return -6;
    }

    if (pwrite_exact(fd, raw, DJBC_BLOCK_SIZE, (off_t)DJBC_MISC_OFFSET) != 0 || fsync(fd) != 0) {
        close(fd);
        djbc_set_err(err_buf, err_cap, "failed pwrite/fsync of DJBC at misc+0x1000");
        return -7;
    }
    close(fd);
    djbc_set_err(err_buf, err_cap, "");
    return 0;
}

int djbc_peek_oneshot(const char *misc_path, djbc_block_t *out_cmd) {
    const char *path = (misc_path && misc_path[0]) ? misc_path : DJBC_MISC_DEFAULT_PATH;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;

    uint8_t raw[DJBC_BLOCK_SIZE];
    if (pread_exact(fd, raw, DJBC_BLOCK_SIZE, (off_t)DJBC_MISC_OFFSET) != 0) {
        close(fd);
        return -2;
    }
    close(fd);
    djbc_block_t tmp;
    int rc = djbc_unpack_block(raw, out_cmd ? out_cmd : &tmp);
    return rc;
}

int djbc_consume_oneshot(const char *misc_path, djbc_block_t *out_cmd) {
    const char *path = (misc_path && misc_path[0]) ? misc_path : DJBC_MISC_DEFAULT_PATH;
    int fd = open(path, O_RDWR);
    if (fd < 0) return -1;

    uint8_t raw[DJBC_BLOCK_SIZE];
    if (pread_exact(fd, raw, DJBC_BLOCK_SIZE, (off_t)DJBC_MISC_OFFSET) != 0) {
        close(fd);
        return -2;
    }
    if (is_all_zero(raw, DJBC_BLOCK_SIZE)) {
        close(fd);
        return 0;
    }
    /* Only clear if it carries DJBC magic; never touch unknown vendor bytes */
    if (memcmp(raw, DJBC_MAGIC_STR, 4U) != 0) {
        close(fd);
        return 0;
    }

    djbc_block_t parsed;
    int urc = djbc_unpack_block(raw, &parsed);

    uint8_t zero_blk[DJBC_BLOCK_SIZE];
    memset(zero_blk, 0, sizeof(zero_blk));
    int clr_err = (pwrite_exact(fd, zero_blk, DJBC_BLOCK_SIZE, (off_t)DJBC_MISC_OFFSET) != 0 ||
                   fsync(fd) != 0);
    close(fd);
    if (clr_err) return -8;
    if (urc <= 0) return urc;
    if (out_cmd) *out_cmd = parsed;
    return 1;
}
