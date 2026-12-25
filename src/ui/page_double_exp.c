#include "zvp_ui_internal.h"
#if ZVP_FEAT_DOUBLE_EXP

#define ZVP_DEXP_SUB_ROW_COUNT 5

typedef struct zvp_dexp_sub_ctx {
    lv_obj_t *root;
    lv_obj_t *btn_back;
    lv_obj_t *lbl_head_info;
    lv_obj_t *lbl_status;
    zvp_ui_pm_row_t rows[ZVP_DEXP_SUB_ROW_COUNT];
    int editing_row;
    void (*on_exit)(zvp_ui_t *ui);
} zvp_dexp_sub_ctx_t;

typedef struct zvp_dexp_hud_ctx {
    lv_obj_t *win;
    lv_obj_t *lbl_progress;
    lv_obj_t *btn_rewind;
    lv_obj_t *lbl_rewind;
    lv_obj_t *btn_exit;
    lv_obj_t *lbl_exit;
} zvp_dexp_hud_ctx_t;

typedef struct zvp_dexp_ghost_ctx {
    lv_obj_t *img;
    lv_image_dsc_t dsc;
    uint32_t shown_generation;
    bool src_attached;
} zvp_dexp_ghost_ctx_t;

static zvp_dexp_sub_ctx_t s_dexp_sub;
static zvp_dexp_hud_ctx_t s_dexp_hud;
static zvp_dexp_ghost_ctx_t s_dexp_ghost;

static const char *dexp_blend_ui_name(uint8_t mode)
{
    switch ((zvp_dexp_blend_t)mode) {
    case ZVP_DEXP_BLEND_LIGHTEN:
        return ZVP_TR("变亮", "Lighten", "Sáng hơn", "比較(明)", "สว่างกว่า", "Terang", "變亮");
    case ZVP_DEXP_BLEND_AVERAGE:
        return ZVP_TR("平均", "Average", "Trung bình", "平均", "เฉลี่ย", "Rata-rata", "平均");
    case ZVP_DEXP_BLEND_WEIGHTED:
        return ZVP_TR("加权", "Weighted", "Gia trọng", "加重平均", "ถ่วงน้ำหนัก", "Berbobot", "加權");
    case ZVP_DEXP_BLEND_MULTIPLY:
        return ZVP_TR("正片叠底", "Multiply", "Nhân", "乗算", "คูณ", "Kali", "正片疊底");
    case ZVP_DEXP_BLEND_SCREEN:
    default:
        return ZVP_TR("滤色", "Screen", "Màn hình", "スクリーン", "สกรีน", "Layar", "濾色");
    }
}

static const char *dexp_alpha_ui_name(uint8_t a)
{
    switch ((zvp_dexp_alpha_t)a) {
    case ZVP_DEXP_ALPHA_OFF: return ZVP_TR("关闭", "Off", "Tắt", "切", "ปิด", "Mati", "關閉");
    case ZVP_DEXP_ALPHA_25:  return ZVP_TR("轻柔 25%", "Soft 25%", "Nhẹ 25%", "弱 25%", "จาง 25%", "Halus 25%", "輕柔 25%");
    case ZVP_DEXP_ALPHA_60:  return ZVP_TR("清晰 60%", "Clear 60%", "Rõ 60%", "濃 60%", "ชัด 60%", "Jelas 60%", "清晰 60%");
    case ZVP_DEXP_ALPHA_40:
    default:                 return ZVP_TR("标准 40%", "Std 40%", "Chuẩn 40%", "標準 40%", "ปกติ 40%", "Std 40%", "標準 40%");
    }
}

static const char *dexp_quality_ui_name(uint8_t q)
{
    if ((zvp_dexp_quality_t)q == ZVP_DEXP_QUALITY_HD) {
        return ZVP_TR("高清 (半幅)", "HD (Half-Res)", "Nét (1/2)", "高画質 (1/2)", "HD (ครึ่งขนาด)", "HD (Setengah)", "高畫質 (半幅)");
    }
    return ZVP_TR("标准 (预览图)", "Std (Preview)", "Chuẩn (Xem)", "標準 (プレビュー)", "มาตรฐาน (พรีวิว)", "Std (Pratinjau)", "標準 (預覽圖)");
}

