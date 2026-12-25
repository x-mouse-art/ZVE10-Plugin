#include <stdint.h>
#include "zvp_craw_shm.h"

#define SHM ((zvp_craw_shm_t *)ZVP_CRAW_SHM_VMA)
#define DBG ((zvp_craw_dbg_t *)ZVP_CRAW_DBG_VMA)

static inline void mem_barrier(void) {
    __asm__ volatile ("dmb" ::: "memory");
}

static inline void dcache_clean_mva(const volatile void *p) {
    __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1\n\tdsb\n\t" :: "r"(p) : "memory");
}

static inline void dcache_inv_mva(const volatile void *p) {
    __asm__ volatile ("mcr p15, 0, %0, c7, c6, 1\n\tdsb\n\t" :: "r"(p) : "memory");
}

static inline uint32_t liro_read_rseq(const zvp_craw_shm_t *s) {
    uint32_t r = s->read_seq;
    const volatile uint32_t *ext = (const volatile uint32_t *)ZVP_CRAW_USB_EXT_VMA;
    dcache_inv_mva(ext);
    if (ext[1] == ZVP_CRAW_USB_EXT_MAGIC) {
        uint32_t er = ext[0];
        if (er <= s->write_seq && er > r) {
            r = er;
        }
    }
    return r;
}

static void copy_mmio32(volatile uint32_t *dst, uint32_t mmio_va, uint32_t words) {
    const volatile uint32_t *src = (const volatile uint32_t *)mmio_va;
    for (uint32_t i = 0; i < words; ++i) {
        dst[i] = src[i];
    }
}

static void ensure_dbg_init(zvp_craw_dbg_t *d) {
    if (d->magic != ZVP_CRAW_DBG_MAGIC) {
        uint32_t *p = (uint32_t *)d;
        for (uint32_t i = 0; i < sizeof(*d) / 4u; ++i) {
            p[i] = 0u;
        }
        d->magic = ZVP_CRAW_DBG_MAGIC;
    }
}

/* 记录 Sequence_Movie 入口参数 */
void zvp_spy_seq_movie(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    s->seq_calls++;
    s->seq_last_r0 = r0;
    s->seq_last_r1 = r1;
    s->seq_last_r2 = r2;
    mem_barrier();
}

/* 记录 CamRdc::cfg 参数 */
void zvp_spy_camrdc_cfg(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    s->rdc_cfg_calls++;
    s->rdc_cfg_last_this = r0;
    s->rdc_cfg_last_r1 = r1;
    s->rdc_cfg_last_r2 = r2;
    s->rdc_cfg_last_r3 = r3;
    mem_barrier();
}

/* 前置声明 */
static void snap_cam_ctrl(volatile uint32_t *dst);
static void snap_aif_bus(volatile uint32_t *dst);
static void snap_rdcw0_hw(volatile uint32_t *dst);
static void w1_rec_service(zvp_craw_shm_t *s, zvp_craw_dbg_t *d, uint32_t allow_wait);
static void w1c1_setup(zvp_craw_shm_t *s, zvp_craw_dbg_t *d);
static volatile uint32_t g_w1_svc_lock __attribute__((section(".data"))) = 0u;

/* v47 清理: W1 接管实验已终止, 默认关闭所有对 W1 的写操作 (仅保留只读诊断) */
#define ZVP_W1_TAKEOVER 0

static void snap_aif_5(volatile uint32_t dst[5], uint32_t base_va) {
    dst[0] = *(const volatile uint32_t *)(base_va + 0x00u);
    dst[1] = *(const volatile uint32_t *)(base_va + 0x10u);
    dst[2] = *(const volatile uint32_t *)(base_va + 0x20u);
    dst[3] = *(const volatile uint32_t *)(base_va + 0x24u);
    dst[4] = *(const volatile uint32_t *)(base_va + 0x2Cu);
}

/* v46: 只读采样 core0(0xF3002400)/core1(0xF3102400) 两个 W1 的 ctrl/stat/cu/dst,
 * 仅状态变化时写入 DBG 尾部轨迹环 (w1x_n 记录总采样数); t_audio 为音频写指针时间戳 */
static void w1_trace_sample(zvp_craw_dbg_t *d, uint32_t t_audio) {
    uint32_t v[7];
    v[0] = t_audio;
    v[1] = *(const volatile uint32_t *)0xF3002400u; /* core0 W1 ctrl */
    v[2] = *(const volatile uint32_t *)0xF3002404u; /* core0 W1 stat */
    v[3] = *(const volatile uint32_t *)0xF3002420u; /* core0 W1 dst  */
    v[4] = *(const volatile uint32_t *)0xF3102400u; /* core1 W1 ctrl */
    v[5] = *(const volatile uint32_t *)0xF3102410u; /* core1 W1 cu   */
    v[6] = *(const volatile uint32_t *)0xF3102404u; /* core1 W1 stat */
    d->w1x_n++;
    uint32_t same = 1u;
    for (uint32_t i = 1u; i < 7u; ++i) {
        if (v[i] != d->w1x_last[i]) { same = 0u; break; }
    }
    if (same != 0u) return;
    for (uint32_t i = 0u; i < 7u; ++i) d->w1x_last[i] = v[i];
    uint32_t idx = d->w1x_cnt & 3u;
    for (uint32_t i = 0u; i < 7u; ++i) d->w1x_s[idx][i] = v[i];
    d->w1x_cnt++;
}

/* 记录 CamAif::slot[4] 参数与 Port ID (DFECore::CamAif::Enable @ 0x6379E1F5) */
void zvp_spy_camaif_s4(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    s->aif_calls++;
    s->aif_last_this = r0;
    s->aif_last_r1 = r1;
    if (s->rec_state != 0u) {
        d->rec_aif_calls++;
        d->rec_last_dfecore_this = r0;
        if (d->rec_dfe_main_calls == 0u) {
            const volatile uint32_t *ad = (const volatile uint32_t *)0x641FDD34u;
            uint32_t wp_cur = ad[0x44u / 4u];
            if (wp_cur != 0u) {
                s->audio_ptr = wp_cur;
                if (d->adf_wp_min == 0u || wp_cur < d->adf_wp_min) d->adf_wp_min = wp_cur;
                if (wp_cur > d->adf_wp_max) d->adf_wp_max = wp_cur;
                if (d->adf_buffmgr_nz_pa != wp_cur) {
                    d->adf_buffmgr_nz_pa = wp_cur;
                    d->adf_wp_changes++;
                }
            }
        }
        w1_trace_sample(d, s->audio_ptr);
    }
    if (r0 >= 0x60000000u && r0 < 0x80000000u) {
        s->aif_last_port = *(const volatile uint8_t *)(r0 + 8u);
        uint32_t sub = *(const volatile uint32_t *)(r0 + 0x0Cu);
        if (sub >= 0x60000000u && sub < 0x80000000u) {
            uint32_t hw_base = *(const volatile uint32_t *)(sub + 4u);
            uint32_t ch = *(const volatile uint8_t *)(sub + 8u);
            if ((hw_base & 0xFF000000u) == 0xFC000000u && ch < 16u) {
                uint32_t reg_va = hw_base + 0x200u + (ch << 7);
                if (s->rec_state != 0u || d->dfe_port8_rec_valid == 0u) {
                    copy_mmio32(d->dfe_port8_regs, reg_va, 20u);
                    d->dfe_port8_sub_ch = (hw_base & 0xFFFF0000u) | ch;
                    if (s->rec_state != 0u) {
                        d->dfe_port8_rec_valid = 1u;
                        for (uint32_t c = 0; c < 8u; ++c) {
                            uint32_t cv = hw_base + 0x200u + (c << 7);
                            uint32_t cu = *(const volatile uint32_t *)(cv + 0x10u);
                            uint32_t pa = *(const volatile uint32_t *)(cv + 0x20u);
                            uint32_t sz = *(const volatile uint32_t *)(cv + 0x24u);
                            uint32_t lp = *(const volatile uint32_t *)(cv + 0x2Cu);
                            if (pa != 0u || cu != 0u || sz != 0u) {
                                d->dfe_a_ch_cu[c] = cu;
                                d->dfe_a_ch_pa[c] = pa;
                                d->dfe_a_ch_sz[c] = sz;
                                d->dfe_a_ch_lp[c] = lp;
                            }
                        }
                    }
                }
            }
        }
    }
    mem_barrier();
}

/* v45: 逐帧轻量接管 core0 W1 (0xF3002400, 非编码器输入流): 仅非忙时改 dst + 置 start,
 * 不调用任何固件 API、不自旋; 完成判定用 cu 是否落入槽区间。仅在 2K 模式 rec 期由 ifmt_s4(约 30Hz) 驱动。 */
static void w1c0_tick_locked(zvp_craw_shm_t *s, zvp_craw_dbg_t *d) {
    volatile uint32_t *w1 = (volatile uint32_t *)0xF3002400u;
    uint32_t stride = w1[0x24u / 4u];
    uint32_t lines  = w1[0x2Cu / 4u] + 1u;
    if (stride < 512u || stride > 16384u || (stride & 1u) != 0u ||
        lines < 64u || lines > 4096u) {
        return;
    }
    uint32_t need = (stride * lines + 0xFFFFu) & ~0xFFFFu;
    if (need == 0u || (need * 2u) > s->ring_total_bytes) return;
    if (s->frame_stride != need) {
        uint32_t slots = 0u, rem = s->ring_total_bytes;
        while (rem >= need) {
            slots++;
            rem -= need;
        }
        if (slots < 2u) return;
        s->frame_stride = need;
        s->slot_count = slots;
        s->target_w = stride >> 1;
        s->target_h = lines;
        s->target_enc_type = 0x59565955u;
        d->dfe_ch_pa[7] = 0u;
        mem_barrier();
        dcache_clean_mva(&s->rec_state);
    }
    uint32_t ring_end = s->ring_base_pa + s->ring_total_bytes;
    uint32_t cur_slot = d->dfe_ch_pa[7];
    if (cur_slot >= s->slot_count) cur_slot = 0u;
    uint32_t slot_pa = s->ring_base_pa + cur_slot * s->frame_stride;

    uint32_t ctrl = w1[0x00u / 4u];
    uint32_t stat = w1[0x04u / 4u];
    uint32_t cu   = w1[0x10u / 4u];
    uint32_t dst  = w1[0x20u / 4u];
    d->rec_w0_last_ctrl = ctrl;
    d->rec_w0_last_stat = stat;
    d->rec_w0_last_cu = cu;
    /* v46: 不再以 stat bit31 作为门控 (实测录制期 stock 态 ctrl=0x802 时该位恒为 1);
     * 以 ctrl bit0 判断通道是否已启动: 未启动即可安全改 dst 并启动 */
    if ((ctrl & 1u) == 0u && cu > slot_pa && cu <= ring_end && cu >= s->ring_base_pa) {
        d->rec_w0_done_cnt++;
        d->rec_w0_cur_pa = cu;
        s->last_ring_pa_written = cu;
        uint32_t next_slot = cur_slot + 1u;
        if (next_slot >= s->slot_count) next_slot = 0u;
        d->dfe_ch_pa[7] = next_slot;
        uint32_t used = s->write_seq - liro_read_rseq(s);
        if (used + 1u < s->slot_count) {
            s->write_seq = s->write_seq + 1u;
        } else {
            s->drop_seq++;
        }
        dcache_clean_mva(&s->write_seq);
        slot_pa = s->ring_base_pa + next_slot * s->frame_stride;
    }
    if (dst != slot_pa) {
        w1[0x20u / 4u] = slot_pa;
        mem_barrier();
        d->rec_w0_cur_pa = slot_pa;
    }
    if ((ctrl & 1u) == 0u) {
        w1[0x00u / 4u] = (ctrl & ~0x800u) | 1u;
        mem_barrier();
        d->rec_w0_arm_cnt++;
    }
    mem_barrier();
}

static void __attribute__((unused)) w1c0_tick(zvp_craw_shm_t *s, zvp_craw_dbg_t *d) {
    if (__sync_lock_test_and_set(&g_w1_svc_lock, 1u) != 0u) return;
    w1c0_tick_locked(s, d);
    __sync_lock_release(&g_w1_svc_lock);
}

/* 记录 Ifmt::slot[4] */
void zvp_spy_ifmt_s4(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r0; (void)r1; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    s->ifmt_s4_calls++;
    if (s->rec_state != 0u) {
        zvp_craw_dbg_t *d = DBG;
        d->rec_ifmt_s4_calls++;
#if ZVP_W1_TAKEOVER
        if (s->mode == ZVP_CRAW_LIRO_ARM_2K) {
            w1c0_tick(s, d);
        }
#endif
    }
    mem_barrier();
}

/* 记录 Ifmt::slot[10] (+0x28) */
void zvp_spy_ifmt_s10(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r0; (void)r1; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    s->ifmt_s10_calls++;
    mem_barrier();
}

