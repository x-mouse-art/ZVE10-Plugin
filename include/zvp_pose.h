#ifndef ZVP_POSE_GUIDE_H
#define ZVP_POSE_GUIDE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 1. .zppose (ZPPOS01) 紧凑姿势包与 SD 散图 (PNG / JPG) 引导定义
 *    纯 SD 卡热加载模式（不含内置 2D 简笔画，放 .zppose / PNG / JPG 至 /ZVP/POSES/）
 *    支持同套姿势多视角自动分组：正面 -> 斜侧 -> 侧面 -> 俯视 -> 仰视 (兼容背面/单视角)
 * ========================================================================== */
#define ZVP_POSE_MAGIC            "ZPPOS01\0"
#define ZVP_POSE_VERSION          1u
#define ZVP_POSE_W                640u
#define ZVP_POSE_H                480u
/* 默认 16:9 拍摄取景区（居中于 640x428 去底栏取景画面，彻底避让 y=428..479 原厂参数栏） */
#define ZVP_POSE_VIEW_X           0u
#define ZVP_POSE_VIEW_Y           34u
#define ZVP_POSE_VIEW_W           640u
#define ZVP_POSE_VIEW_H           360u
/* 多预览图悬浮选姿窗单格缩略图尺寸 (120x90 ARGB8888 = 43.2 KiB，6 张合计 259 KiB，弹窗关闭即释放) */
#define ZVP_POSE_THUMB_W          120u
#define ZVP_POSE_THUMB_H          90u
#define ZVP_POSE_THUMB_BYTES      (ZVP_POSE_THUMB_W * ZVP_POSE_THUMB_H * 4u)
#define ZVP_POSE_MASK_PIXELS      (ZVP_POSE_W * ZVP_POSE_H)         /* 307,200 px */
#define ZVP_POSE_MASK_BYTES       (ZVP_POSE_MASK_PIXELS / 4u)       /* 76,800 B = 75 KiB */
#define ZVP_POSE_ARGB_BYTES       (ZVP_POSE_MASK_PIXELS * 4u)       /* 1,228,800 B = 1.23 MB */

#define ZVP_POSE_MAX_ITEMS        255u                              /* 5 视角/套可容 51 套姿势 */
#define ZVP_POSE_MAX_SD_BUNDLES   16u
#define ZVP_POSE_MAX_SD_IMAGES    128u                              /* 散图可容 25 套 5 视角 PNG */
#define ZVP_POSE_MAX_SD_SOURCES   (ZVP_POSE_MAX_SD_BUNDLES + 1u)
#define ZVP_POSE_MAX_BUNDLE_BYTES       (2u * 1024u * 1024u)        /* 2 MiB */
#define ZVP_POSE_MAX_BUNDLE_CACHE_BYTES (512u * 1024u)              /* <=512 KiB 整包常驻 RAM 零 SD I/O 秒切 */
#define ZVP_POSE_MAX_IMG_BYTES          (4u * 1024u * 1024u)        /* 4 MiB (散放 PNG/JPG) */
#define ZVP_POSE_NAME_LEN         32u
#define ZVP_POSE_PATH_LEN         256u

#define ZVP_POSE_FLAG_PORTRAIT_SRC (1u << 0)

typedef enum zvp_pose_cat {
    ZVP_POSE_CAT_FULL    = 0, /* 全身 */
    ZVP_POSE_CAT_HALF    = 1, /* 半身 */
    ZVP_POSE_CAT_SIT     = 2, /* 坐姿 */
    ZVP_POSE_CAT_CLOSEUP = 3, /* 特写 */
    ZVP_POSE_CAT_COUPLE  = 4, /* 双人 */
    ZVP_POSE_CAT_CUSTOM  = 5, /* 自定义 */
    ZVP_POSE_CAT_COUNT   = 6
} zvp_pose_cat_t;

