#include "zvp_usb_host_probe.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(ZVP_HOST_TEST)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

bool zvp_usb_host_proc_has_module(const char *proc_modules_text, const char *mod_name)
{
    if (!proc_modules_text || !mod_name || !mod_name[0]) {
        return false;
    }
    size_t mlen = strlen(mod_name);
    const char *p = proc_modules_text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
        if (line_len >= mlen) {
            /* 兼容 '-' 与 '_'（/proc/modules 中 xhci-hcd 呈现为 xhci_hcd） */
            bool match = true;
            for (size_t i = 0u; i < mlen; i++) {
                char a = p[i];
                char b = mod_name[i];
                if (a != b && !((a == '_' && b == '-') || (a == '-' && b == '_'))) {
                    match = false;
                    break;
                }
            }
            if (match && (line_len == mlen || p[mlen] == ' ' || p[mlen] == '\t')) {
                return true;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    return false;
}

uint32_t zvp_usb_host_parse_filesystems(const char *proc_fs_text)
{
    if (!proc_fs_text) return 0u;
    uint32_t mask = 0u;
    const char *p = proc_fs_text;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        const char *eol = strchr(p, '\n');
        size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
        if (line_len >= 6u && strncmp(p, "nodev", 5u) == 0 && (p[5] == ' ' || p[5] == '\t')) {
            p += 5;
            while (*p == ' ' || *p == '\t') p++;
            line_len = eol ? (size_t)(eol - p) : strlen(p);
        }
        if (line_len == 4u && strncmp(p, "vfat", 4u) == 0) {
            mask |= ZVP_USB_HOST_FS_VFAT;
        } else if (line_len == 5u && strncmp(p, "exfat", 5u) == 0) {
            mask |= ZVP_USB_HOST_FS_EXFAT;
        } else if (line_len == 5u && strncmp(p, "msdos", 5u) == 0) {
            mask |= ZVP_USB_HOST_FS_MSDOS;
        } else if (line_len == 4u && strncmp(p, "fuse", 4u) == 0) {
            mask |= ZVP_USB_HOST_FS_FUSE;
        } else if (line_len == 6u && strncmp(p, "texfat", 6u) == 0) {
            mask |= ZVP_USB_HOST_FS_EXFAT;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return mask;
}

uint32_t zvp_usb_host_sectors_to_mb(uint64_t sectors_512b)
{
    uint64_t mb = (sectors_512b * 512ULL) / (1024ULL * 1024ULL);
    return (mb > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)mb;
}

bool zvp_usb_host_has_mbr_sig(const uint8_t sector512[512])
{
    if (!sector512) return false;
    return (sector512[510] == 0x55u && sector512[511] == 0xAAu);
}

uint8_t zvp_usb_host_mbr_part_type(const uint8_t sector512[512])
{
    if (!zvp_usb_host_has_mbr_sig(sector512)) {
        return 0x00u;
    }
    /* MBR 第一分区表项起始 0x1BE，type 字节在 +4 (偏移 450) */
    return sector512[450];
}

const char *zvp_usb_host_part_type_name(uint8_t ptype)
{
    switch (ptype) {
        case 0x00u: return "NONE/SUPERFLOPPY";
        case 0x01u: return "FAT12";
        case 0x04u:
        case 0x06u:
        case 0x0Eu: return "FAT16";
        case 0x07u: return "exFAT/NTFS";
        case 0x0Bu:
        case 0x0Cu: return "FAT32";
        case 0x83u: return "Linux";
        case 0xEEu: return "GPT";
        default:    return "UNKNOWN";
    }
}

int zvp_usb_host_format_summary(const zvp_usb_host_probe_t *st,
                                int lang, char *out_buf, uint32_t out_cap)
{
    if (!out_buf || out_cap == 0u) return -1;
    if (!st || !st->probed) {
        if (lang == 1) {
            return snprintf(out_buf, out_cap, "SSD Host: Tap Detect to probe OTG+SSD");
        }
        if (lang == 2) {
            return snprintf(out_buf, out_cap, "SSD Host: Bam de thu OTG+SSD");
        }
        return snprintf(out_buf, out_cap, "SSD直插: 点击上方探测 (自动写日志到SD)");
    }

    if (st->ssd_block_found) {
        const char *m = st->model_name[0] ? st->model_name : "USB Disk";
        if (st->mount_ok) {
            if (lang == 1) {
                return snprintf(out_buf, out_cap, "SSD Ready! %s %uMB (%s,%s)",
                                st->block_dev, (unsigned)st->ssd_size_mb, st->fs_used, m);
            }
            return snprintf(out_buf, out_cap, "SSD已识别并挂载! %s %uMB (%s) %s",
                            st->block_dev, (unsigned)st->ssd_size_mb, st->fs_used, m);
        }
        if (lang == 1) {
            return snprintf(out_buf, out_cap, "Disk Found %s %uMB (mount=%d) %s",
                            st->block_dev, (unsigned)st->ssd_size_mb, st->last_mount_rc, m);
        }
        return snprintf(out_buf, out_cap, "发现磁盘 %s %uMB (挂载rc=%d) %s",
                        st->block_dev, (unsigned)st->ssd_size_mb, st->last_mount_rc, m);
    }

    if (lang == 1) {
        return snprintf(out_buf, out_cap, "Host Probe: k=%d g=%d o=%d c=%d d=%u (no sd*)",
                        st->kmods_loaded ? 1 : 0, st->last_gadget_rc,
                        st->last_otg_rc, st->last_cur_rc, (unsigned)st->usb_dev_count);
    }
    return snprintf(out_buf, out_cap, "SSD未认出: 驱动=%d G=%d O=%d C=%d 设备=%u",
                    st->kmods_loaded ? 1 : 0, st->last_gadget_rc,
                    st->last_otg_rc, st->last_cur_rc, (unsigned)st->usb_dev_count);
}

void zvp_usb_host_probe_init(zvp_usb_host_probe_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
}

#if !defined(ZVP_HOST_TEST)

static void host_probe_logf(int log_fd, int log_fd2, zvp_usb_host_log_fn_t log_fn, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2u, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof(buf) - 2u) {
        n = (int)(sizeof(buf) - 2u);
    }
    buf[n] = '\0';
    if (log_fn) {
        log_fn(buf);
    }
    buf[n] = '\n';
    if (log_fd >= 0) {
        (void)write(log_fd, buf, (size_t)n + 1u);
    }
    if (log_fd2 >= 0) {
        (void)write(log_fd2, buf, (size_t)n + 1u);
    }
}

static int find_self_fd_by_path(const char *target_path)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char link_path[96], dst[256];
        snprintf(link_path, sizeof(link_path), "/proc/self/fd/%.32s", de->d_name);
        ssize_t rlen = readlink(link_path, dst, sizeof(dst) - 1u);
        if (rlen > 0) {
            dst[rlen] = '\0';
            if (strcmp(dst, target_path) == 0) {
                found = atoi(de->d_name);
                break;
            }
        }
    }
    closedir(d);
    return found;
}

