#include "zvp_pose.h"
#include "zvp_core.h"

#include "lodepng.h"

#if ZVP_FEAT_DOUBLE_EXP
#include "zvp_double_exp.h"
#else
#include "tjpgd.h"
#endif

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * 1. 内存与日志辅助
 * ========================================================================== */
static void pose_log(const zvp_pose_ctx_t *ctx, const char *msg)
{
    if (!msg) return;
    if (ctx && ctx->ops.log_msg) {
        ctx->ops.log_msg(msg);
    }
}

static void *pose_alloc(const zvp_pose_ctx_t *ctx, size_t size)
{
    if (size == 0u) return NULL;
    if (ctx && ctx->ops.alloc) return ctx->ops.alloc(size);
    return malloc(size);
}

static void pose_free(const zvp_pose_ctx_t *ctx, void *ptr)
{
    if (!ptr) return;
    if (ctx && ctx->ops.free) {
        ctx->ops.free(ptr);
    } else {
        free(ptr);
    }
}

static void pose_release_bundle_cache(zvp_pose_ctx_t *ctx)
{
    if (!ctx) return;
    if (ctx->bundle_cache) {
        pose_free(ctx, ctx->bundle_cache);
        ctx->bundle_cache = NULL;
    }
    ctx->bundle_cache_len = 0u;
    ctx->bundle_cache_source_idx = -1;
}

static void pose_release_buffers(zvp_pose_ctx_t *ctx)
{
    if (!ctx) return;
    if ((ctx->argb_buf || ctx->mask_buf) && ctx->ops.before_buf_free) {
        ctx->ops.before_buf_free();
    }
    if (ctx->argb_buf) {
        pose_free(ctx, ctx->argb_buf);
        ctx->argb_buf = NULL;
    }
    if (ctx->mask_buf) {
        pose_free(ctx, ctx->mask_buf);
        ctx->mask_buf = NULL;
    }
    pose_release_bundle_cache(ctx);
    ctx->mask_valid = false;
    ctx->loaded_source_idx = -1;
    ctx->loaded_item_idx = -1;
}

static void pose_set_status(zvp_pose_ctx_t *ctx, const char *msg)
{
    if (!ctx) return;
    if (!msg) {
        ctx->status_msg[0] = '\0';
        return;
    }
    snprintf(ctx->status_msg, sizeof(ctx->status_msg), "%s", msg);
}

/* ============================================================================
 * 2. 标准 CRC32 与小端/大端读写
 * ========================================================================== */
uint32_t zvp_pose_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    if (!p || len == 0u) return 0u;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ============================================================================
 * 3. RLE 编解码与包头解析
 * ========================================================================== */
int zvp_pose_parse_bundle_header(const uint8_t *data, size_t len, uint32_t *out_count)
{
    if (out_count) *out_count = 0u;
    if (!data || len < sizeof(zvp_pose_bundle_header_t)) {
        return -EINVAL;
    }
    if (memcmp(data, ZVP_POSE_MAGIC, 8u) != 0) {
        return -EINVAL;
    }
    uint32_t ver = read_le32(data + 8u);
    uint16_t cnt = read_le16(data + 12u);
    uint16_t w = read_le16(data + 14u);
    uint16_t h = read_le16(data + 16u);
    uint32_t hcrc = read_le32(data + 28u);
    if (ver != ZVP_POSE_VERSION || w != ZVP_POSE_W || h != ZVP_POSE_H) {
        return -EINVAL;
    }
    if (cnt == 0u || cnt > ZVP_POSE_MAX_ITEMS) {
        return -EINVAL;
    }
    if (zvp_pose_crc32(data, 28u) != hcrc) {
        return -EILSEQ;
    }
    if (out_count) *out_count = cnt;
    return 0;
}

int zvp_pose_rle_decode(const uint8_t *src, size_t src_len,
                        uint8_t *out_mask75k, size_t out_cap)
{
    if (!src || !out_mask75k || out_cap < ZVP_POSE_MASK_BYTES || src_len == 0u) {
        return -EINVAL;
    }
    size_t pos = 0u;
    size_t out_pos = 0u;
    while (pos < src_len) {
        uint8_t tag = src[pos++];
        uint8_t op = (uint8_t)(tag >> 6);
        uint8_t arg = (uint8_t)(tag & 0x3Fu);
        if (op == 0u) {
            size_t run = (size_t)arg + 1u;
            if (out_pos + run > ZVP_POSE_MASK_BYTES) return -EOVERFLOW;
            memset(out_mask75k + out_pos, 0, run);
            out_pos += run;
        } else if (op == 1u) {
            if (pos >= src_len) return -EINVAL;
            uint8_t lo = src[pos++];
            size_t run = (((size_t)arg << 8) | (size_t)lo) + 1u;
            if (out_pos + run > ZVP_POSE_MASK_BYTES) return -EOVERFLOW;
            memset(out_mask75k + out_pos, 0, run);
            out_pos += run;
        } else if (op == 2u) {
            if (pos >= src_len) return -EINVAL;
            uint8_t val = src[pos++];
            size_t run = (size_t)arg + 2u;
            if (out_pos + run > ZVP_POSE_MASK_BYTES) return -EOVERFLOW;
            memset(out_mask75k + out_pos, val, run);
            out_pos += run;
        } else {
            size_t run = (size_t)arg + 1u;
            if (pos + run > src_len || out_pos + run > ZVP_POSE_MASK_BYTES) return -EOVERFLOW;
            memcpy(out_mask75k + out_pos, src + pos, run);
            pos += run;
            out_pos += run;
        }
    }
    if (out_pos != ZVP_POSE_MASK_BYTES) {
        return -EINVAL;
    }
    return 0;
}

int zvp_pose_rle_encode(const uint8_t *mask75k,
                        uint8_t *out_rle, size_t out_cap, size_t *out_len)
{
    if (out_len) *out_len = 0u;
    if (!mask75k || !out_rle || out_cap == 0u) return -EINVAL;

    size_t i = 0u;
    size_t o = 0u;
    uint8_t lit[64];
    size_t lit_n = 0u;

    #define POSE_FLUSH_LIT() do { \
        if (lit_n > 0u) { \
            if (o + 1u + lit_n > out_cap) return -ENOSPC; \
            out_rle[o++] = (uint8_t)(0xC0u | (lit_n - 1u)); \
            memcpy(out_rle + o, lit, lit_n); \
            o += lit_n; \
            lit_n = 0u; \
        } \
    } while (0)

    while (i < ZVP_POSE_MASK_BYTES) {
        uint8_t b = mask75k[i];
        if (b == 0u) {
            size_t run = 1u;
            size_t limit = i + 16384u;
            if (limit > ZVP_POSE_MASK_BYTES) limit = ZVP_POSE_MASK_BYTES;
            while (i + run < limit && mask75k[i + run] == 0u) {
                run++;
            }
            if (run >= 2u || lit_n == 0u) {
                POSE_FLUSH_LIT();
                size_t rm1 = run - 1u;
                if (run <= 64u) {
                    if (o + 1u > out_cap) return -ENOSPC;
                    out_rle[o++] = (uint8_t)rm1;
                } else {
                    if (o + 2u > out_cap) return -ENOSPC;
                    out_rle[o++] = (uint8_t)(0x40u | (rm1 >> 8));
                    out_rle[o++] = (uint8_t)(rm1 & 0xFFu);
                }
                i += run;
                continue;
            }
        }
        size_t run = 1u;
        size_t limit = i + 65u;
        if (limit > ZVP_POSE_MASK_BYTES) limit = ZVP_POSE_MASK_BYTES;
        while (i + run < limit && mask75k[i + run] == b) {
            run++;
        }
        if (run >= 3u) {
            POSE_FLUSH_LIT();
            if (o + 2u > out_cap) return -ENOSPC;
            out_rle[o++] = (uint8_t)(0x80u | (run - 2u));
            out_rle[o++] = b;
            i += run;
        } else {
            lit[lit_n++] = b;
            i++;
            if (lit_n >= 64u) {
                POSE_FLUSH_LIT();
            }
        }
    }
    POSE_FLUSH_LIT();
    #undef POSE_FLUSH_LIT

    if (out_len) *out_len = o;
    return 0;
}

/* ============================================================================
 * 4. 配置默认值与颜色/透明查表
 * ========================================================================== */
void zvp_pose_default_config(zvp_pose_config_t *cfg)
{
    if (!cfg) return;
    cfg->color = ZVP_POSE_COLOR_AMBER;
    cfg->alpha = ZVP_POSE_ALPHA_60;
    cfg->mirror = 0u;
    cfg->portrait = 0u;
    cfg->outline = 1u;
    cfg->sel_idx = 0u;
    cfg->rot_mode = (uint8_t)ZVP_POSE_ROT_AUTO;
    cfg->rocker_switch = 1u;
    cfg->param_fade = 1u;
}

void zvp_pose_sanitize_config(zvp_pose_config_t *cfg)
{
    if (!cfg) return;
    if (cfg->color >= ZVP_POSE_COLOR_COUNT) cfg->color = ZVP_POSE_COLOR_AMBER;
    if (cfg->alpha >= ZVP_POSE_ALPHA_COUNT) cfg->alpha = ZVP_POSE_ALPHA_60;
    cfg->mirror = cfg->mirror ? 1u : 0u;
    cfg->portrait &= 0x03u; /* 0=默认(0°), 1=90°, 2=180°, 3=270° */
    cfg->outline = cfg->outline ? 1u : 0u;
    if (cfg->sel_idx >= ZVP_POSE_MAX_ITEMS) cfg->sel_idx = 0u;
    if (cfg->rot_mode >= ZVP_POSE_ROT_COUNT) cfg->rot_mode = (uint8_t)ZVP_POSE_ROT_AUTO;
    if (cfg->rot_mode != (uint8_t)ZVP_POSE_ROT_AUTO) {
        cfg->portrait = (uint8_t)((cfg->rot_mode - 1u) & 0x03u);
    }
    cfg->rocker_switch = cfg->rocker_switch ? 1u : 0u;
    cfg->param_fade = cfg->param_fade ? 1u : 0u;
}

uint8_t zvp_pose_effective_rotation(uint8_t rot_mode, uint8_t gravity_exif,
                                    uint8_t item_flags, uint8_t manual_portrait)
{
    if (rot_mode >= (uint8_t)ZVP_POSE_ROT_0 && rot_mode < (uint8_t)ZVP_POSE_ROT_COUNT) {
        return (uint8_t)((rot_mode - 1u) & 0x03u);
    }
    if (rot_mode != (uint8_t)ZVP_POSE_ROT_AUTO) {
        return (uint8_t)(manual_portrait & 0x03u);
    }
    bool is_pre_portrait = (item_flags & ZVP_POSE_FLAG_PORTRAIT_SRC) != 0u;
    uint8_t exif = (gravity_exif == 6u || gravity_exif == 8u) ? gravity_exif : 1u;
    if (is_pre_portrait) {
        /* 预旋竖版包(CW 90°, 头朝右缘 x=639)：
         * EXIF 1(正横) -> rot=1(CCW 90°横屏正立)
         * EXIF 6(手柄朝下,天在左缘) -> rot=2(180°头朝左缘满幅正立)
         * EXIF 8(手柄朝上,天在右缘) -> rot=0(0°头朝右缘满幅正立) */
        if (exif == 6u) return 2u;
        if (exif == 8u) return 0u;
        return 1u;
    }
    /* 横版原图(头朝上缘 y=0)：
     * EXIF 1(正横) -> rot=0(0°)
     * EXIF 6(手柄朝下,天在左缘) -> rot=3(270°头朝左缘)
     * EXIF 8(手柄朝上,天在右缘) -> rot=1(90°头朝右缘) */
    if (exif == 6u) return 3u;
    if (exif == 8u) return 1u;
    return 0u;
}

uint8_t zvp_pose_faded_image_opa(zvp_pose_alpha_t alpha)
{
    /* 补偿 Sony RGBA4444 4-bit Alpha 量化，使各透明档在淡出态均落在 ~13-15%(0x22) 可见鬼影 */
    switch (alpha) {
        case ZVP_POSE_ALPHA_25: return 136u;
        case ZVP_POSE_ALPHA_40: return 102u;
        case ZVP_POSE_ALPHA_85: return 51u;
        case ZVP_POSE_ALPHA_60:
        default:                return 68u;
    }
}

uint8_t zvp_pose_alpha_byte(zvp_pose_alpha_t alpha)
{
    switch (alpha) {
        case ZVP_POSE_ALPHA_25: return 0x44u;
        case ZVP_POSE_ALPHA_40: return 0x66u;
        case ZVP_POSE_ALPHA_85: return 0xDDu;
        case ZVP_POSE_ALPHA_60:
        default:                return 0x99u;
    }
}

uint32_t zvp_pose_color_rgb(zvp_pose_color_t color)
{
    switch (color) {
        case ZVP_POSE_COLOR_WHITE: return 0x00FFFFFFu;
        case ZVP_POSE_COLOR_GREEN: return 0x0044DD88u;
        case ZVP_POSE_COLOR_CYAN:  return 0x0044CCFFu;
        case ZVP_POSE_COLOR_AMBER:
        default:                   return 0x00FFAA00u;
    }
}

