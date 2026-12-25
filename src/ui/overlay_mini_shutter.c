#include "zvp_ui_internal.h"

typedef struct zvp_mini_ui {
    lv_obj_t *mini_win;
    lv_obj_t *btn_mini_prev;
    lv_obj_t *btn_mini_next;
    lv_obj_t *lbl_mini_name;
} zvp_mini_ui_t;

static zvp_mini_ui_t s_mini;

static void on_mini_prev_clicked(lv_event_t *e)
{
    (void)e;
    zvp_ui_sound_trigger_step(-1, "mini_prev");
}

static void on_mini_next_clicked(lv_event_t *e)
{
    (void)e;
    zvp_ui_sound_trigger_step(1, "mini_next");
}

static void on_mini_play_clicked(lv_event_t *e)
{
    (void)e;
    zvp_ui_sound_trigger_play("mini_play");
}

void zvp_ui_overlay_mini_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_mini, 0, sizeof(s_mini));

    /* B1 极轻通透左上快门音浮窗：(0, 0, 276, 56), opa=68, 零圆角/边框，仅右/下 1px 分割线 */
    s_mini.mini_win = lv_obj_create(scr);
    lv_obj_set_pos(s_mini.mini_win, ZVP_MINI_WIDGET_X, ZVP_MINI_WIDGET_Y);
    lv_obj_set_size(s_mini.mini_win, ZVP_MINI_WIDGET_W, ZVP_MINI_WIDGET_H);
    lv_obj_set_style_bg_color(s_mini.mini_win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_mini.mini_win, ZVP_UI_OPA_B1_LIGHT, 0);
    lv_obj_set_style_border_width(s_mini.mini_win, 0, 0);
    lv_obj_set_style_radius(s_mini.mini_win, 0, 0);
    lv_obj_set_style_pad_all(s_mini.mini_win, 0, 0);
    lv_obj_set_style_shadow_width(s_mini.mini_win, 0, 0);
    lv_obj_clear_flag(s_mini.mini_win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_mini.mini_win, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_mini.mini_win, on_mini_play_clicked, LV_EVENT_CLICKED, NULL);

    /* 右侧与底部 1px #FFFFFF (opa=68) 分割线 */
    (void)zvp_ui_make_divider(s_mini.mini_win, ZVP_MINI_WIDGET_W - 1, 0, 1,
                              ZVP_MINI_WIDGET_H, ZVP_UI_OPA_B1_DIVIDER);
    (void)zvp_ui_make_divider(s_mini.mini_win, 0, ZVP_MINI_WIDGET_H - 1,
                              ZVP_MINI_WIDGET_W, 1, ZVP_UI_OPA_B1_DIVIDER);

    s_mini.btn_mini_prev = lv_button_create(s_mini.mini_win);
    lv_obj_set_pos(s_mini.btn_mini_prev, 0, 0);
    lv_obj_set_size(s_mini.btn_mini_prev, 64, ZVP_MINI_WIDGET_H - 1);
    zvp_ui_style_frameless_item(s_mini.btn_mini_prev);
    lv_obj_add_event_cb(s_mini.btn_mini_prev, on_mini_prev_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mp_lbl = zvp_ui_make_label(s_mini.btn_mini_prev, "<", &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_obj_center(mp_lbl);

    (void)zvp_ui_make_divider(s_mini.mini_win, 64, 8, 1, ZVP_MINI_WIDGET_H - 17, ZVP_UI_OPA_B1_DIVIDER);

    s_mini.lbl_mini_name = zvp_ui_make_label(s_mini.mini_win, "Audio",
                                             &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_set_pos(s_mini.lbl_mini_name, 65, 17);
    lv_obj_set_width(s_mini.lbl_mini_name, 152);
    lv_obj_set_style_text_align(s_mini.lbl_mini_name, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_mini.lbl_mini_name, LV_LABEL_LONG_CLIP);

    (void)zvp_ui_make_divider(s_mini.mini_win, 217, 8, 1, ZVP_MINI_WIDGET_H - 17, ZVP_UI_OPA_B1_DIVIDER);

    s_mini.btn_mini_next = lv_button_create(s_mini.mini_win);
    lv_obj_set_pos(s_mini.btn_mini_next, 217, 0);
    lv_obj_set_size(s_mini.btn_mini_next, 58, ZVP_MINI_WIDGET_H - 1);
    zvp_ui_style_frameless_item(s_mini.btn_mini_next);
    lv_obj_add_event_cb(s_mini.btn_mini_next, on_mini_next_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mn_lbl = zvp_ui_make_label(s_mini.btn_mini_next, ">", &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_obj_center(mn_lbl);
}

void zvp_ui_overlay_mini_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt) {
        return;
    }
    const char *sname = rt->sound.selected_name[0]
                            ? rt->sound.selected_name
                            : ZVP_TR("内置: 苏哈", "Built-in: Suha", "Suha", "内蔵: Suha", "ในตัว: Suha", "Bawaan: Suha", "內建: 蘇哈");
    if (s_mini.lbl_mini_name) {
        if (rt->sound.count > 0u) {
            zvp_ui_set_label_if_changed(s_mini.lbl_mini_name, sname);
        } else {
            zvp_ui_set_label_if_changed(s_mini.lbl_mini_name, ZVP_TR("无音频", "NoAudio", "Koâm", "音声なし", "ไม่มีเสียง", "TanpaAudio", "無音訊"));
        }
    }
}

void zvp_ui_overlay_mini_sync(zvp_ui_t *ui, bool show_mini)
{
    (void)ui;
    if (!s_mini.mini_win) {
        return;
    }
    if (show_mini) {
        lv_obj_clear_flag(s_mini.mini_win, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_mini.mini_win, LV_OBJ_FLAG_HIDDEN);
    }
}
