#include "zvp_filter_log.h"
#include "zvp_core.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* ============================================================================
 * 1. 配置持久化结构体（独立于 PREFS 二进制版本链）
 * ========================================================================== */

typedef struct zvp_flog_cfg_disk {
    uint32_t magic;
    uint16_t version;
    uint8_t  enabled;
    uint8_t  reserved;
    uint32_t checksum;
} zvp_flog_cfg_disk_t;

static uint32_t cfg_checksum(const zvp_flog_cfg_disk_t *c)
{
    return c->magic ^ ((uint32_t)c->version << 16u) ^ ((uint32_t)c->enabled * 0x9E3779B1u);
}

static void cfg_load(zvp_filter_log_ctx_t *ctx)
{
    ctx->enabled = true; /* 默认开启 */
    if (!ctx->ops.read_file) return;

    zvp_flog_cfg_disk_t disk;
    size_t got = 0u;
    if (ctx->ops.read_file(ZVP_FLOG_CFG_PATH, &disk, sizeof(disk), &got) != 0) {
        return;
    }
    if (got == sizeof(disk) &&
        disk.magic == ZVP_FLOG_CFG_MAGIC &&
        disk.version == ZVP_FLOG_CFG_VERSION &&
        disk.checksum == cfg_checksum(&disk)) {
        ctx->enabled = (disk.enabled != 0u);
    }
}

static void cfg_save(const zvp_filter_log_ctx_t *ctx)
{
    if (!ctx || !ctx->ops.atomic_write_file) return;
    zvp_flog_cfg_disk_t disk;
    memset(&disk, 0, sizeof(disk));
    disk.magic   = ZVP_FLOG_CFG_MAGIC;
    disk.version = ZVP_FLOG_CFG_VERSION;
    disk.enabled = ctx->enabled ? 1u : 0u;
    disk.checksum = cfg_checksum(&disk);
    (void)ctx->ops.atomic_write_file("/setting/zvp", ZVP_FLOG_CFG_PATH, &disk, sizeof(disk));
}

/* ============================================================================
 * 2. 路径判定与零阻塞环形队列（Fsys_Open hook 调用）
 * ========================================================================== */

static struct {
    volatile int lock;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint32_t dropped;
    char     paths[ZVP_FLOG_QUEUE_CAP][ZVP_FLOG_PATH_MAX];
} g_flog_q;

static char ascii_upper(char c)
{
    if (c >= 'a' && c <= 'z') return (char)(c - 'a' + 'A');
    return c;
}

static bool ascii_ieq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0u; i < n; ++i) {
        if (!a[i] || ascii_upper(a[i]) != ascii_upper(b[i])) return false;
    }
    return true;
}

static bool is_sep(char c)
{
    return c == '/' || c == '\\';
}

bool zvp_filter_log_is_photo_path(const char *path)
{
    if (!path || !path[0]) return false;
    size_t n = strlen(path);
    if (n < 10u || n >= ZVP_FLOG_PATH_MAX) return false;

    /* 必须包含 DCIM/ 或 DCIM\ */
    bool has_dcim = false;
    for (size_t i = 0u; i + 5u < n; ++i) {
        if ((i == 0u || is_sep(path[i - 1u])) &&
            ascii_ieq_n(path + i, "DCIM", 4u) &&
            is_sep(path[i + 4u])) {
            has_dcim = true;
            break;
        }
    }
    if (!has_dcim) return false;

    /* 提取文件名 */
    size_t base_idx = n;
    while (base_idx > 0u && !is_sep(path[base_idx - 1u])) {
        --base_idx;
    }
    const char *base = path + base_idx;
    if (!base[0] || base[0] == '.') return false;

    size_t blen = n - base_idx;
    if (blen >= 8u && (ascii_ieq_n(path + n - 4u, ".JPG", 4u) ||
                       ascii_ieq_n(path + n - 4u, ".ARW", 4u) ||
                       ascii_ieq_n(path + n - 4u, ".HIF", 4u))) {
        return true;
    }
    if (blen >= 9u && ascii_ieq_n(path + n - 5u, ".JPEG", 5u)) {
        return true;
    }
    return false;
}

