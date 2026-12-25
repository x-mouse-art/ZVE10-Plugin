#!/usr/bin/env python3
"""
PC 端通过 USB 3.2 Vendor Opcode 0x9F06 只读拉取 ZVP_CRAW SHM(256B)+DBG(4096B)，
对比 STILL (拍照 RdcW0 激活时) 与 REC (录像 W1 激活时) 的硬件时钟/Mux/AIF/Rdc 寄存器差异。
"""

import argparse
import ctypes
import struct
import sys
from typing import Optional

import usb.core
import usb.util

from bench_usb_rec import (
    build_ptp_cmd,
    find_pc_remote_device,
    get_libusb_backend,
    read_ptp_container,
    resolve_bulk_endpoints,
    send_get_device_info,
)

ZVP_OP_START = 0x9F03
ZVP_OP_STOP = 0x9F04
ZVP_OP_DBG_DUMP = 0x9F06

PTP_TYPE_DATA = 2
PTP_TYPE_RESP = 3

LIRO_MODES = {
    "bypass": 0,
    "spy": 1,
    "2k": 2,
    "w0": 3,
}


class ZvpCrawShm(ctypes.LittleEndianStructure):
    _pack_ = 4
    _fields_ = [
        ("magic", ctypes.c_uint32),
        ("version", ctypes.c_uint32),
        ("mode", ctypes.c_uint32),
        ("flags", ctypes.c_uint32),
        ("rec_state", ctypes.c_uint32),
        ("target_enc_type", ctypes.c_uint32),
        ("target_w", ctypes.c_uint32),
        ("target_h", ctypes.c_uint32),
        ("ring_base_pa", ctypes.c_uint32),
        ("ring_total_bytes", ctypes.c_uint32),
        ("frame_stride", ctypes.c_uint32),
        ("slot_count", ctypes.c_uint32),
        ("write_seq", ctypes.c_uint32),
        ("read_seq", ctypes.c_uint32),
        ("drop_seq", ctypes.c_uint32),
        ("audio_ptr", ctypes.c_uint32),
        ("seq_calls", ctypes.c_uint32),
        ("seq_last_r0", ctypes.c_uint32),
        ("seq_last_r1", ctypes.c_uint32),
        ("seq_last_r2", ctypes.c_uint32),
        ("rdc_calls", ctypes.c_uint32),
        ("rdc_last_this", ctypes.c_uint32),
        ("rdc_last_enc", ctypes.c_uint32),
        ("rdc_last_w", ctypes.c_uint32),
        ("rdc_last_h", ctypes.c_uint32),
        ("aif_calls", ctypes.c_uint32),
        ("aif_last_this", ctypes.c_uint32),
        ("aif_last_r1", ctypes.c_uint32),
        ("aif_last_port", ctypes.c_uint32),
        ("ifmt_s4_calls", ctypes.c_uint32),
        ("ifmt_s10_calls", ctypes.c_uint32),
        ("isr_calls", ctypes.c_uint32),
        ("rdc_cfg_calls", ctypes.c_uint32),
        ("rdc_cfg_last_this", ctypes.c_uint32),
        ("rdc_cfg_last_r1", ctypes.c_uint32),
        ("rdc_cfg_last_r2", ctypes.c_uint32),
        ("rdc_cfg_last_r3", ctypes.c_uint32),
        ("last_ring_pa_written", ctypes.c_uint32),
        ("state_calls", ctypes.c_uint32),
        ("state_last_msg_hs", ctypes.c_uint32),
        ("orig_seq_movie", ctypes.c_uint32),
        ("orig_rdcw0_s7", ctypes.c_uint32),
        ("orig_camrdc_cfg", ctypes.c_uint32),
        ("orig_camaif_s4", ctypes.c_uint32),
        ("orig_ifmt_s4", ctypes.c_uint32),
        ("orig_ifmt_s10", ctypes.c_uint32),
        ("hook_installed_mask", ctypes.c_uint32),
        ("payload_bytes", ctypes.c_uint32),
        ("dfe_rdc_calls", ctypes.c_uint32),
        ("dfe_rdc_enc", ctypes.c_uint32),
        ("dfe_rdc_w", ctypes.c_uint32),
        ("dfe_rdc_h", ctypes.c_uint32),
        ("dfe_rdc2_calls", ctypes.c_uint32),
        ("dfe_main_calls", ctypes.c_uint32),
        ("dfe_main_r0", ctypes.c_uint32),
        ("orig_dfe_rdc_s10", ctypes.c_uint32),
        ("orig_dfe_rdc_cfg", ctypes.c_uint32),
        ("orig_dfe_main", ctypes.c_uint32),
        ("rdc_last_lr", ctypes.c_uint32),
        ("orig_state_hdl", ctypes.c_uint32),
        ("orig_dfe_rdcw0", ctypes.c_uint32),
        ("state_last_this", ctypes.c_uint32),
        ("dfe_rdcw0_calls", ctypes.c_uint32),
        ("dfe_rdcw0_last_cfg", ctypes.c_uint32),
    ]