static uint64_t parse_u64_decimal(const char *s)
{
    uint64_t v = 0ULL;
    if (!s) return 0ULL;
    while (*s == ' ' || *s == '\t') s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10ULL + (uint64_t)(*s - '0');
        s++;
    }
    return v;
}

static int raw_ioctl(int fd, uint32_t req, uintptr_t arg)
{
#ifdef __NR_ioctl
    return (int)syscall(__NR_ioctl, fd, (unsigned long)req, arg);
#else
    (void)fd;
    (void)req;
    (void)arg;
    errno = ENOSYS;
    return -1;
#endif
}

static int raw_mount(const char *src, const char *tgt, const char *fstype, unsigned long flags)
{
#ifdef __NR_mount
    return (int)syscall(__NR_mount, src, tgt, fstype, flags, NULL);
#else
    (void)src;
    (void)tgt;
    (void)fstype;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

static int raw_umount2(const char *tgt, int flags)
{
#ifdef __NR_umount2
    return (int)syscall(__NR_umount2, tgt, flags);
#else
    (void)tgt;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

static bool read_text_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (buf && cap > 0u) buf[0] = '\0';
        return false;
    }
    size_t total = 0u;
    while (total + 1u < cap) {
        ssize_t n = read(fd, buf + total, cap - 1u - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';
    return true;
}

static void trim_ascii(char *s)
{
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0u && (s[len - 1u] == '\n' || s[len - 1u] == '\r' || s[len - 1u] == ' ' || s[len - 1u] == '\t')) {
        s[--len] = '\0';
    }
}

static int probe_insmod_file(const char *mod_short, int log_fd, int log_fd2,
                             zvp_usb_host_log_fn_t log_fn, const char *proc_mods)
{
    if (zvp_usb_host_proc_has_module(proc_mods, mod_short)) {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] kmod '%s': already loaded", mod_short);
        return 0;
    }

    char path[128];
    const char *dirs[2] = { "/kmod", "/usr/kmod" };
    int fd = -1;
    path[0] = '\0';
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s.ko", dirs[i], mod_short);
        fd = open(path, O_RDONLY);
        if (fd >= 0) break;
    }
    if (fd < 0) {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] kmod '%s': file not found (%s)",
                        mod_short, strerror(errno));
        return -ENOENT;
    }

    /* 避免调用 fstat 触发高版本 glibc __fstat64_time64 依赖，直接分块读取内核模块 */
    size_t cap = 262144u;
    size_t sz = 0u;
    uint8_t *img = (uint8_t *)malloc(cap);
    if (!img) {
        close(fd);
        return -ENOMEM;
    }
    for (;;) {
        if (sz == cap) {
            if (cap >= 4u * 1024u * 1024u) {
                free(img);
                close(fd);
                return -EFBIG;
            }
            size_t new_cap = cap * 2u;
            uint8_t *tmp = (uint8_t *)realloc(img, new_cap);
            if (!tmp) {
                free(img);
                close(fd);
                return -ENOMEM;
            }
            img = tmp;
            cap = new_cap;
        }
        ssize_t n = read(fd, img + sz, cap - sz);
        if (n < 0) {
            int e = errno;
            free(img);
            close(fd);
            return -e;
        }
        if (n == 0) break;
        sz += (size_t)n;
    }
    close(fd);
    if (sz == 0u) {
        free(img);
        return -EINVAL;
    }

    int rc = -ENOSYS;
