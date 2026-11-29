/* SPDX-License-Identifier: Apache-2.0
 * anco_adbd_relay_core.c - Wave 4.6 Single-Threaded Lock-Free epoll Non-Blocking
 * Multiplexed Network Proxy & Relay Engine:
 *   1. HTTP CONNECT WAN Proxy (172.31.240.1:10808): >= 128 concurrent non-blocking
 *      streams (W46_PROXY_MAX_STREAMS = 128), upstream HTTP proxy chaining, SSRF
 *      guard, and automatic mtalk.google.com:5228 cgroup freezer wakeup hook.
 *   2. UDP DNS Forwarder (172.31.240.1:5353 -> WAN DNS): >= 128 concurrent
 *      inflight non-blocking UDP queries via epoll.
 *   3. Bidirectional ADB TCP Relay (127.0.0.1:5556 -> 172.31.240.2:5557):
 *      non-blocking epoll multiplexer, usb_ffs_opened == 0, fd_delta == 0.
 *
 * Strictly zero fchmod / abort / __assert_fail / system / popen / emutls.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "w45_anco_gms.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

static int set_nonblock_nodelay(int fd, bool is_tcp) {
    if (fd < 0) return ANCO_ERR_ARG;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0 && (fl & O_NONBLOCK) == 0) {
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
    if (is_tcp) {
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    return ANCO_OK;
}

static inline uint64_t pack_ep_tag(uint32_t role, uint16_t gen, uint16_t slot) {
    return ((uint64_t)role << 32) | ((uint64_t)gen << 16) | (uint64_t)slot;
}

static inline void unpack_ep_tag(uint64_t tag, uint32_t *role, uint16_t *gen, uint16_t *slot) {
    *role = (uint32_t)(tag >> 32);
    *gen = (uint16_t)((tag >> 16) & 0xFFFFu);
    *slot = (uint16_t)(tag & 0xFFFFu);
}

static int start_nonblock_tcp_connect(const char *ip, uint16_t port, bool *out_connected) {
    if (out_connected) *out_connected = false;
    if (!ip || !ip[0] || port == 0) return ANCO_ERR_ARG;

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &dst.sin_addr) != 1) {
        return ANCO_ERR_ARG;
    }

    int ufd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (ufd < 0) return -errno;
    int one = 1;
    (void)setsockopt(ufd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    int rc = connect(ufd, (const struct sockaddr *)&dst, sizeof(dst));
    if (rc == 0) {
        if (out_connected) *out_connected = true;
        return ufd;
    }
    if (errno == EINPROGRESS) {
        return ufd;
    }
    int e = -errno;
    close(ufd);
    return e;
}

static bool parse_host_port_pair(const char *spec, char *out_ip, size_t ip_cap, uint16_t *out_port) {
    if (!spec || !spec[0] || !out_ip || ip_cap == 0 || !out_port) return false;
    const char *colon = strrchr(spec, ':');
    if (!colon || colon == spec) return false;
    size_t ilen = (size_t)(colon - spec);
    while (ilen > 0 && (spec[0] == ' ' || spec[0] == '\t')) {
        spec++;
        ilen--;
    }
    if (ilen == 0 || ilen >= ip_cap) return false;
    memcpy(out_ip, spec, ilen);
    out_ip[ilen] = '\0';
    char *endp = NULL;
    long p = strtol(colon + 1, &endp, 10);
    if (p < 1 || p > 65535) return false;
    *out_port = (uint16_t)p;
    return true;
}

/* ---------------- 1. Epoll Non-Blocking ADB TCP Relay (usb_ffs_opened == 0) ---------------- */

#define ADB_MAX_STREAMS 64u
#define ADB_ROLE_LISTEN 1u
#define ADB_ROLE_CLIENT 2u
#define ADB_ROLE_UPSTRM 3u

typedef struct {
    bool     active;
    bool     up_connecting;
    bool     c_eof;
    bool     u_eof;
    uint16_t gen;
    int      cfd;
    int      ufd;
    uint32_t c_ev;
    uint32_t u_ev;
    uint64_t last_ms;
    size_t   c2u_len;
    size_t   c2u_off;
    size_t   u2c_len;
    size_t   u2c_off;
    uint8_t  c2u[16384];
    uint8_t  u2c[16384];
} adb_ep_stream_t;

static void adb_close_slot(int epfd, adb_ep_stream_t *s, uint32_t *active_cnt) {
    if (!s->active) return;
    if (s->cfd >= 0) {
        (void)epoll_ctl(epfd, EPOLL_CTL_DEL, s->cfd, NULL);
        close(s->cfd);
        s->cfd = -1;
    }
    if (s->ufd >= 0) {
        (void)epoll_ctl(epfd, EPOLL_CTL_DEL, s->ufd, NULL);
        close(s->ufd);
        s->ufd = -1;
    }
    s->active = false;
    s->gen++;
    if (active_cnt && *active_cnt > 0) (*active_cnt)--;
}

static void adb_sync_events(int epfd, adb_ep_stream_t *s, uint16_t idx) {
    if (!s->active) return;
    if (s->cfd >= 0) {
        uint32_t want_c = EPOLLRDHUP;
        if (!s->up_connecting && !s->c_eof && s->c2u_len == 0) want_c |= EPOLLIN;
        if (!s->up_connecting && s->u2c_off < s->u2c_len) want_c |= EPOLLOUT;
        if (want_c != s->c_ev) {
            struct epoll_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.events = want_c;
            ev.data.u64 = pack_ep_tag(ADB_ROLE_CLIENT, s->gen, idx);
            if (epoll_ctl(epfd, EPOLL_CTL_MOD, s->cfd, &ev) == 0) s->c_ev = want_c;
        }
    }
    if (s->ufd >= 0) {
        uint32_t want_u = EPOLLRDHUP;
        if (s->up_connecting) {
            want_u |= EPOLLOUT;
        } else {
            if (!s->u_eof && s->u2c_len == 0) want_u |= EPOLLIN;
            if (s->c2u_off < s->c2u_len) want_u |= EPOLLOUT;
        }
        if (want_u != s->u_ev) {
            struct epoll_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.events = want_u;
            ev.data.u64 = pack_ep_tag(ADB_ROLE_UPSTRM, s->gen, idx);
            if (epoll_ctl(epfd, EPOLL_CTL_MOD, s->ufd, &ev) == 0) s->u_ev = want_u;
        }
    }
}

