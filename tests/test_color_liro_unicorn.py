#!/usr/bin/env python3
"""
ZV-E10 净室色彩管道 LIRO Hook 与真实 av-cam.bin Unicorn 离线仿真测试。

覆盖验证项：
  1. test_header_and_vtable_signatures: 校验 ELF/BIN 头部表与 av-cam.bin 原始签名。
  2. test_bypass_equivalence_and_readonly_guard: VTable A/B 钩子安装后 BYPASS 透传等价性与只读/隔离区零污染。
  3. test_cc_channel_isolation_and_real_packers: Matrix / Coef8 / LUT3D 三通道独立隔离覆写、
     photo/live 分离、3D LUT 脏刷新策略与真实 CC_PackerCoef/CC_Packer3DLUT 字节级消费验证。
  4. test_ec_gamma_real_firmware_knots: 直接运行真实 av-cam.bin 中的 EC_Knots (0x63be0148)，
     验证原厂、自定义 sub0/sub1 曲线重定向与 Ping-Pong 无撕裂切换。
  5. test_uninstall_restores_stock_bytes: 卸载还原后 .data 字节与原厂 av-cam.bin 完全一致。
"""

from __future__ import annotations

import struct
from pathlib import Path

import pytest
from unicorn import (
    UC_ARCH_ARM,
    UC_HOOK_MEM_WRITE,
    UC_MODE_ARM,
    UC_PROT_ALL,
    UC_PROT_READ,
    Uc,
)
from unicorn.arm_const import (
    UC_ARM_REG_CPSR,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_SP,
)

REPO_ROOT = Path(__file__).resolve().parent.parent
FW_PATH = Path(r"C:\WorkDev\zve10\camtool\senser_probe\filetree\system\av-cam.bin")
HOOK_BIN_PATH = REPO_ROOT / "build-arm" / "zvp_color_hook.bin"

FW_BASE = 0x635C6000
GOT_BASE = 0x64638120
RO_END = 0x645E0000

CRAW_GUARD_VA = 0x6471AC00
CRAW_GUARD_SIZE = 0x5400

SHM_VMA = 0x64720000
SHM_SIZE = 0x4000
CODE_VMA = 0x64724000
CODE_SIZE = 0x4000

STUB_CODE_VA = 0x64800000
STUB_DATA_VA = 0x64810000
STACK_TOP = 0x65038000
SENTINEL_LR = 0x6480FF00

MAGIC = 0x5A50434C
HDR_MAGIC = 0x5A504348
PROTO_VER = 1
MODE_BYPASS = 0
MODE_ACTIVE = 1

CH_MATRIX = 1 << 0
CH_COEF8 = 1 << 1
CH_GAMMA96 = 1 << 2
CH_LUT3D = 1 << 3
FLAG_FORCE_LUT_WRITE = 1 << 0
FLAG_MATRIX_MUL = 1 << 1

VTABLE_A_VA = 0x645F0864
VTABLE_B_VA = 0x645F0884
EC_DIR_VA = 0x645F5C28

VTABLE_A_SLOTS = [
    (0, 0x645F0864, 0x63B2D70D),
    (1, 0x645F0868, 0x63DF093B),
    (2, 0x645F086C, 0x63DF09B9),
    (3, 0x645F0870, 0x63DF099B),
    (5, 0x645F0878, 0x63DF08E9),
    (6, 0x645F087C, 0x63DF0871),
    (7, 0x645F0880, 0x63DF084F),
]

VTABLE_B_SLOTS = [
    (1, 0x645F0888, 0x63DF11B9, 10),
    (2, 0x645F088C, 0x63DF1165, 0),
    (3, 0x645F0890, 0x63DF1111, 1),
    (4, 0x645F0894, 0x63DF10A9, 2),
    (5, 0x645F0898, 0x63DF10A9, 2),
    (6, 0x645F089C, 0x63B2EB0D, 3),
    (7, 0x645F08A0, 0x63DF10A9, 2),
    (8, 0x645F08A4, 0x63B2EA81, 4),
    (9, 0x645F08A8, 0x63B2EA81, 4),
    (10, 0x645F08AC, 0x63B2E9ED, 5),
    (11, 0x645F08B0, 0x63B2E94D, 6),
    (16, 0x645F08C4, 0x63DF1069, 7),
    (17, 0x645F08C8, 0x63B2E895, 8),
    (18, 0x645F08CC, 0x63B2E9ED, 5),
    (19, 0x645F08D0, 0x63DF1111, 1),
    (21, 0x645F08D8, 0x63DF10A9, 2),
    (22, 0x645F08DC, 0x63DF1033, 9),
]

EC_KNOTS_VA = 0x63BE0148 | 1
CC_PACKER_COEF_VA = 0x63DEC44C | 1
CC_PACKER_LUT3D_VA = 0x63DEC4A8 | 1

# zvp_color_shm.h 结构体精确布局常量（通过偏移算式校验）
# bank 尺寸: 12 + 18 + 18 + 16 + 16 + 4 + 1620 + 436 + 436 + 64 = 2640
BANK_SIZE = 2640
# bank 内部偏移
OFF_BANK_GEN = 0
OFF_BANK_MASK = 4
OFF_BANK_FLAGS = 8
OFF_BANK_PHOTO_MAT = 12
OFF_BANK_LIVE_MAT = 30
OFF_BANK_PHOTO_COEF = 48
OFF_BANK_LIVE_COEF = 64
OFF_BANK_LUT_BY = 80
OFF_BANK_LUT_BC = 81
OFF_BANK_LUT_MF = 82
OFF_BANK_LUT_BYPASS_HI = 83
OFF_BANK_LUT3D = 84
OFF_BANK_EC0 = 1704
OFF_BANK_EC1 = 2140

# shm 头部偏移
OFF_SHM_MAGIC = 0
OFF_SHM_VER = 4
OFF_SHM_MODE = 8
OFF_SHM_ACTIVE_BANK = 12
OFF_SHM_GEN = 16
OFF_SHM_ORIG_CAP = 20          # 7 * 4 = 28 -> end 48
OFF_SHM_ORIG_LIVE = 48         # 11 * 4 = 44 -> end 92
OFF_SHM_ORIG_EC = 92           # 72 * 4 = 288 -> end 380
OFF_SHM_EC_REDIR = 380
OFF_SHM_LIVE_LUT_GEN = 384
OFF_SHM_LIVE_LUT_LEFT = 388
OFF_SHM_CAP_HITS = 392
OFF_SHM_LIVE_HITS = 396
OFF_SHM_MAT_WRITES = 400
OFF_SHM_COEF_WRITES = 404
OFF_SHM_LUT3D_WRITES = 408
OFF_SHM_EC_SYNCS = 412
OFF_SHM_BYPASS_HITS = 416
OFF_SHM_NULL_HITS = 420
OFF_SHM_LAST_CAP_SLOT = 424
OFF_SHM_LAST_LIVE_SLOT = 428
OFF_SHM_LAST_COORD_OUT = 432
OFF_SHM_SAMPLED_MAT = 436      # 18B
OFF_SHM_SAMPLED_COEF = 454     # 16B
OFF_SHM_SAMPLED_PAD0 = 470     # 2B
OFF_SHM_SAMPLED_LUT_PTR = 472  # 4B
OFF_SHM_SAMPLED_LUT_EN = 476   # 1B + 3B pad -> 480
OFF_SHM_BANKS = 480
OFF_SHM_MAT_CACHE = OFF_SHM_BANKS + 2 * BANK_SIZE        # 5760 (4 * 44 = 176B)
OFF_SHM_DIAG_INITED = OFF_SHM_MAT_CACHE + 176            # 5936
OFF_SHM_DIAG_PREV_LIVE = OFF_SHM_DIAG_INITED + 4         # 5940
OFF_SHM_DIAG_PREV_COORD = OFF_SHM_DIAG_INITED + 8        # 5944
OFF_SHM_MAT_SKIP_HITS = OFF_SHM_DIAG_INITED + 12         # 5948
OFF_SHM_LUT_RESET_HITS = OFF_SHM_DIAG_INITED + 16        # 5952
OFF_SHM_LIVE_HOOK_HITS = OFF_SHM_DIAG_INITED + 20        # 5956 (11 * 4 = 44B)
OFF_SHM_CAP_HOOK_HITS = OFF_SHM_LIVE_HOOK_HITS + 44      # 6000 (7 * 4 = 28B)
OFF_SHM_DIAG_SEQ = OFF_SHM_CAP_HOOK_HITS + 28            # 6028
OFF_SHM_DIAG_EVENTS = OFF_SHM_DIAG_SEQ + 4               # 6032 (64 * 24B)
OFF_SHM_MAT_CACHE_EXT = 7620                             # 12 * 44 = 528B
OFF_SHM_MAT_CACHE_LRU = OFF_SHM_MAT_CACHE_EXT + 528      # 16 * 4 = 64B
OFF_SHM_MAT_CACHE_CLOCK = OFF_SHM_MAT_CACHE_LRU + 64     # 4B -> 8216
OFF_SHM_COORD_LUT_GEN = OFF_SHM_MAT_CACHE_CLOCK + 4      # 64B -> 8280
OFF_SHM_COORD_STOCK_PTR = OFF_SHM_COORD_LUT_GEN + 64     # 64B -> 8344
OFF_SHM_COORD_LUT_REFRESH = OFF_SHM_COORD_STOCK_PTR + 64 # 16B -> 8360
OFF_SHM_COORD_LUT_DIRTY = OFF_SHM_COORD_LUT_REFRESH + 16 # 16B -> 8376
OFF_SHM_COORD_STOCK_BYTES = OFF_SHM_COORD_LUT_DIRTY + 16 # 80B -> 8456
OFF_SHM_COORD_LUT_PAD = OFF_SHM_COORD_STOCK_BYTES + 80   # 16B -> 8472
OFF_SHM_COORD_STOCK_COEF8 = OFF_SHM_COORD_LUT_PAD + 16   # 256B -> 8728
OFF_SHM_COORD_POST_COEF8 = OFF_SHM_COORD_STOCK_COEF8 + 256  # 256B -> 8984
OFF_SHM_COORD_COEF_DIRTY = OFF_SHM_COORD_POST_COEF8 + 256   # 16B -> 9000
OFF_SHM_HW_LUT3D_DIRTY = OFF_SHM_COORD_COEF_DIRTY + 16      # 4B -> 9004
OFF_SHM_HW_LUT3D_FLUSH_LEFT = OFF_SHM_HW_LUT3D_DIRTY + 4    # 4B -> 9008
OFF_SHM_HW_LUT3D_STOCK_NUDGES = OFF_SHM_HW_LUT3D_FLUSH_LEFT + 4  # 4B -> 9012
OFF_SHM_HW_LUT3D_BYPASS_TRIES = OFF_SHM_HW_LUT3D_STOCK_NUDGES + 4 # 4B -> 9016
OFF_SHM_ZERO_LUT3D_HW = OFF_SHM_HW_LUT3D_BYPASS_TRIES + 4   # 1620B -> 10636


