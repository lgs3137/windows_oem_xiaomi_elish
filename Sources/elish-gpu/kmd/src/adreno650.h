/*
 * adreno650.h - Elish WDDM 2.7 Adreno 650 KMD for Xiaomi Pad 5 Pro
 * (SM8250/Kona), with per-process GPU SMMU TTBR0 isolation.
 */
#pragma once

#define DXGKDDI_INTERFACE_VERSION DXGKDDI_INTERFACE_VERSION_WDDM2_7

/* Elish platform: 1600x2560 panel, elishgpu service. CPU EPSS DVFS is driven by the
 * SM8250 DCVS worker because Elish PEP leaves CpuPerformanceEnable=0 and no separate
 * CPU DVFS service exists (big/prime cores otherwise stay at ~700/844 MHz). */
#define ELISH_PORT 1
#define ELISH_A650_KMD_BUILD_ID "ELISH_A650_TOPAZ_V43_PUBLIC_GPU_LOGS"
#include <ntifs.h>
#include <ntstrsafe.h>
#include <dispmprt.h>
#include <d3dkmddi.h>
#include <intrin.h>

#include "msm_drm_k.h"
#include "adreno650_escape.h"
#include "a650_sched.h"

NTSTATUS LogOpenDirectory(PHANDLE Directory);
BOOLEAN LogIsKernelFile(HANDLE File);

#define A650_POOL_TAG       '047A'

/* Adreno 650 (SM8250 / Kona, Xiaomi Pad 5 Pro elish) identity and memory geometry */
#define A650_CHIP_ID        0x06050002ULL
#define A650_GPU_ID         650ULL
#define A650_GMEM_BASE      0x00100000ULL
#define A650_GMEM_SIZE      0x00120000ULL   /* 1152 KiB (1 MiB + 128 KiB) Adreno 650 GMEM */
#define A650_HBB            16ULL           /* SM8250 LPDDR5 highest bank bit */
/* Stock A650 OPP ceiling used on elish.  The effective ceiling is runtime
 * configurable through Parameters\GpuMaxClockMHz (default 670, may be raised
 * to 845/940 MHz); see HwGpuMaxFreqHz() / HwGpuMaxOpp(). */
#define A650_MAX_FREQ_HZ    670000000ULL
#define A650_OPP7_FREQ_HZ   670000000ULL
#define A650_OPP8_FREQ_HZ   845000000ULL
#define A650_OPP9_FREQ_HZ   940000000ULL
#define A650_UCHE_TRAP      0x0001FFFFFFFFF000ULL /* 49-bit top page in TTBR1 */
#define A650_SMMU_PA_LIMIT  0x0000000FFFFFFFFFLL  /* 36-bit OAS (< 64 GB) */

/* Kernel CB0 GPU VA offsets (added to HwKernVaBase(): TTBR1 0x0001FF8000000000ULL when split, else 0) */
#define A650_OFF_SQE                 0x00100000ULL /* 19 pages (76 KiB) RO+X */
#define A650_OFF_RING                0x00200000ULL /* 4 rings x 8 pages (128 KiB total, 32 KiB per ring) */
#define A650_RING_STRIDE_BYTES       0x00008000ULL /* 32 KiB = 8192 dwords per ring */
#define A650_OFF_MEMPTRS             0x00300000ULL /* 1 page: 4 rings x 64 B memptrs stride */
#define A650_OFF_PWRUP               0x00301000ULL /* 1 page pwrup reglist */
#define A650_OFF_SCRATCH             0x00302000ULL /* 1 page internal scratch */
#define A650_OFF_PREEMPT_POSTAMBLE   0x00303000ULL /* 1 page KMD preemption postamble IB */
#define A650_OFF_PREEMPT_SMMU        0x00304000ULL /* 4 pages: 1 A650_CP_SMMU_INFO page per ring 0..3 */
#define A650_OFF_PREEMPT             A650_OFF_PREEMPT_SMMU
/* 4 x 4192 KiB (1048 pages each, aligned to 0x440000) in TTBR1 kernel VA space (split pagetables) */
#define A650_OFF_PREEMPT_REC_BASE    0x02000000ULL
#define A650_PREEMPT_REC_STRIDE      0x00440000ULL

