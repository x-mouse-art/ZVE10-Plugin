#include "zvp_video_meta.h"
#include "zvp_runtime.h"
#include "zvp_core.h"
#include "hal/zvp_hal.h"
#include "zvp_hires.h"
#include "zvp_lut.h"
#include "zvp_color_cal.h"

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

#if ZVP_FEAT_VIDEO_META

/* ============================================================================
 * 1. 片段路径捕获：Fsys_Open hook 零阻塞 seqlock 单槽
 * ========================================================================== */

static struct {
    volatile uint32_t seq;
    char path[ZVM_NOTE_PATH_MAX];
} g_vm_note;

static bool ascii_ieq(const char a, const char b)
{
    char x = a, y = b;
    if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
    if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
    return x == y;
}

static bool ascii_ieq_at(const char *s, const char *lit)
{
    for (size_t i = 0; lit[i]; ++i) {
        if (!s[i] || !ascii_ieq(s[i], lit[i])) return false;
    }
    return true;
}

/* 匹配视频片段：.../C0036.MP4 或 C9801Z01.MP4。
 * Sony PrFILE2 真机用反斜杠，测试用正斜杠，两者都接受。 */
static bool is_video_clip_path(const char *path)
{
    if (!path || !path[0]) return false;
    size_t n = strlen(path);
    if (n < 9u || n >= ZVM_NOTE_PATH_MAX) return false;
    if (!ascii_ieq_at(path + n - 4u, ".MP4")) return false;

    /* 文件名主干（去掉扩展名）向左找出 'C' 后跟数字，如 C0036 或 C9801Z01 */
    size_t e = n - 4u;                 /* 扩展名 '.' 的下标 */
    size_t i = e;
    while (i > 0u && path[i - 1u] != '/' && path[i - 1u] != '\\') {
        --i;                           /* i = 文件名起点 */
    }
    if (e - i < 5u) return false;      /* 至少 C + 4 位序号 (5 字符) */
    if (!ascii_ieq(path[i], 'C')) return false;
    if (path[i + 1u] < '0' || path[i + 1u] > '9') return false;
    return true;
}

void zvp_video_meta_note_mp4_write(const char *path, int mode)
{
    if (!path || (mode & 0x02) == 0) return;  /* 仅写模式 */
    if (!is_video_clip_path(path)) return;
    uint32_t s = __atomic_load_n(&g_vm_note.seq, __ATOMIC_RELAXED);
    if ((s & 1u) != 0u) return;               /* 写者冲突直接放弃，绝不阻塞 */
    __atomic_store_n(&g_vm_note.seq, s + 1u, __ATOMIC_RELEASE);
    size_t i = 0u;
    for (; i + 1u < sizeof(g_vm_note.path) && path[i]; ++i) {
        g_vm_note.path[i] = path[i];
    }
    g_vm_note.path[i] = '\0';
    __atomic_store_n(&g_vm_note.seq, s + 2u, __ATOMIC_RELEASE);
}

/* 从完整路径提取片段主干（如 C0036 或 C9801Z01），写入 out_stem。 */
static bool clip_stem_from_path(const char *path, char *out, size_t cap)
{
    if (!path || !out || cap == 0u) return false;
    size_t n = strlen(path);
    if (n < 9u) return false;
    size_t e = n - 4u;                 /* 假定 .MP4 结尾 */
    size_t i = e;
    while (i > 0u && path[i - 1u] != '/' && path[i - 1u] != '\\') --i;
    size_t len = e - i;
    if (len == 0u || len >= cap) return false;
    memcpy(out, path + i, len);
    out[len] = '\0';
    return true;
}