def align_up(v: int, a: int = 0x1000) -> int:
    return (v + a - 1) & ~(a - 1)


def parse_hook_header(blob: bytes) -> dict:
    hdr_magic, proto_ver, code_vma, shm_vma, bin_size, sync_fn = struct.unpack_from("<6I", blob, 0)
    cap_thunks = struct.unpack_from("<7I", blob, 24)
    live_thunks = struct.unpack_from("<11I", blob, 52)
    return {
        "hdr_magic": hdr_magic,
        "proto_ver": proto_ver,
        "code_vma": code_vma,
        "shm_vma": shm_vma,
        "bin_size": bin_size,
        "sync_fn": sync_fn,
        "cap_thunks": cap_thunks,
        "live_thunks": live_thunks,
    }


def make_vm(fw_bytes: bytes, hook_blob: bytes):
    uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)

    # 1. 映射固件段 (0x635C6000 .. 0x64650000)，其中只读区保护
    fw_map_size = align_up(len(fw_bytes), 0x1000)
    uc.mem_map(FW_BASE, fw_map_size, UC_PROT_ALL)
    uc.mem_write(FW_BASE, fw_bytes)

    # 2. .bss & runtime globals & zvp_craw 区域 (4KB 页对齐: 到 0x64720000 结束；由 on_mem_write 监控 0x6471AC00..0x64720000 只读隔离)
    bss_start = FW_BASE + fw_map_size
    uc.mem_map(bss_start, SHM_VMA - bss_start, UC_PROT_ALL)

    # 4. 色彩管道 SHM (0x64720000) & CODE (0x64724000)
    uc.mem_map(SHM_VMA, SHM_SIZE, UC_PROT_ALL)
    uc.mem_map(CODE_VMA, CODE_SIZE, UC_PROT_ALL)
    uc.mem_write(CODE_VMA, hook_blob)

    # 5. 测试桩代码与工作缓冲区 + 栈区
    uc.mem_map(STUB_CODE_VA, 0x10000, UC_PROT_ALL)
    uc.mem_map(STUB_DATA_VA, 0x40000, UC_PROT_ALL)
    uc.mem_map(0x65000000, 0x40000, UC_PROT_ALL)

    # 记录任何落入只读 .text/.rodata 或 zvp_craw 区的写入
    ro_violations = []

    def on_mem_write(_uc, _access, addr, size, value, _user):
        if (FW_BASE <= addr < RO_END) or (CRAW_GUARD_VA <= addr < SHM_VMA):
            ro_violations.append((addr, size, value))

    uc.hook_add(UC_HOOK_MEM_WRITE, on_mem_write)
    return uc, ro_violations


def call_arm_fn(uc: Uc, fn_addr: int, args: tuple[int, ...] = (), max_insns: int = 500000) -> int:
    uc.reg_write(UC_ARM_REG_SP, STACK_TOP)
    uc.reg_write(UC_ARM_REG_LR, SENTINEL_LR)
    # 若栈传第 5+ 参数
    if len(args) > 4:
        for idx, val in enumerate(args[4:]):
            uc.mem_write(STACK_TOP + idx * 4, struct.pack("<I", val))
    for reg, val in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
        uc.reg_write(reg, val & 0xFFFFFFFF)

    cpsr = uc.reg_read(UC_ARM_REG_CPSR)
    if fn_addr & 1:
        cpsr |= 1 << 5
    else:
        cpsr &= ~(1 << 5)
    uc.reg_write(UC_ARM_REG_CPSR, cpsr)
    # 规避 Unicorn QEMU TCG 对 Thumb-2 IT 块后紧跟 cbz 跨次 emu_start 复用 TB 时的落空 PC 缓存缺陷
    uc.ctl_remove_cache(CODE_VMA, CODE_VMA + CODE_SIZE)
    uc.emu_start(fn_addr, SENTINEL_LR, count=max_insns)
    pc = uc.reg_read(UC_ARM_REG_PC)
    assert pc == SENTINEL_LR, f"仿真未正常返回 LR: PC=0x{pc:08X}"
    return uc.reg_read(UC_ARM_REG_R0)


def u32(uc: Uc, va: int) -> int:
    return struct.unpack("<I", uc.mem_read(va, 4))[0]


def w32(uc: Uc, va: int, val: int) -> None:
    uc.mem_write(va, struct.pack("<I", val & 0xFFFFFFFF))


def install_in_vm(uc: Uc, hdr: dict, stub_cap_fn: int | None = None, stub_live_fn: int | None = None) -> None:
    """在仿真内存中完成安装：备份 orig_* -> 初始化 SHM -> 覆写 VTable A/B 槽位。"""
    uc.mem_write(SHM_VMA, b"\x00" * SHM_SIZE)
    for idx, (_slot, va, orig) in enumerate(VTABLE_A_SLOTS):
        assert u32(uc, va) == orig
        w32(uc, SHM_VMA + OFF_SHM_ORIG_CAP + idx * 4, stub_cap_fn if stub_cap_fn else orig)
        w32(uc, va, hdr["cap_thunks"][idx])

    orig_ec = uc.mem_read(EC_DIR_VA, 72 * 4)
    uc.mem_write(SHM_VMA + OFF_SHM_ORIG_EC, bytes(orig_ec))

    seen_live = set()
    for _slot, va, orig, h_idx in VTABLE_B_SLOTS:
        assert u32(uc, va) == orig
        if h_idx not in seen_live:
            w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + h_idx * 4, stub_live_fn if stub_live_fn else orig)
            seen_live.add(h_idx)
        w32(uc, va, hdr["live_thunks"][h_idx])

    w32(uc, SHM_VMA + OFF_SHM_VER, PROTO_VER)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    w32(uc, SHM_VMA + OFF_SHM_ACTIVE_BANK, 0)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 0)
    w32(uc, SHM_VMA + OFF_SHM_MAGIC, MAGIC)


def write_stock_slot_stub(uc: Uc, addr: int, stock_mat: list[int], stock_coef: list[int], stock_lut_ptr: int) -> int:
    """
    在 STUB_CODE_VA 编写一段轻量级 ARM EABI 函数，模拟原厂 slot_fn 填充 coord_out：
      - param2 + 0x64 -> coord_out
      - *(param2 + 0x58) -> p58 -> aux = *p58 -> aux + 0xAE
    为保持极简且确定性，用 Unicorn UC_HOOK_CODE 在 addr 处填入特征原厂数据并 BX LR。
    """
    from unicorn import UC_HOOK_CODE

    # 放一条 ARM `bx lr` (0xE12FFF1E) 在 addr
    uc.mem_write(addr, struct.pack("<I", 0xE12FFF1E))

    def on_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        coord_out = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        mu.mem_write(coord_out + 0x50, struct.pack("<9h", *stock_mat))
        mu.mem_write(coord_out + 0x36, struct.pack("<8h", *stock_coef))
        mu.mem_write(coord_out + 0x0C, bytes([0, 32, 32, 1, 0]))
        mu.mem_write(coord_out + 0x14, struct.pack("<I", stock_lut_ptr))
        mu.mem_write(coord_out + 0x18, b"\x00")
        p58 = struct.unpack("<I", mu.mem_read(p2 + 0x58, 4))[0]
        if p58 != 0:
            aux = struct.unpack("<I", mu.mem_read(p58, 4))[0]
            if aux != 0:
                mu.mem_write(aux + 0xAE, struct.pack("<9h", *stock_mat))

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=addr, end=addr + 3)
    return addr  # ARM 函数地址（偶数）


def setup_param2_and_r4(uc: Uc, base: int) -> tuple[int, int, int, int]:
    """分配 param1, param2, coord_out, aux 及供 CC_Packer* 消费的 r4 缓冲区。"""
    param1 = base
    param2 = base + 0x100
    coord_out = base + 0x300
    p58 = base + 0x500
    aux = base + 0x600
    r4_buf = base + 0x900
    hw_out_coef = base + 0xD00
    hw_out_lut = base + 0xE00

    uc.mem_write(base, b"\x00" * 0x1000)
    w32(uc, p58, aux)
    w32(uc, param2 + 0x58, p58)
    w32(uc, param2 + 0x64, coord_out)
    return param1, param2, coord_out, aux, r4_buf, hw_out_coef, hw_out_lut


@pytest.fixture(scope="module")
def fw_and_blob():
    assert FW_PATH.is_file(), f"缺少固件文件: {FW_PATH}"
    assert HOOK_BIN_PATH.is_file(), f"缺少编译产物: {HOOK_BIN_PATH}"
    return FW_PATH.read_bytes(), HOOK_BIN_PATH.read_bytes()


def test_header_and_vtable_signatures(fw_and_blob):
    fw_bytes, hook_blob = fw_and_blob
    assert len(hook_blob) <= CODE_SIZE
    hdr = parse_hook_header(hook_blob)
    assert hdr["hdr_magic"] == HDR_MAGIC
    assert hdr["proto_ver"] == PROTO_VER
    assert hdr["code_vma"] == CODE_VMA
    assert hdr["shm_vma"] == SHM_VMA
    assert hdr["bin_size"] == len(hook_blob)

    for fn in (hdr["sync_fn"],) + hdr["cap_thunks"] + hdr["live_thunks"]:
        assert (fn & 1) == 1
        assert CODE_VMA <= fn < CODE_VMA + len(hook_blob)

    for _slot, va, orig in VTABLE_A_SLOTS:
        assert struct.unpack_from("<I", fw_bytes, va - FW_BASE)[0] == orig
    for _slot, va, orig, _uniq in VTABLE_B_SLOTS:
        assert struct.unpack_from("<I", fw_bytes, va - FW_BASE)[0] == orig