#define A650_VA_SQE         A650_OFF_SQE
#define A650_VA_RING        A650_OFF_RING
#define A650_VA_MEMPTRS     A650_OFF_MEMPTRS
#define A650_VA_PWRUP       A650_OFF_PWRUP
#define A650_VA_SCRATCH     A650_OFF_SCRATCH
#define A650_VA_PREEMPT     A650_OFF_PREEMPT

/* Per-process TTBR0 User VA window (39-bit IAS, 4 KiB pages) */
#define A650_VA_USER_START       0x02000000ULL    /* Above 3 MiB GMEM window */
#define A650_VA_USER_END_LEGACY  0x1F0000000ULL   /* 7.71875 GiB legacy shared TTBR0 fallback */
#define A650_VA_USER_END_SPLIT   0x1000000000ULL  /* 64 GiB private per-process TTBR0 VA space */
#define A650_VA_USER_END         A650_VA_USER_END_LEGACY

/* VidMM Aperture Segment ("GART") - 1 GiB mapped aperture, 4 GiB shared commit limit */
#define A650_APERTURE_BASE         0xC0000000ULL
#define A650_APERTURE_SIZE         (1024ULL * 1024ULL * 1024ULL)
#define A650_APERTURE_COMMIT_LIMIT (4096ULL * 1024ULL * 1024ULL)

typedef struct _A650_AS A650_AS;

typedef struct _A650_FAULT_INFO {
    ULONG     Count;
    ULONG     Fsr;
    ULONGLONG Far;
    ULONG     Fsynr0;
    ULONG     Fsynr1;
    ULONG     UcheClientPf;
    ULONG     RbbmStatus;
    ULONG     CpRptr;
    USHORT    ActiveAsid;
    USHORT    Reserved0;
    ULONGLONG ActiveTtbr0;
    CHAR      BlockName[32];
} A650_FAULT_INFO;

struct _A650_BO;

typedef struct _A650_MAP {
    LIST_ENTRY       Link;
    LIST_ENTRY       HashLink;
    struct _A650_BO *Bo;
    PEPROCESS        Process;
    PVOID            UserVa;
} A650_MAP;

typedef struct _A650_BO_VMA {
    LIST_ENTRY Link;
    A650_AS   *As;
    ULONGLONG  Iova;
    BOOLEAN    Softpinned;
    BOOLEAN    PtesMapped;
} A650_BO_VMA;

#define A650_BO_MAX_ACTIVE_ASIDS 4u

