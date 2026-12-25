#include "zvp_ui_internal.h"
#if ZVP_FEAT_COLOR_CAL
#include "zvp_color_cal.h"
#endif
#if ZVP_FEAT_ASPECT
#include "zvp_aspect.h"
#endif
#if ZVP_FEAT_PB_FOCUS
#include "zvp_pb_focus.h"
#endif

typedef enum {
    ZVP_DISP_MODE_BENTO = 0,
#if ZVP_FEAT_COLOR_CAL
    ZVP_DISP_MODE_CAL_LIVE,
    ZVP_DISP_MODE_MON_PICKER,
#endif
#if ZVP_FEAT_ASPECT
    ZVP_DISP_MODE_ASPECT_LIVE,
#endif
#if ZVP_FEAT_POSE_GUIDE
    ZVP_DISP_MODE_POSE_SUB,
#endif
} zvp_disp_mode_t;

typedef struct zvp_disp_ui_ctx {
    zvp_disp_mode_t mode;

    /* Display Bento 首页（动态排版容器与导航表） */
    lv_obj_t *bento_box;
    lv_obj_t *top_cards[3];
    int       top_cnt;
    lv_obj_t *bot_cards[3];
    int       bot_cnt;

#if ZVP_FEAT_COLOR_CAL
    lv_obj_t *card_cal;
    lv_obj_t *btn_cal_badge;
    lv_obj_t *lbl_cal_badge;
    lv_obj_t *lbl_cal_desc;
#endif

#if ZVP_FEAT_ASPECT
    lv_obj_t *card_aspect;
    lv_obj_t *btn_aspect_badge;
    lv_obj_t *lbl_aspect_badge;
    lv_obj_t *lbl_aspect_desc;
#endif

#if ZVP_FEAT_POSE_GUIDE
    lv_obj_t *card_pose;
    lv_obj_t *btn_pose_badge;
    lv_obj_t *lbl_pose_badge;
    lv_obj_t *lbl_pose_desc;
#endif

#if ZVP_FEAT_COLOR_CAL
    lv_obj_t *card_monitor;
    lv_obj_t *badge_monitor;
    lv_obj_t *lbl_monitor_badge;

    /* 监看还原模式选择器（PP 伽马对应模式网格 + 伪色开关） */
    lv_obj_t *mon_picker;
    lv_obj_t *btn_mon_picker_back;
    lv_obj_t *mon_picker_btns[ZVP_CAL_MON_COUNT + 1];
    lv_obj_t *mon_picker_lbls[ZVP_CAL_MON_COUNT + 1];
    int       mon_picker_sel;
#endif
#if ZVP_FEAT_PALETTE
    lv_obj_t *card_palette;
    lv_obj_t *badge_palette;
    lv_obj_t *lbl_palette_badge;
#endif
#if ZVP_FEAT_PB_FOCUS
    lv_obj_t *card_pbfocus;
    lv_obj_t *badge_pbfocus;
    lv_obj_t *lbl_pbfocus_badge;
#endif

#if ZVP_FEAT_COLOR_CAL
    /* 透明屏幕校色工作台 (cal_live) */
    lv_obj_t *wb_topbar;
    lv_obj_t *btn_wb_back;
    lv_obj_t *btn_wb_enable;
    lv_obj_t *lbl_wb_enable;
    lv_obj_t *btn_wb_bright;
    lv_obj_t *lbl_wb_bright;
    lv_obj_t *btn_wb_preset;
    lv_obj_t *lbl_wb_preset;
    lv_obj_t *btn_wb_cmp;
    lv_obj_t *lbl_wb_cmp;

    lv_obj_t *drawer_bright;
    lv_obj_t *bright_btns[ZVP_CAL_BRIGHT_COUNT];
    lv_obj_t *bright_lbls[ZVP_CAL_BRIGHT_COUNT];
    lv_obj_t *bright_inds[ZVP_CAL_BRIGHT_COUNT];
    lv_obj_t *bright_dots[ZVP_CAL_BRIGHT_COUNT];

    lv_obj_t *drawer_preset;
    lv_obj_t *preset_btns[ZVP_CAL_PRESET_COUNT];
    lv_obj_t *preset_lbls[ZVP_CAL_PRESET_COUNT];
    lv_obj_t *preset_inds[ZVP_CAL_PRESET_COUNT];
    lv_obj_t *drawer_backdrop;

    lv_obj_t *ruler_bar;
    lv_obj_t *btn_single_zero;
    lv_obj_t *lbl_ruler_name;
    lv_obj_t *lbl_ruler_val;
    zvp_ui_ruler_t ruler;
    lv_obj_t *btn_reset_bright;
    lv_obj_t *lbl_reset_bright_ico;
    lv_obj_t *lbl_reset_bright_txt;

    lv_obj_t *param_dock;
    lv_obj_t *param_btns[ZVP_CAL_PARAM_COUNT];
    lv_obj_t *param_names[ZVP_CAL_PARAM_COUNT];
    lv_obj_t *param_vals[ZVP_CAL_PARAM_COUNT];
    lv_obj_t *param_dots[ZVP_CAL_PARAM_COUNT];
    lv_obj_t *param_inds[ZVP_CAL_PARAM_COUNT];

    zvp_cal_param_t sel_param;
    uint8_t         open_drawer; /* 0=无, 1=亮度档位, 2=校色预设 */
    bool            peeking;
#endif
} zvp_disp_ui_ctx_t;

static zvp_disp_ui_ctx_t s_disp;

/* ============================================================================
 * 校色工作台操作动作
 * ========================================================================== */

static void sync_cal_layers_visibility(const zvp_runtime_t *rt)
{
#if ZVP_FEAT_COLOR_CAL
    bool show_wb = rt && rt->input.menu_visible && (s_disp.mode == ZVP_DISP_MODE_CAL_LIVE);
    bool show_outer = show_wb && !s_disp.peeking;

    zvp_ui_set_hidden_if_changed(s_disp.wb_topbar, !show_outer);
    zvp_ui_set_hidden_if_changed(s_disp.drawer_bright, !(show_outer && s_disp.open_drawer == 1u));
    zvp_ui_set_hidden_if_changed(s_disp.drawer_preset, !(show_outer && s_disp.open_drawer == 2u));
    zvp_ui_set_hidden_if_changed(s_disp.drawer_backdrop, !(show_outer && s_disp.open_drawer != 0u));
    zvp_ui_set_hidden_if_changed(s_disp.ruler_bar, !show_wb);
    zvp_ui_set_hidden_if_changed(s_disp.param_dock, !show_outer);

    bool show_picker = rt && rt->input.menu_visible && (s_disp.mode == ZVP_DISP_MODE_MON_PICKER);
    zvp_ui_set_hidden_if_changed(s_disp.mon_picker, !show_picker);
#else
    (void)rt;
#endif
}

static lv_obj_t *display_first_bento_card(void)
{
    if (s_disp.top_cnt > 0 && s_disp.top_cards[0]) return s_disp.top_cards[0];
    if (s_disp.bot_cnt > 0 && s_disp.bot_cards[0]) return s_disp.bot_cards[0];
    return NULL;
}

static void display_enter_mode(zvp_ui_t *ui, zvp_disp_mode_t mode)
{
    zvp_runtime_t *rt = zvp_runtime_get();
    zvp_disp_mode_t prev = s_disp.mode;
    s_disp.mode = mode;
#if ZVP_FEAT_COLOR_CAL
    s_disp.open_drawer = 0u;
    s_disp.peeking = false;

    if (prev == ZVP_DISP_MODE_CAL_LIVE && mode != ZVP_DISP_MODE_CAL_LIVE &&
        rt && rt->color_cal.compare_original) {
        (void)zvp_color_cal_toggle_compare(&rt->color_cal, zvp_monotonic_ms());
    }
#endif

#if ZVP_FEAT_COLOR_CAL
    if (mode == ZVP_DISP_MODE_CAL_LIVE) {
        if (rt) {
            (void)zvp_color_cal_sync_external_bright(&rt->color_cal, zvp_monotonic_ms());
        }
#if ZVP_FEAT_ASPECT
        zvp_ui_aspect_workbench_show(ui, rt, false);
#endif
        zvp_ui_set_workbench_active(ui, true);
        sync_cal_layers_visibility(rt);
        zvp_ui_refresh(ui);
        zvp_ui_set_focus_obj(ui, s_disp.param_btns[s_disp.sel_param]);
        return;
    }
    if (mode == ZVP_DISP_MODE_MON_PICKER) {
        s_disp.mon_picker_sel = (rt && rt->color_cal.monitor_lut < ZVP_CAL_MON_COUNT)
                                    ? (int)rt->color_cal.monitor_lut : 0;
        sync_cal_layers_visibility(rt);
        zvp_ui_refresh(ui);
        if (s_disp.mon_picker_btns[s_disp.mon_picker_sel]) {
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[s_disp.mon_picker_sel]);
        }
        return;
    }
#endif
#if ZVP_FEAT_ASPECT
    if (mode == ZVP_DISP_MODE_ASPECT_LIVE) {
        sync_cal_layers_visibility(rt);
        zvp_ui_aspect_workbench_show(ui, rt, true);
        return;
    }
#endif
#if ZVP_FEAT_POSE_GUIDE
    if (mode == ZVP_DISP_MODE_POSE_SUB) {
        sync_cal_layers_visibility(rt);
#if ZVP_FEAT_ASPECT
        zvp_ui_aspect_workbench_show(ui, rt, false);
#endif
        zvp_ui_set_workbench_active(ui, false);
        zvp_ui_shell_set_submode(ui, true);
        zvp_ui_set_hidden_if_changed(s_disp.bento_box, true);
        zvp_ui_pose_subpage_show(ui, rt, true);
        zvp_ui_refresh(ui);
        lv_obj_t *pf = zvp_ui_pose_subpage_initial_focus();
        if (pf) zvp_ui_set_focus_obj(ui, pf);
        return;
    }
#endif
    sync_cal_layers_visibility(rt);
#if ZVP_FEAT_ASPECT
    zvp_ui_aspect_workbench_show(ui, rt, false);
#endif
#if ZVP_FEAT_POSE_GUIDE
    zvp_ui_pose_subpage_show(ui, rt, false);
#endif
    zvp_ui_shell_set_submode(ui, false);
    zvp_ui_set_hidden_if_changed(s_disp.bento_box, false);
    zvp_ui_set_workbench_active(ui, false);
    zvp_ui_refresh(ui);
    lv_obj_t *back_focus = display_first_bento_card();
#if ZVP_FEAT_COLOR_CAL
    if (prev == ZVP_DISP_MODE_CAL_LIVE && s_disp.card_cal) {
        back_focus = s_disp.card_cal;
    }
    if (prev == ZVP_DISP_MODE_MON_PICKER && s_disp.card_monitor) {
        back_focus = s_disp.card_monitor;
    }
#endif
#if ZVP_FEAT_ASPECT
    if (prev == ZVP_DISP_MODE_ASPECT_LIVE && s_disp.card_aspect) {
        back_focus = s_disp.card_aspect;
    }
#endif
#if ZVP_FEAT_POSE_GUIDE
    if (prev == ZVP_DISP_MODE_POSE_SUB && s_disp.card_pose) {
        back_focus = s_disp.card_pose;
    }
#endif
    (void)prev;
    if (back_focus) {
        zvp_ui_set_focus_obj(ui, back_focus);
    }
}

#if ZVP_FEAT_COLOR_CAL || ZVP_FEAT_ASPECT || ZVP_FEAT_POSE_GUIDE
static void display_exit_workbench(zvp_ui_t *ui)
{
    display_enter_mode(ui, ZVP_DISP_MODE_BENTO);
}
#endif

#if ZVP_FEAT_COLOR_CAL
static void trigger_cal_toggle_enable(zvp_runtime_t *rt, const char *src)
{
    if (!rt) return;
    int rc = zvp_color_cal_set_enabled(&rt->color_cal, !rt->color_cal.enabled,
                                       true, zvp_monotonic_ms());
    zvp_logf("[cal] enable(%s) -> %d rc=%d", src ? src : "?",
             rt->color_cal.enabled ? 1 : 0, rc);
    zvp_ui_refresh(&rt->ui);
}

