/*
 * ZV-E10 净室自研色彩管道 LIRO ARMv7-A Thumb-2 Hook。
 *
 * 设计约束：
 *  1. 严格 freestanding（零 libc / libm 符号依赖，禁止 memset/memcpy 外部调用）。
 *  2. 运行于 av-cam 进程内 RTOS 任务上下文，严禁系统调用/堆分配/锁等待。
 *  3. 通过 0x64720000 的无锁 Ping-Pong SHM 获取当前参数槽。
 */

#include <stdint.h>
#include "zvp_color_shm.h"

typedef void (*zvp_cc_slot_fn_t)(void *param1, void *param2);

static inline void zvp_dmb(void)
{
    __asm__ volatile("dmb" ::: "memory");
}

static inline zvp_color_shm_t *zvp_shm_ptr(void)
{
    return (zvp_color_shm_t *)(uintptr_t)ZVP_COLOR_SHM_VMA;
}

static inline int16_t zvp_clamp_i16(int32_t v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return (int16_t)v;
}

static inline int16_t zvp_clamp_range(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) {
        return (int16_t)lo;
    }
    if (v > hi) {
        return (int16_t)hi;
    }
    return (int16_t)v;
}

/* 与 ARM Thumb-2 asr #8 等价的向负无穷取整有符号右移（规避 C 实现差异） */
static inline int32_t zvp_asr8(int32_t v)
{
    return (v >= 0) ? (v >> 8) : -(((-v) + 255) >> 8);
}

/*
 * 同步 EC_Gamma 72 项指针目录 (0x645F5C28)：
 *  - GAMMA96 激活时，将所有非空原厂槽位无锁切换到 active bank 的 sub0/sub1 记录；
 *  - BYPASS 或 GAMMA96 关闭时，原子恢复原厂 72 项指针。
 */
void zvp_color_sync_ec_dir(void)
{
    zvp_color_shm_t *shm = zvp_shm_ptr();
    volatile uint32_t *ec_dir = (volatile uint32_t *)(uintptr_t)ZVP_COLOR_EC_DIR_VA;
    uint32_t active;
    const zvp_color_bank_t *bank;
    uint32_t want;
    uint32_t i;

    if (shm->magic != ZVP_COLOR_MAGIC) {
        return;
    }

    active = shm->active_bank & 1U;
    bank = &shm->banks[active];

    if (shm->mode == ZVP_COLOR_MODE_ACTIVE && (bank->ch_mask & ZVP_COLOR_CH_GAMMA96) != 0U) {
        want = active + 1U;
    } else {
        want = 0U;
    }

    if (shm->ec_dir_redirected == want) {
        return;
    }

    zvp_dmb();
    if (want == 0U) {
        for (i = 0U; i < ZVP_COLOR_EC_DIR_CNT; ++i) {
            ec_dir[i] = shm->orig_ec_dir[i];
        }
    } else {
        uint32_t rec0 = (uint32_t)(uintptr_t)&bank->ec_rec_sub0;
        uint32_t rec1 = (uint32_t)(uintptr_t)&bank->ec_rec_sub1;
        for (i = 0U; i < ZVP_COLOR_EC_DIR_CNT; ++i) {
            if (shm->orig_ec_dir[i] != 0U) {
                ec_dir[i] = ((i & 1U) != 0U) ? rec1 : rec0;
            }
        }
    }
    zvp_dmb();

    shm->ec_dir_redirected = want;
    shm->ec_sync_count += 1U;
}

static void zvp_sync_aux_matrix(void *param2, const int16_t *mat)
{
    uint32_t i;

    if (param2 == (void *)0) {
        return;
    }

    {
        void *p58 = *(void **)((uint8_t *)param2 + 0x58U);
        if (p58 != (void *)0) {
            uint8_t *aux = *(uint8_t **)p58;
            if (aux != (uint8_t *)0) {
                volatile int16_t *dst_aux = (volatile int16_t *)(aux + 0xAEU);
                for (i = 0U; i < 9U; ++i) {
                    dst_aux[i] = mat[i];
                }
            }
        }
    }
}

static uint32_t zvp_mat_eq9(const int16_t *a, const volatile int16_t *b)
{
    uint32_t i;
    for (i = 0U; i < 9U; ++i) {
        if (a[i] != b[i]) {
            return 0U;
        }
    }
    return 1U;
}

static uint32_t zvp_coef_eq8(const volatile int16_t *a, const volatile int16_t *b)
{
    uint32_t i;
    for (i = 0U; i < 8U; ++i) {
        if (a[i] != b[i]) {
            return 0U;
        }
    }
    return 1U;
}

static zvp_color_mat_cache_t *zvp_mat_cache_slot(zvp_color_shm_t *shm, uint32_t idx)
{
    if (idx < ZVP_COLOR_MAT_CACHE_CNT) {
        return &shm->mat_cache[idx];
    }
    return &shm->mat_cache_ext[idx - ZVP_COLOR_MAT_CACHE_CNT];
}

#define ZVP_COLOR_FW_VA_START 0x635C6000U
#define ZVP_COLOR_FW_VA_END   0x646430ACU

static uint32_t zvp_is_shm_va(uint32_t va)
{
    return (va >= ZVP_COLOR_SHM_VMA && va < (ZVP_COLOR_SHM_VMA + ZVP_COLOR_SHM_SIZE)) ? 1U : 0U;
}

static uint32_t zvp_is_valid_stock_lut_va(uint32_t va)
{
    if (va < ZVP_COLOR_FW_VA_START || va > (ZVP_COLOR_FW_VA_END - 1620U)) {
        return 0U;
    }
    if ((va & 3U) != 0U) {
        return 0U;
    }
    return 1U;
}

static uint32_t zvp_is_zero_lut_va(const zvp_color_shm_t *shm, uint32_t va)
{
    uint32_t zero_va = (uint32_t)(uintptr_t)&shm->zero_lut3d_hw[0];
    return (va == zero_va) ? 1U : 0U;
}