class ZvpCrawDbg(ctypes.LittleEndianStructure):
    _pack_ = 4
    _fields_ = [
        ("magic", ctypes.c_uint32),
        ("camaif0_en_calls", ctypes.c_uint32),
        ("camaif0_dis_calls", ctypes.c_uint32),
        ("camaif_port_hits", ctypes.c_uint32 * 8),
        ("state_hs_nonzero_calls", ctypes.c_uint32),
        ("state_hs_max", ctypes.c_uint32),
        ("state_msg_idx", ctypes.c_uint32),
        ("state_msg_hist", ctypes.c_uint32 * 16),
        ("w0_at_rdc_valid", ctypes.c_uint32),
        ("w0_at_rdc", ctypes.c_uint32 * 32),
        ("w0_after_rdc_valid", ctypes.c_uint32),
        ("w0_after_rdc", ctypes.c_uint32 * 32),
        ("r0_at_rdc", ctypes.c_uint32 * 32),
        ("w0_at_en_valid", ctypes.c_uint32),
        ("w0_at_en", ctypes.c_uint32 * 32),
        ("rdc_cfg_words", ctypes.c_uint32 * 8),
        ("state_payload_idle", ctypes.c_uint32 * 24),
        ("state_payload_rec", ctypes.c_uint32 * 24),
        ("lpcm_wp_val", ctypes.c_uint32),
        ("state_enc_pre_cnt", ctypes.c_uint32),
        ("state_enc_post_cnt", ctypes.c_uint32),
        ("w1_at_rec_valid", ctypes.c_uint32),
        ("w1_at_rec", ctypes.c_uint32 * 16),
        ("w2_at_rec_valid", ctypes.c_uint32),
        ("w2_at_rec", ctypes.c_uint32 * 16),
        ("r0_at_rec", ctypes.c_uint32 * 16),
        ("r1_at_rec", ctypes.c_uint32 * 16),
        ("w1_at_idle", ctypes.c_uint32 * 16),
        ("w2_at_idle", ctypes.c_uint32 * 16),
        ("w0_at_dis", ctypes.c_uint32 * 16),
        ("dfe_port8_rec_valid", ctypes.c_uint32),
        ("dfe_port8_sub_ch", ctypes.c_uint32),
        ("dfe_port8_regs", ctypes.c_uint32 * 20),
        ("dfe_ch_pa", ctypes.c_uint32 * 12),
        ("dfe_ch_sz", ctypes.c_uint32 * 12),
        ("adf_buffmgr_rec", ctypes.c_uint32 * 8),
        ("adf_write_rec", ctypes.c_uint32 * 8),
        ("adf_buffmgr_nz_pa", ctypes.c_uint32),
        ("adf_buffmgr_nz_sz", ctypes.c_uint32),
        ("rec_aif_calls", ctypes.c_uint32),
        ("rec_dfe_rdc_calls", ctypes.c_uint32),
        ("rec_dfe_rdc2_calls", ctypes.c_uint32),
        ("rec_ifmt_s4_calls", ctypes.c_uint32),
        ("rec_dfe_main_calls", ctypes.c_uint32),
        ("rec_last_camcore_this", ctypes.c_uint32),
        ("rec_last_dfecore_this", ctypes.c_uint32),
        ("rec_port_hits", ctypes.c_uint32 * 16),
        ("core0_rec_regs", (ctypes.c_uint32 * 5) * 6),
        ("core1_rec_regs", (ctypes.c_uint32 * 5) * 6),
        ("dfe_a_ch_cu", ctypes.c_uint32 * 8),
        ("dfe_a_ch_pa", ctypes.c_uint32 * 8),
        ("dfe_a_ch_sz", ctypes.c_uint32 * 8),
        ("dfe_a_ch_lp", ctypes.c_uint32 * 8),
        ("adf_buffmgr_full", ctypes.c_uint32 * 36),
        ("w0_orig_start_pa", ctypes.c_uint32),
        ("w0_redirect_pa", ctypes.c_uint32),
        ("w0_redirect_cnt", ctypes.c_uint32),
        ("reserved_v8", ctypes.c_uint32),
        ("cam_ctrl_still", ctypes.c_uint32 * 24),
        ("cam_ctrl_rec", ctypes.c_uint32 * 24),
        ("adf_1fdd34_rec", ctypes.c_uint32 * 24),
        ("adf_bm_tail_rec", ctypes.c_uint32 * 16),
        ("adf_wp_min", ctypes.c_uint32),
        ("adf_wp_max", ctypes.c_uint32),
        ("adf_wp_changes", ctypes.c_uint32),
        ("adf_70_first", ctypes.c_uint32),
        ("adf_70_last", ctypes.c_uint32),
        ("rec_w0_state", ctypes.c_uint32),
        ("rec_w0_arm_cnt", ctypes.c_uint32),
        ("rec_w0_done_cnt", ctypes.c_uint32),
        ("rec_w0_err_cnt", ctypes.c_uint32),
        ("rec_w0_cur_pa", ctypes.c_uint32),
        ("rec_w0_last_cu", ctypes.c_uint32),
        ("rec_w0_last_stat", ctypes.c_uint32),
        ("rec_w0_last_ctrl", ctypes.c_uint32),
        ("rec_w0_at_arm", ctypes.c_uint32 * 16),
        ("rec_w0_at_tick", ctypes.c_uint32 * 16),
        ("rec_rdc_at_arm", ctypes.c_uint32 * 8),
        ("aif_bus_still", ctypes.c_uint32 * 16),
        ("aif_bus_rec_arm", ctypes.c_uint32 * 16),
        ("rdcw0_hw_still", ctypes.c_uint32 * 16),
        ("rdcw0_hw_rec_arm", ctypes.c_uint32 * 16),
        ("v18_ext_installed_mask", ctypes.c_uint32),
        ("v18_ext_orig", ctypes.c_uint32 * 8),
        ("v18_aif_en_lr", ctypes.c_uint32 * 8),
        ("v18_aif_en_rec_lr", ctypes.c_uint32 * 8),
        ("v18_rdcw1_s7_calls", ctypes.c_uint32),
        ("v18_rdcw1_s7_lr", ctypes.c_uint32),
        ("v18_rdcw1_s7_cfg", ctypes.c_uint32 * 8),
        ("v18_rdcw1_s8_calls", ctypes.c_uint32),
        ("v18_rdcw1_s8_lr", ctypes.c_uint32),
        ("v18_rdcw1_s8_r1", ctypes.c_uint32),
        ("v18_ctrl_s2_calls", ctypes.c_uint32),
        ("v18_ctrl_s2_vptr", ctypes.c_uint32),
        ("v18_ctrl_s2_lr", ctypes.c_uint32),
        ("v18_ctrl_s2_r1", ctypes.c_uint32),
        ("v18_ctrl_s2_r2", ctypes.c_uint32),
        ("v18_ctrl_s2_r3", ctypes.c_uint32),
        ("v18_ctrl_s17_calls", ctypes.c_uint32),
        ("v18_ctrl_s17_vptr", ctypes.c_uint32),
        ("v18_ctrl_s17_lr", ctypes.c_uint32),
        ("v18_ctrl_s17_r1", ctypes.c_uint32),
        ("v18_ctrl_s17_w", ctypes.c_uint32 * 8),
        ("v18_ctrl_s22_calls", ctypes.c_uint32),
        ("v18_ctrl_s22_lr", ctypes.c_uint32),
        ("v18_ctrl_s22_r1", ctypes.c_uint32),
        ("v18_ctrl_s22_r2", ctypes.c_uint32),
        ("v18_ctrl_s22_r3", ctypes.c_uint32),
        ("v18_ctrl_s23_calls", ctypes.c_uint32),
        ("v18_ctrl_s23_lr", ctypes.c_uint32),
        ("v18_ctrl_s23_r1", ctypes.c_uint32),
        ("v18_ctrl_s23_r2", ctypes.c_uint32),
        ("v18_ctrl_s23_r3", ctypes.c_uint32),
        ("v18_rec_ctrl_dump", ctypes.c_uint32 * 16),
        ("v18_rec_camdev_regs", ctypes.c_uint32 * 24),
        ("w0_head_regs", ctypes.c_uint32 * 24),
        ("w0_raw_backup", ctypes.c_uint32 * 12),
        ("w0_raw_cfg_rc", ctypes.c_uint32 * 4),
        ("dcv_raw_backup", ctypes.c_uint32 * 16),
        ("dcv_hw_rec_arm", ctypes.c_uint32 * 16),
        ("dcv_hw_rec_fregs", ctypes.c_uint32 * 8),
        ("dcv_e2c", ctypes.c_uint32),
        ("dcv_e3c", ctypes.c_uint32),
        ("dcv_bak_e30", ctypes.c_uint32),
        ("dcv_bak_e34", ctypes.c_uint32),
        ("rdc_10018", ctypes.c_uint32),
        # v46: W1 双核寄存器边沿轨迹 (7 字/条, 4 槽)
        ("w1x_n", ctypes.c_uint32),
        ("w1x_cnt", ctypes.c_uint32),
        ("w1x_en10", ctypes.c_uint32),
        ("w1x_dis10", ctypes.c_uint32),
        ("w1x_dis4", ctypes.c_uint32),
        ("w1x_last", ctypes.c_uint32 * 7),
        ("w1x_s", (ctypes.c_uint32 * 7) * 4),
    ]


