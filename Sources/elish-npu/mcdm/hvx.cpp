// Compute-only miniport for the HVX function of ACPI\QCOM2560.
// WDDM 2.6 physical model, one engine. The parent owns the firmware and DMA.
#define DXGKDDI_INTERFACE_VERSION 0xB004
#include <ntifs.h>
extern "C" {
#include <dispmprt.h>
}
#include "../elish_ml.h"
#define TAG 'xvHE'
#include "buffers.h"
#include "../npu.h"
constexpr ULONG bytes=HvxLimit;
struct Context;
struct Transfer { Context *context; HvxDma *dma; UINT op, serial, length, valid; };
struct Job { Transfer work; UINT fence; };
struct Adapter {
    DXGKRNL_INTERFACE dx; void *arena; PDEVICE_OBJECT pdo;
    KSPIN_LOCK lock; KEVENT wake, idle; HANDLE thread;
    bool stop, reset, preempt; UINT preemptId, last, submitted, head, pending;
    volatile LONG64 liveBytes;
    Job ring[128];
};
static void RunEngine(void *);
struct Device { Adapter *adapter; };
static NTSTATUS AddDevice(PDEVICE_OBJECT pdo,void **out) {
    *out=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(Adapter),TAG);
    if(!*out)return STATUS_NO_MEMORY;
    ((Adapter*)*out)->pdo=pdo;return STATUS_SUCCESS;
}
static NTSTATUS StartDevice(void *h,DXGK_START_INFO *,DXGKRNL_INTERFACE *dx,ULONG *sources,ULONG *children) {
    Adapter *a=(Adapter*)h;
    *sources=*children=0; a->dx=*dx;
    PHYSICAL_ADDRESS lo={},high={};high.QuadPart=-1;
    a->arena=MmAllocateContiguousMemorySpecifyCache(bytes,lo,high,lo,MmCached);
    if(!a->arena)return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(a->arena,bytes);
    KeInitializeSpinLock(&a->lock);
    KeInitializeEvent(&a->wake,SynchronizationEvent,FALSE);
    KeInitializeEvent(&a->idle,NotificationEvent,TRUE);
    a->stop=a->reset=a->preempt=false;a->head=a->pending=a->last=a->submitted=0;
    OBJECT_ATTRIBUTES oa;InitializeObjectAttributes(&oa,nullptr,OBJ_KERNEL_HANDLE,nullptr,nullptr);
    NTSTATUS status=PsCreateSystemThread(&a->thread,SYNCHRONIZE,&oa,nullptr,nullptr,RunEngine,a);
    if(!NT_SUCCESS(status)){MmFreeContiguousMemory(a->arena);a->arena=nullptr;return status;}
    return STATUS_SUCCESS;
}
static NTSTATUS StopDevice(void *h) {
    auto a=(Adapter*)h;
    if(a->thread){
        KIRQL irql;KeAcquireSpinLock(&a->lock,&irql);a->stop=true;KeReleaseSpinLock(&a->lock,irql);
        KeSetEvent(&a->wake,0,FALSE);ZwWaitForSingleObject(a->thread,FALSE,nullptr);
        ZwClose(a->thread);a->thread=nullptr;
    }
    if(a->arena){MmFreeContiguousMemory(a->arena);a->arena=nullptr;}
    return STATUS_SUCCESS;
}
static NTSTATUS RemoveDevice(void *h){StopDevice(h);ExFreePoolWithTag(h,TAG);return STATUS_SUCCESS;}
// Read the child PDO directly. The parent never powers up or takes its
// firmware lock for this private kernel request. Expire stale samples.
static NTSTATUS NodePerf(Adapter *a,DXGK_NODE_PERFDATA *out){
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL)return STATUS_NOT_SUPPORTED;
    KEVENT event;KeInitializeEvent(&event,NotificationEvent,FALSE);
    IO_STATUS_BLOCK ios={};NPU_STATS stats={};
    PIRP irp=IoBuildDeviceIoControlRequest(NPU_IOCTL_STATS,a->pdo,nullptr,0,&stats,sizeof(stats),FALSE,&event,&ios);
    if(!irp)return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS s=IoCallDriver(a->pdo,irp);
    if(s==STATUS_PENDING){KeWaitForSingleObject(&event,Executive,KernelMode,FALSE,nullptr);s=ios.Status;}
    if(!NT_SUCCESS(s)||ios.Information!=sizeof(stats)||stats.Version!=1){*out={};return STATUS_SUCCESS;}
    *out={};
    if(stats.LastBusyUs && stats.LastCycles && stats.TimestampUs-stats.LastEndUs<1000000 &&
       stats.LastCycles<=~0ull/1000000ull)
        out->Frequency=stats.LastCycles*1000000ull/stats.LastBusyUs;
    return STATUS_SUCCESS;
}
static NTSTATUS QueryAdapterInfo(HANDLE h,const DXGKARG_QUERYADAPTERINFO *q) {
    auto a=(Adapter*)h;
    void *out=q->pOutputData;UINT size=q->OutputDataSize;
    if(!out)return STATUS_INVALID_PARAMETER;
    switch(q->Type){
    case DXGKQAITYPE_NODEPERFDATA:
        if(size<sizeof(DXGK_NODE_PERFDATA))return STATUS_BUFFER_TOO_SMALL;
        return NodePerf(a,(DXGK_NODE_PERFDATA*)out);
    case DXGKQAITYPE_DRIVERCAPS:{
        auto p=(DXGK_DRIVERCAPS*)out;
        if(size<sizeof(*p))return STATUS_BUFFER_TOO_SMALL;
        RtlZeroMemory(p,sizeof(*p));
        p->WDDMVersion=DXGKDDI_WDDMv2_6;
        p->MiscCaps.ComputeOnly=1;
        p->HighestAcceptableAddress.QuadPart=-1;
        p->GpuEngineTopology.NbAsymetricProcessingNodes=1;
        p->SchedulingCaps.MultiEngineAware=1;
        p->SchedulingCaps.CancelCommandAware=1;
        p->SchedulingCaps.PreemptionAware=1;
        p->PreemptionCaps.ComputePreemptionGranularity=D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
        p->PreemptionCaps.GraphicsPreemptionGranularity=D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
        p->SupportNonVGA=TRUE;
        p->SupportPerEngineTDR=TRUE;
        return STATUS_SUCCESS;}
    case DXGKQAITYPE_QUERYSEGMENT4:{
        auto p=(DXGK_QUERYSEGMENTOUT4*)out;
        if(size<sizeof(*p))return STATUS_BUFFER_TOO_SMALL;
        if(!p->pSegmentDescriptor){p->NbSegment=1;return STATUS_SUCCESS;}
        if(!a->arena || p->NbSegment<1 || p->SegmentDescriptorStride<sizeof(DXGK_SEGMENTDESCRIPTOR4))return STATUS_INVALID_PARAMETER;
        p->PagingBufferSize=PAGE_SIZE;p->PagingBufferSegmentId=0;p->PagingBufferPrivateDataSize=64;
        auto s=(DXGK_SEGMENTDESCRIPTOR4*)p->pSegmentDescriptor;
        RtlZeroMemory(s,sizeof(*s));s->Flags.CpuVisible=1;s->Flags.CacheCoherent=1;
        s->CpuTranslatedAddress=MmGetPhysicalAddress(a->arena);s->Size=bytes;
        return STATUS_SUCCESS;}
    case DXGKQAITYPE_UMDRIVERPRIVATE:
        if(size==sizeof(HvxMemory)){
            *(HvxMemory*)out={0x69800001,V_LIMIT-1,(UINT64)InterlockedCompareExchange64(&a->liveBytes,0,0)};
            return STATUS_SUCCESS;
        }
        if(size!=sizeof(UINT))return STATUS_NOT_SUPPORTED;
        *(UINT*)out=0x69800001;return STATUS_SUCCESS;
    case DXGKQAITYPE_HISTORYBUFFERPRECISION:
        for(UINT i=0;i<size/sizeof(DXGKARG_HISTORYBUFFERPRECISION);i++)((DXGKARG_HISTORYBUFFERPRECISION*)out)[i].PrecisionBits=64;
        return STATUS_SUCCESS;
    case DXGKQAITYPE_NUMPOWERCOMPONENTS:
        if(size!=sizeof(UINT))return STATUS_BUFFER_TOO_SMALL;
        *(UINT*)out=0;return STATUS_SUCCESS;
    default:return STATUS_NOT_SUPPORTED;
    }
}
static NTSTATUS GetNodeMetadata(HANDLE,UINT node,DXGKARG_GETNODEMETADATA *m){
    if(node)return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(m,sizeof(*m));m->EngineType=DXGK_ENGINE_TYPE_OTHER;
    static const WCHAR name[]=L"Hexagon HVX";
    RtlCopyMemory(m->FriendlyName,name,sizeof(name));return STATUS_SUCCESS;
}
static NTSTATUS CreateDevice(HANDLE h,DXGKARG_CREATEDEVICE *p){
    auto d=(Device*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(Device),TAG);
    if(!d)return STATUS_NO_MEMORY;
    d->adapter=(Adapter*)h;p->hDevice=d;return STATUS_SUCCESS;
}
static NTSTATUS DestroyDevice(HANDLE d){ExFreePoolWithTag(d,TAG);return STATUS_SUCCESS;}
static NTSTATUS DispatchIoRequest(void*,ULONG,PVIDEO_REQUEST_PACKET){return STATUS_NOT_SUPPORTED;}
static BOOLEAN InterruptRoutine(void*,ULONG){return FALSE;}
static VOID DpcRoutine(void *h){auto a=(Adapter*)h;a->dx.DxgkCbNotifyDpc(a->dx.DeviceHandle);}
static NTSTATUS QueryChildRelations(void*,PDXGK_CHILD_DESCRIPTOR,ULONG){return STATUS_SUCCESS;}
static NTSTATUS QueryChildStatus(void*,PDXGK_CHILD_STATUS,BOOLEAN){return STATUS_NOT_SUPPORTED;}
static NTSTATUS QueryDeviceDescriptor(void*,ULONG,PDXGK_DEVICE_DESCRIPTOR){return STATUS_NOT_SUPPORTED;}
static NTSTATUS SetPowerState(void*,ULONG,DEVICE_POWER_STATE,POWER_ACTION){return STATUS_SUCCESS;}
static NTSTATUS NotifyAcpiEvent(void*,DXGK_EVENT_TYPE,ULONG,void*,ULONG *flags){*flags=0;return STATUS_SUCCESS;}
static VOID ResetDevice(void*){}
static VOID Unload(){}
static NTSTATUS QueryInterface(void*,PQUERY_INTERFACE){return STATUS_NOT_SUPPORTED;}
static VOID ControlEtwLogging(BOOLEAN,ULONG,UCHAR){}
static NTSTATUS SetPowerComponentFState(void*,UINT,UINT){return STATUS_NOT_SUPPORTED;}
static NTSTATUS PowerRuntimeControlRequest(void*,LPCGUID,void*,SIZE_T,void*,SIZE_T,PSIZE_T){return STATUS_NOT_SUPPORTED;}
static NTSTATUS QueryDependentEngineGroup(HANDLE,DXGKARG_QUERYDEPENDENTENGINEGROUP *p){p->DependentNodeOrdinalMask=1;return STATUS_SUCCESS;}
static NTSTATUS QueryEngineStatus(HANDLE,DXGKARG_QUERYENGINESTATUS *p){p->EngineStatus.Value=1;return STATUS_SUCCESS;}
static NTSTATUS CalibrateGpuClock(HANDLE,UINT,UINT,DXGKARG_CALIBRATEGPUCLOCK*){return STATUS_NOT_SUPPORTED;}
static NTSTATUS FormatHistoryBuffer(HANDLE,DXGKARG_FORMATHISTORYBUFFER*){return STATUS_NOT_SUPPORTED;}
static VOID SetStablePowerState(HANDLE,const DXGKARG_SETSTABLEPOWERSTATE*){}
static NTSTATUS SetVirtualMachineData(HANDLE,const DXGKARG_SETVIRTUALMACHINEDATA*){return STATUS_NOT_SUPPORTED;}
static NTSTATUS CollectDbgInfo(HANDLE,const DXGKARG_COLLECTDBGINFO*){return STATUS_NOT_SUPPORTED;}
static NTSTATUS GetStandardAllocationDriverData(HANDLE,DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA*){return STATUS_NOT_SUPPORTED;}
#include "vidmm.h"
#include "engine.h"
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT drv,PUNICODE_STRING path){
    DRIVER_INITIALIZATION_DATA d={};d.Version=DXGKDDI_INTERFACE_VERSION;
    d.DxgkDdiAddDevice=AddDevice;
    d.DxgkDdiStartDevice=StartDevice;
    d.DxgkDdiStopDevice=StopDevice;
    d.DxgkDdiRemoveDevice=RemoveDevice;
    d.DxgkDdiQueryAdapterInfo=QueryAdapterInfo;
    d.DxgkDdiGetNodeMetadata=GetNodeMetadata;
    d.DxgkDdiCreateDevice=CreateDevice;
    d.DxgkDdiDestroyDevice=DestroyDevice;
    d.DxgkDdiCreateContext=CreateContext;
    d.DxgkDdiDestroyContext=DestroyContext;
    d.DxgkDdiDispatchIoRequest=DispatchIoRequest;
    d.DxgkDdiInterruptRoutine=InterruptRoutine;
    d.DxgkDdiDpcRoutine=DpcRoutine;
    d.DxgkDdiQueryChildRelations=QueryChildRelations;
    d.DxgkDdiQueryChildStatus=QueryChildStatus;
    d.DxgkDdiQueryDeviceDescriptor=QueryDeviceDescriptor;
    d.DxgkDdiSetPowerState=SetPowerState;
    d.DxgkDdiNotifyAcpiEvent=NotifyAcpiEvent;
    d.DxgkDdiResetDevice=ResetDevice;
    d.DxgkDdiUnload=Unload;
    d.DxgkDdiQueryInterface=QueryInterface;
    d.DxgkDdiControlEtwLogging=ControlEtwLogging;
    d.DxgkDdiSetPowerComponentFState=SetPowerComponentFState;
    d.DxgkDdiPowerRuntimeControlRequest=PowerRuntimeControlRequest;
    d.DxgkDdiQueryDependentEngineGroup=QueryDependentEngineGroup;
    d.DxgkDdiQueryEngineStatus=QueryEngineStatus;
    d.DxgkDdiResetEngine=ResetEngine;
    d.DxgkDdiResetFromTimeout=ResetFromTimeout;
    d.DxgkDdiRestartFromTimeout=RestartFromTimeout;
    d.DxgkDdiCalibrateGpuClock=CalibrateGpuClock;
    d.DxgkDdiFormatHistoryBuffer=FormatHistoryBuffer;
    d.DxgkDdiSetStablePowerState=SetStablePowerState;
    d.DxgkDdiSetVirtualMachineData=SetVirtualMachineData;
    d.DxgkDdiCollectDbgInfo=CollectDbgInfo;
    d.DxgkDdiGetStandardAllocationDriverData=GetStandardAllocationDriverData;
    d.DxgkDdiDescribeAllocation=DescribeAllocation;
    d.DxgkDdiOpenAllocation=OpenAllocation;
    d.DxgkDdiCloseAllocation=CloseAllocation;
    d.DxgkDdiCreateAllocation=CreateAllocation;
    d.DxgkDdiDestroyAllocation=DestroyAllocation;
    d.DxgkDdiBuildPagingBuffer=BuildPagingBuffer;
    d.DxgkDdiPatch=Patch;
    d.DxgkDdiRender=Render;
    d.DxgkDdiSubmitCommand=SubmitCommand;
    d.DxgkDdiPreemptCommand=PreemptCommand;
    d.DxgkDdiCancelCommand=CancelCommand;

    d.DxgkDdiEscape=Escape;return DxgkInitialize(drv,path,&d);
}

