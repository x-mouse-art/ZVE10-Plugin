#ifndef ZVP_COLOR_SHM_H
#define ZVP_COLOR_SHM_H

/*
 * ZV-E10 净室自研色彩管道 LIRO 共享内存与头部 ABI 定义。
 * 同时供 ARMv7-A freestanding Hook、ARM Linux zvp_color_memtool 及主机测试复用。
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 预留物理/虚拟 RAM 区间（避开 av-cam.bin 与 zvp_craw 0x6471AC00..0x6471FFFF） */
/* 注: av-cam.bin RTOS VMA 映射至 Linux /dev/mem 物理地址为 PA = VMA - 0x60000000 */
#define ZVP_COLOR_PA_OFFSET         0x60000000U
#define ZVP_COLOR_VMA_TO_PA(vma)    ((uint32_t)(vma) - ZVP_COLOR_PA_OFFSET)

#define ZVP_COLOR_SHM_VMA           0x64720000U
#define ZVP_COLOR_SHM_PA            ZVP_COLOR_VMA_TO_PA(ZVP_COLOR_SHM_VMA)
#define ZVP_COLOR_SHM_SIZE          0x00004000U  /* 16 KiB */

#define ZVP_COLOR_CODE_VMA          0x64724000U
#define ZVP_COLOR_CODE_PA           ZVP_COLOR_VMA_TO_PA(ZVP_COLOR_CODE_VMA)
#define ZVP_COLOR_CODE_SIZE         0x00004000U  /* 16 KiB */

#define ZVP_COLOR_MAGIC             0x5A50434CU  /* "ZPCL" */
#define ZVP_COLOR_HDR_MAGIC         0x5A504348U  /* "ZPCH" */
#define ZVP_COLOR_PROTO_VER         1U

#define ZVP_COLOR_CAP_HOOK_CNT      7U
#define ZVP_COLOR_LIVE_HOOK_CNT     11U
#define ZVP_COLOR_EC_DIR_CNT        72U
#define ZVP_COLOR_MAT_CACHE_CNT     4U
#define ZVP_COLOR_MAT_CACHE_EXT_CNT 12U
#define ZVP_COLOR_MAT_CACHE_TOTAL_CNT (ZVP_COLOR_MAT_CACHE_CNT + ZVP_COLOR_MAT_CACHE_EXT_CNT)
#define ZVP_COLOR_DIAG_EVENTS_MAX   64U

/* 固件已确认 VTable / 目录基址 */
#define ZVP_COLOR_CC_VTABLE_A_VA    0x645F0864U
#define ZVP_COLOR_CC_VTABLE_B_VA    0x645F0884U
#define ZVP_COLOR_EC_DIR_VA         0x645F5C28U

/* coord_out 字段偏移（coord_out = *(uint8_t **)((uint8_t *)param2 + 0x64)） */
#define ZVP_CC_OFF_LUT_ENABLE       0x0CU
#define ZVP_CC_OFF_LUT_BLEND_Y      0x0DU
#define ZVP_CC_OFF_LUT_BLEND_C      0x0EU
#define ZVP_CC_OFF_LUT_MODE_FLAG    0x0FU
#define ZVP_CC_OFF_LUT_BYPASS_HI    0x10U
#define ZVP_CC_OFF_LUT_PTR          0x14U
#define ZVP_CC_OFF_LUT_WRITE_FLAG   0x18U
#define ZVP_CC_OFF_COEF8            0x36U
#define ZVP_CC_OFF_CHROMA_R1        0x46U
#define ZVP_CC_OFF_CHROMA_W0        0x48U
#define ZVP_CC_OFF_CHROMA_W1        0x4AU
#define ZVP_CC_OFF_CHROMA_W2        0x4CU
#define ZVP_CC_OFF_CHROMA_BLEND     0x4EU
#define ZVP_CC_OFF_MAT3X3           0x50U

