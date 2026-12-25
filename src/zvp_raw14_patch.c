#include "zvp_raw14_patch.h"
#include "zvp_core.h"
#if !defined(ZVP_HOST_TEST)
#include "hal/zvp_hal.h"
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ============================================================================
 * RAW 位深运行期补丁（Issue #116 根因修复版）
 *
 * 相机侧事实（2.02/2.03 固件 / IMX284）：
 *  - img_mode 0x37 (SGC idx1) 原厂 14-bit：机械单拍
 *  - img_mode 0x68 (SGC idx2) 原厂 12-bit：机械连拍/包围
 *  - img_mode 0x44 (SGC idx10) / 0x4e (SGC idx3) 原厂 12-bit：静音单拍/连拍
 *  - [state+0x9d0] 不仅影响 ARW 标签，更直接控制 BIONZ X 静态显影管线位深
 *    （0x638f4192 / 0x638f41ec / 0x638f44d6）。若对实际 12-bit 读出的模式
 *    强行置 [state+0x9d0]=1，会导致黑电平/白电平错位，成片出现严重荧光绿/紫边。
 *
 * Issue #116 修复要点：
 *  1) 默认关闭（enabled=0），由用户按需显式启用；
 *  2) 静音快门 0x44/0x4e（Site #9, 0x6390b26c）保持原厂字节，严禁假 14-bit 置位；
 *  3) 路径 B 前置分支 0x6390b3c6（Site #8）必须保持原厂 `bne.n 0x6390b436`，
 *     禁止改为无条件跳 0x6390b3a6（旧版此 Bug 会误伤全部非 0x0b/0x35 的单拍与子模式）；
 *  4) 路径 B 主分支（Site #7, 0x6390b3d0..0x6390b3e8）仅当目标模式 r5 == 0x68
 *     （已改为 14-bit 的 idx2）时才跳 0x6390b3a6 置位，r5 == 0x69 保持原厂不置位；
 *  5) 所有位点在 variants[] 中保留旧版 v1.0.7 字节指纹，确保热升级/restore 均可干净回滚。
 * ========================================================================== */

#define RAW14P_AVCAM_PA_BASE    0x035C6000u
#define RAW14P_PA_OFFSET        0x60000000u
#define RAW14P_ORIL_MAGIC_0     0xEA00000Au
#define RAW14P_ORIL_MAGIC_1     0x4C49524Fu /* "ORIL" */
#define RAW14P_ORIL_VERSION     0x00000004u
#define RAW14P_ORIL_DATA_VA     0x64560700u
#define RAW14P_ORIL_DATA_SZ     0x000D7A20u

#define RAW14P_OBJ_VMA          0x6426B384u
#define RAW14P_OBJ_VPTR_EXPECT  0x64588E88u
#define RAW14P_SGC_IDX          2u
#define RAW14P_SGC_ENTRY_STRIDE 0x30u
#define RAW14P_SGC_COUNT_EXPECT 23u

#define RAW14P_SRC_REC_VMA      0x63E779A8u
#define RAW14P_SRC_ENOB_OFF     0x15u
#define RAW14P_SRC_U32_OFF      0x1Cu
#define RAW14P_ENOB_STOCK       0x0Cu
#define RAW14P_ENOB_PATCHED     0x0Eu
#define RAW14P_U32_PATCHED      0x000005E8u

/* 0x6390b26c 起 36 字节静音位点（现恒保持原厂，保留旧版变体以供 preflight 回滚） */
#define RAW14P_SILENT_VMA       0x6390B26Cu
#define RAW14P_SILENT_LEN       36u

/* 路径 B 主分支 0x6390b3d0..0x6390b3e8 (24 字节) */
#define RAW14P_PATHB_VMA        0x6390B3D0u
#define RAW14P_PATHB_LEN        24u

#define RAW14P_SITE_BYTES       40u
#define RAW14P_MAX_VARIANTS     3u
#define RAW14P_MAX_SITES        10u

typedef struct raw14p_site {
    uint32_t pa;
    uint8_t  len;
    uint8_t  variant_count;
    uint8_t  choice;                              /* 0 = 原厂字节, n = variants[n-1] */
    uint8_t  stock[RAW14P_SITE_BYTES];
    uint8_t  variants[RAW14P_MAX_VARIANTS][RAW14P_SITE_BYTES];
    const char *name;
} raw14p_site_t;

