#pragma once
// Method 4, WDDM only. Keep the wire format free of pointers and FP types
// so that the kernel never needs to load a floating-point register.
enum ELISH_VECTOR_OP {
    V_INVALID,
#define V(code, ...) V_##code,
#include "vector_ops.inc"
#undef V
    // Building blocks for composite operators. These are not DML type IDs.
    V_ROW_DOT, V_ROW_MAX, V_ROW_MIN, V_ROW_ARGMAX, V_ROW_ARGMIN, V_ROW_INT_DOT,
    V_LOOKUP, V_REQUANT, V_TRUNCATE, V_PHILOX,
    V_LIMIT
};
#define ELISH_LANES 4096u
typedef struct { unsigned fn, count, group, reserved, params[4]; } ELISH_VECTOR_CONFIG;
typedef struct { ELISH_VECTOR_CONFIG config; unsigned values[2][ELISH_LANES]; } ELISH_VECTOR_INPUT;
typedef struct { unsigned values[ELISH_LANES]; } ELISH_VECTOR_OUTPUT;
static inline int ElishGroupOp(unsigned fn) {
    return (fn>=V_ROW_DOT && fn<=V_ROW_INT_DOT) || fn==V_A_HARDMAX || fn==V_A_SOFTMAX || fn==V_A_LOG_SOFTMAX ||
           fn==V_A_HARDMAX1 || fn==V_A_SOFTMAX1 || fn==V_A_LOG_SOFTMAX1 ||
           (fn>=V_CUMULATIVE_SUMMATION && fn<=V_MEAN_VARIANCE_NORMALIZATION2);
}
static inline int ElishValidVector(const ELISH_VECTOR_CONFIG *p) {
    if(p->fn==V_LOOKUP && (!p->params[0] || p->params[0]>ELISH_LANES))return 0;
    if(p->fn==V_PHILOX && (p->count<8 || (p->count&3)))return 0;
    return p->fn>V_INVALID && p->fn<V_LIMIT && !p->reserved && p->count && p->count<=ELISH_LANES &&
           p->group && p->group<=p->count && !(p->count%p->group) && (p->group==1 || ElishGroupOp(p->fn));
}
