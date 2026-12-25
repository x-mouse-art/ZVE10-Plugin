#!/usr/bin/env python3
"""
PC 端只读 USB 设备、协商速率与端点描述体检工具（阶段 B Step B1）。

用途：
  在不向相机发送任何控制命令或写操作的前提下，枚举连接的 Sony 设备（默认 VID=0x054C），
  打印 bcdUSB、实际协商的物理链路速度（Full / High / SuperSpeed 5Gbps）、
  所有 Configuration / Interface / Endpoint 参数及 SuperSpeed Companion (0x30) 突发能力，
  并据此评估是否满足 2K cRAW / 未压缩 Bayer USB 外录带宽需求。

用法示例：
  uv run --with pyusb --with libusb-package python tools/probe_usb_endpoints.py
  uv run --with pyusb --with libusb-package python tools/probe_usb_endpoints.py --all
"""
from __future__ import annotations

import argparse
import sys
from typing import Any

import libusb_package
import usb.core
import usb.util

SONY_VID = 0x054C

SPEED_MAP: dict[int, tuple[str, float]] = {
    0: ("Unknown", 0.0),
    1: ("Low-Speed (1.5 Mbps)", 0.1),
    2: ("Full-Speed (12 Mbps)", 1.0),
    3: ("High-Speed (480 Mbps)", 40.0),
    4: ("SuperSpeed (5 Gbps / USB 3.2 Gen 1)", 380.0),
    5: ("SuperSpeed+ (10 Gbps / USB 3.2 Gen 2)", 800.0),
}

EP_TYPE_MAP: dict[int, str] = {
    usb.util.ENDPOINT_TYPE_CTRL: "CTRL",
    usb.util.ENDPOINT_TYPE_ISO: "ISOCH",
    usb.util.ENDPOINT_TYPE_BULK: "BULK",
    usb.util.ENDPOINT_TYPE_INTR: "INT",
}


def safe_read_string(dev: usb.core.Device, index: int) -> str:
    """安全读取 USB 字符串描述符，Windows 未绑定 libusbK 时静默降级返回空字符串。"""
    if not index:
        return ""
    try:
        return usb.util.get_string(dev, index) or ""
    except Exception:
        return ""


def parse_ss_companion_descriptors(extra: bytes | list[int] | None) -> list[tuple[int, int, int]]:
    """
    解析 SuperSpeed Endpoint Companion Descriptor (bLength=6, bDescriptorType=0x30)。
    返回 [(bMaxBurst, bmAttributes, wBytesPerInterval), ...]。
    """
    if not extra:
        return []
    raw = bytes(extra)
    results: list[tuple[int, int, int]] = []
    pos = 0
    while pos + 2 <= len(raw):
        dlen = raw[pos]
        dtype = raw[pos + 1]
        if dlen < 2 or pos + dlen > len(raw):
            break
        if dtype == 0x30 and dlen >= 6:
            max_burst = raw[pos + 2]
            bm_attr = raw[pos + 3]
            bytes_per_iv = raw[pos + 4] | (raw[pos + 5] << 8)
            results.append((max_burst, bm_attr, bytes_per_iv))
        pos += dlen
    return results


def get_device_speed_code(dev: usb.core.Device, backend: Any) -> int:
    """兼容不同 pyusb 版本获取 libusb 设备链路速度代码。"""
    spd = getattr(dev, "speed", None)
    if isinstance(spd, int) and spd in SPEED_MAP:
        return spd
    try:
        lib = getattr(backend, "lib", None)
        ctx_dev = getattr(getattr(dev, "_ctx", None), "dev", None)
        if lib is not None and ctx_dev is not None and hasattr(lib, "libusb_get_device_speed"):
            return int(lib.libusb_get_device_speed(ctx_dev))
    except Exception:
        pass
    return 0


def format_bcd(val: int) -> str:
    major = (val >> 8) & 0xFF
    minor = (val >> 4) & 0xF
    sub = val & 0xF
    return f"0x{val:04X} (USB {major:x}.{minor:x}{'' if sub == 0 else str(sub)})"


def print_bandwidth_assessment(speed_code: int, has_bulk_in: bool, has_iso_in: bool) -> None:
    """结合协商链路速度与端点类型输出 ZV-E10 外录可行性提示。"""
    _, est_mbps = SPEED_MAP.get(speed_code, ("Unknown", 0.0))
    print("  [外录带宽评估]")
    if speed_code >= 4:
        print(f"    - 物理链路为 SuperSpeed（典型可用净吞吐 ~150–380 MB/s）。")
        print("    - 足以承载 2K 16-bit Bayer (~108 MB/s) / 12-bit 打包 (~78 MB/s) / cRAW (~26–36 MB/s)。")
        if has_bulk_in:
            print("    - 检测到 Bulk IN 端点：无损重传有保障，最适合承载高可靠性 RAW 帧流。")
        elif has_iso_in:
            print("    - 仅检测到 Isoch IN 端点：需按 UVC 同步带宽切片，无丢包重传。")
    elif speed_code == 3:
        print("    - 当前枚举速度仅为 USB 2.0 High-Speed (480 Mbps，有效净吞吐约 ~35–42 MB/s)。")
        print("    - 不足以直接传输 16-bit 未压缩 2K (~108 MB/s)，但可承载 RdcW0 硬件压缩 cRAW (~26–36 MB/s) 或低帧率测试。")
        print("    - 如需跑满 5 Gbps，请核查线缆是否为 USB 3.x 全针脚线及相机当前 USB 模式描述符。")
    else:
        print("    - 未能获取高速链路状态（可能受限于 Windows 驱动权限或 USB 1.x）。")


