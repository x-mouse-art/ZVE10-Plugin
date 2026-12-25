#define _GNU_SOURCE
#include "zvp_usb_rec.h"
#include "zvp_color_shm.h"
#include "zvp_craw.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(ZVP_HOST_TEST)
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
__asm__(".symver dlopen, dlopen@GLIBC_2.4");
__asm__(".symver dlsym, dlsym@GLIBC_2.4");
#endif

static inline void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#if !defined(ZVP_HOST_TEST)
static void usb_rec_logf(const zvp_usb_rec_ctx_t *ctx, const char *fmt, ...)
{
    if (!ctx || !ctx->log_fn || !fmt) {
        return;
    }
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ctx->log_fn(buf);
}
#endif

bool zvp_usb_rec_is_custom_opcode(uint16_t opcode)
{
    return (opcode == ZVP_USB_REC_OP_INFO ||
            opcode == ZVP_USB_REC_OP_BENCH ||
            opcode == ZVP_USB_REC_OP_START ||
            opcode == ZVP_USB_REC_OP_STOP ||
            opcode == ZVP_USB_REC_OP_PULL ||
            opcode == ZVP_USB_REC_OP_DBG_DUMP ||
            opcode == ZVP_USB_REC_OP_PULL_BATCH ||
            opcode == ZVP_USB_REC_OP_COLOR_SHM ||
            opcode == ZVP_USB_REC_OP_REC_CTRL);
}

bool zvp_usb_rec_parse_cmd(const uint8_t *buf, uint32_t len,
                           uint16_t *out_opcode, uint32_t *out_tid,
                           uint32_t *out_p0, uint32_t *out_p1)
{
    if (!buf || len < 12u) {
        return false;
    }
    uint32_t clen = rd_le32(buf);
    uint16_t ctype = rd_le16(buf + 4);
    uint16_t opcode = rd_le16(buf + 6);
    uint32_t tid = rd_le32(buf + 8);
    if (ctype != ZVP_USB_REC_PTP_TYPE_CMD || clen < 12u || clen > len) {
        return false;
    }
    if (opcode < 0x9F00u || opcode > 0x9FFFu) {
        return false;
    }
    if (out_opcode) *out_opcode = opcode;
    if (out_tid) *out_tid = tid;
    if (out_p0) *out_p0 = (clen >= 16u) ? rd_le32(buf + 12) : 0u;
    if (out_p1) *out_p1 = (clen >= 20u) ? rd_le32(buf + 16) : 0u;
    return true;
}

uint32_t zvp_usb_rec_calc_chunk_size(uint32_t dma_avail, uint32_t req_chunk,
                                     uint32_t max_packet_bytes)
{
    if (dma_avail < 4096u) {
        return dma_avail;
    }
    uint32_t chunk = (req_chunk >= 4096u && req_chunk <= dma_avail) ? req_chunk : dma_avail;
    /* 避开 max_packet (1024 B) 整数倍，防止中间分片触发 sicd_data_write 自动追加 ZLP */
    if (max_packet_bytes > 0u && chunk > max_packet_bytes && (chunk % max_packet_bytes) == 0u) {
        uint32_t trim = max_packet_bytes / 2u;
        if (trim == 0u) trim = 1u;
        if (chunk > trim + 12u) {
            chunk -= trim;
        }
    }
    return chunk;
}

uint32_t zvp_usb_rec_calc_half_chunk_size(uint32_t tx_cap)
{
    if (tx_cap < 4096u) {
        return 0u;
    }
    uint32_t half = (tx_cap / 2u) & ~63u;
    if ((half % ZVP_USB_REC_MAX_PACKET) == 0u) {
        if (half > 512u + 64u) {
            half -= 512u;
        }
    }
    return (half >= 2048u) ? half : 0u;
}

void zvp_usb_rec_build_ptp_hdr(uint8_t out12[12], uint32_t container_len,
                               uint16_t type, uint16_t code, uint32_t tid)
{
    if (!out12) return;
    wr_le32(out12 + 0, container_len);
    wr_le16(out12 + 4, type);
    wr_le16(out12 + 6, code);
    wr_le32(out12 + 8, tid);
}

void zvp_usb_rec_build_info_payload(uint8_t out24[24],
                                    uint32_t dma_size, uint32_t max_chunk,
                                    uint32_t craw_slots, uint32_t craw_stride,
                                    uint32_t flags)
{
    if (!out24) return;
    wr_le32(out24 + 0, ZVP_USB_REC_BENCH_MAGIC);
    wr_le32(out24 + 4, dma_size);
    wr_le32(out24 + 8, max_chunk);
    wr_le32(out24 + 12, craw_slots);
    wr_le32(out24 + 16, craw_stride);
    wr_le32(out24 + 20, flags);
}

void zvp_usb_rec_build_frame_hdr(uint8_t out52[52],
                                 const zvp_usb_rec_frame_hdr_t *hdr)
{
    if (!out52 || !hdr) return;
    wr_le32(out52 + 0, hdr->magic ? hdr->magic : ZVP_USB_REC_FRAME_MAGIC);
    wr_le32(out52 + 4, hdr->rec_state);
    wr_le32(out52 + 8, hdr->mode);
    wr_le32(out52 + 12, hdr->width);
    wr_le32(out52 + 16, hdr->height);
    wr_le32(out52 + 20, hdr->enc_type);
    wr_le32(out52 + 24, hdr->frame_seq);
    wr_le32(out52 + 28, hdr->drop_seq);
    wr_le32(out52 + 32, hdr->write_seq);
    wr_le32(out52 + 36, hdr->slot_count);
    wr_le32(out52 + 40, hdr->frame_bytes);
    wr_le32(out52 + 44, hdr->audio_bytes);
    wr_le32(out52 + 48, hdr->layout_flags);
}

uint32_t zvp_usb_rec_calc_packed12_bytes(uint32_t width, uint32_t height)
{
    uint64_t pixels = (uint64_t)width * (uint64_t)height;
    uint64_t packed = (pixels * 3ULL + 1ULL) / 2ULL;
    uint64_t aligned = (packed + 31ULL) & ~31ULL;
    if (aligned > 0xFFFFFFFFULL) {
        return 0u;
    }
    return (uint32_t)aligned;
}

static void pack_bayer12_words_raw(uint32_t *dst32, const uint32_t *src32, uint32_t groups8, uint8_t rshift)
{
    if (rshift == 0u) {
        for (uint32_t g = 0u; g < groups8; g++) {
#if defined(__GNUC__)
            __builtin_prefetch(src32 + 16, 0, 0);
#endif
            uint32_t w0 = src32[0];
            uint32_t w1 = src32[1];
            uint32_t w2 = src32[2];
            uint32_t w3 = src32[3];
            src32 += 4;

            uint32_t v0 = (w0 & 0x0FFFu) | (((w0 >> 16) & 0x0FFFu) << 12);
            uint32_t v1 = (w1 & 0x0FFFu) | (((w1 >> 16) & 0x0FFFu) << 12);
            uint32_t v2 = (w2 & 0x0FFFu) | (((w2 >> 16) & 0x0FFFu) << 12);
            uint32_t v3 = (w3 & 0x0FFFu) | (((w3 >> 16) & 0x0FFFu) << 12);

            dst32[0] = v0 | (v1 << 24);
            dst32[1] = (v1 >> 8) | (v2 << 16);
            dst32[2] = (v2 >> 16) | (v3 << 8);
            dst32 += 3;
        }
    } else {
        uint8_t rs = rshift & 0x0Fu;
        for (uint32_t g = 0u; g < groups8; g++) {
#if defined(__GNUC__)
            __builtin_prefetch(src32 + 16, 0, 0);
#endif
            uint32_t w0 = src32[0];
            uint32_t w1 = src32[1];
            uint32_t w2 = src32[2];
            uint32_t w3 = src32[3];
            src32 += 4;

            uint32_t p0 = ((w0 & 0xFFFFu) >> rs) & 0x0FFFu;
            uint32_t p1 = ((w0 >> 16) >> rs) & 0x0FFFu;
            uint32_t p2 = ((w1 & 0xFFFFu) >> rs) & 0x0FFFu;
            uint32_t p3 = ((w1 >> 16) >> rs) & 0x0FFFu;
            uint32_t p4 = ((w2 & 0xFFFFu) >> rs) & 0x0FFFu;
            uint32_t p5 = ((w2 >> 16) >> rs) & 0x0FFFu;
            uint32_t p6 = ((w3 & 0xFFFFu) >> rs) & 0x0FFFu;
            uint32_t p7 = ((w3 >> 16) >> rs) & 0x0FFFu;

            uint32_t v0 = p0 | (p1 << 12);
            uint32_t v1 = p2 | (p3 << 12);
            uint32_t v2 = p4 | (p5 << 12);
            uint32_t v3 = p6 | (p7 << 12);

            dst32[0] = v0 | (v1 << 24);
            dst32[1] = (v1 >> 8) | (v2 << 16);
            dst32[2] = (v2 >> 16) | (v3 << 8);
            dst32 += 3;
        }
    }
}

uint32_t zvp_usb_rec_pack_bayer12(uint8_t *dst, const uint16_t *src,
                                  uint32_t pixel_count, uint8_t rshift)
{
    if (!dst || !src || pixel_count == 0u) {
        return 0u;
    }
    uint32_t raw_bytes = (uint32_t)(((uint64_t)pixel_count * 3ULL + 1ULL) / 2ULL);
    uint32_t aligned_bytes = (raw_bytes + 31u) & ~31u;
    uint32_t i = 0u;
    uint32_t di = 0u;
    uint8_t rs = rshift & 0x0Fu;

    if ((((uintptr_t)dst & 3u) == 0u) && (((uintptr_t)src & 3u) == 0u) && pixel_count >= 8u) {
        uint32_t groups8 = pixel_count / 8u;
        pack_bayer12_words_raw((uint32_t *)(void *)dst, (const uint32_t *)(const void *)src, groups8, rs);
        i = groups8 * 8u;
        di = groups8 * 12u;
    }
    for (; i + 1u < pixel_count; i += 2u) {
        uint32_t p0 = ((uint32_t)src[i] >> rs) & 0x0FFFu;
        uint32_t p1 = ((uint32_t)src[i + 1u] >> rs) & 0x0FFFu;
        dst[di++] = (uint8_t)(p0 & 0xFFu);
        dst[di++] = (uint8_t)(((p0 >> 8) & 0x0Fu) | ((p1 & 0x0Fu) << 4));
        dst[di++] = (uint8_t)((p1 >> 4) & 0xFFu);
    }
    if (i < pixel_count) {
        uint32_t p0 = ((uint32_t)src[i] >> rs) & 0x0FFFu;
        dst[di++] = (uint8_t)(p0 & 0xFFu);
        dst[di++] = (uint8_t)((p0 >> 8) & 0x0Fu);
    }
    while (di < aligned_bytes) {
        dst[di++] = 0u;
    }
    return aligned_bytes;
}

#if !defined(ZVP_HOST_TEST)

