#include "zvp_ui_internal.h"
#include "zvp_focus_bracket.h"

#define ZVP_FB_SUB_ROW_COUNT 7

typedef struct zvp_fb_sub_ctx {
    lv_obj_t *root;
    lv_obj_t *btn_back;
    lv_obj_t *lbl_head_info;
    lv_obj_t *lbl_lens_status;

    zvp_ui_pm_row_t rows[ZVP_FB_SUB_ROW_COUNT];
    int             editing_row;
    void          (*on_exit)(zvp_ui_t *ui);
} zvp_fb_sub_ctx_t;

typedef struct zvp_fb_hud_ctx {
    lv_obj_t *win;
    lv_obj_t *lbl_progress;
    lv_obj_t *btn_stop;
    lv_obj_t *lbl_stop;
} zvp_fb_hud_ctx_t;

static zvp_fb_sub_ctx_t s_fb;
static zvp_fb_hud_ctx_t s_fb_hud;

static void trigger_fb_cfg_step(zvp_runtime_t *rt, uint32_t row_idx, int delta, const char *src)
{
    if (!rt || row_idx >= ZVP_FB_SUB_ROW_COUNT) {
        return;
    }
    zvp_fb_ctx_t *fb = &rt->fb;
    if (zvp_fb_is_running(fb)) {
        return;
    }
    uint64_t now = zvp_monotonic_ms();
    zvp_fb_config_t cfg = fb->cfg;

    switch (row_idx) {
    case 0u: { /* 增量档位 1..10 */
        int v = (int)cfg.step_size + delta;
        if (v < (int)ZVP_FB_STEP_MIN) v = (int)ZVP_FB_STEP_MAX;
        if (v > (int)ZVP_FB_STEP_MAX) v = (int)ZVP_FB_STEP_MIN;
        cfg.step_size = (uint8_t)v;
        zvp_fb_set_config(fb, &cfg);
        break;
    }
    case 1u: { /* 拍摄张数 2..299 */
        int v = (int)cfg.shot_count + delta;
        if (delta > 1 || delta < -1) {
            if (v < (int)ZVP_FB_SHOTS_MIN) v = (int)ZVP_FB_SHOTS_MIN;
            if (v > (int)ZVP_FB_SHOTS_MAX) v = (int)ZVP_FB_SHOTS_MAX;
        } else {
            if (v < (int)ZVP_FB_SHOTS_MIN) v = (int)ZVP_FB_SHOTS_MAX;
            if (v > (int)ZVP_FB_SHOTS_MAX) v = (int)ZVP_FB_SHOTS_MIN;
        }
        cfg.shot_count = (uint16_t)v;
        zvp_fb_set_config(fb, &cfg);
        break;
    }
    case 2u: /* 包围顺序 */
        cfg.order = (cfg.order == ZVP_FB_ORDER_0_MINUS_PLUS)
                  ? ZVP_FB_ORDER_0_TO_PLUS
                  : ZVP_FB_ORDER_0_MINUS_PLUS;
        zvp_fb_set_config(fb, &cfg);
        break;
    case 3u: { /* 稳定延时 100..2000ms (步进 100ms) */
        int v = (int)cfg.settle_ms + delta * 100;
        if (v < (int)ZVP_FB_SETTLE_MIN_MS) v = (int)ZVP_FB_SETTLE_MAX_MS;
        if (v > (int)ZVP_FB_SETTLE_MAX_MS) v = (int)ZVP_FB_SETTLE_MIN_MS;
        cfg.settle_ms = (uint16_t)v;
        zvp_fb_set_config(fb, &cfg);
        break;
    }
    case 4u: /* 自动切 MF */
        cfg.auto_switch_mf = !cfg.auto_switch_mf;
        zvp_fb_set_config(fb, &cfg);
        break;
    case 5u: /* 快门方式 */
        cfg.shutter_mode = (cfg.shutter_mode == ZVP_FB_SHUTTER_INPUT_KEY)
                         ? ZVP_FB_SHUTTER_MODEL_EXEC
                         : ZVP_FB_SHUTTER_INPUT_KEY;
        zvp_fb_set_config(fb, &cfg);
        break;
    case 6u: { /* 单步微调测试: - 近端 Near, + 远端 Far */
        zvp_fb_dir_t test_dir = (delta < 0) ? ZVP_FB_DIR_FAR_TO_NEAR : ZVP_FB_DIR_NEAR_TO_FAR;
        (void)zvp_fb_manual_step_once(fb, test_dir, now);
        zvp_ui_refresh(&rt->ui);
        return;
    }
    default:
        return;
    }

    zvp_runtime_save_prefs();
    zvp_logf("[fb] %s row=%u step=%u shots=%u settle=%u",
             src ? src : "?", (unsigned)row_idx,
             (unsigned)fb->cfg.step_size, (unsigned)fb->cfg.shot_count,
             (unsigned)fb->cfg.settle_ms);
    zvp_ui_refresh(&rt->ui);
}

