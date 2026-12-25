#define _GNU_SOURCE
#include "zvp_hal.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define ZVP_LOG_PATH         "/log/zve10plugin.log"
#define ZVP_LOG_MAX_BYTES    (2048u * 1024u)
#define ZVP_W0_LOG_PATH      "/log/zvp_w0.log"
#define ZVP_W0_LOG_MAX_BYTES (128u * 1024u)

static uint64_t s_last_mono_ms = 0;
static pthread_mutex_t s_mono_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_log_lock  = PTHREAD_MUTEX_INITIALIZER;

static void append_and_fsync_log(const char *path, uint32_t max_bytes,
                                 const char *buf, size_t total, int do_fsync)
{
    int flags = O_WRONLY | O_CREAT | O_APPEND;
    int probe_fd = open(path, O_RDONLY);
    if (probe_fd >= 0) {
        off_t sz = lseek(probe_fd, 0, SEEK_END);
        close(probe_fd);
        if (sz >= (off_t)max_bytes) {
            flags = O_WRONLY | O_CREAT | O_TRUNC;
        }
    }

    int fd = open(path, flags, 0644);
    if (fd < 0) {
        return;
    }
    ssize_t wr = write(fd, buf, total);
    (void)wr;
    if (do_fsync) {
        (void)fsync(fd);
    }
    close(fd);
}

uint64_t zvp_monotonic_ms(void)
{
    uint64_t now = 0;
#if defined(__arm__) && defined(SYS_clock_gettime)
    int32_t ts[2] = { 0, 0 }; /* 32-bit ARM EABI struct timespec */
    if (syscall(SYS_clock_gettime, 1 /* CLOCK_MONOTONIC */, ts) == 0) {
        now = (uint64_t)(uint32_t)ts[0] * 1000ull + (uint64_t)(uint32_t)ts[1] / 1000000ull;
    } else
#endif
    {
        int32_t tv[2] = { 0, 0 };
        if (syscall(SYS_gettimeofday, tv, NULL) == 0) {
            now = (uint64_t)(uint32_t)tv[0] * 1000ull + (uint64_t)(uint32_t)tv[1] / 1000ull;
        }
    }
    pthread_mutex_lock(&s_mono_lock);
    if (now < s_last_mono_ms) {
        now = s_last_mono_ms;
    } else {
        s_last_mono_ms = now;
    }
    pthread_mutex_unlock(&s_mono_lock);
    return now;
}

void zvp_logf(const char *fmt, ...)
{
    /* 关机瞬态及退出析构阶段立即暂停 /log/ 与 fsync 落盘，防止快关快开时与系统抢占闪存 */
    if (zvp_runtime_is_power_quiescing()) {
        return;
    }
    char buf[384];
    int prefix_len = snprintf(buf, sizeof(buf), "[zvp %llu] ",
                              (unsigned long long)zvp_monotonic_ms());
    if (prefix_len < 0) {
        prefix_len = 0;
    } else if ((size_t)prefix_len >= sizeof(buf)) {
        prefix_len = (int)sizeof(buf) - 1;
    }

    va_list ap;
    va_start(ap, fmt);
    int body_len = vsnprintf(buf + prefix_len,
                             sizeof(buf) - (size_t)prefix_len,
                             fmt, ap);
    va_end(ap);

    size_t total = (size_t)prefix_len + ((body_len > 0) ? (size_t)body_len : 0u);
    if (total >= sizeof(buf)) {
        total = sizeof(buf) - 1u;
    }
    if (total == 0u || buf[total - 1u] != '\n') {
        if (total + 1u < sizeof(buf)) {
            buf[total++] = '\n';
        } else {
            buf[sizeof(buf) - 2u] = '\n';
            total = sizeof(buf) - 1u;
        }
    }
    buf[total] = '\0';

    int is_crit = (strstr(buf, "[craw") != NULL || strstr(buf, "[usb_rec") != NULL ||
                   strstr(buf, "[wifi_shell]") != NULL || strstr(buf, "ui craw") != NULL ||
                   strstr(buf, "[w0_") != NULL || strstr(buf, "[fb]") != NULL ||
                   strstr(buf, "[wake]") != NULL ||
                   strstr(buf, "看门狗") != NULL || strstr(buf, "zve10plugin") != NULL);
    pthread_mutex_lock(&s_log_lock);
    append_and_fsync_log(ZVP_LOG_PATH, ZVP_LOG_MAX_BYTES, buf, total, is_crit);
    if (is_crit) {
        append_and_fsync_log(ZVP_W0_LOG_PATH, ZVP_W0_LOG_MAX_BYTES, buf, total, 1);
    }
    pthread_mutex_unlock(&s_log_lock);
}

void zvp_hal_log_msg(const char *msg)
{
    if (msg) {
        zvp_logf("%s", msg);
    }
}