static void adb_pump_slot(int epfd, adb_ep_stream_t *s, uint16_t idx,
                          w45_adbd_relay_stats_t *stats, uint32_t *active_cnt) {
    if (!s->active) return;
    uint64_t now_ms = w45_mono_ms();

    if (s->up_connecting) {
        int so_err = 0;
        socklen_t sl = sizeof(so_err);
        if (getsockopt(s->ufd, SOL_SOCKET, SO_ERROR, &so_err, &sl) != 0 || so_err != 0) {
            adb_close_slot(epfd, s, active_cnt);
            return;
        }
        s->up_connecting = false;
        s->last_ms = now_ms;
        if (stats) {
            atomic_fetch_add_explicit(&stats->upstream_connected, 1ull, memory_order_relaxed);
        }
    }

    for (int iter = 0; iter < 4; ++iter) {
        bool progress = false;
        if (!s->c_eof && s->c2u_len == 0 && s->cfd >= 0) {
            ssize_t r = recv(s->cfd, s->c2u, sizeof(s->c2u), 0);
            if (r > 0) {
                s->c2u_len = (size_t)r;
                s->c2u_off = 0;
                s->last_ms = now_ms;
                progress = true;
            } else if (r == 0) {
                s->c_eof = true;
                if (s->c2u_len == 0 && s->ufd >= 0) (void)shutdown(s->ufd, SHUT_WR);
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                adb_close_slot(epfd, s, active_cnt);
                return;
            }
        }
        if (s->c2u_off < s->c2u_len && s->ufd >= 0) {
            ssize_t w = send(s->ufd, s->c2u + s->c2u_off, s->c2u_len - s->c2u_off, MSG_NOSIGNAL);
            if (w > 0) {
                s->c2u_off += (size_t)w;
                s->last_ms = now_ms;
                progress = true;
                if (stats) {
                    atomic_fetch_add_explicit(&stats->bytes_client_to_cont, (uint64_t)w, memory_order_relaxed);
                }
                if (s->c2u_off == s->c2u_len) {
                    s->c2u_off = 0;
                    s->c2u_len = 0;
                    if (s->c_eof) (void)shutdown(s->ufd, SHUT_WR);
                }
            } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                adb_close_slot(epfd, s, active_cnt);
                return;
            }
        }
        if (!s->u_eof && s->u2c_len == 0 && s->ufd >= 0) {
            ssize_t r = recv(s->ufd, s->u2c, sizeof(s->u2c), 0);
            if (r > 0) {
                s->u2c_len = (size_t)r;
                s->u2c_off = 0;
                s->last_ms = now_ms;
                progress = true;
            } else if (r == 0) {
                s->u_eof = true;
                if (s->u2c_len == 0 && s->cfd >= 0) (void)shutdown(s->cfd, SHUT_WR);
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                adb_close_slot(epfd, s, active_cnt);
                return;
            }
        }
        if (s->u2c_off < s->u2c_len && s->cfd >= 0) {
            ssize_t w = send(s->cfd, s->u2c + s->u2c_off, s->u2c_len - s->u2c_off, MSG_NOSIGNAL);
            if (w > 0) {
                s->u2c_off += (size_t)w;
                s->last_ms = now_ms;
                progress = true;
                if (stats) {
                    atomic_fetch_add_explicit(&stats->bytes_cont_to_client, (uint64_t)w, memory_order_relaxed);
                }
                if (s->u2c_off == s->u2c_len) {
                    s->u2c_off = 0;
                    s->u2c_len = 0;
                    if (s->u_eof) (void)shutdown(s->cfd, SHUT_WR);
                }
            } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                adb_close_slot(epfd, s, active_cnt);
                return;
            }
        }
        if (!progress) break;
    }

    if (s->c_eof && s->u_eof && s->c2u_len == 0 && s->u2c_len == 0) {
        adb_close_slot(epfd, s, active_cnt);
        return;
    }
    adb_sync_events(epfd, s, idx);
}