#ifdef __NR_init_module
    errno = 0;
    rc = (int)syscall(__NR_init_module, img, (unsigned long)sz, "");
    if (rc != 0) {
        int err = errno;
        if (err == EEXIST) {
            rc = 0;
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] insmod %s -> EEXIST (ok)", path);
        } else {
            rc = -err;
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] insmod %s failed: rc=-1 errno=%d (%s)",
                            path, err, strerror(err));
        }
    } else {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] insmod %s -> OK (%u B)", path, (unsigned)sz);
    }
#endif
    free(img);
    return rc;
}

static void scan_sys_usb_devices(zvp_usb_host_probe_t *st, int log_fd, int log_fd2, zvp_usb_host_log_fn_t log_fn)
{
    uint32_t cnt = 0u;
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) {
        st->usb_dev_count = 0u;
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] /sys/bus/usb/devices unavailable (%s)", strerror(errno));
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strchr(de->d_name, ':') != NULL) continue;
        char base[512], vid[32] = "", pid[32] = "", spd[32] = "", prod[64] = "";
        char pbuf[560];
        snprintf(base, sizeof(base), "/sys/bus/usb/devices/%.200s", de->d_name);
        snprintf(pbuf, sizeof(pbuf), "%s/idVendor", base);
        if (!read_text_file(pbuf, vid, sizeof(vid))) continue;
        snprintf(pbuf, sizeof(pbuf), "%s/idProduct", base);
        read_text_file(pbuf, pid, sizeof(pid));
        snprintf(pbuf, sizeof(pbuf), "%s/speed", base);
        read_text_file(pbuf, spd, sizeof(spd));
        snprintf(pbuf, sizeof(pbuf), "%s/product", base);
        read_text_file(pbuf, prod, sizeof(prod));
        trim_ascii(vid);
        trim_ascii(pid);
        trim_ascii(spd);
        trim_ascii(prod);
        cnt++;
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] sysfs usb '%s': %s:%s speed=%sMbps prod='%s'",
                        de->d_name, vid, pid, spd[0] ? spd : "?", prod);
    }
    closedir(d);
    st->usb_dev_count = cnt;
}