/* 同一套姿势的视角枚举（按顺时针/高低固定循环顺序排列） */
typedef enum zvp_pose_angle {
    ZVP_POSE_ANGLE_NONE  = 0, /* 无后缀 / 单视角 */
    ZVP_POSE_ANGLE_FRONT = 1, /* 正面 (_front) */
    ZVP_POSE_ANGLE_DIAG  = 2, /* 斜侧 (_diag) */
    ZVP_POSE_ANGLE_SIDE  = 3, /* 侧面 (_side) */
    ZVP_POSE_ANGLE_HIGH  = 4, /* 俯视 (_high) */
    ZVP_POSE_ANGLE_LOW   = 5, /* 仰视 (_low) */
    ZVP_POSE_ANGLE_BACK  = 6, /* 背面 (_back) */
    ZVP_POSE_ANGLE_COUNT = 7
} zvp_pose_angle_t;

typedef enum zvp_pose_color {
    ZVP_POSE_COLOR_AMBER = 0, /* #FFAA00 默认琥珀黄 */
    ZVP_POSE_COLOR_WHITE = 1, /* #FFFFFF 纯白 */
    ZVP_POSE_COLOR_GREEN = 2, /* #44DD88 翠绿 */
    ZVP_POSE_COLOR_CYAN  = 3, /* #44CCFF 青蓝 */
    ZVP_POSE_COLOR_COUNT = 4
} zvp_pose_color_t;

typedef enum zvp_pose_alpha {
    ZVP_POSE_ALPHA_25    = 0, /* 0x44 (25%) */
    ZVP_POSE_ALPHA_40    = 1, /* 0x66 (40%) */
    ZVP_POSE_ALPHA_60    = 2, /* 0x99 (60%, 默认) */
    ZVP_POSE_ALPHA_85    = 3, /* 0xDD (85%) */
    ZVP_POSE_ALPHA_COUNT = 4
} zvp_pose_alpha_t;

typedef enum zvp_pose_err {
    ZVP_POSE_ERR_NONE        = 0,
    ZVP_POSE_ERR_DEXP_ACTIVE = 1, /* 与双重曝光鬼影互斥 */
    ZVP_POSE_ERR_BAD_FORMAT  = 2,
    ZVP_POSE_ERR_IO          = 3,
    ZVP_POSE_ERR_OOM         = 4,
    ZVP_POSE_ERR_EMPTY       = 5  /* SD 卡 /ZVP/POSES/ 未发现 .zppose / PNG / JPG */
} zvp_pose_err_t;

typedef enum zvp_pose_source_kind {
    ZVP_POSE_SRC_BUNDLE  = 0, /* SD 卡 .zppose 姿势包 */
    ZVP_POSE_SRC_IMG_DIR = 1  /* SD 卡散放 .PNG / .JPG 目录聚合 */
} zvp_pose_source_kind_t;

typedef enum zvp_pose_img_fmt {
    ZVP_POSE_FMT_RLE = 0, /* .zppose RLE 掩码条目 */
    ZVP_POSE_FMT_JPG = 1, /* 散放 .JPG / .JPEG */
    ZVP_POSE_FMT_PNG = 2  /* 散放 .PNG */
} zvp_pose_img_fmt_t;

typedef struct zvp_pose_bundle_header {
    char     magic[8];
    uint32_t version;
    uint16_t count;
    uint16_t width;
    uint16_t height;
    uint16_t reserved0;
    uint32_t flags;
    uint32_t reserved1;
    uint32_t header_crc32;
} zvp_pose_bundle_header_t;

typedef struct zvp_pose_bundle_entry {
    char     name[32];
    uint8_t  category;
    uint8_t  flags;
    uint8_t  angle;    /* zvp_pose_angle_t (0=兼容旧包，由文件名后缀自动推断) */
    uint8_t  reserved;
    uint32_t data_offset;
    uint32_t data_len;
    uint32_t data_crc32;
} zvp_pose_bundle_entry_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(zvp_pose_bundle_header_t) == 32u, "zvp_pose_bundle_header_t must be 32B");
_Static_assert(sizeof(zvp_pose_bundle_entry_t) == 48u, "zvp_pose_bundle_entry_t must be 48B");
#endif

