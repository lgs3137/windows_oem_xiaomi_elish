# elish-npu — Xiaomi Pad 5 Pro NPU (Hexagon 698 CDSP / HVX)

## 1. 概述
小米平板 5 Pro（elish，SM8250 系列）在 Windows 11 ARM64 上通过原生 ACPI 节点启动 Qualcomm Hexagon 698 计算 DSP。父驱动管理固件、供电和 FastRPC，计算子设备向 Windows 提供独立的 NPU 适配器。应用可使用 `\\.\cdsprpc`、Windows ML 自定义算子，或在 DXCore 枚举到的 NPU 上创建 D3D12 和 DirectML 设备。

驱动使用 Hexagon v66 标量指令和 128 字节 HVX 向量指令。Windows 端负责形状校验、数据重排、分块和部分结果合并。各算子使用的计算路径见第 3 节。

## 2. 硬件拓扑
- **父设备**为 `ACPI\QCOM2560`，由 `elish-npu.inf` 绑定 KMDF 服务 `elish-npu`。对应用保留一个自定义设备路径 `\\.\cdsprpc`。
- **计算子设备**为 `ELISHCDSP\HVX698`，设备类为 `ComputeAccelerator`。内核驱动为 `elish-hvx.sys`，用户态 D3D12 驱动为 `elish-hvx12.dll`。父驱动在开机时报告这个子设备，无需创建 ROOT 节点。
- **固件区**使用 PAS ID 18，起始物理地址为 `0x87800000`，大小为 20 MiB。SMEM 位于 `0x80900000`，IPCC 位于 `0x00408000`。GLINK 通过 `fastrpcglink-apps-dsp` 与 CDSP 通信。
- **依赖服务**包括 `qcGLINK`、`qcsmmu0`、`qcpep_8480` 和 `qcPILC`。安装脚本会检查这四项及 ACPI 绑定。
- **固件和程序**随 `Platform\QCDX\NPU\firmware` 打包，安装到 `%SystemRoot%\System32\drivers\elish-npu\rpc6`，包括 `cdsp.mdt`、对应的分段文件、`elish_fastrpc_shell_unsigned_3` 、`libelish_npu_skel.so` 和 Hexagon NN 的 libhexagon_nn_skel.so。包内文件由 NPU INF 安装，不再使用独立的文件哈希清单。

## 3. 实现原理
1. **枚举和启动**。 [compute_child.h](compute_child.h) 管理计算子设备，[pnp.c](pnp.c) 按需启动 DSP。安装时写入的 `compute.state` 和 `startup.state` 分别控制枚举和计算启动。正常持久化模式为 2。开机满 35 秒后首次计算才启动固件。首次启动会消费启动令牌，首个成功任务结束约 60 秒后重新写入，日志显示 `rearm -> 0x0`。
2. **固件与 RPC**。 [elish_cdsp.c](elish_cdsp.c) 完成电源投票、PAS 加载、SMP2P 握手和 GLINK 建链。[cdsp_rpc.c](cdsp_rpc.c) 负责共享内存、模块调用和计时。每个文件最多保留 8 个模块句柄，单次调用缓冲池为 4 MiB。应用接口见 [npu.h](npu.h)。模块仅接受随包的 `elish_npu`，以及随包的 hexagon_nn。
3. **WDDM 调度**。 [mcdm/engine.h](mcdm/engine.h) 校验命令长度和分块参数，将任务提交给后台线程。内核通过父驱动发起 FastRPC，任务完成后通知 VidSch 并返回对应序号的结果。D3D12 使用 Generic 1.0 计算设备，支持缓冲区、复制、队列、Fence 及限定的元命令。
4. **显存与计时**。 [mcdm/vidmm.h](mcdm/vidmm.h) 管理一个 4 MiB 的 CPU 可见物理段。[mcdm/objects.h](mcdm/objects.h) 通过分页队列请求驻留并等待完成。探针读取系统段的 `BytesCommitted`、`BytesResident` 和进程段的 `BytesCommitted`。FastRPC 缓冲池和固件预留区单独统计。节点频率由最近一次任务的周期数除以 DSP 耗时估算，样本超过 1 秒则返回 0。WDDM 引擎运行时间包含提交和等待，DSP 核函数耗时单独报告。

### 应用调用路径

