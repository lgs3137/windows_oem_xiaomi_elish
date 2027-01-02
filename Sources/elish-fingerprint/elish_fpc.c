/* SPDX-License-Identifier: Apache-2.0 */
/* Native fpcenu QSEECOM framing; no MINK or platform-specific power addresses. */
#include "elish_fpc.h"
#include "elish_fingerprint.h"
#define TAG 'fFpE'
#define PACKET_BYTES 4096u
#define DB_CHUNK 0xfff90u
#define DB_OVERHEAD 0x70u
static VOID Put32(PUCHAR p, ULONG n) {RtlCopyMemory(p,&n,4);}
static ULONG Get32(const UCHAR *p) {ULONG n;RtlCopyMemory(&n,p,4);return n;}
static NTSTATUS Enter(ELISH_FPC *c)
{
    if (!c || !c->Transport.Opened || !c->Packet || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    return KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);
}
static VOID Packet(ELISH_FPC *c, ULONG route, ULONG operation)
{
    RtlZeroMemory(c->Packet,PACKET_BYTES);Put32(c->Packet,route);Put32(c->Packet+4,operation);
}
static NTSTATUS Transfer(ELISH_FPC *c, PVOID payload, ULONG bytes)
{
    UCHAR request[64]={0},response[64];NTSTATUS status;
    Put32(request,bytes);c->LastStatus=MINLONG;
    /* Native fpcenu uses a 32-bit DMA pointer even though its ELF is 64-bit. */
    status=ElishQseeComSend(&c->Transport,request,sizeof request,response,sizeof response,payload,bytes,4,4);
    if (!NT_SUCCESS(status)) return status;
    RtlCopyMemory(&c->LastStatus,response,4);RtlSecureZeroMemory(response,sizeof response);
    return c->LastStatus<0?STATUS_DEVICE_PROTOCOL_ERROR:STATUS_SUCCESS;
}
static NTSTATUS Small(ELISH_FPC *c, ULONG route, ULONG operation)
{
    Packet(c,route,operation);
    return Transfer(c,c->Packet,PACKET_BYTES);
}
static NTSTATUS ZeroResult(ELISH_FPC *c, NTSTATUS status)
{
    return NT_SUCCESS(status) && c->LastStatus!=0?STATUS_DEVICE_PROTOCOL_ERROR:status;
}
static NTSTATUS Sensor(ELISH_FPC *c, ULONG operation)
{
    Packet(c,10,operation);
    return Transfer(c,c->Packet,PACKET_BYTES);
}

