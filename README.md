# 小米平板 5 Pro (Wi-Fi 版) Windows 11 ARM64 OEM 驱动与 UEFI 项目

本项目为 **小米平板 5 Pro (`M2105K81AC`，Qualcomm Snapdragon 870 / SM8250-AC)** 提供完整的 Windows 11 ARM64 原生驱动源码、Mu-Silicium UEFI 平台配置、原厂配套固件及自动化编译/部署脚本。

当前实机为小米平板 5 Pro Wi-Fi（CSOT，6+128 GB，Windows 11 26300.9974）。

---

[编译与安装指南](#编译与安装) · [磁吸键盘与合盖测试](#官方磁吸键盘与合盖睡眠) · [WinPE 装机说明](Platform/WinPE/README.md)

## 仓库目录结构

```text
windows_oem_xiaomi_elish/
├── README.md
├── build-all.ps1              # 构建和签名
├── install-all.ps1            # 安装、维护和回退
├── Mu-Silicium/               # UEFI 与 ACPI
├── Sources/                   # 驱动、构建输入和诊断工具
└── Platform/
    ├── driver-order.txt       # WinPE 与 Windows 共用的安装顺序(由releases发布)
    ├── Drivers/               # 常规驱动包、各包固件和测试公钥(由releases发布)
    ├── Kona/                  # SM8250 通用驱动(由releases发布)
    ├── QCDX/                  # GPU、集成视频、平台依赖和 Hexagon CDSP(由releases发布)
    ├── WinPE/                 # 离线注入、证书和无人值守应答
    └── Scripts/               # 外设管理脚本
```

---

## 硬件适配矩阵

| 硬件模块 | 状态 | 驱动 / 组件 | 核心技术方案 |
|---|---|---|---|
| **平台电源管理** | ✅ 已适配 | `Platform\QCDX\qcpep`，服务 `qcpep_8480` | QualcommPEP SM8250 |
| **蓝牙** | ✅ 已适配 | `elish-pwr` + `htbtfw20.tlv` | 驱动接管 QUP0 SE6 GENI UART (`0x00998000`) 并挂载 `BthMini` 总线 |
| **Wi-Fi** | ✅ 已适配 | `elish-pwr` + `WLAN_QCA6390` | `elish-pwr` 配置供电与 PCIe0 SMMU；`WLAN_QCA6390` 已内置专属 `bdwlan.elf` |
| **双电芯电量计与快充** | ✅ 已适配 | `elish-batt` + `elish-batt.ps1` | SPMI 读取 PM8150B 电量/电压/电流，支持 15W–18W SMB5 PPS 11V快充与温控降流 |
| **屏幕背光** | ✅ 已适配 | `elish-backlight` + `elish-brightness.ps1` | QUP I2C 控制 KTZ8866 (`0x11`)，支持动态调光、SPMI PON 电源键短按息屏/亮屏及 VHF 内核态 `Win+L` 锁屏联动 |
| **触控屏** | ✅ 已适配 | `elish-touch` | QUP0 SE4 GENI SPI (`0x00990000`) 轮询读取 NT36523 并上报 HID（含看门狗内存固件缓存重刷） |
| **官方磁吸键盘** | ✅ 已适配 | [elish-keyboard](Sources/elish-keyboard/README.md) | LPASS LPI GPIO9 上拉，维护 HID 输入和 MCU 保活 |
| **合盖睡眠与开盖唤醒** | 已验证 | [elish-sensors](Sources/elish-sensors/README.md#官方键盘盖的霍尔开关) | 读取 GPIO110 霍尔开关，按 Windows 电源计划执行。深度低功耗唤醒待验证 |
| **8 扬声器与内置麦克风** | ✅ 已适配 | `elish-audio` + `adsp.*` + `cs35l41*` | ADSP PAS 启动（含预清理与冷启动自动重试）+ MI2S2 + 8× CS35L41 + WCD9380 (`SWR2` + `TXMACRO` + `TX_CODEC_DMA_TX_3`) |
| **三轴+光感传感器** | ✅ 已适配 | `elish-sensors` + `slpi.*` | SLPI PAS 启动（含重加载前旧状态清理）+ FastRPC + QMI SSC -> Windows HID Sensor Class（加速度/陀螺仪/磁力计/环境光） |
| **北斗 / GPS 定位** | ✅ 已适配 | `elish-gps` + `elish-gps.ps1` | QUP0 SE5 GENI UART @ 921600 -> `COMx`（默认关闭省电，支持脚本热启/热关/调试） |
| **USB-C 自动 5V OTG 供电** | ✅ 已适配 | `elish-otg` + `elish-otg.ps1` | 内核态轮询 PM8150B `TYPEC_MISC_STATUS`/`USBIN` 自动检测热插拔并控制 `CMD_OTG` (`0x1140`)，带防倒灌互锁与手动调试接口 |
| **后置闪光灯 / 手电筒** | ✅ 已适配 | `elish-torch` + `elish-torch.ps1` | SPMI 控制 PM8150L Flash LED (`0x05D3`)，支持开关/亮度调节 (`ROOT\ELISH_TORCH`) |
| **USB 外设与网络共享** | ✅ 已适配 | `elish-usb-inbox` | 收件箱 INF 绑定 Hub / U 盘 / USB HID / Android RNDIS & NCM |
| **PM8150 硬件 RTC 校时** | ✅ 已适配 | `elish-rtc` | 内核态读取 `PM8150` 硬件秒计数器并在开机时自动校准 UTC 时间，支持自动学习偏移量 |
| **Adreno 650** | ✅ 已适配 | `Platform\QCDX\GPU`，`ACPI\QCOM253A` | 动态调频，默认上限 670 MHz。 |
| **集成视频** | ✅ 已适配 | `Platform\QCDX\GPU` | H.264 硬解最高实测 3840×2160。Windows 自动枚举、激活高通 H.264 和 HEVC 编码器，FFmpeg 硬编及重启复验通过。内置 UFS 若被误标为便携系统，见[验收与修复方法](Sources/elish-qcdx/QCDX.md#集成视频验收)。 |
| **可信执行环境** | ✅ 已适配 | `Platform\QCDX\TrEE` | QcTrEE 绑定 `ACPI\QCOM2576`，提供 PassThrough、MemSharing 和原生文件服务。 |
| **侧边指纹 / Windows Hello** | ✅ 已适配 Goodix **FPC 待实机验收** | [elish-fingerprint](Sources/elish-fingerprint/README.md)，`elish-fingerprint` | 原厂 QTEE TA + KMDF WBDI + WBF；Goodix 录入、正误手指、删除、双指、重启持久化及睡眠恢复已通过。FPC1540 已核对本机 HAL 并补齐协议，未作硬件验收。 |
| **Hexagon 698** | ✅ 已适配 | `elish-npu` 与 Windows ML 自定义算子 | 设备管理器列为 Hexagon 698 Compute DSP，FastRPC 三档与 Windows ML 自定义矩阵算子均通过实机验证。独立计算子设备支持 D3D12 Generic 和 DirectML。详细验证见 [NPU 说明](Sources/elish-npu/README.md)。 |
| **前置摄像头** | ✅ 已适配 | CSOT 实机已验证 OV8856 经 CSIPHY4、CSID1、IFE1 WM23 采集 1632×1224 RAW10。Windows 识别为前置相机，通过 AVStream 输出 1280×960，目标 15 帧/秒。支持 WinRT 拍照和录像。见[摄像头说明](Sources/elish-camera/README.md)。 |
| **后置主摄** | ✅ 已适配 | OV13B10 采集 2104×1560 RAW10，CN3927V 支持持续追焦和应用手动调焦。 |
| **后置副摄** | ✅ 已适配 | Hi556 使用 1296×972 合并读出预览，保留 2592×1944 RAW10 单帧诊断。三路相机均输出 1280×960，轮流使用。副摄提供彩色图像，尚无双摄同步及深度图。见[三摄说明](Sources/elish-camera/README.md)。 |


---

## 已知问题与注意事项

1.  **音频与内置麦克风（`elish-audio`）**
   - 依赖 `%SystemRoot%\System32\drivers\elish-audio` 下完整的 `adsp.*` 固件（`adsp.mdt` / `adsp.b00..bXX`）。
   - 开机阶段 ADSP 与 `qcpep`/`qcsmmu` 初始化存在时序依赖，驱动已改为后台异步初始化（不阻塞开机/设备管理器转圈）并内置最多 4 轮完整冷启动重试，且每次播放/录音前自动复检 SMMU Bypass；若个别开机仍遇 `Code 10` 无声，可在设备管理器禁用再启用一次声卡恢复。
2. **Wi-Fi（`WLAN_QCA6390`）**
   - **固定 Wi-Fi MAC**：因本机无 Qualcomm DPP `WLAN.PROVISION` 分区，原厂 `qcwlan6800sc81.sys` 在回退分支会硬编码生成 `02:03:7F:<随机3字节>`。本仓库已将 `qcwlan6800sc81.sys` 中的随机读取指令替换为固定常量（永久固定为 `02-03-7F-01-15-00`），并由 `build-all.ps1` 自动重签 `.sys` 与 `.cat`；同时建议在系统 WLAN 设置中关闭「随机硬件地址」。
3. **北斗 / GPS（`elish-gps`）与后置手电筒（`elish-torch`）**
   - GPS 默认处于关闭省电状态，需通过 `elish-gps.ps1` 按需开启串口输出；手电筒通过 `elish-torch.ps1` 控制开关与亮度。
4. **硬件 RTC 时间校验（`elish-rtc`）**
   - 首次全新装机、尚未学习 `RtcOffset` 前若系统时间早于证书生效日期，请先联网同步时间一次，驱动会自动记住偏移量并在后续断网重启时自动校时。
5. **Android A/B 槽位重启回退（`boot_a` / `fastboot`）**
   - 高通 ABL 会在每次引导 `successful_boot = 0` 的槽位时扣减 `tries_remaining`（约 7 次后回退到另一槽位或进入 `fastboot`）。在 Windows 成功进入桌面后，以管理员身份运行 `Platform\Scripts\elish-ab-slot.ps1 -MarkSuccessful` 即可将当前活动槽位永久标记为 `successful_boot = 1`（重新刷写 `boot` 镜像后需再执行一次）。
6. **指纹传感器（`elish-fingerprint`）**
   - 当前仅真机适配`Goodix`硬件的指纹传感器。Windows不支持Administrator用户使用指纹，请自行新建普通用户设置登录密码并重启后再在设置-账户中录入Windows Hello指纹。睡眠唤醒后可能需要1~3秒重新初始化驱动才可使用指纹认证，暂无法做到短按电源唤醒+解锁认证。
7. **相机（`elish-camera`）**
   - 当前相机驱动画质未做任何优化处理。
8. **HDR**
   - 开启全局HDR后，流畅度会有所下降。
9. **首次启动脚本失败不会循环重启**：失败时前台窗口保留红色错误并等待回车，不安排自动重启；已排定的重启可用 `shutdown /a` 取消。补救步骤见[首次启动脚本失败或报错的补救办法](#首次启动脚本失败或报错的补救办法)。
10. **首次启动后的重启可能较慢**：新系统同时进行首次初始化/Windows 更新时，进入重启阶段可能需要 1–5 分钟才断电重启，属于系统行为；脚本在 30 秒倒计时后会执行 `shutdown /r /t 30 /f`。
- **指纹厂商必须由安装介质预置**：用 `Platform\WinPE\fingerprint-vendor.txt`（`Goodix`/`Fpc`/`Skip`）声明，详见 [WinPE 说明](Platform/WinPE/README.md#2-指纹厂商配置platformwinpefingerprint-vendortxt)。

### 首次启动脚本失败或报错的补救办法

安装流程是幂等的，出现问题时**不需要重装系统或重做 PE**，按下面步骤看日志并重跑即可。

**1. 先看现场和日志**

- 前台安装窗口（标题“Elish 首次启动驱动与固件安装（请勿关闭或操作设备）”）如果失败，会红字显示 `[失败] ...` 并停在“按 Enter 键关闭此窗口”，**不会自动重启**。
- 完整记录：`C:\windows_oem_xiaomi_elish\elish_firstboot.log`（每次运行追加，含开始/结束时间）。
- 非阻断子系统错误：`C:\ProgramData\Elish-Install\errors.log`（相机/GPT Guard/QCDX/指纹等，不阻止其他驱动和重启）；指纹单独记录在 `C:\ProgramData\Elish-Fingerprint\install-errors.log`；完成标记为 `C:\ProgramData\Elish-Install\last-pass.txt`。
- PE 阶段日志：`C:\windows_oem_xiaomi_elish\elish_install.log`、`elish_dism.log`、`elish-winpe.log`。
- 驱动排名/安装细节：`C:\Windows\INF\setupapi.dev.log`（搜索对应设备或 `Signer Score`）。

**2. 手动重跑首次启动脚本（最常用）**

在平板上以管理员身份打开 Windows PowerShell，然后运行（把厂商换成实际值 `Goodix`/`Fpc`，跳过指纹用 `Skip`）：

```powershell
cd C:\windows_oem_xiaomi_elish
.\install-all.ps1 -FirstBoot -NoRebootPrompt -FingerprintVendor Goodix -AutoRebootSeconds 30
```

脚本会重新校验平台服务、修复未正确绑定的 GPU/键盘包、补建根设备节点与状态令牌，最后安排一次自动重启。已排定的重启倒计时可用 `shutdown /a` 取消；需要立即重启可执行 `shutdown /r /t 0 /f`。重复执行是安全的。

注意必须是字面盘符路径（`C:\...`）；若系统盘不是 C: 请对应替换。也可以不重启，直接按第 2 步手动执行。

**3. GPU（QCDX）未加载，仍为 Microsoft Basic Display Adapter**

先看日志里的 `Initial QCDX binding failed` 或 `setupapi.dev.log` 中 `qcdx8280.inf` 是否 `Signer Score - Unsigned` 且 `Outranked`（被收件箱 `display.inf` 击败）。手动修复：

```powershell
pnputil /enum-drivers | Select-String -Context 1,2 'qcdx8280.inf'   # 找到发布名称 oemXX.inf
pnputil /delete-driver oemXX.inf                                    # 不加 /force；确认未被占用
pnputil /add-driver C:\windows_oem_xiaomi_elish\Platform\QCDX\GPU\qcdx8280.inf /install
Restart-Computer
```

重启后应看到 `ACPI\QCOM253A` 绑定 `QCDX`、显卡为 Qualcomm Adreno 650。也可直接重跑第 2 步，由脚本自动完成删除、在线重导、绑定与 `PortableOperatingSystem=0` 修正。

**4. 磁吸键盘无反应**

确认键盘已吸附且 USB 设备 `USB\VID_3206&PID_3FFC&MI_00..03` 出现，然后执行：

```powershell
pnputil /add-driver C:\windows_oem_xiaomi_elish\Platform\Drivers\elish-keyboard\elish-keyboard.inf /install
Get-CimInstance Win32_SystemDriver -Filter "Name='elish-keyboard'" | Select Name,State
# State 应为 Running；若仍不是，拔下重吸键盘或重启一次
```

若日志出现黄色 `警告: Package oemXX.inf (elish-keyboard.inf) is in use ...`：这是旧版脚本尝试删除正在使用的包，无实际影响；新版脚本在过滤服务运行时会跳过修复并静默保留在用包，不再产生该警告。

**5. NPU 正常但没有 HVX / DirectML 子设备**

见 [WinPE 说明第 3 节](Platform/WinPE/README.md#3-cdsp-状态种子platformwinpestate)：把 `startup.state`、`compute.state` 写回 4 字节 DWORD 2 并重启。

**6. 指纹未工作或厂商警告**

- 查看 `HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\ELISH_FINGERPRINT\0000\Device Parameters\FingerprintVendor`：`1`=Goodix、`2`=Fpc。
- 尚未绑定时可直接重新选型并排队：`.\install-all.ps1 -Fingerprint Stage -FingerprintVendor Goodix`（或 `Fpc`），完成后重启。
- 已经绑定过其他厂商时必须先 `.\install-all.ps1 -Fingerprint Rollback` 并重启，再执行上面的 Stage。详见 [指纹说明](Sources/elish-fingerprint/README.md)。

**7. 相机 / GPT Guard 等可选步骤报错**

这些步骤在首次启动中失败只记录到 `%ProgramData%\Elish-Install\errors.log` 并继续，不影响其他驱动。可单独维护：相机执行 `.\install-all.ps1 -OnlyCamera`，GPT Guard 执行 `.\install-all.ps1 -GptGuard Stage`，随后重启。

---

## 编译与安装

### 标准构建与安装

**编译前，请下载[最新驱动包](https://github.com/lgs3137/windows_oem_xiaomi_elish/releases)覆盖到项目目录下**

构建和安装脚本位于项目根目录。以下命令均从项目根目录执行。开发机使用带 ARM64 工具链的 VS 开发者 PowerShell，平板使用管理员 Windows PowerShell 5.1。

Platform/Drivers 与 Platform/Kona 的驱动目录统一使用无数字前缀名称，构建目标与输出目录同步，例如 elish-camera、WLAN_QCA6390、SCM。首次安装依赖由 [driver-order.txt](Platform/driver-order.txt) 的阶段和行序定义；GPU、相机、GPS、内核服务及指纹的专门安装步骤仍由安装脚本处理。部署时使用同批次脚本与完整 Platform 目录。QCDX 和指纹包不再生成或读取额外的文件哈希清单，签名证书位于 Platform/Drivers/ElishTestDriverCert.cer，Windows INF/CAT 驱动签名流程保留。

| 操作 | 执行位置 | 命令 |
|---|---|---|
| 编译并签名整套驱动 | 开发机 | `.\build-all.ps1` |
| 安装完整驱动，按提示重启 | 平板 | `.\install-all.ps1` |
| 查看磁吸盖、传感器、键盘和电源记录 | 平板 | `.\install-all.ps1 -Lid Status` |

使用配套的最新 `Mu-elish.img` 和同批次的 `Platform` 目录。当前镜像 SHA-256 前缀为 `8a598bb56b63`，隐藏规则为 `ELISHHID` revision 4，空驱动已归档，不加入升级检查；验证状态见 [退役记录](others/elish/windows/20270101-elish-hide/README.md)。脚本会导入随包证书、校验 QCDX 并按清单安装驱动。各驱动的 INF 负责将本包固件安装到 Windows 所需位置。使用自签名驱动前请确认签名来源可信，平板已开启测试签名。使用项目自带的已签名包时可以跳过编译。

### 第一部分：准备工作

1. **硬件与环境**：
   - 小米平板 5 Pro (Wi-Fi 版 `M2105K81AC`)，已解锁 Bootloader；
   - 请先自行操作平板内置存储分区（务必谨慎细心操作，至少包含`esp`、`win`这2个分区）
   - (如果自行编译驱动)一台 x86_64 Windows 11 工作机，已安装 Visual Studio/WDK (`10.0.28000.0` 或兼容版本，ARM64 组件)；若重编 GPU 用户态，还需 Python/Meson/Ninja、Git for Windows、Windows 版 llvm-mingw、glslangValidator 和 MSYS2（仅提供原生 Windows GNU Make 工具，不需要 WSL）；
   - 本项目已配套所需固件与 `Platform\Kona\` 通用驱动。若要自行更新固件，请使用小米平板 5 Pro elish 官方 Android 固件自行提取。

---

### (跳过，则使用默认签名)第二部分：电脑端一键编译并签名全部驱动

注意：请自行安装编译环境

在本仓库目录中以管理员身份运行 PowerShell：

```powershell
cd D:\windows_oem_xiaomi_elish
.\build-all.ps1
```

#### 使用 GitHub Actions 发布驱动 ZIP（当前暂未正式发布打包，请直接下载项目压缩包）

在 **Actions → elish 驱动 · 构建与发布 → Run workflow** 选择要编译的分支。更新日志可留空，多条用 `；` 分隔；标签留空会生成独立的 `elish-drivers-…` 标签，不影响 UEFI 发布。

工作流在 `windows-2022` 上调用同一个 `build-all.ps1` 编译 `Release|ARM64` 并测试签名。成功后，从 **Releases** 下载 `elish-drivers-arm64.zip` 和同名 `.sha256` 校验文件。可用 `Get-FileHash .\elish-drivers-arm64.zip -Algorithm SHA256` 核对摘要。

ZIP 包含根目录 `Mu-elish.img`（及 `Mu-elish.img.sha256`）与子目录 `windows_oem_xiaomi_elish\`（内含 `install-all.ps1`、`Platform\driver-order.txt`、Drivers、Kona、QCDX（含 TrEE）、Scripts 和 WinPE）。诊断工具保留在各自源码目录。构建输入见 [SM8250 构建说明](Sources/elish-soc/README.md)。本地可用 `.\build-all.ps1 -Pack` 生成同布局的 `windows_oem_xiaomi_elish.zip` 发布包。

---

### 第三部分：制作全自动装机 PE 并全新安装 Windows 11

本仓库在 `Platform\WinPE\` 下提供了全自动 PE 注入脚本（`startnet.cmd`、`auto_elish.cmd`、`elish_ca.reg`、`unattend.xml`），可在全新安装 Windows 11 时自动完成**测试 CA 证书注入、平台与启动驱动注入、无人值守应答与 UEFI 引导修复**。

#### 准备并注入文件到 WinPE（`boot.wim`）

* 推荐使用无内置驱动版本[WinPE](https://drive.google.com/drive/folders/1-k4LwTuVw48e3Es_CIKPNf68CA9HXYRb)
* 可在这里下载[Windows 11 arm64](https://arkt-7.github.io/woawin/)安装镜像
* 下载驱动包及刷入最新版本UEFI [windows_oem_xiaomi_elish.zip](https://github.com/lgs3137/windows_oem_xiaomi_elish/releases)
* (可选)无需切换卡槽同时实现Android和UEFI引导可参考[kShimC4elish](https://github.com/lgs3137/kShimC4elish)

### Ubuntu（可选）可刷入[Ubuntu CLI系统](https://github.com/lgs3137/xiaomi-elish-linux/releases)内置安装系统镜像工具包
* 确认你的`esp`分区挂载在`/boot`目录下，且剩余空间足够

```bash
# 创建 EFI 引导相关文件夹
sudo mkdir -p /boot/EFI/Microsoft/Boot /boot/Boot /boot/sources
```

#### 1. 下载本项目并解压到 `/root`目录下, 如：`/root/windows_oem_xiaomi_elish`

若使用发布包 `windows_oem_xiaomi_elish.zip`，解压后根目录是 `Mu-elish.img`（可刷入引导）与 `windows_oem_xiaomi_elish/` 子目录；下面命令中的 `repo` 指向该子目录即可（即 `repo=/root/windows_oem_xiaomi_elish/windows_oem_xiaomi_elish`）。直接克隆仓库时 `repo=/root/windows_oem_xiaomi_elish`。

#### 2. 下载并解压提取[WinPE](https://drive.google.com/drive/folders/1-k4LwTuVw48e3Es_CIKPNf68CA9HXYRb)里`boot.wim`文件到 `/boot/sources` 目录下，如：`/boot/sources/boot.wim`

```bash
# 替换PE镜像启动脚本
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add /root/windows_oem_xiaomi_elish/Platform/WinPE/startnet.cmd /Windows/System32/startnet.cmd"

# 插入PE镜像注入驱动脚本
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add /root/windows_oem_xiaomi_elish/Platform/WinPE/auto_elish.cmd /Windows/System32/auto_elish.cmd"

# 删除PE镜像旧驱动目录
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="delete --recursive /windows_oem_xiaomi_elish" 2>/dev/null

# 插入PE镜像驱动目录
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add /root/windows_oem_xiaomi_elish /windows_oem_xiaomi_elish"
```

#### 3. 下载[Windows 11 arm64](https://arkt-7.github.io/woawin/)安装镜像esd或wim镜像文件到`/root`目录下，如：`/root/win11.26300.9974.esd`

* 确认平板的`win`分区路径，可执行 `fdisk -l /dev/sda` 查看，** 千万别搞错!千万别搞错!千万别搞错! **

* 确认win11镜像内的系统版本索引，可执行 `sudo wimlib-imagex info /root/win1126h2.esd` 查看，标准镜像一般有多个版本包含

#### 4. 格式化win分区并释放Windows系统镜像
```bash
# 以 win11.26300.9974.esd 系统版本索引 2 为例、win 分区路径为 /dev/sda37

# 确保分区未挂载状态
sudo umount /dev/sda37 2>/dev/null

# 格式化 /dev/sda37 分区为NTFS格式，并命名为 Windows
sudo mkfs.ntfs -f -L Windows /dev/sda37

# 释放 win11.26300.9974.esd 镜像中索引 2 的系统版本到 /dev/sda37 分区
sudo wimlib-imagex apply /root/win11.26300.9974.esd 2 /dev/sda37
```

#### 5. 创建系统引导
```bash
# 创建挂载目录
sudo mkdir -p /mnt/win

# 确保目录未被挂载
sudo umount /mnt/win 2>/dev/null || true

# 修复ntfs分区
sudo ntfsfix -d /dev/sda37

# 挂载 /dev/sda37 Windows系统分区到 /mnt/win 目录
sudo mount -t ntfs-3g /dev/sda37 /mnt/win || sudo mount -t ntfs3 /dev/sda37 /mnt/win

# 创建WinPE系统引导并卸载Windows系统分区
sudo cp -rf /mnt/win/Windows/Boot/EFI/bootmgfw.efi /boot/EFI/Microsoft/Boot/bootmgfw.efi
sudo cp -rf /mnt/win/Windows/Boot/DVD/EFI/BCD /boot/EFI/Microsoft/Boot/BCD
sudo cp -rf /mnt/win/Windows/Boot/DVD/EFI/boot.sdi /boot/Boot/boot.sdi
sudo cp -rf /mnt/win/Windows/Boot/EFI/zh-CN /boot/EFI/Microsoft/Boot/ 2>/dev/null
sync
sudo umount /mnt/win 2>/dev/null
```

#### 6. 重启系统，选择Windows 11引导，会自动开始进入WinPE系统，执行自动注入驱动，并修复下次引导进Windows系统分区。初始化安装系统`准备就绪`完成后会自动重启。首次进入系统桌面后会自动执行驱动安装脚本，请耐心等待安装完成并自动重启。

### Windows（可选）
在工作机以**管理员身份**打开 PowerShell / CMD（假设工作机上 `boot.wim` 位于 `D:\PE\boot.wim`，挂载目录为 `D:\PE\mount`）：

```bat
mkdir D:\PE\mount
dism /Mount-Wim /WimFile:D:\PE\boot.wim /index:1 /MountDir:D:\PE\mount
```

确认 `Platform\WinPE\elish_ca.reg` 已生成后，执行以下复制操作：

1. 将 `Platform\WinPE\startnet.cmd` 和 `Platform\WinPE\auto_elish.cmd` 复制到 `D:\PE\mount\Windows\System32\`（覆盖原文件）。
2. 在 `D:\PE\mount\windows_oem_xiaomi_elish\` 下保留相对结构，复制根目录 `install-all.ps1`、`Platform\driver-order.txt` 和 `Platform` 中的 Drivers、Kona、QCDX、Scripts、WinPE（含 `fingerprint-vendor.txt`）。TrEE 包包含在 QCDX 内。

保存并卸载 `boot.wim`：

```bat
dism /Unmount-Wim /MountDir:D:\PE\mount /Commit
```

#### 2. 平板端分区并部署 Windows 11 镜像

1. **分区建议**：ESP 分区建议分配 **2GB**（最小 **1GB**），Windows 系统分区建议 **40GB+**。
2. 先在原有 PE 或系统下使用 Dism++ / `dism /Apply-Image` 将 Windows 11 ARM64 `install.wim` 释放到平板 Windows 分区。
3. 使用上面改造好的 `boot.wim` 启动平板进入 WinPE。

### PE 自动注入与首次开机流程

1. `startnet.cmd` 启动 `auto_elish.cmd`，全程无交互。指纹厂商无法在 PE 里探测（传感器位于 QTEE 之后，此时也没有触摸驱动可交互），因此由安装介质携带：读取 `Platform\WinPE\fingerprint-vendor.txt`（默认 `Goodix`，FPC1540 批次改为 `Fpc`，仅暂存则改为 `Skip`；取值、优先级、格式与更换方法见 [WinPE 说明](Platform/WinPE/README.md#2-指纹厂商配置platformwinpefingerprint-vendortxt)），也可用 `auto_elish.cmd Goodix|Fpc|Skip` 显式覆盖。PE 加载 `Storage` 组的 `qcscm`，让 Windows 收件箱驱动 `storufs` 发现 UFS。等待后仍未找到 Windows 分区时，PE 按清单加载 `Platform` 组再扫描。
2. 找到目标分区后，PE 导入测试签名根证书（目标系统的 `elish_ca.reg` 与 WinPE 自身的 `elish_ca_pe.reg`，并辅以 `certutil -addstore`）。DISM 离线注入时按运行中 WinPE 的信任状态记录离线包的签名评分；若测试证书在 WinPE 内仍未生效，包会被记为 Unsigned，首次启动时 QCDX 会输给收件箱 `display.inf`、磁吸键盘会输给 `input.inf`，因此首次启动脚本还会做在线重导修复（见下条）。随后用 DISM 把 `driver-order.txt` 中**全部阶段**（`Storage`、`Platform`、`Early`、`Native`、`Offline`——含 GPU、NPU、HVX、相机、GPS、手电筒、指纹）的驱动包与固件离线注入目标 Windows 分区的 DriverStore，并把 `Platform\WinPE\state\startup.state`、`compute.state`（均为 4 字节小端 DWORD 2，详见 [WinPE 说明](Platform/WinPE/README.md#3-cdsp-状态种子platformwinpestate)）写入目标 `Windows\System32\drivers\elish-npu\` 作为 CDSP 武装状态；随后检查 GPT Guard 与 UEFI 启动修复，在目标系统写入一次性首次登录项 `RunOnce\ElishAutoInstallDrivers`（命令使用展开后的字面盘符路径，不能含 `%SystemRoot%` 等变量），自动重启，无需任何按键。PE 日志全部写到目标系统盘的 `windows_oem_xiaomi_elish` 目录（`elish-winpe.log`、`elish_install.log`、`elish_dism.log`），不写入系统盘根目录。
3. Windows 首次登录由 RunOnce 在**前台**最大化窗口执行一次 `install-all.ps1 -FirstBoot -FingerprintVendor <Goodix/Fpc/Skip> -AutoRebootSeconds 30`：首次登录桌面上会出现 PowerShell 安装窗口并显示中文进度提示，脚本结束前在窗口内显示 30 秒重启倒计时（强制重启后窗口关闭），让用户知道驱动仍在安装、不要操作；完整输出经 `Start-Transcript` 追加到 `C:\windows_oem_xiaomi_elish\elish_firstboot.log`。若 RunOnce 进程未提权（`unattend.xml` 让内置 Administrator 走审批模式），脚本会再打开一个最大化的提权窗口继续。脚本先清除残留的 Run/RunOnce 登记，把早于签名证书生效期的系统时钟校正到有效区间并再次确认 testsigning，再核对离线注入的包已进入 DriverStore（用 `Get-WindowsDriver -Online` 找到预置的 `elish-keyboard.inf`、`qcdx8280.inf`，删除未占用副本并在线重新导入 `/install`，以取得 Authenticode 签名评分并赢得 PnP 驱动排名；键盘过滤驱动已在运行时直接跳过），只完成无法离线实现的运行时步骤（GPS/手电筒/相机/指纹根设备节点、`elish-otg`/`elish-rtc` 服务、相机路由、QCDX/CDSP 注册表核对、NPU 状态令牌补齐与 `PortableOperatingSystem` 修正、指纹排队）。结束时只自动重启一次让指纹等延迟绑定项生效，不重建续跑项、不会循环重启；重复运行是幂等的。失败时窗口保留红色错误并提示按 Enter 关闭、**不安排**自动重启。`Skip` 只暂存指纹包。日志位于 `C:\windows_oem_xiaomi_elish\`（首次启动 `elish_firstboot.log` 与上文 PE 日志），失败详情另见 `%ProgramData%\Elish-Install\errors.log`。可用 `shutdown.exe /a` 取消重启倒计时。

装机镜像与排错见 [WinPE](Platform/WinPE/README.md)。

---

## 版权与致谢

- [scx110a/xiaomi-elish-driver-pack](https://github.com/scx110a/xiaomi-elish-driver-pack) 提供部分驱动适配思路
- [nishant713/woa-pipa-v2](https://github.com/nishant713/woa-pipa-v2) 提供PEP驱动上游源码
- [JopangJovan/windows_oem_xiaomi_umi](https://github.com/JopangJovan/windows_oem_xiaomi_umi) 提供GPU适配思路
- [Project-Aloha](https://github.com/Project-Aloha) 提供高通通用驱动等

- 本仓库自研 WDK 驱动源码遵循对应开源协议发布；
- `Platform\Drivers\`、`Platform\Kona\`、`Platform\QCDX\` 和 `Sources\` 中的原厂固件与预编译驱动版权均归 **Qualcomm Technologies, Inc.**、**Cirrus Logic, Inc.**、**Novatek Microelectronics Corp.**、**Goodix**、**Fingerprint Cards** 与 **Xiaomi Corporation** 等各自上游厂商所有。