| 调用方式 | 支持范围 | 限制 |
| --- | --- | --- |
| FastRPC | 设定功耗档、查询状态、执行 HVX 矩阵乘法 | 输出宽度 128，输入长度和重复次数由驱动校验 |
| Windows ML | [elish_winml.h](elish_winml.h) 注册 `com.xiaomi.elish::HvxMatMul` | 两个 UINT8 输入为 64×256 和 256×128，INT32 输出为 64×128 |
| 系统 DirectML | [系统直调示例](native_client.cpp) 在硬件 NPU 上创建 DirectML 设备，直接调用 `IDMLDevice::CompileOperator` | 系统 DirectML 1.15.5 实测 20 种类型。应用须选中此 NPU，并使用符合要求的张量和参数。 |
| 项目 `elish::Dispatch` | [directml_dispatch.h](directml_dispatch.h) 使用系统编译、向量或组合路径。三条路径合计实测 177 种类型 | 应用须在编译时集成此接口。系统 DirectML 不会自动调用项目的扩展代码。 |

原生矩阵路径在 [mcdm/gemm.h](mcdm/gemm.h) 将有限 FP32 数拆成带符号的字节平面，HVX 执行点积，Windows 端按权重累加。卷积和池化的分块规则见 [mcdm/contract.h](mcdm/contract.h)。扩展路径按 DirectML 父设备的 LUID 和驱动接口版本核对目标，通过 [vector_queue.h](vector_queue.h) 向同一 NPU 的 WDDM 上下文发送数据。算子在 [skel/vector_math.h](skel/vector_math.h) 执行，部分使用 HVX，其余使用 CDSP 标量指令和随固件提供的数学库。

### 算子范围与调用约定

以 Windows SDK 10.0.28000.0 的 `DML_OPERATOR_TYPE` 为基准，排除 `INVALID`，`SCATTER` 和 `SCATTER_ELEMENTS` 共用一个编号。逐项记录见 [OPERATORS.md](OPERATORS.md)。覆盖率按至少通过一种描述符的类型数计算。其他精度、形状、融合方式和完整模型图仍需分别验证。

| 路径 | 实现与边界 |
| --- | --- |
| 系统 DirectML 元命令 | 11 个元命令覆盖下表实测的 20 种类型。通过 [meta.h](mcdm/meta.h) 注册，按 [native_plan.h](mcdm/native_plan.h) 校验新增算子的形状和可选参数，由 [native_execute.h](mcdm/native_execute.h) 在应用的 D3D12 队列上执行。 |
| [向量与分组](directml_vector.h) | 实现 96 种类型，本次 93 种经此路径执行。每个张量最多 1,048,576 个元素，块长最多 4096，同一分组不能跨块。支持输入步幅和零步幅广播，要求连续输出。位运算使用 UINT32，逻辑输出使用 UINT8。累加、累乘支持方向和排除当前元素。LP 支持 P 等于 1 或 2。MVN 系列要求启用均值且无缩放、偏置或融合激活。 |
| [组合算子](directml_composite.h) | 实现 76 种类型，本次 64 种经此路径执行。当前单张量最多 4096 个逻辑元素，最多 16 个输入和 16 个输出。查表操作要求合并后的源数据也能放入一个块。Windows 负责展开、分组、索引映射和结果整理，CDSP 执行点积、归约、索引读取与激活等计算。 |
| [量化](directml_quant.h) | INT8 或 UINT8 输入的二维分组卷积和整数矩阵乘法，按 INT32 累加。支持输入标量量化参数、按输出通道的卷积权重参数与偏置。普通整数输入在主机侧经 FP32 整理，绝对值上限为 16,777,216。 |
| [循环网络与注意力](directml_network.h) | RNN、LSTM、GRU 使用 FP32，支持 Tanh、Sigmoid、ReLU 门控，要求固定序列长度，不支持窥孔权重。两版 Attention 使用独立的三维 Q、K、V 和无掩码模式，未覆盖堆叠输入、偏置及 KV 缓存。 |
| [布局](directml_layout.h)、[空间算子](directml_spatial.h) 和 [训练](directml_training.h) | 单轴 ArgMin/ArgMax、TopK、切片、重排、二维池化、重采样及梯度等。TopK 的 K 不超过 64。ROI Align 限定固定采样数、区域内平均采样和输入梯度。批归一化按 NCHW 通道计算。随机数使用 Philox4x32-10。 |