static bool     s_applied;
static uint32_t s_live_entry_pa;

#if defined(ZVP_HOST_TEST)
static zvp_raw14_phys_read_fn  s_test_rd = NULL;
static zvp_raw14_phys_write_fn s_test_wr = NULL;

void zvp_raw14_patch_set_test_ops(zvp_raw14_phys_read_fn rd, zvp_raw14_phys_write_fn wr)
{
    s_test_rd = rd;
    s_test_wr = wr;
    s_applied = false;
    s_live_entry_pa = 0u;
}

static int raw14p_phys_read(uint32_t pa, void *out_buf, size_t len)
{
    return s_test_rd ? s_test_rd(pa, out_buf, len) : -1;
}

static int raw14p_phys_write(uint32_t pa, const void *buf, size_t len)
{
    return s_test_wr ? s_test_wr(pa, buf, len) : -1;
}

#define raw14p_log(...) ((void)0)
#else
static int raw14p_phys_read(uint32_t pa, void *out_buf, size_t len)
{
    return zvp_hal_phys_read(pa, out_buf, len);
}

static int raw14p_phys_write(uint32_t pa, const void *buf, size_t len)
{
    return zvp_hal_phys_write(pa, buf, len);
}

#define raw14p_log(...) zvp_logf(__VA_ARGS__)
#endif

static uint32_t raw14p_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void raw14p_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static bool raw14p_verify_oril(void)
{
    uint8_t hdr[0xC0];
    if (raw14p_phys_read(RAW14P_AVCAM_PA_BASE, hdr, sizeof(hdr)) != 0) {
        return false;
    }
    return raw14p_rd32(hdr + 0x00u) == RAW14P_ORIL_MAGIC_0 &&
           raw14p_rd32(hdr + 0x04u) == RAW14P_ORIL_MAGIC_1 &&
           raw14p_rd32(hdr + 0x08u) == RAW14P_ORIL_VERSION &&
           raw14p_rd32(hdr + 0xB8u) == RAW14P_ORIL_DATA_VA &&
           raw14p_rd32(hdr + 0xBCu) == RAW14P_ORIL_DATA_SZ;
}

static bool raw14p_resolve_live_entry(void)
{
    uint8_t obj[0x440];
    if (raw14p_phys_read(RAW14P_OBJ_VMA - RAW14P_PA_OFFSET, obj, sizeof(obj)) != 0) {
        raw14p_log("[raw14patch] obj read failed");
        return false;
    }
    uint32_t vptr = raw14p_rd32(obj + 0x000u);
    uint32_t acc_ptr = raw14p_rd32(obj + 0x284u);
    if (vptr != RAW14P_OBJ_VPTR_EXPECT) {
        raw14p_log("[raw14patch] vptr mismatch 0x%08x != 0x%08x",
                   (unsigned)vptr, (unsigned)RAW14P_OBJ_VPTR_EXPECT);
        return false;
    }
    if (acc_ptr < 0x635C6000u || acc_ptr >= 0x646430ACu) {
        raw14p_log("[raw14patch] bad acc_ptr 0x%08x", (unsigned)acc_ptr);
        return false;
    }
    uint8_t acc[0x18];
    if (raw14p_phys_read(acc_ptr - RAW14P_PA_OFFSET, acc, sizeof(acc)) != 0) {
        raw14p_log("[raw14patch] acc read failed 0x%08x", (unsigned)acc_ptr);
        return false;
    }
    uint32_t count = raw14p_rd32(acc + 0x04u);
    uint32_t entries = raw14p_rd32(acc + 0x10u);
    if (count != RAW14P_SGC_COUNT_EXPECT ||
        entries < 0x635C6000u || entries >= 0x646430ACu) {
        raw14p_log("[raw14patch] bad accessor count=%u entries=0x%08x",
                   (unsigned)count, (unsigned)entries);
        return false;
    }
    s_live_entry_pa = (entries - RAW14P_PA_OFFSET) +
                      RAW14P_SGC_IDX * RAW14P_SGC_ENTRY_STRIDE;
    return true;
}

static const uint8_t *raw14p_wanted(const raw14p_site_t *s)
{
    return s->choice == 0u ? s->stock : s->variants[s->choice - 1u];
}

static bool raw14p_known(const raw14p_site_t *s, const uint8_t *buf)
{
    if (memcmp(buf, s->stock, s->len) == 0) {
        return true;
    }
    for (uint32_t i = 0u; i < s->variant_count; ++i) {
        if (memcmp(buf, s->variants[i], s->len) == 0) {
            return true;
        }
    }
    return false;
}