const char *zvp_pose_err_name(zvp_pose_err_t err)
{
    switch (err) {
        case ZVP_POSE_ERR_NONE:        return "NONE";
        case ZVP_POSE_ERR_DEXP_ACTIVE: return "DEXP_ACTIVE";
        case ZVP_POSE_ERR_BAD_FORMAT:  return "BAD_FORMAT";
        case ZVP_POSE_ERR_IO:          return "IO";
        case ZVP_POSE_ERR_OOM:         return "OOM";
        case ZVP_POSE_ERR_EMPTY:       return "EMPTY";
        default:                       return "UNKNOWN";
    }
}

/* ============================================================================
 * 5. 2-bit 掩码零重解动态变换渲染至 640x480 ARGB8888
 * ========================================================================== */
static inline uint8_t mask_get_px(const uint8_t *mask75k, int x, int y)
{
    uint32_t idx = (uint32_t)y * ZVP_POSE_W + (uint32_t)x;
    return (uint8_t)((mask75k[idx >> 2] >> ((idx & 3u) * 2u)) & 0x03u);
}

static inline uint8_t merge_pose_val(uint8_t a, uint8_t b)
{
    /* 优先级：主线(2) > 细结构/AA(3) > 暗描边(1) > 透明(0) */
    if (a == 2u || b == 2u) return 2u;
    if (a == 3u || b == 3u) return 3u;
    if (a == 1u || b == 1u) return 1u;
    return 0u;
}

static uint8_t pose_outline_alpha(uint8_t a_main)
{
    /* 柔和暗描边始终略轻于主线，保持 0x11 RGBA4444 阶梯，避免黑框厚重发糊 */
    switch (a_main) {
        case 0x44u: return 0x33u;
        case 0x66u: return 0x44u;
        case 0xDDu: return 0x99u;
        case 0x99u:
        default:    return 0x66u;
    }
}

void zvp_pose_render_argb_ex(const uint8_t *mask75k,
                             const zvp_pose_config_t *cfg,
                             uint8_t item_flags,
                             uint32_t *out_argb)
{
    if (!mask75k || !out_argb) return;
    zvp_pose_config_t c;
    if (cfg) {
        c = *cfg;
        zvp_pose_sanitize_config(&c);
    } else {
        zvp_pose_default_config(&c);
    }

    uint32_t rgb = zvp_pose_color_rgb((zvp_pose_color_t)c.color);
    uint8_t a_main = zvp_pose_alpha_byte((zvp_pose_alpha_t)c.alpha);
    /* 对齐 RGBA4444 16 阶量化（高半字节 == 低半字节）：val=3 用于细结构线与柔化抗锯齿 */
    uint8_t a_aa = (uint8_t)(((a_main >> 5) << 4) | (a_main >> 5));
    if (a_aa == 0u) a_aa = 0x11u;
    uint8_t a_out = pose_outline_alpha(a_main);

    uint32_t lut[4];
    lut[0] = 0x00000000u;
    lut[1] = c.outline ? ((uint32_t)a_out << 24) : 0x00000000u;
    lut[2] = ((uint32_t)a_main << 24) | rgb;
    lut[3] = ((uint32_t)a_aa << 24) | rgb;

    /* 默认统一限制在 16:9 取景区 (y=34..393, h=360)，彻底避让下方 y=428..479 原厂参数栏 */
    memset(out_argb, 0, ZVP_POSE_ARGB_BYTES);

    bool is_pre_portrait = (item_flags & ZVP_POSE_FLAG_PORTRAIT_SRC) != 0u;
    uint8_t rot = c.portrait & 0x03u; /* 0=默认, 1=90°, 2=180°, 3=270° */

    /* 1. 0° / 180°：保持 4:3 画幅等比缩至 480x360 居中于 x=80..559, y=34..393
     *    缩放比 3/4 (步进 4/3) 下，k%3==0 时恰好跨过 1 像素：合并被跳过的相邻样本防 1px 断线。 */
    if (rot == 0u || rot == 2u) {
        const int dst_x0 = 80;
        const int dst_y0 = (int)ZVP_POSE_VIEW_Y; /* 34 */
        const int dst_w  = 480;
        const int dst_h  = (int)ZVP_POSE_VIEW_H; /* 360 */
        bool rot180 = (rot == 2u);
        /* 镜像始终作用于人物自身的左右轴：横版原图=X轴，预旋转竖拍原图=Y轴 */
        bool flip_x = is_pre_portrait ? rot180 : (rot180 != (c.mirror != 0u));
        bool flip_y = is_pre_portrait ? (rot180 != (c.mirror != 0u)) : rot180;

        for (int ky = 0; ky < dst_h; ++ky) {
            int by = (ky * 4) / 3;
            if (by >= (int)ZVP_POSE_H) by = (int)ZVP_POSE_H - 1;
            int by_skip = (by > 0) ? (by - 1) : by;
            bool need_sy_skip = ((ky % 3) == 0 && ky > 0);
            int sy0 = flip_y ? ((int)ZVP_POSE_H - 1 - by) : by;
            int sy_skip = flip_y ? ((int)ZVP_POSE_H - 1 - by_skip) : by_skip;
            uint32_t *dst_row = out_argb + (size_t)(dst_y0 + ky) * ZVP_POSE_W;

            for (int kx = 0; kx < dst_w; ++kx) {
                int bx = (kx * 4) / 3;
                if (bx >= (int)ZVP_POSE_W) bx = (int)ZVP_POSE_W - 1;
                int bx_skip = (bx > 0) ? (bx - 1) : bx;
                bool need_sx_skip = ((kx % 3) == 0 && kx > 0);
                int sx0 = flip_x ? ((int)ZVP_POSE_W - 1 - bx) : bx;
                int sx_skip = flip_x ? ((int)ZVP_POSE_W - 1 - bx_skip) : bx_skip;

                uint8_t v = mask_get_px(mask75k, sx0, sy0);
                if (need_sx_skip) {
                    v = merge_pose_val(v, mask_get_px(mask75k, sx_skip, sy0));
                }
                if (need_sy_skip) {
                    v = merge_pose_val(v, mask_get_px(mask75k, sx0, sy_skip));
                    if (need_sx_skip) {
                        v = merge_pose_val(v, mask_get_px(mask75k, sx_skip, sy_skip));
                    }
                }
                dst_row[dst_x0 + kx] = lut[v];
            }
        }
        return;
    }

    /* 2. 90° / 270°：旋转 90° 后等比缩至 270x360 居中于 x=185..454, y=34..393
     *    - 横版原图：rot=1 顺时针 90°（头朝右缘适配右手竖握），rot=3 逆时针 90°（头朝左缘）
     *    - 预旋转竖拍原图：rot=1 逆时针 90°（一键转正为横屏正立），rot=3 顺时针 90°（倒立） */
    const int dst_x0 = 185;
    const int dst_y0 = (int)ZVP_POSE_VIEW_Y; /* 34 */
    const int dst_w  = 270;
    const int dst_h  = (int)ZVP_POSE_VIEW_H; /* 360 */
    bool cw = is_pre_portrait ? (rot == 3u) : (rot == 1u);

    for (int ky = 0; ky < dst_h; ++ky) {
        int ox_a = (ky * (int)ZVP_POSE_W) / dst_h;
        int ox_b = (((ky + 1) * (int)ZVP_POSE_W) - 1) / dst_h;
        if (ox_b < ox_a) ox_b = ox_a;
        if (ox_b >= (int)ZVP_POSE_W) ox_b = (int)ZVP_POSE_W - 1;
        uint32_t *dst_row = out_argb + (size_t)(dst_y0 + ky) * ZVP_POSE_W;

        for (int kx = 0; kx < dst_w; ++kx) {
            int oy_a = (kx * (int)ZVP_POSE_H) / dst_w;
            int oy_b = (((kx + 1) * (int)ZVP_POSE_H) - 1) / dst_w;
            if (oy_b < oy_a) oy_b = oy_a;
            if (oy_b >= (int)ZVP_POSE_H) oy_b = (int)ZVP_POSE_H - 1;

            uint8_t v = 0u;
            for (int ox = ox_a; ox <= ox_b && v != 2u; ++ox) {
                int sx = cw ? ox : ((int)ZVP_POSE_W - 1 - ox);
                if (!is_pre_portrait && c.mirror) {
                    sx = (int)ZVP_POSE_W - 1 - sx;
                }
                for (int oy = oy_a; oy <= oy_b; ++oy) {
                    int sy = cw ? ((int)ZVP_POSE_H - 1 - oy) : oy;
                    if (is_pre_portrait && c.mirror) {
                        sy = (int)ZVP_POSE_H - 1 - sy;
                    }
                    v = merge_pose_val(v, mask_get_px(mask75k, sx, sy));
                    if (v == 2u) break;
                }
            }
            dst_row[dst_x0 + kx] = lut[v];
        }
    }
}

void zvp_pose_render_argb(const uint8_t *mask75k,
                          const zvp_pose_config_t *cfg,
                          uint32_t *out_argb)
{
    zvp_pose_render_argb_ex(mask75k, cfg, 0u, out_argb);
}

void zvp_pose_render_mask_thumb(const uint8_t *mask75k,
                                uint8_t item_flags,
                                uint8_t color,
                                uint32_t *out_argb_120x90)
{
    if (!mask75k || !out_argb_120x90) return;
    const int tw = (int)ZVP_POSE_THUMB_W;
    const int th = (int)ZVP_POSE_THUMB_H;
    const uint32_t bg = 0xFF111111u;
    uint32_t rgb = zvp_pose_color_rgb((color < ZVP_POSE_COLOR_COUNT)
                                          ? (zvp_pose_color_t)color
                                          : ZVP_POSE_COLOR_AMBER);
    /* 内部 3D 细线用 55% 亮度混入深灰底，层次分明 */
    uint32_t r = (((rgb >> 16) & 0xFFu) * 140u + 17u * 115u) >> 8;
    uint32_t g = (((rgb >>  8) & 0xFFu) * 140u + 17u * 115u) >> 8;
    uint32_t b = (( rgb        & 0xFFu) * 140u + 17u * 115u) >> 8;
    uint32_t col_main   = 0xFF000000u | rgb;
    uint32_t col_detail = 0xFF000000u | (r << 16) | (g << 8) | b;

    for (int i = 0; i < tw * th; ++i) {
        out_argb_120x90[i] = bg;
    }

    bool is_pre_portrait = (item_flags & ZVP_POSE_FLAG_PORTRAIT_SRC) != 0u;
    if (is_pre_portrait) {
        /* 预旋转竖拍原图 (CW 90°, 头在 sx=639, 脚在 sx=0)：逆时针转正为 68x90 居中于 tx=26..93 */
        const int draw_w = 68;
        const int off_x = (tw - draw_w) / 2; /* 26 */
        for (int ty = 0; ty < th; ++ty) {
            /* ty=0(头) -> sx 靠近 639；ty=89(脚) -> sx 靠近 0 */
            int sx_hi = (int)ZVP_POSE_W - 1 - (ty * (int)ZVP_POSE_W) / th;
            int sx_lo = (int)ZVP_POSE_W - 1 - (((ty + 1) * (int)ZVP_POSE_W) - 1) / th;
            if (sx_lo < 0) sx_lo = 0;
            if (sx_hi >= (int)ZVP_POSE_W) sx_hi = (int)ZVP_POSE_W - 1;
            int step_x = (sx_hi - sx_lo > 3) ? 2 : 1;
            uint32_t *drow = out_argb_120x90 + (size_t)ty * (size_t)tw;
            for (int kx = 0; kx < draw_w; ++kx) {
                int sy_lo = (kx * (int)ZVP_POSE_H) / draw_w;
                int sy_hi = (((kx + 1) * (int)ZVP_POSE_H) - 1) / draw_w;
                if (sy_hi >= (int)ZVP_POSE_H) sy_hi = (int)ZVP_POSE_H - 1;
                int step_y = (sy_hi - sy_lo > 3) ? 2 : 1;
                uint8_t v = 0u;
                for (int sx = sx_lo; sx <= sx_hi && v != 2u; sx += step_x) {
                    for (int sy = sy_lo; sy <= sy_hi; sy += step_y) {
                        v = merge_pose_val(v, mask_get_px(mask75k, sx, sy));
                        if (v == 2u) break;
                    }
                }
                if (v == 2u)      drow[off_x + kx] = col_main;
                else if (v == 3u) drow[off_x + kx] = col_detail;
            }
        }
        return;
    }

    /* 横版模板直接等比降采样铺满 120x90 */
    for (int ty = 0; ty < th; ++ty) {
        int sy_lo = (ty * (int)ZVP_POSE_H) / th;
        int sy_hi = (((ty + 1) * (int)ZVP_POSE_H) - 1) / th;
        if (sy_hi >= (int)ZVP_POSE_H) sy_hi = (int)ZVP_POSE_H - 1;
        int step_y = (sy_hi - sy_lo > 3) ? 2 : 1;
        uint32_t *drow = out_argb_120x90 + (size_t)ty * (size_t)tw;
        for (int tx = 0; tx < tw; ++tx) {
            int sx_lo = (tx * (int)ZVP_POSE_W) / tw;
            int sx_hi = (((tx + 1) * (int)ZVP_POSE_W) - 1) / tw;
            if (sx_hi >= (int)ZVP_POSE_W) sx_hi = (int)ZVP_POSE_W - 1;
            int step_x = (sx_hi - sx_lo > 3) ? 2 : 1;
            uint8_t v = 0u;
            for (int sy = sy_lo; sy <= sy_hi && v != 2u; sy += step_y) {
                for (int sx = sx_lo; sx <= sx_hi; sx += step_x) {
                    v = merge_pose_val(v, mask_get_px(mask75k, sx, sy));
                    if (v == 2u) break;
                }
            }
            if (v == 2u)      drow[tx] = col_main;
            else if (v == 3u) drow[tx] = col_detail;
        }
    }
}