### 第三方应用能直接使用哪些算子

应用通过 DXCore 选择带 `DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU` 的硬件适配器，用 `D3D_FEATURE_LEVEL_1_0_GENERIC` 创建设备，再调用 `DMLCreateDevice`、`CreateOperator` 和 `CompileOperator`。编译成功后，按系统接口创建初始化器、绑定表和命令记录器。可选张量缺省时，保留对应位置并使用 `DML_BINDING_TYPE_NONE`。示例见 [native_client.cpp](native_client.cpp) 和仅依赖 Windows SDK 的 [directml_execute.h](directml_execute.h)。

| 算子组 | 实测类型 | 直调边界 |
| --- | --- | --- |
| 矩阵与卷积（2） | GEMM、Convolution | 四维 FP32。测试覆盖矩阵转置、批量、尾块、偏置以及带 ReLU 的正向二维卷积。 |
| 归约与索引（3） | Reduce、ArgMin、ArgMax | Reduce 覆盖 Mean、L1、L2、LogSum、LogSumExp、Max、Min、Product、Sum、SumSquare。索引测试为单轴递增方向、UINT32 输出。 |
| 池化（6） | AveragePooling、AveragePooling1、MaxPooling、LpPooling、LpPooling1、RoiPooling | 两个 Lp 用例为全窗口归约。通用池化元命令缺少指数 P 时，驱动拒绝该形式，系统可将这两个用例转换为 L1 或 L2 归约。局部 Lp 窗口需单独验证。 |
| 归一化（4） | BatchNormalization、MeanVarianceNormalization、MVN1、MVN2 | 批归一化采用空间模式。MVN 使用均值，不带缩放、偏置及融合激活。覆盖跨通道只减均值。 |
| 循环网络（3） | RNN、GRU、LSTM | 前向、固定长度、只输出序列。当前原生路径不接收偏置、初始状态、逐样本长度或窥孔权重。额外测试了批量 2、步数 3 的 ReLU RNN。 |
| 注意力（2） | MultiheadAttention、MultiheadAttention1 | 独立三维 Q、K、V，FP32、无掩码、无缓存、单输出。测试为双头，完整 Transformer 图尚未验证。 |

通过元命令调用的向量与组合计算的单张量逻辑元素上限为 4096。矩阵乘法、卷积、普通池化与浮点归约另有分块规则。上表列出已测试的描述符范围，不能据此推断同类型的任意形状、精度、融合或 `CompileGraph` 都可用。

### 项目扩展的调用约定

使用项目扩展的应用以 C++20 编译，在包含 `DirectML.h` 前定义 `DML_TARGET_VERSION_USE_LATEST`，链接 `directml.lib`、`d3d12.lib`、`dxcore.lib` 和 `gdi32.lib`。`elish::Dispatch` 是同步调用，输入与输出按描述符字段顺序分别排列。空缺的中间槽位传 `Buffer{}`，组合路径可省略末尾的空槽位。缓冲区须覆盖 `TotalTensorSizeInBytes`，包括 DWORD 对齐填充。示例见 [directml_cases.h](directml_cases.h) 和 [directml_network_cases.h](directml_network_cases.h)。

在此设备上直接编译部分整数矩阵或量化卷积描述符曾返回 `0x8007023E`。组合路径在 `CreateOperator` 成功后按 [绑定表](directml_bindings.inc) 和变长参数规则读取张量，检查适配器 ABI 后提交，避开该编译错误。

## 4. 日志路径与调试方法
- **内核日志**写入 `C:\Windows\Temp\elish-cdsp.log`。启动时查找 `QCOM2560 ready` 和 `CDSP compute child`，运行时检查 `rc`、超时和 `rearm`。
- **用户态跟踪**可在当前 PowerShell 会话设置 `$env:ELISH_HVX_TRACE='1'`，再启动新进程查看标准错误中的 `HVX create op`、`execute op`、`submit` 和 `reply`。诊断结束后执行 `Remove-Item Env:ELISH_HVX_TRACE`。
- **独立枚举**应同时看到两个 PnP 节点正常，探针报告 `NPU=1 GenericML=1`。设备管理器、任务管理器或 Argus 可识别适配器，只能证明枚举或监控链路可用。核实应用是否真正使用它，还需要检查 LUID、任务完成计数和输出。

