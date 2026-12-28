# elish-gpu：Adreno 650 / SM8250 完整 WDDM GPU 栈

本目录以 **Adreno 650 WDDM KMD + DXVK D3D11 UMD + Mesa Turnip Vulkan ICD** 方案实现 `Qualcomm Adreno 650 (Xiaomi Pad 5 Pro)` 驱动。

## 当前整体架构

```text
D3D11 应用 / DWM
  └─ elish_d3d11umd*.dll              DXVK D3D11 WDDM UMD
       └─ vulkan_freedreno*.dll       Mesa 27 Turnip / Freedreno
            └─ FD_WDDM                 Mesa DRM MSM → WDDM KMT/VidMm
                 └─ D3DKMT_ESCAPE      TopazGPU Escape (共同 wire ABI)
                      └─ elishgpu.sys WDDM 2.7 KMD / ROOT\ELISHGPU
                           ├─ VidMm BO / GPUVA / paging / residency
                           ├─ per-process SMMU TTBR0 / GEM / syncobj
                           ├─ four-ring A650 scheduler / PM4 / GMU-HFI
                           └─ scanout / blit / software VSync / optional DP/MPO paths
```

D3D11 用户态通过 DXVK 映射到 Turnip；Turnip 的 Freedreno DRM 接口由 FD_WDDM 适配到 Windows KMT。普通资源由 WDDM VidMm 管理；MSM 特有请求通过 `DxgkDdiEscape` 进入 KMD 的 Topaz 请求分派，再由 A650 GEM、VM、同步和提交路径处理。

### OpenGL 4.6 (Zink WGL) 组件

除 D3D11/D3D12 与 Turnip Vulkan 外，`-BuildMesa -MesaComponents Turnip` 同时构建 Zink OpenGL 4.6 WGL 栈：

- `system32\elish_a650_ogl.dll`（ARM64X ICD 分发器）、`syswow64\elish_a650_ogl_x86.dll`（x86 分发器）
- `system32\elish_a650_ogl_zink.dll`（ARM64 Zink/Turnip 后端）、`syswow64\elish_a650_ogl_zink_x86.dll`（x86 后端）
- 后端直接编入 `fd_wddm.c`，通过同目录的 `vulkan_freedreno*.dll` 加载 Turnip；WSI 的 D3D11 零拷贝 shell 使用 Elish UMD 名称 `elish_d3d11umd[_x86].dll`
- 安装脚本写入 `OpenGLDriverName/WoW`、`OpenGLFlags/WoW=3`、`OpenGLVersion/WoW=0x1000` 及 `OpenGLDrivers\elish_a650_ogl`，并在重启后由 dxgkrnl 读取生效
- 实机验证：ARM64 与 x86 均返回 OpenGL 4.6 Compatibility / Zink on Turnip Adreno 650；

## Elish 平台绑定

- SoC/GPU：Qualcomm SM8250 / Kona / Adreno 650，GPU ID 650，芯片识别值由 `adreno650.h` 定义。
- PnP：`ROOT\\ELISHGPU`；服务：`elishgpu`；驱动：`elishgpu.sys`。
- 屏幕：1600×2560。代码包含 60 Hz fallback DTD 与 120 Hz Elish 模式；真实模式时序仍需设备端验证。
- UEFI GOP fallback framebuffer：`0x9C000000`，pitch 6400（参数来自 Elish 现有项目配置）。
- GPU 固件目录：`%SystemRoot%\\System32\\drivers\\elish-gpu`，文件为 `a650_gmu.bin`、`a650_sqe.fw`、`a650_zap.elf`。
- SMMU：“使用固件已建立的路由 / context-bank 状态”安全原则；Elish 分支只读取固件建立的 GPU SID 0 / GMU SID 5 路由来发现对应 CB0/CB2，并仅配置这些已分配 context-bank 的页表/控制寄存器；全局 Stream/SMR、S2CR、CBAR/CBA2R 与 GIC 路由保持固件/Windows 所有。GPU 进程地址空间和映射由 KMD 负责。
- CPU DVFS 由 GPU KMD 的 SM8250 DCVS 工作线程经 EPSS 直接驱动；背光仍由 `elish-backlight` 负责。

### KMD

`kmd/src` 包含 WDDM DDI、VidMm allocation/residency/paging、MSM GEM、GPU VM/SMMU、binary/timeline syncobj、A650 GPU ring scheduler、GMU/HFI 和硬件提交、scanout/flip 同步、blit、rotation、UBWC 辅助逻辑、MPO/DP 相关模块及 rundown/teardown 保护。

主要文件：