/* ============================================================================
 * 6. 散放 .PNG / .JPG 双层立体抠线提取 2-bit 掩码 (纯整数，零浮点依赖)
 *    - 粗黑外轮廓 -> val=2 + 4邻域 1px 柔和暗描边 (val=1)
 *    - 浅灰内部 3D 结构线（头部十字/关节环/躯干中轴）-> val=3（半透明无黑边）
 *    - 支持 RGBA 透明 PNG 与 白底/黑底 不透明 PNG/JPG
 *    - 支持竖版人像图自动顺时针 90° 满屏展开并置 ZVP_POSE_FLAG_PORTRAIT_SRC
 * ========================================================================== */
static void pose_orient_inverse(int orient, int w, int h, int ox, int oy, int *sx, int *sy)
{
    switch (orient) {
        case 2: *sx = w - 1 - ox; *sy = oy;          break;
        case 3: *sx = w - 1 - ox; *sy = h - 1 - oy;  break;
        case 4: *sx = ox;         *sy = h - 1 - oy;  break;
        case 5: *sx = oy;         *sy = ox;          break;
        case 6: *sx = oy;         *sy = h - 1 - ox;  break;
        case 7: *sx = w - 1 - oy; *sy = h - 1 - ox;  break;
        case 8: *sx = w - 1 - oy; *sy = ox;          break;
        case 1:
        default:*sx = ox;         *sy = oy;          break;
    }
}

