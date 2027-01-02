// Standalone ARM64 client. Build with the Windows SDK and MSVC in this directory.
// cl /std:c++20 /EHsc /MT native_client.cpp dxcore.lib d3d12.lib directml.lib
// No private device handles, D3DKMT calls, extension headers, or CPU fallback.
#define DML_TARGET_VERSION_USE_LATEST
#include <windows.h>
#include <initguid.h>
#include <dxcore.h>
#include <cmath>
#include <cstdio>
#include "directml_execute.h"
using Microsoft::WRL::ComPtr;

static HRESULT Run(IDXCoreAdapter *adapter) {
    ComPtr<ID3D12Device> dev;
    ComPtr<IDMLDevice> ml;
    HRESULT hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_1_0_GENERIC, IID_PPV_ARGS(&dev));
    if (FAILED(hr))
        return hr;
    if (FAILED(hr = DMLCreateDevice(dev.Get(), DML_CREATE_DEVICE_FLAG_NONE, IID_PPV_ARGS(&ml))))
        return hr;
    auto id = dev->GetAdapterLuid();
    printf("Hardware NPU LUID=%08lx:%08lx\n", id.HighPart, id.LowPart);
    UINT sizes[] = {1, 3, 1, 2}, axis = 1;
    float input[] = {2, 0, 4, 1, 6, 2}, output[6]{};
    DML_BUFFER_TENSOR_DESC buf{DML_TENSOR_DATA_TYPE_FLOAT32, DML_TENSOR_FLAG_NONE, 4, sizes, nullptr, sizeof(input)};
    DML_TENSOR_DESC tensor{DML_TENSOR_TYPE_BUFFER, &buf};
    DML_MEAN_VARIANCE_NORMALIZATION2_OPERATOR_DESC mvn{&tensor, nullptr, nullptr, &tensor, 1, &axis, TRUE, TRUE, .25f};
    DML_OPERATOR_DESC desc{DML_OPERATOR_MEAN_VARIANCE_NORMALIZATION2, &mvn};
    ComPtr<IDMLOperator> op;
    ComPtr<IDMLCompiledOperator> compiled;
    if (FAILED(hr = ml->CreateOperator(&desc, IID_PPV_ARGS(&op))))
        return hr;
    hr = ml->CompileOperator(op.Get(), DML_EXECUTION_FLAG_NONE, IID_PPV_ARGS(&compiled));
    printf("MVN2 CompileOperator=%08lx\n", hr);
    if (FAILED(hr))
        return hr;
    elish::Buffer in[] = {{input, sizeof(input)}, {}, {}}, out[] = {{output, sizeof(output)}};
    for (int pass = 0; pass < 2; ++pass) {
        if (FAILED(hr = elish::ExecuteCompiled(dev.Get(), ml.Get(), compiled.Get(), desc.Type, in, out)))
            return hr;
        for (UINT i = 0; i < 6; ++i) {
            float mean = (i % 2 ? 1.f : 4.f) * (pass ? -1.f : 1.f);
            float expected = (input[i] - mean) / std::sqrt((i % 2 ? 2.f : 8.f) / 3.f + .25f);
            if (!std::isfinite(output[i]) || std::abs(output[i] - expected) > 1e-5f)
                return E_FAIL;
            input[i] = -input[i];
        }
    }
    puts("PASS MVN2 repeated execution, 12 values checked");
    return S_OK;
}
int main() {
    ComPtr<IDXCoreAdapterFactory> factory;
    ComPtr<IDXCoreAdapterList> list;
    if (FAILED(DXCoreCreateAdapterFactory(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateAdapterList(1, &DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU, IID_PPV_ARGS(&list))))
        return 1;
    for (UINT i = 0; i < list->GetAdapterCount(); ++i) {
        ComPtr<IDXCoreAdapter> adapter;
        bool hardware = false;
        if (FAILED(list->GetAdapter(i, IID_PPV_ARGS(&adapter))) ||
            FAILED(adapter->GetProperty(DXCoreAdapterProperty::IsHardware, &hardware)) || !hardware ||
            adapter->IsAttributeSupported(DXCORE_HARDWARE_TYPE_ATTRIBUTE_GPU))
            continue;
        HRESULT hr = Run(adapter.Get());
        if (FAILED(hr))
            printf("Failed hr=%08lx\n", hr);
        return FAILED(hr) ? 3 : 0;
    }
    return 2;
}
