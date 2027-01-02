# elish-keyboard — Xiaomi Pad 5 Pro Magnetic Keyboard Filter (Windows ARM64)

## 1. 项目概述

`elish-keyboard` 是用于小米官方磁吸键盘 Windows ARM64 KMDF HID 下层过滤驱动项目，面向 **Xiaomi Pad 5 Pro（Elish）磁吸键盘**相关的 Nanosic USB HID 接口。

## 2. 实现原理
- **INF（`elish-keyboard.inf`）**：作为 `HidUsb` 下的 `LowerFilters` 附加到 `USB\VID_3206&PID_3FFC&MI_00..MI_03`，并设置 `SelectiveSuspendEnabled = 0` 和 `EnhancedPowerManagementEnabled = 0`。
- **GPIO 上拉（`D0Entry`）**：将 `LPASS LPI GPIO 9`（`0x033C9000`）设置为 `bias-pull-up`（`bits[1:0] = 3`）。
- **持续 IN 轮询（`MI_02` / `MI_03`）**：从 `SELECT_CONFIGURATION` / `SELECT_INTERFACE` 捕获 `InPipeHandle`（`EP 0x84` / `EP 0x85`），并在处于 `D0` 状态时保持一个异步中断 IN URB 挂起。
- **静默保活（`MI_02`）**：捕获 `OutPipeHandle`（`EP 0x04`），并在配置完成后以及处于 `D0` 状态时每隔 `3000 ms` 发送 32 字节 MCU 查询包（`4E 31 80 38 A1 01 01 DA ...`）。

ConsoleDisplay 关闭时停止主动查询和已完成 IN 的重提交；亮屏后延迟 50ms，由工作项重新应用 LPI GPIO9 上拉并恢复查询及 MI_02/MI_03 读取。即使 S0 中设备一直处在 D0，也执行该恢复路径。通知通道的取消或读取失败使用 250ms 重试，连续失败超过 8 次改为 3 秒周期；D0Exit 停止定时器并清理工作项。

实机仅恢复读取和 USB 复合设备重启仍不能恢复输入。现命令接口在经历实际熄屏后，亮屏至少 3 秒时执行一次 MCU 复位：确认 GPIO141 的原有 GPIO 输出复用、无启用中断、GPIO127 供电输出为高，再对 GPIO141 拉低 150ms 并恢复原值。不修改复用或电源线；不在初次亮屏通知中无条件复位，不通过新枚举反复触发。复位后立即返回工作项，避免 PnP 等待工作项与同步 USB 调用互相等待。该方案参考本地 Linux 唤醒脚本及原厂 DTS/本项目 UEFI 的板级引脚定义，实机结果见[本轮验证](../elish-soc/SLEEP-FIX-20270102.zh-CN.md)。

`tests/test_mcu_reset.py` 对实际复位函数验证正常脉冲、错误复用、供电关闭、中断所有权、无效寄存器、IRQL、映射失败和已处于复位的拒绝路径。按需 ETW provider `{E1158250-0102-454E-8947-C6310B610118}` 只记录恢复阶段时间、GPIO 配置/电平和状态码，不记录按键或 HID 报告内容。

## 3. 编译环境

需要 Windows 11 x64 主机，以及与目标 Windows ARM64 系统匹配的：

- Windows SDK
- Windows Driver Kit（WDK）
- MSBuild / Visual C++ Build Tools（可使用独立 Build Tools，不要求安装完整 Visual Studio IDE）

## 4. 构建与安装

在项目根目录执行 `.\build-all.ps1 -Only elish-keyboard,elish-sensors`，分别生成 `Platform\Drivers\elish-keyboard` 和 `elish-sensors`。平板全量安装使用 `.\install-all.ps1`。若只升级合盖逻辑，按[安装指南](../../README.md#只更新合盖功能)更新传感器即可。

只升级键盘可运行 `.\install-all.ps1 -OnlyKeyboard -NoRebootPrompt`，完整包排队到下次重启，随后手动重启；`-StageOnly` 只暂存。安装路径回归脚本为 `tests/Test-DeferredInstallation.ps1`，用模拟安装边界验证键盘/触摸维护分支不会进入整套安装，也不会实时替换设备驱动。2027-01-02 的短按电源键及合盖短测均确认免拔插恢复，复位 ETW 返回成功；长时间待机仍需复核。

## 5. 区分按键故障和合盖故障

键盘的 LPASS LPI GPIO9 用于接口上拉。平板内置的盖子霍尔开关接在 TLMM GPIO110，由[传感器驱动](../elish-sensors/README.md#官方键盘盖的霍尔开关)处理。USB 接口可能在折叠或拔出时消失，驱动不以此判断盖子状态。

用管理员 PowerShell 运行 `.\install-all.ps1 -Lid Status`。键盘展开且吸附后检查 `MI_00` 到 `MI_03` 是否均为 `OK`，再测试打字与触控输入。若输入正常但合盖无响应，检查 `ElishSensors`、`lid:` 日志和 Windows 合盖电源策略。断开键盘后 `elish-keyboard` 可显示为停止。
