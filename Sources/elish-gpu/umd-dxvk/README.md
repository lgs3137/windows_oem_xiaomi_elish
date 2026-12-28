# Elish A650 DXVK D3D11 UMD

当前 DXVK D3D11 用户态以 UMI A650 实现为基线，应用 A650 适配补丁后绑定到 Elish 输出名称：

- `elish_d3d11umd.dll`：ARM64。
- `elish_d3d11umd_x64.dll`：x64 仿真。
- `elish_d3d11umd_x86.dll`：x86 WOW64。

## 数据路径

```text
D3D11 application / DWM
  → elish_d3d11umd*.dll (DXVK D3D11 UMD)
  → Vulkan loader / vulkan_freedreno*.dll
  → Mesa Turnip + FD_WDDM
  → Topaz MSM Escape / elishgpu.sys
```

FD_WDDM 负责把 Freedreno DRM MSM 请求适配为 WDDM KMT Escape；KMD 负责 GEM、GPU VM、VidMm、syncobj 和 A650 硬件调度。

## A650 适配

- `apply_dxvk_a650_base.py` 应用 A650 视频/YUV、外部 KMD image import、tiler 和 shader 功能适配。
- `apply_dxvk_elish_a650.py` 收敛当前 Elish 不支持的 Vulkan capabilities，并将 Present 所有权保持在 WDDM/DXGI。

## 构建

由 `Sources/elish-gpu/build-mesa.ps1` 调用 Windows 原生 MSYS2 make 和 llvm-mingw，默认构建 ARM64/x64/x86。Makefile 对 `WDK_INC` 下的 `um/shared/km` 三个头文件目录分别添加 shell 双引号，兼容默认位于 `Program Files (x86)` 的 Windows Kits 路径，避免 MSYS `/usr/bin/sh` 将括号解析为 shell 语法。完整入口：

```powershell
.\Install\build-all.ps1 -Only elish-gpu -BuildMesa
```

完整 GPU 构建也会构建 `d3d12-source` 中的 D3D12 UMD。只重建 DXVK 时可传入 `-BuildMesa -MesaComponents DXVK`。DXVK D3D11 日志写入 `%PUBLIC%\elish-gpu`。


## KMD / UMD 共享 ABI

D3D11 UMD 的 `a650_d11_abi.h` 直接包含 `../kmd/src/adreno650_escape.h`、`msm_drm_k.h` 和 `disp_ubwc.h`。这三个头文件是当前 Elish A650 KMD 的唯一 ABI 来源；不再引用已移除的旧 KMD 目录和旧 Escape 头文件路径。


## Windows / MSYS2 构建参数边界

实际编译通过 `WDK_ISYSTEM` 为 WDK `um/shared/km` include 路径逐项加 shell 双引号，支持默认安装位置 `Program Files (x86)`。生成 `version.h` 时不能把 `CXXFLAGS` 原样嵌套到 `--flags "..."`：其中的 WDK 路径自身含双引号，会破坏外层 shell 引号。当前规则改用不含绝对 WDK 路径的 `DXVK_VERSION_FLAGS` 计算缓存指纹，并由 `build-mesa.ps1` 单独传入 `WDK_VERSION=<SDK目录名>`。WDK 目录路径只参与实际编译，不会污染源码/目标架构缓存指纹。


## 导出定义文件检查

`build-mesa.ps1` 在开始 DXVK 编译前，会预先检查 ARM64、x64、x86 三份 `.def`：要求 `LIBRARY` 名称与目标 DLL 一致、`EXPORTS` 中包含 `OpenAdapter10_2` 和 `A650D11SetWsiShell`，并拒绝把字面量 `\n` / `\r` 当成换行的损坏文件。三份定义文件均使用真实换行；这样 x64 的导出表格式错误会在编译开始前被发现，避免编译完大量对象后才在链接阶段失败。

第三方构建输入（Triton 翻译层、WDK 兼容头与 DXVK 版本生成脚本）存放于 `..\dxvk-overlay`；生成的对象和 DLL 存放于 `..\out\dxvk-*`。


# 第三方许可证（`ElishA650-D3D11-DXVK`）

本仓库中的 Adreno 650 WDDM D3D11 UMD 桥接代码采用 **GNU Affero 通用公共许可证 v3.0 或更高版本（`AGPL-3.0-or-later`）**（见 [LICENSE](LICENSE)）。

仓库内保留或构建时获取的第三方组件仍分别遵循其上游许可证：

- **DXVK**（`doitsujin/dxvk`、`anonymix007/dxvk` `umd` 分支 —— Philip Rebohle、Joshua Ashton 及贡献者）：**zlib/libpng License**
- **Droid-VM/virtio-d3d11**（针对 Adreno 650 适配架构）：**GNU Affero General Public License v3.0 or later（`AGPL-3.0-or-later`）**
- **`../dxvk-overlay/thirdparty/triton/*`**（Turing Software LLC）：**MIT License**（`SPDX-License-Identifier: MIT`）
- **`../dxvk-overlay/include/winddk/winddk_compat.h`**（VMware, Inc.）：**MIT License**