| 文件 | 作用 |
|---|---|
| `ddi.c` | WDDM 2.7 DDI、Adapter/Device/Context、VidPn/Present 接口 |
| `hw.c` | A650/SM8250 电源、GMU/HFI、SMMU 初始化与硬件提交基础 |
| `msm.c` | Topaz Escape、GEM、GPU VM、VidMm 关联和同步对象 |
| `a650_sched.c` | A650 ring scheduler、队列与提交调度 |
| `eng.c` | blit/engine 辅助路径 |
| `disp.c` / `disp_mpo.c` | scanout、flip fence、VSync、旋转/MPO/UBWC 辅助路径 |
| `dp.c` | DisplayPort/Alt-Mode 支持代码和平台回调 |

### UMD / Mesa

- `mesa-overlay`：Topaz FD_WDDM DRM backend，使用 KMT Escape、VidMm BO/GPUVA 和 KMD Topaz 请求。
- `turnip-overlay`：固定 Mesa 27 的 Windows 适配 patcher；包含 Elish 的 Windows 路径规范化、x64 `.S` 头文件 guard 和 `WAIT_TIMEOUT` 宏修复。
- `umd-dxvk`：A650 DXVK D3D11 UMD，输出名称保持 `elish_d3d11umd*.dll`；视频/YUV、外部 KMD image import、tiler mode 和 D3D11 capability 适配在 A650 patcher 中处理。
- `d3d12-source` 保存 D3D12/VKD3D bridge 源码和补丁。Windows 构建脚本生成 ARM64、ARM64EC DLL 和 ARM64X 转发器，校验 `OpenAdapter12` 导出后写入 `Platform\Drivers\16_elish-gpu\system32`。`install-all.ps1` 一并安装和注册这三份 DLL。

## 固件和驱动包

GPU 固件不放在源码目录，也不由 INF/DriverStore 复制。三份固件的唯一仓库来源为 `Platform\Extensions\Firmware\System32_drivers\elish-gpu`，由 `Install\install-all.ps1` 校验 SHA256 后安装到 `%SystemRoot%\System32\drivers\elish-gpu`。KMD INF 只安装 `elishgpu.sys`。

## Windows 原生构建

PowerShell 构建/安装入口：

```powershell
cd C:\windows_oem_xiaomi_elish
.\Install\build-all.ps1 -Only elish-gpu -BuildMesa
```

KMD 由 `build.ps1` 使用 LLVM clang 的 `aarch64-pc-windows-msvc` target 编译，使用本机 WDK ARM64 kernel libraries 链接；Mesa/Turnip 使用 Windows Python、Meson/Ninja、Windows llvm-mingw；DXVK 使用 MSYS2 原生 `make.exe` / `sh.exe`。不要使用 `-ForceMesaSource`，除非明确需要清除并重新初始化 Mesa 源码树。

安装由现有 `Install\\install-all.ps1` 完成；默认显示配置及诊断步骤见项目安装文档。`elish_d3d12umd.dll`（ARM64X 转发器）、`elish_d3d12umd_a64.dll`、`elish_d3d12umd_x64.dll` 已随驱动包安装到 System32，并写入适配器 `UserModeDriverNameD3D12`（该值由 dxgkrnl 在启动时缓存，需重启生效）。

## DXVK 版本头文件生成与 WDK 路径

DXVK Makefile 将 WDK `um/shared/km` 目录单独保留在 `WDK_ISYSTEM`，只用于实际 C/C++ 编译命令；`gen_dxvk_version.py` 的 `--flags` 指纹使用不含绝对 WDK 路径的 `DXVK_VERSION_FLAGS`，并通过 PowerShell 单独传入 WDK 版本目录名（`WDK_VERSION`）。这样避免把含空格和括号的 `Program Files (x86)` 路径嵌套进 shell 双引号参数，同时保持版本指纹区分编译器、目标架构、功能宏和 SDK 版本。


DXVK 构建还会在开始编译前统一校验 ARM64/x64/x86 三份导出 `.def` 文件的 LIBRARY 名称、必需导出和真实换行格式，避免损坏的导出表到最终链接阶段才失败。

### Mesa 27 Windows Shader Cache 补丁幂等性

`apply_turnip_27.py` 不再依赖 `disk_cache_os.c` 中 TODO 注释的精确空白/换行形式。它会定位 `ENABLE_SHADER_CACHE` 下的 `DETECT_OS_WINDOWS` 预处理分支，识别完整 A650 CRC32 shader-cache 实现；若检测到旧版或中断后留下的不完整 Windows 分支，则只规范替换该 Windows 分支，保留 Unix 分支及后续内容不变。这样在 Mesa 源码目录复用、构建中断后重跑时，不会因部分应用状态触发 `anchor not found`。

## 构建目录与重编译规则

