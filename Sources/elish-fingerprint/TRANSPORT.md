# elish 指纹主机协议与 FPC 适配边界

## 通用通道与生命周期

两种厂商共用 WBDI/WBF、TrEE 共享内存通道、SYSTEM 访问限制、真实 Keymaster/Gatekeeper 授权、可取消采集、WBF 用户记录和 PEP 电源租约。原生签名固件负责 SPI 和生物识别算法。不能把通用框架相同理解为硬件电气或 TA 包结构相同。

所有 TA 调用在 PASSIVE_LEVEL 并串行执行。共享消息、payload、指针偏移及大小均由内核实现限定，不接受用户指定物理地址。调用结束清理缓冲区；所有权不明或卸载失败时保留隔离，避免复用仍可能被安全世界引用的内存。

D0Entry 不同步调用 PEP/TrEE。首次业务请求在设备锁内完成 Keymaster 启动配置，再打开板级租约和相应 TA；D0Exit 取消并等待采集、关闭 TA、释放租约。初始化失败保留真实错误，后续请求可在依赖恢复后重试。

## Goodix

- gfenu 为 ELF32，命令头 128 字节、响应 64 字节，32 位 payload 地址位于请求 0。
- 原厂 Keymaster 请求 {0x205,2} 的完整 256 字节响应原样交给 Goodix class 2 / command 109，之后才初始化传感器。
- 采集由 TA 的 1016 队列驱动；状态 4 多调用一次，状态 5 保留返回缓冲区继续调用，最多额外 16 次。跨 WBDI 请求保留 QueuePending，活动采集每 100 ms 有界探测队列，避免仅轮询物理 IRQ 漏掉短脉冲。
- 保存、删除和枚举只操作独立 Windows 分组。WBF 保存模板引用及附加数据；原生模板由 TrEE 文件服务保存，完整图库同步时只删除该分组的孤立模板。
- 当前正式 TrEE 包位于 Platform/QCDX/TrEE，支持原生旧文件接口 10 与 GP 0x7000。其路径、内核句柄与初始化修正是重启持久化的必要部分。指纹清理不撤销这些修正。

## FPC 原厂接口核对

依据本机采集的 V816 vendor HAL：fingerprint.fpc.default.so，SHA-256 F4DC1503CD17907A45769AEADDF43810A544BB7B828C3DBAF34D3B93E96FA40A。以下为主机接口核对，不包含安全算法分析或授权校验修改。

| 原厂符号／地址 | elish 主机实现 |
| --- | --- |
| fpc_tac_transfer 0x3b4dc | 请求／响应各 64 字节；请求 0 为 payload 长度，4 为 32 位 DMA 地址，即使 fpcenu 为 ELF64 也保持此 ABI |
| fpc_tee_init_hw_auth 0x3b5dc | Keymaster 64 字节请求 {0x205,2,...0}、960 字节响应；响应 status、offset、length 位于 0/4/8。仅转发边界内的不透明切片到 route 3 / operation 5，长度 8、内容 12，使用后清理 |
| fpc_tee_sensor_init 0x3a208 | route 10 / operation 0，然后 5 深睡眠；不向 payload 8 写入 Goodix 风格时间戳 |
| fpc_tee_bio_init 0x3aac4；set_gid 0x3a47c | route 11 / operation 0；20 的 group 位于 8 |
| get_enrol_challenge 0x36338；authorize_enrol 0x363a8 | route 3 / 2，challenge 位于 8；3 / 3，HAT 长度位于 8、真实 HAT 位于 12。保留 challenge 与版本检查，TA 完成签名验证 |
| wait_finger_down 0x392bc；wait_finger_lost 0x3907c | route 10 / 3 或 2 武装，IRQ 后 11 确认事件；抬起还用 1 检查。正数为该接口的布尔结果，不统一当成失败 |
| capture_image 0x394ac（内部 0x39560） | worker 已完成按下等待，使用非等待布局：8=0、12=0、20=1；10 / 4。正数采集结果作为重扫，不作为有效采集令牌。下一次采集先等待抬起 |
| begin_enrol 0x3a538；enrol 0x3a58c；end_enrol 0x3a634 | 11 / 1、2、3；剩余数／finger ID 位于 8。enrol 的正数表示继续／质量状态，只有原厂完成返回 0 才完成采样 |
| identify 0x3a6a4；set_auth_challenge 0x362dc | challenge 在 8，11 / 4 的匹配 ID 在 8。原厂匹配完成返回 0 才使用 ID；正数不作为匹配，负数保留错误 |
| get_finger_ids 0x3a84c；delete_template 0x3a94c | 11 / 8：容量／计数在 8，ID 数组在 12；11 / 9：ID 在 8；仍限制计数、零 ID 和重复 ID |
| store_template_db_host 0x3694c；load_template_db_host 0x36de4 | 4 / 6 的数据库大小在 8；4 / 14 模式在 12、总长在 16；4 / 16、17 的块长在 8、数据在 12；4 / 15 关闭。最大块 0xfff90，附加容量 0x70；验证每次返回剩余长度，所有路径清理缓冲区 |
| set_active_group 0x3a4e4；load_instance_data 0x3aa70 | 数据库导入／空库之后执行 11 / 10、19，与原厂 set_active_group 调用顺序对应 |

修正前 FPC 的多数字段沿用了另一版结构的 16/24 偏移。当前改为上述 elish 原厂布局，并补齐原厂授权交接、IRQ 资格检查和抬起状态，不能据此宣称没有实机的 FPC 已通过 Hello。

FPC 数据库由 TA 导出，Windows 将其视为不透明内容，大小上限 8 MiB，放入对应的 WBF 记录。比较时仅导入 Windows 实际返回的候选记录；本地 finger ID 允许跨数据库重复，不用于单独关联用户。对比前后的图像状态、多候选切换以及重复录入策略仍需 FPC 实机验证。当前未实现原厂自适应模板更新；不发送 operation 5 更新模板。

## 电源核对及无法静态验收的部分

本机 Android DTS 的两个节点共用 GPIO23 / GPIO125，但 Goodix 接 L10A / 3.008 V，FPC 接 L4C / 1.8 V。PEP 使用不同的电源资源和复位时序，不能合并。FPC 复位高 0.2 ms、低 5.1 ms、高 5.1 ms 与 Xiaomi FPC Linux 驱动的最小等待相符；Windows 调度可能使等待更长，不能保证等于微秒标称值。

未获得 FPC1540 实机前，以下项目保留为未验收：

1. 实际供电电压、复位与 IRQ 的电平、短脉冲轮询是否遗漏，以及冷启动／关闭后的电气状态。
2. 此批次 fpcenu 的传感器初始化、校准和实例数据是否完整可用，TrEE 文件服务是否满足所有路径。
3. 原生授权交接、challenge/HAT 验证和采集在真实硬件上的返回值；正数采集／质量码当前保守映射为 Windows 重扫。
4. Hello 录入完成与取消重试、多个数据库逐个比较时的图像保留、相同手指重复录入／跨用户重复策略、错误手指拒绝和正确手指登录。
5. 删除与重新录入、系统重启后原模板识别、实际睡眠恢复、长时间采集取消与异常恢复。

这些限制是缺少实机证据，不以加载 TA、静态对照或构建成功代替。不得禁用原生令牌验证、制造成功状态或改用本地伪造匹配。

