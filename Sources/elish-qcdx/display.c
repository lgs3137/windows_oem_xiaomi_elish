/* elish-qcdx - display half of the Qualcomm qcdx8280 port on Xiaomi Pad 5 Pro (SM8250, dual VIG, 1600x2560 @ 120 Hz, one internal panel).
 * qcdxkm8280.sys calls HookInit() instead of DxgkInitialize() (pointer placed at image+0x2E7E00 when the image loads). The GPU side stays
 * Qualcomm's; the display DDIs are ours. Flips are done by pointing the pipe at the buffer itself through the display's own SMMU bank (no copy). */
#include <ntddk.h>
#include <windef.h>
#include <dispmprt.h>
#include <d3dkmdt.h>
#include <ntstrsafe.h>
#include "dpu.h"
#include "../elish-soc/qcpep/QualcommPEP/Framework/PEP/8250/inc/elish_thermal.h"
static BOOLEAN g_Hdr; /* offered unless ElishHdr=0; Windows owns the Use HDR switch */
#define QCDX_SLOT_RVA 0x2E7E00u
#define SEG_MAX 8u
#ifndef LOGNAME
#define LOGNAME L"\\SystemRoot\\Temp\\elish-qcdx.log"
#endif
#define TAG 'DimU'
typedef NTSTATUS (*PFN_DXGKINIT)(PDRIVER_OBJECT, PUNICODE_STRING, PDRIVER_INITIALIZATION_DATA);

/* ---------- log: any IRQL -> memory ring; a thread writes it to disk ---------- */
#define LOG_N 4096u
static struct { volatile LONG Ready; CHAR T[220]; } *g_Log; static volatile LONG g_LogW; static LONG g_LogR; static HANDLE g_LogH; static LONG64 g_Qf;
static KEVENT g_LogWake, g_SpeedWake;
static KDPC g_LogDpc;
static volatile LONG g_DisplayOff;
static VOID LogWakeDpc(PKDPC d, PVOID c, PVOID a, PVOID b) {
    UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(c);
    UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b);
    KeSetEvent(&g_LogWake, IO_NO_INCREMENT, FALSE);
}
static VOID L(const char *f, ...) {
    if (!g_Log) return; LONG i = InterlockedIncrement(&g_LogW) - 1; va_list a; size_t n = 0; CHAR *t = g_Log[i & (LOG_N - 1)].T;
    RtlStringCbPrintfA(t, 220, "%08u ", (ULONG)(KeQueryPerformanceCounter(NULL).QuadPart * 1000 / g_Qf)); RtlStringCbLengthA(t, 220, &n);
    va_start(a, f); RtlStringCbVPrintfA(t + n, 216 - n, f, a); va_end(a); RtlStringCbCatA(t, 220, "\r\n"); InterlockedExchange(&g_Log[i & (LOG_N - 1)].Ready, i + 1);
    /* Logging also runs at DIRQL; signal the waiter through a DPC. */
    KeInsertQueueDpc(&g_LogDpc, NULL, NULL); }
#define ONCE(n) static LONG once; if (InterlockedIncrement(&once) <= (n))
static VOID LogThread(PVOID c) { UNREFERENCED_PARAMETER(c); IO_STATUS_BLOCK io; size_t n;
    for (;;) { while (g_LogR < g_LogW) { LONG i = g_LogR; if (g_LogW - i > (LONG)LOG_N) { g_LogR = g_LogW - LOG_N / 2; continue; } if (g_Log[i & (LOG_N - 1)].Ready != i + 1) break;
            RtlStringCbLengthA(g_Log[i & (LOG_N - 1)].T, 220, &n); ZwWriteFile(g_LogH, NULL, NULL, NULL, &io, g_Log[i & (LOG_N - 1)].T, (ULONG)n, NULL, NULL); g_LogR = i + 1; }
        KeWaitForSingleObject(&g_LogWake, Executive, KernelMode, FALSE, NULL); } }

/* ---------- state ---------- */
static ELISH_DPU D; static BOOLEAN g_DpuOk; static volatile BOOLEAN g_Started; static DXGKRNL_INTERFACE K; static DXGK_DISPLAY_INFORMATION g_Post; static DRIVER_INITIALIZATION_DATA O; /* O: Qualcomm's own entry points */
#include "scanout_power.h"
static volatile UCHAR *g_Fb;
static struct { ULONG64 Base, Size; ULONG Flags; BOOLEAN Aper; ULONG *Pfn; ULONG Pages; } g_Seg[SEG_MAX + 1];
static struct { ULONG64 Key; ULONG Seg, Gen, Pages; } g_Win[WIN_CNT]; static ULONG g_WinNext; static volatile LONG g_MapGen;
static volatile LONG g_FlipSeq, g_FlipBusy, g_VsyncOn, g_Fail; static volatile LONG64 g_PendAddr, g_ShownAddr; static ULONG g_CurWin = ~0u, g_PendWin = ~0u, g_Pitch = ELISH_PITCH;
static PEX_TIMER g_Timer; static LONG g_Early; static volatile LONG64 g_LastVs; static volatile LONG g_Ticks, g_Flips, g_Late;

/* ---------- flips ---------- */
static ULONG WindowFor(ULONG seg, ULONG64 addr, ULONG pages) {          /* returns window index or ~0; any IRQL */
    ULONG w, i; if (!seg || seg > SEG_MAX || pages > WIN_PAGES) return ~0u; LONG gen = g_MapGen;
    for (w = 0; w < WIN_CNT; ++w) if (g_Win[w].Key == addr && g_Win[w].Seg == seg && g_Win[w].Gen == (ULONG)gen && g_Win[w].Pages >= pages) return w;
    do { w = g_WinNext++ % WIN_CNT; } while (w == g_CurWin || w == g_PendWin);
    ULONG64 *pte = WinPte(&D, w), first = (addr - g_Seg[seg].Base) >> 12;
    if (addr < g_Seg[seg].Base || addr + ((ULONG64)pages << 12) > g_Seg[seg].Base + g_Seg[seg].Size) return ~0u;
    if (g_Seg[seg].Aper) { if (!g_Seg[seg].Pfn || first + pages > g_Seg[seg].Pages) return ~0u; for (i = 0; i < pages; ++i) if (!g_Seg[seg].Pfn[first + i]) return ~0u; }
    g_Win[w].Key = ~0ull; for (i = 0; i < pages; ++i) pte[i] = (g_Seg[seg].Aper ? ((ULONG64)g_Seg[seg].Pfn[first + i] << 12) : (addr & ~0xFFFull) + ((ULONG64)i << 12)) | PTE_PAGE;
    if (!DpuTlbFlush(&D)) return ~0u; g_Win[w].Seg = seg; g_Win[w].Gen = gen; g_Win[w].Pages = pages; g_Win[w].Key = addr; return w; }
static volatile LONG g_ModeRgba;        /* the mode Windows committed shows RGBA surfaces */
#include "visibility.h"
static VOID ToFramebuffer(VOID) { ScanoutInvalidate(); if (g_DpuOk) { InterlockedExchange(&g_Rgba, 0); InterlockedExchange(&g_Pq, 0); InterlockedExchange(&g_Ten, 0); DpuFlip(&D, (ULONG)ELISH_FB_PA, ELISH_PITCH); g_CurWin = g_PendWin = ~0u; } }
static ULONG PitchOf(const ULONG *al) {                                 /* first plausible 32-bit pitch in Qualcomm's allocation record */
    static const ULONG k[] = { 6400, 6656, 6912, 7168 }; for (ULONG j = 0; j < RTL_NUMBER_OF(k); ++j) for (ULONG i = 0; i < 96; ++i) if (al[i] == k[j]) return k[j]; return 0; }
static volatile LONG64 g_PendId, g_ShownId; static volatile LONG g_ShownSeq, g_VsType = DXGK_INTERRUPT_CRTC_VSYNC;
static volatile LONG g_ModePq, g_PlanePq = -1, g_ModeTen;
static VOID Flip(ULONG seg, ULONG64 ad, const ULONG *al, LONG64 id, ULONG flags, const char *how, BOOLEAN bootHold) {
    ULONG p = al ? PitchOf(al) : 0, pitch = p ? p : g_Pitch; LONG n = InterlockedIncrement(&g_Flips);
    if (n <= 12 || !(n % 1800)) L("FLIP #%d %s seg=%u addr=%llx alloc=%p pitch=%u(%u) id=%lld flags=%x irql=%u", n, how, seg, ad, al, pitch, p, id, flags, KeGetCurrentIrql());
    InterlockedExchange(&g_FlipBusy, 1);
    if (!g_DpuOk || pitch < ELISH_PITCH || pitch > WIN_SIZE / ELISH_H) { InterlockedIncrement(&g_Fail); InterlockedExchange(&g_FlipBusy, 0); return; }
    { ULONG off = (ULONG)(ad & 0xFFF), pages = (off + pitch * ELISH_H + 4095) >> 12, w = WindowFor(seg, ad, pages);
        if (w == ~0u) { if (InterlockedIncrement(&g_Fail) <= 12) L("FLIP no pages for seg=%u addr=%llx", seg, ad); InterlockedExchange(&g_FlipBusy, 0); return; }
        else { if (bootHold) { ScanoutBlank(); L("startup HDR shared primary held until scheduled frame"); } else ScanoutPresent(IOVA_WIN_BASE + w * WIN_SIZE + off,pitch,w,g_ModeRgba,g_Hdr && (g_ModePq || g_PlanePq == 1),g_ModeTen); static LONG lastPq=-1,lastTen=-1; if (lastPq!=g_Pq || lastTen!=g_Ten) { lastPq=g_Pq; lastTen=g_Ten; L("scanout HDR=%d ten=%d fmt=%x/%x DSPP=%x/%x PCC=%x/%x GC=%x/%x",g_Pq,g_Ten,RegR(D.Mdss,0x5030),RegR(D.Mdss,0x7030),RegR(D.Mdss,DSPP(0)),RegR(D.Mdss,DSPP(1)),RegR(D.Mdss,DSPP(0)+0x1700),RegR(D.Mdss,DSPP(1)+0x1700),RegR(D.Mdss,DSPP(0)+0x17c0),RegR(D.Mdss,DSPP(1)+0x17c0)); } g_PendWin = bootHold ? ~0u : w; } }
    InterlockedExchange64(&g_PendAddr, ad); InterlockedExchange64(&g_PendId, id); InterlockedIncrement(&g_FlipSeq); InterlockedExchange(&g_FlipBusy, 0); }
static NTSTATUS APIENTRY DSetSourceAddress(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS a) { UNREFERENCED_PARAMETER(h); g_PlanePq = -1; Flip(a->PrimarySegment, a->PrimaryAddress.QuadPart, a->hAllocation, g_PendId, a->Flags.Value, "legacy",FALSE); return STATUS_SUCCESS; }
/* One plane only, but this entry point is mandatory: DisableMPOPlanes uses it before a surface is destroyed (NULL = bugcheck 3B) */
static NTSTATUS APIENTRY DSetSourceAddress3(IN_CONST_HANDLE h, DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *a) { UNREFERENCED_PARAMETER(h); a->OutputFlags.Value = 0;
    for (UINT i = 0; i < a->PlaneCount; ++i) { DXGK_MULTIPLANE_OVERLAY_PLANE3 *q = a->ppPlanes[i]; q->OutputFlags.Value = 0; if (q->LayerIndex) continue;
        if (q->InputFlags.Enabled && q->ContextCount) { const DXGK_PRIMARYCONTEXTDATA *c = q->ppContextData[0]; g_PlanePq = g_Hdr && q->PlaneAttributes.ColorSpaceType == 12; BOOLEAN hold=ScanoutBootHold(g_Hdr && g_ModeTen,q->InputFlags.FlipImmediate,q->InputFlags.FlipOnNextVSync); Flip(c->SegmentId, c->SegmentAddress.QuadPart, c->hAllocation, q->PresentId, q->InputFlags.Value, "plane",hold); }
        else { ONCE(12) L("plane 0 off id=%lld", q->PresentId); InterlockedExchange(&g_FlipBusy, 1); if (g_DpuOk) ScanoutBlank(); g_CurWin = g_PendWin = ~0u; InterlockedExchange64(&g_PendAddr, 0); InterlockedExchange64(&g_PendId, q->PresentId); InterlockedIncrement(&g_FlipSeq); InterlockedExchange(&g_FlipBusy, 0); } }
    return STATUS_SUCCESS; }