/* ============================================================================
 * 2. 运行时配置、扫描结果与平台回调
 * ========================================================================== */
#define ZVP_POSE_GRAVITY_DEBOUNCE_MS 300u  /* 重力切换稳定防抖 (ms) */
#define ZVP_POSE_GRAVITY_POLL_MS     200u  /* 重力轮询周期 (ms) */
#define ZVP_POSE_PARAM_FADE_MS       1800u /* 调参自动淡出 15% 保持时长 (ms) */
#define ZVP_POSE_TOAST_MS            1200u /* 盲切姿势顶部极简胶囊显示时长 (ms) */

typedef enum zvp_pose_rot_mode {
    ZVP_POSE_ROT_AUTO = 0, /* 重力感应自动正向 (默认) */
    ZVP_POSE_ROT_0    = 1, /* 手动锁定 0° */
    ZVP_POSE_ROT_90   = 2, /* 手动锁定 90° */
    ZVP_POSE_ROT_180  = 3, /* 手动锁定 180° */
    ZVP_POSE_ROT_270  = 4, /* 手动锁定 270° */
    ZVP_POSE_ROT_COUNT
} zvp_pose_rot_mode_t;

typedef struct zvp_pose_config {
    uint8_t color;         /* zvp_pose_color_t */
    uint8_t alpha;         /* zvp_pose_alpha_t */
    uint8_t mirror;        /* 0/1 镜像 */
    uint8_t portrait;      /* 0..3 手动/渲染顺时针旋转步进: 0=0°, 1=90°, 2=180°, 3=270° */
    uint8_t outline;       /* 0/1 主轮廓 1px 柔和暗描边 (默认 1) */
    uint8_t sel_idx;       /* 当前选中条目索引 (0..254) */
    uint8_t rot_mode;      /* zvp_pose_rot_mode_t (默认 ZVP_POSE_ROT_AUTO) */
    uint8_t rocker_switch; /* 0/1 启用线稿时 W/T 拨杆临时顺序切姿 (默认 1) */
    uint8_t param_fade;    /* 0/1 调相机参数时线稿自动淡出至 15% (默认 1) */
} zvp_pose_config_t;

typedef struct zvp_pose_item {
    char     name[ZVP_POSE_NAME_LEN];       /* 原始条目名 */
    char     group_name[ZVP_POSE_NAME_LEN]; /* 剥离视角后缀后的套组名 (如 upper80v2_P014) */
    uint8_t  category;                      /* zvp_pose_cat_t */
    uint8_t  flags;                         /* bit0 = portrait_src (满屏竖拍) */
    uint8_t  img_fmt;                       /* zvp_pose_img_fmt_t */
    uint8_t  angle;                         /* zvp_pose_angle_t */
    uint8_t  group_id;                      /* 所属姿势套组编号 (0 .. group_count-1) */
    uint8_t  angle_pos;                     /* 在本套组内的视角序号 (0 .. angle_total-1) */
    uint8_t  angle_total;                   /* 本套组共有多少个视角 (1 .. N) */
    uint8_t  sd_img_idx;                    /* ZVP_POSE_SRC_IMG_DIR 时指向 sd_imgs[] 索引 */
    uint32_t data_offset;
    uint32_t data_len;
    uint32_t data_crc32;
} zvp_pose_item_t;

typedef struct zvp_pose_sd_item {
    char     name[ZVP_POSE_NAME_LEN];
    char     path[ZVP_POSE_PATH_LEN];
    uint8_t  img_fmt;                       /* ZVP_POSE_FMT_RLE=.zppose, JPG, PNG */
    uint32_t size;
} zvp_pose_sd_item_t;

typedef struct zvp_pose_source {
    zvp_pose_source_kind_t kind;
    char     label[ZVP_POSE_NAME_LEN];
    char     path[ZVP_POSE_PATH_LEN];
    uint16_t item_count;
} zvp_pose_source_t;