CAM_CTRL_NAMES = [
    "0xF3000000 TOP0_ctrl",
    "0xF3000028 TOP0_bussel",
    "0xF3000118 clk118",
    "0xF300011C clk11C",
    "0xF3000150 clk150",
    "0xF3000178 clk178",
    "0xF300017C clk17C",
    "0xF3000408 HEAD0_408",
    "0xF3000410 HEAD0_stat",
    "0xF3000478 HEAD0_478",
    "0xF3000684 SUB_684",
    "0xF3000904 CAS0_904",
    "0xF3000C00 DEV0_ctrl",
    "0xF3000C04 DEV0_mux",
    "0xF3000C10 DEV0_stat",
    "0xF3000C30 DEV0_crop",
    "0xF3000C68 DEV0_W0W1_en",
    "0xF3000CE0 DEV0_cfg",
    "0xF3000D00 DEV0_out",
    "0xF3000E00 DCV_E00",
    "0xF3010000 RdcTop_000",
    "0xF3010004 RdcTop_004",
    "0xF3010500 RdcW0_500",
    "0xF3010A04 RdcSub_A04",
]

AIF_BUS_NAMES = [
    "0xF2804114 tbl188C[3] W0",
    "0xF2804118 tbl188C[4] W1",
    "0xF2804004 tbl188C[0] R0",
    "0xF2804008 tbl188C[1] R1",
    "0xF2807064 tbl6CC4[3] W0",
    "0xF2807068 tbl6CC4[4] W1",
    "0xF2807004 tbl6CC4[0] R0",
    "0xF2802034 ch3 W0",
    "0xF2802044 ch4 W1",
    "0xF280411C tbl188C[5] W2",
    "0xF2802004 ch0 R0",
    "0xF30023A8 W0+0x28",
    "0xF30023AC W0+0x2C",
    "0xF30023B0 W0+0x30",
    "0xF30023B4 W0+0x34",
    "0xF30023B8 W0+0x38",
]