NTSTATUS ElishFpcOpen(ELISH_FPC *c, PCUNICODE_STRING directory)
{
    NTSTATUS status;
    if (!c || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(c,sizeof *c);KeInitializeMutex(&c->Lock,0);
    status=ElishQseeComOpen(&c->Transport);
    if (!NT_SUCCESS(status)) return status;
    status=ElishQseeComLoad(&c->Transport,"fpcenu",directory);
    if (NT_SUCCESS(status)) {c->Packet=ExAllocatePool2(POOL_FLAG_NON_PAGED,PACKET_BYTES,TAG);if (!c->Packet) status=STATUS_INSUFFICIENT_RESOURCES;}
    if (!NT_SUCCESS(status)) (VOID)ElishFpcClose(c);
    return status;
}

NTSTATUS ElishFpcPreEnroll(ELISH_FPC *c, PULONGLONG challenge)
{
    NTSTATUS status;
    if (!challenge) return STATUS_INVALID_PARAMETER;
    *challenge=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->BiometricReady || !c->AuthorizationBound || c->Enrolling) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    c->Challenge=0;c->Authorized=FALSE;
    status=ZeroResult(c,Small(c,3,2));
    if (NT_SUCCESS(status)) {
        RtlCopyMemory(&c->Challenge,c->Packet+8,8);
        if (!c->Challenge) status=STATUS_DATA_ERROR;else *challenge=c->Challenge;
    }
done: RtlSecureZeroMemory(c->Packet,PACKET_BYTES);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcBindAuthorization(ELISH_FPC *c,const UCHAR *opaque,ULONG bytes)
{
    NTSTATUS status;
    if(!opaque||!bytes||bytes>PACKET_BYTES-12)return STATUS_INVALID_PARAMETER;
    status=Enter(c);if(!NT_SUCCESS(status))return status;
    if(!c->BiometricReady||c->AuthorizationBound||c->Enrolling){status=STATUS_INVALID_DEVICE_STATE;goto done;}
    /* elish fpc_tee_init_hw_auth: forward the native Keymaster response
     * slice unchanged, route 3 / operation 5, length at 8 and body at 12. */
    Packet(c,3,5);Put32(c->Packet+8,bytes);RtlCopyMemory(c->Packet+12,opaque,bytes);
    status=ZeroResult(c,Transfer(c,c->Packet,12+bytes));
    if(NT_SUCCESS(status))c->AuthorizationBound=TRUE;
done: RtlSecureZeroMemory(c->Packet,PACKET_BYTES);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcAuthorizeEnroll(ELISH_FPC *c, const UCHAR hat[ELISH_FPC_HAT_BYTES])
{
    ULONGLONG challenge;NTSTATUS status;
    if (!hat) return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&challenge,hat+1,8);status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (c->Enrolling || c->Authorized || !c->Challenge || challenge!=c->Challenge || hat[0]) {status=STATUS_ACCESS_DENIED;goto done;}
    Packet(c,3,3);Put32(c->Packet+8,ELISH_FPC_HAT_BYTES);RtlCopyMemory(c->Packet+12,hat,ELISH_FPC_HAT_BYTES);
    status=ZeroResult(c,Transfer(c,c->Packet,12+ELISH_FPC_HAT_BYTES));
    c->Challenge=0;c->Authorized=NT_SUCCESS(status);
done: RtlSecureZeroMemory(c->Packet,PACKET_BYTES);KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcInitializeSensor(ELISH_FPC *c)
{
    NTSTATUS status=Enter(c);if (!NT_SUCCESS(status)) return status;
    c->SensorReady=FALSE;
    status=ZeroResult(c,Sensor(c,0));
    if (NT_SUCCESS(status)) {status=ZeroResult(c,Sensor(c,5));c->SensorReady=NT_SUCCESS(status);}
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcInitializeBiometric(ELISH_FPC *c, ULONG group)
{
    NTSTATUS status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->SensorReady || c->Enrolling) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    c->BiometricReady=FALSE;status=ZeroResult(c,Small(c,11,0));
    if (!NT_SUCCESS(status)) goto done;
    Packet(c,11,20);Put32(c->Packet+8,group);status=ZeroResult(c,Transfer(c,c->Packet,PACKET_BYTES));
    if (NT_SUCCESS(status)) c->BiometricReady=TRUE;
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcArm(ELISH_FPC *c, BOOLEAN fingerDown)
{
    NTSTATUS status=Enter(c);if (!NT_SUCCESS(status)) return status;
    status=c->SensorReady?ZeroResult(c,Sensor(c,fingerDown?3:2)):STATUS_DEVICE_NOT_READY;
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcCheckIrq(ELISH_FPC *c,BOOLEAN fingerDown,PBOOLEAN ready)
{
    NTSTATUS status;
    if(!ready)return STATUS_INVALID_PARAMETER;
    *ready=FALSE;status=Enter(c);if(!NT_SUCCESS(status))return status;
    if(!c->SensorReady){status=STATUS_DEVICE_NOT_READY;goto done;}
    /* Native wait_finger_down/lost qualify IRQ with operation 11. Positive
     * results are booleans here, not transport errors. Lost then checks 1. */
    status=Sensor(c,11);
    if(NT_SUCCESS(status)&&c->LastStatus>0){
        if(fingerDown)*ready=TRUE;
        else {status=Sensor(c,1);if(NT_SUCCESS(status))*ready=c->LastStatus>0;}
    }
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcCapture(ELISH_FPC *c, PULONG detail)
{
    NTSTATUS status;
    if (!detail) return STATUS_INVALID_PARAMETER;
    *detail=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->SensorReady) {status=STATUS_DEVICE_NOT_READY;goto done;}
    /* IRQ wait/cancellation belongs to the WBDI worker. Never block in the TA. */
    /* The WBDI worker already waits for down. Use the HAL's non-waiting
     * capture layout: wait=0 at 8, mode=0 at 12, single capture=1 at 20. */
    Packet(c,10,4);Put32(c->Packet+20,1);
    status=Transfer(c,c->Packet,PACKET_BYTES);
    c->NeedLift=TRUE;
    if (NT_SUCCESS(status)&&c->LastStatus) *detail=WINBIO_FP_POOR_QUALITY;
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcSleep(ELISH_FPC *c)
{
    NTSTATUS status=Enter(c);if (!NT_SUCCESS(status)) return status;
    status=c->SensorReady?ZeroResult(c,Sensor(c,5)):STATUS_DEVICE_NOT_READY;
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcBeginEnroll(ELISH_FPC *c)
{
    NTSTATUS status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->BiometricReady || !c->Authorized || c->Enrolling) {status=STATUS_ACCESS_DENIED;goto done;}
    status=ZeroResult(c,Small(c,11,7)); /* new isolated database for this WBF record */
    if(NT_SUCCESS(status))status=ZeroResult(c,Small(c,11,10));
    if(NT_SUCCESS(status))status=ZeroResult(c,Small(c,11,19));
    if(NT_SUCCESS(status))status=ZeroResult(c,Small(c,11,1));c->Authorized=FALSE;
    if (NT_SUCCESS(status)) {c->Enrolling=TRUE;c->Complete=FALSE;}
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcUpdateEnroll(ELISH_FPC *c, PULONG remaining)
{
    NTSTATUS status;
    if (!remaining) return STATUS_INVALID_PARAMETER;
    *remaining=MAXULONG;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Enrolling || c->Complete) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    status=Small(c,11,2);
    if (NT_SUCCESS(status)) {
        *remaining=Get32(c->Packet+8);
        if (*remaining>100) status=STATUS_DATA_ERROR;
        else {c->Complete=c->LastStatus==0;if(c->Complete)*remaining=0;else if(!*remaining)*remaining=1;}
    }
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcEndEnroll(ELISH_FPC *c, PULONG finger)
{
    NTSTATUS status;
    if (!finger) return STATUS_INVALID_PARAMETER;
    *finger=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->Enrolling || !c->Complete) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    status=ZeroResult(c,Small(c,11,3));
    if (NT_SUCCESS(status)) {
        *finger=Get32(c->Packet+8);
        if (!*finger) status=STATUS_DATA_ERROR;
        c->Enrolling=FALSE;c->Complete=FALSE;
    }
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcIdentify(ELISH_FPC *c, ULONGLONG challenge, PULONG finger)
{
    NTSTATUS status;
    if (!finger || !challenge) return STATUS_INVALID_PARAMETER;
    *finger=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->BiometricReady || c->Enrolling) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    Packet(c,3,1);RtlCopyMemory(c->Packet+8,&challenge,8);
    status=ZeroResult(c,Transfer(c,c->Packet,PACKET_BYTES));
    if (!NT_SUCCESS(status)) goto done;
    Packet(c,11,4); /* native identify; template update is a separate operation 5 */
    status=Transfer(c,c->Packet,PACKET_BYTES);
    if (NT_SUCCESS(status)&&!c->LastStatus) *finger=Get32(c->Packet+8);
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcEnumerate(ELISH_FPC *c, ULONG fingers[ELISH_FPC_MAX_FINGERS], PULONG count)
{
    NTSTATUS status;ULONG n;
    if (!fingers || !count) return STATUS_INVALID_PARAMETER;
    *count=0;RtlZeroMemory(fingers,ELISH_FPC_MAX_FINGERS*sizeof(*fingers));
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->BiometricReady || c->Enrolling) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    Packet(c,11,8);Put32(c->Packet+8,ELISH_FPC_MAX_FINGERS);
    status=ZeroResult(c,Transfer(c,c->Packet,PACKET_BYTES));
    if (!NT_SUCCESS(status)) goto done;
    n=Get32(c->Packet+8);
    if (n>ELISH_FPC_MAX_FINGERS) {status=STATUS_DATA_ERROR;goto done;}
    for (ULONG i=0;i<n;i++) {
        ULONG id=Get32(c->Packet+12+4*i);
        if (!id) {status=STATUS_DATA_ERROR;goto done;}
        for (ULONG j=0;j<i;j++) if (fingers[j]==id) {status=STATUS_DATA_ERROR;goto done;}
        fingers[i]=id;
    }
    *count=n;
done:
    if (!NT_SUCCESS(status)) RtlZeroMemory(fingers,ELISH_FPC_MAX_FINGERS*sizeof(*fingers));
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcRemove(ELISH_FPC *c, ULONG finger)
{
    NTSTATUS status;
    if (!finger) return STATUS_INVALID_PARAMETER;
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->BiometricReady || c->Enrolling) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    Packet(c,11,9);Put32(c->Packet+8,finger);status=ZeroResult(c,Transfer(c,c->Packet,PACKET_BYTES));
done: KeReleaseMutex(&c->Lock,FALSE);return status;
}

static NTSTATUS DatabaseOpen(ELISH_FPC *c, ULONG mode, ULONG bytes)
{
    Packet(c,4,14);Put32(c->Packet+12,mode);Put32(c->Packet+16,bytes);
    return ZeroResult(c,Transfer(c,c->Packet,PACKET_BYTES));
}
static NTSTATUS DatabaseTransfer(ELISH_FPC *c, PUCHAR data, ULONG bytes, BOOLEAN write)
{
    PUCHAR packet;ULONG remaining=bytes;NTSTATUS status,close;
    packet=ExAllocatePool2(POOL_FLAG_NON_PAGED,DB_CHUNK+DB_OVERHEAD,TAG);
    if (!packet) return STATUS_INSUFFICIENT_RESOURCES;
    status=DatabaseOpen(c,write?1:0,bytes);
    if (!NT_SUCCESS(status)) goto done;
    while (remaining) {
        ULONG chunk=min(remaining,DB_CHUNK);
        RtlZeroMemory(packet,DB_CHUNK+DB_OVERHEAD);Put32(packet,4);Put32(packet+4,write?17:16);Put32(packet+8,chunk);
        if (write) RtlCopyMemory(packet+12,data+(bytes-remaining),chunk);
        status=Transfer(c,packet,chunk+DB_OVERHEAD);
        if (!NT_SUCCESS(status)) break;
        if ((ULONG)c->LastStatus!=remaining-chunk) {status=STATUS_DATA_ERROR;break;}
        if (!write) RtlCopyMemory(data+(bytes-remaining),packet+12,chunk);
        remaining-=chunk;
    }
    close=ZeroResult(c,Small(c,4,15));
    if (NT_SUCCESS(status) && !NT_SUCCESS(close)) status=close;
done:
    RtlSecureZeroMemory(packet,DB_CHUNK+DB_OVERHEAD);ExFreePoolWithTag(packet,TAG);return status;
}

NTSTATUS ElishFpcImportDatabase(ELISH_FPC *c, const UCHAR *database, ULONG bytes)
{
    NTSTATUS status;
    if (!database || !bytes || bytes>ELISH_FPC_MAX_DATABASE) return STATUS_INVALID_PARAMETER;
    status=Enter(c);if (!NT_SUCCESS(status)) return status;
    status=c->BiometricReady && !c->Enrolling?DatabaseTransfer(c,(PUCHAR)database,bytes,TRUE):STATUS_INVALID_DEVICE_STATE;
    if(NT_SUCCESS(status))status=ZeroResult(c,Small(c,11,10));
    if(NT_SUCCESS(status))status=ZeroResult(c,Small(c,11,19));
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

NTSTATUS ElishFpcExportDatabase(ELISH_FPC *c, PUCHAR *database, PULONG bytes)
{
    NTSTATUS status;PUCHAR data=NULL;ULONG total=0;
    if (!database || !bytes) return STATUS_INVALID_PARAMETER;
    *database=NULL;*bytes=0;status=Enter(c);if (!NT_SUCCESS(status)) return status;
    if (!c->BiometricReady || c->Enrolling) {status=STATUS_INVALID_DEVICE_STATE;goto done;}
    status=ZeroResult(c,Small(c,4,6));if (!NT_SUCCESS(status)) goto done;
    total=Get32(c->Packet+8);
    if (!total || total>ELISH_FPC_MAX_DATABASE) {status=STATUS_DATA_ERROR;goto done;}
    data=ExAllocatePool2(POOL_FLAG_NON_PAGED,total,TAG);
    if (!data) {status=STATUS_INSUFFICIENT_RESOURCES;goto done;}
    status=DatabaseTransfer(c,data,total,FALSE);
    if (NT_SUCCESS(status)) {*database=data;*bytes=total;data=NULL;}
done:
    if (data) ElishFpcFreeDatabase(data,total);
    KeReleaseMutex(&c->Lock,FALSE);return status;
}

VOID ElishFpcFreeDatabase(PUCHAR database, ULONG bytes)
{
    if (database) {RtlSecureZeroMemory(database,bytes);ExFreePoolWithTag(database,TAG);}
}

NTSTATUS ElishFpcClose(ELISH_FPC *c)
{
    NTSTATUS status;
    if (!c || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    status=KeWaitForSingleObject(&c->Lock,Executive,KernelMode,FALSE,NULL);if (!NT_SUCCESS(status)) return status;
    status=ElishQseeComClose(&c->Transport);
    if (NT_SUCCESS(status)) {
        if (c->Packet) {RtlSecureZeroMemory(c->Packet,PACKET_BYTES);ExFreePoolWithTag(c->Packet,TAG);c->Packet=NULL;}
        c->Challenge=0;c->AuthorizationBound=FALSE;c->Authorized=FALSE;c->Enrolling=FALSE;c->Complete=FALSE;c->BiometricReady=FALSE;c->SensorReady=FALSE;c->NeedLift=FALSE;
    }
    KeReleaseMutex(&c->Lock,FALSE);return status;
}