static void trigger_cal_step_param_ex(zvp_runtime_t *rt, int delta, bool sync_sources,
                                      bool log_step, const char *src)
{
    if (!rt) return;
    if ((uint32_t)s_disp.sel_param >= ZVP_CAL_PARAM_COUNT) {
        s_disp.sel_param = ZVP_CAL_PARAM_TEMP;
    }
    int rc = zvp_color_cal_step_param_ex(&rt->color_cal, s_disp.sel_param, delta,
                                          sync_sources, zvp_monotonic_ms());
    if (log_step) {
        zvp_logf("[cal] step(%s) p=%u d=%d rc=%d", src ? src : "?",
                 (unsigned)s_disp.sel_param, delta, rc);
    }
    zvp_ui_refresh(&rt->ui);
}

static void trigger_cal_step_param(zvp_runtime_t *rt, int delta, const char *src)
{
    trigger_cal_step_param_ex(rt, delta, true, true, src);
}

static void trigger_cal_zero_single(zvp_runtime_t *rt, const char *src)
{
    if (!rt) return;
    int32_t cur_v = (int32_t)rt->color_cal.params.vals[s_disp.sel_param];
    if (cur_v != 0) {
        trigger_cal_step_param(rt, -cur_v, src ? src : "zero_single");
    }
}

static void on_cal_ruler_step(int32_t delta, void *ud)
{
    (void)ud;
    zvp_runtime_t *rt = zvp_runtime_get();
    bool dragging = s_disp.ruler.dragging;
    trigger_cal_step_param_ex(rt, (int)delta, !dragging, !dragging, "wb_ruler");
}

static void on_cal_ruler_peek(bool peeking, void *ud)
{
    (void)ud;
    zvp_runtime_t *rt = zvp_runtime_get();
    s_disp.peeking = peeking;
    if (!peeking && rt) {
        zvp_color_cal_flush_sources(&rt->color_cal);
    }
    sync_cal_layers_visibility(rt);
}

/* Bento 首页回调 */
static void on_card_cal_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt) display_enter_mode(&rt->ui, ZVP_DISP_MODE_CAL_LIVE);
}

static void on_card_cal_badge_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    zvp_ui_set_focus_obj(&rt->ui, s_disp.card_cal);
    trigger_cal_toggle_enable(rt, "bento_badge");
}
#endif /* ZVP_FEAT_COLOR_CAL */

#if ZVP_FEAT_ASPECT
static void on_card_aspect_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt) display_enter_mode(&rt->ui, ZVP_DISP_MODE_ASPECT_LIVE);
}

static void on_card_aspect_badge_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    zvp_aspect_set_enabled(&rt->aspect, !rt->aspect.enabled);
    zvp_aspect_recompute(&rt->aspect, zvp_input_is_ui_rotated_180(&rt->input));
    zvp_runtime_save_prefs();
    zvp_logf("[aspect] bento_badge -> en=%d", rt->aspect.enabled ? 1 : 0);
    zvp_ui_set_focus_obj(&rt->ui, s_disp.card_aspect);
    zvp_ui_refresh(&rt->ui);
    zvp_ui_sync_overlay(&rt->ui);
}
#endif /* ZVP_FEAT_ASPECT */

#if ZVP_FEAT_POSE_GUIDE
static void on_card_pose_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    display_enter_mode(&rt->ui, ZVP_DISP_MODE_POSE_SUB);
}

static void on_card_pose_badge_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    zvp_ui_set_focus_obj(&rt->ui, s_disp.card_pose);
    zvp_ui_pose_toggle(&rt->ui, rt, "bento_badge");
}
#endif

#if ZVP_FEAT_COLOR_CAL
#define ZVP_MON_PICKER_FC_IDX  ((int)ZVP_CAL_MON_COUNT)
#define ZVP_MON_PICKER_ITEMS   ((int)ZVP_CAL_MON_COUNT + 1)

static void on_mon_picker_item_clicked(lv_event_t *e)
{
    uint8_t idx = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || (int)idx > ZVP_MON_PICKER_FC_IDX) return;
    if ((int)idx == ZVP_MON_PICKER_FC_IDX) {
        bool next = !rt->color_cal.false_color;
        (void)zvp_color_cal_set_false_color(&rt->color_cal, next, true, zvp_monotonic_ms());
        zvp_logf("[cal] false_color -> %d (%s)", next ? 1 : 0, next ? "on" : "off");
        display_enter_mode(&rt->ui, ZVP_DISP_MODE_BENTO);
        return;
    }
    (void)zvp_color_cal_set_monitor_lut(&rt->color_cal, idx, true, zvp_monotonic_ms());
    zvp_logf("[cal] monitor_lut -> %u (%s)", (unsigned)idx,
             zvp_cal_monitor_label(idx, true));
    display_enter_mode(&rt->ui, ZVP_DISP_MODE_BENTO);
}

static void on_mon_picker_back_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    display_enter_mode(&rt->ui, ZVP_DISP_MODE_BENTO);
}

static void on_card_monitor_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    zvp_ui_set_focus_obj(&rt->ui, s_disp.card_monitor);
    display_enter_mode(&rt->ui, ZVP_DISP_MODE_MON_PICKER);
}
#endif

#if ZVP_FEAT_PALETTE
static void on_card_palette_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    zvp_ui_set_focus_obj(&rt->ui, s_disp.card_palette);
    zvp_ui_toggle_palette(&rt->ui, "display_bento");
}
#endif

#if ZVP_FEAT_PB_FOCUS
static void on_card_pbfocus_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    zvp_ui_set_focus_obj(&rt->ui, s_disp.card_pbfocus);
    rt->pb_focus_enabled = !rt->pb_focus_enabled;
    zvp_pb_focus_set_enabled(rt->pb_focus_enabled);
    zvp_runtime_save_prefs();
    zvp_logf("[pbf] toggle(display_bento) -> %d", rt->pb_focus_enabled ? 1 : 0);
    zvp_ui_refresh(&rt->ui);
}
#endif

#if ZVP_FEAT_COLOR_CAL
/* 工作台顶栏与抽屉回调 */
static void on_wb_back_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt) display_exit_workbench(&rt->ui);
}

static void on_wb_enable_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt) {
        s_disp.open_drawer = 0u;
        trigger_cal_toggle_enable(rt, "wb_top");
    }
}

static void on_wb_bright_toggle_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    s_disp.open_drawer = (s_disp.open_drawer == 1u) ? 0u : 1u;
    sync_cal_layers_visibility(rt);
    zvp_ui_refresh(&rt->ui);
}

static void on_wb_preset_toggle_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    s_disp.open_drawer = (s_disp.open_drawer == 2u) ? 0u : 2u;
    sync_cal_layers_visibility(rt);
    zvp_ui_refresh(&rt->ui);
}

static void on_wb_backdrop_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    s_disp.open_drawer = 0u;
    sync_cal_layers_visibility(rt);
    if (rt) {
        zvp_ui_refresh(&rt->ui);
    }
}

static void on_wb_cmp_event(lv_event_t *e)
{
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        s_disp.open_drawer = 0u;
        if (!rt->color_cal.compare_original) {
            (void)zvp_color_cal_toggle_compare(&rt->color_cal, zvp_monotonic_ms());
            zvp_ui_refresh(&rt->ui);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (rt->color_cal.compare_original) {
            (void)zvp_color_cal_toggle_compare(&rt->color_cal, zvp_monotonic_ms());
            zvp_ui_refresh(&rt->ui);
        }
    }
}

static void on_wb_bright_item_clicked(lv_event_t *e)
{
    uint8_t lv = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || lv >= ZVP_CAL_BRIGHT_COUNT) return;
    (void)zvp_color_cal_select_bright(&rt->color_cal, lv, true, true, zvp_monotonic_ms());
    s_disp.open_drawer = 0u;
    sync_cal_layers_visibility(rt);
    zvp_ui_set_focus_obj(&rt->ui, s_disp.btn_wb_bright);
    zvp_ui_refresh(&rt->ui);
}

static void on_wb_preset_item_clicked(lv_event_t *e)
{
    uint8_t idx = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || idx >= ZVP_CAL_PRESET_COUNT) return;
    (void)zvp_color_cal_select_preset(&rt->color_cal, idx, true, zvp_monotonic_ms());
    s_disp.open_drawer = 0u;
    sync_cal_layers_visibility(rt);
    zvp_ui_set_focus_obj(&rt->ui, s_disp.btn_wb_preset);
    zvp_ui_refresh(&rt->ui);
}

static void on_wb_single_zero_clicked(lv_event_t *e)
{
    (void)e;
    trigger_cal_zero_single(zvp_runtime_get(), "wb_single_zero");
}

static void on_wb_reset_bright_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    (void)zvp_color_cal_reset_params(&rt->color_cal, true, zvp_monotonic_ms());
    zvp_logf("[cal] reset_bright -> lv=%u", (unsigned)rt->color_cal.active_bright);
    zvp_ui_refresh(&rt->ui);
}

static void on_wb_param_clicked(lv_event_t *e)
{
    uint32_t idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || idx >= ZVP_CAL_PARAM_COUNT) return;
    s_disp.sel_param = (zvp_cal_param_t)idx;
    s_disp.open_drawer = 0u;
    zvp_ui_set_focus_obj(&rt->ui, s_disp.param_btns[idx]);
    zvp_ui_refresh(&rt->ui);
}

static lv_obj_t *make_b1_top_slot(lv_obj_t *parent, int32_t x, int32_t w,
                                  const char *txt, lv_event_cb_t cb,
                                  lv_obj_t **out_lbl)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, 0);
    lv_obj_set_size(b, w, 55);
    zvp_ui_style_frameless_item(b);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *lbl = zvp_ui_make_label(b, txt, &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_set_width(lbl, w - 8);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(lbl);
    if (out_lbl) *out_lbl = lbl;
    return b;
}