RDCW0_HW_NAMES = [
    "0xF3010000 RdcTop_ctrl",
    "0xF3010004 RdcTop_trig",
    "0xF301000C RdcW0_trig",
    "0xF3010018 Rdc_018",
    "0xF3010700 Rdc_700",
    "0xF3010704 Rdc_704",
    "0xF301070C Rdc_70C",
    "0xF3010714 Rdc_714",
    "0xF3010720 Rdc_720",
    "0xF3010730 Rdc_730",
    "0xF3010400 Rdc_400",
    "0xF3010404 Rdc_404",
    "0xF3010500 Rdc_500",
    "0xF3010504 Rdc_504",
    "0xF3010600 Rdc_600",
    "0xF3010A04 Rdc_A04",
]


def ptp_xfer(dev, ep_out: int, ep_in: int, opcode: int, tid: int, params=(), timeout_ms: int = 3000):
    dev.write(ep_out, build_ptp_cmd(opcode, tid, *params), timeout=timeout_ms)
    data = b""
    while True:
        _tlen, ctype, code, _rtid, buf, _ = read_ptp_container(dev, ep_in, 65536, timeout_ms)
        if ctype == PTP_TYPE_DATA:
            data = buf[12:]
            continue
        if ctype == PTP_TYPE_RESP:
            return code, data
        raise RuntimeError(f"非预期 PTP 包 type={ctype} code=0x{code:04X}")


