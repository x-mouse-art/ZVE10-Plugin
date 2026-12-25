#ifndef ZVP_RAW14_PATCH_H
#define ZVP_RAW14_PATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * RAW 位深运行期补丁（仅改 av-cam RAM，重启/关机即恢复原厂）
 *
 * 仅当 ZVP_ENABLE_RAW14_PATCH 编译启用时生效；默认关闭（纯原厂零写入）。
 * 机械快门支持单拍 / 连拍 / 曝光包围在 12-bit 与 14-bit 间切换；
 * 静音快门（电子快门 0x44/0x4e）硬件 SGC 读出固定 12-bit，严禁强行置位
 * [state+0x9d0]=1（否则会导致 ISP 按 14-bit 解码 12-bit 传感器数据，出现严重偏色/紫边）。
 * 所有写操作都经过 ORIL v4 头指纹校验、原厂/已知补丁字节预检、写后回读与失败回滚。
 * ========================================================================== */

#define ZVP_RAW14_PREFS_OPTIN_MAGIC 0x5Au

typedef struct zvp_raw14_config {
    uint8_t enabled;        /* 0 = 关闭（默认/原厂），1 = 显式启用补丁 */
    uint8_t mech_single;    /* 1 = 14-bit, 0 = 12-bit */
    uint8_t mech_burst;
    uint8_t mech_bracket;
    uint8_t silent_single;  /* 硬件固定 12-bit (0)，sanitize 强制归零 */
    uint8_t silent_burst;
    uint8_t silent_bracket;
} zvp_raw14_config_t;

/* 默认关闭（纯原厂零写入）；显式开启时机械快门三项为 14-bit、静音快门三项固定 12-bit */
void    zvp_raw14_patch_defaults(zvp_raw14_config_t *cfg);
/* 归一化非法值并强制将静音三项锁定为 12-bit (0) */
void    zvp_raw14_patch_sanitize(zvp_raw14_config_t *cfg);
/* 按当前配置重算并写入所有位点；返回是否全部成功 */
bool    zvp_raw14_patch_apply(const zvp_raw14_config_t *cfg);
/* 恢复全部原厂字节（兼容旧版 v1.0.7 已写出的 RAM 字节） */
bool    zvp_raw14_patch_restore(void);
bool    zvp_raw14_patch_is_applied(void);

#if defined(ZVP_HOST_TEST)
typedef int (*zvp_raw14_phys_read_fn)(uint32_t pa, void *out_buf, size_t len);
typedef int (*zvp_raw14_phys_write_fn)(uint32_t pa, const void *buf, size_t len);
void    zvp_raw14_patch_set_test_ops(zvp_raw14_phys_read_fn rd, zvp_raw14_phys_write_fn wr);
#endif

#ifdef __cplusplus
}
#endif

#endif /* ZVP_RAW14_PATCH_H */