static inline void arm_w0_dma_slot(uint32_t slot_pa, uint32_t w, uint32_t h) {
    volatile uint32_t *w0 = (volatile uint32_t *)0xF3002380u;
    /* 拍照路径 (dbg_v9) 中 +0x00=2->3 (不含 0x800 4-slot 环形位)，+0x1C=0x1C0B */
    w0[0x00u / 4u] = 2u;
    w0[0x0Cu / 4u] = 0u;
    if (w0[0x1Cu / 4u] == 0u) {
        w0[0x1Cu / 4u] = 0x00001C0Bu;
    }
    w0[0x20u / 4u] = slot_pa;
    w0[0x24u / 4u] = w;
    w0[0x2Cu / 4u] = h - 1u;
    mem_barrier();
    /* 清零 RAM shadow 中的 0x800 后置位 bit0 启动 W0，防止 0x639E21E1 覆写回 0x802 */
    w0[0x00u / 4u] = 3u;
    ((void (*)(uint32_t))0x63D0D98Bu)(0x6413783Cu);
    mem_barrier();
}

/* 前置声明 */
static void snap_cam_ctrl(volatile uint32_t *dst);
static void snap_aif_bus(volatile uint32_t *dst);
static void snap_rdcw0_hw(volatile uint32_t *dst);

static void snap_head0_regs(volatile uint32_t dst[24]) {
    for (uint32_t i = 0u; i < 24u; ++i) {
        dst[i] = 0u;
    }
    if ((*(const volatile uint32_t *)0xF3000000u & 0x40u) != 0u) {
        dst[0] = *(const volatile uint32_t *)0xF3000400u;
        dst[2] = *(const volatile uint32_t *)0xF3000408u;
        dst[3] = *(const volatile uint32_t *)0xF300040Cu;
        dst[4] = *(const volatile uint32_t *)0xF3000410u;
        dst[6] = *(const volatile uint32_t *)0xF3000418u;
        dst[8] = *(const volatile uint32_t *)0xF3000420u;
        dst[23] = *(const volatile uint32_t *)0xF3000478u;
    }
}

static void snap_dcv_hw(zvp_craw_dbg_t *d) {
    for (uint32_t i = 0u; i < 16u; ++i) {
        d->dcv_hw_rec_arm[i] = 0u;
    }
    for (uint32_t i = 0u; i < 8u; ++i) {
        d->dcv_hw_rec_fregs[i] = 0u;
    }
    uint32_t top0 = *(const volatile uint32_t *)0xF3000000u;
    uint32_t r148 = *(const volatile uint32_t *)0xF3000148u;
    uint32_t r14c = *(const volatile uint32_t *)0xF300014Cu;
    d->dcv_hw_rec_arm[10] = r148;
    d->dcv_hw_rec_arm[11] = r14c;
    d->dcv_e2c = 0u;
    d->dcv_e3c = 0u;
    if ((top0 & 0x400u) != 0u) {
        uint32_t e00 = *(const volatile uint32_t *)0xF3000E00u;
        d->dcv_hw_rec_arm[0] = e00;
        if (e00 != 0u) {
            d->dcv_hw_rec_arm[1] = *(const volatile uint32_t *)0xF3000E10u;
            d->dcv_hw_rec_arm[2] = *(const volatile uint32_t *)0xF3000E30u;
            d->dcv_hw_rec_arm[3] = *(const volatile uint32_t *)0xF3000E34u;
            d->dcv_hw_rec_arm[4] = *(const volatile uint32_t *)0xF3000E4Cu;
            if (r148 != 0u || r14c != 0u) {
                uint32_t f00 = *(const volatile uint32_t *)0xF3000F00u;
                uint32_t c00 = *(const volatile uint32_t *)0xF3013000u;
                d->dcv_hw_rec_arm[5] = f00;
                d->dcv_hw_rec_arm[8] = c00;
                if (f00 != 0u) {
                    d->dcv_hw_rec_arm[6] = *(const volatile uint32_t *)0xF3000F10u;
                    d->dcv_hw_rec_arm[7] = *(const volatile uint32_t *)0xF3000F40u;
                }
                if (c00 != 0u) {
                    d->dcv_hw_rec_arm[9] = *(const volatile uint32_t *)0xF3013080u;
                }
            }
        }
    }
    d->dcv_hw_rec_fregs[6] = *(const volatile uint32_t *)0xF3000904u;
    d->rdc_10018 = *(const volatile uint32_t *)0xF3010018u;
}

/* 读取 DEV0 白名单控制寄存器 (来自 0x645BA508 固件表, 共 32 项) */
static void snap_dev0_regs(volatile uint32_t *d16, volatile uint32_t *d8a,
                           volatile uint32_t *d8b) {
    static const uint16_t offs[32] = {
        0xC20u, 0xC28u, 0xC2Cu, 0xC38u, 0xC3Cu, 0xC30u, 0xC34u, 0xC40u,
        0xC44u, 0xC48u, 0xC4Cu, 0xC50u, 0xC54u, 0xC58u, 0xC5Cu, 0xC60u,
        0xC64u, 0xC74u, 0xC04u, 0xC08u, 0xC80u, 0xC8Cu, 0xC90u, 0xC94u,
        0xC98u, 0xC9Cu, 0xCA0u, 0xCA4u, 0xCA8u, 0xC88u, 0xCE0u, 0xCE4u
    };
    for (uint32_t i = 0u; i < 16u; ++i) {
        d16[i] = *(const volatile uint32_t *)(0xF3000000u + (uint32_t)offs[i]);
    }
    for (uint32_t i = 0u; i < 8u; ++i) {
        d8a[i] = *(const volatile uint32_t *)(0xF3000000u + (uint32_t)offs[16u + i]);
        d8b[i] = *(const volatile uint32_t *)(0xF3000000u + (uint32_t)offs[24u + i]);
    }
}

#if 0 /* 已由真机验证的 CamCore::W0 + RdcW0 3D 自动回绕连续环取代 */
static void w0_diag_refresh(zvp_craw_dbg_t *d) {
    snap_cam_ctrl(d->cam_ctrl_rec);
    snap_head0_regs(d->w0_head_regs);
    snap_aif_bus(d->aif_bus_rec_arm);
    snap_rdcw0_hw(d->rdcw0_hw_rec_arm);
    snap_dcv_hw(d);
}

/* 实机 --mode spy Still (still_spy_v34.bin) 已证实：工作中的 W0 在拍照触发时
 * E10=0 / F10=0 / F40=0 / 13000=0，且录像下 13000=1 / 13080=1 供视频管线使用；
 * 强清 0xF3013080=0 或置 E10=1/F10=1 会在 rec_state=1 约 0.3s 锁死视频流并触发重启，故保持旁路不写 CamDcv。 */
static void w0_ensure_camdcv_active(uint32_t w, uint32_t h) {
    (void)w;
    (void)h;
}

/* 对标 still_spy_v34.bin (W0 真实通路 0x400)、0x63D0DD72(mode=1)、RdcW0::slot[7](case=5 旁路) 与 slot[4]：
 * 注意 0xF3010404/504/600 为低有效使能位（1=复位停用，0=解除复位运行）！
 * 启用 0x400 通路需 TOP0|=0x18、clk118/178|=0x08、ORIG_RDCW0_S7(case,w,h) 置 000C=1，
 * 并置 0xF3010404=0 (解除 0x400 复位)、504=1、600=1，最后脉冲 0xF3010004 (0->1) 锁存 Rdc 双缓冲！
 * SHM->flags 高位开关 (仅在变化或未就绪时触发一次，严防 200Hz 重配):
 *   bit16 (0x10000): 仅触发 W0 port3 TOP0 位 0x08 (绝不写 0x10 W1!)
 *   bit17 (0x20000): 切换 DEV0_mux=0x20000 & DEV0_crop=0xC0004 对标 Still
 *   bit18 (0x40000): 改用 RdcW0 case 2 (0x400=0 cRAW) 验证 W0 DMA 是否启动 */
static uint32_t g_w0_last_test_flags = 0xFFFFFFFFu;

static void w0_ensure_rdc_raw_active(uint32_t w, uint32_t h) {
    uint32_t test_flags = SHM->flags & 0xFFFF0000u;
    uint32_t cfg_mode = (test_flags >> 24) & 7u;
    if (cfg_mode < 1u || cfg_mode > 5u) {
        cfg_mode = (test_flags & (1u << 18)) ? 1u
                 : ((test_flags & (1u << 22)) ? 5u : 4u);
    }
    uint32_t need_w0_bit = (cfg_mode == 2u || cfg_mode == 5u) ? 0x08u
                         : ((cfg_mode == 3u) ? 0x20u : 0x10u);
    uint32_t expected_mux = (cfg_mode == 2u || cfg_mode == 5u) ? 1u
                          : ((cfg_mode == 3u) ? 3u : 2u);

    uint32_t top0 = *(const volatile uint32_t *)0xF3000000u;
    uint32_t rdc178 = *(const volatile uint32_t *)0xF3000178u;
    uint32_t clk118 = *(const volatile uint32_t *)0xF3000118u;
    uint32_t trig = *(const volatile uint32_t *)0xF301000Cu;
    {
        zvp_craw_dbg_t *dw0 = DBG;
        dw0->w0_at_en[0]  = *(const volatile uint32_t *)0xF2804114u;
        dw0->w0_at_en[1]  = *(const volatile uint32_t *)0xF2804118u;
        dw0->w0_at_en[2]  = *(const volatile uint32_t *)0xF2807064u;
        dw0->w0_at_en[3]  = *(const volatile uint32_t *)0xF2807068u;
        dw0->w0_at_en[4]  = *(const volatile uint32_t *)0xF3002008u;
        dw0->w0_at_en[5]  = *(const volatile uint32_t *)0xF3002000u;
        dw0->w0_at_en[6]  = *(const volatile uint32_t *)0xF2802030u;
        dw0->w0_at_en[7]  = *(const volatile uint32_t *)0xF2802034u;
        dw0->w0_at_en[8]  = *(const volatile uint32_t *)0xF2802040u;
        dw0->w0_at_en[9]  = *(const volatile uint32_t *)0xF2802044u;
        dw0->w0_at_en[10] = *(const volatile uint32_t *)0xF3000800u;
        dw0->w0_at_en[11] = *(const volatile uint32_t *)0xF3000808u;
        dw0->w0_at_en[12] = *(const volatile uint32_t *)0xF3000810u;
        dw0->w0_at_en[13] = *(const volatile uint32_t *)0xF3000900u;
        dw0->w0_at_en[14] = *(const volatile uint32_t *)0xF3000904u;
        dw0->w0_at_en[15] = *(const volatile uint32_t *)0xF3000400u;
        for (uint32_t wi = 0u; wi < 16u; ++wi) {
            dw0->w0_at_en[16u + wi] = *(const volatile uint32_t *)(0xF30023A8u + wi * 4u);
            dw0->w0_at_rdc[wi]      = *(const volatile uint32_t *)(0xF3002428u + wi * 4u);
        }
        for (uint32_t wi = 0u; wi < 8u; ++wi) {
            dw0->w0_at_rdc[16u + wi] = *(const volatile uint32_t *)(0xF3002380u + wi * 4u);
            dw0->w0_at_rdc[24u + wi] = *(const volatile uint32_t *)(0xF3002400u + wi * 4u);
        }
    }
    if ((top0 & 0x18u) != 0x18u) {
        *(volatile uint32_t *)0xF3000008u = 0x18u;
        *(volatile uint32_t *)0xF3000000u = 0x18u;
        mem_barrier();
    }
    if ((rdc178 & need_w0_bit) != need_w0_bit) {
        *(volatile uint32_t *)0xF3000178u = need_w0_bit;
        mem_barrier();
    }
    if ((clk118 & need_w0_bit) != need_w0_bit) {
        *(volatile uint32_t *)0xF3000118u = need_w0_bit;
        mem_barrier();
    }
    uint32_t block_muted = (cfg_mode == 2u || cfg_mode == 5u)
                         ? (*(const volatile uint32_t *)0xF3010404u != 0u)
                         : ((cfg_mode == 3u)
                                ? (*(const volatile uint32_t *)0xF3010600u != 0u)
                                : (*(const volatile uint32_t *)0xF3010504u != 0u));
    if (trig != expected_mux || block_muted ||
        (rdc178 & need_w0_bit) != need_w0_bit ||
        (clk118 & need_w0_bit) != need_w0_bit ||
        test_flags != g_w0_last_test_flags) {
        uint32_t rw = (test_flags & (1u << 20)) ? 1996u : w;
        uint32_t rh = (test_flags & (1u << 20)) ? 1122u : h;
        uint32_t raw_cfg[5] = {cfg_mode, rw, rh, 0u, 0u};
        uint32_t old_118 = *(const volatile uint32_t *)0xF3000118u;
        uint32_t old_178 = *(const volatile uint32_t *)0xF3000178u;
        ((void (*)(uint32_t, const uint32_t *))ZVP_AVCAM_ORIG_RDCW0_S7)(0x6413783Cu, raw_cfg);
        /* 0x118/0x178 为 W1S 使能寄存器，0x11C/0x17C 为 W1C 清零寄存器；禁止回写 0x11C/0x17C 以免灭掉已开时钟 */
        if (test_flags & (1u << 27)) {
            *(volatile uint32_t *)0xF3000118u = old_118 | need_w0_bit;
            *(volatile uint32_t *)0xF3000178u = old_178 | need_w0_bit;
        } else {
            *(volatile uint32_t *)0xF3000118u = (old_118 & ~0x38u) | need_w0_bit;
            *(volatile uint32_t *)0xF3000178u = (old_178 & ~0x38u) | need_w0_bit;
        }
        if (cfg_mode == 2u || cfg_mode == 5u) {
            *(volatile uint32_t *)0xF3010404u = 0u;
        } else if (cfg_mode == 3u) {
            *(volatile uint32_t *)0xF3010600u = 0u;
        } else {
            *(volatile uint32_t *)0xF3010504u = 0u;
        }
        mem_barrier();
        /* 对标 RdcW0::slot[4] (0x63D0D98A): 脉冲 0xF3010004 (0->1) 锁存影子寄存器 */
        *(volatile uint32_t *)0xF3010004u = 0u;
        mem_barrier();
        *(volatile uint32_t *)0xF3010004u = 1u;
        mem_barrier();
        if (test_flags & (1u << 17)) {
            *(volatile uint32_t *)0xF3000C04u = 0x00020000u;
            *(volatile uint32_t *)0xF3000C30u = 0x000C0004u;
            mem_barrier();
            if (test_flags & (1u << 28)) {
                *(volatile uint32_t *)0xF3000C10u = 1u;
                *(volatile uint32_t *)0xF3000D10u = 1u;
                mem_barrier();
            }
        }
        if (test_flags & (1u << 16)) {
            *(volatile uint32_t *)0xF3000008u = 0x08u;
            *(volatile uint32_t *)0xF3000000u = 0x08u;
            mem_barrier();
        }
        if (test_flags & (1u << 19)) {
            *(volatile uint32_t *)0xF2804114u = 0x400004F6u;
            *(volatile uint32_t *)0xF2807064u = 0x400004F6u;
            mem_barrier();
        }
        if (test_flags & ((1u << 20) | (1u << 21) | (1u << 23))) {
            volatile uint32_t *w0 = (volatile uint32_t *)0xF3002380u;
            uint32_t base_ctl = (test_flags & (1u << 21)) ? 0x802u : 0x2u;
            w0[0x00u / 4u] = base_ctl;
            if (test_flags & (1u << 23)) {
                w0[0x08u / 4u] |= 1u;
            }
            w0[0x24u / 4u] = rw * 2u;
            w0[0x2Cu / 4u] = (rh > 0u) ? (rh - 1u) : 0u;
            mem_barrier();
            w0[0x00u / 4u] = base_ctl | 1u;
            mem_barrier();
        }
        {
            zvp_craw_dbg_t *dw0 = DBG;
            dw0->w0_after_rdc_valid = 1u;
            dw0->w0_after_rdc[0] = *(const volatile uint32_t *)0xF301000Cu;
            dw0->w0_after_rdc[1] = *(const volatile uint32_t *)0xF3010404u;
            dw0->w0_after_rdc[2] = *(const volatile uint32_t *)0xF3010500u;
            dw0->w0_after_rdc[3] = *(const volatile uint32_t *)0xF3010504u;
            dw0->w0_after_rdc[4] = *(const volatile uint32_t *)0xF3010510u;
            dw0->w0_after_rdc[5] = *(const volatile uint32_t *)0xF301054Cu;
            dw0->w0_after_rdc[6] = *(const volatile uint32_t *)0xF3000118u;
            dw0->w0_after_rdc[7] = *(const volatile uint32_t *)0xF3000178u;
            dw0->w0_after_rdc[8] = *(const volatile uint32_t *)0xF3002380u;
            dw0->w0_after_rdc[9] = *(const volatile uint32_t *)0xF3002384u;
            dw0->w0_after_rdc[10] = *(const volatile uint32_t *)0xF3002388u;
            dw0->w0_after_rdc[11] = *(const volatile uint32_t *)0xF30023A0u;
            snap_rdcw0_hw(dw0->rdcw0_hw_rec_arm);
            snap_cam_ctrl(dw0->cam_ctrl_rec);
        }
        g_w0_last_test_flags = test_flags;
    }
}
#endif