static int raw14p_write_verify(const raw14p_site_t *s, const uint8_t *want)
{
    uint8_t cur[RAW14P_SITE_BYTES];
    if (raw14p_phys_read(s->pa, cur, s->len) != 0) {
        return -1;
    }
    if (memcmp(cur, want, s->len) == 0) {
        return 0;
    }
    if (raw14p_phys_write(s->pa, want, s->len) != 0) {
        return -2;
    }
    if (raw14p_phys_read(s->pa, cur, s->len) != 0 ||
        memcmp(cur, want, s->len) != 0) {
        return -3;
    }
    return 0;
}

static void raw14p_fill_sites(raw14p_site_t sites[RAW14P_MAX_SITES],
                              const zvp_raw14_config_t *cfg,
                              bool mech_burst)
{
    memset(sites, 0, sizeof(raw14p_site_t) * RAW14P_MAX_SITES);
    uint32_t n = 0u;

    /* #0/#1: av-cam rodata 源记录 idx2 (0x68 机械连拍/包围) */
    sites[n].pa = RAW14P_SRC_REC_VMA + RAW14P_SRC_ENOB_OFF - RAW14P_PA_OFFSET;
    sites[n].len = 1u;
    sites[n].stock[0] = RAW14P_ENOB_STOCK;
    sites[n].variants[0][0] = RAW14P_ENOB_PATCHED;
    sites[n].variant_count = 1u;
    sites[n].choice = mech_burst ? 1u : 0u;
    sites[n].name = "src_idx2_enob";
    n++;

    sites[n].pa = RAW14P_SRC_REC_VMA + RAW14P_SRC_U32_OFF - RAW14P_PA_OFFSET;
    sites[n].len = 4u;
    raw14p_le32(sites[n].variants[0], RAW14P_U32_PATCHED);
    sites[n].variant_count = 1u;
    sites[n].choice = mech_burst ? 1u : 0u;
    sites[n].name = "src_idx2_u32";
    n++;

    /* #2/#3: 运行期 SGC 表项 idx2 */
    if (s_live_entry_pa != 0u) {
        sites[n].pa = s_live_entry_pa + 0x1Bu;
        sites[n].len = 1u;
        sites[n].stock[0] = RAW14P_ENOB_STOCK;
        sites[n].variants[0][0] = RAW14P_ENOB_PATCHED;
        sites[n].variant_count = 1u;
        sites[n].choice = mech_burst ? 1u : 0u;
        sites[n].name = "live_idx2_enob";
        n++;

        sites[n].pa = s_live_entry_pa + 0x28u;
        sites[n].len = 4u;
        raw14p_le32(sites[n].variants[0], RAW14P_U32_PATCHED);
        sites[n].variant_count = 1u;
        sites[n].choice = mech_burst ? 1u : 0u;
        sites[n].name = "live_idx2_u32";
        n++;
    }

    /* #4: 公共置位助手 0x6390b3a6，末尾 pop -> b 0x6390b374 */
    {
        static const uint8_t stock[8] = {
            0x01, 0x23,             /* movs r3,#1 */
            0xC4, 0xF8, 0xD0, 0x39, /* str.w r3,[r4,#0x9d0] */
            0x70, 0xBD              /* pop {r4,r5,r6,pc} */
        };
        static const uint8_t patched[8] = {
            0x01, 0x23,
            0xC4, 0xF8, 0xD0, 0x39,
            0xE2, 0xE7              /* b 0x6390b374 */
        };
        raw14p_site_t *s = &sites[n++];
        s->pa = 0x6390B3A6u - RAW14P_PA_OFFSET;
        s->len = 8u;
        memcpy(s->stock, stock, 8u);
        memcpy(s->variants[0], patched, 8u);
        s->variant_count = 1u;
        s->choice = mech_burst ? 1u : 0u;
        s->name = "flag_helper_3a6";
    }

    /* #5: 机械单拍置位 0x6390b348 -> NOP（12-bit 选项） */
    {
        static const uint8_t stock[4] = { 0xC4, 0xF8, 0xD0, 0x39 };
        static const uint8_t patched[4] = { 0x00, 0xBF, 0x00, 0xBF };
        raw14p_site_t *s = &sites[n++];
        s->pa = 0x6390B348u - RAW14P_PA_OFFSET;
        s->len = 4u;
        memcpy(s->stock, stock, 4u);
        memcpy(s->variants[0], patched, 4u);
        s->variant_count = 1u;
        s->choice = cfg->mech_single ? 0u : 1u;
        s->name = "mech_single_flag_348";
    }

    /* #6: 机械连拍/包围路径 A：直接写 0x68 后置位（不再复用单拍尾部） */
    {
        static const uint8_t stock[8] = {
            0x68, 0x23,             /* movs r3,#0x68 */
            0x02, 0xE0,             /* b 0x6390b370 */
            0x01, 0x23,             /* movs r3,#1 */
            0x00, 0xE0              /* b 0x6390b370 */
        };
        static const uint8_t patched[8] = {
            0x68, 0x23,             /* movs r3,#0x68 */
            0xC4, 0xF8, 0x04, 0x35, /* str.w r3,[r4,#0x504] */
            0x1B, 0xE0              /* b 0x6390b3a6 */
        };
        raw14p_site_t *s = &sites[n++];
        s->pa = 0x6390B366u - RAW14P_PA_OFFSET;
        s->len = 8u;
        memcpy(s->stock, stock, 8u);
        memcpy(s->variants[0], patched, 8u);
        s->variant_count = 1u;
        s->choice = mech_burst ? 1u : 0u;
        s->name = "burst_pathA_366";
    }

    /* #7: 路径 B 主分支 (0x6390b3d0..0x6390b3e8, 24B)：
     *     去掉 0x6390b3d0 处死代码 `cmp r5,r3; beq` (r3 必为 0x0b/0x35, r5 为 0x68/0x69)，
     *     仅当 r5 == 0x68（已改 14-bit 的 idx2）时跳 0x6390b3a6 置位，r5 == 0x69 保持原厂 12-bit。
     *     variants[1] 保留 v1.0.7 旧补丁指纹以便热升级回滚。 */
    {
        static const uint8_t stock[RAW14P_PATHB_LEN] = {
            0x9D, 0x42,             /* cmp r5,r3 */
            0x30, 0xD0,             /* beq.n 0x6390b436 */
            0x9F, 0xF6, 0x20, 0xFC, /* bl 0x637aac18 */
            0x29, 0x46,             /* mov r1,r5 */
            0x1F, 0xF0, 0x21, 0xF1, /* bl 0x63d2a620 */
            0x00, 0x28,             /* cmp r0,#0 */
            0x29, 0xD0,             /* beq.n 0x6390b436 */
            0x28, 0x46,             /* mov r0,r5 */
            0xC4, 0xF8, 0x04, 0x55  /* str.w r5,[r4,#0x504] */
        };
        static const uint8_t patched[RAW14P_PATHB_LEN] = {
            0x9F, 0xF6, 0x22, 0xFC, /* bl 0x637aac18 */
            0x29, 0x46,             /* mov r1,r5 */
            0x1F, 0xF0, 0x23, 0xF1, /* bl 0x63d2a620 */
            0x60, 0xB3,             /* cbz r0, 0x6390b436 */
            0x28, 0x46,             /* mov r0,r5 */
            0xC4, 0xF8, 0x04, 0x55, /* str.w r5,[r4,#0x504] */
            0x68, 0x2D,             /* cmp r5,#0x68 */
            0xDF, 0xD0,             /* beq.n 0x6390b3a6 */
            0x00, 0xBF              /* nop -> fallthrough to 0x6390b3e8 */
        };
        static const uint8_t legacy_v107[RAW14P_PATHB_LEN] = {
            0x9D, 0x42, 0x30, 0xD0,
            0x9F, 0xF6, 0x20, 0xFC,
            0x29, 0x46,
            0x1F, 0xF0, 0x21, 0xF1,
            0x00, 0x28, 0x29, 0xD0,
            0xC4, 0xF8, 0x04, 0x55,
            0xDE, 0xE7
        };
        raw14p_site_t *s = &sites[n++];
        s->pa = RAW14P_PATHB_VMA - RAW14P_PA_OFFSET;
        s->len = RAW14P_PATHB_LEN;
        memcpy(s->stock, stock, RAW14P_PATHB_LEN);
        memcpy(s->variants[0], patched, RAW14P_PATHB_LEN);
        memcpy(s->variants[1], legacy_v107, RAW14P_PATHB_LEN);
        s->variant_count = 2u;
        s->choice = mech_burst ? 1u : 0u;
        s->name = "burst_pathB_3d0";
    }

    /* #8: 路径 B 前置分支 (0x6390b3c6)：Issue #116 修复后恒保持原厂 `bne.n 0x6390b436`，
     *     仅保留 v1.0.7 旧补丁 `0xEE 0xE7` 作为已知变体以便自动还原。 */
    {
        static const uint8_t stock[2] = { 0x36, 0xD1 };
        static const uint8_t legacy_v107[2] = { 0xEE, 0xE7 };
        raw14p_site_t *s = &sites[n++];
        s->pa = 0x6390B3C6u - RAW14P_PA_OFFSET;
        s->len = 2u;
        memcpy(s->stock, stock, 2u);
        memcpy(s->variants[0], legacy_v107, 2u);
        s->variant_count = 1u;
        s->choice = 0u;
        s->name = "burst_pathB_pre_3c6";
    }

    /* #9: 静音 0x44/0x4e 位点 (0x6390b26c)：
     *     IMX284 电子快门 SGC idx3/idx10 原厂为 12-bit 读出，严禁仅改 [state+0x9d0]=1；
     *     本位点恒保持原厂字节 (choice=0)，仅保留旧版 3 种变体用于安全回滚。 */
    {
        static const uint8_t stock[RAW14P_SILENT_LEN] = {
            0x01, 0x9B,
            0xC4, 0xF8, 0x04, 0x35,
            0x09, 0x4B,
            0xEB, 0x58,
            0x93, 0xF8, 0x86, 0x30,
            0x0B, 0xB1,
            0xC4, 0xF8, 0x04, 0x35,
            0xD4, 0xF8, 0x04, 0x05,
            0xC4, 0xF7, 0x14, 0xFB,
            0xC4, 0xF8, 0x88, 0x07,
            0x3E, 0xBD,
            0x00, 0xBF
        };
        static const uint8_t legacy_both[RAW14P_SILENT_LEN] = {
            0x01, 0x9B,
            0xC4, 0xF8, 0x04, 0x35,
            0x44, 0x2B,
            0x01, 0xD0,
            0x4E, 0x2B,
            0x02, 0xD1,
            0x01, 0x23,
            0xC4, 0xF8, 0xD0, 0x39,
            0xD4, 0xF8, 0x04, 0x05,
            0xC4, 0xF7, 0x14, 0xFB,
            0xC4, 0xF8, 0x88, 0x07,
            0x3E, 0xBD,
            0x00, 0xBF
        };
        raw14p_site_t *s = &sites[n++];
        s->pa = RAW14P_SILENT_VMA - RAW14P_PA_OFFSET;
        s->len = RAW14P_SILENT_LEN;
        memcpy(s->stock, stock, RAW14P_SILENT_LEN);
        memcpy(s->variants[0], legacy_both, RAW14P_SILENT_LEN);

        memcpy(s->variants[1], legacy_both, RAW14P_SILENT_LEN);
        s->variants[1][12] = 0x02u;
        s->variants[1][13] = 0xE0u;

        memcpy(s->variants[2], legacy_both, RAW14P_SILENT_LEN);
        s->variants[2][8] = 0x00u;
        s->variants[2][9] = 0xE0u;

        s->variant_count = 3u;
        s->choice = 0u;
        s->name = "silent_hook_26c";
    }
}