typedef struct _A650_BO {
    LIST_ENTRY Link;
    LIST_ENTRY PurgeLink;
    LIST_ENTRY SharedLink;
    ULONG      Handle;
    LONG       Refs;
    SIZE_T     Size;
    ULONG      Flags;
    ULONG      Madv;       /* MSM_MADV_WILLNEED / MSM_MADV_DONTNEED / __MSM_MADV_PURGED */
    BOOLEAN    OnPurgeLru;
    BOOLEAN    OnSharedList;
    PMDL       Mdl;
    PVOID      KernelVa;
    ULONGLONG  Iova;       /* Primary/default IOVA (kept in sync with primary VMA) */
    A650_AS   *PrimaryAs;  /* Address space of primary VMA */
    BOOLEAN    Softpinned;
    BOOLEAN    Contiguous;
    BOOLEAN    ScatteredWc; /* Scattered 4KB MmWriteCombined pages (zero <4GB contig pressure!) */
    BOOLEAN    IsCompositorBo; /* Allocated by DWM / critical compositor process */
    BOOLEAN    HasVmBind;      /* Mapped via DRM_MSM_VM_BIND sparse op (never evict) */
    BOOLEAN    VidMmBacked;    /* Physical pages owned/paged by Windows dxgmms2 (never TgFreePhysicalMdl) */
    BOOLEAN    VidMmResident;  /* TRUE while dxgmms2 has committed all PFNs and SMMU PTEs are mapped */
    BOOLEAN    VidMmEvicting;  /* TRUE while MsmBoVidMmEvictPages is draining/unmapping outside g_BoLock */
    KMUTEX     VidMmLock;      /* Serializes paging and non-submit VMA changes. Acquire before g_BoLock. */
    PKEVENT    VidMmDrain;     /* Single eviction waiter, protected by g_BoLock */
    ULONG      VidMmCommits;
    PVOID      VidMmBackingAlloc; /* Genuine TOPAZGPU_ALLOC_VIDMM_BO owner; only it may commit/evict pages */
    BOOLEAN    Evicted;        /* Physical pages evicted to pageable section (or all-zero) */
    BOOLEAN    EvictBusy;      /* Eviction or restore currently in progress outside g_BoLock */
    BOOLEAN    EvictAbort;     /* Concurrent waiter requested in-flight eviction to abort */
    ULONGLONG  LastUsed100ns;  /* Last QPC 100ns timestamp when BO was created/submitted/mapped */
    PVOID      EvictSection;   /* Referenced pageable kernel section object (NULL if all-zero) */
    PUCHAR     EvictBitmap;    /* 1-bit-per-4KB-page non-zero bitmap (NULL if all-zero) */
    ULONG      EvictNonZeroPages; /* Compacted 4KB page count stored in EvictSection */
    ULONGLONG  ScanId; /* unique across GEM handle and pool address reuse */
    ULONG      ConsumerFence;
    volatile LONG PresentedDwmSubmitSeq;
    volatile LONG DisplaySeen; /* Only objects dispatched to a target need a display snapshot. */
    volatile LONG LastWriteFence;
    volatile LONG LastWriteFenceByRing[A650_NR_RINGS]; /* Per-ring producer write fences (prevents cross-ring preemption races!) */
    volatile LONG LastWriteEpoch; /* HwRecoveryEpoch() when LastWriteFenceByRing was stamped */
    volatile LONG IsUbwcScanout;  /* 1 once BO has been dispatched to DPU9 UBWC 4.0 scanout */
    volatile LONG UntrackedAccess;
    ULONG      MdssIova;    /* Cached 32-bit MDSS SMMU Stage-1 IOVA (0x40000000..0x7FFFFFFF), 0 if unmapped */
    USHORT     OwnerAsid;
    volatile LONG ActiveAsids[A650_BO_MAX_ACTIVE_ASIDS]; /* Lock-free per-device ASIDs (incl. VM_BIND / SET_IOVA) for DIRQL fence sync */
    ULONG      LastFence;
    ULONG      LastRing;   /* Ring (0..3) that stamped LastFence, or 0xFFFFFFFFu if none */
    volatile ULONG SubmitPins; /* Count of in-flight Submit() calls between Phase 1 and Phase 3 */
    LIST_ENTRY Maps;
    LIST_ENTRY Vmas;
    LIST_ENTRY Owners;     /* Per-BO BO_OWN list (O(1) GEM_CLOSE / GEM_OPEN ownership checks) */
    CHAR       Name[32];
    ULONG      MetadataLen;
    UCHAR      Metadata[256];
} A650_BO;

struct _A650_PROCESS;

typedef struct _A650_ALLOCATION {
    volatile LONG         Refs;
    struct topazgpu_alloc Desc;
    SIZE_T                Size;
    A650_BO              *Bo;
    struct _A650_PROCESS *VidMmOwnerProcess;
    LIST_ENTRY            VidMmProcLink;
    ULONGLONG             VidMmGpuVa;
    BOOLEAN               OnVidMmProcList;
    PMDL                  ApMdl;
    PMDL                  ApPartial;
    PVOID                 ApVa;
    SIZE_T                ApBytes;
    PMDL                  PtMdl;
    PVOID                 PtVa;
    SIZE_T                PtMappedPages;
    BOOLEAN               PtCacheStateKnown;
    BOOLEAN               PtCacheCoherent;
} A650_ALLOCATION;

typedef struct _A650_PROCESS {
    HANDLE                  hDxgkProcess;
    HANDLE                  hKmdVmWorkerProcess;
    UINT                    Flags;
    USHORT                  Asid;
    USHORT                  Reserved0;
    ULONG                   CtxSeqno;
    D3DGPU_PHYSICAL_ADDRESS RootPageTable;
    UINT                    NumRootEntries;
    ULONGLONG               Ttbr0Pa;
    A650_AS                *As;         /* Per-process isolated TTBR0 SMMU address space */
    BOOLEAN                 IsCritical; /* Compositor / critical system process (dwm/csrss/winlogon/LogonUI) */
    BOOLEAN                 IsVmProcess;
    BOOLEAN                 IsLinuxVm;
    GUID                    VmGuid;
    KSPIN_LOCK              VmLock;
    LIST_ENTRY              VidMmAllocs;
    A650_VM_SPACE           Vm;
} A650_PROCESS;

