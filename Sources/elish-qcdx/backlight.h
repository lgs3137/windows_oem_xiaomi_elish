#pragma once
#include "../elish-backlight/elishbl_ioctl.h"
/* Shared KTZ8866 on both K81 panels. Keep SPB off the DXGK callback path. */
static volatile LONG g_Pct = 50, g_LightWant = 1;
static BOOLEAN g_PanelOk;
static KEVENT g_Kick;
static VOID PanelKick(VOID) { KeSetEvent(&g_Kick, IO_NO_INCREMENT, FALSE); }
#include "color_ramp.h"
static NTSTATUS PanelIo(BOOLEAN write) {
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\DosDevices\\ElishBacklight");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    ELISHBL_INFO info = {0}; ELISHBL_SET level = {0};
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(&h, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &io, IOCTL_ELISHBL_GET_INFO, NULL, 0, &info, sizeof info);
    if (NT_SUCCESS(st) && io.Information == sizeof info && info.MaxLevel > info.MinLevel && info.MaxLevel <= 2047) {
        ULONG span = info.MaxLevel - info.MinLevel;
        if (write) {
            /* elishbl normally handles GUID_CONSOLE_DISPLAY_STATE. Only drive
             * BL_EN here when the backlight driver has no power callback. */
            ULONG on = g_LightWant;
            if (!(info.State & ELISHBL_ST_DISPCTL) && !!(info.State & ELISHBL_ST_BL_EN) != on) {
                st = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &io, IOCTL_ELISHBL_SET_POWER, &on, sizeof on, NULL, 0);
            }
            if (!NT_SUCCESS(st) || !on) { ZwClose(h); return st; }
            level.Level = info.MinLevel + (span * g_Pct + 50) / 100;
            st = ZwDeviceIoControlFile(h, NULL, NULL, NULL, &io, IOCTL_ELISHBL_SET_LEVEL, &level, sizeof level, NULL, 0);
        } else if (info.Level <= info.MaxLevel) {
            g_Pct = (max(info.Level, info.MinLevel) - info.MinLevel) * 100 / span;
        }
    } else if (NT_SUCCESS(st)) st = STATUS_DEVICE_DATA_ERROR;
    ZwClose(h); return st;
}
static VOID PanelThread(PVOID arg) {
    UNREFERENCED_PARAMETER(arg);
    for (;;) {
        KeWaitForSingleObject(&g_Kick, Executive, KernelMode, FALSE, NULL);
        NTSTATUS st = PanelIo(TRUE);
        if (!NT_SUCCESS(st)) L("elishbl failed %08x", st);
    }
}
static VOID PanelStart(VOID) {
    HANDLE h;
    if (g_PanelOk) return;
    KeInitializeEvent(&g_Kick, SynchronizationEvent, FALSE);
    PanelIo(FALSE);
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, PanelThread, NULL))) {
        ZwClose(h); g_PanelOk = TRUE;
    }
}
