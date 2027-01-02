#pragma once
#include "directml_vector.h"
#include <bit>
#include <algorithm>
#include <stdexcept>

namespace elish {
// Composite kernels use one hardware context per Dispatch. Host-side buffers
// hold logical elements, regardless of physical stride or zero-stride broadcast.
template <class Transport> struct CompositeKernels {
    using Vec = std::vector<float>;
    using Shape = std::vector<UINT>;
    using DT = DML_TENSOR_DATA_TYPE;
    static constexpr DT F = DML_TENSOR_DATA_TYPE_FLOAT32, U = DML_TENSOR_DATA_TYPE_UINT8, S = DML_TENSOR_DATA_TYPE_INT8,
                        I = DML_TENSOR_DATA_TYPE_INT32, W = DML_TENSOR_DATA_TYPE_UINT32;
    static void check(bool ok) {
        if (!ok)
            throw HRESULT(E_INVALIDARG);
    }
    static void support(bool ok) {
        if (!ok)
            throw HRESULT(DXGI_ERROR_UNSUPPORTED);
    }
    static void test(HRESULT hr) {
        if (FAILED(hr))
            throw hr;
    }
    static UINT size(const Vec &a) { return UINT(a.size()); }
    static UINT prod(const Shape &d, UINT start = 0) {
        UINT n = 1;
        for (; start < d.size(); start++)
            n *= d[start];
        return n;
    }
    struct Tensor {
        bool bits = false;
        DT type{};
        Shape d;
        Vec v;
        Buffer view{};
        explicit operator bool() const { return !v.empty(); }
        UINT count() const { return UINT(v.size()); }
        UINT dim(UINT i) const { return d.at(i); }
        float operator[](UINT i) const { return v.at(i); }
        float param(UINT i = 0, float fallback = 0) const { return !*this ? fallback : v.at(count() == 1 ? 0 : i); }
        void bind(const DML_TENSOR_DESC *t, Buffer b, bool out) {
            if (!t) {
                check(!b.data && !b.bytes && !b.owned);
                return;
            }
            check(t->Type == DML_TENSOR_TYPE_BUFFER && t->Desc && b.data && (!out || !b.owned));
            auto p = static_cast<const DML_BUFFER_TENSOR_DESC *>(t->Desc);
            type = p->DataType;
            view = b;
            support(type == F || type == U || type == S || type == I || type == W);
            check(p->DimensionCount && p->DimensionCount <= 8 && p->Sizes && p->TotalTensorSizeInBytes <= b.bytes &&
                  !(p->TotalTensorSizeInBytes % 4));
            d.assign(p->Sizes, p->Sizes + p->DimensionCount);
            UINT bytes = type == U || type == S ? 1 : 4, n = 1;
            Shape strides(d.size());
            UINT64 extent = 1;
            for (int j = int(d.size()) - 1; j >= 0; j--) {
                check(d[j] > 0);
                support(d[j] <= ELISH_LANES / n);
                strides[j] = p->Strides ? p->Strides[j] : n;
                support(!out || d[j] == 1 || strides[j] == n);
                n *= d[j];
                extent += UINT64(d[j] - 1) * strides[j];
                check(extent <= p->TotalTensorSizeInBytes / bytes && extent <= 1048576);
            }
            v.resize(n);
            if (out)
                return;
            for (UINT k = 0; k < n; k++) {
                UINT off = 0, r = k;
                for (int j = int(d.size()) - 1; j >= 0; j--) {
                    off += r % d[j] * strides[j];
                    r /= d[j];
                }
                const BYTE *src = (const BYTE *)b.data + off * bytes;
                if (type == F || bits)
                    memcpy(&v[k], src, 4);
                else if (type == U)
                    v[k] = float(*src);
                else if (type == S)
                    v[k] = float((signed char)*src);
                else {
                    UINT val;
                    memcpy(&val, src, 4);
                    double value = type == I ? double(int(val)) : double(val);
                    support(std::fabs(value) <= 16777216);
                    v[k] = float(value);
                }
            }
        }
        void validate() const {
            check(count() == prod(d));
            if (type == F || bits)
                return;
            for (float x : v)
                check(std::isfinite(x) && std::trunc(x) == x &&
                      (type == U   ? x >= 0 && x <= 255
                       : type == S ? x >= -128 && x <= 127
                       : type == I ? x >= -2147483648.f && x < 2147483648.f
                                   : x >= 0 && x < 4294967296.f));
        }
        void store() const {
            auto dst = (BYTE *)view.data;
            if (type == F || bits)
                memcpy(dst, v.data(), 4 * v.size());
            else
                for (UINT k = 0; k < count(); k++) {
                    if (type == U || type == S)
                        dst[k] = BYTE(int(v[k]));
                    else {
                        UINT word = type == W ? UINT(v[k]) : UINT(int(v[k]));
                        memcpy(dst + 4 * k, &word, 4);
                    }
                }
        }
    };
    std::array<Tensor, 16> x, y;
    Transport queue;
    UINT nin = 0, nout = 0;
    using List = std::vector<const DML_TENSOR_DESC *>;
    void bind(const DML_OPERATOR_DESC &desc, std::span<const Buffer> in, std::span<const Buffer> out) {
        List a, b;
#define ITEMS(...) {__VA_ARGS__}
#define BIND(name, ins, outs)                                                                                              \
    case DML_OPERATOR_##name: {                                                                                            \
        auto p = static_cast<const DML_##name##_OPERATOR_DESC *>(desc.Desc);                                               \
        a = ITEMS ins;                                                                                                     \
        b = ITEMS outs;                                                                                                    \
        break;                                                                                                             \
    }
        switch (desc.Type) {
#include "directml_bindings.inc"
        case DML_OPERATOR_JOIN: {
            auto p = static_cast<const DML_JOIN_OPERATOR_DESC *>(desc.Desc);
            check(p->InputTensors && p->InputCount <= 16);
            for (UINT i = 0; i < p->InputCount; i++)
                a.push_back(p->InputTensors + i);
            b = {p->OutputTensor};
            break;
        }
        case DML_OPERATOR_SPLIT: {
            auto p = static_cast<const DML_SPLIT_OPERATOR_DESC *>(desc.Desc);
            check(p->OutputTensors && p->OutputCount <= 16);
            for (UINT i = 0; i < p->OutputCount; i++)
                b.push_back(p->OutputTensors + i);
            a = {p->InputTensor};
            break;
        }
#define QPARAM(name)                                                                                                       \
    case DML_OPERATOR_##name: {                                                                                            \
        auto p = static_cast<const DML_##name##_OPERATOR_DESC *>(desc.Desc);                                               \
        support(p->QuantizationTensorCount >= 1 && p->QuantizationTensorCount <= 2 && p->QuantizationTensors &&            \
                UINT(p->QuantizationType) == p->QuantizationTensorCount);                                                  \
        a = {p->InputTensor, p->QuantizationTensors};                                                                      \
        if (p->QuantizationTensorCount == 2)                                                                               \
            a.push_back(p->QuantizationTensors + 1);                                                                       \
        b = {p->OutputTensor};                                                                                             \
        break;                                                                                                             \
    }
            QPARAM(QUANTIZE) QPARAM(DEQUANTIZE) default : throw HRESULT(DXGI_ERROR_UNSUPPORTED);
        }
#undef QPARAM
#undef BIND
#undef ITEMS
        nin = UINT(a.size());
        nout = UINT(b.size());
        check(in.size() <= nin && out.size() <= nout && nin <= 16 && nout <= 16);
        if (desc.Type == DML_OPERATOR_RANDOM_GENERATOR)
            x[0].bits = y[0].bits = y[1].bits = true;
        for (UINT i = 0; i < nin; i++)
            x[i].bind(a[i], i < in.size() ? in[i] : Buffer{}, false);
        for (UINT i = 0; i < nout; i++)
            y[i].bind(b[i], i < out.size() ? out[i] : Buffer{}, true);
    }
    Vec op(UINT fn, const Vec &a, const Vec &b = {}, UINT width = 1, float lo = 0, float hi = 0) {
        check(width && width <= ELISH_LANES && !a.empty() && a.size() % width == 0 && (b.empty() || a.size() == b.size()));
        const bool reduce = fn >= V_ROW_DOT && fn <= V_ROW_INT_DOT;
        Vec z(a.size() / (reduce ? width : 1));
        float params[] = {1, 0, lo, hi};
        for (UINT i = 0; i < a.size();) {
            UINT n = min(size(a) - i, ELISH_LANES / width * width);
            ELISH_VECTOR_CONFIG c = {fn, n, width};
            memcpy(c.params, params, 16);
            test(queue.Execute(c, a.data() + i, b.empty() ? nullptr : b.data() + i,
                               std::span<float>(z).subspan(reduce ? i / width : i, reduce ? n / width : n)));
            i += n;
        }
        return z;
    }
    Vec lookup(const Vec &a, const Shape &index, float pad = 0) {
        support(!a.empty() && size(a) <= ELISH_LANES && index.size() <= ELISH_LANES);
        ELISH_VECTOR_CONFIG c = {V_LOOKUP, UINT(index.size()), 1, 0, {size(a), std::bit_cast<UINT>(pad)}};
        Vec idx(index.size()), z(index.size());
        memcpy(idx.data(), index.data(), 4 * idx.size());
        test(queue.Execute(c, a.data(), idx.data(), z));
        return z;
    }
    Vec add(const Vec &a, const Vec &b) { return op(V_ADD, a, b); }
    Vec mul(const Vec &a, const Vec &b) { return op(V_MULTIPLY, a, b); }
    Vec scale(const Vec &a, float k, float b = 0) { return op(V_A_LINEAR, a, {}, 1, k, b); }
    Vec sub(const Vec &a, const Vec &b) { return op(V_SUBTRACT, a, b); }
    Vec quant(const Vec &a, const Vec &s, const Vec &z, DT t) {
        support(t == U || t == S);
        for (float k : s)
            check(k > 0 && std::isfinite(k));
        return op(V_REQUANT, op(V_DIVIDE, a, s), z, 1, t == U ? 0.f : -128.f, t == U ? 255.f : 127.f);
    }
#define D(T) (*static_cast<const DML_##T##_OPERATOR_DESC *>(desc.Desc))
#include "directml_network.h"
#include "directml_quant.h"
#include "directml_layout.h"
#include "directml_training.h"
#undef D
    HRESULT Run(ID3D12Device *dev, IDMLDevice *ml, const DML_OPERATOR_DESC &desc, std::span<const Buffer> in,
                std::span<const Buffer> out) {
        try {
            bind(desc, in, out);
            ComPtr<ID3D12Device> parent;
            test(ml->GetParentDevice(IID_PPV_ARGS(&parent)));
            check(parent.Get() == dev);
            test(queue.Open(dev->GetAdapterLuid()));
            support(network(desc) || arithmetic(desc) || layout(desc) || training(desc));
            for (auto &t : y)
                if (t.view.data)
                    t.validate();
            for (auto &t : y)
                if (t.view.data)
                    t.store();
            return S_OK;
        } catch (HRESULT hr) {
            return hr;
        } catch (const std::out_of_range &) {
            return E_INVALIDARG;
        } catch (const std::bad_alloc &) {
            return E_OUTOFMEMORY;
        }
    }
};
} // namespace elish