static void build_drawer_row(lv_obj_t *drawer, uint32_t count,
                             const char *const *labels,
                             lv_event_cb_t cb,
                             lv_obj_t **out_btns, lv_obj_t **out_lbls,
                             lv_obj_t **out_inds, lv_obj_t **out_dots)
{
    int32_t cell_w = 640 / (int32_t)count;
    for (uint32_t i = 0u; i < count; ++i) {
        int32_t bx = (int32_t)i * cell_w;
        int32_t bw = (i + 1u == count) ? (640 - bx) : cell_w;
        lv_obj_t *b = lv_button_create(drawer);
        lv_obj_set_pos(b, bx, 0);
        lv_obj_set_size(b, bw, 51);
        zvp_ui_style_frameless_item(b);
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *lbl = zvp_ui_make_label(b, labels ? labels[i] : "", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB_B1);
        lv_obj_center(lbl);

        lv_obj_t *ind = lv_obj_create(b);
        lv_obj_set_pos(ind, 8, 49);
        lv_obj_set_size(ind, bw - 16, 2);
        lv_obj_set_style_bg_color(ind, ZVP_COLOR_FOCUS_AMBER, 0);
        lv_obj_set_style_bg_opa(ind, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(ind, 0, 0);
        lv_obj_clear_flag(ind, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(ind, LV_OBJ_FLAG_HIDDEN);

        if (out_dots) {
            lv_obj_t *dot = lv_obj_create(b);
            lv_obj_set_pos(dot, bw - 14, 8);
            lv_obj_set_size(dot, 5, 5);
            lv_obj_set_style_bg_color(dot, ZVP_COLOR_FOCUS_AMBER, 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(dot, 0, 0);
            lv_obj_set_style_radius(dot, 0, 0);
            lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
            out_dots[i] = dot;
        }

        out_btns[i] = b;
        out_lbls[i] = lbl;
        out_inds[i] = ind;
    }
    (void)zvp_ui_make_divider(drawer, 0, 51, ZVP_SCREEN_WIDTH, 1, ZVP_UI_OPA_B1_DIVIDER);
}
#endif /* ZVP_FEAT_COLOR_CAL */

static void display_build(zvp_ui_t *ui, lv_obj_t *page)
{
    (void)ui;
    memset(&s_disp, 0, sizeof(s_disp));
    s_disp.mode = ZVP_DISP_MODE_BENTO;

    s_disp.bento_box = lv_obj_create(page);
    lv_obj_set_pos(s_disp.bento_box, 0, 0);
    lv_obj_set_size(s_disp.bento_box, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(s_disp.bento_box, 0, 0);
    lv_obj_set_style_border_width(s_disp.bento_box, 0, 0);
    lv_obj_set_style_pad_all(s_disp.bento_box, 0, 0);
    lv_obj_clear_flag(s_disp.bento_box, LV_OBJ_FLAG_SCROLLABLE);

    /* 动态统计上下排启用卡片数量并计算对称尺寸（精简版自动拉伸为通栏对称 2 卡） */
    const int top_total = (ZVP_FEAT_COLOR_CAL ? 1 : 0) +
                          (ZVP_FEAT_ASPECT ? 1 : 0) +
                          (ZVP_FEAT_POSE_GUIDE ? 1 : 0);
    const int bot_total = (ZVP_FEAT_COLOR_CAL ? 1 : 0) +
                          (ZVP_FEAT_PALETTE ? 1 : 0) +
                          (ZVP_FEAT_PB_FOCUS ? 1 : 0);

    const int32_t top_w = (top_total == 3) ? 196 : ((top_total == 2) ? 299 : 608);
    const int32_t top_h = (bot_total > 0) ? 182 : 350;
    const int32_t badge_w = (top_total == 3) ? 68 : 96;
    const int32_t badge_h = (top_total == 3) ? 30 : 36;
    const int32_t badge_x = top_w - badge_w - 12;
    const int32_t desc_w = top_w - 24;
    const lv_font_t *top_title_font = (top_total == 3) ? &zvp_font_zh20 : &zvp_font_zh24;
    int top_col = 0;
    (void)top_w;
    (void)top_h;
    (void)badge_w;
    (void)badge_h;
    (void)badge_x;
    (void)desc_w;
    (void)top_title_font;
    (void)top_col;

#if ZVP_FEAT_COLOR_CAL
    /* 上排：屏幕校色 */
    {
        int32_t cx = 16 + top_col * (top_w + 10);
        s_disp.card_cal = lv_button_create(s_disp.bento_box);
        lv_obj_set_pos(s_disp.card_cal, cx, 10);
        lv_obj_set_size(s_disp.card_cal, top_w, top_h);
        zvp_ui_style_m1_card(s_disp.card_cal, false);
        lv_obj_add_event_cb(s_disp.card_cal, on_card_cal_clicked, LV_EVENT_CLICKED, NULL);

        lv_obj_t *lt_cal = zvp_ui_make_label(s_disp.card_cal,
                                             ZVP_TR("屏幕校色", "Color Cal", "Cân màu", "液晶キャリブ", "ปรับสีจอ", "Kalibrasi", "螢幕校色"),
                                             top_title_font, ZVP_COLOR_WHITE);
        lv_obj_set_pos(lt_cal, 12, 12);
        lv_obj_set_width(lt_cal, badge_x - 16);
        lv_label_set_long_mode(lt_cal, LV_LABEL_LONG_CLIP);

        s_disp.btn_cal_badge = lv_button_create(s_disp.card_cal);
        lv_obj_set_pos(s_disp.btn_cal_badge, badge_x, 10);
        lv_obj_set_size(s_disp.btn_cal_badge, badge_w, badge_h);
        zvp_ui_style_m1_mini_btn(s_disp.btn_cal_badge, ZVP_UI_TONE_NEUTRAL);
        lv_obj_add_event_cb(s_disp.btn_cal_badge, on_card_cal_badge_clicked, LV_EVENT_CLICKED, NULL);
        s_disp.lbl_cal_badge = zvp_ui_make_label(s_disp.btn_cal_badge, ZVP_TR("关闭", "OFF", "Tắt", "切", "ปิด", "OFF", "關閉"),
                                                 &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
        lv_obj_center(s_disp.lbl_cal_badge);

        s_disp.lbl_cal_desc = zvp_ui_make_label(s_disp.card_cal, "", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
        lv_obj_set_pos(s_disp.lbl_cal_desc, 12, 54);
        lv_obj_set_width(s_disp.lbl_cal_desc, desc_w);
        lv_label_set_long_mode(s_disp.lbl_cal_desc, LV_LABEL_LONG_WRAP);

        lv_obj_t *cal_go = zvp_ui_make_label(s_disp.card_cal,
                                             ZVP_TR("进入工作台 >", "Workbench >", "Vào bảng >", "調整画面へ >", "เปิดแผงปรับ >", "Panel >", "進入工作臺 >"),
                                             &zvp_font_zh18, ZVP_COLOR_TEXT_DIS);
        lv_obj_set_pos(cal_go, 12, top_h - 34);
        s_disp.top_cards[s_disp.top_cnt++] = s_disp.card_cal;
        top_col++;
    }
#endif

#if ZVP_FEAT_ASPECT
    /* 上排：纵横比遮罩 */
    {
        int32_t cx = 16 + top_col * (top_w + 10);
        s_disp.card_aspect = lv_button_create(s_disp.bento_box);
        lv_obj_set_pos(s_disp.card_aspect, cx, 10);
        lv_obj_set_size(s_disp.card_aspect, top_w, top_h);
        zvp_ui_style_m1_card(s_disp.card_aspect, false);
        lv_obj_add_event_cb(s_disp.card_aspect, on_card_aspect_clicked, LV_EVENT_CLICKED, NULL);

        lv_obj_t *lt_asp = zvp_ui_make_label(s_disp.card_aspect,
                                             ZVP_TR("纵横比遮罩", "Aspect", "Tỷ lệ", "アスペクト枠", "กรอบสัดส่วน", "Rasio", "縱橫比遮罩"),
                                             top_title_font, ZVP_COLOR_WHITE);
        lv_obj_set_pos(lt_asp, 12, 12);
        lv_obj_set_width(lt_asp, badge_x - 16);
        lv_label_set_long_mode(lt_asp, LV_LABEL_LONG_CLIP);

        s_disp.btn_aspect_badge = lv_button_create(s_disp.card_aspect);
        lv_obj_set_pos(s_disp.btn_aspect_badge, badge_x, 10);
        lv_obj_set_size(s_disp.btn_aspect_badge, badge_w, badge_h);
        zvp_ui_style_m1_mini_btn(s_disp.btn_aspect_badge, ZVP_UI_TONE_NEUTRAL);
        lv_obj_add_event_cb(s_disp.btn_aspect_badge, on_card_aspect_badge_clicked, LV_EVENT_CLICKED, NULL);
        s_disp.lbl_aspect_badge = zvp_ui_make_label(s_disp.btn_aspect_badge, ZVP_TR("关闭", "OFF", "Tắt", "切", "ปิด", "OFF", "關閉"),
                                                    &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
        lv_obj_center(s_disp.lbl_aspect_badge);

        s_disp.lbl_aspect_desc = zvp_ui_make_label(s_disp.card_aspect, "", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
        lv_obj_set_pos(s_disp.lbl_aspect_desc, 12, 54);
        lv_obj_set_width(s_disp.lbl_aspect_desc, desc_w);
        lv_label_set_long_mode(s_disp.lbl_aspect_desc, LV_LABEL_LONG_WRAP);

        lv_obj_t *asp_go = zvp_ui_make_label(s_disp.card_aspect,
                                             ZVP_TR("进入工作台 >", "Workbench >", "Vào bảng >", "調整画面へ >", "เปิดแผงปรับ >", "Panel >", "進入工作臺 >"),
                                             &zvp_font_zh18, ZVP_COLOR_TEXT_DIS);
        lv_obj_set_pos(asp_go, 12, top_h - 34);
        s_disp.top_cards[s_disp.top_cnt++] = s_disp.card_aspect;
        top_col++;
    }
#endif

#if ZVP_FEAT_POSE_GUIDE
    /* 上排：姿势引导 */
    {
        int32_t cx = 16 + top_col * (top_w + 10);
        s_disp.card_pose = lv_button_create(s_disp.bento_box);
        lv_obj_set_pos(s_disp.card_pose, cx, 10);
        lv_obj_set_size(s_disp.card_pose, top_w, top_h);
        zvp_ui_style_m1_card(s_disp.card_pose, false);
        lv_obj_add_event_cb(s_disp.card_pose, on_card_pose_clicked, LV_EVENT_CLICKED, NULL);

        lv_obj_t *lt_pose = zvp_ui_make_label(s_disp.card_pose,
                                              ZVP_TR("姿势引导", "Pose Guide", "Dáng mẫu", "ポーズガイド", "ไกด์ท่าโพส", "Panduan Pose", "姿勢引導"),
                                              top_title_font, ZVP_COLOR_WHITE);
        lv_obj_set_pos(lt_pose, 12, 12);
        lv_obj_set_width(lt_pose, badge_x - 16);
        lv_label_set_long_mode(lt_pose, LV_LABEL_LONG_CLIP);

        s_disp.btn_pose_badge = lv_button_create(s_disp.card_pose);
        lv_obj_set_pos(s_disp.btn_pose_badge, badge_x, 10);
        lv_obj_set_size(s_disp.btn_pose_badge, badge_w, badge_h);
        zvp_ui_style_m1_mini_btn(s_disp.btn_pose_badge, ZVP_UI_TONE_NEUTRAL);
        lv_obj_add_event_cb(s_disp.btn_pose_badge, on_card_pose_badge_clicked, LV_EVENT_CLICKED, NULL);
        s_disp.lbl_pose_badge = zvp_ui_make_label(s_disp.btn_pose_badge, ZVP_TR("关闭", "OFF", "Tắt", "切", "ปิด", "OFF", "關閉"),
                                                  &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
        lv_obj_center(s_disp.lbl_pose_badge);

        s_disp.lbl_pose_desc = zvp_ui_make_label(s_disp.card_pose, "", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
        lv_obj_set_pos(s_disp.lbl_pose_desc, 12, 54);
        lv_obj_set_width(s_disp.lbl_pose_desc, desc_w);
        lv_label_set_long_mode(s_disp.lbl_pose_desc, LV_LABEL_LONG_WRAP);

        lv_obj_t *pose_go = zvp_ui_make_label(s_disp.card_pose,
                                              ZVP_TR("设置与图库 >", "Settings & Grid >", "Cài đặt & Kho >", "設定・一覧 >", "ตั้งค่าและคลัง >", "Atur & Galeri >", "設定與相簿 >"),
                                              &zvp_font_zh18, ZVP_COLOR_TEXT_DIS);
        lv_obj_set_pos(pose_go, 12, top_h - 34);
        s_disp.top_cards[s_disp.top_cnt++] = s_disp.card_pose;
        top_col++;
    }
#endif

    /* 下排动态快捷开关卡 */
    const int32_t bot_w = (bot_total == 3) ? 196 : ((bot_total == 2) ? 299 : 608);
    const int32_t bot_y = (top_total > 0) ? 202 : 10;
    const int32_t bot_h = (top_total > 0) ? 158 : 350;
    int bot_col = 0;
    (void)bot_w;
    (void)bot_y;
    (void)bot_h;
    (void)bot_col;

#if ZVP_FEAT_COLOR_CAL
    {
        int32_t cx = 16 + bot_col * (bot_w + 10);
        s_disp.card_monitor = lv_button_create(s_disp.bento_box);
        lv_obj_set_pos(s_disp.card_monitor, cx, bot_y);
        lv_obj_set_size(s_disp.card_monitor, bot_w, bot_h);
        zvp_ui_style_m1_card(s_disp.card_monitor, false);
        lv_obj_add_event_cb(s_disp.card_monitor, on_card_monitor_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lt_mon = zvp_ui_make_label(s_disp.card_monitor,
                                             ZVP_TR("监看还原", "Monitor LUT", "LUT Xem", "モニタLUT", "LUT จอ", "LUT Monitor", "監看還原"),
                                             &zvp_font_zh20, ZVP_COLOR_WHITE);
        lv_obj_set_pos(lt_mon, 14, 16);
        s_disp.badge_monitor = zvp_ui_make_m1_badge(s_disp.card_monitor, &s_disp.lbl_monitor_badge);
        lv_obj_set_pos(s_disp.badge_monitor, 14, 56);
        lv_obj_t *mon_sub = zvp_ui_make_label(s_disp.card_monitor,
                                              ZVP_TR("点击选择模式", "Tap to choose mode", "Chạm để chọn", "タップでモード選択", "แตะเพื่อเลือกโหมด", "Ketuk pilih mode", "點選選擇模式"),
                                              &zvp_font_zh18, ZVP_COLOR_TEXT_DIS);
        lv_obj_set_pos(mon_sub, 14, bot_h - 40);
        s_disp.bot_cards[s_disp.bot_cnt++] = s_disp.card_monitor;
        bot_col++;
    }
#endif

#if ZVP_FEAT_PALETTE
    {
        int32_t cx = 16 + bot_col * (bot_w + 10);
        s_disp.card_palette = lv_button_create(s_disp.bento_box);
        lv_obj_set_pos(s_disp.card_palette, cx, bot_y);
        lv_obj_set_size(s_disp.card_palette, bot_w, bot_h);
        zvp_ui_style_m1_card(s_disp.card_palette, false);
        lv_obj_add_event_cb(s_disp.card_palette, on_card_palette_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lt_pal = zvp_ui_make_label(s_disp.card_palette,
                                             ZVP_TR("调色盘浮窗", "Color Pad", "Bảng màu", "カラーパッド", "พาเลตต์สี", "Palet Warna", "調色盤浮窗"),
                                             &zvp_font_zh20, ZVP_COLOR_WHITE);
        lv_obj_set_pos(lt_pal, 14, 16);
        s_disp.badge_palette = zvp_ui_make_m1_badge(s_disp.card_palette, &s_disp.lbl_palette_badge);
        lv_obj_set_pos(s_disp.badge_palette, 14, 56);
        lv_obj_t *pal_sub = zvp_ui_make_label(s_disp.card_palette,
                                              ZVP_TR("支持 Fn 长按呼出", "Hold Fn in shooting", "Giữ Fn để mở", "撮影中にFn長押し", "กด Fn ค้างขณะถ่าย", "Tahan Fn saat motret", "支援 Fn 長按撥出"),
                                              &zvp_font_zh18, ZVP_COLOR_TEXT_DIS);
        lv_obj_set_pos(pal_sub, 14, bot_h - 40);
        s_disp.bot_cards[s_disp.bot_cnt++] = s_disp.card_palette;
        bot_col++;
    }
#endif

#if ZVP_FEAT_PB_FOCUS
    {
        int32_t cx = 16 + bot_col * (bot_w + 10);
        s_disp.card_pbfocus = lv_button_create(s_disp.bento_box);
        lv_obj_set_pos(s_disp.card_pbfocus, cx, bot_y);
        lv_obj_set_size(s_disp.card_pbfocus, bot_w, bot_h);
        zvp_ui_style_m1_card(s_disp.card_pbfocus, false);
        lv_obj_add_event_cb(s_disp.card_pbfocus, on_card_pbfocus_clicked, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lt_pbf = zvp_ui_make_label(s_disp.card_pbfocus,
                                             ZVP_TR("回放对焦框", "PB Focus Box", "Khung AF", "再生AF枠", "กรอบ AF", "Kotak AF PB", "重播對焦框"),
                                             &zvp_font_zh20, ZVP_COLOR_WHITE);
        lv_obj_set_pos(lt_pbf, 14, 16);
        s_disp.badge_pbfocus = zvp_ui_make_m1_badge(s_disp.card_pbfocus, &s_disp.lbl_pbfocus_badge);
        lv_obj_set_pos(s_disp.badge_pbfocus, 14, 56);
        lv_obj_t *pbf_sub = zvp_ui_make_label(s_disp.card_pbfocus,
                                              ZVP_TR("回放标记合焦点", "Mark focus point", "Hiện điểm nét", "再生時に合焦点を表示", "แสดงจุดโฟกัสตอนดูภาพ", "Tandai titik fokus", "重播標記合焦點"),
                                              &zvp_font_zh18, ZVP_COLOR_TEXT_DIS);
        lv_obj_set_pos(pbf_sub, 14, bot_h - 40);
        s_disp.bot_cards[s_disp.bot_cnt++] = s_disp.card_pbfocus;
        bot_col++;
    }
#endif

#if ZVP_FEAT_COLOR_CAL
    /* 监看还原模式选择器（4 列 × 3 行网格，覆盖 Bento 首页；11 项 = 10 模式 + 伪色开关） */
    s_disp.mon_picker = lv_obj_create(page);
    lv_obj_set_pos(s_disp.mon_picker, 0, 0);
    lv_obj_set_size(s_disp.mon_picker, ZVP_SCREEN_WIDTH, ZVP_SCREEN_HEIGHT);
    lv_obj_set_style_bg_color(s_disp.mon_picker, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_disp.mon_picker, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_disp.mon_picker, 0, 0);
    lv_obj_set_style_radius(s_disp.mon_picker, 0, 0);
    lv_obj_set_style_pad_all(s_disp.mon_picker, 0, 0);
    lv_obj_clear_flag(s_disp.mon_picker, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_disp.mon_picker, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *mon_title = zvp_ui_make_label(s_disp.mon_picker,
                                            ZVP_TR("监看还原模式", "Monitor LUT Mode", "Chế độ LUT xem", "モニタLUTモード", "โหมด LUT จอ", "Mode LUT Monitor", "監看還原模式"),
                                            &zvp_font_zh24, ZVP_COLOR_WHITE);
    lv_obj_set_pos(mon_title, 20, 14);

    s_disp.btn_mon_picker_back = lv_button_create(s_disp.mon_picker);
    lv_obj_set_pos(s_disp.btn_mon_picker_back, 520, 10);
    lv_obj_set_size(s_disp.btn_mon_picker_back, 100, 44);
    zvp_ui_style_m1_mini_btn(s_disp.btn_mon_picker_back, ZVP_UI_TONE_NEUTRAL);
    lv_obj_add_event_cb(s_disp.btn_mon_picker_back, on_mon_picker_back_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_mon_back = zvp_ui_make_label(s_disp.btn_mon_picker_back,
                                               ZVP_TR("返回", "Back", "Lùi", "戻る", "กลับ", "Kembali", "返回"),
                                               &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_center(lbl_mon_back);

    const int mon_cols = 4;
    const int32_t mon_btn_w = 146;
    const int32_t mon_btn_h = 96;
    const int32_t mon_gap_x = 8;
    const int32_t mon_gap_y = 12;
    const int32_t mon_start_x = 16;
    const int32_t mon_start_y = 84;
    for (int i = 0; i < ZVP_MON_PICKER_ITEMS; ++i) {
        int col = i % mon_cols;
        int row = i / mon_cols;
        lv_obj_t *b = lv_button_create(s_disp.mon_picker);
        lv_obj_set_pos(b, mon_start_x + col * (mon_btn_w + mon_gap_x),
                       mon_start_y + row * (mon_btn_h + mon_gap_y));
        lv_obj_set_size(b, mon_btn_w, mon_btn_h);
        zvp_ui_style_m1_mini_btn(b, ZVP_UI_TONE_NEUTRAL);
        lv_obj_add_event_cb(b, on_mon_picker_item_clicked, LV_EVENT_CLICKED,
                            (void *)(uintptr_t)i);
        const char *txt = (i == ZVP_MON_PICKER_FC_IDX)
                              ? ZVP_TR("伪色", "False Color", "Màu giả", "偽色", "สีหลอก", "False Color", "偽色")
                              : zvp_cal_monitor_label((uint8_t)i, true);
        lv_obj_t *lbl = zvp_ui_make_label(b, txt,
                                          &zvp_font_zh18, ZVP_COLOR_WHITE);
        lv_obj_set_width(lbl, mon_btn_w - 10);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(lbl);
        s_disp.mon_picker_btns[i] = b;
        s_disp.mon_picker_lbls[i] = lbl;
    }
#endif

#if ZVP_FEAT_POSE_GUIDE
    zvp_ui_pose_subpage_build(ui, page, display_exit_workbench);
#endif
}

static void display_build_layers(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    (void)scr;
#if ZVP_FEAT_POSE_GUIDE
    /* 0. 姿势引导底层叠加层 + 主拍摄界面上下双浮窗栏 */
    zvp_ui_pose_overlay_build(ui, scr);
#endif
#if ZVP_FEAT_ASPECT
    /* 1. 纵横比遮罩底层 + 透明工作台 */
    zvp_ui_aspect_workbench_build(ui, scr, display_exit_workbench);
#endif

#if ZVP_FEAT_COLOR_CAL
    /* 2. 屏幕校色 B1 透明工作台顶栏 (0, 0, 640x56, opa=68) */
    s_disp.wb_topbar = lv_obj_create(scr);
    lv_obj_set_pos(s_disp.wb_topbar, 0, 0);
    lv_obj_set_size(s_disp.wb_topbar, ZVP_SCREEN_WIDTH, 56);
    lv_obj_set_style_bg_color(s_disp.wb_topbar, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_disp.wb_topbar, ZVP_UI_OPA_B1_LIGHT, 0);
    lv_obj_set_style_border_width(s_disp.wb_topbar, 0, 0);
    lv_obj_set_style_radius(s_disp.wb_topbar, 0, 0);
    lv_obj_set_style_pad_all(s_disp.wb_topbar, 0, 0);
    lv_obj_clear_flag(s_disp.wb_topbar, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl_wb_back = NULL;
    s_disp.btn_wb_back = make_b1_top_slot(s_disp.wb_topbar, 0, 116,
                                          ZVP_TR("< 校色", "< Cal", "< Cân", "< 調整", "< สีจอ", "< Kal", "< 校色"),
                                          on_wb_back_clicked, &lbl_wb_back);
    if (lbl_wb_back) {
        lv_obj_align(lbl_wb_back, LV_ALIGN_CENTER, 4, 0);
    }
    (void)zvp_ui_make_divider(s_disp.wb_topbar, 116, 8, 1, 40, ZVP_UI_OPA_B1_DIVIDER);

    s_disp.btn_wb_enable = make_b1_top_slot(s_disp.wb_topbar, 117, 82,
                                            ZVP_TR("关", "OFF", "Tắt", "切", "ปิด", "OFF", "關"),
                                            on_wb_enable_clicked, &s_disp.lbl_wb_enable);
    (void)zvp_ui_make_divider(s_disp.wb_topbar, 199, 8, 1, 40, ZVP_UI_OPA_B1_DIVIDER);

    s_disp.btn_wb_bright = make_b1_top_slot(s_disp.wb_topbar, 200, 146,
                                            ZVP_TR("档:标准0 ▼", "Br:0 ▼", "0 ▼", "明るさ:0 ▼", "สว่าง:0 ▼", "Kr:0 ▼", "檔:標準0 ▼"),
                                            on_wb_bright_toggle_clicked, &s_disp.lbl_wb_bright);
    (void)zvp_ui_make_divider(s_disp.wb_topbar, 346, 8, 1, 40, ZVP_UI_OPA_B1_DIVIDER);

    s_disp.btn_wb_preset = make_b1_top_slot(s_disp.wb_topbar, 347, 148,
                                            ZVP_TR("预设:自定义 ▼", "Custom ▼", "Mẫu ▼", "カスタム ▼", "กำหนดเอง ▼", "Kustom ▼", "預設:自訂 ▼"),
                                            on_wb_preset_toggle_clicked, &s_disp.lbl_wb_preset);
    (void)zvp_ui_make_divider(s_disp.wb_topbar, 495, 8, 1, 40, ZVP_UI_OPA_B1_DIVIDER);

    s_disp.btn_wb_cmp = make_b1_top_slot(s_disp.wb_topbar, 496, 144,
                                         ZVP_TR("按住对比原色", "Hold Orig", "Giữ xem gốc", "長押し比較", "กดค้างเทียบ", "Tahan Asli", "按住對比原色"),
                                         NULL, &s_disp.lbl_wb_cmp);
    if (s_disp.lbl_wb_cmp) {
        lv_obj_align(s_disp.lbl_wb_cmp, LV_ALIGN_CENTER, -4, 0);
    }
    lv_obj_add_event_cb(s_disp.btn_wb_cmp, on_wb_cmp_event, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_disp.btn_wb_cmp, on_wb_cmp_event, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_disp.btn_wb_cmp, on_wb_cmp_event, LV_EVENT_PRESS_LOST, NULL);

    (void)zvp_ui_make_divider(s_disp.wb_topbar, 0, 55, ZVP_SCREEN_WIDTH, 1, ZVP_UI_OPA_B1_DIVIDER);
    lv_obj_add_flag(s_disp.wb_topbar, LV_OBJ_FLAG_HIDDEN);

    /* 透明点击背景（抽屉打开时点下方实时画面直接收起抽屉） */
    s_disp.drawer_backdrop = lv_obj_create(scr);
    lv_obj_set_pos(s_disp.drawer_backdrop, 0, 108);
    lv_obj_set_size(s_disp.drawer_backdrop, ZVP_SCREEN_WIDTH, 230);
    lv_obj_set_style_bg_opa(s_disp.drawer_backdrop, 0, 0);
    lv_obj_set_style_border_width(s_disp.drawer_backdrop, 0, 0);
    lv_obj_set_style_pad_all(s_disp.drawer_backdrop, 0, 0);
    lv_obj_clear_flag(s_disp.drawer_backdrop, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_disp.drawer_backdrop, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_disp.drawer_backdrop, on_wb_backdrop_clicked, LV_EVENT_CLICKED, NULL);

    /* 3. 亮度 6 档横向抽屉 (0, 56, 640x52, opa=119，含已校色琥珀点) */
    s_disp.drawer_bright = lv_obj_create(scr);
    lv_obj_set_pos(s_disp.drawer_bright, 0, 56);
    lv_obj_set_size(s_disp.drawer_bright, ZVP_SCREEN_WIDTH, 52);
    lv_obj_set_style_bg_color(s_disp.drawer_bright, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_disp.drawer_bright, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_disp.drawer_bright, 0, 0);
    lv_obj_set_style_radius(s_disp.drawer_bright, 0, 0);
    lv_obj_set_style_pad_all(s_disp.drawer_bright, 0, 0);
    lv_obj_clear_flag(s_disp.drawer_bright, LV_OBJ_FLAG_SCROLLABLE);
    static const char *const k_br_labels[ZVP_CAL_BRIGHT_COUNT] = {
        "-2", "-1", ZVP_TR("标准0", "Std 0", "Chuan 0", "標準 0", "ปกติ 0", "Std 0", "標準0"), "+1", "+2", ZVP_TR("晴天", "Sunny", "Nang", "屋外晴天", "แดดจ้า", "Cerah", "晴天")
    };
    build_drawer_row(s_disp.drawer_bright, ZVP_CAL_BRIGHT_COUNT, k_br_labels,
                     on_wb_bright_item_clicked,
                     s_disp.bright_btns, s_disp.bright_lbls,
                     s_disp.bright_inds, s_disp.bright_dots);
    lv_obj_add_flag(s_disp.drawer_bright, LV_OBJ_FLAG_HIDDEN);

    /* 4. 预设 6 套横向抽屉 (0, 56, 640x52, opa=119) */
    s_disp.drawer_preset = lv_obj_create(scr);
    lv_obj_set_pos(s_disp.drawer_preset, 0, 56);
    lv_obj_set_size(s_disp.drawer_preset, ZVP_SCREEN_WIDTH, 52);
    lv_obj_set_style_bg_color(s_disp.drawer_preset, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_disp.drawer_preset, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_disp.drawer_preset, 0, 0);
    lv_obj_set_style_radius(s_disp.drawer_preset, 0, 0);
    lv_obj_set_style_pad_all(s_disp.drawer_preset, 0, 0);
    lv_obj_clear_flag(s_disp.drawer_preset, LV_OBJ_FLAG_SCROLLABLE);
    const char *pr_labels[ZVP_CAL_PRESET_COUNT];
    for (uint8_t i = 0u; i < ZVP_CAL_PRESET_COUNT; ++i) {
        const zvp_cal_preset_info_t *pi = zvp_cal_get_preset(i);
        pr_labels[i] = pi ? pi->short_name : "Custom";
    }
    build_drawer_row(s_disp.drawer_preset, ZVP_CAL_PRESET_COUNT, pr_labels,
                     on_wb_preset_item_clicked,
                     s_disp.preset_btns, s_disp.preset_lbls,
                     s_disp.preset_inds, NULL);
    lv_obj_add_flag(s_disp.drawer_preset, LV_OBJ_FLAG_HIDDEN);

    /* 5. 横向刻度条 (0, 338, 640x40, opa=119) */
    s_disp.ruler_bar = lv_obj_create(scr);
    lv_obj_set_pos(s_disp.ruler_bar, 0, 338);
    lv_obj_set_size(s_disp.ruler_bar, ZVP_SCREEN_WIDTH, 40);
    lv_obj_set_style_bg_color(s_disp.ruler_bar, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_disp.ruler_bar, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_disp.ruler_bar, 0, 0);
    lv_obj_set_style_radius(s_disp.ruler_bar, 0, 0);
    lv_obj_set_style_pad_all(s_disp.ruler_bar, 0, 0);
    lv_obj_clear_flag(s_disp.ruler_bar, LV_OBJ_FLAG_SCROLLABLE);

    (void)zvp_ui_make_divider(s_disp.ruler_bar, 0, 0, ZVP_SCREEN_WIDTH, 1, ZVP_UI_OPA_B1_DIVIDER);
    (void)zvp_ui_make_divider(s_disp.ruler_bar, 0, 39, ZVP_SCREEN_WIDTH, 1, ZVP_UI_OPA_B1_DIVIDER);

    s_disp.btn_single_zero = lv_button_create(s_disp.ruler_bar);
    lv_obj_set_pos(s_disp.btn_single_zero, 0, 1);
    lv_obj_set_size(s_disp.btn_single_zero, 164, 38);
    zvp_ui_style_frameless_item(s_disp.btn_single_zero);
    lv_obj_add_event_cb(s_disp.btn_single_zero, on_wb_single_zero_clicked, LV_EVENT_CLICKED, NULL);
    s_disp.lbl_ruler_name = zvp_ui_make_label(s_disp.btn_single_zero, ZVP_TR("色温", "Temp", "Nhiệt", "色温度", "อุณหภูมิ", "Suhu", "色溫"),
                                              &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_obj_set_pos(s_disp.lbl_ruler_name, 12, 8);
    s_disp.lbl_ruler_val = zvp_ui_make_label(s_disp.btn_single_zero, "0",
                                             &zvp_font_zh20, ZVP_COLOR_FOCUS_AMBER);
    lv_obj_set_pos(s_disp.lbl_ruler_val, 88, 8);
    lv_obj_set_width(s_disp.lbl_ruler_val, 64);
    lv_obj_set_style_text_align(s_disp.lbl_ruler_val, LV_TEXT_ALIGN_RIGHT, 0);

    (void)zvp_ui_make_divider(s_disp.ruler_bar, 164, 6, 1, 28, ZVP_UI_OPA_B1_DIVIDER);

    zvp_ui_ruler_init(&s_disp.ruler, s_disp.ruler_bar, 165, 1, 336, 38, 9,
                      on_cal_ruler_step, on_cal_ruler_peek, NULL);

    (void)zvp_ui_make_divider(s_disp.ruler_bar, 501, 6, 1, 28, ZVP_UI_OPA_B1_DIVIDER);

    s_disp.btn_reset_bright = lv_button_create(s_disp.ruler_bar);
    lv_obj_set_pos(s_disp.btn_reset_bright, 502, 1);
    lv_obj_set_size(s_disp.btn_reset_bright, 126, 38);
    zvp_ui_style_frameless_item(s_disp.btn_reset_bright);
    lv_obj_set_flex_flow(s_disp.btn_reset_bright, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_disp.btn_reset_bright, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_disp.btn_reset_bright, 6, 0);
    lv_obj_add_event_cb(s_disp.btn_reset_bright, on_wb_reset_bright_clicked, LV_EVENT_CLICKED, NULL);
    s_disp.lbl_reset_bright_ico = zvp_ui_make_label(s_disp.btn_reset_bright, "\xee\x80\x87",
                                                    &zvp_font_lut_icons, ZVP_COLOR_TEXT_SUB_B1);
    s_disp.lbl_reset_bright_txt = zvp_ui_make_label(s_disp.btn_reset_bright,
                                                    ZVP_TR("重置本档", "Reset", "Đặt lại", "リセット", "รีเซ็ต", "Reset", "重置本檔"),
                                                    &zvp_font_zh18, ZVP_COLOR_TEXT_SUB_B1);
    lv_obj_add_flag(s_disp.ruler_bar, LV_OBJ_FLAG_HIDDEN);

    /* 6. 最底部 8 参数栏 (0, 378, 640x50, opa=119) */
    s_disp.param_dock = lv_obj_create(scr);
    lv_obj_set_pos(s_disp.param_dock, 0, 378);
    lv_obj_set_size(s_disp.param_dock, ZVP_SCREEN_WIDTH, 50);
    lv_obj_set_style_bg_color(s_disp.param_dock, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_disp.param_dock, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_disp.param_dock, 0, 0);
    lv_obj_set_style_radius(s_disp.param_dock, 0, 0);
    lv_obj_set_style_pad_all(s_disp.param_dock, 0, 0);
    lv_obj_clear_flag(s_disp.param_dock, LV_OBJ_FLAG_SCROLLABLE);

    static const char *const k_cal_short[ZVP_CAL_PARAM_COUNT] = {
        ZVP_TR("色温", "Temp", "Nhiệt", "色温度", "อุณหภูมิ", "Suhu", "色溫"),
        ZVP_TR("色调", "Tint", "Sắc", "色合い", "ทิ้นต์", "Tint", "色調"),
        ZVP_TR("饱和", "Sat", "BH", "彩度", "สี", "Sat", "飽和"),
        ZVP_TR("对比", "Con", "TP", "コントラスト", "คอน", "Kon", "對比"),
        ZVP_TR("伽马", "Gam", "Gam", "ガンマ", "แกมมา", "Gam", "伽馬"),
        ZVP_TR("红", "R", "R", "R", "R", "R", "紅"),
        ZVP_TR("绿", "G", "G", "G", "G", "G", "綠"),
        ZVP_TR("蓝", "B", "B", "B", "B", "B", "藍"),
    };

    for (uint32_t i = 0u; i < ZVP_CAL_PARAM_COUNT; ++i) {
        lv_obj_t *b = lv_button_create(s_disp.param_dock);
        lv_obj_set_pos(b, (int32_t)i * 80, 0);
        lv_obj_set_size(b, 80, 50);
        zvp_ui_style_frameless_item(b);
        lv_obj_add_event_cb(b, on_wb_param_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *ln = zvp_ui_make_label(b, k_cal_short[i], &zvp_font_zh18, ZVP_COLOR_TEXT_SUB_B1);
        lv_obj_set_pos(ln, 2, 4);
        lv_obj_set_width(ln, 76);
        lv_obj_set_style_text_align(ln, LV_TEXT_ALIGN_CENTER, 0);

        lv_obj_t *lv = zvp_ui_make_label(b, "0", &zvp_font_zh18, ZVP_COLOR_WHITE);
        lv_obj_set_pos(lv, 2, 25);
        lv_obj_set_width(lv, 76);
        lv_obj_set_style_text_align(lv, LV_TEXT_ALIGN_CENTER, 0);

        lv_obj_t *dot = lv_obj_create(b);
        lv_obj_set_pos(dot, 71, 5);
        lv_obj_set_size(dot, 4, 4);
        lv_obj_set_style_bg_color(dot, ZVP_COLOR_FOCUS_AMBER, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *ind = lv_obj_create(b);
        lv_obj_set_pos(ind, 8, 48);
        lv_obj_set_size(ind, 64, 2);
        lv_obj_set_style_bg_color(ind, ZVP_COLOR_FOCUS_AMBER, 0);
        lv_obj_set_style_bg_opa(ind, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(ind, 0, 0);
        lv_obj_clear_flag(ind, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(ind, LV_OBJ_FLAG_HIDDEN);

        s_disp.param_btns[i] = b;
        s_disp.param_names[i] = ln;
        s_disp.param_vals[i] = lv;
        s_disp.param_dots[i] = dot;
        s_disp.param_inds[i] = ind;
    }
    lv_obj_add_flag(s_disp.param_dock, LV_OBJ_FLAG_HIDDEN);
#endif /* ZVP_FEAT_COLOR_CAL */
}

static void display_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    if (!rt || !s_disp.bento_box) return;
    (void)ui;

#if ZVP_FEAT_COLOR_CAL
    /* 1. 统计当前亮度档位已调项数 */
    int nz_cnt = 0;
    for (uint32_t i = 0u; i < ZVP_CAL_PARAM_COUNT; ++i) {
        if (rt->color_cal.params.vals[i] != 0) nz_cnt++;
    }
    const zvp_cal_preset_info_t *pi = zvp_cal_get_preset(rt->color_cal.preset_idx);
    const char *p_name = pi ? pi->short_name : ZVP_TR("自定义", "Custom", "Tùy", "カスタム", "กำหนดเอง", "Kustom", "自訂");
    const char *b_name = zvp_cal_bright_label(rt->color_cal.active_bright, true);
#endif

    /* Bento 首页卡片刷新（仅在 BENTO 页可见时更新，避免工作台拖拽无谓 snprintf） */
    if (s_disp.mode == ZVP_DISP_MODE_BENTO) {
#if ZVP_FEAT_COLOR_CAL
        char cal_desc[96];
        snprintf(cal_desc, sizeof(cal_desc),
                 ZVP_TR("档位: %s · %s\n微调 %d/8 项",
                        "Br:%s · %s\n%d/8 tuned",
                        "Sáng:%s · %s\n%d/8 mục",
                        "明るさ:%s · %s\n調整 %d/8 項目",
                        "สว่าง:%s · %s\nปรับ %d/8 ค่า", "Kr:%s · %s\n%d/8 diatur", "檔位: %s · %s\n微調 %d/8 項"),
                 b_name, p_name, nz_cnt);
        zvp_ui_set_label_if_changed(s_disp.lbl_cal_desc, cal_desc);
        zvp_ui_set_m1_card_active(s_disp.card_cal, rt->color_cal.enabled);
        zvp_ui_set_mini_btn_tone(s_disp.btn_cal_badge,
                                 rt->color_cal.enabled ? ZVP_UI_TONE_GREEN : ZVP_UI_TONE_NEUTRAL);
        zvp_ui_set_label_if_changed(s_disp.lbl_cal_badge,
                                    rt->color_cal.enabled ? ZVP_TR("开启", "ON", "Bật", "入", "เปิด", "ON", "開啟")
                                                          : ZVP_TR("关闭", "OFF", "Tắt", "切", "ปิด", "OFF", "關閉"));
#endif

#if ZVP_FEAT_ASPECT
        char asp_sum[96];
        bool asp_act = false;
        zvp_ui_aspect_format_summary(rt, asp_sum, sizeof(asp_sum), &asp_act);
        zvp_ui_set_label_if_changed(s_disp.lbl_aspect_desc, asp_sum);
        zvp_ui_set_m1_card_active(s_disp.card_aspect, asp_act);
        zvp_ui_set_mini_btn_tone(s_disp.btn_aspect_badge,
                                 asp_act ? ZVP_UI_TONE_AMBER : ZVP_UI_TONE_NEUTRAL);
        zvp_ui_set_label_if_changed(s_disp.lbl_aspect_badge,
                                    asp_act ? ZVP_TR("开启", "ON", "Bật", "入", "เปิด", "ON", "開啟")
                                            : ZVP_TR("关闭", "OFF", "Tắt", "切", "ปิด", "OFF", "關閉"));
#endif

#if ZVP_FEAT_POSE_GUIDE
        char pose_sum[96];
        bool pose_act = false;
        zvp_ui_pose_format_summary(rt, pose_sum, sizeof(pose_sum), &pose_act);
        zvp_ui_set_label_if_changed(s_disp.lbl_pose_desc, pose_sum);
        zvp_ui_set_m1_card_active(s_disp.card_pose, pose_act);
        zvp_ui_set_mini_btn_tone(s_disp.btn_pose_badge,
                                 pose_act ? ZVP_UI_TONE_GREEN : ZVP_UI_TONE_NEUTRAL);
        zvp_ui_set_label_if_changed(s_disp.lbl_pose_badge,
                                    pose_act ? ZVP_TR("开启", "ON", "Bật", "入", "เปิด", "ON", "開啟")
                                             : ZVP_TR("关闭", "OFF", "Tắt", "切", "ปิด", "OFF", "關閉"));
#endif

#if ZVP_FEAT_COLOR_CAL
        bool mon_on = rt->color_cal.false_color ||
                      (rt->color_cal.monitor_lut > ZVP_CAL_MON_OFF &&
                       rt->color_cal.monitor_lut < ZVP_CAL_MON_COUNT);
        zvp_ui_set_m1_card_active(s_disp.card_monitor, mon_on);
        if (rt->color_cal.false_color) {
            zvp_ui_set_m1_badge(s_disp.badge_monitor, s_disp.lbl_monitor_badge,
                                ZVP_TR("伪色", "False Color", "Màu giả", "偽色", "สีหลอก", "False Color", "偽色"),
                                ZVP_UI_TONE_AMBER);
        } else {
            zvp_ui_set_m1_badge(s_disp.badge_monitor, s_disp.lbl_monitor_badge,
                                zvp_cal_monitor_label(rt->color_cal.monitor_lut, false),
                                mon_on ? ZVP_UI_TONE_AMBER : ZVP_UI_TONE_NEUTRAL);
        }
#endif

#if ZVP_FEAT_PALETTE
        zvp_ui_set_m1_card_active(s_disp.card_palette, rt->palette.enabled);
        zvp_ui_set_m1_badge(s_disp.badge_palette, s_disp.lbl_palette_badge,
                            rt->palette.enabled ? ZVP_TR("已开启", "ON", "Bật", "有効", "เปิด", "ON", "已開啟")
                                                : ZVP_TR("已关闭", "OFF", "Tắt", "無効", "ปิด", "OFF", "已關閉"),
                            rt->palette.enabled ? ZVP_UI_TONE_GREEN : ZVP_UI_TONE_NEUTRAL);
#endif

#if ZVP_FEAT_PB_FOCUS
        zvp_ui_set_m1_card_active(s_disp.card_pbfocus, rt->pb_focus_enabled);
        zvp_ui_set_m1_badge(s_disp.badge_pbfocus, s_disp.lbl_pbfocus_badge,
                            rt->pb_focus_enabled ? ZVP_TR("已开启", "ON", "Bật", "有効", "เปิด", "ON", "已開啟")
                                                 : ZVP_TR("已关闭", "OFF", "Tắt", "無効", "ปิด", "OFF", "已關閉"),
                            rt->pb_focus_enabled ? ZVP_UI_TONE_GREEN : ZVP_UI_TONE_NEUTRAL);
#endif
    }

#if ZVP_FEAT_COLOR_CAL
    /* 2. 屏幕校色工作台刷新（仅在 CAL_LIVE 态更新，且全部走差量设值） */
    if (s_disp.wb_topbar && s_disp.mode == ZVP_DISP_MODE_CAL_LIVE) {
        zvp_ui_set_label_if_changed(s_disp.lbl_wb_enable,
                                    rt->color_cal.enabled ? ZVP_TR("开", "ON", "Bật", "入", "เปิด", "ON", "開")
                                                          : ZVP_TR("关", "OFF", "Tắt", "切", "ปิด", "OFF", "關"));
        zvp_ui_set_text_color_if_changed(s_disp.lbl_wb_enable,
                                         rt->color_cal.enabled ? ZVP_COLOR_EDIT_GREEN : ZVP_COLOR_TEXT_SUB_B1);

        char br_buf[40], pr_buf[40];
        snprintf(br_buf, sizeof(br_buf), ZVP_TR("档:%s ▼", "Br:%s ▼", "%s ▼", "明:%s ▼", "สว่าง:%s ▼", "Kr:%s ▼", "檔:%s ▼"), b_name);
        snprintf(pr_buf, sizeof(pr_buf), ZVP_TR("预设:%s ▼", "%s ▼", "%s ▼", "%s ▼", "%s ▼", "%s ▼", "預設:%s ▼"), p_name);
        zvp_ui_set_label_if_changed(s_disp.lbl_wb_bright, br_buf);
        zvp_ui_set_label_if_changed(s_disp.lbl_wb_preset, pr_buf);
        zvp_ui_set_bg_opa_if_changed(s_disp.btn_wb_bright,
                                     (s_disp.open_drawer == 1u) ? ZVP_UI_OPA_B1_ACT_TINT : 0);
        zvp_ui_set_bg_opa_if_changed(s_disp.btn_wb_preset,
                                     (s_disp.open_drawer == 2u) ? ZVP_UI_OPA_B1_ACT_TINT : 0);

        bool cmp_on = rt->color_cal.compare_original;
        zvp_ui_set_label_if_changed(s_disp.lbl_wb_cmp,
                                    cmp_on ? ZVP_TR("原色对比中", "Comparing", "Đang so", "純正比較中", "กำลังเทียบ", "Bandingkan", "原色對比中")
                                           : ZVP_TR("按住对比原色", "Hold Orig", "Giữ xem gốc", "長押し比較", "กดค้างเทียบ", "Tahan Asli", "按住對比原色"));
        zvp_ui_set_bg_opa_if_changed(s_disp.btn_wb_cmp, cmp_on ? ZVP_UI_OPA_B1_ACT_TINT : 0);
        zvp_ui_set_text_color_if_changed(s_disp.lbl_wb_cmp,
                                         cmp_on ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_WHITE);

        for (uint8_t i = 0u; i < ZVP_CAL_BRIGHT_COUNT; ++i) {
            bool act = (rt->color_cal.active_bright == i);
            zvp_ui_set_bg_opa_if_changed(s_disp.bright_btns[i], act ? ZVP_UI_OPA_B1_ACT_TINT : 0);
            zvp_ui_set_text_color_if_changed(s_disp.bright_lbls[i],
                                             act ? ZVP_COLOR_WHITE : ZVP_COLOR_TEXT_SUB_B1);
            zvp_ui_set_hidden_if_changed(s_disp.bright_inds[i], !act);

            bool has_nz = false;
            for (uint32_t k = 0u; k < ZVP_CAL_PARAM_COUNT; ++k) {
                if (rt->color_cal.profiles[i].params.vals[k] != 0) {
                    has_nz = true;
                    break;
                }
            }
            zvp_ui_set_hidden_if_changed(s_disp.bright_dots[i], !has_nz);
        }

        for (uint8_t i = 0u; i < ZVP_CAL_PRESET_COUNT; ++i) {
            bool act = (rt->color_cal.preset_idx == i);
            zvp_ui_set_bg_opa_if_changed(s_disp.preset_btns[i], act ? ZVP_UI_OPA_B1_ACT_TINT : 0);
            zvp_ui_set_text_color_if_changed(s_disp.preset_lbls[i],
                                             act ? ZVP_COLOR_WHITE : ZVP_COLOR_TEXT_SUB_B1);
            zvp_ui_set_hidden_if_changed(s_disp.preset_inds[i], !act);
        }

        static const char *const k_cal_long[ZVP_CAL_PARAM_COUNT] = {
            ZVP_TR("色温", "Temp", "Nhiệt", "色温度", "อุณหภูมิ", "Suhu", "色溫"),
            ZVP_TR("色调", "Tint", "Sắc", "色合い", "ทิ้นต์", "Tint", "色調"),
            ZVP_TR("饱和", "Sat", "BH", "彩度", "สี", "Sat", "飽和"),
            ZVP_TR("对比", "Con", "TP", "コントラスト", "คอน", "Kon", "對比"),
            ZVP_TR("伽马", "Gam", "Gam", "ガンマ", "แกมมา", "Gam", "伽馬"),
            ZVP_TR("红增益", "Red", "Đỏ", "赤ゲイン", "แดง", "Merah", "紅增益"),
            ZVP_TR("绿增益", "Green", "Lục", "緑ゲイン", "เขียว", "Hijau", "綠增益"),
            ZVP_TR("蓝增益", "Blue", "Lam", "青ゲイン", "น้ำเงิน", "Biru", "藍增益"),
        };
        uint32_t sel_p = ((uint32_t)s_disp.sel_param < ZVP_CAL_PARAM_COUNT)
                             ? (uint32_t)s_disp.sel_param
                             : 0u;
        int32_t cur_val = (int32_t)rt->color_cal.params.vals[sel_p];
        char vbuf[16];
        snprintf(vbuf, sizeof(vbuf), "%s%d", (cur_val > 0) ? "+" : "", (int)cur_val);
        zvp_ui_set_label_if_changed(s_disp.lbl_ruler_name, k_cal_long[sel_p]);
        zvp_ui_set_label_if_changed(s_disp.lbl_ruler_val, vbuf);
        zvp_ui_ruler_update(&s_disp.ruler, cur_val, 0, ZVP_CAL_PARAM_MIN, ZVP_CAL_PARAM_MAX);

        lv_color_t r_col = (nz_cnt > 0) ? ZVP_COLOR_WHITE : ZVP_COLOR_TEXT_DIS;
        zvp_ui_set_text_color_if_changed(s_disp.lbl_reset_bright_ico, r_col);
        zvp_ui_set_text_color_if_changed(s_disp.lbl_reset_bright_txt, r_col);

        for (uint32_t i = 0u; i < ZVP_CAL_PARAM_COUNT; ++i) {
            int32_t v = (int32_t)rt->color_cal.params.vals[i];
            char pv[16];
            snprintf(pv, sizeof(pv), "%s%d", (v > 0) ? "+" : "", (int)v);
            bool act = (i == sel_p);
            zvp_ui_set_bg_opa_if_changed(s_disp.param_btns[i], act ? ZVP_UI_OPA_B1_ACT_TINT : 0);
            zvp_ui_set_text_color_if_changed(s_disp.param_names[i],
                                             act ? ZVP_COLOR_WHITE : ZVP_COLOR_TEXT_SUB_B1);
            zvp_ui_set_text_color_if_changed(s_disp.param_vals[i],
                                             (v != 0) ? ZVP_COLOR_FOCUS_AMBER : ZVP_COLOR_WHITE);
            zvp_ui_set_label_if_changed(s_disp.param_vals[i], pv);
            zvp_ui_set_hidden_if_changed(s_disp.param_dots[i], v == 0);
            zvp_ui_set_hidden_if_changed(s_disp.param_inds[i], !act);
        }
    }

    /* 4. 监看还原模式选择器高亮当前模式与伪色开关状态 */
    if (s_disp.mon_picker) {
        uint8_t cur_mon = (rt->color_cal.monitor_lut < ZVP_CAL_MON_COUNT)
                              ? rt->color_cal.monitor_lut
                              : (uint8_t)ZVP_CAL_MON_OFF;
        for (uint8_t i = 0u; i < ZVP_CAL_MON_COUNT; ++i) {
            zvp_ui_set_mini_btn_tone(s_disp.mon_picker_btns[i],
                                     (i == cur_mon) ? ZVP_UI_TONE_AMBER : ZVP_UI_TONE_NEUTRAL);
        }
        zvp_ui_set_mini_btn_tone(s_disp.mon_picker_btns[ZVP_MON_PICKER_FC_IDX],
                                 rt->color_cal.false_color ? ZVP_UI_TONE_AMBER
                                                           : ZVP_UI_TONE_NEUTRAL);
    }
#endif /* ZVP_FEAT_COLOR_CAL */

    /* 3. 纵横比工作台与姿势引导浮窗栏刷新 */
#if ZVP_FEAT_ASPECT
    zvp_ui_aspect_workbench_refresh(ui, rt);
#endif
#if ZVP_FEAT_POSE_GUIDE
    zvp_ui_pose_subpage_refresh(ui, rt);
    zvp_ui_pose_bars_refresh(ui, rt);
#endif
}

static void display_sync_overlay(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    sync_cal_layers_visibility(rt);
    /* 先同步构图遮罩，再同步姿势线稿，确保姿势层始终保持在构图遮罩之下 */
#if ZVP_FEAT_ASPECT
    zvp_ui_aspect_sync_overlay(ui, rt);
#endif
#if ZVP_FEAT_POSE_GUIDE
    zvp_ui_pose_sync_overlay(ui, rt);
#endif
}

static lv_obj_t *display_initial_focus(void)
{
#if ZVP_FEAT_COLOR_CAL
    if (s_disp.mode == ZVP_DISP_MODE_CAL_LIVE) {
        return s_disp.param_btns[s_disp.sel_param];
    }
    if (s_disp.mode == ZVP_DISP_MODE_MON_PICKER) {
        int idx = (s_disp.mon_picker_sel >= 0 && s_disp.mon_picker_sel < (int)ZVP_CAL_MON_COUNT)
                      ? s_disp.mon_picker_sel : 0;
        return s_disp.mon_picker_btns[idx];
    }
#endif
#if ZVP_FEAT_ASPECT
    if (s_disp.mode == ZVP_DISP_MODE_ASPECT_LIVE) {
        return zvp_ui_aspect_workbench_initial_focus();
    }
#endif
#if ZVP_FEAT_POSE_GUIDE
    if (s_disp.mode == ZVP_DISP_MODE_POSE_SUB) {
        return zvp_ui_pose_subpage_initial_focus();
    }
#endif
    return display_first_bento_card();
}

#if ZVP_FEAT_COLOR_CAL
static bool cal_workbench_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    lv_obj_t *cur = ui->focused_obj;

    /* 1. 顶栏 5 项按钮 */
    lv_obj_t *const top_row[5] = {
        s_disp.btn_wb_back, s_disp.btn_wb_enable,
        s_disp.btn_wb_bright, s_disp.btn_wb_preset, s_disp.btn_wb_cmp
    };
    for (int t = 0; t < 5; ++t) {
        if (cur == top_row[t]) {
            if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_DIAL_PREV)) {
                if (t == 0 && (act_mask & ZVP_ACT_NAV_LEFT)) {
                    display_exit_workbench(ui);
                } else if (t > 0) {
                    zvp_ui_set_focus_obj(ui, top_row[t - 1]);
                }
                return true;
            }
            if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_DIAL_NEXT)) {
                if (t < 4) zvp_ui_set_focus_obj(ui, top_row[t + 1]);
                else zvp_ui_set_focus_obj(ui, s_disp.param_btns[s_disp.sel_param]);
                return true;
            }
            if (act_mask & ZVP_ACT_NAV_DOWN) {
                if (s_disp.open_drawer == 1u) {
                    zvp_ui_set_focus_obj(ui, s_disp.bright_btns[rt->color_cal.active_bright]);
                } else if (s_disp.open_drawer == 2u) {
                    zvp_ui_set_focus_obj(ui, s_disp.preset_btns[rt->color_cal.preset_idx]);
                } else {
                    zvp_ui_set_focus_obj(ui, s_disp.param_btns[s_disp.sel_param]);
                }
                return true;
            }
            if (act_mask & ZVP_ACT_NAV_ENTER) {
                if (t == 0) display_exit_workbench(ui);
                else if (t == 1) trigger_cal_toggle_enable(rt, "wb_key");
                else if (t == 2) {
                    s_disp.open_drawer = (s_disp.open_drawer == 1u) ? 0u : 1u;
                    sync_cal_layers_visibility(rt);
                    if (s_disp.open_drawer == 1u) {
                        zvp_ui_set_focus_obj(ui, s_disp.bright_btns[rt->color_cal.active_bright]);
                    }
                    zvp_ui_refresh(ui);
                } else if (t == 3) {
                    s_disp.open_drawer = (s_disp.open_drawer == 2u) ? 0u : 2u;
                    sync_cal_layers_visibility(rt);
                    if (s_disp.open_drawer == 2u) {
                        zvp_ui_set_focus_obj(ui, s_disp.preset_btns[rt->color_cal.preset_idx]);
                    }
                    zvp_ui_refresh(ui);
                } else {
                    (void)zvp_color_cal_toggle_compare(&rt->color_cal, zvp_monotonic_ms());
                    zvp_ui_refresh(ui);
                }
                return true;
            }
            return true;
        }
    }

    /* 2. 展开的亮度 / 预设抽屉 */
    if (s_disp.open_drawer == 1u) {
        for (int i = 0; i < (int)ZVP_CAL_BRIGHT_COUNT; ++i) {
            if (cur == s_disp.bright_btns[i]) {
                if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_DIAL_PREV)) {
                    int prv = (i + ZVP_CAL_BRIGHT_COUNT - 1) % ZVP_CAL_BRIGHT_COUNT;
                    zvp_ui_set_focus_obj(ui, s_disp.bright_btns[prv]);
                } else if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_DIAL_NEXT)) {
                    int nxt = (i + 1) % ZVP_CAL_BRIGHT_COUNT;
                    zvp_ui_set_focus_obj(ui, s_disp.bright_btns[nxt]);
                } else if (act_mask & ZVP_ACT_NAV_UP) {
                    s_disp.open_drawer = 0u;
                    sync_cal_layers_visibility(rt);
                    zvp_ui_set_focus_obj(ui, s_disp.btn_wb_bright);
                    zvp_ui_refresh(ui);
                } else if (act_mask & ZVP_ACT_NAV_DOWN) {
                    s_disp.open_drawer = 0u;
                    sync_cal_layers_visibility(rt);
                    zvp_ui_set_focus_obj(ui, s_disp.param_btns[s_disp.sel_param]);
                    zvp_ui_refresh(ui);
                } else if (act_mask & ZVP_ACT_NAV_ENTER) {
                    (void)zvp_color_cal_select_bright(&rt->color_cal, (uint8_t)i, true, true, zvp_monotonic_ms());
                    s_disp.open_drawer = 0u;
                    sync_cal_layers_visibility(rt);
                    zvp_ui_set_focus_obj(ui, s_disp.btn_wb_bright);
                    zvp_ui_refresh(ui);
                }
                return true;
            }
        }
    }
    if (s_disp.open_drawer == 2u) {
        for (int i = 0; i < (int)ZVP_CAL_PRESET_COUNT; ++i) {
            if (cur == s_disp.preset_btns[i]) {
                if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_DIAL_PREV)) {
                    int prv = (i + ZVP_CAL_PRESET_COUNT - 1) % ZVP_CAL_PRESET_COUNT;
                    zvp_ui_set_focus_obj(ui, s_disp.preset_btns[prv]);
                } else if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_DIAL_NEXT)) {
                    int nxt = (i + 1) % ZVP_CAL_PRESET_COUNT;
                    zvp_ui_set_focus_obj(ui, s_disp.preset_btns[nxt]);
                } else if (act_mask & ZVP_ACT_NAV_UP) {
                    s_disp.open_drawer = 0u;
                    sync_cal_layers_visibility(rt);
                    zvp_ui_set_focus_obj(ui, s_disp.btn_wb_preset);
                    zvp_ui_refresh(ui);
                } else if (act_mask & ZVP_ACT_NAV_DOWN) {
                    s_disp.open_drawer = 0u;
                    sync_cal_layers_visibility(rt);
                    zvp_ui_set_focus_obj(ui, s_disp.param_btns[s_disp.sel_param]);
                    zvp_ui_refresh(ui);
                } else if (act_mask & ZVP_ACT_NAV_ENTER) {
                    (void)zvp_color_cal_select_preset(&rt->color_cal, (uint8_t)i, true, zvp_monotonic_ms());
                    s_disp.open_drawer = 0u;
                    sync_cal_layers_visibility(rt);
                    zvp_ui_set_focus_obj(ui, s_disp.btn_wb_preset);
                    zvp_ui_refresh(ui);
                }
                return true;
            }
        }
    }

    /* 3. 底部 8 项微调栏 + 重置本档 */
    for (int i = 0; i < (int)ZVP_CAL_PARAM_COUNT; ++i) {
        if (cur == s_disp.param_btns[i]) {
            if (act_mask & ZVP_ACT_NAV_LEFT) {
                if (i > 0) {
                    s_disp.sel_param = (zvp_cal_param_t)(i - 1);
                    zvp_ui_set_focus_obj(ui, s_disp.param_btns[i - 1]);
                    zvp_ui_refresh(ui);
                } else {
                    zvp_ui_set_focus_obj(ui, s_disp.btn_wb_back);
                }
                return true;
            }
            if (act_mask & ZVP_ACT_NAV_RIGHT) {
                if (i + 1 < (int)ZVP_CAL_PARAM_COUNT) {
                    s_disp.sel_param = (zvp_cal_param_t)(i + 1);
                    zvp_ui_set_focus_obj(ui, s_disp.param_btns[i + 1]);
                    zvp_ui_refresh(ui);
                } else {
                    zvp_ui_set_focus_obj(ui, s_disp.btn_reset_bright);
                }
                return true;
            }
            if (act_mask & (ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_NEXT)) {
                trigger_cal_step_param(rt, 1, "wb_key_inc");
                return true;
            }
            if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_PREV)) {
                trigger_cal_step_param(rt, -1, "wb_key_dec");
                return true;
            }
            if (act_mask & ZVP_ACT_NAV_ENTER) {
                trigger_cal_zero_single(rt, "wb_key_zero");
                return true;
            }
            return true;
        }
    }

    if (cur == s_disp.btn_reset_bright) {
        if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_DIAL_PREV)) {
            s_disp.sel_param = (zvp_cal_param_t)(ZVP_CAL_PARAM_COUNT - 1u);
            zvp_ui_set_focus_obj(ui, s_disp.param_btns[ZVP_CAL_PARAM_COUNT - 1u]);
            zvp_ui_refresh(ui);
        } else if (act_mask & (ZVP_ACT_NAV_UP | ZVP_ACT_NAV_RIGHT | ZVP_ACT_DIAL_NEXT)) {
            zvp_ui_set_focus_obj(ui, s_disp.btn_wb_cmp);
        } else if (act_mask & ZVP_ACT_NAV_ENTER) {
            on_wb_reset_bright_clicked(NULL);
        }
        return true;
    }

    zvp_ui_set_focus_obj(ui, s_disp.param_btns[s_disp.sel_param]);
    return true;
}
#endif /* ZVP_FEAT_COLOR_CAL */

#if ZVP_FEAT_COLOR_CAL
static bool mon_picker_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    lv_obj_t *cur = ui->focused_obj;
    if (cur == s_disp.btn_mon_picker_back) {
        if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_LEFT)) {
            display_enter_mode(ui, ZVP_DISP_MODE_BENTO);
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_NAV_RIGHT | ZVP_ACT_DIAL_NEXT)) {
            int idx = (s_disp.mon_picker_sel >= 0 && s_disp.mon_picker_sel < (int)ZVP_CAL_MON_COUNT)
                          ? s_disp.mon_picker_sel : 0;
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[idx]);
            return true;
        }
        return true;
    }

    int idx = -1;
    for (int i = 0; i < ZVP_MON_PICKER_ITEMS; ++i) {
        if (cur == s_disp.mon_picker_btns[i]) {
            idx = i;
            break;
        }
    }
    if (idx < 0) idx = 0;
    const int cols = 4;

    if (act_mask & ZVP_ACT_NAV_ENTER) {
        if (rt) {
            if (idx == ZVP_MON_PICKER_FC_IDX) {
                bool next = !rt->color_cal.false_color;
                (void)zvp_color_cal_set_false_color(&rt->color_cal, next, true,
                                                    zvp_monotonic_ms());
                zvp_logf("[cal] false_color -> %d (%s)", next ? 1 : 0, next ? "on" : "off");
            } else {
                (void)zvp_color_cal_set_monitor_lut(&rt->color_cal, (uint8_t)idx, true,
                                                    zvp_monotonic_ms());
                zvp_logf("[cal] monitor_lut -> %d (%s)", idx,
                         zvp_cal_monitor_label((uint8_t)idx, true));
            }
        }
        display_enter_mode(ui, ZVP_DISP_MODE_BENTO);
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_DIAL_PREV)) {
        if (act_mask & ZVP_ACT_DIAL_PREV) {
            idx = (idx - 1 + ZVP_MON_PICKER_ITEMS) % ZVP_MON_PICKER_ITEMS;
            s_disp.mon_picker_sel = idx;
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[idx]);
        } else if (idx % cols == 0) {
            zvp_ui_set_focus_obj(ui, s_disp.btn_mon_picker_back);
        } else {
            idx--;
            s_disp.mon_picker_sel = idx;
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[idx]);
        }
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_DIAL_NEXT)) {
        if (act_mask & ZVP_ACT_DIAL_NEXT) {
            idx = (idx + 1) % ZVP_MON_PICKER_ITEMS;
            s_disp.mon_picker_sel = idx;
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[idx]);
        } else if (idx % cols != cols - 1 && idx != ZVP_MON_PICKER_ITEMS - 1) {
            idx++;
            s_disp.mon_picker_sel = idx;
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[idx]);
        }
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_UP) {
        if (idx < cols) {
            zvp_ui_set_focus_obj(ui, s_disp.btn_mon_picker_back);
        } else {
            idx -= cols;
            s_disp.mon_picker_sel = idx;
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[idx]);
        }
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_DOWN) {
        if (idx + cols < ZVP_MON_PICKER_ITEMS) {
            idx += cols;
            s_disp.mon_picker_sel = idx;
            zvp_ui_set_focus_obj(ui, s_disp.mon_picker_btns[idx]);
        }
        return true;
    }
    return true;
}
#endif

