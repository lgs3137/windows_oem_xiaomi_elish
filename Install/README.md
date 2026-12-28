# 小米平板 5 Pro Windows 11 ARM64 完整编译与安装教程

## 第一部分：准备工作

1. **硬件与环境**：
   - 小米平板 5 Pro (Wi-Fi 版 `M2105K81AC`)，已解锁 Bootloader；
   - 请先自行操作平板内置存储分区（务必谨慎细心操作，建议新增`esp`、`linux`、`win`这3个分区）
   - (要自行编译驱动)一台 x86_64 Windows 11 工作机，已安装 Visual Studio/WDK (`10.0.28000.0` 或兼容版本，ARM64 组件)；若重编 GPU 用户态，还需 Python/Meson/Ninja、Git for Windows、Windows 版 llvm-mingw、glslangValidator 和 MSYS2（仅提供原生 Windows GNU Make 工具，不需要 WSL）；
   - 本项目已配套所需固件与 `Platform\Kona\` 通用驱动。若要自行更新固件，请使用与小米平板 5 Pro elish 官方 Android 固件自行提取。

---

## (跳过，则使用默认签名)第二部分：电脑端一键编译并签名全部驱动

注意：请自行安装编译环境

在本仓库目录中以管理员身份运行 PowerShell：

```powershell
cd D:\windows_oem_xiaomi_elish\Install
.\build-all.ps1
```

脚本会构建并签名驱动源码。**默认不重编 GPU 用户态 DLL**：`elish-gpu` 仅编译 ARM64 KMD，并复用 `Platform\Drivers\16_elish-gpu` 中已经存在的 DXVK/Turnip DLL 与 ICD JSON。若所需用户态文件缺失，脚本会留下 `GPU_PACKAGE_INCOMPLETE.txt` 并延后 CAT/最终签名；不会自动调用 Mesa/DXVK 构建器。

`-BuildMesa` 构建三架构 DXVK D3D11 UMD、Mesa Turnip Vulkan ICD、Zink OpenGL 4.6 WGL 后端和 D3D12 UMD。`-MesaComponents DXVK` 或 `-MesaComponents Turnip` 可单独重建选中的组件。`-BuildD3D12` 可独立使用，也可和选定的 Mesa 组件一起使用。未选组件复用已有产物。缺少任何必需文件时，部分构建会延后签名和 CAT 生成，补齐后才能安装。`-MesaComponents`、`-ForceMesaSource` 和 `-CleanMesaBuild` 与 `-BuildMesa` 一起使用。

GPU 固件不属于 INF/DriverStore 包。三份 A650 固件唯一存放在 `Platform\Extensions\Firmware\System32_drivers\elish-gpu`，由 `Install\install-all.ps1` 独立复制并校验到 `%SystemRoot%\System32\drivers\elish-gpu`。`elishgpu.inf` 只安装 `elishgpu.sys`。Mesa/DXVK 上游源码、构建树和中间产物位于 `Sources\elish-gpu\out`；与驱动直接关联的 overlay、补丁脚本和自定义源码位于 `Sources\elish-gpu` 根目录（`mesa-overlay`、`turnip-overlay`、`dxvk-overlay`、`d3d12-source`），vkd3d 上游 clone 与构建树位于 `out\d3d12`；`out` 只存放上游完整基础源码、构建中间件、构建树与产物。

> 使用 `-Only elish-pep` 单独构建 PEP，使用 `-Only 16_elish-gpu -BuildMesa` 重编全部 GPU 用户态组件，使用 `-Only 16_elish-gpu -BuildD3D12` 单独重编 D3D12 用户态。只改 KMD 且用户态文件已齐备时可运行 `-Only 16_elish-gpu`。详见 [elish-gpu 构建说明](../Sources/elish-gpu/README.md)。

```powershell
# 只编译 ARM64 elish_d3d11umd.dll；不编译 KMD，不签名/生成 INF/CAT，不重建 Turnip/x64/x86
.\Install\build-all.ps1 -Only elish-gpu -BuildMesa -MesaComponents DXVK -OnlyDxvkDll elish_d3d11umd.dll

