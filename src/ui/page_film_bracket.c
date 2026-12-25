#include "zvp_ui_internal.h"
#if ZVP_FEAT_FILM_BRACKET

#define ZVP_FBRK_SUB_ROW_COUNT 5

typedef struct zvp_fbrk_sub_ctx {
    lv_obj_t *root;
    lv_obj_t *btn_back;
    lv_obj_t *lbl_head_info;
    lv_obj_t *lbl_status;

    zvp_ui_pm_row_t rows[ZVP_FBRK_SUB_ROW_COUNT];
    int             editing_row;
    void          (*on_exit)(zvp_ui_t *ui);
} zvp_fbrk_sub_ctx_t;

typedef struct zvp_fbrk_hud_ctx {
    lv_obj_t *win;
    lv_obj_t *lbl_progress;
    lv_obj_t *btn_exit;
    lv_obj_t *lbl_exit;
} zvp_fbrk_hud_ctx_t;

static zvp_fbrk_sub_ctx_t s_fbrk;
static zvp_fbrk_hud_ctx_t s_fbrk_hud;

/* ============================================================================
 * 槽位工具：值域 0=原厂 ST，1..num_slots-1=滤镜；槽位 C 额外允许 -1(无)
 * ========================================================================== */

static uint32_t fbrk_slot_count(const zvp_runtime_t *rt)
{
    uint32_t n = rt ? rt->lut.num_slots : 0u;
    return (n >= 1u) ? n : 1u;
}

static int fbrk_cycle_slot(int cur, int delta, uint32_t n, bool allow_none)
{
    int total = (int)n + (allow_none ? 1 : 0);
    if (total <= 0) {
        return 0;
    }
    int idx = cur + (allow_none ? 1 : 0); /* -1(无) -> 0，0 -> 1 ... */
    if (idx < 0) idx = 0;
    if (idx >= total) idx = total - 1;
    int steps = delta % total;
    idx = (idx + steps + total) % total;
    return allow_none ? (idx - 1) : idx;
}

static void fbrk_format_slot(const zvp_runtime_t *rt, int sel, char *buf, size_t cap)
{
    if (!buf || cap == 0u) {
        return;
    }
    if (sel == ZVP_FBRK_SLOT_NONE) {
        snprintf(buf, cap, "%s", ZVP_TR("无 (2 张模式)", "None (2 shots)", "Không (2 tấm)", "なし (2枚モード)", "ไม่มี (โหมด 2 ภาพ)", "Tanpa (2 foto)", "無 (2 張模式)"));
    } else if (sel == 0) {
        snprintf(buf, cap, "%s", ZVP_TR("原厂 ST", "Stock ST", "Gốc ST", "純正 ST", "เดิม ST", "ST Bawaan", "原廠 ST"));
    } else if (rt && (uint32_t)sel < rt->lut.num_slots && rt->lut.look_names[sel][0]) {
        snprintf(buf, cap, "%d %s", sel, rt->lut.look_names[sel]);
    } else {
        snprintf(buf, cap, "#%d", sel);
    }
}

void zvp_ui_fbrk_toggle_arm(zvp_runtime_t *rt, const char *src)
{
    if (!rt) {
        return;
    }
    if (zvp_fbrk_is_active(&rt->fbrk)) {
        (void)zvp_fbrk_cancel(&rt->fbrk, ZVP_FBRK_ERR_USER_CANCEL);
        zvp_logf("[fbrk] disarmed by %s", src ? src : "?");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
        return;
    }
#if ZVP_FEAT_DOUBLE_EXP
    if (zvp_dexp_is_active(&rt->dexp)) {
        zvp_logf("[fbrk] arm refused by %s: double exposure armed", src ? src : "?");
        zvp_ui_refresh(&rt->ui);
        return;
    }
#endif
    int rc = zvp_fbrk_arm(&rt->fbrk, zvp_monotonic_ms());
    if (rc == 0) {
        zvp_logf("[fbrk] armed by %s", src ? src : "?");
        /* 单点即时生效：直接关闭 C1 主菜单回到取景，画面切入槽位 A 并显示状态胶囊 */
        rt->input.menu_visible = false;
        zvp_ui_set_visible(&rt->ui, false);
    } else {
        zvp_logf("[fbrk] arm refused by %s rc=%d err=%s(%d)",
                 src ? src : "?", rc,
                 zvp_fbrk_err_name(rt->fbrk.last_err), (int)rt->fbrk.last_err);
        zvp_ui_refresh(&rt->ui);
    }
}

