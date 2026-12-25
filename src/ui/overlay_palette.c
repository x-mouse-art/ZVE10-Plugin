#include "zvp_ui_internal.h"
#include <stdio.h>
#include <string.h>

typedef struct zvp_pal_overlay_ctx {
    lv_obj_t *pal_win;
    lv_obj_t *btn_pal_mode;
    lv_obj_t *lbl_pal_mode;
    lv_obj_t *btn_pal_filter;
    lv_obj_t *lbl_pal_filter;
    lv_obj_t *btn_pal_reset;
    lv_obj_t *pal_box;
    lv_obj_t *pal_quads[4];
    lv_obj_t *pal_axis_lbls[4];
    lv_obj_t *pal_dot;
    lv_obj_t *pal_picker_win;
    lv_obj_t *pal_picker_btns[ZVP_LUT_NUM_SLOTS];
    uint8_t   pal_picker_slots[ZVP_LUT_NUM_SLOTS];
    uint8_t   pal_picker_count;
    bool      pal_picker_open;
    bool      pal_vis_valid;
    uint8_t   pal_vis_mode;
    uint32_t  pal_vis_sel;
    bool      pal_vis_picker_open;
    int16_t   pal_vis_dot_x;
    int16_t   pal_vis_dot_y;
    uint64_t  pal_pad_tap_ms;
    int16_t   pal_pad_tap_x;
    int16_t   pal_pad_tap_y;
    bool      pal_pad_moved;
} zvp_pal_overlay_ctx_t;

static zvp_pal_overlay_ctx_t s_pal;

static void sync_pal_picker_popup_state(zvp_runtime_t *rt)
{
    if (!rt) return;
    if (s_pal.pal_picker_win) {
        if (s_pal.pal_picker_open) {
            lv_obj_clear_flag(s_pal.pal_picker_win, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_pal.pal_picker_win, LV_OBJ_FLAG_HIDDEN);
        }
    }
    zvp_input_set_extra_float(&rt->input, 1u, s_pal.pal_picker_open,
                              ZVP_PAL_PICKER_X, ZVP_PAL_PICKER_Y,
                              ZVP_PAL_PICKER_W, ZVP_PAL_PICKER_H);
}