#define A650_NUM_NODES      3u
#define A650_NODE_3D        0u
#define A650_NODE_PAGING    1u
#define A650_NODE_3D_VA     2u

typedef struct _A650_ADAPTER {
    PDEVICE_OBJECT    Pdo;
    DXGKRNL_INTERFACE Dxgk;
    BOOLEAN           Started;
    ULONG             LastSubmittedFence[A650_NUM_NODES];
    ULONG             LastCompletedFence[A650_NUM_NODES];
} A650_ADAPTER;

typedef struct _A650_DEVICE {
    A650_ADAPTER *Adapter;
    A650_PROCESS *Process;
    A650_AS      *MsmAs;    /* Per-device (drm_file) isolated TTBR0 SMMU address space (lazy) */
    LIST_ENTRY    OwnedBos; /* Per-device BO_OWN list (O(K) MsmReleaseOwner, guarded by g_BoLock) */
    HANDLE        hRtDevice;
    ULONG         Pasid;
    ULONG         LastWaitScanBoHandle; /* Previous swapchain BO rotated through WAIT_SCANOUT_IDLE */
    ULONG         LastDwmComposeSeq;    /* Last g_DwmLastFlipSubmitSeq observed by this client */
    BOOLEAN       CtxRestoreDone;
    volatile LONG SubmitCount;
} A650_DEVICE;

typedef struct _A650_CONTEXT {
    A650_DEVICE            *Device;
    A650_PROCESS           *Process;
    ULONG                   NodeOrdinal;
    ULONG                   OwnerPid;
    BOOLEAN                 VirtualAddressing;
    D3DGPU_PHYSICAL_ADDRESS RootPageTable;
    UINT                    NumRootEntries;
    ULONGLONG               LastTtbr0Pa;
    USHORT                  LastAsid;
    USHORT                  Reserved0;
} A650_CONTEXT;

#define A650_CMD_NOP       0
#define A650_CMD_BLT       1
#define A650_CMD_FILL      2
#define A650_CMD_PG_FILL   3
#define A650_CMD_TELEM     4
#define A650_TELEM_MAGIC   0x54454C4Du /* 'TELM' */
#define A650_CMD_MAX_RECTS 8
#define A650_PRESENT_FLAG_ROTATE 0x00000080u /* DXGK_PRESENTFLAGS.Rotate */

typedef struct _A650_CMD {
    ULONG            Op;
    ULONG            NumRects;
    A650_ALLOCATION *Src;
    A650_ALLOCATION *Dst;
    RECT             SrcRect;
    RECT             DstRect;
    RECT             Rects[A650_CMD_MAX_RECTS];
    SIZE_T           Bytes;
    ULONG            Color;
    ULONG            SrcSeg;
    ULONG            DstSeg;
    ULONGLONG        SrcAddr;
    ULONGLONG        DstAddr;
    ULONG            PresentFlags; /* exact DXGKARG_PRESENT.Flags.Value */
    ULONG            Rotation;     /* VidPN path rotation: 1 identity, 2 90, 3 180, 4 270 */
} A650_CMD;

/* log.c */
VOID LogOpen(VOID);
VOID LogFlush(VOID);
VOID LogClose(VOID);
VOID LogPrint(_In_z_ _Printf_format_string_ PCSTR Fmt, ...);

/* smc_arm64.S */
VOID A650SmcCall(ULONGLONG Regs[8]);

