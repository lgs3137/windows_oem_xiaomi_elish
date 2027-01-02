#include "driver.h"
#include "device.tmh"
#include "keyboard_reset.h"

static volatile LONG ElishKeyboardResetActive;

#ifdef ALLOC_PRAGMA
#pragma alloc_text (PAGE, ElishKeyboardCreateDevice)
#endif

static ULONG
ElishReadPhys32(
    _In_ ULONGLONG PhysAddr
    )
{
    PHYSICAL_ADDRESS pa;
    PVOID va;
    ULONG val = 0xDEADBEEFul;
    pa.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFull);
    va = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (va) {
        val = READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)va + (PhysAddr & 0xFFFull)));
        MmUnmapIoSpace(va, PAGE_SIZE);
    }
    return val;
}

static VOID
ElishWritePhys32(
    _In_ ULONGLONG PhysAddr,
    _In_ ULONG Val
    )
{
    PHYSICAL_ADDRESS pa;
    PVOID va;
    pa.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFull);
    va = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (va) {
        WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)va + (PhysAddr & 0xFFFull)), Val);
        MmUnmapIoSpace(va, PAGE_SIZE);
    }
}

static VOID
ElishConfigureKeyboardGpio(
    VOID
    )
{
    ULONG lpi9_pre = ElishReadPhys32(0x033C9000ull);
    if (lpi9_pre != 0xFFFFFFFFul && lpi9_pre != 0xDEADBEEFul && (lpi9_pre & 3ul) != 3ul) {
        ElishWritePhys32(0x033C9000ull, (lpi9_pre & ~3ul) | 3ul);
    }
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
               "elish-keyboard: ready lpi9=%08lX->%08lX\n",
               lpi9_pre, ElishReadPhys32(0x033C9000ull));
}

static const GUID ElishKeyboardDisplaySetting =
    {0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};

static NTSTATUS
ElishKeyboardDisplayChanged(LPCGUID Setting, PVOID Value, ULONG Bytes, PVOID Context)
{
    WDFDEVICE device = (WDFDEVICE)Context;
    PDEVICE_CONTEXT pDevice = DeviceGetContext(device);
    UNREFERENCED_PARAMETER(Setting);
    if (Value && Bytes == sizeof(ULONG)) {
        BOOLEAN off = *(ULONG *)Value == 0;
        InterlockedExchange(&pDevice->DisplayOff, off);
        if (off) {
            InterlockedExchange(&pDevice->DisplayWasOff, 1);
            InterlockedExchange64(&pDevice->ResetDue, 0);
            /* Do not send periodic MCU queries through S0 standby. */
            WdfTimerStop(pDevice->KeepAliveTimer, FALSE);
        } else {
            if (pDevice->IsCommandInterface &&
                InterlockedExchange(&pDevice->DisplayWasOff, 0))
                InterlockedExchange64(&pDevice->ResetDue,
                    (LONG64)KeQueryInterruptTime() + 30000000ll);
            InterlockedExchange(&pDevice->RefreshGpio, 1);
            InterlockedExchange(&pDevice->InReadFailures, 0);
            if (InterlockedCompareExchange(&pDevice->InD0, 0, 0))
                WdfTimerStart(pDevice->KeepAliveTimer, WDF_REL_TIMEOUT_IN_MS(50));
        }
    }
    return STATUS_SUCCESS;
}

VOID ElishKeyboardDeviceCleanup(WDFOBJECT Object)
{
    PDEVICE_CONTEXT pDevice = DeviceGetContext(Object);
    if (pDevice->DisplayRegistration) {
        PoUnregisterPowerSettingCallback(pDevice->DisplayRegistration);
        pDevice->DisplayRegistration = NULL;
    }
}

static VOID
ElishDetectInterfaceRole(
    _In_ PWDFDEVICE_INIT DeviceInit,
    _Out_ PBOOLEAN IsCommand,
    _Out_ PBOOLEAN IsNotify
    )
{
    NTSTATUS status;
    WCHAR buf[256];
    ULONG len = 0;

    *IsCommand = FALSE;
    *IsNotify = FALSE;

    RtlZeroMemory(buf, sizeof(buf));
    status = WdfFdoInitQueryProperty(
        DeviceInit,
        DevicePropertyHardwareID,
        sizeof(buf) - sizeof(WCHAR),
        buf,
        &len);
    if (!NT_SUCCESS(status)) {
        return;
    }

    for (ULONG i = 0; i + 4 < len / sizeof(WCHAR); i++) {
        WCHAR c0 = buf[i], c1 = buf[i + 1], c2 = buf[i + 2], c3 = buf[i + 3], c4 = buf[i + 4];
        if ((c0 == L'M' || c0 == L'm') &&
            (c1 == L'I' || c1 == L'i') &&
            c2 == L'_' &&
            c3 == L'0') {
            if (c4 == L'2') {
                *IsCommand = TRUE;
                return;
            }
            if (c4 == L'3') {
                *IsNotify = TRUE;
                return;
            }
        }
    }
}

