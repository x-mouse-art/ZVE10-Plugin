/*
 * Portions derived from mods/open_gate/open_gate.c in https://github.com/ivica00/bionz-x-research:
 *
 * MIT License
 *
 * Copyright (c) 2026 ivica00
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "zvp_opengate.h"
#include "zvp_i18n.h"

#include <stdio.h>
#include <string.h>

#define OG_CAMCORE_0X44_PA_BASE 0x03E66D10u

#define OG_U16_LE(v) \
    { (uint8_t)((uint32_t)(v) & 0xFFu), (uint8_t)(((uint32_t)(v) >> 8) & 0xFFu) }
#define OG_UNCROP_U16(off, s0, p0) \
    { (OG_CAMCORE_0X44_PA_BASE + (off)), 2u, ZVP_OPENGATE_GRP_UNCROP, OG_U16_LE(s0), OG_U16_LE(p0) }

/*
 * ZV-E10 2.03 av-cam.bin (ORIL v4, PA0=0x035C6000, DATA VA=0x64560700)
 * 37 个已通过逐字节比对 + Unicorn Thumb-2 仿真 + 真机实测验证的 Mode 10 全幅合并采样位点：
 *   - [0..12]  Group B (SEL24/25/30): 13 处 4K/HD 返回指令 -> mov/movne/moveq r0, #0x44 (Mode 10)
 *   - [13..16] Group C (Timing Row 10): Mode 10 NTSC/PAL V1/V2 -> 2425 (0x0979, ~23.98p)
 *   - [17..36] Group D (CamCore 0x44 前段水平解裁切 @ PA 0x03E66D10): 仅放开前段宽度 1600->1996 (保持垂直高度<=1192与后段原厂兼容)
 */