static void w0_raw_disarm(zvp_craw_shm_t *s, zvp_craw_dbg_t *d) {
    if (d->dfe_ch_pa[3] == 0x5730u) {
        volatile uint32_t *w0 = (volatile uint32_t *)0xF3002380u;
        if (d->dfe_ch_pa[5] >= 2u) {
            /* 1) 立即停止 W0 3D 自动回绕 DMA */
            w0[0x00u / 4u] = 2u;
            mem_barrier();
            for (uint32_t i = 0u; i < 4096u; ++i) {
                if ((w0[0x04u / 4u] & 0x80000000u) == 0u) break;
            }
            /* 2) 按启动逆序完整还原备份的上游开关与描述符 */
            *(volatile uint32_t *)0xF3000478u = d->w0_raw_backup[3];
            *(volatile uint32_t *)0xF3000038u = d->w0_raw_backup[2];
            *(volatile uint32_t *)0xF3000C10u = d->w0_raw_backup[5];
            *(volatile uint32_t *)0xF3000C04u = d->w0_raw_backup[4];
            if ((d->w0_raw_backup[0] & 0x18u) == 0u) {
                *(volatile uint32_t *)0xF3000004u = 0x18u;
            }
            if ((d->w0_raw_backup[1] & 0x18u) == 0u) {
                *(volatile uint32_t *)0xF300000Cu = 0x18u;
            }
            uint32_t clr118 = 0x18u & ~d->dcv_raw_backup[10];
            uint32_t clr178 = 0x18u & ~d->dcv_raw_backup[11];
            if (clr118 != 0u) {
                *(volatile uint32_t *)0xF300011Cu = clr118;
            }
            if (clr178 != 0u) {
                *(volatile uint32_t *)0xF300017Cu = clr178;
            }
            *(volatile uint32_t *)0xF3010400u = d->dcv_raw_backup[6];
            *(volatile uint32_t *)0xF301040Cu = d->dcv_raw_backup[7];
            *(volatile uint32_t *)0xF3010404u = d->w0_raw_backup[7];
            *(volatile uint32_t *)0xF3010414u = d->w0_raw_backup[8];
            *(volatile uint32_t *)0xF3010430u = d->dcv_raw_backup[8];
            *(volatile uint32_t *)0xF3010434u = d->dcv_raw_backup[9];
            *(volatile uint32_t *)0xF301000Cu = d->w0_raw_backup[6];
            *(volatile uint32_t *)0xF30023A0u = d->w0_raw_backup[10];
            *(volatile uint32_t *)0xF30023A4u = d->w0_raw_backup[11];
            *(volatile uint32_t *)0xF30023A8u = d->dcv_raw_backup[0];
            *(volatile uint32_t *)0xF30023ACu = d->dcv_raw_backup[1];
            *(volatile uint32_t *)0xF30023B0u = d->dcv_raw_backup[2];
            *(volatile uint32_t *)0xF30023B4u = d->dcv_raw_backup[3];
            *(volatile uint32_t *)0xF30023B8u = d->dcv_raw_backup[4];
            *(volatile uint32_t *)0xF30023BCu = d->dcv_raw_backup[5];
            *(volatile uint32_t *)0xF3002380u = d->w0_raw_backup[9];
            mem_barrier();
        }
        d->dfe_ch_pa[3] = 0u;
    }
    d->dfe_ch_pa[5] = 0u;
    d->dfe_ch_pa[7] = 0xFFFFFFFFu;
    d->rec_w0_state = 0u;
    s->rec_state = 0u;
    mem_barrier();
}

/* Movie REC 期 CamCore::W0 (0xF3002380) 3D 自动回绕连续多帧环形写入
 * 配方与 2026-12-23 真机 HD 30P 满高 2016x1134 实证完全一致：
 *   - 默认: 硬件 cRAW (encType=2, 1.0 B/px, 2,286,144 B/帧, 实测 30.0 fps 零丢帧 8/8 满环)
 *   - 回退 (SHM->flags & (1u<<18)): 无压真 12-bit << 2 Bayer (encType=1, 2.0 B/px, 4,572,288 B/帧)
 *   - 高频 (200Hz zvp_spy_dfe_main) 保活 HEAD0 bit0=1，并按 cu(0xF3002390) 槽切换推进 write_seq */