static void on_fb_back_clicked(lv_event_t *e)
{
    (void)e;
    s_fb.editing_row = -1;
    for (int i = 0; i < ZVP_FB_SUB_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_fb.rows[i].row, false);
    }
    zvp_runtime_t *rt = zvp_runtime_get();
    if (rt && s_fb.on_exit) {
        s_fb.on_exit(&rt->ui);
    }
}

static void on_fb_row_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_FB_SUB_ROW_COUNT) return;
    zvp_ui_set_focus_obj(&rt->ui, s_fb.rows[row_idx].row);
    trigger_fb_cfg_step(rt, row_idx, 1, "touch_row");
}

static void on_fb_minus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_FB_SUB_ROW_COUNT) return;
    bool rep = (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED_REPEAT);
    int step = (rep && row_idx == 1u) ? -5 : -1;
    zvp_ui_set_focus_obj(&rt->ui, s_fb.rows[row_idx].row);
    trigger_fb_cfg_step(rt, row_idx, step, rep ? "touch_minus_rep" : "touch_minus");
}

static void on_fb_plus_clicked(lv_event_t *e)
{
    uint32_t row_idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt || row_idx >= ZVP_FB_SUB_ROW_COUNT) return;
    bool rep = (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED_REPEAT);
    int step = (rep && row_idx == 1u) ? 5 : 1;
    zvp_ui_set_focus_obj(&rt->ui, s_fb.rows[row_idx].row);
    trigger_fb_cfg_step(rt, row_idx, step, rep ? "touch_plus_rep" : "touch_plus");
}

static bool fb_row_is_pm_editable(uint32_t r)
{
    return (r == 0u || r == 1u || r == 3u || r == 6u);
}

