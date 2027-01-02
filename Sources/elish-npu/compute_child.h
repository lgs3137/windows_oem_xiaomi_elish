#pragma once
/* Mode 2 persists independently of DSP startup. Mode 1 is a manual trial. */
#define COMPUTE_STATE L"\\SystemRoot\\System32\\drivers\\elish-npu\\compute.state"
#include <acpiioct.h>
static BOOLEAN childPresent;
static const GUID hvxAcpiInterface={0xb091a08a,0xba97,0x11d0,{0xbd,0x14,0x00,0xaa,0x00,0xb7,0xb3,0x2a}};

/* Only Dxgkrnl's read-only identity queries may reach the ACPI stack. */
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL HvxAcpiIo;
static void HvxAcpiIo(WDFQUEUE queue, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    UNREFERENCED_PARAMETER(queue);
    NTSTATUS s=STATUS_NOT_SUPPORTED;
    ULONG_PTR done=0;
    PACPI_EVAL_INPUT_BUFFER input;
    PVOID output;
    if (WdfRequestGetRequestorMode(r)==KernelMode && code==NPU_IOCTL_STATS &&
        !inLen && outLen==sizeof(NPU_STATS)) {
        s=WdfRequestRetrieveOutputBuffer(r,outLen,&output,NULL);
        if (NT_SUCCESS(s)) {
            cdsp_stats_read(output);
            done=sizeof(NPU_STATS);
        }
    } else if (WdfRequestGetRequestorMode(r)==KernelMode && code==IOCTL_ACPI_EVAL_METHOD &&
        inLen>=sizeof(*input) && outLen &&
        NT_SUCCESS(WdfRequestRetrieveInputBuffer(r,sizeof(*input),(PVOID*)&input,NULL)) &&
        NT_SUCCESS(WdfRequestRetrieveOutputBuffer(r,outLen,&output,NULL)) &&
        (input->Signature==ACPI_EVAL_INPUT_BUFFER_SIGNATURE ||
         (input->Signature==ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE &&
          inLen>=sizeof(ACPI_EVAL_INPUT_BUFFER_COMPLEX) && ((PACPI_EVAL_INPUT_BUFFER_COMPLEX)input)->ArgumentCount==0)) &&
        (RtlEqualMemory(input->MethodName,"_HID",4) || RtlEqualMemory(input->MethodName,"_SUB",4) ||
         RtlEqualMemory(input->MethodName,"_HRV",4))) {
        WDF_MEMORY_DESCRIPTOR im,om;
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&im,input,(ULONG)inLen);
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&om,output,(ULONG)outLen);
        s=WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(g_Dev),NULL,code,&im,&om,NULL,&done);
    }
    WdfRequestCompleteWithInformation(r,s,done);
}

static NTSTATUS ReportComputeChild(BOOLEAN automatic)
{
    DECLARE_CONST_UNICODE_STRING(id,L"ELISHCDSP\\HVX698");
    DECLARE_CONST_UNICODE_STRING(instance,L"0");
    DECLARE_CONST_UNICODE_STRING(desc,L"Qualcomm Hexagon 698 HVX");
    DECLARE_CONST_UNICODE_STRING(location,L"Xiaomi Pad 5 Pro compute DSP");
    WDFDEVICE child;
    ULONG mode;
    NTSTATUS s;
    if (childPresent) return STATUS_SUCCESS;
    if (g_Quiet || g_Installing || Installing()) return STATUS_DEVICE_NOT_READY;
    s=ElishChangeDwordFile(COMPUTE_STATE,2,2,&mode);
    if (!automatic && s==STATUS_DEVICE_NOT_READY)
        s=ElishChangeDwordFile(COMPUTE_STATE,1,0,&mode);
    if (s!=STATUS_SUCCESS) return s;
    PWDFDEVICE_INIT init=WdfPdoInitAllocate(g_Dev);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetDeviceType(init,FILE_DEVICE_UNKNOWN);
    if (NT_SUCCESS(s=WdfPdoInitAssignDeviceID(init,&id)) &&
        NT_SUCCESS(s=WdfPdoInitAddHardwareID(init,&id)) &&
        NT_SUCCESS(s=WdfPdoInitAssignInstanceID(init,&instance)) &&
        NT_SUCCESS(s=WdfPdoInitAddDeviceText(init,&desc,&location,0x409))) {
        WdfPdoInitSetDefaultLocale(init,0x409);
        s=WdfDeviceCreate(&init,WDF_NO_OBJECT_ATTRIBUTES,&child);
    }
    if (init) WdfDeviceInitFree(init);
    if (!NT_SUCCESS(s)) return s;
    WDF_DEVICE_PNP_CAPABILITIES caps;
    WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
    caps.Address=0;
    caps.UINumber=0;
    caps.Removable=WdfFalse;
    caps.SurpriseRemovalOK=WdfTrue;
    WdfDeviceSetPnpCapabilities(child,&caps);
    WDF_QUERY_INTERFACE_CONFIG qi;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&qi,NULL,&hvxAcpiInterface,NULL);
    qi.SendQueryToParentStack=TRUE;
    s=WdfDeviceAddQueryInterface(child,&qi);
    WDF_IO_QUEUE_CONFIG q;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q,WdfIoQueueDispatchSequential);
    /* Dxgkrnl reads _HID in AddDevice, before the child reaches D0. */
    q.PowerManaged=WdfFalse;
    q.EvtIoDeviceControl=HvxAcpiIo;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ExecutionLevel=WdfExecutionLevelPassive;
    if (NT_SUCCESS(s)) s=WdfIoQueueCreate(child,&q,&a,WDF_NO_HANDLE);
    if (NT_SUCCESS(s)) s=WdfFdoAddStaticChild(g_Dev,child);
    if (!NT_SUCCESS(s)) WdfObjectDelete(child);
    else childPresent=TRUE;
    elish_log("CDSP compute child: mode=%u status=%x\n",mode,s);
    return s;
}

static VOID EnumerateTimer(WDFTIMER timer)
{
    UNREFERENCED_PARAMETER(timer);
    WdfWaitLockAcquire(g_Lock,NULL);
    NTSTATUS s=ReportComputeChild(TRUE);
    if (!NT_SUCCESS(s)) elish_log("CDSP compute child deferred: %x\n",s);
    WdfWaitLockRelease(g_Lock);
}
