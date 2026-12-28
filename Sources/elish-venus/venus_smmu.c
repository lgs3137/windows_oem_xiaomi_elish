// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * venus_smmu.c - f682 (2026-12-22): Venus SMMU stage-1 translation.
 *
 * The old driver programmed the APPS SMMU (0x15000000) with S2CR_TYPE_BYPASS or with
 * the Qualcomm "bypass_cb" workaround (a context bank with SCTLR.M = 0).  The firmware
 * therefore saw raw physical addresses and every buffer had to be physically
 * contiguous.  A 4K session needs scratch 48 MiB + scratch1 96 MiB + ~249 MiB of DPB,
 * which cannot be carved out of a 6 GB tablet.  Android/Linux solve this with SMMU
 * stage-1: V4L2 DMA-BUF pages are mapped into an IOVA window and the firmware only
 * sees the IOVA.
 *
 * This file reuses the proven stage-1 LPAE engine from elish-gpu/gpu_smmu.c (same
 * ARM MMU-500 SMMUv2 IP, different base address) and adds:
 *   - a dedicated context bank / stream for the Venus SID (0x2100, mask 0x400);
 *   - an MDL-backed allocator where physical pages need not be contiguous;
 *   - an IOVA bump allocator in the 32-bit window the Venus firmware can address.
 *
 * Failure is always soft: if stage-1 cannot be set up, VenusAllocDmaEx() keeps the
 * original contiguous path so the driver remains usable for 1080p.
 */
#include <ntddk.h>
#include "venus_priv.h"
#include "venus_regs.h"
#include "gpu_smmu.h"

#define VSMMU_SMR(n)              (0x800u + 4u * (n))
#define VSMMU_S2CR(n)             (0xC00u + 4u * (n))
#define VSMMU_SMR_VALID           (1u << 31)
#define VSMMU_S2CR_TYPE_MASK      (3u << 16)
#define VSMMU_S2CR_TYPE_TRANS     (0u << 16)
#define VSMMU_SIDR0               0x020u
#define VSMMU_SIDR1               0x024u

#define VENUS_IOVA_BASE           0x40000000ull   /* 1 GiB - inside Venus' 32-bit window */
/* f683: with the safe post-boot activation the HFI queue's physical range
 * (0x8C000000..0x9BFFFFFF) is identity-mapped into the SMMU, so the bump
 * allocator must stay below it.  0x40000000..0x8BFFFFFF is ~1.1 GiB - plenty
 * for a 4K session (48 MiB scratch + 96 MiB scratch1 + ~249 MiB DPB). */
#define VENUS_IOVA_LIMIT          0x80000000ull

GPU_SMMU_CONTEXT g_venusSmmu;
BOOLEAN g_venusSmmuReady = FALSE;

static KSPIN_LOCK g_venusSmmuLock;
static BOOLEAN g_venusSmmuLockInit = FALSE;
static ULONG64 g_venusIovaNext = VENUS_IOVA_BASE;

static ULONG VenusSmmuRegRd(volatile UCHAR *mmio, ULONG reg)
{
    return READ_REGISTER_ULONG((PULONG)(mmio + reg));
}

static VOID VenusSmmuRegWr(volatile UCHAR *mmio, ULONG reg, ULONG value)
{
    WRITE_REGISTER_ULONG((PULONG)(mmio + reg), value);
}

static VOID VenusSmmuLog(PVOID context, const CHAR *name, ULONG value)
{
    UNREFERENCED_PARAMETER(context);
    VLog("[vsmmu] %s = 0x%X\r\n", name, value);
}

/*
 * Pick a context bank no other live stream is translating through.  Firmware and the
 * GPU own low-numbered banks; walk from the top down so we land in a bank that is
 * normally unused on the SM8250 (the IORT advertises 128 context interrupts).
 */