static NTSTATUS APIENTRY DPostPresent(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_POSTMULTIPLANEOVERLAYPRESENT a) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); return STATUS_SUCCESS; }
static NTSTATUS APIENTRY DCheckPlanes(IN_CONST_HANDLE h, DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 *a) {
    UNREFERENCED_PARAMETER(h); a->Supported=FALSE; RtlZeroMemory(&a->ReturnInfo,sizeof a->ReturnInfo);
    if (g_Hdr && a->PlaneCount==1 && a->ppPlanes && a->ppPlanes[0]) {
        const DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 *p=&a->ppPlanes[0]->PlaneAttributes;
        a->Supported=!a->ppPlanes[0]->LayerIndex && (p->ColorSpaceType==0 || p->ColorSpaceType==12) &&
            p->Rotation<=D3DDDI_ROTATION_IDENTITY && !p->SrcRect.left && !p->SrcRect.top &&
            !p->DstRect.left && !p->DstRect.top && p->SrcRect.right==ELISH_W && p->SrcRect.bottom==ELISH_H &&
            p->DstRect.right==ELISH_W && p->DstRect.bottom==ELISH_H &&
            !p->ClipRect.left && !p->ClipRect.top && p->ClipRect.right==ELISH_W && p->ClipRect.bottom==ELISH_H;
    } return STATUS_SUCCESS;
}
#define ONE_F(x) (*(ULONG *)&(x) = 0x3F800000)      /* 1.0f without touching the FPU */
static NTSTATUS APIENTRY DPlaneCaps(IN_CONST_HANDLE h, DXGKARG_GETMULTIPLANEOVERLAYCAPS *a) { UNREFERENCED_PARAMETER(h); a->MaxPlanes = 1; a->MaxRGBPlanes = 1; a->MaxYUVPlanes = 0; RtlZeroMemory(&a->OverlayCaps, sizeof a->OverlayCaps); ONE_F(a->MaxStretchFactor); ONE_F(a->MaxShrinkFactor); return STATUS_SUCCESS; }
static NTSTATUS APIENTRY DPostCaps(IN_CONST_HANDLE h, DXGKARG_GETPOSTCOMPOSITIONCAPS *a) { UNREFERENCED_PARAMETER(h); ONE_F(a->MaxStretchFactor); ONE_F(a->MaxShrinkFactor); return STATUS_SUCCESS; }

#include "backlight.h"
static VOID BRef(PVOID c) { UNREFERENCED_PARAMETER(c); }
static NTSTATUS BPossible(PVOID c, ULONG n, PUCHAR cnt, PUCHAR lv) { UNREFERENCED_PARAMETER(c); if (!cnt) return STATUS_INVALID_PARAMETER; *cnt = 101; if (n < 101 || !lv) return STATUS_BUFFER_TOO_SMALL; for (UCHAR i = 0; i < 101; ++i) lv[i] = i; return STATUS_SUCCESS; }
static NTSTATUS BSet(PVOID c, UCHAR b) { UNREFERENCED_PARAMETER(c); InterlockedExchange(&g_Pct, min(b, 100)); PanelKick(); return STATUS_SUCCESS; }
static NTSTATUS BGet(PVOID c, PUCHAR b) { UNREFERENCED_PARAMETER(c); if (!b) return STATUS_INVALID_PARAMETER; *b = (UCHAR)g_Pct; return STATUS_SUCCESS; }
static NTSTATUS BCaps(PVOID c, DXGK_BRIGHTNESS_CAPS *b) { UNREFERENCED_PARAMETER(c); b->Value = 0; return STATUS_SUCCESS; }
static NTSTATUS BState(PVOID c, DXGK_BRIGHTNESS_STATE *b) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(b); return STATUS_SUCCESS; }
static NTSTATUS Brightness(PQUERY_INTERFACE q, USHORT ver) { if (!g_PanelOk) return STATUS_NOT_SUPPORTED; DXGK_BRIGHTNESS_INTERFACE_2 *i = (PVOID)q->Interface; USHORT need = ver == 2 ? sizeof(DXGK_BRIGHTNESS_INTERFACE_2) : sizeof(DXGK_BRIGHTNESS_INTERFACE); if (q->Version != ver || q->Size < need) return STATUS_NOT_SUPPORTED;
    i->Size = need; i->Version = ver; i->Context = NULL; i->InterfaceReference = BRef; i->InterfaceDereference = BRef; i->GetPossibleBrightness = BPossible; i->SetBrightness = BSet; i->GetBrightness = BGet; if (ver == 2) { i->GetBrightnessCaps = BCaps; i->SetBrightnessState = BState; } L("brightness interface %u ready", ver); return STATUS_SUCCESS; }
#define FRAME100 83333L

/* ---------- vsync: one-shot timer that keeps itself just behind the panel's real latch point ---------- */
static BOOLEAN VsNotify(PVOID c) { DXGKARGCB_NOTIFY_INTERRUPT_DATA d; UNREFERENCED_PARAMETER(c); DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 v; RtlZeroMemory(&d, sizeof d); RtlZeroMemory(&v, sizeof v); d.InterruptType = g_VsType;   /* answer in the format Windows enabled */
    if (g_VsType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2) { v.PresentId = g_ShownId; d.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1; d.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = 1; d.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = &v;
        d.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency = g_Qf; d.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter = g_LastVs; }
    else d.CrtcVsync.PhysicalAddress.QuadPart = g_ShownAddr; K.DxgkCbNotifyInterrupt(K.DeviceHandle, &d); K.DxgkCbQueueDpc(K.DeviceHandle); return TRUE; }
/* Video-mode DSI, INTF1 line counter. No command-mode panel sequence. */
static LONG SinceTear(VOID) {
    ULONG line = RegR(D.Mdss, 0x6B8B0) & 0xffff;
    if (!line || line >= ELISH_VTOTAL) return 3000;
    return (LONG)((ULONG64)line * FRAME100 / ELISH_VTOTAL);
}
#define VS_AFTER 3000    /* report 0.3 ms after the panel's refresh: by then the pipe has taken a waiting flip */
static VOID VsTimer(PEX_TIMER t, PVOID c) { UNREFERENCED_PARAMETER(c); BOOLEAN r; if (!g_Started || !g_VsyncOn || g_DisplayOff) return; LONG frame = FRAME100, ago = g_DpuOk ? SinceTear() : VS_AFTER;
    if (ago < VS_AFTER - 1500) { ExSetTimer(t, -(VS_AFTER - ago), 0, NULL); ++g_Early; return; }          /* woke just before the refresh was due */
    if (ago > frame) ago = frame; LONG next = frame + VS_AFTER - ago; if (next < 5000) next = 5000; ExSetTimer(t, -next, 0, NULL);
    LONG s = g_FlipSeq; LONG64 p = g_PendAddr, id = g_PendId;      /* a flip the pipe has not taken yet stays pending; the refresh is reported all the same */
    if (s != g_ShownSeq) { if (!g_FlipBusy && (!g_DpuOk || DpuLatched(&D)) && s == g_FlipSeq) { g_CurWin = g_PendWin; InterlockedExchange64(&g_ShownAddr, p); InterlockedExchange64(&g_ShownId, id); g_ShownSeq = s; } else InterlockedIncrement(&g_Late); }
    g_LastVs = KeQueryPerformanceCounter(NULL).QuadPart - (LONG64)ago * g_Qf / 10000000; LONG n = InterlockedIncrement(&g_Ticks);
    if (n <= 3 || !(n % 3600)) {
        L("VSYNC #%d type=%d id=%lld shown=%llx flips=%d late=%d early=%d fail=%d fsr=%x", n, g_VsType, g_ShownId, g_ShownAddr, g_Flips, g_Late, g_Early, g_Fail, g_DpuOk ? RegR(D.Smmu, CBR(&D, 0x58)) : 0);
        L("HDR LUT loads=%u transitions=%u gainUpdates=%u colourSeq=%d",g_HdrLutLoads,g_HdrTransitions,g_HdrGainUpdates,g_ColorSeq);
    }
    static LONG64 rt; static LONG rf, rn, rl; ++rn; LONG64 dt = g_LastVs - rt; if (dt > 2 * g_Qf) { LONG f = g_Flips - rf; if (rt && dt < 3 * g_Qf && f > 20) { L("FPS: %u flips/s x10, %u vsyncs/s x10, late checks %d", (ULONG)(f * 10ll * g_Qf / dt), (ULONG)(rn * 10ll * g_Qf / dt), g_Late - rl); } rt = g_LastVs; rf = g_Flips; rn = 0; rl = g_Late; }
    K.DxgkCbSynchronizeExecution(K.DeviceHandle, VsNotify, NULL, 0, &r); }
static VOID VsEnable(BOOLEAN on) { LONG o = InterlockedExchange(&g_VsyncOn, on); if (on && !o && g_Timer && g_Started && !g_DisplayOff) ExSetTimer(g_Timer, -160000, 0, NULL); }
static NTSTATUS DCtl(DXGK_INTERRUPT_TYPE t, ULONG st, const char *who) { { ONCE(12) L("%s type=%u state=%u", who, t, st); } if (t != DXGK_INTERRUPT_CRTC_VSYNC && t != DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2) return STATUS_NOT_SUPPORTED; if (st == 0) g_VsType = t; VsEnable(st == 0); return STATUS_SUCCESS; }
static NTSTATUS APIENTRY DControlInterrupt(IN_CONST_HANDLE h, IN_CONST_DXGK_INTERRUPT_TYPE t, IN_BOOLEAN e) { UNREFERENCED_PARAMETER(h); return DCtl(t, !e, "ControlInterrupt"); }
static NTSTATUS APIENTRY DControlInterrupt2(IN_CONST_HANDLE h, IN_CONST_DXGKARG_CONTROLINTERRUPT2 a) { UNREFERENCED_PARAMETER(h); return DCtl(a.InterruptType, a.CrtcVsyncState, "ControlInterrupt2"); }
static NTSTATUS APIENTRY DControlInterrupt3(IN_CONST_HANDLE h, CONST DXGKARG_CONTROLINTERRUPT3 *a) { UNREFERENCED_PARAMETER(h); return DCtl(a->InterruptType, a->CrtcVsyncState, "ControlInterrupt3"); }
static NTSTATUS APIENTRY DGetScanLine(IN_CONST_HANDLE h, INOUT_PDXGKARG_GETSCANLINE a) { UNREFERENCED_PARAMETER(h); LONG64 d = (KeQueryPerformanceCounter(NULL).QuadPart - g_LastVs) * 10000000 / g_Qf % FRAME100; ULONG l = (ULONG)(d * ELISH_VTOTAL / FRAME100);
    a->InVerticalBlank = l >= ELISH_H; a->ScanLine = l; return STATUS_SUCCESS; }