static VOID
ElishSubmitInRead(
    _In_ WDFDEVICE Device
    )
{
    PDEVICE_CONTEXT pDevice = DeviceGetContext(Device);
    WDFIOTARGET target = WdfDeviceGetIoTarget(Device);
    USBD_PIPE_HANDLE pipe;
    WDF_REQUEST_REUSE_PARAMS reuseParams;
    NTSTATUS status;

    if (!target ||
        !InterlockedCompareExchange(&pDevice->InD0, 1, 1) ||
        InterlockedCompareExchange(&pDevice->DisplayOff, 0, 0) ||
        !pDevice->InReadRequest ||
        !pDevice->InUrbMemory) {
        return;
    }

    pipe = (USBD_PIPE_HANDLE)InterlockedCompareExchangePointer((PVOID *)&pDevice->InPipeHandle, NULL, NULL);
    if (!pipe) {
        return;
    }

    if (InterlockedCompareExchange(&pDevice->InReadPending, 1, 0) != 0) {
        return;
    }

    WDF_REQUEST_REUSE_PARAMS_INIT(&reuseParams, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);
    status = WdfRequestReuse(pDevice->InReadRequest, &reuseParams);
    if (!NT_SUCCESS(status)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: WdfRequestReuse failed 0x%08lX\n", status);
        InterlockedExchange(&pDevice->InReadPending, 0);
        return;
    }

    RtlZeroMemory(&pDevice->InReadUrb, sizeof(pDevice->InReadUrb));
    UsbBuildInterruptOrBulkTransferRequest(
        &pDevice->InReadUrb,
        sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
        pipe,
        pDevice->InReadBuffer,
        NULL,
        sizeof(pDevice->InReadBuffer),
        USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK,
        NULL);

    status = WdfIoTargetFormatRequestForInternalIoctlOthers(
        target,
        pDevice->InReadRequest,
        IOCTL_INTERNAL_USB_SUBMIT_URB,
        pDevice->InUrbMemory,
        NULL,
        NULL,
        NULL,
        NULL,
        NULL);
    if (!NT_SUCCESS(status)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: FormatOthers failed 0x%08lX\n", status);
        InterlockedExchange(&pDevice->InReadPending, 0);
        return;
    }

    WdfRequestSetCompletionRoutine(pDevice->InReadRequest, ElishInReadCompletion, Device);
    if (!WdfRequestSend(pDevice->InReadRequest, target, WDF_NO_SEND_OPTIONS)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: InRead Send failed 0x%08lX\n", WdfRequestGetStatus(pDevice->InReadRequest));
        InterlockedExchange(&pDevice->InReadPending, 0);
    }
}

VOID
ElishInReadCompletion(
    _In_ WDFREQUEST Request,
    _In_ WDFIOTARGET Target,
    _In_ PWDF_REQUEST_COMPLETION_PARAMS Params,
    _In_ WDFCONTEXT Context
    )
{
    WDFDEVICE device = (WDFDEVICE)Context;
    PDEVICE_CONTEXT pDevice = DeviceGetContext(device);
    NTSTATUS status = Params->IoStatus.Status;

    UNREFERENCED_PARAMETER(Request);
    UNREFERENCED_PARAMETER(Target);

    InterlockedExchange(&pDevice->InReadPending, 0);

    if (NT_SUCCESS(status)) {
        InterlockedExchange(&pDevice->InReadFailures, 0);
        if (InterlockedCompareExchange(&pDevice->InD0, 1, 1) && !pDevice->DisplayOff) {
            ElishSubmitInRead(device);
        }
    } else if (status != STATUS_CANCELLED) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "elish-keyboard: IN read isCmd=%d err=0x%08lX\n",
                   pDevice->IsCommandInterface, status);
    }
    /* MI_03 needs the same retry path as MI_02. Resume-time cancellation
     * or NOT_READY must not leave its notification pipe permanently idle. */
    if (!NT_SUCCESS(status) && pDevice->KeepAliveTimer &&
        InterlockedCompareExchange(&pDevice->InD0, 0, 0) && !pDevice->DisplayOff) {
        LONG failures = InterlockedIncrement(&pDevice->InReadFailures);
        WdfTimerStart(pDevice->KeepAliveTimer,
                      WDF_REL_TIMEOUT_IN_MS(failures <= 8 ? 250 : 3000));
    }
}

