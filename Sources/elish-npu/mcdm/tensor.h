#pragma once
#include <cmath>
// Inbox ARM64 DirectML buffer metadata, in 64-bit words. An extent is
// measured in FP32 elements. Strides can describe padded or broadcast inputs.
struct Tensor {
    UINT dim[4],stride[4],extent;
    UINT At(UINT a,UINT b,UINT c,UINT d)const{
        return a*stride[0]+b*stride[1]+c*stride[2]+d*stride[3];
    }
    bool Parse(const UINT64 *w,bool output=false,UINT type=0){
        if(w[0]!=type||w[1]||w[2]!=4||w[7]||w[12]||w[17]!=4||w[18]||!w[19]||w[19]>HvxLimit/4)return false;
        extent=(UINT)w[19];UINT64 end=1,count=1;
        for(int i=3;i>=0;--i){
            if(!w[3+i] || w[3+i]>HvxLimit/4 || w[8+i]>HvxLimit/4 ||
               (w[13+i]!=1 && w[13+i]!=2 && w[13+i]!=4))return false;
            dim[i]=(UINT)w[3+i];stride[i]=(UINT)w[8+i];
            if(output && dim[i]>1 && stride[i]!=count)return false;
            count*=dim[i];end+=(UINT64)(dim[i]-1)*stride[i];
            if(count>HvxLimit/4 || end>extent)return false;
        }
        return !output || count==extent;
    }
};
enum class Function { Gemm,Convolution,Reduce,Pool,Mvn,Batch,Rnn,Gru,Lstm,Attn,Roi,Arg };
#include "native_plan.h"
struct Plan {
    Function fn;
    Tensor a,b,y,c;
    NativePlan native;
    UINT rows,cols,depth,batches,groups;
    UINT step[2],dilation[2],pad[2],window[2],axes,reduce;
    bool transA,transB,relu,flip;
    float alpha,beta;
    bool Spatial(const UINT64 *w){
        for(UINT i=0;i<2;i++){
            bool conv=fn==Function::Convolution;
            UINT z=conv?84:42;
            auto s=w[z+i],d=conv?w[z+3+i]:1,k=conv?b.dim[2+i]:w[z+3+i];
            auto left=w[z+6+i],right=w[z+9+i];
            if(!s||!k||!d||s>65536||d>65536||k>65536||left>65536||right>65536)return false;
            auto width=(k-1)*d+1,span=a.dim[2+i]+left+right;
            if(span<width || (span-width)/s+1!=y.dim[2+i] || left>=width || right>=width)return false;
            step[i]=(UINT)s;dilation[i]=(UINT)d;window[i]=(UINT)k;pad[i]=(UINT)left;
        }
        return a.dim[0]==y.dim[0] && UINT64(window[0])*window[1]<=HvxLimit/4;
    }
    bool Parse(Function kind,const UINT64 *w){
        fn=kind;alpha=beta=1;groups=1;
        if(fn==Function::Reduce && w[40]<2)fn=Function::Arg;
        if(fn>=Function::Mvn)return native.Parse(fn,w);
        if(!a.Parse(w))return false;
        if(fn==Function::Reduce || fn==Function::Pool){
            if(!y.Parse(w+20,true))return false;
            rows=y.extent;cols=batches=depth=1;
            if(fn==Function::Reduce){
                if(w[41] || !w[42] || w[42]>15 || w[43] || w[40]>11 || w[40]<2)return false;
                axes=(UINT)w[42];reduce=(UINT)w[40];
                for(UINT i=0;i<4;i++){
                    bool selected=(axes&(1u<<i))!=0;
                    if(y.dim[i]!=(selected?1:a.dim[i]))return false;
                    if(selected)depth*=a.dim[i];
                }
            }else{
                // Pooling kind 1 is Lp. This schema carries no P, so let DirectML
                // choose a lossless lowering (e.g. a global L1 or L2 reduction).
                if((w[40]!=0 && w[40]!=2) || w[41] || w[44] || w[47] || w[50] || w[53] || w[54]!=2 || w[55] ||
                   a.dim[1]!=y.dim[1] || !Spatial(w))return false;
                reduce=w[40]==2?7:0;depth=window[0]*window[1];
            }
        }else{
            if(!b.Parse(w+20)||!y.Parse(w+61,true)||w[60]>1)return false;
            if(!w[60]){if(!c.Parse(w+40))return false;}
            else for(UINT i=40;i<60;i++)if(w[i])return false;
            UINT act=fn==Function::Gemm?85:103;
            if(w[act+1] || w[act+3] || !((w[act]==0 && w[act+2]==1)||(w[act]==9 && w[act+2]==0)))return false;
            relu=w[act]==9;
            if(fn==Function::Gemm){
                if(w[81] || w[82]>1 || w[83]>1)return false;
                transA=w[82]!=0;transB=w[83]!=0;
                memcpy(&alpha,w+84,4);memcpy(&beta,(const BYTE*)(w+84)+4,4);
                if(!std::isfinite(alpha)||!std::isfinite(beta))return false;
                rows=y.dim[2];cols=y.dim[3];depth=a.dim[transA?2:3];batches=y.dim[0]*y.dim[1];
                if(a.dim[transA?3:2]!=rows || b.dim[transB?3:2]!=depth || b.dim[transB?2:3]!=cols)return false;
                for(UINT i=0;i<4;i++){
                    if(i<2 && (a.dim[i]!=y.dim[i] || b.dim[i]!=y.dim[i]))return false;
                    if(c.extent && c.dim[i]!=y.dim[i] && c.dim[i]!=1)return false;
                }
            }else{
                if(w[81]>1 || w[82] || w[83] || w[86] || w[89] || w[92] || w[95] || w[96]!=2 ||
                   w[97] || w[98] || w[99] || w[100] || w[101] || !w[102] || w[102]>a.dim[1] || !Spatial(w))return false;
                groups=(UINT)w[102];flip=w[81]==0;
                if(a.dim[1]%groups || y.dim[1]%groups || b.dim[0]!=y.dim[1] || b.dim[1]!=a.dim[1]/groups)return false;
                if(c.extent && (c.dim[0]!=1 || c.dim[1]!=y.dim[1] || c.dim[2]!=1 || c.dim[3]!=1))return false;
                rows=y.dim[2]*y.dim[3];cols=y.dim[1]/groups;depth=b.dim[1]*b.dim[2]*b.dim[3];batches=y.dim[0]*groups;
            }
        }
        // Bound expansion before issuing any work, including broadcast inputs.
        return UINT64(batches)*((rows+63)/64)*((cols+127)/128)*((depth+255)/256)<=4096;
    }
};