int w45_adbd_run_relay(const w45_adbd_relay_cfg_t *cfg, volatile int *stop_flag,
                       uint16_t *out_bound_port, w45_adbd_relay_stats_t *stats) {
    if (!cfg) return ANCO_ERR_ARG;
    if (stats) {
        atomic_init(&stats->sessions_accepted, 0ull);
        atomic_init(&stats->upstream_connected, 0ull);
        atomic_init(&stats->bytes_client_to_cont, 0ull);
        atomic_init(&stats->bytes_cont_to_client, 0ull);
        atomic_init(&stats->usb_ffs_opened, 0u);
    }

    int lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (lfd < 0) return -errno;
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(cfg->listen_port);
    const char *lip = cfg->listen_ip[0] ? cfg->listen_ip : W45_ADBD_HOST_LISTEN_IP;
    if (inet_pton(AF_INET, lip, &sin.sin_addr) != 1) {
        close(lfd);
        return ANCO_ERR_ARG;
    }
    if (bind(lfd, (const struct sockaddr *)&sin, sizeof(sin)) != 0 || listen(lfd, 64) != 0) {
        int e = -errno;
        close(lfd);
        return e;
    }
    if (out_bound_port) {
        struct sockaddr_in q;
        socklen_t ql = sizeof(q);
        uint16_t bp = cfg->listen_port;
        if (getsockname(lfd, (struct sockaddr *)&q, &ql) == 0) bp = ntohs(q.sin_port);
        __atomic_store_n(out_bound_port, bp, __ATOMIC_RELEASE);
    }

    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) {
        int e = -errno;
        close(lfd);
        return e;
    }

    adb_ep_stream_t *slots = (adb_ep_stream_t *)calloc(ADB_MAX_STREAMS, sizeof(*slots));
    if (!slots) {
        close(epfd);
        close(lfd);
        return ANCO_ERR_NOMEM;
    }
    for (size_t i = 0; i < ADB_MAX_STREAMS; ++i) {
        slots[i].cfd = -1;
        slots[i].ufd = -1;
        slots[i].gen = 1u;
    }

    struct epoll_event lev;
    memset(&lev, 0, sizeof(lev));
    lev.events = EPOLLIN;
    lev.data.u64 = pack_ep_tag(ADB_ROLE_LISTEN, 0u, 0u);
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &lev) != 0) {
        int e = -errno;
        free(slots);
        close(epfd);
        close(lfd);
        return e;
    }

    const char *uip = cfg->upstream_ip[0] ? cfg->upstream_ip : W45_ADBD_CONT_UPSTREAM_IP;
    uint16_t uport = cfg->upstream_port ? cfg->upstream_port : W45_ADBD_CONT_UPSTREAM_PORT;
    uint64_t idle_ms = (cfg->io_timeout_ms > 0) ? (uint64_t)cfg->io_timeout_ms : 5000ull;
    uint32_t accepted = 0;
    uint32_t active_cnt = 0;

    struct epoll_event evs[64];
    while (!stop_flag || !__atomic_load_n(stop_flag, __ATOMIC_ACQUIRE)) {
        if (cfg->max_sessions > 0 && accepted >= cfg->max_sessions) {
            if (lfd >= 0) {
                (void)epoll_ctl(epfd, EPOLL_CTL_DEL, lfd, NULL);
                close(lfd);
                lfd = -1;
            }
            if (active_cnt == 0) break;
        }

        int n = epoll_wait(epfd, evs, 64, 50);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        uint64_t now_ms = w45_mono_ms();
        for (int i = 0; i < n; ++i) {
            uint32_t role = 0;
            uint16_t gen = 0, idx = 0;
            unpack_ep_tag(evs[i].data.u64, &role, &gen, &idx);
            if (role == ADB_ROLE_LISTEN && lfd >= 0) {
                while (cfg->max_sessions == 0 || accepted < cfg->max_sessions) {
                    int cfd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (cfd < 0) break;
                    (void)set_nonblock_nodelay(cfd, true);
                    int free_idx = -1;
                    for (uint16_t k = 0; k < ADB_MAX_STREAMS; ++k) {
                        if (!slots[k].active) { free_idx = (int)k; break; }
                    }
                    if (free_idx < 0) {
                        close(cfd);
                        break;
                    }
                    accepted++;
                    if (stats) {
                        atomic_fetch_add_explicit(&stats->sessions_accepted, 1ull, memory_order_relaxed);
                    }
                    bool conn_now = false;
                    int ufd = start_nonblock_tcp_connect(uip, uport, &conn_now);
                    if (ufd < 0) {
                        close(cfd);
                        continue;
                    }
                    adb_ep_stream_t *s = &slots[free_idx];
                    uint16_t keep_gen = s->gen;
                    memset(s, 0, sizeof(*s));
                    s->gen = keep_gen;
                    s->active = true;
                    s->up_connecting = !conn_now;
                    s->cfd = cfd;
                    s->ufd = ufd;
                    s->last_ms = now_ms;
                    active_cnt++;
                    if (conn_now && stats) {
                        atomic_fetch_add_explicit(&stats->upstream_connected, 1ull, memory_order_relaxed);
                    }

                    struct epoll_event cev, uev;
                    memset(&cev, 0, sizeof(cev));
                    memset(&uev, 0, sizeof(uev));
                    cev.events = conn_now ? (EPOLLIN | EPOLLRDHUP) : EPOLLRDHUP;
                    cev.data.u64 = pack_ep_tag(ADB_ROLE_CLIENT, s->gen, (uint16_t)free_idx);
                    uev.events = conn_now ? (EPOLLIN | EPOLLRDHUP) : (EPOLLOUT | EPOLLRDHUP);
                    uev.data.u64 = pack_ep_tag(ADB_ROLE_UPSTRM, s->gen, (uint16_t)free_idx);
                    s->c_ev = cev.events;
                    s->u_ev = uev.events;
                    if (epoll_ctl(epfd, EPOLL_CTL_ADD, cfd, &cev) != 0 ||
                        epoll_ctl(epfd, EPOLL_CTL_ADD, ufd, &uev) != 0) {
                        adb_close_slot(epfd, s, &active_cnt);
                    }
                }
            } else if ((role == ADB_ROLE_CLIENT || role == ADB_ROLE_UPSTRM) && idx < ADB_MAX_STREAMS) {
                adb_ep_stream_t *s = &slots[idx];
                if (!s->active || s->gen != gen) continue;
                adb_pump_slot(epfd, s, idx, stats, &active_cnt);
            }
        }

        for (uint16_t k = 0; k < ADB_MAX_STREAMS; ++k) {
            if (slots[k].active && now_ms > slots[k].last_ms && (now_ms - slots[k].last_ms) > idle_ms) {
                adb_close_slot(epfd, &slots[k], &active_cnt);
            }
        }
    }

    for (uint16_t k = 0; k < ADB_MAX_STREAMS; ++k) {
        adb_close_slot(epfd, &slots[k], &active_cnt);
    }
    free(slots);
    if (lfd >= 0) close(lfd);
    close(epfd);
    return ANCO_OK;
}

/* ---------------- 2. Epoll Non-Blocking Concurrent UDP DNS Forwarder (>=128 Inflight) ---------------- */

#define DNS_ROLE_LISTEN 1u
#define DNS_ROLE_UPSTRM 2u

typedef struct {
    bool               active;
    uint16_t           gen;
    int                ufd;
    struct sockaddr_in cli_addr;
    socklen_t          cli_len;
    uint64_t           expire_ms;
} dns_inflight_t;