static void zvp_write_zero_lut3d(zvp_color_shm_t *shm, uint8_t *coord_out)
{
    *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_ENABLE) = 1U;
    *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_Y) = 0x20U;
    *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_C) = 0x20U;
    *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_MODE_FLAG) = 1U;
    *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BYPASS_HI) = 0U;
    *(volatile uint32_t *)(coord_out + ZVP_CC_OFF_LUT_PTR) = (uint32_t)(uintptr_t)&shm->zero_lut3d_hw[0];
    *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG) = 1U;
}

static void zvp_clear_coord_lut_slot(zvp_color_shm_t *shm, uint32_t idx)
{
    uint32_t j;
    shm->coord_lut_gen[idx] = 0U;
    shm->coord_stock_lut_ptr[idx] = 0U;
    shm->coord_lut_refresh[idx] = 0U;
    shm->coord_lut_dirty[idx] = 0U;
    shm->coord_lut_pad[idx] = 0U;
    shm->coord_coef_dirty[idx] = 0U;
    for (j = 0U; j < 5U; ++j) {
        shm->coord_stock_lut_bytes[idx][j] = 0U;
    }
    for (j = 0U; j < 8U; ++j) {
        shm->coord_stock_coef8[idx][j] = 0;
        shm->coord_post_coef8[idx][j] = 0;
    }
}

static uint32_t zvp_find_mat_cache_idx(zvp_color_shm_t *shm,
                                       uint32_t coord_va,
                                       uint32_t create)
{
    uint32_t i;
    uint32_t empty_idx = ZVP_COLOR_MAT_CACHE_TOTAL_CNT;

    for (i = 0U; i < ZVP_COLOR_MAT_CACHE_TOTAL_CNT; ++i) {
        zvp_color_mat_cache_t *c = zvp_mat_cache_slot(shm, i);
        if (c->valid != 0U) {
            if (c->coord_va == coord_va) {
                if (create != 0U) {
                    shm->mat_cache_lru[i] = ++shm->mat_cache_clock;
                }
                return i;
            }
        } else if (empty_idx == ZVP_COLOR_MAT_CACHE_TOTAL_CNT) {
            empty_idx = i;
        }
    }

    if (create == 0U) {
        return ZVP_COLOR_MAT_CACHE_TOTAL_CNT;
    }

    if (empty_idx < ZVP_COLOR_MAT_CACHE_TOTAL_CNT) {
        shm->mat_cache_lru[empty_idx] = ++shm->mat_cache_clock;
        zvp_clear_coord_lut_slot(shm, empty_idx);
        return empty_idx;
    }

    /* 全满时按最久未用 (LRU) 淘汰，并避开当前主 LiveView 实例防止双缓冲互相踩踏 */
    uint32_t victim_idx = 0U;
    uint32_t victim_set = 0U;
    uint32_t min_lru = 0U;
    for (i = 0U; i < ZVP_COLOR_MAT_CACHE_TOTAL_CNT; ++i) {
        zvp_color_mat_cache_t *c = zvp_mat_cache_slot(shm, i);
        if (shm->diag_inited != 0U && c->coord_va == shm->diag_prev_coord_va) {
            continue;
        }
        uint32_t lru = shm->mat_cache_lru[i];
        if (victim_set == 0U || (int32_t)(lru - min_lru) < 0) {
            victim_idx = i;
            min_lru = lru;
            victim_set = 1U;
        }
    }
    shm->mat_cache_lru[victim_idx] = ++shm->mat_cache_clock;
    {
        zvp_color_mat_cache_t *victim = zvp_mat_cache_slot(shm, victim_idx);
        victim->valid = 0U;
    }
    zvp_clear_coord_lut_slot(shm, victim_idx);
    return victim_idx;
}