static BOOLEAN VenusSmmuFindFreeBank(volatile UCHAR *mmio, ULONG numCb, ULONG *bankOut)
{
    ULONG used[4] = { 0, 0, 0, 0 };
    ULONG numSmr = VenusSmmuRegRd(mmio, VSMMU_SIDR0) & 0xFFu;
    ULONG i;

    for (i = 0; i < numSmr && i < 128u; i++) {
        ULONG smr = VenusSmmuRegRd(mmio, VSMMU_SMR(i));
        if ((smr & VSMMU_SMR_VALID) != 0) {
            ULONG s2cr = VenusSmmuRegRd(mmio, VSMMU_S2CR(i));
            ULONG cb = s2cr & 0xFFu;
            if (((s2cr & VSMMU_S2CR_TYPE_MASK) == VSMMU_S2CR_TYPE_TRANS) && cb < 128u) {
                used[cb >> 5] |= (1u << (cb & 31u));
            }
        }
    }
    if (numCb > 128u) {
        numCb = 128u;
    }
    for (i = numCb; i > 0; i--) {
        ULONG cb = i - 1u;
        if ((used[cb >> 5] & (1u << (cb & 31u))) == 0) {
            *bankOut = cb;
            return TRUE;
        }
    }
    return FALSE;
}

/*
 * Reprogram every Venus SMR the firmware left behind as bypass.  GpuSmmuCommit()
 * allocates a free SMR itself; clearing the old ones first avoids two overlapping
 * SMRs where the bypass one would win.
 */
static VOID VenusSmmuClearOldStreams(volatile UCHAR *mmio)
{
    ULONG numSmr = VenusSmmuRegRd(mmio, VSMMU_SIDR0) & 0xFFu;
    ULONG i;

    for (i = 0; i < numSmr && i < 128u; i++) {
        ULONG smr = VenusSmmuRegRd(mmio, VSMMU_SMR(i));
        if (((smr & VSMMU_SMR_VALID) != 0) &&
            (((smr & 0xFFFFu) & ~VENUS_SMMU_SID_MASK) == VENUS_SMMU_SID)) {
            VenusSmmuRegWr(mmio, VSMMU_SMR(i), 0);
            VenusSmmuRegWr(mmio, VSMMU_S2CR(i), VSMMU_S2CR_TYPE_TRANS);
        }
    }
    KeMemoryBarrier();
}

/*
 * Called from VenusSetupSmmu() after the APPS SMMU MMIO range has been mapped.
 * Returns TRUE when stage-1 is live; the caller must fall back to the legacy
 * contiguous allocator when this fails.
 */
BOOLEAN VenusSmmuSetup(volatile UCHAR *mmio)
{
    PHYSICAL_ADDRESS low, high, boundary, pa;
    ULONG numCb = VenusSmmuRegRd(mmio, VSMMU_SIDR1) & 0xFFu;
    ULONG bank;
    PVOID tables;

    VLog("[vsmmu] SIDR0=0x%X SIDR1=0x%X numCb=%u\r\n",
         VenusSmmuRegRd(mmio, VSMMU_SIDR0), VenusSmmuRegRd(mmio, VSMMU_SIDR1), numCb);
    if (!g_venusSmmuLockInit) {
        KeInitializeSpinLock(&g_venusSmmuLock);
        g_venusSmmuLockInit = TRUE;
    }
    if (numCb == 0 || !VenusSmmuFindFreeBank(mmio, numCb, &bank)) {
        VLog("[vsmmu] no free context bank\r\n");
        return FALSE;
    }

    /* 4 MiB of page tables (1024 x 4 KiB tables): the 1 GiB IOVA window alone needs up to
     * 512 L3 tables, plus the identity-mapped HFI/firmware regions (~132 L3) and L1/L2 tables. */
    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFull;
    boundary.QuadPart = 0;
    tables = MmAllocateContiguousMemorySpecifyCache(0x400000u, low, high, boundary, MmCached);
    if (tables == NULL) {
        VLog("[vsmmu] page-table allocation failed\r\n");
        return FALSE;
    }
    RtlZeroMemory(tables, 0x400000u);

    g_venusSmmu.Mmio = mmio;
    g_venusSmmu.ContextBank = bank;
    g_venusSmmu.TableVirtual = tables;
    g_venusSmmu.TablePhysical = MmGetPhysicalAddress(tables);
    g_venusSmmu.TableSize = 0x400000u;
    g_venusSmmu.TableUsed = 0;
    g_venusSmmu.Log = VenusSmmuLog;
    g_venusSmmu.LogContext = NULL;

    if (!GpuSmmuBegin(&g_venusSmmu)) {
        VLog("[vsmmu] GpuSmmuBegin failed\r\n");
        MmFreeContiguousMemory(tables);
        RtlZeroMemory(&g_venusSmmu, sizeof(g_venusSmmu));
        return FALSE;
    }

    VenusSmmuClearOldStreams(mmio);
    if (!GpuSmmuCommit(&g_venusSmmu, VENUS_SMMU_SID, VENUS_SMMU_SID_MASK)) {
        VLog("[vsmmu] GpuSmmuCommit failed (FSR=0x%X)\r\n", GpuSmmuReadFsr(&g_venusSmmu));
        GpuSmmuTeardown(&g_venusSmmu);
        MmFreeContiguousMemory(tables);
        RtlZeroMemory(&g_venusSmmu, sizeof(g_venusSmmu));
        return FALSE;
    }

    g_venusIovaNext = VENUS_IOVA_BASE;
    g_venusSmmuReady = TRUE;
    g_info.smmu_bank = g_venusSmmu.StreamIndex;
    VLog("[vsmmu] stage-1 live: bank=%u smr=%u tables=0x%llX\r\n",
         g_venusSmmu.ContextBank, g_venusSmmu.StreamIndex,
         (ULONG64)g_venusSmmu.TablePhysical.QuadPart);
    return TRUE;
}