在平板项目根目录用管理员 PowerShell 执行下列命令。下文的 `$probe` 指向与安装包配套的 ARM64 探针。配套探针由构建单独输出到 `Sources\elish-npu\tools\bin`。

```powershell
Get-PnpDevice -PresentOnly | Where-Object InstanceId -Match 'QCOM2560|HVX698'
Get-Content $env:SystemRoot\Temp\elish-cdsp.log -Tail 80
$probe = '.\Sources\elish-npu\tools\bin\directml_probe.exe'
& $probe --objects
```

`--objects` 检查 NPU 的 D3D12 对象、缓冲区回读与 VidMm 统计。`--compute` 执行矩阵乘法，`--operators` 对照预期值和任务完成数，`--load` 连续提交约 14 秒。负载期间可同时观察任务管理器和 Argus 的计算引擎。空闲频率可能显示为 0，检查频率时应保留负载期间的采样。`BytesCommitted` 表示段承诺量，`BytesResident` 表示段内驻留量，不能用两者之和表示实际占用。

### 系统兼容性和项目验收

```powershell
& $probe --native
& $probe --operators
```

`--native` 独立记录 `create` 和 `compile`，随后仅对成功编译的描述符执行回读。该模式要求所有类型均成功才返回 0。当前基线为 `types=20/177 executed=20/177`，返回码为 14。若要判断回归，请同时检查 [逐项结果](OPERATORS.md)、`wrong=0` 和成功用例的 `jobs>0`。`--operators` 允许项目扩展，预期 `passed=193 checked=5359 types=177/177`，返回 0。两种测试均应在其他 NPU 工作负载暂停时运行，避免共享计数器受干扰。

2026 年 12 月 31 日，驱动 `26.1231.1717.38` 通过 100 项包文件校验。平板三档实测约 576、1171、1402 MHz，每档 8192 个结果均正确。Windows ML 三轮通过。持续 GEMM 负载期间，测试分配的段承诺量、驻留量和进程承诺量均为 524288 字节，释放后回到 0。再次重启后两个节点状态正常，系统直调示例复用同一编译对象，两组输入共 12 个结果正确。这些频率和计数是本次样本，不能作为其他工作负载的性能保证。

## 5. 注意事项
### 是否将全部扩展迁移到系统接口

**当前保留两条应用入口，暂停全量迁移。** 对需要自行选择 NPU 并编译单个算子的应用，上表 20 种类型已有可用路径。对能修改源码的应用，项目接口可以覆盖更多已测描述符。尚无指定的第三方整模型、延迟或功耗基线可以证明其余 157 种类型全部迁移的收益。

| 使用场景 | 已有收益 | 剩余工作与投入 |
| --- | --- | --- |
| 使用任务管理器、Argus 监控 | 现有 WDDM 节点、调度与 VidMm 统计可独立工作 | 扩大编译覆盖对设备枚举和监控本身没有直接增益。 |
| 可修改源码的工具、小型网络 | 可用项目接口显式提交，也可直接编译已支持的算子 | 对确定的热点补充精度、步幅、批量或融合参数，通常可复用现有 DSP 内核。需逐个验证输入、可选槽位和输出。 |
| 已选中此 NPU 的闭源 DirectML 程序 | 只有程序实际使用的类型与描述符均受支持时才可能受益 | 按一次真实失败的模型或调用序列适配。即使单算子可用，仍需验证设备选择、图编译、内存峰值和端到端性能。 |
| 自动选用其他设备的程序、依赖特定推理后端的应用 | 尚无证据表明新增元命令能改变其设备选择 | 先确认应用能选中本机的 NPU 适配器，避免为不会下发到此驱动的请求投入开发。 |

以这次实测为例，普通加法和 4103 个元素的广播加法均在 `CompileOperator` 返回 `0x887A0004`。单独的 `ACTIVATION_RELU` 也返回相同错误，卷积融合 ReLU 的用例却能直接编译并正确执行。评估某个应用时，要看它最终提交的算子和融合方式。