static int pose_extract_pixels_dual(const uint8_t *pixels, int w, int h, int channels,
                                    int orientation, bool auto_portrait,
                                    uint8_t *out_mask75k, uint8_t *out_flags)
{
    if (out_flags) *out_flags = 0u;
    if (!pixels || w <= 0 || h <= 0 || (channels != 3 && channels != 4) || !out_mask75k) {
        return -EINVAL;
    }
    memset(out_mask75k, 0, ZVP_POSE_MASK_BYTES);
    if (orientation < 1 || orientation > 8) orientation = 1;

    bool swap_wh = (orientation >= 5 && orientation <= 8);
    int ow = swap_wh ? h : w;
    int oh = swap_wh ? w : h;

    /* 竖版人像图 (oh > ow * 1.08) 自动顺时针旋转 90° 铺满 640x480（头朝右缘 x=639，右手竖握即直立） */
    bool rot_cw90 = auto_portrait && ((int64_t)oh * 100LL > (int64_t)ow * 108LL);
    int vw = rot_cw90 ? oh : ow;
    int vh = rot_cw90 ? ow : oh;
    if (out_flags && rot_cw90) {
        *out_flags = (uint8_t)ZVP_POSE_FLAG_PORTRAIT_SRC;
    }

    /* 检测 RGBA 是否含实质透明背景（>5% 采样像素 alpha < 128） */
    bool use_alpha = false;
    bool alpha_dark_lines = true;
    if (channels == 4) {
        int step_x = (w > 64) ? (w / 64) : 1;
        int step_y = (h > 64) ? (h / 64) : 1;
        uint32_t total_s = 0u, trans_s = 0u, opaque_cnt = 0u;
        uint64_t opaque_lum_sum = 0ULL;
        for (int y = 0; y < h; y += step_y) {
            for (int x = 0; x < w; x += step_x) {
                const uint8_t *p = pixels + ((size_t)y * (size_t)w + (size_t)x) * 4u;
                total_s++;
                if (p[3] < 128u) {
                    trans_s++;
                } else {
                    opaque_lum_sum += (uint64_t)((77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8);
                    opaque_cnt++;
                }
            }
        }
        if (total_s > 0u && trans_s * 20u > total_s) {
            use_alpha = true;
            if (opaque_cnt > 0u) {
                alpha_dark_lines = (opaque_lum_sum / opaque_cnt) < 128ULL;
            }
        }
    }

    /* 非透明图：四角 8x8 采样判定白底黑线 vs 黑底白线 */
    int bg_luma = 255;
    bool light_bg = true;
    if (!use_alpha) {
        int cw = (ow < 8) ? ow : 8;
        int ch = (oh < 8) ? oh : 8;
        uint32_t corner_sum = 0u;
        uint32_t corner_cnt = 0u;
        const int bx_list[2] = { 0, ow - cw };
        const int by_list[2] = { 0, oh - ch };
        for (int ci = 0; ci < 2; ++ci) {
            for (int cj = 0; cj < 2; ++cj) {
                for (int yy = 0; yy < ch; ++yy) {
                    for (int xx = 0; xx < cw; ++xx) {
                        int sx, sy;
                        pose_orient_inverse(orientation, w, h,
                                            bx_list[ci] + xx, by_list[cj] + yy, &sx, &sy);
                        if (sx < 0) sx = 0;
                        if (sx >= w) sx = w - 1;
                        if (sy < 0) sy = 0;
                        if (sy >= h) sy = h - 1;
                        const uint8_t *p = pixels + ((size_t)sy * (size_t)w + (size_t)sx) * (size_t)channels;
                        uint32_t lum = (77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8;
                        corner_sum += lum;
                        corner_cnt++;
                    }
                }
            }
        }
        bg_luma = corner_cnt ? (int)(corner_sum / corner_cnt) : 255;
        light_bg = (bg_luma >= 128);
    }

    /* 等比缩放适配 640x480 */
    int dw, dh;
    if ((int64_t)vw * (int64_t)ZVP_POSE_H > (int64_t)vh * (int64_t)ZVP_POSE_W) {
        dw = (int)ZVP_POSE_W;
        dh = (int)(((int64_t)vh * (int64_t)ZVP_POSE_W) / vw);
    } else {
        dh = (int)ZVP_POSE_H;
        dw = (int)(((int64_t)vw * (int64_t)ZVP_POSE_H) / vh);
    }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    if (dw > (int)ZVP_POSE_W) dw = (int)ZVP_POSE_W;
    if (dh > (int)ZVP_POSE_H) dh = (int)ZVP_POSE_H;
    int off_x = ((int)ZVP_POSE_W - dw) / 2;
    int off_y = ((int)ZVP_POSE_H - dh) / 2;

    uint8_t *fg = (uint8_t *)calloc(1u, ZVP_POSE_MASK_PIXELS);
    if (!fg) return -ENOMEM;

    int max_fg = 0;
    for (int dy = 0; dy < dh; ++dy) {
        int vy0 = (int)(((int64_t)dy * vh) / dh);
        int vy1 = (int)(((int64_t)(dy + 1) * vh) / dh) - 1;
        if (vy1 < vy0) vy1 = vy0;
        if (vy1 >= vh) vy1 = vh - 1;
        uint8_t *fg_row = fg + (size_t)(off_y + dy) * ZVP_POSE_W;

        for (int dx = 0; dx < dw; ++dx) {
            int vx0 = (int)(((int64_t)dx * vw) / dw);
            int vx1 = (int)(((int64_t)(dx + 1) * vw) / dw) - 1;
            if (vx1 < vx0) vx1 = vx0;
            if (vx1 >= vw) vx1 = vw - 1;

            /* 缩放窗内极值采样：防止 1px 灰色结构细线在缩小到 640x480 时消失 */
            int best_d = 0;
            int step_x = (vx1 - vx0 > 3) ? ((vx1 - vx0) / 3) : 1;
            int step_y = (vy1 - vy0 > 3) ? ((vy1 - vy0) / 3) : 1;
            for (int vy = vy0; vy <= vy1; vy += step_y) {
                for (int vx = vx0; vx <= vx1; vx += step_x) {
                    int ox = rot_cw90 ? vy : vx;
                    int oy = rot_cw90 ? (oh - 1 - vx) : vy;
                    if (ox < 0) ox = 0;
                    if (ox >= ow) ox = ow - 1;
                    if (oy < 0) oy = 0;
                    if (oy >= oh) oy = oh - 1;
                    int sx, sy;
                    pose_orient_inverse(orientation, w, h, ox, oy, &sx, &sy);
                    if (sx < 0) sx = 0;
                    if (sx >= w) sx = w - 1;
                    if (sy < 0) sy = 0;
                    if (sy >= h) sy = h - 1;
                    const uint8_t *p = pixels + ((size_t)sy * (size_t)w + (size_t)sx) * (size_t)channels;
                    int lum = (int)((77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8);
                    int d;
                    if (use_alpha) {
                        int a = (int)p[3];
                        if (a <= 20) {
                            d = 0;
                        } else {
                            /* 保留深黑主轮廓与浅灰结构线的灰度层次 */
                            int tone = alpha_dark_lines ? (255 - lum) : lum;
                            if (tone < 90) tone = 90;
                            d = (a * tone) / 255;
                        }
                    } else {
                        d = light_bg ? (bg_luma - lum) : (lum - bg_luma);
                    }
                    if (d > best_d) best_d = d;
                }
            }
            if (best_d > 20) {
                int val = (best_d > 255) ? 255 : best_d;
                fg_row[off_x + dx] = (uint8_t)val;
                if (val > max_fg) max_fg = val;
            }
        }
    }

    if (max_fg < 32) {
        free(fg);
        return 0;
    }

    /* 双层立体门限：
     * - thr_core (60% 峰值): 精准捕获粗黑主轮廓 -> val=2 + 4 邻域 1px 暗描边
     * - thr_detail (18% 峰值): 完整保留浅灰 3D 关节环/头部十字/中轴结构线 -> val=3（不包黑边） */
    int thr_core   = (max_fg * 60) / 100;
    int thr_detail = (max_fg * 18) / 100;
    if (thr_core < 48) thr_core = 48;
    if (thr_detail < 18) thr_detail = 18;
    if (thr_detail >= thr_core) thr_detail = thr_core / 2;

    /* 剔除孤立 1px 压缩杂点 */
    for (int y = 0; y < (int)ZVP_POSE_H; ++y) {
        for (int x = 0; x < (int)ZVP_POSE_W; ++x) {
            size_t idx = (size_t)y * ZVP_POSE_W + (size_t)x;
            int v = fg[idx];
            if (v < thr_detail) continue;

            bool has_nb = false;
            for (int ny = -1; ny <= 1 && !has_nb; ++ny) {
                int yy = y + ny;
                if (yy < 0 || yy >= (int)ZVP_POSE_H) continue;
                for (int nx = -1; nx <= 1; ++nx) {
                    if (nx == 0 && ny == 0) continue;
                    int xx = x + nx;
                    if (xx < 0 || xx >= (int)ZVP_POSE_W) continue;
                    if (fg[(size_t)yy * ZVP_POSE_W + (size_t)xx] >= thr_detail) {
                        has_nb = true;
                        break;
                    }
                }
            }
            if (!has_nb && v < (max_fg * 75) / 100) {
                fg[idx] = 0u;
            }
        }
    }

    /* 生成 2-bit 标签：2=主线核心, 1=仅 4-邻域紧贴核心的柔和暗描边, 3=浅灰立体结构细线 */
    for (int y = 0; y < (int)ZVP_POSE_H; ++y) {
        for (int x = 0; x < (int)ZVP_POSE_W; ++x) {
            size_t idx = (size_t)y * ZVP_POSE_W + (size_t)x;
            uint8_t label = 0u;
            int v = fg[idx];
            if (v >= thr_core) {
                label = 2u;
            } else {
                bool near_core4 = false;
                if (x > 0 && fg[idx - 1u] >= thr_core) near_core4 = true;
                else if (x + 1 < (int)ZVP_POSE_W && fg[idx + 1u] >= thr_core) near_core4 = true;
                else if (y > 0 && fg[idx - ZVP_POSE_W] >= thr_core) near_core4 = true;
                else if (y + 1 < (int)ZVP_POSE_H && fg[idx + ZVP_POSE_W] >= thr_core) near_core4 = true;

                if (near_core4) {
                    label = 1u;
                } else if (v >= thr_detail) {
                    label = 3u;
                }
            }
            if (label != 0u) {
                out_mask75k[idx >> 2] |= (uint8_t)(label << ((idx & 3u) * 2u));
            }
        }
    }

    free(fg);
    return 0;
}

int zvp_pose_extract_from_rgb_ex(const uint8_t *rgb, int w, int h,
                                 int orientation, bool auto_portrait,
                                 uint8_t *out_mask75k, uint8_t *out_flags)
{
    return pose_extract_pixels_dual(rgb, w, h, 3, orientation, auto_portrait,
                                    out_mask75k, out_flags);
}

int zvp_pose_extract_from_rgb_oriented(const uint8_t *rgb, int w, int h,
                                       int orientation, uint8_t *out_mask75k)
{
    return pose_extract_pixels_dual(rgb, w, h, 3, orientation, false, out_mask75k, NULL);
}

int zvp_pose_extract_from_rgb(const uint8_t *rgb, int w, int h, uint8_t *out_mask75k)
{
    return pose_extract_pixels_dual(rgb, w, h, 3, 1, false, out_mask75k, NULL);
}

int zvp_pose_extract_from_rgba_oriented(const uint8_t *rgba, int w, int h,
                                        int orientation, bool auto_portrait,
                                        uint8_t *out_mask75k, uint8_t *out_flags)
{
    return pose_extract_pixels_dual(rgba, w, h, 4, orientation, auto_portrait,
                                    out_mask75k, out_flags);
}

/* ============================================================================
 * 7. PNG (LodePNG) 与 JPEG (TJpgDec) 解码桥接
 * ========================================================================== */
int zvp_pose_decode_png_rgba(const uint8_t *png, size_t len,
                             uint8_t **out_rgba, int *out_w, int *out_h)
{
    if (out_rgba) *out_rgba = NULL;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (!png || len < 33u || !out_rgba) return -EINVAL;

    static const uint8_t k_png_sig[8] = { 0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au };
    if (memcmp(png, k_png_sig, 8u) != 0) return -EINVAL;
    if (memcmp(png + 12u, "IHDR", 4u) != 0) return -EINVAL;

    uint32_t iw = read_be32(png + 16u);
    uint32_t ih = read_be32(png + 20u);
    uint8_t bit_depth = png[24u];
    /* 防 OOM 与 16-bit 缓冲越界：限制 8-bit 以内且总像素 <= 4MP (<= 16 MiB RGBA) */
    if (iw == 0u || ih == 0u || iw > 4096u || ih > 4096u ||
        (uint64_t)iw * (uint64_t)ih > 4000000ULL || bit_depth > 8u) {
        return -EFBIG;
    }

    unsigned char *raw = NULL;
    unsigned dw = 0u, dh = 0u;
    unsigned err = lodepng_decode32(&raw, &dw, &dh, png, len);
    if (err != 0u || !raw) {
        if (raw) {
            zvp_lp_buf_destroy((zvp_lp_buf_t *)raw);
        }
        return (err == 83u) ? -ENOMEM : -EINVAL;
    }

    zvp_lp_buf_t *lpb = (zvp_lp_buf_t *)raw;
    if (!lpb->data || dw == 0u || dh == 0u ||
        lpb->data_size < (size_t)dw * (size_t)dh * 4u) {
        zvp_lp_buf_destroy(lpb);
        return -EINVAL;
    }

    *out_rgba = lpb->data;
    free(lpb);
    if (out_w) *out_w = (int)dw;
    if (out_h) *out_h = (int)dh;
    return 0;
}

#if !ZVP_FEAT_DOUBLE_EXP
typedef struct pose_jd_ctx {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
    uint8_t       *rgb;
    int            w;
    int            h;
} pose_jd_ctx_t;

static size_t pose_jd_in(JDEC *jd, uint8_t *buff, size_t nbyte)
{
    pose_jd_ctx_t *c = (pose_jd_ctx_t *)jd->device;
    if (!c || c->pos >= c->len) return 0u;
    size_t avail = c->len - c->pos;
    if (nbyte > avail) nbyte = avail;
    if (buff && nbyte > 0u) {
        memcpy(buff, c->data + c->pos, nbyte);
    }
    c->pos += nbyte;
    return nbyte;
}

static int pose_jd_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    pose_jd_ctx_t *c = (pose_jd_ctx_t *)jd->device;
    const uint8_t *src = (const uint8_t *)bitmap;
    int rw = rect->right - rect->left + 1;
    int rh = rect->bottom - rect->top + 1;
    for (int row = 0; row < rh; ++row) {
        int dy = rect->top + row;
        if (dy < 0 || dy >= c->h) continue;
        uint8_t *dst = c->rgb + ((size_t)dy * (size_t)c->w + (size_t)rect->left) * 3u;
        const uint8_t *srow = src + (size_t)row * (size_t)rw * 3u;
        memcpy(dst, srow, (size_t)rw * 3u);
    }
    return 1;
}

static int pose_decode_jpeg_fallback(const uint8_t *jpg, size_t len, int scale,
                                     uint8_t **out_rgb, int *out_w, int *out_h)
{
    if (!jpg || len < 4u || !out_rgb) return -EINVAL;
    *out_rgb = NULL;
    if (scale < 0) scale = 0;
    if (scale > 3) scale = 3;

    pose_jd_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.data = jpg;
    c.len = len;
    JDEC jd;
    uint8_t pool[16384];
    if (jd_prepare(&jd, pose_jd_in, pool, sizeof(pool), &c) != JDR_OK) {
        return -EINVAL;
    }
    int ow = (int)(jd.width >> scale);
    int oh = (int)(jd.height >> scale);
    if (ow <= 0 || oh <= 0) return -EINVAL;
    c.rgb = (uint8_t *)malloc((size_t)ow * (size_t)oh * 3u);
    if (!c.rgb) return -ENOMEM;
    c.w = ow;
    c.h = oh;
    if (jd_decomp(&jd, pose_jd_out, (uint8_t)scale) != JDR_OK) {
        free(c.rgb);
        return -EINVAL;
    }
    *out_rgb = c.rgb;
    if (out_w) *out_w = ow;
    if (out_h) *out_h = oh;
    return 0;
}
#endif

static int pose_probe_jpeg_dims_scale(const uint8_t *jpg, size_t len, int *out_orient)
{
    if (out_orient) *out_orient = 1;
#if ZVP_FEAT_DOUBLE_EXP
    zvp_dexp_jpeg_meta_t meta;
    if (zvp_dexp_parse_jpeg_meta(jpg, len, &meta) == 0) {
        if (out_orient && meta.orientation >= 1u && meta.orientation <= 8u) {
            *out_orient = (int)meta.orientation;
        }
        uint16_t maxd = (meta.width > meta.height) ? meta.width : meta.height;
        if (maxd > 3840u) return 3;
        if (maxd > 1920u) return 2;
        if (maxd > 960u)  return 1;
    }
    return 0;
#else
    if (!jpg || len < 4u || jpg[0] != 0xFFu || jpg[1] != 0xD8u) return 0;
    size_t pos = 2u;
    while (pos + 4u < len) {
        if (jpg[pos] != 0xFFu) { pos++; continue; }
        while (pos < len && jpg[pos] == 0xFFu) pos++;
        if (pos >= len) break;
        uint8_t mk = jpg[pos++];
        if (mk == 0xD9u || mk == 0xDAu) break;
        if (mk == 0xD8u || mk == 0x01u || (mk >= 0xD0u && mk <= 0xD7u)) continue;
        if (pos + 2u > len) break;
        uint16_t sl = (uint16_t)(((uint16_t)jpg[pos] << 8) | jpg[pos + 1u]);
        if (sl < 2u || pos + sl > len) break;
        if ((mk == 0xC0u || mk == 0xC1u || mk == 0xC2u) && sl >= 7u) {
            uint16_t h = (uint16_t)(((uint16_t)jpg[pos + 3u] << 8) | jpg[pos + 4u]);
            uint16_t w = (uint16_t)(((uint16_t)jpg[pos + 5u] << 8) | jpg[pos + 6u]);
            uint16_t maxd = (w > h) ? w : h;
            if (maxd > 3840u) return 3;
            if (maxd > 1920u) return 2;
            if (maxd > 960u)  return 1;
            return 0;
        }
        pos += sl;
    }
    return 0;
#endif
}

static int pose_decode_jpg_to_mask(const uint8_t *jpg, size_t len,
                                   uint8_t *out_mask75k, uint8_t *out_flags)
{
    int orient = 1;
    int scale = pose_probe_jpeg_dims_scale(jpg, len, &orient);
    uint8_t *rgb = NULL;
    int rw = 0, rh = 0;
#if ZVP_FEAT_DOUBLE_EXP
    int rc = zvp_dexp_decode_jpeg_rgb(jpg, len, scale, &rgb, &rw, &rh);
#else
    int rc = pose_decode_jpeg_fallback(jpg, len, scale, &rgb, &rw, &rh);
#endif
    if (rc != 0 || !rgb) {
        return (rc != 0) ? rc : -EINVAL;
    }
    rc = zvp_pose_extract_from_rgb_ex(rgb, rw, rh, orient, true, out_mask75k, out_flags);
    free(rgb);
    return rc;
}

static int pose_decode_png_to_mask(const uint8_t *png, size_t len,
                                   uint8_t *out_mask75k, uint8_t *out_flags)
{
    uint8_t *rgba = NULL;
    int rw = 0, rh = 0;
    int rc = zvp_pose_decode_png_rgba(png, len, &rgba, &rw, &rh);
    if (rc != 0 || !rgba) {
        return (rc != 0) ? rc : -EINVAL;
    }
    rc = zvp_pose_extract_from_rgba_oriented(rgba, rw, rh, 1, true, out_mask75k, out_flags);
    free(rgba);
    return rc;
}

/* ============================================================================
 * 8. 条目解码、分类推断、来源切换与渲染同步
 * ========================================================================== */
static bool pose_str_contains_ci(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0u;
        for (; i < nlen && p[i]; ++i) {
            char a = p[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
        }
        if (i == nlen) return true;
    }
    return false;
}

static uint8_t pose_infer_cat_from_name(const char *name)
{
    if (!name || !name[0]) return (uint8_t)ZVP_POSE_CAT_CUSTOM;
    if (pose_str_contains_ci(name, "couple") || pose_str_contains_ci(name, "pair") ||
        pose_str_contains_ci(name, "double") || pose_str_contains_ci(name, "two")) {
        return (uint8_t)ZVP_POSE_CAT_COUPLE;
    }
    if (pose_str_contains_ci(name, "close") || pose_str_contains_ci(name, "head") ||
        pose_str_contains_ci(name, "face")) {
        return (uint8_t)ZVP_POSE_CAT_CLOSEUP;
    }
    if (pose_str_contains_ci(name, "sit") || pose_str_contains_ci(name, "seat") ||
        pose_str_contains_ci(name, "chair")) {
        return (uint8_t)ZVP_POSE_CAT_SIT;
    }
    if (pose_str_contains_ci(name, "half") || pose_str_contains_ci(name, "upper") ||
        pose_str_contains_ci(name, "waist") || pose_str_contains_ci(name, "bust")) {
        return (uint8_t)ZVP_POSE_CAT_HALF;
    }
    if (pose_str_contains_ci(name, "full") || pose_str_contains_ci(name, "stand") ||
        pose_str_contains_ci(name, "body")) {
        return (uint8_t)ZVP_POSE_CAT_FULL;
    }
    return (uint8_t)ZVP_POSE_CAT_CUSTOM;
}

static bool pose_str_eq_ci(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return *a == '\0' && *b == '\0';
}

static int pose_str_cmp_ci(const char *a, const char *b)
{
    if (!a && !b) return 0;
    if (!a) return -1;
    if (!b) return 1;
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return (int)(unsigned char)ca - (int)(unsigned char)cb;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static bool pose_ends_with_ci(const char *s, size_t len, const char *suf)
{
    size_t slen = strlen(suf);
    if (len < slen) return false;
    const char *p = s + (len - slen);
    for (size_t i = 0u; i < slen; ++i) {
        char a = p[i];
        char b = suf[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

uint8_t zvp_pose_parse_name_angle(const char *raw_name, char *out_group, size_t group_cap)
{
    char stem[ZVP_POSE_NAME_LEN];
    stem[0] = '\0';
    if (raw_name && raw_name[0]) {
        snprintf(stem, sizeof(stem), "%s", raw_name);
    }
    size_t len = strlen(stem);
    if (pose_ends_with_ci(stem, len, ".jpeg")) {
        len -= 5u;
        stem[len] = '\0';
    } else if (pose_ends_with_ci(stem, len, ".png") || pose_ends_with_ci(stem, len, ".jpg")) {
        len -= 4u;
        stem[len] = '\0';
    }

    static const struct {
        const char *suf;
        uint8_t     angle;
    } k_angle_sufs[] = {
        { "three_quarter", (uint8_t)ZVP_POSE_ANGLE_DIAG  },
        { "profile",       (uint8_t)ZVP_POSE_ANGLE_SIDE  },
        { "bottom",        (uint8_t)ZVP_POSE_ANGLE_LOW   },
        { "front",         (uint8_t)ZVP_POSE_ANGLE_FRONT },
        { "above",         (uint8_t)ZVP_POSE_ANGLE_HIGH  },
        { "below",         (uint8_t)ZVP_POSE_ANGLE_LOW   },
        { "diag",          (uint8_t)ZVP_POSE_ANGLE_DIAG  },
        { "side",          (uint8_t)ZVP_POSE_ANGLE_SIDE  },
        { "high",          (uint8_t)ZVP_POSE_ANGLE_HIGH  },
        { "back",          (uint8_t)ZVP_POSE_ANGLE_BACK  },
        { "rear",          (uint8_t)ZVP_POSE_ANGLE_BACK  },
        { "low",           (uint8_t)ZVP_POSE_ANGLE_LOW   },
        { "top",           (uint8_t)ZVP_POSE_ANGLE_HIGH  },
        { "3q",            (uint8_t)ZVP_POSE_ANGLE_DIAG  },
    };

    uint8_t angle = (uint8_t)ZVP_POSE_ANGLE_NONE;
    for (size_t i = 0u; i < sizeof(k_angle_sufs) / sizeof(k_angle_sufs[0]); ++i) {
        size_t sl = strlen(k_angle_sufs[i].suf);
        if (len > sl + 1u &&
            (stem[len - sl - 1u] == '_' || stem[len - sl - 1u] == '-') &&
            pose_ends_with_ci(stem, len, k_angle_sufs[i].suf)) {
            angle = k_angle_sufs[i].angle;
            len -= (sl + 1u);
            stem[len] = '\0';
            break;
        }
    }

    if (out_group && group_cap > 0u) {
        snprintf(out_group, group_cap, "%s", stem);
    }
    return angle;
}

static uint8_t pose_angle_sort_rank(uint8_t angle)
{
    /* 固定顺序：正面 -> 斜侧 -> 侧面 -> 俯视 -> 仰视 -> 背面 -> 单视角 */
    switch (angle) {
        case ZVP_POSE_ANGLE_FRONT: return 0u;
        case ZVP_POSE_ANGLE_DIAG:  return 1u;
        case ZVP_POSE_ANGLE_SIDE:  return 2u;
        case ZVP_POSE_ANGLE_HIGH:  return 3u;
        case ZVP_POSE_ANGLE_LOW:   return 4u;
        case ZVP_POSE_ANGLE_BACK:  return 5u;
        default:                   return 6u;
    }
}

static int pose_item_cmp(const zvp_pose_item_t *a, const zvp_pose_item_t *b)
{
    int gc = pose_str_cmp_ci(a->group_name, b->group_name);
    if (gc != 0) return gc;
    uint8_t ra = pose_angle_sort_rank(a->angle);
    uint8_t rb = pose_angle_sort_rank(b->angle);
    if (ra != rb) return (int)ra - (int)rb;
    return pose_str_cmp_ci(a->name, b->name);
}

/* 将同一套姿势的不同角度聚拢，组内按 正面->斜侧->侧面->俯视->仰视 排序并填写 group_id / angle_pos */
static void pose_build_groups(zvp_pose_ctx_t *ctx)
{
    if (!ctx) return;
    ctx->group_count = 0u;
    if (ctx->item_count == 0u) return;

    for (uint16_t i = 0u; i < ctx->item_count; ++i) {
        uint8_t parsed_ang = zvp_pose_parse_name_angle(ctx->items[i].name,
                                                       ctx->items[i].group_name,
                                                       sizeof(ctx->items[i].group_name));
        if (ctx->items[i].angle == (uint8_t)ZVP_POSE_ANGLE_NONE ||
            ctx->items[i].angle >= (uint8_t)ZVP_POSE_ANGLE_COUNT) {
            ctx->items[i].angle = parsed_ang;
        }
    }

    /* 原位稳定插入排序（最多 255 项，零堆分配） */
    for (uint16_t i = 1u; i < ctx->item_count; ++i) {
        zvp_pose_item_t key = ctx->items[i];
        int j = (int)i - 1;
        while (j >= 0 && pose_item_cmp(&ctx->items[j], &key) > 0) {
            ctx->items[j + 1] = ctx->items[j];
            j--;
        }
        ctx->items[j + 1] = key;
    }

    uint16_t g_start = 0u;
    uint16_t gid = 0u;
    while (g_start < ctx->item_count) {
        uint16_t g_end = g_start + 1u;
        while (g_end < ctx->item_count &&
               pose_str_eq_ci(ctx->items[g_start].group_name, ctx->items[g_end].group_name)) {
            g_end++;
        }
        uint32_t span = (uint32_t)g_end - (uint32_t)g_start;
        uint8_t total = (span > 255u) ? 255u : (uint8_t)span;
        for (uint16_t k = g_start; k < g_end; ++k) {
            ctx->items[k].group_id = (uint8_t)(gid & 0xFFu);
            ctx->items[k].angle_pos = (uint8_t)(k - g_start);
            ctx->items[k].angle_total = total;
        }
        gid++;
        g_start = g_end;
    }
    ctx->group_count = gid;
}

static bool pose_item_matches_cat(const zvp_pose_item_t *it, uint8_t filter_cat)
{
    if (!it) return false;
    if (filter_cat == 0xFFu) return true;
    return it->category == filter_cat;
}

static void pose_snap_idx_to_filter(zvp_pose_ctx_t *ctx)
{
    if (!ctx || ctx->item_count == 0u) return;
    if (ctx->cfg.sel_idx >= ctx->item_count) {
        ctx->cfg.sel_idx = 0u;
    }
    if (ctx->filter_cat == 0xFFu) return;
    if (pose_item_matches_cat(&ctx->items[ctx->cfg.sel_idx], ctx->filter_cat)) return;
    for (uint16_t i = 0u; i < ctx->item_count; ++i) {
        if (pose_item_matches_cat(&ctx->items[i], ctx->filter_cat)) {
            ctx->cfg.sel_idx = (uint8_t)i;
            return;
        }
    }
    ctx->filter_cat = 0xFFu;
}

static int pose_parse_items_from_hdr_and_idx(zvp_pose_ctx_t *ctx,
                                             const uint8_t *hdr_and_idx,
                                             size_t avail_len,
                                             uint32_t total_file_len)
{
    uint32_t cnt = 0u;
    int hrc = zvp_pose_parse_bundle_header(hdr_and_idx, avail_len, &cnt);
    if (hrc != 0) return hrc;

    size_t tbl_end = sizeof(zvp_pose_bundle_header_t) + cnt * sizeof(zvp_pose_bundle_entry_t);
    if (avail_len < tbl_end) return -EINVAL;

    ctx->item_count = 0u;
    for (uint32_t i = 0u; i < cnt && i < ZVP_POSE_MAX_ITEMS; ++i) {
        const uint8_t *ep = hdr_and_idx + sizeof(zvp_pose_bundle_header_t) +
                            i * sizeof(zvp_pose_bundle_entry_t);
        uint32_t d_off = read_le32(ep + 36u);
        uint32_t d_len = read_le32(ep + 40u);
        uint32_t d_crc = read_le32(ep + 44u);
        if (d_len == 0u || d_off < tbl_end || (uint64_t)d_off + d_len > total_file_len) {
            return -EINVAL;
        }
        zvp_pose_item_t *dst = &ctx->items[ctx->item_count++];
        memset(dst, 0, sizeof(*dst));
        memcpy(dst->name, ep, ZVP_POSE_NAME_LEN - 1u);
        dst->name[ZVP_POSE_NAME_LEN - 1u] = '\0';
        dst->category = (ep[32] < ZVP_POSE_CAT_COUNT) ? ep[32] : (uint8_t)ZVP_POSE_CAT_CUSTOM;
        dst->flags = ep[33];
        dst->angle = (ep[34] < ZVP_POSE_ANGLE_COUNT) ? ep[34] : (uint8_t)ZVP_POSE_ANGLE_NONE;
        dst->img_fmt = (uint8_t)ZVP_POSE_FMT_RLE;
        dst->data_offset = d_off;
        dst->data_len = d_len;
        dst->data_crc32 = d_crc;
    }
    pose_build_groups(ctx);
    return 0;
}

static int pose_decode_active_mask(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->mask_buf || ctx->item_count == 0u) return -EINVAL;
    uint16_t idx = ctx->cfg.sel_idx;
    if (idx >= ctx->item_count) {
        idx = 0u;
        ctx->cfg.sel_idx = 0u;
    }
    if (ctx->mask_valid &&
        ctx->loaded_source_idx == (int16_t)ctx->active_source &&
        ctx->loaded_item_idx == (int16_t)idx) {
        return 0;
    }

    zvp_pose_item_t *it = &ctx->items[idx];
    int rc = 0;

    if (it->img_fmt == (uint8_t)ZVP_POSE_FMT_PNG || it->img_fmt == (uint8_t)ZVP_POSE_FMT_JPG) {
        const char *ipath = (it->sd_img_idx < ctx->sd_img_count) ? ctx->sd_imgs[it->sd_img_idx].path : NULL;
        if (!ctx->ops.read_sd_range || !ipath || !ipath[0]) {
            ctx->last_err = ZVP_POSE_ERR_IO;
            return -EIO;
        }
        uint8_t *ibuf = (uint8_t *)pose_alloc(ctx, ZVP_POSE_MAX_IMG_BYTES + 1u);
        if (!ibuf) {
            ctx->last_err = ZVP_POSE_ERR_OOM;
            return -ENOMEM;
        }
        size_t got = 0u;
        rc = ctx->ops.read_sd_range(ipath, 0u, ibuf, ZVP_POSE_MAX_IMG_BYTES + 1u, &got);
        if (rc != 0 || got == 0u || got > ZVP_POSE_MAX_IMG_BYTES) {
            pose_free(ctx, ibuf);
            ctx->last_err = (got > ZVP_POSE_MAX_IMG_BYTES) ? ZVP_POSE_ERR_BAD_FORMAT : ZVP_POSE_ERR_IO;
            return (rc != 0) ? rc : -EFBIG;
        }
        uint8_t det_flags = 0u;
        if (it->img_fmt == (uint8_t)ZVP_POSE_FMT_PNG) {
            rc = pose_decode_png_to_mask(ibuf, got, ctx->mask_buf, &det_flags);
        } else {
            rc = pose_decode_jpg_to_mask(ibuf, got, ctx->mask_buf, &det_flags);
        }
        pose_free(ctx, ibuf);
        if (rc != 0) {
            ctx->last_err = (rc == -ENOMEM) ? ZVP_POSE_ERR_OOM : ZVP_POSE_ERR_BAD_FORMAT;
            return rc;
        }
        it->flags = det_flags;
    } else if (ctx->mem_bundle && ctx->mem_bundle_len >= it->data_offset + it->data_len) {
        const uint8_t *payload = ctx->mem_bundle + it->data_offset;
        if (zvp_pose_crc32(payload, it->data_len) != it->data_crc32) {
            ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
            return -EILSEQ;
        }
        rc = zvp_pose_rle_decode(payload, it->data_len, ctx->mask_buf, ZVP_POSE_MASK_BYTES);
        if (rc != 0) {
            ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
            return rc;
        }
    } else {
        if (ctx->active_source >= ctx->source_count || !ctx->ops.read_sd_range) {
            ctx->last_err = ZVP_POSE_ERR_IO;
            return -EIO;
        }
        const zvp_pose_source_t *src = &ctx->sources[ctx->active_source];
        if (it->data_len > ZVP_POSE_MAX_BUNDLE_BYTES) {
            ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
            return -EFBIG;
        }
        /* 若 .zppose 整包 <= 512 KiB，开启期间整包常驻 RAM，切姿势/切角度零 SD 卡 I/O */
        if (!ctx->bundle_cache || ctx->bundle_cache_source_idx != (int16_t)ctx->active_source) {
            pose_release_bundle_cache(ctx);
            uint64_t max_end = 0u;
            for (uint16_t i = 0u; i < ctx->item_count; ++i) {
                uint64_t end = (uint64_t)ctx->items[i].data_offset + (uint64_t)ctx->items[i].data_len;
                if (end > max_end) max_end = end;
            }
            if (max_end > 0u && max_end <= ZVP_POSE_MAX_BUNDLE_CACHE_BYTES) {
                uint8_t *cbuf = (uint8_t *)pose_alloc(ctx, (size_t)max_end);
                if (cbuf) {
                    size_t cgot = 0u;
                    int crc_rc = ctx->ops.read_sd_range(src->path, 0u, cbuf, (size_t)max_end, &cgot);
                    if (crc_rc == 0 && cgot == (size_t)max_end) {
                        ctx->bundle_cache = cbuf;
                        ctx->bundle_cache_len = cgot;
                        ctx->bundle_cache_source_idx = (int16_t)ctx->active_source;
                    } else {
                        pose_free(ctx, cbuf);
                    }
                }
            }
        }
        if (ctx->bundle_cache &&
            ctx->bundle_cache_source_idx == (int16_t)ctx->active_source &&
            (uint64_t)it->data_offset + (uint64_t)it->data_len <= ctx->bundle_cache_len) {
            const uint8_t *payload = ctx->bundle_cache + it->data_offset;
            if (zvp_pose_crc32(payload, it->data_len) != it->data_crc32) {
                ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
                return -EILSEQ;
            }
            rc = zvp_pose_rle_decode(payload, it->data_len, ctx->mask_buf, ZVP_POSE_MASK_BYTES);
            if (rc != 0) {
                ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
                return rc;
            }
        } else {
            uint8_t *pbuf = (uint8_t *)pose_alloc(ctx, it->data_len);
            if (!pbuf) {
                ctx->last_err = ZVP_POSE_ERR_OOM;
                return -ENOMEM;
            }
            size_t got = 0u;
            rc = ctx->ops.read_sd_range(src->path, it->data_offset, pbuf, it->data_len, &got);
            if (rc != 0 || got != it->data_len) {
                pose_free(ctx, pbuf);
                ctx->last_err = ZVP_POSE_ERR_IO;
                return (rc != 0) ? rc : -EIO;
            }
            if (zvp_pose_crc32(pbuf, it->data_len) != it->data_crc32) {
                pose_free(ctx, pbuf);
                ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
                return -EILSEQ;
            }
            rc = zvp_pose_rle_decode(pbuf, it->data_len, ctx->mask_buf, ZVP_POSE_MASK_BYTES);
            pose_free(ctx, pbuf);
            if (rc != 0) {
                ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
                return rc;
            }
        }
    }

    ctx->mask_valid = true;
    ctx->loaded_source_idx = (int16_t)ctx->active_source;
    ctx->loaded_item_idx = (int16_t)idx;
    ctx->last_err = ZVP_POSE_ERR_NONE;
    return 0;
}

static int pose_refresh_render(zvp_pose_ctx_t *ctx, bool force_decode)
{
    if (!ctx || !ctx->enabled || !ctx->argb_buf || !ctx->mask_buf) return 0;
    if (force_decode) {
        ctx->mask_valid = false;
    }
    int rc = pose_decode_active_mask(ctx);
    if (rc != 0) {
        return rc;
    }
    uint8_t item_flags = (ctx->cfg.sel_idx < ctx->item_count)
                             ? ctx->items[ctx->cfg.sel_idx].flags
                             : 0u;
    zvp_pose_config_t rcfg = ctx->cfg;
    rcfg.portrait = zvp_pose_effective_rotation(ctx->cfg.rot_mode,
                                                ctx->gravity_exif,
                                                item_flags,
                                                ctx->cfg.portrait);
    zvp_pose_render_argb_ex(ctx->mask_buf, &rcfg, item_flags, ctx->argb_buf);
    ctx->render_generation++;
    return 0;
}

/* ============================================================================
 * 9. 公共控制 API（纯 SD 卡模式：/ZVP/POSES/ .zppose / .PNG / .JPG）
 * ========================================================================== */
int zvp_pose_load_bundle_bytes(zvp_pose_ctx_t *ctx, const char *label,
                               const uint8_t *data, size_t len)
{
    if (!ctx || !data || len == 0u) return -EINVAL;
    int rc = pose_parse_items_from_hdr_and_idx(ctx, data, len, (uint32_t)len);
    if (rc != 0) {
        ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
        return rc;
    }
    memset(ctx->sources, 0, sizeof(ctx->sources));
    pose_release_bundle_cache(ctx);
    ctx->source_count = 1u;
    ctx->sources[0].kind = ZVP_POSE_SRC_BUNDLE;
    snprintf(ctx->sources[0].label, sizeof(ctx->sources[0].label), "%s",
             (label && label[0]) ? label : "Bundle");
    ctx->sources[0].item_count = ctx->item_count;
    ctx->active_source = 0u;
    ctx->mem_bundle = data;
    ctx->mem_bundle_len = len;
    ctx->mask_valid = false;
    ctx->filter_cat = 0xFFu;
    ctx->last_err = ZVP_POSE_ERR_NONE;
    pose_snap_idx_to_filter(ctx);
    if (ctx->enabled) {
        return pose_refresh_render(ctx, true);
    }
    return 0;
}

int zvp_pose_init(zvp_pose_ctx_t *ctx, const zvp_pose_platform_ops_t *ops)
{
    if (!ctx) return -EINVAL;
    memset(ctx, 0, sizeof(*ctx));
    zvp_pose_default_config(&ctx->cfg);
    if (ops) {
        ctx->ops = *ops;
    }
    ctx->filter_cat = 0xFFu;
    ctx->loaded_source_idx = -1;
    ctx->loaded_item_idx = -1;
    ctx->bundle_cache_source_idx = -1;
    ctx->gravity_exif = 1u;
    ctx->gravity_cand_exif = 0u;
    ctx->gravity_cand_since_ms = 0u;
    ctx->last_ori_poll_ms = 0u;
    ctx->param_faded = false;
    ctx->param_fade_until_ms = 0u;
    ctx->toast_visible = false;
    ctx->toast_until_ms = 0u;
    ctx->initialized = true;
    pose_set_status(ctx, "ready (sd)");
    return 0;
}

void zvp_pose_shutdown(zvp_pose_ctx_t *ctx)
{
    if (!ctx) return;
    ctx->enabled = false;
    pose_release_buffers(ctx);
    ctx->initialized = false;
}

void zvp_pose_on_power_quiesce(zvp_pose_ctx_t *ctx)
{
    if (!ctx) return;
    if (ctx->enabled) {
        pose_log(ctx, "[pose] power quiesce -> disable & free buffers");
    }
    ctx->enabled = false;
    pose_release_buffers(ctx);
}

int zvp_pose_reset_factory(zvp_pose_ctx_t *ctx)
{
    if (!ctx) return -EINVAL;
    ctx->enabled = false;
    pose_release_buffers(ctx);
    zvp_pose_default_config(&ctx->cfg);
    ctx->filter_cat = 0xFFu;
    memset(ctx->sources, 0, sizeof(ctx->sources));
    ctx->source_count = 0u;
    ctx->active_source = 0u;
    ctx->item_count = 0u;
    ctx->group_count = 0u;
    ctx->sd_img_count = 0u;
    ctx->mem_bundle = NULL;
    ctx->mem_bundle_len = 0u;
    pose_release_bundle_cache(ctx);
    ctx->sd_scanned = false;
    ctx->gravity_exif = 1u;
    ctx->gravity_cand_exif = 0u;
    ctx->gravity_cand_since_ms = 0u;
    ctx->last_ori_poll_ms = 0u;
    ctx->param_faded = false;
    ctx->param_fade_until_ms = 0u;
    ctx->toast_visible = false;
    ctx->toast_until_ms = 0u;
    ctx->last_err = ZVP_POSE_ERR_NONE;
    pose_set_status(ctx, "reset");
    return 0;
}

void zvp_pose_set_config(zvp_pose_ctx_t *ctx, const zvp_pose_config_t *cfg)
{
    if (!ctx || !cfg) return;
    ctx->cfg = *cfg;
    zvp_pose_sanitize_config(&ctx->cfg);
    pose_snap_idx_to_filter(ctx);
    if (ctx->enabled) {
        (void)pose_refresh_render(ctx, false);
    }
}

bool zvp_pose_is_active(const zvp_pose_ctx_t *ctx)
{
    return ctx && ctx->initialized && ctx->enabled && ctx->argb_buf != NULL;
}

int zvp_pose_set_enabled(zvp_pose_ctx_t *ctx, bool enable)
{
    if (!ctx || !ctx->initialized) return -EINVAL;

    if (!enable) {
        if (ctx->enabled || ctx->argb_buf || ctx->mask_buf) {
            ctx->enabled = false;
            ctx->param_faded = false;
            ctx->param_fade_until_ms = 0u;
            ctx->toast_visible = false;
            ctx->toast_until_ms = 0u;
            ctx->gravity_cand_exif = 0u;
            pose_release_buffers(ctx);
            pose_set_status(ctx, "off");
            pose_log(ctx, "[pose] disabled -> buffers freed");
        }
        ctx->last_err = ZVP_POSE_ERR_NONE;
        return 0;
    }

    if (ctx->enabled && ctx->argb_buf && ctx->mask_buf) {
        return 0;
    }

    /* 严禁与双重曝光鬼影同时持有两份全屏 1.23 MB 图像缓冲 */
    if (ctx->ops.is_dexp_active && ctx->ops.is_dexp_active()) {
        ctx->last_err = ZVP_POSE_ERR_DEXP_ACTIVE;
        pose_set_status(ctx, "blocked: dexp active");
        pose_log(ctx, "[pose] enable refused: double exposure active");
        return -EBUSY;
    }

    /* 纯 SD 模式：尚未扫描或空列表时先扫一次 /ZVP/POSES/ */
    if (ctx->item_count == 0u && ctx->ops.scan_sd_poses) {
        (void)zvp_pose_scan_sd(ctx);
    }
    if (ctx->item_count == 0u) {
        ctx->last_err = ZVP_POSE_ERR_EMPTY;
        pose_set_status(ctx, "empty: /ZVP/POSES");
        return -ENOENT;
    }

    if (!ctx->mask_buf) {
        ctx->mask_buf = (uint8_t *)pose_alloc(ctx, ZVP_POSE_MASK_BYTES);
        if (!ctx->mask_buf) {
            pose_release_buffers(ctx);
            ctx->last_err = ZVP_POSE_ERR_OOM;
            return -ENOMEM;
        }
    }
    if (!ctx->argb_buf) {
        ctx->argb_buf = (uint32_t *)pose_alloc(ctx, ZVP_POSE_ARGB_BYTES);
        if (!ctx->argb_buf) {
            pose_release_buffers(ctx);
            ctx->last_err = ZVP_POSE_ERR_OOM;
            return -ENOMEM;
        }
    }

    ctx->enabled = true;
    ctx->param_faded = false;
    ctx->param_fade_until_ms = 0u;
    ctx->gravity_cand_exif = 0u;
    ctx->last_ori_poll_ms = 0u;
    /* 激活瞬间若处于自动旋转模式，立刻读一次当前机身姿态，避免首帧反向闪烁 */
    if (ctx->cfg.rot_mode == (uint8_t)ZVP_POSE_ROT_AUTO && ctx->ops.read_orientation_exif) {
        uint8_t exif = ctx->ops.read_orientation_exif();
        if (exif == 1u || exif == 6u || exif == 8u) {
            ctx->gravity_exif = exif;
        }
    }
    int rc = pose_refresh_render(ctx, true);
    if (rc != 0) {
        ctx->enabled = false;
        pose_release_buffers(ctx);
        return rc;
    }
    pose_set_status(ctx, "active");
    pose_log(ctx, "[pose] enabled (75KiB mask + 1.23MB argb)");
    return 0;
}

int zvp_pose_scan_sd(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    ctx->sd_scanned = true;

    char prev_path[ZVP_POSE_PATH_LEN];
    prev_path[0] = '\0';
    zvp_pose_source_kind_t prev_kind = ZVP_POSE_SRC_BUNDLE;
    bool had_prev = (ctx->source_count > 0u && ctx->active_source < ctx->source_count);
    if (had_prev) {
        prev_kind = ctx->sources[ctx->active_source].kind;
        snprintf(prev_path, sizeof(prev_path), "%s", ctx->sources[ctx->active_source].path);
    }

    if (!ctx->ops.scan_sd_poses) {
        return 0;
    }

    memset(ctx->sources, 0, sizeof(ctx->sources));
    ctx->source_count = 0u;
    ctx->active_source = 0u;
    ctx->sd_img_count = 0u;
    ctx->mem_bundle = NULL;
    ctx->mem_bundle_len = 0u;
    pose_release_bundle_cache(ctx);

    uint32_t cap = ZVP_POSE_MAX_SD_BUNDLES + ZVP_POSE_MAX_SD_IMAGES;
    zvp_pose_sd_item_t *found = (zvp_pose_sd_item_t *)calloc(cap, sizeof(*found));
    if (!found) return -ENOMEM;

    uint32_t cnt = 0u;
    int rc = ctx->ops.scan_sd_poses(found, cap, &cnt);
    if (rc == 0) {
        for (uint32_t i = 0u; i < cnt; ++i) {
            if (found[i].img_fmt == (uint8_t)ZVP_POSE_FMT_RLE) {
                if (ctx->source_count < ZVP_POSE_MAX_SD_BUNDLES) {
                    zvp_pose_source_t *s = &ctx->sources[ctx->source_count++];
                    memset(s, 0, sizeof(*s));
                    s->kind = ZVP_POSE_SRC_BUNDLE;
                    snprintf(s->label, sizeof(s->label), "%s", found[i].name);
                    snprintf(s->path, sizeof(s->path), "%s", found[i].path);
                }
            } else if (ctx->sd_img_count < ZVP_POSE_MAX_SD_IMAGES) {
                ctx->sd_imgs[ctx->sd_img_count++] = found[i];
            }
        }
        /* .zppose 姿势包按文件名字典序稳定排序，再附加散放图片目录 */
        for (uint8_t i = 1u; i < ctx->source_count; ++i) {
            zvp_pose_source_t key = ctx->sources[i];
            int j = (int)i - 1;
            while (j >= 0 && pose_str_cmp_ci(ctx->sources[j].label, key.label) > 0) {
                ctx->sources[j + 1] = ctx->sources[j];
                j--;
            }
            ctx->sources[j + 1] = key;
        }
        if (ctx->sd_img_count > 0u && ctx->source_count < ZVP_POSE_MAX_SD_SOURCES) {
            zvp_pose_source_t *s = &ctx->sources[ctx->source_count++];
            memset(s, 0, sizeof(*s));
            s->kind = ZVP_POSE_SRC_IMG_DIR;
            snprintf(s->label, sizeof(s->label), "SD Images");
            snprintf(s->path, sizeof(s->path), "%s", ctx->sd_imgs[0].path);
            s->item_count = ctx->sd_img_count;
        }
    }
    free(found);

    if (ctx->source_count == 0u) {
        ctx->item_count = 0u;
        ctx->group_count = 0u;
        ctx->mask_valid = false;
        ctx->last_err = ZVP_POSE_ERR_EMPTY;
        if (ctx->enabled) {
            ctx->enabled = false;
            pose_release_buffers(ctx);
        }
        return rc;
    }

    uint8_t target_src = 0u;
    if (had_prev) {
        if (prev_kind == ZVP_POSE_SRC_IMG_DIR) {
            for (uint8_t i = 0u; i < ctx->source_count; ++i) {
                if (ctx->sources[i].kind == ZVP_POSE_SRC_IMG_DIR) {
                    target_src = i;
                    break;
                }
            }
        } else if (prev_path[0]) {
            for (uint8_t i = 0u; i < ctx->source_count; ++i) {
                if (ctx->sources[i].kind == ZVP_POSE_SRC_BUNDLE &&
                    strcmp(ctx->sources[i].path, prev_path) == 0) {
                    target_src = i;
                    break;
                }
            }
        }
    }

    /* 优先加载目标来源，若失败则依次尝试其余可用来源 */
    int sel_rc = zvp_pose_select_source(ctx, target_src);
    if (sel_rc != 0) {
        for (uint8_t i = 0u; i < ctx->source_count; ++i) {
            if (i == target_src) continue;
            if (zvp_pose_select_source(ctx, i) == 0) {
                sel_rc = 0;
                break;
            }
        }
    }
    if (sel_rc != 0) {
        ctx->item_count = 0u;
    }
    return rc;
}

int zvp_pose_select_source(zvp_pose_ctx_t *ctx, uint8_t source_idx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    if (ctx->source_count == 0u) {
        ctx->item_count = 0u;
        ctx->last_err = ZVP_POSE_ERR_EMPTY;
        return -ENOENT;
    }
    if (source_idx >= ctx->source_count) source_idx = 0u;

    const zvp_pose_source_t *src = &ctx->sources[source_idx];

    if (src->kind == ZVP_POSE_SRC_IMG_DIR) {
        if (ctx->sd_img_count == 0u) {
            ctx->last_err = ZVP_POSE_ERR_EMPTY;
            return -ENOENT;
        }
        pose_release_bundle_cache(ctx);
        ctx->mem_bundle = NULL;
        ctx->mem_bundle_len = 0u;
        ctx->active_source = source_idx;
        ctx->item_count = ctx->sd_img_count;
        for (uint16_t i = 0u; i < ctx->sd_img_count && i < ZVP_POSE_MAX_ITEMS; ++i) {
            zvp_pose_item_t *dst = &ctx->items[i];
            memset(dst, 0, sizeof(*dst));
            snprintf(dst->name, sizeof(dst->name), "%s", ctx->sd_imgs[i].name);
            dst->category = pose_infer_cat_from_name(ctx->sd_imgs[i].name);
            dst->img_fmt = ctx->sd_imgs[i].img_fmt;
            dst->sd_img_idx = (uint8_t)i;
        }
        pose_build_groups(ctx);
        ctx->filter_cat = 0xFFu;
        if (ctx->cfg.sel_idx >= ctx->item_count) ctx->cfg.sel_idx = 0u;
        ctx->mask_valid = false;
        ctx->last_err = ZVP_POSE_ERR_NONE;
        return ctx->enabled ? pose_refresh_render(ctx, true) : 0;
    }

    /* ZVP_POSE_SRC_BUNDLE: 通过 read_sd_range 按需读包头+索引表 (<= 6176B)，不占用 2 MiB 内存 */
    if (!ctx->ops.read_sd_range) return -EIO;
    size_t hdr_idx_cap = sizeof(zvp_pose_bundle_header_t) +
                         ZVP_POSE_MAX_ITEMS * sizeof(zvp_pose_bundle_entry_t);
    uint8_t *hbuf = (uint8_t *)pose_alloc(ctx, hdr_idx_cap);
    if (!hbuf) return -ENOMEM;

    size_t got = 0u;
    int rc = ctx->ops.read_sd_range(src->path, 0u, hbuf, hdr_idx_cap, &got);
    if (rc != 0 || got < sizeof(zvp_pose_bundle_header_t)) {
        pose_free(ctx, hbuf);
        ctx->last_err = ZVP_POSE_ERR_IO;
        return (rc != 0) ? rc : -EIO;
    }

    rc = pose_parse_items_from_hdr_and_idx(ctx, hbuf, got, ZVP_POSE_MAX_BUNDLE_BYTES);
    pose_free(ctx, hbuf);
    if (rc != 0) {
        ctx->last_err = ZVP_POSE_ERR_BAD_FORMAT;
        return rc;
    }
    pose_release_bundle_cache(ctx);
    ctx->mem_bundle = NULL;
    ctx->mem_bundle_len = 0u;
    ctx->active_source = source_idx;
    ctx->sources[source_idx].item_count = ctx->item_count;
    ctx->filter_cat = 0xFFu;
    if (ctx->cfg.sel_idx >= ctx->item_count) ctx->cfg.sel_idx = 0u;
    ctx->mask_valid = false;
    ctx->last_err = ZVP_POSE_ERR_NONE;
    return ctx->enabled ? pose_refresh_render(ctx, true) : 0;
}

int zvp_pose_cycle_source(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    if (!ctx->sd_scanned || ctx->source_count <= 1u) {
        (void)zvp_pose_scan_sd(ctx);
    }
    if (ctx->source_count == 0u) {
        return -ENOENT;
    }
    if (ctx->source_count == 1u) {
        return zvp_pose_select_source(ctx, 0u);
    }
    int n = (int)ctx->source_count;
    int cur = (ctx->active_source < ctx->source_count) ? (int)ctx->active_source : 0;
    int step = (delta >= 0) ? 1 : -1;
    for (int tries = 1; tries <= n; ++tries) {
        int next = (cur + step * tries) % n;
        if (next < 0) next += n;
        ctx->cfg.sel_idx = 0u;
        if (zvp_pose_select_source(ctx, (uint8_t)next) == 0) {
            return 0;
        }
    }
    return -EIO;
}

int zvp_pose_select_index(zvp_pose_ctx_t *ctx, uint16_t idx)
{
    if (!ctx || !ctx->initialized || ctx->item_count == 0u) return -EINVAL;
    if (idx >= ctx->item_count) idx = 0u;
    ctx->cfg.sel_idx = (uint8_t)idx;
    if (ctx->enabled) {
        return pose_refresh_render(ctx, true);
    }
    return 0;
}

int zvp_pose_cycle_item(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized || ctx->item_count == 0u) return -EINVAL;
    if (ctx->item_count == 1u) return 0;
    int n = (int)ctx->item_count;
    int cur = (ctx->cfg.sel_idx < ctx->item_count) ? (int)ctx->cfg.sel_idx : 0;
    int dir = (delta >= 0) ? 1 : -1;
    int steps = (delta >= 0) ? delta : -delta;
    if (steps == 0) return 0;
    if (steps > n) steps = ((steps - 1) % n) + 1;
    int target = cur;
    for (int s = 0; s < steps; ++s) {
        for (int tries = 1; tries <= n; ++tries) {
            int cand = (target + dir * tries) % n;
            if (cand < 0) cand += n;
            if (pose_item_matches_cat(&ctx->items[cand], ctx->filter_cat)) {
                target = cand;
                break;
            }
        }
    }
    if (target == cur) return 0;
    return zvp_pose_select_index(ctx, (uint16_t)target);
}

static uint16_t pose_pick_item_in_group(const zvp_pose_ctx_t *ctx, uint16_t gid, uint8_t prefer_angle)
{
    uint16_t first_idx = ctx->item_count;
    for (uint16_t i = 0u; i < ctx->item_count; ++i) {
        if (ctx->items[i].group_id != gid) continue;
        if (first_idx == ctx->item_count) first_idx = i;
        if (prefer_angle != (uint8_t)ZVP_POSE_ANGLE_NONE &&
            ctx->items[i].angle == prefer_angle) {
            return i;
        }
    }
    return first_idx;
}

static bool pose_group_matches_cat(const zvp_pose_ctx_t *ctx, uint16_t gid, uint8_t filter_cat)
{
    for (uint16_t i = 0u; i < ctx->item_count; ++i) {
        if (ctx->items[i].group_id == gid) {
            return pose_item_matches_cat(&ctx->items[i], filter_cat);
        }
    }
    return false;
}

int zvp_pose_cycle_pose(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized || ctx->item_count == 0u) return -EINVAL;
    uint16_t cur_idx = (ctx->cfg.sel_idx < ctx->item_count) ? ctx->cfg.sel_idx : 0u;
    uint16_t cur_gid = ctx->items[cur_idx].group_id;
    uint8_t prefer_ang = ctx->items[cur_idx].angle;
    int ng = (int)ctx->group_count;
    if (ng <= 1) {
        return 0;
    }

    int dir = (delta >= 0) ? 1 : -1;
    for (int step = 1; step <= ng; ++step) {
        int cand_g = ((int)cur_gid + dir * step) % ng;
        if (cand_g < 0) cand_g += ng;
        if (!pose_group_matches_cat(ctx, (uint16_t)cand_g, ctx->filter_cat)) continue;
        uint16_t target_idx = pose_pick_item_in_group(ctx, (uint16_t)cand_g, prefer_ang);
        if (target_idx < ctx->item_count) {
            return zvp_pose_select_index(ctx, target_idx);
        }
    }
    return 0;
}

int zvp_pose_cycle_angle(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized || ctx->item_count == 0u) return -EINVAL;
    uint16_t cur_idx = (ctx->cfg.sel_idx < ctx->item_count) ? ctx->cfg.sel_idx : 0u;
    const zvp_pose_item_t *it = &ctx->items[cur_idx];
    if (it->angle_total <= 1u) {
        return 0;
    }
    uint16_t g_start = cur_idx - (uint16_t)it->angle_pos;
    int total = (int)it->angle_total;
    int dir = (delta >= 0) ? 1 : -1;
    int next_pos = ((int)it->angle_pos + dir) % total;
    if (next_pos < 0) next_pos += total;
    uint16_t target_idx = (uint16_t)(g_start + (uint16_t)next_pos);
    if (target_idx >= ctx->item_count) target_idx = g_start;
    return zvp_pose_select_index(ctx, target_idx);
}

void zvp_pose_get_group_progress(const zvp_pose_ctx_t *ctx,
                                 uint16_t *out_group_pos, uint16_t *out_group_total,
                                 uint8_t *out_angle_pos, uint8_t *out_angle_total)
{
    if (out_group_pos)   *out_group_pos   = 0u;
    if (out_group_total) *out_group_total = 0u;
    if (out_angle_pos)   *out_angle_pos   = 0u;
    if (out_angle_total) *out_angle_total = 0u;
    if (!ctx || ctx->item_count == 0u) return;

    uint16_t idx = (ctx->cfg.sel_idx < ctx->item_count) ? ctx->cfg.sel_idx : 0u;
    const zvp_pose_item_t *cur = &ctx->items[idx];
    uint16_t g_total = 0u;
    uint16_t g_pos = 0u;
    for (uint16_t g = 0u; g < ctx->group_count; ++g) {
        if (!pose_group_matches_cat(ctx, g, ctx->filter_cat)) continue;
        g_total++;
        if (g == cur->group_id) g_pos = g_total;
    }
    if (g_pos == 0u && g_total > 0u) g_pos = 1u;
    if (out_group_pos)   *out_group_pos   = g_pos;
    if (out_group_total) *out_group_total = g_total;
    if (out_angle_pos)   *out_angle_pos   = (uint8_t)(cur->angle_pos + 1u);
    if (out_angle_total) *out_angle_total = (cur->angle_total > 0u) ? cur->angle_total : 1u;
}

uint16_t zvp_pose_collect_group_heads(const zvp_pose_ctx_t *ctx,
                                      uint16_t *out_indices, uint16_t max_count)
{
    if (!ctx || !out_indices || max_count == 0u || ctx->item_count == 0u) return 0u;
    uint16_t n = 0u;
    for (uint16_t g = 0u; g < ctx->group_count && n < max_count; ++g) {
        if (!pose_group_matches_cat(ctx, g, ctx->filter_cat)) continue;
        for (uint16_t i = 0u; i < ctx->item_count; ++i) {
            if (ctx->items[i].group_id == g) {
                out_indices[n++] = i;
                break;
            }
        }
    }
    return n;
}

uint16_t zvp_pose_collect_cur_angles(const zvp_pose_ctx_t *ctx,
                                     uint16_t *out_indices, uint16_t max_count)
{
    if (!ctx || !out_indices || max_count == 0u || ctx->item_count == 0u) return 0u;
    uint16_t idx = (ctx->cfg.sel_idx < ctx->item_count) ? ctx->cfg.sel_idx : 0u;
    uint8_t cur_gid = ctx->items[idx].group_id;
    uint16_t n = 0u;
    for (uint16_t i = 0u; i < ctx->item_count && n < max_count; ++i) {
        if (ctx->items[i].group_id == cur_gid) {
            out_indices[n++] = i;
        }
    }
    return n;
}

int zvp_pose_render_item_thumb(zvp_pose_ctx_t *ctx,
                               uint16_t item_idx,
                               uint32_t *out_argb_120x90)
{
    if (!ctx || !ctx->initialized || !out_argb_120x90 || item_idx >= ctx->item_count) {
        return -EINVAL;
    }
    const zvp_pose_item_t *it = &ctx->items[item_idx];
    if (it->img_fmt != (uint8_t)ZVP_POSE_FMT_RLE) {
        /* 散放 PNG/JPG 不在弹窗网格连解，由 UI 自动降级为文字卡片 */
        return -ENOTSUP;
    }

    uint8_t *tmp_mask = (uint8_t *)pose_alloc(ctx, ZVP_POSE_MASK_BYTES);
    if (!tmp_mask) return -ENOMEM;

    int rc = 0;
    if (ctx->mem_bundle && ctx->mem_bundle_len >= (size_t)it->data_offset + it->data_len) {
        const uint8_t *payload = ctx->mem_bundle + it->data_offset;
        if (zvp_pose_crc32(payload, it->data_len) != it->data_crc32) {
            rc = -EILSEQ;
        } else {
            rc = zvp_pose_rle_decode(payload, it->data_len, tmp_mask, ZVP_POSE_MASK_BYTES);
        }
    } else {
        if (ctx->active_source >= ctx->source_count || !ctx->ops.read_sd_range) {
            pose_free(ctx, tmp_mask);
            return -EIO;
        }
        const zvp_pose_source_t *src = &ctx->sources[ctx->active_source];
        /* 若尚未载入整包 RAM 缓存且整包 <= 512 KiB，先一次性读入供整页 6 格共享 */
        if (!ctx->bundle_cache || ctx->bundle_cache_source_idx != (int16_t)ctx->active_source) {
            pose_release_bundle_cache(ctx);
            uint64_t max_end = 0u;
            for (uint16_t i = 0u; i < ctx->item_count; ++i) {
                uint64_t end = (uint64_t)ctx->items[i].data_offset + (uint64_t)ctx->items[i].data_len;
                if (end > max_end) max_end = end;
            }
            if (max_end > 0u && max_end <= ZVP_POSE_MAX_BUNDLE_CACHE_BYTES) {
                uint8_t *cbuf = (uint8_t *)pose_alloc(ctx, (size_t)max_end);
                if (cbuf) {
                    size_t cgot = 0u;
                    if (ctx->ops.read_sd_range(src->path, 0u, cbuf, (size_t)max_end, &cgot) == 0 &&
                        cgot == (size_t)max_end) {
                        ctx->bundle_cache = cbuf;
                        ctx->bundle_cache_len = cgot;
                        ctx->bundle_cache_source_idx = (int16_t)ctx->active_source;
                    } else {
                        pose_free(ctx, cbuf);
                    }
                }
            }
        }
        if (ctx->bundle_cache &&
            ctx->bundle_cache_source_idx == (int16_t)ctx->active_source &&
            (uint64_t)it->data_offset + (uint64_t)it->data_len <= ctx->bundle_cache_len) {
            const uint8_t *payload = ctx->bundle_cache + it->data_offset;
            if (zvp_pose_crc32(payload, it->data_len) != it->data_crc32) {
                rc = -EILSEQ;
            } else {
                rc = zvp_pose_rle_decode(payload, it->data_len, tmp_mask, ZVP_POSE_MASK_BYTES);
            }
        } else {
            uint8_t *pbuf = (uint8_t *)pose_alloc(ctx, it->data_len);
            if (!pbuf) {
                pose_free(ctx, tmp_mask);
                return -ENOMEM;
            }
            size_t got = 0u;
            rc = ctx->ops.read_sd_range(src->path, it->data_offset, pbuf, it->data_len, &got);
            if (rc == 0 && got != it->data_len) rc = -EIO;
            if (rc == 0 && zvp_pose_crc32(pbuf, it->data_len) != it->data_crc32) rc = -EILSEQ;
            if (rc == 0) {
                rc = zvp_pose_rle_decode(pbuf, it->data_len, tmp_mask, ZVP_POSE_MASK_BYTES);
            }
            pose_free(ctx, pbuf);
        }
    }

    if (rc == 0) {
        zvp_pose_render_mask_thumb(tmp_mask, it->flags, ctx->cfg.color, out_argb_120x90);
    }
    pose_free(ctx, tmp_mask);
    return rc;
}

void zvp_pose_cycle_category(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized || ctx->item_count == 0u) return;
    int dir = (delta >= 0) ? 1 : -1;
    /* 顺序：0xFF(全部) <-> 0..5(全身/半身/坐姿/特写/双人/自定义) */
    int cur = (ctx->filter_cat == 0xFFu) ? 6 : (int)ctx->filter_cat;
    for (int tries = 0; tries < 7; ++tries) {
        cur = (cur + dir + 7) % 7;
        uint8_t cand_cat = (cur == 6) ? 0xFFu : (uint8_t)cur;
        if (cand_cat == 0xFFu) {
            ctx->filter_cat = 0xFFu;
            return;
        }
        for (uint16_t i = 0u; i < ctx->item_count; ++i) {
            if (ctx->items[i].category == cand_cat) {
                ctx->filter_cat = cand_cat;
                if (!pose_item_matches_cat(&ctx->items[ctx->cfg.sel_idx], cand_cat)) {
                    (void)zvp_pose_select_index(ctx, i);
                }
                return;
            }
        }
    }
    ctx->filter_cat = 0xFFu;
}

int zvp_pose_lever_trigger(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    if (!zvp_pose_is_active(ctx)) {
        return zvp_pose_set_enabled(ctx, true);
    }
    uint16_t g_pos = 0u, g_total = 0u;
    uint8_t a_pos = 0u, a_total = 0u;
    zvp_pose_get_group_progress(ctx, &g_pos, &g_total, &a_pos, &a_total);
    if (g_total <= 1u && a_total > 1u) {
        return zvp_pose_cycle_angle(ctx, 1);
    }
    return zvp_pose_cycle_pose(ctx, 1);
}

int zvp_pose_cycle_color(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    int v = ((int)ctx->cfg.color + delta) % (int)ZVP_POSE_COLOR_COUNT;
    if (v < 0) v += (int)ZVP_POSE_COLOR_COUNT;
    ctx->cfg.color = (uint8_t)v;
    return ctx->enabled ? pose_refresh_render(ctx, false) : 0;
}

int zvp_pose_cycle_alpha(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    int v = ((int)ctx->cfg.alpha + delta) % (int)ZVP_POSE_ALPHA_COUNT;
    if (v < 0) v += (int)ZVP_POSE_ALPHA_COUNT;
    ctx->cfg.alpha = (uint8_t)v;
    return ctx->enabled ? pose_refresh_render(ctx, false) : 0;
}

int zvp_pose_toggle_mirror(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    ctx->cfg.mirror = ctx->cfg.mirror ? 0u : 1u;
    return ctx->enabled ? pose_refresh_render(ctx, false) : 0;
}

int zvp_pose_toggle_portrait(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    return zvp_pose_cycle_rot_mode(ctx, 1);
}

int zvp_pose_cycle_rot_mode(zvp_pose_ctx_t *ctx, int delta)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    int v = ((int)ctx->cfg.rot_mode + delta) % (int)ZVP_POSE_ROT_COUNT;
    if (v < 0) v += (int)ZVP_POSE_ROT_COUNT;
    ctx->cfg.rot_mode = (uint8_t)v;
    if (ctx->cfg.rot_mode != (uint8_t)ZVP_POSE_ROT_AUTO) {
        ctx->cfg.portrait = (uint8_t)((ctx->cfg.rot_mode - 1u) & 0x03u);
    } else if (ctx->ops.read_orientation_exif) {
        uint8_t exif = ctx->ops.read_orientation_exif();
        if (exif == 1u || exif == 6u || exif == 8u) {
            ctx->gravity_exif = exif;
        }
    }
    ctx->gravity_cand_exif = 0u;
    return ctx->enabled ? pose_refresh_render(ctx, false) : 0;
}