static void dexp_cycle_config(zvp_runtime_t *rt, uint32_t row, int delta, const char *src)
{
    if (!rt || row > 2u) return;
    if (zvp_dexp_is_active(&rt->dexp)) return;
    zvp_dexp_config_t cfg = rt->dexp.cfg;
    if (row == 0u) {
        int n = (int)ZVP_DEXP_BLEND_COUNT;
        int v = ((int)cfg.blend_mode + delta) % n;
        if (v < 0) v += n;
        cfg.blend_mode = (uint8_t)v;
    } else if (row == 1u) {
        int n = (int)ZVP_DEXP_ALPHA_COUNT;
        int v = ((int)cfg.ghost_alpha + delta) % n;
        if (v < 0) v += n;
        cfg.ghost_alpha = (uint8_t)v;
    } else {
        int n = (int)ZVP_DEXP_QUALITY_COUNT;
        int v = ((int)cfg.quality + delta) % n;
        if (v < 0) v += n;
        cfg.quality = (uint8_t)v;
    }
    zvp_dexp_set_config(&rt->dexp, &cfg);
    zvp_runtime_save_prefs();
    zvp_logf("[dexp] %s row=%u -> blend=%u alpha=%u q=%u",
             src ? src : "?", (unsigned)row,
             (unsigned)cfg.blend_mode, (unsigned)cfg.ghost_alpha, (unsigned)cfg.quality);
    zvp_ui_refresh(&rt->ui);
}

void zvp_ui_dexp_toggle_arm(zvp_runtime_t *rt, const char *src)
{
    if (!rt) return;
    if (zvp_dexp_is_active(&rt->dexp)) {
        (void)zvp_dexp_cancel(&rt->dexp, ZVP_DEXP_ERR_CANCELED);
        zvp_logf("[dexp] disarmed by %s", src ? src : "?");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
        return;
    }
    int rc = zvp_dexp_arm(&rt->dexp, zvp_monotonic_ms());
    if (rc == 0) {
        zvp_logf("[dexp] armed by %s", src ? src : "?");
        rt->input.menu_visible = false;
        zvp_ui_set_visible(&rt->ui, false);
    } else {
        zvp_logf("[dexp] arm refused by %s rc=%d err=%s(%d)",
                 src ? src : "?", rc,
                 zvp_dexp_err_name(rt->dexp.last_err), (int)rt->dexp.last_err);
        zvp_ui_refresh(&rt->ui);
    }
}

static void dexp_rewind_action(zvp_runtime_t *rt, const char *src)
{
    if (!rt) return;
    int rc = zvp_dexp_rewind_first(&rt->dexp, zvp_monotonic_ms());
    zvp_logf("[dexp] rewind1 by %s rc=%d", src ? src : "?", rc);
    zvp_ui_refresh(&rt->ui);
    zvp_ui_sync_overlay(&rt->ui);
}

static void on_dexp_back_clicked(lv_event_t *e)
{
    (void)e;
    s_dexp_sub.editing_row = -1;
    for (int i = 0; i < ZVP_DEXP_SUB_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_dexp_sub.rows[i].row, false);
    }
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt && s_dexp_sub.on_exit) {
        s_dexp_sub.on_exit(&rt->ui);
    }
}

static void on_dexp_minus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_DEXP_SUB_ROW_COUNT) return;
    zvp_ui_set_focus_obj(&rt->ui, s_dexp_sub.rows[row_idx].row);
    dexp_cycle_config(rt, row_idx, -1, "touch_minus");
}

static void on_dexp_plus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_DEXP_SUB_ROW_COUNT) return;
    zvp_ui_set_focus_obj(&rt->ui, s_dexp_sub.rows[row_idx].row);
    dexp_cycle_config(rt, row_idx, 1, "touch_plus");
}

static void dexp_row_action(zvp_runtime_t *rt, uint32_t row_idx, const char *src)
{
    if (!rt || row_idx >= ZVP_DEXP_SUB_ROW_COUNT) return;
    if (row_idx <= 2u) {
        dexp_cycle_config(rt, row_idx, 1, src);
    } else if (row_idx == 3u) {
        zvp_ui_dexp_toggle_arm(rt, src);
    } else {
        dexp_rewind_action(rt, src);
    }
}

static void on_dexp_row_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_DEXP_SUB_ROW_COUNT) return;
    zvp_ui_set_focus_obj(&rt->ui, s_dexp_sub.rows[row_idx].row);
    dexp_row_action(rt, row_idx, "touch_row");
}

