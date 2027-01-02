# elish QCDX 显示驱动

本目录将 Qualcomm QCDX 图形栈移植到小米平板 5 Pro Wi-Fi 的 SM8250 和 Adreno 650。QCDX 绑定 `ACPI\QCOM253A`，由 Qualcomm KMD/UMD 提供 WDDM 图形接口。elish 适配代码负责 K81 双 DSI 面板、背光、频率表、ZAP 和启动恢复。已在 CSOT 面板验证 D3D11 回读，BOE 面板仍待实测。

| 位置 | 作用 |
| --- | --- |
| `qcdx8280.inf`、`vendor/` | elish 的设备绑定、上游 QCDX 二进制和用户态资源 |
| `display.c`、`backlight.h`、`dpu.h` | 双 DSI 扫描输出、面板衔接和背光接口 |
| `elishgpu.c`、`frequency.c`、`clock_table.py` | 内核续接、频率调试及构建期频率表 |
| `compile.py`、`merge_pe.py`、`check_merged.py` | 编译、合并和结构核验 |
| `firmware/` | GPU ZAP 和 `firmware/venus/` 原厂视频固件。构建时将 `venus.mdt` 及其分段合并为 `qcvss8280.mbn` |
| `tools/`、`upstream/` | 当前 elish 5646 的能力见[实机验收](QCDX.md#集成视频验收) |

GPU 依赖 PEP、PIL、系统缓存及两组 SMMU。平台供应者先通过 WinPE 离线注入，再由首次登录脚本检查。首次安装在依赖就绪后绑定 GPU。已有 QCDX 的用户态更新按指南在重启时应用。图形与 CDSP 分别绑定各自设备，[集成视频](QCDX.md#集成视频验收)随 QCDX 启动，依赖配套固件和 QcTrEE。[SoC 总览](../elish-soc/README.md)列出了平台依赖。

从项目根目录运行 `.\build-all.ps1 -Qcdx`。默认 GPU 最高档 670 MHz，可指定 `-GpuMHz 587`。运行包写入 `Platform/QCDX`，图形诊断工具写入 `Sources/elish-qcdx/tools/bin`。平板管理员 PowerShell 可执行 `.\install-all.ps1 -Qcdx Status` 检查设备，执行 `-Qcdx Test` 时需同时带上本批次的诊断工具。更新、回退、视频验收和已验证范围见 [QCDX 使用指南](QCDX.md)。