- `out\mesa-source` 存放解压后的固定 Mesa 上游源码，`out\dxvk-source` 存放 DXVK UMD 上游 Git clone，`out\downloads` 存放校验过的源码归档；`mesa-overlay` 存放 Elish FD_WDDM overlay；`turnip-overlay` 存放 Mesa 27 补丁脚本；`dxvk-overlay` 存放 DXVK 的 Triton 与 WinDDK 构建依赖；`d3d12-source` 存放 VKD3D D3D12 bridge 源码、补丁和构建脚本，`out\d3d12` 为 vkd3d-proton 上游 clone 与构建树（`native-build-a64`、`native-build-ec`、`native-umd`）。`out` 只存放上游完整基础源码、构建中间件、构建树与产物。
- 所有构建过程输出、Meson/Ninja build tree、DXVK object/cache、cross files、glslang staged binary、下载归档和 build-info 统一位于 `Sources\elish-gpu\out`。
- `Install\build-all.ps1 -Only elish-gpu` 只重编 KMD 并复用现有 UMD/ICD DLL；不会因为 DLL 缺失而自动调用 Mesa/DXVK 编译。
- `-BuildMesa` 默认重编 DXVK、Turnip 和 D3D12。`-BuildD3D12` 可独立重编 D3D12。`-MesaComponents`、`-ForceMesaSource` 和 `-CleanMesaBuild` 与 `-BuildMesa` 配合使用。
- 首次只构建 KMD、尚无完整用户态 payload 时，会生成未完成标记并跳过 CAT 最终签名，安装程序会拒绝安装；再用 `-BuildMesa` 构建完整用户态 payload 即可完成包。


## 构建边界与目录布局

- 项目源码根目录：`Sources\elish-gpu`；运行时代码仍使用 Windows 服务名 `elishgpu`、SYS/INF 文件名 `elishgpu.sys/.inf`，以保持已安装驱动服务身份兼容。
- KMD 源码：`kmd\src`；原 `kmd\a650` 层级已删除，所有头文件和构建引用均以 `kmd` 为根。
- GPU 运行固件唯一仓库目录：`Platform\Extensions\Firmware\System32_drivers\elish-gpu`；由安装脚本独立复制和校验，INF 不负责固件。
- Mesa/DXVK 上游源码位于 `out\mesa-source\mesa-<commit>` 与 `out\dxvk-source`；项目 overlay 与补丁位于 `Sources\elish-gpu` 根目录的 `mesa-overlay`、`turnip-overlay`、`dxvk-overlay`；VKD3D D3D12 bridge 源码与补丁位于 `d3d12-source`，上游 clone 与构建树位于 `out\d3d12`。
- **所有构建输出和中间产物**统一位于 `Sources\elish-gpu\out`：Turnip `out\turnip27-*`、DXVK `out\dxvk-*`、归档 `out\downloads`、交叉文件 `out\crossfiles`、主机工具 `out\host-tools`、WDK 头暂存 `out\wdk-headers`、清单 `out\manifests`、KMD 对象 `out\kmd`。所有上游项目源码、构建过程和构建产物都位于 `out`。
- `Install\build-all.ps1` 不带 `-BuildMesa` 或 `-BuildD3D12` 时只构建 KMD 并复用用户态组件。缺少任何必需文件会留下不完整包标记。
- `-BuildMesa` 默认增量构建 Turnip、DXVK 和 D3D12。`-MesaComponents Turnip` 或 `-MesaComponents DXVK` 可单独重建选中的组件。`-BuildD3D12` 可与任一选择组合。`-CleanMesaBuild` 清理选中的 Mesa/DXVK 构建树，`-ForceMesaSource` 还会重置 Mesa 源码。
- `Sources\elish-gpu` 不包含独立 tests/test/probe 目录或测试入口。

## GPU 频率上限参数化说明

- **GPU 频率上限参数化**：`A650_MAX_FREQ_HZ` 与投票路径中的硬性 `670 MHz` 限制改为启动时读取 `Parameters\GpuMaxClockMHz`（默认 670，可设 845/940）。该值同时约束 SM8250 调频线程的最大 OPP、GMU 投票上限、`DXGKQAITYPE_NODEPERFDATA` 与 `MSM_PARAM_MAX_FREQ`。默认仍是 670 MHz 的保守基线；845/940 MHz 在本机未复现挂死，需要时用脚本开启：

  ```powershell
  # 需要管理员 PowerShell；写入后重启生效
  .\Platform\Extensions\Scripts\elish-gpu.ps1 -Action gpu-clock-940
  .\Platform\Extensions\Scripts\elish-gpu.ps1 -Action gpu-clock-845
  .\Platform\Extensions\Scripts\elish-gpu.ps1 -Action gpu-clock-default   # 回到 670 MHz
  .\Platform\Extensions\Scripts\elish-gpu.ps1 -Action status              # 查看当前上限
  ```