void zvp_ui_dexp_subpage_build(zvp_ui_t *ui, lv_obj_t *parent,
                               void (*on_exit)(zvp_ui_t *ui))
{
    (void)ui;
    memset(&s_dexp_sub, 0, sizeof(s_dexp_sub));
    s_dexp_sub.editing_row = -1;
    s_dexp_sub.root = parent;
    s_dexp_sub.on_exit = on_exit;

    (void)zvp_ui_make_m1_subhead(parent,
                                 ZVP_TR("双重曝光配置", "Double Exposure", "Cấu hình phơi kép", "多重露光設定", "ตั้งค่าภาพซ้อน", "Eksposur Ganda", "雙重曝光配置"),
                                 on_dexp_back_clicked, NULL,
                                 &s_dexp_sub.btn_back, &s_dexp_sub.lbl_head_info);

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
    s_dexp_sub.lbl_status = zvp_ui_make_label(st_bar, "", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
    lv_obj_set_pos(s_dexp_sub.lbl_status, 12, 7);
    lv_obj_set_width(s_dexp_sub.lbl_status, 584);
    lv_label_set_long_mode(s_dexp_sub.lbl_status, LV_LABEL_LONG_CLIP);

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

    static const char *const k_titles[ZVP_DEXP_SUB_ROW_COUNT] = {
        ZVP_TR("混合模式", "Blend Mode", "Chế độ trộn", "合成モード", "โหมดผสาน", "Mode Campur", "混合模式"),
        ZVP_TR("鬼影透明度", "Ghost Opacity", "Độ mờ bóng ma", "ガイド透過度", "ความทึบภาพเงา", "Opasitas Bayangan", "鬼影透明度"),
        ZVP_TR("输出画质", "Output Quality", "Chất lượng xuất", "出力画質", "คุณภาพไฟล์", "Kualitas Output", "輸出畫質"),
        ZVP_TR("武装开关", "Arm / Disarm", "Bật / Tắt", "待機スイッチ", "เปิด / ปิดใช้งาน", "Siaga / Batal", "武裝開關"),
        ZVP_TR("重拍第 1 张", "Retake Shot 1", "Chụp lại ảnh 1", "1枚目を撮り直す", "ถ่ายภาพ 1 ใหม่", "Ulang Foto 1", "重拍第 1 張"),
    };

    for (uint32_t i = 0u; i < ZVP_DEXP_SUB_ROW_COUNT; ++i) {
        zvp_ui_make_m1_pm_row(list, k_titles[i],
                              on_dexp_minus_clicked, on_dexp_plus_clicked,
                              (void *)(uintptr_t)i, &s_dexp_sub.rows[i]);
        if (i <= 2u) {
            lv_obj_set_pos(s_dexp_sub.rows[i].lbl_val, 200, 14);
            lv_obj_set_width(s_dexp_sub.rows[i].lbl_val, 244);
            lv_obj_add_event_cb(s_dexp_sub.rows[i].row, on_dexp_row_clicked,
                                LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        } else {
            lv_obj_add_flag(s_dexp_sub.rows[i].btn_minus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_dexp_sub.rows[i].btn_plus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_dexp_sub.rows[i].lbl_val, 230, 14);
            lv_obj_set_width(s_dexp_sub.rows[i].lbl_val, 352);
            lv_obj_add_event_cb(s_dexp_sub.rows[i].row, on_dexp_row_clicked,
                                LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        }
    }
}

void zvp_ui_dexp_subpage_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt || !s_dexp_sub.rows[0].row) return;
    const zvp_dexp_ctx_t *dx = &rt->dexp;
    bool active = zvp_dexp_is_active(dx);
    bool fb_running = false;
    bool fbrk_active = false;
    bool pose_active = false;
#if ZVP_FEAT_FOCUS_BRACKET
    fb_running = zvp_fb_is_running(&rt->fb);
#endif
#if ZVP_FEAT_FILM_BRACKET
    fbrk_active = zvp_fbrk_is_active(&rt->fbrk);
#endif
#if ZVP_FEAT_POSE_GUIDE
    pose_active = zvp_pose_is_active(&rt->pose);
#endif

    if (s_dexp_sub.lbl_head_info) {
        char hb[64];
        if (active) {
            snprintf(hb, sizeof(hb), "%s", zvp_dexp_state_name(dx->state));
        } else {
            snprintf(hb, sizeof(hb), "%s", dexp_blend_ui_name(dx->cfg.blend_mode));
        }
        zvp_ui_set_label_if_changed(s_dexp_sub.lbl_head_info, hb);
    }

    if (s_dexp_sub.lbl_status) {
        char sb[160];
        lv_color_t col = ZVP_COLOR_TEXT_SUB;
        if (active) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("已武装：拍第 1 张后可切滤镜再拍第 2 张",
                            "Armed: shoot 1st, switch filter, shoot 2nd",
                            "Đã bật: chụp ảnh 1, đổi lọc, chụp ảnh 2",
                            "待機中: 1枚目撮影後にフィルタ切替可",
                            "พร้อม: ถ่ายใบ 1 เปลี่ยนฟิลเตอร์ แล้วถ่ายใบ 2", "Siaga: foto 1, ganti filter, foto 2", "已武裝：拍第 1 張後可切濾鏡再拍第 2 張"));
            col = ZVP_COLOR_EDIT_GREEN;
        } else if (dx->toast_msg[0] && dx->toast_until_ms != 0u) {
            snprintf(sb, sizeof(sb), "%s", dx->toast_msg);
            col = (dx->last_err == ZVP_DEXP_ERR_NONE) ? ZVP_COLOR_EDIT_GREEN : ZVP_COLOR_FOCUS_AMBER;
        } else if (fb_running || fbrk_active) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("对焦/胶片包围运行中，双重曝光已锁定（互斥）",
                            "Focus/Film bracket active; Double Exposure locked",
                            "Focus/Bao phim đang chạy, phơi kép bị khóa",
                            "ブラケット動作中のため多重露光はロック",
                            "ล็อกภาพซ้อนระหว่างถ่ายคร่อม", "Bracket fokus/film aktif; Eksposur Ganda terkunci", "對焦/膠片包圍執行中，雙重曝光已鎖定（互斥）"));
            col = ZVP_COLOR_FOCUS_AMBER;
        } else if (pose_active) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("姿势引导开启中，双重曝光已锁定（互斥）",
                            "Pose Guide active; Double Exposure locked",
                            "Dáng mẫu đang bật, phơi kép bị khóa",
                            "ポーズガイド有効中は多重露光ロック",
                            "ล็อกภาพซ้อนเมื่อเปิดไกด์ท่าโพส", "Panduan Pose aktif; Eksposur Ganda terkunci", "姿勢引導開啟中，雙重曝光已鎖定（互斥）"));
            col = ZVP_COLOR_FOCUS_AMBER;
        } else if (dx->last_err == ZVP_DEXP_ERR_IN_PLAYBACK ||
                   dx->last_err == ZVP_DEXP_ERR_RECORDING) {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("当前处于回放/录像状态，无法开启",
                            "Playback/recording active, cannot arm",
                            "Đang phát lại/quay, không thể bật",
                            "再生/録画中は開始できません",
                            "ไม่สามารถเปิดขณะดูภาพหรืออัดวิดีโอ", "Mode putar/rekam aktif, tidak bisa siaga", "當前處於重播/錄影狀態，無法開啟"));
            col = ZVP_COLOR_FOCUS_AMBER;
        } else {
            snprintf(sb, sizeof(sb), "%s",
                     ZVP_TR("第 1 张经硬件滤镜直出，第 2 张可现场切换滤镜后叠加",
                            "Shot 1 uses hardware filter; switch filter before shot 2",
                            "Ảnh 1 qua lọc phần cứng; đổi lọc trước ảnh 2",
                            "1枚目はHWフィルタ直出し、2枚目で切替合成",
                            "ใบ 1 ใช้ฟิลเตอร์จริง ใบ 2 สลับฟิลเตอร์ซ้อนได้", "Foto 1 pakai filter; ganti filter sebelum foto 2", "第 1 張經硬體濾鏡直出，第 2 張可現場切換濾鏡後疊加"));
        }
        zvp_ui_set_label_if_changed(s_dexp_sub.lbl_status, sb);
        lv_obj_set_style_text_color(s_dexp_sub.lbl_status, col, 0);
    }

    zvp_ui_set_label_if_changed(s_dexp_sub.rows[0].lbl_val,
                                dexp_blend_ui_name(dx->cfg.blend_mode));
    lv_obj_set_style_text_color(s_dexp_sub.rows[0].lbl_val, ZVP_COLOR_FOCUS_AMBER, 0);

    zvp_ui_set_label_if_changed(s_dexp_sub.rows[1].lbl_val,
                                dexp_alpha_ui_name(dx->cfg.ghost_alpha));
    lv_obj_set_style_text_color(s_dexp_sub.rows[1].lbl_val, ZVP_COLOR_FOCUS_AMBER, 0);

    zvp_ui_set_label_if_changed(s_dexp_sub.rows[2].lbl_val,
                                dexp_quality_ui_name(dx->cfg.quality));
    lv_obj_set_style_text_color(s_dexp_sub.rows[2].lbl_val, ZVP_COLOR_WHITE, 0);

    if (active) {
        zvp_ui_set_label_if_changed(s_dexp_sub.rows[3].lbl_val,
                                    ZVP_TR("退出武装 >", "Disarm >", "Tắt >", "待機解除 >", "ปิดใช้งาน >", "Batal >", "退出武裝 >"));
        lv_obj_set_style_text_color(s_dexp_sub.rows[3].lbl_val, ZVP_COLOR_DANGER_RED, 0);
    } else {
        zvp_ui_set_label_if_changed(s_dexp_sub.rows[3].lbl_val,
                                    ZVP_TR("立即启动 >", "Start >", "Bắt đầu >", "開始 >", "เริ่ม >", "Mulai >", "立即啟動 >"));
        lv_obj_set_style_text_color(s_dexp_sub.rows[3].lbl_val,
                                    (fb_running || fbrk_active || pose_active)
                                        ? ZVP_COLOR_TEXT_DIS
                                        : ZVP_COLOR_EDIT_GREEN, 0);
    }

    if (dx->state == ZVP_DEXP_ARMED_2 || dx->state == ZVP_DEXP_DECODE_GHOST) {
        zvp_ui_set_label_if_changed(s_dexp_sub.rows[4].lbl_val,
                                    ZVP_TR("重拍第 1 张 >", "Retake 1 >", "Chụp lại 1 >", "1枚目再撮 >", "ถ่ายใบ 1 ใหม่ >", "Ulang 1 >", "重拍第 1 張 >"));
        lv_obj_set_style_text_color(s_dexp_sub.rows[4].lbl_val, ZVP_COLOR_FOCUS_AMBER, 0);
    } else {
        zvp_ui_set_label_if_changed(s_dexp_sub.rows[4].lbl_val,
                                    ZVP_TR("无第 1 张", "No Shot 1", "Chưa có ảnh 1", "1枚目なし", "ยังไม่มีใบ 1", "Belum ada 1", "無第 1 張"));
        lv_obj_set_style_text_color(s_dexp_sub.rows[4].lbl_val, ZVP_COLOR_TEXT_DIS, 0);
    }
}