static void fbrk_apply_slot_step(zvp_runtime_t *rt, uint32_t row, int delta, const char *src)
{
    if (!rt || row > 2u) {
        return;
    }
    if (zvp_fbrk_is_active(&rt->fbrk)) {
        return;
    }
    uint32_t n = fbrk_slot_count(rt);
    zvp_fbrk_config_t cfg = rt->fbrk.cfg;
    if (row == 0u) {
        cfg.slot_a = (int16_t)fbrk_cycle_slot(cfg.slot_a, delta, n, false);
    } else if (row == 1u) {
        cfg.slot_b = (int16_t)fbrk_cycle_slot(cfg.slot_b, delta, n, false);
    } else {
        cfg.slot_c = (int16_t)fbrk_cycle_slot(cfg.slot_c, delta, n, true);
    }
    zvp_fbrk_set_config(&rt->fbrk, &cfg);
    zvp_runtime_save_prefs();
    zvp_logf("[fbrk] %s row=%u -> A=%d B=%d C=%d",
             src ? src : "?", (unsigned)row,
             (int)cfg.slot_a, (int)cfg.slot_b, (int)cfg.slot_c);
    zvp_ui_refresh(&rt->ui);
}

static int fbrk_load_favorites(zvp_runtime_t *rt)
{
    if (!rt) {
        return -1;
    }
    if (zvp_fbrk_is_active(&rt->fbrk)) {
        return -1;
    }
    const zvp_lut_ctx_t *lut = &rt->lut;
    int favs[3] = { 0, 0, 0 };
    int cnt = 0;
    for (uint32_t s = 1u; s < lut->num_slots && cnt < 3; ++s) {
        if (lut->favorite[s]) {
            favs[cnt++] = (int)s;
        }
    }
    if (cnt == 0) {
        zvp_logf("[fbrk] load favorites: none");
        return 0;
    }
    zvp_fbrk_config_t cfg = rt->fbrk.cfg;
    cfg.slot_a = (int16_t)favs[0];
    if (cnt >= 2) {
        cfg.slot_b = (int16_t)favs[1];
    } else if (cfg.slot_b == cfg.slot_a && fbrk_slot_count(rt) > 1u) {
        cfg.slot_b = (cfg.slot_a == 0) ? 1 : 0;
    }
    if (cnt >= 3) {
        cfg.slot_c = (int16_t)favs[2];
    } else if (cnt == 2) {
        cfg.slot_c = ZVP_FBRK_SLOT_NONE; /* 仅 2 款收藏时自动切 2 张模式 */
    }
    zvp_fbrk_set_config(&rt->fbrk, &cfg);
    zvp_runtime_save_prefs();
    zvp_logf("[fbrk] load favorites cnt=%d -> A=%d B=%d C=%d",
             cnt, (int)cfg.slot_a, (int)cfg.slot_b, (int)cfg.slot_c);
    return cnt;
}

/* ============================================================================
 * 配置子页（极简半透：A/B/C 槽位选择器 + 载入收藏前 3 款 + 武装开关）
 * ========================================================================== */

static void on_fbrk_back_clicked(lv_event_t *e)
{
    (void)e;
    s_fbrk.editing_row = -1;
    for (int i = 0; i < ZVP_FBRK_SUB_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_fbrk.rows[i].row, false);
    }
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt && s_fbrk.on_exit) {
        s_fbrk.on_exit(&rt->ui);
    }
}