static void scan_sd_blocks_and_mount(zvp_usb_host_probe_t *st, int log_fd, int log_fd2, zvp_usb_host_log_fn_t log_fn)
{
    st->ssd_block_found = false;
    st->mount_ok = false;
    st->ssd_size_mb = 0u;
    st->block_dev[0] = '\0';
    st->model_name[0] = '\0';
    st->fs_used[0] = '\0';

    const char *disks[4] = { "sda", "sdb", "sdc", "sdd" };
    for (int i = 0; i < 4; i++) {
        char sys_sz[128], sys_mod[128], sz_buf[64] = "";
        snprintf(sys_sz, sizeof(sys_sz), "/sys/block/%s/size", disks[i]);
        if (!read_text_file(sys_sz, sz_buf, sizeof(sz_buf))) continue;
        uint64_t sectors = parse_u64_decimal(sz_buf);
        if (sectors == 0ULL) continue;

        char model[64] = "";
        snprintf(sys_mod, sizeof(sys_mod), "/sys/block/%s/device/model", disks[i]);
        read_text_file(sys_mod, model, sizeof(model));
        trim_ascii(model);

        st->ssd_block_found = true;
        st->ssd_size_mb = zvp_usb_host_sectors_to_mb(sectors);
        snprintf(st->model_name, sizeof(st->model_name), "%s", model[0] ? model : "USB Storage");

        /* 优先探测第一分区 /dev/sdX1，若不存在则探测裸盘 /dev/sdX */
        char part_dev[32], disk_dev[32];
        snprintf(part_dev, sizeof(part_dev), "/dev/%s1", disks[i]);
        snprintf(disk_dev, sizeof(disk_dev), "/dev/%s", disks[i]);
        const char *target_dev = (access(part_dev, F_OK) == 0) ? part_dev : disk_dev;
        snprintf(st->block_dev, sizeof(st->block_dev), "%s", target_dev);

        uint8_t mbr[512];
        memset(mbr, 0, sizeof(mbr));
        st->mbr_part_type = 0u;
        int bfd = open(disk_dev, O_RDONLY);
        if (bfd >= 0) {
            ssize_t nr = read(bfd, mbr, sizeof(mbr));
            close(bfd);
            bool has_sig = (nr == 512 && zvp_usb_host_has_mbr_sig(mbr));
            if (has_sig) {
                st->mbr_part_type = zvp_usb_host_mbr_part_type(mbr);
            }
            host_probe_logf(log_fd, log_fd2, log_fn,
                            "[usb_host] found %s (%u MiB, model='%s') mbr_read=%d sig=%d ptype=0x%02x(%s)",
                            target_dev, (unsigned)st->ssd_size_mb, st->model_name,
                            (int)nr, has_sig ? 1 : 0,
                            (unsigned)st->mbr_part_type,
                            zvp_usb_host_part_type_name(st->mbr_part_type));
            if ((st->mbr_part_type == 0x07u || st->mbr_part_type == 0xEEu) &&
                !(st->fs_mask & ZVP_USB_HOST_FS_EXFAT)) {
                host_probe_logf(log_fd, log_fd2, log_fn,
                                "[usb_host] WARN: partition is %s but kernel exfat=0; format a MBR+FAT32 partition to mount!",
                                zvp_usb_host_part_type_name(st->mbr_part_type));
            }
        }

        /* 尝试安全只读挂载，验证内核 FS 支持情况 */
        const char *mnt_dir = "/tmp/zvp_ssd_probe_mnt";
        (void)mkdir(mnt_dir, 0755);
        (void)raw_umount2(mnt_dir, 0);
        const char *fs_try[4] = { "vfat", "exfat", "texfat", "msdos" };
        int mrc = -ENODEV;
        for (int f = 0; f < 4; f++) {
            errno = 0;
            if (raw_mount(target_dev, mnt_dir, fs_try[f], 1u /* MS_RDONLY */) == 0) {
                mrc = 0;
                st->mount_ok = true;
                snprintf(st->fs_used, sizeof(st->fs_used), "%s", fs_try[f]);
                host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] mount(%s, %s, RO) -> OK!",
                                target_dev, fs_try[f]);
                (void)raw_umount2(mnt_dir, 0);
                break;
            }
            mrc = -errno;
        }
        st->last_mount_rc = mrc;
        if (!st->mount_ok) {
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] mount(%s) failed last_rc=%d (%s)",
                            target_dev, mrc, strerror(-mrc));
        }
        break;
    }
}