static void update_palette_pad_visual(const zvp_runtime_t *rt)
{
    if (!rt || !s_pal.pal_box) return;

    bool is_wb = (rt->palette.mode == ZVP_PALETTE_MODE_WB);
    uint8_t mode_u8 = (uint8_t)rt->palette.mode;
    uint32_t sel = (rt->lut.active_sel < rt->lut.num_slots) ? rt->lut.active_sel : 0u;
    bool picker_open = s_pal.pal_picker_open;

    /* 仅当模式/选中滤镜/弹窗开关变化时更新按钮与象限底色，拖动期间零整块 invalidate */
    if (!s_pal.pal_vis_valid ||
        s_pal.pal_vis_mode != mode_u8 ||
        s_pal.pal_vis_sel != sel ||
        s_pal.pal_vis_picker_open != picker_open) {
        if (s_pal.btn_pal_mode && s_pal.lbl_pal_mode) {
            const char *mtxt = is_wb ? ZVP_TR("白平衡", "WB", "WB", "WB", "WB", "WB", "白平衡") : ZVP_TR("调色盘", "Style", "Tông", "パレット", "โทนสี", "Gaya", "調色盤");
            zvp_ui_set_label_if_changed(s_pal.lbl_pal_mode, mtxt);
            lv_obj_set_style_bg_opa(s_pal.btn_pal_mode, is_wb ? ZVP_UI_OPA_B1_ACT_TINT : 0, 0);
            lv_obj_set_style_text_color(s_pal.lbl_pal_mode,
                                        is_wb ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_WHITE, 0);
        }

        if (s_pal.btn_pal_filter && s_pal.lbl_pal_filter) {
            const char *fname = ZVP_TR("原厂", "Stock", "Gốc", "純正", "เดิม", "Bawaan", "原廠");
            if (sel > 0u) {
                fname = rt->lut.look_short_names[sel][0]
                            ? rt->lut.look_short_names[sel]
                            : zvp_lut_short_display_name(rt->lut.look_ids[sel],
                                                         rt->lut.look_names[sel]);
            }
            zvp_ui_set_label_if_changed(s_pal.lbl_pal_filter, fname);
            lv_obj_set_style_bg_opa(s_pal.btn_pal_filter,
                                    picker_open ? ZVP_UI_OPA_B1_ACT_TINT : 0, 0);
            lv_obj_set_style_text_color(s_pal.lbl_pal_filter,
                                        picker_open ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_TEXT_SUB_B1, 0);
        }

        if (!s_pal.pal_vis_valid || s_pal.pal_vis_mode != mode_u8) {
            static const uint32_t k_style_colors[4] = { 0x58A6FFu, 0xFBBF24u, 0x1D4ED8u, 0xD97706u };
            static const uint32_t k_wb_colors[4]    = { 0x38BDF8u, 0xA3E635u, 0x818CF8u, 0xFB7185u };
            const uint32_t *qcols = is_wb ? k_wb_colors : k_style_colors;
            for (int i = 0; i < 4; i++) {
                if (s_pal.pal_quads[i]) {
                    lv_obj_set_style_bg_color(s_pal.pal_quads[i], lv_color_hex(qcols[i]), 0);
                }
            }

            const char *ax_txt[4] = {
                is_wb ? "G" : ZVP_TR("亮", "L", "S", "明", "ส", "T", "亮"),
                is_wb ? "M" : ZVP_TR("暗", "D", "T", "暗", "ม", "G", "暗"),
                is_wb ? "B" : ZVP_TR("冷", "C", "L", "冷", "ย", "D", "冷"),
                is_wb ? "A" : ZVP_TR("暖", "W", "Ấ", "暖", "อ", "H", "暖")
            };
            for (int i = 0; i < 4; i++) {
                if (s_pal.pal_axis_lbls[i]) {
                    const char *cur = lv_label_get_text(s_pal.pal_axis_lbls[i]);
                    if (!cur || strcmp(cur, ax_txt[i]) != 0) {
                        lv_label_set_text(s_pal.pal_axis_lbls[i], ax_txt[i]);
                    }
                }
            }
        }

        s_pal.pal_vis_mode = mode_u8;
        s_pal.pal_vis_sel = sel;
        s_pal.pal_vis_picker_open = picker_open;
    }

    /* 根据当前激活模式坐标仅移动 16x16 白圆点（仅坐标变化时触发局部脏区重绘） */
    int16_t x10 = 0, y10 = 0;
    zvp_palette_get_active_coords(&rt->palette, &x10, &y10);
    int32_t inner = ZVP_PAL_PAD_SIZE - 2; /* 204 */
    int32_t half  = inner / 2;            /* 102 */
    int32_t span  = 92;                   /* 留 10px 边缘以容纳 16x16 圆点不溢出 */
    int32_t px = half + ((int32_t)x10 * span) / 90;
    int32_t py = half - ((int32_t)y10 * span) / 90;
    if (px < 9) px = 9;
    if (px > inner - 9) px = inner - 9;
    if (py < 9) py = 9;
    if (py > inner - 9) py = inner - 9;

    int16_t dot_x = (int16_t)(px - 8);
    int16_t dot_y = (int16_t)(py - 8);
    if (s_pal.pal_dot && (!s_pal.pal_vis_valid || s_pal.pal_vis_dot_x != dot_x || s_pal.pal_vis_dot_y != dot_y)) {
        lv_obj_set_pos(s_pal.pal_dot, dot_x, dot_y);
        s_pal.pal_vis_dot_x = dot_x;
        s_pal.pal_vis_dot_y = dot_y;
    }
    s_pal.pal_vis_valid = true;
}