typedef struct zvp_pose_platform_ops {
    int     (*scan_sd_poses)(zvp_pose_sd_item_t *out_items, uint32_t max_items, uint32_t *out_count);
    int     (*read_sd_range)(const char *path, size_t offset, void *buf, size_t len, size_t *out_len);
    bool    (*is_dexp_active)(void);
    bool    (*is_movie_recording)(void);
    uint8_t (*read_orientation_exif)(void); /* 返回 EXIF 1/6/8，无效返回 0 */
    void   *(*alloc)(size_t size);
    void    (*free)(void *ptr);
    /* 释放 argb_buf 前必须先解绑 LVGL lv_image 数据源并隐藏叠加层，严防 UAF */
    void    (*before_buf_free)(void);
    void    (*log_msg)(const char *msg);
} zvp_pose_platform_ops_t;

typedef struct zvp_pose_ctx {
    bool                    initialized;
    zvp_pose_platform_ops_t ops;
    zvp_pose_config_t       cfg;

    bool                    enabled; /* 开关绝不跨开机持久化，始终冷启动为 false */
    zvp_pose_err_t          last_err;
    uint8_t                 filter_cat; /* 0..5=指定分类, 0xFF=全部分类 */

    /* 来源与条目列表（全部来自 SD 卡 /ZVP/POSES/ 或内存注入包） */
    zvp_pose_source_t       sources[ZVP_POSE_MAX_SD_SOURCES];
    uint8_t                 source_count;
    uint8_t                 active_source;

    zvp_pose_item_t         items[ZVP_POSE_MAX_ITEMS];
    uint16_t                item_count;
    uint16_t                group_count; /* 归并后的姿势套组总数 */

    /* 散放 PNG/JPG 目录缓存（由 scan_sd_poses 收集） */
    zvp_pose_sd_item_t      sd_imgs[ZVP_POSE_MAX_SD_IMAGES];
    uint8_t                 sd_img_count;

    /* 可选内存字节包（供单元测试或运行时热载） */
    const uint8_t          *mem_bundle;
    size_t                  mem_bundle_len;

    /* 按需分配的缓冲（enabled==false 时必须为 NULL） */
    uint8_t                *mask_buf;         /* 75 KiB 2-bit 解码掩码 */
    uint32_t               *argb_buf;         /* 1.23 MB ARGB8888 叠加层缓冲 */
    uint8_t                *bundle_cache;     /* <=512 KiB .zppose 整包内存缓存 */
    size_t                  bundle_cache_len;
    int16_t                 bundle_cache_source_idx;
    uint32_t                render_generation;/* 每次渲染递增，通知 UI 重绑 */
    int16_t                 loaded_source_idx;
    int16_t                 loaded_item_idx;
    bool                    mask_valid;
    bool                    sd_scanned;
    bool                    movie_recording_cached;
    uint64_t                last_rec_poll_ms;

    /* 重力感应自动正向旋转（300ms 稳定防抖 + 仰俯死区锁角） */
    uint8_t                 gravity_exif;          /* 当前生效 EXIF 朝向 (1/6/8，默认 1) */
    uint8_t                 gravity_cand_exif;     /* 候选新朝向 (0=无) */
    uint64_t                gravity_cand_since_ms; /* 候选朝向首次观测时刻 */
    uint64_t                last_ori_poll_ms;

    /* 调参自动淡出 15%（1.8s 窗口，S1 半按立即恢复）与盲切 1.2s 顶部胶囊 */
    bool                    param_faded;
    uint64_t                param_fade_until_ms;
    bool                    toast_visible;
    uint64_t                toast_until_ms;

    char                    status_msg[96];
} zvp_pose_ctx_t;

/* ============================================================================
 * 3. 状态机与业务控制 API
 * ========================================================================== */
void zvp_pose_default_config(zvp_pose_config_t *cfg);
void zvp_pose_sanitize_config(zvp_pose_config_t *cfg);
int  zvp_pose_init(zvp_pose_ctx_t *ctx, const zvp_pose_platform_ops_t *ops);
void zvp_pose_shutdown(zvp_pose_ctx_t *ctx);
void zvp_pose_on_power_quiesce(zvp_pose_ctx_t *ctx);
int  zvp_pose_reset_factory(zvp_pose_ctx_t *ctx);

