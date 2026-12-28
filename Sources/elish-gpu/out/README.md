# elish-gpu out（上游完整源码、构建中间件与产物）

此目录只存放第三方上游完整基础源码、构建工具/中间件缓存、构建树和产物。

## 上游源码 / 下载内容
- `mesa-source/mesa-<commit>`：固定版本的 Mesa 上游源码，首次执行 `-BuildMesa` 时从校验过 SHA256 的归档解压。
- `dxvk-source/`：DXVK UMD 上游 Git clone 与递归 submodules。
- `d3d12/vkd3d/`：vkd3d-proton 上游 clone（实验性 D3D12 bridge 的上游基座）。
- `downloads/`：已校验的上游源码归档。

## 构建中间件、构建树与产物
- `turnip27-arm64/`、`turnip27-x64/`、`turnip27-x86/`：Mesa Turnip Meson/Ninja build trees 和 ICD DLL。
- `wgl27-arm64/`、`wgl27-x86/`、`wgl-dispatch/`：Zink WGL OpenGL build trees 与 ARM64/X86 分发器产物。
- `dxvk-arm64/`、`dxvk-x64/`、`dxvk-x86/`：DXVK object、archives、依赖文件和中间 DLL。
- `dxvk/`：DXVK 三架构 DLL 的 staging 副本。
- `d3d12/`：vkd3d 上游 clone、`build-a64`/`build-ec` Meson 构建树、`g/` bridge 编译目录和链接产物。
- `crossfiles/`、`host-tools/`、`wdk-headers/`、`manifests/`：交叉文件、主机工具、WDK 头文件暂存和补丁清单。
- `kmd/obj-arm64/`：KMD 编译中间对象。
- `build-info/`：GPU 用户态构建版本与 commit 元数据。

## 与驱动直接相关、位于 `Sources\elish-gpu` 根目录的源码/补丁
- `../mesa-overlay/`：Elish FD_WDDM / Gallium overlay 源文件。
- `../turnip-overlay/`：Mesa 27 Turnip/Zink 补丁脚本。
- `../dxvk-overlay/`：DXVK 使用的第三方 Triton 翻译层源码、`gen_dxvk_version.py` 和 WinDDK 兼容头。
- `../d3d12-source/`：实验性 VKD3D D3D12 bridge 源码、`vkd3d-elish.patch` 补丁与构建脚本。
- `../kmd/`：当前活动的 GPU KMD 源码（`elishgpu.sys`）。
- `../umd-dxvk/`：DXVK D3D11 用户态源码。

日常增量构建会保留 build tree。使用 `-CleanMesaBuild` 清理所选架构/组件缓存；不要直接删除 `../mesa-overlay`、`../dxvk-overlay`、`../d3d12-source`、`../kmd`。最终待安装 SYS/INF/CAT 与 UMD/ICD payload 位于 `Platform\Drivers\16_elish-gpu`。
