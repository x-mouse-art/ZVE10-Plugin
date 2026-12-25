#!/usr/bin/env python3
"""
Sony ZV-E10 PC Remote (054C:0D97) USB 3.2 纯内存推流吞吐压测工具 (Stage B Step B2)。

用法:
  uv run --with pyusb --with libusb-package python tools/bench_usb_rec.py
  uv run --with pyusb --with libusb-package python tools/bench_usb_rec.py --mb 128
  uv run --with pyusb --with libusb-package python tools/bench_usb_rec.py --info-only

前置条件:
  1. 相机菜单: Setup -> USB Connection -> PC Remote (054C:0D97)
  2. 相机当前运行的插件已包含 zvp_usb_rec (可通过 Mass Storage 模式临时注入 build-arm/libzve10plugin.so)
"""

from __future__ import annotations

import argparse
import struct
import sys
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
PTP_RESP_OP_NOT_SUPPORTED = 0x2005

ZVP_OP_INFO = 0x9F01
ZVP_OP_BENCH = 0x9F02
ZVP_BENCH_MAGIC = 0x4255565A  # "ZVUB"


def get_libusb_backend():
    try:
        import libusb_package

        backend = libusb_package.get_libusb1_backend()
        if backend is not None:
            return backend
    except ImportError:
        pass
    return None


def speed_name(speed: int | None) -> str:
    return {
        1: "LowSpeed (1.5 Mbps)",
        2: "FullSpeed (12 Mbps)",
        3: "HighSpeed (480 Mbps)",
        4: "SuperSpeed (5 Gbps)",
        5: "SuperSpeed+ (10 Gbps)",
    }.get(speed or 0, f"Unknown({speed})")


def build_ptp_cmd(opcode: int, tid: int, *params: int) -> bytes:
    total_len = 12 + 4 * len(params)
    pkt = bytearray(total_len)
    struct.pack_into("<IHHI", pkt, 0, total_len, PTP_TYPE_CMD, opcode, tid)
    for i, val in enumerate(params):
        struct.pack_into("<I", pkt, 12 + i * 4, val & 0xFFFFFFFF)
    return bytes(pkt)