static void on_fbrk_minus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_FBRK_SUB_ROW_COUNT) return;
    bool rep = (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED_REPEAT);
    zvp_ui_set_focus_obj(&rt->ui, s_fbrk.rows[row_idx].row);
    fbrk_apply_slot_step(rt, row_idx, -1, rep ? "touch_minus_rep" : "touch_minus");
}

static void on_fbrk_plus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_FBRK_SUB_ROW_COUNT) return;
    bool rep = (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED_REPEAT);
    zvp_ui_set_focus_obj(&rt->ui, s_fbrk.rows[row_idx].row);
    fbrk_apply_slot_step(rt, row_idx, 1, rep ? "touch_plus_rep" : "touch_plus");
}

static void fbrk_row_action(zvp_runtime_t *rt, uint32_t row_idx, const char *src)
{
    if (!rt || row_idx >= ZVP_FBRK_SUB_ROW_COUNT) {
        return;
    }
    if (row_idx <= 2u) {
        fbrk_apply_slot_step(rt, row_idx, 1, src);
    } else if (row_idx == 3u) {
        (void)fbrk_load_favorites(rt);
        zvp_ui_refresh(&rt->ui);
    } else if (row_idx == 4u) {
        zvp_ui_fbrk_toggle_arm(rt, src);
    }
}

static void on_fbrk_row_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_FBRK_SUB_ROW_COUNT) return;
    zvp_ui_set_focus_obj(&rt->ui, s_fbrk.rows[row_idx].row);
    fbrk_row_action(rt, row_idx, "touch_row");
}

