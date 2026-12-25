#!/usr/bin/env python3
"""
ZVP-Tool — Sony ZV-E10 电脑遥控 RAW 外录与 DNG 解包桌面工具 (中/英双语)
=========================================================================
核心流程:
  1. 中英文切换: 顶栏右上角一键切换 中文 / EN，即时刷新全界面并持久化记忆
  2. 连接握手: 检测 Sony PC Remote (054C:0D97) -> GET_DEVICE_INFO -> 0x9F03 (START mode=3)
     显示「握手成功」与相机档位状态（非视频档即时橙色告警）
  3. PC 控制录制: 握手成功后解锁「开始录制 / 停止录制」(0x9F09)，停录不断开握手，支持连续多段录制
  4. 自定义输出目录: 支持浏览选择并自动持久化记忆，输出 ZVP_USB_YYYYMMDD_HHMMSS.RAW / .WAV
  5. DNG 序列解包: 内置 ARW2 硬件 cRAW -> 16-bit Linear CinemaDNG 序列导出 + 同名 WAV 复制 + 实时进度条
  6. 安全铁律: 严格仅限 USB 外录，零 SD 卡写入
"""

from __future__ import annotations

from datetime import datetime
from pathlib import Path
import json
import os
import queue
import struct
import subprocess
import sys
import threading
import time
import tkinter as tk
from tkinter import filedialog, messagebox, ttk

import usb.core
import usb.util

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

from export_zcr1_media import (
    ZCR1_ENC_CRAW,
    ZCR1_HDR_BYTES as EXP_HDR_BYTES,
    export_cinemadng_sequence,
    parse_zcr1_header_bytes,
    unpack_arw2_craw_to_u16_array,
)
from usb_rec_capture import (
    PID_PC_REMOTE,
    PTP_OP_GET_DEVICE_INFO,
    PTP_RESP_OK,
    PTP_TYPE_DATA,
    PTP_TYPE_RESP,
    SONY_VID,
    ZCR1_HDR_BYTES,
    ZVP_ENC_CRAW,
    ZVP_OP_PULL_BATCH,
    ZVP_OP_REC_CTRL,
    ZVP_OP_START,
    ZVP_OP_STOP,
    build_ptp_cmd,
    build_wav_header,
    build_zcr1_header,
    get_libusb_backend,
    parse_zvuf_batch_payload,
    read_ptp_container,
    resolve_device_and_eps,
    send_ptp_info_cmd,
)

APP_NAME = "ZVP-Tool"
INFO_FLAG_MOVIE_HD30P = 1 << 5
INFO_FLAG_MODE_VALID = 1 << 6

# 深色主题配色（对齐相机 UI）
BG_ROOT = "#121417"
BG_CARD = "#1B1F24"
BG_INPUT = "#242A31"
FG_TEXT = "#F0F3F6"
FG_SUB = "#9BA5B1"
FG_DIS = "#59626D"
ACCENT = "#F59E0B"
ACCENT_RED = "#EF4444"
ACCENT_GREEN = "#22C55E"
ACCENT_BLUE = "#3B82F6"
WARN_BG = "#3A220F"
WARN_FG = "#FBBF24"
BORDER = "#2F3741"

