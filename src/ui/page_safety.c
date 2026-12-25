#include "zvp_ui_internal.h"
#include "zvp_safety_shutter.h"

#define ZVP_SAFETY_UI_ROW_COUNT 6

typedef struct zvp_safety_ui_ctx {
    lv_obj_t       *root;
    lv_obj_t       *btn_back;
    lv_obj_t       *lbl_head_info;
    zvp_ui_pm_row_t rows[ZVP_SAFETY_UI_ROW_COUNT];
    int             editing_row;
    void          (*on_exit)(zvp_ui_t *ui);
} zvp_safety_ui_ctx_t;

typedef struct zvp_safety_toast_ctx {
    lv_obj_t *win;
    lv_obj_t *lbl;
} zvp_safety_toast_ctx_t;

static zvp_safety_ui_ctx_t    s_saf;
static zvp_safety_toast_ctx_t s_saf_toast;

static uint32_t safety_wrap_step(uint32_t cur, uint32_t count, int delta)
{
    if (count == 0u) {
        return 0u;
    }
    int32_t v = ((int32_t)cur + (delta % (int32_t)count) + (int32_t)count) % (int32_t)count;
    return (uint32_t)v;
}

static void trigger_safety_step(zvp_runtime_t *rt, uint32_t row_idx, int delta, const char *src)
{
    if (!rt || row_idx >= ZVP_SAFETY_UI_ROW_COUNT) {
        return;
    }
    switch (row_idx) {
    case 0u:
        rt->safety.preset = (zvp_safety_preset_t)safety_wrap_step(
            (uint32_t)rt->safety.preset, (uint32_t)ZVP_SAFETY_PRESET_COUNT, delta);
        break;
    case 1u:
        rt->safety.manual_focal_idx = (uint8_t)safety_wrap_step(
            rt->safety.manual_focal_idx, zvp_safety_focal_count(), delta);
        break;
    case 2u:
        rt->safety.mult_idx = (uint8_t)safety_wrap_step(
            rt->safety.mult_idx, zvp_safety_mult_count(), delta);
        break;
    case 3u:
        rt->safety.crop_15x = !rt->safety.crop_15x;
        break;
    case 4u:
        rt->safety.steady_speed_idx = (uint8_t)safety_wrap_step(
            rt->safety.steady_speed_idx, zvp_safety_speed_count(), delta);
        rt->safety.preset = ZVP_SAFETY_PRESET_STEADY;
        break;
    case 5u:
        rt->safety.action_speed_idx = (uint8_t)safety_wrap_step(
            rt->safety.action_speed_idx, zvp_safety_speed_count(), delta);
        rt->safety.preset = ZVP_SAFETY_PRESET_ACTION;
        break;
    default:
        break;
    }

    int rc = zvp_safety_apply(&rt->safety);
    zvp_runtime_save_prefs();
    zvp_logf("[safety] %s row=%u delta=%d preset=%u rc=%d",
             src ? src : "?", (unsigned)row_idx, delta,
             (unsigned)rt->safety.preset, rc);
    zvp_ui_refresh(&rt->ui);
}

static void on_safety_back_clicked(lv_event_t *e)
{
    (void)e;
    s_saf.editing_row = -1;
    for (int i = 0; i < ZVP_SAFETY_UI_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_saf.rows[i].row, false);
    }
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt && s_saf.on_exit) {
        s_saf.on_exit(&rt->ui);
    }
}

static void on_safety_row_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_SAFETY_UI_ROW_COUNT) {
        return;
    }
    zvp_ui_set_focus_obj(&rt->ui, s_saf.rows[row_idx].row);
    trigger_safety_step(rt, row_idx, 1, "touch_row");
}

static void on_safety_minus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_SAFETY_UI_ROW_COUNT) {
        return;
    }
    zvp_ui_set_focus_obj(&rt->ui, s_saf.rows[row_idx].row);
    trigger_safety_step(rt, row_idx, -1, "touch_minus");
}

