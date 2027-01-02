/* SM8250 DPU6: Linux catalog offsets are relative to MDP at MDSS+0x1000.
 * DSI0 INTF1 is MDSS+0x6b800; DSI1 INTF2 is MDSS+0x6c000.
 * Keep DSI/PHY/panel programming intact; only stop continuous DPU fetch.
 * See drivers/gpu/drm/msm/disp/dpu1/{catalog/dpu_6_0_sm8250.h,dpu_hw_intf.c}. */
#pragma once
static const ULONG g_ScanIntf[2] = {0x6b800u, 0x6c000u};
static BOOLEAN g_ScanPaused;
static ULONG g_ScanSaved[2];

/* Also used by the nonblocking crash/POST ownership path. */
static VOID ScanResume(ELISH_DPU *d)
{
    if (!g_ScanPaused) return;
    /* Slave before master, matching the dual-DSI start order. */
    RegW(d->Mdss, g_ScanIntf[1], g_ScanSaved[1]);
    RegW(d->Mdss, g_ScanIntf[0], g_ScanSaved[0]);
    __dsb(_ARM64_BARRIER_SY);
    g_ScanPaused = FALSE;
}

/* PASSIVE_LEVEL, after Windows has removed the active VidPn paths.
 * Timing enable is double buffered. Allow more than two 120Hz frames before
 * checking that both counters stopped; restore immediately on failure. */
static NTSTATUS ScanPause(ELISH_DPU *d)
{
    ULONG a[2], b[2], active = 0; LARGE_INTEGER delay;
    if (g_ScanPaused) return STATUS_SUCCESS;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    for (ULONG i = 0; i < 2; ++i) {
        g_ScanSaved[i] = RegR(d->Mdss, g_ScanIntf[i]);
        if (g_ScanSaved[i] > 1u) return STATUS_NOT_SUPPORTED;
        active |= g_ScanSaved[i];
    }
    if (!active) return STATUS_NOT_SUPPORTED;
    RegW(d->Mdss, g_ScanIntf[0], 0);
    RegW(d->Mdss, g_ScanIntf[1], 0);
    __dsb(_ARM64_BARRIER_SY);
    g_ScanPaused = TRUE;
    delay.QuadPart = -250000;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    for (ULONG i = 0; i < 2; ++i) a[i] = RegR(d->Mdss, g_ScanIntf[i] + 0xac);
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    for (ULONG i = 0; i < 2; ++i) b[i] = RegR(d->Mdss, g_ScanIntf[i] + 0xac);
    if ((g_ScanSaved[0] && a[0] != b[0]) || (g_ScanSaved[1] && a[1] != b[1])) {
        ScanResume(d);
        return STATUS_IO_TIMEOUT;
    }
    return STATUS_SUCCESS;
}
