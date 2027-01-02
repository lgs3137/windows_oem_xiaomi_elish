/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Legacy ELSN has no interrupt resources. Use the existing SLPI pump only
 * while awake. Firmware with ELISHLID owns the switch, including S0 wake. */
#include "../elish_sensors.h"
#include <wdf.h>
#include <acpiioct.h>
#include <initguid.h>
#include <poclass.h>
#include "elish_lid.h"

#define LID_GPIO (0x0F900000ull + 110 * 0x1000ull)
#define PIN_MUX_OR_OUTPUT (0x3cu | (1u << 9))
#define SAMPLE_US 40000ull
#define STABLE_US 80000ull

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL LidControl;

static void LidControl(WDFQUEUE queue, WDFREQUEST request, size_t outSize,
                       size_t inSize, ULONG code)
{
    ELISH_LID *lid = ElishLid(WdfIoQueueGetDevice(queue));
    ULONG *result;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(inSize);
    UNREFERENCED_PARAMETER(outSize);
    if (!lid->Pin || (code != IOCTL_GET_SYS_BUTTON_CAPS &&
        code != IOCTL_GET_SYS_BUTTON_EVENT && code != IOCTL_QUERY_LID)) {
        WdfRequestComplete(request, STATUS_NOT_SUPPORTED);
        return;
    }
    status = WdfRequestRetrieveOutputBuffer(request, sizeof(*result), (PVOID *)&result, NULL);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(request, status);
        return;
    }
    if (code == IOCTL_GET_SYS_BUTTON_EVENT) {
        // The framework owns cancellation while the power manager waits.
        InterlockedIncrement(&lid->EventReads);
        status = WdfRequestForwardToIoQueue(request, lid->Events);
        if (!NT_SUCCESS(status)) WdfRequestComplete(request, status);
        return;
    }
    if (code == IOCTL_GET_SYS_BUTTON_CAPS) {
        InterlockedIncrement(&lid->CapsReads);
        *result = SYS_BUTTON_LID;
    } else {
        *result = (ULONG)InterlockedCompareExchange(&lid->Open, 0, 0);
    }
    WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, sizeof(*result));
}

NTSTATUS elish_lid_create(WDFDEVICE device)
{
    WDF_IO_QUEUE_CONFIG config;
    ELISH_LID *lid = ElishLid(device);
    WDF_IO_QUEUE_CONFIG_INIT(&config, WdfIoQueueDispatchManual);
    config.PowerManaged = WdfFalse;
    NTSTATUS status = WdfIoQueueCreate(device, &config, WDF_NO_OBJECT_ATTRIBUTES, &lid->Events);
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&config, WdfIoQueueDispatchParallel);
    config.EvtIoDeviceControl = LidControl;
    return WdfIoQueueCreate(device, &config, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

void elish_lid_prepare(WDFDEVICE device)
{
    ELISH_LID *lid = ElishLid(device);
    ACPI_EVAL_INPUT_BUFFER input = {0};
    ACPI_EVAL_OUTPUT_BUFFER output = {0};
    WDF_MEMORY_DESCRIPTOR inDesc, outDesc;
    input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(input.MethodName, "HLID", 4);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &input, sizeof(input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, &output, sizeof(output));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(device),
        NULL, IOCTL_ACPI_EVAL_METHOD, &inDesc, &outDesc, NULL, NULL);
    if (NT_SUCCESS(status)) {
        if (output.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || output.Count != 1 ||
            output.Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER) return;
        if (output.Argument[0].Argument) {
            elish_log("lid: HLID=1, ACPI LID0 owns GPIO110\n");
            return;
        }
    } else if (status != STATUS_OBJECT_NAME_NOT_FOUND && status != STATUS_NOT_FOUND) {
        elish_log("lid: HLID query failed st=0x%x, disabled\n", (u32)status);
        return;
    }
    lid->Pin = elish_map_io(LID_GPIO, PAGE_SIZE, FALSE);
    if (!lid->Pin) return;
    ULONG cfg = elish_rd32(lid->Pin, 0);
    ULONG io = elish_rd32(lid->Pin, 4);
    elish_log("lid: legacy HLID=0x%x GPIO110 cfg=0x%x io=0x%x\n", (u32)status, cfg, io);
    if ((cfg & PIN_MUX_OR_OUTPUT) || io == MAXULONG) goto disable;
    // Do not reprogram TLMM. Treat boot with the cover closed as unarmed.
    lid->Open = 1;
    lid->Armed = FALSE;
    lid->Since = lid->Next = 0;
    lid->Pending = 0;
    if (!lid->Registered) {
        status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVICE_SYS_BUTTON, NULL);
        if (!NT_SUCCESS(status)) goto disable;
        lid->Registered = TRUE;
        status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVICE_LID, NULL);
        if (!NT_SUCCESS(status)) elish_log("lid: query interface st=0x%x\n", (u32)status);
    }
    WdfIoQueueStart(lid->Events);
    return;
