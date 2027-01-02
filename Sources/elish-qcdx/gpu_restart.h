/* Adapted from umi 3876d64, umi-display.c. See UPSTREAM-LICENSE.md. */
/* Stages of the GPU (re)start: merge_pe.py puts these functions in place of the driver's own calls. The line is on the disk before the
 * stage runs. */
static VOID Stage(const char *n, PUCHAR dev)
{
    LARGE_INTEGER t;
    L("  start: %s (flag %x)", n, *(ULONG *)(dev + 0x1520));
    if (!(*(ULONG *)(dev + 0x1520) & 8) || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    t.QuadPart = -400000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

/* ---- GPU speed ----
 * Qualcomm's driver can ask the power controller for another speed step (0x358D08), but on this phone nothing did so after the start. This thread
 * measures how busy the GPU is and asks. The power controller sets the voltage along (measured: 548 mV at 305 MHz, 688 mV at 587 MHz).
 * Fields of the adapter: +0x1950 mutex and +0x13F0 "stopped", both used by Qualcomm's start and stop, so the registers are only read while the power
 * controller is on. */
#define DEV32(o) (*(volatile ULONG *)(dev + (o)))
static PUCHAR volatile g_Adapter;

/* ElishGpuStep is refreshed once per second while awake. 254 = measure only. */
static ULONG g_Step;
static ULONG SpeedSetting(PUNICODE_STRING g_Reg)
{
    
    UNICODE_STRING v;
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    ULONG b[8], got, n = 255; /* automatic */
    PKEY_VALUE_PARTIAL_INFORMATION i = (PVOID)b;
    RtlInitUnicodeString(&v, L"ElishGpuStep");
    InitializeObjectAttributes(&oa, g_Reg, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_READ, &oa))) {
        if (NT_SUCCESS(ZwQueryValueKey(h, &v, KeyValuePartialInformation, i, sizeof b, &got)) && i->Type == REG_DWORD && i->DataLength == sizeof n)
            n = *(ULONG *)i->Data;
        ZwClose(h);
    }
    return n;
}

#include "speed_policy.h"
static VOID SpeedStandby(PUCHAR dev, ULONG n, ULONG least,
    ULONG(*ask)(PUCHAR, ULONG, ULONG, ULONG, ULONG))
{
    ULONG cur, cx, bw;
    BOOLEAN on;
    /* Reuse the validated active-work floor (>=300MHz), never the off/idle
     * table entries. Fixed-step and measurement settings retain their meaning. */
    if (g_Step != 255 || least >= n || !g_DisplayOff || !g_Started) return;
    KeWaitForSingleObject(dev + 0x1950, Executive, KernelMode, FALSE, NULL);
    on = !DEV32(0x13F0);
    cur = DEV32(0x1988); cx = DEV32(0x198C); bw = DEV32(0x1990);
    KeReleaseMutex((PKMUTEX)(dev + 0x1950), FALSE);
    /* ask owns its own power serialization, just as in the awake governor.
     * Do not hold Qualcomm's power mutex recursively across that call. */
    if (on && g_DisplayOff && g_Started && cur < n && cur > least) {
        ULONG result = ask(dev, least, cx, bw, 0);
        L("speed: standby step %u -> %u result=%u", cur, least, result);
    }
}

