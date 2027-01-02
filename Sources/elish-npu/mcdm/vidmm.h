#pragma once
// Physical-model VidMm allocations. The segment and RPC buffers are distinct.
static NTSTATUS CreateAllocation(HANDLE adapter,DXGKARG_CREATEALLOCATION *p){
    if(p->NumAllocations!=1 || !p->pAllocationInfo)return STATUS_INVALID_PARAMETER;
    auto &a=*p->pAllocationInfo;
    if(!a.pPrivateDriverData || a.PrivateDriverDataSize!=sizeof(HvxAlloc))return STATUS_INVALID_PARAMETER;
    HvxAlloc data;RtlCopyMemory(&data,a.pPrivateDriverData,sizeof data);
    if(data.magic!=HvxAllocTag || !data.bytes || data.bytes>HvxLimit || (data.bytes&65535))return STATUS_INVALID_PARAMETER;
    auto h=(HvxAlloc*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(data),TAG);
    if(!h)return STATUS_NO_MEMORY;
    if(p->Flags.Resource && !p->hResource){
        p->hResource=ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(ULONG),TAG);
        if(!p->hResource){ExFreePoolWithTag(h,TAG);return STATUS_NO_MEMORY;}
    }
    InterlockedAdd64(&((Adapter*)adapter)->liveBytes,data.bytes);
    *h=data;a.hAllocation=h;a.Size=data.bytes;a.Alignment=4096;
    a.AllocationPriority=D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    a.FlagsWddm2.Value=0;a.FlagsWddm2.CpuVisible=1;a.FlagsWddm2.AccessedPhysically=1;
    a.PreferredSegment.Value=0;a.PreferredSegment.SegmentId0=1;
    a.SupportedReadSegmentSet=a.SupportedWriteSegmentSet=1;
    a.EvictionSegmentSet=0;a.HintedBank.Value=0;a.pAllocationUsageHint=nullptr;
    a.MaximumRenamingListLength=a.PhysicalAdapterIndex=0;a.PitchAlignedSize=0;
    return STATUS_SUCCESS;
}
static NTSTATUS DestroyAllocation(HANDLE adapter,const DXGKARG_DESTROYALLOCATION *p){
    for(UINT i=0;i<p->NumAllocations;i++){
        auto h=(HvxAlloc*)p->pAllocationList[i];
        InterlockedAdd64(&((Adapter*)adapter)->liveBytes,-(LONG64)h->bytes);
        ExFreePoolWithTag(h,TAG);
    }
    if(p->Flags.DestroyResource && p->hResource)ExFreePoolWithTag(p->hResource,TAG);
    return STATUS_SUCCESS;
}
static NTSTATUS DescribeAllocation(HANDLE,DXGKARG_DESCRIBEALLOCATION *p){
    auto a=(HvxAlloc*)p->hAllocation;if(!a)return STATUS_INVALID_PARAMETER;
    p->Width=a->bytes;p->Height=1;p->Format=D3DDDIFMT_UNKNOWN;p->MultisampleMethod={};
    p->RefreshRate={};p->PrivateDriverFormatAttribute=0;return STATUS_SUCCESS;
}
static NTSTATUS OpenAllocation(HANDLE device,const DXGKARG_OPENALLOCATION *p){
    auto &dx=((Device*)device)->adapter->dx;
    for(UINT i=0;i<p->NumAllocations;i++){
        auto &entry=p->pOpenAllocation[i];
        DXGKARGCB_GETHANDLEDATA get={};get.hObject=entry.hAllocation;get.Type=DXGK_HANDLE_ALLOCATION;
        DXGKARGCB_RELEASEHANDLEDATA release={};release.Type=get.Type;
        auto allocation=(HvxAlloc*)dx.DxgkCbAcquireHandleData(&get,&release.ReleaseHandle);
        if(!allocation)return STATUS_INVALID_HANDLE;
        // Only the kernel-validated extent is needed at patch time.
        entry.hDeviceSpecificAllocation=(HANDLE)(ULONG_PTR)allocation->bytes;
        dx.DxgkCbReleaseHandleData(release);
    }
    return STATUS_SUCCESS;
}
static NTSTATUS CloseAllocation(HANDLE,const DXGKARG_CLOSEALLOCATION*){return STATUS_SUCCESS;}
static BYTE *Segment(Adapter *a,LARGE_INTEGER pos,SIZE_T size){
    if(!a->arena || pos.QuadPart<0 || (UINT64)pos.QuadPart>bytes || size>bytes-(UINT64)pos.QuadPart)return nullptr;
    return (BYTE*)a->arena+pos.QuadPart;
}
static NTSTATUS BuildPagingBuffer(HANDLE h,DXGKARG_BUILDPAGINGBUFFER *p){
    auto a=(Adapter*)h;
    switch(p->Operation){
    case DXGK_OPERATION_DISCARD_CONTENT:return STATUS_SUCCESS;
    case DXGK_OPERATION_FILL:{
        auto &f=p->Fill;
        if(f.Destination.SegmentId!=1 || (f.FillSize&3))return STATUS_INVALID_PARAMETER;
        auto dst=Segment(a,f.Destination.SegmentAddress,f.FillSize);
        if(!dst)return STATUS_INVALID_PARAMETER;
        for(SIZE_T i=0;i<f.FillSize;i+=4)RtlCopyMemory(dst+i,&f.FillPattern,4);return STATUS_SUCCESS;}
    case DXGK_OPERATION_TRANSFER:{
        auto &t=p->Transfer;
        if(t.Source.SegmentId>1 || t.Destination.SegmentId>1 || !t.TransferSize || t.TransferSize>bytes || t.MdlOffset)return STATUS_NOT_SUPPORTED;
        auto address=[&](auto &end)->BYTE*{
            if(end.SegmentId)return Segment(a,end.SegmentAddress,t.TransferSize);
            if(!end.pMdl || t.TransferSize>MmGetMdlByteCount(end.pMdl))return nullptr;
            return (BYTE*)MmGetSystemAddressForMdlSafe(end.pMdl,NormalPagePriority|MdlMappingNoExecute);
        };
        auto src=address(t.Source),dst=address(t.Destination);
        if(!src || !dst)return STATUS_INSUFFICIENT_RESOURCES;
        RtlMoveMemory(dst,src,t.TransferSize);return STATUS_SUCCESS;}
    default:return STATUS_NOT_SUPPORTED;
    }
}