lv_obj_t *zvp_ui_dexp_subpage_initial_focus(void)
{
    return s_dexp_sub.rows[0].row ? s_dexp_sub.rows[0].row : s_dexp_sub.btn_back;
}

bool zvp_ui_dexp_subpage_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    if (!ui || !rt || !s_dexp_sub.rows[0].row) return false;

    if (s_dexp_sub.editing_row >= 0 && s_dexp_sub.editing_row < 3) {
        int r = s_dexp_sub.editing_row;
        if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_PREV)) {
            dexp_cycle_config(rt, (uint32_t)r, -1, "key_edit");
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_NEXT)) {
            dexp_cycle_config(rt, (uint32_t)r, 1, "key_edit");
            return true;
        }
        if (act_mask & ZVP_ACT_NAV_ENTER) {
            zvp_ui_set_row_editing(s_dexp_sub.rows[r].row, false);
            s_dexp_sub.editing_row = -1;
            return true;
        }
        return true;
    }

    lv_obj_t *cur = ui->focused_obj;
    if (cur == s_dexp_sub.btn_back) {
        if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_LEFT)) {
            if (s_dexp_sub.on_exit) s_dexp_sub.on_exit(ui);
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT | ZVP_ACT_NAV_RIGHT)) {
            zvp_ui_set_focus_obj(ui, s_dexp_sub.rows[0].row);
            return true;
        }
        return true;
    }

    int cur_idx = 0;
    for (int i = 0; i < ZVP_DEXP_SUB_ROW_COUNT; ++i) {
        if (cur == s_dexp_sub.rows[i].row) {
            cur_idx = i;
            break;
        }
    }

    if (act_mask & (ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_PREV)) {
        if (cur_idx == 0) zvp_ui_set_focus_obj(ui, s_dexp_sub.btn_back);
        else zvp_ui_set_focus_obj(ui, s_dexp_sub.rows[cur_idx - 1].row);
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT)) {
        if (cur_idx + 1 < ZVP_DEXP_SUB_ROW_COUNT) {
            zvp_ui_set_focus_obj(ui, s_dexp_sub.rows[cur_idx + 1].row);
        }
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_LEFT) {
        if (s_dexp_sub.on_exit) s_dexp_sub.on_exit(ui);
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_RIGHT)) {
        if (cur_idx <= 2) {
            if (act_mask & ZVP_ACT_NAV_ENTER) {
                s_dexp_sub.editing_row = cur_idx;
                zvp_ui_set_row_editing(s_dexp_sub.rows[cur_idx].row, true);
            } else {
                dexp_cycle_config(rt, (uint32_t)cur_idx, 1, "key");
            }
        } else {
            dexp_row_action(rt, (uint32_t)cur_idx, "key");
        }
        return true;
    }
    return false;
}

