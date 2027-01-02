# TensorFlow Lite 的 Hexagon NN 接口

从 umi 98c32fb5 的 Source/NPU/tflite 适配到 elish，使用项目 FastRPC 扩展 ABI。应用需集成此 delegate；安装驱动不会自动把任意 Windows AI 应用转到该后端。原有 DirectML／Windows ML 路径独立保留。

## 构建

诊断程序和模型只供开发验收，不放入 Platform/QCDX 或首次安装介质。根目录 build-all.ps1 -Qcdx 使用项目内输入构建驱动，无需下载 TensorFlow。可选诊断程序需要 Python 3.12、pefile、CMake、Ninja 和 llvm-mingw：

~~~powershell
python Sources/elish-npu/tflite/build.py --deps .port/tflite-deps --llvm D:/Tools/llvm-mingw/bin --cmake cmake
~~~

build.py 下载并校验 TensorFlow 2.17.0、Hexagon headers 1.20.0.9 的 SHA-256，保留 CMake 锁定的下游依赖版本。仅修补下载副本：elementwise 的 abs 模板改 lambda、去掉 gemmlowp 的 MSVC 专用参数、为 ruy 的 cpuinfo 空指针加检查。程序输出到 Sources/elish-npu/tools/bin，附源码与 PE 节摘要；后续 QCDX 构建会检查摘要并签名，未构建时不要求该可选工具存在。

## 实机验收

2027-01-02 的 NPU 驱动 2027.0102.1320.48：

- nn-check 的 Hexagon NN version=139777，1024 项浮点加法全部正确。
- tests/generate_quant_model.cpp 生成三节点 UINT8 加零链。3/3 节点交给 Hexagon，20 组输入输出逐值一致，npubench 退出 0。
- TensorFlow 官方 MobileNet v1 1.0 224 quantized：31/31 节点交给 Hexagon，单分区，20/20 最高分类与 CPU 一致。NPU 约 2.3 ms/张，同次 CPU 单线程约 11.2 ms、四线程约 4.8 ms。仅使用确定生成的色块，未做真实图片数据集准确率评估。
- MobileNet 最大分数差 14/255。npubench 默认严格规则为最高分类全部一致且最大分数差不超过 2，所以该模型返回 1。已确认传输和简单量化链，不将此结果称为完整数值一致或任意模型验收通过。量化重标定/固件算子细节需模型逐层分析。
- cpuinfo 对 Snapdragon 870 的型号提示来自外部依赖；空指针已处理，可运行 RUY CPU 参考。该提示不代表 Hexagon 节点回退到 CPU。

运行 npubench.exe model.tflite [labels.txt]。当前诊断只接收一个非空 UINT8 输入和输出，必须实际委派至少一个节点，否则失败。输出包含节点数、CPU/NPU 耗时、最高分类一致数和最大分数差，退出码不可忽略。

MobileNet 来源为 TensorFlow 官方 mobilenet_v1_2018_08_02/mobilenet_v1_1.0_224_quant.tgz，档案 SHA-256 d32432d28673a936b2d6281ab0600c71cf7226dfe4cdcef3012555f691744166。模型只保存在本地开发缓存，不随驱动包分发。证据位于 others/elish/windows/20270102-hdr-followup。