void zvp_ui_fb_subpage_build(zvp_ui_t *ui, lv_obj_t *parent,
                              void (*on_exit)(zvp_ui_t *ui))
{
    (void)ui;
    memset(&s_fb, 0, sizeof(s_fb));
    s_fb.editing_row = -1;
    s_fb.root = parent;
    s_fb.on_exit = on_exit;

    (void)zvp_ui_make_m1_subhead(parent,
                                 ZVP_TR("对焦包围参数", "Focus Bracket Config", "Cấu hình Focus", "フォーカスブラケット設定", "ตั้งค่าคร่อมโฟกัส", "Bracket Fokus", "對焦包圍引數"),
                                 on_fb_back_clicked, NULL,
                                 &s_fb.btn_back, &s_fb.lbl_head_info);

    /* 顶部镜头连接摘要 bar (16, 66, 608x34) */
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
    s_fb.lbl_lens_status = zvp_ui_make_label(st_bar, "", &zvp_font_zh18, ZVP_COLOR_TEXT_SUB);
    lv_obj_set_pos(s_fb.lbl_lens_status, 12, 7);
    lv_obj_set_width(s_fb.lbl_lens_status, 584);
    lv_label_set_long_mode(s_fb.lbl_lens_status, LV_LABEL_LONG_CLIP);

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

    static const char *const k_titles[ZVP_FB_SUB_ROW_COUNT] = {
        ZVP_TR("增量步长", "Focus Step", "Bước nét", "ステップ幅", "ระยะก้าว", "Langkah Fokus", "增量步長"),
        ZVP_TR("拍摄张数", "Shot Count", "Số ảnh", "撮影枚数", "จำนวนภาพ", "Jumlah Foto", "拍攝張數"),
        ZVP_TR("包围顺序", "Sequence Order", "Thứ tự", "移動順序", "ลำดับ", "Urutan", "包圍順序"),
        ZVP_TR("拍摄前稳定延时", "Settle Delay", "Độ trễ", "撮影前待機", "หน่วงเวลานิ่ง", "Jeda Stabil", "拍攝前穩定延時"),
        ZVP_TR("自动切换 MF", "Auto Switch MF", "Tự chuyển MF", "自動でMF切替", "สลับ MF อัตโนมัติ", "Auto Ganti MF", "自動切換 MF"),
        ZVP_TR("触发快门方式", "Shutter Mode", "Kiểu màn trập", "シャッター方式", "โหมดชัตเตอร์", "Mode Rana", "觸發快門方式"),
        ZVP_TR("单步测试 (-近/+远)", "Step Test (-N/+F)", "Thử 1 bước (-/+)", "1歩テスト (-近/+遠)", "ทดสอบ 1 ก้าว (-/+)", "Tes (-Dkt/+Jauh)", "單步測試 (-近/+遠)"),
    };

    for (uint32_t i = 0u; i < ZVP_FB_SUB_ROW_COUNT; ++i) {
        zvp_ui_make_m1_pm_row(list, k_titles[i],
                              on_fb_minus_clicked, on_fb_plus_clicked,
                              (void *)(uintptr_t)i, &s_fb.rows[i]);
        if (!fb_row_is_pm_editable(i)) {
            lv_obj_add_flag(s_fb.rows[i].btn_minus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_fb.rows[i].btn_plus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_pos(s_fb.rows[i].lbl_val, 290, 14);
            lv_obj_set_width(s_fb.rows[i].lbl_val, 292);
            lv_obj_add_event_cb(s_fb.rows[i].row, on_fb_row_clicked,
                                LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        }
    }
}

void zvp_ui_fb_subpage_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt || !s_fb.rows[0].row) return;
    const zvp_fb_ctx_t *fb = &rt->fb;

    if (s_fb.lbl_head_info) {
        char hb[64];
        snprintf(hb, sizeof(hb), ZVP_TR("步长%u · %u张", "Step %u · %u shots", "B%u · %u tấm", "幅%u · %u枚", "ก้าว %u · %u ภาพ", "Lgk %u · %u foto", "步長%u · %u張"),
                 (unsigned)fb->cfg.step_size, (unsigned)fb->cfg.shot_count);
        zvp_ui_set_label_if_changed(s_fb.lbl_head_info, hb);
    }

    if (s_fb.lbl_lens_status) {
        char lb[160];
        if (fb->lens.has_electronic_lens) {
            const char *fmode = !fb->lens.focus_mode_valid ? "--"
                              : (fb->lens.focus_mode == 1 ? "MF" : "AF");
            snprintf(lb, sizeof(lb),
                     ZVP_TR("镜头已连接 (%s %u.%umm) · %s",
                            "Lens OK (%s %u.%umm) · %s",
                            "Ống OK (%s %u.%umm) · %s",
                            "レンズ接続 (%s %u.%umm) · %s",
                            "เลนส์พร้อม (%s %u.%umm) · %s", "Lensa OK (%s %u.%umm) · %s", "鏡頭已連線 (%s %u.%umm) · %s"),
                     fmode,
                     (unsigned)(fb->lens.focal_x10 / 10u),
                     (unsigned)(fb->lens.focal_x10 % 10u),
                     fb->status_msg[0] ? fb->status_msg : zvp_fb_state_name(fb->state));
        } else {
            snprintf(lb, sizeof(lb), "%s",
                     ZVP_TR("未检测到电子触点镜头 (步进需要电子对焦马达)",
                            "No electronic lens detected",
                            "Không thấy ống kính điện tử",
                            "電子接点レンズ未検出 (電子MFが必要)",
                            "ไม่พบเลนส์ไฟฟ้า", "Lensa elektronik tidak terdeteksi", "未檢測到電子觸點鏡頭 (步進需要電子對焦馬達)"));
        }
        zvp_ui_set_label_if_changed(s_fb.lbl_lens_status, lb);
        lv_obj_set_style_text_color(s_fb.lbl_lens_status,
                                    fb->lens.has_electronic_lens ? ZVP_COLOR_WHITE : ZVP_COLOR_FOCUS_AMBER, 0);
    }

    char vbuf[40];
    snprintf(vbuf, sizeof(vbuf), "%u / 10", (unsigned)fb->cfg.step_size);
    zvp_ui_set_label_if_changed(s_fb.rows[0].lbl_val, vbuf);
    lv_obj_set_style_text_color(s_fb.rows[0].lbl_val, ZVP_COLOR_FOCUS_AMBER, 0);

    snprintf(vbuf, sizeof(vbuf), ZVP_TR("%u 张", "%u shots", "%u tấm", "%u 枚", "%u ภาพ", "%u foto", "%u 張"), (unsigned)fb->cfg.shot_count);
    zvp_ui_set_label_if_changed(s_fb.rows[1].lbl_val, vbuf);
    lv_obj_set_style_text_color(s_fb.rows[1].lbl_val, ZVP_COLOR_FOCUS_AMBER, 0);

    zvp_ui_set_label_if_changed(s_fb.rows[2].lbl_val,
                                (fb->cfg.order == ZVP_FB_ORDER_0_MINUS_PLUS)
                                    ? ZVP_TR("0 -> - -> + (前后)", "0 -> - -> + (Bi)", "0 -> - -> +", "0 -> - -> + (前後)", "0 -> - -> + (สองทาง)", "0 -> - -> + (Bi)", "0 -> - -> + (前後)")
                                    : ZVP_TR("0 -> + (向远端)", "0 -> + (Far)", "0 -> +", "0 -> + (遠端へ)", "0 -> + (ไปไกล)", "0 -> + (Jauh)", "0 -> + (向遠端)"));
    lv_obj_set_style_text_color(s_fb.rows[2].lbl_val, ZVP_COLOR_WHITE, 0);

    snprintf(vbuf, sizeof(vbuf), "%ums", (unsigned)fb->cfg.settle_ms);
    zvp_ui_set_label_if_changed(s_fb.rows[3].lbl_val, vbuf);
    lv_obj_set_style_text_color(s_fb.rows[3].lbl_val, ZVP_COLOR_WHITE, 0);

    zvp_ui_set_label_if_changed(s_fb.rows[4].lbl_val,
                                fb->cfg.auto_switch_mf
                                    ? ZVP_TR("已开启", "ON", "Bật", "有効", "เปิด", "ON", "已開啟")
                                    : ZVP_TR("保持当前", "Keep", "Giữ nguyên", "現状維持", "คงเดิม", "Biarkan", "保持當前"));
    lv_obj_set_style_text_color(s_fb.rows[4].lbl_val,
                                fb->cfg.auto_switch_mf ? ZVP_COLOR_EDIT_GREEN : ZVP_COLOR_TEXT_SUB, 0);

    zvp_ui_set_label_if_changed(s_fb.rows[5].lbl_val,
                                (fb->cfg.shutter_mode == ZVP_FB_SHUTTER_MODEL_EXEC)
                                    ? ZVP_TR("ModelExec (直调)", "ModelExec", "ModelExec", "ModelExec (直接)", "ModelExec", "ModelExec", "ModelExec (直調)")
                                    : ZVP_TR("按键模拟 (S1/S2)", "Key Sim (S1/S2)", "Giả lập phím", "キー模擬 (S1/S2)", "จำลองปุ่ม (S1/S2)", "Sim Tombol (S1/S2)", "按鍵模擬 (S1/S2)"));
    lv_obj_set_style_text_color(s_fb.rows[5].lbl_val, ZVP_COLOR_WHITE, 0);

    zvp_ui_set_label_if_changed(s_fb.rows[6].lbl_val, ZVP_TR("近 (-) / 远 (+)", "Near (-) / Far (+)", "Gần (-) / Xa (+)", "近 (-) / 遠 (+)", "ใกล้ (-) / ไกล (+)", "Dekat (-) / Jauh (+)", "近 (-) / 遠 (+)"));
    lv_obj_set_style_text_color(s_fb.rows[6].lbl_val, ZVP_COLOR_TEXT_SUB, 0);
}