void zvp_raw14_patch_defaults(zvp_raw14_config_t *cfg)
{
    if (!cfg) return;
    cfg->enabled = 0u;        /* 默认关闭（纯原厂零写入），避免 Issue #116 偏色/光晕误伤 */
    cfg->mech_single = 1u;
    cfg->mech_burst = 1u;
    cfg->mech_bracket = 1u;
    cfg->silent_single = 0u;  /* 静音快门硬件固定 12-bit */
    cfg->silent_burst = 0u;
    cfg->silent_bracket = 0u;
}

void zvp_raw14_patch_sanitize(zvp_raw14_config_t *cfg)
{
    if (!cfg) return;
    cfg->enabled      = cfg->enabled ? 1u : 0u;
    cfg->mech_single  = cfg->mech_single ? 1u : 0u;
    cfg->mech_burst   = cfg->mech_burst ? 1u : 0u;
    cfg->mech_bracket = cfg->mech_bracket ? 1u : 0u;
    /* 静音快门 SGC idx3/idx10 固定 12-bit 读出，强制锁定为 0 */
    cfg->silent_single  = 0u;
    cfg->silent_burst   = 0u;
    cfg->silent_bracket = 0u;
}

bool zvp_raw14_patch_apply(const zvp_raw14_config_t *cfg)
{
    zvp_raw14_config_t use;
    if (cfg) {
        use = *cfg;
    } else {
        zvp_raw14_patch_defaults(&use);
    }
    zvp_raw14_patch_sanitize(&use);

    if (!use.enabled) {
        return zvp_raw14_patch_restore();
    }

    s_applied = false;
    s_live_entry_pa = 0u;

    if (!raw14p_verify_oril()) {
        raw14p_log("[raw14patch] ORIL v4 header mismatch, aborted");
        return false;
    }
    if (!raw14p_resolve_live_entry()) {
        raw14p_log("[raw14patch] resolve live SGC entry failed, aborted");
        return false;
    }

    bool mech_burst = (use.mech_burst != 0u) || (use.mech_bracket != 0u);

    raw14p_site_t sites[RAW14P_MAX_SITES];
    raw14p_fill_sites(sites, &use, mech_burst);

    uint8_t prior[RAW14P_MAX_SITES][RAW14P_SITE_BYTES];
    memset(prior, 0, sizeof(prior));
    for (uint32_t i = 0u; i < RAW14P_MAX_SITES; ++i) {
        if (sites[i].pa == 0u || sites[i].len == 0u) {
            raw14p_log("[raw14patch] site #%u empty, aborted", (unsigned)i);
            return false;
        }
        if (raw14p_phys_read(sites[i].pa, prior[i], sites[i].len) != 0) {
            raw14p_log("[raw14patch] preflight read failed #%u %s", (unsigned)i, sites[i].name);
            return false;
        }
        if (!raw14p_known(&sites[i], prior[i])) {
            raw14p_log("[raw14patch] preflight mismatch #%u %s pa=0x%08x cur=%02x%02x%02x%02x",
                       (unsigned)i, sites[i].name, (unsigned)sites[i].pa,
                       (unsigned)prior[i][0], (unsigned)prior[i][1],
                       (unsigned)prior[i][2], (unsigned)prior[i][3]);
            return false;
        }
    }

    for (uint32_t i = 0u; i < RAW14P_MAX_SITES; ++i) {
        const uint8_t *want = raw14p_wanted(&sites[i]);
        int rc = raw14p_write_verify(&sites[i], want);
        if (rc != 0) {
            raw14p_log("[raw14patch] write failed #%u %s pa=0x%08x rc=%d, rolling back",
                       (unsigned)i, sites[i].name, (unsigned)sites[i].pa, rc);
            for (uint32_t k = 0u; k < i; ++k) {
                (void)raw14p_phys_write(sites[k].pa, prior[k], sites[k].len);
            }
            return false;
        }
    }

    s_applied = true;
    raw14p_log("[raw14patch] applied mech S/B/F=%u/%u/%u silent=12b-stock "
               "(idx2=%d pathB=%d helper=%d)",
               (unsigned)use.mech_single, (unsigned)use.mech_burst, (unsigned)use.mech_bracket,
               mech_burst ? 1 : 0, mech_burst ? 1 : 0, mech_burst ? 1 : 0);
    return true;
}

bool zvp_raw14_patch_restore(void)
{
    zvp_raw14_config_t all12;
    memset(&all12, 0, sizeof(all12));
    all12.mech_single = 1u; /* 保持机械单拍原厂 14-bit，避免 restore 误写 12-bit */
    s_applied = false;
    s_live_entry_pa = 0u;
    if (!raw14p_verify_oril() || !raw14p_resolve_live_entry()) {
        return false;
    }
    raw14p_site_t sites[RAW14P_MAX_SITES];
    raw14p_fill_sites(sites, &all12, false);
    bool ok = true;
    for (uint32_t i = 0u; i < RAW14P_MAX_SITES; ++i) {
        if (raw14p_write_verify(&sites[i], sites[i].stock) != 0) {
            raw14p_log("[raw14patch] restore failed #%u %s", (unsigned)i, sites[i].name);
            ok = false;
        }
    }
    raw14p_log("[raw14patch] restore %s", ok ? "ok" : "partial");
    return ok;
}

bool zvp_raw14_patch_is_applied(void)
{
    return s_applied;
}