/* ZV-E10 av-cam.bin (基址 0x635C6000) 色度校正矢量查询函数与指令前缀签名 */
#define ZVP_COLOR_CHROMA_CORR_FN_VA     0x63B024B5U
#define ZVP_COLOR_CHROMA_CORR_PROLOGUE  0xB510680AU

/* 运行模式 */
enum {
    ZVP_COLOR_MODE_BYPASS = 0U,
    ZVP_COLOR_MODE_ACTIVE = 1U
};

/* 通道启用掩码 */
enum {
    ZVP_COLOR_CH_MATRIX  = (1U << 0),
    ZVP_COLOR_CH_COEF8   = (1U << 1),
    ZVP_COLOR_CH_GAMMA96 = (1U << 2),
    ZVP_COLOR_CH_LUT3D   = (1U << 3),
    ZVP_COLOR_CH_YAP     = (1U << 4)  /* 预留质感/对比微调通道 */
};

/* 行为控制标志位 */
enum {
    ZVP_COLOR_FLAG_FORCE_LUT_WRITE = (1U << 0),  /* 实时取景每帧强制置 lut_write_flag=1 */
    ZVP_COLOR_FLAG_MATRIX_MUL      = (1U << 1),  /* 在原厂矩阵基础上 Q10 右乘，而非绝对覆盖 */
    ZVP_COLOR_FLAG_DYN_CHROMA      = (1U << 2)   /* 启用 24-Coef 实时白平衡/色度动态补偿 */
};

/* EC_Gamma 单个曲线记录（严格 109 x uint32_t = 436 bytes） */
typedef struct zvp_ec_gamma_rec {
    uint32_t y[96];
    uint32_t exps[9];
    uint32_t bit_depth;
    uint32_t flag0;
    uint32_t flag1;
    uint32_t flag2;
} zvp_ec_gamma_rec_t;

/* 单组色彩参数缓冲（用于 Ping-Pong 无锁切换） */
typedef struct zvp_color_bank {
    uint32_t generation;
    uint32_t ch_mask;
    uint32_t flags;

    int16_t photo_mat3x3[9];
    int16_t live_mat3x3[9];
    int16_t photo_coef8[8];
    int16_t live_coef8[8];

    uint8_t lut_blend_y;    /* 默认 0x20 (32 = 100%) */
    uint8_t lut_blend_c;    /* 默认 0x20 (32 = 100%) */
    uint8_t lut_mode_flag;  /* 默认 1 */
    uint8_t lut_bypass_hi;  /* +0x10 硬件 LUT_BYPASS_HI 控制字 */

    uint32_t lut3d_hw[405]; /* 已按 0x63ED54FE 预置换 */

    zvp_ec_gamma_rec_t ec_rec_sub0;
    zvp_ec_gamma_rec_t ec_rec_sub1;

    /* 24-Coef 动态色度补偿参数（严格占用原 64 字节 yap_reserved 槽位，保持 Bank 对齐不变） */
    int16_t  dyn_d1[8];
    int16_t  dyn_d2[8];
    int16_t  dyn_ref_offset[8];
    uint16_t dyn_sat_mul_q10;
    uint16_t dyn_reserved0;
    uint32_t dyn_reserved[3];
} zvp_color_bank_t;

/* 单个 coord_out 实例的矩阵防连乘缓存（兼容多实例 Ping-Pong） */
typedef struct zvp_color_mat_cache {
    uint32_t coord_va;
    uint32_t valid;
    int16_t stock_mat[9];
    int16_t post_mat[9];
} zvp_color_mat_cache_t;

/* S1 / 色彩槽位跃迁黑匣子事件记录 */
typedef struct zvp_color_diag_event {
    uint32_t seq;
    uint32_t flags;
    uint32_t coord_va;
    uint32_t stock_lut_ptr;
    int16_t stock_mat0;
    int16_t post_mat0;
    uint32_t live_gen;
} zvp_color_diag_event_t;

