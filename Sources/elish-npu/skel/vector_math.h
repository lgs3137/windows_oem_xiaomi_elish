#pragma once
#include "vector_abi.h"
// These are exports of the bundled CDSP shell. No Windows math calls.
extern float acosf(float), asinf(float), atanf(float), atan2f(float,float), ceilf(float), cosf(float),
    expf(float), floorf(float), logf(float), powf(float,float), sinf(float), sqrtf(float), tanf(float),
    erff(float), sinhf(float), coshf(float), tanhf(float), asinhf(float), acoshf(float), atanhf(float),
    fmodf(float,float), nearbyintf(float), log1pf(float), expm1f(float);
static float sigmoid(float x) {
    float e=expf(-__builtin_fabsf(x));
    return (x<0?e:1.f)/(1.f+e);
}
static float softplus(float x) { return (x>0?x:0)+log1pf(expf(-__builtin_fabsf(x))); }
static float clip(float x,float a,float b) { return x<a?a:x>b?b:x; }
static float point(u32 op,float x,float y,float a,float b) {
    switch(op) {
    case V_IDENTITY: case V_A_IDENTITY: return x;
    case V_ABS: return __builtin_fabsf(x);
    case V_ACOS: return acosf(x);
    case V_ADD1: case V_ADD: return x+y;
    case V_ASIN: return asinf(x);
    case V_ATAN: return atanf(x);
    case V_CEIL: return ceilf(x);
    case V_CLIP1: case V_CLIP: return clip(x,a,b);
    case V_COS: return cosf(x);
    case V_DIVIDE: return x/y;
    case V_EXP: return expf(x);
    case V_FLOOR: return floorf(x);
    case V_LOG: return logf(x);
    case V_MAX: return x>y?x:y;
    case V_MEAN: return .5f*x+.5f*y;
    case V_MIN: return x<y?x:y;
    case V_MULTIPLY: return x*y;
    case V_POW: return powf(x,y);
    case V_CONSTANT_POW: return powf(x,a);
    case V_RECIP: return 1.f/x;
    case V_SIN: return sinf(x);
    case V_SQRT: return sqrtf(x);
    case V_SUBTRACT: return x-y;
    case V_TAN: return tanf(x);
    case V_THRESHOLD: return x<a?a:x;
    case V_A_ELU: return x>0?x:a*expm1f(x);
    case V_A_HARD_SIGMOID: return clip(a*x+b,0,1);
    case V_A_LEAKY_RELU: return x>=0?x:a*x;
    case V_A_LINEAR: return a*x+b;
    case V_A_PARAMETERIZED_RELU: return x>=0?x:y*x;
    case V_A_PARAMETRIC_SOFTPLUS: return a*softplus(b*x);
    case V_A_RELU: return x<0?0:x;
    case V_A_SCALED_ELU: return b*(x>0?x:a*expm1f(x));
    case V_A_SCALED_TANH: return a*tanhf(b*x);
    case V_A_SIGMOID: return sigmoid(x);
    case V_A_SOFTPLUS: return softplus(a*x)/a;
    case V_A_SOFTSIGN: return x/(1+__builtin_fabsf(x));
    case V_A_TANH: case V_TANH: return tanhf(x);
    case V_A_THRESHOLDED_RELU: return x>a?x:0;
    case V_SIGN: return (float)((x>0)-(x<0));
    case V_ERF: return erff(x);
    case V_SINH: return sinhf(x);
    case V_COSH: return coshf(x);
    case V_ASINH: return asinhf(x);
    case V_ACOSH: return acoshf(x);
    case V_ATANH: return atanhf(x);
    case V_A_SHRINK: return x < -b?x+a:x>b?x-a:0;
    case V_ROUND: return a==0?nearbyintf(x):((x<0)==(a==1)?ceilf(x):floorf(x));
    case V_MODULUS_TRUNCATE: return fmodf(x,y);
    case V_MODULUS_FLOOR: { float r=fmodf(x,y); return r && ((r<0)!=(y<0))?r+y:r; }
    case V_A_CELU: return x>=0?x:a*expm1f(x/a);
    case V_A_RELU_GRAD: return x>0?y:0;
    case V_ATAN_YX: return atan2f(x,y);
    case V_CLIP_GRAD1: case V_CLIP_GRAD: return x>a && x<b?y:0;
    case V_DIFFERENCE_SQUARE: return (x-y)*(x-y);
    case V_NEGATE: return -x;
    case V_A_GELU: return .5f*x*(1+erff(x*.70710678118655f));
    case V_A_SWISH: return x*sigmoid(a*x);
    case V_A_HARD_SWISH: return x*clip(a*x+b,0,1);
    case V_FILL_VALUE_CONSTANT: return a;
    case V_FILL_VALUE_SEQUENCE: return a+b*x;
    default: return __builtin_nanf("");
    }
}
static void normalize(u32 op,const float *x,float *out,u32 n) {
    u32 peak=0;
    for(u32 i=1;i<n;i++)if(x[i]>x[peak])peak=i;
    if(op==V_A_HARDMAX || op==V_A_HARDMAX1){
        for(u32 i=0;i<n;i++)out[i]=(i==peak)?1:0;
        return;
    }
    float total=0,err=0;
    for(u32 i=0;i<n;i++){
        out[i]=expf(x[i]-x[peak]);
        float v=out[i]-err,next=total+v;
        err=(next-total)-v;total=next;
    }
    if(op==V_A_LOG_SOFTMAX || op==V_A_LOG_SOFTMAX1){
        float z=logf(total);
        for(u32 i=0;i<n;i++)out[i]=(x[i]-x[peak])-z;
    }else{
        float scale=1.f/total;
        for(u32 i=0;i<n;i++)out[i]*=scale;
    }
}
// Bitwise functions keep the source bits, including words that encode NaNs.
static u32 word_op(u32 op,u32 a,u32 b,float mode) {
    float x,y;__builtin_memcpy(&x,&a,4);__builtin_memcpy(&y,&b,4);
    switch(op){
    case V_LOGICAL_AND: return a && b;
    case V_LOGICAL_NOT: return !a;
    case V_LOGICAL_OR: return a || b;
    case V_LOGICAL_XOR: return (!a)!=(!b);
    case V_LOGICAL_EQUALS: return x==y;
    case V_LOGICAL_GREATER_THAN: return x>y;
    case V_LOGICAL_LESS_THAN: return x<y;
    case V_LOGICAL_GREATER_THAN_OR_EQUAL: return x>=y;
    case V_LOGICAL_LESS_THAN_OR_EQUAL: return x<=y;
    case V_IS_NAN: return (a&0x7fffffffu)>0x7f800000u;
    case V_IS_INFINITY: return (a&0x7fffffffu)==0x7f800000u && (mode==0 || mode==1+(a>>31));
    case V_BIT_AND: return a&b;
    case V_BIT_OR: return a|b;
    case V_BIT_XOR: return a^b;
    case V_BIT_NOT: return ~a;
    case V_BIT_COUNT: return __builtin_popcount(a);
    case V_BIT_SHIFT_LEFT: return b<32?a<<b:0;
    case V_BIT_SHIFT_RIGHT: return b<32?a>>b:0;
    default: return 0;
    }
}
static void group_compute(u32 op,const float *x,float *dst,u32 n,float a,float b) {
    if(op==V_CUMULATIVE_SUMMATION || op==V_CUMULATIVE_PRODUCT){
        float acc=op==V_CUMULATIVE_PRODUCT?1:0;
        for(u32 i=0;i<n;i++){
            u32 pos=a!=0?n-1-i:i;
            float next=op==V_CUMULATIVE_PRODUCT?acc*x[pos]:acc+x[pos];
            dst[pos]=b!=0?acc:next;acc=next;
        }
    }else if(op==V_LP_NORMALIZATION){
        float norm=0;
        for(u32 i=0;i<n;i++)norm+=b==1?__builtin_fabsf(x[i]):x[i]*x[i];
        if(b==2)norm=sqrtf(norm);
        float scale=1.f/(norm>a?norm:a);
        for(u32 i=0;i<n;i++)dst[i]=x[i]*scale;
    }else if(op>=V_MEAN_VARIANCE_NORMALIZATION && op<=V_MEAN_VARIANCE_NORMALIZATION2){
        float mu=0,m2=0;
        for(u32 i=0;i<n;i++){
            float delta=x[i]-mu;mu+=delta/(float)(i+1);m2+=delta*(x[i]-mu);
        }
        float scale=b!=0?1.f/sqrtf(m2/(float)n+a):1.f;
        for(u32 i=0;i<n;i++)dst[i]=(x[i]-mu)*scale;
    }else normalize(op,x,dst,n);
}
// Philox4x32-10. The first four words are the counter, the last two the key.
static void philox(const float *src,float *dst,u32 n){
    u32 state[6];__builtin_memcpy(state,src,24);
    for(u32 i=0;i<n;i+=4){
        u32 a=state[0],b=state[1],c=state[2],d=state[3],k=state[4],l=state[5];
        for(int r=0;r<10;r++){
            u64 x=(u64)a*0xd2511f53u,y=(u64)c*0xcd9e8d57u;
            a=(u32)(y>>32)^b^k;b=(u32)y;c=(u32)(x>>32)^d^l;d=(u32)x;
            k+=0x9e3779b9u;l+=0xbb67ae85u;
        }
        u32 words[4]={a,b,c,d};__builtin_memcpy(dst+i,words,16);
        for(int j=0;j<4;j++)if(++state[j])break;
    }
}
static void vector_compute(const ELISH_VECTOR_CONFIG *cfg,const float *src,float *dst) {
    u32 n=cfg->count,op=cfg->fn;
    float params[4];__builtin_memcpy(params,cfg->params,16);
    const float *other=src+ELISH_LANES;
    if(op==V_PHILOX){philox(src,dst,n);return;}
    if(op==V_LOOKUP){
        for(u32 i=0;i<n;i++){
            u32 index;__builtin_memcpy(&index,other+i,4);
            if(index<cfg->params[0])__builtin_memcpy(dst+i,src+index,4);
            else __builtin_memcpy(dst+i,cfg->params+1,4);
        }
        return;
    }
    if(op==V_REQUANT || op==V_TRUNCATE){
        for(u32 i=0;i<n;i++){
            float v=src[i];
            dst[i]=clip(op==V_REQUANT?nearbyintf(v)+other[i]:(v<0?ceilf(v):floorf(v)),params[2],params[3]);
        }
        return;
    }
    if(op>=V_ROW_DOT && op<=V_ROW_INT_DOT){
        u32 width=cfg->group;
        for(u32 j=0;j<n;j+=width){
            float sum=0;u32 best=0;int exact=0;
            for(u32 i=0;i<width;i++){
                float x=src[j+i],y=src[j+best];
                if(op==V_ROW_INT_DOT)exact+=(int)clip(x==x?x:0,-255,255)*(int)clip(other[j+i]==other[j+i]?other[j+i]:0,-255,255);
                else if(op==V_ROW_DOT)sum+=x*other[j+i];
                else if(((op==V_ROW_MAX || op==V_ROW_ARGMAX)?x>y:x<y) || (params[2]!=0 && x==y))best=i;
            }
            if(op==V_ROW_INT_DOT)__builtin_memcpy(dst+j/width,&exact,4);
            else if(op==V_ROW_DOT)dst[j/width]=sum;
            else dst[j/width]=(op==V_ROW_ARGMAX || op==V_ROW_ARGMIN)?(float)best:src[j+best];
        }
        return;
    }
    // All RPC buffers are page aligned. The host pads the final vector.
    if(params[0]==1 && params[1]==0 && (op==V_ABS || op==V_NEGATE || op==V_A_RELU || op==V_IDENTITY || op==V_A_IDENTITY)){
        const HVX_Vector *in=(const HVX_Vector *)src;
        HVX_Vector *out=(HVX_Vector *)dst;
        for(u32 j=0;j<(n+31)/32;j++){
            HVX_Vector v=in[j];
            if(op==V_ABS)v=Q6_V_vand_VV(v,Q6_V_vsplat_R(0x7fffffff));
            if(op==V_NEGATE)v=Q6_V_vxor_VV(v,Q6_V_vsplat_R(0x80000000));
            if(op==V_A_RELU)v=Q6_Vw_vmax_VwVw(v,Q6_V_vzero());
            out[j]=v;
        }
    }else if(op>=V_LOGICAL_AND && op<=V_BIT_SHIFT_RIGHT){
        for(u32 j=0;j<n;j++){
            u32 x,y;__builtin_memcpy(&x,src+j,4);__builtin_memcpy(&y,other+j,4);
            u32 z=word_op(op,x,y,params[2]);__builtin_memcpy(dst+j,&z,4);
        }
    }else if(ElishGroupOp(op)){
        for(u32 j=0;j<n;j+=cfg->group)group_compute(op,src+j,dst+j,cfg->group,params[2],params[3]);
    }else for(u32 j=0;j<n;j++){
        float x=src[j];
        if(params[0]!=1 || params[1]!=0)x=x*params[0]+params[1];
        dst[j]=point(op,x,other[j],params[2],params[3]);
    }
}