/* hw.c */
VOID      HwInit(VOID);
VOID      HwBindInterruptLock(PDXGKRNL_INTERFACE Dxgk);
BOOLEAN   HwStart(VOID);
VOID      HwHaltForCleanup(VOID);
VOID      HwStop(VOID);
BOOLEAN   HwReady(VOID);
BOOLEAN   HwWedged(VOID);
BOOLEAN   HwRecover(VOID);
ULONG     HwFaultCount(VOID);
ULONG     HwSuspendCount(VOID);
VOID      HwGetLastFaultInfo(A650_FAULT_INFO *Out);
BOOLEAN   HwSplitPagetables(VOID);
ULONGLONG HwKernVaBase(VOID);
ULONGLONG HwUserVaEnd(VOID);
ULONGLONG HwTimestamp(VOID);
ULONG     HwCompletedFence(VOID);
BOOLEAN   HwIsFenceDonePublic(ULONG Fence);
ULONG     HwLastSubmittedFence(VOID);
ULONG     HwQueueTag(ULONG Prio);
ULONG     HwRingLastSubmittedFence(ULONG Ring);
ULONG     HwRecoveryEpoch(VOID);
ULONG     HwMaxRingSubmittedFence(VOID);
BOOLEAN   HwWaitFenceEx(ULONG Fence, ULONG TimeoutMs, BOOLEAN WedgeOnTimeout);
BOOLEAN   HwWaitFence(ULONG Fence, ULONG TimeoutMs);
BOOLEAN   HwScanCopy(const UCHAR *SrcVa, ULONG SrcPitch, BOOLEAN SrcCoherent, ULONGLONG DstPa, ULONG DstPitch,
                     SIZE_T DstBytes, ULONG Width, ULONG Height, BOOLEAN SwapRB, PBOOLEAN Failed);
NTSTATUS  HwSubmit(const ULONGLONG *IbIova, const ULONG *IbDwords, ULONG Count, PULONG Fence);
NTSTATUS  HwSubmitPrio(ULONG Prio, const ULONGLONG *IbIova, const ULONG *IbDwords, ULONG Count, PULONG Fence);
/* Sampled per-call durations in 100 ns units. */
typedef struct {
    ULONGLONG Inputs, BoLock, CrossLock, Peer, HwLock, Space, Hw, Scanout, ComposeDelay;
    ULONG PeerMask, QueueTag, FifoInputs, InputMiss, PeerPasses, PeerAsMask;
} A650_SUBMIT_TIMING;

static inline ULONGLONG A650Time100ns(VOID)
{
    ULONGLONG qpc;
    return KeQueryInterruptTimePrecise(&qpc);
}

NTSTATUS  HwSubmitPrioEx(ULONG Prio, A650_AS *As, const ULONGLONG *IbIova, const ULONG *IbDwords,
                         const BOOLEAN *IbIsCtxRestore, ULONG Count, PULONG Fence, ULONG QueueTag,
                        A650_RING_WAIT *Space, A650_SUBMIT_TIMING *Timing);
VOID      HwTriggerPreempt(ULONG TargetRing);
NTSTATUS  HwSetPowerFState(UINT FState);
VOID      HwEnterLowPower(VOID);
VOID      HwExitLowPower(VOID);
BOOLEAN   HwInLowPower(VOID);
VOID      HwBoostGpuActive(VOID);
VOID      HwNoteGpuActivity(VOID);
UINT      HwCurrentFState(VOID);
ULONGLONG HwCurrentFreqHz(VOID);
ULONGLONG HwGpuMaxFreqHz(VOID);
ULONG      HwGpuMaxOpp(VOID);
BOOLEAN   HwIfpcEnabled(VOID);
BOOLEAN   HwIsr(PBOOLEAN QueueDpc);
VOID      HwDpc(VOID);
VOID      HwArmFenceIrq(VOID);
ULONG     HwIrqCount(VOID);
ULONGLONG HwReadGpuBusyCycles(VOID);
VOID      HwAccountBusyCycles(VOID);
ULONG     HwTakePidBusyUs(ULONG Pid, BOOLEAN SweepOrphans, ULONG MaxUs);
VOID      HwRefundPidBusyUs(ULONG Pid, ULONG UnspentUs);
VOID      HwDebitPidBusyUs(ULONG Pid, ULONG OvershootUs);
ULONG     HwLastSubmittedFenceForPid(ULONG Pid);
ULONG     HwReadTsens(VOID);

