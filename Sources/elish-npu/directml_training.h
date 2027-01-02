void batchNorm(float epsilon, bool train, bool grad) {
    auto &a = x[0], &s = x[grad ? 4 : train ? 1 : 3];
    UINT n = a.count(), channels = s.count();
    support(a.type == F && a.d.size() == 4 && s.d == Shape{1, a.dim(1), 1, 1});
    UINT width = n / channels, plane = prod(a.d, 2);
    auto chan = [&](UINT i) { return i / plane % channels; };
    auto spread = [&](const Vec &p) {
        Vec v(n);
        for (UINT i = 0; i < n; i++)
            v[i] = p.at(chan(i));
        return v;
    };
    auto sum = [&](const Vec &v) {
        Vec rows(n);
        for (UINT i = 0; i < n; i++)
            rows[chan(i) * width + i / (plane * channels) * plane + i % plane] = v.at(i);
        return op(V_ROW_DOT, rows, Vec(n, 1), width);
    };
    Vec mean = train && !grad ? scale(sum(a.v), 1.f / width) : x[grad ? 2 : 1].v;
    Vec delta = sub(a.v, spread(mean));
    Vec var = train && !grad ? scale(sum(mul(delta, delta)), 1.f / width) : x[grad ? 3 : 2].v;
    Vec inv = op(V_RECIP, op(V_SQRT, scale(var, 1, epsilon))), norm = mul(delta, spread(inv));
    if (grad) {
        auto &g = x[1].v;
        y[1].v = sum(mul(norm, g));
        y[2].v = sum(g);
        Vec u = g;
        if (train)
            u = sub(g, scale(add(spread(y[2].v), mul(norm, spread(y[1].v))), 1.f / width));
        y[0].v = mul(u, spread(mul(s.v, inv)));
    } else {
        y[0].v = add(mul(norm, spread(s.v)), spread(x[train ? 2 : 4].v));
        if (train) {
            y[1].v = mean;
            y[2].v = var;
            if (x[3])
                y[0].v = add(y[0].v, x[3].v);
        }
    }
}
template <class P> void response(const P &p, bool grad) {
    auto &a = x[0];
    UINT width = p.LocalSize, n = a.count(), channels = a.dim(1), plane = prod(a.d, 2);
    support(p.CrossChannel && width && width % 2 && width <= 255 && a.type == F);
    auto window = [&](const Vec &v) {
        Vec packed(n * width);
        for (UINT i = 0; i < n; i++)
            for (UINT j = 0; j < width; j++) {
                int d = int(j) - int(width / 2), ch = int(i / plane % channels) + d;
                if (ch >= 0 && UINT(ch) < channels)
                    packed[i * width + j] = v.at(UINT(int(i) + d * int(plane)));
            }
        return op(V_ROW_DOT, packed, Vec(packed.size(), 1), width);
    };
    Vec denom = scale(window(mul(a.v, a.v)), p.Alpha / width, p.Bias), power = op(V_CONSTANT_POW, denom, {}, 1, -p.Beta);
    if (!grad)
        y[0].v = mul(a.v, power);
    else {
        Vec g = mul(x[1].v, power);
        y[0].v = sub(g, scale(mul(a.v, window(op(V_DIVIDE, mul(a.v, g), denom))), 2 * p.Beta * p.Alpha / width));
    }
}
bool training(const DML_OPERATOR_DESC &desc) {
    switch (desc.Type) {
    case DML_OPERATOR_BATCH_NORMALIZATION:
        support(!D(BATCH_NORMALIZATION).FusedActivation && D(BATCH_NORMALIZATION).Spatial);
        batchNorm(D(BATCH_NORMALIZATION).Epsilon, false, false);
        break;
    case DML_OPERATOR_BATCH_NORMALIZATION_TRAINING:
        support(!D(BATCH_NORMALIZATION_TRAINING).FusedActivation);
        batchNorm(D(BATCH_NORMALIZATION_TRAINING).Epsilon, true, false);
        break;
    case DML_OPERATOR_BATCH_NORMALIZATION_GRAD:
        batchNorm(D(BATCH_NORMALIZATION_GRAD).Epsilon, false, true);
        break;
    case DML_OPERATOR_BATCH_NORMALIZATION_TRAINING_GRAD:
        batchNorm(D(BATCH_NORMALIZATION_TRAINING_GRAD).Epsilon, true, true);
        break;
    case DML_OPERATOR_LOCAL_RESPONSE_NORMALIZATION:
        response(D(LOCAL_RESPONSE_NORMALIZATION), false);
        break;
    case DML_OPERATOR_LOCAL_RESPONSE_NORMALIZATION_GRAD:
        response(D(LOCAL_RESPONSE_NORMALIZATION_GRAD), true);
        break;
    case DML_OPERATOR_ADAM_OPTIMIZER: {
        auto &p = D(ADAM_OPTIMIZER);
        float t = x[4][0];
        auto &g = x[3].v;
        check(t >= 1 && p.Beta1 >= 0 && p.Beta1 < 1 && p.Beta2 >= 0 && p.Beta2 < 1);
        float alpha = std::sqrt(1 - std::pow(p.Beta2, t)) / (1 - std::pow(p.Beta1, t));
        y[1].v = add(scale(x[1].v, p.Beta1), scale(g, 1 - p.Beta1));
        y[2].v = add(scale(x[2].v, p.Beta2), scale(mul(g, g), 1 - p.Beta2));
        y[0].v = sub(x[0].v, op(V_DIVIDE, scale(y[1].v, alpha * p.LearningRate), scale(op(V_SQRT, y[2].v), 1, p.Epsilon)));
        break;
    }
    case DML_OPERATOR_RANDOM_GENERATOR: {
        support(D(RANDOM_GENERATOR).Type == DML_RANDOM_GENERATOR_TYPE_PHILOX_4X32_10 && x[0].type == W && y[0].type == W);
        check(x[0].count() == 6);
        UINT n = y[0].count(), blocks = (n + 3) / 4;
        Vec data = x[0].v;
        data.resize(max(8u, blocks * 4));
        Vec output = op(V_PHILOX, data);
        output.resize(n);
        y[0].v = output;
        if (y[1]) {
            check(y[1].type == W);
            y[1].v = x[0].v;
            UINT64 carry = blocks;
            for (UINT i = 0; i < 4; i++) {
                carry += std::bit_cast<UINT>(x[0][i]);
                y[1].v[i] = std::bit_cast<float>(UINT(carry));
                carry >>= 32;
            }
        }
        break;
    }
    default:
        return false;
    }
    return true;
}