static VOID SpeedThread(PVOID c)
{
    PUCHAR img = c, dev = g_Adapter;
    ULONG(*ask)(PUCHAR, ULONG, ULONG, ULONG, ULONG) = (PVOID)(img + 0x358D08);
    PHYSICAL_ADDRESS pa;
    LARGE_INTEGER t;
    ULONG i, n, set = g_Step, low = 0, votes = 0, f[16];
    ULONG64 last = 0, sum = 0, span = 0, idleLooked=0;
    ULONG idleSamples=0,idleOff=0,idleSeen=0;
    LONG64 q0 = 0, checked = 0, said = 0;
    ULONG64 rsum = 0, rspan = 0;
    UNICODE_STRING settings = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\QCDX");
    SPEED_ANIMATION animation = {0};
    animation.SeenFlips = (ULONG)g_Flips;
    animation.Window = KeQueryPerformanceCounter(NULL).QuadPart;
    t.QuadPart = -50000000;
    KeDelayExecutionThread(KernelMode, FALSE, &t); /* 5 s: let the start finish */
    pa.QuadPart = 0x3D7E000;
    PUCHAR gmu = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!gmu)
        PsTerminateSystemThread(STATUS_INSUFFICIENT_RESOURCES);
    pa.QuadPart = 0x03D90000;
    PUCHAR pll = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    ULONG lastReported = 0, reports = 0;
    n = DEV32(0x17CC);
    if (n > 16)
        n = 16;
    ULONG least = n; /* slowest step for work; the ones below are off and the idle clock */
    for (i = 0; i < n; ++i) {
        f[i] = DEV32(DEV32(0x1070) & 0x800 ? 0x17E8 + 12 * i : 0x17E4 + 8 * i); /* same choice as Qualcomm's function */
        if (f[i] >= 300000 && least == n)
            least = i;
        L("speed: step %u = %u kHz", i, f[i]);
    }
    L("speed: count %u, now %u, min %u/%u, cx %x bw %x, flags %x, counter %x sel %x", n, DEV32(0x1988), DEV32(0x194C), DEV32(0x1380),
      DEV32(0x198C), DEV32(0x1990), DEV32(0x1070), RegR(gmu, 0x100), RegR(gmu, 0x104));
    for (;;) {
        if (g_DisplayOff) {
            SpeedStandby(dev, n, least, ask);
            last = 0; q0 = 0; sum = span = 0; low = 0;
            rsum = rspan = 0; animation.BoostEnd = 0; animation.WindowFlips = 0;
            animation.SeenFlips = (ULONG)g_Flips;
            animation.Window = KeQueryPerformanceCounter(NULL).QuadPart;
            KeWaitForSingleObject(&g_SpeedWake, Executive, KernelMode, FALSE, NULL);
            /* No registry polling or animation boost while the display sleeps. */
            animation.Window = KeQueryPerformanceCounter(NULL).QuadPart;
            animation.SeenFlips = (ULONG)g_Flips;
            continue;
        }
        t.QuadPart = g_VsyncOn ? -150000 : -2000000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        if (!g_Started || g_DisplayOff)
            continue;
        ULONG64 busy = 0;
        BOOLEAN on;
        KeWaitForSingleObject(dev + 0x1950, Executive, KernelMode, FALSE, NULL);
        on = !g_DisplayOff && !DEV32(0x13F0);
        LONG64 q = KeQueryPerformanceCounter(NULL).QuadPart;
        if (on) {
            ULONG h, l;
            do {
                h = RegR(gmu, 0x114);
                l = RegR(gmu, 0x110);
            } while (h != RegR(gmu, 0x114));
            busy = (ULONG64)h << 32 | l;
        }
        /* The vendor performance query keeps returning the boot step (441600).
         * Sample the active PLL0 under the power lock, at half the Fabia VCO.
         * Reject a torn read or a PLL in transition. Retain the GMU step as
         * fallback if the loop is unlocked or inaccessible. */
        ULONG step = DEV32(0x1988), actual = 0, nominal = on && step < n ? f[step] : 0;
        if (nominal && pll && (RegR(pll, 0) & 0x80000001u) == 0x80000001u) {
            ULONG l = RegR(pll, 4) & 65535u, alpha = RegR(pll, 0x40) & 65535u;
            ULONG rate = (ULONG)((9600ull * (65536ull * l + alpha) + 32768) >> 16);
            if (l == (RegR(pll, 4) & 65535u) && alpha == (RegR(pll, 0x40) & 65535u) &&
                rate >= 300000 && rate <= 671000) actual = rate;
        }
        if (on) { ULONG status=RegR(gmu,0x340); ++idleSamples; idleSeen|=status; if (status&0xc0) ++idleOff; }
        KeReleaseMutex((PKMUTEX)(dev + 0x1950), FALSE);
        if ((ULONG64)(q-idleLooked)>60ull*g_Qf && idleSamples) {
            L("idle: off in %u of %u looks, status bits %x",idleOff,idleSamples,idleSeen);
            idleLooked=q; idleSamples=idleOff=idleSeen=0;
        }
        ULONG khz = actual ? actual : nominal;
        InterlockedExchange(&g_CoreKHz, (LONG)khz);
        if (khz != lastReported && (reports < 24 || (khz >= 660000 && reports < 48))) {
            L("speed: step %u target=%u PLL0=%u kHz", step, nominal, actual);
            ++reports;
        }
        lastReported = khz;
        if (q - checked > g_Qf) {
            checked = q;
            g_Step = set = SpeedSetting(&settings);
        }
        BOOLEAN boost = SpeedAnimation(&animation, q, (ULONG)g_Flips);
        if (!on) {
            last = 0;
            continue;
        }
        if (last && busy >= last && q > q0) {
            ULONG64 us = (ULONG64)(q - q0) * 1000000 / g_Qf, b = (busy - last) * 10 / 192;
            ULONG load = us ? (ULONG)(b * 100 / us) : 0, cur = DEV32(0x1988), want = cur;
            sum += b;
            span += us;
            rsum += b; rspan += us;
            if (q - said > 5 * g_Qf && rspan) {
                if (rsum * 20 > rspan)
                    L("speed: busy %u%% at step %u, setting %u", (ULONG)(rsum * 100 / rspan), cur, set);
                rsum = rspan = 0; said = q;
            }
            want = SpeedChoose(n, least, cur, load, set, boost, f, &low);
            if (want != cur) {
                ULONG r = ask(dev, want, DEV32(0x198C), DEV32(0x1990), 0);
                if (++votes <= 10 || !r)
                    L("speed: step %u -> %u at %u%% -> %u", cur, want, load, r);
            }
            if (span > 600000000) { /* every 10 minutes */
                L("speed: load %u%%, step %u, %u changes", (ULONG)(sum * 100 / span), DEV32(0x1988), votes);
                sum = span = 0;
            }
        }
        last = busy;
        q0 = q;
    }
}