int zvp_pose_toggle_rocker_switch(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    ctx->cfg.rocker_switch = ctx->cfg.rocker_switch ? 0u : 1u;
    return 0;
}

int zvp_pose_toggle_param_fade(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    ctx->cfg.param_fade = ctx->cfg.param_fade ? 0u : 1u;
    if (!ctx->cfg.param_fade) {
        ctx->param_faded = false;
        ctx->param_fade_until_ms = 0u;
    }
    return 0;
}

int zvp_pose_toggle_outline(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return -EINVAL;
    ctx->cfg.outline = ctx->cfg.outline ? 0u : 1u;
    return ctx->enabled ? pose_refresh_render(ctx, false) : 0;
}

bool zvp_pose_feed_orientation(zvp_pose_ctx_t *ctx, uint8_t exif_ori, uint64_t now_ms)
{
    if (!ctx || !zvp_pose_is_active(ctx)) return false;
    if (ctx->cfg.rot_mode != (uint8_t)ZVP_POSE_ROT_AUTO) return false;

    /* 死区/无效值（非 1/6/8）保持最后一次有效朝向并清除候选计时，不乱转 */
    if (exif_ori != 1u && exif_ori != 6u && exif_ori != 8u) {
        ctx->gravity_cand_exif = 0u;
        return false;
    }
    if (exif_ori == ctx->gravity_exif) {
        ctx->gravity_cand_exif = 0u;
        return false;
    }
    if (ctx->gravity_cand_exif != exif_ori) {
        ctx->gravity_cand_exif = exif_ori;
        ctx->gravity_cand_since_ms = now_ms;
        return false;
    }
    if (now_ms >= ctx->gravity_cand_since_ms &&
        (now_ms - ctx->gravity_cand_since_ms) >= ZVP_POSE_GRAVITY_DEBOUNCE_MS) {
        uint8_t prev = ctx->gravity_exif;
        ctx->gravity_exif = exif_ori;
        ctx->gravity_cand_exif = 0u;
        (void)pose_refresh_render(ctx, false);
        char msg[80];
        snprintf(msg, sizeof(msg), "[pose] gravity rotate exif=%u->%u",
                 (unsigned)prev, (unsigned)exif_ori);
        pose_log(ctx, msg);
        return true;
    }
    return false;
}