**工程量判断**按所需改动层级划分。已有元命令的参数扩展主要涉及描述符校验、绑定和测试。新的系统元命令还要实现参数布局、资源寿命、队列提交、错误处理和跨版本验证。在本次系统运行库中，另一套 NPU 能力查询试验让现有 GEMM 等路径失效，未随包启用。缺少可用元命令的算子还可能需要可执行计算着色器的驱动后端。当前 Generic 1.0 UMD 不提供 DXIL 编译与执行能力。全量迁移将涉及编译器、资源绑定、同步与模型级验证，无法按剩余算子数线性估算工期。

**恢复迁移的条件**是找到一个实际应用，确认其请求已到达本机 NPU，能够复现阻断模型的描述符或图，并能在相同输入下比较正确率、端到端延迟、峰值驻留量和功耗。优先处理能使目标模型运行或减少数据往返的最小算子集合。当前没有对第三方应用进行注入，也无需替换系统 DirectML 运行库。

### 部署与恢复

- 只安装与本机 ACPI、固件以及签名环境匹配的完整包。同一版本的父驱动、子驱动、探针和 DSP 程序应一起更新。扩展命令校验 ABI，版本不匹配时会拒绝执行。
- 安装或更换驱动后应重启。首个任务成功后等待日志出现 `rearm -> 0x0` 再做持久化复验。超时后停止复用 DMA 缓冲，重启再排查。需要停止下一次启动时按第 7 节选择对应脚本并执行 `& $installer -Qcdx NpuOff`。
- 日常更新先检查设备状态、日志和相关用例。完整验收运行一次 `TestNpu` 即可。

## 6. 在源码目录编译并签名
在 Windows 项目根目录使用已配置 ARM64 工具链、WDK 和签名证书的开发环境。`-NpuOnly` 需要已有同签名、同目录布局的完整生产包。首次构建或切换布局时先运行 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\build-all.ps1 -Qcdx`。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\build-all.ps1 -Qcdx -NpuOnly
```

仅重建计算子驱动时单独使用 `-HvxOnly`，默认保留 `Sources/elish-npu/tools/HVX` 下的签名包，也可用 `-HvxOutput` 指定输出父目录。编译中间文件进入本模块 `out`，构建结束自动清理。完整驱动包输出到 `Platform\QCDX`。修改 DSP 源码后，先在有 Hexagon v66 后端的 Linux LLVM 工具链中进入 `Sources/elish-npu/skel` 执行 `bash build.sh`，检查 `sha256sum libelish_npu_skel.so`、动态符号和固件兼容性，再更新 [inputs.json](../elish-soc/inputs.json) 中对应哈希并重建 Windows 包。

在 ARM64 交叉编译开发者命令行的 `Sources\elish-npu` 目录，可单独构建 [native_client.cpp](native_client.cpp)，将生成的程序复制到平板运行。这个示例只链接系统库，不需要安装项目扩展或打开 `cdsprpc`。

```cmd
cl /std:c++20 /EHsc /MT native_client.cpp dxcore.lib d3d12.lib directml.lib
```

## 7. 平板端远程安装示例
将同一批次的安装脚本、完整的 `Platform\QCDX`、`Platform\Drivers\ElishTestDriverCert.cer` 同步到平板的独立目录。常规安装无需测试工具；仅验收命令需要另行同步 Sources 下的对应工具。下例将当前布局部署在 `C:\ElishPort\driver-layout`。通过 SSH 登录平板的管理员 PowerShell。


先用 Check 检查驱动签名与 GPU 版本。若脚本仍要求旧版编号目录或 Check 失败，检查脚本和包是否来自同一版本。

```powershell
Set-Location C:\ElishPort\driver-layout
$installer = '.\install-all.ps1'
& $installer -Qcdx Check
```

确认检查通过后安装，等待脚本成功返回再重启。

```powershell
& $installer -Qcdx Npu
```

使用 `Restart-Computer -Force` 重启。重新连接后进入同一目录，开机满 35 秒再发起计算。

```powershell
Set-Location C:\ElishPort\driver-layout
$installer = '.\install-all.ps1'
& $installer -Qcdx Status
& $installer -Qcdx DirectML
```

确认 `ACPI\QCOM2560` 和 `ELISHCDSP\HVX698` 均正常。最终验收时执行一次 `& $installer -Qcdx TestNpu`，核对每个算子的 `hr`、`wrong` 和完成计数。等待日志出现 `rearm -> 0x0` 后再次重启，检查设备是否仍能枚举以及第 4 节的 `--objects` 是否成功。
