#pragma once
// dxgkrnl copies the input into kernel-owned DMA memory. Each physical
// context has one private reply slot. No host VA or PFN is accepted.
struct Context { Adapter *owner; KSPIN_LOCK lock; HvxReply reply; };
static NTSTATUS CreateContext(HANDLE h,DXGKARG_CREATECONTEXT *p){
    if(p->NodeOrdinal || p->Flags.VirtualAddressing)return STATUS_NOT_SUPPORTED;
    auto c=(Context*)ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(Context),TAG);
    if(!c)return STATUS_NO_MEMORY;
    KeInitializeSpinLock(&c->lock);c->owner=((Device*)h)->adapter;p->hContext=c;
    auto &i=p->ContextInfo;i.DmaBufferSize=65536;i.DmaBufferPrivateDataSize=64;
    i.DmaBufferSegmentSet=0;i.AllocationListSize=8;i.PatchLocationListSize=8;
    return STATUS_SUCCESS;
}
static NTSTATUS DestroyContext(HANDLE h){ExFreePoolWithTag(h,TAG);return STATUS_SUCCESS;}
static NTSTATUS Escape(HANDLE h,const DXGKARG_ESCAPE *p){
    if(!p->hContext || !p->pPrivateDriverData || p->PrivateDriverDataSize!=sizeof(HvxReply))return STATUS_INVALID_PARAMETER;
    auto c=(Context*)p->hContext;auto out=(HvxReply*)p->pPrivateDriverData;
    if(c->owner!=h || out->tag!=HvxAllocTag || !out->serial)return STATUS_INVALID_PARAMETER;
    KIRQL irql;KeAcquireSpinLock(&c->lock,&irql);
    if(c->reply.serial==out->serial)RtlCopyMemory(out,&c->reply,FIELD_OFFSET(HvxReply,data)+c->reply.length);
    else out->length=0;
    KeReleaseSpinLock(&c->lock,irql);return STATUS_SUCCESS;
}
static NTSTATUS Render(HANDLE h,DXGKARG_RENDER *p){
    const UINT header=FIELD_OFFSET(HvxDma,data);
    if(p->CommandLength<=header || p->CommandLength>sizeof(HvxDma) || p->DmaSize<p->CommandLength || p->MultipassOffset ||
       !p->pCommand || !p->pDmaBuffer || !p->pDmaBufferPrivateData || p->DmaBufferPrivateDataSize<sizeof(Transfer) ||
       p->AllocationListSize || p->PatchLocationListInSize)return STATUS_INVALID_PARAMETER;
    auto packet=(HvxDma*)p->pDmaBuffer;
    __try {RtlCopyMemory(packet,p->pCommand,p->CommandLength);}
    __except(EXCEPTION_EXECUTE_HANDLER){return STATUS_INVALID_PARAMETER;}
    UINT len=p->CommandLength-header;
    if(!packet->serial || packet->tag!=HvxAllocTag ||
       !((packet->op==HvxCopy && len<=sizeof(HvxReply::data)) ||
         (packet->op==HvxVector && len==sizeof(ELISH_VECTOR_INPUT) && ElishValidVector(&((const ELISH_VECTOR_INPUT*)packet->data)->config)) ||
         (packet->op==HvxReduce && len==sizeof(ELISH_REDUCE_INPUT)) || (packet->op==HvxMatMul && len==sizeof(ELISH_ML_INPUT))))return STATUS_INVALID_PARAMETER;
    *(Transfer*)p->pDmaBufferPrivateData={(Context*)h,packet,packet->op,packet->serial,len,HvxAllocTag};
    p->pDmaBuffer=(BYTE*)p->pDmaBuffer+p->CommandLength;
    return STATUS_SUCCESS;
}
static NTSTATUS Patch(HANDLE,const DXGKARG_PATCH *p){
    if(p->Flags.Paging)return STATUS_SUCCESS;
    return p->AllocationListSize || p->PatchLocationListSubmissionLength ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
}
static NTSTATUS Dispatch(Adapter *a,const Transfer &t){
    if(!t.op)return STATUS_SUCCESS;
    auto c=t.context;auto src=t.dma->data;
    NTSTATUS status=STATUS_SUCCESS;
    UINT size=t.length;
    if(t.op==HvxMatMul || t.op==HvxReduce || t.op==HvxVector){
        const bool reduce=t.op==HvxReduce;
        size=t.op==HvxVector?sizeof(ELISH_VECTOR_OUTPUT):reduce?sizeof(ELISH_REDUCE_OUTPUT):sizeof(ELISH_ML_OUTPUT);
        UNICODE_STRING name=RTL_CONSTANT_STRING(L"\\Device\\cdsprpc");
        OBJECT_ATTRIBUTES oa;IO_STATUS_BLOCK io={};HANDLE file;
        InitializeObjectAttributes(&oa,&name,OBJ_KERNEL_HANDLE|OBJ_CASE_INSENSITIVE,nullptr,nullptr);
        status=ZwCreateFile(&file,GENERIC_READ|GENERIC_WRITE|SYNCHRONIZE,&oa,&io,nullptr,0,
            FILE_SHARE_READ|FILE_SHARE_WRITE,FILE_OPEN,FILE_SYNCHRONOUS_IO_NONALERT,nullptr,0);
        if(NT_SUCCESS(status)){
            status=ZwDeviceIoControlFile(file,nullptr,nullptr,nullptr,&io,t.op==HvxVector?ELISH_VECTOR:reduce?ELISH_REDUCE:ELISH_MATMUL,src,t.length,src,size);
            ZwClose(file);
            if(NT_SUCCESS(status) && io.Information!=size)status=STATUS_IO_DEVICE_ERROR;
        }

    }
    KIRQL irql;KeAcquireSpinLock(&c->lock,&irql);
    c->reply.tag=HvxAllocTag;c->reply.serial=t.serial;c->reply.status=status;c->reply.length=size;
    if(NT_SUCCESS(status))RtlCopyMemory(c->reply.data,src,size);
    else RtlZeroMemory(c->reply.data,size);
    KeReleaseSpinLock(&c->lock,irql);
    return status;
}
struct Completion { Adapter *adapter; DXGKARGCB_NOTIFY_INTERRUPT_DATA interrupt; };
static BOOLEAN Notify(PVOID context){
    auto c=(Completion*)context;auto &dx=c->adapter->dx;
    dx.DxgkCbNotifyInterrupt(dx.DeviceHandle,&c->interrupt);
    dx.DxgkCbQueueDpc(dx.DeviceHandle);return TRUE;
}
static void RunEngine(void *context){
    auto a=(Adapter*)context;
    for(;;){
        KeWaitForSingleObject(&a->wake,Executive,KernelMode,FALSE,nullptr);
        for(;;){
            KIRQL irql;KeAcquireSpinLock(&a->lock,&irql);
            if(a->stop){KeReleaseSpinLock(&a->lock,irql);PsTerminateSystemThread(STATUS_SUCCESS);return;}
            if(a->reset || (!a->preempt && !a->pending)){
                KeSetEvent(&a->idle,0,FALSE);KeReleaseSpinLock(&a->lock,irql);break;
            }
            Completion c={a};auto &result=c.interrupt;
            if(a->preempt){
                a->preempt=false;result.InterruptType=DXGK_INTERRUPT_DMA_PREEMPTED;
                result.DmaPreempted.PreemptionFenceId=a->preemptId;
                result.DmaPreempted.LastCompletedFenceId=a->last;
                KeReleaseSpinLock(&a->lock,irql);
            }else{
                Job job=a->ring[a->head];a->head=(a->head+1)%RTL_NUMBER_OF(a->ring);--a->pending;
                KeReleaseSpinLock(&a->lock,irql);
                NTSTATUS s=Dispatch(a,job.work);KeMemoryBarrier();
                KeAcquireSpinLock(&a->lock,&irql);
                if(a->reset || a->stop){KeReleaseSpinLock(&a->lock,irql);continue;}
                if(NT_SUCCESS(s)){
                    result.InterruptType=DXGK_INTERRUPT_DMA_COMPLETED;
                    result.DmaCompleted.SubmissionFenceId=a->last=job.fence;
                }else{
                    result.InterruptType=DXGK_INTERRUPT_DMA_FAULTED;
                    result.DmaFaulted.FaultedFenceId=job.fence;result.DmaFaulted.Status=s;
                }
                KeReleaseSpinLock(&a->lock,irql);
            }
            BOOLEAN fired=FALSE;
            NTSTATUS status=a->dx.DxgkCbSynchronizeExecution(a->dx.DeviceHandle,Notify,&c,0,&fired);
            if(!NT_SUCCESS(status) || !fired){
                KeAcquireSpinLock(&a->lock,&irql);a->reset=true;KeReleaseSpinLock(&a->lock,irql);
            }
        }
    }
}
static NTSTATUS SubmitCommand(HANDLE h,const DXGKARG_SUBMITCOMMAND *p){
    auto a=(Adapter*)h;Job j={};j.fence=p->SubmissionFenceId;
    if(!p->Flags.Paging && !p->Flags.ContextSwitch && !p->Flags.NullRendering){
        if(!p->pDmaBufferPrivateData || p->DmaBufferPrivateDataSize<sizeof(Transfer) ||
           p->DmaBufferSubmissionStartOffset || p->DmaBufferSubmissionEndOffset>sizeof(HvxDma))return STATUS_INVALID_PARAMETER;
        j.work=*(Transfer*)p->pDmaBufferPrivateData;
        if(j.work.valid!=HvxAllocTag || j.work.context!=p->hContext || !j.work.dma || j.work.length+FIELD_OFFSET(HvxDma,data)!=p->DmaBufferSubmissionEndOffset)return STATUS_INVALID_PARAMETER;
    }
    KIRQL irql;KeAcquireSpinLock(&a->lock,&irql);
    NTSTATUS s=STATUS_SUCCESS;
    if(a->stop || a->reset)s=STATUS_DEVICE_NOT_READY;
    else if(a->pending==RTL_NUMBER_OF(a->ring))s=STATUS_INSUFFICIENT_RESOURCES;
    else{
        a->ring[(a->head+a->pending)%RTL_NUMBER_OF(a->ring)]=j;++a->pending;
        a->submitted=j.fence;KeClearEvent(&a->idle);KeSetEvent(&a->wake,0,FALSE);
    }
    KeReleaseSpinLock(&a->lock,irql);return s;
}
static NTSTATUS PreemptCommand(HANDLE h,const DXGKARG_PREEMPTCOMMAND *p){
    auto a=(Adapter*)h;KIRQL irql;KeAcquireSpinLock(&a->lock,&irql);
    // VidSch resubmits the discarded tail after the current packet retires.
    a->pending=0;a->preempt=true;a->preemptId=p->PreemptionFenceId;
    KeClearEvent(&a->idle);KeSetEvent(&a->wake,0,FALSE);KeReleaseSpinLock(&a->lock,irql);return STATUS_SUCCESS;
}
static NTSTATUS CancelCommand(HANDLE,const DXGKARG_CANCELCOMMAND*){return STATUS_SUCCESS;}
static NTSTATUS Drain(Adapter *a,UINT *last){
    KIRQL irql;KeAcquireSpinLock(&a->lock,&irql);
    a->reset=true;a->pending=0;a->preempt=false;if(last)*last=a->submitted;
    KeReleaseSpinLock(&a->lock,irql);
    KeWaitForSingleObject(&a->idle,Executive,KernelMode,FALSE,nullptr);return STATUS_SUCCESS;
}
static NTSTATUS ResetFromTimeout(HANDLE h){return Drain((Adapter*)h,nullptr);}
static NTSTATUS RestartFromTimeout(HANDLE h){
    auto a=(Adapter*)h;KIRQL irql;KeAcquireSpinLock(&a->lock,&irql);
    a->reset=false;KeReleaseSpinLock(&a->lock,irql);return STATUS_SUCCESS;
}
static NTSTATUS ResetEngine(HANDLE h,DXGKARG_RESETENGINE *p){
    Drain((Adapter*)h,&p->LastAbortedFenceId);return RestartFromTimeout(h);
}