bool zvp_pose_notify_param_adjust(zvp_pose_ctx_t *ctx, uint64_t now_ms)
{
    if (!ctx || !zvp_pose_is_active(ctx) || !ctx->cfg.param_fade) return false;
    bool was = ctx->param_faded;
    ctx->param_faded = true;
    ctx->param_fade_until_ms = now_ms + ZVP_POSE_PARAM_FADE_MS;
    return !was;
}

bool zvp_pose_clear_param_fade(zvp_pose_ctx_t *ctx)
{
    if (!ctx || !ctx->param_faded) return false;
    ctx->param_faded = false;
    ctx->param_fade_until_ms = 0u;
    return true;
}

void zvp_pose_show_toast(zvp_pose_ctx_t *ctx, uint64_t now_ms)
{
    if (!ctx || !zvp_pose_is_active(ctx)) return;
    ctx->toast_visible = true;
    ctx->toast_until_ms = now_ms + ZVP_POSE_TOAST_MS;
}

bool zvp_pose_poll_movie_recording(zvp_pose_ctx_t *ctx, uint64_t now_ms)
{
    if (!ctx || !zvp_pose_is_active(ctx)) return false;
    if (!ctx->ops.is_movie_recording) return false;
    if (ctx->last_rec_poll_ms != 0u && now_ms >= ctx->last_rec_poll_ms &&
        (now_ms - ctx->last_rec_poll_ms) < 200u) {
        return false;
    }
    ctx->last_rec_poll_ms = now_ms;
    bool rec = ctx->ops.is_movie_recording();
    if (rec != ctx->movie_recording_cached) {
        ctx->movie_recording_cached = rec;
        return true;
    }
    return false;
}