# 只安装此 ARM64 UMD 到 %SystemRoot%\System32；不触碰 KMD、INF、CAT、Turnip 或其他架构 DLL
.\Install\install-all.ps1 -OnlyD3D11Umd
```

### 编译脚本与工具目录

| 脚本 | 工具查找方式 | 需要按本机环境检查/修改的位置 |
|---|---|---|
| `Install\build-all.ps1` | `Inf2Cat`、`MakeCat` 从 `C:\Program Files (x86)\Windows Kits\10\bin\*` 自动查找；`MSBuild`、`signtool` 通过 `PATH` 查找；测试签名证书从证书存储按 `-CertName` 查找。 | 若工具不在标准 Windows Kits 目录，修改脚本顶部的工具搜索目录；若 `MSBuild` 或 `signtool` 不在 `PATH`，先加入对应目录。当前工作机的证书名为默认 `WDKTestCert Administrator`。 |
| `Sources\elish-gpu\build.ps1` | 使用 Windows llvm-mingw 的 `clang.exe`（`aarch64-pc-windows-msvc` target）编译 ARM64 KMD，优先使用 `lld-link.exe`，找不到时回退 Visual Studio ARM64 `link.exe`；链接本机 WDK kernel libraries。 | 参数：`-WdkRoot`、`-WdkVersion`、`-VsMsvcRoot`、`-LlvmBin`、`-PackageDirectory`。`build-all.ps1` 把 `Platform\Drivers\16_elish-gpu` 作为包目录，并传递 `-LlvmBin`。`build.ps1` 每次会清理 `out\kmd\obj-arm64`，避免旧对象混入。 |
| `Sources\elish-gpu\build-mesa.ps1` | 纯 Windows PowerShell 构建，不调用 WSL/Ubuntu/Linux VM。默认 `-Components All` 同时构建 Turnip + DXVK；也可用 `-Components Turnip` 或 `-Components DXVK` 单独构建。Turnip 使用 Windows Python + Meson/Ninja + Windows 版 llvm-mingw；DXVK Makefile 使用 MSYS2 的原生 Windows `make.exe`/`sh.exe`，并递归初始化 DXVK Git submodule。仅 Turnip 首次缺少 `out\mesa-source` 中的源码时调用 `C:\Windows\System32\tar.exe` 解压固定 commit 的 Mesa 27 `.tar.gz`；下载归档先校验 SHA256。Turnip 构建将 `mesa-overlay` 复制到上游源码树并执行 Elish Mesa27/3-gap patcher；DXVK 使用的 Triton、版本生成脚本和 WinDDK 兼容头位于 `dxvk-overlay`。所有第三方上游源码、build tree、object、工具、交叉文件、下载归档和 WDK 头暂存均位于 `Sources\elish-gpu\out`；项目 overlay/补丁源码位于 `Sources\elish-gpu` 根目录，不写进驱动源码子目录。 | 参数：`-Components All|Turnip|DXVK`、`-LlvmBin`、`-GlslangExe`、`-Msys2Root`、`-WdkIncludeRoot`、`-PythonExe`、`-Jobs`、`-MesaArchiveUrl`、`-OutputDirectory`；`-Force` 清理本次选择的 DXVK clone/构建缓存或 Turnip 构建缓存；`-ForceMesaSource` 只重置 Mesa/Turnip 上游源码和 Turnip 构建缓存，不删除 DXVK clone；`-CleanMesaBuild` 只清理所选组件 build tree，默认增量编译并保留缓存。GPU 构建不运行独立测试套件。 |

`build-all.ps1` 将新构建或重新签名的 INF 统一标记为北京时间。DriverVer 版本仍遵循 WDK 的四段格式与每段小于 65535 的限制：例如北京时间 `2026-12-16 13:59:15` 写为 `12/16/2026,26.1216.1359.15`（年、月日、时分、秒）。三段形式 `26.1216.135915` 会把 `135915` 放进单个版本段，超过 WDK 允许值，Inf2Cat 会拒绝。

GPU 用户态和 KMD 构建均在 x64 Windows 11 上完成，不需要安装或启用 WSL、Ubuntu、Linux VM。请准备以下 Windows 依赖：

1. **Windows 11 SDK/WDK + Visual Studio Build Tools（用于链接回退、INF 与签名工具）**：安装与项目匹配的 Windows 11 SDK/WDK，确认 `C:\Program Files (x86)\Windows Kits\10\Include\<版本>\um/shared/km` 完整，并可找到 `ntddk.h`、`d3dkmthk.h`、`d3dkmdt.h`、`d3dukmdt.h`。KMD 主要由 llvm-mingw clang 编译；若未提供 `lld-link.exe`，才需要 Visual Studio ARM64 `link.exe`。`build-all.ps1` 还需 `Inf2Cat.exe`、`InfVerif.exe`、`MakeCat.exe`、`signtool.exe` 和 `msbuild.exe`。
2. **Python 3.11+ x64（python.org）**：安装后执行 `py -3 -m pip install --upgrade meson ninja mako pyyaml packaging ply`。建议勾选 Python 安装器的 PATH 选项；未加入 PATH 时脚本会尝试通过 `py.exe -3` 定位解释器，也可传 `-PythonExe` 完整路径。脚本会自动加入全局和用户级 `Scripts` 路径。
3. **Git for Windows**：安装并确保 `git.exe` 在 PATH 中。首次 DXVK 构建需访问 `anonymix007/dxvk` 的 `umd` 分支及其递归 Git submodule（`subprojects/dxbc-spirv`、Vulkan-Headers、SPIRV-Headers、DirectX headers、`libdisplay-info`）。脚本会自动递归初始化，不要手动使用普通的非 recursive clone。
4. **llvm-mingw Windows x86_64 主机发行包**：解压到例如 `D:\Tools\llvm-mingw`。`bin` 必须具有 `aarch64-w64-mingw32`、`x86_64-w64-mingw32`、`i686-w64-mingw32` 三套 clang/clang++/windres，以及 `llvm-ar.exe`、`llvm-strip.exe`。请下载 Windows x86_64 host 包，不要使用 Linux/Ubuntu 版压缩包。
5. **Windows glslang 命令行工具**：推荐通过 LunarG Vulkan SDK 安装，也可使用独立 Windows glslang binary。默认沿用原项目位置 `D:\Tools\glslang\bin\glslang.exe`（也可直接指定 Vulkan SDK 的 `glslangValidator.exe`），也可传 `-GlslangExe` 或设置 `ELISH_GLSLANG_EXE`。
6. **MSYS2（Windows 原生程序）**：DXVK-only 需要 `make.exe`、`sh.exe`、`head.exe`、`cp.exe`、`mkdir.exe`、`rm.exe`、`cygpath.exe`（由 `make`、`bash`、`coreutils` 包提供）；Turnip 另需要 `awk.exe`（由 `gawk` 提供）和 `sed.exe`。建议一次安装全部构建组件：`pacman -S --needed make bash coreutils sed gawk`。安装到 `C:\msys64`，打开 MSYS2 MSYS 终端执行 `pacman -Syu`，重开终端后安装上述包。构建脚本只调用 `C:\msys64\usr\bin` 下的 Windows `.exe`；MSYS2 不启动 Linux 内核，不是 WSL，也不需要 Ubuntu。
DXVK 子模块故障说明：`dxbc_signature.h` 位于 `subprojects/dxbc-spirv` Git submodule 内，不包含在普通浅克隆的主仓库工作树中。脚本首次克隆使用 `--recurse-submodules --shallow-submodules`；检测到已有 clone 时执行 `git submodule sync --recursive` 和 `git submodule update --init --recursive --force --depth 1`，并在补丁之前检查子模块目录及补丁目标文件。若 GitHub 网络或代理阻止子模块下载，脚本会在此步骤明确报错，不会继续进入 Python patcher 并产生 `FileNotFoundError`。手动修复时，在 `Sources\elish-gpu\out\dxvk-source` 目录执行 `git submodule update --init --recursive`。

7. **Windows 自带工具**：构建脚本只使用 `%SystemRoot%\System32\tar.exe`（Windows 自带 bsdtar）解压 Mesa `.tar.gz`；不会从 PATH 解析 MSYS2 GNU tar，避免 Windows 盘符被误认为远程主机。源码下载由 PowerShell `Invoke-WebRequest` 执行。

重要：`Install\build-all.ps1` 向 `build-mesa.ps1` 转交参数时使用 PowerShell Hashtable splatting（命名参数），不能改回数组 splatting；数组 splatting 会按位置绑定，曾把 `-Components` 错绑定为 `$LlvmBin`，生成 `C:\Windows\System32\-Components`。该错误不是系统 PATH 被修改。构建日志会显示 llvm-mingw 路径来源（`-LlvmBin`、`ELISH_LLVM_MINGW_BIN` 或默认值）。也可直接在总入口显式指定：`-LlvmBin 'D:\Tools\llvm-mingw\bin'`。

只有显式 `-BuildMesa` 才重建三架构 Turnip/DXVK；`-MesaComponents DXVK` 或 `Turnip` 只选定一个组件。源码与产物严格分离：Mesa/DXVK 上游源码位于 `Sources\elish-gpu\out\mesa-source` 与 `out\dxvk-source`；项目 overlay、补丁器与 D3D12 bridge 源码位于 `Sources\elish-gpu` 根目录的 `mesa-overlay`、`turnip-overlay`、`dxvk-overlay`、`d3d12-source`，vkd3d 上游 clone 与构建树位于 `out\d3d12`；构建树位于 `Sources\elish-gpu\out\turnip27-*`、`out\wgl27-*` 和 `out\dxvk-*`；最终用户态构建副本位于 `out\dxvk\{arm64,x64,x86}`；交叉文件、工具、归档、WDK 头分别位于 `out\crossfiles`、`out\host-tools`、`out\downloads`、`out\wdk-headers`；KMD 对象位于 `out\kmd\obj-arm64`。显式 `-ForceMesaSource` 会重置 Mesa 上游源码和 Turnip build tree；不应在日常构建中使用。

Turnip 的固定 Mesa 27 commit 为 `3b45ed48e81f5237e66199add1d4aaa25150e270`；构建将项目内 `mesa-overlay` 复制到隔离上游源码树，再运行 `apply_elish_mesa27.py` 与 `patch_elish_wddm_3gap.py`。补丁器对复用的源码树保持幂等；Windows shader-cache 分支按预处理边界规范化。DXVK-only 不下载或修改 Mesa/FD_WDDM 源码。源码归档 SHA256 在解压前校验，首次解压只使用 `%SystemRoot%\System32\tar.exe`。

### 使用 GitHub Actions 发布驱动 ZIP（当前暂未正式发布打包，请直接下载项目压缩包）

在 **Actions → elish 驱动 · 构建与发布 → Run workflow** 选择要编译的分支。更新日志可留空，多条用 `；` 分隔；标签留空会生成独立的 `elish-drivers-…` 标签，不影响 UEFI 发布。

工作流在 `windows-2022` 上调用同一个 `build-all.ps1` 编译 `Release|ARM64` 并测试签名。成功后，从 **Releases** 下载 `elish-drivers-arm64.zip` 和同名 `.sha256` 校验文件。可用 `Get-FileHash .\elish-drivers-arm64.zip -Algorithm SHA256` 核对摘要。

ZIP 仅含 `Platform\Drivers\`（01–16 号设备驱动及公开证书）和 `Install\tools\elish_ca.reg`，不是完整安装包。按下文安装时，把这两处文件覆盖到**同版本的完整项目目录**，继续使用项目里的 Kona 驱动、固件和安装脚本。每次构建使用新的临时测试签名证书，不属于微软生产签名；不要沿用上一次发布的证书。工作流不需要配置私钥 Secret，也不会将私钥打入 ZIP。

---

## 第三部分：制作全自动装机 PE 并全新安装 Windows 11

本仓库在 `Install\tools\` 下提供了全自动 PE 注入脚本（`startnet.cmd`、`auto_elish.cmd`、`elish_ca.reg`、`unattend.xml`），可在全新安装 Windows 11 时自动完成**测试 CA 证书注入、基础启动驱动注入、固件复制、无人值守应答与 UEFI 引导修复**。

### 准备并注入文件到 WinPE（`boot.wim`）

* 推荐使用无内置驱动版本[WinPE](https://drive.google.com/drive/folders/1-k4LwTuVw48e3Es_CIKPNf68CA9HXYRb)
* 可在这里下载[Windows 11 arm64](https://arkt-7.github.io/woawin/)安装镜像
* 刷入最新版本UEFI [Mu-elish.img](https://github.com/lgs3137/windows_oem_xiaomi_elish/releases)引导
* (可选)无需切换卡槽同时实现Android和UEFI引导可参考[kShimC4elish](https://github.com/lgs3137/kShimC4elish)

## Ubuntu（推荐）可刷入[Ubuntu CLI系统](https://github.com/lgs3137/xiaomi-elish-linux/releases)内置安装系统镜像工具包
* 确认你的`esp`分区挂载在`/boot`目录下，且剩余空间足够

```bash
# 创建 EFI 引导相关文件夹
sudo mkdir -p /boot/EFI/Microsoft/Boot /boot/Boot /boot/sources
```

### 1. 下载本项目并解压到 `/root`目录下, 如：`/root/windows_oem_xiaomi_elish`

### 2. 下载并解压提取[WinPE](https://drive.google.com/drive/folders/1-k4LwTuVw48e3Es_CIKPNf68CA9HXYRb)里`boot.wim`文件到 `/boot/sources` 目录下，如：`/boot/sources/boot.wim`

```bash
# 替换PE镜像启动脚本
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add /root/windows_oem_xiaomi_elish/Install/tools/startnet.cmd /Windows/System32/startnet.cmd"