void zvp_ui_fbrk_subpage_build(zvp_ui_t *ui, lv_obj_t *parent,
                               void (*on_exit)(zvp_ui_t *ui))
{
    (void)ui;
    memset(&s_fbrk, 0, sizeof(s_fbrk));
    s_fbrk.editing_row = -1;
    s_fbrk.root = parent;
    s_fbrk.on_exit = on_exit;

    (void)zvp_ui_make_m1_subhead(parent,
                                 ZVP_TR("胶片包围配置", "Film Bracket Config", "Cấu hình bao phim", "フィルムブラケット設定", "ตั้งค่าคร่อมฟิล์ม", "Bracket Film", "膠片包圍配置"),
                                 on_fbrk_back_clicked, NULL,
                                 &s_fbrk.btn_back, &s_fbrk.lbl_head_info);

    /* 顶部状态/提示条 (16, 66, 608x34) */
    lv_obj_t *st_bar = lv_obj_create(parent);
    lv_obj_set_pos(st_bar, 16, 66);
    lv_obj_set_size(st_bar, 608, 34);
    lv_obj_set_style_bg_color(st_bar, ZVP_COLOR_M1_CARD, 0);
    lv_obj_set_style_bg_opa(st_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(st_bar, 1, 0);
    lv_obj_set_style_border_color(st_bar, ZVP_COLOR_M1_BORDER, 0);
    lv_obj_set_style_radius(st_bar, 4, 0);
    lv_obj_set_style_pad_all(st_bar, 0, 0);
    lv_obj_clear_flag(st_bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    s_fbrk.lbl_status = zvp_ui_make_label(st_bar, "", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
    lv_obj_set_pos(s_fbrk.lbl_status, 12, 7);
    lv_obj_set_width(s_fbrk.lbl_status, 584);
    lv_label_set_long_mode(s_fbrk.lbl_status, LV_LABEL_LONG_CLIP);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_pos(list, 16, 106);
    lv_obj_set_size(list, 608, 314);
    lv_obj_set_style_bg_opa(list, 0, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 7, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    zvp_ui_style_scrollbar_3px(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

    static const char *const k_titles[ZVP_FBRK_SUB_ROW_COUNT] = {
        ZVP_TR("槽位 A (首张)", "Slot A (1st)", "Khe A (ảnh 1)", "スロット A (1枚目)", "ช่อง A (ใบที่ 1)", "Slot A (Ke-1)", "槽位 A (首張)"),
        ZVP_TR("槽位 B (第 2 张)", "Slot B (2nd)", "Khe B (ảnh 2)", "スロット B (2枚目)", "ช่อง B (ใบที่ 2)", "Slot B (Ke-2)", "槽位 B (第 2 張)"),
        ZVP_TR("槽位 C (第 3 张)", "Slot C (3rd)", "Khe C (ảnh 3)", "スロット C (3枚目)", "ช่อง C (ใบที่ 3)", "Slot C (Ke-3)", "槽位 C (第 3 張)"),
        ZVP_TR("载入收藏前 3 款", "Load Top 3 Favorites", "Lấy 3 yêu thích", "お気に入り上位3件を読込", "โหลดรายการโปรด 3 อันดับ", "Muat 3 Favorit Teratas", "載入收藏前 3 款"),
        ZVP_TR("武装开关", "Arm / Disarm", "Bật / Tắt", "待機スイッチ", "เปิด / ปิดใช้งาน", "Siaga / Batal", "武裝開關"),
    };

    for (uint32_t i = 0u; i < ZVP_FBRK_SUB_ROW_COUNT; ++i) {
        zvp_ui_make_m1_pm_row(list, k_titles[i],
                              on_fbrk_minus_clicked, on_fbrk_plus_clicked,
                              (void *)(uintptr_t)i, &s_fbrk.rows[i]);
        if (i <= 2u) {
            /* 槽位行：加宽数值区以容纳滤镜名称 */
            lv_obj_set_pos(s_fbrk.rows[i].lbl_val, 200, 14);
            lv_obj_set_width(s_fbrk.rows[i].lbl_val, 244);
            lv_obj_add_event_cb(s_fbrk.rows[i].row, on_fbrk_row_clicked,
                                LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        } else {
            /* 动作行：隐藏加减按钮，整行单点即时生效 */
            lv_obj_add_flag(s_fbrk.rows[i].btn_minus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_fbrk.rows[i].btn_plus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_fbrk.rows[i].lbl_val, 230, 14);
            lv_obj_set_width(s_fbrk.rows[i].lbl_val, 352);
            lv_obj_add_event_cb(s_fbrk.rows[i].row, on_fbrk_row_clicked,
                                LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        }
    }
}

void zvp_ui_fbrk_subpage_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt || !s_fbrk.rows[0].row) return;
    const zvp_fbrk_ctx_t *fb = &rt->fbrk;
    bool active = zvp_fbrk_is_active(fb);
    bool fb_running = false;
#if ZVP_FEAT_FOCUS_BRACKET
    fb_running = zvp_fb_is_running(&rt->fb);
#endif

    if (s_fbrk.lbl_head_info) {
        char hb[64];
        if (active) {
            uint8_t total = fb->shots_total ? fb->shots_total : 2u;
            snprintf(hb, sizeof(hb), ZVP_TR("武装中 %u/%u", "Armed %u/%u", "Đã bật %u/%u", "待機中 %u/%u", "พร้อม %u/%u", "Siaga %u/%u", "武裝中 %u/%u"),
                     (unsigned)fb->progress, (unsigned)total);
        } else {
            snprintf(hb, sizeof(hb), ZVP_TR("%u 张", "%u-shot", "%u tấm", "%u 枚", "%u ภาพ", "%u foto", "%u 張"),
                     (fb->cfg.slot_c >= 0) ? 3u : 2u);
        }
        zvp_ui_set_label_if_changed(s_fbrk.lbl_head_info, hb);
    }

    if (s_fbrk.lbl_status) {
        char sb[160];
        lv_color_t col = ZVP_COLOR_TEXT_SUB;
        if (fb_running) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("对焦包围正在运行，胶片包围已锁定（互斥）",
                            "Focus bracketing running; film bracket locked",
                            "Focus bracketing đang chạy, bao phim bị khóa",
                            "フォーカスブラケット動作中のためロック",
                            "ล็อกคร่อมฟิล์มระหว่างถ่ายคร่อมโฟกัส", "Bracket fokus aktif; bracket film terkunci", "對焦包圍正在執行，膠片包圍已鎖定（互斥）"));
            col = ZVP_COLOR_FOCUS_AMBER;
        } else if (active) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("已武装：按物理快门拍下 A，随后自动补拍 B/C",
                            "Armed: press physical shutter for A, B/C auto-follow",
                            "Đã bật: bấm màn trập vật lý cho A, tự chụp B/C",
                            "待機中: シャッターでA撮影後、B/C自動連写",
                            "พร้อม: กดชัตเตอร์ถ่าย A แล้วถ่าย B/C อัตโนมัติ", "Siaga: tekan rana fisik untuk A, B/C otomatis", "已武裝：按物理快門拍下 A，隨後自動補拍 B/C"));
            col = ZVP_COLOR_EDIT_GREEN;
        } else if (fb->last_err == ZVP_FBRK_ERR_FB_RUNNING) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("对焦包围运行中，无法开启胶片包围",
                            "Focus bracket running, cannot arm",
                            "Focus bracket đang chạy, không thể bật",
                            "フォーカスブラケット中は開始不可",
                            "ถ่ายคร่อมโฟกัสอยู่ เปิดไม่ได้", "Bracket fokus aktif, bracket film terkunci", "對焦包圍執行中，無法開啟膠片包圍"));
            col = ZVP_COLOR_FOCUS_AMBER;
        } else if (fb->last_err == ZVP_FBRK_ERR_IN_PLAYBACK ||
                   fb->last_err == ZVP_FBRK_ERR_RECORDING) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("当前处于回放/录像状态，无法开启",
                            "Playback/recording active, cannot arm",
                            "Đang phát lại/quay, không thể bật",
                            "再生/録画中は開始できません",
                            "ไม่สามารถเปิดขณะดูภาพหรืออัดวิดีโอ", "Mode putar/rekam aktif, tidak bisa siaga", "當前處於重播/錄影狀態，無法開啟"));
            col = ZVP_COLOR_FOCUS_AMBER;
        } else {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("选择 A/B/C 滤镜槽位，点击「立即启动」后按物理快门",
                            "Pick slots A/B/C, tap Start, then press physical shutter",
                            "Chọn khe A/B/C, bấm Bắt đầu rồi bấm màn trập vật lý",
                            "A/B/Cを選び「開始」後にシャッターを押す",
                            "เลือกช่อง A/B/C กดเริ่ม แล้วกดชัตเตอร์", "Pilih slot A/B/C, ketuk Mulai, lalu tekan rana", "選擇 A/B/C 濾鏡槽位，點選「立即啟動」後按物理快門"));
        }
        zvp_ui_set_label_if_changed(s_fbrk.lbl_status, sb);
        lv_obj_set_style_text_color(s_fbrk.lbl_status, col, 0);
    }

    char vbuf[80];
    fbrk_format_slot(rt, (int)fb->cfg.slot_a, vbuf, sizeof(vbuf));
    zvp_ui_set_label_if_changed(s_fbrk.rows[0].lbl_val, vbuf);
    lv_obj_set_style_text_color(s_fbrk.rows[0].lbl_val, ZVP_COLOR_FOCUS_AMBER, 0);

    fbrk_format_slot(rt, (int)fb->cfg.slot_b, vbuf, sizeof(vbuf));
    zvp_ui_set_label_if_changed(s_fbrk.rows[1].lbl_val, vbuf);
    lv_obj_set_style_text_color(s_fbrk.rows[1].lbl_val, ZVP_COLOR_FOCUS_AMBER, 0);

    fbrk_format_slot(rt, (int)fb->cfg.slot_c, vbuf, sizeof(vbuf));
    zvp_ui_set_label_if_changed(s_fbrk.rows[2].lbl_val, vbuf);
    lv_obj_set_style_text_color(s_fbrk.rows[2].lbl_val,
                                (fb->cfg.slot_c < 0) ? ZVP_COLOR_TEXT_SUB : ZVP_COLOR_FOCUS_AMBER, 0);

    zvp_ui_set_label_if_changed(s_fbrk.rows[3].lbl_val,
                                ZVP_TR("一键填充 >", "Fill >", "Điền >", "一括読込 >", "เติมเลย >", "Isi Cepat >", "一鍵填充 >"));
    lv_obj_set_style_text_color(s_fbrk.rows[3].lbl_val, ZVP_COLOR_EDIT_GREEN, 0);

    if (active) {
        zvp_ui_set_label_if_changed(s_fbrk.rows[4].lbl_val,
                                    ZVP_TR("退出武装 >", "Disarm >", "Tắt >", "待機解除 >", "ปิดใช้งาน >", "Batal >", "退出武裝 >"));
        lv_obj_set_style_text_color(s_fbrk.rows[4].lbl_val, ZVP_COLOR_DANGER_RED, 0);
    } else {
        zvp_ui_set_label_if_changed(s_fbrk.rows[4].lbl_val,
                                    ZVP_TR("立即启动 >", "Start >", "Bắt đầu >", "開始 >", "เริ่ม >", "Mulai >", "立即啟動 >"));
        lv_obj_set_style_text_color(s_fbrk.rows[4].lbl_val,
                                    fb_running ? ZVP_COLOR_TEXT_DIS : ZVP_COLOR_EDIT_GREEN, 0);
    }
}