def main() -> int:
    ap = argparse.ArgumentParser(description="ZV-E10 0x9F06 SHM/DBG 寄存器对照诊断工具")
    ap.add_argument("--mode", choices=list(LIRO_MODES.keys()), help="可选：先切换 LIRO 模式 (bypass/spy/2k/w0)")
    ap.add_argument("--stop-bypass", action="store_true", help="导出后恢复 BYPASS (0x9F04 p0=1)")
    ap.add_argument("--save", help="可选：保存原始 4352B 二进制快照到文件")
    args = ap.parse_args()

    backend = get_libusb_backend()
    dev = find_pc_remote_device(backend)
    intf_num, ep_in, ep_out = resolve_bulk_endpoints(dev)
    usb.util.claim_interface(dev, intf_num)
    tid = 1
    try:
        # 0. 排空上次会话可能遗留的 PTP IN 包 (如未读完的 STOP 响应), 防止后续响应错位/超时
        drained = 0
        for _ in range(16):
            try:
                dev.read(ep_in, 65536, timeout=200)
                drained += 1
            except Exception:
                break
        if drained:
            print(f"[PTP Init] 已排空 {drained} 个遗留 IN 包")

        send_get_device_info(dev, ep_out, ep_in, tid, 3000)
        tid += 1

        if args.mode is not None:
            mval = LIRO_MODES[args.mode]
            if args.mode == "bypass":
                code, _ = ptp_xfer(dev, ep_out, ep_in, ZVP_OP_STOP, tid, (1,))
            else:
                code, _ = ptp_xfer(dev, ep_out, ep_in, ZVP_OP_START, tid, (mval,))
            tid += 1
            print(f"[Mode Switch -> {args.mode}({mval})] RESP=0x{code:04X}")

        code, raw = ptp_xfer(dev, ep_out, ep_in, ZVP_OP_DBG_DUMP, tid, ())
        tid += 1
        if code != 0x2001 or len(raw) < 256 + ctypes.sizeof(ZvpCrawDbg):
            raise RuntimeError(f"0x9F06 返回异常: resp=0x{code:04X}, len={len(raw)}")

        if args.save:
            with open(args.save, "wb") as f:
                f.write(raw)
            print(f"[Saved] {args.save} ({len(raw)} bytes)")

        shm = ZvpCrawShm.from_buffer_copy(raw[:256])
        dbg = ZvpCrawDbg.from_buffer_copy(raw[256 : 256 + ctypes.sizeof(ZvpCrawDbg)])

        print("\n=== SHM (0x0471AC00) ===")
        print(
            f"magic=0x{shm.magic:08X} mode={shm.mode} rec_state={shm.rec_state} "
            f"hooks=0x{shm.hook_installed_mask:03X} ext=0x{dbg.v18_ext_installed_mask:02X}"
        )
        print(
            f"target={shm.target_w}x{shm.target_h} enc=0x{shm.target_enc_type:08X} "
            f"ring=0x{shm.ring_base_pa:08X} slots={shm.slot_count} stride=0x{shm.frame_stride:X}"
        )
        print(
            f"calls: seq={shm.seq_calls} rdcw0_s7={shm.rdc_calls} camaif={shm.aif_calls} "
            f"en={shm.dfe_rdc_calls}(rec={dbg.rec_dfe_rdc_calls}) dis={shm.dfe_rdc2_calls}(rec={dbg.rec_dfe_rdc2_calls}) "
            f"dfe_main={shm.dfe_main_calls}(rec={dbg.rec_dfe_main_calls}) state={shm.state_calls}(pre={dbg.state_enc_pre_cnt},post={dbg.state_enc_post_cnt})"
        )
        print(
            f"port_hits_total={[dbg.camaif_port_hits[i] for i in range(8)]} "
            f"rec_port_hits={[dbg.rec_port_hits[i] for i in range(8)]}"
        )
        print(f"rdcw1_s7=({dbg.v18_rdcw1_s7_calls}, lr=0x{dbg.v18_rdcw1_s7_lr:08X}, cfg={[hex(dbg.v18_rdcw1_s7_cfg[i]) for i in range(4)]})")
        print(f"rdcw1_s8=({dbg.v18_rdcw1_s8_calls}, lr=0x{dbg.v18_rdcw1_s8_lr:08X}, r1=0x{dbg.v18_rdcw1_s8_r1:08X})")
        print(f"aif_en_lr={[hex(dbg.v18_aif_en_lr[i]) for i in range(6)]}")
        print(f"aif_en_rec_lr={[hex(dbg.v18_aif_en_rec_lr[i]) for i in range(6)]}")

        print("\n=== CAM_CTRL: STILL vs REC(W1 Enable) vs DFE_REC ===")
        for idx, name in enumerate(CAM_CTRL_NAMES):
            sv = dbg.cam_ctrl_still[idx]
            rv1 = dbg.v18_rec_camdev_regs[idx]
            rv2 = dbg.cam_ctrl_rec[idx]
            diff = "  <-- DIFF" if (sv != 0 or rv1 != 0 or rv2 != 0) and (sv != rv1 or sv != rv2) else ""
            print(f"  {name:24s}: STILL=0x{sv:08X} | W1_REC=0x{rv1:08X} | DFE_REC=0x{rv2:08X}{diff}")

        print("\n=== AIF_BUS: STILL vs REC ===")
        for idx, name in enumerate(AIF_BUS_NAMES):
            sv = dbg.aif_bus_still[idx]
            rv = dbg.aif_bus_rec_arm[idx]
            diff = "  <-- DIFF" if sv != rv else ""
            print(f"  {name:24s}: STILL=0x{sv:08X} | REC=0x{rv:08X}{diff}")

        print("\n=== RDCW0_HW: STILL vs REC ===")
        for idx, name in enumerate(RDCW0_HW_NAMES):
            sv = dbg.rdcw0_hw_still[idx]
            rv = dbg.rdcw0_hw_rec_arm[idx]
            diff = "  <-- DIFF" if sv != rv else ""
            print(f"  {name:24s}: STILL=0x{sv:08X} | REC=0x{rv:08X}{diff}")

        print("\n=== Core0 Ports in REC (0=R0,1=R1,2=R2?,3=W0,4=W1,5=W2) [+0x00,+0x10,+0x20,+0x24,+0x2C] ===")
        port_names = ["R0", "R1", "P2", "W0", "W1", "W2"]
        for p in range(6):
            vals = [dbg.core0_rec_regs[p][j] for j in range(5)]
            print(f"  {port_names[p]}: {[f'0x{v:08X}' for v in vals]}")

        if dbg.w0_at_rdc_valid or dbg.w0_after_rdc_valid:
            print("\n=== STILL W0 (0xF3002380) at RdcW0_s7 [0x00..0x3C] ===")
            print("  before:", [f"0x{dbg.w0_at_rdc[i]:08X}" for i in range(16)])
            print("  after :", [f"0x{dbg.w0_after_rdc[i]:08X}" for i in range(16)])
            print("  rdc_cfg:", [f"0x{dbg.rdc_cfg_words[i]:08X}" for i in range(6)])

        if dbg.w1_at_rec_valid or dbg.w2_at_rec_valid:
            print("\n=== REC W1/W2 Disable Snapshot [0x00..0x3C] ===")
            if dbg.w1_at_rec_valid:
                print("  W1_REC:", [f"0x{dbg.w1_at_rec[i]:08X}" for i in range(16)])
            if dbg.w2_at_rec_valid:
                print("  W2_REC:", [f"0x{dbg.w2_at_rec[i]:08X}" for i in range(16)])

        if dbg.w1x_n or dbg.w1x_cnt:
            print("\n=== v46 W1 双核轨迹 (c0=0xF3002400 core0 / c1=0xF3102400 core1) ===")
            print(
                f"  samples={dbg.w1x_n} changes={dbg.w1x_cnt} "
                f"en10={dbg.w1x_en10} dis10={dbg.w1x_dis10} dis4={dbg.w1x_dis4}"
            )
            print("  last: t=%08X c0_ctrl=%08X c0_stat=%08X c0_dst=%08X | c1_ctrl=%08X c1_cu=%08X c1_stat=%08X"
                  % tuple(dbg.w1x_last[i] for i in range(7)))
            cnt = dbg.w1x_cnt
            n_show = min(cnt, 4)
            for k in range(n_show):
                idx = (cnt - n_show + k) & 3
                row = dbg.w1x_s[idx]
                print("  #%d: t=%08X c0_ctrl=%08X c0_stat=%08X c0_dst=%08X | c1_ctrl=%08X c1_cu=%08X c1_stat=%08X"
                      % ((cnt - n_show + k,) + tuple(row[i] for i in range(7))))

        if args.stop_bypass:
            code, _ = ptp_xfer(dev, ep_out, ep_in, ZVP_OP_STOP, tid, (1,))
            print(f"\n[STOP -> BYPASS] RESP=0x{code:04X}")

        return 0
    finally:
        usb.util.release_interface(dev, intf_num)
        usb.util.dispose_resources(dev)


if __name__ == "__main__":
    raise SystemExit(main())