bool zvp_pose_tick(zvp_pose_ctx_t *ctx, uint64_t now_ms)
{
    if (!ctx || !zvp_pose_is_active(ctx)) return false;
    bool dirty = false;

    if (zvp_pose_poll_movie_recording(ctx, now_ms)) {
        dirty = true;
    }

    if (ctx->cfg.rot_mode == (uint8_t)ZVP_POSE_ROT_AUTO &&
        ctx->ops.read_orientation_exif &&
        (ctx->last_ori_poll_ms == 0u ||
         (now_ms >= ctx->last_ori_poll_ms &&
          (now_ms - ctx->last_ori_poll_ms) >= ZVP_POSE_GRAVITY_POLL_MS))) {
        ctx->last_ori_poll_ms = now_ms;
        uint8_t exif = ctx->ops.read_orientation_exif();
        if (zvp_pose_feed_orientation(ctx, exif, now_ms)) {
            dirty = true;
        }
    }

    if (ctx->param_faded && now_ms >= ctx->param_fade_until_ms) {
        ctx->param_faded = false;
        ctx->param_fade_until_ms = 0u;
        dirty = true;
    }

    if (ctx->toast_visible && now_ms >= ctx->toast_until_ms) {
        ctx->toast_visible = false;
        ctx->toast_until_ms = 0u;
        dirty = true;
    }

    return dirty;
}