lv_obj_t *zvp_ui_fbrk_subpage_initial_focus(void)
{
    return s_fbrk.rows[0].row ? s_fbrk.rows[0].row : s_fbrk.btn_back;
}

bool zvp_ui_fbrk_subpage_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    if (!ui || !rt || !s_fbrk.rows[0].row) return false;

    if (s_fbrk.editing_row >= 0 && s_fbrk.editing_row < 3) {
        int r = s_fbrk.editing_row;
        if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_PREV)) {
            fbrk_apply_slot_step(rt, (uint32_t)r, -1, "key_edit");
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_NEXT)) {
            fbrk_apply_slot_step(rt, (uint32_t)r, 1, "key_edit");
            return true;
        }
        if (act_mask & ZVP_ACT_NAV_ENTER) {
            zvp_ui_set_row_editing(s_fbrk.rows[r].row, false);
            s_fbrk.editing_row = -1;
            return true;
        }
        return true;
    }

    lv_obj_t *cur = ui->focused_obj;
    if (cur == s_fbrk.btn_back) {
        if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_LEFT)) {
            if (s_fbrk.on_exit) s_fbrk.on_exit(ui);
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT | ZVP_ACT_NAV_RIGHT)) {
            zvp_ui_set_focus_obj(ui, s_fbrk.rows[0].row);
            return true;
        }
        return true;
    }

    int cur_idx = 0;
    for (int i = 0; i < ZVP_FBRK_SUB_ROW_COUNT; ++i) {
        if (cur == s_fbrk.rows[i].row) {
            cur_idx = i;
            break;
        }
    }

    if (act_mask & (ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_PREV)) {
        if (cur_idx == 0) zvp_ui_set_focus_obj(ui, s_fbrk.btn_back);
        else zvp_ui_set_focus_obj(ui, s_fbrk.rows[cur_idx - 1].row);
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT)) {
        if (cur_idx + 1 < ZVP_FBRK_SUB_ROW_COUNT) {
            zvp_ui_set_focus_obj(ui, s_fbrk.rows[cur_idx + 1].row);
        }
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_LEFT) {
        if (s_fbrk.on_exit) s_fbrk.on_exit(ui);
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_RIGHT)) {
        if (cur_idx <= 2) {
            if (act_mask & ZVP_ACT_NAV_ENTER) {
                s_fbrk.editing_row = cur_idx;
                zvp_ui_set_row_editing(s_fbrk.rows[cur_idx].row, true);
            } else {
                fbrk_apply_slot_step(rt, (uint32_t)cur_idx, 1, "key");
            }
        } else {
            fbrk_row_action(rt, (uint32_t)cur_idx, "key");
        }
        return true;
    }
    return false;
}

