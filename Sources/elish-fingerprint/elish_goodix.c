/* SPDX-License-Identifier: Apache-2.0 */
/* Native gfenu message framing; protocol layout references are in TRANSPORT.md. */
#include "elish_goodix.h"

#define TAG 'gFpE'
static VOID Put32(PUCHAR p, ULONG value) {RtlCopyMemory(p,&value,4);}
static ULONG Get32(const UCHAR *p) {ULONG value;RtlCopyMemory(&value,p,4);return value;}
static NTSTATUS Enter(ELISH_GOODIX *c)
{
    if (!c || !c->Transport.Opened || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    return KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);
}
static NTSTATUS InvokeClass(ELISH_GOODIX *c, ULONG operationClass, ULONG command, PVOID payload, ULONG bytes)
{
    UCHAR request[128]={0},response[64];
    LARGE_INTEGER system,local;ULONGLONG milliseconds;NTSTATUS status;
    Put32(request+8,++c->Token);Put32(request+12,operationClass);
    KeQuerySystemTimePrecise(&system);ExSystemTimeToLocalTime(&system,&local);
    milliseconds=((ULONGLONG)local.QuadPart/10000ull)%86400000ull;
    RtlCopyMemory(request+16,&milliseconds,8);
    Put32(request+32,command);Put32(request+36,bytes);
    c->LastStatus=MAXULONG;
    /* V816 gf_ca_invoke_command patches the 32-bit DMA address at byte 0.
     * Byte 4 is reserved, unlike fpc_tac_transfer's pointer at byte 4. */
    status=ElishQseeComSend(&c->Transport,request,sizeof request,response,sizeof response,payload,bytes,0,4);
    if (!NT_SUCCESS(status)) return status;
    c->LastStatus=goodix_qsee_parse_response_status(response);
    RtlSecureZeroMemory(response,sizeof response);
    return c->LastStatus?STATUS_DEVICE_PROTOCOL_ERROR:STATUS_SUCCESS;
}
static NTSTATUS Invoke(ELISH_GOODIX *c, ULONG command, PVOID payload, ULONG bytes)
{
    return InvokeClass(c,1,command,payload,bytes);
}

