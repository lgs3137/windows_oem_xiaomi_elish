# elish-fingerprint — Xiaomi Pad 5 Pro Windows Hello

## 1. 概述

为小米平板 5 Pro Wi-Fi（elish / SM8250）提供 Windows 11 ARM64 的 KMDF WBDI 设备、WBF 引擎和存储适配器。安全世界负责传感器 SPI、图像处理、匹配和授权验证；Windows 侧负责板级电源、可取消采集以及受系统保护的用户记录。

Goodix 实机已完成 Windows Hello 录入、正确手指登录、错误手指拒绝、删除、重新录入、两根手指登录、重启后原模板识别及 S0 睡眠恢复验收。录入末段可能需要重复按压。FPC1540 已按 elish 原厂 HAL 核对并补齐主机协议，但没有 FPC 实机，不能视为已通过录入或登录验收。FPC TA 在当前 Goodix 设备上加载成功也不能证明 FPC 传感器可用。

## 2. 硬件拓扑

| 项目 | Goodix | FPC1540 目标批次 |
| --- | --- | --- |
| 固件 | gfenu.qsee，ELF32 | fpcenu.qsee，ELF64 |
| IRQ / RESET | TLMM GPIO23 / GPIO125 | TLMM GPIO23 / GPIO125 |
| 电源 | L10A，3.008 V | L4C，1.8 V |
| 复位等待 | 低 3.2 ms → 高 3.2 ms | 高 0.2 ms → 低 5.1 ms → 高 5.1 ms |
| 原生协议 | gfenu 操作类与命令；IRQ 事件队列 | fpcenu route / operation；IRQ 有效性和抬起检查 |
| 模板归属 | 独立 Windows TA 分组及原生安全文件 | 每条 WBF 记录保存独立的原生不透明数据库 |
| 实机状态 | 完整生命周期已验证 | 协议与构建检查；完整硬件验收未完成 |

PEP 的指纹端点独占上述引脚和所选电源轨。SPI 始终由 QTEE 管理。

依赖正式 QCDX 中的 qcpep_8480、QcTrEE 及其平台服务；TrEE 包位于 Platform/QCDX/TrEE。现有 TrEE 2103.11 已包含原生文件服务初始化、旧接口与 GP 接口注册、路径和句柄兼容修正。

## 3. 实现原理与目录

| 文件 | 职责 |
| --- | --- |
| elish_device.c | WBDI 请求、SYSTEM 调用限制、异步采集、取消、录入与电源生命周期 |
| elish_board.c | 通过 PEP 取得电源／复位租约，活动采集时读取 IRQ |
| elish_qsee.c / elish_qseecom.c | 现有 TrEE 通道、低于 4 GiB 的共享缓冲区、缓存同步、固件校验与原生请求 |
| elish_auth.c / elish_credentials.c | 原厂 Keymaster 启动接口、真实授权材料交接，以及 SYSTEM LSA 私有安装凭据 |
| elish_goodix.c / goodix-qsee-proto.* | Goodix 初始化、连续 IRQ 事件、录入、匹配、保存与 Windows 分组同步 |
| elish_fpc.c | FPC 原厂数据布局、授权交接、抬起／按下确认、录入与数据库导入导出 |
| elish_fingerprint_engine.c | WBF 采集令牌、模板封装、提交重试、系统 CNG 摘要及 Windows 附加数据 |
| elish_storage.c | 复用系统存储适配器；完整数据库打开／成功删除后同步原生图库 |
| firmware/ | 四个已预处理的 QSEECOM 输入及厂商安全补丁日期元数据 |
| tools/bin/ | 可复用的最终静态库与签名 DLL；完整安装包由根脚本发布 |

D0Entry 只恢复本设备的软件状态。跨设备初始化延迟到受设备锁保护的业务请求；D0Exit 取消并等待采集工作项，再关闭 TA 与板级租约。Goodix 图库同步只针对完整 Windows 数据库及独立 Windows 分组，不使用按用户筛选的候选列表删除模板。FPC 的本地指纹 ID 可以在不同数据库中重复，必须连同对应 WBF 数据库比较。

详细协议与 FPC 待验证项见 [TRANSPORT.md](TRANSPORT.md)。

## 4. 日志与状态检查

使用设备管理器和 Windows 事件查看器的 Microsoft-Windows-Biometrics/Operational。

~~~powershell
.\install-all.ps1 -Fingerprint Status
Get-PnpDevice -Class Biometric | Format-Table Status,FriendlyName,InstanceId
Get-Service WbioSrvc
~~~

状态命令显示实际设备、已持久化的 FingerprintVendor 和 WBF 服务。排错资料应仅保留状态和系统错误，不导出 PIN、安装凭据、HAT、模板或原始图像。

## 5. 注意事项与适配范围

- 首次绑定必须明确指定实际传感器 Goodix 或 Fpc；未知时只暂存包。升级不指定厂商时沿用设备已有值；INF 不再默认选择 Goodix。不要以面板供应商推断或在当前 Goodix 实机上强选 Fpc。
- FPC 无实机的未决项包括 L4C 和引脚实测、IRQ 脉冲轮询可靠性、传感器校准／实例数据是否完整、采集质量与录入进度、多数据库比较及重复手指策略、删除、断电重启和睡眠恢复。当前仅按原厂接口实现，失败时保留真实错误，不用本地结果替代认证。完整清单及依据见 TRANSPORT.md。
- FPC 不提供按压指纹键从睡眠中直接唤醒系统的保证；当前 Goodix 已验证的是系统唤醒后指纹可用。PEP 没有为此改写 GPIO 控制器的中断或唤醒寄存器。
- 包升级和回退均保留 WBF 数据库及 LSA 凭据。更改硬件厂商需要先禁用并重启；原厂商模板不能迁移为另一厂商模板。不要靠删除现有模板解决恢复故障。
- 四个 .qsee 已完成一次性预处理，构建直接使用。