static void zvp_restore_coord_lut_stock(zvp_color_shm_t *shm,
                                        uint8_t *coord_out,
                                        uint32_t slot_idx)
{
    uint32_t cur_ptr = *(const volatile uint32_t *)(coord_out + ZVP_CC_OFF_LUT_PTR);
    uint8_t cur_wf = *(const volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG);
    uint32_t cur_is_shm = zvp_is_shm_va(cur_ptr);
    uint32_t is_dirty = (slot_idx < ZVP_COLOR_MAT_CACHE_TOTAL_CNT && shm->coord_lut_dirty[slot_idx] != 0U) ? 1U : 0U;

    /* 1) 若 orig_fn 本帧主动发起了合法非 SHM 原厂 3D LUT DMA（含动态 DRAM 表），放行并确认 SRAM 已恢复原厂 */
    if (cur_ptr != 0U && cur_is_shm == 0U && (cur_ptr & 3U) == 0U &&
        cur_ptr != 0x786D6320U && cur_wf != 0U) {
        shm->hw_lut3d_dirty = 0U;
        shm->hw_lut3d_flush_left = 0U;
        shm->hw_lut3d_bypass_tries = 0U;
        shm->hw_lut3d_stock_nudges = 0U;
        if (slot_idx < ZVP_COLOR_MAT_CACHE_TOTAL_CNT) {
            shm->coord_lut_dirty[slot_idx] = 0U;
            shm->coord_lut_gen[slot_idx] = 0U;
            shm->coord_lut_refresh[slot_idx] = 0U;
        }
        zvp_dmb();
        return;
    }

    /* 2) 稳态无脏快速退出 */
    if (cur_is_shm == 0U && is_dirty == 0U &&
        shm->hw_lut3d_dirty == 0U && shm->hw_lut3d_flush_left == 0U) {
        return;
    }

    /* 3) 执行中的 3 帧零偏移恒等 3D LUT SRAM 冲洗 */
    if (shm->hw_lut3d_flush_left > 0U) {
        zvp_write_zero_lut3d(shm, coord_out);
        shm->hw_lut3d_flush_left -= 1U;
        if (shm->hw_lut3d_flush_left == 0U) {
            shm->hw_lut3d_dirty = 0U;
            shm->hw_lut3d_bypass_tries = 0U;
            shm->hw_lut3d_stock_nudges = 0U;
        }
        if (slot_idx < ZVP_COLOR_MAT_CACHE_TOTAL_CNT) {
            shm->coord_lut_dirty[slot_idx] = 0U;
            shm->coord_lut_gen[slot_idx] = 0U;
            shm->coord_lut_refresh[slot_idx] = 0U;
        }
        zvp_dmb();
        return;
    }

    /* 4) 槽位首次离开 ACTIVE 或零表冲洗结束后的 SHM 指针安全清理 */
    if (cur_is_shm != 0U || is_dirty != 0U) {
        if (cur_is_shm != 0U) {
            uint32_t st_ptr = (slot_idx < ZVP_COLOR_MAT_CACHE_TOTAL_CNT) ? shm->coord_stock_lut_ptr[slot_idx] : 0U;
            if (zvp_is_valid_stock_lut_va(st_ptr) == 0U) {
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_ENABLE) = 0U;
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_Y) = 0U;
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_C) = 0U;
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_MODE_FLAG) = 0U;
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BYPASS_HI) = 0U;
                *(volatile uint32_t *)(coord_out + ZVP_CC_OFF_LUT_PTR) = 0U;
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG) = 0U;
                if (shm->hw_lut3d_dirty != 0U) {
                    shm->hw_lut3d_bypass_tries += 1U;
                }
            } else {
                uint8_t st_en = shm->coord_stock_lut_bytes[slot_idx][0];
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_ENABLE) = st_en;
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_Y) = shm->coord_stock_lut_bytes[slot_idx][1];
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_C) = shm->coord_stock_lut_bytes[slot_idx][2];
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_MODE_FLAG) = shm->coord_stock_lut_bytes[slot_idx][3];
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BYPASS_HI) = shm->coord_stock_lut_bytes[slot_idx][4];
                *(volatile uint32_t *)(coord_out + ZVP_CC_OFF_LUT_PTR) = st_ptr;
                *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG) = (st_en != 0U) ? 1U : 0U;
                if (st_en != 0U) {
                    shm->hw_lut3d_dirty = 0U;
                    shm->hw_lut3d_bypass_tries = 0U;
                    shm->hw_lut3d_stock_nudges = 0U;
                } else if (shm->hw_lut3d_dirty != 0U) {
                    shm->hw_lut3d_bypass_tries += 1U;
                }
            }
        } else if (cur_ptr == 0U) {
            /* orig_fn 在 BYPASS 下将 LUT_PTR 归零但可能保留上次的 en/by/bc，一并清净 */
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_ENABLE) = 0U;
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_Y) = 0U;
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_C) = 0U;
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_MODE_FLAG) = 0U;
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BYPASS_HI) = 0U;
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG) = 0U;
            if (shm->hw_lut3d_dirty != 0U) {
                shm->hw_lut3d_bypass_tries += 1U;
            }
        }
    } else if (shm->hw_lut3d_dirty != 0U) {
        /* 5) Issue #80 兜底冲洗：跨过首帧还原但原厂未重算 DMA（如 state==0 仍开启 LUT_ENABLE=1/PTR=0），
         *    主动触发 3 帧全零恒等 3D LUT DMA 冲洗 BIONZ X SRAM，彻底杜绝上一个强滤镜残留。 */
        zvp_write_zero_lut3d(shm, coord_out);
        shm->hw_lut3d_flush_left = 2U;
    }

    if (slot_idx < ZVP_COLOR_MAT_CACHE_TOTAL_CNT) {
        shm->coord_lut_dirty[slot_idx] = 0U;
        shm->coord_lut_gen[slot_idx] = 0U;
        shm->coord_lut_refresh[slot_idx] = 0U;
        shm->coord_lut_pad[slot_idx] = 0U;
    }
    zvp_dmb();
}

static uint32_t zvp_read_uc_sram(const void *param1)
{
    uint32_t p1 = (uint32_t)(uintptr_t)param1;
    if (p1 < 0x01000000U || p1 >= 0xC0000000U || (p1 & 3U) != 0U || zvp_is_shm_va(p1) != 0U) {
        return 0xFFU;
    }
    const uint8_t *p0 = *(const uint8_t *const *)param1;
    uint32_t p0_va = (uint32_t)(uintptr_t)p0;
    if (p0_va < 0x01000000U || p0_va >= 0xC0000000U || zvp_is_shm_va(p0_va) != 0U) {
        return 0xFFU;
    }
    uint8_t s = *(const volatile uint8_t *)(p0 + 0x256U);
    return (s < 4U) ? (uint32_t)s : 0xFFU;
}

static uint32_t zvp_is_transition_live_idx(uint32_t orig_idx)
{
    /* av-cam.bin 0x63b19b2c 分派：
     *  - B[1] (idx=10 -> 0x63b19bf8) 永不调用 CC_Conv4，仅清零 coord_out；
     *  - B[2] (idx=0  -> 0x63b19c02) 条件跳过 CC_Conv4（唤醒/拍后过渡期可连续跑数十帧）。 */
    return (orig_idx == 10U || orig_idx == 0U) ? 1U : 0U;
}

typedef struct zvp_pre_state {
    uint8_t valid;
    uint8_t pre_lut_en;
    uint8_t mat_restored;
    uint8_t is_new_coord;
    uint32_t pre_lut_ptr;
    uint32_t coord_va;
    int16_t pre_mat[9];
} zvp_pre_state_t;

enum {
    ZVP_DIAG_EV_INIT       = (1U << 0),
    ZVP_DIAG_EV_CAP        = (1U << 1),
    ZVP_DIAG_EV_GEN_CHG    = (1U << 2),
    ZVP_DIAG_EV_SLOT_CHG   = (1U << 3),
    ZVP_DIAG_EV_NEW_COORD  = (1U << 4),
    ZVP_DIAG_EV_PTR_ZERO   = (1U << 5),
    ZVP_DIAG_EV_EN_DROP    = (1U << 6),
    ZVP_DIAG_EV_TRANS_EXIT = (1U << 7)
};