/* Per-device / per-process TTBR0 SMMU address spaces (fine-grained per-AS lock, targeted TLBIASID) */
USHORT    HwAsidAlloc(VOID);
VOID      HwAsidFree(USHORT Asid);
ULONG     HwNextCtxSeqno(VOID);
A650_AS  *HwDefaultAs(VOID);
A650_AS  *HwAsCreate(USHORT Asid, ULONG CtxSeqno);
A650_AS  *HwAsCreateDevice(PVOID ProcessTag);
VOID      HwAsAddRef(A650_AS *As);
VOID      HwAsRelease(A650_AS *As);
ULONGLONG HwAsTtbr0Pa(const A650_AS *As);
USHORT    HwAsId(const A650_AS *As);
PVOID     HwAsProcessTag(const A650_AS *As);
ULONG     HwAsLastFence(const A650_AS *As);
ULONG     HwAsLastRingFence(const A650_AS *As, ULONG Ring);
ULONG     HwAsidLastFence(USHORT Asid);
ULONGLONG HwAsVaAlloc(A650_AS *As, SIZE_T Size);
BOOLEAN   HwAsVaReserve(A650_AS *As, ULONGLONG Va, SIZE_T Size);
VOID      HwAsVaFree(A650_AS *As, ULONGLONG Va, SIZE_T Size);
BOOLEAN   HwPrrSupported(VOID);
BOOLEAN   HwPrrHwActive(VOID);
NTSTATUS  HwAsMapMdl(A650_AS *As, ULONGLONG Va, PMDL Mdl, SIZE_T Size, BOOLEAN ReadOnly, BOOLEAN Coherent);
NTSTATUS  HwAsMapMdlSubrange(A650_AS *As, ULONGLONG Va, PMDL Mdl, SIZE_T SrcOffsetBytes, SIZE_T Size, BOOLEAN ReadOnly, BOOLEAN Coherent);
NTSTATUS  HwAsMapMdlSubrangeNoFlush(A650_AS *As, ULONGLONG Va, PMDL Mdl, SIZE_T SrcOffsetBytes, SIZE_T Size, BOOLEAN ReadOnly, BOOLEAN Coherent, PBOOLEAN OutNeedFlush);
NTSTATUS  HwAsMapNull(A650_AS *As, ULONGLONG Va, SIZE_T Size);
NTSTATUS  HwAsMapNullNoFlush(A650_AS *As, ULONGLONG Va, SIZE_T Size, PBOOLEAN OutNeedFlush);
VOID      HwAsUnmap(A650_AS *As, ULONGLONG Va, SIZE_T Size);
BOOLEAN   HwAsUnmapNoFlush(A650_AS *As, ULONGLONG Va, SIZE_T Size);
VOID      HwAsFlushTlb(A650_AS *As);

ULONGLONG VaAlloc(SIZE_T Size);
BOOLEAN   VaReserve(ULONGLONG Va, SIZE_T Size);
VOID      VaFree(ULONGLONG Va, SIZE_T Size);
NTSTATUS  MmuMap(ULONGLONG Va, PMDL Mdl, SIZE_T Size, BOOLEAN ReadOnly);
VOID      MmuUnmap(ULONGLONG Va, SIZE_T Size);
static __inline BOOLEAN BoIsWc(const A650_BO *Bo)
{
    return (BOOLEAN)(Bo != NULL && (Bo->Contiguous || Bo->ScatteredWc));
}

PMDL      TgAllocPhysicalMdl(SIZE_T Size);
PMDL      TgAllocScatteredWcMdl(SIZE_T Size);
VOID      TgFreePhysicalMdl(PMDL Mdl, PVOID KernelVa);
VOID      TgContigPoolCleanup(VOID);
PMDL      TgAllocContiguousMdl(SIZE_T Size, PVOID *KernelVa);
VOID      TgFreeContiguousMdl(PMDL Mdl, PVOID KernelVa, SIZE_T Size);
PMDL      TgAllocPages(SIZE_T Size, ULONG Flags, PULONGLONG Iova, PVOID *KernelVa);
VOID      TgFreePages(PMDL Mdl, PVOID KernelVa, SIZE_T Size, ULONGLONG Iova);
PMDL      TgAllocContiguousPages(SIZE_T Size, ULONG Flags, PULONGLONG Iova, PVOID *KernelVa);
VOID      TgFreeContiguousPages(PMDL Mdl, PVOID KernelVa, SIZE_T Size, ULONGLONG Iova);

/* msm.c */
VOID     MsmInit(VOID);
VOID     MsmEnsureStarted(VOID);
VOID     MsmCleanup(VOID);
NTSTATUS MsmEscape(struct topazgpu_escape *Esc, PVOID Owner);
VOID     MsmReleaseOwner(PVOID Owner);
VOID     MsmResetLastOwner(VOID);
VOID     MsmNotifyCompositorFlip(VOID);
VOID     MsmNotifyScanout(VOID);
VOID     MsmNotifyConsumerProgress(VOID);
A650_BO *MsmBoCreate(SIZE_T Size);
A650_BO *MsmBoCreateContiguous(SIZE_T Size);
BOOLEAN  MsmWantWcForVidMm(SIZE_T AlignedSize, ULONG GemFlags, BOOLEAN IsCritical);
A650_BO *MsmBoAcquireVidMmShell(ULONG Handle, SIZE_T ExpectedSize, PVOID BackingAlloc);
VOID     MsmBoVidMmUpdatePages(A650_ALLOCATION *Al, const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *Update,
                              BOOLEAN DetachOwner);