/*
 * f683: SAFE post-boot stage-1 activation.
 *
 * The firmware boot (HFI queues, PAS image/copy, SYS_INIT scratch) must run
 * with the stream in BYPASS - the firmware hands us raw physical addresses and
 * expects the SMMU to pass them through.  Enabling stage-1 before SYS_INIT
 * translates that firmware DMA and hangs the tablet at boot (the reverted f682).
 *
 * Here we enable stage-1 only AFTER SYS_INIT succeeded, and identity-map the
 * one physical region the firmware keeps using at runtime: the shared HFI
 * queue/sfr block (CPU_CS_UC_REGION_ADDR / CPU_CS_SFR_ADDR).  An identity map
 * (IOVA == PA) means the firmware's stale physical queue addresses keep working
 * through the translation.  Video buffers subsequently allocated via
 * VenusSmmuAllocPages() use the bump IOVA window and need no identity mapping.
 *
 * Returns TRUE when stage-1 is live.  On any failure the caller keeps the
 * bypass path, so this is a soft opt-in with no boot risk.
 */
BOOLEAN VenusSmmuIsReady(VOID)
{
    return g_venusSmmuReady;
}

static BOOLEAN VenusSmmuMapIdentityRange(GPU_SMMU_CONTEXT *smmu, ULONG64 Pa, ULONG Size)
{
    PHYSICAL_ADDRESS physical;
    ULONG64 iova;

    if (Size == 0) {
        return TRUE;
    }
    if (Pa == 0 || (Pa & 0xFFFull) != 0 || (Size & 0xFFFull) != 0 || Pa + Size > 0x100000000ull) {
        VLog("[vsmmu] identity region 0x%llX+0x%X invalid\r\n", Pa, Size);
        return FALSE;
    }
    physical.QuadPart = (LONGLONG)Pa;
    for (iova = Pa; iova < Pa + Size; iova += PAGE_SIZE) {
        if (!GpuSmmuMap(smmu, (ULONG)iova, physical, PAGE_SIZE)) {
            VLog("[vsmmu] identity map failed at 0x%llX\r\n", iova);
            return FALSE;
        }
        physical.QuadPart += PAGE_SIZE;
    }
    VLog("[vsmmu] identity map 0x%llX..0x%llX done\r\n", Pa, Pa + Size);
    return TRUE;
}