static void sync_pal_picker_list(const zvp_runtime_t *rt)
{
    if (!rt || !s_pal.pal_picker_win) return;
    uint32_t nslots = (rt->lut.num_slots > 0u && rt->lut.num_slots <= ZVP_LUT_NUM_SLOTS)
                          ? rt->lut.num_slots
                          : 1u;
    uint32_t cur_sel = (rt->lut.active_sel < nslots) ? rt->lut.active_sel : 0u;

    uint32_t cnt = 0u;
    s_pal.pal_picker_slots[cnt++] = 0u; /* 原厂 */
    for (uint32_t i = 1u; i < nslots && cnt < ZVP_LUT_NUM_SLOTS; i++) {
        if (zvp_lut_is_favorite(&rt->lut, i)) {
            s_pal.pal_picker_slots[cnt++] = (uint8_t)i;
        }
    }
    s_pal.pal_picker_count = (uint8_t)cnt;
    uint32_t display_rows = cnt;
    if (cnt == 1u && display_rows < ZVP_LUT_NUM_SLOTS) {
        s_pal.pal_picker_slots[display_rows++] = 0xFFu; /* 无收藏占位提示 */
    }

    for (uint32_t r = 0u; r < ZVP_LUT_NUM_SLOTS; r++) {
        lv_obj_t *pb = s_pal.pal_picker_btns[r];
        if (!pb) continue;
        if (r >= display_rows) {
            lv_obj_add_flag(pb, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(pb, LV_OBJ_FLAG_HIDDEN);
        uint32_t slot = s_pal.pal_picker_slots[r];
        lv_obj_t *pl = lv_obj_get_child(pb, 0);
        char pbuf[40];
        if (slot == 0u) {
            snprintf(pbuf, sizeof(pbuf), "%s", ZVP_TR("原厂", "Stock", "Gốc", "純正", "เดิม", "Bawaan", "原廠"));
        } else if (slot == 0xFFu) {
            snprintf(pbuf, sizeof(pbuf), "%s", ZVP_TR("暂无收藏", "No Favs", "Trống", "登録なし", "ว่าง", "Kosong", "暫無收藏"));
        } else {
            const char *sn = rt->lut.look_short_names[slot][0]
                                 ? rt->lut.look_short_names[slot]
                                 : zvp_lut_short_display_name(rt->lut.look_ids[slot], rt->lut.look_names[slot]);
            snprintf(pbuf, sizeof(pbuf), "%s", sn);
        }
        if (pl) {
            const char *cur_txt = lv_label_get_text(pl);
            if (!cur_txt || strcmp(cur_txt, pbuf) != 0) {
                lv_label_set_text(pl, pbuf);
            }
        }
        if (slot == 0xFFu) {
            lv_obj_set_style_bg_opa(pb, 0, 0);
            if (pl) lv_obj_set_style_text_color(pl, ZVP_COLOR_TEXT_DIS, 0);
        } else {
            bool act = (slot == cur_sel);
            lv_obj_set_style_bg_opa(pb, act ? ZVP_UI_OPA_B1_ACT_TINT : 0, 0);
            if (pl) {
                lv_obj_set_style_text_color(pl, act ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_TEXT_SUB_B1, 0);
            }
        }
    }
}

static void on_pal_mode_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    s_pal.pal_picker_open = false;
    zvp_palette_toggle_mode(&rt->palette);
    rt->pal_prefs_dirty_ms = zvp_monotonic_ms();
    zvp_logf("[pal_btn] mode -> %d tp=(%d,%d)",
             (int)rt->palette.mode,
             (int)rt->diag_last_tp_x, (int)rt->diag_last_tp_y);
    update_palette_pad_visual(rt);
    sync_pal_picker_popup_state(rt);
}

static void on_pal_filter_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    s_pal.pal_picker_open = !s_pal.pal_picker_open;
    zvp_logf("[pal_btn] filter -> open=%d fav=%u tp=(%d,%d)",
             s_pal.pal_picker_open ? 1 : 0,
             (unsigned)zvp_lut_favorite_count(&rt->lut),
             (int)rt->diag_last_tp_x, (int)rt->diag_last_tp_y);
    if (s_pal.pal_picker_open) {
        sync_pal_picker_list(rt);
    }
    update_palette_pad_visual(rt);
    sync_pal_picker_popup_state(rt);
    if (s_pal.pal_picker_open && s_pal.pal_picker_win) {
        lv_obj_update_layout(s_pal.pal_picker_win);
        lv_obj_scroll_to_y(s_pal.pal_picker_win, 0, LV_ANIM_OFF);
        for (uint32_t r = 0u; r < s_pal.pal_picker_count; r++) {
            if (s_pal.pal_picker_slots[r] == rt->lut.active_sel && s_pal.pal_picker_btns[r]) {
                lv_obj_scroll_to_view(s_pal.pal_picker_btns[r], LV_ANIM_OFF);
                break;
            }
        }
    }
}