static void usb_rec_fast_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
#if defined(__arm__)
    if ((((uintptr_t)d & 3u) == 0u) && (((uintptr_t)s & 3u) == 0u) && len >= 64u) {
        size_t blocks = len / 32u;
        __asm__ __volatile__(
            "1:\n\t"
            "pld [%[s], #256]\n\t"
            "ldmia %[s]!, {r2, r3, r4, r5, r6, r8, r10, ip}\n\t"
            "stmia %[d]!, {r2, r3, r4, r5, r6, r8, r10, ip}\n\t"
            "subs %[cnt], %[cnt], #1\n\t"
            "bne 1b\n\t"
            : [d] "+r" (d), [s] "+r" (s), [cnt] "+r" (blocks)
            :
            : "r2", "r3", "r4", "r5", "r6", "r8", "r10", "ip", "cc", "memory"
        );
        len &= 31u;
    }
#endif
    if (len > 0u) {
        memcpy(d, s, len);
    }
}

typedef int (*zvp_usb_fn_pthread_create_t)(pthread_t *, const pthread_attr_t *,
                                           void *(*)(void *), void *);
typedef int (*zvp_usb_fn_pthread_join_t)(pthread_t, void **);

typedef struct zvp_usb_rec_sync {
    pthread_mutex_t mu;
    pthread_cond_t  job_cv;
    pthread_cond_t  send_cv;
    pthread_cond_t  mode_cv;
    uint64_t        poll_now_ms;
    uint64_t        send_deadline_ms;
    bool            send_waiting;
    uint64_t        mode_deadline_ms;
    bool            mode_req_pending;
    bool            mode_req_done;
    uint32_t        mode_req_val;
    int32_t         mode_req_rc;

    /* 持久化 /dev/mem 映射：控制页使用 O_SYNC 保证原子实时性，帧数据环使用无 O_SYNC 的 Cached 映射提速 */
    int             mem_fd;
    int             ring_mem_fd;
    uint8_t        *ring_map_va;
    uint32_t        ring_map_pa;
    uint32_t        ring_map_len;
    volatile uint8_t *shm_map_va;
    volatile uint8_t *dbg_map_va;
    volatile uint8_t *adf_map_va;
    volatile uint8_t *color_shm_map_va;
    uint8_t        *audio_map_va;
    uint32_t        audio_map_pa;
    uint32_t        audio_map_len;
    uint8_t         prev_copy_ms;
    uint8_t         prev_usb_ms;
    uint8_t         audio_tmp[65536];
} zvp_usb_rec_sync_t;

static void *resolve_pthread_sym(const char *name)
{
    void *fn = dlsym(RTLD_DEFAULT, name);
    if (!fn) {
        void *h = dlopen("libpthread.so.0", RTLD_LAZY);
        if (h) fn = dlsym(h, name);
    }
    return fn;
}

static zvp_usb_rec_ctx_t *g_active_usb_rec = NULL;
static volatile uint32_t g_usb_rec_extra_shm_flags = 0u;

static uintptr_t fix_dyn_ptr(uintptr_t val, uintptr_t base)
{
    return (val != 0u && val < base) ? (base + val) : val;
}

static bool patch_got_word(uintptr_t *slot, uintptr_t new_val)
{
    if (!slot) return false;
    uintptr_t page = ((uintptr_t)slot) & ~(uintptr_t)4095u;
    if (mprotect((void *)page, 4096u, PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    __atomic_store_n(slot, new_val, __ATOMIC_RELEASE);
    return true;
}

typedef struct libptp_got_scan {
    bool found_libptp;
    uintptr_t base;
    uintptr_t end;
    uintptr_t *slot_get_buffer;
    uintptr_t *slot_recv_data;
    uintptr_t *slot_send_data;
    uintptr_t *slot_close;
} libptp_got_scan_t;

typedef struct ptpt_sym_search {
    const char *sym_name;
    void *found_addr;
} ptpt_sym_search_t;

static int find_ptpt_sym_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    ptpt_sym_search_t *s = (ptpt_sym_search_t *)data;
    if (!info || !info->dlpi_name || info->dlpi_name[0] == '\0') {
        return 0;
    }
    /* 只检查含 Ptp / Usb 关键字的非 libptp 共享库 */
    if (strstr(info->dlpi_name, "libptp.so") != NULL) {
        return 0;
    }
    if (strstr(info->dlpi_name, "Ptp") == NULL &&
        strstr(info->dlpi_name, "ptp") == NULL &&
        strstr(info->dlpi_name, "Usb") == NULL &&
        strstr(info->dlpi_name, "usb") == NULL) {
        return 0;
    }
    void *h = dlopen(info->dlpi_name, RTLD_LAZY | RTLD_NOLOAD);
    if (!h) {
        return 0;
    }
    void *sym = dlsym(h, s->sym_name);
    dlclose(h);
    if (sym) {
        s->found_addr = sym;
        return 1;
    }
    return 0;
}

static uintptr_t resolve_ptpt_sym(const char *sym_name, uintptr_t *slot,
                                  uintptr_t libptp_base, uintptr_t libptp_end)
{
    void *sym = dlsym(RTLD_DEFAULT, sym_name);
    if (sym) {
        uintptr_t addr = (uintptr_t)sym;
        if (addr < libptp_base || addr >= libptp_end) {
            return addr;
        }
    }
    ptpt_sym_search_t sr = { sym_name, NULL };
    dl_iterate_phdr(find_ptpt_sym_cb, &sr);
    if (sr.found_addr) {
        return (uintptr_t)sr.found_addr;
    }
    if (slot) {
        uintptr_t cur = *slot;
        /* 若 GOT 槽位已经完成延迟绑定（指向 libptp 地址区间之外），也可直接采用 */
        if (cur != 0u && (cur < libptp_base || cur >= libptp_end)) {
            return cur;
        }
    }
    return 0u;
}

static int scan_libptp_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    libptp_got_scan_t *res = (libptp_got_scan_t *)data;
    if (!info || !info->dlpi_name || strstr(info->dlpi_name, "libptp.so") == NULL) {
        return 0;
    }

    res->found_libptp = true;
    res->base = (uintptr_t)info->dlpi_addr;
    res->end = res->base;
    const Elf32_Dyn *dyn = NULL;
    for (Elf32_Half i = 0; i < info->dlpi_phnum; ++i) {
        if (info->dlpi_phdr[i].p_type == PT_LOAD) {
            uintptr_t seg_end = res->base + (uintptr_t)info->dlpi_phdr[i].p_vaddr +
                                (uintptr_t)info->dlpi_phdr[i].p_memsz;
            if (seg_end > res->end) {
                res->end = seg_end;
            }
        } else if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = (const Elf32_Dyn *)(res->base + info->dlpi_phdr[i].p_vaddr);
        }
    }
    if (!dyn) return 1;

    const char *strtab = NULL;
    const Elf32_Sym *symtab = NULL;
    const Elf32_Rel *jmprel = NULL;
    size_t pltrelsz = 0u;
    int pltrel_type = DT_REL;

    for (const Elf32_Dyn *d = dyn; d->d_tag != DT_NULL; ++d) {
        if (d->d_tag == DT_STRTAB) {
            strtab = (const char *)fix_dyn_ptr((uintptr_t)d->d_un.d_ptr, res->base);
        } else if (d->d_tag == DT_SYMTAB) {
            symtab = (const Elf32_Sym *)fix_dyn_ptr((uintptr_t)d->d_un.d_ptr, res->base);
        } else if (d->d_tag == DT_JMPREL) {
            jmprel = (const Elf32_Rel *)fix_dyn_ptr((uintptr_t)d->d_un.d_ptr, res->base);
        } else if (d->d_tag == DT_PLTRELSZ) {
            pltrelsz = (size_t)d->d_un.d_val;
        } else if (d->d_tag == DT_PLTREL) {
            pltrel_type = (int)d->d_un.d_val;
        }
    }

    if (!strtab || !symtab || !jmprel || pltrelsz == 0u || pltrel_type != DT_REL) {
        return 1;
    }

    size_t n_rel = pltrelsz / sizeof(Elf32_Rel);
    for (size_t i = 0u; i < n_rel; ++i) {
        if (ELF32_R_TYPE(jmprel[i].r_info) != R_ARM_JUMP_SLOT) {
            continue;
        }
        uint32_t sym_idx = ELF32_R_SYM(jmprel[i].r_info);
        const char *name = strtab + symtab[sym_idx].st_name;
        uintptr_t *slot = (uintptr_t *)(res->base + jmprel[i].r_offset);
        if (strcmp(name, "PTPT_get_buffer") == 0) {
            res->slot_get_buffer = slot;
        } else if (strcmp(name, "PTPT_recv_data") == 0) {
            res->slot_recv_data = slot;
        } else if (strcmp(name, "PTPT_send_data") == 0) {
            res->slot_send_data = slot;
        } else if (strcmp(name, "PTPT_close") == 0) {
            res->slot_close = slot;
        }
    }
    return 1;
}

static void proxy_getbuf_cb(void *va, uint32_t size, uint32_t pa)
{
    zvp_usb_rec_ctx_t *ctx = g_active_usb_rec;
    zvp_ptpt_getbuf_cb_t orig_cb = NULL;
    if (ctx) {
        ctx->dma_va = va;
        ctx->dma_size = size;
        ctx->dma_pa = pa;
        orig_cb = ctx->orig_getbuf_cb;
        usb_rec_logf(ctx, "[usb_rec] PTPT_get_buffer va=%p size=%u pa=0x%08x",
                     va, (unsigned)size, (unsigned)pa);
    }
    if (orig_cb) {
        orig_cb(va, size, pa);
    }
}

static int hook_ptpt_get_buffer(zvp_ptpt_getbuf_cb_t cb)
{
    zvp_usb_rec_ctx_t *ctx = g_active_usb_rec;
    if (!ctx || !ctx->orig_get_buffer) {
        return -1;
    }
    ctx->orig_getbuf_cb = cb;
    return ctx->orig_get_buffer(proxy_getbuf_cb);
}

static void proxy_send_cb(void *arg, int status)
{
    (void)arg;
    zvp_usb_rec_ctx_t *ctx = g_active_usb_rec;
    if (!ctx || !ctx->sync_state) return;
    zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
    pthread_mutex_lock(&sy->mu);
    ctx->send_status = status;
    ctx->send_done = true;
    pthread_cond_signal(&sy->send_cv);
    pthread_mutex_unlock(&sy->mu);
}

static void proxy_recv_cb(void *buf, int len, int status)
{
    zvp_usb_rec_ctx_t *ctx = g_active_usb_rec;
    if (!ctx) return;
    const uint8_t *cmd_ptr = (const uint8_t *)(buf ? buf : ctx->rx_buf);
    uint16_t opcode = 0u;
    uint32_t tid = 0u, p0 = 0u, p1 = 0u;
    if (status == 0 && cmd_ptr && len >= 12 &&
        zvp_usb_rec_parse_cmd(cmd_ptr, (uint32_t)len, &opcode, &tid, &p0, &p1) &&
        zvp_usb_rec_is_custom_opcode(opcode)) {
        zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
        if (sy) {
            pthread_mutex_lock(&sy->mu);
            ctx->job_opcode = opcode;
            ctx->job_tid = tid;
            ctx->job_p0 = p0;
            ctx->job_p1 = p1;
            ctx->job_pending = true;
            pthread_cond_signal(&sy->job_cv);
            pthread_mutex_unlock(&sy->mu);
            return;
        }
    }
    if (ctx->orig_recv_cb) {
        ctx->orig_recv_cb(buf, len, status);
    }
}

