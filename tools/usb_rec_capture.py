#!/usr/bin/env python3
"""
Sony ZV-E10 PC Remote (054C:0D97) USB 3.2 实时 RAW + 48kHz 音频外录落盘工具 (Stage B Step B3)。

功能:
  1. 通过 0x9F03 接管相机共享环消费端 (并可选远程切换为 ARM_2K cRAW 或 RAW_W0 模式)，零 SD 卡写入;
  2. 通过 0x9F05 实时拉取 ZVUF 帧包 (48B 元数据 + 48kHz 16-bit 立体声 PCM + RAW 帧主体);
  3. 实时流式写入电脑 SSD，生成与 tools/decode_zcr1_raw.py 完全兼容的 4KB 头对齐 .RAW (ZCR1) + .WAV。

用法示例:
  uv run --with pyusb --with libusb-package python tools/usb_rec_capture.py --mode 2k
  uv run --with pyusb --with libusb-package python tools/usb_rec_capture.py --mode w0 --stop-idle
  uv run --with pyusb --with libusb-package python tools/usb_rec_capture.py --frames 30
"""

from __future__ import annotations

import argparse
from datetime import datetime
from pathlib import Path
import queue
import struct
import sys
import threading
import time
import usb.core
import usb.util

SONY_VID = 0x054C
PID_PC_REMOTE = 0x0D97

PTP_TYPE_CMD = 1
PTP_TYPE_DATA = 2
PTP_TYPE_RESP = 3

PTP_OP_GET_DEVICE_INFO = 0x1001
PTP_RESP_OK = 0x2001

ZVP_OP_INFO = 0x9F01
ZVP_OP_START = 0x9F03
ZVP_OP_STOP = 0x9F04
ZVP_OP_PULL = 0x9F05
ZVP_OP_PULL_BATCH = 0x9F07
ZVP_OP_REC_CTRL = 0x9F09

ZVP_BENCH_MAGIC = 0x4255565A  # "ZVUB"
ZVP_FRAME_MAGIC = 0x4655565A  # "ZVUF"
ZCR1_MAGIC = b"ZCR1"
ZCR1_HDR_BYTES = 4096

ZVP_ENC_BAYER16 = 1
ZVP_ENC_CRAW = 2
ZVP_ENC_BAYER12_PACKED = 12
ZVP_START_FLAG_PACK12 = 1 << 0
ZVP_START_SHIFT_OFFSET = 8
ZVP_INFO_FLAG_PACK12 = 1 << 4

MODE_MAP = {
    "keep": 0,
    "2k": 2,
    "w0": 3,
}


def get_libusb_backend():
    try:
        import libusb_package

        backend = libusb_package.get_libusb1_backend()
        if backend is not None:
            return backend
    except ImportError:
        pass
    return None


def build_ptp_cmd(opcode: int, tid: int, *params: int) -> bytes:
    total_len = 12 + 4 * len(params)
    pkt = bytearray(total_len)
    struct.pack_into("<IHHI", pkt, 0, total_len, PTP_TYPE_CMD, opcode, tid)
    for i, val in enumerate(params):
        struct.pack_into("<I", pkt, 12 + i * 4, val & 0xFFFFFFFF)
    return bytes(pkt)