void zvp_pose_set_config(zvp_pose_ctx_t *ctx, const zvp_pose_config_t *cfg);
int  zvp_pose_set_enabled(zvp_pose_ctx_t *ctx, bool enable);
bool zvp_pose_is_active(const zvp_pose_ctx_t *ctx);

int  zvp_pose_scan_sd(zvp_pose_ctx_t *ctx);
int  zvp_pose_select_source(zvp_pose_ctx_t *ctx, uint8_t source_idx);
int  zvp_pose_cycle_source(zvp_pose_ctx_t *ctx, int delta);
int  zvp_pose_load_bundle_bytes(zvp_pose_ctx_t *ctx, const char *label,
                                const uint8_t *data, size_t len);

int  zvp_pose_select_index(zvp_pose_ctx_t *ctx, uint16_t idx);
int  zvp_pose_cycle_item(zvp_pose_ctx_t *ctx, int delta);   /* 选项A：顺序遍历当前包全部姿势与视角 */
int  zvp_pose_cycle_pose(zvp_pose_ctx_t *ctx, int delta);   /* 按姿势套组切换（优先保持当前角度） */
int  zvp_pose_cycle_angle(zvp_pose_ctx_t *ctx, int delta);  /* 在当前姿势套组内切换角度 */
void zvp_pose_cycle_category(zvp_pose_ctx_t *ctx, int delta);
int  zvp_pose_lever_trigger(zvp_pose_ctx_t *ctx);

/* 查询当前条目对应的套组进度与视角进度（均为 1-based 便于显示） */
void zvp_pose_get_group_progress(const zvp_pose_ctx_t *ctx,
                                 uint16_t *out_group_pos, uint16_t *out_group_total,
                                 uint8_t *out_angle_pos, uint8_t *out_angle_total);
/* 收集当前分类过滤下所有姿势套组的首条目索引（用于 2x3 姿势库网格） */
uint16_t zvp_pose_collect_group_heads(const zvp_pose_ctx_t *ctx,
                                      uint16_t *out_indices, uint16_t max_count);
/* 收集当前姿势套组内的全部视角条目索引（用于 2x3 本套视角网格） */
uint16_t zvp_pose_collect_cur_angles(const zvp_pose_ctx_t *ctx,
                                     uint16_t *out_indices, uint16_t max_count);
/* 从 2-bit 掩码生成 120x90 ARGB8888 缩略图（竖拍条目自动逆时针转正便于横屏浏览） */
void zvp_pose_render_mask_thumb(const uint8_t *mask75k,
                                uint8_t item_flags,
                                uint8_t color,
                                uint32_t *out_argb_120x90);
/* 仅对 .zppose (RLE) 条目高速解码并渲染 120x90 缩略图；散放 PNG/JPG 返回 -ENOTSUP */
int  zvp_pose_render_item_thumb(zvp_pose_ctx_t *ctx,
                                uint16_t item_idx,
                                uint32_t *out_argb_120x90);

int  zvp_pose_cycle_color(zvp_pose_ctx_t *ctx, int delta);
int  zvp_pose_cycle_alpha(zvp_pose_ctx_t *ctx, int delta);
int  zvp_pose_toggle_mirror(zvp_pose_ctx_t *ctx);
int  zvp_pose_toggle_portrait(zvp_pose_ctx_t *ctx);
int  zvp_pose_cycle_rot_mode(zvp_pose_ctx_t *ctx, int delta);
int  zvp_pose_toggle_rocker_switch(zvp_pose_ctx_t *ctx);
int  zvp_pose_toggle_param_fade(zvp_pose_ctx_t *ctx);
int  zvp_pose_toggle_outline(zvp_pose_ctx_t *ctx);
bool zvp_pose_poll_movie_recording(zvp_pose_ctx_t *ctx, uint64_t now_ms);

