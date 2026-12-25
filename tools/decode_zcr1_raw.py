#!/usr/bin/env python3
"""
PC 端 ZCR1 16-bit Bayer cRAW (.RAW) 解析、像素统计与快速 Bayer 预览解图工具。

用法示例：
  uv run --with pillow --with numpy python tools/decode_zcr1_raw.py ZVP00001.RAW
  uv run --with pillow --with numpy python tools/decode_zcr1_raw.py ZVP00001.RAW --all --out-dir out_preview
"""
from __future__ import annotations

import argparse
import struct
from pathlib import Path
from typing import NamedTuple

import numpy as np
from PIL import Image, ImageDraw

ZCR1_MAGIC = b"ZCR1"
ZCR1_HDR_BYTES = 4096
ZCR1_ENC_BAYER12_PACKED = 12
ZCR1_ENC_UYVY = 0x59565955  # "UYVY" little-endian FourCC

# 每种 Bayer 阵列在 2x2 胞元中的 (row_parity, col_parity) -> 通道 (0=R, 1=G, 2=B)
BAYER_PATTERNS: dict[str, tuple[tuple[int, int], tuple[int, int]]] = {
    "RGGB": ((0, 1), (1, 2)),
    "BGGR": ((2, 1), (1, 0)),
    "GRBG": ((1, 0), (2, 1)),
    "GBRG": ((1, 2), (0, 1)),
}


class Zcr1Header(NamedTuple):
    magic: bytes
    version: int
    width: int
    height: int
    bpp: int
    enc_type: int
    fps_num: int
    fps_den: int
    frame_bytes: int
    frame_count: int
    drop_count: int
    flags: int


def parse_zcr1_header(raw_bytes: bytes) -> Zcr1Header:
    """解析 4KB ZCR1 容器头部前 48 字节元数据。"""
    if len(raw_bytes) < 48:
        raise ValueError(f"文件过小 ({len(raw_bytes)} bytes)，无法解析 ZCR1 头部")
    magic = raw_bytes[:4]
    if magic != ZCR1_MAGIC:
        raise ValueError(f"魔数不匹配: 期望 {ZCR1_MAGIC!r}，实际 {magic!r}")
    fields = struct.unpack("<11I", raw_bytes[4:48])
    return Zcr1Header(magic, *fields)


def compute_stats(img_u16: np.ndarray) -> dict[str, float | int]:
    """统计 16-bit 原始像素分布特征，辅助判断有效位深与数据有效性。"""
    flat = img_u16.astype(np.float64)
    total = int(img_u16.size)
    nonzero = int(np.count_nonzero(img_u16))
    gt_4095 = int(np.count_nonzero(img_u16 > 4095))
    gt_16383 = int(np.count_nonzero(img_u16 > 16383))
    p1, p50, p99 = np.percentile(flat, [1.0, 50.0, 99.0])
    return {
        "min": int(img_u16.min()),
        "max": int(img_u16.max()),
        "mean": float(flat.mean()),
        "p1": float(p1),
        "p50": float(p50),
        "p99": float(p99),
        "nonzero_pct": 100.0 * nonzero / max(total, 1),
        "gt4095_pct": 100.0 * gt_4095 / max(total, 1),
        "gt16383_pct": 100.0 * gt_16383 / max(total, 1),
    }


def stretch_to_u8(arr: np.ndarray, black: float, white: float, gamma: float = 2.2) -> np.ndarray:
    """将线性浮点图像做黑白点归一化与 sRGB 近似 Gamma 映射为 uint8。"""
    span = max(white - black, 1.0)
    norm = np.clip((arr - black) / span, 0.0, 1.0)
    if gamma > 0.0 and gamma != 1.0:
        norm = np.power(norm, 1.0 / gamma)
    return (norm * 255.0 + 0.5).astype(np.uint8)


