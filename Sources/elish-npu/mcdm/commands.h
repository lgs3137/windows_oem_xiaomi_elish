#pragma once
struct Pool { UINT64 generation; };
struct Recorder { Pool *target; };
#include "tensor.h"
struct Command { HvxPacket packet; D3DKMT_HANDLE handles[6]; Plan plan; UINT offsets[6]; };
struct List {
    HvxDevice *dev;
    D3D12DDI_HRTCOMMANDLIST rt;
    bool closed;
    Command *commands;
    UINT count, capacity;
    D3D12DDI_HDESCRIPTORHEAP heaps[2];
    void Error(HRESULT hr){Trace("error",(UINT)hr);dev->um->pfnSetCommandListErrorCb(rt,hr);}
    void Append(Buffer *dst,Buffer *src,UINT64 d,UINT64 s,UINT64 n){
        Trace("append",closed,n);Trace("offsets",(UINT)d,s); if(closed || !dst || !src || d>dst->width || s>src->width || n>dst->width-d || n>src->width-s){Error(E_INVALIDARG);return;}
        if(!n)return;
        Command cmd={{HvxCopy,(UINT)n,{(UINT)(s+src->offset),(UINT)(d+dst->offset)}},{src->heap->allocation,dst->heap->allocation}};
        Record(cmd);
    }
    void Record(const Command &cmd){
        if(count==capacity){
            if(capacity>=65536){Error(E_OUTOFMEMORY);return;}
            UINT next=capacity?capacity*2:8;
            auto fresh=new(std::nothrow) Command[next];
            if(!fresh){Error(E_OUTOFMEMORY);return;}
            if(count)memcpy(fresh,commands,count*sizeof(Command));
            delete[] commands;commands=fresh;capacity=next;
        }
        commands[count++]=cmd;
    }
    ~List(){delete[] commands;}
};
using HP=D3D12DDI_HCOMMANDPOOL_0040;
using HR=D3D12DDI_HCOMMANDRECORDER_0040;
using HL=D3D12DDI_HCOMMANDLIST;
using HD=D3D12DDI_HDEVICE;
static void CommandObjects(D3D12DDI_DEVICE_FUNCS_CORE_0102 *t){
    t->pfnCalcPrivateCommandPoolSize=[](HD,const D3D12DDIARG_CREATE_COMMAND_POOL_0040*){return sizeof(Pool);};
    t->pfnCreateCommandPool=[](HD,const D3D12DDIARG_CREATE_COMMAND_POOL_0040*,HP p)->HRESULT{Trace("pool");new(p.pDrvPrivate)Pool{};return S_OK;};
    t->pfnResetCommandPool=[](HD,HP p){++((Pool*)p.pDrvPrivate)->generation;};
    t->pfnDestroyCommandPool=[](HD,HP p){((Pool*)p.pDrvPrivate)->~Pool();};
    t->pfnCalcPrivateCommandRecorderSize=[](HD,const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040*){return sizeof(Recorder);};
    t->pfnCreateCommandRecorder=[](HD,const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *a,HR r)->HRESULT{Trace("recorder",a->QueueFlags);new(r.pDrvPrivate)Recorder{};return S_OK;};
    t->pfnDestroyCommandRecorder=[](HD,HR r){((Recorder*)r.pDrvPrivate)->~Recorder();};
    t->pfnCommandRecorderSetCommandPoolAsTarget=[](HD,HR r,HP p){((Recorder*)r.pDrvPrivate)->target=(Pool*)p.pDrvPrivate;};
    t->pfnCalcPrivateCommandListSize=[](HD,const D3D12DDIARG_CREATE_COMMAND_LIST_0040*){return sizeof(List);};
    t->pfnCreateCommandList=[](HD d,const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *p,HL h,D3D12DDI_HRTCOMMANDLIST rt)->HRESULT{
        Trace("list",p->QueueFlags,p->NodeMask);
        if(p->NodeMask>1 || p->Type!=D3D12DDI_COMMAND_LIST_TYPE_DIRECT || (p->QueueFlags&~6u))return DXGI_ERROR_UNSUPPORTED;
        new(h.pDrvPrivate) List{Dev(d),rt};
        Dev(d)->um->pfnSetCommandListDDITableCb(rt,Dev(d)->adapter->list);
        return S_OK;};
    t->pfnDestroyCommandList=[](HD,HL h){((List*)h.pDrvPrivate)->~List();};
}
static void ListFunctions(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099 *l){
    l->pfnSetDescriptorHeaps=[](HL h,UINT count,D3D12DDI_HDESCRIPTORHEAP *heaps){
        auto p=(List*)h.pDrvPrivate;
        Trace("heaps",count);if(count>2 || (count && !heaps)){p->Error(E_INVALIDARG);return;}
        for(UINT i=0;i<2;i++)p->heaps[i]=i<count?heaps[i]:D3D12DDI_HDESCRIPTORHEAP{};
    };
    l->pfnSetPredication=[](HL h,D3D12DDI_HRESOURCE r,UINT64,D3D12DDI_PREDICATION_OP){if(r.pDrvPrivate)((List*)h.pDrvPrivate)->Error(DXGI_ERROR_UNSUPPORTED);};
    l->pfnSetPipelineState=[](HL h,D3D12DDI_HPIPELINESTATE state){if(state.pDrvPrivate)((List*)h.pDrvPrivate)->Error(DXGI_ERROR_UNSUPPORTED);};
    l->pfnSetComputeRootSignature=[](HL h,D3D12DDI_HROOTSIGNATURE root){if(root.pDrvPrivate)((List*)h.pDrvPrivate)->Error(DXGI_ERROR_UNSUPPORTED);};
    l->pfnClearRootArguments=[](HL){}; // no root bindings at FL 1.0 Generic
    l->pfnSetMarker=[](HL,UINT64 marker){Trace("marker",0,marker);};
    l->pfnCloseCommandList=[](HL h){((List*)h.pDrvPrivate)->closed=true;Trace("close");};
    l->pfnResetCommandList=[](HL h,const D3D12DDIARG_RESETCOMMANDLIST_0040*){auto p=(List*)h.pDrvPrivate;p->closed=false;p->count=0;};
    l->pfnCopyBufferRegion=[](HL h,D3D12DDIARG_BUFFER_PLACEMENT dst,D3D12DDIARG_BUFFER_PLACEMENT src,UINT64 n){
        auto &d=dst.BaseAddress.UMD;auto &s=src.BaseAddress.UMD;
        ((List*)h.pDrvPrivate)->Append((Buffer*)d.hResource.pDrvPrivate,(Buffer*)s.hResource.pDrvPrivate,d.Offset,s.Offset,n);};
    l->pfnResourceCopy=[](HL h,D3D12DDI_HRESOURCE d,D3D12DDI_HRESOURCE s){auto src=(Buffer*)s.pDrvPrivate;
        ((List*)h.pDrvPrivate)->Append((Buffer*)d.pDrvPrivate,src,0,0,src->width);};
    // CPU-coherent host buffers, serialized commands, no texture states.
    l->pfnResourceBarrier=[](HL,UINT,const D3D12DDIARG_RESOURCE_BARRIER_0022*){MemoryBarrier();};
}
#include "gemm.h"
static void APIENTRY Execute(D3D12DDI_HCOMMANDQUEUE q,UINT count,const HL *lists){
    auto queue=(Queue*)q.pDrvPrivate;auto dev=queue->device;
    for(UINT i=0;i<count;++i){
        auto list=(List*)lists[i].pDrvPrivate;
        if(!list->closed || list->dev!=dev){dev->um->pfnSetErrorCb(dev->rt,E_INVALIDARG);return;}
        for(UINT k=0;k<list->count;k++){
            HRESULT hr=Submit(queue,list->commands[k]);
            if(FAILED(hr)){dev->um->pfnSetErrorCb(dev->rt,hr);return;}
        }
    }
}
