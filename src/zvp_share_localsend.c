#define _GNU_SOURCE
#include "zvp_runtime.h"
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

__asm__(".symver dlsym, dlsym@GLIBC_2.4");

#define ZVP_LS_STACK_SZ (128u * 1024u)
#define ZVP_LS_RX_BUF   1024u

typedef int (*fn_pt_create_t)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
typedef int (*fn_pt_join_t)(pthread_t, void **);
typedef int (*fn_pt_attr_init_t)(pthread_attr_t *);
typedef int (*fn_pt_attr_setstack_t)(pthread_attr_t *, size_t);
typedef int (*fn_pt_attr_destroy_t)(pthread_attr_t *);
typedef int (*fn_setsockopt_t)(int, int, int, const void *, socklen_t);
typedef int (*fn_fcntl_t)(int, int, ...);

static pthread_mutex_t s_ls_ctl_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_ls_peer_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_ls_fd = -1;
static volatile bool s_ls_stop = false;
static bool s_ls_running = false;
static pthread_t s_ls_tid;
static zvp_share_ctx_t *s_ls_ctx = NULL;
static struct ip_mreq s_ls_mreq;
static bool s_ls_mcast_joined = false;

static void ls_send_udp(int fd, const struct sockaddr_in *dst, const char *payload, size_t len)
{
    if (fd < 0 || !dst || !payload || len == 0u) return;
    (void)sendto(fd, payload, len, MSG_NOSIGNAL, (const struct sockaddr *)dst, (socklen_t)sizeof(*dst));
}

static void ls_broadcast_announce(int fd, zvp_share_ctx_t *ctx)
{
    char msg[512];
    size_t len = zvp_share_build_localsend_announce_json(ctx, true, msg, sizeof(msg));
    if (len == 0u) return;
    struct sockaddr_in mcast;
    memset(&mcast, 0, sizeof(mcast));
    mcast.sin_family = AF_INET;
    mcast.sin_port = htons(ZVP_SHARE_LS_PORT);
    mcast.sin_addr.s_addr = inet_addr(ZVP_SHARE_LS_MCAST_ADDR);
    ls_send_udp(fd, &mcast, msg, len);
    __atomic_add_fetch(&ctx->ls_tx_count, 1u, __ATOMIC_RELAXED);
}