/* ---------- modes: one source, one target, 1600x2560 at 120 Hz ---------- */
static VOID Signal(D3DKMDT_VIDEO_SIGNAL_INFO *v, ULONG hz) { RtlZeroMemory(v, sizeof *v); v->VideoStandard = D3DKMDT_VSS_OTHER; v->TotalSize.cx = ELISH_HTOTAL; v->TotalSize.cy = ELISH_VTOTAL; v->ActiveSize.cx = ELISH_W; v->ActiveSize.cy = ELISH_H;
    v->VSyncFreq.Numerator = hz; v->VSyncFreq.Denominator = 1; v->HSyncFreq.Numerator = ELISH_VTOTAL * hz; v->HSyncFreq.Denominator = 1; v->PixelRate = (ULONG64)ELISH_HTOTAL * ELISH_VTOTAL * hz; v->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE; }
static VOID Source(D3DKMDT_VIDPN_SOURCE_MODE *m, D3DDDIFORMAT f) { m->Type = D3DKMDT_RMT_GRAPHICS; m->Format.Graphics.PrimSurfSize.cx = ELISH_W; m->Format.Graphics.PrimSurfSize.cy = ELISH_H; m->Format.Graphics.VisibleRegionSize = m->Format.Graphics.PrimSurfSize;
    m->Format.Graphics.Stride = ELISH_PITCH; m->Format.Graphics.PixelFormat = f; m->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB; m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT; }
static NTSTATUS SourceSet(const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN v, UINT id, BOOLEAN pin) { static const D3DDDIFORMAT f[5] = { D3DDDIFMT_A8R8G8B8, D3DDDIFMT_X8R8G8B8, D3DDDIFMT_A8B8G8R8, D3DDDIFMT_A2R10G10B10, D3DDDIFMT_A2B10G10R10 };        /* RGBA too: DXGI gives games an empty mode list otherwise */
    D3DKMDT_HVIDPNSOURCEMODESET h; const DXGK_VIDPNSOURCEMODESET_INTERFACE *I; const D3DKMDT_VIDPN_SOURCE_MODE *p = NULL; D3DKMDT_VIDPN_SOURCE_MODE *m; NTSTATUS st;
    if (!pin) { st = V->pfnAcquireSourceModeSet(v, id, &h, &I); if (!NT_SUCCESS(st)) return st; I->pfnAcquirePinnedModeInfo(h, &p); if (p) I->pfnReleaseModeInfo(h, p); V->pfnReleaseSourceModeSet(v, h); if (p) return STATUS_SUCCESS; }
    st = V->pfnCreateNewSourceModeSet(v, id, &h, &I); if (!NT_SUCCESS(st)) return st;
    for (ULONG i = 0; i < (pin ? 1u : g_Hdr ? 5u : 3u); ++i) { st = I->pfnCreateNewModeInfo(h, &m); if (!NT_SUCCESS(st)) break; Source(m, f[i]); D3DKMDT_VIDEO_PRESENT_SOURCE_MODE_ID mid = m->Id; st = I->pfnAddMode(h, m); if (!NT_SUCCESS(st)) { I->pfnReleaseModeInfo(h, m); break; } if (pin) st = I->pfnPinMode(h, mid); }
    if (NT_SUCCESS(st)) st = V->pfnAssignSourceModeSet(v, id, h); if (!NT_SUCCESS(st)) V->pfnReleaseSourceModeSet(v, h); return st; }
static NTSTATUS TargetSet(const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN v, UINT id, BOOLEAN pin) {
    D3DKMDT_HVIDPNTARGETMODESET h; const DXGK_VIDPNTARGETMODESET_INTERFACE *I; const D3DKMDT_VIDPN_TARGET_MODE *p = NULL; D3DKMDT_VIDPN_TARGET_MODE *m; NTSTATUS st;
    if (!pin) { st = V->pfnAcquireTargetModeSet(v, id, &h, &I); if (!NT_SUCCESS(st)) return st; I->pfnAcquirePinnedModeInfo(h, &p); if (p) I->pfnReleaseModeInfo(h, p); V->pfnReleaseTargetModeSet(v, h); if (p) return STATUS_SUCCESS; }
    st = V->pfnCreateNewTargetModeSet(v, id, &h, &I); if (!NT_SUCCESS(st)) return st; for (ULONG i = 0; i < 1; ++i) { st = I->pfnCreateNewModeInfo(h, &m); if (!NT_SUCCESS(st)) break;
        Signal(&m->VideoSignalInfo, 120); if (g_Hdr) m->WireFormatAndPreference.Rgb = D3DKMDT_BITS_PER_COMPONENT_08 | D3DKMDT_BITS_PER_COMPONENT_10; m->Preference = D3DKMDT_MP_PREFERRED; D3DKMDT_VIDEO_PRESENT_TARGET_MODE_ID mid = m->Id; st = I->pfnAddMode(h, m); if (!NT_SUCCESS(st)) { I->pfnReleaseModeInfo(h, m); break; } if (pin) st = I->pfnPinMode(h, mid); }
    if (NT_SUCCESS(st)) st = V->pfnAssignTargetModeSet(v, id, h); if (!NT_SUCCESS(st)) V->pfnReleaseTargetModeSet(v, h); return st; }
static NTSTATUS Topo(D3DKMDT_HVIDPN v, const DXGK_VIDPN_INTERFACE **V, D3DKMDT_HVIDPNTOPOLOGY *t, const DXGK_VIDPNTOPOLOGY_INTERFACE **T) { NTSTATUS st = K.DxgkCbQueryVidPnInterface(v, DXGK_VIDPN_INTERFACE_VERSION_V1, V); return NT_SUCCESS(st) ? (*V)->pfnGetTopology(v, t, T) : st; }
static NTSTATUS AddPath(D3DKMDT_HVIDPNTOPOLOGY t, const DXGK_VIDPNTOPOLOGY_INTERFACE *T, BOOLEAN pin) { D3DKMDT_VIDPN_PRESENT_PATH *p; D3DDDI_VIDEO_PRESENT_SOURCE_ID s; if (NT_SUCCESS(T->pfnGetPathSourceFromTarget(t, 0, &s))) return STATUS_SUCCESS;
    NTSTATUS st = T->pfnCreateNewPathInfo(t, &p); if (!NT_SUCCESS(st)) return st; p->VidPnSourceId = 0; p->VidPnTargetId = 0; p->ImportanceOrdinal = D3DKMDT_VPPI_PRIMARY;
    p->ContentTransformation.Scaling = pin ? D3DKMDT_VPPS_IDENTITY : D3DKMDT_VPPS_UNPINNED; RtlZeroMemory(&p->ContentTransformation.ScalingSupport, sizeof p->ContentTransformation.ScalingSupport); p->ContentTransformation.ScalingSupport.Identity = 1;
    p->ContentTransformation.Rotation = pin ? D3DKMDT_VPPR_IDENTITY : D3DKMDT_VPPR_UNPINNED; RtlZeroMemory(&p->ContentTransformation.RotationSupport, sizeof p->ContentTransformation.RotationSupport); p->ContentTransformation.RotationSupport.Identity = 1; p->ContentTransformation.RotationSupport.Offset0 = 1;
    p->VidPnTargetColorBasis = D3DKMDT_CB_SRGB; p->VidPnTargetColorCoeffDynamicRanges.FirstChannel = p->VidPnTargetColorCoeffDynamicRanges.SecondChannel = p->VidPnTargetColorCoeffDynamicRanges.ThirdChannel = g_Hdr ? 10 : 8;
    p->Content = D3DKMDT_VPPC_GRAPHICS; p->CopyProtection.CopyProtectionType = D3DKMDT_VPPMT_NOPROTECTION; p->GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT; st = T->pfnAddPath(t, p); if (!NT_SUCCESS(st)) T->pfnReleasePathInfo(t, p); return st; }
static NTSTATUS APIENTRY DIsSupported(IN_CONST_HANDLE h, INOUT_PDXGKARG_ISSUPPORTEDVIDPN a) { UNREFERENCED_PARAMETER(h); { ONCE(10) L("IsSupportedVidPn"); } a->IsVidPnSupported = TRUE; return STATUS_SUCCESS; }
static NTSTATUS APIENTRY DRecFunctional(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST a) { UNREFERENCED_PARAMETER(h); const DXGK_VIDPN_INTERFACE *V; D3DKMDT_HVIDPNTOPOLOGY t; const DXGK_VIDPNTOPOLOGY_INTERFACE *T;
    if (a->RequestReason == DXGK_RFVR_HOTKEY) return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN; NTSTATUS st = Topo(a->hRecommendedFunctionalVidPn, &V, &t, &T);
    if (NT_SUCCESS(st)) st = AddPath(t, T, TRUE); if (NT_SUCCESS(st)) st = SourceSet(V, a->hRecommendedFunctionalVidPn, 0, TRUE); if (NT_SUCCESS(st)) st = TargetSet(V, a->hRecommendedFunctionalVidPn, 0, TRUE); L("RecommendFunctionalVidPn reason=%u -> %08x", a->RequestReason, st); return st; }
static NTSTATUS APIENTRY DRecTopology(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDVIDPNTOPOLOGY_CONST a) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); return STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY; }
static NTSTATUS APIENTRY DEnumCofunc(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST a) { UNREFERENCED_PARAMETER(h); const DXGK_VIDPN_INTERFACE *V; D3DKMDT_HVIDPNTOPOLOGY t; const DXGK_VIDPNTOPOLOGY_INTERFACE *T; const D3DKMDT_VIDPN_PRESENT_PATH *p, *n; D3DKMDT_HVIDPN v = a->hConstrainingVidPn;
    NTSTATUS st = Topo(v, &V, &t, &T); if (!NT_SUCCESS(st)) goto done; st = T->pfnAcquireFirstPathInfo(t, &p); if (st == STATUS_GRAPHICS_DATASET_IS_EMPTY) return STATUS_SUCCESS;
    while (NT_SUCCESS(st)) { D3DKMDT_VIDPN_PRESENT_PATH u = *p; BOOLEAN ch = FALSE;
        if (!(a->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE && a->EnumPivot.VidPnSourceId == p->VidPnSourceId)) st = SourceSet(V, v, p->VidPnSourceId, FALSE);
        if (NT_SUCCESS(st) && !(a->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET && a->EnumPivot.VidPnTargetId == p->VidPnTargetId)) st = TargetSet(V, v, p->VidPnTargetId, FALSE);
        if (a->EnumPivotType != D3DKMDT_EPT_SCALING && p->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) { RtlZeroMemory(&u.ContentTransformation.ScalingSupport, sizeof u.ContentTransformation.ScalingSupport); u.ContentTransformation.ScalingSupport.Identity = 1; ch = TRUE; }
        if (a->EnumPivotType != D3DKMDT_EPT_ROTATION && p->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) { RtlZeroMemory(&u.ContentTransformation.RotationSupport, sizeof u.ContentTransformation.RotationSupport); u.ContentTransformation.RotationSupport.Identity = 1; u.ContentTransformation.RotationSupport.Offset0 = 1; ch = TRUE; }
        if (NT_SUCCESS(st) && ch) st = T->pfnUpdatePathSupportInfo(t, &u);
        NTSTATUS s2 = T->pfnAcquireNextPathInfo(t, p, &n); T->pfnReleasePathInfo(t, p); if (!NT_SUCCESS(st)) { if (s2 == STATUS_SUCCESS) T->pfnReleasePathInfo(t, n); break; } if (s2 != STATUS_SUCCESS) break; p = n; }
done: { ONCE(10) L("EnumCofunc pivot=%u -> %08x", a->EnumPivotType, st); } return st; }
static NTSTATUS APIENTRY DRecMonitor(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST a) { UNREFERENCED_PARAMETER(h); D3DKMDT_MONITOR_SOURCE_MODE *m; const DXGK_MONITORSOURCEMODESET_INTERFACE *I = a->pMonitorSourceModeSetInterface; NTSTATUS st = STATUS_SUCCESS; for (ULONG i = 0; i < 1; ++i) { st = I->pfnCreateNewModeInfo(a->hMonitorSourceModeSet, &m); if (!NT_SUCCESS(st)) return st;
    Signal(&m->VideoSignalInfo, 120); m->ColorBasis = D3DKMDT_CB_SRGB; m->ColorCoeffDynamicRanges.FirstChannel = m->ColorCoeffDynamicRanges.SecondChannel = m->ColorCoeffDynamicRanges.ThirdChannel = g_Hdr ? 10 : 8; m->ColorCoeffDynamicRanges.FourthChannel = 0; m->Origin = D3DKMDT_MCO_DRIVER; m->Preference = D3DKMDT_MP_PREFERRED;
    st = I->pfnAddMode(a->hMonitorSourceModeSet, m); if (!NT_SUCCESS(st)) { I->pfnReleaseModeInfo(a->hMonitorSourceModeSet, m); if (st == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) st = STATUS_SUCCESS; } } L("RecommendMonitorModes -> %08x", st); return st; }