/* ============================================================================
 * 取景态半透明鬼影图层（LVGL ARGB8888 图像，随统一 rot180 blit 自动镜像）
 * ========================================================================== */

void zvp_ui_dexp_ghost_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_dexp_ghost, 0, sizeof(s_dexp_ghost));
    if (!scr) return;
    s_dexp_ghost.img = lv_image_create(scr);
    lv_obj_set_pos(s_dexp_ghost.img, 0, 0);
    lv_obj_set_size(s_dexp_ghost.img, ZVP_SCREEN_WIDTH, ZVP_SCREEN_HEIGHT);
    lv_obj_set_style_bg_opa(s_dexp_ghost.img, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_dexp_ghost.img, 0, 0);
    lv_obj_set_style_pad_all(s_dexp_ghost.img, 0, 0);
    lv_obj_clear_flag(s_dexp_ghost.img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_image_set_inner_align(s_dexp_ghost.img, LV_IMAGE_ALIGN_TOP_LEFT);
    /* 鬼影必须位于构图遮罩/HUD/调色盘/抽屉/菜单之下 */
    lv_obj_move_background(s_dexp_ghost.img);
    lv_obj_add_flag(s_dexp_ghost.img, LV_OBJ_FLAG_HIDDEN);
}

void zvp_ui_dexp_ghost_detach(void)
{
    if (!s_dexp_ghost.img) return;
    if (s_dexp_ghost.src_attached) {
        lv_image_set_src(s_dexp_ghost.img, NULL);
        s_dexp_ghost.src_attached = false;
        s_dexp_ghost.shown_generation = 0u;
    }
    memset(&s_dexp_ghost.dsc, 0, sizeof(s_dexp_ghost.dsc));
    lv_obj_add_flag(s_dexp_ghost.img, LV_OBJ_FLAG_HIDDEN);
}