static int hook_ptpt_recv_data(void *buf, uint32_t max_len, zvp_ptpt_recv_cb_t cb)
{
    zvp_usb_rec_ctx_t *ctx = g_active_usb_rec;
    if (!ctx || !ctx->orig_recv_data) {
        return -1;
    }
    ctx->rx_buf = buf;
    ctx->rx_max_len = max_len;
    ctx->orig_recv_cb = cb;
    return ctx->orig_recv_data(buf, max_len, proxy_recv_cb);
}

static void usb_rec_free_maps(zvp_usb_rec_sync_t *sy)
{
    if (!sy) return;
    if (sy->ring_map_va && sy->ring_map_len > 0u) {
        munmap(sy->ring_map_va, sy->ring_map_len);
        sy->ring_map_va = NULL;
        sy->ring_map_pa = 0u;
        sy->ring_map_len = 0u;
    }
    if (sy->audio_map_va && sy->audio_map_len > 0u) {
        munmap(sy->audio_map_va, sy->audio_map_len);
        sy->audio_map_va = NULL;
        sy->audio_map_pa = 0u;
        sy->audio_map_len = 0u;
    }
    if (sy->shm_map_va) {
        munmap((void *)(uintptr_t)sy->shm_map_va, 4096u);
        sy->shm_map_va = NULL;
    }
    if (sy->dbg_map_va) {
        munmap((void *)(uintptr_t)sy->dbg_map_va, 4096u);
        sy->dbg_map_va = NULL;
    }
    if (sy->adf_map_va) {
        munmap((void *)(uintptr_t)sy->adf_map_va, 4096u);
        sy->adf_map_va = NULL;
    }
    if (sy->color_shm_map_va) {
        munmap((void *)(uintptr_t)sy->color_shm_map_va, ZVP_COLOR_SHM_SIZE);
        sy->color_shm_map_va = NULL;
    }
    if (sy->mem_fd >= 0) {
        close(sy->mem_fd);
        sy->mem_fd = -1;
    }
    if (sy->ring_mem_fd >= 0) {
        close(sy->ring_mem_fd);
        sy->ring_mem_fd = -1;
    }
}

static bool usb_rec_ensure_mem_maps(zvp_usb_rec_sync_t *sy)
{
    if (!sy) return false;
    if (sy->mem_fd < 0) {
        sy->mem_fd = open("/dev/mem", O_RDWR | O_SYNC);
        if (sy->mem_fd < 0) {
            return false;
        }
    }
    if (sy->ring_mem_fd < 0) {
        sy->ring_mem_fd = open("/dev/mem", O_RDONLY);
    }
    if (!sy->shm_map_va) {
        void *va = mmap(NULL, 4096u, PROT_READ | PROT_WRITE, MAP_SHARED,
                        sy->mem_fd, (off_t)(ZVP_CRAW_SHM_PA & ~0xFFFu));
        if (va == MAP_FAILED) return false;
        sy->shm_map_va = (volatile uint8_t *)va;
    }
    if (!sy->dbg_map_va) {
        void *va = mmap(NULL, 4096u, PROT_READ | PROT_WRITE, MAP_SHARED,
                        sy->mem_fd, (off_t)(ZVP_CRAW_DBG_PA & ~0xFFFu));
        if (va != MAP_FAILED) {
            sy->dbg_map_va = (volatile uint8_t *)va;
        }
    }
    if (!sy->adf_map_va) {
        void *va = mmap(NULL, 4096u, PROT_READ, MAP_SHARED,
                        sy->mem_fd, (off_t)(0x041FDD34u & ~0xFFFu));
        if (va != MAP_FAILED) {
            sy->adf_map_va = (volatile uint8_t *)va;
        }
    }
    return true;
}

static void usb_rec_sync_ext_rseq(zvp_usb_rec_sync_t *sy, uint32_t rseq, bool active)
{
    if (!sy) return;
    (void)usb_rec_ensure_mem_maps(sy);
    if (sy->dbg_map_va) {
        volatile uint32_t *ext = (volatile uint32_t *)(uintptr_t)(sy->dbg_map_va + ZVP_CRAW_USB_EXT_OFF);
        ext[0] = rseq;
        ext[1] = active ? ZVP_CRAW_USB_EXT_MAGIC : 0u;
        __sync_synchronize();
    }
}

static const uint8_t *usb_rec_map_ring(zvp_usb_rec_sync_t *sy, uint32_t pa, uint32_t len)
{
    int fd = (sy && sy->ring_mem_fd >= 0) ? sy->ring_mem_fd : (sy ? sy->mem_fd : -1);
    if (!sy || fd < 0 || pa == 0u || len == 0u) return NULL;
    if (sy->ring_map_va && sy->ring_map_pa == pa && sy->ring_map_len == len) {
        return sy->ring_map_va;
    }
    if (sy->ring_map_va && sy->ring_map_len > 0u) {
        munmap(sy->ring_map_va, sy->ring_map_len);
        sy->ring_map_va = NULL;
        sy->ring_map_pa = 0u;
        sy->ring_map_len = 0u;
    }
    void *va = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, (off_t)pa);
    if (va == MAP_FAILED) return NULL;
    sy->ring_map_va = (uint8_t *)va;
    sy->ring_map_pa = pa;
    sy->ring_map_len = len;
    return sy->ring_map_va;
}

static const uint8_t *usb_rec_map_audio(zvp_usb_rec_sync_t *sy, uint32_t pa, uint32_t len)
{
    int fd = (sy && sy->ring_mem_fd >= 0) ? sy->ring_mem_fd : (sy ? sy->mem_fd : -1);
    if (!sy || fd < 0 || pa == 0u || len == 0u) return NULL;
    if (sy->audio_map_va && sy->audio_map_pa == pa && sy->audio_map_len == len) {
        return sy->audio_map_va;
    }
    if (sy->audio_map_va && sy->audio_map_len > 0u) {
        munmap(sy->audio_map_va, sy->audio_map_len);
        sy->audio_map_va = NULL;
        sy->audio_map_pa = 0u;
        sy->audio_map_len = 0u;
    }
    uint32_t aligned_pa = pa & ~0xFFFu;
    uint32_t head_pad = pa - aligned_pa;
    void *va = mmap(NULL, head_pad + len, PROT_READ, MAP_SHARED, fd, (off_t)aligned_pa);
    if (va == MAP_FAILED) return NULL;
    sy->audio_map_va = (uint8_t *)va;
    sy->audio_map_pa = aligned_pa;
    sy->audio_map_len = head_pad + len;
    return (const uint8_t *)va + head_pad;
}

static uint32_t usb_rec_grab_audio(zvp_usb_rec_ctx_t *ctx, zvp_usb_rec_sync_t *sy,
                                   const zvp_craw_shm_t *shm,
                                   uint8_t *dst, uint32_t cap)
{
    if (!ctx || !sy || !sy->adf_map_va || !dst || cap < 4u) return 0u;
    uint32_t adf_off = (0x041FDD34u + 0x3Cu) & 0xFFFu;
    uint32_t adf[4];
    memcpy(adf, (const void *)(uintptr_t)(sy->adf_map_va + adf_off), sizeof(adf));
    uint32_t base = adf[0];
    uint32_t sz   = adf[1];
    uint32_t wp   = adf[2];
    if (base == 0u || sz < 6144u || sz > (8u * 1048576u) || wp < base || wp >= (base + sz)) {
        return 0u;
    }
    if (ctx->audio_ring_base != base || ctx->audio_ring_size != sz) {
        ctx->audio_ring_base = base;
        ctx->audio_ring_size = sz;
        if (shm && shm->audio_ptr >= base && shm->audio_ptr < (base + sz)) {
            ctx->audio_last_wp = shm->audio_ptr;
        } else {
            ctx->audio_last_wp = wp;
        }
    }
    if (wp == ctx->audio_last_wp) return 0u;

    const uint8_t *ring_base_va = usb_rec_map_audio(sy, base, sz);
    if (!ring_base_va) {
        ctx->audio_last_wp = wp;
        return 0u;
    }
    /* 回绕缓存页首可能与 base 偏移对齐，usb_rec_map_audio 按 aligned_pa 映射 */
    uint32_t ring_map_off = base - sy->audio_map_pa;
    const uint8_t *ava = sy->audio_map_va + ring_map_off;

    uint32_t last = ctx->audio_last_wp;
    uint32_t avail = (wp >= last) ? (wp - last) : ((base + sz - last) + (wp - base));
    if (avail > cap) {
        /* 仅抓取最近 cap 字节防止积压溢出 */
        uint32_t skip = avail - cap;
        uint32_t off = (last - base + skip) % sz;
        last = base + off;
        avail = cap;
    }
    if (avail == 0u) return 0u;

    if (last + avail <= base + sz) {
        memcpy(dst, ava + (last - base), avail);
    } else {
        uint32_t n1 = (base + sz) - last;
        memcpy(dst, ava + (last - base), n1);
        memcpy(dst + n1, ava, avail - n1);
    }
    ctx->audio_last_wp = wp;
    return avail;
}

static uint32_t usb_rec_build_flags(const zvp_usb_rec_ctx_t *ctx)
{
    uint32_t flags = (ctx->dma_va != NULL) ? 1u : 0u;
    if (ctx->stream_active) flags |= (1u << 1);
    if (ctx->craw) {
        if (ctx->craw->liro_installed) flags |= (1u << 2);
        if (ctx->craw->pool_allocated) flags |= (1u << 3);
        flags |= (((uint32_t)ctx->craw->mode & 0xFu) << 8);
#if !defined(ZVP_HOST_TEST)
        if (ctx->craw->ops.phys_read) {
            uint32_t mode_reg = 0u;
            if (ctx->craw->ops.phys_read(0xFC0A122Cu, &mode_reg, sizeof(mode_reg)) == 0) {
                flags |= ZVP_USB_REC_INFO_FLAG_MODE_VALID;
                if (mode_reg == 0x4BBu) {
                    flags |= ZVP_USB_REC_INFO_FLAG_MOVIE_HD30P;
                }
            }
        }
#endif
    }
    flags |= ZVP_USB_REC_INFO_FLAG_PACK12;
    return flags;
}

static int usb_rec_request_craw_mode(zvp_usb_rec_ctx_t *ctx, zvp_usb_rec_sync_t *sy,
                                     uint32_t req_mode)
{
    if (!ctx || !sy || !ctx->craw) return -1;
    pthread_mutex_lock(&sy->mu);
    sy->mode_req_val = req_mode;
    sy->mode_req_rc = 0;
    sy->mode_req_done = false;
    sy->mode_deadline_ms = sy->poll_now_ms + 3000u;
    sy->mode_req_pending = true;
    while (!sy->mode_req_done && !ctx->stop_req) {
        pthread_cond_wait(&sy->mode_cv, &sy->mu);
    }
    int rc = sy->mode_req_rc;
    pthread_mutex_unlock(&sy->mu);
    return rc;
}