static void w0_raw_rec_service(zvp_craw_shm_t *s, zvp_craw_dbg_t *d, uint32_t allow_wait) {
    (void)allow_wait;
    if (s->rec_state == 0u || s->mode != ZVP_CRAW_LIRO_RAW_W0 ||
        s->ring_base_pa == 0u || s->slot_count <= 1u) {
        return;
    }
    const uint32_t w_px = 2016u;
    const uint32_t h_px = 1134u;
    const uint32_t use_uncomp = (s->flags & (1u << 18)) ? 1u : 0u;
    const uint32_t wb = use_uncomp ? (w_px * 2u) : w_px;     /* 2016 B (cRAW) or 4032 B (uncomp) */
    const uint32_t frame_bytes = wb * h_px;                  /* 2,286,144 B or 4,572,288 B */
    if (s->frame_stride < frame_bytes) {
        return;
    }
    volatile uint32_t *w0 = (volatile uint32_t *)0xF3002380u;

    /* Stage 0 -> 1: 确认 CamCore 已上电 (TOP0 >= 0x100) 再碰寄存器 */
    if (d->dfe_ch_pa[5] < 2u) {
        uint32_t top0 = *(const volatile uint32_t *)0xF3000000u;
        if ((top0 & 0x3F00u) == 0u) {
            return;
        }
        /* 计算环槽数 (禁用除法指令, 改用减法循环) */
        uint32_t stride = s->frame_stride;
        uint32_t nslots = 0u, rem = s->ring_total_bytes;
        while (rem >= stride && nslots < s->slot_count) {
            nslots++;
            rem -= stride;
        }
        if (nslots < 2u) return;
        uint32_t frame_skip = stride - frame_bytes;
        uint32_t total_ring = stride * nslots;
        uint32_t v_wrap = (uint32_t)((int32_t)frame_skip - (int32_t)total_ring);
        uint32_t v_blks = 71441u; /* (2016 * 1134) / 32 - 1 = 0x11711 */

        /* 备份现场寄存器 (存入 DBG 预留备份数组, 零 ABI 偏移变更) */
        d->w0_raw_backup[0]  = top0;
        d->w0_raw_backup[1]  = *(const volatile uint32_t *)0xF3000008u;
        d->w0_raw_backup[2]  = *(const volatile uint32_t *)0xF3000038u;
        d->w0_raw_backup[3]  = *(const volatile uint32_t *)0xF3000478u;
        d->w0_raw_backup[4]  = *(const volatile uint32_t *)0xF3000C04u;
        d->w0_raw_backup[5]  = *(const volatile uint32_t *)0xF3000C10u;
        d->w0_raw_backup[6]  = *(const volatile uint32_t *)0xF301000Cu;
        d->w0_raw_backup[7]  = *(const volatile uint32_t *)0xF3010404u;
        d->w0_raw_backup[8]  = *(const volatile uint32_t *)0xF3010414u;
        d->w0_raw_backup[9]  = w0[0x00u / 4u];
        d->w0_raw_backup[10] = w0[0x20u / 4u];
        d->w0_raw_backup[11] = w0[0x24u / 4u];
        d->dcv_raw_backup[0] = w0[0x28u / 4u];
        d->dcv_raw_backup[1] = w0[0x2Cu / 4u];
        d->dcv_raw_backup[2] = w0[0x30u / 4u];
        d->dcv_raw_backup[3] = w0[0x34u / 4u];
        d->dcv_raw_backup[4] = w0[0x38u / 4u];
        d->dcv_raw_backup[5] = w0[0x3Cu / 4u];
        d->dcv_raw_backup[6] = *(const volatile uint32_t *)0xF3010400u;
        d->dcv_raw_backup[7] = *(const volatile uint32_t *)0xF301040Cu;
        d->dcv_raw_backup[8] = *(const volatile uint32_t *)0xF3010430u;
        d->dcv_raw_backup[9] = *(const volatile uint32_t *)0xF3010434u;
        d->dcv_raw_backup[10] = *(const volatile uint32_t *)0xF3000118u;
        d->dcv_raw_backup[11] = *(const volatile uint32_t *)0xF3000178u;

        /* 1) 停并软复位 W0 (清除可能遗留的 BUSY) */
        w0[0x00u / 4u] = 2u;
        w0[0x04u / 4u] = (1u << 30);
        mem_barrier();
        for (uint32_t k = 0u; k < 2048u; ++k) {
            if ((w0[0x04u / 4u] & 0x80000000u) == 0u) break;
        }

        /* 2) RdcW0 配置: 默认 case 2 硬件 cRAW (1.0 B/px); flags bit18 回退无压旁路 (2.0 B/px) */
        if (!use_uncomp) {
            *(volatile uint32_t *)0xF3000118u = d->dcv_raw_backup[10] | 0x18u;
            *(volatile uint32_t *)0xF3000178u = d->dcv_raw_backup[11] | 0x18u;
            *(volatile uint32_t *)0xF301000Cu = 1u;
            *(volatile uint32_t *)0xF301040Cu = 0u;
            *(volatile uint32_t *)0xF3010400u = 0u;
            *(volatile uint32_t *)0xF3010404u = 0u;
            *(volatile uint32_t *)0xF3010414u = v_blks;
            *(volatile uint32_t *)0xF3010420u = 0x0C8007D0u;
            *(volatile uint32_t *)0xF3010424u = 0x1FA41644u;
            *(volatile uint32_t *)0xF3010428u = 0x1C200FA0u;
            *(volatile uint32_t *)0xF301042Cu = 0x2F2B2742u;
            *(volatile uint32_t *)0xF3010430u = 0x00030000u;
            *(volatile uint32_t *)0xF3010434u = 0x000028A0u;
        } else {
            *(volatile uint32_t *)0xF301000Cu = 0u;
            *(volatile uint32_t *)0xF3010404u = 0u;
            *(volatile uint32_t *)0xF3010414u = v_blks;
        }
        *(volatile uint32_t *)0xF3010004u = 0u;
        mem_barrier();
        *(volatile uint32_t *)0xF3010004u = 1u;
        mem_barrier();

        /* 3) 配置 W0 3D 自动回绕环形描述符 */
        w0[0x20u / 4u] = s->ring_base_pa;
        w0[0x24u / 4u] = wb;
        w0[0x28u / 4u] = 0u;
        w0[0x2Cu / 4u] = h_px - 1u;
        w0[0x30u / 4u] = frame_skip;
        w0[0x34u / 4u] = nslots - 1u;
        w0[0x38u / 4u] = v_wrap;
        w0[0x3Cu / 4u] = 0xFFFFu;
        mem_barrier();

        /* 4) 上游使能 + HEAD0 bit0 置位 + 启动 W0 GO=3 */
        *(volatile uint32_t *)0xF3000C04u = 0u;
        *(volatile uint32_t *)0xF3000C10u = 1u;
        *(volatile uint32_t *)0xF3000008u = 0x18u;
        *(volatile uint32_t *)0xF3000000u = 0x18u;
        *(volatile uint32_t *)0xF3000038u = 0x100u;
        *(volatile uint32_t *)0xF3000478u = d->w0_raw_backup[3] | 1u;
        mem_barrier();
        w0[0x00u / 4u] = 3u;
        mem_barrier();

        s->write_seq = 0u;
        s->read_seq = 0u;
        s->drop_seq = 0u;
        s->last_ring_pa_written = 0u;
        s->slot_count = nslots;
        s->target_w = w_px;
        s->target_h = h_px;
        s->target_enc_type = use_uncomp ? 1u : 2u; /* 2=ZVP_USB_REC_ENC_CRAW, 1=BAYER16 */
        d->w0_raw_cfg_rc[0] = 0u;
        d->w0_raw_cfg_rc[1] = 0u;
        d->w0_raw_cfg_rc[2] = w_px;
        d->w0_raw_cfg_rc[3] = h_px;
        d->dfe_ch_pa[3] = 0x5730u;
        d->dfe_ch_pa[4] = 2u;
        d->dfe_ch_pa[5] = 2u;
        d->dfe_ch_pa[7] = 0xFFFFFFFFu;
        d->rec_w0_cur_pa = s->ring_base_pa;
        d->rec_w0_done_cnt = 0u;
        d->rec_w0_state = 2u;
        d->rec_w0_arm_cnt++;
        dcache_clean_mva(&s->target_w);
        dcache_clean_mva(&s->write_seq);
        mem_barrier();
        return;
    }

    /* Stage 2 运行态 (200Hz 高频调用): 保活 HEAD0 bit0=1 (消除 10ms 轮询丢帧!) */
    uint32_t h478 = *(const volatile uint32_t *)0xF3000478u;
    if ((h478 & 1u) == 0u) {
        *(volatile uint32_t *)0xF3000478u = h478 | 1u;
        mem_barrier();
    }

    uint32_t cu = w0[0x10u / 4u];
    d->rec_w0_last_ctrl = w0[0x00u / 4u];
    d->rec_w0_last_stat = w0[0x04u / 4u];
    d->rec_w0_last_cu = cu;

    uint32_t base = s->ring_base_pa;
    uint32_t stride = s->frame_stride;
    uint32_t nslots = s->slot_count;
    uint32_t ring_end = base + stride * nslots;
    if (cu < base || cu >= ring_end || nslots < 2u) {
        return;
    }

    /* 减法循环算硬件当前槽号 hw_slot (避免 __aeabi_uidiv) */
    uint32_t rel = cu - base;
    uint32_t hw_slot = 0u;
    while (rel >= stride && (hw_slot + 1u) < nslots) {
        rel -= stride;
        hw_slot++;
    }

    uint32_t prev_slot = d->dfe_ch_pa[7];
    if (prev_slot == 0xFFFFFFFFu) {
        d->dfe_ch_pa[7] = hw_slot;
        d->rec_w0_cur_pa = base + hw_slot * stride;
        mem_barrier();
        return;
    }

    /* 硬件 3D 环每推进到一个新槽，说明 prev_slot 已完整写完并提交 */
    if (hw_slot != prev_slot) {
        uint32_t guard = 0u;
        while (prev_slot != hw_slot && guard < nslots) {
            s->last_ring_pa_written = base + prev_slot * stride;
            uint32_t wseq = s->write_seq;
            uint32_t rseq = liro_read_rseq(s);
            if ((wseq - rseq) < (nslots - 1u)) {
                s->write_seq = wseq + 1u;
            } else {
                s->drop_seq++;
            }
            d->rec_w0_done_cnt++;
            prev_slot++;
            if (prev_slot >= nslots) prev_slot = 0u;
            guard++;
        }
        d->dfe_ch_pa[7] = hw_slot;
        d->rec_w0_cur_pa = base + hw_slot * stride;
        dcache_clean_mva(&s->write_seq);
        mem_barrier();
    }
}

/* Movie REC 期 Port 4 (W1 @ 0xF3002400) 安全接管与多槽环形推进（Busy==0 门控防总线挂死） */
static void w1_sync_geometry(zvp_craw_shm_t *s, zvp_craw_dbg_t *d, const volatile uint32_t *w1) {
    if (d->dfe_ch_sz[3] == 0x5732u) return; /* v41: core1 W1 接管后几何由 w1c1_setup 锁定 */
    uint32_t hw_lstride = w1[0x24u / 4u];
    uint32_t hw_lines   = w1[0x2Cu / 4u] + 1u;
    if (hw_lstride < 256u || hw_lstride > 16384u || (hw_lstride & 1u) != 0u ||
        hw_lines < 64u || hw_lines > 4096u) {
        return;
    }
    uint32_t hw_fbytes = hw_lstride * hw_lines;
    uint32_t need_stride = (hw_fbytes + 0xFFFFu) & ~0xFFFFu;
    if (need_stride == 0u || (need_stride * 2u) > s->ring_total_bytes) {
        return;
    }
    uint32_t hw_w = hw_lstride >> 1;
    uint32_t need_recalc = (d->rec_w0_state == 1u) ||
                           (hw_fbytes > s->frame_stride) ||
                           (s->write_seq == 0u && (s->target_w != hw_w || s->target_h != hw_lines));
    if (!need_recalc) {
        return;
    }
    uint32_t slots = 0u, rem = s->ring_total_bytes;
    while (rem >= need_stride) {
        slots++;
        rem -= need_stride;
    }
    if (slots < 2u) {
        return;
    }
    uint32_t grew = (need_stride > s->frame_stride) && (d->rec_w0_state == 2u);
    s->frame_stride = need_stride;
    s->slot_count = slots;
    s->target_w = hw_w;
    s->target_h = hw_lines;
    s->target_enc_type = 0x59565955u; /* 'UYVY' */
    if (grew) {
        d->dfe_ch_pa[7] = 0u;
        d->rec_w0_state = 1u;
    }
    mem_barrier();
    dcache_clean_mva(&s->rec_state);
    dcache_clean_mva(&s->write_seq);
}

static void w1_rec_service_locked(zvp_craw_shm_t *s, zvp_craw_dbg_t *d, uint32_t allow_wait) {
    if (s->rec_state == 0u || s->mode != ZVP_CRAW_LIRO_ARM_2K ||
        s->ring_base_pa == 0u || s->ring_total_bytes < 0x00500000u) {
        return;
    }
    volatile uint32_t *w1 = (volatile uint32_t *)0xF3002400u;
    w1_sync_geometry(s, d, w1);
    if (s->frame_stride == 0u || s->slot_count <= 1u ||
        (s->frame_stride * 2u) > s->ring_total_bytes) {
        return;
    }
    uint32_t ring_end = s->ring_base_pa + s->ring_total_bytes;
    if (d->rec_w0_state == 1u) {
        uint32_t cur_slot = d->dfe_ch_pa[7];
        if (cur_slot >= s->slot_count) {
            cur_slot = 0u;
            d->dfe_ch_pa[7] = 0u;
        }
        uint32_t slot_pa = s->ring_base_pa + cur_slot * s->frame_stride;
        if (slot_pa < s->ring_base_pa || (slot_pa + s->frame_stride) > ring_end) {
            return;
        }
        /* 仅在首帧准备时抓拍 W1 原始配置用于停录精准还原 */
        if (d->dfe_ch_pa[3] != 0x5731u) {
            copy_mmio32(d->rec_w0_at_arm, 0xF3002400u, 16u);
            snap_aif_bus(d->aif_bus_rec_arm);
            snap_rdcw0_hw(d->rdcw0_hw_rec_arm);
            d->dfe_ch_pa[0] = w1[0x00u / 4u];
            d->dfe_ch_pa[1] = w1[0x20u / 4u];
            d->dfe_ch_pa[2] = w1[0x24u / 4u];
            d->dfe_ch_pa[3] = 0x5731u; /* 'W1' */
            d->rec_rdc_at_arm[0] = w1[0x28u / 4u];
            d->rec_rdc_at_arm[1] = w1[0x2Cu / 4u];
            d->rec_rdc_at_arm[2] = *(const volatile uint32_t *)0xF3010700u;
            d->rec_rdc_at_arm[3] = *(const volatile uint32_t *)0xF3010704u;
            d->rec_rdc_at_arm[4] = *(const volatile uint32_t *)0xF3010714u;
            d->rec_rdc_at_arm[5] = *(const volatile uint32_t *)0xF3010720u;
            d->rec_rdc_at_arm[6] = *(const volatile uint32_t *)0xF3000C04u;
            d->rec_rdc_at_arm[7] = *(const volatile uint32_t *)0xF3000C30u;
            d->dfe_ch_sz[0] = *(const volatile uint32_t *)(0x6413793Cu + 0x24u);
            d->dfe_ch_sz[1] = *(const volatile uint32_t *)(0x6413793Cu + 0x28u);
            if (d->dfe_ch_sz[1] >= 0x60000000u && d->dfe_ch_sz[1] < 0x68000000u) {
                d->dfe_ch_sz[2] = *(const volatile uint32_t *)(d->dfe_ch_sz[1]);
            }
        }
        uint32_t orig_ctrl = d->dfe_ch_pa[0];
        if (allow_wait && (w1[0x04u / 4u] & 0x80000000u) != 0u) {
            w1[0x00u / 4u] = orig_ctrl & ~1u;
            mem_barrier();
            for (uint32_t k = 0u; k < 65536u && (w1[0x04u / 4u] & 0x80000000u) != 0u; ++k) {
            }
        }
        if ((w1[0x04u / 4u] & 0x80000000u) == 0u) {
            ((void (*)(uint32_t))0x639E2385u)(4u);
            w1[0x20u / 4u] = slot_pa;
            mem_barrier();
            w1[0x00u / 4u] = (orig_ctrl & ~0x800u) | 1u;
            mem_barrier();
            d->rec_w0_cur_pa = slot_pa;
            d->rec_w0_state = 2u;
            d->rec_w0_arm_cnt++;
        } else {
            d->dfe_ch_pa[6]++; /* busy skip */
        }
        mem_barrier();
        return;
    }

    if (d->rec_w0_state == 2u) {
        uint32_t ctrl   = w1[0x00u / 4u];
        uint32_t stat   = w1[0x04u / 4u];
        uint32_t cu     = w1[0x10u / 4u];
        uint32_t base20 = w1[0x20u / 4u];
        d->rec_w0_last_ctrl = ctrl;
        d->rec_w0_last_stat = stat;
        d->rec_w0_last_cu   = cu;
        copy_mmio32(d->rec_w0_at_tick, 0xF3002400u, 16u);
        if (cu >= s->ring_base_pa && cu < ring_end) {
            s->last_ring_pa_written = cu;
        }

        uint32_t orig_ctrl = d->dfe_ch_pa[0];
        uint32_t run_ctrl  = ((ctrl != 0u ? ctrl : orig_ctrl) & ~0x800u) | 1u;
        /* v38: 原厂会把 ctrl 复位为 0x802 / dst 复位为 0xFF000000(Discard)，故先按 cu 是否落入
         * 环形区且 Busy==0 判定帧完成，再走夺回重挂分支 */
        uint32_t landed = (cu >= s->ring_base_pa && cu > d->rec_w0_cur_pa &&
                           cu <= ring_end && (stat & 0x80000000u) == 0u) ? 1u : 0u;
        if (landed != 0u) {
            /* 上一帧已完全结束 (Busy==0)：统计帧长并推进多槽环形 write_seq 唤醒 drainer / USB */
            uint32_t fbytes = cu - d->rec_w0_cur_pa;
            if (d->dfe_ch_pa[4] == 0u || fbytes < d->dfe_ch_pa[4]) {
                d->dfe_ch_pa[4] = fbytes;
            }
            if (fbytes > d->dfe_ch_pa[5]) {
                d->dfe_ch_pa[5] = fbytes;
            }
            d->rec_w0_done_cnt++;

            uint32_t used = s->write_seq - liro_read_rseq(s);
            uint32_t next_pa = d->rec_w0_cur_pa;
            if (used + 1u < s->slot_count) {
                uint32_t next_slot = d->dfe_ch_pa[7] + 1u;
                if (next_slot >= s->slot_count) {
                    next_slot = 0u;
                }
                uint32_t cand_pa = s->ring_base_pa + next_slot * s->frame_stride;
                if (cand_pa >= s->ring_base_pa && (cand_pa + s->frame_stride) <= ring_end) {
                    uint32_t next_seq = s->write_seq + 1u;
                    d->dfe_ch_pa[7] = next_slot;
                    mem_barrier();
                    s->write_seq = next_seq;
                    next_pa = cand_pa;
                }
            } else {
                /* 环将满，保留 read_seq 所在槽不被覆盖并原地复用 */
                s->drop_seq++;
            }
            dcache_clean_mva(&s->rec_state);
            dcache_clean_mva(&s->write_seq);

            w1[0x00u / 4u] = ctrl & ~1u;
            mem_barrier();
            ((void (*)(uint32_t))0x639E2385u)(4u);
            w1[0x20u / 4u] = next_pa;
            mem_barrier();
            w1[0x00u / 4u] = run_ctrl;
            mem_barrier();
            d->rec_w0_cur_pa = next_pa;
            d->rec_w0_arm_cnt++;
        } else if (base20 != d->rec_w0_cur_pa || (ctrl & 0x800u) != 0u) {
            /* 原厂将 W1 拉回 0xFF000000/Discard：仅在 Busy==0 时安全夺回 */
            d->rec_w0_err_cnt++;
            if (allow_wait && (w1[0x04u / 4u] & 0x80000000u) != 0u) {
                w1[0x00u / 4u] = ctrl & ~1u;
                mem_barrier();
                for (uint32_t k = 0u; k < 65536u && (w1[0x04u / 4u] & 0x80000000u) != 0u; ++k) {
                }
            }
            if ((w1[0x04u / 4u] & 0x80000000u) == 0u &&
                d->rec_w0_cur_pa >= s->ring_base_pa &&
                (d->rec_w0_cur_pa + s->frame_stride) <= ring_end) {
                ((void (*)(uint32_t))0x639E2385u)(4u);
                w1[0x20u / 4u] = d->rec_w0_cur_pa;
                mem_barrier();
                w1[0x00u / 4u] = run_ctrl;
                mem_barrier();
                d->rec_w0_arm_cnt++;
            } else {
                if (allow_wait) {
                    w1[0x00u / 4u] = ctrl;
                    mem_barrier();
                }
                d->dfe_ch_pa[6]++;
            }
        }
    }
    mem_barrier();
}