static NTSTATUS APIENTRY DCommit(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_COMMITVIDPN_CONST a) { UNREFERENCED_PARAMETER(h); const DXGK_VIDPN_INTERFACE *V; D3DKMDT_HVIDPNTOPOLOGY t; const DXGK_VIDPNTOPOLOGY_INTERFACE *T; SIZE_T n = 0;
    NTSTATUS st = Topo(a->hFunctionalVidPn, &V, &t, &T); if (NT_SUCCESS(st)) T->pfnGetNumPaths(t, &n); ULONG cx = 0, cy = 0, str = 0, fmt = 0;
    if (n) { D3DKMDT_HVIDPNSOURCEMODESET s; const DXGK_VIDPNSOURCEMODESET_INTERFACE *I; const D3DKMDT_VIDPN_SOURCE_MODE *m = NULL; if (NT_SUCCESS(V->pfnAcquireSourceModeSet(a->hFunctionalVidPn, 0, &s, &I))) { I->pfnAcquirePinnedModeInfo(s, &m); if (m) { cx = m->Format.Graphics.PrimSurfSize.cx; cy = m->Format.Graphics.PrimSurfSize.cy; str = m->Format.Graphics.Stride; fmt = m->Format.Graphics.PixelFormat; I->pfnReleaseModeInfo(s, m); } V->pfnReleaseSourceModeSet(a->hFunctionalVidPn, s); } }
    ULONG hz = 0; if (n) { D3DKMDT_HVIDPNTARGETMODESET s; const DXGK_VIDPNTARGETMODESET_INTERFACE *I; const D3DKMDT_VIDPN_TARGET_MODE *m = NULL; if (NT_SUCCESS(V->pfnAcquireTargetModeSet(a->hFunctionalVidPn, 0, &s, &I))) { I->pfnAcquirePinnedModeInfo(s, &m); if (m) { const D3DDDI_RATIONAL *f = &m->VideoSignalInfo.VSyncFreq; hz = f->Denominator ? (f->Numerator + f->Denominator / 2) / f->Denominator : 0; I->pfnReleaseModeInfo(s, m); } V->pfnReleaseTargetModeSet(a->hFunctionalVidPn, s); }
        const D3DKMDT_VIDPN_PRESENT_PATH *p; if (NT_SUCCESS(T->pfnAcquirePathInfo(t, 0, 0, &p))) { SetRamp(&p->GammaRamp); T->pfnReleasePathInfo(t, p); } }
    if (n && ((hz && hz != 120) || (cx && cx != ELISH_W) || (cy && cy != ELISH_H))) return STATUS_GRAPHICS_INVALID_VIDPN;
    L("CommitVidPn paths=%u %ux%u @%u stride=%u fmt=%u flags=%x", (ULONG)n, cx, cy, hz, str, fmt, a->Flags); if (str >= ELISH_PITCH) g_Pitch = str; if (fmt) { InterlockedExchange(&g_ModeRgba, fmt == D3DDDIFMT_A8B8G8R8 || fmt == D3DDDIFMT_A2B10G10R10); InterlockedExchange(&g_ModeTen, fmt == D3DDDIFMT_A2R10G10B10 || fmt == D3DDDIFMT_A2B10G10R10); g_ModePq = 0; g_PlanePq = -1; } return STATUS_SUCCESS; }
static BOOLEAN VisibilitySync(PVOID context)
{
    BOOLEAN visible=*(BOOLEAN *)context;
    InterlockedExchange(&g_FlipBusy,1);
    ScanoutVisibility(visible);
    L("visibility scanout visible=%u saved=%u addr=%x black=%x HDR=%d ten=%d",visible,g_Scanout.Valid,visible && g_Scanout.Valid ? g_Scanout.Address : D.BlackPa,D.BlackPa,g_Pq,g_Ten);
    InterlockedExchange(&g_FlipBusy,0);
    return TRUE;
}
static NTSTATUS APIENTRY DVisibility(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY a)
{
    UNREFERENCED_PARAMETER(h);
    L("SourceVisibility src=%u vis=%u",a->VidPnSourceId,a->Visible);
    if (a->VidPnSourceId!=0 && a->VidPnSourceId!=D3DDDI_ID_ALL) return STATUS_INVALID_PARAMETER;
    if (!g_DpuOk) return STATUS_DEVICE_NOT_READY;
    BOOLEAN visible=a->Visible,result=FALSE;
    NTSTATUS status=K.DxgkCbSynchronizeExecution(K.DeviceHandle,VisibilitySync,&visible,0,&result);
    /* Do not let Windows release the old primary until the black buffer has
     * actually latched. Wait outside interrupt synchronization, at PASSIVE. */
    /* A paused interface cannot latch another flush. DisplayPower latched the
     * permanent black buffer before stopping fetch; Windows may hide the source
     * again afterwards. There is no outstanding scanout to retire in that case. */
    if (NT_SUCCESS(status) && !visible && !g_ScanPaused && KeGetCurrentIrql()==PASSIVE_LEVEL) {
        LARGE_INTEGER delay;delay.QuadPart=-10000;
        for (ULONG i=0;i<25 && !DpuLatched(&D);++i) KeDelayExecutionThread(KernelMode,FALSE,&delay);
        L("visibility black latched=%u",DpuLatched(&D));
        if (!DpuLatched(&D)) return STATUS_IO_TIMEOUT;
    }
    return status;
}
static NTSTATUS APIENTRY DUpdatePath(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST a) { UNREFERENCED_PARAMETER(h); { ONCE(20) L("UpdatePath ramp type=%u", a->VidPnPresentPathInfo.GammaRamp.Type); } SetRamp(&a->VidPnPresentPathInfo.GammaRamp); return STATUS_SUCCESS; }
static NTSTATUS APIENTRY DHwCap(IN_CONST_HANDLE h, INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY a) { UNREFERENCED_PARAMETER(h); RtlZeroMemory(&a->VidPnHWCaps, sizeof a->VidPnHWCaps); return STATUS_SUCCESS; }

static VOID DisplayPower(BOOLEAN on);
static NTSTATUS APIENTRY DSetTimings(IN_CONST_HANDLE h, IN_OUT_PDXGKARG_SETTIMINGSFROMVIDPN a)
{
    DXGKARG_COMMITVIDPN c;
    RtlZeroMemory(&c, sizeof c);
    c.hFunctionalVidPn = a->hFunctionalVidPn;
    c.AffectedVidPnSourceId = D3DDDI_ID_ALL;
    NTSTATUS st = a->hFunctionalVidPn ? DCommit(h, &c) : STATUS_SUCCESS; /* none with every path off */
    for (UINT i = 0; i < a->PathCount; ++i) {
        DXGK_SET_TIMING_PATH_INFO *p = &a->pSetTimingPathInfo[i];
        L("SetTimings target=%u flags %x colour space %u wire format %x link id %llu state %u -> %08x", p->VidPnTargetId,
          p->InputFlags, p->OutputWireColorSpace, p->SelectedWireFormat.Value, p->TargetState.ConnectionChangeId,
          (ULONG)p->TargetState.ConnectionStatus, st);
        g_PlanePq = -1;
        InterlockedExchange(&g_ModePq, p->Input.Active && p->OutputWireColorSpace == D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G2084_P2020);
        /* Windows fails the whole mode set unless each path reports its link: an id that is not zero and a
         * "link configuration" status (dxgkrnl, CheckDdiSetTimingsViolationOnPathInfo). A removed path (update 3)
         * must not say "succeeded" */
        p->TargetState.TargetId = p->VidPnTargetId;
        if (!p->TargetState.ConnectionChangeId)
            p->TargetState.ConnectionChangeId = 1;
        p->TargetState.ConnectionStatus = p->Input.VidPnPathUpdates == 3 ? 12 /* LinkConfigurationStarted */ : 14 /* ...Succeeded */;
        p->OutputFlags = 0;
        /* umi 5661: with SetTimings registered, screen-off can arrive only as
         * an inactive path. Reuse elish's dual-DSI/backlight/standby sequence. */
        if (NT_SUCCESS(st) && p->VidPnTargetId == 0)
            DisplayPower(p->Input.Active != 0);
    }
    return st;
}
static NTSTATUS APIENTRY DContentType(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETTARGETCONTENTTYPE a)
{
    UNREFERENCED_PARAMETER(h);
    UNREFERENCED_PARAMETER(a);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY DCopyProtection(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETTARGETANALOGCOPYPROTECTION a)
{
    UNREFERENCED_PARAMETER(h);
    UNREFERENCED_PARAMETER(a);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY DTargetGamma(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETTARGETGAMMA a)
{
    UNREFERENCED_PARAMETER(h);
    static LONG n;
    if (InterlockedIncrement(&n) <= 20)
        L("SetTargetGamma type %u", a->GammaRamp.Type);
    SetRamp(&a->GammaRamp);
    return STATUS_SUCCESS;
}
static BOOLEAN ServiceFlag(PUNICODE_STRING path, PCWSTR name, BOOLEAN absent)
{
    OBJECT_ATTRIBUTES a;
    UNICODE_STRING n;
    HANDLE key;
    ULONG got = 0;
    ULONG buf[8];
    KEY_VALUE_PARTIAL_INFORMATION *v = (PVOID)buf;
    InitializeObjectAttributes(&a, path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_READ, &a)))
        return absent;
    RtlInitUnicodeString(&n, name);
    NTSTATUS st = ZwQueryValueKey(key, &n, KeyValuePartialInformation, v, sizeof buf, &got);
    ZwClose(key);
    if (st == STATUS_OBJECT_NAME_NOT_FOUND)
        return absent;
    return NT_SUCCESS(st) && v->Type == REG_DWORD && v->DataLength == 4 && *(ULONG *)v->Data == 1;
}