def test_bypass_equivalence_and_readonly_guard(fw_and_blob):
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 12, -12, 5, 1018, 6, -8, 10, 1020]
    stock_coef = [100, -50, 200, 10, -20, 30, 40, -15]
    stock_lut_ptr = 0x63F00000

    stub_cap = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, stock_lut_ptr)
    stub_live = write_stock_slot_stub(uc, STUB_CODE_VA + 0x100, stock_mat, stock_coef, stock_lut_ptr)
    install_in_vm(uc, hdr, stub_cap_fn=stub_cap, stub_live_fn=stub_live)

    p1, p2, coord_out, aux, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)

    # 经 VTable A (slot 0) 与 VTable B (slot 8) 在 BYPASS 下执行
    fn_cap0 = u32(uc, VTABLE_A_VA + 0 * 4)
    call_arm_fn(uc, fn_cap0, (p1, p2))
    assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == stock_mat
    assert list(struct.unpack("<9h", uc.mem_read(aux + 0xAE, 18))) == stock_mat
    assert list(struct.unpack("<8h", uc.mem_read(coord_out + 0x36, 16))) == stock_coef
    assert u32(uc, coord_out + 0x14) == stock_lut_ptr
    assert uc.mem_read(coord_out + 0x0C, 1)[0] == 0

    fn_live8 = u32(uc, VTABLE_B_VA + 8 * 4)
    call_arm_fn(uc, fn_live8, (p1, p2))
    assert u32(uc, SHM_VMA + OFF_SHM_CAP_HITS) == 1
    assert u32(uc, SHM_VMA + OFF_SHM_LIVE_HITS) == 1
    assert u32(uc, SHM_VMA + OFF_SHM_BYPASS_HITS) == 2
    assert u32(uc, SHM_VMA + OFF_SHM_MAT_WRITES) == 0
    assert ro_violations == []


def test_cc_channel_isolation_and_real_packers(fw_and_blob):
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [11, 22, 33, 44, 55, 66, 77, 88]
    stock_lut_ptr = 0x63F01234
    stub_cap = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, stock_lut_ptr)
    stub_live = write_stock_slot_stub(uc, STUB_CODE_VA + 0x100, stock_mat, stock_coef, stock_lut_ptr)
    install_in_vm(uc, hdr, stub_cap_fn=stub_cap, stub_live_fn=stub_live)

    p1, p2, coord_out, aux, r4_buf, hw_coef, hw_lut = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS

    photo_mat = [1200, -100, 20, -30, 980, 50, 15, -40, 1100]
    live_mat = [1100, 40, -10, 0, 1024, 0, 0, -20, 960]
    photo_coef = [301, 302, 303, 304, 305, 306, 307, 308]
    live_coef = [-101, -102, -103, -104, 105, 106, 107, 108]
    lut3d_vals = [((i & 0x3F) << 16) | (((i * 3) & 0x3F) << 8) | ((i * 5) & 0x3F) for i in range(405)]

    uc.mem_write(bank0 + OFF_BANK_PHOTO_MAT, struct.pack("<9h", *photo_mat))
    uc.mem_write(bank0 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *live_mat))
    uc.mem_write(bank0 + OFF_BANK_PHOTO_COEF, struct.pack("<8h", *photo_coef))
    uc.mem_write(bank0 + OFF_BANK_LIVE_COEF, struct.pack("<8h", *live_coef))
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    uc.mem_write(bank0 + OFF_BANK_LUT3D, struct.pack("<405I", *lut3d_vals))

    # 1) 仅开启 MATRIX：校验 COEF8 和 LUT3D 保持原厂，且 photo vs live 各自生效
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_MATRIX)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 2 * 4), (p1, p2))
    assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == photo_mat
    assert list(struct.unpack("<9h", uc.mem_read(aux + 0xAE, 18))) == photo_mat
    assert list(struct.unpack("<8h", uc.mem_read(coord_out + 0x36, 16))) == stock_coef
    assert uc.mem_read(coord_out + 0x0C, 1)[0] == 0

    call_arm_fn(uc, u32(uc, VTABLE_B_VA + 4 * 4), (p1, p2))
    assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == live_mat
    assert list(struct.unpack("<8h", uc.mem_read(coord_out + 0x36, 16))) == stock_coef

    # 2) 仅开启 COEF8，且把 coord_out -> r4_buf (模拟 CC_Conv4) 喂入真实固件 CC_PackerCoef_63DEC44C
    w32(uc, bank0 + OFF_BANK_MASK, CH_COEF8)
    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 0 * 4), (p1, p2))
    assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == stock_mat
    assert list(struct.unpack("<8h", uc.mem_read(coord_out + 0x36, 16))) == photo_coef

    # CC_Conv4 复制 coord_out+0x36 (16B) -> r4_buf+0x2E，然后 CC_PackerCoef(hw_coef, r4_buf) 复制到 hw_coef+0..15
    uc.mem_write(r4_buf + 0x2E, bytes(uc.mem_read(coord_out + 0x36, 16)))
    call_arm_fn(uc, CC_PACKER_COEF_VA, (hw_coef, r4_buf))
    assert list(struct.unpack("<8h", uc.mem_read(hw_coef, 16))) == photo_coef

    # 3) 仅开启 LUT3D，测试 LiveView 3 帧脏刷新与真实 CC_Packer3DLUT_63DEC4A8
    w32(uc, bank0 + OFF_BANK_GEN, 2)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 2)

    fn_live10 = u32(uc, VTABLE_B_VA + 10 * 4)
    # 触发第 1 帧 (设 left=3 后立即递减至 2，do_write=1)
    call_arm_fn(uc, fn_live10, (p1, p2))
    assert uc.mem_read(coord_out + 0x18, 1)[0] == 1
    assert u32(uc, coord_out + 0x14) == bank0 + OFF_BANK_LUT3D
    # 第 2、3 帧继续刷新，第 4 帧停止置 1（直到 generation 再次递增）
    for expect in (1, 1, 0):
        call_arm_fn(uc, fn_live10, (p1, p2))
        assert uc.mem_read(coord_out + 0x18, 1)[0] == expect

    # Capture 帧每次必置 1，且写入 CC_Packer3DLUT 验证
    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 0 * 4), (p1, p2))
    assert uc.mem_read(coord_out + 0x18, 1)[0] == 1
    # 模拟 CC_Conv4 写 r4_buf+0xAC = lut_ptr, r4_buf+0xB0 = lut_write_flag
    w32(uc, r4_buf + 0xAC, u32(uc, coord_out + 0x14))
    uc.mem_write(r4_buf + 0xB0, bytes(uc.mem_read(coord_out + 0x18, 1)))
    call_arm_fn(uc, CC_PACKER_LUT3D_VA, (hw_lut, r4_buf))
    assert u32(uc, hw_lut + 0x14) == bank0 + OFF_BANK_LUT3D
    assert uc.mem_read(hw_lut + 0x18, 1)[0] == 1

    # 检查诊断回采快照记录了原厂值
    assert list(struct.unpack("<9h", uc.mem_read(SHM_VMA + OFF_SHM_SAMPLED_MAT, 18))) == stock_mat
    assert list(struct.unpack("<8h", uc.mem_read(SHM_VMA + OFF_SHM_SAMPLED_COEF, 16))) == stock_coef
    assert u32(uc, SHM_VMA + OFF_SHM_SAMPLED_LUT_PTR) == stock_lut_ptr
    assert ro_violations == []


def test_ec_gamma_real_firmware_knots(fw_and_blob):
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [0] * 8
    stub_cap = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, 0)
    install_in_vm(uc, hdr, stub_cap_fn=stub_cap, stub_live_fn=stub_cap)

    p1, p2, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)

    # 为真实 EC_Knots (0x63BE0148) 准备 r0 (in_ctx), r1 (out_ctx), r2 (tag_id), r3 (sub_arg)
    in_ctx = STUB_DATA_VA + 0x4000
    out_ctx = STUB_DATA_VA + 0x6000
    uc.mem_write(in_ctx, b"\x00" * 0x800)
    uc.mem_write(out_ctx, b"\x00" * 0x400)
    # Standard (gamma_id=0, sub=0)
    uc.mem_write(in_ctx + 0x636, bytes([0]))   # sub = 0
    uc.mem_write(in_ctx + 0x639, bytes([0]))   # gamma_id = 0
    uc.mem_write(in_ctx + 0x63B, bytes([3]))   # neutral opt = 3
    uc.mem_write(in_ctx + 0x63D, bytes([3]))
    uc.mem_write(in_ctx + 0x63F, bytes([7]))

    # 1) BYPASS 下跑真实 EC_Knots，应与原厂 sub=0 表 0x63EAB400 右移 6 位四舍五入完全一致
    call_arm_fn(uc, EC_KNOTS_VA, (in_ctx, out_ctx, 1, 0))
    got_stock = list(struct.unpack("<96I", uc.mem_read(out_ctx, 96 * 4)))
    raw_sub0 = struct.unpack_from("<96I", fw_bytes, 0x63EAB400 - FW_BASE)
    expected_stock = [
        1023 if (v >> 6) > 1022 and (v & 0x20) else ((v >> 6) + (1 if ((v & 0x20) and (v >> 6) <= 0x3FE) else 0))
        for v in raw_sub0
    ]
    assert got_stock == expected_stock

    # 2) 在 bank0 写入定制曲线 (sub0 与 sub1 明显不同)，经 VTable A 触发一次 CC post 同步 ec_dir
    exps_s0 = [2, 2, 3, 4, 4, 4, 4, 3, 3]
    exps_s1 = [2, 2, 3, 4, 4, 4, 3, 3, 4]
    y_bank0_s0 = [min(65500, i * 640 + 64) for i in range(96)]
    y_bank0_s1 = [min(65500, i * 512 + 320) for i in range(96)]
    bank0 = SHM_VMA + OFF_SHM_BANKS
    uc.mem_write(bank0 + OFF_BANK_EC0, struct.pack("<96I9I4I", *y_bank0_s0, *exps_s0, 12, 0, 1, 1))
    uc.mem_write(bank0 + OFF_BANK_EC1, struct.pack("<96I9I4I", *y_bank0_s1, *exps_s1, 12, 0, 0, 1))
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_GAMMA96)
    w32(uc, SHM_VMA + OFF_SHM_ACTIVE_BANK, 0)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    # 通过 VTable A 调用触发自动同步 EC 目录
    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 0 * 4), (p1, p2))
    assert u32(uc, SHM_VMA + OFF_SHM_EC_REDIR) == 1
    assert u32(uc, EC_DIR_VA + 0 * 4) == bank0 + OFF_BANK_EC0
    assert u32(uc, EC_DIR_VA + 1 * 4) == bank0 + OFF_BANK_EC1

    # 用真实 EC_Knots 跑 sub=0 与 sub=1
    uc.mem_write(in_ctx + 0x636, bytes([0]))
    call_arm_fn(uc, EC_KNOTS_VA, (in_ctx, out_ctx, 1, 0))
    got_b0_s0 = list(struct.unpack("<96I", uc.mem_read(out_ctx, 96 * 4)))
    exp_b0_s0 = [
        (v >> 6) + (1 if ((v & 0x20) and (v >> 6) <= 0x3FE) else 0)
        for v in y_bank0_s0
    ]
    assert got_b0_s0 == exp_b0_s0

    uc.mem_write(in_ctx + 0x636, bytes([1]))
    call_arm_fn(uc, EC_KNOTS_VA, (in_ctx, out_ctx, 1, 0))
    got_b0_s1 = list(struct.unpack("<96I", uc.mem_read(out_ctx, 96 * 4)))
    exp_b0_s1 = [
        (v >> 6) + (1 if ((v & 0x20) and (v >> 6) <= 0x3FE) else 0)
        for v in y_bank0_s1
    ]
    assert got_b0_s1 == exp_b0_s1

    # 3) 切换 Ping-Pong bank0 -> bank1，触发同步后验证无撕裂切换到 bank1 曲线
    bank1 = SHM_VMA + OFF_SHM_BANKS + BANK_SIZE
    y_bank1_s0 = [min(65500, 60000 - i * 320) for i in range(96)]
    uc.mem_write(bank1 + OFF_BANK_EC0, struct.pack("<96I9I4I", *y_bank1_s0, *exps_s0, 12, 0, 1, 1))
    uc.mem_write(bank1 + OFF_BANK_EC1, struct.pack("<96I9I4I", *y_bank1_s0, *exps_s1, 12, 0, 0, 1))
    w32(uc, bank1 + OFF_BANK_GEN, 2)
    w32(uc, bank1 + OFF_BANK_MASK, CH_GAMMA96)
    w32(uc, SHM_VMA + OFF_SHM_ACTIVE_BANK, 1)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 2)

    call_arm_fn(uc, u32(uc, VTABLE_B_VA + 2 * 4), (p1, p2))
    assert u32(uc, SHM_VMA + OFF_SHM_EC_REDIR) == 2

    uc.mem_write(in_ctx + 0x636, bytes([0]))
    call_arm_fn(uc, EC_KNOTS_VA, (in_ctx, out_ctx, 1, 0))
    got_b1_s0 = list(struct.unpack("<96I", uc.mem_read(out_ctx, 96 * 4)))
    exp_b1_s0 = [
        (v >> 6) + (1 if ((v & 0x20) and (v >> 6) <= 0x3FE) else 0)
        for v in y_bank1_s0
    ]
    assert got_b1_s0 == exp_b1_s0
    assert ro_violations == []