static void __attribute__((unused)) w1_rec_service(zvp_craw_shm_t *s, zvp_craw_dbg_t *d, uint32_t allow_wait) {
    if (__sync_lock_test_and_set(&g_w1_svc_lock, 1u) != 0u) {
        return;
    }
    w1_rec_service_locked(s, d, allow_wait);
    __sync_lock_release(&g_w1_svc_lock);
}

/* RdcW0::slot[7] (已知严格仅用 r0=this, r1=cfg[3]) */
typedef void (*fn_rdcw0_s7_t)(void *self, const uint32_t *cfg);
void hook_rdcw0_s7(void *self, uint32_t *cfg) {
    zvp_craw_shm_t *s = SHM;
    const uint32_t *use_cfg = cfg;
    uint32_t override_cfg[3];

    if (s->magic == ZVP_CRAW_SHM_MAGIC && s->mode != ZVP_CRAW_LIRO_BYPASS) {
        s->rdc_calls++;
        s->rdc_last_this = (uint32_t)self;
        s->rdc_last_lr   = (uint32_t)__builtin_return_address(0);
        if (cfg) {
            s->rdc_last_enc = cfg[0];
            s->rdc_last_w = cfg[1];
            s->rdc_last_h = cfg[2];
        }
        zvp_craw_dbg_t *d = DBG;
        ensure_dbg_init(d);
        if (cfg) {
            for (uint32_t i = 0; i < 6u; ++i) {
                d->rdc_cfg_words[i] = cfg[i];
            }
        }
        /* 若为 Core 0 RdcW0 (0x6413783c)，抓取 W0 (0xF3002380) 与 R0 (0xF3002200) 全寄存器组 */
        if ((uint32_t)self == 0x6413783Cu) {
            copy_mmio32(d->w0_at_rdc, 0xF3002380u, 32u);
            copy_mmio32(d->r0_at_rdc, 0xF3002200u, 32u);
            d->w0_at_rdc_valid = 1u;
            s->last_ring_pa_written = d->w0_at_rdc[4]; /* +0x10 = cuAdrs */
            s->dfe_rdcw0_last_cfg   = d->w0_at_rdc[11]; /* +0x2C = loop */
        }
        /* 静照阶段保持原厂传感器全幅尺寸，避免与 Ifmt 不匹配；仅录像期才覆盖 2K RDC */
        if (s->mode == ZVP_CRAW_LIRO_ARM_2K && s->rec_state != 0u &&
            (s->flags & ZVP_CRAW_FLAG_OVERRIDE_RDC) && cfg) {
            override_cfg[0] = s->target_enc_type ? s->target_enc_type : cfg[0];
            override_cfg[1] = s->target_w ? s->target_w : cfg[1];
            override_cfg[2] = s->target_h ? s->target_h : cfg[2];
            use_cfg = override_cfg;
        }
        mem_barrier();
    }
    ((fn_rdcw0_s7_t)(ZVP_AVCAM_ORIG_RDCW0_S7))(self, use_cfg);
    if (s->magic == ZVP_CRAW_SHM_MAGIC && s->mode != ZVP_CRAW_LIRO_BYPASS && (uint32_t)self == 0x6413783Cu) {
        zvp_craw_dbg_t *d = DBG;
        if (s->rec_state == 0u) {
            snap_cam_ctrl(d->cam_ctrl_still);
            snap_aif_bus(d->aif_bus_still);
            snap_rdcw0_hw(d->rdcw0_hw_still);
            if (s->mode == ZVP_CRAW_LIRO_SPY_ONLY) {
                snap_head0_regs(d->w0_head_regs);
                snap_dcv_hw(d);
            }
        }
        if (s->mode == ZVP_CRAW_LIRO_ARM_2K && s->ring_base_pa != 0u && s->rec_state == 0u) {
            volatile uint32_t *w0_pa_reg = (volatile uint32_t *)(0xF3002380u + 0x20u);
            d->w0_orig_start_pa = *w0_pa_reg;
            *w0_pa_reg = s->ring_base_pa;
            mem_barrier();
            d->w0_redirect_pa = *w0_pa_reg;
            d->w0_redirect_cnt++;
            s->last_ring_pa_written = d->w0_redirect_pa;
        }
        copy_mmio32(d->w0_after_rdc, 0xF3002380u, 32u);
        copy_mmio32(d->w1_at_idle, 0xF3002400u, 16u);
        copy_mmio32(d->w2_at_idle, 0xF3002480u, 16u);
        d->w0_after_rdc_valid = 1u;
        mem_barrier();
    }
}

static void snap_cam_ctrl(volatile uint32_t *dst) {
    dst[0]  = *(const volatile uint32_t *)0xF3000000u; /* TOP0 ctrl */
    dst[1]  = *(const volatile uint32_t *)0xF3000028u; /* TOP0 bussel */
    dst[2]  = *(const volatile uint32_t *)0xF3000118u;
    dst[3]  = *(const volatile uint32_t *)0xF300011Cu;
    dst[4]  = *(const volatile uint32_t *)0xF3000150u;
    dst[5]  = *(const volatile uint32_t *)0xF3000178u;
    dst[6]  = *(const volatile uint32_t *)0xF300017Cu;
    dst[7]  = *(const volatile uint32_t *)0xF3000408u; /* HEAD0 */
    dst[8]  = *(const volatile uint32_t *)0xF3000410u; /* HEAD0 status */
    dst[9]  = *(const volatile uint32_t *)0xF3000478u; /* TOP0/HEAD */
    dst[10] = *(const volatile uint32_t *)0xF3000684u; /* SUB size */
    dst[11] = *(const volatile uint32_t *)0xF3000904u; /* CAS0 */
    dst[12] = *(const volatile uint32_t *)0xF3000C00u; /* DEV0 ctrl */
    dst[13] = *(const volatile uint32_t *)0xF3000C04u; /* DEV0 mux (0x63775dd4) */
    dst[14] = *(const volatile uint32_t *)0xF3000C10u; /* DEV0 status */
    dst[15] = *(const volatile uint32_t *)0xF3000C30u; /* DEV0 crop/route */
    dst[16] = *(const volatile uint32_t *)0xF3000C68u; /* DEV0 W0/W1 en */
    dst[17] = *(const volatile uint32_t *)0xF3000CE0u; /* DEV0 cfg */
    dst[18] = *(const volatile uint32_t *)0xF3000D00u; /* DEV0 out */
    dst[19] = *(const volatile uint32_t *)0xF3000E00u;
    dst[20] = *(const volatile uint32_t *)0xF3010000u; /* RdcTop */
    dst[21] = *(const volatile uint32_t *)0xF3010004u; /* RdcTop trig */
    dst[22] = *(const volatile uint32_t *)0xF3010500u; /* RdcW0 cfg */
    dst[23] = *(const volatile uint32_t *)0xF3010A04u; /* Rdc sub */
}

static void snap_aif_bus(volatile uint32_t *dst) {
    dst[0]  = *(const volatile uint32_t *)0xF2804114u; /* tbl_188C[3] W0 bus/VMC ctrl */
    dst[1]  = *(const volatile uint32_t *)0xF2804118u; /* tbl_188C[4] W1 */
    dst[2]  = *(const volatile uint32_t *)0xF2804004u; /* tbl_188C[0] R0 */
    dst[3]  = *(const volatile uint32_t *)0xF2804008u; /* tbl_188C[1] R1 */
    dst[4]  = *(const volatile uint32_t *)0xF2807064u; /* tbl_6CC4[3] W0 bdmgr */
    dst[5]  = *(const volatile uint32_t *)0xF2807068u; /* tbl_6CC4[4] W1 */
    dst[6]  = *(const volatile uint32_t *)0xF2807004u; /* tbl_6CC4[0] R0 */
    dst[7]  = *(const volatile uint32_t *)0xF2802034u; /* ch3 0xF2802000+3*0x10+4 */
    dst[8]  = *(const volatile uint32_t *)0xF2802044u; /* ch4 W1 */
    dst[9]  = *(const volatile uint32_t *)0xF280411Cu; /* tbl_188C[5] W2 */
    dst[10] = *(const volatile uint32_t *)0xF2802004u; /* ch0 R0 */
    dst[11] = *(const volatile uint32_t *)0xF30023A8u; /* W0 +0x28 */
    dst[12] = *(const volatile uint32_t *)0xF30023ACu; /* W0 +0x2C */
    dst[13] = *(const volatile uint32_t *)0xF30023B0u; /* W0 +0x30 */
    dst[14] = *(const volatile uint32_t *)0xF30023B4u; /* W0 +0x34 */
    dst[15] = *(const volatile uint32_t *)0xF30023B8u; /* W0 +0x38 */
}

static void snap_rdcw0_hw(volatile uint32_t *dst) {
    dst[0]  = *(const volatile uint32_t *)0xF3010000u; /* RdcTop ctrl */
    dst[1]  = *(const volatile uint32_t *)0xF3010004u; /* RdcTop trig */
    dst[2]  = *(const volatile uint32_t *)0xF301000Cu; /* RdcW0 trig/en */
    dst[3]  = *(const volatile uint32_t *)0xF3010018u;
    /* 0x63D0DC40..0x63D0DD1A 实际写入的 RdcW0 寄存器位于 0xF3010700..0xF3010734 */
    dst[4]  = *(const volatile uint32_t *)0xF3010700u;
    dst[5]  = *(const volatile uint32_t *)0xF3010704u;
    dst[6]  = *(const volatile uint32_t *)0xF301070Cu;
    dst[7]  = *(const volatile uint32_t *)0xF3010714u;
    dst[8]  = *(const volatile uint32_t *)0xF3010720u;
    dst[9]  = *(const volatile uint32_t *)0xF3010730u;
    dst[10] = *(const volatile uint32_t *)0xF3010400u;
    dst[11] = *(const volatile uint32_t *)0xF3010404u;
    dst[12] = *(const volatile uint32_t *)0xF3010500u;
    dst[13] = *(const volatile uint32_t *)0xF3010504u;
    dst[14] = *(const volatile uint32_t *)0xF3010600u;
    dst[15] = *(const volatile uint32_t *)0xF3010A04u;
}