static int hook_ptpt_close(void)
{
    zvp_usb_rec_ctx_t *ctx = g_active_usb_rec;
    zvp_fn_ptpt_close_t orig = ctx ? ctx->orig_close : NULL;
    if (ctx) {
        ctx->stream_active = false;
        if (ctx->craw) {
            ctx->craw->usb_stream_active = false;
        }
        if (ctx->sync_state) {
            zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
            pthread_mutex_lock(&sy->mu);
            ctx->send_status = -104;
            ctx->send_done = true;
            sy->send_waiting = false;
            sy->mode_req_pending = false;
            sy->mode_req_done = true;
            sy->mode_req_rc = -104;
            pthread_cond_broadcast(&sy->send_cv);
            pthread_cond_broadcast(&sy->mode_cv);
            pthread_mutex_unlock(&sy->mu);
        }
        ctx->dma_va = NULL;
        ctx->dma_size = 0u;
        ctx->dma_pa = 0u;
        ctx->rx_buf = NULL;
        ctx->rx_max_len = 0u;
    }
    return orig ? orig() : 0;
}

static void pick_tx_buffer(const zvp_usb_rec_ctx_t *ctx, uint8_t **out_tx, uint32_t *out_cap)
{
    /* 若已知完整 DMA 区且 rx_buf 位于其中：尽量释放剩余连续超大 TX DMA 空间 */
    if (ctx->dma_va && ctx->dma_size >= 8192u && ctx->rx_buf) {
        uintptr_t base = (uintptr_t)ctx->dma_va;
        uintptr_t rx   = (uintptr_t)ctx->rx_buf;
        uintptr_t mid  = base + (ctx->dma_size / 2u);
        if (rx == base && ctx->rx_max_len > 0u && ctx->rx_max_len <= (ctx->dma_size / 4u)) {
            /* 跳过 rx_buf 占用区域（对齐到 4KB）后，可将 ~7.93 MiB 全用于单块 DMA 发送 */
            uint32_t rx_guard = (ctx->rx_max_len + 4095u) & ~4095u;
            *out_tx = (uint8_t *)base + rx_guard;
            *out_cap = ctx->dma_size - rx_guard;
            return;
        }
        if (rx == base) {
            *out_tx = (uint8_t *)mid;
            *out_cap = ctx->dma_size - (uint32_t)(mid - base);
            return;
        }
        if (rx >= mid && rx < (base + ctx->dma_size)) {
            *out_tx = (uint8_t *)base;
            *out_cap = (uint32_t)(rx - base);
            return;
        }
    }
    if (ctx->rx_buf && ctx->rx_max_len >= 4096u) {
        *out_tx = (uint8_t *)ctx->rx_buf;
        *out_cap = ctx->rx_max_len;
        return;
    }
    *out_tx = (uint8_t *)ctx->dma_va;
    *out_cap = ctx->dma_size;
}

static int send_chunk_async_start(zvp_usb_rec_ctx_t *ctx, void *buf, uint32_t len)
{
    zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
    if (!ctx->orig_send_data || !sy || !buf || len == 0u) {
        return -1;
    }

    pthread_mutex_lock(&sy->mu);
    ctx->send_done = false;
    ctx->send_status = 0;
    sy->send_deadline_ms = sy->poll_now_ms + 4000u;
    sy->send_waiting = true;
    pthread_mutex_unlock(&sy->mu);

    int rc = ctx->orig_send_data(buf, 0u, len, proxy_send_cb);
    if (rc < 0) {
        pthread_mutex_lock(&sy->mu);
        sy->send_waiting = false;
        pthread_mutex_unlock(&sy->mu);
        usb_rec_logf(ctx, "[usb_rec] orig_send_data len=%u rc=%d", (unsigned)len, rc);
        return rc;
    }
    return 0;
}

static int send_chunk_async_wait(zvp_usb_rec_ctx_t *ctx)
{
    zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
    if (!sy) {
        return -1;
    }

    pthread_mutex_lock(&sy->mu);
    while (!ctx->send_done && !ctx->stop_req) {
        pthread_cond_wait(&sy->send_cv, &sy->mu);
    }
    sy->send_waiting = false;
    int st = ctx->send_status;
    pthread_mutex_unlock(&sy->mu);
    if (st == -110) {
        usb_rec_logf(ctx, "[usb_rec] send_cb timeout");
    }
    return (st < 0) ? st : 0;
}

static int send_chunk_sync(zvp_usb_rec_ctx_t *ctx, void *buf, uint32_t len)
{
    int rc = send_chunk_async_start(ctx, buf, len);
    if (rc != 0) {
        return rc;
    }
    return send_chunk_async_wait(ctx);
}

typedef struct usb_rec_pingpong {
    zvp_usb_rec_ctx_t *ctx;
    uint8_t *bufs[2];
    uint32_t cap;
    uint32_t used;
    uint32_t cur;
    bool use_async;
    bool inflight;
    uint64_t copy_ms_acc;
    uint64_t usb_wait_ms_acc;
    uint64_t (*mono_fn)(void);
} usb_rec_pingpong_t;

static void pingpong_init(usb_rec_pingpong_t *pp, zvp_usb_rec_ctx_t *ctx,
                          uint8_t *tx_buf, uint32_t tx_cap,
                          uint32_t max_frames, uint32_t total_container,
                          uint32_t req_chunk,
                          uint64_t (*mono_fn)(void))
{
    memset(pp, 0, sizeof(*pp));
    pp->ctx = ctx;
    pp->mono_fn = mono_fn;

    uint32_t half_cap = zvp_usb_rec_calc_half_chunk_size(tx_cap);
    if (half_cap >= 4096u && total_container > 65536u) {
        uint32_t chunk_cap = half_cap;
        if (max_frames == 1u && total_container <= half_cap && (total_container / 2u) >= 32768u) {
            /* 单帧小于半区时适度对半切分，确保单帧也能实现 CPU copy 与 USB DMA 重叠 */
            uint32_t split = ((total_container / 2u) + 63u) & ~63u;
            if ((split % ZVP_USB_REC_MAX_PACKET) == 0u && split > 512u + 64u) {
                split -= 512u;
            }
            if (split < total_container && split >= 32768u) {
                chunk_cap = split;
            }
        }
        pp->bufs[0] = tx_buf;
        pp->bufs[1] = tx_buf + half_cap;
        pp->cap = chunk_cap;
        pp->use_async = true;
    } else {
        pp->bufs[0] = tx_buf;
        pp->bufs[1] = tx_buf;
        pp->cap = zvp_usb_rec_calc_chunk_size(tx_cap, req_chunk, ZVP_USB_REC_MAX_PACKET);
        pp->use_async = false;
    }
}

static int pingpong_submit_full(usb_rec_pingpong_t *pp)
{
    if (pp->use_async) {
        if (pp->inflight) {
            uint64_t tw0 = pp->mono_fn ? pp->mono_fn() : 0u;
            int wrc = send_chunk_async_wait(pp->ctx);
            uint64_t tw1 = pp->mono_fn ? pp->mono_fn() : 0u;
            if (pp->mono_fn) pp->usb_wait_ms_acc += (tw1 - tw0);
            pp->inflight = false;
            if (wrc != 0) return wrc;
        }
        int src = send_chunk_async_start(pp->ctx, pp->bufs[pp->cur], pp->used);
        if (src != 0) return src;
        pp->inflight = true;
        pp->cur ^= 1u;
        pp->used = 0u;
        return 0;
    }

    uint64_t tw0 = pp->mono_fn ? pp->mono_fn() : 0u;
    int src = send_chunk_sync(pp->ctx, pp->bufs[0], pp->used);
    uint64_t tw1 = pp->mono_fn ? pp->mono_fn() : 0u;
    if (pp->mono_fn) pp->usb_wait_ms_acc += (tw1 - tw0);
    pp->used = 0u;
    return src;
}

static int pingpong_push(usb_rec_pingpong_t *pp, const uint8_t *src, uint32_t len, bool fast_copy)
{
    uint32_t off = 0u;
    while (off < len) {
        uint32_t space = pp->cap - pp->used;
        uint32_t n = (len - off <= space) ? (len - off) : space;
        uint64_t tc0 = pp->mono_fn ? pp->mono_fn() : 0u;
        if (fast_copy) {
            usb_rec_fast_copy(pp->bufs[pp->cur] + pp->used, src + off, n);
        } else {
            memcpy(pp->bufs[pp->cur] + pp->used, src + off, n);
        }
        uint64_t tc1 = pp->mono_fn ? pp->mono_fn() : 0u;
        if (pp->mono_fn) pp->copy_ms_acc += (tc1 - tc0);
        pp->used += n;
        off += n;
        if (pp->used == pp->cap) {
            int rc = pingpong_submit_full(pp);
            if (rc != 0) return rc;
        }
    }
    return 0;
}

static int pingpong_flush(usb_rec_pingpong_t *pp)
{
    if (pp->inflight) {
        uint64_t tw0 = pp->mono_fn ? pp->mono_fn() : 0u;
        int wrc = send_chunk_async_wait(pp->ctx);
        uint64_t tw1 = pp->mono_fn ? pp->mono_fn() : 0u;
        if (pp->mono_fn) pp->usb_wait_ms_acc += (tw1 - tw0);
        pp->inflight = false;
        if (wrc != 0) return wrc;
    }
    if (pp->used > 0u) {
        uint64_t tw0 = pp->mono_fn ? pp->mono_fn() : 0u;
        int src = send_chunk_sync(pp->ctx, pp->bufs[pp->cur], pp->used);
        uint64_t tw1 = pp->mono_fn ? pp->mono_fn() : 0u;
        if (pp->mono_fn) pp->usb_wait_ms_acc += (tw1 - tw0);
        pp->used = 0u;
        if (src != 0) return src;
    }
    return 0;
}