/* ============================================================================
 * 取景态半透状态胶囊（ZVP_FBRK_HUD_X/Y/W/H，单触退出）
 * ========================================================================== */

static void on_fbrk_hud_exit_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    if (zvp_fbrk_is_active(&rt->fbrk)) {
        (void)zvp_fbrk_cancel(&rt->fbrk, ZVP_FBRK_ERR_USER_CANCEL);
        zvp_logf("[fbrk] hud exit clicked");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
    }
}

void zvp_ui_fbrk_hud_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_fbrk_hud, 0, sizeof(s_fbrk_hud));

    s_fbrk_hud.win = lv_obj_create(scr);
    lv_obj_set_pos(s_fbrk_hud.win, ZVP_FBRK_HUD_X, ZVP_FBRK_HUD_Y);
    lv_obj_set_size(s_fbrk_hud.win, ZVP_FBRK_HUD_W, ZVP_FBRK_HUD_H);
    lv_obj_set_style_bg_color(s_fbrk_hud.win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_fbrk_hud.win, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_fbrk_hud.win, 1, 0);
    lv_obj_set_style_border_color(s_fbrk_hud.win, ZVP_COLOR_WHITE, 0);
    lv_obj_set_style_border_opa(s_fbrk_hud.win, ZVP_UI_OPA_B1_DIVIDER, 0);
    lv_obj_set_style_radius(s_fbrk_hud.win, 0, 0);
    lv_obj_set_style_shadow_width(s_fbrk_hud.win, 0, 0);
    lv_obj_set_style_pad_all(s_fbrk_hud.win, 0, 0);
    lv_obj_clear_flag(s_fbrk_hud.win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fbrk_hud.win, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fbrk_hud.win, on_fbrk_hud_exit_clicked, LV_EVENT_CLICKED, NULL);

    s_fbrk_hud.lbl_progress = zvp_ui_make_label(s_fbrk_hud.win, "", &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_obj_set_pos(s_fbrk_hud.lbl_progress, 12, 9);
    lv_obj_set_width(s_fbrk_hud.lbl_progress, 288);
    lv_label_set_long_mode(s_fbrk_hud.lbl_progress, LV_LABEL_LONG_CLIP);

    (void)zvp_ui_make_divider(s_fbrk_hud.win, 304, 6, 1, 30, ZVP_UI_OPA_B1_DIVIDER);

    s_fbrk_hud.btn_exit = lv_button_create(s_fbrk_hud.win);
    lv_obj_set_pos(s_fbrk_hud.btn_exit, 306, 1);
    lv_obj_set_size(s_fbrk_hud.btn_exit, 92, 40);
    zvp_ui_style_frameless_item(s_fbrk_hud.btn_exit);
    lv_obj_add_event_cb(s_fbrk_hud.btn_exit, on_fbrk_hud_exit_clicked, LV_EVENT_CLICKED, NULL);
    s_fbrk_hud.lbl_exit = zvp_ui_make_label(s_fbrk_hud.btn_exit,
                                            ZVP_TR("退出(OK)", "Exit(OK)", "Thoát", "終了(OK)", "ออก(OK)", "Keluar(OK)", "退出(OK)"),
                                            &zvp_font_zh18, ZVP_COLOR_DANGER_RED);
    lv_obj_center(s_fbrk_hud.lbl_exit);

    lv_obj_add_flag(s_fbrk_hud.win, LV_OBJ_FLAG_HIDDEN);
}

