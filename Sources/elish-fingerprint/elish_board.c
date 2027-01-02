/* SPDX-License-Identifier: Apache-2.0 */
#include "elish_board.h"
NTSTATUS ElishBoardCall(ELISH_FP_BOARD* b,ULONG operation)
{
    KEVENT event;IO_STATUS_BLOCK io={0};PIRP irp;NTSTATUS status;
    if(!b || !b->File || !b->Device || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    KeInitializeEvent(&event,NotificationEvent,FALSE);RtlZeroMemory(&b->State,sizeof(b->State));
    irp=IoBuildDeviceIoControlRequest(operation,b->Device,NULL,0,&b->State,sizeof(b->State),TRUE,&event,&io);
    if(!irp) return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(irp)->FileObject=b->File;
    status=IoCallDriver(b->Device,irp);
    if(status==STATUS_PENDING) {KeWaitForSingleObject(&event,Executive,KernelMode,FALSE,NULL);status=io.Status;}
    if(NT_SUCCESS(status) && (io.Information!=sizeof(b->State) || b->State.Version!=1u)) status=STATUS_REVISION_MISMATCH;
    return NT_SUCCESS(status)?b->State.Status:status;
}
NTSTATUS ElishBoardOpen(ELISH_FP_BOARD* b,ULONG vendor)
{
    UNICODE_STRING name;NTSTATUS status;
    if(!b || (vendor!=1u && vendor!=2u) || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(b,sizeof(*b));RtlInitUnicodeString(&name,ELISH_FP_POWER_ENDPOINT);
    status=IoGetDeviceObjectPointer(&name,FILE_READ_DATA,&b->File,&b->Device);
    if(!NT_SUCCESS(status)) return status;
    status=ElishBoardCall(b,vendor==1u?ELISH_FP_BOARD_GOODIX:ELISH_FP_BOARD_FPC);
    if(NT_SUCCESS(status)) b->Acquired=TRUE;
    else {ObDereferenceObject(b->File);b->File=NULL;b->Device=NULL;}
    return status;
}
NTSTATUS ElishBoardClose(ELISH_FP_BOARD* b)
{
    NTSTATUS status=STATUS_SUCCESS;
    if(!b || KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_PARAMETER;
    if(b->File) {
        if(b->Acquired) status=ElishBoardCall(b,(ULONG)ELISH_FP_BOARD_RELEASE);
        ObDereferenceObject(b->File);b->File=NULL;b->Device=NULL;b->Acquired=FALSE;
    }
    return status;
}