static int pingpong_push_pack12(usb_rec_pingpong_t *pp, const uint8_t *src_bytes,
                                uint32_t width, uint32_t height, uint8_t rshift)
{
    uint32_t total_pixels = width * height;
    uint32_t aligned_bytes = zvp_usb_rec_calc_packed12_bytes(width, height);
    uint32_t raw_bytes = (uint32_t)(((uint64_t)total_pixels * 3ULL + 1ULL) / 2ULL);
    const uint16_t *src = (const uint16_t *)(const void *)src_bytes;
    uint32_t pi = 0u;
    uint8_t rs = rshift & 0x0Fu;

    /* 优先直接将 8px -> 12B 零中转打包写入当前 4 字节对齐 USB DMA 半区 */
    while (pi + 8u <= total_pixels) {
        uint32_t space = pp->cap - pp->used;
        uint8_t *cur_dst = pp->bufs[pp->cur] + pp->used;
        if (space >= 12u && (((uintptr_t)cur_dst & 3u) == 0u) && (((uintptr_t)(src + pi) & 3u) == 0u)) {
            uint32_t max_groups = space / 12u;
            uint32_t rem_groups = (total_pixels - pi) / 8u;
            uint32_t g = (rem_groups < max_groups) ? rem_groups : max_groups;
            uint64_t tc0 = pp->mono_fn ? pp->mono_fn() : 0u;
            pack_bayer12_words_raw((uint32_t *)(void *)cur_dst,
                                   (const uint32_t *)(const void *)(src + pi), g, rs);
            uint64_t tc1 = pp->mono_fn ? pp->mono_fn() : 0u;
            if (pp->mono_fn) pp->copy_ms_acc += (tc1 - tc0);
            pp->used += g * 12u;
            pi += g * 8u;
            if (pp->used == pp->cap) {
                int rc = pingpong_submit_full(pp);
                if (rc != 0) return rc;
            }
            continue;
        }
        uint8_t tile[1536]; /* 1024 pixels -> 1536 B */
        uint32_t chunk_px = total_pixels - pi;
        if (chunk_px > 1024u) chunk_px = 1024u;
        chunk_px &= ~7u;
        if (chunk_px == 0u) break;
        uint32_t out_n = (chunk_px / 8u) * 12u;
        uint64_t tc0 = pp->mono_fn ? pp->mono_fn() : 0u;
        if ((((uintptr_t)(src + pi) & 3u) == 0u)) {
            pack_bayer12_words_raw((uint32_t *)(void *)tile,
                                   (const uint32_t *)(const void *)(src + pi),
                                   chunk_px / 8u, rs);
        } else {
            uint32_t di = 0u;
            for (uint32_t k = 0u; k < chunk_px; k += 2u) {
                uint32_t p0 = ((uint32_t)src[pi + k] >> rs) & 0x0FFFu;
                uint32_t p1 = ((uint32_t)src[pi + k + 1u] >> rs) & 0x0FFFu;
                tile[di++] = (uint8_t)(p0 & 0xFFu);
                tile[di++] = (uint8_t)(((p0 >> 8) & 0x0Fu) | ((p1 & 0x0Fu) << 4));
                tile[di++] = (uint8_t)((p1 >> 4) & 0xFFu);
            }
        }
        uint64_t tc1 = pp->mono_fn ? pp->mono_fn() : 0u;
        if (pp->mono_fn) pp->copy_ms_acc += (tc1 - tc0);
        int rc = pingpong_push(pp, tile, out_n, false);
        if (rc != 0) return rc;
        pi += chunk_px;
    }

    if (pi < total_pixels || aligned_bytes > raw_bytes) {
        uint8_t tail[48];
        uint32_t di = 0u;
        for (; pi + 1u < total_pixels && di + 3u <= sizeof(tail); pi += 2u) {
            uint32_t p0 = ((uint32_t)src[pi] >> rs) & 0x0FFFu;
            uint32_t p1 = ((uint32_t)src[pi + 1u] >> rs) & 0x0FFFu;
            tail[di++] = (uint8_t)(p0 & 0xFFu);
            tail[di++] = (uint8_t)(((p0 >> 8) & 0x0Fu) | ((p1 & 0x0Fu) << 4));
            tail[di++] = (uint8_t)((p1 >> 4) & 0xFFu);
        }
        if (pi < total_pixels && di + 2u <= sizeof(tail)) {
            uint32_t p0 = ((uint32_t)src[pi] >> rs) & 0x0FFFu;
            tail[di++] = (uint8_t)(p0 & 0xFFu);
            tail[di++] = (uint8_t)((p0 >> 8) & 0x0Fu);
        }
        uint32_t pad = (aligned_bytes > raw_bytes) ? (aligned_bytes - raw_bytes) : 0u;
        while (pad > 0u && di < sizeof(tail)) {
            tail[di++] = 0u;
            pad--;
        }
        if (di > 0u) {
            int rc = pingpong_push(pp, tail, di, false);
            if (rc != 0) return rc;
        }
    }
    return 0;
}