#define STAGE(rva, name)                                                                     \
    __declspec(dllexport) ULONG64 S_##rva(PUCHAR dev, ULONG64 a, ULONG64 b, ULONG64 c)        \
    {                                                                                         \
        PUCHAR img = g_Img;                         \
        Stage(name, dev);                                                                     \
        return ((ULONG64(*)(PUCHAR, ULONG64, ULONG64, ULONG64))(img + 0x##rva))(dev, a, b, c); \
    }

STAGE(34EAF0, "register protection")
STAGE(34E550, "command processor")
STAGE(350FB0, "interrupts")
STAGE(34C260, "queues")
STAGE(353670, "memory registers")

/* The security firmware starts the GPU's security program (image 13) once, at the first start. After a reset it is still there, as on Android
 * (zap_loaded in adreno_a6xx.c). */
__declspec(dllexport) VOID S_Secure(PUCHAR dev)
{
    static BOOLEAN done;
    Stage(done ? "GPU registers" : "security program", dev);
    if (!g_Adapter) {
        HANDLE h;
        g_Adapter = dev;
        if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, SpeedThread, g_Img)))
            ZwClose(h);
    }
    if (done)
        return;
    register ULONG64 x0 __asm__("x0") = 0x42000205, x1 __asm__("x1") = 1, x2 __asm__("x2") = 13, x3 __asm__("x3") = 0,
                     x4 __asm__("x4") = 0, x5 __asm__("x5") = 0, x6 __asm__("x6") = 0;
    /* 1 = interrupted: called again with every register as the firmware left it (x6 is its session number) */
    __asm__ volatile("1: smc #0\n cmp x0, #1\n b.eq 1b"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6)
                     :
                     : "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "cc", "memory");
    L("  start: security program -> %x", (ULONG)x0);
    done = TRUE;
}

/* Records the power controller's registers while the GPU is reset (they can be read while the GPU core is off) */
static VOID ResetWatch(PVOID c)
{
    UNREFERENCED_PARAMETER(c);
    static const struct {
        ULONG Pa;
        const char *n;
    } k[] = {{0x3D9100C, "gx"},        {0x3D9106C, "cx"},     {0x3D7E000, "cm3 reset"}, {0x3D7E070, "fw"},
             {0x3D7E600, "hfi"},       {0x3D7E648, "irq"},    {0x3D7E64C, "mask"},      {0x3D7E340, "gx state"},
             {0x3D8EC1C, "rsc req"},   {0x3D8EC20, "rsc ack"}};
    static PUCHAR p[RTL_NUMBER_OF(k)];
    ULONG old[RTL_NUMBER_OF(k)] = {0}, i, n;
    LARGE_INTEGER t;
    t.QuadPart = -20000;
    for (i = 0; i < RTL_NUMBER_OF(k); ++i) {
        PHYSICAL_ADDRESS a;
        a.QuadPart = k[i].Pa;
        if (!p[i])
            p[i] = MmMapIoSpaceEx(a, 4, PAGE_READWRITE | PAGE_NOCACHE);
    }
    for (n = 0; n < 4000; ++n) {
        for (i = 0; i < RTL_NUMBER_OF(k); ++i) {
            ULONG v = p[i] ? RegR(p[i], 0) : 0;
            if (!n || v != old[i])
                L("  reset: %s = %08x", k[i].n, v);
            old[i] = v;
        }
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    L("  reset: watch ends");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID StartResetWatch(VOID)
{
    HANDLE h;
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, ResetWatch, NULL)))
        ZwClose(h);
}


#undef DEV32
#undef STAGE