static void on_pal_reset_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    s_pal.pal_picker_open = false;
    zvp_palette_reset_active(&rt->palette);
    (void)zvp_runtime_sync_palette(zvp_monotonic_ms(), true);
    rt->pal_prefs_dirty_ms = zvp_monotonic_ms();
    zvp_logf("[pal_btn] reset mode=%d tp=(%d,%d)",
             (int)rt->palette.mode,
             (int)rt->diag_last_tp_x, (int)rt->diag_last_tp_y);
    update_palette_pad_visual(rt);
    sync_pal_picker_popup_state(rt);
}

static void on_pal_box_event(lv_event_t *e)
{
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || !s_pal.pal_box) return;
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (rt->palette.dragging) {
            uint64_t dur = zvp_monotonic_ms() - rt->ui.pal_drag_start_ms;
            if (s_pal.pal_pad_moved && dur > 0u) {
                zvp_logf("[pal_perf] dur=%llums tp=%u anim=%u sync=%u lut=%ums lvgl=%ums(blit=%ums spr=%ums px=%u)",
                         (unsigned long long)dur,
                         (unsigned)rt->ui.pal_drag_tp_cnt,
                         (unsigned)rt->ui.pal_drag_anim_cnt,
                         (unsigned)rt->ui.pal_drag_sync_cnt,
                         (unsigned)rt->ui.pal_drag_max_lut_ms,
                         (unsigned)rt->ui.pal_drag_max_lvgl_ms,
                         (unsigned)rt->ui.pal_drag_max_blit_ms,
                         (unsigned)rt->ui.pal_drag_max_spr_ms,
                         (unsigned)rt->ui.pal_drag_max_blit_px);
            }
        }
        rt->palette.dragging = false;
        if (s_pal.pal_pad_moved) {
            s_pal.pal_pad_tap_ms = 0u;
        }
        rt->palette.dirty = true;
        rt->palette.force_sync = true;
        rt->pal_prefs_dirty_ms = zvp_monotonic_ms();
        return;
    }

    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) {
        return;
    }

    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);

    lv_area_t area;
    lv_obj_get_coords(s_pal.pal_box, &area);
    int32_t lx = pt.x - (area.x1 + 1);
    int32_t ly = pt.y - (area.y1 + 1);

    uint64_t now = zvp_monotonic_ms();
    if (code == LV_EVENT_PRESSED) {
        if (s_pal.pal_picker_open) {
            s_pal.pal_picker_open = false;
            sync_pal_picker_popup_state(rt);
        }
        if (s_pal.pal_pad_tap_ms != 0u && (now - s_pal.pal_pad_tap_ms) <= 450u) {
            int32_t dx = lx - (int32_t)s_pal.pal_pad_tap_x;
            int32_t dy = ly - (int32_t)s_pal.pal_pad_tap_y;
            if (dx >= -14 && dx <= 14 && dy >= -14 && dy <= 14) {
                s_pal.pal_pad_tap_ms = 0u;
                rt->palette.dragging = false;
                zvp_palette_reset_active(&rt->palette);
                rt->palette.force_sync = true;
                rt->pal_prefs_dirty_ms = now;
                update_palette_pad_visual(rt);
                return;
            }
        }
        s_pal.pal_pad_tap_ms = now;
        s_pal.pal_pad_tap_x = (int16_t)lx;
        s_pal.pal_pad_tap_y = (int16_t)ly;
        s_pal.pal_pad_moved = false;
        rt->ui.pal_drag_start_ms = now;
        rt->ui.pal_drag_tp_cnt = 1u;
        rt->ui.pal_drag_anim_cnt = 0u;
        rt->ui.pal_drag_sync_cnt = 0u;
        rt->ui.pal_drag_max_lut_ms = 0u;
        rt->ui.pal_drag_max_lvgl_ms = 0u;
        rt->ui.pal_drag_max_blit_ms = 0u;
        rt->ui.pal_drag_max_spr_ms = 0u;
        rt->ui.pal_drag_max_blit_px = 0u;
        rt->palette.dragging = true;
    } else {
        int32_t dx = lx - (int32_t)s_pal.pal_pad_tap_x;
        int32_t dy = ly - (int32_t)s_pal.pal_pad_tap_y;
        if (dx < -4 || dx > 4 || dy < -4 || dy > 4) {
            s_pal.pal_pad_moved = true;
        }
    }

    int32_t half = (ZVP_PAL_PAD_SIZE - 2) / 2; /* 102 */
    int32_t span = 92;
    int32_t rel_x = lx - half;
    int32_t rel_y = half - ly;
    int32_t x10 = (rel_x * 90 + (rel_x >= 0 ? (span / 2) : -(span / 2))) / span;
    int32_t y10 = (rel_y * 90 + (rel_y >= 0 ? (span / 2) : -(span / 2))) / span;
    zvp_palette_set_active_coords(&rt->palette, (int16_t)x10, (int16_t)y10);

    update_palette_pad_visual(rt);
}