static void handle_usb_rec_job(zvp_usb_rec_ctx_t *ctx,
                               uint16_t opcode, uint32_t tid,
                               uint32_t p0, uint32_t p1)
{
    uint8_t *tx_buf = NULL;
    uint32_t tx_cap = 0u;
    pick_tx_buffer(ctx, &tx_buf, &tx_cap);
    if (!tx_buf || tx_cap < 4096u) {
        usb_rec_logf(ctx, "[usb_rec] no valid tx dma buf (dma=%p/%u rx=%p/%u)",
                     ctx->dma_va, (unsigned)ctx->dma_size,
                     ctx->rx_buf, (unsigned)ctx->rx_max_len);
        goto rearm_rx;
    }

    if (opcode == ZVP_USB_REC_OP_INFO || opcode == ZVP_USB_REC_OP_START ||
        opcode == ZVP_USB_REC_OP_STOP) {
        zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
        if (opcode == ZVP_USB_REC_OP_START) {
            ctx->stream_active = true;
            ctx->pack12_enable = ((p1 & ZVP_USB_REC_START_FLAG_PACK12) != 0u);
            ctx->pack12_rshift = (uint8_t)((p1 >> ZVP_USB_REC_START_SHIFT_OFFSET) &
                                           ZVP_USB_REC_START_SHIFT_MASK);
            ctx->local_read_seq = 0u;
            ctx->last_rec_state = 0u;
            ctx->audio_ring_base = 0u;
            ctx->audio_ring_size = 0u;
            ctx->audio_last_wp = 0u;
            if (sy) {
                sy->prev_copy_ms = 0u;
                sy->prev_usb_ms = 0u;
                usb_rec_sync_ext_rseq(sy, 0u, true);
            }
            if (ctx->craw) {
                ctx->craw->usb_stream_active = true;
                g_usb_rec_extra_shm_flags = (p1 & 0x00FF0000u);
                if ((p0 == ZVP_CRAW_LIRO_SPY_ONLY || p0 == ZVP_CRAW_LIRO_ARM_2K ||
                     p0 == ZVP_CRAW_LIRO_RAW_W0) && sy) {
                    int mrc = usb_rec_request_craw_mode(ctx, sy, p0);
                    usb_rec_logf(ctx, "[usb_rec] START mode=%u pack12=%d rs=%u xflg=0x%08x mrc=%d",
                                 (unsigned)p0, ctx->pack12_enable ? 1 : 0,
                                 (unsigned)ctx->pack12_rshift,
                                 (unsigned)g_usb_rec_extra_shm_flags, mrc);
                    if (mrc == 0 && p0 == ZVP_CRAW_LIRO_ARM_2K) {
                        zvp_craw_ring_probe_mark(ctx->craw);
                    }
                }
            }
        } else if (opcode == ZVP_USB_REC_OP_STOP) {
            ctx->stream_active = false;
            ctx->pack12_enable = false;
            ctx->pack12_rshift = 0u;
            if (sy) {
                usb_rec_sync_ext_rseq(sy, 0u, false);
            }
            if (ctx->craw) {
                zvp_craw_ring_probe_report(ctx->craw, "stop");
                ctx->craw->usb_stream_active = false;
                if (p0 != 0u && sy) {
                    int mrc = usb_rec_request_craw_mode(ctx, sy, ZVP_CRAW_LIRO_BYPASS);
                    usb_rec_logf(ctx, "[usb_rec] STOP bypass mrc=%d", mrc);
                }
            }
        }
        ctx->info_calls++;
        uint32_t max_chunk = zvp_usb_rec_calc_chunk_size(tx_cap, 0u, ZVP_USB_REC_MAX_PACKET);
        uint32_t slots = ctx->craw ? ctx->craw->total_slots : ctx->craw_slots;
        uint32_t stride = ctx->craw ? ctx->craw->frame_bytes : ctx->craw_stride;
        uint32_t flags = usb_rec_build_flags(ctx);
        zvp_usb_rec_build_ptp_hdr(tx_buf, 12u + 24u, ZVP_USB_REC_PTP_TYPE_DATA, opcode, tid);
        zvp_usb_rec_build_info_payload(tx_buf + 12, ctx->dma_size, max_chunk,
                                       slots, stride, flags);
        if (send_chunk_sync(ctx, tx_buf, 36u) == 0) {
            zvp_usb_rec_build_ptp_hdr(tx_buf, 12u, ZVP_USB_REC_PTP_TYPE_RESP, ZVP_USB_REC_PTP_RESP_OK, tid);
            (void)send_chunk_sync(ctx, tx_buf, 12u);
        }
        usb_rec_logf(ctx, "[usb_rec] op=0x%04x tid=%u dma=%u slots=%u stride=%u flags=0x%x",
                     (unsigned)opcode, (unsigned)tid, (unsigned)ctx->dma_size,
                     (unsigned)slots, (unsigned)stride, (unsigned)flags);
    } else if (opcode == ZVP_USB_REC_OP_PULL || opcode == ZVP_USB_REC_OP_PULL_BATCH) {
        ctx->pull_calls++;
        bool is_batch = (opcode == ZVP_USB_REC_OP_PULL_BATCH);
        uint32_t max_frames = is_batch
            ? ((p0 >= 1u && p0 <= ZVP_USB_REC_MAX_BATCH_FRAMES) ? p0 : 4u)
            : 1u;
        uint32_t wait_ms = is_batch ? ((p1 <= 100u) ? p1 : 100u) : 0u;
        uint32_t req_chunk = is_batch ? 0u : p1;

        zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
        zvp_craw_shm_t shm;
        memset(&shm, 0, sizeof(shm));
        bool have_shm = false;
        uint32_t shm_off = ZVP_CRAW_SHM_PA & 0xFFFu;
        if (usb_rec_ensure_mem_maps(sy) && sy->shm_map_va) {
            memcpy(&shm, (const void *)(uintptr_t)(sy->shm_map_va + shm_off), sizeof(shm));
            have_shm = (shm.magic == ZVP_CRAW_SHM_MAGIC);
        }

        uint32_t rseq = ctx->local_read_seq;
        uint64_t (*mono_fn)(void) = (ctx->craw && ctx->craw->ops.mono_ms) ? ctx->craw->ops.mono_ms : NULL;

        if (have_shm && ctx->stream_active) {
            if ((ctx->last_rec_state == 0u && shm.rec_state != 0u) ||
                shm.write_seq < ctx->local_read_seq) {
                rseq = 0u;
                ctx->local_read_seq = 0u;
                usb_rec_sync_ext_rseq(sy, 0u, true);
            } else if (shm.read_seq > rseq && shm.read_seq <= shm.write_seq) {
                rseq = shm.read_seq;
            }

            /* 批处理拉流无可用帧时做 0.5ms 粒度自适应等待，消灭 Host 10ms 盲睡导致的丢帧 */
            if (is_batch && shm.rec_state != 0u && wait_ms > 0u && (shm.write_seq - rseq) == 0u) {
                uint64_t w0 = mono_fn ? mono_fn() : 0u;
                uint32_t max_loops = wait_ms * 2u + 2u;
                for (uint32_t wl = 0u; wl < max_loops && !ctx->stop_req; wl++) {
                    if (mono_fn && (mono_fn() - w0) >= (uint64_t)wait_ms) {
                        break;
                    }
                    usleep(500u);
                    memcpy(&shm, (const void *)(uintptr_t)(sy->shm_map_va + shm_off), sizeof(shm));
                    have_shm = (shm.magic == ZVP_CRAW_SHM_MAGIC);
                    if (!have_shm || shm.rec_state == 0u ||
                        shm.write_seq < ctx->local_read_seq ||
                        (shm.write_seq - rseq) > 0u) {
                        break;
                    }
                }
                if (have_shm && shm.write_seq < ctx->local_read_seq) {
                    rseq = 0u;
                    ctx->local_read_seq = 0u;
                    usb_rec_sync_ext_rseq(sy, 0u, true);
                } else if (have_shm && shm.read_seq > rseq && shm.read_seq <= shm.write_seq) {
                    rseq = shm.read_seq;
                }
            }
            ctx->last_rec_state = have_shm ? shm.rec_state : 0u;
        }

        uint32_t audio_bytes = 0u;
        uint32_t frame_bytes = 0u;
        uint32_t batch_cnt = 0u;
        const uint8_t *ring_va = NULL;
        bool use_pack12 = false;
        uint32_t enc_out = (have_shm && shm.target_enc_type)
                               ? shm.target_enc_type
                               : (ctx->craw ? ctx->craw->enc_type : ZVP_CRAW_DEF_ENCTYPE);

        if (have_shm && ctx->stream_active) {
            if (shm.rec_state != 0u) {
                uint32_t max_audio = (uint32_t)sizeof(sy->audio_tmp);
                audio_bytes = usb_rec_grab_audio(ctx, sy, &shm, sy->audio_tmp, max_audio);
            }
            uint32_t avail = shm.write_seq - rseq;
            if (avail > 0u && shm.slot_count > 0u && shm.frame_stride != 0u && shm.ring_base_pa != 0u) {
                if (avail >= shm.slot_count) {
                    avail = shm.slot_count - 1u;
                    rseq = shm.write_seq - avail;
                }
                ring_va = usb_rec_map_ring(sy, shm.ring_base_pa, shm.ring_total_bytes);
                if (ring_va) {
                    frame_bytes = shm.frame_stride;
                    if (ctx->pack12_enable &&
                        shm.target_enc_type == ZVP_USB_REC_ENC_BAYER16 &&
                        shm.target_w > 0u && shm.target_h > 0u &&
                        ((uint64_t)shm.target_w * (uint64_t)shm.target_h * 2ULL) <= shm.frame_stride) {
                        uint32_t packed_fb = zvp_usb_rec_calc_packed12_bytes(shm.target_w, shm.target_h);
                        if (packed_fb >= 4096u) {
                            frame_bytes = packed_fb;
                            enc_out = ZVP_USB_REC_ENC_BAYER12_PACKED;
                            use_pack12 = true;
                        }
                    } else if ((shm.target_enc_type == ZVP_USB_REC_ENC_UYVY ||
                                shm.target_enc_type == ZVP_USB_REC_ENC_BAYER16) &&
                               shm.target_w > 0u && shm.target_h > 0u) {
                        uint32_t valid_fb = ((shm.target_w * shm.target_h * 2u) + 31u) & ~31u;
                        if (valid_fb >= 4096u && valid_fb < frame_bytes) {
                            frame_bytes = valid_fb;
                        }
                    } else if (shm.target_enc_type == ZVP_USB_REC_ENC_CRAW &&
                               shm.target_w > 0u && shm.target_h > 0u) {
                        uint32_t valid_fb = ((shm.target_w * shm.target_h) + 31u) & ~31u;
                        if (valid_fb >= 4096u && valid_fb < frame_bytes) {
                            frame_bytes = valid_fb;
                        }
                    }
                    batch_cnt = (avail > max_frames) ? max_frames : avail;
                    /* 确认批量槽位都在环映射范围内 */
                    for (uint32_t i = 0u; i < batch_cnt; i++) {
                        uint32_t slot = (rseq + i) % shm.slot_count;
                        uint64_t off = (uint64_t)slot * (uint64_t)shm.frame_stride;
                        if ((off + shm.frame_stride) > shm.ring_total_bytes) {
                            batch_cnt = i;
                            break;
                        }
                    }
                    if (batch_cnt == 0u) {
                        frame_bytes = 0u;
                    }
                }
            }
        }

        zvp_usb_rec_frame_hdr_t base_hdr;
        memset(&base_hdr, 0, sizeof(base_hdr));
        base_hdr.magic = ZVP_USB_REC_FRAME_MAGIC;
        base_hdr.rec_state = have_shm ? shm.rec_state : 0u;
        base_hdr.mode = have_shm ? shm.mode : (ctx->craw ? (uint32_t)ctx->craw->mode : 0u);
        base_hdr.width = (have_shm && shm.target_w) ? shm.target_w : (ctx->craw ? ctx->craw->width : ZVP_CRAW_DEF_WIDTH);
        base_hdr.height = (have_shm && shm.target_h) ? shm.target_h : (ctx->craw ? ctx->craw->height : ZVP_CRAW_DEF_HEIGHT);
        base_hdr.enc_type = use_pack12 ? enc_out
                          : ((ctx->pack12_enable && enc_out == ZVP_USB_REC_ENC_BAYER16)
                                 ? ZVP_USB_REC_ENC_BAYER12_PACKED
                                 : enc_out);
        base_hdr.drop_seq = have_shm ? shm.drop_seq : 0u;
        base_hdr.write_seq = have_shm ? shm.write_seq : 0u;
        base_hdr.slot_count = have_shm ? shm.slot_count : 0u;
        base_hdr.layout_flags = ZVP_USB_REC_FRAME_FLAG_ALIGNED_FRAME_FIRST |
                                (((uint32_t)sy->prev_copy_ms & 0xFFu) << 8) |
                                (((uint32_t)sy->prev_usb_ms & 0xFFu) << 16);

        int src = 0;
        uint32_t prefix_len = 12u + ZVP_USB_REC_FRAME_HDR_BYTES;

        if (batch_cnt == 0u || frame_bytes == 0u || !ring_va) {
            base_hdr.frame_seq = rseq;
            base_hdr.frame_bytes = 0u;
            if (prefix_len + audio_bytes > tx_cap) {
                audio_bytes = (tx_cap > prefix_len) ? ((tx_cap - prefix_len) & ~3u) : 0u;
            }
            base_hdr.audio_bytes = audio_bytes;
            uint32_t total_empty = prefix_len + audio_bytes;
            zvp_usb_rec_build_ptp_hdr(tx_buf, total_empty, ZVP_USB_REC_PTP_TYPE_DATA, opcode, tid);
            zvp_usb_rec_build_frame_hdr(tx_buf + 12u, &base_hdr);
            if (audio_bytes > 0u) {
                memcpy(tx_buf + prefix_len, sy->audio_tmp, audio_bytes);
            }
            src = send_chunk_sync(ctx, tx_buf, total_empty);
        } else {
            uint64_t total_u64 = 12ULL +
                (uint64_t)batch_cnt * ((uint64_t)ZVP_USB_REC_FRAME_HDR_BYTES + (uint64_t)frame_bytes) +
                (uint64_t)audio_bytes;
            uint32_t total_container = (uint32_t)total_u64;

            usb_rec_pingpong_t pp;
            pingpong_init(&pp, ctx, tx_buf, tx_cap, max_frames, total_container, req_chunk, mono_fn);

            uint8_t ptp12[12];
            zvp_usb_rec_build_ptp_hdr(ptp12, total_container, ZVP_USB_REC_PTP_TYPE_DATA, opcode, tid);
            src = pingpong_push(&pp, ptp12, 12u, false);

            for (uint32_t i = 0u; i < batch_cnt && src == 0; i++) {
                uint32_t fseq = rseq + i;
                uint32_t slot = fseq % shm.slot_count;
                uint64_t off = (uint64_t)slot * (uint64_t)shm.frame_stride;
                uint32_t f_aud = (i == 0u) ? audio_bytes : 0u;

                zvp_usb_rec_frame_hdr_t fhdr = base_hdr;
                fhdr.frame_seq = fseq;
                fhdr.frame_bytes = frame_bytes;
                fhdr.audio_bytes = f_aud;

                uint8_t fhdr52[ZVP_USB_REC_FRAME_HDR_BYTES];
                zvp_usb_rec_build_frame_hdr(fhdr52, &fhdr);

                src = pingpong_push(&pp, fhdr52, ZVP_USB_REC_FRAME_HDR_BYTES, false);
                if (src == 0) {
                    if (use_pack12) {
                        src = pingpong_push_pack12(&pp, ring_va + off, base_hdr.width, base_hdr.height,
                                                   ctx->pack12_rshift);
                    } else {
                        src = pingpong_push(&pp, ring_va + off, frame_bytes, true);
                    }
                }
                if (src == 0 && f_aud > 0u) {
                    src = pingpong_push(&pp, sy->audio_tmp, f_aud, false);
                }
            }

            if (src == 0) {
                src = pingpong_flush(&pp);
            }
            if (src == 0 && sy->shm_map_va) {
                uint32_t new_rseq = rseq + batch_cnt;
                ctx->local_read_seq = new_rseq;
                usb_rec_sync_ext_rseq(sy, new_rseq, true);
                volatile uint32_t *rseq_ptr = (volatile uint32_t *)(uintptr_t)(
                    sy->shm_map_va + shm_off + offsetof(zvp_craw_shm_t, read_seq));
                *rseq_ptr = new_rseq;
                __sync_synchronize();

                uint64_t copy_ms_acc = pp.copy_ms_acc;
                uint64_t usb_ms_acc = pp.usb_wait_ms_acc;
                sy->prev_copy_ms = (copy_ms_acc > 255u) ? 255u : (uint8_t)copy_ms_acc;
                sy->prev_usb_ms = (usb_ms_acc > 255u) ? 255u : (uint8_t)usb_ms_acc;
                ctx->total_bytes_pushed += (uint64_t)batch_cnt * (uint64_t)frame_bytes + (uint64_t)audio_bytes;
                if (ctx->craw) {
                    ctx->craw->shm_snap.read_seq = new_rseq;
                    ctx->craw->frames_written += batch_cnt;
                }
                if ((new_rseq % 15u) < batch_cnt) {
                    usb_rec_logf(ctx, "[usb_rec] %s seq=%u(+%u) copy=%llums usb_w=%llums bytes=%u cap=%u async=%d",
                                 is_batch ? "batch" : "pull",
                                 (unsigned)new_rseq, (unsigned)batch_cnt,
                                 (unsigned long long)copy_ms_acc,
                                 (unsigned long long)usb_ms_acc,
                                 (unsigned)total_container,
                                 (unsigned)pp.cap, pp.use_async ? 1 : 0);
                }
            }
        }
        if (src == 0) {
            zvp_usb_rec_build_ptp_hdr(tx_buf, 12u, ZVP_USB_REC_PTP_TYPE_RESP, ZVP_USB_REC_PTP_RESP_OK, tid);
            (void)send_chunk_sync(ctx, tx_buf, 12u);
        }
    } else if (opcode == ZVP_USB_REC_OP_DBG_DUMP) {
        zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
        const uint32_t shm_len = ZVP_CRAW_SHM_REGION_SIZE;
        const uint32_t dbg_len = ZVP_CRAW_DBG_SIZE;
        const uint32_t payload_len = shm_len + dbg_len; /* 4352 B */
        if (tx_cap >= 12u + payload_len) {
            memset(tx_buf + 12u, 0, payload_len);
            if (usb_rec_ensure_mem_maps(sy)) {
                if (sy->shm_map_va) {
                    uint32_t shm_off = ZVP_CRAW_SHM_PA & 0xFFFu;
                    memcpy(tx_buf + 12u, (const void *)(uintptr_t)(sy->shm_map_va + shm_off),
                           sizeof(zvp_craw_shm_t));
                }
                if (sy->dbg_map_va) {
                    memcpy(tx_buf + 12u + shm_len, (const void *)(uintptr_t)sy->dbg_map_va, dbg_len);
                }
            }
            zvp_usb_rec_build_ptp_hdr(tx_buf, 12u + payload_len,
                                      ZVP_USB_REC_PTP_TYPE_DATA, opcode, tid);
            if (send_chunk_sync(ctx, tx_buf, 12u + payload_len) == 0) {
                zvp_usb_rec_build_ptp_hdr(tx_buf, 12u,
                                          ZVP_USB_REC_PTP_TYPE_RESP, ZVP_USB_REC_PTP_RESP_OK, tid);
                (void)send_chunk_sync(ctx, tx_buf, 12u);
            }
        }
    } else if (opcode == ZVP_USB_REC_OP_REC_CTRL) {
        /* 纯 USB 外录启停: 直接置 SHM->rec_state=1/0 驱动 ~189Hz CamAif LIRO Hook，全程零 SD 卡接触 */
        uint32_t want_rec = (p0 != 0u) ? 1u : 0u;
        uint32_t want_uncomp = (p1 != 0u) ? 1u : 0u;
        int rc = -1;
        if (ctx->craw && ctx->craw->ops.phys_read && ctx->craw->ops.phys_write) {
            zvp_craw_shm_t shm;
            memset(&shm, 0, sizeof(shm));
            if (ctx->craw->ops.phys_read(ZVP_CRAW_SHM_PA, &shm, sizeof(shm)) == 0 &&
                shm.magic == ZVP_CRAW_SHM_MAGIC &&
                shm.mode == ZVP_CRAW_LIRO_RAW_W0) {
                if (want_rec != 0u) {
                    uint32_t new_flags = want_uncomp
                                             ? (shm.flags | (1u << 18))
                                             : (shm.flags & ~(1u << 18));
                    (void)ctx->craw->ops.phys_write(
                        ZVP_CRAW_SHM_PA + offsetof(zvp_craw_shm_t, flags),
                        &new_flags, sizeof(new_flags));
                    ctx->local_read_seq = 0u;
                    ctx->last_rec_state = 0u;
                    zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
                    if (sy) {
                        usb_rec_sync_ext_rseq(sy, 0u, true);
                    }
                }
                rc = ctx->craw->ops.phys_write(
                    ZVP_CRAW_SHM_PA + offsetof(zvp_craw_shm_t, rec_state),
                    &want_rec, sizeof(want_rec));
                if (want_rec == 0u && rc == 0) {
                    usleep(80000u); /* 等待 CamAif Hook 完成 w0_raw_disarm() 与寄存器还原 */
                }
                usb_rec_logf(ctx, "[usb_rec] REC_CTRL rec=%u uncomp=%u rc=%d",
                             (unsigned)want_rec, (unsigned)want_uncomp, rc);
            }
        }
        uint32_t max_chunk = zvp_usb_rec_calc_chunk_size(tx_cap, 0u, ZVP_USB_REC_MAX_PACKET);
        uint32_t slots = ctx->craw ? ctx->craw->total_slots : ctx->craw_slots;
        uint32_t stride = ctx->craw ? ctx->craw->frame_bytes : ctx->craw_stride;
        uint32_t flags = usb_rec_build_flags(ctx);
        zvp_usb_rec_build_ptp_hdr(tx_buf, 12u + 24u, ZVP_USB_REC_PTP_TYPE_DATA, opcode, tid);
        zvp_usb_rec_build_info_payload(tx_buf + 12, (rc == 0) ? ctx->dma_size : 0u,
                                       max_chunk, slots, stride, flags);
        if (send_chunk_sync(ctx, tx_buf, 36u) == 0) {
            uint16_t resp = (rc == 0) ? ZVP_USB_REC_PTP_RESP_OK : 0x2002u;
            zvp_usb_rec_build_ptp_hdr(tx_buf, 12u, ZVP_USB_REC_PTP_TYPE_RESP, resp, tid);
            (void)send_chunk_sync(ctx, tx_buf, 12u);
        }
    } else if (opcode == ZVP_USB_REC_OP_COLOR_SHM) {
        zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
        const uint32_t payload_len = (uint32_t)sizeof(zvp_color_shm_t);
        if (tx_cap >= 12u + payload_len) {
            memset(tx_buf + 12u, 0, payload_len);
            if (usb_rec_ensure_mem_maps(sy)) {
                if (!sy->color_shm_map_va && sy->mem_fd >= 0) {
                    void *va = mmap(NULL, ZVP_COLOR_SHM_SIZE, PROT_READ, MAP_SHARED,
                                    sy->mem_fd, (off_t)(ZVP_COLOR_SHM_PA & ~0xFFFu));
                    if (va != MAP_FAILED) {
                        sy->color_shm_map_va = (volatile uint8_t *)va;
                    }
                }
                if (sy->color_shm_map_va) {
                    uint32_t shm_off = ZVP_COLOR_SHM_PA & 0xFFFu;
                    __sync_synchronize();
                    memcpy(tx_buf + 12u,
                           (const void *)(uintptr_t)(sy->color_shm_map_va + shm_off),
                           payload_len);
                }
            }
            zvp_usb_rec_build_ptp_hdr(tx_buf, 12u + payload_len,
                                      ZVP_USB_REC_PTP_TYPE_DATA, opcode, tid);
            if (send_chunk_sync(ctx, tx_buf, 12u + payload_len) == 0) {
                zvp_usb_rec_build_ptp_hdr(tx_buf, 12u,
                                          ZVP_USB_REC_PTP_TYPE_RESP, ZVP_USB_REC_PTP_RESP_OK, tid);
                (void)send_chunk_sync(ctx, tx_buf, 12u);
            }
        } else {
            zvp_usb_rec_build_ptp_hdr(tx_buf, 12u, ZVP_USB_REC_PTP_TYPE_RESP, 0x2002u, tid);
            (void)send_chunk_sync(ctx, tx_buf, 12u);
        }
    } else if (opcode == ZVP_USB_REC_OP_BENCH) {
        ctx->bench_calls++;
        uint32_t mb = (p0 >= 1u && p0 <= ZVP_USB_REC_MAX_BENCH_MB) ? p0 : ZVP_USB_REC_DEFAULT_MB;
        uint32_t total_payload = mb * 1048576u;
        uint32_t chunk = zvp_usb_rec_calc_chunk_size(tx_cap, p1, ZVP_USB_REC_MAX_PACKET);
        /* 仅首次预填充 TX 模式缓冲，压测循环中只更新每块前 8 字节防 CPU memcpy 限速 */
        memset(tx_buf + 12, 0xA5, (chunk > 12u) ? (chunk - 12u) : 0u);

        uint32_t total_container = 12u + total_payload;
        uint32_t sent = 0u;
        uint32_t seq = 0u;
        int src = 0;

        /* 第 1 块带 12B PTP DATA 头 */
        uint32_t first_len = (total_container <= chunk) ? total_container : chunk;
        zvp_usb_rec_build_ptp_hdr(tx_buf, total_container, ZVP_USB_REC_PTP_TYPE_DATA, opcode, tid);
        wr_le32(tx_buf + 12, ZVP_USB_REC_BENCH_MAGIC);
        wr_le32(tx_buf + 16, seq++);
        src = send_chunk_sync(ctx, tx_buf, first_len);
        if (src == 0) {
            sent += first_len;
            while (sent < total_container) {
                uint32_t rem = total_container - sent;
                uint32_t n = (rem <= chunk) ? rem : chunk;
                wr_le32(tx_buf + 0, ZVP_USB_REC_BENCH_MAGIC);
                wr_le32(tx_buf + 4, seq++);
                src = send_chunk_sync(ctx, tx_buf, n);
                if (src != 0) break;
                sent += n;
            }
        }
        if (src == 0) {
            ctx->total_bytes_pushed += total_payload;
            zvp_usb_rec_build_ptp_hdr(tx_buf, 12u, ZVP_USB_REC_PTP_TYPE_RESP, ZVP_USB_REC_PTP_RESP_OK, tid);
            src = send_chunk_sync(ctx, tx_buf, 12u);
        }
        usb_rec_logf(ctx, "[usb_rec] BENCH %uMB chunk=%u sent=%u/%u rc=%d",
                     (unsigned)mb, (unsigned)chunk, (unsigned)sent,
                     (unsigned)total_container, src);
    }

rearm_rx:
    if (ctx->orig_recv_data && ctx->rx_buf && !ctx->stop_req) {
        (void)ctx->orig_recv_data(ctx->rx_buf, ctx->rx_max_len, proxy_recv_cb);
    }
}