BOOLEAN VenusSmmuActivate(volatile UCHAR *mmio, ULONG64 IdentityPa, ULONG IdentitySize,
                          ULONG64 IdentityPa2, ULONG IdentitySize2)
{
    PHYSICAL_ADDRESS low, high, boundary, pa;
    ULONG64 iova;
    ULONG numCb = VenusSmmuRegRd(mmio, VSMMU_SIDR1) & 0xFFu;
    ULONG bank;
    PVOID tables;

    if (g_venusSmmuReady) {
        return TRUE; /* already live */
    }
    if (IdentityPa == 0 || IdentitySize == 0) {
        VLog("[vsmmu] activate: no identity region, refusing\r\n");
        return FALSE;
    }
    /* Identity regions must sit above the bump window and be 4K aligned. */
    if (IdentityPa < VENUS_IOVA_LIMIT || IdentityPa + IdentitySize > 0x100000000ull ||
        (IdentityPa & 0xFFFull) != 0 || (IdentitySize & 0xFFFull) != 0) {
        VLog("[vsmmu] activate: identity region 0x%llX+0x%X invalid\r\n",
             IdentityPa, IdentitySize);
        return FALSE;
    }
    if (IdentitySize2 != 0 && (IdentityPa2 < VENUS_IOVA_LIMIT ||
        IdentityPa2 + IdentitySize2 > 0x100000000ull ||
        (IdentityPa2 & 0xFFFull) != 0 || (IdentitySize2 & 0xFFFull) != 0)) {
        VLog("[vsmmu] activate: identity region2 0x%llX+0x%X invalid\r\n",
             IdentityPa2, IdentitySize2);
        return FALSE;
    }
    if (!g_venusSmmuLockInit) {
        KeInitializeSpinLock(&g_venusSmmuLock);
        g_venusSmmuLockInit = TRUE;
    }
    if (numCb == 0 || !VenusSmmuFindFreeBank(mmio, numCb, &bank)) {
        VLog("[vsmmu] activate: no free context bank\r\n");
        return FALSE;
    }

    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFull;
    boundary.QuadPart = 0;
    tables = MmAllocateContiguousMemorySpecifyCache(0x400000u, low, high, boundary, MmCached);
    if (tables == NULL) {
        VLog("[vsmmu] activate: page-table allocation failed\r\n");
        return FALSE;
    }
    RtlZeroMemory(tables, 0x400000u);

    g_venusSmmu.Mmio = mmio;
    g_venusSmmu.ContextBank = bank;
    g_venusSmmu.TableVirtual = tables;
    g_venusSmmu.TablePhysical = MmGetPhysicalAddress(tables);
    g_venusSmmu.TableSize = 0x400000u;
    g_venusSmmu.TableUsed = 0;
    g_venusSmmu.Log = VenusSmmuLog;
    g_venusSmmu.LogContext = NULL;

    if (!GpuSmmuBegin(&g_venusSmmu)) {
        VLog("[vsmmu] activate: GpuSmmuBegin failed\r\n");
        MmFreeContiguousMemory(tables);
        RtlZeroMemory(&g_venusSmmu, sizeof(g_venusSmmu));
        return FALSE;
    }

    /* Identity-map the firmware's runtime physical regions (HFI queues/SFR and the
     * firmware code/data carveout) at IOVA == PA before routing the stream. */
    if (!VenusSmmuMapIdentityRange(&g_venusSmmu, IdentityPa, IdentitySize) ||
        !VenusSmmuMapIdentityRange(&g_venusSmmu, IdentityPa2, IdentitySize2)) {
        GpuSmmuTeardown(&g_venusSmmu);
        MmFreeContiguousMemory(tables);
        RtlZeroMemory(&g_venusSmmu, sizeof(g_venusSmmu));
        return FALSE;
    }

    VenusSmmuClearOldStreams(mmio);
    if (!GpuSmmuCommit(&g_venusSmmu, VENUS_SMMU_SID, VENUS_SMMU_SID_MASK)) {
        VLog("[vsmmu] activate: GpuSmmuCommit failed (FSR=0x%X)\r\n",
             GpuSmmuReadFsr(&g_venusSmmu));
        GpuSmmuTeardown(&g_venusSmmu);
        MmFreeContiguousMemory(tables);
        RtlZeroMemory(&g_venusSmmu, sizeof(g_venusSmmu));
        return FALSE;
    }

    g_venusIovaNext = VENUS_IOVA_BASE;
    g_venusSmmuReady = TRUE;
    g_info.smmu_bank = g_venusSmmu.StreamIndex;
    VLog("[vsmmu] stage-1 ACTIVE post-boot: bank=%u smr=%u tables=0x%llX\r\n",
         g_venusSmmu.ContextBank, g_venusSmmu.StreamIndex,
         (ULONG64)g_venusSmmu.TablePhysical.QuadPart);
    return TRUE;
}

