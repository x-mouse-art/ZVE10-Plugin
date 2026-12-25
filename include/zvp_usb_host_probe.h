#ifndef ZVP_USB_HOST_PROBE_H
#define ZVP_USB_HOST_PROBE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 从 Sony libInfraUsbCmn.so / usbcore.ko / usb_current.ko 反汇编核实的 USB 控制接口与 ioctl */
#define ZVP_USB_GADGETCORE_DEV       "/dev/usb/gadgetcore"
#define ZVP_USB_OTGCORE_DEV          "/dev/usb/otgcore"
#define ZVP_USB_USBCORE_DEV          "/dev/usb/usbcore"
#define ZVP_USB_CUR_DEV              "/dev/usb/cur"
#define ZVP_USB_BUSPWRIC_DEV         "/dev/usb/buspwric"

#define ZVP_USB_GADGET_IOCTL_DISABLE 0x0000E202u /* CUsbSvc::stop_gadget: 卸载/禁用 Gadget */
#define ZVP_USB_GADGET_IOCTL_STOP    0x0000E204u /* CUsbSvc::stop_gadget: 停止 Gadget */

#define ZVP_USB_OTG_IOCTL_SET_SPEED  0x4001E30Cu /* 参数 uint8_t: 5=SuperSpeed, 2=HighSpeed */
#define ZVP_USB_OTG_IOCTL_STOP       0x0000E304u /* 停止/回到 IDLE */
#define ZVP_USB_OTG_IOCTL_GADGET     0x0000E305u /* 切回 Gadget (Device) 模式 */
#define ZVP_USB_OTG_IOCTL_HOST       0x0000E306u /* 切换至 Host 主机模式 */
#define ZVP_USB_OTG_IOCTL_GET_ROLE   0x8001E30Bu /* _IOR(0xE3,0x0B,uint8_t): 只读查询 OTG 角色 */
#define ZVP_USB_OTG_IOCTL_GET_STATE  0x8008E310u /* _IOR(0xE3,0x10,uint32_t[2]): 只读查询 OTG 状态 */

#define ZVP_USB_CUR_IOCTL_HOST_OFF   0x0000EE00u /* usb_current.ko: 退出 Host 电流模式 */
#define ZVP_USB_CUR_IOCTL_HOST_ON    0x0000EE01u /* usb_current.ko: 切入 Host 电流模式 */

#define ZVP_USB_HOST_FS_VFAT         (1u << 0)
#define ZVP_USB_HOST_FS_EXFAT        (1u << 1)
#define ZVP_USB_HOST_FS_MSDOS        (1u << 2)
#define ZVP_USB_HOST_FS_FUSE         (1u << 3)

typedef void (*zvp_usb_host_log_fn_t)(const char *msg);

typedef struct zvp_usb_host_probe {
    bool probed;
    bool kmods_loaded;      /* usbcore/xhci_hcd/usb_storage 均就绪 */
    bool gadget_stopped;    /* /dev/usb/gadgetcore E204+E202 是否成功 */
    bool host_switched;     /* /dev/usb/otgcore ioctl(0xE306) 是否成功 */
    bool cur_host_enabled;  /* /dev/usb/cur ioctl(0xEE01) 是否成功 */
    bool ssd_block_found;   /* 是否枚举到 /dev/sda (或 sd[a-d]) */
    bool mount_ok;          /* 是否成功只读挂载测试通过 */
    uint8_t otg_role_before;
    uint8_t otg_role_after;
    uint8_t mbr_part_type;  /* MBR 第一分区类型字节 (0x0B/0x0C=FAT32, 0x07=exFAT/NTFS, 0xEE=GPT) */
    uint32_t otg_state_before[2];
    uint32_t otg_state_after[2];
    uint32_t fs_mask;       /* /proc/filesystems 支持标记位 */
    uint32_t usb_dev_count; /* /sys/bus/usb/devices 节点数 (不含 root hub 则 >0) */
    uint32_t ssd_size_mb;   /* 探测到的第一块磁盘容量 MiB */
    int last_gadget_rc;     /* 最后一次 gadgetcore ioctl 返回值或 -errno */
    int last_otg_rc;        /* 最后一次 otgcore ioctl 返回值或 -errno */
    int last_cur_rc;        /* 最后一次 /dev/usb/cur ioctl 返回值或 -errno */
    int last_mount_rc;      /* 最后一次 mount 测试返回值或 -errno */
    char block_dev[32];     /* e.g. "/dev/sda" or "/dev/sda1" */
    char fs_used[16];       /* 成功挂载使用的 fs 名 */
    char model_name[64];    /* 从 /sys/block/sdX/device/model 读取 */
    char status_line[160];  /* 适合相机 UI 直接显示的紧凑摘要 */
    char log_path[128];     /* SD 卡详尽诊断日志路径 */
} zvp_usb_host_probe_t;

/* 纯逻辑辅助函数（主机与相机共用，含单元测试覆盖） */
bool zvp_usb_host_proc_has_module(const char *proc_modules_text, const char *mod_name);
uint32_t zvp_usb_host_parse_filesystems(const char *proc_fs_text);
uint32_t zvp_usb_host_sectors_to_mb(uint64_t sectors_512b);
bool zvp_usb_host_has_mbr_sig(const uint8_t sector512[512]);
uint8_t zvp_usb_host_mbr_part_type(const uint8_t sector512[512]);
const char *zvp_usb_host_part_type_name(uint8_t ptype);
int zvp_usb_host_format_summary(const zvp_usb_host_probe_t *st,
                                int lang, char *out_buf, uint32_t out_cap);

/* 运行时探测接口 */
void zvp_usb_host_probe_init(zvp_usb_host_probe_t *st);

/* 执行一次完整非破坏性 SSD Host 探测：加载 .ko -> 切 OTG Host -> 扫盘 -> 只读挂载探测 -> 写 SD 日志 */
int zvp_usb_host_run_probe(zvp_usb_host_probe_t *st, zvp_usb_host_log_fn_t log_fn);

/* 尝试通过 ioctl(0xE304 + 0xE305) 将 otgcore 退回原厂 Gadget 从设备模式 */
int zvp_usb_host_restore_gadget(zvp_usb_host_probe_t *st, zvp_usb_host_log_fn_t log_fn);

#ifdef __cplusplus
}
#endif

#endif /* ZVP_USB_HOST_PROBE_H */
