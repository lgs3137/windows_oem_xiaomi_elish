# elish-gptguard — Xiaomi Pad 5 Pro UFS GPT Guard

## 1. 概述

小米平板 5 Pro（elish / SM8250）的 ARM64 WDM 磁盘类上层过滤驱动。检查发送至 UFS 的主 GPT 头写入，针对分区项仍位于 LBA 2、但头中 PartitionEntryLBA 被改成其他位置的特定情况，在请求的影子缓冲区中纠正起点并重算头 CRC。初始化只读取磁盘，不自动修复已损坏的 GPT。

## 2. 硬件与设备栈

- 服务：elish-gptguard，Boot Start；二进制由安装脚本以哈希文件名保存。
- 过滤器：DiskDrive 类 UpperFilters，安装脚本将本项放在 partmgr 之前，保留其他过滤器。
- 生效条件：BusTypeUfs、4096 字节逻辑扇区、主 GPT 位于 LBA 1、FirstUsableLBA 为 6、128 字节分区项及有效的头和分区项 CRC。
- 实机已检查 6 个 UFS LUN，分区项数量分别为 64、32、32、32、96、32。代码也检查 GPT 修订、范围及整数溢出。
- 管理接口：SYSTEM / 管理员可访问的控制设备，IOCTL 0x80002400 返回只读统计信息。

## 3. 实现原理

1. 加入磁盘设备栈后读取前 6 个扇区，校验 GPT 并缓存 LBA 2 至 5。
2. 对符合本机布局的主 GPT 头写入，验证当前请求或可信缓存中的分区项 CRC，再决定是否纠正起点。
3. 通过独立影子缓冲区和 MDL 下发修正，保留上层原始缓冲区；完成例程负责释放资源和 remove lock。
4. 分区项表发生写入时使缓存失效。缺少可靠数据、映射失败或不符合布局时放行并计数，避免猜测磁盘内容。

本驱动不会阻止所有 GPT 写入，不会修复备份 GPT，也不能替代分区备份。auto_elish.cmd 在平台驱动注入之后、目标 Windows 首次启动之前，调用 Platform/WinPE/stage-gptguard.cmd 配置离线 SYSTEM，因此第一次 Windows 启动即具备加载条件。当前 PE 本身没有启用该过滤器；不能把离线配置成功视为已经实测早期拦截，实际加载与保护范围以对应启动的服务及统计为准。

离线准备校验 Select/Default，并处理所有已有 ControlSetNNN；设置 Start=0、Type=1、ErrorControl=1、Group=Filter，清除该服务的 StartOverride，保留其他磁盘过滤器并将 elish-gptguard 放在 partmgr 之前。首启使用独立的 elish-gptguard-firstboot-{DriverVer}.sys，避免覆盖在线安装器选择的哈希文件。原始 SYSTEM 备份位于 Windows/System32/config/SYSTEM.elish-gptguard-before，重跑不覆盖；本次写入失败会尝试恢复本次操作前的完整 SYSTEM，失败则停止装机。该离线过程不需要 PE PowerShell 或 WMI。

## 4. 日志与调试

在平板管理员 PowerShell 中执行：

~~~powershell
.\install-all.ps1 -GptGuard Status
~~~

JSON 输出中检查 Driver.State、UpperFilters、Statistics.Attached、Statistics.Protected、Disks.CacheValid 和 Statistics.FailOpen。备份配置保存在 C:\ProgramData\Elish-GptGuard\previous.json。统计计数为 0 只表示尚未遇到对应写入，不代表已经实测拦截过真实磁盘故障。

## 5. 注意事项

不要手工追加 UpperFilters；顺序会改变过滤器的位置。回滚保留其他磁盘过滤器和当前加载的映像。首次安装、升级或回滚均需重启后复查。不要通过破坏真实 GPT 来验证本驱动。

## 6. 编译与签名

在项目根目录执行：

~~~powershell
.\build-all.ps1 -Only elish-gptguard
~~~

发布目录为 Platform\Drivers\elish-gptguard。OBJ、WDK 暂存和签名临时文件位于本驱动 out 下的独立构建目录，成功或失败退出时自动清理。驱动源码目录不保留独立测试程序。此前已使用实机 GPT 的只读快照检查 CRC、边界及影子缓冲区处理；没有通过改写真实分区表进行验证。

## 7. 远程安装与回滚

复制完整驱动包、Platform\Scripts 和根安装脚本到平板，保持相对路径：

~~~powershell
.\install-all.ps1 -GptGuard Stage -NoRebootPrompt
# 重启后
.\install-all.ps1 -GptGuard Status
# 如需回滚，执行后重启
.\install-all.ps1 -GptGuard Rollback -NoRebootPrompt
~~~

来源与许可见 NOTICE.md 和 LICENSE。

## 8. 离线安装回归测试

在开发机管理员 Windows PowerShell 中运行 `./Sources/elish-gptguard/tests/Test-OfflineProvisioning.ps1`。测试使用临时文件和人工构造的注册表 hive，覆盖 Default=2、所有控制集、过滤器保留与顺序、重复项、StartOverride、重跑、缺少 partmgr 和中途写入失败回滚。不会加载驱动、访问真实 GPT 或修改当前 SYSTEM/BCD；日志留在临时目录。这些测试不代替 ARM64 平板首次启动验证。
