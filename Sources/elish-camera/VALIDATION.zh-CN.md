# elish-camera 三摄硬件与验证记录

[返回驱动说明](README.md)

## 依赖核查

| 驱动 | 实际职责 |
|---|---|
| elish-batt | 作为 I²C15 总线所有者，在原队列中串行访问 PM8008。共享内核协议 `elish_camera_power.h` 存放相机目录。|
| elish-audio | ADSP 只清除自己已完成且地址匹配的 AMC0 命令等待位 |
| elish-sensors | SLPI 同样清除本客户端遗留的 WAIT，避免下一次 L1C 投票被拒绝 |
| elish-soc / qcpep | 独占共享电源票、MMCX、CAMCC，按模块选择 CCI1/MCLK3、CCI0/MCLK0 或 CCI0/MCLK1，逆序释放 |
| qcsmmu0 | 同一 IFE1 WM23 到 CB21 的转换及释放 |

## 后置主摄 OV13B10

依据 elish Linux 7.3.0 的 `sm8250-xiaomi-elish-common.dtsi`、`camcc-sm8250.c` 和 `drivers/media/i2c/ov13b10.c`，后摄使用 CCI0 master 0、七位地址 0x10、GPIO 93 复位、GPIO 94 输出 MCLK0 19.2 MHz、GPIO 101/102 传输 CCI。PM8008 L7、L2 分别提供 AVDD 和 DVDD，L1C 提供共享 DOVDD。读回 0x560D42 后配置四通道 560 MHz D-PHY 和 2104×1560 RAW10，VTS 3196，曝光以整行为单位。

Windows 使用 CSIPHY1 → CSID1 → IFE1 RDI0 → WM23。Linux 示例使用 CSID0 和 VFE0 RDI1，本项目利用已验证的 IFE1 映射，避免再增加 SMMU 路由。四通道使用 IFE1 350 MHz，XO 下曾观察到 RDI 溢出和字节计数为零。后摄每次冷启动先关闭 WM23 验证一帧，要求包头 `0x002B0A46`、有效数据 4,102,800 字节、帧首尾齐全且无 ECC、CRC 和溢出，再启用受控 DMA。2640 字节行距，帧体 4,118,400 字节，另有 64 字节帧头。检查 1022 页映射、每行最后 6 字节的部分哨兵和 64 KiB 保护区。

后摄保留原始 GRBG 数据。AVStream 解包时取奇数列开始的 2076×1558 区域，补偿前摄处理链的水平和垂直反转，将 Bayer 排列对齐到 BGGR。三个设备共享固定点 ISP、自动曝光和白平衡算法，分别保留会话状态。主摄使用 OV13B10 独立色彩矩阵和曲线，并应用本机白场校正。

Android elish 的 dtbo-05 和 Linux 驱动包的联合 DTB 均指明马达供电为 PM8008 L4 2800 mV。CN3927V 使用 CCI0 master 0 地址 0x0C。首次预览测光后按图像对比度粗扫和细扫，关闭时分步归位。马达不可用时保留固定焦点。单次 RAW 诊断不启动马达。持续追焦在帧间调整马达，手动命令取消正在进行的搜索。


## 后置副摄 Hi556

CCI0 master 1 的七位地址为 `0x20`，芯片 ID 为 `0x0556`。GPIO 26 复位，MCLK1 为 19.2 MHz，L2C 提供 1.2 V，PM8008 L3 提供 2.8 V。两条 D-PHY 数据通道连接 CSIPHY0，链路频率为 437 MHz。`hi556_mode.h` 保留 Linux Hi556 公共初始化、两种模式表和启动曝光。两种模式都读回尺寸与合并模式，并在打开 WM23 前校验 CSI-2 包头、有效字节数、帧首尾、ECC 和 CRC。

| 用途 | RAW10 | 每行有效字节 / 行距 | 帧体字节数 | 长包头 |
|---|---|---|---|---|
| 单帧诊断、白场标定 | 2592×1944 | 3240 / 3248 | 6,314,112 | `0x002B0CA8` |
| AVStream 预览、拍照和录像 | 1296×972 | 1620 / 1632 | 1,586,304 | `0x002B0654` |

