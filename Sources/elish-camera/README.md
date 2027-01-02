# elish-camera — Xiaomi Pad 5 Pro Camera (Front + Rear + Auxiliary)

## 1. 概述
小米平板 5 Pro 配备 OV8856 前摄、OV13B10 后置主摄和 Hi556 后置副摄。本项目在 Windows 11 ARM64 上注册三个独立的 Camera 设备。三路均可通过 Media Foundation 和 WinRT 预览、拍照和录像，优先输出 1280×960 NV12，也可显式选择 RGB32 或 RGB24，目标帧率为 15 FPS。后置主摄支持持续追焦和应用手动调焦。

相机源码集中在本目录。`elish-camera` 管理供电、时钟、镜头、CSI 和 RAW10 采集，`avstream/` 下的 `elish-camera-avstream` 负责 CPU 图像处理和 Windows 相机接口。两套驱动由同一条命令构建，运行时无需访问 `others`。详细寄存器、依赖、试启动和回退步骤见[硬件与验证记录](VALIDATION.zh-CN.md)。

## 2. 硬件拓扑
- **硬件桥**使用 System 类根设备 `ROOT\ELISH_CAMERA`。三个相机共用 CSID1 → IFE1 RDI0 → WM23，经 qcsmmu0 的 CB21 映射帧缓冲区。
- **前摄**使用 OV8856、CCI1 master 1、MCLK3、双通道 CSIPHY4，读出 1632×1224 BGGR RAW10。Windows 设备为 `ROOT\ELISH_CAMERA_AVSTREAM`，位置为 Front。
- **后置主摄**使用 OV13B10、CCI0 master 0、MCLK0、四通道 CSIPHY1，读出 2104×1560 GRBG RAW10。CN3927V 驱动镜头。Windows 设备为 `ROOT\ELISH_CAMERA_REAR`，位置为 Back。
- **后置副摄**使用 Hi556、CCI0 master 1、MCLK1、双通道 CSIPHY0，预览读出 1296×972，单帧诊断保留 2592×1944。Windows 设备为 `ROOT\ELISH_CAMERA_DEPTH`，位置为 Back。
- **共享供电**由 PEP 管理 L1C、L2C、MMCX 和 CAMCC。`elish-batt` 通过 I²C15 串行访问 PM8008。前摄使用 L1/L5，主摄使用 L2/L7，马达使用 L4，副摄使用 L3。

## 3. 实现原理
1. **按需启动**。打开预览时申请平台资源，开启模组电源与 19.2 MHz 时钟，释放复位，核对芯片 ID 和模式寄存器。枚举设备和读取日志不会启动传感器。
2. **受控采集**。每次写入前检查地址映射和写入端状态。收帧时核对 CSI-2 包头、有效字节数、帧首尾及 ECC、CRC，完成后检查逐行哨兵和 64 KiB 保护区。无法确认写入端已停止时隔离映射，禁止继续采集。
3. **图像处理**。解包 RAW10，校正 Bayer 相位、方向、黑电平、镜头阴影、白平衡和色彩，再缩放到 1280×960。选择 NV12 时，驱动在 ISP 工作线程中将内部 RGB32 转为亮度和交错 UV 两个平面，应用可直接请求 NV12。两路后摄各有本机白场校正参数。Hi556 预览采用传感器 2×2 合并读出，每帧传输和处理的数据量约为全尺寸的四分之一。
4. **后置主摄对焦**。启动时先测光，再粗扫和细扫。持续模式根据画面中央对比度变化优先做小范围搜索，纹理持续丢失时才扩大搜索。应用可使用 `VideoDeviceController.FocusControl` 或旧版 `Focus`。手动值为 0～853 的马达位置码，数值增大时焦点靠近镜头。锁焦保持当前镜头位置，关闭设备后分步归位。

## 4. 日志路径与调试方法
在平板管理员 Windows PowerShell 5.1 中进入项目根目录，关闭其他相机应用，顺序执行。默认使用前摄，`-Rear` 选择主摄，`-Depth` 选择副摄。WinRT 测试默认在内存中处理，只有指定 `-Photo` 或 `-Video` 才写出媒体文件。

```powershell
Get-PnpDevice -Class Camera | Format-Table FriendlyName, Status, InstanceId
.\Sources\elish-camera\tools\test-camera-winrt.ps1 -VideoSeconds 3
.\Sources\elish-camera\tools\test-camera-winrt.ps1 -Rear -VideoSeconds 3 -TestExtendedFocus -VideoOnly
.\Sources\elish-camera\tools\test-camera-winrt.ps1 -Rear -VideoSeconds 3 -TestFocus -VideoOnly
.\Sources\elish-camera\tools\test-camera-winrt.ps1 -Depth -VideoSeconds 3
.\Sources\elish-camera\tools\test-camera.ps1
```

- **硬件日志**保留在驱动的 16 KiB 内存缓冲区。关闭主摄后立即运行无参数 `test-camera.ps1` 查看 `af:` 记录，四列依次为相对毫秒、镜头位置码、对比度、状态。状态 0 为跟踪，1 为手动或锁定，2 为搜索，3 为低对比度。每 4 帧取样一次，最多保留最近 192 个样本。
- **AVStream 计数**位于 `HKLM:\SYSTEM\CurrentControlSet\Enum\ROOT\<设备名>\0000\Device Parameters`。用 `ElishAv_Nv12Published` 确认驱动发布了 NV12 帧。检查 `ElishAv_SensorFailures`、`ElishAv_RawDroppedCount` 和 `ElishAv_PublishTimeouts`，比较测试前后的增量。`-VideoOnly` 可避免录像结束后拍照另开会话。
- **帧率验证**使用 [Media Foundation 测试程序](tools/test-avstream.cpp)，统计首帧之后的实际样本到达时间、时间戳和相邻帧校验值。编译命令与实测结果见[验证记录](VALIDATION.zh-CN.md)。

## 5. 注意事项
- 三路摄像头共用采集硬件，同一时间只打开一路。Hi556 输出独立彩色图像，尚无同步双摄采集或深度图输出。
- 持续追焦依赖画面纹理。快速移动、遮挡或大面积纯色会降低对比度，可能触发重新搜索。手动模式可用于保持固定焦距。前摄和副摄为定焦。
- 从旧版升级前，确认 PEP 支持三路摄像头，电池驱动已包含 PM8008 L3，qcsmmu0 已绑定。旧版音频、传感器驱动若遗留 AMC0 WAIT，按[依赖核查与回退](VALIDATION.zh-CN.md)更新。已满足依赖时无需重复更新这些驱动。
- 硬件桥和 AVStream 必须配套升级、配套回退。使用项目脚本暂存、校验并原子切换下次启动映像。请勿在线强制重绑正在使用的设备。

## 6. 在源码目录编译并签名
全量构建默认包含三路相机。单独构建时，从本目录执行下列命令。统一脚本会生成并签名两个 ARM64 驱动包，输出到 `Platform\Drivers\elish-camera`。

```powershell
Push-Location ..\..
try {
    .\build-all.ps1 -Only elish-camera
} finally {
    Pop-Location
}
```

## 7. 平板端远程安装示例
将 `install-all.ps1`、`Platform\Drivers\elish-torch`、`Platform\Drivers\elish-camera` 和 `Platform\Drivers\ElishTestDriverCert.cer` 按原结构复制到平板。如需复测，同时复制 `Sources\elish-camera\tools`。在平板管理员 PowerShell 中进入复制后的项目根目录，执行安装并确认相机与补光映像均已切换，再重启。

```powershell
.\install-all.ps1 -OnlyCamera
```

```powershell
Restart-Computer
```
