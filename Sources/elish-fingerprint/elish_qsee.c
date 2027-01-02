/* SPDX-License-Identifier: Apache-2.0 */
/* Native SM8250 TrEE client; the provider owns SCM and QSEECOM listeners. */
#include "elish_qsee.h"
#include <trustedrt.h>

static const GUID PassThrough={0xae865c08,0x4a07,0x404d,{0xbe,0x51,0xd9,0xa0,0x46,0x5e,0x23,0xe5}};

static NTSTATUS Transfer(ELISH_QSEE *c, ULONG code, PVOID input, ULONG inSize, PVOID output, ULONG outSize, PULONG_PTR returned) {
    KEVENT event;
    IO_STATUS_BLOCK io;
    PIRP irp;
    NTSTATUS status;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || !c->Device) return STATUS_INVALID_DEVICE_STATE;
    KeInitializeEvent(&event,NotificationEvent,FALSE);
    RtlZeroMemory(&io,sizeof io);
    irp=IoBuildDeviceIoControlRequest(code,c->Device,input,inSize,output,outSize,FALSE,&event,&io);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    /* The provider explicitly distinguishes trusted kernel clients from user requests. */
    irp->RequestorMode=KernelMode;
    IoGetNextIrpStackLocation(irp)->FileObject=c->File;
    status=IoCallDriver(c->Device,irp);
    if (status==STATUS_PENDING) {
        KeWaitForSingleObject(&event,Executive,KernelMode,FALSE,NULL);
        status=io.Status;
    }
    if (returned) *returned=io.Information;
    return status;
}

NTSTATUS ElishQseeOpen(ELISH_QSEE *c) {
    PWSTR names=NULL;
    UNICODE_STRING path;
    TR_SERVICE_INFORMATION info={0};
    ULONG_PTR returned=0;
    NTSTATUS status;
    RtlZeroMemory(c,sizeof *c);
    status=IoGetDeviceInterfaces(&PassThrough,NULL,0,&names);
    if (!NT_SUCCESS(status)) return status;
    if (!*names) {ExFreePool(names);return STATUS_DEVICE_NOT_READY;}
    RtlInitUnicodeString(&path,names);
    status=IoGetDeviceObjectPointer(&path,FILE_READ_DATA|FILE_WRITE_DATA,&c->File,&c->Device);
    ExFreePool(names);
    if (!NT_SUCCESS(status)) return status;
    status=Transfer(c,IOCTL_TR_SERVICE_QUERY,NULL,0,&info,sizeof info,&returned);
    if (NT_SUCCESS(status) && (returned!=sizeof info || info.InterfaceVersion!=1 || info.ServiceMajorVersion!=1)) status=STATUS_REVISION_MISMATCH;
    if (!NT_SUCCESS(status)) {ElishQseeClose(c);return status;}
    c->InterfaceVersion=info.InterfaceVersion;
    c->MajorVersion=info.ServiceMajorVersion;
    c->MinorVersion=info.ServiceMinorVersion;
    return STATUS_SUCCESS;
}

VOID ElishQseeClose(ELISH_QSEE *c) {
    if (c->File) ObDereferenceObject(c->File);
    RtlZeroMemory(c,sizeof *c);
}

NTSTATUS ElishQseeKernelCall(ELISH_QSEE *c, ELISH_QSEE_CALL *call, ELISH_QSEE_RESULT *result) {
    TR_SERVICE_REQUEST request={0};
    TR_SERVICE_REQUEST_RESPONSE response={0};
    ULONG_PTR returned=0;
    NTSTATUS status;
    RtlZeroMemory(result,sizeof *result);
    request.InterfaceVersion=c->InterfaceVersion;
    request.ServiceMajorVersion=c->MajorVersion;
    request.ServiceMinorVersion=c->MinorVersion;
    request.FunctionCode=0;
    request.InputBuffer=call;
    request.InputBufferSize=sizeof *call;
    request.OutputBuffer=result;
    request.OutputBufferSize=sizeof *result;
    status=Transfer(c,IOCTL_TR_EXECUTE_FUNCTION,&request,sizeof request,&response,sizeof response,&returned);
    if (NT_SUCCESS(status) && (returned!=sizeof response || response.BytesWritten!=sizeof *result)) return STATUS_INFO_LENGTH_MISMATCH;
    return status;
}

NTSTATUS ElishQseeApplicationCall(ELISH_QSEE *c, ELISH_QSEE_CALL *call, ULONGLONG results[3]) {
    TR_SERVICE_REQUEST request={0};
    TR_SERVICE_REQUEST_RESPONSE response={0};
    ULONG_PTR returned=0;
    NTSTATUS status;
    if (!c || !call || !results) return STATUS_INVALID_PARAMETER;
    /* Never let a user choose an SCM opcode or register competing listeners. */
    switch (call->Command) {
    case 0x32000101: /* start signed application */
    case 0x32000102: /* shutdown owned application */
    case 0x32000103: /* application lookup */
    case 0x32000107: /* signed common library */
    case 0x30000001: /* application command */
    case 0x30000006: /* native application command with bounded DMA whitelist */
        break;
    default: return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(results,3*sizeof(*results));
    request.InterfaceVersion=c->InterfaceVersion;
    request.ServiceMajorVersion=c->MajorVersion;
    request.ServiceMinorVersion=c->MinorVersion;
    request.FunctionCode=1;
    request.InputBuffer=call;
    request.InputBufferSize=sizeof *call;
    request.OutputBuffer=results;
    request.OutputBufferSize=3*sizeof(*results);
    status=Transfer(c,IOCTL_TR_EXECUTE_FUNCTION,&request,sizeof request,&response,sizeof response,&returned);
    if (NT_SUCCESS(status) && (returned!=sizeof response || response.BytesWritten!=3*sizeof(*results))) return STATUS_INFO_LENGTH_MISMATCH;
    return status;
}

NTSTATUS ElishQseeGetVersion(ELISH_QSEE *c, ELISH_QSEE_RESULT *result) {
    ELISH_QSEE_CALL call={0};
    call.Command=0x02000603; /* SCM INFO feature version */
    call.ArgumentInfo=1;
    call.Arguments[0]=10; /* QSEE feature, no application or storage modification */
    return ElishQseeKernelCall(c,&call,result);
}

NTSTATUS ElishQseeIsAvailable(ELISH_QSEE *c, ULONG function, ELISH_QSEE_RESULT *result) {
    ELISH_QSEE_CALL call={0};
    /* Closed set of read-only capability queries, no generic user-supplied SCM calls. */
    if (function!=0x32000101 && function!=0x32000600 && function!=0x02000c1e) return STATUS_INVALID_PARAMETER;
    call.Command=0x02000601;
    call.ArgumentInfo=1;
    call.Arguments[0]=function;
    return ElishQseeKernelCall(c,&call,result);
}
