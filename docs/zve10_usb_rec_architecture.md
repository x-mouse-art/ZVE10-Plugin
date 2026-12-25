# Sony ZV-E10（一代 `ILCE-ZV-E10`）USB Device 外录底座架构与逆向分析

> **阶段定位**：本文档记录阶段 B（Step B1）通过实机固件静态逆向核实的 USB Device 推流底座与三条候选通道，用于在不动内核编译（零自编 `.ko`）的前提下实现超越 UHS-I SD 卡（均速 `29.25 MB/s`）的 cRAW / 未压缩 RAW 外录方案。

---

## 一、固件侧 USB 硬件与底层驱动资产

经核实 Sony ZV-E10 一代（`ILCE-ZV-E10`）Type-C 接口及实机文件树 `/usr/kmod/`、`/usr/lib/`：

1. **物理接口能力**：Type-C 端子支持 **SuperSpeed USB 5 Gbps (USB 3.2 Gen 1)**。
2. **内核模块（`/usr/kmod/`）**：
   - 主机/核心：`xhci-hcd.ko`、`usbcore.ko`、`usb-storage.ko`、`sd_mod.ko`、`scsi_mod.ko`
   - 设备端（Gadget）：`usb_otgcore.ko`、`usb_gadgetcore.ko`、`libcomposite.ko`、`configfs.ko`、`usbg_cmn.ko`、`usbg_video.ko`、`usbg_sen.ko`、`usbg_stillimage.ko`、`usbg_storage.ko`、`usbg_audio.ko`、`usbg_buspower.ko`、`usb_extcmd.ko`
   - **重要约束**：固件**未包含 `usb_f_fs.ko`（FunctionFS）**，因此无法直接用标准用户态 FunctionFS 挂载自定义端点；外录推流应优先复用上述 Sony 原厂已编译好的 Gadget 内核驱动。
3. **用户态库（`/usr/lib/`）**：
   - `libInfraUsbCmn.so`：`CUsbSvc`、`CUsbGadget`、`CUsbGadgetStreaming`、`CUsbGadgetSen`、`CUsbGadgetStill`、`CUsbGadgetStorage`、`DescriptorMaintainer`
   - `libInfraStreamingUsb.so`：`VideoEsManager`、`AudioEsManager`、`StateMachine`
   - `libUsbControl.so`、`libusbcmd.so`

---

## 二、三条核心 Device 推流候选通道（含已核实 ioctl）

### 通道 1：`usbg_video.ko`（`/dev/usb/video` + `CUsbGadgetStreaming`）

- **底层机制**：内核态内置 **`dma330_mem_transfer_async`**，可直接从传入的物理地址 `PA` 通过 DMA-330 搬运帧数据到驱动申请的物理双缓冲（`usb_sync_alloc_phys_buffer(0x2da, 0x50e, ...)`），并自动附加 12 字节 UVC Payload 头后发送。
- **已反汇编核实的 `ioctl` 接口（`libInfraUsbCmn.so` -> `usbg_video_core_ioctl`）**：
  - `0x4008F000`（`CUsbGadgetStreaming::RegVideoDataBufInfo`）：注册视频缓冲描述（8 字节参数）
  - `0x0000F001`（`UnregVideoDataBufInfo`）：注销视频缓冲
  - `0x0000F002`（`WaitVideoReadCmp`）：阻塞等待 DMA/USB 帧读出完成
  - `0x4008F003`（`UpdateVideoBufEvt`）：提交帧发送事件（8 字节 `{len, pa}`；当传入物理地址标志满足条件时直接由 `arch_phys_to_va` / `PA+0x60000000`/`0x20000000` 转换给 DMA-330）
  - `0x4008F004` / `0x4008F005`：`SendProbeInfo` / `SendCommitInfo`
- **待实机验证项**：`usbg_video.ko` 注册描述包含 `USB Gadget Video Streaming (Iso.-in)`，需在原厂 **USB 流式传输**模式下实测其实际协商速度是 USB 2.0 High-Speed（480 Mbps）还是 SuperSpeed（5 Gbps），以及开启后是否锁定 `W0` / 录像控制。

### 通道 2：`usbg_sen.ko`（`/dev/usb/sen` + `CUsbGadgetSen`）

- **底层机制**：由开机脚本 `/usr/bin/usb_insmod.sh` 默认加载，配合 `sen_fifo_*` 与 `usb_sync_alloc_phys_buffer` 实现高速自定义 Bulk 收发。
- **已反汇编核实的 `ioctl` 接口（`libInfraUsbCmn.so` -> `usbg_sen.ko` `fops_ioctl`）**：
  - `0x400CE800`（`CUsbGadgetSen::send(uint8_t *buf, int len, uint32_t flags)`，12 字节参数 `{buf, len, flags}`）
  - `0x800CE801`（`CUsbGadgetSen::receive(uint8_t *buf, int len, uint32_t flags)`）
  - **物理地址直通支持**：反汇编确认当 `flags & 2 != 0` 时，内核直接对传入地址调用 `arch_phys_to_va()` 读取数据，无需先 `mmap` 到用户空间。
- **待实机验证项**：纯自定义 Bulk 通道无 UVC 协议头封装约束，最适合传原始 RAW 帧；需验证独立拉起该 Gadget 时的枚举 VID/PID 与如何避免原厂 UI 弹出 USB 占用锁屏界面。

### 通道 3：`usbg_stillimage.ko`（`/dev/usb/sicd_core` + `CUsbGadgetStill`）