static const zvp_opengate_site_t k_opengate_sites[ZVP_OPENGATE_SITE_COUNT] = {
    /* 0..4: SEL24 (0x639283A8) — HD 0x07 & 4K 0x1F -> 0x44 (Mode 10) */
    { 0x03928448u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x07u, 0x20u }, { 0x44u, 0x20u } },
    { 0x0392846Au, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x1Fu, 0x20u }, { 0x44u, 0x20u } },
    { 0x0392847Cu, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x1Fu, 0x20u }, { 0x44u, 0x20u } },
    { 0x0392848Cu, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x1Fu, 0x20u }, { 0x44u, 0x20u } },
    { 0x039284B0u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x07u, 0x20u }, { 0x44u, 0x20u } },

    /* 5..9: SEL25 (0x639284CC) — HD 0x05 & 4K PAL 0x89 / NTSC 0x13 -> 0x44 (Mode 10) */
    { 0x03928598u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x05u, 0x20u }, { 0x44u, 0x20u } },
    { 0x0392861Cu, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x89u, 0x20u }, { 0x44u, 0x20u } },
    { 0x03928622u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x13u, 0x20u }, { 0x44u, 0x20u } },
    { 0x03928634u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x13u, 0x20u }, { 0x44u, 0x20u } },
    { 0x03928670u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x05u, 0x20u }, { 0x44u, 0x20u } },

    /* 10..12: SEL30 (0x639286B0) — HD 0x05 & 4K 0x13 -> 0x44 (Mode 10) */
    { 0x03928738u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x05u, 0x20u }, { 0x44u, 0x20u } },
    { 0x0392877Eu, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x13u, 0x20u }, { 0x44u, 0x20u } },
    { 0x039287A2u, 2u, ZVP_OPENGATE_GRP_MODE10, { 0x05u, 0x20u }, { 0x44u, 0x20u } },

    /* 13..16: Mode 10 (idx=10) NTSC/PAL 行场时序 V1/V2 -> 2425 (24p 精确帧率匹配) */
    /* NTSC row[10] @ 0x03E78970: H=619, stock V=1940 (0x0794) -> 2425 (0x0979) */
    { 0x03E78974u, 4u, ZVP_OPENGATE_GRP_TIMING24P,
      { 0x94u, 0x07u, 0x00u, 0x00u }, { 0x79u, 0x09u, 0x00u, 0x00u } },
    { 0x03E78980u, 4u, ZVP_OPENGATE_GRP_TIMING24P,
      { 0x94u, 0x07u, 0x00u, 0x00u }, { 0x79u, 0x09u, 0x00u, 0x00u } },
    /* PAL row[10] @ 0x03E78B98: H=619, stock V=2325 (0x0915) -> 2425 (0x0979) */
    { 0x03E78B9Cu, 4u, ZVP_OPENGATE_GRP_TIMING24P,
      { 0x15u, 0x09u, 0x00u, 0x00u }, { 0x79u, 0x09u, 0x00u, 0x00u } },
    { 0x03E78BA8u, 4u, ZVP_OPENGATE_GRP_TIMING24P,
      { 0x15u, 0x09u, 0x00u, 0x00u }, { 0x79u, 0x09u, 0x00u, 0x00u } },

    /* 17..36: Group D — CamCore drive_key=0x44 (PA 0x03E66D10) 前段水平解裁切 1600->1996
     * 严禁改写垂直高度 (>1192) 或 +0xD0/+0x208..+0x2F8 后段边界，避免半按快门 S1 与关闭防抖时花屏/下溢重启 */
    /* +0x3C 块 */
    OG_UNCROP_U16(0x3Cu, 1616u, 2008u),
    OG_UNCROP_U16(0x44u, 1616u, 2008u),
    OG_UNCROP_U16(0x48u,    6u,    4u),
    OG_UNCROP_U16(0x4Cu, 1600u, 1996u),
    /* +0x50 块 */
    OG_UNCROP_U16(0x50u, 1616u, 2008u),
    OG_UNCROP_U16(0x58u, 1616u, 2008u),
    OG_UNCROP_U16(0x5Cu,    6u,    4u),
    OG_UNCROP_U16(0x60u, 1600u, 1996u),
    /* +0x6C 块 */
    OG_UNCROP_U16(0x6Cu, 1632u, 2024u),
    OG_UNCROP_U16(0x74u, 1616u, 2008u),
    OG_UNCROP_U16(0x78u,   14u,   12u),
    OG_UNCROP_U16(0x7Cu, 1600u, 1996u),
    /* +0x80 raw_cut 块 */
    OG_UNCROP_U16(0x80u, 1632u, 2024u),
    OG_UNCROP_U16(0x88u, 1616u, 2008u),
    OG_UNCROP_U16(0x8Cu,   14u,   12u),
    OG_UNCROP_U16(0x90u, 1600u, 1996u),
    /* +0x94 块 */
    OG_UNCROP_U16(0x94u, 1632u, 2024u),
    OG_UNCROP_U16(0x9Cu, 1616u, 2008u),
    OG_UNCROP_U16(0xA0u,   14u,   12u),
    OG_UNCROP_U16(0xA4u, 1600u, 1996u),
};

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool opengate_is_valid_mode(zvp_opengate_mode_t mode)
{
    return mode == ZVP_OPENGATE_MODE_OFF ||
           mode == ZVP_OPENGATE_MODE_BINNING_24P ||
           mode == ZVP_OPENGATE_MODE_BINNING_30P;
}

static bool opengate_group_active(zvp_opengate_group_t grp, zvp_opengate_mode_t mode)
{
    switch (mode) {
    case ZVP_OPENGATE_MODE_BINNING_24P:
        return grp == ZVP_OPENGATE_GRP_MODE10 ||
               grp == ZVP_OPENGATE_GRP_TIMING24P ||
               grp == ZVP_OPENGATE_GRP_UNCROP;
    case ZVP_OPENGATE_MODE_BINNING_30P:
        return grp == ZVP_OPENGATE_GRP_MODE10 ||
               grp == ZVP_OPENGATE_GRP_UNCROP;
    case ZVP_OPENGATE_MODE_OFF:
    default:
        return false;
    }
}

static const uint8_t *opengate_want_bytes(const zvp_opengate_site_t *s,
                                          zvp_opengate_mode_t mode)
{
    return opengate_group_active((zvp_opengate_group_t)s->group, mode) ? s->patched : s->stock;
}

