# elish-npu — DirectML 算子实测表

[返回驱动说明](README.md) · [系统调用示例](native_client.cpp) · [测试描述符与期望值](directml_cases.h)

## 测试条件

Xiaomi Pad 5 Pro（elish），Windows 11 ARM64，系统 DirectML ARM64 1.15.5，驱动 `26.1231.1717.38`。按 Windows SDK 10.0.28000.0 的 `DML_OPERATOR_TYPE` 编号排列。省略 `DML_OPERATOR_` 前缀，排除 `INVALID`，`SCATTER` 与 `SCATTER_ELEMENTS` 取相同编号。每行仅覆盖对应测试中的形状、类型和参数。

| 测试入口 | 通过类型 | 通过用例 | 核对元素 | 判定依据 |
| --- | ---: | ---: | ---: | --- |
| `--native` | 20/177 | 31/193 | 166 | 只用系统编译与执行接口。所有通过编译的用例均已回读正确，且 DSP 完成计数增加。 |
| `--operators` | 177/177 | 193/193 | 5359 | 应用使用项目的 `elish::Dispatch`。每例均完成 DSP 任务，`wrong=0`。 |

系统对 193 个描述符的 `CreateOperator` 都返回成功。调用 `CompileOperator` 后，另有 151 种类型的 155 条用例返回 `0x887A0004`（`DXGI_ERROR_UNSUPPORTED`），6 种类型的 7 条用例返回 `0x8007023E`。后者涉及矩阵整数乘法、量化矩阵乘法、整数卷积、量化卷积、量化平均池化及整数矩阵乘法转浮点。错误码来自本机系统接口，未确定该运行库错误的根因。

## 如何读表

- **系统直调**要求 `IDMLDevice::CompileOperator`、初始化、绑定、执行、同步、回读与完成计数都通过。此列列出的错误均发生在编译阶段。传入 `DML_EXECUTION_FLAG_NONE`。
- **项目路径**表示当前测试描述符经 `elish::Dispatch` 选择的执行方式。系统路径使用 D3D12 元命令。向量与组合路径分别通过 [向量适配](directml_vector.h) 和 [组合算子](directml_composite.h) 提交给同一计算子设备。两条扩展路径需要应用集成。
- **用例和元素**为项目路径按编号汇总的通过数量。Reduce 的 10 条用例按一个类型计数。元素包含多输出张量。计数不代表吞吐量、可运行的模型比例或第三方应用覆盖率。

## 逐项结果