VOID VenusSmmuTeardown(VOID)
{
    KIRQL irql;

    if (!g_venusSmmuReady) {
        return;
    }
    KeAcquireSpinLock(&g_venusSmmuLock, &irql);
    g_venusSmmuReady = FALSE;
    KeReleaseSpinLock(&g_venusSmmuLock, irql);

    GpuSmmuTeardown(&g_venusSmmu);
    if (g_venusSmmu.TableVirtual != NULL) {
        MmFreeContiguousMemory(g_venusSmmu.TableVirtual);
    }
    RtlZeroMemory(&g_venusSmmu, sizeof(g_venusSmmu));
}

/*
 * Allocate `size` bytes from pages that need not be physically contiguous, map them
 * into a fresh IOVA range and return that IOVA in *iovaOut.  The MDL is owned by the
 * caller (VENUS_DMA_BUF.mdl) and released together with the mapping.
 */
PMDL VenusSmmuAllocPages(ULONG size, BOOLEAN cached, ULONG64 *iovaOut)
{
    PHYSICAL_ADDRESS low, high, skip;
    KIRQL irql;
    PMDL mdl;
    ULONG pages, i;
    ULONG64 iova;
    PFN_NUMBER *pfn;

    if (!g_venusSmmuReady || size == 0) {
        return NULL;
    }
    pages = (size + PAGE_SIZE - 1u) >> PAGE_SHIFT;
    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFull;
    skip.QuadPart = 0;
    mdl = MmAllocatePagesForMdlEx(low, high, skip, (SIZE_T)pages << PAGE_SHIFT,
                                  cached ? MmCached : MmNonCached, 0);
    if (mdl == NULL) {
        return NULL;
    }
    if (MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority) == NULL) {
        MmFreePagesFromMdl(mdl);
        IoFreeMdl(mdl);
        return NULL;
    }

    KeAcquireSpinLock(&g_venusSmmuLock, &irql);
    iova = g_venusIovaNext;
    if (iova + ((ULONG64)pages << PAGE_SHIFT) >= VENUS_IOVA_LIMIT) {
        g_venusIovaNext = VENUS_IOVA_BASE;
        iova = g_venusIovaNext;
    }
    g_venusIovaNext = iova + ((ULONG64)pages << PAGE_SHIFT);
    KeReleaseSpinLock(&g_venusSmmuLock, irql);

    pfn = MmGetMdlPfnArray(mdl);
    for (i = 0; i < pages; i++) {
        PHYSICAL_ADDRESS physical;
        physical.QuadPart = (LONGLONG)pfn[i] << PAGE_SHIFT;
        if (!GpuSmmuMap(&g_venusSmmu, (ULONG)(iova + ((ULONG64)i << PAGE_SHIFT)),
                        physical, PAGE_SIZE)) {
            VLog("[vsmmu] map failed page %u IOVA=0x%llX PA=0x%llX\r\n",
                 i, iova, (ULONG64)physical.QuadPart);
            KeAcquireSpinLock(&g_venusSmmuLock, &irql);
            GpuSmmuUnmap(&g_venusSmmu, (ULONG)iova, (ULONG)((ULONG64)i << PAGE_SHIFT));
            KeReleaseSpinLock(&g_venusSmmuLock, irql);
            MmFreePagesFromMdl(mdl);
            IoFreeMdl(mdl);
            return NULL;
        }
    }
    GpuSmmuInvalidateTlb(&g_venusSmmu);
    *iovaOut = iova;
    return mdl;
}