I18N: dict[str, dict[str, str]] = {
    "zh": {
        "subtitle": "  ZV-E10 USB RAW 外录与 DNG 解包",
        "lang_btn": "EN",
        "mode_label": "录制方式",
        "mode_pc": "电脑遥控 (USB · 零 SD 卡)",
        "mode_ssd": "SSD 录制 (未打通)",
        "spec_label": "规格档位",
        "spec_hd30": "HD 30P · 2016×1134 cRAW",
        "spec_49k": "4.9K 30 (未打通)",
        "outdir_label": "输出目录",
        "browse": "浏览...",
        "frames_label": "目标帧数",
        "frames_hint": "  (0 = 由 PC 手动点击停止；文件前缀 ZVP_USB_*.RAW / .WAV)",
        "m_frames": "已录帧数",
        "m_fps": "实时帧率 (fps)",
        "m_mbs": "吞吐速率 (MB/s)",
        "m_drops": "丢帧",
        "m_audio": "音频 PCM",
        "m_elapsed": "录制时长",
        "btn_connect": "连接握手",
        "btn_connecting": "握手中...",
        "btn_disconnect": "断开连接",
        "btn_disconnecting": "正在断开...",
        "btn_handshaked": "已握手",
        "btn_rec_start": "●  开始录制",
        "btn_rec_stop": "■  停止录制",
        "btn_rec_stopping": "正在停止...",
        "btn_dng": "解包 DNG",
        "btn_preview": "预览首帧",
        "btn_opendir": "打开目录",
        "conn_none": "未检测到相机 PC 遥控",
        "conn_wait": "已检测到 054C:0D97 (待握手)",
        "conn_err": "USB 检测异常",
        "conn_ready": "已握手就绪 ({slots}槽)",
        "conn_not_movie": "已握手 · 非视频档 ({slots}槽)",
        "st_idle": "待命：请将相机切到视频档 (HD 30P) 与 PC 遥控模式，然后点击「连接握手」",
        "st_connecting": "正在连接 Sony PC Remote (054C:0D97) 并执行 0x9F03 握手...",
        "st_ready": "握手成功 (slots={slots})，可由 PC 点击「开始录制 / 停止录制」",
        "st_not_movie": "已握手，请切到视频档后再点击「开始录制」",
        "st_recording": "录制中 → {name} (仅 USB 外录，零 SD 卡)",
        "st_clip_done": "本段已完成: {name} ({fr} 帧, 丢 {drops}) · 握手保持中，可继续录制",
        "st_no_frame": "未采集到帧，请确认相机处于 HD 30P 视频档",
        "st_rec_err": "录制异常: {err}",
        "st_sess_err": "连接/握手失败: {err}",
        "warn_not_movie_hs": "⚠ 握手成功，但检测到相机当前非视频档！请把模式键拨到视频档 (HD 30P)",
        "warn_not_movie_rec": "⚠ 相机当前非视频档！请将模式键拨到视频档 (HD 30P)",
        "warn_no_frame_2s": "⚠ 尚未收到图像帧！请确认相机物理模式已切到视频档 (HD 30P)",
        "err_param_title": "参数错误",
        "err_frames_msg": "目标帧数必须是非负整数 (0 表示由 PC 手动停止)",
        "err_0909": "0x9F09 启动失败：请确认相机已处于 HD 30P 视频档",
        "err_0907_data": "0x9F07 DATA 异常: type={t}, len={l}",
        "err_0907_resp": "0x9F07 RESP 异常: code=0x{c:04X}",
        "dng_pick_raw": "选择要解包为 DNG 序列的 ZVP_USB_*.RAW 文件",
        "dng_pick_out": "选择 DNG 序列导出根目录（将在其下新建 *_CinemaDNG 子目录）",
        "dng_prep": "准备解包 DNG...",
        "dng_running": "正在解包 {name} → CinemaDNG 序列...",
        "dng_prog": "DNG {cur}/{total} ({pct:.0f}%)",
        "dng_done_short": "完成 {cnt} 张 DNG",
        "dng_done_status": "已解包 {cnt} 张 CinemaDNG → {dir}",
        "dng_done_title": "解包完成",
        "dng_done_msg": "已导出 {cnt} 张 DNG 序列（含 WAV）至:\n{dir}\n\n是否立即打开输出目录？",
        "dng_fail_short": "解包失败",
        "dng_fail_status": "DNG 解包失败: {err}",
        "dng_fail_title": "解包 DNG 失败",
        "prev_pick": "选择 ZVP_USB_*.RAW 文件预览首帧",
        "prev_title": "{app} 首帧预览 — {name}",
        "prev_fail_title": "预览失败",
        "prev_bad_enc": "当前预览仅支持硬件 cRAW (enc=2)，收到 enc={enc}",
        "prev_incomplete": "RAW 文件首帧数据不完整",
    },
    "en": {
        "subtitle": "  ZV-E10 USB RAW Recorder & DNG Unpacker",
        "lang_btn": "中文",
        "mode_label": "Mode",
        "mode_pc": "PC Remote (USB · No SD)",
        "mode_ssd": "SSD Rec (WIP)",
        "spec_label": "Preset",
        "spec_hd30": "HD 30P · 2016×1134 cRAW",
        "spec_49k": "4.9K 30 (WIP)",
        "outdir_label": "Output Dir",
        "browse": "Browse...",
        "frames_label": "Max Frames",
        "frames_hint": "  (0 = Stop manually from PC; prefix ZVP_USB_*.RAW / .WAV)",
        "m_frames": "Frames",
        "m_fps": "FPS",
        "m_mbs": "Rate (MB/s)",
        "m_drops": "Drops",
        "m_audio": "Audio PCM",
        "m_elapsed": "Elapsed",
        "btn_connect": "Handshake",
        "btn_connecting": "Connecting...",
        "btn_disconnect": "Disconnect",
        "btn_disconnecting": "Disconnecting...",
        "btn_handshaked": "Connected",
        "btn_rec_start": "●  Start Rec",
        "btn_rec_stop": "■  Stop Rec",
        "btn_rec_stopping": "Stopping...",
        "btn_dng": "Export DNG",
        "btn_preview": "Preview F0",
        "btn_opendir": "Open Dir",
        "conn_none": "No Camera PC Remote Found",
        "conn_wait": "Detected 054C:0D97 (Idle)",
        "conn_err": "USB Probe Error",
        "conn_ready": "Ready ({slots} slots)",
        "conn_not_movie": "Connected · Not Movie ({slots})",
        "st_idle": "Idle: Switch camera to Movie (HD 30P) & PC Remote, then click Handshake",
        "st_connecting": "Connecting Sony PC Remote (054C:0D97) & 0x9F03 handshake...",
        "st_ready": "Handshake OK (slots={slots}). Use Start / Stop Rec from PC.",
        "st_not_movie": "Handshaked. Switch camera to Movie mode before recording.",
        "st_recording": "Recording → {name} (USB only, zero SD card)",
        "st_clip_done": "Saved: {name} ({fr} frames, drops {drops}) · Session kept open",
        "st_no_frame": "No frames captured. Confirm camera is in HD 30P Movie mode.",
        "st_rec_err": "Recording error: {err}",
        "st_sess_err": "Handshake failed: {err}",
        "warn_not_movie_hs": "⚠ Handshake OK, but camera is NOT in Movie mode! Switch dial to Movie (HD 30P).",
        "warn_not_movie_rec": "⚠ Camera is NOT in Movie mode! Switch to Movie (HD 30P).",
        "warn_no_frame_2s": "⚠ No image frames received yet! Confirm camera is in Movie mode (HD 30P).",
        "err_param_title": "Invalid Parameter",
        "err_frames_msg": "Max Frames must be a non-negative integer (0 = manual stop).",
        "err_0909": "0x9F09 start failed: Confirm camera is in HD 30P Movie mode.",
        "err_0907_data": "0x9F07 DATA error: type={t}, len={l}",
        "err_0907_resp": "0x9F07 RESP error: code=0x{c:04X}",
        "dng_pick_raw": "Select ZVP_USB_*.RAW to unpack into CinemaDNG sequence",
        "dng_pick_out": "Select output root folder (creates *_CinemaDNG subfolder)",
        "dng_prep": "Preparing DNG...",
        "dng_running": "Exporting {name} → CinemaDNG sequence...",
        "dng_prog": "DNG {cur}/{total} ({pct:.0f}%)",
        "dng_done_short": "Done {cnt} DNGs",
        "dng_done_status": "Exported {cnt} CinemaDNG frames → {dir}",
        "dng_done_title": "Export Complete",
        "dng_done_msg": "Exported {cnt} DNG frames (with WAV) to:\n{dir}\n\nOpen output folder now?",
        "dng_fail_short": "Export Failed",
        "dng_fail_status": "DNG export failed: {err}",
        "dng_fail_title": "DNG Export Failed",
        "prev_pick": "Select ZVP_USB_*.RAW to preview frame 0",
        "prev_title": "{app} Frame 0 Preview — {name}",
        "prev_fail_title": "Preview Failed",
        "prev_bad_enc": "Preview only supports HW cRAW (enc=2), got enc={enc}",
        "prev_incomplete": "Incomplete frame 0 data in RAW file",
    },
}