VOID     MsmRemapAllBos(VOID);
A650_BO *MsmBoAcquire(ULONG Name);
VOID     MsmBoRelease(A650_BO *Bo);
PVOID    MsmBoMapKernelVa(A650_BO *Bo);
ULONG    MsmPresentFence(A650_ALLOCATION *Al);
BOOLEAN  MsmTryPresentReady(A650_ALLOCATION *Al);
VOID     MsmMarkRedirected(A650_BO *Bo);
SIZE_T   MsmShrinkPurge(SIZE_T TargetBytes);
SIZE_T   MsmShrinkEvict(SIZE_T TargetBytes, ULONGLONG MinIdle100ns);
VOID     MsmNotifyShrinkWake(VOID);
BOOLEAN  DispIsLowPower(VOID);
VOID     MsmGetMemoryStats(PULONG OutBoCount, PULONGLONG OutBoBytes, PULONGLONG OutDontNeedBytes);
ULONG    MsmReadIovaDwords(ULONGLONG Ttbr0Pa, ULONGLONG Iova, PULONG OutDwords, ULONG MaxDwords);

/* ddi.c */
PUCHAR AllocPixels(A650_ALLOCATION *Al);
PVOID  GartMapVa(ULONGLONG Addr, SIZE_T Bytes, PMDL *Mdl);
BOOLEAN A650ResolveDxgkPtePage(const DXGK_PTE *Pte, PPFN_NUMBER OutPfn, PULONGLONG OutPa);
VOID   GartUnmapVa(PVOID Va, PMDL Mdl);

/* eng.c */
typedef VOID (*A650_FENCE_DONE)(PVOID Ctx, ULONG NodeOrdinal, ULONG Fence, BOOLEAN IsPreempt);
NTSTATUS EngStart(A650_FENCE_DONE Done, PVOID Ctx);
VOID     EngStop(VOID);
NTSTATUS EngSubmit(const VOID *Cmds, ULONG Bytes, ULONG Fence, BOOLEAN IsPaging);
NTSTATUS EngSubmitNodePrio(ULONG NodeOrdinal, const VOID *Cmds, ULONG Bytes, ULONG Fence, BOOLEAN IsPaging, ULONG Prio);
NTSTATUS EngSubmitNodePrioEx(ULONG NodeOrdinal, const VOID *Cmds, ULONG Bytes, ULONG Fence, BOOLEAN IsPaging, ULONG Prio, ULONG OwnerPid, BOOLEAN IsCritical);
NTSTATUS EngPreemptNode(ULONG NodeOrdinal, ULONG PreemptFence);
VOID     EngPurgeNode(ULONG NodeOrdinal);
VOID     EngKickScanout(VOID);
VOID     EngNotifyFState(UINT FState);