static void dump_filtered_proc_lines(const char *path, const char *title, int log_fd, int log_fd2,
                                     zvp_usb_host_log_fn_t log_fn)
{
    char buf[16384];
    if (!read_text_file(path, buf, sizeof(buf))) {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] %s unavailable", path);
        return;
    }
    host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] %s:", title);
    int matched = 0;
    const char *p = buf;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 0u) {
            char line[256];
            size_t cpy = (len < sizeof(line) - 1u) ? len : (sizeof(line) - 1u);
            memcpy(line, p, cpy);
            line[cpy] = '\0';
            if (strstr(line, "usb") || strstr(line, "USB") ||
                strstr(line, "xhci") || strstr(line, "otg") ||
                strstr(line, "fusb") || strstr(line, "gadget")) {
                matched++;
                host_probe_logf(log_fd, log_fd2, log_fn, "  %s", line);
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (matched == 0) {
        host_probe_logf(log_fd, log_fd2, log_fn, "  (none)");
    }
}

static void dump_usb_dev_nodes_and_fds(int log_fd, int log_fd2, zvp_usb_host_log_fn_t log_fn)
{
    char nodes[256];
    size_t pos = 0u;
    nodes[0] = '\0';
    DIR *d = opendir("/dev/usb");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            int w = snprintf(nodes + pos, sizeof(nodes) - pos, "%s%s", pos ? " " : "", de->d_name);
            if (w > 0 && (size_t)w < sizeof(nodes) - pos) {
                pos += (size_t)w;
            }
        }
        closedir(d);
    }
    host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] /dev/usb nodes: %s",
                    nodes[0] ? nodes : "(unavailable)");

    DIR *fd_dir = opendir("/proc/self/fd");
    if (!fd_dir) return;
    int fdc = 0;
    struct dirent *de;
    while ((de = readdir(fd_dir)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char lp[96], dst[256];
        snprintf(lp, sizeof(lp), "/proc/self/fd/%.32s", de->d_name);
        ssize_t n = readlink(lp, dst, sizeof(dst) - 1u);
        if (n > 0) {
            dst[n] = '\0';
            if (strncmp(dst, "/dev/usb/", 9u) == 0) {
                fdc++;
                host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] self fd %s -> %s", de->d_name, dst);
            }
        }
    }
    closedir(fd_dir);
    if (fdc == 0) {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] self /dev/usb fds: (none)");
    }
}

static void dump_otg_ioctl_state(int otg_fd, const char *tag, uint8_t *out_role, uint32_t out_state[2],
                                 int log_fd, int log_fd2, zvp_usb_host_log_fn_t log_fn)
{
    uint8_t role = 0xFFu;
    uint32_t state[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
    errno = 0;
    int r_rc = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_GET_ROLE, (uintptr_t)&role);
    int r_err = (r_rc < 0) ? errno : 0;
    errno = 0;
    int s_rc = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_GET_STATE, (uintptr_t)state);
    int s_err = (s_rc < 0) ? errno : 0;
    if (out_role && r_rc == 0) *out_role = role;
    if (out_state && s_rc == 0) {
        out_state[0] = state[0];
        out_state[1] = state[1];
    }
    host_probe_logf(log_fd, log_fd2, log_fn,
                    "[usb_host] otg_state(%s): role_rc=%d(e=%d) role=%u | st_rc=%d(e=%d) st=[%u, %u]",
                    tag, r_rc, r_err, (unsigned)role,
                    s_rc, s_err, (unsigned)state[0], (unsigned)state[1]);
}

/* 按 libInfraUsbCmn.so CUsbSvc::stop_gadget(0xad8c) 顺序停用 Gadget */
static int stop_gadget_via_gadgetcore(int log_fd, int log_fd2, zvp_usb_host_log_fn_t log_fn)
{
    bool owned = false;
    int gfd = find_self_fd_by_path(ZVP_USB_GADGETCORE_DEV);
    if (gfd >= 0) {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] reused existing %s fd=%d",
                        ZVP_USB_GADGETCORE_DEV, gfd);
    } else {
        errno = 0;
        gfd = open(ZVP_USB_GADGETCORE_DEV, O_RDWR);
        if (gfd < 0) {
            int e = errno;
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] open %s failed: errno=%d (%s)",
                            ZVP_USB_GADGETCORE_DEV, e, strerror(e));
            return -e;
        }
        owned = true;
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] opened new %s fd=%d",
                        ZVP_USB_GADGETCORE_DEV, gfd);
    }

    errno = 0;
    int r_stop = raw_ioctl(gfd, ZVP_USB_GADGET_IOCTL_STOP, 0u);
    int e_stop = (r_stop < 0) ? errno : 0;
    errno = 0;
    int r_dis = raw_ioctl(gfd, ZVP_USB_GADGET_IOCTL_DISABLE, 0u);
    int e_dis = (r_dis < 0) ? errno : 0;
    if (owned) {
        close(gfd);
    }
    host_probe_logf(log_fd, log_fd2, log_fn,
                    "[usb_host] gadgetcore STOP(0xE204)=%d(e=%d) DISABLE(0xE202)=%d(e=%d)",
                    r_stop, e_stop, r_dis, e_dis);
    if (r_stop < 0) return -e_stop;
    if (r_dis < 0) return -e_dis;
    return 0;
}

