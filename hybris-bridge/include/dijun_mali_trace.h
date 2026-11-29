/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_MALI_TRACE_H
#define DIJUN_MALI_TRACE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DIJUN_TRACE_RING_CAP 256U

typedef struct dijun_trace_event {
    uint64_t seq;
    uint64_t ts_ns;
    uint32_t tid;
    int32_t  code;
    char     cat[24];
    char     msg[160];
} dijun_trace_event_t;

void dijun_trace_init(void);
int  dijun_trace_is_enabled(void);
void dijun_trace_set_enabled(int enabled);
void dijun_trace_set_path(const char *path);
void dijun_trace_logf(const char *cat, int32_t code, const char *fmt, ...);
size_t dijun_trace_snapshot(dijun_trace_event_t *out_events, size_t max_events);
void dijun_trace_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* DIJUN_MALI_TRACE_H */
