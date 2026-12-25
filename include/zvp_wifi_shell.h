#ifndef ZVP_WIFI_SHELL_H
#define ZVP_WIFI_SHELL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZVP_WIFI_SHELL_DEFAULT_PORT   9023u
#define ZVP_WIFI_SHELL_AP_IP          "192.168.122.1"
#define ZVP_WIFI_SHELL_DEF_AP_SSID    "ZVE10-Shell"
#define ZVP_WIFI_SHELL_DEF_AP_PSK     "12345678"
#define ZVP_WIFI_SHELL_CONF_CACHE     "/log/zvp_wifi.conf"
#define ZVP_WIFI_SHELL_MAX_PUT_BYTES  (16u * 1024u * 1024u)

typedef enum {
    ZVP_WS_STATE_OFF = 0,
    ZVP_WS_STATE_STARTING,
    ZVP_WS_STATE_LISTENING,
    ZVP_WS_STATE_ERROR
} zvp_ws_state_t;

typedef enum {
    ZVP_WS_NET_NONE = 0,
    ZVP_WS_NET_REUSE,
    ZVP_WS_NET_STA,
    ZVP_WS_NET_AP
} zvp_ws_net_mode_t;

typedef enum {
    ZVP_WS_CMD_INVALID = 0,
    ZVP_WS_CMD_PING,
    ZVP_WS_CMD_EXEC,
    ZVP_WS_CMD_PUT,
    ZVP_WS_CMD_GET,
    ZVP_WS_CMD_REBOOT,
    ZVP_WS_CMD_QUIT
} zvp_ws_cmd_kind_t;

typedef struct zvp_ws_cmd {
    zvp_ws_cmd_kind_t kind;
    char              arg[512];
    uint32_t          size;
    uint32_t          crc32;
} zvp_ws_cmd_t;

typedef struct zvp_ws_wifi_conf {
    uint8_t mode; /* 0 = auto (AP), 1 = STA (fallback AP) */
    char    ssid[64];
    char    psk[64];
    char    ap_ssid[64];
    char    ap_psk[64];
} zvp_ws_wifi_conf_t;

typedef void (*zvp_ws_log_fn_t)(const char *msg);
typedef int  (*zvp_ws_sd_reader_fn_t)(const char *path, void *buf, size_t cap, size_t *out_len);

typedef struct zvp_wifi_shell_ctx {
    bool                 initialized;
    volatile bool        enabled;
    volatile bool        stop_req;
    bool                 thread_running;
    uint64_t             thread_tid;

    uint16_t             port;
    volatile int         listen_fd;
    volatile uint8_t     state;
    volatile uint8_t     net_mode;
    volatile int         last_err;
    volatile int         wifi_err;
    volatile uint32_t    cmds_served;
    uint64_t             last_poll_ms;

    bool                 wlan_started_by_us;
    char                 local_ip[32];
    char                 local_if[24];
    char                 active_ssid[64];
    char                 active_psk[64];

    zvp_ws_wifi_conf_t   conf;
    zvp_ws_log_fn_t      log_fn;
    zvp_ws_sd_reader_fn_t sd_reader;
} zvp_wifi_shell_ctx_t;

/* 纯逻辑工具（跨平台，供主机单测与实机共享） */
uint32_t zvp_wifi_shell_crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t zvp_wifi_shell_crc32(const void *data, size_t len);
bool     zvp_wifi_shell_is_safe_path(const char *path);
bool     zvp_wifi_shell_parse_cmd_line(const char *line, zvp_ws_cmd_t *out_cmd);
bool     zvp_wifi_shell_parse_wifi_conf(const char *text, zvp_ws_wifi_conf_t *out_conf);
void     zvp_wifi_shell_format_status(const zvp_wifi_shell_ctx_t *ctx, char *out, size_t cap);

/* 控制器生命周期 */
void zvp_wifi_shell_init(zvp_wifi_shell_ctx_t *ctx, uint16_t port, zvp_ws_log_fn_t log_fn);
void zvp_wifi_shell_set_sd_reader(zvp_wifi_shell_ctx_t *ctx, zvp_ws_sd_reader_fn_t reader);
int  zvp_wifi_shell_set_enabled(zvp_wifi_shell_ctx_t *ctx, bool enable);
void zvp_wifi_shell_poll(zvp_wifi_shell_ctx_t *ctx, uint64_t now_ms);
void zvp_wifi_shell_shutdown(zvp_wifi_shell_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* ZVP_WIFI_SHELL_H */