static void *ls_worker_loop(void *arg)
{
    zvp_share_ctx_t *ctx = (zvp_share_ctx_t *)arg;
    char rx_buf[ZVP_LS_RX_BUF];
    char own_fp[64];
    zvp_share_localsend_fingerprint(ctx, own_fp, sizeof(own_fp));

    /* 开机快速通告 3 次 (0.5s / 2s / 5s)，随后每 15s 维持在线发现 */
    static const uint32_t k_boot_gaps[3] = { 500u, 1500u, 3000u };
    uint32_t boot_idx = 0u;
    uint64_t next_ann_ms = zvp_monotonic_ms() + k_boot_gaps[0];

    zvp_logf("[share] localsend UDP %s:%u discovery ready (fp=%s)",
             ZVP_SHARE_LS_MCAST_ADDR, (unsigned)ZVP_SHARE_LS_PORT, own_fp);

    while (!s_ls_stop) {
        int fd = __atomic_load_n(&s_ls_fd, __ATOMIC_ACQUIRE);
        if (fd < 0) break;

        uint64_t now = zvp_monotonic_ms();
        if (now >= next_ann_ms) {
            ls_broadcast_announce(fd, ctx);
            if (boot_idx + 1u < 3u) {
                boot_idx++;
                next_ann_ms = now + k_boot_gaps[boot_idx];
            } else {
                next_ann_ms = now + 15000u;
            }
        }

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1u, 200);
        if (pr <= 0 || s_ls_stop) continue;

        struct sockaddr_in src;
        socklen_t slen = (socklen_t)sizeof(src);
        memset(&src, 0, sizeof(src));
        ssize_t n = recvfrom(fd, rx_buf, sizeof(rx_buf) - 1u, 0,
                             (struct sockaddr *)&src, &slen);
        if (n <= 0) continue;
        rx_buf[n] = '\0';

        char src_ip[32] = { 0 };
        uint32_t a = ntohl(src.sin_addr.s_addr);
        snprintf(src_ip, sizeof(src_ip), "%u.%u.%u.%u",
                 (unsigned)((a >> 24) & 0xFFu), (unsigned)((a >> 16) & 0xFFu),
                 (unsigned)((a >> 8) & 0xFFu), (unsigned)(a & 0xFFu));

        zvp_share_ls_peer_t peer;
        bool is_ann = false;
        if (!zvp_share_parse_localsend_peer(rx_buf, (size_t)n, src_ip, zvp_monotonic_ms(), &peer, &is_ann)) {
            continue;
        }
        /* 过滤本机回环报文 */
        zvp_share_localsend_fingerprint(ctx, own_fp, sizeof(own_fp));
        if (strcmp(peer.fingerprint, own_fp) == 0) {
            continue;
        }

        __atomic_add_fetch(&ctx->ls_rx_count, 1u, __ATOMIC_RELAXED);
        pthread_mutex_lock(&s_ls_peer_lock);
        uint32_t prev_cnt = ctx->ls_peer_count;
        zvp_share_upsert_localsend_peer(ctx, &peer);
        uint32_t new_cnt = ctx->ls_peer_count;
        pthread_mutex_unlock(&s_ls_peer_lock);
        if (new_cnt != prev_cnt) {
            zvp_logf("[share] localsend peer discovered: %s (%s:%u)",
                     peer.alias, peer.ip, (unsigned)peer.port);
        }

        /* 收到对端广播 announce:true 时单播回复 announce:false */
        if (is_ann) {
            char reply[512];
            size_t rlen = zvp_share_build_localsend_announce_json(ctx, false, reply, sizeof(reply));
            if (rlen > 0u) {
                src.sin_port = htons(ZVP_SHARE_LS_PORT);
                ls_send_udp(fd, &src, reply, rlen);
                __atomic_add_fetch(&ctx->ls_tx_count, 1u, __ATOMIC_RELAXED);
            }
        }
    }

    zvp_logf("[share] localsend discovery stopped");
    return NULL;
}

