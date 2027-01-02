#pragma once
#include <cmath>
#include <memory>
#include "../elish_ml.h"
// HVX v66 has unsigned byte dot products. Split a finite binary32 tensor
// into sparse signed base-256 planes with no rounding. Plane 19 has unit
// weight. Each nonempty pair is a separate WDDM job on the compute DSP.
struct Planes {
    static constexpr unsigned Count=70;
    std::unique_ptr<BYTE[]> part[Count];
    HRESULT Split(const BYTE *src,UINT count){
        for(UINT i=0;i<count;i++){
            UINT bits;memcpy(&bits,src+4*i,4);
            UINT e=(bits>>23)&255;
            if(e==255)return DXGI_ERROR_UNSUPPORTED;
            UINT mantissa=(bits&0x7fffff)|(e?0x800000:0);
            UINT shift=(e?e:1)+2;
            UINT slot=(shift/8)*2+(bits>>31);
            for(UINT value=mantissa<<(shift%8);value;value>>=8,slot+=2){
                if(!(value&255))continue;
                if(slot>=Count)return E_INVALIDARG;
                if(!part[slot])part[slot].reset(new(std::nothrow) BYTE[count]{});
                if(!part[slot])return E_OUTOFMEMORY;
                part[slot][i]=(BYTE)value;
            }
        }
        return S_OK;
    }
};
static HRESULT Access(Queue *q,const Command &cmd,UINT i,UINT at,UINT length,BYTE *bytes,bool write){
    auto dev=q->device;HD d={dev};
    if(i>=_countof(cmd.handles) || (cmd.packet.op!=HvxVector && i>=_countof(cmd.packet.offset)))return E_INVALIDARG;
    UINT64 pos=UINT64(cmd.packet.op==HvxVector?cmd.offsets[i]:cmd.packet.offset[i])+at;
    bool valid=false;
    AcquireSRWLockShared(&dev->guard);
    for(auto b=dev->buffers;b;b=b->next){
        if(b->heap->allocation==cmd.handles[i] && pos>=b->offset && pos+length<=b->offset+b->width){valid=true;break;}
    }
    ReleaseSRWLockShared(&dev->guard);
    if(!valid)return E_INVALIDARG;
    Heap h={0,cmd.handles[i]};D3D12DDI_HHEAP heap={&h};void *data=nullptr;
    HRESULT hr=Map(d,heap,&data);if(FAILED(hr))return hr;
    auto addr=(BYTE*)data+pos;
    if(write)memcpy(addr,bytes,length);else memcpy(bytes,addr,length);
    Unmap(d,heap);return hr;
}
static HRESULT RunPacket(Queue *q,const Command &cmd,UINT at,UINT n,HvxReply *reply,const BYTE *left=nullptr,const BYTE *right=nullptr){
    auto dev=q->device;auto &a=q->context;
    auto dma=(HvxDma*)a.pCommandBuffer;
    if(!dma || a.CommandBufferSize<sizeof(HvxDma))return E_OUTOFMEMORY;
    if(!++q->serial)++q->serial;
    dma->serial=q->serial;dma->tag=HvxAllocTag;dma->op=cmd.packet.op;
    UINT inlineSize=cmd.packet.op==HvxReduce?sizeof(ELISH_REDUCE_INPUT):cmd.packet.op==HvxVector?sizeof(ELISH_VECTOR_INPUT):0;
    if(inlineSize){if(!left)return E_INVALIDARG;memcpy(dma->data,left,inlineSize);}
    else if(left){memcpy(dma->data,left,16384);memcpy(dma->data+16384,right,32768);}
    else {HRESULT hr=Access(q,cmd,0,at,n,dma->data,false);if(FAILED(hr))return hr;}
    D3DDDICB_RENDER r={};r.hContext=a.hContext;r.CommandLength=offsetof(HvxDma,data)+(inlineSize?inlineSize:left?49152:n);
    HRESULT hr=dev->kt->pfnRenderCb(dev->rt.handle,&r);Trace("submit",(UINT)hr,n);
    if(FAILED(hr))return hr;
    a.pCommandBuffer=r.pNewCommandBuffer;a.CommandBufferSize=r.NewCommandBufferSize;
    D3DDDICB_ESCAPE e={};e.hDevice=dev->rt.handle;e.hContext=a.hContext;
    e.pPrivateDriverData=reply;e.PrivateDriverDataSize=sizeof(*reply);
    reply->tag=HvxAllocTag;reply->serial=q->serial;reply->length=0;
    auto start=GetTickCount64();
    for(UINT attempt=0;;attempt++){
        hr=dev->kt->pfnEscapeCb(dev->adapter->rt,&e);
        if(FAILED(hr))return hr;
        if(reply->length)break;
        if(GetTickCount64()-start>5000)return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if(attempt<32)SwitchToThread();else Sleep(1);
    }
    Trace("reply",(UINT)reply->status,reply->length);
    if(reply->length!=n || reply->status || reply->serial!=q->serial)return E_FAIL;
    return S_OK;
}
static HRESULT MultiplyTile(Queue *q,const Command &cmd,HvxReply *reply,const float *x,const float *y,double *sum){
    Planes a,b;
    HRESULT hr=a.Split((const BYTE*)x,64*256);if(FAILED(hr))return hr;
    hr=b.Split((const BYTE*)y,256*128);if(FAILED(hr))return hr;
    for(UINT i=0;i<Planes::Count;i++)if(a.part[i]){
        for(UINT j=0;j<Planes::Count;j++)if(b.part[j]){
            hr=RunPacket(q,cmd,0,32768,reply,a.part[i].get(),b.part[j].get());
            if(FAILED(hr))return hr;
            double weight=std::ldexp(((i^j)&1)?-1.:1.,8*(int(i/2+j/2)-38));
            for(UINT k=0;k<8192;k++){
                UINT dot;memcpy(&dot,reply->data+4*k,4);
                sum[k]+=weight*dot;
            }
        }
    }
    return S_OK;
}
#include "contract.h"
#include "native_execute.h"
static HRESULT Submit(Queue *q,const Command &cmd){
    std::unique_ptr<HvxReply> reply(new(std::nothrow) HvxReply{});
    if(!reply)return E_OUTOFMEMORY;
    HRESULT hr;
    if(cmd.packet.op==HvxCopy){
        for(UINT at=0;at<cmd.packet.length;){
            UINT n=min(cmd.packet.length-at,(UINT)sizeof(reply->data));
            hr=RunPacket(q,cmd,at,n,reply.get());if(FAILED(hr))return hr;
            hr=Access(q,cmd,1,at,n,reply->data,true);if(FAILED(hr))return hr;
            at+=n;
        }
        return S_OK;
    }
    if(cmd.packet.op==HvxVector)return NativeExecute(q,cmd,reply.get());
    if(cmd.packet.op!=HvxMatMul)return E_INVALIDARG;
    return Contract(q,cmd,reply.get());
}