void zvp_filter_log_note_photo_write(const char *path, int mode)
{
    /* Fsys_Open mode: bit1 (0x02) = 写；典型 6 = write|create */
    if (!path || (mode & 2) == 0) return;
    if (!zvp_filter_log_is_photo_path(path)) return;

    while (__sync_lock_test_and_set(&g_flog_q.lock, 1)) {
        /* 仅拷贝 <256B，极短临界区 */
    }
    if (g_flog_q.count >= ZVP_FLOG_QUEUE_CAP) {
        g_flog_q.head = (g_flog_q.head + 1u) % ZVP_FLOG_QUEUE_CAP;
        g_flog_q.count--;
        g_flog_q.dropped++;
    }
    uint32_t idx = g_flog_q.tail;
    snprintf(g_flog_q.paths[idx], ZVP_FLOG_PATH_MAX, "%s", path);
    g_flog_q.tail = (idx + 1u) % ZVP_FLOG_QUEUE_CAP;
    g_flog_q.count++;
    __sync_lock_release(&g_flog_q.lock);
}

bool zvp_filter_log_pop_noted_path(char *out_path, size_t cap)
{
    if (!out_path || cap == 0u) return false;
    bool ok = false;
    while (__sync_lock_test_and_set(&g_flog_q.lock, 1)) {
    }
    if (g_flog_q.count > 0u) {
        snprintf(out_path, cap, "%s", g_flog_q.paths[g_flog_q.head]);
        g_flog_q.head = (g_flog_q.head + 1u) % ZVP_FLOG_QUEUE_CAP;
        g_flog_q.count--;
        ok = true;
    }
    __sync_lock_release(&g_flog_q.lock);
    return ok;
}

void zvp_filter_log_reset_queue(void)
{
    while (__sync_lock_test_and_set(&g_flog_q.lock, 1)) {
    }
    g_flog_q.head    = 0u;
    g_flog_q.tail    = 0u;
    g_flog_q.count   = 0u;
    g_flog_q.dropped = 0u;
    __sync_lock_release(&g_flog_q.lock);
}

/* ============================================================================
 * 3. 日志与 CSV 格式化（纯逻辑）
 * ========================================================================== */

static const char k_csv_header[] =
    "\xEF\xBB\xBF"
    "file,path,slot,short_name,look_name,strength_pct,contrast,"
    "highlights,shadows,fade,saturation,sharpness,grain,soft,wb_ba,wb_gm,uptime_ms\r\n";

const char *zvp_filter_log_csv_header(size_t *out_len)
{
    if (out_len) *out_len = sizeof(k_csv_header) - 1u;
    return k_csv_header;
}

static const char *extract_filename(const char *path)
{
    if (!path) return "";
    const char *last = path;
    for (const char *p = path; *p; ++p) {
        if (is_sep(*p) && p[1]) {
            last = p + 1;
        }
    }
    return last;
}

static size_t append_csv_escaped(char *out, size_t pos, size_t cap, const char *s)
{
    if (pos >= cap) return pos;
    if (!s) s = "";
    bool need_quote = false;
    for (const char *p = s; *p; ++p) {
        if (*p == ',' || *p == '"' || *p == '\r' || *p == '\n') {
            need_quote = true;
            break;
        }
    }
    if (!need_quote) {
        int n = snprintf(out + pos, cap - pos, "%s", s);
        return (n > 0) ? (pos + (size_t)n < cap ? pos + (size_t)n : cap - 1u) : pos;
    }
    if (pos + 1u < cap) out[pos++] = '"';
    for (const char *p = s; *p && pos + 2u < cap; ++p) {
        if (*p == '"') {
            out[pos++] = '"';
            if (pos + 2u < cap) out[pos++] = '"';
        } else {
            out[pos++] = *p;
        }
    }
    if (pos + 1u < cap) out[pos++] = '"';
    out[pos] = '\0';
    return pos;
}