int w45_dns_udp_relay_run(const char *listen_ip, uint16_t listen_port,
                          const char *upstream_dns_ip, uint16_t upstream_dns_port,
                          uint32_t max_queries, int timeout_ms, volatile int *stop_flag,
                          uint16_t *out_bound_port, _Atomic uint64_t *out_queries_relayed) {
    if (out_queries_relayed) atomic_store(out_queries_relayed, 0ull);
    const char *lip = (listen_ip && listen_ip[0]) ? listen_ip : W45_VETH_HOST_IP;
    const char *uip = (upstream_dns_ip && upstream_dns_ip[0]) ? upstream_dns_ip : W45_DNS_PRIMARY;
    uint16_t uport = upstream_dns_port ? upstream_dns_port : 53u;

    struct sockaddr_in laddr, uaddr;
    memset(&laddr, 0, sizeof(laddr));
    memset(&uaddr, 0, sizeof(uaddr));
    laddr.sin_family = AF_INET;
    laddr.sin_port = htons(listen_port);
    uaddr.sin_family = AF_INET;
    uaddr.sin_port = htons(uport);
    if (inet_pton(AF_INET, lip, &laddr.sin_addr) != 1 ||
        inet_pton(AF_INET, uip, &uaddr.sin_addr) != 1) {
        return ANCO_ERR_ARG;
    }

    int lfd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (lfd < 0) return -errno;
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef IP_FREEBIND
    (void)setsockopt(lfd, IPPROTO_IP, IP_FREEBIND, &one, sizeof(one));
#endif
    if (bind(lfd, (const struct sockaddr *)&laddr, sizeof(laddr)) != 0) {
        int e = -errno;
        close(lfd);
        return e;
    }
    if (out_bound_port) {
        struct sockaddr_in q;
        socklen_t ql = sizeof(q);
        uint16_t bp = listen_port;
        if (getsockname(lfd, (struct sockaddr *)&q, &ql) == 0) bp = ntohs(q.sin_port);
        __atomic_store_n(out_bound_port, bp, __ATOMIC_RELEASE);
    }

    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) {
        int e = -errno;
        close(lfd);
        return e;
    }

    dns_inflight_t *slots = (dns_inflight_t *)calloc(W46_DNS_MAX_INFLIGHT, sizeof(*slots));
    if (!slots) {
        close(epfd);
        close(lfd);
        return ANCO_ERR_NOMEM;
    }
    for (size_t i = 0; i < W46_DNS_MAX_INFLIGHT; ++i) {
        slots[i].ufd = -1;
        slots[i].gen = 1u;
    }

    struct epoll_event lev;
    memset(&lev, 0, sizeof(lev));
    lev.events = EPOLLIN;
    lev.data.u64 = pack_ep_tag(DNS_ROLE_LISTEN, 0u, 0u);
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &lev) != 0) {
        int e = -errno;
        free(slots);
        close(epfd);
        close(lfd);
        return e;
    }

    uint64_t wait_ms = (timeout_ms > 0) ? (uint64_t)timeout_ms : 1500ull;
    uint32_t dispatched = 0;
    uint32_t completed = 0;
    uint32_t inflight = 0;
    bool listen_enabled = true;
    struct epoll_event evs[64];

    while (!stop_flag || !__atomic_load_n(stop_flag, __ATOMIC_ACQUIRE)) {
        if (max_queries > 0 && completed >= max_queries) break;
        if (max_queries > 0 && dispatched >= max_queries && inflight == 0) break;

        if (max_queries > 0 && dispatched >= max_queries && listen_enabled) {
            (void)epoll_ctl(epfd, EPOLL_CTL_DEL, lfd, NULL);
            listen_enabled = false;
        }

        int n = epoll_wait(epfd, evs, 64, 50);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        uint64_t now_ms = w45_mono_ms();

        for (int i = 0; i < n; ++i) {
            uint32_t role = 0;
            uint16_t gen = 0, idx = 0;
            unpack_ep_tag(evs[i].data.u64, &role, &gen, &idx);

            if (role == DNS_ROLE_LISTEN && listen_enabled) {
                while (max_queries == 0 || dispatched < max_queries) {
                    uint8_t pkt[2048];
                    struct sockaddr_in cli;
                    socklen_t clen = sizeof(cli);
                    ssize_t r = recvfrom(lfd, pkt, sizeof(pkt), 0, (struct sockaddr *)&cli, &clen);
                    if (r < 0) break;
                    if (r < 12) continue;

                    int free_idx = -1;
                    for (uint16_t k = 0; k < W46_DNS_MAX_INFLIGHT; ++k) {
                        if (!slots[k].active) { free_idx = (int)k; break; }
                    }
                    if (free_idx < 0) break;

                    int ufd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
                    if (ufd < 0) continue;
                    if (sendto(ufd, pkt, (size_t)r, 0,
                               (const struct sockaddr *)&uaddr, sizeof(uaddr)) != r) {
                        close(ufd);
                        continue;
                    }

                    dns_inflight_t *s = &slots[free_idx];
                    s->active = true;
                    s->ufd = ufd;
                    s->cli_addr = cli;
                    s->cli_len = clen;
                    s->expire_ms = now_ms + wait_ms;

                    struct epoll_event uev;
                    memset(&uev, 0, sizeof(uev));
                    uev.events = EPOLLIN;
                    uev.data.u64 = pack_ep_tag(DNS_ROLE_UPSTRM, s->gen, (uint16_t)free_idx);
                    if (epoll_ctl(epfd, EPOLL_CTL_ADD, ufd, &uev) != 0) {
                        close(ufd);
                        s->ufd = -1;
                        s->active = false;
                        continue;
                    }
                    dispatched++;
                    inflight++;
                }
            } else if (role == DNS_ROLE_UPSTRM && idx < W46_DNS_MAX_INFLIGHT) {
                dns_inflight_t *s = &slots[idx];
                if (!s->active || s->gen != gen) continue;
                uint8_t resp[2048];
                ssize_t ur = recvfrom(s->ufd, resp, sizeof(resp), 0, NULL, NULL);
                if (ur >= 12) {
                    if (sendto(lfd, resp, (size_t)ur, 0,
                               (const struct sockaddr *)&s->cli_addr, s->cli_len) == ur) {
                        completed++;
                        if (out_queries_relayed) {
                            atomic_fetch_add_explicit(out_queries_relayed, 1ull, memory_order_relaxed);
                        }
                    }
                }
                (void)epoll_ctl(epfd, EPOLL_CTL_DEL, s->ufd, NULL);
                close(s->ufd);
                s->ufd = -1;
                s->active = false;
                s->gen++;
                if (inflight > 0) inflight--;
            }
        }

        for (uint16_t k = 0; k < W46_DNS_MAX_INFLIGHT; ++k) {
            if (slots[k].active && now_ms >= slots[k].expire_ms) {
                (void)epoll_ctl(epfd, EPOLL_CTL_DEL, slots[k].ufd, NULL);
                close(slots[k].ufd);
                slots[k].ufd = -1;
                slots[k].active = false;
                slots[k].gen++;
                if (inflight > 0) inflight--;
            }
        }
    }

    for (uint16_t k = 0; k < W46_DNS_MAX_INFLIGHT; ++k) {
        if (slots[k].active && slots[k].ufd >= 0) {
            (void)epoll_ctl(epfd, EPOLL_CTL_DEL, slots[k].ufd, NULL);
            close(slots[k].ufd);
        }
    }
    free(slots);
    close(lfd);
    close(epfd);
    return ANCO_OK;
}

/* ---------------- 3. Epoll Non-Blocking HTTP CONNECT Proxy (>=128 Concurrent Streams) ---------------- */

#define PRX_ROLE_LISTEN 1u
#define PRX_ROLE_CLIENT 2u
#define PRX_ROLE_UPSTRM 3u

typedef enum {
    PRX_IDLE              = 0,
    PRX_READ_HDR          = 1,
    PRX_CONNECTING_DIRECT = 2,
    PRX_CONNECTING_CHAIN  = 3,
    PRX_SEND_CHAIN_REQ    = 4,
    PRX_READ_CHAIN_RESP   = 5,
    PRX_SEND_CLIENT_REPLY = 6,
    PRX_TUNNELING         = 7
} prx_state_t;

typedef struct {
    bool        active;
    bool        close_after_reply;
    bool        is_mtalk_5228;
    bool        c_eof;
    bool        u_eof;
    uint16_t    gen;
    uint16_t    target_port;
    prx_state_t state;
    int         cfd;
    int         ufd;
    uint32_t    c_ev;
    uint32_t    u_ev;
    uint64_t    last_ms;
    char        target_host[256];
    char        hdr_buf[2048];
    size_t      hdr_len;
    char        ctrl_buf[512];
    size_t      ctrl_len;
    size_t      ctrl_off;
    size_t      c2u_len;
    size_t      c2u_off;
    size_t      u2c_len;
    size_t      u2c_off;
    uint8_t     c2u[16384];
    uint8_t     u2c[16384];
} prx_stream_t;