static bool verify_oril_header(const zvp_opengate_ctx_t *ctx)
{
    uint8_t hdr[0xC0];
    if (ctx->ops.phys_read(ZVP_OPENGATE_AVCAM_PA_BASE, hdr, sizeof(hdr)) != 0) {
        return false;
    }
    const uint32_t m0 = read_le32(hdr + 0x00u);
    const uint32_t m1 = read_le32(hdr + 0x04u);
    const uint32_t ver = read_le32(hdr + 0x08u);
    const uint32_t dva = read_le32(hdr + 0xB8u);
    const uint32_t dsz = read_le32(hdr + 0xBCu);
    return (m0 == ZVP_OPENGATE_ORIL_MAGIC_0 &&
            m1 == ZVP_OPENGATE_ORIL_MAGIC_1 &&
            ver == ZVP_OPENGATE_ORIL_VERSION &&
            dva == ZVP_OPENGATE_ORIL_DATA_VA &&
            dsz == ZVP_OPENGATE_ORIL_DATA_SZ);
}

static int preflight_sites(const zvp_opengate_ctx_t *ctx, int32_t *out_bad_idx)
{
    uint8_t buf[ZVP_OPENGATE_MAX_SITE_BYTES];
    for (uint32_t i = 0u; i < ZVP_OPENGATE_SITE_COUNT; i++) {
        const zvp_opengate_site_t *s = &k_opengate_sites[i];
        if (s->len == 0u || s->len > ZVP_OPENGATE_MAX_SITE_BYTES) {
            if (out_bad_idx) {
                *out_bad_idx = (int32_t)i;
            }
            return -1;
        }
        if (ctx->ops.phys_read(s->pa, buf, s->len) != 0) {
            if (out_bad_idx) {
                *out_bad_idx = (int32_t)i;
            }
            return -1;
        }
        if (memcmp(buf, s->stock, s->len) != 0 &&
            memcmp(buf, s->patched, s->len) != 0) {
            if (out_bad_idx) {
                *out_bad_idx = (int32_t)i;
            }
            return -1;
        }
    }
    if (out_bad_idx) {
        *out_bad_idx = -1;
    }
    return 0;
}

static int write_and_verify_site(const zvp_opengate_ctx_t *ctx,
                                 const zvp_opengate_site_t *s,
                                 const uint8_t *want,
                                 bool *out_changed)
{
    uint8_t cur[ZVP_OPENGATE_MAX_SITE_BYTES];
    if (out_changed) {
        *out_changed = false;
    }
    if (ctx->ops.phys_read(s->pa, cur, s->len) != 0) {
        return -1;
    }
    if (memcmp(cur, want, s->len) == 0) {
        return 0;
    }
    if (ctx->ops.phys_write(s->pa, want, s->len) != 0) {
        return -1;
    }
    if (ctx->ops.phys_read(s->pa, cur, s->len) != 0) {
        return -1;
    }
    if (memcmp(cur, want, s->len) != 0) {
        return -1;
    }
    if (out_changed) {
        *out_changed = true;
    }
    return 0;
}

const zvp_opengate_site_t *zvp_opengate_get_sites(uint32_t *out_count)
{
    if (out_count) {
        *out_count = ZVP_OPENGATE_SITE_COUNT;
    }
    return k_opengate_sites;
}