/* 纯计算：由 rot_mode + 硬件 EXIF 朝向(1/6/8) + item_flags(PORTRAIT_SRC) 计算有效 0..3 旋转步进 */
uint8_t zvp_pose_effective_rotation(uint8_t rot_mode, uint8_t gravity_exif,
                                    uint8_t item_flags, uint8_t manual_portrait);
/* 注入一次重力朝向采样（带 300ms 稳定防抖与非法/死区值保持）；返回 true 表示发生实际旋转重绘 */
bool zvp_pose_feed_orientation(zvp_pose_ctx_t *ctx, uint8_t exif_ori, uint64_t now_ms);
/* 调参淡出 15% 控制（1.8s 续期 / S1 立即恢复）与 1.2s 盲切胶囊控制 */
bool zvp_pose_notify_param_adjust(zvp_pose_ctx_t *ctx, uint64_t now_ms);
bool zvp_pose_clear_param_fade(zvp_pose_ctx_t *ctx);
void zvp_pose_show_toast(zvp_pose_ctx_t *ctx, uint64_t now_ms);
/* 统一周期驱动：录像状态 + 重力朝向(200ms 轮询/300ms 防抖) + 1.8s 淡出到期 + 1.2s 胶囊到期 */
bool zvp_pose_tick(zvp_pose_ctx_t *ctx, uint64_t now_ms);
/* 计算调参淡出 15% 时的 LVGL image_opa（补偿 RGBA4444 4-bit 量化，各透明档均稳定落在 ~13-15%） */
uint8_t zvp_pose_faded_image_opa(zvp_pose_alpha_t alpha);

uint8_t  zvp_pose_alpha_byte(zvp_pose_alpha_t alpha);
uint32_t zvp_pose_color_rgb(zvp_pose_color_t color);
const char *zvp_pose_err_name(zvp_pose_err_t err);
uint8_t  zvp_pose_parse_name_angle(const char *raw_name, char *out_group, size_t group_cap);

/* ============================================================================
 * 4. 纯计算与编解码 API（可供宿主单测直接调用）
 * ========================================================================== */
uint32_t zvp_pose_crc32(const void *data, size_t len);
int      zvp_pose_parse_bundle_header(const uint8_t *data, size_t len, uint32_t *out_count);
int      zvp_pose_rle_decode(const uint8_t *src, size_t src_len,
                             uint8_t *out_mask75k, size_t out_cap);
int      zvp_pose_rle_encode(const uint8_t *mask75k,
                             uint8_t *out_rle, size_t out_cap, size_t *out_len);
void     zvp_pose_render_argb(const uint8_t *mask75k,
                              const zvp_pose_config_t *cfg,
                              uint32_t *out_argb);
void     zvp_pose_render_argb_ex(const uint8_t *mask75k,
                                 const zvp_pose_config_t *cfg,
                                 uint8_t item_flags,
                                 uint32_t *out_argb);

/* 双层立体抠线（粗黑外轮廓->val=2+4邻域暗描边val=1；浅灰内部3D结构线->val=3无黑边） */
int      zvp_pose_extract_from_rgb(const uint8_t *rgb, int w, int h,
                                   uint8_t *out_mask75k);
int      zvp_pose_extract_from_rgb_oriented(const uint8_t *rgb, int w, int h,
                                            int orientation, uint8_t *out_mask75k);
int      zvp_pose_extract_from_rgb_ex(const uint8_t *rgb, int w, int h,
                                      int orientation, bool auto_portrait,
                                      uint8_t *out_mask75k, uint8_t *out_flags);
int      zvp_pose_extract_from_rgba_oriented(const uint8_t *rgba, int w, int h,
                                             int orientation, bool auto_portrait,
                                             uint8_t *out_mask75k, uint8_t *out_flags);
int      zvp_pose_decode_png_rgba(const uint8_t *png, size_t len,
                                  uint8_t **out_rgba, int *out_w, int *out_h);

#ifdef __cplusplus
}
#endif

#endif /* ZVP_POSE_GUIDE_H */
