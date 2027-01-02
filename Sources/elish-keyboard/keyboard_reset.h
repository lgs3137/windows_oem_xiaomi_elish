/* DTS: keyboard reset GPIO141 (west), VDD GPIO127 (south).
 * Only pulse an existing GPIO output with no enabled interrupt owner. */
#pragma once
static NTSTATUS ElishKeyboardResetMcu(VOID)
{
    PHYSICAL_ADDRESS address;
    PUCHAR pin, vdd;
    ULONG cfg, io, irq, powerCfg, powerIo;
    LARGE_INTEGER delay;
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    address.QuadPart = 0x0f18d000ull;
    pin = MmMapIoSpaceEx(address, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!pin) return STATUS_INSUFFICIENT_RESOURCES;
    address.QuadPart = 0x0f57f000ull;
    vdd = MmMapIoSpaceEx(address, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!vdd) { MmUnmapIoSpace(pin, PAGE_SIZE); return STATUS_INSUFFICIENT_RESOURCES; }
    cfg = READ_REGISTER_ULONG((PULONG)pin);
    io = READ_REGISTER_ULONG((PULONG)(pin + 4));
    irq = READ_REGISTER_ULONG((PULONG)(pin + 8));
    powerCfg = READ_REGISTER_ULONG((PULONG)vdd);
    powerIo = READ_REGISTER_ULONG((PULONG)(vdd + 4));
    ElishKeyboardTrace(L"reset.gpio141.cfg", cfg);
    ElishKeyboardTrace(L"reset.gpio141.io", io);
    ElishKeyboardTrace(L"reset.gpio141.irq", irq);
    ElishKeyboardTrace(L"reset.gpio127.cfg", powerCfg);
    ElishKeyboardTrace(L"reset.gpio127.io", powerIo);
    if (cfg != MAXULONG && io != MAXULONG && irq != MAXULONG &&
        powerCfg != MAXULONG && powerIo != MAXULONG &&
        (cfg & 0x23cu) == 0x200u && !(irq & 1u) && (io & 2u) &&
        (powerCfg & 0x23cu) == 0x200u && (powerIo & 2u)) {
        WRITE_REGISTER_ULONG((PULONG)(pin + 4), io & ~2u);
        (VOID)READ_REGISTER_ULONG((PULONG)(pin + 4));
        delay.QuadPart = -1500000; /* 150ms, as in local Linux recovery. */
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
        /* Always release reset, including a concurrent display-off/D0Exit. */
        WRITE_REGISTER_ULONG((PULONG)(pin + 4), io);
        status = (READ_REGISTER_ULONG((PULONG)(pin + 4)) & 2u)
            ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
    }
    MmUnmapIoSpace(vdd, PAGE_SIZE);
    MmUnmapIoSpace(pin, PAGE_SIZE);
    return status;
}
