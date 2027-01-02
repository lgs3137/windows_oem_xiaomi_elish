static Vec expand(const Tensor &t, UINT n, float fallback = 0) {
    if (t.count() == n)
        return t.v;
    support(t.count() <= 1);
    return Vec(n, t.param(0, fallback));
}
static bool byte(DT t) {
    return t == U || t == S;
}
static float positive(float f) {
    check(f > 0 && std::isfinite(f));
    return f;
}
// Use a signed integer accumulator on CDSP. Preserve all 32 bits for integer outputs.
void integerProduct(const DML_OPERATOR_DESC &desc, bool conv, bool raw, bool fp) {
    auto &a = x[0], &b = x[raw ? 2 : 3], &za = x[raw ? 1 : 2], &zb = x[raw ? 3 : 5], &out = y[0];
    support(byte(a.type) && byte(b.type) && (raw ? out.type == I : fp ? out.type == F : byte(out.type)));
    UINT rows = out.count(), width = conv ? prod(b.d, 1) : a.d.back();
    support(UINT64(width) * rows <= 1048576);
    Vec left(rows * width), right(rows * width), factor(rows), offset(rows), bias(rows), div(rows);
    auto params = [&](UINT pos, UINT channel) {
        if (raw)
            return;
        factor[pos] = positive(x[1].param()) * positive(x[4].param(channel));
        if (conv || fp)
            bias[pos] = x[6].param(x[6].count() == rows ? pos : channel);
        if (!fp) {
            div[pos] = positive(x[conv ? 7 : 6].param());
            offset[pos] = x[conv ? 8 : 7].param();
        }
    };
    support(za.count() <= 1 && (raw || x[1].count() == 1));
    if (conv) {
        auto unfold = [&](const auto &p) {
            support(p.DimensionCount == 2 && a.d.size() == 4 && b.d.size() == 4 && out.d.size() == 4);
            check(p.GroupCount && p.Strides && p.Dilations && p.StartPadding && p.EndPadding);
            UINT oc = b.dim(0), ic = b.dim(1), kh = b.dim(2), kw = b.dim(3), ih = a.dim(2), iw = a.dim(3), oh = out.dim(2),
                 ow = out.dim(3);
            check(oc % p.GroupCount == 0 && UINT64(ic) * p.GroupCount == a.dim(1) && out.dim(0) == a.dim(0) &&
                  out.dim(1) == oc);
            for (UINT j = 0; j < 2; j++) {
                UINT64 total = UINT64(a.dim(2 + j)) + p.StartPadding[j] + p.EndPadding[j],
                       span = UINT64(b.dim(2 + j) - 1) * p.Dilations[j] + 1;
                check(p.Dilations[j] && p.Strides[j] && total >= span &&
                      (total - span) / p.Strides[j] + 1 == out.dim(2 + j));
            }
            for (UINT pos = 0; pos < rows; pos++) {
                UINT co = pos / (oh * ow) % oc, base = pos / (oh * ow * oc) * a.dim(1) + co / (oc / p.GroupCount) * ic;
                params(pos, co);
                for (UINT j = 0; j < width; j++) {
                    INT64 r = INT64(pos / ow % oh) * p.Strides[0] + INT64(j / kw % kh) * p.Dilations[0] - p.StartPadding[0];
                    INT64 col = INT64(pos % ow) * p.Strides[1] + INT64(j % kw) * p.Dilations[1] - p.StartPadding[1];
                    if (r >= 0 && r < ih && col >= 0 && col < iw)
                        left[pos * width + j] = a[((base + j / (kh * kw)) * ih + UINT(r)) * iw + UINT(col)] - za.param();
                    right[pos * width + j] = b[co * width + j] - zb.param(co);
                }
            }
        };
        if (raw)
            unfold(D(CONVOLUTION_INTEGER));
        else
            unfold(D(QUANTIZED_LINEAR_CONVOLUTION));
    } else {
        UINT cols = b.d.back();
        check(b.d.size() >= 2 && a.d.size() >= 2 && b.d[b.d.size() - 2] == width && b.count() == width * cols &&
              a.count() / width * cols == rows);
        for (UINT i = 0; i < rows; i++) {
            params(i, i % cols);
            for (UINT j = 0; j < width; j++) {
                left[i * width + j] = a[i / cols * width + j] - za.param();
                right[i * width + j] = b[j * cols + i % cols] - zb.param(i % cols);
            }
        }
    }
    Vec dot = op(V_ROW_INT_DOT, left, right, width);
    for (auto &v : dot) {
        int s = std::bit_cast<int>(v);
        support(!raw || (s >= -16777216 && s <= 16777216));
        v = float(s);
    }
    if (raw)
        out.v = dot;
    else if (fp)
        out.v = add(mul(dot, factor), bias);
    else
        out.v = quant(mul(add(dot, bias), factor), div, offset, out.type);
}
bool arithmetic(const DML_OPERATOR_DESC &desc) {
    auto &a = x[0], &o = y[0];
    UINT n = o.count();
    switch (desc.Type) {
    case DML_OPERATOR_QUANTIZED_LINEAR_CONVOLUTION:
        integerProduct(desc, true, false, false);
        break;
    case DML_OPERATOR_CONVOLUTION_INTEGER:
        integerProduct(desc, true, true, false);
        break;
    case DML_OPERATOR_MATRIX_MULTIPLY_INTEGER:
        integerProduct(desc, false, true, false);
        break;
    case DML_OPERATOR_MATRIX_MULTIPLY_INTEGER_TO_FLOAT:
        integerProduct(desc, false, false, true);
        break;
    case DML_OPERATOR_QUANTIZED_LINEAR_MATRIX_MULTIPLY:
        integerProduct(desc, false, false, false);
        break;
    case DML_OPERATOR_CAST:
        if (o.type == F)
            o.v = op(V_IDENTITY, a.v);
        else {
            support(byte(o.type));
            o.v = op(V_TRUNCATE, a.v, {}, 1, o.type == U ? 0.f : -128.f, o.type == U ? 255.f : 127.f);
        }
        break;
    case DML_OPERATOR_QUANTIZE:
    case DML_OPERATOR_ELEMENT_WISE_QUANTIZE_LINEAR:
        o.v = quant(a.v, expand(x[1], n), expand(x[2], n), o.type);
        break;
    case DML_OPERATOR_DEQUANTIZE:
    case DML_OPERATOR_ELEMENT_WISE_DEQUANTIZE_LINEAR:
        o.v = mul(sub(a.v, expand(x[2], n)), expand(x[1], n));
        break;
    case DML_OPERATOR_ELEMENT_WISE_QUANTIZED_LINEAR_ADD: {
        auto decode = [&](UINT i) { return mul(sub(x[i].v, expand(x[i + 2], n)), expand(x[i + 1], n)); };
        o.v = quant(add(decode(0), decode(3)), expand(x[6], n), expand(x[7], n), o.type);
        break;
    }
    case DML_OPERATOR_DYNAMIC_QUANTIZE_LINEAR: {
        support(o.type == U);
        float low = min(0.f, op(V_ROW_MIN, a.v, {}, n)[0]), high = max(0.f, op(V_ROW_MAX, a.v, {}, n)[0]);
        float k = high == low ? 1.f : (high - low) / 255.f;
        float z = quant({-low}, {k}, {0}, U)[0];
        y[1].v = {k};
        y[2].v = {z};
        o.v = quant(a.v, Vec(n, k), Vec(n, z), U);
        break;
    }
    case DML_OPERATOR_VALUE_SCALE_2D: {
        auto &p = D(VALUE_SCALE_2D);
        check(p.Bias && p.ChannelCount == a.dim(1));
        Vec b(n);
        for (UINT i = 0; i < n; i++)
            b[i] = p.Bias[i / prod(a.d, 2) % p.ChannelCount];
        o.v = add(scale(a.v, p.Scale), b);
        break;
    }
    default:
        return false;
    }
    return true;
}
