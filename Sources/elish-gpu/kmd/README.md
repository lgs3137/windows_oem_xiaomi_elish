# Elish Adreno 650 KMD

`kmd` 是 Elish 当前唯一活动的 GPU KMD 源码，适配 `ROOT\ELISHGPU` / `elishgpu` 和 Elish SM8250。

- `src/ddi.c`：WDDM 2.7 DDI。
- `src/hw.c`：A650 GPU/GMU/HFI/SMMU 平台硬件初始化。
- `src/msm.c`：Topaz MSM Escape、GEM、GPU VM、VidMm 与 syncobj。
- `src/a650_sched.c`：A650 多 ring scheduler。
- `src/disp.c`、`src/disp_mpo.c`、`src/dp.c`、`src/eng.c`：显示、同步、blit/engine 和 DP 相关模块。

设备平台约束：CPU DVFS 由 KMD 的 DCVS 工作线程通过 SM8250 EPSS 驱动（elish-pep 已禁用 CPU 性能控制）；背光由 `elish-backlight` 负责；SMMU 全局 Stream/SMR 与 GIC route 由固件/平台负责；KMD 在 GPU VM 内管理地址空间。

---

# Elish Adreno 650 WDDM 2.7 KMD

本目录是 `Xiaomi Pad 5 Pro elish`（SM8250/Kona/Adreno 650）的活动 KMD。

## 设备绑定

- PCI/ACPI 以外的 Root Enumerator ID：`ROOT\\ELISHGPU`
- 服务和 SYS：`elishgpu` / `elishgpu.sys`
- GPU：Adreno 650，SM8250 / Kona，GPU ID 650。
- 固件目标：`%SystemRoot%\\System32\\drivers\\elish-gpu\\a650_gmu.bin`、`a650_sqe.fw`、`a650_zap.elf`。
- 固件仓库目录：`Platform\Extensions\Firmware\System32_drivers\elish-gpu`，由 `Install\install-all.ps1` 独立安装；
- Panel：1600×2560，提供 60/120 Hz DTD。
- GOP fallback：`0x9C000000`，pitch 6400。
- CPU DVFS：由 `hw.c` 的 SM8250 DCVS 工作线程经 EPSS（0x18591000/0x18592000/0x18593000，15 ms tick）管理；GPU 活动通过滚动 400 ms OPP7（670 MHz）窗口保持提频。
- Backlight：由 `elish-backlight` 管理。
- SMMU：只读取固件已配置的 GPU SID 0 / GMU SID 5 Stream 路由以发现 CB0/CB2；KMD 仅配置对应 context-bank 页表/控制寄存器，不改写全局 SMR/S2CR/CBAR/CBA2R 或 GIC 路由。GPU 进程 VM 仍由 KMD 管理。
- GPU 热管理：从 `Services\elishgpu\Parameters\ThermalProfile` 读取可选 profile，并使用 `\Callback\ElishGpuThermalProfile` / `ElishGpuThermalProfileReq` 内核回调同步；没有外部 profile provider 时默认为 profile 0，不依赖 `SM8550Perf` 服务。

## 模块

| 源码 | 功能 |
|---|---|
| `src/ddi.c` | WDDM 2.7 Adapter/Device/Context/VidPn/Present DDI |
| `src/hw.c` | A650 PM4、GMU/HFI、GPU/SMMU 硬件初始化 |
| `src/msm.c` | Topaz Escape、GEM、VM、syncobj、VidMm 集成 |
| `src/a650_sched.c` | 多 ring A650 scheduler/提交队列 |
| `src/eng.c` | GPU blit/engine 路径 |
| `src/disp.c` | GOP framebuffer、scan-copy、flip/fence、软件 VSync 与显示路径 |
| `src/disp_mpo.c` | MPO/plane 数据结构和处理逻辑 |
| `src/dp.c` | DP/Alt-Mode 通用支持代码，需按 Elish Type-C 硬件验证 |
| `src/disp_ubwc.h` | A650/MDSS UBWC layout 与 metadata validation |

## 编译

由上层 `Sources/elish-gpu/build.ps1` 调用。KMD 使用 LLVM clang 的 ARM64 MSVC target，包含 Windows 11 WDK kernel/shared headers 并链接 ARM64 kernel libraries；该构建器会先清理本次对象目录，防止旧 object 混入。

```powershell
.\Install\build-all.ps1 -Only elish-gpu
```

## 声明

许可证见 `LICENSE`。