预览以 2×2 合并模式读出，解包时保留 1292×970 的有效区域，校正 Bayer 相位和方向后输出 1280×960。单帧文件另含 64 字节帧头。内核预览使用独立请求码，必须成对更新硬件桥与 AVStream。副摄独立输出彩色图像，无法由此直接得到物距或深度图。

## 后摄标定

`tools/calibrate-rear.py` 读取同一目录下的 `whiteR*.raw10` 和 `whiteD*.raw10`，每组最后一帧留作验证。白场需均匀照明、无反光并覆盖全画面。用 `--output` 指定候选头文件，比较留出帧后再替换 `avstream/ElishRearCalibration.h` 并重建。此前本机白场的绿色通道变异系数在主摄由 32.69% 降至 4.70%，副摄由 34.79% 降至 9.16%。这组结果来自全分辨率 RAW 白场。副摄预览沿用归一化网格，尚未单独测量合并模式的白场残差。Hi556 使用独立白平衡增益、单位色彩矩阵及后摄曲线。两路都还缺少多光源色卡验证。

## elish 相机采集和图像处理

硬件后端 `elish-camera` 管理 SM8250 的传感器、时钟、GPIO、CSI 接收和 RAW 帧。前端 `elish-camera-avstream` 通过控制接口取帧，用定点 CPUISP4 将 Bayer 数据转换成应用可用的图像格式。两个驱动包由同一工程目录维护，前置 OV8856 的寄存器序列保存在 `elish_ov8856_stock.h`。

## 前置 OV8856 硬件配置

- OV8856 的 CCI 七位地址为 0x10，连接到 CCI1 的 master 1。
- MCLK3 为 19.2 MHz，复位引脚为低电平有效的 GPIO 109。
- 传感器接入 CSIPHY4，使用两条 CSI-2 D-PHY 数据通道。设备树列出 720 MHz 和 360 MHz 两种链路频率。
- DOVDD 来自 PM8150L 的 L1C 1.8 V，与后置传感器共用。Linux 设备树将 PM8150 S4A 列为 L1C 的上游电源。前置 AVDD 和 DVDD 由 PM8008 提供。

以上配置来自 elish Linux 设备树。Windows 已分别通过 CSIPHY4 → CSID2 和 Android 前摄使用的 CSIPHY4 → CSID1 路径验证接收。Windows 正式采集路径使用 CSID1 → VFE1 RDI0 → WM23。VFE Lite0 仅保留对照诊断。

## 前摄实现和验证顺序

驱动只在应用启动预览或显式诊断时申请资源。设备启动和读取内存日志均不启动传感器。`elish-camera` 仅打开 `\Device\ElishOv8856PepV1`。

1. PEP 持有平台资源锁，先通过 SPMI Observer 核实 S4A 和 BOB。S4A 同时给 UFS 供电，相机不写入 S4A、BOB。S4A 的寄存器位于 SID 1 的 0x1D00，S8C 位于 SID 5 的 0x2900。
2. PEP 检查 S8C、L1C，保留已启用且没有 Windows 投票记录的资源。需要申请时走现有 RPMh 电源管理路径，并复核实际状态。S8C 可保留固件的 1350 mV，新申请按 8 mV 步进取 1352 mV。L1C 要求 1800 mV。
3. PEP 申请 MMCX，配置 GCC、TITAN_TOP、CAMCC、CCI1 和 MCLK3。时钟日志记录配置值，未用仪器测量波形。操作完成或失败时按逆序恢复本次变动，回滚失败时禁止重复申请。
4. 相机再次核实 L1C，借助 `elishbatt` 的 I²C15 接口控制 PM8008，再释放 GPIO 109 复位并通过 CCI1 读取 0x300A 至 0x300C。`-ChipId` 只接受 0x00885A，并检查电源释放结果。
5. 用 `-ModeProbe` 写入 elish 前摄的 195 条初始化、31 条 1632×1224 模式和 7 条 30 fps 参数，检查窗口、时序、MIPI 配置和启停回读。该探测不接收帧。
6. 用 `-ClocksIfe1` 检查 Android 前摄路径的电源域、时钟和复位，用 `-RxIfe1` 让 CSIPHY4／CSID1 接收 CSI-2。检查 RAW10 数据类型、长包字节数、帧首尾、整帧计数以及 ECC、CRC。用 `-CaptureClocksIfe1` 可单独验证 VFE1 的采集时钟。这些诊断全程关闭写入单元。旧的 `-Clocks` 和 `-RxProbe` 保留用于 VFE Lite0／CSID2 对照。
7. 在设备上执行 `.\install-all.ps1 -OnlyCamera` 时会配置 `AndroidIfe1`。`-InspectStreams` 只读硬件表，`-MapProbe` 通过 qcsmmu0 验证 CB21 映射及释放。两项都不会启动传感器或 DMA。注册表的规则需在重启后从硬件表确认。
8. 关闭相机应用，再用 `-Frames 1 -Ife1 -RawPath elish-ov8856.raw10` 走 VFE1 RDI0／WM23。省略 `-Ife1` 会选择旧的 VFE Lite0 诊断路径，当前路由下会拒绝写入。应用预览独占同一个后端，开着预览时诊断脚本可能收到共享冲突。