# 插入PE镜像注入驱动脚本
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add /root/windows_oem_xiaomi_elish/Install/tools/auto_elish.cmd /Windows/System32/auto_elish.cmd"

# 删除PE镜像旧驱动目录
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="delete --recursive /windows_oem_xiaomi_elish" 2>/dev/null

# 插入PE镜像驱动目录
sudo wimlib-imagex update /boot/sources/boot.wim 1 --command="add /root/windows_oem_xiaomi_elish /windows_oem_xiaomi_elish"
```

### 3. 下载[Windows 11 arm64](https://arkt-7.github.io/woawin/)安装镜像esd或wim镜像文件到`/root`目录下，如：`/root/win11.26300.9974.esd`

* 确认平板的`win`分区路径，可执行 `fdisk -l /dev/sda` 查看，** 千万别搞错!千万别搞错!千万别搞错! **

* 确认win11镜像内的系统版本索引，可执行 `sudo wimlib-imagex info /root/win1126h2.esd` 查看，标准镜像一般有多个版本包含

### 4. 格式化win分区并释放Windows系统镜像
```bash
# 以 win11.26300.9974.esd 系统版本索引 2 为例、win 分区路径为 /dev/sda37

# 确保分区未挂载状态
sudo umount /dev/sda37 2>/dev/null