void zvp_ui_dexp_ghost_sync(zvp_ui_t *ui, bool show_ghost)
{
    (void)ui;
    if (!s_dexp_ghost.img) return;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    zvp_dexp_ctx_t *dx = &rt->dexp;
    bool can_show = show_ghost && zvp_dexp_ghost_visible(dx) && dx->ghost_buf != NULL;
    if (!can_show) {
        zvp_ui_dexp_ghost_detach();
        return;
    }
    if (!s_dexp_ghost.src_attached || s_dexp_ghost.shown_generation != dx->ghost_generation) {
        memset(&s_dexp_ghost.dsc, 0, sizeof(s_dexp_ghost.dsc));
        s_dexp_ghost.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_dexp_ghost.dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
        s_dexp_ghost.dsc.header.w = ZVP_DEXP_GHOST_W;
        s_dexp_ghost.dsc.header.h = ZVP_DEXP_GHOST_H;
        s_dexp_ghost.dsc.header.stride = ZVP_DEXP_GHOST_W * 4u;
        s_dexp_ghost.dsc.data_size = ZVP_DEXP_GHOST_BYTES;
        s_dexp_ghost.dsc.data = (const uint8_t *)dx->ghost_buf;
        lv_image_set_src(s_dexp_ghost.img, &s_dexp_ghost.dsc);
        s_dexp_ghost.src_attached = true;
        s_dexp_ghost.shown_generation = dx->ghost_generation;
        lv_obj_invalidate(s_dexp_ghost.img);
    }
    lv_obj_clear_flag(s_dexp_ghost.img, LV_OBJ_FLAG_HIDDEN);
}

/* ============================================================================
 * 顶部 B1 状态胶囊（双曝 1/2 · 滤色 + [重拍1] + [退出]）
 * ========================================================================== */

static void on_dexp_hud_rewind_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    dexp_rewind_action(rt, "hud_rewind");
}

static void on_dexp_hud_exit_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    if (zvp_dexp_is_active(&rt->dexp)) {
        (void)zvp_dexp_cancel(&rt->dexp, ZVP_DEXP_ERR_CANCELED);
        zvp_logf("[dexp] hud exit clicked");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
    }
}

