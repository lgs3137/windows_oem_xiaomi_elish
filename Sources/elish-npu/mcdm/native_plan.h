#pragma once
// Inbox DirectML 1.15 ARM64 tensor metadata. All data is copied into the
// recorded command. Never retain a pointer into a runtime creation buffer.
struct NativePlan {
    Tensor io[6]; // Dense input bindings followed by the sole supported output.
    UINT inputs, outputSlot, axes, heads, kvHeads;
    float scalar;
    bool variance, largest, linear;
    DML_OPERATOR_TYPE gates[3];
    static bool Same(const Tensor &a, const Tensor &b) { return !memcmp(a.dim, b.dim, sizeof a.dim); }
    static UINT Elements(const Tensor &t) { return t.dim[0] * t.dim[1] * t.dim[2] * t.dim[3]; }
    static bool Sequence(Tensor &t, const UINT64 *w, bool out) {
        // Attention tensors are padded to [1,1,batch,sequence,width].
        if (w[0] || w[1] || w[2] != 5 || w[3] != 1 || w[4] != 1 || w[18] || !w[19] || w[19] > ELISH_LANES)
            return false;
        t.dim[0] = 1;
        t.extent = (UINT)w[19];
        UINT count = 1;
        UINT64 end = 1;
        for (int j = 3; j >= 1; --j) {
            if (!w[4 + j] || w[4 + j] > ELISH_LANES / count || w[9 + j] > ELISH_LANES)
                return false;
            t.dim[j] = (UINT)w[4 + j];
            t.stride[j] = (UINT)w[9 + j];
            if (out && t.dim[j] > 1 && t.stride[j] != count)
                return false;
            count *= t.dim[j];
            end += UINT64(t.dim[j] - 1) * t.stride[j];
        }
        return end <= t.extent && (!out || count == t.extent);
    }
    bool Parse(Function fn, const UINT64 *w) {
        inputs = 1;
        outputSlot = 1;
        auto field = [&](UINT i) {
            UINT v;
            memcpy(&v, (const BYTE *)w + 4 * i, 4);
            return v;
        };
        auto real = [&](UINT i) {
            scalar = std::bit_cast<float>(field(i));
            return std::isfinite(scalar);
        };
        auto read = [&](UINT i, UINT off, UINT type = 0) {
            return io[i].Parse(w + off, i == inputs, type) && Elements(io[i]) <= ELISH_LANES;
        };
        auto &a = io[0];
        if (fn == Function::Attn) {
            inputs = 3;
            outputSlot = 12;
            for (UINT i = 0; i < 12; i++)
                if (w[21 * i + 20] != (i >= 3))
                    return false;
            if (w[292] != 1 || w[313] != 1 || w[314] || !real(630) || field(631) || !w[316] || !w[317] ||
                w[316] > ELISH_LANES || w[317] > ELISH_LANES || w[316] % w[317] || w[318] || w[319])
                return false;
            for (UINT i = 0; i < 4; i++)
                if (!Sequence(io[i], w + (i == 3 ? 252 : 21 * i), i == 3))
                    return false;
            heads = (UINT)w[316];
            kvHeads = (UINT)w[317];
            auto q = a.dim, k = io[1].dim, v = io[2].dim, o = io[3].dim;
            return q[1] == k[1] && q[1] == v[1] && q[1] == o[1] && q[2] == o[2] && k[2] == v[2] && !(q[3] % heads) &&
                   !(k[3] % kvHeads) && !(v[3] % kvHeads) && q[3] / heads == k[3] / kvHeads &&
                   o[3] == v[3] / kvHeads * heads && UINT64(q[1]) * q[2] * k[2] * (q[3] + o[3]) <= 1048576;
        }
        if (!read(0, 0))
            return false;
        if (fn == Function::Arg) {
            if (!read(1, 20, 2) || w[41] || w[43] || !w[42] || w[42] > 8 || (w[42] & (w[42] - 1)))
                return false;
            axes = (UINT)w[42];
            largest = w[40] == 0;
            for (UINT j = 0; j < 4; j++)
                if (io[1].dim[j] != (axes & (1u << j) ? 1 : a.dim[j]))
                    return false;
            return true;
        }
        if (fn == Function::Mvn) {
            outputSlot = 3;
            axes = (UINT)w[83];
            Trace("MVN flags", (UINT)w[84], w[85]);
            variance = w[85] != 0;
            return w[40] == 1 && w[61] == 1 && read(1, 62) && Same(a, io[1]) && !w[82] && w[83] && w[83] <= 15 &&
                   w[84] == 1 && w[85] <= 1 && real(172) && scalar >= 0 && !field(173) && !w[87] && !field(176) &&
                   field(177) == 1 && !w[89] && !field(180);
        }
        if (fn == Function::Batch) {
            inputs = outputSlot = 5;
            for (UINT i = 1; i < 5; i++)
                if (!read(i, 20 * i) || io[i].dim[1] != a.dim[1] || Elements(io[i]) != a.dim[1])
                    return false;
            return read(5, 100) && Same(a, io[5]) && !w[120] && !w[121] && w[122] == 1 && real(246) && scalar >= 0 &&
                   !field(247) && !w[124] && !field(250) && field(251) == 1 && !w[126] && !field(254);
        }
        if (fn == Function::Roi) {
            inputs = outputSlot = 2;
            return read(1, 20) && read(2, 40) && w[60] == 2 && !w[61] && real(124) && scalar > 0 &&
                   field(125) == io[2].dim[2] && field(127) == io[2].dim[3] && !field(126) && !field(128) &&
                   !field(129) && !field(130) && io[1].dim[3] == 5 && Elements(io[1]) == 5 * io[2].dim[0] &&
                   a.dim[1] == io[2].dim[1] && UINT64(io[2].extent) * a.dim[2] * a.dim[3] <= 1048576;
        }
        if (fn != Function::Rnn && fn != Function::Gru && fn != Function::Lstm)
            return false;
        inputs = 3;
        outputSlot = fn == Function::Lstm ? 9 : 7;
        UINT sequence = fn == Function::Lstm ? 186 : 144;
        for (UINT j = 60; j < sequence; j += 21)
            if (w[j + 20] != 1)
                return false;
        if (!read(1, 20) || !read(2, 40) || !read(3, sequence) || w[sequence + 20])
            return false;
        auto x = a.dim, b = io[1].dim, r = io[2].dim, y = io[3].dim;
        UINT n = fn == Function::Rnn ? 1 : fn == Function::Gru ? 3 : 4;
        if (x[0] != 1 || x[1] * x[2] > 256 || b[0] != 1 || b[1] != 1 || r[0] != 1 || r[1] != 1 || b[3] != x[3] ||
            b[2] != r[2] || r[2] != r[3] * n || y[0] != x[1] || y[1] != 1 || y[2] != x[2] || y[3] != r[3])
            return false;
        if (fn == Function::Lstm && w[227] != 1)
            return false;
        UINT start = fn == Function::Lstm ? 228 : 165;
        if (w[start])
            return false;
        for (UINT j = 0; j < (fn == Function::Rnn ? 1u : fn == Function::Gru ? 2u : 3u); j++) {
            UINT64 id = w[start + 1 + 2 * j];
            if (id != 9 && id != 12 && id != 16)
                return false;
            gates[j] = id == 9    ? DML_OPERATOR_ACTIVATION_RELU
                       : id == 12 ? DML_OPERATOR_ACTIVATION_SIGMOID
                                  : DML_OPERATOR_ACTIVATION_TANH;
        }
        if (fn == Function::Rnn)
            return !w[170] && !w[171];
        if (fn == Function::Gru) {
            linear = w[175] != 0;
            return !w[174] && w[175] <= 1 && !w[176];
        }
        return !w[241] && !field(485) && !w[243] && !w[244] && !field(490);
    }
};