static void on_safety_plus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_SAFETY_UI_ROW_COUNT) {
        return;
    }
    zvp_ui_set_focus_obj(&rt->ui, s_saf.rows[row_idx].row);
    trigger_safety_step(rt, row_idx, 1, "touch_plus");
}

void zvp_ui_safety_subpage_build(zvp_ui_t *ui, lv_obj_t *parent,
                                 void (*on_exit)(zvp_ui_t *ui))
{
    (void)ui;
    memset(&s_saf, 0, sizeof(s_saf));
    s_saf.editing_row = -1;
    s_saf.root = parent;
    s_saf.on_exit = on_exit;

    (void)zvp_ui_make_m1_subhead(parent,
                                 ZVP_TR("安全快门", "Safety Shutter", "Tốc độ an toàn", "安全シャッター", "ชัตเตอร์ปลอดภัย", "Rana Aman", "安全快門"),
                                 on_safety_back_clicked, NULL,
                                 &s_saf.btn_back, &s_saf.lbl_head_info);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_pos(list, 16, 66);
    lv_obj_set_size(list, 608, 352);
    lv_obj_set_style_bg_opa(list, 0, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 8, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    zvp_ui_style_scrollbar_3px(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

    static const char *const k_row_titles[ZVP_SAFETY_UI_ROW_COUNT] = {
        ZVP_TR("预设模式", "Preset Mode", "Chế độ", "プリセット", "โหมดพรีเซ็ต", "Mode Preset", "預設模式"),
        ZVP_TR("手动焦距 (无触点)", "Manual Focal", "Tiêu cự tay", "手動焦点距離 (非電子)", "ทางยาวโฟกัส (มือหมุน)", "Fokal Manual", "手動焦距 (無觸點)"),
        ZVP_TR("安全倍率系数", "Safety Mult", "Hệ số an toàn", "安全倍率係数", "ตัวคูณความเร็ว", "Pengali Aman", "安全倍率係數"),
        ZVP_TR("APS-C 1.5x 系数", "1.5x Crop Factor", "Hệ số 1.5x", "APS-C 1.5x 換算", "ตัวคูณ 1.5x APS-C", "Faktor Crop 1.5x", "APS-C 1.5x 係數"),
        ZVP_TR("稳妥固定速度", "Steady Speed", "Tốc độ ổn định", "手ブレ防止速度", "ความเร็วกันสั่น", "Kecepatan Stabil", "穩妥固定速度"),
        ZVP_TR("抓拍固定速度", "Action Speed", "Tốc độ hành động", "動体撮影速度", "ความเร็วแอ็กชัน", "Kecepatan Aksi", "抓拍固定速度"),
    };

    for (uint32_t i = 0u; i < ZVP_SAFETY_UI_ROW_COUNT; ++i) {
        zvp_ui_make_m1_pm_row(list, k_row_titles[i],
                              on_safety_minus_clicked, on_safety_plus_clicked,
                              (void *)(uintptr_t)i, &s_saf.rows[i]);
        if (i == 0u || i == 3u) {
            /* 模式切换与 1.5x 开关仅用整行点按即可，隐藏加减双格避免冗余 */
            lv_obj_add_flag(s_saf.rows[i].btn_minus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_saf.rows[i].btn_plus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_saf.rows[i].lbl_val, 290, 14);
            lv_obj_set_width(s_saf.rows[i].lbl_val, 292);
            lv_obj_add_event_cb(s_saf.rows[i].row, on_safety_row_clicked,
                                LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        }
    }
}

void zvp_ui_safety_subpage_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt || !s_saf.rows[0].row) {
        return;
    }

    const zvp_safety_shutter_ctx_t *sc = &rt->safety;
    const int ui_lang = ZVP_TR(1, 0, 2, 3, 4, 5, 6);
    uint16_t mf = zvp_safety_focal_at(sc->manual_focal_idx);

    if (s_saf.lbl_head_info) {
        char hbuf[96];
        char sspd[24];
        zvp_ui_format_safety_frac(sc->eff_still_numer, sc->eff_still_denom, sspd, sizeof(sspd));
        if (sc->has_electronic_lens && sc->live_focal_x10 > 0u) {
            snprintf(hbuf, sizeof(hbuf), "%u.%umm(E) · %s",
                     (unsigned)(sc->live_focal_x10 / 10u),
                     (unsigned)(sc->live_focal_x10 % 10u),
                     (sc->preset == ZVP_SAFETY_PRESET_OFF) ? ZVP_TR("原厂", "Stock", "Gốc", "純正", "เดิม", "Bawaan", "原廠") : sspd);
        } else {
            snprintf(hbuf, sizeof(hbuf), "%umm · %s",
                     (unsigned)mf,
                     (sc->preset == ZVP_SAFETY_PRESET_OFF) ? ZVP_TR("原厂", "Stock", "Gốc", "純正", "เดิม", "Bawaan", "原廠") : sspd);
        }
        zvp_ui_set_label_if_changed(s_saf.lbl_head_info, hbuf);
    }

    char vbuf[40];
    zvp_ui_set_label_if_changed(s_saf.rows[0].lbl_val, zvp_safety_preset_label(sc->preset, ui_lang));
    lv_obj_set_style_text_color(s_saf.rows[0].lbl_val,
                                (sc->preset != ZVP_SAFETY_PRESET_OFF) ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_TEXT_SUB, 0);

    snprintf(vbuf, sizeof(vbuf), "%umm", (unsigned)mf);
    zvp_ui_set_label_if_changed(s_saf.rows[1].lbl_val, vbuf);
    lv_obj_set_style_text_color(s_saf.rows[1].lbl_val,
                                (!sc->has_electronic_lens && sc->preset == ZVP_SAFETY_PRESET_AUTO_LENS)
                                    ? ZVP_COLOR_FOCUS_AMBER
                                    : ZVP_COLOR_WHITE,
                                0);

    zvp_ui_set_label_if_changed(s_saf.rows[2].lbl_val, zvp_safety_mult_label(sc->mult_idx, ui_lang));
    lv_obj_set_style_text_color(s_saf.rows[2].lbl_val,
                                (sc->mult_idx != 2u) ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_WHITE, 0);

    zvp_ui_set_label_if_changed(s_saf.rows[3].lbl_val, sc->crop_15x ? "1.5x" : "1.0x");
    lv_obj_set_style_text_color(s_saf.rows[3].lbl_val,
                                sc->crop_15x ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_TEXT_SUB, 0);

    const zvp_safety_speed_item_t *st_sp = zvp_safety_speed_at(sc->steady_speed_idx);
    zvp_ui_set_label_if_changed(s_saf.rows[4].lbl_val, st_sp ? st_sp->label : "--");
    lv_obj_set_style_text_color(s_saf.rows[4].lbl_val,
                                (sc->preset == ZVP_SAFETY_PRESET_STEADY) ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_WHITE, 0);

    const zvp_safety_speed_item_t *ac_sp = zvp_safety_speed_at(sc->action_speed_idx);
    zvp_ui_set_label_if_changed(s_saf.rows[5].lbl_val, ac_sp ? ac_sp->label : "--");
    lv_obj_set_style_text_color(s_saf.rows[5].lbl_val,
                                (sc->preset == ZVP_SAFETY_PRESET_ACTION) ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_WHITE, 0);
}

lv_obj_t *zvp_ui_safety_subpage_initial_focus(void)
{
    return s_saf.rows[0].row ? s_saf.rows[0].row : s_saf.btn_back;
}

bool zvp_ui_safety_subpage_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    if (!ui || !rt || !s_saf.rows[0].row) {
        return false;
    }

    /* 行内编辑态 (#44DD88)：方向键/拨轮直接步进，OK 退出编辑态 */
    if (s_saf.editing_row >= 0 && s_saf.editing_row < ZVP_SAFETY_UI_ROW_COUNT) {
        int r = s_saf.editing_row;
        if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_PREV)) {
            trigger_safety_step(rt, (uint32_t)r, -1, "key_edit");
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_NEXT)) {
            trigger_safety_step(rt, (uint32_t)r, 1, "key_edit");
            return true;
        }
        if (act_mask & ZVP_ACT_NAV_ENTER) {
            zvp_ui_set_row_editing(s_saf.rows[r].row, false);
            s_saf.editing_row = -1;
            return true;
        }
        return true;
    }

    lv_obj_t *cur = ui->focused_obj;
    if (cur == s_saf.btn_back) {
        if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_LEFT)) {
            if (s_saf.on_exit) {
                s_saf.on_exit(ui);
            }
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT | ZVP_ACT_NAV_RIGHT)) {
            zvp_ui_set_focus_obj(ui, s_saf.rows[0].row);
            return true;
        }
        return true;
    }

    int cur_idx = 0;
    for (int i = 0; i < ZVP_SAFETY_UI_ROW_COUNT; ++i) {
        if (cur == s_saf.rows[i].row) {
            cur_idx = i;
            break;
        }
    }

    if (act_mask & (ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_PREV)) {
        if (cur_idx == 0) {
            zvp_ui_set_focus_obj(ui, s_saf.btn_back);
        } else {
            zvp_ui_set_focus_obj(ui, s_saf.rows[cur_idx - 1].row);
        }
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT)) {
        if (cur_idx + 1 < ZVP_SAFETY_UI_ROW_COUNT) {
            zvp_ui_set_focus_obj(ui, s_saf.rows[cur_idx + 1].row);
        }
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_LEFT) {
        if (s_saf.on_exit) {
            s_saf.on_exit(ui);
        }
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_ENTER) {
        if (cur_idx == 0 || cur_idx == 3) {
            trigger_safety_step(rt, (uint32_t)cur_idx, 1, "key");
        } else {
            s_saf.editing_row = cur_idx;
            zvp_ui_set_row_editing(s_saf.rows[cur_idx].row, true);
        }
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_RIGHT) {
        if (cur_idx == 0 || cur_idx == 3) {
            trigger_safety_step(rt, (uint32_t)cur_idx, 1, "key_right");
        } else {
            s_saf.editing_row = cur_idx;
            zvp_ui_set_row_editing(s_saf.rows[cur_idx].row, true);
        }
        return true;
    }
    return false;
}

