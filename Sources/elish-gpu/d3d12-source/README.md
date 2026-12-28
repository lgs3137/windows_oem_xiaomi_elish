# Elish A650 D3D12 / VKD3D UMD

组件由 vkd3d-proton 和 Elish WDDM bridge 组成。项目固定 vkd3d-proton 提交 `f5210c14b390d2d8000f5d234a3e4d97b3e6d415`，构建脚本管理子模块、`vkd3d-elish.patch` 和 dxil-spirv 的 stream output 补丁。默认工作目录为 `Sources\elish-gpu\out\d3d12`。

在 Windows 上使用现有 LLVM-MinGW、WDK 头文件、Git、Meson、Ninja 和 glslang 构建。以下两条命令分别构建完整 GPU 包和单独重建 D3D12 用户态。第二条命令复用包内已有的 DXVK 和 Turnip 文件，并重新构建、签名 GPU 包。

```powershell
.\Install\build-all.ps1 -Only 16_elish-gpu -BuildMesa
.\Install\build-all.ps1 -Only 16_elish-gpu -BuildD3D12
```

`d3d12-source\build.ps1` 也可独立调用。用 `-WorkDirectory` 选择单独的构建目录，用 `-OutputDirectory` 选择产物目录。`build_d3d12.sh` 保留给使用 Bash 的构建环境。

| 随包文件 | 用途 |
|---|---|
| `elish_d3d12umd.dll` | ARM64X 转发器，按进程架构分发 `OpenAdapter12` |
| `elish_d3d12umd_a64.dll` | 原生 ARM64 实现 |
| `elish_d3d12umd_x64.dll` | 供 x64 应用使用的 ARM64EC 实现 |

`Install\install-all.ps1` 校验三份 DLL，安装到 `%SystemRoot%\System32`，并向 Elish 显卡注册 `UserModeDriverNameD3D12`。遇到占用时安排重启替换。

运行日志位于 `%PUBLIC%\elish-gpu\elish_a650_d3d12-<PID>.log`。为待测进程设置 `ADRENO_D3D12_LOG_FILE=1` 可开启详细日志。