/* v40: 仿照 W0 RAW 通路，在 Enable 前置钩子里用固件端口 API 为 W1(port 4) 完成
 * RdcW1(mode 2) 配置 + 端口 4 配置 + 挂到环形槽 (仅 2K 模式 rec 期执行) */
static void w1_fw_setup_locked(zvp_craw_shm_t *s, zvp_craw_dbg_t *d) {
    volatile uint32_t *w1 = (volatile uint32_t *)0xF3002400u;
    uint32_t stride = w1[0x24u / 4u];
    uint32_t lines  = w1[0x2Cu / 4u] + 1u;
    if (stride < 512u || stride > 16384u || (stride & 1u) != 0u ||
        lines < 64u || lines > 4096u) {
        return;
    }
    uint32_t h = lines;
    if ((stride * lines) > s->frame_stride) {
        /* 无 libgcc: 不用除法, 逐行收缩到不超过槽步长 */
        uint32_t max_lines = 0u;
        while ((max_lines + 1u) * stride <= s->frame_stride) {
            max_lines++;
        }
        h = max_lines;
        if (h < 64u) return;
    }
    uint32_t w = stride >> 1;
    uint32_t cur_slot = d->dfe_ch_pa[7];
    if (cur_slot >= s->slot_count) cur_slot = 0u;
    uint32_t slot_pa = s->ring_base_pa + cur_slot * s->frame_stride;

    /* 1) RdcW1 mode 2 (cRAW) */
    uint32_t cfg[5] = {2u, w, h, 0u, 0u};
    int rc7 = ((int (*)(uint32_t, const uint32_t *))0x6377600Du)(0x6413785Cu, cfg);
    d->w0_raw_cfg_rc[0] = (uint32_t)rc7;
    d->w0_raw_cfg_rc[2] = w;
    d->w0_raw_cfg_rc[3] = h;

    /* 2) 端口 4 时钟/总线 + AIF 总线门控 (TOP0 为写 1 置位) */
    *(volatile uint32_t *)0xF3000008u = 0x10u;
    *(volatile uint32_t *)0xF3000000u = 0x10u;
    *(volatile uint32_t *)0xF3000118u = (*(const volatile uint32_t *)0xF3000118u) | 0x10u;
    *(volatile uint32_t *)0xF2804118u = 0x00000477u;
    *(volatile uint32_t *)0xF2807068u = 0x00000477u;
    mem_barrier();

    /* 3) 固件端口 API: 关通道 -> 下发 dst/stride -> 下发行数 */
    ((void (*)(uint32_t))0x639E226Du)(4u);
    uint8_t fp[20];
    for (uint32_t i = 0u; i < sizeof(fp); ++i) fp[i] = 0u;
    fp[0] = 1u;
    *(uint32_t *)(void *)(fp + 8u)  = slot_pa;
    *(uint32_t *)(void *)(fp + 12u) = stride;
    int rc_fn = ((int (*)(uint32_t, const void *))0x639E3755u)(4u, fp);
    uint8_t rp[24];
    for (uint32_t i = 0u; i < sizeof(rp); ++i) rp[i] = 0u;
    *(uint16_t *)(void *)(rp + 0u) = (uint16_t)(h - 1u);
    int rc_rc = ((int (*)(uint32_t, const void *))0x639E3879u)(4u, rp);
    d->w0_raw_cfg_rc[1] = ((uint32_t)(uint16_t)rc_fn) | ((uint32_t)(uint16_t)rc_rc << 16);

    /* 4) 复写门控并挂 W1 */
    *(volatile uint32_t *)0xF3000008u = 0x10u;
    *(volatile uint32_t *)0xF3000000u = 0x10u;
    *(volatile uint32_t *)0xF2804118u = 0x00000477u;
    *(volatile uint32_t *)0xF2807068u = 0x00000477u;
    mem_barrier();
    w1[0x1Cu / 4u] = 0x00001C0Bu;
    w1[0x08u / 4u] = 0u;
    w1[0x0Cu / 4u] = 0u;
    ((void (*)(uint32_t))0x639E2385u)(4u);
    w1[0x00u / 4u] = 2u;
    w1[0x20u / 4u] = slot_pa;
    w1[0x24u / 4u] = stride;
    w1[0x2Cu / 4u] = h - 1u;
    mem_barrier();
    w1[0x00u / 4u] = 3u;
    mem_barrier();
    /* RdcTop 影子锁存脉冲 (对照 W0 配方 0->1) */
    *(volatile uint32_t *)0xF3010004u = 0u;
    mem_barrier();
    *(volatile uint32_t *)0xF3010004u = 1u;
    mem_barrier();

    d->rec_w0_cur_pa = slot_pa;
    d->rec_w0_state = 2u;
    d->rec_w0_arm_cnt++;
    for (uint32_t i = 0u; i < 8u; ++i) {
        d->dcv_raw_backup[i] = *(const volatile uint32_t *)(0xF3010700u + i * 4u);
    }
    d->dfe_ch_pa[0] = 0x802u;
    d->dfe_ch_pa[1] = 0xFF000000u;
    d->dfe_ch_pa[3] = 0x5731u;
    mem_barrier();
}

static void __attribute__((unused)) w1_fw_setup(zvp_craw_shm_t *s, zvp_craw_dbg_t *d) {
    if (__sync_lock_test_and_set(&g_w1_svc_lock, 1u) != 0u) return;
    w1_fw_setup_locked(s, d);
    __sync_lock_release(&g_w1_svc_lock);
}

/* v41: 真正承载 4K 录像流的是 core1 W1 (port=10, 0xF3102400, 对象 0x6413819C, cu 会推进)。
 * 仿照 W0 RAW 配方用固件端口 API (ch=10) 配置 core1 W1 并把 dst 改挂到环形槽; 每次录制只做一次。 */
static void __attribute__((unused)) w1c1_setup_locked(zvp_craw_shm_t *s, zvp_craw_dbg_t *d) {
    volatile uint32_t *c1 = (volatile uint32_t *)0xF3102400u;
    uint32_t stride = c1[0x24u / 4u];
    uint32_t lines  = c1[0x2Cu / 4u] + 1u;
    if (stride < 512u || stride > 16384u || (stride & 1u) != 0u ||
        lines < 64u || lines > 4096u) {
        return;
    }
    uint32_t fbytes = stride * lines;
    uint32_t need = (fbytes + 0xFFFFu) & ~0xFFFFu;
    if (need == 0u || (need * 2u) > s->ring_total_bytes) return;
    uint32_t slots = 0u, rem = s->ring_total_bytes;
    while (rem >= need) {
        slots++;
        rem -= need;
    }
    if (slots < 2u) return;
    s->frame_stride = need;
    s->slot_count = slots;
    s->target_w = stride >> 1;
    s->target_h = lines;
    s->target_enc_type = 0x59565955u;
    mem_barrier();
    dcache_clean_mva(&s->rec_state);

    uint32_t cur_slot = d->dfe_ch_pa[7];
    if (cur_slot >= slots) cur_slot = 0u;
    uint32_t slot_pa = s->ring_base_pa + cur_slot * need;

    uint32_t rdc_obj = *(const volatile uint32_t *)(0x6413819Cu + 0x28u);
    if (rdc_obj < 0x40000000u || rdc_obj >= 0x90000000u) rdc_obj = 0x6413785Cu;
    d->w0_raw_cfg_rc[1] = rdc_obj;
    uint32_t cfg[5] = {2u, stride >> 1, lines, 0u, 0u};
    (void)((int (*)(uint32_t, const uint32_t *))0x6377600Du)(rdc_obj, cfg);

    ((void (*)(uint32_t))0x639E226Du)(10u);
    uint8_t fp[20];
    for (uint32_t i = 0u; i < sizeof(fp); ++i) fp[i] = 0u;
    fp[0] = 1u;
    *(uint32_t *)(void *)(fp + 8u)  = slot_pa;
    *(uint32_t *)(void *)(fp + 12u) = stride;
    int rc_fn = ((int (*)(uint32_t, const void *))0x639E3755u)(10u, fp);
    uint8_t rp[24];
    for (uint32_t i = 0u; i < sizeof(rp); ++i) rp[i] = 0u;
    *(uint16_t *)(void *)(rp + 0u) = (uint16_t)(lines - 1u);
    int rc_rc = ((int (*)(uint32_t, const void *))0x639E3879u)(10u, rp);
    d->w0_raw_cfg_rc[0] = ((uint32_t)(uint16_t)rc_fn) | ((uint32_t)(uint16_t)rc_rc << 16);

    c1[0x1Cu / 4u] = 0x00001C0Bu;
    c1[0x08u / 4u] = 0u;
    c1[0x0Cu / 4u] = 0u;
    ((void (*)(uint32_t))0x639E2385u)(10u);
    c1[0x00u / 4u] = 2u;
    c1[0x20u / 4u] = slot_pa;
    c1[0x24u / 4u] = stride;
    c1[0x2Cu / 4u] = lines - 1u;
    mem_barrier();
    c1[0x00u / 4u] = 3u;
    mem_barrier();

    d->rec_w0_cur_pa = slot_pa;
    d->rec_w0_arm_cnt++;
    for (uint32_t i = 0u; i < 8u; ++i) {
        d->dcv_raw_backup[i] = *(const volatile uint32_t *)(0xF3110700u + i * 4u);
    }
    d->dfe_ch_sz[3] = 0x5732u; /* 'W1c1' 已挂载标记 */
    mem_barrier();
}

static void __attribute__((unused)) w1c1_setup(zvp_craw_shm_t *s, zvp_craw_dbg_t *d) {
    if (__sync_lock_test_and_set(&g_w1_svc_lock, 1u) != 0u) return;
    if (d->dfe_ch_sz[3] != 0x5732u) {
        w1c1_setup_locked(s, d);
    }
    __sync_lock_release(&g_w1_svc_lock);
}

/* 记录 CamCore::CamAif::Enable (0x64587280) */
void zvp_spy_dfe_rdc_s10(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                         uint32_t caller_lr) {
    (void)r1; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    s->dfe_rdc_calls++;
    /* 93Hz Enable 侧轻量协同保活 HEAD0 bit0=1，与 Disable(96Hz) 合计 ~189Hz 零丢帧 */
    if (s->mode == ZVP_CRAW_LIRO_RAW_W0 && d->dfe_ch_pa[3] == 0x5730u && d->dfe_ch_pa[5] >= 2u) {
        uint32_t h478 = *(const volatile uint32_t *)0xF3000478u;
        if ((h478 & 1u) == 0u) {
            *(volatile uint32_t *)0xF3000478u = h478 | 1u;
            mem_barrier();
        }
    }
    s->dfe_rdc_enc = r0;
    if (s->rec_state != 0u) {
        d->rec_dfe_rdc_calls++;
        d->rec_last_camcore_this = r0;
    }
    if (r0 >= 0x60000000u && r0 < 0x80000000u) {
        uint32_t port = *(const volatile uint32_t *)(r0 + 0x20u);
        s->dfe_rdc_w = port;
        s->dfe_rdc_h = *(const volatile uint32_t *)(r0 + 0x28u);
        if (port < 8u) {
            d->camaif_port_hits[port]++;
            d->v18_aif_en_lr[port] = caller_lr;
            if (s->rec_state != 0u) {
                d->v18_aif_en_rec_lr[port] = caller_lr;
                if (port == 4u && d->v18_rec_camdev_regs[0] == 0u) {
                    snap_cam_ctrl(d->v18_rec_camdev_regs);
                }
                if (port == 4u && d->aif_bus_rec_arm[0] == 0u) {
                    snap_aif_bus(d->aif_bus_rec_arm);
                    snap_rdcw0_hw(d->rdcw0_hw_rec_arm);
                }
            }
        }
        if (s->rec_state != 0u && port < 16u) {
            d->rec_port_hits[port]++;
            if (port == 10u) {
                d->w1x_en10++;
            }
            if (port < 6u) {
                snap_aif_5(d->core0_rec_regs[port], 0xF3002200u + (port << 7));
            } else if (port < 12u) {
                snap_aif_5(d->core1_rec_regs[port - 6u], 0xF3102200u + ((port - 6u) << 7));
            }
        }
    }
    if (r0 == 0x6413790Cu) {
        d->camaif0_en_calls++;
        snap_cam_ctrl(d->cam_ctrl_still);
        if (s->rec_state == 0u && (*(const volatile uint32_t *)0xF3000000u & 0x40u) != 0u) {
            snap_head0_regs(d->w0_head_regs);
        }
        copy_mmio32(d->w0_at_en, 0xF3002380u, 32u);
        d->w0_at_en_valid = 1u;
    }
#if ZVP_W1_TAKEOVER
    if (r0 == 0x6413793Cu && s->rec_state != 0u && s->mode == ZVP_CRAW_LIRO_ARM_2K) {
        w1_fw_setup(s, d);
    }
#endif
    mem_barrier();
}