def test_uninstall_restores_stock_bytes(fw_and_blob):
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stub_cap = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, [0] * 8, 0)
    install_in_vm(uc, hdr, stub_cap_fn=stub_cap)

    p1, p2, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    uc.mem_write(
        bank0 + OFF_BANK_EC0,
        struct.pack("<96I9I4I", *([32768] * 96), 2, 2, 3, 4, 4, 4, 4, 3, 3, 12, 0, 1, 1),
    )
    w32(uc, bank0 + OFF_BANK_MASK, CH_GAMMA96 | CH_MATRIX)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)
    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 0 * 4), (p1, p2))
    assert u32(uc, SHM_VMA + OFF_SHM_EC_REDIR) == 1

    # 卸载：BYPASS -> sync_ec_dir_fn -> 恢复 VTable A/B -> 清零 magic
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    call_arm_fn(uc, hdr["sync_fn"], ())
    assert u32(uc, SHM_VMA + OFF_SHM_EC_REDIR) == 0

    for idx, (_slot, va, orig) in enumerate(VTABLE_A_SLOTS):
        w32(uc, va, orig)
    for _slot, va, orig, _h in VTABLE_B_SLOTS:
        w32(uc, va, orig)
    w32(uc, SHM_VMA + OFF_SHM_MAGIC, 0)

    # 核对整个可写 .data 与原厂 av-cam.bin 逐字节等价
    orig_data = fw_bytes[0x645E0000 - FW_BASE : len(fw_bytes)]
    cur_data = bytes(uc.mem_read(0x645E0000, len(orig_data)))
    # 注意 EC_Knots 本身并未在本次测试执行，仅检查 VTable 与 EC_DIR 所在区间完全恢复原厂
    assert uc.mem_read(0x645F0860, 0xC0) == fw_bytes[0x645F0860 - FW_BASE : 0x645F0860 - FW_BASE + 0xC0]
    assert uc.mem_read(EC_DIR_VA, 72 * 4) == fw_bytes[EC_DIR_VA - FW_BASE : EC_DIR_VA - FW_BASE + 72 * 4]
    assert cur_data[: 0x645F6000 - 0x645E0000] == orig_data[: 0x645F6000 - 0x645E0000]
    assert ro_violations == []


def test_vtable_b_slot1_lut_reset_intercepted(fw_and_blob):
    """验证 VTable B[1] (0x63DF11B9 -> 0x63de87b6 清零 LUT 通道) 被正确拦截并重武装 wr_flag。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [0] * 8
    stub_steady = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, 0x63F01234)
    install_in_vm(uc, hdr, stub_cap_fn=stub_steady, stub_live_fn=stub_steady)

    # 单独给 orig_live_fn[10] (对应 VTable B[1]) 装一个模拟 0x63de87b6 清零 LUT 的 stub
    stub_b1 = STUB_CODE_VA + 0x20
    uc.mem_write(stub_b1, struct.pack("<I", 0xE12FFF1E))

    def on_b1_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        mu.mem_write(co + 0x0C, b"\x00\x00\x00\x00\x00")
        mu.mem_write(co + 0x14, struct.pack("<I", 0))
        mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_b1_stub, begin=stub_b1, end=stub_b1 + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 10 * 4, stub_b1)

    p1, p2, coord_out, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    # B[16] 跑 4 帧，把第 1 次 generation 刷新的 3 帧额度消耗完
    fn_b16 = u32(uc, VTABLE_B_VA + 16 * 4)
    for expect in (1, 1, 1, 0):
        call_arm_fn(uc, fn_b16, (p1, p2))
        assert uc.mem_read(coord_out + 0x18, 1)[0] == expect

    # S1 半按触发 B[1]，stub 会清空 lut_enable/lut_ptr/wr_flag；Hook 必须拦截并强制恢复 + 重武装 wr_flag=1
    fn_b1 = u32(uc, VTABLE_B_VA + 1 * 4)
    call_arm_fn(uc, fn_b1, (p1, p2))
    assert uc.mem_read(coord_out + 0x0C, 1)[0] == 1
    assert u32(uc, coord_out + 0x14) == bank0 + OFF_BANK_LUT3D
    assert uc.mem_read(coord_out + 0x18, 1)[0] == 1
    assert u32(uc, SHM_VMA + OFF_SHM_LUT_RESET_HITS) >= 1
    assert u32(uc, SHM_VMA + OFF_SHM_LIVE_HOOK_HITS + 10 * 4) == 1

    # B[1] -> B[2] 后继几帧应保持 wr_flag=1 并逐步回落
    fn_b2 = u32(uc, VTABLE_B_VA + 2 * 4)
    call_arm_fn(uc, fn_b2, (p1, p2))
    assert uc.mem_read(coord_out + 0x18, 1)[0] == 1
    assert ro_violations == []


def test_matrix_mul_no_compounding_on_early_exit(fw_and_blob):
    """验证当 orig_fn (如 B[17]/B[11]) 条件跳过重写矩阵时，MATRIX_MUL 不会发生 M^N 连乘发散。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1200, -100, 0, 50, 1100, 0, 0, -80, 1250]
    live_mul = [2048, 0, 0, 0, 1536, 0, 0, 0, 1024]  # 对角线 2.0x, 1.5x, 1.0x
    expect_once = [2400, -200, 0, 75, 1650, 0, 0, -80, 1250]

    install_in_vm(uc, hdr)
    stub_skip = STUB_CODE_VA
    uc.mem_write(stub_skip, struct.pack("<I", 0xE12FFF1E))
    skip_state = {"calls": 0}

    def on_skip_stub(mu, _address, _size, _user):
        skip_state["calls"] += 1
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        if skip_state["calls"] == 1:
            # 仅第 1 帧写入原厂矩阵，随后全部模拟 conditional early-exit 不重写矩阵
            mu.mem_write(co + 0x50, struct.pack("<9h", *stock_mat))
            p58 = struct.unpack("<I", mu.mem_read(p2 + 0x58, 4))[0]
            aux = struct.unpack("<I", mu.mem_read(p58, 4))[0]
            mu.mem_write(aux + 0xAE, struct.pack("<9h", *stock_mat))
        mu.mem_write(co + 0x14, struct.pack("<I", 0x63F02000))

    uc.hook_add(UC_HOOK_CODE, on_skip_stub, begin=stub_skip, end=stub_skip + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_skip)  # orig_idx=8 -> VTable B[17]

    p1, p2, coord_out, aux, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_MATRIX | CH_LUT3D)
    w32(uc, bank0 + OFF_BANK_FLAGS, FLAG_MATRIX_MUL)
    uc.mem_write(bank0 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *live_mul))
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)
    for _ in range(5):
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == expect_once
        assert list(struct.unpack("<9h", uc.mem_read(aux + 0xAE, 18))) == expect_once

    assert u32(uc, SHM_VMA + OFF_SHM_MAT_SKIP_HITS) == 4

    # 切回 BYPASS 后若原厂仍跳过写盘，pre-hook 也必须还原为原厂矩阵而不是残留滤镜矩阵
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == stock_mat
    assert list(struct.unpack("<9h", uc.mem_read(aux + 0xAE, 18))) == stock_mat
    assert ro_violations == []