/* 共享状态主结构体（映射于 0x64720000） */
typedef struct zvp_color_shm {
    volatile uint32_t magic;
    volatile uint32_t proto_ver;
    volatile uint32_t mode;
    volatile uint32_t active_bank;  /* 仅 0 或 1 */
    volatile uint32_t generation;

    /* 原厂表备份（卸载/BYPASS 还原用） */
    uint32_t orig_cap_fn[ZVP_COLOR_CAP_HOOK_CNT];
    uint32_t orig_live_fn[ZVP_COLOR_LIVE_HOOK_CNT];
    uint32_t orig_ec_dir[ZVP_COLOR_EC_DIR_CNT];

    /* 内部同步状态（0=原厂, 1=bank0, 2=bank1） */
    volatile uint32_t ec_dir_redirected;
    volatile uint32_t live_lut_applied_gen;
    volatile uint32_t live_lut_refresh_left;

    /* 诊断计数器 */
    volatile uint32_t cap_hits;
    volatile uint32_t live_hits;
    volatile uint32_t matrix_writes;
    volatile uint32_t coef_writes;
    volatile uint32_t lut3d_writes;
    volatile uint32_t ec_sync_count;
    volatile uint32_t bypass_hits;
    volatile uint32_t null_guard_hits;
    volatile uint32_t last_cap_slot;
    volatile uint32_t last_live_slot;
    volatile uint32_t last_coord_out;

    /* 原厂色彩状态回采快照（便于真机标定与诊断） */
    int16_t sampled_stock_mat[9];
    int16_t sampled_stock_coef[8];
    uint16_t pad0;
    uint32_t sampled_stock_lut_ptr;
    uint8_t sampled_stock_lut_en;
    uint8_t pad1[3]; /* pad1[0]: 拍照(CAP)后短暂强制重刷 3D LUT 的 LiveView 帧倒计时 */

    /* Ping-Pong 双缓冲 */
    zvp_color_bank_t banks[2];

    /* 防连乘状态机与黑匣子事件遥测（位于 banks[2] 之后） */
    zvp_color_mat_cache_t mat_cache[ZVP_COLOR_MAT_CACHE_CNT];
    volatile uint32_t diag_inited;
    volatile uint32_t diag_prev_live_idx;
    volatile uint32_t diag_prev_coord_va;
    volatile uint32_t mat_skip_rewrite_hits;
    volatile uint32_t lut_reset_hits;
    volatile uint32_t live_hook_hits[ZVP_COLOR_LIVE_HOOK_CNT];
    volatile uint32_t cap_hook_hits[ZVP_COLOR_CAP_HOOK_CNT];
    volatile uint32_t diag_seq;
    zvp_color_diag_event_t diag_events[ZVP_COLOR_DIAG_EVENTS_MAX];

    /* 24-Coef 动态色度补偿遥测（实时观测 0x63B024B5 矢量、插值权重与输出系数） */
    volatile int16_t  sampled_chroma_corr[8];
    volatile uint16_t sampled_chroma_weights[5];
    volatile uint16_t dyn_chroma_reserved;
    volatile int16_t  sampled_dyn_coef[8];
    volatile uint32_t dyn_chroma_writes;
    volatile uint32_t dyn_chroma_fallback;

    /* 矩阵防连乘缓存扩展槽与全相联 LRU 状态（置于既有结构尾部，保持前 7620B 偏移不变） */
    zvp_color_mat_cache_t mat_cache_ext[ZVP_COLOR_MAT_CACHE_EXT_CNT];
    volatile uint32_t     mat_cache_lru[ZVP_COLOR_MAT_CACHE_TOTAL_CNT];
    volatile uint32_t     mat_cache_clock;

    /* 每个 coord_out 实例独立的 3D LUT 刷新计数与 BYPASS 干净还原快照 */
    volatile uint32_t     coord_lut_gen[ZVP_COLOR_MAT_CACHE_TOTAL_CNT];
    volatile uint32_t     coord_stock_lut_ptr[ZVP_COLOR_MAT_CACHE_TOTAL_CNT];
    volatile uint8_t      coord_lut_refresh[ZVP_COLOR_MAT_CACHE_TOTAL_CNT];
    volatile uint8_t      coord_lut_dirty[ZVP_COLOR_MAT_CACHE_TOTAL_CNT];
    volatile uint8_t      coord_stock_lut_bytes[ZVP_COLOR_MAT_CACHE_TOTAL_CNT][5]; /* en, by, bc, mf, bh */
    volatile uint8_t      coord_lut_pad[ZVP_COLOR_MAT_CACHE_TOTAL_CNT]; /* 低4位: 当前 generation 已在提交槽位武装过的 uc_SRAM (0..3) 掩码 */

    /* 每个 coord_out 实例独立的 coef8 脏标记与原厂还原快照（防条件跳过帧残留） */
    volatile int16_t      coord_stock_coef8[ZVP_COLOR_MAT_CACHE_TOTAL_CNT][8];
    volatile int16_t      coord_post_coef8[ZVP_COLOR_MAT_CACHE_TOTAL_CNT][8];
    volatile uint8_t      coord_coef_dirty[ZVP_COLOR_MAT_CACHE_TOTAL_CNT];

    /* Issue #80: BIONZ X 硬件 3D LUT SRAM 全局脏标记与安全冲洗状态 */
    volatile uint32_t     hw_lut3d_dirty;        /* 0=SRAM干净, 1=曾触发插件 3D LUT DMA 写入 */
    volatile uint32_t     hw_lut3d_flush_left;   /* BYPASS/非LUT3D 使用零偏移恒等表冲洗 SRAM 的剩余帧数 */
    volatile uint32_t     hw_lut3d_stock_nudges; /* 当前脏周期内安全尝试唤醒原厂重算 LUT 的次数 */
    volatile uint32_t     hw_lut3d_bypass_tries; /* 进入 BYPASS 后尚未观测到原厂真实 DMA 的帧数 */
    uint32_t              zero_lut3d_hw[405]; /* 405×4B 全零恒等 3D LUT */
} zvp_color_shm_t;