void zvp_ui_fbrk_hud_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt || !s_fbrk_hud.lbl_progress) return;
    const zvp_fbrk_ctx_t *fb = &rt->fbrk;
    char pbuf[64];
    char slot_letter = (fb->cur_slot_idx == 0u) ? 'A'
                     : ((fb->cur_slot_idx == 1u) ? 'B' : 'C');
    uint8_t total = fb->shots_total ? fb->shots_total : 2u;
    uint8_t shown = (uint8_t)((fb->progress < total) ? (fb->progress + 1u) : total);
    snprintf(pbuf, sizeof(pbuf), ZVP_TR("胶片包围 %c %u/%u", "Film %c %u/%u", "Phim %c %u/%u", "フィルム %c %u/%u", "ฟิล์ม %c %u/%u", "Film %c %u/%u", "膠片包圍 %c %u/%u"),
             slot_letter, (unsigned)shown, (unsigned)total);
    zvp_ui_set_label_if_changed(s_fbrk_hud.lbl_progress, pbuf);
}

void zvp_ui_fbrk_hud_sync(zvp_ui_t *ui, bool show_hud)
{
    (void)ui;
    if (!s_fbrk_hud.win) return;
    if (show_hud) {
        zvp_ui_fbrk_hud_refresh(ui, zvp_runtime_get());
        lv_obj_clear_flag(s_fbrk_hud.win, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_fbrk_hud.win, LV_OBJ_FLAG_HIDDEN);
    }
}

