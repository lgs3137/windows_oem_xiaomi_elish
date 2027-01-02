// ARM64 D3D12 DDI for the physical HVX adapter. No graphics or DXIL support.
#include <windows.h>
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#include <d3d12.h>
#include <d3d12umddi.h>
#include <cstdio>
#include <new>
struct HvxAdapter { D3D12DDI_HRTTABLE list; HANDLE rt; };
struct Buffer;
struct HvxDevice { HvxAdapter *adapter; D3D12DDI_HRTDEVICE rt; const D3DDDI_DEVICECALLBACKS *kt; const D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 *um; SRWLOCK guard; Buffer *buffers; D3DDDICB_CREATEPAGINGQUEUE paging; };
static void Trace(const char *name, UINT value=0, SIZE_T size=0) {
    char b[8];
    if (GetEnvironmentVariableA("ELISH_HVX_TRACE",b,sizeof b)==1 && b[0]=='1') {
        fprintf(stderr,"HVX %s %u (%zu)\n",name,value,size);fflush(stderr);
    }
}
static constexpr GUID MatMulId={0x1e52ebab,0x25ba,0x463a,{0xa2,0x85,0x0a,0x78,0x8e,0xef,0x5d,0x01}};
static SIZE_T APIENTRY DeviceSize(D3D12DDI_HADAPTER,const D3D12DDIARG_CALCPRIVATEDEVICESIZE*) {return sizeof(HvxDevice);}
static HRESULT APIENTRY Create(D3D12DDI_HADAPTER a,const D3D12DDIARG_CREATEDEVICE_0003 *p) {
    Trace("create",p->Interface,p->Version);
    if(!p->hDrvDevice.pDrvPrivate || !p->pKTCallbacks||!p->p12UMCallbacks_0062)return E_INVALIDARG;
    auto dev=new(p->hDrvDevice.pDrvPrivate) HvxDevice{(HvxAdapter*)a.pDrvPrivate,p->hRTDevice,p->pKTCallbacks,p->p12UMCallbacks_0062};
    dev->paging.Priority=D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    HRESULT hr=dev->kt->pfnCreatePagingQueueCb(dev->rt.handle,&dev->paging);
    Trace("paging",(UINT)hr,dev->paging.hPagingQueue);return hr;
}
static void APIENTRY Destroy(D3D12DDI_HDEVICE d) {auto dev=static_cast<HvxDevice*>(d.pDrvPrivate);
    D3DDDI_DESTROYPAGINGQUEUE a={};a.hPagingQueue=dev->paging.hPagingQueue;
    dev->kt->pfnDestroyPagingQueueCb(dev->rt.handle,&a);dev->~HvxDevice();}