static bool display_handle_modal_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
#if ZVP_FEAT_COLOR_CAL
    if (s_disp.mode == ZVP_DISP_MODE_CAL_LIVE) {
        return cal_workbench_on_key(ui, rt, act_mask);
    }
    if (s_disp.mode == ZVP_DISP_MODE_MON_PICKER) {
        return mon_picker_on_key(ui, rt, act_mask);
    }
#endif
#if ZVP_FEAT_ASPECT
    if (s_disp.mode == ZVP_DISP_MODE_ASPECT_LIVE) {
        return zvp_ui_aspect_workbench_on_key(ui, rt, act_mask);
    }
#endif
#if ZVP_FEAT_POSE_GUIDE
    if (s_disp.mode == ZVP_DISP_MODE_POSE_SUB) {
        return zvp_ui_pose_subpage_on_key(ui, rt, act_mask);
    }
#endif
    (void)ui;
    (void)rt;
    (void)act_mask;
    return false;
}

static void display_trigger_card(zvp_ui_t *ui, zvp_runtime_t *rt, lv_obj_t *card)
{
    (void)ui;
    (void)rt;
    if (!card) return;
#if ZVP_FEAT_COLOR_CAL
    if (card == s_disp.card_cal) {
        display_enter_mode(ui, ZVP_DISP_MODE_CAL_LIVE);
        return;
    }
    if (card == s_disp.card_monitor) {
        display_enter_mode(ui, ZVP_DISP_MODE_MON_PICKER);
        return;
    }
#endif
#if ZVP_FEAT_ASPECT
    if (card == s_disp.card_aspect) {
        display_enter_mode(ui, ZVP_DISP_MODE_ASPECT_LIVE);
        return;
    }
#endif
#if ZVP_FEAT_POSE_GUIDE
    if (card == s_disp.card_pose) {
        display_enter_mode(ui, ZVP_DISP_MODE_POSE_SUB);
        return;
    }
#endif
#if ZVP_FEAT_PALETTE
    if (card == s_disp.card_palette) {
        zvp_ui_toggle_palette(ui, "display_bento_key");
        return;
    }
#endif
#if ZVP_FEAT_PB_FOCUS
    if (card == s_disp.card_pbfocus) {
        on_card_pbfocus_clicked(NULL);
        return;
    }
#endif
}