size_t zvp_filter_log_format_cap_line(char *out, size_t cap,
                                      const char *filename,
                                      const zvp_filter_log_snap_t *snap)
{
    if (!out || cap == 0u || !filename || !snap) return 0u;
    if (snap->slot == 0u) {
        int n = snprintf(out, cap, "[cap] %s <- slot=0 STOCK", filename);
        return (n > 0) ? ((size_t)n >= cap ? cap - 1u : (size_t)n) : 0u;
    }

    const char *sname = snap->short_name[0] ? snap->short_name
                      : (snap->look_name[0] ? snap->look_name : "LOOK");
    int n = snprintf(out, cap, "[cap] %s <- slot=%u %s",
                     filename, (unsigned)snap->slot, sname);
    if (n <= 0) return 0u;
    size_t pos = ((size_t)n >= cap) ? (cap - 1u) : (size_t)n;

    if (snap->strength_pct != 100u && pos + 16u < cap) {
        int m = snprintf(out + pos, cap - pos, " str=%u%%", (unsigned)snap->strength_pct);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->contrast != 0 && pos + 12u < cap) {
        int m = snprintf(out + pos, cap - pos, " con=%+d", (int)snap->contrast);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->highlights != 0 && pos + 12u < cap) {
        int m = snprintf(out + pos, cap - pos, " hi=%+d", (int)snap->highlights);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->shadows != 0 && pos + 12u < cap) {
        int m = snprintf(out + pos, cap - pos, " sh=%+d", (int)snap->shadows);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->fade != 0u && pos + 12u < cap) {
        int m = snprintf(out + pos, cap - pos, " fade=%u", (unsigned)snap->fade);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->saturation != 0 && pos + 12u < cap) {
        int m = snprintf(out + pos, cap - pos, " sat=%+d", (int)snap->saturation);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->sharpness != 127 && snap->sharpness != 0 && pos + 14u < cap) {
        int m = snprintf(out + pos, cap - pos, " sharp=%+d", (int)snap->sharpness);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->grain != 0u && pos + 12u < cap) {
        int m = snprintf(out + pos, cap - pos, " grn=%u", (unsigned)snap->grain);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if (snap->soft != 0u && pos + 12u < cap) {
        int m = snprintf(out + pos, cap - pos, " soft=%u", (unsigned)snap->soft);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    if ((snap->wb_ba != 0 || snap->wb_gm != 0) && pos + 20u < cap) {
        int m = snprintf(out + pos, cap - pos, " wb=%+d,%+d",
                         (int)snap->wb_ba, (int)snap->wb_gm);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    return pos;
}

size_t zvp_filter_log_format_csv_line(char *out, size_t cap,
                                      const char *filename,
                                      const char *full_path,
                                      const zvp_filter_log_snap_t *snap,
                                      uint64_t uptime_ms)
{
    if (!out || cap < 32u || !filename || !snap) return 0u;
    const char *sname = (snap->slot == 0u) ? "STOCK"
                      : (snap->short_name[0] ? snap->short_name : "LOOK");
    const char *lname = (snap->slot == 0u) ? "Stock"
                      : (snap->look_name[0] ? snap->look_name : sname);

    size_t pos = 0u;
    out[0] = '\0';
    pos = append_csv_escaped(out, pos, cap, filename);
    if (pos + 1u < cap) out[pos++] = ',';
    pos = append_csv_escaped(out, pos, cap, full_path ? full_path : filename);
    if (pos + 16u < cap) {
        int m = snprintf(out + pos, cap - pos, ",%u,", (unsigned)snap->slot);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    pos = append_csv_escaped(out, pos, cap, sname);
    if (pos + 1u < cap) out[pos++] = ',';
    pos = append_csv_escaped(out, pos, cap, lname);

    if (pos + 1u < cap) {
        int m = snprintf(out + pos, cap - pos,
                         ",%u,%d,%d,%d,%u,%d,%d,%u,%u,%d,%d,%llu\r\n",
                         (unsigned)snap->strength_pct,
                         (int)snap->contrast,
                         (int)snap->highlights,
                         (int)snap->shadows,
                         (unsigned)snap->fade,
                         (int)snap->saturation,
                         (int)snap->sharpness,
                         (unsigned)snap->grain,
                         (unsigned)snap->soft,
                         (int)snap->wb_ba,
                         (int)snap->wb_gm,
                         (unsigned long long)uptime_ms);
        if (m > 0) pos += ((size_t)m >= cap - pos) ? (cap - pos - 1u) : (size_t)m;
    }
    out[pos] = '\0';
    return pos;
}

/* ============================================================================
 * 4. 去重、生命周期与 tick 消费
 * ========================================================================== */

static uint32_t hash_path_ci(const char *path)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0u; path[i]; ++i) {
        char c = path[i];
        if (c == '\\') c = '/';
        h ^= (uint8_t)ascii_upper(c);
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static bool dedup_check_and_mark(zvp_filter_log_ctx_t *ctx, const char *path, uint64_t now_ms)
{
    uint32_t h = hash_path_ci(path);
    for (uint8_t i = 0u; i < ZVP_FLOG_RECENT_DEDUP; ++i) {
        if (ctx->recent[i].hash == h &&
            now_ms >= ctx->recent[i].ts_ms &&
            (now_ms - ctx->recent[i].ts_ms) < ZVP_FLOG_DEDUP_MS) {
            return true; /* 近期重复打开，跳过 */
        }
    }
    ctx->recent[ctx->dedup_next].hash  = h;
    ctx->recent[ctx->dedup_next].ts_ms = now_ms;
    ctx->dedup_next = (uint8_t)((ctx->dedup_next + 1u) % ZVP_FLOG_RECENT_DEDUP);
    return false;
}

static void pick_sd_target(const char *photo_path, char *out_dir, size_t dcap,
                           char *out_csv, size_t ccap)
{
    char drv = 'A';
    if (photo_path &&
        ((photo_path[0] >= 'A' && photo_path[0] <= 'Z') ||
         (photo_path[0] >= 'a' && photo_path[0] <= 'z')) &&
        photo_path[1] == ':') {
        drv = ascii_upper(photo_path[0]);
    }
    snprintf(out_dir, dcap, "%c:/ZVP", drv);
    snprintf(out_csv, ccap, "%c:/ZVP/filter_log.csv", drv);
}

int zvp_filter_log_init(zvp_filter_log_ctx_t *ctx, const zvp_filter_log_ops_t *ops)
{
    if (!ctx) return -EINVAL;
    memset(ctx, 0, sizeof(*ctx));
    if (ops) ctx->ops = *ops;
    cfg_load(ctx);
    ctx->initialized = true;
    if (ctx->ops.log_line) {
        char buf[64];
        snprintf(buf, sizeof(buf), "[flog] init enabled=%d", ctx->enabled ? 1 : 0);
        ctx->ops.log_line(buf);
    }
    return 0;
}

void zvp_filter_log_shutdown(zvp_filter_log_ctx_t *ctx)
{
    if (!ctx) return;
    ctx->initialized = false;
}

bool zvp_filter_log_toggle(zvp_filter_log_ctx_t *ctx)
{
    if (!ctx) return false;
    zvp_filter_log_set_enabled(ctx, !ctx->enabled);
    return ctx->enabled;
}

void zvp_filter_log_set_enabled(zvp_filter_log_ctx_t *ctx, bool enabled)
{
    if (!ctx) return;
    ctx->enabled = enabled;
    cfg_save(ctx);
    if (!enabled) {
        zvp_filter_log_reset_queue();
    }
}

int zvp_filter_log_reset_factory(zvp_filter_log_ctx_t *ctx)
{
    if (!ctx) return -EINVAL;
    ctx->enabled = true;
    ctx->recorded_count = 0u;
    ctx->failed_count   = 0u;
    ctx->dropped_count  = 0u;
    ctx->last_slot      = 0u;
    ctx->last_file[0]   = '\0';
    ctx->last_look[0]   = '\0';
    ctx->last_sd_path[0] = '\0';
    memset(ctx->recent, 0, sizeof(ctx->recent));
    zvp_filter_log_reset_queue();
    if (ctx->ops.remove_file) {
        (void)ctx->ops.remove_file(ZVP_FLOG_CFG_PATH);
    }
    return 0;
}

bool zvp_filter_log_tick(zvp_filter_log_ctx_t *ctx, uint64_t now_ms)
{
    if (!ctx || !ctx->initialized) return false;
    if (ctx->last_poll_ms != 0u && now_ms < ctx->last_poll_ms + 100u) {
        return false;
    }
    ctx->last_poll_ms = now_ms;

    char path[ZVP_FLOG_PATH_MAX];
    if (!zvp_filter_log_pop_noted_path(path, sizeof(path))) {
        return false;
    }

    if (!ctx->enabled) {
        while (zvp_filter_log_pop_noted_path(path, sizeof(path))) {
        }
        return false;
    }

    zvp_filter_log_snap_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.strength_pct = 100u;
    snap.sharpness    = 127;
    if (ctx->ops.read_lut_snapshot) {
        (void)ctx->ops.read_lut_snapshot(&snap);
    }

    size_t hdr_len = 0u;
    const char *hdr = zvp_filter_log_csv_header(&hdr_len);
    bool any_processed = false;

    do {
        if (dedup_check_and_mark(ctx, path, now_ms)) {
            continue;
        }
        const char *fname = extract_filename(path);

        char cap_line[224];
        if (zvp_filter_log_format_cap_line(cap_line, sizeof(cap_line), fname, &snap) > 0u &&
            ctx->ops.log_line) {
            ctx->ops.log_line(cap_line);
        }

        char row[512];
        size_t rlen = zvp_filter_log_format_csv_line(row, sizeof(row),
                                                     fname, path, &snap, now_ms);
        int rc = -ENOSYS;
        char dir[32];
        char csv[64];
        pick_sd_target(path, dir, sizeof(dir), csv, sizeof(csv));
        if (ctx->ops.append_sd_file_hdr && rlen > 0u) {
            rc = ctx->ops.append_sd_file_hdr(dir, csv, hdr, hdr_len, row, rlen);
            if (rc == ZVP_FSYS_ERR_INVALID_PATH) {
                /* FAT32 拒绝 filter_log.csv (10.3)：同目录回退 8.3 短名 FLOG.CSV */
                char csv83[64];
                snprintf(csv83, sizeof(csv83), "%s/FLOG.CSV", dir);
                rc = ctx->ops.append_sd_file_hdr(dir, csv83, hdr, hdr_len, row, rlen);
                if (rc == 0) {
                    snprintf(csv, sizeof(csv), "%s", csv83);
                }
            }
            if (rc != 0 && dir[0] != 'B') {
                rc = ctx->ops.append_sd_file_hdr("B:/ZVP", "B:/ZVP/filter_log.csv",
                                                 hdr, hdr_len, row, rlen);
                if (rc == 0) {
                    snprintf(csv, sizeof(csv), "B:/ZVP/filter_log.csv");
                } else if (rc == ZVP_FSYS_ERR_INVALID_PATH) {
                    rc = ctx->ops.append_sd_file_hdr("B:/ZVP", "B:/ZVP/FLOG.CSV",
                                                     hdr, hdr_len, row, rlen);
                    if (rc == 0) {
                        snprintf(csv, sizeof(csv), "B:/ZVP/FLOG.CSV");
                    }
                }
            }
        }

        const char *lsrc = (snap.slot == 0u) ? "STOCK"
                         : (snap.short_name[0] ? snap.short_name : snap.look_name);
        snprintf(ctx->last_file, sizeof(ctx->last_file), "%.39s", fname);
        snprintf(ctx->last_look, sizeof(ctx->last_look), "%.23s", lsrc);
        ctx->last_slot = snap.slot;
        if (rc == 0) {
            ctx->recorded_count++;
            snprintf(ctx->last_sd_path, sizeof(ctx->last_sd_path), "%s", csv);
        } else {
            ctx->failed_count++;
            if (ctx->ops.log_line) {
                char ebuf[128];
                snprintf(ebuf, sizeof(ebuf), "[flog] csv append failed %s rc=%d", csv, rc);
                ctx->ops.log_line(ebuf);
            }
        }
        any_processed = true;
    } while (zvp_filter_log_pop_noted_path(path, sizeof(path)));

    return any_processed;
}