/* ---------- children ---------- */
static NTSTATUS DChildRel(IN_CONST_PVOID c, PDXGK_CHILD_DESCRIPTOR r, ULONG n) { UNREFERENCED_PARAMETER(c); if (n < 2 * sizeof *r) return STATUS_BUFFER_TOO_SMALL; r[0].ChildDeviceType = TypeVideoOutput; r[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_INTERNAL;
    r[0].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE; r[0].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE; r[0].ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected; r[0].AcpiUid = 0; r[0].ChildUid = 0; L("QueryChildRelations size=%u", n); return STATUS_SUCCESS; }
static NTSTATUS DChildStatus(IN_CONST_PVOID c, INOUT_PDXGK_CHILD_STATUS s, IN_BOOLEAN nd) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(nd); { ONCE(20) L("QueryChildStatus type=%u uid=%u", s->Type, s->ChildUid); } if (s->Type == StatusConnection) s->HotPlug.Connected = TRUE; else if (s->Type == StatusRotation) s->Rotation.Angle = 0; else return STATUS_NOT_SUPPORTED; return STATUS_SUCCESS; }
#include "edid.h"
static NTSTATUS DDescriptor(IN_CONST_PVOID c, IN_ULONG u, INOUT_PDXGK_DEVICE_DESCRIPTOR d)
{
    UNREFERENCED_PARAMETER(c);
    if (g_Hdr && u == 0 && d->DescriptorOffset < sizeof kEdid) {
        ULONG n = min(d->DescriptorLength, (ULONG)sizeof kEdid - d->DescriptorOffset);
        RtlCopyMemory(d->DescriptorBuffer, kEdid + d->DescriptorOffset, n);
        ONCE(10) L("QueryDeviceDescriptor offset=%u length=%u", d->DescriptorOffset, d->DescriptorLength);
        return STATUS_SUCCESS;
    }
    ONCE(10) L("QueryDeviceDescriptor uid=%u -> none", u);
    return STATUS_MONITOR_NO_DESCRIPTOR;
}

/* ---------- wrapped Qualcomm functions ---------- */
static VOID SegAdd(ULONG id, ULONG64 base, ULONG64 size, ULONG64 commit, ULONG fl, BOOLEAN aper, ULONG64 cpu) { L("SEGMENT %u base=%llx cpu=%llx size=%llx commit=%llx flags=%x aper=%u", id, base, cpu, size, commit, fl, aper); if (id > SEG_MAX) return;
    if (aper && !g_Seg[id].Pfn) { ULONG64 pg = size >> 12; if (pg > 0x400000) pg = 0x400000; g_Seg[id].Pfn = ExAllocatePool2(POOL_FLAG_NON_PAGED, pg * 4, TAG); g_Seg[id].Pages = g_Seg[id].Pfn ? (ULONG)pg : 0; }
    g_Seg[id].Base = base; g_Seg[id].Size = size; g_Seg[id].Flags = fl; g_Seg[id].Aper = aper; }
/* Only SpeedThread owns the MMIO reads. QueryAdapterInfo can run during power transitions. */
static volatile LONG g_CoreKHz;
static PCALLBACK_OBJECT g_ThermalCallback;
static VOID ThermalOpen(VOID) {
    UNICODE_STRING name; OBJECT_ATTRIBUTES attr;
    if (g_ThermalCallback) return;
    RtlInitUnicodeString(&name, ELISH_THERMAL_CALLBACK);
    InitializeObjectAttributes(&attr, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_PERMANENT, NULL, NULL);
    NTSTATUS status = ExCreateCallback(&g_ThermalCallback, &attr, FALSE, TRUE);
    L("thermal callback open -> %08x object=%p", status, g_ThermalCallback);
}
static BOOLEAN ThermalGpu(LONG *deci_c) {
    ELISH_THERMAL_SAMPLE sample;
    RtlZeroMemory(&sample, sizeof sample);
    sample.Size = sizeof sample; sample.Version = ELISH_THERMAL_VERSION;
    if (g_ThermalCallback) ExNotifyCallback(g_ThermalCallback, &sample, NULL);
    if (!(sample.ValidMask & (1u << 15)) ||
        KeQueryInterruptTime() - sample.Tick100ns > ELISH_THERMAL_MAX_AGE ||
        sample.SensorDeciC[15] < 0 || sample.SensorDeciC[15] > 1500) return FALSE;
    *deci_c = sample.SensorDeciC[15]; return TRUE;
}
static NTSTATUS APIENTRY WQueryAdapterInfo(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_QUERYADAPTERINFO a) {
    if (a->Type == DXGKQAITYPE_INTEGRATED_DISPLAY_DESCRIPTOR || a->Type == DXGKQAITYPE_INTEGRATED_DISPLAY_DESCRIPTOR2 || a->Type == DXGKQAITYPE_DISPLAYID_DESCRIPTOR || a->Type == DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES || a->Type == DXGKQAITYPE_QUERYTARGETGAMMACAPS || a->Type == DXGKQAITYPE_SCANOUT_CAPS) { L("QAI display type %u declined", a->Type); return STATUS_NOT_SUPPORTED; }
    if (a->Type == DXGKQAITYPE_ADAPTERPERFDATA || a->Type == DXGKQAITYPE_ADAPTERPERFDATA_CAPS) {
        ULONG need = a->Type == DXGKQAITYPE_ADAPTERPERFDATA ? sizeof(DXGK_ADAPTER_PERFDATA) : sizeof(DXGK_ADAPTER_PERFDATACAPS);
        if (!a->pOutputData || a->OutputDataSize < need) return STATUS_BUFFER_TOO_SMALL;
        NTSTATUS vendor = O.DxgkDdiQueryAdapterInfo(h, a);
        if (!NT_SUCCESS(vendor)) RtlZeroMemory(a->pOutputData, need);
        if (a->Type == DXGKQAITYPE_ADAPTERPERFDATA) {
            LONG temp;
            if (!ThermalGpu(&temp)) return STATUS_DEVICE_NOT_READY;
            ((DXGK_ADAPTER_PERFDATA *)a->pOutputData)->Temperature = (ULONG)temp;
        } else {
            DXGK_ADAPTER_PERFDATACAPS *caps = a->pOutputData;
            /* Same limits as the former elish GPU; telemetry, not a new cooling policy. */
            caps->TemperatureMax = 1150;
            caps->TemperatureWarning = 950;
        }
        return STATUS_SUCCESS;
    }
    NTSTATUS st = O.DxgkDdiQueryAdapterInfo(h, a); { ONCE(80) L("QAI type=%u out=%u -> %08x", a->Type, a->OutputDataSize, st); } if (!NT_SUCCESS(st)) return st;
    if (a->Type == DXGKQAITYPE_NODEPERFDATA && a->pOutputData && a->OutputDataSize >= sizeof(ULONGLONG)) {
        DXGK_NODE_PERFDATA *p = a->pOutputData;
        LONG khz = InterlockedCompareExchange(&g_CoreKHz,0,0);
        if (g_Started && khz > 0) p->Frequency = (ULONGLONG)khz * 1000;
    }
    if (g_Hdr && a->Type == DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION && a->OutputDataSize >= sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION)) ((DXGK_DISPLAY_DRIVERCAPS_EXTENSION *)a->pOutputData)->HdrARGB10ScanoutSupport = 1;
    if (a->Type == DXGKQAITYPE_DRIVERCAPS) { DXGK_DRIVERCAPS *c = a->pOutputData; const ULONG *w = a->pOutputData; for (ULONG i = 0; i + 8 <= a->OutputDataSize / 4; i += 8) L("  caps+%03x %x %x %x %x %x %x %x %x", i * 4, w[i], w[i+1], w[i+2], w[i+3], w[i+4], w[i+5], w[i+6], w[i+7]);
        L("caps before: wddm=%x flip=%x maxq=%u nonvga=%u rot=%u direct=%u mpo=%u planes=%u ptr=%ux%u/%x", c->WDDMVersion, c->FlipCaps.Value, c->MaxQueuedFlipOnVSync, c->SupportNonVGA, c->SupportSmoothRotation, c->SupportDirectFlip, c->SupportMultiPlaneOverlay, c->MaxOverlayPlanes, c->MaxPointerWidth, c->MaxPointerHeight, c->PointerCaps.Value);
        c->MaxPointerWidth = c->MaxPointerHeight = 0; c->PointerCaps.Value = 0; c->MaxOverlays = 0; c->FlipCaps.Value = 0; c->FlipCaps.FlipOnVSyncMmIo = 1; c->MaxQueuedFlipOnVSync = 1; c->SupportNonVGA = TRUE; if (g_Hdr) { c->ColorTransformCaps.Transform_3x4Matrix = 1; c->ColorTransformCaps.Transform_3x4Matrix_WideColor = 1; c->ColorTransformCaps.Transform_3x4Matrix_HighColor = 1; } c->SupportSmoothRotation = TRUE; c->SupportDirectFlip = TRUE;
        c->SupportMultiPlaneOverlay = FALSE; c->SupportMultiPlaneOverlayImmediateFlip = FALSE; c->MaxOverlayPlanes = 0; c->MaxQueuedMultiPlaneOverlayFlipVSync = 0; }
    else if (a->Type == DXGKQAITYPE_QUERYSEGMENT4) { DXGK_QUERYSEGMENTOUT4 *s = a->pOutputData; if (s->pSegmentDescriptor) for (ULONG i = 0; i < s->NbSegment; ++i) { DXGK_SEGMENTDESCRIPTOR4 *d = (PVOID)((PUCHAR)s->pSegmentDescriptor + i * s->SegmentDescriptorStride);
            SegAdd(i + 1, d->BaseAddress.QuadPart, d->Size, d->CommitLimit, d->Flags.Value, d->Flags.Aperture, d->CpuTranslatedAddress.QuadPart); } }
    else if (a->Type == DXGKQAITYPE_QUERYSEGMENT3) { DXGK_QUERYSEGMENTOUT3 *s = a->pOutputData; if (s->pSegmentDescriptor) for (ULONG i = 0; i < s->NbSegment; ++i) { DXGK_SEGMENTDESCRIPTOR3 *d = &s->pSegmentDescriptor[i]; SegAdd(i + 1, d->BaseAddress.QuadPart, d->Size, d->CommitLimit, d->Flags.Value, d->Flags.Aperture, d->CpuTranslatedAddress.QuadPart); } }
    else if (a->Type == DXGKQAITYPE_GPUMMUCAPS) { DXGK_GPUMMUCAPS *c = a->pOutputData; L("MMU caps %x", c->Value); c->InvalidTlbEntriesNotCached = 0; }   /* empty addresses are blank pages here (UpdatePt), so Windows must flush when it maps them */
    return st; }
static VOID MapPages(ULONG seg, ULONG64 first, ULONG64 n, const PFN_NUMBER *pf, ULONG64 contig) { if (seg > SEG_MAX || !g_Seg[seg].Pfn) return; for (ULONG64 i = 0; i < n && first + i < g_Seg[seg].Pages; ++i) g_Seg[seg].Pfn[first + i] = pf ? (ULONG)pf[i] : contig ? (ULONG)(contig + i) : 0; InterlockedIncrement(&g_MapGen); }
/* Freed GPU memory points at a blank 64 KB block instead of nothing. The 650's colour cache can still touch a surface after Windows has freed it (closing or opening browser tabs); with no page
 * behind the address the GPU faults, Qualcomm's driver stops it, and the failed reset is a bugcheck. 64 KB, aligned, because the driver marks large-page entries as contiguous. */
static ULONG64 g_BlankPfn, g_BlankPt; static volatile LONG g_BlankN; static PUCHAR g_Img;
static VOID BlankInit(VOID) { PHYSICAL_ADDRESS lo, hi, no; lo.QuadPart = no.QuadPart = 0; hi.QuadPart = 0xFFFFFFFFFll; if (g_BlankPfn) return; PUCHAR p = MmAllocateContiguousMemorySpecifyCache(0x30000, lo, hi, no, MmWriteCombined);   /* write-combined: nothing stays in the CPU cache */
    if (p && g_Img && *(ULONG *)(g_Img + 0x311080) == 0xF940002D) { ULONG64 pa = MmGetPhysicalAddress(p).QuadPart, b = (pa + 0xFFFF) & ~0xFFFFull; DXGK_PTE e; RtlZeroMemory(p, 0x30000); e.Flags = 0; e.Valid = e.CacheCoherent = e.NoExecute = 1; e.PageAddress = b >> 12;
        ULONG64 hw = ((ULONG64 (*)(PVOID, DXGK_PTE *, ULONG))(g_Img + 0x311080))(NULL, &e, 0), *t = (ULONG64 *)(p + (b - pa) + 0x10000); if (b + 0x14000 <= pa + 0x30000 && (hw & 0xFFFFFFFFF003ull) == (b | 3)) { for (ULONG i = 0; i < 2048; ++i) t[i] = hw; KeMemoryBarrier(); g_BlankPt = (b >> 12) + 16; g_BlankPfn = b >> 12; } L("blank block: page %llx, table %llx, entry %llx", g_BlankPfn, g_BlankPt, hw); } }