static bool display_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    lv_obj_t *cur = ui->focused_obj;

    for (int i = 0; i < s_disp.top_cnt; ++i) {
        if (cur == s_disp.top_cards[i]) {
            if (act_mask & ZVP_ACT_NAV_UP) {
                zvp_ui_shell_focus_active_tab(ui);
            } else if (act_mask & ZVP_ACT_DIAL_PREV) {
                if (i == 0) zvp_ui_shell_focus_active_tab(ui);
                else zvp_ui_set_focus_obj(ui, s_disp.top_cards[i - 1]);
            } else if (act_mask & ZVP_ACT_NAV_LEFT) {
                if (i > 0) zvp_ui_set_focus_obj(ui, s_disp.top_cards[i - 1]);
            } else if (act_mask & ZVP_ACT_NAV_RIGHT) {
                if (i + 1 < s_disp.top_cnt) zvp_ui_set_focus_obj(ui, s_disp.top_cards[i + 1]);
            } else if (act_mask & ZVP_ACT_DIAL_NEXT) {
                if (i + 1 < s_disp.top_cnt) zvp_ui_set_focus_obj(ui, s_disp.top_cards[i + 1]);
                else if (s_disp.bot_cnt > 0) zvp_ui_set_focus_obj(ui, s_disp.bot_cards[0]);
            } else if (act_mask & ZVP_ACT_NAV_DOWN) {
                if (s_disp.bot_cnt > 0) {
                    int dst = (s_disp.top_cnt == 2 && s_disp.bot_cnt == 3 && i == 1)
                                  ? 2
                                  : ((i < s_disp.bot_cnt) ? i : (s_disp.bot_cnt - 1));
                    zvp_ui_set_focus_obj(ui, s_disp.bot_cards[dst]);
                }
            } else if (act_mask & ZVP_ACT_NAV_ENTER) {
                display_trigger_card(ui, rt, s_disp.top_cards[i]);
            }
            return true;
        }
    }

    for (int i = 0; i < s_disp.bot_cnt; ++i) {
        if (cur == s_disp.bot_cards[i]) {
            if (act_mask & ZVP_ACT_NAV_UP) {
                if (s_disp.top_cnt > 0) {
                    int up_i = (i < s_disp.top_cnt) ? i : (s_disp.top_cnt - 1);
                    zvp_ui_set_focus_obj(ui, s_disp.top_cards[up_i]);
                } else {
                    zvp_ui_shell_focus_active_tab(ui);
                }
            } else if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_DIAL_PREV)) {
                if (i > 0) zvp_ui_set_focus_obj(ui, s_disp.bot_cards[i - 1]);
                else if (s_disp.top_cnt > 0) zvp_ui_set_focus_obj(ui, s_disp.top_cards[s_disp.top_cnt - 1]);
                else zvp_ui_shell_focus_active_tab(ui);
            } else if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_DIAL_NEXT)) {
                if (i + 1 < s_disp.bot_cnt) zvp_ui_set_focus_obj(ui, s_disp.bot_cards[i + 1]);
            } else if (act_mask & ZVP_ACT_NAV_ENTER) {
                display_trigger_card(ui, rt, s_disp.bot_cards[i]);
            }
            return true;
        }
    }
    return false;
}