int zvp_share_localsend_start(zvp_share_ctx_t *ctx)
{
    if (!ctx) return -EINVAL;
    zvp_share_localsend_stop();

    pthread_mutex_lock(&s_ls_ctl_lock);
    fn_setsockopt_t fn_sso = (fn_setsockopt_t)dlsym(RTLD_DEFAULT, "setsockopt");
    fn_fcntl_t fn_fc = (fn_fcntl_t)dlsym(RTLD_DEFAULT, "fcntl");
    fn_pt_create_t fn_cr = (fn_pt_create_t)dlsym(RTLD_DEFAULT, "pthread_create");
    if (!fn_cr) {
        pthread_mutex_unlock(&s_ls_ctl_lock);
        return -ENOSYS;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        int e = -errno;
        pthread_mutex_unlock(&s_ls_ctl_lock);
        return e;
    }
    if (fn_sso) {
        int yes = 1;
        unsigned char loop = 0u;
        unsigned char ttl = 4u;
        (void)fn_sso(fd, SOL_SOCKET, SO_REUSEADDR, &yes, (socklen_t)sizeof(yes));
        (void)fn_sso(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, (socklen_t)sizeof(loop));
        (void)fn_sso(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, (socklen_t)sizeof(ttl));
    }
    if (fn_fc) {
        int fl = fn_fc(fd, F_GETFL, 0);
        if (fl >= 0) (void)fn_fc(fd, F_SETFL, fl | O_NONBLOCK);
    }

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(ZVP_SHARE_LS_PORT);
    if (bind(fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        int e = -errno;
        close(fd);
        zvp_logf("[share] localsend bind(%u) failed rc=%d", (unsigned)ZVP_SHARE_LS_PORT, e);
        pthread_mutex_unlock(&s_ls_ctl_lock);
        return e;
    }

    /* 加入 LocalSend v2 组播组 224.0.0.167 */
    s_ls_mcast_joined = false;
    if (fn_sso) {
        memset(&s_ls_mreq, 0, sizeof(s_ls_mreq));
        s_ls_mreq.imr_multiaddr.s_addr = inet_addr(ZVP_SHARE_LS_MCAST_ADDR);
        s_ls_mreq.imr_interface.s_addr = ctx->active_ip[0]
            ? inet_addr(ctx->active_ip) : htonl(INADDR_ANY);
        if (fn_sso(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &s_ls_mreq, (socklen_t)sizeof(s_ls_mreq)) == 0) {
            s_ls_mcast_joined = true;
        } else {
            /* 若绑定特定 IP 失败则回退 INADDR_ANY 再试一次 */
            s_ls_mreq.imr_interface.s_addr = htonl(INADDR_ANY);
            if (fn_sso(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &s_ls_mreq, (socklen_t)sizeof(s_ls_mreq)) == 0) {
                s_ls_mcast_joined = true;
            }
        }
    }

    s_ls_ctx = ctx;
    s_ls_stop = false;
    __atomic_store_n(&s_ls_fd, fd, __ATOMIC_RELEASE);

    fn_pt_attr_init_t fn_ai = (fn_pt_attr_init_t)dlsym(RTLD_DEFAULT, "pthread_attr_init");
    fn_pt_attr_setstack_t fn_as = (fn_pt_attr_setstack_t)dlsym(RTLD_DEFAULT, "pthread_attr_setstacksize");
    fn_pt_attr_destroy_t fn_ad = (fn_pt_attr_destroy_t)dlsym(RTLD_DEFAULT, "pthread_attr_destroy");
    pthread_attr_t attr;
    bool use_attr = (fn_ai && fn_as && fn_ai(&attr) == 0);
    if (use_attr) (void)fn_as(&attr, ZVP_LS_STACK_SZ);
    int crc = fn_cr(&s_ls_tid, use_attr ? &attr : NULL, ls_worker_loop, ctx);
    if (use_attr && fn_ad) (void)fn_ad(&attr);
    if (crc != 0) {
        s_ls_stop = true;
        __atomic_store_n(&s_ls_fd, -1, __ATOMIC_RELEASE);
        if (s_ls_mcast_joined && fn_sso) {
            (void)fn_sso(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &s_ls_mreq, (socklen_t)sizeof(s_ls_mreq));
            s_ls_mcast_joined = false;
        }
        close(fd);
        s_ls_ctx = NULL;
        pthread_mutex_unlock(&s_ls_ctl_lock);
        return -EIO;
    }

    s_ls_running = true;
    pthread_mutex_unlock(&s_ls_ctl_lock);
    return 0;
}

void zvp_share_localsend_stop(void)
{
    pthread_mutex_lock(&s_ls_ctl_lock);
    s_ls_stop = true;
    int fd = __atomic_exchange_n(&s_ls_fd, -1, __ATOMIC_ACQ_REL);
    if (s_ls_running) {
        fn_pt_join_t fn_jn = (fn_pt_join_t)dlsym(RTLD_DEFAULT, "pthread_join");
        if (fn_jn) {
            (void)fn_jn(s_ls_tid, NULL);
        }
        s_ls_running = false;
    }
    if (fd >= 0) {
        if (s_ls_mcast_joined) {
            fn_setsockopt_t fn_sso = (fn_setsockopt_t)dlsym(RTLD_DEFAULT, "setsockopt");
            if (fn_sso) {
                (void)fn_sso(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &s_ls_mreq, (socklen_t)sizeof(s_ls_mreq));
            }
            s_ls_mcast_joined = false;
        }
        close(fd);
    }
    s_ls_ctx = NULL;
    pthread_mutex_unlock(&s_ls_ctl_lock);
}