NTSTATUS VenusSmmuMapMdl(PMDL mdl, ULONG size, ULONG64 *iovaOut)
{
    ULONG pages, i;
    KIRQL irql;
    ULONG64 iova;
    PFN_NUMBER *pfn;

    if (!g_venusSmmuReady || mdl == NULL || size == 0 || iovaOut == NULL) {
        return STATUS_NOT_SUPPORTED;
    }
    pages = (size + PAGE_SIZE - 1u) >> PAGE_SHIFT;

    KeAcquireSpinLock(&g_venusSmmuLock, &irql);
    iova = g_venusIovaNext;
    if (iova + ((ULONG64)pages << PAGE_SHIFT) >= VENUS_IOVA_LIMIT) {
        g_venusIovaNext = VENUS_IOVA_BASE;
        iova = g_venusIovaNext;
    }
    g_venusIovaNext = iova + ((ULONG64)pages << PAGE_SHIFT);
    KeReleaseSpinLock(&g_venusSmmuLock, irql);

    pfn = MmGetMdlPfnArray(mdl);
    for (i = 0; i < pages; i++) {
        PHYSICAL_ADDRESS physical;
        physical.QuadPart = (LONGLONG)pfn[i] << PAGE_SHIFT;
        if (!GpuSmmuMap(&g_venusSmmu, (ULONG)(iova + ((ULONG64)i << PAGE_SHIFT)),
                        physical, PAGE_SIZE)) {
            if (i > 0) {
                KeAcquireSpinLock(&g_venusSmmuLock, &irql);
                GpuSmmuUnmap(&g_venusSmmu, (ULONG)iova, (ULONG)((ULONG64)i << PAGE_SHIFT));
                KeReleaseSpinLock(&g_venusSmmuLock, irql);
            }
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    GpuSmmuInvalidateTlb(&g_venusSmmu);
    {
        ULONG64 paMin = ~0ULL, paMax = 0ULL;
        for (i = 0; i < pages; i++) {
            ULONG64 pa = (ULONG64)pfn[i] << PAGE_SHIFT;
            if (pa < paMin) paMin = pa;
            if (pa > paMax) paMax = pa;
        }
        VLog("[zc] map mdl size=%u pages=%u iova=0x%llX paMin=0x%llX paMax=0x%llX\r\n",
             size, pages, iova, paMin, paMax);
    }
    *iovaOut = iova;
    return STATUS_SUCCESS;
}

VOID VenusSmmuUnmapRange(ULONG64 iova, ULONG size)
{
    KIRQL irql;
    if (!g_venusSmmuReady || size == 0) {
        return;
    }
    KeAcquireSpinLock(&g_venusSmmuLock, &irql);
    GpuSmmuUnmap(&g_venusSmmu, (ULONG)iova, size);
    KeReleaseSpinLock(&g_venusSmmuLock, irql);
}

VOID VenusSmmuFreePages(PMDL mdl, ULONG64 iova, ULONG size)
{
    if (mdl == NULL) {
        return;
    }
    if (g_venusSmmuReady) {
        KIRQL irql;
        BOOLEAN unmapped;
        KeAcquireSpinLock(&g_venusSmmuLock, &irql);
        unmapped = GpuSmmuUnmap(&g_venusSmmu, (ULONG)iova, size);
        KeReleaseSpinLock(&g_venusSmmuLock, irql);
        {
            static volatile LONG s_freeLog = 0;
            if (!unmapped || (InterlockedIncrement(&s_freeLog) <= 4)) {
                VLog("[vsmmu] free iova=0x%llX size=0x%X unmapped=%u\r\n",
                     iova, size, unmapped ? 1u : 0u);
            }
        }
    }
    MmFreePagesFromMdl(mdl);
    IoFreeMdl(mdl);
}

VOID VenusSmmuReportFaults(VOID)
{
    if (!g_venusSmmuReady) {
        return;
    }
    VLog("[vsmmu] FSR=0x%X FAR=0x%X FSYNR0=0x%X\r\n",
         GpuSmmuReadFsr(&g_venusSmmu), GpuSmmuReadFarLo(&g_venusSmmu),
         GpuSmmuReadFsynr0(&g_venusSmmu));
}