/* 按 usb_current.ko(0x294) 与 CUsbSvc::createHost(0xc7c8) 切换电流模式 */
static int set_usb_cur_mode(bool host_on, int log_fd, int log_fd2, zvp_usb_host_log_fn_t log_fn)
{
    errno = 0;
    int cfd = open(ZVP_USB_CUR_DEV, O_RDWR);
    if (cfd < 0) {
        int e = errno;
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] open %s failed: errno=%d (%s)",
                        ZVP_USB_CUR_DEV, e, strerror(e));
        return -e;
    }
    uint32_t req = host_on ? ZVP_USB_CUR_IOCTL_HOST_ON : ZVP_USB_CUR_IOCTL_HOST_OFF;
    errno = 0;
    int rc = raw_ioctl(cfd, req, 0u);
    int err = (rc < 0) ? errno : 0;
    close(cfd);
    host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] cur ioctl(0x%04X)=%d(e=%d %s)",
                    (unsigned)req, rc, err, err ? strerror(err) : "ok");
    return (rc == 0) ? 0 : -err;
}

static void dump_dmesg_usb_lines(int log_fd, int log_fd2)
{
    if (log_fd < 0 && log_fd2 < 0) return;
#ifdef __NR_syslog
    char *kbuf = (char *)calloc(1u, 16384u);
    if (!kbuf) return;
    int n = (int)syscall(__NR_syslog, 3 /* SYSLOG_ACTION_READ_ALL */, kbuf, 16383);
    if (n > 0) {
        kbuf[n] = '\0';
        const char *hdr = "\n--- kernel dmesg tail (USB/xHCI/OTG/SCSI) ---\n";
        if (log_fd >= 0) (void)write(log_fd, hdr, strlen(hdr));
        if (log_fd2 >= 0) (void)write(log_fd2, hdr, strlen(hdr));
        const char *p = kbuf;
        while (*p) {
            const char *eol = strchr(p, '\n');
            size_t len = eol ? (size_t)(eol - p) : strlen(p);
            if (len > 0u) {
                char line[512];
                size_t cpy = (len < sizeof(line) - 2u) ? len : (sizeof(line) - 2u);
                memcpy(line, p, cpy);
                line[cpy] = '\0';
                if (strstr(line, "usb") || strstr(line, "USB") ||
                    strstr(line, "xhci") || strstr(line, "otg") ||
                    strstr(line, "fusb") || strstr(line, "scsi") ||
                    strstr(line, "sd ") || strstr(line, "VBUS") ||
                    strstr(line, "vbus")) {
                    line[cpy] = '\n';
                    if (log_fd >= 0) (void)write(log_fd, line, cpy + 1u);
                    if (log_fd2 >= 0) (void)write(log_fd2, line, cpy + 1u);
                }
            }
            if (!eol) break;
            p = eol + 1;
        }
    }
    free(kbuf);
#endif
}

#endif /* !ZVP_HOST_TEST */