def read_ptp_container(
    dev: usb.core.Device, ep_in: int, read_block: int, timeout_ms: int
) -> tuple[int, int, int, int, bytes | memoryview]:
    first = dev.read(ep_in, read_block, timeout=timeout_ms)
    if len(first) < 12:
        raise RuntimeError(f"PTP 容器头过短: {len(first)} B")
    total_len, ctype, code, tid = struct.unpack_from("<IHHI", first, 0)
    if total_len < 12:
        raise RuntimeError(f"非法 PTP 容器长度: {total_len}")
    if len(first) >= total_len:
        return total_len, ctype, code, tid, memoryview(first)[:total_len]

    buf = bytearray(total_len)
    received = len(first)
    buf[:received] = first
    mv = memoryview(buf)
    zero_reads = 0
    while received < total_len:
        want = total_len - received
        read_sz = max(read_block, ((want + 1023) // 1024) * 1024) if want < read_block else read_block
        chunk = dev.read(ep_in, read_sz, timeout=timeout_ms)
        if not chunk:
            zero_reads += 1
            if zero_reads >= 4:
                raise RuntimeError(
                    f"PTP 容器提前结束 (连续空包 {zero_reads} 次): 已收 {received}/{total_len} B"
                )
            continue
        zero_reads = 0
        n = min(len(chunk), want)
        mv[received : received + n] = chunk[:n]
        received += n
    return total_len, ctype, code, tid, mv[:received]


def parse_zvuf_batch_payload(
    payload: bytes | memoryview, start_offset: int = 12
) -> list[tuple[tuple[int, ...], bytes | memoryview, bytes | memoryview]]:
    """解包同一 PTP DATA 容器内的 1..N 个连续 ZVUF 帧及增量音频切片。"""
    mv = payload if isinstance(payload, memoryview) else memoryview(payload)
    total_len = len(mv)
    pos = start_offset
    items: list[tuple[tuple[int, ...], bytes | memoryview, bytes | memoryview]] = []
    if total_len < start_offset + 52:
        return items

    while pos + 52 <= total_len:
        hdr = struct.unpack_from("<13I", mv, pos)
        fmagic = hdr[0]
        if fmagic != ZVP_FRAME_MAGIC:
            raise RuntimeError(f"ZVUF 魔数异常: 0x{fmagic:08X} @ offset={pos}")
        frame_bytes = hdr[10]
        audio_bytes = hdr[11]
        layout_flags = hdr[12]
        pos += 52
        if pos + frame_bytes + audio_bytes > total_len:
            raise RuntimeError(
                f"ZVUF 载荷越界: pos={pos}, frame={frame_bytes}, audio={audio_bytes}, total={total_len}"
            )
        if (layout_flags & 1) != 0:
            f_slice = mv[pos : pos + frame_bytes] if frame_bytes > 0 else b""
            pos += frame_bytes
            a_slice = mv[pos : pos + audio_bytes] if audio_bytes > 0 else b""
            pos += audio_bytes
        else:
            a_slice = mv[pos : pos + audio_bytes] if audio_bytes > 0 else b""
            pos += audio_bytes
            f_slice = mv[pos : pos + frame_bytes] if frame_bytes > 0 else b""
            pos += frame_bytes
        items.append((hdr, f_slice, a_slice))
    return items


def send_ptp_info_cmd(
    dev: usb.core.Device,
    ep_out: int,
    ep_in: int,
    opcode: int,
    tid: int,
    timeout_ms: int,
    *params: int,
) -> dict[str, int]:
    dev.write(ep_out, build_ptp_cmd(opcode, tid, *params), timeout=timeout_ms)
    dlen, dtype, _, _, dbytes = read_ptp_container(dev, ep_in, 65536, timeout_ms)
    if dtype == PTP_TYPE_RESP:
        raise RuntimeError(f"指令 0x{opcode:04X} 返回 RESP 0x{struct.unpack_from('<H', dbytes, 6)[0]:04X}")
    if dtype != PTP_TYPE_DATA or dlen < 36:
        raise RuntimeError(f"指令 0x{opcode:04X} DATA 格式异常: type={dtype}, len={dlen}")
    _, rtype, rcode, _ = struct.unpack_from("<IHHI", read_ptp_container(dev, ep_in, 1024, timeout_ms)[4], 0)
    if rtype != PTP_TYPE_RESP or rcode != PTP_RESP_OK:
        raise RuntimeError(f"指令 0x{opcode:04X} RESP 异常: type={rtype}, code=0x{rcode:04X}")
    magic, dma_size, max_chunk, craw_slots, craw_stride, flags = struct.unpack_from("<6I", dbytes, 12)
    if magic != ZVP_BENCH_MAGIC:
        raise RuntimeError(f"指令 0x{opcode:04X} 魔数不匹配: 0x{magic:08X}")
    return {
        "dma_size": dma_size,
        "max_chunk": max_chunk,
        "craw_slots": craw_slots,
        "craw_stride": craw_stride,
        "flags": flags,
    }


def build_zcr1_header(
    width: int,
    height: int,
    enc_type: int,
    frame_bytes: int,
    frame_count: int,
    drop_count: int,
) -> bytes:
    page = bytearray(ZCR1_HDR_BYTES)
    bpp = 12 if enc_type in (2, ZVP_ENC_BAYER12_PACKED) else 16
    page[:4] = ZCR1_MAGIC
    struct.pack_into(
        "<11I",
        page,
        4,
        1,
        width,
        height,
        bpp,
        enc_type,
        24000,
        1001,
        frame_bytes,
        frame_count,
        drop_count,
        1,  # flags: USB 3.2 live stream
    )
    return bytes(page)


def build_wav_header(pcm_bytes: int, sample_rate: int = 48000, channels: int = 2, bits: int = 16) -> bytes:
    byte_rate = sample_rate * channels * (bits // 8)
    block_align = channels * (bits // 8)
    riff_size = 36 + pcm_bytes
    return struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        riff_size,
        b"WAVE",
        b"fmt ",
        16,
        1,
        channels,
        sample_rate,
        byte_rate,
        block_align,
        bits,
        b"data",
        pcm_bytes,
    )


def resolve_device_and_eps():
    backend = get_libusb_backend()
    dev = usb.core.find(idVendor=SONY_VID, idProduct=PID_PC_REMOTE, backend=backend)
    if dev is None:
        raise RuntimeError("未检测到 ZV-E10 PC Remote (054C:0D97)，请确认相机已切到 [电脑遥控] 模式。")

    cfg = dev.get_active_configuration()
    target_intf = None
    for intf in cfg:
        if intf.bInterfaceClass == 6:
            target_intf = intf
            break
    if target_intf is None:
        target_intf = cfg[(0, 0)]

    ep_in = None
    ep_out = None
    for ep in target_intf:
        ep_type = usb.util.endpoint_type(ep.bmAttributes)
        if ep_type == usb.util.ENDPOINT_TYPE_BULK:
            direction = usb.util.endpoint_direction(ep.bEndpointAddress)
            if direction == usb.util.ENDPOINT_IN and ep_in is None:
                ep_in = ep.bEndpointAddress
            elif direction == usb.util.ENDPOINT_OUT and ep_out is None:
                ep_out = ep.bEndpointAddress
    if ep_in is None or ep_out is None:
        raise RuntimeError("未找到 Bulk IN/OUT 端点")
    return dev, target_intf.bInterfaceNumber, ep_in, ep_out


def main() -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")

    parser = argparse.ArgumentParser(description="ZV-E10 PC Remote (054C:0D97) USB 3.2 实时外录工具")
    parser.add_argument(
        "--mode",
        choices=("keep", "2k", "w0"),
        default="2k",
        help="启动相机端捕获模式: 2k=2K 12-bit cRAW (默认), w0=全幅 W0 16-bit RAW, keep=沿用相机当前设置",
    )
    parser.add_argument("--out-dir", type=Path, default=Path("captures"), help="落盘输出目录 (默认 ./captures)")
    parser.add_argument("--frames", type=int, default=0, help="最多采集帧数 (0=不限，直到按 Ctrl+C 或触发停录)")
    parser.add_argument("--duration", type=float, default=0.0, help="最长运行秒数 (0=不限)")
    parser.add_argument("--stop-idle", action="store_true", help="采集过视频帧后，相机停录且队列排空即自动结束")
    parser.add_argument("--read-block", type=int, default=1048576, help="libusb 单次读块大小 (默认 1 MiB)")
    parser.add_argument("--timeout-ms", type=int, default=5000, help="USB 读写超时 (ms)")
    parser.add_argument("--batch-frames", type=int, default=4, help="单次批量拉取最大帧数 (1=单帧 0x9F05, 2..8=批量 0x9F07)")
    parser.add_argument("--wait-ms", type=int, default=35, help="批处理无可用帧时相机端等待上限 (ms)")
    parser.add_argument("--pack12", action="store_true", help="开启相机端 12-bit 紧密打包 (2px->3B，仅对 W0 Bayer 生效，可省 25%% 带宽)")
    parser.add_argument("--rshift", type=int, choices=(0, 2, 4), default=0, help="12-bit 打包右移位数 (0=低12位, 2=14->12位, 4=高12位)")
    parser.add_argument("--keep-mode", action="store_true", help="退出时不切回 BYPASS 模式")
    parser.add_argument("--auto-rec", action="store_true", help="通过 0x9F09 自动启停 W0 录制 (免按机身REC键，零SD卡接触)")
    parser.add_argument("--uncomp", action="store_true", help="配合 --mode w0 --auto-rec 使用无压 12-bit Bayer (默认硬件 cRAW)")
    args = parser.parse_args()

    dev, intf_num, ep_in, ep_out = resolve_device_and_eps()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    raw_path = args.out_dir / f"ZVP_USB_{stamp}.RAW"
    wav_path = args.out_dir / f"ZVP_USB_{stamp}.WAV"

    usb.util.claim_interface(dev, intf_num)
    tid = 1
    captured_frames = 0
    captured_audio = 0
    last_drops = 0
    meta_w, meta_h, meta_enc, meta_fbytes = 1920, 1088, 2, 0
    raw_f = None
    wav_f = None
    auto_rec_started = False
    io_q: queue.Queue | None = None
    io_err: list[BaseException] = []
    io_thread: threading.Thread | None = None

    def disk_worker():
        try:
            while True:
                item = io_q.get()
                if item is None:
                    io_q.task_done()
                    break
                kind, data = item
                if kind == "raw":
                    raw_f.write(data)
                elif kind == "wav":
                    wav_f.write(data)
                io_q.task_done()
        except BaseException as exc:
            io_err.append(exc)

    try:
        # 0. 排空上次会话可能遗留的 PTP IN 包 (如未读完的 STOP 响应), 防止后续响应错位
        for _ in range(16):
            try:
                dev.read(ep_in, 65536, timeout=200)
            except Exception:
                break

        # 1. 原厂 PTP 握手触发 DMA 初始化
        dev.write(ep_out, build_ptp_cmd(PTP_OP_GET_DEVICE_INFO, tid), timeout=args.timeout_ms)
        tid += 1
        read_ptp_container(dev, ep_in, 65536, args.timeout_ms)
        read_ptp_container(dev, ep_in, 1024, args.timeout_ms)

        # 2. 启动 USB 流式消费接管
        start_p1 = 0
        if args.pack12:
            start_p1 = ZVP_START_FLAG_PACK12 | ((int(args.rshift) & 0xF) << ZVP_START_SHIFT_OFFSET)
        start_info = send_ptp_info_cmd(
            dev, ep_out, ep_in, ZVP_OP_START, tid, args.timeout_ms, MODE_MAP[args.mode], start_p1
        )
        tid += 1
        if args.pack12 and (start_info["flags"] & ZVP_INFO_FLAG_PACK12) == 0:
            raise RuntimeError("相机当前固件尚未支持 --pack12 12-bit 打包，请先升级并重启相机插件。")
        print(
            f"[USB Rec] 已接管共享环 (mode={args.mode}, pack12={args.pack12}, rshift={args.rshift}): "
            f"DMA={start_info['dma_size']/1048576:.1f} MiB, "
            f"slots={start_info['craw_slots']}, stride={start_info['craw_stride']:,} B, flags=0x{start_info['flags']:X}"
        )
        print(f"[USB Rec] 目标文件: {raw_path} (+ {wav_path})")
        auto_rec_started = False
        auto_rec_started = False
        if args.auto_rec:
            rc_info = send_ptp_info_cmd(
                dev, ep_out, ep_in, ZVP_OP_REC_CTRL, tid, args.timeout_ms, 1, 1 if args.uncomp else 0
            )
            tid += 1
            if rc_info["dma_size"] == 0:
                raise RuntimeError("0x9F09 REC_START 失败：请确认相机已处于视频档且 mode=w0 (LIRO RAW_W0)")
            auto_rec_started = True
            print(f"[USB Rec] 已通过 0x9F09 启动 pure-USB 录制 ({'UNCOMP12' if args.uncomp else 'HW cRAW 1B/px'})，零 SD 卡接触！")
        else:
            print("[等待触发] 请在相机上按下录像键 (REC) 或触发连拍；按 Ctrl+C 停止保存...")

        raw_f = raw_path.open("wb", buffering=4 * 1024 * 1024)
        raw_f.write(b"\x00" * ZCR1_HDR_BYTES)
        wav_f = wav_path.open("wb", buffering=256 * 1024)
        wav_f.write(build_wav_header(0))

        io_q = queue.Queue(maxsize=32)
        io_thread = threading.Thread(target=disk_worker, daemon=True)
        io_thread.start()

        t_start = time.perf_counter()
        t_rec_start = None
        t_last_log = t_start
        saw_recording = False
        total_stream_bytes = 0
        use_batch = args.batch_frames > 1
        req_batch = max(1, min(8, int(args.batch_frames)))
        req_wait_ms = max(0, min(100, int(args.wait_ms)))

        while True:
            if io_err:
                raise io_err[0]
            if args.duration > 0.0 and (time.perf_counter() - t_start) >= args.duration:
                print("\n[USB Rec] 达到设定时长上限，正在定稿保存...")
                break
            if args.frames > 0 and captured_frames >= args.frames:
                print(f"\n[USB Rec] 已采集满 {captured_frames} 帧，正在定稿保存...")
                break

            if use_batch:
                cmd_op = ZVP_OP_PULL_BATCH
                cmd_pkt = build_ptp_cmd(cmd_op, tid, req_batch, req_wait_ms)
            else:
                cmd_op = ZVP_OP_PULL
                cmd_pkt = build_ptp_cmd(cmd_op, tid)

            dev.write(ep_out, cmd_pkt, timeout=args.timeout_ms)
            cur_tid = tid
            tid += 1

            dlen, dtype, _, _, payload = read_ptp_container(dev, ep_in, args.read_block, args.timeout_ms)
            if use_batch and dtype == PTP_TYPE_RESP:
                # 兼容旧版未实现 0x9F07 的插件：原厂 libptp 直接回复 RESP (0x2005 等) 而无 DATA 阶段
                print("\n[USB Rec] 相机插件不支持批处理 0x9F07，自动降级为单帧 0x9F05")
                use_batch = False
                continue

            if dtype != PTP_TYPE_DATA or dlen < 12 + 52:
                raise RuntimeError(f"0x{cmd_op:04X} DATA 包异常: type={dtype}, len={dlen}")
            _, rtype, rcode, rtid = struct.unpack_from("<IHHI", read_ptp_container(dev, ep_in, 1024, args.timeout_ms)[4], 0)
            if rtype != PTP_TYPE_RESP or rcode != PTP_RESP_OK or rtid != cur_tid:
                raise RuntimeError(f"0x{cmd_op:04X} RESP 异常: type={rtype}, code=0x{rcode:04X}")

            zvuf_items = parse_zvuf_batch_payload(payload, 12)
            batch_frames_got = 0
            batch_audio_got = 0
            last_hdr = None

            for hdr, f_slice, a_slice in zvuf_items:
                last_hdr = hdr
                (
                    _fmagic,
                    rec_state,
                    liro_mode,
                    w,
                    h,
                    enc_type,
                    frame_seq,
                    drop_seq,
                    write_seq,
                    slot_count,
                    frame_bytes,
                    audio_bytes,
                    layout_flags,
                ) = hdr

                last_drops = drop_seq
                if w > 0 and h > 0:
                    meta_w, meta_h, meta_enc = w, h, enc_type

                # 若刚接入时存在上一次录制遗留在共享环中的旧待机帧（或切换模式前的编码类型残留），先自动排空丢弃
                if args.uncomp:
                    expect_w0_enc = ZVP_ENC_BAYER12_PACKED if args.pack12 else ZVP_ENC_BAYER16
                else:
                    expect_w0_enc = ZVP_ENC_CRAW
                stale_w0 = args.mode == "w0" and enc_type != expect_w0_enc
                stale_idle = not saw_recording and rec_state == 0 and frame_bytes > 0
                if stale_w0 or stale_idle:
                    continue

                if frame_bytes > 0:
                    if t_rec_start is None:
                        t_rec_start = time.perf_counter()
                        print(
                            f"\n[开始记录] 分辨率={w}x{h} enc=0x{enc_type:X} "
                            f"frame_bytes={frame_bytes:,} B slots={slot_count} liro_mode={liro_mode} "
                            f"proto={'BATCH' if use_batch else 'SINGLE'}"
                        )
                    io_q.put(("raw", f_slice))
                    meta_fbytes = frame_bytes
                    captured_frames += 1
                    batch_frames_got += 1
                    total_stream_bytes += frame_bytes
                    saw_recording = True
                    if args.frames > 0 and captured_frames >= args.frames:
                        if audio_bytes > 0:
                            io_q.put(("wav", a_slice))
                            captured_audio += audio_bytes
                            batch_audio_got += audio_bytes
                            total_stream_bytes += audio_bytes
                        break
                elif rec_state != 0:
                    saw_recording = True

                if audio_bytes > 0:
                    io_q.put(("wav", a_slice))
                    captured_audio += audio_bytes
                    batch_audio_got += audio_bytes
                    total_stream_bytes += audio_bytes

            if last_hdr is not None:
                (
                    _fmagic,
                    rec_state,
                    liro_mode,
                    _w,
                    _h,
                    _enc,
                    frame_seq,
                    drop_seq,
                    write_seq,
                    slot_count,
                    _fb,
                    _ab,
                    layout_flags,
                ) = last_hdr
            else:
                rec_state, liro_mode, frame_seq, drop_seq, write_seq, slot_count, layout_flags = (
                    0,
                    0,
                    0,
                    0,
                    0,
                    0,
                    0,
                )

            now = time.perf_counter()
            if (now - t_last_log) >= 0.5:
                t_last_log = now
                if t_rec_start is not None:
                    dt = max(now - t_rec_start, 1e-3)
                    fps = captured_frames / dt
                    mb_s = (total_stream_bytes / 1_000_000.0) / dt
                    c_ms = (layout_flags >> 8) & 0xFF
                    u_ms = (layout_flags >> 16) & 0xFF
                    print(
                        f"\r[录制中] frames={captured_frames} seq={frame_seq}/{write_seq} "
                        f"rate={fps:.2f} fps | {mb_s:.2f} MB/s | drops={drop_seq} | audio={captured_audio/1024:.1f} KiB | copy={c_ms}ms usb={u_ms}ms   ",
                        end="",
                        flush=True,
                    )
                else:
                    print(
                        f"\r[待机监听] liro_mode={liro_mode} rec_state={rec_state} write_seq={write_seq} slots={slot_count}   ",
                        end="",
                        flush=True,
                    )

            if args.stop_idle and saw_recording and rec_state == 0 and batch_frames_got == 0 and captured_frames > 0:
                print("\n[USB Rec] 检测到相机停录且环形队列已排空，自动定稿...")
                break

            if not use_batch and batch_frames_got == 0 and batch_audio_got == 0:
                time.sleep(0.004)

    except KeyboardInterrupt:
        print("\n[USB Rec] 收到中断信号，正在回填头并安全停止相机接管...")
    finally:
        if io_q is not None and io_thread is not None:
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

        # 若一帧都没采到则清理空占位文件
        if captured_frames == 0 and raw_path.exists():
            raw_path.unlink()
        if captured_audio == 0 and wav_path.exists():
            wav_path.unlink()

        if auto_rec_started:
            try:
                send_ptp_info_cmd(dev, ep_out, ep_in, ZVP_OP_REC_CTRL, tid, args.timeout_ms, 0, 0)
                tid += 1
            except Exception:
                pass
        try:
            send_ptp_info_cmd(
                dev, ep_out, ep_in, ZVP_OP_STOP, tid, args.timeout_ms, 0 if args.keep_mode else 1
            )
        except Exception:
            pass
        usb.util.release_interface(dev, intf_num)
        usb.util.dispose_resources(dev)

    print(
        f"[完成] 采集汇总: frames={captured_frames}, drops={last_drops}, audio={captured_audio:,} B"
    )
    if captured_frames > 0:
        print(f"       RAW 文件: {raw_path}")
        if meta_enc == 1:
            print("       导出 CinemaDNG 序列命令:")
            print(f'       uv run --with numpy python tools/export_zcr1_media.py "{raw_path}" --format dng')
        elif meta_enc == 2:
            print(f"       已保存 ZV-E10 硬件 cRAW (encType=2, ARW2 32B/块, {meta_w}x{meta_h}, 1.0 B/px, 4KB ZCR1 头对齐)")
        elif meta_enc == 0x59565955:
            print("       导出无损 4:2:2 AVI (+WAV) 命令:")
            print(f'       uv run --with numpy python tools/export_zcr1_media.py "{raw_path}" --format avi')
        print("       快速预览解码命令:")
        print(f'       uv run --with pillow --with numpy python tools/decode_zcr1_raw.py "{raw_path}" --all')
    if captured_audio > 0:
        print(f"       WAV 文件: {wav_path}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"\n[错误] {exc}", file=sys.stderr)
        raise SystemExit(1)
