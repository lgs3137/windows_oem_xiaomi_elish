# elish-sensors — Xiaomi Pad 5 Pro SLPI Sensor Hub

## 1. 概述
本驱动负责在 Windows 11 ARM64 上拉起高通 SLPI（Sensor Low Power Island）协处理器，通过 FastRPC 与 QMI SSC 协议订阅传感器数据，并将四类传感器（加速度计、陀螺仪、磁力计、环境光传感器）接入 Windows 标准 HID Sensor Class，实现自动旋转、指南针与自动亮度所需的传感器数据供给。

### 目录与职责

| 文件 | 职责 |
|---|---|
| `elish_sensors_main.c`、`elish_sensors.h` | KMDF 生命周期、工作线程、日志和公共接口 |
| `lid/elish_lid.c`、`lid/elish_lid.h` | 霍尔输入、防抖、系统按钮事件队列和盖子状态查询 |
| `elish_slpi.c`、`elish_smc.asm` | DSP 启动、共享内存和安全监控调用 |
| `elish_fastrpc.c`、`elish_qmi_sns.c` | FastRPC 文件服务与 QMI 传感器数据订阅 |
| `elish_hid_sns.c` | HID 报告描述符和 VHF 数据上报 |

### 官方键盘盖的霍尔开关

原厂设备树将 GPIO110 定义为低有效的 SW_LID。GPIO121 是平板模式信号，GPIO136、138 为手写笔相关信号。USB 键盘拔下时也会停止枚举，所以保留 `elish-keyboard` 的 HID 保活逻辑，合盖检测放在始终枚举的 ELSN 设备上。

[lid/elish_lid.c](lid/elish_lid.c) 在 D0 复用工作线程，约每 40 ms 只读一次 TLMM NORTH 的 GPIO110。稳定 80 ms 且先见过开盖后才允许上报合盖。Windows 通过系统按钮接口接收事件，查询接口返回当前开合状态。无额外唤醒定时器。设备离开 D0 后停止采样，不能保证从深度待机自动唤醒。若固件通过 `ELSN.HLID` 返回 1，独立的 ACPI LID0 接管，驱动不映射该引脚也不注册第二个盖子。

## 2. 硬件拓扑
- **ACPI 节点**：`ACPI\ELIS0009`
- **DSP 子系统**：Qualcomm SLPI（PAS ID `0x14`，加载 `slpi.mdt` + `slpi.b00`~`slpi.b20`）
- **隔离与内存**：APPS SMMU (`0x15000000`) 配置 SDSP FastRPC 上下文映射；SMEM + GLINK (`fastrpc-apps-dsp`)
- **支持的传感器**：
  - 加速度计 (`accel`)
  - 陀螺仪 (`gyro`)
  - 磁力计 (`mag`)
  - 环境光 (`ambient_light`)
- **固件与校准依赖**：
  - `C:\Windows\System32\drivers\elish-sensors\slpi.*`
  - `C:\Windows\System32\drivers\elish-sensors\persist_sensors\sns_reg.conf` 及 `registry\` 校准目录

## 3. 实现原理
1. **SLPI 拉起与 SMMU 映射**：通过 PAS SMC 鉴权并启动 SLPI，同时在 APPS SMMU 中为 SDSP 分配并配置旁路上下文，避免 FastRPC DMA 访问触发页面故障。
2. **FastRPC 反向服务**：在内核态实现 SLPI 所需的 POSIX 文件系统反向调用（`/persist/sensors`、`/vendor/etc/sensors/sns_reg_config` 映射为 `persist_sensors\sns_reg.conf`），支持 `fwrite`/`ftruncate`/`frename` 持久化传感器注册表。
3. **QMI SSC 订阅**：向 SLPI `sns_client_api_v01` 查询四类传感器的 SUID（带自动重试），注册 50Hz/按需数据流监听。
4. **Windows HID 注入**：通过 `VHF`（Virtual HID Framework）将四类传感器打包为标准 HID Sensor Usage Page (`0x20`) 报告提交给 Windows 传感器服务。

## 4. 构建、安装与诊断

在项目根目录运行 `.\build-all.ps1 -Only elish-sensors` 即可生成包含合盖功能的 `Platform\Drivers\elish-sensors`。默认构建和全量安装自动包含该模块。已安装系统的定向更新、回退与电源事件对照见[安装指南](../../README.md#官方磁吸键盘与合盖睡眠)。

平板端运行 `.\install-all.ps1 -Lid Status`，再按以下顺序排查。详细日志位于 `%SystemRoot%\Temp\elish-sensors.log`，设备重新初始化会覆盖日志。

- **没有旋转或光感**　确认 `slpi.mdt` 和固件分段齐全，检查四类 SUID 的 `got=1` 和 `hid: first submit` 的 `st=0x0`。FastRPC 可在缺少 `sns_reg.conf` 时生成默认配置。保留可写的 `persist_sensors` 和 `registry` 目录以保存校准数据。
- **没有开合记录**　默认使用 `HLID=0`，驱动采样。先完全开盖再合盖。若日志提示 `input unavailable`，检查 GPIO110 是否仍为输入。`HLID=1` 时转查 ACPI 的 `PNP0C0D`。
- **有合盖事件但未睡眠**　检查电源策略和系统日志中的 Kernel-Power 506。开盖后查看 507 的原因，区分盖子、键盘输入和电源键唤醒。
- **连续热重启后传感器无响应**　SLPI 用户态 PD 偶尔无法恢复时，完整重启平板，避免对运行中的 DSP 反复卸载驱动。