/* level 0: single pages; level 1: whole 2 MB regions, which get a table full of blank pages (Qualcomm's function at 311080 makes the hardware entry) */
static NTSTATUS UpdatePt(HANDLE h, IN_PDXGKARG_BUILDPAGINGBUFFER a) { DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u = &a->UpdatePageTable; DXGK_PTE *old = u->pPageTableEntries, *t; ULONG n = u->Flags.Repeat ? 1 : u->NumPageTableEntries, i, c = 0, v = u->PageTableLevel;
    if (g_BlankPfn && v < 2 && old && u->NumPageTableEntries) for (i = 0; i < n; ++i) c += !old[i].Valid;
    { ONCE(24) L("PT level=%u n=%u flags=%x empty=%u first=%llx/%llx va=%llx", v, u->NumPageTableEntries, *(UINT *)&u->Flags, c, old ? old[0].Flags : 0, old ? old[0].PageAddress : 0, u->FirstPteVirtualAddress); }
    if (!c || !(t = ExAllocatePool2(POOL_FLAG_NON_PAGED, n * sizeof *t, TAG))) return O.DxgkDdiBuildPagingBuffer(h, a);
    for (i = 0; i < n; ++i) { t[i] = old[i]; if (!t[i].Valid) { t[i].Flags = 0; t[i].Valid = 1; if (v) t[i].PageTableAddress = g_BlankPt; else { t[i].CacheCoherent = 1; t[i].NoExecute = 1; t[i].PageAddress = g_BlankPfn; } } }
    InterlockedAdd(&g_BlankN, (LONG)c); u->pPageTableEntries = t; NTSTATUS st = O.DxgkDdiBuildPagingBuffer(h, a); u->pPageTableEntries = old; ExFreePool(t); return st; }
static NTSTATUS APIENTRY WBuildPaging(IN_CONST_HANDLE h, IN_PDXGKARG_BUILDPAGINGBUFFER a) {
    switch (a->Operation) {
    case DXGK_OPERATION_MAP_APERTURE_SEGMENT: { ONCE(24) L("MAPAPER al=%p seg=%u off=%llx n=%llx mdl=%p mo=%x fl=%x", a->MapApertureSegment.hAllocation, a->MapApertureSegment.SegmentId, (ULONG64)a->MapApertureSegment.OffsetInPages, (ULONG64)a->MapApertureSegment.NumberOfPages, a->MapApertureSegment.pMdl, a->MapApertureSegment.MdlOffset, a->MapApertureSegment.Flags.Value); }
        MapPages(a->MapApertureSegment.SegmentId, a->MapApertureSegment.OffsetInPages, a->MapApertureSegment.NumberOfPages, MmGetMdlPfnArray(a->MapApertureSegment.pMdl) + a->MapApertureSegment.MdlOffset, 0); break;
    case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT: MapPages(a->UnmapApertureSegment.SegmentId, a->UnmapApertureSegment.OffsetInPages, a->UnmapApertureSegment.NumberOfPages, NULL, 0); break;
    case DXGK_OPERATION_MAP_APERTURE_SEGMENT2: { ONCE(24) L("MAPAPER2 al=%p seg=%u off=%llx n=%llx contig=%u ao=%x", a->MapApertureSegment2.hAllocation, a->MapApertureSegment2.SegmentId, (ULONG64)a->MapApertureSegment2.OffsetInPages, (ULONG64)a->MapApertureSegment2.NumberOfPages, a->MapApertureSegment2.Adl.Flags.Contiguous, a->MapApertureSegment2.AdlOffset); }
        if (a->MapApertureSegment2.Adl.Flags.Contiguous) MapPages(a->MapApertureSegment2.SegmentId, a->MapApertureSegment2.OffsetInPages, a->MapApertureSegment2.NumberOfPages, NULL, a->MapApertureSegment2.Adl.BasePageNumber + a->MapApertureSegment2.AdlOffset);
        else MapPages(a->MapApertureSegment2.SegmentId, a->MapApertureSegment2.OffsetInPages, a->MapApertureSegment2.NumberOfPages, (const PFN_NUMBER *)a->MapApertureSegment2.Adl.Pages + a->MapApertureSegment2.AdlOffset, 0); break;
    case DXGK_OPERATION_UPDATE_PAGE_TABLE: return UpdatePt(h, a);
    default: { ONCE(30) L("PAGING op=%u", a->Operation); } }
    return O.DxgkDdiBuildPagingBuffer(h, a); }
#ifdef TEST_GUARD       /* test builds: QCDX is started by hand once per boot, so that a crash never repeats at the next boot. Not before StartDevice: AddDevice insists on Start == 3 */
static VOID Guard(VOID) { UNICODE_STRING n, v; OBJECT_ATTRIBUTES oa; HANDLE h; ULONG four = 4; RtlInitUnicodeString(&n, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\QCDX"); RtlInitUnicodeString(&v, L"Start"); InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_ALL_ACCESS, &oa))) { NTSTATUS st = ZwSetValueKey(h, &v, 0, REG_DWORD, &four, 4); ZwFlushKey(h); ZwClose(h); L("test guard: QCDX start disabled for next boot -> %08x", st); } }
#elif defined(ELISH_MERGED)
/* Count interrupted boots from DriverEntry, including failures before WStart.
 * The explicit service Start setting remains under installer control. */
static BOOLEAN UpdateGuard(BOOLEAN begin)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\QCDX");
    UNICODE_STRING value = RTL_CONSTANT_STRING(L"ElishFailedStarts");
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    ULONG buf[8], got, count = 0;
    PKEY_VALUE_PARTIAL_INFORMATION info = (PVOID)buf;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_QUERY_VALUE | KEY_SET_VALUE, &oa))) return FALSE;
    NTSTATUS st = ZwQueryValueKey(h, &value, KeyValuePartialInformation, info, sizeof buf, &got);
    if (NT_SUCCESS(st) && info->Type == REG_DWORD && info->DataLength == sizeof count)
        count = *(PULONG)info->Data;
    BOOLEAN skip = begin && count >= 2;
    count = begin && !skip ? count + 1 : 0;
    st = ZwSetValueKey(h, &value, 0, REG_DWORD, &count, sizeof count);
    if (NT_SUCCESS(st)) st = ZwFlushKey(h);
    ZwClose(h);
    return !skip && NT_SUCCESS(st);
}

static NTSTATUS GuardShutdown(PDEVICE_OBJECT device, PIRP irp)
{
    UNREFERENCED_PARAMETER(device);
    UpdateGuard(FALSE);
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}
/* The legacy elish MDSS driver also observes 0x400 while idle on CB4.
 * Segment-relative address zero is valid. Count a successful DPU latch. */
static VOID ReadClock(VOID) {
    PHYSICAL_ADDRESS base; base.QuadPart=0x03D90000;
    PUCHAR cc=MmMapIoSpaceEx(base,0x1000,PAGE_READWRITE|PAGE_NOCACHE);
    if (!cc) return;
    for (ULONG i=0;i<2;i++) {
        PUCHAR p=cc+0x100*i;
        ULONG mode=READ_REGISTER_ULONG((PULONG)p), l=READ_REGISTER_ULONG((PULONG)(p+0x04));
        ULONG alpha=READ_REGISTER_ULONG((PULONG)(p+0x40));
        L("GPUCC PLL%u mode=%08x L=%x alpha=%x VCO_kHz=%llu", i,mode,l,alpha,19200ULL*((l&65535ULL)*65536+(alpha&65535))/65536);
    }
    MmUnmapIoSpace(cc,0x1000);
}
static VOID GuardThread(PVOID c) {
    UNREFERENCED_PARAMETER(c);
    LARGE_INTEGER t;
    for (ULONG retry=0; retry<12; ++retry) {
        t.QuadPart = retry ? -50000000LL : -900000000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        if (!g_Started || !g_DpuOk || g_Fail) break;
        ULONG fsr=RegR(D.Smmu, CBR(&D, 0x58));
        L("guard check ticks=%d latched=%d shown=%llx failed=%d fsr=%x", g_Ticks, g_ShownSeq, g_ShownAddr, g_Fail, fsr);
        if (fsr & ~0x400u) break;
        ReadClock();
        if (g_Ticks>0 && g_ShownSeq>0 && g_CurWin<WIN_CNT) { L("start guard: 90 good seconds, cleared=%u", UpdateGuard(FALSE)); break; }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID Guard(VOID) { static LONG once; HANDLE h; if (InterlockedExchange(&once, 1)) return; if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, GuardThread, NULL))) ZwClose(h); }
#else
#define Guard()
#endif
static VOID QcErrors(const char *who, NTSTATUS status) { static ULONG seen; ULONG n = g_Img ? *(ULONG *)(g_Img + 0x2E7F20) : 0; if (n > seen + 16) seen = n - 16;   /* ring of 16 */
    for (; seen < n; ++seen) L("%s: Qualcomm error line %u at %x (DDI=%08x)", who, *(ULONG *)(g_Img + 0x2E7F28 + (seen & 15) * 8), *(ULONG *)(g_Img + 0x2E7F2C + (seen & 15) * 8), status); }
