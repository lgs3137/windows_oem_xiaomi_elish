#pragma once
#include "directml_dispatch.h"
#include <cmath>
#include <array>
namespace elish {
struct TestTensor {
    UINT dims[4];
    std::vector<float> data;
    DML_BUFFER_TENSOR_DESC buf = {};
    DML_TENSOR_DESC tensor = {};
    TestTensor(UINT n, UINT c, UINT h, UINT w) : dims{n, c, h, w}, data(n * c * h * w) {
        buf.DataType = DML_TENSOR_DATA_TYPE_FLOAT32;
        buf.DimensionCount = 4;
        buf.Sizes = dims;
        buf.TotalTensorSizeInBytes = data.size() * 4;
        tensor = {DML_TENSOR_TYPE_BUFFER, &buf};
    }
    void Bytes(std::initializer_list<BYTE> v = {}) {
        buf.DataType = DML_TENSOR_DATA_TYPE_UINT8;
        buf.TotalTensorSizeInBytes = (data.size() + 3) & ~size_t(3);
        if (v.size() == data.size())
            memcpy(data.data(), v.begin(), v.size());
    }
    void Words(std::initializer_list<UINT> v) {
        buf.DataType = DML_TENSOR_DATA_TYPE_UINT32;
        if (v.size() == data.size())
            memcpy(data.data(), v.begin(), 4 * v.size());
    }
    void Rank(UINT rank) {
        buf.DimensionCount = rank;
        buf.Sizes = dims + 4 - rank;
    }
    Buffer View() { return {data.data(), buf.TotalTensorSizeInBytes}; }
};
#include "directml_vector_cases.h"
#include "directml_extra_cases.h"
#include "directml_network_cases.h"
#include "directml_layout_cases.h"
#include "directml_spatial_cases.h"
inline HRESULT Cases(ID3D12Device *d, IDMLDevice *ml, bool nativeOnly) {
    HRESULT result = S_OK;
    UINT passed = 0, checked = 0, types = 0;
    // SDK 10.0.28000.0 has contiguous type IDs through UNFOLD. SCATTER
    // and SCATTER_ELEMENTS are aliases. Count successful types only once.
    std::array<bool, DML_OPERATOR_UNFOLD + 1> seen{};
    std::array<bool, DML_OPERATOR_UNFOLD + 1> built{};
    UINT compiledTypes = 0;
    auto completed = []() -> UINT64 {
        NPU_STATS stats = {};
        DWORD size = 0;
        HANDLE h = CreateFileW(ELISH_CDSP_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return UINT64_MAX;
        BOOL ok = DeviceIoControl(h, NPU_IOCTL_STATS, nullptr, 0, &stats, sizeof stats, &size, nullptr);
        CloseHandle(h);
        return ok && size == sizeof stats && stats.Version == 1 ? stats.Completed : UINT64_MAX;
    };
    auto run = [&](const char *name, DML_OPERATOR_TYPE type, const void *op, std::initializer_list<Buffer> inputs,
                   TestTensor &primary, std::initializer_list<TestTensor *> extra = {}) {
        std::vector<TestTensor *> all{&primary};
        all.insert(all.end(), extra.begin(), extra.end());
        std::vector<Buffer> outputs;
        std::vector<std::vector<float>> refs;
        for (auto t : all) {
            if (!t) {
                outputs.push_back({});
                refs.emplace_back();
                continue;
            }
            outputs.push_back(t->View());
            refs.push_back(t->data);
            memset(t->data.data(), 0xff, t->data.size() * 4);
        }
        auto start = completed();
        DML_OPERATOR_DESC desc{type, op};
        std::span<const Buffer> in(inputs.begin(), inputs.size());
        HRESULT hr;
        if (nativeOnly) {
            // No vendor lowering. Preserve the HRESULT of each public API call.
            ComPtr<IDMLOperator> raw;
            ComPtr<IDMLCompiledOperator> compiled;
            hr = ml->CreateOperator(&desc, IID_PPV_ARGS(&raw));
            printf("Native case=%s type=%u create=%08lx", name, UINT(type), hr);
            if (SUCCEEDED(hr)) {
                hr = ml->CompileOperator(raw.Get(), DML_EXECUTION_FLAG_NONE, IID_PPV_ARGS(&compiled));
                printf(" compile=%08lx", hr);
            }
            puts("");
            fflush(stdout);
            if (SUCCEEDED(hr)) {
                if (!built.at(type)) {
                    ++compiledTypes;
                    built[type] = true;
                }
                hr = ExecuteCompiled(d, ml, compiled.Get(), type, in, outputs);
            }
        } else {
            hr = Dispatch(d, ml, desc, in, outputs);
        }
        auto end = completed();
        UINT bad = 0, total = 0;
        if (SUCCEEDED(hr))
            for (size_t slot = 0; slot < all.size(); slot++)
                if (all[slot]) {
                    auto &out = *all[slot];
                    auto &expected = refs[slot];
                    total += UINT(expected.size());
                    for (size_t i = 0; i < expected.size(); i++) {
                        if (out.buf.DataType == DML_TENSOR_DATA_TYPE_UINT8) {
                            if (((BYTE *)out.data.data())[i] != BYTE(expected[i]))
                                ++bad;
                            continue;
                        }
                        if (out.buf.DataType == DML_TENSOR_DATA_TYPE_INT32) {
                            if (std::bit_cast<int>(out.data[i]) != int(expected[i]))
                                ++bad;
                            continue;
                        }
                        if (out.buf.DataType == DML_TENSOR_DATA_TYPE_UINT32) {
                            if (memcmp(&out.data[i], &expected[i], 4))
                                ++bad;
                            continue;
                        }
                        if (!std::isfinite(out.data[i]) ||
                            std::fabs(out.data[i] - expected[i]) > 1e-5f * (1 + std::fabs(expected[i]))) {
                            if (!bad)
                                printf("  mismatch %zu got=%g expected=%g\n", i, out.data[i], expected[i]);
                            ++bad;
                        }
                    }
                }
        if (bad || (SUCCEEDED(hr) && (end == UINT64_MAX || end <= start)))
            hr = E_FAIL;
        if (SUCCEEDED(hr)) {
            ++passed;
            checked += total;
            if (!seen.at(type)) {
                ++types;
                seen[type] = true;
            }
        }
        printf("DirectML case=%s hr=%08lx checked=%u wrong=%u type=%u jobs=%llu\n", name, hr, total, bad, UINT(type),
               end - start);
        if (FAILED(hr))
            result = hr;
    };
    TestTensor a(1, 2, 257, 3), b(1, 2, 7, 257), c(1, 2, 3, 7), y(1, 2, 3, 7);
    for (UINT i = 0; i < a.data.size(); i++)
        a.data[i] = float(int(i % 5) - 2);
    for (UINT i = 0; i < b.data.size(); i++)
        b.data[i] = float(int(i % 7) - 3);
    for (UINT n = 0; n < 2; n++)
        for (UINT i = 0; i < 3; i++)
            for (UINT j = 0; j < 7; j++) {
                UINT pos = (n * 3 + i) * 7 + j;
                c.data[pos] = float(i + j);
                y.data[pos] = 3 * c.data[pos];
                for (UINT k = 0; k < 257; k++)
                    y.data[pos] += 2 * a.data[(n * 257 + k) * 3 + i] * b.data[(n * 7 + j) * 257 + k];
            }
    DML_GEMM_OPERATOR_DESC gemm = {
        &a.tensor, &b.tensor, &c.tensor, &y.tensor, DML_MATRIX_TRANSFORM_TRANSPOSE, DML_MATRIX_TRANSFORM_TRANSPOSE, 2, 3};
    run("GEMM-NTail-K257-batch-transpose-C", DML_OPERATOR_GEMM, &gemm, {a.View(), b.View(), c.View()}, y);
    TestTensor x(1, 2, 5, 5), filter(2, 2, 3, 3), bias(1, 2, 1, 1), z(1, 2, 3, 3);
    for (UINT i = 0; i < 50; i++)
        x.data[i] = float(int(i % 11) - 6);
    for (UINT i = 0; i < 36; i++)
        filter.data[i] = float(int(i % 5) - 2);
    bias.data[0] = 1;
    bias.data[1] = -2;
    for (int co = 0; co < 2; co++)
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                float v = bias.data[co];
                for (int ci = 0; ci < 2; ci++)
                    for (int h = 0; h < 3; h++)
                        for (int w = 0; w < 3; w++) {
                            int r = 2 * i + h - 1, col = 2 * j + w - 1;
                            if (r >= 0 && col >= 0 && r < 5 && col < 5)
                                v += x.data[ci * 25 + r * 5 + col] * filter.data[((co * 2 + ci) * 3 + h) * 3 + w];
                        }
                z.data[co * 9 + i * 3 + j] = max(0.f, v);
            }
    UINT ones[] = {1, 1}, two[] = {2, 2}, zero[] = {0, 0};
    DML_ACTIVATION_RELU_OPERATOR_DESC relu = {};
    DML_OPERATOR_DESC act = {DML_OPERATOR_ACTIVATION_RELU, &relu};
    DML_CONVOLUTION_OPERATOR_DESC conv = {&x.tensor,
                                          &filter.tensor,
                                          &bias.tensor,
                                          &z.tensor,
                                          DML_CONVOLUTION_MODE_CROSS_CORRELATION,
                                          DML_CONVOLUTION_DIRECTION_FORWARD,
                                          2,
                                          two,
                                          ones,
                                          ones,
                                          ones,
                                          zero,
                                          1,
                                          &act};
    run("Convolution-bias-stride-pad-ReLU", DML_OPERATOR_CONVOLUTION, &conv, {x.View(), filter.View(), bias.View()}, z);
    TestTensor pooled(1, 2, 2, 2);
    UINT window[] = {3, 3};
    for (bool maximum : {false, true}) {
        for (UINT i = 0; i < 8; i++) {
            float v = maximum ? -INFINITY : 0;
            for (UINT r = 0; r < 3; r++)
                for (UINT j = 0; j < 3; j++) {
                    float f = x.data[25 * (i / 4) + (i % 4 / 2 * 2 + r) * 5 + (i % 2) * 2 + j];
                    v = maximum ? max(f, v) : f + v;
                }
            pooled.data[i] = maximum ? v : v / 9;
        }
        DML_AVERAGE_POOLING_OPERATOR_DESC avg = {&x.tensor, &pooled.tensor, 2, two, window, zero, zero, FALSE};
        DML_MAX_POOLING_OPERATOR_DESC mx = {&x.tensor, &pooled.tensor, 2, two, window, zero, zero};
        if (maximum)
            run("MaxPool", DML_OPERATOR_MAX_POOLING, &mx, {x.View()}, pooled);
        else
            run("AveragePool", DML_OPERATOR_AVERAGE_POOLING, &avg, {x.View()}, pooled);
    }
    UINT axes[] = {2, 3};
    TestTensor reduced(1, 2, 1, 1);
    for (UINT fn = 2; fn <= 11; fn++) {
        static const char *names[] = {"",          "",    "Mean", "L1",      "L2",  "LogSum",
                                      "LogSumExp", "Max", "Min",  "Product", "Sum", "SumSquare"};
        for (UINT i = 0; i < 50; i++)
            x.data[i] = fn == 5 || fn == 6 ? float(i % 3) : fn == 9 ? float(i % 3 == 0 ? 2 : -1) : float(int(i % 9) - 5);
        for (UINT ch = 0; ch < 2; ch++) {
            double v = fn == 7 ? -INFINITY : fn == 8 ? INFINITY : fn == 9 ? 1. : 0.;
            for (UINT i = 0; i < 25; i++) {
                double f = x.data[ch * 25 + i];
                switch (fn) {
                case 3:
                    v += std::fabs(f);
                    break;
                case 4:
                case 11:
                    v += f * f;
                    break;
                case 6:
                    v += std::exp(f);
                    break;
                case 7:
                    v = max(f, v);
                    break;
                case 8:
                    v = min(f, v);
                    break;
                case 9:
                    v *= f;
                    break;
                default:
                    v += f;
                }
            }
            reduced.data[ch] = (float)(fn == 2 ? v / 25 : fn == 4 ? std::sqrt(v) : fn == 5 || fn == 6 ? std::log(v) : v);
        }
        DML_REDUCE_OPERATOR_DESC red = {(DML_REDUCE_FUNCTION)fn, &x.tensor, &reduced.tensor, 2, axes};
        run(names[fn], DML_OPERATOR_REDUCE, &red, {x.View()}, reduced);
    }
    VectorCases(run);
    ExtraCases(run);
    NetworkCases(run);
    LayoutCases(run);
    SpatialCases(run);
    if (nativeOnly)
        printf("Native CompileOperator types=%u/%u executed=%u/%u\n", compiledTypes, UINT(DML_OPERATOR_UNFOLD), types, UINT(DML_OPERATOR_UNFOLD));
    printf("NPU operator cases passed=%u checked=%u types=%u/%u\n", passed, checked, types, UINT(DML_OPERATOR_UNFOLD));
    for (UINT i = 1; i <= DML_OPERATOR_UNFOLD; i++)
        if (!seen[i]) {
            printf("Missing successful DML type=%u\n", i);
            if (SUCCEEDED(result))
                result = E_FAIL;
        }
    return result;
}
} // namespace elish
