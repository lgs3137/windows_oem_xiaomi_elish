#pragma once
#include "buffers.h"
using Desc=D3D12DDIARG_CREATERESOURCE_0088;
using Layout=D3D12DDI_RESOURCE_ALLOCATION_INFO_0022;
struct Heap { UINT64 size; D3DKMT_HANDLE allocation; };
struct Buffer { Heap *heap; UINT64 width,offset; Buffer *next; };
struct Queue { D3D12DDI_HRTCOMMANDQUEUE rt; D3DDDICB_CREATECONTEXT context; HvxDevice *device; UINT serial; };
struct Fence { D3D12DDI_FENCE placement; };
static HvxDevice *Dev(D3D12DDI_HDEVICE d){return (HvxDevice*)d.pDrvPrivate;}
static Layout Describe(UINT64 width){
    Layout l={};l.Layout=D3D12DDI_TL_ROW_MAJOR;l.ResourceDataAlignment=65536;
    l.ResourceDataSize=width && width<=HvxLimit ? (width+65535)&~65535ull : UINT64_MAX;
    l.AdditionalDataAlignment=l.AdditionalDataHeaderAlignment=1;
    return l;
}
static bool Supported(const Desc &r){
    return r.ResourceType==D3D12DDI_RT_BUFFER && r.Width && r.Width<=HvxLimit &&
        r.Format==DXGI_FORMAT_UNKNOWN && r.SampleDesc.Count==1 && r.Height==1 &&
        r.DepthOrArraySize==1 && r.MipLevels==1 && r.Layout==D3D12DDI_TL_ROW_MAJOR;
}
static HRESULT APIENTRY CreateBuffer(D3D12DDI_HDEVICE d,const D3D12DDIARG_CREATEHEAP_0001 *p,
    D3D12DDI_HHEAP hh,D3D12DDI_HRTRESOURCE rt,const Desc *r,const D3D12DDI_CLEAR_VALUES *clear,
    D3D12DDI_HPROTECTEDRESOURCESESSION_0030 prot,D3D12DDI_HRESOURCE hr){
    auto h=(Heap*)hh.pDrvPrivate;
    // Runtime places buffers against the heap's backing resource on this DDI.
    UINT64 off=r?r->ReuseBufferGPUVA.BaseAddress.UMD.Offset:0;
    if(!p && !h && r){
        auto dev=Dev(d);AcquireSRWLockShared(&dev->guard);
        for(auto b=dev->buffers;b;b=b->next){
            if(b!=r->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate)continue;
            if(off<=b->width && r->Width<=b->width-off){h=b->heap;off+=b->offset;}
            break;
        }
        ReleaseSRWLockShared(&dev->guard);
    }
    if(!h || prot.pDrvPrivate || clear || (!p&&!r) || (r&&(!Supported(*r)||!hr.pDrvPrivate)))return DXGI_ERROR_UNSUPPORTED;
    if(p){
        if(!p->ByteSize || p->ByteSize>HvxLimit || (p->ByteSize&65535) || p->Alignment>65536 ||
            p->MemoryPool!=D3D12DDI_MEMORY_POOL_L0 || (r&&r->Width>p->ByteSize))return E_INVALIDARG;
        HvxAlloc desc={HvxAllocTag,(UINT)p->ByteSize};
        D3D12DDI_ALLOCATION_INFO_0022 info={};info.pPrivateDriverData=&desc;info.PrivateDriverDataSize=sizeof desc;
        D3D12DDICB_ALLOCATE_0022 a={};a.NumAllocations=1;a.pAllocationInfo=&info;a.hResource=rt.handle;
        a.pPrivateDriverData=&desc;a.PrivateDriverDataSize=sizeof(desc);
        HRESULT result=Dev(d)->um->pfnAllocateCb(Dev(d)->rt,&a);
        Trace("allocate",desc.bytes,(UINT)result);
        if(FAILED(result))return result;
        auto dev=Dev(d);
        // CPU mapping and inline DMA both consume these allocations. The
        // physical context has no GPU VA submission to fault them in later.
        D3DDDI_MAKERESIDENT mr={};
        mr.hPagingQueue=dev->paging.hPagingQueue;
        mr.NumAllocations=1;mr.AllocationList=&info.hAllocation;
        result=dev->kt->pfnMakeResidentCb(dev->rt.handle,&mr);
        Trace("resident",(UINT)result,mr.PagingFenceValue);
        if(result==E_PENDING){
            D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait={};
            wait.ObjectCount=1;wait.ObjectHandleArray=&dev->paging.hSyncObject;
            wait.FenceValueArray=&mr.PagingFenceValue;
            result=dev->kt->pfnWaitForSynchronizationObjectFromCpuCb(dev->rt.handle,&wait);
        }
        if(FAILED(result)){
            D3D12DDICB_DEALLOCATE_0022 release={};release.NumAllocations=1;release.HandleList=&info.hAllocation;
            dev->um->pfnDeallocateCb(dev->rt,&release);return result;
        }
        new(h) Heap{p->ByteSize,info.hAllocation};
    }
    if(r){
        if(off>h->size || r->Width>h->size-off)return E_INVALIDARG;
        auto dev=Dev(d);AcquireSRWLockExclusive(&dev->guard);
        dev->buffers=new(hr.pDrvPrivate) Buffer{h,r->Width,off,dev->buffers};
        ReleaseSRWLockExclusive(&dev->guard);
    }
    return S_OK;
}
static void APIENTRY DestroyBuffer(D3D12DDI_HDEVICE d,D3D12DDI_HHEAP hh,D3D12DDI_HRESOURCE hr){
    if(hr.pDrvPrivate){
        auto dev=Dev(d);AcquireSRWLockExclusive(&dev->guard);
        auto link=&dev->buffers;
        while(*link && *link!=hr.pDrvPrivate)link=&(*link)->next;
        if(*link){auto b=*link;*link=b->next;b->~Buffer();}
        ReleaseSRWLockExclusive(&dev->guard);
    }
    if(auto h=(Heap*)hh.pDrvPrivate){
        D3D12DDICB_DEALLOCATE_0022 a={};a.HandleList=&h->allocation;a.NumAllocations=1;
        Dev(d)->um->pfnDeallocateCb(Dev(d)->rt,&a);h->~Heap();
    }
}
static HRESULT APIENTRY Map(D3D12DDI_HDEVICE d,D3D12DDI_HHEAP h,void **out){
    D3DDDICB_LOCK2 a={};a.hAllocation=((Heap*)h.pDrvPrivate)->allocation;
    HRESULT hr=Dev(d)->kt->pfnLock2Cb(Dev(d)->rt.handle,&a);
    *out=SUCCEEDED(hr)?a.pData:nullptr;Trace("map",(UINT)hr);return hr;
}
static void APIENTRY Unmap(D3D12DDI_HDEVICE d,D3D12DDI_HHEAP h){
    D3DDDICB_UNLOCK2 a={};a.hAllocation=((Heap*)h.pDrvPrivate)->allocation;
    Dev(d)->kt->pfnUnlock2Cb(Dev(d)->rt.handle,&a);
}
static HRESULT APIENTRY CreateQueue(D3D12DDI_HDEVICE d,const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *p,D3D12DDI_HCOMMANDQUEUE q,D3D12DDI_HRTCOMMANDQUEUE rt){
    Trace("queue",p->QueueFlags,p->NodeMask);
    if(p->NodeMask>1 || (p->QueueFlags&~6u) || p->SchedulingGroup.pDrvPrivate)return DXGI_ERROR_UNSUPPORTED;
    D3DDDICB_CREATECONTEXT a={};a.EngineAffinity=1;
    HRESULT hr=Dev(d)->um->pfnCreateContextCb(rt,&a);Trace("context",(UINT)hr);
    if(SUCCEEDED(hr))new(q.pDrvPrivate) Queue{rt,a,Dev(d)};
    return hr;
}
static void APIENTRY DestroyQueue(D3D12DDI_HDEVICE d,D3D12DDI_HCOMMANDQUEUE q){
    auto queue=(Queue*)q.pDrvPrivate;D3DDDICB_DESTROYCONTEXT a={};a.hContext=queue->context.hContext;
    Dev(d)->um->pfnDestroyContextCb(queue->rt,&a);queue->~Queue();
}
// The runtime schedules monitored fences on the real context. The UMD
// supplies only the physical broadcast mask for the single adapter.
static void APIENTRY FenceMask(D3D12DDI_HCOMMANDQUEUE,D3D12DDIARG_FENCE_OPERATION *op){op->PhysicalAdapterMask=1;}
static void Objects(D3D12DDI_DEVICE_FUNCS_CORE_0102 *t){
    t->pfnCalcPrivateCommandQueueSize=[](D3D12DDI_HDEVICE,const D3D12DDIARG_CREATECOMMANDQUEUE_0050*){return sizeof(Queue);};
    t->pfnCreateCommandQueue=CreateQueue;t->pfnDestroyCommandQueue=DestroyQueue;
    t->pfnCalcPrivateFenceSize=[](D3D12DDI_HDEVICE,const D3D12DDIARG_CREATE_FENCE*){return sizeof(Fence);};
    t->pfnCreateFence=[](D3D12DDI_HDEVICE,D3D12DDI_HFENCE h,const D3D12DDIARG_CREATE_FENCE *p)->HRESULT{
        Trace("fence",p->FenceCount);if(p->FenceCount!=1 || !p->Fences)return E_INVALIDARG;
        new(h.pDrvPrivate) Fence{p->Fences[0]};return S_OK;};
    t->pfnDestroyFence=[](D3D12DDI_HDEVICE,D3D12DDI_HFENCE h){((Fence*)h.pDrvPrivate)->~Fence();};
    t->pfnCalcPrivateHeapAndResourceSizes=[](D3D12DDI_HDEVICE,const D3D12DDIARG_CREATEHEAP_0001 *p,const Desc *r,D3D12DDI_HPROTECTEDRESOURCESESSION_0030){return D3D12DDI_HEAP_AND_RESOURCE_SIZES{p?sizeof(Heap):0,r?sizeof(Buffer):0};};
    t->pfnCalcPrivateOpenedHeapAndResourceSizes=[](D3D12DDI_HDEVICE,const D3D12DDIARG_OPENHEAP_0003*,D3D12DDI_HPROTECTEDRESOURCESESSION_0030){return D3D12DDI_HEAP_AND_RESOURCE_SIZES{sizeof(Heap),sizeof(Buffer)};};
    Unsupported(t->pfnOpenHeapAndResource);
    t->pfnCreateHeapAndResource=CreateBuffer;t->pfnDestroyHeapAndResource=DestroyBuffer;
    t->pfnMapHeap=Map;t->pfnUnmapHeap=Unmap;
    t->pfnCheckResourceAllocationInfo=[](D3D12DDI_HDEVICE,const Desc *r,D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS,UINT,UINT,Layout *out){*out=Describe(Supported(*r)?r->Width:0);};
    t->pfnCheckExistingResourceAllocationInfo=[](D3D12DDI_HDEVICE,D3D12DDI_HRESOURCE r,Layout *out){*out=Describe(((Buffer*)r.pDrvPrivate)->width);};
    t->pfnCheckSubresourceInfo=[](D3D12DDI_HDEVICE,D3D12DDI_HRESOURCE r,UINT,D3D12DDI_SUBRESOURCE_INFO *out){*out={};out->RowStride=out->DepthStride=((Buffer*)r.pDrvPrivate)->width;};
    t->pfnCheckResourceAllocationHandle=[](D3D12DDI_HDEVICE,D3D10DDI_HRESOURCE r){return ((Buffer*)r.pDrvPrivate)->heap->allocation;};
    t->pfnCheckResourceVirtualAddress=[](D3D12DDI_HDEVICE,D3D12DDI_HRESOURCE r){auto b=(Buffer*)r.pDrvPrivate;return (D3D12DDI_GPU_VIRTUAL_ADDRESS(b->heap->allocation)<<32)|b->offset;};
}