def read_ptp_container(
    dev: usb.core.Device,
    ep_in: int,
    read_block: int,
    timeout_ms: int,
    discard_payload: bool = False,
) -> tuple[int, int, int, int, bytes, float]:
    """
    读取完整 PTP 容器。
    若 discard_payload=True，则仅保留前 64 字节用于协议校验，避免高吞吐压测时 Python 内存拷贝失真。
    返回: (total_len, ctype, code, tid, head_bytes, elapsed_sec)
    """
    t0 = time.perf_counter()
    first = bytes(dev.read(ep_in, read_block, timeout=timeout_ms))
    if len(first) < 12:
        raise RuntimeError(f"PTP 容器头过短: {len(first)} B")

    total_len, ctype, code, tid = struct.unpack_from("<IHHI", first, 0)
    if total_len < 12:
        raise RuntimeError(f"非法 PTP 容器长度: {total_len}")

    received = len(first)
    if discard_payload:
        head = first[:64]
        while received < total_len:
            want = min(read_block, total_len - received)
            # 对齐到 1024 上取整以兼容 libusb 批量包结束语义
            want_aligned = ((want + 1023) // 1024) * 1024
            chunk = dev.read(ep_in, max(read_block, want_aligned), timeout=timeout_ms)
            if not chunk:
                break
            received += len(chunk)
        elapsed = time.perf_counter() - t0
        return total_len, ctype, code, tid, head, elapsed

    buf = bytearray(first)
    while len(buf) < total_len:
        chunk = dev.read(ep_in, read_block, timeout=timeout_ms)
        if not chunk:
            break
        buf.extend(chunk)
    elapsed = time.perf_counter() - t0
    return total_len, ctype, code, tid, bytes(buf), elapsed


def find_pc_remote_device(backend):
    dev = usb.core.find(idVendor=SONY_VID, idProduct=PID_PC_REMOTE, backend=backend)
    if dev is None:
        raise RuntimeError(
            "未检测到 PC Remote 设备 (054C:0D97)。\n"
            "请确认：\n"
            "  1. 相机电源已开启，且菜单 [设置 -> USB连接] 已切为 [电脑遥控 (PC Remote)]；\n"
            "  2. 使用支持 USB 3.x 的 Type-C 数据线直连电脑。"
        )
    return dev


def resolve_bulk_endpoints(dev: usb.core.Device) -> tuple[int, int, int]:
    cfg = dev.get_active_configuration()
    target_intf = None
    for intf in cfg:
        if intf.bInterfaceClass == 6:  # Still Image / PTP
            target_intf = intf
            break
    if target_intf is None:
        target_intf = cfg[(0, 0)]

    ep_in = None
    ep_out = None
    for ep in target_intf:
        direction = usb.util.endpoint_direction(ep.bEndpointAddress)
        ep_type = usb.util.endpoint_type(ep.bmAttributes)
        if ep_type == usb.util.ENDPOINT_TYPE_BULK:
            if direction == usb.util.ENDPOINT_IN and ep_in is None:
                ep_in = ep.bEndpointAddress
            elif direction == usb.util.ENDPOINT_OUT and ep_out is None:
                ep_out = ep.bEndpointAddress

    if ep_in is None or ep_out is None:
        raise RuntimeError("未能在接口中找到成对的 Bulk IN/OUT 端点")
    return target_intf.bInterfaceNumber, ep_in, ep_out


def send_get_device_info(
    dev: usb.core.Device, ep_out: int, ep_in: int, tid: int, timeout_ms: int
) -> None:
    cmd = build_ptp_cmd(PTP_OP_GET_DEVICE_INFO, tid)
    dev.write(ep_out, cmd, timeout=timeout_ms)
    dlen, dtype, dcode, dtid, _, _ = read_ptp_container(dev, ep_in, 65536, timeout_ms)
    rlen, rtype, rcode, rtid, _, _ = read_ptp_container(dev, ep_in, 1024, timeout_ms)
    print(
        f"[PTP Init] GetDeviceInfo(0x1001): DATA len={dlen} type={dtype} code=0x{dcode:04X} | "
        f"RESP len={rlen} type={rtype} code=0x{rcode:04X} tid={rtid}"
    )


def query_zvp_info(
    dev: usb.core.Device, ep_out: int, ep_in: int, tid: int, timeout_ms: int
) -> dict[str, int]:
    cmd = build_ptp_cmd(ZVP_OP_INFO, tid)
    dev.write(ep_out, cmd, timeout=timeout_ms)

    try:
        len1, type1, code1, _, payload1, _ = read_ptp_container(
            dev, ep_in, 65536, timeout_ms
        )
    except usb.core.USBTimeoutError as exc:
        raise RuntimeError(
            "查询 0x9F01 超时：相机当前运行的固件/插件可能未启用 zvp_usb_rec 钩子。\n"
            "请先在 Mass Storage (054C:0D95) 模式下将 build-arm/libzve10plugin.so 临时加载到相机，再切回 PC Remote。"
        ) from exc

    if type1 == PTP_TYPE_RESP:
        raise RuntimeError(
            f"相机返回 PTP 响应码 0x{code1:04X}（未返回 DATA 载荷），可能尚未加载 zvp_usb_rec 新版插件。"
        )
    if type1 != PTP_TYPE_DATA or len1 < 36:
        raise RuntimeError(f"0x9F01 返回格式异常: type={type1}, code=0x{code1:04X}, len={len1}")

    rlen, rtype, rcode, _, _, _ = read_ptp_container(dev, ep_in, 1024, timeout_ms)
    if rtype != PTP_TYPE_RESP or rcode != PTP_RESP_OK:
        raise RuntimeError(f"0x9F01 响应阶段异常: type={rtype}, code=0x{rcode:04X}, len={rlen}")

    magic, dma_size, max_chunk, craw_slots, craw_stride, flags = struct.unpack_from(
        "<6I", payload1, 12
    )
    if magic != ZVP_BENCH_MAGIC:
        raise RuntimeError(f"0x9F01 魔数不匹配: 0x{magic:08X} (期望 0x{ZVP_BENCH_MAGIC:08X})")

    return {
        "dma_size": dma_size,
        "max_chunk": max_chunk,
        "craw_slots": craw_slots,
        "craw_stride": craw_stride,
        "flags": flags,
    }


def run_bench(
    dev: usb.core.Device,
    ep_out: int,
    ep_in: int,
    tid: int,
    mb: int,
    req_chunk: int,
    read_block: int,
    timeout_ms: int,
) -> None:
    print(f"\n[Bench] 启动纯内存推流压测: target={mb} MiB, req_chunk={req_chunk}, host_read_block={read_block}...")
    cmd = build_ptp_cmd(ZVP_OP_BENCH, tid, mb, req_chunk)
    dev.write(ep_out, cmd, timeout=timeout_ms)

    total_len, ctype, code, dtid, head, elapsed = read_ptp_container(
        dev, ep_in, read_block, timeout_ms, discard_payload=True
    )
    if ctype == PTP_TYPE_RESP:
        raise RuntimeError(f"0x9F02 被拒绝，返回 RESP=0x{code:04X}")
    if ctype != PTP_TYPE_DATA or code != ZVP_OP_BENCH:
        raise RuntimeError(f"0x9F02 DATA 包异常: type={ctype}, code=0x{code:04X}, tid={dtid}")

    rlen, rtype, rcode, _, _, _ = read_ptp_container(dev, ep_in, 1024, timeout_ms)
    if rtype != PTP_TYPE_RESP or rcode != PTP_RESP_OK:
        raise RuntimeError(f"0x9F02 RESP 异常: len={rlen}, type={rtype}, code=0x{rcode:04X}")

    payload_bytes = total_len - 12
    magic = struct.unpack_from("<I", head, 12)[0] if len(head) >= 16 else 0
    mib = payload_bytes / (1024.0 * 1024.0)
    mb_dec = payload_bytes / 1_000_000.0
    mib_s = mib / elapsed if elapsed > 0 else 0.0
    mb_s = mb_dec / elapsed if elapsed > 0 else 0.0
    gbps = (payload_bytes * 8.0) / (elapsed * 1_000_000_000.0) if elapsed > 0 else 0.0

    print(
        f"[Result] 接收完成: payload={payload_bytes:,} B ({mib:.2f} MiB), magic=0x{magic:08X}\n"
        f"         耗时={elapsed:.4f} s | 吞吐={mib_s:.2f} MiB/s ({mb_s:.2f} MB/s, {gbps:.3f} Gbps)"
    )


def main() -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")

    parser = argparse.ArgumentParser(description="ZV-E10 PC Remote (054C:0D97) USB 3.2 吞吐压测")
    parser.add_argument("--mb", type=int, default=64, help="压测数据量 (MiB, 1..256, 默认 64)")
    parser.add_argument("--chunk", type=int, default=0, help="请求相机单次 DMA 分块大小 (字节, 0=自动)")
    parser.add_argument(
        "--read-block",
        type=int,
        default=1048576,
        help="主机端单次 libusb bulk read 缓冲区大小 (默认 1 MiB)",
    )
    parser.add_argument("--timeout-ms", type=int, default=5000, help="单次 USB 读写超时 (ms)")
    parser.add_argument("--info-only", action="store_true", help="仅查询 0x9F01 状态，不运行吞吐压测")
    parser.add_argument("--no-devinfo", action="store_true", help="跳过前置 GetDeviceInfo(0x1001) 初始化")
    args = parser.parse_args()

    mb = max(1, min(256, args.mb))
    backend = get_libusb_backend()
    dev = find_pc_remote_device(backend)

    print(
        f"[USB] 已发现 ZV-E10 PC Remote (054C:0D97) | "
        f"速度={speed_name(getattr(dev, 'speed', None))} | "
        f"bcdUSB=0x{dev.bcdUSB:04X}"
    )

    intf_num, ep_in, ep_out = resolve_bulk_endpoints(dev)
    print(f"[USB] Interface={intf_num}, EP_IN=0x{ep_in:02X}, EP_OUT=0x{ep_out:02X}")

    usb.util.claim_interface(dev, intf_num)
    try:
        tid = 1
        if not args.no_devinfo:
            send_get_device_info(dev, ep_out, ep_in, tid, args.timeout_ms)
            tid += 1

        info = query_zvp_info(dev, ep_out, ep_in, tid, args.timeout_ms)
        tid += 1
        print(
            f"[Info 0x9F01] DMA={info['dma_size']:,} B ({info['dma_size']/1024:.1f} KiB), "
            f"max_chunk={info['max_chunk']:,} B, "
            f"cRAW_ring={info['craw_slots']}x{info['craw_stride']:,} B, "
            f"flags=0x{info['flags']:X}"
        )

        if not args.info_only:
            run_bench(dev, ep_out, ep_in, tid, mb, args.chunk, args.read_block, args.timeout_ms)
    finally:
        usb.util.release_interface(dev, intf_num)
        usb.util.dispose_resources(dev)

    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"[错误] {exc}", file=sys.stderr)
        raise SystemExit(1)
