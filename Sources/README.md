# Sources — 驱动源码总览

本目录包含 elish 驱动源码、平台适配代码和验证工具。

| 目录 | 功能 | 设备管理器显示名称 |
|---|---|---|
| `elish-audio/` | 8 扬声器 + 内置麦克风 (ADSP + CS35L41 + WCD9380) | `Xiaomi Pad 5 Pro 8-Speaker Audio` |
| `elish-backlight/` | 屏幕背光与电源键锁屏 (KTZ8866 + VHF) | `Xiaomi Pad 5 Pro Backlight (KTZ8866)` |
| `elish-batt/` | 电池电量计 (PM8150B) | `Xiaomi Pad 5 Pro Battery (PM8150B)` |
| [`elish-camera/`](elish-camera/README.md) | OV8856 前摄、OV13B10 后置主摄、Hi556 后置副摄，共用硬件桥和 AVStream | `Front Camera`、`Rear Camera`、`Hi556 Auxiliary Camera`，一次采集一路 |
| `elish-gps/` | 北斗/GPS 定位 (Airoha AG3335 -> COM) | `Xiaomi Pad 5 Pro Airoha AG3335 GNSS (COM)` |
| [elish-keyboard/](elish-keyboard/README.md) | 官方磁吸键盘的 USB 输入、接口上拉和保活 | `Xiaomi Pad 5 Pro Magnetic Keyboard Filter` |
| `elish-otg/` | Type-C 自动热插拔检测与 5V OTG 供电控制 (WDM) | 系统服务 `elish-otg` |
| `elish-soc/` | PEP、PIL、SMMU、系统缓存、GPIO 和 I²C | 平台依赖 |
| `elish-pwr/` | QCA6390 无线射频电源 + 蓝牙 HCI + SMMU | `Xiaomi Pad 5 Pro Wireless & Bluetooth (QCA6390)` |
| [elish-sensors/](elish-sensors/README.md) | SLPI 加速度、陀螺仪、磁力计、光感及 `lid/` 下的 GPIO110 合盖检测 | `Xiaomi Pad 5 Pro SLPI Sensor Hub` |
| `elish-touch/` | 触控屏 (NT36523) | `Xiaomi Pad 5 Pro Touchscreen (NT36523)` |
| `elish-usb-inbox/` | `USB\*` 通用类 ID 的 DriverDatabase 索引 | 根据实际接入设备展示 |
| `elish-torch/` | 后置闪光灯/手电筒 (PM8150L SPMI) | `Xiaomi Pad 5 Pro PM8150L Torch LED` |
| `elish-rtc/` | PM8150 硬件 RTC 开机校时与自动偏移学习 (WDM) | 系统服务 `elish-rtc` |
| `elish-qcdx/` | QCDX 显示、GPU 供电与时钟、视频编解码 | Qualcomm Adreno 650 |
| `elish-soc/qctree/` | 可信执行环境与集成视频依赖 | `ACPI\QCOM2576` |
| [elish-npu/](elish-npu/README.md) | CDSP、FastRPC、HVX、Windows ML 自定义算子与独立 DirectML 计算设备，详见[算子实测表](elish-npu/OPERATORS.md) | `elish-npu`、`elish-hvx` |

[构建、验证与回退](elish-qcdx/QCDX.md) 使用项目根目录的构建和安装脚本。QCDX 使用[项目内的构建输入](elish-soc/README.md)。