NTSTATUS
ElishKeyboardCreateDevice(
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDFDEVICE device;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    WDF_OBJECT_ATTRIBUTES objAttributes;
    WDF_TIMER_CONFIG timerConfig;
    WDF_WORKITEM_CONFIG workItemConfig;
    PDEVICE_CONTEXT pDevice = NULL;
    BOOLEAN isCmd = FALSE;
    BOOLEAN isNotify = FALSE;
    NTSTATUS status;

    PAGED_CODE();

    WdfFdoInitSetFilter(DeviceInit);
    ElishDetectInterfaceRole(DeviceInit, &isCmd, &isNotify);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDeviceD0Entry = ElishKeyboardEvtDeviceD0Entry;
    pnpPowerCallbacks.EvtDeviceD0Exit  = ElishKeyboardEvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPowerCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes, DEVICE_CONTEXT);
    deviceAttributes.EvtCleanupCallback = ElishKeyboardDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: WdfDeviceCreate failed 0x%08lX\n", status);
        return status;
    }

    pDevice = DeviceGetContext(device);
    RtlZeroMemory(pDevice, sizeof(*pDevice));
    pDevice->IsCommandInterface = isCmd;
    pDevice->IsNotifyInterface = isNotify;

    if (isCmd || isNotify) {
        WDF_OBJECT_ATTRIBUTES_INIT(&objAttributes);
        objAttributes.ParentObject = device;

        status = WdfRequestCreate(&objAttributes, WdfDeviceGetIoTarget(device), &pDevice->InReadRequest);
        if (!NT_SUCCESS(status)) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: WdfRequestCreate failed 0x%08lX\n", status);
            return status;
        }

        status = WdfMemoryCreatePreallocated(
            &objAttributes,
            &pDevice->InReadUrb,
            sizeof(pDevice->InReadUrb),
            &pDevice->InUrbMemory);
        if (!NT_SUCCESS(status)) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: WdfMemoryCreatePreallocated failed 0x%08lX\n", status);
            return status;
        }
    }

    if (isCmd || isNotify) {
        static const UCHAR query[8] = { 0x4E, 0x31, 0x80, 0x38, 0xA1, 0x01, 0x01, 0xDA };
        RtlCopyMemory(pDevice->QueryBuffer, query, sizeof(query));

        WDF_WORKITEM_CONFIG_INIT(&workItemConfig, ElishKeyboardKeepAliveWorkItem);
        workItemConfig.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&objAttributes);
        objAttributes.ParentObject = device;
        status = WdfWorkItemCreate(&workItemConfig, &objAttributes, &pDevice->KeepAliveWorkItem);
        if (!NT_SUCCESS(status)) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: WdfWorkItemCreate failed 0x%08lX\n", status);
            return status;
        }

        WDF_TIMER_CONFIG_INIT_PERIODIC(&timerConfig, ElishKeyboardKeepAliveTimer, 3000);
        timerConfig.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&objAttributes);
        objAttributes.ParentObject = device;
        status = WdfTimerCreate(&timerConfig, &objAttributes, &pDevice->KeepAliveTimer);
        if (!NT_SUCCESS(status)) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: WdfTimerCreate failed 0x%08lX\n", status);
            return status;
        }
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoInternalDeviceControl = OnInternalDeviceControl;

    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: WdfIoQueueCreate failed 0x%08lX\n", status);
        return status;
    }

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
               "elish-keyboard: AddDevice ok isCmd=%d isNotify=%d\n", isCmd, isNotify);
    if (isCmd || isNotify) {
        status = PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(device),
                    &ElishKeyboardDisplaySetting, ElishKeyboardDisplayChanged,
                    device, &pDevice->DisplayRegistration);
    }
    return status;
}

