# elish-backlight — Xiaomi Pad 5 Pro Backlight (KTZ8866)

## 1. 概述
本驱动通过 I2C（SPB）控制小米平板 5 Pro (`elish`) 的 **Kinetic KTZ8866** 屏幕背光驱动芯片，支持动态调光（`\\.\ElishBacklight`）、开机默认亮度持久化（`BootLevel`）、`GUID_CONSOLE_DISPLAY_STATE` 回调跟随系统息屏/睡眠。

> **变更（2026-12-27）**：已**移除**此前为规避 GPU 驱动不稳定而加入的“短按电源键关闭背光 + 内核态 VHF 注入 Win+L 锁屏”整套逻辑（PMIC PON 轮询定时器、工作项、VHF 虚拟键盘、`WAIT_PWRKEY` / `SET_PWRKEY` / `READ_PON` IOCTL 全部删除，INF 中的 `LowerFilters="vhf"` 也已去掉）。现在电源键完全交回 Windows 电源管理。

## 2. 硬件拓扑
- **ACPI 节点**：`ACPI\ELIS8866`（由 `Mu-Silicium\Silicium-ACPI\Platforms\Xiaomi\elish\DSDT.aml` 提供）
- **I2C 总线**：`elish` `i2c11`（`\_SB.IC10`，QUP1 SE3 `@0xA8C000`），7 位从机地址 `0x11`
- **设备对象**：`\DosDevices\ElishBacklight`（用户态通过 `\\.\ElishBacklight` 访问）
- **核心寄存器**：
  - `KTZ_DEVICE_ID (0x01)`：芯片 ID 校验（bits `[5:3] == 4`）
  - `KTZ_BRT_LSB (0x04)` / `KTZ_BRT_MSB (0x05)`：11 位背光亮度值（`0..2047`，驱动默认安全下限 `MinLevel = 50`）
  - `KTZ_BL_EN (0x08)`：bit 6 (`0x40`) 为背光输出总使能（`BL_EN`）

## 3. 实现原理
1. **SPB 初始化与持久化亮度**：驱动启动后打开 `I2C` SPB 目标并校验 `KTZ_DEVICE_ID`，读取设备参数中的 `BootLevel` / `Brightness` 恢复默认亮度。
2. **显示状态联动**：通过 `PoRegisterPowerSettingCallback` 监听 `GUID_CONSOLE_DISPLAY_STATE`；系统通知显示器关闭（`on == 0`）时保存并关闭背光，开启时恢复。睡眠/唤醒时背光跟随该回调（睡眠黑屏、唤醒亮屏）。
3. **IOCTL 与脚本控制**：暴露 `IOCTL_ELISHBL_GET_INFO` (`0x8A112400`)、`IOCTL_ELISHBL_SET_LEVEL` (`0x8A112404`)、`IOCTL_ELISHBL_READ_REG` (`0x8A112408`)、`IOCTL_ELISHBL_SET_POWER` (`0x8A11240C`)。

## 4. 已知限制
- 本机 Modern Standby（S0ix）进入较长时间待机时，SoC 侧仍可能因 GPU/SMMU 电源域掉电状态丢失而硬复位（详见 `Sources/elish-gpu/CHANGELOG.zh-CN.md` 的 V31–V36 记录）；在根因完全解决前，建议保持 `powercfg /change monitor-timeout-ac 0` 与 `standby-timeout-ac 0`，避免自动进入深度待机。