bool zvp_video_meta_take_clip_stem(char *out_stem, size_t cap)
{
    if (!out_stem || cap == 0u) return false;
    for (int tries = 0; tries < 4; ++tries) {
        uint32_t s1 = __atomic_load_n(&g_vm_note.seq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u || s1 == 0u) continue;
        char tmp[ZVM_NOTE_PATH_MAX];
        memcpy(tmp, g_vm_note.path, sizeof(tmp));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&g_vm_note.seq, __ATOMIC_ACQUIRE);
        if (s1 != s2) continue;
        tmp[sizeof(tmp) - 1u] = '\0';
        bool ok = clip_stem_from_path(tmp, out_stem, cap);
        __atomic_store_n(&g_vm_note.seq, 0u, __ATOMIC_RELEASE);
        return ok;
    }
    return false;
}

/* ============================================================================
 * 2. 开关持久化（独立小文件，不引入 PREFS 版本链）
 * ========================================================================== */

static void cfg_load(zvp_video_meta_ctx_t *ctx)
{
    if (ctx->cfg_loaded) return;
    ctx->cfg_loaded = true;
    ctx->enabled = true;  /* 缺省开启 */
    int fd = open(ZVM_CFG_PATH, O_RDONLY);
    if (fd >= 0) {
        uint8_t v = 0;
        ssize_t rn = read(fd, &v, 1u);
        close(fd);
        if (rn == 1u) ctx->enabled = (v != 0u);
    }
}