static void display_on_leave(zvp_ui_t *ui, zvp_runtime_t *rt)
{
#if ZVP_FEAT_COLOR_CAL
    if (rt && rt->color_cal.compare_original) {
        (void)zvp_color_cal_toggle_compare(&rt->color_cal, zvp_monotonic_ms());
    }
    s_disp.open_drawer = 0u;
    s_disp.peeking = false;
#endif
    if (s_disp.mode != ZVP_DISP_MODE_BENTO) {
        display_enter_mode(ui, ZVP_DISP_MODE_BENTO);
    } else {
        sync_cal_layers_visibility(rt);
    }
}

static void display_reset_state(void)
{
    s_disp.mode = ZVP_DISP_MODE_BENTO;
#if ZVP_FEAT_COLOR_CAL
    s_disp.open_drawer = 0u;
    s_disp.peeking = false;
    s_disp.sel_param = ZVP_CAL_PARAM_TEMP;
#endif
    sync_cal_layers_visibility(NULL);
#if ZVP_FEAT_ASPECT
    zvp_ui_aspect_workbench_reset_state();
#endif
#if ZVP_FEAT_POSE_GUIDE
    zvp_ui_pose_reset_state();
#endif
}

const zvp_ui_page_ops_t g_zvp_ui_page_display = {
    .build             = display_build,
    .build_layers      = display_build_layers,
    .refresh           = display_refresh,
    .sync_overlay      = display_sync_overlay,
    .get_initial_focus = display_initial_focus,
    .on_key            = display_on_key,
    .handle_modal_key  = display_handle_modal_key,
    .on_leave          = display_on_leave,
    .reset_state       = display_reset_state,
};