def test_dual_coord_out_switch_no_dma_storm_and_mat_cache(fw_and_blob):
    """验证 A/B 双缓冲 coord_out 各自独立完成 3 帧武装后，稳态交替切换保持 wr_flag=0（无 DMA 风暴）且矩阵互不串台。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    mat_a = [1000, 0, 0, 0, 1000, 0, 0, 0, 1000]
    mat_b = [1200, 0, 0, 0, 800, 0, 0, 0, 900]
    live_mul = [1536, 0, 0, 0, 1024, 0, 0, 0, 2048]  # 1.5x, 1.0x, 2.0x
    exp_a = [1500, 0, 0, 0, 1000, 0, 0, 0, 2000]
    exp_b = [1800, 0, 0, 0, 800, 0, 0, 0, 1800]

    install_in_vm(uc, hdr)
    stub_dual = STUB_CODE_VA
    uc.mem_write(stub_dual, struct.pack("<I", 0xE12FFF1E))
    inited = set()

    def on_dual_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        if co not in inited:
            inited.add(co)
            src_m = mat_a if co == STUB_DATA_VA + 0x300 else mat_b
            mu.mem_write(co + 0x50, struct.pack("<9h", *src_m))
        mu.mem_write(co + 0x14, struct.pack("<I", 0x63F03000))
        mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_dual_stub, begin=stub_dual, end=stub_dual + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_dual)

    p1, p2, coord_a, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_b = STUB_DATA_VA + 0x1200
    uc.mem_write(coord_b, b"\x00" * 0x100)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_MATRIX | CH_LUT3D)
    w32(uc, bank0 + OFF_BANK_FLAGS, FLAG_MATRIX_MUL)
    uc.mem_write(bank0 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *live_mul))
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)
    # coord_A 独立完成 3 帧 DMA 武装 (1, 1, 1, 0)
    for expect in (1, 1, 1, 0):
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(coord_a + 0x18, 1)[0] == expect
        assert list(struct.unpack("<9h", uc.mem_read(coord_a + 0x50, 18))) == exp_a

    # 切换到 coord_B，仅 coord_B 首次获得 3 帧武装 (1, 1, 1, 0) 并独立缓存矩阵
    w32(uc, p2 + 0x64, coord_b)
    for expect in (1, 1, 1, 0):
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(coord_b + 0x18, 1)[0] == expect
        assert list(struct.unpack("<9h", uc.mem_read(coord_b + 0x50, 18))) == exp_b

    # 双缓冲 A/B 稳态交替运行 20 帧：切回 A/B 均不再重武装 wr_flag=1，且矩阵保持隔离
    for fidx in range(20):
        co = coord_a if (fidx & 1) == 0 else coord_b
        exp_m = exp_a if (fidx & 1) == 0 else exp_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(co + 0x18, 1)[0] == 0
        assert list(struct.unpack("<9h", uc.mem_read(co + 0x50, 18))) == exp_m
    assert ro_violations == []


def test_still_en_drop_and_bypass_clean_restore(fw_and_blob):
    """回归真机 Still EN_DROP 不再每帧狂刷 wr_flag=1，且 ACTIVE -> BYPASS 完整清理 coord_out 矩阵与 3D LUT 字段。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    live_mul = [1536, 0, 0, 0, 1024, 0, 0, 0, 1024]
    exp_mat = [1536, 0, 0, 0, 1024, 0, 0, 0, 1024]

    install_in_vm(uc, hdr)
    stub_fn = STUB_CODE_VA
    uc.mem_write(stub_fn, struct.pack("<I", 0xE12FFF1E))

    stub_mode = {"kind": "still_en_drop"}

    def on_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        kind = stub_mode["kind"]
        if kind == "still_en_drop":
            # 模拟真机 Still 模式：保持 ptr=want_lut_ptr 不变，每帧把 LUT_ENABLE 置 0、wf 置 0
            mu.mem_write(co + 0x50, struct.pack("<9h", *stock_mat))
            mu.mem_write(co + 0x0C, b"\x00")
            mu.mem_write(co + 0x18, b"\x00")
        elif kind == "bypass_early_exit":
            # 模拟 BYPASS 下 orig_fn 早退，不写入任何 coord_out 字段
            pass
        elif kind == "movie_bypass_zero_ptr":
            # 模拟真机 Movie BYPASS 行为：只清 LUT_PTR=0, wf=0，未清理 en/by/bc
            mu.mem_write(co + 0x50, struct.pack("<9h", *stock_mat))
            mu.mem_write(co + 0x14, struct.pack("<I", 0))
            mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=stub_fn, end=stub_fn + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_fn)

    p1, p2, coord_a, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_b = STUB_DATA_VA + 0x1200
    for co in (coord_a, coord_b):
        uc.mem_write(co, b"\x00" * 0x100)
        uc.mem_write(co + 0x50, struct.pack("<9h", *stock_mat))
        # 初始化原厂基准 LUT_PTR = 0x63F01234（非 SHM）
        w32(uc, co + 0x14, 0x63F01234)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_MATRIX | CH_LUT3D)
    w32(uc, bank0 + OFF_BANK_FLAGS, FLAG_MATRIX_MUL)
    uc.mem_write(bank0 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *live_mul))
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0x07]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)

    # 1) Still EN_DROP：A/B 交替跑 20 帧，各自仅前 3 帧置 wr_flag=1，之后即使每帧 orig 把 en 清 0 也保持 wr_flag=0 且 lut_reset_hits==0
    for fidx in range(20):
        co = coord_a if (fidx & 1) == 0 else coord_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        per_coord_idx = fidx // 2
        exp_wf = 1 if per_coord_idx < 3 else 0
        assert uc.mem_read(co + 0x0C, 1)[0] == 1
        assert u32(uc, co + 0x14) == bank0 + OFF_BANK_LUT3D
        assert uc.mem_read(co + 0x18, 1)[0] == exp_wf
        assert list(struct.unpack("<9h", uc.mem_read(co + 0x50, 18))) == exp_mat
    assert u32(uc, SHM_VMA + OFF_SHM_LUT_RESET_HITS) == 0
    assert u32(uc, SHM_VMA + OFF_SHM_DIAG_SEQ) <= 6

    # 2) ACTIVE -> BYPASS（orig_fn 早退）：必须完整将 A/B 还原为原厂矩阵、en=0、by/bc/mf/bh=0、ptr=0x63F01234
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    stub_mode["kind"] = "bypass_early_exit"
    for co in (coord_a, coord_b):
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert list(struct.unpack("<9h", uc.mem_read(co + 0x50, 18))) == stock_mat
        assert list(uc.mem_read(co + 0x0C, 5)) == [0, 0, 0, 0, 0]
        assert u32(uc, co + 0x14) == 0x63F01234
        assert uc.mem_read(co + 0x18, 1)[0] == 0

    # 3) 再开启 ACTIVE 后切回 BYPASS 并模拟 Movie 仅清 ptr=0：不得残留 en=1, by=32, bc=32
    stub_mode["kind"] = "still_en_drop"
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)
    for co in (coord_a, coord_b):
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        # 因之前 BYPASS 清空了 coord_lut_gen，再激活应重新触发第 1 帧 wr_flag=1
        assert uc.mem_read(co + 0x18, 1)[0] == 1

    stub_mode["kind"] = "movie_bypass_zero_ptr"
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    for co in (coord_a, coord_b):
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert list(uc.mem_read(co + 0x0C, 5)) == [0, 0, 0, 0, 0]
        assert u32(uc, co + 0x14) == 0
        assert uc.mem_read(co + 0x18, 1)[0] == 0
    assert ro_violations == []


def test_capture_rearms_all_cached_liveview_coords(fw_and_blob):
    """验证拍照使用独立 Capture coord_out 后，切回 LiveView 时所有已缓存 LiveView coord_out 均重获 3 帧 LUT 补刷。"""
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [0] * 8
    stub_steady = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, 0x63F01234)
    install_in_vm(uc, hdr, stub_cap_fn=stub_steady, stub_live_fn=stub_steady)

    p1, p2, coord_a, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_b = STUB_DATA_VA + 0x1200
    coord_cap = STUB_DATA_VA + 0x1400
    uc.mem_write(coord_b, b"\x00" * 0x100)
    uc.mem_write(coord_cap, b"\x00" * 0x100)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)
    fn_cap0 = u32(uc, VTABLE_A_VA + 0 * 4)

    # 1) coord_a 与 coord_b 先在 LiveView 耗尽各自的 3 帧刷新额度 (1, 1, 1, 0)
    for co in (coord_a, coord_b):
        w32(uc, p2 + 0x64, co)
        for expect in (1, 1, 1, 0):
            call_arm_fn(uc, fn_b17, (p1, p2))
            assert uc.mem_read(co + 0x18, 1)[0] == expect

    # 2) 使用独立的 coord_cap 触发 Capture 拍照
    w32(uc, p2 + 0x64, coord_cap)
    call_arm_fn(uc, fn_cap0, (p1, p2))
    assert uc.mem_read(coord_cap + 0x18, 1)[0] == 1

    # 3) 拍完照回到 LiveView：拍照后短暂窗口（180 帧 @ ~30fps）维持 WF=1 以覆盖 Auto Review SRAM 冲刷，
    #    窗口耗尽后立即收敛到 WF=0（绝不永久每帧 DMA）
    for f in range(180):
        co = coord_a if (f & 1) == 0 else coord_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(co + 0x18, 1)[0] == 1, f"拍后窗口第 {f} 帧 WF 应保持为 1"

    for co in (coord_a, coord_b):
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(co + 0x18, 1)[0] == 0, f"拍后窗口耗尽后 WF 未收敛到 0"
    assert uc.mem_read(SHM_VMA + 477, 1)[0] == 0
    assert ro_violations == []


def test_capture_rearm_cleared_on_b1_mode_switch(fw_and_blob):
    """验证拍后 180 帧窗口期间若切入 B[1]（如切视频/S&Q），立即清零 pad1[0]，退出后仅标准 3 帧武装即收敛到 0。"""
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [0] * 8
    stub_steady = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, 0x63F01234)
    install_in_vm(uc, hdr, stub_cap_fn=stub_steady, stub_live_fn=stub_steady)

    p1, p2, coord_a, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_cap = STUB_DATA_VA + 0x1400
    uc.mem_write(coord_cap, b"\x00" * 0x100)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b1 = u32(uc, VTABLE_B_VA + 1 * 4)   # idx=10
    fn_b4 = u32(uc, VTABLE_B_VA + 4 * 4)   # idx=2
    fn_cap0 = u32(uc, VTABLE_A_VA + 0 * 4)

    # 先让 coord_a 稳态，再触发拍照
    w32(uc, p2 + 0x64, coord_a)
    for _ in range(4):
        call_arm_fn(uc, fn_b4, (p1, p2))
    w32(uc, p2 + 0x64, coord_cap)
    call_arm_fn(uc, fn_cap0, (p1, p2))
    assert uc.mem_read(SHM_VMA + 477, 1)[0] == 180

    # 切入 B[1]（模拟切视频/S&Q）：pad1[0] 立即清零
    w32(uc, p2 + 0x64, coord_a)
    call_arm_fn(uc, fn_b1, (p1, p2))
    assert uc.mem_read(SHM_VMA + 477, 1)[0] == 0

    # 回到 B[4]：仅获得标准 3 帧武装后立即收敛到 0
    wfs = []
    for _ in range(4):
        call_arm_fn(uc, fn_b4, (p1, p2))
        wfs.append(uc.mem_read(coord_a + 0x18, 1)[0])
    assert wfs == [1, 1, 1, 0], f"切入 B[1] 后未收敛为标准 3 帧武装: {wfs}"
    assert ro_violations == []