void zvp_ui_dexp_hud_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_dexp_hud, 0, sizeof(s_dexp_hud));
    if (!scr) return;

    s_dexp_hud.win = lv_obj_create(scr);
    lv_obj_set_pos(s_dexp_hud.win, ZVP_DEXP_HUD_X, ZVP_DEXP_HUD_Y);
    lv_obj_set_size(s_dexp_hud.win, ZVP_DEXP_HUD_W, ZVP_DEXP_HUD_H);
    lv_obj_set_style_bg_color(s_dexp_hud.win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_dexp_hud.win, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_dexp_hud.win, 1, 0);
    lv_obj_set_style_border_color(s_dexp_hud.win, ZVP_COLOR_WHITE, 0);
    lv_obj_set_style_border_opa(s_dexp_hud.win, ZVP_UI_OPA_B1_DIVIDER, 0);
    lv_obj_set_style_radius(s_dexp_hud.win, 0, 0);
    lv_obj_set_style_shadow_width(s_dexp_hud.win, 0, 0);
    lv_obj_set_style_pad_all(s_dexp_hud.win, 0, 0);
    lv_obj_clear_flag(s_dexp_hud.win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_dexp_hud.win, LV_OBJ_FLAG_CLICKABLE);

    s_dexp_hud.lbl_progress = zvp_ui_make_label(s_dexp_hud.win, "", &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_obj_set_pos(s_dexp_hud.lbl_progress, 10, 9);
    lv_obj_set_width(s_dexp_hud.lbl_progress, 188);
    lv_label_set_long_mode(s_dexp_hud.lbl_progress, LV_LABEL_LONG_CLIP);

    (void)zvp_ui_make_divider(s_dexp_hud.win, 202, 6, 1, 30, ZVP_UI_OPA_B1_DIVIDER);

    s_dexp_hud.btn_rewind = lv_button_create(s_dexp_hud.win);
    lv_obj_set_pos(s_dexp_hud.btn_rewind, 204, 1);
    lv_obj_set_size(s_dexp_hud.btn_rewind, 94, 40);
    zvp_ui_style_frameless_item(s_dexp_hud.btn_rewind);
    lv_obj_add_event_cb(s_dexp_hud.btn_rewind, on_dexp_hud_rewind_clicked, LV_EVENT_CLICKED, NULL);
    s_dexp_hud.lbl_rewind = zvp_ui_make_label(s_dexp_hud.btn_rewind,
                                               ZVP_TR("重拍1", "Retake1", "Lại 1", "再撮1", "ถ่ายใหม่1", "Ulang 1", "重拍1"),
                                               &zvp_font_zh18, ZVP_COLOR_FOCUS_AMBER);
    lv_obj_center(s_dexp_hud.lbl_rewind);

    s_dexp_hud.btn_exit = lv_button_create(s_dexp_hud.win);
    lv_obj_set_pos(s_dexp_hud.btn_exit, 300, 1);
    lv_obj_set_size(s_dexp_hud.btn_exit, 98, 40);
    zvp_ui_style_frameless_item(s_dexp_hud.btn_exit);
    lv_obj_add_event_cb(s_dexp_hud.btn_exit, on_dexp_hud_exit_clicked, LV_EVENT_CLICKED, NULL);
    s_dexp_hud.lbl_exit = zvp_ui_make_label(s_dexp_hud.btn_exit,
                                            ZVP_TR("退出(OK)", "Exit(OK)", "Thoát", "終了(OK)", "ออก(OK)", "Keluar(OK)", "退出(OK)"),
                                            &zvp_font_zh18, ZVP_COLOR_DANGER_RED);
    lv_obj_center(s_dexp_hud.lbl_exit);

    lv_obj_add_flag(s_dexp_hud.win, LV_OBJ_FLAG_HIDDEN);
}

