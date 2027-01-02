# elish 的 QCDX、视频与机器学习

## 实机边界

本次设备为小米平板 5 Pro Wi-Fi，CSOT 双 DSI 面板，1600×2560、120 Hz。BOE 版本未实测。对应原厂资料为 `Panel_K81_42_02_0a_dualdsi_cphy_lcd_vid.xml.raw` 与 `Panel_K81_35_02_0b_dualdsi_cphy_lcd_vid.xml.raw`。配套 `Mu-elish.img` UEFI 提供 `ACPI\QCOM253A` 和 `ACPI\QCOM2576`。

| 功能 | 已验证范围 | 限制 |
|---|---|---|
| QCDX 5646 | Adreno 650，ARM64 与 x86 D3D11 回读通过，x86 D3D12 连续 8 帧无误。实机日志记录了 305 至 670 MHz 的档位切换。 | 当前系统无法运行 ARM32 测试程序。未强制触发 TDR，长期待机和 BOE 面板仍待验证。 |
| 集成 Venus | D3D11VA 已验证 H.264 640×360、1728×1080 和 3840×2160，NV12 与软件参考逐帧一致。 | 高通 H.264、HEVC 自动枚举、激活、原生和 FFmpeg 硬编均通过重启复验。详见[验收记录](#集成视频验收)。长时间播放、休眠恢复及 BOE 待验证。 |
| 样片 | `1k.mp4` 为 H.264 1728×1080，`2k.mp4` 为 AV1 2304×1440，`4k.mp4` 为 H.264 3840×2160。 | AV1 没有硬解入口。HEVC Main 和 VP9 Profile 0 有解码入口，验收范围以实际测试为准。 |
| Hexagon 698 CDSP | 原生 `ACPI\QCOM2560`。FastRPC 1、4、6 档与 Windows ML 三轮 HVX 矩阵乘法，每轮 8192 项均正确。 | 独立 WDDM 计算子设备 `ELISHCDSP\HVX698`，支持 D3D12 Generic 和 DirectML。详见 [NPU 文档](../elish-npu/README.md)。 |

## 构建

在项目根目录运行 Windows PowerShell。需要 VS ARM64 工具链、MSBuild、Windows 11 SDK/WDK、Python 3.11 或更新版本与 pefile、Clang/LLD（含 ARM64X）、llvm-objcopy、llvm-mingw 和本机测试签名证书。QCDX 与依赖的源码、INF、固件和预编译输入都在本项目中，无需下载参考项目或准备 `others` 目录。具体位置和来源见 [本地构建输入](../elish-soc/README.md)。旧 GPU、PEP、Venus 留在 `others/old`。

```powershell
.\build-all.ps1 -Qcdx
# 可选的保守频率构建
.\build-all.ps1 -Qcdx -GpuMHz 587
```

默认 670 MHz。运行包位于 `Platform/QCDX`，包括 GPU、平台依赖、NPU、HVX 和 TrEE，不包含额外的文件哈希清单。TrEE 和验证脚本分别位于 `Platform/QCDX/TrEE` 和 `Platform/Scripts`。图形和 NPU 诊断工具保存在各自的 `tools/bin`，测试时保留这些相对路径。构建过程中只在三个模块的 `out` 下暂存，正常退出和异常退出均清理本次中间文件。

已有随包签名证书时，执行 `.\build-all.ps1 -HvxOnly` 可单独构建 HVX 试验包。可用 `-HvxOutput` 指定新目录，默认输出到 `Sources/elish-npu/tools/HVX`。此命令不会替换正式 QCDX 包。增量显示、PEP、NPU 构建与 TrEE 单独构建直接复制保留的包目录；签名者从 Platform/Drivers/ElishTestDriverCert.cer 读取，不生成或校验额外的包清单。

## 安装和验证

平板以管理员权限执行。GPU 用户态变更时，安装器调用 DiInstallDriverW 将完整包排入重启更新队列，避免在线重启显示设备。仅 KMD 变更时，校验 DriverStore 后切换下次启动路径。PEP 单独试启动。多个驱动没有跨服务事务。旧 DriverStore 与 %ProgramData%\Elish-QCDX 中的备份应保留。

```powershell
.\install-all.ps1 -Qcdx Check
.\install-all.ps1 -Qcdx Status
.\install-all.ps1 -Qcdx Update
```

- 从旧栈迁移时先保存基线并停用旧服务，重启后重复 `Update`。已正常工作的 PEP、GPIO 和 I²C 保持原绑定。需要单独更新时，`Power`、`Bus`、`Providers` 分别处理 PEP、GPIO/I²C、缓存/PIL/SMMU。变更均在重启后复查。
- 前摄 OV8856 与后摄 OV13B10 共用 PEP 的 L1C、MMCX，分别使用 MCLK3 和 MCLK0。Hi556 副摄还需要 MCLK1、L2C 和电池驱动提供的 PM8008 L3。已有正式 QCDX 包时，可用 `build-all.ps1 -Qcdx -PowerOnly` 单独重建 PEP。后摄还需通过 `-OnlyCamera -CameraBattery` 更新电池的 PM8008 白名单。旧音频和传感器驱动可能在 AMC0 留下 `WAIT=3`，已有绑定时先用 `-CameraDsp` 更新这两个客户端。`-Qcdx TrialPower` 只试启动一次 PEP，确认恢复路径并分别通过 `-ChipId`、`-Rear -ChipId`、`-Depth -ChipId` 后用 `-Qcdx Power` 保留该版本。详见[相机供电与验证](../elish-camera/README.md)。
- 缺少依赖时先暂存并重启，检查 `Status`。单独暂存不能保证 Windows 改绑现有设备。只有依赖均为错误码 0 且旧驱动已退出时才继续 GPU 阶段。首次绑定后检查 `Status`，已有绑定可用 `Switch` 单独切换 KMD。
- `Rollback` 根据 `display-before.json` 恢复显示服务设置。它保留平台依赖。
- QCDX 在 DriverEntry 写入 ElishFailedStarts。正常关机或启动 90 秒后显示锁存及 SMMU 检查通过时清零。连续两次启动未清零，下次跳过一次 QCDX 启动并重置计数。保留 BasicDisplay。若启动保护无法写入或平台发生卡死，仍可能需要离线恢复。

```powershell
.\install-all.ps1 -Qcdx Test
.\install-all.ps1 -Qcdx TestNpu
.\install-all.ps1 -Qcdx DirectML
```

## 集成视频验收

本轮硬编与重启结果见[硬件编码器最终验收](#硬件编码器最终验收)。若应用找不到高通编码器，先查看[系统模式与修复方法](#windows-硬件编码器枚举)。

### 初始视频引擎验证

| 检查项 | 两轮重启后的实测结果 |
| --- | --- |
| 启动与绑定 | QCDX、qcPILC、QcTrEE 和两个子设备问题码均为 0。`ElishFailedStarts=0`，`ElishAutoStart=1`。HFI 收到 `20001`，`Qualcomm StartDevice -> 00000000`。 |
| 平台与图形 | TrEE 的 RPMB、TzApps、PassThrough、MemSharing 均通过。86 个文件通过校验。ARM64 和 x86 图形测试通过，未检测到显示重置。 |
| H.264 硬解 | 640×360 取 48 帧，1728×1080 和 3840×2160 各取 60 帧。D3D11VA 回读的 NV12 逐帧摘要和时间戳均与软件解码一致。 |
| 高通 H.264 硬编 | 输入和输出均为 48 帧，码流 661280 字节。新增 HFI 会话 `10007 session=… 1 2 0`，平均 PSNR 55.828643 dB。 |
| 高通 HEVC 硬编 | 输入和输出均为 48 帧，码流 788982 字节。新增 HFI 会话 `10007 session=… 1 2000 0`，平均 PSNR 55.922343 dB。 |
| 编码回读 | 两种编码均使用 640×360、NV12、24 帧/秒、目标 4 Mbit/s。ffprobe 核对格式、尺寸和帧数。对同一有损码流，D3D11VA 与软件解码的 48 帧一致。PSNR 比较的是解码画面与编码前的输入。 |

### 硬件编码器最终验收

`MFTEnumEx` 硬件列表均包含 `QCOM Hardware Encoder - H264` 和 `QCOM Hardware Encoder - HEVC`，启用排序过滤后结果相同。两个原生编码器均通过 `IMFActivate::ActivateObject` 创建并实际处理输入。

 640×360、NV12、24 帧/秒、目标 4 Mbit/s 结果。每条路径从调用前的日志偏移开始匹配新 HFI `10007` 请求，会话编号只在本次启动内有效。

| 路径 | 实际编码帧数 | HFI 会话和参数 | 输出 |
| --- | --- | --- | --- |
| 原生 H.264 | 48/48 | `session=1 1 2 0` | 661280 字节，PSNR 55.828643 dB |
| FFmpeg `h264_mf -hw_encoding 1` | 48/48 | `session=3 1 2 0` | 48 个视频包，710544 字节 |
| 原生 HEVC | 48/48 | `session=4 1 2000 0` | 788982 字节，PSNR 55.922343 dB |
| FFmpeg `hevc_mf -hw_encoding 1` | 48/48 | `session=6 1 2000 0` | 48 个视频包，788982 字节 |

FFmpeg `N-106914-g30e2bb0f64-20220512` 的详细日志分别记录了上述两个高通编码器名称，表内统计视频包的总字节数，不含 MP4 封装。ffprobe 核对了四份输出的编码格式、尺寸和帧数。四份输出经 D3D11VA 解码后，NV12 逐帧摘要和时间戳均与软件解码一致。两轮启动保护检查后 `ElishFailedStarts=0`、`ElishAutoStart=1`，32 次图形回读通过，未检测到显示重置。此轮验收未覆盖 4K 硬编、长时间运行或其他应用。

### Windows 硬件编码器枚举

这台平板的 Windows 11 ARM64 26300.9550 从内置 UFS 启动，系统却将自己标为 Windows To Go。此时应用调用 `MFTEnumEx` 成功，但硬件编码器数量为 0。直接使用 CLSID 可以编码，说明两种调用路径需要分开验收。

在本机 `mfplat.dll` 的 `EnumSoftwareMFTsBase` 中，Windows 先读取注册标志，检查输入和输出类型，再读取属性。`IsWindowsToGo` 返回真时，普通枚举会在创建 `IMFActivate` 前跳过带硬件标志或非零 `MFT_CODEC_MERIT_Attribute` 的注册项。高通两个编码器的 `MFTFlags` 均为 4，merit 均为 7。此次空列表产生在这个阶段，尚未进入设备激活和 HFI 初始化。

- 对照试验使用独立临时 CLSID，调用 `MFTRegister` 注册硬件编码器，输入为 NV12，输出分别为 H.264 和 HEVC。`MFTGetInfo` 正确读回类型和 6 项属性。标记为 1 时，每种格式的硬件列表均为空。改为 0 后，每种格式都出现原厂和对照两项。对照项只测枚举，使用 `MFTUnregister` 清除后再用原厂项编码。
- Adreno 650 对应 `ACPI\QCOM253A\0`。DXGI VendorId 为 `0x4D4F4351`，DeviceId 为 `0x41333532`。此版 MF 接受高通的 `VEN_QCOM`。指定该适配器当前 LUID 调用 `MFTEnum2` 也能找到两个编码器。LUID 随启动变化，不写入 INF。DXGI `CheckInterfaceSupport` 返回的接口版本是 `30.0.4369.8700`，与项目生成的 PnP 包版本分开记录。
- `qcdx8280.inf` 在原生、WowAA32Node、Wow6432Node 三个视图下分别注册 COM 与 MFT，保留高通属性。`Sources/elish-soc/package.py` 在签名前校验各安装节的 AddReg 引用、CLSID、DLL、硬件标志、编码器类别、媒体类型及属性摘要。未在显示设备键下重复注册。

`install-all.ps1 -Qcdx Switch` 和 `Update` 在提交 GPU 包后检查 `HKLM\SYSTEM\CurrentControlSet\Control\PortableOperatingSystem`。仅当原值是 DWORD 1、机型为 Xiaomi elish、存在 QCOM253A 且 Windows 所在 UFS 同时为启动盘和系统盘时，才保存原值并改为 0。该设置影响整个 Windows 系统。只暂存或直接安装 INF 不执行此修正。已装好 QCDX 的平板可在管理员 PowerShell 中单独运行 `.\install-all.ps1 -Qcdx RepairMft`，随后重新打开媒体应用。`-Qcdx Status` 显示当前标记。

### 在平板上复验

在包根目录以管理员身份运行 Windows PowerShell 5.1。保留 `Sources\elish-qcdx\tools\bin\encode.exe` 及同级脚本目录。将示例中的 FFmpeg、ffprobe 和输入文件路径换成本机路径。每次使用新的结果目录。

```powershell
.\install-all.ps1 -Qcdx TestTrEE
.\install-all.ps1 -Qcdx Test
$tool = '.\Sources\elish-qcdx\tools\Test-IntegratedVideo.ps1'
$ff = @{ Ffmpeg = 'C:\ElishPort\ffmpeg.exe'; Ffprobe = 'C:\ElishPort\ffprobe.exe' }
$run = Get-Date -Format 'yyyyMMdd-HHmmss'
& $tool @ff -Video C:\ElishPort\h264.mp4 -Frames 48 -RequireFfmpegMft -Results ".\video-$run"
foreach ($name in '1k','4k') {
    & $tool @ff -Video "$HOME\Desktop\$name.mp4" -Frames 60 -Results ".\video-$run-$name"
}
```

`-Encode` 会分别记录枚举结果和高通编码结果。检查结果目录中的 `h264.txt`、`hevc.txt`、`*-hfi.log`、`*-quality.log` 和 `*.md5`。HFI 日志只采集本次编码在 `%SystemRoot%\Temp\elish-qcdx.log` 追加的内容。上面的 `-RequireFfmpegMft` 要求原生程序使用 `MFTEnumEx` 返回的 `IMFActivate::ActivateObject` 创建编码器，并同时测试 FFmpeg 的 `h264_mf` 和 `hevc_mf`（`-hw_encoding 1`），脚本检查两种编码的枚举、独立 HFI 会话和输出码流，最后合并报告枚举与 FFmpeg 失败项。