static void zvp_cc_pre(void *param2, uint32_t is_capture, uint32_t orig_idx, zvp_pre_state_t *pre)
{
    zvp_color_shm_t *shm = zvp_shm_ptr();
    uint8_t *coord_out;
    uint32_t coord_va;
    uint32_t slot_idx;
    zvp_color_mat_cache_t *cache;
    volatile int16_t *dst_cc;
    volatile int16_t *dst_coef;
    uint32_t i;
    uint32_t active;
    uint32_t want_lut3d;

    pre->valid = 0U;
    pre->pre_lut_en = 0U;
    pre->mat_restored = 0U;
    pre->is_new_coord = 0U;
    pre->pre_lut_ptr = 0U;
    pre->coord_va = 0U;

    if (shm->magic != ZVP_COLOR_MAGIC || param2 == (void *)0) {
        return;
    }

    coord_out = *(uint8_t **)((uint8_t *)param2 + 0x64U);
    if (coord_out == (uint8_t *)0) {
        return;
    }

    coord_va = (uint32_t)(uintptr_t)coord_out;
    pre->valid = 1U;
    pre->coord_va = coord_va;
    pre->pre_lut_en = *(const volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_ENABLE);
    pre->pre_lut_ptr = *(const volatile uint32_t *)(coord_out + ZVP_CC_OFF_LUT_PTR);

    dst_cc = (volatile int16_t *)(coord_out + ZVP_CC_OFF_MAT3X3);
    slot_idx = zvp_find_mat_cache_idx(shm, coord_va, 0U);
    if (slot_idx >= ZVP_COLOR_MAT_CACHE_TOTAL_CNT) {
        pre->is_new_coord = 1U;
    } else {
        cache = zvp_mat_cache_slot(shm, slot_idx);
        if (cache->valid >= 2U && zvp_mat_eq9(cache->post_mat, dst_cc) != 0U) {
            /* 还原原厂矩阵，避免 orig_fn 条件跳过写盘时发生 M^N 连乘或 BYPASS/切换通道后残留 */
            for (i = 0U; i < 9U; ++i) {
                dst_cc[i] = cache->stock_mat[i];
            }
            zvp_sync_aux_matrix(param2, cache->stock_mat);
            zvp_dmb();
            pre->mat_restored = 1U;
            if (shm->mode != ZVP_COLOR_MODE_ACTIVE) {
                cache->valid = 1U;
            }
        }
        if (shm->coord_coef_dirty[slot_idx] != 0U) {
            dst_coef = (volatile int16_t *)(coord_out + ZVP_CC_OFF_COEF8);
            if (zvp_coef_eq8(shm->coord_post_coef8[slot_idx], dst_coef) != 0U) {
                for (i = 0U; i < 8U; ++i) {
                    dst_coef[i] = shm->coord_stock_coef8[slot_idx][i];
                }
                zvp_dmb();
            }
            if (shm->mode != ZVP_COLOR_MODE_ACTIVE) {
                shm->coord_coef_dirty[slot_idx] = 0U;
            }
        }
        if (shm->coord_lut_dirty[slot_idx] != 0U &&
            is_capture == 0U &&
            shm->mode == ZVP_COLOR_MODE_ACTIVE) {
            /* 清除上一帧由插件置位的 LUT_WRITE_FLAG，防止 orig_fn 条件跳过写盘时自激回环导致每帧 DMA 风暴 */
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG) = 0U;
            zvp_dmb();
        }
    }

    for (i = 0U; i < 9U; ++i) {
        pre->pre_mat[i] = dst_cc[i];
    }

    active = shm->active_bank & 1U;
    want_lut3d = (shm->mode == ZVP_COLOR_MODE_ACTIVE &&
                  (shm->banks[active].ch_mask & ZVP_COLOR_CH_LUT3D) != 0U) ? 1U : 0U;

    /* 若 SRAM 曾被插件 3D LUT 写入且此刻退回 BYPASS/非LUT3D，安全尝试一次唤醒原厂 LiveView 重算 3D LUT */
    if (want_lut3d == 0U && shm->hw_lut3d_dirty != 0U &&
        shm->hw_lut3d_flush_left == 0U && shm->hw_lut3d_stock_nudges == 0U &&
        is_capture == 0U && orig_idx != 10U) {
        uint32_t lut_st_va = *(const volatile uint32_t *)((const uint8_t *)param2 + 0x68U);
        if (lut_st_va >= 0x01000000U && (lut_st_va & 3U) == 0U &&
            zvp_is_shm_va(lut_st_va) == 0U &&
            !(lut_st_va >= ZVP_COLOR_FW_VA_START && lut_st_va < 0x645E0000U)) {
            uint32_t lut_buf_va = *(const volatile uint32_t *)(uintptr_t)(lut_st_va + 0x6B8U);
            if (lut_buf_va >= 0x01000000U && (lut_buf_va & 3U) == 0U &&
                *(const volatile uint8_t *)(uintptr_t)(lut_st_va + 0x27U) == 0U) {
                *(volatile uint8_t *)(uintptr_t)(lut_st_va + 0x27U) = 1U;
                zvp_dmb();
                shm->hw_lut3d_stock_nudges = 1U;
            }
        }
    }
}

static void zvp_apply_matrix(uint8_t *coord_out, void *param2,
                             const zvp_color_bank_t *bank, uint32_t is_capture,
                             int16_t out_mat[9])
{
    const int16_t *src = is_capture ? bank->photo_mat3x3 : bank->live_mat3x3;
    volatile int16_t *dst_cc = (volatile int16_t *)(coord_out + ZVP_CC_OFF_MAT3X3);
    int16_t final_mat[9];
    uint32_t i;

    if ((bank->flags & ZVP_COLOR_FLAG_MATRIX_MUL) != 0U) {
        int16_t stock_mat[9];
        uint32_t r, c, k;
        for (i = 0U; i < 9U; ++i) {
            stock_mat[i] = dst_cc[i];
        }
        /* Q10 矩阵乘：C = src * stock_mat */
        for (r = 0U; r < 3U; ++r) {
            for (c = 0U; c < 3U; ++c) {
                int32_t sum = 0;
                for (k = 0U; k < 3U; ++k) {
                    sum += (int32_t)src[r * 3U + k] * (int32_t)stock_mat[k * 3U + c];
                }
                final_mat[r * 3U + c] = zvp_clamp_i16((sum + 512) >> 10);
            }
        }
    } else {
        for (i = 0U; i < 9U; ++i) {
            final_mat[i] = src[i];
        }
    }

    for (i = 0U; i < 9U; ++i) {
        dst_cc[i] = final_mat[i];
        if (out_mat != (int16_t *)0) {
            out_mat[i] = final_mat[i];
        }
    }

    /* 同步镜像到 aux + 0xAE（参见 CC_3x3Matrix 0x63B01E48..0x63B01E76） */
    zvp_sync_aux_matrix(param2, final_mat);
}

