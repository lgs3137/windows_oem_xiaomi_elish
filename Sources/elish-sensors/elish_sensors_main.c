/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Xiaomi Pad 5 Pro (elish) SLPI Sensor Hub Stage 1 Driver (elish-sensors.sys) */

#include <ntifs.h>
#include "elish_sensors.h"
#include <wdf.h>
#include "lid/elish_lid.h"

static HANDLE g_LogHandle = NULL;

void elish_log_init(void)
{
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    RtlInitUnicodeString(&path, L"\\SystemRoot\\Temp\\elish-sensors.log");
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    ZwCreateFile(&g_LogHandle, FILE_GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
                 FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                 FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH, NULL, 0);
}

void elish_log_close(void)
{
    if (g_LogHandle) { ZwClose(g_LogHandle); g_LogHandle = NULL; }
}

void elish_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int len = 0;
    va_start(ap, fmt);
    const char *p = fmt;
    while (*p && len < (int)sizeof(buf) - 2) {
        if (*p == '%' && p[1]) {
            p++;
            int is_ll = 0;
            if (*p == 'l' && p[1] == 'l') { is_ll = 1; p += 2; }
            if (*p == 's') {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                while (*s && len < (int)sizeof(buf) - 2) buf[len++] = *s++;
            } else if (*p == 'u' || *p == 'd') {
                int is_signed = (*p == 'd');
                long long v = is_ll ? va_arg(ap, long long) : (is_signed ? (long long)va_arg(ap, int) : (long long)va_arg(ap, unsigned int));
                if (is_signed && v < 0) { buf[len++] = '-'; v = -v; }
                char tmp[24]; int n = 0;
                unsigned long long uv = (unsigned long long)v;
                do { tmp[n++] = (char)('0' + (uv % 10)); uv /= 10; } while (uv && n < 24);
                while (n-- > 0 && len < (int)sizeof(buf) - 2) buf[len++] = tmp[n];
            } else if (*p == 'x' || *p == 'X') {
                unsigned long long v = is_ll ? va_arg(ap, unsigned long long) : (unsigned long long)va_arg(ap, unsigned int);
                const char *hex = (*p == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
                char tmp[20]; int n = 0;
                do { tmp[n++] = hex[v & 0xF]; v >>= 4; } while (v && n < 20);
                while (n-- > 0 && len < (int)sizeof(buf) - 2) buf[len++] = tmp[n];
            } else {
                buf[len++] = *p;
            }
            p++;
        } else {
            buf[len++] = *p++;
        }
    }
    va_end(ap);
    buf[len] = '\0';
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "elish-sns: %s", buf);
    if (g_LogHandle && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        IO_STATUS_BLOCK iosb;
        ZwWriteFile(g_LogHandle, NULL, NULL, NULL, &iosb, buf, (ULONG)len, NULL, NULL);
    }
}

u8 *elish_load_fw(const char *name, u32 *out_size)
{
    WCHAR wpath[160];
    const WCHAR *prefix = L"\\SystemRoot\\System32\\drivers\\elish-sensors\\";
    u32 idx = 0;
    while (prefix[idx]) { wpath[idx] = prefix[idx]; idx++; }
    for (u32 i = 0; name[i] && idx < 158; i++) wpath[idx++] = (WCHAR)name[i];
    wpath[idx] = 0;

    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    FILE_STANDARD_INFORMATION fsi;
    *out_size = 0;

    RtlInitUnicodeString(&path, wpath);
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(&h, FILE_GENERIC_READ | SYNCHRONIZE, &oa, &iosb, NULL,
                               FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) return NULL;

    st = ZwQueryInformationFile(h, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > 8 * 1024 * 1024) {
        ZwClose(h); return NULL;
    }
    u32 sz = (u32)fsi.EndOfFile.QuadPart;
    u8 *buf = (u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sz, ELISH_TAG);
    if (!buf) { ZwClose(h); return NULL; }
    st = ZwReadFile(h, NULL, NULL, NULL, &iosb, buf, sz, NULL, NULL);
    ZwClose(h);
    if (!NT_SUCCESS(st) || iosb.Information != sz) {
        ExFreePoolWithTag(buf, ELISH_TAG);
        return NULL;
    }
    *out_size = sz;
    return buf;
}

void elish_free_fw(u8 *buf)
{
    if (buf) ExFreePoolWithTag(buf, ELISH_TAG);
}