NTSTATUS
ElishKeyboardEvtDeviceD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PDEVICE_CONTEXT pDevice = DeviceGetContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    InterlockedExchange(&pDevice->InD0, 1);

    if (pDevice->IsCommandInterface || pDevice->IsNotifyInterface) {
        InterlockedExchange(&pDevice->RefreshGpio, 1);
        InterlockedExchange(&pDevice->InReadFailures, 0);
        /* Defer USB I/O until the lower stack has completed D0 entry. */
        if (pDevice->KeepAliveTimer && !pDevice->DisplayOff) {
            WdfTimerStart(pDevice->KeepAliveTimer, WDF_REL_TIMEOUT_IN_MS(50));
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS
ElishKeyboardEvtDeviceD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
    )
{
    PDEVICE_CONTEXT pDevice = DeviceGetContext(Device);
    UNREFERENCED_PARAMETER(TargetState);

    InterlockedExchange(&pDevice->InD0, 0);

    if (pDevice->IsCommandInterface || pDevice->IsNotifyInterface) {
        if (pDevice->KeepAliveTimer) {
            WdfTimerStop(pDevice->KeepAliveTimer, TRUE);
        }
    }
    if (pDevice->KeepAliveWorkItem) {
        WdfWorkItemFlush(pDevice->KeepAliveWorkItem);
    }
    if (pDevice->InReadRequest && InterlockedCompareExchange(&pDevice->InReadPending, 1, 1)) {
        WdfRequestCancelSentRequest(pDevice->InReadRequest);
    }
    return STATUS_SUCCESS;
}

VOID
ElishKeyboardKeepAliveTimer(
    _In_ WDFTIMER Timer
    )
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PDEVICE_CONTEXT pDevice = DeviceGetContext(device);

    if (pDevice->KeepAliveWorkItem && !pDevice->DisplayOff &&
        InterlockedCompareExchange(&pDevice->InD0, 1, 1)) {
        WdfWorkItemEnqueue(pDevice->KeepAliveWorkItem);
    }
}

VOID
ElishKeyboardKeepAliveWorkItem(
    _In_ WDFWORKITEM WorkItem
    )
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PDEVICE_CONTEXT pDevice = DeviceGetContext(device);
    WDFIOTARGET target = WdfDeviceGetIoTarget(device);
    WDF_REQUEST_SEND_OPTIONS opts;
    WDF_MEMORY_DESCRIPTOR urbDesc;
    URB urb;
    USBD_PIPE_HANDLE pipe;
    NTSTATUS status;

    if (!target || pDevice->DisplayOff || !InterlockedCompareExchange(&pDevice->InD0, 1, 1)) {
        return;
    }
    if (pDevice->IsCommandInterface) {
        LONG64 due = InterlockedCompareExchange64(&pDevice->ResetDue, 0, 0);
        if (due && (LONG64)KeQueryInterruptTime() >= due &&
            InterlockedCompareExchange64(&pDevice->ResetDue, 0, due) == due &&
            InterlockedCompareExchange(&ElishKeyboardResetActive, 1, 0) == 0) {
            status = ElishKeyboardResetMcu();
            ElishKeyboardTrace(L"reset.result", (ULONG)status);
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                "elish-keyboard: resume MCU reset status=%08lX\n", status);
            InterlockedExchange(&ElishKeyboardResetActive, 0);
            /* Reset can disconnect this instance. PnP may be waiting for
             * this work item: never send synchronous USB I/O after reset. */
            return;
        }
    }
    if (InterlockedExchange(&pDevice->RefreshGpio, 0) && pDevice->IsCommandInterface)
        ElishConfigureKeyboardGpio();

    if (InterlockedCompareExchange(&pDevice->InReadPending, 0, 0) == 0) {
        ElishSubmitInRead(device);
    }
    if (!pDevice->IsCommandInterface || pDevice->DisplayOff || !pDevice->InD0) return;

    pipe = (USBD_PIPE_HANDLE)InterlockedCompareExchangePointer((PVOID *)&pDevice->OutPipeHandle, NULL, NULL);
    if (!pipe) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: KeepAlive skipped (OutPipeHandle=NULL)\n");
        return;
    }

    RtlZeroMemory(&urb, sizeof(urb));
    UsbBuildInterruptOrBulkTransferRequest(
        &urb,
        sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
        pipe,
        pDevice->QueryBuffer,
        NULL,
        sizeof(pDevice->QueryBuffer),
        0, /* OUT transfer: must NOT pass USBD_SHORT_TRANSFER_OK */
        NULL);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&urbDesc, &urb, sizeof(urb));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(500));
    status = WdfIoTargetSendInternalIoctlOthersSynchronously(
        target,
        NULL,
        IOCTL_INTERNAL_USB_SUBMIT_URB,
        &urbDesc,
        NULL,
        NULL,
        &opts,
        NULL);
    if (!NT_SUCCESS(status)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "elish-keyboard: KeepAlive OUT err=0x%08lX\n", status);
    }
}