typedef void (*zvp_chroma_corr_fn_t)(int16_t corr[8], const void *param1);

/*
 * 24-Coef 动态色度补偿：
 *  读取 coord_out(+0x46..+0x4E) 实时色温平面插值权重与 0x63B024B5 查询的矢量偏移，
 *  按原厂 0x63B0083D 线性插值公式计算相对于 6500K 标定基准的色度增量并叠加到 src_coef。
 */
static uint32_t zvp_compute_dyn_coef8(const void *param1, const uint8_t *coord_out,
                                      const zvp_color_bank_t *bank, const int16_t src_coef[8],
                                      zvp_color_shm_t *shm, int16_t out_coef[8])
{
    const volatile uint32_t *fn_word =
        (const volatile uint32_t *)(uintptr_t)(ZVP_COLOR_CHROMA_CORR_FN_VA & ~1U);
    uint16_t r1;
    uint16_t w0;
    uint16_t w1;
    uint16_t w2;
    uint16_t blend;
    int16_t corr[8];
    uint32_t i;

    if (param1 == (const void *)0 || *fn_word != ZVP_COLOR_CHROMA_CORR_PROLOGUE) {
        for (i = 0U; i < 8U; ++i) {
            out_coef[i] = src_coef[i];
        }
        return 0U;
    }

    r1 = *(const volatile uint16_t *)(coord_out + ZVP_CC_OFF_CHROMA_R1);
    w0 = *(const volatile uint16_t *)(coord_out + ZVP_CC_OFF_CHROMA_W0);
    w1 = *(const volatile uint16_t *)(coord_out + ZVP_CC_OFF_CHROMA_W1);
    w2 = *(const volatile uint16_t *)(coord_out + ZVP_CC_OFF_CHROMA_W2);
    blend = *(const volatile uint16_t *)(coord_out + ZVP_CC_OFF_CHROMA_BLEND);

    shm->sampled_chroma_weights[0] = r1;
    shm->sampled_chroma_weights[1] = w0;
    shm->sampled_chroma_weights[2] = w1;
    shm->sampled_chroma_weights[3] = w2;
    shm->sampled_chroma_weights[4] = blend;

    if (r1 > 1024U || blend > 256U || ((uint32_t)w1 + (uint32_t)w2) > 256U) {
        for (i = 0U; i < 8U; ++i) {
            out_coef[i] = src_coef[i];
        }
        return 0U;
    }

    for (i = 0U; i < 8U; ++i) {
        corr[i] = 0;
    }

    ((zvp_chroma_corr_fn_t)(uintptr_t)ZVP_COLOR_CHROMA_CORR_FN_VA)(corr, param1);

    for (i = 0U; i < 8U; ++i) {
        int32_t d1 = (int32_t)bank->dyn_d1[i];
        int32_t d2 = (int32_t)bank->dyn_d2[i];
        int32_t a_d = zvp_asr8(d1 * (int32_t)r1);
        int32_t b_d = zvp_asr8(d1 * (int32_t)w2 + d2 * (int32_t)w1);
        int32_t interp = zvp_asr8((256 - (int32_t)blend) * a_d + (int32_t)blend * b_d);
        int32_t delta = (int32_t)corr[i] + interp - (int32_t)bank->dyn_ref_offset[i];
        int32_t sat_q10 = (int32_t)bank->dyn_sat_mul_q10;
        int16_t clamped;

        shm->sampled_chroma_corr[i] = corr[i];
        if (sat_q10 != 0 && sat_q10 != 1024) {
            delta = (delta * sat_q10 + (delta >= 0 ? 512 : -512)) / 1024;
        }
        clamped = (i < 4U)
            ? zvp_clamp_range((int32_t)src_coef[i] + delta, -256, 255)
            : zvp_clamp_range((int32_t)src_coef[i] + delta, 0, 255);
        out_coef[i] = clamped;
        shm->sampled_dyn_coef[i] = clamped;
    }
    return 1U;
}