static void *usb_rec_worker_fn(void *arg)
{
    zvp_usb_rec_ctx_t *ctx = (zvp_usb_rec_ctx_t *)arg;
    zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
    usb_rec_logf(ctx, "[usb_rec] worker thread started");
    for (;;) {
        pthread_mutex_lock(&sy->mu);
        while (!ctx->job_pending && !ctx->stop_req) {
            pthread_cond_wait(&sy->job_cv, &sy->mu);
        }
        if (ctx->stop_req) {
            pthread_mutex_unlock(&sy->mu);
            break;
        }
        uint16_t op = ctx->job_opcode;
        uint32_t tid = ctx->job_tid;
        uint32_t p0 = ctx->job_p0;
        uint32_t p1 = ctx->job_p1;
        ctx->job_pending = false;
        pthread_mutex_unlock(&sy->mu);

        handle_usb_rec_job(ctx, op, tid, p0, p1);
    }
    usb_rec_logf(ctx, "[usb_rec] worker thread exiting");
    return NULL;
}

static int ensure_worker_started(zvp_usb_rec_ctx_t *ctx)
{
    if (ctx->worker_started) return 0;
    zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)calloc(1u, sizeof(*sy));
    if (!sy) return -1;
    pthread_mutex_init(&sy->mu, NULL);
    pthread_cond_init(&sy->job_cv, NULL);
    pthread_cond_init(&sy->send_cv, NULL);
    pthread_cond_init(&sy->mode_cv, NULL);
    sy->mem_fd = -1;
    sy->ring_mem_fd = -1;
    ctx->sync_state = sy;
    ctx->stop_req = false;

    zvp_usb_fn_pthread_create_t fn_create =
        (zvp_usb_fn_pthread_create_t)resolve_pthread_sym("pthread_create");
    pthread_t tid = 0;
    if (!fn_create || fn_create(&tid, NULL, usb_rec_worker_fn, ctx) != 0) {
        pthread_cond_destroy(&sy->mode_cv);
        pthread_cond_destroy(&sy->send_cv);
        pthread_cond_destroy(&sy->job_cv);
        pthread_mutex_destroy(&sy->mu);
        free(sy);
        ctx->sync_state = NULL;
        return -2;
    }
    ctx->worker_tid = (uint64_t)(uintptr_t)tid;
    ctx->worker_started = true;
    return 0;
}

