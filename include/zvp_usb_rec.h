#ifndef ZVP_USB_REC_H
#define ZVP_USB_REC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Step B2: PC Remote (054C:0D97) USB 3.2 纯内存推流与 PTP GOT 寄生通道
 * ========================================================================== */

#define ZVP_USB_REC_OP_INFO        0x9F01u /* 查询 DMA 缓冲与 cRAW 环状态 */
#define ZVP_USB_REC_OP_BENCH       0x9F02u /* 纯内存 64 MiB+ USB 3.2 推流压测 */
#define ZVP_USB_REC_OP_START       0x9F03u /* 开启 USB 外录消费接管 (p0=目标LIRO模式 0/1/2/3) */
#define ZVP_USB_REC_OP_STOP        0x9F04u /* 退出 USB 外录消费接管 (p0=1恢复BYPASS) */
#define ZVP_USB_REC_OP_PULL        0x9F05u /* 拉取实时帧 + 增量音频 ("ZVUF" 52B 头) */
#define ZVP_USB_REC_OP_DBG_DUMP    0x9F06u /* 只读导出 LIRO SHM(256B) + DBG(4096B) 诊断快照 */
#define ZVP_USB_REC_OP_PULL_BATCH  0x9F07u /* 批量拉取最多 p0 帧 (p1=无帧等待 ms), 连续 "ZVUF" 容器 */
#define ZVP_USB_REC_OP_COLOR_SHM   0x9F08u /* 只读导出色彩 zvp_color_shm_t (0x04720000) */
#define ZVP_USB_REC_OP_REC_CTRL    0x9F09u /* 纯 USB 外录启停控制 (p0=1启录/0停录, p1=1无压/0硬件cRAW) */

#define ZVP_USB_REC_PTP_TYPE_CMD   1u
#define ZVP_USB_REC_PTP_TYPE_DATA  2u
#define ZVP_USB_REC_PTP_TYPE_RESP  3u
#define ZVP_USB_REC_PTP_RESP_OK    0x2001u

#define ZVP_USB_REC_BENCH_MAGIC    0x4255565Au /* "ZVUB" */
#define ZVP_USB_REC_FRAME_MAGIC    0x4655565Au /* "ZVUF" */
#define ZVP_USB_REC_FRAME_HDR_BYTES 52u        /* 12B PTP + 52B ZVUF = 64B 全对齐载荷起点 */
#define ZVP_USB_REC_FRAME_FLAG_ALIGNED_FRAME_FIRST 1u
#define ZVP_USB_REC_DEFAULT_MB     64u
#define ZVP_USB_REC_MAX_BENCH_MB   256u
#define ZVP_USB_REC_MAX_PACKET     1024u
#define ZVP_USB_REC_MAX_BATCH_FRAMES 8u

#define ZVP_USB_REC_ENC_BAYER16        1u
#define ZVP_USB_REC_ENC_CRAW           2u
#define ZVP_USB_REC_ENC_BAYER12_PACKED 12u
#define ZVP_USB_REC_ENC_UYVY           0x59565955u

#define ZVP_USB_REC_START_FLAG_PACK12  (1u << 0) /* p1 bit0: 实时紧密打包为 12-bit Bayer (2px -> 3B) */
#define ZVP_USB_REC_START_SHIFT_MASK   0x0Fu
#define ZVP_USB_REC_START_SHIFT_OFFSET 8u        /* p1 bits[11:8]: 右移位数 0..15 (默认 0) */
#define ZVP_USB_REC_INFO_FLAG_PACK12      (1u << 4) /* OP_INFO flags bit4: 固件支持 12-bit 实时打包 */
#define ZVP_USB_REC_INFO_FLAG_MOVIE_HD30P (1u << 5) /* OP_INFO flags bit5: 0xFC0A122C == 0x4BB (HD 30P 视频档) */
#define ZVP_USB_REC_INFO_FLAG_MODE_VALID  (1u << 6) /* OP_INFO flags bit6: 档位寄存器读取成功 */

struct zvp_craw_ctx;

typedef struct zvp_usb_rec_frame_hdr {
    uint32_t magic;       /* ZVP_USB_REC_FRAME_MAGIC ("ZVUF") */
    uint32_t rec_state;   /* 相机录像状态 (0=待机, 非0=录制中) */
    uint32_t mode;        /* 当前 LIRO 模式 */
    uint32_t width;       /* 帧宽 (如 1920 / 2008) */
    uint32_t height;      /* 帧高 (如 1088 / 1134) */
    uint32_t enc_type;    /* 编码类型 (2=cRAW, 16=16-bit W0) */
    uint32_t frame_seq;   /* 本帧在共享环中的顺序号 */
    uint32_t drop_seq;    /* 累计环形溢出丢帧计数 */
    uint32_t write_seq;   /* 当前生产者写指针序号 */
    uint32_t slot_count;  /* 环槽总数 */
    uint32_t frame_bytes; /* 跟随的视频帧字节数 (0=本包无视频帧) */
    uint32_t audio_bytes; /* 跟随的 48kHz stereo PCM 字节数 */
    uint32_t layout_flags; /* bit0=1: 视频帧在前(64B对齐)，音频跟在视频帧之后 */
} zvp_usb_rec_frame_hdr_t;

typedef void (*zvp_usb_rec_log_fn_t)(const char *msg);
typedef void (*zvp_ptpt_getbuf_cb_t)(void *va, uint32_t size, uint32_t pa);
typedef void (*zvp_ptpt_recv_cb_t)(void *buf, int len, int status);
typedef void (*zvp_ptpt_send_cb_t)(void *arg, int status);