static void zvp_cc_post(void *param1, void *param2, uint32_t is_capture, uint32_t orig_idx,
                        const zvp_pre_state_t *pre)
{
    zvp_color_shm_t *shm = zvp_shm_ptr();
    uint8_t *coord_out;
    uint32_t coord_va;
    uint32_t active;
    const zvp_color_bank_t *bank;
    uint32_t mask;
    uint32_t i;
    uint32_t ev_triggers = 0U;
    uint8_t do_write = 0U;
    uint8_t mat_skipped = 0U;
    uint32_t uc_sram = 0xFFU;
    uint32_t sram_rearm = 0U;
    int16_t stock_mat_copy[9];
    int16_t post_mat[9];

    if (shm->magic != ZVP_COLOR_MAGIC) {
        return;
    }

    if (is_capture != 0U) {
        shm->cap_hits += 1U;
        shm->last_cap_slot = orig_idx;
        if (orig_idx < ZVP_COLOR_CAP_HOOK_CNT) {
            shm->cap_hook_hits[orig_idx] += 1U;
        }
    } else {
        shm->live_hits += 1U;
        shm->last_live_slot = orig_idx;
        if (orig_idx < ZVP_COLOR_LIVE_HOOK_CNT) {
            shm->live_hook_hits[orig_idx] += 1U;
        }
    }

    zvp_color_sync_ec_dir();

    if (shm->mode != ZVP_COLOR_MODE_ACTIVE) {
        shm->bypass_hits += 1U;
        shm->pad1[0] = 0U;
        if (param2 != (void *)0) {
            coord_out = *(uint8_t **)((uint8_t *)param2 + 0x64U);
            if (coord_out != (uint8_t *)0) {
                uint32_t va = (uint32_t)(uintptr_t)coord_out;
                uint32_t bslot = zvp_find_mat_cache_idx(shm, va, 0U);
                zvp_restore_coord_lut_stock(shm, coord_out, bslot);
            }
        }
        return;
    }

    if (param2 == (void *)0) {
        shm->null_guard_hits += 1U;
        return;
    }

    coord_out = *(uint8_t **)((uint8_t *)param2 + 0x64U);
    if (coord_out == (uint8_t *)0) {
        shm->null_guard_hits += 1U;
        return;
    }

    coord_va = (uint32_t)(uintptr_t)coord_out;
    shm->last_coord_out = coord_va;

    /* 回采原厂参数快照，供诊断与后续标定读取；stock_mat 同时保留在栈上避免多任务并发覆盖 */
    {
        const volatile int16_t *sm = (const volatile int16_t *)(coord_out + ZVP_CC_OFF_MAT3X3);
        const volatile int16_t *sc = (const volatile int16_t *)(coord_out + ZVP_CC_OFF_COEF8);
        for (i = 0U; i < 9U; ++i) {
            int16_t v = sm[i];
            stock_mat_copy[i] = v;
            shm->sampled_stock_mat[i] = v;
            post_mat[i] = v;
        }
        for (i = 0U; i < 8U; ++i) {
            shm->sampled_stock_coef[i] = sc[i];
        }
        shm->sampled_stock_lut_ptr = *(const volatile uint32_t *)(coord_out + ZVP_CC_OFF_LUT_PTR);
        shm->sampled_stock_lut_en = *(const volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_ENABLE);
    }

    if (pre != (const zvp_pre_state_t *)0 && pre->valid != 0U && pre->coord_va == coord_va) {
        if (pre->mat_restored != 0U &&
            zvp_mat_eq9(pre->pre_mat, (const volatile int16_t *)(coord_out + ZVP_CC_OFF_MAT3X3)) != 0U) {
            shm->mat_skip_rewrite_hits += 1U;
            mat_skipped = 1U;
        }
        if (pre->is_new_coord != 0U) {
            ev_triggers |= ZVP_DIAG_EV_NEW_COORD;
        }
    }

    active = shm->active_bank & 1U;
    bank = &shm->banks[active];
    zvp_dmb();
    mask = bank->ch_mask;

    uint32_t slot_idx = zvp_find_mat_cache_idx(shm, coord_va, 1U);
    {
        zvp_color_mat_cache_t *cache = zvp_mat_cache_slot(shm, slot_idx);
        cache->coord_va = coord_va;
        if ((mask & ZVP_COLOR_CH_MATRIX) != 0U) {
            zvp_apply_matrix(coord_out, param2, bank, is_capture, post_mat);
            for (i = 0U; i < 9U; ++i) {
                cache->stock_mat[i] = stock_mat_copy[i];
                cache->post_mat[i] = post_mat[i];
            }
            cache->valid = 2U;
            shm->matrix_writes += 1U;
        } else {
            cache->valid = 1U;
        }
    }

    if ((mask & ZVP_COLOR_CH_COEF8) != 0U) {
        const int16_t *src_coef = is_capture ? bank->photo_coef8 : bank->live_coef8;
        volatile int16_t *dst_coef = (volatile int16_t *)(coord_out + ZVP_CC_OFF_COEF8);
        int16_t final_coef[8];
        for (i = 0U; i < 8U; ++i) {
            shm->coord_stock_coef8[slot_idx][i] = dst_coef[i];
        }
        if ((bank->flags & ZVP_COLOR_FLAG_DYN_CHROMA) != 0U) {
            if (zvp_compute_dyn_coef8(param1, coord_out, bank, src_coef, shm, final_coef) != 0U) {
                shm->dyn_chroma_writes += 1U;
            } else {
                shm->dyn_chroma_fallback += 1U;
            }
        } else {
            for (i = 0U; i < 8U; ++i) {
                final_coef[i] = src_coef[i];
            }
        }
        for (i = 0U; i < 8U; ++i) {
            dst_coef[i] = final_coef[i];
            shm->coord_post_coef8[slot_idx][i] = final_coef[i];
        }
        shm->coord_coef_dirty[slot_idx] = 1U;
        shm->coef_writes += 1U;
    } else {
        shm->coord_coef_dirty[slot_idx] = 0U;
    }

    if ((mask & ZVP_COLOR_CH_LUT3D) != 0U) {
        uint8_t by = bank->lut_blend_y != 0U ? bank->lut_blend_y : 0x20U;
        uint8_t bc = bank->lut_blend_c != 0U ? bank->lut_blend_c : 0x20U;
        uint32_t want_lut_ptr = (uint32_t)(uintptr_t)&bank->lut3d_hw[0];
        uint32_t need_rearm = 0U;

        shm->hw_lut3d_flush_left = 0U;
        shm->hw_lut3d_bypass_tries = 0U;
        shm->hw_lut3d_stock_nudges = 0U;

        if (zvp_is_shm_va(shm->sampled_stock_lut_ptr) == 0U &&
            (shm->coord_lut_dirty[slot_idx] == 0U || shm->sampled_stock_lut_ptr != 0U)) {
            shm->coord_stock_lut_ptr[slot_idx] = shm->sampled_stock_lut_ptr;
            shm->coord_stock_lut_bytes[slot_idx][0] = shm->sampled_stock_lut_en;
            shm->coord_stock_lut_bytes[slot_idx][1] = *(const volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_Y);
            shm->coord_stock_lut_bytes[slot_idx][2] = *(const volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_C);
            shm->coord_stock_lut_bytes[slot_idx][3] = *(const volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_MODE_FLAG);
            shm->coord_stock_lut_bytes[slot_idx][4] = *(const volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BYPASS_HI);
        }
        shm->coord_lut_dirty[slot_idx] = 1U;

        *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_ENABLE) = 1U;
        *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_Y) = by;
        *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BLEND_C) = bc;
        *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_MODE_FLAG) = bank->lut_mode_flag;
        *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_BYPASS_HI) = bank->lut_bypass_hi;
        *(volatile uint32_t *)(coord_out + ZVP_CC_OFF_LUT_PTR) = want_lut_ptr;

        if (is_capture != 0U) {
            uint32_t k;
            do_write = 1U;
            shm->coord_lut_gen[slot_idx] = bank->generation;
            for (k = 0U; k < ZVP_COLOR_MAT_CACHE_TOTAL_CNT; ++k) {
                if (zvp_mat_cache_slot(shm, k)->valid != 0U) {
                    shm->coord_lut_refresh[k] = 3U;
                    shm->coord_lut_pad[k] = 0U;
                }
            }
            shm->coord_lut_refresh[slot_idx] = 3U;
            shm->coord_lut_pad[slot_idx] = 0U;
            shm->live_lut_applied_gen = bank->generation;
            shm->live_lut_refresh_left = 3U;
            /* 拍照后硬件 3D LUT SRAM 可能在 Auto Review / 冲洗期间被清零，而 B[4] 往往早于检视结束就把 3 帧额度耗尽；
             * 仅在拍照触发后开启短暂窗口（~6s @ 30fps）维持 WF=1，窗口耗尽或切入 B[1]/BYPASS 立即收敛回 WF=0。
             * 视频/S&Q 永不触发 CAP，100% 保留 Issue #125 零 DMA 稳态。 */
            shm->pad1[0] = 180U;
            ev_triggers |= ZVP_DIAG_EV_CAP;
        } else {
            uint32_t is_trans = zvp_is_transition_live_idx(orig_idx);
            uint32_t prev_is_trans = (shm->diag_inited != 0U)
                ? zvp_is_transition_live_idx(shm->diag_prev_live_idx)
                : 0U;
            uc_sram = zvp_read_uc_sram(param1);

            if (*(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG) != 0U) {
                do_write = 1U;
            }
            if ((bank->flags & ZVP_COLOR_FLAG_FORCE_LUT_WRITE) != 0U) {
                do_write = 1U;
            }
            if (shm->coord_lut_gen[slot_idx] != bank->generation || shm->hw_lut3d_dirty == 0U) {
                shm->coord_lut_gen[slot_idx] = bank->generation;
                shm->live_lut_applied_gen = bank->generation;
                shm->coord_lut_pad[slot_idx] = 0U;
                need_rearm = 1U;
                ev_triggers |= ZVP_DIAG_EV_GEN_CHG;
            }
            if (shm->diag_inited != 0U && shm->diag_prev_live_idx != orig_idx) {
                ev_triggers |= ZVP_DIAG_EV_SLOT_CHG;
            }
            /* Issue #125: 0x63aff918 稳态（含 S&Q / 录像）每帧都会写 LUT_PTR=0, WF=0 以沿用 SRAM 中已加载的 3D LUT；
             * 严禁仅因 PTR==0 就每帧置 WF=1 发起 1620B DMA（会与 ISP 扫描行竞争并烧出闪动黑线）。
             * 仅在刚切入 VTable B[1] (orig_idx==10, 0x63de87b6 全清零) 或检测到 BYPASS 零恒等冲洗表时重武装。 */
            if ((orig_idx == 10U &&
                 (shm->diag_inited == 0U || shm->diag_prev_live_idx != 10U) &&
                 shm->sampled_stock_lut_ptr == 0U &&
                 shm->sampled_stock_lut_en == 0U) ||
                zvp_is_zero_lut_va(shm, shm->sampled_stock_lut_ptr) != 0U) {
                need_rearm = 1U;
                shm->coord_lut_pad[slot_idx] = 0U;
                shm->lut_reset_hits += 1U;
                ev_triggers |= ZVP_DIAG_EV_PTR_ZERO;
            }
            /* 修复唤醒/拍后预览掉色与分屏：B[1]/B[2] 过渡帧可能连续执行数十帧并提前耗尽 3 帧刷新配额，
             * 一旦离开过渡槽位进入实际调用 CC_Conv4 的提交槽位，全量重武装所有已缓存 LiveView 槽位与 uc_SRAM 掩码。 */
            if (prev_is_trans != 0U && is_trans == 0U) {
                uint32_t k;
                for (k = 0U; k < ZVP_COLOR_MAT_CACHE_TOTAL_CNT; ++k) {
                    if (zvp_mat_cache_slot(shm, k)->valid != 0U) {
                        shm->coord_lut_refresh[k] = 3U;
                        shm->coord_lut_pad[k] = 0U;
                    }
                }
                need_rearm = 1U;
                ev_triggers |= ZVP_DIAG_EV_TRANS_EXIT;
            }
            /* 跟踪硬件 3D LUT SRAM 索引 uc_SRAM ([param1->0 + 0x256] ∈ {0..3})：
             * 4K 双管线 / 模式切换首次见到新 SRAM Bank 时补刷 3 帧，全部已见后稳态零 DMA。 */
            if (is_trans == 0U && uc_sram < 4U) {
                uint8_t sbit = (uint8_t)(1U << uc_sram);
                if ((shm->coord_lut_pad[slot_idx] & sbit) == 0U) {
                    shm->coord_lut_pad[slot_idx] |= sbit;
                    need_rearm = 1U;
                    sram_rearm = 1U;
                }
            }

            if (orig_idx == 10U) {
                /* 切入 B[1]（如模式切换/进出视频或 S&Q）立即终止拍后补刷窗口，交由 TRANS_EXIT 执行标准 3 帧重武装 */
                shm->pad1[0] = 0U;
            }
            if (is_trans == 0U && shm->pad1[0] > 0U) {
                shm->pad1[0] -= 1U;
                do_write = 1U;
            }

            if (need_rearm != 0U) {
                shm->coord_lut_refresh[slot_idx] = 3U;
            }
            if (shm->coord_lut_refresh[slot_idx] > 0U) {
                shm->coord_lut_refresh[slot_idx] -= 1U;
                do_write = 1U;
            }
            shm->live_lut_refresh_left = shm->coord_lut_refresh[slot_idx];
        }

        if (do_write != 0U) {
            *(volatile uint8_t *)(coord_out + ZVP_CC_OFF_LUT_WRITE_FLAG) = 1U;
            shm->hw_lut3d_dirty = 1U;
        }
        shm->lut3d_writes += 1U;
    } else {
        shm->pad1[0] = 0U;
        zvp_restore_coord_lut_stock(shm, coord_out, slot_idx);
        if (is_capture != 0U) {
            ev_triggers |= ZVP_DIAG_EV_CAP;
        } else {
            if (shm->diag_inited != 0U && shm->diag_prev_live_idx != orig_idx) {
                ev_triggers |= ZVP_DIAG_EV_SLOT_CHG;
            }
        }
    }

    if (is_capture == 0U) {
        if (shm->diag_inited == 0U) {
            ev_triggers |= ZVP_DIAG_EV_INIT;
            shm->diag_inited = 1U;
        }
        shm->diag_prev_live_idx = orig_idx;
        shm->diag_prev_coord_va = coord_va;
    }

    if (ev_triggers != 0U || sram_rearm != 0U) {
        uint32_t seq = shm->diag_seq;
        zvp_color_diag_event_t *ev = &shm->diag_events[seq & (ZVP_COLOR_DIAG_EVENTS_MAX - 1U)];
        uint32_t meta = (ev_triggers & 0xFFU)
                      | ((orig_idx & 0xFFU) << 8)
                      | ((is_capture != 0U ? 1U : 0U) << 16)
                      | (((pre != (const zvp_pre_state_t *)0 && pre->pre_lut_en != 0U) ? 1U : 0U) << 17)
                      | ((shm->sampled_stock_lut_en != 0U ? 1U : 0U) << 18)
                      | ((do_write != 0U ? 1U : 0U) << 19)
                      | (((pre != (const zvp_pre_state_t *)0 && pre->mat_restored != 0U) ? 1U : 0U) << 20)
                      | ((mat_skipped != 0U ? 1U : 0U) << 21)
                      | ((active & 1U) << 22)
                      | (((uc_sram < 4U) ? uc_sram : 0U) << 23)
                      | (((uc_sram < 4U) ? 1U : 0U) << 25)
                      | ((sram_rearm & 1U) << 26);
        ev->seq = seq;
        ev->flags = meta;
        ev->coord_va = coord_va;
        ev->stock_lut_ptr = shm->sampled_stock_lut_ptr;
        ev->stock_mat0 = stock_mat_copy[0];
        ev->post_mat0 = post_mat[0];
        ev->live_gen = bank->generation;
        shm->diag_seq = seq + 1U;
    }

    zvp_dmb();
}

