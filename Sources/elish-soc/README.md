# elish SM8250 平台驱动

本目录维护小米平板 5 Pro Wi-Fi 的 Windows ARM64 平台驱动。它覆盖电源管理、GPIO、I²C、系统缓存、外设固件加载和 SMMU。elish 的 ACPI 设备和硬件资源由项目 UEFI 提供。相关驱动的安装顺序由 [共享清单](../../Platform/driver-order.txt) 定义。

## 目录与输出

| 源码目录 | 服务 | 用途 |
| --- | --- | --- |
| `qcpep/` | `qcpep_8480` | QualcommPEP 源码，包括 EPSS 调频、ACPI CPU 拓扑、GPU 电源与总线投票 |
| `qcgpio/` | `qcgpio` | 修补后的 GPIO，供应板级外设的 ACPI GPIO 资源 |
| `qci2c/` | `qci2c` | 修补后的 I²C，包括传输停止处理 |
| `qcsyscache/` | `qcsyscache` | SM8250 系统缓存管理 |
| `qctree/` | `QcTrEE` | `ACPI\QCOM2576`，提供 PassThrough 和 MemSharing |
| `qcpil/` | `qcPILC` | 外设固件加载，供 GPU 等消费者使用 |
| `qcsmmu/main/`、`qcsmmu/gpu/` | `qcsmmu0`、`qcsmmu` | 主 SMMU 与 GPU SMMU 的 INF、驱动及各自的 SMMC 配置 |
| `package.py`、`inputs.json` | — | 汇总包、锁定预编译输入的 SHA-256 和修补结果的 PE 节摘要 |

[QCDX](../elish-qcdx/README.md) 维护 GPU ZAP 与 `firmware/venus` 下的原厂视频固件。[NPU](../elish-npu/README.md) 维护 CDSP 与 FastRPC 固件。固件分段按 `inputs.json` 核验。

## 构建与安装

在配置好 ARM64 WDK 的开发机上，从项目根目录运行 `.\build-all.ps1 -Qcdx`。构建和测试签名使用项目内输入，生成的 PEP、总线和平台二进制随各自的 `Platform/QCDX` 子目录发布。修改第三方输入时应核对版本和许可，更新锁定摘要并运行实机回归。预编译原件保留在各模块的 `vendor/` 子目录，许可见 [LICENSE.md](LICENSE.md)。

WinPE 先尝试加载 `Kona/SCM`。在 elish 的 Windows 11 中，UFS 控制器 `ACPI\QCOM24A5` 使用系统的 `storufs.inf`，配套固件中 UFS0 已移除对 SCM0 的显式依赖。WinPE 会在找不到 Windows 分区时尝试其余平台包。其余保留的 Kona 包支持平台设备，离线注入的 Qualcomm 驱动还包括本目录编译的 PEP、GPIO、I²C、缓存、PIL 和 SMMU。两份旧版 Kona 总线包已由这里的实现接管。详见 [Kona 说明](../../Platform/Kona/README.md)和 [WinPE 指南](../../Platform/WinPE/README.md)。

首次登录时，安装器等待共享的平台服务健康，再安装依赖这些服务的板级驱动、GPU 和 CDSP。已有系统可用 `.\install-all.ps1 -Qcdx Status` 检查设备。更改平台驱动或 GPU 电源时，请按 [QCDX 使用指南](../elish-qcdx/QCDX.md)的分阶段方式维护。

## 集成视频与 TrEE

六个编码器包含相机 B 帧协商更新。视频桥与图形驱动一起启动，使用原厂 qcPILC 和 [QcTrEE](qctree/README.md)。详见[实机验收](../elish-qcdx/QCDX.md#集成视频验收)。

`BuildWork.ps1` 为 QCDX、SoC、NPU 分别在各自源码目录的 `out/<构建 ID>` 内创建工作区。编译、签名或检查失败时也清理本次目录。若发布回滚失败，保留 `previous` 供恢复。独立诊断包仅在显式运行 `Build-TrEEProbe.ps1` 时写入 `qctree/probes`。