def inspect_device(dev: usb.core.Device, backend: Any) -> None:
    """只读打印单个 USB 设备的描述符、链路速率与全部端点信息。"""
    vid = int(dev.idVendor)
    pid = int(dev.idProduct)
    bcd_usb = int(getattr(dev, "bcdUSB", 0))
    spd_code = get_device_speed_code(dev, backend)
    spd_name, _ = SPEED_MAP.get(spd_code, (f"Code({spd_code})", 0.0))

    mfg = safe_read_string(dev, getattr(dev, "iManufacturer", 0))
    prod = safe_read_string(dev, getattr(dev, "iProduct", 0))
    serial = safe_read_string(dev, getattr(dev, "iSerialNumber", 0))
    label = " ".join(x for x in (mfg, prod) if x) or "未读取到字符串描述符"

    print(f"\n=== USB 设备 {vid:04X}:{pid:04X} (bus={getattr(dev, 'bus', '?')}, addr={getattr(dev, 'address', '?')}) ===")
    print(f"  设备名称 : {label}" + (f" [SN: {serial}]" if serial else ""))
    print(f"  协议版本 : {format_bcd(bcd_usb)}")
    print(f"  链路速率 : {spd_name}")

    has_bulk_in = False
    has_iso_in = False

    try:
        configs = list(dev)
    except Exception as exc:
        print(f"  [提示] 无法读取配置描述符 ({exc})。")
        print("  -> 在 Windows 上通常是因为当前 PID 使用了系统默认驱动而未安装 libusbK/WinUSB。")
        print("  -> 请检查设备当前处于相机哪种 USB 模式，并确认已对对应 VID:PID 执行过 Zadig (libusbK) 只读查看或改在其它模式下验证。")
        return

    for cfg in configs:
        print(f"  Configuration {cfg.bConfigurationValue} (bmAttributes=0x{cfg.bmAttributes:02X}, MaxPower={cfg.bMaxPower * 2}mA)")
        for intf in cfg:
            cls_info = f"class=0x{intf.bInterfaceClass:02X}/0x{intf.bInterfaceSubClass:02X}/0x{intf.bInterfaceProtocol:02X}"
            print(f"    Interface {intf.bInterfaceNumber} Alt {intf.bAlternateSetting} ({cls_info}, eps={intf.bNumEndpoints})")
            for ep in intf:
                ep_addr = int(ep.bEndpointAddress)
                direction = "IN " if usb.util.endpoint_direction(ep_addr) == usb.util.ENDPOINT_IN else "OUT"
                ep_type_id = usb.util.endpoint_type(ep.bmAttributes)
                ep_type = EP_TYPE_MAP.get(ep_type_id, f"TYPE({ep_type_id})")
                max_pkt = int(ep.wMaxPacketSize) & 0x7FF
                mult = ((int(ep.wMaxPacketSize) >> 11) & 0x3) + 1
                if direction == "IN " and ep_type == "BULK":
                    has_bulk_in = True
                if direction == "IN " and ep_type == "ISOCH":
                    has_iso_in = True

                ss_info = parse_ss_companion_descriptors(getattr(ep, "extra_descriptors", None))
                ss_str = ""
                if ss_info:
                    mb, bm, bpi = ss_info[0]
                    ss_str = f" | SS Companion: bMaxBurst={mb} ({mb + 1} pkts), bmAttr=0x{bm:02X}, bytesPerIv={bpi}"
                extra_mult = f" x{mult}" if ep_type in ("ISOCH", "INT") and mult > 1 else ""
                print(
                    f"      EP 0x{ep_addr:02X} [{direction} {ep_type:5s}] maxPkt={max_pkt}{extra_mult}B bInterval={ep.bInterval}{ss_str}"
                )

    if vid == SONY_VID:
        print_bandwidth_assessment(spd_code, has_bulk_in, has_iso_in)


def main() -> int:
    parser = argparse.ArgumentParser(description="只读枚举 Sony ZV-E10 USB 协商速率与端点能力")
    parser.add_argument("--vid", type=lambda s: int(s, 0), default=SONY_VID, help="过滤目标 VID (默认 0x054C)")
    parser.add_argument("--all", action="store_true", help="列出所有 USB 设备，不限制 VID")
    args = parser.parse_args()

    backend = libusb_package.get_libusb1_backend()
    if backend is None:
        print("[错误] 无法加载 libusb_package 后端，请确认依赖安装完整。", file=sys.stderr)
        return 1

    find_kwargs: dict[str, Any] = {"find_all": True, "backend": backend}
    if not args.all:
        find_kwargs["idVendor"] = args.vid

    try:
        devs = list(usb.core.find(**find_kwargs) or [])
    except Exception as exc:
        print(f"[错误] USB 枚举失败: {exc}", file=sys.stderr)
        return 1

    if not devs:
        target = "任何 USB 设备" if args.all else f"VID=0x{args.vid:04X} (Sony) 设备"
        print(f"[未发现] 当前未检测到 {target}。")
        print("下一步实机只读排查指引：")
        print("  1. 用支持 USB 3.x 数据传输的 Type-C 线连接 ZV-E10 到电脑直连口；")
        print("  2. 分别在相机菜单切换以下模式后运行本脚本，对比链路速度与端点：")
        print("     - 大容量存储 (Mass Storage)")
        print("     - 电脑遥控 (PC Remote)")
        print("     - USB 流式传输 (USB Streaming)")
        print("  3. 若在设备管理器看到相机但脚本无法打开描述符，可在 Zadig 中确认对应模式的驱动状态（或先传 `--all` 检查）。")
        return 0

    print(f"共检测到 {len(devs)} 个匹配设备（只读查询模式，不发送业务指令）：")
    for dev in devs:
        inspect_device(dev, backend)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