/* 记录 CamCore::CamAif::Disable (0x64587284)：在传输完成后采集 R0/R1/W0/W1/W2 寄存器 */
void zvp_spy_dfe_rdc_cfg(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r1; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    s->dfe_rdc2_calls++;
    if (s->rec_state != 0u) {
        d->rec_dfe_rdc2_calls++;
        if (r0 >= 0x60000000u && r0 < 0x80000000u) {
            uint32_t port = *(const volatile uint32_t *)(r0 + 0x20u);
            if (port == 4u) d->w1x_dis4++;
            if (port == 10u) {
                d->w1x_dis10++;
            }
            if (port < 6u) {
                snap_aif_5(d->core0_rec_regs[port], 0xF3002200u + (port << 7));
            } else if (port < 12u) {
                snap_aif_5(d->core1_rec_regs[port - 6u], 0xF3102200u + ((port - 6u) << 7));
            }
        }
    }
    if (r0 == 0x6413790Cu) {
        d->camaif0_dis_calls++;
        copy_mmio32(d->w0_at_dis, 0xF3002380u, 16u);
        d->dcv_hw_rec_fregs[0] = *(const volatile uint32_t *)0xF3010008u;
        d->dcv_hw_rec_fregs[1] = *(const volatile uint32_t *)0xF3010010u;
        d->dcv_hw_rec_fregs[2] = *(const volatile uint32_t *)0xF3010100u;
        d->dcv_hw_rec_fregs[3] = *(const volatile uint32_t *)0xF3010200u;
        d->dcv_hw_rec_fregs[4] = *(const volatile uint32_t *)0xF3000C30u;
        d->dcv_hw_rec_fregs[5] = *(const volatile uint32_t *)0xF3000E10u;
        snap_dev0_regs(d->rec_w0_at_arm, d->rec_rdc_at_arm, d->v18_ctrl_s17_w);
        if (d->w0_at_dis[4] != 0u) {
            s->last_ring_pa_written = d->w0_at_dis[4]; /* +0x10 = cuAdrs */
        }
    } else if (r0 == 0x6413793Cu) { /* port 4: W1 */
        if (s->rec_state != 0u) {
            copy_mmio32(d->w1_at_rec, 0xF3002400u, 16u);
            d->w1_at_rec_valid = 1u;
#if ZVP_W1_TAKEOVER
            if (s->mode == ZVP_CRAW_LIRO_ARM_2K) {
                w1_rec_service(s, d, 0u);
            }
#endif
        } else {
            copy_mmio32(d->w1_at_idle, 0xF3002400u, 16u);
        }
    } else if (r0 == 0x6413796Cu) { /* port 5: W2 */
        if (s->rec_state != 0u) {
            copy_mmio32(d->w2_at_rec, 0xF3002480u, 16u);
            d->w2_at_rec_valid = 1u;
        } else {
            copy_mmio32(d->w2_at_idle, 0xF3002480u, 16u);
        }
    } else if (r0 == 0x6413787Cu && s->rec_state != 0u) { /* port 0: R0 */
        copy_mmio32(d->r0_at_rec, 0xF3002200u, 16u);
    } else if (r0 == 0x641378AC && s->rec_state != 0u) { /* port 1: R1 */
        copy_mmio32(d->r1_at_rec, 0xF3002280u, 16u);
    }
    if (s->mode == ZVP_CRAW_LIRO_RAW_W0) {
        /* 仅在 USB 外录/测试置位 SHM->rec_state 时启动/维持 CamCore::W0 + RdcW0 3D 连续环 */
        dcache_inv_mva(&s->rec_state);
        dcache_inv_mva(&s->flags);
        if (s->rec_state != 0u) {
            w0_raw_rec_service(s, d, 0u);
        } else if (d->dfe_ch_pa[3] == 0x5730u) {
            w0_raw_disarm(s, d);
        }
    }
    mem_barrier();
}

/* 记录 Sequence_Movie.cpp #2 (0x64639128) */
void zvp_spy_dfe_main(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r1; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    s->dfe_main_calls++;
    s->dfe_main_r0 = r0;
    uint32_t wp = *(const volatile uint32_t *)0x6420B580u;
    zvp_craw_dbg_t *d = DBG;
    if (wp != 0u) {
        ensure_dbg_init(d);
        d->lpcm_wp_val = wp;
    }
    if (s->rec_state != 0u) {
        ensure_dbg_init(d);
        d->rec_dfe_main_calls++;
        const volatile uint32_t *bm = (const volatile uint32_t *)0x642069ACu;
        const volatile uint32_t *aw = (const volatile uint32_t *)0x64206674u;
        const volatile uint32_t *ad = (const volatile uint32_t *)0x641FDD34u;
        for (uint32_t i = 0; i < 8u; ++i) {
            d->adf_buffmgr_rec[i] = bm[i];
            d->adf_write_rec[i] = aw[i];
        }
        for (uint32_t i = 0; i < 36u; ++i) {
            d->adf_buffmgr_full[i] = bm[i];
        }
        /* +0x88..+0xBC (14 words) + +0xE4 / +0xE8 */
        for (uint32_t i = 0; i < 14u; ++i) {
            d->adf_bm_tail_rec[i] = bm[0x22u + i];
        }
        d->adf_bm_tail_rec[14] = bm[0xE4u / 4u];
        d->adf_bm_tail_rec[15] = bm[0xE8u / 4u];
        /* 0x641FDD34 +0x30..+0x8C (24 words) */
        for (uint32_t i = 0; i < 24u; ++i) {
            d->adf_1fdd34_rec[i] = ad[0x0Cu + i];
        }
        uint32_t wp_cur = ad[0x44u / 4u];
        if (wp_cur != 0u) {
            s->audio_ptr = wp_cur;
            if (d->adf_wp_min == 0u || wp_cur < d->adf_wp_min) d->adf_wp_min = wp_cur;
            if (wp_cur > d->adf_wp_max) d->adf_wp_max = wp_cur;
            if (d->adf_buffmgr_nz_pa != wp_cur) {
                d->adf_buffmgr_nz_pa = wp_cur;
                d->adf_wp_changes++;
            }
        }
        d->adf_buffmgr_nz_sz = ad[0x48u / 4u];
        uint32_t v70 = ad[0x70u / 4u];
        if (d->adf_70_first == 0u && v70 != 0u) d->adf_70_first = v70;
        if (v70 != 0u) d->adf_70_last = v70;
        snap_cam_ctrl(d->cam_ctrl_rec);

        /* 通过 arr_mode[ch](0x645217D6) 确认驱动曾配置该通道后再调用 DMAC accessor 抽样巡检 */
        if ((d->rec_dfe_main_calls & 15u) == 1u) {
            for (uint32_t idx = 0u; idx < 12u; ++idx) {
                uint32_t ch = (idx < 3u) ? (3u + idx)
                            : (idx < 6u) ? (9u + (idx - 3u))
                            : (idx < 11u) ? (18u + (idx - 6u))
                            : 24u;
                volatile uint32_t *dst = (idx < 6u) ? d->core0_rec_regs[idx]
                                                    : d->core1_rec_regs[idx - 6u];
                uint8_t mode_val = *(const volatile uint8_t *)(0x645217D6u + ch);
                if (mode_val != 0xFFu) {
                    dst[0] = ((uint32_t (*)(uint32_t))0x639E2241u)(ch);
                    dst[1] = ((uint32_t (*)(uint32_t))0x639E22A9u)(ch);
                    dst[2] = ((uint32_t (*)(uint32_t))0x639E231Du)(ch);
                    dst[3] = ((uint32_t (*)(uint32_t))0x639E2361u)(ch);
                } else {
                    dst[0] = 0xDEAD00FFu;
                    dst[1] = *(const volatile uint32_t *)(0x643EB19Cu + ch * 4u);
                    dst[2] = 0u;
                    dst[3] = 0u;
                }
            }
        }
#if ZVP_W1_TAKEOVER
        if (s->mode == ZVP_CRAW_LIRO_ARM_2K) {
            w1_rec_service(s, d, 1u);
        } else
#endif
        if (s->mode == ZVP_CRAW_LIRO_RAW_W0) {
            w0_raw_rec_service(s, d, 0u);
            d->dcv_hw_rec_fregs[0] = *(const volatile uint32_t *)0xF3010008u;
            d->dcv_hw_rec_fregs[1] = *(const volatile uint32_t *)0xF3010010u;
            d->dcv_hw_rec_fregs[2] = *(const volatile uint32_t *)0xF3010100u;
            d->dcv_hw_rec_fregs[3] = *(const volatile uint32_t *)0xF3010200u;
            d->dcv_hw_rec_fregs[4] = *(const volatile uint32_t *)0xF3000C30u;
            d->dcv_hw_rec_fregs[5] = *(const volatile uint32_t *)0xF3000E10u;
            snap_dev0_regs(d->v18_rec_ctrl_dump, d->rec_rdc_at_arm, d->v18_ctrl_s17_w);
        }
    } else if (s->mode == ZVP_CRAW_LIRO_RAW_W0 && d->dfe_ch_pa[3] == 0x5730u) {
        /* USB 外录或远程 REC_STOP 将 rec_state 置 0 后，5ms 内自动安全停机并还原现场 */
        ensure_dbg_init(d);
        w0_raw_disarm(s, d);
    }
    mem_barrier();
}

/* 记录 StateHandler (0x64575E28 -> 0x636ACEA5) 中的 ENC_PREPROC/POSTPROC 与 hsMovieRec 状态 */
void zvp_spy_state_hdl(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    s->state_calls++;
    s->state_last_this = r0;
    if (r1 >= 0x40000000u && r1 < 0x90000000u) {
        uint16_t msg_id = *(const volatile uint16_t *)(r1 + 2u);
        uint32_t hs = 0u, hs2 = 0u;
        if (msg_id == 0x0108u) {
            d->state_enc_pre_cnt++;
            if ((s->mode == ZVP_CRAW_LIRO_ARM_2K || s->mode == ZVP_CRAW_LIRO_RAW_W0) &&
                s->ring_base_pa != 0u && s->ring_total_bytes >= 0x00500000u) {
                const volatile uint32_t *ad = (const volatile uint32_t *)0x641FDD34u;
                if (s->mode == ZVP_CRAW_LIRO_ARM_2K) {
                    /* 按当前 W1 实际单帧尺寸 (3992*1122=4479024B -> 0x450000 64KB对齐) 划分多槽环形队列，不用除法指令 */
                    uint32_t slots = 0u, rem = s->ring_total_bytes;
                    while (rem >= 0x00450000u) {
                        slots++;
                        rem -= 0x00450000u;
                    }
                    s->frame_stride = 0x00450000u;
                    s->slot_count = (slots > 1u) ? slots : 2u;
                    s->target_w = 1996u;
                    s->target_h = 1122u;
                    s->target_enc_type = 0x59565955u; /* 'UYVY' */
                } else {
                    /* ZVP_CRAW_LIRO_RAW_W0: 默认 HD 30P 硬件 cRAW (2016x1134, 1B/px -> 0x22F000); bit18 无压 (0x45D000) */
                    uint32_t use_uncomp = (s->flags & (1u << 18)) ? 1u : 0u;
                    uint32_t min_stride = use_uncomp ? 0x0045D000u : 0x0022F000u;
                    if (s->frame_stride < min_stride) {
                        s->frame_stride = min_stride;
                    }
                    uint32_t slots = 0u, rem = s->ring_total_bytes;
                    while (rem >= s->frame_stride) {
                        slots++;
                        rem -= s->frame_stride;
                    }
                    s->slot_count = (slots > 1u) ? slots : 2u;
                    s->target_w = 2016u;
                    s->target_h = 1134u;
                    s->target_enc_type = use_uncomp ? 1u : 2u; /* 2=cRAW, 1=BAYER16 */
                }
                s->write_seq = 0u;
                s->read_seq = 0u;
                s->drop_seq = 0u;
                s->last_ring_pa_written = 0u;
                s->audio_ptr = ad[0x44u / 4u];
                d->rec_w0_arm_cnt = 0u;
                d->rec_w0_done_cnt = 0u;
                d->rec_w0_err_cnt = 0u;
                d->rec_w0_cur_pa = 0u;
                d->dfe_ch_pa[3] = 0u;
                d->dfe_ch_pa[4] = 0u;
                d->dfe_ch_pa[5] = 0u;
                d->dfe_ch_pa[6] = 0u;
                d->dfe_ch_pa[7] = 0u;
                d->rec_w0_state = 1u;
                d->dfe_ch_sz[3] = 0u; /* v41: 清除 core1 W1 已挂载标记 */
                __sync_lock_release(&g_w1_svc_lock);
                mem_barrier();
                dcache_clean_mva(&s->write_seq);
            }
            s->rec_state = 1u;
            dcache_clean_mva(&s->rec_state);
        } else if (msg_id == 0x0109u) {
            d->state_enc_post_cnt++;
            s->rec_state = 0u;
            dcache_clean_mva(&s->rec_state);
            if (d->dfe_ch_pa[3] == 0x5730u) {
                w0_raw_disarm(s, d);
            } else if (d->dfe_ch_pa[3] == 0x5731u) {
                d->dfe_ch_pa[3] = 0u;
            }
            d->rec_w0_state = 0u;
        } else if (msg_id == 0x0201u && *(const volatile uint32_t *)(r1 + 36u) == 528u) {
            uint32_t payload = *(const volatile uint32_t *)(r1 + 12u);
            if (payload >= 0x40000000u && payload < 0x90000000u) {
                hs  = *(const volatile uint8_t *)(payload + 0x52u);
                hs2 = *(const volatile uint8_t *)(payload + 0x53u);
                if (hs != 0u) {
                    s->rec_state = hs;
                    d->state_hs_nonzero_calls++;
                    if (hs > d->state_hs_max) d->state_hs_max = hs;
                    for (uint32_t i = 0; i < 23u; ++i) {
                        d->state_payload_rec[i] = ((const volatile uint32_t *)payload)[i];
                    }
                } else {
                    for (uint32_t i = 0; i < 23u; ++i) {
                        d->state_payload_idle[i] = ((const volatile uint32_t *)payload)[i];
                    }
                }
            }
        }
        uint32_t packed = ((hs2 & 0xFFu) << 24) | ((hs & 0xFFu) << 16) | (uint32_t)msg_id;
        s->state_last_msg_hs = packed;
        uint32_t idx = d->state_msg_idx++;
        d->state_msg_hist[idx & 15u] = packed;
    }
    mem_barrier();
}