static bool parse_connect_authority(const char *req, size_t len,
                                    char *out_host, size_t host_cap, uint16_t *out_port) {
    if (len < 16 || strncmp(req, "CONNECT ", 8) != 0) return false;
    const char *p = req + 8;
    const char *sp = (const char *)memchr(p, ' ', len - 8);
    if (!sp || sp == p) return false;
    const char *colon = NULL;
    for (const char *c = p; c < sp; ++c) {
        if (*c == ':') colon = c;
    }
    if (!colon || colon == p || colon + 1 >= sp) return false;
    size_t hlen = (size_t)(colon - p);
    if (hlen >= host_cap) return false;
    memcpy(out_host, p, hlen);
    out_host[hlen] = '\0';

    char pbuf[16];
    size_t plen = (size_t)(sp - (colon + 1));
    if (plen == 0 || plen >= sizeof(pbuf)) return false;
    memcpy(pbuf, colon + 1, plen);
    pbuf[plen] = '\0';
    long port = strtol(pbuf, NULL, 10);
    if (port < 1 || port > 65535) return false;
    *out_port = (uint16_t)port;
    return true;
}

static int resolve_wan_ipv4(const char *host, char *out_ip, size_t ip_cap) {
    struct in_addr direct_in;
    if (inet_pton(AF_INET, host, &direct_in) == 1) {
        uint32_t h = ntohl(direct_in.s_addr);
        if ((h >> 24) == 127u || (h & 0xFFFFFFFCu) == 0xAC1FF000u) {
            return ANCO_ERR_REDLINE_PATH;
        }
        w45_str_copy(out_ip, ip_cap, host);
        return ANCO_OK;
    }
    if (strcasecmp(host, "localhost") == 0) return ANCO_ERR_REDLINE_PATH;

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        return ANCO_ERR_NOENT;
    }
    struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
    uint32_t addr_h = ntohl(sin->sin_addr.s_addr);
    if ((addr_h >> 24) == 127u || (addr_h & 0xFFFFFFFCu) == 0xAC1FF000u) {
        freeaddrinfo(res);
        return ANCO_ERR_REDLINE_PATH;
    }
    (void)inet_ntop(AF_INET, &sin->sin_addr, out_ip, (socklen_t)ip_cap);
    freeaddrinfo(res);
    return ANCO_OK;
}

static void prx_close_slot(int epfd, prx_stream_t *s, uint32_t *active_cnt,
                           w46_http_proxy_stats_t *stats) {
    if (!s->active) return;
    if (s->cfd >= 0) {
        (void)epoll_ctl(epfd, EPOLL_CTL_DEL, s->cfd, NULL);
        close(s->cfd);
        s->cfd = -1;
    }
    if (s->ufd >= 0) {
        (void)epoll_ctl(epfd, EPOLL_CTL_DEL, s->ufd, NULL);
        close(s->ufd);
        s->ufd = -1;
    }
    s->active = false;
    s->state = PRX_IDLE;
    s->gen++;
    if (active_cnt && *active_cnt > 0) (*active_cnt)--;
    if (stats) {
        atomic_fetch_add_explicit(&stats->sessions_completed, 1ull, memory_order_relaxed);
    }
}

static void prx_sync_events(int epfd, prx_stream_t *s, uint16_t idx) {
    if (!s->active) return;
    uint32_t want_c = EPOLLRDHUP;
    uint32_t want_u = EPOLLRDHUP;

    switch (s->state) {
        case PRX_READ_HDR:
            want_c |= EPOLLIN;
            break;
        case PRX_CONNECTING_DIRECT:
        case PRX_CONNECTING_CHAIN:
            want_u |= EPOLLOUT;
            break;
        case PRX_SEND_CHAIN_REQ:
            want_u |= EPOLLOUT;
            break;
        case PRX_READ_CHAIN_RESP:
            want_u |= EPOLLIN;
            break;
        case PRX_SEND_CLIENT_REPLY:
            want_c |= EPOLLOUT;
            break;
        case PRX_TUNNELING:
            if (!s->c_eof && s->c2u_len == 0) want_c |= EPOLLIN;
            if (s->u2c_off < s->u2c_len) want_c |= EPOLLOUT;
            if (!s->u_eof && s->u2c_len == 0) want_u |= EPOLLIN;
            if (s->c2u_off < s->c2u_len) want_u |= EPOLLOUT;
            break;
        default:
            break;
    }

    if (s->cfd >= 0 && want_c != s->c_ev) {
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = want_c;
        ev.data.u64 = pack_ep_tag(PRX_ROLE_CLIENT, s->gen, idx);
        if (epoll_ctl(epfd, EPOLL_CTL_MOD, s->cfd, &ev) == 0) s->c_ev = want_c;
    }
    if (s->ufd >= 0 && want_u != s->u_ev) {
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = want_u;
        ev.data.u64 = pack_ep_tag(PRX_ROLE_UPSTRM, s->gen, idx);
        if (epoll_ctl(epfd, EPOLL_CTL_MOD, s->ufd, &ev) == 0) s->u_ev = want_u;
    }
}

static void prx_queue_client_reply(prx_stream_t *s, const char *http_line, bool close_after) {
    w45_str_copy(s->ctrl_buf, sizeof(s->ctrl_buf), http_line);
    s->ctrl_len = strlen(s->ctrl_buf);
    s->ctrl_off = 0;
    s->close_after_reply = close_after;
    s->state = PRX_SEND_CLIENT_REPLY;
}

static void prx_trigger_mtalk_thaw(const w46_http_proxy_cfg_t *cfg, w46_http_proxy_stats_t *stats) {
    if (!cfg || !cfg->freezer_sysroot[0]) return;
    bool was_frozen = false;
    uint64_t hold_ms = cfg->mtalk_thaw_hold_ms ? cfg->mtalk_thaw_hold_ms : W46_MTALK_THAW_HOLD_MS;
    if (w46_freezer_mtalk_push_thaw(cfg->freezer_sysroot, hold_ms, &was_frozen) == ANCO_OK) {
        if (was_frozen && stats) {
            atomic_fetch_add_explicit(&stats->mtalk_5228_wakeups, 1ull, memory_order_relaxed);
        }
    }
}