#include "gpu_restart.h"
static NTSTATUS APIENTRY WResetEngine(IN_CONST_HANDLE h, INOUT_PDXGKARG_RESETENGINE a) { StartResetWatch(); NTSTATUS st = O.DxgkDdiResetEngine(h, a); L("ResetEngine -> %08x", st); QcErrors("ResetEngine",st); return st; }
static NTSTATUS APIENTRY WResetTimeout(IN_CONST_HANDLE h) { StartResetWatch(); NTSTATUS st = O.DxgkDdiResetFromTimeout(h); L("ResetFromTimeout -> %08x", st); QcErrors("ResetFromTimeout",st); return st; }
static NTSTATUS WAdd(IN_CONST_PDEVICE_OBJECT p, OUT_PPVOID c) { NTSTATUS st = O.DxgkDdiAddDevice(p, c); L("AddDevice -> %08x ctx=%p", st, *c); QcErrors("AddDevice",st); return st; }
NTSTATUS GpuPwrWait(VOID);
static NTSTATUS WStart(IN_CONST_PVOID c, IN_PDXGK_START_INFO si, IN_PDXGKRNL_INTERFACE k, OUT_PULONG ns, OUT_PULONG nc) { L("StartDevice..."); Guard();
#ifdef ELISH_MERGED
    { NTSTATUS z = GpuPwrWait(); if (z != STATUS_SUCCESS) return STATUS_DEVICE_NOT_READY; L("GPU power and security firmware ready -> %08x", z); }
#endif
    ThermalOpen();
    BlankInit(); PHYSICAL_ADDRESS a; NTSTATUS st = O.DxgkDdiStartDevice(c, si, k, ns, nc); L("Qualcomm StartDevice -> %08x sources=%u children=%u", st, *ns, *nc); QcErrors("StartDevice",st); if (!NT_SUCCESS(st)) return st;
    RtlCopyMemory(&K, k, min(k->Size, sizeof K)); NTSTATUS s2 = K.DxgkCbAcquirePostDisplayOwnership(K.DeviceHandle, &g_Post); L("POST -> %08x %ux%u pitch=%u fmt=%u pa=%llx", s2, g_Post.Width, g_Post.Height, g_Post.Pitch, g_Post.ColorFormat, g_Post.PhysicAddress.QuadPart);
    if (!NT_SUCCESS(s2)) RtlZeroMemory(&g_Post, sizeof g_Post);
    if (g_Post.Width && (g_Post.Width != ELISH_W || g_Post.Height != ELISH_H || g_Post.Pitch != ELISH_PITCH || g_Post.PhysicAddress.QuadPart != ELISH_FB_PA)) goto badDisplay;
    if (!g_Post.Width) { g_Post.Width = ELISH_W; g_Post.Height = ELISH_H; g_Post.Pitch = ELISH_PITCH; g_Post.ColorFormat = D3DDDIFMT_X8R8G8B8; g_Post.PhysicAddress.QuadPart = ELISH_FB_PA; g_Post.TargetId = 0; g_Post.AcpiId = 0; }
    a.QuadPart = ELISH_FB_PA; if (!g_Fb) g_Fb = MmMapIoSpaceEx(a, ELISH_PITCH * ELISH_H, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!g_DpuOk) { s2 = DpuOpen(&D); L("DPU open -> %08x bank=%u src0=%x stride=%u", s2, D.Cb, D.Mdss ? RegR(D.Mdss, REG_SRC0) : 0, D.Mdss ? RegR(D.Mdss, REG_STRIDE) : 0); if (D.Mdss) {
            for (ULONG j = 0x5000; j <= 0x7000; j += 0x2000)
                L("VIG %x size=%x xy=%x base=%x pitch=%x unpack=%x active=%x", j, RegR(D.Mdss,j), RegR(D.Mdss,j+8), RegR(D.Mdss,j+0x14), RegR(D.Mdss,j+0x24), RegR(D.Mdss,j+0x34), RegR(D.Mdss,0x20f4));
        }
        if (NT_SUCCESS(s2)) { s2 = DpuMmuOn(&D); L("display mapping on -> %08x", s2); g_DpuOk = NT_SUCCESS(s2); } if (!g_DpuOk) { DpuClose(&D); RtlZeroMemory(&D, sizeof D); } }
    if (!g_DpuOk || !g_Fb) goto badDisplay;
    if (g_Hdr && !g_HdrLutReady) {
        LONG64 begin=KeQueryPerformanceCounter(NULL).QuadPart;
        DspPrepareHdr(D.Mdss);
        L("HDR LUT prepared before presentation in %u us",(ULONG)((KeQueryPerformanceCounter(NULL).QuadPart-begin)*1000000/g_Qf));
    }
    g_SourceVisible=TRUE;g_HdrSynced=FALSE;ScanoutInvalidate();
    PanelStart(); if (!g_Timer) g_Timer = ExAllocateTimer(VsTimer, NULL, EX_TIMER_HIGH_RESOLUTION); if (!g_Timer) goto badDisplay; *ns = 1; *nc = 1; g_PendAddr = g_ShownAddr = 0; g_Ticks = g_Flips = 0; g_Started = TRUE; return STATUS_SUCCESS;
badDisplay:
    ToFramebuffer(); O.DxgkDdiStopDevice(c); return STATUS_DEVICE_CONFIGURATION_ERROR; }
static VOID Quiet(VOID) { g_Started = FALSE; g_VsyncOn = 0; if (g_Timer) ExCancelTimer(g_Timer, NULL); if (g_DpuOk) ScanResume(&D); ToFramebuffer(); }
static NTSTATUS WStop(IN_CONST_PVOID c) { L("StopDevice"); Quiet(); return O.DxgkDdiStopDevice(c); }
static NTSTATUS WStopPost(PVOID c, D3DDDI_VIDEO_PRESENT_TARGET_ID t, PDXGK_DISPLAY_INFORMATION i) { UNREFERENCED_PARAMETER(t); L("StopDeviceAndReleasePost"); Quiet(); *i = g_Post; return O.DxgkDdiStopDevice(c); }
static VOID WReset(IN_CONST_PVOID c) { ToFramebuffer(); if (O.DxgkDdiResetDevice) O.DxgkDdiResetDevice(c); }
static NTSTATUS APIENTRY WSysEnable(PVOID c, D3DDDI_VIDEO_PRESENT_TARGET_ID t, PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS f, UINT *w, UINT *hh, D3DDDIFORMAT *fm) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(f); g_Started = FALSE; if (g_DpuOk) ScanResume(&D); ToFramebuffer(); *w = ELISH_W; *hh = ELISH_H; *fm = D3DDDIFMT_X8R8G8B8; return g_Fb ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL; }
static VOID APIENTRY WSysWrite(PVOID c, PVOID s, UINT w, UINT h, UINT st, UINT x, UINT y) { UNREFERENCED_PARAMETER(c); if (!g_Fb) return; for (UINT r = 0; r < h && y + r < ELISH_H; ++r) for (UINT i = 0; i < w && x + i < ELISH_W; ++i) ((volatile ULONG *)(g_Fb + (y + r) * ELISH_PITCH))[x + i] = ((ULONG *)((PUCHAR)s + r * st))[i]; }
static VOID DisplayPower(BOOLEAN on) {
        if (on && g_DpuOk) {
            BOOLEAN paused = g_ScanPaused;
            ULONG frame = RegR(D.Mdss, 0x6b8ac);
            ScanResume(&D);
            if (paused && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                LARGE_INTEGER delay; delay.QuadPart = -250000;
                KeDelayExecutionThread(KernelMode, FALSE, &delay);
                L("scanout resume frame=%u->%u intf=%x/%x", frame, RegR(D.Mdss, 0x6b8ac),
                  RegR(D.Mdss, 0x6b800), RegR(D.Mdss, 0x6c000));
            }
        }
        InterlockedExchange(&g_DisplayOff, !on);
        if (g_Timer) {
            if (!on) ExCancelTimer(g_Timer, NULL);
            else if (g_Started && g_VsyncOn) ExSetTimer(g_Timer, -160000, 0, NULL);
        }
        KeSetEvent(&g_SpeedWake, IO_NO_INCREMENT, FALSE);
        InterlockedExchange(&g_LightWant, on);
        if (g_PanelOk) PanelKick();
        if (!on && g_DpuOk && !g_ScanPaused) {
            /* SetTimings(inactive) can precede SourceVisibility(FALSE). Retire
             * the desktop while the interface still runs, before Windows can
             * release its primary. Otherwise the later visibility flush never
             * latches and returns STATUS_IO_TIMEOUT with timing already off. */
            DXGKARG_SETVIDPNSOURCEVISIBILITY hidden = {0};
            NTSTATUS blank = DVisibility(NULL, &hidden);
            if (!NT_SUCCESS(blank)) {
                L("scanout pause skipped: black visibility failed=%08x", blank);
                return;
            }
            NTSTATUS scan = ScanPause(&D);
            L("scanout pause=%08x paused=%u intf=%x/%x frame=%u/%u", scan, g_ScanPaused,
              RegR(D.Mdss, 0x6b800), RegR(D.Mdss, 0x6c000),
              RegR(D.Mdss, 0x6b8ac), RegR(D.Mdss, 0x6c0ac));
        }
}
static NTSTATUS WPower(IN_CONST_PVOID c, IN_ULONG u, IN_DEVICE_POWER_STATE p, IN_POWER_ACTION ac) { L("SetPowerState uid=%x D%d action=%u", u, (int)p - 1, ac);
    if (u == 0) { DisplayPower(p == PowerDeviceD0); return STATUS_SUCCESS; }
    return O.DxgkDdiSetPowerState(c, u, p, ac);
}
static NTSTATUS WQueryInterface(IN_CONST_PVOID c, IN_PQUERY_INTERFACE q) { const GUID *g = q->InterfaceType; static const ULONG no[] = { 0x2564AA4F /*I2C*/, 0x197A4A6E /*BRIGHTNESS_3*/, 0xBF4672DE /*OPM*/, 0x7F098726 /*OPM_2*/ };
    if (g->Data1 == 0xFDE5BBA4 || g->Data1 == 0x148A3C98) { NTSTATUS b = Brightness(q, g->Data1 == 0x148A3C98 ? 2 : 1); L("QueryInterface brightness %08x v%u -> %08x", g->Data1, q->Version, b); return b; }
    for (ULONG i = 0; i < RTL_NUMBER_OF(no); ++i) if (g->Data1 == no[i]) { L("QueryInterface %08x declined", g->Data1); return STATUS_NOT_SUPPORTED; } NTSTATUS st = O.DxgkDdiQueryInterface(c, q); L("QueryInterface %08x -> %08x", g->Data1, st); return st; }

/* No hardware cursor (PointerCaps = 0), but both must exist: ADAPTER_DISPLAY::CreateDisplayCore takes a driver without them for render-only and then refuses it for having VidPn functions */
static NTSTATUS APIENTRY DPointerPos(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETPOINTERPOSITION a) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); return STATUS_SUCCESS; }
static NTSTATUS APIENTRY DPointerShape(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_SETPOINTERSHAPE a) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(a); return STATUS_NOT_SUPPORTED; }

/* Mandatory since WDDM 2.1: DXGMONITOR::_UpdateLinkInfo turns "missing" into C00000BB, which fails the monitor and with it the whole adapter. Plain 8-bit SDR panel, no optional link features */
static NTSTATUS APIENTRY DLinkInfo(IN_CONST_HANDLE h, INOUT_PDXGKARG_UPDATEMONITORLINKINFO a)
{
    UNREFERENCED_PARAMETER(h);
    a->MonitorLinkInfo.Capabilities.Value = 0;
    RtlZeroMemory(&a->MonitorLinkInfo.DitheringSupport, sizeof a->MonitorLinkInfo.DitheringSupport);
    L("UpdateMonitorLinkInfo target=%u hints=%x", a->VideoPresentTargetId, a->MonitorLinkInfo.UsageHints.Value);
    if (g_Hdr) {
        a->MonitorLinkInfo.Capabilities.WideColorSpace = 1;
        a->MonitorLinkInfo.Capabilities.HighColorSpace = 1;
        a->MonitorLinkInfo.DitheringSupport.Rgb = D3DKMDT_BITS_PER_COMPONENT_10; /* the panel takes 8 */
    }
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY DColorimetry(IN_CONST_HANDLE h, D3DDDI_VIDEO_PRESENT_TARGET_ID t, DXGK_COLORIMETRY c) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(c); return STATUS_SUCCESS; }

/* Primary surface creation is Qualcomm's: log its answers */
static NTSTATUS APIENTRY WStdAlloc(IN_CONST_HANDLE h, INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA a) { NTSTATUS st = O.DxgkDdiGetStandardAllocationDriverData(h, a); static LONG n; LONG c = InterlockedIncrement(&n);
    if (c <= 40 || !NT_SUCCESS(st)) { L("StandardAllocation type=%u -> %08x priv=%u/%u", a->StandardAllocationType, st, a->AllocationPrivateDriverDataSize, a->ResourcePrivateDriverDataSize);
        if (a->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE && a->pCreateSharedPrimarySurfaceData) L("  shared primary %ux%u fmt=%u src=%u", a->pCreateSharedPrimarySurfaceData->Width, a->pCreateSharedPrimarySurfaceData->Height, a->pCreateSharedPrimarySurfaceData->Format, a->pCreateSharedPrimarySurfaceData->VidPnSourceId); }
    QcErrors("StandardAllocation",st); return st; }