typedef int (*zvp_fn_ptpt_get_buffer_t)(zvp_ptpt_getbuf_cb_t cb);
typedef int (*zvp_fn_ptpt_recv_data_t)(void *buf, uint32_t max_len, zvp_ptpt_recv_cb_t cb);
typedef int (*zvp_fn_ptpt_send_data_t)(void *buf, uint32_t pa, uint32_t len, zvp_ptpt_send_cb_t cb);
typedef int (*zvp_fn_ptpt_close_t)(void);

typedef struct zvp_usb_rec_ctx {
    bool initialized;
    bool hooks_installed;
    bool worker_started;
    volatile bool stop_req;

    uint64_t last_poll_ms;
    uint32_t craw_slots;
    uint32_t craw_stride;

    /* libptp.so GOT 槽位地址与原始函数指针（用于完全还原） */
    uintptr_t libptp_base;
    uintptr_t *slot_get_buffer;
    uintptr_t *slot_recv_data;
    uintptr_t *slot_send_data;
    uintptr_t *slot_close;

    zvp_fn_ptpt_get_buffer_t orig_get_buffer;
    zvp_fn_ptpt_recv_data_t  orig_recv_data;
    zvp_fn_ptpt_send_data_t  orig_send_data;
    zvp_fn_ptpt_close_t      orig_close;

    /* 由原厂 PTPT_get_buffer / PTPT_recv_data 捕获到的 DMA 零拷贝物理映射区 */
    void    *dma_va;
    uint32_t dma_pa;
    uint32_t dma_size;
    void    *rx_buf;
    uint32_t rx_max_len;
    zvp_ptpt_getbuf_cb_t orig_getbuf_cb;
    zvp_ptpt_recv_cb_t   orig_recv_cb;

    /* 独立工作线程与非阻塞同步原语（避免阻塞 CUsbSvc 事件分发线程导致死锁） */
    uint64_t worker_tid;
    void    *sync_state;
    volatile bool job_pending;
    uint16_t job_opcode;
    uint32_t job_tid;
    uint32_t job_p0;
    uint32_t job_p1;

    volatile bool send_done;
    int32_t  send_status;
    uint32_t bench_calls;
    uint32_t info_calls;
    uint32_t pull_calls;
    uint64_t total_bytes_pushed;

    /* Step B3: cRAW / RAW_W0 共享环接管与高速音频增量消费 */
    struct zvp_craw_ctx *craw;
    volatile bool stream_active;
    bool     pack12_enable;
    uint8_t  pack12_rshift;
    uint32_t local_read_seq;
    uint32_t last_rec_state;
    uint32_t audio_ring_base;
    uint32_t audio_ring_size;
    uint32_t audio_last_wp;

    zvp_usb_rec_log_fn_t log_fn;
} zvp_usb_rec_ctx_t;

/* 纯逻辑辅助函数（主机单测与实机共享） */
bool zvp_usb_rec_is_custom_opcode(uint16_t opcode);

bool zvp_usb_rec_parse_cmd(const uint8_t *buf, uint32_t len,
                           uint16_t *out_opcode, uint32_t *out_tid,
                           uint32_t *out_p0, uint32_t *out_p1);

uint32_t zvp_usb_rec_calc_chunk_size(uint32_t dma_avail, uint32_t req_chunk,
                                     uint32_t max_packet_bytes);

void zvp_usb_rec_build_ptp_hdr(uint8_t out12[12], uint32_t container_len,
                               uint16_t type, uint16_t code, uint32_t tid);

void zvp_usb_rec_build_info_payload(uint8_t out24[24],
                                    uint32_t dma_size, uint32_t max_chunk,
                                    uint32_t craw_slots, uint32_t craw_stride,
                                    uint32_t flags);

void zvp_usb_rec_build_frame_hdr(uint8_t out52[52],
                                 const zvp_usb_rec_frame_hdr_t *hdr);

/* 控制器生命周期、libptp.so GOT Hook 安装与卸载 */
void zvp_usb_rec_init(zvp_usb_rec_ctx_t *ctx, zvp_usb_rec_log_fn_t log_fn);
void zvp_usb_rec_attach_craw(zvp_usb_rec_ctx_t *ctx, struct zvp_craw_ctx *craw);
int  zvp_usb_rec_poll(zvp_usb_rec_ctx_t *ctx, uint64_t now_ms,
                      uint32_t craw_slots, uint32_t craw_stride);
void zvp_usb_rec_shutdown(zvp_usb_rec_ctx_t *ctx);

/*
 * 计算用于双缓冲乒乓发送的单槽半区上限：
 * 保证 <= tx_cap / 2，按 64 字节向下对齐，且不为 1024 整数倍（避免 usbg_stillimage ZLP）。
 * 若 tx_cap < 4096（过小无法双缓冲），返回 0 提示退回单缓冲流式发送。
 */
uint32_t zvp_usb_rec_calc_half_chunk_size(uint32_t tx_cap);

/* 计算 w*h 12-bit 紧密打包 (2px -> 3B) 并 32B 向上对齐后的单帧发送字节数 */
uint32_t zvp_usb_rec_calc_packed12_bytes(uint32_t width, uint32_t height);

/* 将 pixel_count 个 16-bit Bayer 像素右移 rshift 后紧缩打包为小端 12-bit 字节流（末尾 0 填充至 32B 对齐） */
uint32_t zvp_usb_rec_pack_bayer12(uint8_t *dst, const uint16_t *src,
                                  uint32_t pixel_count, uint8_t rshift);

#ifdef __cplusplus
}
#endif

#endif /* ZVP_USB_REC_H */