/* disp.c */
NTSTATUS DispStart(PDXGKRNL_INTERFACE Dxgk);
VOID     DispStop(VOID);
VOID     DispGetPostInfo(DXGK_DISPLAY_INFORMATION *Info);
VOID     DispAllocDestroyed(A650_ALLOCATION *Al);
BOOLEAN  DispScanoutBusy(const A650_BO *Bo, PBOOLEAN VsyncWake);
VOID     DispWaitBoNotScanning(A650_BO *Bo, ULONG TimeoutMs, BOOLEAN AllowNoFlipSkip);
BOOLEAN  DispWaitBoNotScanningForWrite(A650_BO *Bo);
BOOLEAN  DispIsOwnerAsidScanning(USHORT OwnerAsid);
VOID     DispGetUbwcInfo(struct topazgpu_dpu_ubwc_info *Out);
VOID     DispNoteGpuRecovery(ULONG Epoch, ULONG SubmittedWatermark);
BOOLEAN  DispRecoveryDrainReady(VOID);
VOID     DispScanoutLock(VOID);
VOID     DispScanoutUnlock(VOID);
VOID     DispVsyncEnable(BOOLEAN Enable);
VOID     DispVsyncEnableSource(UINT SrcId, BOOLEAN Enable);
BOOLEAN  DispHwVsyncIsrShared(VOID);
VOID     DispPresentRects(A650_ALLOCATION *Dst, const UCHAR *DstPixels, const RECT *Rects, ULONG Count);
VOID     DispScanoutWork(VOID);
VOID     DispSystemDisplayEnable(VOID);
VOID     DispSystemWrite(PVOID Src, UINT W, UINT H, UINT Stride, UINT X, UINT Y);
NTSTATUS DispSetSourceAddress(const DXGKARG_SETVIDPNSOURCEADDRESS *A);
BOOLEAN  DispCursorSupported(VOID);
VOID     DispCursorReset(VOID);
VOID     DispCursorRestart(VOID);
NTSTATUS DispSetPointerShape(const DXGKARG_SETPOINTERSHAPE *A);
NTSTATUS DispSetPointerPosition(const DXGKARG_SETPOINTERPOSITION *A);
NTSTATUS DispSetVisibility(const DXGKARG_SETVIDPNSOURCEVISIBILITY *A);
UINT     DispGetTargetHz(VOID);
UINT     DispGetSourceRefreshHz(UINT SrcId);
D3DDDI_ROTATION DispGetSourceRotation(UINT SrcId);
ULONG    DispGetPanelStretchFill(VOID);
VOID     DispSetPanelStretchFill(ULONG StretchFill, BOOLEAN Persist);
NTSTATUS DispSetPowerState(ULONG Uid, DEVICE_POWER_STATE Ps);
NTSTATUS DispCommitVidPn(PDXGKRNL_INTERFACE Dxgk, const DXGKARG_COMMITVIDPN *A);
NTSTATUS DispEnumCofuncModality(PDXGKRNL_INTERFACE Dxgk, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *A);
NTSTATUS DispRecommendFunctionalVidPn(PDXGKRNL_INTERFACE Dxgk, const DXGKARG_RECOMMENDFUNCTIONALVIDPN *A);
NTSTATUS DispRecommendVidPnTopology(PDXGKRNL_INTERFACE Dxgk, const DXGKARG_RECOMMENDVIDPNTOPOLOGY *A);
NTSTATUS DispRecommendMonitorModes(const DXGKARG_RECOMMENDMONITORMODES *A);
NTSTATUS DispQueryChildRelations(PDXGK_CHILD_DESCRIPTOR Rel, ULONG Size);
NTSTATUS DispQueryChildStatus(PDXGK_CHILD_STATUS St);
NTSTATUS DispQueryDeviceDescriptor(ULONG Uid, PDXGK_DEVICE_DESCRIPTOR Desc);
NTSTATUS DispGetScanLine(DXGKARG_GETSCANLINE *A);
NTSTATUS DispQueryInterface(PVOID Ctx, PQUERY_INTERFACE Qi);
NTSTATUS DispUpdateActiveVidPnPresentPath(const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *A);
NTSTATUS DispGetMultiPlaneOverlayCaps(DXGKARG_GETMULTIPLANEOVERLAYCAPS *A);
NTSTATUS DispGetPostCompositionCaps(DXGKARG_GETPOSTCOMPOSITIONCAPS *A);
NTSTATUS DispCheckMultiPlaneOverlaySupport3(DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 *A);
NTSTATUS DispSetVidPnSourceAddressWithMultiPlaneOverlay3(DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *A);
VOID     DispLogMpoState(VOID);
BOOLEAN  DispNeedsContiguousScanout(SIZE_T AlignedSize, BOOLEAN ScanoutHint, BOOLEAN SeenHint, BOOLEAN IsCritical);
BOOLEAN  DispNeedsWcScanout(SIZE_T AlignedSize, BOOLEAN ScanoutHint, BOOLEAN SeenHint, BOOLEAN IsCritical);
BOOLEAN  DispMdssSmmuStage1Active(VOID);
VOID     DispMdssUnmapIova(ULONG Iova);
BOOLEAN  DispI2cHub2ReadReg(UCHAR Addr, UCHAR Reg, UCHAR *OutVal);
BOOLEAN  DispI2cHub2WriteReg(UCHAR Addr, UCHAR Reg, UCHAR Val);