void zvp_opengate_init(zvp_opengate_ctx_t *ctx, const zvp_opengate_platform_ops_t *ops)
{
    if (!ctx) {
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->initialized = true;
    ctx->mode = ZVP_OPENGATE_MODE_OFF;
    ctx->last_err = ZVP_OPENGATE_ERR_NONE;
    ctx->last_err_site = -1;
    if (ops) {
        ctx->ops = *ops;
    }
    snprintf(ctx->status_msg, sizeof(ctx->status_msg), "%s",
             ZVP_TR("Mode 10 合并采样已就绪 (默认关闭)", "Mode 10 Binning Ready (OFF)", "Gộp 3x3 sẵn sàng (tắt)", "Mode 10 ビニング待機 (既定オフ)", "Mode 10 Binning พร้อม (ปิด)", "Binning Mode 10 Siap (OFF)", "Mode 10 合併取樣已就緒 (預設關閉)"));
}

int zvp_opengate_set_mode(zvp_opengate_ctx_t *ctx, zvp_opengate_mode_t mode)
{
    if (!ctx || !ctx->initialized || !opengate_is_valid_mode(mode)) {
        return -1;
    }
    if (!ctx->ops.phys_read || !ctx->ops.phys_write) {
        ctx->last_err = ZVP_OPENGATE_ERR_NO_OPS;
        ctx->last_err_site = -1;
        snprintf(ctx->status_msg, sizeof(ctx->status_msg), "%s",
                 ZVP_TR("未就绪: 缺少物理内存接口", "Not ready: missing phys ops", "Thiếu thao tác I/O vật lý", "未準備: 物理I/Oなし", "ไม่พร้อม: ไม่มี phys ops", "Belum siap: phys ops kosong", "未就緒: 缺少實體記憶體介面"));
        return -1;
    }
    if (!verify_oril_header(ctx)) {
        ctx->last_err = ZVP_OPENGATE_ERR_ORIL_HDR;
        ctx->last_err_site = -1;
        snprintf(ctx->status_msg, sizeof(ctx->status_msg), "%s",
                 ZVP_TR("固件不匹配: av-cam ORIL 头异常", "FW mismatch: ORIL hdr error", "Sai firmware: lỗi đầu ORIL", "FW不一致: ORILヘッダ異常", "FW ไม่ตรง: หัว ORIL ผิด", "FW tak cocok: header ORIL err", "韌體不匹配: av-cam ORIL 頭異常"));
        return -1;
    }

    int32_t bad_idx = -1;
    if (preflight_sites(ctx, &bad_idx) != 0) {
        ctx->last_err = ZVP_OPENGATE_ERR_PREFLIGHT;
        ctx->last_err_site = bad_idx;
        snprintf(ctx->status_msg, sizeof(ctx->status_msg),
                 ZVP_TR("预检失败 @ site#%d (0x%08X)", "Preflight fail @ #%d (0x%08X)", "Lỗi kiểm tra #%d (0x%08X)", "事前検証失敗 @ #%d (0x%08X)", "ตรวจไม่ผ่าน @ #%d (0x%08X)", "Preflight gagal @ #%d (0x%08X)", "預檢失敗 @ site#%d (0x%08X)"),
                 (int)bad_idx,
                 (bad_idx >= 0 && (uint32_t)bad_idx < ZVP_OPENGATE_SITE_COUNT)
                     ? k_opengate_sites[bad_idx].pa
                     : 0u);
        return -1;
    }

    /* 先记录写入前的真实字节快照，保证失败时可精确回滚至前一有效状态 */
    uint8_t prev_snap[ZVP_OPENGATE_SITE_COUNT][ZVP_OPENGATE_MAX_SITE_BYTES];
    for (uint32_t i = 0u; i < ZVP_OPENGATE_SITE_COUNT; i++) {
        const zvp_opengate_site_t *s = &k_opengate_sites[i];
        if (ctx->ops.phys_read(s->pa, prev_snap[i], s->len) != 0) {
            ctx->last_err = ZVP_OPENGATE_ERR_PREFLIGHT;
            ctx->last_err_site = (int32_t)i;
            snprintf(ctx->status_msg, sizeof(ctx->status_msg),
                     ZVP_TR("快照读取失败 @ site#%u", "Snapshot fail @ #%u", "Lỗi lưu trạng thái #%u", "スナップショット失敗 @ #%u", "อ่านสถานะพลาด @ #%u", "Gagal snapshot @ #%u", "快照讀取失敗 @ site#%u"), (unsigned)i);
            return -1;
        }
    }

    uint32_t written = 0u;
    for (uint32_t i = 0u; i < ZVP_OPENGATE_SITE_COUNT; i++) {
        const zvp_opengate_site_t *s = &k_opengate_sites[i];
        const uint8_t *want = opengate_want_bytes(s, mode);
        bool changed = false;
        if (write_and_verify_site(ctx, s, want, &changed) != 0) {
            bool rollback_ok = true;
            for (int32_t r = (int32_t)i; r >= 0; r--) {
                const zvp_opengate_site_t *rs = &k_opengate_sites[r];
                if (write_and_verify_site(ctx, rs, prev_snap[r], NULL) != 0) {
                    rollback_ok = false;
                }
            }
            ctx->last_err = rollback_ok ? ZVP_OPENGATE_ERR_WRITE_ROLLED : ZVP_OPENGATE_ERR_ROLLBACK_FAIL;
            ctx->last_err_site = (int32_t)i;
            snprintf(ctx->status_msg, sizeof(ctx->status_msg),
                     rollback_ok ? ZVP_TR("写入失败并已回滚 @ site#%u", "Write fail, rolled back #%u", "Lỗi ghi, đã hoàn tác #%u", "書込失敗・復元済 @ #%u", "เขียนพลาด คืนค่าแล้ว @ #%u", "Gagal tulis, pulih #%u", "寫入失敗並已回滾 @ site#%u")
                                 : ZVP_TR("写入及回滚失败 @ site#%u", "Write & rollback fail #%u", "Lỗi ghi và hoàn tác #%u", "書込・復元失敗 @ #%u", "เขียนและคืนค่าพลาด @ #%u", "Gagal tulis & pulih #%u", "寫入及回滾失敗 @ site#%u"),
                     (unsigned)i);
            return -1;
        }
        if (changed) {
            written++;
        }
    }

    ctx->mode = mode;
    ctx->last_err = ZVP_OPENGATE_ERR_NONE;
    ctx->last_err_site = -1;
    ctx->last_written = written;
    ctx->apply_count++;

    if (mode == ZVP_OPENGATE_MODE_BINNING_24P) {
        snprintf(ctx->status_msg, sizeof(ctx->status_msg),
                 ZVP_TR("合并采样 24p (16:9 3x3) 已启用 (改写 %u 位点)", "Binning 24p 16:9 ON (%u sites)", "Bật gộp 3x3 24p (%u vị trí)", "ビニング 24p (16:9 3x3) 有効 (%u箇所)", "เปิด Binning 24p 16:9 (%u จุด)", "Binning 24p 16:9 ON (%u titik)", "合併取樣 24p (16:9 3x3) 已啟用 (改寫 %u 位點)"),
                 (unsigned)written);
    } else if (mode == ZVP_OPENGATE_MODE_BINNING_30P) {
        snprintf(ctx->status_msg, sizeof(ctx->status_msg),
                 ZVP_TR("合并采样 25/30p (16:9 3x3) 已启用 (改写 %u 位点)", "Binning 25/30p 16:9 ON (%u sites)", "Bật gộp 3x3 25/30p (%u vị trí)", "ビニング 25/30p (16:9 3x3) 有効 (%u箇所)", "เปิด Binning 25/30p 16:9 (%u จุด)", "Binning 25/30p 16:9 ON (%u titik)", "合併取樣 25/30p (16:9 3x3) 已啟用 (改寫 %u 位點)"),
                 (unsigned)written);
    } else {
        snprintf(ctx->status_msg, sizeof(ctx->status_msg),
                 ZVP_TR("已还原原厂模式 (恢复 %u 位点)", "Restored Stock Mode (%u sites)", "Đã về chế độ gốc (%u vị trí)", "純正モードへ復元 (%u箇所)", "คืนค่าโหมดเดิมแล้ว (%u จุด)", "Mode Bawaan Pulih (%u titik)", "已還原原廠模式 (恢復 %u 位點)"),
                 (unsigned)written);
    }
    return 0;
}

int zvp_opengate_shutdown(zvp_opengate_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized || ctx->mode == ZVP_OPENGATE_MODE_OFF) {
        return 0;
    }
    return zvp_opengate_set_mode(ctx, ZVP_OPENGATE_MODE_OFF);
}
