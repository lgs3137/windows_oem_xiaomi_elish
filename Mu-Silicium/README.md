# 小米平板 5 Pro Wi-Fi 版 (`elish`) — Project Silicium (`Mu-Silicium`) UEFI 移植

基于 [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) 构建的 **小米平板 5 Pro Wi-Fi 版 (`elish`，`M2105K81AC`，高通 SM8250-AC / 骁龙 870)** UEFI 固件支持包。

## 功能与状态

- **存储 (UFS)**：`UFSDxe`，启用 `EnableUfsIOC = 1` 并配置 SM8250-AC 内存映射（`L17A`/`L6A` 供电轨）。
- **显示**：UEFI GOP SimpleFB（`1600x2560`，32bpp）；自定义引导菜单默认横屏，逻辑布局为 `2560x1600`，旋转绘制，不改变系统接管的 GOP 模式。
- **多系统启动菜单**：Xiaomi Pad 5 Pro，动态发现系统并按 Windows 11 → Linux → 切换卡槽 排序，提供重启到Fastboot、USB大容量存储模式、UEFI菜单，最后为关机。当前沿用 A/B 双槽，Android 切槽后需切回 UEFI 槽才能返回菜单。
- **硬件按键**使用 `ButtonsDxe`。菜单中音量键选择、电源键确认；默认 Windows 11，5 秒倒计时，读取按键后取消倒计时。
- **USB 大容量存储**通过启动管理器的 [Mass Storage Mode](Platforms/Xiaomi/elishPkg/Drivers/AutoMassStorageDxe/README.md) 按需导出 UFS LU0。普通启动保留系统的 USB 主机交接。
- **传感器**：`AdcDxe`、`TsensDxe`。
- **PCIe0 (`Drivers/PcieInitDxe`)**：初始化 SM8250 PCIe0 RC + QMP PHY + QCA6390（`WLAN_EN` GPIO20、`BT_EN` GPIO21、`PERST#` GPIO79、`CLKREQ#` GPIO80、`WAKE#` GPIO81），并在 `0x60000000` 处安装 `MCFG`。
- **Windows 11 ARM64 ACPI** 使用 `Platforms/Xiaomi/elishPkg/Acpi` 下的 SM8250 Kona-ID (`QCOM25xx`) DSDT，包含以下设备配置
  - `GIO0` `_UID = 1`
  - `UFS0` 供电轨 `L17A` / `L6A`，并在 `SCM0` 上设置 `_DEP`
  - `PEP0` `_CRS` RSC DRV2 (`0x18220000`) + AOP MSGRAM (`0x0C300000`)
  - QUP 重映射：`SPI4`（`0x990000`，触摸屏）、`I2C11`（`0xA8C000`，`KTZ8866` 背光 `ELIS8866`）、`I2C15`（`0x884000`，`FSA4480@0x42`）
  - `\_SB.TP01 / ACPI\NTTS3652` 是旧触控客户端，现由 ELISHHID revision 4 隐藏；实际触控保留绑定 `SPI4 / ACPI\QCOM250F`。
  - `\_SB.WPWR`（`ELIS6390`），用于 QCA6390 Wi-Fi/蓝牙电源及 UART6

## 目录结构

- `Resources/Configs/elish.toml`：`Mu-Silicium` 设备配置。
- `Platforms/Xiaomi/elishPkg/elish.dsc`、`elish.fdf`、`DeviceBuild.py`：平台构建定义文件。
- `Platforms/Xiaomi/elishPkg/Include/` 下的 `APRIORI.inc`、`DXE.inc`、`RAW.inc` 定义调度顺序和打包内容。`DXE.inc` 包含 PIL、SPSS、Limits 和充电模块。
- `Platforms/Xiaomi/elishPkg/Library/` 下的 `MemoryMapLib` 和 `ConfigurationMapLib` 分别定义地址范围和启动配置。地址与长度按 elish 合并 DT 和实际驱动交叉核对，详见[内存表说明](Platforms/Xiaomi/elishPkg/Library/MemoryMapLib/README.md)和[固件核对记录](elish-firmware.md)。
- `Platforms/Xiaomi/elishPkg/Drivers/PcieInitDxe/`：PCIe0 启动 (bring-up) DXE 驱动。
- `Platforms/Xiaomi/elishPkg/Acpi/` 存放 ACPI 源文件、编译产物和 `AcpiTables.inf`。

## 动态发现启动器菜单操作与配置