# 格式化 /dev/sda37 分区为NTFS格式，并命名为 Windows
sudo mkfs.ntfs -f -L Windows /dev/sda37

# 释放 win11.26300.9974.esd 镜像中索引 2 的系统版本到 /dev/sda37 分区
sudo wimlib-imagex apply /root/win11.26300.9974.esd 2 /dev/sda37
```

### 5. 创建系统引导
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

### 6. 重启系统，选择Windows 11引导，会自动开始进入WinPE系统，执行自动注入驱动，并修复下次引导进Windows系统分区。初始化安装系统`准备就绪`完成后会自动重启。

## Windows（可选）
在工作机以**管理员身份**打开 PowerShell / CMD（假设工作机上 `boot.wim` 位于 `D:\PE\boot.wim`，挂载目录为 `D:\PE\mount`）：

```bat
mkdir D:\PE\mount
dism /Mount-Wim /WimFile:D:\PE\boot.wim /index:1 /MountDir:D:\PE\mount
```

确认 `Install\tools\elish_ca.reg` 已生成后，执行以下复制操作：

1. 将 `Install\tools\startnet.cmd` 和 `Install\tools\auto_elish.cmd` 复制到 `D:\PE\mount\Windows\System32\`（覆盖原文件）。
2. 将整个 `windows_oem_xiaomi_elish` 项目文件夹复制到 PE 根目录 `D:\PE\mount\windows_oem_xiaomi_elish\`（确保包含 `Platform\` 和 `Install\tools\elish_ca.reg`、`Install\tools\unattend.xml`）。

保存并卸载 `boot.wim`：

```bat
dism /Unmount-Wim /MountDir:D:\PE\mount /Commit
```

### 2. 平板端分区并部署 Windows 11 镜像

1. **分区建议**：ESP 分区建议分配 **2GB**（最小 **1GB**），Windows 系统分区建议 **40GB+**。
2. 先在原有 PE 或系统下使用 Dism++ / `dism /Apply-Image` 将 Windows 11 ARM64 `install.wim` 释放到平板 Windows 分区。
3. 使用上面改造好的 `boot.wim` 启动平板进入 WinPE。

## PE 自动注入与首次开机

进入改造后的 WinPE 后，`startnet.cmd` 会自动拉起 `auto_elish.cmd` 并按顺序执行：
1. 在 PE 中 `drvload` 加载 `Platform\Kona` 驱动以识别平板存储与分区；
2. 挂载目标盘 `Windows\System32\config\SOFTWARE`，导入 `Install\tools\elish_ca.reg`（离线注入测试签名根证书）；
3. 使用目标盘自带 `dism.exe` 离线导入最小启动安全集（`Platform\Kona`、`13_elish-usb-inbox`、`14_elish-null`），避免外设/过滤驱动在 OOBE 阶段触发早期蓝屏；
4. 复制 `Platform\Extensions\Firmware\System32_drivers\*` 到目标盘 `Windows\System32\drivers\`，自动复制 `Install\tools\unattend.xml` 到 `Windows\Panther\unattend.xml`，并将整个 `windows_oem_xiaomi_elish` 项目复制到目标系统盘根目录（`C:\windows_oem_xiaomi_elish`）；
5. 在离线注册表 `RunOnce` 中注册首次登录自动执行任务，并修复 ESP 分区 UEFI BCD（开启 `testsigning on`、`nointegritychecks on`、`bootlog yes`、`bootstatuspolicy ignoreallfailures`、`recoveryenabled no`），随后自动重启。

重启后，系统会通过 `unattend.xml` 自动跳过联网验证并登录内置 `Administrator` 进入桌面；随后会自动弹出命令行运行 `C:\windows_oem_xiaomi_elish\Install\install-all.ps1 -AutoRebootSeconds 30` 安装全部剩余驱动，安装完成后给出 **30 秒倒计时自动重启**（期间按任意键或 `Ctrl+C` 可取消）。