disable:
    elish_log("lid: input unavailable, disabled st=0x%x\n", (u32)status);
    elish_lid_release(device);
}

void elish_lid_release(WDFDEVICE device)
{
    ELISH_LID *lid = ElishLid(device);
    WdfIoQueuePurgeSynchronously(lid->Events);
    elish_unmap_io(lid->Pin, PAGE_SIZE);
    lid->Pin = NULL;
}

NTSTATUS ElishLidD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    InterlockedExchange(&ElishLid(device)->InD0, 1);
    return STATUS_SUCCESS;
}

NTSTATUS ElishLidD0Exit(WDFDEVICE device, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    InterlockedExchange(&ElishLid(device)->InD0, 0);
    return STATUS_SUCCESS;
}

// Single producer, including initial state. Never queue a stale close if
// the lid has reopened before Windows has posted its next event request.
void elish_lid_tick(ELISH_LID *lid)
{
    WDFREQUEST request;
    ULONG *out;
    if (!lid->Pin || !lid->InD0) return;
    ULONGLONG now = elish_now_us();
    if (now < lid->Next) return;
    if (now > lid->Next + 250000) lid->Since = 0;
    lid->Next = now + SAMPLE_US;
    ULONG io = elish_rd32(lid->Pin, 4);
    if (io == MAXULONG || (elish_rd32(lid->Pin, 0) & PIN_MUX_OR_OUTPUT)) {
        lid->Since = 0;
        return;
    }
    BOOLEAN open = (BOOLEAN)(io & 1);
    if (!lid->Since || lid->Candidate != open) {
        lid->Candidate = open;
        lid->Since = now;
        return;
    }
    if (now - lid->Since < STABLE_US) return;
    if (!lid->Armed) {
        if (!open) return;
        lid->Armed = TRUE;
        lid->Pending = SYS_BUTTON_LID | SYS_BUTTON_LID_OPEN | SYS_BUTTON_LID_INITIAL;
    } else if (lid->Open != open) {
        InterlockedExchange(&lid->Open, open);
        lid->Pending = SYS_BUTTON_LID | SYS_BUTTON_LID_CHANGED |
                       (open ? SYS_BUTTON_LID_OPEN : SYS_BUTTON_LID_CLOSED);
        elish_log("lid: GPIO110 %s t=%llu us\n", open ? "open" : "closed", now);
    }
    if (!lid->Pending || !NT_SUCCESS(WdfIoQueueRetrieveNextRequest(lid->Events, &request))) return;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(request, sizeof(*out), (PVOID *)&out, NULL);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(request, status);
        return;
    }
    *out = lid->Pending;
    elish_log("lid: event=0x%x caps=%u requests=%u\n", lid->Pending,
              (u32)lid->CapsReads, (u32)lid->EventReads);
    lid->Pending = 0;
    WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, sizeof(*out));
}