默认 Windows 11，倒计时 5 秒。音量键对应上下选择，电源键确认，任意读到的按键取消倒计时。
EFI 启动器返回或失败后重新显示菜单并取消倒计时。UEFI Boot Manager 调用原 Mu 菜单。
USB Mass Storage 调用已有的 ElishMassStorage 应用，普通开机不导出磁盘。

（可选）完整示例文件：
[elish-boot.cfg](Resources/elish-boot.cfg)
将文件复制到一个已挂载 FAT 文件系统的**根目录**，一般是 Windows 使用的 EFI 系统分区（ESP）。
文件名必须是 elish-boot.cfg，不能带 .txt 后缀；不放在 EFI 子目录，也不放在 Windows 的 C: 根目录。
不需要重新编译或刷写 UEFI，保存配置后下次进入菜单读取生效。

### 支持的字段与限制

| 字段 | 默认值 / 含义 | 使用说明 |
| --- | --- | --- |
| timeout | 5 秒 | 0 表示等待按键，范围 0～60；超过 60 按 60 处理。读取到按键后取消倒计时。 |
| default | 默认优先 Windows | 对最终显示名称做不区分大小写的子串匹配，选第一个匹配项；未匹配时优先 Windows，否则第一项。修改显示名后同步检查此值。 |
| windows_label | Windows 11 | Windows 启动器的显示名称；不改变 EFI 路径或发现规则。 |
| slot_label | Switch Slot | 切槽项目名称；不决定目标槽，也不会凭空增加切槽项。 |
| android_label / hyperos_label | slot_label 的兼容别名 | 旧值 Android 自动迁移为 Switch Slot；自定义英文值仍保留。多个标签键以最后读到的值为准，建议只选一个。 |
| fastboot_label | Fastboot | Fastboot 维护项的显示名称。 |
| entry | 无 | 可重复，格式为“显示名称 \| EFI 路径”；最多解析 4 项，文件必须已存在。路径从 FAT 卷根目录起算，可用反斜杠或正斜杠，不能使用 C: 等盘符。 |

配置没有 INI 分节。注释用单独一行的 # 或 ;，**不支持值末尾的行内注释**；
例如 timeout=5 # seconds 不应使用。配置键不区分大小写，未知键和空值忽略。
除 entry 外，同名字段以最后一次有效赋值为准；不支持通过空值清除已有设置。

配置文件只读取前 **4096 字节**，请控制总大小；名称最多保留 47 个 ASCII 字符，
自定义 EFI 路径最多保留 127 个 ASCII 字符。建议只保留一份配置；
多个卷上存在配置时按枚举顺序合并，后读到的标量覆盖前值，自定义项累计至 4 项上限。

## 编译说明 (Ubuntu 24.04 x64)

### 使用 GitHub Actions 手动编译

1. 打开 **Actions → elish UEFI · 构建与发布 → Run workflow**，选择要构建的分支和配置：`RELEASE`（默认）或 `DEBUG`。
2. 本次更新日志可留空；留空时发布页不显示「本次更新」。如需填写，多条更新用中文分号 `；` 分隔，例如：`修复启动菜单按键响应；更新设备安装说明`，发布时会逐条展示。
3. 可选填发布标签（如 `v1.2.0`）；留空时按构建配置、香港时间和运行编号生成。确认信息后点击 **Run workflow**。

构建阶段会检出 Mu-Silicium 及其子模块，应用本仓库的平台文件并生成镜像。发布阶段会再次验证 SHA-256，再创建 Release。运行摘要提供发布页链接；发布页包含手填日志、两个源码版本、构建记录、镜像大小、下载与校验说明。运行页面的 **Artifacts** 也保留同一组文件 30 天。

### 本地编译

```bash
git clone --revision=5588e3fe68159d37e795c42c7840e323d06b8dc2  https://github.com/Project-Silicium/Mu-Silicium.git --recursive --depth=1
cd Mu-Silicium
# 将本目录下所有文件解压到 Mu-Silicium 根目录
./setup_env.sh -p apt
stuart_setup  -c Platforms/Xiaomi/elishPkg/DeviceBuild.py
stuart_update -c Platforms/Xiaomi/elishPkg/DeviceBuild.py
rm -rf Build/elishPkg && python3 build_uefi.py -d elish -r RELEASE
```

输出的可启动镜像为 `Mu-elish.img`。双系统设备请先备份现有启动镜像，确认 Windows 对应的启动槽并保留 Android 和救援入口。