| 编号 | 算子类型 | 系统直调 | 项目路径 | 用例 | 元素 |
| ---: | --- | --- | --- | ---: | ---: |
| 1 | `ELEMENT_WISE_IDENTITY` | `0x887A0004` | 向量 | 1 | 8 |
| 2 | `ELEMENT_WISE_ABS` | `0x887A0004` | 向量 | 2 | 16 |
| 3 | `ELEMENT_WISE_ACOS` | `0x887A0004` | 向量 | 1 | 8 |
| 4 | `ELEMENT_WISE_ADD` | `0x887A0004` | 向量 | 2 | 4111 |
| 5 | `ELEMENT_WISE_ASIN` | `0x887A0004` | 向量 | 1 | 8 |
| 6 | `ELEMENT_WISE_ATAN` | `0x887A0004` | 向量 | 1 | 8 |
| 7 | `ELEMENT_WISE_CEIL` | `0x887A0004` | 向量 | 1 | 8 |
| 8 | `ELEMENT_WISE_CLIP` | `0x887A0004` | 向量 | 1 | 8 |
| 9 | `ELEMENT_WISE_COS` | `0x887A0004` | 向量 | 1 | 8 |
| 10 | `ELEMENT_WISE_DIVIDE` | `0x887A0004` | 向量 | 1 | 8 |
| 11 | `ELEMENT_WISE_EXP` | `0x887A0004` | 向量 | 1 | 8 |
| 12 | `ELEMENT_WISE_FLOOR` | `0x887A0004` | 向量 | 1 | 8 |
| 13 | `ELEMENT_WISE_LOG` | `0x887A0004` | 向量 | 1 | 8 |
| 14 | `ELEMENT_WISE_LOGICAL_AND` | `0x887A0004` | 向量 | 1 | 8 |
| 15 | `ELEMENT_WISE_LOGICAL_EQUALS` | `0x887A0004` | 向量 | 1 | 8 |
| 16 | `ELEMENT_WISE_LOGICAL_GREATER_THAN` | `0x887A0004` | 向量 | 1 | 8 |
| 17 | `ELEMENT_WISE_LOGICAL_LESS_THAN` | `0x887A0004` | 向量 | 1 | 8 |
| 18 | `ELEMENT_WISE_LOGICAL_NOT` | `0x887A0004` | 向量 | 1 | 8 |
| 19 | `ELEMENT_WISE_LOGICAL_OR` | `0x887A0004` | 向量 | 1 | 8 |
| 20 | `ELEMENT_WISE_LOGICAL_XOR` | `0x887A0004` | 向量 | 1 | 8 |
| 21 | `ELEMENT_WISE_MAX` | `0x887A0004` | 向量 | 1 | 8 |
| 22 | `ELEMENT_WISE_MEAN` | `0x887A0004` | 向量 | 1 | 8 |
| 23 | `ELEMENT_WISE_MIN` | `0x887A0004` | 向量 | 1 | 8 |
| 24 | `ELEMENT_WISE_MULTIPLY` | `0x887A0004` | 向量 | 1 | 8 |
| 25 | `ELEMENT_WISE_POW` | `0x887A0004` | 向量 | 1 | 8 |
| 26 | `ELEMENT_WISE_CONSTANT_POW` | `0x887A0004` | 向量 | 1 | 8 |
| 27 | `ELEMENT_WISE_RECIP` | `0x887A0004` | 向量 | 1 | 8 |
| 28 | `ELEMENT_WISE_SIN` | `0x887A0004` | 向量 | 1 | 8 |
| 29 | `ELEMENT_WISE_SQRT` | `0x887A0004` | 向量 | 1 | 8 |
| 30 | `ELEMENT_WISE_SUBTRACT` | `0x887A0004` | 向量 | 1 | 8 |
| 31 | `ELEMENT_WISE_TAN` | `0x887A0004` | 向量 | 1 | 8 |
| 32 | `ELEMENT_WISE_THRESHOLD` | `0x887A0004` | 向量 | 1 | 8 |
| 33 | `ELEMENT_WISE_QUANTIZE_LINEAR` | `0x887A0004` | 组合 | 1 | 4 |
| 34 | `ELEMENT_WISE_DEQUANTIZE_LINEAR` | `0x887A0004` | 组合 | 1 | 4 |
| 35 | `ACTIVATION_ELU` | `0x887A0004` | 向量 | 1 | 8 |
| 36 | `ACTIVATION_HARDMAX` | `0x887A0004` | 向量 | 1 | 8 |
| 37 | `ACTIVATION_HARD_SIGMOID` | `0x887A0004` | 向量 | 1 | 8 |
| 38 | `ACTIVATION_IDENTITY` | `0x887A0004` | 向量 | 1 | 8 |
| 39 | `ACTIVATION_LEAKY_RELU` | `0x887A0004` | 向量 | 1 | 8 |
| 40 | `ACTIVATION_LINEAR` | `0x887A0004` | 向量 | 1 | 8 |
| 41 | `ACTIVATION_LOG_SOFTMAX` | `0x887A0004` | 向量 | 1 | 8 |
| 42 | `ACTIVATION_PARAMETERIZED_RELU` | `0x887A0004` | 向量 | 1 | 8 |
| 43 | `ACTIVATION_PARAMETRIC_SOFTPLUS` | `0x887A0004` | 向量 | 1 | 8 |
| 44 | `ACTIVATION_RELU` | `0x887A0004` | 向量 | 1 | 8 |
| 45 | `ACTIVATION_SCALED_ELU` | `0x887A0004` | 向量 | 1 | 8 |
| 46 | `ACTIVATION_SCALED_TANH` | `0x887A0004` | 向量 | 1 | 8 |
| 47 | `ACTIVATION_SIGMOID` | `0x887A0004` | 向量 | 1 | 8 |
| 48 | `ACTIVATION_SOFTMAX` | `0x887A0004` | 向量 | 1 | 8 |
| 49 | `ACTIVATION_SOFTPLUS` | `0x887A0004` | 向量 | 1 | 8 |
| 50 | `ACTIVATION_SOFTSIGN` | `0x887A0004` | 向量 | 1 | 8 |
| 51 | `ACTIVATION_TANH` | `0x887A0004` | 向量 | 1 | 8 |
| 52 | `ACTIVATION_THRESHOLDED_RELU` | `0x887A0004` | 向量 | 1 | 8 |
| 53 | `CONVOLUTION` | 通过 | 系统 | 1 | 18 |
| 54 | `GEMM` | 通过 | 系统 | 1 | 42 |
| 55 | `REDUCE` | 通过 | 系统 | 10 | 20 |
| 56 | `AVERAGE_POOLING` | 通过 | 系统 | 1 | 8 |
| 57 | `LP_POOLING` | 通过 | 系统 | 1 | 1 |
| 58 | `MAX_POOLING` | 通过 | 系统 | 1 | 8 |
| 59 | `ROI_POOLING` | 通过 | 系统 | 1 | 1 |
| 60 | `SLICE` | `0x887A0004` | 组合 | 1 | 2 |
| 61 | `CAST` | `0x887A0004` | 组合 | 1 | 4 |
| 62 | `SPLIT` | `0x887A0004` | 组合 | 1 | 4 |
| 63 | `JOIN` | `0x887A0004` | 组合 | 1 | 4 |
| 64 | `PADDING` | `0x887A0004` | 组合 | 1 | 4 |
| 65 | `VALUE_SCALE_2D` | `0x887A0004` | 组合 | 1 | 4 |
| 66 | `UPSAMPLE_2D` | `0x887A0004` | 组合 | 1 | 16 |
| 67 | `GATHER` | `0x887A0004` | 组合 | 1 | 4 |
| 68 | `SPACE_TO_DEPTH` | `0x887A0004` | 组合 | 1 | 4 |
| 69 | `DEPTH_TO_SPACE` | `0x887A0004` | 组合 | 1 | 4 |
| 70 | `TILE` | `0x887A0004` | 组合 | 1 | 4 |
| 71 | `TOP_K` | `0x887A0004` | 组合 | 1 | 4 |
| 72 | `BATCH_NORMALIZATION` | 通过 | 系统 | 1 | 4 |
| 73 | `MEAN_VARIANCE_NORMALIZATION` | 通过 | 系统 | 1 | 8 |
| 74 | `LOCAL_RESPONSE_NORMALIZATION` | `0x887A0004` | 组合 | 1 | 4 |
| 75 | `LP_NORMALIZATION` | `0x887A0004` | 向量 | 1 | 8 |
| 76 | `RNN` | 通过 | 系统 | 2 | 14 |
| 77 | `LSTM` | 通过 | 系统 | 1 | 2 |
| 78 | `GRU` | 通过 | 系统 | 1 | 2 |
| 79 | `ELEMENT_WISE_SIGN` | `0x887A0004` | 向量 | 1 | 8 |
| 80 | `ELEMENT_WISE_IS_NAN` | `0x887A0004` | 向量 | 1 | 8 |
| 81 | `ELEMENT_WISE_ERF` | `0x887A0004` | 向量 | 1 | 8 |
| 82 | `ELEMENT_WISE_SINH` | `0x887A0004` | 向量 | 1 | 8 |
| 83 | `ELEMENT_WISE_COSH` | `0x887A0004` | 向量 | 1 | 8 |
| 84 | `ELEMENT_WISE_TANH` | `0x887A0004` | 向量 | 1 | 8 |
| 85 | `ELEMENT_WISE_ASINH` | `0x887A0004` | 向量 | 1 | 8 |
| 86 | `ELEMENT_WISE_ACOSH` | `0x887A0004` | 向量 | 1 | 8 |
| 87 | `ELEMENT_WISE_ATANH` | `0x887A0004` | 向量 | 1 | 8 |
| 88 | `ELEMENT_WISE_IF` | `0x887A0004` | 组合 | 1 | 4 |
| 89 | `ELEMENT_WISE_ADD1` | `0x887A0004` | 向量 | 1 | 8 |
| 90 | `ACTIVATION_SHRINK` | `0x887A0004` | 向量 | 1 | 8 |
| 91 | `MAX_POOLING1` | `0x887A0004` | 组合 | 1 | 2 |
| 92 | `MAX_UNPOOLING` | `0x887A0004` | 组合 | 1 | 4 |
| 93 | `DIAGONAL_MATRIX` | `0x887A0004` | 组合 | 1 | 4 |
| 94 | `SCATTER_ELEMENTS` | `0x887A0004` | 组合 | 1 | 4 |
| 95 | `ONE_HOT` | `0x887A0004` | 组合 | 1 | 4 |
| 96 | `RESAMPLE` | `0x887A0004` | 组合 | 1 | 16 |
| 97 | `ELEMENT_WISE_BIT_SHIFT_LEFT` | `0x887A0004` | 向量 | 1 | 8 |
| 98 | `ELEMENT_WISE_BIT_SHIFT_RIGHT` | `0x887A0004` | 向量 | 1 | 8 |
| 99 | `ELEMENT_WISE_ROUND` | `0x887A0004` | 向量 | 1 | 8 |
| 100 | `ELEMENT_WISE_IS_INFINITY` | `0x887A0004` | 向量 | 1 | 8 |
| 101 | `ELEMENT_WISE_MODULUS_TRUNCATE` | `0x887A0004` | 向量 | 1 | 8 |
| 102 | `ELEMENT_WISE_MODULUS_FLOOR` | `0x887A0004` | 向量 | 1 | 8 |
| 103 | `FILL_VALUE_CONSTANT` | `0x887A0004` | 向量 | 1 | 8 |
| 104 | `FILL_VALUE_SEQUENCE` | `0x887A0004` | 向量 | 1 | 8 |
| 105 | `CUMULATIVE_SUMMATION` | `0x887A0004` | 向量 | 1 | 8 |
| 106 | `REVERSE_SUBSEQUENCES` | `0x887A0004` | 组合 | 1 | 4 |
| 107 | `GATHER_ELEMENTS` | `0x887A0004` | 组合 | 1 | 4 |
| 108 | `GATHER_ND` | `0x887A0004` | 组合 | 1 | 2 |
| 109 | `SCATTER_ND` | `0x887A0004` | 组合 | 1 | 4 |
| 110 | `MAX_POOLING2` | `0x887A0004` | 组合 | 1 | 2 |
| 111 | `SLICE1` | `0x887A0004` | 组合 | 1 | 4 |
| 112 | `TOP_K1` | `0x887A0004` | 组合 | 1 | 4 |
| 113 | `DEPTH_TO_SPACE1` | `0x887A0004` | 组合 | 1 | 4 |
| 114 | `SPACE_TO_DEPTH1` | `0x887A0004` | 组合 | 3 | 20 |
| 115 | `MEAN_VARIANCE_NORMALIZATION1` | 通过 | 系统 | 1 | 8 |
| 116 | `RESAMPLE1` | `0x887A0004` | 组合 | 1 | 16 |
| 117 | `MATRIX_MULTIPLY_INTEGER` | `0x8007023E` | 组合 | 1 | 4 |
| 118 | `QUANTIZED_LINEAR_MATRIX_MULTIPLY` | `0x8007023E` | 组合 | 1 | 4 |
| 119 | `CONVOLUTION_INTEGER` | `0x8007023E` | 组合 | 1 | 1 |
| 120 | `QUANTIZED_LINEAR_CONVOLUTION` | `0x8007023E` | 组合 | 2 | 3 |
| 121 | `ELEMENT_WISE_BIT_AND` | `0x887A0004` | 向量 | 1 | 8 |
| 122 | `ELEMENT_WISE_BIT_OR` | `0x887A0004` | 向量 | 1 | 8 |
| 123 | `ELEMENT_WISE_BIT_XOR` | `0x887A0004` | 向量 | 1 | 8 |
| 124 | `ELEMENT_WISE_BIT_NOT` | `0x887A0004` | 向量 | 1 | 8 |
| 125 | `ELEMENT_WISE_BIT_COUNT` | `0x887A0004` | 向量 | 1 | 8 |
| 126 | `ELEMENT_WISE_LOGICAL_GREATER_THAN_OR_EQUAL` | `0x887A0004` | 向量 | 1 | 8 |
| 127 | `ELEMENT_WISE_LOGICAL_LESS_THAN_OR_EQUAL` | `0x887A0004` | 向量 | 1 | 8 |
| 128 | `ACTIVATION_CELU` | `0x887A0004` | 向量 | 1 | 8 |
| 129 | `ACTIVATION_RELU_GRAD` | `0x887A0004` | 向量 | 1 | 8 |
| 130 | `AVERAGE_POOLING_GRAD` | `0x887A0004` | 组合 | 1 | 4 |
| 131 | `MAX_POOLING_GRAD` | `0x887A0004` | 组合 | 1 | 4 |
| 132 | `RANDOM_GENERATOR` | `0x887A0004` | 组合 | 1 | 10 |
| 133 | `NONZERO_COORDINATES` | `0x887A0004` | 组合 | 1 | 17 |
| 134 | `RESAMPLE_GRAD` | `0x887A0004` | 组合 | 1 | 1 |
| 135 | `SLICE_GRAD` | `0x887A0004` | 组合 | 1 | 4 |
| 136 | `ADAM_OPTIMIZER` | `0x887A0004` | 组合 | 1 | 12 |
| 137 | `ARGMIN` | 通过 | 系统 | 1 | 2 |
| 138 | `ARGMAX` | 通过 | 系统 | 1 | 2 |
| 139 | `ROI_ALIGN` | `0x887A0004` | 组合 | 1 | 1 |
| 140 | `GATHER_ND1` | `0x887A0004` | 组合 | 1 | 2 |
| 141 | `ELEMENT_WISE_ATAN_YX` | `0x887A0004` | 向量 | 1 | 8 |
| 142 | `ELEMENT_WISE_CLIP_GRAD` | `0x887A0004` | 向量 | 1 | 8 |
| 143 | `ELEMENT_WISE_DIFFERENCE_SQUARE` | `0x887A0004` | 向量 | 1 | 8 |
| 144 | `LOCAL_RESPONSE_NORMALIZATION_GRAD` | `0x887A0004` | 组合 | 1 | 4 |
| 145 | `CUMULATIVE_PRODUCT` | `0x887A0004` | 向量 | 1 | 8 |
| 146 | `BATCH_NORMALIZATION_GRAD` | `0x887A0004` | 组合 | 1 | 6 |
| 147 | `ELEMENT_WISE_QUANTIZED_LINEAR_ADD` | `0x887A0004` | 组合 | 1 | 4 |
| 148 | `DYNAMIC_QUANTIZE_LINEAR` | `0x887A0004` | 组合 | 1 | 6 |
| 149 | `ROI_ALIGN1` | `0x887A0004` | 组合 | 1 | 1 |
| 150 | `ROI_ALIGN_GRAD` | `0x887A0004` | 组合 | 1 | 4 |
| 151 | `BATCH_NORMALIZATION_TRAINING` | `0x887A0004` | 组合 | 1 | 6 |
| 152 | `BATCH_NORMALIZATION_TRAINING_GRAD` | `0x887A0004` | 组合 | 1 | 6 |
| 153 | `ELEMENT_WISE_CLIP1` | `0x887A0004` | 向量 | 1 | 8 |
| 154 | `ELEMENT_WISE_CLIP_GRAD1` | `0x887A0004` | 向量 | 1 | 8 |
| 155 | `PADDING1` | `0x887A0004` | 组合 | 1 | 4 |
| 156 | `ELEMENT_WISE_NEGATE` | `0x887A0004` | 向量 | 1 | 8 |
| 157 | `ACTIVATION_GELU` | `0x887A0004` | 向量 | 1 | 8 |
| 158 | `ACTIVATION_SOFTMAX1` | `0x887A0004` | 向量 | 1 | 8 |
| 159 | `ACTIVATION_LOG_SOFTMAX1` | `0x887A0004` | 向量 | 1 | 8 |
| 160 | `ACTIVATION_HARDMAX1` | `0x887A0004` | 向量 | 1 | 8 |
| 161 | `RESAMPLE2` | `0x887A0004` | 组合 | 1 | 16 |
| 162 | `RESAMPLE_GRAD1` | `0x887A0004` | 组合 | 1 | 1 |
| 163 | `DIAGONAL_MATRIX1` | `0x887A0004` | 组合 | 1 | 4 |
| 164 | `MULTIHEAD_ATTENTION` | 通过 | 系统 | 1 | 4 |
| 165 | `LP_POOLING1` | 通过 | 系统 | 1 | 1 |
| 166 | `AVERAGE_POOLING1` | 通过 | 系统 | 1 | 1 |
| 167 | `ACTIVATION_SWISH` | `0x887A0004` | 向量 | 1 | 8 |
| 168 | `ACTIVATION_HARD_SWISH` | `0x887A0004` | 向量 | 1 | 8 |
| 169 | `QUANTIZED_LINEAR_AVERAGE_POOLING` | `0x8007023E` | 组合 | 1 | 1 |
| 170 | `MATRIX_MULTIPLY_INTEGER_TO_FLOAT` | `0x8007023E` | 组合 | 1 | 4 |
| 171 | `MEAN_VARIANCE_NORMALIZATION2` | 通过 | 系统 | 2 | 16 |
| 172 | `MULTIHEAD_ATTENTION1` | 通过 | 系统 | 1 | 4 |
| 173 | `QUANTIZE` | `0x887A0004` | 组合 | 1 | 4 |
| 174 | `DEQUANTIZE` | `0x887A0004` | 组合 | 1 | 4 |
| 175 | `RESAMPLE3` | `0x887A0004` | 组合 | 1 | 16 |
| 176 | `FOLD` | `0x887A0004` | 组合 | 1 | 4 |
| 177 | `UNFOLD` | `0x887A0004` | 组合 | 1 | 4 |