/* LIRO Hook 二进制固定头部（位于 0x64724000） */
typedef struct zvp_color_header {
    uint32_t hdr_magic;
    uint32_t proto_ver;
    uint32_t code_vma;
    uint32_t shm_vma;
    uint32_t bin_size_placeholder;
    uint32_t sync_ec_dir_fn;
    uint32_t cap_thunks[ZVP_COLOR_CAP_HOOK_CNT];
    uint32_t live_thunks[ZVP_COLOR_LIVE_HOOK_CNT];
} zvp_color_header_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(zvp_ec_gamma_rec_t) == 436U, "zvp_ec_gamma_rec_t 必须严格为 436 字节");
_Static_assert(sizeof(zvp_color_bank_t) == 2640U, "zvp_color_bank_t 必须保持 2640 字节兼容布局");
_Static_assert(sizeof(zvp_color_mat_cache_t) == 44U, "zvp_color_mat_cache_t 必须严格为 44 字节");
_Static_assert(sizeof(zvp_color_diag_event_t) == 24U, "zvp_color_diag_event_t 必须严格为 24 字节");
_Static_assert(__builtin_offsetof(zvp_color_shm_t, dyn_chroma_fallback) == 7616U, "前 7620B 既有 SHM 偏移必须保持不变");
_Static_assert(sizeof(zvp_color_shm_t) <= ZVP_COLOR_SHM_SIZE, "zvp_color_shm_t 超出 16 KiB SHM 预算");
_Static_assert((sizeof(zvp_color_header_t) % 4U) == 0U, "zvp_color_header_t 必须 4 字节对齐");
#endif

#ifdef __cplusplus
}
#endif

#endif /* ZVP_COLOR_SHM_H */