void zvp_ui_safety_format_summary(const zvp_runtime_t *rt, char *buf, size_t cap, bool *out_active)
{
    if (!rt || !buf || cap == 0u) {
        return;
    }
    const zvp_safety_shutter_ctx_t *sc = &rt->safety;
    const int ui_lang = ZVP_TR(1, 0, 2, 3, 4, 5, 6);
    char sspd[24];
    zvp_ui_format_safety_frac(sc->eff_still_numer, sc->eff_still_denom, sspd, sizeof(sspd));
    if (out_active) {
        *out_active = (sc->preset != ZVP_SAFETY_PRESET_OFF);
    }
    if (sc->preset == ZVP_SAFETY_PRESET_OFF) {
        snprintf(buf, cap, "%s", ZVP_TR("已关闭 · 原厂逻辑", "OFF · Stock", "Tắt · Gốc", "切 · 純正制御", "ปิด · ค่าเดิม", "OFF · Bawaan", "已關閉 · 原廠邏輯"));
    } else if (sc->has_electronic_lens && sc->live_focal_x10 > 0u) {
        snprintf(buf, cap, "%u.%umm · %s (%s)",
                 (unsigned)(sc->live_focal_x10 / 10u),
                 (unsigned)(sc->live_focal_x10 % 10u),
                 sspd, zvp_safety_preset_label(sc->preset, ui_lang));
    } else {
        snprintf(buf, cap, "%umm · %s (%s)",
                 (unsigned)zvp_safety_focal_at(sc->manual_focal_idx),
                 sspd, zvp_safety_preset_label(sc->preset, ui_lang));
    }
}

