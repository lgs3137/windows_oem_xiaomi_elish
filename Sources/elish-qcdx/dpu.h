/* SM8250 (elish) display hardware access: DPU 6.0 pipes VIG0 and VIG1 on CTL0, and the display's own APPS SMMU context bank.
 * Used by elish-display.sys and the stand-alone tests. Everything here may run at any IRQL unless noted. */
#pragma once
#include <ntddk.h>
/* K81 42_02_0a CSOT and 35_02_0b BOE have identical video timings. */
#define ELISH_HTOTAL (1600u + 100u + 26u + 20u)
#define ELISH_VTOTAL (2560u + 26u + 168u + 4u)
#define ELISH_W 1600u
#define ELISH_H 2560u
#define ELISH_PITCH 6400u
#define ELISH_FB_PA 0x9C000000ull
#define ELISH_FB_SIZE 0x03000000u
#define MDSS_PA 0x0AE00000ull
#define SMMU_PA 0x15000000ull
#define REG_FLUSH 0x2018u
#define REG_SRC0 0x5014u
#define REG_FORMAT 0x5030u
#define REG_STRIDE 0x5024u
#define REG_UNPACK 0x5034u
#define IOVA_WIN_BASE 0x40000000u     /* flip windows: WIN_CNT x 32 MB, 4 KB pages */
#define WIN_SIZE 0x02000000u
#define WIN_CNT 8u
#define WIN_PAGES (WIN_SIZE >> 12)
#define PTE_PAGE 0x643ull             /* valid page, AF, outer shareable, EL0/EL1 read-write, MAIR index 0 */
#define PTE_BLOCK 0x641ull
typedef struct { volatile UCHAR *Mdss, *Smmu; ULONG Cb; ULONG64 *Pt; ULONG PtPa; BOOLEAN On; ULONG Old[8]; PVOID Black; ULONG BlackPa; } ELISH_DPU;
static __forceinline ULONG RegR(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((PULONG)(b + o)); }
static __forceinline VOID RegW(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((PULONG)(b + o), v); }
#define CBR(d, o) ((128u + (d)->Cb) * 0x1000u + (o))
/* Table layout (one contiguous, uncached block): L1 page, 4 L2 pages, then WIN_CNT*16 L3 pages for the windows. */
#define PT_BYTES ((5u + WIN_CNT * 16u) << 12)
static __forceinline ULONG64 *WinPte(ELISH_DPU *d, ULONG w) { return d->Pt + 512u * (5u + w * 16u); }
static BOOLEAN DpuSync(ELISH_DPU *d) { RegW(d->Smmu, CBR(d, 0x7F0), 0); for (ULONG i = 0; i < 1000; ++i) { if (!(RegR(d->Smmu, CBR(d, 0x7F4)) & 1)) return TRUE; KeStallExecutionProcessor(1); } return FALSE; }
static BOOLEAN DpuTlbFlush(ELISH_DPU *d) { __dsb(_ARM64_BARRIER_SY); RegW(d->Smmu, CBR(d, 0x618), 0); return DpuSync(d); }
/* PASSIVE_LEVEL. Checks the hardware is in the state UEFI leaves it in; maps nothing for writing until it is. */
static NTSTATUS DpuOpen(ELISH_DPU *d) {
    PHYSICAL_ADDRESS a, lo, hi, z; ULONG i; RtlZeroMemory(d, sizeof *d);
    a.QuadPart = MDSS_PA; d->Mdss = MmMapIoSpaceEx(a, 0x85000, PAGE_READWRITE | PAGE_NOCACHE); a.QuadPart = SMMU_PA; d->Smmu = MmMapIoSpaceEx(a, 0x100000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!d->Mdss || !d->Smmu) return STATUS_INSUFFICIENT_RESOURCES;
    if (RegR(d->Mdss, 0) != 0x60000000) return STATUS_NOT_SUPPORTED;
    /* Both SSPPs share a base. SRC_XY already crops the right half at x=800. */
    for (i = 0; i < 2; ++i) {
        ULONG pipe = 0x5000 + 0x2000 * i;
        if (RegR(d->Mdss, pipe) != ((ELISH_H << 16) | (ELISH_W / 2)) ||
            RegR(d->Mdss, pipe + 8) != i * (ELISH_W / 2) ||
            RegR(d->Mdss, pipe + 0x14) != ELISH_FB_PA || RegR(d->Mdss, pipe + 0x24) != ELISH_PITCH ||
            RegR(d->Mdss, pipe + 0x34) != RegR(d->Mdss, REG_UNPACK)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if ((RegR(d->Mdss, 0x20F4) & 6) != 6) return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (i = 0; i < 87; ++i) if ((RegR(d->Smmu, 0x800 + 4 * i) & 0x80007FFF) == 0x80000820) break;
    if (i == 87 || (RegR(d->Smmu, 0xC00 + 4 * i) & 0x30000)) return STATUS_NOT_FOUND;
    d->Cb = RegR(d->Smmu, 0xC00 + 4 * i) & 0xFF;
    if (d->Cb >= 128) return STATUS_DEVICE_CONFIGURATION_ERROR;
    lo.QuadPart = 0x80000000; hi.QuadPart = 0xFFFFFFFF; z.QuadPart = 0; d->Pt = MmAllocateContiguousMemorySpecifyCache(PT_BYTES, lo, hi, z, MmNonCached); if (!d->Pt) return STATUS_INSUFFICIENT_RESOURCES;
    /* A driver-owned black scanout survives destruction/reuse of the old
     * Windows primary. The 2..4GB identity map below also covers this buffer. */
    d->Black=MmAllocateContiguousMemorySpecifyCache(ELISH_PITCH*ELISH_H,lo,hi,z,MmWriteCombined);
    if (!d->Black) return STATUS_INSUFFICIENT_RESOURCES;
    for (ULONG pixel=0;pixel<ELISH_W*ELISH_H;++pixel) ((volatile ULONG *)d->Black)[pixel]=0xff000000;
    __dsb(_ARM64_BARRIER_SY);
    d->BlackPa=(ULONG)MmGetPhysicalAddress(d->Black).QuadPart;
    RtlZeroMemory(d->Pt, PT_BYTES); d->PtPa = (ULONG)MmGetPhysicalAddress(d->Pt).QuadPart;
    for (i = 0; i < 4; ++i) d->Pt[i] = (d->PtPa + ((1 + i) << 12)) | 3;
    ULONG64 *l2 = d->Pt + 512;                                                        /* 2048 entries of 2 MB = 4 GB */
    for (i = 1024; i < 2048; ++i) l2[i] = ((ULONG64)i << 21) | PTE_BLOCK;               /* RAM 2..4 GB one-to-one: UEFI framebuffer, DSI command buffers */
    for (i = 0; i < WIN_CNT * 16; ++i) l2[(IOVA_WIN_BASE >> 21) + i] = (d->PtPa + ((5 + i) << 12)) | 3;
    return STATUS_SUCCESS; }
static NTSTATUS DpuMmuOn(ELISH_DPU *d) {
    static const ULONG r[8] = { 0x0, 0x10, 0x20, 0x24, 0x30, 0x38, 0x3C, 0x58 }; for (ULONG i = 0; i < 8; ++i) d->Old[i] = RegR(d->Smmu, CBR(d, r[i]));
    if (d->Old[0] & 1) return STATUS_DEVICE_BUSY;                                       /* somebody already uses this bank */
    RegW(d->Smmu, 0x1800 + 4 * d->Cb, 1); RegW(d->Smmu, 0x1000 + 4 * d->Cb, 0x1F000);     /* AArch64 stage 1, as the other banks */
    RegW(d->Smmu, CBR(d, 0x10), (7u << 15) | 1u); RegW(d->Smmu, CBR(d, 0x30), 0x80802020u); /* 36-bit PA; T0SZ 32, uncached walks, no TTBR1 */
    RegW(d->Smmu, CBR(d, 0x20), d->PtPa); RegW(d->Smmu, CBR(d, 0x24), 0); RegW(d->Smmu, CBR(d, 0x28), 0); RegW(d->Smmu, CBR(d, 0x2C), 0);
    RegW(d->Smmu, CBR(d, 0x38), 0x44u); RegW(d->Smmu, CBR(d, 0x3C), 0); RegW(d->Smmu, CBR(d, 0x58), RegR(d->Smmu, CBR(d, 0x58)));
    if (!DpuTlbFlush(d)) return STATUS_IO_TIMEOUT;
    RegW(d->Smmu, CBR(d, 0), 0x127u); __dsb(_ARM64_BARRIER_SY); d->On = TRUE; return STATUS_SUCCESS; }   /* HUPCF CFRE AFE TRE M */
static VOID DpuMmuOff(ELISH_DPU *d) { if (d->On) { RegW(d->Smmu, CBR(d, 0), d->Old[0] & ~1u); __dsb(_ARM64_BARRIER_SY); DpuTlbFlush(d); d->On = FALSE; } }
/* byte order of the picture (SSPP_SRC_UNPACK_PATTERN): the firmware set BGRA; for RGBA red (2) and blue (1) change places. Written before the flush, so it changes together with the address */
#define REG_UNPACK 0x5034u
static ULONG g_Unpack; static volatile LONG g_Rgba;
#include "hdr.h"
static VOID DpuOrder(ELISH_DPU *d) { ULONG u = g_Unpack, i, b, o = 0; if (!u) { u = RegR(d->Mdss, REG_UNPACK); if (!u) return; g_Unpack = u; } if (g_Rgba) { for (i = 0; i < 32; i += 8) { b = u >> i & 0xFF; o |= (b == 1 ? 2 : b == 2 ? 1 : b) << i; } u = o; } if (RegR(d->Mdss, REG_UNPACK) != u) { RegW(d->Mdss, REG_UNPACK, u); RegW(d->Mdss, 0x7034, u); } }
static VOID DpuFlip(ELISH_DPU *d, ULONG addr, ULONG stride) { DpuOrder(d);
    ULONG flush = 0x200C3u, enc[3], lin[3];
    LONG seq = g_ColorSeq, pq = g_Pq, ten = g_Ten;
    if (ten != g_TenNow) {
        for (ULONG n=0; n<2; ++n) { ULONG o=REG_FORMAT+0x2000*n, f=RegR(d->Mdss,o); RegW(d->Mdss,o,ten ? f | (1u<<14) : f & ~(1u<<14)); }
        g_TenNow=ten;
    }
    for (ULONG i=0;i<3;++i) { enc[i]=g_WantEnc[i]; lin[i]=g_WantLin[i]; }
    KeMemoryBarrier();
    if (!(seq&1) && seq==g_ColorSeq && (pq!=g_PqNow || seq!=g_ColorDone)) {
        for (ULONG i=0;i<3;++i) { g_NightEnc[i]=enc[i]; g_NightLin[i]=lin[i]; }
        if (pq!=g_PqNow) DspHdr(d->Mdss,pq!=0);
        else { for (ULONG i=0;i<2;++i) DspPcc(d->Mdss,i,pq!=0); ++g_HdrGainUpdates; }
        g_PqNow=pq; g_ColorDone=seq; flush |= FLUSH_DSPP;
    }
    RegW(d->Mdss, REG_SRC0, addr); RegW(d->Mdss, REG_STRIDE, stride);
    RegW(d->Mdss, 0x7014, addr); RegW(d->Mdss, 0x7024, stride);
    __dsb(_ARM64_BARRIER_SY); RegW(d->Mdss, REG_FLUSH, flush); }
static __forceinline BOOLEAN DpuLatched(ELISH_DPU *d) { return !(RegR(d->Mdss, REG_FLUSH) & 3); }
static VOID DpuClose(ELISH_DPU *d) { if (!d->On) { if (d->Pt) MmFreeContiguousMemory(d->Pt); if (d->Black) MmFreeContiguousMemory(d->Black); } if (d->Mdss) MmUnmapIoSpace((PVOID)d->Mdss, 0x85000); if (d->Smmu) MmUnmapIoSpace((PVOID)d->Smmu, 0x100000); }