static void zvp_cc_trampoline(void *param1, void *param2, uint32_t orig_idx, uint32_t is_capture)
{
    zvp_color_shm_t *shm = zvp_shm_ptr();
    uint32_t orig_addr = 0U;
    zvp_pre_state_t pre;

    zvp_cc_pre(param2, is_capture, orig_idx, &pre);

    if (shm->magic == ZVP_COLOR_MAGIC) {
        if (is_capture != 0U && orig_idx < ZVP_COLOR_CAP_HOOK_CNT) {
            orig_addr = shm->orig_cap_fn[orig_idx];
        } else if (is_capture == 0U && orig_idx < ZVP_COLOR_LIVE_HOOK_CNT) {
            orig_addr = shm->orig_live_fn[orig_idx];
        }
    }

    if (orig_addr != 0U) {
        ((zvp_cc_slot_fn_t)(uintptr_t)orig_addr)(param1, param2);
    }

    zvp_cc_post(param1, param2, is_capture, orig_idx, &pre);
}

#define DEFINE_CAP_THUNK(idx) \
    void thunk_cap_##idx(void *param1, void *param2) { zvp_cc_trampoline(param1, param2, (idx), 1U); }

#define DEFINE_LIVE_THUNK(idx) \
    void thunk_live_##idx(void *param1, void *param2) { zvp_cc_trampoline(param1, param2, (idx), 0U); }