def demosaic_bilinear(bayer_u16: np.ndarray, pattern: str) -> np.ndarray:
    """轻量级 2x2 偶数降采样拼色（兼顾防混叠与 4 种 Bayer 快速肉眼校验）。"""
    h, w = bayer_u16.shape
    h2, w2 = (h // 2) * 2, (w // 2) * 2
    src = bayer_u16[:h2, :w2].astype(np.float32)
    pat = BAYER_PATTERNS[pattern]

    rgb = np.zeros((h2 // 2, w2 // 2, 3), dtype=np.float32)
    counts = np.zeros(3, dtype=np.float32)
    for dr in range(2):
        for dc in range(2):
            ch = pat[dr][dc]
            rgb[:, :, ch] += src[dr::2, dc::2]
            counts[ch] += 1.0
    for ch in range(3):
        rgb[:, :, ch] /= max(counts[ch], 1.0)

    # 简单百分位黑点 + 灰世界白平衡，便于直接查看自然色调
    black = float(np.percentile(rgb, 1.0))
    rgb_sub = np.maximum(rgb - black, 0.0)
    means = np.maximum(np.mean(rgb_sub, axis=(0, 1)), 1e-3)
    gains = means[1] / means
    rgb_wb = rgb_sub * gains[None, None, :]
    white = float(np.percentile(rgb_wb, 99.5))
    return stretch_to_u8(rgb_wb, 0.0, max(white, 1.0), gamma=2.2)


def decode_uyvy_to_rgb(raw_bytes: bytes, offset: int, width: int, height: int) -> np.ndarray:
    """将 UYVY (4:2:2: U0 Y0 V0 Y1) 像素块解码为 BT.709 RGB uint8 图像。"""
    w2 = (width // 2) * 2
    uyvy = np.frombuffer(raw_bytes, dtype=np.uint8, count=height * w2 * 2, offset=offset)
    uyvy = uyvy.reshape((height, w2 // 2, 4)).astype(np.float32)

    u = uyvy[:, :, 0] - 128.0
    y0 = uyvy[:, :, 1]
    v = uyvy[:, :, 2] - 128.0
    y1 = uyvy[:, :, 3]

    y = np.empty((height, w2), dtype=np.float32)
    y[:, 0::2] = y0
    y[:, 1::2] = y1

    u_full = np.repeat(u, 2, axis=1)
    v_full = np.repeat(v, 2, axis=1)

    # BT.709 Studio/Limited-range 近似矩阵 (16..235 Y -> 0..255 RGB)
    y_norm = (y - 16.0) * (255.0 / 219.0)
    r = y_norm + 1.79274 * v_full
    g = y_norm - 0.21325 * u_full - 0.53291 * v_full
    b = y_norm + 2.11240 * u_full

    rgb = np.stack([r, g, b], axis=-1)
    return np.clip(rgb + 0.5, 0.0, 255.0).astype(np.uint8)


def unpack_bayer12_to_u16(raw_bytes: bytes | bytearray | memoryview, offset: int, width: int, height: int) -> np.ndarray:
    """将小端 12-bit 紧密打包像素流 (2px -> 3B) 无损解包为 uint16 (height, width)。"""
    total_px = width * height
    need_bytes = (total_px * 3 + 1) // 2
    mv = memoryview(raw_bytes)[offset : offset + need_bytes]
    if len(mv) < need_bytes:
        raise ValueError(f"12-bit packed 载荷不足: {len(mv)} < {need_bytes}")
    pairs = total_px // 2
    out = np.empty(total_px, dtype=np.uint16)
    if pairs > 0:
        trips = np.frombuffer(mv[: pairs * 3], dtype=np.uint8).reshape((-1, 3)).astype(np.uint16)
        out[0 : pairs * 2 : 2] = trips[:, 0] | ((trips[:, 1] & 0x0F) << 8)
        out[1 : pairs * 2 : 2] = (trips[:, 1] >> 4) | (trips[:, 2] << 4)
    if total_px & 1:
        b0 = int(mv[pairs * 3])
        b1 = int(mv[pairs * 3 + 1])
        out[-1] = b0 | ((b1 & 0x0F) << 8)
    return out.reshape((height, width))


def decode_frame(
    raw_bytes: bytes,
    hdr: Zcr1Header,
    frame_idx: int,
    stride_override: int | None,
    out_dir: Path,
    stem: str,
) -> None:
    """提取并统计单帧数据，按编码格式自动输出 UYVY 真彩图或 Bayer 对比图。"""
    stride = stride_override or hdr.frame_bytes
    offset = ZCR1_HDR_BYTES + frame_idx * stride
    if hdr.enc_type == ZCR1_ENC_BAYER12_PACKED:
        need_bytes = (hdr.width * hdr.height * 3 + 1) // 2
    else:
        need_bytes = hdr.width * hdr.height * 2
    if offset + need_bytes > len(raw_bytes):
        raise ValueError(
            f"第 {frame_idx} 帧越界: offset={offset}, need={need_bytes}, file_size={len(raw_bytes)}"
        )

    out_dir.mkdir(parents=True, exist_ok=True)
    if hdr.enc_type == ZCR1_ENC_UYVY:
        rgb_u8 = decode_uyvy_to_rgb(raw_bytes, offset, hdr.width, hdr.height)
        uyvy_u8 = np.frombuffer(raw_bytes, dtype=np.uint8, count=need_bytes, offset=offset)
        y_ch = uyvy_u8[1::2]
        print(
            f"[Frame {frame_idx} UYVY] shape={hdr.width}x{hdr.height} offset=0x{offset:X} "
            f"Y[min={int(y_ch.min())} max={int(y_ch.max())} mean={float(y_ch.mean()):.1f}]"
        )
        rgb_path = out_dir / f"{stem}_f{frame_idx:03d}_rgb.png"
        Image.fromarray(rgb_u8, mode="RGB").save(rgb_path)
        print(f"  -> Saved {rgb_path}")
        return

    if hdr.enc_type == ZCR1_ENC_BAYER12_PACKED:
        frame_u16 = unpack_bayer12_to_u16(raw_bytes, offset, hdr.width, hdr.height)
    else:
        frame_u16 = np.frombuffer(
            raw_bytes, dtype="<u2", count=hdr.width * hdr.height, offset=offset
        ).reshape((hdr.height, hdr.width))

    stats = compute_stats(frame_u16)
    print(
        f"[Frame {frame_idx}] shape={hdr.width}x{hdr.height} offset=0x{offset:X} "
        f"min={stats['min']} max={stats['max']} mean={stats['mean']:.1f} "
        f"p1/50/99={stats['p1']:.0f}/{stats['p50']:.0f}/{stats['p99']:.0f} "
        f"nz={stats['nonzero_pct']:.2f}% >4095={stats['gt4095_pct']:.2f}% >16383={stats['gt16383_pct']:.2f}%"
    )

    out_dir.mkdir(parents=True, exist_ok=True)
    gray_u8 = stretch_to_u8(frame_u16.astype(np.float32), float(stats["p1"]), float(stats["p99"]), gamma=2.2)
    gray_path = out_dir / f"{stem}_f{frame_idx:03d}_gray.png"
    Image.fromarray(gray_u8, mode="L").save(gray_path)

    tiles = {pat: Image.fromarray(demosaic_bilinear(frame_u16, pat), mode="RGB") for pat in BAYER_PATTERNS}
    tw, th = next(iter(tiles.values())).size
    grid = Image.new("RGB", (tw * 2, th * 2))
    draw = ImageDraw.Draw(grid)
    positions = [("RGGB", 0, 0), ("BGGR", tw, 0), ("GRBG", 0, th), ("GBRG", tw, th)]
    for pat, x0, y0 in positions:
        grid.paste(tiles[pat], (x0, y0))
        draw.rectangle([x0 + 6, y0 + 6, x0 + 78, y0 + 28], fill=(0, 0, 0))
        draw.text((x0 + 12, y0 + 10), pat, fill=(255, 255, 255))

    grid_path = out_dir / f"{stem}_f{frame_idx:03d}_bayer_grid.png"
    grid.save(grid_path)
    print(f"  -> Saved {gray_path} & {grid_path}")


def main() -> int:
    parser = argparse.ArgumentParser(description="解析 ZCR1 .RAW 容器并导出 16-bit Bayer 预览图")
    parser.add_argument("raw_file", type=Path, help="相机 SD 卡导出的 ZVPxxxxx.RAW 文件路径")
    parser.add_argument("--frame", type=int, default=0, help="要解析的帧序号 (默认 0)")
    parser.add_argument("--all", action="store_true", help="解析容器内全部有效帧")
    parser.add_argument("--stride", type=int, default=None, help="手动覆盖单帧字节步长")
    parser.add_argument("--out-dir", type=Path, default=None, help="预览 PNG 输出目录 (默认同目录)")
    args = parser.parse_args()

    raw_bytes = args.raw_file.read_bytes()
    hdr = parse_zcr1_header(raw_bytes)
    stride = args.stride or hdr.frame_bytes
    avail_frames = max(0, (len(raw_bytes) - ZCR1_HDR_BYTES) // max(stride, 1))
    print(
        f"[ZCR1] v{hdr.version} {hdr.width}x{hdr.height} bpp={hdr.bpp} enc_type={hdr.enc_type} "
        f"fps={hdr.fps_num}/{hdr.fps_den} frame_bytes=0x{hdr.frame_bytes:X} "
        f"hdr_frames={hdr.frame_count} drops={hdr.drop_count} disk_avail_frames={avail_frames}"
    )

    total = hdr.frame_count if hdr.frame_count > 0 else avail_frames
    if total == 0:
        raise ValueError("容器中没有任何可读取的帧数据")

    indices = list(range(min(total, avail_frames))) if args.all else [args.frame]
    out_dir = args.out_dir or args.raw_file.parent
    for idx in indices:
        decode_frame(raw_bytes, hdr, idx, args.stride, out_dir, args.raw_file.stem)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