- **底层机制**：MTP / PC 遥控使用的 Bulk IN/OUT 通道，同样调用 `usb_sync_alloc_phys_buffer(0xeb, ...)` 进行物理 DMA 传输。
- **独特优势**：ZV-E10 原厂在 **PC 遥控（PC Remote）**模式下**天然不锁定相机取景、菜单与按键录制**，可在连线状态下直接按下 REC 触发 `W0` / `W1` 采集。
- **待实机验证项**：实测 PC 遥控模式下是否为 **SuperSpeed 5 Gbps** 及连续 Bulk IN 实际吞吐。

---

## 三、USB 速度与描述符关键控制点

从 `libInfraUsbCmn.so` 中核实到两个核心速率控制接口：
1. `CUsb::setSpeed(CUSB_SPEED)`：接受 `0`、`1`、`2` 三档速度设置。
2. `DescriptorMaintainer::OverwriteBcdUsb`：根据机身 Backup 标志位与端口配置动态改写描述符 `bcdUSB`（如 `0x0200` vs `0x0210` 以启用 BOS / SuperSpeed 扩展协商）。

---

## 四、带宽测算参考

| 帧格式 | 分辨率 | 帧大小（含对齐） | 24p 持续带宽 | 评估 |
| :--- | :--- | :--- | :--- | :--- |
| **16-bit 线性 Bayer (`W0`)** | `2008×1134` | `~4.34 MiB` (`4.5 MiB` stride) | **`~108 MB/s`** | SD 卡仅 `29.25 MB/s` 无法直录；USB 3.2 (5Gbps) 可支撑 |
| **12-bit 紧凑打包 RAW** | `2008×1134` | `~3.26 MiB` | **`~78 MB/s`** | USB 3.2 轻松承载 |
| **RdcW0 硬件压缩 cRAW** | `2008×1134` | `~1.1–1.5 MiB` (预估) | **`~26–36 MB/s`** | 同时兼容 USB 外录与未来优化写卡 |

---

## 五、分阶段实施路线（Step B1 → B2 → B3）

1. **Step B1（当前阶段：端点与速率实机摸底）**：
   - 使用 [`tools/probe_usb_endpoints.py`](../tools/probe_usb_endpoints.py) 在相机三种原生 USB 连接模式（**大容量存储 / PC 遥控 / USB 流式传输**）下分别枚举，记录真实 `bcdUSB`、物理链路速度（`SuperSpeed 5Gbps` vs `High-Speed 480Mbps`）、端点号与 `bMaxBurst`。
2. **Step B2（64 MiB 纯内存推流压测）**：
   - 选取实测达到 SuperSpeed 且不锁拍的通道，编写最小测试将 DMM `:uc` 物理块经 USB 推向 PC 测出稳定吞吐率。
3. **Step B3（接入 `外录 / USB Rec` 与 PC 接收落盘）**：
   - 将高速推流引擎接入插件第 9 项菜单 **`外录 / USB Rec`**（复用 `zvp_craw` 物理环形槽），配合 PC 端接收落盘脚本直接写入电脑 NVMe SSD 生成 `.RAW` / CinemaDNG 序列。

---

## 六、Step B1 实机锁定结论（`054C:0D97` 电脑遥控通道）

经 `tools/probe_usb_endpoints.py` 与标准 PTP 握手实机实测确认：

1. **实机协商参数**：
   - 设备：`054C:0D97`（`Sony ZV-E10`，电脑遥控 / PC Remote 模式）
   - 链路速率：**`SuperSpeed (5 Gbps / USB 3.2 Gen 1)`**，协议版本 **`0x0320 (USB 3.2)`**
   - 端点参数：
     - `EP 0x81 [IN  BULK]` `maxPkt=1024B`，**`bMaxBurst=15`（16 包 / 16 KiB 满档突发）**
     - `EP 0x02 [OUT BULK]` `maxPkt=1024B`，**`bMaxBurst=15`（16 包 / 16 KiB 满档突发）**
     - `EP 0x83 [IN  INT ]` `maxPkt=32B`
   - 主机访问：Windows 下无需重刷驱动即可由 `pyusb + libusb` 直接 `claim_interface(0)`，发 `GetDeviceInfo (0x1001)` 实测返回 `resp=0x2001`（`301 B` 设备描述符，含 `31` 个支持 Opcode）。
2. **`usbg_stillimage.ko` + `libptp.so` 内核与协议机制（已反汇编核实）**：
   - `libInfraPtpControl.so`（`PTPT_open_remote`）打开 `/dev/usb/sicd_core`、`/dev/usb/sicd_data`、`/dev/usb/sicd_event`，通过 `ioctl 0xC00CE602` 申请 DMA 物理缓冲并 `mmap`（校验大小 `> 64 KiB`）；
   - `sicd_data_write` 自动将 `mmap` 映射地址转为内核物理/DMA 地址并提交 `ep->ops->queue()`；当请求字节数是 `ep->maxpacket` (`1024`) 整数倍时自动发送 ZLP (`req->zero = 1`)；
   - `libptp.so` 对 USB 的全部收发集中在 6 个 PLT/GOT 槽位：`PTPT_open` (`0x136d0`)、`PTPT_close` (`0x136c4`)、`PTPT_get_buffer` (`0x13588`)、`PTPT_free_buffer` (`0x13500`)、`PTPT_recv_data` (`0x13720`)、`PTPT_send_data` (`0x13724`)。
3. **Step B2 寄生方案（零自编 `.ko`、零冲突）**：
   - 在 `im.elf` 内通过 GOT Hook 接管 `libptp.so` 的 `PTPT_get_buffer` / `PTPT_recv_data` / `PTPT_send_data`：常规 PTP 指令 100% 原样透传；遇到自定义高速推流 Vendor Opcode（如 `0x9F01`）则复用已分配好的物理 DMA 缓冲直接通过 `PTPT_send_data` 向 `EP 0x81` 全速推送块流 + 标准 `0x2001` OK 响应，随后重新挂载原厂 `PTPT_recv_data` 恢复正常监听。