## 前摄 Windows 应用接口

`ROOT\ELISH_CAMERA` 由 `elish-camera` 管理硬件。`ROOT\ELISH_CAMERA_AVSTREAM` 由 `elish-camera-avstream` 注册到 Camera 类，设备名称为 Xiaomi Pad 5 Pro Front Camera，位置属性为 Front。两者使用独立的服务和驱动包。前端使用 elish 控制接口、OV8856 调校表和独立的 KS 过滤器 GUID。

AVStream 工作项以内核请求按需取帧，检查 64 字节帧头、版本、尺寸、行距、有效长度和时间戳。每行解包 2040 字节 MIPI RAW10，跳过 8 字节行填充，保留 1632×1224 BGGR。前端处理黑电平、镜头阴影、白平衡、色彩、降噪和缩放。RGB 使用正高度 DIB，结合横向反转补偿传感器安装方向。输出 1280×960 NV12、RGB32 或 RGB24，目标 15 帧/秒。只交付新采集并转换完成的画面。打开和关闭时更新会话编号，RGB 缓冲区复制期间禁止交换。

预览期间复用 PEP、PM8008、MCLK3、CCI、接收器和映射。首帧读 ID 并验证寄存器，后续请求检查 CSID1 RDI0 已在帧边界停止、WM23 空闲、页表基址和路由有效，再重新填入哨兵并启用一次写入。完成后向 `0x308` 写入停止指令，核对 `0x350` 位 0，关闭 WM23 并检查总线、复位和保护区。若收不到停止确认，退回传感器停流和完整关停流程。WM 复位无法确认时隔离本次映射并禁止再次采集，需重启。关闭最后一个引脚后约 100 毫秒释放后端，后端另设 1.5 秒空闲超时，并在文件清理、退出 D0 时收回资源。

elish 前摄预览自动曝光根据画面均值和高光比例调整。仅在完整帧校验通过且 RDI0 已停下时更新 OV8856 曝光和增益。初始 1230 行、增益 256，范围分别为 300～1800 行和 128～1984，128 表示一倍。单帧诊断保留原始预览寄存器值。

## 构建、试启动和回退

在开发机项目根目录执行以下命令。仅改相机时用 `-Only elish-camera`。首次构建 QCDX 用 `-Qcdx`，已有正式版 QCDX 且只更新 PEP 时可用 `-Qcdx -PowerOnly`，保留清单中其余组件。

```powershell
.\build-all.ps1 -Only elish-camera,elish-batt,elish-audio,elish-sensors
.\build-all.ps1 -Qcdx
```

将 `install-all.ps1`、`Platform\Drivers` 下的 `elish-batt`、`elish-audio`、`elish-sensors`、`elish-camera` 和 `ElishTestDriverCert.cer`、完整的 `Platform\QCDX` 和测试脚本复制到平板，保留目录结构。在已绑定设备的平板上以管理员身份执行下列命令，然后重启。已选用同一版本 PEP 时跳过 `TrialPower`。已有修正过的 DSP 驱动时跳过 `-CameraDsp`，已更新电池时省略 `-CameraBattery`。安装过程保留旧包，只暂存、校验并更新下次启动的服务映像。

