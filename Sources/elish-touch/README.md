# elish-touch — Xiaomi Pad 5 Pro Touchscreen (NT36523)

为小米平板 5 Pro elish 提供 Windows 11 ARM64 HID 多点触控。绑定 `ACPI\QCOM250F`，直接操作 QUP0 SE4 GENI SPI（`0x00990000`，9.6 MHz），触摸轮询为有触摸时 4 ms、空闲时 12 ms。

## 面板和固件选择

驱动在 PrepareHardware 阶段读取 UEFI 运行时变量 `ElishTouchPanel`，在首次下发固件前确定屏幕厂商：

| 面板身份 | 固件（安装至 `%SystemRoot%/System32/drivers`） |
| --- | --- |
| CSOT，Vendor=1 | `novatek_nt36523_fw01.bin` |
| BOE，Vendor=2 | `novatek_nt36523_fw02.bin` |
| 变量读取失败或身份无效 | 默认 CSOT/fw01，并记录回退日志 |

UEFI 沿用原厂 elish DisplayDxe 的 GPIO38（LCD_ID）识别方法：输入上拉、下拉采样；恒低为 BOE，恒高或悬空为 CSOT。每个状态连续取三次稳定读数，采样结束恢复原厂的输入无上下拉配置。采样失败或出现异常组合时发布未知身份。该变量不写入持久 NVRAM，每次启动重新生成。

变量 GUID、24 字节版本化数据结构、采样映射和 Windows 校验规则共用 `Mu-Silicium/Platforms/Xiaomi/elishPkg/Include/ElishTouchPanel.h`。UEFI 实现在相邻的 `Library/ElishBootManagerLib/ElishTouchPanel.c`。

## 构建与安装

从项目根目录执行：

```powershell
.\build-all.ps1 -Only elish-touch
```

签名包输出到 `Platform/Drivers/elish-touch`，包括 SYS、INF、CAT 及两份固件。

只更新触摸屏包，并在下次启动整体生效：

```powershell
.\install-all.ps1 -OnlyTouch -NoRebootPrompt
```

此入口使用现有 `DiInstallDriverW(DIIRFLAG_INSTALL_AS_SET)` 机制排队完整驱动包，不立即重启设备栈。`-StageOnly` 只预存包；`-AutoRebootSeconds` 可指定重启倒计时。UEFI 镜像仍需手动刷入。

## 日志与验证

日志：`C:/Windows/Temp/nt36523_diag.txt`。

- `panel: UEFI ... selected=1/2`：面板身份及采样值。
- `identity unavailable/invalid; defaulting to CSOT/fw01`：身份读取失败，执行默认策略。BOE 用户遇到此行须先检查配套 UEFI。
- `fw[1]` / `fw[2]`：实际下发的固件，`dl=00000000` 表示下载成功。
- `fw[mem]`：复用所选厂商的内存缓存。

不连接硬件即可运行生产 `BringUp()` 的固件选择回归测试（需要 Python 和 clang）：

```powershell
python Sources/elish-touch/test-firmware-selection.py
```