int zvp_usb_host_run_probe(zvp_usb_host_probe_t *st, zvp_usb_host_log_fn_t log_fn)
{
    if (!st) return -1;
    st->probed = true;

#if defined(ZVP_HOST_TEST)
    st->kmods_loaded = true;
    st->host_switched = false;
    st->last_otg_rc = 0;
    snprintf(st->log_path, sizeof(st->log_path), "/tmp/zve10_usb_host_probe.log");
    (void)zvp_usb_host_format_summary(st, 0, st->status_line, sizeof(st->status_line));
    (void)log_fn;
    return 0;
#else
    int log_fd = -1;
    int log_fd2 = open("/log/zvp_usb_host_probe.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    const char *cand_logs[2] = { "/mnt/sd/zve10_usb_host_probe.log", "/tmp/zve10_usb_host_probe.log" };
    for (int i = 0; i < 2; i++) {
        log_fd = open(cand_logs[i], O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (log_fd >= 0) {
            snprintf(st->log_path, sizeof(st->log_path), "%s", cand_logs[i]);
            break;
        }
    }

    host_probe_logf(log_fd, log_fd2, log_fn, "=== ZV-E10 USB Host SSD Probe Begin ===");

    /* 0. 记录当前 OTG / BusPower / 节点 / 原厂 fd / iomem / IRQ 快照明细 */
    char otg_before[128] = "";
    if (read_text_file("/proc/usb_otg", otg_before, sizeof(otg_before))) {
        trim_ascii(otg_before);
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] /proc/usb_otg (before): %s", otg_before);
    }
    char bp_buf[1024];
    if (read_text_file("/proc/udm/usb_buspwr", bp_buf, sizeof(bp_buf))) {
        trim_ascii(bp_buf);
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] /proc/udm/usb_buspwr:\n%s", bp_buf);
    }
    dump_usb_dev_nodes_and_fds(log_fd, log_fd2, log_fn);
    dump_filtered_proc_lines("/proc/iomem", "iomem (USB/OTG/xHCI)", log_fd, log_fd2, log_fn);
    dump_filtered_proc_lines("/proc/interrupts", "interrupts (USB/OTG/xHCI)", log_fd, log_fd2, log_fn);

    /* 1. 检查内核文件系统与当前已加载模块 */
    char fs_buf[2048];
    if (read_text_file("/proc/filesystems", fs_buf, sizeof(fs_buf))) {
        st->fs_mask = zvp_usb_host_parse_filesystems(fs_buf);
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] /proc/filesystems mask=0x%x (vfat=%d exfat=%d msdos=%d)",
                        (unsigned)st->fs_mask,
                        (st->fs_mask & ZVP_USB_HOST_FS_VFAT) ? 1 : 0,
                        (st->fs_mask & ZVP_USB_HOST_FS_EXFAT) ? 1 : 0,
                        (st->fs_mask & ZVP_USB_HOST_FS_MSDOS) ? 1 : 0);
    }

    char mod_buf[16384];
    (void)read_text_file("/proc/modules", mod_buf, sizeof(mod_buf));

    /* 2. 按 libInfraUsbCmn.so 顺序加载 USB 3.0 xHCI 与 Storage 驱动栈 */
    const char *mods[7] = {
        "usbcore",
        "xhci-hcd",
        "usb_current",
        "scsi_mod",
        "scsi_wait_scan",
        "sd_mod",
        "usb-storage",
    };
    for (int i = 0; i < 7; i++) {
        (void)probe_insmod_file(mods[i], log_fd, log_fd2, log_fn, mod_buf);
    }
    (void)read_text_file("/proc/modules", mod_buf, sizeof(mod_buf));
    st->kmods_loaded = zvp_usb_host_proc_has_module(mod_buf, "usbcore") &&
                       zvp_usb_host_proc_has_module(mod_buf, "xhci_hcd") &&
                       zvp_usb_host_proc_has_module(mod_buf, "usb_storage");

    /* 3. 按原厂 CUsbSvc::stop_gadget -> createHost 顺序执行切换与只读状态诊断 */
    bool otg_fd_owned = false;
    int otg_fd = find_self_fd_by_path(ZVP_USB_OTGCORE_DEV);
    if (otg_fd >= 0) {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] reused existing %s fd=%d",
                        ZVP_USB_OTGCORE_DEV, otg_fd);
    } else {
        otg_fd = open(ZVP_USB_OTGCORE_DEV, O_RDWR);
        if (otg_fd >= 0) {
            otg_fd_owned = true;
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] opened new %s fd=%d",
                            ZVP_USB_OTGCORE_DEV, otg_fd);
        }
    }

    if (otg_fd >= 0) {
        dump_otg_ioctl_state(otg_fd, "before", &st->otg_role_before, st->otg_state_before,
                             log_fd, log_fd2, log_fn);
    }

    /* 3a. 停用原厂 Gadget (E204 + E202) */
    st->last_gadget_rc = stop_gadget_via_gadgetcore(log_fd, log_fd2, log_fn);
    st->gadget_stopped = (st->last_gadget_rc == 0);
    usleep(100000u);

    char otg_mid[128] = "";
    if (read_text_file("/proc/usb_otg", otg_mid, sizeof(otg_mid))) {
        trim_ascii(otg_mid);
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] /proc/usb_otg (after gadget stop): %s", otg_mid);
    }

    /* 3b. 仅探测 /dev/usb/usbcore 节点可达性（不向 /dev/usb/event 盲塞未管理的回调指针） */
    int ufd = find_self_fd_by_path(ZVP_USB_USBCORE_DEV);
    if (ufd >= 0) {
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] %s already open by process fd=%d",
                        ZVP_USB_USBCORE_DEV, ufd);
    } else {
        errno = 0;
        ufd = open(ZVP_USB_USBCORE_DEV, O_RDWR);
        if (ufd >= 0) {
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] %s open probe OK (fd=%d)",
                            ZVP_USB_USBCORE_DEV, ufd);
            close(ufd);
        } else {
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] %s open probe failed: errno=%d (%s)",
                            ZVP_USB_USBCORE_DEV, errno, strerror(errno));
        }
    }

    /* 3c. 切换 OTG Host 模式（SET_SPEED=SuperSpeed -> HOST；若 EBUSY 则 STOP 后重试） */
    if (otg_fd < 0) {
        st->last_otg_rc = -errno;
        st->host_switched = false;
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] %s unavailable: %s",
                        ZVP_USB_OTGCORE_DEV, strerror(errno));
    } else {
        dump_otg_ioctl_state(otg_fd, "after_gadget_stop", NULL, NULL,
                             log_fd, log_fd2, log_fn);
        uint8_t spd = 5u; /* SuperSpeed */
        int s_rc = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_SET_SPEED, (uintptr_t)&spd);
        int s_err = (s_rc < 0) ? errno : 0;
        errno = 0;
        int h_rc = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_HOST, 0u);
        int h_err = (h_rc < 0) ? errno : 0;
        if (h_rc < 0 && h_err == EBUSY) {
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] otg HOST returned EBUSY, retrying after STOP(0xE304)...");
            int stop_rc = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_STOP, 0u);
            host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] otg STOP -> %d (errno=%d)", stop_rc, errno);
            usleep(100000u);
            dump_otg_ioctl_state(otg_fd, "after_stop", NULL, NULL, log_fd, log_fd2, log_fn);
            errno = 0;
            h_rc = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_HOST, 0u);
            h_err = (h_rc < 0) ? errno : 0;
        }
        st->last_otg_rc = (h_rc == 0) ? 0 : -h_err;
        st->host_switched = (h_rc == 0);
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] otg set_spd=%d(e=%d) host_ioctl=%d(e=%d)",
                        s_rc, s_err, h_rc, h_err);
    }

    /* 3d. 按 CUsbSvc::createHost(0xc7c8) 切换 /dev/usb/cur Host 电流控制 */
    st->last_cur_rc = set_usb_cur_mode(true, log_fd, log_fd2, log_fn);
    st->cur_host_enabled = (st->last_cur_rc == 0);

    /* 4. 轮询等待最多 3.0s 让 Hub + xHCI + SCSI 枚举 U盘/SSD，并扫描 sysfs 与 /dev/sd* */
    for (int t = 0; t < 12; t++) {
        usleep(250000u);
        if (access("/dev/sda", F_OK) == 0 || access("/sys/block/sda/size", F_OK) == 0) {
            break;
        }
    }
    if (otg_fd >= 0) {
        dump_otg_ioctl_state(otg_fd, "after", &st->otg_role_after, st->otg_state_after,
                             log_fd, log_fd2, log_fn);
        if (otg_fd_owned) {
            close(otg_fd);
        }
    }
    char otg_after[128] = "";
    if (read_text_file("/proc/usb_otg", otg_after, sizeof(otg_after))) {
        trim_ascii(otg_after);
        host_probe_logf(log_fd, log_fd2, log_fn, "[usb_host] /proc/usb_otg (after): %s", otg_after);
    }
    scan_sys_usb_devices(st, log_fd, log_fd2, log_fn);
    scan_sd_blocks_and_mount(st, log_fd, log_fd2, log_fn);
    dump_dmesg_usb_lines(log_fd, log_fd2);

    (void)zvp_usb_host_format_summary(st, 0, st->status_line, sizeof(st->status_line));
    host_probe_logf(log_fd, log_fd2, log_fn, "=== Probe Done: %s ===", st->status_line);
    if (log_fd >= 0) {
        fsync(log_fd);
        close(log_fd);
    }
    if (log_fd2 >= 0) {
        fsync(log_fd2);
        close(log_fd2);
    }
    return st->ssd_block_found ? 0 : -1;