/* 记录 DFECore::RdcW0::slot[10] (0x64588B58 -> 0x637A32BD) */
void zvp_spy_dfe_rdcw0(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    (void)r0; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    s->dfe_rdcw0_calls++;
    if (r1 >= 0x40000000u && r1 < 0x90000000u) {
        s->dfe_rdcw0_last_cfg = *(const volatile uint32_t *)r1;
    }
    mem_barrier();
}

#define ZVP_STR_1(x) #x
#define ZVP_STR(x)   ZVP_STR_1(x)

static int is_cam_ram_ptr(uint32_t p) {
    return (p >= 0x40000000u && p < 0x90000000u && (p & 3u) == 0u);
}

static void snap_ctrl_ports_if_needed(const zvp_craw_shm_t *s, zvp_craw_dbg_t *d,
                                      uint32_t ctrl_this) {
    if (!is_cam_ram_ptr(ctrl_this)) return;
    if (s->rec_state != 0u || d->v18_rec_ctrl_dump[0] == 0u) {
        const volatile uint32_t *p = (const volatile uint32_t *)(ctrl_this + 0x28u);
        for (uint32_t i = 0u; i < 16u; ++i) {
            d->v18_rec_ctrl_dump[i] = p[i];
        }
    }
}

/* v18 只读追踪: CamCore::RdcW1::slot[7] (0x645874D4 -> 0x6377600D) */
void zvp_spy_v18_rdcw1_s7(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                          uint32_t caller_lr) {
    (void)r0; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    d->v18_rdcw1_s7_calls++;
    d->v18_rdcw1_s7_lr = caller_lr;
    if (is_cam_ram_ptr(r1)) {
        const volatile uint32_t *cfg = (const volatile uint32_t *)r1;
        for (uint32_t i = 0u; i < 8u; ++i) {
            d->v18_rdcw1_s7_cfg[i] = cfg[i];
        }
    }
    mem_barrier();
}

/* v18 只读追踪: CamCore::RdcW1::slot[8] (0x645874D8 -> 0x63D0DC5D) */
void zvp_spy_v18_rdcw1_s8(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                          uint32_t caller_lr) {
    (void)r0; (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    d->v18_rdcw1_s8_calls++;
    d->v18_rdcw1_s8_lr = caller_lr;
    d->v18_rdcw1_s8_r1 = r1;
    mem_barrier();
}

/* v18 只读追踪: SplitEEController / EEController slot[2] (0x637730C5) */
void zvp_spy_v18_ctrl_s2(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                         uint32_t caller_lr) {
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    d->v18_ctrl_s2_calls++;
    d->v18_ctrl_s2_vptr = is_cam_ram_ptr(r0) ? *(const volatile uint32_t *)r0 : 0u;
    d->v18_ctrl_s2_lr = caller_lr;
    d->v18_ctrl_s2_r1 = r1;
    d->v18_ctrl_s2_r2 = r2;
    d->v18_ctrl_s2_r3 = r3;
    snap_ctrl_ports_if_needed(s, d, r0);
    mem_barrier();
}

/* v18 只读追踪: SplitEEController / EEController slot[17] (0x637721ED) */
void zvp_spy_v18_ctrl_s17(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                          uint32_t caller_lr) {
    (void)r2; (void)r3;
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    d->v18_ctrl_s17_calls++;
    d->v18_ctrl_s17_vptr = is_cam_ram_ptr(r0) ? *(const volatile uint32_t *)r0 : 0u;
    d->v18_ctrl_s17_lr = caller_lr;
    d->v18_ctrl_s17_r1 = r1;
    if (is_cam_ram_ptr(r1)) {
        const volatile uint32_t *w = (const volatile uint32_t *)r1;
        d->v18_ctrl_s17_w[0] = w[0x00u / 4u];
        d->v18_ctrl_s17_w[1] = w[0x04u / 4u];
        d->v18_ctrl_s17_w[2] = w[0x60u / 4u];
        d->v18_ctrl_s17_w[3] = w[0x68u / 4u];
        d->v18_ctrl_s17_w[4] = w[0x6Cu / 4u];
        d->v18_ctrl_s17_w[5] = w[0x70u / 4u];
        d->v18_ctrl_s17_w[6] = w[0x74u / 4u];
        d->v18_ctrl_s17_w[7] = w[0x78u / 4u];
    }
    snap_ctrl_ports_if_needed(s, d, r0);
    mem_barrier();
}

/* v18 只读追踪: SplitEEController::slot[22] (0x63774A69) */
void zvp_spy_v18_ctrl_s22(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                          uint32_t caller_lr) {
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    d->v18_ctrl_s22_calls++;
    d->v18_ctrl_s22_lr = caller_lr;
    d->v18_ctrl_s22_r1 = r1;
    d->v18_ctrl_s22_r2 = r2;
    d->v18_ctrl_s22_r3 = r3;
    snap_ctrl_ports_if_needed(s, d, r0);
    mem_barrier();
}

/* v18 只读追踪: SplitCapController::slot[23] (0x63773D59) */
void zvp_spy_v18_ctrl_s23(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                          uint32_t caller_lr) {
    zvp_craw_shm_t *s = SHM;
    if (s->magic != ZVP_CRAW_SHM_MAGIC || s->mode == ZVP_CRAW_LIRO_BYPASS) return;
    zvp_craw_dbg_t *d = DBG;
    ensure_dbg_init(d);
    d->v18_ctrl_s23_calls++;
    d->v18_ctrl_s23_lr = caller_lr;
    d->v18_ctrl_s23_r1 = r1;
    d->v18_ctrl_s23_r2 = r2;
    d->v18_ctrl_s23_r3 = r3;
    snap_ctrl_ports_if_needed(s, d, r0);
    mem_barrier();
}

/* 保留全部寄存器与调用者栈参数的 Thumb-2 裸蹦床（尾跳至原厂函数） */
#define DEFINE_NAKED_SPY_TRAMPOLINE(fn_name, helper_fn, orig_va) \
    __attribute__((naked)) void fn_name(void) {                  \
        __asm__ volatile (                                       \
            ".syntax unified\n"                                  \
            "push {r0, r1, r2, r3, r12, lr}\n"                   \
            "bl " #helper_fn "\n"                                \
            "pop  {r0, r1, r2, r3, r12, lr}\n"                   \
            "ldr  r12, 1f\n"                                     \
            "bx   r12\n"                                         \
            ".balign 4\n"                                        \
            "1: .word " ZVP_STR(orig_va) "\n"                    \
        );                                                       \
    }

#define DEFINE_NAKED_SPY_TRAMPOLINE_LR(fn_name, helper_fn, orig_va) \
    __attribute__((naked)) void fn_name(void) {                     \
        __asm__ volatile (                                          \
            ".syntax unified\n"                                     \
            "push {r0, r1, r2, r3, r12, lr}\n"                      \
            "sub  sp, sp, #8\n"                                     \
            "str  lr, [sp, #0]\n"                                   \
            "bl " #helper_fn "\n"                                   \
            "add  sp, sp, #8\n"                                     \
            "pop  {r0, r1, r2, r3, r12, lr}\n"                      \
            "ldr  r12, 1f\n"                                        \
            "bx   r12\n"                                            \
            ".balign 4\n"                                           \
            "1: .word " ZVP_STR(orig_va) "\n"                       \
        );                                                          \
    }

DEFINE_NAKED_SPY_TRAMPOLINE(hook_seq_movie,  zvp_spy_seq_movie,  ZVP_AVCAM_ORIG_SEQ_MOVIE)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_camrdc_cfg, zvp_spy_camrdc_cfg, ZVP_AVCAM_ORIG_CAMRDC_CFG)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_camaif_s4,  zvp_spy_camaif_s4,  ZVP_AVCAM_ORIG_CAMAIF_S4)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_ifmt_s4,    zvp_spy_ifmt_s4,    ZVP_AVCAM_ORIG_IFMT_S4)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_ifmt_s10,   zvp_spy_ifmt_s10,   ZVP_AVCAM_ORIG_IFMT_S10)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_dfe_rdc_s10, zvp_spy_dfe_rdc_s10, ZVP_AVCAM_ORIG_DFE_RDC_S10)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_dfe_rdc_cfg, zvp_spy_dfe_rdc_cfg, ZVP_AVCAM_ORIG_DFE_RDC_CFG)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_dfe_main,    zvp_spy_dfe_main,    ZVP_AVCAM_ORIG_DFE_MAIN)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_state_hdl,   zvp_spy_state_hdl,   ZVP_AVCAM_ORIG_STATE_HDL)
DEFINE_NAKED_SPY_TRAMPOLINE(hook_dfe_rdcw0,   zvp_spy_dfe_rdcw0,   ZVP_AVCAM_ORIG_DFE_RDCW0)

DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_rdcw1_s7,    zvp_spy_v18_rdcw1_s7, ZVP_AVCAM_EXT_ORIG_RDCW1_S7)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_rdcw1_s8,    zvp_spy_v18_rdcw1_s8, ZVP_AVCAM_EXT_ORIG_RDCW1_S8)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_spl_ee_s2,   zvp_spy_v18_ctrl_s2,  ZVP_AVCAM_EXT_ORIG_SPL_EE_S2)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_ee_s2,       zvp_spy_v18_ctrl_s2,  ZVP_AVCAM_EXT_ORIG_EE_S2)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_spl_ee_s17,  zvp_spy_v18_ctrl_s17, ZVP_AVCAM_EXT_ORIG_SPL_EE_S17)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_ee_s17,      zvp_spy_v18_ctrl_s17, ZVP_AVCAM_EXT_ORIG_EE_S17)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_spl_ee_s22,  zvp_spy_v18_ctrl_s22, ZVP_AVCAM_EXT_ORIG_SPL_EE_S22)
DEFINE_NAKED_SPY_TRAMPOLINE_LR(hook_ext_spl_cap_s23, zvp_spy_v18_ctrl_s23, ZVP_AVCAM_EXT_ORIG_SPL_CAP_S23)

/* 固定位于 0x6471AD00 的派发头，供用户态动态解析每个入口地址 */
__attribute__((section(".text.zvp_liro_header"), used))
const zvp_liro_dispatch_header_t zvp_liro_header = {
    ZVP_CRAW_SHM_MAGIC,
    ZVP_CRAW_SHM_VERSION,
    {
        (uint32_t)hook_seq_movie,
        (uint32_t)hook_rdcw0_s7,
        (uint32_t)hook_camrdc_cfg,
        (uint32_t)hook_camaif_s4,
        (uint32_t)hook_ifmt_s4,
        (uint32_t)hook_ifmt_s10,
        (uint32_t)hook_dfe_rdc_s10,
        (uint32_t)hook_dfe_rdc_cfg,
        (uint32_t)hook_dfe_main,
        (uint32_t)hook_state_hdl,
        (uint32_t)hook_dfe_rdcw0,
    },
    {
        (uint32_t)hook_ext_rdcw1_s7,
        (uint32_t)hook_ext_rdcw1_s8,
        (uint32_t)hook_ext_spl_ee_s2,
        (uint32_t)hook_ext_ee_s2,
        (uint32_t)hook_ext_spl_ee_s17,
        (uint32_t)hook_ext_ee_s17,
        (uint32_t)hook_ext_spl_ee_s22,
        (uint32_t)hook_ext_spl_cap_s23,
    }
};