bool zvp_ui_fbrk_hud_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    (void)ui;
    if (!rt || !(act_mask & ZVP_ACT_NAV_ENTER)) return false;
    if (zvp_fbrk_is_active(&rt->fbrk)) {
        (void)zvp_fbrk_cancel(&rt->fbrk, ZVP_FBRK_ERR_USER_CANCEL);
        zvp_logf("[fbrk] hud exit by OK key");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
        return true;
    }
    return false;
}

void zvp_ui_fbrk_format_summary(const zvp_runtime_t *rt, char *buf, size_t cap, bool *out_active)
{
    if (!rt || !buf || cap == 0u) return;
    const zvp_fbrk_ctx_t *fb = &rt->fbrk;
    bool active = zvp_fbrk_is_active(fb);
    if (out_active) *out_active = active;
    char sa[48], sb[48], sc[48];
    fbrk_format_slot(rt, (int)fb->cfg.slot_a, sa, sizeof(sa));
    fbrk_format_slot(rt, (int)fb->cfg.slot_b, sb, sizeof(sb));
    fbrk_format_slot(rt, (int)fb->cfg.slot_c, sc, sizeof(sc));
    if (active) {
        snprintf(buf, cap,
                 ZVP_TR("已武装: A %s · B %s · C %s",
                        "Armed: A %s · B %s · C %s",
                        "Đã bật: A %s · B %s · C %s",
                        "待機中: A %s · B %s · C %s",
                        "พร้อม: A %s · B %s · C %s", "Siaga: A %s · B %s · C %s", "已武裝: A %s · B %s · C %s"),
                 sa, sb, sc);
    } else {
        snprintf(buf, cap,
                 ZVP_TR("未启用 · A %s · B %s · C %s",
                        "Idle · A %s · B %s · C %s",
                        "Tắt · A %s · B %s · C %s",
                        "停止 · A %s · B %s · C %s",
                        "ปิด · A %s · B %s · C %s", "Nonaktif · A %s · B %s · C %s", "未啟用 · A %s · B %s · C %s"),
                 sa, sb, sc);
    }
}

void zvp_ui_fbrk_reset_state(void)
{
    s_fbrk.editing_row = -1;
    for (int i = 0; i < ZVP_FBRK_SUB_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_fbrk.rows[i].row, false);
    }
}

#endif /* ZVP_FEAT_FILM_BRACKET */