static void prx_drive_slot(int epfd, prx_stream_t *s, uint16_t idx,
                           const w46_http_proxy_cfg_t *cfg,
                           const char *chain_ip, uint16_t chain_port,
                           w46_http_proxy_stats_t *stats, uint32_t *active_cnt) {
    if (!s->active) return;
    uint64_t now_ms = w45_mono_ms();

    for (int step = 0; step < 6 && s->active; ++step) {
        if (s->state == PRX_READ_HDR) {
            ssize_t r = recv(s->cfd, s->hdr_buf + s->hdr_len,
                             sizeof(s->hdr_buf) - 1u - s->hdr_len, 0);
            if (r > 0) {
                s->hdr_len += (size_t)r;
                s->hdr_buf[s->hdr_len] = '\0';
                s->last_ms = now_ms;
                char *hdr_end = strstr(s->hdr_buf, "\r\n\r\n");
                if (!hdr_end) {
                    if (s->hdr_len + 1u >= sizeof(s->hdr_buf)) {
                        prx_queue_client_reply(s, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n", true);
                        continue;
                    }
                    break;
                }
                size_t req_hdr_bytes = (size_t)(hdr_end - s->hdr_buf) + 4u;
                if (s->hdr_len > req_hdr_bytes) {
                    size_t extra = s->hdr_len - req_hdr_bytes;
                    if (extra <= sizeof(s->c2u)) {
                        memcpy(s->c2u, s->hdr_buf + req_hdr_bytes, extra);
                        s->c2u_len = extra;
                        s->c2u_off = 0;
                    }
                }
                if (!parse_connect_authority(s->hdr_buf, req_hdr_bytes,
                                             s->target_host, sizeof(s->target_host),
                                             &s->target_port)) {
                    prx_queue_client_reply(s, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n", true);
                    continue;
                }
                s->is_mtalk_5228 = (s->target_port == W46_MTALK_FCM_PORT ||
                                    strstr(s->target_host, "mtalk") != NULL);
                if (s->is_mtalk_5228) {
                    prx_trigger_mtalk_thaw(cfg, stats);
                }

                bool conn_now = false;
                int ufd = -1;
                bool use_chain = false;
                if (cfg->fixed_override_ip[0] && cfg->fixed_override_port > 0) {
                    ufd = start_nonblock_tcp_connect(cfg->fixed_override_ip,
                                                     cfg->fixed_override_port, &conn_now);
                } else if (chain_ip && chain_ip[0] && chain_port > 0) {
                    use_chain = true;
                    ufd = start_nonblock_tcp_connect(chain_ip, chain_port, &conn_now);
                } else {
                    char wan_ip[64] = {0};
                    int rrc = resolve_wan_ipv4(s->target_host, wan_ip, sizeof(wan_ip));
                    if (rrc == ANCO_ERR_REDLINE_PATH) {
                        prx_queue_client_reply(s, "HTTP/1.1 403 Forbidden\r\nConnection: close\r\n\r\n", true);
                        continue;
                    }
                    if (rrc != ANCO_OK) {
                        prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                        continue;
                    }
                    ufd = start_nonblock_tcp_connect(wan_ip, s->target_port, &conn_now);
                }

                if (ufd < 0) {
                    prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                    continue;
                }
                s->ufd = ufd;
                struct epoll_event uev;
                memset(&uev, 0, sizeof(uev));
                uev.events = EPOLLOUT | EPOLLRDHUP;
                uev.data.u64 = pack_ep_tag(PRX_ROLE_UPSTRM, s->gen, idx);
                s->u_ev = uev.events;
                if (epoll_ctl(epfd, EPOLL_CTL_ADD, ufd, &uev) != 0) {
                    close(ufd);
                    s->ufd = -1;
                    prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                    continue;
                }

                if (use_chain) {
                    int cn = snprintf(s->ctrl_buf, sizeof(s->ctrl_buf),
                                      "CONNECT %s:%u HTTP/1.1\r\nHost: %s:%u\r\nProxy-Connection: keep-alive\r\n\r\n",
                                      s->target_host, (unsigned)s->target_port,
                                      s->target_host, (unsigned)s->target_port);
                    s->ctrl_len = (cn > 0) ? (size_t)cn : 0;
                    s->ctrl_off = 0;
                    s->state = conn_now ? PRX_SEND_CHAIN_REQ : PRX_CONNECTING_CHAIN;
                } else {
                    if (conn_now) {
                        prx_queue_client_reply(s, "HTTP/1.1 200 Connection Established\r\n\r\n", false);
                    } else {
                        s->state = PRX_CONNECTING_DIRECT;
                        break;
                    }
                }
            } else if (r == 0) {
                prx_close_slot(epfd, s, active_cnt, stats);
                return;
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                prx_close_slot(epfd, s, active_cnt, stats);
                return;
            } else {
                break;
            }
        } else if (s->state == PRX_CONNECTING_DIRECT || s->state == PRX_CONNECTING_CHAIN) {
            int so_err = 0;
            socklen_t sl = sizeof(so_err);
            if (getsockopt(s->ufd, SOL_SOCKET, SO_ERROR, &so_err, &sl) != 0 || so_err != 0) {
                (void)epoll_ctl(epfd, EPOLL_CTL_DEL, s->ufd, NULL);
                close(s->ufd);
                s->ufd = -1;
                prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                continue;
            }
            s->last_ms = now_ms;
            if (s->state == PRX_CONNECTING_CHAIN) {
                s->state = PRX_SEND_CHAIN_REQ;
            } else {
                prx_queue_client_reply(s, "HTTP/1.1 200 Connection Established\r\n\r\n", false);
            }
        } else if (s->state == PRX_SEND_CHAIN_REQ) {
            if (s->ctrl_off < s->ctrl_len) {
                ssize_t w = send(s->ufd, s->ctrl_buf + s->ctrl_off,
                                 s->ctrl_len - s->ctrl_off, MSG_NOSIGNAL);
                if (w > 0) {
                    s->ctrl_off += (size_t)w;
                    s->last_ms = now_ms;
                } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                    continue;
                } else {
                    break;
                }
            }
            if (s->ctrl_off >= s->ctrl_len) {
                s->hdr_len = 0;
                s->hdr_buf[0] = '\0';
                s->state = PRX_READ_CHAIN_RESP;
            }
        } else if (s->state == PRX_READ_CHAIN_RESP) {
            ssize_t r = recv(s->ufd, s->hdr_buf + s->hdr_len,
                             sizeof(s->hdr_buf) - 1u - s->hdr_len, 0);
            if (r > 0) {
                s->hdr_len += (size_t)r;
                s->hdr_buf[s->hdr_len] = '\0';
                s->last_ms = now_ms;
                char *endp = strstr(s->hdr_buf, "\r\n\r\n");
                if (!endp) {
                    if (s->hdr_len + 1u >= sizeof(s->hdr_buf)) {
                        prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                        continue;
                    }
                    break;
                }
                size_t resp_bytes = (size_t)(endp - s->hdr_buf) + 4u;
                bool chain_200 = (strncmp(s->hdr_buf, "HTTP/1.", 7) == 0 &&
                                  strstr(s->hdr_buf, " 200") != NULL &&
                                  (size_t)(strstr(s->hdr_buf, " 200") - s->hdr_buf) < 16u);
                if (!chain_200) {
                    prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                    continue;
                }
                if (stats) {
                    atomic_fetch_add_explicit(&stats->upstream_proxy_chained, 1ull, memory_order_relaxed);
                }
                if (s->hdr_len > resp_bytes) {
                    size_t extra = s->hdr_len - resp_bytes;
                    if (extra <= sizeof(s->u2c)) {
                        memcpy(s->u2c, s->hdr_buf + resp_bytes, extra);
                        s->u2c_len = extra;
                        s->u2c_off = 0;
                    }
                }
                prx_queue_client_reply(s, "HTTP/1.1 200 Connection Established\r\n\r\n", false);
            } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                prx_queue_client_reply(s, "HTTP/1.1 502 Bad Gateway\r\nConnection: close\r\n\r\n", true);
                continue;
            } else {
                break;
            }
        } else if (s->state == PRX_SEND_CLIENT_REPLY) {
            if (s->ctrl_off < s->ctrl_len) {
                ssize_t w = send(s->cfd, s->ctrl_buf + s->ctrl_off,
                                 s->ctrl_len - s->ctrl_off, MSG_NOSIGNAL);
                if (w > 0) {
                    s->ctrl_off += (size_t)w;
                    s->last_ms = now_ms;
                } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    prx_close_slot(epfd, s, active_cnt, stats);
                    return;
                } else {
                    break;
                }
            }
            if (s->ctrl_off >= s->ctrl_len) {
                if (s->close_after_reply) {
                    prx_close_slot(epfd, s, active_cnt, stats);
                    return;
                }
                s->state = PRX_TUNNELING;
            }
        } else if (s->state == PRX_TUNNELING) {
            bool progress = false;
            if (!s->c_eof && s->c2u_len == 0 && s->cfd >= 0) {
                ssize_t r = recv(s->cfd, s->c2u, sizeof(s->c2u), 0);
                if (r > 0) {
                    s->c2u_len = (size_t)r;
                    s->c2u_off = 0;
                    s->last_ms = now_ms;
                    progress = true;
                } else if (r == 0) {
                    s->c_eof = true;
                    if (s->c2u_len == 0 && s->ufd >= 0) (void)shutdown(s->ufd, SHUT_WR);
                } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    prx_close_slot(epfd, s, active_cnt, stats);
                    return;
                }
            }
            if (s->c2u_off < s->c2u_len && s->ufd >= 0) {
                ssize_t w = send(s->ufd, s->c2u + s->c2u_off, s->c2u_len - s->c2u_off, MSG_NOSIGNAL);
                if (w > 0) {
                    s->c2u_off += (size_t)w;
                    s->last_ms = now_ms;
                    progress = true;
                    if (stats) {
                        atomic_fetch_add_explicit(&stats->bytes_tunneled, (uint64_t)w, memory_order_relaxed);
                    }
                    if (s->c2u_off == s->c2u_len) {
                        s->c2u_off = 0;
                        s->c2u_len = 0;
                        if (s->c_eof) (void)shutdown(s->ufd, SHUT_WR);
                    }
                } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    prx_close_slot(epfd, s, active_cnt, stats);
                    return;
                }
            }
            if (!s->u_eof && s->u2c_len == 0 && s->ufd >= 0) {
                ssize_t r = recv(s->ufd, s->u2c, sizeof(s->u2c), 0);
                if (r > 0) {
                    s->u2c_len = (size_t)r;
                    s->u2c_off = 0;
                    s->last_ms = now_ms;
                    progress = true;
                    if (s->is_mtalk_5228) {
                        prx_trigger_mtalk_thaw(cfg, stats);
                    }
                } else if (r == 0) {
                    s->u_eof = true;
                    if (s->u2c_len == 0 && s->cfd >= 0) (void)shutdown(s->cfd, SHUT_WR);
                } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    prx_close_slot(epfd, s, active_cnt, stats);
                    return;
                }
            }
            if (s->u2c_off < s->u2c_len && s->cfd >= 0) {
                ssize_t w = send(s->cfd, s->u2c + s->u2c_off, s->u2c_len - s->u2c_off, MSG_NOSIGNAL);
                if (w > 0) {
                    s->u2c_off += (size_t)w;
                    s->last_ms = now_ms;
                    progress = true;
                    if (stats) {
                        atomic_fetch_add_explicit(&stats->bytes_tunneled, (uint64_t)w, memory_order_relaxed);
                    }
                    if (s->u2c_off == s->u2c_len) {
                        s->u2c_off = 0;
                        s->u2c_len = 0;
                        if (s->u_eof) (void)shutdown(s->cfd, SHUT_WR);
                    }
                } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    prx_close_slot(epfd, s, active_cnt, stats);
                    return;
                }
            }
            if (s->c_eof && s->u_eof && s->c2u_len == 0 && s->u2c_len == 0) {
                prx_close_slot(epfd, s, active_cnt, stats);
                return;
            }
            if (!progress) break;
        }
    }

    prx_sync_events(epfd, s, idx);
}