static volatile BOOLEAN g_StopThread = FALSE;
static HANDLE g_WorkerThread = NULL;
static KEVENT g_WorkerWake;
static volatile LONG g_DisplayOff;
static PVOID g_DisplayCallback;
static const GUID g_DisplaySetting = {0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};

static NTSTATUS SensorDisplayChanged(LPCGUID setting, PVOID value, ULONG size, PVOID context)
{
    UNREFERENCED_PARAMETER(setting); UNREFERENCED_PARAMETER(context);
    if (value && size == sizeof(ULONG)) {
        InterlockedExchange(&g_DisplayOff, *(ULONG *)value == 0);
        KeSetEvent(&g_WorkerWake, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

static VOID SensorWorkerThread(PVOID Context)
{
    ELISH_LID *lid = ElishLid((WDFDEVICE)Context);

    /* Wait briefly so elish-audio ADSP boot finishes QMP/RPMh first */
    elish_sleep_ms(1500);

    elish_sns_init();
    elish_slpi_set_qrtr_rx(elish_sns_on_qrtr);
    elish_slpi_set_fastrpc_rx(elish_fastrpc_on_rx);
    if (!elish_slpi_start()) {
        elish_log("slpi: elish_slpi_start FAILED\n");
        while (!g_StopThread && lid->Pin) {
            elish_lid_tick(lid);
            elish_sleep_ms(40);
        }
        PsTerminateSystemThread(STATUS_SUCCESS);
        return;
    }

    elish_sns_publish_tftp();
    elish_log("slpi: worker thread pumping QRTR + FastRPC + QMI sensors...\n");

    while (!g_StopThread) {
        elish_sns_set_display(!g_DisplayOff);
        elish_slpi_pump();
        elish_fastrpc_try_start();
        elish_sns_tick();
        elish_lid_tick(lid);
        /* The legacy Hall path has no IRQ: retain opening detection while
         * reducing screen-off MMIO/DSP polling from 25Hz to 5Hz. Two stable
         * samples wake within about 400ms. Awake debounce remains unchanged.
         * ACPI Hall firmware permits a slower non-wakeup DSP pump. */
        LARGE_INTEGER delay;
        delay.QuadPart = -10000LL * (g_DisplayOff ? (lid->Pin ? 200 : 500) : 10);
        KeWaitForSingleObject(&g_WorkerWake, Executive, KernelMode, FALSE, &delay);
    }

    elish_log("slpi: worker thread stopping\n");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS EvtDevicePrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);

    elish_log_init();
    elish_log("=== elish-sensors.sys v1.0.0.15 PrepareHardware (SLPI + Hall lid) ===\n");

    elish_lid_prepare(Device);
    elish_hid_init(Device);

    g_StopThread = FALSE;
    g_DisplayOff = 0;
    KeInitializeEvent(&g_WorkerWake, SynchronizationEvent, FALSE);
    PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device), &g_DisplaySetting,
                                  SensorDisplayChanged, NULL, &g_DisplayCallback);
    NTSTATUS st = PsCreateSystemThread(&g_WorkerThread, SYNCHRONIZE, NULL, NULL, NULL, SensorWorkerThread, Device);
    if (!NT_SUCCESS(st)) {
        if (g_DisplayCallback) { PoUnregisterPowerSettingCallback(g_DisplayCallback); g_DisplayCallback = NULL; }
        g_WorkerThread = NULL;
        elish_log("slpi: PsCreateSystemThread failed 0x%x\n", (u32)st);
        return st;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Translated);
    g_StopThread = TRUE;
    if (g_DisplayCallback) { PoUnregisterPowerSettingCallback(g_DisplayCallback); g_DisplayCallback = NULL; }
    KeSetEvent(&g_WorkerWake, IO_NO_INCREMENT, FALSE);
    if (g_WorkerThread) {
        ZwWaitForSingleObject(g_WorkerThread, FALSE, NULL);
        ZwClose(g_WorkerThread);
        g_WorkerThread = NULL;
    }
    elish_lid_release(Device);
    elish_hid_stop();
    elish_fastrpc_stop();
    elish_slpi_stop();
    elish_log_close();
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnp.EvtDeviceD0Entry = ElishLidD0Entry;
    pnp.EvtDeviceD0Exit = ElishLidD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDFDEVICE dev = NULL;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, ELISH_LID);
    NTSTATUS status = WdfDeviceCreate(&DeviceInit, &attributes, &dev);
    if (!NT_SUCCESS(status)) return status;
    return elish_lid_create(dev);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