DEFINE_CAP_THUNK(0)
DEFINE_CAP_THUNK(1)
DEFINE_CAP_THUNK(2)
DEFINE_CAP_THUNK(3)
DEFINE_CAP_THUNK(4)
DEFINE_CAP_THUNK(5)
DEFINE_CAP_THUNK(6)

DEFINE_LIVE_THUNK(0)
DEFINE_LIVE_THUNK(1)
DEFINE_LIVE_THUNK(2)
DEFINE_LIVE_THUNK(3)
DEFINE_LIVE_THUNK(4)
DEFINE_LIVE_THUNK(5)
DEFINE_LIVE_THUNK(6)
DEFINE_LIVE_THUNK(7)
DEFINE_LIVE_THUNK(8)
DEFINE_LIVE_THUNK(9)
DEFINE_LIVE_THUNK(10)

__attribute__((section(".header"), used))
const zvp_color_header_t zvp_color_header = {
    .hdr_magic = ZVP_COLOR_HDR_MAGIC,
    .proto_ver = ZVP_COLOR_PROTO_VER,
    .code_vma = ZVP_COLOR_CODE_VMA,
    .shm_vma = ZVP_COLOR_SHM_VMA,
    .bin_size_placeholder = 0U,
    .sync_ec_dir_fn = (uint32_t)(uintptr_t)&zvp_color_sync_ec_dir,
    .cap_thunks = {
        (uint32_t)(uintptr_t)&thunk_cap_0,
        (uint32_t)(uintptr_t)&thunk_cap_1,
        (uint32_t)(uintptr_t)&thunk_cap_2,
        (uint32_t)(uintptr_t)&thunk_cap_3,
        (uint32_t)(uintptr_t)&thunk_cap_4,
        (uint32_t)(uintptr_t)&thunk_cap_5,
        (uint32_t)(uintptr_t)&thunk_cap_6,
    },
    .live_thunks = {
        (uint32_t)(uintptr_t)&thunk_live_0,
        (uint32_t)(uintptr_t)&thunk_live_1,
        (uint32_t)(uintptr_t)&thunk_live_2,
        (uint32_t)(uintptr_t)&thunk_live_3,
        (uint32_t)(uintptr_t)&thunk_live_4,
        (uint32_t)(uintptr_t)&thunk_live_5,
        (uint32_t)(uintptr_t)&thunk_live_6,
        (uint32_t)(uintptr_t)&thunk_live_7,
        (uint32_t)(uintptr_t)&thunk_live_8,
        (uint32_t)(uintptr_t)&thunk_live_9,
        (uint32_t)(uintptr_t)&thunk_live_10,
    },
};