VOID
OnInternalDeviceControl(
    _In_ WDFQUEUE      Queue,
    _In_ WDFREQUEST    Request,
    _In_ size_t        OutputBufferLength,
    _In_ size_t        InputBufferLength,
    _In_ ULONG         IoControlCode
    )
{
    NTSTATUS status;
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PDEVICE_CONTEXT pDevice = DeviceGetContext(device);
    WDFIOTARGET Target = WdfDeviceGetIoTarget(device);
    BOOLEAN requestSent;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if ((pDevice->IsCommandInterface || pDevice->IsNotifyInterface) &&
        IoControlCode == IOCTL_INTERNAL_USB_SUBMIT_URB) {
        WdfRequestFormatRequestUsingCurrentType(Request);
        WdfRequestSetCompletionRoutine(Request, OnRequestCompletionRoutine, device);
        requestSent = WdfRequestSend(Request, Target, WDF_NO_SEND_OPTIONS);
    } else {
        WDF_REQUEST_SEND_OPTIONS options;
        WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
        requestSent = WdfRequestSend(Request, Target, &options);
    }

    if (!requestSent) {
        status = WdfRequestGetStatus(Request);
        WdfRequestComplete(Request, status);
    }
}

VOID
OnRequestCompletionRoutine(
    _In_ WDFREQUEST  Request,
    _In_ WDFIOTARGET  Target,
    _In_ PWDF_REQUEST_COMPLETION_PARAMS  Params,
    _In_ WDFCONTEXT  Context
    )
{
    NTSTATUS status = Params->IoStatus.Status;
    WDFDEVICE device = (WDFDEVICE)Context;
    PDEVICE_CONTEXT pDevice = DeviceGetContext(device);

    UNREFERENCED_PARAMETER(Target);

    if (NT_SUCCESS(status) && (pDevice->IsCommandInterface || pDevice->IsNotifyInterface)) {
        const PIRP pIrp = WdfRequestWdmGetIrp(Request);
        const PURB pUrb = pIrp ? (PURB)URB_FROM_IRP(pIrp) : NULL;
        if (pUrb &&
            (pUrb->UrbHeader.Function == URB_FUNCTION_SELECT_CONFIGURATION ||
             pUrb->UrbHeader.Function == URB_FUNCTION_SELECT_INTERFACE)) {
            PUSBD_INTERFACE_INFORMATION iface =
                (pUrb->UrbHeader.Function == URB_FUNCTION_SELECT_CONFIGURATION)
                ? &pUrb->UrbSelectConfiguration.Interface
                : &pUrb->UrbSelectInterface.Interface;
            for (ULONG i = 0; i < iface->NumberOfPipes; i++) {
                if (iface->Pipes[i].PipeHandle == NULL) {
                    continue;
                }
                if ((iface->Pipes[i].EndpointAddress & USB_ENDPOINT_DIRECTION_MASK) == 0) {
                    InterlockedExchangePointer((PVOID *)&pDevice->OutPipeHandle, iface->Pipes[i].PipeHandle);
                } else {
                    InterlockedExchangePointer((PVOID *)&pDevice->InPipeHandle, iface->Pipes[i].PipeHandle);
                }
            }
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                       "elish-keyboard: SELECT_CFG isCmd=%d out=%p in=%p\n",
                       pDevice->IsCommandInterface, pDevice->OutPipeHandle, pDevice->InPipeHandle);
            if (InterlockedCompareExchange(&pDevice->InD0, 1, 1) && !pDevice->DisplayOff) {
                if (pDevice->KeepAliveTimer) {
                    WdfTimerStart(pDevice->KeepAliveTimer, WDF_REL_TIMEOUT_IN_MS(50));
                }
            }
        }
    }

    WdfRequestComplete(Request, status);
}
