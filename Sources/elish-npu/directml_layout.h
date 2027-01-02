#include "directml_spatial.h"
static Shape coords(UINT k, const Shape &d) {
    Shape p(d.size());
    for (int i = int(d.size()) - 1; i >= 0; i--) {
        p[i] = k % d[i];
        k /= d[i];
    }
    check(!k);
    return p;
}
static UINT index(const Shape &p, const Shape &d) {
    UINT k = 0;
    check(p.size() == d.size());
    for (UINT i = 0; i < d.size(); i++) {
        check(p[i] < d[i]);
        k = k * d[i] + p[i];
    }
    return k;
}
static UINT idx(float z, UINT n) {
    check(z >= -float(n) && z < float(n) && std::trunc(z) == z);
    return z < 0 ? UINT(int(z) + int(n)) : UINT(z);
}
static Shape sequence(UINT n) {
    Shape v(n);
    for (UINT j = 0; j < n; j++)
        v[j] = j;
    return v;
}
void rankRows(UINT axis, UINT k, bool largest, bool arg, bool reverse = false) {
    auto &a = x[0];
    UINT n = a.dim(axis), inner = prod(a.d, axis + 1), rows = a.count() / n;
    check(k && k <= n && y[0].count() == rows * k);
    support(k <= 64);
    Vec packed(a.count());
    for (UINT r = 0; r < rows; r++)
        for (UINT i = 0; i < n; i++) {
            float v = a[(r / inner * n + i) * inner + r % inner];
            support(std::isfinite(v));
            packed[r * n + i] = v;
        }
    for (UINT j = 0; j < k; j++) {
        Vec where = op(largest ? V_ROW_ARGMAX : V_ROW_ARGMIN, packed, {}, n, float(reverse));
        for (UINT r = 0; r < rows; r++) {
            UINT to = (r / inner * k + j) * inner + r % inner, at = r * n + idx(where[r], n);
            if (arg)
                y[0].v.at(to) = where[r];
            else {
                y[0].v.at(to) = packed[at];
                y[1].v.at(to) = where[r];
            }
            packed[at] = largest ? -INFINITY : INFINITY;
        }
    }
}
void joinSplit(bool split, UINT axis) {
    auto &whole = split ? x[0] : y[0];
    UINT total = whole.dim(axis), inner = prod(whole.d, axis + 1), at = 0;
    Vec src;
    Shape map(whole.count());
    for (UINT j = 0; j < (split ? nout : nin); j++) {
        auto &part = split ? y[j] : x[j];
        UINT width = part.dim(axis);
        Shape d = whole.d;
        d.at(axis) = width;
        check(d == part.d && at + width <= total);
        Shape ids(part.count());
        for (UINT k = 0; k < part.count(); k++) {
            UINT pos = (k / (width * inner) * total + at) * inner + k % (width * inner);
            if (split)
                ids[k] = pos;
            else
                map.at(pos) = size(src) + k;
        }
        if (split)
            part.v = lookup(whole.v, ids);
        else
            src.insert(src.end(), part.v.begin(), part.v.end());
        at += width;
    }
    check(at == total);
    if (!split)
        whole.v = lookup(src, map);
}
bool layout(const DML_OPERATOR_DESC &desc) {
    auto &a = x[0], &b = x[1], &c = x[2], &o = y[0];
    UINT n = o.count(), rank = UINT(o.d.size());
    Shape map(n, UINT_MAX);
    Vec source = a.v;
    float pad = 0;
    auto transform = [&](auto fn) {
        for (UINT i = 0; i < n; i++) {
            Shape pos = coords(i, o.d);
            if (fn(pos))
                map[i] = index(pos, a.d);
        }
    };
    auto slice = [&](auto &p, bool grad) {
        auto &big = grad ? o : a, &partTensor = grad ? a : o;
        check(p.DimensionCount == rank && a.d.size() == rank);
        for (UINT i = 0; i < partTensor.count(); i++) {
            Shape pos = coords(i, partTensor.d);
            for (UINT j = 0; j < rank; j++) {
                INT64 first, step;
                if constexpr (requires { p.Offsets; }) {
                    first = p.Offsets[j];
                    step = p.Strides[j];
                } else {
                    first = p.InputWindowOffsets[j];
                    step = p.InputWindowStrides[j];
                    if (step < 0)
                        first += INT64(p.InputWindowSizes[j]) - 1;
                }
                INT64 v = first + pos[j] * step;
                check(step && v >= 0 && v < big.dim(j));
                pos[j] = UINT(v);
            }
            UINT k = index(pos, big.d);
            if (grad)
                map[k] = i;
            else
                map[i] = k;
        }
    };
    auto padding = [&](auto &p) {
        check(p.DimensionCount == rank && a.d.size() == rank);
        transform([&](Shape &pos) {
            for (UINT j = 0; j < rank; j++) {
                INT64 k = INT64(pos[j]) - p.StartPadding[j], w = a.dim(j);
                if (k < 0 || k >= w) {
                    if (p.PaddingMode == DML_PADDING_MODE_CONSTANT)
                        return false;
                    if (p.PaddingMode == DML_PADDING_MODE_EDGE)
                        k = k < 0 ? 0 : w - 1;
                    else if (p.PaddingMode == DML_PADDING_MODE_WRAP)
                        k = (k % w + w) % w;
                    else {
                        INT64 r = p.PaddingMode == DML_PADDING_MODE_REFLECTION ? 0 : 1, period = 2 * (w - 1 + r);
                        if (!period)
                            k = 0;
                        else {
                            k = (k % period + period) % period;
                            if (k >= w)
                                k = period - k - r;
                        }
                    }
                }
                pos[j] = UINT(k);
            }
            return true;
        });
    };
    auto shuffle = [&](UINT block, bool toDepth, DML_DEPTH_SPACE_ORDER order) {
        check(block && block <= 64 && rank == 4 && a.d.size() == 4);
        auto &partTensor = toDepth ? o : a, &large = toDepth ? a : o;
        check(partTensor.dim(1) == large.dim(1) * block * block && partTensor.count() == large.count());
        for (UINT i = 0; i < large.count(); i++) {
            auto p = coords(i, large.d);
            UINT off = p[2] % block * block + p[3] % block;
            p[1] = order == DML_DEPTH_SPACE_ORDER_DEPTH_COLUMN_ROW ? off * large.dim(1) + p[1] : p[1] * block * block + off;
            p[2] /= block;
            p[3] /= block;
            UINT j = index(p, partTensor.d);
            if (toDepth)
                map[j] = i;
            else
                map[i] = j;
        }
    };
    auto gatherND = [&](UINT inputRank, UINT indexRank, UINT batch, bool scatter) {
        UINT depth = b.d.back();
        check(depth && inputRank <= a.d.size() && indexRank <= b.d.size() && depth + batch <= inputRank &&
              batch < indexRank);
        UINT start = UINT(a.d.size()) - inputRank, chunk = prod(a.d, start + batch + depth), tuples = b.count() / depth;
        UINT each = prod(b.d, UINT(b.d.size()) - indexRank + batch) / depth;
        check(each && tuples * chunk == (scatter ? c.count() : n));
        if (scatter) {
            source.insert(source.end(), c.v.begin(), c.v.end());
            map = sequence(n);
        }
        for (UINT i = 0; i < tuples; i++) {
            UINT base = i / each;
            for (UINT j = 0; j < depth; j++) {
                UINT width = a.dim(start + batch + j);
                base = base * width + idx(b[i * depth + j], width);
            }
            check(base < a.count() / chunk);
            for (UINT j = 0; j < chunk; j++)
                if (scatter)
                    map.at(base * chunk + j) = a.count() + i * chunk + j;
                else
                    map.at(i * chunk + j) = base * chunk + j;
        }
    };
    switch (desc.Type) {
    case DML_OPERATOR_SPLIT:
        joinSplit(true, D(SPLIT).Axis);
        return true;
    case DML_OPERATOR_JOIN:
        joinSplit(false, D(JOIN).Axis);
        return true;
    case DML_OPERATOR_TOP_K:
        rankRows(D(TOP_K).Axis, D(TOP_K).K, true, false);
        return true;
    case DML_OPERATOR_TOP_K1:
        rankRows(D(TOP_K1).Axis, D(TOP_K1).K, D(TOP_K1).AxisDirection == DML_AXIS_DIRECTION_DECREASING, false);
        return true;
    case DML_OPERATOR_ARGMIN:
    case DML_OPERATOR_ARGMAX: {
        auto arg = [&](auto &p) {
            support(p.AxisCount == 1);
            rankRows(p.Axes[0], 1, desc.Type == DML_OPERATOR_ARGMAX, true,
                     p.AxisDirection == DML_AXIS_DIRECTION_DECREASING);
        };
        if (desc.Type == DML_OPERATOR_ARGMIN)
            arg(D(ARGMIN));
        else
            arg(D(ARGMAX));
        return true;
    }
    case DML_OPERATOR_ELEMENT_WISE_IF:
        source = b.v;
        source.insert(source.end(), c.v.begin(), c.v.end());
        check(a.count() == n && b.count() == n && c.count() == n);
        for (UINT i = 0; i < n; i++)
            map[i] = a[i] ? i : i + n;
        break;
    case DML_OPERATOR_TILE:
        transform([&](Shape &p) {
            for (UINT j = 0; j < rank; j++)
                p[j] %= a.dim(j);
            return true;
        });
        break;
    case DML_OPERATOR_SLICE:
        slice(D(SLICE), false);
        break;
    case DML_OPERATOR_SLICE1:
        slice(D(SLICE1), false);
        break;
    case DML_OPERATOR_SLICE_GRAD:
        slice(D(SLICE_GRAD), true);
        break;
    case DML_OPERATOR_PADDING:
        pad = D(PADDING).PaddingValue;
        padding(D(PADDING));
        break;
    case DML_OPERATOR_PADDING1:
        support(D(PADDING1).PaddingValueDataType == F);
        pad = D(PADDING1).PaddingValue.Float32;
        padding(D(PADDING1));
        break;
    case DML_OPERATOR_SPACE_TO_DEPTH:
        shuffle(D(SPACE_TO_DEPTH).BlockSize, true, DML_DEPTH_SPACE_ORDER_DEPTH_COLUMN_ROW);
        break;
    case DML_OPERATOR_DEPTH_TO_SPACE:
        shuffle(D(DEPTH_TO_SPACE).BlockSize, false, DML_DEPTH_SPACE_ORDER_DEPTH_COLUMN_ROW);
        break;
    case DML_OPERATOR_SPACE_TO_DEPTH1:
        shuffle(D(SPACE_TO_DEPTH1).BlockSize, true, D(SPACE_TO_DEPTH1).Order);
        break;
    case DML_OPERATOR_DEPTH_TO_SPACE1:
        shuffle(D(DEPTH_TO_SPACE1).BlockSize, false, D(DEPTH_TO_SPACE1).Order);
        break;
    case DML_OPERATOR_DIAGONAL_MATRIX:
    case DML_OPERATOR_DIAGONAL_MATRIX1: {
        check(rank >= 2);
        UINT w = o.d.back(), h = o.dim(rank - 2);
        INT64 first, last;
        if (desc.Type == DML_OPERATOR_DIAGONAL_MATRIX) {
            first = D(DIAGONAL_MATRIX).Offset;
            last = first + 1;
            pad = D(DIAGONAL_MATRIX).Value;
        } else {
            auto &p = D(DIAGONAL_MATRIX1);
            support(p.ValueDataType == F);
            pad = p.Value.Float32;
            first = p.DiagonalFillBegin;
            last = p.DiagonalFillEnd;
        }
        if (!a)
            source = {0};
        for (UINT i = 0; i < n; i++) {
            INT64 line = INT64(i % w) - i / w % h;
            if (line < first || line >= last)
                map[i] = a ? i : 0;
        }
        break;
    }
    case DML_OPERATOR_ONE_HOT: {
        UINT axis = D(ONE_HOT).Axis;
        source = b.v;
        check(b.count() == 2);
        for (UINT i = 0; i < n; i++) {
            auto p = coords(i, o.d);
            UINT value = p.at(axis);
            p[axis] = 0;
            float k = a[index(p, a.d)];
            if (k < 0)
                k += o.dim(axis);
            map[i] = k == value ? 1 : 0;
        }
        break;
    }
    case DML_OPERATOR_GATHER: {
        UINT axis = D(GATHER).Axis, inner = prod(a.d, axis + 1);
        support(D(GATHER).IndexDimensions == 1);
        for (UINT i = 0; i < n; i++)
            map[i] = (i / inner / b.count() * a.dim(axis) + idx(b[i / inner % b.count()], a.dim(axis))) * inner + i % inner;
        break;
    }
    case DML_OPERATOR_GATHER_ELEMENTS:
    case DML_OPERATOR_SCATTER: {
        bool sc = desc.Type == DML_OPERATOR_SCATTER;
        UINT axis = sc ? D(SCATTER).Axis : D(GATHER_ELEMENTS).Axis;
        if (sc) {
            map = sequence(n);
            source.insert(source.end(), c.v.begin(), c.v.end());
        }
        for (UINT i = 0; i < b.count(); i++) {
            Shape p = coords(i, b.d);
            p.at(axis) = idx(b[i], a.dim(axis));
            UINT j = index(p, a.d);
            if (sc)
                map.at(j) = a.count() + i;
            else
                map.at(i) = j;
        }
        break;
    }
    case DML_OPERATOR_GATHER_ND:
        gatherND(D(GATHER_ND).InputDimensionCount, D(GATHER_ND).IndicesDimensionCount, 0, false);
        break;
    case DML_OPERATOR_GATHER_ND1:
        gatherND(D(GATHER_ND1).InputDimensionCount, D(GATHER_ND1).IndicesDimensionCount, D(GATHER_ND1).BatchDimensionCount,
                 false);
        break;
    case DML_OPERATOR_SCATTER_ND:
        gatherND(D(SCATTER_ND).InputDimensionCount, D(SCATTER_ND).IndicesDimensionCount, 0, true);
        break;
    case DML_OPERATOR_REVERSE_SUBSEQUENCES: {
        UINT axis = D(REVERSE_SUBSEQUENCES).Axis;
        transform([&](Shape &p) {
            auto q = p;
            q.at(axis) = 0;
            float len = b[index(q, b.d)];
            check(len >= 0 && len <= a.dim(axis));
            if (p[axis] < len)
                p[axis] = UINT(len) - 1 - p[axis];
            return true;
        });
        break;
    }
    case DML_OPERATOR_MAX_UNPOOLING:
        for (UINT i = 0; i < a.count(); i++)
            map.at(idx(b[i], n)) = i;
        break;
    case DML_OPERATOR_NONZERO_COORDINATES: {
        Vec mask = op(V_LOGICAL_EQUALS, a.v, Vec(a.count()));
        UINT count = 0;
        UINT dims = y[1].d.back();
        check(dims <= a.d.size());
        for (UINT i = 0; i < a.count(); i++)
            if (std::bit_cast<UINT>(mask[i]) == 0) {
                auto p = coords(i, a.d);
                for (size_t j = p.size() - dims; j < p.size(); j++)
                    y[1].v.at(count++) = float(p[j]);
            }
        o.v = {float(count / dims)};
        return true;
    }
    default:
        return resizeOrPool(desc);
    }
    o.v = lookup(source, map, pad);
    return true;
}