```powershell
.\install-all.ps1 -CameraDsp
.\install-all.ps1 -OnlyCamera -CameraBattery
.\install-all.ps1 -Qcdx TrialPower
```

`TrialPower` 仅选择试用版 PEP。驱动进入 `DriverEntry` 后尝试将下次启动的映像恢复至之前的包。该机制无法保证在驱动入口执行前、注册表写入失败或变更尚未落盘时自动恢复。重启到桌面后确认 `ImagePath` 与安装时记录的原路径相符，`ElishPowerTrialPrevious` 已消失，再刷新注册表。两项都通过后才运行 ID 探测。

```powershell
$key = 'HKLM:\SYSTEM\CurrentControlSet\Services\qcpep_8480'
Get-ItemProperty $key | Format-List ImagePath,ElishPowerTrialPrevious
(Get-Item $key).Flush()
.\Sources\elish-camera\tools\test-camera.ps1 -ChipId
.\Sources\elish-camera\tools\test-camera.ps1 -Rear -ChipId
.\Sources\elish-camera\tools\test-camera.ps1 -Depth -ChipId
```

探测失败时核对最新一条 `OV8856 PEP acquire`。阶段 1 至 8 依次表示平台服务、S4A、BOB、S8C、L1C、MMCX、CAMCC 及就绪。`transport` 表示请求传输结果，`status` 表示实际操作结果，`cleanup` 表示回滚结果。无参数运行脚本只返回内存日志。预览诊断保存在 16 KiB 内存日志中，重启前按需导出。

试启动通过后，用同一包执行 `.\install-all.ps1 -Qcdx Power` 并重启，再运行 `-ChipId`。只执行 `TrialPower` 时，下次启动将恢复旧版。`-CameraDsp` 仅更新已绑定的 ElishAudio 与 ElishSensors，不改启动类型和固件。脚本将原映像路径写入 `C:\ProgramData\Elish-Camera\dsp-<时间戳>.json`。回退时核对服务和当前路径，再恢复对应的 `Old` 值并重启。

`.\install-all.ps1 -CameraSmmu Status` 只读取路由。已绑定 qcsmmu0 时，`-OnlyCamera` 会配置 AndroidIfe1。单独恢复该路由可执行 `.\install-all.ps1 -CameraSmmu Stage -CameraProfile AndroidIfe1` 后重启。其他配置仅供链路诊断。维护命令均单独运行。

电池驱动回退用 `.\install-all.ps1 -CameraRollback Battery`。已更新过的前后端分别执行 `.\install-all.ps1 -CameraRollback AvStream` 和 `.\install-all.ps1 -CameraRollback Backend` 后重启。两个映像路径分别保存在 ProgramData 下 Elish-Camera 目录的 previous-avstream.json 与 previous-image.json。首次安装没有上一版映像。仅在停用相机时执行 `.\install-all.ps1 -CameraSmmu Rollback` 并重启，恢复只包含 Venus 的路由。PEP 的备份位于 `C:\ProgramData\Elish-QCDX\<时间戳>\qcpep_8480.json`。`-Qcdx Rollback` 只处理显示配置，不能用于还原 PEP。旧版 PEP 的通用 IOCTL 入口曾引发内核栈异常，不应在旧版上运行通用 PEP 诊断脚本。

### 复测方法

在平板管理员 Windows PowerShell 5.1 中运行。先关闭正在使用相机的应用，使用不存在的输出文件名。WinRT 测试只在明确指定输出文件时保存照片和无声视频。

```powershell
Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like 'ROOT\ELISH_CAMERA*' }
.\install-all.ps1 -CameraSmmu Status
.\Sources\elish-camera\tools\test-camera.ps1 -ChipId
.\Sources\elish-camera\tools\test-camera.ps1 -Rear -ChipId
.\Sources\elish-camera\tools\test-camera.ps1 -RxIfe1
.\Sources\elish-camera\tools\test-camera.ps1 -MapProbe
.\Sources\elish-camera\tools\test-camera.ps1 -InspectStreams | Out-File -Encoding utf8 streams.txt
.\Sources\elish-camera\tools\test-camera.ps1 -Frames 1 -Ife1 -RawPath .\front.raw10
.\Sources\elish-camera\tools\test-camera-winrt.ps1 -Photo .\front.jpg -VideoSeconds 5 -Video .\front.mp4
```