lv_obj_t *zvp_ui_fb_subpage_initial_focus(void)
{
    return s_fb.rows[0].row ? s_fb.rows[0].row : s_fb.btn_back;
}

bool zvp_ui_fb_subpage_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    if (!ui || !rt || !s_fb.rows[0].row) return false;

    if (s_fb.editing_row >= 0 && s_fb.editing_row < ZVP_FB_SUB_ROW_COUNT) {
        int r = s_fb.editing_row;
        if (act_mask & (ZVP_ACT_NAV_LEFT | ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_PREV)) {
            trigger_fb_cfg_step(rt, (uint32_t)r, -1, "key_edit");
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_RIGHT | ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_NEXT)) {
            trigger_fb_cfg_step(rt, (uint32_t)r, 1, "key_edit");
            return true;
        }
        if (act_mask & ZVP_ACT_NAV_ENTER) {
            zvp_ui_set_row_editing(s_fb.rows[r].row, false);
            s_fb.editing_row = -1;
            return true;
        }
        return true;
    }

    lv_obj_t *cur = ui->focused_obj;
    if (cur == s_fb.btn_back) {
        if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_LEFT)) {
            if (s_fb.on_exit) s_fb.on_exit(ui);
            return true;
        }
        if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT | ZVP_ACT_NAV_RIGHT)) {
            zvp_ui_set_focus_obj(ui, s_fb.rows[0].row);
            return true;
        }
        return true;
    }

    int cur_idx = 0;
    for (int i = 0; i < ZVP_FB_SUB_ROW_COUNT; ++i) {
        if (cur == s_fb.rows[i].row) {
            cur_idx = i;
            break;
        }
    }

    if (act_mask & (ZVP_ACT_NAV_UP | ZVP_ACT_DIAL_PREV)) {
        if (cur_idx == 0) zvp_ui_set_focus_obj(ui, s_fb.btn_back);
        else zvp_ui_set_focus_obj(ui, s_fb.rows[cur_idx - 1].row);
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_DOWN | ZVP_ACT_DIAL_NEXT)) {
        if (cur_idx + 1 < ZVP_FB_SUB_ROW_COUNT) zvp_ui_set_focus_obj(ui, s_fb.rows[cur_idx + 1].row);
        return true;
    }
    if (act_mask & ZVP_ACT_NAV_LEFT) {
        if (s_fb.on_exit) s_fb.on_exit(ui);
        return true;
    }
    if (act_mask & (ZVP_ACT_NAV_ENTER | ZVP_ACT_NAV_RIGHT)) {
        if (fb_row_is_pm_editable((uint32_t)cur_idx)) {
            s_fb.editing_row = cur_idx;
            zvp_ui_set_row_editing(s_fb.rows[cur_idx].row, true);
        } else {
            trigger_fb_cfg_step(rt, (uint32_t)cur_idx, 1, "key");
        }
        return true;
    }
    return false;
}