static void cfg_save(const zvp_video_meta_ctx_t *ctx)
{
    int fd = open(ZVM_CFG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    uint8_t v = ctx->enabled ? 1u : 0u;
    (void)write(fd, &v, 1u);
    close(fd);
}

void zvp_video_meta_set_enabled(zvp_video_meta_ctx_t *ctx, bool enabled)
{
    if (!ctx) return;
    cfg_load(ctx);
    ctx->enabled = enabled;
    cfg_save(ctx);
}

bool zvp_video_meta_toggle(zvp_video_meta_ctx_t *ctx)
{
    if (!ctx) return false;
    cfg_load(ctx);
    ctx->enabled = !ctx->enabled;
    cfg_save(ctx);
    return ctx->enabled;
}

/* ============================================================================
 * 3. 字段采集（UI 主线程）
 * ========================================================================== */

static void collect_fields(zvp_video_meta_ctx_t *ctx)
{
    zvp_runtime_t *rt = zvp_runtime_get();

    /* WB */
    zvp_wb_state_t wb;
    ctx->wb_valid = zvp_bridge_wb_read(&wb);
    if (ctx->wb_valid) {
        ctx->wb_mode = wb.mode;
        ctx->wb_kelvin = wb.kelvin;
        ctx->wb_ab = wb.shift_ab;
        ctx->wb_gm = wb.shift_gm;
    }

    /* PP 槽位 */
    int pp = 0;
    ctx->pp_valid = zvp_bridge_picture_profile_read(&pp);
    if (ctx->pp_valid) ctx->pp_slot = pp;

    /* PP 子项 */
    int v = 0;
    ctx->gamma_valid = zvp_bridge_pp_value_read(347, &v);
    if (ctx->gamma_valid) ctx->gamma_val = v;
    ctx->color_mode_valid = zvp_bridge_pp_value_read(365, &v);
    if (ctx->color_mode_valid) ctx->color_mode_val = v;
    ctx->saturation_valid = zvp_bridge_pp_value_read(356, &v);
    if (ctx->saturation_valid) ctx->saturation_val = v;
    ctx->color_phase_valid = zvp_bridge_pp_value_read(357, &v);
    if (ctx->color_phase_valid) ctx->color_phase_val = v;
    static const int k_depth_fid[6] = { 367, 368, 369, 370, 371, 372 };
    for (int i = 0; i < 6; ++i) {
        ctx->depth_valid[i] = zvp_bridge_pp_value_read(k_depth_fid[i], &v);
        if (ctx->depth_valid[i]) ctx->depth_vals[i] = v;
    }

    /* 插件状态（自身设置，非相机真实上报） */
    if (rt) {
#if ZVP_FEAT_HIRES
        ctx->hires_mode = (uint8_t)rt->hires.mode;
#endif
#if ZVP_FEAT_LUT
        ctx->active_look = (uint8_t)(rt->lut.active_sel & 0xffu);
#endif
#if ZVP_FEAT_COLOR_CAL
        ctx->monitor_lut = rt->color_cal.monitor_lut;
#endif
    }
}

/* ============================================================================
 * 4. JSON 序列化（纯逻辑）
 * ========================================================================== */

static const char *wb_mode_name(int mode)
{
    switch (mode) {
        case 1:  return "auto";
        case 2:  return "daylight";
        case 3:  return "shade";
        case 4:  return "cloudy";
        case 5:  return "incandescent";
        case 6:  return "fluorescent_warm";
        case 7:  return "fluorescent_cool";
        case 8:  return "fluorescent_day";
        case 9:  return "fluorescent_daywhite";
        case 10: return "flash";
        case 11: return "underwater_auto";
        case 12: return "temperature";
        case 13: return "custom1";
        case 14: return "custom2";
        case 15: return "custom3";
        default: return "unknown";
    }
}

size_t zvp_video_meta_build_json(const zvp_video_meta_ctx_t *ctx,
                                 char *out, size_t cap)
{
    if (!ctx || !out || cap == 0u) return 0u;

    /* 所有字段均为合法 JSON 值：
     *  - ISO/快门/光圈无稳定读取路径，写 null（保留 issue 字段结构）
     *  - PP 子项输出原始整数（gamma: 1=MOVIE/11=S-LOG3；color: 1=MOVIE/7=BW），
     *    未标定文案交由后处理脚本按值映射；无效时写 -1
     *  - wb.mode 为已标定的 1..15 枚举名 */
    int n = snprintf(out, cap,
        "{\"clip\":\"%s\","
        "\"iso\":null,\"shutter\":null,\"f\":null,"
        "\"wb\":{\"mode\":\"%s\",\"kelvin\":%d,\"gm\":%d,\"ab\":%d},"
        "\"pp\":{\"slot\":%d,\"gamma\":%d,\"color\":%d,\"sat\":%d,\"phase\":%d,"
        "\"depth\":[%d,%d,%d,%d,%d,%d]},"
        "\"plugin\":{\"hires\":%u,\"look\":%u,\"monitor_lut\":%u},"
        "\"note\":\"gamma:1=MOVIE,11=S-LOG3;color:1=MOVIE,7=BW;iso/shutter/f unavailable\"}\n",
        ctx->clip_stem[0] ? ctx->clip_stem : "unknown",
        ctx->wb_valid ? wb_mode_name(ctx->wb_mode) : "unknown",
        ctx->wb_valid ? ctx->wb_kelvin : 0,
        ctx->wb_valid ? ctx->wb_gm : 0,
        ctx->wb_valid ? ctx->wb_ab : 0,
        ctx->pp_slot,
        ctx->gamma_valid ? ctx->gamma_val : -1,
        ctx->color_mode_valid ? ctx->color_mode_val : -1,
        ctx->saturation_valid ? ctx->saturation_val : -1,
        ctx->color_phase_valid ? ctx->color_phase_val : -1,
        ctx->depth_vals[0], ctx->depth_vals[1], ctx->depth_vals[2],
        ctx->depth_vals[3], ctx->depth_vals[4], ctx->depth_vals[5],
        (unsigned)ctx->hires_mode,
        (unsigned)ctx->active_look,
        (unsigned)ctx->monitor_lut);

    if (n < 0) return 0u;
    size_t len = (size_t)n;
    return len >= cap ? cap : len;
}

/* ============================================================================
 * 5. 生命周期与 tick
 * ========================================================================== */

int zvp_video_meta_init(zvp_video_meta_ctx_t *ctx)
{
    if (!ctx) return -1;
    memset(ctx, 0, sizeof(*ctx));
    cfg_load(ctx);
    zvp_logf("[vmeta] init enabled=%d", ctx->enabled ? 1 : 0);
    return 0;
}

void zvp_video_meta_shutdown(zvp_video_meta_ctx_t *ctx)
{
    if (!ctx) return;
    /* 不重置 enabled：开关状态已独立持久化 */
}

static int write_sidecar_in_dir(const char *dir, const char *stem,
                                const char *json, size_t len,
                                char *out_name, size_t name_cap)
{
    char name[96];
    char full[160];
    snprintf(name, sizeof(name), "%s.JSON", stem);
    snprintf(full, sizeof(full), "%s/%s", dir, name);
    int rc = zvp_hal_write_sd_file(dir, full, json, len);
    if (rc == ZVP_FSYS_ERR_INVALID_PATH) {
        /* FAT32 拒绝 4 字符扩展名 .JSON (0x80000041)：回退 8.3 短名 %.8s.JSN */
        snprintf(name, sizeof(name), "%.8s.JSN", stem);
        snprintf(full, sizeof(full), "%s/%s", dir, name);
        rc = zvp_hal_write_sd_file(dir, full, json, len);
    }
    if (rc == 0 && out_name && name_cap > 0u) {
        snprintf(out_name, name_cap, "%s", name);
    }
    return rc;
}

static bool write_sidecar_now(zvp_video_meta_ctx_t *ctx, uint64_t now_ms,
                              const char *src_tag, char *out_toast, size_t toast_cap)
{
    ctx->state = ZVM_WRITING;
    char json[ZVM_JSON_CAP];
    size_t len = zvp_video_meta_build_json(ctx, json, sizeof(json));
    if (len == 0u) {
        ctx->failed_count++;
        ctx->state = ZVM_IDLE;
        return false;
    }

    char name[96];
    snprintf(name, sizeof(name), "%s.JSON", ctx->clip_stem);

    static const char *const k_dirs[2] = { ZVM_DIR_A, ZVM_DIR_B };
    int rc = -1;
    const char *used_dir = NULL;
    if (ctx->clip_dir[0] != '\0') {
        rc = write_sidecar_in_dir(ctx->clip_dir, ctx->clip_stem, json, len, name, sizeof(name));
        if (rc == 0) used_dir = ctx->clip_dir;
    }
    if (rc != 0) {
        for (int d = 0; d < 2; ++d) {
            rc = write_sidecar_in_dir(k_dirs[d], ctx->clip_stem, json, len, name, sizeof(name));
            if (rc == 0) {
                used_dir = k_dirs[d];
                break;
            }
        }
    }

    zvp_hal_m4root_baseline_mark(&ctx->baseline, ctx->clip_stem);
    if (rc == 0) {
        ctx->written_count++;
        zvp_logf("[vmeta] wrote %s/%s (%u B) clip=%s src=%s tries=%u",
                 used_dir ? used_dir : "?", name, (unsigned)len,
                 ctx->clip_stem, src_tag, (unsigned)ctx->wait_tries);
        if (out_toast && toast_cap) {
            snprintf(out_toast, toast_cap, "元数据已写入 %s", name);
        }
    } else {
        ctx->failed_count++;
        zvp_logf("[vmeta] write failed %s rc=%d src=%s", name, rc, src_tag);
        if (out_toast && toast_cap) {
            snprintf(out_toast, toast_cap, "元数据写入失败 rc=%d", rc);
        }
    }

    ctx->last_write_ms = now_ms;
    ctx->state = ZVM_IDLE;
    return true;
}

bool zvp_video_meta_tick(zvp_video_meta_ctx_t *ctx, uint64_t now_ms,
                         char *out_toast, size_t toast_cap)
{
    if (!ctx) return false;

    /* 节流：200ms 检查一次录制态 */
    if (ctx->last_poll_ms != 0u && now_ms < ctx->last_poll_ms + 200u) {
        return false;
    }
    ctx->last_poll_ms = now_ms;

    zvp_shoot_state_t st;
    zvp_bridge_read_shoot_state(&st);
    bool rec = st.valid && st.recording;

    /* 开机看门狗解除后首次空档扫描 M4ROOT/CLIP 建立基线，之后平时 0 I/O */
    if (ctx->enabled && !ctx->baseline.initialized && !rec &&
        ctx->state == ZVM_IDLE) {
        zvp_runtime_t *rt = zvp_runtime_get();
        if (rt && rt->guard_cleared) {
            uint32_t total = 0u;
            int brc = zvp_hal_scan_m4root_clips(&ctx->baseline, NULL, 0u,
                                                NULL, 0u, &total);
            zvp_logf("[vmeta] baseline ready rc=%d clips=%u max=%s",
                     brc, (unsigned)total,
                     ctx->baseline.max_stem[0] ? ctx->baseline.max_stem : "-");
        }
    }

    /* 上升沿：开始录像，尝试捕获片段名并采集字段快照 */
    if (rec && !ctx->prev_recording) {
        /* 若上一片段尚在等待目录项就迅速开启下一次录像，先做一次补写 */
        if (ctx->state == ZVM_WAIT_CLIP && ctx->enabled) {
            if (ctx->clip_stem[0] != '\0' ||
                zvp_video_meta_take_clip_stem(ctx->clip_stem, sizeof(ctx->clip_stem)) ||
                zvp_hal_scan_m4root_clips(&ctx->baseline, ctx->clip_stem,
                                          sizeof(ctx->clip_stem),
                                          ctx->clip_dir, sizeof(ctx->clip_dir),
                                          NULL) == 0) {
                (void)write_sidecar_now(ctx, now_ms, "pre_rec", out_toast, toast_cap);
            }
        }
        ctx->state = ZVM_RECORDING;
        ctx->clip_stem[0] = '\0';
        ctx->clip_dir[0] = '\0';
        ctx->wait_tries = 0u;
        (void)zvp_video_meta_take_clip_stem(ctx->clip_stem, sizeof(ctx->clip_stem));
        collect_fields(ctx);
        ctx->prev_recording = rec;
        return false;
    }

    /* 下降沿：录像停止，锁定停止瞬间参数并切入等待/写盘 */
    if (!rec && ctx->prev_recording) {
        ctx->prev_recording = false;
        collect_fields(ctx);
        if (!ctx->enabled) {
            ctx->state = ZVM_IDLE;
            return false;
        }
        ctx->state = ZVM_WAIT_CLIP;
        ctx->wait_tries = 0u;
    }

    if (!rec && ctx->state == ZVM_WAIT_CLIP) {
        if (!ctx->enabled) {
            ctx->state = ZVM_IDLE;
            return false;
        }
        const char *src_tag = "hook";
        if (ctx->clip_stem[0] == '\0') {
            if (zvp_video_meta_take_clip_stem(ctx->clip_stem, sizeof(ctx->clip_stem))) {
                src_tag = "hook";
            } else if (zvp_hal_scan_m4root_clips(&ctx->baseline, ctx->clip_stem,
                                                 sizeof(ctx->clip_stem),
                                                 ctx->clip_dir, sizeof(ctx->clip_dir),
                                                 NULL) == 0) {
                src_tag = "scan";
            }
        }
        if (ctx->clip_stem[0] != '\0') {
            return write_sidecar_now(ctx, now_ms, src_tag, out_toast, toast_cap);
        }
        ctx->wait_tries++;
        if (ctx->wait_tries >= 15u) {
            ctx->failed_count++;
            zvp_logf("[vmeta] no new clip found after %u tries, skip write",
                     (unsigned)ctx->wait_tries);
            ctx->state = ZVM_IDLE;
            return true;
        }
        return false;
    }

    ctx->prev_recording = rec;
    return false;
}

#endif /* ZVP_FEAT_VIDEO_META */