def test_invalid_stock_lut_ptr_sanitized_on_bypass_early_exit(fw_and_blob):
    """验证捕获到非法/垃圾原厂指针（如 0x786D6320 ' cmx' 或未对齐地址）时，BYPASS 早退一律安全清零而不写 wf=1。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    install_in_vm(uc, hdr)
    stub_fn = STUB_CODE_VA
    uc.mem_write(stub_fn, struct.pack("<I", 0xE12FFF1E))
    stub_state = {"early_exit": False}

    def on_stub(mu, _address, _size, _user):
        # 无论 ACTIVE 首次还是 BYPASS 早退，都不改写 LUT 字段，保留 pre-existing coord_out 状态或 SHM 指针
        if not stub_state["early_exit"]:
            p2 = mu.reg_read(UC_ARM_REG_R1)
            co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
            mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=stub_fn, end=stub_fn + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_fn)

    p1, p2, _, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)

    cases = [
        # (addr, initial_ptr, initial_en, expect_clean_zero, expect_ptr, expect_wf)
        (STUB_DATA_VA + 0x2000, 0x786D6320, 1, True, 0, 0),          # ASCII " cmx" 垃圾值 -> 安全清零
        (STUB_DATA_VA + 0x2100, 0x63F01235, 1, True, 0, 0),          # 固件区间内但未 4 字节对齐 -> 安全清零
        (STUB_DATA_VA + 0x2200, 0x64644000, 1, True, 0, 0),          # 超出 av-cam.bin 映射上界 -> 安全清零
        (STUB_DATA_VA + 0x2300, 0x63F01234, 1, False, 0x63F01234, 1),# 合法静态表 + en=1 -> 精准还原并置 wf=1
    ]

    for co, init_ptr, init_en, expect_zero, exp_ptr, exp_wf in cases:
        uc.mem_write(co, b"\x00" * 0x100)
        uc.mem_write(co + 0x0C, bytes([init_en, 32, 32, 1, 0]))
        w32(uc, co + 0x14, init_ptr)

        # 1) ACTIVE 态捕获初始指针，并将 LUT_PTR 覆写为 SHM 指针
        stub_state["early_exit"] = False
        w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert u32(uc, co + 0x14) == bank0 + OFF_BANK_LUT3D

        # 2) 切 BYPASS 并模拟 orig_fn 完全早退（coord_out+0x14 仍指向 SHM）
        stub_state["early_exit"] = True
        w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
        call_arm_fn(uc, fn_b17, (p1, p2))
        if expect_zero:
            assert list(uc.mem_read(co + 0x0C, 5)) == [0, 0, 0, 0, 0]
        else:
            assert uc.mem_read(co + 0x0C, 1)[0] == init_en
        assert u32(uc, co + 0x14) == exp_ptr
        assert uc.mem_read(co + 0x18, 1)[0] == exp_wf
    assert ro_violations == []


def test_lut_bypass_hi_passthrough(fw_and_blob):
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [11, 22, 33, 44, 55, 66, 77, 88]
    stub_cap = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, 0x63F01234)
    stub_live = write_stock_slot_stub(uc, STUB_CODE_VA + 0x100, stock_mat, stock_coef, 0x63F01234)
    install_in_vm(uc, hdr, stub_cap_fn=stub_cap, stub_live_fn=stub_live)

    p1, p2, coord_out, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0x05]))
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)

    # 1) BYPASS 态下透传原厂 0，不被 bank->lut_bypass_hi 污染
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 0 * 4), (p1, p2))
    assert uc.mem_read(coord_out + 0x10, 1)[0] == 0

    # 2) ACTIVE + CH_LUT3D 态下 capture 与 live 均精准将 bank->lut_bypass_hi 写入 coord_out + 0x10
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)
    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 0 * 4), (p1, p2))
    assert uc.mem_read(coord_out + 0x10, 1)[0] == 0x05

    uc.mem_write(bank0 + OFF_BANK_LUT_BYPASS_HI, bytes([0xA7]))
    call_arm_fn(uc, u32(uc, VTABLE_B_VA + 10 * 4), (p1, p2))
    assert uc.mem_read(coord_out + 0x10, 1)[0] == 0xA7
    assert ro_violations == []


def test_five_coord_pingpong_collision_and_skip_rewrite_no_mul_blowup(fw_and_blob):
    """复现并回归 S1 彩屏根因：3 个 Capture 占位 + 2 个 (va>>4)&3==3 同址碰撞 LiveView + 原厂跳过写盘时绝不发生 M^N 连乘。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1241, -205, -12, 62, 1116, -154, 30, -251, 1245]
    live_mul = [1075, 33, -87, -115, 1217, -77, -125, 4, 1146]
    photo_mul = [1081, 37, -97, -128, 1238, -86, -139, 5, 1160]
    exp_live = [1302, -158, -123, -68, 1368, -275, -118, -252, 1394]

    install_in_vm(uc, hdr)
    stub_cap = STUB_CODE_VA
    stub_live = STUB_CODE_VA + 0x40
    uc.mem_write(stub_cap, struct.pack("<I", 0xE12FFF1E))
    uc.mem_write(stub_live, struct.pack("<I", 0xE12FFF1E))
    inited = set()

    def on_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        if co not in inited:
            # 仅首次出现写入原厂矩阵，模拟后续所有 S1 对焦帧全部跳过重写 MAT3X3
            inited.add(co)
            mu.mem_write(co + 0x50, struct.pack("<9h", *stock_mat))
            p58 = struct.unpack("<I", mu.mem_read(p2 + 0x58, 4))[0]
            aux_p = struct.unpack("<I", mu.mem_read(p58, 4))[0]
            mu.mem_write(aux_p + 0xAE, struct.pack("<9h", *stock_mat))
        mu.mem_write(co + 0x14, struct.pack("<I", 0x63F02000))

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=stub_cap, end=stub_live + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_CAP + 0 * 4, stub_cap)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 2 * 4, stub_live)

    p1, p2, _, aux, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_MATRIX | CH_LUT3D)
    w32(uc, bank0 + OFF_BANK_FLAGS, FLAG_MATRIX_MUL)
    uc.mem_write(bank0 + OFF_BANK_PHOTO_MAT, struct.pack("<9h", *photo_mul))
    uc.mem_write(bank0 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *live_mul))
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    # 1. 先让 3 个 Capture coord_out 进入缓存（旧实现会占死 mat_cache[0..2]）
    cap_coords = [STUB_DATA_VA + 0x1000, STUB_DATA_VA + 0x1100, STUB_DATA_VA + 0x1200]
    fn_cap0 = u32(uc, VTABLE_A_VA + 0 * 4)
    for co in cap_coords:
        uc.mem_write(co, b"\x00" * 0x100)
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_cap0, (p1, p2))

    # 2. 两个 (va >> 4) & 3 == 3 同址碰撞的 LiveView Ping-Pong coord_out 交替跳过写盘 40 帧
    live_a = STUB_DATA_VA + 0x18FC  # (>>4)&3 == 3
    live_b = STUB_DATA_VA + 0x1BB4  # (>>4)&3 == 3
    for co in (live_a, live_b):
        uc.mem_write(co, b"\x00" * 0x100)

    fn_b4 = u32(uc, VTABLE_B_VA + 4 * 4)  # B[4] -> live_thunks[2]
    for fidx in range(40):
        co = live_a if (fidx & 1) == 0 else live_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b4, (p1, p2))
        got_mat = list(struct.unpack("<9h", uc.mem_read(co + 0x50, 18)))
        got_aux = list(struct.unpack("<9h", uc.mem_read(aux + 0xAE, 18)))
        assert got_mat == exp_live, f"帧 {fidx} co=0x{co:x} 发生连乘偏移: {got_mat}"
        assert got_aux == exp_live

    # 验证 diag_events 仅记录极少数初始事件（不再每帧 NEW_COORD 刷爆），且全部跳过帧均被安全复原
    assert u32(uc, SHM_VMA + OFF_SHM_MAT_SKIP_HITS) == 38
    assert u32(uc, SHM_VMA + OFF_SHM_DIAG_SEQ) <= 5
    assert ro_violations == []


