// Included by Composite. Gates follow DirectML's IOFC (LSTM) and ZRH (GRU).
Vec activate(const DML_OPERATOR_DESC &a, const Vec &z) {
    switch (a.Type) {
    case DML_OPERATOR_ACTIVATION_TANH:
        return op(V_A_TANH, z);
    case DML_OPERATOR_ACTIVATION_SIGMOID:
        return op(V_A_SIGMOID, z);
    case DML_OPERATOR_ACTIVATION_RELU:
        return op(V_A_RELU, z);
    default:
        throw HRESULT(DXGI_ERROR_UNSUPPORTED);
    }
}
template <class P> void recurrent(const P &p, UINT gates) {
    const auto &input = x[0], &weights = x[1], &rec = x[2], &bias = x[3];
    const bool lstm = gates == 4, gru = gates == 3;
    const UINT steps = input.dim(1), batch = input.dim(2), features = input.dim(3), hidden = rec.dim(3);
    UINT directions = p.Direction == DML_RECURRENT_NETWORK_DIRECTION_BIDIRECTIONAL ? 2 : 1;
    UINT acts = lstm ? 3 : gru ? 2 : 1, n = gates * hidden;
    support(input.type == F && weights.type == F && rec.type == F && !x[lstm ? 6 : 5] && !x[7]);
    check(input.d == Shape{1, steps, batch, features} && weights.d == Shape{1, directions, n, features} &&
          rec.d == Shape{1, directions, n, hidden});
    check((!bias || bias.count() == directions * 2 * n) && p.ActivationDescs && p.ActivationDescCount == directions * acts);
    const Shape state = {1, directions, batch, hidden};
    check((!x[4] || x[4].d == state) && (!lstm || !x[5] || x[5].d == state));
    check((!y[0] || y[0].d == Shape{steps, directions, batch, hidden}) && (!y[1] || y[1].d == state) &&
          (!y[2] || y[2].d == state));
    support(steps * batch * directions <= 256);
    for (UINT dir = 0; dir < directions; dir++)
        for (UINT b = 0; b < batch; b++) {
            UINT base = (dir * batch + b) * hidden;
            Vec h(hidden), c(hidden), ones(hidden, 1);
            for (UINT j = 0; j < hidden; j++) {
                h[j] = x[4].param(base + j);
                if (lstm)
                    c[j] = x[5].param(base + j);
            }
            auto act = p.ActivationDescs + dir * acts;
            for (UINT it = 0; it < steps; it++) {
                UINT t = (dir || p.Direction == DML_RECURRENT_NETWORK_DIRECTION_BACKWARD) ? steps - 1 - it : it;
                Vec in(n * features), w(n * features), old(n * hidden), r(n * hidden), wb(n), rb(n);
                for (UINT j = 0; j < n; j++) {
                    wb[j] = bias.param(dir * 2 * n + j);
                    rb[j] = bias.param(dir * 2 * n + n + j);
                    for (UINT k = 0; k < features; k++) {
                        in[j * features + k] = input[(t * batch + b) * features + k];
                        w[j * features + k] = weights[(dir * n + j) * features + k];
                    }
                    for (UINT k = 0; k < hidden; k++) {
                        old[j * hidden + k] = h[k];
                        r[j * hidden + k] = rec[(dir * n + j) * hidden + k];
                    }
                }
                Vec wx = add(op(V_ROW_DOT, in, w, features), wb), rh = add(op(V_ROW_DOT, old, r, hidden), rb);
                Vec z = add(wx, rh);
                if constexpr (requires { p.UseClipThreshold; })
                    if (p.UseClipThreshold)
                        z = op(V_CLIP, z, {}, 1, -p.ClipThreshold, p.ClipThreshold);
                auto gate = [&](const Vec &a, UINT i) { return Vec(a.begin() + hidden * i, a.begin() + hidden * (i + 1)); };
                if (lstm) {
                    Vec i = activate(act[0], gate(z, 0)), o = activate(act[0], gate(z, 1)), f;
                    if constexpr (requires { p.CoupleInputForget; })
                        f = p.CoupleInputForget ? sub(ones, i) : activate(act[0], gate(z, 2));
                    c = add(mul(f, c), mul(i, activate(act[1], gate(z, 3))));
                    h = mul(o, activate(act[2], c));
                } else if (gru) {
                    Vec update = activate(act[0], gate(z, 0)), reset = activate(act[0], gate(z, 1)), candidate;
                    if constexpr (requires { p.LinearBeforeReset; }) {
                        if (p.LinearBeforeReset)
                            candidate = mul(reset, gate(rh, 2));
                        else {
                            Vec v = mul(reset, h), rows(hidden * hidden), rr(r.end() - hidden * hidden, r.end());
                            for (UINT j = 0; j < hidden; j++)
                                std::copy(v.begin(), v.end(), rows.begin() + j * hidden);
                            candidate = add(op(V_ROW_DOT, rows, rr, hidden), gate(rb, 2));
                        }
                    }
                    h = add(mul(update, h), mul(sub(ones, update), activate(act[1], add(gate(wx, 2), candidate))));
                } else
                    h = activate(act[0], z);
                if (y[0])
                    std::copy(h.begin(), h.end(), y[0].v.begin() + t * directions * batch * hidden + base);
            }
            if (y[1])
                std::copy(h.begin(), h.end(), y[1].v.begin() + base);
            if (y[2])
                std::copy(c.begin(), c.end(), y[2].v.begin() + base);
        }
}
template <class P> void attention(const P &p, UINT qh, UINT kvh) {
    const auto &q = x[0], &k = x[1], &v = x[2];
    support(q.type == F && k.type == F && v.type == F && !y[1] && !y[2] &&
            p.MaskType == DML_MULTIHEAD_ATTENTION_MASK_TYPE_NONE);
    for (UINT j = 3; j < nin; j++)
        support(!x[j]);
    check(qh && kvh && !(qh % kvh) && std::isfinite(p.Scale));
    UINT batch = q.dim(0), m = q.dim(1), n = k.dim(1), width = q.dim(2) / qh, dv = v.dim(2) / kvh;
    check(width && dv && q.d == Shape{batch, m, qh * width} && k.d == Shape{batch, n, kvh * width} &&
          v.d == Shape{batch, n, kvh * dv});
    check(y[0].d == Shape{batch, m, qh * dv});
    support(UINT64(batch) * m * qh * n * (width + dv) <= 1048576);
    for (UINT b = 0; b < batch; b++)
        for (UINT h = 0; h < qh; h++) {
            UINT kh = h / (qh / kvh);
            Vec a(m * n * width), w(a.size());
            for (UINT i = 0; i < m; i++)
                for (UINT j = 0; j < n; j++)
                    for (UINT l = 0; l < width; l++) {
                        UINT pos = (i * n + j) * width + l;
                        a[pos] = q[((b * m + i) * qh + h) * width + l];
                        w[pos] = k[((b * n + j) * kvh + kh) * width + l];
                    }
            Vec scores = op(V_A_SOFTMAX, scale(op(V_ROW_DOT, a, w, width), p.Scale), {}, n);
            a.resize(m * dv * n);
            w.resize(a.size());
            for (UINT i = 0; i < m; i++)
                for (UINT l = 0; l < dv; l++)
                    for (UINT j = 0; j < n; j++) {
                        UINT pos = (i * dv + l) * n + j;
                        a[pos] = scores[i * n + j];
                        w[pos] = v[((b * n + j) * kvh + kh) * dv + l];
                    }
            Vec value = op(V_ROW_DOT, a, w, n);
            for (UINT i = 0; i < m; i++)
                for (UINT j = 0; j < dv; j++)
                    y[0].v[((b * m + i) * qh + h) * dv + j] = value[i * dv + j];
        }
}
bool network(const DML_OPERATOR_DESC &desc) {
    switch (desc.Type) {
    case DML_OPERATOR_RNN:
        recurrent(D(RNN), 1);
        break;
    case DML_OPERATOR_LSTM:
        recurrent(D(LSTM), 4);
        break;
    case DML_OPERATOR_GRU:
        recurrent(D(GRU), 3);
        break;
    case DML_OPERATOR_MULTIHEAD_ATTENTION:
        attention(D(MULTIHEAD_ATTENTION), D(MULTIHEAD_ATTENTION).HeadCount, D(MULTIHEAD_ATTENTION).HeadCount);
        break;
    case DML_OPERATOR_MULTIHEAD_ATTENTION1:
        attention(D(MULTIHEAD_ATTENTION1), D(MULTIHEAD_ATTENTION1).QueryHeadCount,
                  D(MULTIHEAD_ATTENTION1).KeyValueHeadCount);
        break;
    default:
        return false;
    }
    return true;
}