/* ============================================================================
 * 顶部 B1 运行态进度 HUD (165, 14, 310x42)
 * ========================================================================== */

static void on_fb_hud_stop_clicked(lv_event_t *e)
{
    (void)e;
    zvp_runtime_t *rt = zvp_runtime_get();
    if (!rt) return;
    if (zvp_fb_is_running(&rt->fb)) {
        (void)zvp_fb_stop(&rt->fb, false, ZVP_FB_ERR_NONE);
        zvp_logf("[fb] hud stop clicked");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
    }
}

void zvp_ui_fb_hud_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_fb_hud, 0, sizeof(s_fb_hud));

    s_fb_hud.win = lv_obj_create(scr);
    lv_obj_set_pos(s_fb_hud.win, ZVP_FB_HUD_X, ZVP_FB_HUD_Y);
    lv_obj_set_size(s_fb_hud.win, ZVP_FB_HUD_W, ZVP_FB_HUD_H);
    lv_obj_set_style_bg_color(s_fb_hud.win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_fb_hud.win, ZVP_UI_OPA_B1_DEEP, 0);
    lv_obj_set_style_border_width(s_fb_hud.win, 1, 0);
    lv_obj_set_style_border_color(s_fb_hud.win, ZVP_COLOR_WHITE, 0);
    lv_obj_set_style_border_opa(s_fb_hud.win, ZVP_UI_OPA_B1_DIVIDER, 0);
    lv_obj_set_style_radius(s_fb_hud.win, 0, 0);
    lv_obj_set_style_shadow_width(s_fb_hud.win, 0, 0);
    lv_obj_set_style_pad_all(s_fb_hud.win, 0, 0);
    lv_obj_clear_flag(s_fb_hud.win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fb_hud.win, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fb_hud.win, on_fb_hud_stop_clicked, LV_EVENT_CLICKED, NULL);

    s_fb_hud.lbl_progress = zvp_ui_make_label(s_fb_hud.win, "", &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_obj_set_pos(s_fb_hud.lbl_progress, 12, 9);
    lv_obj_set_width(s_fb_hud.lbl_progress, 198);
    lv_label_set_long_mode(s_fb_hud.lbl_progress, LV_LABEL_LONG_CLIP);

    (void)zvp_ui_make_divider(s_fb_hud.win, 214, 6, 1, 30, ZVP_UI_OPA_B1_DIVIDER);

    s_fb_hud.btn_stop = lv_button_create(s_fb_hud.win);
    lv_obj_set_pos(s_fb_hud.btn_stop, 216, 1);
    lv_obj_set_size(s_fb_hud.btn_stop, 92, 40);
    zvp_ui_style_frameless_item(s_fb_hud.btn_stop);
    lv_obj_add_event_cb(s_fb_hud.btn_stop, on_fb_hud_stop_clicked, LV_EVENT_CLICKED, NULL);
    s_fb_hud.lbl_stop = zvp_ui_make_label(s_fb_hud.btn_stop, ZVP_TR("停止(OK)", "Stop(OK)", "Dừng", "停止(OK)", "หยุด(OK)", "Stop(OK)", "停止(OK)"),
                                          &zvp_font_zh18, ZVP_COLOR_DANGER_RED);
    lv_obj_center(s_fb_hud.lbl_stop);

    lv_obj_add_flag(s_fb_hud.win, LV_OBJ_FLAG_HIDDEN);
}