def test_issue80_strong_lut3d_bypass_steady_flushes_sram_and_stops_dma(fw_and_blob):
    """复现并回归 Issue #80：强 3D LUT 切回 BYPASS 后，即便 orig_fn 稳态写 LUT_ENABLE=1/PTR=0/WF=0，也会触发 3 帧全零 3D LUT DMA 冲洗硬件 SRAM 并收敛。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [10, -20, 30, -40, 50, -60, 70, -80]
    install_in_vm(uc, hdr)

    stub_steady0 = STUB_CODE_VA
    uc.mem_write(stub_steady0, struct.pack("<I", 0xE12FFF1E))

    def on_steady0_stub(mu, _address, _size, _user):
        # 模拟真实 0x63aff918 state==0 稳态：写回 stock_mat/coef 且每帧写 LUT_ENABLE=1, BY=32, BC=32, MF=1, PTR=0, WF=0
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        mu.mem_write(co + 0x50, struct.pack("<9h", *stock_mat))
        mu.mem_write(co + 0x36, struct.pack("<8h", *stock_coef))
        mu.mem_write(co + 0x0C, bytes([1, 32, 32, 1, 0]))
        mu.mem_write(co + 0x14, struct.pack("<I", 0))
        mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_steady0_stub, begin=stub_steady0, end=stub_steady0 + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_steady0)

    p1, p2, coord_a, _, r4_buf, _, hw_lut = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_b = STUB_DATA_VA + 0x1200
    uc.mem_write(coord_b, b"\x00" * 0x100)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    live_mat = [1150, -120, 30, 40, 960, -50, -20, 60, 1080]
    live_coef = [200, -150, 180, -120, 140, 160, 190, 210]
    lut3d_vals = [0x00102030 + (i & 0xF) for i in range(405)]
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_MATRIX | CH_COEF8 | CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *live_mat))
    uc.mem_write(bank0 + OFF_BANK_LIVE_COEF, struct.pack("<8h", *live_coef))
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    uc.mem_write(bank0 + OFF_BANK_LUT3D, struct.pack("<405I", *lut3d_vals))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)

    # 1) ACTIVE 态污染硬件 3D LUT SRAM（A/B 双缓冲切换）
    for fidx in range(4):
        co = coord_a if (fidx & 1) == 0 else coord_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert u32(uc, co + 0x14) == bank0 + OFF_BANK_LUT3D
        assert uc.mem_read(co + 0x18, 1)[0] == 1
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 1

    # 2) 切回 BYPASS（模拟用户关闭强效果滤镜），观察 A/B 各帧演变：
    #    - coord_a 首帧 & coord_b 首帧：先清净各自残留 dirty 槽位
    #    - 随后 3 帧：因 hw_lut3d_dirty==1 且原厂稳态未发 DMA，强制用 zero_lut3d_hw + wf=1 冲洗硬件 SRAM
    #    - 第 6 帧起：hw_lut3d_dirty==0，稳态彻底收敛到 PTR=0, WF=0（零 DMA 风暴）
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    flush_frames = []
    for fidx in range(12):
        co = coord_a if (fidx & 1) == 0 else coord_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert list(struct.unpack("<9h", uc.mem_read(co + 0x50, 18))) == stock_mat
        assert list(struct.unpack("<8h", uc.mem_read(co + 0x36, 16))) == stock_coef
        ptr = u32(uc, co + 0x14)
        wf = uc.mem_read(co + 0x18, 1)[0]
        if wf == 1:
            assert ptr == SHM_VMA + OFF_SHM_ZERO_LUT3D_HW
            assert uc.mem_read(co + 0x0C, 1)[0] == 1
            # 经真实固件 CC_Packer3DLUT 验证写出的 405 字零恒等 LUT 地址合法
            w32(uc, r4_buf + 0xAC, ptr)
            uc.mem_write(r4_buf + 0xB0, bytes([wf]))
            call_arm_fn(uc, CC_PACKER_LUT3D_VA, (hw_lut, r4_buf))
            assert u32(uc, hw_lut + 0x14) == SHM_VMA + OFF_SHM_ZERO_LUT3D_HW
            assert struct.unpack("<405I", uc.mem_read(ptr, 405 * 4)) == (0,) * 405
            flush_frames.append(fidx)
        else:
            assert ptr == 0

    assert flush_frames == [2, 3, 4], f"预期第 2/3/4 帧执行 3 帧 SRAM 冲洗，实际={flush_frames}"
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 0
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_FLUSH_LEFT) == 0

    # 3) 再次切回 ACTIVE，确认仍可正常重新武装插件 LUT 且清空冲洗状态
    w32(uc, bank0 + OFF_BANK_GEN, 2)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 2)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)
    w32(uc, p2 + 0x64, coord_a)
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert u32(uc, coord_a + 0x14) == bank0 + OFF_BANK_LUT3D
    assert uc.mem_read(coord_a + 0x18, 1)[0] == 1
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 1
    assert ro_violations == []


def test_issue80_lut_st_safe_nudge_allows_stock_3dlut_rebuild(fw_and_blob):
    """验证 LiveView 下当 lut_st 合法且状态机空闲时，zvp_cc_pre 安全唤醒原厂重算并完整放行动态 DRAM 原厂 3D LUT DMA。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)
    install_in_vm(uc, hdr)

    stub_lv = STUB_CODE_VA
    uc.mem_write(stub_lv, struct.pack("<I", 0xE12FFF1E))
    dram_lut_buf = STUB_DATA_VA + 0x3000  # 模拟原厂动态 DRAM 3D LUT（位于 STUB_DATA，非固件静态区）
    lut_st = STUB_DATA_VA + 0x4000
    uc.mem_write(dram_lut_buf, b"\x11" * 0x654)
    uc.mem_write(lut_st, b"\x00" * 0x800)
    w32(uc, lut_st + 0x6B8, dram_lut_buf)  # 模拟已分配的原厂 LUT DRAM 缓冲区

    def on_lv_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        st = struct.unpack("<I", mu.mem_read(p2 + 0x68, 4))[0]
        state = mu.mem_read(st + 0x27, 1)[0]
        if state == 1:
            # 模拟 0x63aff918 state==1：重算原厂 Vivid 3D LUT 到 dram_lut_buf 并置 wf=1
            mu.mem_write(co + 0x0C, bytes([1, 32, 32, 1, 0]))
            mu.mem_write(co + 0x14, struct.pack("<I", dram_lut_buf))
            mu.mem_write(co + 0x18, b"\x01")
            mu.mem_write(st + 0x27, b"\x02")
        elif state == 2:
            mu.mem_write(co + 0x0C, bytes([1, 32, 32, 1, 0]))
            mu.mem_write(co + 0x14, struct.pack("<I", 0))
            mu.mem_write(co + 0x18, b"\x00")
            mu.mem_write(st + 0x27, b"\x00")
        else:
            mu.mem_write(co + 0x0C, bytes([1, 32, 32, 1, 0]))
            mu.mem_write(co + 0x14, struct.pack("<I", 0))
            mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_lv_stub, begin=stub_lv, end=stub_lv + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_lv)

    p1, p2, coord_out, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    w32(uc, p2 + 0x68, lut_st)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert u32(uc, coord_out + 0x14) == bank0 + OFF_BANK_LUT3D
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 1

    # 切回 BYPASS：zvp_cc_pre 将 lut_st[0x27] 置 1 唤醒原厂重建，zvp_cc_post 放行 dram_lut_buf 并清零脏位
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert u32(uc, coord_out + 0x14) == dram_lut_buf
    assert uc.mem_read(coord_out + 0x18, 1)[0] == 1
    assert uc.mem_read(coord_out + 0x0C, 1)[0] == 1
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 0
    assert uc.mem_read(lut_st + 0x27, 1)[0] == 2

    # 后续帧 state 2 -> 0 稳态，不再被 zero_lut3d_hw 覆盖
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert u32(uc, coord_out + 0x14) == 0
    assert uc.mem_read(coord_out + 0x18, 1)[0] == 0
    assert uc.mem_read(lut_st + 0x27, 1)[0] == 0
    assert ro_violations == []


def test_issue80_skip_frame_on_bypass_restores_matrix_and_coef8(fw_and_blob):
    """验证即使未开启 MATRIX_MUL（覆盖矩阵）且开启 COEF8+LUT3D，当 BYPASS 瞬间 orig_fn 跳过写盘时仍完整恢复原厂矩阵与 coef8 并冲洗 SRAM。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)
    install_in_vm(uc, hdr)

    stock_mat = [1050, -30, 15, 20, 1020, -10, -25, 18, 1060]
    stock_coef = [-120, 40, -107, 15, 30, 45, 60, 75]
    live_mat = [1400, 0, 0, 0, 900, 0, 0, 0, 800]
    live_coef = [333, -222, 111, -55, 190, 210, 230, 250]

    stub_skip = STUB_CODE_VA
    uc.mem_write(stub_skip, struct.pack("<I", 0xE12FFF1E))
    state = {"skip": False}

    def on_skip(mu, _address, _size, _user):
        if not state["skip"]:
            p2 = mu.reg_read(UC_ARM_REG_R1)
            co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
            mu.mem_write(co + 0x50, struct.pack("<9h", *stock_mat))
            p58 = struct.unpack("<I", mu.mem_read(p2 + 0x58, 4))[0]
            aux_p = struct.unpack("<I", mu.mem_read(p58, 4))[0]
            mu.mem_write(aux_p + 0xAE, struct.pack("<9h", *stock_mat))
            mu.mem_write(co + 0x36, struct.pack("<8h", *stock_coef))
            mu.mem_write(co + 0x0C, bytes([1, 32, 32, 1, 0]))
            mu.mem_write(co + 0x14, struct.pack("<I", 0))
            mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_skip, begin=stub_skip, end=stub_skip + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_skip)

    p1, p2, coord_out, aux, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_MATRIX | CH_COEF8 | CH_LUT3D)
    w32(uc, bank0 + OFF_BANK_FLAGS, 0)  # 非 MATRIX_MUL 覆盖型矩阵
    uc.mem_write(bank0 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *live_mat))
    uc.mem_write(bank0 + OFF_BANK_LIVE_COEF, struct.pack("<8h", *live_coef))
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == live_mat
    assert list(struct.unpack("<8h", uc.mem_read(coord_out + 0x36, 16))) == live_coef
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 1

    # 切 BYPASS 且 orig_fn 从第一帧起就完全跳过写盘
    state["skip"] = True
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)

    # 第 1 帧：matrix/aux/coef8 立刻恢复原厂值，LUT3D 清净退出
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert list(struct.unpack("<9h", uc.mem_read(coord_out + 0x50, 18))) == stock_mat
    assert list(struct.unpack("<9h", uc.mem_read(aux + 0xAE, 18))) == stock_mat
    assert list(struct.unpack("<8h", uc.mem_read(coord_out + 0x36, 16))) == stock_coef
    assert u32(uc, coord_out + 0x14) == 0

    # 第 2..4 帧：触发 3 帧零表 SRAM 冲洗；第 5 帧若 orig_fn 仍跳过写盘，SHM zero_lut3d_hw 指针也被安全收回至 0
    for expect_wf, expect_ptr in [(1, SHM_VMA + OFF_SHM_ZERO_LUT3D_HW),
                                   (1, SHM_VMA + OFF_SHM_ZERO_LUT3D_HW),
                                   (1, SHM_VMA + OFF_SHM_ZERO_LUT3D_HW),
                                   (0, 0)]:
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(coord_out + 0x18, 1)[0] == expect_wf
        assert u32(uc, coord_out + 0x14) == expect_ptr
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 0
    assert ro_violations == []


def test_issue80_capture_to_bypass_and_non_lut_bank_flush(fw_and_blob):
    """验证仅 Capture 写入 3D LUT 后直接切 BYPASS（LiveView 新接管），以及从 CH_LUT3D 切到纯 CH_MATRIX 银行时均冲洗硬件 SRAM。"""
    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)

    stock_mat = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
    stock_coef = [0] * 8
    stub_steady = write_stock_slot_stub(uc, STUB_CODE_VA, stock_mat, stock_coef, 0)
    install_in_vm(uc, hdr, stub_cap_fn=stub_steady, stub_live_fn=stub_steady)

    p1, p2, coord_live, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_cap = STUB_DATA_VA + 0x1400
    uc.mem_write(coord_cap, b"\x00" * 0x100)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    # 1) 仅 Capture 写一次强 3D LUT（coord_live 尚未被 ACTIVE 写过）
    w32(uc, p2 + 0x64, coord_cap)
    call_arm_fn(uc, u32(uc, VTABLE_A_VA + 0 * 4), (p1, p2))
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 1

    # 2) 直接切回 BYPASS 并改由 coord_live 接管：coord_live 须立即执行 3 帧零表 SRAM 冲洗
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_BYPASS)
    w32(uc, p2 + 0x64, coord_live)
    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)
    for exp_wf in (1, 1, 1, 0):
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(coord_live + 0x18, 1)[0] == exp_wf
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 0

    # 3) 切回 ACTIVE+CH_LUT3D 后，再切到仅含 CH_MATRIX（无 CH_LUT3D）的 ACTIVE 银行，同样触发冲洗
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)
    call_arm_fn(uc, fn_b17, (p1, p2))
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 1

    bank1 = SHM_VMA + OFF_SHM_BANKS + BANK_SIZE
    w32(uc, bank1 + OFF_BANK_GEN, 2)
    w32(uc, bank1 + OFF_BANK_MASK, CH_MATRIX)
    uc.mem_write(bank1 + OFF_BANK_LIVE_MAT, struct.pack("<9h", *stock_mat))
    w32(uc, SHM_VMA + OFF_SHM_ACTIVE_BANK, 1)
    w32(uc, SHM_VMA + OFF_SHM_GEN, 2)

    wfs = []
    for _ in range(5):
        call_arm_fn(uc, fn_b17, (p1, p2))
        wfs.append(uc.mem_read(coord_live + 0x18, 1)[0])
    assert wfs == [0, 1, 1, 1, 0]
    assert u32(uc, SHM_VMA + OFF_SHM_HW_LUT3D_DIRTY) == 0
    assert ro_violations == []


def test_issue125_sq_steady_ptr_zero_no_dma_storm(fw_and_blob):
    """复现并回归 Issue #125：S&Q / 录像 0x63aff918 稳态每帧写 LUT_PTR=0, WF=0（无论 EN=1 或 EN=0），
    完成初始 3 帧武装后必须收敛到 WF=0 且 lut_reset_hits==0，杜绝每帧 1620B DMA 竞争引发边缘闪动黑线。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)
    install_in_vm(uc, hdr)

    stub_sq = STUB_CODE_VA
    uc.mem_write(stub_sq, struct.pack("<I", 0xE12FFF1E))
    sq_cfg = {"en": 1}

    def on_sq_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        mu.mem_write(co + 0x0C, bytes([sq_cfg["en"], 32, 32, 1, 0]))
        mu.mem_write(co + 0x14, struct.pack("<I", 0))
        mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_sq_stub, begin=stub_sq, end=stub_sq + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_sq)  # B[17]

    p1, p2, coord_a, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_b = STUB_DATA_VA + 0x1200
    uc.mem_write(coord_b, b"\x00" * 0x100)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)

    # 1) S&Q 稳态 (EN=1, PTR=0, WF=0) A/B 双缓冲交替 20 帧：各自仅前 3 帧 WF=1，之后全为 0
    for fidx in range(20):
        co = coord_a if (fidx & 1) == 0 else coord_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        per_coord = fidx // 2
        exp_wf = 1 if per_coord < 3 else 0
        assert uc.mem_read(co + 0x0C, 1)[0] == 1
        assert u32(uc, co + 0x14) == bank0 + OFF_BANK_LUT3D
        assert uc.mem_read(co + 0x18, 1)[0] == exp_wf

    # 2) 标准创意风格稳态 (EN=0, PTR=0, WF=0) 再跑 10 帧：同样保持 WF=0，不重武装
    sq_cfg["en"] = 0
    for fidx in range(10):
        co = coord_a if (fidx & 1) == 0 else coord_b
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b17, (p1, p2))
        assert uc.mem_read(co + 0x0C, 1)[0] == 1
        assert u32(uc, co + 0x14) == bank0 + OFF_BANK_LUT3D
        assert uc.mem_read(co + 0x18, 1)[0] == 0

    assert u32(uc, SHM_VMA + OFF_SHM_LUT_RESET_HITS) == 0
    assert ro_violations == []