static void on_pal_picker_item_clicked(lv_event_t *e)
{
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    uint32_t row = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    s_pal.pal_picker_open = false;
    uint32_t sel = (row < s_pal.pal_picker_count) ? s_pal.pal_picker_slots[row] : 0xFFu;
    if (sel < rt->lut.num_slots) {
        zvp_ui_lut_trigger_preview_slot(rt, sel, true, "pal_picker");
    } else {
        update_palette_pad_visual(rt);
        sync_pal_picker_popup_state(rt);
        zvp_ui_sync_overlay(&rt->ui);
    }
}

static lv_obj_t *make_pal_grid_rect(lv_obj_t *parent, lv_color_t color, uint8_t bg_opa)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_bg_color(obj, color, 0);
    lv_obj_set_style_bg_opa(obj, bg_opa, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

void zvp_ui_overlay_palette_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_pal, 0, sizeof(s_pal));

    /* 1. 左下角 B1 极轻通透双模式调色盘悬浮窗 (0, 160, 240x268, opa=68) */
    s_pal.pal_win = lv_obj_create(scr);
    lv_obj_set_pos(s_pal.pal_win, ZVP_PAL_WIN_X, ZVP_PAL_WIN_Y);
    lv_obj_set_size(s_pal.pal_win, ZVP_PAL_WIN_W, ZVP_PAL_WIN_H);
    lv_obj_set_style_bg_color(s_pal.pal_win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_pal.pal_win, ZVP_UI_OPA_B1_LIGHT, 0);
    lv_obj_set_style_border_width(s_pal.pal_win, 0, 0);
    lv_obj_set_style_radius(s_pal.pal_win, 0, 0);
    lv_obj_set_style_shadow_width(s_pal.pal_win, 0, 0);
    lv_obj_set_style_pad_all(s_pal.pal_win, 0, 0);
    lv_obj_set_scrollbar_mode(s_pal.pal_win, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_pal.pal_win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_pal.pal_win, LV_OBJ_FLAG_CLICKABLE);

    /* 外边缘与顶栏 1px #FFFFFF (opa=68) 分割线 */
    (void)zvp_ui_make_divider(s_pal.pal_win, 0, 0, ZVP_PAL_WIN_W, 1, ZVP_UI_OPA_B1_DIVIDER);
    (void)zvp_ui_make_divider(s_pal.pal_win, ZVP_PAL_WIN_W - 1, 0, 1, ZVP_PAL_WIN_H, ZVP_UI_OPA_B1_DIVIDER);
    (void)zvp_ui_make_divider(s_pal.pal_win, 0, 47, ZVP_PAL_WIN_W - 1, 1, ZVP_UI_OPA_B1_DIVIDER);

    /* 顶栏无框 3 按钮: [调色盘/白平衡 (88x48)] | [滤镜名称 (96x48)] | [↺ (54x48)] */
    s_pal.btn_pal_mode = lv_button_create(s_pal.pal_win);
    lv_obj_set_pos(s_pal.btn_pal_mode, 0, 0);
    lv_obj_set_size(s_pal.btn_pal_mode, 88, 48);
    zvp_ui_style_frameless_item(s_pal.btn_pal_mode);
    lv_obj_set_ext_click_area(s_pal.btn_pal_mode, 2);
    lv_obj_add_event_cb(s_pal.btn_pal_mode, on_pal_mode_clicked, LV_EVENT_CLICKED, NULL);
    s_pal.lbl_pal_mode = zvp_ui_make_label(s_pal.btn_pal_mode, ZVP_TR("调色盘", "Style", "Tông", "パレット", "โทนสี", "Gaya", "調色盤"),
                                           &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_center(s_pal.lbl_pal_mode);
    (void)zvp_ui_make_divider(s_pal.pal_win, 88, 8, 1, 32, ZVP_UI_OPA_B1_DIVIDER);

    s_pal.btn_pal_filter = lv_button_create(s_pal.pal_win);
    lv_obj_set_pos(s_pal.btn_pal_filter, 89, 0);
    lv_obj_set_size(s_pal.btn_pal_filter, 96, 48);
    zvp_ui_style_frameless_item(s_pal.btn_pal_filter);
    lv_obj_set_ext_click_area(s_pal.btn_pal_filter, 2);
    lv_obj_add_event_cb(s_pal.btn_pal_filter, on_pal_filter_clicked, LV_EVENT_CLICKED, NULL);
    s_pal.lbl_pal_filter = zvp_ui_make_label(s_pal.btn_pal_filter, ZVP_TR("原厂", "Stock", "Gốc", "純正", "เดิม", "Bawaan", "原廠"),
                                             &zvp_font_zh18, ZVP_COLOR_TEXT_SUB_B1);
    lv_obj_set_width(s_pal.lbl_pal_filter, 90);
    lv_label_set_long_mode(s_pal.lbl_pal_filter, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_pal.lbl_pal_filter, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_pal.lbl_pal_filter);
    (void)zvp_ui_make_divider(s_pal.pal_win, 185, 8, 1, 32, ZVP_UI_OPA_B1_DIVIDER);

    s_pal.btn_pal_reset = lv_button_create(s_pal.pal_win);
    lv_obj_set_pos(s_pal.btn_pal_reset, 185, 0);
    lv_obj_set_size(s_pal.btn_pal_reset, 54, 48);
    zvp_ui_style_frameless_item(s_pal.btn_pal_reset);
    lv_obj_set_ext_click_area(s_pal.btn_pal_reset, 2);
    lv_obj_add_event_cb(s_pal.btn_pal_reset, on_pal_reset_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rst_ico = zvp_ui_make_label(s_pal.btn_pal_reset, "\xee\x80\x87",
                                          &zvp_font_lut_icons, ZVP_COLOR_WHITE);
    lv_obj_center(rst_ico);

    /* 下方 204x204 二维触控调色盘方格 (右移并下移避开防死区) */
    s_pal.pal_box = lv_obj_create(s_pal.pal_win);
    lv_obj_set_pos(s_pal.pal_box, 20, 56);
    lv_obj_set_size(s_pal.pal_box, ZVP_PAL_PAD_SIZE, ZVP_PAL_PAD_SIZE);
    lv_obj_set_style_bg_opa(s_pal.pal_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(s_pal.pal_box, ZVP_COLOR_WHITE, 0);
    lv_obj_set_style_border_width(s_pal.pal_box, 1, 0);
    lv_obj_set_style_border_opa(s_pal.pal_box, ZVP_UI_OPA_B1_DIVIDER, 0);
    lv_obj_set_style_radius(s_pal.pal_box, 0, 0);
    lv_obj_set_style_pad_all(s_pal.pal_box, 0, 0);
    lv_obj_set_scrollbar_mode(s_pal.pal_box, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(s_pal.pal_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_pal.pal_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_pal.pal_box, on_pal_box_event, LV_EVENT_ALL, NULL);

    /* 四象限轻薄通透底色块 */
    int32_t inner = ZVP_PAL_PAD_SIZE - 2; /* 202 */
    int32_t half = inner / 2;             /* 101 */
    int16_t k_qx[4] = { 0, (int16_t)half, 0, (int16_t)half };
    int16_t k_qy[4] = { 0, 0, (int16_t)half, (int16_t)half };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *q = lv_obj_create(s_pal.pal_box);
        lv_obj_remove_style_all(q);
        lv_obj_set_pos(q, k_qx[i], k_qy[i]);
        lv_obj_set_size(q, half, half);
        lv_obj_set_style_bg_color(q, ZVP_COLOR_WHITE, 0);
        lv_obj_set_style_bg_opa(q, ZVP_UI_OPA_B1_ACT_TINT, 0);
        lv_obj_clear_flag(q, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        s_pal.pal_quads[i] = q;
    }

    /* 均匀 6x6 细网格与静态中心十字参考线（严格 RGBA4444 16 阶） */
    static const int16_t k_grid_pos[4] = { 34, 67, 135, 168 };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *gv = make_pal_grid_rect(s_pal.pal_box, ZVP_COLOR_WHITE, ZVP_UI_OPA_B1_ACT_TINT);
        lv_obj_set_pos(gv, k_grid_pos[i], 0);
        lv_obj_set_size(gv, 1, inner);

        lv_obj_t *gh = make_pal_grid_rect(s_pal.pal_box, ZVP_COLOR_WHITE, ZVP_UI_OPA_B1_ACT_TINT);
        lv_obj_set_pos(gh, 0, k_grid_pos[i]);
        lv_obj_set_size(gh, inner, 1);
    }
    lv_obj_t *cv = make_pal_grid_rect(s_pal.pal_box, ZVP_COLOR_WHITE, ZVP_UI_OPA_B1_DEEP);
    lv_obj_set_pos(cv, half, 0);
    lv_obj_set_size(cv, 1, inner);

    lv_obj_t *ch = make_pal_grid_rect(s_pal.pal_box, ZVP_COLOR_WHITE, ZVP_UI_OPA_B1_DEEP);
    lv_obj_set_pos(ch, 0, half);
    lv_obj_set_size(ch, inner, 1);

    /* 四向边缘简标 */
    s_pal.pal_axis_lbls[0] = zvp_ui_make_label(s_pal.pal_box, ZVP_TR("亮", "L", "S", "明", "ส", "T", "亮"), &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_set_style_text_opa(s_pal.pal_axis_lbls[0], 204, 0);
    lv_obj_align(s_pal.pal_axis_lbls[0], LV_ALIGN_TOP_MID, 0, 2);

    s_pal.pal_axis_lbls[1] = zvp_ui_make_label(s_pal.pal_box, ZVP_TR("暗", "D", "T", "暗", "ม", "G", "暗"), &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_set_style_text_opa(s_pal.pal_axis_lbls[1], 204, 0);
    lv_obj_align(s_pal.pal_axis_lbls[1], LV_ALIGN_BOTTOM_MID, 0, -2);

    s_pal.pal_axis_lbls[2] = zvp_ui_make_label(s_pal.pal_box, ZVP_TR("冷", "C", "L", "冷", "ย", "D", "冷"), &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_set_style_text_opa(s_pal.pal_axis_lbls[2], 204, 0);
    lv_obj_align(s_pal.pal_axis_lbls[2], LV_ALIGN_LEFT_MID, 5, 0);

    s_pal.pal_axis_lbls[3] = zvp_ui_make_label(s_pal.pal_box, ZVP_TR("暖", "W", "Ấ", "暖", "อ", "H", "暖"), &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_set_style_text_opa(s_pal.pal_axis_lbls[3], 204, 0);
    lv_obj_align(s_pal.pal_axis_lbls[3], LV_ALIGN_RIGHT_MID, -5, 0);

    /* 16x16 高对比白圆点滑块 */
    s_pal.pal_dot = lv_obj_create(s_pal.pal_box);
    lv_obj_remove_style_all(s_pal.pal_dot);
    lv_obj_set_size(s_pal.pal_dot, 16, 16);
    lv_obj_set_pos(s_pal.pal_dot, half - 8, half - 8);
    lv_obj_set_style_bg_color(s_pal.pal_dot, ZVP_COLOR_WHITE, 0);
    lv_obj_set_style_bg_opa(s_pal.pal_dot, 255, 0);
    lv_obj_set_style_border_color(s_pal.pal_dot, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_border_width(s_pal.pal_dot, 2, 0);
    lv_obj_set_style_radius(s_pal.pal_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_clear_flag(s_pal.pal_dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_add_flag(s_pal.pal_win, LV_OBJ_FLAG_HIDDEN);

    /* 2. B1 无框快捷滤镜列表浮窗 (240, 160, 152x268, opa=119) */
    s_pal.pal_picker_win = lv_obj_create(scr);
    lv_obj_set_pos(s_pal.pal_picker_win, ZVP_PAL_PICKER_X, ZVP_PAL_PICKER_Y);
    lv_obj_set_size(s_pal.pal_picker_win, ZVP_PAL_PICKER_W, ZVP_PAL_PICKER_H);
    lv_obj_set_style_bg_color(s_pal.pal_picker_win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_pal.pal_picker_win, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_pal.pal_picker_win, 1, 0);
    lv_obj_set_style_border_color(s_pal.pal_picker_win, ZVP_COLOR_WHITE, 0);
    lv_obj_set_style_border_opa(s_pal.pal_picker_win, ZVP_UI_OPA_B1_DIVIDER, 0);
    lv_obj_set_style_radius(s_pal.pal_picker_win, 0, 0);
    lv_obj_set_style_shadow_width(s_pal.pal_picker_win, 0, 0);
    lv_obj_set_style_pad_all(s_pal.pal_picker_win, 2, 0);
    lv_obj_set_style_pad_row(s_pal.pal_picker_win, 0, 0);
    lv_obj_set_flex_flow(s_pal.pal_picker_win, LV_FLEX_FLOW_COLUMN);
    zvp_ui_style_scrollbar_3px(s_pal.pal_picker_win);
    lv_obj_add_flag(s_pal.pal_picker_win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_pal.pal_picker_win, LV_OBJ_FLAG_CLICKABLE);

    for (uint32_t i = 0u; i < ZVP_LUT_NUM_SLOTS; i++) {
        lv_obj_t *pb = lv_button_create(s_pal.pal_picker_win);
        lv_obj_set_size(pb, ZVP_PAL_PICKER_W - 6, 40);
        zvp_ui_style_frameless_item(pb);
        lv_obj_set_style_pad_hor(pb, 8, 0);
        lv_obj_add_event_cb(pb, on_pal_picker_item_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *pl = zvp_ui_make_label(pb, "LUT", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB_B1);
        lv_obj_set_width(pl, ZVP_PAL_PICKER_W - 22);
        lv_label_set_long_mode(pl, LV_LABEL_LONG_CLIP);
        lv_obj_align(pl, LV_ALIGN_LEFT_MID, 0, 0);
        s_pal.pal_picker_btns[i] = pb;
    }

    lv_obj_add_flag(s_pal.pal_picker_win, LV_OBJ_FLAG_HIDDEN);
}

void zvp_ui_overlay_palette_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    update_palette_pad_visual(rt);
    sync_pal_picker_list(rt);
}

void zvp_ui_overlay_palette_sync(zvp_ui_t *ui, bool show_pal, bool show_pal_picker)
{
    (void)ui;
    if (!show_pal) {
        s_pal.pal_picker_open = false;
    }
    if (s_pal.pal_win) {
        if (show_pal) lv_obj_clear_flag(s_pal.pal_win, LV_OBJ_FLAG_HIDDEN);
        else          lv_obj_add_flag(s_pal.pal_win, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_pal.pal_picker_win) {
        if (show_pal_picker && s_pal.pal_picker_open) lv_obj_clear_flag(s_pal.pal_picker_win, LV_OBJ_FLAG_HIDDEN);
        else                                          lv_obj_add_flag(s_pal.pal_picker_win, LV_OBJ_FLAG_HIDDEN);
    }
}

void zvp_ui_overlay_palette_reset_state(void)
{
    s_pal.pal_picker_open = false;
}

bool zvp_ui_overlay_palette_picker_open(bool show_pal)
{
    if (!show_pal) {
        s_pal.pal_picker_open = false;
        return false;
    }
    return s_pal.pal_picker_open;
}

void zvp_ui_toggle_palette(zvp_ui_t *ui, const char *src)
{
    (void)ui;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    bool next = !rt->palette.enabled;
    zvp_palette_set_enabled(&rt->palette, next);
    if (!next) {
        s_pal.pal_picker_open = false;
    }
    zvp_runtime_save_prefs();
    zvp_logf("ui palette -> %d src=%s", next ? 1 : 0, src ? src : "?");
    zvp_ui_refresh(&rt->ui);
    zvp_ui_sync_overlay(&rt->ui);
}
