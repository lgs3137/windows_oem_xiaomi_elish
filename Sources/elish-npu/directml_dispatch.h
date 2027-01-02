#pragma once
#include "directml_execute.h"
#include "vector_queue.h"
#include "directml_composite.h"

namespace elish {
using Microsoft::WRL::ComPtr;
using Composite = CompositeKernels<VectorQueue>;
using VectorCall = VectorKernels<VectorQueue>;
// Optional inputs are represented by an empty Buffer. The caller selects the
// adapter. Never silently change adapters on a compile or dispatch failure.

inline HRESULT Dispatch(ID3D12Device *d, IDMLDevice *ml, const DML_OPERATOR_DESC &desc, std::span<const Buffer> inputs,
                        std::span<const Buffer> outputs) {
    if (!d || !ml || !desc.Desc || inputs.size() > UINT_MAX || outputs.empty() || outputs.size() > UINT_MAX)
        return E_INVALIDARG;
    ComPtr<IDMLOperator> op;
    ComPtr<IDMLCompiledOperator> compiled;
    HRESULT hr = ml->CreateOperator(&desc, IID_PPV_ARGS(&op));
    if (FAILED(hr))
        return hr;
    // Give previously composite types the same native path as third-party
    // callers. A rejected layout can still use the explicit composite kernel.
    switch (desc.Type) {
    case DML_OPERATOR_RNN:
    case DML_OPERATOR_GRU:
    case DML_OPERATOR_LSTM:
    case DML_OPERATOR_MULTIHEAD_ATTENTION:
    case DML_OPERATOR_MULTIHEAD_ATTENTION1:
    case DML_OPERATOR_ARGMIN:
    case DML_OPERATOR_ARGMAX:
    case DML_OPERATOR_ROI_POOLING:
    case DML_OPERATOR_BATCH_NORMALIZATION:
    case DML_OPERATOR_LP_POOLING:
    case DML_OPERATOR_LP_POOLING1:
    case DML_OPERATOR_AVERAGE_POOLING1:
        hr = ml->CompileOperator(op.Get(), DML_EXECUTION_FLAG_NONE, IID_PPV_ARGS(&compiled));
        if (SUCCEEDED(hr))
            return ExecuteCompiled(d, ml, compiled.Get(), desc.Type, inputs, outputs);
        if (hr != DXGI_ERROR_UNSUPPORTED)
            return hr;
        break;
    default:
        break;
    }
    // The Generic 1.0 compiler throws HRESULT_FROM_WIN32(ERROR_UNHANDLED_EXCEPTION)
    // on integer convolution and matmul. Select our explicit lowering only for
    // composite descriptors on an ABI-matched adapter, after DML schema validation.
    switch (desc.Type) {
#define BIND(name, ...) case DML_OPERATOR_##name:
#include "directml_bindings.inc"
#undef BIND
    case DML_OPERATOR_JOIN:
    case DML_OPERATOR_SPLIT:
    case DML_OPERATOR_QUANTIZE:
    case DML_OPERATOR_DEQUANTIZE:
        return Composite{}.Run(d, ml, desc, inputs, outputs);
    default:
        break;
    }
    hr = ml->CompileOperator(op.Get(), DML_EXECUTION_FLAG_NONE, IID_PPV_ARGS(&compiled));
    if (hr == DXGI_ERROR_UNSUPPORTED)
        return VectorCall{}.Run(d, ml, desc, inputs, outputs);
    if (FAILED(hr))
        return hr;
    return ExecuteCompiled(d, ml, compiled.Get(), desc.Type, inputs, outputs);
}
} // namespace elish
