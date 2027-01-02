#pragma once
using Cpu=D3D12DDI_CPU_DESCRIPTOR_HANDLE;
using Kind=D3D12DDI_DESCRIPTOR_HEAP_TYPE;
using DH=D3D12DDI_HDESCRIPTORHEAP;
using DD=D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001;
union View {
    D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
    D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
    D3D12DDI_CONSTANT_BUFFER_VIEW_DESC cbv;
    D3D12DDI_SAMPLER_DESC_0096 sampler;
};
struct Views { View *base; UINT count; Kind type; };
static void Descriptors(D3D12DDI_DEVICE_FUNCS_CORE_0102 *t){
    t->pfnCalcPrivateDescriptorHeapSize=[](HD,const DD*){return sizeof(Views);};
    t->pfnCreateDescriptorHeap=[](HD,const DD *a,DH h)->HRESULT{
        Trace("descriptors",a->Type,a->NumDescriptors);
        if(!a->NumDescriptors || a->Type>D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER ||
            a->NumDescriptors>(a->Type==D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER?2048u:1000000u))return E_INVALIDARG;
        auto base=new(std::nothrow)View[a->NumDescriptors]{};
        if(!base)return E_OUTOFMEMORY;
        new(h.pDrvPrivate)Views{base,a->NumDescriptors,a->Type};return S_OK;};
    t->pfnDestroyDescriptorHeap=[](HD,DH h){auto v=(Views*)h.pDrvPrivate;delete[] v->base;v->~Views();};
    t->pfnGetDescriptorSizeInBytes=[](HD,Kind){return (UINT)sizeof(View);};
    t->pfnGetCPUDescriptorHandleForHeapStart=[](HD,DH h){return Cpu{(SIZE_T)((Views*)h.pDrvPrivate)->base};};
    t->pfnGetGPUDescriptorHandleForHeapStart=[](HD,DH h){return D3D12DDI_GPU_DESCRIPTOR_HANDLE{(UINT64)((Views*)h.pDrvPrivate)->base};};
    t->pfnCreateShaderResourceView=[](HD,const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *a,Cpu p){((View*)p.ptr)->srv=*a;};
    t->pfnCreateUnorderedAccessView=[](HD,const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *a,Cpu p){((View*)p.ptr)->uav=*a;};
    t->pfnCreateConstantBufferView=[](HD,const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *a,Cpu p){((View*)p.ptr)->cbv=*a;};
    t->pfnCreateSampler=[](HD,const D3D12DDIARG_CREATE_SAMPLER_0096 *a,Cpu p){((View*)p.ptr)->sampler=*a->pSamplerDesc;};
    t->pfnCopyDescriptorsSimple=[](HD,UINT n,Cpu d,Cpu s,Kind){memmove((void*)d.ptr,(void*)s.ptr,n*sizeof(View));};
    t->pfnCopyDescriptors=[](HD,UINT nd,const Cpu *d,const UINT *ds,UINT ns,const Cpu *s,const UINT *ss,Kind){
        UINT i=0,j=0,x=0,y=0;
        while(i<nd && j<ns){
            if(x==(ds?ds[i]:1)){++i;x=0;continue;}
            if(y==(ss?ss[j]:1)){++j;y=0;continue;}
            ((View*)d[i].ptr)[x++]=((View*)s[j].ptr)[y++];
        }
    };
}