void zvp_ui_fb_hud_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!rt || !s_fb_hud.lbl_progress) return;
    char pbuf[48];
    snprintf(pbuf, sizeof(pbuf), ZVP_TR("包围 %u / %u", "Focus %u / %u", "Net %u / %u", "連写 %u / %u", "โฟกัส %u / %u", "Fokus %u / %u", "包圍 %u / %u"),
             (unsigned)rt->fb.shots_done, (unsigned)rt->fb.cfg.shot_count);
    zvp_ui_set_label_if_changed(s_fb_hud.lbl_progress, pbuf);
}

void zvp_ui_fb_hud_sync(zvp_ui_t *ui, bool show_hud)
{
    (void)ui;
    if (!s_fb_hud.win) return;
    if (show_hud) {
        zvp_ui_fb_hud_refresh(ui, zvp_runtime_get());
        lv_obj_clear_flag(s_fb_hud.win, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_fb_hud.win, LV_OBJ_FLAG_HIDDEN);
    }
}

bool zvp_ui_fb_hud_on_key(zvp_ui_t *ui, zvp_runtime_t *rt, uint32_t act_mask)
{
    (void)ui;
    if (!rt || !(act_mask & ZVP_ACT_NAV_ENTER)) return false;
    if (zvp_fb_is_running(&rt->fb)) {
        (void)zvp_fb_stop(&rt->fb, false, ZVP_FB_ERR_NONE);
        zvp_logf("[fb] hud stop by OK key");
        zvp_ui_refresh(&rt->ui);
        zvp_ui_sync_overlay(&rt->ui);
        return true;
    }
    return false;
}

void zvp_ui_fb_format_summary(const zvp_runtime_t *rt, char *buf, size_t cap, bool *out_active)
{
    if (!rt || !buf || cap == 0u) return;
    const zvp_fb_ctx_t *fb = &rt->fb;
    bool running = zvp_fb_is_running(fb);
    if (out_active) *out_active = running;
    if (running) {
        snprintf(buf, cap, ZVP_TR("拍摄中: %u / %u 张", "Running: %u / %u", "Đang chụp: %u / %u", "撮影中: %u / %u 枚", "กำลังถ่าย: %u / %u", "Berjalan: %u / %u", "拍攝中: %u / %u 張"),
                 (unsigned)fb->shots_done, (unsigned)fb->cfg.shot_count);
    } else {
        snprintf(buf, sizeof(char) * cap,
                 ZVP_TR("步长 %u · %u 张 · %ums · %s",
                        "Step %u · %u shots · %ums · %s",
                        "Bước %u · %u tấm · %ums · %s",
                        "幅 %u · %u 枚 · %ums · %s",
                        "ก้าว %u · %u ภาพ · %ums · %s", "Lgk %u · %u foto · %ums · %s", "步長 %u · %u 張 · %ums · %s"),
                 (unsigned)fb->cfg.step_size, (unsigned)fb->cfg.shot_count,
                 (unsigned)fb->cfg.settle_ms,
                 fb->lens.has_electronic_lens ? ZVP_TR("镜头就绪", "Lens OK", "Ống OK", "レンズ正常", "เลนส์พร้อม", "Lensa OK", "鏡頭就緒")
                                              : ZVP_TR("无电子镜头", "No E-Lens", "Không ống E", "電子レンズなし", "ไม่มีเลนส์ E", "Tanpa E-Lens", "無電子鏡頭"));
    }
}

void zvp_ui_fb_reset_state(void)
{
    s_fb.editing_row = -1;
    for (int i = 0; i < ZVP_FB_SUB_ROW_COUNT; ++i) {
        zvp_ui_set_row_editing(s_fb.rows[i].row, false);
    }
}
