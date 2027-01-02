# elish WinPE 首次装机

按[根目录安装指南](../../README.md#第三部分制作全自动装机-pe-并全新安装-windows-11)准备 ARM64 WinPE 与已应用的 Windows 镜像。请确认目标 Windows 分区和 EFI 分区，先备份现有系统。

## 1. 放入 PE 的文件

- `startnet.cmd`、`auto_elish.cmd` 放入 `boot.wim` 的 `Windows\System32`（PE 执行的是镜像内这两个文件，`Platform\WinPE` 下的同名副本只是发布源）。
- 在 WinPE 可见的 `X:\windows_oem_xiaomi_elish` 下放置：根目录 `install-all.ps1`、`Platform\driver-order.txt`、`Platform\WinPE\`（`fingerprint-vendor.txt`、`state\startup.state`、`state\compute.state`、`elish_ca.reg`、`elish_ca_pe.reg`、`stage-gptguard.cmd`、`unattend.xml`）以及同批次的 `Platform\Drivers`（含 `ElishTestDriverCert.cer` 与 `elish-gptguard`）、`Platform\Kona`、`Platform\QCDX`（含 `TrEE`）、`Platform\Scripts`。不再单独复制 `Platform/TrEE`。
- 发布包 `windows_oem_xiaomi_elish.zip`（由 `.\build-all.ps1 -Pack` 生成）内根目录为 `Mu-elish.img` 与 `Mu-elish.img.sha256`，子目录 `windows_oem_xiaomi_elish\` 即本负载目录的完整副本（`install-all.ps1` 与 `Platform\`，其中的 `Platform\WinPE\state\` 已包含两个状态文件）。把该子目录整体复制为 PE 的 `X:\windows_oem_xiaomi_elish` 即可。**修改脚本、`fingerprint-vendor.txt` 或 `state` 文件后必须重新写入 `boot.wim` 与负载目录**，否则 PE 仍会执行镜像内的旧副本。

## 2. 指纹厂商配置：`Platform\WinPE\fingerprint-vendor.txt`

**文件格式**：纯 ASCII 文本，第一行只写一个单词，建议 CRLF 结尾、无 BOM、无多余行。`auto_elish.cmd` 读取第一行的第一个词；`install-all.ps1` 读取时会去掉 UTF-8 BOM 并去除首尾空白。

| 取值 | 含义与后续行为 |
| --- | --- |
| `Goodix` | 该机为 Goodix 传感器（`FingerprintVendor`=1，`gfenu` TA，PM8150 L10A 3.008 V）。仓库随附默认值为 `Goodix`，已在本机实机验证录入/解锁/重启恢复。 |
| `Fpc` | 该机为 FPC1540（`FingerprintVendor`=2，`fpcenu` TA，PM8150A L4C 1.8 V）。FPC1540 批次在制作 PE 前把文件改成 `Fpc`。 |
| `Skip` | 只在 DriverStore 暂存指纹包，不选择厂商、不创建绑定。以后在 Windows 中明确选型即可，无需重装：`.\install-all.ps1 -Fingerprint Stage -FingerprintVendor Goodix`（或 `Fpc`）。 |

**取值优先级**（从高到低）：

1. 命令行参数：在 PE 命令提示符手动执行 `auto_elish.cmd Goodix`、`auto_elish.cmd Fpc` 或 `auto_elish.cmd Skip`；
2. `Platform\WinPE\fingerprint-vendor.txt` 第一行第一个词；
3. 文件缺失或为空 → `Skip`。

若最终值不是 `Goodix`/`Fpc`/`Skip`（例如拼写错误、带中文标点），`auto_elish.cmd` 直接打印 `[ERROR] Invalid fingerprint configuration ...` 并 `exit /b 1`，**不会**停在交互提示，也不会继续注入。

**更换厂商**：

- 装机前：编辑该文件（例如把 `Goodix` 改为 `Fpc`），再重新制作 `boot.wim`。
- 已装机系统：首次启动完成、传感器尚未绑定时，可用 `.\install-all.ps1 -Fingerprint Stage -FingerprintVendor Goodix`（或 `Fpc`）重新选型并排队；如果已经绑定过其他厂商，必须先 `.\install-all.ps1 -Fingerprint Rollback` 并重启，详见 [指纹说明](../../Sources/elish-fingerprint/README.md)。

## 3. CDSP 状态种子：`Platform\WinPE\state\`

该目录**不是**临时文件或缓存，而是 `elish-npu` 驱动首次上电所需的持久状态令牌的预置副本，两个文件都必须保留并随 PE 负载分发。

| 文件 | 内容（必须完全一致） | PE 复制到 | 驱动含义 |
| --- | --- | --- | --- |
| `startup.state` | 4 字节小端 DWORD `02 00 00 00`（值 2） | `目标系统\Windows\System32\drivers\elish-npu\startup.state` | CDSP 启动令牌。`0`=解除/中断，`1`=单次尝试（手动试验），`2`=持久武装。`elish-npu` 的 `DriverEntry` 读取它，值为 2 才会自动启动 Hexagon 698 DSP；绑定后的成功启动会把它保持为 2。 |
| `compute.state` | 4 字节小端 DWORD `02 00 00 00`（值 2） | `目标系统\Windows\System32\drivers\elish-npu\compute.state` | 计算子设备令牌。`elish-npu` 的 `ReportComputeChild` 只有在值为 2（自动持久）或 1（手动尝试）时才枚举 `ELISHCDSP\HVX698`，PnP 再绑定 `elish-hvx` 供 DirectML/Windows ML 使用。缺失或为 0 时不会出现 HVX 子设备。 |

**为什么放在 PE 里预置**：首次启动脚本只运行一次。如果等首次登录后再写令牌，CDSP 已经启动完成，HVX 子设备要再重启一次才会枚举；PE 在注入 NPU 包之后、首次启动之前把两个文件写入目标 `drivers\elish-npu\`，首次启动即可直接武装并在本次启动后枚举 HVX。若目标目录不存在，PE 会先创建再复制，复制失败会中止装机并写入日志。

**首次启动的兜底**：前台脚本的 `Install-ElishMl` 在 CDSP 已绑定就绪的分支里会检查这两个文件，缺失或不是 4 字节值 2 时自动补写为 2；但已经启动中的 CDSP 仍需要结尾那一次重启才会枚举 HVX。

**误删后的现象与恢复**：删除 `Platform\WinPE\state\*.state` 后重新装机，WinPE 会跳过预置，首启后表现为 NPU 设备存在、但设备管理器没有 `Qualcomm Hexagon 698 HVX`、`elish-hvx` 服务不存在（本次实测即如此）。不需要重装，在 Windows 管理员 PowerShell 中写回两个文件并重启即可：

```powershell
$d = 'C:\Windows\System32\drivers\elish-npu'
New-Item -ItemType Directory -Path $d -Force | Out-Null
[IO.File]::WriteAllBytes("$d\startup.state", [BitConverter]::GetBytes([uint32]2))
[IO.File]::WriteAllBytes("$d\compute.state", [BitConverter]::GetBytes([uint32]2))
Restart-Computer
```

注意必须写入 **4 字节二进制 DWORD 2**（可用 `Format-Hex` 确认是 `02 00 00 00`），不能用记事本把文本 “2” 存进文件。恢复后 `Get-PnpDevice | Where-Object InstanceId -like 'ELISHCDSP*'` 应能看到 `ELISHCDSP\HVX698\...` 且 `elish-hvx` 为 Running。`-Qcdx NpuOff` / 卸载 NPU 时驱动会把令牌改写为 0，属于正常解除。

## 4. PE 执行流程

- `startnet.cmd` 初始化 PE 后调用 `auto_elish.cmd`，全程无交互；PE 阶段失败会停在 `pause` 保留现场，不再自动退出。PE 先尝试 `Storage` 组的 `qcscm`；若 Windows 卷尚不可见，加载 `Platform` 组并再次扫描。目标卷必须包含 `SYSTEM` 配置单元和 `winload.efi`。
- **日志位置（全部在目标系统盘的 `windows_oem_xiaomi_elish` 目录，不写系统盘根目录）**：PE 早期的发现过程记录在 `X:\windows_oem_xiaomi_elish\elish-winpe.log`；识别到 Windows 卷后立即创建 `%WINDRIVE%\windows_oem_xiaomi_elish`，把发现日志另存为 `elish-winpe.log`，并从 `elish_install.log` 开始记录整个注入与部署流程（开头附发现日志内容）。DISM 详细日志写到 `elish_dism.log`，DISM 暂存目录为 `dism-scratch`（都在同一目录下）。PE 未找到系统卷时只能在 PE 内存盘保留 `%TEMP%` / `X:` 日志，此时不会写任何目标盘根目录文件。
- **证书与信任**：PE 先加载目标 `SOFTWARE` 配置单元导入 `elish_ca.reg`（把测试证书加入目标系统的 Root 与 TrustedPublisher，供首次启动使用）；随后用 `reg import` 导入 `elish_ca_pe.reg` 把同一证书写入 **运行中 WinPE 自身** 的 `HKLM\SOFTWARE\Microsoft\SystemCertificates`（并用 `certutil -addstore -f` 作为补充）。DISM 离线注入按运行中 WinPE 的信任状态写入每个包的 `SignerScore`，目标是直接记录为 Authenticode。注意：部分精简 WinPE 上这一步可能仍不生效（离线包继续被记成 `0x80000000` Unsigned），此时无竞争的驱动仍能绑定，但 QCDX 会输给收件箱 `display.inf`、磁吸键盘会输给 `input.inf`；因此首次启动脚本还会无条件检查并在线重导这两个包（见第 5 节），实测可靠。
- **离线注入**：按 `driver-order.txt` 精确匹配阶段名（`delims=,` 取前两列；`#` 注释、BOM、空行不会被当成包路径），用 WinPE 的 DISM（`/Add-Driver /Recurse /ForceUnsigned`）把 `Storage`、`Platform`、`Early`、`Native`、`Offline` 全部阶段的驱动包注入目标 DriverStore：Storage/Platform/Early（qcscm、平台 provider、USB 收件箱）、Native（电源、WLAN、电池、背光、触摸、键盘、音频、传感器）、Offline（GPS、手电筒、相机、指纹、QCDX GPU/NPU/HVX）。注入前检查包目录存在；失败时报告包名、DISM 返回码与 `elish_dism.log` 路径并停止。
- **状态种子**：注入 NPU 包后，把 `Platform\WinPE\state\startup.state`、`compute.state` 复制到目标 `Windows\System32\drivers\elish-npu\`（见第 3 节）。
- **GPT Guard**：调用随包 `stage-gptguard.cmd`。它只用 PE 原生命令，把已签名的 GPT Guard 复制为 `Windows/System32/drivers/elish-gptguard-firstboot-{DriverVer}.sys`，加载目标 `SYSTEM`，校验 `Select/Default` 对应控制集，并在所有已有 `ControlSetNNN` 中设置 Boot Start 服务、清除 StartOverride、将其放在 `partmgr` 之前，保留其他过滤器及顺序；配置立即读回核对，失败会尝试恢复修改前的 SYSTEM。原始备份为 `Windows/System32/config/SYSTEM.elish-gptguard-before`，重跑不覆盖；需要撤销时在 PE 中确认目标 SYSTEM 未加载后用该备份恢复（同时撤销备份之后的 SYSTEM 变更）。不要在 PE 中热挂接磁盘过滤器。
- **负载复制**：`install-all.ps1`、`driver-order.txt` 复制到 `%WINDRIVE%\windows_oem_xiaomi_elish\`，`Platform\{Drivers,Kona,QCDX,Scripts,WinPE}` 复制到其 `Platform\` 下，`unattend.xml` 写入目标 `Windows\Panther\`。
- **Specialize.xml**：PE 删除目标镜像 `Specialize.xml` 中含 `SpBcd` 的整个 `<imaging>` 块（PowerShell `XmlDocument` 优先，缺 PowerShell 时用 `cscript` + `MSXML`），删除后再检查 `spbcd` 残留，残留时记录警告；`unattend.xml` 的首次登录命令改用在线 `bcdedit` 重新打开 testsigning / nointegritychecks，作为第二层保护。
- **BCD 与首次登录项**：自动选择可用盘符挂载 ESP 并执行 `bcdboot`；在 ESP 的 BCD 中设置 `timeout=0`、`testsigning on`、`nointegritychecks on`、`bootlog yes`、`bootstatuspolicy ignoreallfailures`、`recoveryenabled no`。随后在目标系统写入**单次** `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\RunOnce\ElishAutoInstallDrivers`，命令为 `"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -WindowStyle Maximized -File "C:\windows_oem_xiaomi_elish\install-all.ps1" -FirstBoot -NoRebootPrompt -FingerprintVendor <值> -AutoRebootSeconds 30`（盘符由 PE 检测到的 `%WINDRIVE%` 在写入时展开为字面路径）。**不能写 `%SystemRoot%`/`%SystemDrive%` 等环境变量**：RunOnce 直接以 CreateProcess 语义启动命令，不会像 `cmd.exe` 那样展开变量，写了会导致首次登录什么都不执行（只会看到 `unattend.xml` 首次登录命令的 PowerShell 窗口一闪）。RunOnce 在启动命令时即被 Windows 消费，因此任何失败都不会形成重启循环。完成后自动重启进入 Windows。

## 5. 首次登录：前台窗口单次运行

- **前台可见**：RunOnce 以 `-WindowStyle Maximized` 直接启动安装器（不使用 `-NoExit`，以免失败时 `exit` 直接关窗）。首次登录后桌面出现最大化的 PowerShell 安装窗口，标题为“Elish 首次启动驱动与固件安装（请勿关闭或操作设备）”，窗口内以中文显示阶段进度并提示不要关闭、重启或操作设备；成功后脚本在窗口内显示 30 秒重启倒计时（倒数结束由强制重启关闭窗口）。若 RunOnce 进程没有管理员令牌（`unattend.xml` 让内置 Administrator 走审批模式），脚本会再打开一个最大化的提权窗口（`-ElevatedChild`）并在其中继续。
- **失败不闪退**：顶层 `trap` 会打印红色 `[失败]`、堆栈与日志路径，追加到 `elish_firstboot.log`，并仅在真实交互控制台（`ConsoleHost` 且标准输入未被重定向）等待回车后退出；通过 SSH 等自动化方式调用不会阻塞。失败时**不会**安排自动重启。
- **日志**：脚本开头用 `Start-Transcript` 把窗口全部输出（含 pnputil/bcdedit 等原生命令输出）追加到 `C:\windows_oem_xiaomi_elish\elish_firstboot.log`，不论进程是否经过提权都一定落盘。
- 脚本开始即清除任何残留的 `Run`/`RunOnce` 登记，然后：
  1. 把早于驱动签名证书有效期（新装镜像可能停在 2024 年，而测试证书 2026-12 才生效）的系统时钟临时调整到证书生效后的有效区间；联网时间同步和 `elish-rtc` 之后会校正真实时间。
  2. 在线 `bcdedit` 再次确认 `testsigning on` 与 `nointegritychecks on`。
  3. 导入测试证书并执行 `Invoke-ElishQcdx -Phase Check` 校验 QCDX 签名与 GPU 版本。
  4. 等待离线注入的平台服务就绪（最长 120 秒，缺失只记录错误不中断）；用 `Get-WindowsDriver -Online` 缓存核对每个 `Native` 包已在 DriverStore（缺失才回退 pnputil）；核对 GPT Guard 离线准备是否完整（缺失才回退在线 `Install-ElishGptGuard -Action Stage`）。对 `elish-keyboard` 以及初次绑定阶段的 `qcdx8280.inf`：用 `Get-WindowsDriver -Online` 找到对应发布包（`oemXX.inf`；`qcdx8280.inf` 在 `DriverDatabase` 注册表里没有可用键，必须用该 API），不带 `/force` 执行 `pnputil /delete-driver` 删除未占用的离线副本，再 `pnputil /add-driver <inf> /install` 在线重新导入，使签名评分变为 Authenticode（`0x0F000000`），从而胜过 `input.inf` / `display.inf`。若包正在使用中（删除返回非 0）则静默保留；`elish-keyboard` 过滤服务已在运行时直接跳过；QCDX 初绑后再次查询 `ACPI\QCOM253A\0` 必须为 `QCDX` 且错误码 0，否则报错并提示查看 `setupapi.dev.log`。
  5. 只执行无法离线完成的运行时步骤：创建 `ROOT\ELISH_GPS`、`ROOT\ELISH_TORCH`、相机与指纹根设备节点，配置 `elish-otg`、`elish-rtc` 辅助服务，设置相机服务映像与 SMMU 路由，执行 QCDX/CDSP 注册表检查与修正（离线注入的 GPU/NPU/HVX 已由 PnP 绑定，`Install-ElishMl` 就绪时直接跳过并补齐第 3 节的两个状态令牌；QCDX 首次绑定后修正 `PortableOperatingSystem=0`；已绑定时走 `Set-ElishNextGpu` 仅复核并选定 KMD 映像），最后处理指纹（写入 `FingerprintVendor` 并用 `INSTALL_AS_SET` 排队整个包）。相机/GPT Guard/QCDX/指纹各阶段失败只记录错误并继续。
  6. 结束时只安排**一次**自动重启（`shutdown /r /t 30 /f`），窗口内每秒倒计时并每 5 秒打印提示，让指纹包、相机节点等延迟绑定项生效；不会再次登记自身，也不会因为某项未就绪而反复重启。失败时窗口保留红色错误、**不安排**自动重启，交互式控制台会等待回车再关闭（SSH 等重定向输入不阻塞）。脚本可安全重复执行，已绑定的包与运行中的服务会保留。
- **指纹与 `Skip`**：RunOnce 传入的 `-FingerprintVendor` 来自 `fingerprint-vendor.txt`（见第 2 节）。`Skip` 只暂存指纹包；以后可在 Windows 内用 `.\install-all.ps1 -Fingerprint Stage -FingerprintVendor Goodix`（或 `Fpc`）明确选型并排队。
- **离线注入与运行时注册的边界**：`DISM /Add-Driver` 能把 INF、SYS、固件与 INF 声明的服务写入 DriverStore，并让 PnP 在首次启动时自动绑定 ACPI/PCI/USB 设备（存储、平台、板卡、GPU、NPU、TrEE、HVX 等）。挂在 `ROOT\` 下的软件设备（GPS、手电筒、相机桥接/AVStream、指纹）、HSM SMMU 路由表以及依赖设备实例号的服务映像选择无法由 DISM 生成，仍由首次登录脚本通过 SetupDi / 注册表完成，这也是保留一次首次登录运行的原因。

## 6. 日志与状态文件一览

所有 PE 与首次启动日志都位于目标系统盘的 `windows_oem_xiaomi_elish` 目录（`X:\windows_oem_xiaomi_elish` 仅存在于当前 PE 会话）：

| 文件 | 位置 | 写入阶段 | 内容 |
| --- | --- | --- | --- |
| `elish-winpe.log` | `X:\windows_oem_xiaomi_elish\`，另存副本 `C:\windows_oem_xiaomi_elish\elish-winpe.log` | PE 早期 | UFS 发现、指纹配置、drvload 加载结果、storufs 缺失提示 |
| `elish_install.log` | `C:\windows_oem_xiaomi_elish\elish_install.log` | PE 注入与部署全程 | 证书导入、逐个包的 DISM 返回码、NPU 种子复制、GPT Guard、Specialize.xml、bcdboot/BCD、RunOnce 注册 |
| `elish_dism.log` | `C:\windows_oem_xiaomi_elish\elish_dism.log` | PE | DISM `/Add-Driver` 详细日志 |
| `elish_firstboot.log` | `C:\windows_oem_xiaomi_elish\elish_firstboot.log` | Windows 首次登录（前台脚本） | `Start-Transcript` 完整记录，追加写入 |
| `dism-scratch\` | `C:\windows_oem_xiaomi_elish\dism-scratch\` | PE | DISM 临时目录，装机完成后可删除 |
| `errors.log`、`last-pass.txt` | `C:\ProgramData\Elish-Install\` | Windows 首次登录 | 非阻断子系统错误与完成时间戳 |
| `install-errors.log` | `C:\ProgramData\Elish-Fingerprint\` | Windows 首次登录 | 指纹安装错误 |

旧版脚本曾把 `elish_install.log`/`elish_firstboot.log` 写到系统盘根目录或 PE 内存盘；升级到本版本后这些位置不再产生文件，如系统盘根目录留有旧的 `elish_*.log` 可自行删除。

## 7. 排错要点

- **Windows 首次启动后 GPU/键盘未加载**：先看 `C:\Windows\INF\setupapi.dev.log` 中对应设备的 `Driver Rank`/`Signer Score`。若 QCDX 或键盘包显示 `Unsigned` 且 `Outranked`，说明离线注入时未取得签名评分（PE 虽已导入 `elish_ca_pe.reg`，部分 WinPE 上 DISM 仍可能记为 Unsigned）。首启脚本会用 `Get-WindowsDriver -Online` 找到并重导这两个包；只要首启脚本运行过就会自动修复。也可在 Windows 中手动执行 `pnputil /delete-driver oemXX.inf`（确认未被占用）后重新 `pnputil /add-driver <inf> /install`，完整步骤见[补救办法](../../README.md#首次启动脚本失败或报错的补救办法)。
- **NPU 正常但无 HVX 子设备**：见第 3 节，检查 `C:\Windows\System32\drivers\elish-npu\startup.state`、`compute.state` 是否为 4 字节值 2，补写后重启。
- **指纹未工作**：确认 `fingerprint-vendor.txt` 与真实硬件一致（可在 Windows 查看 `HKLM\SYSTEM\CurrentControlSet\Enum\ROOT\ELISH_FINGERPRINT\0000\Device Parameters\FingerprintVendor`：1=Goodix、2=Fpc），或先 `Skip` 后在 Windows 内明确选型。
- **PE 阶段失败**：窗口停在 `pause`，按屏幕上的包名/返回码查看 `C:\windows_oem_xiaomi_elish\elish_dism.log` 与 `elish_install.log`；未识别到 Windows 卷时查看 `X:\windows_oem_xiaomi_elish\elish-winpe.log`。
- **首次登录没有运行脚本 / 只看到蓝屏终端一闪**：通常是旧版 RunOnce 命令里用了 `%SystemRoot%` 等环境变量（RunOnce 不展开），只看到 `unattend.xml` 首次登录命令的 PowerShell 闪窗。确认 `C:\windows_oem_xiaomi_elish\elish_install.log` 含 `RunOnce command:` 行且为字面 `C:\...` 路径；在 Windows 管理员 PowerShell 中以字面路径重新登记 `RunOnce\ElishAutoInstallDrivers` 并重启，或直接手动执行第 5 节命令。详细步骤见[根目录安装指南的补救办法](../../README.md#首次启动脚本失败或报错的补救办法)。
- **日志里出现黄色 `警告: Package oemXX.inf ... is in use ...`**：旧版脚本会尝试删除正在使用的键盘包；新版对在用包静默保留并在过滤服务运行中时跳过修复，不再出现该警告。旧版遗留无需处理。
- **首次登录脚本失败**：窗口保留红色错误并等待回车、不会自动重启，日志在 `C:\windows_oem_xiaomi_elish\elish_firstboot.log` 与 `%ProgramData%\Elish-Install\errors.log`；按[补救办法](../../README.md#首次启动脚本失败或报错的补救办法)手动重跑 `install-all.ps1 -FirstBoot ...` 即可（幂等）。
