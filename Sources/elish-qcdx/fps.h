/* Read-only umi FPS counters, adapted to elish. No register or memory writes.
 * This owns a separate driver object; never alter dxgkrnl's dispatch table. */
static NTSTATUS FpsIrp(PDEVICE_OBJECT device, PIRP irp)
{
    UNREFERENCED_PARAMETER(device);
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR length = 0;
    if (stack->MajorFunction == IRP_MJ_READ) {
        struct { ULONG Flips, Vsyncs; LONG64 Qpc; } value = {
            (ULONG)InterlockedCompareExchange(&g_Flips, 0, 0),
            (ULONG)InterlockedCompareExchange(&g_Ticks, 0, 0),
            KeQueryPerformanceCounter(NULL).QuadPart};
        if (stack->Parameters.Read.Length < sizeof value || !irp->AssociatedIrp.SystemBuffer)
            status = STATUS_BUFFER_TOO_SMALL;
        else {
            RtlCopyMemory(irp->AssociatedIrp.SystemBuffer, &value, sizeof value);
            length = sizeof value;
        }
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = length;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}
static NTSTATUS FpsDriver(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    UNREFERENCED_PARAMETER(registry);
    UNICODE_STRING name, link;
    PDEVICE_OBJECT device;
    RtlInitUnicodeString(&name, L"\\Device\\ElishFps");
    RtlInitUnicodeString(&link, L"\\DosDevices\\ElishFps");
    NTSTATUS status = IoCreateDevice(driver, 0, &name, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &device);
    if (!NT_SUCCESS(status)) return status;
    device->Flags |= DO_BUFFERED_IO;
    driver->MajorFunction[IRP_MJ_CREATE] = driver->MajorFunction[IRP_MJ_CLOSE] =
        driver->MajorFunction[IRP_MJ_READ] = FpsIrp;
    status = IoCreateSymbolicLink(&link, &name);
    if (!NT_SUCCESS(status)) { IoDeleteDevice(device); return status; }
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