void zvp_ui_dexp_hud_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt || !s_dexp_hud.lbl_progress) return;
    const zvp_dexp_ctx_t *dx = &rt->dexp;
    char pbuf[160];
    if (dx->toast_until_ms != 0u && dx->toast_msg[0] != '\0') {
        /* 合成完成文件名+耗时 / RAW 无 JPG 提示优先占据 HUD 文案栏 */
        snprintf(pbuf, sizeof(pbuf), "%s", dx->toast_msg);
    } else if (dx->state == ZVP_DEXP_BLENDING) {
        snprintf(pbuf, sizeof(pbuf), "%s", ZVP_TR("合成中...", "Blending...", "Đang ghép...", "合成中...", "กำลังผสาน...", "Menggabung...", "合成中..."));
    } else if (dx->state == ZVP_DEXP_DECODE_GHOST) {
        snprintf(pbuf, sizeof(pbuf), "%s",
                 ZVP_TR("重曝 · 提取鬼影", "2x · Ghost...", "Kép · Đọc...", "多重 · ガイド作成", "ซ้อน · อ่านเงา", "2x · Bayangan...", "重曝 · 提取鬼影"));
    } else if (dx->state == ZVP_DEXP_ARMED_1) {
        snprintf(pbuf, sizeof(pbuf), ZVP_TR("重曝 待拍1 · %s", "2x Ready1 · %s", "Kép Chờ1 · %s", "多重 1枚目待機 · %s", "ซ้อน รอใบ 1 · %s", "2x Siap 1 · %s", "重曝 待拍1 · %s"),
                 dexp_blend_ui_name(dx->cfg.blend_mode));
    } else {
        snprintf(pbuf, sizeof(pbuf), ZVP_TR("重曝 待拍2 · %s", "2x Ready2 · %s", "Kép Chờ2 · %s", "多重 2枚目待機 · %s", "ซ้อน รอใบ 2 · %s", "2x Siap 2 · %s", "重曝 待拍2 · %s"),
                 dexp_blend_ui_name(dx->cfg.blend_mode));
    }
    zvp_ui_set_label_if_changed(s_dexp_hud.lbl_progress, pbuf);
    bool can_rewind = (dx->state == ZVP_DEXP_ARMED_2 || dx->state == ZVP_DEXP_DECODE_GHOST);
    zvp_ui_set_hidden_if_changed(s_dexp_hud.btn_rewind, !can_rewind);
    if (s_dexp_hud.btn_rewind && s_dexp_hud.lbl_progress) {
        lv_obj_set_width(s_dexp_hud.lbl_progress, can_rewind ? 188 : 284);
    }
}

void zvp_ui_dexp_hud_sync(zvp_ui_t *ui, bool show_hud)
{
    (void)ui;
    if (!s_dexp_hud.win) return;
    if (show_hud) {
        zvp_ui_dexp_hud_refresh(ui, zvp_runtime_get());
        lv_obj_clear_flag(s_dexp_hud.win, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_dexp_hud.win, LV_OBJ_FLAG_HIDDEN);
    }
}

bool zvp_ui_dexp_hud_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    (void)ui;
    if (!rt || !(act_mask & ZVP_ACT_NAV_ENTER)) return false;
    if (zvp_dexp_is_active(&rt->dexp)) {
        (void)zvp_dexp_cancel(&rt->dexp, ZVP_DEXP_ERR_CANCELED);
        zvp_logf("[dexp] hud exit by OK key");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
        return true;
    }
    return false;
}

void zvp_ui_dexp_format_summary(const zvp_runtime_t *rt, char *buf, size_t cap, bool *out_active)
{
    if (!rt || !buf || cap == 0u) return;
    const zvp_dexp_ctx_t *dx = &rt->dexp;
    bool active = zvp_dexp_is_active(dx);
    if (out_active) *out_active = active;
    if (active) {
        snprintf(buf, cap, ZVP_TR("已武装 · %s · %s",
                                  "Armed · %s · %s",
                                  "Đã bật · %s · %s",
                                  "待機中 · %s · %s",
                                  "พร้อม · %s · %s", "Siaga · %s · %s", "已武裝 · %s · %s"),
                 dexp_blend_ui_name(dx->cfg.blend_mode),
                 dexp_alpha_ui_name(dx->cfg.ghost_alpha));
    } else {
        snprintf(buf, cap, ZVP_TR("未启用 · %s · %s",
                                  "Idle · %s · %s",
                                  "Tắt · %s · %s",
                                  "停止 · %s · %s",
                                  "ปิด · %s · %s", "Nonaktif · %s · %s", "未啟用 · %s · %s"),
                 dexp_blend_ui_name(dx->cfg.blend_mode),
                 dexp_alpha_ui_name(dx->cfg.ghost_alpha));
    }
}

void zvp_ui_dexp_reset_state(void)
{
    s_dexp_sub.editing_row = -1;
    for (int i = 0; i < ZVP_DEXP_SUB_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_dexp_sub.rows[i].row, false);
    }
}

#endif /* ZVP_FEAT_DOUBLE_EXP */
