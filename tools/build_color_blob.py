#!/usr/bin/env python3
"""
构建 ZV-E10 净室色彩管道 freestanding ARMv7-A Thumb-2 LIRO Hook。

产物：
  - build-arm/zvp_color_hook.elf
  - build-arm/zvp_color_hook.bin
  - include/zvp_color_blob.h
"""

from __future__ import annotations

import os
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LD = ROOT / "liro" / "zvp_color.ld"
SRC = ROOT / "liro" / "zvp_color_hook.c"
INC = ROOT / "include"
BUILD_ARM = ROOT / "build-arm"
ELF_OUT = BUILD_ARM / "zvp_color_hook.elf"
BIN_OUT = BUILD_ARM / "zvp_color_hook.bin"
HDR_OUT = INC / "zvp_color_blob.h"

CODE_VMA = 0x64724000
SHM_VMA = 0x64720000
MAX_BIN_SIZE = 0x4000
HDR_MAGIC = 0x5A504348
PROTO_VER = 1
CAP_CNT = 7
LIVE_CNT = 11


def win_to_wsl(p: Path) -> str:
    s = str(p.resolve())
    drive = s[0].lower()
    rest = s[2:].replace("\\", "/")
    return f"/mnt/{drive}{rest}"


def run_cmd(cmd: list[str]) -> str:
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"命令失败 ({proc.returncode}): {' '.join(cmd)}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    return proc.stdout


def main() -> int:
    BUILD_ARM.mkdir(parents=True, exist_ok=True)

    cmd_gcc = [
        "wsl",
        "arm-linux-gnueabi-gcc",
        "-march=armv7-a",
        "-mthumb",
        "-mfloat-abi=soft",
        "-ffreestanding",
        "-fno-builtin",
        "-fno-tree-loop-distribute-patterns",
        "-mrestrict-it",
        "-nostdlib",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        f"-I{win_to_wsl(INC)}",
        "-T",
        win_to_wsl(LD),
        win_to_wsl(SRC),
        "-o",
        win_to_wsl(ELF_OUT),
    ]
    run_cmd(cmd_gcc)

    # 严格断言零未解析符号
    undef = run_cmd(["wsl", "arm-linux-gnueabi-nm", "-u", win_to_wsl(ELF_OUT)]).strip()
    if undef:
        raise RuntimeError(f"ELF 存在未解析外部符号:\n{undef}")

    run_cmd([
        "wsl",
        "arm-linux-gnueabi-objcopy",
        "-O",
        "binary",
        win_to_wsl(ELF_OUT),
        win_to_wsl(BIN_OUT),
    ])

    blob = BIN_OUT.read_bytes()
    if not blob:
        raise RuntimeError("生成的 zvp_color_hook.bin 为空")
    if len(blob) > MAX_BIN_SIZE:
        raise RuntimeError(f"zvp_color_hook.bin 超出 16 KiB 上限: {len(blob)} bytes")

    # 校验头部表
    hdr_fmt = f"<6I{CAP_CNT}I{LIVE_CNT}I"
    hdr_size = struct.calcsize(hdr_fmt)
    fields = struct.unpack_from(hdr_fmt, blob, 0)
    hdr_magic, proto_ver, code_vma, shm_vma, _placeholder, sync_fn = fields[:6]
    cap_thunks = fields[6 : 6 + CAP_CNT]
    live_thunks = fields[6 + CAP_CNT : 6 + CAP_CNT + LIVE_CNT]

    if hdr_magic != HDR_MAGIC:
        raise RuntimeError(f"头部魔数不匹配: 0x{hdr_magic:08X}")
    if proto_ver != PROTO_VER or code_vma != CODE_VMA or shm_vma != SHM_VMA:
        raise RuntimeError("头部版本/基址字段不匹配")

    hi = CODE_VMA + len(blob)
    for label, fn in [("sync_ec_dir_fn", sync_fn)] + [
        (f"cap_thunks[{i}]", v) for i, v in enumerate(cap_thunks)
    ] + [(f"live_thunks[{i}]", v) for i, v in enumerate(live_thunks)]:
        if (fn & 1) == 0 or not (CODE_VMA <= fn < hi):
            raise RuntimeError(f"非法 Thumb 入口 {label} = 0x{fn:08X} (范围 0x{CODE_VMA:08X}..0x{hi:08X})")

    # 写回 bin_size 到头部 placeholder 并重写 .bin（保持 ELF 与 BIN 頭部 size 一致说明）
    # 注意仅更新 .bin 文件的 bin_size_placeholder 字段，C 源码里不依赖此字段执行逻辑
    blob_mut = bytearray(blob)
    struct.pack_into("<I", blob_mut, 16, len(blob))
    BIN_OUT.write_bytes(blob_mut)
    blob = bytes(blob_mut)

    # 生成 include/zvp_color_blob.h
    lines = []
    for i in range(0, len(blob), 12):
        chunk = ", ".join(f"0x{b:02X}" for b in blob[i : i + 12])
        lines.append(f"    {chunk},")
    array_body = "\n".join(lines)

    hdr_text = f"""#ifndef ZVP_COLOR_BLOB_H
#define ZVP_COLOR_BLOB_H

/*
 * 自动生成文件 — 由 tools/build_color_blob.py 构建。
 * 长度: {len(blob)} bytes (load @ 0x{CODE_VMA:08X})
 */

#include <stdint.h>

#define ZVP_COLOR_BLOB_SIZE {len(blob)}U

static const uint8_t g_zvp_color_hook_blob[ZVP_COLOR_BLOB_SIZE] = {{
{array_body}
}};

#endif /* ZVP_COLOR_BLOB_H */
"""
    HDR_OUT.write_text(hdr_text, encoding="utf-8")

    print(
        f"OK built zvp_color_hook.bin ({len(blob)} / {MAX_BIN_SIZE} bytes), "
        f"0 undef syms, sync=0x{sync_fn:08X}, hdr={hdr_size}B -> {HDR_OUT}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
