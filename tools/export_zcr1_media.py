#!/usr/bin/env python3
"""
将 ZVE10-Plugin 导出的 ZCR1 .RAW 容器转换为后期软件可直接剪辑的工业标准格式：
  1. enc_type == 1 (16-bit Bayer RAW)     -> CinemaDNG (.dng 序列 + .wav)
  2. enc_type == 0x59565955 (4:2:2 UYVY)   -> 无损未压缩 UYVY .avi (+ .wav) 或 ProRes .mov (需 ffmpeg)

用法示例:
  uv run python tools/export_zcr1_media.py captures/ZVP_USB_xxx.RAW
  uv run python tools/export_zcr1_media.py captures/ZVP_USB_xxx.RAW --format dng --cfa RGGB
  uv run python tools/export_zcr1_media.py captures/ZVP_USB_xxx.RAW --format avi --out-dir D:\\SSD_Out
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path
import shutil
import struct
import subprocess
import sys

ZCR1_MAGIC = b"ZCR1"
ZCR1_HDR_BYTES = 4096
ZCR1_ENC_BAYER16 = 1
ZCR1_ENC_CRAW = 2
ZCR1_ENC_BAYER12_PACKED = 12
ZCR1_ENC_UYVY = 0x59565955

CFA_PATTERNS: dict[str, bytes] = {
    "RGGB": b"\x00\x01\x01\x02",
    "GRBG": b"\x01\x00\x02\x01",
    "GBRG": b"\x01\x02\x00\x01",
    "BGGR": b"\x02\x01\x01\x00",
}

# TIFF field types
TIFF_BYTE = 1
TIFF_ASCII = 2
TIFF_SHORT = 3
TIFF_LONG = 4
TIFF_RATIONAL = 5
TIFF_SRATIONAL = 10


@dataclass(frozen=True)
class Zcr1Header:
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


def parse_zcr1_header_bytes(hdr_bytes: bytes) -> Zcr1Header:
    if len(hdr_bytes) < 48 or hdr_bytes[:4] != ZCR1_MAGIC:
        raise ValueError("不是有效的 ZCR1 .RAW 容器文件")
    fields = struct.unpack_from("<11I", hdr_bytes, 4)
    return Zcr1Header(
        version=fields[0],
        width=fields[1],
        height=fields[2],
        bpp=fields[3],
        enc_type=fields[4],
        fps_num=fields[5] or 24000,
        fps_den=fields[6] or 1001,
        frame_bytes=fields[7],
        frame_count=fields[8],
        drop_count=fields[9],
        flags=fields[10],
    )


def build_dng_header(
    width: int,
    height: int,
    pixel_bytes_len: int,
    *,
    cfa: str = "RGGB",
    black_level: int = 0,
    white_level: int = 65535,
    fps_num: int = 24000,
    fps_den: int = 1001,
) -> bytes:
    """构造标准 16-bit Linear CinemaDNG (.dng) 文件头。"""
    cfa_key = cfa.upper()
    if cfa_key not in CFA_PATTERNS:
        raise ValueError(f"不支持的 CFA 排列: {cfa} (可选 RGGB/GRBG/GBRG/BGGR)")
    expected_bytes = width * height * 2
    if pixel_bytes_len < expected_bytes:
        raise ValueError(f"像素字节不足: {pixel_bytes_len} < {expected_bytes}")

    make_b = b"SONY\x00"
    model_b = b"ZV-E10 (ZVE10-Plugin)\x00"
    soft_b = b"zve10-plugin export_zcr1_media\x00"
    uniq_b = b"Sony ZV-E10\x00"
    cm1_b = struct.pack(
        "<18i",
        8500, 10000, -2500, 10000, -800, 10000,
        -4200, 10000, 12200, 10000, 2200, 10000,
        -600, 10000, 1400, 10000, 7200, 10000,
    )
    asn_b = struct.pack("<6I", 5000, 10000, 10000, 10000, 6800, 10000)
    fps_b = struct.pack("<2i", int(fps_num), max(1, int(fps_den)))

    ext_blobs: dict[int, bytes] = {
        271: make_b,
        272: model_b,
        305: soft_b,
        50708: uniq_b,
        50721: cm1_b,
        50728: asn_b,
        51044: fps_b,
    }

    num_entries = 26
    ifd_offset = 8
    ifd_size = 2 + num_entries * 12 + 4
    cursor = ifd_offset + ifd_size
    ext_offsets: dict[int, int] = {}
    ext_stream = bytearray()
    for tag in sorted(ext_blobs.keys()):
        blob = ext_blobs[tag]
        ext_offsets[tag] = cursor + len(ext_stream)
        ext_stream.extend(blob)
        if len(blob) & 1:
            ext_stream.append(0)

    pixel_offset = cursor + len(ext_stream)
    if pixel_offset % 16 != 0:
        pad = 16 - (pixel_offset % 16)
        ext_stream.extend(b"\x00" * pad)
        pixel_offset += pad

    def u32(v: int) -> bytes:
        return struct.pack("<I", v & 0xFFFFFFFF)

    def u16(v: int) -> bytes:
        return struct.pack("<HH", v & 0xFFFF, 0)

    entries: list[tuple[int, int, int, bytes]] = [
        (254, TIFF_LONG, 1, u32(0)),
        (256, TIFF_LONG, 1, u32(width)),
        (257, TIFF_LONG, 1, u32(height)),
        (258, TIFF_SHORT, 1, u16(16)),
        (259, TIFF_SHORT, 1, u16(1)),
        (262, TIFF_SHORT, 1, u16(32803)),
        (271, TIFF_ASCII, len(make_b), u32(ext_offsets[271])),
        (272, TIFF_ASCII, len(model_b), u32(ext_offsets[272])),
        (273, TIFF_LONG, 1, u32(pixel_offset)),
        (274, TIFF_SHORT, 1, u16(1)),
        (277, TIFF_SHORT, 1, u16(1)),
        (278, TIFF_LONG, 1, u32(height)),
        (279, TIFF_LONG, 1, u32(expected_bytes)),
        (284, TIFF_SHORT, 1, u16(1)),
        (305, TIFF_ASCII, len(soft_b), u32(ext_offsets[305])),
        (33421, TIFF_SHORT, 2, struct.pack("<HH", 2, 2)),
        (33422, TIFF_BYTE, 4, CFA_PATTERNS[cfa_key]),
        (50706, TIFF_BYTE, 4, b"\x01\x04\x00\x00"),
        (50707, TIFF_BYTE, 4, b"\x01\x01\x00\x00"),
        (50708, TIFF_ASCII, len(uniq_b), u32(ext_offsets[50708])),
        (50714, TIFF_LONG, 1, u32(black_level)),
        (50717, TIFF_LONG, 1, u32(white_level)),
        (50721, TIFF_SRATIONAL, 9, u32(ext_offsets[50721])),
        (50728, TIFF_RATIONAL, 3, u32(ext_offsets[50728])),
        (50778, TIFF_SHORT, 1, u16(21)),
        (51044, TIFF_SRATIONAL, 1, u32(ext_offsets[51044])),
    ]
    assert len(entries) == num_entries

    out = bytearray(pixel_offset)
    struct.pack_into("<2sHI", out, 0, b"II", 42, ifd_offset)
    struct.pack_into("<H", out, ifd_offset, num_entries)
    pos = ifd_offset + 2
    for tag, ftype, count, val4 in entries:
        struct.pack_into("<HHI4s", out, pos, tag, ftype, count, val4)
        pos += 12
    struct.pack_into("<I", out, pos, 0)
    out[cursor : cursor + len(ext_stream)] = ext_stream
    return bytes(out)


def write_uyvy_avi_volume(
    raw_path: Path,
    hdr: Zcr1Header,
    out_path: Path,
    start_idx: int,
    count: int,
) -> int:
    """将最多 count 帧 4:2:2 UYVY 数据无损写入标准 RIFF AVI (含 idx1 索引)。"""
    frame_payload = hdr.width * hdr.height * 2
    us_per_frame = int(round(1_000_000.0 * hdr.fps_den / max(1, hdr.fps_num)))
    max_bytes_per_sec = int(round(frame_payload * (hdr.fps_num / max(1, hdr.fps_den))))

    avih = struct.pack(
        "<14I",
        us_per_frame,
        max_bytes_per_sec,
        0,
        0x10,  # AVIF_HASINDEX
        count,
        0,
        1,
        frame_payload,
        hdr.width,
        hdr.height,
        0,
        0,
        0,
        0,
    )
    strh = struct.pack(
        "<4s4sIHHIIIIIIII4H",
        b"vids",
        b"UYVY",
        0,
        0,
        0,
        0,
        hdr.fps_den,
        hdr.fps_num,
        0,
        count,
        frame_payload,
        0xFFFFFFFF,
        0,
        0,
        0,
        hdr.width,
        hdr.height,
    )
    strf = struct.pack(
        "<IiiHH4sIiiII",
        40,
        hdr.width,
        hdr.height,
        1,
        16,
        b"UYVY",
        frame_payload,
        0,
        0,
        0,
        0,
    )

    strl_body = (
        b"strl"
        + b"strh" + struct.pack("<I", len(strh)) + strh
        + b"strf" + struct.pack("<I", len(strf)) + strf
    )
    hdrl_body = (
        b"hdrl"
        + b"avih" + struct.pack("<I", len(avih)) + avih
        + b"LIST" + struct.pack("<I", len(strl_body)) + strl_body
    )
    hdrl_chunk = b"LIST" + struct.pack("<I", len(hdrl_body)) + hdrl_body

    movi_data_size = count * (8 + frame_payload)
    movi_list_size = 4 + movi_data_size
    idx1_size = count * 16
    riff_size = 4 + len(hdrl_chunk) + 8 + movi_list_size + 8 + idx1_size

    with raw_path.open("rb") as rf, out_path.open("wb", buffering=4 * 1024 * 1024) as wf:
        wf.write(b"RIFF" + struct.pack("<I", riff_size) + b"AVI ")
        wf.write(hdrl_chunk)
        wf.write(b"LIST" + struct.pack("<I", movi_list_size) + b"movi")

        idx_entries = bytearray(idx1_size)
        rel_off = 4  # offset from start of "movi"
        rf.seek(ZCR1_HDR_BYTES + start_idx * hdr.frame_bytes)
        for i in range(count):
            frame_raw = rf.read(hdr.frame_bytes)
            if len(frame_raw) < frame_payload:
                raise RuntimeError(f"第 {start_idx + i} 帧不完整")
            pix = memoryview(frame_raw)[:frame_payload]
            wf.write(b"00dc" + struct.pack("<I", frame_payload))
            wf.write(pix)
            struct.pack_into("<4sIII", idx_entries, i * 16, b"00dc", 0x10, rel_off, frame_payload)
            rel_off += 8 + frame_payload

        wf.write(b"idx1" + struct.pack("<I", idx1_size))
        wf.write(idx_entries)
    return count


def copy_sidecar_wav(raw_path: Path, out_dir: Path, stem: str) -> Path | None:
    src_wav = raw_path.with_suffix(".WAV")
    if not src_wav.exists():
        src_wav = raw_path.with_suffix(".wav")
    if not src_wav.exists():
        return None
    dst_wav = out_dir / f"{stem}.WAV"
    if src_wav.resolve() != dst_wav.resolve():
        shutil.copy2(src_wav, dst_wav)
    return dst_wav


def unpack_bayer12_le_bytes(packed: bytes | bytearray | memoryview, width: int, height: int) -> bytes:
    """将小端 12-bit 紧密打包像素 (2px -> 3B) 无损解包为 16-bit LE uint16 字节流。"""
    total_px = width * height
    need_bytes = (total_px * 3 + 1) // 2
    mv = memoryview(packed)[:need_bytes]
    if len(mv) < need_bytes:
        raise ValueError(f"12-bit packed 载荷不足: {len(mv)} < {need_bytes}")
    pairs = total_px // 2
    try:
        import numpy as np

        out = np.empty(total_px, dtype=np.uint16)
        if pairs > 0:
            trips = np.frombuffer(mv[: pairs * 3], dtype=np.uint8).reshape((-1, 3)).astype(np.uint16)
            out[0 : pairs * 2 : 2] = trips[:, 0] | ((trips[:, 1] & 0x0F) << 8)
            out[1 : pairs * 2 : 2] = (trips[:, 1] >> 4) | (trips[:, 2] << 4)
        if total_px & 1:
            out[-1] = int(mv[pairs * 3]) | ((int(mv[pairs * 3 + 1]) & 0x0F) << 8)
        return out.tobytes()
    except ImportError:
        import array

        arr = array.array("H")
        arr_extend = arr.append
        for off in range(0, pairs * 3, 3):
            b0 = mv[off]
            b1 = mv[off + 1]
            b2 = mv[off + 2]
            arr_extend(b0 | ((b1 & 0x0F) << 8))
            arr_extend((b1 >> 4) | (b2 << 4))
        if total_px & 1:
            arr_extend(mv[pairs * 3] | ((mv[pairs * 3 + 1] & 0x0F) << 8))
        if sys.byteorder != "little":
            arr.byteswap()
        return arr.tobytes()


def unpack_arw2_craw_to_u16_array(frame: bytes | bytearray | memoryview, width: int, height: int):
    """将 Sony ZV-E10 硬件 cRAW (ARW2, 32B/块, 1.0 B/px) 解包为 uint16 Bayer 二维数组 (H, W)。"""
    import numpy as np

    if width % 32 != 0:
        raise ValueError(f"ARW2 cRAW 宽度必须为 32 的倍数: width={width}")
    need = width * height
    mv = memoryview(frame)[:need]
    if len(mv) < need:
        raise ValueError(f"ARW2 cRAW 载荷不足: {len(mv)} < {need}")

    sc = [0, 2000, 2600, 3225, 3525, 4095]
    c = [0] * 4096
    for i in range(5):
        st = 1 << i
        for j in range(sc[i] + 1, sc[i + 1] + 1):
            c[j] = c[j - 1] + st
    lut = np.array([min(16383, c[v << 1]) for v in range(2048)], dtype=np.uint16)

    b = np.frombuffer(mv, dtype=np.uint8).reshape(height, width // 32, 2, 16)
    lo = b[..., :8].copy().view(np.uint64)[..., 0]
    hi = b[..., 8:].copy().view(np.uint64)[..., 0]
    pmax = (lo & 0x7FF).astype(np.int32)
    pmin = ((lo >> 11) & 0x7FF).astype(np.int32)
    imax = ((lo >> 22) & 0xF).astype(np.int32)
    imin = ((lo >> 26) & 0xF).astype(np.int32)
    diff = pmax - pmin
    shl = np.zeros_like(diff)
    for s in range(4):
        shl += (diff >= (0x80 << s)).astype(np.int32)
    pos = np.full(lo.shape, 30, dtype=np.int32)
    out = np.zeros((height, width // 32, 2, 16), dtype=np.int32)
    for i in range(16):
        p = pos.astype(np.uint64)
        ml = pos <= 57
        mh = pos >= 64
        mm = (~ml) & (~mh)
        d = np.zeros(lo.shape, dtype=np.int32)
        d = np.where(ml, ((lo >> np.minimum(p, 63)) & np.uint64(0x7F)).astype(np.int32), d)
        d = np.where(mh, ((hi >> np.minimum(np.where(mh, p - np.uint64(64), np.uint64(0)), 63)) & np.uint64(0x7F)).astype(np.int32), d)
        lb = np.where(mm, np.uint64(64) - p, np.uint64(0))
        d = np.where(mm, (((lo >> np.minimum(p, 63)) | (hi << np.minimum(lb, 63))) & np.uint64(0x7F)).astype(np.int32), d)
        v = np.clip(pmin + (d << shl), 0, 2047)
        out[..., i] = np.where(i == imax, pmax, np.where(i == imin, pmin, v))
        pos = np.where((i == imax) | (i == imin), pos, pos + 7)
    return lut[out.transpose(0, 1, 3, 2).reshape(height, width)]


def unpack_arw2_craw_to_u16_bytes(frame: bytes | bytearray | memoryview, width: int, height: int) -> bytes:
    """将 Sony ZV-E10 硬件 cRAW (ARW2) 解包为 16-bit LE uint16 字节流。"""
    arr = unpack_arw2_craw_to_u16_array(frame, width, height)
    if sys.byteorder != "little":
        arr = arr.byteswap()
    return arr.tobytes()


def export_cinemadng_sequence(
    raw_path: Path,
    hdr: Zcr1Header,
    out_dir: Path,
    *,
    cfa: str = "RGGB",
    black_level: int | None = None,
    white_level: int | None = None,
    max_frames: int = 0,
    progress_cb=None,
) -> tuple[Path, int]:
    seq_dir = out_dir / f"{raw_path.stem}_CinemaDNG"
    seq_dir.mkdir(parents=True, exist_ok=True)
    avail = max(0, (raw_path.stat().st_size - ZCR1_HDR_BYTES) // max(1, hdr.frame_bytes))
    total = min(hdr.frame_count, avail) if hdr.frame_count > 0 else avail
    if max_frames > 0:
        total = min(total, max_frames)
    if total <= 0:
        raise ValueError("容器中没有任何有效 Bayer 帧可导出")

    is_pack12 = hdr.enc_type == ZCR1_ENC_BAYER12_PACKED
    is_craw = hdr.enc_type == ZCR1_ENC_CRAW
    if black_level is None:
        eff_black = 512 if is_craw else 0
    else:
        eff_black = int(black_level)
    if white_level is not None:
        eff_white = int(white_level)
    elif is_craw:
        eff_white = 16383
    elif is_pack12:
        eff_white = 4095
    else:
        eff_white = 65535

    if is_craw:
        need_src_bytes = hdr.width * hdr.height
    elif is_pack12:
        need_src_bytes = (hdr.width * hdr.height * 3 + 1) // 2
    else:
        need_src_bytes = hdr.width * hdr.height * 2

    pixel_len = hdr.width * hdr.height * 2
    dng_hdr = build_dng_header(
        hdr.width,
        hdr.height,
        pixel_len,
        cfa=cfa,
        black_level=eff_black,
        white_level=eff_white,
        fps_num=hdr.fps_num,
        fps_den=hdr.fps_den,
    )

    exported = 0
    with raw_path.open("rb") as rf:
        rf.seek(ZCR1_HDR_BYTES)
        for idx in range(total):
            buf = rf.read(hdr.frame_bytes)
            if len(buf) < need_src_bytes:
                break
            if is_craw:
                pix_out = unpack_arw2_craw_to_u16_bytes(buf, hdr.width, hdr.height)
            elif is_pack12:
                pix_out = unpack_bayer12_le_bytes(buf, hdr.width, hdr.height)
            else:
                pix_out = memoryview(buf)[:pixel_len]
            dng_path = seq_dir / f"{raw_path.stem}_{idx:06d}.dng"
            with dng_path.open("wb", buffering=2 * 1024 * 1024) as df:
                df.write(dng_hdr)
                df.write(pix_out)
            exported += 1
            if progress_cb is not None:
                progress_cb(exported, total)
    copy_sidecar_wav(raw_path, seq_dir, raw_path.stem)
    return seq_dir, exported


def export_uyvy_avi(
    raw_path: Path,
    hdr: Zcr1Header,
    out_dir: Path,
    *,
    split_mb: int = 1800,
    max_frames: int = 0,
) -> list[Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    avail = max(0, (raw_path.stat().st_size - ZCR1_HDR_BYTES) // max(1, hdr.frame_bytes))
    total = min(hdr.frame_count, avail) if hdr.frame_count > 0 else avail
    if max_frames > 0:
        total = min(total, max_frames)
    if total <= 0:
        raise ValueError("容器中没有任何有效 UYVY 帧可导出")

    frame_payload = hdr.width * hdr.height * 2
    max_per_vol = max(1, (split_mb * 1024 * 1024) // max(1, frame_payload + 24))
    outputs: list[Path] = []
    start = 0
    part = 1
    while start < total:
        n = min(max_per_vol, total - start)
        suffix = "" if total <= max_per_vol else f"_part{part:02d}"
        out_avi = out_dir / f"{raw_path.stem}{suffix}.avi"
        write_uyvy_avi_volume(raw_path, hdr, out_avi, start, n)
        outputs.append(out_avi)
        start += n
        part += 1
    copy_sidecar_wav(raw_path, out_dir, raw_path.stem)
    return outputs


def export_ffmpeg_prores(raw_path: Path, hdr: Zcr1Header, out_dir: Path, max_frames: int = 0) -> Path:
    ffmpeg_bin = shutil.which("ffmpeg")
    if not ffmpeg_bin:
        raise RuntimeError("系统未安装 ffmpeg；请改用 --format avi 输出无损未压缩 UYVY .avi")
    out_dir.mkdir(parents=True, exist_ok=True)
    avail = max(0, (raw_path.stat().st_size - ZCR1_HDR_BYTES) // max(1, hdr.frame_bytes))
    total = min(hdr.frame_count, avail) if hdr.frame_count > 0 else avail
    if max_frames > 0:
        total = min(total, max_frames)
    out_mov = out_dir / f"{raw_path.stem}_prores422hq.mov"
    fps_str = f"{hdr.fps_num}/{hdr.fps_den}"

    cmd = [
        ffmpeg_bin,
        "-y",
        "-f",
        "rawvideo",
        "-pix_fmt",
        "uyvy422",
        "-s",
        f"{hdr.width}x{hdr.height}",
        "-r",
        fps_str,
        "-i",
        "pipe:0",
    ]
    wav_src = raw_path.with_suffix(".WAV")
    if not wav_src.exists():
        wav_src = raw_path.with_suffix(".wav")
    if wav_src.exists():
        cmd.extend(["-i", str(wav_src), "-c:a", "pcm_s16le"])
    cmd.extend(["-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le", str(out_mov)])

    frame_payload = hdr.width * hdr.height * 2
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE)
    assert proc.stdin is not None
    with raw_path.open("rb") as rf:
        rf.seek(ZCR1_HDR_BYTES)
        for _ in range(total):
            chunk = rf.read(hdr.frame_bytes)
            if len(chunk) < frame_payload:
                break
            proc.stdin.write(memoryview(chunk)[:frame_payload])
    proc.stdin.close()
    rc = proc.wait()
    if rc != 0:
        raise RuntimeError(f"ffmpeg 转码失败 (rc={rc})")
    return out_mov


def main() -> int:
    parser = argparse.ArgumentParser(description="ZCR1 .RAW 媒体导出工具 (CinemaDNG / 无损 UYVY AVI / ProRes)")
    parser.add_argument("raw_file", type=Path, help="输入的 ZCR1 .RAW 文件路径")
    parser.add_argument(
        "--format",
        choices=("auto", "dng", "avi", "prores"),
        default="auto",
        help="导出格式: auto=按编码自动选择, dng=CinemaDNG序列, avi=无损UYVY AVI, prores=ffmpeg ProRes422HQ",
    )
    parser.add_argument("--out-dir", type=Path, default=None, help="导出目录 (默认与 .RAW 同目录)")
    parser.add_argument("--cfa", choices=tuple(CFA_PATTERNS.keys()), default="RGGB", help="Bayer CFA 排列 (DNG 模式)")
    parser.add_argument("--black-level", type=int, default=None, help="DNG BlackLevel (默认按编码自动: cRAW=512, 其余=0)")
    parser.add_argument("--white-level", type=int, default=None, help="DNG WhiteLevel (默认按编码自动: cRAW=16383, 12-bit=4095, 16-bit=65535)")
    parser.add_argument("--split-mb", type=int, default=1800, help="AVI 单卷上限 MiB (默认 1800防2GB越界)")
    parser.add_argument("--max-frames", type=int, default=0, help="最多导出帧数 (0=全部)")
    args = parser.parse_args()

    with args.raw_file.open("rb") as f:
        hdr = parse_zcr1_header_bytes(f.read(ZCR1_HDR_BYTES))

    fmt = args.format
    if fmt == "auto":
        fmt = "dng" if hdr.enc_type in (ZCR1_ENC_BAYER16, ZCR1_ENC_CRAW, ZCR1_ENC_BAYER12_PACKED) else "avi"

    out_dir = args.out_dir or args.raw_file.parent
    print(
        f"[ZCR1] {hdr.width}x{hdr.height} enc=0x{hdr.enc_type:X} "
        f"fps={hdr.fps_num}/{hdr.fps_den} frames={hdr.frame_count} drops={hdr.drop_count} -> {fmt}"
    )

    if fmt == "dng":
        if hdr.enc_type not in (ZCR1_ENC_BAYER16, ZCR1_ENC_CRAW, ZCR1_ENC_BAYER12_PACKED):
            raise ValueError(f"当前文件 enc=0x{hdr.enc_type:X} 非 Bayer RAW，无法导出 CinemaDNG (请使用 --format avi)")
        seq_dir, cnt = export_cinemadng_sequence(
            args.raw_file,
            hdr,
            out_dir,
            cfa=args.cfa,
            black_level=args.black_level,
            white_level=args.white_level,
            max_frames=args.max_frames,
        )
        print(f"[完成] 已导出 {cnt} 张 CinemaDNG 到: {seq_dir}")
    elif fmt == "avi":
        if hdr.enc_type != ZCR1_ENC_UYVY:
            raise ValueError(f"当前文件 enc=0x{hdr.enc_type:X} 非 4:2:2 UYVY，请改用 --format dng")
        outs = export_uyvy_avi(
            args.raw_file, hdr, out_dir, split_mb=args.split_mb, max_frames=args.max_frames
        )
        print(f"[完成] 已导出无损 UYVY AVI ({len(outs)} 卷): {', '.join(str(p) for p in outs)}")
    else:
        if hdr.enc_type != ZCR1_ENC_UYVY:
            raise ValueError(f"当前文件 enc=0x{hdr.enc_type:X} 非 UYVY，无法通过 prores 导出")
        mov = export_ffmpeg_prores(args.raw_file, hdr, out_dir, max_frames=args.max_frames)
        print(f"[完成] 已转码 ProRes 422 HQ: {mov}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"[错误] {exc}", file=sys.stderr)
        raise SystemExit(1)