static HRESULT APIENTRY Close(D3D12DDI_HADAPTER h) {delete static_cast<HvxAdapter*>(h.pDrvPrivate);return S_OK;}
static HRESULT APIENTRY Versions(D3D12DDI_HADAPTER,UINT *n,UINT64 *v) {
    if(!n)return E_INVALIDARG;
    if(v && !*n)return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    *n=1;if(v)*v=D3D12DDI_SUPPORTED_0106;return S_OK;
}
static HRESULT APIENTRY Caps(D3D12DDI_HADAPTER,const D3D12DDIARG_GETCAPS *p) {
    Trace("caps",p->Type,p->DataSize);
    if(!p->pData || !p->DataSize)return E_INVALIDARG;
    switch(p->Type){
    case D3D12DDI_FEATURE_PLACED_RESOURCE_SUPPORT_INFO_106:{
        auto a=(D3D12DDI_FEATURE_DATA_PLACED_RESOURCE_SUPPORT_INFO_106*)p->pData;
        if(p->DataSize!=sizeof(*a))return E_INVALIDARG;
        a->Supported=a->ResourceType==D3D12DDI_RT_BUFFER && a->Format==DXGI_FORMAT_UNKNOWN &&
            a->MemoryPool==D3D12DDI_MEMORY_POOL_L0 && a->CreationNodeMask<=1 && a->VisibleNodeMask<=1;
        Trace("placed",a->ResourceType,a->Supported);return S_OK;}
    case D3D12DDI_FEATURE_HARDWARE_COPY_106:
        if(p->DataSize!=sizeof(D3D12DDI_FEATURE_DATA_HARDWARE_COPY_106))return E_INVALIDARG;
        ((D3D12DDI_FEATURE_DATA_HARDWARE_COPY_106*)p->pData)->Supported=TRUE;return S_OK;
    case D3D12DDICAPS_TYPE_3DPIPELINESUPPORT:
        if(p->DataSize!=sizeof(UINT))return E_INVALIDARG;
        *(D3D12DDI_3DPIPELINELEVEL*)p->pData=D3D12DDI_3DPIPELINELEVEL_1_0_GENERIC;return S_OK;
    case D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1:
        if(p->DataSize!=sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081))return E_INVALIDARG;
        ((D3D12DDI_3DPIPELINESUPPORT1_DATA_0081*)p->pData)->MaximumDriverSupportedFeatureLevel=D3D12DDI_3DPIPELINELEVEL_1_0_GENERIC;return S_OK;
    case D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY:
        if(p->DataSize!=sizeof(BOOL))return E_INVALIDARG;
        *(BOOL*)p->pData=TRUE;return S_OK;
    case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS:{
        auto l=(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS*)p->pData;
        if(p->DataSize!=sizeof(*l)||!p->pInfo||*(const UINT*)p->pInfo!=D3D12DDI_TL_ROW_MAJOR)return E_NOTIMPL;
        *l={};l->SubCaps[0]={16,1,1,1};return S_OK;}
    case D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE:{
        if(p->DataSize<sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS))return E_INVALIDARG;
        ZeroMemory(p->pData,p->DataSize);
        auto a=(D3D12DDI_MEMORY_ARCHITECTURE_CAPS*)p->pData;
        // All CPU-visible allocations are cached host memory. DSP transfers
        // go through the parent's copy and explicit cache maintenance.
        a->UMA=TRUE;a->IOCoherent=TRUE;a->CacheCoherent=TRUE;return S_OK;}
    case D3D12DDICAPS_TYPE_0011_SHADER_MODELS:{
        auto a=(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011*)p->pData;
        if(p->DataSize<sizeof(*a)||!a->pNumShaderModelsSupported)return E_INVALIDARG;
        *a->pNumShaderModelsSupported=0;return S_OK;}
    case D3D12DDICAPS_TYPE_GPUVA_CAPS:
        if(p->DataSize!=sizeof(UINT))return E_INVALIDARG;
        *(UINT*)p->pData=22;return S_OK; // 4 MiB physical segment
    case D3D12DDICAPS_TYPE_OPTIONS_0102:{
        auto a=(D3D12DDI_OPTIONS_DATA_0102*)p->pData;
        if(p->DataSize!=sizeof(*a))return E_INVALIDARG;
        *a={0,2048,2048,1000000};return S_OK;}
    case D3D12DDICAPS_TYPE_D3D12_OPTIONS:{
        auto a=(D3D12DDI_D3D12_OPTIONS_DATA_0089*)p->pData;
        if(p->DataSize!=sizeof(*a))return E_INVALIDARG;
        *a={};a->ResourceBindingTier=D3D12DDI_RESOURCE_BINDING_TIER_1;
        a->ResourceHeapTier=D3D12DDI_RESOURCE_HEAP_TIER_1;return S_OK;}
    case D3D12DDICAPS_TYPE_OPTIONS_0090:
    case D3D12DDICAPS_TYPE_OPTIONS_0091:
    case D3D12DDICAPS_TYPE_OPTIONS_0093:
    case D3D12DDICAPS_TYPE_OPTIONS_0098:
    case D3D12DDICAPS_TYPE_OPTIONS_0101:
    case D3D12DDICAPS_TYPE_ARCHITECTURE_INFO:

    case D3D12DDICAPS_TYPE_OPTIONS1_0103:
    case D3D12DDICAPS_TYPE_SHADER:

    case D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT:
    case D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES:
    case D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY:
    case D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS:
    case D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM:
        ZeroMemory(p->pData,p->DataSize);return S_OK;
    default:return E_NOTIMPL;
    }
}
static HRESULT APIENTRY Optional(D3D12DDI_HADAPTER,UINT *n,D3D12DDI_TABLE_REQUEST*) {if(!n)return E_INVALIDARG;*n=0;return S_OK;}
// Unsupported object creation must return an error before any command list
// or descriptor heap can reach the runtime. Never drop submitted work.
template<typename... A> static void Unsupported(HRESULT (APIENTRY *&fn)(A...)) {
    fn=[](A...)->HRESULT {Trace("unsupported object");return DXGI_ERROR_UNSUPPORTED;};
}
#define DML_TARGET_VERSION_USE_LATEST
#include "../directml_composite.h"
#include "objects.h"
#include "commands.h"
#include "descriptors.h"
#include "meta.h"
static HRESULT APIENTRY Fill(D3D12DDI_HADAPTER a,D3D12DDI_TABLE_TYPE type,void *out,SIZE_T size,UINT,D3D12DDI_HRTTABLE rt) {
    Trace("table",type,size);
    if(!out)return E_INVALIDARG;
    ZeroMemory(out,size);
    if(type==D3D12DDI_TABLE_TYPE_DEVICE_CORE) {
        auto t=(D3D12DDI_DEVICE_FUNCS_CORE_0102*)out;
        if(size<sizeof(*t))return E_INVALIDARG;
        Objects(t);
        CommandObjects(t);
        Descriptors(t);
        t->pfnCheckFormatSupport=[](D3D12DDI_HDEVICE,DXGI_FORMAT,UINT *bits){*bits=0;};
        t->pfnCheckMultisampleQualityLevels=[](D3D12DDI_HDEVICE,DXGI_FORMAT,UINT,D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS,UINT *levels){*levels=0;};
        t->pfnGetImplicitPhysicalAdapterMask=[](D3D12DDI_HDEVICE){return 1u;};
        t->pfnQueryNodeMap=[](D3D12DDI_HDEVICE,UINT n,UINT *map){for(UINT i=0;i<n;++i)map[i]=0;};
        MetaFunctions(t);
        return S_OK;
    }
    // Generic compute devices do not expose graphics/render state. These
    // tables stay unused until a corresponding object is created.
    switch(type) {
    case D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D:{
        auto l=(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099*)out;
        if(size<sizeof(*l))return E_INVALIDARG;
        ((HvxAdapter*)a.pDrvPrivate)->list=rt;
        ListFunctions(l);MetaList(l);return S_OK;}
    case D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D:{
        auto q=(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001*)out;
        if(size<sizeof(*q))return E_INVALIDARG;
        q->pfnExecuteCommandLists=Execute;q->pfnSignalFence=FenceMask;q->pfnWaitForFence=FenceMask;return S_OK;}
    case D3D12DDI_TABLE_TYPE_DXGI:
        return S_OK;
    case D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES:{
        auto e=(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096*)out;
        if(size<sizeof(*e))return E_INVALIDARG;
        e->pfnGetSupportedExtendedFeatures=[](D3D12DDI_HDEVICE,D3D12DDI_FEATURE_0020,UINT *count,D3D12DDI_FEATURE_0020*)->HRESULT{*count=0;return S_OK;};
        e->pfnGetSupportedExtendedFeatureVersions=[](D3D12DDI_HDEVICE,D3D12DDI_FEATURE_0020,UINT *count,UINT*)->HRESULT{*count=0;return S_OK;};
        Unsupported(e->pfnEnableExtendedFeature);
        return S_OK;}
    default:return E_NOTIMPL;
    }
}
extern "C" __declspec(dllexport) HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER *p) {
    Trace("open");
    if(!p||!p->pAdapterCallbacks||!p->pAdapterFuncs)return E_INVALIDARG;
    UINT abi=0;D3DDDICB_QUERYADAPTERINFO q={&abi,sizeof(abi)};
    HRESULT hr=p->pAdapterCallbacks->pfnQueryAdapterInfoCb(p->hRTAdapter.handle,&q);
    Trace("abi",abi,hr);
    if(FAILED(hr))return hr;
    if(abi!=0x69800001)return DXGI_ERROR_UNSUPPORTED;
    p->hAdapter.pDrvPrivate=new(std::nothrow) HvxAdapter{};
    if(!p->hAdapter.pDrvPrivate)return E_OUTOFMEMORY;
    ((HvxAdapter*)p->hAdapter.pDrvPrivate)->rt=p->hRTAdapter.handle;*p->pAdapterFuncs={DeviceSize,Create,Close,Versions,Caps,Optional,Fill,Destroy};
    return S_OK;
}