## 6. 构建与签名

在已配置 WDK、MSBuild、签名证书的项目 PowerShell 中执行：

~~~powershell
.\build-all.ps1 -Only elish-fingerprint
~~~

默认整项目构建同样包含指纹。根脚本按 backend → engine/storage → device 顺序构建，并为本轮统一生成与其他驱动相同格式的 DriverVer。完整包发布到 Platform/Drivers/elish-fingerprint，包含 SYS、两个 DLL、INF、CAT 和四个 .qsee；对 SYS/DLL 签名，对 INF 与全部载荷验证 CAT 成员关系。不生成额外的文件哈希清单。源码 firmware/vendor-metadata.json 仅保存固件格式、硬件选择说明与 Keymaster 所需厂商安全补丁日期及来源，不承担包文件校验。

可用 -Only elish-fingerprint-backend 或 -Only elish-fingerprint-engine 单独更新最终组件；发布完整包仍使用上面的完整目标。OBJ、PDB、导入库、MSBuild 跟踪、临时环境和签名暂存都进入 Sources/elish-fingerprint/out 的本轮独立目录，成功或失败后自动清除。tools/bin 内是下一阶段输入的最终组件，不属于待清理的构建中间文件。

## 7. 安装、首次装机与验收

在平板 Windows 的项目副本执行：

~~~powershell
# 首次绑定：仅使用已确认的硬件厂商
.\install-all.ps1 -Fingerprint Stage -FingerprintVendor Goodix -NoRebootPrompt
# FPC1540 批次：将 Goodix 改为 Fpc（该分支仍需实机验收）

# 已安装设备：自动保留已选择的厂商；原子更新后重启
.\install-all.ps1 -Fingerprint Stage -AutoRebootSeconds 30
# 仅暂存，不创建节点或改变硬件选择
.\install-all.ps1 -Fingerprint Stage -StageOnly
# 禁用设备，保留模板与凭据
.\install-all.ps1 -Fingerprint Rollback -NoRebootPrompt
~~~

整项目 install-all.ps1 在其他驱动和 QCDX/CDSP 之后最后处理指纹；可用 -FingerprintVendor Goodix/Fpc 明确硬件，或 -FingerprintVendor Skip 只暂存。安装前核对可信 CAT 签名，确认 PEP、TrEE 已运行。首次绑定不预先暂存 INF：先建立唯一 ROOT\ELISH_FINGERPRINT 节点并保存已确认的厂商，再用 INSTALL_AS_SET 将整个包排队到下次重启。升级同样延迟，不执行实时 /install、/restart-device，也不覆盖正在使用的引擎和固件；重启前新节点尚未绑定属于预期状态。

StageOnly 暂存过同版本包时，通过 INF 判断是否已经暂存，只删除尚未绑定的暂存副本，再安排延迟安装，不强制删除使用中的包。无根设备却存在其他版本的历史指纹包时会报错停止指纹操作，避免注册节点时意外绑定历史驱动。已绑定的相同包保留。Rollback 禁用的根设备只在重启后通过一次性启动任务重新启用，成功后任务自行删除；再次 Rollback 会撤销该任务。正常首次安装不创建此任务，也未增加通用开机重检。

整项目安装中的指纹异常会显示错误并追加到 `%ProgramData%/Elish-Fingerprint/install-errors.log`，不阻止其他驱动结果和结尾重启流程；之后可单独重试 `-Fingerprint Stage -FingerprintVendor Goodix`，按真实硬件替换厂商。单独指纹维护命令仍返回实际错误。

`auto_elish.cmd` 依次取命令行参数 `Goodix`/`Fpc`/`Skip`、`Platform/WinPE/fingerprint-vendor.txt`（纯 ASCII 文本，第一行单个词；仓库默认 `Goodix`，FPC1540 批次改为 `Fpc`，仅暂存改为 `Skip`；非法值直接报错退出）或缺省 `Skip`，把结果通过首次登录项传给 `install-all.ps1 -FirstBoot -FingerprintVendor ...`。该文件随 `Platform\WinPE` 复制到 `C:\windows_oem_xiaomi_elish\Platform\WinPE\fingerprint-vendor.txt`，Windows 中未显式指定厂商时也会读取它。首次登录只运行一次，在其他驱动处理后排队指纹安装并安排一次重启，重启后由 PnP 完成绑定，不再重复执行脚本。`Skip` 场景以后在 Windows 用 `.\install-all.ps1 -Fingerprint Stage -FingerprintVendor Goodix`（或 `Fpc`）明确选型即可，无需重装；已绑定厂商需更换时先 `-Fingerprint Rollback` 并重启。格式、优先级与更换步骤详见 [WinPE 说明](../../Platform/WinPE/README.md)。安装日志位于 `C:\windows_oem_xiaomi_elish\elish_firstboot.log`（前台窗口同步显示）。

开发机可在全新 Windows PowerShell 进程运行 `./Sources/elish-fingerprint/tests/Test-DeferredInstallation.ps1`：模拟 PnP、驱动存储、注册表和任务计划调用，覆盖首次绑定、已暂存包、升级、依赖缺失、禁用节点、回退和整套安装中的非阻断错误处理，不操作真实指纹硬件。
