#pragma once
// Reuse the same DSP kernels on the application's D3D12 context. This path
// never opens a second device, calls DirectML recursively or uses a host kernel.
struct DdiTransport {
    Queue *queue;
    const Command *cmd;
    HvxReply *reply;
    HRESULT Execute(ELISH_VECTOR_CONFIG cfg, const float *a, const float *b, std::span<float> out) {
        if (!ElishValidVector(&cfg) || !a)
            return E_INVALIDARG;
        UINT produced = cfg.fn >= V_ROW_DOT && cfg.fn <= V_ROW_INT_DOT ? cfg.count / cfg.group : cfg.count;
        if (out.size() != produced)
            return E_INVALIDARG;
        ELISH_VECTOR_INPUT tile{};
        tile.config = cfg;
        memcpy(tile.values[0], a, 4 * (cfg.fn == V_LOOKUP ? cfg.params[0] : cfg.count));
        if (b)
            memcpy(tile.values[1], b, 4 * cfg.count);
        auto hr = RunPacket(queue, *cmd, 0, sizeof(ELISH_VECTOR_OUTPUT), reply, (const BYTE *)&tile);
        if (SUCCEEDED(hr))
            memcpy(out.data(), reply->data, out.size_bytes());
        return hr;
    }
};
static HRESULT NativeExecute(Queue *q, const Command &cmd, HvxReply *reply) noexcept {
    try {
        elish::CompositeKernels<DdiTransport> k{};
        k.queue = {q, &cmd, reply};
        auto &p = cmd.plan.native;
        auto fn = cmd.plan.fn;
        k.nin = p.inputs;
        k.nout = 1;
        std::vector<float> data;
        for (UINT i = 0; i <= p.inputs; i++) {
            auto &t = p.io[i];
            bool out = i == p.inputs;
            data.resize(t.extent);
            if (!out)
                k.test(Access(q, cmd, i, 0, t.extent * 4, (BYTE *)data.data(), false));
            UINT pad = fn == Function::Attn;
            auto type = out && fn == Function::Arg ? k.W : k.F;
            DML_BUFFER_TENSOR_DESC buf{type,        DML_TENSOR_FLAG_NONE, 4 - pad,
                                       t.dim + pad, t.stride + pad,       4ull * t.extent};
            DML_TENSOR_DESC desc{DML_TENSOR_TYPE_BUFFER, &buf};
            auto &dst = out ? k.y[0] : k.x[i];
            dst.bind(&desc, {data.data(), 4ull * t.extent}, out);
            if (!out)
                dst.view = {};
        }
        auto &y = k.y[0];
        if (fn == Function::Mvn) {
            auto &t = p.io[0];
            UINT n = k.x[0].count(), width = 1;
            for (UINT j = 0; j < 4; j++)
                if (p.axes & (1u << j))
                    width *= t.dim[j];
            std::vector<float> packed(n);
            std::vector<UINT> order(n);
            for (UINT j = 0; j < n; j++) {
                UINT inner = j % width, outer = j / width, index = 0, stride = 1;
                for (int d = 3; d >= 0; --d) {
                    UINT &v = (p.axes & (1u << d)) ? inner : outer;
                    index += (v % t.dim[d]) * stride;
                    v /= t.dim[d];
                    stride *= t.dim[d];
                }
                order[j] = index;
                packed[j] = k.x[0].v[index];
            }
            auto z = k.op(V_MEAN_VARIANCE_NORMALIZATION2, packed, {}, width, p.scalar, float(p.variance));
            for (UINT j = 0; j < n; j++)
                y.v[order[j]] = z[j];
        } else if (fn == Function::Batch)
            k.batchNorm(p.scalar, false, false);
        else if (fn == Function::Roi) {
            DML_ROI_POOLING_OPERATOR_DESC roi{};
            roi.SpatialScale = p.scalar;
            k.roiMax(roi);
        } else if (fn == Function::Arg)
            k.rankRows(std::countr_zero(p.axes), 1, p.largest, true);
        else if (fn == Function::Attn) {
            DML_MULTIHEAD_ATTENTION1_OPERATOR_DESC attn{};
            attn.Scale = p.scalar;
            k.attention(attn, p.heads, p.kvHeads);
        } else {
            DML_OPERATOR_DESC acts[3] = {{p.gates[0]}, {p.gates[1]}, {p.gates[2]}};
            auto run = [&](auto desc, UINT count, UINT gates) {
                desc.ActivationDescCount = count;
                desc.ActivationDescs = acts;
                k.recurrent(desc, gates);
            };
            if (fn == Function::Rnn)
                run(DML_RNN_OPERATOR_DESC{}, 1, 1);
            else if (fn == Function::Gru) {
                DML_GRU_OPERATOR_DESC gru{};
                gru.LinearBeforeReset = p.linear;
                run(gru, 2, 3);
            } else if (fn == Function::Lstm)
                run(DML_LSTM_OPERATOR_DESC{}, 3, 4);
            else
                return E_INVALIDARG;
        }
        k.check(y.count() == data.size());
        y.validate();
        y.store();
        return Access(q, cmd, p.inputs, 0, UINT(data.size() * 4), (BYTE *)data.data(), true);
    } catch (HRESULT hr) {
        return hr;
    } catch (const std::bad_alloc &) {
        return E_OUTOFMEMORY;
    } catch (...) {
        return E_INVALIDARG;
    }
}
