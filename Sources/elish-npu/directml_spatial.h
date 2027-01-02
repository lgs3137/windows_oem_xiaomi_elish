// Sparse rows describe windows and interpolation weights. Transposing the
// rows implements the corresponding input gradient, including overlaps.
struct Tap {
    UINT at;
    float weight;
};
using Rows = std::vector<std::vector<Tap>>;
Vec applyRows(const Vec &input, const Rows &r, UINT outputSize, bool transpose) {
    if (transpose) {
        Rows inverse(outputSize);
        check(input.size() == r.size());
        for (UINT i = 0; i < r.size(); i++)
            for (auto t : r[i])
                inverse.at(t.at).push_back({i, t.weight});
        return applyRows(input, inverse, outputSize, false);
    }
    UINT width = 1;
    check(r.size() == outputSize);
    for (auto &row : r)
        width = max(width, UINT(row.size()));
    support(width <= ELISH_LANES && width * outputSize <= 1048576);
    Vec a(width * outputSize), b(a.size());
    for (UINT i = 0; i < r.size(); i++)
        for (UINT j = 0; j < r[i].size(); j++) {
            auto t = r[i][j];
            a[i * width + j] = input.at(t.at);
            b[i * width + j] = t.weight;
        }
    return op(V_ROW_DOT, a, b, width);
}
template <class P> void pool(const P &p, bool grad, bool maximum, bool quantized = false) {
    auto &image = grad ? y[0] : x[0], &pooled = grad ? x[maximum ? 1 : 0] : y[0];
    support(image.d.size() == 4 && pooled.d.size() == 4 && p.DimensionCount == 2);
    UINT h = image.dim(2), w = image.dim(3), oh = pooled.dim(2), ow = pooled.dim(3), kh = p.WindowSize[0],
         kw = p.WindowSize[1];
    UINT dh = 1, dw = 1, n = pooled.count();
    bool include = false;
    float power = 0;
    if constexpr (requires { p.Dilations; }) {
        check(p.Dilations != nullptr);
        dh = p.Dilations[0];
        dw = p.Dilations[1];
    }
    if constexpr (requires { p.IncludePadding; })
        include = !!p.IncludePadding;
    if constexpr (requires { p.P; }) {
        power = float(p.P);
        check(power > 0);
    }
    check(kh && kw && dh && dw && image.dim(0) == pooled.dim(0) && image.dim(1) == pooled.dim(1));
    support(UINT64(kh) * kw <= 4096 && kh * kw * n <= 1048576);
    Rows rows(n);
    Vec packed(n * kh * kw, -INFINITY);
    Shape where(packed.size(), UINT_MAX);
    for (UINT i = 0; i < n; i++) {
        for (UINT j = 0; j < kh * kw; j++) {
            INT64 y0 = INT64(i / ow % oh) * p.Strides[0] + INT64(j / kw) * dh - p.StartPadding[0];
            INT64 x0 = INT64(i % ow) * p.Strides[1] + INT64(j % kw) * dw - p.StartPadding[1];
            if (y0 < 0 || y0 >= h || x0 < 0 || x0 >= w)
                continue;
            UINT pos = (i / (oh * ow) * h + UINT(y0)) * w + UINT(x0);
            if (maximum) {
                packed[i * kh * kw + j] = x[0][pos];
                where[i * kh * kw + j] = pos;
            } else
                rows[i].push_back({pos, 1});
        }
        if (!maximum && !power) {
            float divisor = include ? float(kh * kw) : float(rows[i].size());
            for (auto &t : rows[i])
                t.weight = 1.f / divisor;
        }
    }
    if (maximum) {
        Vec indices = op(V_ROW_ARGMAX, packed, {}, kh * kw);
        for (UINT i = 0; i < n; i++) {
            UINT pos = where.at(i * kh * kw + idx(indices[i], kh * kw));
            check(pos != UINT_MAX);
            rows[i].push_back({pos, 1});
            if (y[1])
                y[1].v.at(i) = float(pos);
        }
    }
    Vec values = x[grad && maximum ? 1 : 0].v;
    if (quantized)
        values = scale(sub(values, expand(x[2], size(values))), positive(x[1].param()));
    if (power)
        values = op(V_CONSTANT_POW, op(V_ABS, values), {}, 1, power);
    Vec z = applyRows(values, rows, y[0].count(), grad);
    if (power)
        z = op(V_CONSTANT_POW, z, {}, 1, 1.f / power);
    if (quantized)
        z = quant(z, expand(x[3], n), expand(x[4], n), y[0].type);
    y[0].v = z;
}
template <class P> void resize(const P &p, bool grad) {
    auto &a = grad ? y[0] : x[0], &o = grad ? x[0] : y[0];
    UINT rank = UINT(a.d.size());
    check(o.d.size() == rank);
    bool up = false, linear = p.InterpolationMode == DML_INTERPOLATION_MODE_LINEAR;
    if constexpr (requires { p.RoundingDirection; })
        up = p.RoundingDirection == DML_AXIS_DIRECTION_INCREASING;
    if constexpr (requires { p.Antialiased; })
        support(!p.Antialiased);
    Rows r(o.count());
    for (UINT i = 0; i < o.count(); i++) {
        Shape pos = coords(i, o.d);
        r[i] = {{0, 1}};
        for (UINT j = 0; j < rank; j++) {
            float scaleFactor = 1, before = .5f, after = -.5f;
            if constexpr (requires { p.ScaleSize; }) {
                support(rank == 4);
                scaleFactor = float(j == 3 ? p.ScaleSize.Width : j == 2 ? p.ScaleSize.Height : 1);
            } else {
                if constexpr (requires { p.ScaleCount; })
                    check(p.ScaleCount == rank);
                else
                    check(p.DimensionCount == rank);
                scaleFactor = p.Scales[j];
                if constexpr (requires { p.InputPixelOffsets; }) {
                    before = p.InputPixelOffsets[j];
                    after = p.OutputPixelOffsets[j];
                }
            }
            float f = (pos[j] - after) / positive(scaleFactor) - before;
            check(std::isfinite(f));
            f = max(0.f, min(f, float(a.dim(j) - 1)));
            UINT first = UINT(linear ? std::floor(f) : up ? std::floor(f + .5f) : std::ceil(f - .5f));
            float part = linear ? f - first : 0;
            UINT count = UINT(r[i].size());
            for (UINT k = 0; k < count; k++) {
                Tap t = r[i][k];
                UINT at = t.at * a.dim(j) + first;
                r[i][k] = {at, t.weight * (1 - part)};
                if (part > 0)
                    r[i].push_back({at + 1, t.weight * part});
            }
        }
    }
    y[0].v = applyRows(x[0].v, r, y[0].count(), grad);
}
template <class P> void patches(const P &p, bool fold) {
    auto &a = fold ? y[0] : x[0], &b = fold ? x[0] : y[0];
    support(p.DimensionCount == 2 && a.d.size() == 4 && b.d.size() == 3);
    UINT h = a.dim(2), w = a.dim(3), kh = p.WindowSizes[0], kw = p.WindowSizes[1];
    auto blocks = [&](UINT j) {
        INT64 extent = INT64(a.dim(2 + j)) + p.StartPadding[j] + p.EndPadding[j];
        check(p.WindowSizes[j] && p.WindowSizes[j] <= 4096 && p.Dilations[j] && p.Strides[j]);
        extent -= 1 + INT64(p.WindowSizes[j] - 1) * p.Dilations[j];
        check(extent >= 0 && extent / p.Strides[j] < 4096);
        return UINT(extent / p.Strides[j] + 1);
    };
    UINT oh = blocks(0), ow = blocks(1);
    check(b.d == Shape{a.dim(0), a.dim(1) * kh * kw, oh * ow});
    Rows rows(b.count());
    for (UINT i = 0; i < b.count(); i++) {
        UINT j = i / (oh * ow);
        INT64 r = INT64(i / ow % oh) * p.Strides[0] + INT64(j / kw % kh) * p.Dilations[0] - p.StartPadding[0];
        INT64 col = INT64(i % ow) * p.Strides[1] + INT64(j % kw) * p.Dilations[1] - p.StartPadding[1];
        if (r >= 0 && r < h && col >= 0 && col < w)
            rows[i].push_back({(j / (kw * kh) * h + UINT(r)) * w + UINT(col), 1});
    }
    y[0].v = applyRows(x[0].v, rows, y[0].count(), fold);
}
void roiMax(const DML_ROI_POOLING_OPERATOR_DESC &p) {
    auto &a = x[0], &b = x[1], &o = y[0];
    UINT h = a.dim(2), w = a.dim(3), ch = a.dim(1), oh = o.dim(2), ow = o.dim(3);
    check(b.count() == o.dim(0) * 5 && ch == o.dim(1));
    support(o.count() * h * w <= 1048576);
    Vec v(o.count() * h * w, -INFINITY);
    for (UINT i = 0; i < o.count(); i++) {
        UINT r = i / (oh * ow * ch) * 5, bat = idx(b[r], a.dim(0)), base = (bat * ch + i / (oh * ow) % ch) * h * w;
        auto bound = [&](UINT j) {
            float val = std::round(b[r + j] * p.SpatialScale);
            support(std::fabs(val) < 65536);
            return int(val);
        };
        int x1 = bound(1), y1 = bound(2), rw = bound(3) - x1 + 1, rh = bound(4) - y1 + 1;
        int l = int(i % ow), t = int(i / ow % oh);
        check(rw > 0 && rh > 0);
        int left = max(0, x1 + l * rw / int(ow)), right = min(int(w), x1 + ((l + 1) * rw + int(ow) - 1) / int(ow));
        int top = max(0, y1 + t * rh / int(oh)), bottom = min(int(h), y1 + ((t + 1) * rh + int(oh) - 1) / int(oh));
        UINT at = i * h * w;
        for (int j = top; j < bottom; j++)
            for (int k = left; k < right; k++)
                v[at++] = a[base + j * w + k];
        if (at == i * h * w)
            v[at] = 0;
    }
    o.v = op(V_ROW_MAX, v, {}, h * w);
}
template <class P> void alignRegions(const P &p, bool grad) {
    auto &image = grad ? y[0] : x[0], &roi = x[grad ? 2 : 1], &batch = x[grad ? 3 : 2], &out = grad ? x[1] : y[0];
    support(image && !y[1] && p.ReductionFunction == DML_REDUCE_FUNCTION_AVERAGE &&
            p.MinimumSamplesPerOutput == p.MaximumSamplesPerOutput);
    UINT samples = p.MinimumSamplesPerOutput;
    support(samples > 0 && samples <= 8);
    float before = .5f, after = -.5f;
    if constexpr (requires { p.InputPixelOffset; }) {
        before = p.InputPixelOffset;
        after = p.OutputPixelOffset;
        support(!p.AlignRegionsToCorners);
    }
    UINT h = image.dim(2), w = image.dim(3), ch = image.dim(1), oh = out.dim(2), ow = out.dim(3);
    check(ch == out.dim(1) && roi.count() == out.dim(0) * 4 && batch.count() == out.dim(0));
    Rows rows(out.count());
    for (UINT i = 0; i < out.count(); i++) {
        UINT k = i / (oh * ow * ch), base = (idx(batch[k], image.dim(0)) * ch + i / (oh * ow) % ch) * h * w;
        auto sample = [&](UINT j, UINT u, UINT len, UINT s, float factor) {
            float first = roi[k * 4 + j], last = roi[k * 4 + j + 2];
            return (first + (last - first) * ((u * samples + s - after) / (len * samples))) * factor - before;
        };
        for (UINT r = 0; r < samples; r++)
            for (UINT col = 0; col < samples; col++) {
                float fx = sample(0, i % ow, ow, col, p.SpatialScaleX), fy = sample(1, i / ow % oh, oh, r, p.SpatialScaleY);
                support(fx >= 0 && fx <= w - 1 && fy >= 0 && fy <= h - 1);
                if (p.InterpolationMode == DML_INTERPOLATION_MODE_NEAREST_NEIGHBOR) {
                    fx = std::round(fx);
                    fy = std::round(fy);
                }
                UINT xx = UINT(fx), yy = UINT(fy);
                fx -= xx;
                fy -= yy;
                for (UINT j = 0; j < 4; j++) {
                    float weight = (j & 1 ? fx : 1 - fx) * (j & 2 ? fy : 1 - fy) / (samples * samples);
                    if (weight)
                        rows[i].push_back({base + (yy + (j >> 1)) * w + xx + (j & 1), weight});
                }
            }
    }
    y[0].v = applyRows(x[grad ? 1 : 0].v, rows, y[0].count(), grad);
}
bool resizeOrPool(const DML_OPERATOR_DESC &desc) {
    switch (desc.Type) {
    case DML_OPERATOR_LP_POOLING:
        pool(D(LP_POOLING), false, false);
        break;
    case DML_OPERATOR_LP_POOLING1:
        pool(D(LP_POOLING1), false, false);
        break;
    case DML_OPERATOR_MAX_POOLING1:
        pool(D(MAX_POOLING1), false, true);
        break;
    case DML_OPERATOR_MAX_POOLING2:
        pool(D(MAX_POOLING2), false, true);
        break;
    case DML_OPERATOR_MAX_POOLING_GRAD:
        pool(D(MAX_POOLING_GRAD), true, true);
        break;
    case DML_OPERATOR_AVERAGE_POOLING_GRAD:
        pool(D(AVERAGE_POOLING_GRAD), true, false);
        break;
    case DML_OPERATOR_AVERAGE_POOLING1:
        pool(D(AVERAGE_POOLING1), false, false);
        break;
    case DML_OPERATOR_QUANTIZED_LINEAR_AVERAGE_POOLING:
        pool(D(QUANTIZED_LINEAR_AVERAGE_POOLING), false, false, true);
        break;
    case DML_OPERATOR_ROI_POOLING:
        roiMax(D(ROI_POOLING));
        break;
    case DML_OPERATOR_ROI_ALIGN:
        alignRegions(D(ROI_ALIGN), false);
        break;
    case DML_OPERATOR_ROI_ALIGN1:
        alignRegions(D(ROI_ALIGN1), false);
        break;
    case DML_OPERATOR_ROI_ALIGN_GRAD:
        alignRegions(D(ROI_ALIGN_GRAD), true);
        break;
    case DML_OPERATOR_UPSAMPLE_2D:
        resize(D(UPSAMPLE_2D), false);
        break;
    case DML_OPERATOR_RESAMPLE:
        resize(D(RESAMPLE), false);
        break;
    case DML_OPERATOR_RESAMPLE1:
        resize(D(RESAMPLE1), false);
        break;
    case DML_OPERATOR_RESAMPLE2:
        resize(D(RESAMPLE2), false);
        break;
    case DML_OPERATOR_RESAMPLE3:
        resize(D(RESAMPLE3), false);
        break;
    case DML_OPERATOR_RESAMPLE_GRAD:
        resize(D(RESAMPLE_GRAD), true);
        break;
    case DML_OPERATOR_RESAMPLE_GRAD1:
        resize(D(RESAMPLE_GRAD1), true);
        break;
    case DML_OPERATOR_FOLD:
        patches(D(FOLD), true);
        break;
    case DML_OPERATOR_UNFOLD:
        patches(D(UNFOLD), false);
        break;
    default:
        return false;
    }
    return true;
}