NTSTATUS ElishGoodixOpen(ELISH_GOODIX *c, PCUNICODE_STRING directory)
{
    NTSTATUS status;
    if (!c || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(c,sizeof *c);KeInitializeMutex(&c->Lock,0);
    status=ElishQseeComOpen(&c->Transport);
    if (!NT_SUCCESS(status)) return status;
    status=ElishQseeComLoad(&c->Transport,"gfenu",directory);
    if (NT_SUCCESS(status)) {
        c->IrqPayload=ExAllocatePool2(POOL_FLAG_NON_PAGED,GOODIX_QSEE_IRQ_SIZE,TAG);
        if (!c->IrqPayload) status=STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!NT_SUCCESS(status)) (VOID)ElishGoodixClose(c);
    return status;
}

NTSTATUS ElishGoodixBindAuthorization(ELISH_GOODIX *c,const UCHAR authorization[ELISH_GOODIX_AUTHORIZATION_BYTES])
{
    UCHAR payload[ELISH_GOODIX_AUTHORIZATION_BYTES];NTSTATUS status;
    if(!authorization||Get32(authorization))return STATUS_ACCESS_DENIED;
    status=Enter(c);if(!NT_SUCCESS(status))return status;
    if(c->AuthorizationBound||c->Initialized||c->Enrolling||c->Authenticating){status=STATUS_INVALID_DEVICE_STATE;goto done;}
    /* V816 libgf_ca.so gf_ca_open_session 0x21f4-0x2234: forward the
     * complete native 256-byte response, class 2 / command 109, before 1000.
     * Its sensitive body is opaque to this driver and is never decoded. */
    RtlCopyMemory(payload,authorization,sizeof(payload));
    status=InvokeClass(c,2,109,payload,sizeof(payload));
    if(NT_SUCCESS(status))c->AuthorizationBound=TRUE;
done:
    RtlSecureZeroMemory(payload,sizeof(payload));KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixQueryInformation(ELISH_GOODIX *c, UCHAR information[ELISH_GOODIX_INFORMATION_BYTES])
{
    NTSTATUS status;
    if (!information) return STATUS_INVALID_PARAMETER;
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    RtlZeroMemory(information,ELISH_GOODIX_INFORMATION_BYTES);
    status=Invoke(c,1089,information,ELISH_GOODIX_INFORMATION_BYTES);
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixInitialize(ELISH_GOODIX *c, UCHAR information[ELISH_GOODIX_INFORMATION_BYTES])
{
    static const struct {ULONG Command,Bytes;} sequence[]={{1000,520},{1001,348},{1005,104},{1089,ELISH_GOODIX_INFORMATION_BYTES}};
    NTSTATUS status;
    if (!information) return STATUS_INVALID_PARAMETER;
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->AuthorizationBound || c->Initialized || c->Enrolling || c->Authenticating) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    for (ULONG i=0;i<RTL_NUMBER_OF(sequence);i++) {
        RtlZeroMemory(information,ELISH_GOODIX_INFORMATION_BYTES);
        /* V816 gf_hal_open 0x1a2dc-0x1a2f4: first cold-start attempt.
         * Native retries decrement this field only after a chip reset. */
        if(sequence[i].Command==1000)information[512]=4;
        status=Invoke(c,sequence[i].Command,information,sequence[i].Bytes);
        if (!NT_SUCCESS(status)) break;
    }
    c->Initialized=NT_SUCCESS(status);
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixSetGroup(ELISH_GOODIX *c, ULONG group)
{
    UCHAR payload[104]={0};NTSTATUS status=Enter(c);
    if (!NT_SUCCESS(status)) return status;
    if (!c->Initialized || c->Enrolling || c->Authenticating) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    Put32(payload+100,group);status=Invoke(c,1014,payload,sizeof payload);
    if (NT_SUCCESS(status)) {c->Group=group;c->Challenge=0;}
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixPreEnroll(ELISH_GOODIX *c, PULONGLONG challenge)
{
    UCHAR payload[112]={0};NTSTATUS status;
    if (!challenge) return STATUS_INVALID_PARAMETER;
    *challenge=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Initialized || c->Enrolling || c->Authenticating) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    c->Challenge=0;status=Invoke(c,1006,payload,sizeof payload);
    if (NT_SUCCESS(status)) {
        RtlCopyMemory(&c->Challenge,payload+104,8);
        if (!c->Challenge) status=STATUS_DATA_ERROR;else *challenge=c->Challenge;
    }
done: RtlSecureZeroMemory(payload,sizeof payload);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixBeginEnroll(ELISH_GOODIX *c, const UCHAR hat[GOODIX_QSEE_HAT_SIZE])
{
    UCHAR payload[180];ULONGLONG challenge;NTSTATUS status;
    if (!hat) return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&challenge,hat+1,8);
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Initialized || c->Enrolling || c->Authenticating || !c->Challenge ||
        c->Challenge!=challenge || hat[0]!=0) {status=STATUS_ACCESS_DENIED;goto done;}
    if (!goodix_qsee_build_enroll(payload,sizeof payload,c->Group,hat)) {status=STATUS_INVALID_PARAMETER;goto done;}
    /* gfenu verifies the signed token. A locally matching challenge alone is insufficient. */
    status=Invoke(c,1007,payload,sizeof payload);
    /* Retain a rejected session's challenge until cancel succeeds, so
     * DISCARD/RESET can still clean up the native pre-enrollment state. */
    if (NT_SUCCESS(status)) {c->Challenge=0;c->Enrolling=TRUE;c->PendingFinger=0;c->QueuePending=TRUE;}
done: RtlSecureZeroMemory(payload,sizeof payload);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixAuthenticate(ELISH_GOODIX *c)
{
    UCHAR payload[112]={0};NTSTATUS status=Enter(c);
    if (!NT_SUCCESS(status)) return status;
    if (!c->Initialized || c->Enrolling || c->Authenticating) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    Put32(payload+100,c->Group);status=Invoke(c,1010,payload,sizeof payload);
    if (NT_SUCCESS(status)) {c->Authenticating=TRUE;c->QueuePending=TRUE;}
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixHandleIrq(ELISH_GOODIX *c, struct goodix_qsee_irq_result *event, PBOOLEAN matched)
{
    UCHAR finish[124]={0};ULONG first,second,continuations=0;NTSTATUS status;
    if (!event || !matched) return STATUS_INVALID_PARAMETER;
    *matched=FALSE;RtlZeroMemory(event,sizeof *event);
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Initialized || (!c->Enrolling && !c->Authenticating) || !c->IrqPayload) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    RtlZeroMemory(c->IrqPayload,GOODIX_QSEE_IRQ_SIZE);
    (VOID)goodix_qsee_prepare_irq(c->IrqPayload);
    status=Invoke(c,1016,c->IrqPayload,GOODIX_QSEE_IRQ_SIZE);
    /* V816 hal_milan_an_series_irq 0x3fbb8-0x3fbe4 and
     * 0x3ff64-0x3ff9c: state 4 performs one additional call; state 5
     * continues with the returned buffer unchanged. Reinitializing it here
     * loses the native acquisition phase. Bound the native loop. */
    if(NT_SUCCESS(status)&&Get32(c->IrqPayload+0x4ffc0u)==4u){
        status=Invoke(c,1016,c->IrqPayload,GOODIX_QSEE_IRQ_SIZE);++continuations;
    }
    while(NT_SUCCESS(status)&&Get32(c->IrqPayload+0x4ffc0u)==5u){
        if(continuations>=16u){status=STATUS_IO_DEVICE_ERROR;goto done;}
        status=Invoke(c,1016,c->IrqPayload,GOODIX_QSEE_IRQ_SIZE);++continuations;
    }
    if (!NT_SUCCESS(status) && status!=STATUS_DEVICE_PROTOCOL_ERROR) goto done;
    (VOID)goodix_qsee_parse_irq(c->IrqPayload,event);
    c->QueuePending=event->mask!=0;
    if(c->LastStatus)event->status=c->LastStatus;
    if(event->status){c->LastStatus=event->status;status=STATUS_DEVICE_PROTOCOL_ERROR;}
    if (event->status) goto done;
    if (event->mask&((1u<<7)|(1u<<10))) {
        if ((c->Enrolling||event->finger_id) && event->group_id!=c->Group) {status=STATUS_DATA_ERROR;goto done;}
        if (c->Enrolling) {
            if (event->samples_remaining>ELISH_GOODIX_MAX_SAMPLES ||
                (!event->samples_remaining && !event->finger_id)) {status=STATUS_DATA_ERROR;goto done;}
            if (!event->samples_remaining && event->finger_id) c->PendingFinger=event->finger_id;
        } else if (event->finger_id) {
            first=RtlUlongByteSwap(Get32(c->IrqPayload+100));
            second=RtlUlongByteSwap(Get32(c->IrqPayload+104));
            Put32(finish+104,first);Put32(finish+108,second);
            Put32(finish+112,event->group_id);Put32(finish+116,event->finger_id);
            status=Invoke(c,1086,finish,sizeof finish);
            if (NT_SUCCESS(status)) {*matched=TRUE;c->Authenticating=FALSE;}
        }
    }
done:
    if (c->IrqPayload) RtlSecureZeroMemory(c->IrqPayload,GOODIX_QSEE_IRQ_SIZE);
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixSave(ELISH_GOODIX *c, PULONG finger)
{
    UCHAR payload[112];NTSTATUS status;
    if (!finger) return STATUS_INVALID_PARAMETER;
    *finger=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Enrolling || !c->PendingFinger) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    (VOID)goodix_qsee_build_finger_command(payload,sizeof payload,c->Group,c->PendingFinger);
    status=Invoke(c,1012,payload,sizeof payload);
    if (NT_SUCCESS(status)) {*finger=c->PendingFinger;c->Enrolling=FALSE;c->PendingFinger=0;c->QueuePending=FALSE;}
done: RtlSecureZeroMemory(payload,sizeof payload);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixCancel(ELISH_GOODIX *c)
{
    UCHAR payload[104]={0};NTSTATUS status=Enter(c);
    if (!NT_SUCCESS(status)) return status;
    status=Invoke(c,1009,payload,sizeof payload);
    if (NT_SUCCESS(status)) {c->Challenge=0;c->Enrolling=FALSE;c->Authenticating=FALSE;c->PendingFinger=0;c->QueuePending=FALSE;}
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixEnumerate(ELISH_GOODIX *c, struct goodix_qsee_finger fingers[GOODIX_QSEE_ENUMERATE_MAX], PULONG count)
{
    UCHAR payload[GOODIX_QSEE_ENUMERATE_SIZE]={0};bool mismatch=false;NTSTATUS status;
    if (!fingers || !count) return STATUS_INVALID_PARAMETER;
    *count=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Initialized || c->Enrolling || c->Authenticating) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    status=Invoke(c,1015,payload,sizeof payload);
    if (NT_SUCCESS(status)) {
        *count=(ULONG)goodix_qsee_parse_enumerate(payload,fingers,&mismatch);
        if (mismatch) {RtlZeroMemory(fingers,sizeof(*fingers)*GOODIX_QSEE_ENUMERATE_MAX);*count=0;status=STATUS_DATA_ERROR;}
    }
done: RtlSecureZeroMemory(payload,sizeof payload);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixRemove(ELISH_GOODIX *c, ULONG finger)
{
    UCHAR payload[112];NTSTATUS status;
    if (!finger) return STATUS_INVALID_PARAMETER;
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Initialized || c->Enrolling || c->Authenticating) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    (VOID)goodix_qsee_build_finger_command(payload,sizeof payload,c->Group,finger);
    status=Invoke(c,1013,payload,sizeof payload);
done: RtlSecureZeroMemory(payload,sizeof payload);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishGoodixClose(ELISH_GOODIX *c)
{
    NTSTATUS status;
    if (!c || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    status=KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);
    if (!NT_SUCCESS(status)) return status;
    status=ElishQseeComClose(&c->Transport);
    if (NT_SUCCESS(status)) {
        if (c->IrqPayload) {RtlSecureZeroMemory(c->IrqPayload,GOODIX_QSEE_IRQ_SIZE);ExFreePoolWithTag(c->IrqPayload,TAG);c->IrqPayload=NULL;}
        c->AuthorizationBound=FALSE;c->Initialized=FALSE;c->Enrolling=FALSE;c->Authenticating=FALSE;c->Challenge=0;c->PendingFinger=0;c->QueuePending=FALSE;
    }
    KeReleaseMutex(&c->Lock,FALSE);return status;
}