void zvp_ui_safety_reset_state(void)
{
    s_saf.editing_row = -1;
    for (int i = 0; i < ZVP_SAFETY_UI_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_saf.rows[i].row, false);
    }
}

/* ============================================================================
 * 快捷键循环安全快门时顶部 B1 Toast 浮标
 * ========================================================================== */

void zvp_ui_safety_toast_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_saf_toast, 0, sizeof(s_saf_toast));

    s_saf_toast.win = lv_obj_create(scr);
    lv_obj_set_pos(s_saf_toast.win, 140, 14);
    lv_obj_set_size(s_saf_toast.win, 360, 42);
    lv_obj_set_style_bg_color(s_saf_toast.win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_saf_toast.win, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_saf_toast.win, 1, 0);
    lv_obj_set_style_border_color(s_saf_toast.win, ZVP_COLOR_WHITE, 0);
    lv_obj_set_style_border_opa(s_saf_toast.win, ZVP_UI_OPA_B1_DIVIDER, 0);
    lv_obj_set_style_radius(s_saf_toast.win, 0, 0);
    lv_obj_set_style_shadow_width(s_saf_toast.win, 0, 0);
    lv_obj_set_style_pad_hor(s_saf_toast.win, 12, 0);
    lv_obj_set_style_pad_ver(s_saf_toast.win, 0, 0);
    lv_obj_set_scrollbar_mode(s_saf_toast.win, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_saf_toast.win, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    s_saf_toast.lbl = zvp_ui_make_label(s_saf_toast.win, "", &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_obj_set_width(s_saf_toast.lbl, 336);
    lv_label_set_long_mode(s_saf_toast.lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_saf_toast.lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_saf_toast.lbl);
    lv_obj_add_flag(s_saf_toast.win, LV_OBJ_FLAG_HIDDEN);
}

void zvp_ui_safety_toast_hide(void)
{
    if (s_saf_toast.win) {
        lv_obj_add_flag(s_saf_toast.win, LV_OBJ_FLAG_HIDDEN);
    }
}

void zvp_ui_show_safety_toast(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    if (!ui || !ui->built || !s_saf_toast.win || !s_saf_toast.lbl || !rt) {
        return;
    }
    bool show = (!rt->input.menu_visible && !rt->input.lut_drawer_open) &&
                (rt->safety_toast_until_ms != 0u);
    if (!show) {
        lv_obj_add_flag(s_saf_toast.win, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    const zvp_safety_shutter_ctx_t *sc = &rt->safety;
    const int ui_lang = ZVP_TR(1, 0, 2, 3, 4, 5, 6);
    char sspd[24], tbuf[96];
    zvp_ui_format_safety_frac(sc->eff_still_numer, sc->eff_still_denom, sspd, sizeof(sspd));
    if (sc->preset == ZVP_SAFETY_PRESET_OFF) {
        snprintf(tbuf, sizeof(tbuf), "%s", ZVP_TR("安全快门: 已关闭 (原厂)", "Safety: OFF (Stock)", "An toàn: Tắt", "安全SS: 切 (純正)", "ชัตเตอร์ปลอดภัย: ปิด", "Rana Aman: OFF (Bawaan)", "安全快門: 已關閉 (原廠)"));
    } else {
        snprintf(tbuf, sizeof(tbuf), ZVP_TR("安全快门: %s (%s)", "Safety: %s (%s)", "An toàn: %s (%s)", "安全SS: %s (%s)", "ชัตเตอร์ปลอดภัย: %s (%s)", "Rana Aman: %s (%s)", "安全快門: %s (%s)"),
                 zvp_safety_preset_label(sc->preset, ui_lang), sspd);
    }
    zvp_ui_set_label_if_changed(s_saf_toast.lbl, tbuf);
    lv_obj_clear_flag(s_saf_toast.win, LV_OBJ_FLAG_HIDDEN);
}