后置主摄按以下顺序复测。首次打开会测光和自动扫焦，等待时间比前摄长。RAW 诊断需单独执行，关闭预览后再操作。RAW 文件请使用新文件名。

```powershell
.\Sources\elish-camera\tools\test-camera.ps1 -Rear -ChipId
.\Sources\elish-camera\tools\test-camera.ps1 -Rear -ModeProbe
.\Sources\elish-camera\tools\test-camera.ps1 -Rear -RxIfe1
.\Sources\elish-camera\tools\test-camera.ps1 -Rear -Frames 1 -RawPath .\rear.raw10
.\Sources\elish-camera\tools\test-camera-winrt.ps1 -Rear -Photo .\rear.jpg -VideoSeconds 5 -Video .\rear.mp4
```

副摄按以下顺序复测。`-ModeProbe` 和 `-RxIfe1` 验证全分辨率模式，WinRT 测试走合并读出。

```powershell
.\Sources\elish-camera\tools\test-camera.ps1 -Depth -ChipId
.\Sources\elish-camera\tools\test-camera.ps1 -Depth -ModeProbe
.\Sources\elish-camera\tools\test-camera.ps1 -Depth -RxIfe1
.\Sources\elish-camera\tools\test-camera.ps1 -Depth -Frames 1 -RawPath .\hi556.raw10
.\Sources\elish-camera\tools\test-camera-winrt.ps1 -Depth -VideoSeconds 5
```

在开发机项目根目录下可离线验证。PNG 预览需要 NumPy 和 Pillow，原始数据检查只依赖 Python 标准库。

```powershell
python .\Sources\elish-camera\tools\verify-smmu-routes.py streams.txt --require-profile AndroidIfe1
python .\Sources\elish-camera\tools\verify-raw10.py --self-test
python .\Sources\elish-camera\tools\verify-raw10.py --depth --self-test
python .\Sources\elish-camera\tools\verify-raw10.py --depth hi556.raw10
python .\Sources\elish-camera\tools\verify-raw10.py --rear --self-test
python .\Sources\elish-camera\tools\verify-raw10.py --rear rear.raw10 --bayer GRBG --png rear.png
python .\Sources\elish-camera\tools\verify-raw10.py front.raw10 --bayer BGGR --rotate180 --png front.png
```

用 Visual Studio ARM64 交叉编译开发者命令行，在项目根目录编译 Media Foundation 测试程序。将生成的 EXE 复制到平板后，使用 `.\test-avstream.exe 1000` 测 RGB32，使用 `.\test-avstream.exe 10 - rgb24` 测 RGB24。后摄分别用 `.\test-avstream.exe 1000 - rgb32 rear` 和 `.\test-avstream.exe 12 - rgb24 rear`。副摄用 `.\test-avstream.exe 150 - rgb32 depth` 或 `.\test-avstream.exe 180 - rgb24 depth`。测试只选择 elish 的相机符号链接，检查分辨率、长度、递增时间戳和相邻帧的亮度或绿色通道校验值。`fps` 按实际样本到达时间计算，排除首帧等待。

```bat
if not exist .port\cam-work mkdir .port\cam-work
set "TEMP=%CD%\.port\cam-work"
set "TMP=%TEMP%"
cl /O2 /MT /EHsc /D_CRT_SECURE_NO_WARNINGS /Fo.port\cam-work\test-avstream.obj /Fe.port\cam-work\test-avstream.exe Sources\elish-camera\tools\test-avstream.cpp mf.lib mfplat.lib mfreadwrite.lib mfuuid.lib ole32.lib
```

关闭预览后查看 `HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\ELISH_CAMERA_AVSTREAM\0000\Device Parameters` 中的 `ElishAv_*` 计数。后置主摄换成 `ELISH_CAMERA_REAR`，副摄换成 `ELISH_CAMERA_DEPTH`。`SensorFailures` 是取帧失败，`RawDroppedCount` 是待转换缓冲覆盖或发布超时，`RetiredSessionFrames` 是关闭或切换会话后主动丢弃的尾帧。拍照应用只取单帧时可能有其他帧已在采集或转换。`FrameDeliveredCount` 与 `SensorAccepted` 不必完全相同。