int w46_http_connect_epoll_run(const w46_http_proxy_cfg_t *cfg, volatile int *stop_flag,
                               uint16_t *out_bound_port, w46_http_proxy_stats_t *stats) {
    if (!cfg) return ANCO_ERR_ARG;
    if (stats) {
        atomic_init(&stats->sessions_accepted, 0ull);
        atomic_init(&stats->sessions_completed, 0ull);
        atomic_init(&stats->peak_concurrent_streams, 0u);
        atomic_init(&stats->bytes_tunneled, 0ull);
        atomic_init(&stats->mtalk_5228_wakeups, 0ull);
        atomic_init(&stats->upstream_proxy_chained, 0ull);
    }

    char chain_ip[64] = {0};
    uint16_t chain_port = 0;
    if (cfg->upstream_proxy_ip[0] && cfg->upstream_proxy_port > 0) {
        w45_str_copy(chain_ip, sizeof(chain_ip), cfg->upstream_proxy_ip);
        chain_port = cfg->upstream_proxy_port;
    } else if (!cfg->fixed_override_ip[0]) {
        const char *env_prx = getenv("ANCO_UPSTREAM_HTTP_PROXY");
        if (env_prx && env_prx[0]) {
            (void)parse_host_port_pair(env_prx, chain_ip, sizeof(chain_ip), &chain_port);
        }
    }

    const char *lip = cfg->listen_ip[0] ? cfg->listen_ip : W45_VETH_HOST_IP;
    int lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (lfd < 0) return -errno;
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef IP_FREEBIND
    (void)setsockopt(lfd, IPPROTO_IP, IP_FREEBIND, &one, sizeof(one));
#endif

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(cfg->listen_port);
    if (inet_pton(AF_INET, lip, &sin.sin_addr) != 1) {
        close(lfd);
        return ANCO_ERR_ARG;
    }
    if (bind(lfd, (const struct sockaddr *)&sin, sizeof(sin)) != 0 ||
        listen(lfd, (int)W46_PROXY_MAX_STREAMS) != 0) {
        int e = -errno;
        close(lfd);
        return e;
    }
    if (out_bound_port) {
        struct sockaddr_in q;
        socklen_t ql = sizeof(q);
        uint16_t bp = cfg->listen_port;
        if (getsockname(lfd, (struct sockaddr *)&q, &ql) == 0) bp = ntohs(q.sin_port);
        __atomic_store_n(out_bound_port, bp, __ATOMIC_RELEASE);
    }

    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) {
        int e = -errno;
        close(lfd);
        return e;
    }

    prx_stream_t *slots = (prx_stream_t *)calloc(W46_PROXY_MAX_STREAMS, sizeof(*slots));
    if (!slots) {
        close(epfd);
        close(lfd);
        return ANCO_ERR_NOMEM;
    }
    for (size_t i = 0; i < W46_PROXY_MAX_STREAMS; ++i) {
        slots[i].cfd = -1;
        slots[i].ufd = -1;
        slots[i].gen = 1u;
    }

    struct epoll_event lev;
    memset(&lev, 0, sizeof(lev));
    lev.events = EPOLLIN;
    lev.data.u64 = pack_ep_tag(PRX_ROLE_LISTEN, 0u, 0u);
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &lev) != 0) {
        int e = -errno;
        free(slots);
        close(epfd);
        close(lfd);
        return e;
    }

    uint64_t idle_ms = (cfg->idle_timeout_ms > 0) ? (uint64_t)cfg->idle_timeout_ms : 15000ull;
    uint32_t accepted = 0;
    uint32_t active_cnt = 0;
    uint32_t peak_cnt = 0;
    struct epoll_event evs[128];

    while (!stop_flag || !__atomic_load_n(stop_flag, __ATOMIC_ACQUIRE)) {
        if (cfg->max_sessions > 0 && accepted >= cfg->max_sessions) {
            if (lfd >= 0) {
                (void)epoll_ctl(epfd, EPOLL_CTL_DEL, lfd, NULL);
                close(lfd);
                lfd = -1;
            }
            if (active_cnt == 0) break;
        }

        int n = epoll_wait(epfd, evs, 128, 50);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        uint64_t now_ms = w45_mono_ms();

        for (int i = 0; i < n; ++i) {
            uint32_t role = 0;
            uint16_t gen = 0, idx = 0;
            unpack_ep_tag(evs[i].data.u64, &role, &gen, &idx);

            if (role == PRX_ROLE_LISTEN && lfd >= 0) {
                while (cfg->max_sessions == 0 || accepted < cfg->max_sessions) {
                    int free_idx = -1;
                    for (uint16_t k = 0; k < W46_PROXY_MAX_STREAMS; ++k) {
                        if (!slots[k].active) { free_idx = (int)k; break; }
                    }
                    if (free_idx < 0) break;

                    int cfd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (cfd < 0) break;
                    (void)set_nonblock_nodelay(cfd, true);

                    prx_stream_t *s = &slots[free_idx];
                    uint16_t keep_gen = s->gen;
                    memset(s, 0, sizeof(*s));
                    s->gen = keep_gen;
                    s->active = true;
                    s->state = PRX_READ_HDR;
                    s->cfd = cfd;
                    s->ufd = -1;
                    s->last_ms = now_ms;

                    struct epoll_event cev;
                    memset(&cev, 0, sizeof(cev));
                    cev.events = EPOLLIN | EPOLLRDHUP;
                    cev.data.u64 = pack_ep_tag(PRX_ROLE_CLIENT, s->gen, (uint16_t)free_idx);
                    s->c_ev = cev.events;
                    if (epoll_ctl(epfd, EPOLL_CTL_ADD, cfd, &cev) != 0) {
                        close(cfd);
                        s->cfd = -1;
                        s->active = false;
                        continue;
                    }

                    accepted++;
                    active_cnt++;
                    if (active_cnt > peak_cnt) {
                        peak_cnt = active_cnt;
                        if (stats) {
                            atomic_store_explicit(&stats->peak_concurrent_streams, peak_cnt, memory_order_relaxed);
                        }
                    }
                    if (stats) {
                        atomic_fetch_add_explicit(&stats->sessions_accepted, 1ull, memory_order_relaxed);
                    }
                    prx_drive_slot(epfd, s, (uint16_t)free_idx, cfg,
                                   chain_ip, chain_port, stats, &active_cnt);
                }
            } else if ((role == PRX_ROLE_CLIENT || role == PRX_ROLE_UPSTRM) &&
                       idx < W46_PROXY_MAX_STREAMS) {
                prx_stream_t *s = &slots[idx];
                if (!s->active || s->gen != gen) continue;
                prx_drive_slot(epfd, s, idx, cfg, chain_ip, chain_port, stats, &active_cnt);
            }
        }

        for (uint16_t k = 0; k < W46_PROXY_MAX_STREAMS; ++k) {
            if (slots[k].active && now_ms > slots[k].last_ms &&
                (now_ms - slots[k].last_ms) > idle_ms) {
                prx_close_slot(epfd, &slots[k], &active_cnt, stats);
            }
        }
    }

    for (uint16_t k = 0; k < W46_PROXY_MAX_STREAMS; ++k) {
        prx_close_slot(epfd, &slots[k], &active_cnt, stats);
    }
    free(slots);
    if (lfd >= 0) close(lfd);
    close(epfd);
    return ANCO_OK;
}