static void uninstall_libptp_hooks(zvp_usb_rec_ctx_t *ctx)
{
    if (!ctx || !ctx->hooks_installed) return;
    /* 仅当 libptp.so 仍映射在当前进程时写回原始 GOT 值，防止模块 dlclose 后写野地址 */
    libptp_got_scan_t scan;
    memset(&scan, 0, sizeof(scan));
    dl_iterate_phdr(scan_libptp_cb, &scan);
    if (scan.found_libptp && scan.base == ctx->libptp_base) {
        if (ctx->slot_get_buffer && ctx->orig_get_buffer) {
            (void)patch_got_word(ctx->slot_get_buffer, (uintptr_t)ctx->orig_get_buffer);
        }
        if (ctx->slot_recv_data && ctx->orig_recv_data) {
            (void)patch_got_word(ctx->slot_recv_data, (uintptr_t)ctx->orig_recv_data);
        }
        if (ctx->slot_close && ctx->orig_close) {
            (void)patch_got_word(ctx->slot_close, (uintptr_t)ctx->orig_close);
        }
    }
    ctx->hooks_installed = false;
    ctx->libptp_base = 0u;
    ctx->slot_get_buffer = NULL;
    ctx->slot_recv_data = NULL;
    ctx->slot_send_data = NULL;
    ctx->slot_close = NULL;
    ctx->orig_get_buffer = NULL;
    ctx->orig_recv_data = NULL;
    ctx->orig_send_data = NULL;
    ctx->orig_close = NULL;
}

#endif /* !ZVP_HOST_TEST */

void zvp_usb_rec_init(zvp_usb_rec_ctx_t *ctx, zvp_usb_rec_log_fn_t log_fn)
{
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->log_fn = log_fn;
    ctx->initialized = true;
#if !defined(ZVP_HOST_TEST)
    g_active_usb_rec = ctx;
#endif
}

void zvp_usb_rec_attach_craw(zvp_usb_rec_ctx_t *ctx, struct zvp_craw_ctx *craw)
{
    if (!ctx) return;
    ctx->craw = craw;
}

int zvp_usb_rec_poll(zvp_usb_rec_ctx_t *ctx, uint64_t now_ms,
                     uint32_t craw_slots, uint32_t craw_stride)
{
    if (!ctx || !ctx->initialized) return -1;
    ctx->craw_slots = craw_slots;
    ctx->craw_stride = craw_stride;

#if defined(ZVP_HOST_TEST)
    ctx->last_poll_ms = now_ms;
    return 0;
#else
    if (ctx->sync_state) {
        zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
        bool do_mode_switch = false;
        uint32_t target_mode = 0u;

        pthread_mutex_lock(&sy->mu);
        sy->poll_now_ms = now_ms;
        if (sy->send_waiting && !ctx->send_done &&
            sy->send_deadline_ms != 0u && now_ms >= sy->send_deadline_ms) {
            ctx->send_status = -110;
            ctx->send_done = true;
            sy->send_waiting = false;
            pthread_cond_broadcast(&sy->send_cv);
        }
        if (sy->mode_req_pending && !sy->mode_req_done) {
            if (sy->mode_deadline_ms != 0u && now_ms >= sy->mode_deadline_ms) {
                sy->mode_req_rc = -110;
                sy->mode_req_pending = false;
                sy->mode_req_done = true;
                pthread_cond_broadcast(&sy->mode_cv);
            } else {
                do_mode_switch = true;
                target_mode = sy->mode_req_val;
            }
        }
        pthread_mutex_unlock(&sy->mu);

        if (do_mode_switch) {
            int mrc = -1;
            if (ctx->craw) {
                mrc = zvp_craw_set_mode(ctx->craw, (zvp_craw_liro_mode_t)target_mode);
                if (mrc == 0 && ctx->craw->liro_installed &&
                    ctx->craw->ops.phys_read && ctx->craw->ops.phys_write) {
                    uint32_t cur_flags = 0u;
                    if (ctx->craw->ops.phys_read(
                            ZVP_CRAW_SHM_PA + offsetof(zvp_craw_shm_t, flags),
                            &cur_flags, sizeof(cur_flags)) == 0) {
                        uint32_t new_flags = (cur_flags & 0x0000FFFFu) |
                                             (g_usb_rec_extra_shm_flags & 0x00FF0000u);
                        (void)ctx->craw->ops.phys_write(
                            ZVP_CRAW_SHM_PA + offsetof(zvp_craw_shm_t, flags),
                            &new_flags, sizeof(new_flags));
                    }
                }
            }
            pthread_mutex_lock(&sy->mu);
            sy->mode_req_rc = mrc;
            sy->mode_req_pending = false;
            sy->mode_req_done = true;
            pthread_cond_broadcast(&sy->mode_cv);
            pthread_mutex_unlock(&sy->mu);
        }
    }

    if (ctx->last_poll_ms != 0u && now_ms > ctx->last_poll_ms &&
        (now_ms - ctx->last_poll_ms) < 500u) {
        return 0;
    }
    ctx->last_poll_ms = now_ms;

    libptp_got_scan_t scan;
    memset(&scan, 0, sizeof(scan));
    dl_iterate_phdr(scan_libptp_cb, &scan);

    if (!scan.found_libptp) {
        if (ctx->hooks_installed) {
            ctx->hooks_installed = false;
            ctx->libptp_base = 0u;
            ctx->dma_va = NULL;
            ctx->dma_size = 0u;
            ctx->rx_buf = NULL;
            usb_rec_logf(ctx, "[usb_rec] libptp.so unloaded");
        }
        return 0;
    }

    if (ctx->hooks_installed && scan.base == ctx->libptp_base) {
        return 0;
    }

    if (!scan.slot_recv_data || !scan.slot_send_data || !scan.slot_get_buffer) {
        return -2;
    }
    if (ensure_worker_started(ctx) != 0) {
        return -3;
    }

    uintptr_t addr_getbuf = resolve_ptpt_sym("PTPT_get_buffer", scan.slot_get_buffer,
                                             scan.base, scan.end);
    uintptr_t addr_recv   = resolve_ptpt_sym("PTPT_recv_data", scan.slot_recv_data,
                                             scan.base, scan.end);
    uintptr_t addr_send   = resolve_ptpt_sym("PTPT_send_data", scan.slot_send_data,
                                             scan.base, scan.end);
    uintptr_t addr_close  = scan.slot_close
                                ? resolve_ptpt_sym("PTPT_close", scan.slot_close,
                                                   scan.base, scan.end)
                                : 0u;
    if (!addr_getbuf || !addr_recv || !addr_send || (scan.slot_close && !addr_close)) {
        /* 避免在 Lazy Binding 尚未解析且 dlsym 未命中时把 PLT0 地址当成目标函数 */
        return -5;
    }

    ctx->libptp_base = scan.base;
    ctx->slot_get_buffer = scan.slot_get_buffer;
    ctx->slot_recv_data  = scan.slot_recv_data;
    ctx->slot_send_data  = scan.slot_send_data;
    ctx->slot_close      = scan.slot_close;

    ctx->orig_get_buffer = (zvp_fn_ptpt_get_buffer_t)addr_getbuf;
    ctx->orig_recv_data  = (zvp_fn_ptpt_recv_data_t)addr_recv;
    ctx->orig_send_data  = (zvp_fn_ptpt_send_data_t)addr_send;
    ctx->orig_close      = (zvp_fn_ptpt_close_t)addr_close;

    bool ok1 = patch_got_word(ctx->slot_get_buffer, (uintptr_t)hook_ptpt_get_buffer);
    bool ok2 = patch_got_word(ctx->slot_recv_data, (uintptr_t)hook_ptpt_recv_data);
    bool ok3 = ctx->slot_close ? patch_got_word(ctx->slot_close, (uintptr_t)hook_ptpt_close) : true;
    if (!ok1 || !ok2 || !ok3) {
        uninstall_libptp_hooks(ctx);
        return -4;
    }

    ctx->hooks_installed = true;
    usb_rec_logf(ctx, "[usb_rec] libptp.so hooked @ base=0x%08x (getbuf=%p recv=%p send=%p close=%p)",
                 (unsigned)ctx->libptp_base,
                 (void *)ctx->orig_get_buffer,
                 (void *)ctx->orig_recv_data,
                 (void *)ctx->orig_send_data,
                 (void *)ctx->orig_close);
    return 0;
#endif
}

void zvp_usb_rec_shutdown(zvp_usb_rec_ctx_t *ctx)
{
    if (!ctx || !ctx->initialized) return;
#if !defined(ZVP_HOST_TEST)
    uninstall_libptp_hooks(ctx);
    if (ctx->worker_started && ctx->sync_state) {
        zvp_usb_rec_sync_t *sy = (zvp_usb_rec_sync_t *)ctx->sync_state;
        ctx->stream_active = false;
        if (ctx->craw) {
            ctx->craw->usb_stream_active = false;
        }
        pthread_mutex_lock(&sy->mu);
        ctx->stop_req = true;
        sy->mode_req_pending = false;
        sy->mode_req_done = true;
        pthread_cond_broadcast(&sy->job_cv);
        pthread_cond_broadcast(&sy->send_cv);
        pthread_cond_broadcast(&sy->mode_cv);
        pthread_mutex_unlock(&sy->mu);

        zvp_usb_fn_pthread_join_t fn_join =
            (zvp_usb_fn_pthread_join_t)resolve_pthread_sym("pthread_join");
        if (fn_join && ctx->worker_tid != 0u) {
            (void)fn_join((pthread_t)(uintptr_t)ctx->worker_tid, NULL);
        }
        ctx->worker_tid = 0u;
        if (sy->dbg_map_va) {
            usb_rec_sync_ext_rseq(sy, 0u, false);
        }
        usb_rec_free_maps(sy);
        pthread_cond_destroy(&sy->mode_cv);
        pthread_cond_destroy(&sy->send_cv);
        pthread_cond_destroy(&sy->job_cv);
        pthread_mutex_destroy(&sy->mu);
        free(sy);
        ctx->sync_state = NULL;
        ctx->worker_started = false;
    }
    if (g_active_usb_rec == ctx) {
        g_active_usb_rec = NULL;
    }
#endif
    ctx->initialized = false;
}