static NTSTATUS APIENTRY WCreateAlloc(IN_CONST_HANDLE h, INOUT_PDXGKARG_CREATEALLOCATION a) { NTSTATUS st = O.DxgkDdiCreateAllocation(h, a); if (!NT_SUCCESS(st)) L("CreateAllocation n=%u flags=%x -> %08x", a->NumAllocations, a->Flags.Value, st); QcErrors("CreateAllocation",st); return st; }
static NTSTATUS APIENTRY WOpenAlloc(IN_CONST_HANDLE h, IN_CONST_PDXGKARG_OPENALLOCATION a) { NTSTATUS st = O.DxgkDdiOpenAllocation(h, a); if (!NT_SUCCESS(st)) L("OpenAllocation n=%u -> %08x", a->NumAllocations, st); QcErrors("OpenAllocation",st); return st; }

/* ---------- attach ---------- */
static NTSTATUS HookInit(PDRIVER_OBJECT drv, PUNICODE_STRING reg, PDRIVER_INITIALIZATION_DATA d, PFN_DXGKINIT real) {
    L("HookInit drv=%p version=%x", drv, d->Version); RtlCopyMemory(&O, d, FIELD_OFFSET(DRIVER_INITIALIZATION_DATA, DxgkDdiSetInterruptTargetPresentId));
#define S(f, v) d->DxgkDdi##f = (PVOID)(v)
    KeInitializeSpinLock(&g_ColorLock); g_Hdr = ServiceFlag(reg, L"ElishHdr", TRUE); L("HDR offered=%u (K81 8-bit dual DSI, DSPP conversion)", g_Hdr);
    S(AddDevice, WAdd); S(StartDevice, WStart); S(StopDevice, WStop); S(ResetDevice, WReset); S(SetPowerState, WPower); S(QueryInterface, WQueryInterface); S(QueryAdapterInfo, WQueryAdapterInfo); S(BuildPagingBuffer, WBuildPaging);
    S(QueryChildRelations, DChildRel); S(QueryChildStatus, DChildStatus); S(QueryDeviceDescriptor, DDescriptor); S(IsSupportedVidPn, DIsSupported); S(RecommendFunctionalVidPn, DRecFunctional); S(EnumVidPnCofuncModality, DEnumCofunc);
    S(SetVidPnSourceAddress, DSetSourceAddress); S(SetVidPnSourceVisibility, DVisibility); S(CommitVidPn, DCommit); S(UpdateActiveVidPnPresentPath, DUpdatePath); S(RecommendMonitorModes, DRecMonitor); S(RecommendVidPnTopology, DRecTopology); S(GetScanLine, DGetScanLine);
    S(ControlInterrupt, DControlInterrupt); S(ControlInterrupt2, DControlInterrupt2); S(ControlInterrupt3, DControlInterrupt3); S(QueryVidPnHWCapability, DHwCap); S(StopDeviceAndReleasePostDisplayOwnership, WStopPost); S(SystemDisplayEnable, WSysEnable); S(SystemDisplayWrite, WSysWrite);
    S(GetStandardAllocationDriverData, WStdAlloc); S(CreateAllocation, WCreateAlloc); S(OpenAllocation, WOpenAlloc);
    if (O.DxgkDdiResetEngine) S(ResetEngine, WResetEngine); if (O.DxgkDdiResetFromTimeout) S(ResetFromTimeout, WResetTimeout);
    S(StopCapture, 0); S(SetPalette, 0); S(SetPointerPosition, DPointerPos); S(SetPointerShape, DPointerShape); S(CreateOverlay, 0); S(UpdateOverlay, 0); S(FlipOverlay, 0); S(DestroyOverlay, 0); S(SetDisplayPrivateDriverFormat, 0); S(GetChildContainerId, 0);
    S(SetVidPnSourceAddressWithMultiPlaneOverlay, 0); S(CheckMultiPlaneOverlaySupport, 0); S(CheckMultiPlaneOverlaySupport2, 0); S(SetVidPnSourceAddressWithMultiPlaneOverlay2, 0); S(CheckMultiPlaneOverlaySupport3, DCheckPlanes); S(SetVidPnSourceAddressWithMultiPlaneOverlay3, DSetSourceAddress3); S(PostMultiPlaneOverlayPresent, DPostPresent);
    S(CreatePeriodicFrameNotification, 0); S(DestroyPeriodicFrameNotification, 0); S(GetMultiPlaneOverlayCaps, DPlaneCaps); S(GetPostCompositionCaps, DPostCaps); S(UpdateMonitorLinkInfo, DLinkInfo); S(SetTimingsFromVidPn, g_Hdr ? DSetTimings : 0); S(SetTargetGamma, g_Hdr ? DTargetGamma : 0); S(SetTargetContentType, g_Hdr ? DContentType : 0); S(SetTargetAnalogCopyProtection, g_Hdr ? DCopyProtection : 0); S(SetTargetAdjustedColorimetry, DColorimetry); S(SetTargetAdjustedColorimetry2, 0);
    S(DisplayDetectControl, 0); S(QueryConnectionChange, 0); S(ExchangePreStartInfo, 0);
    NTSTATUS st = real(drv, reg, d); L("DxgkInitialize -> %08x", st); return st; }

static KEVENT g_VidEvt;
static BOOLEAN g_VidTh;
#define VB_WAKE()      KeSetEvent(&g_VidEvt, IO_NO_INCREMENT, FALSE)
#define VB_REC(dir, p) ((void)0)
#define VB_NOTE(...)   L(__VA_ARGS__)
#include "vidbridge.h"

static VOID VidThread(PVOID c)
{
    ULONG lost = 0, late = 0;
    UNREFERENCED_PARAMETER(c);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    for (;;) {
        KeWaitForSingleObject(&g_VidEvt, Executive, KernelMode, FALSE, NULL);
        for (ULONG k = 0; k < 20 && VbWork(); ++k) {
            LARGE_INTEGER w;
            w.QuadPart = -100000;
            KeDelayExecutionThread(KernelMode, FALSE, &w);
        }
        if (VB.Lost != lost || VB.Late != late) {
            lost = VB.Lost;
            late = VB.Late;
            L("video: %u frames without an answer, %u replies fetched late; frame %x session %x codec %x, %u entries, %u fences, %u pings",
              lost, late, VB.Why[0], VB.Why[1], VB.Why[2], VB.Why[3], VB.Why[4], VB.Why[5]);
        }
    }
}

static VOID VideoStart(PUCHAR img, SIZE_T size)
{
    HANDLE th;
    NTSTATUS st;
    if (size < VB_IS_SLOT + 8)
        return;
    if (!g_VidTh) {
        KeInitializeEvent(&g_VidEvt, SynchronizationEvent, FALSE);
        if (!NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, VidThread, NULL)))
            return;
        ZwClose(th);
        g_VidTh = TRUE;
    }
    st = VbAttach(img);
    L("video translation: %s (%x)", NT_SUCCESS(st) ? "on" : "off, this GPU driver has no video hooks", st);
}

NTSTATUS VidPwrEntry(PDRIVER_OBJECT, PUNICODE_STRING), GpuPwrEntry(PDRIVER_OBJECT, PUNICODE_STRING);
NTKERNELAPI NTSTATUS IoCreateDriver(PUNICODE_STRING, PDRIVER_INITIALIZE);
static PUNICODE_STRING g_Reg;
static NTSTATUS PwrDrv(PDRIVER_OBJECT d, PUNICODE_STRING r) {
    UNREFERENCED_PARAMETER(r);
    NTSTATUS st = GpuPwrEntry(d, g_Reg);
#if defined(ELISH_MERGED) && !defined(TEST_GUARD)
    /* The power helper owns a separate driver object. Leave dxgkrnl's dispatch table alone. */
    PDEVICE_OBJECT notify;
    if (NT_SUCCESS(st) && NT_SUCCESS(IoCreateDevice(d, 0, NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &notify))) {
        d->MajorFunction[IRP_MJ_SHUTDOWN] = GuardShutdown;
        notify->Flags &= ~DO_DEVICE_INITIALIZING;
        if (!NT_SUCCESS(IoRegisterShutdownNotification(notify))) IoDeleteDevice(notify);
    }
#endif
    return st;
}
/* merge_pe.py replaces the entire phone helper with this image. */
volatile const struct { ULONG64 Magic; ULONG SelfRva, OrigEntry; } g_Merge = { 0x4547524D494D55ULL, 0, 0 };
/* elish-qcdx.log of the last start -> elish-qcdx-old.log, so that a crash can be read afterwards */
static VOID KeepOldLog(VOID)
{
    static const WCHAR to[] = L"elish-qcdx-old.log";
    typedef struct { /* FILE_RENAME_INFORMATION: only declared in ntifs.h */
        BOOLEAN ReplaceIfExists;
        HANDLE RootDirectory;
        ULONG FileNameLength;
        WCHAR FileName[1];
    } RENAME;
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    DECLSPEC_ALIGN(8) UCHAR b[sizeof(RENAME) + sizeof to];
    RENAME *i = (PVOID)b;
    RtlInitUnicodeString(&n, LOGNAME);
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenFile(&h, DELETE | SYNCHRONIZE, &oa, &io, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               FILE_SYNCHRONOUS_IO_NONALERT)))
        return;
    RtlZeroMemory(b, sizeof b);
    i->ReplaceIfExists = TRUE;
    i->FileNameLength = sizeof to - sizeof(WCHAR);
    RtlCopyMemory(i->FileName, to, i->FileNameLength);
    ZwSetInformationFile(h, &io, i, sizeof b, FileRenameInformation);
    ZwClose(h);
}

#include "idle_power.h"
#include "fps.h"
NTSTATUS ElishEntry(PDRIVER_OBJECT d, PUNICODE_STRING r) {
    LARGE_INTEGER f; UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE th;
#if defined(ELISH_MERGED) && !defined(TEST_GUARD)
    if (!UpdateGuard(TRUE)) return STATUS_UNSUCCESSFUL;
#endif
    KeQueryPerformanceCounter(&f); g_Qf = f.QuadPart;
    KeInitializeEvent(&g_LogWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_SpeedWake, SynchronizationEvent, FALSE);
    KeInitializeDpc(&g_LogDpc, LogWakeDpc, NULL);
    g_Img = (PUCHAR)(ULONG_PTR)ElishEntry - g_Merge.SelfRva;
    KeepOldLog();
    g_Log = ExAllocatePool2(POOL_FLAG_NON_PAGED, LOG_N * sizeof *g_Log, TAG);
    if (g_Log) {
        RtlInitUnicodeString(&n, LOGNAME);
        InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (NT_SUCCESS(ZwCreateFile(&g_LogH, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                FILE_SHARE_READ, FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
            if (NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, LogThread, NULL))) ZwClose(th);
            else ZwClose(g_LogH);
        }
    }
    IdlePatch(g_Img,r);
    DRIVER_OBJECT dummy = {0};
    VidPwrEntry(&dummy, r);
    g_Step = SpeedSetting(r);
    g_Reg = r;
    NTSTATUS st = IoCreateDriver(NULL, PwrDrv);
    g_Reg = NULL;
    L("GPU power driver -> %08x", st);
    st = IoCreateDriver(NULL, FpsDriver);
    L("FPS counter driver -> %08x", st);
    VideoStart(g_Img, VB_IS_SLOT + 8);
    *(PVOID *)(g_Img + QCDX_SLOT_RVA) = (PVOID)HookInit;
    L("elish K81 dual DSI 1600x2560 120 Hz");
    st = ((PDRIVER_INITIALIZE)(g_Img + g_Merge.OrigEntry))(d, r);
    L("Qualcomm DriverEntry -> %08x", st);
    /* Threads share this image even on DXGK initialization failure. */
    d->DriverUnload = NULL;
    return STATUS_SUCCESS;
}