int w45_http_connect_proxy_run(const char *listen_ip, uint16_t listen_port,
                               const char *fixed_override_ip, uint16_t fixed_override_port,
                               uint32_t max_sessions, int timeout_ms, volatile int *stop_flag,
                               uint16_t *out_bound_port, _Atomic uint64_t *out_tunneled_bytes) {
    w46_http_proxy_cfg_t pcfg;
    memset(&pcfg, 0, sizeof(pcfg));
    w45_str_copy(pcfg.listen_ip, sizeof(pcfg.listen_ip),
                 (listen_ip && listen_ip[0]) ? listen_ip : W45_VETH_HOST_IP);
    pcfg.listen_port = listen_port;
    if (fixed_override_ip && fixed_override_ip[0]) {
        w45_str_copy(pcfg.fixed_override_ip, sizeof(pcfg.fixed_override_ip), fixed_override_ip);
        pcfg.fixed_override_port = fixed_override_port;
    }
    pcfg.max_sessions = max_sessions;
    pcfg.idle_timeout_ms = (timeout_ms > 0) ? timeout_ms : 5000;

    w46_http_proxy_stats_t pstats;
    memset(&pstats, 0, sizeof(pstats));
    int rc = w46_http_connect_epoll_run(&pcfg, stop_flag, out_bound_port, &pstats);
    if (out_tunneled_bytes) {
        atomic_store(out_tunneled_bytes, atomic_load(&pstats.bytes_tunneled));
    }
    return rc;
}