def test_issue125_skip_frame_does_not_echo_stale_lut_write_flag(fw_and_blob):
    """回归：orig_fn 条件早退不改写 coord_out+0x18 时，zvp_cc_pre 必须先清零上一帧插件置位的 WF=1，
    防止第 4 帧起自激回环引发永久每帧 3D LUT DMA 风暴。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)
    install_in_vm(uc, hdr)

    stub_skip = STUB_CODE_VA
    uc.mem_write(stub_skip, struct.pack("<I", 0xE12FFF1E))

    def on_skip_stub(mu, _address, _size, _user):
        # 模拟原厂完全早退：不触碰 LUT_WRITE_FLAG，保留进入前状态
        pass

    uc.hook_add(UC_HOOK_CODE, on_skip_stub, begin=stub_skip, end=stub_skip + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 8 * 4, stub_skip)  # B[17]

    p1, p2, coord_out, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b17 = u32(uc, VTABLE_B_VA + 17 * 4)
    wfs = []
    for _ in range(10):
        call_arm_fn(uc, fn_b17, (p1, p2))
        wfs.append(uc.mem_read(coord_out + 0x18, 1)[0])
    assert wfs == [1, 1, 1, 0, 0, 0, 0, 0, 0, 0], f"早退帧发生 WF=1 自激风暴: {wfs}"
    assert ro_violations == []


def test_b1_b2_transition_burn_rearms_all_coords_on_commit(fw_and_blob):
    """复现真机黑匣子：唤醒/拍后经 B[1] (idx=10) -> B[2] (idx=0) 连续 10 帧耗尽刷新额度后，
    一旦进入 B[3] (idx=1) / B[4] (idx=2) 提交槽位，必须重武装全部已缓存 coord_out 槽位 3 帧并最终收敛到 0。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)
    install_in_vm(uc, hdr)

    stub_fn = STUB_CODE_VA
    uc.mem_write(stub_fn, struct.pack("<I", 0xE12FFF1E))

    def on_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        mu.mem_write(co + 0x0C, bytes([1, 32, 32, 1, 0]))
        mu.mem_write(co + 0x14, struct.pack("<I", 0x63F01234))
        mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=stub_fn, end=stub_fn + 3)
    for h_idx in (0, 1, 2, 10):
        w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + h_idx * 4, stub_fn)

    p1, p2, coord_a, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    coord_b = STUB_DATA_VA + 0x1200
    uc.mem_write(coord_b, b"\x00" * 0x100)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b1 = u32(uc, VTABLE_B_VA + 1 * 4)   # idx=10
    fn_b2 = u32(uc, VTABLE_B_VA + 2 * 4)   # idx=0
    fn_b3 = u32(uc, VTABLE_B_VA + 3 * 4)   # idx=1
    fn_b4 = u32(uc, VTABLE_B_VA + 4 * 4)   # idx=2

    # 1) 模拟唤醒过渡：B[1] 1 帧 + B[2] 10 帧（双缓冲交替），提前耗尽各自 3 帧配额
    w32(uc, p2 + 0x64, coord_a)
    call_arm_fn(uc, fn_b1, (p1, p2))
    b2_wfs_a, b2_wfs_b = [], []
    for i in range(10):
        co = coord_b if (i & 1) == 0 else coord_a
        w32(uc, p2 + 0x64, co)
        call_arm_fn(uc, fn_b2, (p1, p2))
        (b2_wfs_b if co == coord_b else b2_wfs_a).append(uc.mem_read(co + 0x18, 1)[0])
    assert b2_wfs_a[-1] == 0 and b2_wfs_b[-1] == 0

    # 2) 退出 B[2] 进入提交槽位 B[3]/B[4]：coord_a 与 coord_b 均须重新获得 3 帧 WF=1 并随后归零
    w32(uc, p2 + 0x64, coord_a)
    wfs_a = []
    call_arm_fn(uc, fn_b3, (p1, p2))
    wfs_a.append(uc.mem_read(coord_a + 0x18, 1)[0])
    for _ in range(3):
        call_arm_fn(uc, fn_b4, (p1, p2))
        wfs_a.append(uc.mem_read(coord_a + 0x18, 1)[0])
    assert wfs_a == [1, 1, 1, 0], f"coord_a 离开 B[2] 未重武装 3 帧: {wfs_a}"

    w32(uc, p2 + 0x64, coord_b)
    wfs_b = []
    for _ in range(4):
        call_arm_fn(uc, fn_b4, (p1, p2))
        wfs_b.append(uc.mem_read(coord_b + 0x18, 1)[0])
    assert wfs_b == [1, 1, 1, 0], f"coord_b 离开 B[2] 未重武装 3 帧: {wfs_b}"
    assert ro_violations == []


def test_uc_sram_bank_switch_rearms_once_then_settles(fw_and_blob):
    """验证 4K 双管线 / 模式切换导致 uc_SRAM ([param1->0 + 0x256]) 从 2 切到 3 时精准重武装 3 帧，
    随后在 2 <-> 3 之间稳态交替保持 WF=0（零 DMA 风暴）。"""
    from unicorn import UC_HOOK_CODE

    fw_bytes, hook_blob = fw_and_blob
    uc, ro_violations = make_vm(fw_bytes, hook_blob)
    hdr = parse_hook_header(hook_blob)
    install_in_vm(uc, hdr)

    stub_fn = STUB_CODE_VA
    uc.mem_write(stub_fn, struct.pack("<I", 0xE12FFF1E))

    def on_stub(mu, _address, _size, _user):
        p2 = mu.reg_read(UC_ARM_REG_R1)
        co = struct.unpack("<I", mu.mem_read(p2 + 0x64, 4))[0]
        mu.mem_write(co + 0x0C, bytes([1, 32, 32, 1, 0]))
        mu.mem_write(co + 0x14, struct.pack("<I", 0))
        mu.mem_write(co + 0x18, b"\x00")

    uc.hook_add(UC_HOOK_CODE, on_stub, begin=stub_fn, end=stub_fn + 3)
    w32(uc, SHM_VMA + OFF_SHM_ORIG_LIVE + 2 * 4, stub_fn)  # B[4]

    p1, p2, coord_a, *_ = setup_param2_and_r4(uc, STUB_DATA_VA)
    p0 = STUB_DATA_VA + 0x1600
    uc.mem_write(p0, b"\x00" * 0x400)
    w32(uc, p1, p0)

    bank0 = SHM_VMA + OFF_SHM_BANKS
    w32(uc, bank0 + OFF_BANK_GEN, 1)
    w32(uc, bank0 + OFF_BANK_MASK, CH_LUT3D)
    uc.mem_write(bank0 + OFF_BANK_LUT_BY, bytes([32, 32, 1, 0]))
    w32(uc, SHM_VMA + OFF_SHM_GEN, 1)
    w32(uc, SHM_VMA + OFF_SHM_MODE, MODE_ACTIVE)

    fn_b4 = u32(uc, VTABLE_B_VA + 4 * 4)

    # 1) uc_SRAM = 2 完成 3 帧武装并收敛
    uc.mem_write(p0 + 0x256, bytes([2]))
    wfs_2 = []
    for _ in range(4):
        call_arm_fn(uc, fn_b4, (p1, p2))
        wfs_2.append(uc.mem_read(coord_a + 0x18, 1)[0])
    assert wfs_2 == [1, 1, 1, 0], f"uc_SRAM=2 初始序列异常: {wfs_2}"

    # 2) 切换到未见过的 uc_SRAM = 3：重武装 3 帧并收敛
    uc.mem_write(p0 + 0x256, bytes([3]))
    wfs_3 = []
    for _ in range(4):
        call_arm_fn(uc, fn_b4, (p1, p2))
        wfs_3.append(uc.mem_read(coord_a + 0x18, 1)[0])
    assert wfs_3 == [1, 1, 1, 0], f"uc_SRAM=3 切换序列异常: {wfs_3}"

    # 3) 在已见过的 2 <-> 3 之间交替 10 帧：全部保持 WF=0
    for i in range(10):
        uc.mem_write(p0 + 0x256, bytes([2 if (i & 1) == 0 else 3]))
        call_arm_fn(uc, fn_b4, (p1, p2))
        assert uc.mem_read(coord_a + 0x18, 1)[0] == 0
    assert ro_violations == []