def get_config_path() -> Path:
    appdata = os.environ.get("APPDATA")
    if appdata:
        return Path(appdata) / APP_NAME / "config.json"
    return Path.home() / f".{APP_NAME.lower()}" / "config.json"


def default_captures_dir() -> Path:
    if getattr(sys, "frozen", False):
        return Path(sys.executable).resolve().parent / "captures"
    return SCRIPT_DIR.parent / "captures"


def load_config() -> dict:
    p = get_config_path()
    try:
        if p.exists():
            data = json.loads(p.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                return data
    except Exception:
        pass
    return {}


def save_config(cfg: dict) -> None:
    p = get_config_path()
    try:
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")
    except Exception:
        pass


def decode_craw_preview(raw_path: Path, lang: str = "zh"):
    """解码 ZVP_USB_*.RAW 第 0 帧 (ARW2 cRAW enc=2) 为 PIL Image 预览。"""
    import numpy as np
    from PIL import Image

    tr = I18N.get(lang, I18N["zh"])
    with raw_path.open("rb") as f:
        hdr = parse_zcr1_header_bytes(f.read(EXP_HDR_BYTES))
        if hdr.enc_type != ZCR1_ENC_CRAW:
            raise RuntimeError(tr["prev_bad_enc"].format(enc=hdr.enc_type))
        frame = f.read(hdr.width * hdr.height)
        if len(frame) != hdr.width * hdr.height:
            raise RuntimeError(tr["prev_incomplete"])

    u = unpack_arw2_craw_to_u16_array(frame, hdr.width, hdr.height)
    fl = np.clip((u.astype(np.float32) - 512.0) / (16383.0 - 512.0), 0.0, 1.0)
    rgb = np.clip(
        np.stack(
            [
                fl[0::2, 0::2] * 1.6,
                0.5 * (fl[0::2, 1::2] + fl[1::2, 0::2]),
                fl[1::2, 1::2] * 1.5,
            ],
            axis=-1,
        )
        * 4.0,
        0.0,
        1.0,
    ) ** (1.0 / 2.2)
    return Image.fromarray((rgb * 255.0).astype(np.uint8), mode="RGB")


class ZvpUsbRecApp:
    """ZVP-Tool 主界面：支持中/英实时切换、握手与录制解耦、连续多段录制与 DNG 解包。"""

    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        cfg = load_config()
        self.lang = cfg.get("lang", "zh") if cfg.get("lang") in I18N else "zh"

        self.root.title(APP_NAME)
        self.root.geometry("760x600")
        self.root.minsize(720, 560)
        self.root.configure(bg=BG_ROOT)

        saved_out = cfg.get("out_dir") or str(default_captures_dir())
        self.out_dir = tk.StringVar(value=saved_out)
        self.max_frames = tk.StringVar(value=str(cfg.get("max_frames", "0")))
        self.conn_text = tk.StringVar(value="")
        self.banner_text = tk.StringVar(value="")
        self.status_text = tk.StringVar(value="")
        self.prog_text = tk.StringVar(value="")
        self.last_raw: Path | None = None

        self.var_frames = tk.StringVar(value="0")
        self.var_fps = tk.StringVar(value="0.00")
        self.var_mbs = tk.StringVar(value="0.00")
        self.var_drops = tk.StringVar(value="0")
        self.var_audio = tk.StringVar(value="0.0 KiB")
        self.var_elapsed = tk.StringVar(value="00:00.0")
        self.var_latency = tk.StringVar(value="copy - / usb -")

        # 动态 UI 文本引用（用于热切换语言）
        self._i18n_widgets: list[tuple[tk.Widget, str]] = []
        self._last_slots = 0
        self._last_mode_valid = False
        self._last_is_movie = True
        self._banner_key: tuple[str, dict] | None = None
        self._status_key: tuple[str, dict] = ("st_idle", {})
        self._usb_state = "none"

        # 线程状态机
        self.ui_q: queue.Queue = queue.Queue()
        self.cmd_q: queue.Queue = queue.Queue()
        self.stop_rec_evt = threading.Event()
        self.session_thread: threading.Thread | None = None
        self.connected = False
        self.recording = False
        self.exporting_dng = False
        self.closing = False

        self._configure_styles()
        self._build_ui()
        self._apply_language()
        self._poll_ui_queue()
        self._probe_usb_presence()

    def _t(self, key: str, **kwargs) -> str:
        tmpl = I18N[self.lang].get(key, key)
        return tmpl.format(**kwargs) if kwargs else tmpl

    def _bind_i18n(self, widget: tk.Widget, key: str) -> tk.Widget:
        self._i18n_widgets.append((widget, key))
        return widget

    def _configure_styles(self) -> None:
        style = ttk.Style(self.root)
        try:
            style.theme_use("clam")
        except Exception:
            pass
        style.configure(
            "Zvp.Horizontal.TProgressbar",
            troughcolor=BG_INPUT,
            background=ACCENT,
            bordercolor=BORDER,
            lightcolor=ACCENT,
            darkcolor=ACCENT,
        )

    def _build_ui(self) -> None:
        # 顶栏标题 + 语言切换 + 连接状态徽章
        self.hdr = tk.Frame(self.root, bg=BG_ROOT, padx=22, pady=14)
        self.hdr.pack(fill="x")
        title_box = tk.Frame(self.hdr, bg=BG_ROOT)
        title_box.pack(side="left")
        tk.Label(
            title_box, text=APP_NAME, bg=BG_ROOT, fg=FG_TEXT,
            font=("Microsoft YaHei UI", 18, "bold"),
        ).pack(side="left")
        self._bind_i18n(
            tk.Label(
                title_box, text="", bg=BG_ROOT, fg=FG_SUB,
                font=("Microsoft YaHei UI", 10),
            ),
            "subtitle",
        ).pack(side="left", pady=(6, 0))

        self.lbl_conn = tk.Label(
            self.hdr, textvariable=self.conn_text, bg=BG_CARD, fg=FG_SUB,
            font=("Microsoft YaHei UI", 9, "bold"), padx=12, pady=5,
            highlightthickness=1, highlightbackground=BORDER,
        )
        self.lbl_conn.pack(side="right")

        self.btn_lang = tk.Button(
            self.hdr, text="", command=self._toggle_lang,
            bg=BG_CARD, fg=ACCENT, activebackground=BORDER, activeforeground=ACCENT,
            relief="flat", padx=10, pady=4,
            font=("Microsoft YaHei UI", 9, "bold"),
            highlightthickness=1, highlightbackground=BORDER,
        )
        self.btn_lang.pack(side="right", padx=(0, 8))

        # 非视频档 / 握手异常醒目提示横幅（默认隐藏）
        self.banner = tk.Frame(
            self.root, bg=WARN_BG, padx=16, pady=8,
            highlightthickness=1, highlightbackground=ACCENT,
        )
        tk.Label(
            self.banner, textvariable=self.banner_text, bg=WARN_BG, fg=WARN_FG,
            font=("Microsoft YaHei UI", 10, "bold"), anchor="w",
        ).pack(fill="x")

        # 参数与模式卡片
        cfg = tk.Frame(
            self.root, bg=BG_CARD, padx=16, pady=12,
            highlightthickness=1, highlightbackground=BORDER,
        )
        cfg.pack(fill="x", padx=22, pady=(0, 10))

        r1 = tk.Frame(cfg, bg=BG_CARD)
        r1.pack(fill="x", pady=4)
        self._bind_i18n(
            tk.Label(r1, text="", width=11, anchor="w", bg=BG_CARD, fg=FG_SUB,
                     font=("Microsoft YaHei UI", 10)),
            "mode_label",
        ).pack(side="left")
        self._bind_i18n(self._chip(r1, "", active=True, disabled=False), "mode_pc").pack(side="left", padx=(0, 10))
        self._bind_i18n(self._chip(r1, "", active=False, disabled=True), "mode_ssd").pack(side="left")

        r2 = tk.Frame(cfg, bg=BG_CARD)
        r2.pack(fill="x", pady=4)
        self._bind_i18n(
            tk.Label(r2, text="", width=11, anchor="w", bg=BG_CARD, fg=FG_SUB,
                     font=("Microsoft YaHei UI", 10)),
            "spec_label",
        ).pack(side="left")
        self._bind_i18n(self._chip(r2, "", active=True, disabled=False), "spec_hd30").pack(side="left", padx=(0, 10))
        self._bind_i18n(self._chip(r2, "", active=False, disabled=True), "spec_49k").pack(side="left")

        r3 = tk.Frame(cfg, bg=BG_CARD)
        r3.pack(fill="x", pady=(8, 2))
        self._bind_i18n(
            tk.Label(r3, text="", width=11, anchor="w", bg=BG_CARD, fg=FG_SUB,
                     font=("Microsoft YaHei UI", 10)),
            "outdir_label",
        ).pack(side="left")
        tk.Entry(
            r3, textvariable=self.out_dir, bg=BG_INPUT, fg=FG_TEXT,
            insertbackground=FG_TEXT, relief="flat", font=("Consolas", 9),
        ).pack(side="left", fill="x", expand=True, padx=(0, 8), ipady=4)
        self._bind_i18n(
            tk.Button(r3, text="", command=self._pick_dir, bg=BG_INPUT, fg=FG_TEXT,
                      activebackground=BORDER, activeforeground=FG_TEXT, relief="flat",
                      padx=12, pady=3, font=("Microsoft YaHei UI", 9)),
            "browse",
        ).pack(side="left")

        r4 = tk.Frame(cfg, bg=BG_CARD)
        r4.pack(fill="x", pady=(6, 0))
        self._bind_i18n(
            tk.Label(r4, text="", width=11, anchor="w", bg=BG_CARD, fg=FG_SUB,
                     font=("Microsoft YaHei UI", 10)),
            "frames_label",
        ).pack(side="left")
        tk.Entry(
            r4, textvariable=self.max_frames, width=8, bg=BG_INPUT, fg=FG_TEXT,
            insertbackground=FG_TEXT, relief="flat", font=("Consolas", 10),
        ).pack(side="left", ipady=3)
        self._bind_i18n(
            tk.Label(r4, text="", bg=BG_CARD, fg=FG_SUB, font=("Microsoft YaHei UI", 9)),
            "frames_hint",
        ).pack(side="left")

        # 实时遥测仪表盘
        dash = tk.Frame(
            self.root, bg=BG_CARD, padx=16, pady=12,
            highlightthickness=1, highlightbackground=BORDER,
        )
        dash.pack(fill="x", padx=22, pady=(0, 10))
        metrics = [
            ("m_frames", self.var_frames, FG_TEXT),
            ("m_fps", self.var_fps, ACCENT),
            ("m_mbs", self.var_mbs, ACCENT_GREEN),
            ("m_drops", self.var_drops, FG_TEXT),
            ("m_audio", self.var_audio, FG_TEXT),
            ("m_elapsed", self.var_elapsed, FG_TEXT),
        ]
        for idx, (label_key, var, color) in enumerate(metrics):
            r, c = divmod(idx, 3)
            cell = tk.Frame(dash, bg=BG_ROOT, padx=12, pady=8)
            cell.grid(row=r, column=c, sticky="nsew", padx=5, pady=5)
            dash.columnconfigure(c, weight=1)
            self._bind_i18n(
                tk.Label(cell, text="", bg=BG_ROOT, fg=FG_SUB, font=("Microsoft YaHei UI", 9)),
                label_key,
            ).pack(anchor="w")
            tk.Label(cell, textvariable=var, bg=BG_ROOT, fg=color, font=("Consolas", 16, "bold")).pack(anchor="w")

        # 状态与 DNG 解包进度条
        info = tk.Frame(self.root, bg=BG_ROOT, padx=22)
        info.pack(fill="x", pady=(0, 4))
        tk.Label(
            info, textvariable=self.status_text, bg=BG_ROOT, fg=FG_SUB,
            font=("Microsoft YaHei UI", 9), anchor="w",
        ).pack(side="left", fill="x", expand=True)
        tk.Label(
            info, textvariable=self.var_latency, bg=BG_ROOT, fg=FG_DIS,
            font=("Consolas", 9),
        ).pack(side="right")

        prog_row = tk.Frame(self.root, bg=BG_ROOT, padx=22)
        prog_row.pack(fill="x", pady=(0, 8))
        self.progress = ttk.Progressbar(
            prog_row, mode="determinate", maximum=100, style="Zvp.Horizontal.TProgressbar",
        )
        self.progress.pack(side="left", fill="x", expand=True, padx=(0, 10))
        tk.Label(
            prog_row, textvariable=self.prog_text, width=18, anchor="e",
            bg=BG_ROOT, fg=ACCENT, font=("Consolas", 9),
        ).pack(side="right")

        # 主控制栏
        bar = tk.Frame(self.root, bg=BG_ROOT, padx=22, pady=10)
        bar.pack(fill="x")

        self.btn_connect = tk.Button(
            bar, text="", command=self._toggle_connect,
            bg=ACCENT_BLUE, fg="white", activebackground="#2563EB",
            activeforeground="white", relief="flat",
            font=("Microsoft YaHei UI", 11, "bold"), padx=18, pady=10,
        )
        self.btn_connect.pack(side="left")

        self.btn_rec = tk.Button(
            bar, text="", command=self._toggle_rec,
            bg=ACCENT_RED, fg="white", activebackground="#DC2626",
            activeforeground="white", disabledforeground="#9CA3AF", relief="flat",
            font=("Microsoft YaHei UI", 11, "bold"), padx=22, pady=10,
        )
        self.btn_rec.pack(side="left", padx=(10, 0))

        self._bind_i18n(
            tk.Button(bar, text="", command=self._open_out_dir,
                      bg=BG_CARD, fg=FG_TEXT, activebackground=BORDER, activeforeground=FG_TEXT,
                      relief="flat", padx=12, pady=10, font=("Microsoft YaHei UI", 10)),
            "btn_opendir",
        ).pack(side="right")

        self.btn_prev = self._bind_i18n(
            tk.Button(bar, text="", command=self._preview_last,
                      bg=BG_CARD, fg=FG_TEXT, activebackground=BORDER, activeforeground=FG_TEXT,
                      relief="flat", padx=12, pady=10, font=("Microsoft YaHei UI", 10)),
            "btn_preview",
        )
        self.btn_prev.pack(side="right", padx=(0, 8))

        self.btn_dng = self._bind_i18n(
            tk.Button(bar, text="", command=self._start_export_dng,
                      bg="#2A3441", fg=ACCENT, activebackground=BORDER, activeforeground=ACCENT,
                      disabledforeground=FG_DIS, relief="flat",
                      padx=14, pady=10, font=("Microsoft YaHei UI", 10, "bold")),
            "btn_dng",
        )
        self.btn_dng.pack(side="right", padx=(0, 8))

        self.root.protocol("WM_DELETE_WINDOW", self._on_close)

    def _chip(self, parent: tk.Widget, text: str, active: bool, disabled: bool) -> tk.Label:
        if disabled:
            bg, fg, bd = "#16191D", FG_DIS, "#23282F"
        elif active:
            bg, fg, bd = "#3A2A12", ACCENT, ACCENT
        else:
            bg, fg, bd = BG_INPUT, FG_TEXT, BORDER
        return tk.Label(
            parent, text=text, bg=bg, fg=fg, padx=14, pady=6,
            font=("Microsoft YaHei UI", 9, "bold" if active else "normal"),
            highlightthickness=1, highlightbackground=bd,
        )

    def _toggle_lang(self) -> None:
        self.lang = "en" if self.lang == "zh" else "zh"
        self._persist_prefs()
        self._apply_language()

    def _apply_language(self) -> None:
        self.btn_lang.configure(text=self._t("lang_btn"))
        for w, key in self._i18n_widgets:
            w.configure(text=self._t(key))
        self._refresh_conn_badge()
        self._sync_buttons()
        if self._banner_key is not None:
            k, kw = self._banner_key
            self._show_banner_text(self._t(k, **kw))
        else:
            self._show_banner_text("")
        sk, skw = self._status_key
        self.status_text.set(self._t(sk, **skw))

    def _set_status_key(self, key: str, **kwargs) -> None:
        self._status_key = (key, kwargs)
        self.status_text.set(self._t(key, **kwargs))

    def _set_banner_key(self, key: str | None, **kwargs) -> None:
        if key is None:
            self._banner_key = None
            self._show_banner_text("")
        else:
            self._banner_key = (key, kwargs)
            self._show_banner_text(self._t(key, **kwargs))

    def _show_banner_text(self, text: str) -> None:
        if text:
            self.banner_text.set(text)
            if not self.banner.winfo_ismapped():
                self.banner.pack(fill="x", padx=22, pady=(0, 10), after=self.hdr)
        else:
            if self.banner.winfo_ismapped():
                self.banner.pack_forget()

    def _refresh_conn_badge(self) -> None:
        if self.connected:
            if self._last_mode_valid and not self._last_is_movie:
                self.conn_text.set(self._t("conn_not_movie", slots=self._last_slots))
                self.lbl_conn.configure(fg=ACCENT, highlightbackground=ACCENT)
            else:
                self.conn_text.set(self._t("conn_ready", slots=self._last_slots))
                self.lbl_conn.configure(fg=ACCENT_GREEN, highlightbackground=ACCENT_GREEN)
        elif self._usb_state == "wait":
            self.conn_text.set(self._t("conn_wait"))
            self.lbl_conn.configure(fg=ACCENT, highlightbackground=ACCENT)
        elif self._usb_state == "err":
            self.conn_text.set(self._t("conn_err"))
            self.lbl_conn.configure(fg=ACCENT_RED, highlightbackground=ACCENT_RED)
        else:
            self.conn_text.set(self._t("conn_none"))
            self.lbl_conn.configure(fg=FG_SUB, highlightbackground=BORDER)

    def _sync_buttons(self) -> None:
        if self.recording:
            self.btn_connect.configure(state="disabled", text=self._t("btn_handshaked"), bg="#374151")
            self.btn_rec.configure(state="normal", text=self._t("btn_rec_stop"), bg="#374151")
        elif self.connected:
            self.btn_connect.configure(state="normal", text=self._t("btn_disconnect"), bg="#374151")
            self.btn_rec.configure(state="normal", text=self._t("btn_rec_start"), bg=ACCENT_RED)
        else:
            self.btn_connect.configure(state="normal", text=self._t("btn_connect"), bg=ACCENT_BLUE)
            self.btn_rec.configure(state="disabled", text=self._t("btn_rec_start"), bg="#2B3038")
        self.btn_dng.configure(state="disabled" if self.exporting_dng else "normal")

    def _persist_prefs(self) -> None:
        save_config({
            "lang": self.lang,
            "out_dir": self.out_dir.get().strip(),
            "max_frames": self.max_frames.get().strip() or "0",
        })

    def _pick_dir(self) -> None:
        d = filedialog.askdirectory(initialdir=self.out_dir.get() or str(default_captures_dir()))
        if d:
            self.out_dir.set(d)
            self._persist_prefs()

    def _open_out_dir(self) -> None:
        p = Path(self.out_dir.get().strip() or str(default_captures_dir()))
        p.mkdir(parents=True, exist_ok=True)
        if sys.platform == "win32":
            os.startfile(str(p))
        elif sys.platform == "darwin":
            subprocess.Popen(["open", str(p)])
        else:
            subprocess.Popen(["xdg-open", str(p)])

    def _probe_usb_presence(self) -> None:
        try:
            backend = get_libusb_backend()
            dev = usb.core.find(idVendor=SONY_VID, idProduct=PID_PC_REMOTE, backend=backend)
            self._usb_state = "wait" if dev is not None else "none"
        except Exception as exc:
            self._usb_state = "err"
            self.status_text.set(str(exc))
        self._refresh_conn_badge()

    def _toggle_connect(self) -> None:
        if self.connected:
            self.btn_connect.configure(state="disabled", text=self._t("btn_disconnecting"))
            self.btn_rec.configure(state="disabled")
            self.cmd_q.put(("disconnect",))
            return

        self.btn_connect.configure(state="disabled", text=self._t("btn_connecting"))
        self._set_status_key("st_connecting")
        self.cmd_q = queue.Queue()
        self.session_thread = threading.Thread(target=self._session_worker, daemon=True)
        self.session_thread.start()

    def _toggle_rec(self) -> None:
        if not self.connected:
            return
        if self.recording:
            self.stop_rec_evt.set()
            self.btn_rec.configure(state="disabled", text=self._t("btn_rec_stopping"))
            return

        try:
            limit = int(self.max_frames.get().strip() or "0")
            if limit < 0:
                raise ValueError
        except ValueError:
            messagebox.showerror(self._t("err_param_title"), self._t("err_frames_msg"))
            return

        out_dir = Path(self.out_dir.get().strip() or str(default_captures_dir()))
        out_dir.mkdir(parents=True, exist_ok=True)
        self._persist_prefs()

        self.stop_rec_evt.clear()
        self.recording = True
        self.var_frames.set("0")
        self.var_fps.set("0.00")
        self.var_mbs.set("0.00")
        self.var_drops.set("0")
        self.var_audio.set("0.0 KiB")
        self.var_elapsed.set("00:00.0")
        self.var_latency.set("copy - / usb -")
        self._sync_buttons()
        self.cmd_q.put(("start_rec", out_dir, limit))

    def _session_worker(self) -> None:
        dev = None
        intf_num = 0
        ep_in = 0
        ep_out = 0
        tid = 1
        started = False
        try:
            dev, intf_num, ep_in, ep_out = resolve_device_and_eps()
            usb.util.claim_interface(dev, intf_num)
            for _ in range(16):
                try:
                    dev.read(ep_in, 65536, timeout=150)
                except Exception:
                    break

            dev.write(ep_out, build_ptp_cmd(PTP_OP_GET_DEVICE_INFO, tid), timeout=5000)
            tid += 1
            read_ptp_container(dev, ep_in, 65536, 5000)
            read_ptp_container(dev, ep_in, 1024, 5000)

            start_info = send_ptp_info_cmd(dev, ep_out, ep_in, ZVP_OP_START, tid, 5000, 3, 0)
            tid += 1
            started = True
            flags = int(start_info.get("flags", 0))
            slots = int(start_info.get("craw_slots", 0))
            mode_valid = bool(flags & INFO_FLAG_MODE_VALID)
            is_movie = bool(flags & INFO_FLAG_MOVIE_HD30P) if mode_valid else True
            self.ui_q.put(("connected", slots, mode_valid, is_movie, flags))

            while True:
                cmd = self.cmd_q.get()
                if cmd[0] == "disconnect":
                    break
                if cmd[0] == "start_rec":
                    _, out_dir, max_frames = cmd
                    tid = self._run_one_clip(dev, ep_out, ep_in, tid, out_dir, max_frames)
        except BaseException as exc:
            self.ui_q.put(("session_err", str(exc)))
        finally:
            if dev is not None:
                if started:
                    try:
                        send_ptp_info_cmd(dev, ep_out, ep_in, ZVP_OP_STOP, tid, 5000, 1)
                    except Exception:
                        pass
                try:
                    usb.util.release_interface(dev, intf_num)
                    usb.util.dispose_resources(dev)
                except Exception:
                    pass
            self.ui_q.put(("disconnected",))

    def _run_one_clip(
        self,
        dev,
        ep_out: int,
        ep_in: int,
        tid: int,
        out_dir: Path,
        max_frames: int,
    ) -> int:
        stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
        raw_path = out_dir / f"ZVP_USB_{stamp}.RAW"
        wav_path = out_dir / f"ZVP_USB_{stamp}.WAV"
        rec_started = False
        captured_frames = 0
        captured_audio = 0
        last_drops = 0
        meta_w, meta_h, meta_enc, meta_fbytes = 2016, 1134, ZVP_ENC_CRAW, 0
        raw_f = None
        wav_f = None
        io_q: queue.Queue = queue.Queue(maxsize=48)
        io_err: list[BaseException] = []

        def disk_worker() -> None:
            try:
                while True:
                    item = io_q.get()
                    if item is None:
                        io_q.task_done()
                        break
                    kind, data = item
                    if kind == "raw" and raw_f is not None:
                        raw_f.write(data)
                    elif kind == "wav" and wav_f is not None:
                        wav_f.write(data)
                    io_q.task_done()
            except BaseException as exc:
                io_err.append(exc)

        io_thread = threading.Thread(target=disk_worker, daemon=True)
        err_msg: str | None = None
        try:
            rc_info = send_ptp_info_cmd(dev, ep_out, ep_in, ZVP_OP_REC_CTRL, tid, 5000, 1, 0)
            tid += 1
            if rc_info["dma_size"] == 0:
                raise RuntimeError(self._t("err_0909"))
            rec_started = True
            flags = int(rc_info.get("flags", 0))
            if (flags & INFO_FLAG_MODE_VALID) and not (flags & INFO_FLAG_MOVIE_HD30P):
                self.ui_q.put(("banner_key", "warn_not_movie_rec"))

            raw_f = raw_path.open("wb", buffering=4 * 1024 * 1024)
            raw_f.write(b"\x00" * ZCR1_HDR_BYTES)
            wav_f = wav_path.open("wb", buffering=256 * 1024)
            wav_f.write(build_wav_header(0))
            io_thread.start()

            self.ui_q.put(("status_key", "st_recording", {"name": raw_path.name}))
            t_start = time.perf_counter()
            t_last_ui = t_start
            total_bytes = 0
            warned_no_frame = False

            while not self.stop_rec_evt.is_set():
                if io_err:
                    raise io_err[0]
                if max_frames > 0 and captured_frames >= max_frames:
                    break
                dev.write(ep_out, build_ptp_cmd(ZVP_OP_PULL_BATCH, tid, 4, 35), timeout=5000)
                cur_tid = tid
                tid += 1
                dlen, dtype, _, _, payload = read_ptp_container(dev, ep_in, 1048576, 5000)
                if dtype != PTP_TYPE_DATA or dlen < 12 + 52:
                    raise RuntimeError(self._t("err_0907_data", t=dtype, l=dlen))
                _, rtype, rcode, rtid = struct.unpack_from(
                    "<IHHI", read_ptp_container(dev, ep_in, 1024, 5000)[4], 0
                )
                if rtype != PTP_TYPE_RESP or rcode != PTP_RESP_OK or rtid != cur_tid:
                    raise RuntimeError(self._t("err_0907_resp", c=rcode))

                c_ms, u_ms = 0, 0
                for hdr, f_slice, a_slice in parse_zvuf_batch_payload(payload, 12):
                    (_, _, _, w, h, enc_type, _, drop_seq, _, _, frame_bytes, audio_bytes, lflags) = hdr
                    last_drops = drop_seq
                    c_ms = (lflags >> 8) & 0xFF
                    u_ms = (lflags >> 16) & 0xFF
                    if w > 0 and h > 0:
                        meta_w, meta_h, meta_enc = w, h, enc_type
                    if frame_bytes > 0 and enc_type == ZVP_ENC_CRAW:
                        io_q.put(("raw", f_slice))
                        meta_fbytes = frame_bytes
                        captured_frames += 1
                        total_bytes += frame_bytes
                        if max_frames > 0 and captured_frames >= max_frames:
                            if audio_bytes > 0:
                                io_q.put(("wav", a_slice))
                                captured_audio += audio_bytes
                                total_bytes += audio_bytes
                            break
                    if audio_bytes > 0:
                        io_q.put(("wav", a_slice))
                        captured_audio += audio_bytes
                        total_bytes += audio_bytes

                now = time.perf_counter()
                dt = max(now - t_start, 1e-3)
                if not warned_no_frame and captured_frames == 0 and dt >= 2.0:
                    warned_no_frame = True
                    self.ui_q.put(("banner_key", "warn_no_frame_2s"))
                elif captured_frames > 0 and warned_no_frame:
                    warned_no_frame = False
                    self.ui_q.put(("banner_key", None))

                if (now - t_last_ui) >= 0.12:
                    t_last_ui = now
                    self.ui_q.put((
                        "stats",
                        captured_frames,
                        captured_frames / dt,
                        (total_bytes / 1_000_000.0) / dt,
                        last_drops,
                        captured_audio,
                        dt,
                        c_ms,
                        u_ms,
                    ))
        except BaseException as exc:
            err_msg = str(exc)
        finally:
            if rec_started:
                try:
                    send_ptp_info_cmd(dev, ep_out, ep_in, ZVP_OP_REC_CTRL, tid, 5000, 0, 0)
                    tid += 1
                except Exception:
                    pass
            if io_thread.is_alive():
                io_q.put(None)
                io_thread.join(timeout=10.0)
            if raw_f is not None:
                if captured_frames > 0 and meta_fbytes > 0:
                    raw_f.seek(0)
                    raw_f.write(build_zcr1_header(meta_w, meta_h, meta_enc, meta_fbytes, captured_frames, last_drops))
                    raw_f.flush()
                raw_f.close()
            if wav_f is not None:
                if captured_audio > 0:
                    wav_f.seek(0)
                    wav_f.write(build_wav_header(captured_audio))
                    wav_f.flush()
                wav_f.close()
            if captured_frames == 0 and raw_path.exists():
                raw_path.unlink()
            if captured_audio == 0 and wav_path.exists():
                wav_path.unlink()
            self.ui_q.put(("clip_done", raw_path, captured_frames, last_drops, captured_audio, err_msg))
        return tid

    def _poll_ui_queue(self) -> None:
        try:
            while True:
                msg = self.ui_q.get_nowait()
                kind = msg[0]
                if kind == "status_key":
                    self._set_status_key(msg[1], **msg[2])
                elif kind == "banner_key":
                    self._set_banner_key(msg[1])
                elif kind == "connected":
                    _, slots, mode_valid, is_movie, _ = msg
                    self.connected = True
                    self._last_slots = slots
                    self._last_mode_valid = mode_valid
                    self._last_is_movie = is_movie
                    if mode_valid and not is_movie:
                        self._set_banner_key("warn_not_movie_hs")
                        self._set_status_key("st_not_movie")
                    else:
                        self._set_banner_key(None)
                        self._set_status_key("st_ready", slots=slots)
                    self._refresh_conn_badge()
                    self._sync_buttons()
                elif kind == "session_err":
                    self._set_status_key("st_sess_err", err=msg[1])
                    self._banner_key = None
                    self._show_banner_text(f"⚠ {msg[1]}")
                elif kind == "disconnected":
                    self.connected = False
                    self.recording = False
                    self._set_banner_key(None)
                    self._sync_buttons()
                    self._probe_usb_presence()
                elif kind == "stats":
                    _, fr, fps, mbs, drops, aud, dt, c_ms, u_ms = msg
                    mins = int(dt // 60)
                    secs = dt - mins * 60
                    self.var_frames.set(str(fr))
                    self.var_fps.set(f"{fps:.2f}")
                    self.var_mbs.set(f"{mbs:.2f}")
                    self.var_drops.set(str(drops))
                    self.var_audio.set(f"{aud / 1024.0:.1f} KiB")
                    self.var_elapsed.set(f"{mins:02d}:{secs:04.1f}")
                    self.var_latency.set(f"copy {c_ms}ms / usb {u_ms}ms")
                elif kind == "clip_done":
                    _, raw_path, fr, drops, aud, err = msg
                    self.recording = False
                    self._sync_buttons()
                    if err:
                        self._set_status_key("st_rec_err", err=err)
                    elif fr > 0:
                        self.last_raw = raw_path
                        self.var_frames.set(str(fr))
                        self.var_drops.set(str(drops))
                        self.var_audio.set(f"{aud / 1024.0:.1f} KiB")
                        self._set_status_key("st_clip_done", name=raw_path.name, fr=fr, drops=drops)
                    else:
                        self._set_status_key("st_no_frame")
                elif kind == "dng_prog":
                    _, cur, total = msg
                    pct = cur * 100.0 / max(1, total)
                    self.progress["value"] = pct
                    self.prog_text.set(self._t("dng_prog", cur=cur, total=total, pct=pct))
                elif kind == "dng_done":
                    _, seq_dir, cnt, err = msg
                    self.exporting_dng = False
                    self._sync_buttons()
                    if err:
                        self.prog_text.set(self._t("dng_fail_short"))
                        self._set_status_key("dng_fail_status", err=err)
                        messagebox.showerror(self._t("dng_fail_title"), err)
                    else:
                        self.progress["value"] = 100
                        self.prog_text.set(self._t("dng_done_short", cnt=cnt))
                        self._set_status_key("dng_done_status", cnt=cnt, dir=seq_dir)
                        if messagebox.askyesno(
                            self._t("dng_done_title"),
                            self._t("dng_done_msg", cnt=cnt, dir=seq_dir),
                        ):
                            if sys.platform == "win32":
                                os.startfile(str(seq_dir))
                            elif sys.platform == "darwin":
                                subprocess.Popen(["open", str(seq_dir)])
                            else:
                                subprocess.Popen(["xdg-open", str(seq_dir)])
        except queue.Empty:
            pass
        if not self.closing:
            self.root.after(80, self._poll_ui_queue)

    def _start_export_dng(self) -> None:
        if self.exporting_dng:
            return
        raw_path = self.last_raw if (self.last_raw and self.last_raw.exists()) else None
        picked = filedialog.askopenfilename(
            title=self._t("dng_pick_raw"),
            initialdir=str(raw_path.parent) if raw_path else self.out_dir.get(),
            initialfile=raw_path.name if raw_path else "",
            filetypes=[("ZVP RAW", "*.RAW *.raw"), ("All", "*.*")],
        )
        if not picked:
            return
        src = Path(picked)
        out_base = filedialog.askdirectory(
            title=self._t("dng_pick_out"),
            initialdir=str(src.parent),
        )
        if not out_base:
            return
        self.exporting_dng = True
        self.progress["value"] = 0
        self.prog_text.set(self._t("dng_prep"))
        self._set_status_key("dng_running", name=src.name)
        self._sync_buttons()
        threading.Thread(
            target=self._dng_worker,
            args=(src, Path(out_base)),
            daemon=True,
        ).start()

    def _dng_worker(self, src: Path, out_base: Path) -> None:
        try:
            with src.open("rb") as f:
                hdr = parse_zcr1_header_bytes(f.read(EXP_HDR_BYTES))

            def on_prog(cur: int, total: int) -> None:
                self.ui_q.put(("dng_prog", cur, total))

            seq_dir, cnt = export_cinemadng_sequence(
                src, hdr, out_base, cfa="RGGB", progress_cb=on_prog,
            )
            self.ui_q.put(("dng_done", seq_dir, cnt, None))
        except BaseException as exc:
            self.ui_q.put(("dng_done", out_base, 0, str(exc)))

    def _preview_last(self) -> None:
        if not self.last_raw or not self.last_raw.exists():
            p = filedialog.askopenfilename(
                title=self._t("prev_pick"),
                initialdir=self.out_dir.get(),
                filetypes=[("ZVP RAW", "*.RAW *.raw"), ("All", "*.*")],
            )
            if not p:
                return
            self.last_raw = Path(p)
        try:
            from PIL import ImageTk

            img = decode_craw_preview(self.last_raw, lang=self.lang)
            img.thumbnail((1008, 567))
            win = tk.Toplevel(self.root)
            win.title(self._t("prev_title", app=APP_NAME, name=self.last_raw.name))
            win.configure(bg=BG_ROOT)
            photo = ImageTk.PhotoImage(img)
            lbl = tk.Label(win, image=photo, bg=BG_ROOT)
            lbl.image = photo
            lbl.pack(padx=10, pady=10)
        except Exception as exc:
            messagebox.showerror(self._t("prev_fail_title"), str(exc))

    def _on_close(self) -> None:
        self.closing = True
        self._persist_prefs()
        if self.recording:
            self.stop_rec_evt.set()
        if self.connected:
            self.cmd_q.put(("disconnect",))
        if self.session_thread is not None and self.session_thread.is_alive():
            self.session_thread.join(timeout=3.0)
        self.root.destroy()


def main() -> int:
    root = tk.Tk()
    ZvpUsbRecApp(root)
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