#endif
}

int zvp_usb_host_restore_gadget(zvp_usb_host_probe_t *st, zvp_usb_host_log_fn_t log_fn)
{
    if (!st) return -1;
#if defined(ZVP_HOST_TEST)
    st->host_switched = false;
    (void)log_fn;
    return 0;
#else
    int r_cur = set_usb_cur_mode(false, -1, -1, log_fn);
    st->cur_host_enabled = false;
    bool owned = false;
    int otg_fd = find_self_fd_by_path(ZVP_USB_OTGCORE_DEV);
    if (otg_fd < 0) {
        otg_fd = open(ZVP_USB_OTGCORE_DEV, O_RDWR);
        if (otg_fd < 0) {
            return -errno;
        }
        owned = true;
    }
    int r1 = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_STOP, 0u);
    usleep(50000u);
    int r2 = raw_ioctl(otg_fd, ZVP_USB_OTG_IOCTL_GADGET, 0u);
    int err = (r2 < 0) ? errno : 0;
    if (owned) {
        close(otg_fd);
    }
    st->host_switched = false;
    if (log_fn) {
        char msg[128];
        snprintf(msg, sizeof(msg), "[usb_host] restore gadget cur=%d stop=%d gadget=%d(e=%d)",
                 r_cur, r1, r2, err);
        log_fn(msg);
    }
    return (r2 == 0) ? 0 : -err;
#endif
}
